#include <algorithm>
#include <functional>
#include <memory>
#include <utility>

#include <QAbstractItemModelTester>
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QSignalSpy>
#include <QTest>

#include <qkvm/core/discovery.h>

#include "actions_view.h"
#include "add_kvm_view.h"
#include "application.h"
#include "discovery_view.h"

using namespace Qt::StringLiterals;
using namespace qkvm;

namespace {

// Nothing in these tests can open a socket: even a complete search is answered by this function.
struct Probes {
    struct Pending {
        QUrl address;
        QPointer<QObject> lifetime;
        std::function<void(core::KvmProbe::Found)> done;
    };
    QList<Pending> pending;

    core::Discovery::Probe asking()
    {
        return [this](const QUrl& address, QObject* lifetime, std::function<void(core::KvmProbe::Found)> done) {
            pending.append({address, lifetime, std::move(done)});
        };
    }

    void answer(int index, core::KvmProbe::Kind kind, const QByteArray& certificate = {})
    {
        Pending one = pending.at(index);
        if (one.lifetime != nullptr) {
            core::KvmProbe::Found found;
            found.kind = kind;
            found.shown = certificate;
            one.done(found);
        }
    }
};

// What a PC is on: a small network its internet traffic leaves by, and a VPN of which the part around it is listed.
core::networks::Here thisPc()
{
    core::networks::Network ethernet;
    ethernet.range = {0xC0A82800U, 29}; // 192.168.40.0/29
    ethernet.address = 0xC0A82801U;
    ethernet.name = u"Ethernet"_s;
    ethernet.main = true;
    core::networks::Network vpn;
    vpn.range = {0x0A000000U, 24}; // 10.0.0.0/24
    vpn.address = 0x0A000001U;
    vpn.name = u"Work VPN"_s;
    vpn.isVirtual = true;
    vpn.about = u"Made-up Tunnel"_s;
    vpn.partOf = core::networks::Range{0x0A000000U, 8};
    return {{ethernet, vpn}, {ethernet.address, vpn.address}, {}};
}

// Two tailnets that are installed nowhere: their commands are never run (askTailnetsBy).
QList<core::tailnet::Program> madeUpTailnets()
{
    return {{core::tailnet::Network::Tailscale, u"C:/made up/tailscale.exe"_s},
            {core::tailnet::Network::NetBird, u"C:/made up/netbird.exe"_s}};
}

// A box with those beside its networks, and what is asked of them held until the test answers.
struct TailnetDesk {
    struct Asked {
        core::tailnet::Network network;
        std::function<void(core::tailnet::Said)> done;
    };
    Probes probes;
    QList<Asked> asked;
    core::Discovery scanner{probes.asking()};
    ui::DiscoveryView view{scanner, thisPc(), madeUpTailnets()};
    QAbstractItemModelTester model{&view, QAbstractItemModelTester::FailureReportingMode::QtTest};

    TailnetDesk()
    {
        scanner.askTailnetsBy(
            [this](const core::tailnet::Program& program, QObject*, std::function<void(core::tailnet::Said)> done) {
                asked.append({program.network, std::move(done)});
            });
        view.prepare();
        view.setActive(true);
    }
};

struct Desk {
    Probes probes;
    core::Discovery scanner{probes.asking()};
    ui::DiscoveryView view{scanner, thisPc()};
    QAbstractItemModelTester model{&view, QAbstractItemModelTester::FailureReportingMode::QtTest};

    void open()
    {
        view.prepare();
        view.setActive(true);
    }
};

// Nothing ticked, and that typed.
void only(ui::DiscoveryView& view, const QString& typed)
{
    for (int row = 0; row < view.networks().size(); ++row) {
        view.selectNetwork(row, false);
    }
    view.setManualScope(typed);
}

QQuickItem* itemNamed(QQuickItem* under, const QString& name)
{
    if (under->objectName() == name) {
        return under;
    }
    for (QQuickItem* child : under->childItems()) {
        if (QQuickItem* found = itemNamed(child, name)) {
            return found;
        }
    }
    return nullptr;
}

// Every one of that name, in the order they lie.
void itemsNamed(QQuickItem* under, const QString& name, QList<QQuickItem*>& into)
{
    if (under->objectName() == name) {
        into.append(under);
    }
    for (QQuickItem* child : under->childItems()) {
        itemsNamed(child, name, into);
    }
}

// The box in a window of its own, opened; nothing where it could not be made.
std::unique_ptr<QObject> opened(QQmlEngine& engine, ui::DiscoveryView& view, QSize size = {800, 900})
{
    QQmlComponent component(&engine);
    component.setData("import QtQuick\n"
                      "import Qkvm\n"
                      "Window {\n"
                      "    required property DiscoveryView view\n"
                      "    width: 100; height: 100\n"
                      "    Dialog { objectName: 'underBox'; title: 'Under it'; width: 300; height: 200 }\n"
                      "    DiscoverKvms { objectName: 'discoverBox'; discovery: view }\n"
                      "}\n",
                      QUrl());
    std::unique_ptr<QObject> root(component.createWithInitialProperties({{u"view"_s, QVariant::fromValue(&view)}}));
    auto* window = qobject_cast<QQuickWindow*>(root.get());
    QObject* box = window != nullptr ? window->findChild<QObject*>(u"discoverBox"_s) : nullptr;
    if (box == nullptr) {
        qWarning("%s", qPrintable(component.errorString()));
        return nullptr;
    }
    window->resize(size);
    window->show();
    if (!QMetaObject::invokeMethod(box, "open") ||
        !QTest::qWaitFor([box] { return box->property("opened").toBool(); }, 5'000)) {
        return nullptr;
    }
    // (It is open before it is laid out in the window's new size, which the next frames are.)
    for (int frames = 0; frames < 2; ++frames) {
        QSignalSpy drawn(window, &QQuickWindow::frameSwapped);
        window->update();
        if (!drawn.wait(5'000)) {
            qWarning("the window was not drawn");
            return nullptr;
        }
    }
    return root;
}

// As somebody clicks: in the middle of it.
void clickOn(QQuickWindow* window, const QQuickItem* on)
{
    QTest::mouseClick(window, Qt::LeftButton, {}, on->mapToScene({on->width() / 2, on->height() / 2}).toPoint());
}

QRectF placeOf(const QQuickItem* one)
{
    return one->mapRectToScene({0, 0, one->width(), one->height()});
}

// A picture of the box as it is now, where somebody asked for pictures (tools' own way: QKVM_SCREENSHOTS).
void keepPictureOf(QQuickWindow* window, const QString& name)
{
    const QString folder = qEnvironmentVariable("QKVM_SCREENSHOTS");
    if (!folder.isEmpty()) {
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(window->grabWindow().save(QDir(folder).filePath(name + u".png"_s)));
    }
}

// A row of the list, as somebody reads it.
QStringList rowOf(const ui::DiscoveryView& view, int row)
{
    const QModelIndex at = view.index(row);
    return {at.data(ui::DiscoveryView::FamilyRole).toString(), at.data(ui::DiscoveryView::AddressRole).toString(),
            at.data(ui::DiscoveryView::NameRole).toString(),
            at.data(ui::DiscoveryView::AlsoRole).toStringList().join(u", "_s)};
}

} // namespace

class TestDiscoveryView : public QObject {
    Q_OBJECT

private slots:
    void openingTicksTheMainNetworkAloneAndAsksNobody()
    {
        Desk desk;
        QVERIFY(desk.probes.pending.isEmpty());
        QVERIFY(!desk.view.canSearch());
        desk.open();
        const QVariantList rows = desk.view.networks();
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows.at(0).toMap().value(u"network"_s).toString(), u"192.168.40.0/29"_s);
        QCOMPARE(rows.at(0).toMap().value(u"hint"_s).toString(), u"Ethernet, the main network of this PC"_s);
        QCOMPARE(rows.at(1).toMap().value(u"network"_s).toString(), u"10.0.0.0/24"_s);
        QCOMPARE(rows.at(1).toMap().value(u"hint"_s).toString(),
                 u"Work VPN, virtual (Made-up Tunnel), the part of 10.0.0.0/8 around 10.0.0.1"_s);
        QCOMPARE(desk.view.ticks(), (QList<bool>{true, false}));
        // (Five: the PC's own address is not asked.)
        QCOMPARE(desk.view.aim(), u"Asks the 5 addresses of 192.168.40.0/29. This takes some seconds."_s);
        QVERIFY(desk.view.canSearch());
        QVERIFY(!desk.view.showsFound());
        QVERIFY(desk.view.said().isEmpty());
        // With nothing ticked there is no search, and the first line says why.
        desk.view.selectNetwork(0, false);
        QCOMPARE(desk.view.ticks(), (QList<bool>{false, false}));
        QCOMPARE(desk.view.aim(), u"Nothing is ticked. Tick a network, or type one."_s);
        QVERIFY(!desk.view.canSearch());
        desk.view.start();
        QVERIFY(!desk.view.busy());
        QVERIFY(!desk.view.showsFound());
        QTest::qWait(0);
        QVERIFY(desk.probes.pending.isEmpty());
    }

    // The box says what is asked of a network, as large as it is: its hint, and the first line.
    void whatOfANetworkIsAskedIsSaid_data()
    {
        QTest::addColumn<int>("prefix");
        QTest::addColumn<QString>("network");
        QTest::addColumn<QString>("hint");
        QTest::addColumn<QString>("line");
        const QString main = u"Ethernet, the main network of this PC"_s;
        const auto asks = [](const QString& what) { return u"Asks the "_s + what + u". This takes some seconds."_s; };
        // (One less than there are: the PC's own address is not asked.)
        QTest::newRow("a /28") << 28 << u"10.0.5.64/28"_s << main << asks(u"13 addresses of 10.0.5.64/28"_s);
        QTest::newRow("a /24") << 24 << u"10.0.5.0/24"_s << main << asks(u"253 addresses of 10.0.5.0/24"_s);
        QTest::newRow("a /22") << 22 << u"10.0.5.0/24"_s << main + u", the part of 10.0.4.0/22 around 10.0.5.70"_s
                               << asks(u"253 addresses of 10.0.5.0/24"_s);
        QTest::newRow("one address and no network")
            << 32 << u"10.0.5.0/24"_s << main + u", the 254 addresses around 10.0.5.70, as its size is not known"_s
            << asks(u"253 addresses of 10.0.5.0/24"_s);
    }

    // The switch of Hyper-V in the card's place is ticked, and called what it is.
    void theSwitchInTheCardsPlaceIsCalledWhatItIs()
    {
        constexpr quint32 own = 0x0A000546U; // 10.0.5.70
        const core::networks::Interface external{
            own, 24, u"vEthernet (LAN)"_s, true, u"Hyper-V Virtual Ethernet Adapter"_s, true, false, quint64{25}, {}};
        Probes probes;
        core::Discovery scanner(probes.asking());
        ui::DiscoveryView view(scanner, core::networks::hereOf(own, {external}, {core::networks::Card{}}));
        view.prepare();
        QCOMPARE(view.ticks(), QList<bool>{true});
        QCOMPARE(view.networks().constFirst().toMap().value(u"hint"_s).toString(),
                 u"vEthernet (LAN), the main network of this PC, virtual (Hyper-V Virtual Ethernet Adapter)"_s);
        QVERIFY(view.leftOut().isEmpty());
    }

    void whatOfANetworkIsAskedIsSaid()
    {
        QFETCH(const int, prefix);
        QFETCH(const QString, network);
        QFETCH(const QString, hint);
        QFETCH(const QString, line);
        constexpr quint32 own = 0x0A000546U; // 10.0.5.70
        const core::networks::Interface card{own, prefix, u"Ethernet"_s, false, {}, false, false, quint64{25}, {}};
        Probes probes;
        core::Discovery scanner(probes.asking());
        ui::DiscoveryView view(scanner, core::networks::hereOf(own, {card}));
        view.prepare();
        QCOMPARE(view.networks().size(), 1);
        QCOMPARE(view.networks().constFirst().toMap().value(u"network"_s).toString(), network);
        QCOMPARE(view.networks().constFirst().toMap().value(u"hint"_s).toString(), hint);
        QCOMPARE(view.aim(), line);
    }

    // A laptop that changes its Wi-Fi while the box is open: Search asks nobody on a network that nobody was shown, and
    // says so with the networks there are now.
    void networksThatChangedAreShownBeforeAnybodyIsAsked()
    {
        const QString changed = u"This PC's networks have changed since they were listed. Look at what is ticked, and "
                                "press Search again."_s;
        const auto onWifi = [](quint32 address) {
            return core::networks::hereOf(
                address,
                {core::networks::Interface{address, 29, u"Wi-Fi"_s, false, {}, false, false, quint64{35}, {}}});
        };
        Desk desk;
        core::networks::Here now = onWifi(0xC0A82801U); // 192.168.40.1/29
        desk.view.readNetworksBy([&now] { return now; });
        desk.open();
        QCOMPARE(desk.view.aim(), u"Asks the 5 addresses of 192.168.40.0/29. This takes some seconds."_s);
        now = onWifi(0xC0A83203U); // 192.168.50.3/29
        desk.view.start();
        QVERIFY(!desk.view.busy());
        QVERIFY(!desk.view.showsFound());
        QVERIFY(desk.view.saidBad());
        QCOMPARE(desk.view.said(), changed);
        QCOMPARE(desk.view.networks().size(), 1);
        QCOMPARE(desk.view.networks().constFirst().toMap().value(u"network"_s).toString(), u"192.168.50.0/29"_s);
        QCOMPARE(desk.view.ticks(), QList<bool>{true});
        QCOMPARE(desk.view.aim(), u"Asks the 5 addresses of 192.168.50.0/29. This takes some seconds."_s);
        QVERIFY(desk.probes.pending.isEmpty());
        // Pressed again, it is what was shown that is asked.
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 5);
        QVERIFY(desk.view.said().startsWith(u"Asking 192.168.50.0/29"_s));
        for (const Probes::Pending& one : std::as_const(desk.probes.pending)) {
            QVERIFY(one.address.host().startsWith(u"192.168.50."_s) && one.address.host() != "192.168.50.3"_L1);
        }
        // From what was found it is the networks again, which are what is to be looked at.
        desk.probes.answer(0, core::KvmProbe::Kind::Kvmd);
        QTRY_COMPARE(desk.view.count(), 1);
        desk.view.stop();
        now = onWifi(0xC0A82801U);
        desk.view.start();
        QVERIFY(!desk.view.busy() && !desk.view.showsFound());
        QCOMPARE(desk.view.said(), changed);
        QCOMPARE(desk.view.count(), 0);
        QCOMPARE(desk.probes.pending.size(), 5);
        // No network at all for a moment: nothing is ticked, and nothing asked.
        now = core::networks::hereOf({}, {});
        desk.view.start();
        QVERIFY(!desk.view.busy() && !desk.view.canSearch());
        QCOMPARE(desk.view.said(), changed);
    }

    // The same network with another address of this PC in it: the search goes on, and does not ask the new one.
    void thisPcsNewAddressIsNotAskedEither()
    {
        Desk desk;
        core::networks::Here now = thisPc();
        desk.view.readNetworksBy([&now] { return now; });
        desk.open();
        now.networks[0].address = 0xC0A82804U; // 192.168.40.4
        now.own = {now.networks.at(0).address, now.networks.at(1).address};
        desk.view.start();
        QVERIFY(desk.view.busy());
        QTRY_COMPARE(desk.probes.pending.size(), 5);
        QSet<QString> asked;
        for (const Probes::Pending& one : std::as_const(desk.probes.pending)) {
            asked.insert(one.address.host());
        }
        QCOMPARE(asked, (QSet<QString>{u"192.168.40.1"_s, u"192.168.40.2"_s, u"192.168.40.3"_s, u"192.168.40.5"_s,
                                       u"192.168.40.6"_s}));
        desk.view.stop();
        // Nor is it a change where Windows names them in another order, or knows one more that nobody ticked.
        desk.view.selectNetwork(1, true);
        now.networks.swapItemsAt(0, 1);
        core::networks::Network another;
        another.range = {0xAC170000U, 24}; // 172.23.0.0/24
        another.address = 0xAC170001U;
        now.networks.append(another);
        desk.view.start();
        QVERIFY(desk.view.busy());
        QCOMPARE(desk.view.total(), 5 + 253);
        desk.view.stop();
        const qsizetype before = desk.probes.pending.size();
        // Typed, and this PC's own by now: there is nothing to ask, and the first line says why.
        desk.view.backToNetworks();
        only(desk.view, u"192.168.40.6"_s);
        QVERIFY(desk.view.canSearch());
        now.own.insert(0xC0A82806U);
        desk.view.start();
        QVERIFY(!desk.view.busy() && !desk.view.canSearch());
        QVERIFY(desk.view.aim().startsWith(u"There is nothing to ask there"_s));
        QCOMPARE(desk.probes.pending.size(), before);
    }

    // The question before a very large search is of the networks that were there when it was put.
    void aYesIsForTheNetworksItWasAskedAbout()
    {
        Desk desk;
        core::networks::Here now = thisPc();
        desk.view.readNetworksBy([&now] { return now; });
        desk.open();
        desk.view.setManualScope(u"10.1.0.0/21"_s);
        desk.view.start();
        QVERIFY(desk.view.confirmationNeeded());
        // (Another address of this PC changes nothing of it.)
        now.own.insert(0x0A010003U); // 10.1.0.3
        desk.view.answer(true);
        QVERIFY(desk.view.busy());
        QCOMPARE(desk.view.total(), 5 + 2046 - 1);
        desk.view.stop();
        desk.view.start();
        QVERIFY(desk.view.confirmationNeeded());
        now.networks.removeFirst();
        const qsizetype asked = desk.probes.pending.size();
        desk.view.answer(true);
        QVERIFY(!desk.view.busy() && !desk.view.confirmationNeeded());
        QVERIFY(desk.view.said().startsWith(u"This PC's networks have changed"_s));
        QCOMPARE(desk.probes.pending.size(), asked);
    }

    // What was ticked and typed is there again when the box is opened again; and a new window's box begins anew.
    void whatWasTickedAndTypedIsThereAgainForAsLongAsTheWindow()
    {
        TailnetDesk desk;
        QCOMPARE(desk.view.ticks(), (QList<bool>{true, false, true, true}));
        desk.view.selectNetwork(0, false);
        desk.view.selectNetwork(1, true);
        desk.view.selectNetwork(3, false);
        desk.view.setManualScope(u"192.168.50.10"_s);
        const QString aim = desk.view.aim();
        desk.view.setActive(false);
        desk.view.closed();
        QVERIFY(desk.view.networks().isEmpty());
        QVERIFY(!desk.view.canSearch());
        desk.view.prepare();
        desk.view.setActive(true);
        QCOMPARE(desk.view.ticks(), (QList<bool>{false, true, true, false}));
        QCOMPARE(desk.view.manualScope(), u"192.168.50.10"_s);
        QCOMPARE(desk.view.aim(), aim);
        QVERIFY(desk.view.canSearch());
        QVERIFY(desk.asked.isEmpty());
        ui::DiscoveryView another(desk.scanner, thisPc(), madeUpTailnets());
        another.prepare();
        QCOMPARE(another.ticks(), (QList<bool>{true, false, true, true}));
        QVERIFY(another.manualScope().isEmpty());
    }

    void theFirstLineSaysWhatIsAsked_data()
    {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("line");
        QTest::addColumn<bool>("canSearch");

        QTest::newRow("a network") << u"10.0.5.0/24"_s
                                   << u"Asks the 254 addresses of 10.0.5.0/24. This takes some seconds."_s << true;
        QTest::newRow("a network written by an address inside it")
            << u"10.0.5.77/24"_s << u"Asks the 254 addresses of 10.0.5.0/24. This takes some seconds."_s << true;
        QTest::newRow("an address") << u"192.168.50.10"_s << u"Asks 192.168.50.10. This takes some seconds."_s << true;
        QTest::newRow("an address with its port")
            << u"https://192.168.50.10:8443"_s << u"Asks https://192.168.50.10:8443. This takes some seconds."_s
            << true;
        QTest::newRow("a range, with blanks around its dash")
            << u"10.0.5.10 - 10.0.5.40"_s << u"Asks the 31 addresses of 10.0.5.10-10.0.5.40. This takes some seconds."_s
            << true;
        QTest::newRow("several, however they are apart")
            << u" 10.0.5.0/30,10.0.6.0/30 ; 10.0.7.0/30\t10.0.8.0/30,"_s
            << u"Asks the 8 addresses of 10.0.5.0/30, 10.0.6.0/30, 10.0.7.0/30 and 10.0.8.0/30. This takes some "
               "seconds."_s
            << true;
        QTest::newRow("more than the line has room for")
            << u"10.0.5.0/30 10.0.6.0/30 10.0.7.0/30 10.0.8.0/30 10.0.9.0/30 10.0.10.0/30"_s
            << u"Asks the 12 addresses of 10.0.5.0/30, 10.0.6.0/30, 10.0.7.0/30, 10.0.8.0/30 and 2 more. This takes "
               "some seconds."_s
            << true;
        QTest::newRow("longer names than the line has room for")
            << u"192.168.50.100-192.168.50.101 192.168.51.100-192.168.51.101 192.168.52.100-192.168.52.101"_s
            << u"Asks the 6 addresses of 192.168.50.100-192.168.50.101, 192.168.51.100-192.168.51.101 and 1 more. "
               "This takes some seconds."_s
            << true;
        QTest::newRow("a public address")
            << u"192.0.2.10"_s
            << u"192.0.2.10 is not a private address: only addresses in 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, "
               "100.64.0.0/10 and 169.254.0.0/16 are looked through."_s
            << false;
        QTest::newRow("the PC's own address")
            << u"192.168.40.1"_s
            << u"There is nothing to ask there: this PC's own addresses are never asked, nor are 100.100.100.200 and "
               "169.254.169.254 (clouds' metadata addresses)."_s
            << false;
    }

    void theFirstLineSaysWhatIsAsked()
    {
        QFETCH(const QString, typed);
        QFETCH(const QString, line);
        QFETCH(const bool, canSearch);
        Desk desk;
        desk.open();
        only(desk.view, typed);
        QCOMPARE(desk.view.aim(), line);
        QCOMPARE(desk.view.canSearch(), canSearch);
        QVERIFY(desk.probes.pending.isEmpty());
    }

    void resultsArriveIncrementallyAndOnlyAFamilyThisProgramAddsCanSupplyAnAddress()
    {
        Desk desk;
        desk.open();
        only(desk.view, u"192.168.40.10-192.168.40.12"_s);
        desk.view.start();
        QVERIFY(desk.view.busy());
        QCOMPARE(desk.view.total(), 3);
        QVERIFY(desk.view.showsFound());
        QTRY_COMPARE(desk.probes.pending.size(), 3);
        QCOMPARE(desk.view.said(), u"Asking 192.168.40.10-192.168.40.12: 0 of 3 addresses done."_s);
        const QSignalSpy chosen(&desk.view, &ui::DiscoveryView::addressChosen);
        desk.probes.answer(0, core::KvmProbe::Kind::JetKvm);
        QTRY_COMPARE(desk.view.count(), 1);
        QTRY_COMPARE(desk.view.completed(), 1);
        QVERIFY(desk.view.busy());
        QCOMPARE(desk.view.said(), u"Asking 192.168.40.10-192.168.40.12: 1 of 3 addresses done."_s);
        // A JetKVM is one this program adds by itself, as a kvmd is.
        QCOMPARE(desk.view.index(0).data(ui::DiscoveryView::FamilyRole).toString(), u"jetkvm"_s);
        QVERIFY(desk.view.index(0).data(ui::DiscoveryView::SupportedRole).toBool());
        desk.probes.answer(1, core::KvmProbe::Kind::Redfish);
        desk.probes.answer(2, core::KvmProbe::Kind::Kvmd);
        QTRY_VERIFY(!desk.view.busy());
        QCOMPARE(desk.view.state(), u"complete"_s);
        QCOMPARE(desk.view.count(), 3);
        QCOMPARE(desk.view.said(), u"Asked 3 addresses. 3 devices were found."_s);
        QVERIFY(!desk.view.saidBad());
        // A server's controller too, from M7 1b-i on: this program adds one by itself.
        QCOMPARE(desk.view.index(1).data(ui::DiscoveryView::FamilyRole).toString(), u"redfish"_s);
        QVERIFY(desk.view.index(1).data(ui::DiscoveryView::SupportedRole).toBool());
        QVERIFY(desk.view.index(2).data(ui::DiscoveryView::SupportedRole).toBool());
        desk.view.choose(-1);
        desk.view.choose(99);
        QVERIFY(chosen.isEmpty());
        // Each with the family of what answered there.
        desk.view.choose(2);
        QCOMPARE(chosen.count(), 1);
        QCOMPARE(chosen.at(0).at(0).toString(), u"https://192.168.40.12"_s);
        QCOMPARE(chosen.at(0).at(1).toString(), u"kvmd"_s);
        desk.view.choose(0);
        QCOMPARE(chosen.count(), 2);
        QCOMPARE(chosen.at(1).at(0).toString(), u"https://192.168.40.10"_s);
        QCOMPARE(chosen.at(1).at(1).toString(), u"jetkvm"_s);
        desk.view.choose(1);
        QCOMPARE(chosen.count(), 3);
        QCOMPARE(chosen.at(2).at(0).toString(), u"https://192.168.40.11"_s);
        QCOMPARE(chosen.at(2).at(1).toString(), u"redfish"_s);
        // Selection supplies no credential or trusted certificate and invokes no add operation.
        desk.view.setActive(false);
        desk.view.choose(2);
        QCOMPARE(chosen.count(), 3);
    }

    void aNetworkIsAskedAtItsMachinesAndNoOtherIsAskedUntilItIsTicked()
    {
        Desk desk;
        desk.open();
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 5);
        QCOMPARE(desk.view.total(), 5);
        QStringList hosts;
        for (const auto& pending : desk.probes.pending) {
            hosts.append(pending.address.host());
        }
        QCOMPARE(hosts, (QStringList{u"192.168.40.2"_s, u"192.168.40.3"_s, u"192.168.40.4"_s, u"192.168.40.5"_s,
                                     u"192.168.40.6"_s}));
        // (While it searches, nothing can be ticked, typed, or gone back to.)
        desk.view.selectNetwork(1, true);
        desk.view.setManualScope(u"192.168.50.10"_s);
        desk.view.backToNetworks();
        QCOMPARE(desk.view.ticks(), (QList<bool>{true, false}));
        QVERIFY(desk.view.manualScope().isEmpty());
        QVERIFY(desk.view.busy());
        QVERIFY(desk.view.showsFound());
        desk.view.stop();
        desk.view.selectNetwork(1, true);
        desk.view.start();
        QVERIFY(desk.view.busy());
        QCOMPARE(desk.view.total(), 5 + 253);
        QTRY_VERIFY(desk.probes.pending.size() > 10);
        QCOMPARE(desk.probes.pending.at(10).address.host(), u"10.0.0.2"_s);
        desk.view.stop();
    }

    // A search that is stopped keeps what it found, and says how far it came; and from there the way leads back.
    void aStoppedSearchKeepsWhatItFoundAndSaysHowFarItCame()
    {
        Desk desk;
        desk.open();
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 5);
        desk.view.stop();
        QCOMPARE(desk.view.state(), u"stopped"_s);
        QCOMPARE(desk.view.said(), u"The search was stopped."_s);
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 10);
        desk.probes.answer(6, core::KvmProbe::Kind::Kvmd);
        QTRY_COMPARE(desk.view.completed(), 1);
        desk.view.stop();
        QCOMPARE(desk.view.said(), u"The search was stopped after 1 of its 5 addresses. 1 device was found."_s);
        QCOMPARE(desk.view.count(), 1);
        QVERIFY(desk.view.showsFound());
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 15);
        desk.probes.answer(10, core::KvmProbe::Kind::Kvmd);
        desk.probes.answer(11, core::KvmProbe::Kind::JetKvm);
        QTRY_COMPARE(desk.view.completed(), 2);
        desk.view.stop();
        QCOMPARE(desk.view.said(), u"The search was stopped after 2 of its 5 addresses. 2 devices were found."_s);
        desk.view.backToNetworks();
        QVERIFY(!desk.view.showsFound());
        QCOMPARE(desk.view.count(), 0);
        QVERIFY(desk.view.said().isEmpty());
        QCOMPARE(desk.view.ticks(), (QList<bool>{true, false}));
        QVERIFY(desk.view.canSearch());
    }

    void aSearchThatTakesTooLongEndsWithWhatItFoundAndSaysSo()
    {
        Desk desk;
        desk.open();
        desk.scanner.goBy({.endsAfterMs = 1000});
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 5);
        desk.probes.answer(2, core::KvmProbe::Kind::Kvmd);
        QTRY_VERIFY(!desk.view.busy());
        QCOMPARE(desk.view.state(), u"stopped"_s);
        QCOMPARE(desk.view.said(), u"The search was stopped after 1 of its 5 addresses: one search takes 1 seconds at "
                                   "the most. 1 device was found."_s);
        // The next one that is stopped is stopped by somebody.
        desk.view.start();
        desk.view.stop();
        QCOMPARE(desk.view.said(), u"The search was stopped."_s);
    }

    // A tailnet is a row beside the networks, ticked until somebody unticks it, and asked only at Search.
    void aTailnetIsAskedOnlyAtSearchAndWhereItIsTicked()
    {
        TailnetDesk desk;
        const QVariantList rows = desk.view.networks();
        QCOMPARE(rows.size(), 4);
        for (qsizetype index = 0; index < rows.size(); ++index) {
            QCOMPARE(rows.at(index).toMap().value(u"tailnet"_s).toBool(), index >= 2);
        }
        QCOMPARE(desk.view.ticks(), (QList<bool>{true, false, true, true}));
        QCOMPARE(rows.at(2).toMap().value(u"network"_s).toString(), u"Tailscale"_s);
        QCOMPARE(rows.at(2).toMap().value(u"hint"_s).toString(), u"its other machines, whatever network they are on"_s);
        QCOMPARE(rows.at(3).toMap().value(u"network"_s).toString(), u"NetBird"_s);
        QCOMPARE(desk.view.aim(), u"Asks the 5 addresses of 192.168.40.0/29, and the machines of Tailscale and "
                                  "NetBird. This takes some seconds."_s);
        QVERIFY(desk.asked.isEmpty());
        // A network alone asks no tailnet.
        desk.view.selectNetwork(2, false);
        desk.view.selectNetwork(3, false);
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 5);
        QVERIFY(desk.asked.isEmpty());
        desk.view.stop();
        desk.view.selectNetwork(0, false);
        // Nor does a row that is not there.
        desk.view.selectNetwork(4, true);
        QVERIFY(!desk.view.canSearch());
        desk.view.start();
        QVERIFY(!desk.view.busy());
        // NetBird alone: Tailscale is not asked, and neither is a network.
        desk.view.selectNetwork(3, true);
        QCOMPARE(desk.view.aim(), u"Asks the machines of NetBird."_s);
        QVERIFY(desk.asked.isEmpty());
        desk.view.start();
        QVERIFY(desk.view.busy());
        QCOMPARE(desk.view.said(), u"Asking which machines there are"_s + QChar(0x2026));
        QTRY_COMPARE(desk.asked.size(), 1);
        QCOMPARE(desk.asked.constFirst().network, core::tailnet::Network::NetBird);
        desk.asked.constFirst().done({{{u"100.92.0.7"_s, u"office-kvm"_s}}, u"more there"_s});
        QTRY_COMPARE(desk.probes.pending.size(), 6);
        QCOMPARE(desk.view.total(), 1);
        QCOMPARE(desk.view.said(), u"Asking NetBird: 0 of 1 address done."_s);
        QCOMPARE(desk.view.notes(), QStringList{u"more there"_s});
        desk.probes.answer(5, core::KvmProbe::Kind::Kvmd);
        QTRY_COMPARE(desk.view.count(), 1);
        QCOMPARE(desk.view.index(0).data(ui::DiscoveryView::NameRole).toString(), u"office-kvm"_s);
        // What is handed to the box that adds it is its address alone.
        const QSignalSpy chosen(&desk.view, &ui::DiscoveryView::addressChosen);
        desk.view.choose(0);
        QCOMPARE(chosen.count(), 1);
        QCOMPARE(chosen.at(0).at(0).toString(), u"https://100.92.0.7"_s);
        // The next search has notes of its own, and an opened box starts with none.
        QTRY_VERIFY(!desk.view.busy());
        desk.view.start();
        QVERIFY(desk.view.busy());
        QVERIFY(desk.view.notes().isEmpty());
        QTRY_COMPARE(desk.asked.size(), 2);
        desk.asked.constLast().done({{}, u"nobody"_s});
        QTRY_VERIFY(!desk.view.busy());
        QCOMPARE(desk.view.state(), u"complete"_s);
        QCOMPARE(desk.view.said(), u"There was no machine to ask."_s);
        QCOMPARE(desk.view.notes(), QStringList{u"nobody"_s});
        desk.view.prepare();
        QVERIFY(desk.view.notes().isEmpty());
        QVERIFY(!desk.view.showsFound());
    }

    // On the screen: the row, that the tailnet is being asked, what is to be known of it, and what a find is called.
    void aTailnetsRowNoteAndNamesAreOnTheScreen()
    {
        TailnetDesk desk;
        QQmlEngine engine;
        const QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        const std::unique_ptr<QObject> root = opened(engine, desk.view);
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        auto* box = window->findChild<QObject*>(u"discoverBox"_s);
        QVERIFY(box != nullptr);
        QList<QQuickItem*> rows;
        QList<QQuickItem*> hints;
        itemsNamed(window->contentItem(), u"discoveryNetwork"_s, rows);
        itemsNamed(window->contentItem(), u"discoveryNetworkHint"_s, hints);
        QCOMPARE(rows.size(), 4);
        QCOMPARE(hints.size(), 4);
        QCOMPARE(rows.at(0)->property("text").toString(), u"192.168.40.0/29"_s);
        QCOMPARE(rows.at(2)->property("text").toString(), u"Tailscale"_s);
        QCOMPARE(hints.at(2)->property("text").toString(), u"its other machines, whatever network they are on"_s);
        only(desk.view, {});
        desk.view.selectNetwork(2, true);
        QQuickItem* start = itemNamed(window->contentItem(), u"discoveryStart"_s);
        QQuickItem* status = itemNamed(window->contentItem(), u"discoveryStatus"_s);
        QVERIFY(start != nullptr && status != nullptr);
        QVERIFY(QMetaObject::invokeMethod(start, "clicked"));
        QTRY_COMPARE(desk.asked.size(), 1);
        QCOMPARE(status->property("text").toString(), u"Asking which machines there are"_s + QChar(0x2026));
        // (Somebody else's text, shown as it is written.)
        desk.asked.constFirst().done({{{u"100.64.0.7"_s, u"<b>rack</b>"_s}, {u"100.64.0.8"_s, {}}}, u"a note"_s});
        QTRY_COMPARE(desk.probes.pending.size(), 2);
        QCOMPARE(status->property("text").toString(), u"Asking Tailscale: 0 of 2 addresses done."_s);
        QQuickItem* note = itemNamed(window->contentItem(), u"discoveryNote"_s);
        QVERIFY(note != nullptr && note->isVisible());
        QCOMPARE(note->property("text").toString(), u"a note"_s);
        desk.probes.answer(0, core::KvmProbe::Kind::Kvmd);
        desk.probes.answer(1, core::KvmProbe::Kind::Kvmd);
        QTRY_COMPARE(desk.view.count(), 2);
        QList<QQuickItem*> found;
        const auto look = [&] {
            found.clear();
            itemsNamed(window->contentItem(), u"discoveryAddress"_s, found);
            return found.size() == 2;
        };
        QTRY_VERIFY(look());
        const QString named = u"https://100.64.0.7 "_s + QChar(0xb7) + u" <b>rack</b>"_s;
        QCOMPARE(found.at(0)->property("text").toString(), named);
        QCOMPARE(found.at(0)->property("textFormat").toInt(), 0); // (Text.PlainText)
        QCOMPARE(found.at(1)->property("text").toString(), u"https://100.64.0.8"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY(warnings.isEmpty());
    }

    // A KVM on this PC's network and on its tailnet too answers at both, with the one certificate it made itself: it is
    // listed once, as the web's search lists it (`once` of its discover.py), under the address that answered first.
    void aKvmThatShowsOneCertificateAtTwoAddressesIsListedOnce()
    {
        TailnetDesk desk;
        only(desk.view, u"192.168.40.2-192.168.40.3"_s);
        desk.view.selectNetwork(2, true);
        desk.view.start();
        QTRY_COMPARE(desk.asked.size(), 1);
        desk.asked.constFirst().done(
            {{{u"100.64.0.7"_s, u"rack-kvm"_s}, {u"100.64.0.8"_s, u"another"_s}, {u"100.64.0.9"_s, u"again"_s}}, {}});
        QTRY_COMPARE(desk.probes.pending.size(), 5); // (192.168.40.2 and .3, and those three)
        desk.probes.answer(1, core::KvmProbe::Kind::Kvmd, "its own");
        QTRY_COMPARE(desk.view.count(), 1);
        desk.probes.answer(3, core::KvmProbe::Kind::Kvmd, "another's");
        QTRY_COMPARE(desk.view.count(), 2);
        QCOMPARE(rowOf(desk.view, 0), (QStringList{u"kvmd"_s, u"https://192.168.40.3"_s, QString(), QString()}));
        const QSignalSpy told(&desk.view, &QAbstractItemModel::dataChanged);
        desk.probes.answer(2, core::KvmProbe::Kind::Kvmd, "its own");
        QTRY_COMPARE(desk.view.completed(), 3);
        // Its row stays where it is, and what it is called on the tailnet is its name.
        QCOMPARE(desk.view.count(), 2);
        QCOMPARE(told.count(), 1);
        QCOMPARE(told.at(0).at(0).toModelIndex().row(), 0);
        QCOMPARE(rowOf(desk.view, 0),
                 (QStringList{u"kvmd"_s, u"https://192.168.40.3"_s, u"rack-kvm"_s, u"https://100.64.0.7"_s}));
        desk.probes.answer(4, core::KvmProbe::Kind::Kvmd, "its own");
        desk.probes.answer(0, core::KvmProbe::Kind::JetKvm);
        QTRY_VERIFY(!desk.view.busy());
        QCOMPARE(desk.view.count(), 3);
        QCOMPARE(rowOf(desk.view, 0), (QStringList{u"kvmd"_s, u"https://192.168.40.3"_s, u"rack-kvm"_s,
                                                   u"https://100.64.0.7, https://100.64.0.9"_s}));
        // Another certificate is another KVM.
        QCOMPARE(rowOf(desk.view, 1), (QStringList{u"kvmd"_s, u"https://100.64.0.8"_s, u"another"_s, QString()}));
        const QSignalSpy chosen(&desk.view, &ui::DiscoveryView::addressChosen);
        desk.view.choose(0);
        QCOMPARE(chosen.count(), 1);
        QCOMPARE(chosen.at(0).at(0).toString(), u"https://192.168.40.3"_s);

        // The next search knows nothing of this one's; and where the tailnet answers first, that is the row.
        desk.view.start();
        QTRY_COMPARE(desk.asked.size(), 2);
        desk.asked.constLast().done({{{u"100.64.0.7"_s, u"rack-kvm"_s}}, {}});
        QTRY_COMPARE(desk.probes.pending.size(), 8);
        desk.probes.answer(7, core::KvmProbe::Kind::Kvmd, "its own");
        QTRY_COMPARE(desk.view.count(), 1);
        QCOMPARE(rowOf(desk.view, 0), (QStringList{u"kvmd"_s, u"https://100.64.0.7"_s, u"rack-kvm"_s, QString()}));
        desk.probes.answer(6, core::KvmProbe::Kind::Kvmd, "its own");
        QTRY_COMPARE(desk.view.completed(), 2);
        QCOMPARE(desk.view.count(), 1);
        QCOMPARE(rowOf(desk.view, 0),
                 (QStringList{u"kvmd"_s, u"https://100.64.0.7"_s, u"rack-kvm"_s, u"https://192.168.40.3"_s}));
        desk.view.stop();
    }

    // One machine that answers at every address with one certificate, by mistake or to do harm: its row has a few of
    // the other addresses and says how many more there are, and is made anew for those few alone.
    void aKvmAtVeryManyAddressesIsAShortRow()
    {
        constexpr int all = 200;
        constexpr int others = static_cast<int>(ui::DiscoveryView::mostOthers);
        Desk desk;
        desk.open();
        QQmlEngine engine;
        const QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        const std::unique_ptr<QObject> root = opened(engine, desk.view, {640, 480});
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        only(desk.view, u"10.1.0.1-10.1.0.200"_s);
        const QSignalSpy told(&desk.view, &QAbstractItemModel::dataChanged);
        desk.view.start();
        int answered = 0;
        const auto more = [&desk] { return desk.view.index(0).data(ui::DiscoveryView::MoreRole).toInt(); };
        const auto line = [window] { return itemNamed(window->contentItem(), u"discoveryMore"_s); };
        const auto answerUpTo = [&](int upTo) {
            return QTest::qWaitFor(
                [&] {
                    for (; answered < std::min(upTo, static_cast<int>(desk.probes.pending.size())); ++answered) {
                        desk.probes.answer(answered, core::KvmProbe::Kind::Kvmd, "its own");
                    }
                    return desk.view.completed() == upTo;
                },
                60'000);
        };
        // As many as there is room for: nothing is counted.
        QVERIFY(answerUpTo(1 + others));
        QCOMPARE(more(), 0);
        QTRY_VERIFY(line() != nullptr);
        QVERIFY(!line()->isVisible());
        QVERIFY(answerUpTo(2 + others));
        QCOMPARE(more(), 1);
        QTRY_VERIFY(line()->isVisible());
        QCOMPARE(line()->property("text").toString(), u"And at 1 more address."_s);
        QVERIFY(answerUpTo(all));
        QCOMPARE(desk.view.count(), 1);
        QStringList kept;
        for (int one = 2; one < 2 + others; ++one) {
            kept.append(u"https://10.1.0.%1"_s.arg(one));
        }
        QCOMPARE(desk.view.index(0).data(ui::DiscoveryView::AlsoRole).toStringList(), kept);
        QCOMPARE(more(), all - 1 - others);
        QCOMPARE(line()->property("text").toString(), u"And at 191 more addresses."_s);
        QCOMPARE(line()->property("truncated").toBool(), false);
        QList<QQuickItem*> buttons;
        const auto laidOut = [&] {
            buttons.clear();
            itemsNamed(window->contentItem(), u"discoveryUseOther"_s, buttons);
            return buttons.size() == others;
        };
        QTRY_VERIFY(laidOut());
        // Its lines are built again for those that are on it, and for none of the others.
        const auto rebuilt = std::ranges::count_if(told, [](const QList<QVariant>& each) {
            return each.at(2).value<QList<int>>().contains(ui::DiscoveryView::AlsoRole);
        });
        QCOMPARE(rebuilt, others);
        QVERIFY(warnings.isEmpty());
        keepPictureOf(window, u"one-certificate-everywhere"_s);
    }

    // No other kind is known by its certificate in a search, as in the web's: a maker may put one on every board. And a
    // KVM that shows none is known by nothing.
    void whatACertificateDoesNotTellApartIsListedEach()
    {
        Desk desk;
        desk.open();
        only(desk.view, u"192.168.40.10-192.168.40.16"_s);
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 7);
        int listed = 0;
        const auto answered = [&](int index, core::KvmProbe::Kind kind, const QByteArray& certificate) {
            desk.probes.answer(index, kind, certificate);
            ++listed;
            return QTest::qWaitFor([&] { return desk.view.count() == listed; }, 5'000);
        };
        QVERIFY(answered(0, core::KvmProbe::Kind::JetKvm, "one of all"));
        QVERIFY(answered(1, core::KvmProbe::Kind::JetKvm, "one of all"));
        QVERIFY(answered(2, core::KvmProbe::Kind::Redfish, "one of all"));
        QVERIFY(answered(3, core::KvmProbe::Kind::Redfish, "one of all"));
        for (const QString& pc : {u"https://192.168.40.20:16993"_s, u"https://192.168.40.21:16993"_s}) {
            emit desk.scanner.found({QUrl(pc), core::KvmProbe::Kind::Amt, "one of all", false, {}});
            QCOMPARE(desk.view.count(), ++listed);
        }
        // (A KVM with the certificate a JetKVM or a server shows is not that one.)
        QVERIFY(answered(4, core::KvmProbe::Kind::Kvmd, "one of all"));
        // Over plain HTTP, which is asked where nothing says what it is over HTTPS: no certificate.
        desk.probes.answer(5, core::KvmProbe::Kind::Nothing);
        desk.probes.answer(6, core::KvmProbe::Kind::Nothing);
        QTRY_COMPARE(desk.probes.pending.size(), 9);
        QVERIFY(answered(7, core::KvmProbe::Kind::Kvmd, {}));
        QVERIFY(answered(8, core::KvmProbe::Kind::Kvmd, {}));
        QTRY_VERIFY(!desk.view.busy());
        QCOMPARE(desk.view.count(), 9);
        for (int row = 0; row < desk.view.count(); ++row) {
            QCOMPARE(desk.view.index(row).data(ui::DiscoveryView::AlsoRole).toStringList(), QStringList());
        }
    }

    // On the screen: the other address is said on the row that is there, which stays the row it is, where it is.
    void theOtherAddressOfAKvmIsOnItsRow()
    {
        Desk desk;
        desk.open();
        QQmlEngine engine;
        const QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        const std::unique_ptr<QObject> root = opened(engine, desk.view);
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        only(desk.view, u"192.168.40.10-192.168.40.11"_s);
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 2);
        desk.probes.answer(1, core::KvmProbe::Kind::Kvmd, "its own");
        QList<QQuickItem*> rows;
        const auto look = [&] {
            rows.clear();
            itemsNamed(window->contentItem(), u"discoveryFamily"_s, rows);
            return rows.size() == 1;
        };
        QTRY_VERIFY(look());
        const QPointer<QQuickItem> row = rows.constFirst();
        QCOMPARE(itemNamed(window->contentItem(), u"discoveryAlso"_s), nullptr);
        desk.probes.answer(0, core::KvmProbe::Kind::Kvmd, "its own");
        QTRY_VERIFY(!desk.view.busy());
        QTRY_VERIFY(itemNamed(window->contentItem(), u"discoveryAlso"_s) != nullptr);
        QQuickItem* also = itemNamed(window->contentItem(), u"discoveryAlso"_s);
        QCOMPARE(also->property("text").toString(), u"Also at https://192.168.40.10"_s);
        QCOMPARE(also->property("textFormat").toInt(), 0); // (Text.PlainText)
        QVERIFY(look());
        QCOMPARE(rows.constFirst(), row.data());
        QCOMPARE(row->property("text").toString(), u"PiKVM / Comet (kvmd)"_s);
        QQuickItem* status = itemNamed(window->contentItem(), u"discoveryStatus"_s);
        QVERIFY(status != nullptr);
        QCOMPARE(status->property("text").toString(), u"Asked 2 addresses. 1 device was found."_s);
        QVERIFY(warnings.isEmpty());
    }

    // Either address is one click away, as in the web's list, which has a choice of the address to use: the row's by
    // its own button, which stays at its place in the row, and the other by the one on its line.
    void eitherAddressOfAKvmIsUsedWithOneClick()
    {
        Desk desk;
        desk.open();
        QQmlEngine engine;
        const QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        const std::unique_ptr<QObject> root = opened(engine, desk.view);
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        const auto named = [window](const QString& name) { return itemNamed(window->contentItem(), name); };
        const auto click = [window](const QQuickItem* on) {
            QTest::mouseClick(window, Qt::LeftButton, {},
                              on->mapToScene({on->width() / 2, on->height() / 2}).toPoint());
        };
        only(desk.view, u"192.168.40.10-192.168.40.13"_s);
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 4);
        desk.probes.answer(1, core::KvmProbe::Kind::Kvmd, "its own");
        QTRY_VERIFY(named(u"discoveryChoose"_s) != nullptr);
        const QPointer<QQuickItem> use = named(u"discoveryChoose"_s);
        const QPointer<QQuickItem> address = named(u"discoveryAddress"_s);
        QTRY_VERIFY(use->mapToItem(address, {0, 0}).y() > 0);
        const QPointF place = use->mapToItem(address, {0, 0});
        desk.probes.answer(0, core::KvmProbe::Kind::Kvmd, "its own");
        desk.probes.answer(2, core::KvmProbe::Kind::Kvmd, "its own");
        QList<QQuickItem*> others;
        const auto laidOut = [&] {
            others.clear();
            itemsNamed(window->contentItem(), u"discoveryUseOther"_s, others);
            return others.size() == 2 &&
                   others.at(1)->mapToScene({0, 0}).y() > others.at(0)->mapToScene({0, 0}).y() + 20;
        };
        QTRY_VERIFY(laidOut());
        QVERIFY(use != nullptr && address != nullptr);
        QCOMPARE(use->mapToItem(address, {0, 0}), place);
        for (const QQuickItem* other : std::as_const(others)) {
            QCOMPARE(other->property("text").toString(), u"Use this address"_s);
        }

        // It is handed on as the row's own is, and the search ends with it.
        QVERIFY(desk.view.busy());
        const QSignalSpy chosen(&desk.view, &ui::DiscoveryView::addressChosen);
        click(others.at(1));
        QCOMPARE(chosen.count(), 1);
        QCOMPARE(chosen.at(0).at(0).toString(), u"https://192.168.40.12"_s);
        QCOMPARE(chosen.at(0).at(1).toString(), u"kvmd"_s);
        QVERIFY(!desk.view.busy());
        click(others.at(0));
        QCOMPARE(chosen.count(), 2);
        QCOMPARE(chosen.at(1).at(0).toString(), u"https://192.168.40.10"_s);
        click(use);
        QCOMPARE(chosen.count(), 3);
        QCOMPARE(chosen.at(2).at(0).toString(), u"https://192.168.40.11"_s);
        // What is not there is not chosen, and nothing is once the box is not the one in front.
        desk.view.chooseOther(0, -1);
        desk.view.chooseOther(0, 2);
        desk.view.chooseOther(-1, 0);
        desk.view.chooseOther(1, 0);
        desk.view.setActive(false);
        desk.view.chooseOther(0, 0);
        QCOMPARE(chosen.count(), 3);
        QVERIFY(warnings.isEmpty());
    }

    void aSearchOfVeryManyIsAskedAboutAndAnyChangeTakesTheQuestionBack()
    {
        Desk desk;
        desk.open();
        only(desk.view, u"192.168.40.0/21"_s);
        QVERIFY(desk.view.confirmation().isEmpty());
        desk.view.start(true); // (a yes to a question nobody was asked)
        QVERIFY(desk.view.confirmationNeeded());
        QVERIFY2(desk.view.confirmation().startsWith(u"That is 2,045 addresses, and asking them all can take about "_s),
                 qPrintable(desk.view.confirmation()));
        QVERIFY(!desk.view.busy());
        desk.view.setManualScope(u"192.168.48.0/21"_s);
        QVERIFY(!desk.view.confirmationNeeded());
        desk.view.answer(true); // (nor was this one)
        QVERIFY(!desk.view.busy());
        desk.view.start();
        QVERIFY(desk.view.confirmationNeeded());
        desk.view.answer(false);
        QVERIFY(!desk.view.confirmationNeeded());
        QVERIFY(!desk.view.busy());
        QVERIFY(!desk.view.showsFound());
        QTest::qWait(0);
        QVERIFY(desk.probes.pending.isEmpty());
        desk.view.start();
        desk.view.answer(true);
        QVERIFY(desk.view.busy());
        QVERIFY(!desk.view.confirmationNeeded());
        QCOMPARE(desk.view.total(), 2046);
        QTRY_VERIFY(!desk.probes.pending.isEmpty());
        desk.view.stop();
        QVERIFY(!desk.view.busy());
        // As many as four networks of the usual size are asked without a question.
        desk.view.setManualScope(u"192.168.48.0/22"_s);
        desk.view.start();
        QVERIFY(!desk.view.confirmationNeeded());
        QVERIFY(desk.view.busy());
        desk.view.stop();
    }

    void aBrokenTlsInstallationShowsItsProblemWithoutPretendingTheSearchCompleted()
    {
        Desk desk;
        desk.open();
        only(desk.view, u"192.168.40.10"_s);
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 1);
        desk.probes.answer(0, core::KvmProbe::Kind::NotAsked);
        QTRY_VERIFY(!desk.view.busy());
        QCOMPARE(desk.view.state(), u"failed"_s);
        QVERIFY(desk.view.saidBad());
        QVERIFY(!desk.view.said().isEmpty());
        QCOMPARE(desk.view.completed(), 0);
        QCOMPARE(desk.probes.pending.size(), 1);
    }

    void hidingClosingAndDestroyingTheViewCancelOutstandingWork()
    {
        Desk desk;
        desk.open();
        only(desk.view, u"192.168.40.10"_s);
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 1);
        desk.view.setActive(false);
        QVERIFY(!desk.view.busy());
        QCOMPARE(desk.view.state(), u"stopped"_s);
        QVERIFY(desk.probes.pending.at(0).lifetime.isNull());
        desk.probes.answer(0, core::KvmProbe::Kind::Kvmd);
        QCOMPARE(desk.view.count(), 0);
        desk.view.start();
        QVERIFY(!desk.view.busy());
        desk.view.closed();
        QCOMPARE(desk.view.state(), u"idle"_s);
        QCOMPARE(desk.view.total(), 0);
        {
            ui::DiscoveryView another(desk.scanner, thisPc());
            another.prepare();
            another.setActive(true);
            only(another, u"192.168.40.20"_s);
            another.start();
            QTRY_COMPARE(desk.probes.pending.size(), 2);
        }
        QVERIFY(!desk.scanner.running());
        QVERIFY(desk.probes.pending.at(1).lifetime.isNull());
    }

    void screenSearchStopAndCloseUseTheSameLifecycle()
    {
        Desk desk;
        QQmlEngine engine;
        const QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            import Qkvm
            Window {
                required property DiscoveryView view
                width: 800; height: 700
                DiscoverKvms {
                    objectName: "discoverBox"
                    discovery: view
                }
            }
        )",
                          QUrl());
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> root(
            component.createWithInitialProperties({{u"view"_s, QVariant::fromValue(&desk.view)}}));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        window->show();
        QObject* box = window->findChild<QObject*>(u"discoverBox"_s);
        QVERIFY(box != nullptr);
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        desk.view.setActive(true);
        QVERIFY(desk.probes.pending.isEmpty());
        only(desk.view, u"192.168.40.10"_s);
        QQuickItem* start = itemNamed(window->contentItem(), u"discoveryStart"_s);
        QVERIFY(start != nullptr);
        QVERIFY(QMetaObject::invokeMethod(start, "clicked"));
        QTRY_COMPARE(desk.probes.pending.size(), 1);
        QQuickItem* stop = itemNamed(window->contentItem(), u"discoveryStop"_s);
        QVERIFY(stop != nullptr);
        QVERIFY(stop->isVisible() && stop->isEnabled());
        QVERIFY(!start->isEnabled());
        clickOn(window, stop);
        QVERIFY(!desk.view.busy());
        QVERIFY(stop->isVisible() && !stop->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(start, "clicked"));
        QTRY_COMPARE(desk.probes.pending.size(), 2);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY(!desk.view.busy());
        QCOMPARE(desk.view.state(), u"idle"_s);
        QVERIFY(warnings.isEmpty());
    }

    // One box that holds still: whatever it shows, what is pressed and typed into stays where it is, all of it is in
    // the window, and what it says is there to be read whole.
    // A slip of the hand ends no search, and throws nothing away that was found: a click beside the box closes it only
    // while there are networks to choose from. Esc is meant, and closes it at any time.
    void aClickBesideTheBoxLosesNothing()
    {
        Desk desk;
        QQmlEngine engine;
        const QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        desk.view.setActive(true);
        const std::unique_ptr<QObject> root = opened(engine, desk.view, {1000, 700});
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        auto* box = window->findChild<QObject*>(u"discoverBox"_s);
        const auto isOpen = [box] { return box->property("opened").toBool(); };
        const auto clickBeside = [window] { QTest::mouseClick(window, Qt::LeftButton, {}, {20, 350}); };
        // Over another box, as it is in the program (the one that adds a KVM): a click does not go through to that.
        const auto* under = window->findChild<QObject*>(u"underBox"_s);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(window->findChild<QObject*>(u"underBox"_s), "open"));
        QTRY_VERIFY(under->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(isOpen());
        only(desk.view, u"192.168.40.10-192.168.40.11"_s);
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 2);
        desk.probes.answer(0, core::KvmProbe::Kind::Kvmd);
        QTRY_COMPARE(desk.view.count(), 1);
        clickBeside();
        QVERIFY(isOpen());
        QVERIFY(desk.view.busy());
        QCOMPARE(desk.view.count(), 1);
        desk.probes.answer(1, core::KvmProbe::Kind::Nothing);
        QTRY_COMPARE(desk.probes.pending.size(), 3); // (over plain HTTP then)
        desk.probes.answer(2, core::KvmProbe::Kind::Nothing);
        QTRY_VERIFY(!desk.view.busy());
        clickBeside();
        QVERIFY(isOpen());
        QCOMPARE(desk.view.count(), 1);
        // Back at the networks there is nothing to lose: the same click closes it, and at once.
        desk.view.backToNetworks();
        clickBeside();
        QVERIFY(!isOpen());
        QTRY_VERIFY(!box->property("visible").toBool());
        // Esc, while it searches.
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(isOpen());
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 5);
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(!isOpen());
        QVERIFY(!desk.view.busy());
        QVERIFY(under->property("opened").toBool());
        QVERIFY(warnings.isEmpty());
    }

    void theBoxHoldsStillWhateverItShows_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::newRow("the smallest window") << QSize(640, 400);
        QTest::newRow("a larger one") << QSize(1000, 900);
    }

    void theBoxHoldsStillWhateverItShows()
    {
        QFETCH(const QSize, size);
        TailnetDesk desk;
        QQmlEngine engine;
        const QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        const std::unique_ptr<QObject> root = opened(engine, desk.view, size);
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        QTRY_COMPARE(window->size(), size);
        const auto named = [window](const QString& name) { return itemNamed(window->contentItem(), name); };
        const QStringList still{u"discoveryAim"_s,      u"discoveryStop"_s,  u"discoveryStart"_s,
                                u"discoveryContents"_s, u"discoveryScope"_s, u"discoveryScopeHint"_s,
                                u"discoveryBack"_s,     u"closeBox"_s};
        const auto places = [&] {
            QList<QRectF> all;
            for (const QString& name : still) {
                const QQuickItem* one = named(name);
                all.append(one != nullptr && one->isVisible() ? placeOf(one) : QRectF());
            }
            return all;
        };
        const QList<QRectF> first = places();
        for (qsizetype one = 0; one < first.size(); ++one) {
            QVERIFY2(!first.at(one).isEmpty() && QRectF({0, 0}, QSizeF(size)).contains(first.at(one)),
                     qPrintable(still.at(one)));
            for (qsizetype other = 0; other < one; ++other) {
                QVERIFY2(!first.at(one).intersects(first.at(other)),
                         qPrintable(still.at(one) + u" lies over "_s + still.at(other)));
            }
        }
        int pictures = 0;
        const auto holds = [&](const char* state) {
            QTest::qWait(50); // (laid out anew, if anything is)
            const QList<QRectF> now = places();
            bool good = true;
            for (qsizetype one = 0; one < now.size(); ++one) {
                if (now.at(one) != first.at(one)) {
                    qWarning("%s: %s moved", state, qPrintable(still.at(one)));
                    good = false;
                }
            }
            for (const QString& name : {u"discoveryAim"_s, u"discoveryScopeHint"_s, u"discoveryStatus"_s}) {
                const QQuickItem* text = named(name);
                if (text == nullptr || text->property("truncated").toBool()) {
                    qWarning("%s: %s is cut short: \"%s\"", state, qPrintable(name),
                             text != nullptr ? qPrintable(text->property("text").toString()) : "");
                    good = false;
                }
            }
            keepPictureOf(window, u"discover-%1-%2"_s.arg(size.width()).arg(++pictures, 2, 10, u'0'));
            return good;
        };
        QVERIFY(holds("the networks"));
        only(desk.view, {});
        QVERIFY(holds("nothing ticked"));
        for (const QString& typed :
             {u"192.168.100.100-193.168.100.200"_s, u"a.word.that.is.longer.than.anything.that.is.quoted.whole"_s,
              u"192.168.0.0/16"_s, u"10.0.0.1"_s}) {
            desk.view.setManualScope(typed);
            QVERIFY(!desk.view.canSearch());
            QVERIFY(holds(qPrintable(typed)));
        }
        // As long as its first line can be.
        only(desk.view, u"192.168.148.0/24 192.168.149.0/24 192.168.150.0/24 192.168.151.0/24"_s);
        desk.view.selectNetwork(2, true);
        desk.view.selectNetwork(3, true);
        QVERIFY(holds("four networks and two tailnets"));
        clickOn(window, named(u"discoveryStart"_s));
        QTRY_COMPARE(desk.asked.size(), 2);
        QVERIFY(holds("asking which machines there are"));
        desk.asked.at(0).done({{{u"100.64.0.7"_s, u"rack-kvm"_s}}, u"A note of the first tailnet."_s});
        desk.asked.at(1).done({{}, u"A note of the second tailnet."_s});
        QTRY_COMPARE(desk.probes.pending.size(), core::Discovery::maxConcurrent);
        QVERIFY(holds("searching"));
        for (int index = 0; index < 8; ++index) {
            desk.probes.answer(index, index % 2 == 0 ? core::KvmProbe::Kind::Kvmd : core::KvmProbe::Kind::Redfish);
        }
        QTRY_COMPARE(desk.view.count(), 8);
        QVERIFY(holds("searching, with finds"));
        clickOn(window, named(u"discoveryStop"_s));
        QVERIFY(!desk.view.busy());
        QVERIFY(holds("stopped"));
        clickOn(window, named(u"discoveryBack"_s));
        QVERIFY(!desk.view.showsFound());
        QVERIFY(holds("the networks again"));

        const int before = static_cast<int>(desk.probes.pending.size());
        only(desk.view, u"192.168.50.10"_s);
        clickOn(window, named(u"discoveryStart"_s));
        QTRY_COMPARE(desk.probes.pending.size(), before + 1);
        desk.probes.answer(before, core::KvmProbe::Kind::Nothing);
        QTRY_COMPARE(desk.probes.pending.size(), before + 2); // (over plain HTTP)
        desk.probes.answer(before + 1, core::KvmProbe::Kind::Nothing);
        QTRY_VERIFY(!desk.view.busy());
        const QQuickItem* nothing = named(u"discoveryNothing"_s);
        QVERIFY(nothing != nullptr && nothing->isVisible());
        QVERIFY(placeOf(named(u"discoveryContents"_s)).contains(placeOf(nothing)));
        QVERIFY(holds("nothing found"));
        clickOn(window, named(u"discoveryStart"_s));
        QTRY_COMPARE(desk.probes.pending.size(), before + 3);
        desk.probes.answer(before + 2, core::KvmProbe::Kind::NotAsked);
        QTRY_VERIFY(!desk.view.busy());
        QVERIFY(desk.view.saidBad());
        QVERIFY(!nothing->isVisible());
        QVERIFY(holds("failed"));
        QVERIFY(warnings.isEmpty());
    }

    // By the keyboard: it begins at Search, or at the line where there is nothing to search yet; Enter in the line
    // searches; and a network is ticked anywhere on its row.
    void theBoxIsUsedByKeyboardAndByAClickOnARow()
    {
        Desk desk;
        desk.open();
        QQmlEngine engine;
        const QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        const std::unique_ptr<QObject> root = opened(engine, desk.view);
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        auto* box = window->findChild<QObject*>(u"discoverBox"_s);
        const auto named = [window](const QString& name) { return itemNamed(window->contentItem(), name); };
        QCOMPARE(window->activeFocusItem(), named(u"discoveryStart"_s));
        QList<QQuickItem*> rows;
        itemsNamed(window->contentItem(), u"discoveryNetwork"_s, rows);
        QCOMPARE(rows.size(), 2);
        clickOn(window, rows.at(1));
        QCOMPARE(desk.view.ticks(), (QList<bool>{true, true}));
        QVERIFY(rows.at(1)->property("checked").toBool());
        clickOn(window, rows.at(0));
        clickOn(window, rows.at(1));
        QCOMPARE(desk.view.ticks(), (QList<bool>{false, false}));
        QVERIFY(!named(u"discoveryStart"_s)->isEnabled());

        // Opened again with nothing ticked.
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        QVERIFY(named(u"discoveryScope"_s)->property("hasKeyboard").toBool());
        for (const char letter : {'1', '9', '2', '.', '1', '6', '8', '.', '5', '0', '.', '9'}) {
            QTest::keyClick(window, letter);
        }
        QCOMPARE(desk.view.manualScope(), u"192.168.50.9"_s);
        QCOMPARE(named(u"discoveryAim"_s)->property("text").toString(),
                 u"Asks 192.168.50.9. This takes some seconds."_s);
        QVERIFY(desk.probes.pending.isEmpty());
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(desk.view.busy());
        QTRY_COMPARE(desk.probes.pending.size(), 1);
        QCOMPARE(desk.probes.pending.at(0).address, QUrl(u"https://192.168.50.9"_s));
        // The line is off while it searches, and Stop has the keyboard.
        QCOMPARE(window->activeFocusItem(), named(u"discoveryStop"_s));
        QTest::keyClick(window, Qt::Key_Space);
        QVERIFY(!desk.view.busy());
        QVERIFY(warnings.isEmpty());
    }

    // The question before a search of very many: over the box, answered by its own two buttons or by Esc, which closes
    // it and not the box.
    void theQuestionBeforeASearchOfVeryMany()
    {
        Desk desk;
        desk.open();
        QQmlEngine engine;
        const QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        const std::unique_ptr<QObject> root = opened(engine, desk.view, {640, 400});
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        auto* box = window->findChild<QObject*>(u"discoverBox"_s);
        auto* question = window->findChild<QObject*>(u"discoveryQuestion"_s);
        QVERIFY(box != nullptr && question != nullptr);
        const auto named = [window](const QString& name) { return itemNamed(window->contentItem(), name); };
        only(desk.view, u"192.168.40.0/21"_s);
        const auto asked = [&] {
            clickOn(window, named(u"discoveryStart"_s));
            return QTest::qWaitFor([&] { return question->property("opened").toBool(); }, 5'000);
        };
        const auto isAway = [&] {
            return QTest::qWaitFor([&] { return !question->property("visible").toBool(); }, 5'000) &&
                   box->property("opened").toBool() && !desk.view.confirmationNeeded();
        };
        QVERIFY(asked());
        const QQuickItem* text = named(u"discoveryConfirmation"_s);
        QVERIFY(text != nullptr && text->isVisible());
        QCOMPARE(text->property("text").toString(), desk.view.confirmation());
        for (const QString& name : {u"discoveryConfirmation"_s, u"discoveryNo"_s, u"discoveryYes"_s}) {
            QVERIFY2(QRectF(0, 0, 640, 400).contains(placeOf(named(name))), qPrintable(name));
        }
        QCOMPARE(window->activeFocusItem(), named(u"discoveryNo"_s));
        clickOn(window, named(u"discoveryNo"_s));
        QVERIFY(isAway());
        QVERIFY(asked());
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(isAway());
        QVERIFY(!desk.view.busy());
        QVERIFY(desk.probes.pending.isEmpty());
        QVERIFY(asked());
        clickOn(window, named(u"discoveryYes"_s));
        QVERIFY(desk.view.busy());
        QVERIFY(isAway());
        QCOMPARE(desk.view.total(), 2045);
        QTRY_COMPARE(desk.probes.pending.size(), core::Discovery::maxConcurrent);
        // The box closed ends the search, and leaves no question behind.
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("visible").toBool());
        QVERIFY(!desk.view.busy());
        QVERIFY(warnings.isEmpty());
    }

    // Where no network is ticked at first, the box says why above them all, seen without scrolling in the smallest
    // window; and it stays true, and there, when one is ticked.
    void whereNoneIsTickedTheBoxSaysWhyAboveTheList_data()
    {
        QTest::addColumn<QList<core::networks::Interface>>("there");
        QTest::addColumn<QString>("why");
        using One = core::networks::Interface;
        QList<One> switches;
        for (quint32 one = 0; one < 30; ++one) {
            switches.append(One{0x0A000001U + (one << 8U),
                                24,
                                u"Switch %1"_s.arg(one + 1),
                                true,
                                u"Hyper-V Virtual Ethernet Adapter"_s,
                                true,
                                false,
                                quint64{5},
                                {}});
        }
        QTest::newRow("a VPN and virtual switches alone")
            << switches
            << u"No network is ticked for you: none is known to lead to the internet by this PC's own network adapter. "
               "Tick one, or type one."_s;
        QTest::newRow("a carrier's network")
            << switches + QList{One{0x64500307U, 24, u"Mobile"_s, false, {}, false, false, quint64{25}, {}}}
            << u"No network is ticked for you: 100.80.3.0/24 is in the range carriers and tailnets use "
               "(100.64.0.0/10), and other people's devices may be on it."_s;
        QTest::newRow("a public network")
            << switches + QList{One{0xC6120001U, 24, u"Fibre"_s, false, {}, false, false, quint64{25}, {}}}
            << u"The main network of this PC (198.18.0.0/24) is not looked through: it is in none of the private "
               "ranges (10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 100.64.0.0/10)."_s;
    }

    void whereNoneIsTickedTheBoxSaysWhyAboveTheList()
    {
        QFETCH(const QList<core::networks::Interface>, there);
        QFETCH(const QString, why);
        Probes probes;
        core::Discovery scanner(probes.asking());
        ui::DiscoveryView view(scanner, core::networks::hereOf(there.constFirst().address, there));
        view.setActive(true);
        QQmlEngine engine;
        const QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        const std::unique_ptr<QObject> root = opened(engine, view, {640, 400});
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        QVERIFY(!view.ticks().contains(true));
        QVERIFY(!view.canSearch());
        QCOMPARE(view.aim(), u"Nothing is ticked. Tick a network, or type one."_s);
        const QQuickItem* said = itemNamed(window->contentItem(), u"discoveryNoneTicked"_s);
        QVERIFY(said != nullptr && said->isVisible());
        QCOMPARE(said->property("text").toString(), why);
        QVERIFY(!said->property("truncated").toBool());
        const QRectF frame = placeOf(itemNamed(window->contentItem(), u"discoveryContents"_s));
        QVERIFY(frame.contains(placeOf(said)));
        // Above every row; and the first of them is there to be ticked, and called what it is.
        QQuickItem* first = nullptr;
        QList<QQuickItem*> rows;
        itemsNamed(window->contentItem(), u"discoveryNetwork"_s, rows);
        for (QQuickItem* row : std::as_const(rows)) {
            QVERIFY(placeOf(row).top() >= placeOf(said).bottom());
            if (first == nullptr || placeOf(row).top() < placeOf(first).top()) {
                first = row;
            }
        }
        // (In the smallest window there is room for half of that row under it.)
        QVERIFY(first != nullptr && frame.contains(placeOf(first).center()));
        // In a window made wider, and as it was again, it is where it was: at the top of the list.
        for (const QSize& size : {QSize{1000, 400}, QSize{640, 400}}) {
            window->resize(size);
            QTRY_COMPARE(window->contentItem()->size().toSize(), size);
            QTRY_VERIFY(placeOf(itemNamed(window->contentItem(), u"discoveryContents"_s)).contains(placeOf(said)));
        }
        const QRectF place = placeOf(said);
        keepPictureOf(window, u"none-ticked-"_s + QString::fromLatin1(QTest::currentDataTag()).replace(u' ', u'-'));
        clickOn(window, first);
        QCOMPARE(view.ticks().count(true), 1);
        QVERIFY(view.canSearch());
        QCOMPARE(placeOf(said), place);
        QVERIFY(probes.pending.isEmpty());
        QVERIFY2(warnings.isEmpty(), "a warning of QML");
    }

    // A PC with very many networks (a virtual switch each): the list scrolls, and follows the keyboard. One that is on
    // none says so, and still searches what is typed.
    void aListOfVeryManyNetworksAndOneOfNone()
    {
        core::networks::Here many;
        for (int one = 0; one < core::networks::mostListed; ++one) {
            core::networks::Network network;
            network.range = {0x0A000000U + (static_cast<quint32>(one) << 8U), 24};
            network.address = network.range.first + 1;
            network.name = u"Switch %1"_s.arg(one + 1);
            network.main = one == 0;
            if (one == 1) {
                network.name = u"vEthernet (Default Switch)"_s;
                network.isVirtual = true;
                network.about = u"Hyper-V Virtual Ethernet Adapter"_s;
                network.partOf = core::networks::Range{0x0A000000U, 20};
            }
            many.networks.append(network);
            many.own.insert(network.address);
        }
        Probes probes;
        core::Discovery scanner(probes.asking());
        ui::DiscoveryView view(scanner, many);
        view.setActive(true);
        QQmlEngine engine;
        const QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        {
            const std::unique_ptr<QObject> root = opened(engine, view, {640, 400});
            auto* window = qobject_cast<QQuickWindow*>(root.get());
            QVERIFY(window != nullptr);
            QList<QQuickItem*> rows;
            const auto all = [&] {
                rows.clear();
                itemsNamed(window->contentItem(), u"discoveryNetwork"_s, rows);
                return rows.size() == core::networks::mostListed;
            };
            QTRY_VERIFY(all());
            QList<QQuickItem*> hints;
            itemsNamed(window->contentItem(), u"discoveryNetworkHint"_s, hints);
            QCOMPARE(hints.size(), rows.size());
            for (const QQuickItem* hint : std::as_const(hints)) {
                QVERIFY2(!hint->property("truncated").toBool(), qPrintable(hint->property("text").toString()));
            }
            QQuickItem* last = nullptr;
            for (QQuickItem* row : std::as_const(rows)) {
                if (row->property("text").toString() == "10.0.31.0/24"_L1) {
                    last = row;
                }
            }
            QVERIFY(last != nullptr);
            const QRectF frame = placeOf(itemNamed(window->contentItem(), u"discoveryContents"_s));
            QVERIFY(!frame.contains(placeOf(last)));
            last->forceActiveFocus(Qt::TabFocusReason);
            QTRY_VERIFY(frame.contains(placeOf(last)));
            // Ticked there, the list stays where it is.
            const QRectF place = placeOf(last);
            clickOn(window, last);
            QVERIFY(view.ticks().constLast());
            QTest::qWait(50);
            QCOMPARE(placeOf(last), place);
        }

        ui::DiscoveryView none(scanner, core::networks::hereOf({}, {}));
        none.setActive(true);
        const std::unique_ptr<QObject> root = opened(engine, none, {640, 400});
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        const QQuickItem* said = itemNamed(window->contentItem(), u"discoveryNoneTicked"_s);
        QVERIFY(said != nullptr && said->isVisible());
        QCOMPARE(said->property("text").toString(), u"No network of this PC is known. Type one."_s);
        QVERIFY(!none.canSearch());
        none.setManualScope(u"192.168.50.10"_s);
        QVERIFY(none.canSearch());
        QVERIFY(warnings.isEmpty());
    }

    void choosingPrefillsTheExistingAddFormWithoutAddingOrRememberingTrust()
    {
        ui::AddKvmView adding;
        ui::ActionsView actions;
        const QSignalSpy addAsked(&adding, &ui::AddKvmView::addAsked);
        QQmlEngine engine;
        const QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            import Qkvm
            Window {
                id: window
                required property AddKvmView adding
                required property ActionsView actions
                width: 800; height: 700
                AddKvm {
                    objectName: "addBox"
                    adding: window.adding
                    actions: window.actions
                }
            }
        )",
                          QUrl());
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> root(component.createWithInitialProperties(
            {{u"adding"_s, QVariant::fromValue(&adding)}, {u"actions"_s, QVariant::fromValue(&actions)}}));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        window->show();
        QObject* box = window->findChild<QObject*>(u"addBox"_s);
        QVERIFY(box != nullptr);
        QVERIFY(QMetaObject::invokeMethod(box, "open"));
        QTRY_VERIFY(box->property("opened").toBool());
        auto* discovery = box->findChild<ui::DiscoveryView*>();
        QVERIFY(discovery != nullptr);
        // The result-selection gate is exercised above; this checks the QML handoff only.
        emit discovery->addressChosen(u"https://192.168.40.12"_s, u"kvmd"_s);
        QObject* address = box->findChild<QObject*>(u"kvmAddress"_s);
        auto* user = box->findChild<QQuickItem*>(u"kvmUser"_s);
        QVERIFY(address != nullptr && user != nullptr);
        QCOMPARE(address->property("text").toString(), u"https://192.168.40.12"_s);
        QVERIFY(user->isVisible());
        QVERIFY(addAsked.isEmpty());
        QVERIFY(adding.certificate().isEmpty());
        // A JetKVM has no user name: while its address stands in the box, there is no line for one,
        // and none is sent.
        user->setProperty("text", u"root"_s);
        emit discovery->addressChosen(u"https://192.168.40.10"_s, u"jetkvm"_s);
        QCOMPARE(address->property("text").toString(), u"https://192.168.40.10"_s);
        QVERIFY(!user->isVisible());
        QVERIFY(QMetaObject::invokeMethod(box, "submit"));
        QCOMPARE(addAsked.count(), 1);
        QCOMPARE(addAsked.constFirst().at(0).toString(), u"https://192.168.40.10"_s);
        QCOMPARE(addAsked.constFirst().at(1).toString(), QString());
        // Another address typed: what is there is not known, and the line is there again.
        address->setProperty("text", u"192.168.40.11"_s);
        QVERIFY(user->isVisible());
        QVERIFY(warnings.isEmpty());
    }
};

int main(int argc, char* argv[])
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    // The off-screen platform knows no fonts but those in a folder it is shown: without Windows' own, no line of text
    // is as long or as high as it will be.
    qputenv("QT_QPA_FONTDIR", qgetenv("SystemRoot") + "/Fonts");
    QGuiApplication app(argc, argv);
    ui::prepareApplication();
    TestDiscoveryView test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_discovery_view.moc"
