// signer_far_away.h's word with Windows: which program a line on this PC's own address comes from; and the hook of the
// program's fetcher that finds the place a refused asking names.

#include "signer_far_away.h"

#include <QMutex>
#include <QMutexLocker>
#include <QUrl>
#include <QtEndian>

#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

#include <qkvm/core/certificate_fetches.h>

#include <winsock2.h>
// (After winsock2.h, which it leans on.)
#include <iphlpapi.h>
#pragma comment(lib, "iphlpapi.lib")

namespace qkvm::core::testing {

namespace {

struct Places {
    QMutex mutex;
    QList<std::shared_ptr<AskedAtAPlace>> all;
    bool hooked = false;
};

Places& thePlaces()
{
    static Places places;
    return places;
}

// Said by the program's fetcher, on the thread Windows asks on, for each asking it refuses: counted at the place whose
// port it names, and held there while that place holds one and stands (two minutes at the most).
void askedAt(const QString& address)
{
    const int port = QUrl(address).port();
    std::shared_ptr<AskedAtAPlace> place;
    {
        Places& places = thePlaces();
        const QMutexLocker locked(&places.mutex);
        for (const auto& one : places.all) {
            if (port > 0 && std::ranges::find(one->ports, static_cast<quint16>(port)) != one->ports.end()) {
                place = one;
                break;
            }
        }
    }
    if (place == nullptr) {
        return;
    }
    std::unique_lock<std::mutex> locked(place->mutex);
    ++place->asked;
    place->addresses.append(address);
    if (!place->holds || place->over) {
        return;
    }
    if (place->toldFirst > 0) {
        --place->toldFirst;
        return;
    }
    ++place->held;
    place->gone.wait_for(locked, std::chrono::minutes(2), [&place] { return place->over; });
    --place->held;
}

} // namespace

void keepAskedAt(const std::shared_ptr<AskedAtAPlace>& place)
{
    Places& places = thePlaces();
    const QMutexLocker locked(&places.mutex);
    places.all.append(place);
    if (!std::exchange(places.hooked, true)) {
        fetches::whileRefusing(askedAt);
    }
}

void forgetAskedAt(const std::shared_ptr<AskedAtAPlace>& place)
{
    Places& places = thePlaces();
    const QMutexLocker locked(&places.mutex);
    places.all.removeAll(place);
}

qint64 programOfALine(quint16 theirPort, quint16 ourPort)
{
    // (Asked again where the table grew between asking its size and reading it.)
    for (int again = 0; again < 4; ++again) {
        ULONG size = 0;
        GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
        std::vector<MIB_TCPROW_OWNER_PID> rows(size / sizeof(MIB_TCPROW_OWNER_PID) + 16);
        size = static_cast<ULONG>(rows.size() * sizeof(MIB_TCPROW_OWNER_PID));
        const DWORD said = GetExtendedTcpTable(rows.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
        if (said == ERROR_INSUFFICIENT_BUFFER) {
            continue;
        }
        if (said != NO_ERROR) {
            return 0;
        }
        // (The table is its count and its rows after it, as Windows lays it out in what it was given.)
        const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(rows.data());
        for (DWORD at = 0; at < table->dwNumEntries; ++at) {
            const MIB_TCPROW_OWNER_PID& row =
                table->table[at]; // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
            // (Each port in the low two bytes, in the network's order.)
            if (qFromBigEndian(static_cast<quint16>(row.dwLocalPort)) == theirPort &&
                qFromBigEndian(static_cast<quint16>(row.dwRemotePort)) == ourPort) {
                return row.dwOwningPid;
            }
        }
        return 0;
    }
    return 0;
}

} // namespace qkvm::core::testing
