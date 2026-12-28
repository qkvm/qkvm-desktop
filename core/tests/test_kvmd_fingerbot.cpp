#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>

#include <qkvm/core/board_holds.h>
#include <qkvm/core/kvmd_answers.h>
#include <qkvm/core/kvmd_device.h>
#include <qkvm/core/sign_in_pacing.h>

#include "holds_clock.h"
#include "made_up_kvm.h"
#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::BoardHolds;
using core::KvmdDevice;
using core::testing::Answered;
using core::testing::good;
using core::testing::HoldsClock;
using core::testing::MadeUpKvm;
using core::testing::oneLineAWaking;
using core::testing::refusal;
using core::testing::Waited;

// A GL.iNet Fingerbot paired with a Comet (the web app's guide for clients, and the web's tests test_a_fingerbot.py):
// pressed only where the KVM said one is paired, on the line held anyway or on one opened before the press, never for
// nothing; its presses one at a time, held by the same hold as the KVM's power board, a press of either holding the
// other, also for a driver made anew; its battery asked once an hour, and low said. Against a made-up KVM.
class TestKvmdFingerbot : public QObject {
    Q_OBJECT

private:
    static KvmdDevice::Pace quick(std::shared_ptr<BoardHolds> boards = std::make_shared<BoardHolds>())
    {
        KvmdDevice::Pace pace;
        pace.connectWithinMs = 1500;
        pace.quietMs = 1500;
        pace.transferMs = 1500;
        pace.holdMs = 400;
        pace.longestHoldMs = 1600;
        pace.refusedHoldMs = 1200;
        pace.signInRetryMs = 800;
        pace.freshMs = 200;
        pace.firstContactMs = 400;
        pace.patienceMs = 400;
        pace.restAfterMs = 900;
        pace.pressHeldMs = 250;
        pace.longPressHeldMs = 700;
        pace.boardAnswerMs = 1200;
        pace.seenWithinMs = 1500;
        pace.seenEveryMs = 100;
        // (A Fingerbot's own, as short as a test can tell them apart.)
        pace.fingerbotPressMs = 150;
        pace.fingerbotLongPressMs = 400;
        pace.fingerbotAnswerMs = 900;
        pace.fingerbotBackMs = 200;
        pace.fingerbotAskWithinMs = 700;
        pace.fingerbotAskAgainMs = 1500;
        pace.batteryEveryMs = 60'000;
        pace.batteryRetryMs = 1500;
        pace.batteryWaitMs = 600;
        pace.pacing = std::make_shared<core::SignInPacing>();
        pace.boards = std::move(boards);
        return pace;
    }

    static base::Result<core::Done> doneBy(KvmdDevice& device, const QString& kind)
    {
        std::optional<base::Result<core::Done>> answer;
        device.act(core::Action::plain(kind), [&](base::Result<core::Done> came) { answer = std::move(came); });
        if (!QTest::qWaitFor([&] { return answer.has_value(); }, 20000)) {
            return base::Error{"never", "The call was never answered."};
        }
        return *answer;
    }
    // The same, and the holds' clock stopped as the answer comes: in the same breath as the driver takes the hold that
    // a press with no clear answer leaves (kvmd_fingerbot.cpp's clickTheFingerbot holds the buttons, then answers), so
    // that the case looks at that hold from the moment it began, as late as it likes.
    static base::Result<core::Done> doneBy(KvmdDevice& device, const QString& kind, HoldsClock& clock)
    {
        std::optional<base::Result<core::Done>> answer;
        device.act(core::Action::plain(kind), [&](base::Result<core::Done> came) {
            clock.stop();
            answer = std::move(came);
        });
        if (!QTest::qWaitFor([&] { return answer.has_value(); }, 20000)) {
            return base::Error{"never", "The call was never answered."};
        }
        return *answer;
    }
    static core::Status lookedAt(KvmdDevice& device)
    {
        QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        if (!over.wait(20000)) {
            core::Status never;
            never.state = u"the look never ended"_s;
            return never;
        }
        return device.status();
    }
    // The driver holds the KVM's line for events, as it does while somebody watches its picture, and that line is the
    // driver's own and in (made_up_kvm.h's heldAwake: asked once, the failing cases' first picture was answered
    // "Connecting to the KVM" by its patience on the loaded build box, nothing woke the video, and no line came). What
    // was seen is said where it is not. With how many of its pictures may have begun a line (oneLineAWaking).
    static Waited heldAwake(KvmdDevice& device, MadeUpKvm& kvm)
    {
        const Waited held = core::testing::heldAwake(device, kvm, quick().connectWithinMs);
        if (!held) {
            qWarning("%s", qPrintable(held.why()));
        }
        return held;
    }
    // What a Comet says on a line to its events of a Fingerbot paired with it, or of none.
    static QString fingerbotEvent(bool exists)
    {
        return QString::fromUtf8(QJsonDocument(QJsonObject{{u"event_type"_s, u"fingerbot"_s},
                                                           {u"event"_s, QJsonObject{{u"exist"_s, exists}}}})
                                     .toJson(QJsonDocument::Compact));
    }
    static std::string code(const base::Result<core::Done>& done)
    {
        return done ? std::string("(ok)") : done.error().code;
    }
    static std::string said(const base::Result<core::Done>& done)
    {
        return done ? std::string("(ok)") : done.error().message;
    }
    static bool says(const base::Result<core::Done>& done, const char* part)
    {
        return !done && done.error().message.find(part) != std::string::npos;
    }
    static int clicks(const MadeUpKvm& kvm) { return kvm.asked("/api/fingerbot/click"); }
    // A KVM with a Fingerbot, which says so on every line to its events.
    static void paired(MadeUpKvm& kvm)
    {
        kvm.fingerbot = true;
        kvm.stand->live.greeting = {fingerbotEvent(true)};
    }
    static Waited heardPaired(KvmdDevice& device, MadeUpKvm& kvm)
    {
        Waited held = heldAwake(device, kvm);
        if (held && !QTest::qWaitFor([&] { return device.status().fingerbot.has_value(); }, 5000)) {
            held.came = false;
            held.seen = u"held awake, and nothing said of its Fingerbot within 5 s"_s;
        }
        return held;
    }

private slots:
    void initTestCase()
    {
        // (Windows' own TLS is chosen before anything else touches TLS.)
        const KvmdDevice first(KvmdDevice::Where{}, QString());
    }

    void whatTheCometSaysOfItsFingerbotIsRead()
    {
        // `{"exist": true}` and `{"exist": false}` in a `fingerbot` event; anything else says neither (kvm.py
        // fingerbot_heard). A battery above a hundred is a full one; what is no number of 0 to 255 is none.
        QCOMPARE(core::kvmd::fingerbotHeard(fingerbotEvent(true).toUtf8()), std::optional<bool>(true));
        QCOMPARE(core::kvmd::fingerbotHeard(fingerbotEvent(false).toUtf8()), std::optional<bool>(false));
        const auto event = [](const QString& kind, const QJsonValue& exists, qsizetype more = 0) {
            QJsonObject word{{u"event_type"_s, kind}, {u"event"_s, QJsonObject{{u"exist"_s, exists}}}};
            if (more > 0) {
                word.insert(u"more"_s, QString(more, u'x'));
            }
            return QJsonDocument(word).toJson(QJsonDocument::Compact);
        };
        QCOMPARE(core::kvmd::fingerbotHeard(event(u"fingerbot"_s, u"yes"_s)), std::optional<bool>());
        QCOMPARE(core::kvmd::fingerbotHeard(event(u"atx"_s, true)), std::optional<bool>());
        QCOMPARE(core::kvmd::fingerbotHeard(event(u"fingerbot"_s, true, 5000)), std::optional<bool>());
        QCOMPARE(core::kvmd::fingerbotHeard(event(u"fingerbot"_s, true, 100)), std::optional<bool>(true));
        QCOMPARE(core::kvmd::batterySaid({{u"battery"_s, 101}}), std::optional<int>(100));
        QCOMPARE(core::kvmd::batterySaid({{u"battery"_s, 12.4}}), std::optional<int>(12));
        QCOMPARE(core::kvmd::batterySaid({{u"battery"_s, 256}}), std::optional<int>());
        QCOMPARE(core::kvmd::batterySaid({{u"battery"_s, -1}}), std::optional<int>());
        QCOMPARE(core::kvmd::batterySaid({{u"battery"_s, u"12"_s}}), std::optional<int>());
    }

    void aHoldSaysWhoseItIs()
    {
        // One hold for the machine's power buttons, which says whose press holds it: the words of a refusal name it.
        qint64 clock = 1000;
        BoardHolds holds(BoardHolds::mostKept, [&clock] { return clock; });
        const BoardHolds::Of kvm{QUrl(u"http://127.0.0.1:1"_s), {}};
        QCOMPARE(holds.heldBy(kvm), BoardHolds::By::board);
        const quint64 press = holds.out(kvm, 5000, BoardHolds::By::fingerbot);
        QCOMPARE(holds.heldBy(kvm), BoardHolds::By::fingerbot);
        holds.pressed(kvm, press, 1000, BoardHolds::By::fingerbot);
        QCOMPARE(holds.heldBy(kvm), BoardHolds::By::fingerbot);
        // A board's doubt that holds it longer is the board's.
        holds.mayBePressing(kvm, 9000);
        QCOMPARE(holds.heldBy(kvm), BoardHolds::By::board);
        QVERIFY(holds.unclear(kvm));
        // A Fingerbot's click that is refused gives back what held it before: the board's.
        const quint64 refused = holds.out(kvm, 20'000, BoardHolds::By::fingerbot);
        QCOMPARE(holds.heldBy(kvm), BoardHolds::By::fingerbot);
        holds.notPressed(kvm, refused);
        QCOMPARE(holds.heldBy(kvm), BoardHolds::By::board);
        clock += 10'000;
        QCOMPARE(holds.heldMs(kvm), 0);
        QCOMPARE(holds.heldBy(kvm), BoardHolds::By::board);
        // What the KVM said of its Fingerbot, kept by the same keys: found by its certificate at another address.
        const BoardHolds::Of known{QUrl(u"https://127.0.0.1:2"_s), "certificate"_ba};
        BoardHolds::Fingerbot said;
        said.paired = true;
        holds.keepFingerbot(known, said);
        QCOMPARE(holds.fingerbot({QUrl(u"https://127.0.0.1:3"_s), "certificate"_ba}).paired, std::optional<bool>(true));
        QCOMPARE(holds.fingerbot({QUrl(u"https://127.0.0.1:3"_s), {}}).paired, std::optional<bool>());
    }

    // 4-F3 of the outside security review of 0.3.0: what a KVM said of its Fingerbot is that KVM's. Another found by
    // the same hold (another certificate at its address, or a card known by none there) is told nothing of it; and
    // where the holds of two KVMs become one, neither's word is joined to the other's.
    void aFingerbotWordIsTheKvmsThatSaidIt()
    {
        qint64 clock = 1000;
        BoardHolds holds(BoardHolds::mostKept, [&clock] { return clock; });
        const QUrl here(u"https://127.0.0.1:2"_s);
        const BoardHolds::Of known{here, "certificate"_ba};
        BoardHolds::Fingerbot said;
        said.paired = true;
        said.saidAt = 2000;
        said.battery = 80;
        said.batteryAskedAt = 2000;
        holds.keepFingerbot(known, said);
        QCOMPARE(holds.fingerbot(known), said);
        QCOMPARE(holds.fingerbot({QUrl(u"https://127.0.0.1:3"_s), "certificate"_ba}), said);
        QCOMPARE(holds.fingerbot({here, "another"_ba}), BoardHolds::Fingerbot{});
        QCOMPARE(holds.fingerbot({here, {}}), BoardHolds::Fingerbot{});
        const BoardHolds::Of plain{QUrl(u"http://127.0.0.1:4"_s), {}};
        holds.keepFingerbot(plain, said);
        QCOMPARE(holds.fingerbot(plain), said);
        // (A KVM known by a certificate of its own at that address is another; one known by the first one's is the
        // first, wherever it is.)
        QCOMPARE(holds.fingerbot({QUrl(u"http://127.0.0.1:4"_s), "third"_ba}), BoardHolds::Fingerbot{});
        // Another KVM with a word of its own, shown at the first one's address: the holds become one, and it keeps its
        // own word, nothing of the first's joined to it (whose word goes: its driver hears it again on its line).
        const BoardHolds::Of other{QUrl(u"https://127.0.0.1:5"_s), "another"_ba};
        BoardHolds::Fingerbot its;
        its.paired = false;
        its.saidAt = 1000;
        its.battery = 20;
        its.batteryAskedAt = 1000;
        holds.keepFingerbot(other, its);
        static_cast<void>(holds.reserve({here, "another"_ba}));
        QCOMPARE(holds.fingerbot({here, "another"_ba}), its);
        QCOMPARE(holds.fingerbot(other), its);
        QCOMPARE(holds.fingerbot(known), BoardHolds::Fingerbot{});
        // One with no word of its own, shown there: the holds become one, it is told nothing, and the first's word
        // stays the first's.
        BoardHolds second(BoardHolds::mostKept, [&clock] { return clock; });
        second.keepFingerbot(known, said);
        static_cast<void>(second.reserve({QUrl(u"https://127.0.0.1:6"_s), "third"_ba}));
        static_cast<void>(second.reserve({here, "third"_ba}));
        QCOMPARE(second.fingerbot({here, "third"_ba}), BoardHolds::Fingerbot{});
        QCOMPARE(second.fingerbot(known), said);
    }

    void aFingerbotIsHeardOnTheLineHeldAnywayAndKeptForADriverMadeAnew()
    {
        // The Comet says it only on a line to its events: the one held while its picture is watched. No line is
        // opened for it. What it said stays when that line ends, and for a driver made anew (an edit).
        MadeUpKvm kvm;
        paired(kvm);
        const auto boards = std::make_shared<BoardHolds>();
        KvmdDevice device(kvm.where(), u"secret"_s, quick(boards));
        QVERIFY(lookedAt(device).fingerbot == std::nullopt);
        const Waited woken = heardPaired(device, kvm);
        QVERIFY2(woken, qPrintable(woken.why()));
        // One line for the waking (made_up_kvm.h's oneLineAWaking: one more for each picture asked again that may
        // have begun one), and none after it.
        const int lines = kvm.stand->live.lines;
        const QString one = oneLineAWaking(lines, woken.wakings);
        QVERIFY2(one.isEmpty(), qPrintable(one));
        QVERIFY(kvm.stand->live.paths.constFirst().contains("stream=1"));
        // Its battery, asked by a look, once: a full one.
        static_cast<void>(lookedAt(device));
        QTRY_COMPARE_WITH_TIMEOUT(device.status().fingerbot.value_or(core::Fingerbot{}).battery,
                                  std::optional<int>(100), 5000);
        QVERIFY(!device.status().fingerbot.value_or(core::Fingerbot{0, true}).low);
        static_cast<void>(lookedAt(device));
        QTest::qWait(1600);
        static_cast<void>(lookedAt(device));
        QCOMPARE(kvm.asked("/api/fingerbot/battery"), 1);
        KvmdDevice anew(kvm.where(), u"secret"_s, quick(boards));
        QVERIFY(anew.status().fingerbot.has_value());
        QCOMPARE(anew.status().fingerbot.value_or(core::Fingerbot{}).battery, std::optional<int>(100));
        static_cast<void>(lookedAt(anew));
        QCOMPARE(kvm.asked("/api/fingerbot/battery"), 1);
        QCOMPARE(kvm.stand->live.lines, lines);
    }

    void aLowBatteryIsSaidAndOneUnansweredIsAskedAgainLater()
    {
        MadeUpKvm kvm;
        paired(kvm);
        kvm.battery = 12;
        kvm.first["/api/fingerbot/battery"] = {Answered{503, "{}"}};
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QVERIFY(heardPaired(device, kvm));
        static_cast<void>(lookedAt(device));
        QTRY_COMPARE_WITH_TIMEOUT(kvm.asked("/api/fingerbot/battery"), 1, 5000);
        // Not at every look after one that went unanswered: after a retry's time.
        QTest::qWait(300);
        static_cast<void>(lookedAt(device));
        QTest::qWait(200);
        QCOMPARE(kvm.asked("/api/fingerbot/battery"), 1);
        QVERIFY(!device.status().fingerbot.value_or(core::Fingerbot{0, false}).battery.has_value());
        QTest::qWait(1500);
        static_cast<void>(lookedAt(device));
        QTRY_COMPARE_WITH_TIMEOUT(device.status().fingerbot.value_or(core::Fingerbot{}).battery, std::optional<int>(12),
                                  5000);
        QVERIFY(device.status().fingerbot.value_or(core::Fingerbot{}).low);
    }

    void aPressGoesOnceAndIsAnsweredAfterItsTimeAndTheArms()
    {
        // The Comet answers once the Fingerbot took the press: the machine is held for the press's own time after
        // that, and the arm's way back. Firmly, as the Comet's own page presses by default.
        MadeUpKvm kvm;
        paired(kvm);
        kvm.atx = true;
        // (The holds by a clock of the case's own, stopped before the press: the press's hold of 350 ms, taken at the
        // Comet's yes, stands until the case lets the clock go on. A poll of a hold that ran out by the program's own
        // time missed it on the loaded gate, K3.)
        const auto clock = std::make_shared<HoldsClock>();
        const auto boards = HoldsClock::holdsBy(clock);
        KvmdDevice device(kvm.where(), u"secret"_s, quick(boards));
        const Waited woken = heardPaired(device, kvm);
        QVERIFY2(woken, qPrintable(woken.why()));
        // (One line for the waking, made_up_kvm.h's oneLineAWaking; and the presses open none.)
        const int lines = kvm.stand->live.lines;
        const QString one = oneLineAWaking(lines, woken.wakings);
        QVERIFY2(one.isEmpty(), qPrintable(one));
        clock->stop();
        const qint64 pressedAt = clock->now();
        std::optional<base::Result<core::Done>> first;
        qint64 answeredAt = 0;
        device.act(core::Action::plain(u"fingerbot_power"_s), [&](const base::Result<core::Done>& came) {
            answeredAt = clock->now();
            first = came;
        });
        QTRY_COMPARE_WITH_TIMEOUT(clicks(kvm), 1, 5000);
        // (Once the Comet's yes is in: the press holds the buttons for its time, and that is no doubt.)
        const BoardHolds::Of of{kvm.address(), {}};
        QTRY_VERIFY_WITH_TIMEOUT(boards->heldMs(of) > 0 && !boards->unclear(of), 5000);
        // Meanwhile: the same driver's second press, and a board's press of a driver made anew; and the first is not
        // answered.
        const base::Result<core::Done> second = doneBy(device, u"fingerbot_power"_s);
        QCOMPARE(code(second), std::string("busy"));
        KvmdDevice anew(kvm.where(), u"secret"_s, quick(boards));
        const base::Result<core::Done> board = doneBy(anew, u"atx_power"_s);
        QVERIFY2(says(board, "Its Fingerbot is still holding the power button"), said(board).c_str());
        QVERIFY(!first.has_value());
        clock->go();
        QTRY_VERIFY_WITH_TIMEOUT(first.has_value(), 5000);
        QVERIFY2(first.value_or(base::Error{"never", ""}).ok(), said(first.value_or(base::Error{"never", ""})).c_str());
        // (Answered no sooner than the press's 150 ms and the arm's 200 from the yes, by the holds' clock.)
        QVERIFY2(answeredAt - pressedAt >= 350, std::to_string(answeredAt - pressedAt).c_str());
        QCOMPARE(kvm.did.count("fingerbot 150 2"_ba), 1);
        QCOMPARE(kvm.asked("/api/atx/click"), 0);
        // Held: eight seconds in life, here 400 ms, and the arm.
        QElapsedTimer took;
        took.start();
        const base::Result<core::Done> held = doneBy(device, u"fingerbot_power_long"_s);
        QVERIFY2(held.ok(), said(held).c_str());
        QVERIFY2(took.elapsed() >= 600, std::to_string(took.elapsed()).c_str());
        QCOMPARE(kvm.did.count("fingerbot 400 2"_ba), 1);
        QCOMPARE(kvm.stand->live.lines, lines);
    }

    // Over HTTPS, a Comet slow to answer, with as many of its questions out as Qt has lines to it: the press waited in
    // Qt until one of them was answered, and went then, however late (the last reading of 0.6.1, M1: as a press of its
    // board). It goes on a line of its own.
    void aPressWaitsBehindNoneOfTheOtherQuestionsToItsComet()
    {
        const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
        const core::testing::Tls first{folder + u"first.crt"_s, folder + u"first.key"_s};
        MadeUpKvm kvm(first);
        kvm.stand->keepsLines = true;
        paired(kvm);
        KvmdDevice::Where where = kvm.where();
        where.knownByCertificate = true;
        where.certificate =
            core::testing::StandIn::certificateIn(first.certificateFile).digest(QCryptographicHash::Sha256);
        KvmdDevice::Pace pace = quick();
        // (No answer held here is given up on while the case lasts.)
        pace.connectWithinMs = 60'000;
        pace.quietMs = 60'000;
        pace.transferMs = 60'000;
        pace.fingerbotAnswerMs = 60'000;
        pace.fingerbotAskWithinMs = 30'000;
        KvmdDevice device(where, kvm.password, pace);
        static_cast<void>(lookedAt(device));
        const auto held = std::make_shared<std::atomic<bool>>(true);
        qsizetype out = 0;
        kvm.whenAsked = [&](const QByteArray& asked, Answered& said) {
            if (asked == "/api/wol/list") {
                said.held = held;
                ++out;
            }
        };
        // (Which computers it wakes, asked eight times over: six are out, and two wait in Qt behind them.)
        for (int time = 0; time < 8; ++time) {
            device.askWakeTargets([](const base::Result<QList<core::WakeTarget>>& /*computers*/) {});
        }
        QTRY_COMPARE_WITH_TIMEOUT(out, 6, 30'000);
        std::optional<base::Result<core::Done>> answer;
        device.act(core::Action::plain(u"fingerbot_power"_s),
                   [&answer](const base::Result<core::Done>& came) { answer = came; });
        const bool came = QTest::qWaitFor([&kvm] { return clicks(kvm) == 1; }, 10'000);
        held->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(answer.has_value(), 60'000);
        QVERIFY2(came, code(answer.value_or(base::Error{"never", ""})).c_str());
        QCOMPARE(code(answer.value_or(base::Error{"never", ""})), std::string("(ok)"));
    }

    void aPressWithNoClearAnswerHoldsBothButtonsForAnyDriver()
    {
        // The Comet's 5xx after the Fingerbot may have been told: it may have pressed. Nothing more goes to either
        // button of the machine for as long as a press taken then can last, whoever sends it.
        MadeUpKvm kvm;
        paired(kvm);
        kvm.atx = true;
        Answered gateway{502, "<html>Bad Gateway</html>"};
        gateway.afterMs = 500;
        kvm.first["/api/fingerbot/click"] = {gateway};
        // (By the holds' own clock, stopped as the answer came: the looks below, in a window of 350 ms before the
        // hold's end, measured from after the call returned, were K2's shape.)
        const auto clock = std::make_shared<HoldsClock>();
        const auto boards = HoldsClock::holdsBy(clock);
        // (The answer has twenty seconds: with 900 + 150 ms a PC that stood still for half a second, as the gate's did,
        // saw the answer and its limit at once, and a press not answered in time is the case after this one. By a clock
        // that is set on by hand a long hold costs no time.)
        KvmdDevice::Pace pace = quick(boards);
        pace.fingerbotAnswerMs = 20'000;
        const qint64 held = qint64{pace.fingerbotAnswerMs} + pace.fingerbotPressMs + pace.fingerbotBackMs;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QVERIFY(heardPaired(device, kvm));
        const base::Result<core::Done> first = doneBy(device, u"fingerbot_power"_s, *clock);
        const qint64 answeredAt = clock->now();
        QCOMPARE(code(first), std::string("action_unknown"));
        QVERIFY(KvmdDevice::mayHaveBeenDone(first.error()));
        // (Past the hold that began as the click went out, which ends some 500 ms before the answer's own.)
        clock->stopAt(answeredAt + held - 350);
        const base::Result<core::Done> again = doneBy(device, u"fingerbot_power"_s);
        QVERIFY2(says(again, "The Fingerbot may still be pressing"), said(again).c_str());
        KvmdDevice anew(kvm.where(), u"secret"_s, pace);
        const base::Result<core::Done> board = doneBy(anew, u"atx_power"_s);
        QVERIFY2(says(board, "Its Fingerbot may still be pressing the power button"), said(board).c_str());
        const base::Result<core::Done> bot = doneBy(anew, u"fingerbot_power"_s);
        QCOMPARE(code(bot), std::string("busy"));
        QCOMPARE(clicks(kvm), 1);
        QCOMPARE(kvm.asked("/api/atx/click"), 0);
        // A battery question is not asked meanwhile either (a look would ask it now, the first since one was heard).
        QCOMPARE(kvm.asked("/api/fingerbot/battery"), 0);
        static_cast<void>(lookedAt(device));
        QTest::qWait(100);
        QCOMPARE(kvm.asked("/api/fingerbot/battery"), 0);
        // Once that time is over (the answer's, the press's and the arm's, from the answer), a press goes.
        clock->stopAt(answeredAt + held);
        clock->go();
        QVERIFY2(doneBy(anew, u"fingerbot_power"_s).ok(), "after the hold");
        QCOMPARE(clicks(kvm), 2);
    }

    void aPressNotAnsweredInTimeMayHavePressed()
    {
        MadeUpKvm kvm;
        paired(kvm);
        Answered late = good({{u"result"_s, u"success"_s}});
        late.afterMs = 1400; // beyond the 900 + 150 ms it is given
        kvm.first["/api/fingerbot/click"] = {late};
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QVERIFY(heardPaired(device, kvm));
        const base::Result<core::Done> first = doneBy(device, u"fingerbot_power"_s);
        QCOMPARE(code(first), std::string("timeout"));
        QVERIFY2(says(first, "did not say whether its Fingerbot pressed"), said(first).c_str());
        // (Past the hold that began as the click went out.)
        QTest::qWait(400);
        QCOMPARE(code(doneBy(device, u"fingerbot_power"_s)), std::string("busy"));
        QCOMPARE(clicks(kvm), 1);
    }

    void aBoardPressWithNoClearAnswerHoldsTheFingerbot()
    {
        MadeUpKvm kvm;
        paired(kvm);
        kvm.atx = true;
        kvm.first["/api/atx/click"] = {Answered{502, "<html>Bad Gateway</html>"}};
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QVERIFY(heardPaired(device, kvm));
        QCOMPARE(code(doneBy(device, u"atx_power"_s)), std::string("action_unknown"));
        const base::Result<core::Done> bot = doneBy(device, u"fingerbot_power"_s);
        QVERIFY2(says(bot, "Its power board may still be pressing a button"), said(bot).c_str());
        QCOMPARE(clicks(kvm), 0);
    }

    void aNoFromTheCometIsANoAndHoldsNothing()
    {
        // Only a 4xx is a no ("Press Failed" on the Comet's own page): nothing was pressed, and nothing is held.
        MadeUpKvm kvm;
        paired(kvm);
        kvm.first["/api/fingerbot/click"] = {refusal(400, u"BadRequestError"_s, u"Failed to click"_s)};
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QVERIFY(heardPaired(device, kvm));
        const base::Result<core::Done> first = doneBy(device, u"fingerbot_power"_s);
        QCOMPARE(code(first), std::string("action_failed"));
        QVERIFY2(says(first, R"(The Fingerbot did not press: the KVM said "Failed to click")"), said(first).c_str());
        QVERIFY(!KvmdDevice::mayHaveBeenDone(first.error()));
        QVERIFY(doneBy(device, u"fingerbot_power"_s).ok());
        QCOMPARE(clicks(kvm), 2);
    }

    void aYesOfAnotherShapeIsNoYes()
    {
        MadeUpKvm kvm;
        paired(kvm);
        kvm.first["/api/fingerbot/click"] = {good({{u"result"_s, u"pending"_s}})};
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QVERIFY(heardPaired(device, kvm));
        QCOMPARE(code(doneBy(device, u"fingerbot_power"_s)), std::string("action_unknown"));
        QCOMPARE(code(doneBy(device, u"fingerbot_power"_s)), std::string("busy"));
        QCOMPARE(clicks(kvm), 1);
    }

    void whereItHasNotSaidALineIsOpenedBeforeThePress()
    {
        // Nobody watched its picture: a line to its events is opened before the press (stream=0, no video), and its
        // word waited for. The press goes to the machine anyway.
        MadeUpKvm kvm;
        paired(kvm);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        static_cast<void>(lookedAt(device));
        QCOMPARE(kvm.stand->live.lines, 0);
        const base::Result<core::Done> pressed = doneBy(device, u"fingerbot_power"_s);
        QVERIFY2(pressed.ok(), said(pressed).c_str());
        QCOMPARE(kvm.stand->live.lines, 1);
        QVERIFY(kvm.stand->live.paths.constFirst().contains("stream=0"));
        QCOMPARE(clicks(kvm), 1);
        // (Asked, it is known: the next press opens none.)
        QTRY_VERIFY_WITH_TIMEOUT(!kvm.stand->live.isConnected(), 5000);
        QVERIFY(doneBy(device, u"fingerbot_power"_s).ok());
        QCOMPARE(kvm.stand->live.lines, 1);
    }

    void whereItSaidNothingAPressIsRefusedWithNoLineForAWhile()
    {
        MadeUpKvm kvm;
        kvm.fingerbot = true; // (and says nothing of it)
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        static_cast<void>(lookedAt(device));
        const base::Result<core::Done> first = doneBy(device, u"fingerbot_power"_s);
        QCOMPARE(code(first), std::string("action_failed"));
        QVERIFY2(says(first, "did not say whether a Fingerbot is paired with it"), said(first).c_str());
        QCOMPARE(kvm.stand->live.lines, 1);
        const base::Result<core::Done> second = doneBy(device, u"fingerbot_power"_s);
        QVERIFY2(says(second, "It is asked again in"), said(second).c_str());
        QCOMPARE(kvm.stand->live.lines, 1);
        QCOMPARE(clicks(kvm), 0);
        // After a while, asked again.
        QTest::qWait(1600);
        kvm.stand->live.greeting = {fingerbotEvent(true)};
        QVERIFY(doneBy(device, u"fingerbot_power"_s).ok());
        QCOMPARE(kvm.stand->live.lines, 2);
    }

    void whereItSaidNoneAPressIsRefusedWithNoLine()
    {
        MadeUpKvm kvm;
        kvm.stand->live.greeting = {fingerbotEvent(false)};
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        static_cast<void>(lookedAt(device));
        const base::Result<core::Done> first = doneBy(device, u"fingerbot_power"_s);
        QCOMPARE(code(first), std::string("invalid"));
        QVERIFY2(says(first, "No Fingerbot is paired with this KVM"), said(first).c_str());
        QCOMPARE(code(doneBy(device, u"fingerbot_power"_s)), std::string("invalid"));
        QCOMPARE(kvm.stand->live.lines, 1);
        QVERIFY(device.status().fingerbot == std::nullopt);
        QCOMPARE(clicks(kvm), 0);
    }

    void aStockKvmdIsAskedNothingOfAFingerbot()
    {
        MadeUpKvm kvm;
        kvm.glinet = false;
        kvm.fingerbot = true;
        kvm.stand->live.greeting = {fingerbotEvent(true)};
        const auto boards = std::make_shared<BoardHolds>();
        BoardHolds::Fingerbot before;
        before.paired = true; // (what was said at its address before it was stock kvmd)
        before.saidAt = boards->nowMs();
        boards->keepFingerbot({kvm.address(), {}}, before);
        KvmdDevice device(kvm.where(), u"secret"_s, quick(boards));
        static_cast<void>(lookedAt(device));
        const base::Result<core::Done> first = doneBy(device, u"fingerbot_power"_s);
        QCOMPARE(code(first), std::string("invalid"));
        QCOMPARE(kvm.stand->live.lines, 0);
        QCOMPARE(clicks(kvm), 0);
        QVERIFY(device.status().fingerbot == std::nullopt);
    }

    void aBatteryQuestionUnderWayIsLetFinishBeforeAPress()
    {
        // The Comet talks to its Fingerbot one request at a time: a press sent while another was being taken failed.
        MadeUpKvm kvm;
        paired(kvm);
        // (The battery's answer held by the test until the press has been seen to wait, and waited for long enough:
        // one 400 ms late left some 200 beside the steps below, less than a stall gate int030m saw.)
        Answered slow = good({{u"battery"_s, 80}});
        slow.held = std::make_shared<std::atomic<bool>>(true);
        kvm.first["/api/fingerbot/battery"] = {slow};
        KvmdDevice::Pace pace = quick();
        pace.batteryWaitMs = 4000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QVERIFY(heardPaired(device, kvm));
        static_cast<void>(lookedAt(device));
        QTRY_COMPARE_WITH_TIMEOUT(kvm.asked("/api/fingerbot/battery"), 1, 5000);
        std::optional<base::Result<core::Done>> pressed;
        device.act(core::Action::plain(u"fingerbot_power"_s),
                   [&](const base::Result<core::Done>& came) { pressed = came; });
        QTest::qWait(200);
        QCOMPARE(clicks(kvm), 0);
        const base::Result<core::Done> meanwhile = doneBy(device, u"fingerbot_power"_s);
        QVERIFY2(says(meanwhile, "The Fingerbot is pressing the power button at this moment"), said(meanwhile).c_str());
        QCOMPARE(clicks(kvm), 0);
        QVERIFY(!pressed.has_value());
        slow.held->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(pressed.has_value(), 5000);
        QVERIFY2(pressed.value_or(base::Error{"never", ""}).ok(),
                 said(pressed.value_or(base::Error{"never", ""})).c_str());
        QCOMPARE(clicks(kvm), 1);
        QCOMPARE(device.status().fingerbot.value_or(core::Fingerbot{}).battery, std::optional<int>(80));
    }

    void aFingerbotsPressHoldsTheButtonsFromItsLookToItsClick()
    {
        // As a board's press holds its board from its look to its click (the merged review's LOW 9): while the first
        // driver's Fingerbot press waits for a battery question under way, another driver of the same KVM finds the
        // machine's buttons held, for its board's press and its Fingerbot's alike, said as a press of the Fingerbot's.
        MadeUpKvm kvm;
        paired(kvm);
        kvm.atx = true;
        // (The battery's answer held by the test until the other driver has been refused, and waited for long enough:
        // one 500 ms late left some 350 beside the steps below, less than a stall gate int030m saw.)
        Answered slow = good({{u"battery"_s, 80}});
        slow.held = std::make_shared<std::atomic<bool>>(true);
        kvm.first["/api/fingerbot/battery"] = {slow};
        const auto boards = std::make_shared<BoardHolds>();
        KvmdDevice::Pace pace = quick(boards);
        pace.batteryWaitMs = 4000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QVERIFY(heardPaired(device, kvm));
        static_cast<void>(lookedAt(device));
        QTRY_COMPARE_WITH_TIMEOUT(kvm.asked("/api/fingerbot/battery"), 1, 5000);
        std::optional<base::Result<core::Done>> pressed;
        device.act(core::Action::plain(u"fingerbot_power"_s),
                   [&](const base::Result<core::Done>& came) { pressed = came; });
        KvmdDevice other(kvm.where(), u"secret"_s, quick(boards));
        const base::Result<core::Done> board = doneBy(other, u"atx_power"_s);
        QVERIFY2(says(board, "Its Fingerbot is pressing the power button at this moment"), said(board).c_str());
        const base::Result<core::Done> bot = doneBy(other, u"fingerbot_power"_s);
        QVERIFY2(says(bot, "The Fingerbot is pressing the power button at this moment"), said(bot).c_str());
        QCOMPARE(clicks(kvm), 0);
        slow.held->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(pressed.has_value(), 5000);
        QVERIFY2(pressed.value_or(base::Error{"never", ""}).ok(),
                 said(pressed.value_or(base::Error{"never", ""})).c_str());
        QCOMPARE(clicks(kvm), 1);
        QCOMPARE(kvm.asked("/api/atx/click"), 0);
    }

    void aBoardsPressHoldsTheFingerbotFromItsLook()
    {
        // The other way round: while the first driver's board press asks its board (slowly), another driver's Fingerbot
        // press is refused as a press under way, and nothing goes to the Fingerbot.
        MadeUpKvm kvm;
        paired(kvm);
        kvm.atx = true;
        const auto boards = std::make_shared<BoardHolds>();
        // (The board's answer held by the test until the other driver has been refused, and given room past that: one
        // 500 ms late left some 400 beside the steps below, less than a stall gate int030m saw.)
        KvmdDevice::Pace pace = quick(boards);
        pace.quietMs = 4000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QVERIFY(heardPaired(device, kvm));
        Answered slow = good({{u"enabled"_s, true}, {u"busy"_s, false}, {u"power"_s, u"on"_s}});
        slow.held = std::make_shared<std::atomic<bool>>(true);
        kvm.first["/api/atx"] = {slow};
        const int looks = kvm.asked("/api/atx");
        std::optional<base::Result<core::Done>> pressed;
        device.act(core::Action::plain(u"atx_reset"_s), [&](const base::Result<core::Done>& came) { pressed = came; });
        QTRY_COMPARE_WITH_TIMEOUT(kvm.asked("/api/atx"), looks + 1, 5000);
        KvmdDevice other(kvm.where(), u"secret"_s, quick(boards));
        const base::Result<core::Done> bot = doneBy(other, u"fingerbot_power"_s);
        QVERIFY2(says(bot, "A power button of this machine is being pressed at this moment"), said(bot).c_str());
        QCOMPARE(kvm.asked("/api/atx/click"), 0);
        slow.held->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(pressed.has_value(), 5000);
        QCOMPARE(clicks(kvm), 0);
        QCOMPARE(kvm.asked("/api/atx/click"), 1);
    }

    void aDriverLetGoOfWhileItsPressIsOutHoldsTheButtons()
    {
        // The Comet goes on with a press whose asker gave up: an edit of the card while it is out holds the machine's
        // buttons for the driver made anew.
        MadeUpKvm kvm;
        paired(kvm);
        Answered slow = good({{u"result"_s, u"success"_s}});
        slow.afterMs = 15'000; // (within the twenty seconds it is given: its driver is let go of long before)
        kvm.first["/api/fingerbot/click"] = {slow};
        // (By the holds' own clock, stopped once the click is out and set on by hand: a driver let go of 800 ms into
        // the click, and its hold looked at just past the click's own, however late a loaded PC runs the steps between.
        // By the program's time they had some 200 ms beside them.)
        const auto clock = std::make_shared<HoldsClock>();
        const auto boards = HoldsClock::holdsBy(clock);
        KvmdDevice::Pace pace = quick(boards);
        pace.fingerbotAnswerMs = 20'000;
        const qint64 held = qint64{pace.fingerbotAnswerMs} + pace.fingerbotPressMs + pace.fingerbotBackMs;
        auto device = std::make_unique<KvmdDevice>(kvm.where(), u"secret"_s, pace);
        QVERIFY(heardPaired(*device, kvm));
        clock->stop();
        const qint64 outAt = clock->now();
        device->act(core::Action::plain(u"fingerbot_power"_s), [](const base::Result<core::Done>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(clicks(kvm), 1, 5000);
        clock->stopAt(outAt + 800);
        device.reset();
        // (Past the hold that began as the click went out: held from when its driver was let go of.)
        clock->stopAt(outAt + held + 50);
        KvmdDevice anew(kvm.where(), u"secret"_s, pace);
        const base::Result<core::Done> bot = doneBy(anew, u"fingerbot_power"_s);
        QVERIFY2(says(bot, "The Fingerbot may still be pressing"), said(bot).c_str());
        QCOMPARE(clicks(kvm), 1);
    }

    void aPressReservesTheButtonsForAsLongAsItsRoadRuns()
    {
        // Review 4's LOW 3: the buttons are held from a press's look to its click, however long the road between takes
        // (here a sign-in the KVM answers after three seconds, far past what a click's own time and its answer's
        // would hold): another driver of the same KVM is refused as a press under way, and one press goes.
        MadeUpKvm kvm;
        paired(kvm);
        kvm.atx = true;
        const auto boards = std::make_shared<BoardHolds>();
        KvmdDevice::Pace pace = quick(boards);
        pace.fingerbotAnswerMs = 500; // (its click and its answer: 850 ms, twice that 1.7 s)
        KvmdDevice first(kvm.where(), u"secret"_s, pace);
        QVERIFY(heardPaired(first, kvm));
        // A driver made anew (a card changed) signs in before its click: slowly.
        kvm.signInAfterMs = 3000;
        KvmdDevice anew(kvm.where(), u"secret"_s, pace);
        std::optional<base::Result<core::Done>> pressed;
        anew.act(core::Action::plain(u"fingerbot_power"_s),
                 [&](const base::Result<core::Done>& came) { pressed = came; });
        QTest::qWait(2200);
        QCOMPARE(clicks(kvm), 0);
        const base::Result<core::Done> bot = doneBy(first, u"fingerbot_power"_s);
        QVERIFY2(says(bot, "The Fingerbot is pressing the power button at this moment"), said(bot).c_str());
        const base::Result<core::Done> board = doneBy(first, u"atx_power"_s);
        QVERIFY2(says(board, "Its Fingerbot is pressing the power button at this moment"), said(board).c_str());
        QTRY_VERIFY_WITH_TIMEOUT(pressed.has_value(), 10000);
        QVERIFY2(pressed.value_or(base::Error{"never", ""}).ok(),
                 said(pressed.value_or(base::Error{"never", ""})).c_str());
        QCOMPARE(clicks(kvm), 1);
        QCOMPARE(kvm.asked("/api/atx/click"), 0);
    }

    void aReservationLostByItsHolderRunsOutOnlyFarPastAnyRoad()
    {
        // (Review 4's LOW 3.) Given back by its holder, it holds nothing; held, it stands minutes past the longest road
        // (a battery question, a sign-in, a line to its events), and runs out only then.
        qint64 clock = 1000;
        BoardHolds holds(BoardHolds::mostKept, [&clock] { return clock; });
        const BoardHolds::Of kvm{QUrl(u"http://127.0.0.1:1"_s), {}};
        const quint64 mine = holds.reserve(kvm, BoardHolds::By::fingerbot);
        clock += 60'000;
        QVERIFY(holds.pressing(kvm));
        QVERIFY(holds.stillOut(kvm, mine));
        QCOMPARE(holds.heldBy(kvm), BoardHolds::By::fingerbot);
        holds.notPressed(kvm, mine);
        QCOMPARE(holds.heldMs(kvm), 0);
        const quint64 lost = holds.reserve(kvm);
        clock += BoardHolds::reservedMostMs - 1;
        QVERIFY(holds.heldMs(kvm) > 0);
        clock += 1;
        QCOMPARE(holds.heldMs(kvm), 0);
        QVERIFY(holds.stillOut(kvm, lost)); // (its holder's still, should it come back)
    }
};

QTEST_GUILESS_MAIN(TestKvmdFingerbot)
#include "test_kvmd_fingerbot.moc"
