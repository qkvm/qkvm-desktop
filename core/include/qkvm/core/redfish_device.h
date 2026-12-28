#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>

#include <QByteArray>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QHash>
#include <QHostAddress>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QUrl>

#include <qkvm/base/result.h>
#include <qkvm/core/device_asker.h>
#include <qkvm/core/kvm_times.h>
#include <qkvm/core/left_down.h>
#include <qkvm/core/own_device.h>
#include <qkvm/core/redfish_answers.h>
#include <qkvm/core/rfb_screen.h>
#include <qkvm/core/server_console.h>
#include <qkvm/core/server_live.h>
#include <qkvm/core/server_screen.h>
#include <qkvm/core/settings.h>
#include <qkvm/core/setup_overrides.h>
#include <qkvm/core/sign_in_pacing.h>
#include <qkvm/core/wiped.h>

namespace qkvm::core {

// Where the sessions of the controllers whose drivers were let go of are given back: a controller
// has only so many (four or so), and one left behind uses one up until it runs out by itself, half
// an hour later. Each is given back on a line of its own, held to the certificate its controller is
// known by, and let go of at the answer or after a few seconds, whichever comes first. And a sign-in
// that was still out when its driver was let go of is waited for here, within its own time: a
// session it brings is given back as any other (a box closed during a slow sign-in, a few times over,
// would otherwise shut the owner out of their own controller's page for half an hour). Nobody waits
// for any of it while the program runs: a driver that is let go of goes at once. At the program's end
// they are waited for, within their time (finish), as the web waits for each device's close at its
// shutdown. And before a session is given back, what a start into BIOS setup under way when its
// driver went may have left on the server is cleared under it (clearSetupOverride, review 4's
// MEDIUM 1). On the interface thread.
class ControllerGoodbyes : public QObject {
    Q_OBJECT

public:
    // The way a goodbye comes from another thread (a console way's done, from whichever thread its screen
    // lives on): handed to these goodbyes' own loop while they are there, under a lock their going takes
    // too. (A pointer to them, read on another thread, could be to goodbyes that were going that very
    // moment.) Where they are gone, or the program's end was waited for already (finish), it says so: that
    // goodbye may never be said.
    class Door {
    public:
        // false: they are gone, and nothing was handed on.
        bool leaveWebPage(const DeviceAsker::Where& where, int connectWithinMs, const QByteArray& session,
                          int withinMs);

    private:
        friend class ControllerGoodbyes;
        std::mutex m_lock;
        ControllerGoodbyes* m_goodbyes = nullptr; // none: gone
        bool m_finished = false;                  // the program's end was waited for (finish)
    };

    explicit ControllerGoodbyes(QObject* parent = nullptr);
    ~ControllerGoodbyes() override;
    ControllerGoodbyes(const ControllerGoodbyes&) = delete;
    ControllerGoodbyes& operator=(const ControllerGoodbyes&) = delete;
    ControllerGoodbyes(ControllerGoodbyes&&) = delete;
    ControllerGoodbyes& operator=(ControllerGoodbyes&&) = delete;

    // The program's own, for every driver that is given no other: gone with the program's
    // application object.
    static ControllerGoodbyes& program();

    // The door to these, for any thread.
    std::shared_ptr<Door> door() const { return m_door; }

    // Gives back the session `token` at `place` (a path on the controller at `where`), within
    // `withinMs` in all. `at`: the address of its address's name it goes to, and no other, where the driver whose
    // session it is was held to one (RedfishDevice::Where::at, T30); where it cannot be held to it, it does not go.
    void giveBack(const DeviceAsker::Where& where, int connectWithinMs, const QString& place, const QByteArray& token,
                  int withinMs, const QHostAddress& at = QHostAddress());
    // ...and a session of its own web page (AMI's: DELETE /api/session), its cookies and the token beside them as
    // DeviceAsker::Carried::In::CookiesAndHeader has them.
    void leaveWebPage(const DeviceAsker::Where& where, int connectWithinMs, const QByteArray& session, int withinMs);
    // Takes over a sign-in's line that is still out (`line`, made for that sign-in alone): it is this
    // one's from now on, and goes when its asking is over (whoever made it lets it go then) or with this.
    void waitFor(DeviceAsker* line);
    // What a start into BIOS setup that was under way when its driver was let go of may have left (review
    // 4's MEDIUM 1): the server's one-time boot override cleared again under the driver's session, on a
    // line of its own, and read back, all within `withinMs`; then that session given back (giveBack),
    // where `sessionPlace` names one. Nothing is changed where the computer read is not the server the
    // driver knew by its number, or shows another tool's override. `then`, told once on this thread:
    // whether the override was seen off ("Disabled" in so many words, or another tool's in its place),
    // and whether a read before the clearing showed this program's own set (the change that was out had
    // been made, and none of it can come after the clearing).
    struct SetupClearing {
        DeviceAsker::Where where;
        int connectWithinMs = 0;
        QString system; // the computer's place
        QByteArray token;
        QString machine; // the mark the driver knew the server by (RedfishDevice::Where::machine)
        int withinMs = 0;
        int againEveryMs = 0; // read back this often while it does not show off
        QString sessionPlace;
        int signOutWithinMs = 0;
        // The press's watch read this program's own override, kept for every boot, cleared by somebody after the change
        // was made (and not only queued): nothing of the press's is left to clear, and nothing is sent, whatever the
        // read before shows now: what stands is not the press's (the sixth re-check of the outside review of 0.2.1,
        // v1.1). The read is made all the same, for the server's identity, and `then` is told as for another tool's
        // override in its place.
        bool clearedMeanwhile = false;
        // The press saw this program's own override kept for every boot after its restart, the change made and not only
        // queued: a read of the goodbyes that shows "Disabled" is somebody's clearing, as no boot clears such an
        // override, and nothing is sent over it, as when the watch saw it (the seventh re-check of the outside review
        // of 0.2.1, v1.1: the goodbye that was first to see it cleared wrote "Disabled" over what another tool set
        // between its read and its change).
        bool keptForEveryBoot = false;
        // The last override a read of the press showed was another tool's (the press's t1.2): where the goodbyes' read
        // says nothing of the override, nothing is sent, as the press's own clearing leaves it (the seventh re-check
        // of the outside review of 0.2.1, t1.2).
        bool anotherSeen = false;
        // Where the controller lists its computers, as the driver found it: where it is known by its controller alone
        // (its computer gives no number), or by nothing (`machine` empty), the goodbyes read that list anew under the
        // session, before the first read of the computer, after each refusal for its mark and after a read-back that
        // shows it off, and clear, or see it off, only where it still lists this computer alone, as the driver's own
        // judgement requires (the seventh re-check of the outside review of 0.2.1, x1.4; the eighth, y1.1; the outside
        // review of 0.3.0, part B, z1.6). Empty where the driver found none: then nothing is sent to such a computer.
        QString systemsPlace;
        std::function<void(bool off, bool oursFirst)> then;
    };
    void clearSetupOverride(SetupClearing clearing);
    // Waits, the loop running, until nothing is out any more, or `withinMs` has passed (longer where a
    // clearing is out: its time, and the goodbye of its session after it): for the program's end, while
    // its loop still runs (main.cpp, at aboutToQuit). At once where nothing is out. What came through the
    // door before it is said first. A goodbye after it says that it may never be said (the loop is
    // ending), and goes all the same (a test's loop runs on).
    void finish(int withinMs);
    // How many sessions were handed to this to be given back, and how many lines are still out (the
    // sign-ins waited for among them).
    int given() const { return m_given; }
    int underWay() const { return m_underWay; }

signals:
    // Nothing is out any more.
    void allGone();

private:
    struct Clearing;
    void counted(QObject* line);
    // Whether the program's end was waited for already (finish).
    bool finished() const;
    // leaveWebPage, from the door or from here, without a word.
    void leave(const DeviceAsker::Where& where, int connectWithinMs, const QByteArray& session, int withinMs);
    // A clearing in steps: the computer read and judged; the change, shown the mark read (after a refusal for a mark
    // that moved on, the fresh one; "*", meant whatever the state, only for the very mark refused, none, or a second
    // refusal: outside review of 0.2.0's Redfish fixes, L9); read back; its end, the session given back after it. The
    // computer as an answer shows it, where it is the server the clearing is for.
    void readBeforeClearing(const std::shared_ptr<Clearing>& state);
    // A computer known by its controller alone: its controller's list read first, and the clearing goes on only where
    // it lists that computer alone at its place (SetupClearing::systemsPlace). `back`: read after a read-back that
    // showed it off, which stands only where the list has it alone so (the outside review of 0.3.0, part B, z1.6).
    void readTheList(const std::shared_ptr<Clearing>& state, bool back = false);
    // ...that, where the computer is known by no number of its own (its controller's alone, or none at all), before the
    // first read and again before each read after a refusal for its mark; readBeforeClearing straight away otherwise
    // (the eighth re-check of the outside review of 0.2.1, y1.1).
    void readTheListWhereItIsUnnumbered(const std::shared_ptr<Clearing>& state);
    void sendClearing(const std::shared_ptr<Clearing>& state, const QByteArray& mark, bool meant);
    void readClearingBack(const std::shared_ptr<Clearing>& state);
    void clearingOver(const std::shared_ptr<Clearing>& state, bool off);
    static std::optional<QJsonObject> systemIn(const Clearing& state, const base::Result<DeviceAsker::Reply>& reply);

    int m_given = 0;
    int m_underWay = 0;
    std::shared_ptr<Door> m_door;
    // When the last of the clearings out ends, the goodbye of its session after it included (by m_clock); and whether
    // the program's end waits for what is out just now (finish: what is handed in then is waited for too).
    QElapsedTimer m_clock;
    qint64 m_endsBy = 0;
    bool m_waiting = false;
};

// The driver of a server's management controller (BMC) on this PC's own wall (M7), over Redfish, in
// the same words as a kvmd's (kvmd_device.h) and a JetKVM's (jetkvm_device.h) wherever they say the
// same thing. Its reference is the server's driver (../app/qkvm/redfish.py).
//
// * It is asked over HTTPS or plain HTTP, as its address is: held to the certificate it is known by,
//   straight to it whatever proxy this PC uses, with a limit on every answer (DeviceAsker). A
//   controller is a small, often slow computer: it is waited for longer than a KVM (Pace).
// * It is signed in to with a Redfish session, and in no other way: POST
//   /redfish/v1/SessionService/Sessions with the user and the password as JSON. 200 or 201 with a
//   token (X-Auth-Token, the whole of it one that may go back in a header) is in, and that token goes
//   back in that header with every question from then on: never a cookie, and never an
//   Authorization (Basic would send the password with every question). Where to sign out again is the
//   path of the place it names for the session (Location), where that is a place of its own
//   (redfish::link); one elsewhere is not signed out of at all.
// * A refused password (401, 403) is offered again as SignInPacing says, as a kvmd's is: a
//   controller locks an account after a few. A sign-in that came to neither yes nor no (every
//   session it has is given out: 503; it is no controller; a token that is none) is said as what
//   stands ("no_sign_in"), and not sent again at every look either. With no password saved
//   nothing is sent at all ("no_password").
// * A question under the session answered 401: signed in once more (the session ran out, or the
//   controller restarted); answered 401 again: "keeps rejecting the session", and not signed in to
//   again for a while, by any driver of it, longer each time it does it again (SignInPacing, the road
//   "session"). A session let go of so is given back all the same. A read that is not vital (its
//   sensors, its version) answered 401 under the session the read before was answered under is that
//   resource refused, and not the session (an older board keeps its sensors from an operator): the
//   session is kept, and that place is not asked again until where it keeps things is found anew.
// * Let go of, it gives its session back (ControllerGoodbyes), unless it has none, or its controller
//   was away the last time it was asked; where a start into BIOS setup under way may have set the
//   server's boot override, that is cleared under the session first, on the way out (redfish_setup.cpp).
//   A sign-in it has out then goes on without it (each goes on a
//   line of its own): what it comes to is told to SignInPacing as this driver would have told it, and a
//   session it brings is given back.
// * Which server answers (the web's `_judge`): a controller's maker may have put one certificate, and
//   one key, on every board, and a fleet often has one password. So a server is known by the numbers it
//   gives for itself, kept as digests (Where::machine, redfish::marksOf): its computer's (its UUID),
//   asked under the session before anything is done to it, and its controller's (its service root's
//   UUID, which anybody may read), asked before the password goes. Another server at its address, or
//   one that says none where one was kept, is "another_machine" in the web's words, and nothing is sent
//   to it; the password not either, where the controller's number tells it. Where nothing is kept, the
//   numbers seen are taken (trust on first use, as a certificate is), and said (knownAs); so is the
//   controller's number where only the computer's was kept, learnt under the session the computer was
//   found to be this one under. Of several computers one controller lists (the nodes of a chassis), the
//   card's is the one that gives its number, wherever it is listed; one that gives none passes for it only
//   where it is listed alone, at the place this one's was last found at, and by a controller never seen to
//   list several (outside review of 0.2.0, 5.2): both kept with the card (Where::serverPlace, said by
//   foundAt), so that a driver made anew holds to them too (outside review of its Redfish fixes, M1). A
//   card that keeps no place passes none that gives no number until its computer has given its number at
//   a read, which keeps where it is (round 2, L1).
// * What it is (identify, for a person who adds it): the model of its computer, the version of the
//   controller's firmware, the name the computer goes by, and the mark it is known by after the asking
//   (what was kept, or what was taken then), to know it by at any address.
// * How it is (look, the web's `_read_status`): its computer, read and judged at every look; its
//   sensors in either of Redfish's shapes (redfish_answers.h); its controller's version, asked once in
//   ten minutes. A look that fails for one of the controller's moments leaves the last good one standing
//   for a while (hiccupMs), and only such a look is followed sooner (retryLookMs); never one that is not
//   let in, another certificate, or another server. What was read under a session other than the one
//   its server was judged under is not taken; another server found during a look ends it as that.
//   A critical fault that went away is still told of for a while
//   (faultHoldMs). While a refused password waits, its root is asked with no session, now and then, to
//   tell "away" from "refused" (the web's `_gone_meanwhile`).
// * Its server's own screen, from the controller's console (AMI's firmware: ServerScreen, M7 1c), one console
//   for all of it (the owner's decision, 2026-10-29): the card's still (askSnapshot, made smaller as the web
//   makes its JPEGs: base/screen_still.h), the screen live for whoever shows it large (makeLive: ServerLive, with
//   keyboard and mouse as the console allows), and keys and a text from the menu (act: "keys", "text"; never
//   the keyboard's Power key). Its status says `screen` and `live` where it is not known to have no console, and
//   `keys`, `text` and `control` once its console is known (the web's `can`); why its screen is not shown, for
//   as long as that stands (somebody else at the console, its server's monitor going dark while a console is
//   open: ServerReadings::noScreen, the web's no_screen). Nothing of it goes to another server at its address.
//   Its frames are read, and the card's still made smaller, on a thread of their own (ServerScreen's, review 3's
//   HIGH 1): this driver's thread (the interface's) only takes them off the console's line. It wakes no computer.
// * Its power buttons and its controller's restart (act, the web's `act`): by what is wanted (power_on
//   and power_off leave alone a server that is so already, "already on"), the kinds the controller offers
//   (a power cycle stands in for the reset button, nothing else for another), the computer judged first and
//   the command sent under that very session; the controller's verdict (only a 4xx is a no); a switch on or
//   a cut of the power confirmed by seeing it (CONFIRM_WITHIN); a controller's restart whose line drops is
//   done; looked at again at the moments after (FOLLOW_UP). Anything else is "invalid" before anything goes.
// * Its light to find the server by in a rack (locate_on, locate_off, the web's `_locate`): lit rather than
//   set blinking (redfish::locator), changed under the session the computer was judged under, the controller
//   shown the mark it put on the state the change was decided on (If-Match), and told the change is meant
//   whatever the state ("*") where it will not take that mark back, or gave none and wants one (412, 428).
//   One that has no light it says how to switch: "action_failed", and nothing sent.
//
// On the interface thread, as every driver is (own_device.h).
class RedfishDevice : public OwnDevice {
    Q_OBJECT

public:
    struct Where {
        QUrl address; // http or https, a host, a port where one was typed, and nothing else
        QString user = QStringLiteral("admin");
        bool knownByCertificate = false;
        QByteArray certificate; // its SHA-256
        // The mark the server is kept by: the numbers its computer and its controller gave for
        // themselves (redfish::marksOf); empty where none is kept.
        QString machine;
        // ...and where its controller keeps that server's computer, as a driver of it found it (ServerPlace, foundAt;
        // OwnKvm::serverPlace): none kept, as from a card of before 0.2.0.
        ServerPlace serverPlace;
        // Of a driver made for an addition's one sign-in (OneSignIn): the address of `address`'s name where the
        // controller answered the probe (KvmProbe::Found::at). Its sign-ins, the questions on its own line, and the
        // goodbye of a session it was given (ControllerGoodbyes::giveBack), also of one that came after it went, go
        // there and to no other address of the name, as to the name in every other way (DeviceAsker::onlyTo; T30);
        // where they cannot be held to it, nothing of them goes. Nothing else of it is held to it (its screens and
        // consoles, a BIOS setup's clearing): such a driver is asked what the server is, and nothing more. Null: where
        // the name is found, as ever.
        QHostAddress at = {};
    };

    // What it is given, made short in a test: the web's times for a controller (redfish.py).
    struct Pace {
        int connectWithinMs = kvm::letInWithinMs; // to be let in at all
        // The longest nothing may come while an answer is waited for: an older board took nine to
        // twelve seconds to show the root of its Redfish service (the web's BMC_WAITS).
        int quietMs = 20'000;
        int transferMs = kvm::transferMs; // and how much longer than that a whole answer may take
        // The longest nothing may come while a sign-in's answer is waited for: as for every family's
        // (the web's WAITS x SIGN_IN_PATIENCE, 8 s x 2.5), some devices hold a no back on purpose.
        int signInQuietMs = 20'000;
        // Its service root, read with no session before a sign-in: twice the quiet (ROOT_WAIT_TIMES).
        int rootUnsignedMs = 40'000;
        int holdMs = 1000; // after a failure it is left alone this long; doubled while it stays away
        int longestHoldMs = 15'000;
        // As a kvmd's (KvmdDevice::Pace): the first wait after a no, and after a sign-in that came to
        // neither yes nor no; SignInPacing keeps them, outside this driver. The second is also how long
        // a session it keeps refusing is not signed in to again (the web's LOGIN_RETRY).
        int refusedHoldMs = 60'000;
        int signInRetryMs = 10'000;
        // Where they are kept: none, the program's own (SignInPacing::program()).
        std::shared_ptr<SignInPacing> pacing;
        // How long what a look found counts as how it is (LOOK_EVERY), and after a look that failed
        // (RETRY_LOOK); how long a look that fails for a moment leaves the last good one standing
        // (HICCUP); how long a critical fault that went away is still told of (FAULT_HOLD).
        int freshMs = 10'000;
        int retryLookMs = 4000;
        int hiccupMs = 45'000;
        int faultHoldMs = 300'000;
        // After something was done to it, it is looked at again at these moments (FOLLOW_UP); a power
        // command is confirmed within this, looked for this often (CONFIRM_WITHIN, CONFIRM_EVERY).
        QList<int> followUpMs{2000, 4000, 6000, 8000, 11'000, 15'000};
        int confirmWithinMs = 25'000;
        int confirmEveryMs = 2000;
        // Its session given back within this, all in all (SIGN_OUT_WITHIN).
        int signOutWithinMs = 5000;
        // Where it keeps things (its computer, chassis and controller) is asked again after this (ABOUT_TTL);
        // and its controller's version, after this where it could not be read (ABOUT_RETRY).
        int placesFreshMs = 600'000;
        int aboutRetryMs = 60'000;
        // In the newer shape every fan is a read of its own: the sensors get this much of one look
        // (SENSORS_WITHIN), and a fan not read in it keeps what was last read of it.
        int sensorsWithinMs = 15'000;
        // Where they are given back: none, the program's own (ControllerGoodbyes::program()).
        std::shared_ptr<ControllerGoodbyes> goodbyes;
        // While a password waits to be offered again, how often it is asked whether it is there at all.
        int stillThereEveryMs = 30'000;
        // Which server answers, asked for its console: where a number is kept, asked through one of its moments so
        // often, so far apart (QUESTION_TRIES, QUESTION_AGAIN).
        int questionTries = 3;
        int questionAgainMs = 1000;
        // Its firmware inventory, where its version is looked for when its manager says none: no read of it begins
        // after this, from the first (IMAGES_WITHIN).
        int imagesWithinMs = 10'000;
        // For a test: told of each member of that inventory as it is gone through one by one (versionOf), which no
        // inventory of more than redfish::mostImages ever is (outside review of 0.2.0, 5.3, and of its Redfish fixes,
        // L8). None in the program.
        std::function<void()> inventoryWalked;
        // Its console, for the card's still and for whoever has it live: what its screen and each live are held to
        // (the web's CONSOLE_IDLE and the rest: ServerScreen::Limits; ServerLive::Limits).
        ServerScreen::Limits screen;
        ServerLive::Limits live;
        // ...and where its console is OpenBMC's, RFB at /kvm/0 (RfbScreen::Limits, the web's DoorScreen and its own).
        RfbScreen::Limits rfb;
        // The seats of the controllers' consoles, one for every driver of a controller: none, the program's own
        // (ConsoleSeats::program()).
        std::shared_ptr<ConsoleSeats> seats;
        // Start into BIOS setup (redfish_setup.cpp; the web's SETUP_WITHIN, the page's SETUP_PATIENCE, BOOT_WAITS): its
        // restart goes out within this of the press, or not at all; the press is given this long in all (four minutes,
        // as the page waits for it), and an override the server has not taken by then is cleared again; the change of
        // the override, the restart and the clearing each wait this long for their answers (a real board took 19.8 s
        // over the change, and answered no read for a minute after it).
        int setupWithinMs = 120'000;
        int setupPatienceMs = 240'000;
        int bootQuietMs = 60'000;
        // ...and a change of the override the controller only queued as a task (D1; the web follows AMI's mounts so,
        // TASK_EVERY): its task looked at every confirmEveryMs until it ends, for this long at the most (half the
        // restart's window, where the web gives a mount MEDIA_WITHIN's two minutes), never into the confirmWithinMs
        // before the restart's own time, which the read-back keeps, and this many times; one that has not ended by then
        // is as one that cannot be followed (outside review of D1, M1).
        int taskWithinMs = 60'000;
        int mostTaskLooks = 60;
        // A start into BIOS setup under way when this driver is let go of (the program's end among it, review 4's
        // MEDIUM 1): its override cleared by the goodbyes and read back within this in all, before the session is given
        // back (the change took a real board 19.8 s); and where which servers' override may be set is kept beside the
        // settings: none, the program's own (SetupOverrides::program()).
        int setupClearWithinMs = 30'000;
        std::shared_ptr<SetupOverrides> overrides;
        // A command held to a time (Ask::by) whose computer is read anew before it goes (after a 401) and is still
        // being looked for when that time comes: waited for this much longer, and no longer, so that what that read
        // shows is kept in mind before the clearing begins; then the command is answered as too late all the same, and
        // the rest of that read is no more waited for (the seventh re-check of the outside review of 0.2.1, x1.2).
        int readGraceMs = 10'000;
    };

    // The way into one session of the controller's console (AMI's firmware), as ServerScreen::WayIn takes it
    // (server_screen.h), field for field: where the controller is and what it is known by; its web page's session,
    // as the Cookie header says it; the pass its web page handed out for one console session; this PC's address and
    // the controller's as it names them, and the number of the web page's session; whether its firmware lets a
    // console reconnect (none: not known). `done`, called once, from any thread, when the console session is over:
    // the web page's session is given back then (ControllerGoodbyes::leaveWebPage).
    struct ConsoleWay {
        QUrl address;
        bool knownByCertificate = false;
        QByteArray certificate;
        QByteArray cookie;
        QByteArray pass;
        QByteArray ownAddress;
        QByteArray controllerAddress;
        QByteArray webSession;
        std::optional<bool> completeFirst;
        std::function<void()> done;
    };

    // What it says it is.
    struct Identity {
        QString model;    // its computer's, or its maker's; empty where nobody filled it in
        QString version;  // of the controller's firmware, as it says it; empty where it says none
        QString hostname; // the name its computer goes by; empty where it says none
        // Its computer's own mark ("server:" and a digest of its number: the web's `ident`); empty where it
        // gives none and the server is known by its controller alone, or by nothing; none where it gives none
        // now though one is kept (what it is known by stays as it is: machine()).
        std::optional<QString> number;
    };

    RedfishDevice(Where where, QString password, Pace pace, QObject* parent = nullptr);
    ~RedfishDevice() override;
    RedfishDevice(const RedfishDevice&) = delete;
    RedfishDevice& operator=(const RedfishDevice&) = delete;
    RedfishDevice(RedfishDevice&&) = delete;
    RedfishDevice& operator=(RedfishDevice&&) = delete;

    // What its console's sessions may leave down on the server (OpenBMC's, over RFB), for the next driver of the same
    // one, and what the one before left (LeftDown): handed by the wall as the driver is made. Without it, it goes with
    // this driver.
    void keepWith(std::shared_ptr<LeftDown> left);

    // A person has typed this password for the controller at this place just now: it is tried as for the
    // first time, whatever was refused before (SignInPacing::forget).
    static void tryAfresh(const Where& where, const QString& password, const Pace& pace);
    // Whether a command that ended so may have been done all the same: it went out, and what came of it
    // is not known ("timeout", "dropped": the web's server counts both so).
    static bool mayHaveBeenDone(const base::Error& error);

    // What it is, for a person who adds it: signs in to ask.
    void identify(std::function<void(base::Result<Identity>)> done);
    // A way into the controller's console (part 3a; the web's `_hold_console` up to its console's line). Its own web
    // page is signed in to with the same password: a second road the password takes, paced on its own (SignInPacing's
    // "web"), and taken only once the controller has let this program in the other way. Which server answers is asked
    // before the password goes there, and again before the pass is asked for: another server's web page is not
    // offered the password, and its console's pass is not handed on. Its web page's session is given back on every
    // road where no way is handed (and by the way's `done` where one is). Answered once, a turn of the loop later at
    // the soonest; "stopped" where this driver is let go of first. "no_picture" where asking again does not change it
    // soon (no console here; its web page refused the password; its server's monitor goes dark while a console is
    // open).
    void consoleWay(std::function<void(base::Result<ConsoleWay>)> done);
    // The mark the server is known by now: what it was made with, or what it took since (knownAs).
    QString machine() const { return m_machine; }
    // ...and where its controller keeps that server's computer, as it was made with it or found it since (foundAt).
    ServerPlace serverPlace() const { return m_serverPlace; }
    // Its server's screen live, for one who asks (what makeLive() hands out does): over the driver's one screen.
    // Refused where another server answers at its address, or it has no console here.
    std::unique_ptr<Live> openLive(Live::Need need);
    // Every live of it ends in these words, a turn of the loop later, what is down let go of first (OwnLive::end).
    void endLives(const base::Error& why);

    Status status() const override;
    bool isStale() const override;
    void look() override;
    void afterLook(int withinMs, std::function<void(bool stillLooking)> then) override;
    void askSnapshot(int width, std::function<void(base::Result<Snapshot>)> done) override;
    void act(const Action& what, std::function<void(base::Result<Done>)> done) override;
    void askWakeTargets(std::function<void(base::Result<QList<WakeTarget>>)> done) override;
    void tidy() override;
    void stopTyping() override;
    std::unique_ptr<OwnLive> makeLive() override;

    // The words of what is said where another server answers at its address (the web's).
    static base::Error anotherServer();
    static base::Error noServerNumber();
    static base::Error anotherController();
    static base::Error noControllerNumber();
    // ...and where its controller lists several computers and the card's was known by its controller alone.
    static base::Error severalComputers();
    // ...and where its controller's list of computers says neither that it has one alone nor several (N1).
    static base::Error unclearComputerList();
    // ...and where one that gives no number is listed alone, but not where the card's computer was found, or by a
    // controller that was seen to list several (outside review of 0.2.0's Redfish fixes, M1).
    static base::Error notWhereItsComputerIs();
    // ...and where the card keeps no place (one from before 0.2.0, or from a file of the wall): its computer's number
    // kept, and not given yet at a read that would keep where it is; known by its controller alone (round 2, L1).
    static base::Error whereItsComputerIsNotKnownYet();
    static base::Error whereItWasTakenIsNotKnown();
    // ...and where its controller lists more than one computer that gives the number kept for the card's (outside
    // review 2, 3.2).
    static base::Error sameNumberTwice();
    // ...and where it is known by its controller alone (its computer gave none when it was added), and the computer
    // where it was taken gives a number of its own now (outside review 2, 3.4): what its card asks then, once (the
    // owner's decision of 2026-11-22: Yes takes that number for the card, act "its_server"; No leaves it asking), and
    // what a command or its console is refused with until that is answered.
    static base::Error asksWhetherItsServer();
    static base::Error asksFirst();
    // ...what the box that changes it is told then, where it signs in with the kept password (review cx2-2, L4); and
    // where such a computer is at another place than the card's was taken at, or its card was told No (L3).
    static base::Error asksOnItsCard();
    static base::Error elsewhereWithANumber();
    // What is said of its picture: a controller has none here.
    static base::Error noPicture();

signals:
    // The server at its address was taken for this driver's (nothing was kept of it), or its controller's
    // number learnt beside its computer's: the mark it is known by from now on (`now`), and the one it was
    // known by before (`before`; empty where none was). Only ever of this driver's own server.
    void knownAs(const QString& before, const QString& now);
    // Where its controller keeps the server's computer, found anew (ServerPlace): the place its computer was found at
    // by its number (or, known by its controller alone, taken at), and whether that controller was seen to list several
    // computers, for the server it is known by (`machine`, as machine() says it then). Said a turn of the loop after it
    // was found, after a knownAs of the same moment; only ever of this driver's own server.
    void foundAt(const QString& machine, const QString& place, bool amongSeveral);

private:
    using Reply = DeviceAsker::Reply;
    // A question as every family's driver asks one (device_asker.h), and what this driver does with it
    // beside that.
    struct Ask : DeviceAsker::Ask {
        Ask();
        bool vital = true; // unanswered, the controller counts as away
        // A detail of how it is (its sensors, its version, where it keeps them): one the account may be refused while
        // the session is honoured. Never its computer itself, nor its root.
        bool detail = false;
        // It changes something on the server: it goes only under the session under which the computer was last
        // found to be this one's (another server at the address does not know that session).
        bool command = false;
        // A command: the place of the computer it was decided for, as the read that decided it found it. It goes only
        // where the last judgement of which server answers, under its session, was of that very place; else, where a
        // number is kept for the server, the controller's list of computers is read anew and its computer judged where
        // it is now, and where that is another place, nothing is sent (outside review 2, 3.1: after a second sign-in
        // the computer was found at its new place, and the command went to the old one). One that names none is never
        // sent.
        QString decidedFor;
        // ...and where the judgement that lets it go rests on its computer being the only one its controller lists (it
        // gives no number), a list read at or after this moment (this driver's clock) counts as read for it: the
        // press's own, read as it began; -1: none read before it is asked, so the list is read anew right before it
        // goes (outside review 2, 3.3: "listed alone" was taken from a list up to ten minutes old).
        qint64 listedFrom = -1;
        // Told each time just before it is handed to its line (after any sign-in or asking of which server answers it
        // waited for, and again where it is asked again after a 401): an error, and it is not sent, and answered with
        // it (a start into BIOS setup's queued mark, which must be written down first: review cx2 of outside review 2,
        // L2 and L3). None: it goes.
        std::function<std::optional<base::Error>()> goingOut;
        // A command: what its computer, read anew right before it goes, must still show (an error where it does not:
        // it is not sent, and answered with it). Looked at on every read of which server answers before it goes, and
        // where the controller refused it with a 401, that read is made under the new session before it is asked again
        // (a restart into BIOS setup: the server's power and its boot override, as the read right before the first
        // try; the second re-check of the outside review of 0.2.1, r1.1; and the change of the override and its
        // clearing, as the read before theirs showed it: the seventh re-check, x1.7). Told whether that read is the one
        // made after such a 401 (`afterARefusal`), or one made before its first try (eighth re-check, N2). None: as
        // ever.
        std::function<std::optional<base::Error>(const QJsonObject& computer, bool afterARefusal)> stillAsDecided;
        // A command held to what its computer still shows: the If-Match it goes with (empty: none), where that is the
        // mark of the read it was decided on. Where it was refused with a 401, and its computer is read anew and looked
        // at again before it is asked again, the mark that read gave goes in its place, and is kept here, so that
        // whoever counts what a 412 or 428 refused counts the mark that went; "*" stays, and so does a mark where that
        // read gave none (the outside review of 0.3.0, part B, z1.4: the first read's mark, or none, went after a read
        // that gave one). A read made before its first try leaves the mark it was decided on: that read may be looked
        // at less strictly (`afterARefusal` false), and only that mark holds it to what was decided on since (Z2).
        // None: its headers go as they are.
        std::shared_ptr<QByteArray> markOfItsRead;
        // Answered by then (this driver's clock), or not at all (0: whenever). Never sent at or after it; where it is
        // no command, its answer held to what is left of it when it goes; and where a sign-in, the read of which
        // server answers before a command, or the same question asked again after a 401 would take it past that, it
        // is answered then as too late (tooLateCode), and nothing of it goes after. A command already out is waited
        // for as ever (outside review of the fuzz work, round 3, L3 and L4).
        qint64 by = 0;
    };
    // What a question with a time (Ask::by) came to: answered once, and whether it is out on its line just now.
    struct Held;
    struct Tries {
        bool signedInAgain = false; // signed in anew after the controller refused the session
        int asked = 0;              // times which server answers was asked before a command (MOST_ASKED)
        bool refused = false;       // a command the controller answered 401 under its session (not done)
        std::shared_ptr<Held> held; // (where it has a time)
        bool listedAnew = false;    // a command: its controller's list read anew for it, and its computer judged
        quint64 askedAs = 0;        // the number it went by, the last time it went (ReadAt::asked)
    };
    // What a question with a time is answered with where its time is over before it could go: never sent.
    static constexpr const char* tooLateCode = "too_late";
    static base::Error tooLate(bool command);
    struct Pressing;
    struct Setup;
    struct WayAsking;
    struct WebSignIn;
    class HeldWebSession;
    // The session it was given: its token, and where to sign out of it again (none: nowhere).
    struct Session {
        QByteArray token;
        QString place;
    };
    struct Identifying;
    struct SignInOut;
    struct FanWalk;
    struct ImageWalk;
    // Where this controller keeps the server, its chassis and itself (the web's `_find`), and its root.
    struct Places {
        QJsonObject root;
        QString system;
        QString chassis;
        QString manager;
        // Where its chassis keeps its sensors: the older shape (thermal), or the newer (metrics, fans).
        QString thermal;
        QString metrics;
        QString fans;
        // Its UpdateService, where its firmware inventory is (none: it names none).
        QString update;
        // Its controller lists this computer alone (one member, and no more said of the list): only then does one that
        // gives no number pass for the card's (judge; outside review of 0.2.0, 5.2).
        bool alone = false;
        // ...and it says it lists several (redfish::listsSeveral): only then is that kept of it (judge; z1.2).
        bool several = false;
    };
    // The computer the card is for as its controller lists it (whichComputer): its place, whether it is listed alone,
    // and when that list was read (this driver's clock: what a command's Ask::listedFrom is held to, outside review 2,
    // 3.3).
    struct Listed {
        QString place;
        bool alone = false;
        qint64 at = 0;
        bool several = false; // (the list says it has several: redfish::listsSeveral)
    };
    struct ComputerSearch;
    // A fan of the newer shape as last read: when (this driver's clock), and the fan (none: what is there is
    // no fan that is fitted).
    struct FanRead {
        qint64 at = 0;
        std::optional<redfish::Fan> fan;
    };
    // What a sign-in came to, as SignInPacing was told it: in, refused, neither yes nor no (an answer of
    // another kind, or none after it went out), or not sent at all.
    struct SignInCame {
        enum class Kind { In, Refused, Neither, NotSent };
        Kind kind = Kind::NotSent;
        Session session;
        base::Error why;
        bool compared = false; // the controller's number was compared just before it
        QJsonObject root;      // its root, read on the sign-in's own line just before it (none: not read)
        int attempt = 1;       // the sign-in's line: the first, or the one made after the first was gone
    };
    // Reads what came of a sign-in that was out (`out`), and tells the pacing so: for this driver, and for
    // one that was let go of while it was out.
    // `late`: its driver was let go of meanwhile. What came to nothing then is noted only while something
    // still stands for that password: another driver may have been let in with it since.
    static SignInCame cameOf(const SignInOut& out, const base::Result<Reply>& reply, bool late);
    // What came of a sign-in that was out when its driver was let go of: told to the pacing, and a
    // session it brought given back.
    static void cameAfterwards(const std::shared_ptr<SignInOut>& out, const base::Result<Reply>& reply);

    qint64 now() const { return m_clock.elapsed(); }
    void later(std::function<void()> what);

    // The session to ask with: signs in where that is needed and allowed.
    void withToken(std::function<void(base::Result<QByteArray>)> done);
    // `attempt`: the first line, or the second, made where the first was gone before the password could go on it.
    void signIn(int attempt = 1);
    // The line which controller answers was asked on is gone before the password went on it (outside review of 0.2.0,
    // 5.4): asked once more on a new line; where that one goes too, nothing is sent, and that is said.
    void signInLineGone(int attempt);
    // Another driver of this controller has the same password out, and nothing else stands: what it comes to is
    // waited for, and then looked at again; and whether that may be done now.
    void afterTheOtherSignIn();
    bool mayWaitForTheOther() const;
    // Its service root read with no session before the password goes, on the line the sign-in then goes on: refused
    // where it is no Redfish service root ("bad_response", also where no number is kept: outside review of 0.2.0,
    // 5.1); and where the controller's number is kept, its number compared (the web's `_same_controller`): whether it
    // was compared, and whether the root's answer said that its line ends with it (the password, which goes only on
    // that line, cannot go then: 5.4).
    void sameController(DeviceAsker& line, std::function<void(base::Result<bool>, bool lineEnds)> done);
    void sendSignIn(DeviceAsker* line, bool compared, int attempt);
    // Its service root, which anybody may read, read on `line` with no session; "bad_response" where what
    // answered is no service root just then; and whether its answer said that its line ends with it.
    void askRoot(DeviceAsker& line, bool vital, std::function<void(base::Result<QJsonObject>, bool lineEnds)> done);
    void signInCame(const SignInCame& came);
    void signedIn(const base::Result<QByteArray>& token);
    SignInPacing& pacing() const;
    SignInPacing::Mark offered() const;
    // The sessions it gives to this password, as the pacing keeps a controller's refusing them (road "session").
    SignInPacing::Mark sessionsGiven() const;
    SignInPacing::Steps steps() const;
    // What stands against offering the password now, noted by any driver of this controller: a no, a sign-in that
    // came to nothing; and the sessions it gives refused again and again.
    std::optional<base::Error> heldSignIn() const;
    std::optional<base::Error> heldSessions() const;
    // A sign-in came to neither yes nor no (`why`), and was held back as such: said as what stands.
    void heldBackAfter(const SignInPacing::Mark& mark, const base::Error& why);
    // The controller showed the certificate it is known by, on one of this driver's lines: said once.
    void showed(const QByteArray& der);

    // One question under the session, signed in once more where the controller refused it.
    void request(const Ask& question, std::function<void(base::Result<Reply>)> done);
    void request(const Ask& question, std::function<void(base::Result<Reply>)> done, Tries tries);
    // A command that is not to go on the judgement that stands (Ask::decidedFor, Ask::listedFrom): its controller's
    // list read anew, its computer judged where it is now, and the command asked again where that is the place it was
    // decided for; else nothing sent, and said.
    void askAgainBefore(const Ask& question, std::function<void(base::Result<Reply>)> done, const Tries& tries);
    // A resource of the controller's at `path`: a detail where it is not vital (`detail`, Ask), or as said.
    void read(const QString& path, bool vital, std::function<void(base::Result<QJsonObject>)> done);
    void read(const QString& path, bool vital, bool detail, std::function<void(base::Result<QJsonObject>)> done);
    // ...answered by `by` (Ask::by; 0: whenever).
    void read(const QString& path, bool vital, bool detail, qint64 by,
              std::function<void(base::Result<QJsonObject>)> done);
    // The first member of a collection the controller points to; empty where it lists none of its own.
    void firstOf(const QJsonValue& collection, bool vital, std::function<void(base::Result<QString>)> done);
    void finish(const std::shared_ptr<Identifying>& asking, const base::Result<Identity>& result);

    // Where it keeps things, found once every so often (placesFreshMs); `anew`: found anew now, whatever was found
    // before (a press, and a command asked again which server answers: outside review 2, 3.2 and 3.3).
    void find(std::function<void(base::Result<Places>)> done);
    void find(bool anew, std::function<void(base::Result<Places>)> done);
    // Which of the computers its controller lists is the card's (`root`: its root): the only one; of several, the one
    // that gives the number kept for it, read in turn (the first few), else the first, which the judge then refuses;
    // and none where more than one gives that number (sameNumberTwice, outside review 2, 3.2).
    void whichComputer(const QJsonObject& root, std::function<void(base::Result<Listed>)> done);
    void nextComputer(const std::shared_ptr<ComputerSearch>& search);
    // (`listedAt`: when its controller's list of computers was read, which stamps what is found: m_placesAt.)
    void placesOf(const QJsonObject& root, const QString& system, bool alone, bool several, qint64 listedAt,
                  std::function<void(base::Result<Places>)> done);
    void sensorPlaces(const std::shared_ptr<Places>& places, std::function<void()> done);
    // Every temperature and every fan, in whichever shape this controller has them: a detail of how it is.
    void sensors(const Places& places, std::function<void(QList<redfish::Temperature>, QList<redfish::Fan>)> done);
    void nextFan(const std::shared_ptr<FanWalk>& walk);
    // What rarely changes about the controller: its version (the web's `_itself`).
    void itself(const Places& places, std::function<void(QString version)> done);
    // Its version as its manager (read: `manager`, at `own`) says it; where it says none at all, out of its firmware
    // inventory (the web's `_inventory_version`). `mine`: whether what was just read came under the session its
    // server was judged under (what came under another is no answer).
    void versionOf(const QJsonObject& manager, const QString& own, const QString& update,
                   const std::function<bool()>& mine, std::function<void(QString version)> done);
    void nextImage(const std::shared_ptr<ImageWalk>& walk);
    // How it is when a look found no server to show: in what words, and whether the last good look stands.
    void lookFailed(const base::Error& why);
    void lookFailedAs(const base::Error& why);
    // `hiccup`: what is said is the last good look, left standing for one of its moments (looked at again sooner).
    void lookOver(Status status, bool hiccup);
    // Whether it is there at all, while nothing that needs a sign-in is asked (the web's `_gone_meanwhile`); then
    // the look is said as `why`, or as what found it gone.
    void stillThere(const base::Error& why);
    std::optional<base::Error> heldBack() const;
    // When a question was asked (each time it goes, again after a 401 too), and when its answer came: both on one count
    // of this driver's, raised at each (m_asks). Of two reads, the one asked after the other's answer came is the later
    // one for certain; which of two that were out together the board answered later, nothing says (the outside review
    // of 0.3.0, part B, z1.5).
    struct ReadAt {
        quint64 asked = 0;
        quint64 answered = 0;
    };
    // What comes with a computer read and judged: the session it was judged under (whatever was signed in since),
    // the mark the controller put on its state (redfish::markOf; empty: none), and when it was read.
    struct Checked {
        QByteArray token;
        QByteArray mark;
        ReadAt at;
    };
    // The computer at `place`, read and judged by the number it gives for itself under that very session; where `by`
    // is given (this driver's clock; 0: as any question), held to that: its question (Ask::by), and the judge's own
    // read of the controller's number after it (judge, controllerUnder).
    void checkedRead(const QString& place, bool vital, std::function<void(base::Result<QJsonObject>, Checked)> done);
    void checkedRead(const QString& place, bool vital, qint64 by,
                     std::function<void(base::Result<QJsonObject>, Checked)> done);
    // Whether the server that answered under `token` is the one this driver is for, by the number its computer
    // gave there (`seen`, empty: none) and its controller's (the web's `_judge`); `place`: where that computer is.
    // `by`: where given, the reads it makes are held to that time (checkedRead's; outside review of the fuzz work,
    // round 3, L3).
    void judge(const QString& seen, const QByteArray& token, const QString& place,
               std::function<void(base::Result<void>)> done, qint64 by = 0);
    // The controller's number as the controller that made the session `token` says it: its root's, where its
    // manager, read under that session, names the same; and whether that could be asked under it. `by`: as judge's.
    void controllerUnder(const QByteArray& token, std::function<void(const QString& found, bool asked)> done,
                         qint64 by = 0);
    // Another server answers at its address: said from now on, until this one answers again; its console let go of
    // (letGoOfTheScreen).
    base::Error another(const base::Error& why);
    // Its server was found to answer under `token`, its computer at `place`; `alone`: by its being the only computer
    // its controller listed, as it gave no number (m_checkedPlace and the rest).
    void judgedAt(const QByteArray& token, const QString& place, bool alone);
    // Whether the answer just handed over came under the session its server was last judged under: what was read
    // under another (signed in anew meanwhile, maybe at another controller) is not taken for this server's.
    bool underJudged() const { return !m_checkedToken.isEmpty() && m_answeredToken == m_checkedToken; }

    // The press of a button: which server answers and what it is to do, by one read of its computer (again after its
    // choices were read on a page of their own, 6-F3); the kinds of it that would do what is wanted, as the resource
    // (its computer, or its controller) offers them; the command, sent only among that resource's own actions (6-F1);
    // what came of it; whether it was carried out.
    void decide(const std::shared_ptr<Pressing>& pressing, const Places& places);
    void offer(const std::shared_ptr<Pressing>& pressing, const QJsonObject& resource, QLatin1StringView action,
               const QString& place, const QStringList& wanted, const Places& places);
    void press(const std::shared_ptr<Pressing>& pressing, const QString& target, const QString& kind);
    void carriedOut(const std::shared_ptr<Pressing>& pressing, qint64 until, const QString& seen);
    void pressed(const std::shared_ptr<Pressing>& pressing, const base::Result<Done>& result);
    // Its light switched: the change, shown the mark of the state it was decided on, or (`meant`) said to be meant
    // whatever the state.
    void light(const std::shared_ptr<Pressing>& pressing, const QString& place, const QJsonObject& change,
               const QByteArray& mark, bool meant);
    // Something was done to it: what its card says is old now, and it is looked at again at the moments after.
    void followUp();
    // Its card's question answered Yes (act "its_server"): the computer at its place read and judged once more, on its
    // controller's list read anew, and where it still gives the number the card asked about, that number taken for the
    // card (knownAs), with its controller's; else nothing taken.
    // (answeredOf: the number its box asked about, as the card's status said it: Status::askedAbout.)
    void takeItsNumber(const std::shared_ptr<Pressing>& pressing, const QString& answeredOf);
    // ...and answered No (act "not_its_server"): that place refused from now on, kept with the card (ServerPlace among
    // several), until the card is changed with its password typed. Taken while the card asks, and of any number it
    // asked about while this driver lived (`m_askedOf`) once it asks no more: its box may stand open while the
    // computer goes off (review cx2-3, M-a).
    void notItsServer(const std::shared_ptr<Pressing>& pressing, const QString& answeredOf);

    // Start into BIOS setup, in steps (redfish_setup.cpp): the computer read and judged, and what goes out planned
    // (`meant`: the change is sent as meant whatever the state); the override set, and seen set; the restart; the
    // start watched until the server has taken the override, or the press's time is over; the override cleared again
    // (`left`: nothing where it was, else what is to be said of it); the press's end.
    // `askedOn`: the power its question was asked in (Action::askedOn), which the power read right before the change is
    // held to; nothing: decided by that read alone.
    void startIntoSetup(const std::shared_ptr<Pressing>& pressing, std::optional<bool> askedOn);
    void setupRead(const std::shared_ptr<Setup>& setup, bool meant);
    void setTheOverride(const std::shared_ptr<Setup>& setup, const QByteArray& mark, bool meant);
    void lookForTheOverride(const std::shared_ptr<Setup>& setup, qint64 until);
    // The task of a change the controller only queued, looked at `place` until it ends, until `until` and `looks` more
    // times at the most (D1): the computer read before each look (followTheTask), then the task looked at
    // (lookAtTheTask), each held to what is left of the time.
    void followTheTask(const std::shared_ptr<Setup>& setup, const QString& place, qint64 until, int looks);
    void lookAtTheTask(const std::shared_ptr<Setup>& setup, const QString& place, qint64 until, int looks);
    // A read before the restart showed qKVM's own override kept for every boot: cleared, and nothing restarted.
    void keptForEveryBoot(const std::shared_ptr<Setup>& setup);
    // The followed task failed, or its monitor answered an error (`failure`, as the press says it): cleared, and
    // nothing restarted; but an override that stood before the press and still shows is restarted into, `note` said
    // beside it.
    void failedAfterAll(const std::shared_ptr<Setup>& setup, const QString& failure, const QString& note);
    // The server restarted (or switched on) into its setup: its power read anew first, and the command sent only where
    // it is still as the press decided it (sendTheRestart; the outside re-check of 0.2.1, n1.1), and its override
    // still the one this press set (the second re-check of the outside review of 0.2.1, r1.1).
    void restartIntoSetup(const std::shared_ptr<Setup>& setup);
    void sendTheRestart(const std::shared_ptr<Setup>& setup);
    // Why the restart is not to go, by its computer as read right before it (its power, its boot override); nothing:
    // it goes. Notes what that read shows on the press, as every read after its change does (what it shows of another
    // tool's override is kept in mind before: keepInMind).
    std::optional<base::Error> notToRestart(const std::shared_ptr<Setup>& setup, const QJsonObject& computer);
    // What a read of a computer shows of its boot override is kept in mind by every press under way at that place whose
    // change may have gone out (Setup::keepInMind): the press's own reads do so themselves, and so do the discovery's,
    // which reads the same computer anew after a 401 (placesOf, nextComputer; the seventh re-check of the outside
    // review of 0.2.1, t1.2). `at`: when it was read, which is what tells the later of two (z1.5).
    void keepInMind(const QString& place, const QJsonObject& system, const ReadAt& at);
    // Whether the clearing is not to be sent over what this read of the computer shows, and what is then said of the
    // override (`left`: nothing where there is nothing to clear). Nothing at all: it is to be sent. Asked of the
    // clearing's own read, and of the read made anew where the clearing is asked again after a 401 (x1.7), once it was
    // kept in mind.
    std::optional<std::optional<QString>> notToClear(const std::shared_ptr<Setup>& setup, const QJsonObject& computer);
    // ...and the press ended for that: nothing sent, the override cleared where it is this press's, and said.
    void refuseTheRestart(const std::shared_ptr<Setup>& setup, const base::Error& why);
    // Its time over before the restart went: nothing sent, the override cleared, and said.
    void tooLateToRestart(const std::shared_ptr<Setup>& setup);
    void watchTheStart(const std::shared_ptr<Setup>& setup);
    void setupEnds(const std::shared_ptr<Setup>& setup);
    void clearTheOverride(const std::shared_ptr<Setup>& setup, std::function<void(std::optional<QString> left)> then);
    // ...after the controller refused it (412, 428) `refusals` times, the last for the mark `refused`: read and looked
    // at again, and sent shown the fresh mark, "*" only for that very mark, none, or a second refusal, as the change is
    // (setTheOverride; outside review of 0.2.0's Redfish fixes, L9).
    void clearTheOverride(const std::shared_ptr<Setup>& setup, const QByteArray& refused, int refusals,
                          std::function<void(std::optional<QString> left)> then);
    void clearShown(const std::shared_ptr<Setup>& setup, qint64 until,
                    std::function<void(std::optional<QString> left)> then);
    void setupOver(const std::shared_ptr<Setup>& setup, const base::Result<Done>& result);
    // From here on what comes of `pressing` may have been done: a driver let go of says so.
    static void sentFor(const std::shared_ptr<Pressing>& pressing);
    // Whether a start into BIOS setup under way may have set the override.
    bool anOverrideMayBeSet() const;
    // What may be left of a start into BIOS setup, kept beside the settings (setup_overrides.h, review 4's MEDIUM 1):
    // where; the moment `ms` of this driver's clock on the PC's; the change can go out now, so noted until the press
    // can do nothing more; at a press's end, let go of where it was seen off with nothing of it still on its way, else
    // left standing until a change of its can no longer come; a look that shows the override off.
    SetupOverrides& overrides() const;
    QDateTime wallAt(qint64 ms) const;
    // Whether the note is written down: the change goes out only where it is (outside review of 0.1.2, C6); and
    // whether there was no room for it at all (SetupOverrides::Noted::full).
    [[nodiscard]] SetupOverrides::Noted noteMayBeSet(const std::shared_ptr<Setup>& setup);
    // The controller queued its change, or may have: its record marked so at once (SetupOverrides::markQueued), and
    // whether it is written down, which the press says where it is not (outside review of 0.2.0, area 5, MEDIUM 5.9).
    void markTheQueue(const std::shared_ptr<Setup>& setup);
    // ...and the mark this press put on as its change went taken off again: its answer said the change was not queued
    // (made, refused, or never sent: outside review 2, 3.5).
    void unmarkTheQueue(const std::shared_ptr<Setup>& setup);
    void settleTheNote(const std::shared_ptr<Setup>& setup);
    void lookedAtTheOverride(const QJsonObject& system);
    // This driver is let go of: each start into BIOS setup under way is over, its press told that the override may be
    // set where it may, and that override handed to the goodbyes to be cleared on the way out. True: one was, and this
    // driver's session is given back after it.
    bool handTheSetupsOver();

    // The way into its console, in steps (redfish_console_way.cpp): whether it has one; which server answers (asked
    // through `asked` of its moments); its web page's sign-in, and what came of it, also where its driver was let go
    // of while it was out; the pass; and an asking that ends without a way, its web page left on the way out.
    SignInPacing::Mark webOffered() const;
    void hasConsole(const std::shared_ptr<WayAsking>& asking);
    void whichServerForTheConsole(int asked, const std::function<void(std::optional<base::Error>)>& then);
    void webSignIn(const std::shared_ptr<WayAsking>& asking);
    // Its web page's sign-in with this password is out, another driver's or another asking's of this one, and nothing
    // else stands: what it comes to is waited for, and then the asking is asked through again; and whether that may be
    // done now.
    void afterTheOtherWebSignIn(const std::shared_ptr<WayAsking>& asking);
    bool mayWaitForTheOtherWeb() const;
    void webSignInCame(const std::shared_ptr<WayAsking>& asking, const base::Result<QByteArray>& session);
    static base::Result<QByteArray> webCameOf(const WebSignIn& out, const base::Result<Reply>& reply, bool late);
    void consolePass(const std::shared_ptr<WayAsking>& asking);
    void askThePass(const std::shared_ptr<WayAsking>& asking);
    // The web page's line which controller answers was asked on is gone before the password or the pass's question
    // went on it (outside review of 0.2.0, 5.4): `again` once more, on a new line; where that one goes too, no way.
    void wayLineGone(const std::shared_ptr<WayAsking>& asking, const std::function<void()>& again);
    // A new line of its web page for `asking`, the one before let go of (where no web sign-in of it is out on it).
    void freshWayLine(const std::shared_ptr<WayAsking>& asking);
    void wayHanded(const std::shared_ptr<WayAsking>& asking, ConsoleWay way);
    void noWay(const std::shared_ptr<WayAsking>& asking, const base::Error& why);
    // This driver is let go of: every asking under way is told "stopped", and what it holds of its web page given back.
    void letGoOfTheWays();
    // A session this driver lets go of (it is let go of itself, or the controller refused it): given back.
    void giveBack(const Session& session);
    void answered();
    base::Error failed(const base::Error& error);

    Where m_where;
    // Its password, for as long as it signs in with it: its own, written over when it goes (wiped.h; from the outside
    // review, F5).
    SecretText m_password;
    Pace m_pace;
    DeviceAsker m_asker;
    QElapsedTimer m_clock;

    Session m_session;
    bool m_signingIn = false;
    // The sign-in that is out, on its own line; none when none is.
    std::shared_ptr<SignInOut> m_signInOut;
    // Which server answers: the mark it is known by; the session of the last answer, and the one under which
    // its computer was last found to be this one; the sessions signed in right after its controller's number
    // was compared (or under which it was taken), the last few; the controller's number as read under a
    // session, and that session; another server found at its address, said until this one answers again.
    QString m_machine;
    QByteArray m_answeredToken;
    // The count every question and every answer is numbered on, and the last answer's (ReadAt; z1.5): read by whoever
    // is handed that answer, before anything else runs, as the session of it is.
    quint64 m_asks = 0;
    ReadAt m_lastAnswer;
    QByteArray m_checkedToken;
    // ...and of that judgement: the place of the computer it was of; whether it rests on that computer being the only
    // one its controller listed (it gave no number); and when that list was read (this driver's clock; -1: none). A
    // command goes only on these (Ask::decidedFor, Ask::listedFrom; outside review 2, 3.1 and 3.3).
    QString m_checkedPlace;
    bool m_checkedAlone = false;
    qint64 m_checkedListedAt = -1;
    // ...and that judgement let reads go and nothing else: a card known by its controller alone whose computer, where
    // it was taken, gives a number of its own now (`m_offered`), which its card asks about (the owner's decision of
    // 2026-11-22, asksWhetherItsServer; its Yes, takeItsNumber).
    bool m_checkedAsking = false;
    std::optional<QString> m_offered;
    // ...and the numbers its card asked about while this driver lived, the last few: a No of one of them is taken once
    // the card asks no more (notItsServer; review cx2-3, M-a). Let go of by a Yes, which takes a number for the card.
    QStringList m_askedOf;
    QList<QByteArray> m_controllerTokens;
    std::optional<std::pair<QString, QByteArray>> m_rootSeen;
    // Its root as read on a sign-in's own line just before the password went (for the sign-in to take along), and
    // with the session that sign-in brought: what its controller's number is taken from under that session.
    QJsonObject m_rootBeforeSignIn;
    std::optional<std::pair<QJsonObject, QByteArray>> m_rootOfSession;
    std::optional<base::Error> m_other;
    // Where its computer was last found by the number kept for it, and whether its controller was seen to list several
    // (ServerPlace: from the card, then as found): one that gives no number at another place, or of a controller seen
    // to list several, is not taken for it (outside review of 0.2.0, 5.2, and of its Redfish fixes, M1).
    ServerPlace m_serverPlace;
    std::optional<Places> m_places;
    qint64 m_placesAt = 0;
    bool m_toldItsCertificate = false;
    QList<std::function<void(base::Result<QByteArray>)>> m_waitingForToken;
    // What came of the last sign-in of this driver's that let it nowhere, in its own words, and the hold
    // it noted then as the pacing kept it: heldSignIn says those words while that very hold stands.
    std::optional<base::Error> m_signInError;
    std::optional<SignInPacing::Kept> m_heldAs;
    // The hold this driver noted when the controller refused the session it had just given, as the pacing kept it.
    std::optional<SignInPacing::Kept> m_sessionsHeldAs;
    // The places it refused this account under a session it honours: not asked again until where it keeps things is
    // found anew.
    QSet<QString> m_refusedPlaces;

    // How it was found: the last look that worked, and when (said again, for a while, by a look that fails
    // for one of its moments: hiccup); a critical fault it reported, when and where; its version, and when it
    // was asked; the fans of the newer shape as last read, by place, in the controller's order.
    std::optional<Status> m_good;
    qint64 m_goodAt = 0;
    bool m_hiccup = false;
    qint64 m_statusAt = 0;
    std::optional<qint64> m_faultAt;
    QString m_faultWhere;
    QString m_version;
    std::optional<qint64> m_versionAt;
    QList<QString> m_fanOrder;
    QHash<QString, FanRead> m_fansRead;
    qint64 m_heardAt = -1;

    int m_failures = 0; // attempts in a row that found it away
    qint64 m_downUntil = 0;
    std::optional<base::Error> m_downError;
    std::optional<qint64> m_lastOkAt;

    std::optional<Status> m_status;
    bool m_looking = false;
    // The presses of buttons under way, and the moments it is to be looked at again after one (FOLLOW_UP).
    QList<std::shared_ptr<Pressing>> m_pressing;
    // The starts into BIOS setup under way.
    QList<std::shared_ptr<Setup>> m_setups;
    QList<qint64> m_followUpAt;
    // The askings for a way into its console under way; whether it has a console (none: not asked yet); whether its
    // firmware lets a console reconnect (none: not asked yet); its web page's sign-in that is out, one a driver, and
    // the askings that wait for what it comes to.
    QList<std::shared_ptr<WayAsking>> m_wayAsked;
    std::optional<bool> m_hasConsole;
    std::optional<bool> m_completeFirst;
    std::shared_ptr<WebSignIn> m_webSignInOut;
    QList<std::shared_ptr<WayAsking>> m_afterTheWebSignIn;

    // Its server's screen (redfish_screen.cpp): made when it is first wanted, and what it showed handed to every
    // live of it; why it is not shown, and until when. It goes first as the driver goes, its console's goodbye
    // said on a line the program keeps until it has gone: at the program's end while the loop still runs
    // (main.cpp sends the deferred deletions before it waits for the goodbyes; plan-m7 1b-i, item 14). AMI's console
    // (ServerScreen), or OpenBMC's where its manager announces one (RfbScreen): which, by what its manager said last;
    // one made before the controller turned out the other is let go of, every live of it ended.
    ServerConsole& screen();
    // What its manager said: whether it runs OpenBMC with a console (where it is), and that it was read at all.
    void controllerSaid(const QJsonObject* manager);
    // A way into OpenBMC's console (the web's rfb_socket): under the session its computer was found to be this one's
    // under, which server answers asked first where a number is kept; the session's token is the way in.
    void rfbWay(std::function<void(base::Result<RfbScreen::WayIn>)> done);
    // Why AMI's web page is not offered the password for a console: the controller is OpenBMC's, or what it is has not
    // been read yet and its root does not say it is AMI's (the web's _openbmc_known).
    std::optional<base::Error> notAmisConsole() const;
    // It is known to have no console this program reads.
    bool noConsoleHere() const;
    void shownOnTheScreen(const bmc::aspeed::Picture& picture, std::span<const bmc::aspeed::Rect> changed);
    void notedOnTheScreen(const base::Error& why);
    std::optional<base::Error> noScreen() const;
    bool hasScreen() const;
    // What keeps its screen, its keys and its texts from it, whatever its console could do: another server at its
    // address, or a computer its card asks about (review cx2-2 of outside review 2, M1); none where nothing does. And
    // where its card begins to ask: its console let go of, a turn of the loop later, with every live and typing of it;
    // and so where it is told No, or another server is found at its address (letGoOfTheScreen, in `why`, whatever is
    // judged before that turn). A live's keys and mouse are held by it meanwhile (openLive).
    std::optional<base::Error> keptFromTheScreen() const;
    void askingFromNow();
    void letGoOfTheScreen(const base::Error& why);
    void typeOnTheScreen(const Action& what, std::function<void(base::Result<Done>)> done);
    std::unique_ptr<ServerConsole> m_screen;
    bool m_screenIsRfb = false;
    std::shared_ptr<LeftDown> m_leftDown = std::make_shared<LeftDown>(); // (keepWith)
    QString m_rfbConsole;           // where OpenBMC's console is, as its manager announces it; empty: none
    bool m_controllerKnown = false; // its manager was read (or it lists none)
    bool m_isOpenBmc = false; // its manager says it runs OpenBMC (its console is RFB or none, never AMI's web page)
    QList<QPointer<ServerLive>> m_lives;
    std::optional<base::Error> m_noScreen;
    qint64 m_noScreenUntil = 0;
    // The frames it showed, and the card's still last made: of which frame, at which width.
    quint64 m_framesShown = 0;
    struct MadeStill {
        quint64 frames = 0;
        int tier = 0;
        QByteArray picture;
    };
    std::optional<MadeStill> m_still;
};

} // namespace qkvm::core
