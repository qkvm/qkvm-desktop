#pragma once

#include <cstdint>

#include <QtGlobal>

// What Windows says of this program's end of a line that Qt made for it, or that a line of the program's own made (Qt
// keeps its sockets to itself, and so does a line's thread): found among the process's handles, for the cases that
// count what came to this program over a line and what it took off it (test_kvmd_stream's flood, test_server_client's
// gusher). (Windows' own headers are line_ends.cpp's alone: they name `far` and `near` as nothing, which the tests
// that take this have as names of their own.)
namespace qkvm::core::testing {

// A socket of Windows' (its SOCKET), and none.
using Socket = std::uintptr_t;
inline constexpr Socket noSocket = ~Socket{0};

// The socket of this process at `ownPort` that talks to `farPort`, found among the process's handles by what Windows
// says of each. noSocket where there is none. It asks of every handle value of the process (some 260,000, a call of
// Windows' each), so a case looks once, and where nothing is found says so then, rather than looking again at every
// step. And it is not for a test program in which a thread waits on a handle opened for waiting (a pipe or a file read
// that blocks, stdin): Windows' answers of such a handle wait behind that, and the case would hang outside its own
// limit (none of the programs that take this has such a thread; outside review of 0.2.1).
Socket socketOfThisProgram(quint16 ownPort, quint16 farPort);

// What waits with Windows at that end of the line to be read: what came to it and was not taken off it. -1 where
// Windows does not say.
qint64 waitingAt(Socket end);

// What has come to that end of the line and was taken off it: Windows' count of what came (TCP_INFO's BytesIn), less
// what waits there to be read, at one moment (what waits is asked before and after the count, and the two agree). -1
// where Windows does not say, or the two never agreed.
qint64 takenOffAt(Socket end);

// Whether `message` is Windows' word, as Qt's loop on this PC has it, that something came on a socket and may be read
// (qeventdispatcher_win.cpp: WM_QT_SOCKETNOTIFIER, which is WM_USER, with Winsock's FD_READ in the low word of lParam).
// For a case that puts a line's thread aside there (lines::beforeALook).
bool saysThatMoreCame(const void* message);
// ...and Windows' word that the far end has ended a socket's line (Winsock's FD_CLOSE there).
bool saysThatItEnded(const void* message);

// Windows given `bytes` of room at that end for what comes and is not taken off it (SO_RCVBUF). Whether it took it.
bool roomAt(Socket end, int bytes);

} // namespace qkvm::core::testing
