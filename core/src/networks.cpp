#include <qkvm/core/networks.h>

#include <winsock2.h>

#include <ws2ipdef.h>

#include <windows.h>

#include <iphlpapi.h>
#include <netioapi.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cwchar>
#include <iterator>
#include <memory>
#include <span>
#include <utility>

#include <QHash>
#include <QHostAddress>
#include <QJsonValue>
#include <QLocale>
#include <QStringList>
#include <QUuid>
#include <QtEndian>

#include <qkvm/core/kvmd_answers.h>

using namespace Qt::StringLiterals;

namespace qkvm::core::networks {
namespace {

// An address of the internet's that is nobody's (RFC 5737): the way out is looked up by it. Nothing is sent there.
constexpr quint32 somewhereElse = 0xC0000201U; // 192.0.2.1
// The longest a name or a description of Windows' is shown, in one line, and what was typed is said again.
constexpr qsizetype longestName = 80;
constexpr qsizetype longestSaid = 40;

quint32 maskFor(int prefix)
{
    return prefix <= 0 ? 0U : 0xffffffffU << (32 - std::min(prefix, 32));
}

struct FreesTable {
    void operator()(void* table) const { FreeMibTable(table); }
};

struct ClosesKey {
    void operator()(HKEY key) const { RegCloseKey(key); }
};

template <std::size_t Size>
QString oneLine(const WCHAR (&text)[Size])
{
    const auto length = static_cast<qsizetype>(wcsnlen(std::data(text), Size));
    return kvmd::plain(QJsonValue(QString::fromWCharArray(std::data(text), length)), longestName);
}

base::Error invalid(const QString& message)
{
    return {"invalid", message.toStdString()};
}

// Whether an adapter is this PC's way to a network, and not one into somebody else's: a real one, or the switch in a
// card's place (hereOf leaves `ofASwitch` to no other).
bool isThisPcsOwn(const Interface& one)
{
    return !one.isVirtual || one.ofASwitch;
}

// Whether the network an address of this PC is in is listed: RFC 1918's, and one of the shared space where an adapter
// of its own is in it (a carrier's). A tailnet's is not: it lists its machines itself. Nor is a link-local one.
bool isListed(const Interface& one)
{
    const Space space = spaceOf(one.address);
    return !one.loopback && (space == Space::Ten || space == Space::OneSevenTwo || space == Space::OneNineTwo ||
                             (space == Space::Shared && isThisPcsOwn(one)));
}

// Whether an adapter has taken over a card's MAC address (networks.h, hereOf).
bool isInTheirPlace(const Interface& one, const QList<Card>& cards)
{
    return !one.mac.isEmpty() && std::ranges::any_of(cards, [&one](const Card& card) {
        return card.mac == one.mac || card.permanentMac == one.mac;
    });
}

// Whether the cards are all under something else: one is up, and none has an address (a link-local one is none).
bool areUnderASwitch(const QList<Card>& cards, const QList<Interface>& there)
{
    return !cards.isEmpty() && std::ranges::all_of(there, [](const Interface& one) {
        return one.isVirtual || one.loopback || spaceOf(one.address) == Space::LinkLocal;
    });
}

// The address of the adapter of its own this PC is on the internet with, or would be without its VPN (networks.h,
// hereOf).
std::optional<quint32> mainOf(std::optional<quint32> out, const QList<Interface>& there)
{
    std::optional<std::pair<quint64, quint32>> preferred; // (the smallest metric, and of two alike the first address)
    for (const Interface& one : there) {
        if (one.loopback || !isThisPcsOwn(one) || !one.wayOut || spaceOf(one.address) == Space::LinkLocal) {
            continue;
        }
        if (one.address == out) {
            return out;
        }
        const std::pair here{*one.wayOut, one.address};
        preferred = preferred ? std::min(*preferred, here) : here;
    }
    return preferred ? std::optional(preferred->second) : std::nullopt;
}

// Why the network at `main` is not ticked at first; empty where it is.
QString whyNoneIsMain(std::optional<quint32> main)
{
    if (!main) {
        // (Not that there is no such adapter: it may be there, without an address or a way out.)
        return u"No network is ticked for you: none is known to lead to the internet by this PC's own network adapter. "
               "Tick one, or type one."_s;
    }
    const QString around = networkOf(*main, aroundPrefix).text();
    switch (spaceOf(*main)) {
    case Space::Shared:
        return u"No network is ticked for you: %1 is in the range carriers and tailnets use (100.64.0.0/10), and other "
               "people's devices may be on it."_s.arg(around);
    case Space::None:
        return u"The main network of this PC (%1) is not looked through: it is in none of the private ranges "
               "(10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 100.64.0.0/10)."_s.arg(around);
    default:
        return {};
    }
}

// The names of the interfaces on one network, each once, and whether it is a virtual one.
using Names = QList<std::pair<QString, bool>>;

QString inOneLine(const Names& names, bool allVirtual)
{
    QStringList said;
    for (const auto& [name, isVirtual] : names) {
        said.append(isVirtual && !allVirtual ? u"%1 (virtual)"_s.arg(name) : name);
    }
    return said.join(u", "_s);
}

QList<Network> ownNetworks(std::optional<quint32> main, const QList<Interface>& there)
{
    QList<Network> listed;
    QList<Names> names; // of each of them
    QList<Interface> inOrder = there;
    static_cast<void>(std::stable_partition(inOrder.begin(), inOrder.end(),
                                            [main](const Interface& one) { return one.address == main; }));
    for (const Interface& one : std::as_const(inOrder)) {
        if (!isListed(one)) {
            continue;
        }
        const Range whole = networkOf(one.address, one.prefix);
        const Range around = networkOf(one.address, aroundPrefix);
        Network made;
        made.main = one.address == main;
        made.sizeUnknown = one.prefix > 30;
        // As large as it is; but the main one, which nobody ticked, is no larger than the 254 around this PC.
        made.range =
            made.sizeUnknown || whole.all() > (made.main ? around.all() : quint64{mostAround}) ? around : whole;
        made.address = one.address;
        made.isVirtual = one.isVirtual;
        made.about = one.about;
        if (whole.all() > made.range.all()) {
            made.partOf = whole;
        }
        auto same = std::ranges::find(listed, made.range, &Network::range);
        const bool isNew = same == listed.end();
        if (isNew) {
            listed.append(made);
            names.append(Names());
            same = std::prev(listed.end());
        }
        // Two ways into one network, its cable and its Wi-Fi: virtual where both are.
        Names& itsNames = names[std::distance(listed.begin(), same)];
        const bool isKnown =
            std::ranges::any_of(itsNames, [&one](const auto& known) { return known.first == one.name; });
        if (!one.name.isEmpty() && !isKnown) {
            itsNames.append({one.name, one.isVirtual});
        }
        if (isNew) {
            continue;
        }
        if (!made.isVirtual) {
            same->isVirtual = false;
            same->about.clear();
        }
        same->sizeUnknown = same->sizeUnknown && made.sizeUnknown;
    }
    for (qsizetype at = 0; at < listed.size(); ++at) {
        listed[at].name = inOneLine(names.at(at), listed.at(at).isVirtual);
    }
    listed.resize(std::min(listed.size(), mostListed));
    return listed;
}

// A MAC address as Windows hands it over: so many of its bytes.
QByteArray macOf(std::span<const UCHAR> bytes, ULONG length)
{
    QByteArray mac;
    for (const UCHAR one : bytes.first(std::min<std::size_t>(length, bytes.size()))) {
        mac.append(static_cast<char>(one));
    }
    return mac.count('\0') == mac.size() ? QByteArray() : mac; // (all zero: none)
}

// The interfaces with an IPv4 default route, each with its metric. (Windows keeps one of an adapter that is down: it is
// looked up for those that are up.)
QHash<quint64, quint64> waysOut()
{
    MIB_IPFORWARD_TABLE2* said = nullptr;
    if (GetIpForwardTable2(AF_INET, &said) != NO_ERROR || said == nullptr) {
        return {};
    }
    const std::unique_ptr<MIB_IPFORWARD_TABLE2, FreesTable> table(said);
    QHash<quint64, quint64> ways;
    const MIB_IPFORWARD_ROW2* rows = std::data(table->Table);
    for (ULONG at = 0; at < table->NumEntries; ++at) {
        const MIB_IPFORWARD_ROW2& row = rows[at];
        if (row.DestinationPrefix.PrefixLength != 0) {
            continue;
        }
        MIB_IPINTERFACE_ROW entry{};
        InitializeIpInterfaceEntry(&entry);
        entry.Family = AF_INET;
        entry.InterfaceLuid = row.InterfaceLuid;
        const quint64 metric =
            quint64{row.Metric} + (GetIpInterfaceEntry(&entry) == NO_ERROR ? quint64{entry.Metric} : 0);
        const auto known = ways.constFind(row.InterfaceLuid.Value);
        ways.insert(row.InterfaceLuid.Value, known == ways.cend() ? metric : std::min(metric, *known));
    }
    return ways;
}

// What the drivers of Hyper-V's switches are to Windows, the same in every language: the switch's own, and that of the
// adapter this PC has on it. (On Windows 11 the latter is seen to say no driver at all; it stands on the switch's.)
const std::array switchDrivers{u"vms_vsmp"_s, u"vms_mp"_s};

QString textAt(HKEY key, const wchar_t* under, const wchar_t* name)
{
    std::array<wchar_t, 128> held{};
    DWORD size = sizeof(held);
    const LSTATUS read = RegGetValueW(key, under, name, RRF_RT_REG_SZ, nullptr, held.data(), &size);
    return read == ERROR_SUCCESS ? QString::fromWCharArray(held.data()) : QString();
}

// The adapters of those drivers: of each adapter Windows keeps its driver's id, and its own, under one key.
QSet<QUuid> adaptersOfSwitches()
{
    HKEY opened = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e972-e325-11ce-bfc1-08002be10318}", 0, KEY_READ,
                      &opened) != ERROR_SUCCESS) {
        return {};
    }
    const std::unique_ptr<HKEY__, ClosesKey> key(opened);
    QSet<QUuid> found;
    for (DWORD at = 0;; ++at) {
        std::array<wchar_t, 256> name{};
        auto length = static_cast<DWORD>(name.size());
        if (RegEnumKeyExW(key.get(), at, name.data(), &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }
        const QString driver = textAt(key.get(), name.data(), L"ComponentId");
        if (std::ranges::any_of(switchDrivers, [&driver](const QString& one) {
                return driver.compare(one, Qt::CaseInsensitive) == 0;
            })) {
            found.insert(QUuid::fromString(textAt(key.get(), name.data(), L"NetCfgInstanceId")));
        }
    }
    return found;
}

// The interfaces of those adapters, by their numbers.
QSet<quint32> switches()
{
    const QSet<QUuid> adapters = adaptersOfSwitches();
    MIB_IF_TABLE2* said = nullptr;
    if (adapters.isEmpty() || GetIfTable2(&said) != NO_ERROR || said == nullptr) {
        return {};
    }
    const std::unique_ptr<MIB_IF_TABLE2, FreesTable> table(said);
    QSet<quint32> found;
    for (const MIB_IF_ROW2& entry : std::span(std::data(table->Table), table->NumEntries)) {
        if (adapters.contains(QUuid(entry.InterfaceGuid))) {
            found.insert(entry.InterfaceIndex);
        }
    }
    return found;
}

// Which interface stands on which, each on the one right below it.
QMultiHash<quint32, quint32> layers()
{
    MIB_IFSTACK_TABLE* said = nullptr;
    if (GetIfStackTable(&said) != NO_ERROR || said == nullptr) {
        return {};
    }
    const std::unique_ptr<MIB_IFSTACK_TABLE, FreesTable> table(said);
    QMultiHash<quint32, quint32> below;
    for (const MIB_IFSTACK_ROW& row : std::span(std::data(table->Table), table->NumEntries)) {
        below.insert(row.HigherLayerInterfaceIndex, row.LowerLayerInterfaceIndex);
    }
    return below;
}

} // namespace

quint32 Range::last() const
{
    return first | ~maskFor(prefix);
}

QString Range::text() const
{
    return textOf(first) + u'/' + QString::number(prefix);
}

Range networkOf(quint32 address, int prefix)
{
    const int held = std::clamp(prefix, 0, 32);
    return {address & maskFor(held), held};
}

QString textOf(quint32 address)
{
    return QHostAddress(address).toString();
}

std::optional<quint32> addressFrom(const QString& text)
{
    const QStringList parts = text.split(u'.');
    if (parts.size() != 4) {
        return std::nullopt;
    }
    quint32 result = 0;
    for (const QString& part : parts) {
        if (part.isEmpty() || part.size() > 3 || (part.size() > 1 && part.front() == u'0')) {
            return std::nullopt;
        }
        quint32 number = 0;
        for (const QChar digit : part) {
            if (digit < u'0' || digit > u'9') {
                return std::nullopt;
            }
            number = number * 10 + digit.unicode() - u'0';
        }
        if (number > 255) {
            return std::nullopt;
        }
        result = (result << 8) | number;
    }
    return result;
}

Space spaceOf(quint32 address)
{
    if ((address & maskFor(8)) == 0x0a000000U) {
        return Space::Ten;
    }
    if ((address & maskFor(12)) == 0xac100000U) {
        return Space::OneSevenTwo;
    }
    if ((address & maskFor(16)) == 0xc0a80000U) {
        return Space::OneNineTwo;
    }
    if ((address & maskFor(10)) == 0x64400000U) {
        return Space::Shared;
    }
    if ((address & maskFor(16)) == 0xa9fe0000U) {
        return Space::LinkLocal;
    }
    return Space::None;
}

bool inOneSpace(quint32 first, quint32 last)
{
    return spaceOf(first) != Space::None && spaceOf(first) == spaceOf(last);
}

QList<Interface> interfaces()
{
    MIB_UNICASTIPADDRESS_TABLE* said = nullptr;
    if (GetUnicastIpAddressTable(AF_INET, &said) != NO_ERROR || said == nullptr) {
        return {};
    }
    const std::unique_ptr<MIB_UNICASTIPADDRESS_TABLE, FreesTable> table(said);
    const QHash<quint64, quint64> ways = waysOut();
    const QSet<quint32> theSwitches = switches();
    const QMultiHash<quint32, quint32> below = layers();
    QList<Interface> there;
    const MIB_UNICASTIPADDRESS_ROW* rows = std::data(table->Table);
    for (ULONG at = 0; at < table->NumEntries; ++at) {
        const MIB_UNICASTIPADDRESS_ROW& row = rows[at];
        MIB_IF_ROW2 entry{};
        entry.InterfaceLuid = row.InterfaceLuid;
        if (GetIfEntry2(&entry) != NO_ERROR || entry.OperStatus != IfOperStatusUp) {
            continue; // (not there any more, or not up)
        }
        Interface one;
        one.address = qFromBigEndian<quint32>(row.Address.Ipv4.sin_addr.S_un.S_addr);
        one.prefix = std::min<int>(row.OnLinkPrefixLength, 32);
        one.name = oneLine(entry.Alias);
        one.isVirtual = entry.InterfaceAndOperStatusFlags.HardwareInterface == FALSE;
        if (const QString about = oneLine(entry.Description); one.isVirtual && about != one.name) {
            one.about = about;
        }
        one.ofASwitch = standsOn(entry.InterfaceIndex, below, theSwitches);
        one.loopback = entry.Type == IF_TYPE_SOFTWARE_LOOPBACK;
        if (const auto way = ways.constFind(row.InterfaceLuid.Value); way != ways.cend()) {
            one.wayOut = *way;
        }
        one.mac = macOf(entry.PhysicalAddress, entry.PhysicalAddressLength);
        one.bluetooth = entry.PhysicalMediumType == NdisPhysicalMediumBluetooth;
        there.append(one);
    }
    return there;
}

QList<Card> cards()
{
    MIB_IF_TABLE2* said = nullptr;
    if (GetIfTable2(&said) != NO_ERROR || said == nullptr) {
        return {};
    }
    const std::unique_ptr<MIB_IF_TABLE2, FreesTable> table(said);
    QList<Card> there;
    for (const MIB_IF_ROW2& entry : std::span(std::data(table->Table), table->NumEntries)) {
        if (entry.InterfaceAndOperStatusFlags.HardwareInterface != FALSE && entry.OperStatus == IfOperStatusUp) {
            there.append({macOf(entry.PhysicalAddress, entry.PhysicalAddressLength),
                          macOf(entry.PermanentPhysicalAddress, entry.PhysicalAddressLength)});
        }
    }
    return there;
}

std::optional<quint32> mainAddress()
{
    SOCKADDR_INET out{};
    out.Ipv4.sin_family = AF_INET;
    out.Ipv4.sin_addr.S_un.S_addr = qToBigEndian(somewhereElse);
    MIB_IPFORWARD_ROW2 route{};
    SOCKADDR_INET from{};
    if (GetBestRoute2(nullptr, 0, nullptr, &out, 0, &route, &from) != NO_ERROR || from.si_family != AF_INET) {
        return std::nullopt;
    }
    return qFromBigEndian<quint32>(from.Ipv4.sin_addr.S_un.S_addr);
}

bool standsOn(quint32 adapter, const QMultiHash<quint32, quint32>& below, const QSet<quint32>& these)
{
    QSet<quint32> seen;
    QList<quint32> toSee{adapter};
    while (!toSee.isEmpty()) {
        const quint32 one = toSee.takeLast();
        if (these.contains(one)) {
            return true;
        }
        if (!seen.contains(one)) {
            seen.insert(one);
            toSee += below.values(one);
        }
    }
    return false;
}

Here hereOf(std::optional<quint32> out, QList<Interface> there, const QList<Card>& cards)
{
    for (Interface& one : there) {
        if (one.isVirtual && (one.bluetooth || isInTheirPlace(one, cards))) {
            one.isVirtual = false;
            one.about.clear();
        }
    }
    const bool switchIsTheCard = areUnderASwitch(cards, there);
    for (Interface& one : there) {
        one.ofASwitch = one.ofASwitch && one.wayOut && switchIsTheCard;
    }
    const std::optional<quint32> best = mainOf(out, there);
    const QString why = whyNoneIsMain(best);
    Here said{ownNetworks(why.isEmpty() ? best : std::nullopt, there), {}, why};
    if (said.networks.isEmpty() && !best) {
        said.leftOut.clear(); // (none to tick, which it would say)
    }
    for (const Interface& one : std::as_const(there)) {
        said.own.insert(one.address);
    }
    if (out) {
        said.own.insert(*out);
    }
    return said;
}

Here here()
{
    return hereOf(mainAddress(), interfaces(), cards());
}

base::Result<Range> read(const QString& text)
{
    const QString written = text.trimmed();
    const QStringList parts = written.split(u'/');
    const auto digit = [](QChar one) { return one >= u'0' && one <= u'9'; };
    const std::optional<quint32> address = parts.size() == 2 ? addressFrom(parts.at(0)) : std::nullopt;
    if (!address || parts.at(1).isEmpty() || parts.at(1).size() > 2 || !std::ranges::all_of(parts.at(1), digit) ||
        parts.at(1).toInt() > 32) {
        const QString said = kvmd::plain(QJsonValue(written), longestSaid);
        return invalid(u"%1 is not a network: write its address and its size, as in 10.0.5.0/24."_s.arg(
            said.isEmpty() ? u"That"_s : u'"' + said + u'"'));
    }
    const Range network = networkOf(*address, parts.at(1).toInt());
    if (!inOneSpace(network.first, network.last())) {
        return notPrivate(network.text(), u"network"_s);
    }
    return network;
}

QString numberOf(quint64 number)
{
    return QLocale(QLocale::English, QLocale::UnitedStates).toString(number);
}

QString counted(quint64 addresses)
{
    return addresses == 1 ? u"1 address"_s : u"%1 addresses"_s.arg(numberOf(addresses));
}

base::Error notPrivate(const QString& written, const QString& what)
{
    return invalid(u"%1 is not a private %2: only addresses in 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, "
                   "100.64.0.0/10 and 169.254.0.0/16 are looked through."_s.arg(written, what));
}

} // namespace qkvm::core::networks
