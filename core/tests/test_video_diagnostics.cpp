#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <qkvm/core/video_diagnostics.h>

using namespace Qt::StringLiterals;
using qkvm::core::VideoDiagnostics;

namespace {
// Where a test's writer would end the program (std::terminate on its thread), it says so here and stops there
// instead, so that the test fails and does not crash. (Under Microsoft's runtime each thread has its own terminate
// handler: the writer's own sets it.)
std::atomic<bool> terminatedOnTheWriter = false;
[[noreturn]] void parkInstead()
{
    terminatedOnTheWriter = true;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::hours(1));
    }
}

// A clock of the case's own for VideoDiagnostics' two bounded waits (VideoDiagnostics::Clock), which no load
// stretches: it stands still but where a wait has paused, and then moves on by `stretch` times that pause (a loaded
// PC's pause of 10 ms lasts 30: a wait that counts its pauses, and does not read the clock, is seen so; a clock that
// stands still, `stretch` 0, ends a wait only by what it waits for). Where each pause began on it is kept.
struct CaseClock {
    std::atomic<qint64> now{0};
    std::atomic<int> stretch{0};
    std::mutex lock;
    std::vector<qint64> pausesFrom; // (under `lock`)
};
CaseClock caseClock;
qint64 caseNow()
{
    return caseClock.now.load();
}
void casePaused(int ms)
{
    {
        const std::scoped_lock held(caseClock.lock);
        caseClock.pausesFrom.push_back(caseClock.now.load());
    }
    caseClock.now += qint64{ms} * caseClock.stretch.load();
}

// The case's clock set for as long as this is there, from 0.
class OnTheCasesClock {
public:
    explicit OnTheCasesClock(int stretch)
    {
        caseClock.now = 0;
        caseClock.stretch = stretch;
        {
            const std::scoped_lock held(caseClock.lock);
            caseClock.pausesFrom.clear();
        }
        VideoDiagnostics::clockForTests({.nowMs = &caseNow, .paused = &casePaused});
    }
    ~OnTheCasesClock() { VideoDiagnostics::clockForTests({}); }
    OnTheCasesClock(const OnTheCasesClock&) = delete;
    OnTheCasesClock& operator=(const OnTheCasesClock&) = delete;
    OnTheCasesClock(OnTheCasesClock&&) = delete;
    OnTheCasesClock& operator=(OnTheCasesClock&&) = delete;

    static qint64 now() { return caseClock.now.load(); }
    static qsizetype pauses()
    {
        const std::scoped_lock held(caseClock.lock);
        return static_cast<qsizetype>(caseClock.pausesFrom.size());
    }
    // Whether a wait bounded to `mostMs` from 0 on this clock went by it: it came back with its bound reached, and
    // paused only while it was not (no pause of its began at the bound or past it). In words where it did not; none
    // where so.
    static QString boundedTo(qint64 mostMs)
    {
        const qint64 at = now();
        std::vector<qint64> from;
        {
            const std::scoped_lock held(caseClock.lock);
            from = caseClock.pausesFrom;
        }
        if (at < mostMs) {
            return u"it came back at %1 ms on the case's clock, before its bound of %2 (%3 pauses)"_s.arg(at)
                .arg(mostMs)
                .arg(from.size());
        }
        for (const qint64 one : from) {
            if (one >= mostMs) {
                return u"it paused at %1 ms on the case's clock, past its bound of %2 (%3 pauses)"_s.arg(one)
                    .arg(mostMs)
                    .arg(from.size());
            }
        }
        return {};
    }
};

// Set where a case let go of a thread that did not come back: it may hold the process-wide writer still, which is then
// taken for every case after it (a second writer is none), and those would fail for that, and not for what they test
// (the fourth re-check of the outside review of 0.2.1, u5.4: init() holds them back, and says why where it must).
std::atomic<bool> aThreadWasLetGoOf{false};
// Whether a wait for the writer to come free was made, in vain, by a case before: the next cases look once and do not
// wait again (the test's thread only).
bool waitedForTheWriterInVain = false;

// A thread that did not come back, left to end by itself with what it holds.
void letGoOf(std::thread& thread)
{
    thread.detach();
    aThreadWasLetGoOf = true;
}

// Whether the process-wide writer is free: one made now is the writer, and a second is none (it is not open).
bool theWriterIsFree()
{
    QTemporaryDir directory;
    if (!directory.isValid()) {
        return false;
    }
    const VideoDiagnostics probe(directory.filePath(u"probe.jsonl"_s), 1024);
    return probe.isOpen();
}

// Whether the cases may go on: where no thread was let go of, so; where one was, once the writer is free (it may be so
// since: the thread, let go of, ended by itself, and what it held with it), which is waited for `mostMs` on the PC's
// own clock. The cases that were held back for a writer that stayed taken are not so for good: the next that is run
// finds it free if it came free meanwhile (the fifth re-check of the outside review of 0.2.1, u5.4: they were skipped
// to the end of the suite, and the coverage after one hang was lost though the thread ended a moment after).
bool theCasesMayRun(int mostMs)
{
    if (!aThreadWasLetGoOf) {
        return true;
    }
    if (!QTest::qWaitFor(theWriterIsFree, mostMs)) {
        return false;
    }
    aThreadWasLetGoOf = false;
    return true;
}

// Calls `what` on a thread of its own and waits for it to come back, a minute at the most on the PC's own clock (a
// bound against a hang alone: no verdict here is how long anything took): whether it came back. One that did not has
// hung; its thread is left to end by itself, with what `what` holds.
bool cameBack(std::function<void()> what)
{
    const auto back = std::make_shared<std::atomic<bool>>(false);
    std::thread thread([what = std::move(what), back] {
        what();
        *back = true;
    });
    QElapsedTimer waiting;
    waiting.start();
    while (!*back && waiting.elapsed() < 60'000) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!*back) {
        letGoOf(thread);
        return false;
    }
    thread.join();
    return true;
}

// The end's and the crash's waits run on the case's clock, and so on the PC's own clock as long as their pauses take:
// some 67 of 10 ms (1.06 s on the build box, on a test VM and under the address sanitizer alike, 2026-11-27). Within
// ten seconds on the PC's own clock all the same, which no load comes near and a wait on the PC's own clock beside the
// case's (a bound of its own, a join) of more than some nine seconds reaches: what goes by the case's clock alone is
// not all the wait there is. (A shorter one beside it is not seen. Outside review of 0.2.1: the cases saw only
// what waited through the seam.)
constexpr qint64 mostOnThePcsClockMs = 10'000;
QString waitedOnThePcsClock(qint64 tookMs)
{
    return u"it took %1 ms on the PC's own clock: it waited beside the case's clock"_s.arg(tookMs);
}

// Whether `thread`, which sets `ended` as its last act, came to its end within a minute of the PC's own clock (a bound
// against a hang alone) and was joined there; one that did not is let go of, to end by itself, and false is said. (A
// case that joins a thread that hangs reports nothing at all: the third re-check of the outside review of 0.2.1, t5.7.)
bool joinedWithinAMinute(std::thread& thread, const std::atomic<bool>& ended)
{
    if (!thread.joinable()) {
        return true;
    }
    if (QTest::qWaitFor([&ended] { return ended.load(); }, 60'000)) {
        thread.join();
        return true;
    }
    letGoOf(thread);
    return false;
}

// The flush of `owner`, made on a thread of its own and waited for within a minute (joinedWithinAMinute): nothing
// where it was still blocked then (the thread is let go of, holding the log it flushes, to end by itself), and
// what it said otherwise. A case that calls flush() itself reports nothing at all where it never comes back (the
// fourth re-check of the outside review of 0.2.1, u5.8).
std::optional<bool> flushedWithinAMinute(const std::shared_ptr<VideoDiagnostics>& owner)
{
    const auto said = std::make_shared<std::atomic<int>>(-1);
    const auto ended = std::make_shared<std::atomic<bool>>(false);
    std::thread flushing([owner, said, ended] {
        *said = owner->flush() ? 1 : 0;
        *ended = true;
    });
    if (!joinedWithinAMinute(flushing, *ended)) {
        return std::nullopt;
    }
    return said->load() == 1;
}

// What a case says where a flush did not come back (flushedWithinAMinute). Every flush of this file is made so, and
// none is waited for without a bound: the flush of a log whose thread is held at the disk waits for ever, and a case
// that made it itself reported nothing at all (the seventh re-check of the outside review of 0.2.1, x5.11).
constexpr const char* flushHung =
    "the flush was still blocked a minute after everything it waited for was let go of: hung";

// Empty where the flush of `owner` came back within a minute and said false, and why not otherwise (`ifTrue`: what
// it says where it said true).
QString whyItDidNotSayFalse(const std::shared_ptr<VideoDiagnostics>& owner, const QString& ifTrue)
{
    const std::optional<bool> said = flushedWithinAMinute(owner);
    if (!said) {
        return u"the flush was still blocked a minute after everything it waited for was let go of: hung"_s;
    }
    return *said ? ifTrue : QString();
}
} // namespace

class TestVideoDiagnostics : public QObject {
    Q_OBJECT
private slots:
    void init()
    {
        // (A minute, once, for a writer that a thread let go of holds still; after that a look for each case.)
        if (!theCasesMayRun(waitedForTheWriterInVain ? 0 : 60'000)) {
            waitedForTheWriterInVain = true;
            QSKIP("an earlier case let go of a thread that did not come back, which holds the process-wide writer "
                  "still: this case would find it taken, and fail for that and not for what it tests");
        }
        waitedForTheWriterInVain = false;
    }

    // The fifth re-check of the outside review of 0.2.1, u5.4: a case that let go of a thread that did not come back
    // does not take the cases after it for good: once what the thread holds is let go of, the writer is free and they
    // are run. Here the writer is held by a log whose flush's thread is held at the disk, and let go of as a case does
    // after a minute; the cases are held back while that stands and go on once it ends.
    void theCasesGoOnOnceTheWriterAThreadWasLetGoOfHeldIsFree()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        const auto disk = std::make_shared<Held>();
        const auto letGoOfTheDisk = qScopeGuard([disk] { disk->letGo(); });
        auto owner = std::make_shared<VideoDiagnostics>(
            path, qint64{1024} * 1024, VideoDiagnostics::ForTests{.beforeWriting = [disk] { disk->waitWhileHeld(); }});
        QVERIFY(owner->isOpen());
        VideoDiagnostics::record("decoder", {{"decoded", 1}});
        const auto ended = std::make_shared<std::atomic<bool>>(false);
        std::thread flushing([owner, ended] {
            static_cast<void>(owner->flush());
            *ended = true;
        });
        // (The log is the thread's, now: it ends with it.)
        owner.reset();
        letGoOf(flushing);
        // Held at the disk: the writer is taken, and the cases are held back (a short look: no verdict is a time).
        const bool whileHeld = theCasesMayRun(300);
        const bool stillMarked = aThreadWasLetGoOf;
        disk->letGo();
        const bool onceFree = theCasesMayRun(60'000);
        const bool endedAtLast = QTest::qWaitFor([ended] { return ended->load(); }, 60'000);
        const bool unmarked = !aThreadWasLetGoOf;
        // (Whatever it found, the next cases are not held back for this one, once its thread is over: while it is not,
        // they are, and are skipped for that and do not fail for finding the writer taken; the sixth re-check of the
        // outside review of 0.2.1, u5.4.)
        if (endedAtLast) {
            aThreadWasLetGoOf = false;
            waitedForTheWriterInVain = false;
        }
        QVERIFY2(!whileHeld, "the cases were let go on while the writer was still held");
        QVERIFY2(stillMarked, "the writer was taken for free while it was held");
        QVERIFY2(onceFree, "the cases stayed held back after the thread that held the writer ended");
        QVERIFY2(endedAtLast, "the flush's thread did not end once the disk was let go of");
        QVERIFY2(unmarked, "the cases were still marked as held back");
        QVERIFY2(theWriterIsFree(), "the writer was not free once the thread ended");
    }

    // The sixth re-check of the outside review of 0.2.1, w5.7: a writer begun at the moment the one before lets go of
    // the process-wide writer is the one a crash waits for; ending the one before does not turn that off for it.
    void aWriterBegunAsTheOneBeforeLetsGoIsStillWaitedForAtACrash()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto disk = std::make_shared<Held>();
        const auto letGo = qScopeGuard([disk] { disk->letGo(); });
        std::shared_ptr<VideoDiagnostics> second;
        const auto beginSecond = [&second, &directory, disk] {
            second = std::make_shared<VideoDiagnostics>(
                directory.filePath(u"second.jsonl"_s), qint64{1024} * 1024,
                VideoDiagnostics::ForTests{.beforeWriting = [disk] { disk->waitWhileHeld(); }});
        };
        {
            const VideoDiagnostics first(directory.filePath(u"first.jsonl"_s), qint64{1024} * 1024,
                                         {.afterLettingGoOfTheSingleton = beginSecond});
            QVERIFY(first.isOpen());
        }
        QVERIFY(second != nullptr && second->isOpen());
        for (int index = 0; index < 5; ++index) {
            VideoDiagnostics::record("decoder", {{"decoded", index}});
        }
        {
            const OnTheCasesClock clock(3);
            QVERIFY2(cameBack([] { VideoDiagnostics::writeWhatWaitsAtACrash(); }),
                     "the crash's wait hung: it waited for the disk past its bound");
            const QString went = OnTheCasesClock::boundedTo(VideoDiagnostics::atACrashMs);
            const QString why = u"the writer begun as the one before let go was not waited for: "_s + went;
            QVERIFY2(went.isEmpty(), qPrintable(why));
        }
        disk->letGo();
        QVERIFY2(flushedWithinAMinute(second), flushHung);
    }

    // The seventh re-check of the outside review of 0.2.1, w5.7: a line the writer before finishes while it is being
    // ended, after a writer was begun in its place, is no line of the one begun: the crash waits for what that one was
    // handed, and is not told it is done by what the one before finished. Here the first writer has two lines, the
    // first held at its disk; the second is begun as the first lets go of the process-wide writer, and has one, held at
    // its own; the first's is let go of then, and it goes on to the next, which is to say it counted the first, and the
    // crash's wait finds the second's line waiting for the disk, the whole of its bound.
    void aLineTheWriterBeforeFinishesAsItEndsIsNoLineOfTheWriterBegunThen()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto firstLine = std::make_shared<Held>();
        const auto nextLine = std::make_shared<Held>();
        const auto secondDisk = std::make_shared<Held>();
        const auto lines = std::make_shared<std::atomic<int>>(0);
        const auto wentOn = std::make_shared<std::atomic<bool>>(false);
        const auto letGo = qScopeGuard([firstLine, nextLine, secondDisk] {
            firstLine->letGo();
            nextLine->letGo();
            secondDisk->letGo();
        });
        std::shared_ptr<VideoDiagnostics> second;
        bool firstWentOn = false;
        const auto beginSecond = [&] {
            second = std::make_shared<VideoDiagnostics>(
                directory.filePath(u"second.jsonl"_s), qint64{1024} * 1024,
                VideoDiagnostics::ForTests{.beforeWriting = [secondDisk] { secondDisk->waitWhileHeld(); }});
            VideoDiagnostics::record("decoder", {{"decoded", 100}}); // (the second's: held at its disk)
            firstLine->letGo();
            firstWentOn = QTest::qWaitFor([wentOn] { return wentOn->load(); }, 60'000);
            nextLine->letGo();
        };
        const auto beforeWriting = [lines, firstLine, nextLine, wentOn] {
            if (++*lines == 1) {
                firstLine->waitWhileHeld();
            } else {
                *wentOn = true;
                nextLine->waitWhileHeld();
            }
        };
        {
            const VideoDiagnostics::ForTests firstTests{.beforeWriting = beforeWriting,
                                                        .afterLettingGoOfTheSingleton = beginSecond};
            const VideoDiagnostics first(directory.filePath(u"first.jsonl"_s), qint64{1024} * 1024, firstTests);
            QVERIFY(first.isOpen());
            VideoDiagnostics::record("decoder", {{"decoded", 1}});
            VideoDiagnostics::record("decoder", {{"decoded", 2}});
        }
        QVERIFY2(firstWentOn, "the writer before did not go on to its second line within a minute");
        QVERIFY(second != nullptr && second->isOpen());
        {
            const OnTheCasesClock clock(3);
            QVERIFY2(cameBack([] { VideoDiagnostics::writeWhatWaitsAtACrash(); }),
                     "the crash's wait hung: it waited for the disk past its bound");
            const QString went = OnTheCasesClock::boundedTo(VideoDiagnostics::atACrashMs);
            const QString why = u"a line the writer before finished was counted for the one begun: "_s + went;
            QVERIFY2(went.isEmpty(), qPrintable(why));
        }
        secondDisk->letGo();
        QVERIFY2(flushedWithinAMinute(second), flushHung);
    }

    void boundedFilesContainOnlyStructuredMeasurements()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        {
            // (A disk that takes its time with the first lines, longer than the end of `log` waits for its thread, as
            // that of a loaded machine can: the files are read as soon as `log` is over, and what was recorded must
            // be in them by then, written first for; the sixth re-check of the outside review of 0.2.1, w5.9, where
            // the file of the rotated lines was not there yet at a gate.)
            const auto slow = std::make_shared<std::atomic<int>>(0);
            VideoDiagnostics::ForTests slowDisk;
            slowDisk.beforeWriting = [slow] {
                if (++*slow <= 6) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                }
            };
            const auto log = std::make_shared<VideoDiagnostics>(path, 1024, std::move(slowDisk));
            QVERIFY(log->isOpen());
            VideoDiagnostics::record("unsafe/url?token=secret");
            VideoDiagnostics::record("decoder", {{"unsafe/header", 1}});
            QVERIFY2(flushedWithinAMinute(log), flushHung);
            QFile empty(path);
            QVERIFY(empty.open(QIODevice::ReadOnly));
            QVERIFY(empty.readAll().isEmpty());
            empty.close();
            for (int index = 0; index < 100; ++index) {
                VideoDiagnostics::record("decoder", {{"decoded", index}, {"gpu", 1}});
            }
            const std::optional<bool> flushed = flushedWithinAMinute(log);
            QVERIFY2(flushed, flushHung);
            QVERIFY2(*flushed, "what was recorded was not all written");
        }
        for (const QString& name : {path, path + u".1"_s}) {
            QFile file(name);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QVERIFY(file.size() > 0 && file.size() <= 1024);
            while (!file.atEnd()) {
                const QJsonDocument entry = QJsonDocument::fromJson(file.readLine());
                QVERIFY(entry.isObject());
                QCOMPARE(entry.object()[u"event"_s].toString(), u"decoder"_s);
                const QJsonObject values = entry.object()[u"values"_s].toObject();
                QCOMPARE(values.size(), 2);
                QCOMPARE(values[u"gpu"_s].toInt(), 1);
                QVERIFY(values[u"decoded"_s].isDouble());
            }
        }
        const qint64 before = QFileInfo(path).size();
        VideoDiagnostics::record("closed", {{"value", 1}});
        QCOMPARE(QFileInfo(path).size(), before);
    }
    void unavailableLogDoesNotPreventVideoWork()
    {
        QTemporaryDir directory;
        const auto log = std::make_shared<VideoDiagnostics>(directory.path());
        QVERIFY(!log->isOpen());
        VideoDiagnostics::record("unavailable");
        QVERIFY2(flushedWithinAMinute(log), flushHung);
    }

    // The reading of 077e539..2c3f523, L3: nothing recorded waits for the disk (the program records from its interface
    // thread, which nothing written may stall). With the disk held until the case lets it go, three times as many lines
    // are recorded at once as may wait: those with room to wait, and those that find none and are dropped. Every
    // record comes back while the disk is held, none is written yet, and none let go of the lock the lines wait under
    // before it was over (ForTests::beforeALockIsLetGo): one that waited, for room or for its line to be written, did,
    // however short its wait, since room is made and lines written only under it. What is seen so is a wait on that
    // lock alone: a record that waited on anything else, a look at the crash handler's count of the lines waiting
    // before it took the lock (video_diagnostics.cpp's atACrash), say, would pass a short wait here (outside review
    // of 0.2.1). No verdict here is how long anything took. Let go, the disk has every line that had room, and
    // the rest are said dropped. (Outside review of 0.2.1: with a hundred and a bound against a hang alone, a record
    // that waited up to half a second each passed. With a thousand, which all had room, and a bound of ten seconds, a
    // record that waited for room before it dropped its line passed.)
    void aRecordNeverWaitsForTheDisk()
    {
        constexpr int lines = static_cast<int>(3 * VideoDiagnostics::mostWaiting);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        const auto disk = std::make_shared<Held>();
        const auto letGo = qScopeGuard([disk] { disk->letGo(); });
        // How often the thread the lines are recorded on let go of that lock (shared with the writer's thread, and with
        // the recording thread, which a hang leaves behind).
        struct LetGo {
            std::atomic<std::thread::id> recorder{};
            std::atomic<int> times{0};
        };
        const auto lockLetGo = std::make_shared<LetGo>();
        {
            const auto log = std::make_shared<VideoDiagnostics>(
                path, qint64{1024} * 1024,
                VideoDiagnostics::ForTests{.beforeWriting = [disk] { disk->waitWhileHeld(); },
                                           .beforeALockIsLetGo =
                                               [lockLetGo] {
                                                   if (lockLetGo->recorder.load() == std::this_thread::get_id()) {
                                                       ++lockLetGo->times;
                                                   }
                                               }});
            QVERIFY(log->isOpen());
            // The first record that did not let go of it once, and how often it did (none: -1); the records stop there.
            const auto waited = std::make_shared<std::atomic<int>>(-1);
            const auto timesThere = std::make_shared<std::atomic<int>>(0);
            const auto recorded = std::make_shared<std::atomic<int>>(0);
            QVERIFY2(cameBack([lockLetGo, waited, timesThere, recorded] {
                         lockLetGo->recorder = std::this_thread::get_id();
                         for (int index = 0; index < lines; ++index) {
                             const int before = lockLetGo->times.load();
                             VideoDiagnostics::record("decoder", {{"decoded", index}});
                             ++*recorded;
                             if (const int times = lockLetGo->times.load() - before; times != 1) {
                                 *waited = index;
                                 *timesThere = times;
                                 break;
                             }
                         }
                         lockLetGo->recorder = std::thread::id{};
                     }),
                     "the records hung while the disk was held: they waited for it");
            QVERIFY2(waited->load() < 0,
                     qPrintable(u"record %1 of %2 let go of the lock the lines wait under %3 times before it was over, "
                                "with the disk held: it waited"_s.arg(waited->load() + 1)
                                    .arg(lines)
                                    .arg(timesThere->load())));
            QCOMPARE(QFileInfo(path).size(), qint64{0});
            QVERIFY(!disk->timedOut);
            disk->letGo();
            QVERIFY2(flushedWithinAMinute(log), flushHung);
            // (As many as wait, and the one the writer had in hand, where it took one before the queue was full.)
            const int written = linesOf(path, "decoder");
            QVERIFY2(written >= VideoDiagnostics::mostWaiting && written <= VideoDiagnostics::mostWaiting + 1,
                     qPrintable(QString::number(written)));
            QCOMPARE(written + droppedSaidIn(path), recorded->load());
            QCOMPARE(recorded->load(), lines);
        }
    }

    // What cannot wait for the disk is dropped, counted, and said in a line of its own once there is room: at the most
    // mostWaiting lines wait.
    void whatCannotWaitIsCountedAndSaid()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        const auto disk = std::make_shared<Held>();
        {
            const auto log = std::make_shared<VideoDiagnostics>(
                path, qint64{1024} * 1024,
                VideoDiagnostics::ForTests{.beforeWriting = [disk] { disk->waitWhileHeld(); }});
            for (int index = 0; index < 3000; ++index) {
                VideoDiagnostics::record("decoder", {{"decoded", index}});
            }
            disk->letGo();
            const std::optional<bool> flushed = flushedWithinAMinute(log);
            QVERIFY2(flushed, flushHung);
            QVERIFY(*flushed);
        }
        const int written = linesOf(path, "decoder");
        QVERIFY2(written <= VideoDiagnostics::mostWaiting + 1, qPrintable(QString::number(written)));
        QCOMPARE(written + droppedSaidIn(path), 3000);
    }

    // Outside review of 0.2.1, 5.3: the count of what was dropped is taken out of what waits to be said and then
    // written, and a flush that came between was over before it was in the file. A flush is over only once it is: one
    // made while that line's writing is held looks, finds it is not over and waits, and does not find itself over until
    // it is let go of (by its thread's word, never a time), and the line is in the file when it does come back. (The
    // second re-check of the outside review of 0.2.1, r5.8, and the last round's n5.5a: the flush is seen to look, from
    // inside, and not taken to have begun because its thread had; what it found each time it looked is what the case
    // reads, and no time is given it to come back wrongly.)
    void aFlushWaitsForTheCountOfWhatWasDropped()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        const auto disk = std::make_shared<Held>();
        const auto counting = std::make_shared<Held>();
        const auto atTheCount = std::make_shared<std::atomic<bool>>(false);
        const auto released = std::make_shared<std::atomic<bool>>(false);
        const auto waited = std::make_shared<std::atomic<bool>>(false);
        const auto overEarly = std::make_shared<std::atomic<bool>>(false);
        const auto letGo = qScopeGuard([disk, counting] {
            disk->letGo();
            counting->letGo();
        });
        // (Shared with the flush's thread, so that a flush that never ends can be left to end by itself with it: t5.7.)
        const auto owner = std::make_shared<VideoDiagnostics>(
            path, qint64{1024} * 1024,
            VideoDiagnostics::ForTests{.beforeWriting = [disk] { disk->waitWhileHeld(); },
                                       .beforeSayingDropped =
                                           [counting, atTheCount] {
                                               *atTheCount = true;
                                               counting->waitWhileHeld();
                                           },
                                       .whenFlushLooks =
                                           [released, waited, overEarly](bool over) {
                                               if (!over) {
                                                   *waited = true;
                                               } else if (!*released) {
                                                   *overEarly = true;
                                               }
                                           }});
        VideoDiagnostics& log = *owner;
        QVERIFY(log.isOpen());
        for (int index = 0; index < 3000; ++index) {
            VideoDiagnostics::record("decoder", {{"decoded", index}});
        }
        disk->letGo();
        QVERIFY2(QTest::qWaitFor([atTheCount] { return atTheCount->load(); }, 60'000),
                 "hung: the count of what was dropped was not written within a minute");
        const auto saidWhenBack = std::make_shared<std::atomic<int>>(-1);
        const auto toldTrue = std::make_shared<std::atomic<bool>>(false);
        const auto ended = std::make_shared<std::atomic<bool>>(false);
        std::thread flushing([owner, path, saidWhenBack, toldTrue, ended] {
            *toldTrue = owner->flush();
            *saidWhenBack = droppedSaidIn(path);
            *ended = true;
        });
        // (Whatever this case does, its flush's thread is let go of, and joined or, where the flush stays blocked after
        // everything it waits for was let go of, left to end by itself with the log it is in: a joinable thread that
        // goes out of scope ends the program, and a hang is then a failure and not that (the second re-check, r5.7),
        // and a join of a flush that never ends reports nothing: the third re-check, t5.7.)
        const auto joined = qScopeGuard([&flushing, counting, released, ended] {
            *released = true;
            counting->letGo();
            static_cast<void>(joinedWithinAMinute(flushing, *ended));
        });
        const bool looked = QTest::qWaitFor([&] { return waited->load() || overEarly->load(); }, 60'000);
        const bool early = overEarly->load();
        *released = true;
        counting->letGo();
        const bool back = joinedWithinAMinute(flushing, *ended);
        QVERIFY2(back, "the flush was still blocked a minute after everything it waited for was let go of: hung");
        QVERIFY2(looked, "the flush never looked whether it was over within a minute: hung");
        QVERIFY2(!early, "a flush was over while the count of what was dropped was still being written");
        QVERIFY(waited->load());
        QVERIFY(!counting->timedOut);
        QVERIFY2(saidWhenBack->load() > 0, "the count of what was dropped was not in the file as the flush came back");
        QVERIFY(toldTrue->load());
        QVERIFY2(droppedSaidIn(path) > 0, "the count of what was dropped is not in the file after the flush");
    }

    // The outside re-check of 0.2.1, n5.4: a flush made before the writer's thread knows whether its file opened has
    // nothing handed to it yet, and was over at once, saying "not open" of a file that was about to be. It waits for
    // that: held at the file's opening by the thread's word (never a time), it looks, finds it is not over and waits,
    // and is not over until it is let go of, and says that the file is open. (The second re-check, r5.8: it is seen to
    // look from inside the flush; a case that went by its thread having begun, and gave it 300 ms to come back, passed
    // where the thread was held back before it called flush() at all.)
    void aFlushMadeBeforeTheFileIsOpenedWaitsForIt()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        const auto opening = std::make_shared<Held>();
        const auto released = std::make_shared<std::atomic<bool>>(false);
        const auto waited = std::make_shared<std::atomic<bool>>(false);
        const auto overEarly = std::make_shared<std::atomic<bool>>(false);
        const auto letGo = qScopeGuard([opening] { opening->letGo(); });
        const auto owner = std::make_shared<VideoDiagnostics>(
            path, qint64{1024} * 1024,
            VideoDiagnostics::ForTests{.beforeOpening = [opening] { opening->waitWhileHeld(); },
                                       .whenFlushLooks =
                                           [released, waited, overEarly](bool over) {
                                               if (!over) {
                                                   *waited = true;
                                               } else if (!*released) {
                                                   *overEarly = true;
                                               }
                                           }});
        const auto toldTrue = std::make_shared<std::atomic<bool>>(false);
        const auto ended = std::make_shared<std::atomic<bool>>(false);
        std::thread flushing([owner, toldTrue, ended] {
            *toldTrue = owner->flush();
            *ended = true;
        });
        const auto joined = qScopeGuard([&flushing, opening, released, ended] {
            *released = true;
            opening->letGo();
            static_cast<void>(joinedWithinAMinute(flushing, *ended));
        });
        const bool looked = QTest::qWaitFor([&] { return waited->load() || overEarly->load(); }, 60'000);
        const bool early = overEarly->load();
        *released = true;
        opening->letGo();
        const bool back = joinedWithinAMinute(flushing, *ended);
        QVERIFY2(back, "the flush was still blocked a minute after everything it waited for was let go of: hung");
        QVERIFY2(looked, "the flush never looked whether it was over within a minute: hung");
        QVERIFY2(!early, "a flush was over while the file was not opened yet");
        QVERIFY(waited->load());
        QVERIFY(!opening->timedOut);
        QVERIFY2(toldTrue->load(), "a flush said that a file that opened was not open");
        VideoDiagnostics::record("decoder", {{"decoded", 1}});
        const std::optional<bool> flushed = flushedWithinAMinute(owner);
        QVERIFY2(flushed, flushHung);
        QVERIFY(*flushed);
        QCOMPARE(linesOf(path, "decoder"), 1);
    }

    // Outside review of 0.2.1, 5.3: a count of what was dropped that cannot be said (made, or written) leaves those
    // lines in no line of the file, and a flush that said "true" told what is not so: every line recorded is in the
    // file or counted. It says false, and the file stays open, so that what is recorded after is written as ever.
    void aFlushSaysFalseWhereTheCountOfWhatWasDroppedCouldNotBeSaid()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        const auto disk = std::make_shared<Held>();
        const auto letGo = qScopeGuard([disk] { disk->letGo(); });
        const auto owner = std::make_shared<VideoDiagnostics>(
            path, qint64{1024} * 1024,
            VideoDiagnostics::ForTests{
                .beforeWriting = [disk] { disk->waitWhileHeld(); },
                .beforeSayingDropped = [] { throw std::runtime_error("a count that cannot be said"); }});
        VideoDiagnostics& log = *owner;
        QVERIFY(log.isOpen());
        for (int index = 0; index < 3000; ++index) {
            VideoDiagnostics::record("decoder", {{"decoded", index}});
        }
        disk->letGo();
        const QString first = whyItDidNotSayFalse(owner, u"a flush said true where a count was lost"_s);
        QVERIFY2(first.isEmpty(), qPrintable(first));
        QCOMPARE(droppedSaidIn(path), 0);
        QVERIFY(log.isOpen());
        QVERIFY(linesOf(path, "decoder") > 0);
        QVERIFY(!disk->timedOut);
        // The second re-check of the outside review of 0.2.1, r5.5: it says so for good, as it says it does: a flush
        // after it, of a line recorded after it, which is written as ever, says false again (that many lines are in no
        // line of the file still), and not true.
        VideoDiagnostics::record("after", {{"index", 1}});
        const QString again = whyItDidNotSayFalse(owner, u"a flush after it said true: that count is lost still"_s);
        QVERIFY2(again.isEmpty(), qPrintable(again));
        QCOMPARE(linesOf(path, "after"), 1);
        QCOMPARE(droppedSaidIn(path), 0);
        QVERIFY(log.isOpen());
    }

    // The third re-check of the outside review of 0.2.1, t5.4: a count that could not be said is lost for good, and a
    // count said after it does not take that back. The cases around this one have every count lost; here only the
    // first is (the fault fires once), a second overflow is made after the flush that said false, its count is in the
    // file, and the flush after it says false still. (Planted: the mark of a lost count set again by the next count's
    // writing, as it stood then: true.)
    void aFlushSaysFalseStillAfterALaterCountOfWhatWasDroppedWasWritten()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        const auto firstDisk = std::make_shared<Held>();
        const auto secondDisk = std::make_shared<Held>();
        const auto round = std::make_shared<std::atomic<int>>(0);
        const auto fails = std::make_shared<std::atomic<int>>(1);
        const auto letGo = qScopeGuard([firstDisk, secondDisk] {
            firstDisk->letGo();
            secondDisk->letGo();
        });
        const auto disk = [firstDisk, secondDisk, round] {
            (round->load() == 0 ? firstDisk : secondDisk)->waitWhileHeld();
        };
        const auto owner = std::make_shared<VideoDiagnostics>(
            path, qint64{1024} * 1024,
            VideoDiagnostics::ForTests{.beforeWriting = disk, .beforeSayingDropped = [fails] {
                                           if (fails->fetch_sub(1) > 0) {
                                               throw std::runtime_error("a count that cannot be said");
                                           }
                                       }});
        VideoDiagnostics& log = *owner;
        QVERIFY(log.isOpen());
        for (int index = 0; index < 3000; ++index) {
            VideoDiagnostics::record("decoder", {{"decoded", index}});
        }
        firstDisk->letGo();
        const QString first = whyItDidNotSayFalse(owner, u"the first flush said true where a count was lost"_s);
        QVERIFY2(first.isEmpty(), qPrintable(first));
        QCOMPARE(droppedSaidIn(path), 0);
        QVERIFY2(fails->load() <= 0, "the first count was not the one that could not be said");
        // The second overflow: the disk held again, and this count is said.
        *round = 1;
        for (int index = 0; index < 3000; ++index) {
            VideoDiagnostics::record("decoder", {{"decoded", index}});
        }
        secondDisk->letGo();
        const QString second =
            whyItDidNotSayFalse(owner, u"a flush said true after a count that could not be said was lost"_s);
        QVERIFY2(second.isEmpty(), qPrintable(second));
        QVERIFY2(droppedSaidIn(path) > 0, "the second count of what was dropped was to be said");
        QVERIFY(log.isOpen());
        QVERIFY(!firstDisk->timedOut);
        QVERIFY(!secondDisk->timedOut);
    }

    // The second re-check of the outside review of 0.2.1, r5.9: nor can the count be made (formatting its line throws):
    // that is a count lost as much as one that was not written, and the flush says false, the file stays open and what
    // is recorded after is written. (The case before has the line made and its writing fail; a line that was never made
    // is written as nothing, which the file takes, and only the writer's own note that it is lost says what happened.)
    void aFlushSaysFalseWhereTheCountOfWhatWasDroppedCouldNotBeMade()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        const auto disk = std::make_shared<Held>();
        const auto letGo = qScopeGuard([disk] { disk->letGo(); });
        const auto owner = std::make_shared<VideoDiagnostics>(
            path, qint64{1024} * 1024,
            VideoDiagnostics::ForTests{
                .beforeWriting = [disk] { disk->waitWhileHeld(); },
                .beforeMakingDropped = [] { throw std::runtime_error("a count that cannot be made"); }});
        VideoDiagnostics& log = *owner;
        QVERIFY(log.isOpen());
        for (int index = 0; index < 3000; ++index) {
            VideoDiagnostics::record("decoder", {{"decoded", index}});
        }
        disk->letGo();
        const QString first = whyItDidNotSayFalse(owner, u"a flush said true where a count was lost"_s);
        QVERIFY2(first.isEmpty(), qPrintable(first));
        QCOMPARE(droppedSaidIn(path), 0);
        QVERIFY(log.isOpen());
        QVERIFY(linesOf(path, "decoder") > 0);
        QVERIFY(!disk->timedOut);
        VideoDiagnostics::record("after", {{"index", 1}});
        const QString again = whyItDidNotSayFalse(owner, u"a flush after it said true: that count is lost still"_s);
        QVERIFY2(again.isEmpty(), qPrintable(again));
        QCOMPARE(linesOf(path, "after"), 1);
    }

    // From the second reading of c7ec58c, L4: the file's times are in order. What was dropped is said once every line
    // that waited before it is written, after them (it was said ahead of up to 1023 older lines, with a later time).
    void theFilesTimesAreInOrder()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        const auto disk = std::make_shared<Held>();
        {
            const auto log = std::make_shared<VideoDiagnostics>(
                path, qint64{1024} * 1024,
                VideoDiagnostics::ForTests{.beforeWriting = [disk] { disk->waitWhileHeld(); }});
            for (int index = 0; index < 1500; ++index) {
                VideoDiagnostics::record("decoder", {{"decoded", index}});
            }
            QTest::qWait(50); // (a count said as the disk lets go has a later time than every line that waits)
            disk->letGo();
            QVERIFY2(flushedWithinAMinute(log), flushHung);
            for (int index = 0; index < 5; ++index) {
                VideoDiagnostics::record("after", {{"index", index}});
            }
            QVERIFY2(flushedWithinAMinute(log), flushHung);
        }
        const QList<QDateTime> times = timesIn(path);
        QVERIFY2(times.size() >= VideoDiagnostics::mostWaiting + 6, qPrintable(QString::number(times.size())));
        for (qsizetype at = 1; at < times.size(); ++at) {
            QVERIFY2(times[at - 1] <= times[at],
                     qPrintable(u"line %1: %2 after %3"_s.arg(at + 1).arg(times[at].toString(Qt::ISODateWithMs),
                                                                          times[at - 1].toString(Qt::ISODateWithMs))));
        }
        QCOMPARE(linesOf(path, "decoder") + droppedSaidIn(path), 1500);
        QCOMPARE(linesOf(path, "after"), 5);
    }

    // From the second reading of c7ec58c, L1: a writer whose thread cannot be begun (std::thread throws) leaves
    // diagnostics off, and nothing leaves where it is made (the program ended at its start); another can be made then.
    void aWriterWhoseThreadCannotBeBegunLeavesDiagnosticsOff()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        {
            const auto log = std::make_shared<VideoDiagnostics>(
                path, qint64{1024} * 1024, VideoDiagnostics::ForTests{.beforeStarting = [] {
                    throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
                }});
            QVERIFY(!log->isOpen());
            VideoDiagnostics::record("decoder", {{"decoded", 1}});
            QVERIFY2(flushedWithinAMinute(log), flushHung);
        }
        QVERIFY(!QFileInfo::exists(path));
        const auto after = std::make_shared<VideoDiagnostics>(path);
        QVERIFY(after->isOpen());
        VideoDiagnostics::record("decoder", {{"decoded", 2}});
        QVERIFY2(flushedWithinAMinute(after), flushHung);
        QCOMPARE(linesOf(path, "decoder"), 1);
    }

    // L2: whatever throws on the writer's thread (memory run out, a file, a test's disk) is caught there, the line it
    // was writing counted with the dropped ones, and the lines after it written as ever (it ended the program).
    void whatThrowsOnTheWritersThreadIsCaughtAndCounted()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        terminatedOnTheWriter = false;
        auto calls = std::make_shared<int>(0);
        auto before = std::make_shared<std::terminate_handler>(nullptr);
        {
            const auto log = std::make_shared<VideoDiagnostics>(
                path, qint64{1024} * 1024, VideoDiagnostics::ForTests{.beforeWriting = [calls, before] {
                    const int call = ++*calls;
                    if (call == 1) {
                        *before = std::set_terminate(&parkInstead);
                    }
                    if (call == 9) {
                        std::set_terminate(*before);
                    }
                    if (call % 3 == 0) {
                        throw std::runtime_error("a disk that throws");
                    }
                }});
            for (int index = 0; index < 9; ++index) {
                VideoDiagnostics::record("decoder", {{"decoded", index}});
            }
            // (Bounded, against a hang alone: where its thread ended or went silent, a flush would wait for ever.)
            QTRY_VERIFY_WITH_TIMEOUT(linesOf(path, "decoder") + droppedSaidIn(path) == 9 || terminatedOnTheWriter,
                                     60'000);
            QVERIFY(!terminatedOnTheWriter);
            QVERIFY2(flushedWithinAMinute(log), flushHung);
        }
        QCOMPARE(linesOf(path, "decoder"), 6);
        QCOMPARE(droppedSaidIn(path), 3);
    }

    // L5: a write that failed closes the file, and it is said closed (it was said open for ever).
    void aFileThatCannotBeWrittenIsSaidClosed()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        // (Its rotation cannot be done: what it would be renamed to is a folder.)
        QVERIFY(QDir().mkpath(path + u".1"_s));
        const auto log = std::make_shared<VideoDiagnostics>(path, 1024);
        QVERIFY(log->isOpen());
        for (int index = 0; index < 40; ++index) {
            VideoDiagnostics::record("decoder", {{"decoded", index}});
        }
        // (And a flush says so: what came after the write that failed is not in the file, nor said; outside review of
        // 0.2.1, 5.3.)
        const std::optional<bool> flushed = flushedWithinAMinute(log);
        QVERIFY2(flushed, flushHung);
        QVERIFY(!*flushed);
        QVERIFY(!log->isOpen());
    }

    // L6: the end waits atTheEndMs at the most for a disk that does not let go, and then leaves the writer's thread to
    // finish by itself: what waited is written once the disk lets go, and another writer can be had at once. Its wait
    // is seen on the case's clock, on which each of its pauses lasts three times as long as asked: it waits until its
    // bound and pauses no more after it (an end that counted its pauses, or waited on another clock, would be seen).
    void theEndWaitsForTheDiskTwoSecondsAtTheMost()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        const QString next = directory.filePath(u"next.jsonl"_s);
        const auto disk = std::make_shared<Held>();
        const auto letGo = qScopeGuard([disk] { disk->letGo(); });
        const auto log = std::make_shared<std::unique_ptr<VideoDiagnostics>>(std::make_unique<VideoDiagnostics>(
            path, qint64{1024} * 1024, VideoDiagnostics::ForTests{.beforeWriting = [disk] { disk->waitWhileHeld(); }}));
        QVERIFY((*log)->isOpen());
        for (int index = 0; index < 10; ++index) {
            VideoDiagnostics::record("decoder", {{"decoded", index}});
        }
        {
            const OnTheCasesClock clock(3);
            QElapsedTimer took;
            took.start();
            QVERIFY2(cameBack([log] { log->reset(); }), "the end hung: it waited for the disk past its bound");
            const QString went = OnTheCasesClock::boundedTo(VideoDiagnostics::atTheEndMs);
            QVERIFY2(went.isEmpty(), qPrintable(went));
            qInfo("its wait took %lld ms on the PC's own clock", static_cast<long long>(took.elapsed()));
            QVERIFY2(took.elapsed() < mostOnThePcsClockMs, qPrintable(waitedOnThePcsClock(took.elapsed())));
        }
        {
            const auto another = std::make_shared<VideoDiagnostics>(next);
            QVERIFY(another->isOpen());
            VideoDiagnostics::record("another", {{"index", 1}});
            QVERIFY2(flushedWithinAMinute(another), flushHung);
        }
        QCOMPARE(linesOf(next, "another"), 1);
        disk->letGo();
        QTRY_COMPARE_WITH_TIMEOUT(linesOf(path, "decoder"), 10, 60'000); // (against a hang alone)
        QCOMPARE(linesOf(path, "another"), 0);
    }

    // L3: at a crash, the lines that wait are written before the program ends, the nearest to the crash, which a crash
    // report needs most (they were flushed one by one before the writer's thread, and lost with it after): the crash
    // handler gives the writer's thread a while. On a clock that stands still, its wait ends by the lines written
    // alone, however long a loaded PC takes over them.
    void atACrashWhatWaitsIsWritten()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        const VideoDiagnostics log(path, qint64{1024} * 1024, {.beforeWriting = [] {
                                       std::this_thread::sleep_for(std::chrono::milliseconds(20));
                                   }});
        QVERIFY(log.isOpen());
        const OnTheCasesClock clock(0);
        for (int index = 0; index < 30; ++index) {
            VideoDiagnostics::record("decoder", {{"decoded", index}});
        }
        QVERIFY2(cameBack([] { VideoDiagnostics::writeWhatWaitsAtACrash(); }),
                 "the crash's wait hung, on a clock that stood still, with the writer's thread at work");
        QCOMPARE(linesOf(path, "decoder"), 30);
    }
    // ... and waits for a disk that does not let go atACrashMs at the most: on the case's clock, as the end's above ...
    void atACrashTheDiskIsWaitedForTwoSecondsAtTheMost()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        const auto disk = std::make_shared<Held>();
        const auto letGo = qScopeGuard([disk] { disk->letGo(); });
        const auto log = std::make_shared<VideoDiagnostics>(
            path, qint64{1024} * 1024, VideoDiagnostics::ForTests{.beforeWriting = [disk] { disk->waitWhileHeld(); }});
        QVERIFY(log->isOpen());
        for (int index = 0; index < 5; ++index) {
            VideoDiagnostics::record("decoder", {{"decoded", index}});
        }
        {
            const OnTheCasesClock clock(3);
            QElapsedTimer took;
            took.start();
            QVERIFY2(cameBack([] { VideoDiagnostics::writeWhatWaitsAtACrash(); }),
                     "the crash's wait hung: it waited for the disk past its bound");
            const QString went = OnTheCasesClock::boundedTo(VideoDiagnostics::atACrashMs);
            QVERIFY2(went.isEmpty(), qPrintable(went));
            qInfo("its wait took %lld ms on the PC's own clock", static_cast<long long>(took.elapsed()));
            QVERIFY2(took.elapsed() < mostOnThePcsClockMs, qPrintable(waitedOnThePcsClock(took.elapsed())));
        }
        disk->letGo();
        QVERIFY2(flushedWithinAMinute(log), flushHung);
    }
    // ... and on the writer's own thread (it is the one that crashed) waits for nothing: not one pause.
    void atACrashOnTheWritersOwnThreadNothingIsWaitedFor()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        auto called = std::make_shared<std::atomic<bool>>(false);
        const auto log = std::make_shared<VideoDiagnostics>(path, qint64{1024} * 1024,
                                                            VideoDiagnostics::ForTests{.beforeWriting = [called] {
                                                                if (!called->exchange(true)) {
                                                                    VideoDiagnostics::writeWhatWaitsAtACrash();
                                                                }
                                                            }});
        // (After the log: it is let go of before the log ends, whose end waits on the PC's own clock. Outside review
        // of 0.2.1.)
        const OnTheCasesClock clock(3);
        VideoDiagnostics::record("decoder", {{"decoded", 1}});
        VideoDiagnostics::record("decoder", {{"decoded", 2}});
        QVERIFY2(flushedWithinAMinute(log), flushHung);
        QVERIFY(called->load());
        QVERIFY2(OnTheCasesClock::pauses() == 0 && OnTheCasesClock::now() == 0,
                 qPrintable(u"it waited on the writer's own thread: %1 pauses, to %2 ms on the case's clock"_s
                                .arg(OnTheCasesClock::pauses())
                                .arg(OnTheCasesClock::now())));
        QCOMPARE(linesOf(path, "decoder"), 2);
    }

private:
    // A disk that is slow: the writer waits while it is held, until the case lets it go (a minute at the most, against
    // a hang alone, and then said: timedOut, which a case that holds it to the end looks at). Shared with the writer's
    // thread, which may outlive the test's own scope.
    struct Held {
        void waitWhileHeld()
        {
            std::unique_lock held(lock);
            if (!free.wait_for(held, std::chrono::seconds(60), [this] { return !holding; })) {
                timedOut = true;
            }
        }
        void letGo()
        {
            {
                const std::lock_guard held(lock);
                holding = false;
            }
            free.notify_all();
        }
        ~Held() { letGo(); }
        Held() = default;
        Held(const Held&) = delete;
        Held& operator=(const Held&) = delete;
        Held(Held&&) = delete;
        Held& operator=(Held&&) = delete;
        std::mutex lock;
        std::condition_variable free;
        bool holding = true;
        std::atomic<bool> timedOut{false};
    };
    static QList<QJsonObject> entriesOf(const QString& path)
    {
        QList<QJsonObject> entries;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            return entries;
        }
        for (const QByteArray& line : file.readAll().split('\n')) {
            if (!line.isEmpty()) {
                entries.append(QJsonDocument::fromJson(line).object());
            }
        }
        return entries;
    }
    static int linesOf(const QString& path, const char* event)
    {
        int count = 0;
        for (const QJsonObject& entry : entriesOf(path)) {
            count += entry[u"event"_s].toString() == QLatin1StringView(event) ? 1 : 0;
        }
        return count;
    }
    static int droppedSaidIn(const QString& path)
    {
        qint64 dropped = 0;
        for (const QJsonObject& entry : entriesOf(path)) {
            if (entry[u"event"_s].toString() == u"diagnostics_dropped"_s) {
                dropped += entry[u"values"_s].toObject()[u"count"_s].toInteger();
            }
        }
        return static_cast<int>(dropped);
    }
    static QList<QDateTime> timesIn(const QString& path)
    {
        QList<QDateTime> times;
        for (const QJsonObject& entry : entriesOf(path)) {
            times.append(QDateTime::fromString(entry[u"time"_s].toString(), Qt::ISODateWithMs));
        }
        return times;
    }
};
QTEST_GUILESS_MAIN(TestVideoDiagnostics)
#include "test_video_diagnostics.moc"
