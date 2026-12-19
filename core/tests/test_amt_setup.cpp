#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <QByteArray>
#include <QDateTime>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <qkvm/base/result.h>
#include <qkvm/core/amt_answers.h>
#include <qkvm/core/amt_asker.h>
#include <qkvm/core/amt_device.h>
#include <qkvm/core/server_types.h>
#include <qkvm/core/settings.h>
#include <qkvm/core/setup_overrides.h>
#include <qkvm/core/sign_in_pacing.h>

#include "amt_by_hand.h"

// A PC with Intel AMT started into its BIOS setup from this PC's own wall (AmtDevice, amt_setup.cpp; docs/amt-design.md
// section 5, step 7), and its note beside the settings (section 9, item 3, M8), against the stand-in engine
// (amt_by_hand.h) with each fault the step names, on this PC's loopback address only. What was armed, made the next
// boot and switched is read from the stand-in's own record of it (bootSteps, bootPuts, powerChanges), never from what
// the driver says of it.
using namespace Qt::StringLiterals;
namespace base = qkvm::base;
namespace core = qkvm::core;
namespace amt = qkvm::core::amt;
using core::AmtDevice;
using namespace qkvm::core::testing;
using Request = std::pair<QByteArray, QByteArray>;

namespace {

// The waits of one test, as test_amt_device's: short to answer (`quietMs`), sign-ins counted on a clock of its own.
struct Run {
    explicit Run(int quiet = 1500) : quietMs(quiet)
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
        made.quietMs = quietMs;
        made.signInQuietMs = 1500;
        made.transferMs = 2000;
        made.pacing = pacing;
        made.signIns = signIns;
        return made;
    }
    int quietMs = 1500;
    qint64 clockMs = 1'000'000;
    std::shared_ptr<core::SignInPacing> pacing;
    std::shared_ptr<core::AmtSignIns> signIns;
};

// Where the notes are kept, in a folder of the test's own, their doubts on a steady clock the test moves on.
struct Notes {
    Notes() : file(folder.filePath(u"setup-overrides.json"_s)), kept(read()) {}
    Notes(const Notes&) = delete;
    Notes& operator=(const Notes&) = delete;
    Notes(Notes&&) = delete;
    Notes& operator=(Notes&&) = delete;
    ~Notes() = default;

    // The file read anew, as at the next start, on the same clock.
    std::shared_ptr<core::SetupOverrides> read()
    {
        return std::make_shared<core::SetupOverrides>(file, std::function<QDateTime()>(), [this] { return steadyMs; });
    }
    QTemporaryDir folder;
    QString file;
    qint64 steadyMs = 0;
    std::shared_ptr<core::SetupOverrides> kept;
};

// The driver's steady clock (AmtDevice::Times::steadyMs): it runs as the real one does, and is moved on at once where a
// test has time pass (L5, V3: a press's or a clearing's time, a switch-on's wait, gone by without waiting it out).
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

// The web's times, made short (a switch-on waited for 3 s), its notes in `notes`.
AmtDevice::Times quick(const std::shared_ptr<core::SetupOverrides>& notes)
{
    AmtDevice::Times times;
    times.freshMs = 1000;
    times.retryLookMs = 400;
    times.hiccupMs = 4500;
    times.confirmWithinMs = 3000;
    times.confirmEveryMs = 200;
    times.followUpMs = {200, 400};
    times.setupLateMs = 1000;
    times.overrides = notes;
    return times;
}

QString numberOf(const QByteArray& guid)
{
    return amt::ownNumber(QString::fromLatin1(guid));
}

std::unique_ptr<AmtDevice> driverOf(const AmtByHand& engine, const Run& run, const AmtDevice::Times& times)
{
    AmtDevice::Where where{QUrl(engine.address()), u"admin"_s, false, {}, numberOf(engine.guid), u"stills"_s};
    return std::make_unique<AmtDevice>(std::move(where), u"secret"_s, run.pace(), times);
}

// The engine's card, as the wall keeps it.
core::OwnKvm cardOf(const AmtByHand& engine)
{
    core::OwnKvm card;
    card.id = u"0d0a0005"_s;
    card.kind = u"amt"_s;
    card.name = u"Desk 7"_s;
    card.address = engine.address();
    card.machine = numberOf(engine.guid);
    return card;
}

core::Status lookedAt(AmtDevice& device, int withinMs = 15'000)
{
    const QSignalSpy looked(&device, &core::OwnDevice::looked);
    device.look();
    if (!QTest::qWaitFor([&looked] { return !looked.isEmpty(); }, withinMs)) {
        QTest::qFail("no look came", __FILE__, __LINE__);
    }
    return device.status();
}

// ...one that read the boot settings: a look that never read them proves nothing of what they say.
core::Status lookedAtTheBoot(AmtDevice& device, const AmtByHand& engine)
{
    const Request read{"Get", "AMT_BootSettingData"};
    const qsizetype before = engine.requests.count(read);
    const core::Status said = lookedAt(device);
    if (engine.requests.count(read) <= before) {
        QTest::qFail("the look did not read the boot settings", __FILE__, __LINE__);
    }
    return said;
}

// Right after the engine first answers `what`, `change` is made to it (once).
void after(AmtByHand& engine, const QByteArray& what, std::function<void(AmtByHand&)> change)
{
    auto made = std::make_shared<bool>(false);
    engine.afterEach = [&engine, what, made, change = std::move(change)](const QByteArray& answered) {
        if (answered == what && !std::exchange(*made, true)) {
            change(engine);
        }
    };
}

// Another PC takes the address: in another realm, or in the same (one realm across a fleet), its BIOS setup boot not
// armed.
void anotherPcIn(AmtByHand& engine, bool sameRealm)
{
    AmtByHand::Lease lease;
    if (sameRealm) {
        lease.realm = engine.realm;
    }
    engine.takeTheAddress(lease);
    engine.biosSetupArmed = false;
}

using Came = std::shared_ptr<std::optional<base::Result<core::Done>>>;
Came pressing(AmtDevice& device, std::optional<bool> askedOn = std::nullopt)
{
    Came came = std::make_shared<std::optional<base::Result<core::Done>>>();
    core::Action action = core::Action::plain(u"bios_setup"_s);
    action.askedOn = askedOn;
    device.act(action, [came](base::Result<core::Done> said) { came->emplace(std::move(said)); });
    return came;
}
base::Result<core::Done> waitedFor(const Came& came, int withinMs = 20'000)
{
    if (!QTest::qWaitFor([&came] { return came->has_value(); }, withinMs)) {
        return base::Error{"test", "nothing came"};
    }
    return **came;
}
base::Result<core::Done> pressed(AmtDevice& device, std::optional<bool> askedOn = std::nullopt)
{
    return waitedFor(pressing(device, askedOn));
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

QString setupLeftOn(const core::Status& status)
{
    return status.server.value_or(core::ServerReadings{}).setupLeft;
}

const QByteArray armed = "Put BIOSSetup=true";
const QByteArray role = "Role=1 of Intel(r) AMT: Boot Configuration 0";
const QByteArray cleared = "Put BIOSSetup=false";
const QString armedBeforeWords = u"the BIOS setup boot was armed already before this press, and is left armed as it "
                                 u"was, so the next boot may land in the BIOS setup"_s;
const QString roleRefused = u"The engine would not make the BIOS setup boot the next one: unknown error"_s;
// What the card of a driver made anew says while a note from before it stands (after a restart): it saw no press, and
// the note does not say whether the one that left it was taken, so neither "did not end" nor "until the PC has
// started", as the start's notice (L5).
const QString noPressSeenWords = u"Its BIOS setup boot may still be armed from a start into BIOS setup, so its next "
                                 u"boot may land in the BIOS setup. Look at the PC when it next starts. Shown until "
                                 u"qKVM reads that its next boot no longer goes into the BIOS setup."_s;

} // namespace

class TestAmtSetup : public QObject {
    Q_OBJECT

private slots:
    // --- As the web does it -------------------------------------------------------------------------------------

    // The web's calls in the web's order, once each: which PC answers, its power, what its engine offers and its boot
    // settings, all under one nonce; then the boot armed with every other option at its safe value, made the next
    // one, its boot settings read again (amt7 L2: the web does not), and the PC reset where it is on, or switched on
    // (and seen on) where it is off. Its note stands until a look reads that the boot is not the next one: the start
    // used the role up, and left BIOSSetup on, as a real engine did (step 6).
    void itStartsIntoSetupAsTheWebDoes_data()
    {
        QTest::addColumn<int>("power");
        QTest::addColumn<int>("sent");
        QTest::newRow("on: reset") << 2 << 10;
        QTest::newRow("off: switched on") << 8 << 2;
    }
    void itStartsIntoSetupAsTheWebDoes()
    {
        QFETCH(int, power);
        QFETCH(int, sent);
        AmtByHand engine;
        engine.power = power;
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device, power == 2);
        QVERIFY2(came.ok(), qPrintable(wordsOf(came)));
        const QByteArray taken = "Role used by " + QByteArray::number(sent);
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role, taken}));
        QVERIFY(engine.biosSetupArmed && !engine.roleIsNext);
        QCOMPARE(changesAsked(engine), QList<int>{sent});
        const QList<Request> wanted{{"Enumerate", "CIM_ComputerSystemPackage"},
                                    {"Pull", "CIM_ComputerSystemPackage"},
                                    {"Enumerate", "CIM_AssociatedPowerManagementService"},
                                    {"Pull", "CIM_AssociatedPowerManagementService"},
                                    {"Get", "AMT_BootCapabilities"},
                                    {"Get", "AMT_BootSettingData"},
                                    {"Put", "AMT_BootSettingData"},
                                    {"SetBootConfigRole", "CIM_BootService"},
                                    {"Get", "AMT_BootSettingData"},
                                    {"RequestPowerStateChange", "CIM_PowerManagementService"}};
        QCOMPARE(asked(engine).mid(0, wanted.size()), wanted);
        // The Put: every option the engine said, BIOSSetup armed, every other at its safe value, the identifiers as
        // they were said.
        QCOMPARE(engine.bootPuts.size(), 1);
        const QHash<QByteArray, QByteArray>& put = engine.bootPuts.constFirst();
        for (const QByteArray& name : amt_names::bootPutRequired()) {
            const bool number = name == "FirmwareVerbosity" || name == "IDERBootDevice" || name == "BootMediaIndex" ||
                                name == "UefiBootNumberOfParams";
            QCOMPARE(put.value(name), QByteArray(name == "BIOSSetup" ? "true" : number ? "0" : "false"));
        }
        QCOMPARE(put.value("InstanceID"), QByteArray(amt_names::bootSettings));
        QCOMPARE(put.value("OwningEntity"), QByteArray("Intel(r) AMT"));
        // Noted, and let go of by the look that reads the boot is not the next one, by its role.
        QCOMPARE(notes.kept->all().size(), 1);
        QCOMPARE(notes.kept->all().constFirst().machine, numberOf(engine.guid));
        const core::Status said = lookedAtTheBoot(*device, engine);
        QCOMPARE(said.state, u"online"_s);
        QVERIFY(setupLeftOn(said).isEmpty());
        QVERIFY(notes.kept->all().isEmpty());
        QVERIFY(asked(engine).contains(Request{"Enumerate", "CIM_ElementSettingData"}));
        QCOMPARE(changesAsked(engine), QList<int>{sent});
    }

    // A press after such a start (BIOSSetup left on, its role used up) whose role is refused: no "armed before", and
    // the boot is cleared again; its note goes, as the earlier one's. (The web, and this program before step 6, took
    // BIOSSetup alone for armed, and left it so.)
    void aPressAfterAFinishedStartIsNoArmedBefore()
    {
        AmtByHand engine;
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> first = pressed(*device, true);
        QVERIFY2(first.ok(), qPrintable(wordsOf(first)));
        QVERIFY(engine.biosSetupArmed && !engine.roleIsNext);
        engine.roleReturns = 2;
        const base::Result<core::Done> came = pressed(*device, true);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QCOMPARE(wordsOf(came), u"Nothing was done: the boot could not be armed in full (%1); the BIOS setup boot was "
                                u"cleared again."_s.arg(roleRefused));
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role, "Role used by 10", armed, role, cleared}));
        QVERIFY(!engine.biosSetupArmed);
        QCOMPARE(changesAsked(engine), QList<int>{10});
        QVERIFY(notes.kept->all().isEmpty());
    }

    // What its engine offers is on the card: a start into BIOS setup only where it says so. Where it does not, or says
    // it in a way that cannot be read, a press sends nothing.
    void whatTheEngineDoesNotOfferIsRefused_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("offered") << 0;
        QTest::newRow("not offered") << 1;
        QTest::newRow("said in a way that cannot be read") << 2;
        QTest::newRow("said in a text not as written") << 3; // (3-F6)
    }
    void whatTheEngineDoesNotOfferIsRefused()
    {
        QFETCH(int, how);
        AmtByHand engine;
        engine.biosSetupSupported = how != 1;
        if (how == 2) {
            engine.sayInstead.insert("BIOSSetup", "maybe");
        } else if (how == 3) {
            engine.notAsWritten.insert("AMT_BootCapabilities.BIOSSetup");
        }
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.capabilities.value_or(QStringList()).contains(u"bios_setup"_s), how == 0);
        if (how == 0) {
            return;
        }
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("invalid"));
        QCOMPARE(wordsOf(came), u"This PC's Intel AMT does not offer starting into its BIOS setup"_s);
        QVERIFY(engine.bootPuts.isEmpty() && engine.bootSteps.isEmpty() && engine.powerChanges.isEmpty());
        QVERIFY(notes.kept->all().isEmpty());
    }

    // Held to the power its question was asked in: nothing is sent where the PC is otherwise by then.
    void thePowerItWasAskedInIsHeldTo_data()
    {
        QTest::addColumn<int>("power");
        QTest::addColumn<QString>("words");
        QTest::newRow("on now") << 2
                                << u"Nothing was done: the PC is on now, and it was off when you were asked to "
                                   u"switch it on. Ask again."_s;
        QTest::newRow("off now") << 8
                                 << u"Nothing was done: the PC is off now, and it was on when you were asked to "
                                    u"restart it. Ask again."_s;
    }
    void thePowerItWasAskedInIsHeldTo()
    {
        QFETCH(int, power);
        QFETCH(QString, words);
        AmtByHand engine;
        engine.power = power;
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device, power != 2);
        QCOMPARE(codeOf(came), std::string("power_changed"));
        QCOMPARE(wordsOf(came), words);
        QVERIFY(engine.bootPuts.isEmpty() && engine.powerChanges.isEmpty());
    }

    // --- Each fault of the step ---------------------------------------------------------------------------------

    // A boot option that destroys data, armed by another tool: neither cleared nor carried out, and nothing sent.
    void aDestructiveOptionArmedSendsNothing()
    {
        AmtByHand engine;
        engine.secureEraseArmed = true;
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QCOMPARE(wordsOf(came), u"Nothing was done: a boot option that qKVM does not arm is already set on this PC "
                                u"(SecureErase). Clear it first."_s);
        QVERIFY(engine.bootPuts.isEmpty() && engine.bootSteps.isEmpty() && engine.powerChanges.isEmpty());
        QVERIFY(engine.secureEraseArmed);
        QVERIFY(notes.kept->all().isEmpty());
    }

    // M3: such an option said, and in a way that cannot be read, is no "not armed": nothing is sent.
    void aDestructiveOptionThatCannotBeReadSendsNothing_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("not a boolean") << 0;
        QTest::newRow("twice") << 1;
        QTest::newRow("as a record") << 2;
        QTest::newRow("after hundreds of others") << 3;
    }
    void aDestructiveOptionThatCannotBeReadSendsNothing()
    {
        QFETCH(int, how);
        AmtByHand engine;
        if (how == 0) {
            engine.sayInstead.insert("SecureErase", "maybe");
        } else if (how == 3) {
            engine.saidLast.insert("SecureErase", 300);
        } else {
            engine.reshaped.insert("SecureErase", how == 1 ? AmtByHand::Shape::Twice : AmtByHand::Shape::AsARecord);
        }
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        // (Of an instance not read whole, every flag may be said again past what was read: none of its options can be
        // read, 3-F6.)
        const QString which = how == 3 ? u"PlatformErase, SecureErase, ConfigurationDataReset, ReflashBIOS, UseIDER, "
                                         u"UserPasswordBypass"_s
                                       : u"SecureErase"_s;
        QCOMPARE(wordsOf(came), u"Nothing was done: whether a boot option that qKVM does not arm is set on this PC "
                                u"cannot be read (%1). Look at its boot settings first."_s.arg(which));
        QVERIFY(engine.bootPuts.isEmpty() && engine.bootSteps.isEmpty() && engine.powerChanges.isEmpty());
        QVERIFY(notes.kept->all().isEmpty());
    }

    // M1: whether the BIOS setup boot is armed already, said in a way that cannot be read, is neither "armed before"
    // (left so) nor "not armed" (cleared where the press fails): nothing is sent. (AMT_BootCapabilities says it is
    // offered, as it is.) So too where BIOSSetup is on, and its role toward the PC cannot be read (step 6).
    void aBiosSetupBootThatCannotBeReadSendsNothing_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("not a boolean") << 0;
        QTest::newRow("twice") << 1;
        QTest::newRow("as a record") << 2;
        QTest::newRow("after hundreds of others") << 3;
        QTest::newRow("on, its role no number") << 4;
        QTest::newRow("on, its role unknown (0)") << 5;
        QTest::newRow("on, its role not to be listed") << 6;
        // 3-F6: a text not as written (cleaned of a sign that cannot be shown), and a flag said where an instance is
        // not read whole (it is said again past what is read): neither is read as what it seems to say.
        QTest::newRow("in a text not as written") << 7;
        QTest::newRow("said, and again after hundreds of others") << 8;
        QTest::newRow("on, its role in a text not as written") << 9;
    }
    void aBiosSetupBootThatCannotBeReadSendsNothing()
    {
        QFETCH(int, how);
        AmtByHand engine;
        const QByteArray name = "AMT_BootSettingData.BIOSSetup";
        const bool ofTheRole = (how >= 4 && how <= 6) || how == 9;
        if (ofTheRole) {
            engine.biosSetupArmed = true;
            engine.roleIsNext = true;
            engine.roleSays = how == 5 ? 0 : 1;
            if (how == 4) {
                engine.sayInstead.insert("CIM_ElementSettingData.IsNext", "maybe");
            } else if (how == 6) {
                engine.troubles.insert("Enumerate CIM_ElementSettingData", AmtByHand::Trouble{AmtByHand::Odd::Fault});
            } else if (how == 9) {
                engine.notAsWritten.insert("CIM_ElementSettingData.IsNext");
            }
        } else if (how == 0) {
            engine.sayInstead.insert(name, "maybe");
        } else if (how == 3) {
            engine.saidLast.insert(name, 300);
        } else if (how == 7) {
            engine.notAsWritten.insert(name);
        } else if (how == 8) {
            engine.reshaped.insert(name, AmtByHand::Shape::AgainLate);
        } else {
            engine.reshaped.insert(name, how == 1 ? AmtByHand::Shape::Twice : AmtByHand::Shape::AsARecord);
        }
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        // (Of boot settings not read whole, every flag may be said again past what was read: the options that qKVM
        // does not arm are named first, 3-F6.)
        QCOMPARE(wordsOf(came), how == 3 || how == 8
                                    ? u"Nothing was done: whether a boot option that qKVM does not arm is set on this "
                                      u"PC cannot be read (PlatformErase, SecureErase, ConfigurationDataReset, "
                                      u"ReflashBIOS, UseIDER, UserPasswordBypass). Look at its boot settings first."_s
                                    : u"Nothing was done: whether this PC's BIOS setup boot is armed already cannot "
                                      u"be read. Look at its boot settings first."_s);
        QVERIFY(asked(engine).contains(Request{"Get", "AMT_BootSettingData"}));
        QCOMPARE(asked(engine).contains(Request{"Enumerate", "CIM_ElementSettingData"}), ofTheRole);
        QVERIFY(engine.bootPuts.isEmpty() && engine.bootSteps.isEmpty() && engine.powerChanges.isEmpty());
        QVERIFY(notes.kept->all().isEmpty());
    }

    // The Put refused: nothing was armed, nothing more is sent, and no note is left; a boot armed before is said, and
    // only where its role says it is the next boot's (BIOSSetup alone is left on by a start, step 6).
    void aPutRefusedArmsNothing_data()
    {
        QTest::addColumn<bool>("on");
        QTest::addColumn<bool>("before");
        QTest::newRow("not armed before") << false << false;
        QTest::newRow("armed before") << true << true;
        QTest::newRow("on, and not the next boot's") << true << false;
    }
    void aPutRefusedArmsNothing()
    {
        QFETCH(bool, on);
        QFETCH(bool, before);
        AmtByHand engine;
        engine.biosSetupArmed = on;
        engine.roleIsNext = before;
        engine.roleSays = 1; // (next for every boot, DSP1012: as next as 3)
        engine.troubles.insert("Put AMT_BootSettingData", AmtByHand::Trouble{AmtByHand::Odd::Fault});
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        const QString refused = u"The machine refused to arm the BIOS setup boot: The machine answered: The sender was "
                                u"not authorized to access the resource"_s;
        const QString left = before ? u"; "_s + armedBeforeWords : QString();
        QCOMPARE(wordsOf(came), QString(refused + left + u"."_s));
        QVERIFY(engine.bootSteps.isEmpty() && engine.powerChanges.isEmpty());
        QCOMPARE(asked(engine).count(Request{"Put", "AMT_BootSettingData"}), 1);
        QCOMPARE(engine.biosSetupArmed, on);
        QVERIFY(notes.kept->all().isEmpty());
    }

    // The role refused: the boot is cleared again (one Put of it false, every other option safe), no power change goes,
    // and the note goes with it; where it was armed before the press, it is left as it was, and so is the note.
    void aRefusedRoleIsClearedAgain_data()
    {
        QTest::addColumn<bool>("before");
        QTest::newRow("not armed before") << false;
        QTest::newRow("armed before") << true;
    }
    void aRefusedRoleIsClearedAgain()
    {
        QFETCH(bool, before);
        AmtByHand engine;
        engine.biosSetupArmed = before;
        engine.roleIsNext = before;
        engine.roleReturns = 2;
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QVERIFY(engine.powerChanges.isEmpty());
        if (!before) {
            QCOMPARE(wordsOf(came), u"Nothing was done: the boot could not be armed in full (%1); the BIOS setup boot "
                                    u"was cleared again."_s.arg(roleRefused));
            QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role, cleared}));
            QCOMPARE(engine.bootPuts.constLast().value("SecureErase"), QByteArray("false"));
            QVERIFY(!engine.biosSetupArmed);
            QVERIFY(notes.kept->all().isEmpty());
            return;
        }
        const QString said = u"Nothing was done: the boot could not be armed in full (%1); %2."_s;
        QCOMPARE(wordsOf(came), said.arg(roleRefused, armedBeforeWords));
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role}));
        QVERIFY(engine.biosSetupArmed);
        QCOMPARE(notes.kept->all().size(), 1);
        QCOMPARE(setupLeftOn(lookedAtTheBoot(*device, engine)), core::SetupOverrides::onAPcsCard());
        // (In words that say what to look at, as a server's card does, and what ends them: C7; as a look ends them
        // since step 6, by the boot no longer the next one, whatever BIOSSetup says: W3.)
        QCOMPARE(core::SetupOverrides::onAPcsCard(),
                 u"Its BIOS setup boot may be armed, so its next boot may land in the BIOS setup: a start into BIOS "
                 u"setup did not end. Look at the PC when it next starts. Shown until qKVM reads that its next boot no "
                 u"longer goes into the BIOS setup."_s);
    }

    // The power change refused, and the clearing refused too, or taken with the boot still armed in the settings its
    // answer gives back (030c-2-F1), or with BIOSSetup said there in a way that cannot be read (L3: not "cleared", M3):
    // said as a "maybe", the note stands, and its card says so.
    void aClearingThatFailsLeavesTheNote_data()
    {
        QTest::addColumn<bool>("refused");
        QTest::addColumn<QByteArray>("givenBack"); // what the settings its answer gives back say of BIOSSetup
        QTest::addColumn<QString>("left");
        const QString couldNot = u"it could not be cleared, so the next boot may land in the BIOS setup"_s;
        QTest::newRow("refused") << true << QByteArray() << couldNot;
        QTest::newRow("answered still armed") << false << "true"_ba << couldNot;
        QTest::newRow("answered in a way that cannot be read")
            << false << "maybe"_ba
            << u"whether it was cleared cannot be read in the engine's answer, so the next boot may land in the BIOS "
               u"setup"_s;
    }
    void aClearingThatFailsLeavesTheNote()
    {
        QFETCH(bool, refused);
        QFETCH(QByteArray, givenBack);
        QFETCH(QString, left);
        AmtByHand engine;
        engine.returns = 5;
        if (refused) {
            engine.bootClearFails = true;
        } else {
            after(engine, "RequestPowerStateChange CIM_PowerManagementService", [givenBack](AmtByHand& changed) {
                changed.sayInstead.insert("AMT_BootSettingData.BIOSSetup", givenBack);
            });
        }
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("timeout"));
        QCOMPARE(wordsOf(came), u"The BIOS setup boot may be armed and the power change did not go through (The "
                                u"machine refused the power command: invalid parameter); %1."_s.arg(left));
        QCOMPARE(changesAsked(engine), QList<int>{10});
        QCOMPARE(engine.bootPuts.size(), 2);
        QCOMPARE(engine.bootPuts.constLast().value("BIOSSetup"), QByteArray("false"));
        QCOMPARE(engine.biosSetupArmed, refused); // (taken by the stand-in, which says otherwise)
        QCOMPARE(notes.kept->all().size(), 1);
        QCOMPARE(setupLeftOn(lookedAtTheBoot(*device, engine)), core::SetupOverrides::onAPcsCard());
        QCOMPARE(notes.kept->toldAtStart({cardOf(engine)}).size(), 1);
    }

    // Step 6, M3: a look that reads BIOSSetup on, and the role in a way that cannot be read, lets no note go; one that
    // reads the role not next does.
    void aLookThatCannotReadTheRoleLetsNoNoteGo_data()
    {
        QTest::addColumn<bool>("listed");
        QTest::newRow("its IsNext no number") << true;
        QTest::newRow("not to be listed") << false;
    }
    void aLookThatCannotReadTheRoleLetsNoNoteGo()
    {
        QFETCH(bool, listed);
        AmtByHand engine;
        engine.returns = 5;
        engine.bootClearFails = true;
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        QCOMPARE(codeOf(pressed(*device)), std::string("timeout"));
        QCOMPARE(notes.kept->all().size(), 1);
        engine.roleIsNext = false; // (used up by a start that somebody else made)
        if (listed) {
            engine.sayInstead.insert("CIM_ElementSettingData.IsNext", "maybe");
        } else {
            engine.troubles.insert("Enumerate CIM_ElementSettingData", AmtByHand::Trouble{AmtByHand::Odd::Fault});
        }
        QCOMPARE(setupLeftOn(lookedAtTheBoot(*device, engine)), core::SetupOverrides::onAPcsCard());
        QVERIFY(asked(engine).contains(Request{"Enumerate", "CIM_ElementSettingData"}));
        QCOMPARE(notes.kept->all().size(), 1);
        engine.sayInstead.clear();
        engine.troubles.clear();
        QVERIFY(setupLeftOn(lookedAtTheBoot(*device, engine)).isEmpty());
        QVERIFY(notes.kept->all().isEmpty());
        QVERIFY(engine.biosSetupArmed);
    }

    // W4: CIM_ElementSettingData lists every kind of setting (each wireless or 802.1x profile and IP setting adds one),
    // more than a listing's 64 on such a PC: the boot configuration's role toward the PC is read all the same, past the
    // others to the listing's end. After a finished start a look lets the note go and a press is no "armed before";
    // where the role is the next boot's, the press says it was armed before.
    void theRoleIsReadPastManyOtherSettings()
    {
        AmtByHand engine;
        engine.otherSettings = 70;
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> first = pressed(*device, true);
        QVERIFY2(first.ok(), qPrintable(wordsOf(first)));
        QVERIFY(engine.biosSetupArmed && !engine.roleIsNext);
        QCOMPARE(notes.kept->all().size(), 1);
        QVERIFY(setupLeftOn(lookedAtTheBoot(*device, engine)).isEmpty());
        QVERIFY(notes.kept->all().isEmpty());
        QVERIFY(asked(engine).count(Request{"Pull", "CIM_ElementSettingData"}) >= 2);
        const base::Result<core::Done> again = pressed(*device, true);
        QVERIFY2(again.ok(), qPrintable(wordsOf(again)));
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role, "Role used by 10", armed, role, "Role used by 10"}));
        QVERIFY(setupLeftOn(lookedAtTheBoot(*device, engine)).isEmpty());
        engine.roleIsNext = true;
        engine.roleReturns = 2;
        const base::Result<core::Done> before = pressed(*device, true);
        QCOMPARE(codeOf(before), std::string("action_failed"));
        const QString said = u"Nothing was done: the boot could not be armed in full (%1); %2."_s;
        QCOMPARE(wordsOf(before), said.arg(roleRefused, armedBeforeWords));
    }

    // A secure erase another tool armed while the role was set: the clearing does not write over it.
    void anEraseArmedMeanwhileIsNotWrittenOver()
    {
        AmtByHand engine;
        engine.roleReturns = 2;
        engine.eraseArmedMeanwhile = true;
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("timeout"));
        QCOMPARE(wordsOf(came), u"The BIOS setup boot may be armed and the boot could not be armed in full (%1); "
                                u"another tool armed a boot option meanwhile that qKVM does not write over "
                                u"(SecureErase), so it was not cleared."_s.arg(roleRefused));
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role}));
        QVERIFY(engine.secureEraseArmed && engine.biosSetupArmed);
        QVERIFY(engine.powerChanges.isEmpty());
        QCOMPARE(notes.kept->all().size(), 1);
    }

    // amt7 L2: a secure erase another tool armed as the role was set, the role taken, or one said then in a way that
    // cannot be read: read right before the power command, which does not go. The BIOS setup boot is left armed (the
    // clearing's Put would write over the erase), and that is said; the note stands. And where that tool's Put of the
    // whole boot settings wrote BIOSSetup off with it (a real engine refuses a Put that leaves a property out): the
    // erase is named all the same, the BIOS setup boot said to read cleared, and the note goes (L2).
    void anEraseArmedBeforeThePowerCommandStopsIt_data()
    {
        QTest::addColumn<bool>("readable");
        QTest::addColumn<bool>("bootCleared");
        QTest::addColumn<QString>("said");
        const QString armedSaid = u"The power change was not sent: another tool armed a boot option that qKVM does not "
                                  u"arm (SecureErase) after this press read the boot settings. %1 Clear that option "
                                  u"first."_s;
        const QString unreadSaid = u"The power change was not sent: whether another tool armed a boot option that qKVM "
                                   u"does not arm cannot be read now (SecureErase). %1 Look at its boot settings "
                                   u"first."_s;
        const QString readsCleared =
            u"The BIOS setup boot reads cleared since this press armed it (another tool may have cleared it)."_s;
        QTest::newRow("armed") << true << false
                               << armedSaid.arg(u"The BIOS setup boot is left armed, as clearing it would write over "
                                                u"that option, so the next boot may land in the BIOS setup."_s);
        QTest::newRow("said in a way that cannot be read")
            << false << false
            << unreadSaid.arg(u"The BIOS setup boot is left armed, as clearing it could write over that option, so "
                              u"the next boot may land in the BIOS setup."_s);
        QTest::newRow("armed, the BIOS setup boot cleared with it") << true << true << armedSaid.arg(readsCleared);
        QTest::newRow("said in a way that cannot be read, the BIOS setup boot cleared with it")
            << false << true << unreadSaid.arg(readsCleared);
    }
    void anEraseArmedBeforeThePowerCommandStopsIt()
    {
        QFETCH(bool, readable);
        QFETCH(bool, bootCleared);
        QFETCH(QString, said);
        AmtByHand engine;
        if (readable) {
            engine.eraseArmedMeanwhile = true;
        }
        after(engine, "SetBootConfigRole CIM_BootService", [readable, bootCleared](AmtByHand& changed) {
            if (!readable) {
                changed.sayInstead.insert("SecureErase", "maybe");
            }
            if (bootCleared) {
                changed.biosSetupArmed = false;
            }
        });
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QCOMPARE(wordsOf(came), said);
        QVERIFY(engine.powerChanges.isEmpty());
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role}));
        QCOMPARE(engine.bootPuts.size(), 1);
        QCOMPARE(engine.biosSetupArmed, !bootCleared);
        QVERIFY(engine.secureEraseArmed == readable);
        QCOMPARE(notes.kept->all().size(), bootCleared ? 0 : 1);
    }

    // 030c-2-F2: the BIOS setup boot cleared by another tool as the role was set, read right before the power command:
    // the command does not go (it would restart the PC as usual, not into its BIOS setup), that is said, and the note
    // goes (nothing of the press is armed).
    void aBootClearedBeforeThePowerCommandStopsIt()
    {
        AmtByHand engine;
        after(engine, "SetBootConfigRole CIM_BootService", [](AmtByHand& changed) { changed.biosSetupArmed = false; });
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QCOMPARE(wordsOf(came), u"The power change was not sent: the BIOS setup boot reads cleared since this press "
                                u"armed it (another tool may have cleared it), so the PC would not have started into "
                                u"its BIOS setup."_s);
        QVERIFY(engine.powerChanges.isEmpty());
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role}));
        QCOMPARE(engine.bootPuts.size(), 1);
        QVERIFY(notes.kept->all().isEmpty());
    }

    // 3-F4 of the outside security review of 0.3.0: the BIOS setup boot this press armed, read right before the power
    // command in a way that cannot be read, or not said there at all: whether the PC would start into its BIOS setup
    // is not known, so the command does not go. The boot is cleared again, that is said, and the note goes.
    void aBootUnreadBeforeThePowerCommandStopsIt_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("said in a way that cannot be read") << 0;
        QTest::newRow("in a text not as written") << 1;
        QTest::newRow("not said") << 2;
    }
    void aBootUnreadBeforeThePowerCommandStopsIt()
    {
        QFETCH(int, how);
        AmtByHand engine;
        const QByteArray name = "AMT_BootSettingData.BIOSSetup";
        // (Only that read: from the role on until the next read of the boot settings, which is the one before the
        // power command.)
        int stage = 0;
        engine.afterEach = [&engine, &stage, how, name](const QByteArray& answered) {
            if (stage == 0 && answered == "SetBootConfigRole CIM_BootService") {
                stage = 1;
                if (how == 0) {
                    engine.sayInstead.insert(name, "maybe");
                } else if (how == 1) {
                    engine.notAsWritten.insert(name);
                } else {
                    engine.unsaid.insert(name);
                }
            } else if (stage == 1 && answered == "Get AMT_BootSettingData") {
                stage = 2;
                engine.sayInstead.clear();
                engine.notAsWritten.clear();
                engine.unsaid.clear();
            }
        };
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(stage, 2);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QCOMPARE(wordsOf(came), u"Nothing was done: the power change did not go through (it was not sent: whether the "
                                u"BIOS setup boot is still armed could not be read right before it); the BIOS setup "
                                u"boot was cleared again."_s);
        QVERIFY(engine.powerChanges.isEmpty());
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role, cleared}));
        QVERIFY(!engine.biosSetupArmed);
        QVERIFY(notes.kept->all().isEmpty());
    }

    // The power command's answer lost: it may have gone through, so the boot is left armed and said so; nothing is sent
    // again, and the note stands.
    void aPowerAnswerLostLeavesItArmed()
    {
        AmtByHand engine;
        engine.troubles.insert("RequestPowerStateChange", AmtByHand::Trouble{std::nullopt, false, true, 0});
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("timeout"));
        // (Its reason after a colon, and "Look at the PC" said once: C7.)
        QCOMPARE(wordsOf(came), u"The BIOS setup boot is armed, and the power change may or may not have gone through: "
                                u"the machine's answer to it did not come back. Look at the PC: if it did not restart, "
                                u"the next boot of any kind will land in the BIOS setup."_s);
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role, "Role used by 10"}));
        QCOMPARE(changesAsked(engine), QList<int>{10});
        QCOMPARE(notes.kept->all().size(), 1);
    }

    // T12: the power command, or the role, answered with a status other than 200 and no Fault in its body, or with what
    // is not that method's own output: it may have gone through. The power's leaves the boot armed and says so, never
    // "refused" and cleared; the role's sends no power change, and the boot is cleared again, as after a role whose
    // answer says neither yes nor no.
    void anAnswerThatSaysNeitherIsNoRefusal_data()
    {
        QTest::addColumn<QByteArray>("what");
        QTest::addColumn<int>("odd");
        QTest::newRow("the power's, a 500 without a fault")
            << "RequestPowerStateChange"_ba << int(AmtByHand::Odd::Bare500);
        QTest::newRow("the power's, another method's output")
            << "RequestPowerStateChange"_ba << int(AmtByHand::Odd::OtherOutput);
        QTest::newRow("the role's, a 500 without a fault") << "SetBootConfigRole"_ba << int(AmtByHand::Odd::Bare500);
        QTest::newRow("the role's, another method's output")
            << "SetBootConfigRole"_ba << int(AmtByHand::Odd::OtherOutput);
    }
    void anAnswerThatSaysNeitherIsNoRefusal()
    {
        QFETCH(QByteArray, what);
        QFETCH(int, odd);
        AmtByHand engine;
        engine.troubles.insert(what, AmtByHand::Trouble{AmtByHand::Odd(odd), false, false, 0});
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        if (what == "RequestPowerStateChange") {
            QCOMPARE(codeOf(came), std::string("timeout"));
            QCOMPARE(wordsOf(came),
                     u"The BIOS setup boot is armed, and the power change may or may not have gone through: the "
                     u"machine's answer to it could not be read. Look at the PC: if it did not restart, the next boot "
                     u"of any kind will land in the BIOS setup."_s);
            QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role}));
            QCOMPARE(asked(engine).count(Request{"RequestPowerStateChange", "CIM_PowerManagementService"}), 1);
            QVERIFY(engine.biosSetupArmed);
            QCOMPARE(notes.kept->all().size(), 1);
            return;
        }
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QVERIFY2(wordsOf(came).startsWith(u"Nothing was done: the boot could not be armed in full (The engine did not "
                                          u"say whether it would make the BIOS setup boot the next one)"_s),
                 qPrintable(wordsOf(came)));
        QVERIFY(engine.powerChanges.isEmpty());
        QCOMPARE(asked(engine).count(Request{"RequestPowerStateChange", "CIM_PowerManagementService"}), 0);
        QCOMPARE(engine.bootPuts.size(), 2);
        QCOMPARE(engine.bootPuts.constLast().value("BIOSSetup"), QByteArray("false"));
    }

    // A switch-on taken and not seen: the boot stays armed for the PC's next start, and that is said. (Its 3 s gone by
    // on the driver's clock as the first read after it is answered, off.)
    void aSwitchOnNotSeenSaysItStaysArmed()
    {
        AmtByHand engine;
        engine.power = 8;
        engine.drops = {2};
        Run run;
        Notes notes;
        Clock clock;
        auto device = driverOf(engine, run, clock.on(quick(notes.kept)));
        engine.afterEach = [&engine, &clock](const QByteArray& answered) {
            if (!engine.powerChanges.isEmpty() && answered == "Pull CIM_AssociatedPowerManagementService" &&
                clock.jumped == 0) {
                clock.jumped += 3000;
            }
        };
        const base::Result<core::Done> came = pressed(*device, false);
        QCOMPARE(clock.jumped, 3000);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QCOMPARE(wordsOf(came), u"The machine took the command, but the PC is still off. It was not carried out. The "
                                u"BIOS setup boot stays armed for the PC's next start."_s);
        QCOMPARE(changesAsked(engine), QList<int>{2});
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role}));
        QVERIFY(engine.biosSetupArmed);
        QCOMPARE(notes.kept->all().size(), 1);
        // (L3: taken, so its card says it may be armed until the PC has started, not that the press did not end.)
        QCOMPARE(setupLeftOn(lookedAtTheBoot(*device, engine)), core::SetupOverrides::onAPcsCard(true));
        QCOMPARE(core::SetupOverrides::onAPcsCard(true),
                 u"Its BIOS setup boot may still be armed until the PC has started, so its next boot may land in the "
                 u"BIOS setup. Look at the PC when it next starts. Shown until qKVM reads that its next boot no longer "
                 u"goes into the BIOS setup."_s);
        // L5: qKVM closed before a look reads the role used up. At its next start the card of its driver made anew says
        // neither that the press did not end nor that it was taken: it saw no press, and the note does not say.
        device.reset();
        device = driverOf(engine, run, clock.on(quick(notes.read())));
        QCOMPARE(setupLeftOn(lookedAtTheBoot(*device, engine)), noPressSeenWords);
    }

    // T10: ...and where the first read after the switch-on saw it off, and every read after that failed: it goes by the
    // last read's word, so the switch-on may have been done, never "it was not carried out"; and a start that was not
    // seen may have used the boot, so it may still be armed (R15).
    void aSwitchOnSeenOffOnceThenNotAtAllMayHaveBeenDone()
    {
        AmtByHand engine;
        engine.power = 8;
        engine.drops = {2};
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        int seenOff = 0;
        engine.afterEach = [&engine, &seenOff](const QByteArray& answered) {
            if (!engine.powerChanges.isEmpty() && answered == "Pull CIM_AssociatedPowerManagementService") {
                ++seenOff; // (the first read after the switch-on, answered: every one after it fails)
                engine.troubles.insert("CIM_AssociatedPowerManagementService",
                                       AmtByHand::Trouble{AmtByHand::Odd::Nonsense, false, false, 0});
            }
        };
        const base::Result<core::Done> came = pressed(*device, false);
        engine.afterEach = nullptr;
        QCOMPARE(seenOff, 1);
        QCOMPARE(codeOf(came), std::string("timeout"));
        QVERIFY(AmtDevice::mayHaveBeenDone(came.error()));
        QVERIFY2(wordsOf(came).contains(u"it may have been done"_s), qPrintable(wordsOf(came)));
        QVERIFY2(wordsOf(came).endsWith(u" The BIOS setup boot may still be armed for the PC's next start."_s),
                 qPrintable(wordsOf(came)));
        QCOMPARE(changesAsked(engine), QList<int>{2});
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role}));
        QCOMPARE(notes.kept->all().size(), 1);
    }

    // M4: the press's 120 s (made 6 here) hold the whole press: no read begins after them (one out is waited for), and
    // nothing is sent; what was armed is cleared again. (The answer that is out comes 7 s on, on the driver's clock.)
    void nothingMoreGoesAfterItsTime_data()
    {
        QTest::addColumn<int>("slow");
        QTest::newRow("a read before the Put") << 0;
        QTest::newRow("before the Put") << 1;
        QTest::newRow("before the power change") << 2;
    }
    void nothingMoreGoesAfterItsTime()
    {
        QFETCH(int, slow);
        AmtByHand engine;
        Run run;
        Notes notes;
        Clock clock;
        AmtDevice::Times times = quick(notes.kept);
        times.setupWithinMs = 6000;
        const auto device = driverOf(engine, run, clock.on(times));
        const QByteArray what = slow == 0   ? "Get AMT_BootCapabilities"
                                : slow == 1 ? "Get AMT_BootSettingData"
                                            : "SetBootConfigRole CIM_BootService";
        after(engine, what, [&clock](AmtByHand&) { clock.jumped += 7000; });
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(clock.jumped, 7000);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QVERIFY(engine.powerChanges.isEmpty());
        QVERIFY(notes.kept->all().isEmpty());
        if (slow < 2) {
            QCOMPARE(wordsOf(came), u"Nothing was done: the engine took more than 6 seconds."_s);
            QVERIFY(engine.bootPuts.isEmpty());
            // (Past its time, the read after the slow one is not begun.)
            QCOMPARE(asked(engine).contains(Request{"Get", "AMT_BootSettingData"}), slow == 1);
            return;
        }
        QCOMPARE(wordsOf(came), u"Nothing was done: the power change did not go through (the engine took more than 6 "
                                u"seconds); the BIOS setup boot was cleared again."_s);
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role, cleared}));
    }

    // M4: the clearing has its own time (setupClearWithinMs, made 2 s here), however the press's stands: a read of it
    // that is out is waited for, and past it nothing more of it goes; what may be left is said, and the note stands.
    // (The clearing's read is answered 3 s on, on the driver's clock.)
    void theClearingHasItsOwnTime()
    {
        AmtByHand engine;
        engine.roleReturns = 2;
        Run run;
        Notes notes;
        Clock clock;
        AmtDevice::Times times = quick(notes.kept);
        times.setupClearWithinMs = 2000;
        const auto device = driverOf(engine, run, clock.on(times));
        engine.afterEach = [&clock, refused = false](const QByteArray& answered) mutable {
            if (answered == "SetBootConfigRole CIM_BootService") {
                refused = true;
            } else if (refused && answered == "Get AMT_BootSettingData") {
                clock.jumped += 3000;
                refused = false;
            }
        };
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(clock.jumped, 3000);
        QCOMPARE(codeOf(came), std::string("timeout"));
        QCOMPARE(wordsOf(came),
                 u"The BIOS setup boot may be armed and the boot could not be armed in full (%1); it was "
                 u"not cleared within 2 seconds, so the next boot may land in the BIOS setup."_s.arg(roleRefused));
        QCOMPARE(asked(engine).count(Request{"Get", "AMT_BootSettingData"}), 2);
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role}));
        QVERIFY(engine.biosSetupArmed && engine.powerChanges.isEmpty());
        QCOMPARE(notes.kept->all().size(), 1);
    }

    // V1: which PC answers is not asked again after the press's time either, where the answer of a read, or the
    // refusal of a change, came under another nonce only after it (made 3 s here): nothing more is asked or sent. (It
    // comes 4 s on, on the driver's clock: the refusal held until the clock is moved on.)
    void noQuestionOfWhichPcBeginsAfterItsTime_data()
    {
        QTest::addColumn<bool>("inAChange");
        QTest::newRow("in a read") << false;
        QTest::newRow("in a change") << true;
    }
    void noQuestionOfWhichPcBeginsAfterItsTime()
    {
        QFETCH(bool, inAChange);
        AmtByHand engine;
        Run run;
        Notes notes;
        Clock clock;
        AmtDevice::Times times = quick(notes.kept);
        times.setupWithinMs = 3000;
        const auto device = driverOf(engine, run, clock.on(times));
        base::Result<core::Done> came = base::Error{"test", "not pressed"};
        if (inAChange) {
            // (The Put is refused for its nonce, late: a 401 of a change, held until the clock is moved on.)
            after(engine, "Get AMT_BootSettingData", [](AmtByHand& changed) {
                changed.staleOnce = true;
                changed.troubles.insert("challenge", AmtByHand::Trouble{.stalls = true});
            });
            const Came press = pressing(*device);
            QVERIFY(QTest::qWaitFor([&engine] { return engine.stalesSent > 0; }, 15'000));
            clock.jumped += 4000;
            engine.letGo();
            came = waitedFor(press);
        } else {
            // (The capability is answered late, under a nonce of its own.)
            engine.afterEach = [&engine, &clock, read = false](const QByteArray& answered) mutable {
                if (!read && answered == "Pull CIM_AssociatedPowerManagementService") {
                    read = true;
                    engine.staleOnce = true;
                } else if (read && answered == "Get AMT_BootCapabilities" && clock.jumped == 0) {
                    clock.jumped += 4000;
                }
            };
            came = pressed(*device);
        }
        QCOMPARE(clock.jumped, 4000);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QCOMPARE(wordsOf(came), u"Nothing was done: the engine took more than 3 seconds."_s);
        QVERIFY(engine.stalesSent > 0);
        QCOMPARE(asked(engine).count(Request{"Enumerate", "CIM_ComputerSystemPackage"}), 1);
        QVERIFY(engine.bootPuts.isEmpty() && engine.bootSteps.isEmpty() && engine.powerChanges.isEmpty());
        QVERIFY(notes.kept->all().isEmpty());
    }

    // 030c-2-F6: a press whose turn comes after its time (behind another press's, held here past it) asks nothing, not
    // which PC answers either: it ends at its turn, in the words of a press past its time.
    void aPressWhoseTurnComesAfterItsTimeAsksNothing()
    {
        AmtByHand engine;
        Run run;
        Notes notes;
        Clock clock;
        AmtDevice::Times times = quick(notes.kept);
        times.setupWithinMs = 3000;
        const auto device = driverOf(engine, run, clock.on(times));
        engine.troubles.insert("*", AmtByHand::Trouble{.stalls = true});
        const Came first = pressing(*device);
        QVERIFY(QTest::qWaitFor([&engine] { return !engine.requests.isEmpty(); }, 15'000));
        const Came second = pressing(*device);
        clock.jumped += 4000;
        engine.letGo();
        for (const Came& came : {first, second}) {
            const base::Result<core::Done> said = waitedFor(came);
            QCOMPARE(codeOf(said), std::string("action_failed"));
            QCOMPARE(wordsOf(said), u"Nothing was done: the engine took more than 3 seconds."_s);
        }
        QCOMPARE(asked(engine).count(Request{"Enumerate", "CIM_ComputerSystemPackage"}), 1);
        QVERIFY(engine.bootPuts.isEmpty() && engine.bootSteps.isEmpty() && engine.powerChanges.isEmpty());
        QVERIFY(notes.kept->all().isEmpty());
    }

    // A note that cannot be written: nothing is sent (C6).
    void aNoteThatCannotBeWrittenSendsNothing()
    {
        AmtByHand engine;
        Run run;
        const QTemporaryDir folder;
        const auto notes = std::make_shared<core::SetupOverrides>(folder.filePath(u"gone/setup-overrides.json"_s));
        const auto device = driverOf(engine, run, quick(notes));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("storage"));
        QVERIFY(engine.bootPuts.isEmpty() && engine.bootSteps.isEmpty() && engine.powerChanges.isEmpty());
        QCOMPARE(notes->pressesUnderWay(), qsizetype{0});
    }

    // L5: an answer lost, or an armed-before boot at the power step, said as the web says it: only a role may have made
    // a boot armed before the next one; a Put whose answer was lost may still be made, so its note stands until a look
    // after its doubt reads the boot off, even where the clearing read it off.
    void aLostAnswerIsSaidAsTheWebSaysIt_data()
    {
        QTest::addColumn<int>("step");
        QTest::addColumn<bool>("before");
        QTest::addColumn<QByteArray>("code");
        QTest::addColumn<QString>("left");
        const QString clearedAgain = u"; the BIOS setup boot was cleared again."_s;
        const QString beforeWords = u"; "_s + armedBeforeWords + u"."_s;
        const QString maybeNext = u"; the BIOS setup boot was armed already before this press, which may have made it "
                                  u"the next boot; it is left so, and the next boot may land in the BIOS setup."_s;
        QTest::newRow("the Put's, not armed before") << 0 << false << "action_failed"_ba << clearedAgain;
        QTest::newRow("the Put's, armed before") << 0 << true << "action_failed"_ba << beforeWords;
        QTest::newRow("the role's, armed before") << 1 << true << "timeout"_ba << maybeNext;
        QTest::newRow("the power's refused, armed before")
            << 2 << true << "action_failed"_ba
            << u"; the BIOS setup boot was armed already before this press, which made it the next boot; it is left "
               u"so, and the next boot will land in the BIOS setup."_s;
    }
    void aLostAnswerIsSaidAsTheWebSaysIt()
    {
        QFETCH(int, step);
        QFETCH(bool, before);
        QFETCH(QByteArray, code);
        QFETCH(QString, left);
        AmtByHand engine;
        engine.biosSetupArmed = before;
        engine.roleIsNext = before;
        const AmtByHand::Trouble lost{std::nullopt, false, true, 0};
        if (step == 0) {
            // (The Put taken, its answer lost; the clearing's Put answered.)
            engine.troubles.insert("Put AMT_BootSettingData", lost);
            after(engine, "Put AMT_BootSettingData",
                  [](AmtByHand& changed) { changed.troubles.remove("Put AMT_BootSettingData"); });
        } else if (step == 1) {
            engine.troubles.insert("SetBootConfigRole", lost);
        } else {
            engine.returns = 5;
        }
        Run run;
        Notes notes;
        AmtDevice::Times times = quick(notes.kept);
        times.setupLateMs = 60'000;
        const auto device = driverOf(engine, run, times);
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(QByteArray::fromStdString(codeOf(came)), code);
        const QString said = step == 2 ? u"The power change did not go through (The machine refused the power command: "
                                         u"invalid parameter)"_s
                             : step == 1 ? u"The BIOS setup boot could not be armed in full ("_s
                                         : u"Nothing was done: the boot could not be armed in full ("_s;
        QVERIFY2(wordsOf(came).startsWith(said) && wordsOf(came).endsWith(left), qPrintable(wordsOf(came)));
        QCOMPARE(engine.bootPuts.size(), step == 0 && !before ? 2 : 1);
        QCOMPARE(changesAsked(engine), step == 2 ? QList<int>{10} : QList<int>{});
        QVERIFY(engine.biosSetupArmed || (step == 0 && !before));
        // Its note: a change of the press's still able to come (an answer lost), it stands until a look reads the boot
        // off after that, even where the clearing read it off; else the first look that reads it off lets it go.
        QCOMPARE(notes.kept->all().size(), 1);
        engine.biosSetupArmed = false;
        QCOMPARE(setupLeftOn(lookedAtTheBoot(*device, engine)),
                 step == 2 ? QString() : core::SetupOverrides::onAPcsCard());
        QCOMPARE(notes.kept->all().size(), step == 2 ? 0 : 1);
        if (step == 2) {
            return;
        }
        notes.steadyMs += 61'000;
        QVERIFY(setupLeftOn(lookedAtTheBoot(*device, engine)).isEmpty());
        QVERIFY(notes.kept->all().isEmpty());
    }

    // L5: a note that stood before a press that armed nothing stands as it stood (its doubt as it was), and one that
    // cannot be noted because 256 are kept already sends nothing.
    void anEarlierNoteStandsAsItWasAfterAPressThatArmedNothing()
    {
        AmtByHand engine;
        engine.troubles.insert("Put AMT_BootSettingData", AmtByHand::Trouble{AmtByHand::Odd::Fault});
        Run run;
        Notes notes;
        const QDateTime until = QDateTime::currentDateTimeUtc().addSecs(30);
        QVERIFY(notes.kept->mayBeSet(QUrl(engine.address()), numberOf(engine.guid), until).written);
        const auto device = driverOf(engine, run, quick(notes.kept));
        QCOMPARE(codeOf(pressed(*device)), std::string("action_failed"));
        QCOMPARE(asked(engine).count(Request{"Put", "AMT_BootSettingData"}), 1);
        QCOMPARE(notes.kept->all().size(), 1);
        QVERIFY(qAbs(notes.kept->all().constFirst().doubtUntil.msecsTo(until)) < 1000);
    }
    void aFullListOfNotesSendsNothing()
    {
        AmtByHand engine;
        Run run;
        const auto full = std::make_shared<core::SetupOverrides>();
        for (qsizetype at = 0; at < core::SetupOverrides::mostKept; ++at) {
            static_cast<void>(full->mayBeSet(QUrl(u"https://10.0.%1.%2"_s.arg(at / 200).arg(at % 200 + 1)),
                                             u"amt:%1"_s.arg(at, 32, 10, QChar(u'0')),
                                             QDateTime::currentDateTimeUtc().addSecs(300)));
        }
        QCOMPARE(full->all().size(), core::SetupOverrides::mostKept);
        const auto device = driverOf(engine, run, quick(full));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("too_many"));
        QVERIFY(engine.bootPuts.isEmpty() && engine.bootSteps.isEmpty() && engine.powerChanges.isEmpty());
        QCOMPARE(full->all().size(), core::SetupOverrides::mostKept);
        QVERIFY(!full->standing(QUrl(engine.address()), numberOf(engine.guid)));
    }

    // L5: a boot option that destroys data said in a way that cannot be read by the time of the clearing (another
    // tool's, as the role was set): not written over.
    void anEraseThatCannotBeReadAtTheClearingIsNotWrittenOver()
    {
        AmtByHand engine;
        engine.roleReturns = 2;
        after(engine, "SetBootConfigRole CIM_BootService",
              [](AmtByHand& changed) { changed.sayInstead.insert("SecureErase", "maybe"); });
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QCOMPARE(codeOf(came), std::string("timeout"));
        QCOMPARE(wordsOf(came), u"The BIOS setup boot may be armed and the boot could not be armed in full (%1); "
                                u"whether another tool armed a boot option meanwhile that qKVM does not write over "
                                u"cannot be read (SecureErase), so it was not cleared."_s.arg(roleRefused));
        QCOMPARE(engine.bootPuts.size(), 1);
        QVERIFY(engine.biosSetupArmed);
        QCOMPARE(notes.kept->all().size(), 1);
    }

    // --- Which PC answers, through the press (M2, M3) ---------------------------------------------------------------

    // M2: which PC answers is asked again at most three times for each change on its own (the Put, the role, the power
    // command), as the web counts it: an engine whose nonces last three uses, or whose every change is refused twice
    // for its nonce, is started into its setup, each change once; one with a new nonce at every call is sent nothing.
    void whichPcIsAskedAgainForEachChange_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("nonces of three uses") << 0;
        QTest::newRow("each change refused twice") << 1;
        QTest::newRow("a new nonce at every call") << 2;
    }
    void whichPcIsAskedAgainForEachChange()
    {
        QFETCH(int, how);
        AmtByHand engine;
        if (how == 0) {
            engine.nonceUses = 3;
        } else if (how == 2) {
            engine.nonceUses = 1;
        } else {
            // After the read the Put goes by, the Put and the role: the next change is refused for its nonce, and once
            // more after which PC answers is asked again. (Its read right before the power command, after the Put, is
            // asked again as every bound read is.)
            auto more = std::make_shared<int>(0);
            engine.afterEach = [&engine, more](const QByteArray& what) {
                if ((what == "Get AMT_BootSettingData" && engine.bootPuts.isEmpty()) ||
                    what == "Put AMT_BootSettingData" || what == "SetBootConfigRole CIM_BootService") {
                    engine.staleOnce = true;
                    *more = 1;
                } else if (what == "Pull CIM_ComputerSystemPackage" && *more > 0) {
                    --*more;
                    engine.staleOnce = true;
                }
            };
        }
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        QVERIFY(engine.stalesSent > 0);
        if (how == 2) {
            QCOMPARE(codeOf(came), std::string("action_failed"));
            QCOMPARE(wordsOf(came), u"Nothing was sent: the engine at this address handed out new nonces while it was "
                                    u"asked which PC it is. Try again."_s);
            QVERIFY(engine.bootPuts.isEmpty() && engine.bootSteps.isEmpty() && engine.powerChanges.isEmpty());
            QVERIFY(notes.kept->all().isEmpty());
            return;
        }
        QVERIFY2(came.ok(), qPrintable(wordsOf(came)));
        QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role, "Role used by 10"}));
        QCOMPARE(changesAsked(engine), QList<int>{10});
        QVERIFY(engine.stalesSent >= (how == 1 ? 6 : 3));
    }

    // M3: another PC that takes the address at any point of the press is sent nothing (in another realm, or in the
    // same: nothing but the nonce tells it), and nothing read of it is taken; a nonce run out there (the same PC) is
    // asked again, and the press goes on. Before the Put: nothing read after which PC answers is taken, nor is the
    // capability or the boot settings read. After the Put, or the role: nothing more goes, the clearing sends nothing
    // to the other, and the note stands. In the clearing: its read of the other is not taken for this PC's.
    void anotherPcIsSentNothingThroughThePress_data()
    {
        QTest::addColumn<QByteArray>("at");
        QTest::addColumn<int>("change"); // another PC in another realm, in the same; the same PC's nonce run out
        const QList<QByteArray> points{"Pull CIM_ComputerSystemPackage", "Put AMT_BootSettingData",
                                       "SetBootConfigRole CIM_BootService", "clearing"};
        const QStringList names{u"before the Put"_s, u"after the Put"_s, u"after the role"_s, u"in the clearing"_s};
        const QStringList changes{u"another realm"_s, u"the same realm"_s, u"a nonce run out"_s};
        for (qsizetype at = 0; at < points.size(); ++at) {
            for (int change = 0; change < 3; ++change) {
                QTest::addRow("%s, %s", qPrintable(names.at(at)), qPrintable(changes.at(change)))
                    << points.at(at) << change;
            }
        }
    }
    void anotherPcIsSentNothingThroughThePress()
    {
        QFETCH(QByteArray, at);
        QFETCH(int, change);
        AmtByHand engine;
        const bool clearing = at == "clearing";
        if (clearing) {
            engine.roleReturns = 2; // (refused: cleared again)
        }
        after(engine, clearing ? "SetBootConfigRole CIM_BootService"_ba : at, [change](AmtByHand& changed) {
            if (change == 2) {
                changed.staleOnce = true;
            } else {
                anotherPcIn(changed, change == 1);
            }
        });
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        const base::Result<core::Done> came = pressed(*device);
        const QList<Request> all = asked(engine);
        if (change == 2) {
            // The same PC: asked again, and on.
            if (clearing) {
                QCOMPARE(codeOf(came), std::string("action_failed"));
                QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role, cleared}));
                QVERIFY(notes.kept->all().isEmpty());
            } else {
                QVERIFY2(came.ok(), qPrintable(wordsOf(came)));
                QCOMPARE(engine.bootSteps, (QList<QByteArray>{armed, role, "Role used by 10"}));
            }
            return;
        }
        QCOMPARE(engine.leasesTaken, 1);
        QVERIFY(engine.powerChanges.isEmpty());
        if (at == "Pull CIM_ComputerSystemPackage") {
            QCOMPARE(codeOf(came), std::string("another_machine"));
            QCOMPARE(wordsOf(came), AmtDevice::anotherPc());
            QVERIFY(!all.contains(Request{"Get", "AMT_BootCapabilities"}));
            QVERIFY(!all.contains(Request{"Get", "AMT_BootSettingData"}));
            QVERIFY(engine.bootPuts.isEmpty() && engine.bootSteps.isEmpty());
            QVERIFY(notes.kept->all().isEmpty());
            return;
        }
        QCOMPARE(codeOf(came), std::string("timeout"));
        const QString what = at == "SetBootConfigRole CIM_BootService" ? u"the power change did not go through"_s
                                                                       : u"the boot could not be armed in full"_s;
        QCOMPARE(wordsOf(came),
                 u"The BIOS setup boot may be armed and %1 (%2); it could not be cleared, so the next boot "
                 u"may land in the BIOS setup."_s.arg(what, clearing ? roleRefused : AmtDevice::anotherPc()));
        QCOMPARE(engine.bootPuts.size(), 1);
        QCOMPARE(engine.bootSteps,
                 at == "Put AMT_BootSettingData" ? QList<QByteArray>{armed} : (QList<QByteArray>{armed, role}));
        QCOMPARE(notes.kept->all().size(), 1);
    }

    // M3: a look while another PC answers at the address does not let the note go, though that PC's boot reads off;
    // once this PC answers again and reads it off, it does.
    void aLookAtAnotherPcLetsNoNoteGo_data()
    {
        QTest::addColumn<bool>("sameRealm");
        QTest::newRow("another realm") << false;
        QTest::newRow("the same realm") << true;
    }
    void aLookAtAnotherPcLetsNoNoteGo()
    {
        QFETCH(bool, sameRealm);
        AmtByHand engine;
        engine.returns = 5;
        engine.bootClearFails = true;
        Run run;
        Notes notes;
        const auto device = driverOf(engine, run, quick(notes.kept));
        QCOMPARE(lookedAt(*device).state, u"online"_s); // (what the PC is read: the next looks read none of it)
        QCOMPARE(codeOf(pressed(*device)), std::string("timeout"));
        QCOMPARE(notes.kept->all().size(), 1);
        const QByteArray guid = engine.guid;
        const QByteArray realm = engine.realm;
        anotherPcIn(engine, sameRealm);
        notes.steadyMs += 600'000;
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.errorCode, u"another_machine"_s);
        QCOMPARE(notes.kept->all().size(), 1);
        // This PC back, its boot read off: let go of.
        engine.takeTheAddress(AmtByHand::Lease{1, guid, realm});
        engine.biosSetupArmed = false;
        QVERIFY(setupLeftOn(lookedAtTheBoot(*device, engine)).isEmpty());
        QVERIFY(notes.kept->all().isEmpty());
    }

    // L1, V2: whether the engine offers a start into BIOS setup is a detail of a look: an answer to it that does not
    // come fails no look, keeps what was known, and is asked again with the rest, every ten minutes (not at each look,
    // which would wait for it each time).
    void anOfferThatDoesNotComeKeepsWhatWasKnown_data()
    {
        QTest::addColumn<bool>("first");
        QTest::newRow("at the first look") << true;
        QTest::newRow("at a later look") << false;
    }
    void anOfferThatDoesNotComeKeepsWhatWasKnown()
    {
        QFETCH(bool, first);
        AmtByHand engine;
        Run run;
        Notes notes;
        AmtDevice::Times times = quick(notes.kept);
        if (!first) {
            times.aboutMs = 0; // (read at every look)
        }
        const auto device = driverOf(engine, run, times);
        const auto offers = [](const core::Status& said) {
            return said.capabilities.value_or(QStringList()).contains(u"bios_setup"_s);
        };
        const auto offersAsked = [&engine] { return asked(engine).count(Request{"Get", "AMT_BootCapabilities"}); };
        if (!first) {
            QVERIFY(offers(lookedAt(*device)));
        }
        engine.troubles.insert("Get AMT_BootCapabilities", AmtByHand::Trouble{std::nullopt, false, true, 0});
        const qsizetype before = offersAsked();
        core::Status said = lookedAt(*device);
        QVERIFY(offersAsked() > before);
        QCOMPARE(said.state, u"online"_s);
        QCOMPARE(offers(said), !first);
        engine.troubles.remove("Get AMT_BootCapabilities");
        const qsizetype since = offersAsked();
        said = lookedAt(*device);
        QCOMPARE(said.state, u"online"_s);
        // (Within its ten minutes, not asked again: what was known, nothing at the first look, stays until then.)
        QCOMPARE(offersAsked() > since, !first);
        QCOMPARE(offers(said), !first);
    }

    // --- Its note beside the settings (M8) ------------------------------------------------------------------------

    // The program ends between the Put and the power change: its note stands in the file, and the next start tells of
    // it; the card of a driver made anew says it (in words that say nothing of a press it did not see: L5), until a
    // look reads the boot off after the note's doubt (not before, and not while it reads on).
    void aQuitMidwayLeavesTheNoteUntilALookReadsItOff()
    {
        AmtByHand engine;
        engine.troubles.insert("SetBootConfigRole", AmtByHand::Trouble{std::nullopt, true, false, 0});
        Run run;
        Notes notes;
        AmtDevice::Times times = quick(notes.kept);
        times.setupLateMs = 60'000;
        auto device = driverOf(engine, run, times);
        const Came came = pressing(*device);
        QTRY_COMPARE_WITH_TIMEOUT(engine.bootSteps, (QList<QByteArray>{armed, role}), 15'000);
        QCOMPARE(notes.kept->pressesUnderWay(), qsizetype{1});
        device.reset(); // (the program ends, or its card is changed)
        QVERIFY(!came->has_value());
        QCOMPARE(notes.kept->pressesUnderWay(), qsizetype{0});
        engine.letGo();
        // The next start (its doubt, of the role whose answer did not come, runs on there for what is left of its
        // 60 s, on the clock the test moves on).
        const auto next = notes.read();
        QCOMPARE(next->all().size(), 1);
        QCOMPARE(next->toldAtStart({cardOf(engine)}),
                 QStringList{u"Desk 7: its BIOS setup boot may still be armed from a start into BIOS setup, so the "
                             u"PC's next boot may land in the BIOS setup. Look at the PC when it next starts. Its "
                             u"card says so until qKVM reads that its next boot no longer goes into the BIOS "
                             u"setup."_s});
        times.overrides = next;
        device = driverOf(engine, run, times);
        QVERIFY(engine.biosSetupArmed);
        QCOMPARE(setupLeftOn(lookedAtTheBoot(*device, engine)), noPressSeenWords);
        // Read off within the doubt: a change of the press may still come, and it stands.
        engine.biosSetupArmed = false;
        QCOMPARE(setupLeftOn(lookedAtTheBoot(*device, engine)), noPressSeenWords);
        QCOMPARE(next->all().size(), 1);
        // Read on after it: it stands.
        engine.biosSetupArmed = true;
        notes.steadyMs += 61'000;
        QCOMPARE(setupLeftOn(lookedAtTheBoot(*device, engine)), noPressSeenWords);
        QCOMPARE(next->all().size(), 1);
        // Read off after it: let go of, and written so.
        engine.biosSetupArmed = false;
        QVERIFY(setupLeftOn(lookedAtTheBoot(*device, engine)).isEmpty());
        QVERIFY(next->all().isEmpty());
        QVERIFY(core::SetupOverrides(notes.file).all().isEmpty());
        QVERIFY(engine.powerChanges.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestAmtSetup)
#include "test_amt_setup.moc"
