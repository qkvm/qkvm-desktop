#include <algorithm>
#include <atomic>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <QTimer>

#include <qkvm/core/redfish_answers.h>
#include <qkvm/core/redfish_device.h>
#include <qkvm/core/setup_overrides.h>

#include "redfish_by_hand.h"
#include "redfish_device_tests.h"
#include "redfish_setup_tests.h"
#include "stand_in.h"

#include <qt_windows.h>

using namespace Qt::StringLiterals;
namespace base = qkvm::base;
using namespace qkvm::core::testing;
using qkvm::core::RedfishDevice;

namespace {

// A controller whose mark moves at every read of its computer (one made from a clock), and that takes no mark it is
// shown but "*": the If-Match of every change of its boot override (`changes`) and of every clearing (`clearings`) it
// is asked for, in their order (outside review of 0.2.0's Redfish fixes, round 2, L3).
void marksMoveAtEveryRead(RedfishByHand& bmc, QList<QByteArray>* changes, QList<QByteArray>* clearings)
{
    bmc.strictMarks = true;
    bmc.whenAsked = [&bmc, changes, clearings](const Asked& asked) {
        if (asked.path != bmc.system().toLatin1()) {
            return;
        }
        if (asked.method == "GET") {
            bmc.mark = u"\"%1\""_s.arg(bmc.mark.mid(1, bmc.mark.size() - 2).toLongLong() + 1);
            return;
        }
        QList<QByteArray>* into = asked.body.contains("BiosSetup")  ? changes
                                  : asked.body.contains("Disabled") ? clearings
                                                                    : nullptr;
        if (asked.method == "PATCH" && into != nullptr) {
            into->append(asked.headers.value("if-match", "(none)"));
        }
    };
}

// Whether the marks shown are two that the controller gave, one after the other, then "*": sent three times, the third
// as meant whatever the state.
bool twoMarksThenWhatever(const QList<QByteArray>& shown)
{
    return shown.size() == 3 && shown.at(0).startsWith("W/") && shown.at(1).startsWith("W/") &&
           shown.at(0) != shown.at(1) && shown.at(2) == "*";
}

} // namespace

// Start into BIOS setup on a server of this PC's own wall (the web's `bios_setup`): the override set, the server
// restarted or switched on, given four minutes, and the override cleared again after, whatever happened, wherever it
// still shows: a server is never left booting into its setup; what is kept beside the settings of a press that may have
// left it set, and the way out of a driver let go of mid-way. Against a controller by hand. (A change the controller
// only queued, its task followed, and the prune of records: test_redfish_setup_queued.cpp, a program of its own since
// one program of both ran 236 to 475 s on the loaded build box, past CTest's 400.)
class TestRedfishSetup : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { const RedfishDevice first(RedfishDevice::Where{}, QString(), quick()); }

    void whereItsControllerOffersItTheServerCanStartIntoSetup()
    {
        RedfishByHand bmc;
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        QVERIFY(!lookedAt(device).capabilities.value_or(QStringList()).contains(u"bios_setup"_s));
        bmc.bootTargets = QJsonArray{u"None"_s, u"Pxe"_s};
        QTest::qWait(400);
        QVERIFY(!lookedAt(device).capabilities.value_or(QStringList()).contains(u"bios_setup"_s));
        offersSetup(bmc);
        QTest::qWait(400);
        QVERIFY(lookedAt(device).capabilities.value_or(QStringList()).contains(u"bios_setup"_s));
        // Not offered: refused, nothing sent.
        bmc.bootTargets = QJsonArray{u"None"_s};
        const base::Result<qkvm::core::Done> refused = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(refused), std::string("invalid"));
        QVERIFY(bootChanges(bmc).isEmpty());
        QVERIFY(bmc.actions.isEmpty());
    }

    // A controller that says which kinds of boot override it allows, and no "Once" among them, would keep the BIOS
    // setup override for every boot: the press is refused, in plain words, with nothing sent and nothing noted (the
    // owner's decision of 2026-11-18, a). One that says "Once" among them (in any case), or says nothing of them as a
    // list, is asked as ever.
    void aControllerThatAllowsNoOverrideForOneBootIsRefusedAndSentNothing()
    {
        const QJsonArray onlyAlways{u"Disabled"_s, u"Continuous"_s};
        for (const QJsonValue& kinds : {QJsonValue(onlyAlways), QJsonValue(QJsonArray{})}) {
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.bootEnabledKinds = kinds;
            const RedfishDevice::Pace pace = setupPace();
            RedfishDevice device(at(bmc), bmc.password, pace);
            const base::Result<qkvm::core::Done> refused = doneBy(device, "bios_setup");
            QCOMPARE(codeOf(refused), std::string("invalid"));
            QVERIFY2(says(refused, "Nothing was done: this controller allows no boot override for the next boot only "
                                   "('Once'), so a start into BIOS setup would leave every later boot in the setup "
                                   "too."),
                     saidBy(refused).c_str());
            QVERIFY(bootChanges(bmc).isEmpty());
            QVERIFY(bmc.actions.isEmpty());
            QVERIFY(pace.overrides->all().isEmpty());
        }
        for (const QJsonValue& kinds : {QJsonValue(QJsonArray{u"Disabled"_s, u"Once"_s, u"Continuous"_s}),
                                        QJsonValue(QJsonArray{u"ONCE"_s}), QJsonValue(u"Once"_s)}) {
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.bootEnabledKinds = kinds;
            RedfishDevice device(at(bmc), bmc.password, setupPace());
            const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
            QVERIFY2(done.ok(), saidBy(done).c_str());
            QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
        }
    }

    void aRunningServerIsRestartedIntoItsSetupAndTakesTheOverrideAsItStarts()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.setupTakesMs = 300;
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(done.ok(), saidBy(done).c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
        QVERIFY(bmc.inSetup);
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        // (Taken: nothing is left noted as maybe set, review 4's MEDIUM 1.)
        QVERIFY(pace.overrides->all().isEmpty());
        // Shown the state it was decided on.
        QVERIFY(!bmc.ifMatches.isEmpty() && bmc.ifMatches.constFirst() != "(none)");
        QVERIFY(signsOnToNothing(bmc));
    }

    void aServerThatIsOffIsSwitchedOnIntoItsSetup()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.power = u"Off"_s;
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(done.ok(), saidBy(done).c_str());
        QCOMPARE(bmc.actions, QStringList{u"system On"_s});
        QVERIFY(bmc.inSetup);
    }

    // The outside review of 0.2.1, 4.1: a press is held to the power its question was asked in (Action::askedOn), as
    // read right before anything is sent: a server that is on by then, asked to be switched on into its setup (another
    // operator, a schedule switched it on while the question stood), is not restarted; one that is off by then, asked
    // to be restarted, is not switched on. Nothing is set, noted or sent, and the press says why. Asked as it is, it
    // goes as ever. And a server switched on between that read and the change (its mark moved: 412) is read again, and
    // held to it again: nothing is restarted.
    void aPressIsHeldToThePowerItsQuestionWasAskedIn()
    {
        const auto asked = [](RedfishDevice& device, bool on) {
            const auto answers = std::make_shared<QList<base::Result<qkvm::core::Done>>>();
            qkvm::core::Action action = qkvm::core::Action::plain(u"bios_setup"_s);
            action.askedOn = on;
            device.act(action, [answers](const base::Result<qkvm::core::Done>& answer) { answers->append(answer); });
            if (!QTest::qWaitFor([&answers] { return !answers->isEmpty(); }, 30000)) {
                return base::Result<qkvm::core::Done>(base::Error{"never", "The call was never answered."});
            }
            return answers->takeFirst();
        };
        for (const bool on : {true, false}) {
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.power = on ? u"On"_s : u"Off"_s;
            const RedfishDevice::Pace pace = setupPace();
            RedfishDevice device(at(bmc), bmc.password, pace);
            const base::Result<qkvm::core::Done> refused = asked(device, !on);
            QCOMPARE(codeOf(refused), std::string("power_changed"));
            QVERIFY2(says(refused, on ? "Nothing was done: the server is on now, and it was off when you were asked to "
                                        "switch it on. Ask again."
                                      : "Nothing was done: the server is off now, and it was on when you were asked to "
                                        "restart it. Ask again."),
                     saidBy(refused).c_str());
            QVERIFY(bootChanges(bmc).isEmpty());
            QVERIFY(bmc.actions.isEmpty());
            QVERIFY(pace.overrides->all().isEmpty());
            QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
            const base::Result<qkvm::core::Done> done = asked(device, on);
            QVERIFY2(done.ok(), saidBy(done).c_str());
            QCOMPARE(bmc.actions, QStringList{on ? u"system ForceRestart"_s : u"system On"_s});
            QVERIFY(bmc.inSetup);
        }
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.power = u"Off"_s;
        bool once = false;
        bmc.whenAsked = [&bmc, &once](const Asked& request) {
            if (!once && request.method == "PATCH" && request.body.contains("BiosSetup")) {
                once = true;
                bmc.power = u"On"_s; // (switched on by somebody else, just now)
                bmc.mark = u"\"1791401399\""_s;
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> refused = asked(device, false);
        bmc.whenAsked = nullptr;
        QVERIFY(once);
        QCOMPARE(codeOf(refused), std::string("power_changed"));
        QVERIFY(bmc.actions.isEmpty());
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        QVERIFY(pace.overrides->all().isEmpty());
    }

    // The outside re-check of 0.2.1, n1.1: the restart (or the switch-on) is held to the power the press decided it in
    // once more, its computer read anew right before it goes, after the override was set (and after a queued change's
    // follow, which may take up to the restart's whole window). A server that went off, came on, or is between states
    // by then is sent nothing, the override is cleared again, and the press says so; a read that fails, or that comes
    // after the restart's time, sends nothing either. Unchanged, it goes as ever, after that read.
    void theRestartIsHeldToThePowerItWasDecidedInRightBeforeItGoes()
    {
        struct Row {
            const char* name;
            const char* before; // its power as the press reads it
            std::optional<bool> askedOn;
            const char* after; // ...from its override's change on (nullptr: as before)
            const char* read;  // the first read of its computer after the change: "fails", "late" (nullptr: as ever)
            const char* code;  // what the press ends in
            const char* said;  // ...and says (nullptr: it goes)
            const char* orSaid = nullptr; // ...or this
        };
        const QList<Row> rows{
            {"went off", "On", true, "Off", nullptr, "power_changed",
             "Nothing was restarted: the server is off now, and it was on when its BIOS setup boot override was set; "
             "the BIOS setup boot override was cleared again."},
            {"came on, its question saying nothing of its power", "Off", std::nullopt, "On", nullptr, "power_changed",
             "Nothing was switched on: the server is on now, and it was off when its BIOS setup boot override was set; "
             "the BIOS setup boot override was cleared again."},
            {"between states", "On", true, "PoweringOff", nullptr, "power_changed",
             "Nothing was restarted: the server is changing its state just now (PoweringOff); the BIOS setup boot "
             "override was cleared again."},
            {"its power not read", "On", true, nullptr, "fails", "action_failed",
             "Nothing was restarted: the server's power could not be read right before the restart ("},
            // (Not answered within the restart's time, or within the read's own: whichever ends first.)
            {"its power read too late", "On", true, nullptr, "late", "action_failed",
             "Nothing was restarted: the controller took more than 4 seconds before the restart; the BIOS setup boot "
             "override was cleared again.",
             "Nothing was restarted: the server's power could not be read right before the restart (Device did not "
             "respond in time)"},
            {"unchanged", "On", true, nullptr, nullptr, "ok", nullptr},
        };
        for (const Row& row : rows) {
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.power = QString::fromLatin1(row.before);
            bool changed = false;
            bool readAfter = false;
            bmc.whenAsked = [&bmc, &row, &changed, &readAfter](const Asked& asked) {
                if (asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                    changed = true;
                    if (row.after != nullptr) {
                        bmc.power = QString::fromLatin1(row.after); // (by somebody else, just now)
                    }
                    return;
                }
                bmc.systemUnwell = false;
                bmc.systemTakesMs = 0;
                if (changed && !readAfter && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                    readAfter = true;
                    bmc.systemUnwell = row.read != nullptr && qstrcmp(row.read, "fails") == 0;
                    bmc.systemTakesMs = row.read != nullptr && qstrcmp(row.read, "late") == 0 ? 6000 : 0;
                }
            };
            const RedfishDevice::Pace pace = setupPace();
            RedfishDevice device(at(bmc), bmc.password, pace);
            const auto answers = std::make_shared<QList<base::Result<qkvm::core::Done>>>();
            qkvm::core::Action action = qkvm::core::Action::plain(u"bios_setup"_s);
            action.askedOn = row.askedOn;
            device.act(action, [answers](const base::Result<qkvm::core::Done>& answer) { answers->append(answer); });
            QVERIFY2(QTest::qWaitFor([&answers] { return !answers->isEmpty(); }, 30000), row.name);
            const base::Result<qkvm::core::Done> done = answers->takeFirst();
            bmc.whenAsked = nullptr;
            QVERIFY2(changed, row.name);
            QVERIFY2(codeOf(done) == row.code, (std::string(row.name) + ": " + saidBy(done)).c_str());
            if (row.said == nullptr) {
                QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
                QVERIFY(bmc.inSetup);
                // (Its computer read between the change and the restart.)
                const qsizetype change = bmc.requests.indexOf(u"PATCH "_s + bmc.system());
                qsizetype restart = -1;
                for (qsizetype i = 0; i < bmc.requests.size(); ++i) {
                    if (bmc.requests.at(i).startsWith(u"POST "_s) &&
                        bmc.requests.at(i).endsWith(u"ComputerSystem.Reset"_s)) {
                        restart = i;
                    }
                }
                QVERIFY2(change >= 0 && restart > change, qPrintable(bmc.requests.join(u", "_s)));
                QVERIFY2(bmc.requests.mid(change, restart - change).contains(u"GET "_s + bmc.system()),
                         qPrintable(bmc.requests.join(u", "_s)));
                continue;
            }
            QVERIFY2(bmc.actions.isEmpty(),
                     (std::string(row.name) + ": " + bmc.actions.join(u", "_s).toStdString()).c_str());
            QVERIFY2(says(done, row.said) || (row.orSaid != nullptr && says(done, row.orSaid)),
                     (std::string(row.name) + ": " + saidBy(done)).c_str());
            QVERIFY2(says(done, "the BIOS setup boot override was cleared again."),
                     (std::string(row.name) + ": " + saidBy(done)).c_str());
            QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
            QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
            QVERIFY(!bmc.inSetup);
        }
    }

    // The second re-check of the outside review of 0.2.1, r1.1: that read is held to the boot override as well. A
    // server that shows it cleared by then (by another tool, or taken by a boot meanwhile), another tool's override in
    // its place, or says nothing of it, is sent nothing: the restart would not land in the setup, or would boot what
    // another tool set. The press says so; the override is cleared again where it is not another tool's, which is left
    // as it is. So where the change was only queued, and a read back showed it made before. (Unchanged, it goes:
    // theRestartIsHeldToThePowerItWasDecidedInRightBeforeItGoes. Queued and never shown made, it goes on the
    // controller's word, as test_core_redfish_setup_queued has it.) Another tool's override shown there is left as it
    // is also where the clearing's own read then says nothing of the override and gives no mark: before, "Disabled" was
    // sent over it (the third re-check of the outside review of 0.2.1, t1.2). So where that read showed the server's
    // power changed as well, which is refused for first (the fourth re-check of it: the other tool's was not kept in
    // mind then, and "Disabled" was sent over it).
    void theRestartIsHeldToTheOverrideRightBeforeItGoes()
    {
        struct Row {
            const char* name;
            const char* power;   // its power, as ever
            const char* enabled; // its override as the read right before the restart shows it (nullptr: not said)
            const char* target;
            const char* said;
            const char* changes;   // the changes of its override, in their order
            bool queued;           // the change only queued (a 202), and shown made by the read back before
            bool blindAfter;       // every read after that one says no Boot, and gives no mark
            const char* powerThen; // its power as that read shows it (nullptr: as ever)
            const char* code;      // what the press ends in
        };
        const QList<Row> rows{
            {"cleared by another tool", "On", "Disabled", "None",
             "Nothing was restarted: the server did not show its BIOS setup boot override set right before the "
             "restart; the BIOS setup boot override was cleared again.",
             "Once BiosSetup, Disabled", false, false, nullptr, "action_failed"},
            {"cleared, the server off", "Off", "Disabled", "None",
             "Nothing was switched on: the server did not show its BIOS setup boot override set right before the "
             "switch-on; the BIOS setup boot override was cleared again.",
             "Once BiosSetup, Disabled", false, false, nullptr, "action_failed"},
            {"another tool's network boot in its place", "On", "Once", "Pxe",
             "Nothing was restarted: the server showed another boot override right before the restart (Pxe, Once); the "
             "boot override is another tool's now (Pxe, Once), and was left as it is.",
             "Once BiosSetup", false, false, nullptr, "action_failed"},
            {"another tool's network boot, then a read that says none and gives no mark", "On", "Once", "Pxe",
             "Nothing was restarted: the server showed another boot override right before the restart (Pxe, Once); its "
             "controller then did not say the boot override, and the other tool's (Pxe, Once) was left as it is.",
             "Once BiosSetup", false, true, nullptr, "action_failed"},
            {"another tool's network boot and the server off, then a read that says none and gives no mark", "On",
             "Once", "Pxe",
             "Nothing was restarted: the server is off now, and it was on when its BIOS setup boot override was set; "
             "its controller then did not say the boot override, and the other tool's (Pxe, Once) was left as it is.",
             "Once BiosSetup", false, true, "Off", "power_changed"},
            {"not said", "On", nullptr, nullptr,
             "Nothing was restarted: its controller did not say the server's boot override right before the restart; "
             "the BIOS setup boot override was cleared again.",
             "Once BiosSetup, Disabled", false, false, nullptr, "action_failed"},
            {"queued, shown made, then cleared", "On", "Disabled", "None",
             "Nothing was restarted: the server did not show its BIOS setup boot override set right before the "
             "restart; the BIOS setup boot override was cleared again.",
             "Once BiosSetup, Disabled", true, false, nullptr, "action_failed"},
        };
        for (const Row& row : rows) {
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.power = QString::fromLatin1(row.power);
            bmc.bootNotKept = row.queued;
            bool changed = false;
            bool readAfter = false;
            int readsBefore = row.queued ? 1 : 0; // (the reads back before the one right before the restart)
            bmc.whenAsked = [&bmc, &row, &changed, &readAfter, &readsBefore](const Asked& asked) {
                if (readAfter && row.blindAfter) {
                    bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined);
                    bmc.putsNoMark = true;
                } else if (readAfter) {
                    bmc.bootSaidAs.reset(); // (said as it stands again, from the next question on)
                }
                if (asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                    changed = true;
                    if (row.queued) {
                        bmc.bootEnabled = u"Once"_s; // (made at once, for all the 202 said)
                        bmc.bootTarget = u"BiosSetup"_s;
                    }
                    return;
                }
                if (changed && !readAfter && asked.method == "GET" && asked.path == bmc.system().toLatin1() &&
                    readsBefore-- == 0) {
                    readAfter = true; // (by somebody else, just now)
                    if (row.powerThen != nullptr) {
                        bmc.power = QString::fromLatin1(row.powerThen);
                    }
                    if (row.enabled == nullptr) {
                        bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined);
                    } else {
                        bmc.bootEnabled = QString::fromLatin1(row.enabled);
                        bmc.bootTarget = QString::fromLatin1(row.target);
                    }
                }
            };
            const RedfishDevice::Pace pace = setupPace();
            RedfishDevice device(at(bmc), bmc.password, pace);
            const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
            bmc.whenAsked = nullptr;
            QVERIFY2(readAfter, row.name);
            QVERIFY2(bmc.actions.isEmpty(),
                     (std::string(row.name) + ": " + bmc.actions.join(u", "_s).toStdString()).c_str());
            QVERIFY2(codeOf(done) == row.code, (std::string(row.name) + ": " + saidBy(done)).c_str());
            QVERIFY2(says(done, row.said), (std::string(row.name) + ": " + saidBy(done)).c_str());
            QCOMPARE(bootChanges(bmc).join(u", "_s), QString::fromLatin1(row.changes));
            QVERIFY(!bmc.inSetup);
            if (row.enabled != nullptr && qstrcmp(row.target, "Pxe") == 0) {
                QCOMPARE(bmc.bootTarget, u"Pxe"_s);
                QCOMPARE(bmc.bootEnabled, u"Once"_s);
            } else {
                QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
            }
        }
    }

    // ...and the sixth re-check of the outside review of 0.2.1, t1.2 (a): another tool's override shown by a read of
    // the loop that looks for the change (a change only accepted, and never shown made) is kept in mind as any other
    // read's is: where the reads after it say nothing of the override and give no mark, it is left as it is, and
    // "Disabled" goes over nothing of it (before: only the reads right before the restart and the clearing's own kept
    // it in mind, and the loop's own were not looked at but for "unset").
    void anotherToolsOverrideSeenWhereTheChangeIsLookedForIsLeftAsItIs()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootNotKept = true; // (a 202, and the controller never makes it)
        bool changed = false;
        int reads = 0;
        bmc.whenAsked = [&bmc, &changed, &reads](const Asked& asked) {
            if (asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                changed = true;
                return;
            }
            if (changed && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                if (++reads == 1) {
                    bmc.bootEnabled = u"Once"_s; // (another tool's, at the first look for the change)
                    bmc.bootTarget = u"Pxe"_s;
                } else {
                    bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined); // (and then no word of it, and no mark)
                    bmc.putsNoMark = true;
                }
            }
        };
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(reads >= 3, "the board was not read as the test wants");
        QVERIFY2(!pressed.ok(), saidBy(pressed).c_str());
        QVERIFY2(says(pressed, "was left as it is"), saidBy(pressed).c_str());
        QVERIFY2(bmc.actions.isEmpty(), bmc.actions.join(u", "_s).toStdString().c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QCOMPARE(bmc.bootTarget, u"Pxe"_s);
    }

    // ...and t1.2 (s): a restart refused with a 401 and asked again once signed in anew has its own time (the press's
    // restart time) come while its computer is read anew before it goes. That read is not abandoned and the clearing
    // begun at once: the clearing waits for it, and what it shows (another tool's override, here) is kept in mind, so
    // that "Disabled" goes over nothing of it. The board's answers to the read are held by a gate of the test's: the
    // reads that come before the time are held until after it, those that come after it (and before the release) are
    // answered at once with no override and no mark (what the clearing, begun too early, would have been told), and
    // those after the release show another tool's network boot. Before: the time answered at once as too late, and the
    // clearing read the board told nothing, and sent "Disabled" over what that other tool had set.
    // The seventh re-check of the outside review of 0.2.1, x1.8 (with t1.2 a): the reads after the release say nothing
    // of the override and give no mark either, so that only the held read, which the discovery of the new session made
    // and kept in mind, tells of the other tool's choice (before: the clearing's own read showed it too, and a build
    // that forgot the held read's Boot passed all the same); and the press is not over before the release: the
    // clearing did not begin while the read was out.
    void aRestartsTimeThatComesWhileItsComputerIsReadAnewWaitsForThatRead_data()
    {
        QTest::addColumn<bool>("listedWithAnother"); // its computer is found by its number among two, else it is alone
        QTest::newRow("its computer listed alone") << false;
        QTest::newRow("its computer found by its number among two") << true;
    }

    void aRestartsTimeThatComesWhileItsComputerIsReadAnewWaitsForThatRead()
    {
        QFETCH(bool, listedWithAnother);
        RedfishByHand bmc;
        offersSetup(bmc);
        if (listedWithAnother) {
            bmc.beServer(aSystem, aRoot);
            bmc.others = {{u"2"_s, QJsonValue(bSystem), u"On"_s}};
        }
        RedfishDevice::Pace pace = setupPace();
        pace.setupWithinMs = 5000;
        pace.setupPatienceMs = 7000;
        pace.readGraceMs = 20'000; // (the release comes long before it: x1.2 is another case's)
        pace.quietMs = 30'000;     // (a read held for the gate is no read that went quiet)
        const auto gate = std::make_shared<std::atomic<bool>>(false);
        bool refused = false;
        bool armed = false;
        bool released = false;
        bool readAfterTheTime = false; // (one that came after the time, before the release)
        qint64 pressedAt = 0;
        bmc.whenAsked = [&](const Asked& asked) {
            if (!refused) {
                if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                    refused = true;
                    bmc.sessions.clear(); // (the session ran out: 401)
                    // (Another tool's override, by now.)
                    bmc.bootEnabled = u"Once"_s;
                    bmc.bootTarget = u"Pxe"_s;
                }
                return;
            }
            if (asked.method != "GET" || asked.path != bmc.system().toLatin1()) {
                return;
            }
            if (released) {
                // (No word of the override from here on, and no mark: the held read alone shows it.)
                bmc.systemHeld = nullptr;
                bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined);
                bmc.putsNoMark = true;
            } else if (QDateTime::currentMSecsSinceEpoch() < pressedAt + pace.setupWithinMs) {
                armed = true;
                gate->store(true);
                bmc.systemHeld = gate; // (held until after the time)
            } else {
                readAfterTheTime = true;
                bmc.systemHeld = nullptr;
                bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined);
                bmc.putsNoMark = true;
            }
        };
        QTimer release;
        release.setSingleShot(true);
        QObject::connect(&release, &QTimer::timeout, &release, [&released, &gate] {
            released = true;
            gate->store(false);
        });
        const RedfishDevice::Where card = listedWithAnother ? keptAs(bmc, markOf(aSystem) + digestOf(aRoot)) : at(bmc);
        RedfishDevice device(card, bmc.password, pace);
        pressedAt = QDateTime::currentMSecsSinceEpoch();
        release.start(pace.setupWithinMs + 500);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        gate->store(false);
        const std::string told = saidBy(pressed) + (readAfterTheTime ? " (a read came after the time)" : "");
        QVERIFY2(refused && armed, told.c_str());
        QVERIFY2(released, (told + " (the press ended before the held read was let go of)").c_str());
        QVERIFY2(!readAfterTheTime, told.c_str());
        QVERIFY2(!pressed.ok(), told.c_str());
        QVERIFY2(says(pressed, "took more than 5 seconds before the restart"), told.c_str());
        QVERIFY2(says(pressed, "was left as it is"), told.c_str());
        QVERIFY2(bmc.actions.isEmpty(), bmc.actions.join(u", "_s).toStdString().c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QCOMPARE(bmc.bootTarget, u"Pxe"_s);
    }

    // The seventh re-check of the outside review of 0.2.1, x1.1: another tool's override shown by an earlier read is no
    // longer kept in mind once a later read shows this press's own: the latest read that says what the override is
    // decides. The restart is refused with a 401 and its computer read anew under the new session: the first read
    // shows a network boot (another tool's, by now), the judged read after it the press's own override, and the
    // restart is sent again and refused (400); the clearing's own read says nothing of the override and gives no mark,
    // and "Disabled" goes (before: the other tool's was remembered for good, nothing was sent, and the press's own
    // override stayed for the next boot).
    void aLaterReadOfThePressesOwnOverrideEndsTheMemoryOfAnotherToolsOneBeforeIt()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.resetStatus = 400;
        int resets = 0;
        int reads = 0; // (of its computer, after the first restart was refused)
        bmc.whenAsked = [&bmc, &resets, &reads](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                if (++resets == 1) {
                    bmc.sessions.clear(); // (the session ran out: 401)
                    bmc.bootEnabled = u"Once"_s;
                    bmc.bootTarget = u"Pxe"_s; // (another tool's, by the time the new session reads)
                } else {
                    // (From the second one on: no word of the override, and no mark.)
                    bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined);
                    bmc.putsNoMark = true;
                }
                return;
            }
            if (resets == 1 && asked.method == "GET" && asked.path == bmc.system().toLatin1() && ++reads == 2) {
                bmc.bootTarget = u"BiosSetup"_s; // (the second read: the press's own again)
            }
        };
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(resets == 2 && reads >= 2, "the board was not read as the test wants");
        QVERIFY2(!done.ok(), saidBy(done).c_str());
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
    }

    // ...and x1.2: the wait for the read that the restart's time came in the middle of (above) has a limit. That read
    // is the whole of the discovery under the new session (the root, the list, the computers, the chassis), each part
    // held to its own time, and the clearing waited for all of it. Waited for the grace of the read (Pace::readGraceMs)
    // and no longer: the restart is then answered as too late and the clearing goes, and what the read comes to is
    // looked at by nobody. Here the first read under the new session is held for good, and the press ends while it is
    // held (before: it ended when the read did, or at the read's own time past all of them).
    void aRestartsTimeThatComesWhileItsComputerIsReadAnewIsNotWaitedForPastTheGraceOfThatRead()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        RedfishDevice::Pace pace = setupPace();
        pace.setupWithinMs = 5000;
        pace.setupPatienceMs = 7000;
        pace.readGraceMs = 1000;
        pace.quietMs = 60'000; // (a read held for the gate is no read that went quiet)
        const auto gate = std::make_shared<std::atomic<bool>>(false);
        bool refused = false;
        int reads = 0;
        bmc.whenAsked = [&bmc, &gate, &refused, &reads](const Asked& asked) {
            if (!refused) {
                if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                    refused = true;
                    bmc.sessions.clear(); // (the session ran out: 401)
                }
                return;
            }
            if (asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                // (The first read under the new session, the discovery's, is held; every one after it is answered.)
                if (++reads == 1) {
                    gate->store(true);
                    bmc.systemHeld = gate;
                } else {
                    bmc.systemHeld = nullptr;
                }
            }
        };
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup", 25'000);
        const bool stillHeld = gate->load();
        bmc.whenAsked = nullptr;
        gate->store(false);
        const std::string told = saidBy(pressed);
        QVERIFY2(refused && reads >= 1, told.c_str());
        QVERIFY2(codeOf(pressed) != "never", "the press waited for a read that was held for good");
        QVERIFY2(stillHeld, told.c_str());
        QVERIFY2(!pressed.ok(), told.c_str());
        QVERIFY2(says(pressed, "took more than 5 seconds before the restart"), told.c_str());
        QVERIFY2(says(pressed, "the BIOS setup boot override was cleared again"), told.c_str());
        QVERIFY2(bmc.actions.isEmpty(), bmc.actions.join(u", "_s).toStdString().c_str());
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
    }

    // ...and the eighth re-check, of t1.2 (N5): what that read shows when it comes after its grace, the press answered
    // as too late and its clearing begun, is kept in mind all the same. The read that judges which server answers under
    // the new session shows another tool's network boot and is held past the grace; the clearing's own read says
    // nothing of the override and gives no mark, and is held until the judged read was answered and had a moment to be
    // heard. "Disabled" goes over nothing (before: what came after the grace was looked at by nobody, and "Disabled"
    // went over the other tool's choice). (Were that moment too short, the clearing's read would be heard first and the
    // case would fail: it cannot pass without the read kept in mind.)
    void whatTheReadAnewShowsAfterItsGraceIsKeptInMindByTheClearing()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        RedfishDevice::Pace pace = setupPace();
        pace.setupWithinMs = 5000;
        pace.setupPatienceMs = 7000;
        pace.readGraceMs = 1000;
        pace.quietMs = 60'000; // (a read held for a gate is no read that went quiet)
        const auto judgedGate = std::make_shared<std::atomic<bool>>(false);
        const auto clearingGate = std::make_shared<std::atomic<bool>>(false);
        const auto letGo = qScopeGuard([judgedGate, clearingGate] {
            judgedGate->store(false);
            clearingGate->store(false);
        });
        bool refused = false;
        int reads = 0; // (of its computer, after the restart was refused)
        qint64 pressedAt = 0;
        qint64 clearingReadAt = 0;
        bmc.whenAsked = [&](const Asked& asked) {
            if (!refused) {
                if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                    refused = true;
                    bmc.sessions.clear(); // (the session ran out: 401)
                }
                return;
            }
            if (asked.method != "GET" || asked.path != bmc.system().toLatin1()) {
                return;
            }
            ++reads;
            if (reads == 1) {
                return; // (the discovery's, as it is: the press's own override)
            }
            if (reads == 2) {
                // (The judged read: another tool's network boot, by now; held past the grace.)
                bmc.bootEnabled = u"Once"_s;
                bmc.bootTarget = u"Pxe"_s;
                judgedGate->store(true);
                bmc.systemHeld = judgedGate;
                return;
            }
            // (From the clearing's own read on: no word of the override, and no mark; held until the judged read was
            // answered and had a moment to be heard.)
            bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined);
            bmc.putsNoMark = true;
            if (reads == 3) {
                clearingReadAt = QDateTime::currentMSecsSinceEpoch();
                clearingGate->store(true);
                bmc.systemHeld = clearingGate;
                judgedGate->store(false);
                QTimer::singleShot(2000, &bmc, [clearingGate] { clearingGate->store(false); });
            }
        };
        RedfishDevice device(at(bmc), bmc.password, pace);
        pressedAt = QDateTime::currentMSecsSinceEpoch();
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup", 30'000);
        bmc.whenAsked = nullptr;
        const std::string told = saidBy(pressed);
        QVERIFY2(refused && reads >= 3, told.c_str());
        // (The clearing's read came after the restart's time and the grace: the judged read was held past both.)
        QVERIFY2(clearingReadAt >= pressedAt + pace.setupWithinMs + pace.readGraceMs, told.c_str());
        QVERIFY2(!pressed.ok(), told.c_str());
        QVERIFY2(says(pressed, "took more than 5 seconds before the restart"), told.c_str());
        QVERIFY2(says(pressed, "was left as it is"), told.c_str());
        QVERIFY2(bmc.actions.isEmpty(), bmc.actions.join(u", "_s).toStdString().c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QCOMPARE(bmc.bootTarget, u"Pxe"_s);
    }

    // ...and z1.5 of the outside review of 0.3.0, part B: what that read shows when it comes so late is older than what
    // was read since, and wipes none of it. The read that judges which server answers under the new session shows this
    // press's own override and is held past its grace; the clearing's own read shows the same, and the read of its
    // computer before the clearing's first try (of one known by its controller alone) shows another tool's network
    // boot, set by then. Then the held read comes, and the last read before the clearing goes says nothing of the
    // override and gives no mark. "Disabled" goes over nothing (before: the held read, the oldest of them, was the last
    // to come, ended the memory of the network boot, and "Disabled" went over it).
    void anOlderReadThatComesLateWipesNothingANewerOneShowed()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.beServer(zero, aRoot);
        const RedfishDevice::Where card = keptAs(bmc, QString(qkvm::core::redfish::saidNone) + digestOf(aRoot),
                                                 qkvm::core::ServerPlace{bmc.system(), false});
        RedfishDevice::Pace pace = setupPace();
        pace.setupWithinMs = 5000;
        pace.setupPatienceMs = 7000;
        pace.readGraceMs = 1000;
        pace.quietMs = 60'000; // (a read held for a gate is no read that went quiet)
        const auto judgedGate = std::make_shared<std::atomic<bool>>(false);
        const auto lastGate = std::make_shared<std::atomic<bool>>(false);
        const auto letGo = qScopeGuard([judgedGate, lastGate] {
            judgedGate->store(false);
            lastGate->store(false);
        });
        bool refused = false;
        int reads = 0; // (of its computer, after the restart was refused)
        bmc.whenAsked = [&](const Asked& asked) {
            if (!refused) {
                if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                    refused = true;
                    bmc.sessions.clear(); // (the session ran out: 401)
                }
                return;
            }
            if (asked.method != "GET" || asked.path != bmc.system().toLatin1()) {
                return;
            }
            switch (++reads) {
            case 1: // (the discovery's, as it is: the press's own override)
                break;
            case 2: // (the judged read: the same, held past the grace)
                judgedGate->store(true);
                bmc.systemHeld = judgedGate;
                break;
            case 3: // (the clearing's own read: the same, answered at once)
                bmc.systemHeld = nullptr;
                break;
            case 4: // (the discovery's before the clearing goes: another tool's network boot, by now)
                bmc.bootEnabled = u"Once"_s;
                bmc.bootTarget = u"Pxe"_s;
                break;
            case 5: // (the last before it goes: no word of the override, no mark; after the held read was heard)
                bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined);
                bmc.putsNoMark = true;
                lastGate->store(true);
                bmc.systemHeld = lastGate;
                judgedGate->store(false);
                QTimer::singleShot(2000, &bmc, [lastGate] { lastGate->store(false); });
                break;
            default:
                break;
            }
        };
        RedfishDevice device(card, bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup", 30'000);
        bmc.whenAsked = nullptr;
        const std::string told = saidBy(pressed) + " (" + std::to_string(reads) + " reads)";
        QVERIFY2(refused && reads >= 5, told.c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QCOMPARE(bmc.bootTarget, u"Pxe"_s);
        QVERIFY2(!pressed.ok(), told.c_str());
        QVERIFY2(says(pressed, "was left as it is"), told.c_str());
        QVERIFY2(bmc.actions.isEmpty(), bmc.actions.join(u", "_s).toStdString().c_str());
    }

    void aReadOutWhileAnotherToolsOverrideWasShownDecidesNothing_data()
    {
        QTest::addColumn<bool>("theClearing");
        QTest::addColumn<bool>("twice"); // (the read made in its place is out as another tool's is shown, too)
        QTest::newRow("the read right before the restart") << false << false;
        QTest::newRow("the clearing's own read") << true << false;
        QTest::newRow("the clearing's own read, and the one after it") << true << true;
    }

    // ...and of two reads that were out together none says which of them the board answered as it stands now. The read
    // a restart, or a clearing, is decided on shows this press's own override and is held; a look's read of the same
    // computer, asked after it and answered before it, shows another tool's network boot. The restart is not sent (into
    // that network boot, it would be), and the clearing is decided on a read asked after that: "Disabled" goes over
    // nothing. Where that one is outdone so too, nothing is sent, and the override is said to be maybe set. (Before:
    // the read that came last decided, and the server was restarted, or "Disabled" sent, over the network boot.)
    void aReadOutWhileAnotherToolsOverrideWasShownDecidesNothing()
    {
        QFETCH(const bool, theClearing);
        QFETCH(const bool, twice);
        RedfishByHand bmc;
        offersSetup(bmc);
        if (theClearing) {
            bmc.resetStatus = 400; // (the restart refused: the clearing goes at once)
        }
        RedfishDevice::Pace pace = setupPace();
        pace.setupWithinMs = 12'000;
        pace.setupPatienceMs = 14'000;
        pace.quietMs = 60'000;  // (a read held for a gate is no read that went quiet)
        pace.placesFreshMs = 0; // (every look finds its computer anew, which is the read kept in mind)
        const auto gate = std::make_shared<std::atomic<bool>>(false);
        const auto letGo = qScopeGuard([gate] { gate->store(false); });
        RedfishDevice device(at(bmc), bmc.password, pace);
        bool begun = false; // (the read that decides is the next of its computer)
        int holds = twice ? 2 : 1;
        int held = 0;
        bool looking = false;
        const auto theOtherToolsNow = [&bmc] {
            bmc.bootEnabled = u"Once"_s;
            bmc.bootTarget = u"Pxe"_s;
        };
        QObject::connect(&device, &RedfishDevice::looked, &bmc, [&] {
            if (looking) {
                looking = false;
                gate->store(false); // (the look's reads were heard: now the one held)
            }
        });
        bmc.whenAsked = [&](const Asked& asked) {
            const bool restart = asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset");
            if (theClearing ? restart : (asked.method == "PATCH" && asked.body.contains("BiosSetup"))) {
                begun = true;
                return;
            }
            if (!begun || asked.method != "GET" || asked.path != bmc.system().toLatin1()) {
                return;
            }
            if (looking) {
                theOtherToolsNow();
                bmc.systemHeld = nullptr;
                return;
            }
            if (held < holds) {
                ++held;
                looking = true;
                bmc.bootEnabled = u"Once"_s;
                bmc.bootTarget = u"BiosSetup"_s; // (the press's own, as this one shows it)
                gate->store(true);
                bmc.systemHeld = gate;
                QTimer::singleShot(0, &device, [&device] { device.look(); });
                return;
            }
            bmc.systemHeld = nullptr;
        };
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup", 30'000);
        bmc.whenAsked = nullptr;
        const std::string told = saidBy(pressed);
        QVERIFY2(held == holds && !looking, told.c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QVERIFY2(bmc.actions.isEmpty(), bmc.actions.join(u", "_s).toStdString().c_str());
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QCOMPARE(bmc.bootTarget, u"Pxe"_s);
        QVERIFY2(!pressed.ok(), told.c_str());
        if (!theClearing) {
            QVERIFY2(says(pressed, "Nothing was restarted: the server showed another boot override"), told.c_str());
        }
        if (twice) {
            QVERIFY2(says(pressed, "may be set and could not be cleared"), told.c_str());
            QVERIFY(pace.overrides->standing(bmc.address(), device.machine()).has_value());
        } else {
            QVERIFY2(says(pressed, "the boot override is another tool's now"), told.c_str());
            QVERIFY2(says(pressed, "was left as it is"), told.c_str());
        }
    }

    // ...and x1.6: a restart goes out by its time on a connection made for it as on one kept. Over TLS the connection
    // made for it (the line before was closed with its answer) is let in only after the time, and the restart is then
    // not sent: stopped at its time, before a byte of it went (before: the time was looked at just before the question
    // was handed over, and it went once the handshake was done, past its time, and restarted a server that nobody was
    // waiting for). The connection of the restart alone is let in late, then the ones after it as ever.
    void aRestartThatWaitsForANewConnectionPastItsTimeIsNotSentOverTls()
    {
        RedfishByHand bmc(RedfishByHand::Layout::Ami, tls("first"));
        offersSetup(bmc);
        RedfishDevice::Where where = at(bmc);
        where.knownByCertificate = true;
        where.certificate = sha256Of("first");
        RedfishDevice::Pace pace = setupPace();
        pace.connectWithinMs = 20'000; // (a TLS handshake on a busy PC, and nothing of these is the case's own subject)
        pace.quietMs = 20'000;
        pace.bootQuietMs = 20'000; // (the restart's own quiet time, which would end it before its time otherwise)
        pace.transferMs = 20'000;
        pace.setupWithinMs = 8000;
        pace.setupPatienceMs = 10'000;
        qint64 changedAt = 0; // (the restart's time is set before the change goes: this is later than it)
        bool changed = false;
        bool armed = false;
        bmc.whenAsked = [&](const Asked& asked) {
            if (asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                changed = true;
                changedAt = QDateTime::currentMSecsSinceEpoch();
                // (Every question from here on goes on a connection made for it: the server ends its line with
                // each answer.)
                bmc.stand->keepsLines = false;
                return;
            }
            if (changed && !armed && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                // (The read right before the restart, the first of the computer after the change: the connection that
                // comes next is the restart's, and is let in after its time.)
                const qint64 left = changedAt + pace.setupWithinMs - QDateTime::currentMSecsSinceEpoch();
                armed = bmc.stand->letTheNextInAfter(static_cast<int>(std::max<qint64>(left, 0)) + 700);
            }
        };
        RedfishDevice device(where, bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup", 60'000);
        bmc.whenAsked = nullptr;
        const std::string told = saidBy(pressed);
        QVERIFY2(armed, ("the board was not read as the test wants: " + told).c_str());
        QVERIFY2(bmc.actions.isEmpty(), ("the restart went after its time: " + told).c_str());
        QVERIFY2(!pressed.ok(), told.c_str());
        QVERIFY2(says(pressed, "took more than 8 seconds before the restart"), told.c_str());
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
    }

    // ...and x1.7: the clearing asked again after a 401 is held to what its computer shows under the new session, as
    // the restart is (r1.1). Another tool's override set while the session was being signed in anew, on a board that
    // takes the clearing over any mark, is not written over with "Disabled" (before: the clearing went again as it
    // was).
    void aClearingRefusedWithA401IsNotSentOverAnotherToolsOverrideSetMeanwhile()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.resetStatus = 400; // (the restart refused: the clearing goes at once)
        bool refused = false;
        bmc.whenAsked = [&bmc, &refused](const Asked& asked) {
            if (!refused && asked.method == "PATCH" && asked.body.contains("Disabled")) {
                refused = true;
                bmc.sessions.clear(); // (the session ran out: 401)
                // (Another tool's override, by the time the new session reads.)
                bmc.bootEnabled = u"Once"_s;
                bmc.bootTarget = u"Pxe"_s;
            }
        };
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(refused, "the clearing was not refused as the test wants");
        QVERIFY2(!done.ok(), saidBy(done).c_str());
        QVERIFY2(says(done, "was left as it is"), saidBy(done).c_str());
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QCOMPARE(bmc.bootTarget, u"Pxe"_s);
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        // (The change: the clearing that was refused with a 401 is not counted, and a second one would be.)
        QCOMPARE(bmc.asked(u"PATCH "_s + bmc.system()), 1);
    }

    // ...and the eighth re-check, y1.4: where its computer, read anew under the new session, does not say its override
    // at all (no Boot), the clearing is not sent either: another tool's override set meanwhile may stand there unseen.
    // Its press says the BIOS setup boot override may still be set. (Before: no read had shown the other tool's, and
    // "Disabled" went over it. Planted: that read taken for one that shows nothing of another tool's, red at Pxe.)
    void aClearingRefusedWithA401IsNotSentWhereItsComputerSaysNothingOfItsOverrideMeanwhile()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.resetStatus = 400; // (the restart refused: the clearing goes at once)
        bool refused = false;
        bmc.whenAsked = [&bmc, &refused](const Asked& asked) {
            if (!refused && asked.method == "PATCH" && asked.body.contains("Disabled")) {
                refused = true;
                bmc.sessions.clear(); // (the session ran out: 401)
                // (Another tool's override, by the time the new session reads, which says no Boot at all.)
                bmc.bootEnabled = u"Once"_s;
                bmc.bootTarget = u"Pxe"_s;
                bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined);
            }
        };
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(refused, "the clearing was not refused as the test wants");
        QVERIFY2(!done.ok(), saidBy(done).c_str());
        QVERIFY2(says(done, "may still be set"), saidBy(done).c_str());
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QCOMPARE(bmc.bootTarget, u"Pxe"_s);
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.asked(u"PATCH "_s + bmc.system()), 1);
    }

    void aClearingsFirstTryWhereItsComputerSaysNothingOfItsOverrideGoesOnEveryBoard_data()
    {
        QTest::addColumn<bool>("byItsControllerAlone");
        QTest::newRow("a computer known by its number") << false;
        QTest::newRow("a computer known by its controller alone") << true;
    }

    // ...and N2 of that re-check: that rule holds for the read made after the 401 alone. A clearing's first try where
    // its computer says nothing of the override goes as it does on a board known by its computer's number, also where
    // the computer is known by its controller alone, whose list and computer are read anew before anything goes
    // (before: that read was held to the rule, nothing was sent, and the press said that qKVM had signed in anew, which
    // it had not).
    void aClearingsFirstTryWhereItsComputerSaysNothingOfItsOverrideGoesOnEveryBoard()
    {
        QFETCH(bool, byItsControllerAlone);
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.resetStatus = 400; // (the restart refused: the clearing goes at once)
        bool restartAsked = false;
        bmc.whenAsked = [&bmc, &restartAsked](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                restartAsked = true;
                bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined); // (no word of the override from here on)
            }
        };
        RedfishDevice::Where card = at(bmc);
        if (byItsControllerAlone) {
            bmc.beServer(zero, aRoot);
            card = keptAs(bmc, QString(qkvm::core::redfish::saidNone) + digestOf(aRoot),
                          qkvm::core::ServerPlace{bmc.system(), false});
        }
        RedfishDevice device(card, bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(restartAsked, saidBy(done).c_str());
        QVERIFY2(!done.ok(), saidBy(done).c_str());
        QVERIFY2(!says(done, "signed in anew"), saidBy(done).c_str());
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
    }

    void aCommandAskedAgainAfterA401GoesWithTheMarkOfItsReadAnew_data()
    {
        QTest::addColumn<bool>("theClearing");
        QTest::addColumn<bool>("refusesItsOwnMark");
        QTest::newRow("the change, at a board that takes its own mark") << false << false;
        QTest::newRow("the change, at a board that refuses its own mark") << false << true;
        QTest::newRow("the clearing, at a board that takes its own mark") << true << false;
        QTest::newRow("the clearing, at a board that refuses its own mark") << true << true;
    }

    // The outside review of 0.3.0, part B, z1.4: the read the change, or the clearing, was decided on gave no mark, its
    // first try is refused with a 401, and its computer, read anew under the new session, gives one: the try after that
    // goes shown that mark, so that a change made between that read and it is refused, not written over. And where the
    // controller refuses that mark (412), the mark refused is the one that went: the next read's same mark is not
    // shown again, and "*" goes. (Red before: the first read's lack of a mark went again, refused for it with a 428,
    // and that refusal counted no mark.)
    void aCommandAskedAgainAfterA401GoesWithTheMarkOfItsReadAnew()
    {
        QFETCH(const bool, theClearing);
        QFETCH(const bool, refusesItsOwnMark);
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.strictMarks = refusesItsOwnMark;
        const QByteArray what = theClearing ? "Disabled"_ba : "BiosSetup"_ba;
        if (theClearing) {
            bmc.resetStatus = 400; // (the restart refused: the clearing goes at once)
        } else {
            bmc.putsNoMark = true;
        }
        QList<QByteArray> shown;
        QByteArray markThen;
        bmc.whenAsked = [&bmc, &shown, &markThen, what, theClearing](const Asked& asked) {
            if (theClearing && asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                bmc.putsNoMark = true; // (the read the clearing is decided on gives none)
            }
            if (asked.method != "PATCH" || !asked.body.contains(what)) {
                return;
            }
            shown.append(asked.headers.value("if-match", "(none)"));
            if (shown.size() == 1) {
                bmc.sessions.clear(); // (the session ran out: 401)
                bmc.putsNoMark = false;
            } else if (shown.size() == 2) {
                // (The mark it shows just then, as it hands it out.)
                markThen = ((bmc.strictMarks ? u"W/"_s : QString()) + bmc.mark).toLatin1();
            }
        };
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QList<QByteArray> meant{"(none)"_ba, markThen};
        if (refusesItsOwnMark) {
            meant.append("*"_ba);
        }
        QVERIFY2(!markThen.isEmpty(), shown.join(' ').constData());
        QCOMPARE(shown, meant);
        if (theClearing) {
            QVERIFY2(says(done, "the BIOS setup boot override was cleared again"), saidBy(done).c_str());
            QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        } else {
            QVERIFY2(done.ok(), saidBy(done).c_str());
            QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
        }
    }

    // Z2, after z1.4: the clearing of a computer known by its controller alone has its computer read anew before its
    // first try, and that read is looked at as the read before it was, where it may say nothing of the override (N2).
    // The clearing goes with the mark of the read it was decided on, not with that read's: another tool's override set
    // between the two is refused (412), and the read after that shows it, and leaves it as it is. (Red before: that
    // read's mark went, and "Disabled" was written over the other tool's network boot.)
    void aClearingsReadBeforeItsFirstTryLeavesItTheMarkItWasDecidedOn()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.resetStatus = 400; // (the restart refused: the clearing goes at once)
        bmc.beServer(zero, aRoot);
        const RedfishDevice::Where card = keptAs(bmc, QString(qkvm::core::redfish::saidNone) + digestOf(aRoot),
                                                 qkvm::core::ServerPlace{bmc.system(), false});
        int stage = 0;
        QByteArray decidedOn;
        QList<QByteArray> shown;
        bmc.whenAsked = [&bmc, &stage, &decidedOn, &shown](const Asked& asked) {
            const QByteArray path = asked.path.endsWith('/') ? asked.path.chopped(1) : asked.path;
            if (stage == 0 && asked.method == "POST" && path.endsWith("ComputerSystem.Reset")) {
                stage = 1;
            } else if (stage == 1 && asked.method == "GET" && path == bmc.system().toLatin1()) {
                stage = 2; // (the clearing's own read: this press's override, under this mark)
                decidedOn = bmc.mark.toLatin1();
            } else if (stage == 2 && asked.method == "GET" && path == "/redfish/v1/Systems") {
                // (Its controller's list read anew before the first try: another tool's override is set by then, and
                // the read of the computer that follows says no Boot at all.)
                stage = 3;
                bmc.bootEnabled = u"Once"_s;
                bmc.bootTarget = u"Pxe"_s;
                bmc.mark = u"\"1791409999\""_s;
                bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined);
            } else if (stage == 3 && asked.method == "PATCH" && asked.body.contains("Disabled")) {
                shown.append(asked.headers.value("if-match", "(none)"));
                bmc.bootSaidAs.reset(); // (it says its override again from here on)
            }
        };
        RedfishDevice device(card, bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(stage == 3, ("the board was not read as the test wants: " + saidBy(done)).c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(shown, QList<QByteArray>{decidedOn});
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QCOMPARE(bmc.bootTarget, u"Pxe"_s);
        QVERIFY2(!done.ok(), saidBy(done).c_str());
        QVERIFY2(says(done, "was left as it is"), saidBy(done).c_str());
    }

    void aChangeRefusedWithA401IsNotSentOverWhatItsComputerShowsMeanwhile_data()
    {
        QTest::addColumn<QString>("meanwhile");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("said");
        QTest::newRow("another tool's override set meanwhile")
            << u"another"_s << u"action_failed"_s << u"has a boot override set already (Pxe, Once)"_s;
        QTest::newRow("no word of the override meanwhile")
            << u"silent"_s << u"action_failed"_s << u"does not say whether a boot override"_s;
        QTest::newRow("shut down meanwhile")
            << u"off"_s << u"power_changed"_s
            << u"the server is off now, and it was on when you were asked to restart it"_s;
        QTest::newRow("only every boot offered meanwhile")
            << u"everyBoot"_s << u"invalid"_s << u"allows no boot override for the next boot only"_s;
    }

    // ...and the change itself, which went the same way (x1.7): asked again after a 401, it is held to what its
    // computer shows under the new session as setupRead held it before it first went: another tool's override set
    // meanwhile, or a board that no longer says whether one is set, is not written over (before: the change went again
    // as it was, over a network boot, and a board that had said nothing was taken for one that has no override). Nor
    // is it sent to a server shut down meanwhile, or to a controller that offers no override for the next boot only by
    // then (the eighth re-check of the outside review of 0.2.1, y1.2: both were sent the change; planted: the power
    // and what is offered left unread there, red at both rows).
    void aChangeRefusedWithA401IsNotSentOverWhatItsComputerShowsMeanwhile()
    {
        QFETCH(QString, meanwhile);
        QFETCH(QString, code);
        QFETCH(QString, said);
        RedfishByHand bmc;
        offersSetup(bmc);
        bool refused = false;
        bmc.whenAsked = [&bmc, &refused, meanwhile](const Asked& asked) {
            if (!refused && asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                refused = true;
                bmc.sessions.clear(); // (the session ran out: 401)
                if (meanwhile == "another"_L1) {
                    bmc.bootEnabled = u"Once"_s;
                    bmc.bootTarget = u"Pxe"_s;
                } else if (meanwhile == "silent"_L1) {
                    // (Its targets still said, BiosSetup among them: a Boot taken out whole offers no setup either.)
                    bmc.bootSaidAs =
                        QJsonObject{{u"BootSourceOverrideTarget"_s, bmc.bootTarget},
                                    {u"BootSourceOverrideTarget@Redfish.AllowableValues"_s, bmc.bootTargets}};
                    bmc.putsNoMark = true;
                } else if (meanwhile == "off"_L1) {
                    bmc.power = u"Off"_s;
                } else {
                    bmc.bootEnabledKinds = QJsonArray{u"Disabled"_s, u"Continuous"_s};
                }
            }
        };
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(refused, "the change was not refused as the test wants");
        QCOMPARE(codeOf(done), code.toStdString());
        QVERIFY2(says(done, "Nothing was done"), saidBy(done).c_str());
        QVERIFY2(says(done, said.toUtf8().constData()), saidBy(done).c_str());
        QVERIFY(bootChanges(bmc).isEmpty());
        QVERIFY2(bmc.actions.isEmpty(), bmc.actions.join(u", "_s).toStdString().c_str());
        // (The one that was refused with a 401 is not counted, and a second one, sent anew, would be.)
        QCOMPARE(bmc.asked(u"PATCH "_s + bmc.system()), 0);
        if (meanwhile == "another"_L1) {
            QCOMPARE(bmc.bootTarget, u"Pxe"_s);
        } else if (meanwhile != "silent"_L1) {
            QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        }
    }

    // ...and the outside re-check of 0.2.1, n1.1's rest (the second re-check, r1.1): a restart the controller refused
    // with a 401, asked again once signed in anew, is held to the power and the override as the first was: its computer
    // read anew under the new session, after the sign-in, right before it goes again. A server shut down meanwhile, or
    // whose override is cleared or another tool's by then, is sent nothing; unchanged, it is restarted once. So where
    // the controller signs it in under the token it had (which server answers is then known under that session: read
    // anew all the same).
    void aRestartAskedAgainAfterASignInIsHeldToThePowerAndTheOverrideAgain()
    {
        struct Row {
            const char* name;
            const char* power; // as the 401 comes (nullptr: as it was)
            const char* enabled;
            const char* target;
            const char* code; // what the press ends in ("ok": restarted)
            const char* said;
            bool sameToken; // signed in anew under the token it had
        };
        const QList<Row> rows{
            {"shut down meanwhile", "Off", nullptr, nullptr, "power_changed",
             "Nothing was restarted: the server is off now, and it was on when its BIOS setup boot override was set; "
             "the BIOS setup boot override was cleared again.",
             false},
            {"shut down meanwhile, signed in under the same token", "Off", nullptr, nullptr, "power_changed",
             "Nothing was restarted: the server is off now, and it was on when its BIOS setup boot override was set; "
             "the BIOS setup boot override was cleared again.",
             true},
            {"its override cleared meanwhile", nullptr, "Disabled", "None", "action_failed",
             "Nothing was restarted: the server did not show its BIOS setup boot override set right before the "
             "restart; the BIOS setup boot override was cleared again.",
             false},
            {"another tool's override meanwhile", nullptr, "Once", "Pxe", "action_failed",
             "Nothing was restarted: the server showed another boot override right before the restart (Pxe, Once)",
             false},
            {"unchanged", nullptr, nullptr, nullptr, "ok", nullptr, false},
        };
        for (const Row& row : rows) {
            RedfishByHand bmc;
            offersSetup(bmc);
            if (row.sameToken) {
                bmc.tokenIs = "sameTokenAgain";
            }
            bool refused = false;
            QStringList after; // what was asked from the 401 on
            bmc.whenAsked = [&bmc, &row, &refused, &after](const Asked& asked) {
                if (refused) {
                    after.append(QString::fromLatin1(asked.method + ' ' + asked.path));
                    return;
                }
                if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                    refused = true;
                    bmc.sessions.clear(); // (the session ran out: 401)
                    if (row.power != nullptr) {
                        bmc.power = QString::fromLatin1(row.power);
                    }
                    if (row.enabled != nullptr) {
                        bmc.bootEnabled = QString::fromLatin1(row.enabled);
                        bmc.bootTarget = QString::fromLatin1(row.target);
                    }
                }
            };
            const RedfishDevice::Pace pace = setupPace();
            RedfishDevice device(at(bmc), bmc.password, pace);
            const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
            bmc.whenAsked = nullptr;
            QVERIFY2(refused, row.name);
            QVERIFY2(codeOf(done) == row.code, (std::string(row.name) + ": " + saidBy(done)).c_str());
            if (row.said == nullptr) {
                QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
                QVERIFY(bmc.inSetup);
                // (Signed in anew, then its computer read, then the restart asked again.)
                const qsizetype signIn = after.indexOf(u"POST /redfish/v1/SessionService/Sessions"_s);
                const qsizetype readThen = after.indexOf(u"GET "_s + bmc.system(), signIn + 1);
                const qsizetype again = after.indexOf(u"POST "_s + bmc.system() + u"/Actions/ComputerSystem.Reset"_s);
                QVERIFY2(signIn >= 0 && readThen > signIn && again > readThen, qPrintable(after.join(u", "_s)));
                continue;
            }
            QVERIFY2(bmc.actions.isEmpty(),
                     (std::string(row.name) + ": " + bmc.actions.join(u", "_s).toStdString()).c_str());
            QVERIFY2(says(done, row.said), (std::string(row.name) + ": " + saidBy(done)).c_str());
            QVERIFY(!bmc.inSetup);
        }
    }

    // The seventh re-check of the outside review of 0.2.1, x1.11: a press that ends saying the server's next boot is an
    // ordinary one (it cleared its override, and the server did not start into its setup) says what an earlier press's
    // change that the controller only queued may still do, where that press's record still stands marked (before: the
    // result said the boots were ordinary ones, and the card said the earlier change might still be made).
    void aResultThatSaysTheNextBootIsAnOrdinaryOneSaysWhatAnEarlierQueuedChangeMayStillDo()
    {
        for (const bool earlier : {false, true}) {
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.drops = {u"ForceRestart"_s};
            const RedfishDevice::Pace pace = setupPace();
            if (earlier) {
                // (A change an earlier press's controller only queued, which may still be made.)
                static_cast<void>(pace.overrides->mayBeSet(bmc.address(), QString(), QDateTime::currentDateTimeUtc()));
                QVERIFY(pace.overrides->markQueued(bmc.address(), QString()));
            }
            RedfishDevice device(at(bmc), bmc.password, pace);
            const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
            QCOMPARE(codeOf(done), std::string("timeout"));
            QVERIFY2(says(done, "so its next boot is an ordinary one"), saidBy(done).c_str());
            QCOMPARE(says(done, "An earlier start into BIOS setup left a change that the controller only queued"),
                     earlier);
            if (earlier) {
                QVERIFY2(says(done, "it may still be made later"), saidBy(done).c_str());
            }
            const qkvm::core::SetupOverrides::Left standing =
                pace.overrides->standing(bmc.address(), device.machine()).value_or(qkvm::core::SetupOverrides::Left{});
            QCOMPARE(standing.queued, earlier);
        }
    }

    void anOverrideTheServerHasNotTakenByTheEndIsClearedAfter()
    {
        // The restart accepted, and nothing came of it: at the press's end the override is cleared, so that no
        // ordinary boot later lands in the setup.
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.drops = {u"ForceRestart"_s};
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("timeout"));
        QVERIFY2(says(done, "the BIOS setup boot override was cleared again, so its next boot is an ordinary one"),
                 saidBy(done).c_str());
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
    }

    void aServerSwitchedOnThatStaysOffIsSaidSoAndClearedAfter()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.power = u"Off"_s;
        bmc.drops = {u"On"_s};
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("action_failed"));
        QVERIFY2(says(done, "the server is still off"), saidBy(done).c_str());
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
    }

    void whereNothingAnswersMayBeSetIsSaid()
    {
        // Nothing of the controller's answers after the restart, to the end and beyond: that the override may be set
        // is said, and how to see to it.
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.startsIntoSetup = false;
        bool once = false;
        bmc.whenAsked = [&bmc, &once](const Asked& asked) {
            if (!once && asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                once = true;
                bmc.unwellFor(60'000);
            }
        };
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("timeout"));
        QVERIFY2(says(done, "may be set and could not be cleared"), saidBy(done).c_str());
        QVERIFY2(says(done, "Look at the server's boot override"), saidBy(done).c_str());
    }

    void aStartWatchedByReadsThatShowNoOverrideIsNotTakenForOne()
    {
        // (Review 4's MEDIUM 2.) After the restart its computer shows no Boot at all, and then a null one: neither says
        // that the server took the override. Watched to the end of the press, and cleared then.
        for (const QJsonValue& shown : {QJsonValue(QJsonValue::Undefined), QJsonValue(QJsonValue::Null)}) {
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.startsIntoSetup = false;
            bmc.whenAsked = [&bmc, shown](const Asked& asked) {
                if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                    bmc.bootSaidAs = shown;
                }
            };
            RedfishDevice device(at(bmc), bmc.password, setupPace());
            const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
            QCOMPARE(codeOf(done), std::string("timeout"));
            QVERIFY2(says(done, "was not seen to start into its BIOS setup"), saidBy(done).c_str());
            QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
            QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
            QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        }
    }

    void aClearingAnsweredTwoHundredThenShownAsNothingIsNoClearing()
    {
        // (Review 4's MEDIUM 2.) The restart refused, the override is cleared again: the clearing is answered 200, and
        // its computer shows an empty Boot after it. That is not seen cleared: it may be set, and that is said.
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.resetStatus = 400;
        bmc.clearAnswer = 200;
        bmc.whenAsked = [&bmc](const Asked& asked) {
            if (asked.method == "PATCH" && asked.body.contains("Disabled")) {
                bmc.bootSaidAs = QJsonObject{};
            }
        };
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("timeout"));
        QVERIFY2(says(done, "power change did not go through"), saidBy(done).c_str());
        QVERIFY2(says(done, "may be set and could not be cleared"), saidBy(done).c_str());
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
    }

    void aRestartRefusedClearsTheOverrideAgain()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.resetStatus = 400;
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("action_failed"));
        QVERIFY2(says(done, "the power change did not go through"), saidBy(done).c_str());
        QVERIFY2(says(done, "the BIOS setup boot override was cleared again"), saidBy(done).c_str());
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
    }

    void aRestartWithNoAnswerIsWatched()
    {
        // The controller took the restart and never answered: whether it went is seen by the server taking the
        // override as it starts.
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.resetNeverAnswered = true;
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(done.ok(), saidBy(done).c_str());
        QVERIFY(bmc.inSetup);
    }

    // Another tool's override set before the press is never touched, a BiosSetup one for every boot among them (the
    // owner's decision of 2026-11-18, b: only one shown after the press's change is qKVM's own).
    void anotherToolsOverrideIsLeftAsItIs()
    {
        for (const auto& [enabled, target] :
             {std::pair(u"Once"_s, u"Pxe"_s), std::pair(u"Continuous"_s, u"BiosSetup"_s)}) {
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.bootEnabled = enabled;
            bmc.bootTarget = target;
            RedfishDevice device(at(bmc), bmc.password, setupPace());
            const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
            QCOMPARE(codeOf(done), std::string("action_failed"));
            QVERIFY2(says(done, qPrintable(u"has a boot override set already (%1, %2)"_s.arg(target, enabled))),
                     saidBy(done).c_str());
            QVERIFY(bootChanges(bmc).isEmpty());
            QVERIFY(bmc.actions.isEmpty());
            QCOMPARE(bmc.bootEnabled, enabled);
        }
    }

    // A board that keeps "Once" as "Continuous" (the owner's decision of 2026-11-18, b): after the press's change, a
    // BiosSetup override kept for every boot is qKVM's own (none was there before the press: it is refused where one
    // is). Its change answered 204, the server is restarted, watched to the press's end (so that it has its time to
    // start into its setup with it), and the override cleared then, in one more change, and said; the record goes, as
    // for any press that cleared what it set. Where that clearing is refused, or answered 202 and read back as kept
    // for every boot still, "may be set" is said, and the record stands.
    void aBoardThatKeepsOnceAsContinuousHasQkvmsOwnOverrideClearedAfterTheRestart()
    {
        enum class Clearing { made, refused, answeredButStillShown };
        for (const Clearing clearing : {Clearing::made, Clearing::refused, Clearing::answeredButStillShown}) {
            const bool refused = clearing != Clearing::made;
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.keepsOnceAs = u"Continuous"_s;
            if (clearing == Clearing::refused) {
                bmc.clearStatus = 400;
            } else if (clearing == Clearing::answeredButStillShown) {
                stillShownForEveryBootAfterTheClearing(bmc);
                bmc.clearAnswer = 202;
            }
            const RedfishDevice::Pace pace = setupPace();
            RedfishDevice device(at(bmc), bmc.password, pace);
            QElapsedTimer took;
            took.start();
            const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
            QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
            QVERIFY(bmc.inSetup);
            QVERIFY2(says(pressed, "The server was restarted with its BIOS setup boot override set, but its "
                                   "controller kept the override for every boot ('Continuous') in place of the next "
                                   "one only"),
                     saidBy(pressed).c_str());
            QVERIFY2(took.elapsed() >= pace.setupPatienceMs - 100, "qKVM's own override was cleared before the end");
            if (!refused) {
                QVERIFY2(pressed.ok(), saidBy(pressed).c_str());
                QVERIFY2(says(pressed, "qKVM cleared it again, so the server's later boots are ordinary ones"),
                         saidBy(pressed).c_str());
                QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
                QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
                QVERIFY(pace.overrides->all().isEmpty());
            } else {
                QCOMPARE(codeOf(pressed), std::string("timeout"));
                QVERIFY2(says(pressed, "may be set and could not be cleared"), saidBy(pressed).c_str());
                QVERIFY(pace.overrides->standing(bmc.address(), device.machine()).has_value());
            }
        }
    }

    // The third re-check of the outside review of 0.2.1, t1.1: ...but only where the controller took the restart (2xx).
    // One it answered with an error of its own, or never answered, may have been done or not: the press ends as one
    // that leaves that open ("timeout"), the override cleared again as ever, and nothing says the server was restarted,
    // whatever reads showed the override kept for every boot (the read right before the restart, or those after it,
    // which show it so either way: no boot takes it). So where it only accepted the restart (a 202), to be done later,
    // and never did it; and where another tool clears the override after a restart answered with an error: "Disabled"
    // is no boot taking an override kept for every boot, and no word of a start (the fourth re-check of the outside
    // review of 0.2.1, of t1.1: both were told as done).
    void aRestartTheControllerDidNotTakeIsNotToldAsDoneOnABoardThatKeepsOnceForEveryBoot_data()
    {
        QTest::addColumn<int>("resetStatus");    // its answer to the restart (0: as it takes it)
        QTest::addColumn<bool>("neverAnswered"); // ...or none at all, the restart done
        QTest::addColumn<bool>("readsFail");     // its computer not to be read from the restart on
        QTest::addColumn<bool>("dropped");       // ...or accepted (a 202), and nothing done
        QTest::addColumn<bool>("clearedBy");     // another tool clears the override as the restart is sent
        QTest::newRow("an error of its own, its computer read after") << 500 << false << false << false << false;
        QTest::newRow("an error of its own, its computer not read after") << 500 << false << true << false << false;
        QTest::newRow("never answered, its computer not read after") << 0 << true << true << false << false;
        QTest::newRow("accepted, and never done") << 0 << false << false << true << false;
        QTest::newRow("an error of its own, then cleared by another tool") << 500 << false << false << false << true;
    }

    void aRestartTheControllerDidNotTakeIsNotToldAsDoneOnABoardThatKeepsOnceForEveryBoot()
    {
        QFETCH(int, resetStatus);
        QFETCH(bool, neverAnswered);
        QFETCH(bool, readsFail);
        QFETCH(bool, dropped);
        QFETCH(bool, clearedBy);
        RedfishByHand bmc;
        offersSetup(bmc);
        // (Offered, so that the order the restarts are chosen in shows in what was asked: ForceRestart first. v1.6.)
        bmc.offered << u"GracefulRestart"_s << u"PowerCycle"_s;
        bmc.keepsOnceAs = u"Continuous"_s;
        bmc.resetStatus = resetStatus;
        bmc.resetNeverAnswered = neverAnswered;
        if (dropped) {
            bmc.drops = {u"ForceRestart"_s};
        }
        bmc.whenAsked = [&bmc, readsFail, clearedBy](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                if (readsFail) {
                    bmc.systemUnwell = true; // (the clearing at the end not read either: said so)
                }
                if (clearedBy) {
                    bmc.bootEnabled = u"Disabled"_s; // (by somebody else, just now)
                    bmc.bootTarget = u"None"_s;
                }
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(!pressed.ok(), saidBy(pressed).c_str());
        QCOMPARE(codeOf(pressed), std::string("timeout"));
        // (A restart was what was asked, whatever the controller answered: v1.6.)
        QCOMPARE(bmc.resetsAsked, QStringList{u"ForceRestart"_s});
        QVERIFY2(!says(pressed, "The server was restarted"), saidBy(pressed).c_str());
        QVERIFY2(says(pressed, "The server was told to restart, and was not seen to start into its BIOS setup"),
                 saidBy(pressed).c_str());
        QVERIFY2(says(pressed, "its controller kept the override for every boot ('Continuous')"),
                 saidBy(pressed).c_str());
        // The clearing went (the fourth re-check of the outside review of 0.2.1, u1.4): the override was set and
        // cleared again where its computer is read; where it is not, nothing is changed on it blind, and the press says
        // that the override may be set still.
        if (readsFail) {
            QVERIFY2(says(pressed, "may be set and could not be cleared"), saidBy(pressed).c_str());
            QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        } else if (clearedBy) {
            // (Read cleared by somebody, after the change was made and seen kept for every boot: nothing is sent over
            // it at the end, whatever it may be by then; the fifth re-check of the outside review of 0.2.1, v1.1.)
            QVERIFY2(says(pressed, "was cleared by something else, and qKVM sent nothing over it"),
                     saidBy(pressed).c_str());
            QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
            QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        } else {
            QVERIFY2(says(pressed, "the BIOS setup boot override was cleared again"), saidBy(pressed).c_str());
            QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
            QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        }
    }

    // The fifth re-check of the outside review of 0.2.1, v1.1: a board that keeps the override for every boot, read
    // cleared by somebody after the restart, and then set again by another tool (to the very bytes of this press's
    // one-time request) before the press ends: nothing is sent over it, it is left as it is, and the press says so; the
    // clearing at the end that wrote "Disabled" over a boot choice set after the read is not made.
    void anOverrideSetAgainAfterSomebodyClearedOneKeptForEveryBootIsLeftAsItIs()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.keepsOnceAs = u"Continuous"_s;
        bool restarted = false;
        int readsAfter = 0;
        bmc.whenAsked = [&bmc, &restarted, &readsAfter](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                restarted = true;
                return;
            }
            if (restarted && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                if (++readsAfter == 1) {
                    bmc.bootEnabled = u"Disabled"_s; // (cleared by somebody)
                    bmc.bootTarget = u"None"_s;
                } else if (readsAfter == 2) {
                    bmc.bootEnabled = u"Once"_s; // (and set again, by somebody)
                    bmc.bootTarget = u"BiosSetup"_s;
                }
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(readsAfter >= 2, "the board was not read as the test wants");
        QVERIFY2(!pressed.ok(), saidBy(pressed).c_str());
        QCOMPARE(codeOf(pressed), std::string("timeout"));
        QVERIFY2(says(pressed, "stands again after something cleared it"), saidBy(pressed).c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QCOMPARE(bmc.bootTarget, u"BiosSetup"_s);
    }

    // ...and v1.2: a board that kept the override for every boot at the read before the restart, and shows it as the
    // one-time one after it (moved between two reads), is read as it is now: a boot that takes it ends the watch at
    // once as one that started into its setup, and nothing is cleared after it (before: the earlier reading stayed, the
    // watch ran to its end, and the press said it was not seen to start).
    void aBoardThatMovesItsOverrideFromEveryBootToTheNextOneOnlyIsReadAsItIsNow()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.keepsOnceAs = u"Continuous"_s;
        // (The boot is the hook's to say: the fixture would take a one-time override itself.)
        bmc.startsIntoSetup = false;
        bool restarted = false;
        int readsAfter = 0;
        bmc.whenAsked = [&bmc, &restarted, &readsAfter](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                restarted = true;
                return;
            }
            if (restarted && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                if (++readsAfter == 1) {
                    bmc.bootEnabled = u"Once"_s; // (moved to the next boot only)
                    bmc.bootTarget = u"BiosSetup"_s;
                } else if (readsAfter == 2) {
                    bmc.bootEnabled = u"Disabled"_s; // (taken by the boot)
                    bmc.bootTarget = u"None"_s;
                }
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(readsAfter >= 2, "the board was not read as the test wants");
        QVERIFY2(pressed.ok(), saidBy(pressed).c_str());
        // (A boot that took it: the watch ended on that read, and the press says nothing of an override cleared by
        // something else. Read as kept for every boot, the watch would have run on to its end and said so.)
        QCOMPARE(readsAfter, 2);
        QVERIFY2(!says(pressed, "cleared"), saidBy(pressed).c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QVERIFY(pace.overrides->all().isEmpty());
    }

    // ...and the same at the read right before a restart asked again after a 401 (v1.2, the first of the three reads
    // that decide): read as kept for every boot right before the restart that was refused, and as the one-time one
    // right before the one asked again, it is the one-time one, and a boot that takes it ends the watch as a start.
    void aBoardThatMovesItsOverrideBetweenTheReadsOfARestartAskedAgainIsReadAsItIsNow()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.keepsOnceAs = u"Continuous"_s;
        int resets = 0;
        int readsAfterTheSecond = 0;
        bmc.whenAsked = [&bmc, &resets, &readsAfterTheSecond](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                if (++resets == 1) {
                    bmc.sessions.clear();        // (the session ran out: 401, and signed in anew)
                    bmc.bootEnabled = u"Once"_s; // (moved to the next boot only, before the read that comes then)
                    bmc.bootTarget = u"BiosSetup"_s;
                } else {
                    bmc.bootEnabled = u"Disabled"_s; // (taken by the boot)
                    bmc.bootTarget = u"None"_s;
                }
                return;
            }
            if (resets >= 2 && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                ++readsAfterTheSecond;
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QCOMPARE(resets, 2);
        QVERIFY2(pressed.ok(), saidBy(pressed).c_str());
        QVERIFY2(!says(pressed, "cleared"), saidBy(pressed).c_str());
        // (The watch ended on its first read: read as kept for every boot, it would have run on to its end.)
        QCOMPARE(readsAfterTheSecond, 1);
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QVERIFY(pace.overrides->all().isEmpty());
    }

    // The sixth re-check of the outside review of 0.2.1, w1.1: a board that keeps the override for every boot, read
    // cleared by somebody after the restart, set again by another tool (to the very bytes of this press's one-time
    // request), and cleared again, the server on all the while, is no start that took this press's override: the press
    // is not told as done, and a record of an earlier press, marked as a change the controller may still make, stands
    // (before: "taken" was set at the last read, and the press's end let go of every record of the card, that one
    // too). Nothing is sent over what stands at the end.
    void anOverrideSetAndClearedAgainAfterSomebodyClearedOneKeptForEveryBootIsNoBootThatTookIt()
    {
        using Left = qkvm::core::SetupOverrides::Left;
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.keepsOnceAs = u"Continuous"_s;
        bmc.startsIntoSetup = false; // (the boots are the hook's to say)
        const RedfishDevice::Pace pace = setupPace();
        // (A change an earlier press's controller only queued, which may still be made.)
        static_cast<void>(pace.overrides->mayBeSet(bmc.address(), QString(), QDateTime::currentDateTimeUtc()));
        QVERIFY(pace.overrides->markQueued(bmc.address(), QString()));
        bool restarted = false;
        int readsAfter = 0;
        bmc.whenAsked = [&bmc, &restarted, &readsAfter](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                restarted = true;
                return;
            }
            if (restarted && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                ++readsAfter;
                const bool set = readsAfter == 2; // (cleared by somebody, set again, cleared again: and on from there)
                bmc.bootEnabled = set ? u"Once"_s : u"Disabled"_s;
                bmc.bootTarget = set ? u"BiosSetup"_s : u"None"_s;
            }
        };
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(readsAfter >= 3, "the board was not read as the test wants");
        QVERIFY2(!pressed.ok(), saidBy(pressed).c_str());
        QCOMPARE(codeOf(pressed), std::string("timeout"));
        QVERIFY2(!says(pressed, "restarted into its setup"), saidBy(pressed).c_str());
        QVERIFY2(says(pressed, "was cleared by something else, and qKVM sent nothing over it"),
                 saidBy(pressed).c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QVERIFY2(pace.overrides->standing(bmc.address(), device.machine()).value_or(Left{}).queued,
                 "the earlier press's record, marked as a change the controller may still make, was let go of");
    }

    // ...and w1.2: the press's end, where it reads nothing of the override after it was seen cleared by somebody (a
    // board that gives no Boot at that moment), sends nothing over what may be another tool's choice, and says it does
    // not know: it does not promise that later boots are ordinary ones (before: it ended as a read that shows
    // "Disabled" does, and said so).
    void aFinalReadThatSaysNothingOfTheOverrideAfterSomebodyClearedOneKeptForEveryBootPromisesNothing()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.keepsOnceAs = u"Continuous"_s;
        bmc.startsIntoSetup = false;
        bool restarted = false;
        int readsAfter = 0;
        bmc.whenAsked = [&bmc, &restarted, &readsAfter](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                restarted = true;
                return;
            }
            if (restarted && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                if (++readsAfter == 1) {
                    bmc.bootEnabled = u"Disabled"_s; // (cleared by somebody)
                    bmc.bootTarget = u"None"_s;
                } else {
                    bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined); // (and then no word of it at all)
                }
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(readsAfter >= 2, "the board was not read as the test wants");
        QVERIFY2(!pressed.ok(), saidBy(pressed).c_str());
        QCOMPARE(codeOf(pressed), std::string("timeout"));
        QVERIFY2(says(pressed, "its controller did not say the boot override at the end"), saidBy(pressed).c_str());
        QVERIFY2(!says(pressed, "so the server's later boots are ordinary ones"), saidBy(pressed).c_str());
        QVERIFY2(!says(pressed, "so its next boot is an ordinary one"), saidBy(pressed).c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
    }

    // ...and v1.1's other half, and v1.2's third read (the sixth re-check of the outside review of 0.2.1): the press's
    // end, with no time for a watch (the patience is nil, so that the clearing's read is the first after the restart:
    // `setupPatienceMs = 0` with a positive `setupWithinMs`), is the first to see what the board shows. A board that
    // shows the override kept for every boot cleared by then, by somebody, has nothing sent over it (before: "Disabled"
    // was written over what may be another tool's choice made since the read). One that shows it as the one-time
    // override now, moved since the read before the restart, is cleared as that, and is not told as kept for every
    // boot (before: the reading of the read before the restart stayed).
    void theClearingsOwnReadIsReadAsTheBoardShowsItNow_data()
    {
        QTest::addColumn<QString>("enabled");
        QTest::addColumn<QString>("target");
        QTest::addColumn<bool>("cleared"); // ...it shows "Disabled": nothing is sent
        QTest::newRow("cleared by somebody") << u"Disabled"_s << u"None"_s << true;
        QTest::newRow("moved to the next boot only") << u"Once"_s << u"BiosSetup"_s << false;
    }

    void theClearingsOwnReadIsReadAsTheBoardShowsItNow()
    {
        QFETCH(const QString, enabled);
        QFETCH(const QString, target);
        QFETCH(const bool, cleared);
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.keepsOnceAs = u"Continuous"_s;
        bmc.startsIntoSetup = false;
        bool restarted = false;
        bmc.whenAsked = [&bmc, &restarted, enabled, target](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                restarted = true;
                bmc.bootEnabled = enabled; // (by somebody else, just now)
                bmc.bootTarget = target;
            }
        };
        RedfishDevice::Pace pace = setupPace();
        pace.setupPatienceMs = 0;
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY(restarted);
        QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
        if (cleared) {
            QVERIFY2(pressed.ok(), saidBy(pressed).c_str());
            QVERIFY2(says(pressed, "something else cleared it before qKVM did, and qKVM sent nothing over it"),
                     saidBy(pressed).c_str());
            QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        } else {
            QVERIFY2(!pressed.ok(), saidBy(pressed).c_str());
            QCOMPARE(codeOf(pressed), std::string("timeout"));
            QVERIFY2(says(pressed, "was not seen to start into its BIOS setup"), saidBy(pressed).c_str());
            QVERIFY2(!says(pressed, "kept the override for every boot"), saidBy(pressed).c_str());
            QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
            QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        }
    }

    // The fifth re-check of the outside review of 0.2.1, of t1.1: a restart the controller answered with an error of
    // its own, and then the override read as another tool's, or read cleared, is not told as done or as taken into the
    // setup: it is not known, and the press says so ("timeout"), the other tool's override left as it is.
    void aRestartAnsweredWithAnErrorIsNotToldAsDoneWhereAnotherToolChangedTheOverride_data()
    {
        QTest::addColumn<QString>("enabled");
        QTest::addColumn<QString>("target");
        QTest::addColumn<QString>("said");
        QTest::newRow("another tool's network boot")
            << u"Once"_s << u"Pxe"_s << u"the boot override is another tool's now (Pxe, Once)"_s;
        QTest::newRow("cleared") << u"Disabled"_s << u"None"_s
                                 << u"the BIOS setup boot override was seen cleared afterwards"_s;
    }

    void aRestartAnsweredWithAnErrorIsNotToldAsDoneWhereAnotherToolChangedTheOverride()
    {
        QFETCH(const QString, enabled);
        QFETCH(const QString, target);
        QFETCH(const QString, said);
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.offered << u"GracefulRestart"_s << u"PowerCycle"_s; // (as above: v1.6)
        bmc.resetStatus = 500;
        bool restarted = false;
        bool changed = false;
        bmc.whenAsked = [&bmc, &restarted, &changed, enabled, target](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                restarted = true;
                return;
            }
            if (restarted && !changed && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                changed = true;
                bmc.bootEnabled = enabled; // (by somebody else, just now)
                bmc.bootTarget = target;
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(changed, "the board was not read as the test wants");
        QVERIFY2(!pressed.ok(), saidBy(pressed).c_str());
        QCOMPARE(codeOf(pressed), std::string("timeout"));
        QCOMPARE(bmc.resetsAsked, QStringList{u"ForceRestart"_s});
        QVERIFY2(says(pressed, "its controller answered with an error of its own"), saidBy(pressed).c_str());
        QVERIFY2(says(pressed, qPrintable(said)), saidBy(pressed).c_str());
        QVERIFY2(!says(pressed, "restarted into its setup"), saidBy(pressed).c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, enabled);
        QCOMPARE(bmc.bootTarget, target);
    }

    // The fourth re-check of the outside review of 0.2.1, u1.3: the same for a server that was off, whose switching on
    // its controller answered with an error of its own, and that is read off after it: not told as taken (said not to
    // have said it took it), cleared again, and nothing says it was switched on.
    void aSwitchingOnTheControllerDidNotTakeIsNotToldAsTakenOnABoardThatKeepsOnceForEveryBoot_data()
    {
        QTest::addColumn<QString>("keepsOnceAs");
        QTest::newRow("its override as it is") << QString();
        QTest::newRow("its override kept for every boot") << u"Continuous"_s;
    }

    void aSwitchingOnTheControllerDidNotTakeIsNotToldAsTakenOnABoardThatKeepsOnceForEveryBoot()
    {
        QFETCH(QString, keepsOnceAs);
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.offered << u"ForceOn"_s; // (so that switching on is the plain "On" and not another kind: v1.6)
        bmc.power = u"Off"_s;
        bmc.resetStatus = 500;
        if (!keepsOnceAs.isEmpty()) {
            bmc.keepsOnceAs = keepsOnceAs;
        }
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        QVERIFY2(!pressed.ok(), saidBy(pressed).c_str());
        // What was asked of the controller was a switching on, and nothing else (the fifth re-check of the outside
        // review of 0.2.1, v1.6): its error was of that.
        QCOMPARE(bmc.resetsAsked, QStringList{u"On"_s});
        QVERIFY2(!says(pressed, "was switched on"), saidBy(pressed).c_str());
        QVERIFY2(!says(pressed, "accepted switching on"), saidBy(pressed).c_str());
        QVERIFY2(says(pressed, "Its controller did not say it took switching on, and the server is still off"),
                 saidBy(pressed).c_str());
        QVERIFY2(says(pressed, "the BIOS setup boot override was cleared again"), saidBy(pressed).c_str());
        QCOMPARE(keepsOnceAs.isEmpty(), !says(pressed, "kept the override for every boot ('Continuous')"));
        QCOMPARE(bmc.power, u"Off"_s);
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
    }

    // The sixth re-check of the outside review of 0.2.1, w1.5: a switching on the controller answered with an error of
    // its own, and the server then on with its override cleared, or another tool's in its place: told as a switching
    // on, the request that left the PC, not as a restart (before: "The server was told to restart").
    void aSwitchingOnThatFailedIsToldAsASwitchingOnWhereTheServerThenShowsItselfOn_data()
    {
        QTest::addColumn<QString>("enabled");
        QTest::addColumn<QString>("target");
        QTest::addColumn<QString>("said");
        QTest::newRow("cleared") << u"Disabled"_s << u"None"_s
                                 << u"the BIOS setup boot override was seen cleared afterwards"_s;
        QTest::newRow("another tool's network boot")
            << u"Once"_s << u"Pxe"_s << u"the boot override is another tool's now (Pxe, Once)"_s;
    }

    void aSwitchingOnThatFailedIsToldAsASwitchingOnWhereTheServerThenShowsItselfOn()
    {
        QFETCH(const QString, enabled);
        QFETCH(const QString, target);
        QFETCH(const QString, said);
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.offered << u"ForceOn"_s;
        bmc.power = u"Off"_s;
        bmc.resetStatus = 500;
        bmc.whenAsked = [&bmc, enabled, target](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                bmc.power = u"On"_s; // (switched on by somebody else, who also changed the override)
                bmc.bootEnabled = enabled;
                bmc.bootTarget = target;
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QCOMPARE(bmc.resetsAsked, QStringList{u"On"_s});
        QVERIFY2(!pressed.ok(), saidBy(pressed).c_str());
        QCOMPARE(codeOf(pressed), std::string("timeout"));
        QVERIFY2(says(pressed, "The server was told to switch on, and its controller answered with an error of "
                               "its own"),
                 saidBy(pressed).c_str());
        QVERIFY2(!says(pressed, "told to restart"), saidBy(pressed).c_str());
        QVERIFY2(says(pressed, qPrintable(said)), saidBy(pressed).c_str());
        QVERIFY2(!says(pressed, "was restarted"), saidBy(pressed).c_str());
    }

    // ...and one that shows it so before the restart (its change only queued, and read back as "Continuous", or read so
    // before its task's first look): nothing is restarted, qKVM's own override is cleared at once, and that is said;
    // the queue too, its mark kept.
    void aBoardThatShowsOnceKeptAsContinuousBeforeTheRestartHasItClearedAndRestartsNothing()
    {
        for (const bool followed : {false, true}) {
            RedfishByHand bmc;
            offersSetup(bmc);
            const QString monitor = u"/redfish/v1/TaskService/Tasks/7/Monitor"_s;
            if (followed) {
                bmc.bootQueuedAs = Answered(202, {}, "application/json", {"Location: " + monitor.toLatin1()});
                bmc.tasks.insert(monitor, {Answered(202, {})});
            } else {
                bmc.bootNotKept = true;
            }
            bmc.whenAsked = [&bmc](const Asked& asked) {
                if (asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                    bmc.bootEnabled = u"Continuous"_s;
                    bmc.bootTarget = u"BiosSetup"_s;
                }
            };
            const RedfishDevice::Pace pace = followed ? taskPace() : setupPace();
            auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
            const base::Result<qkvm::core::Done> pressed = doneBy(*device, "bios_setup");
            QCOMPARE(codeOf(pressed), std::string("action_failed"));
            QVERIFY2(says(pressed, "Nothing was restarted: the controller set the BIOS setup boot override for every "
                                   "boot ('Continuous') in place of the next one only; the BIOS setup boot override "
                                   "was cleared again."),
                     saidBy(pressed).c_str());
            QVERIFY2(says(pressed, "queued the change"), saidBy(pressed).c_str());
            QVERIFY(bmc.actions.isEmpty());
            QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
            QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
            QVERIFY(pace.overrides->standing(bmc.address(), device->machine())
                        .value_or(qkvm::core::SetupOverrides::Left{})
                        .queued);
            // (Read before its task's first look, and cleared then.)
            QCOMPARE(bmc.asked(u"GET "_s + monitor), 0);
            device.reset();
            pace.goodbyes->finish(pace.signOutWithinMs);
        }
    }

    // The fourth re-check of the outside review of 0.2.1, of r1.1: only a 204, the standard's word that the change was
    // made in full as sent, is the controller's word to restart on where the read right before the restart shows the
    // override kept for every boot. A 200 that showed it "Once", the read then "Continuous", has nothing restarted, as
    // a read back that shows it so: before, the server was restarted on that 200.
    void aChangeAnsweredWithA200IsNoWordToRestartOnAnOverrideKeptForEveryBoot()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootQueuedAs = Answered(200, "{\"Boot\": {\"BootSourceOverrideEnabled\": \"Once\", "
                                         "\"BootSourceOverrideTarget\": \"BiosSetup\"}}");
        bmc.whenAsked = [&bmc](const Asked& asked) {
            if (asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                bmc.bootEnabled = u"Continuous"_s; // (as its board keeps it, whatever its answer showed)
                bmc.bootTarget = u"BiosSetup"_s;
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QCOMPARE(codeOf(pressed), std::string("action_failed"));
        QVERIFY2(says(pressed, "Nothing was restarted: the controller set the BIOS setup boot override for every boot "
                               "('Continuous') in place of the next one only; the BIOS setup boot override was "
                               "cleared again."),
                 saidBy(pressed).c_str());
        QVERIFY2(bmc.actions.isEmpty(), qPrintable(bmc.actions.join(u", "_s)));
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
    }

    // ...and a change answered with a 200 that shows nothing of it, never read back (the read back failed, its time
    // over), is restarted on only where the read right before the restart says nothing of the override: one that shows
    // it off there was not made, or went, and the restart would not land in the setup. Nothing is restarted then, and
    // that is said (the fourth re-check of the outside review of 0.2.1, of r1.1: it was restarted).
    void aChangeAnsweredWithA200ThatShowsNothingIsHeldToTheOverrideRightBeforeTheRestart_data()
    {
        QTest::addColumn<bool>("saysNothing"); // the read right before the restart says nothing of the override
        QTest::newRow("shown off") << false;
        QTest::newRow("not said") << true;
    }

    void aChangeAnsweredWithA200ThatShowsNothingIsHeldToTheOverrideRightBeforeTheRestart()
    {
        QFETCH(bool, saysNothing);
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootQueuedAs = Answered(200, "{}");
        bool changed = false;
        int reads = 0; // (of its computer after the change)
        bmc.whenAsked = [&bmc, &changed, &reads, saysNothing](const Asked& asked) {
            if (asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                changed = true;
                bmc.systemUnwell = true; // (the read back fails)
                return;
            }
            if (changed && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                ++reads;
                bmc.systemUnwell = reads == 1; // (the read back, and only that one)
                if (reads == 2 && saysNothing) {
                    bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined);
                } else {
                    bmc.bootSaidAs.reset();
                }
            }
        };
        RedfishDevice::Pace pace = setupPace();
        pace.confirmWithinMs = 0; // (read back once)
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(reads >= 2, saidBy(pressed).c_str());
        if (saysNothing) {
            QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
            return;
        }
        QCOMPARE(codeOf(pressed), std::string("action_failed"));
        QVERIFY2(says(pressed, "Nothing was restarted: the server did not show its BIOS setup boot override set right "
                               "before the restart; the BIOS setup boot override was cleared again."),
                 saidBy(pressed).c_str());
        QVERIFY2(bmc.actions.isEmpty(), qPrintable(bmc.actions.join(u", "_s)));
    }

    // The fifth re-check of the outside review of 0.2.1, of r1.1: a Location beside a change answered with a 200 that
    // shows it made is no word that the change was only queued where it names no task (the computer's own, say). The
    // read right before the restart that shows the override off (another tool cleared it) has nothing restarted then.
    // Before, any Location counted the change as queued, which goes on the controller's word whatever that read shows.
    void aLocationThatNamesNoTaskIsNoQueue()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootQueuedAs = Answered(200,
                                    "{\"Boot\": {\"BootSourceOverrideEnabled\": \"Once\", "
                                    "\"BootSourceOverrideTarget\": \"BiosSetup\"}}",
                                    "application/json", {"Location: " + bmc.system().toLatin1()});
        bool changed = false;
        bmc.whenAsked = [&bmc, &changed](const Asked& asked) {
            if (asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                changed = true;
                return;
            }
            if (changed && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                // (Cleared by another tool, right before the restart.)
                bmc.bootEnabled = u"Disabled"_s;
                bmc.bootTarget = u"None"_s;
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> pressed = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(changed, saidBy(pressed).c_str());
        QCOMPARE(codeOf(pressed), std::string("action_failed"));
        QVERIFY2(says(pressed, "Nothing was restarted: the server did not show its BIOS setup boot override set right "
                               "before the restart"),
                 saidBy(pressed).c_str());
        QVERIFY2(bmc.actions.isEmpty(), qPrintable(bmc.actions.join(u", "_s)));
        // (Nothing was queued: no warning of a queued change beside it, and no record marked so. The sixth re-check of
        // the outside review of 0.2.1, w1.6: a build that still counted the computer's own Location as a task refused
        // the restart all the same, and left both.)
        QVERIFY2(!says(pressed, "queued"), saidBy(pressed).c_str());
        QVERIFY2(!pace.overrides->standing(bmc.address(), device.machine())
                      .value_or(qkvm::core::SetupOverrides::Left{})
                      .queued,
                 "a change that was not queued left a record marked as one the controller may still make");
        QVERIFY(pace.overrides->all().isEmpty());
    }

    // Nor is qKVM's own override kept for every boot an override off to a look of the wall (its record stands, and its
    // card says it, once its doubt is over), nor to the clearing on the way out, which clears it (the owner's decision
    // of 2026-11-18, b).
    void qkvmsOwnOverrideForEveryBootIsNoOverrideOffToALookOrOnTheWayOut()
    {
        {
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.keepsOnceAs = u"Continuous"_s;
            bmc.clearStatus = 400;
            RedfishDevice::Pace pace = setupPace();
            qint64 steady = 0;
            pace.overrides = std::make_shared<qkvm::core::SetupOverrides>(
                QString(), [] { return QDateTime::currentDateTimeUtc(); }, [&steady] { return steady; });
            auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
            QCOMPARE(codeOf(doneBy(*device, "bios_setup")), std::string("timeout"));
            steady += qkvm::core::SetupOverrides::longestDoubtMs + 1;
            QCOMPARE(bmc.bootEnabled, u"Continuous"_s);
            QVERIFY2(leftOnTheCard(*device) == qkvm::core::SetupOverrides::onTheCard(),
                     "a look took qKVM's own override for every boot for another tool's, and let its record go");
            QVERIFY(pace.overrides->standing(bmc.address(), device->machine()).has_value());
            device.reset();
            pace.goodbyes->finish(pace.signOutWithinMs);
        }
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.keepsOnceAs = u"Continuous"_s;
        RedfishDevice::Pace pace = setupPace();
        pace.setupPatienceMs = 20'000;
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        const auto answer = std::make_shared<std::optional<base::Result<qkvm::core::Done>>>();
        device->act(qkvm::core::Action::plain(u"bios_setup"_s),
                    [answer](const base::Result<qkvm::core::Done>& came) { *answer = came; });
        QTRY_COMPARE_WITH_TIMEOUT(bmc.actions, QStringList{u"system ForceRestart"_s}, 10000);
        QTest::qWait(300);
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QVERIFY2(bmc.bootEnabled == u"Disabled"_s,
                 "the clearing on the way out left qKVM's own override for every boot");
        QVERIFY(!pace.overrides->standing(bmc.address(), QString()).has_value());
        // And where the clearing on the way out is read back as kept for every boot still, for the whole of its time,
        // it is not taken for an override off: the record stands.
        RedfishByHand still;
        offersSetup(still);
        still.keepsOnceAs = u"Continuous"_s;
        stillShownForEveryBootAfterTheClearing(still);
        RedfishDevice::Pace stillPace = setupPace();
        stillPace.setupPatienceMs = 20'000;
        auto stillDevice = std::make_unique<RedfishDevice>(at(still), still.password, stillPace);
        stillDevice->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(still.actions, QStringList{u"system ForceRestart"_s}, 10000);
        QTest::qWait(300);
        stillDevice.reset();
        stillPace.goodbyes->finish(stillPace.signOutWithinMs);
        QCOMPARE(bootChanges(still), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QVERIFY2(stillPace.overrides->standing(still.address(), QString()).has_value(),
                 "the clearing on the way out took qKVM's own override for every boot, read back, for one off");
    }

    void aChangeAnsweredWithAnErrorIsClearedAndNothingRestarted()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootStatus = 503;
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(says(done, "Nothing was restarted: the controller answered the BIOS setup boot override with an error "
                            "of its own"),
                 saidBy(done).c_str());
        QVERIFY2(says(done, "the BIOS setup boot override was cleared again"), saidBy(done).c_str());
        QVERIFY(bmc.actions.isEmpty());
        QCOMPARE(bootChanges(bmc).constLast(), u"Disabled"_s);
    }

    void aChangeRefusedSetsNothingAndRestartsNothing()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootStatus = 400;
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("action_failed"));
        QVERIFY(bmc.actions.isEmpty());
        QCOMPARE(bootChanges(bmc), QStringList());
        // (Noted as it went, and let go of at the no: nothing was set, review 4's MEDIUM 1.)
        QVERIFY(pace.overrides->all().isEmpty());
    }

    void aChangeNotShownIsClearedAndNothingRestarted()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootNotKept = true;
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(says(done, "does not show it set"), saidBy(done).c_str());
        QVERIFY(bmc.actions.isEmpty());
        QCOMPARE(bootChanges(bmc).constLast(), u"Disabled"_s);
    }

    void aChangeTooSlowForItsRestartIsClearedAndNothingRestarted()
    {
        // The change is answered only after the restart's whole time, whenever it went (its answer waited for: it is
        // that it comes too late that stops the restart, on a loaded machine too); its clearing at once.
        RedfishByHand bmc;
        offersSetup(bmc);
        RedfishDevice::Pace pace = setupPace();
        bmc.bootTakesMs = pace.setupWithinMs + 500;
        pace.bootQuietMs = pace.setupWithinMs + 2000;
        bmc.whenAsked = [&bmc](const Asked& asked) {
            if (asked.method == "PATCH" && asked.body.contains("Disabled")) {
                bmc.bootTakesMs = 0;
            }
        };
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(says(done, "took more than 4 seconds before the restart"), saidBy(done).c_str());
        QVERIFY(bmc.actions.isEmpty());
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
    }

    void aControllerThatWillNotTakeItsOwnMarkIsToldTheChangeIsMeant()
    {
        // It hands out weak marks and refuses them back (412): the computer read and looked at again, and the change
        // sent as meant whatever the state.
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.strictMarks = true;
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(done.ok(), saidBy(done).c_str());
        QVERIFY(bmc.ifMatches.contains("*"_ba));
        QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
    }

    void aServerBetweenStatesIsLeftAlone()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.power = u"PoweringOn"_s;
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(says(done, "Nothing was done: the server is changing its state just now (PoweringOn)"),
                 saidBy(done).c_str());
        QVERIFY(bootChanges(bmc).isEmpty());
        QVERIFY(bmc.actions.isEmpty());
    }

    void anotherServerAtTheAddressIsSentNothing()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        bmc.anotherServer();
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("another_machine"));
        QVERIFY(bootChanges(bmc).isEmpty());
        QVERIFY(bmc.actions.isEmpty());
    }

    // --- the outside review of 0.2.0, area 5 (MEDIUM 5.7 to 5.9) ----------------------------------------------------

    void aServerSwitchedOnThatStaysOffIsNotDoneThoughItsOverrideIsGone()
    {
        // (5.7) Switched on, it stays off, and its controller drops the one-time override all the same: "Disabled" is
        // read while the server is off. That is no start into its setup, and the press says the server is still off
        // ("power is checked, not believed"; before: "Done").
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.power = u"Off"_s;
        bmc.drops = {u"On"_s};
        bmc.whenAsked = [&bmc](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                bmc.bootEnabled = u"Disabled"_s;
            }
        };
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("action_failed"));
        QVERIFY2(says(done, "the server is still off"), saidBy(done).c_str());
        QCOMPARE(bmc.power, u"Off"_s);
        bmc.whenAsked = nullptr;
    }

    void aClearingAnsweredTwoHundredFourIsReadBack()
    {
        // (5.7) The restart refused, the override is cleared again: the clearing is answered 204 and not made. A 204 is
        // not a read: the override is read back, still shows set, and the press says it may be set (before: cleared,
        // unread, and the record let go of).
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.resetStatus = 400;
        bmc.clearNotKept = true;
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("timeout"));
        QVERIFY2(says(done, "may be set and could not be cleared"), saidBy(done).c_str());
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QVERIFY(pace.overrides->standing(bmc.address(), device.machine()).has_value());
    }

    void anOverrideThatCannotBeReadIsNotTakenForNone()
    {
        // (5.8) A provisioning tool set a one-time network boot, and the controller's read leaves out whether an
        // override is set (no BootSourceOverrideEnabled): that is not "none set". Nothing is changed, nothing
        // restarted.
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootSaidAs = QJsonObject{
            {u"BootSourceOverrideTarget"_s, u"Pxe"_s},
            {u"BootSourceOverrideTarget@Redfish.AllowableValues"_s, QJsonArray{u"None"_s, u"Pxe"_s, u"BiosSetup"_s}}};
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("action_failed"));
        QVERIFY2(says(done, "Nothing was done: the controller does not say whether a boot override is set"),
                 saidBy(done).c_str());
        QVERIFY(bootChanges(bmc).isEmpty());
        QVERIFY(bmc.actions.isEmpty());
        QVERIFY(pace.overrides->all().isEmpty());
    }

    void aChangeRefusedForAStateThatChangedIsSentAgainWithTheNewMark()
    {
        // (5.8) Between the read and the change something else changed the computer (its mark moved on): 412. It is
        // read and looked at again, and the change goes shown the new mark, not "whatever the state": a change that
        // comes between that read and this change is refused again, not written over. "*" only where the controller
        // refuses the very mark it gives (aControllerThatWillNotTakeItsOwnMarkIsToldTheChangeIsMeant).
        RedfishByHand bmc;
        offersSetup(bmc);
        bool once = false;
        bmc.whenAsked = [&bmc, &once](const Asked& asked) {
            if (!once && asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                once = true;
                bmc.mark = u"\"1791401399\""_s; // (another change came first)
            }
        };
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(done.ok(), saidBy(done).c_str());
        QVERIFY2(!bmc.ifMatches.contains("*"_ba), bmc.ifMatches.join(' ').constData());
        QCOMPARE(bmc.ifMatches.value(1), "\"1791401399\""_ba);
        QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
        bmc.whenAsked = nullptr;
    }

    void aQueuedMarkThatCannotBeWrittenIsSaid()
    {
        // (5.9) The note is written before the change goes; then the folder of qKVM's settings goes (a disk that
        // filled, a folder taken away) and the controller only queues the change: the mark cannot be written down. That
        // is said by the press (before: by nothing at all), and its card says it is queued for as long as this run
        // lasts.
        const auto folder = std::make_unique<QTemporaryDir>();
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootNotKept = true;
        bmc.whenAsked = [&folder](const Asked& asked) {
            if (asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                QDir(folder->path()).removeRecursively();
            }
        };
        RedfishDevice::Pace pace = setupPace();
        pace.overrides = std::make_shared<qkvm::core::SetupOverrides>(folder->filePath(u"left"_s));
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(says(done, "queued the change"), saidBy(done).c_str());
        QVERIFY2(says(done, "qKVM could not write down that the controller queued this change"), saidBy(done).c_str());
        QVERIFY(pace.overrides->standing(bmc.address(), device.machine())
                    .value_or(qkvm::core::SetupOverrides::Left{})
                    .queued);
        QCOMPARE(leftOnTheCard(device), qkvm::core::SetupOverrides::onTheCard(true));
        bmc.whenAsked = nullptr;
    }

    void aQueuedMarkThatCouldNotBeWrittenIsNotSaidOnceThePressSawItsChangeThrough()
    {
        // (Outside review of 0.2.0's Redfish fixes, L1.) As above, the mark cannot be written down; then the controller
        // makes the change it queued, the server shows it at the read after the answer, starts into its setup and takes
        // it: the press ends as it should, its record is let go of, and nothing of a mark is left to say (before: "qKVM
        // could not write down that the controller queued this change", of a record no longer there).
        const auto folder = std::make_unique<QTemporaryDir>();
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootNotKept = true;
        bool queued = false;
        bmc.whenAsked = [&folder, &bmc, &queued](const Asked& asked) {
            if (asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                QDir(folder->path()).removeRecursively();
                queued = true;
            } else if (queued && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                // (Made by the controller before the computer's next read.)
                bmc.bootEnabled = u"Once"_s;
                bmc.bootTarget = u"BiosSetup"_s;
                queued = false;
            }
        };
        RedfishDevice::Pace pace = setupPace();
        pace.overrides = std::make_shared<qkvm::core::SetupOverrides>(folder->filePath(u"left"_s));
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(done.ok(), saidBy(done).c_str());
        QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
        QVERIFY(bmc.inSetup);
        QVERIFY2(!says(done, "queued"), saidBy(done).c_str());
        QVERIFY2(!says(done, "could not write down"), saidBy(done).c_str());
        QVERIFY(!pace.overrides->standing(bmc.address(), device.machine()).has_value());
        bmc.whenAsked = nullptr;
    }

    void aQueuedMarkOfAnEarlierPressIsNotSaidUnwrittenByALaterOne()
    {
        // (Outside review of 0.2.0's Redfish fixes, round 2, L4.) An earlier press left the server's record marked
        // queued, and that mark was written down. A later press is queued too, and its writing of the mark fails (the
        // file held by another program from its change on, so that the file keeps what it had): the mark that stands is
        // the earlier press's, and in the file. The later press says nothing of a mark not written down, whether it
        // does not see its change through or does (its task done, then the server shows it; its restart refused).
        // Before: "qKVM could not write down that the controller queued this change ... after a restart of qKVM nothing
        // would", of a mark the file holds.
        using Left = qkvm::core::SetupOverrides::Left;
        for (const bool seenThrough : {false, true}) {
            const QTemporaryDir folder;
            const QString file = folder.filePath(u"left"_s);
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.bootNotKept = true;
            RedfishDevice::Pace pace = taskPace();
            pace.overrides = std::make_shared<qkvm::core::SetupOverrides>(file, nullptr, nullptr,
                                                                          qkvm::core::Settings::Patience{3, 20});
            RedfishDevice device(at(bmc), bmc.password, pace);
            const base::Result<qkvm::core::Done> earlier = doneBy(device, "bios_setup");
            QVERIFY2(says(earlier, "queued the change"), saidBy(earlier).c_str());
            QVERIFY2(!says(earlier, "could not write down"), saidBy(earlier).c_str());
            QVERIFY(qkvm::core::SetupOverrides(file).standing(bmc.address(), device.machine()).value_or(Left{}).queued);
            const QString place = u"/redfish/v1/TaskService/Tasks/7"_s;
            if (seenThrough) {
                const auto task = [&bmc](const char* state) {
                    return Answered(
                        200, QByteArray("{\"@odata.id\": \"/redfish/v1/TaskService/Tasks/7\", \"TaskState\": \"") +
                                 state + "\", \"Payload\": {\"TargetUri\": \"" + bmc.system().toLatin1() +
                                 "\", \"HttpOperation\": \"PATCH\"}}");
                };
                bmc.bootNotKept = false;
                bmc.bootQueuedAs = task("New");
                bmc.tasks.insert(place, {task("Running"), task("Completed")});
                bmc.resetStatus = 400;
            }
            HANDLE held = INVALID_HANDLE_VALUE;
            const auto letGo = qScopeGuard([&held] {
                if (held != INVALID_HANDLE_VALUE) {
                    CloseHandle(held);
                }
            });
            int looked = 0;
            bmc.whenAsked = [&bmc, &held, &looked, &file, &place, seenThrough](const Asked& asked) {
                if (asked.method == "PATCH" && asked.body.contains("BiosSetup") && held == INVALID_HANDLE_VALUE) {
                    held = holdAlone(file);
                } else if (seenThrough && asked.method == "GET" && asked.path == place.toLatin1() && ++looked == 2) {
                    // (The controller makes the change as its task ends.)
                    bmc.bootEnabled = u"Once"_s;
                    bmc.bootTarget = u"BiosSetup"_s;
                }
            };
            const base::Result<qkvm::core::Done> later = doneBy(device, "bios_setup");
            QVERIFY(held != INVALID_HANDLE_VALUE);
            QVERIFY2(says(later, "the BIOS setup boot override was cleared again"), saidBy(later).c_str());
            QCOMPARE(says(later, "queued the change"), !seenThrough);
            QVERIFY2(!says(later, "could not write down"), saidBy(later).c_str());
            QCOMPARE(pace.overrides->written(), std::optional<bool>(false));
            QVERIFY(pace.overrides->standing(bmc.address(), device.machine()).value_or(Left{}).queued);
            bmc.whenAsked = nullptr;
            CloseHandle(std::exchange(held, INVALID_HANDLE_VALUE));
            QVERIFY(qkvm::core::SetupOverrides(file).standing(bmc.address(), device.machine()).value_or(Left{}).queued);
        }
    }

    void aClearingRefusedForAStateThatChangedIsSentAgainWithTheNewMark()
    {
        // (Outside review of 0.2.0's Redfish fixes, L9.) The restart refused, the override is cleared again; between
        // the read before the clearing and the clearing something else changed the computer (its mark moved on): 412.
        // It is read and looked at again, and the clearing goes shown the new mark, as the change does (5.8): a
        // provisioning tool's one-time override set after that read is refused again, not written over with "Disabled"
        // (before: "*" after one refusal).
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.resetStatus = 400;
        bool once = false;
        bmc.whenAsked = [&bmc, &once](const Asked& asked) {
            if (!once && asked.method == "PATCH" && asked.body.contains("Disabled")) {
                once = true;
                bmc.mark = u"\"1791401399\""_s; // (another change came first)
            }
        };
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(says(done, "the BIOS setup boot override was cleared again"), saidBy(done).c_str());
        QVERIFY2(!bmc.ifMatches.contains("*"_ba), bmc.ifMatches.join(' ').constData());
        QCOMPARE(bmc.ifMatches.size(), 3);
        QCOMPARE(bmc.ifMatches.value(2), "\"1791401399\""_ba);
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        bmc.whenAsked = nullptr;
    }

    void aChangeRefusedAtEveryMarkIsSentThreeTimesAtTheMost()
    {
        // (Outside review of 0.2.0's Redfish fixes, round 2, L3.) A controller whose mark moves at every read and that
        // refuses every mark it is shown: refused, the change is read and looked at again and sent shown the fresh
        // mark; refused twice, as meant whatever the state ("*"). Three changes, and no fourth (without the bound of
        // two refusals, it is sent again for as long as the marks move).
        RedfishByHand bmc;
        offersSetup(bmc);
        QList<QByteArray> changes;
        marksMoveAtEveryRead(bmc, &changes, nullptr);
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(done.ok(), saidBy(done).c_str());
        QVERIFY2(twoMarksThenWhatever(changes), changes.join(' ').constData());
        QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
        bmc.whenAsked = nullptr;
    }

    void aClearingRefusedAtEveryMarkIsSentThreeTimesAtTheMost()
    {
        // (Round 2, L3.) The same for the press's clearing: the restart refused, the override cleared again at a
        // controller whose mark moves at every read and that refuses every mark it is shown. Three clearings, the third
        // "*", and no fourth (without the bound, sent again for as long as the marks move: the clearing holds to no
        // time of its own).
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.resetStatus = 400;
        QList<QByteArray> changes;
        QList<QByteArray> clearings;
        marksMoveAtEveryRead(bmc, &changes, &clearings);
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY2(says(done, "the BIOS setup boot override was cleared again"), saidBy(done).c_str());
        QVERIFY2(twoMarksThenWhatever(clearings), clearings.join(' ').constData());
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        QVERIFY(bmc.actions.isEmpty());
        bmc.whenAsked = nullptr;
    }

    void aChangeWhoseAnswerWasLostIsMarkedAsOneTheControllerMayHaveQueued()
    {
        // (5.9) The change goes and its answer never comes in its time: it may have been a 202, and a queued change can
        // be made after any look. Its record is marked queued at once, as at a 202, so that a look after its doubt (in
        // this run or the next) does not let it go, and the press says so (before: an ordinary note, let go of by the
        // next look showing it off).
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootTakesMs = 4000; // (past the 1.5 s the change's answer is waited for)
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY(!done.ok());
        QVERIFY2(says(done, "did not come or could not be read"), saidBy(done).c_str());
        QVERIFY2(says(done, "The controller's answer to the change did not come, so it may have queued it"),
                 saidBy(done).c_str());
        QVERIFY(bmc.actions.isEmpty());
        QVERIFY(pace.overrides->standing(bmc.address(), device.machine())
                    .value_or(qkvm::core::SetupOverrides::Left{})
                    .queued);
    }

    // --- the outside review's second pass of 0.2.0 (outside review 2, 3.3, 3.5 and 3.6) ------------------------------

    void aChangeIsMarkedAsOneTheControllerMayQueueBeforeItGoes()
    {
        // (Outside review 2, 3.5.) The controller takes a while over the change, and the program ends while its answer
        // is out (quit; a crash or Windows' restart, which hand nothing over, leave the file as it stands when the
        // change goes). The server's record is marked as one the controller may have queued, written down before the
        // change went; it stays so through the clearing on the way out and through a later look that shows the override
        // off (before: an ordinary note, which that look let go of, so that a change the controller queued would land
        // at a later boot with nothing left to say so). The press says so.
        using Left = qkvm::core::SetupOverrides::Left;
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"left"_s);
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootTakesMs = 2000;
        std::optional<bool> markedAsItWent;
        bmc.whenAsked = [&markedAsItWent, &bmc, file](const Asked& asked) {
            if (!markedAsItWent && asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                markedAsItWent =
                    qkvm::core::SetupOverrides(file).standing(bmc.address(), QString()).value_or(Left{}).queued;
            }
        };
        RedfishDevice::Pace pace = setupPace();
        pace.connectWithinMs = 15'000;
        pace.quietMs = 15'000;
        pace.setupWithinMs = 30'000;
        qint64 steady = 0;
        pace.overrides = std::make_shared<qkvm::core::SetupOverrides>(
            file, [] { return QDateTime::currentDateTimeUtc(); }, [&steady] { return steady; });
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        const auto answer = std::make_shared<std::optional<base::Result<qkvm::core::Done>>>();
        device->act(qkvm::core::Action::plain(u"bios_setup"_s),
                    [answer](const base::Result<qkvm::core::Done>& came) { *answer = came; });
        QVERIFY(QTest::qWaitFor([&markedAsItWent, &answer] { return markedAsItWent || answer->has_value(); }, 60'000));
        QVERIFY2(markedAsItWent.has_value(), answer->has_value() ? saidBy(**answer).c_str() : "");
        QVERIFY2(*markedAsItWent, "the change went before its record was marked as one the controller may queue");
        const QString machine = device->machine();
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        QTRY_VERIFY(answer->has_value());
        QVERIFY2(says(**answer, "the BIOS setup boot override may be set"), saidBy(**answer).c_str());
        QVERIFY2(says(**answer, "The controller's answer to the change did not come, so it may have queued it"),
                 saidBy(**answer).c_str());
        QVERIFY(pace.overrides->standing(bmc.address(), machine).value_or(Left{}).queued);
        QVERIFY(qkvm::core::SetupOverrides(file).standing(bmc.address(), machine).value_or(Left{}).queued);
        // A look of a driver made anew, its doubt over and the override off: it stands, and the card says the queue.
        steady += qkvm::core::SetupOverrides::longestDoubtMs + 1;
        bmc.bootTakesMs = 0;
        RedfishDevice after(at(bmc), bmc.password, pace);
        QCOMPARE(leftOnTheCard(after), qkvm::core::SetupOverrides::onTheCard(true));
        QVERIFY(pace.overrides->standing(bmc.address(), machine).value_or(Left{}).queued);
        bmc.whenAsked = nullptr;
    }

    void aChangeAnsweredAsMadeTakesTheMarkItWentWithOff()
    {
        // (Outside review 2, 3.5.) The mark the change went with comes off again where its answer says the change was
        // not queued: made (204, its restart then refused), refused, refused for a state that changed (another tool's
        // override set first, which the read after it shows), or never sent (another server answers after a new
        // sign-in); a mark an earlier press put on stays.
        using Left = qkvm::core::SetupOverrides::Left;
        enum class Answer { made, refused, changedFirst, neverSent };
        for (const Answer answer : {Answer::made, Answer::refused, Answer::changedFirst, Answer::neverSent}) {
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.bootStatus = answer == Answer::refused ? 400 : 0;
            bmc.resetStatus = 400; // (nothing restarted, and the override cleared again: the record goes)
            bool once = false;
            bmc.whenAsked = [&bmc, &once, answer](const Asked& asked) {
                if (once || asked.method != "PATCH" || !asked.body.contains("BiosSetup")) {
                    return;
                }
                once = true;
                if (answer == Answer::changedFirst) {
                    bmc.mark = u"\"1791401399\""_s;
                    bmc.bootEnabled = u"Once"_s;
                    bmc.bootTarget = u"Pxe"_s;
                } else if (answer == Answer::neverSent) {
                    bmc.beServer(bSystem, bmc.rootUuid);
                }
            };
            const RedfishDevice::Pace pace = setupPace();
            RedfishDevice device(at(bmc), bmc.password, pace);
            const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
            QVERIFY(!done.ok());
            QVERIFY2(!says(done, "queued"), saidBy(done).c_str());
            QVERIFY2(!pace.overrides->standing(bmc.address(), device.machine()).value_or(Left{}).queued,
                     saidBy(done).c_str());
            QVERIFY(bmc.actions.isEmpty());
            bmc.whenAsked = nullptr;
        }
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootStatus = 400;
        const RedfishDevice::Pace pace = setupPace();
        static_cast<void>(pace.overrides->mayBeSet(bmc.address(), QString(), QDateTime::currentDateTimeUtc()));
        QVERIFY(pace.overrides->markQueued(bmc.address(), QString()));
        RedfishDevice device(at(bmc), bmc.password, pace);
        QVERIFY(!doneBy(device, "bios_setup").ok());
        QVERIFY(pace.overrides->standing(bmc.address(), device.machine()).value_or(Left{}).queued);
    }

    void aServerSwitchedOnThatStaysOffIsSaidStillOffWhereItsOverrideIsKeptForEveryBoot()
    {
        // (Outside review 2, 3.6.) A board that keeps "Once" as "Continuous": switched on, the server stays off. Its
        // override is cleared at the press's end, as qKVM's own, and the press says the server is still off (before:
        // "The server was switched on with its BIOS setup boot override set", and done).
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.power = u"Off"_s;
        bmc.drops = {u"On"_s};
        bmc.keepsOnceAs = u"Continuous"_s;
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("action_failed"));
        QVERIFY2(says(done, "the server is still off"), saidBy(done).c_str());
        QVERIFY2(says(done, "kept the override for every boot ('Continuous')"), saidBy(done).c_str());
        QVERIFY2(!says(done, "was switched on"), saidBy(done).c_str());
        QCOMPARE(bmc.power, u"Off"_s);
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
    }

    void aServerSwitchedOnThatStaysOffIsSaidStillOffBesideAnotherToolsOverride()
    {
        // (Outside review 2, 3.6.) Switched on, the server stays off, and another tool's override shows meanwhile: it
        // is left as it is, the server watched to the press's end, and the press says it is still off (before: done, at
        // the first read that showed that override, whatever the server's power).
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.power = u"Off"_s;
        bmc.drops = {u"On"_s};
        bmc.whenAsked = [&bmc](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                bmc.bootEnabled = u"Once"_s;
                bmc.bootTarget = u"Pxe"_s;
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(at(bmc), bmc.password, pace);
        QElapsedTimer took;
        took.start();
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("action_failed"));
        QVERIFY2(says(done, "the server is still off"), saidBy(done).c_str());
        QVERIFY2(says(done, "another tool's now (Pxe, Once), and was left as it is"), saidBy(done).c_str());
        QVERIFY2(took.elapsed() >= pace.setupPatienceMs - 100, "the press ended before the server had its time");
        QCOMPARE(bmc.power, u"Off"_s);
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QCOMPARE(bmc.bootTarget, u"Pxe"_s);
        bmc.whenAsked = nullptr;
    }

    // The eighth re-check of the outside review of 0.2.1, y1.7: switched on, the server stays off, and its clearing at
    // the press's end is refused with a 401; while the press signs in anew the server comes on (and another tool's
    // override is set, so that no read comes after). The read before the clearing goes again says the power as the
    // read before it did: the press does not say the server is still off (before: it did, of a server on by then).
    // (Planted: that read's power left unnoted, red at "still off".)
    void aServerOnBeforeItsClearingGoesAgainIsNotSaidStillOff()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.power = u"Off"_s;
        bmc.drops = {u"On"_s};
        bool refused = false;
        bmc.whenAsked = [&bmc, &refused](const Asked& asked) {
            if (!refused && asked.method == "PATCH" && asked.body.contains("Disabled")) {
                refused = true;
                bmc.sessions.clear(); // (the session ran out: 401)
                bmc.power = u"On"_s;
                bmc.bootEnabled = u"Once"_s;
                bmc.bootTarget = u"Pxe"_s;
            }
        };
        RedfishDevice device(at(bmc), bmc.password, setupPace());
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        bmc.whenAsked = nullptr;
        QVERIFY2(refused, "the clearing was not refused as the test wants");
        QCOMPARE(bmc.actions, QStringList{u"system On"_s});
        QVERIFY2(!done.ok(), saidBy(done).c_str());
        QVERIFY2(says(done, "another tool's now (Pxe, Once), and was left as it is"), saidBy(done).c_str());
        QVERIFY2(!says(done, "still off"), saidBy(done).c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootTarget, u"Pxe"_s);
    }

    void aRestartThatRestsOnItsComputerListedAloneReadsTheListAnew_data()
    {
        QTest::addColumn<bool>("anotherComesIn");
        QTest::newRow("listed alone still") << false;
        QTest::newRow("another node comes in during the press") << true;
    }

    void aRestartThatRestsOnItsComputerListedAloneReadsTheListAnew()
    {
        // (Outside review 2, 3.3.) Its computer found by its number, alone, at its place; it gives none now (as some
        // boards do at times). The restart, a power command of its own some time after the press began, reads its
        // controller's list anew before it goes: listed alone still, it is restarted into its setup as ever; where
        // another node came in meanwhile, nothing is restarted, nothing is cleared on a computer that cannot be told,
        // and the press says the override may be set (before: the restart went on the list of the press's start).
        QFETCH(bool, anotherComesIn);
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.beServer(aSystem, aRoot);
        bmc.setupTakesMs = 300;
        const QString kept = markOf(aSystem) + digestOf(aRoot);
        const qkvm::core::ServerPlace foundAt{bmc.system(), false};
        bmc.uuid = zero;
        bmc.whenAsked = [&bmc, anotherComesIn](const Asked& asked) {
            if (anotherComesIn && asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                bmc.others = {{u"Node2"_s, QJsonValue(), u"Off"_s}};
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(keptAs(bmc, kept, foundAt), bmc.password, pace);
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        if (!anotherComesIn) {
            QVERIFY2(done.ok(), saidBy(done).c_str());
            QCOMPARE(bmc.actions, QStringList{u"system ForceRestart"_s});
            QVERIFY(bmc.inSetup);
        } else {
            QCOMPARE(codeOf(done), std::string("timeout"));
            QVERIFY2(says(done, "may be set and could not be cleared"), saidBy(done).c_str());
            QVERIFY2(bmc.actions.isEmpty(), qPrintable(bmc.actions.join(u", "_s)));
            QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
            QCOMPARE(bmc.others.at(0).power, u"Off"_s);
            QVERIFY(pace.overrides->standing(bmc.address(), device.machine()).has_value());
        }
        bmc.whenAsked = nullptr;
    }

    void aStartFromOffIsSaidAsItWasSeen_data()
    {
        QTest::addColumn<QString>("way");
        // Known by its controller alone, the server switched on gives its number: watched as ever, its card asks after.
        QTest::newRow("its server gives its number once on, and takes the override") << u"takes"_s;
        QTest::newRow("its server gives its number once on, and does not take the override") << u"doesNotTake"_s;
        // Switched on, and no read of it comes back after (a controller busy through the server's start).
        QTest::newRow("no read after the switch-on") << u"unread"_s;
    }

    void aStartFromOffIsSaidAsItWasSeen()
    {
        // (Review cx2 of outside review 2, M2, and the owner's decision of 2026-11-22.) A card added while its server
        // was off, which gave no number then, is known by its controller alone. Start into BIOS setup switches the
        // server on, and the server gives its number once its BIOS has run. Its card asks whether that is its server,
        // and until that is answered nothing but looks goes to it: the start is watched by reads all the same, and said
        // as it was seen. Taken, it is done; not taken, the clearing does not go, and the press says why; and where no
        // read came back after the switch-on, the server is not said to be still off (before: every read after it was
        // refused, and the press said "still off" of a server on in its setup).
        QFETCH(QString, way);
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.beServer(zero, aRoot);
        bmc.power = u"Off"_s;
        bmc.setupTakesMs = 300;
        bmc.startsIntoSetup = way == u"takes"_s;
        const QString kept = QString(qkvm::core::redfish::saidNone) + digestOf(aRoot);
        const qkvm::core::ServerPlace takenAt{bmc.system(), false};
        bmc.whenAsked = [&bmc, way](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                if (way == u"unread"_s) {
                    bmc.systemUnwell = true;
                } else {
                    bmc.uuid = aSystem;
                }
            }
        };
        if (way == u"unread"_s) {
            bmc.drops = {u"On"_s};
        }
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(keptAs(bmc, kept, takenAt), bmc.password, pace);
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(bmc.actions, QStringList{u"system On"_s});
        QVERIFY2(!says(done, "still off"), saidBy(done).c_str());
        if (way == u"takes"_s) {
            QVERIFY2(done.ok(), saidBy(done).c_str());
            QVERIFY(bmc.inSetup);
        } else {
            QCOMPARE(codeOf(done), std::string("timeout"));
            QVERIFY2(says(done, "was not seen to start into its BIOS setup"), saidBy(done).c_str());
        }
        if (way == u"doesNotTake"_s) {
            QVERIFY2(says(done, "its card asks whether it is the server"), saidBy(done).c_str());
            QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        }
        bmc.whenAsked = nullptr;
        if (way != u"unread"_s) {
            QVERIFY(lookedAt(device).asksItsServer);
        }
    }

    void theClearingOnTheWayOutChangesNothingOnAComputerThatGivesANumberWhereTheCardKnowsNone()
    {
        // (Review cx2 of outside review 2, L6.) A card known by its controller alone: its change is out when its driver
        // is let go of, and by then the computer at its place gives a number of its own, which its card has not taken.
        // The clearing on the way out reads it and changes nothing there (before: it sent "Disabled" to it).
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.beServer(zero, aRoot);
        bmc.bootTakesMs = 1000;
        bmc.whenAsked = [&bmc](const Asked& asked) {
            if (asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                bmc.uuid = aSystem;
            }
        };
        RedfishDevice::Pace pace = setupPace();
        auto device =
            std::make_unique<RedfishDevice>(keptAs(bmc, QString(qkvm::core::redfish::saidNone) + digestOf(aRoot),
                                                   qkvm::core::ServerPlace{bmc.system(), false}),
                                            bmc.password, pace);
        device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(bootChanges(bmc), QStringList{u"Once BiosSetup"_s}, 10000);
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QVERIFY(pace.overrides->standing(bmc.address(), QString()).has_value());
        bmc.whenAsked = nullptr;
    }

    void aChangeWhoseMarkCannotBeWrittenAsItGoesIsNotSent()
    {
        // (Review cx2 of outside review 2, L3.) The change's note is written; its first try is answered 401 (the
        // session ran out), and meanwhile the folder of qKVM's settings goes. Asked again after a new sign-in, the
        // change is to be marked as one the controller may queue as it goes, and that cannot be written down: it does
        // not go, as a change whose note cannot be written (before: it went with its mark in memory alone).
        const auto folder = std::make_unique<QTemporaryDir>();
        RedfishByHand bmc;
        offersSetup(bmc);
        bool once = false;
        bmc.whenAsked = [&bmc, &folder, &once](const Asked& asked) {
            if (!once && asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                once = true;
                bmc.sessions.clear();
                QDir(folder->path()).removeRecursively();
            }
        };
        RedfishDevice::Pace pace = setupPace();
        pace.overrides = std::make_shared<qkvm::core::SetupOverrides>(folder->filePath(u"left"_s));
        RedfishDevice device(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY(once);
        QVERIFY(!done.ok());
        QVERIFY2(says(done, "qKVM could not save the note that this server may boot into its BIOS setup"),
                 saidBy(done).c_str());
        QVERIFY(bootChanges(bmc).isEmpty());
        QVERIFY(bmc.actions.isEmpty());
        bmc.whenAsked = nullptr;
    }

    void aRestartGoesOnlyToTheComputerItWasDecidedFor()
    {
        // (Outside review 2, 3.1.) While the controller takes its time over the change, it numbers its computers anew:
        // the card's is listed at another place now, and another node stands where it stood. A look under the same
        // session finds the card's computer at its new place. The restart, decided for the place before, goes to
        // neither, and nothing is cleared on the other node (before: it went to the place before, the other node).
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.beServer(aSystem, aRoot);
        bmc.bootTakesMs = 800;
        RedfishDevice::Pace pace = setupPace();
        pace.placesFreshMs = 0; // (where it keeps things, found anew at every look)
        RedfishDevice device(keptAs(bmc, markOf(aSystem) + digestOf(aRoot)), bmc.password, pace);
        bool renumbered = false;
        bmc.whenAsked = [&bmc, &renumbered, &device](const Asked& asked) {
            if (!renumbered && asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                renumbered = true;
                QTimer::singleShot(0, &bmc, [&bmc, &device] {
                    bmc.uuid = bSystem;
                    bmc.others = {{u"2"_s, QJsonValue(aSystem), u"On"_s}};
                    device.look();
                });
            }
        };
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QVERIFY(renumbered);
        QVERIFY(!done.ok());
        QVERIFY2(says(done, "another place"), saidBy(done).c_str());
        QVERIFY2(bmc.actions.isEmpty(), qPrintable(bmc.actions.join(u", "_s)));
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.others.at(0).power, u"On"_s);
        bmc.whenAsked = nullptr;
    }

    void aStartIntoSetupReadsTheListAnewAsItBegins()
    {
        // (Outside review 2, 3.2 and 3.3.) Its computer found by its number, alone; within the ten minutes where it
        // keeps things counts as known, another node comes in that gives the same number. The press reads its
        // controller's list anew as it begins: nothing is set, nothing restarted (before: it went on the place a look
        // found).
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.beServer(aSystem, aRoot);
        const RedfishDevice::Pace pace = setupPace();
        RedfishDevice device(keptAs(bmc, markOf(aSystem) + digestOf(aRoot)), bmc.password, pace);
        QVERIFY(identified(device));
        bmc.others = {{u"Node2"_s, QJsonValue(aSystem), u"Off"_s}};
        const base::Result<qkvm::core::Done> done = doneBy(device, "bios_setup");
        QCOMPARE(codeOf(done), std::string("another_machine"));
        QCOMPARE(saidBy(done), RedfishDevice::sameNumberTwice().message);
        QVERIFY(bootChanges(bmc).isEmpty());
        QVERIFY(bmc.actions.isEmpty());
        QVERIFY(pace.overrides->all().isEmpty());
    }

    // --- review 4's MEDIUM 1: a press under way when its driver goes, at the program's end or mid-way ---------------

    void whatMayBeLeftIsKeptByServerAndLetGoOnlyOnceItsDoubtIsOver()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"left"_s);
        const QDateTime at(QDate(2026, 11, 6), QTime(12, 0), QTimeZone(QTimeZone::UTC));
        const QUrl here(u"https://127.0.0.1:8443"_s);
        const QUrl there(u"https://127.0.0.1:9443"_s);
        const QString a = u"server:"_s + QString(32, u'a');
        const QString b = u"server:"_s + QString(32, u'b');
        qint64 steady = 0;
        qkvm::core::SetupOverrides kept(file, [&at] { return at.toUTC(); }, [&steady] { return steady; });
        const qkvm::core::SetupOverrides::Noted first = kept.mayBeSet(here, a, at.addSecs(60));
        QVERIFY(first.written);
        QVERIFY(!first.before.has_value());
        // By the number of its computer wherever it is; by its address where either has none.
        QVERIFY(kept.standing(there, a).has_value());
        QVERIFY(!kept.standing(here, b).has_value());
        QVERIFY(kept.standing(here, QString()).has_value());
        QVERIFY(!kept.standing(there, QString()).has_value());
        // A second press keeps the longer doubt, and says what stood.
        QCOMPARE(
            kept.mayBeSet(here, a, at.addSecs(30)).before.value_or(qkvm::core::SetupOverrides::Earlier{}).doubtUntil,
            at.addSecs(60));
        QCOMPARE(kept.standing(here, a).value_or(qkvm::core::SetupOverrides::Left{}).doubtUntil, at.addSecs(60));
        // Seen off before its doubt is over: it stands. After it (ten seconds on, on the clock its doubt runs on): it
        // goes.
        QVERIFY(!kept.seenOff(here, a, at.addSecs(59)));
        QVERIFY(kept.standing(here, a).has_value());
        kept.settle(here, a, at.addSecs(10));
        QVERIFY(!kept.seenOff(here, a, at.addSecs(10)));
        steady += 10'000;
        QVERIFY(kept.seenOff(here, a, at.addSecs(10)));
        QVERIFY(kept.all().isEmpty());
        // Kept in its file, and read back so; what is no record of it is not read.
        static_cast<void>(kept.mayBeSet(here, QString(), at));
        QCOMPARE(kept.written(), std::optional<bool>(true));
        QCOMPARE(qkvm::core::SetupOverrides(file).all(), kept.all());
        kept.drop(here, QString());
        QVERIFY(qkvm::core::SetupOverrides(file).all().isEmpty());
        QFile damaged(file);
        QVERIFY(damaged.open(QIODevice::WriteOnly));
        damaged.write(R"({"version": 1, "servers": [{"address": "not an address"}, 7]})");
        damaged.close();
        QVERIFY(qkvm::core::SetupOverrides(file).all().isEmpty());
        // Whether a note is written down, it says: kept in memory alone, yes; in a file that cannot be written, no
        // (C6: the change does not go out then).
        qkvm::core::SetupOverrides inMemory;
        QVERIFY(inMemory.mayBeSet(here, a, at.addSecs(60)).written);
        qkvm::core::SetupOverrides unwritable(folder.filePath(u"no such folder/left"_s));
        QVERIFY(!unwritable.mayBeSet(here, a, at.addSecs(60)).written);
        QVERIFY(unwritable.standing(here, a).has_value());
    }

    // A note that is there and cannot be opened is tried as the settings are (Settings::Patience: forty times, 50 ms
    // apart), so that one another program holds a moment is read whole (outside review of the fuzz work, round 3, M1).
    // One held for longer is never written over: it cannot be put aside either, so a press on another server is not
    // noted, and is not sent (C6); nothing is put in its place or beside it, and the start says so. Once it is let go,
    // it is read at the next writing, and what it holds, its queued mark too, is kept beside what was noted meanwhile.
    void aNoteThatCannotBeOpenedIsTriedAsTheSettingsAreAndNeverWrittenOver()
    {
        using Left = qkvm::core::SetupOverrides::Left;
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.setup-overrides"_s);
        const QDateTime over = QDateTime::currentDateTimeUtc().addSecs(-60);
        const QUrl queued(u"https://127.0.0.1:8443"_s);
        const QUrl other(u"https://127.0.0.1:9443"_s);
        {
            qkvm::core::SetupOverrides first(file);
            static_cast<void>(first.mayBeSet(queued, QString(), over));
            QVERIFY(first.markQueued(queued, QString()));
        }
        const QByteArray written = bytesOf(file);
        {
            const HANDLE held = holdAlone(file);
            QVERIFY(held != INVALID_HANDLE_VALUE);
            const std::jthread lettingGo([held] {
                Sleep(150);
                CloseHandle(held);
            });
            const qkvm::core::SetupOverrides kept(file);
            QVERIFY2(!kept.wasUnreadable(), "a note held a moment was not tried as long as the settings are");
            QVERIFY(kept.standing(queued, QString()).value_or(Left{}).queued);
        }
        const HANDLE held = holdAlone(file);
        QVERIFY(held != INVALID_HANDLE_VALUE);
        qkvm::core::SetupOverrides kept(file, {}, {}, qkvm::core::Settings::Patience{3, 20});
        QVERIFY(kept.wasUnreadable());
        QVERIFY(kept.all().isEmpty());
        QVERIFY(!kept.putAsideWhatCouldNotBeRead().ok());
        QCOMPARE(kept.putAside(), QString());
        QVERIFY2(kept.toldOfItsFile().contains(u"Nothing is written over it"_s), qPrintable(kept.toldOfItsFile()));
        QVERIFY2(!kept.mayBeSet(other, QString(), over).written, "a note that could not be read was written over");
        QCOMPARE(QDir(folder.path()).entryList(QDir::Files), QStringList{u"settings.json.setup-overrides"_s});
        CloseHandle(held);
        QCOMPARE(bytesOf(file), written);
        QVERIFY(kept.mayBeSet(other, QString(), over).written);
        QVERIFY2(kept.standing(queued, QString()).value_or(Left{}).queued,
                 "what a note let go of later held was not taken in at the next writing");
        const qkvm::core::SetupOverrides again(file);
        QVERIFY(!again.wasUnreadable());
        QVERIFY(again.toldOfItsFile().isEmpty());
        QVERIFY(again.standing(queued, QString()).value_or(Left{}).queued);
        QVERIFY(again.standing(other, QString()).has_value());
    }

    // A note that is no note this build reads whole (no JSON, larger than any it writes, of another version, as after a
    // way back to it; a record that is none, beside one marked queued) is kept aside, byte for byte, before anything is
    // written in its place, and the start says where (outside review of the fuzz work, round 3, M1): a queued mark in
    // it is never written over, and what could be read of it is kept and told as ever. Where every name it is put
    // aside under is taken, nothing is written.
    void aNoteThatCannotBeReadWholeIsKeptAsideByteForByteAndTold()
    {
        using Left = qkvm::core::SetupOverrides::Left;
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.setup-overrides"_s);
        const QString aside = file + u".unreadable"_s;
        const QUrl queued(u"https://127.0.0.1:8443"_s);
        const QUrl other(u"https://127.0.0.1:9443"_s);
        const QDateTime over = QDateTime::currentDateTimeUtc().addSecs(-60);
        const QByteArray record = "{\"address\": \"https://127.0.0.1:8443\", \"machine\": \"\", \"since\": "
                                  "\"2026-11-17T12:00:00.000Z\", \"doubtUntil\": \"2026-11-17T12:01:00.000Z\", "
                                  "\"queued\": true}";
        const QByteArray broken = "{\"address\": \"https://127.0.0.1:7443\", \"since\": \"not a time\"}";
        QByteArray more = "{\"version\": 1, \"servers\": [" + record;
        for (qsizetype number = 0; number < qkvm::core::SetupOverrides::mostKept; ++number) {
            more += ", " + record;
        }
        const QList<QByteArray> unreadable{
            "{\"version\": 1, \"servers\": [" + record,
            "{\"version\": 2, \"servers\": [" + record + "]}",
            "{\"version\": 1, \"servers\": {\"one\": " + record + "}}",
            "{\"version\": 1, \"servers\": [" + broken + ", " + record + "]}",
            more + "]}",
            QByteArray(qkvm::core::SetupOverrides::mostFileBytes + 1, ' '),
        };
        for (const QByteArray& content : unreadable) {
            QFile::remove(aside);
            QVERIFY(writeTo(file, content));
            qkvm::core::SetupOverrides kept(file);
            QVERIFY2(kept.wasUnreadable(), content.left(60).constData());
            QVERIFY(kept.toldOfItsFile().contains(u"could not read all of"_s));
            QVERIFY(kept.mayBeSet(other, QString(), over).written);
            QCOMPARE(kept.putAside(), aside);
            QVERIFY2(bytesOf(aside) == content, "a note that could not be read whole was not kept byte for byte");
            QVERIFY2(kept.toldOfItsFile().contains(u"settings.json.setup-overrides.unreadable"_s),
                     qPrintable(kept.toldOfItsFile()));
            const qkvm::core::SetupOverrides again(file);
            QVERIFY(!again.wasUnreadable());
            QVERIFY(again.standing(other, QString()).has_value());
            // (What could be read of it stays, its mark too.)
            if (content.contains(broken)) {
                QVERIFY(again.standing(queued, QString()).value_or(Left{}).queued);
            }
        }
        // Put aside at the start, before anything is written: said where it is.
        QFile::remove(aside);
        QVERIFY(writeTo(file, "{"));
        {
            qkvm::core::SetupOverrides started(file);
            QVERIFY(started.putAsideWhatCouldNotBeRead().ok());
            QCOMPARE(started.putAside(), aside);
            QVERIFY(!QFile::exists(file));
            QVERIFY(started.toldOfItsFile().contains(u"settings.json.setup-overrides.unreadable"_s));
        }
        // Every name taken: nothing written, and the note as it was.
        QVERIFY(writeTo(file, "{"));
        for (int number = 2; number <= 10; ++number) {
            QVERIFY(writeTo(file + u".unreadable-%1"_s.arg(number), "an older one"));
        }
        qkvm::core::SetupOverrides full(file);
        QVERIFY(!full.mayBeSet(other, QString(), over).written);
        QCOMPARE(bytesOf(file), QByteArray("{"));
        QCOMPARE(full.putAside(), QString());
        QVERIFY(full.toldOfItsFile().contains(u"Nothing is written over it"_s));
    }

    // At most mostKept servers are kept, and none is let go of to make room (the owner's rule that a queued record is
    // never pruned: the merged review of 0.2.0, A-L1, where the oldest went, a queued one too; and round 2's L4, where
    // an unmarked one went whose card still said its override may be set). A note of one more server is not noted then,
    // nothing is written, and every record stands as it was: its press does not go (`full`). A server already noted is
    // noted again as ever, and once a record goes by its own road (a look that shows the override off) there is room.
    // (The list is made in memory and kept in its file in one writing: written anew at each of 500 notes, one of those
    // writings failed on the build box in release, the single try review D's L2 is about.)
    void theCapLetsNoRecordGoToMakeRoom()
    {
        using Left = qkvm::core::SetupOverrides::Left;
        using Noted = qkvm::core::SetupOverrides::Noted;
        const QTemporaryDir folder;
        QDateTime at(QDate(2026, 11, 14), QTime(12, 0), QTimeZone(QTimeZone::UTC));
        const auto wall = [&at] { return at.toUTC(); };
        const auto steady = [&at] { return at.toMSecsSinceEpoch(); };
        const auto server = [](qsizetype number) { return QUrl(u"https://127.0.0.1:%1"_s.arg(20000 + number)); };
        constexpr qsizetype most = qkvm::core::SetupOverrides::mostKept;
        // The first marked queued, the second still in doubt, every other one over and unmarked: its card says that
        // its override may be set.
        qkvm::core::SetupOverrides kept(QString(), wall, steady);
        for (qsizetype number = 0; number < most; ++number) {
            QVERIFY(kept.mayBeSet(server(number), QString(), at.addSecs(number == 1 ? 300 : -60)).written);
        }
        QVERIFY(kept.markQueued(server(0), QString()));
        const QString file = folder.filePath(u"left"_s);
        kept.keepIn(file);
        const QByteArray before = bytesOf(file);
        const QList<Left> all = kept.all();
        QCOMPARE(all.size(), most);
        // One more: not noted, and nothing goes, not even the oldest unmarked record whose doubt is over.
        const Noted refused = kept.mayBeSet(server(most), QString(), at.addSecs(-60));
        QVERIFY(!refused.written);
        QVERIFY(refused.full);
        QVERIFY(!refused.before.has_value());
        QVERIFY(kept.all() == all);
        QVERIFY(!kept.standing(server(most), QString()).has_value());
        QVERIFY(kept.standing(server(2), QString()).has_value());
        QCOMPARE(bytesOf(file), before);
        // A server already noted is noted again as ever, the list full or not.
        QVERIFY(kept.mayBeSet(server(5), QString(), at.addSecs(-30)).written);
        // A look shows the third's override off: it goes by its own road, and there is room for one more.
        QVERIFY(kept.seenOff(server(2), QString(), at));
        const Noted later = kept.mayBeSet(server(most), QString(), at.addSecs(-60));
        QVERIFY(later.written && !later.full);
        QVERIFY(kept.standing(server(most), QString()).has_value());
        // And its file holds every record, the queued mark among them.
        const qkvm::core::SetupOverrides again(file, wall, steady);
        QVERIFY(!again.wasUnreadable());
        QCOMPARE(again.all().size(), most);
        QVERIFY(again.standing(server(0), QString()).value_or(Left{}).queued);
        QVERIFY(again.standing(server(1), QString()).has_value());
        QVERIFY(!again.standing(server(2), QString()).has_value());
    }

    // A change may still come only while a record's doubt is not over, on the wall clock the records keep: what holds
    // an update (WallWindows::whatHoldsAnUpdate). A record whose doubt is over holds nothing, and stays as it was, in
    // memory and in its file (B12: one left on 0.1.0's own profile, of a server that never answered, held every
    // update).
    void aChangeMayStillComeOnlyWhileARecordIsInDoubt()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"left"_s);
        QDateTime at(QDate(2026, 11, 14), QTime(12, 0), QTimeZone(QTimeZone::UTC));
        const QUrl here(u"https://127.0.0.1:8443"_s);
        const QUrl there(u"https://127.0.0.1:9443"_s);
        // (Time passes on both clocks alike here.)
        qkvm::core::SetupOverrides kept(file, [&at] { return at.toUTC(); }, [&at] { return at.toMSecsSinceEpoch(); });
        QVERIFY(!kept.changeMayStillCome());
        // One whose doubt is already over: nothing of it can come.
        static_cast<void>(kept.mayBeSet(there, QString(), at.addSecs(-60)));
        QVERIFY(!kept.changeMayStillCome());
        // One whose doubt goes on for a minute more: until then, and not after.
        static_cast<void>(kept.mayBeSet(here, QString(), at.addSecs(60)));
        QVERIFY(kept.changeMayStillCome());
        at = at.addSecs(59);
        QVERIFY(kept.changeMayStillCome());
        at = at.addSecs(2);
        QVERIFY(!kept.changeMayStillCome());
        // Both stay as they are, in memory and in their file.
        QCOMPARE(kept.all().size(), 2);
        QCOMPARE(qkvm::core::SetupOverrides(file).all(), kept.all());
        // The clock is read anew each time: one given later is the one asked.
        kept.useSteadyClock([&at] { return at.addSecs(-30).toMSecsSinceEpoch(); });
        QVERIFY(kept.changeMayStillCome());
    }

    // A doubt noted by this program runs on its own clock, which nothing puts right: the wall clock put back a quarter
    // of an hour (so that its end looks further off than any press notes) or forward past its end neither ends it nor
    // makes it look like one a clock that ran ahead noted; a look that shows the override off lets it go only once it
    // is over (outside review of 0.1.2, C5).
    void aDoubtThisProgramNotedHoldsWhateverTheWallClockDoes()
    {
        QDateTime at(QDate(2026, 11, 14), QTime(12, 0), QTimeZone(QTimeZone::UTC));
        qint64 steady = 5000;
        const QUrl here(u"https://127.0.0.1:8443"_s);
        qkvm::core::SetupOverrides kept(QString(), [&at] { return at.toUTC(); }, [&steady] { return steady; });
        static_cast<void>(kept.mayBeSet(here, QString(), at.addSecs(40)));
        QVERIFY(kept.changeMayStillCome());
        at = at.addSecs(qint64{-15} * 60);
        QVERIFY2(kept.changeMayStillCome(), "the wall clock put back ended the doubt");
        at = at.addSecs(qint64{75} * 60);
        QVERIFY2(kept.changeMayStillCome(), "the wall clock put forward ended the doubt");
        QVERIFY2(!kept.seenOff(here, QString(), at), "a look let the doubt go while it runs");
        QVERIFY(kept.standing(here, QString()).has_value());
        // Its forty seconds, on its own clock: a second before, still; a second after, no more, and a look lets it go.
        steady += 39'000;
        QVERIFY(kept.changeMayStillCome());
        steady += 2'000;
        QVERIFY(!kept.changeMayStillCome());
        QVERIFY(kept.seenOff(here, QString(), at));
        // Settled anew in this run (for longer than it was noted for): on its own clock too, whatever the wall clock
        // does.
        static_cast<void>(kept.mayBeSet(here, QString(), at.addSecs(10)));
        kept.settle(here, QString(), at.addSecs(30));
        at = at.addDays(-1);
        steady += 20'000;
        QVERIFY(kept.changeMayStillCome());
        steady += 11'000;
        QVERIFY(!kept.changeMayStillCome());
        // And no longer than any press notes, whatever its end says.
        static_cast<void>(kept.mayBeSet(here, QString(), at.addDays(1)));
        steady += qkvm::core::SetupOverrides::longestDoubtMs - 1;
        QVERIFY(kept.changeMayStillCome());
        steady += 2;
        QVERIFY(!kept.changeMayStillCome());
    }

    // A record of a run before (read from its file) whose doubt still runs as it is read (by the wall clock then, and
    // within the longest doubt) runs on from there on the steady clock, for what is left of it: a wall clock put on or
    // back later in this run neither ends it nor makes it one a clock that ran ahead noted (outside review's confirm
    // round of 0.1.2, R3). One whose doubt is over as it is read is judged by the wall clock.
    void aLiveRecordOfARunBeforeRunsOnTheSteadyClockFromItsReading()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"left"_s);
        QDateTime at(QDate(2026, 11, 14), QTime(12, 0), QTimeZone(QTimeZone::UTC));
        const QUrl here(u"https://127.0.0.1:8443"_s);
        const QUrl there(u"https://127.0.0.1:9443"_s);
        {
            qkvm::core::SetupOverrides before(file, [&at] { return at.toUTC(); });
            static_cast<void>(before.mayBeSet(here, QString(), at.addSecs(60)));
        }
        qint64 steady = 0;
        qkvm::core::SetupOverrides kept(file, [&at] { return at.toUTC(); }, [&steady] { return steady; });
        QVERIFY(kept.changeMayStillCome());
        at = at.addSecs(3600);
        QVERIFY2(kept.changeMayStillCome(), "the wall clock put on an hour ended it");
        at = at.addSecs(qint64{-2} * 3600);
        QVERIFY2(kept.changeMayStillCome(), "the wall clock put back an hour made it look too far off");
        QVERIFY(!kept.seenOff(here, QString(), at));
        steady += 59'000;
        QVERIFY(kept.changeMayStillCome());
        steady += 2'000;
        QVERIFY(!kept.changeMayStillCome());
        QVERIFY(kept.seenOff(here, QString(), at));
        // One whose doubt is over as it is read: nothing of it can come, by the wall clock.
        at = at.addSecs(3600);
        {
            qkvm::core::SetupOverrides before(file, [&at] { return at.toUTC(); });
            static_cast<void>(before.mayBeSet(there, QString(), at.addSecs(-60)));
        }
        qkvm::core::SetupOverrides over(file, [&at] { return at.toUTC(); }, [&steady] { return steady; });
        QVERIFY(!over.changeMayStillCome());
        QVERIFY(over.seenOff(there, QString(), at));
        // Noted again in this run for less than a doubt of a run before still runs: held for the longer.
        {
            qkvm::core::SetupOverrides before(file, [&at] { return at.toUTC(); });
            static_cast<void>(before.mayBeSet(here, QString(), at.addSecs(60)));
        }
        qkvm::core::SetupOverrides again(file, [&at] { return at.toUTC(); }, [&steady] { return steady; });
        static_cast<void>(again.mayBeSet(here, QString(), at.addSecs(10)));
        steady += 30'000;
        QVERIFY(again.changeMayStillCome());
        steady += 31'000;
        QVERIFY(!again.changeMayStillCome());
    }

    // Review 012-hold's LOW 1: a press noted and not settled yet holds by no clock (one its window let go of runs on in
    // its driver, and can outlast the doubt it noted): for as long as what pressUnderWay gave is kept, each of them,
    // and not after; given back after its keeper is gone, it touches nothing.
    void aPressUnderWayHoldsByNoClock()
    {
        QDateTime at(QDate(2026, 11, 14), QTime(12, 0), QTimeZone(QTimeZone::UTC));
        const QUrl here(u"https://127.0.0.1:8443"_s);
        qkvm::core::SetupOverrides kept(
            QString(), [&at] { return at.toUTC(); }, [&at] { return at.toMSecsSinceEpoch(); });
        std::shared_ptr<void> first = kept.pressUnderWay();
        std::shared_ptr<void> second = kept.pressUnderWay();
        QVERIFY(kept.changeMayStillCome());
        // Its record's doubt over: held all the same.
        static_cast<void>(kept.mayBeSet(here, QString(), at.addSecs(60)));
        at = at.addDays(1);
        QVERIFY(kept.changeMayStillCome());
        first.reset();
        QVERIFY(kept.changeMayStillCome());
        second.reset();
        QVERIFY(!kept.changeMayStillCome());
        QCOMPARE(kept.all().size(), 1);
        auto gone = std::make_unique<qkvm::core::SetupOverrides>();
        std::shared_ptr<void> late = gone->pressUnderWay();
        QVERIFY(gone->changeMayStillCome());
        gone.reset();
        late.reset();
        QVERIFY(!kept.changeMayStillCome());
    }

    // Review 012-final's INFO 3: what pressUnderWay gives says something while it is kept: a press's record that asks
    // whether it has one is told so.
    void whatAPressIsGivenIsSomething()
    {
        qkvm::core::SetupOverrides kept;
        std::shared_ptr<void> press = kept.pressUnderWay();
        QVERIFY(press != nullptr);
        QCOMPARE(kept.pressesUnderWay(), 1);
        press.reset();
        QCOMPARE(kept.pressesUnderWay(), 0);
    }

    // And the count is right on any thread (a press's record may go where its driver goes): many taken and given back
    // at once, on several threads, leave none under way.
    void pressesTakenAndGivenBackOnManyThreadsLeaveNoneUnderWay()
    {
        qkvm::core::SetupOverrides kept;
        std::atomic<bool> go{false};
        constexpr int many = 8;
        std::vector<std::thread> threads;
        threads.reserve(many);
        for (int one = 0; one < many; ++one) {
            threads.emplace_back([&kept, &go] {
                while (!go.load()) {
                    std::this_thread::yield();
                }
                for (int n = 0; n < 50'000; ++n) {
                    const std::shared_ptr<void> taken = kept.pressUnderWay();
                }
            });
        }
        go = true;
        for (std::thread& one : threads) {
            one.join();
        }
        QCOMPARE(kept.pressesUnderWay(), 0);
        QVERIFY(!kept.changeMayStillCome());
    }

    // Review 012-hold's LOW 2: a record of a run before whose doubt reaches further from now than the longest doubt a
    // press notes was noted by a clock that ran ahead and was put right since (a day fast at a press, then NTP): no
    // change of it can come that late, and it holds nothing; one within it holds as before. Both stay as they are.
    void aDoubtFurtherThanAnyPressNotesHoldsNothing()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"left"_s);
        QDateTime at(QDate(2026, 11, 14), QTime(12, 0), QTimeZone(QTimeZone::UTC));
        const QUrl here(u"https://127.0.0.1:8443"_s);
        const QUrl there(u"https://127.0.0.1:9443"_s);
        {
            qkvm::core::SetupOverrides before(file, [&at] { return at.toUTC(); });
            static_cast<void>(before.mayBeSet(there, QString(), at.addDays(1)));
            static_cast<void>(
                before.mayBeSet(here, QString(), at.addMSecs(qkvm::core::SetupOverrides::longestDoubtMs + 1000)));
        }
        qkvm::core::SetupOverrides kept(file, [&at] { return at.toUTC(); });
        QVERIFY(!kept.changeMayStillCome());
        // A second past the longest doubt: nothing; within it: held.
        at = at.addSecs(1);
        QVERIFY(kept.changeMayStillCome());
        QCOMPARE(kept.all().size(), 2);
    }

    // (A change the controller only queued, its task followed, and the prune of records:
    // test_redfish_setup_queued.cpp.)

    // An earlier doubt of a server that a refused press puts back stands as it stood, on the clock it runs on: the wall
    // clock moved an hour on in between does not end it (outside review's confirm round of 0.1.2, R3).
    void anEarlierDoubtStandsThroughARefusedPressWhateverTheWallClockDid()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootStatus = 403;
        RedfishDevice::Pace pace = setupPace();
        qint64 ahead = 0;
        qint64 steady = 0;
        pace.overrides = std::make_shared<qkvm::core::SetupOverrides>(
            QString(), [&ahead] { return QDateTime::currentDateTimeUtc().addMSecs(ahead); },
            [&steady] { return steady; });
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        // An earlier press left forty seconds of doubt for this server, as one that ended in doubt does.
        static_cast<void>(
            pace.overrides->mayBeSet(bmc.address(), QString(), QDateTime::currentDateTimeUtc().addSecs(40)));
        QVERIFY(pace.overrides->changeMayStillCome());
        // The wall clock is put an hour on, and a press now is refused by the controller: nothing of it was set.
        ahead = qint64{3600} * 1000;
        const auto answer = std::make_shared<std::optional<base::Result<qkvm::core::Done>>>();
        device->act(qkvm::core::Action::plain(u"bios_setup"_s),
                    [answer](const base::Result<qkvm::core::Done>& came) { *answer = came; });
        QTRY_VERIFY_WITH_TIMEOUT(answer->has_value(), 10000);
        QVERIFY(!(**answer).ok());
        QVERIFY2(pace.overrides->changeMayStillCome(), "the earlier doubt, put back, was ended by the wall clock");
        steady += 41'000;
        QVERIFY(!pace.overrides->changeMayStillCome());
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
    }

    // A press whose note cannot be written beside the settings (a full disk, a file that cannot be written) asks the
    // server nothing: the change is never sent, nothing is changed on the server, and the press says why in plain
    // words. A program that then ended would have no note of a change it sent (outside review of 0.1.2, C6).
    void aPressWhoseNoteCannotBeWrittenAsksTheServerNothing()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootTakesMs = 1000;
        RedfishDevice::Pace pace = setupPace();
        const QTemporaryDir folder;
        pace.overrides = std::make_shared<qkvm::core::SetupOverrides>(folder.filePath(u"no such folder/left"_s));
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        const auto answer = std::make_shared<std::optional<base::Result<qkvm::core::Done>>>();
        device->act(qkvm::core::Action::plain(u"bios_setup"_s),
                    [answer](const base::Result<qkvm::core::Done>& came) { *answer = came; });
        QTRY_VERIFY_WITH_TIMEOUT(answer->has_value(), 10000);
        QVERIFY(!(**answer).ok());
        QVERIFY2(QString::fromStdString(saidBy(**answer)).contains(u"could not save the note"_s),
                 saidBy(**answer).c_str());
        QCOMPARE(bootChanges(bmc), QStringList());
        QVERIFY(bmc.actions.isEmpty());
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        QVERIFY(!pace.overrides->changeMayStillCome());
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
        QCOMPARE(bootChanges(bmc), QStringList());
    }

    // ...and one that finds no room for its note, every one of the most kept marked queued, asks the server nothing
    // either, and says why: no record is let go of to make room for it (the owner's rule; the merged review of 0.2.0,
    // A-L1).
    void aPressWhoseNoteFindsNoRoomAsksTheServerNothing()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        RedfishDevice::Pace pace = setupPace();
        for (qsizetype number = 0; number < qkvm::core::SetupOverrides::mostKept; ++number) {
            const QUrl other(u"https://127.0.0.1:%1"_s.arg(20000 + number));
            QVERIFY(pace.overrides->mayBeSet(other, QString(), QDateTime::currentDateTimeUtc().addSecs(-60)).written);
            QVERIFY(pace.overrides->markQueued(other, QString()));
        }
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        const base::Result<qkvm::core::Done> answer = doneBy(*device, "bios_setup", 10000);
        QVERIFY(!answer.ok());
        QCOMPARE(codeOf(answer), std::string("too_many"));
        QVERIFY2(says(answer, "nothing was changed on it") && says(answer, "256"), saidBy(answer).c_str());
        QCOMPARE(bootChanges(bmc), QStringList());
        QVERIFY(bmc.actions.isEmpty());
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        QCOMPARE(pace.overrides->all().size(), qkvm::core::SetupOverrides::mostKept);
        QVERIFY(std::ranges::all_of(pace.overrides->all(),
                                    [](const qkvm::core::SetupOverrides::Left& one) { return one.queued; }));
        QVERIFY(!pace.overrides->standing(bmc.address(), QString()).has_value());
        QVERIFY(!pace.overrides->changeMayStillCome());
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
        QCOMPARE(bootChanges(bmc), QStringList());
    }

    // The doubt a press notes at the driver's own pace (its four minutes, the clearing then and a change on its way) is
    // within the longest doubt: a press of the program's own is never taken for one noted by a clock that ran ahead.
    void theDoubtAPressNotesAtItsOwnPaceIsWithinTheLongest()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootTakesMs = 1000;
        RedfishDevice::Pace pace = setupPace();
        const RedfishDevice::Pace own;
        pace.setupWithinMs = own.setupWithinMs;
        pace.setupPatienceMs = own.setupPatienceMs;
        pace.bootQuietMs = own.bootQuietMs;
        pace.transferMs = own.transferMs;
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(bootChanges(bmc), QStringList{u"Once BiosSetup"_s}, 10000);
        const qkvm::core::SetupOverrides::Left noted =
            pace.overrides->standing(bmc.address(), device->machine()).value_or(qkvm::core::SetupOverrides::Left{});
        QVERIFY(noted.doubtUntil.isValid());
        const qint64 doubt = QDateTime::currentDateTimeUtc().msecsTo(noted.doubtUntil);
        QVERIFY2(doubt > own.setupPatienceMs && doubt <= qkvm::core::SetupOverrides::longestDoubtMs,
                 QByteArray::number(doubt).constData());
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
    }

    // The same through the driver: the wall clock the records keep is a day ahead, so the doubt each press notes is
    // over at once. A press holds all the same from its note to its end (taken as the server starts), and one whose
    // driver goes until it is handed over: while the change's answer is out, or while the start is watched, between two
    // reads.
    void aPressHoldsFromItsNoteToItsEndWhateverTheClockSays()
    {
        enum class Way { endsByItself, goesWhileTheChangeIsOut, goesWhileTheStartIsWatched };
        for (const Way way : {Way::endsByItself, Way::goesWhileTheChangeIsOut, Way::goesWhileTheStartIsWatched}) {
            RedfishByHand bmc;
            offersSetup(bmc);
            RedfishDevice::Pace pace = setupPace();
            if (way == Way::goesWhileTheStartIsWatched) {
                bmc.drops = {u"ForceRestart"_s};
                pace.setupPatienceMs = 20'000;
                pace.confirmEveryMs = 5000;
            } else {
                bmc.bootTakesMs = 1000;
            }
            pace.overrides = std::make_shared<qkvm::core::SetupOverrides>(
                QString(), [] { return QDateTime::currentDateTimeUtc().addDays(1); });
            auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
            const auto answer = std::make_shared<std::optional<base::Result<qkvm::core::Done>>>();
            device->act(qkvm::core::Action::plain(u"bios_setup"_s),
                        [answer](const base::Result<qkvm::core::Done>& came) { *answer = came; });
            QVERIFY(!pace.overrides->changeMayStillCome());
            QTRY_COMPARE_WITH_TIMEOUT(bootChanges(bmc), QStringList{u"Once BiosSetup"_s}, 10000);
            QVERIFY(pace.overrides->standing(bmc.address(), device->machine()).has_value());
            QVERIFY(pace.overrides->changeMayStillCome());
            if (way == Way::endsByItself) {
                QTRY_VERIFY_WITH_TIMEOUT(answer->has_value(), 10000);
                QVERIFY2((**answer).ok(), saidBy(**answer).c_str());
                QVERIFY(!pace.overrides->changeMayStillCome());
                continue;
            }
            if (way == Way::goesWhileTheStartIsWatched) {
                QTRY_COMPARE_WITH_TIMEOUT(bmc.actions, QStringList{u"system ForceRestart"_s}, 10000);
                QTest::qWait(500);
                QVERIFY(pace.overrides->changeMayStillCome());
            }
            device.reset();
            QVERIFY(!pace.overrides->changeMayStillCome());
            pace.goodbyes->finish(pace.signOutWithinMs);
            QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        }
    }

    // A press whose waiter gave up on it (doneBy said "never") is still told what became of it when its driver goes, on
    // the program's loop (~RedfishDevice), after the waiter has returned: into what that waiter kept, never into a list
    // on the stack it left, where the next waiter's list then stands. Seen on a builder VM (2026-11-19): a case that
    // failed so made the next case of test_core_redfish_setup crash (0xC0000005) as the late answer was written there.
    void aPressItsWaiterGaveUpOnIsToldWhereThatWaiterKeepsItsAnswers()
    {
        RedfishByHand silent;
        offersSetup(silent);
        silent.loginNever = true;
        RedfishDevice::Pace patient = setupPace();
        patient.signInQuietMs = 30'000;
        patient.setupWithinMs = 30'000;
        patient.setupPatienceMs = 30'000;
        // (Held apart from this case, as the timer below that lets it go.)
        const auto first = std::make_shared<std::unique_ptr<RedfishDevice>>(
            std::make_unique<RedfishDevice>(at(silent), silent.password, patient));
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.setupTakesMs = 300;
        const RedfishDevice::Pace pace = setupPace();
        auto second = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        QCOMPARE(codeOf(doneBy(**first, "bios_setup", 500)), std::string("never"));
        // The first driver goes while the second press is waited for: what it owed its press is told a turn later.
        QTimer::singleShot(100, this, [first] { first->reset(); });
        const base::Result<qkvm::core::Done> done = doneBy(*second, "bios_setup", 30000);
        QVERIFY2(done.ok(), saidBy(done).c_str());
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QVERIFY(bmc.inSetup);
        QVERIFY(*first == nullptr);
        second.reset();
        patient.goodbyes->finish(patient.signOutWithinMs);
        pace.goodbyes->finish(pace.signOutWithinMs);
    }

    void theProgramsEndWhileTheChangeIsOutClearsItAndReadsItBackBeforeTheSessionGoes()
    {
        // The controller takes a while over the change (made as it comes, answered two seconds later), and the program
        // ends meanwhile: its driver let go of, and its goodbyes waited for as main.cpp waits for them. The override is
        // cleared again and read back, and only then is the session given back; the press is told that the override may
        // be set. The clearing was seen to work after the change was seen made; but the change's answer never came, and
        // the controller may have queued it: its record stays, marked so, and the press says so (outside review 2, 3.5;
        // before: let go of, so that a change the controller queued landed with no warning left).
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootTakesMs = 2000;
        // (What comes before the change is given all the time it may take: this is about what follows it. With
        // setupPace()'s 1.5 s, to be let in, for a read to answer and for the change to go out, the press was given up
        // before the change on a loaded PC, gate 47: "Nothing was done", as it is to be for a controller that slow.)
        RedfishDevice::Pace pace = setupPace();
        pace.connectWithinMs = 15'000;
        pace.quietMs = 15'000;
        pace.setupWithinMs = 30'000;
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        // (Held apart from this case: the press may be told after it ends.)
        const auto answer = std::make_shared<std::optional<base::Result<qkvm::core::Done>>>();
        device->act(qkvm::core::Action::plain(u"bios_setup"_s),
                    [answer](const base::Result<qkvm::core::Done>& came) { *answer = came; });
        // Until the change has come, or the press was answered without it (and then in its own words).
        QVERIFY(
            QTest::qWaitFor([&bmc, &answer] { return !bootChanges(bmc).isEmpty() || answer->has_value(); }, 60'000));
        QVERIFY2(!bootChanges(bmc).isEmpty(), answer->has_value() ? saidBy(**answer).c_str() : "");
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        // (Noted before it went.)
        QVERIFY(pace.overrides->standing(bmc.address(), device->machine()).has_value());
        const qsizetype before = bmc.requests.size();
        device.reset();
        QElapsedTimer took;
        took.start();
        pace.goodbyes->finish(pace.signOutWithinMs); // (as main.cpp: the sessions' own time)
        QVERIFY2(took.elapsed() < 8000, QByteArray::number(took.elapsed()).constData());
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        const QStringList after = bmc.requests.mid(before);
        const QString computer = u"GET "_s + bmc.system();
        const QString clearing = u"PATCH "_s + bmc.system();
        QVERIFY2(after.indexOf(clearing) >= 0 && after.indexOf(clearing) < after.lastIndexOf(computer),
                 qPrintable(after.join(u", "_s)));
        QVERIFY2(after.constLast().startsWith(u"DELETE /redfish/v1/SessionService/Sessions/"_s),
                 qPrintable(after.join(u", "_s)));
        QCOMPARE(bmc.signedOut, 1);
        QTRY_VERIFY(answer->has_value());
        QVERIFY2(says(**answer, "the BIOS setup boot override may be set"), saidBy(**answer).c_str());
        QVERIFY2(says(**answer, "The controller's answer to the change did not come, so it may have queued it"),
                 saidBy(**answer).c_str());
        QVERIFY(pace.overrides->standing(bmc.address(), QString()).value_or(qkvm::core::SetupOverrides::Left{}).queued);
    }

    void theProgramsEndWhileTheStartIsWatchedClearsItToo()
    {
        // The change answered and the restart taken, and nothing came of it yet: the start is being watched as the
        // program ends. Cleared again on the way out, as at the end of the press's four minutes.
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.drops = {u"ForceRestart"_s};
        const RedfishDevice::Pace pace = setupPace();
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        // (Held apart from this case: the press may be told after it ends.)
        const auto answer = std::make_shared<std::optional<base::Result<qkvm::core::Done>>>();
        device->act(qkvm::core::Action::plain(u"bios_setup"_s),
                    [answer](const base::Result<qkvm::core::Done>& came) { *answer = came; });
        QTRY_COMPARE_WITH_TIMEOUT(bmc.actions, QStringList{u"system ForceRestart"_s}, 10000);
        QTest::qWait(300);
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs); // (as main.cpp: the sessions' own time)
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        QCOMPARE(bmc.signedOut, 1);
        QTRY_VERIFY(answer->has_value());
        QVERIFY2(says(**answer, "the BIOS setup boot override may be set"), saidBy(**answer).c_str());
        QVERIFY(!pace.overrides->standing(bmc.address(), QString()).has_value());
    }

    // The sixth re-check of the outside review of 0.2.1, v1.1: the program ends while the restart is watched on a board
    // that keeps the override for every boot, after the watch read it cleared by somebody and another tool then set it
    // (to the very bytes of this press's one-time override): the clearing on the way out sends nothing over what stands
    // then (before: the handover lost what the watch had seen, and "Disabled" went over it, shown the board's mark).
    void theProgramsEndAfterSomebodyClearedAnOverrideKeptForEveryBootSendsNothingOverWhatStandsThen()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.keepsOnceAs = u"Continuous"_s;
        bmc.startsIntoSetup = false; // (the boots are the hook's to say)
        bool restarted = false;
        std::atomic<int> readsAfter{0};
        bmc.whenAsked = [&bmc, &restarted, &readsAfter](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                restarted = true;
                return;
            }
            if (restarted && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                const bool first = ++readsAfter == 1;
                bmc.bootEnabled = first ? u"Disabled"_s : u"Once"_s; // (cleared by somebody; set by another tool)
                bmc.bootTarget = first ? u"None"_s : u"BiosSetup"_s;
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        // (Held apart from this case: the press may be told after it ends.)
        const auto answer = std::make_shared<std::optional<base::Result<qkvm::core::Done>>>();
        device->act(qkvm::core::Action::plain(u"bios_setup"_s),
                    [answer](const base::Result<qkvm::core::Done>& came) { *answer = came; });
        // (The third read after the restart: the second was read by the watch, and what it showed taken in.)
        QTRY_VERIFY_WITH_TIMEOUT(readsAfter >= 3, 20000);
        QVERIFY(!answer->has_value());
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs); // (as main.cpp: the sessions' own time)
        bmc.whenAsked = nullptr;
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QCOMPARE(bmc.bootTarget, u"BiosSetup"_s);
        QCOMPARE(bmc.signedOut, 1);
        QTRY_VERIFY(answer->has_value());
        // (The seventh re-check, x1.10: what the press says is what is done: it was seen cleared by somebody, nothing
        // is sent as the connection goes, and what stands then is left as it is, not "cleared as the connection goes".)
        QVERIFY2(says(**answer, "the BIOS setup boot override was seen cleared by something else"),
                 saidBy(**answer).c_str());
        QVERIFY2(says(**answer, "qKVM sends nothing as the connection goes and leaves whatever stands then as it is"),
                 saidBy(**answer).c_str());
        QVERIFY2(!says(**answer, "It is cleared as the connection goes"), saidBy(**answer).c_str());
        QVERIFY2(says(**answer, "card says its override may be set until a look shows it off"),
                 saidBy(**answer).c_str());
    }

    // The seventh re-check of the outside review of 0.2.1, v1.1 (the goodbyes): the program ends after the watch read
    // the override kept for every boot (a board that keeps "Once" so), and by the time the goodbyes read the board it
    // shows "Disabled": no boot clears an override kept for every boot, so somebody did, and nothing is sent over what
    // another tool may set between that read and the clearing, as when the watch itself saw it cleared (before: the
    // goodbyes' own first read did not know it had been kept for every boot, and "Disabled" went all the same).
    void theProgramsEndWhereTheGoodbyesFirstSeeAnOverrideKeptForEveryBootClearedSendsNothing()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.keepsOnceAs = u"Continuous"_s;
        bmc.startsIntoSetup = false; // (the boots are the hook's to say)
        bool restarted = false;
        std::atomic<int> readsAfter{0};
        bmc.whenAsked = [&bmc, &restarted, &readsAfter](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                restarted = true;
                return;
            }
            if (restarted && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                ++readsAfter;
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        // (Held apart from this case: the press may be told after it ends.)
        const auto answer = std::make_shared<std::optional<base::Result<qkvm::core::Done>>>();
        device->act(qkvm::core::Action::plain(u"bios_setup"_s),
                    [answer](const base::Result<qkvm::core::Done>& came) { *answer = came; });
        // (The second read after the restart: the first was the watch's, and showed the override kept for every boot.)
        QTRY_VERIFY_WITH_TIMEOUT(readsAfter >= 2, 20000);
        QVERIFY(!answer->has_value());
        // (Cleared by somebody, and the connection let go of in the same breath: no read of the watch comes between.)
        bmc.bootEnabled = u"Disabled"_s;
        bmc.bootTarget = u"None"_s;
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs); // (as main.cpp: the sessions' own time)
        bmc.whenAsked = nullptr;
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        QCOMPARE(bmc.signedOut, 1);
        QTRY_VERIFY(answer->has_value());
        QVERIFY2(says(**answer, "the BIOS setup boot override may be set"), saidBy(**answer).c_str());
    }

    // ...and the eighth re-check, of v1.1: so too where the restart was handed to its line and its answer had not come
    // when the program ended (the controller took it, and answers late or never): the read right before it showed the
    // override kept for every boot, and the goodbyes' first read shows it "Disabled", so somebody cleared it, and
    // nothing is sent (before: a restart unanswered counted as none, and "Disabled" went). (Planted: the restart handed
    // out not counted, red at the second change.)
    void theProgramsEndWithItsRestartUnansweredWhereTheGoodbyesFirstSeeAnOverrideKeptForEveryBootClearedSendsNothing()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.keepsOnceAs = u"Continuous"_s;
        bmc.startsIntoSetup = false; // (the boots are the hook's to say)
        bmc.resetNeverAnswered = true;
        std::atomic<bool> restarted{false};
        bmc.whenAsked = [&bmc, &restarted](const Asked& asked) {
            if (asked.method == "POST" && asked.path.endsWith("ComputerSystem.Reset")) {
                // (Cleared by somebody as the restart goes; its answer never comes.)
                bmc.bootEnabled = u"Disabled"_s;
                bmc.bootTarget = u"None"_s;
                restarted = true;
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        // (Held apart from this case: the press may be told after it ends.)
        const auto answer = std::make_shared<std::optional<base::Result<qkvm::core::Done>>>();
        device->act(qkvm::core::Action::plain(u"bios_setup"_s),
                    [answer](const base::Result<qkvm::core::Done>& came) { *answer = came; });
        QTRY_VERIFY_WITH_TIMEOUT(restarted, 20000);
        QVERIFY(!answer->has_value());
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs); // (as main.cpp: the sessions' own time)
        bmc.whenAsked = nullptr;
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        QCOMPARE(bmc.signedOut, 1);
        QTRY_VERIFY(answer->has_value());
        QVERIFY2(says(**answer, "the BIOS setup boot override may be set"), saidBy(**answer).c_str());
    }

    // ...and t1.2 (the goodbyes): a read of the press's own that showed another tool's override while the change's task
    // was followed is kept in mind by the press, and the goodbyes know it: the board says nothing of the override by
    // the time they read it, and nothing is sent over what may stand there, as the press's own clearing leaves it
    // (before: the goodbyes did not know, and "Disabled" went over it).
    void theProgramsEndAfterTheFollowShowedAnotherToolsOverrideSendsNothingWhereTheBoardSaysNothingOfIt()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        const QString monitor = u"/redfish/v1/TaskService/Tasks/7/Monitor"_s;
        bmc.bootQueuedAs = Answered(202, {}, "application/json", {"Location: " + monitor.toLatin1()});
        bmc.tasks.insert(monitor, {Answered(202, {})}); // (the task runs on, as long as the press looks)
        bool changed = false;
        std::atomic<int> looks{0};
        bmc.whenAsked = [&bmc, &monitor, &changed, &looks](const Asked& asked) {
            if (asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                changed = true;
                return;
            }
            if (asked.method == "GET" && asked.path == monitor.toLatin1()) {
                ++looks;
                return;
            }
            if (changed && looks == 0 && asked.method == "GET" && asked.path == bmc.system().toLatin1()) {
                // (The follow reads the computer before each look: the first shows another tool's override.)
                bmc.bootEnabled = u"Once"_s;
                bmc.bootTarget = u"Pxe"_s;
            }
        };
        const RedfishDevice::Pace pace = taskPace();
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        const auto answer = std::make_shared<std::optional<base::Result<qkvm::core::Done>>>();
        device->act(qkvm::core::Action::plain(u"bios_setup"_s),
                    [answer](const base::Result<qkvm::core::Done>& came) { *answer = came; });
        // (The first look at the task came after that read, and was answered as running.)
        QTRY_VERIFY_WITH_TIMEOUT(looks >= 1, 20000);
        QVERIFY(!answer->has_value());
        QCOMPARE(bmc.bootTarget, u"Pxe"_s);
        const QString machine = device->machine();
        // (And then no word of the override at all, and no mark.)
        bmc.bootSaidAs = QJsonValue(QJsonValue::Undefined);
        bmc.putsNoMark = true;
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs); // (as main.cpp: the sessions' own time)
        bmc.whenAsked = nullptr;
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QCOMPARE(bmc.bootTarget, u"Pxe"_s);
        QCOMPARE(bmc.signedOut, 1);
        QVERIFY(pace.overrides->standing(bmc.address(), machine).has_value());
    }

    void theClearingOnTheWayOutOfAComputerKnownByItsControllerAloneGoesOnlyWhereTheListHasItAlone_data()
    {
        QTest::addColumn<bool>("anotherComesIn");
        QTest::newRow("listed alone still") << false;
        QTest::newRow("another node comes in while the change is out") << true;
    }

    // ...and x1.4: a card known by its controller alone (its computer gives no number, as some boards do at times) has
    // nothing but its place to be found by, and another node may have taken that place (and gives no number either)
    // when the program goes. The goodbyes read the controller's list under their session first, as the driver's own
    // judgement does, and clear only where it still lists that computer alone (before: the computer at the place that
    // gave no number was cleared, whichever it was).
    void theClearingOnTheWayOutOfAComputerKnownByItsControllerAloneGoesOnlyWhereTheListHasItAlone()
    {
        QFETCH(bool, anotherComesIn);
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.beServer(zero, aRoot);
        bmc.bootTakesMs = 1000;
        bmc.whenAsked = [&bmc, anotherComesIn](const Asked& asked) {
            if (anotherComesIn && asked.method == "PATCH" && asked.body.contains("BiosSetup")) {
                bmc.others = {{u"Node2"_s, QJsonValue(), u"Off"_s}};
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        const QString machine = QString(qkvm::core::redfish::saidNone) + digestOf(aRoot);
        const qkvm::core::ServerPlace place{bmc.system(), false};
        auto device = std::make_unique<RedfishDevice>(keptAs(bmc, machine, place), bmc.password, pace);
        device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(bootChanges(bmc), QStringList{u"Once BiosSetup"_s}, 10000);
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
        bmc.whenAsked = nullptr;
        QCOMPARE(bmc.signedOut, 1);
        if (anotherComesIn) {
            QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
            QCOMPARE(bmc.bootEnabled, u"Once"_s);
            QVERIFY(pace.overrides->standing(bmc.address(), QString()).has_value());
        } else {
            QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
            QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        }
    }

    // ...and the eighth re-check of the outside review of 0.2.1, y1.1: so before every clearing it sends, also the one
    // sent again after its mark was refused (412): another node that came in between the first read and that clearing
    // (and took the place, its mark another) is no computer listed alone (before: only the place was read again, and
    // "Disabled" went to whatever stood there; planted: the list left unread there, red at the second change).
    void theClearingOnTheWayOutSentAgainAfterARefusedMarkGoesOnlyWhereTheListStillHasItsComputerAlone()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.beServer(zero, aRoot);
        bmc.bootTakesMs = 1000;
        bool refused = false;
        bmc.whenAsked = [&bmc, &refused](const Asked& asked) {
            if (!refused && asked.method == "PATCH" && asked.body.contains("Disabled")) {
                refused = true;
                // (Another node comes in, and what stands at the place is another resource: its mark another, 412.)
                bmc.others = {{u"Node2"_s, QJsonValue(), u"Off"_s}};
                bmc.mark = u"\"1791409999\""_s;
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        const QString machine = QString(qkvm::core::redfish::saidNone) + digestOf(aRoot);
        const qkvm::core::ServerPlace place{bmc.system(), false};
        auto device = std::make_unique<RedfishDevice>(keptAs(bmc, machine, place), bmc.password, pace);
        device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(bootChanges(bmc), QStringList{u"Once BiosSetup"_s}, 10000);
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
        bmc.whenAsked = nullptr;
        QVERIFY2(refused, "the clearing on the way out was not refused as the test wants");
        QCOMPARE(bmc.signedOut, 1);
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QVERIFY(pace.overrides->standing(bmc.address(), QString()).has_value());
    }

    // ...and N1 of that re-check: a card known by nothing (neither its computer nor its controller gave a number, and
    // the driver took the computer listed alone for its own) is cleared on the way out only where the computer there
    // still gives no number: one that gives one now may be another node put in its place, and is sent nothing, as a
    // card known by its controller alone sends it nothing (before: such a card's mark, empty, held the computer to
    // nothing, and "Disabled" went to whatever was listed alone there).
    void theClearingOnTheWayOutOfAComputerKnownByNothingGoesToNoneThatNowGivesANumber()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.beServer(QJsonValue(), QJsonValue());
        bmc.bootTakesMs = 1000;
        const RedfishDevice::Pace pace = setupPace();
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(bootChanges(bmc), QStringList{u"Once BiosSetup"_s}, 10000);
        QVERIFY2(device->machine().isEmpty(), qPrintable(device->machine()));
        // (Listed alone at its place still, and giving a number of its own from now on.)
        bmc.uuid = aSystem;
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
        QCOMPARE(bmc.signedOut, 1);
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QVERIFY(pace.overrides->standing(bmc.address(), QString()).has_value());
    }

    // ...and the outside review of 0.3.0, part B, z1.6: so is its read-back. Another node that comes in between the
    // clearing and the read that would see it off, and gives no number either, may stand at the place by then: what
    // that read shows is no word of this card's computer, and the record stays (before: the read-back took whatever
    // stood at the place, and the record went).
    void theClearingOnTheWayOutOfAComputerKnownByNothingIsSeenOffOnlyWhereTheListStillHasItAlone()
    {
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.beServer(QJsonValue(), QJsonValue());
        bmc.drops = {u"ForceRestart"_s};
        bool cleared = false;
        bmc.whenAsked = [&bmc, &cleared](const Asked& asked) {
            if (!cleared && asked.method == "PATCH" && asked.body.contains("Disabled")) {
                cleared = true;
                bmc.others = {{u"Node2"_s, QJsonValue(), u"Off"_s}};
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
        // (Its restart taken, and its start watched as the driver goes: the override is the press's own, and seen off
        // there where a read-back shows it so, theProgramsEndWhileTheStartIsWatchedClearsItToo.)
        QTRY_COMPARE_WITH_TIMEOUT(bmc.actions, QStringList{u"system ForceRestart"_s}, 10000);
        QTest::qWait(300);
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        QVERIFY2(device->machine().isEmpty(), qPrintable(device->machine()));
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
        bmc.whenAsked = nullptr;
        QVERIFY2(cleared, "the clearing on the way out was not sent as the test wants");
        QCOMPARE(bmc.signedOut, 1);
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QVERIFY2(pace.overrides->standing(bmc.address(), QString()).has_value(),
                 "a read-back of whatever stood at the place let the record go");
    }

    void aDriverLetGoOfMidWayWhoseClearingIsRefusedLeavesTheCardSayingSo()
    {
        // The card changed while the start was watched (its driver let go of, a new one made, the program going on):
        // the clearing on the way out is refused, and the session is given back all the same. The driver made anew says
        // on the card that the override may be set, until a look shows it off (here: once somebody cleared it at the
        // controller's own page, and nothing of the press can still come). (Let go of once the change was answered:
        // while its answer is out, its record is marked as one the controller may queue, which no look lets go,
        // aChangeIsMarkedAsOneTheControllerMayQueueBeforeItGoes; outside review 2, 3.5.)
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootTakesMs = 1000;
        bmc.clearStatus = 500;
        bmc.startsIntoSetup = false; // (not taken: the override stays set)
        const RedfishDevice::Pace pace = setupPace();
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(bmc.actions, QStringList{u"system ForceRestart"_s}, 10000);
        QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
        device.reset();
        QTRY_COMPARE_WITH_TIMEOUT(bmc.signedOut, 1, 10000);
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        RedfishDevice anew(at(bmc), bmc.password, pace);
        QCOMPARE(leftOnTheCard(anew), qkvm::core::SetupOverrides::onTheCard());
        bmc.bootEnabled = u"Disabled"_s;
        QTRY_VERIFY_WITH_TIMEOUT(leftOnTheCard(anew).isEmpty(), 20000);
        QVERIFY(!pace.overrides->standing(bmc.address(), anew.machine()).has_value());
    }

    void aClearingOnTheWayOutChangesNoOtherServerAndNoOtherToolsOverride()
    {
        // What the controller shows by the time the driver goes is not this press's to change: another computer under
        // the same session (by its number), or another tool's override in place of the BIOS setup one. Left as it is.
        for (const bool otherServer : {true, false}) {
            RedfishByHand bmc;
            offersSetup(bmc);
            bmc.bootTakesMs = 1000;
            const RedfishDevice::Pace pace = setupPace();
            auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
            device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
            QTRY_COMPARE_WITH_TIMEOUT(bootChanges(bmc), QStringList{u"Once BiosSetup"_s}, 10000);
            if (otherServer) {
                bmc.uuid = RedfishByHand::fresh();
            } else {
                bmc.bootEnabled = u"Continuous"_s;
                bmc.bootTarget = u"Pxe"_s;
            }
            device.reset();
            pace.goodbyes->finish(pace.signOutWithinMs);
            QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
            QCOMPARE(bmc.signedOut, 1);
            // (Another server's override says nothing of this one's: noted still. Another tool's in its place: the
            // BIOS setup one is not set, but the change of this press's may yet come, and it stands until a look.)
            QVERIFY(pace.overrides->standing(bmc.address(), QString()).has_value());
        }
    }

    void aClearingOnTheWayOutRefusedForAStateThatChangedIsSentAgainWithTheNewMark()
    {
        // (Outside review of 0.2.0's Redfish fixes, L9.) The same on the way out: the goodbyes' clearing, refused for a
        // mark that moved on since their read, is read again and sent shown the new mark, not "*".
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootTakesMs = 1000;
        bool once = false;
        bmc.whenAsked = [&bmc, &once](const Asked& asked) {
            if (!once && asked.method == "PATCH" && asked.body.contains("Disabled")) {
                once = true;
                bmc.mark = u"\"1791401399\""_s;
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(bootChanges(bmc), QStringList{u"Once BiosSetup"_s}, 10000);
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        QVERIFY2(!bmc.ifMatches.contains("*"_ba), bmc.ifMatches.join(' ').constData());
        QCOMPARE(bmc.ifMatches.constLast(), "\"1791401399\""_ba);
        QCOMPARE(bmc.signedOut, 1);
        bmc.whenAsked = nullptr;
    }

    void aClearingOnTheWayOutRefusedAtEveryMarkIsSentThreeTimesAtTheMost()
    {
        // (Outside review of 0.2.0's Redfish fixes, round 2, L3.) The goodbyes' clearing at a controller whose mark
        // moves at every read and that refuses every mark it is shown: three clearings, the third "*", and no fourth
        // (without the bound, sent again until their thirty seconds, here four, run out).
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootTakesMs = 1000;
        const RedfishDevice::Pace pace = setupPace();
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(bootChanges(bmc), QStringList{u"Once BiosSetup"_s}, 10000);
        QList<QByteArray> clearings;
        marksMoveAtEveryRead(bmc, nullptr, &clearings);
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
        QVERIFY2(twoMarksThenWhatever(clearings), clearings.join(' ').constData());
        QCOMPARE(bmc.bootEnabled, u"Disabled"_s);
        QCOMPARE(bmc.signedOut, 1);
        bmc.whenAsked = nullptr;
    }

    void aClearingOnTheWayOutReadBackAsNothingLeavesItNoted()
    {
        // The clearing taken (204), and its computer read back with an empty Boot: not seen off (review 4's MEDIUM 2),
        // so it stays noted for the next start.
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootTakesMs = 1000;
        bmc.whenAsked = [&bmc](const Asked& asked) {
            if (asked.method == "PATCH" && asked.body.contains("Disabled")) {
                bmc.bootSaidAs = QJsonObject{};
            }
        };
        const RedfishDevice::Pace pace = setupPace();
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(bootChanges(bmc), QStringList{u"Once BiosSetup"_s}, 10000);
        device.reset();
        pace.goodbyes->finish(pace.signOutWithinMs);
        QCOMPARE(bootChanges(bmc), (QStringList{u"Once BiosSetup"_s, u"Disabled"_s}));
        QCOMPARE(bmc.signedOut, 1);
        QVERIFY(pace.overrides->standing(bmc.address(), QString()).has_value());
    }

    void theEndIsBoundedWhereTheClearingIsNotAnswered()
    {
        // A controller that answers no change in time: the program's end waits for the clearing its time and the
        // session's goodbye after it, and no longer; what was not seen is left noted.
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootTakesMs = 20'000;
        const RedfishDevice::Pace pace = setupPace();
        auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
        device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(bootChanges(bmc), QStringList{u"Once BiosSetup"_s}, 10000);
        device.reset();
        QElapsedTimer took;
        took.start();
        pace.goodbyes->finish(pace.signOutWithinMs); // (as main.cpp: the sessions' own time)
        const qint64 waited = took.elapsed();
        QVERIFY2(waited < pace.setupClearWithinMs + pace.signOutWithinMs + 2000,
                 QByteArray::number(waited).constData());
        QCOMPARE(pace.goodbyes->underWay(), 0);
        QVERIFY(pace.overrides->standing(bmc.address(), QString()).has_value());
    }

    void theNextStartTellsWhatWasLeftOnTheCardAndAsANotice()
    {
        // The program ended with the override not seen cleared (the clearing refused): noted beside the settings. The
        // next start reads it, tells it as a notice for the server's card, and the card says it, until a look shows the
        // override off; then nothing of it is kept. (Ended once the change was answered, while the start was watched:
        // ended while its answer is out, the record is marked as one the controller may queue, which no look lets go,
        // aChangeIsMarkedAsOneTheControllerMayQueueBeforeItGoes; outside review 2, 3.5.)
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.setup-overrides"_s);
        RedfishByHand bmc;
        offersSetup(bmc);
        bmc.bootTakesMs = 1000;
        bmc.clearStatus = 500;
        bmc.startsIntoSetup = false; // (not taken: the override stays set)
        RedfishDevice::Pace pace = setupPace();
        pace.overrides = std::make_shared<qkvm::core::SetupOverrides>(file);
        QString machine;
        {
            auto device = std::make_unique<RedfishDevice>(at(bmc), bmc.password, pace);
            device->act(qkvm::core::Action::plain(u"bios_setup"_s), [](const base::Result<qkvm::core::Done>&) {});
            QTRY_COMPARE_WITH_TIMEOUT(bmc.actions, QStringList{u"system ForceRestart"_s}, 10000);
            QCOMPARE(bootChanges(bmc), QStringList{u"Once BiosSetup"_s});
            machine = device->machine();
            device.reset();
            pace.goodbyes->finish(pace.signOutWithinMs); // (as main.cpp: the sessions' own time)
        }
        QCOMPARE(bmc.bootEnabled, u"Once"_s);
        pace.overrides.reset();
        // The next start.
        const auto next = std::make_shared<qkvm::core::SetupOverrides>(file);
        QCOMPARE(next->all().size(), 1);
        qkvm::core::OwnKvm card;
        card.id = u"0a1b2c3d"_s;
        card.name = u"rack 7"_s;
        card.kind = u"redfish"_s;
        card.address = bmc.address().toString();
        card.machine = machine;
        qkvm::core::OwnKvm other = card;
        other.id = u"4e5f6a7b"_s;
        other.name = u"another"_s;
        other.address = u"https://127.0.0.1:1"_s;
        other.machine.clear();
        const QStringList told = next->toldAtStart({card, other});
        QCOMPARE(told.size(), 1);
        QVERIFY2(told.constFirst().startsWith(u"rack 7: its BIOS setup boot override may still be set"_s),
                 qPrintable(told.constFirst()));
        RedfishDevice::Pace again = setupPace();
        again.overrides = next;
        RedfishDevice started(keptAs(bmc, machine), bmc.password, again);
        QCOMPARE(leftOnTheCard(started), qkvm::core::SetupOverrides::onTheCard());
        bmc.bootEnabled = u"Disabled"_s;
        QTRY_VERIFY_WITH_TIMEOUT(leftOnTheCard(started).isEmpty(), 20000);
        QVERIFY(qkvm::core::SetupOverrides(file).all().isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestRedfishSetup)
#include "test_redfish_setup.moc"
