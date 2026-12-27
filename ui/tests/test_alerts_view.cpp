#include <QCryptographicHash>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "alerts_view.h"
#include "memory_secrets.h"

using namespace Qt::StringLiterals;
using namespace qkvm;

namespace {
base::Result<QByteArray> fast(QByteArrayView text, QByteArrayView salt, const std::stop_token&)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(text);
    hash.addData(salt);
    return hash.result();
}
core::Machine machine(const QString& id, const QString& name)
{
    core::Machine result;
    result.id = id;
    result.name = name;
    return result;
}
core::Status status(const QString& state)
{
    core::Status result;
    result.state = state;
    result.errorMessage = u"Private server reply that must not be persisted"_s;
    return result;
}
void unlock(ui::AppLock& lock)
{
    lock.submit({}, u"example-password"_s, u"example-password"_s);
    QTRY_VERIFY(!lock.busy());
    QVERIFY(!lock.restricted());
}
} // namespace

class TestAlertsView : public QObject {
    Q_OBJECT
private slots:
    void sourceTreeGroupsMachinesAndClearsPrivateInventory()
    {
        QTemporaryDir dir;
        core::testing::MemorySecrets secrets;
        ui::AppLock lock(secrets, fast, [] { return 1000; });
        unlock(lock);
        core::Incidents incidents(dir.filePath(u"history"_s));
        ui::AlertsView view(incidents, lock);
        view.watch(u"server-one"_s, false, u"First server"_s);
        auto first = machine(u"same-id"_s, u"Build <b>machine</b>"_s);
        first.group = u"Office"_s;
        view.inventoryFor(u"server-one"_s, {first, machine(u"ungrouped"_s, u"Z machine"_s)});
        view.watch(u"server-two"_s, false, u"Second server"_s);
        view.inventoryFor(u"server-two"_s, {first});
        const auto rows = view.treeSource(u"server-one"_s).value(u"rows"_s).toList();
        QCOMPARE(rows.size(), 4);
        QCOMPARE(rows.first().toMap().value(u"label"_s).toString(), u"Ungrouped"_s);
        QCOMPARE(rows.last().toMap().value(u"scope"_s).toString(), u"server-one"_s);
        QVERIFY(rows.last().toMap().value(u"key"_s) !=
                view.treeSource(u"server-two"_s).value(u"rows"_s).toList().last().toMap().value(u"key"_s));
        QSignalSpy changed(&view, &ui::AlertsView::changed);
        view.observeFor(u"server-one"_s, {{u"same-id"_s, status(u"online"_s)}}, true);
        QVERIFY(!changed.isEmpty());
        QCOMPARE(
            view.treeSource(u"server-one"_s).value(u"rows"_s).toList().last().toMap().value(u"status"_s).toString(),
            u"Online"_s);
        view.observeFor(u"server-one"_s, {}, false);
        QCOMPARE(
            view.treeSource(u"server-one"_s).value(u"rows"_s).toList().last().toMap().value(u"status"_s).toString(),
            u"Status unavailable"_s);
        view.unavailable(u"server-one"_s, u"First server"_s, u"Sign in to reconnect"_s);
        QVERIFY(view.treeSource(u"server-one"_s).value(u"rows"_s).toList().isEmpty());
        QVERIFY(!view.treeSource(u"server-two"_s).value(u"rows"_s).toList().isEmpty());
        lock.lock();
        QVERIFY(view.treeSource(u"server-two"_s).isEmpty());
    }

    void lockHidesHistoryAndStopsMutationsButMonitoringContinues()
    {
        QTemporaryDir dir;
        core::testing::MemorySecrets secrets;
        ui::AppLock lock(secrets, fast, [] { return 1000; });
        unlock(lock);
        core::Incidents incidents(dir.filePath(u"history"_s));
        ui::AlertsView view(incidents, lock);
        QSignalSpy notifications(&view, &ui::AlertsView::notification);
        view.context(u"pc"_s, true);
        view.inventory({machine(u"a"_s, u"<b>Machine</b>"_s)});
        for (int i = 0; i < 2; ++i)
            view.observe({{u"a"_s, status(u"online"_s)}}, true);
        for (int i = 0; i < 2; ++i)
            view.observe({{u"a"_s, status(u"auth"_s)}}, true);
        QCOMPARE(notifications.size(), 1);
        QCOMPARE(view.attention(), 1);
        const QString id = view.entries().front().toMap().value(u"id"_s).toString();
        lock.lock();
        QVERIFY(view.entries().isEmpty());
        QCOMPARE(view.attention(), 0);
        view.acknowledge(id);
        view.pause(true);
        QVERIFY(!incidents.entries(u"pc"_s).front().acknowledged);
        QVERIFY(!incidents.pausedUntil(u"pc"_s).isValid());
        for (int i = 0; i < 2; ++i)
            view.observe({{u"a"_s, status(u"online"_s)}}, true);
        QCOMPARE(notifications.size(), 1);
        QVERIFY(incidents.entries(u"pc"_s).front().closed.isValid());
        QVERIFY(incidents.flush());
        QFile file(dir.filePath(u"history"_s));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(!file.readAll().contains("Private server reply"));
    }

    void serverScopesAndRevokedMachineAccessHideOldHistory()
    {
        QTemporaryDir dir;
        core::testing::MemorySecrets secrets;
        ui::AppLock lock(secrets, fast, [] { return 1000; });
        unlock(lock);
        core::Incidents incidents(dir.filePath(u"history"_s));
        ui::AlertsView view(incidents, lock);
        view.context(u"server-one-account-one"_s, false);
        view.inventory({machine(u"a"_s, u"Restricted machine"_s)});
        for (int i = 0; i < 2; ++i)
            view.observe({{u"a"_s, status(u"offline"_s)}}, true);
        QCOMPARE(view.entries().size(), 1);
        const QString id = view.entries().front().toMap().value(u"id"_s).toString();
        view.inventory({});
        view.setHistory(true);
        QVERIFY(view.entries().isEmpty());
        view.acknowledge(id);
        QVERIFY(!incidents.entries(u"server-one-account-one"_s).front().acknowledged);
        view.context(u"server-one-account-two"_s, false);
        view.inventory({machine(u"a"_s, u"Same id, different access"_s)});
        QVERIFY(view.entries().isEmpty());
        view.context({}, false);
        QVERIFY(!view.allowed());
    }

    void serverOutageDoesNotMakeEveryCachedMachineOffline()
    {
        QTemporaryDir dir;
        QDateTime now = QDateTime::currentDateTimeUtc();
        core::testing::MemorySecrets secrets;
        ui::AppLock lock(secrets, fast, [] { return 1000; });
        unlock(lock);
        core::Incidents incidents(dir.filePath(u"history"_s), [&] { return now; });
        ui::AlertsView view(incidents, lock);
        view.context(u"server"_s, false);
        view.inventory({machine(u"a"_s, u"A"_s)});
        for (int i = 0; i < 2; ++i)
            view.observe({{u"a"_s, status(u"online"_s)}}, true);
        for (int i = 0; i < 2; ++i)
            view.observe({{u"a"_s, status(u"offline"_s)}}, false);
        QCOMPARE(view.entries().size(), 1);
        QCOMPARE(view.entries().front().toMap().value(u"name"_s).toString(), u"qKVM server"_s);
        view.observe({{u"a"_s, status(u"offline"_s)}}, true);
        QCOMPARE(view.entries().size(), 1);
        now = now.addSecs(121);
        for (int i = 0; i < 2; ++i)
            view.observe({{u"a"_s, status(u"online"_s)}}, true);
        QVERIFY(view.entries().isEmpty());
        view.setHistory(true);
        QCOMPARE(view.entries().size(), 1);
    }

    // (0.6.0) A KVM that is signed out and needs a two-factor code is told in the web's words for it, by the same
    // switches as a refused login, and is called "Needs a code" wherever its state is said: nothing was rejected.
    void aKvmThatNeedsATwoFactorCodeIsToldInTheWebsWords()
    {
        const QTemporaryDir dir;
        core::testing::MemorySecrets secrets;
        ui::AppLock lock(secrets, fast, [] { return 1000; });
        unlock(lock);
        QDateTime now = QDateTime::currentDateTimeUtc();
        core::Incidents incidents(dir.filePath(u"history"_s), [&now] { return now; });
        ui::AlertsView view(incidents, lock);
        core::Incidents::Telling how{.quiet = false, .remindAfter = 120};
        view.tellAs([&how] { return how; });
        const QSignalSpy told(&view, &ui::AlertsView::notification);
        view.watch(u"pc"_s, true, u"This PC"_s);
        view.choose(u"pc"_s);
        view.inventoryFor(u"pc"_s, {machine(u"a"_s, u"Rack KVM"_s), machine(u"b"_s, u"NAS"_s)});
        core::Status needing = status(u"auth"_s);
        needing.errorCode = u"code_needed"_s;
        core::Status rejected = status(u"auth"_s);
        rejected.errorCode = u"auth_failed"_s;
        const auto look = [&view](const core::Status& a, const core::Status& b) {
            for (int looks = 0; looks < 2; ++looks) {
                view.observeFor(u"pc"_s, {{u"a"_s, a}, {u"b"_s, b}}, true);
            }
        };
        const auto inTheTree = [&view](int row) {
            return view.treeSource(u"pc"_s).value(u"rows"_s).toList().value(row).toMap().value(u"status"_s).toString();
        };
        look(status(u"online"_s), status(u"online"_s));
        look(needing, status(u"online"_s));
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.at(0).at(0).toString(), u"Rack KVM needs a two-factor code"_s);
        QCOMPARE(told.at(0).at(1).toString(),
                 u"This PC - The KVM answers, and qKVM is not signed in to it any more. Type "
                 "the code from its authenticator app in qKVM."_s);
        QVERIFY(told.at(0).at(2).toBool());
        QCOMPARE(told.at(0).at(4).toString(), u"a"_s);
        QCOMPARE(view.entries().value(0).toMap().value(u"state"_s).toString(), u"Needs a code"_s);
        // (The rows by name: "Ungrouped", NAS, Rack KVM.)
        QCOMPARE(inTheTree(2), u"Needs a code"_s);
        // Still so, two hours on.
        now = now.addSecs(7800);
        look(needing, status(u"online"_s));
        QCOMPARE(told.size(), 2);
        QCOMPARE(told.at(1).at(0).toString(), u"Still: Rack KVM: Needs a code"_s);
        // Two at one look are one message, each called what it is.
        look(status(u"online"_s), status(u"online"_s));
        QCOMPARE(told.size(), 3);
        look(needing, rejected);
        QCOMPARE(told.size(), 4);
        const QString both = told.at(3).at(1).toString();
        QVERIFY2(both.contains(u"Rack KVM: Needs a code"_s) && both.contains(u"NAS: Login rejected"_s),
                 qPrintable(both));
        // The one that was refused needs a code now: seen in the tree at once, and told to nobody again.
        look(needing, needing);
        QCOMPARE(told.size(), 4);
        QCOMPARE(inTheTree(1), u"Needs a code"_s);
    }

    // Quiet hours and reminders as they are told: nothing within the hours, what is still wrong when they end, and
    // again after as long as was chosen, for how long it is so; none while the program is locked.
    void quietHoursAndRemindersAreToldInTheWebsWords()
    {
        QTemporaryDir dir;
        core::testing::MemorySecrets secrets;
        ui::AppLock lock(secrets, fast, [] { return 1000; });
        unlock(lock);
        QDateTime now = QDateTime::currentDateTimeUtc();
        core::Incidents incidents(dir.filePath(u"history"_s), [&now] { return now; });
        ui::AlertsView view(incidents, lock);
        core::Incidents::Telling how{.quiet = true, .remindAfter = 120};
        view.tellAs([&how] { return how; });
        const QSignalSpy told(&view, &ui::AlertsView::notification);
        view.watch(u"pc"_s, true, u"This PC"_s);
        view.inventoryFor(u"pc"_s, {machine(u"a"_s, u"NAS"_s), machine(u"b"_s, u"Rack"_s), machine(u"c"_s, u"Lab"_s),
                                    machine(u"d"_s, u"Desk"_s)});
        const auto look = [&view](const QString& a, const QString& others) {
            for (int looks = 0; looks < 2; ++looks) {
                view.observeFor(
                    u"pc"_s,
                    {{u"a"_s, status(a)}, {u"b"_s, status(others)}, {u"c"_s, status(others)}, {u"d"_s, status(others)}},
                    true);
            }
        };
        look(u"online"_s, u"online"_s);
        look(u"offline"_s, u"online"_s);
        QCOMPARE(told.size(), 0);
        how.quiet = false;
        look(u"offline"_s, u"online"_s);
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.at(0).at(0).toString(), u"NAS: Offline"_s);
        now = now.addSecs(7800);
        look(u"offline"_s, u"online"_s);
        QCOMPARE(told.size(), 2);
        QCOMPARE(told.at(1).at(0).toString(), u"Still: NAS: Offline"_s);
        QCOMPARE(told.at(1).at(1).toString(), u"This PC - For 2 h 10 min now. Click to open in qKVM."_s);
        QVERIFY(told.at(1).at(2).toBool());
        QCOMPARE(told.at(1).at(3).toString(), u"pc"_s);
        QCOMPARE(told.at(1).at(4).toString(), u"a"_s);
        // Several at one look are one message, which opens the list of incidents.
        look(u"offline"_s, u"error"_s);
        QCOMPARE(told.size(), 3);
        now = now.addSecs(7200);
        look(u"offline"_s, u"error"_s);
        QCOMPARE(told.size(), 4);
        QCOMPARE(told.at(3).at(0).toString(), u"Still: 4 machines need attention"_s);
        QCOMPARE(told.at(3).at(1).toString().count(u':'), 3);
        QCOMPARE(told.at(3).at(4).toString(), QString());
        // Locked: nothing of a machine is said; unlocked, it is.
        lock.lock();
        now = now.addSecs(7200);
        look(u"offline"_s, u"error"_s);
        QCOMPARE(told.size(), 4);
        lock.submit(u"example-password"_s, {}, {});
        QTRY_VERIFY(!lock.restricted());
        look(u"offline"_s, u"error"_s);
        QCOMPARE(told.size(), 5);
    }

    void howLongSomethingLastedIsSaidAsTheWebSaysIt_data()
    {
        QTest::addColumn<qint64>("seconds");
        QTest::addColumn<QString>("said");
        QTest::newRow("none") << qint64{0} << u"1 min"_s;
        QTest::newRow("minutes") << qint64{45} * 60 << u"45 min"_s;
        QTest::newRow("an hour") << qint64{3600} << u"1 h"_s;
        QTest::newRow("hours and minutes") << qint64{7800} << u"2 h 10 min"_s;
        QTest::newRow("a day") << qint64{86400} << u"1 d"_s;
        QTest::newRow("days and hours") << qint64{76} * 3600 << u"3 d 4 h"_s;
    }

    void howLongSomethingLastedIsSaidAsTheWebSaysIt()
    {
        QFETCH(qint64, seconds);
        QFETCH(QString, said);
        QCOMPARE(ui::AlertsView::lasted(seconds), said);
    }

    void acknowledgementMaintenanceAndServerHealthAreLocalChoices()
    {
        QTemporaryDir dir;
        core::testing::MemorySecrets secrets;
        ui::AppLock lock(secrets, fast, [] { return 1000; });
        unlock(lock);
        core::Incidents incidents(dir.filePath(u"history"_s));
        ui::AlertsView view(incidents, lock);
        view.context(u"pc"_s, true);
        view.inventory({machine(u"a"_s, u"A"_s)});
        core::Status health = status(u"online"_s);
        health.server = core::ServerReadings();
        health.server->health = u"Critical"_s;
        for (int i = 0; i < 2; ++i)
            view.observe({{u"a"_s, health}}, true);
        QCOMPARE(view.attention(), 1);
        const QString id = view.entries().front().toMap().value(u"id"_s).toString();
        view.pauseDevice(id, true);
        QCOMPARE(view.attention(), 0);
        view.pauseDevice(id, false);
        QCOMPARE(view.attention(), 1);
        view.acknowledge(id);
        QCOMPARE(view.attention(), 0);
        QVERIFY(view.entries().front().toMap().value(u"acknowledged"_s).toBool());
        lock.becameWallScreen();
        QVERIFY(view.entries().isEmpty());
    }
};
QTEST_GUILESS_MAIN(TestAlertsView)
#include "test_alerts_view.moc"
