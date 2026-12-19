// test_engine_stand_still: the watcher a test program of the engine begins (stand_still.h) ends a program that stands
// still, or takes longer than it is given, within the time it was given, and says what the program waited for and where
// each of its threads stood; it ends one whose own report does not come to its end all the same; and it leaves alone a
// program that goes on. The watch's decisions are tried by themselves (Deadlines, and a Watch with a clock told and an
// ender that only writes down), and the watch as it ends a program is tried on a child, which is this program again
// with an argument.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <intrin.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QTest>

#include "stand_still.h"

using namespace qkvm::engine_tests;
using namespace qkvm::engine_tests::stand_still_detail;
using namespace std::chrono_literals;

namespace {

constexpr std::int64_t second = 1'000'000; // (microseconds)

// What the two threads of the child that stands still have come to: each is in the function it stands in.
std::atomic<bool> mainIsIn{false};
std::atomic<bool> otherIsIn{false};
std::atomic<int> cameBack{0};

// Waits for what never comes, called by a function of its own name, which the report of where a thread stood must hold:
// named where the program's symbols are found, and by its place in the program where they are not (0.2.1's Arm leg:
// the programs are taken to that machine without them). That place is the one this call returns to in it, which is
// where the walk of its thread finds it: said first, by the library it is in and how far into that, as the report says
// a place it has no name for. Said here by this program's own name and where Windows put it, and not by placeInModule,
// which the report says it by: the two are compared, and one helper read twice would pass a wrong place (030c-4-F13).
__declspec(noinline) void waitHere(const char* function, std::atomic<bool>& in)
{
    auto place = reinterpret_cast<DWORD64>(_ReturnAddress());
#if defined(_M_ARM64)
    place &= 0x0000'FFFF'FFFF'FFFFULL; // (as placesOf has it)
#endif
    char path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(nullptr, path, MAX_PATH);
    const std::string_view program(path, length);
    const auto base = reinterpret_cast<DWORD64>(GetModuleHandleA(nullptr));
    char at[32] = {};
    std::snprintf(at, sizeof(at), "+0x%llx", static_cast<unsigned long long>(place - base));
    say("QKVM test child: " + std::string(function) + " stands at " +
        std::string(program.substr(program.find_last_of('\\') + 1)) + at + "\n");
    std::mutex lock;
    std::condition_variable never;
    std::unique_lock guard(lock);
    never.wait(guard, [&in] {
        in = true;
        return false;
    });
}

// (Something after the call, which never comes: the call is not the function's last, made as a jump that leaves no
// place of this function on the stack.)
__declspec(noinline) void stalledForTheTest()
{
    waitHere("stalledForTheTest", mainIsIn);
    ++cameBack;
}

__declspec(noinline) void stalledOnAnotherThreadForTheTest()
{
    SetThreadDescription(GetCurrentThread(), L"the thread of the test that waits too");
    waitHere("stalledOnAnotherThreadForTheTest", otherIsIn);
    ++cameBack;
}

// The child that stands still, in two functions on two threads. Its watch begins only once both are in them (a third
// thread begins it), so that what the report must name is there to be named, however slowly the machine made them.
// `named`: whether the report looks for the names of the functions in the program's symbols (symbolsLookedFor).
int standsStill(bool named)
{
    symbolsLookedFor = named;
    std::thread other(stalledOnAnotherThreadForTheTest);
    other.detach();
    std::thread starter([] {
        while (!mainIsIn || !otherIsIn) {
            std::this_thread::sleep_for(1ms);
        }
        // (Its own clock, which goes on a quarter of a second at each time it is read, and so at each look of the watch
        // and not by the time that goes by: a pause of this thread between beginning the watch and going to its place,
        // however long a loaded machine, or a slow report, makes it, is no time of standing still, and the words say
        // exactly the two seconds that were given, and not more by what the machine took; the sixth re-check of the
        // outside review of 0.2.1, v5.7, and the seventh, v5.7: the words were allowed as many seconds as the child
        // lived. And it goes on only once the case and the place are told: a pause before that, of eight looks, ended
        // the child with the words of none; the eighth, v5.7. The watch is the program's own.)
        static Watch watch;
        static std::atomic<bool> told{false};
        static std::atomic<std::int64_t> reads{0};
        watch.begin("the child that stands still", Limits{2s, 0s},
                    [] { return told ? reads++ * 250'000 : std::int64_t{0}; });
        watch.inCase("theCaseOfTheChild");
        watch.moved("waiting for what never comes");
        told = true;
    });
    starter.detach();
    stalledForTheTest();
    return 0;
}

// The child that moves all the time, past what it is given: its watch is told 3 s of the whole and a minute of
// standing still; it would go on for twenty seconds.
int runsLong()
{
    StandStill::begin("the child that goes on", 60s, 3s);
    StandStill::inCase("theCaseOfTheChild");
    for (int step = 0; step < 200; ++step) {
        StandStill::moved("step " + std::to_string(step));
        std::this_thread::sleep_for(100ms);
    }
    StandStill::end();
    return 0;
}

// The child that is begun late, as one is that a slow machine took long to launch, and then moves all the time: its
// watch is told 14 s of the whole, and it has run 10 of them before it is begun (the sixth re-check of the outside
// review of 0.2.1, v5.4).
int beganLate()
{
    std::this_thread::sleep_for(10s);
    StandStill::begin("the child that began late", 60s, 14s);
    StandStill::inCase("theCaseOfTheChild");
    for (int step = 0; step < 600; ++step) {
        StandStill::moved("step " + std::to_string(step));
        std::this_thread::sleep_for(100ms);
    }
    StandStill::end();
    return 0;
}

// What the children that hold the heap are at: their threads wait for their word, made before the heap is held (a
// thread made after it asks the heap for what it needs).
std::atomic<bool> holdTheHeap{false};
std::atomic<bool> heapIsLocked{false};
std::atomic<bool> askTheHeap{false};

// The thread of the child whose lock is held that writes the long text (0: none yet), and whether it has asked for room
// for that text: said by what it asks with (operator new), inside the lock of the watch's texts by then, before it
// waits for the memory that is held (the outside review of 0.3.0, part B, z5.3: said before the lock was taken, a
// writer paused on its way to it let a watcher that took that lock pass all the same).
std::atomic<DWORD> theWriter{0};
std::atomic<bool> writerIsIn{false};
const std::string writerAsks = "QKVM test child: the writer asks for room with the lock in hand\n";

// The memory this program asks for by new and gives back by delete (the watcher's texts, and every std::string): the C
// library's, under a lock of this program's own, which a child takes alone to hold it. HeapLock of the process heap is
// what a thread holding the heap was made of before, and on Windows on Arm it did not stop a block of 40,000 bytes
// from being given to another thread (0.2.1's Arm leg: the witness got its block, and the case proved nothing), where
// what the C library's allocator takes is its own business. A lock of the program's own around every block holds the
// same on every machine. (Not under the address sanitizer, whose allocator is its own: the cases say nothing of the
// heap there.)
SRWLOCK theMemory = SRWLOCK_INIT;

// Holds the memory of this program, and the process heap too, for good: what a thread that stands still holding the
// heap does to the others.
void holdTheMemory()
{
    AcquireSRWLockExclusive(&theMemory);
    HeapLock(GetProcessHeap());
}

} // namespace

#if !defined(__SANITIZE_ADDRESS__)
// (Every form of new and delete of the C++ library that is not replaced here goes to these two.)
// NOLINTNEXTLINE(misc-new-delete-overloads): the sized and array forms of delete go to this one
void* operator new(std::size_t size)
{
    if (size >= 40'000 && theWriter != 0 && GetCurrentThreadId() == theWriter && !writerIsIn.exchange(true)) {
        say(writerAsks);
    }
    AcquireSRWLockShared(&theMemory);
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory): what new gives is the C library's
    void* const block = std::malloc(size == 0 ? 1 : size);
    ReleaseSRWLockShared(&theMemory);
    if (block == nullptr) {
        throw std::bad_alloc();
    }
    return block;
}

void operator delete(void* block) noexcept
{
    AcquireSRWLockShared(&theMemory);
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory): given back to the C library
    std::free(block);
    ReleaseSRWLockShared(&theMemory);
}
#endif

namespace {

// The child that stands still while a thread of its own holds the heap: what the watcher must copy to say where it
// stood asks for memory, and the program is ended all the same (the sixth, v5.5). Its witness asks for a block of the
// size the words are, once the heap is held, and says so before and after: where it says it got it, the heap was not
// held, and the child proves nothing (the seventh, x5.8: it was ended by the same code whether the heap was held or
// not). It asks as the watcher's texts do, by new (theMemory).
int heapIsHeld()
{
    static const std::string asks = "QKVM test child: the witness asks the heap\n";
    static const std::string got = "QKVM test child: the witness got the heap\n";
    std::thread witness([] {
        while (!askTheHeap) {
            std::this_thread::sleep_for(1ms);
        }
        say(asks);
        void* const block = ::operator new(40'000);
        say(got);
        ::operator delete(block);
    });
    witness.detach();
    std::thread holder([] {
        while (!holdTheHeap) {
            std::this_thread::sleep_for(1ms);
        }
        holdTheMemory();
        heapIsLocked = true;
        Sleep(INFINITE);
    });
    holder.detach();
    StandStill::begin("the child whose heap is held", 2s);
    StandStill::inCase("theCaseOfTheChild");
    // (Words of 40,000 characters: a block of that size is not served from the heap's small-block lists, which a held
    // heap does not stop, so that the watcher's copy of them waits for what is held.)
    StandStill::moved("waiting, " + std::string(40'000, 'w'));
    // (Held only once the watcher's threads are at their work: one still on its way in asks the heap for what it needs,
    // and would wait for what is held.)
    while (!StandStill::isUnderWay()) {
        std::this_thread::sleep_for(1ms);
    }
    holdTheHeap = true;
    while (!heapIsLocked) {
        std::this_thread::sleep_for(1ms);
    }
    askTheHeap = true;
    Sleep(INFINITE);
    return 0;
}

// The child that stands still while a thread of its own, writing the text of where the program is, waits at the heap
// with the lock of that text in hand: the watcher takes no lock to find that the program stood still, and ends it all
// the same (the seventh, v5.5: it waited for that lock to look, and was held by the thread that held it). The text is
// made before the heap is held, and longer than the one the watch holds, so that writing it asks the heap for room
// there; the thread that writes it says so as it asks (writerAsks) and after, and where it says it got through, the
// heap was not held. The child's watch has a clock of its own, which stands until the writer has asked, and then goes
// on a quarter of a second at each look: the watch does not find it standing still before the writer is inside the
// lock, however long the writer was paused on its way there (z5.3). (Not under the address sanitizer, whose allocator
// is its own, and where nothing says the writer asked: the watch's own clock there.)
int lockIsHeld()
{
    static const std::string longText(40'000, 'w');
    static const std::string got = "QKVM test child: the writer got through\n";
    static Watch watch;
    static std::atomic<std::int64_t> reads{0};
#if defined(__SANITIZE_ADDRESS__)
    const Watch::Clock clock;
#else
    const Watch::Clock clock = [] { return writerIsIn ? reads++ * 250'000 : std::int64_t{0}; };
#endif
    std::thread writer([] {
        while (!askTheHeap) {
            std::this_thread::sleep_for(1ms);
        }
        theWriter = GetCurrentThreadId();
        watch.moved(longText);
        say(got);
    });
    writer.detach();
    std::thread holder([] {
        while (!holdTheHeap) {
            std::this_thread::sleep_for(1ms);
        }
        holdTheMemory();
        heapIsLocked = true;
        Sleep(INFINITE);
    });
    holder.detach();
    watch.begin("the child whose lock is held at the heap", Limits{2s, 0s}, clock);
    watch.inCase("theCaseOfTheChild");
    while (!watch.isUnderWay()) {
        std::this_thread::sleep_for(1ms);
    }
    holdTheHeap = true;
    while (!heapIsLocked) {
        std::this_thread::sleep_for(1ms);
    }
    askTheHeap = true;
    Sleep(INFINITE);
    return 0;
}

// The child that stands still and whose report does not come to its end: what writes it stands still after the first
// words, and the terminator, told as the program is ended, is given a second.
int reportHangs()
{
    static Terminator terminator(1s);
    static Watch watch;
    watch.begin("the child whose report hangs", Limits{2s, 0s}, {}, [](const Stall& stall) {
        endProgram(stall, terminator, [](const Stall& told) {
            say(wordsOf(told));
            Sleep(INFINITE);
        });
    });
    watch.inCase("theCaseOfTheChild");
    watch.moved("waiting for what never comes");
    Sleep(INFINITE);
    return 0;
}

// The child that lasts for a while, for a thread of another process to be found in.
int waitsAWhile()
{
    std::this_thread::sleep_for(60s);
    return 0;
}

struct Ran {
    int code = -1;
    bool ended = false;
    qint64 tookMs = 0;        // from the launch to its end
    qint64 firstWordsMs = -1; // from the launch to the first of what it said (none: -1): before the report's work
    QString said;
};

// This program again with `how`, at most `mostMs`. What it says is taken as it comes, and the time of the first of it
// kept: where a child ends itself, that is the moment it found it was to end, and not after the report that follows
// (the stack of each thread, the names), which takes what a machine gives it (the seventh re-check of the outside
// review of 0.2.1, x5.10: the late child's end was judged at its end, with that report in it).
Ran runChild(const char* how, int mostMs = 60'000)
{
    QProcess child;
    child.setProgram(QCoreApplication::applicationFilePath());
    child.setArguments({QString::fromLatin1(how)});
    child.setProcessChannelMode(QProcess::MergedChannels);
    QElapsedTimer launched;
    launched.start();
    child.start();
    Ran ran;
    QByteArray said;
    while (child.state() != QProcess::NotRunning && launched.elapsed() < mostMs) {
        if (child.waitForReadyRead(20)) {
            if (ran.firstWordsMs < 0) {
                ran.firstWordsMs = launched.elapsed();
            }
            said += child.readAll();
        }
    }
    if (child.state() != QProcess::NotRunning) {
        child.kill();
        child.waitForFinished();
        ran.said = QStringLiteral("(the child was not ended in %1 ms) ").arg(mostMs);
    } else {
        ran.ended = true;
    }
    ran.tookMs = launched.elapsed();
    ran.code = child.exitCode();
    said += child.readAll();
    ran.said += QString::fromLocal8Bit(said);
    return ran;
}

// The first of `words` that `text` does not hold, or none.
QString firstLacking(const QString& text, std::initializer_list<const char*> words)
{
    for (const char* word : words) {
        if (!text.contains(QLatin1StringView(word))) {
            return QString::fromLatin1(word);
        }
    }
    return {};
}

// A thread of the process `pid`, opened as the watcher opens one.
HANDLE aThreadOf(DWORD pid)
{
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return nullptr;
    }
    HANDLE found = nullptr;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Thread32First(snapshot, &entry); more != FALSE && found == nullptr;
         more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID == pid) {
            found = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE,
                               entry.th32ThreadID);
        }
    }
    CloseHandle(snapshot);
    return found;
}

// What a Watch with an ender of the test's was told: written down where the watch's thread told it.
class Told {
public:
    void add(const Stall& stall)
    {
        const std::lock_guard guard(m_lock);
        m_stalls.push_back(stall);
    }
    std::size_t count() const
    {
        const std::lock_guard guard(m_lock);
        return m_stalls.size();
    }
    Stall first() const
    {
        const std::lock_guard guard(m_lock);
        return m_stalls.empty() ? Stall{} : m_stalls.front();
    }

private:
    mutable std::mutex m_lock;
    std::vector<Stall> m_stalls;
};

// Whether `done` came true within `mostMs` (no more is waited for than a machine that is slow would take: what is
// waited for is the watch's own thread, which looks every quarter of a second).
template <typename Done>
bool within(Done done, int mostMs = 60'000)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(mostMs);
    while (!done()) {
        if (std::chrono::steady_clock::now() >= until) {
            return false;
        }
        std::this_thread::sleep_for(5ms);
    }
    return true;
}

// `more` looks of the watch at what it watches, all of them after this call.
bool looksMore(const Watch& watch, int more)
{
    const int from = watch.looks();
    return within([&] { return watch.looks() >= from + more; });
}

} // namespace

class TestStandStill : public QObject {
    Q_OBJECT
private slots:
    // A program with nothing moving for two seconds is ended by the watcher, with exit code 3: its words name the
    // program, how long (the fifth re-check of the outside review of 0.2.1, v5.7: not twenty, not none: the watch looks
    // every quarter of a second, and 15 is what a slow machine is given), what it went on to last and the case, and
    // each thread, the named one by its name, with the function it stands in: by its name where the program's symbols
    // are beside it, and by its place in the program where they are not (0.2.1's Arm leg, whose programs have none).
    void aProgramThatStandsStillIsEndedWithWordsThatSayWhere_data()
    {
        QTest::addColumn<QByteArray>("asked");
        QTest::addColumn<bool>("named");
        QTest::newRow("by the program's symbols, where they are beside it") << QByteArray("--stands-still") << true;
        QTest::newRow("by the places in the program, without symbols") << QByteArray("--stands-still-unnamed") << false;
    }
    void aProgramThatStandsStillIsEndedWithWordsThatSayWhere()
    {
        QFETCH(const QByteArray, asked);
        QFETCH(bool, named);
        const Ran ran = runChild(asked.constData());
        QVERIFY2(ran.ended, qPrintable(ran.said));
        QVERIFY2(ran.code == 3, qPrintable(QStringLiteral("exit code %1: %2").arg(ran.code).arg(ran.said)));
        const QString lacking = firstLacking(
            ran.said, {"the child that stands still stood still for ", "went on to \"waiting for what never comes\"",
                       "in the case \"theCaseOfTheChild\"", "(the thread of the test that waits too)"});
        QVERIFY2(lacking.isEmpty(), qPrintable(QStringLiteral("it does not say \"%1\": %2").arg(lacking, ran.said)));
        const QRegularExpression stood(QStringLiteral("stood still for (\\d+) s"));
        const QRegularExpressionMatch how = stood.match(ran.said);
        QVERIFY2(how.hasMatch(), qPrintable(ran.said));
        const int seconds = how.captured(1).toInt();
        const QString words = QStringLiteral("it stood still for %1 s of the 2 given, in a child that lived %2 ms");
        // (Exactly the two seconds the child's clock gave it: that clock goes on at each look of the watch, which is
        // all the time that is told, and so a report of more is one that took what the machine took of something else,
        // or added what it did not stand still for; the seventh re-check of the outside review of 0.2.1, v5.7: the
        // sixth allowed as many seconds as the child lived. The child lived, at the least, as long as eight looks of a
        // quarter of a second.)
        QVERIFY2(seconds == 2 && ran.tookMs >= 1500,
                 qPrintable(words.arg(seconds).arg(ran.tookMs) + QStringLiteral(": ") + ran.said));
        // The functions the threads stood in: named where Windows finds the program's symbols beside it.
        const QFileInfo program(QCoreApplication::applicationFilePath());
        const QString symbols =
            program.absolutePath() + QLatin1Char('/') + program.completeBaseName() + QLatin1String(".pdb");
        if (named && !QFileInfo::exists(symbols)) {
            qInfo("No symbols beside the program (%s): the functions are found by their places in it.",
                  qPrintable(symbols));
            named = false;
        }
        if (named) {
            // On the report's lines of the places, and not anywhere: each function says its own name in a line of its
            // own, which holds it whatever the report found (the outside review of 0.3.0, part B, z5.2).
            for (const char* const function : {"stalledForTheTest", "stalledOnAnotherThreadForTheTest"}) {
                const QRegularExpression told(
                    QStringLiteral("^QKVM test:     [^\\r\\n]*\\b%1\\+0x").arg(QLatin1StringView(function)),
                    QRegularExpression::MultilineOption);
                QVERIFY2(told.match(ran.said).hasMatch(),
                         qPrintable(QStringLiteral("the threads' places do not name \"%1\": %2")
                                        .arg(QLatin1StringView(function), ran.said)));
            }
            return;
        }
        // Without them: the place each said it stands at, by the program and how far into it, is a line of the report.
        const QRegularExpression standsAt(QStringLiteral("QKVM test child: (\\w+) stands at (\\S+)"));
        QStringList found;
        for (QRegularExpressionMatchIterator each = standsAt.globalMatch(ran.said); each.hasNext();) {
            const QRegularExpressionMatch one = each.next();
            const QString function = one.captured(1);
            found.append(function);
            const QString place = QRegularExpression::escape(one.captured(2));
            const QRegularExpression told(QStringLiteral("^QKVM test:     %1\\r?$").arg(place),
                                          QRegularExpression::MultilineOption);
            const QString notTold = QStringLiteral("the place %1 of %2 is not told: %3");
            QVERIFY2(told.match(ran.said).hasMatch(), qPrintable(notTold.arg(one.captured(2), function, ran.said)));
        }
        found.sort();
        QCOMPARE(found, (QStringList{QStringLiteral("stalledForTheTest"),
                                     QStringLiteral("stalledOnAnotherThreadForTheTest")}));
    }

    // A program that moves all the time and takes longer than the whole of what it is given is ended at it, with the
    // words that say so, and not those of standing still (v5.4: one that moved late and stood still after was cut by
    // CTest before its standing still ran out, and said nothing).
    void aProgramThatKeepsMovingIsEndedAtTheMostItIsGiven()
    {
        const Ran ran = runChild("--runs-long");
        QVERIFY2(ran.ended, qPrintable(ran.said));
        QVERIFY2(ran.code == 3, qPrintable(QStringLiteral("exit code %1: %2").arg(ran.code).arg(ran.said)));
        const QString lacking = firstLacking(ran.said, {"the child that goes on took ", "s, past what it is given"});
        QVERIFY2(lacking.isEmpty(), qPrintable(QStringLiteral("it does not say \"%1\": %2").arg(lacking, ran.said)));
        const QString place = firstLacking(ran.said, {"went on last to \"step ", "in the case \"theCaseOfTheChild\""});
        QVERIFY2(place.isEmpty(), qPrintable(QStringLiteral("it does not say \"%1\": %2").arg(place, ran.said)));
        QVERIFY2(!ran.said.contains(QLatin1StringView("stood still")), qPrintable(ran.said));
    }

    // What a program took before its watch is counted from what its own code has run on the steady clock at the least,
    // whatever the system's clock says of its launch (the seventh re-check of the outside review of 0.2.1, v5.4: a
    // launch of 23 s, and the system's clock set back by as much as it took, charged none of it, and CTest, at 120 s,
    // came before the watch's 100); and not more than a minute over it, where the clock was set forward.
    void theAgeChargedIsNeverLessThanWhatTheProgramHasRunNorAMinuteMoreThanThat()
    {
        // The clock set back by as much as the launch took:
        QCOMPARE(chargedAgeUs(0, 23 * second), 23 * second);
        QCOMPARE(chargedAgeUs(-5 * second, 23 * second), 23 * second);
        // An ordinary launch (seven seconds of the loader), and one the clock has no say in:
        QCOMPARE(chargedAgeUs(30 * second, 23 * second), 30 * second);
        QCOMPARE(chargedAgeUs(23 * second, 23 * second), 23 * second);
        // The clock set forward by a day, and a steady reading that is before (none):
        QCOMPARE(chargedAgeUs(86'400 * second, 23 * second), 83 * second);
        QCOMPARE(chargedAgeUs(5 * second, -3 * second), 5 * second);
        // What it is charged against a total of 100 s, a program whose watch begins after a launch of 23 s that the
        // system's clock set back to none of it is ended with 77 s left, as CTest, which counted all of them, reaches
        // it.
        const Deadlines late(Limits{0s, 100s, std::chrono::microseconds(chargedAgeUs(0, 23 * second))}, 1'000'000'000);
        QCOMPARE(late.at(1'000'000'000 + 77 * second - 1), Deadlines::Why::none);
        QCOMPARE(late.at(1'000'000'000 + 77 * second), Deadlines::Why::tookTooLong);
        // The program's own: not less than it has run by the steady clock, and as it is made, within its minute.
        const std::int64_t ranBefore = qkvm::base::steadyNowUs() - theProgramBeganAtUs;
        const std::int64_t age = processAgeUs();
        const QString younger = QStringLiteral("the age %1 is less than the %2 it has run").arg(age).arg(ranBefore);
        QVERIFY2(age >= ranBefore, qPrintable(younger));
        QVERIFY(age <= qkvm::base::steadyNowUs() - theProgramBeganAtUs + loaderMostUs);
    }

    // A program that was begun late is ended when the whole of what it is given is over counted from the program's
    // launch, as CTest counts it, and not from the watch's beginning (the sixth re-check of the outside review of
    // 0.2.1, v5.4: the child lives 10 s before its watch and has 14 s in all; it is ended a few seconds after, and not
    // after 14 more).
    void aProgramBegunLateIsEndedAtTheMostItIsGivenFromItsLaunch()
    {
        const Ran ran = runChild("--began-late", 60'000);
        QVERIFY2(ran.ended, qPrintable(ran.said));
        QVERIFY2(ran.code == 3, qPrintable(QStringLiteral("exit code %1: %2").arg(ran.code).arg(ran.said)));
        const QString lacking = firstLacking(ran.said, {"the child that began late took ", "s, past what it is given"});
        QVERIFY2(lacking.isEmpty(), qPrintable(QStringLiteral("it does not say \"%1\": %2").arg(lacking, ran.said)));
        // (By the first of what it said, which it says as it finds it is to end, and not by its end, which comes after
        // the report of where each thread stood, and takes what the machine gives it; the seventh, x5.10.)
        QVERIFY2(ran.firstWordsMs >= 13'000 && ran.firstWordsMs < 19'000,
                 qPrintable(QStringLiteral("the child said it was ended after %1 ms (it lived %2): %3")
                                .arg(ran.firstWordsMs)
                                .arg(ran.tookMs)
                                .arg(ran.said)));
    }

    // A program that stands still while a thread of its own holds the heap is ended all the same: the watcher arms the
    // end of the program before it copies the texts it reports (the sixth, v5.5), and the end comes `reportWithin`
    // after.
    void aProgramThatStandsStillWithTheHeapHeldIsEndedAllTheSame()
    {
        const Ran ran = runChild("--heap-is-held", 60'000);
        QVERIFY2(ran.ended, qPrintable(ran.said));
        QVERIFY2(ran.code == 3, qPrintable(QStringLiteral("exit code %1: %2").arg(ran.code).arg(ran.said)));
#if !defined(__SANITIZE_ADDRESS__)
        // (The heap was held: its witness asked, and was not given, in all the time it took to end the child; the
        // seventh re-check of the outside review of 0.2.1, x5.8. Not under the address sanitizer, whose allocator is
        // not the process heap: holding that holds nothing of it, and the witness is given what it asks for.)
        QVERIFY2(ran.said.contains(QLatin1StringView("the witness asks the heap")), qPrintable(ran.said));
        QVERIFY2(!ran.said.contains(QLatin1StringView("the witness got the heap")),
                 qPrintable(QStringLiteral("the heap was not held: ") + ran.said));
#endif
    }

    // ...and while a thread of the program is held at the heap inside the lock of the watch's texts, which the watcher
    // takes none to look (the seventh, v5.5: it waited for it to look at all, and was held with that thread, and the
    // program was ended by nothing before CTest's limit).
    void aProgramThatStandsStillWithTheWatchsLockHeldAtTheHeapIsEndedAllTheSame()
    {
        const Ran ran = runChild("--lock-is-held", 40'000);
        QVERIFY2(ran.ended, qPrintable(ran.said));
        QVERIFY2(ran.code == 3, qPrintable(QStringLiteral("exit code %1: %2").arg(ran.code).arg(ran.said)));
#if !defined(__SANITIZE_ADDRESS__)
        // (As above, x5.8: the writer asked, with the lock in hand, and was not given room; not under the address
        // sanitizer, where the heap that is held is not the allocator's.)
        QVERIFY2(ran.said.contains(QLatin1StringView("the writer asks for room with the lock in hand")),
                 qPrintable(ran.said));
        QVERIFY2(!ran.said.contains(QLatin1StringView("the writer got through")),
                 qPrintable(QStringLiteral("the heap was not held: ") + ran.said));
#endif
    }

    // A program that stands still while what writes the words of its ending stands still too is ended all the same, by
    // what was told to end it (v5.5: its first words are there, and then nothing, and the program is gone within the
    // seconds the terminator was given, and not at CTest's limit).
    void aProgramWhoseReportDoesNotComeToItsEndIsEndedAllTheSame()
    {
        const Ran ran = runChild("--report-hangs", 40'000);
        QVERIFY2(ran.ended, qPrintable(ran.said));
        QVERIFY2(ran.code == 3, qPrintable(QStringLiteral("exit code %1: %2").arg(ran.code).arg(ran.said)));
        QVERIFY2(ran.said.contains(QLatin1StringView("the child whose report hangs stood still for ")),
                 qPrintable(ran.said));
    }

    // A thread that was found by its number is looked at only if it is of this process (v5.3: Windows may give the
    // number of one that ended to a thread of another process, and that one would be held still, and its stack read).
    void aThreadOfAnotherProcessIsNotOfThisOne()
    {
        QProcess child;
        child.setProgram(QCoreApplication::applicationFilePath());
        child.setArguments({QStringLiteral("--waits-a-while")});
        child.start();
        QVERIFY(child.waitForStarted(60'000));
        const HANDLE theirs = aThreadOf(static_cast<DWORD>(child.processId()));
        QVERIFY2(theirs != nullptr, "no thread of the child to open");
        const bool ofThis = isOfThisProcess(theirs);
        const DWORD theirId = GetThreadId(theirs);
        CloseHandle(theirs);
        // ...and the walker that looks at the threads it is given leaves such a thread alone, and looks at one of this
        // process (the sixth re-check of the outside review of 0.2.1, w5.8: the case tried the decision alone).
        std::atomic<bool> release{false};
        std::thread mine([&release] {
            while (!release) {
                std::this_thread::sleep_for(1ms);
            }
        });
        const DWORD myId = GetThreadId(mine.native_handle());
        std::vector<DWORD> held;
        const std::vector<DWORD> looked = sayWhereTheThreadsAre({myId, theirId}, &held);
        release = true;
        mine.join();
        const bool lookedAtMine = looked == std::vector<DWORD>{myId};
        // (None but a thread of this process was held still for the look, either: the walker checks whose it is before
        // it holds one, and not after; the seventh re-check of the outside review of 0.2.1, w5.8: the ids it said were
        // the same where it held the other process's thread still for a moment first. Written down by placesOf as it
        // holds one: the eighth, w5.8.)
        const bool heldOnlyMine = held == std::vector<DWORD>{myId};
        child.kill();
        child.waitForFinished();
        QVERIFY2(!ofThis, "a thread of another process was taken for one of this");
        QVERIFY2(lookedAtMine, "the walker looked at a thread of another process, or not at one of this");
        QVERIFY2(heldOnlyMine, "the walker held a thread of another process still, or none of this one");
        QVERIFY(isOfThisProcess(GetCurrentThread()));
    }

    // What the watch decides, at the very moments: standing still at the limit and not before, movement given back,
    // the whole of the time at its own limit and before standing still where both are so, and none where a limit is 0.
    void whatTheDeadlinesSayAtTheLimits()
    {
        constexpr std::int64_t began = 1'000'000'000;
        Deadlines both(Limits{10s, 100s}, began);
        QCOMPARE(both.at(began), Deadlines::Why::none);
        QCOMPARE(both.at(began + 10 * second - 1), Deadlines::Why::none);
        QCOMPARE(both.at(began + 10 * second), Deadlines::Why::stoodStill);
        QCOMPARE(both.stoodUs(began + 10 * second), 10 * second);
        both.moved(began + 9 * second);
        QCOMPARE(both.at(began + 19 * second - 1), Deadlines::Why::none);
        QCOMPARE(both.at(began + 19 * second), Deadlines::Why::stoodStill);
        // (Why, and how long it stood and ran, of one reading: what the words say: the eighth re-check of the outside
        // review of 0.2.1, y5.6.)
        const Deadlines::Seen stood = both.seen(began + 19 * second);
        QCOMPARE(stood.why, Deadlines::Why::stoodStill);
        QCOMPARE(stood.stoodUs, 10 * second);
        QCOMPARE(stood.ranUs, 19 * second);
        QCOMPARE(both.seen(began + 19 * second - 1).why, Deadlines::Why::none);
        // (A movement told late does not take the last one back.)
        both.moved(began + 5 * second);
        QCOMPARE(both.stoodUs(began + 12 * second), 3 * second);
        // A program that ran 30 s before it was watched has 70 of its 100 left (the sixth, v5.4).
        const Deadlines late(Limits{0s, 100s, std::chrono::microseconds(30 * second)}, began);
        QCOMPARE(late.at(began + 70 * second - 1), Deadlines::Why::none);
        QCOMPARE(late.at(began + 70 * second), Deadlines::Why::tookTooLong);
        QCOMPARE(late.ranUs(began + 70 * second), 100 * second);
        // The whole of the time: where it moved a moment ago, and where it stood too (the first is told).
        both.moved(began + 100 * second - 1);
        QCOMPARE(both.at(began + 100 * second - 1), Deadlines::Why::none);
        QCOMPARE(both.at(began + 100 * second), Deadlines::Why::tookTooLong);
        QCOMPARE(both.ranUs(began + 100 * second), 100 * second);
        QCOMPARE(both.at(began + 500 * second), Deadlines::Why::tookTooLong);

        // No limit of the whole: however long it moves.
        Deadlines onlyStill(Limits{10s, 0s}, began);
        onlyStill.moved(began + 1000 * second);
        QCOMPARE(onlyStill.at(began + 1005 * second), Deadlines::Why::none);
        QCOMPARE(onlyStill.at(began + 1010 * second), Deadlines::Why::stoodStill);
        // No limit of standing still: only the whole.
        Deadlines onlyWhole(Limits{0s, 5s}, began);
        QCOMPARE(onlyWhole.at(began + 5 * second - 1), Deadlines::Why::none);
        QCOMPARE(onlyWhole.at(began + 5 * second), Deadlines::Why::tookTooLong);
        Deadlines none(Limits{0s, 0s}, began);
        QCOMPARE(none.at(began + 100000 * second), Deadlines::Why::none);
        // (Not begun: nothing to end.)
        QCOMPARE(Deadlines().at(100000 * second), Deadlines::Why::none);
    }

    // A watch whose program moves is not ended while it moves, however long that goes on past the time it may stand
    // still, and is ended when it then stands still for that time and not before: the clock is the test's, so that no
    // time is waited for, and the ender writes down (v5.7: nothing here depends on how quickly a thread is run).
    void aWatchIsNotEndedWhileItsProgramMovesAndIsEndedWhereItStandsStill()
    {
        std::atomic<std::int64_t> now{5 * second};
        Told told;
        Watch watch;
        watch.begin(
            "the program of the test", Limits{10s, 0s}, [&now] { return now.load(); },
            [&told](const Stall& stall) { told.add(stall); });
        watch.inCase("theCaseOfTheTest");
        for (int step = 0; step < 6; ++step) {
            now += 6 * second;
            watch.moved("step " + std::to_string(step));
            QVERIFY(looksMore(watch, 1));
        }
        // 36 s went by, none of the steps stood still for 10.
        QCOMPARE(told.count(), std::size_t{0});
        now += 9 * second;
        QVERIFY(looksMore(watch, 2));
        QCOMPARE(told.count(), std::size_t{0});
        now += 1 * second;
        QVERIFY2(within([&told] { return told.count() > 0; }), "the watch did not end the program that stood still");
        const Stall stall = told.first();
        QCOMPARE(stall.why, Deadlines::Why::stoodStill);
        QCOMPARE(stall.program, std::string("the program of the test"));
        QCOMPARE(stall.inCase, std::string("theCaseOfTheTest"));
        QCOMPARE(stall.where, std::string("step 5"));
        QCOMPARE(stall.stoodUs, 10 * second);
        QCOMPARE(told.count(), std::size_t{1}); // (told once: an ender that comes back ends the watching)
    }

    // The same program, moving the whole time, is ended where it has taken what it was given, at the second it does.
    void aWatchEndsAProgramThatTakesLongerThanItIsGivenThoughItMoves()
    {
        std::atomic<std::int64_t> now{5 * second};
        Told told;
        Watch watch;
        watch.begin(
            "the program of the test", Limits{10s, 100s}, [&now] { return now.load(); },
            [&told](const Stall& stall) { told.add(stall); });
        watch.inCase("theCaseOfTheTest");
        for (int step = 0; step < 16; ++step) { // 96 s
            now += 6 * second;
            watch.moved("step " + std::to_string(step));
        }
        QVERIFY(looksMore(watch, 2));
        QCOMPARE(told.count(), std::size_t{0});
        now += 6 * second; // 102 s
        watch.moved("step 16");
        QVERIFY2(within([&told] { return told.count() > 0; }), "the watch did not end the program that took too long");
        const Stall stall = told.first();
        QCOMPARE(stall.why, Deadlines::Why::tookTooLong);
        QVERIFY2(stall.ranUs >= 100 * second, qPrintable(QString::number(stall.ranUs)));
        QCOMPARE(told.count(), std::size_t{1});
    }

    // A watch that is ended lets go of its thread and tells nothing; one that is begun again watches from its own
    // beginning, and not from what went by while none watched.
    void aWatchThatIsEndedTellsNothingAndOneBegunAgainWatchesAnew()
    {
        std::atomic<std::int64_t> now{0};
        Told told;
        Watch watch;
        const auto clock = [&now] { return now.load(); };
        const auto ender = [&told](const Stall& stall) { told.add(stall); };
        watch.begin("the first", Limits{10s, 0s}, clock, ender);
        QVERIFY(looksMore(watch, 2));
        watch.end();
        now += 50 * second; // (while none watched)
        watch.begin("the second", Limits{10s, 0s}, clock, ender);
        QVERIFY(looksMore(watch, 2));
        QCOMPARE(told.count(), std::size_t{0});
        now += 10 * second;
        QVERIFY2(within([&told] { return told.count() > 0; }), "the watch begun again did not end the program");
        const Stall stall = told.first();
        QCOMPARE(stall.program, std::string("the second"));
        QCOMPARE(stall.stoodUs, 10 * second);
        watch.end();
        watch.end(); // (twice: nothing to let go of the second time)
        QCOMPARE(told.count(), std::size_t{1});
    }
};

// NOLINTNEXTLINE(bugprone-exception-escape): (a test program's main: what throws in it ends it, as a failed check does)
int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--stands-still") {
        return standsStill(true);
    }
    if (argc == 2 && std::string_view(argv[1]) == "--stands-still-unnamed") {
        return standsStill(false);
    }
    if (argc == 2 && std::string_view(argv[1]) == "--runs-long") {
        return runsLong();
    }
    if (argc == 2 && std::string_view(argv[1]) == "--began-late") {
        return beganLate();
    }
    if (argc == 2 && std::string_view(argv[1]) == "--heap-is-held") {
        return heapIsHeld();
    }
    if (argc == 2 && std::string_view(argv[1]) == "--lock-is-held") {
        return lockIsHeld();
    }
    if (argc == 2 && std::string_view(argv[1]) == "--report-hangs") {
        return reportHangs();
    }
    if (argc == 2 && std::string_view(argv[1]) == "--waits-a-while") {
        return waitsAWhile();
    }
    QCoreApplication app(argc, argv);
    TestStandStill test;
    return QTest::qExec(&test, argc, argv);
}
#include "test_stand_still.moc"
