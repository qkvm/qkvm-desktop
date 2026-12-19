#include <qkvm/core/amt_device.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

#include <QDateTime>
#include <QStringList>

#include <qkvm/core/amt_answers.h>
#include <qkvm/core/setup_overrides.h>

#include "amt_inside.h"

using namespace Qt::StringLiterals;

// Start into BIOS setup on a PC with Intel AMT of this PC's own wall (docs/amt-design.md, section 1 and step 7; the
// web's amt.py `_boot_into_setup`, `_clear_bios_setup`, `_bound_read`), as redfish_setup.cpp does it for a server's
// board, with the web's calls in the web's order: which PC answers, its power read under that nonce, whether its engine
// offers it (AMT_BootCapabilities), its boot settings (AMT_BootSettingData); then a Put of those with the BIOS setup
// boot armed and every other option at its safe value, the role that makes them the next boot's, once
// (SetBootConfigRole), and the PC switched on where it is off or reset where it is on. Every read that decides what is
// sent is taken under the nonce under which the engine said it is this card's PC, and every change is signed under it
// (AmtAsker::command), the press holding the engine's questions from the first to its power command's answer (M7).
//
// Nothing goes where a boot option that destroys data or resets the machine is armed by another tool, nor where one of
// them, or the BIOS setup boot itself, is said in a way that cannot be read (M3). A press begins no read, asks no more
// which PC answers, and sends no change after setupWithinMs from its start (one already out is waited for, never cut).
// Where a change fails after the boot may be armed, it is cleared again, under the same binding and within
// setupClearWithinMs of its own, unless it was armed before the press (left as it was) or another tool armed such an
// option meanwhile (not written over), and the press says what is left. A command that went out is never sent again,
// and its answer is waited for. Which PC answers is asked again at most three times for each change (the web's
// _request), and for each bound read.
//
// And a note beside the settings (SetupOverrides, section 9, item 3, M8): written before the Put goes (a press whose
// note cannot be written sends nothing), kept until a look of the card or the clearing reads that the BIOS setup boot
// is not the next boot's (BIOSSetup off, or the boot configuration's role not next) with nothing of the press still on
// its way, and told on the card and at the next start until then. A driver let go of mid-way (the program's end, the
// card changed) logs it, and leaves the note to say it.
//
// BIOSSetup alone does not say the boot is armed: a real engine leaves it true after the boot that used the role (step
// 6). Whether the BIOS setup boot is still the next boot's is the role's to say (roleIn), read only where BIOSSetup is
// on; "armed before" is said, and a note ends, only from that.
namespace qkvm::core {

namespace {

using Fields = amt::Fields;
namespace inside = amt_inside;

// The power changes a start into BIOS setup sends (Intel's class reference, as amt_device.cpp's): on, a reset, and a
// power cycle where no reset is offered.
constexpr int on = 2;
constexpr int cycle = 5;
constexpr int reset = 10;
// What a method answered that says it was done, or begun.
constexpr qint64 started = 4096;

// What a flag of the boot settings says (the web's bool_of): on, off, not said at all, or said in a way that cannot be
// read: as no boolean, twice, as a record, not as written (cut short, or cleaned of signs that cannot be shown), or in
// an instance too long to be read whole, where it may be said again among what was not read (M3, L10, 3-F6 of the
// outside security review of 0.3.0). Unreadable is not "not set".
enum class Flag { Off, On, Unsaid, Unreadable };

Flag flagOf(const Fields& fields, const QString& name)
{
    const QStringList said = fields.texts.value(name);
    if (said.isEmpty() && !fields.records.contains(name)) {
        return fields.whole ? Flag::Unsaid : Flag::Unreadable;
    }
    if (said.size() != 1 || fields.records.contains(name) || fields.altered.contains(name) || !fields.whole) {
        return Flag::Unreadable;
    }
    const QString text = said.first().trimmed().toLower();
    if (text == u"true"_s || text == u"1"_s) {
        return Flag::On;
    }
    return text == u"false"_s || text == u"0"_s ? Flag::Off : Flag::Unreadable;
}

// Where the role of the boot configuration is said (DSP1012).
constexpr char elementSettings[] = "http://schemas.dmtf.org/wbem/wscim/1/cim-schema/2/CIM_ElementSettingData";

// What the boot configuration's role toward the PC says of the next boot (its IsNext): next (1; or 3, next for single
// use, as SetBootConfigRole's Role 1 makes it), not next (2), or what cannot be read: no such instance or more than
// one, a listing that may have been cut short, an IsNext of another value or none. Never "not next" for that (M3).
enum class Role { Next, NotNext, Unreadable };

// Whether an instance is the boot configuration's role toward the PC: the only ones its listing keeps
// (listTheBootRole), as every kind of setting is listed there, more than 64 on a PC with many wireless or 802.1x
// profiles (W4).
bool isTheBootRole(const Fields& one)
{
    const auto toward = [&one](const QString& name, const QString& of) {
        return one.refersTo.value(name) == QStringList{of};
    };
    return toward(u"SettingData"_s, u"CIM_BootConfigSetting"_s) && toward(u"ManagedElement"_s, u"CIM_ComputerSystem"_s);
}

Role roleIn(const QList<Fields>& listed)
{
    if (listed.size() >= amt::mostItems) {
        return Role::Unreadable; // (perhaps cut short there: AmtDevice::pull)
    }
    int found = 0;
    std::optional<qint64> next;
    for (const Fields& one : listed) {
        if (isTheBootRole(one)) {
            ++found;
            next = inside::wholeOf(one, u"IsNext"_s, 0, 65535);
        }
    }
    if (found != 1 || !next) {
        return Role::Unreadable;
    }
    return *next == 1 || *next == 3 ? Role::Next : *next == 2 ? Role::NotNext : Role::Unreadable;
}

// The destructive options of `settings` that are armed, and those said in a way that cannot be read.
std::pair<QStringList, QStringList> destructiveIn(const Fields& settings)
{
    QStringList armed;
    QStringList unreadable;
    for (const QString& name : amt::destructiveBootOptions()) {
        const Flag flag = flagOf(settings, name);
        if (flag == Flag::On) {
            armed.append(name);
        } else if (flag == Flag::Unreadable) {
            unreadable.append(name);
        }
    }
    return {armed, unreadable};
}

// The web's words of what is left (ARMED_BEFORE, SHOWS_NOT_ARMED and the rest).
QString armedBefore()
{
    return u"the BIOS setup boot was armed already before this press, and is left armed as it was, so the next boot "
           u"may land in the BIOS setup"_s;
}
QString showsNotArmed()
{
    return u"the BIOS setup boot shows not armed"_s;
}
QString couldNotClear()
{
    return u"it could not be cleared, so the next boot may land in the BIOS setup"_s;
}
// ...where the clearing could not, or had no time left (setupClearWithinMs) to begin its read or its change.
QString notClearedFor(const base::Error& why, int withinMs)
{
    if (why.code != "stopped") {
        return couldNotClear();
    }
    return u"it was not cleared within %1 seconds, so the next boot may land in the BIOS setup"_s.arg(withinMs / 1000);
}
// A read, or which PC answers asked again, not begun after its time (Setup::sendBy).
base::Error notAskedInTime()
{
    return base::Error{"stopped", "Not asked: the press's time ran out"};
}

// What a press that armed nothing says where the BIOS setup boot was armed before it: that it is armed still.
base::Error armedBeforeSaid(const base::Error& why, bool before)
{
    if (!before || why.code == "another_machine") {
        return why;
    }
    QString said = QString::fromStdString(why.message);
    while (said.endsWith(u'.')) {
        said.chop(1);
    }
    return {why.code, u"%1; %2."_s.arg(said, armedBefore()).toStdString()};
}

// A fault that says nothing of what was asked: a status other than 200 without a Fault element (T12). A change so
// answered may have been made.
bool saysNeither(const amt::Soap& answer)
{
    return answer.isFault && !answer.faultElement;
}

QString faultWords(const amt::Soap& fault)
{
    return QString::fromStdString(amt::faultSaid(fault).message);
}

// What the boot settings an answer gives back (a Put's) say of BIOSSetup: on, where a clearing so answered was taken
// and did not clear it (030c-2-F1); unreadable, where it is not known to have cleared it (M3, L3). An answer that gives
// none back says nothing of it (Unsaid).
Flag givenBack(const amt::Soap& answer)
{
    const amt::Node* const given =
        answer.body.child(inside::localOf(amt::bootSettings), QLatin1StringView(amt::bootSettings));
    return given != nullptr ? flagOf(inside::fieldsOf(*given), u"BIOSSetup"_s) : Flag::Unsaid;
}

// ...and what is said of it where they say it in a way that cannot be read: never "cleared" (M3, L3).
QString clearedUnread()
{
    return u"whether it was cleared cannot be read in the engine's answer, so the next boot may land in the BIOS "
           u"setup"_s;
}

} // namespace

struct AmtDevice::Setup {
    std::function<void(base::Result<Done>)> done;
    std::optional<bool> askedOn;
    qint64 restartBy = 0; // nothing of the press is read or sent after this (setupWithinMs from the press)
    qint64 sendBy = 0;    // ...and nothing at all: restartBy, then the clearing's own (setupClearWithinMs from it)
    bool holdsTurn = false;
    int state = 0;            // the power change it sends
    Fields settings;          // the boot settings, as read before anything was sent
    bool armedBefore = false; // the BIOS setup boot was armed before the press
    enum class Step { Arm, Role, Power } step = Step::Arm;
    int reasked = 0;      // which PC answers asked again for this step's change (the web's MOST_ASKED)
    bool refused = false; // this step's change went out, and was refused with a fresh challenge
    // Its Put went out and was not refused: the boot may be armed by this press.
    bool mayBeArmed = false;
    bool changeOut = false; // a change of it is out, its answer not come
    // A change of it whose answer did not come may still be made until then.
    qint64 lateUntil = 0;
    // The clearing cleared it, or read it off.
    bool seenOff = false;
    // Its note beside the settings: written, what stood before it, and the press held under way there.
    bool noted = false;
    std::optional<SetupOverrides::Earlier> before;
    std::shared_ptr<void> underWay;
    bool over = false;
};

// --- the press -----------------------------------------------------------------------------------------------

void AmtDevice::startIntoSetup(std::optional<bool> askedOn, std::function<void(base::Result<Done>)> done)
{
    auto setup = std::make_shared<Setup>();
    setup->done = std::move(done);
    setup->askedOn = askedOn;
    setup->restartBy = now() + m_times.setupWithinMs;
    setup->sendBy = setup->restartBy;
    m_setups.append(setup);
    // Which PC answers, asked afresh right before; its power and what its engine offers, read under that nonce.
    takeTurn(true, [this, setup] {
        setup->holdsTurn = true;
        if (now() >= setup->sendBy) {
            // Its turn came after its time (behind another's): nothing is asked, not which PC answers either
            // (030c-2-F6).
            setupEnds(setup, setupUnsent(notAskedInTime()));
            return;
        }
        whichPc(true, [this, setup](std::optional<base::Error> why) {
            if (why) {
                setupEnds(setup, nothingSent(*why));
                return;
            }
            boundRead(
                [this](std::function<void(Listed)> then) { listOf(amt::powerState, std::move(then)); },
                [this, setup](const Listed& listed) {
                    const base::Result<Power> power =
                        listed ? powerOf(listed.value()) : base::Result<Power>(listed.error());
                    if (!power) {
                        setupEnds(setup, setupUnsent(power.error()));
                        return;
                    }
                    sawPower(power.value().state);
                    boundRead(
                        [this](std::function<void(Listed)> then) { getOne(amt::bootCapabilities, std::move(then)); },
                        [this, setup, read = power.value()](const Listed& offered) {
                            if (!offered) {
                                setupEnds(setup, setupUnsent(offered.error()));
                                return;
                            }
                            setupDecides(setup, read, offered.value().value(0));
                        },
                        setup);
                },
                setup);
        });
    });
}

base::Error AmtDevice::setupUnsent(const base::Error& why) const
{
    // (The web's words for a press past its SETUP_WITHIN before anything was sent.)
    if (why.code == "stopped") {
        return {"action_failed",
                u"Nothing was done: the engine took more than %1 seconds."_s.arg(m_times.setupWithinMs / 1000)
                    .toStdString()};
    }
    return nothingSent(why);
}

void AmtDevice::setupDecides(const std::shared_ptr<Setup>& setup, const Power& power, const Fields& offered)
{
    if (flagOf(offered, u"BIOSSetup"_s) != Flag::On) {
        setupEnds(setup, base::Error{"invalid", "This PC's Intel AMT does not offer starting into its BIOS setup"});
        return;
    }
    const int state = power.state;
    const bool isRunning = inside::running(state);
    if (!isRunning && !inside::notRunning(state)) {
        // Between states (restarting, being cycled, shutting down), or a state that says nothing: neither "switch on"
        // nor "reset" is sure to be right.
        setupEnds(setup, inside::betweenStates(state));
        return;
    }
    // Held to the power its question was asked in (Action::askedOn), as read here, right before anything is sent: a PC
    // switched on since a question that said it would be switched on is not reset, nor is one that went off since a
    // question that said it restarts switched on. Asked again, the question says what is done now (as a server's).
    if (setup->askedOn && *setup->askedOn != isRunning) {
        setupEnds(setup, base::Error{"power_changed", (isRunning ? u"Nothing was done: the PC is on now, and it was "
                                                                   u"off when you were asked to switch it on. Ask "
                                                                   u"again."_s
                                                                 : u"Nothing was done: the PC is off now, and it was "
                                                                   u"on when you were asked to restart it. Ask "
                                                                   u"again."_s)
                                                          .toStdString()});
        return;
    }
    if (power.offersUnreadable) {
        setupEnds(setup, base::Error{"action_failed", "Nothing was sent: the machine's list of the power changes it "
                                                      "offers could not be read"});
        return;
    }
    const QList<int> wanted = isRunning ? QList<int>{reset, cycle} : QList<int>{on};
    const auto chosen = std::ranges::find_if(
        wanted, [&power](int one) { return power.offered.isEmpty() || power.offered.contains(one); });
    if (chosen == wanted.end()) {
        // Nothing is armed where it could not be carried out: the PC is left as it is.
        setupEnds(setup, base::Error{"action_failed", isRunning ? "This machine does not offer a reset from the state "
                                                                  "it is in"
                                                                : "This machine does not offer switching on from the "
                                                                  "state it is in"});
        return;
    }
    setup->state = *chosen;
    // Where BIOSSetup reads on: armed before only where it is still the next boot's, as its role says (pressed before,
    // and not booted since; or armed by another tool). A boot that used the role leaves BIOSSetup on (step 6).
    const auto byTheRole = [this, setup] {
        boundRead([this](std::function<void(Listed)> then) { listTheBootRole(std::move(then)); },
                  [this, setup](const Listed& listed) {
                      if (!listed && !inside::passing(listed.error())) {
                          setupEnds(setup, setupUnsent(listed.error()));
                          return;
                      }
                      const Role role = listed ? roleIn(listed.value()) : Role::Unreadable;
                      if (role == Role::Unreadable) {
                          // As BIOSSetup that cannot be read, below (M3).
                          setupEnds(setup,
                                    base::Error{"action_failed", "Nothing was done: whether this PC's BIOS setup "
                                                                 "boot is armed already cannot be read. Look at its "
                                                                 "boot settings first."});
                          return;
                      }
                      setup->armedBefore = role == Role::Next;
                      armTheSetup(setup);
                  },
                  setup);
    };
    boundRead(
        [this](std::function<void(Listed)> then) { getOne(amt::bootSettings, std::move(then)); },
        [this, setup, byTheRole](const Listed& read) {
            if (!read) {
                setupEnds(setup, setupUnsent(read.error()));
                return;
            }
            const Fields settings = read.value().value(0);
            const auto [armed, unreadable] = destructiveIn(settings);
            if (!armed.isEmpty()) {
                // Another tool is in the middle of arming an erase, a BIOS reset or the like: qKVM neither clears
                // it nor carries it out. Nothing has been sent.
                setupEnds(setup, base::Error{"action_failed", u"Nothing was done: a boot option that qKVM does not arm "
                                                              u"is already set on this PC (%1). Clear it first."_s
                                                                  .arg(armed.join(u", "_s))
                                                                  .toStdString()});
                return;
            }
            if (!unreadable.isEmpty()) {
                // Said, and in a way that cannot be read: not taken for "not set" (M3).
                setupEnds(setup, base::Error{"action_failed",
                                             u"Nothing was done: whether a boot option that qKVM does not arm is "
                                             u"set on this PC cannot be read (%1). Look at its boot settings "
                                             u"first."_s.arg(unreadable.join(u", "_s))
                                                 .toStdString()});
                return;
            }
            const Flag biosSetup = flagOf(settings, u"BIOSSetup"_s);
            if (biosSetup == Flag::Unreadable) {
                // Neither "armed before" (left as it is) nor "not armed" (cleared again where the press fails):
                // either could be wrong, so nothing is sent (M3).
                setupEnds(setup, base::Error{"action_failed", "Nothing was done: whether this PC's BIOS setup boot "
                                                              "is armed already cannot be read. Look at its boot "
                                                              "settings first."});
                return;
            }
            setup->settings = settings;
            if (biosSetup == Flag::On) {
                byTheRole();
                return;
            }
            armTheSetup(setup);
        },
        setup);
}

void AmtDevice::armTheSetup(const std::shared_ptr<Setup>& setup)
{
    // Noted beside the settings before the change goes, until the press can do nothing more (its last change sent by
    // restartBy, its answer, the clearing then); a press whose note cannot be written sends nothing (C6).
    const SetupOverrides::Noted noted = setupNotes().mayBeSet(
        m_where.address, m_where.machine, wallAt(setup->restartBy + m_times.setupClearWithinMs + m_times.setupLateMs));
    if (!std::exchange(setup->noted, true)) {
        setup->before = noted.before;
        setup->underWay = setupNotes().pressUnderWay();
    }
    if (noted.full) {
        setupEnds(setup, base::Error{"too_many",
                                     "qKVM did not ask the PC, and nothing was changed on it: qKVM keeps notes of at "
                                     "most 256 machines whose BIOS setup boot may be set, it keeps 256, and it lets "
                                     "none of them go to make room, as each card says its machine's may still be set. "
                                     "A note goes once a look shows it off, once a start into BIOS setup on its "
                                     "machine ends as it should, or when its card is removed. Look at those cards, and "
                                     "try again."});
        return;
    }
    if (!noted.written) {
        setupEnds(setup, base::Error{"storage", "qKVM could not save the note that this PC may start into its BIOS "
                                                "setup, so it did not ask the PC: nothing was changed on it. Check the "
                                                "free space and the folder of qKVM's settings, and try again."});
        return;
    }
    setup->step = Setup::Step::Arm;
    setup->mayBeArmed = true; // (from here on, the boot may be armed)
    setupChange(
        setup, amt::bootSettingsPutOf(setup->settings.texts, true), [this, setup](const base::Result<amt::Soap>& came) {
            if (!came && came.error().code == "stopped") {
                // Not sent: the press's time ran out before it.
                setup->mayBeArmed = false;
                setupEnds(setup, armedBeforeSaid(setupUnsent(came.error()), setup->armedBefore));
                return;
            }
            if ((!came && mayHaveBeenDone(came.error())) || (came && saysNeither(came.value()))) {
                // Its answer lost, or not to be read, or one that says neither yes nor no (T12): it may have been
                // taken, and is cleared again.
                setupFailed(setup, came ? AmtAsker::unreadableAnswer() : came.error(), true);
                return;
            }
            if (!came || came.value().isFault) {
                // Refused, or never sent (another PC, nonces handed out meanwhile): nothing was armed.
                setup->mayBeArmed = false;
                setupEnds(setup, armedBeforeSaid(came ? base::Error{"action_failed",
                                                                    u"The machine refused to arm the BIOS "
                                                                    u"setup boot: %1"_s.arg(faultWords(came.value()))
                                                                        .toStdString()}
                                                      : came.error(),
                                                 setup->armedBefore));
                return;
            }
            // (A Put answers with the instance it wrote, not a method's ReturnValue.)
            makeItTheNextBoot(setup);
        });
}

void AmtDevice::makeItTheNextBoot(const std::shared_ptr<Setup>& setup)
{
    setup->step = Setup::Step::Role;
    setupChange(setup, amt::bootConfigRoleOf(1), [this, setup](const base::Result<amt::Soap>& came) {
        const QString what = u"make the BIOS setup boot the next one"_s;
        if (!came) {
            setupFailed(setup,
                        came.error().code == "stopped"
                            ? base::Error{"action_failed",
                                          u"the engine took more than %1 seconds"_s.arg(m_times.setupWithinMs / 1000)
                                              .toStdString()}
                            : came.error(),
                        mayHaveBeenDone(came.error()));
            return;
        }
        if (came.value().isFault && came.value().faultElement) {
            setupFailed(setup,
                        base::Error{"action_failed",
                                    u"The engine would not %1: %2"_s.arg(what, faultWords(came.value())).toStdString()},
                        false);
            return;
        }
        const std::optional<qint64> returned =
            inside::returnedBy(came.value(), u"SetBootConfigRole", QByteArray(amt::cimSchema) + "CIM_BootService");
        if (!returned) {
            // (Taken, and answered with what says neither yes nor no: a status other than 200 without a Fault, another
            // output than the role's own, none that can be read (T12). It may have gone through.)
            setupFailed(
                setup,
                base::Error{"bad_response", u"The engine did not say whether it would %1"_s.arg(what).toStdString()},
                true);
            return;
        }
        if (*returned != 0 && *returned != started) {
            setupFailed(
                setup,
                base::Error{"action_failed",
                            u"The engine would not %1: %2"_s.arg(what, inside::returnedWords(*returned)).toStdString()},
                false);
            return;
        }
        lookBeforeThePower(setup);
    });
}

void AmtDevice::lookBeforeThePower(const std::shared_ptr<Setup>& setup)
{
    // Its boot options read once more right before the power command, bound as every read the press goes by: a boot
    // option that destroys data or resets the machine, armed by another tool since the read before the Put, or said
    // then in a way that cannot be read, is not carried out by this press's reset or switch-on. Nothing more is sent,
    // and the BIOS setup boot is left armed: the clearing's Put would write over that option (amt7 L2). That option is
    // read first, and named also where the BIOS setup boot reads cleared: a tool that arms one writes the whole boot
    // settings, BIOSSetup off with it as often as not (L2). Then a BIOS setup boot cleared by another tool (030c-2-F2).
    // The command goes only where the BIOS setup boot reads set (3-F4).
    setup->step = Setup::Step::Power;
    boundRead(
        [this](std::function<void(Listed)> then) { getOne(amt::bootSettings, std::move(then)); },
        [this, setup](const Listed& read) {
            if (!read) {
                setupFailed(setup,
                            read.error().code == "stopped"
                                ? base::Error{"action_failed", u"the engine took more than %1 seconds"_s
                                                                   .arg(m_times.setupWithinMs / 1000)
                                                                   .toStdString()}
                                : read.error(),
                            false);
                return;
            }
            const Fields settings = read.value().value(0);
            // Cleared since this press armed it (by another tool): the command would start the PC as usual, not into
            // its BIOS setup. Not sent; nothing of the press is armed, and its note goes (030c-2-F2), also where an
            // option below is what is said (L2).
            const bool cleared = flagOf(settings, u"BIOSSetup"_s) == Flag::Off;
            if (cleared) {
                setup->seenOff = true;
            }
            // What is said of the BIOS setup boot beside such an option: left armed, or that it reads cleared (L2).
            const auto left = [cleared](const QString& wouldOrCould) {
                return cleared ? u"The BIOS setup boot reads cleared since this press armed it (another tool may have "
                                 u"cleared it)."_s
                               : u"The BIOS setup boot is left armed, as clearing it %1 write over that option, so the "
                                 u"next boot may land in the BIOS setup."_s.arg(wouldOrCould);
            };
            const auto [armed, unreadable] = destructiveIn(settings);
            if (!armed.isEmpty()) {
                setupEnds(setup, base::Error{"action_failed",
                                             u"The power change was not sent: another tool armed a boot option that "
                                             u"qKVM does not arm (%1) after this press read the boot settings. %2 "
                                             u"Clear that option first."_s.arg(armed.join(u", "_s), left(u"would"_s))
                                                 .toStdString()});
                return;
            }
            if (!unreadable.isEmpty()) {
                setupEnds(setup, base::Error{"action_failed",
                                             u"The power change was not sent: whether another tool armed a boot option "
                                             u"that qKVM does not arm cannot be read now (%1). %2 Look at its boot "
                                             u"settings first."_s.arg(unreadable.join(u", "_s), left(u"could"_s))
                                                 .toStdString()});
                return;
            }
            if (cleared) {
                setupEnds(setup, base::Error{"action_failed",
                                             "The power change was not sent: the BIOS setup boot reads cleared since "
                                             "this press armed it (another tool may have cleared it), so the PC would "
                                             "not have started into its BIOS setup."});
                return;
            }
            if (flagOf(settings, u"BIOSSetup"_s) != Flag::On) {
                // Not said, or said in a way that cannot be read: whether the PC would start into its BIOS setup is
                // not known, and the command is not sent; the boot is cleared again, as where the power change was
                // refused (3-F4 of the outside security review of 0.3.0). An engine that offers the BIOS setup boot,
                // which this press just armed, reads it set here.
                setupFailed(setup,
                            base::Error{"action_failed", "it was not sent: whether the BIOS setup boot is still armed "
                                                         "could not be read right before it"},
                            false);
                return;
            }
            sendThePower(setup);
        },
        setup);
}

void AmtDevice::sendThePower(const std::shared_ptr<Setup>& setup)
{
    setup->step = Setup::Step::Power;
    setupChange(setup, amt::powerChangeOf(setup->state), [this, setup](const base::Result<amt::Soap>& came) {
        const std::optional<qint64> returned =
            came ? inside::returnedBy(came.value(), u"RequestPowerStateChange", QByteArrayView(amt::powerService))
                 : std::nullopt;
        if ((!came && mayHaveBeenDone(came.error())) ||
            (came && (!came.value().isFault || saysNeither(came.value())) && !returned)) {
            // The power command went out and its answer did not come back, or could not be read, or says neither yes
            // nor no (a status other than 200 without a Fault, another output than the command's own: T12): it may
            // have been done, and the boot is armed. Not cleared (it may be what the PC is starting into now).
            // Its reason after a colon, and "Look at the PC" said once (C7): the asker's words, which end in their own
            // "Look at the PC", are not put in whole.
            const bool unread = came || came.error().message == AmtAsker::unreadableAnswer().message;
            setupEnds(setup, base::Error{"timeout", u"The BIOS setup boot is armed, and the power change may or "
                                                    u"may not have gone through: the machine's answer to it %1. "
                                                    u"Look at the PC: if it did not restart, the next boot of any "
                                                    u"kind will land in the BIOS setup."_s
                                                        .arg(unread ? u"could not be read"_s : u"did not come back"_s)
                                                        .toStdString()});
            return;
        }
        if (!came) {
            setupFailed(setup,
                        came.error().code == "stopped"
                            ? base::Error{"action_failed",
                                          u"the engine took more than %1 seconds"_s.arg(m_times.setupWithinMs / 1000)
                                              .toStdString()}
                            : came.error(),
                        false);
            return;
        }
        const qint64 value = returned.value_or(0); // (said where it is no fault: above)
        if (came.value().isFault || (value != 0 && value != started)) {
            const QString said = came.value().isFault ? faultWords(came.value()) : inside::returnedWords(value);
            setupFailed(
                setup,
                base::Error{"action_failed", u"The machine refused the power command: %1"_s.arg(said).toStdString()},
                false);
            return;
        }
        setupStarted(setup);
    });
}

void AmtDevice::setupStarted(const std::shared_ptr<Setup>& setup)
{
    // Taken: the engine's questions are free again, its card is looked at anew, and a switch-on is waited for until
    // seen. Its note stands, as said, until a look reads that it is not the next boot's (the start used the role up, or
    // somebody cleared it).
    std::function<void(base::Result<Done>)> done = std::exchange(setup->done, {});
    setupEnds(setup, Done{});
    m_shutdownAt.reset(); // (any other command goes before a shutdown under way)
    followUp();
    if (setup->state != on || !done) {
        if (done) {
            done(Done{});
        }
        return;
    }
    // Taken, and not seen done (or not seen at all): the PC may still start into its setup later, so the boot is left
    // armed (clearing it could race a slow start), and that is said. Where the switch-on may have been done, a start
    // that was not seen may have used it: then it may still be armed (R15).
    seenOnWithin([done = std::move(done)](base::Result<Done> result) {
        if (result) {
            done(std::move(result));
            return;
        }
        const char* const left = mayHaveBeenDone(result.error())
                                     ? " The BIOS setup boot may still be armed for the PC's next start."
                                     : " The BIOS setup boot stays armed for the PC's next start.";
        done(base::Error{result.error().code, result.error().message + left});
    });
}

void AmtDevice::setupFailed(const std::shared_ptr<Setup>& setup, const base::Error& why, bool maybe)
{
    // Armed, or perhaps armed, and no power change went out, or it was refused for certain: cleared again, so that no
    // ordinary boot (an update at night, a crash) lands in the setup; and said (the web's words, case by case).
    const bool power = setup->step == Setup::Step::Power;
    // (Only a role may have made a boot armed before the next one: the web's words for its step alone.)
    const bool maybeNext = maybe && setup->step == Setup::Step::Role;
    const QString what = power ? u"the power change did not go through"_s : u"the boot could not be armed in full"_s;
    const QString message = QString::fromStdString(why.message);
    clearTheSetupBoot(setup, [this, setup, what, message, power, maybeNext](std::optional<QString> left) {
        QString said;
        std::string code = "action_failed";
        if (!left) {
            said = u"Nothing was done: %1 (%2); the BIOS setup boot was cleared again."_s.arg(what, message);
        } else if (*left == armedBefore() && power) {
            // (The role, which makes it the next boot, went through: the PC is not quite as the press found it.)
            said = u"The power change did not go through (%1); the BIOS setup boot was armed already before this "
                   u"press, which made it the next boot; it is left so, and the next boot will land in the BIOS "
                   u"setup."_s.arg(message);
        } else if (*left == armedBefore() && maybeNext) {
            code = "timeout";
            said = u"The BIOS setup boot could not be armed in full (%1); the BIOS setup boot was armed already before "
                   u"this press, which may have made it the next boot; it is left so, and the next boot may land in "
                   u"the BIOS setup."_s.arg(message);
        } else if (*left == showsNotArmed() || *left == armedBefore()) {
            said = u"Nothing was done: %1 (%2); %3."_s.arg(what, message, *left);
        } else {
            // (It may be armed: a "maybe", as every other.)
            code = "timeout";
            said = u"The BIOS setup boot may be armed and %1 (%2); %3."_s.arg(what, message, *left);
        }
        setupEnds(setup, base::Error{code, said.toStdString()});
    });
}

void AmtDevice::clearTheSetupBoot(const std::shared_ptr<Setup>& setup, std::function<void(std::optional<QString>)> then)
{
    // Best-effort, under the same binding: none where it is known cleared, else what is to be said of it. Not where it
    // was armed before this press (left as it was), and not over a boot option that destroys data which another tool
    // armed by the time of the read, or that cannot be read then (the Put writes every option, and would clear it).
    if (setup->armedBefore) {
        then(armedBefore());
        return;
    }
    // Its own time from here (setupClearWithinMs), whenever the press's ran out: past it, no read or change of it
    // begins, and what may be left is said.
    setup->sendBy = now() + m_times.setupClearWithinMs;
    boundRead([this](std::function<void(Listed)> read) { getOne(amt::bootSettings, std::move(read)); },
              [this, setup, then = std::move(then)](const Listed& read) mutable {
                  if (!read) {
                      then(notClearedFor(read.error(), m_times.setupClearWithinMs));
                      return;
                  }
                  const Fields settings = read.value().value(0);
                  if (flagOf(settings, u"BIOSSetup"_s) == Flag::Off) {
                      // (Not armed: the Put was not taken, or another tool cleared it.)
                      setup->seenOff = true;
                      then(showsNotArmed());
                      return;
                  }
                  const auto [armed, unreadable] = destructiveIn(settings);
                  if (!armed.isEmpty()) {
                      then(u"another tool armed a boot option meanwhile that qKVM does not write over (%1), so it was "
                           u"not cleared"_s.arg(armed.join(u", "_s)));
                      return;
                  }
                  if (!unreadable.isEmpty()) {
                      then(u"whether another tool armed a boot option meanwhile that qKVM does not write over cannot "
                           u"be read (%1), so it was not cleared"_s.arg(unreadable.join(u", "_s)));
                      return;
                  }
                  // BIOSSetup back to false is enough: whatever role the configuration has, the next boot then starts
                  // as usual. The role is not asked for again: it may be what was refused.
                  setupChange(setup, amt::bootSettingsPutOf(settings.texts, false),
                              [this, setup, then = std::move(then)](const base::Result<amt::Soap>& came) {
                                  const Flag given = came ? givenBack(came.value()) : Flag::Unsaid;
                                  if (!came || came.value().isFault || given == Flag::On) {
                                      then(came ? couldNotClear()
                                                : notClearedFor(came.error(), m_times.setupClearWithinMs));
                                      return;
                                  }
                                  if (given == Flag::Unreadable) {
                                      then(clearedUnread());
                                      return;
                                  }
                                  setup->seenOff = true;
                                  then(std::nullopt);
                              });
              },
              setup);
}

void AmtDevice::setupChange(const std::shared_ptr<Setup>& setup, const QByteArray& envelope,
                            std::function<void(base::Result<amt::Soap>)> then, bool again)
{
    if (!again) {
        // (Counted for each change on its own, as the web's _request does: the Put, the role, the power command, the
        // clearing.)
        setup->reasked = 0;
        setup->refused = false;
    }
    // Asked before each change, and before which PC answers is asked again for it: not after its time (sendBy: the
    // press's, or the clearing's own).
    if (now() >= setup->sendBy) {
        then(base::Error{"stopped", "Not sent: the press's time ran out"});
        return;
    }
    ++m_commanded; // (a look under way meanwhile looks again)
    setup->changeOut = true;
    m_asker->command(
        envelope, m_checkedNonce,
        [this, setup, envelope, then = std::move(then)](const base::Result<amt::Soap>& came) mutable {
            setup->changeOut = false;
            const std::string code = came ? std::string() : came.error().code;
            if (code == AmtAsker::notBoundCode || code == AmtAsker::refusedBoundCode) {
                // As for a power command: which PC answers is asked again, and the same change goes under its answer's
                // nonce, at most three times (the web's _request).
                setup->refused = setup->refused || code == AmtAsker::refusedBoundCode;
                if (++setup->reasked > inside::mostAsked()) {
                    then(base::Error{"action_failed",
                                     u"%1: the engine at this address handed out new nonces while it was asked which "
                                     u"PC it is, or refused the command. Try again."_s
                                         .arg(setup->refused ? u"It was not done"_s : u"Nothing was sent"_s)
                                         .toStdString()});
                    return;
                }
                if (now() >= setup->sendBy) {
                    then(base::Error{"stopped", "Not sent: the press's time ran out"});
                    return;
                }
                whichPc(true, [this, setup, envelope, then = std::move(then)](std::optional<base::Error> why) mutable {
                    if (why) {
                        then(nothingSent(*why, setup->refused));
                        return;
                    }
                    setupChange(setup, envelope, std::move(then), true);
                });
                return;
            }
            if (!came && mayHaveBeenDone(came.error())) {
                // (May still be made a while: what is noted beside the settings waits for that.)
                setup->lateUntil = std::max(setup->lateUntil, now() + m_times.setupLateMs);
            }
            then(came);
        });
}

void AmtDevice::setupEnds(const std::shared_ptr<Setup>& setup, base::Result<Done> result)
{
    if (std::exchange(setup->over, true)) {
        return;
    }
    m_setups.removeOne(setup);
    if (std::exchange(setup->holdsTurn, false)) {
        giveTurn();
    }
    settleTheSetupNote(setup);
    setup->underWay.reset();
    if (setup->mayBeArmed) {
        m_setupTaken = result.ok(); // (what its card says while the note stands: sayTheSetupLeft)
    }
    if (const auto done = std::exchange(setup->done, {})) {
        done(std::move(result));
    }
}

// --- what may be left, kept beside the settings (section 9, item 3) --------------------------------------

SetupOverrides& AmtDevice::setupNotes() const
{
    return m_times.overrides ? *m_times.overrides : SetupOverrides::program();
}

QDateTime AmtDevice::wallAt(qint64 ms) const
{
    return QDateTime::currentDateTimeUtc().addMSecs(ms - now());
}

void AmtDevice::settleTheSetupNote(const std::shared_ptr<Setup>& setup)
{
    if (!setup->noted) {
        return;
    }
    SetupOverrides& notes = setupNotes();
    if (!setup->mayBeArmed) {
        // Nothing of this press's was armed (refused for certain, or never sent): what stood before stands as it did.
        if (setup->before) {
            notes.restore(m_where.address, m_where.machine, *setup->before);
        } else {
            static_cast<void>(notes.drop(m_where.address, m_where.machine));
        }
        return;
    }
    // Cleared, or read off, and nothing of a change this press sent can come after that: let go of. Else it stands,
    // and a look lets it go once it reads that it is not the next boot's after its doubt (until a change whose answer
    // was lost can no longer come).
    if (setup->seenOff && now() >= setup->lateUntil && notes.drop(m_where.address, m_where.machine)) {
        return;
    }
    notes.settle(m_where.address, m_where.machine, wallAt(std::max(now(), setup->lateUntil)));
}

void AmtDevice::letGoOfTheSetups()
{
    // (Nothing that must finish is waited for here, and nobody is told: the wall tells whoever waits for a press.
    // What may be left on the PC is noted, and said on its card and at the next start until a look reads it off; and
    // logged.)
    bool mayBeArmed = false;
    for (const std::shared_ptr<Setup>& setup : std::as_const(m_setups)) {
        setup->over = true;
        if (setup->noted && (setup->mayBeArmed || setup->changeOut)) {
            mayBeArmed = true;
            setup->mayBeArmed = true;
            setup->seenOff = false;
            if (setup->changeOut) {
                setup->lateUntil = std::max(setup->lateUntil, now() + m_times.setupLateMs);
            }
        }
        settleTheSetupNote(setup);
        setup->underWay.reset();
    }
    m_setups.clear();
    if (mayBeArmed) {
        qWarning("qKVM: a PC with Intel AMT was let go of while it started into its BIOS setup: its BIOS setup boot "
                 "may be armed for its next boot, and its card says so until a look reads it off");
    }
}

void AmtDevice::sayTheSetupLeft(Status& status) const
{
    if (status.server && setupNotes().standing(m_where.address, m_where.machine)) {
        status.server->setupLeft = SetupOverrides::onAPcsCard(m_setupTaken);
    }
}

// --- reading -------------------------------------------------------------------------------------------------

void AmtDevice::getOne(const QByteArray& resource, std::function<void(Listed)> then)
{
    m_asker->ask(amt::getOf(resource), [resource, then = std::move(then)](const base::Result<amt::Soap>& came) {
        if (!came) {
            then(came.error());
            return;
        }
        if (came.value().isFault) {
            then(inside::faultOf(came.value()));
            return;
        }
        const QString local = inside::localOf(resource);
        const amt::Node* const instance = came.value().body.child(local, QLatin1StringView(resource));
        if (instance == nullptr) {
            then(base::Error{"bad_response",
                             u"The machine did not answer the question for %1 as one"_s.arg(local).toStdString()});
            return;
        }
        then(QList<Fields>{inside::fieldsOf(*instance)});
    });
}

void AmtDevice::boundRead(Reading read, std::function<void(Listed)> then, std::shared_ptr<Setup> within, int reads)
{
    // Taken where its answer came under the nonce under which the engine last said it is this card's PC, or where
    // which PC answers, asked right after it, was answered under the read's own (the engine that handed it out answered
    // both); else read again, at most three times. Else what it would tell might be another PC's. Within a press or
    // its clearing, neither the read nor which PC answers asked again begins after its time (Setup::sendBy):
    // "stopped", and nothing more is asked. One begun before is waited for.
    if (within && now() >= within->sendBy) {
        then(notAskedInTime());
        return;
    }
    read([this, read, then = std::move(then), within = std::move(within), reads](const Listed& listed) mutable {
        const QByteArray under = m_asker->answeredUnder();
        if (!listed || (!under.isEmpty() && under == m_checkedNonce)) {
            then(listed);
            return;
        }
        if (reads >= inside::mostAsked()) {
            then(base::Error{"bad_response", "The engine at this address handed out new nonces while it was asked "
                                             "which PC it is. Try again."});
            return;
        }
        if (within && now() >= within->sendBy) {
            then(notAskedInTime());
            return;
        }
        const auto kept = std::make_shared<const Listed>(listed);
        whichPc(true, [this, read = std::move(read), then = std::move(then), within = std::move(within), reads, under,
                       kept](std::optional<base::Error> why) mutable {
            if (why) {
                then(*why);
                return;
            }
            if (!under.isEmpty() && m_checkedNonce == under) {
                then(*kept);
                return;
            }
            boundRead(std::move(read), std::move(then), std::move(within), reads + 1);
        });
    });
}

void AmtDevice::readAboutAndTheBoot(std::function<void(std::optional<base::Error>)> then)
{
    // Whether the engine offers a start into BIOS setup is read with what the PC is, and as rarely (the web's
    // "boot_setup"): a detail, which fails no look, and says nothing where it cannot be read. One that did not come
    // keeps what was known before until the next of those reads, so no look waits for it in between.
    const bool anew = !m_about || now() - m_aboutAt >= m_times.aboutMs;
    const bool offeredBefore = m_about && m_about->offersSetup;
    readAbout([this, anew, offeredBefore, then = std::move(then)](std::optional<base::Error> why) mutable {
        if (why || !anew) {
            if (why) {
                then(std::move(why));
                return;
            }
            lookAtTheSetupBoot(std::move(then));
            return;
        }
        takeTurn(false, [this, offeredBefore, then = std::move(then)]() mutable {
            getOne(amt::bootCapabilities, [this, offeredBefore, then = std::move(then)](const Listed& offered) mutable {
                giveTurn();
                if (m_about) {
                    // (Said, refused, or said in a way that cannot be read: known. Else what was known stays.)
                    const bool known = offered || inside::passing(offered.error());
                    m_about->offersSetup =
                        known ? offered && flagOf(offered.value().value(0), u"BIOSSetup"_s) == Flag::On : offeredBefore;
                }
                lookAtTheSetupBoot(std::move(then));
            });
        });
    });
}

void AmtDevice::lookAtTheSetupBoot(std::function<void(std::optional<base::Error>)> then)
{
    // Only while a note stands for this PC, and only what is read under the nonce under which its engine said it is
    // this card's PC: shown not the next boot's then (BIOSSetup off; or on, and its role not next), after the note's
    // doubt, it is let go of (SetupOverrides::seenOff). Nothing read is nothing seen: the look goes on as it was.
    if (m_other || !setupNotes().standing(m_where.address, m_where.machine)) {
        then(std::nullopt);
        return;
    }
    const auto seenOff = [this] {
        static_cast<void>(setupNotes().seenOff(m_where.address, m_where.machine, QDateTime::currentDateTimeUtc()));
    };
    takeTurn(false, [this, seenOff, then = std::move(then)]() mutable {
        boundRead([this](std::function<void(Listed)> read) { getOne(amt::bootSettings, std::move(read)); },
                  [this, seenOff, then = std::move(then)](const Listed& read) mutable {
                      const Flag biosSetup = read ? flagOf(read.value().value(0), u"BIOSSetup"_s) : Flag::Unreadable;
                      if (biosSetup != Flag::On) {
                          giveTurn();
                          if (biosSetup == Flag::Off) {
                              seenOff();
                          }
                          then(std::nullopt);
                          return;
                      }
                      // (On, after the boot that used the role too, step 6: the role says whether it is still next.)
                      boundRead([this](std::function<void(Listed)> list) { listTheBootRole(std::move(list)); },
                                [this, seenOff, then = std::move(then)](const Listed& listed) mutable {
                                    giveTurn();
                                    if (listed && roleIn(listed.value()) == Role::NotNext) {
                                        seenOff();
                                    }
                                    then(std::nullopt);
                                });
                  });
    });
}

void AmtDevice::listTheBootRole(std::function<void(Listed)> then)
{
    listOnly(elementSettings, isTheBootRole, std::move(then));
}

} // namespace qkvm::core
