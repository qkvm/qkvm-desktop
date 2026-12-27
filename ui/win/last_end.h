#pragma once

#include <chrono>
#include <functional>
#include <optional>

namespace qkvm::ui {

// The very last of the program: all of it is over and put down, and only the end of Qt's own is left. Qt waits there
// for every name that Windows is looking up for it, and gives up none it began: on a network that answers nothing,
// Windows is about one for 12 s (measured on Windows 10), and the program would be there that long with no window, its
// files in use. So what is left has `within`, and then the process ends, with the code the program was to end with.
// Made right after Qt's application, so that it goes right before it.
//
// Qt's end also waits for what the program is still writing (base::WriteUnderWay: the screen watches' history and
// pictures, the wrong-password counts), on a disk that took longer than the program's own end waits. That is not cut in
// two: it has `writing` more, from `within` on. No longer: where a disk or a share answers nothing, the program is not
// there for as long as that takes.
class LastEnd {
public:
    // `end`: what ends the process; none: TerminateProcess of this one (a test's own in a test).
    explicit LastEnd(std::chrono::milliseconds within = std::chrono::seconds(1), std::function<void(int)> end = {},
                     std::chrono::milliseconds writing = std::chrono::seconds(30));
    // From here on the time runs, where the program's loop is over (with). It is not stopped: what ends by itself
    // before takes the thread that waits along.
    ~LastEnd();
    LastEnd(const LastEnd&) = delete;
    LastEnd& operator=(const LastEnd&) = delete;
    LastEnd(LastEnd&&) = delete;
    LastEnd& operator=(LastEnd&&) = delete;

    // The program's loop is over, and this is what it ends with; given back. (An end before there was one asked
    // nobody for anything, and is held to no time.)
    int with(int code);

private:
    std::chrono::milliseconds m_within;
    std::chrono::milliseconds m_writing;
    std::function<void(int)> m_end;
    std::optional<int> m_code;
};

} // namespace qkvm::ui
