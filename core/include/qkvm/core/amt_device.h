#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <span>

#include <QByteArray>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <qkvm/base/result.h>
#include <qkvm/core/amt_answers.h>
#include <qkvm/core/amt_asker.h>
#include <qkvm/core/amt_screen.h>
#include <qkvm/core/left_down.h>
#include <qkvm/core/own_device.h>
#include <qkvm/core/wiped.h>

namespace qkvm::core {

class SetupOverrides;

namespace amt {

// An instance as the engine wrote it, read by its driver: each property's texts by its name (a list where the name
// repeats); the names of those said as a record of their own (a reference to another instance), which say no text; the
// names of those whose text is not as written (Node::exact: cut short, or cleaned of what cannot be shown; T6); and
// whether every property was read (only the first few hundred are). What is not read is not "not said" (the outside
// review of AMT steps 1 to 4, L10). Of each record, the classes it refers to (its ResourceURI's last part, as written),
// one for each time the name is said: what the boot configuration's role is told by (amt_setup.cpp).
struct Fields {
    QHash<QString, QStringList> texts;
    QSet<QString> records;
    QSet<QString> altered;
    bool whole = true;
    QHash<QString, QStringList> refersTo;
};

} // namespace amt

// A business PC's Intel AMT management engine on this PC's own wall ("amt", docs/amt-design.md): its card, kept as the
// settings keep it (section 3), its power and how it is (section 5, step 3), its screen, its keys, its three views and
// its KVM switch (step 5, amt_screen.cpp), and its start into BIOS setup (step 7, amt_setup.cpp), as the web's
// AmtDevice has them.
//
// Its screen (step 5): a session only where everything the engine says of its KVM allows one (switched on, its
// listener too, the control mode known and not client control, no consent asked: M3, and step 9's refusal), the PC on,
// and its card not set to health only; which PC answers asked before each, at an address of the card's name, and the
// session's line to that address alone (H1); one session at a time, held only while somebody looks, keys go or a still
// is made. Its view (Where::view: "stills" the default, "health", "live") decides what holds one.
//
// Which PC answers (the design's "identity before a command", rv030 H1): the number its engine gives for it
// (CIM_ComputerSystemPackage's PlatformGUID, amt::ownNumber) is read afresh right before every power command, and the
// command is signed only under the nonce that answer came under (AmtAsker::command): an engine takes only nonces it
// handed out, so the command goes to the engine that said it is this card's PC, and to no other at the address. The
// power the command is decided by is read under that nonce too, or which PC answers is asked again (at most three
// times). Another number, none where one is remembered, or one that cannot be read (said twice, as a record, in another
// shape: never taken for none), and nothing is sent. A command goes once: a no to it asks which PC answers again (and,
// as on the web, not its power: an engine whose nonces last three uses could otherwise never be sent one); one whose
// answer did not come back may have been done, and is never sent again.
//
// Order (M7): its questions go one at a time. A look gives way between its reads, and a command, from its question
// which PC answers to its answer, holds them all: it waits for the one read out, never for a whole look, and no look
// read comes between.
//
// Power results (H2): only switching on and cutting the power are waited for until seen (confirmWithinMs); a reset, a
// power cycle and a shutdown are said done when the engine took them, and never "not carried out" (a real engine reads
// "on" all through a reset). A shutdown of this card's is said on the card until the PC is seen off.
//
// On the interface thread, as every driver is. Nothing here waits for the engine: every answer comes later.
class AmtDevice final : public OwnDevice {
    Q_OBJECT

public:
    // Where its card says the PC is, as the wall keeps it (OwnKvm): `machine` the number the PC was added for (none:
    // the first one its engine gives is taken, and said: knownAs).
    struct Where {
        QUrl address;
        QString user;
        bool knownByCertificate = false;
        QByteArray certificate;
        QString machine;
        QString view;
    };
    // The times of its looks and its commands (the web's): a look every `freshMs`, sooner after one that left the one
    // before standing for one of its moments (`retryLookMs`), what a good look found standing for a failed one for
    // `hiccupMs`; what the PC is read anew every `aboutMs`; a switch-on or a power cut waited for until seen, every
    // `confirmEveryMs` for `confirmWithinMs`; looks at these moments after a command; a shutdown of this card's said
    // late after `shutdownLateMs`, and no more after `shutdownSaidMs`. Its screen's, `screen`.
    struct Times {
        int freshMs = 10'000;
        int retryLookMs = 4000;
        int hiccupMs = 45'000;
        int aboutMs = 600'000;
        int confirmWithinMs = 25'000;
        int confirmEveryMs = 2000;
        QList<int> followUpMs{2000, 4000, 6000, 8000, 11'000, 15'000};
        int shutdownLateMs = 180'000;
        int shutdownSaidMs = 900'000;
        // A start into BIOS setup begins no read and sends no change after `setupWithinMs` from its press (the web's
        // SETUP_WITHIN); the clearing of what it may have armed then has `setupClearWithinMs` of its own, from its
        // start; a change of either whose answer did not come may still be made for `setupLateMs` after (an answer's
        // longest wait, three times over: the change's own, and the clearing's read and change). It is noted in
        // `overrides` (none: the program's own) before its first change goes (section 9, item 3).
        int setupWithinMs = 120'000;
        int setupClearWithinMs = 60'000;
        int setupLateMs = 180'000;
        std::shared_ptr<SetupOverrides> overrides;
        AmtScreenTimes screen;
        // The steady clock, in milliseconds, its deadlines and the moments above are read on (none: its own, from its
        // making); a test's own moves on when the test says (L5, V3). Its timers still wait real time.
        std::function<qint64()> steadyMs;
    };

    AmtDevice(Where where, QString password, AmtAsker::Pace asking, Times times, QObject* parent = nullptr);
    ~AmtDevice() override;
    AmtDevice(const AmtDevice&) = delete;
    AmtDevice& operator=(const AmtDevice&) = delete;
    AmtDevice(AmtDevice&&) = delete;
    AmtDevice& operator=(AmtDevice&&) = delete;

    // What its sessions may leave down on the PC, for the next driver of the same one, and what the one before left
    // (LeftDown): handed by the wall as the driver is made. Without it, it goes with this driver.
    void keepWith(std::shared_ptr<LeftDown> left);

    // What this build refuses of what may come later: a saved action as such (the wall sends its keys, or its
    // text, instead). Nothing is sent for it.
    static base::Error notYet();
    // A command that went on its way and whose answer did not come back, or could not be read: it may have been done
    // (code "timeout", the web's PerhapsDone).
    static bool mayHaveBeenDone(const base::Error& error);

    // Its words, the web's: another PC's engine answers at the address, or one that says no number where its card
    // remembers one; and one that says a number that cannot be read (M3: never taken for none).
    static QString anotherPc();
    static QString noNumber();
    static QString unreadableNumber();
    // A card held to its management engine's own certificate: over TLS, and known by the certificate the engine showed
    // (its SHA-256), not by one Windows trusts. Only such a card that knows no number for its PC takes the first one
    // its engine gives (first use, as its certificate was taken), or goes by the engine's word where it gives none; any
    // other card that knows none is sent nothing, and is not added (T24, the owner's choice: the web takes the first).
    static bool heldToItsOwnCertificate(const QUrl& address, bool knownByCertificate, const QByteArray& certificate);
    // Its words for that card, "another_machine"; and Add's, for one that would be such a card; and a file's laying out
    // and taking, for one of a file that would be (X3: the file names no number for it, and nothing was asked).
    static QString notHeldToAPc();
    static QString notAddedUnheld();
    static QString notTakenUnheld();
    // What its engine over plain HTTP gives away, in one sentence, for Add's words of a PC that answers that way (the
    // second security review of 0.3.0, 3-C1): every question goes in the clear under a Digest sign-in that covers no
    // body (qop "auth", over the method and "/wsman" alone), so whatever is on the way can hold one back and send any
    // other under it, as this card's account; and its screen's session after its Digest is in the clear; and a weak
    // password can be worked out from a Digest seen on the way.
    static QString givenAwayOverPlainHttp();

    const Where& where() const { return m_where; }

    Status status() const override;
    bool isStale() const override;
    void look() override;
    void afterLook(int withinMs, std::function<void(bool stillLooking)> then) override;
    void askSnapshot(int width, std::function<void(base::Result<Snapshot>)> done) override;
    // "power_on", "power_off", "atx_power" (whichever of those two applies), "atx_power_long" (off, now) and
    // "atx_reset" (a reset, or a power cycle where no reset is offered), as the web's act. "already on" and the like
    // are said as Done's note, nothing sent. Through its KVM, where its screen may be had: "keys", "text",
    // "ctrl_alt_del". Its KVM switch: "kvm_on", "kvm_off" (the web's switch_kvm). And "bios_setup"
    // (amt_setup.cpp), held to Action::askedOn.
    void act(const Action& what, std::function<void(base::Result<Done>)> done) override;
    void askWakeTargets(std::function<void(base::Result<QList<WakeTarget>>)> done) override;
    void tidy() override {}
    void stopTyping() override;
    std::unique_ptr<OwnLive> makeLive() override;
    // Its card was put in another of its three views ("health", "stills", "live"; another word changes nothing): what
    // it says follows at once, and a session it holds no more is let go of now (the web's set_view).
    void setView(const QString& view);

signals:
    // The engine at its address gave the number of its PC, and none was remembered: the number its card is known by
    // from now on (`now`; `before` empty). Said a turn of the loop after it was read; only of this driver's own card.
    void knownAs(const QString& before, const QString& now);

private:
    struct Pressing;
    using Fields = amt::Fields;
    using Listed = base::Result<QList<Fields>>;
    // What rarely changes: what the PC is (read every aboutMs).
    struct About {
        QString make;
        QString model;
        QString processor;
        int processors = 0;
        std::optional<double> memoryGib;
        QString version;
        bool offersSetup = false; // AMT_BootCapabilities.BIOSSetup, read with the rest (amt_setup.cpp)
    };
    struct Power {
        int state = 0;
        QList<int> offered;
        // An offer said that is no number in range, said as a record, or not read (M3, L10: refuses the command).
        bool offersUnreadable = false;
    };

    qint64 now() const;
    void later(std::function<void()> what);
    // Its questions one at a time (M7): `go` runs once nothing else holds them, and holds them until giveTurn. A
    // command goes before every read that waits.
    void takeTurn(bool command, std::function<void()> go);
    void giveTurn();
    // Every instance of a class (Enumerate and Pull, at most 8 pulls and 64 instances), or why not: a fault that says
    // this account may not read it, or there is no such class, is `restricted`; a listing not at its end after the
    // 8 pulls is "bad_response" (T5). Every page under the nonce of its first, so that the nonce its answer leaves
    // (AmtAsker::answeredUnder) vouches for all of it (T4). A page under another, or a pull whose line fell after it
    // went (it may have moved the engine's place in the listing: T5), begins the listing again from its start, once.
    // Asked of `through` (none: this driver's asker).
    struct Listing;
    void listOf(const QByteArray& resource, std::function<void(Listed)> then, AmtAsker* through = nullptr);
    // ...keeping only the instances `keep` takes: the 64 are of those, and the listing goes on past any number of
    // others to its end, within the 8 pulls (W4: the boot configuration's role among every kind of setting).
    void listOnly(const QByteArray& resource, std::function<bool(const Fields&)> keep,
                  std::function<void(Listed)> then);
    // The boot configuration's role toward the PC, so listed (amt_setup.cpp).
    void listTheBootRole(std::function<void(Listed)> then);
    void enumerate(const std::shared_ptr<Listing>& listing);
    void pull(const std::shared_ptr<Listing>& listing, const QString& handle);
    // Begun again once (`why`: what said it was to be); the second time `why` is what came of it.
    void listAgain(const std::shared_ptr<Listing>& listing, const base::Error& why);
    // Each class of `left` listed in a turn of its own (a look gives way between its reads), what it says or nothing
    // where it is one of the PC's moments; the first error that is not one ends it.
    void details(const std::shared_ptr<QList<QByteArray>>& left, const std::shared_ptr<QList<QList<Fields>>>& found,
                 std::function<void(base::Result<QList<QList<Fields>>>)> then);
    static base::Result<Power> powerOf(const QList<Fields>& listed);
    // Which PC answers, asked afresh and judged strictly (`strict`): nothing where it is this card's (or none is
    // remembered and none said), and the nonce its answer came under noted (m_checkedNonce); "another_machine" where
    // another, none where one is remembered, or one that cannot be read; else why it could not be asked.
    void whichPc(bool strict, std::function<void(std::optional<base::Error>)> then);
    // `seen`: the number read (amt::numberSaid: empty, none said; nothing, one that cannot be read).
    std::optional<base::Error> judge(const std::optional<QString>& seen, bool strict);
    base::Error another(const QString& words);
    // Its asker answers under another of its eras (AmtAsker::era: a new line, a challenge in another realm, or a
    // sign-in anew after a plain no) than the one under which its PC last said it is this card's (m_confirmedEra), or
    // none was said yet: what is read so is not the card's until which PC answers is asked again (X6, N1).
    bool answersUnderAnotherEra() const;

    // The look: looked at again at once where a command went out while it read, or a challenge came in another realm
    // while it read its power, or it answered under another era than which PC answers was taken under by the end of
    // its reads (a few times at the most), as what it read then is not what the card goes on saying.
    void lookAgain(int tries);
    // (`found`: its card's name's addresses, walked in its turn; none where they are not, N1.)
    void lookAgain(int tries, const QList<QHostAddress>& found);
    // In the look's turn: from `index` on, each of `found` by an asker held to it, which PC answers asked there before
    // anything else; `then` where its PC answered (the turn still held), else the look fails.
    void lookAt(const QList<QHostAddress>& found, qsizetype index, qint64 until, quint64 commanded,
                const std::function<void()>& then);
    // Its asker, held to `at` from here on: made only in a turn, where no question is out on the one before.
    void holdAskerTo(const QHostAddress& at);
    void lookOnceMore(int tries);
    void readAbout(std::function<void(std::optional<base::Error>)> then);
    void lookFailed(const base::Error& why, quint64 commanded);
    void lookOver(Status status, bool hiccup);
    Status statusOf(const Power& power) const;
    // A power seen: a shutdown of this card's under way is over where it is off.
    void sawPower(int state);
    // A shutdown of this card's under way: "under_way" or "late", or nothing.
    QString shuttingDown();
    void followUp();

    // A press: which PC answers, its power read under that nonce, what to send decided, and sent under it.
    void beforeACommand(const std::shared_ptr<Pressing>& pressing);
    void boundPower(const std::shared_ptr<Pressing>& pressing, int reads);
    void decide(const std::shared_ptr<Pressing>& pressing, const Power& power);
    void command(const std::shared_ptr<Pressing>& pressing);
    void afterTheCommand(const std::shared_ptr<Pressing>& pressing);
    // Its power read every `confirmEveryMs` until it is seen as asked, or until `until`: then "not carried out" only
    // where the last read saw the PC as it was before the command, else "it may have been done" (T10). No read begins
    // after `until`; answered then, or where a read is out then, `confirmEveryMs` later at the most (a read still out
    // then is "it may have been done", and its answer goes nowhere: T11). A read answered under another sign-in, line
    // or realm than which PC answers was asked under (AmtAsker::era) is not taken, and which PC answers is asked again
    // before the next; another PC there is read no more (T14).
    void carriedOut(const std::shared_ptr<Pressing>& pressing, bool isOn, qint64 until);
    void readWhetherCarriedOut(const std::shared_ptr<Pressing>& pressing, bool isOn, qint64 until);
    void notSeenWithin(const std::shared_ptr<Pressing>& pressing, bool isOn);
    void pressed(const std::shared_ptr<Pressing>& pressing, base::Result<Done> result);
    static base::Error nothingSent(const base::Error& why, bool sent = false);
    // Its switch-on, waited for until seen (carriedOut), for a press of another kind's.
    void seenOnWithin(std::function<void(base::Result<Done>)> done);

    // --- The start into BIOS setup (amt_setup.cpp) ---
    struct Setup;
    using Reading = std::function<void(std::function<void(Listed)>)>;
    void startIntoSetup(std::optional<bool> askedOn, std::function<void(base::Result<Done>)> done);
    void setupDecides(const std::shared_ptr<Setup>& setup, const Power& power, const Fields& offered);
    void armTheSetup(const std::shared_ptr<Setup>& setup);
    void makeItTheNextBoot(const std::shared_ptr<Setup>& setup);
    // Its boot options read again right before its power command: none that destroys data armed meanwhile (amt7 L2).
    void lookBeforeThePower(const std::shared_ptr<Setup>& setup);
    void sendThePower(const std::shared_ptr<Setup>& setup);
    void setupStarted(const std::shared_ptr<Setup>& setup);
    void setupFailed(const std::shared_ptr<Setup>& setup, const base::Error& why, bool maybe);
    void clearTheSetupBoot(const std::shared_ptr<Setup>& setup, std::function<void(std::optional<QString>)> then);
    // One change, signed under the nonce of the last answer that said it is this card's PC; `again`: sent anew after
    // which PC answers was asked again (counted for this change alone).
    void setupChange(const std::shared_ptr<Setup>& setup, const QByteArray& envelope,
                     std::function<void(base::Result<amt::Soap>)> then, bool again = false);
    // What a press that sent nothing says.
    base::Error setupUnsent(const base::Error& why) const;
    void setupEnds(const std::shared_ptr<Setup>& setup, base::Result<Done> result);
    void settleTheSetupNote(const std::shared_ptr<Setup>& setup);
    void letGoOfTheSetups();
    // The one instance of a class (a Get), as a list of one; and a read that decides what is sent, taken only under
    // the nonce under which the engine last said it is this card's PC (the web's _bound_read; boundPower's rule), and
    // within a press or its clearing not begun, nor which PC answers asked again, after its time (Setup::sendBy).
    void getOne(const QByteArray& resource, std::function<void(Listed)> then);
    void boundRead(Reading read, std::function<void(Listed)> then, std::shared_ptr<Setup> within = {}, int reads = 1);
    // A look: what the engine offers read with what the PC is, and the boot settings while a note of a start into BIOS
    // setup stands for it (a read that shows it off lets that go: section 9, item 3).
    void readAboutAndTheBoot(std::function<void(std::optional<base::Error>)> then);
    void lookAtTheSetupBoot(std::function<void(std::optional<base::Error>)> then);
    void sayTheSetupLeft(Status& status) const;
    SetupOverrides& setupNotes() const;
    QDateTime wallAt(qint64 ms) const;

    // --- its screen (amt_screen.cpp): the design's step 5, and step 9's refusal -------------------------------------
    struct Screen;
    // (Its screen is kept here, and made and let go of in amt_screen.cpp, where it is whole.)
    struct ScreenGone {
        void operator()(Screen* screen) const;
    };
    void makeItsScreen();
    // The look's reads of what the PC is and its boot (readAboutAndTheBoot), then of how its KVM is set up where
    // that is due (kvmEveryMs), or only whether a session is open where another viewer is said to have its KVM.
    void readAboutAndKvm(std::function<void(std::optional<base::Error>)> then);
    void readKvm(std::function<void(std::optional<base::Error>)> then);
    // The one instance of a class (Get), asked of `on`: none where the engine has no such class; a fault otherwise as
    // "bad_response".
    void getOne(const QByteArray& resource, AmtAsker* on,
                std::function<void(base::Result<std::optional<Fields>>)> then);
    void sawItsKvmSession(std::optional<qint64> state);
    // What the card says of its screen (whether it has one, why not, what a session brings), into a look's status.
    void screenSaid(Status& status) const;
    QString redirectionUnknown() const;
    // Why its screen may not be asked for now; and what the last try came to, until one is let in, where it may be.
    QString refusedNow() const;
    QString cameToLast(bool running) const;
    QString refusalSaid(const base::Error& why, bool starting) const;
    // Why no session may be opened now; none where one may.
    std::optional<base::Error> screenAllowed() const;
    // The addresses its card's name is found at now, the one at which its PC last said it is this card's first (an
    // address that is one already: itself), for its look's walk and its screen's (N1, N3).
    void addressesOf(std::function<void(QList<QHostAddress>)> then);
    void sessionWay(const RfbScreen::Answer& answer, const RfbScreen::Wanted& wanted);
    void sessionAt(const QHostAddress& at, const RfbScreen::Answer& answer, const RfbScreen::Wanted& wanted);
    RfbScreen::WayIn wayTo(const QHostAddress& at, const QByteArray& realm);
    qint64 sessionHold(const QString& code, bool served, qint64 lastedMs);
    void askWhetherInUse();
    void sessionEnded(const QString& code, const QString& message);
    void shownOnTheScreen(const bmc::aspeed::Picture& picture, std::span<const bmc::aspeed::Rect> changed);
    void takeStill(int width);
    void makeStill();
    void stillOver(bool stored);
    void typeOnTheScreen(const Action& what, std::function<void(base::Result<Done>)> done);
    // Its power seen (a start: its port's silence is the start's for a while, and a fresh still), a start asked for.
    void screenSawPower(int state);
    void screenStarting();
    // A power cut or cycle not offered while this program's session is open: the session let go of, none opened until
    // the press is answered (`held`, the press's), and its offers to be read again in a moment, until `offerUntil`
    // (true: the press goes on that way).
    bool letsItsSessionGo(bool& held, qint64& offerUntil);
    void screenFreed(bool& held);
    // Another PC answers: what is kept of its screen is forgotten, and its session, lives and typing let go of a
    // turn of the loop later, the lives in `why` (whatever is judged before that turn).
    void screenForgets(const base::Error& why);
    void switchKvm(bool on, std::function<void(base::Result<Done>)> done);
    void listenerOn(const std::shared_ptr<std::function<void(base::Result<Done>)>>& finish);
    // What the KVM's switch answered: none where done; a refusal where the engine said no (a Fault, or a ReturnValue
    // other than done); "it may have been done" where it said neither (T12).
    static std::optional<base::Error> returnedOf(const base::Result<amt::Soap>& came, const QString& what);
    // A read under the nonce of the last answer that said which PC this is (the web's _bound_read), and a command
    // signed under it, which PC answers asked again where the engine handed out another (a few times at the most).
    void boundRead(const QByteArray& resource, int reads, std::function<void(base::Result<Fields>)> then);
    void commandBound(QByteArray envelope, int reasked, std::function<void(base::Result<amt::Soap>)> then);

    Where m_where;
    Times m_times;
    AmtAsker* m_asker = nullptr; // this driver's
    QHostAddress m_askerAt;      // the address it is held to (none: its card's address, as it is)
    QHostAddress m_answeredAt;   // the address of its name at which its PC last said it is this card's: walked first
    bool m_walk = true;          // its name's addresses walked at its next look: none answered yet, or a look failed
    QElapsedTimer m_clock;
    bool m_turnHeld = false;
    QList<std::function<void()>> m_turns; // the commands that wait first, then the reads
    qsizetype m_commandsWaiting = 0;
    bool m_looking = false;
    std::optional<Status> m_status;
    qint64 m_statusAt = 0;
    std::optional<Status> m_good;
    qint64 m_goodAt = 0;
    quint64 m_goodCommanded = 0;
    bool m_hiccup = false;
    std::optional<qint64> m_lastOkAt;
    std::optional<About> m_about;
    qint64 m_aboutAt = 0;
    std::optional<qint64> m_shutdownAt; // a shutdown of this card's the engine took, not seen done yet
    std::optional<base::Error> m_other; // another PC answers at the address: said until it is this one again
    QByteArray m_checkedNonce;          // the nonce of the last answer that said it is this card's PC
    // The era of its asker under which its PC last said it is this card's: which PC answers asked (whichPc), or its
    // number read with what it is and taken as whichPc takes it (readAbout, Z3); none since its asker was made anew
    // (X6, N1).
    std::optional<quint64> m_confirmedEra;
    bool m_unsure = false;   // another realm, or a sign-in anew, since which PC answers was last taken: asked strictly
    quint64 m_commanded = 0; // the commands that went out: a look that one went out during looks again
    QList<qint64> m_followUpAt;
    QList<std::shared_ptr<Setup>> m_setups; // the starts into BIOS setup under way, to their power command's answer
    // The last of them that may have armed the boot was taken (its card's words); none: no such press in this driver's
    // time, as after a restart, of which the note does not say (L5).
    std::optional<bool> m_setupTaken;
    SecretText m_password; // (a copy for its screen's sessions: each its own asker and handshake)
    AmtAsker::Pace m_pace;
    std::unique_ptr<Screen, ScreenGone> m_screen;
};

} // namespace qkvm::core
