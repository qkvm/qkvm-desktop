#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string>

#include <windows.h>

#include "../win/crash_report.h"
#include "../win/last_end.h"

namespace {
// Where what is done as well at a crash says that it ran (its name made before anything crashes: nothing is
// made then).
std::array<wchar_t, 1024> ranAt{};
// The very last of a program (below), each side waiting for what the other did and for no time: what ends the process
// has begun; the thread that is stuck holds what it holds, or a crash is being recorded; and the process was to end.
std::atomic<bool> slow{false};
std::atomic<bool> begun{false};
std::atomic<bool> ready{false};
std::atomic<bool> asked{false};

void waitFor(const std::atomic<bool>& what) noexcept
{
    while (!what)
        Sleep(1);
}

void endWhenReady(int code)
{
    begun = true;
    waitFor(ready);
    qkvm::ui::CrashReport::endTheProcess(code);
    asked = true;
}

void sayItRan() noexcept
{
    if (slow) {
        ready = true;
        waitFor(asked);
    }
    const HANDLE file =
        CreateFileW(ranAt.data(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(file, "ran", 3, &written, nullptr);
    CloseHandle(file);
}
} // namespace

// Dedicated disposable child, never the application or an owner's profile.
int wmain(int count, wchar_t* arguments[])
{
    if (count != 3)
        return 2;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    const std::wstring ran = std::wstring(arguments[1]) + L"\\at-a-crash.ran";
    if (ran.size() >= ranAt.size())
        return 2;
    std::ranges::copy(ran, ranAt.begin());
    const qkvm::ui::CrashReport report{std::filesystem::path(arguments[1])};
    qkvm::ui::CrashReport::alsoAtACrash(&sayItRan);
    const std::wstring mode(arguments[2]);
    // As the program ends (main.cpp): its loop is over, and all of its own; and then its very last is stuck, with the
    // process's heap held, or crashes, before it is ended by force or as it is.
    if (mode.starts_with(L"last-")) {
        report.theLoopIsOver();
        slow = mode == L"last-exception-as-it-is-ended";
        {
            qkvm::ui::LastEnd last(std::chrono::milliseconds(0), &endWhenReady);
            last.with(7);
        }
        waitFor(begun);
        if (mode == L"last-stuck") {
            HeapLock(GetProcessHeap());
            ready = true;
            Sleep(INFINITE);
        }
        RaiseException(0xe0424b56, EXCEPTION_NONCONTINUABLE, 0, nullptr);
    }
    if (mode == L"exception")
        RaiseException(0xe0424b56, EXCEPTION_NONCONTINUABLE, 0, nullptr);
    if (mode == L"terminate")
        std::terminate();
    if (mode == L"abort")
        std::abort();
    if (mode == L"interrupted")
        TerminateProcess(GetCurrentProcess(), 3);
    if (mode == L"normal-after-its-loop")
        report.theLoopIsOver();
    return mode.starts_with(L"normal") ? 0 : 2;
}
