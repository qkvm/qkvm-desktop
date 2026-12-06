#include "line_ends.h"

#include <winsock2.h>
// (After winsock2.h, which it leans on.)
#include <mstcpip.h>

namespace qkvm::core::testing {

Socket socketOfThisProgram(quint16 ownPort, quint16 farPort)
{
    for (std::uintptr_t value = 4; value < (std::uintptr_t{1} << 20); value += 4) {
        // (A socket is a pipe to Windows; anything else is passed over before it is asked as a socket.)
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): a handle is a number, and every one is tried
        if (GetFileType(reinterpret_cast<HANDLE>(value)) != FILE_TYPE_PIPE) {
            continue;
        }
        const auto candidate = static_cast<SOCKET>(value);
        sockaddr_in at{};
        int length = static_cast<int>(sizeof(at));
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Winsock takes every address as a sockaddr
        if (getsockname(candidate, reinterpret_cast<sockaddr*>(&at), &length) != 0 || at.sin_family != AF_INET ||
            ntohs(at.sin_port) != ownPort) {
            continue;
        }
        sockaddr_in to{};
        length = static_cast<int>(sizeof(to));
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): as above
        if (getpeername(candidate, reinterpret_cast<sockaddr*>(&to), &length) == 0 && ntohs(to.sin_port) == farPort) {
            return candidate;
        }
    }
    return noSocket;
}

bool saysThatMoreCame(const void* message)
{
    const auto* const msg = static_cast<const MSG*>(message);
    return msg != nullptr && msg->message == static_cast<UINT>(WM_USER) && WSAGETSELECTEVENT(msg->lParam) == FD_READ;
}

bool saysThatItEnded(const void* message)
{
    const auto* const msg = static_cast<const MSG*>(message);
    return msg != nullptr && msg->message == static_cast<UINT>(WM_USER) && WSAGETSELECTEVENT(msg->lParam) == FD_CLOSE;
}

qint64 waitingAt(Socket end)
{
    u_long waiting = 0;
    return ioctlsocket(static_cast<SOCKET>(end), FIONREAD, &waiting) == 0 ? static_cast<qint64>(waiting) : -1;
}

qint64 takenOffAt(Socket end)
{
    // What waits there before Windows' count of what came and after it: where the two agree, nothing came and nothing
    // was taken between, and the count is exact. Else again, a few times. (One look of each, as it was, was low by what
    // came between: megabytes, where Windows had much room at this end and this thread was put aside between the two.
    // Outside review of 0.2.1.)
    for (int tries = 0; tries < 100; ++tries) {
        TCP_INFO_v0 info{};
        DWORD version = 0;
        DWORD got = 0;
        u_long before = 0;
        u_long after = 0;
        if (ioctlsocket(static_cast<SOCKET>(end), FIONREAD, &before) != 0 ||
            WSAIoctl(static_cast<SOCKET>(end), SIO_TCP_INFO, &version, static_cast<DWORD>(sizeof(version)), &info,
                     static_cast<DWORD>(sizeof(info)), &got, nullptr, nullptr) != 0 ||
            ioctlsocket(static_cast<SOCKET>(end), FIONREAD, &after) != 0) {
            return -1;
        }
        if (before == after) {
            return static_cast<qint64>(info.BytesIn) - static_cast<qint64>(after);
        }
    }
    return -1;
}

bool roomAt(Socket end, int bytes)
{
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Winsock takes every option as bytes
    return ::setsockopt(static_cast<SOCKET>(end), SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bytes),
                        static_cast<int>(sizeof(bytes))) == 0;
}

} // namespace qkvm::core::testing
