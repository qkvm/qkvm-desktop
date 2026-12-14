#include "held_in_the_clear.h"

#include <atomic>
#include <chrono>
#include <thread>

#include <QByteArray>
#include <QVariant>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
// (After those two.)
#include <mstcpip.h>

namespace qkvm::core::testing {

namespace {

// Whether Windows says that the other end of this connection has everything that was sent on it, `sent` bytes: all out,
// none in flight (SIO_TCP_INFO), asked again until `withinMs` has passed. On loopback that is the caller's socket
// having them, to be read at once, and not only this socket having handed them to Windows. False where Windows cannot
// say.
bool theOtherEndHas(SOCKET connection, quint64 sent, int withinMs)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(withinMs);
    for (;;) {
        DWORD version = 0;
        TCP_INFO_v0 info{};
        DWORD returned = 0;
        // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): Winsock's own types
        const int asked = WSAIoctl(connection, SIO_TCP_INFO, &version, sizeof version, &info, sizeof info, &returned,
                                   nullptr, nullptr);
        // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
        if (asked != 0 || returned < sizeof info) {
            return false;
        }
        if (info.BytesOut >= sent && info.BytesInFlight == 0) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= until) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

class Held final : public QTcpServer {
public:
    int said() const { return m_said.load(); }

protected:
    void incomingConnection(qintptr handle) override
    {
        // (Its words first, on the socket Windows has just handed over; Qt's socket for it only then.)
        const QByteArray first = property("saysFirst").toByteArray();
        qsizetype at = 0;
        while (at < first.size()) {
            const int sent =
                ::send(static_cast<SOCKET>(handle), first.constData() + at, static_cast<int>(first.size() - at), 0);
            if (sent <= 0) {
                break;
            }
            at += sent;
        }
        // Counted once the caller's end has them, as Windows says (the second re-check of the outside review of 0.2.1,
        // r2.7: counted at the send, a case that went by it slept a fixed 20 ms for them to be there). Never counted
        // where they were not all sent, or Windows did not say so within a minute: a case then fails by its own wait.
        if (!first.isEmpty() && at == first.size() &&
            theOtherEndHas(static_cast<SOCKET>(handle), static_cast<quint64>(first.size()), 60'000)) {
            m_said.fetch_add(1);
        }
        QTcpServer::incomingConnection(handle);
    }

private:
    std::atomic<int> m_said{0};
};

} // namespace

std::unique_ptr<QTcpServer> heldInTheClear(const QHostAddress& address, quint16 port)
{
    if (address.protocol() != QAbstractSocket::IPv4Protocol || !address.isLoopback()) {
        return nullptr;
    }
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        return nullptr;
    }
    const SOCKET listening =
        WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (listening == INVALID_SOCKET) {
        return nullptr;
    }
    const BOOL decides = TRUE;
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(address.toIPv4Address());
    at.sin_port = htons(port);
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): Winsock's own types
    const bool listens = setsockopt(listening, SOL_SOCKET, SO_CONDITIONAL_ACCEPT,
                                    reinterpret_cast<const char*>(&decides), sizeof decides) == 0 &&
                         bind(listening, reinterpret_cast<const sockaddr*>(&at), sizeof at) == 0 &&
                         listen(listening, SOMAXCONN) == 0;
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    auto server = std::make_unique<Held>();
    if (!listens || !server->setSocketDescriptor(static_cast<qintptr>(listening))) {
        closesocket(listening);
        return nullptr;
    }
    return server;
}

int saidFirstTo(const QTcpServer& server)
{
    const auto* const held = dynamic_cast<const Held*>(&server);
    return held == nullptr ? 0 : held->said();
}

} // namespace qkvm::core::testing
