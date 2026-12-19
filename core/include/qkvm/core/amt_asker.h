#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringView>
#include <QUrl>

#include <qkvm/base/result.h>
#include <qkvm/core/amt_answers.h>
#include <qkvm/core/device_asker.h>
#include <qkvm/core/kvm_times.h>
#include <qkvm/core/sign_in_pacing.h>
#include <qkvm/core/wiped.h>

namespace qkvm::core {

// What Intel AMT engines said of the passwords offered to them, beside the noes the pacing counts (the web's _SIGN_INS
// and _LAST_TRIED; docs/amt-design.md sections 1 and 2): which each engine took, and until when a refusal of one it
// took is the engine refusing this PC rather than a verdict on the password. An engine refuses sign-ins from one
// address for a while after failed ones, on both of its ports, whatever the password then (five real ones, 2026-11-17,
// in the web's notes): a plain no to a password it took before is tried once more; refused again, it is the engine
// refusing this PC, and nothing is sent for `refusingWaitMs`; refused after that wait, it is tried once more
// `lastTryMs` later; only then is a no a verdict, waited out as every family's (SignInPacing). Kept by the marks of the
// pacing, one for both ports (AmtAsker::markOf), in memory only, for as long as the program runs: the pacing's file
// keeps its version, and 0.2.1 reads it as ever.
//
// On the interface thread.
class AmtSignIns {
public:
    // Passwords remembered as taken: the oldest go first.
    static constexpr qsizetype mostKept = 2048;
    // `clockMs`: milliseconds on a steady clock (a test's own); none: this program's.
    explicit AmtSignIns(std::function<qint64()> clockMs = {});
    AmtSignIns(const AmtSignIns&) = delete;
    AmtSignIns& operator=(const AmtSignIns&) = delete;
    AmtSignIns(AmtSignIns&&) = delete;
    AmtSignIns& operator=(AmtSignIns&&) = delete;
    ~AmtSignIns() = default;

    // The program's own, for every asker that is given no other.
    static AmtSignIns& program();

    // The engine took it: a refusal of it from now on is first taken for the engine refusing this PC.
    void taken(const SignInPacing::Mark& mark);
    // Whether the engine took it and has not refused it since.
    bool takenBefore(const SignInPacing::Mark& mark) const;
    // Whether a hold of it is said as the engine refusing this PC, and not as a wrong password or a sign-in that came
    // to nothing: while the wait the engine's refusal set stands (`refusingWaitMs`, or `lastTryMs` before the last
    // try). Once it has run out, a hold of another kind is said as its own (R9); a refusal then is judged by refused().
    bool refusing(const SignInPacing::Mark& mark) const;
    // ...and whether the try that stands is the last before a verdict.
    bool lastTry(const SignInPacing::Mark& mark) const;
    // The engine said no to it, on either port, after every try it gets: true where that is the engine refusing this PC
    // (no verdict: the pacing is told to wait `refusingWaitMs`, or `lastTryMs` before the last try, as a device's own
    // "come back then"), false where it is a verdict (one more no in a row: SignInPacing::saidNo). `answering`: the
    // sign-in it answered, as SignInPacing::sent handed it back, where one went.
    bool refused(const SignInPacing::Mark& mark, SignInPacing& pacing, const SignInPacing::Steps& steps,
                 qint64 refusingWaitMs, qint64 lastTryMs, const std::optional<SignInPacing::Sent>& answering = {});
    // Everything kept of the engine at this address (its card taken off the wall); but what a sign-in that is out still
    // stands on (by `pacing`, as SignInPacing::forgetPlace keeps it), which its answer settles.
    void forgetPlace(const QUrl& address, const SignInPacing& pacing);
    // How many are kept.
    qsizetype kept() const { return m_kept.size(); }

private:
    struct Kept {
        bool taken = false;
        qint64 untilMs = 0; // of one refused: until when a refusal of it is the engine refusing still
        bool lastTried = false;
        quint64 order = 0;
    };
    qint64 now() const;

    std::function<qint64()> m_clockMs;
    quint64 m_order = 0;
    QHash<SignInPacing::Mark, Kept> m_kept;
};

// Asks a PC's Intel AMT engine WS-Management questions (docs/amt-design.md sections 1 and 2), signed in by Digest:
// SOAP by POST to /wsman, on one connection, one question at a time in the order asked, each signed anew with the
// nonce the engine last handed out and a count one higher than the last for that nonce. Every sign-in has three
// outcomes, as the web's:
//
// * yes: a SOAP answer, or the fault AccessDenied (let in, and not allowed this);
// * no: a 401 with a fresh challenge (one that says the nonce ran out is answered once more, and is no verdict),
//   counted by the pacing; a no to a password the engine took before is the engine refusing this PC (AmtSignIns);
// * neither: a 5xx or 429 to the question asked without the password, a 401 without a challenge or from what does not
//   say it is an engine, a nonce said twice to have run out (T15), an answer to a signed one that is not SOAP, or none
//   (a once more after a nonce that ran out, which went nowhere as its line was closed after that, among them: R3):
//   held back as a sign-in that came to nothing, never offered at every look. But where a sign-in heard a plain no to a
//   password the engine took before and went once more for it, whatever that comes to short of a yes is that no,
//   counted once: the engine refusing this PC (N2).
//
// A question asked without the password that is answered by anything but a Digest 401 gets no password at all (no
// Basic, no other kind); nor does one whose 401 does not say it is an engine's (amt::looksLikeAnEngine: its Server
// header, or its realm), nor any challenge after it that does not (over plain HTTP nothing else says what answers at
// the address: the outside review of AMT steps 1 to 4, M1). Every 401 is judged whole, whatever nonce it hands out:
// one from what does not say it is an engine, or with no challenge this answers, leaves none behind it, and the next
// sign-in asks without the password again (T2). Over plain HTTP whatever is signed (a sign-in, a question, a command)
// goes only on the line the engine was asked on without the password: where that line ended, the engine is asked
// without it on the new one first, a question once (one question more for each new line; an engine in the realm the
// password was taken in is asked the question then, with no sign-in counted), and a command is not bound (T1). Over
// TLS every new line shows the engine's certificate before a byte goes.
//
// Every sign-in is paced by its mark, one for both of the engine's ports (markOf), on the road "login": typing the
// password lifts both ports' waits (tryAfresh), and taking the card off the wall forgets them (forgetPlace), but those
// of a sign-in that is out (as SignInPacing::forgetPlace). While the engine refuses this PC, as either port found, with
// its wait not over, nothing signed goes, from an asker signed in before it either (T16).
//
// A command that is out when this goes keeps its line until its answer, and is told nothing (the design's section 4:
// a command is never aborted).
//
// A command (command()) is signed only under the nonce of an answer whoever sends it chose (the one that said which PC
// answers: the design's "identity before a command"), never signed in for, never asked again where its line fell, and
// never sent twice: a no to it is said, and whoever sent it asks which PC answers again.
//
// On the interface thread, as every driver is. Nothing here waits: every answer comes later, from the loop.
class AmtAsker : public QObject {
    Q_OBJECT

public:
    // Where the engine is and what it is known by: its card's address (https://host:16993 or http://host:16992), the
    // account, and over TLS the certificate it is known by (DeviceAsker::Where). `at`: where set, the one address every
    // question goes to, under the card's name in every other way (DeviceAsker::onlyTo; the design's H1: an asker per
    // address an identity answer came from). One it cannot be held to is refused: every question then says so
    // (DeviceAsker::heldToNoneCode), and nothing goes.
    struct Where {
        QUrl address;
        QString user;
        bool knownByCertificate = false;
        QByteArray certificate;
        QHostAddress at;
    };
    struct Pace {
        int connectWithinMs = kvm::letInWithinMs;
        // The longest nothing may come while an answer is waited for (the engine takes up to its OperationTimeout, 30
        // s, over a question), and while a sign-in's is (the web's sign_in_waits: its 8 s two and a half times).
        int quietMs = 30'000;
        int signInQuietMs = 20'000;
        int transferMs = kvm::transferMs;
        // The first wait after a no, and after a sign-in that came to neither yes nor no, as every family's
        // (SignInPacing); the engine refusing this PC (the web's REFUSING_WAIT, sixteen minutes) and the last try
        // after it (LAST_TRY, ninety seconds).
        int refusedHoldMs = 60'000;
        int signInRetryMs = 10'000;
        qint64 refusingWaitMs = qint64{16} * 60'000;
        qint64 lastTryMs = 90'000;
        // Where they are kept: none, the program's own (SignInPacing::program(), AmtSignIns::program()).
        std::shared_ptr<SignInPacing> pacing;
        std::shared_ptr<AmtSignIns> signIns;
    };

    AmtAsker(Where where, QString password, Pace pace, QObject* parent = nullptr);
    // A sign-in that is out when this goes keeps its line until its answer, which the pacing is told of then, as a
    // driver of every family leaves its sign-in's line (SignInPacing); a command that is out keeps it likewise, and its
    // answer is told to nobody.
    ~AmtAsker() override;
    AmtAsker(const AmtAsker&) = delete;
    AmtAsker& operator=(const AmtAsker&) = delete;
    AmtAsker(AmtAsker&&) = delete;
    AmtAsker& operator=(AmtAsker&&) = delete;

    const Where& where() const { return m_where; }

    // One question (an envelope of amt_answers.h's), signed in, and what came of it, handed to `then` later, exactly
    // once, unless this is gone by then: its answer, a fault among them (amt::Soap::isFault: whoever asked judges it),
    // or why there is none. Never answered from inside this call. Where its line fell, it is asked once more; but one
    // that moves something of the engine's on (`movesOn`: a Pull moves its place in a listing) may have been taken
    // where its line fell after it went: never asked again, and that is handed to `then` (T5).
    void ask(QByteArray envelope, std::function<void(base::Result<amt::Soap>)> then, bool movesOn = false);
    // One command (amt::powerChangeOf), before every question that waits (the design's M7), signed under `under` alone:
    // what an answer this asker gave was marked with (answeredUnder): the nonce it handed out, on the line and in the
    // realm that answer came on. Where this is not signed in under that nonce now (another came since: a no, one that
    // ran out, a sign-in), where the engine refuses this PC (T16), or where that line is gone (T1), or another line or
    // realm has handed out the same nonce since (R7), nothing goes: notBound(). It goes once: a no to it is
    // refusedBound() (it was not done; nothing signs in again for it), one without a challenge is said as that, and a
    // line that fell or an answer that did not come in time after it went is perhapsDone(), an answer that is neither
    // SOAP nor a refusal unreadableAnswer(): never asked again. Its answer, a fault among it, handed to `then` as
    // ask's.
    void command(QByteArray envelope, QByteArray under, std::function<void(base::Result<amt::Soap>)> then);
    // What the answer just handed to a `then` came under (read in that `then`, before anything else is asked): the
    // nonce, and which of this asker's lines and realms it came on (R7), as one mark to compare and to bind a command
    // to; empty where that was no answer of the engine's.
    const QByteArray& answeredUnder() const { return m_answeredUnder; }

    // The realm the password was taken in, while it is; empty where it is not known to be taken (never yet, or refused
    // since). Digest signs every question: this is what stands in for a session.
    const QByteArray& signedInRealm() const { return m_realm; }
    // A challenge came in another realm than the engine gave before (perhaps another engine has the address now: a new
    // lease): from then on, until whoever asks says it looked (looked), which PC answers is to be asked strictly.
    bool realmChanged() const { return m_realmChanged; }
    void looked() { m_realmChanged = false; }
    // Which of its lines, realms and sign-ins answers come on: one more at each question asked without the password (a
    // new line), at each challenge in another realm than the last, and at each sign-in anew after a plain no to
    // something signed (another engine in the same realm may have the address now, T14). An answer under another than
    // the one which PC answers was asked under is no word on that PC.
    quint64 era() const { return m_era; }

    // The mark of a sign-in with this password to this engine, the same on both of its ports (WS-Management's and its
    // redirection port's): road "login", the card's address, the user, the password (SignInPacing::what).
    static SignInPacing::Mark markOf(const Where& where, QStringView password);
    // A person has typed this password for this engine just now: tried as for the first time on both ports, but after a
    // sign-in with it that is out (SignInPacing::forget).
    static void tryAfresh(const Where& where, const QString& password, const Pace& pace);
    // Everything kept of sign-ins to the engine at this address (its card taken off the wall), on both ports.
    static void forgetPlace(const QUrl& address, const Pace& pace);
    // A no to this password on the engine's other port (its redirection port), judged as one on this port, which it is
    // to the engine (it refuses an address on both alike): the engine refusing this PC where it took the password
    // before, a verdict otherwise (AmtSignIns::refused). True for the first. `answering`: that sign-in, as
    // SignInPacing::sent handed it back.
    static bool refusedOnTheOtherPort(const Where& where, QStringView password, const Pace& pace,
                                      const std::optional<SignInPacing::Sent>& answering = {});
    // What stands against signing in with this password now, on either port: the engine refusing this PC, a refused
    // password, or a sign-in that is out or came to nothing; none where it may go.
    static std::optional<base::Error> heldNow(const Where& where, QStringView password, const Pace& pace);

    // Its words (the web's).
    static base::Error passwordRefused();
    static base::Error noPasswordSaved();
    static base::Error notSigningIn(const std::string& why);
    // The engine refusing this PC for a while (`last`: the next try is the last before a verdict), in minutes as `pace`
    // has them.
    static base::Error engineRefusing(bool last, const Pace& pace);
    // What asks for a Digest sign-in and does not say it is an engine: nothing of the password went to it; or, where it
    // refused a question signed for the engine that was there before (`itRefusedASignedOne`: that question, or a
    // command or question before it since an engine's last word), that question's Digest answer did, and nothing more
    // goes (1-N3, 030e-1-N3).
    static base::Error notAnEngine(bool itRefusedASignedOne = false);
    // Of a command: not sent, as this is signed in under another nonce than the one it was bound to; sent and refused
    // with a fresh challenge (it was not done); sent, and its answer not come or not readable (it may have been done:
    // code "timeout", the web's PerhapsDone).
    static base::Error notBound();
    static constexpr const char* notBoundCode = "not_bound";
    static base::Error refusedBound();
    static constexpr const char* refusedBoundCode = "refused_bound";
    static base::Error perhapsDone();
    static base::Error unreadableAnswer();

signals:
    // As DeviceAsker's: the certificate the engine showed, the first time, where it is the one it is known by.
    void showedItsCertificate(const QByteArray& der);

private:
    struct Question;
    struct SignInOut;
    using SignedIn = std::function<void(std::optional<base::Error>)>;

    SignInPacing& pacing() const;
    AmtSignIns& signIns() const;
    SignInPacing::Mark mark() const;
    // Whether what is signed goes only on the line the engine was asked on without the password: over plain HTTP (T1).
    bool signedOnItsLineAlone() const;
    // `signIn`: it does something the engine counts; `withThePassword`: signed, and so only on its line where
    // signedOnItsLineAlone; `answersTheChallenge`: signed with the challenge in hand, which, where the 401 that gave
    // it is the last answer and nothing was asked since (m_challengeJustGiven), may go once on a line made anew to the
    // address that 401 came from (DeviceAsker::Ask::anewToItsPeer). Whatever is asked takes that 401's turn.
    DeviceAsker::Ask asking(const QByteArray& envelope, int quietMs, bool signIn, bool withThePassword,
                            bool answersTheChallenge);
    void later(std::function<void()> what);
    void next();
    void go(const std::shared_ptr<Question>& question);
    // The line the engine was asked on without the password is gone: so is its challenge (T1).
    void forgetTheLine();
    // Signed in no longer while the engine refuses this PC with its wait not over (T16).
    void heedTheRefusal();
    void sendSigned(const std::shared_ptr<Question>& question);
    void answered(const std::shared_ptr<Question>& question, const base::Result<DeviceAsker::Reply>& reply);
    void sendCommand(const std::shared_ptr<Question>& question);
    void commandAnswered(const std::shared_ptr<Question>& question, const base::Result<DeviceAsker::Reply>& reply);
    // `under`: the nonce of the answer it hands over (answeredUnder, marked by boundTo); none where it is no answer of
    // the engine's.
    void finish(const std::shared_ptr<Question>& question, base::Result<amt::Soap> came, const QByteArray& under = {});
    // A nonce, marked with the line and realm answers come on now (m_era): what a command is bound to (R7).
    QByteArray boundTo(const QByteArray& nonce) const;
    // Signs in where it is not signed in: `done` is told nothing where it is, why not where it is not. `afterANo`: this
    // sign-in is the once more after a question signed with the password was refused (no second once more then for a
    // password taken before).
    void signIn(bool afterANo, SignedIn done);
    void waitForTheOther(bool afterANo, SignedIn done);
    void askTheChallenge(bool afterANo, SignedIn done);
    void signInWith(bool afterANo, SignedIn done);
    void sendSignIn(const std::shared_ptr<SignInOut>& out, SignedIn done);
    void signInCame(const std::shared_ptr<SignInOut>& out, const base::Result<DeviceAsker::Reply>& reply,
                    SignedIn done);
    // What its sign-in came to where this asker went while it was out: the pacing told.
    static void cameAfterwards(const SignInOut& out, const base::Result<DeviceAsker::Reply>& reply);
    // How the engine wants to be signed in to, from a 401, noted; none where it did not say in a way this answers.
    std::optional<amt::Challenge> challenged(const DeviceAsker::Reply& reply);
    // The Authorization of the next question signed with `challenge`: its nonce counted once more. None where the
    // challenge that stands came from what does not say it is an engine, or the password cannot be said (unsignedWhy).
    QByteArray signedWith(const amt::Challenge& challenge);
    base::Error unsignedWhy() const;
    // What stands against signing in now (heldNow), in this asker's own words where the hold it noted still stands.
    std::optional<base::Error> held() const;
    // A sign-in came to neither yes nor no: held back, as the web's _held_back. `answering`: the sign-in that went.
    base::Error heldBack(const base::Error& why, const std::optional<SignInPacing::Sent>& answering);
    // A sign-in that went out came to neither yes nor no of its own: held back; but where it heard a plain no to a
    // password the engine took before, and went once more for it, that no is counted (countedNo; N2).
    base::Error cameToNothing(const SignInOut& out, const base::Error& why);
    // A no to a sign-in, counted once (AmtSignIns::refused): the engine refusing this PC, or a verdict.
    base::Error countedNo(const SignInOut& out);

    Where m_where;
    SecretText m_password;
    Pace m_pace;
    DeviceAsker* m_line = nullptr;           // this asker's; a sign-in's or a command's out when this goes outlives it
    std::optional<base::Error> m_heldToNone; // Where::at, which its line could not be held to
    QList<std::shared_ptr<Question>> m_waiting;
    bool m_busy = false;
    // As the engine last said, on the line it is asked on, where what said it says it is one (M1, T1, T2); none
    // otherwise.
    std::optional<amt::Challenge> m_challenge;
    bool m_challengeOfAnEngine = false; // ...and whether what said the last 401 says it is one
    // ...and it came with the last answer, of the question this asker is at, and nothing was asked or waited for since
    // (waitForTheOther, W1): what is signed with it answers that 401, and may follow it to where it came from where its
    // line ended with it (asking).
    bool m_challengeJustGiven = false;
    // ...and whether a question signed with the password (a Digest answer made with it) met a 401 that came from what
    // does not say it is an engine, or said no challenge, since an engine's last: what is said of what is no engine
    // from then says that answer went (notAnEngine, 1-N3 and its variant of a command, 030e-1-N3).
    bool m_signedToNoEngine = false;
    QByteArray m_realmSeen; // the realm of the last challenge it gave
    bool m_realmChanged = false;
    // Which of its lines, realms and sign-ins answers come on (R7, T14): one more at each question asked without the
    // password (the line what is signed after it goes on), at each challenge in another realm than the last, and at
    // each sign-in anew after a plain no to something signed.
    quint64 m_era = 0;
    QByteArray m_realm; // signedInRealm
    // How often each of the last eight nonces was answered with, so that no count is used twice for one of them. (One
    // handed out again after eight others would start at 1 again: engines hand out fresh ones. T19.)
    QList<std::pair<QByteArray, int>> m_counts;
    std::optional<base::Error> m_signInError;   // what this asker said of its last sign-in that was held
    std::optional<SignInPacing::Kept> m_heldAs; // ...and what the pacing held of it then
    std::shared_ptr<SignInOut> m_out;           // the sign-in that is out
    bool m_commandOut = false;                  // a command is out: its line outlives this (~AmtAsker)
    QByteArray m_answeredUnder;                 // answeredUnder
};

} // namespace qkvm::core
