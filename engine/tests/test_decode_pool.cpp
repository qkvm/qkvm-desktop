#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <QElapsedTimer>
#include <QScopeGuard>
#include <QTest>

#include <qkvm/base/clock.h>

#include "decode_pool.h"

using qkvm::engine::DecodePool;

namespace {
// Work that notes when it ran and then waits until it is let go, for as long as a test says.
class Held final : public DecodePool::Work {
public:
    explicit Held(int name) : name(name) {}
    ~Held() = default;
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;
    Held(Held&&) = delete;
    Held& operator=(Held&&) = delete;

    void run() override
    {
        // Its place in the order first: a test that has seen it running, or its run counted, then finds
        // the place there too (written after, a loaded PC let a test read the order without it).
        {
            const std::lock_guard<std::mutex> lock(*orderLock);
            order->push_back(name);
        }
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            if (m_runs++ == 0) {
                m_firstRanUs = qkvm::base::steadyNowUs();
            }
            m_running = true;
        }
        m_changed.notify_all();
        std::unique_lock<std::mutex> lock(m_mutex);
        m_changed.wait(lock, [this] { return m_letGo; });
        m_running = false;
    }
    void release()
    {
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            m_letGo = true;
        }
        m_changed.notify_all();
    }
    bool isRunning()
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        return m_running;
    }
    int ran()
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        return m_runs;
    }
    // When it first began to run, on the steady clock; 0 before.
    std::int64_t firstRanUs()
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        return m_firstRanUs;
    }

    const int name;
    // Shared by the works of one test: the order they began in, and the lock it is written under (the
    // tests read it through Works::begun).
    std::vector<int>* order = nullptr;
    std::mutex* orderLock = nullptr;

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    bool m_letGo = false;
    bool m_running = false;
    int m_runs = 0;
    std::int64_t m_firstRanUs = 0;
};

// The works of one test. Gone, they are let go and forgotten by the pool first, also where the test
// ended early (a red one would leave the pool's threads waiting on them for good).
struct Works {
    Works(DecodePool& pool, int count) : pool(pool)
    {
        for (int name = 0; name < count; ++name) {
            all.push_back(std::make_unique<Held>(name));
            all.back()->order = &order;
            all.back()->orderLock = &orderLock;
        }
    }
    Held& operator[](int name) { return *all[static_cast<std::size_t>(name)]; }
    int running()
    {
        int count = 0;
        for (const auto& one : all) {
            count += one->isRunning() ? 1 : 0;
        }
        return count;
    }
    void releaseAll()
    {
        for (const auto& one : all) {
            one->release();
        }
    }
    // The order the works began in so far, read under its lock.
    std::vector<int> begun()
    {
        const std::lock_guard<std::mutex> lock(orderLock);
        return order;
    }
    ~Works()
    {
        releaseAll();
        for (const auto& one : all) {
            pool.forget(one.get());
        }
    }
    Works(const Works&) = delete;
    Works& operator=(const Works&) = delete;
    Works(Works&&) = delete;
    Works& operator=(Works&&) = delete;
    DecodePool& pool;
    std::vector<std::unique_ptr<Held>> all;
    std::mutex orderLock;
    std::vector<int> order;
};
} // namespace

// The engine's pool of decoding threads (design 4, review 6's 2, review 8's 4; M6 2d): a stream shown
// large or controlled goes before previews that wait, and previews never have the pool's last thread,
// so that one is always free for such a stream, also while a preview's decoding is under way.
class TestDecodePool : public QObject {
    Q_OBJECT
private slots:
    // Three previews that each hold a thread: of two, they have one; an urgent one runs at once on the
    // other, while they still hold theirs.
    void previewsNeverTakeTheLastThread()
    {
        DecodePool pool(2);
        Works works(pool, 4);
        for (int name = 0; name < 3; ++name) {
            pool.wake(&works[name], false);
        }
        QTRY_COMPARE(works.running(), 1);
        QTest::qWait(100);
        QCOMPARE(works.running(), 1);
        pool.wake(&works[3], true);
        QTRY_VERIFY(works[3].isRunning());
        QCOMPARE(works.running(), 2);
        works.releaseAll();
        for (int name = 0; name < 4; ++name) {
            QTRY_COMPARE(works[name].ran(), 1);
        }
        for (int name = 0; name < 4; ++name) {
            pool.forget(&works[name]);
        }
    }

    // Both threads busy, one with a shown-large stream and one with a preview; a preview and then a
    // shown-large stream come to wait. The thread that comes free takes the shown-large one first.
    void shownLargeGoesBeforeWaitingPreviews()
    {
        DecodePool pool(2);
        Works works(pool, 4);
        pool.wake(&works[0], true);
        QTRY_VERIFY(works[0].isRunning());
        pool.wake(&works[1], false);
        QTRY_VERIFY(works[1].isRunning());
        pool.wake(&works[2], false);
        pool.wake(&works[3], true);
        QTest::qWait(50);
        QCOMPARE(works.running(), 2);
        works[1].release();
        QTRY_VERIFY(works[3].isRunning());
        QVERIFY(!works[2].isRunning());
        works.releaseAll();
        QTRY_COMPARE(works[2].ran(), 1);
        QCOMPARE(works.begun(), (std::vector<int>{0, 1, 3, 2}));
        for (int name = 0; name < 4; ++name) {
            pool.forget(&works[name]);
        }
    }

    // With nothing urgent, previews have every thread but one: of four, three at once, and the rest as
    // those come free (they do not starve).
    void previewsUseAllButOneWhenNothingIsUrgent()
    {
        DecodePool pool(4);
        Works works(pool, 5);
        for (int name = 0; name < 5; ++name) {
            pool.wake(&works[name], false);
        }
        QTRY_COMPARE(works.running(), 3);
        QTest::qWait(100);
        QCOMPARE(works.running(), 3);
        // The first comes free: the next that waits, and no other, takes its thread. (Waited for once the first has
        // ended: "three running" alone was true at once, before it ended, and not a moment later, before the next
        // began; a loaded PC saw the second, 2 where 3 was looked for.)
        works[0].release();
        QTRY_VERIFY(!works[0].isRunning() && works[3].isRunning());
        QTest::qWait(100);
        QCOMPARE(works.running(), 3);
        QCOMPARE(works[4].ran(), 0);
        works.releaseAll();
        for (int name = 0; name < 5; ++name) {
            QTRY_COMPARE(works[name].ran(), 1);
        }
        for (int name = 0; name < 5; ++name) {
            pool.forget(&works[name]);
        }
    }

    // 2d's reading (L3): previews do not starve: on a pool of three, urgent work has two threads at most
    // while a preview waits, and a thread that comes free goes to the waiting preview, not to urgent work
    // beyond its two. (Rewritten in 2e's reading: urgent work may take the third where no preview waits.)
    void previewsKeepOneThreadWhereThereAreThree()
    {
        DecodePool pool(3);
        Works works(pool, 6);
        pool.wake(&works[0], true);
        pool.wake(&works[1], true);
        QTRY_COMPARE(works.running(), 2);
        pool.wake(&works[4], false);
        QTRY_VERIFY(works[4].isRunning());
        pool.wake(&works[2], true);
        pool.wake(&works[3], true);
        pool.wake(&works[5], false);
        QTest::qWait(50);
        works[4].release();
        QTRY_VERIFY(works[5].isRunning());
        QTest::qWait(50);
        QCOMPARE(works.running(), 3);
        QVERIFY(!works[2].isRunning() && !works[3].isRunning());
        works.releaseAll();
        for (int name = 0; name < 6; ++name) {
            QTRY_COMPARE(works[name].ran(), 1);
        }
    }

    // 2e and the SPS reader, after their reading (L5): where no preview waits, urgent work takes every thread
    // of a pool of three (before: one stayed idle for previews that were not there).
    void urgentWorkTakesTheLastThreadWhereNoPreviewWaits()
    {
        DecodePool pool(3);
        Works works(pool, 3);
        for (int name = 0; name < 3; ++name) {
            pool.wake(&works[name], true);
        }
        QTRY_COMPARE(works.running(), 3);
        works.releaseAll();
        for (int name = 0; name < 3; ++name) {
            QTRY_COMPARE(works[name].ran(), 1);
        }
    }

    // A pool of one thread still decodes previews: there is no last thread to keep.
    void aPoolOfOneStillRunsPreviews()
    {
        DecodePool pool(1);
        Works works(pool, 1);
        works[0].release();
        pool.wake(&works[0], false);
        QTRY_COMPARE(works[0].ran(), 1);
        pool.forget(&works[0]);
    }

    // forget() comes back only once the work that runs has ended, and what waits is taken out of
    // either line.
    void forgetStillWaitsForTheRunning()
    {
        DecodePool pool(2);
        Works works(pool, 3);
        pool.wake(&works[0], true);
        QTRY_VERIFY(works[0].isRunning());
        pool.wake(&works[1], false);
        QTRY_VERIFY(works[1].isRunning());
        pool.wake(&works[2], false);
        pool.forget(&works[2]);
        std::atomic<bool> forgotten{false};
        std::thread forgetting([&] {
            pool.forget(&works[0]);
            forgotten = true;
        });
        QTest::qWait(100);
        QVERIFY(!forgotten);
        works[0].release();
        forgetting.join();
        QVERIFY(forgotten);
        works.releaseAll();
        QTRY_COMPARE(works[1].ran(), 1);
        QTest::qWait(100);
        QCOMPARE(works[2].ran(), 0);
        pool.forget(&works[1]);
    }

    // 2c's reading, L4: work that is retired while it runs is ended by the pool once its run is over,
    // and the one who retired it does not wait; work that does not run is ended at once, and what of it
    // waits is taken out of line. Retired from a thread of its own, so that a retire that waits for the
    // run says it hung (the test lets the run go then, and the thread is joined), and it came back while
    // the run was still under way, which only the release below ends: said by that, not by the time it
    // took, which a busy PC lengthens. (How long it took at the most is test_engine_realtime's: a retire
    // that waits a while and goes on comes back while the run is under way too. Before: retired on this
    // thread, which a retire that waited for the run left waiting for good, ended by CTest's limit with
    // no word; the review of 0.2.1.)
    void retiredWorkEndsOnceItsRunIsOverAndNobodyWaits()
    {
        // (Made before the pool, whose threads end the work by it: it ends after them, however the case ends.)
        std::atomic<int> ended{0};
        DecodePool pool(2);
        Works works(pool, 3);
        pool.wake(&works[0], true);
        QTRY_VERIFY(works[0].isRunning());
        std::atomic<bool> back{false};
        bool underWay = false;
        std::thread retiring([&] {
            pool.retire(&works[0], [&] { ++ended; });
            underWay = works[0].isRunning();
            back = true;
        });
        const bool cameBack = QTest::qWaitFor([&] { return back.load(); }, 10000);
        if (!cameBack) {
            works[0].release();
        }
        retiring.join();
        QVERIFY2(cameBack, "hung: retiring work that runs waited 10 s for its run to be over");
        QVERIFY2(underWay, "retiring work that runs came back once its run was over");
        QTest::qWait(100);
        QCOMPARE(ended.load(), 0);
        works[0].release();
        QTRY_COMPARE(ended.load(), 1);
        // Waiting, never run: ended at once, and never run after.
        pool.wake(&works[1], false);
        QTRY_VERIFY(works[1].isRunning());
        pool.wake(&works[2], false);
        std::atomic<bool> endedNow{false};
        pool.retire(&works[2], [&] { endedNow = true; });
        QVERIFY(endedNow);
        works.releaseAll();
        QTest::qWait(100);
        QCOMPARE(works[2].ran(), 0);
        QCOMPARE(ended.load(), 1);
    }

    // A pool that is closed says whether anything still runs, for whoever may not wait for it (9-C1), and takes nothing
    // more up: what waited is never run. What ends retired work is still running too, while its work is not.
    void aClosedPoolSaysWhetherAnythingRunsAndTakesNothingUp()
    {
        {
            DecodePool idle(2);
            QVERIFY(idle.close());
            QVERIFY(idle.close()); // (asked again)
            Works works(idle, 1);
            works[0].release(); // (taken up all the same, it would run through, and be counted)
            idle.wake(&works[0], true);
            idle.join();
            QCOMPARE(works[0].ran(), 0);
        }
        DecodePool pool(2);
        Works works(pool, 2);
        // (One word of the test's for the end of retired work: let go of as the test ends, also where it failed.)
        struct Ending {
            std::atomic<bool> began{false};
            std::atomic<bool> letGo{false};
        };
        const auto ending = std::make_shared<Ending>();
        const auto letGoAtTheEnd = qScopeGuard([&ending] { ending->letGo = true; });
        pool.wake(&works[0], true);
        QTRY_VERIFY(works[0].isRunning());
        QVERIFY2(!pool.close(), "a pool whose thread runs work said that nothing runs");
        works[1].release();
        pool.wake(&works[1], true);
        pool.retire(&works[0], [ending] {
            ending->began = true;
            while (!ending->letGo) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        works[0].release();
        QTRY_VERIFY(ending->began.load());
        QVERIFY2(!pool.close(), "a pool whose thread ends retired work said that nothing runs");
        ending->letGo = true;
        QTRY_VERIFY(pool.close());
        pool.join();
        pool.join(); // (nothing is left to wait for)
        QCOMPARE(works[1].ran(), 0);
    }

    // ... and is joined only once the end of what was retired is over: whatever that end uses may go right after.
    void joiningWaitsForTheEndOfWhatWasRetired()
    {
        DecodePool pool(2);
        Works works(pool, 1);
        std::atomic<bool> ended{false};
        pool.wake(&works[0], true);
        QTRY_VERIFY(works[0].isRunning());
        pool.retire(&works[0], [&ended] {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            ended = true;
        });
        works[0].release();
        pool.join();
        QVERIFY(ended.load());
    }

    // (The outside review of 2026-11-05, F4.) Work that is to be woken later is woken at its time and
    // not before, once, at the sooner of two times asked for, and not at all once it was forgotten or
    // retired before its time.
    void workIsWokenLaterAtItsTimeAndNotBefore()
    {
        DecodePool pool(2);
        Works works(pool, 5);
        works.releaseAll();
        // (Not before its time, by when it began on the steady clock: a PC that held this thread past that time would
        // otherwise see a lawful run as an early one.)
        const std::int64_t at = qkvm::base::steadyNowUs() + 300'000;
        pool.wakeAt(&works[0], at);
        QTRY_COMPARE(works[0].ran(), 1);
        QVERIFY2(works[0].firstRanUs() >= at, qPrintable(QString::number(at - works[0].firstRanUs())));
        QTest::qWait(300);
        QCOMPARE(works[0].ran(), 1);
        // Asked for a minute from now and then for a moment from now; and the other way round.
        pool.wakeAt(&works[1], qkvm::base::steadyNowUs() + 60'000'000);
        pool.wakeAt(&works[1], qkvm::base::steadyNowUs() + 100'000);
        pool.wakeAt(&works[2], qkvm::base::steadyNowUs() + 100'000);
        pool.wakeAt(&works[2], qkvm::base::steadyNowUs() + 60'000'000);
        QTRY_COMPARE(works[1].ran(), 1);
        QTRY_COMPARE(works[2].ran(), 1);
        // Forgotten, and retired, before its time: never run. (Retired, it is ended at once.)
        pool.wakeAt(&works[3], qkvm::base::steadyNowUs() + 200'000);
        pool.forget(&works[3]);
        pool.wakeAt(&works[4], qkvm::base::steadyNowUs() + 200'000);
        std::atomic<bool> ended{false};
        pool.retire(&works[4], [&] { ended = true; });
        QVERIFY(ended);
        QTest::qWait(600);
        QCOMPARE(works[3].ran(), 0);
        QCOMPARE(works[4].ran(), 0);
        QCOMPARE(works[1].ran(), 1);
        QCOMPARE(works[2].ran(), 1);
    }

    // (The outside security review of 0.3.0, 9-F5.) Work to be woken later is woken at its time while the pool is kept
    // busy too: it went into its line only while nothing else could be taken, so that a stream that always had another
    // packet (honest live streams among them) held a due retry back for as long as it did.
    void workWokenLaterIsWokenAtItsTimeWhileThePoolIsBusy()
    {
        DecodePool pool(1);
        // Work that has more each time it runs, as a live stream has another packet: it wakes itself again.
        class Busy final : public DecodePool::Work {
        public:
            explicit Busy(DecodePool& pool) : m_pool(pool) {}
            // (Also where the test ended early: no thread of the pool runs it once it is gone.)
            ~Busy()
            {
                stop = true;
                m_pool.forget(this);
            }
            Busy(const Busy&) = delete;
            Busy& operator=(const Busy&) = delete;
            Busy(Busy&&) = delete;
            Busy& operator=(Busy&&) = delete;
            void run() override
            {
                runs.fetch_add(1);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                if (!stop.load()) {
                    m_pool.wake(this);
                }
            }
            std::atomic<bool> stop{false};
            std::atomic<int> runs{0};

        private:
            DecodePool& m_pool;
        };
        Busy busy(pool);
        Works works(pool, 1);
        works.releaseAll();
        pool.wake(&busy);
        QTRY_VERIFY(busy.runs.load() > 3);
        const std::int64_t at = qkvm::base::steadyNowUs() + 100'000;
        pool.wakeAt(&works[0], at);
        // (A loop of its own, which ends at its time: QTRY's would try on for up to twice as long.)
        QElapsedTimer waited;
        waited.start();
        while (works[0].ran() == 0 && waited.elapsed() < 3000) {
            QTest::qWait(20);
        }
        // What it came to, taken while the pool is still busy: once the busy work stops, the pool is idle and a retry
        // held back runs then, and was taken for one woken at its time (F10 of the outside code review of 0.4.0).
        // (Where this ends early, the busy work is stopped and forgotten as it goes.)
        const int ranWhileBusy = works[0].ran();
        const std::int64_t firstRanUs = works[0].firstRanUs();
        const int busyRuns = busy.runs.load();
        const std::int64_t busyUntilUs = qkvm::base::steadyNowUs();
        busy.stop = true;
        QVERIFY2(ranWhileBusy == 1,
                 qPrintable(QString::fromLatin1("not woken in 3 s while the pool was busy (%1 runs of the busy work)")
                                .arg(busyRuns)));
        QVERIFY(firstRanUs >= at);
        QVERIFY(firstRanUs <= busyUntilUs);
    }

    // A preview that becomes urgent while it waits is moved to the front.
    void aWaitingPreviewWokenAsUrgentGoesFirst()
    {
        DecodePool pool(2);
        Works works(pool, 5);
        pool.wake(&works[0], true);
        QTRY_VERIFY(works[0].isRunning());
        pool.wake(&works[1], false);
        QTRY_VERIFY(works[1].isRunning());
        pool.wake(&works[2], false);
        pool.wake(&works[3], false);
        pool.wake(&works[3], true);
        works[0].release();
        QTRY_VERIFY(works[3].isRunning());
        works.releaseAll();
        QTRY_COMPARE(works[2].ran(), 1);
        QCOMPARE(works.begun(), (std::vector<int>{0, 1, 3, 2}));
        for (int name = 0; name < 5; ++name) {
            pool.forget(&works[name]);
        }
    }
};
QTEST_GUILESS_MAIN(TestDecodePool)
#include "test_decode_pool.moc"
