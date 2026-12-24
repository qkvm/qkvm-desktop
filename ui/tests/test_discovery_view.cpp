#include <functional>
#include <memory>
#include <utility>

#include <QAbstractItemModelTester>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>

#include <qkvm/core/discovery.h>

#include "actions_view.h"
#include "add_kvm_view.h"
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

QList<core::Discovery::Network> interfaces()
{
    core::Discovery::Network ethernet;
    ethernet.interfaceName = u"ethernet0"_s;
    ethernet.label = u"Ethernet"_s;
    ethernet.address = u"192.168.40.1"_s;
    ethernet.cidr = u"192.168.40.0/30"_s;
    ethernet.prefixLength = 30;
    ethernet.hostCount = 2;
    core::Discovery::Network vpn = ethernet;
    vpn.interfaceName = u"vpn0"_s;
    vpn.label = u"Work VPN"_s;
    vpn.address = u"10.0.0.1"_s;
    vpn.cidr = u"10.0.0.0/8"_s;
    vpn.prefixLength = 8;
    vpn.hostCount = 16'777'214;
    return {ethernet, vpn};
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
    ui::DiscoveryView view{scanner, interfaces(), madeUpTailnets()};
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
    ui::DiscoveryView view{scanner, interfaces()};
    QAbstractItemModelTester model{&view, QAbstractItemModelTester::FailureReportingMode::QtTest};

    void open()
    {
        view.prepare();
        view.setActive(true);
    }
};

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
std::unique_ptr<QObject> opened(QQmlEngine& engine, ui::DiscoveryView& view)
{
    QQmlComponent component(&engine);
    component.setData("import QtQuick\n"
                      "import Qkvm\n"
                      "Window {\n"
                      "    required property DiscoveryView view\n"
                      "    width: 800; height: 900\n"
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
    window->show();
    return QMetaObject::invokeMethod(box, "open") &&
                   QTest::qWaitFor([box] { return box->property("opened").toBool(); }, 5'000)
               ? std::move(root)
               : nullptr;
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
    void openingNeverSelectsOrSearchesAnyNetwork()
    {
        Desk desk;
        QVERIFY(desk.probes.pending.isEmpty());
        desk.open();
        QCOMPARE(desk.view.networks().size(), 2);
        for (const QVariant& row : desk.view.networks()) {
            QVERIFY(!row.toMap().value(u"selected"_s).toBool());
        }
        desk.view.start();
        QVERIFY(!desk.view.busy());
        QVERIFY(!desk.view.problem().isEmpty());
        QVERIFY(desk.probes.pending.isEmpty());
        // Even after a previous selection, reopening starts with no networks selected.
        desk.view.selectNetwork(0, true);
        desk.view.setManualScope(u"192.168.40.10"_s);
        desk.view.prepare();
        QVERIFY(desk.view.manualScope().isEmpty());
        QVERIFY(!desk.view.networks().at(0).toMap().value(u"selected"_s).toBool());
        QVERIFY(desk.probes.pending.isEmpty());
    }

    void resultsArriveIncrementallyAndOnlyAFamilyThisProgramAddsCanSupplyAnAddress()
    {
        Desk desk;
        desk.open();
        desk.view.setManualScope(u"192.168.40.10-192.168.40.12"_s);
        desk.view.start();
        QVERIFY(desk.view.busy());
        QCOMPARE(desk.view.total(), 3);
        QTRY_COMPARE(desk.probes.pending.size(), 3);
        const QSignalSpy chosen(&desk.view, &ui::DiscoveryView::addressChosen);
        desk.probes.answer(0, core::KvmProbe::Kind::JetKvm);
        QTRY_COMPARE(desk.view.count(), 1);
        QTRY_COMPARE(desk.view.completed(), 1);
        QVERIFY(desk.view.busy());
        // A JetKVM is one this program adds by itself, as a kvmd is.
        QCOMPARE(desk.view.index(0).data(ui::DiscoveryView::FamilyRole).toString(), u"jetkvm"_s);
        QVERIFY(desk.view.index(0).data(ui::DiscoveryView::SupportedRole).toBool());
        desk.probes.answer(1, core::KvmProbe::Kind::Redfish);
        desk.probes.answer(2, core::KvmProbe::Kind::Kvmd);
        QTRY_VERIFY(!desk.view.busy());
        QCOMPARE(desk.view.state(), u"complete"_s);
        QCOMPARE(desk.view.count(), 3);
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

    void selectedInterfacesUseTheirActualPrefixAndNeverImplicitlyIncludeVpn()
    {
        Desk desk;
        desk.open();
        desk.view.selectNetwork(0, true);
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 2);
        QCOMPARE(desk.view.total(), 2);
        for (const auto& pending : desk.probes.pending) {
            QVERIFY(pending.address.host().startsWith(u"192.168.40."));
        }
        desk.view.stop();
        desk.view.selectNetwork(1, true);
        desk.view.start();
        QVERIFY(!desk.view.busy());
        QVERIFY(!desk.view.problem().isEmpty());
        QCOMPARE(desk.probes.pending.size(), 2);
    }

    // A tailnet is a row beside the networks, ticked by nobody but the person, and asked only at Search.
    void aTailnetIsAskedOnlyWhereItIsTicked()
    {
        TailnetDesk desk;
        const QVariantList rows = desk.view.networks();
        QCOMPARE(rows.size(), 4);
        for (qsizetype index = 0; index < rows.size(); ++index) {
            QCOMPARE(rows.at(index).toMap().value(u"tailnet"_s).toBool(), index >= 2);
            QVERIFY(!rows.at(index).toMap().value(u"selected"_s).toBool());
        }
        QCOMPARE(rows.at(2).toMap().value(u"label"_s).toString(), u"Tailscale"_s);
        QCOMPARE(rows.at(3).toMap().value(u"label"_s).toString(), u"NetBird"_s);
        // A network alone asks no tailnet.
        desk.view.selectNetwork(0, true);
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 2);
        QVERIFY(desk.asked.isEmpty());
        desk.view.stop();
        desk.view.selectNetwork(0, false);
        // Nor does a row that is not there.
        desk.view.selectNetwork(4, true);
        desk.view.start();
        QVERIFY(!desk.view.busy());
        QVERIFY(!desk.view.problem().isEmpty());
        // NetBird alone: Tailscale is not asked, and neither is a network.
        desk.view.selectNetwork(3, true);
        QVERIFY(desk.view.networks().at(3).toMap().value(u"selected"_s).toBool());
        QVERIFY(desk.asked.isEmpty());
        desk.view.start();
        QVERIFY(desk.view.busy());
        QTRY_COMPARE(desk.asked.size(), 1);
        QCOMPARE(desk.asked.constFirst().network, core::tailnet::Network::NetBird);
        desk.asked.constFirst().done({{{u"100.92.0.7"_s, u"office-kvm"_s}}, u"more there"_s});
        QTRY_COMPARE(desk.probes.pending.size(), 3);
        QCOMPARE(desk.view.total(), 1);
        QCOMPARE(desk.view.notes(), QStringList{u"more there"_s});
        desk.probes.answer(2, core::KvmProbe::Kind::Kvmd);
        QTRY_COMPARE(desk.view.count(), 1);
        QCOMPARE(desk.view.index(0).data(ui::DiscoveryView::NameRole).toString(), u"office-kvm"_s);
        // What is handed to the box that adds it is its address alone.
        const QSignalSpy chosen(&desk.view, &ui::DiscoveryView::addressChosen);
        desk.view.choose(0);
        QCOMPARE(chosen.count(), 1);
        QCOMPARE(chosen.at(0).at(0).toString(), u"https://100.92.0.7"_s);
        // The next search has notes of its own, and an opened box starts with none and nothing ticked.
        QTRY_VERIFY(!desk.view.busy());
        desk.view.start();
        QVERIFY(desk.view.busy());
        QVERIFY(desk.view.notes().isEmpty());
        QTRY_COMPARE(desk.asked.size(), 2);
        desk.asked.constLast().done({{}, u"nobody"_s});
        QTRY_VERIFY(!desk.view.busy());
        QCOMPARE(desk.view.state(), u"complete"_s);
        QCOMPARE(desk.view.notes(), QStringList{u"nobody"_s});
        desk.view.prepare();
        QVERIFY(desk.view.notes().isEmpty());
        QVERIFY(!desk.view.networks().at(3).toMap().value(u"selected"_s).toBool());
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
        itemsNamed(window->contentItem(), u"discoveryNetwork"_s, rows);
        QCOMPARE(rows.size(), 4);
        QCOMPARE(rows.at(2)->property("text").toString(),
                 u"Tailscale, the other machines of your tailnet (at most 256)"_s);
        QVERIFY(rows.at(0)->property("text").toString().contains(u"192.168.40.0/30"_s));
        desk.view.selectNetwork(2, true);
        QQuickItem* start = itemNamed(window->contentItem(), u"discoveryStart"_s);
        QQuickItem* status = itemNamed(window->contentItem(), u"discoveryStatus"_s);
        QVERIFY(start != nullptr && status != nullptr);
        QVERIFY(QMetaObject::invokeMethod(start, "clicked"));
        QTRY_COMPARE(desk.asked.size(), 1);
        QCOMPARE(status->property("text").toString(), u"Asking which machines your tailnet has"_s);
        // (Somebody else's text, shown as it is written.)
        desk.asked.constFirst().done({{{u"100.64.0.7"_s, u"<b>rack</b>"_s}, {u"100.64.0.8"_s, {}}}, u"a note"_s});
        QTRY_COMPARE(desk.probes.pending.size(), 2);
        QVERIFY(status->property("text").toString().startsWith(u"Checked 0 of 2"_s));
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
        desk.view.selectNetwork(0, true);
        desk.view.selectNetwork(2, true);
        desk.view.start();
        QTRY_COMPARE(desk.asked.size(), 1);
        desk.asked.constFirst().done(
            {{{u"100.64.0.7"_s, u"rack-kvm"_s}, {u"100.64.0.8"_s, u"another"_s}, {u"100.64.0.9"_s, u"again"_s}}, {}});
        QTRY_COMPARE(desk.probes.pending.size(), 5); // (192.168.40.1 and .2, and those three)
        desk.probes.answer(1, core::KvmProbe::Kind::Kvmd, "its own");
        QTRY_COMPARE(desk.view.count(), 1);
        desk.probes.answer(3, core::KvmProbe::Kind::Kvmd, "another's");
        QTRY_COMPARE(desk.view.count(), 2);
        QCOMPARE(rowOf(desk.view, 0), (QStringList{u"kvmd"_s, u"https://192.168.40.2"_s, QString(), QString()}));
        const QSignalSpy told(&desk.view, &QAbstractItemModel::dataChanged);
        desk.probes.answer(2, core::KvmProbe::Kind::Kvmd, "its own");
        QTRY_COMPARE(desk.view.completed(), 3);
        // Its row stays where it is, and what it is called on the tailnet is its name.
        QCOMPARE(desk.view.count(), 2);
        QCOMPARE(told.count(), 1);
        QCOMPARE(told.at(0).at(0).toModelIndex().row(), 0);
        QCOMPARE(rowOf(desk.view, 0),
                 (QStringList{u"kvmd"_s, u"https://192.168.40.2"_s, u"rack-kvm"_s, u"https://100.64.0.7"_s}));
        desk.probes.answer(4, core::KvmProbe::Kind::Kvmd, "its own");
        desk.probes.answer(0, core::KvmProbe::Kind::JetKvm);
        QTRY_VERIFY(!desk.view.busy());
        QCOMPARE(desk.view.count(), 3);
        QCOMPARE(rowOf(desk.view, 0), (QStringList{u"kvmd"_s, u"https://192.168.40.2"_s, u"rack-kvm"_s,
                                                   u"https://100.64.0.7, https://100.64.0.9"_s}));
        // Another certificate is another KVM.
        QCOMPARE(rowOf(desk.view, 1), (QStringList{u"kvmd"_s, u"https://100.64.0.8"_s, u"another"_s, QString()}));
        const QSignalSpy chosen(&desk.view, &ui::DiscoveryView::addressChosen);
        desk.view.choose(0);
        QCOMPARE(chosen.count(), 1);
        QCOMPARE(chosen.at(0).at(0).toString(), u"https://192.168.40.2"_s);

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
                 (QStringList{u"kvmd"_s, u"https://100.64.0.7"_s, u"rack-kvm"_s, u"https://192.168.40.2"_s}));
        desk.view.stop();
    }

    // No other kind is known by its certificate in a search, as in the web's: a maker may put one on every board. And a
    // KVM that shows none is known by nothing.
    void whatACertificateDoesNotTellApartIsListedEach()
    {
        Desk desk;
        desk.open();
        desk.view.setManualScope(u"192.168.40.10-192.168.40.16"_s);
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
        desk.view.setManualScope(u"192.168.40.10-192.168.40.11"_s);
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
        QCOMPARE(status->property("text").toString(), u"Search complete "_s + QChar(0xb7) + u" 1 device found"_s);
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
        desk.view.setManualScope(u"192.168.40.10-192.168.40.13"_s);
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

    void aLargeSearchNeedsReviewAndAnyScopeChangeInvalidatesIt()
    {
        Desk desk;
        desk.open();
        desk.view.setManualScope(u"192.168.40.0/23"_s);
        desk.view.start(true);
        QVERIFY(desk.view.confirmationNeeded());
        QCOMPARE(desk.view.planned(), 510);
        QVERIFY(desk.probes.pending.isEmpty());
        desk.view.setManualScope(u"192.168.42.0/23"_s);
        QVERIFY(!desk.view.confirmationNeeded());
        desk.view.start(true);
        QVERIFY(desk.view.confirmationNeeded());
        QVERIFY(!desk.view.busy());
        desk.view.start(true);
        QVERIFY(desk.view.busy());
        QVERIFY(!desk.view.confirmationNeeded());
        QTRY_VERIFY(!desk.probes.pending.isEmpty());
        desk.view.stop();
        QVERIFY(!desk.view.busy());
    }

    void aBrokenTlsInstallationShowsItsProblemWithoutPretendingTheSearchCompleted()
    {
        Desk desk;
        desk.open();
        desk.view.setManualScope(u"192.168.40.10"_s);
        desk.view.start();
        QTRY_COMPARE(desk.probes.pending.size(), 1);
        desk.probes.answer(0, core::KvmProbe::Kind::NotAsked);
        QTRY_VERIFY(!desk.view.busy());
        QCOMPARE(desk.view.state(), u"failed"_s);
        QVERIFY(!desk.view.problem().isEmpty());
        QCOMPARE(desk.view.completed(), 0);
        QCOMPARE(desk.probes.pending.size(), 1);
    }

    void hidingClosingAndDestroyingTheViewCancelOutstandingWork()
    {
        Desk desk;
        desk.open();
        desk.view.setManualScope(u"192.168.40.10"_s);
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
        QVERIFY(desk.view.manualScope().isEmpty());
        {
            ui::DiscoveryView another(desk.scanner, interfaces());
            another.prepare();
            another.setActive(true);
            another.setManualScope(u"192.168.40.20"_s);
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
        desk.view.setManualScope(u"192.168.40.10"_s);
        QQuickItem* start = itemNamed(window->contentItem(), u"discoveryStart"_s);
        QVERIFY(start != nullptr);
        QVERIFY(QMetaObject::invokeMethod(start, "clicked"));
        QTRY_COMPARE(desk.probes.pending.size(), 1);
        QQuickItem* stop = itemNamed(window->contentItem(), u"discoveryStop"_s);
        QVERIFY(stop != nullptr);
        QVERIFY(stop->isVisible());
        QVERIFY(QMetaObject::invokeMethod(stop, "clicked"));
        QVERIFY(!desk.view.busy());
        QVERIFY(QMetaObject::invokeMethod(start, "clicked"));
        QTRY_COMPARE(desk.probes.pending.size(), 2);
        QVERIFY(QMetaObject::invokeMethod(box, "close"));
        QTRY_VERIFY(!box->property("opened").toBool());
        QVERIFY(!desk.view.busy());
        QCOMPARE(desk.view.state(), u"idle"_s);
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

QTEST_MAIN(TestDiscoveryView)
#include "test_discovery_view.moc"
