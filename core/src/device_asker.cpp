#include <qkvm/core/device_asker.h>

#include <algorithm>
#include <utility>

#include <QAbstractSocket>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QEvent>
#include <QHttp1Configuration>
#include <QIODevice>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QScopeGuard>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QTimer>

#include <qkvm/core/certificate_revocation.h>
#include <qkvm/core/device_line.h>
#include <qkvm/core/kept_with.h>
#include <qkvm/core/kvm_certificate.h>
#include <qkvm/core/wiped.h>

#include "own_line_reply.h"
#include "timed_body.h"

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

void prepare(QNetworkAccessManager& network)
{
    // Never somewhere else by itself, and straight to the KVM: it is on the local network, where
    // the proxy this PC may use for the web is not, and its password is not for a proxy to see.
    network.setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);
    network.setProxy(QNetworkProxy::NoProxy);
}

QByteArray shownBy(const QSslConfiguration& configuration)
{
    const QSslCertificate shown = configuration.peerCertificate();
    return shown.isNull() ? QByteArray() : shown.digest(QCryptographicHash::Sha256);
}

// The ways a question is asked: a look, and what a server's controller is asked to do (POST), to change
// (PATCH, and a Proxmox guest's settings: PUT) and to forget (DELETE: a session given back). As written, in capitals:
// nothing else is a way.
bool isAWayOfAsking(const QByteArray& method)
{
    return method == "GET"_ba || method == "POST"_ba || method == "PATCH"_ba || method == "PUT"_ba ||
           method == "DELETE"_ba;
}

// The headers a caller may send, by the names they are sent under: none that signs this program on to
// anything (Authorization, Cookie), says where the question goes (Host) or what goes with it, or carries
// the session (the asker's own). Nothing where `name` is none of them.
QByteArray headerSentAs(const QByteArray& name)
{
    for (const QByteArray& one : {"If-Match"_ba, "Accept"_ba}) {
        if (name.compare(one, Qt::CaseInsensitive) == 0) {
            return one;
        }
    }
    return {};
}

// What a question sent, held until Qt has let go of it, and then written over (wipeInPlace): of a sign-in, the last
// of its form or JSON that this program holds, whoever made it having let go of theirs by then (from the merged review,
// 3). Qt holds what it was handed for as long as the reply is, and lets go of it as the reply goes, after the reply's
// own children: so this goes a turn of the loop after the reply did, or with the asker.
class SentBody final : public QObject {
public:
    SentBody(QByteArray body, QObject* parent) : QObject(parent), m_body(std::move(body)) {}
    SentBody(const SentBody&) = delete;
    SentBody& operator=(const SentBody&) = delete;
    SentBody(SentBody&&) = delete;
    SentBody& operator=(SentBody&&) = delete;
    ~SentBody() override { wipeInPlace(m_body); }

private:
    QByteArray m_body;
};

// A body that is a secret, held by whatever holds it beside what this asker made of it: a callback that captured its
// question, and what is kept with a reply (send). wipeInPlace passes by what another still holds, so each of those
// tries as it lets go, and the last of them, where it is, does it: a callback that deletes its asker, or a reply that
// is let go of before or after its answer, no longer leaves the last copy to go back to the heap as it was (the third
// re-check of the outside review of 0.2.1, t1.4).
class WipedBody final {
public:
    explicit WipedBody(QByteArray body) : m_body(std::move(body)) {}
    WipedBody(const WipedBody&) = delete;
    WipedBody& operator=(const WipedBody&) = delete;
    WipedBody(WipedBody&&) = delete;
    WipedBody& operator=(WipedBody&&) = delete;
    ~WipedBody() { wipeInPlace(m_body); }

private:
    QByteArray m_body;
};

// Why a question of which nothing has gone does not go any more, wherever that is looked at: whom it is for is gone
// (DeviceAsker::Ask::wantedBy), or its time is over (Ask::outBy). As the mark it ends with has it (whyNoAnswer).
struct NotAnyMore {
    QDeadlineTimer outBy;
    std::optional<QPointer<const QObject>> wantedBy;
    QByteArray why() const // (empty: it goes)
    {
        if (wantedBy && wantedBy->isNull()) {
            return "notWanted"_ba;
        }
        return outBy.hasExpired() ? "tooLate"_ba : QByteArray();
    }
};

// Qt's start of a question that sends a body: the call it queues to the reply as it makes it (Qt 6.12:
// _q_startOperation), the first the reply is sent. Run from here, so that what must come right before it and right
// behind it comes in the same breath, with no turn of this thread's loop between, where this thread could be held:
// its time looked at once more (past it, Qt's start is not run, and nothing of it goes: the outside review of 0.2.1,
// 1.1), and its bound told (which Qt's thread hears only once that start connected it: told by a call queued behind
// the start, this thread held between the two left Qt's thread to read on without one, 1.7). (1.7 is not shown by a
// test: Qt 6.12's thread asks this one for the body, which this thread hands over only behind that call, so no answer
// came before it. Told here, it hangs on no such order of Qt's.)
class AtQtsStart final : public QObject {
public:
    AtQtsStart(QNetworkReply* reply, qint64 bound, NotAnyMore notAnyMore)
        : QObject(reply), m_bound(bound), m_notAnyMore(std::move(notAnyMore))
    {
        reply->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() != QEvent::MetaCall) {
            return false;
        }
        auto* const reply = static_cast<QNetworkReply*>(watched); // (the one it watches: its parent)
        reply->removeEventFilter(this);
        if (reply->isFinished()) {
            // Ended before its start (abort): Qt 6.12 would start it all the same, and send it, as no one hears of it
            // then. Not run.
            return true;
        }
        if (const QByteArray why = m_notAnyMore.why(); !why.isEmpty()) {
            // (Nothing of it went: Qt has not started it, and never does.)
            reply->setProperty("gaveUp", why);
            reply->abort();
            return true;
        }
        reply->event(event);
        reply->setReadBufferSize(m_bound);
        return true;
    }

private:
    qint64 m_bound;
    NotAnyMore m_notAnyMore;
};

} // namespace

// The words are the server's driver's: a card shows them as they are, whoever said them.
base::Error DeviceAsker::unreachable()
{
    return {"unreachable", "Device is unreachable"};
}
base::Error DeviceAsker::tookTooLong()
{
    return {"timeout", "Device did not respond in time"};
}
base::Error DeviceAsker::lineFell()
{
    return {"dropped", "The device closed the connection"};
}
base::Error DeviceAsker::tooMuch()
{
    return {"dropped", "The device sent far more data than this program accepts"};
}
base::Error DeviceAsker::packed()
{
    return {"dropped", "The device packed its answer in a way this program does not unpack"};
}
base::Error DeviceAsker::certificateChanged()
{
    return {"cert_mismatch", "Certificate does not match the one saved for this device"};
}
base::Error DeviceAsker::certificateNotTrusted()
{
    return {"cert_invalid", "The device's certificate is not trusted"};
}
base::Error DeviceAsker::certificateOfAnUnknownSigner(const QString& host)
{
    return {"cert_invalid", kvm::bySignerSentence(host)};
}
base::Error DeviceAsker::certificateChainNotSent()
{
    return {"cert_invalid", kvm::chainNotSentSentence};
}
base::Error DeviceAsker::certificateRevoked()
{
    return {"cert_invalid", kvm::revokedSentence};
}
base::Error DeviceAsker::certificateNotRead()
{
    return {"cert_invalid",
            "The certificate saved for this device cannot be read. Look at its certificate and trust it again."};
}
base::Error DeviceAsker::notFitToBeSent()
{
    return {"invalid", "What was to be asked of the device is not fit to be sent"};
}
base::Error DeviceAsker::lineMadeAnew()
{
    return {lineMadeAnewCode, "The device closed the connection this was to go on, so it was not sent"};
}
base::Error DeviceAsker::spokeFirst()
{
    return {spokeFirstCode, "The device sent something before it was asked, so this was not sent"};
}
base::Error DeviceAsker::cancelled()
{
    return {cancelledCode, "The question was stopped by whoever asked it"};
}
base::Error DeviceAsker::tooLate()
{
    return {tooLateCode, "A connection to the device for this came later than it may go out, so it was not sent"};
}
base::Error DeviceAsker::notWanted()
{
    return {notWantedCode, "Whoever this was for did not want it any more, so it was not sent"};
}

DeviceAsker::DeviceAsker(Where where, Times times, QByteArray cookie, QObject* parent)
    : DeviceAsker(std::move(where), times, Carried{Carried::In::Cookie, std::move(cookie)}, parent)
{}

DeviceAsker::DeviceAsker(Where where, Times times, Carried session, QObject* parent)
    : QObject(parent), m_where(std::move(where)), m_times(times), m_session(std::move(session)),
      m_onWindowsWord(m_network, &prepare, this)
{
    prepare(*m_network);
    if (m_where.address.scheme() == "https"_L1 && !m_where.knownByCertificate) {
        connect(&RevokedCertificates::all(), &RevokedCertificates::another, this, &DeviceAsker::lookAtWhatWasLetIn);
    }
}

void DeviceAsker::lookAtWhatWasLetIn()
{
    // Those that are out on a line that showed the one that was revoked, and no other: a device whose certificate was
    // renewed, and the one before it revoked, is not told of for it.
    const QList<LinesOnWindowsWord::ToEnd> out = m_onWindowsWord.outOnARevokedOne();
    if (m_onWindowsWord.haveARevokedOne()) {
        m_onWindowsWord.goOnNewLines();
    }
    for (const auto& [reply, shown] : out) {
        // (New lines end none of those that are out: network_end.h. Looked at all the same.)
        if (reply == nullptr || reply->property("doesSomething").toBool()) {
            continue;
        }
        // (A turn later: whoever is told may ask again there and then, or let go of this.)
        QMetaObject::invokeMethod(
            reply.data(),
            [reply = reply.data(), shown = shown] {
                if (!reply->isFinished() && reply->error() == QNetworkReply::NoError) {
                    if (shown) {
                        reply->setProperty("certificate", "cert_revoked"_ba);
                    } else {
                        reply->setProperty("gaveUp", "brokeOff"_ba);
                    }
                    reply->abort();
                }
            },
            Qt::QueuedConnection);
    }
}

// (Its manager of HTTP ends off the interface thread, its questions with it here: network_end.h.)
DeviceAsker::~DeviceAsker() = default;

base::Error DeviceAsker::heldToNone()
{
    return {heldToNoneCode, "This was to go to one address of the device's alone, and could not be held to it, so "
                            "nothing was sent"};
}

base::Result<void> DeviceAsker::onlyTo(const QHostAddress& at)
{
    // (Refused, and every question after refused too: a driver that goes on asking asks nothing, rather than its
    // question going to whatever its address's name is found at. H1 of docs/amt-design.md section 9.)
    const auto refused = [this] {
        m_heldToNone = true;
        m_onlyTo.clear();
        return heldToNone();
    };
    if (m_asked || m_heldToNone) {
        // (The outside review of 0.2.1, 1.4: a line kept to the address before would carry what follows.)
        return refused();
    }
    // Only where an address of the web can be written with it, and reads back as that very one (an IPv6 address with
    // a zone, fe80::1%12, cannot: QUrl drops or refuses the zone).
    if (at.isNull() || !at.scopeId().isEmpty()) {
        return refused();
    }
    const QString written =
        at.protocol() == QAbstractSocket::IPv6Protocol ? QStringLiteral("[%1]").arg(at.toString()) : at.toString();
    QUrl url = m_where.address;
    url.setHost(written, QUrl::StrictMode);
    if (!url.isValid() || QHostAddress(url.host()) != at) {
        return refused();
    }
    m_onlyTo = written;
    return {};
}

void DeviceAsker::later(std::function<void()> what)
{
    QTimer::singleShot(0, this, std::move(what));
}

base::Result<QNetworkReply*> DeviceAsker::sendOut(const Ask& question, const QByteArray& token)
{
    // (Every question names how much of an answer it takes, or of one that never ends how much may wait to be read:
    // one that names none would be refused every answer as too much, for no reason anybody could see, or gathered
    // without a bound.)
    Q_ASSERT(question.largest > 0);
    m_asked = true;
    // (Where the last answer came from is for the question asked right behind it alone, whatever that asks and whether
    // or not it goes: Ask::anewToItsPeer.)
    const QHostAddress answeredFrom = std::exchange(m_answeredFrom, QHostAddress());
    if (m_heldToNone) {
        return heldToNone(); // (onlyTo was refused: nothing of this asker goes anywhere)
    }
    // (Whatever is asked but what goes only on its line ends what the root before it armed, whether it goes or is
    // refused below: a root that is refused leaves no line behind it that a password may go on, the old one least of
    // all. The sixth re-check of the outside review of 0.2.1, 1.3.)
    if (!question.onItsLine) {
        m_afterTheRoot = false;
    }
    // What this program does not ask, or asks with a header it does not send, goes nowhere at all.
    if (!isAWayOfAsking(question.method)) {
        return notFitToBeSent();
    }
    for (const auto& [name, value] : question.sent) {
        if (headerSentAs(name).isEmpty() || !isOneLine(value)) {
            return notFitToBeSent();
        }
    }
    if (refusedForItsTls(m_windowsOwnTls, m_where.address)) {
        // Whoever would judge its certificate is not Windows: nothing goes out, the password
        // least of all.
        return damagedTls();
    }
    if (question.endless && (!question.outBy.isForever() || question.wantedBy)) {
        // (An answer without end by a time: nothing of this program asks one, and its line of the program's own would
        // never be let go of at that time. The outside review of 0.2.1. Nor one that is let go of with whom it is for.)
        return notFitToBeSent();
    }
    if (question.endless && question.onItsLine) {
        // (An answer without end goes on a line of its own, made for it, and a question that goes only on its line goes
        // on that one or nowhere: both said would open a socket past what the second is held to. Nothing of this
        // program asks so: the outside re-check of 0.2.1, n1.2.)
        return notFitToBeSent();
    }
    if (!question.outBy.isForever() && question.outBy.hasExpired()) {
        // (Its time is over before it is handed to a line: nothing is made for it.)
        return tooLate();
    }
    if (question.wantedBy && question.wantedBy->isNull()) {
        return notWanted(); // (as past its time)
    }
    if (question.endless && question.beforeAPassword) {
        // (An answer without end goes on a line of its own, made for it, and the line kept stays the one before: a
        // password that goes only on its line behind it would go on a line that was never compared. Nothing of this
        // program asks so: the sixth re-check of the outside review of 0.2.1, 1.3.)
        return notFitToBeSent();
    }
    const bool encrypted = m_where.address.scheme() == "https"_L1;
    if (question.onItsLine && !m_oneConnection) {
        // (Only an asker of one connection holds it to its line: over plain HTTP, on Qt's it could go on any; over
        // HTTPS it could go on a connection open already, another than the one its root was answered on, where nothing
        // is agreed on anew to tell it by. Nothing of this program asks so: the outside review of 0.2.1, 1.3, and the
        // seventh re-check of it, 1.3.)
        return notFitToBeSent();
    }
    // (What goes only on its line follows the question read before a password and no other: with another between the
    // two, on a line made anew for it, the password would go on a connection that was never compared. The fifth
    // re-check of the outside review of 0.2.1, 1.3. As the questions are asked, not as they are answered: one that is
    // asked while the root's answer is still to come waits behind it, and goes on its line or nowhere, as ever.)
    if (question.onItsLine && !m_afterTheRoot) {
        return lineMadeAnew();
    }
    if (encrypted && m_where.knownByCertificate && m_where.certificate.size() != 32) {
        // What is saved as its certificate is none. Nothing is trusted in its place.
        return certificateNotRead();
    }
    QUrl url = m_where.address;
    // The path as it is written, escapes and all: a place a server's controller points to is one
    // already (redfish::link), and is not escaped a second time.
    url.setPath(question.path, QUrl::TolerantMode);
    url.setQuery(question.query);
    if (!m_onlyTo.isEmpty()) {
        // To the one address it is held to (onlyTo), as to its name in every other way.
        url.setHost(m_onlyTo, QUrl::StrictMode);
    }
    QNetworkRequest request(url);
    if (!m_onlyTo.isEmpty()) {
        // The name and port of its address, as Qt says them of an address it goes to by name (its name in its ASCII
        // form, its port where one was written); and over HTTPS the name the certificate is held to and said to it.
        QUrl named = m_where.address;
        named.setUserInfo({});
        request.setRawHeader("Host"_ba, named.authority(QUrl::FullyEncoded).toLatin1());
        request.setPeerVerifyName(m_where.address.host());
    }
    const int quietMs = question.quietMs > 0 ? question.quietMs : m_times.quietMs;
    // The limits on an answer's whole are for an answer that has an end: one that has none is
    // read as it comes by whoever asked, who keeps the limits that fit it.
    const bool whole = !question.endless;
    if (whole) {
        request.setTransferTimeout(quietMs);
    }
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    // The session is carried by hand: Qt's store of cookies is neither written nor read.
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    // Nor does Qt sign on to anything by itself. Asked to in some ways (NTLM, Negotiate), it
    // would answer with the account of whoever is signed in to Windows, and send the question
    // again: a KVM, or whatever answers in its place, is not handed that.
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    if (encrypted && m_where.knownByCertificate) {
        // Known by its certificate alone: Windows vouches for nobody here and objects to every
        // certificate, the KVM's own included, so that the look below is made for every line
        // that is made, also for one that comes up when no question is waiting for it.
        request.setSslConfiguration(kvm::knownByItsCertificateAlone(QSslConfiguration::defaultConfiguration()));
    } else if (const QString nobodys = kvm::nobodysName(m_where.address.host()); encrypted && !nobodys.isEmpty()) {
        // By Windows' word at an IPv6 address: whether it is made out to that is looked at below, for every line too.
        request.setPeerVerifyName(nobodys);
    }
    // One way of speaking, the plain one: that a question has gone out is told for it (below),
    // and on that hangs whether something may have been done.
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    if (m_oneConnection) {
        QHttp1Configuration one;
        one.setNumberOfConnectionsPerHost(1);
        request.setHttp1Configuration(one);
    }
    // The KVM is asked not to pack its answer: what unpacks to how much is then nobody's guess.
    request.setRawHeader("Accept-Encoding"_ba, "identity"_ba);
    for (const auto& [name, value] : question.sent) {
        request.setRawHeader(headerSentAs(name), value);
    }
    if (!token.isEmpty()) {
        if (m_session.in == Carried::In::Header) {
            request.setRawHeader(m_session.name, token);
        } else if (m_session.in == Carried::In::CookiesAndHeader) {
            const qsizetype cut = token.indexOf('\n');
            const QByteArray cookies = cut < 0 ? QByteArray() : token.left(cut);
            const QByteArray beside = cut < 0 ? QByteArray() : token.mid(cut + 1);
            if (cookies.isEmpty() || beside.isEmpty() || !isOneLine(cookies) || !isOneLine(beside)) {
                return notFitToBeSent();
            }
            request.setRawHeader("Cookie"_ba, cookies);
            request.setRawHeader(m_session.name, beside);
        } else if (m_session.in == Carried::In::Digest) {
            // (An engine's sign-in, made by its driver for this one question: a Digest answer on one line alone.)
            if (!token.startsWith("Digest "_ba) || !isOneLine(token)) {
                return notFitToBeSent();
            }
            request.setRawHeader("Authorization"_ba, token);
        } else {
            request.setRawHeader("Cookie"_ba, m_session.name + "="_ba + token);
        }
    }
    const bool byATime = !question.outBy.isForever();
    // (Over HTTPS, what goes by a time goes behind nobody: where as many of this asker's are out as Qt has lines to one
    // device, it would wait in Qt for one of them to be answered, and go whenever that was; what sends a body is looked
    // at then (TimedBody), and told only then. So it has a line made for it alone. One that sends nothing has it as
    // soon as anything of this asker's is out: on which line it goes, one made meanwhile or one that comes free first,
    // Qt does not say, and nobody could look at its time there, nor know whether it went by it. With nothing out it
    // goes at once on a line that is open, or on one made for it, looked at as that is agreed on, below. An asker of
    // one connection keeps to that one: so none of these is held to the line of the question before it
    // (Ask::onItsLine), which is refused above on every other asker. Nor is one told to m_onWindowsWord.asked(), below:
    // what is ended, or not listened to, once a certificate is found to be revoked is only what does nothing, and all
    // that goes by a time does something. Its line is looked at as every line is, and ends with it.)
    m_onQtsLines.removeIf([](const QPointer<QNetworkReply>& one) { return one.isNull() || one->isFinished(); });
    const qsizetype behind = question.body.isEmpty() ? 1 : LinesOnWindowsWord::asManyAsQt;
    const bool alone = encrypted && !m_oneConnection && byATime && m_onQtsLines.size() >= behind;
    Q_ASSERT(!alone || !question.onItsLine);
    OwnNetwork itsOwn;
    if (alone) {
        itsOwn = ownNetwork();
        prepare(*itsOwn);
    }
    const bool onWindowsWord = encrypted && !m_where.knownByCertificate && !alone;
    QNetworkAccessManager& network =
        alone ? *itsOwn
        : onWindowsWord
            ? m_onWindowsWord.forTheNext(m_where.address, request, m_oneConnection ? 1 : LinesOnWindowsWord::asManyAsQt)
            : *m_network;
    QNetworkReply* reply = nullptr;
    // Whether Qt says when this question has gone out. It does not for a POST or a PATCH that has
    // nothing to send along (the tests try both), and does for one that sends no body at all (a
    // GET, a DELETE); and a POST sent Qt's other way has what stands behind its question mark
    // moved into it, where a KVM does not look.
    const bool sendsABody =
        question.method == "POST"_ba || question.method == "PATCH"_ba || question.method == "PUT"_ba;
    // (Nor for one whose body is read as it goes: Qt says it went only once all of it has, and what fails before that
    // is told by the line's own word, never as "not there". On a line made for one question alone that is known
    // whatever it sends: nothing goes before the two have agreed there, below.)
    const bool saysWhenOut = question.streamed == nullptr && (alone || !sendsABody || !question.body.isEmpty());
    // (A question that goes out by a time, over plain HTTP, goes so as well, whatever the asker: on Qt's line its time
    // could only be kept by a timer on this thread, which Qt's own thread may write it past: the outside review of
    // 0.2.1. An answer without end, the one question that goes on a line of its own, is asked as before. And one that
    // is let go of with whom it is for, for the same reason: Ask::wantedBy.)
    const NotAnyMore notAnyMore{question.outBy, question.wantedBy};
    const bool onAnOwnLine = !encrypted && !question.endless && (m_oneConnection || byATime || question.wantedBy);
    if (onAnOwnLine) {
        // An asker of one connection, over plain HTTP: every question on a line of this program's own, kept from one
        // answer to the next question, and one that goes only on its line on it or nowhere (onTheKeptLine). Qt's line
        // gave no word of the connection a question went on, and made a new one where the one before had ended, or
        // as it pleased: a controller's password went on a connection nobody had asked its root on (outside review
        // of 0.2.0, 5.4, over plain HTTP; seen in 3 runs of 10 on the build box, and forced where the controller ends
        // the line after its root without a word of it).
        if (sendsABody) {
            request.setRawHeader("Content-Type"_ba,
                                 question.body.isEmpty() ? "application/octet-stream"_ba : question.bodyIs);
        }
        const base::Result<QNetworkReply*> own = onTheKeptLine(question, url, request, quietMs, answeredFrom);
        if (!own) {
            return own.error();
        }
        reply = own.value();
        if (sendsABody) {
            // What it sent, written over once nothing else holds it (SentBody), as on Qt's line: whoever asked, and
            // what waits for the answer (send), hold it beside the reply's own copy until the reply goes.
            auto* sent = new SentBody(question.body, this); // NOLINT(cppcoreguidelines-owning-memory): this asker's
            connect(reply, &QObject::destroyed, sent, &QObject::deleteLater);
        }
    } else if (sendsABody && question.streamed != nullptr) {
        // Its length said first, and read as the line takes it: Qt gathers none of it first.
        request.setRawHeader("Content-Type"_ba,
                             question.bodyIs.isEmpty() ? "application/octet-stream"_ba : question.bodyIs);
        request.setHeader(QNetworkRequest::ContentLengthHeader, question.streamed->size() - question.streamed->pos());
        request.setAttribute(QNetworkRequest::DoNotBufferUploadDataAttribute, true);
        reply = question.method == "POST"_ba ? network.post(request, question.streamed)
                                             : network.sendCustomRequest(request, question.method, question.streamed);
    } else if (sendsABody && byATime && encrypted && !question.body.isEmpty()) {
        // (Its time looked at as Qt comes for its body: TimedBody. On the wire it is as below, head and body in one
        // piece.)
        auto* const body = new TimedBody( // NOLINT(cppcoreguidelines-owning-memory): the reply's, below
            question.body, [notAnyMore] { return notAnyMore.why().isEmpty(); }, nullptr);
        request.setRawHeader("Content-Type"_ba, question.bodyIs);
        request.setHeader(QNetworkRequest::ContentLengthHeader, question.body.size());
        request.setAttribute(QNetworkRequest::DoNotBufferUploadDataAttribute, true);
        reply = question.method == "POST"_ba ? network.post(request, body)
                                             : network.sendCustomRequest(request, question.method, body);
        body->setParent(reply);
        const auto letGo = [reply, notAnyMore] {
            if (!reply->isFinished()) {
                const QByteArray why = notAnyMore.why();
                reply->setProperty("gaveUp", why.isEmpty() ? "tooLate"_ba : why); // (a timer a hair early)
                reply->abort();
            }
        };
        reply->setProperty("saysItWent", true);
        body->goes = [reply] { reply->setProperty("wentOut", true); };
        // (A turn later: Qt is in the middle of its reading.)
        body->doesNotGo = [reply, letGo] { QMetaObject::invokeMethod(reply, letGo, Qt::QueuedConnection); };
        // (And at its time where it only waits still, for its line or behind a question on it: whoever asked is told
        // then.)
        QTimer::singleShot(question.outBy.remainingTimeAsDuration(), Qt::PreciseTimer, reply, [body, letGo] {
            if (!body->hasBegun()) {
                letGo();
            }
        });
        // (What it sent, written over once nothing else holds it, as below.)
        auto* sent = new SentBody(question.body, this); // NOLINT(cppcoreguidelines-owning-memory): this asker's
        connect(reply, &QObject::destroyed, sent, &QObject::deleteLater);
    } else if (sendsABody) {
        request.setRawHeader("Content-Type"_ba,
                             question.body.isEmpty() ? "application/octet-stream"_ba : question.bodyIs);
        reply = question.method == "POST"_ba ? network.post(request, question.body)
                                             : network.sendCustomRequest(request, question.method, question.body);
        // What it sent, written over once Qt has let go of it (SentBody): a turn of the loop after the reply went.
        auto* sent = new SentBody(question.body, this); // NOLINT(cppcoreguidelines-owning-memory): this asker's
        connect(reply, &QObject::destroyed, sent, &QObject::deleteLater);
    } else if (question.method == "DELETE"_ba) {
        reply = network.deleteResource(request);
    } else if (question.endless && !encrypted) {
        // An answer without end over plain HTTP is read on a line of this program's own (own_line_reply.h says why).
        const base::Result<QNetworkReply*> own = onALineOfItsOwn(url, request, quietMs);
        if (!own) {
            return own.error();
        }
        reply = own.value();
    } else {
        reply = network.get(request);
    }
    // An answer is not gathered beyond what is taken while the interface is busy elsewhere (of one without end, beyond
    // what may wait to be read): told the reply before anything else is done with it. Qt starts a question that sends
    // nothing (a GET, a DELETE) from inside get(), and its own thread reads the answer, with no bound, as fast as it
    // comes, until the bound reaches it, which is by a word queued to that thread here; and what it took before that it
    // never counts against the bound (Qt 6.12: QNetworkReplyHttpImpl, QHttpThreadDelegate). So nothing stands between
    // the question and its bound, where this thread could be held while Qt reads on (outside review of 0.2.1).
    // What Qt still takes before the word reaches it ends the answer once it is more than may be (readyRead below,
    // and the stream's own look: kvmd_stream.cpp).
    const qint64 bound = whole ? question.largest + 1 : question.largest;
    if (alone) {
        // (Nothing goes before the two agree on how to speak; and then one that sends nothing goes unsaid.)
        reply->setProperty("saysItWent", true);
        if (question.body.isEmpty()) {
            connect(reply, &QNetworkReply::encrypted, reply, [reply] { reply->setProperty("saysItWent", false); });
        }
        endWithItsLastQuestion(std::move(itsOwn), this);
    } else if (encrypted && !m_oneConnection) {
        m_onQtsLines.append(reply);
    }
    reply->setReadBufferSize(bound);
    if (sendsABody) {
        // A question that sends a body Qt starts only a turn later, by a call it queues to the reply as it makes it
        // (_q_startOperation), and the word of the bound is heard by Qt's thread only from then on (postRequest
        // connects it): told before, it reaches nobody, and Qt's thread read all the answer without a bound (outside
        // review of 0.2.1). So on Qt's line it is told in the same breath as that start, right behind it (AtQtsStart),
        // its word going to Qt's thread right behind the one that starts the question there, before its line is up,
        // and so before any answer; and once more, by a call queued to the same reply behind Qt's own.
        if (!onAnOwnLine) {
            new AtQtsStart(reply, bound, notAnyMore); // NOLINT(cppcoreguidelines-owning-memory): the reply's
        }
        QMetaObject::invokeMethod(reply, [reply, bound] { reply->setReadBufferSize(bound); }, Qt::QueuedConnection);
    }
    reply->setProperty("saysWhenOut", saysWhenOut);
    // (An image that is on its way is ended with the rest: it is not there until all of it is.)
    reply->setProperty("doesSomething", question.doesSomething && question.streamed == nullptr);
    if (onWindowsWord) {
        m_onWindowsWord.asked(reply, question.endless || question.streamed != nullptr);
        // (It may have gone on a line that nobody looked at, or whose certificate was learnt to be revoked since.)
        connect(reply, &QNetworkReply::metaDataChanged, this, [this, reply] {
            if (!m_onWindowsWord.mayAnswer(m_where.address, reply) && !reply->property("doesSomething").toBool()) {
                reply->setProperty("certificate", "cert_revoked"_ba);
                reply->abort();
            }
        });
    }
    if (saysWhenOut) {
        const auto wentOut = [reply] { reply->setProperty("wentOut", true); };
        connect(reply, &QNetworkReply::requestSent, reply, wentOut);
        connect(reply, &QNetworkReply::metaDataChanged, reply, wentOut);
    }
    // To be let in at all it has a few seconds: a KVM that is not there takes Windows far longer
    // to give up on. Only for a question that does nothing to the computer: Qt's word that a
    // question went comes a moment after it went, and in that moment this would call "not
    // there" what is on its way. A look that is told so wrongly is a look; a button is not.
    // A PATCH and a PUT change something and a DELETE ends something, whatever their caller says of them.
    const bool doesSomething = question.doesSomething || question.method == "PATCH"_ba || question.method == "PUT"_ba ||
                               question.method == "DELETE"_ba;
    if (saysWhenOut && !doesSomething) {
        const auto notLetIn = [reply] {
            // (Nor once the two have agreed on how to speak over HTTPS, which says the line was let in: below.)
            if (reply->property("saysWhenOut").toBool() && !reply->property("wentOut").toBool() &&
                !reply->isFinished()) {
                reply->setProperty("gaveUp", "unreachable"_ba);
                reply->abort();
            }
        };
        if (const auto* own = qobject_cast<OwnLineReply*>(reply); own != nullptr && onAnOwnLine) {
            // (The same few seconds, counted anew, where it is asked anew on a line made for it: nothing of it has gone
            // there. Of one that went on the line before, nothing held it to them, and one asked anew as they ran out
            // would have been let go of with its new line not let in yet: the outside review of 0.2.1.)
            auto* const held = new QTimer(reply); // NOLINT(cppcoreguidelines-owning-memory): the reply's
            held->setSingleShot(true);
            held->setInterval(m_times.connectWithinMs);
            connect(held, &QTimer::timeout, reply, notLetIn);
            connect(own, &OwnLineReply::askedAnew, held, qOverload<>(&QTimer::start));
            held->start();
        } else {
            QTimer::singleShot(m_times.connectWithinMs, reply, notLetIn);
        }
    }
    if (whole) {
        // Nor may it keep a question open for as long as it likes, a byte at a time. (A precise timer: a coarse one,
        // as Qt makes one of over twenty seconds, comes up to five in a hundred late, a sign-in's 48.5 s by 2.4 s, and
        // a sign-in's hold is told by when its line gives up: SignInPacing.)
        const int wholeMs =
            question.wholeMs > 0 ? question.wholeMs : m_times.connectWithinMs + quietMs + m_times.transferMs;
        QTimer::singleShot(wholeMs, Qt::PreciseTimer, reply, [reply] {
            if (!reply->isFinished()) {
                reply->setProperty("gaveUp", "timeout"_ba);
                reply->abort();
            }
        });
    }
    if ((byATime || question.wantedBy) && onAnOwnLine) {
        // Over plain HTTP, on a line of this program's own: its time is looked at by that line's own thread where the
        // question goes out (OwnLineReply::Asked::outBy, DeviceLine::askBytes), and past it none of it goes. Here, at
        // its time, only one not said to its line yet (the line not let in by then) is let go of: nothing of it can
        // have gone, as only the saying hands it to that thread.
        connect(reply, &QNetworkReply::requestSent, reply, [reply] { reply->setProperty("saidToItsLine", true); });
        const auto letGoOfItUnsaid = [reply](const QByteArray& why) {
            if (!reply->isFinished() && !reply->property("saidToItsLine").toBool()) {
                reply->setProperty("gaveUp", why);
                reply->abort();
            }
        };
        if (byATime) {
            QTimer::singleShot(question.outBy.remainingTimeAsDuration(), Qt::PreciseTimer, reply,
                               [letGoOfItUnsaid] { letGoOfItUnsaid("tooLate"_ba); });
        }
        if (auto* own = qobject_cast<OwnLineReply*>(reply); own != nullptr && question.wantedBy) {
            // The same once whom it is for is gone (Ask::wantedBy). And looked at wherever it is about to be said: one
            // that was said to a line which ended before any of it went is said once more, to a line made for it.
            connect(question.wantedBy->data(), &QObject::destroyed, reply,
                    [letGoOfItUnsaid] { letGoOfItUnsaid("notWanted"_ba); });
            own->askFirst([reply, by = *question.wantedBy]() -> std::optional<OwnLineReply::Unsent> {
                if (!by.isNull()) {
                    return std::nullopt;
                }
                reply->setProperty("gaveUp", "notWanted"_ba);
                return OwnLineReply::Unsent{notWanted()};
            });
        }
    } else if (byATime || question.wantedBy) {
        // It goes out by then, or not at all (Ask::outBy), over HTTPS. On a line kept it went the moment Qt started it:
        // Qt's thread writes it at once there, and it is never let go of for its time; one with a body (keys) Qt starts
        // a turn after it was made, and past its time by then it is not started (AtQtsStart), nor given its body
        // (TimedBody). What stays, of one that sends nothing: Qt's own thread, held between that start and its write,
        // writes it all the same (the outside review of 0.2.1, 1.1: no look at its time is had there; but it waits
        // there behind no other question: `alone` above). On a line made for it (Qt's word that one is being made comes
        // a moment after it began), at its time: nothing goes before the two agree on how to speak (the encrypted
        // signal below, which stops it where that is later), so one not agreed on by then is let go of, and nothing of
        // it went. The same at the moment whom it is for is gone (Ask::wantedBy).
        const auto letGoOfItsLine = [reply](const QByteArray& why) {
            if (reply->isFinished() || !reply->property("lineMadeForIt").toBool() ||
                reply->property("agreedOn").toBool() || reply->property("wentOut").toBool()) {
                return;
            }
            reply->setProperty("gaveUp", why);
            reply->abort();
        };
        reply->setProperty("lineMadeForIt", alone);
        connect(reply, &QNetworkReply::socketStartedConnecting, reply, [reply, letGoOfItsLine, notAnyMore] {
            reply->setProperty("lineMadeForIt", true);
            if (const QByteArray why = notAnyMore.why(); !why.isEmpty()) {
                letGoOfItsLine(why); // (told after its time, or after whom it is for was gone)
            }
        });
        if (byATime) {
            QTimer::singleShot(question.outBy.remainingTimeAsDuration(), Qt::PreciseTimer, reply,
                               [letGoOfItsLine] { letGoOfItsLine("tooLate"_ba); });
        }
        if (question.wantedBy) {
            connect(question.wantedBy->data(), &QObject::destroyed, reply,
                    [letGoOfItsLine] { letGoOfItsLine("notWanted"_ba); });
        }
    }

    // Windows does not trust what the KVM showed. Where the KVM is known by a certificate that
    // says nothing yet: whether it showed that one is looked at below. Where it is known by none,
    // that is the end of it.
    connect(reply, &QNetworkReply::sslErrors, this, [this, reply](const QList<QSslError>& errors) {
        // Decided here, by the certificate: what Qt is told to pass over holds for every line to
        // this KVM from now on, the ones that come up with no question waiting among them. So
        // it is told that only for the certificate the KVM is known by, and for no other.
        // And only where every objection names that certificate itself. One that somebody else
        // signed is objected to by its signer's name, and passing that over would pass it over
        // for every other certificate of that signer's: such a KVM is let in where Windows trusts
        // the signer, and by that.
        // (The rule itself is kvm::objectedTo, which the lines the program speaks itself keep too.)
        const QSslCertificate certificate = reply->sslConfiguration().peerCertificate();
        const kvm::Objected objected = kvm::objectedTo(certificate, errors, m_where.knownByCertificate,
                                                       m_where.certificate, m_where.address.host());
        if (objected == kvm::Objected::PassedOver) {
            reply->ignoreSslErrors(errors);
            return;
        }
        m_shownCertificate = shownBy(reply->sslConfiguration());
        if (objected == kvm::Objected::BySigner) {
            reply->setProperty("certificate", "cert_signer"_ba);
            reply->setProperty("certificateAt", m_where.address.host()); // (what helps then hangs on it)
        } else if (objected == kvm::Objected::ChainNotSent) {
            reply->setProperty("certificate", "cert_chain"_ba);
        } else {
            reply->setProperty("certificate", m_where.knownByCertificate ? "cert_mismatch"_ba : "cert_invalid"_ba);
        }
    });
    // The two have agreed on how to speak, and nothing has been sent yet. (Said only of a line made for this question:
    // one it goes on that was open already agreed long before.)
    connect(reply, &QNetworkReply::encrypted, this, [this, reply, onItsLine = question.onItsLine, notAnyMore] {
        // The line was let in: from here on whether the question went out is no longer what Qt says of it, and
        // it is never told as not there. (Over plain HTTP Qt says nothing between being let in and the question
        // going out.)
        reply->setProperty("saysWhenOut", false);
        if (m_where.knownByCertificate) {
            const QSslCertificate shown = reply->sslConfiguration().peerCertificate();
            const QByteArray sha256 = shownBy(reply->sslConfiguration());
            if (sha256 != m_where.certificate) {
                m_shownCertificate = sha256;
                reply->setProperty("certificate", "cert_mismatch"_ba);
                reply->abort();
                return;
            }
            // The one it is known by, and the certificate itself this time: told once, for whoever
            // keeps it beside the fingerprint. (What is said is what was just hashed, and no other.)
            if (!std::exchange(m_toldItsCertificate, true)) {
                emit showedItsCertificate(shown.toDer());
            }
        } else if (!m_onWindowsWord.letIn(m_where.address, reply)) {
            // Windows' word would do, and its maker is known to have revoked it. (Whether one did is asked beside the
            // lines, and none waits for it. What it showed is not kept as something to say yes to.)
            reply->setProperty("certificate", "cert_revoked"_ba);
            reply->abort();
            return;
        }
        if (onItsLine) {
            // A line made anew for a question that goes only on the one open before it (Ask::onItsLine): that one is
            // gone, and whoever answers here was not asked which it is. Nothing of it goes.
            reply->setProperty("gaveUp", "lineMadeAnew"_ba);
            reply->abort();
            return;
        }
        if (const QByteArray why = notAnyMore.why(); !why.isEmpty()) {
            // A line made for a question that goes out by a time (Ask::outBy), agreed on later, or for one whom it is
            // for has gone meanwhile (Ask::wantedBy): it is stopped here, before a byte of it goes. Else it goes.
            reply->setProperty("gaveUp", why);
            reply->abort();
            return;
        }
        reply->setProperty("agreedOn", true);
    });
    connect(reply, &QNetworkReply::metaDataChanged, reply, [reply, whole, largest = question.largest] {
        const QVariant length = reply->header(QNetworkRequest::ContentLengthHeader);
        if (whole && length.isValid() && length.toLongLong() > largest) {
            reply->setProperty("tooMuch", true);
            reply->abort();
        }
        const QByteArray packing = reply->rawHeader("Content-Encoding"_ba).trimmed().toLower();
        if (!packing.isEmpty() && packing != "identity"_ba) {
            reply->setProperty("packed", true);
            reply->abort();
        }
    });
    if (whole) {
        connect(reply, &QNetworkReply::readyRead, reply, [reply, largest = question.largest] {
            if (reply->bytesAvailable() > largest) {
                reply->setProperty("tooMuch", true);
                reply->abort();
            }
        });
    }
    // On its way: the question read before a password arms what goes only on its line (a question that goes only on its
    // line leaves it as it is, and any other disarmed it, above, and arms it only here).
    if (!question.onItsLine) {
        m_afterTheRoot = question.beforeAPassword;
    }
    return reply;
}

base::Result<QNetworkReply*> DeviceAsker::onALineOfItsOwn(const QUrl& url, const QNetworkRequest& request, int quietMs)
{
    // The question as Qt sends it, but that its line ends with it: the line is its alone.
    std::optional<QByteArray> asking = OwnLineReply::askingOf("GET"_ba, url, request, {}, false);
    if (!asking) {
        return notFitToBeSent();
    }
    DeviceLine::Limits limits;
    // To be let in, it has what a question has, and its quiet besides: the time to be let in is the question's own,
    // which ends it first ("unreachable", sendOut). The question is the one thing said on it, and may wait to leave as
    // long as an answer may be silent; what it reads a second is held to nothing short of what a link carries, the
    // stream keeping its own limits on that (a thousand pictures a second, kvmd_stream.cpp). It takes off the line a
    // piece of endlessPieceBytes at a time (device_asker.h says why).
    limits.letInWithinMs = m_times.connectWithinMs + quietMs;
    limits.lateAfterMs = std::max(quietMs, limits.lateAfterMs);
    limits.mostBytesASecond = qint64{1024} * 1024 * 1024;
    limits.mostMessagesASecond = 1'000'000;
    limits.largestFrameBytes = endlessPieceBytes;
    OwnLineReply::Asked asked{url, url, std::move(*asking), limits};
    asked.endless = true;
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): this asker's child, and its caller's to end, as Qt's replies are
    return new OwnLineReply(std::move(asked), this);
}

base::Result<QNetworkReply*> DeviceAsker::onTheKeptLine(const Ask& question, const QUrl& url,
                                                        const QNetworkRequest& request, int quietMs,
                                                        const QHostAddress& answeredFrom)
{
    // Fit to go at all, before anything is done with the line kept (which one that is not leaves as it is): its body in
    // hand (no question of such an asker reads one as it goes), and nothing in it that could split it.
    if (question.streamed != nullptr) {
        return notFitToBeSent();
    }
    std::optional<QByteArray> asking = OwnLineReply::askingOf(question.method, url, request, question.body, true);
    if (!asking) {
        return notFitToBeSent();
    }
    // Nor one that no line takes: a question larger than a line may hold unsent ends that line (DeviceLine::sayAs), and
    // asked on a second one it would end that as well, a body sent twice to its connections for nothing. Refused here,
    // before the line kept is touched: it stays as it is (the outside re-check of 0.2.1, n1.5).
    if (!DeviceLine::mayCarry(asking->size(), DeviceLine::Limits{})) {
        wipeInPlace(*asking);
        return notFitToBeSent();
    }
    // The line the answer before came on, where it still stands: every question of this asker goes on it, and one that
    // goes only on its line (Ask::onItsLine) on it or nowhere.
    // Another question of this asker is on the connection, or waits for it: this one waits behind those
    // (nextOnTheLine), and one that goes only on its line for the line it was asked behind.
    const bool behind = (m_onTheLine != nullptr && !m_onTheLine->isFinished()) || !m_waiting.isEmpty();
    const quint64 number = m_keptNumber;
    std::unique_ptr<DeviceLine> line = behind ? nullptr : takeKept();
    // (The number of the line this is asked behind: the one the question before it is asked behind, or the line that
    // one is on now; none where it is to be made.)
    quint64 behindNumber = 0;
    if (!m_waiting.isEmpty()) {
        behindNumber = m_waiting.constLast().behind;
    } else if (const auto* ahead = qobject_cast<const OwnLineReply*>(m_onTheLine.data()); ahead != nullptr) {
        behindNumber = ahead->lineNumber();
    }
    // Right behind an answer, a question that answers it (Ask::anewToItsPeer) may go once on a line made anew to where
    // that answer came from, where its line is gone or ends before it goes: held to the very address that line reached
    // (DeviceLine::Where::at), never to its name looked up again. One asked behind another question goes on its line
    // or nowhere (nextOnTheLine), and is held to no address.
    const bool anew = !behind && question.onItsLine && question.anewToItsPeer && !answeredFrom.isNull();
    if (!behind && question.onItsLine && line == nullptr && !anew) {
        // The line its root was read on is gone, or there was none: nothing goes, on a new line least of all.
        wipeInPlace(*asking);
        return lineMadeAnew();
    }
    DeviceLine::Limits limits;
    // To be let in, it has what a question has, and its quiet besides, as a line of its own has (onALineOfItsOwn); what
    // it reads a second is held to nothing short of what a link carries: the answer's own bound and the asker's limits
    // on its whole hold it (sendOut).
    limits.letInWithinMs = m_times.connectWithinMs + quietMs;
    limits.lateAfterMs = std::max(quietMs, limits.lateAfterMs);
    limits.mostBytesASecond = qint64{1024} * 1024 * 1024;
    limits.mostMessagesASecond = 1'000'000;
    // Held to its quiet as Qt holds a question to its transfer timeout, and a GET that goes on any line asked once more
    // on a new one where its line fell before a byte of the answer came, as Qt asks one (and nothing else) again.
    // (Where the line handed on ended, or carried anything, before the question went, any question that goes on any
    // line goes on a new one: nothing of it went.)
    OwnLineReply::Asked asked{url, url, std::move(*asking), limits, question.method, true};
    asked.quietMs = quietMs;
    asked.againOnce = question.method == "GET"_ba && !question.onItsLine;
    asked.onlyOnThisLine = question.onItsLine;
    if (anew) {
        // (Handed the line that answer came on, which may end before it goes: then there, once.)
        asked.at = answeredFrom;
    }
    // (By its time, where it goes by one: looked at where its bytes go out.)
    asked.outBy = question.outBy;
    // NOLINTBEGIN(cppcoreguidelines-owning-memory): this asker's child, and its caller's to end, as Qt's replies are
    auto* reply = behind ? new OwnLineReply(std::move(asked), OwnLineReply::Waiting{}, this)
                         : new OwnLineReply(std::move(asked), OwnLineReply::Handed{std::move(line), number}, this);
    // NOLINTEND(cppcoreguidelines-owning-memory)
    // (The line is kept here, before whoever hears the answer: the next question, which may be asked from inside that,
    // finds the line kept, and waits behind whatever was asked since. The next that waits goes a turn of the loop
    // later, with the answer told (send): an end said from inside the line's own delivery must not have anything run
    // there that may end, or delete, what that delivery is using.)
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        if (m_onTheLine != reply) {
            return; // (let go of, or refused, while it waited: the line is another question's)
        }
        m_onTheLine = nullptr;
        m_answeredFrom = reply->answeredFrom();
        keep(reply->takeLine(), reply->lineNumber());
        later([this] { nextOnTheLine(); });
    });
    // (A question let go of before its answer has its line go with it, and says nothing of it: the next that waits has
    // its turn all the same.)
    connect(reply, &QObject::destroyed, this, [this] {
        if (m_onTheLine.isNull()) {
            nextOnTheLine();
        }
    });
    if (behind) {
        m_waiting.append(
            Waiting{QPointer<QNetworkReply>(reply), question.onItsLine, behindNumber, question.beforeAPassword});
    } else {
        m_onTheLine = reply;
    }
    return reply;
}

std::unique_ptr<DeviceLine> DeviceAsker::takeKept()
{
    std::unique_ptr<DeviceLine> line = std::exchange(m_keptLine, nullptr);
    if (line == nullptr) {
        return nullptr;
    }
    disconnect(line.get(), nullptr, this, nullptr);
    if (!line->isIn()) {
        line.release()->deleteLater(); // (this may be asked from inside what it says)
        return nullptr;
    }
    return line;
}

void DeviceAsker::nextOnTheLine()
{
    // A question read before a password was let go of while it waited: it never went, so nothing was read on any line
    // for the password that was asked behind it, which is refused, and so is any that goes only on its line right after
    // that one (the seventh re-check of the outside review of 0.2.1, 1.3: the line kept from the question before the
    // root was the number the password was asked behind, and it went on it).
    bool rootGone = false;
    while (!m_waiting.isEmpty() && (m_onTheLine == nullptr || m_onTheLine->isFinished())) {
        const Waiting next = m_waiting.takeFirst();
        auto* reply = qobject_cast<OwnLineReply*>(next.reply.data());
        if (reply == nullptr || reply->isFinished()) {
            // (let go of, or given up, while it waited)
            if (next.root) {
                rootGone = true;
                // (Nothing was read before a password: none goes on what is kept. Unless another question that goes on
                // any line was asked after it: what that one armed, or not, when it was asked stands. The eighth
                // re-check of the outside review of 0.2.1, y1.6: a root asked behind the one let go of was disarmed.)
                if (std::ranges::none_of(m_waiting, [](const Waiting& later) { return !later.onItsLine; })) {
                    m_afterTheRoot = false;
                }
            } else if (!next.onItsLine) {
                rootGone = false;
            }
            continue;
        }
        const quint64 number = m_keptNumber;
        std::unique_ptr<DeviceLine> line = takeKept();
        if (next.onItsLine && (rootGone || line == nullptr || number != next.behind)) {
            // (The line it goes only on ended, or is another than the one its answer before it came on, or the question
            // before it never went: nothing of it goes, on a new line least of all; what goes on the line that stands,
            // a question after it does.)
            if (line != nullptr) {
                keep(std::move(line), number);
            }
            reply->refuse();
            continue;
        }
        if (!next.onItsLine) {
            rootGone = false;
        }
        m_onTheLine = reply;
        reply->start(std::move(line), number);
    }
}

void DeviceAsker::keep(std::unique_ptr<DeviceLine> line, quint64 number)
{
    m_keptLine = std::move(line);
    m_keptNumber = m_keptLine != nullptr ? number : 0;
    if (m_keptLine == nullptr) {
        return;
    }
    // While it waits for the next question: anything that comes on it unasked, or its end, and it carries none.
    const auto drop = [this] {
        if (m_keptLine != nullptr) {
            disconnect(m_keptLine.get(), nullptr, this, nullptr);
            m_keptLine->cut();
            m_keptLine.release()->deleteLater();
        }
    };
    connect(m_keptLine.get(), &DeviceLine::bytesCame, this, drop);
    connect(m_keptLine.get(), &DeviceLine::ended, this, drop);
}

std::optional<base::Error> DeviceAsker::whyNoAnswer(const QNetworkReply* reply)
{
    // The send notification helps distinguish admission from response timeouts.
    // Its absence is not proof that nothing reached the peer: a remote-close error
    // can arrive without it, and the request may have been acted on all the same.
    const bool neverWent = reply->property("saysWhenOut").toBool() && !reply->property("wentOut").toBool();
    // But where this program sees for itself whether it went (its body handed over, TimedBody; or a line made for it
    // alone, that is not up yet), what did not go did not go, however its line ended.
    const bool seenNotToGo = reply->property("saysItWent").toBool() && !reply->property("wentOut").toBool();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray certificate = reply->property("certificate").toByteArray();
    const QByteArray gaveUp = reply->property("gaveUp").toByteArray();
    const QNetworkReply::NetworkError error = reply->error();
    // Of the line, and not what the KVM answered: Qt numbers those below 200, and one more.
    const bool ofTheLine =
        error != QNetworkReply::NoError && (static_cast<int>(error) < 200 || error == QNetworkReply::ProtocolFailure);
    if (certificate == "cert_mismatch"_ba) {
        return certificateChanged();
    }
    if (certificate == "cert_signer"_ba) {
        return certificateOfAnUnknownSigner(reply->property("certificateAt").toString());
    }
    if (certificate == "cert_chain"_ba) {
        return certificateChainNotSent();
    }
    if (certificate == "cert_revoked"_ba) {
        return certificateRevoked();
    }
    if (!certificate.isEmpty()) {
        return certificateNotTrusted();
    }
    if (reply->property("tooMuch").toBool()) {
        return tooMuch();
    }
    if (reply->property("packed").toBool()) {
        return packed();
    }
    if (gaveUp == "lineMadeAnew"_ba) {
        return lineMadeAnew();
    }
    if (gaveUp == "tooLate"_ba) {
        return tooLate();
    }
    if (gaveUp == "notWanted"_ba) {
        return notWanted();
    }
    if (gaveUp == "spokeFirst"_ba) {
        return spokeFirst();
    }
    if (gaveUp == "unreachable"_ba) {
        return unreachable();
    }
    if (gaveUp == "brokeOff"_ba) {
        // (As one whose line fell by itself: lookAtWhatWasLetIn.)
        return neverWent ? unreachable() : lineFell();
    }
    if (gaveUp == "timeout"_ba) {
        return neverWent ? unreachable() : tookTooLong();
    }
    if (!ofTheLine && status != 0) {
        return std::nullopt;
    }
    switch (error) {
    case QNetworkReply::OperationCanceledError:
        // Every end this asker makes itself is marked above (a deadline, a bound, a certificate): this is the abort of
        // whoever was handed the reply (Ask::handed), who knows why, and is told that it was it (the third re-check of
        // the outside review of 0.2.1, t1.3), not that a connection failed.
        return cancelled();
    case QNetworkReply::ConnectionRefusedError:
    case QNetworkReply::HostNotFoundError:
        // Before a line was there at all.
        return unreachable();
    case QNetworkReply::RemoteHostClosedError:
        // A peer closed an established line, even if its send notification is missing.
        return seenNotToGo ? unreachable() : lineFell();
    case QNetworkReply::TimeoutError:
        // Nothing came for too long.
        return neverWent ? unreachable() : tookTooLong();
    default:
        // Usually a line the KVM closed while it sat unused, or because it restarted. Qt
        // has by then asked a GET again by itself, once, and nothing else: not a POST, a
        // PATCH or a DELETE (all tried, on a new line and on a kept one): a power button is
        // not pressed twice. And Qt's words for much else, a line that broke after the
        // question went among them: so none of them is "not there" by itself.
        return neverWent || seenNotToGo ? unreachable() : lineFell();
    }
}

void DeviceAsker::send(const Ask& question, const QByteArray& token, std::function<void(base::Result<Reply>)> done)
{
    const base::Result<QNetworkReply*> asked = sendOut(question, token);
    if (!asked) {
        // (Refused before anything went: what the question carries is written over as what went is (SentBody), once
        // whoever asked and whoever hears have let go of theirs. The second re-check of the outside review of 0.2.1,
        // r1.4: only the copy this asker made was, and a password in the caller's own body went back to the heap as
        // it was; the third, t1.4: nor where this asker ends before the turn comes: the body is let go of last, by
        // what holds it, and written over there.)
        later([body = std::make_shared<WipedBody>(question.body), done = std::move(done),
               error = asked.error()]() mutable {
            const std::function<void(base::Result<Reply>)> told = std::move(done);
            told(error);
        });
        return;
    }
    QNetworkReply* reply = asked.value();
    // (What it asks of the answer is the question's: kept with it. What it sent is written over by SentBody.) Both,
    // and whoever is to hear the answer, are the reply's, and end with it on its thread, never with what listens to the
    // reply below, which Qt may let go of on its own network thread (kept_with.h).
    struct Waiting {
        Ask question; // (its body is `body`, below, and not here)
        std::shared_ptr<WipedBody> body;
        std::function<void(base::Result<Reply>)> done;
    };
    Waiting kept{question, std::make_shared<WipedBody>(question.body), std::move(done)};
    kept.question.body.clear();
    Waiting* const waiting = &keptWith(*reply, std::move(kept));
    // The answer, or why there is none, made of the reply as it stands where it ends: it may be ended and deleted at
    // once, by whoever is handed it (Ask::handed) as much as by anything else, with what it keeps.
    const auto answerOf = [this, reply, waiting]() -> base::Result<Reply> {
        const Ask& question = waiting->question;
        if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 0) {
            m_heard.start(); // (it answered, whatever it said and whatever became of the answer)
        }
        if (const std::optional<base::Error> why = whyNoAnswer(reply)) {
            return *why;
        }
        Reply said;
        said.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        said.body = reply->readAll();
        said.kind =
            reply->header(QNetworkRequest::ContentTypeHeader).toByteArray().split(';').value(0).trimmed().toLower();
        for (const QByteArray& name : question.headers) {
            said.headers.insert(name.toLower(), reply->rawHeader(name).trimmed().toLower());
        }
        for (const QByteArray& name : question.headersAsSent) {
            said.headersAsSent.insert(name.toLower(), reply->rawHeader(name).trimmed());
        }
        said.cookies = reply->header(QNetworkRequest::SetCookieHeader).value<QList<QNetworkCookie>>();
        said.reason = reply->attribute(QNetworkRequest::HttpReasonPhraseAttribute).toByteArray().left(mostReasonBytes);
        for (const QByteArray& option : reply->rawHeader("Connection"_ba).split(',')) {
            said.lineEnds = said.lineEnds || option.trimmed().compare("close"_ba, Qt::CaseInsensitive) == 0;
        }
        return said;
    };
    // Heard a turn of the loop after the reply's end, always, and by what the answer was made of by then (the second
    // re-check of the outside review of 0.2.1, n1.4, r1.6 and r1.2 with 1.13): an end said from inside the line's own
    // delivery of the answer (a line of this program's own says it from inside the piece that completed it) must not
    // have whoever hears it run there. A nested wait for the next answer, asked on the line kept, found the line's
    // delivery held until that one returned, and timed out for an answer that was there; and an asker or a line deleted
    // there was freed under the delivery that was still using it. Nor is an end heard by what the reply keeps, which
    // goes with the reply where it is deleted at once (Ask::handed deletes it after abort): the answer is held by the
    // callback that tells it, and by this asker alone.
    // The body goes with the callback, which lets go of what it captured before the body does (t1.4: a callback that
    // captured its question, and ends its asker, left the last copy of a password unwiped).
    // The reply itself is let go of as the answer is told, and not before: whoever asked reads what became of it off
    // the reply it was handed (Ask::handed: whether an answer began on it, whatever became of the rest, says whether
    // contact was lost), and it is there until `done` has returned, as it was where `done` was told from inside the
    // end. (Let go of at its end, it was gone a turn of the loop before it was heard of: the third re-check of the
    // outside review of 0.2.1, found by the Proxmox driver's answer too large.) Deleted after `done` has returned, and
    // not queued for deletion before it: neither a nested loop in `done` nor an explicit dispatch of deferred deletes
    // there takes it away (the fourth re-check, u1.1). Where `done` ends this asker, the reply goes with it.
    connect(reply, &QNetworkReply::finished, this, [this, answerOf, waiting, reply] {
        const QPointer<QNetworkReply> line(reply);
        later([this, line, body = waiting->body, done = std::move(waiting->done), answer = answerOf()]() mutable {
            const auto letGoOfTheReply = qScopeGuard([line] {
                if (line != nullptr) {
                    line->deleteLater();
                }
            });
            nextOnTheLine(); // (begun as the one before is over, before whoever asked hears it)
            const std::function<void(base::Result<Reply>)> told = std::move(done);
            told(std::move(answer));
        });
    });
    if (question.handed) {
        question.handed(reply);
    }
}

void DeviceAsker::whenUp(const Ask& first, std::function<void(std::optional<base::Error>)> then)
{
    if (heardWithin(m_times.connectWithinMs)) {
        later([then = std::move(then)] { then(std::nullopt); });
        return;
    }
    // (A question that does nothing, and carries no session: under the guess, as every such question is.)
    Q_ASSERT(!first.doesSomething && first.method == "GET"_ba);
    send(first, {}, [then = std::move(then)](const base::Result<Reply>& reply) {
        then(reply ? std::nullopt : std::optional<base::Error>(reply.error()));
    });
}

} // namespace qkvm::core
