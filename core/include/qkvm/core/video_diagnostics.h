#pragma once

#include <QString>
#include <functional>
#include <initializer_list>
#include <memory>
#include <thread>
#include <utility>

namespace qkvm::core {

// Local, bounded diagnostics. Fields are numbers only: callers cannot accidentally
// record passwords, cookies, SDP, addresses, device names or picture contents.
// One writer per process. Nothing of it waits for the disk where it is made or where a record is
// made: the line is made there (with that moment's time, under the lock the lines wait under, so
// the file's times are in order) and handed to the writer's own thread, which alone makes, opens,
// writes and closes the file; nothing recorded from the interface thread can stall it (a slow or
// full disk included). At the most mostWaiting lines wait to be written; beyond that they are
// dropped, counted, and the count said in a `diagnostics_dropped` line once every line that waited
// before is written. A line its thread could not write (memory run out, say) is counted so too. A
// writer whose thread cannot be begun leaves diagnostics off.
class VideoDiagnostics {
public:
    // For tests: `beforeStarting` on the thread that makes it, just before its writer's thread is
    // begun (one that throws: a thread that cannot be begun); `beforeWriting` on the writer's
    // thread before each line is written (a disk that is slow, or what throws there); `beforeALockIsLetGo`
    // on whichever thread is about to let go of the lock the lines wait under, each time, with it
    // still held (it may take no lock of this): a record takes that lock once and lets go of it
    // once, as it is over, and one that waited for room or for the disk let go of it before then,
    // since room is made and lines written only under it. So a case sees a record that waited at
    // all, however short its wait, and not by how long it took.
    struct ForTests {
        std::function<void()> beforeStarting = {};
        std::function<void()> beforeWriting = {};
        std::function<void()> beforeALockIsLetGo = {};
        // On the writer's thread before the count of what was dropped is written (`beforeWriting` is not called
        // for it).
        std::function<void()> beforeSayingDropped = {};
        // On the writer's thread before its file is made and opened (the outside re-check of 0.2.1, n5.4: a flush made
        // while the file is not open yet).
        std::function<void()> beforeOpening = {};
        // On the writer's thread inside the making of the line that says how many were dropped, before it is made, with
        // the writer's lock held (it takes nothing and waits for nothing): one that throws is a count that could not
        // be made (the second re-check of the outside review of 0.2.1, r5.9: a count that could not be written was the
        // only fault a case had, and one that was never made went unseen).
        std::function<void()> beforeMakingDropped = {};
        // Under the writer's lock, each time a flush looks whether it is over (as it begins, and each time what it
        // waits for moves), with what it found: so that a case knows its flush looked and had to wait, and not only
        // that its thread had started, and that none found it over before the case let go of what held it (r5.8).
        // Called with the lock held: it takes nothing and waits for nothing.
        std::function<void(bool over)> whenFlushLooks = {};
        // On the thread that ends the writer, once it has let go of the process-wide writer and before it does
        // anything more (the sixth re-check of the outside review of 0.2.1, w5.7: a writer begun here is the one that
        // is watched at a crash, and ending the one before does not turn that off).
        std::function<void()> afterLettingGoOfTheSingleton = {};
    };
    explicit VideoDiagnostics(const QString& path, qint64 maximumBytes = qint64{1024} * 1024);
    VideoDiagnostics(const QString& path, qint64 maximumBytes, ForTests forTests);
    // What waits is written first, atTheEndMs at the most (on the clock, as a crash's wait: Clock);
    // after that the writer's thread is left to finish by itself (the program is ending, and waits
    // for no disk).
    ~VideoDiagnostics();
    VideoDiagnostics(const VideoDiagnostics&) = delete;
    VideoDiagnostics& operator=(const VideoDiagnostics&) = delete;
    VideoDiagnostics(VideoDiagnostics&&) = delete;
    VideoDiagnostics& operator=(VideoDiagnostics&&) = delete;
    // Whether its file is open: not where it never opened, nor once a write that failed closed it.
    // It waits for the writer's thread to have opened it (or not), atTheEndMs at the most: for the
    // rigs and the tests, as flush() is.
    bool isOpen() const;
    // Every line recorded before it was called is in the file (or was dropped, and that said,
    // the line that says so written too) when it returns true: for a reader in this process, the
    // rigs and the tests. False where its file is not open: it never opened, or a write that
    // failed closed it, and what came after was let go of and could not be said (outside review
    // of 0.2.1, 5.3: such lines were counted written, and it said nothing of them); and false once
    // a count of what was dropped could not be said (made or written), for good: that many lines are
    // in no line of the file. It waits for its file to be opened (or not) and for the disk, so the
    // program itself never calls it.
    bool flush() const;
    static void record(const char* event, std::initializer_list<std::pair<const char*, qint64>> fields = {});
    // For the crash handler (ui/win/crash_report.cpp), on the thread that crashes: the writer's
    // thread is given atACrashMs at the most to write the lines that wait, the nearest to the
    // crash. It takes no lock, makes nothing and calls no Qt: it reads what the writer counts, and
    // sleeps. On the writer's own thread, or where no writer runs, it returns at once.
    static void writeWhatWaitsAtACrash() noexcept;

    // The two bounded waits (the end's, atTheEndMs; a crash's, atACrashMs) are bounded on a clock,
    // from when each began, and not by counting their pauses (a pause of 10 ms lasts 15 or more on
    // Windows, and much more on a loaded PC: two seconds counted so were four and a half on the
    // build box under load, 2026-11-27). They look, and pause pauseMs at the most, never past the
    // bound, until what they wait for is so or the bound is reached.
    static constexpr int pauseMs = 10;
    // For tests: the clock those waits read, in milliseconds, in place of the steady clock, and a
    // word after each pause they made, with its length. So a case tells on a clock of its own,
    // which no load stretches, how long a wait went on and whether it paused past its bound. Plain
    // functions, set before and taken away after (none: the steady clock): the crash's wait calls
    // nothing that could lock or make anything.
    struct Clock {
        qint64 (*nowMs)() = nullptr;
        void (*paused)(int ms) = nullptr;
    };
    static void clockForTests(Clock clock);

    static constexpr qsizetype mostWaiting = 1024;
    static constexpr int atTheEndMs = 2000;
    static constexpr int atACrashMs = 2000;

private:
    struct Writer;
    // The process's one writer, where there is one (under the .cpp's lock): a plain pointer, which
    // nothing destroys at the program's end; this object owns it.
    static Writer*& current();
    std::shared_ptr<Writer> m_writer;
    std::thread m_thread;
};
} // namespace qkvm::core
