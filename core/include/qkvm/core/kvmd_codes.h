#pragma once

#include <functional>
#include <optional>

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringView>
#include <QUrl>

#include <qkvm/base/result.h>

namespace qkvm::core {

// The KVMs of this PC's own wall that ask for a two-factor code (a PiKVM whose two-factor login is on: SPEC.md section
// 6.3), as far as the program has to remember them beyond a driver: the session each gave, and the codes it did not
// take. A code costs a person a walk to their phone, so a session is not thrown away with the driver it was given to:
// one made anew for a KVM whose sign-in stands as it did (a new name, a new group), and the wall's own after the Add
// box's, go on under it. In memory only: never in a file, a log or an export; a start of the program begins with none.
//
// * A session belongs to one sign-in: the address, the user, the password, how the KVM's certificate is checked and
//   that certificate (SignIn::session, a digest of them: never the password). With any of these another, there is none,
//   and a code is needed.
// * It is kept while a driver of that sign-in is there (use), and for a while after the last one went (keptUnusedMs:
//   between the Add box's driver and the wall's, or while a box asks again whether both are to be kept). One that the
//   KVM ended (over), or whose KVM was taken off the wall or changed (forget), is gone at once.
// * Codes are counted for the KVM, whoever typed them, whatever user they signed in and whatever driver sent them:
//   five that were refused or not answered within ten minutes, and none goes until the oldest of them is ten minutes
//   old. That is half of what locks a GL.iNet Comet, so that a person at the KVM's own page is not locked out by this
//   program. One that is taken clears nothing, as it clears nothing of the Comet's own count: the others leave it by
//   their age alone. (Until the merged review of 0.6.0 it cleared the count: four wrong, one right, four wrong, one
//   right, two wrong were ten there, and never five here.) A KVM is the address asked, its host and port, however it is
//   written (placeOf), and nothing else: a certificate says nothing of which KVM it is where two show the same one, as
//   behind one front door, and codes typed for one of the two held up the other. One KVM reached at two addresses has
//   five at each.
// * A card whose address is changed takes its count along (moved), or an edit would begin it anew; and a code typed
//   with that edit is weighed with what would come along (against). It stays at the old address as well. Taking the KVM
//   off the wall clears nothing.
// * A KVM that says itself when to come back (GL.iNet's 429, with `remaining_time`) is sent none until then at that
//   address, an hour at the most. That does not come along: it is the word of what answers there, and the new address
//   says it itself, to the first code, if it is the same KVM.
// * One code at a time for one KVM (claim).
//
// The codes themselves are never handed to this. On the interface thread.
class KvmdCodes {
public:
    // What a KVM is signed in with: what a session belongs to, a digest, and what codes are counted by (placeOf).
    struct SignIn {
        QByteArray session;
        QByteArray place;
        bool operator==(const SignIn&) const = default;
    };
    static constexpr int mostNotTaken = 5;
    static constexpr qint64 countedForMs = qint64{10} * 60'000;
    static constexpr qint64 leastHoldMs = 1000;
    static constexpr qint64 longestHoldMs = qint64{60} * 60'000;
    static constexpr qint64 keptUnusedMs = qint64{10} * 60'000;

    // `clockMs`: milliseconds on a steady clock (a test's own); none: this program's.
    explicit KvmdCodes(std::function<qint64()> clockMs = {});
    ~KvmdCodes();
    KvmdCodes(const KvmdCodes&) = delete;
    KvmdCodes& operator=(const KvmdCodes&) = delete;
    KvmdCodes(KvmdCodes&&) = delete;
    KvmdCodes& operator=(KvmdCodes&&) = delete;

    // The program's own, for every driver that is given no other.
    static KvmdCodes& program();

    // The address asked, "host:port", however it is written: in small letters, with no dot after the name, and with the
    // port that goes without saying (HTTPS or not says nothing beside it).
    static QByteArray placeOf(const QUrl& address);
    // (The digest is SignInPacing's, made in one place that is written over when it is left.)
    static SignIn what(const QUrl& address, QStringView user, QStringView password, bool knownByCertificate,
                       const QByteArray& certificate);

    // A driver with this sign-in is there, and is gone.
    void use(const SignIn& of);
    void useNoMore(const SignIn& of);

    // The session held for it; empty: none.
    QByteArray session(const SignIn& of) const;
    // Whether there was one since this program started, and the KVM ended it.
    bool wasEnded(const SignIn& of) const;
    // The KVM took the code of that number (goesOut), which is counted no more, and gave this session. It takes
    // sign-ins again, whatever it said of when to come back (comeBackIn).
    void began(const SignIn& of, const QByteArray& session, quint64 byCode);
    // The KVM ended `session`: gone, where it is the one held still.
    void over(const SignIn& of, const QByteArray& session);
    // Nothing is held of it any more, nor that there was one: its KVM was taken off the wall, or is signed in to
    // otherwise from now on. (What was counted of its codes stays.)
    void forget(const SignIn& of);

    // Why no code may go to it now, nothing being sent: "rate_limited" (five were not taken), "no_sign_in" (the KVM
    // said itself when to come back). Nothing: one may go. `before` (placeOf): where the KVM's card is yet, which is
    // being given this address by an edit under way; what counts there would come along (moved).
    std::optional<base::Error> against(const SignIn& of, const QByteArray& before = {}) const;
    // Milliseconds until one may; 0: now.
    qint64 waitLeftMs(const SignIn& of) const;
    // The address of a card was changed: what counts at `from` counts at `to` from now on too.
    void moved(const QByteArray& from, const QByteArray& to);
    // One code is being tried, from its first question to the KVM until `release`: false where another is already.
    bool claim(const SignIn& of);
    void release(const SignIn& of);
    // A code goes out: counted as not taken from this moment on, so that one whose driver is let go of leaves its
    // mark, until it is taken (began) or turns out not to have gone (neverWent, with the number handed out here).
    quint64 goesOut(const SignIn& of);
    void neverWent(quint64 number);
    // The KVM says when to come back (milliseconds; none or an odd one: ten minutes; a second at the least and an hour
    // at the most). Handed back: for how long that holds codes from now on.
    qint64 comeBackIn(const SignIn& of, std::optional<qint64> ms);
    // What is said while it does ("no_sign_in"): of the code the KVM answered so, which went out and is spent
    // (`sent`), and of each after it, which does not go.
    static base::Error takesNone(qint64 leftMs, bool sent);

    // A code as somebody typed it, its blanks left out: six digits; anything else is none (empty).
    // `typed` is written over where it held its characters alone.
    static QString digitsOf(QString& typed);
    // Why what was typed was not sent, where it is none ("invalid").
    static base::Error notSixDigits();
    // "N minutes", rounded up; "1 minute" for one.
    static QString inMinutes(qint64 ms);

    // How many sessions are held now.
    qsizetype sessions() const;

private:
    struct Held {
        QByteArray session;
        bool ended = false;
        int users = 0;
        qint64 unusedSinceMs = 0;
    };
    struct NotTaken {
        QList<QByteArray> places; // where it counts: where it went, and where its card has moved to since
        quint64 number = 0;
        qint64 atMs = 0;
    };
    qint64 now() const { return m_clockMs(); }
    // What nobody uses any more, long enough ago, is let go of; so are the codes that count no more.
    void tidy();
    // When the next code may go (0: now), by what was not taken and by the KVM's own word.
    qint64 untilByCount(const SignIn& of, const QByteArray& before = {}) const;
    qint64 untilByItsWord(const SignIn& of) const;

    std::function<qint64()> m_clockMs;
    QHash<QByteArray, Held> m_held;
    // (A handful: a person types each.)
    QList<NotTaken> m_notTaken; // the oldest first
    // By the address: until when one is sent none by its own word, and where one is being tried.
    QHash<QByteArray, qint64> m_heldBackUntilMs;
    QSet<QByteArray> m_claimed;
    quint64 m_sent = 0;
};

} // namespace qkvm::core
