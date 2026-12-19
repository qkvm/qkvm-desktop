#include <QElapsedTimer>
#include <QTest>

#include <qkvm/core/server_client.h>

#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::StandIn;

// "Start into BIOS setup" over a slow controller (the web's bios_setup): the server goes no further than the server's
// restart after two minutes, and finishes what is under way before it answers, so the page waits four minutes for it
// (SETUP_PATIENCE), where an action is waited for two and a half. This one waits out more than the action's time, and
// has a program of its own beside test_core_server_client.
class TestServerClientSetup : public QObject {
    Q_OBJECT

private slots:
    void theBiosSetupIsGivenFourMinutesToBeAnswered()
    {
        StandIn server([](const Asked& asked) {
            // (A qKVM 0.4.0: a start into setup goes to no server before it, the outside security review of 0.3.0,
            // 8-F2.)
            if (asked.path == "/healthz") {
                return Answered{200, core::testing::aQkvm040};
            }
            // (Its power, read right before the start: the seventh re-check of the outside review of 0.2.1, x3.5. Its
            // row names the machine at its tile.)
            if (asked.path == "/api/v1/status") {
                return Answered{200, R"({"rack": {"state": "online", "target": "0123456789abcdef0123456789abcdef", )"
                                     R"("atx": {"enabled": true, "power": true}}})"};
            }
            // A controller that is slow to come to its restart: nothing is said for longer than an action is given.
            Answered late{200, R"({"ok": true, "note": null})"};
            late.afterMs = 160'000;
            return late;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        core::Action setup = core::Action::plain(u"bios_setup"_s);
        setup.watching = true;
        setup.askedOn = true;
        setup.target = QString::fromLatin1(core::testing::aTarget);
        QList<base::Result<core::Done>> answers;
        QElapsedTimer took;
        took.start();
        client.act(u"rack"_s, setup, [&](const base::Result<core::Done>& done) { answers.append(done); });
        QVERIFY(QTest::qWaitFor([&] { return !answers.isEmpty(); }, 250'000));
        QVERIFY2(answers.constFirst().ok(),
                 answers.constFirst().ok() ? "" : answers.constFirst().error().message.c_str());
        QVERIFY2(took.elapsed() >= 159'000, qPrintable(QString::number(took.elapsed())));
        QCOMPARE(server.count("/api/v1/devices/rack/actions"), 1);
    }
};

QTEST_GUILESS_MAIN(TestServerClientSetup)
#include "test_server_client_setup.moc"
