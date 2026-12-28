#include <algorithm>
#include <optional>

#include <QHostAddress>
#include <QTest>

#include <qkvm/core/networks.h>

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::networks::Card;
using core::networks::Interface;
using core::networks::Network;

namespace {

quint32 at(const QString& address)
{
    return QHostAddress(address).toIPv4Address();
}

Interface on(const QString& address, int prefix, const QString& name, const QString& isVirtually = {},
             bool loopback = false)
{
    return {at(address), prefix, name, !isVirtually.isEmpty(), isVirtually, false, loopback, {}, {}};
}

// The same with a way out, which Windows would rather take the smaller its metric is.
Interface wayOut(Interface one, quint64 metric)
{
    one.wayOut = metric;
    return one;
}

const QString here = u"192.168.7.20"_s;

// A PC with a network of its own, a virtual switch, a second card, a VPN, a tailnet, a card without an address of its
// own and a public one: the web's (INTERFACES of its test_which_networks_a_search_looks_through.py), and listed as
// there. Its way out is the first card, and with `office` a VPN before that.
QList<Interface> interfaces(std::optional<quint64> office = {})
{
    Interface vpn = on(u"10.8.0.6"_s, 32, u"Office"_s, u"WireGuard Tunnel"_s);
    vpn.wayOut = office;
    return {
        on(u"127.0.0.1"_s, 8, u"lo"_s, u"loopback"_s, true),
        on(u"172.23.0.1"_s, 20, u"vEthernet (Default Switch)"_s, u"Hyper-V Virtual Ethernet Adapter"_s),
        wayOut(on(here, 24, u"Ethernet"_s), 25),
        on(u"10.0.5.4"_s, 26, u"Ethernet 2"_s),
        vpn,
        on(u"100.80.1.2"_s, 32, u"Tailscale"_s, u"Tailscale Tunnel"_s),
        on(u"169.254.10.9"_s, 16, u"Ethernet 3"_s),
        on(u"203.0.113.9"_s, 24, u"Fibre"_s),
    };
}

// A network in one line: what it is, its name, and what is said of it.
QString said(const Network& one)
{
    QStringList line{one.range.text(), one.name};
    if (one.main) {
        line.append(u"main"_s);
    }
    if (one.isVirtual) {
        line.append(u"virtual"_s);
    }
    if (one.partOf) {
        line.append(u"of "_s + one.partOf->text());
    }
    if (one.sizeUnknown) {
        line.append(u"around"_s);
    }
    return line.join(u" | "_s);
}

QStringList listed(const std::optional<quint32>& out, const QList<Interface>& there, const QList<Card>& cards = {})
{
    QStringList lines;
    for (const Network& one : core::networks::hereOf(out, there, cards).networks) {
        lines.append(said(one));
    }
    return lines;
}

// (Never that there is no such adapter: it may be there, under a switch Windows says nothing of.)
const QString noneIsKnown = u"No network is ticked for you: none is known to lead to the internet by this PC's own "
                            "network adapter. Tick one, or type one."_s;

} // namespace

class TestNetworks : public QObject {
    Q_OBJECT

private slots:
    void theMainNetworkComesFirstAndTheOthersAsLargeAsTheyAre()
    {
        const QList<Network> there = core::networks::hereOf(at(here), interfaces()).networks;
        QCOMPARE(listed(at(here), interfaces()),
                 (QStringList{
                     u"192.168.7.0/24 | Ethernet | main"_s,
                     // Larger than a search takes unasked: the part around this PC.
                     u"172.23.0.0/24 | vEthernet (Default Switch) | virtual | of 172.23.0.0/20"_s,
                     u"10.0.5.0/26 | Ethernet 2"_s,
                     // A VPN that gives one address and names no network.
                     u"10.8.0.0/24 | Office | virtual | around"_s,
                 }));
        QCOMPARE(there.at(1).about, u"Hyper-V Virtual Ethernet Adapter"_s);
        QCOMPARE(there.at(1).address, at(u"172.23.0.1"_s));
        QVERIFY(there.at(0).about.isEmpty());
    }

    void aMainNetworkLargerThanItsPartSaysWhatItIsAPartOf()
    {
        QCOMPARE(listed(at(here), {wayOut(on(here, 22, u"Ethernet"_s), 25)}),
                 QStringList{u"192.168.7.0/24 | Ethernet | main | of 192.168.4.0/22"_s});
        // A network of 1,024 addresses that is not the main one is listed whole, and one of twice as many is not.
        QCOMPARE(listed({}, {on(here, 22, u"Ethernet"_s)}), QStringList{u"192.168.4.0/22 | Ethernet"_s});
        QCOMPARE(listed({}, {on(here, 21, u"Ethernet"_s)}),
                 QStringList{u"192.168.7.0/24 | Ethernet | of 192.168.0.0/21"_s});
    }

    // A network smaller than a /24 is asked as it is: the rest of the 254 is somebody else's. Of one whose size Windows
    // does not know (one address and nothing beside it) it is said that the 254 around it are meant.
    void aSmallNetworkIsListedAsSmallAsItIs()
    {
        const auto ofPrefix = [](int prefix) { return on(u"10.0.5.70"_s, prefix, u"Ethernet"_s); };
        const QStringList sizes{u"10.0.5.0/25"_s,  u"10.0.5.64/26"_s, u"10.0.5.64/27"_s,
                                u"10.0.5.64/28"_s, u"10.0.5.64/29"_s, u"10.0.5.68/30"_s};
        for (int prefix = 25; prefix <= 30; ++prefix) {
            const QString& network = sizes.at(prefix - 25);
            QCOMPARE(listed(at(u"10.0.5.70"_s), {wayOut(ofPrefix(prefix), 25)}),
                     QStringList{network + u" | Ethernet | main"_s});
            QCOMPARE(listed({}, {ofPrefix(prefix)}), QStringList{network + u" | Ethernet"_s});
        }
        for (const int prefix : {31, 32}) {
            QCOMPARE(listed(at(u"10.0.5.70"_s), {wayOut(ofPrefix(prefix), 25)}),
                     QStringList{u"10.0.5.0/24 | Ethernet | main | around"_s});
            QCOMPARE(listed({}, {ofPrefix(prefix)}), QStringList{u"10.0.5.0/24 | Ethernet | around"_s});
        }
        // Where another adapter knows it, it is known.
        const Interface known = on(u"10.0.5.71"_s, 24, u"Wi-Fi"_s);
        QCOMPARE(listed({}, {ofPrefix(32), known}), QStringList{u"10.0.5.0/24 | Ethernet, Wi-Fi"_s});
        QCOMPARE(listed({}, {known, ofPrefix(32)}), QStringList{u"10.0.5.0/24 | Wi-Fi, Ethernet"_s});
    }

    void twoWaysIntoOneNetworkAreOneLine()
    {
        const Interface cable = wayOut(on(here, 24, u"Ethernet"_s), 25);
        const Interface wireless = wayOut(on(u"192.168.7.21"_s, 24, u"Wi-Fi"_s), 35);
        // The main one's name first, however Windows lists them.
        for (const QList<Interface>& there : {QList<Interface>{wireless, cable}, QList<Interface>{cable, wireless}}) {
            QCOMPARE(listed(at(here), there), QStringList{u"192.168.7.0/24 | Ethernet, Wi-Fi | main"_s});
        }
        // A cable and the virtual switch that goes out by another card: not virtual, whichever is said first.
        const Interface bridged =
            on(u"192.168.7.22"_s, 24, u"vEthernet (Lab)"_s, u"Hyper-V Virtual Ethernet Adapter"_s);
        const Interface second = on(u"192.168.7.21"_s, 24, u"Wi-Fi"_s);
        // Which of them is a virtual one is said beside its name.
        QCOMPARE(listed({}, {bridged, second, second}),
                 QStringList{u"192.168.7.0/24 | vEthernet (Lab) (virtual), Wi-Fi"_s});
        QCOMPARE(listed({}, {second, bridged}), QStringList{u"192.168.7.0/24 | Wi-Fi, vEthernet (Lab) (virtual)"_s});
    }

    // A VPN into a network of the same numbers as the one at home is on the line that is ticked, as it is the same
    // addresses: called virtual there, since Windows may ask them on its side.
    void aVpnOfTheSameNumbersIsNamedAsOneOnTheLineThatIsTicked()
    {
        const Interface cable = wayOut(on(here, 24, u"Ethernet"_s), 25);
        const Interface office = wayOut(on(u"192.168.7.9"_s, 24, u"Office"_s, u"WireGuard Tunnel"_s), 5);
        for (const QList<Interface>& there : {QList<Interface>{office, cable}, QList<Interface>{cable, office}}) {
            for (const QString& out : {here, u"192.168.7.9"_s}) {
                QCOMPARE(listed(at(out), there), QStringList{u"192.168.7.0/24 | Ethernet, Office (virtual) | main"_s});
            }
        }
        // Two virtual ones alone are a virtual line, which is said once, as before.
        const Interface lab = on(u"192.168.7.22"_s, 24, u"vEthernet (Lab)"_s, u"Hyper-V Virtual Ethernet Adapter"_s);
        QCOMPARE(listed({}, {office, lab}), QStringList{u"192.168.7.0/24 | Office, vEthernet (Lab) | virtual"_s});
    }

    // Which network is ticked at first, and what is said where none is: the contract's section 1.
    void theMainNetworkIsOneOfARealAdapterWithAWayOut_data()
    {
        QTest::addColumn<QString>("out"); // where the internet traffic leaves by, as Windows' routes have it
        QTest::addColumn<QList<Interface>>("there");
        QTest::addColumn<QString>("main");
        QTest::addColumn<QString>("said");
        const Interface cable = wayOut(on(here, 24, u"Ethernet"_s), 25);
        const Interface wireless = wayOut(on(u"10.0.6.21"_s, 24, u"Wi-Fi"_s), 35);
        const Interface office = wayOut(on(u"10.8.0.6"_s, 24, u"Office"_s, u"WireGuard Tunnel"_s), 5);
        const Interface exitNode = wayOut(on(u"100.80.1.2"_s, 32, u"Tailscale"_s, u"Tailscale Tunnel"_s), 5);
        const Interface virtualSwitch =
            wayOut(on(u"172.23.0.1"_s, 24, u"vEthernet (WSL)"_s, u"Hyper-V Virtual Ethernet Adapter"_s), 5);
        const QString cables = u"192.168.7.0/24 | Ethernet | main"_s;
        const QString none;
        QTest::newRow("the card is the way out") << here << QList{cable} << cables << QString();
        QTest::newRow("an office VPN takes all the traffic")
            << u"10.8.0.6"_s << QList{office, cable} << cables << QString();
        QTest::newRow("a tailnet's exit node does") << u"100.80.1.2"_s << QList{exitNode, cable} << cables << QString();
        QTest::newRow("a virtual switch does") << u"172.23.0.1"_s << QList{virtualSwitch, cable} << cables << QString();
        QTest::newRow("Windows does not say which way") << QString() << QList{cable} << cables << QString();
        QTest::newRow("two cards, the one that is used")
            << u"10.0.6.21"_s << QList{cable, wireless} << u"10.0.6.0/24 | Wi-Fi | main"_s << QString();
        QTest::newRow("two cards beside a VPN, the one Windows prefers")
            << u"10.8.0.6"_s << QList{wireless, office, cable} << cables << QString();
        QTest::newRow("two cards that are the same to Windows")
            << u"10.8.0.6"_s << QList{cable, office, wayOut(wireless, 25)} << u"10.0.6.0/24 | Wi-Fi | main"_s
            << QString();
        QTest::newRow("a card without a way out")
            << u"10.8.0.6"_s << QList{on(here, 24, u"Ethernet"_s), office} << none << noneIsKnown;
        QTest::newRow("nothing but a VPN") << u"10.8.0.6"_s << QList{office} << none << noneIsKnown;
        QTest::newRow("no way out at all") << QString() << QList{on(here, 24, u"Ethernet"_s)} << none << noneIsKnown;
        QTest::newRow("a card on a link-local address")
            << u"169.254.10.9"_s << QList{wayOut(on(u"169.254.10.9"_s, 16, u"Ethernet"_s), 25), office} << none
            << noneIsKnown;
        QTest::newRow("a carrier's network")
            << u"100.80.3.7"_s
            << QList{wayOut(on(u"100.80.3.7"_s, 24, u"Mobile"_s), 25), on(here, 24, u"Ethernet"_s), office} << none
            << u"No network is ticked for you: 100.80.3.0/24 is in the range carriers and tailnets use "
               "(100.64.0.0/10), and other people's devices may be on it."_s;
        QTest::newRow("a public network")
            << u"198.18.0.1"_s << QList{wayOut(on(u"198.18.0.1"_s, 16, u"Fibre"_s), 25), on(here, 24, u"Ethernet"_s)}
            << none
            << u"The main network of this PC (198.18.0.0/24) is not looked through: it is in none of the private "
               "ranges (10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 100.64.0.0/10)."_s;
        // A VPN's address in no private range says nothing of the card's network.
        QTest::newRow("a VPN with a public address")
            << u"198.18.0.1"_s << QList{wayOut(on(u"198.18.0.1"_s, 32, u"Privacy"_s, u"WireGuard Tunnel"_s), 5), cable}
            << cables << QString();
    }

    void theMainNetworkIsOneOfARealAdapterWithAWayOut()
    {
        QFETCH(const QString, out);
        QFETCH(const QList<Interface>, there);
        QFETCH(const QString, main);
        QFETCH(const QString, said);
        const std::optional<quint32> leavesBy = out.isEmpty() ? std::nullopt : std::optional(at(out));
        const core::networks::Here now = core::networks::hereOf(leavesBy, there);
        const QStringList lines = listed(leavesBy, there);
        QCOMPARE(lines.filter(u"main"_s), main.isEmpty() ? QStringList() : QStringList{main});
        QVERIFY(main.isEmpty() || lines.constFirst() == main);
        QCOMPARE(now.leftOut, said);
        for (const Network& one : now.networks) {
            QVERIFY(!one.main || !one.isVirtual);
            // (Each virtual one is there to be ticked, and is called what it is.)
            QCOMPARE(one.isVirtual, !one.about.isEmpty());
        }
        for (const Interface& one : there) {
            QVERIFY(now.own.contains(one.address));
            const bool sharedAndVirtual =
                one.isVirtual && core::networks::spaceOf(one.address) == core::networks::Space::Shared;
            const bool isPrivate = core::networks::spaceOf(one.address) != core::networks::Space::None &&
                                   core::networks::spaceOf(one.address) != core::networks::Space::LinkLocal;
            const bool isListed = std::ranges::any_of(
                now.networks, [&one](const Network& network) { return network.address == one.address; });
            QCOMPARE(isListed, isPrivate && !sharedAndVirtual);
        }
        QVERIFY(!leavesBy || now.own.contains(*leavesBy));
    }

    // A switch of Hyper-V that goes out by the card has the PC's address, and the card has none. Whatever MAC address
    // Windows gave it, its network is the PC's own.
    void aSwitchInTheCardsPlaceHasThisPcsOwnNetwork_data()
    {
        QTest::addColumn<QString>("out");
        QTest::addColumn<QList<Interface>>("there");
        QTest::addColumn<bool>("cardIsUp");
        QTest::addColumn<QString>("main");
        QTest::addColumn<QString>("said");
        const auto ofSwitch = [](Interface one, std::optional<quint64> metric) {
            one.ofASwitch = true;
            one.wayOut = metric;
            one.mac = QByteArray::fromHex("0a1b2c3d4e60"); // (its own, and no card's)
            return one;
        };
        const QString kind = u"Hyper-V Virtual Ethernet Adapter"_s;
        const Interface external = on(here, 24, u"vEthernet (External)"_s, kind);
        const Interface lan = ofSwitch(external, 25);
        const Interface inside = ofSwitch(on(u"172.23.0.1"_s, 20, u"vEthernet (Default Switch)"_s, kind), {});
        const Interface office = wayOut(on(u"10.8.0.6"_s, 24, u"Office"_s, u"WireGuard Tunnel"_s), 5);
        const Interface cable = on(u"10.0.6.21"_s, 24, u"Ethernet"_s);
        const QString lans = u"192.168.7.0/24 | vEthernet (External) | main | virtual"_s;
        const QString none;
        QTest::newRow("the switch is the way out") << here << QList{lan} << true << lans << none;
        QTest::newRow("beside one that goes nowhere") << here << QList{inside, lan} << true << lans << none;
        // The VPN has the traffic, and the switch's own way out is there still, as a card's is.
        QTest::newRow("a VPN takes all the traffic") << u"10.8.0.6"_s << QList{office, lan} << true << lans << none;
        QTest::newRow("a VPN that took the switch's way out away")
            << u"10.8.0.6"_s << QList{office, ofSwitch(external, {})} << true << none << noneIsKnown;
        QTest::newRow("two switches, the one that is used")
            << u"10.0.6.21"_s << QList{lan, ofSwitch(on(u"10.0.6.21"_s, 24, u"vEthernet (Second)"_s, kind), 35)} << true
            << u"10.0.6.0/24 | vEthernet (Second) | main | virtual"_s << none;
        QTest::newRow("the card has a link-local address, which is none")
            << here << QList{on(u"169.254.10.9"_s, 16, u"Ethernet"_s), lan} << true << lans << none;
        // Without a card behind them all, a switch leads into this PC.
        QTest::newRow("no card is up") << here << QList{lan} << false << none << noneIsKnown;
        // A card with an address is not under a switch: it is that card's network, or none that is known.
        QTest::newRow("a card with a way out beside it")
            << here << QList{lan, wayOut(cable, 35)} << true << u"10.0.6.0/24 | Ethernet | main"_s << none;
        QTest::newRow("a card without one beside it") << here << QList{lan, cable} << true << none << noneIsKnown;
        // Nothing but a switch of Hyper-V: a VPN, or another maker's virtual adapter, is not one by its name.
        QTest::newRow("a VPN alone") << u"10.8.0.6"_s << QList{office} << true << none << noneIsKnown;
        QTest::newRow("a virtual adapter by that name")
            << here << QList{wayOut(external, 25)} << true << none << noneIsKnown;
        QTest::newRow("a carrier's network by the switch")
            << u"100.80.3.7"_s << QList{ofSwitch(on(u"100.80.3.7"_s, 24, u"vEthernet (External)"_s, kind), 25)} << true
            << none
            << u"No network is ticked for you: 100.80.3.0/24 is in the range carriers and tailnets use "
               "(100.64.0.0/10), and other people's devices may be on it."_s;
    }

    void aSwitchInTheCardsPlaceHasThisPcsOwnNetwork()
    {
        QFETCH(const QString, out);
        QFETCH(const QList<Interface>, there);
        QFETCH(const bool, cardIsUp);
        QFETCH(const QString, main);
        QFETCH(const QString, said);
        const QByteArray cardsOwn = QByteArray::fromHex("0a1b2c3d4e5f");
        const QList<Card> cards = cardIsUp ? QList<Card>{{cardsOwn, cardsOwn}} : QList<Card>{};
        const core::networks::Here now = core::networks::hereOf(at(out), there, cards);
        const QStringList lines = listed(at(out), there, cards);
        QCOMPARE(lines.filter(u"main"_s), main.isEmpty() ? QStringList() : QStringList{main});
        QVERIFY(main.isEmpty() || lines.constFirst() == main);
        QCOMPARE(now.leftOut, said);
        // Whatever is not ticked is there to be ticked, a carrier's too.
        for (const Interface& one : there) {
            const bool isLinkLocal = core::networks::spaceOf(one.address) == core::networks::Space::LinkLocal;
            QCOMPARE(std::ranges::any_of(now.networks,
                                         [&one](const Network& network) { return network.address == one.address; }),
                     !isLinkLocal);
        }
    }

    // Only the switch in the card's place is: another one, in the shared space, is some program's own as any virtual
    // adapter's there.
    void anInnerSwitchOfTheSharedSpaceIsNotListed()
    {
        const QString kind = u"Hyper-V Virtual Ethernet Adapter"_s;
        Interface external = on(here, 24, u"vEthernet (External)"_s, kind);
        external.ofASwitch = true;
        external.wayOut = 25;
        Interface inner = on(u"100.96.4.1"_s, 24, u"vEthernet (Inner)"_s, kind);
        inner.ofASwitch = true;
        QCOMPARE(listed(at(here), {inner, external}, {Card()}),
                 QStringList{u"192.168.7.0/24 | vEthernet (External) | main | virtual"_s});
    }

    // As Windows has it (read on a PC with two inner switches): the adapter with the address, a layer or two of
    // Windows' own, and the switch itself.
    void whatAnAdapterStandsOnIsFoundThroughEveryLayer()
    {
        const QMultiHash<quint32, quint32> below{{48, 47}, {47, 42}, {55, 48}, {56, 55}, {74, 27}, {75, 74}, {69, 34}};
        const QSet<quint32> switches{42, 92};
        for (const quint32 one : {48U, 47U, 42U, 56U}) {
            QVERIFY(core::networks::standsOn(one, below, switches));
        }
        for (const quint32 one : {27U, 74U, 75U, 69U, 34U, 7U}) {
            QVERIFY(!core::networks::standsOn(one, below, switches));
        }
        // On two at once, and round in a circle, which ends all the same.
        QVERIFY(core::networks::standsOn(1, {{1, 2}, {1, 3}, {3, 42}}, switches));
        QVERIFY(core::networks::standsOn(1, {{1, 3}, {1, 2}, {3, 42}}, switches));
        QVERIFY(!core::networks::standsOn(1, {{1, 2}, {2, 1}}, switches));
        QVERIFY(!core::networks::standsOn(1, {}, switches));
        QVERIFY(!core::networks::standsOn(48, below, {}));
    }

    // The switch of Hyper-V that goes out by a card, and a team: no hardware behind them, and the card's MAC address.
    void whatHasTakenOverACardIsThatCard()
    {
        const QByteArray cardsOwn = QByteArray::fromHex("0a1b2c3d4e5f");
        Interface external = wayOut(on(here, 24, u"vEthernet (External)"_s, u"Hyper-V Virtual Ethernet Adapter"_s), 25);
        external.mac = cardsOwn;
        Interface internal = on(u"172.23.0.1"_s, 24, u"vEthernet (WSL)"_s, u"Hyper-V Virtual Ethernet Adapter"_s);
        internal.mac = QByteArray::fromHex("0a1b2c3d4e60");
        const Interface tunnel = on(u"10.8.0.6"_s, 24, u"Office"_s, u"WireGuard Tunnel"_s);
        const QList<Interface> there{external, internal, tunnel};
        const QStringList inItsPlace{
            u"192.168.7.0/24 | vEthernet (External) | main"_s,
            u"172.23.0.0/24 | vEthernet (WSL) | virtual"_s,
            u"10.8.0.0/24 | Office | virtual"_s,
        };
        const QByteArray another = QByteArray::fromHex("0a1b2c3d4e61");
        QCOMPARE(listed(at(here), there).filter(u"main"_s), QStringList());
        // (A card that says no address of its own makes no tunnel real.)
        const Card silent;
        QCOMPARE(listed(at(here), there, {{another, another}, silent}).filter(u"main"_s), QStringList());
        QCOMPARE(listed(at(here), there, {silent, {cardsOwn, cardsOwn}}), inItsPlace);
        // A Wi-Fi card that shows each network another address: the switch may have either.
        QCOMPARE(listed(at(here), there, {{cardsOwn, another}}), inItsPlace);
        QCOMPARE(listed(at(here), there, {{another, cardsOwn}}), inItsPlace);
    }

    // Where Windows names a way out and no adapter of it, nothing is known of what is there: nothing is ticked.
    // A phone's connection shared over Bluetooth: Windows calls that adapter virtual, with no hardware behind it, and
    // the PC may have no other way out. It is as one shared over Wi-Fi: ticked, and not called virtual.
    void aPhonesConnectionOverBluetoothIsThisPcsOwn()
    {
        Interface phone = wayOut(
            on(u"172.20.10.3"_s, 28, u"Bluetooth Network Connection"_s, u"Bluetooth Device (Personal Area Network)"_s),
            45);
        phone.bluetooth = true;
        const QString ticked = u"172.20.10.0/28 | Bluetooth Network Connection | main"_s;
        QCOMPARE(listed(at(u"172.20.10.3"_s), {phone}), QStringList{ticked});
        QCOMPARE(core::networks::hereOf(at(u"172.20.10.3"_s), {phone}).leftOut, QString());
        // Beside a VPN that takes all the traffic, the VPN's is not ticked.
        const Interface office = wayOut(on(u"10.8.0.6"_s, 24, u"Office"_s, u"WireGuard Tunnel"_s), 5);
        QCOMPARE(listed(at(u"10.8.0.6"_s), {office, phone}),
                 (QStringList{ticked, u"10.8.0.0/24 | Office | virtual"_s}));
        // And a card Windows would rather take has its own network ticked, as beside any other.
        const Interface cable = wayOut(on(here, 24, u"Ethernet"_s), 25);
        QCOMPARE(listed(at(here), {phone, cable}), (QStringList{u"192.168.7.0/24 | Ethernet | main"_s,
                                                                u"172.20.10.0/28 | Bluetooth Network Connection"_s}));
    }

    void whatWindowsDoesNotSayIsNotTicked()
    {
        const core::networks::Here now = core::networks::hereOf(at(here), {});
        QVERIFY(now.networks.isEmpty());
        QCOMPARE(now.own, QSet<quint32>{at(here)});
        // (Nor is there one to tick, as its sentence would have it: the box says that none is known.)
        QVERIFY(now.leftOut.isEmpty());
        QVERIFY(core::networks::hereOf({}, {on(u"169.254.10.9"_s, 16, u"Ethernet"_s)}).leftOut.isEmpty());
    }

    void whatIsNoNetworkToChooseIsNotListed()
    {
        // A private address on the loopback is this PC and no network, whatever its range.
        QCOMPARE(listed({}, {on(u"10.255.255.254"_s, 32, u"lo"_s, u"loopback"_s, true)}), QStringList());
        // No more than a box can list.
        QList<Interface> many;
        for (int number = 0; number < 40; ++number) {
            many.append(on(u"10.1.%1.1"_s.arg(number), 24, u"Switch %1"_s.arg(number)));
        }
        QCOMPARE(listed({}, many).size(), core::networks::mostListed);
    }

    void nothingButAPrivateNetworkIsRead_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("named"); // what the sentence is about; empty: it is no network at all
        for (const QString& text :
             {u"8.8.8.0/24"_s, u"0.0.0.0/0"_s, u"127.0.0.0/24"_s, u"192.0.2.0/24"_s, u"198.18.0.0/24"_s,
              u"224.0.0.0/24"_s, u"240.0.0.0/24"_s, u"255.255.255.255/32"_s, u"172.32.0.0/24"_s, u"172.15.255.0/24"_s,
              u"192.169.0.0/24"_s, u"11.0.0.0/24"_s, u"100.128.0.0/24"_s, u"100.63.255.0/24"_s, u"169.253.0.0/24"_s,
              // (A private network and its neighbours, which are somebody else's.)
              u"192.168.0.0/15"_s, u"169.254.0.0/15"_s}) {
            QTest::newRow(qPrintable(text)) << text << text;
        }
        QTest::newRow("wider than 172.16/12") << u"172.16.0.0/11"_s << u"172.0.0.0/11"_s;
        QTest::newRow("wider than 100.64/10") << u"100.64.0.0/9"_s << u"100.0.0.0/9"_s;
        QTest::newRow("wider than 10/8") << u"10.0.0.0/7"_s << u"10.0.0.0/7"_s;
        for (const QString& text : {u"fd00::/120"_s,
                                    u"::ffff:10.0.0.0/120"_s,
                                    u"10.0.5.0"_s,
                                    u"10.0.5.0/"_s,
                                    u"/24"_s,
                                    u"10.0.5.0/33"_s,
                                    u"10.0.5.0/-1"_s,
                                    u"10.0.5.0/+24"_s,
                                    u"10.0.5.0/024"_s,
                                    u"10.0.5.0/255.255.255.0"_s,
                                    u"10.0.5.0/24/2"_s,
                                    u"10.0.5/24"_s,
                                    u"010.0.5.0/24"_s,
                                    u"0x0a.0.5.0/24"_s,
                                    u"10.0.5.256/24"_s,
                                    u"10.0.5.0 /24"_s,
                                    u"10.0.5.0/24\n10.0.6.0/24"_s,
                                    u"10.0.5.0-255"_s,
                                    u"nas.local/24"_s,
                                    u"http://10.0.5.0/24"_s}) {
            QTest::newRow(qPrintable(u"no network: "_s + text.simplified())) << text << QString();
        }
        QTest::newRow("nothing") << QString() << QString();
        QTest::newRow("blanks") << u"  "_s << QString();
        // (Digits that are none of the ten: Arabic-Indic ones.)
        QTest::newRow("other digits") << QString(QChar(0x0661)) + QChar(0x0660) + u".0.5.0/24"_s << QString();
        QTest::newRow("another digit in its size") << u"10.0.5.0/2"_s + QChar(0x0664) << QString();
    }

    void nothingButAPrivateNetworkIsRead()
    {
        QFETCH(QString, text);
        QFETCH(QString, named);
        const auto read = core::networks::read(text);
        QVERIFY(!read);
        QCOMPARE(read.error().code, std::string("invalid"));
        const QString why = QString::fromStdString(read.error().message);
        if (named.isEmpty()) {
            QVERIFY2(why.endsWith(u" is not a network: write its address and its size, as in 10.0.5.0/24."_s),
                     qPrintable(why));
            QVERIFY(!why.contains(u'\n') && why.size() < 130);
        } else {
            QCOMPARE(why, named + u" is not a private network: only addresses in 10.0.0.0/8, 172.16.0.0/12, "
                                  "192.168.0.0/16, 100.64.0.0/10 and 169.254.0.0/16 are looked through."_s);
        }
    }

    void whatWasTypedIsSaidAgainInItsPlace()
    {
        QCOMPARE(QString::fromStdString(core::networks::read(u"nas.local/24"_s).error().message),
                 u"\"nas.local/24\" is not a network: write its address and its size, as in 10.0.5.0/24."_s);
        QCOMPARE(QString::fromStdString(core::networks::read(u""_s).error().message),
                 u"That is not a network: write its address and its size, as in 10.0.5.0/24."_s);
        const QString cut = QString::fromStdString(core::networks::read(QString(300, u'9')).error().message);
        QVERIFY(cut.startsWith(u'"' + QString(40, u'9') + u"\" is not"_s));
    }

    void aNetworkIsReadByAnyAddressOfItAndCountedByItsSize_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("network");
        QTest::addColumn<quint64>("machines");
        QTest::addColumn<QString>("firstOne");
        QTest::addColumn<QString>("lastOne");
        const auto row = [](const QString& text, const QString& network, quint64 machines, const QString& firstOne,
                            const QString& lastOne) {
            QTest::newRow(qPrintable(text.trimmed())) << text << network << machines << firstOne << lastOne;
        };
        row(u" 10.0.5.77/24 "_s, u"10.0.5.0/24"_s, 254, u"10.0.5.1"_s, u"10.0.5.254"_s);
        row(u"10.4.0.0/22"_s, u"10.4.0.0/22"_s, 1022, u"10.4.0.1"_s, u"10.4.3.254"_s);
        row(u"10.0.5.9/31"_s, u"10.0.5.8/31"_s, 2, u"10.0.5.8"_s, u"10.0.5.9"_s);
        row(u"10.0.5.9/32"_s, u"10.0.5.9/32"_s, 1, u"10.0.5.9"_s, u"10.0.5.9"_s);
        row(u"10.0.5.8/30"_s, u"10.0.5.8/30"_s, 2, u"10.0.5.9"_s, u"10.0.5.10"_s);
        row(u"10.1.2.3/8"_s, u"10.0.0.0/8"_s, 16'777'214, u"10.0.0.1"_s, u"10.255.255.254"_s);
        row(u"172.31.255.255/12"_s, u"172.16.0.0/12"_s, 1'048'574, u"172.16.0.1"_s, u"172.31.255.254"_s);
        row(u"192.168.0.0/16"_s, u"192.168.0.0/16"_s, 65'534, u"192.168.0.1"_s, u"192.168.255.254"_s);
        row(u"100.64.0.0/10"_s, u"100.64.0.0/10"_s, 4'194'302, u"100.64.0.1"_s, u"100.127.255.254"_s);
        row(u"169.254.0.0/16"_s, u"169.254.0.0/16"_s, 65'534, u"169.254.0.1"_s, u"169.254.255.254"_s);
    }

    void aNetworkIsReadByAnyAddressOfItAndCountedByItsSize()
    {
        QFETCH(QString, text);
        QFETCH(QString, network);
        QFETCH(quint64, machines);
        QFETCH(QString, firstOne);
        QFETCH(QString, lastOne);
        const auto read = core::networks::read(text);
        QVERIFY2(read.ok(), read.ok() ? "" : read.error().message.c_str());
        QCOMPARE(read.value().text(), network);
        QCOMPARE(read.value().machines(), machines);
        QCOMPARE(core::networks::textOf(read.value().firstMachine()), firstOne);
        QCOMPARE(core::networks::textOf(read.value().lastMachine()), lastOne);
    }

    // Windows' own word on this PC, and nothing sent for it: this computer itself is there, and whatever is listed of
    // the rest keeps to the rules above.
    void windowsSaysWhichNetworksThisPcIsOn()
    {
        const QList<Interface> there = core::networks::interfaces();
        const auto own = std::ranges::find(there, at(u"127.0.0.1"_s), &Interface::address);
        QVERIFY(own != there.end());
        QCOMPARE(own->prefix, 8);
        QVERIFY(own->loopback && own->isVirtual && !own->name.isEmpty());
        const core::networks::Here now = core::networks::here();
        for (const Interface& one : there) {
            QVERIFY(now.own.contains(one.address));
            // On a PC with switches of Hyper-V: they are known by their driver, whatever Windows calls them.
            QVERIFY(one.ofASwitch || !one.about.startsWith(u"Hyper-V Virtual Ethernet Adapter"_s));
            QVERIFY(!one.ofASwitch || one.isVirtual);
        }
        QVERIFY(now.networks.size() <= core::networks::mostListed);
        for (const Network& one : now.networks) {
            QVERIFY2(core::networks::read(one.range.text()), qPrintable(one.range.text()));
            QVERIFY(one.range.all() <= quint64{core::networks::mostAround});
            QVERIFY(now.own.contains(one.address));
            QVERIFY(!one.main || &one == &now.networks.constFirst());
        }
        QCOMPARE(now.leftOut.isEmpty(), now.networks.isEmpty() || std::ranges::any_of(now.networks, &Network::main));
    }
};

QTEST_GUILESS_MAIN(TestNetworks)
#include "test_networks.moc"
