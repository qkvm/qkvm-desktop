#pragma once

// A test program of the engine that stands still, or takes too long, ends itself inside CTest's limit and says where it
// stood.
//
// The gate of 2026-12-04 lost test_engine_realtime to CTest's two minutes: its log held the line of its first case's
// beginning and nothing after, so that nobody could say what it had waited for (a device, a file, a thread, the
// machine). Every wait of that program is bounded and says "hung" where it comes to its end; what is not bounded is
// what it asks Windows for and the engine's own ending of a scene. This is for those: the program tells the watcher
// where it went on to (a case that began, a wait it is about to make), and where nothing has moved for `stillFor`, or
// the program has run `mostFor` whole (the fifth re-check of the outside review of 0.2.1, v5.4: a program that moved
// late and then stood still was cut by CTest before its standing still ran out), the watcher says what it was and which
// case it was in, and where each thread of the process stood (the functions, and the
// thread's name where it has one), and ends the program with exit code 3, the one of every test program that fails a
// check (base/tests/quiet_failures.cpp). CTest then says Failed, with these words, and not only Timeout.
//
// Threads are looked at one at a time, held still for the look and let go of at once, and walked by the unwinder's
// tables, which take no memory: a thread that holds the heap's lock is no hindrance. The names are found afterwards.
// The words are written by the thread that found the program stood still, and where that one is held (the heap, the
// symbols), a thread made at the beginning ends the program all the same, `reportWithin` after it was told (v5.5). The
// watcher takes no lock of the watch's to find that a program stood still: a thread that was held at the heap with it
// in hand (writing a longer text of where it was) held the watcher too, where it had to take it to look (the seventh
// re-check of the outside review of 0.2.1, v5.5).
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <dbghelp.h>
#include <tlhelp32.h>
#pragma comment(lib, "dbghelp.lib")

#include <qkvm/base/clock.h>

namespace qkvm::engine_tests {

namespace stand_still_detail {

// The exit code of a program that failed a check: abort()'s, as base/tests/quiet_failures.cpp ends them.
constexpr UINT endedProgram = 3;
// How many functions of each thread are told.
constexpr std::size_t deepest = 24;

// The thread ids of this process.
inline std::vector<DWORD> threadsOfThisProcess()
{
    std::vector<DWORD> ids;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return ids;
    }
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Thread32First(snapshot, &entry); more != FALSE; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID == GetCurrentProcessId()) {
            ids.push_back(entry.th32ThreadID);
        }
    }
    CloseHandle(snapshot);
    return ids;
}

// When this program's own code began, on the steady clock: made as its first dynamic initialization is, which is before
// any of its code that tells time. (What went before that is the loader's, and is told by the system's clock below.)
inline const std::int64_t theProgramBeganAtUs = base::steadyNowUs();

// How long this process has lived, as Windows keeps its time of creation and the system's clock now says (microseconds;
// none where it cannot be read). That clock may be set between the two: back, and the age is less than it was, none at
// the least; forward, and it is more (a virtual PC's, brought to the host's time as it starts).
inline std::int64_t ageBySystemClockUs()
{
    FILETIME created{};
    FILETIME exited{};
    FILETIME inKernel{};
    FILETIME inUser{};
    FILETIME now{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &inKernel, &inUser) == FALSE) {
        return 0;
    }
    GetSystemTimeAsFileTime(&now);
    const auto ticks = [](const FILETIME& time) {
        return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    };
    const std::uint64_t age = ticks(now) > ticks(created) ? ticks(now) - ticks(created) : 0;
    return static_cast<std::int64_t>(std::min<std::uint64_t>(age / 10, std::uint64_t{86'400} * 1'000'000));
}

// The most the loader's work, before the program's own code, is counted at: a launch that took more than a minute
// before its code began is cut by CTest, whatever is counted here.
constexpr std::int64_t loaderMostUs = std::int64_t{60} * 1'000'000;

// What a program took before it began its watch (Limits::alreadyRun, the sixth re-check of the outside review of 0.2.1,
// v5.4), from the system's clock's age of the process and from what its own code has run on the steady clock: the
// second is a floor that no setting of the system's clock moves, and the first is no more than the loader's minute over
// it (the seventh, v5.4: a clock set back by the time a slow launch took charged none of it).
inline std::int64_t chargedAgeUs(std::int64_t bySystemClockUs, std::int64_t byProgramUs)
{
    const std::int64_t floor = std::max<std::int64_t>(0, byProgramUs);
    return std::clamp(bySystemClockUs, floor, floor + loaderMostUs);
}

inline std::int64_t processAgeUs()
{
    return chargedAgeUs(ageBySystemClockUs(), base::steadyNowUs() - theProgramBeganAtUs);
}

// One step of the unwinder from `at`, or false where what it reads is not to be read here: the walk ends there, and not
// the program. (A stack that is not of this process, whose addresses mean nothing here: the walker never holds such a
// thread still, and a case that plants that is told so by its own words and not by a crash; the eighth re-check of the
// outside review of 0.2.1, w5.8.)
inline bool unwound(DWORD64 base, DWORD64 at, PRUNTIME_FUNCTION function, CONTEXT* context)
{
    __try {
        PVOID handlerData = nullptr;
        DWORD64 establisher = 0;
        static_cast<void>(
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, at, function, context, &handlerData, &establisher, nullptr));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The places of one thread, innermost first, by the unwinder's tables: no memory is asked for, so that a thread held
// still with the heap's lock in hand is no hindrance to this. Its own count. `held`, where a test gives one, is told
// the id of the thread this held still, by this as it lets it go, and not by a statement of the caller's beside the
// call (the eighth re-check of the outside review of 0.2.1, w5.8: the call could be moved before the check of whose
// thread it is, and what the caller wrote down was the same).
inline std::size_t placesOf(HANDLE thread, std::array<DWORD64, deepest>& places, std::vector<DWORD>* held = nullptr)
{
    CONTEXT context{};
    context.ContextFlags = CONTEXT_FULL;
    std::size_t count = 0;
    if (SuspendThread(thread) == static_cast<DWORD>(-1)) {
        return 0;
    }
    if (GetThreadContext(thread, &context) != FALSE) {
        for (; count < places.size(); ++count) {
#if defined(_M_ARM64)
            // (Without the authentication code in the upper bits, which an address of this process has none of.)
            constexpr DWORD64 address = 0x0000'FFFF'FFFF'FFFFULL;
            const DWORD64 pc = context.Pc & address;
            if (pc == 0) {
                break;
            }
            places[count] = pc;
            // The table is asked for the place, and the unwinder walks from the place, both of the same address: the
            // one of the call itself in a caller's frame (a return address is the instruction after the call, and a
            // call that is a function's last one has it in the next function: the fifth re-check of the outside review
            // of 0.2.1, v5.10). The place that is told is the return address as it stands.
            const DWORD64 at = count == 0 ? pc : pc - 4;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(at, &base, nullptr);
            if (function == nullptr) {
                context.Pc = context.Lr; // a function that keeps no frame: its return address is still in LR
            } else if (!unwound(base, at, function, &context)) {
                ++count;
                break;
            }
#else
            if (context.Rip == 0) {
                break;
            }
            places[count] = context.Rip;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &base, nullptr);
            if (function == nullptr) {
                // A function that keeps no frame: its return address is at the top of the stack.
                DWORD64 back = 0;
                SIZE_T read = 0;
                if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(context.Rsp), &back,
                                      sizeof(back), &read) == FALSE ||
                    read != sizeof(back)) {
                    ++count;
                    break;
                }
                context.Rip = back;
                context.Rsp += sizeof(back);
            } else if (!unwound(base, context.Rip, function, &context)) {
                ++count;
                break;
            }
#endif
        }
    }
    ResumeThread(thread);
    // (Written down once it goes on again, by this one that held it: nothing here takes a lock while it is held still,
    // as a checked build's vector takes one of the C library's, which the thread may hold. The review of the eighth
    // re-check's fixes, N6.)
    if (held != nullptr) {
        held->push_back(GetThreadId(thread));
    }
    return count;
}

// Whether the names of the functions are looked for in the program's symbols. A test's, to see what the report says
// where there are none, as on a machine the program is taken to without them (0.2.1's Arm leg): the library and how
// far into it, which a test can check against the place its own code stands at (placeInModule).
inline std::atomic<bool> symbolsLookedFor{true};

// What stands at an address, by the library it is in and how far into that (none where it is in none).
inline std::string placeInModule(DWORD64 address)
{
    HMODULE module = nullptr;
    char path[MAX_PATH] = {};
    char text[400] = {};
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(address), &module) != FALSE &&
        GetModuleFileNameA(module, path, MAX_PATH) != 0) {
        const char* last = std::strrchr(path, '\\');
        std::snprintf(text, sizeof(text), "%s+0x%llx", last != nullptr ? last + 1 : path,
                      static_cast<unsigned long long>(address - reinterpret_cast<DWORD64>(module)));
        return text;
    }
    return {};
}

// What stands at an address: the function and how far into it, or the library and how far into that.
inline std::string nameOf(DWORD64 address)
{
    const HANDLE process = GetCurrentProcess();
    alignas(SYMBOL_INFO) char room[sizeof(SYMBOL_INFO) + 256] = {};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(room);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 255;
    DWORD64 into = 0;
    char text[400] = {};
    if (symbolsLookedFor && SymFromAddr(process, address, &into, symbol) != FALSE) {
        std::snprintf(text, sizeof(text), "%s+0x%llx", static_cast<const char*>(symbol->Name),
                      static_cast<unsigned long long>(into));
        return text;
    }
    if (std::string place = placeInModule(address); !place.empty()) {
        return place;
    }
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(address));
    return text;
}

// The name a thread was given (SetThreadDescription), or none.
inline std::string nameOfThread(HANDLE thread)
{
    PWSTR wide = nullptr;
    std::string name;
    if (SUCCEEDED(GetThreadDescription(thread, &wide)) && wide != nullptr) {
        const int length = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
        if (length > 1) {
            name.assign(static_cast<std::size_t>(length - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wide, -1, name.data(), length, nullptr, nullptr);
        }
    }
    if (wide != nullptr) {
        LocalFree(wide);
    }
    return name;
}

// One text on stderr, written by Windows itself and not by the C library: a thread of the program that is stuck holding
// the library's lock of stderr (a test's own writing) does not hold this up.
inline void say(const std::string& text)
{
    const HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
    if (out == nullptr || out == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}

// The names are found by the program's own symbols; the libraries it loads later are added as it looks. Where the
// program's symbols are: beside it (Release says only the file's name of them, /PDBALTPATH, and dbghelp looks in the
// working folder, which is not where the program is). Made as the words are written, and not as the watch begins: what
// it asks of Windows is no hindrance to a program that does not stand still (the fifth re-check of the outside review
// of 0.2.1, v5.5).
inline void startSymbols()
{
    if (!symbolsLookedFor) {
        return;
    }
    char folder[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(nullptr, folder, MAX_PATH);
    char* const lastSlash = std::strrchr(folder, '\\');
    if (length == 0 || length >= MAX_PATH || lastSlash == nullptr) {
        folder[0] = '\0';
    } else {
        *lastSlash = '\0';
    }
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(GetCurrentProcess(), folder[0] != '\0' ? folder : nullptr, TRUE);
}

// Whether a thread that was opened by its number is of this process. A thread that ended since the list of them was
// made may have given its number to one of another process, and the one opened is looked at (held still, its stack
// read) only if it is of this one (the fifth re-check of the outside review of 0.2.1, v5.3).
inline bool isOfThisProcess(HANDLE thread)
{
    return GetProcessIdOfThread(thread) == GetCurrentProcessId();
}

// Says, on stderr, where each of the threads `ids` but the caller's own stands, and which it said it of (the sixth
// re-check of the outside review of 0.2.1, w5.8: a test gives it the number of a thread of another process and sees
// that it is left alone, as the walker's own use of what v5.3 decides, and not that decision alone). `held`, where a
// test gives one, is told each thread that is held still for the look, as it is: a thread that is only opened and let
// go of, but not said, is held none (the seventh, w5.8: the check could be moved after the holding, and the ids said
// would be the same).
inline std::vector<DWORD> sayWhereTheThreadsAre(const std::vector<DWORD>& ids, std::vector<DWORD>* held = nullptr)
{
    std::vector<DWORD> said;
    startSymbols();
    SymRefreshModuleList(GetCurrentProcess());
    const DWORD own = GetCurrentThreadId();
    for (const DWORD id : ids) {
        if (id == own) {
            continue;
        }
        const HANDLE thread =
            OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
        if (thread == nullptr) {
            continue;
        }
        if (!isOfThisProcess(thread)) {
            CloseHandle(thread);
            continue;
        }
        std::array<DWORD64, deepest> places{};
        const std::size_t count = placesOf(thread, places, held);
        const std::string name = nameOfThread(thread);
        std::string words = "QKVM test:   thread " + std::to_string(id);
        if (!name.empty()) {
            words += " (" + name + ")";
        }
        words += ":\n";
        for (std::size_t at = 0; at < count; ++at) {
            words += "QKVM test:     " + nameOf(places[at]) + "\n";
        }
        say(words);
        said.push_back(id);
        CloseHandle(thread);
    }
    return said;
}

// ...and of each thread of this process.
inline void sayWhereTheThreadsAre()
{
    static_cast<void>(sayWhereTheThreadsAre(threadsOfThisProcess()));
}

// How long a program may take: where nothing moved for `stillFor` it stood still; `mostFor` (none: 0) it may take
// whole, moving or not (the fifth re-check of the outside review of 0.2.1, v5.4: a program that moved at second 50 of
// CTest's 120 and then stood still was cut by CTest at 120, and not by the 75 s of standing still, which ended at 125).
struct Limits {
    std::chrono::seconds stillFor{75};
    std::chrono::seconds mostFor{0};
    // How long the program had run when it was begun: counted in `mostFor` (the sixth re-check of the outside review of
    // 0.2.1, v5.4: CTest's limit counts from the program's launch, and a launch that took ten seconds or more before
    // the watch was begun is a loss of as much of what is left).
    std::chrono::microseconds alreadyRun{0};
};

// When a program is to be ended, by a clock that is told (microseconds, steady): the watch's decision by itself, so
// that a test can ask it at the very moments, with no thread and no waiting (v5.7). What moves it is one number that no
// lock guards, so that the thread that decides never waits for a thread of the program (the seventh, v5.5).
class Deadlines {
public:
    enum class Why : std::uint8_t { none, stoodStill, tookTooLong };

    Deadlines() = default;
    Deadlines(Limits limits, std::int64_t nowUs) { begin(limits, nowUs); }
    ~Deadlines() = default;
    Deadlines(const Deadlines&) = delete;
    Deadlines& operator=(const Deadlines&) = delete;
    Deadlines(Deadlines&&) = delete;
    Deadlines& operator=(Deadlines&&) = delete;

    // (Not while another thread asks or tells: the watch begins it before its thread is made.)
    void begin(Limits limits, std::int64_t nowUs)
    {
        m_stillUs = std::chrono::duration_cast<std::chrono::microseconds>(limits.stillFor).count();
        m_mostUs = std::chrono::duration_cast<std::chrono::microseconds>(limits.mostFor).count();
        m_beganUs = nowUs - limits.alreadyRun.count();
        m_movedUs = nowUs;
    }
    // Any thread, at any time: no lock, no memory.
    void moved(std::int64_t nowUs)
    {
        std::int64_t last = m_movedUs.load();
        while (nowUs > last && !m_movedUs.compare_exchange_weak(last, nowUs)) {
        }
    }
    std::int64_t stoodUs(std::int64_t nowUs) const { return nowUs - m_movedUs.load(); }
    std::int64_t ranUs(std::int64_t nowUs) const { return nowUs - m_beganUs; }
    // Why it is to be ended now, or none, and how long it stood still and ran then: of one reading of the movement, so
    // that one told between the decision and the words does not make them say it stood still for none, or for less (the
    // eighth re-check of the outside review of 0.2.1, y5.6). Taking too long goes before standing still, where both are
    // so.
    struct Seen {
        Why why = Why::none;
        std::int64_t stoodUs = 0;
        std::int64_t ranUs = 0;
    };
    Seen seen(std::int64_t nowUs) const
    {
        Seen now{Why::none, stoodUs(nowUs), ranUs(nowUs)};
        if (m_mostUs > 0 && now.ranUs >= m_mostUs) {
            now.why = Why::tookTooLong;
        } else if (m_stillUs > 0 && now.stoodUs >= m_stillUs) {
            now.why = Why::stoodStill;
        }
        return now;
    }
    Why at(std::int64_t nowUs) const { return seen(nowUs).why; }

private:
    std::int64_t m_stillUs = 0;
    std::int64_t m_mostUs = 0;
    std::int64_t m_beganUs = 0;
    std::atomic<std::int64_t> m_movedUs{0};
};

// What a program that is ended was at.
struct Stall {
    std::string program;
    std::string inCase;
    std::string where;
    Deadlines::Why why = Deadlines::Why::none;
    std::int64_t stoodUs = 0;
    std::int64_t ranUs = 0;
};

inline std::string wordsOf(const Stall& stall)
{
    const std::string last = "\"" + stall.where + "\", in the case \"" + stall.inCase + "\"";
    const std::string ended =
        " It is ended here, so that its log says where it stood, and not only that its time ran out.\n";
    if (stall.why == Deadlines::Why::tookTooLong) {
        return "QKVM test: " + stall.program + " took " + std::to_string(stall.ranUs / 1'000'000) +
               " s, past what it is given, and is not done: it went on last to " + last + "." + ended;
    }
    return "QKVM test: " + stall.program + " stood still for " + std::to_string(stall.stoodUs / 1'000'000) +
           " s: nothing moved since it went on to " + last + "." + ended;
}

// How long the words (and the threads' places) are given to be written before the program is ended all the same.
constexpr std::chrono::milliseconds reportWithin{10'000};

// Ends the program `within` after it is told to, and not before: a thread of its own, made while the program is well
// (it was begun by it), which waits on two Windows events and asks for no memory when it is told (SetEvent). The words
// of a program that stood still are written by the thread that found it so, and that thread may stand still too, in
// the heap, or in the library that finds the names, or at the lock of stderr: the program is ended by this one
// all the same, inside CTest's limit (the fifth re-check of the outside review of 0.2.1, v5.5).
class Terminator {
public:
    explicit Terminator(std::chrono::milliseconds within)
        : m_within(static_cast<DWORD>(within.count())), m_armed(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
          m_over(CreateEventW(nullptr, TRUE, FALSE, nullptr))
    {
        m_thread = std::thread([this] { run(); });
    }
    ~Terminator()
    {
        SetEvent(m_over);
        m_thread.join();
        CloseHandle(m_armed);
        CloseHandle(m_over);
    }
    Terminator(const Terminator&) = delete;
    Terminator& operator=(const Terminator&) = delete;
    Terminator(Terminator&&) = delete;
    Terminator& operator=(Terminator&&) = delete;

    // The program is to be ended `within` from now (any thread, no memory asked for).
    void arm() { SetEvent(m_armed); }
    // Whether its thread is past its start and waits to be told (a test's: where the program's memory is to be held,
    // that thread must not still be on its way in; the sixth re-check of the outside review of 0.2.1, v5.5).
    bool isWaiting() const { return m_waiting.load(); }

private:
    void run()
    {
        const HANDLE first[2] = {m_armed, m_over};
        m_waiting = true;
        if (WaitForMultipleObjects(2, first, FALSE, INFINITE) != WAIT_OBJECT_0) {
            return; // (not told: the program went on to its end)
        }
        if (WaitForSingleObject(m_over, m_within) == WAIT_TIMEOUT) {
            TerminateProcess(GetCurrentProcess(), endedProgram);
        }
    }

    const DWORD m_within;
    const HANDLE m_armed;
    const HANDLE m_over;
    std::atomic<bool> m_waiting{false};
    std::thread m_thread;
};

// What is written of a program that is ended: the words, and then where each thread stood.
inline void tellWhere(const Stall& stall)
{
    say(wordsOf(stall));
    sayWhereTheThreadsAre();
}

// The program ended: the terminator told first, the report made, and the program ended here when it is. A report that
// does not come to its end is ended by the terminator, `within` after it was told.
[[noreturn]] inline void endProgram(const Stall& stall, Terminator& terminator,
                                    const std::function<void(const Stall&)>& report)
{
    terminator.arm();
    report(stall);
    TerminateProcess(GetCurrentProcess(), endedProgram);
    std::abort(); // (TerminateProcess does not return to its own process)
}

class Watch {
public:
    using Clock = std::function<std::int64_t()>;
    using Ender = std::function<void(const Stall&)>;

    Watch() : m_wake(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~Watch()
    {
        end();
        CloseHandle(m_wake);
    }
    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;
    Watch(Watch&&) = delete;
    Watch& operator=(Watch&&) = delete;

    // `clock`, and `ender`, are a test's (the watch's own: the steady clock, and endProgram); an ender that returns
    // ends the watching, and not the program.
    void begin(std::string program, Limits limits, Clock clock = {}, Ender ender = {})
    {
        end();
        {
            const std::lock_guard guard(m_lock);
            m_program = std::move(program);
            m_case.clear();
            m_where = "the start";
        }
        m_clock = std::move(clock);
        if (ender) {
            m_ender = std::move(ender);
        } else {
            m_terminator = std::make_unique<Terminator>(reportWithin);
            m_ender = [this](const Stall& stall) { endProgram(stall, *m_terminator, tellWhere); };
        }
        m_deadlines.begin(limits, nowUs());
        m_looks = 0;
        m_stopping = false;
        ResetEvent(m_wake);
        m_thread = std::thread([this] { watch(); });
    }

    void end()
    {
        m_stopping = true;
        SetEvent(m_wake);
        if (m_thread.joinable()) {
            m_thread.join();
        }
        m_terminator.reset(); // (the default ender's: the one that ends the program)
    }

    // That the program moved is told first, with no lock, and the text of where it is after: a thread that is held at
    // the lock of the texts, or in writing them, has moved all the same, and the watcher never waits for it (the
    // seventh re-check of the outside review of 0.2.1, v5.5).
    void inCase(const char* name)
    {
        m_deadlines.moved(nowUs());
        const std::lock_guard guard(m_lock);
        m_case = name != nullptr ? name : "";
        m_where = "the case's beginning";
    }

    void moved(const std::string& where)
    {
        m_deadlines.moved(nowUs());
        const std::lock_guard guard(m_lock);
        m_where = where;
    }

    // How many times the watch has looked at what it watches (a test's: it waits for some, where its clock is told).
    int looks() const { return m_looks.load(); }

    // Whether the watch has looked once and the thread that ends the program waits to be told (a test's: before the
    // heap is held, so that no thread of the watcher is still on its way in).
    bool isUnderWay() const
    {
        const std::lock_guard guard(m_lock);
        return m_looks > 0 && m_terminator != nullptr && m_terminator->isWaiting();
    }

private:
    std::int64_t nowUs() const { return m_clock ? m_clock() : base::steadyNowUs(); }

    // The lock of the texts, taken where it is free within a short while. A thread that holds it for longer is held
    // somewhere itself (at the heap, say), and the watcher does not wait for it: what it would have told of that thread
    // it tells as not known.
    bool takeTheTexts()
    {
        for (int tries = 0; tries < 50; ++tries) {
            if (m_lock.try_lock()) {
                return true;
            }
            Sleep(2);
        }
        return false;
    }

    void watch()
    {
        // (Woken by the end of the watch, and not by a lock: the thread that looks takes none to do it, so that no
        // thread of the program, held in a lock of the watch's, holds it too; the seventh, v5.5.)
        while (!m_stopping) {
            WaitForSingleObject(m_wake, 250);
            if (m_stopping) {
                return;
            }
            ++m_looks;
            const std::int64_t now = nowUs();
            const Deadlines::Seen seen = m_deadlines.seen(now); // (one reading: y5.6)
            if (seen.why == Deadlines::Why::none) {
                continue;
            }
            // (The program's end is armed before anything is copied: the texts below ask for memory, and a thread that
            // stands still holding the heap would hold this one at the first of them, past CTest's limit; the sixth
            // re-check of the outside review of 0.2.1, v5.5.)
            if (m_terminator) {
                m_terminator->arm();
            }
            Stall stall{m_program, {}, {}, seen.why, seen.stoodUs, seen.ranUs};
            if (takeTheTexts()) {
                const std::lock_guard guard(m_lock, std::adopt_lock);
                stall.inCase = m_case;
                stall.where = m_where;
            } else {
                stall.inCase = "(not known: a thread of the program was holding its words)";
                stall.where = "(not known)";
            }
            const Ender ender = m_ender;
            ender(stall);
            return; // (an ender that came back: the watching is over)
        }
    }

    mutable std::mutex m_lock; // m_case and m_where
    const HANDLE m_wake;
    std::thread m_thread;
    std::string m_program;
    std::string m_case;
    std::string m_where;
    Clock m_clock;
    Ender m_ender;
    std::unique_ptr<Terminator> m_terminator;
    Deadlines m_deadlines;
    std::atomic<int> m_looks{0};
    std::atomic<bool> m_stopping{true};
};

inline Watch& theWatch()
{
    static Watch watch;
    return watch;
}

} // namespace stand_still_detail

// What a test program of the engine does of it: begins in its initTestCase, tells where it goes on (inCase from its
// init(), moved before each wait that has no end of its own, and at each step of a long one), and ends in its
// cleanupTestCase. Told nothing, it does nothing.
class StandStill {
public:
    // `stillFor`: how long nothing may move before the program is ended; `mostFor`: how long it may take whole, where
    // that is to be held (0: not); both well inside CTest's limit of it, with room for the words.
    static void begin(std::string program, std::chrono::seconds stillFor, std::chrono::seconds mostFor = {})
    {
        const std::chrono::microseconds alreadyRun(stand_still_detail::processAgeUs());
        stand_still_detail::theWatch().begin(std::move(program), {stillFor, mostFor, alreadyRun});
    }
    static void end() { stand_still_detail::theWatch().end(); }
    // Whether the watch and what ends the program are at their work (a test's).
    static bool isUnderWay() { return stand_still_detail::theWatch().isUnderWay(); }
    static void inCase(const char* name) { stand_still_detail::theWatch().inCase(name); }
    // Any thread: the case went on to `where` (what it waits for, or what it has done).
    static void moved(const std::string& where) { stand_still_detail::theWatch().moved(where); }
};

} // namespace qkvm::engine_tests
