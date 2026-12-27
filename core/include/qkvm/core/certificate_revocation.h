#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QList>
#include <QMutex>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QSslCertificate>
#include <QString>
#include <QThread>
#include <QUrl>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include <qkvm/core/network_end.h>
#include <qkvm/core/settings.h>

// Whether a certificate taken on Windows' word was revoked by the maker that signed it (2-C1, what was left of it).
//
// Windows, asked by Qt at every handshake, would fetch its maker's list of revoked certificates from inside this
// program, on the thread that speaks the line's TLS, signing on as the person at the PC where it was asked to: the
// program lets it fetch nothing (certificate_fetches.h). So Windows says that it could not learn it, which Qt passes
// over, and the line is let in. That stays as it is. What is here asks beside the lines:
//
// - A line of the wall that was let in on Windows' word (its chain trusted, for its name) tells the certificate and
//   the makers above it (letInOnWindowsWord), and goes on at once: it waits for no list. So only a maker that this PC
//   trusts can name an address that is asked. A line known by its certificate tells nothing, nor does a look at an
//   address nobody added (Find devices, a probe).
// - On a thread of its own, a moment later, the list each certificate names is fetched (revocationListsOf): over plain
//   http, as these lists are kept, with no sign-on, no cookie, no proxy and no redirect followed, one at a time,
//   within a size and a time. One fetch answers for every certificate that names the list. Its place's name is looked
//   up first on a thread of its own that nobody waits for: on a network whose gateway takes everything and answers
//   nothing Windows is about a name for many seconds, and what Qt looks up itself the program's end waits for. What
//   came is read, and its maker's signature looked at (RevocationList). Whoever is asked learns that somebody here
//   wants the list, and not for which certificate: an address that answers about one certificate (OCSP) would be told
//   which, in the clear, and is not asked.
// - What a list said holds for a day, and is asked for again then, for as long as the program runs. A certificate whose
//   list could not be had, on a network without internet say, stands as one nothing is known of, and nothing is said of
//   it: asked again after an hour, then two, and so on up to a day. One that was revoked stays so until a list that is
//   still good no longer names it, never because no list came.
//
// A device's or a server's own certificate that is known to be revoked is refused (the owner's decision of
// 2026-12-22): each line looks at what it is shown before a byte goes out on it, and those that are up are ended as it
// is learnt (RevokedCertificates). By the certificate, and not by the address: a device that shows another is let in,
// and so is this one once a good list no longer names it. Only a list that says so by all that RevocationList looks at
// refuses anything: signed by the very maker of the certificate, still good, and naming it; and never one that is older
// than the last its maker's word was read from (learn). So nobody on the way shuts a person out of a KVM, and a list
// that could not be had refuses nothing: a wall without internet works as it did. Of a maker's certificate above it
// that was revoked it is only said (at).
//
// Nothing of it is written down: the first line after the program's start goes before the answer. What it found is told
// by the address the certificate was shown at (at), for the screens. Where there is none of these in the program (a
// test's, a tool's), nothing is asked of anybody, and nothing is refused.
namespace qkvm::core {

// A line that is about to be let in at `address`, on Windows' word and with nothing objected to, tells what was shown
// there: the certificate first, then its makers up to the root, as Qt has them (peerCertificateChain). Whether it may
// go on: not where that certificate is known to be revoked, and then nothing is sent on it. From any thread; at once.
[[nodiscard]] bool letInOnWindowsWord(const QUrl& address, const QList<QSslCertificate>& chain);

// Whether a certificate is made out to a host (a name, or an address), or may be: by the names that Qt holds it to, and
// wherever that rule could be read another way, yes; at an IPv6 address, which Qt cannot hold one to, by its IP entries
// alone (kvm::nobodysName). Where this says no, a line there that shows it falls by itself, whether or not anybody
// looks: Qt objects to it, and nothing passes that over where Windows' word is taken.
[[nodiscard]] bool mayBeMadeOutTo(const QSslCertificate& certificate, const QString& host);

// The certificates that are known to be revoked, each by the maker that signed it: what no line is let in with. Always
// there, whether or not anybody asks for lists; asked from any thread.
class RevokedCertificates : public QObject {
    Q_OBJECT

public:
    static RevokedCertificates& all();
    // By their SHA-256.
    bool has(const QByteArray& sha256) const;
    // Whether a line to this address could come up with one of them: with any that is made out to its host.
    bool mayBeShownAt(const QUrl& address) const;

signals:
    // There is another one among them: whoever holds a line that was let in on Windows' word looks at it again. (Said
    // on the interface thread.)
    void another();

private:
    friend class CertificateRevocation;
    RevokedCertificates() = default;
    // Whether there is one among these that was not there before. (By their SHA-256.)
    bool take(const QHash<QByteArray, QSslCertificate>& now);

    mutable QMutex m_mutex;
    QHash<QByteArray, QSslCertificate> m_all;
};

// What a DeviceAsker or a ServerClient let in on Windows' word on the lines one of Qt's managers of HTTP keeps: which
// certificates, and whether a line may have come up with nobody looking. Qt ties no question to the line it makes for
// it: a question goes on whichever line is free first, and a line that comes up with none waiting (its own went on
// another, or was given up on) is kept, with no word of what it showed, for the next. So the lines are counted, and
// not the questions: how many were begun, as Qt says it, and how many of those were looked at. On its owner's thread.
//
// Where one that was revoked could be shown at the address, and a line may have come up so, the next question goes
// elsewhere (forTheNext): on one of a few managers of these lines' own, each of a single connection. There a line is
// begun for a question that has no other to go on, so every one is looked at, and none is a reason to go elsewhere
// again.
class LinesOnWindowsWord {
public:
    // `usual`: its owner's manager, one made anew in its place wherever these go on new lines. `prepare`: how the owner
    // has a manager.
    LinesOnWindowsWord(OwnNetwork& usual, void (*prepare)(QNetworkAccessManager&), QObject* owner);

    // As many as Qt has lines to one host.
    static constexpr int asManyAsQt = 6;
    // The manager the next question to `address` goes on, `request` set for it: the usual one, or one of a single
    // connection, `most` of them at the most: one with nothing out, or a new one, or the one with the fewest out. Where
    // each of them has one out that takes long (asked), one more, unless `most` is one: no question waits for that.
    QNetworkAccessManager& forTheNext(const QUrl& address, QNetworkRequest& request, int most = asManyAsQt);
    // From here on every question on lines made anew. What is out on those before goes on to its end there.
    void goOnNewLines();
    // The same, but the managers there were, and what is out on them, are the caller's to end: nothing of it is known
    // here any more.
    std::vector<OwnNetwork> leave();

    // A question that goes on them was made. `takesLong`: its answer has no end, or what it sends is read as it goes:
    // no other is put behind it.
    void asked(QNetworkReply* question, bool takesLong = false);
    // Those that are not over: on these lines, and on any there were before.
    QList<QPointer<QNetworkReply>> out() const;
    // Of those, the ones that are to end as a certificate is learnt to be revoked.
    struct ToEnd {
        QPointer<QNetworkReply> question;
        // It went on a line that showed that one, as far as is known: it ends as revoked. Or not: nobody was told what
        // its line showed, or it went on none yet, and that one is only the last that was let in. Then it ends as on a
        // line that broke off, since whoever is there by now may have another certificate (one that was renewed); if
        // not, the next line there says so (letIn).
        bool shown = false;
    };
    QList<ToEnd> outOnARevokedOne() const;
    // Its line has agreed on how to speak, and nothing went yet: whether it may go on (letInOnWindowsWord). (Also of a
    // question on a line of its own, that was not told to `asked`: it is looked at, and is nothing to these lines.)
    [[nodiscard]] bool letIn(const QUrl& address, const QNetworkReply* question);
    // Its answer begins, and with that Qt says what the very line it went on had shown, also of one that was up
    // already, or came up with nobody looking: whether the answer may be taken. (What is new here is told as by letIn.)
    [[nodiscard]] bool mayAnswer(const QUrl& address, const QNetworkReply* question);
    // Whether one of these lines was let in with a certificate that is known to be revoked now.
    bool haveARevokedOne() const;

private:
    // The lines of one manager. (What is still out on those before them counts there.)
    struct Lines {
        int notLookedAt = 0;   // begun, and not looked at: coming up still, or up with nobody having looked, or fallen
        bool givenUp = false;  // a question was, with no answer begun: a line made for it may come up yet, unsaid
        QSet<QByteArray> with; // the certificates they showed, by their SHA-256, and the last that was let in
        QByteArray last;

        bool haveARevokedOne() const;
    };
    // One of a single connection.
    struct Single {
        OwnNetwork network;
        std::shared_ptr<Lines> lines;
    };
    struct Question {
        QPointer<QNetworkReply> reply;
        std::shared_ptr<Lines> lines;
        QByteArray with;   // what its line showed; empty: not known
        bool went = false; // it was on a line already: it is on another only where Qt asks it once more
        bool answered = false;
        bool takesLong = false;
    };
    // One that takes long counts for more than are ever out.
    static constexpr qsizetype moreThanAny = 1'000'000;

    std::shared_ptr<Question> find(const QNetworkReply* reply) const;
    qsizetype outOn(const Single& one) const;
    std::vector<OwnNetwork> takeAll();

    OwnNetwork& m_usual;
    void (*m_prepare)(QNetworkAccessManager&);
    QObject* m_owner;
    QList<std::shared_ptr<Question>> m_asked;
    std::shared_ptr<Lines> m_lines = std::make_shared<Lines>(); // the usual one's
    std::vector<Single> m_singles;                              // none: the usual one is asked
};

class CertificateRevocation : public QObject {
    Q_OBJECT

public:
    struct Pace {
        // From the first word of a certificate to the first fetch: a wall's lines come up together, and one fetch
        // answers for all that name one list.
        int firstAfterMs = 3000;
        // An answer that says nothing for so long, or is not whole after so long, or is larger, is given up.
        int silentMs = 15'000;
        int wholeMs = 60'000;
        qint64 largest = 16LL * 1024 * 1024;
        // Asked again: what a list said, after so long; what none said, after so long, and each time twice that, up to
        // the other.
        int againMs = 24 * 60 * 60 * 1000;
        int notLearntAgainMs = 60 * 60 * 1000;
        // For a test: looks a list's place up instead of Windows, on the thread that is for it. Whether it is there.
        std::function<bool(const QString& name)> placeIsThere{};
    };
    struct Revoked {
        QDateTime since;     // when it was revoked, as the list says it
        bool itsOwn = false; // the certificate shown there itself, which is refused; or that of a maker above it
        bool operator==(const Revoked&) const = default;
    };

    // The one that is told by the lines from now on. On the interface thread, whose loop its answers come on.
    explicit CertificateRevocation(const Pace& pace, QObject* parent = nullptr);
    explicit CertificateRevocation(QObject* parent = nullptr) : CertificateRevocation(Pace(), parent) {}
    // Its thread ends with it: a fetch under way is given up.
    ~CertificateRevocation() override;
    CertificateRevocation(const CertificateRevocation&) = delete;
    CertificateRevocation& operator=(const CertificateRevocation&) = delete;
    CertificateRevocation(CertificateRevocation&&) = delete;
    CertificateRevocation& operator=(CertificateRevocation&&) = delete;

    // Whether the certificate last shown at an address, or a maker's above it, was revoked: by its host and port.
    // Nothing: it was not, or nothing is known of it.
    std::optional<Revoked> at(const QUrl& address) const;
    // The same of a KVM of this PC's wall. Never of one that is known by its certificate, or spoken to in the clear.
    std::optional<Revoked> of(const OwnKvm& kvm) const;

signals:
    // What at says is not what it was, of some address.
    void changed();

private:
    class Asker;
    friend bool letInOnWindowsWord(const QUrl& address, const QList<QSslCertificate>& chain);

    QThread m_thread;
    std::unique_ptr<Asker> m_asker; // lives on m_thread
    QHash<QString, Revoked> m_revoked;
};

} // namespace qkvm::core
