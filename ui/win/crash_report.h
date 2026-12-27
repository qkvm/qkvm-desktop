#pragma once

#include <filesystem>
#include <memory>

namespace qkvm::ui {
// Best-effort summaries only: no process memory, stack contents or application
// strings are collected. A normal exit removes its unfinished-session record.
class CrashReport {
public:
    explicit CrashReport(const std::filesystem::path& directory);
    ~CrashReport();
    CrashReport(const CrashReport&) = delete;
    CrashReport& operator=(const CrashReport&) = delete;

    // What is done as well where a crash is recorded: once, after its summary is written, on the thread
    // that crashed (main: the video's diagnostics lines that wait, VideoDiagnostics::writeWhatWaitsAtACrash).
    // It is held to the crash path's rules: no lock that may be held, nothing made, no Qt, and back within
    // a few seconds.
    using AtACrash = void (*)() noexcept;
    static void alsoAtACrash(AtACrash what);

    // The program's loop is over, and what is left may be ended by force (ui::LastEnd): gets ready to have the record
    // taken away then, on the thread that ends the program, while nothing holds that up.
    void theLoopIsOver() const;
    // Ends the process by force, with nothing gone wrong: the record goes with it, as at an end by itself. Where a
    // crash is being recorded it does nothing: the process ends by that. On a thread of its own, whatever the others
    // hold: it waits for no lock and makes nothing.
    static void endTheProcess(int code);

private:
    struct State;
    std::unique_ptr<State> m_state;
};
} // namespace qkvm::ui
