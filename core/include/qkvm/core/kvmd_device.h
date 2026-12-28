#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QSize>
#include <QSslConfiguration>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include <qkvm/base/result.h>
#include <qkvm/core/awake_line.h>
#include <qkvm/core/board_holds.h>
#include <qkvm/core/device_asker.h>
#include <qkvm/core/kvm_times.h>
#include <qkvm/core/kvmd_answers.h>
#include <qkvm/core/kvmd_codes.h>
#include <qkvm/core/kvmd_console_line.h>
#include <qkvm/core/kvmd_stream.h>
#include <qkvm/core/own_device.h>
#include <qkvm/core/own_media.h>
#include <qkvm/core/power_light.h>
#include <qkvm/core/server_types.h>
#include <qkvm/core/sign_in_pacing.h>
#include <qkvm/core/tls.h>
#include <qkvm/core/wiped.h>

class QNetworkReply;

namespace qkvm::core {

// The line keys go on, with the read of the KVM's switch before them, on a thread of its own (kvmd_device.cpp).
struct KvmdKeysLine;

// What a driver of a KVM of the wall leaves for the next one of the same KVM (LocalWall keeps it, as a JetKVM's
// JetKvmKept): that the KVM showed a driver of it several inputs (the web's _shown_several, web 0.3.2, carried to the
// client that takes over from one of the same KVM), by where it is and what it is known by
// (KvmdDevice::keptKey). A driver at another address, or under another certificate, may speak to another KVM, and
// takes nothing of it. On the interface thread.
struct KvmdKept {
    QByteArray shownSeveralBy; // the KVM that showed several, by its key; empty: none did
    // The KVM another computer came onto the screen of, and whose video no look has said since (KvmdDevice::
    // m_videoUnknownFrom), by its key; empty: none is. The next driver of it goes on without the word of its video, as
    // the one before did, so that a short press of the power button stays refused for it too (the fifth re-check of the
    // outside review of 0.2.1, v2.6: a password edit made a driver that took the board's "off" for a witness).
    QByteArray videoUnknownBy;
    // The KVM whose power light was found not to be wired to its board (PowerLight), by its key; empty: none was. The
    // next driver of it goes on with that, so that a machine whose screen is dark by then is not taken for one that is
    // off after a password edit. Not kept across a start.
    QByteArray lightNotWiredBy;
    // The KVM that was let go of last (it had shown several, and said long enough since that it has none), by its key,
    // and when, by the drivers' clock (KvmdDevice::sharedNow): its switch is asked at every look for a while after
    // (Pace::letGoWatchedMs). Empty: none was.
    QByteArray letGoBy;
    std::optional<qint64> letGoAt;
    // kvmd's word that the KVM kept as shownSeveralBy has no switch, as this program watched it (the ten minutes that
    // let it go, Pace::noSwitchLetsGoMs, count it: KvmdDevice::heardTheSwitch): how long it was watched before the
    // stretch of reads under way, summed over this run and the runs before (the wall's, from the file, at a start:
    // SeveralInputsSeen); and that stretch, since when and when last heard, by the drivers' clock, in this run alone (a
    // start ends it). None, and 0: not watched since anything else was said.
    qint64 noSwitchWatched = 0;
    struct Stretch {
        qint64 since = 0;
        qint64 heard = 0;
    };
    std::optional<Stretch> noSwitchStretch;
    // All of it watched: before the stretch and in it.
    qint64 noSwitchWatchedNow() const
    {
        return noSwitchWatched + (noSwitchStretch ? noSwitchStretch->heard - noSwitchStretch->since : 0);
    }
    // Told where shownSeveralBy or kvmd's word of no switch changes, with what is kept now (the wall keeps it across a
    // start, by the KVM's id: SeveralInputsSeen); none: nobody is.
    std::function<void(const KvmdKept& now)> changed;
    // The key (KvmdDevice::keptKey) of the driver last made with this (keepWith): a driver let go of that sees
    // several inputs late tells it here only where the key it was for is that one (KvmdDevice::retire).
    QByteArray currentKey;
};

// One KVM of this PC's own wall that runs kvmd (PiKVM, GL.iNet Comet), spoken to by the program
// itself (SPEC.md section 6.3): signing in, how it is, a picture of its screen, its live picture,
// and what is done to it. What the server's driver does for a QKVM server (../app/qkvm/kvm.py),
// this does here, and answers in the same words: a card cannot tell which of the two it shows.
//
// On the interface thread. A call comes back at once; what it asked for is handed to `done` later,
// on the same thread, exactly once, unless the device is gone by then. Whoever is handed something
// does not end the device there and then: it is ended a turn of the loop later (deleteLater), since
// what handed it over is in the middle of its work.
//
// Towards the KVM (SPEC.md section 8):
// * Over HTTPS it is one of two: one whose certificate Windows trusts for its name, or one that
//   shows exactly the certificate it is known by. That is looked at when the two have agreed on
//   how to speak and before a byte of a question goes out. A KVM that is neither hears nothing:
//   no password, no session.
// * It is spoken to straight, whatever proxy this PC uses for the web, and is followed nowhere: a
//   KVM that answers "go there" has given an answer that is none. But where its plain address sends
//   everybody on to HTTPS at the same host (a web server before kvmd once HTTPS is its only way in),
//   that is said, with that address ("https_only", kvm::httpsOnly; web 0.3.2): asked first with no
//   password before a sign-in, so that none goes the plain way to be sent on; at a sign-in all the
//   same, held back as one that came to neither yes nor no; and of any question after it.
// * Every answer has a limit on its size and on its time (a sign-in's is longer: some KVMs hold a
//   no back on purpose). A KVM that does not answer is asked less and less often while it stays
//   away, and a password it refused is not sent again for a minute, then longer after each no in
//   a row (SignInPacing): a KVM locks an account out.
// * One that asks for a two-factor code (Where::twoFactor) is never sent the password alone: its session comes only of
//   a code somebody typed (signInWithCode), is held in memory only (KvmdCodes), and is given up only once the KVM
//   itself, asked by it, says that it is over. Without one the KVM is asked only whether it is there.
// * TLS is Windows' own (tls.h). Where that is not what the program speaks, nothing goes out to
//   a KVM at an HTTPS address: every question ends with the one code and sentence there is for
//   that (damagedTls), and how the KVM is, is told as something to look at ("error"), not as a
//   KVM that is away.
class KvmdDevice : public OwnDevice, public OwnMedia {
    Q_OBJECT

public:
    // Where the KVM is and what it is known by.
    struct Where {
        QUrl address; // http or https, a host, a port where one was typed, and nothing else
        QString user = QStringLiteral("admin");
        // Over HTTPS: whether it is known by a certificate, and that certificate's SHA-256. One
        // that is known by none has to be trusted by Windows for its name.
        bool knownByCertificate = false;
        QByteArray certificate;
        // The address as whoever keeps this KVM has it written down (the wall's settings, OwnKvm::address), by which
        // what is kept of it is known (keptKey); empty: nobody keeps it.
        QString keptAs = {};
        // Of a driver made for an addition's one sign-in (OneSignIn): the address of `address`'s name where the KVM
        // answered the probe (KvmProbe::Found::at). Its sign-ins, and the questions on its own line, go there and to no
        // other address of the name, as to the name in every other way (DeviceAsker::onlyTo; T30); where they cannot
        // be held to it, nothing of them goes. Nothing else of it is held to it (keys, pictures, events): such a
        // driver is asked who the KVM is, and nothing more. Null: where the name is found, as ever.
        QHostAddress at = {};
        // It asks for a two-factor code to sign in (OwnKvm::twoFactor, a person's word: kvmd never says so). The
        // password alone is then never sent to it, not once: a session comes only of a code somebody typed
        // (signInWithCode), and without one every question is answered "code_needed", nothing sent.
        bool twoFactor = false;
    };

    // The times it keeps. A test makes them short. (The first three are also what an asking of
    // what answers at a KVM's address is given, which goes before every sign-in: kvm_times.h has
    // them for both, and KvmProbe::Pace::beforeASignInWith makes an asking's of a driver's.)
    struct Pace {
        int connectWithinMs = kvm::letInWithinMs;       // to be let in at all
        int quietMs = kvm::quietMs;                     // the longest nothing may come while an answer is waited for
        int transferMs = kvm::transferMs;               // and how much longer than that a whole answer may take
        int codeWithinMs = kvm::codeWithinMs;           // a two-factor code typed, until what came of it is told
        int codeAskedWithinMs = kvm::codeAskedWithinMs; // and of that, the question before the code goes
        int holdMs = 1000; // after a failure it is left alone this long; doubled while it stays away
        int longestHoldMs = 15'000;
        // After a refused password, the first wait: longer for each no in a row after it (five,
        // fifteen, sixty times as long); and after a sign-in that came to neither yes nor no, the
        // first, twice as long each time (thirty times as long at the most). SignInPacing keeps
        // them, outside this driver, which is made anew whenever its KVM is changed.
        int refusedHoldMs = 60'000;
        int signInRetryMs = 10'000;
        // Where they are kept: none, the program's own (SignInPacing::program()). A test hands the
        // drivers of one of its walls one of their own.
        std::shared_ptr<SignInPacing> pacing;
        // Where the sessions of the KVMs that ask for a two-factor code are held, and the codes they did not take
        // counted: none, the program's own (KvmdCodes::program()), which outlives every driver. A test hands the
        // drivers of one of its walls one of their own.
        std::shared_ptr<KvmdCodes> codes;
        // While a password waits to be offered again, how often the KVM is asked whether it is there
        // at all (with no password and no session): nothing that needs a sign-in is asked meanwhile,
        // and a KVM that went away went on saying that its sign-in failed.
        int stillThereEveryMs = 30'000;
        // How long what is known of it counts as how it is. Less than the four seconds at which a
        // wall asks (WallFeed), by the longest an asking waits for a look: so that every asking
        // of a wall finds it old and looks. At four seconds, what a look had found a moment after
        // one asking was still fresh at the next, and a KVM was looked at every eight. (It is
        // also for how long a picture that came says that the KVM's video is awake, where a
        // gateway answers for its stream: kvmd_stream.h, "no_stream_here". And so for how long
        // a picture that came and that nobody was handed is new to whoever asks for a new one:
        // askNewSnapshot.)
        int freshMs = 2500;
        int lookPatienceMs = 1500;  // how long whoever asks how it is waits for the look that asking began
        int aboutFreshMs = 600'000; // what it is, and that it has one computer, change rarely
        int firstContactMs = 600;   // how long a picture waits for a KVM nothing is known of yet
        int patienceMs = 1500;      // how long a picture waits for the KVM before its card asks again
        int restAfterMs = 30'000;   // nobody has asked for a picture this long: it is not kept awake
        // One whose answer did not say what it is (GL.iNet's firmware, or known for that; not stock kvmd, which says it
        // elsewhere) is asked again after this long. And one known for GL.iNet's is taken for a stock one only once it
        // has said for so long that it has none of its routes: its program behind them may be starting (the web's
        // ABOUT_RETRY and GLINET_HELD).
        int aboutAgainMs = 60'000;
        int glinetHeldMs = 180'000;
        // For a test: the device's own clock and its streams', in milliseconds, in the place of the PC's (what is kept
        // awake and how long, how fresh a picture is, when a KVM was last heard, the pictures of a stream a second),
        // so that a test moves time on where it likes, which no load then stretches. None: the PC's, as in the
        // program. (The timers that look at it still turn at their own pace.) What one driver hands the next of the
        // same KVM (KvmdKept: when it was let go of, kvmd's word of no switch) is by this clock too (sharedNow), so
        // that a driver never sums two clocks (the outside review of 0.2.1). Not the half second keys may follow the
        // read of a switch (DeviceAsker::Ask::outBy), which the PC's clock keeps. (kvmd's word of no switch goes across
        // a start as a time watched, which no clock reads.)
        std::function<qint64()> clockBy;
        int streamQuietMs = 10'000; // the longest nothing may come on its stream of pictures, which never ends
        // For a test: told each time a stream counts its quiet anew (it was asked, it answered, something came), with
        // what ends that quiet, in the place of the timer of streamQuietMs. The test calls it when that quiet is to be
        // over (never while it is told); one counted anew since, or a stream that is over, makes it do nothing. So a
        // test says how long the quiet was, which no load then stretches. None: the timer, as in the program.
        std::function<void(std::function<void()> over)> streamQuietBy;
        // The longest one picture of that stream may take to come whole, from the first byte
        // behind the picture before it: as long as a whole answer may take, a picture that is
        // asked for by itself among them (quietMs and transferMs). So a picture of a megabyte
        // is still shown over a way that carries thirty-two kilobytes a second, and the largest
        // that is taken at all over one that carries a megabyte a second.
        int streamPictureMs = 32'000;
        // For a test, as streamQuietBy: told each time a picture of that stream begins (its first byte, behind the one
        // before it), with what ends the time it has to come whole in, in the place of the timer of streamPictureMs.
        // The test calls it when that time is to be over (never while it is told); a picture whole since, or a stream
        // that is over, makes it do nothing. None: the timer, as in the program.
        std::function<void(std::function<void()> over)> streamPictureBy;
        // For a test: told each time a picture is to be handed to whoever asked for it (askPicture), with what hands
        // it, in the place of the turn of the loop it is handed in. The test calls it when it likes (never while it is
        // told), and so says what comes about before that turn, which no load then decides. A driver that is gone by
        // then hands nothing. None: the next turn, as in the program.
        std::function<void(std::function<void()> hand)> handBy;
        // A power board the KVM said it has, this long ago or less, is not taken away by a look that says otherwise or
        // says nothing; and what it said of the computer is kept this long through such answers, which say nothing of
        // it (the web's BOARD_KEPT and POWER_KEPT). A Comet's board answers one asker at a time and tells whoever asks
        // meanwhile that there is none, and "off": the card's power buttons went with each such answer.
        int boardKeptMs = 60'000;
        int powerKeptMs = 10'000;
        // Its power light out beside a picture at every look for so long is one that is not wired to its board
        // (PowerLight); less may be a machine that is being shut down.
        int lightOutMs = 10'000;
        // How long the board holds a button after it has answered its click (the web's HELD: a Comet's own page says
        // half a second, and six and a half for the long press); until it has let go, the machine is being done
        // something to. How long the click's answer is waited for, and after one that came to no clear answer, how
        // long the board is left alone beside the button's hold, from then (BOARD_ANSWER). And a press that must change
        // the computer's power is answered once the board shows the change, looked for this long at the most, this
        // often (SEEN_WITHIN, SEEN_EVERY: a Comet's word followed the computer three or four seconds late).
        int pressHeldMs = 500;
        int longPressHeldMs = 6500;
        int boardAnswerMs = 8000;
        int seenWithinMs = 20'000;
        int seenEveryMs = 1000;
        // A reset is judged by the screen (kvmd_reset.cpp; the web's RESET_BEFORE_WITHIN and RESET_LOOK_EVERY, C9l):
        // read just before the press, this long at the most, and looked at after it this often, seenWithinMs at the
        // most. How a picture is shrunk to the screen watch's squares (ScreenWatch::Times::shrink), asked at each
        // reading of the screen: the wall's screen watch's as it is then (the wall makes its drivers before it is told
        // how). None, and nothing is read: a reset is done when its button is let go.
        int resetBeforeWithinMs = 2000;
        int resetLookEveryMs = 1000;
        std::function<std::function<std::optional<QByteArray>(const QByteArray& jpeg)>()> shrinkBy;
        // While its line for events is held (the one that keeps its video awake), the KVM is asked on it this often
        // whether it is there, in kvmd's own words; and what its board said there counts while the line was heard from
        // within the second (the web's EVENTS_PING and EVENTS_QUIET).
        int eventsPingMs = 5000;
        int eventsQuietMs = 12'000;
        // Where the board's holds are kept: none, the program's own (BoardHolds::program()), which outlives every
        // driver. A test hands the drivers of one of its walls one of their own.
        std::shared_ptr<BoardHolds> boards;
        // A Fingerbot paired with the KVM (the web app's guide for clients; kvm.py FINGERBOT_*): how long its
        // two presses hold the power button (FINGERBOT_PRESSES: a short press, and the eight seconds that force a
        // computer off), how long the Comet's answer is waited for beside that (FINGERBOT_ANSWER), and the arm's way
        // back after it (FINGERBOT_BACK); how long a line opened to ask whether one is paired waits for the word
        // (FINGERBOT_ASK_WITHIN), and how long a "none", or nothing said, stands before it is asked again
        // (FINGERBOT_ASK_AGAIN); its battery asked this often while one is paired (FINGERBOT_BATTERY_EVERY), this soon
        // again after one that went unanswered (FINGERBOT_BATTERY_RETRY), and its answer waited for this long
        // (FINGERBOT_BATTERY_WAIT).
        int fingerbotPressMs = 500;
        int fingerbotLongPressMs = 8000;
        int fingerbotAnswerMs = 8000;
        int fingerbotBackMs = 1000;
        int fingerbotAskWithinMs = 10'000;
        int fingerbotAskAgainMs = 120'000;
        int batteryEveryMs = 3'600'000;
        int batteryRetryMs = 600'000;
        int batteryWaitMs = 3000;
        // Its virtual media (kvmd_media.cpp; the web's msd parts): how often a look asks the state of its drive where
        // its line for events has not said it of late (MSD_EVERY); how long its storage is asked again for what its
        // watch on the storage has not seen yet, after a write answered whole or a deletion (LISTED_WITHIN), how often
        // (every half second), and for what a write cut off left (LISTED_FOR_A_DISCARD); and how long, how often, a
        // drive still busy with a write cut off is waited for before that (DISCARD_WAIT).
        int msdEveryMs = 30'000;
        int listedWithinMs = 10'000;
        int listedEveryMs = 500;
        int listedForADiscardMs = 3000;
        int discardWaitMs = 15'000;
        int discardEveryMs = 250;
        // An upload: given as long as something moves either way, and its answer after its last byte for as long as
        // kvmd may take to write the rest to its storage (UPLOAD_ANSWER); a day all told (UPLOAD_MOST).
        int uploadQuietMs = 300'000;
        int uploadMostMs = 86'400'000;
        // Keys or a text for one computer of several (Action::input), or as for a KVM of one input: the question of its
        // switch right before them, answered whole within this long or not at all (the web's INPUT_READ_WAIT). And how
        // long this program must have watched kvmd's own word that it has no switch before a KVM that has shown several
        // inputs is taken for one of a single input again (the web's NO_SWITCH_LETS_GO), summed over its stretches of
        // reads (two reads further apart than the gap end one, the web's NO_SWITCH_GAP: what was not watched is not
        // counted), in this run and the runs before, the stretch under way being one of noSwitchStretchMs at least (or
        // of the whole while, where that is shorter): a switch that starts says the same as none for seconds to a
        // minute, and lists its inputs then, so twice that and no less (KvmdDevice::heardTheSwitch; the outside review
        // of 0.2.1).
        int inputReadWithinMs = 2000;
        // ...and they go out within this long of its answer, or not at all: at once on the connection it came on where
        // the KVM keeps that, else on one made for them and let in by then (the web's KEYS_AFTER_READ; Ask::outBy).
        // Counted from that answer's coming, as their line's own thread took it up (keysLine), never from when this
        // driver's thread took it up (the outside review of 0.2.1, 2.1), nor from when the read went out (the review of
        // the 0.2.1 round, L2: a KVM slow to answer, or that closes its connection after each answer, had them all
        // refused).
        int keysAfterReadMs = 500;
        // ...and a press of its board's buttons by itself, short, long or a reset, goes within this long of the last
        // read of that board before it, or not at all. Mostly at once, on the line of that read; so long, for a KVM far
        // away that closes its line after each answer: half a second is over there before the next one is made, and its
        // power button is what somebody needs when nothing else helps. (Not a restart after a mount, which goes by the
        // read of its switch, above.)
        int pressAfterReadMs = 5000;
        int noSwitchLetsGoMs = 600'000;
        int noSwitchGapMs = 60'000;
        int noSwitchStretchMs = 120'000;
        // For so long after it was let go of, its switch is asked at every look, by this driver and by one made anew
        // for the same KVM (KvmdKept), and not rarely as of a KVM of one input: one plugged in again showed as a KVM of
        // one input until keys sent as for one were refused (the web's LET_GO_WATCHED).
        int letGoWatchedMs = 3'600'000;
    };

    KvmdDevice(Where where, QString password, QObject* parent = nullptr);
    KvmdDevice(Where where, QString password, Pace pace, QObject* parent = nullptr);
    ~KvmdDevice() override;

    // What this driver leaves for the next one of its KVM, and takes from the one before (KvmdKept): handed by the wall
    // as the driver is made. Without it, nothing is kept beyond this driver. A null takes nothing away and changes
    // nothing: letting a driver go is retire (the seventh re-check of the outside review of 0.2.1, x2.3).
    void keepWith(std::shared_ptr<KvmdKept> kept);
    // Let go of by whoever makes another in its place, or none: what the looks of this one that are still under way
    // find is no word for the next driver of its KVM, and writes nothing of what is kept (the sixth re-check of the
    // outside review of 0.2.1, w2.3), but for one thing: that the KVM shows several inputs, which this one may be
    // the first to see, late. That is told to what is kept, where the key this one is for is still the key of the
    // driver made last with it, and so to whoever keeps it across a start, and the driver made after this one has
    // it from then on (the seventh re-check of the outside review of 0.2.1, x2.3).
    void retire();
    // The KVM as KvmdKept knows it: its address as whoever keeps it has it written down (Where::keptAs), and the
    // certificate it is known by (or that Windows vouches for it). Empty where nobody keeps it: nothing is then kept of
    // it beyond its driver.
    QByteArray keptKey() const;
    // ...of a KVM kept at `keptAs`, by the bytes written down alone: never an address as Qt writes one, which another
    // Qt may write otherwise, while the marks of a wall's KVMs outlive it (SeveralInputsSeen, SPEC.md section 11.2; the
    // outside review of 0.2.1).
    static QByteArray keyOf(const QString& keptAs, bool knownByCertificate, const QByteArray& certificate);

    const Where& where() const { return m_where; }
    // The times it keeps: for whoever stands beside it and keeps a time of its own by one of them.
    const Pace& pace() const { return m_pace; }

    // Signs in and reads what the KVM says of itself: what adding one begins with.
    struct Identity {
        QString model;
        QString version;
        QString hostname;
    };
    void identify(std::function<void(base::Result<Identity>)> done);

    // Signs in to a KVM that asks for a two-factor code (Where::twoFactor) with the code somebody has just typed: six
    // digits, blanks among them left out. It goes once, behind the password in the one sign-in (kvmd's own way: it has
    // no field for it), and is forgotten: nothing of it is kept, logged or in any error, what it stood in is written
    // over, and it is never sent again by this program, not where no answer came either ("type the next one").
    //
    // Asked first is whether kvmd is there to take it (GET /api/auth/check, with the session where one is held): under
    // a session that holds nothing is sent and the answer is yes; where anything but kvmd's 200, 401 or 403 comes
    // back, that is said, and the code is not sent. One code at a time ("busy"), and none while the KVM did not take
    // five within ten minutes ("rate_limited") or said itself when to come back ("no_sign_in"): KvmdCodes.
    //
    // `before`: the address the KVM's card has yet, where it is being changed to this one by an edit; the codes that
    // went there and were not taken are weighed as well (KvmdCodes::against). None: no edit, or none of the address.
    //
    // `typed` is written over. `done` is told once, later, whatever becomes of this driver: one that is let go of
    // before the code went answers "machine_changed", and after it went what the KVM says is heard and kept all the
    // same. Where the KVM was taken off the wall or is signed in to otherwise by then (forgetTheSession), nothing is
    // kept, and "dropped" says that this program let go of it. Codes beside those above: "not_offered" (it is not set
    // to ask for one), "invalid", "no_password", "code_refused" (a wrong or old code, its clock, or the password: it
    // does not say which), and what any question to it may come to.
    void signInWithCode(QString typed, std::function<void(base::Result<void>)> done, const QUrl& before = {});
    // Nothing is held of its session any more: its KVM was taken off the wall, or is signed in to otherwise from now
    // on. (One that asks for no code: nothing.)
    void forgetTheSession();
    // Whether two are signed in to by the same: the same address, user name, password, certificate and way it is
    // checked, both asking for a code. (A session is one of both then.)
    bool sharesItsSessionWith(const KvmdDevice& other) const;

    // How it is, as last known: "connecting" until it has answered or failed once. Read anew by
    // look(), which does nothing while a look is under way; isStale() says when one is due.
    //
    // Where the KVM's state says nothing of its video (one maker's says none of it while the
    // video rests), what the last picture said stands in, and is said at once (statusChanged):
    // whether the computer sends a picture, by a picture that came with kvmd's word on that;
    // and how large that is, by the computer's picture as the KVM captured it, since one that
    // the KVM made smaller for a card has another size than the computer's. Never the other way
    // round: what the state says, is how it is. Each of the two stands in at a look only where
    // the picture that said it is no older than Pace::restAfterMs by then: a size that one
    // picture as captured said is not kept new by the small pictures that come after it. And
    // only of the computer the picture showed: what was seen is dropped when this driver puts
    // another on the KVM's screen, and when a look finds another there than this driver knew of.
    // A Fingerbot paired with it (Status::fingerbot) where the KVM said so on its line for events, kept through the
    // line's end and for a driver made anew; its battery asked by a look once an hour, low below kvmd::lowBattery.
    // That it has several inputs (Status::severalInputs, the web's `several_inputs`) once its switch has listed two or
    // more to this driver, or to one before it of the same KVM (KvmdKept), also in a run before where the wall kept it
    // (KvmdKept::changed, SeveralInputsSeen), whether or not it said which is on screen,
    // and while its switch does not answer: its keys and texts then name the one on screen (core::aimed), and none
    // goes while that is not known. Its switch is asked at every look while it says so, and it is let go of only
    // once this program has watched kvmd's own word that it has no switch for Pace::noSwitchLetsGoMs (heardTheSwitch);
    // at every look for Pace::letGoWatchedMs after that too, and rarely from then on.
    Status status() const override;
    bool isStale() const override;
    void look() override;
    // Runs `then` when the look that is under way is over, or after `withinMs`, whichever is
    // first; `then` is told whether a look is still under way. A turn of the loop later where
    // none is under way. Not at all once the device is gone.
    void afterLook(int withinMs, std::function<void(bool stillLooking)> then) override;
    // A look as look() (none begun beside one under way), and `then` once a read of its switch has come in after this
    // was asked (its status says it from then on, also while the rest of the look is out: a slow /api/info held it,
    // and with it keys held for the input shown before; the outside re-check of 0.2.1, n2.3); or once the look is over
    // where no read of it is out then (one it does not watch: one input); or after `withinMs`; whichever is first, a
    // turn of the loop later at the soonest. Where a look is under way already and no read of its switch is out, one
    // is asked beside it, where it is watched at a look: so whoever asks again while a slow look is under way is told
    // what it shows now, not what it showed as that look began. Not at all once the device is gone. Told false where
    // `withinMs` came first: its switch was not read by then (the review of the 0.2.1 re-check's fixes, M2).
    void lookAtItsInput(int withinMs, std::function<void(bool read)> then) override;

    // A picture of its screen for a card `width` pixels wide. Nobody waits long for it: a KVM
    // that is away, or slow, is said at once ("no_stream" where asking again soon is the thing
    // to do), and what a slow KVM sends after that goes to whoever asks next. An asking that
    // follows closely on another is answered with the picture that one brought: two windows
    // that show one card are one question to the KVM.
    void askSnapshot(int width, std::function<void(base::Result<Snapshot>)> done) override;
    // The same, for whoever has the KVM live and takes its pictures one after the other: never
    // answered with a picture that somebody was handed before. It is a question to the KVM
    // each time, unless one for that size is under way, which it joins (the KVM is not asked
    // twice at once for one size: a card's question for another size runs beside it), or a
    // picture has come that nobody was handed yet. That one only while it is new: asked of the
    // KVM after this asking began, or come no longer ago than Pace::freshMs. One that is older
    // is thrown away, and the KVM is asked. How often is the caller's to bound.
    void askNewSnapshot(int width, std::function<void(base::Result<Snapshot>)> done);
    // Its live picture, as its stream of JPEGs (kvmd_stream.h says what the stream promises).
    // Asked as every question is: signed in first, the certificate looked at before a byte goes
    // out, on a line of this driver's own. The stream is the caller's, and is over when this
    // device is. While one is open the KVM's video is kept awake, and for a moment after it has
    // ended (Pace::restAfterMs), since whoever was told to ask again does.
    //
    // One at a time. While a stream of this device is open or being opened, a second is refused:
    // what comes back then is a stream that asks the KVM nothing and says so a turn of the loop
    // later (ended, "busy"). Each open stream holds one of the six lines Qt keeps to a place
    // for as long as it is open, and six of them left none for a look or a button. Where several
    // windows show one KVM live, they share one stream: KvmdLive (kvmd_live.h) asks for it, and
    // hands its pictures to each of them.
    std::unique_ptr<KvmdStream> watch();
    // Has the KVM do something. The answer comes when it has done it.
    //
    // A press of its power board (atx_power, atx_power_long, atx_reset; the web app's guide for clients)
    // is answered once the board has let go of the button (Pace::pressHeldMs, longPressHeldMs), so that whoever
    // holds the machine as one thing meanwhile (the wall) holds it for the whole press; and a press that must change
    // the computer's power (a short one on a computer that is off, the long one on one that is on, by the last look)
    // once the board shows the change, Pace::seenWithinMs at the most: where it does not, the press was made all the
    // same, and is done with a note of what was seen. Only a 4xx is a no. An answer that says neither (none in time,
    // one that broke off, a 5xx), or this driver let go of while its click is out, holds the board for
    // Pace::boardAnswerMs and the button's hold from then, in BoardHolds, whoever asks, a driver made anew too: a
    // press meanwhile is refused ("busy") and the KVM is not asked. One press of this driver's at a time.
    //
    // A press of a Fingerbot paired with the KVM (fingerbot_power, fingerbot_power_long; rule 29, kvmd_fingerbot.cpp)
    // is held by the same rules, in the same hold: a Fingerbot's press and the board's on one machine hold each other.
    // It is answered once the Comet has said the Fingerbot took it, the press's own time has passed after that, and
    // the arm's way back (Pace::fingerbotBackMs). Pressed only where the KVM said one is paired, on the line for its
    // events this driver holds anyway while its picture is watched; where it has not said either way of late, a line
    // is opened before the press to ask it (Pace::fingerbotAskWithinMs); where it said "none", or nothing when it was
    // asked, a moment ago (Pace::fingerbotAskAgainMs), or it is stock kvmd, refused with no line opened (a line opened
    // to a Comet can wake its sleeping computer). One question to the Fingerbot at a time: a press waits for a
    // question of its battery that is under way (Pace::batteryWaitMs at the most).
    //
    // Keys, a text or Ctrl+Alt+Del for one computer of several (Action::input: the one on screen when they were asked,
    // as the web's driver takes them, kvm.py _input_still): after any sign-in, its switch is asked right before them
    // which computer is on screen, never taken from a look, on a line of their own (Pace::inputReadWithinMs), and they
    // go right after its answer, within Pace::keysAfterReadMs of it: on the connection it came on where the KVM keeps
    // that, else on one made for them and let in by then. Where another is on screen, or the KVM does not say which
    // (its switch does not answer, says it has none, is out of step), or a connection for them came later than that,
    // nothing is sent, and it is said ("input_changed", in the web's words); what it said is how it is from then on
    // (status), and it is looked at again. Over plain HTTP the read and they go on lines of this program's own, held to
    // one connection, and their time is looked at where they go out: past it nothing of them goes, and it is said as
    // over HTTPS (DeviceAsker::Ask::outBy; the outside review of 0.2.1). Where whoever had them typed
    // says to stop meanwhile, they are answered "stopped" and never go. Those that name no input (as for a KVM of one
    // input, the web's ONE_INPUT) the same, and they go only on kvmd's own word, so asked, that it has no switch
    // (kvmd::switchSaid's `none`): refused at once, nothing asked, where the KVM has shown several inputs (status's
    // severalInputs), and where the read lists several, gives no word of kvmd's, or answers as a switch that is there
    // (the outside review of 0.2.1: they went unread, to whichever computer was on screen, after every start until a
    // look read its switch, after a switch was put in, and after a let-go).
    void act(const Action& what, std::function<void(base::Result<Done>)> done) override;
    // kvmd is handed a text whole (its /api/hid/print) and types it by itself: what it has been handed is not stopped.
    // A text, keys pressed together or Ctrl+Alt+Del not yet handed to its line, because it waits for a sign-in (this
    // driver's, or another's of the same KVM), is answered "stopped" now, and is never sent, nor the Enter after the
    // text (the program locked, or made a wall screen: review cx6-2, L3; OwnDevice::stopTyping). One handed to its
    // line already may go (within half a second of the read of its switch, or not at all); but where the KVM refuses it
    // for its session after a stop, it is neither signed in anew for nor sent again: answered "stopped" (the outside
    // review of 0.2.1, 2.4). Nothing else is stopped: a press of a power button, a switch of computers, a waking goes
    // as it was asked.
    void stopTyping() override;
    // Whether an action of that kind presses the KVM's power board.
    static bool pressesTheBoard(QStringView kind);
    // Whether it is pressed by a Fingerbot paired with the KVM.
    static bool pressesTheFingerbot(QStringView kind);
    // Whether an error of act() leaves open that the KVM did it all the same: the question went
    // out and no answer came back. That is no refusal, and nothing is sent a second time on the
    // strength of it.
    static bool mayHaveBeenDone(const base::Error& error);
    // The computers the KVM has saved to wake over the network; none where it keeps no such list.
    void askWakeTargets(std::function<void(base::Result<QList<WakeTarget>>)> done) override;
    // The line that carries keyboard and mouse to the KVM (kvmd_console_line.h), for whoever
    // controls its computer: signed in first, as for every question, and made to know the KVM by
    // what this driver knows it by. Handed over as it is made: it opens by itself a turn later,
    // and says when it is in. Nothing is said on it here, and it keeps no video awake: what goes
    // to the machine is the caller's alone. It is the caller's, and outlives this where the caller
    // lets it. None is handed out, and the KVM is asked nothing, under a pass under which it
    // has refused the line although it had only just given that pass ("not_allowed": see
    // passWasRefused), until that has been a while.
    void openConsole(std::function<void(base::Result<std::unique_ptr<KvmdConsoleLine>>)> done);

    // Whether the KVM's mouse takes places (absolute) or steps (relative), as its last look found it (/api/hid,
    // `mouse.absolute`; nothing: not said, or never looked at). kvmd drops a move of the other kind. Followed, and
    // never switched by this program: the KVM's `mouse_output` is a setting of the device that its other users share
    // (the web app's guide for clients, `pointer_kind`). A look whose /api/hid did not come leaves it as it
    // was.
    std::optional<bool> mouseAbsolute() const { return m_mouseAbsolute; }

    // A view-only Janus signaling line, with the same identity and sign-in rules as
    // snapshots. A rejected video session can refresh authentication at most once per minute.
    void openVideoLine(std::function<void(base::Result<std::unique_ptr<DeviceLine>>)> done);

    // How a line is set up on which a KVM that is known by a certificate is to be known by
    // that alone: Windows is given nobody to vouch for anybody, objects to every certificate,
    // the KVM's own included, and so the program's own look at it is made for every line, the
    // ones Qt makes with no question waiting for them among them.
    static QSslConfiguration knownByItsCertificateAlone(QSslConfiguration line);

    // Whether the line that keeps its video awake is there, or being made.
    bool isKeptAwake() const { return m_awake != nullptr; }

    // What its power board said last on the line that keeps its video awake (its line for events, kvmd's /api/ws:
    // GLKVM on a real Comet says its board's whole state there at every change), where that line is held, was heard
    // from within Pace::eventsQuietMs, and has said it; nothing otherwise (kvmd::boardHeard has its shape). A look
    // reads the board there where it says it is there, instead of asking it (the web's `_board_heard`): one asker less
    // on a board that answers one asker at a time. No line is opened for the board alone.
    std::optional<QJsonObject> boardOnTheLine() const;

    // What it showed the last time it was refused for its certificate, on this driver's own line or on a
    // sign-in's; empty before that.
    QByteArray shownCertificate() const
    {
        return m_asker.shownCertificate().isEmpty() ? m_signInLineShowed : m_asker.shownCertificate();
    }
    // Its virtual media (kvmd_media.cpp; the web's 0.3.0, A2): the images on the KVM's own storage, one of them in its
    // drive at a time as a CD-ROM drive or a USB flash drive. What the drive is, is kept as the web keeps it: as GET
    // /api/msd answered last, or as its `msd` event said it on the line for its events this driver holds while its
    // picture is watched (the whole state as the line opens, then what changed); a look asks it where the line has not
    // said it of late, every Pace::msdEveryMs at the most. What is in its drive is on its card (Status::media).
    //
    // What it can do, by what was last said of its drive: nothing where that is switched off in its own settings, or
    // nothing was said of it yet.
    std::optional<MediaOffer> mediaOffer() const override;
    // The images and what is mounted, asked now; "no_virtual_media" where its own drive is switched off. What stands
    // against a change just now (offline, busy, File Sharing) is among the list's notes.
    void askMedia(std::function<void(base::Result<MediaList>)> done) override;
    // As the web's server and driver take them together, in their words, `MediaMount::machine` naming the machine in
    // them: an image the KVM lists, whole, as a CD-ROM drive (300 sectors at least) or a USB flash drive (writable only
    // there), never started from (a KVM is no firmware), and restarted after the mount where it has a power board and
    // that is asked (a press of it, by every rule of one: switched on where it is known to be off, else reset). Not
    // while something stands against it, nor over another image that is in its drive; asked again after it, and taken
    // out again at once where it is in otherwise than it was asked. Answered with a note where there is more to say
    // than that it was done. Its drive goes to whichever of its computers is on screen: only where its switch, read
    // right before the connect and again right before a restart's press, and read again before either goes again signed
    // in anew, shows the input the mount names (MediaMount::input), called as it was then, or, where the mount names
    // none, says in kvmd's own word that it has no switch; and within Pace::keysAfterReadMs of that read
    // (mediaInputStill, Ask::readFirst; the second security review of 0.3.0, 4-C2). One that names none, of a KVM that
    // has shown several inputs, is refused at once.
    void mountMedia(const MediaMount& mount, std::function<void(base::Result<MediaDone>)> done) override;
    // `image`: what was in its drive when it was asked. Nothing in it: done, with that said. Another: refused.
    void unmountMedia(const QString& image, std::function<void(base::Result<MediaDone>)> done) override;
    // From its own storage: not while it is in the drive, and done once it is listed no more (Pace::listedWithinMs).
    // One that is not there any more: done, with that said.
    void deleteMedia(const QString& image, std::function<void(base::Result<MediaDone>)> done) override;
    // An image carried from this PC to the KVM's own storage as `name` (the web's `media_upload` and `_carry`): POST
    // /api/msd/write, from `image` as it is read (a file read at a place, moved to a thread of its own where it is not
    // one that reads ahead: ReadAhead), its length said first, `remove_incomplete=1`, on a line of its own, counted
    // and hashed as it goes and kept nowhere. Refused at once, and nothing sent: no file read at a place, an empty
    // one, one over 16 GB (mostUploadBytes), a name the web does not take (isImageName), one while another is on its
    // way. Refused after the KVM's state was asked, nothing sent: what stands against a change, a name on its storage
    // already, no room. Given as long as something moves (Pace::uploadQuietMs), a day all told. Answered with its
    // SHA-256 once kvmd said it wrote every byte and lists it whole (Pace::listedWithinMs; never taken off where it
    // does not: said). What a write that ended otherwise left (cut off, stopped, not whole, refused) is taken off
    // where kvmd did not take it off itself, once its drive is done with it, and said in the web's words: nothing, an
    // image whole after all (which stays), or what is still there. What is handed back stops it: nothing more of it
    // goes, and `done` is told uploadStopped where nothing of it is left.
    std::function<void()> uploadMedia(const QString& name, std::unique_ptr<QIODevice> image,
                                      std::function<void(base::Result<MediaUploaded>)> done) override;
    // The image this driver is carrying to the KVM, and how far it has come (what Qt has written of it); nothing: none.
    std::optional<MediaUploading> uploading() const override;
    // Whether the question of its drive that a look asks beside it is out (for the tests, which wait for its answer).
    bool asksItsDrive() const { return m_askingTheDrive; }
    // What the look under way still waits for, as the driver counts it (for the tests, which wait for the driver
    // having taken an answer and not for the stand-in having written it): its parts not in yet, and how many of
    // those are the look's wait for the read of the switch that was out beside it (the fourth re-check of the
    // outside review of 0.2.1, t2.7). Nothing reads it but a test; it changes nothing.
    struct LookWaits {
        int parts = 0;
        int switchRead = 0;
    };
    LookWaits lookWaits() const { return {m_lookPartsOut, static_cast<int>(m_besideJoined.size())}; }

    // Lets go of what is only kept for whoever looks, once nobody has for a while.
    void tidy() override;
    // A person has just typed this password for the KVM at `where`: it is tried as for the first time,
    // whatever was refused before (SignInPacing::forget). For the boxes that sign in with one.
    static void tryAfresh(const Where& where, const QString& password, const Pace& pace);
    // What has it live for all who show it (kvmd_live.h).
    std::unique_ptr<OwnLive> makeLive() override;
    // The KVM refused this pass somewhere this driver cannot see: on a line it handed out
    // (openConsole), which ended "auth_failed" and says which pass it had (KvmdConsoleLine::pass).
    // Whoever holds such a line says so here before asking for the next one. The pass is
    // forgotten only if it is still the one this driver holds: the next question signs in anew,
    // under the rules for that (a refused password is not sent again for a while). A pass that
    // was replaced since is not thrown away for an older one's sake.
    //
    // Nor is one the KVM has only just given: the first that it gave after a line's refusal had
    // the one before forgotten, where no line was let in under it since; or one under which the
    // line was refused in this way before. Then it is not the pass that the KVM refuses but the
    // line: whoever is signed in may not use keyboard and mouse there. The pass is kept, since
    // every other question is served under it, and no password is posted for a line again;
    // openConsole hands out no line under that pass for a while (Pace::signInRetryMs, as long as
    // a stream that was refused so is left alone: kvmd_stream.h). What comes back says which of
    // the two it was: nothing, where the pass was forgotten or was not this driver's; or the
    // code and sentence for whoever asked for keyboard and mouse ("not_allowed").
    std::optional<base::Error> passWasRefused(const QByteArray& pass);

signals:
    // What status() says is not what it said.
    void statusChanged();
    // A read of its switch has come in, and what status() says of its inputs is what that or a newer read said
    // (lookAtItsInput).
    void switchReadCame();
    // (And `looked` and `showedItsCertificate`, as every driver of a KVM of the wall says them:
    // own_device.h.)
    // The KVM has signed this driver in and given it a pass: the first time, and anew whenever
    // the pass before was given up (the KVM had forgotten the session, as where kvmd was started
    // anew; or a line said that it was refused). For whoever remembers something of the KVM that
    // may be otherwise after that.
    void passGiven();
    // Its power board said something new on its line for events (boardOnTheLine), or that line ended: for whoever
    // waits for the board's next word.
    void boardSaid();

protected:
    // Asks for the line on which a KVM's video is kept awake, as a browser that watches it has
    // one. (Not private, so that a test can have it asked for by itself: the pass goes out with
    // the asking, and where it goes is what the test is about.)
    void keepAwake();

private:
    // A stream is this driver's question, read as it comes: it asks through what is private here.
    friend class KvmdStream;

    // A question as every family's driver asks one (device_asker.h), and what this driver does with
    // it beside that.
    struct Ask : DeviceAsker::Ask {
        Ask()
        {
            largest = kvmd::largestReplyBytes;
            // (And kvmd's word on whether the computer sends a picture, which its answers carry:
            // Reply::online.)
            headers.append(QByteArrayLiteral("X-UStreamer-Online"));
        }
        bool urgent = false; // somebody has just asked for it: not held back
        bool vital = true;   // unanswered, the KVM counts as away
        // Told each time the question is handed to the line to the KVM (it may reach the KVM from then on): once
        // more where it is sent a second time, signed in anew.
        std::function<void()> goingOut;
        // Keys or a text typed on the machine: answered "stopped", and never sent, where whoever had it typed says to
        // stop (stopTyping) while it waits to be handed to its line (for a sign-in).
        bool types = false;
        // The line of its own it goes on (lineOfItsOwn); none: this driver's, with everything else.
        using Line = std::shared_ptr<DeviceAsker>;
        Line on;
        // Read first, right before it goes, each time it goes (once more where it is sent a second time, signed in
        // anew): it goes only where that answers no error (`refused`), and by the time it gives (`by`: outBy), else
        // it is answered that error and nothing of it goes. A mount's connect, and the press of a restart after it, by
        // a read of the KVM's switch (mediaInputStill; the second security review of 0.3.0, 4-C2). What is read is
        // asked on the line it is handed, one made for this question, which goes on that same one right behind it: the
        // line is there before the read is, and nothing else is ever on it. (Before 0.6.1 each went with everything
        // else that is asked of the KVM: over HTTPS behind it, whenever that was answered, or on a line that was made
        // only after the read, within the time the read gave.)
        using ReadThen = std::function<void(std::optional<base::Error> refused, QDeadlineTimer by)>;
        using ReadFirst = std::function<void(const Line& on, const ReadThen& then)>;
        ReadFirst readFirst;
    };
    struct Reply {
        int status = 0;
        QByteArray body;
        QByteArray kind;   // what it says its body is, in small letters and without what follows a ";"
        QByteArray online; // kvmd's header that says whether the computer sends a picture
        QList<QNetworkCookie> cookies;
        // Where a redirect says to go (its Location), as it came: read for one thing alone, a plain address that sends
        // everybody on to HTTPS at the same host (kvm::httpsInstead), which is said and never followed.
        QByteArray location;
    };
    struct Tries {
        bool relogged = false; // signed in anew after the KVM refused the session
        bool read = false;     // its read first (Ask::readFirst) answered, for this sending of it
    };
    struct Frame {
        Snapshot picture;
        qint64 askedAt = 0; // when the asking that had it fetched began
        qint64 cameAt = 0;  // when it came
    };

    // Sends one question out, as every question goes: straight to the KVM, within its limits,
    // the certificate looked at first. The answer is the caller's to read, and to end
    // (deleteLater) when it is over. Not sent at all: what is saved as its certificate is none;
    // or the KVM's address is an HTTPS one and TLS is not Windows' own (tls.h).
    base::Result<QNetworkReply*> sendOut(const Ask& question, const QByteArray& token);
    // Why a question that is over got no answer of the KVM's own, in the driver's words: the line,
    // the certificate, or a limit that was marked on it. Nothing where the KVM answered,
    // whatever it said.
    static std::optional<base::Error> whyNoAnswer(const QNetworkReply* reply);
    // One question and its whole answer.
    void send(const Ask& question, const QByteArray& token, std::function<void(base::Result<Reply>)> done);
    // An answer as this driver reads it (where the redirect says to go, when "location" was among headersAsSent).
    static Reply replyOf(DeviceAsker::Reply reply);
    // What an answer says where it sends the question on to HTTPS at the same host, from this KVM's plain address
    // (kvm::httpsInstead): "https_only" with that address (kvm::httpsOnly). Nothing for any other answer.
    std::optional<base::Error> sentOn(int status, const QByteArray& location) const;
    // One question of somebody who is signed in: signs in where that is needed, and once more
    // where the KVM has forgotten the session (its read first, where it has one, read again before
    // that: Ask::readFirst).
    void request(const Ask& question, std::function<void(base::Result<Reply>)> done);
    void request(const Ask& question, std::function<void(base::Result<Reply>)> done, Tries tries);
    // The same, and the result of a good answer: what most questions want.
    void ask(const Ask& question, std::function<void(base::Result<QJsonObject>)> done);
    void withToken(std::function<void(base::Result<QByteArray>)> done);
    // Where this driver's sign-ins are counted, and the mark of the one it would offer now.
    SignInPacing& pacing() const;
    SignInPacing::Mark offered() const;
    SignInPacing::Steps steps() const;
    // What stands against offering the password now, noted by any driver of this KVM, this one or
    // one before it: a no (said in its words) or a sign-in that came to nothing.
    std::optional<base::Error> heldSignIn() const;
    // The KVM refused the session `used`. Nothing: it is forgotten, and the question is asked
    // once more, signed in afresh. Or why not: that was done already, and it refuses still.
    std::optional<base::Error> sessionRefused(const QByteArray& used, Tries& tries);
    // What a refusal (401, 403) of a question asked under a session came to: the question is asked again; the session
    // holds, and only that question was refused; or it is not asked again, and why.
    enum class Refusal { AskAgain, OnlyThat, Over };
    using Judged = std::function<void(Refusal came, const base::Error& why, Tries tries)>;
    // Judges it. Of a KVM that is signed in to by its password alone at once, as sessionRefused says. Of one that asks
    // for a code, whose session costs a person a code, by asking it once whether that session holds
    // (askWhetherItHolds): one odd answer throws none away.
    void judge(const QByteArray& used, Tries tries, Judged then);
    enum class SessionIs { Held, Over, NotKnown };
    // Of a KVM that asks for a code: GET /api/auth/check with the session `used`. 200: it holds. 401 or 403: it is
    // over, and "code_needed" from now on. Anything else: not known, kept, and `why` is what the answer was. Those
    // that ask while it is out hear the same answer.
    void askWhetherItHolds(const QByteArray& used, std::function<void(SessionIs, const base::Error& why)> then);
    // Its plain address sends everybody on to HTTPS (`onto`: "https_only"), heard of a question that went under the
    // session `used`: nothing more goes there the plain way until its sign-in is asked anew, or, of a KVM that asks
    // for a code, whose session is kept, until kvmd answers there again a question that carries none.
    void sentOnUnder(const QByteArray& used, const base::Error& onto);
    // The session every question goes under now; empty: none.
    QByteArray session() const;
    // Of a KVM that asks for a code: where its session is held, by what, and the session handed on or "code_needed".
    KvmdCodes& codes() const;
    base::Error codeNeeded() const;
    void withTheHeldSession(std::function<void(base::Result<QByteArray>)> done);
    // A code somebody typed, on its way: what outlives this driver of it (kvmd_two_factor.cpp).
    struct CodeOut;
    void sendTheCode(const std::shared_ptr<CodeOut>& out);
    void overWithTheCode(const std::shared_ptr<CodeOut>& out, const base::Result<void>& came);
    void letGoOfTheCode();
    static base::Result<void> codeCameTo(CodeOut& out, const base::Result<DeviceAsker::Reply>& reply);
    // A line of its own for a sign-in, made as every line of this driver is held; over plain HTTP one connection.
    DeviceAsker* lineForASignIn();
    // The same for one question with what is read right before it (Ask::readFirst), one connection over HTTPS too: it
    // ends with the last of the two, or with this driver.
    Ask::Line lineOfItsOwn();
    // The KVM says that its video rests: the line that keeps it awake is asked for, and whoever
    // wanted a picture is told to ask again soon.
    base::Error resting();
    // A sign-in goes on a line of its own (`line`), made for it, the question asked first with it: one that
    // outlives this driver where it is let go of while the sign-in is out (~KvmdDevice), so that what it comes
    // to is heard all the same and told to the pacing (cameOf), which ends its hold.
    struct SignInOut;
    struct SignInCame;
    // Why no password goes to what answered the question asked before a sign-in over plain HTTP: it is not kvmd.
    static std::optional<base::Error> notKvmd(int status, const QByteArray& body);
    void signIn();
    void sendSignIn(DeviceAsker* line, const Ask& login);
    static SignInCame cameOf(const SignInOut& out, const base::Result<DeviceAsker::Reply>& reply);
    void signInCame(const SignInCame& came);
    // Another driver of this KVM has the same password out, and nothing else stands: what it comes to
    // is waited for, and then looked at again; and whether that may be done now.
    void afterTheOtherSignIn();
    bool mayWaitForTheOther() const;
    void signedIn(const base::Result<QByteArray>& token);
    // The KVM showed the certificate it is known by, on one of this driver's lines: said once.
    void showed(const QByteArray& der);

    void answered();
    base::Error failed(const base::Error& error, bool inPassing);
    std::optional<base::Error> heldBack() const;

    void lookFurther(const QJsonObject& streamer);
    // What its switch said (kvmd::switchSaid; nothing: no word of kvmd's, or no answer), at a look or right before
    // keys: that it has shown several inputs, that it has said it has none, and when that may be let go of.
    void heardTheSwitch(const std::optional<kvmd::SwitchSaid>& said);
    // It has shown several inputs: kept, and left for the next driver of the KVM (KvmdKept).
    void sawSeveral();
    // Whether the KVM has shown this driver several inputs, or one let go of before it that was for the same KVM and
    // told it late (retire): by what this driver saw, or by what is kept for its key.
    bool severalShown() const;
    // It was let go of within Pace::letGoWatchedMs, by this driver or one before it of the same KVM (KvmdKept): its
    // switch is asked at every look.
    bool letGoLately() const;
    // Whether its switch is asked at a look: at every look of a KVM that has shown several inputs or was let go of
    // lately, else once in a long while (Pace::aboutFreshMs).
    bool watchesTheSwitch() const;
    // A read of its switch by itself, beside a look under way (lookAtItsInput), shown as it comes in.
    void readTheSwitchBeside();
    // A read of its switch has come in (`read`, its number; `ports` what it said, nothing where it said none or did not
    // answer): shown at once where no newer read is (showTheSwitch), and said (switchReadCame). Not before the first
    // look of all is over, which shows it.
    void switchReadIn(quint64 read, const std::optional<kvmd::Ports>& ports);
    // What `read` said is what the status says of its inputs from then on; another computer than this driver knew of
    // is as a look finds one.
    void showTheSwitch(quint64 read, const std::optional<kvmd::Ports>& ports);
    // What a status says of the video of the computer that was on screen, no more said of the one that is there now: no
    // signal, no size, and a card that says "no signal" says only that it is online (r2.10).
    static void forgetTheVideoOf(Status& status);
    // Keys for the computer on input `input` (act), or as for a KVM of one input (nothing: the web's ONE_INPUT): its
    // switch asked on a line of their own, and they sent on it where it shows that one, or says it has none.
    // (`inputName`: what its switch called that input as they were named, Action::inputName: held to it too.)
    void keysFor(std::optional<int> input, const QString& inputName, const Ask& keys,
                 std::function<void(base::Result<Reply>)> done, Tries tries);
    // Their line: an asker on a thread of its own, made there, which takes up its answers as they come, whatever this
    // driver's thread does meanwhile (none where no such thread could be had); a question asked on it, and what it came
    // to told here, on this driver's thread, with when it came (as that thread took it up) and the certificate that
    // line was shown; and the line let go of, once (its thread ends once its asker has gone).
    std::shared_ptr<KvmdKeysLine> keysLine();
    using KeysHeard = std::function<void(base::Result<DeviceAsker::Reply> said, QDeadlineTimer came, QByteArray shown)>;
    static void askOnKeysLine(const std::shared_ptr<KvmdKeysLine>& line, const Ask& question, const QByteArray& token,
                              KeysHeard heard);
    void letGoOf(const std::shared_ptr<KvmdKeysLine>& line);
    // What the read right before them came to, as the status says it from then on (`ports`: none where it said none,
    // or nothing), unless a read asked after it (`read`, its number: m_switchAsked) is shown already; and the words for
    // keys refused for it, nothing sent (the web's input_refused): another computer on screen than input `asked`
    // (`on`), or none known and why; or, of keys as for a KVM of one input, that it has several (the web's
    // one_input_refused).
    void switchReadBeforeKeys(quint64 read, const std::optional<kvmd::Ports>& ports);
    static base::Error inputRefused(std::optional<int> asked, std::optional<int> on, const QString& why);
    // ...or the input named on screen, called otherwise now (`is`) than as they were named (`was`).
    static base::Error inputRenamed(int input, const QString& was, const QString& is);
    static base::Error oneInputRefused();
    // A typing answered so by a stop (stopTyping): nothing of it was done.
    static base::Error stoppedTyping();
    // What keys for input `asked` (none: as for a KVM of one input) that never went came to: not out within
    // Pace::keysAfterReadMs of their read, or on a connection on which something came before them (`why`, their
    // asker's: Ask::outBy), in the driver's words; nothing where `why` is no such word.
    static std::optional<base::Error> keysThatNeverWent(std::optional<int> asked, const base::Error& why);
    // What an answer to GET /api/upgrade/version says (the web's `_glinet_version`): GL.iNet's account of the KVM
    // where it is GL.iNet's firmware, nothing where it is not or says neither; and the KVM's family, noted on the way
    // (m_glinet). An error where nothing answered: then nothing is noted, and it is asked again.
    base::Result<std::optional<QJsonObject>> familyFrom(const base::Result<Reply>& reply);
    // A look whose board said it is not there, or said nothing, keeps the board as it was a moment ago
    // (Pace::boardKeptMs, powerKeptMs); one whose board said it is there is noted for that.
    void keepTheBoard(Status& status);
    // A board that says off beside a picture: why it is no witness of the power, where it can be said
    // (Status::powerNote: never of a KVM that has shown several inputs, m_shownSeveral).
    void noteThePower(Status& status);
    // What a look heard of its power light, as its board said it to that look (`board`; not what was kept of it), and
    // of a picture, as its streamer said it (not what a picture had said before): whether that light is wired
    // (PowerLight). Never by a picture of a KVM that has shown several inputs, which may be another computer's.
    void seeTheLight(const std::optional<QJsonObject>& board, const Status& status);
    // Whether a restart after a mount may not take the board's "off" at its word, on a KVM of one input: its streamer,
    // asked anew after the mount, did not say that there is no picture (`saysNoPicture`; stock kvmd says nothing of it
    // while nobody watches), or the last look saw one (noWitnessOfThePower), beside which its light is no witness; or
    // that light was found not to be wired. "Off" is not known then, as where the board says nothing, and the machine
    // is reset: a running one was shut down by its power button, and was said to have been switched on. (The web's
    // power_known, 0.6.0, and its light found not wired, 0.6.1. Beside a picture nothing was pressed here until 0.6.1,
    // by the owner's rule of 2026-11-19, which stands for a press of the power button: a restart that was asked for is
    // a reset there, as the web's, by the owner's decision of 2026-12-27.) Never of a KVM that has shown several
    // inputs, whose picture may be another computer's than its board's: its "off" refuses that restart altogether
    // (noWitnessOfThePower, powerUnknown).
    bool offIsNotKnown(bool saysNoPicture) const;
    // Whether a board that says so of the computer (by the last look, or at the press) is no witness of its power: off
    // beside a picture, where the card says "Power unknown" (with the note's why, or alone on a KVM that has shown
    // several inputs) or nothing of the power; or off while the video of the computer on screen is not known, because
    // another computer came onto the screen, or none is known on screen of a KVM kept as one of several inputs, and no
    // look since has said its video (m_videoUnknownFrom): unknown is never "off" (the third re-check of the outside
    // review of 0.2.1, t2.1; z2.2); or off on a KVM that has shown several inputs beside no picture either, which is
    // the computer on screen's, perhaps another than the board's (the second security review of 0.3.0; its card says
    // "Power off" there, as the web's does). A short press of the power button is refused then (act, pressBoard), in
    // the words of powerUnknown, which say which of the three, and where its switch has named no input on screen for
    // looks in a row while its video is not known, that instead (B2).
    bool noWitnessOfThePower(std::optional<bool> boardSays) const;
    base::Error powerUnknown() const;
    // (`outdone`: something newer than the look was heard meanwhile, of which the look may have read the older: it is
    // still to be looked at again.)
    void lookOver(Status status, bool outdone = false, bool videoForgotten = false);
    // A look found that it could not ask: said as what that is (a KVM that is there and does not sign
    // this program in is no KVM that is away).
    void lookFailed(const base::Error& why);
    // Whether the KVM is there at all, asked with no password and no session where it was not heard
    // from of late: the error where it is gone, nothing where it is there.
    void stillThere(std::function<void(std::optional<base::Error>)> then);
    // A picture has come: what it says of the computer's video. `signal`: whether the computer
    // sends a picture, where the picture came with kvmd's word on that. `size`: of the computer's
    // own picture, where this one came as captured and is the computer's; else none. `order`: the
    // reading of the signal it was asked as (writeSignal).
    void pictureSays(quint64 order, std::optional<bool> signal, QSize size);
    // What a reading of the signal begun as `order` (m_signalReads, taken as it began) says of it, written as the KVM's
    // last word (m_signalSaid) where no reading begun after it was written first; dropped otherwise.
    void writeSignal(quint64 order, std::optional<bool> signal);
    // Puts what the last picture said where the state of a look said nothing; true: it did.
    bool standIn(Status& status) const;
    // Another computer is on the KVM's screen than what was seen showed: the pictures that are
    // kept, and the failures held, what the last one said, and what a picture that is on its way
    // will bring.
    void forgetWhatWasSeen();
    // Its video is not known of the computer on screen now (m_videoUnknownFrom): the first look that begins after
    // the one under way, and says whether there is a picture, says it. And for the next driver of this KVM.
    void noteTheVideoUnknown();
    void noteTheNameOfTheInputOnScreen(const kvmd::Ports& ports);
    // Whether a picture of the KVM has come within the last moments, so that its video is awake:
    // no longer ago than what is known of a KVM counts as how it is (Pace::freshMs). For a
    // stream's question that a gateway answered in the KVM's place (KvmdStream).
    bool sawItsVideoAwake() const;
    // `firstContactMs`: how long it waits for a look at the most (Pace::firstContactMs; less for a picture asked anew,
    // what its patience has left: the outside review of 0.3.0, part B, z2.6).
    void expectUp(int firstContactMs, const std::function<void(std::optional<base::Error>)>& then);
    // `anew`: for askNewSnapshot, which is not handed a picture somebody had before. `askedAt`: as picture's (here
    // where the picture handed out was of the screen before another computer came onto it in the turn it waited).
    void askPicture(int width, bool anew, std::function<void(base::Result<Snapshot>)> done, qint64 askedAt = -1);
    // `askedAt`: where this asking begins anew for another (the screen changed under the one before), when that one
    // was made, whose patience it keeps; none (-1): it is its own.
    void picture(const QString& size, qint64 arrived, bool anew,
                 const std::function<void(base::Result<Snapshot>)>& done, qint64 askedAt = -1);
    void fetch(const QString& size, qint64 asked);
    // What a question for a picture of that size brought, to whoever waits for it: of the screen as it was when it was
    // asked (`screen`: m_screen then). Where another computer came onto the screen since, nobody is handed that
    // picture, and whoever waits asks anew (the outside review of 0.2.1, 2.15).
    void landed(const QString& size, const base::Result<Snapshot>& result, quint64 screen);
    void later(std::function<void()> what);
    qint64 now() const { return m_pace.clockBy ? m_pace.clockBy() : m_clock.elapsed(); }
    // The clock every driver of a wall shares, by which one hands the next what it keeps (KvmdKept), in milliseconds:
    // the test's where it names one (Pace::clockBy), else the PC's steady clock; and a time of it in now()'s terms.
    qint64 sharedNow() const;
    qint64 nowOf(qint64 shared) const { return now() - (sharedNow() - shared); }
    // kvmd's word of no switch, as this driver counts it, handed to whoever keeps it beside the driver (KvmdKept), and
    // told.
    void keepTheNoSwitch();

    // The power board (kvmd_board.cpp). Where its holds are kept, and what this KVM is found by there.
    BoardHolds& boards() const;
    BoardHolds::Of boardOf() const;
    // Which button of the power board a press presses, chosen by what its board says of the computer at the press's
    // own read (on, off, or not said): the restart after a mount's (4-F2 of the outside security review of 0.3.0).
    using ChosenByTheBoard = std::function<QString(std::optional<bool> on)>;
    // act(), with a read first (Ask::readFirst) of a question that goes as a plain one, a press of its power board
    // among them: the press of a restart after a mount (restartForMedia), its button chosen by the board (`chosen`;
    // none: `what` as it is).
    void actAfterARead(const Action& what, Ask::ReadFirst readFirst, std::function<void(base::Result<Done>)> done,
                       ChosenByTheBoard chosen = {});
    // A press, from the asking to the answer; and after the board answered yes and the button's hold is over, the
    // change it must bring looked for (`before`: whether the computer was on before it, where that is known). Where
    // `chosen` is given, `kind` is what it says at the board's read, and `click` presses that button.
    void pressBoard(const QString& kind, Ask click, std::function<void(base::Result<Done>)> done,
                    ChosenByTheBoard chosen = {});
    // The computer's screen at a moment, for a reset (kvmd_reset.cpp, C9l): as its streamer says it and as its newest
    // picture shows it, shrunk to the screen watch's squares (none where it has no signal or none could be read); and
    // which computer was on it as it was asked (m_screen then: F6 of the outside code review of 0.4.0). On a KVM of
    // several inputs, the one its switch said was on screen as it was read just before the press, by its number and
    // name (`input`: F4 of the outside code review of 0.4.0); where that could not be read, why its restart is not
    // looked for (`unjudged`: said when the button is let go).
    struct ScreenThen {
        std::optional<bool> signal;
        QSize size;
        QByteArray squares;
        quint64 screen = 0;
        std::optional<std::pair<int, QString>> input;
        QString unjudged;
    };
    // The click itself, once the board said it is not busy: `before`, whether the computer was on before it; `screen`,
    // a reset's screen just before it; `chosen`, what chose its button. The board is read once more right before it
    // where anything was read after the board's own read (its switch; a reset's screen, `screenRead`), and before it
    // goes again signed in anew.
    void sendTheClick(const QString& kind, Ask click, std::optional<bool> before,
                      const std::function<void(base::Result<Done>)>& over, const std::optional<ScreenThen>& screen,
                      const ChosenByTheBoard& chosen, bool screenRead);
    // `then`, once the board's hold as BoardHolds keeps it is over.
    void afterTheButtonsHold(const BoardHolds::Of& board, const std::function<void()>& then);
    // What the board says at this moment, before a press: asked all the same where its line says it (a Comet's line
    // says its board as it read it last, and `busy`, half a second long, was never seen there), a second time where
    // the first answer says there is no board; busy where either says so; the computer's power by the answer, else by
    // the line, as it says it once the answer is in (not said where the line said otherwise while it was read). (The
    // web's `_board_now(ask=True)`.)
    // (`line`: the line of its own it is asked on, Ask::on.)
    void askTheBoard(const std::function<void(std::optional<bool> on, bool busy)>& then, const Ask::Line& line);
    void askTheBoardAgain(int left, const std::function<void(std::optional<bool> on, bool busy)>& then,
                          const Ask::Line& line);
    // `words`: how many words the board had said on its line when the click was answered.
    void afterTheHold(const QString& kind, std::optional<bool> before, quint64 words,
                      const std::function<void(base::Result<Done>)>& over, const std::optional<ScreenThen>& screen);
    // One look for the change a press must bring, and the answer once it is seen or the time is up.
    struct Watch {
        bool wanted = true;   // the computer's power, as it is to be after the press
        bool said = false;    // the board has said whether the computer is on since
        bool settled = false; // the press was answered
        quint64 words = 0;    // the board's words on its line when the click was answered: what it said before is no
                              // witness of what the press did
        std::function<void(base::Result<Done>)> over;
        void settle(const base::Result<Done>& result);
    };
    void lookForTheChange(const std::shared_ptr<Watch>& watch);
    // A reset judged by the screen (kvmd_reset.cpp, C9l): read just before the press (none where it cannot tell a
    // change, or not in time); and looked at after it until it changes.
    // (`read`: whether anything of its screen after the press was read that a change could be told by: F7 of the
    // outside code review of 0.4.0. `began`: when it began, by now(): its streamer is read every
    // Pace::resetLookEveryMs from then, on a timer of its own. `streamerOut`, `pictureOut`, `judging`: a read of its
    // streamer, a picture of its screen, a read of its switch for a change seen, under way: one of each at a time, and
    // none of the first two while the third is: F7 of the outside code review of 0.4.0.)
    struct RestartWatch {
        ScreenThen before;
        bool settled = false;
        bool read = false;
        qint64 began = 0;
        bool streamerOut = false;
        bool pictureOut = false;
        bool judging = false;
        std::function<void(base::Result<Done>)> over;
        void settle(const QString& note);
    };
    // What its streamer says of its screen now (`then`): nothing where the read is not wanted any more as it answers
    // (`wanted`), or where a reading of the signal begun after it was written first (writeSignal), and then nothing
    // starts from it; else what it said (nothing of it where it failed), its signal written as the KVM's last word
    // where it is of the computer whose video is known to be on screen (D5).
    void streamerNow(const std::function<bool()>& wanted, const std::function<void(std::optional<ScreenThen>)>& then);
    // Its picture now, shrunk to the screen watch's squares beside the interface, as `now` with them (`then`, only
    // while it is wanted).
    void pictureNow(const ScreenThen& now, const std::function<bool()>& wanted,
                    const std::function<void(const ScreenThen&)>& then);
    // Which input its switch says is on screen, by its number and name (a newer read of it shown already: that one's
    // word); none where that could not be read.
    void inputNow(const std::function<void(const std::optional<std::pair<int, QString>>&)>& then);
    void screenBefore(const std::function<void(const std::optional<ScreenThen>&)>& then);
    // Whether a reset's screen is read here at all (a picture of it can be: Pace::shrinkBy).
    bool screenReadable() const;
    static bool restarted(const ScreenThen& before, const ScreenThen& now);
    void watchTheRestart(const ScreenThen& before, const std::function<void(base::Result<Done>)>& over);
    // The watch's timer: its streamer read at every Pace::resetLookEveryMs from when it began (the `count`th),
    // where none is out and no change is being judged.
    void tickTheRestart(const std::shared_ptr<RestartWatch>& watch, qint64 count);
    void readTheRestart(const std::shared_ptr<RestartWatch>& watch);
    // A change read after the press, judged: the restart, and on a KVM of several inputs only where its switch says the
    // same input is on screen as before the press.
    void judgeTheRestart(const std::shared_ptr<RestartWatch>& watch);
    void sawTheBoard(const std::shared_ptr<Watch>& watch, std::optional<bool> on);
    // A message on the line for events: kept where it is the board's state and says something new (boardSaid).
    void heardOnTheLine(const QByteArray& message);

    // A Fingerbot paired with the KVM (kvmd_fingerbot.cpp). What the KVM said of it, kept in BoardHolds beside the
    // hold.
    BoardHolds::Fingerbot fingerbotSaid() const { return boards().fingerbot(boardOf()); }
    // The KVM said whether one is paired, on a line for its events.
    void fingerbotHeard(bool paired);
    // A Fingerbot as the card says it: where the KVM said one is paired, and is not stock kvmd.
    std::optional<core::Fingerbot> fingerbotNow() const;
    // What stands against a Fingerbot's press now: a hold of either button, or a word of the KVM's of a moment ago
    // that none is paired, or nothing said when it was asked. `mine`: the press's own reservation
    // (m_fingerbotReserved), which stands against nothing while it is still the one out; 0: none yet.
    std::optional<base::Error> fingerbotNotNow(quint64 mine = 0) const;
    void pressFingerbot(const QString& kind, std::function<void(base::Result<Done>)> done);
    // `then` once no question to the Fingerbot is out (its battery's, of any driver of the KVM).
    void afterTheFingerbotsTurn(const std::function<void()>& then);
    // Asks, on a line of its own to the KVM's events, whether one is paired: what it said, or nothing where it said
    // nothing within Pace::fingerbotAskWithinMs; an error where the line could not be had.
    void askWhetherOneIsPaired(std::function<void(base::Result<std::optional<bool>>)> then);
    void clickTheFingerbot(const QString& kind, const std::function<void(base::Result<Done>)>& over);
    // Its battery asked in the background, where one is paired and it is time (Pace::batteryEveryMs).
    void batterySoon();

    // Its virtual media (kvmd_media.cpp). What its notes of images carried there know it by: its address, and its
    // certificate where it is known by one.
    QString mediaKey() const;
    // Whether a look asks the state of its drive (the web's `_msd_look`).
    bool driveIsDue() const;
    // GET /api/msd: what is kept of it (kvmd::msdKept) once it is noted.
    void askTheDrive(bool urgent, bool vital, std::function<void(base::Result<QJsonObject>)> then);
    // The state of its drive as it was said (on the line: `onTheLine`), noted; where that changes what its card says of
    // it, the card is due to be looked at again, and that is said (statusChanged).
    void driveSaid(QJsonObject state, bool onTheLine);
    // One of kvmd's changes of its drive or storage, sent once; why not, in the web's words (`what` it did not do).
    // (With a read first, where it has one: Ask::readFirst.)
    void changeTheDrive(const QString& path, const QUrlQuery& query, const QString& what,
                        std::function<void(std::optional<base::Error>)> then, Ask::ReadFirst readFirst = {});
    // Its storage asked until it lists an image, no longer lists it (in a list read whole: kvmd::Listed::whole), or
    // lists it whole at a size (listedUntil).
    struct ListedNow {
        QJsonObject state;
        std::optional<MediaImage> image;
        bool whole = true;
    };
    enum class Until { Listed, Gone, WholeAt };
    struct Listing {
        QString name;
        Until until = Until::Listed;
        qint64 whole = 0;
        qint64 deadline = 0;
        std::optional<ListedNow> last;
        std::function<void(base::Result<ListedNow>)> then;
    };
    void listedUntil(const QString& name, int withinMs, Until until, qint64 whole,
                     std::function<void(base::Result<ListedNow>)> then);
    void listingRound(const std::shared_ptr<Listing>& listing);
    // A mount whose image was chosen as asked, connected (connectChosen): read back, and the machine restarted where
    // that is asked.
    void connectChosen(const MediaMount& mount, bool restart, const std::function<bool(const MountedMedia&)>& asAsked,
                       const std::function<void(base::Result<MediaDone>)>& done);
    // A mount whose connect kvmd answered yes to, and that is not as it was asked (`now`: what is in its drive;
    // `thisOne`: that is `image`, as kvmd names it). What is in it was put there by that connect (kvmd takes one only
    // while nothing is connected), this image otherwise or another client's choice in the moment between: taken out
    // again, read back, and said. What cannot be read is left as it is, and said.
    void mountedOtherwise(const std::optional<MountedMedia>& now, const QString& image, bool thisOne,
                          const std::function<void(base::Result<MediaDone>)>& done);
    // The machine restarted for the image in its drive, and what came of it said after `before`: why the mount itself
    // did nothing, where the image was in the drive already.
    void restartMounted(const MediaMount& mount, const QString& before,
                        const std::function<void(base::Result<MediaDone>)>& done);
    // The machine restarted after a mount (MediaMount::machine: what it is called in a sentence), where its switch
    // shows the input the mount names still, read right before the press (mediaInputStill): a note, or why not. Its
    // streamer is asked first whether there is a picture (`saysNoPicture`: it plainly says that there is none), then
    // the press.
    void restartForMedia(const MediaMount& mount, std::function<void(base::Result<QString>)> then);
    void pressForMedia(const MediaMount& mount, bool saysNoPicture,
                       const std::function<void(base::Result<QString>)>& then);
    // Whether what a mount connects, or a restart after it presses, goes to the computer it was asked for (the second
    // security review of 0.3.0, 4-C2), its switch read now, as for keys (keysFor): the read first of either
    // (Ask::readFirst), which then goes within Pace::keysAfterReadMs of that read's answer, or not at all (`by`).
    // Nothing where it does, else why not (`input_changed`, ending in `nothing`, what was not done). A mount that names
    // no input: only on kvmd's own word that it has no switch, and never of a KVM that has shown several. One that
    // names one: where its switch shows another, calls that one otherwise, or does not say, or a newer read shown
    // already does so, refused. What the read said is what the status says from then on, as a read before keys
    // (switchReadBeforeKeys).
    void mediaInputStill(const MediaMount& mount, const QString& nothing, const Ask::Line& line,
                         const Ask::ReadThen& then);
    // An upload, from its asking to its answer (kvmd_media.cpp): carried on its own line, read back from what kvmd
    // answered, and over.
    struct Upload;
    void carry(const std::shared_ptr<Upload>& upload, const QByteArray& token);
    void written(const std::shared_ptr<Upload>& upload, const QByteArray& token,
                 const base::Result<DeviceAsker::Reply>& reply);
    // What it came to: cut off before its answer (`why`; `failed`: its file could not be read), not taken whole, or
    // taken whole and listed so; and the words for what a discard left where it left nothing.
    void cutOff(const std::shared_ptr<Upload>& upload, const base::Error& why, const QString& failed,
                const std::optional<QString>& left);
    void notWhole(const std::shared_ptr<Upload>& upload, int status, std::optional<qint64> written,
                  const QString& detail, const std::optional<QString>& left);
    void listedAfter(const std::shared_ptr<Upload>& upload, const base::Result<ListedNow>& listed);
    static QString nothingLeft();
    void uploadOver(const std::shared_ptr<Upload>& upload, const base::Result<MediaUploaded>& result);
    static base::Error stoppedBefore();
    // What a write that ended otherwise left of `name`, taken off where kvmd did not take it off itself (the web's
    // `media_discard`): nothing said where nothing is left, else what is.
    void discard(const QString& name, std::function<void(std::optional<QString>)> then);
    void discardOnceIdle(const QString& name, qint64 until, std::function<void(std::optional<QString>)> then);

    Where m_where;
    // Its password, for as long as it signs in with it: its own, written over when it goes (wiped.h; from the outside
    // review, F5).
    SecretText m_password;
    Pace m_pace;
    // How it asks the KVM a question, as every family's driver does (device_asker.h).
    DeviceAsker m_asker;
    QElapsedTimer m_clock;

    // (Of a KVM that asks for a two-factor code: none here. Its session is held where a driver made anew finds it.)
    QByteArray m_token;
    // What its session is held by, where it asks for a two-factor code; and the code that is on its way (none: none).
    KvmdCodes::SignIn m_codesOf;
    std::shared_ptr<CodeOut> m_codeOut;
    // Who waits to hear whether a session holds (askWhetherItHolds), by the session that was asked about.
    QHash<QByteArray, QList<std::function<void(SessionIs, const base::Error&)>>> m_holdsAsked;
    qint64 m_videoAuthRetryAt = 0;
    QList<QPointer<DeviceLine>> m_videoLines;
    bool m_signingIn = false;
    std::shared_ptr<SignInOut> m_signInOut; // the sign-in that is out, on its own line; none when none is
    bool m_toldItsCertificate = false;
    // When a sign-in's line last heard the KVM (by m_clock; -1: never), and what one refused for its certificate
    // was shown: as this driver's own line's are.
    qint64 m_signInLineHeardAt = -1;
    QByteArray m_signInLineShowed;
    // Whether the KVM was heard just now, on this driver's own line or on a sign-in's.
    bool heardJustNow() const;
    // What a sign-in's line that is over heard and was shown (or a keys' line, the certificate it was shown).
    void heardOn(const DeviceAsker& line, bool heard);
    void heardOn(const QByteArray& shown, bool heard);
    QList<std::function<void(base::Result<QByteArray>)>> m_waitingForToken;
    // The typings (Ask::types) that wait to be handed to their line, each with whoever is owed its answer: emptied
    // where a stop answered it (stopTyping), which then never goes.
    QList<std::shared_ptr<std::function<void(base::Result<Reply>)>>> m_typingsWaiting;
    // The keys' lines not let go of yet: let go of with this driver, which nothing of theirs is told from then on.
    QList<std::shared_ptr<KvmdKeysLine>> m_keysLines;
    // How many stops were said (stopTyping): a typing handed to its line looks whether one was said since, before it is
    // asked again after a refused session.
    quint64 m_typingStops = 0;
    // What came of the last sign-in of this driver's that let it nowhere, in its own words, and the
    // hold it noted then as the pacing kept it: heldSignIn says those words while that very hold
    // stands. Held here, until m_signInRetryAt, is only a session it was given and refuses.
    std::optional<base::Error> m_signInError;
    std::optional<SignInPacing::Kept> m_heldAs;
    qint64 m_signInRetryAt = 0;
    qint64 m_heardAt = -1; // by m_clock: when the KVM last answered anything
    // A certificate came to be known as withdrawn (RevokedCertificates), and this KVM, let in on Windows' word, has not
    // answered since whether it is there: that it was heard a moment ago says nothing of it (stillThere).
    bool m_toBeAskedAnew = false;

    int m_failures = 0; // attempts in a row that found it away
    qint64 m_downUntil = 0;
    std::optional<base::Error> m_downError;
    bool m_inPassing = false; // the failure came of something a person asked for, not of looking
    std::optional<qint64> m_lastOkAt;

    std::optional<Status> m_status;
    qint64 m_statusAt = 0;
    // What the last picture said of the computer's video, and when: for where a look's state
    // says nothing of it (status()). The size has a time of its own: of the last picture as
    // captured, which is the only kind that says one. And whether the last look's state said
    // each of the two.
    struct Sight {
        std::optional<bool> signal; // nothing: the picture came without kvmd's word on that
        qint64 at = 0;              // when the last picture came, whatever it said
        QSize size;                 // of the computer's own picture; none: no picture as captured has said
        qint64 sizeAt = 0;          // when a picture as captured last said so
    };
    std::optional<Sight> m_sight;
    bool m_stateSaysSignal = false;
    bool m_stateSaysSize = false;
    // Whether the computer on screen sends a picture, as the KVM last said it: in its state, at a look whose word was
    // of that computer, or with a picture of it (none: not said of it yet). Stock kvmd runs its streamer only while
    // somebody watches, and says nothing of the signal while it rests: what it said last stands then, and the card says
    // "no signal" on, rather than "online" each time nobody watches and "no signal" each time somebody does, an alert
    // and its end in pairs (the web's _signal_said, 0.4.0; D5). Let go of with what was seen of the screen
    // (forgetWhatWasSeen).
    std::optional<bool> m_signalSaid;
    // The readings of the signal, a look's, a picture's and a reset's read of its streamer, in one order: a number
    // taken as each begins (m_signalReads); what one says is written only where none begun after it was written first
    // (m_signalWritten, the number of the last written), and is dropped otherwise, and so is every one begun before
    // another computer came onto its screen (forgetWhatWasSeen). F6 of the outside code review of 0.4.0 (F2 of its
    // security review): a reset's read that answered after its time wrote over a newer look's word.
    quint64 m_signalReads = 0;
    quint64 m_signalWritten = 0;
    quint64 m_lookOrder = 0; // the look under way's
    bool m_looking = false;
    quint64 m_look = 0; // counts the looks
    // Another computer came onto its screen (forgetWhatWasSeen), or this driver of a KVM kept as one of several inputs
    // knows of none on screen yet (keepWith), and no look that began after has said its video yet (answered, with a
    // word of whether there is a picture: its streamer's, or a picture's): the number (m_look) of the first look that
    // does. Nothing: its video is as a look said it. What a status says of the video (signal, size) while this is set
    // may be another computer's, and the power board's "off" is no witness of the power then: never taken for "off"
    // (noWitnessOfThePower; Status::videoUnsure; the third re-check of the outside review of 0.2.1, t2.1; z2.2).
    std::optional<quint64> m_videoUnknownFrom;
    // Of the looks that answered and could have said that video (from m_videoUnknownFrom on), how many in a row, the
    // last the latest, found no input on screen named by its switch, of a KVM that has shown several inputs (lookOver);
    // none again wherever that video is noted as not known anew. What a refused short press says by it (powerUnknown:
    // the release review of 0.3.0, part B, B2); nothing else goes by it.
    int m_looksNamingNoInput = 0;
    PowerLight m_light;        // whether its power light is wired to its board, as the looks found it (seeTheLight)
    quint64 m_awaitedLook = 0; // the look a picture last waited for
    int m_sourceWidth = 0;
    kvmd::About m_about; // as it last said it: where its newest answer does not, what it said before stands
    std::optional<qint64> m_aboutAt;
    bool m_aboutUnsaid = false; // its newest answer did not say it, and it is asked again soon (Pace::aboutAgainMs)
    std::optional<qint64> m_onePortAt; // when it last said that it has one computer
    // Which computer is on its screen as far as this driver knows: by its last look, or by having
    // put another there itself since.
    std::optional<int> m_portSeen;
    // What its switch called the input on screen when it was last seen, and which input that is (the outside review of
    // 0.2.1, 2.15: the same input called otherwise is another computer to what was seen of its screen).
    std::optional<QString> m_portNameSeen;
    int m_portNameSeenOf = -1;
    // Of the reads of its switch (a look's, and one right before keys), by the order they were asked in: the number of
    // the last asked, and of the one whose computers its status shows, with what that one said. A look that ends after
    // a newer read shows what that said, not its own (the outside review of 0.2.1, 2.10: it put back the computer shown
    // before, as fresh).
    quint64 m_switchAsked = 0;
    quint64 m_switchShownBy = 0;
    std::optional<kvmd::Ports> m_switchShown;
    // How many reads of its switch are out, a look's and those beside one (not those right before keys).
    int m_switchReadsOut = 0;
    // A read of its switch beside a look (readTheSwitchBeside) is out, and what waits for it: a look that comes to read
    // its switch meanwhile (lookFurther) asks none of its own, and is told what that one said as it comes in, so that
    // no more than one read is out at a time (SPEC.md section 8; the second re-check of the outside review of 0.2.1,
    // r2.4).
    bool m_besideReadOut = false;
    int m_lookPartsOut = 0; // the parts of the look under way not in yet (lookFurther: one look at a time)
    std::vector<std::function<void(quint64 read, const std::optional<kvmd::Ports>& ports)>> m_besideJoined;
    // The look that ended last ended outdone by a read of its switch asked after it (lookOver's `outdone`): what it
    // brought is no fresh word of the input on screen (lookAtItsInput; r2.2).
    bool m_lastLookOutdone = false;
    // It has shown this driver, or one before it of the same KVM, several inputs, at any look (the web's
    // _shown_several): its board may be another computer's than the one on screen, and no note is made of its wires
    // (noteThePower). A driver made anew for a change of where the KVM is or of what it is known by begins with none
    // (KvmdKept), as the web's client for another.
    bool m_shownSeveral = false;
    // The stretch of reads of its switch, none further apart than the gap, at which kvmd has said that it has none:
    // since when, and when it was last read so (by m_clock; nothing: it did not say so at the last); and how long that
    // word was watched before this stretch, since anything else was said (in runs before as well: KvmdKept).
    std::optional<qint64> m_noSwitchSince;
    qint64 m_noSwitchHeardAt = -1;
    qint64 m_noSwitchWatched = 0;
    // When it was let go of last, by this driver or one before it of the same KVM (KvmdKept; by m_clock): letGoLately.
    std::optional<qint64> m_letGoAt;
    // What it said last of its plain address was that it sends everybody on to HTTPS (an answer of any question, or of
    // a sign-in): the next sign-in asks first with no password, however lately it was heard (signIn). Until a sign-in
    // that kvmd answered with a pass.
    bool m_sentOnToHttps = false;
    std::shared_ptr<KvmdKept> m_kept;
    // Let go of (retire): what was kept with it, which it tells of several inputs seen late and nothing else.
    std::weak_ptr<KvmdKept> m_severalTo;
    bool m_retired = false;
    bool m_usbUnsure = false;            // another one is than was, and it has not found its keyboard there yet
    std::optional<bool> m_mouseAbsolute; // mouseAbsolute()
    // Whether it is GL.iNet's firmware (it answered /api/upgrade/version in GL.iNet's shape: true), stock kvmd (it
    // answered 404 there: false; one known for GL.iNet's only once it has said so for Pace::glinetHeldMs, from
    // m_glinetGoneAt on), or not known (not asked yet, or what it answered said neither, which leaves what was known as
    // it was). Only to a GL.iNet KVM does its session go in the address of a line to /api/ws as well as in
    // the cookie, as GL.iNet's own page sends it (SPEC.md section 8): stock kvmd writes the address of every request
    // into its log, where the session would stand for whoever reads it.
    std::optional<bool> m_glinet;
    std::optional<qint64> m_glinetGoneAt;
    // When its power board last said that it is there, and what it said then of the computer (keepTheBoard).
    std::optional<qint64> m_boardAt;
    std::optional<bool> m_boardPower;
    // A press of its board is under way (pressBoard); its click is out, by its number in BoardHolds (0: none is), and
    // the button's hold it asked for.
    bool m_pressing = false;
    quint64 m_pressOut = 0;
    quint64 m_pressReserved = 0; // the board held for a press of this one's from its look to its click's going out
    qint64 m_pressOutHeldMs = 0;
    // What the board said last on the line that keeps the video awake, and when that line was last heard from (by
    // m_clock; -1: never); how many new words the board said there, all lines together; and that count when the look
    // under way began (a word that comes meanwhile has the look's end leave the card due for another).
    std::optional<QJsonObject> m_lineBoard;
    qint64 m_eventsHeardAt = -1;
    quint64 m_boardWords = 0;
    quint64 m_boardWordsAtLook = 0;
    // A Fingerbot's press whose click is out, by its number in BoardHolds (0: none is), and how long it may hold the
    // button from when it went; a line opened to ask whether one is paired; a question of its battery of this driver's.
    quint64 m_fingerbotOut = 0;
    quint64 m_fingerbotReserved =
        0; // the buttons held for a press of this one's from its look to its click's going out
    qint64 m_fingerbotMayTakeMs = 0;
    std::unique_ptr<AwakeLine> m_fingerbotLine;
    bool m_askingBattery = false;
    // The state of its drive as kvmd last said it (kvmd::msdKept), when that was (by m_clock), and when its line for
    // events last said it.
    std::optional<QJsonObject> m_msd;
    std::optional<qint64> m_msdAt;
    std::optional<qint64> m_msdHeardAt;
    bool m_askingTheDrive = false; // a look's question of it is out
    // The image on its way to it; none: none is.
    std::shared_ptr<Upload> m_upload;

    QHash<QString, Frame> m_frames;
    QSet<QString> m_unseen; // the sizes whose picture nobody was handed yet
    QHash<QString, std::pair<qint64, base::Error>> m_frameErrors;
    QHash<QString, qint64> m_fetching; // the sizes a picture is on its way for, and since when
    QHash<QString, QList<std::function<void(const base::Result<Snapshot>&, quint64 screen)>>> m_waitingForFrame;
    quint64 m_screen = 0; // counts the times another computer came onto its screen (forgetWhatWasSeen)
    qint64 m_wantedAt = 0;
    qint64 m_awakeSince = 0; // when the line that keeps it awake was asked for
    std::unique_ptr<AwakeLine> m_awake;
    QTimer m_awakeTimer;
    // The stream of pictures that is open or being opened, which is its caller's: one at the
    // most (watch()).
    QList<KvmdStream*> m_streams;
    // The session under which the KVM refused its stream although it had only just given that
    // session, and until when no stream is asked for under it again (KvmdStream).
    QByteArray m_streamRefusedUnder;
    qint64 m_streamRefusedUntil = 0;
    // The same for the line for keyboard and mouse (passWasRefused). A line's refusal has had
    // the pass forgotten, and the next that is given is the one "only just given"; which pass
    // that is, until a line was let in under it; and the pass under which the line itself is
    // what the KVM refuses, and until when no line is handed out under it.
    bool m_lineHadThePassForgotten = false;
    QByteArray m_givenAfterALinesRefusal;
    QByteArray m_lineRefusedUnder;
    qint64 m_lineRefusedUntil = 0;
};

} // namespace qkvm::core
