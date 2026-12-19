#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <QByteArray>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QPointer>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QTimer>

#include <qkvm/base/result.h>
#include <qkvm/core/amt_answers.h>
#include <qkvm/core/amt_asker.h>
#include <qkvm/core/amt_device.h>
#include <qkvm/core/server_types.h>
#include <qkvm/core/sign_in_pacing.h>

#include "amt_by_hand.h"

// A PC's Intel AMT engine on this PC's own wall (AmtDevice): its power and how it is, which PC answers before every
// command, and its questions one at a time (docs/amt-design.md section 5, step 3), against the stand-in engine
// (amt_by_hand.h) with each fault the step names, on this PC's loopback address only. What a power command did is read
// from the stand-in's own record of them (powerChanges), never from what the driver says of it.
using namespace Qt::StringLiterals;
namespace base = qkvm::base;
namespace core = qkvm::core;
namespace amt = qkvm::core::amt;
using core::AmtDevice;
using namespace qkvm::core::testing;
using Request = std::pair<QByteArray, QByteArray>;

namespace {

// The waits of one test, as test_amt_asker's: short to answer, sign-ins counted on a clock of the test's own.
struct Run {
    Run()
    {
        pacing = std::make_shared<core::SignInPacing>(core::SignInPacing::mostKept, [this] { return clockMs; });
        signIns = std::make_shared<core::AmtSignIns>([this] { return clockMs; });
    }
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;
    Run(Run&&) = delete;
    Run& operator=(Run&&) = delete;
    ~Run() = default;

    core::AmtAsker::Pace pace() const
    {
        core::AmtAsker::Pace made;
        made.connectWithinMs = 2000;
        made.quietMs = 1500;
        made.signInQuietMs = 1500;
        made.transferMs = 2000;
        made.pacing = pacing;
        made.signIns = signIns;
        return made;
    }
    qint64 clockMs = 1'000'000;
    std::shared_ptr<core::SignInPacing> pacing;
    std::shared_ptr<core::AmtSignIns> signIns;
};

// The driver's steady clock (AmtDevice::Times::steadyMs): it runs as the real one does, and is moved on at once where a
// test has time pass (L5).
struct Clock {
    Clock() { real.start(); }
    qint64 now() const { return real.elapsed() + jumped; }
    AmtDevice::Times on(AmtDevice::Times times) const
    {
        times.steadyMs = [this] { return now(); };
        return times;
    }
    QElapsedTimer real;
    qint64 jumped = 0;
};

// The web's times, made short: a switch-on waited for 3 s, every 0.2 s.
AmtDevice::Times quick()
{
    AmtDevice::Times times;
    times.freshMs = 1000;
    times.retryLookMs = 400;
    times.hiccupMs = 4500;
    times.confirmWithinMs = 3000;
    times.confirmEveryMs = 200;
    times.followUpMs = {200, 400};
    return times;
}

QString numberOf(const QByteArray& guid)
{
    return amt::ownNumber(QString::fromLatin1(guid));
}

// The driver of the engine's card: held to the PC it was added for (the engine's number now, unless said).
std::unique_ptr<AmtDevice> driverOf(const AmtByHand& engine, const Run& run, const std::optional<QString>& machine = {},
                                    const AmtDevice::Times& times = quick())
{
    AmtDevice::Where where{
        QUrl(engine.address()), u"admin"_s, false, {}, machine.value_or(numberOf(engine.guid)), u"stills"_s};
    return std::make_unique<AmtDevice>(std::move(where), u"secret"_s, run.pace(), times);
}

// A look, and what the card says after it; where the look asked did not end within `withinMs`, a status of the test's
// own (errorCode "test_no_look"), never what the card said before it (T20). A look under way when it is asked for (a
// test's own, a command's follow-up) is waited out first: look() asks nothing while one is out, and that one's end
// is not this look's (R12).
core::Status lookedAt(AmtDevice& device, int withinMs = 15'000)
{
    core::Status none;
    none.errorCode = u"test_no_look"_s;
    const auto before = std::make_shared<std::optional<bool>>();
    device.afterLook(withinMs, [before](bool stillLooking) { *before = stillLooking; });
    if (!QTest::qWaitFor([&before] { return before->has_value(); }, withinMs + 5000) || before->value_or(true)) {
        return none;
    }
    const QSignalSpy looked(&device, &core::OwnDevice::looked);
    device.look();
    if (!QTest::qWaitFor([&looked] { return !looked.isEmpty(); }, withinMs)) {
        return none;
    }
    return device.status();
}

// A press, under way: what came of it, once it came (held by the press, not by the test's frame).
using Came = std::shared_ptr<std::optional<base::Result<core::Done>>>;
Came pressing(AmtDevice& device, const QString& kind)
{
    Came came = std::make_shared<std::optional<base::Result<core::Done>>>();
    device.act(core::Action::plain(kind), [came](base::Result<core::Done> said) { came->emplace(std::move(said)); });
    return came;
}
base::Result<core::Done> waitedFor(const Came& came, int withinMs = 20'000)
{
    if (!QTest::qWaitFor([&came] { return came->has_value(); }, withinMs)) {
        return base::Error{"test", "nothing came"};
    }
    return **came;
}
base::Result<core::Done> pressed(AmtDevice& device, const QString& kind, int withinMs = 20'000)
{
    return waitedFor(pressing(device, kind), withinMs);
}

std::string codeOf(const base::Result<core::Done>& came)
{
    return came ? std::string("done") : came.error().code;
}
QString wordsOf(const base::Result<core::Done>& came)
{
    return came ? came.value().note : QString::fromStdString(came.error().message);
}

QList<int> changesAsked(const AmtByHand& engine)
{
    QList<int> asked;
    for (const AmtByHand::PowerChange& one : engine.powerChanges) {
        asked.append(one.asked);
    }
    return asked;
}

// What it was asked, but its sign-ins.
QList<Request> asked(const AmtByHand& engine)
{
    QList<Request> found;
    for (const Request& one : engine.requests) {
        if (one.second != "AMT_GeneralSettings") {
            found.append(one);
        }
    }
    return found;
}

// Something on the way of an engine's plain port, as anything on a network between the two can be: a relay at this PC's
// loopback that passes every byte between the driver and the engine on as it comes, but for one question: the body of
// the first signed Enumerate it carries is replaced with `instead`, every header kept but its length (the second
// security review of 0.3.0, 3-C1). Each question is passed on once it is whole (its headers, and as many bytes as its
// Content-Length says).
class OnTheWay : public QObject {
public:
    OnTheWay(quint16 engine, QByteArray instead) : m_engine(engine), m_instead(std::move(instead))
    {
        connect(&m_server, &QTcpServer::pendingConnectionAvailable, this, [this] { take(); });
        m_server.listen(QHostAddress(QHostAddress::LocalHost), 0);
    }
    bool isListening() const { return m_server.isListening(); }
    QString address() const { return u"http://127.0.0.1:%1"_s.arg(m_server.serverPort()); }
    // How many questions it replaced (one at most), and how many it passed on as they came.
    int replaced = 0;
    int passed = 0;

private:
    void take()
    {
        while (QTcpSocket* const caller = m_server.nextPendingConnection()) {
            // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): owned by its caller's line, and goes with it
            auto* const onward = new QTcpSocket(caller);
            const auto waiting = std::make_shared<QByteArray>();
            connect(caller, &QTcpSocket::readyRead, this, [this, caller, onward, waiting] {
                waiting->append(caller->readAll());
                passOn(*waiting, *onward);
            });
            connect(onward, &QTcpSocket::connected, this, [this, onward, waiting] { passOn(*waiting, *onward); });
            connect(onward, &QTcpSocket::readyRead, caller, [caller, onward] { caller->write(onward->readAll()); });
            connect(onward, &QTcpSocket::disconnected, caller, [caller] { caller->disconnectFromHost(); });
            connect(caller, &QTcpSocket::disconnected, caller, [caller, onward] {
                onward->disconnectFromHost();
                caller->deleteLater();
            });
            onward->connectToHost(QHostAddress(QHostAddress::LocalHost), m_engine);
        }
    }
    void passOn(QByteArray& waiting, QTcpSocket& onward)
    {
        if (onward.state() != QAbstractSocket::ConnectedState) {
            return;
        }
        for (;;) {
            const qsizetype headEnds = waiting.indexOf("\r\n\r\n");
            if (headEnds < 0) {
                return;
            }
            QList<QByteArray> lines = waiting.left(headEnds).split('\n');
            qsizetype length = 0;
            qsizetype lengthAt = -1;
            bool signedOne = false;
            for (qsizetype at = 0; at < lines.size(); ++at) {
                const QByteArray line = lines.at(at).trimmed().toLower();
                if (line.startsWith("content-length:")) {
                    length = line.mid(15).trimmed().toLongLong();
                    lengthAt = at;
                }
                signedOne = signedOne || line.startsWith("authorization: digest ");
            }
            if (waiting.size() < headEnds + 4 + length) {
                return;
            }
            QByteArray body = waiting.mid(headEnds + 4, length);
            waiting.remove(0, headEnds + 4 + length);
            if (replaced == 0 && signedOne && lengthAt >= 0 &&
                body.contains(QByteArray(amt::enumeration) + "/Enumerate<")) {
                ++replaced;
                body = m_instead;
                // (Its line's end as it came: the last line of the head has its CR in the blank line after it.)
                const bool withCr = lines.at(lengthAt).endsWith('\r');
                lines[lengthAt] = "Content-Length: " + QByteArray::number(body.size()) + (withCr ? "\r" : "");
            } else {
                ++passed;
            }
            onward.write(lines.join('\n') + "\r\n\r\n" + body);
        }
    }

    QTcpServer m_server;
    quint16 m_engine = 0;
    QByteArray m_instead;
};

const QList<Request> whichPcAndItsPower{{"Enumerate", "CIM_ComputerSystemPackage"},
                                        {"Pull", "CIM_ComputerSystemPackage"},
                                        {"Enumerate", "CIM_AssociatedPowerManagementService"},
                                        {"Pull", "CIM_AssociatedPowerManagementService"},
                                        {"RequestPowerStateChange", "CIM_PowerManagementService"}};

} // namespace

class TestAmtDevice : public QObject {
    Q_OBJECT

private slots:
    // --- How it is ----------------------------------------------------------------------------------------------

    // Its power and what it is, as the web's card says them, however many pulls its lists come in; and a look sends
    // nothing that changes anything.
    void aLookSaysItsPowerAndWhatItIs_data()
    {
        QTest::addColumn<int>("pulls");
        QTest::newRow("one pull a list") << 1;
        QTest::newRow("three pulls a list") << 3;
    }
    void aLookSaysItsPowerAndWhatItIs()
    {
        QFETCH(int, pulls);
        AmtByHand engine;
        QVERIFY(engine.isListening());
        engine.pullsPerList = pulls;
        Run run;
        const auto device = driverOf(engine, run);
        core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"online"_s);
        QVERIFY(said.errorCode.isEmpty());
        QVERIFY(!said.hasPicture);
        // (Its screen is test_amt_screen's: here its redirection port is beside none of the engine's own, and the card
        // says so.)
        QVERIFY(!said.hasScreen);
        QVERIFY(said.server.value_or(core::ServerReadings{}).noScreen.contains(u"redirection port"_s));
        QVERIFY(said.powerIsKnown);
        QCOMPARE(said.power, std::optional<bool>(true));
        QCOMPARE(said.model, u"Example Computers Example Desk"_s);
        QCOMPARE(said.version, u"99.2.10"_s);
        QCOMPARE(said.capabilities,
                 std::optional<QStringList>({u"power"_s, u"reset"_s, u"power_state"_s, u"bios_setup"_s, u"kvm_off"_s}));
        QVERIFY(said.server.has_value());
        const core::ServerReadings readings = said.server.value_or(core::ServerReadings{});
        QCOMPARE(readings.processor, u"Example processor, 3.0 GHz"_s);
        QCOMPARE(readings.processors, 1);
        QCOMPARE(readings.memoryGib, std::optional<double>(16.0));
        QVERIFY(readings.powerWord.isEmpty());
        QVERIFY(readings.powerLate.isEmpty());
        QCOMPARE(readings.amtView, u"stills"_s);
        QVERIFY(said.lastSeenSecondsAgo.has_value());
        QVERIFY(!device->isStale());
        // Off: "no signal", as a server's.
        engine.power = 8;
        said = lookedAt(*device);
        QCOMPARE(said.state, u"no_signal"_s);
        QCOMPARE(said.power, std::optional<bool>(false));
        // In a state of its own: said in its word.
        engine.power = 4;
        said = lookedAt(*device);
        QCOMPARE(said.power, std::optional<bool>(true));
        QCOMPARE(said.server.value_or(core::ServerReadings{}).powerWord, u"Sleeping"_s);
        QVERIFY(engine.powerChanges.isEmpty());
        for (const Request& one : engine.requests) {
            QVERIFY2(one.first == "Get" || one.first == "Enumerate" || one.first == "Pull", one.first.constData());
        }
    }

    // A limit, stated and pinned (the second security review of 0.3.0, 3-C1): over plain HTTP an engine's Digest
    // sign-in covers the method and "/wsman" alone (qop "auth"), never a question's body, so whatever is on the way can
    // hold back a signed question of the driver's own looks and send any other under its nonce and count, as this
    // card's account. Here a relay on the way puts a switch-off in the place of a look's first signed Enumerate, every
    // header kept: the engine takes it, and switches the PC off with nothing pressed. This passes today, and is meant
    // to: it pins what the words of a card, an Add and a find over plain HTTP say of it; the TLS port is the way that
    // holds a question to what was signed.
    void overPlainHttpAnythingOnTheWayCanAskItsOwnUnderALooksSignIn()
    {
        AmtByHand engine;
        QVERIFY(engine.isListening());
        OnTheWay relay(engine.port(), amt::powerChangeOf(8));
        QVERIFY(relay.isListening());
        Run run;
        AmtDevice::Where where{QUrl(relay.address()), u"admin"_s, false, {}, numberOf(engine.guid), u"stills"_s};
        AmtDevice device(std::move(where), u"secret"_s, run.pace(), quick());
        // (Whatever the card says after it: the look was not answered what it asked.)
        lookedAt(device);
        QTRY_COMPARE(relay.replaced, 1);
        QVERIFY(relay.passed >= 1); // (its sign-in, and the question before it, went as they came)
        QTRY_COMPARE(changesAsked(engine), QList<int>{8});
        QCOMPARE(engine.powerChanges.constFirst().returned, 0);
        QCOMPARE(engine.powerChanges.constFirst().managed, QByteArray("ManagedSystem"));
        QCOMPARE(engine.power, 8);
        // Signed by the driver's own sign-in, with nothing pressed and no command of the driver's: what the engine was
        // asked is a look's (Get, Enumerate, Pull), and the one switch-off the relay put there.
        for (const Request& one : engine.requests) {
            QVERIFY2(one.first == "Get" || one.first == "Enumerate" || one.first == "Pull" ||
                         one.first == "RequestPowerStateChange",
                     one.first.constData());
        }
        const qsizetype switchedOff =
            std::ranges::count(engine.requests, Request{"RequestPowerStateChange", "CIM_PowerManagementService"});
        QCOMPARE(switchedOff, qsizetype(1));
    }

    // 1-F13: a bank that says no Capacity (an empty slot) counts nothing, as the web's; one that says it in a way that
    // cannot be read leaves no total said, where the sum of the others would have been said as the PC's memory.
    void itsMemoryIsSaidOnlyWhereEveryBankCanBeRead_data()
    {
        QTest::addColumn<QByteArrayList>("banks");
        QTest::addColumn<double>("total"); // (none said: below 0)
        QTest::addColumn<int>("how");      // 1: its Capacity in a text not as written; 2: said again past what is read
        const QByteArrayList both{"8589934592", "8589934592"};
        QTest::newRow("every bank read") << both << 16.0 << 0;
        QTest::newRow("an empty slot") << QByteArrayList{"8589934592", ""} << 8.0 << 0;
        QTest::newRow("a bank that cannot be read") << QByteArrayList{"8589934592", "much"} << -1.0 << 0;
        // 3-F6, and 1-F13's instance not read whole (its Capacity may lie past what was read).
        QTest::newRow("a bank's Capacity in a text not as written") << both << -1.0 << 1;
        QTest::newRow("a bank not read whole") << both << -1.0 << 2;
        QTest::newRow("a bank whose Capacity lies past what is read")
            << QByteArrayList{"8589934592", "late 8589934592"} << -1.0 << 0;
    }
    void itsMemoryIsSaidOnlyWhereEveryBankCanBeRead()
    {
        QFETCH(QByteArrayList, banks);
        QFETCH(double, total);
        QFETCH(int, how);
        AmtByHand engine;
        engine.memory = banks;
        if (how == 1) {
            engine.notAsWritten.insert("CIM_PhysicalMemory.Capacity");
        } else if (how == 2) {
            engine.reshaped.insert("CIM_PhysicalMemory.Capacity", AmtByHand::Shape::AgainLate);
        }
        Run run;
        const auto device = driverOf(engine, run);
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"online"_s);
        QCOMPARE(said.server.value_or(core::ServerReadings{}).memoryGib,
                 total < 0 ? std::optional<double>() : std::optional<double>(total));
    }

    // 1-N2: what it is, cut short at 60 signs, is cut at a whole one: a sign past the first 65,536 (two halves in a
    // QString) that the cut would split is left out whole, never half of it kept.
    void whatItIsIsCutAtAWholeSign()
    {
        AmtByHand engine;
        const char32_t wide = 0x1F600;
        const QString make = QString(59, u'A') + QString::fromUcs4(&wide, 1) + u"B"_s;
        engine.make = make.toUtf8();
        Run run;
        const auto device = driverOf(engine, run);
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"online"_s);
        QCOMPARE(said.model, QString(59, u'A') + u" Example Desk"_s);
    }

    // A power it says in a way that is no number is no power: the look says so, and a press sends nothing. So too a
    // number in a text not as written, or one said again past what is read (3-F6).
    void aPowerThatCannotBeReadIsNoPower_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("a word") << 0;
        QTest::newRow("in a text not as written") << 1;
        QTest::newRow("said again past what is read") << 2;
    }
    void aPowerThatCannotBeReadIsNoPower()
    {
        QFETCH(int, how);
        AmtByHand engine;
        if (how == 0) {
            engine.sayInstead.insert("PowerState", "on");
        } else if (how == 1) {
            engine.notAsWritten.insert("PowerState");
        } else {
            engine.reshaped.insert("PowerState", AmtByHand::Shape::AgainLate);
        }
        Run run;
        const auto device = driverOf(engine, run);
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"error"_s);
        QCOMPARE(said.errorCode, u"bad_response"_s);
        const base::Result<core::Done> came = pressed(*device, u"atx_reset"_s);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QCOMPARE(wordsOf(came), u"Nothing was sent: the machine does not say how its power is"_s);
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // M3: what it offers said, and in a way that cannot be read, is no "anything": nothing is sent. Nor where it is
    // said as a record of its own, or perhaps after more properties than are read (L10), or where it offers more than
    // the 64 that are read, the one asked for past them (T7).
    void anOfferThatCannotBeReadSendsNothing_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("not a number") << 0;
        QTest::newRow("as a record") << 1;
        QTest::newRow("after hundreds of others") << 2;
        QTest::newRow("a 65th offer") << 3;
        QTest::newRow("in a text not as written") << 4; // (3-F6)
    }
    void anOfferThatCannotBeReadSendsNothing()
    {
        QFETCH(int, how);
        AmtByHand engine;
        if (how == 0) {
            engine.sayInstead.insert("AvailableRequestedPowerStates", "eight");
        } else if (how == 1) {
            engine.reshaped.insert("AvailableRequestedPowerStates", AmtByHand::Shape::AsARecord);
        } else if (how == 2) {
            engine.saidLast.insert("AvailableRequestedPowerStates", 300);
        } else if (how == 4) {
            engine.notAsWritten.insert("AvailableRequestedPowerStates");
        } else {
            // (2, 8 and 12 among the first 64, then 61 others no engine offers, and a reset, 10, the 65th.)
            engine.offered = {2, 8, 12};
            for (int other = 100; engine.offered.size() < 64; ++other) {
                engine.offered.append(other);
            }
            engine.offered.append(10);
        }
        Run run;
        const auto device = driverOf(engine, run);
        for (const QString& kind : {u"atx_power_long"_s, u"atx_reset"_s, u"power_off"_s}) {
            const base::Result<core::Done> came = pressed(*device, kind);
            QCOMPARE(codeOf(came), std::string("action_failed"));
            // (Of an instance not read whole, its power state cannot be read either: it may be said again past what
            // was read, 3-F6.)
            const QString said = how == 2 ? u"Nothing was sent: the machine does not say how its power is"_s
                                          : u"Nothing was sent: the machine's list of the power changes it offers "
                                            u"could not be read"_s;
            QCOMPARE(wordsOf(came), said);
        }
        QVERIFY(engine.powerChanges.isEmpty());
        // Said as nothing at all, it is anything (an engine that lists none), as the web's.
        engine.sayInstead.clear();
        engine.reshaped.clear();
        engine.saidLast.clear();
        engine.notAsWritten.clear();
        engine.offered.clear();
        QCOMPARE(codeOf(pressed(*device, u"atx_reset"_s)), std::string("done"));
        QCOMPARE(changesAsked(engine), QList<int>{10});
    }

    // --- Switching on and off: waited for until seen ------------------------------------------------------------

    // Switching on goes once, and is said done when the PC is seen on; one seen too late was not carried out, and is
    // not sent again for that.
    void switchingOnIsSeenBeforeItIsDone_data()
    {
        QTest::addColumn<qint64>("takesMs");
        QTest::addColumn<bool>("inTime");
        QTest::newRow("at once") << qint64{0} << true;
        QTest::newRow("a second later") << qint64{1000} << true;
        QTest::newRow("later than it is waited for") << qint64{6000} << false;
    }
    void switchingOnIsSeenBeforeItIsDone()
    {
        QFETCH(qint64, takesMs);
        QFETCH(bool, inTime);
        AmtByHand engine;
        engine.power = 8;
        engine.powerTakesMs = takesMs;
        Run run;
        const auto device = driverOf(engine, run);
        QElapsedTimer took;
        took.start();
        const base::Result<core::Done> came = pressed(*device, u"power_on"_s);
        if (inTime) {
            QCOMPARE(codeOf(came), std::string("done"));
            QVERIFY(came.value().note.isEmpty());
            QVERIFY(took.elapsed() >= takesMs);
        } else {
            QCOMPARE(codeOf(came), std::string("action_failed"));
            QCOMPARE(wordsOf(came),
                     u"The machine took the command, but the PC is still off. It was not carried out."_s);
            QVERIFY(took.elapsed() >= 3000);
        }
        QCOMPARE(changesAsked(engine), QList<int>{2});
        // Its card is looked at again after it...
        QVERIFY(device->isStale());
        // ...and that look, which reads its power, is all that is asked after it: the command is not sent again.
        lookedAt(*device);
        QVERIFY(engine.powerReads > 0);
        QCOMPARE(changesAsked(engine), QList<int>{2});
    }

    // A command the engine takes and does not carry out (drops): a switch-on or a power cut is said not carried out.
    void aCommandTakenAndNotDoneIsSaidSo_data()
    {
        QTest::addColumn<int>("power");
        QTest::addColumn<QString>("kind");
        QTest::addColumn<int>("state");
        QTest::addColumn<QString>("still");
        QTest::newRow("power on") << 8 << u"power_on"_s << 2 << u"off"_s;
        QTest::newRow("power button on an off PC") << 8 << u"atx_power"_s << 2 << u"off"_s;
        QTest::newRow("hold power button") << 2 << u"atx_power_long"_s << 8 << u"on"_s;
    }
    void aCommandTakenAndNotDoneIsSaidSo()
    {
        QFETCH(int, power);
        QFETCH(QString, kind);
        QFETCH(int, state);
        QFETCH(QString, still);
        AmtByHand engine;
        engine.power = power;
        engine.drops = {state};
        Run run;
        const auto device = driverOf(engine, run);
        const base::Result<core::Done> came = pressed(*device, kind);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QCOMPARE(wordsOf(came),
                 u"The machine took the command, but the PC is still %1. It was not carried out."_s.arg(still));
        QCOMPARE(changesAsked(engine), QList<int>{state});
        QVERIFY(!AmtDevice::mayHaveBeenDone(came.error()));
    }

    // L1: a switch-on or a power cut taken, whose outcome no read since could see (each read of its power fails), may
    // have been done: said so, never "it was not carried out".
    void aCommandNotSeenEitherWayMayHaveBeenDone_data()
    {
        QTest::addColumn<int>("power");
        QTest::addColumn<QString>("kind");
        QTest::addColumn<int>("state");
        QTest::newRow("power on") << 8 << u"power_on"_s << 2;
        QTest::newRow("hold power button") << 2 << u"atx_power_long"_s << 8;
    }
    void aCommandNotSeenEitherWayMayHaveBeenDone()
    {
        QFETCH(int, power);
        QFETCH(QString, kind);
        QFETCH(int, state);
        AmtByHand engine;
        engine.power = power;
        engine.drops = {state}; // (seen, it would be seen as it was)
        Run run;
        const auto device = driverOf(engine, run);
        engine.stand->beforeAnswer = [&engine] {
            if (!engine.powerChanges.isEmpty()) {
                engine.troubles.insert("CIM_AssociatedPowerManagementService",
                                       AmtByHand::Trouble{AmtByHand::Odd::Nonsense, false, false, 0});
            }
        };
        const base::Result<core::Done> came = pressed(*device, kind);
        engine.stand->beforeAnswer = nullptr;
        QCOMPARE(codeOf(came), std::string("timeout"));
        QVERIFY(AmtDevice::mayHaveBeenDone(came.error()));
        QVERIFY2(wordsOf(came).contains(u"it may have been done"_s), qPrintable(wordsOf(came)));
        QCOMPARE(changesAsked(engine), QList<int>{state});
    }

    // T10: ...and where the first read after it saw the PC as it was, and every read after that failed: it goes by the
    // last read's word, not by any read's, so it may have been done (a PC that started late), never "it was not carried
    // out", which a run's "Retry failed" would press again on a PC that is on by then.
    void anEarlyStillThenSilenceMayHaveBeenDone_data()
    {
        QTest::addColumn<int>("power");
        QTest::addColumn<QString>("kind");
        QTest::addColumn<int>("state");
        QTest::newRow("power on") << 8 << u"power_on"_s << 2;
        QTest::newRow("hold power button") << 2 << u"atx_power_long"_s << 8;
    }
    void anEarlyStillThenSilenceMayHaveBeenDone()
    {
        QFETCH(int, power);
        QFETCH(QString, kind);
        QFETCH(int, state);
        AmtByHand engine;
        engine.power = power;
        engine.drops = {state}; // (read, it is read as it was)
        Run run;
        const auto device = driverOf(engine, run);
        int seenAsItWas = 0;
        engine.afterEach = [&engine, &seenAsItWas](const QByteArray& answered) {
            if (!engine.powerChanges.isEmpty() && answered == "Pull CIM_AssociatedPowerManagementService") {
                ++seenAsItWas; // (the first read after the command, answered: every one after it fails)
                engine.troubles.insert("CIM_AssociatedPowerManagementService",
                                       AmtByHand::Trouble{AmtByHand::Odd::Nonsense, false, false, 0});
            }
        };
        const base::Result<core::Done> came = pressed(*device, kind);
        engine.afterEach = nullptr;
        QCOMPARE(seenAsItWas, 1);
        QCOMPARE(codeOf(came), std::string("timeout"));
        QVERIFY(AmtDevice::mayHaveBeenDone(came.error()));
        QVERIFY2(wordsOf(came).contains(u"it may have been done"_s), qPrintable(wordsOf(came)));
        QCOMPARE(changesAsked(engine), QList<int>{state});
    }

    // T20: what a test reads of a look is that look's: one that does not end is said as none, and what the card said
    // before it is not passed off as its.
    void aLookThatDoesNotEndIsNoLook()
    {
        AmtByHand engine;
        Run run;
        const auto device = driverOf(engine, run);
        QCOMPARE(lookedAt(*device).state, u"online"_s);
        engine.troubles.insert("*", AmtByHand::Trouble{std::nullopt, true, false, 0});
        // (Within the asker's 1.5 s of quiet, after which a stalled read fails and the look ends.)
        QCOMPARE(lookedAt(*device, 500).errorCode, u"test_no_look"_s);
        engine.letGo();
    }

    // R12: a look a test asks for while another is out is its own: that one is waited out first, and what the card says
    // after it is what its engine says now, not what the look that was out read before.
    void aLookAskedWhileOneIsOutIsItsOwn()
    {
        AmtByHand engine;
        engine.troubles.insert("CIM_AssociatedPowerManagementService",
                               AmtByHand::Trouble{std::nullopt, false, false, 600});
        Run run;
        const auto device = driverOf(engine, run);
        device->look();
        QVERIFY(QTest::qWaitFor([&engine] { return engine.powerReads > 0; }, 10'000));
        engine.power = 8; // (off from here: the look that is out read it on)
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"no_signal"_s);
        QCOMPARE(said.power, std::optional<bool>(false));
    }

    // --- H2: a reset, a cycle and a shutdown are done when taken ------------------------------------------------

    // A reset during which the engine says "on" (as a real one did all through one), or one it took and did not
    // carry out, is said done when taken: never "not carried out", and never waited out.
    void aResetIsDoneWhenTaken_data()
    {
        QTest::addColumn<qint64>("takesMs");
        QTest::addColumn<bool>("dropped");
        QTest::addColumn<QList<int>>("offered");
        QTest::addColumn<int>("state");
        QTest::newRow("at once") << qint64{0} << false << QList<int>{2, 5, 8, 10, 12} << 10;
        QTest::newRow("reading on through it") << qint64{8000} << false << QList<int>{2, 5, 8, 10, 12} << 10;
        QTest::newRow("taken and not done") << qint64{0} << true << QList<int>{2, 5, 8, 10, 12} << 10;
        QTest::newRow("a power cycle where no reset is offered")
            << qint64{8000} << false << QList<int>{2, 5, 8, 12} << 5;
    }
    void aResetIsDoneWhenTaken()
    {
        QFETCH(qint64, takesMs);
        QFETCH(bool, dropped);
        QFETCH(QList<int>, offered);
        QFETCH(int, state);
        AmtByHand engine;
        engine.resetTakesMs = takesMs;
        engine.offered = offered;
        if (dropped) {
            engine.drops = {state};
        }
        Run run;
        const auto device = driverOf(engine, run);
        const base::Result<core::Done> came = pressed(*device, u"atx_reset"_s);
        QCOMPARE(codeOf(came), std::string("done"));
        // (Said done as it was taken: nothing was read after the command to wait for it.)
        QCOMPARE(asked(engine).constLast(), whichPcAndItsPower.constLast());
        QCOMPARE(changesAsked(engine), QList<int>{state});
        // The card says it on: the engine does.
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.power, std::optional<bool>(true));
        QVERIFY(said.server.value_or(core::ServerReadings{}).powerWord.isEmpty());
    }

    // A reset said as a state of its own while it lasts: the card says it, and a button that goes by the PC's power
    // sends nothing until it is over.
    void aResetSaidAsItsOwnStateIsBetweenTwo()
    {
        AmtByHand engine;
        engine.resetTakesMs = 60'000;
        engine.resetSays = 10;
        Run run;
        const auto device = driverOf(engine, run);
        QCOMPARE(codeOf(pressed(*device, u"atx_reset"_s)), std::string("done"));
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"online"_s);
        QCOMPARE(said.power, std::optional<bool>());
        QCOMPARE(said.server.value_or(core::ServerReadings{}).powerWord, u"Resetting"_s);
        for (const QString& kind : {u"power_on"_s, u"power_off"_s, u"atx_power"_s}) {
            const base::Result<core::Done> came = pressed(*device, kind);
            QCOMPARE(codeOf(came), std::string("action_failed"));
            QCOMPARE(wordsOf(came),
                     u"Nothing was done: the PC is changing its state just now (Resetting). Try again in a moment."_s);
        }
        // A state it does not name: said as its number.
        engine.resetSays = 99;
        engine.power = 99;
        const base::Result<core::Done> came = pressed(*device, u"power_on"_s);
        QCOMPARE(wordsOf(came),
                 u"Nothing was done: the PC is in a power state qKVM does not know (99). Try again in a moment."_s);
        QCOMPARE(changesAsked(engine), QList<int>{10});
    }

    // A shutdown is done when the engine takes it, and said on the card until the PC is seen off; meanwhile another
    // is not sent, and a power cut the engine does not offer then is said as that.
    void aShutdownIsSaidUntilThePcIsSeenOff()
    {
        AmtByHand engine;
        engine.gracefulTakesMs = 8000; // (long enough for every press below on a slow machine)
        Run run;
        const auto device = driverOf(engine, run);
        QCOMPARE(codeOf(pressed(*device, u"power_off"_s)), std::string("done"));
        QCOMPARE(asked(engine).constLast(), whichPcAndItsPower.constLast()); // (nothing read after it to wait for it)
        core::Status said = lookedAt(*device);
        QCOMPARE(said.power, std::optional<bool>(true));
        QCOMPARE(said.server.value_or(core::ServerReadings{}).powerWord, u"Shutting down"_s);
        QVERIFY(said.server.value_or(core::ServerReadings{}).powerLate.isEmpty());
        for (const QString& kind : {u"power_off"_s, u"atx_power"_s}) {
            const base::Result<core::Done> came = pressed(*device, kind);
            QCOMPARE(codeOf(came), std::string("done"));
            QCOMPARE(came.value().note, u"already shutting down"_s);
        }
        const base::Result<core::Done> cut = pressed(*device, u"atx_power_long"_s);
        QCOMPARE(codeOf(cut), std::string("action_failed"));
        QVERIFY2(wordsOf(cut).startsWith(u"Nothing was sent: a shutdown is under way, and the engine offers no power "
                                         u"cut until it is done"_s),
                 qPrintable(wordsOf(cut)));
        QCOMPARE(changesAsked(engine), QList<int>{12});
        // Seen off: said no more.
        QTRY_COMPARE_WITH_TIMEOUT(lookedAt(*device).state, u"no_signal"_s, 20'000);
        said = device->status();
        QVERIFY(said.server.value_or(core::ServerReadings{}).powerWord.isEmpty());
        QCOMPARE(codeOf(pressed(*device, u"power_on"_s)), std::string("done"));
        QCOMPARE(changesAsked(engine), (QList<int>{12, 2}));
    }

    // A shutdown not seen done in time is said late, with what to make of it, and asked for again when pressed.
    void aLateShutdownIsSaidAndMayBeAskedAgain()
    {
        AmtByHand engine;
        engine.gracefulTakesMs = 60'000;
        Run run;
        Clock clock;
        AmtDevice::Times times = quick();
        times.shutdownLateMs = 600;
        times.shutdownSaidMs = 60'000;
        const auto device = driverOf(engine, run, {}, clock.on(times));
        QCOMPARE(codeOf(pressed(*device, u"power_off"_s)), std::string("done"));
        clock.jumped += 800; // (its 0.6 s gone by)
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.server.value_or(core::ServerReadings{}).powerWord, u"Shutting down"_s);
        QVERIFY2(said.server.value_or(core::ServerReadings{})
                     .powerLate.startsWith(u"It was asked to shut down more than "
                                           u"1 minutes ago and is still on"_s),
                 qPrintable(said.server.value_or(core::ServerReadings{}).powerLate));
        // Late, and the engine still offers no power cut (the operating system still at it), with nothing of this
        // program's open to let go of: refused in the shutdown's words, and nothing sent (030c-1-F2).
        const base::Result<core::Done> cut = pressed(*device, u"atx_power_long"_s);
        QCOMPARE(codeOf(cut), std::string("action_failed"));
        QVERIFY2(wordsOf(cut).startsWith(u"Nothing was sent: a shutdown is under way"_s), qPrintable(wordsOf(cut)));
        QCOMPARE(changesAsked(engine), QList<int>{12});
        QCOMPARE(codeOf(pressed(*device, u"power_off"_s)), std::string("done"));
        QCOMPARE(changesAsked(engine), (QList<int>{12, 12}));
    }

    // What the engine answers a power command with: taken, or a no in its words.
    void whatTheEngineAnswersACommandIsSaid_data()
    {
        QTest::addColumn<int>("returned");
        QTest::addColumn<QString>("said");
        QTest::newRow("0") << 0 << QString();
        QTest::newRow("4096") << 4096 << QString();
        QTest::newRow("1") << 1 << u"The machine refused the power command: not supported"_s;
        QTest::newRow("2") << 2 << u"The machine refused the power command: unknown error"_s;
        QTest::newRow("4099") << 4099 << u"The machine refused the power command: busy"_s;
        QTest::newRow("77") << 77 << u"The machine refused the power command: it answered 77"_s;
    }
    void whatTheEngineAnswersACommandIsSaid()
    {
        QFETCH(int, returned);
        QFETCH(QString, said);
        AmtByHand engine;
        engine.returns = returned;
        Run run;
        const auto device = driverOf(engine, run);
        const base::Result<core::Done> came = pressed(*device, u"atx_reset"_s);
        QCOMPARE(codeOf(came), said.isEmpty() ? std::string("done") : std::string("action_failed"));
        QCOMPARE(wordsOf(came), said);
        QCOMPARE(changesAsked(engine), QList<int>{10});
    }

    // --- A lost answer ------------------------------------------------------------------------------------------

    // A command that went and whose answer did not come back, or came and cannot be read: it may have been done, and
    // it is not sent again, by a retry or a connection made anew.
    void aLostAnswerMayHaveBeenDone_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("the line cut") << 0;
        QTest::newRow("later than it is waited for") << 1;
        QTest::newRow("an answer that is no SOAP") << 2;
        QTest::newRow("broken off") << 3;
    }
    void aLostAnswerMayHaveBeenDone()
    {
        QFETCH(int, how);
        AmtByHand::Trouble trouble;
        trouble.hangsUp = how == 0;
        trouble.slowMs = how == 1 ? 4000 : 0;
        if (how == 2) {
            trouble.odd = AmtByHand::Odd::Nonsense;
        } else if (how == 3) {
            trouble.odd = AmtByHand::Odd::Dropped;
        }
        AmtByHand engine;
        engine.troubles.insert("RequestPowerStateChange", trouble);
        Run run;
        const auto device = driverOf(engine, run);
        const qsizetype before = engine.requests.size();
        const base::Result<core::Done> came = pressed(*device, u"atx_reset"_s);
        QCOMPARE(codeOf(came), std::string("timeout"));
        QVERIFY(AmtDevice::mayHaveBeenDone(came.error()));
        QVERIFY2(wordsOf(came).contains(u"it may have been done"_s), qPrintable(wordsOf(came)));
        // And the card goes on: a look reads it; and the command was not sent again before it.
        engine.troubles.clear();
        QCOMPARE(lookedAt(*device).state, u"online"_s);
        const qsizetype commands = std::ranges::count_if(
            engine.requests.mid(before), [](const Request& one) { return one.first == "RequestPowerStateChange"; });
        QCOMPARE(commands, qsizetype{1});
    }

    // --- What a session bars ------------------------------------------------------------------------------------

    // A power cut or a power cycle a KVM session bars is said as that, and turned into no other command.
    void anOfferBarredByASessionIsSaidAsThat_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QList<int>>("offered");
        QTest::addColumn<QString>("what");
        QTest::newRow("hold power button") << u"atx_power_long"_s << QList<int>{2, 5, 8, 10, 12} << u"off (8)"_s;
        QTest::newRow("reset where it offers a power cycle alone")
            << u"atx_reset"_s << QList<int>{2, 5, 8, 12} << u"resetting (10)"_s;
    }
    void anOfferBarredByASessionIsSaidAsThat()
    {
        QFETCH(QString, kind);
        QFETCH(QList<int>, offered);
        QFETCH(QString, what);
        AmtByHand engine;
        engine.offered = offered;
        engine.kvmOpen = 1; // (somebody else's session, with Intel's own tools)
        Run run;
        const auto device = driverOf(engine, run);
        const base::Result<core::Done> came = pressed(*device, kind);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QCOMPARE(wordsOf(came),
                 u"This machine does not offer %1 just now. Intel AMT offers neither a power cut nor a "
                 u"power cycle while somebody has its KVM or its serial console open (Intel's own tools, "
                 u"say)."_s.arg(what));
        QVERIFY(engine.powerChanges.isEmpty());
        // "Shut down nicely" not on offer is not made a power cut.
        engine.kvmOpen = 0;
        engine.offered = {2, 8, 10};
        const base::Result<core::Done> graceful = pressed(*device, u"power_off"_s);
        QCOMPARE(wordsOf(graceful), u"This machine does not offer shutting down (12) from the state it is in"_s);
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // --- Decided by its power read right before -----------------------------------------------------------------

    // Somebody else changed its power since the card last looked: the press goes by what the engine says right
    // before it, and sends nothing where nothing is to be done.
    void somebodyElseChangedItsPowerMeanwhile_data()
    {
        QTest::addColumn<int>("power");
        QTest::addColumn<int>("becomes");
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QString>("said");
        QTest::newRow("switched on at the PC") << 8 << 2 << u"power_on"_s << u"already on"_s;
        QTest::newRow("switched off at the PC") << 2 << 8 << u"power_off"_s << u"already off"_s;
        QTest::newRow("nothing to reset") << 2 << 8 << u"atx_reset"_s << u"The PC is off: there is nothing to reset"_s;
    }
    void somebodyElseChangedItsPowerMeanwhile()
    {
        QFETCH(int, power);
        QFETCH(int, becomes);
        QFETCH(QString, kind);
        QFETCH(QString, said);
        AmtByHand engine;
        engine.power = power;
        engine.someoneElse = AmtByHand::SomeoneElse{1, becomes};
        Run run;
        const auto device = driverOf(engine, run);
        QCOMPARE(lookedAt(*device).power, std::optional<bool>(power == 2));
        QCOMPARE(engine.changedBySomeoneElse, 1);
        QCOMPARE(wordsOf(pressed(*device, kind)), said);
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // --- Which PC answers ---------------------------------------------------------------------------------------

    // Another PC took the address (a new lease) before the press, or between the question which PC answers and the
    // power read the command goes by: nothing is sent, and its card says so until this PC answers again.
    void anotherPcAtTheAddressIsSentNothing_data()
    {
        QTest::addColumn<int>("afterReads");
        QTest::addColumn<bool>("lookFirst");
        QTest::addColumn<bool>("sameRealm");
        QTest::newRow("before the press") << 1 << true << false;
        QTest::newRow("between which PC and its power") << 1 << false << false;
        // (L6: one realm across a fleet. Nothing but the nonce tells the other engine: it takes none the first handed
        // out, and the read the command would go by comes under another than the one that said which PC answers.)
        QTest::newRow("before the press, the same realm") << 1 << true << true;
        QTest::newRow("between which PC and its power, the same realm") << 1 << false << true;
    }
    void anotherPcAtTheAddressIsSentNothing()
    {
        QFETCH(int, afterReads);
        QFETCH(bool, lookFirst);
        QFETCH(bool, sameRealm);
        AmtByHand engine;
        AmtByHand::Lease lease;
        lease.afterReads = afterReads;
        if (sameRealm) {
            lease.realm = engine.realm;
        }
        Run run;
        const auto device = driverOf(engine, run);
        if (lookFirst) {
            QCOMPARE(lookedAt(*device).state, u"online"_s);
            // (Taken once that look is over: one taken at its read of the PC's number would have the look's later
            // reads, how its KVM is set up, answered by the other PC, and that look shows nothing then, N1.)
            engine.takeTheAddress(lease);
        } else {
            engine.newLease = lease;
        }
        // (The other PC is on, as this one is: a power read taken for this one's would say "already on".)
        for (const QString& kind : {u"power_on"_s, u"atx_reset"_s, u"atx_power_long"_s}) {
            const base::Result<core::Done> came = pressed(*device, kind);
            QCOMPARE(codeOf(came), std::string("another_machine"));
            QCOMPARE(wordsOf(came), AmtDevice::anotherPc());
        }
        QCOMPARE(engine.leasesTaken, 1);
        QVERIFY(engine.powerChanges.isEmpty());
        core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"error"_s);
        QCOMPARE(said.errorCode, u"another_machine"_s);
        QVERIFY(said.model.isEmpty());
        // This PC back at the address: its card says it again, and a press goes.
        engine.guid = "3C4A5B6C7D8E4F60A1B2C3D4E5F60718";
        said = lookedAt(*device);
        QCOMPARE(said.state, u"online"_s);
        QCOMPARE(codeOf(pressed(*device, u"atx_reset"_s)), std::string("done"));
        QCOMPARE(changesAsked(engine), QList<int>{10});
    }

    // A card held to another PC than the one that answers says so at its first look, and takes nothing of it.
    void aFirstLookAtAnotherPcSaysSo()
    {
        AmtByHand engine;
        Run run;
        const QString other = u"amt:0f1e2d3c4b5a69788796a5b4c3d2e1f0"_s;
        const auto device = driverOf(engine, run, other);
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"error"_s);
        QCOMPARE(said.errorCode, u"another_machine"_s);
        QVERIFY(said.model.isEmpty());
        QCOMPARE(device->where().machine, other);
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // Another PC that takes the address between two looks is never shown as this card's: the read that met its
    // engine's realm is not taken, and which PC answers is asked before anything is said.
    void anotherPcBetweenTwoLooksIsNotShownAsThisOne()
    {
        AmtByHand engine;
        Run run;
        const auto device = driverOf(engine, run);
        QCOMPARE(lookedAt(*device).state, u"online"_s);
        // (Once the first look is over: not at its read of the PC's number, which its reads of how its KVM is set up
        // follow, N1.)
        engine.takeTheAddress(AmtByHand::Lease{});
        engine.power = 8; // (the other PC is off: its power taken for this one's would say so)
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"error"_s);
        QCOMPARE(said.errorCode, u"another_machine"_s);
        QVERIFY(said.power != std::optional<bool>(false));
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // T14: after a switch-on was taken, another PC that takes the address in the same realm, its engine knowing none of
    // the nonces this one's handed out and saying so with a plain no, is no confirmation: its power ("on") is not taken
    // for this one's; which PC answers is asked again first, and the press says it may have been done, never that it
    // was. The same PC that forgot its nonces so is asked again, and its switch-on seen.
    void aSignInAnewIsNoConfirmationUntilWhichPcIsAskedAgain_data()
    {
        QTest::addColumn<bool>("anotherPc");
        QTest::newRow("another PC in the same realm") << true;
        QTest::newRow("the same PC, its nonces forgotten") << false;
    }
    void aSignInAnewIsNoConfirmationUntilWhichPcIsAskedAgain()
    {
        QFETCH(bool, anotherPc);
        AmtByHand engine;
        engine.power = 8;
        engine.forgetsWithoutSaying = true;
        if (anotherPc) {
            engine.drops = {2}; // (this PC takes the switch-on, and stays off)
        }
        const QByteArray guid = engine.guid;
        engine.afterEach = [&engine, anotherPc, guid](const QByteArray& answered) {
            if (answered == "RequestPowerStateChange CIM_PowerManagementService") {
                AmtByHand::Lease lease;
                lease.realm = engine.realm;
                if (!anotherPc) {
                    lease.guid = guid;
                }
                engine.takeTheAddress(lease);
                engine.power = 2; // (the PC there now is on)
            }
        };
        Run run;
        const auto device = driverOf(engine, run);
        const int numberReads = engine.numberReads;
        const base::Result<core::Done> came = pressed(*device, u"power_on"_s);
        engine.afterEach = nullptr;
        QCOMPARE(engine.leasesTaken, 1);
        QCOMPARE(changesAsked(engine), QList<int>{2});
        QVERIFY(engine.numberReads >= numberReads + 2); // (before the command, and again after the sign-in anew)
        if (!anotherPc) {
            QVERIFY2(came.ok(), qPrintable(wordsOf(came)));
            return;
        }
        QCOMPARE(codeOf(came), std::string("timeout"));
        QVERIFY(AmtDevice::mayHaveBeenDone(came.error()));
        QCOMPARE(lookedAt(*device).errorCode, u"another_machine"_s);
    }

    // X6: a look whose power read signed in anew (another PC took the address in the same realm, its engine knowing
    // none of the nonces this one's handed out and saying so with a plain no), at a time when the look reads nothing
    // else of which PC answers (what the PC is was read lately), does not show that power as the card's until which PC
    // answers is asked again, as T14's confirmation holds it. The same PC that forgot its nonces so is shown as it is,
    // once asked.
    void aLookThatSignedInAnewShowsNothingUntilWhichPcIsAskedAgain_data()
    {
        QTest::addColumn<bool>("anotherPc");
        QTest::newRow("another PC in the same realm") << true;
        QTest::newRow("the same PC, its nonces forgotten") << false;
    }
    void aLookThatSignedInAnewShowsNothingUntilWhichPcIsAskedAgain()
    {
        QFETCH(bool, anotherPc);
        AmtByHand engine;
        engine.forgetsWithoutSaying = true;
        Run run;
        const auto device = driverOf(engine, run);
        // (Its first look reads what the PC is, its number with it: fresh for ten minutes from then on.)
        QCOMPARE(lookedAt(*device).state, u"online"_s);
        AmtByHand::Lease lease;
        lease.realm = engine.realm;
        if (!anotherPc) {
            lease.guid = engine.guid;
        }
        engine.takeTheAddress(lease);
        engine.power = 8; // (the PC there now is off: its power taken for this one's would say so)
        const int numberReads = engine.numberReads;
        const core::Status said = lookedAt(*device);
        QVERIFY2(engine.numberReads > numberReads, qPrintable(said.state + u' ' + said.errorCode));
        if (!anotherPc) {
            QCOMPARE(said.state, u"no_signal"_s);
            return;
        }
        QCOMPARE(said.state, u"error"_s);
        QCOMPARE(said.errorCode, u"another_machine"_s);
        QVERIFY(said.power != std::optional<bool>(false));
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // N1 (after X6): a sign-in anew during one of a look's reads after its PC said it is this card's (how its KVM is
    // set up, here: another PC took the address in the same realm, its engine knowing none of the nonces this one's
    // handed out and saying so with a plain no) shows nothing that look read as the card's, nor what the next look
    // reads, until which PC answers is asked again. The same PC that forgot its nonces so is shown as it is once asked,
    // and how its KVM is set up is read again then.
    void aSignInAnewDuringALooksLaterReadsShowsNothingUntilWhichPcIsAskedAgain_data()
    {
        QTest::addColumn<bool>("anotherPc");
        QTest::newRow("another PC in the same realm") << true;
        QTest::newRow("the same PC, its nonces forgotten") << false;
    }
    void aSignInAnewDuringALooksLaterReadsShowsNothingUntilWhichPcIsAskedAgain()
    {
        QFETCH(bool, anotherPc);
        AmtByHand engine;
        engine.forgetsWithoutSaying = true;
        const QByteArray guid = engine.guid;
        int numberReads = -1;
        // (Its first look reads its power, what it is with its number, then how its KVM is set up: the address is taken
        // right after the first of those last reads.)
        engine.afterEach = [&engine, &numberReads, anotherPc, guid](const QByteArray& answered) {
            if (numberReads >= 0 || answered != "Get IPS_HostBasedSetupService") {
                return;
            }
            numberReads = engine.numberReads;
            AmtByHand::Lease lease;
            lease.realm = engine.realm;
            if (!anotherPc) {
                lease.guid = guid;
            }
            engine.takeTheAddress(lease);
            engine.power = 8; // (the PC there now is off: its power taken for this one's would say so)
        };
        Run run;
        const auto device = driverOf(engine, run);
        const core::Status said = lookedAt(*device);
        engine.afterEach = nullptr;
        QCOMPARE(engine.leasesTaken, 1);
        QVERIFY2(engine.numberReads > numberReads, qPrintable(said.state + u' ' + said.errorCode));
        const qsizetype kvmReads = std::ranges::count(engine.requests, Request{"Get", "CIM_KVMRedirectionSAP"});
        if (!anotherPc) {
            QCOMPARE(said.state, u"no_signal"_s);
            // (Read after the sign-in anew, and again once which PC answers was asked.)
            QCOMPARE(kvmReads, qsizetype{2});
            return;
        }
        QCOMPARE(said.state, u"error"_s);
        QCOMPARE(said.errorCode, u"another_machine"_s);
        QVERIFY(said.power != std::optional<bool>(false));
        const core::Status next = lookedAt(*device);
        QCOMPARE(next.errorCode, u"another_machine"_s);
        QVERIFY(next.power != std::optional<bool>(false));
        QVERIFY(engine.powerChanges.isEmpty());
    }

    void aLooksReadOfWhatThePcIsConfirmsOnlyANumberThatWhichPcWouldTake_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("its number not to be read by this account") << 0;
        QTest::newRow("no number said") << 1;
        QTest::newRow("its number beside another's, which cannot be read") << 2;
    }

    // Z3 (after N1): another PC that takes the address between two looks in the same realm (its engine knowing none of
    // the nonces this one's handed out, and saying so with a plain no), once what the PC is was read so long ago that
    // the next look reads it again, says no number of its own there, or one that cannot be read: what that look reads
    // of it (its power among them) is not shown as the card's, and which PC answers is asked first, strictly. (Red
    // before: the look's read of what the PC is took "none said", or a number that cannot be read, for its PC saying it
    // is this card's, and the other PC's power was shown on it.)
    void aLooksReadOfWhatThePcIsConfirmsOnlyANumberThatWhichPcWouldTake()
    {
        QFETCH(int, how);
        AmtByHand engine;
        engine.forgetsWithoutSaying = true;
        Run run;
        Clock clock;
        const AmtDevice::Times times = quick();
        const auto device = driverOf(engine, run, {}, clock.on(times));
        QCOMPARE(lookedAt(*device).state, u"online"_s);
        AmtByHand::Lease lease;
        lease.realm = engine.realm;
        if (how == 0) {
            engine.troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{AmtByHand::Odd::Fault});
        } else if (how == 1) {
            lease.guid.clear();
        } else {
            lease.guid = engine.guid; // (this card's number, and another beside it: which is the PC's is not known)
            engine.morePackages.append("0f1e2d3c4b5a69788796a5b4c3d2e1f0"_ba);
        }
        engine.takeTheAddress(lease);
        engine.power = 8; // (the PC there now is off: its power taken for this one's would say so)
        // (What the PC is was read so long ago that the next look reads it again.)
        clock.jumped += times.aboutMs + 1;
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"error"_s);
        QCOMPARE(said.errorCode, u"another_machine"_s);
        QVERIFY(said.power != std::optional<bool>(false));
        const core::Status next = lookedAt(*device);
        QCOMPARE(next.errorCode, u"another_machine"_s);
        QVERIFY(next.power != std::optional<bool>(false));
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // A2: a look whose read of its power signed in anew, at a time when the look reads what the PC is again (what it is
    // was read long ago, or never), notes that power as the card's only once its PC said it is this card's. Another PC
    // that took the address in the same realm, off, does not end what the card says of a shutdown of its own under way:
    // once its own PC answers again, still on, its card says "Shutting down" as before. (Red before: the other PC's
    // "off" was noted as soon as it was read, before which PC answers was judged.)
    void anotherPcsPowerDoesNotEndAShutdownUnderWay()
    {
        AmtByHand engine;
        engine.forgetsWithoutSaying = true;
        engine.gracefulTakesMs = 60'000; // (its own PC stays on, shutting down, all through the test)
        const QByteArray guid = engine.guid;
        Run run;
        Clock clock;
        AmtDevice::Times times = quick();
        times.aboutMs = 60'000; // (within the shutdown's own times: said late after 180 s)
        const auto device = driverOf(engine, run, {}, clock.on(times));
        QCOMPARE(codeOf(pressed(*device, u"power_off"_s)), std::string("done"));
        core::Status said = lookedAt(*device);
        QCOMPARE(said.power, std::optional<bool>(true));
        QCOMPARE(said.server.value_or(core::ServerReadings{}).powerWord, u"Shutting down"_s);
        // Another PC takes the address in the same realm, off; and what the PC is was read so long ago that the next
        // look reads it again.
        AmtByHand::Lease lease;
        lease.realm = engine.realm;
        engine.takeTheAddress(lease);
        engine.power = 8;
        clock.jumped += times.aboutMs + 1;
        said = lookedAt(*device);
        QCOMPARE(said.state, u"error"_s);
        QCOMPARE(said.errorCode, u"another_machine"_s);
        // Its own PC answers there again, still on.
        lease.guid = guid;
        engine.takeTheAddress(lease);
        engine.power = 2;
        said = lookedAt(*device);
        QCOMPARE(said.state, u"online"_s);
        QCOMPARE(said.power, std::optional<bool>(true));
        QCOMPARE(said.server.value_or(core::ServerReadings{}).powerWord, u"Shutting down"_s);
        QCOMPARE(engine.leasesTaken, 2);
        QCOMPARE(changesAsked(engine), QList<int>{12});
    }

    // An engine that says no number where the card remembers one is sent nothing (none said, or one no PC has).
    void anEngineThatSaysNoNumberIsSentNothing_data()
    {
        QTest::addColumn<QByteArray>("guid");
        QTest::newRow("none said") << QByteArray();
        QTest::newRow("noughts") << "00000000000000000000000000000000"_ba;
        QTest::newRow("noughts and a one") << "00000000000000000000000000000001"_ba;
    }
    void anEngineThatSaysNoNumberIsSentNothing()
    {
        QFETCH(QByteArray, guid);
        AmtByHand engine;
        const QString remembered = numberOf(engine.guid);
        engine.guid = guid;
        Run run;
        const auto device = driverOf(engine, run, remembered);
        const base::Result<core::Done> came = pressed(*device, u"atx_reset"_s);
        QCOMPARE(codeOf(came), std::string("another_machine"));
        QCOMPARE(wordsOf(came), AmtDevice::noNumber());
        QVERIFY(engine.powerChanges.isEmpty());
        QCOMPARE(lookedAt(*device).errorCode, u"another_machine"_s);
        // A card that remembers none, over plain HTTP, has nothing to hold the engine to: sent nothing either (T24; one
        // held to its engine's own certificate goes by the engine's word: test_amt_screen).
        const auto unheld = driverOf(engine, run, QString());
        const base::Result<core::Done> unheldCame = pressed(*unheld, u"atx_reset"_s);
        QCOMPARE(codeOf(unheldCame), std::string("another_machine"));
        QCOMPARE(wordsOf(unheldCame), AmtDevice::notHeldToAPc());
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // M3: a number said in a way that cannot be read (in another shape, twice, as a record of its own, or after more
    // properties than are read) is neither none nor a number: whether the card remembers one or not, nothing is sent,
    // the card says why, and nothing of it is taken. (A card that remembers none, over plain HTTP, says why it holds to
    // no PC at all, T24; one held to its engine's own certificate says this: test_amt_screen.) T6: nor is the card's
    // own number read out of a text that is not as written (cut short after it, or with a sign inside that prints
    // nothing), out of an instance that says it again past what is read of it, or beside another instance that says
    // another number or none.
    void aNumberThatCannotBeReadIsNeitherNoneNorTaken_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("another shape") << 0;
        QTest::newRow("twice") << 1;
        QTest::newRow("as a record") << 2;
        QTest::newRow("after hundreds of others") << 3;
        QTest::newRow("again after hundreds of others") << 4;
        QTest::newRow("cut short after it") << 5;
        QTest::newRow("with a sign inside that prints nothing") << 6;
        QTest::newRow("beside another package with another number") << 7;
        QTest::newRow("beside another package that says none") << 8;
    }
    void aNumberThatCannotBeReadIsNeitherNoneNorTaken()
    {
        QFETCH(int, how);
        AmtByHand engine;
        const QString remembered = numberOf(engine.guid);
        if (how == 0) {
            engine.guid = "a PC";
        } else if (how == 1) {
            engine.reshaped.insert("PlatformGUID", AmtByHand::Shape::Twice);
        } else if (how == 2) {
            engine.reshaped.insert("PlatformGUID", AmtByHand::Shape::AsARecord);
        } else if (how == 3) {
            engine.saidLast.insert("PlatformGUID", 300);
        } else if (how == 4) {
            engine.reshaped.insert("PlatformGUID", AmtByHand::Shape::AgainLate);
        } else if (how == 5) {
            engine.guid += QByteArray(2000, ' ') + "and more";
        } else if (how == 6) {
            engine.guid = engine.guid.left(16) + QString(QChar(0x200b)).toUtf8() + engine.guid.mid(16);
        } else {
            engine.morePackages.append(how == 7 ? QByteArray("0f1e2d3c4b5a69788796a5b4c3d2e1f0") : QByteArray());
        }
        Run run;
        for (const QString& machine : {remembered, QString()}) {
            const auto device = driverOf(engine, run, machine);
            const QSignalSpy known(device.get(), &AmtDevice::knownAs);
            const base::Result<core::Done> came = pressed(*device, u"atx_reset"_s);
            QCOMPARE(codeOf(came), std::string("another_machine"));
            QCOMPARE(wordsOf(came), machine.isEmpty() ? AmtDevice::notHeldToAPc() : AmtDevice::unreadableNumber());
            const core::Status said = lookedAt(*device);
            QCOMPARE(said.errorCode, u"another_machine"_s);
            QVERIFY(said.model.isEmpty());
            QCOMPARE(device->where().machine, machine);
            QVERIFY(known.isEmpty());
        }
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // T24: a card that remembers no number and is not held to its engine's own certificate (here over plain HTTP) takes
    // nothing that answers at its address for its PC: another PC there with the same account, whether its engine gives
    // a number, gives none, or does not let this account read it, is sent nothing at all (R1): no question, signed or
    // not, for a look, a press, a start into BIOS setup, a switch of its KVM, a key or its screen; and no number is
    // taken for the card. Its card says why, and what to change, from its first look on. (One held to its engine's own
    // certificate takes the first number it is given: test_amt_screen.)
    void anUnboundPlainCardSendsNothingToWhatAnswers_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("a number") << 0;
        QTest::newRow("no number") << 1;
        QTest::newRow("its number not to be read by this account") << 2;
    }
    void anUnboundPlainCardSendsNothingToWhatAnswers()
    {
        QFETCH(int, how);
        AmtByHand engine;
        engine.guid = "99887766554433221100FFEEDDCCBBAA"; // (whichever PC answers there now)
        if (how == 1) {
            engine.guid.clear();
        } else if (how == 2) {
            engine.troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{AmtByHand::Odd::Fault});
        }
        Run run;
        const auto device = driverOf(engine, run, QString());
        const QSignalSpy known(device.get(), &AmtDevice::knownAs);
        const auto heardNothing = [&engine] {
            return engine.signIns == 0 && engine.unsignedAsked == 0 && engine.requests.isEmpty() &&
                   engine.redirections == 0;
        };
        // Its screen, asked before any look: refused, and why.
        const auto still = std::make_shared<std::optional<base::Result<core::Snapshot>>>();
        device->askSnapshot(320, [still](base::Result<core::Snapshot> made) { still->emplace(std::move(made)); });
        QVERIFY(QTest::qWaitFor([&still] { return still->has_value(); }, 5000));
        const base::Result<core::Snapshot> shown = still->value_or(base::Error{"test", "shown"});
        QCOMPARE(shown ? std::string("shown") : shown.error().code, std::string("another_machine"));
        // Its first look, before anything else was asked of it (where one would read its power at once): its card says
        // why, and nothing went to its engine.
        core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"error"_s);
        QCOMPARE(said.errorCode, u"another_machine"_s);
        QCOMPARE(said.errorMessage, AmtDevice::notHeldToAPc());
        QVERIFY2(heardNothing(), "a look of a card held to no PC asked its engine");
        for (const QString& kind :
             {u"atx_reset"_s, u"power_off"_s, u"atx_power_long"_s, u"bios_setup"_s, u"kvm_off"_s, u"kvm_on"_s}) {
            const base::Result<core::Done> came = pressed(*device, kind);
            QCOMPARE(codeOf(came), std::string("another_machine"));
            QCOMPARE(wordsOf(came), AmtDevice::notHeldToAPc());
        }
        QVERIFY2(heardNothing(), "a press on a card held to no PC asked its engine");
        // Its card says why, whatever its engine said, and nothing of what it read.
        said = lookedAt(*device);
        QCOMPARE(said.state, u"error"_s);
        QCOMPARE(said.errorCode, u"another_machine"_s);
        QCOMPARE(said.errorMessage, AmtDevice::notHeldToAPc());
        QVERIFY(said.model.isEmpty());
        for (const core::Action& action : {core::Action::plain(u"ctrl_alt_del"_s), core::Action::type(u"a"_s, false)}) {
            const Came came = std::make_shared<std::optional<base::Result<core::Done>>>();
            device->act(action, [came](base::Result<core::Done> got) { came->emplace(std::move(got)); });
            QCOMPARE(codeOf(waitedFor(came)), std::string("another_machine"));
        }
        QVERIFY(engine.powerChanges.isEmpty());
        QVERIFY(engine.bootSteps.isEmpty());
        QVERIFY(engine.bootPuts.isEmpty());
        QVERIFY(engine.kvmChanges.isEmpty());
        QVERIFY(heardOursAfter(engine));
        --engine.unsignedAsked; // (the test's own)
        QVERIFY2(heardNothing(), "a card held to no PC asked its engine");
        QVERIFY(known.isEmpty());
        QVERIFY(device->where().machine.isEmpty());
    }

    // R5 (T24's test): a card over TLS that remembers no number is held to its engine's own certificate only where it
    // is known by that certificate, whole (its SHA-256): one known by Windows' word, or by a pin that is not a SHA-256,
    // is sent nothing either, not even a line made to its address, and its card says why. (What listens there counts
    // each line that comes.)
    void anUnboundTlsCardNotPinnedSendsNothing_data()
    {
        QTest::addColumn<bool>("knownByCertificate");
        QTest::addColumn<QByteArray>("certificate");
        QTest::newRow("https, Windows trust") << false << QByteArray();
        QTest::newRow("https, Windows trust, a pin left beside it") << false << QByteArray(32, '\x5a');
        QTest::newRow("https, pin not 32 bytes") << true << QByteArray(20, '\x5a');
    }
    void anUnboundTlsCardNotPinnedSendsNothing()
    {
        QFETCH(bool, knownByCertificate);
        QFETCH(QByteArray, certificate);
        HandshakeFails there;
        QVERIFY(there.isListening());
        Run run;
        AmtDevice::Where where{QUrl(u"https://127.0.0.1:%1"_s.arg(there.port())),
                               u"admin"_s,
                               knownByCertificate,
                               certificate,
                               QString(),
                               u"stills"_s};
        AmtDevice device(std::move(where), u"secret"_s, run.pace(), quick());
        const core::Status said = lookedAt(device);
        QCOMPARE(said.errorCode, u"another_machine"_s);
        QCOMPARE(said.errorMessage, AmtDevice::notHeldToAPc());
        for (const QString& kind : {u"atx_reset"_s, u"bios_setup"_s, u"kvm_on"_s}) {
            const base::Result<core::Done> came = pressed(device, kind);
            QCOMPARE(codeOf(came), std::string("another_machine"));
            QCOMPARE(wordsOf(came), AmtDevice::notHeldToAPc());
        }
        // (A line of the test's own, taken there: one that came before it would be counted by then.)
        QTcpSocket ours;
        ours.connectToHost(QHostAddress::LocalHost, there.port());
        QVERIFY(QTest::qWaitFor([&there] { return there.came > 0; }, 10'000));
        QCOMPARE(there.came, 1);
        QVERIFY(device.where().machine.isEmpty());
    }

    // A nonce that runs out on the way to the command (the engine hands out another): which PC answers is asked again
    // under the new one, and the command goes once, under the nonce of an answer that said it is this PC; or, where
    // the read it goes by and an answer of which PC answers never come under one nonce, nothing is sent. (Three uses:
    // the command itself is refused for its nonce, and goes once after which PC answers is asked again.)
    void aNonceThatRunsOutBeforeTheCommandIsAskedAgain_data()
    {
        QTest::addColumn<int>("uses");
        QTest::addColumn<bool>("goes");
        QTest::newRow("2 uses") << 2 << false;
        QTest::newRow("3 uses") << 3 << true;
        QTest::newRow("4 uses") << 4 << true;
        QTest::newRow("5 uses") << 5 << true;
    }
    void aNonceThatRunsOutBeforeTheCommandIsAskedAgain()
    {
        QFETCH(int, uses);
        QFETCH(bool, goes);
        AmtByHand engine;
        engine.nonceUses = uses;
        Run run;
        const auto device = driverOf(engine, run);
        const base::Result<core::Done> came = pressed(*device, u"atx_reset"_s);
        QVERIFY(engine.stalesSent > 0);
        if (goes) {
            QVERIFY2(came.ok(), qPrintable(wordsOf(came)));
            QCOMPARE(changesAsked(engine), QList<int>{10});
        } else {
            QCOMPARE(codeOf(came), std::string("action_failed"));
            QCOMPARE(wordsOf(came), u"Nothing was sent: the engine at this address handed out new nonces while it was "
                                    u"asked which PC it is. Try again."_s);
            QVERIFY(engine.powerChanges.isEmpty());
        }
    }

    // --- Its name's addresses (N1) ------------------------------------------------------------------------------

    // Where its card says a name whose first address answers nothing (it takes the line and says nothing, or nothing
    // is there), its look goes on to the next, each way round, by an asker held to each, which PC answers asked there
    // before anything else; and a press goes where its PC answered. Where the next is another PC's, the card says so,
    // and nothing but which PC it is was asked there: no power read, and no command at a press, nor at a start into
    // BIOS setup or a switch of its KVM (each asks it first, in a turn of its own after the look's). Where its PC's
    // address falls silent after a look, the look after the next that fails goes on to the other. And where the first
    // takes the walk's whole bound (its screen's), the next is not tried.
    void itsLookTriesEachAddressOfItsName_data()
    {
        QTest::addColumn<bool>("toV6"); // its PC's engine at ::1, the first address 127.0.0.1
        QTest::addColumn<int>("how");   // 0 silent, 1 refused, 2 silent, another PC next, 3 silent later, 4 bound
        QTest::newRow("::1 silent, then 127.0.0.1") << false << 0;
        QTest::newRow("127.0.0.1 silent, then ::1") << true << 0;
        QTest::newRow("::1 refused, then 127.0.0.1") << false << 1;
        QTest::newRow("::1 silent, then another PC at 127.0.0.1") << false << 2;
        QTest::newRow("::1 answered, then fell silent: 127.0.0.1") << false << 3;
        QTest::newRow("::1 silent past the bound, 127.0.0.1 not tried") << false << 4;
    }
    void itsLookTriesEachAddressOfItsName()
    {
        QFETCH(bool, toV6);
        QFETCH(int, how);
        std::optional<AmtByHand> onV4;
        onV4.emplace();
        QVERIFY(onV4->isListening());
        std::optional<AmtByHand> onV6;
        onV6.emplace(std::nullopt, std::nullopt,
                     AmtByHand::Where{QHostAddress(QHostAddress::LocalHostIPv6), onV4->port()});
        QVERIFY2(onV6->isListening(), "another engine at ::1, at the first's ports");
        AmtByHand& answers = toV6 ? *onV6 : *onV4;
        std::optional<AmtByHand>& first = toV6 ? onV4 : onV6;
        const QString number = numberOf(answers.guid);
        QUrl address(answers.address());
        address.setHost(u"localhost"_s);
        const auto silent = [](AmtByHand& engine) {
            engine.troubles.insert("challenge", AmtByHand::Trouble{.stalls = true}); // (takes the line, says nothing)
            engine.troubles.insert("*", AmtByHand::Trouble{.stalls = true});
        };
        if (how == 1) {
            first.reset(); // (nothing there: Windows takes some 2 s to say so)
        } else if (how != 3) {
            silent(*first);
        }
        if (how == 2) {
            answers.guid = "11112222333344445555666677778888"; // (its realm and its password the same)
        }
        const QHostAddress v4(QHostAddress::LocalHost);
        const QHostAddress v6(QHostAddress::LocalHostIPv6);
        const QList<QHostAddress> order = toV6 ? QList<QHostAddress>{v4, v6} : QList<QHostAddress>{v6, v4};
        AmtDevice::Times times = quick();
        times.screen.lookUp = [order](const QString& /*name*/, QObject* context,
                                      const std::function<void(QList<QHostAddress>)>& found) {
            QTimer::singleShot(0, context, [found, order] { found(order); });
        };
        if (how == 4) {
            times.screen.limits.beforeWithinMs = 1000; // (shorter than its question's own bound, 1.5 s)
        }
        Run run;
        AmtDevice device(AmtDevice::Where{address, u"admin"_s, false, {}, number, u"stills"_s}, u"secret"_s, run.pace(),
                         times);
        core::Status said = lookedAt(device);
        if (how == 3) {
            QCOMPARE(said.state, u"online"_s); // (at ::1)
            silent(*first);
            static_cast<void>(lookedAt(device)); // (the last good look stands for it a while)
            said = lookedAt(device);
        }
        if (how == 4) {
            QCOMPARE(said.state, u"offline"_s);
            QVERIFY(answers.stand->asked.isEmpty());
            if (first) {
                first->letGo();
            }
            return;
        }
        if (how != 2) {
            QCOMPARE(said.state, u"online"_s);
            QCOMPARE(codeOf(pressed(device, u"atx_reset"_s)), std::string("done"));
            QCOMPARE(changesAsked(answers), QList<int>{10});
            if (first) {
                QVERIFY(first->powerChanges.isEmpty());
                first->letGo();
            }
            return;
        }
        QCOMPARE(said.state, u"error"_s);
        QCOMPARE(said.errorCode, u"another_machine"_s);
        QVERIFY(answers.numberReads > 0);
        QCOMPARE(codeOf(pressed(device, u"atx_reset"_s)), std::string("another_machine"));
        QCOMPARE(codeOf(pressed(device, u"bios_setup"_s)), std::string("another_machine"));
        QCOMPARE(codeOf(pressed(device, u"kvm_off"_s)), std::string("another_machine"));
        QVERIFY(answers.powerChanges.isEmpty());
        const QList<Request> there = asked(answers); // (its sign-ins aside)
        QVERIFY(!there.isEmpty());
        QVERIFY(
            std::ranges::all_of(there, [](const Request& one) { return one.second == "CIM_ComputerSystemPackage"; }));
        if (first) {
            first->letGo();
        }
    }

    // --- Order (M7) and the window ------------------------------------------------------------------------------

    // A press while a look is out waits for the one read that is out, never for the whole look; from the question which
    // PC answers to the command nothing else is asked; and the look reads on after it, and looks again.
    void aCommandWaitsForOneReadAndNothingComesBetween()
    {
        AmtByHand engine;
        engine.troubles.insert("CIM_AssociatedPowerManagementService",
                               AmtByHand::Trouble{std::nullopt, false, false, 300});
        Run run;
        const auto device = driverOf(engine, run);
        const QSignalSpy looked(device.get(), &core::OwnDevice::looked);
        device->look();
        const Came came = pressing(*device, u"atx_reset"_s);
        QCOMPARE(codeOf(waitedFor(came)), std::string("done"));
        QVERIFY(QTest::qWaitFor([&looked] { return !looked.isEmpty(); }, 15'000));
        const QList<Request> all = asked(engine);
        const auto command = std::ranges::find(all, whichPcAndItsPower.last());
        QVERIFY(command != all.end());
        const qsizetype at = command - all.begin();
        QCOMPARE(at, qsizetype{6});
        QCOMPARE(all.mid(0, 2), whichPcAndItsPower.mid(2, 2)); // the look's read that was out
        QCOMPARE(all.mid(2, 5), whichPcAndItsPower);
        // ...and the look's other reads after it, its power read again among them (what it read before the command is
        // not what the card goes on saying, 030c-1-F9).
        QVERIFY(all.mid(7).contains(Request{"Enumerate", "CIM_Chassis"}));
        QVERIFY(all.mid(7).contains(whichPcAndItsPower.at(3)));
        QCOMPARE(device->status().state, u"online"_s);
    }

    // Nothing the driver asks holds the window: a look and a press come back at once while every answer stalls, and the
    // driver is let go of at once with them out, nothing told after. (At once: no event of the window comes in while
    // they are asked, as it would while one waited for an answer; L5.)
    void aStalledEngineHoldsNothing()
    {
        AmtByHand engine;
        Run run;
        auto device = driverOf(engine, run);
        QCOMPARE(lookedAt(*device).state, u"online"_s);
        engine.troubles.insert("*", AmtByHand::Trouble{std::nullopt, true, false, 0});
        const qsizetype before = engine.requests.size();
        bool eventCame = false;
        QTimer::singleShot(0, &engine, [&eventCame] { eventCame = true; });
        // (Nor waited for without the window's events either: each comes back within a moment, 030c-1-F8.)
        QElapsedTimer took;
        took.start();
        device->look();
        device->look();
        const Came came = pressing(*device, u"atx_reset"_s);
        QVERIFY2(took.elapsed() < 1000, qPrintable(QString::number(took.elapsed())));
        QVERIFY2(!eventCame, "a look or a press waited, and let the window's events in meanwhile");
        // (Its question came, and is held: the press is not answered meanwhile.)
        QVERIFY(QTest::qWaitFor([&engine, before] { return engine.requests.size() > before; }, 10'000));
        QVERIFY(!came->has_value());
        eventCame = false;
        QTimer::singleShot(0, &engine, [&eventCame] { eventCame = true; });
        took.restart();
        device.reset();
        QVERIFY2(took.elapsed() < 1000, qPrintable(QString::number(took.elapsed())));
        QVERIFY2(!eventCame, "letting go of the driver waited, and let the window's events in meanwhile");
        engine.letGo();
        // (What was out comes back to nobody: by the time a look of another driver, begun after, is answered.)
        const auto other = driverOf(engine, run);
        QCOMPARE(lookedAt(*other).state, u"online"_s);
        QVERIFY(!came->has_value());
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // What it cannot do yet, or at all, is refused before anything is sent; keys before a look, too (it is not known
    // yet whether its KVM may be used).
    void whatItDoesNotDoIsRefusedAndNothingSent()
    {
        AmtByHand engine;
        Run run;
        const auto device = driverOf(engine, run);
        QCOMPARE(codeOf(pressed(*device, u"custom"_s)), AmtDevice::notYet().code);
        for (const QString& kind : {u"keys"_s, u"text"_s, u"ctrl_alt_del"_s}) {
            QCOMPARE(codeOf(pressed(*device, kind)), std::string("no_stream"));
        }
        QCOMPARE(codeOf(pressed(*device, u"reboot"_s)), std::string("invalid"));
        QCOMPARE(codeOf(pressed(*device, u"jiggler_on"_s)), std::string("invalid"));
        QVERIFY(engine.requests.isEmpty());
    }

    // --- The LOWs of the outside review of AMT 0.3.0 -------------------------------------------------------------

    // T12: a command answered with a status other than 200 and no Fault in its body, or with what is not the power
    // command's own output (RequestPowerStateChange_OUTPUT in its service's namespace), says neither yes nor no: it may
    // have been done, never "refused" (which a run's "Retry failed" would press again).
    void anAnswerThatSaysNeitherMayHaveBeenDone_data()
    {
        QTest::addColumn<int>("odd");
        QTest::newRow("a 500 without a fault") << int(AmtByHand::Odd::Bare500);
        QTest::newRow("another method's output") << int(AmtByHand::Odd::OtherOutput);
    }
    void anAnswerThatSaysNeitherMayHaveBeenDone()
    {
        QFETCH(int, odd);
        AmtByHand engine;
        engine.troubles.insert("RequestPowerStateChange", AmtByHand::Trouble{AmtByHand::Odd(odd), false, false, 0});
        Run run;
        const auto device = driverOf(engine, run);
        const base::Result<core::Done> came = pressed(*device, u"atx_reset"_s);
        QCOMPARE(codeOf(came), std::string("timeout"));
        QVERIFY(AmtDevice::mayHaveBeenDone(came.error()));
        QCOMPARE(wordsOf(came), QString::fromStdString(core::AmtAsker::unreadableAnswer().message));
        QCOMPARE(asked(engine).count(whichPcAndItsPower.last()), 1);
    }

    // T4: a listing in several pages is vouched for by the nonce of its first page: a page under another (another PC
    // took the address between two pulls, in the same realm, and the enumeration with it) begins it again once, and
    // the PC that answers then is judged. Nothing is sent to it.
    void aListingIsHeldToItsFirstPagesNonce()
    {
        AmtByHand engine;
        engine.emptyPagesAfter = 1; // (its number on the first page, an empty second)
        engine.newLease = AmtByHand::Lease{};
        engine.newLease->afterReads = 1;
        engine.newLease->realm = engine.realm;
        Run run;
        const auto device = driverOf(engine, run);
        const base::Result<core::Done> came = pressed(*device, u"atx_reset"_s);
        QCOMPARE(codeOf(came), std::string("another_machine"));
        QCOMPARE(wordsOf(came), AmtDevice::anotherPc());
        QCOMPARE(engine.leasesTaken, 1);
        QVERIFY(engine.powerChanges.isEmpty());
        QCOMPARE(asked(engine).count(Request{"Enumerate", "CIM_ComputerSystemPackage"}), 2);
    }

    // T5: a listing that is not at its end after every pull a reader takes is unreadable (bad_response), not what was
    // read of it: nothing is sent.
    void aListingWithoutItsEndSendsNothing()
    {
        AmtByHand engine;
        engine.emptyPagesAfter = 20;
        Run run;
        const auto device = driverOf(engine, run);
        const base::Result<core::Done> came = pressed(*device, u"atx_reset"_s);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QVERIFY2(wordsOf(came).startsWith(u"Nothing was sent: "_s), qPrintable(wordsOf(came)));
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // T5: a pull whose line fell after it went may have moved the engine's place in its listing: it is not asked again
    // (that would read on from the next page, and an empty one for none); the listing begins again from its start,
    // once, and its number is read whole.
    void aLostPullBeginsTheListingAgain()
    {
        AmtByHand engine;
        engine.emptyPagesAfter = 1;
        engine.troubles.insert("Pull CIM_ComputerSystemPackage", AmtByHand::Trouble{std::nullopt, false, true, 0});
        engine.afterEach = [&engine](const QByteArray& answered) {
            if (answered == "Pull CIM_ComputerSystemPackage") {
                engine.troubles.remove("Pull CIM_ComputerSystemPackage"); // (the first pull's line alone falls)
            }
        };
        Run run;
        const auto device = driverOf(engine, run);
        const base::Result<core::Done> came = pressed(*device, u"atx_reset"_s);
        engine.afterEach = nullptr;
        QVERIFY2(came.ok(), qPrintable(wordsOf(came)));
        QCOMPARE(changesAsked(engine), QList<int>{10});
        QCOMPARE(asked(engine).count(Request{"Enumerate", "CIM_ComputerSystemPackage"}), 2);
    }

    // T11: the wait for a switch-on to be seen ends at its time: a read out then is given one spacing of reads more,
    // and one that comes later than that does not hold the press (answered "it may have been done", the read's answer
    // going nowhere); none begins after it. (X4: the read held is waited for by its line longer than this test waits
    // for the press, so that a press that waited for its read would come to nothing here, and fail.)
    void theWaitToSeeItEndsAtItsTime()
    {
        AmtByHand engine;
        engine.power = 8;
        engine.drops = {2}; // (taken, and not brought about: read, it is still off)
        const auto commandAt = std::make_shared<QElapsedTimer>();
        engine.afterEach = [&engine, commandAt](const QByteArray& answered) {
            if (answered == "RequestPowerStateChange CIM_PowerManagementService") {
                commandAt->start();
                // (Every read of its power after it is held until the test lets go of it: past the wait's end, and
                // past its one spacing more, however slow the machine is; L5.)
                engine.troubles.insert("CIM_AssociatedPowerManagementService", AmtByHand::Trouble{.stalls = true});
            }
        };
        Run run;
        AmtDevice::Where where{QUrl(engine.address()), u"admin"_s, false, {}, numberOf(engine.guid), u"stills"_s};
        core::AmtAsker::Pace pace = run.pace();
        // (A read held is waited for longer than pressed() waits for the press, 20 s: a press answered at all was
        // answered at its time, while its read was still held. With 8 s, the read's own end answered a press that
        // waited for it, in time: X4.)
        pace.quietMs = 60'000;
        const auto device = std::make_unique<AmtDevice>(std::move(where), u"secret"_s, pace, quick());
        const base::Result<core::Done> came = pressed(*device, u"power_on"_s);
        const qint64 took = commandAt->isValid() ? commandAt->elapsed() : -1;
        engine.afterEach = nullptr;
        // (Answered while its read was still held.)
        QCOMPARE(codeOf(came), std::string("timeout"));
        QVERIFY(AmtDevice::mayHaveBeenDone(came.error()));
        // (At its time and one spacing more, 3.2 s here, and not much later, room left for a slow machine: 030c-1-F7.)
        QVERIFY2(took >= 2500 && took < 8000, qPrintable(QString::number(took)));
        QCOMPARE(changesAsked(engine), QList<int>{2});
        // (The read that was out, let go of, comes back to nobody, and the card goes on: the PC read as it is, still
        // off.)
        engine.troubles.clear();
        engine.letGo();
        QCOMPARE(lookedAt(*device).state, u"no_signal"_s);
    }

    // 030c-1-F1: where the next read after a switch-on waits for its turn behind another's (a look whose question is
    // held) until the wait's end, the read before it, which saw the PC still off, is no word on the PC by then: it may
    // have been done, never "it was not carried out".
    void aReadThatWaitsForItsTurnPastTheEndMayHaveBeenDone()
    {
        AmtByHand engine;
        engine.power = 8;
        engine.drops = {2}; // (taken, and not brought about: its first read sees it still off)
        Run run;
        AmtDevice::Where where{QUrl(engine.address()), u"admin"_s, false, {}, numberOf(engine.guid), u"stills"_s};
        core::AmtAsker::Pace pace = run.pace();
        pace.quietMs = 60'000; // (the look's question held is waited for well past the press's end)
        const auto device = std::make_unique<AmtDevice>(std::move(where), u"secret"_s, pace, quick());
        int reads = 0;
        engine.afterEach = [&engine, &device, &reads](const QByteArray& answered) {
            if (engine.powerChanges.isEmpty() || answered != "Pull CIM_AssociatedPowerManagementService" ||
                reads++ > 0) {
                return;
            }
            // (The first read after the command answered, the PC still off: a look asked now waits for that read's
            // turn and takes it next, and every question of it is held.)
            engine.troubles.insert("*", AmtByHand::Trouble{.stalls = true});
            device->look();
        };
        const base::Result<core::Done> came = pressed(*device, u"power_on"_s);
        engine.afterEach = nullptr;
        QCOMPARE(reads, 1);
        QCOMPARE(codeOf(came), std::string("timeout"));
        QVERIFY(AmtDevice::mayHaveBeenDone(came.error()));
        QCOMPARE(changesAsked(engine), QList<int>{2});
        engine.troubles.clear();
        engine.letGo();
    }

    // 030c-1-F6: a password refused is said at once, and the good look before it stands no more: a failure right after
    // that may be one of its moments (its card's name found at no address; the time a good look stands for one made
    // long here) does not bring that look back.
    void aGoodLookStandsNoMoreAfterARefusal()
    {
        AmtByHand engine;
        Run run;
        AmtDevice::Times times = quick();
        times.hiccupMs = 600'000;
        const auto nowhere = std::make_shared<bool>(false);
        times.screen.lookUp = [nowhere](const QString& /*name*/, QObject* context,
                                        const std::function<void(QList<QHostAddress>)>& found) {
            QTimer::singleShot(0, context, [found, nowhere] {
                found(*nowhere ? QList<QHostAddress>{} : QList<QHostAddress>{QHostAddress(QHostAddress::LocalHost)});
            });
        };
        QUrl address(engine.address());
        address.setHost(u"localhost"_s);
        AmtDevice device(AmtDevice::Where{address, u"admin"_s, false, {}, numberOf(engine.guid), u"stills"_s},
                         u"secret"_s, run.pace(), times);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        engine.password = "changed on the PC";
        // (A no to a password the engine took before is a verdict only after the engine's quiet and one try more,
        // AmtSignIns::refused: until then a look says the good one, as one of its moments.)
        QString state;
        for (int looks = 0; looks < 4 && state != u"auth"_s; ++looks) {
            run.clockMs += 3'600'000;
            state = lookedAt(device).state;
        }
        QCOMPARE(state, u"auth"_s);
        // (Then its name is found at no address: nothing is asked, and no sign-in comes to nothing, which would be
        // said as the no that stands.)
        *nowhere = true;
        const core::Status said = lookedAt(device);
        QCOMPARE(said.state, u"offline"_s);
        QVERIFY(!said.errorCode.isEmpty());
    }

    // A3 (T11): where which PC answers is asked again during the wait for a switch-on to be seen (a read signed in
    // anew, T14) and answers only after the wait has ended, no read of its power begins then: the press was answered at
    // its time, and the engine is asked nothing more for it.
    void noReadBeginsAfterTheWaitWhereWhichPcAnswersLate()
    {
        AmtByHand engine;
        engine.power = 8;
        engine.drops = {2}; // (taken, and not brought about: read, it is still off)
        engine.forgetsWithoutSaying = true;
        bool leased = false;
        engine.afterEach = [&engine, &leased](const QByteArray& answered) {
            if (answered == "RequestPowerStateChange CIM_PowerManagementService") {
                // The same PC forgets its nonces: the first read after the command signs in anew, and which PC answers
                // is asked again before the next (T14)...
                AmtByHand::Lease lease;
                lease.realm = engine.realm;
                lease.guid = engine.guid;
                engine.takeTheAddress(lease);
                leased = true;
            } else if (leased && answered == "Pull CIM_AssociatedPowerManagementService") {
                // ...and that asking is held until the test lets go of it: past the wait's end, and past its one
                // spacing more, however slow the machine is.
                engine.troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{.stalls = true});
                leased = false;
            }
        };
        Run run;
        AmtDevice::Where where{QUrl(engine.address()), u"admin"_s, false, {}, numberOf(engine.guid), u"stills"_s};
        core::AmtAsker::Pace pace = run.pace();
        pace.quietMs = 60'000; // (the asking held is waited for by its line longer than this test waits)
        const auto device = std::make_unique<AmtDevice>(std::move(where), u"secret"_s, pace, quick());
        const base::Result<core::Done> came = pressed(*device, u"power_on"_s);
        engine.afterEach = nullptr;
        // (Answered at its time, while which PC answers was still held.)
        QCOMPARE(codeOf(came), std::string("timeout"));
        QVERIFY(AmtDevice::mayHaveBeenDone(came.error()));
        QCOMPARE(engine.leasesTaken, 1);
        QCOMPARE(changesAsked(engine), QList<int>{2});
        const Request itsPower{"Enumerate", "CIM_AssociatedPowerManagementService"};
        const Request whichPcSaid{"Pull", "CIM_ComputerSystemPackage"};
        const qsizetype reads = std::ranges::count(engine.requests, itsPower);
        const qsizetype answers = std::ranges::count(engine.requests, whichPcSaid);
        // Let go of: which PC answers comes back, this card's; and no read of its power follows it.
        engine.troubles.clear();
        engine.letGo();
        const auto whichPcCameBack = [&engine, &whichPcSaid, answers] {
            return std::ranges::count(engine.requests, whichPcSaid) > answers;
        };
        const auto itsPowerRead = [&engine, &itsPower, reads] {
            return std::ranges::count(engine.requests, itsPower) > reads;
        };
        QVERIFY2(QTest::qWaitFor(whichPcCameBack, 10'000), "which PC answers never came back");
        QVERIFY2(!QTest::qWaitFor(itsPowerRead, 2000), "a read of its power began after the wait had ended");
        // (The card goes on: the PC read as it is, still off.)
        QCOMPARE(lookedAt(*device).state, u"no_signal"_s);
    }

    // 030c-1-F1 on A3's road: the read after a switch-on saw the PC still off, as asked; a look then signed in anew
    // (T14), so the next read asks which PC answers first, and that comes back after the wait's end. No read follows
    // (A3), and what the read before saw is no word on the PC by then: it may have been done, never "it was not carried
    // out". Ordered by the stand-in's gate and the driver's own clock, not by windows of real time that a slow first
    // read could put the next read's turn past (1-N4).
    void whichPcAnsweredAfterTheEndLeavesNoOlderWord()
    {
        AmtByHand engine;
        engine.power = 8;
        engine.drops = {2}; // (taken, and not brought about: its first read sees it still off)
        engine.forgetsWithoutSaying = true;
        Run run;
        Clock clock;
        AmtDevice::Times times = clock.on(quick());
        times.confirmWithinMs = 60'000; // (its end, as real time, past this test's: passed on the driver's clock below)
        times.confirmEveryMs = 3000;    // (the look over before the next read's turn, as a rule: see below)
        AmtDevice::Where where{QUrl(engine.address()), u"admin"_s, false, {}, numberOf(engine.guid), u"stills"_s};
        core::AmtAsker::Pace pace = run.pace();
        pace.quietMs = 60'000; // (the asking held is waited for by its line longer than this test waits)
        const auto device = std::make_unique<AmtDevice>(std::move(where), u"secret"_s, pace, times);
        int reads = 0;
        int whichPcAsked = -1; // (counted from the look on)
        bool released = false;
        bool cameBack = false;
        engine.afterEach = [&engine, &device, &clock, &times, &reads, &whichPcAsked, &released,
                            &cameBack](const QByteArray& answered) {
            if (released && answered == "Pull CIM_ComputerSystemPackage") {
                cameBack = true;
            }
            if (whichPcAsked >= 0 && answered == "Enumerate CIM_ComputerSystemPackage") {
                // Which PC answers is asked twice from the look on, each in a turn of its own: by the look, with what
                // the PC is, and by the next read. The first goes; the second is held as it comes, the wait's end
                // passes on the driver's clock meanwhile, and it is let go of then. (The next read's, where the look
                // was over by its turn, as it is but on a machine that holds the look past one spacing of reads; the
                // look's otherwise, and the next read is answered at its turn: "may have been done" either way.)
                if (++whichPcAsked == 1) {
                    engine.troubles.insert("Enumerate CIM_ComputerSystemPackage", AmtByHand::Trouble{.stalls = true});
                } else if (whichPcAsked == 2) {
                    clock.jumped += times.confirmWithinMs;
                    QTimer::singleShot(0, &engine, [&engine, &released] {
                        released = true;
                        engine.troubles.clear();
                        engine.letGo();
                    });
                }
                return;
            }
            if (engine.powerChanges.isEmpty() || answered != "Pull CIM_AssociatedPowerManagementService" ||
                reads++ > 0) {
                return;
            }
            // The first read after the command has seen the PC still off. The same PC then forgets its nonces, and a
            // look asked now signs in anew (T14).
            AmtByHand::Lease lease;
            lease.realm = engine.realm;
            lease.guid = engine.guid;
            engine.takeTheAddress(lease);
            whichPcAsked = 0;
            device->look();
        };
        const base::Result<core::Done> came = pressed(*device, u"power_on"_s);
        const bool answeredFirst = cameBack;
        engine.afterEach = nullptr;
        QCOMPARE(engine.leasesTaken, 1);
        QVERIFY2(answeredFirst,
                 qPrintable(u"which PC answers did not come back before the press was answered (%1)"_s.arg(
                     QString::fromStdString(codeOf(came)))));
        QCOMPARE(codeOf(came), std::string("timeout"));
        QVERIFY(AmtDevice::mayHaveBeenDone(came.error()));
        QCOMPARE(changesAsked(engine), QList<int>{2});
    }
};

QTEST_GUILESS_MAIN(TestAmtDevice)
#include "test_amt_device.moc"
