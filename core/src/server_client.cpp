#include <qkvm/core/server_client.h>
#include <qkvm/core/wiped.h>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <utility>

#include <QCoreApplication>
#include <QDateTime>
#include <QEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkCookie>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRegularExpression>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QTimer>
#include <QUrlQuery>

#include <qkvm/core/certificate_revocation.h>
#include <qkvm/core/kept_with.h>
#include <qkvm/core/kvm_certificate.h>
#include <qkvm/core/network_end.h>
#include <qkvm/core/read_ahead.h>
#include <qkvm/core/tls.h>

#include "own_line_reply.h"
#include "server_lines.h"

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

// How long a call may take before the server counts as not answering. A picture is given longer: the
// server may have to fetch it from the machine first.
constexpr int answerWithinMs = 10'000;
// A file of the wall is sealed and opened with a passphrase, which is slow on purpose: the page
// gives the server a minute for either, and two to take one in.
constexpr int fileWithinMs = 60'000;
constexpr int takeWithinMs = 120'000;
// An action is over when the machine says so, and typing a long text takes it more than a minute.
// Giving up sooner would invite a second try, and the text typed twice. As long as the page waits.
constexpr int doneWithinMs = 150'000;
// Start into BIOS setup over a slow controller: two minutes to come to its restart, and what is under way then (a
// request, a clearing of the boot override) is finished before the server answers, so that the answer can say what
// is left set. As long as the page waits for it (SETUP_PATIENCE).
constexpr int setupWithinMs = 240'000;
// ...and the read of its machine's power right before it is sent goes by within this of its going out, or it is not
// sent: the server's own look, which may be up to 4 seconds old as it answers (its STATUS_TTL), is no older than that
// much more by the time it is judged (the eighth re-check of the outside review of 0.2.1, y3.1).
constexpr int powerReadWithinMs = 4'000;
// A controller takes its time to make out a pass into its console. As long as the page waits.
constexpr int consoleWithinMs = 30'000;
// A two-factor code: the server waits up to 25 seconds for its KVM.
constexpr int codeWithinMs = 40'000;
// Virtual media (0.3.0). A list is asked of the machine there and then: as long as the page waits for it. A mount, an
// unmount and a deletion: a server's mount may wait for its drive to show (90 s), its answer (60 s) and its task
// (120 s), and one that restarts the machine for it to stop and to start again; as long as the page waits (its
// MEDIA_PATIENCE).
constexpr int mediaListWithinMs = 30'000;
constexpr int mediaWithinMs = 420'000;
// An upload may take hours: it is given as long as something comes or goes (ServerClient::m_uploadQuietMs), and all
// told as long as the server gives it (UPLOAD_MOST, a day), and its answer after that.
constexpr int uploadWholeWithinMs = 25 * 3600 * 1000;
// How long a line the server kept may be idle here before it is let go of, in seconds (b11): well within qKVM's own
// keep-alive (uvicorn's five seconds), so that nothing is written on a line the server may be closing just then, and
// within what a proxy before it is likely to keep; and long enough that the wall's own looks, a second or two apart,
// go on one line and not on a new one (and a new TLS handshake) each time.
constexpr int idleLineSeconds = 2;
// What the server says of an image's name where it does not take it (kvm.NAME_RULE).
// Each of these is how long nothing may come. The whole of a call, from the question to the last
// byte of its answer, may take this many times as long (finish()).
constexpr int wholeWithinTimes = 2;

// The longest the server is taken at its word on how long to be left alone (Retry-After), whoever says so: a sign-in
// as long as the server locks an address out at the most (fifteen minutes); a live picture's pass as long as a display
// link's key waits at the longest; a history read as long as the page backs off at the longest (a minute).
constexpr int longestSignInWaitMs = 900'000;
constexpr int longestLiveWaitMs = 300'000;
constexpr int longestReadWaitMs = 60'000;

// How long the server asked to be left alone with a refusal, in milliseconds: what Retry-After says in whole seconds,
// on a refusal in the server's own shape (what a gateway's page names is the gateway's guess), never more than
// `longestMs`. 0: it named no time, or what answered was not the server, or there was no answer.
int waitSaidMs(const QNetworkReply* reply, int longestMs)
{
    if (reply == nullptr || !reply->property("itsOwnWords").toBool()) {
        return 0;
    }
    bool isNumber = false;
    const qlonglong seconds = reply->rawHeader("Retry-After"_ba).trimmed().toLongLong(&isNumber);
    return isNumber ? static_cast<int>(std::clamp<qlonglong>(seconds, 0, longestMs / 1000) * 1000) : 0;
}

// The server's name for its session, and the most a session is long: more is not one of the server's.
constexpr const char* sessionCookie = "qkvm_session";
constexpr qsizetype longestSession = 512;

// Whether this could be a session of the server's: only what a cookie's value can be is ever sent.
bool isSession(const QByteArray& value)
{
    return !value.isEmpty() && value.size() <= longestSession && std::ranges::all_of(value, [](char letter) {
        return letter > 0x20 && letter < 0x7F && letter != '"' && letter != ',' && letter != ';' && letter != '\\';
    });
}

// What an answer gives of sessions, read once (the fifth re-check of the outside review of 0.2.1, v3.3: read twice, a
// session whose date went by between the two readings was one and none). Sessions are the cookies of the server's name,
// of the shape of one, and not over already (a cookie that ends one, its date gone by, gives none: the fourth re-check,
// u3.2, where a proxy's ending of a session of that name beside the server's own was counted as a second one). One is
// the server's where it is for the whole of the server and names no host (Path=/, and no Domain), as a QKVM always
// gives its own: one for another path, or another host, is a proxy's, and the server's is not known then (the fifth
// re-check, v3.4: alone, beside an ending of the server's, it was taken); so is one that says no path, which a browser
// takes for the path asked (a display link's /api/v1), and one that names a host, the server's own as well (the sixth
// re-check, of v3.4: both were taken). Of two, which is the server's is not known either (the third re-check, t3.2).
struct SessionGiven {
    QByteArray value;
    bool unclear = false; // two, or one not for the whole of the server only
};

SessionGiven sessionGiven(const QNetworkReply& reply)
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const auto cookies = reply.header(QNetworkRequest::SetCookieHeader).value<QList<QNetworkCookie>>();
    QList<QNetworkCookie> live;
    for (const QNetworkCookie& cookie : cookies) {
        if (cookie.name() == sessionCookie && isSession(cookie.value()) &&
            (!cookie.expirationDate().isValid() || cookie.expirationDate() > now)) {
            live.append(cookie);
        }
    }
    if (live.isEmpty()) {
        return {};
    }
    const QNetworkCookie& one = live.constFirst();
    const bool theServers = one.path() == "/"_L1 && one.domain().isEmpty();
    if (live.size() > 1 || !theServers) {
        return {{}, true};
    }
    return {one.value(), false};
}

// What is told of a call that waited, and is not sent (ServerClient::notSent).
constexpr const char* anotherNamedSaid = "Another qKVM was named before this was sent. Nothing was sent.";
constexpr const char* signedOutSaid = "You were signed out before this was sent. Nothing was sent.";
constexpr const char* changedSaid =
    "The session changed, the program was locked, or the wall was left before this was sent. Nothing was sent.";
// ...and of what acts on a machine where the server does not say 0.4.0 or later.
base::Error toAnOlderServer()
{
    return {olderServer, std::string(olderServerSaid) + " Nothing was sent."};
}

// What an answer of a session that was left is told with (ServerClient::superseded).
constexpr const char* supersededSaid =
    "The session changed while this was being asked. Nothing was taken from the answer.";

// What marks an attempt's question (ServerClient::marked): the number m_sessionsHad was at as it began. Set on the
// question before it is made, as pictureMark is (the sixth re-check of the outside review of 0.2.1, w3.5: set on its
// reply, it came a step after the window it was to close).
constexpr auto attemptMark = static_cast<QNetworkRequest::Attribute>(QNetworkRequest::User + 2);
// What marks a word of what answers (askHealth): the visit it was asked in (m_visits), set the same way.
constexpr auto visitMark = static_cast<QNetworkRequest::Attribute>(QNetworkRequest::User + 3);

// What marks a sign-out: it goes to the server it was asked of, whatever was named or done here since (sendOut).
constexpr auto leavingMark = static_cast<QNetworkRequest::Attribute>(QNetworkRequest::User + 4);
// What holds a question to a certificate the server showed before (pollHandoff), as its SHA-256: looked at before
// anything is sent (watchCertificate). Set the same way.
constexpr auto certificateMark = static_cast<QNetworkRequest::Attribute>(QNetworkRequest::User + 5);

// Whether Qt starts this question a turn after it was made (boundAtOnce): one that sends a body. (Qt starts a GET, a
// HEAD and a DELETE from inside the call that makes it.)
bool startsATurnLater(const QNetworkReply& reply)
{
    const QNetworkAccessManager::Operation operation = reply.operation();
    return operation != QNetworkAccessManager::GetOperation && operation != QNetworkAccessManager::HeadOperation &&
           operation != QNetworkAccessManager::DeleteOperation;
}

// The reply of a question just made, told at once how much of its answer may be gathered: a byte more than the answer
// may be, so that one too large is seen to be (finish). Without a bound, Qt's own thread took all a server sent while
// the interface was busy elsewhere, at the link's rate, whatever the answer may be (64 MB in a second for an answer of
// two: test_server_client), as for a device's (DeviceAsker::sendOut). Qt starts a question that sends nothing (a GET)
// from inside get(), and its own thread reads the answer, with no bound, as fast as it comes, until the bound reaches
// it by a word queued to that thread here; and what it took before that it never counts against the bound (Qt 6.12:
// QNetworkReplyHttpImpl, QHttpThreadDelegate). So nothing stands between the question and its bound, where the
// interface thread could be held while Qt reads on: no word to the reply, no connect, no sweep of the list (a picture's
// mark is its question's own: pictureMark). (Told after those, as until 0.2.1, it let Qt take in all a server sent in
// that moment: outside review of 0.2.1.) What Qt still takes before the word reaches it is cut off once it is
// more than may be (finish), and over plain HTTP Qt may take one read of what Windows holds at this end beyond the
// bound, of an answer that says no length, until that cut (Qt 6.12: own_line_reply.h says how).
// A question that sends a body (a POST, a PUT) Qt starts only a turn later, by a call it queues to the reply as it
// makes it (_q_startOperation), and the word of the bound is heard by Qt's thread only from then on (postRequest
// connects it): told before, it reaches nobody, and Qt's thread read all the answer without a bound (outside review
// of 0.2.1). So such a question is started here and now, by that call of Qt's delivered at once (each body this
// program sends is a buffer or a file of a length said, which Qt starts by that one call), and its bound told once
// more right after: its word goes to Qt's thread right behind the one that starts the question there, before its line
// is up, and so before any answer, with no turn of this thread between the two, where it could be held while Qt reads
// on. (Told by a call queued behind Qt's, as in 0.2.1 as reviewed, a turn of this thread stood between them: the
// outside review of 0.2.1, 3.8.) (startsATurnLater.)
QNetworkReply* boundAtOnce(QNetworkReply* reply, qsizetype largest)
{
    reply->setReadBufferSize(largest + 1);
    // (One on a line of this program's own holds no more than that from the first, and nothing is queued to it.)
    if (startsATurnLater(*reply) && qobject_cast<OwnLineReply*>(reply) == nullptr) {
        QCoreApplication::sendPostedEvents(reply, QEvent::MetaCall);
        reply->setReadBufferSize(largest + 1);
    }
    return reply;
}

// What marks a question for a picture of a machine's screen (finish): set on the question before it is made, so that
// nothing is said to its reply before its bound (boundAtOnce). Qt carries a request's attributes from User on as they
// are, and sends none of them.
constexpr auto pictureMark = static_cast<QNetworkRequest::Attribute>(QNetworkRequest::User + 1);

base::Error notReached(const QNetworkReply& reply)
{
    return {ServerClient::unreachable, "qKVM could not be reached: " + reply.errorString().toStdString()};
}

// Whether this is something the program found itself (ServerClient::unreachable and the others):
// those are written with a colon, and no word of a server's is.
bool isOwnFinding(const base::Error& error)
{
    return error.code.find(':') != std::string::npos;
}

// A question that sends something along, which is JSON for every call that does.
QNetworkRequest asJson(QNetworkRequest asked)
{
    asked.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_s);
    return asked;
}

// A body that carries a secret (a password, a passphrase, a display link's key), made once (secretJson, exportBody,
// importBody): held through this one by every copy of the call that sends it, and written over by whoever lets go of
// it last (wipeInPlace passes by what another still holds). Qt holds what it was handed until the reply goes, and lets
// go of it as the reply goes, after the reply's own children; the line it went on goes a turn after that
// (onALineOfItsOwn), and keeps this until then (sent). (Over plain HTTP the question is written whole, once, and its
// reply writes that over: OwnLineReply.) So the last copy is written over, as a driver's sign-in is
// (DeviceAsker's SentBody): it went in JSON that Qt's documents made, and nothing wrote that over (the second security
// review of 0.3.0, 1-C4).
class SecretBody final {
public:
    explicit SecretBody(QByteArray bytes) : m_bytes(std::move(bytes)) {}
    SecretBody(const SecretBody&) = delete;
    SecretBody& operator=(const SecretBody&) = delete;
    SecretBody(SecretBody&&) = delete;
    SecretBody& operator=(SecretBody&&) = delete;
    ~SecretBody() { wipeInPlace(m_bytes); }

    const QByteArray& bytes() const { return m_bytes; }

private:
    QByteArray m_bytes;
};

// What keeps a secret body for as long as the line its question went on is.
class KeptByItsLine final : public QObject {
public:
    KeptByItsLine(std::shared_ptr<const void> body, QObject* line) : QObject(line), m_body(std::move(body)) {}

private:
    std::shared_ptr<const void> m_body;
};

// What is said of a QKVM that does not speak this program's version of the API: with the versions
// it does speak, so that whoever reads it sees which of the two is behind.
base::Error speaksOtherVersions(const QStringList& apis)
{
    QString theirs = apis.join(u", "_s);
    if (const qsizetype last = theirs.lastIndexOf(u", "_s); last >= 0) {
        theirs.replace(last, 2, u" and "_s);
    }
    const QString said =
        apis.isEmpty() ? u"This qKVM names no version of its API"_s : u"This qKVM speaks %1 of its API"_s.arg(theirs);
    return {ServerClient::otherVersion,
            (said + u", and this program speaks %1. One of the two has to be updated."_s.arg(spokenApi)).toStdString()};
}

// What of these has not left this PC yet is taken back (ServerClient::lostContact), and so is what
// has left, has no answer begun, and is of what is sent again by itself where its line falls (by Qt all
// but a POST; on a line of this program's own, plain HTTP, what only asks): a question that only asks, to be asked
// anew, anything else to be given up.
void takeBack(const QList<QPointer<QNetworkReply>>& out)
{
    for (const QPointer<QNetworkReply>& reply : out) {
        if (reply == nullptr || reply->isFinished()) {
            continue;
        }
        const QNetworkAccessManager::Operation operation = reply->operation();
        const bool sentAgain = qobject_cast<OwnLineReply*>(reply.data()) != nullptr
                                   ? operation == QNetworkAccessManager::GetOperation
                                   : operation != QNetworkAccessManager::PostOperation &&
                                         operation != QNetworkAccessManager::CustomOperation;
        if (reply->property("wentOut").toBool() && (!sentAgain || reply->property("answerBegun").toBool())) {
            continue;
        }
        // (One that has failed by itself already, and only has not said so yet, is left to
        // say it: it goes nowhere any more, and Qt complains of a second end to it.)
        if (reply->error() != QNetworkReply::NoError) {
            continue;
        }
        const bool onlyAsks = operation == QNetworkAccessManager::GetOperation;
        reply->setProperty(onlyAsks ? "takenBack" : "lostMeanwhile", true);
        reply->abort();
    }
}

// A server's version as its word of what it is says it, read whole: its first, second and third numbers (a version
// without its third is taken as its first release), and whether it says a pre-release of them (a, b, rc or dev), where
// it is one in the shape a QKVM gives it in (as Python's packages write them: "0.4.0", "0.4", "0.4.0rc1",
// "0.4.0.post1", "0.4.0.dev2", "0.4.0+local"). Anything else cannot be read, and is none: a version damaged after
// numbers that read ("0.4..", "0.3.2..0") among it (the fifth re-check of the outside review of 0.2.1, of t3.1, r3.1
// and n3.3: it was read by its first numbers).
struct VersionRead {
    std::array<int, 3> numbers{};
    bool third = false;      // its third number is written
    bool preRelease = false; // a pre-release of those numbers: before them
};
std::optional<VersionRead> versionRead(const QString& version)
{
    static const QRegularExpression whole(
        u"\\A(\\d{1,4})\\.(\\d{1,4})(?:\\.(\\d{1,4}))?((?:a|b|rc)\\d{1,4})?(?:\\.post\\d{1,4})?(\\.dev\\d{1,4})?"
        u"(?:\\+[a-z0-9]{1,32}(?:\\.[a-z0-9]{1,32}){0,7})?\\z"_s);
    const QRegularExpressionMatch found = whole.match(version);
    if (!found.hasMatch()) {
        return std::nullopt;
    }
    return VersionRead{{found.captured(1).toInt(), found.captured(2).toInt(), found.captured(3).toInt()},
                       found.hasCaptured(3),
                       found.hasCaptured(4) || found.hasCaptured(5)};
}

// Whether a server's version, as its word of what it is says it, is one that names the machine at each tile: 0.4.0
// and later, a pre-release of 0.4.0 among them. `before`, where it is given, is whether it is not known to be one: a
// version before that, which reads no `target`, and does what it is asked to whatever machine is at the tile (the
// outside re-check of 0.2.1, n3.3), or one that cannot be read, taken as such (the fourth re-check of the outside
// review of 0.2.1, of t3.1: it was taken as a version that reads it; and the fifth, of a damaged one).
bool namesItsMachines(const QString& version, bool* before = nullptr)
{
    const std::optional<VersionRead> read = versionRead(version);
    const bool names = read && (read->numbers[0] > 0 || read->numbers[1] >= 4);
    if (before != nullptr) {
        *before = !names;
    }
    return names;
}

// Whether a server's version, as its word of what it is says it, is 0.4.0 or later: one that does what is to be done
// to a machine only to the machine the mark it is sent with names (an action's `target`, a change of media's `listed`),
// and nothing where the tile is at another by then. Its three numbers, as numbers; a pre-release of 0.4.0 is before
// it, as is one with two numbers, one that says none and one that cannot be read (the outside security review of
// 0.3.0, 8-F2). A pre-release of a later one is after it.
bool actsByItsMarks(const QString& version)
{
    const std::optional<VersionRead> read = versionRead(version);
    constexpr std::array<int, 3> first{0, 4, 0};
    return read && read->third && (read->numbers > first || (read->numbers == first && !read->preRelease));
}

// What is told of a call that is not sent since no qKVM answers there, with what was found instead.
base::Error notThere(const std::string& found)
{
    return {ServerClient::notSent, "qKVM is not there to be asked. Nothing was sent. (" + found + ")"};
}

// What a line's first answer, its server's word of what it is, comes to (ServerLines): whether what carries the
// session, a password or an action may go on that very line. What says that it is no qKVM, or one this program does
// not speak to, is contact lost, as where it is asked by itself (askHealth).
ServerLines::Judged judgedByItsWord(const base::Result<QByteArray>& answer)
{
    const base::Result<Health> health = answer ? healthFrom(answer.value()) : base::Result<Health>(answer.error());
    if (!health) {
        return {OwnLineReply::Unsent{notThere(health.error().message), true}, false};
    }
    if (!health.value().apis.contains(spokenApi)) {
        return {OwnLineReply::Unsent{speaksOtherVersions(health.value().apis), true}, false};
    }
    return {std::nullopt, actsByItsMarks(health.value().version)};
}

// Whether a machine's `target`, as a wall or a row of how the machines are gives it, names a machine: one in the shape
// a server makes it in. One in another shape (unknownMark) is no word that the server names its machines (the fifth
// re-check of the outside review of 0.2.1, v3.2: it lifted the refusals of a server put back before 0.4.0, for every
// tile).
bool namesAMachine(const QString& target)
{
    return !target.isEmpty() && target != QLatin1StringView(unknownMark);
}

// Whether Qt's word of how a reply ended is of the line itself (refused, closed on it, silent for too long, cut off,
// spoke wrongly) and not the number of what was answered (a refusal's: Qt gives that as an error too, from 201 on).
bool lineFailed(QNetworkReply::NetworkError error)
{
    return error != QNetworkReply::NoError &&
           (error < QNetworkReply::ContentAccessDenied || error == QNetworkReply::ProtocolFailure);
}

// Whether a machine's mark is one that nothing may be sent with: the wall gave it in another shape than a server makes
// it in (unknownMark; any other word that is no mark alike). Then `done` is told so, a turn later, and nothing goes:
// where the tile is at another machine by then, what was asked would reach it (the fresh review of the 0.4.0 manners,
// L5). An empty one is none, as from a server before 0.4.0.
template <typename Answer>
bool refusesTheMark(QObject* context, const QString& target, std::function<void(base::Result<Answer>)>& done)
{
    if (target.isEmpty() || isListedMark(target)) {
        return false;
    }
    QTimer::singleShot(0, context, [done = std::move(done)] { done(base::Error{unknownMark, unknownMarkSaid}); });
    return true;
}

} // namespace

ServerClient::ServerClient(QObject* parent) : QObject(parent)
{
    prepare(*m_network);
    connect(&RevokedCertificates::all(), &RevokedCertificates::another, this, &ServerClient::lookAtWhatWasLetIn);
    m_clock.start();
    m_historyReads.later.setSingleShot(true);
    connect(&m_historyReads.later, &QTimer::timeout, this, [this] { nextInTurn(m_historyReads); });
}

void ServerClient::prepare(QNetworkAccessManager& network)
{
    // Never somewhere else by itself: a server that answers "go there" is not followed.
    network.setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);
    // And straight to it, as the live line goes (M-D3): no proxy the application or Windows names
    // (WPAD, PAC), so none that could have Windows sign on to it with the user's account.
    network.setProxy(QNetworkProxy::NoProxy);
}

ServerClient::~ServerClient()
{
    // The lines made for one question each go off the interface thread as well, their questions with them here
    // (network_end.h); the client's own, m_network, goes so as a member.
    for (QNetworkAccessManager* line : findChildren<QNetworkAccessManager*>(Qt::FindDirectChildrenOnly)) {
        endOffThisThread(line);
    }
    // And those over plain HTTP, of a server named before as well: here, while all that their questions look at is
    // there.
    m_lines = nullptr;
    for (ServerLines* const lines : findChildren<ServerLines*>(Qt::FindDirectChildrenOnly)) {
        delete lines; // NOLINT(cppcoreguidelines-owning-memory): this client's child
    }
}

ServerLines& ServerClient::lines()
{
    if (m_lines == nullptr) {
        m_lines = new ServerLines(m_address, judgedByItsWord, this); // NOLINT(cppcoreguidelines-owning-memory): ours
    }
    return *m_lines;
}

const char* ServerClient::signerUnknownSentence(const QString& host)
{
    // (As of a device: kvm::bySignerSentence.)
    return kvm::nobodysName(host).isEmpty()
               ? "This qKVM's certificate was signed by a maker of certificates that Windows does not know. Have "
                 "Windows trust that maker, and this qKVM is let in by that."
               : "This qKVM's certificate was signed by a maker of certificates, so it cannot be trusted by itself: "
                 "Windows has to trust that maker, and the certificate has to have this IPv6 address in it. If it has "
                 "not, use the server's name as the address, or give the server a certificate with the address in it.";
}

QNetworkReply* ServerClient::asked(QNetworkRequest request)
{
    if (!isEncrypted()) {
        return lines().get(request);
    }
    if (!m_knownCertificate.isEmpty()) {
        return m_network->get(request);
    }
    QNetworkReply* const question = m_onWindowsWord.forTheNext(m_address, request).get(request);
    m_onWindowsWord.asked(question);
    // (It may have gone on a line that nobody looked at, or whose certificate was learnt to be revoked since.)
    connect(question, &QNetworkReply::metaDataChanged, this, [this, question] {
        if (!m_onWindowsWord.mayAnswer(m_address, question)) {
            question->setProperty("certificate", QByteArray(certificateRevoked));
            question->abort();
        }
    });
    return question;
}

QNetworkReply* ServerClient::sent(const QByteArray& method, const QNetworkRequest& request, const QByteArray& body,
                                  const std::shared_ptr<const void>& keeper)
{
    if (!isEncrypted()) {
        return lines().send(method, request, body);
    }
    return onALineOfItsOwn([&](QNetworkAccessManager& line) {
        QNetworkReply* const reply = method == "PUT"_ba ? line.put(request, body) : line.post(request, body);
        if (keeper != nullptr) {
            new KeptByItsLine(keeper, &line); // NOLINT(cppcoreguidelines-owning-memory): the line's child
        }
        return reply;
    });
}

QNetworkReply* ServerClient::sentFrom(QNetworkRequest request, QIODevice& file, qint64 size)
{
    if (!isEncrypted()) {
        return lines().sendFrom(request, file, size);
    }
    request.setHeader(QNetworkRequest::ContentLengthHeader, size);
    request.setAttribute(QNetworkRequest::DoNotBufferUploadDataAttribute, true);
    QNetworkReply* const reply =
        onALineOfItsOwn([&](QNetworkAccessManager& line) { return line.post(request, &file); });
    if (m_knownCertificate.isEmpty()) {
        m_uploads.removeIf([](const QPointer<QNetworkReply>& one) { return one == nullptr || one->isFinished(); });
        m_uploads.append(reply);
    }
    return reply;
}

QNetworkReply* ServerClient::onALineOfItsOwn(const std::function<QNetworkReply*(QNetworkAccessManager&)>& send)
{
    // (Its own, until its answer is over and the reply gone: with this client at the latest.)
    auto* line = new QNetworkAccessManager(this); // NOLINT(cppcoreguidelines-owning-memory): this client's child
    prepare(*line);
    QNetworkReply* reply = send(*line);
    // Ended a turn after the reply is gone, when it is no longer among the line's (Qt's end of a manager deletes the
    // replies it still has), and off the interface thread: its end waits up to five seconds for the thread it spoke
    // on, which Windows may hold (network_end.h).
    connect(
        reply, &QObject::destroyed, this,
        [line = QPointer<QNetworkAccessManager>(line)] {
            if (line != nullptr) {
                endOffThisThread(line);
            }
        },
        Qt::QueuedConnection);
    return reply;
}

void ServerClient::lookAtWhatWasLetIn()
{
    // Those on the client's own lines, which all only ask, and the uploads, each by what its own line showed: a server
    // whose certificate was renewed, and the one before it revoked, is not told of for it.
    QList<LinesOnWindowsWord::ToEnd> out = m_onWindowsWord.outOnARevokedOne();
    for (const QPointer<QNetworkReply>& upload : std::as_const(m_uploads)) {
        if (upload == nullptr) {
            continue;
        }
        const QSslCertificate shown = upload->sslConfiguration().peerCertificate();
        if (!shown.isNull() && RevokedCertificates::all().has(shown.digest(QCryptographicHash::Sha256))) {
            out.append({upload, true});
        }
    }
    if (m_onWindowsWord.haveARevokedOne()) {
        m_onWindowsWord.goOnNewLines();
    }
    // (A turn later: whoever is told may ask again there and then.)
    for (const auto& [reply, shown] : std::as_const(out)) {
        // (New lines end none of those that are out: network_end.h. Looked at all the same.)
        if (reply == nullptr) {
            continue;
        }
        QMetaObject::invokeMethod(
            reply.data(),
            [reply = reply.data(), shown = shown] {
                if (!reply->isFinished() && reply->error() == QNetworkReply::NoError) {
                    if (shown) {
                        reply->setProperty("certificate", QByteArray(certificateRevoked));
                    } else {
                        // (Asked anew by itself, as what is taken back where contact is lost: sendOut, and
                        // askWhatItIs. On a new line, where a server that has a new certificate answers, and one that
                        // has not is refused.)
                        reply->setProperty("takenBack", true);
                    }
                    reply->abort();
                }
            },
            Qt::QueuedConnection);
    }
}

void ServerClient::endItsLines()
{
    // (Those on lines given up on before among them: LinesOnWindowsWord.)
    QList<QPointer<QNetworkReply>> out = m_onWindowsWord.out();
    // From here on, a manager made anew, as the first was: whoever is told below and asks again asks on it. (And what
    // the lines before showed is nothing to whoever is asked from here on.)
    const auto old = std::make_shared<std::vector<OwnNetwork>>(m_onWindowsWord.leave());
    // A turn later, as the end of Qt's own thread under them had it: whoever is told may ask again there and then, and
    // is told only once whatever was being changed here is changed (another server named: its turn, its address). And
    // in turn with what Qt's thread has said of them by now: what it says later is said to a reply that is over.
    for (const OwnNetwork& network : *old) {
        for (QNetworkReply* reply : network->findChildren<QNetworkReply*>()) {
            out.append(reply);
        }
    }
    // And those over plain HTTP: what only asks is ended with Qt's, what sends something goes on, or is held back as it
    // would go (sendOut), and they go with the last of it.
    if (ServerLines* const left = std::exchange(m_lines, nullptr); left != nullptr) {
        for (OwnLineReply* const reply : left->leave()) {
            out.append(reply);
        }
    }
    QMetaObject::invokeMethod(
        this,
        [old, out] {
            for (const QPointer<QNetworkReply>& reply : out) {
                if (reply != nullptr && !reply->isFinished()) {
                    reply->abort();
                }
            }
            // (The old managers end as the last of these goes: here, or with the client.)
        },
        Qt::QueuedConnection);
}

base::Result<QUrl> ServerClient::addressFrom(const QString& typed)
{
    QString text = typed.trimmed();
    if (text.isEmpty()) {
        return base::Error{"invalid", "Type the address of your qKVM, for example 192.168.1.10:8787."};
    }
    if (!text.contains("://"_L1)) {
        text.prepend("http://"_L1);
    }
    QUrl url(text, QUrl::StrictMode);
    const QString scheme = url.scheme();
    if (!url.isValid() || url.host().isEmpty() || (scheme != "http"_L1 && scheme != "https"_L1)) {
        return base::Error{
            "invalid", "That is not the address of a qKVM. It looks like 192.168.1.10:8787 or https://qkvm.example."};
    }
    if (!url.userInfo().isEmpty()) {
        return base::Error{
            "invalid",
            "An address with a name or a password in it is not taken: they are typed where they are asked for."};
    }
    if (!url.path().isEmpty() && url.path() != "/"_L1) {
        return base::Error{"invalid",
                           "Server URL path prefixes are not supported. Use the qKVM server's root address."};
    }
    // A display-link fragment is read separately; never turn a prefixed URL into another server.
    url.setPath(u"/"_s);
    url.setQuery(QString());
    url.setFragment(QString());
    return url;
}

base::Result<void> ServerClient::setAddress(const QString& typed)
{
    const base::Result<QUrl> url = addressFrom(typed);
    if (!url) {
        return url.error();
    }
    if (refusedForItsTls(m_windowsOwnTls, url.value())) {
        // Whoever would judge its certificate is not Windows: it is not named, and so nothing
        // of a call ever goes to it, the session and a password least of all.
        return damagedTls();
    }
    if (url.value() != m_address) {
        // Another server: what the last one's session was is nothing to it.
        letGoOfTheSession();
        // Nor is the last one's certificate this one's; and no line to the last one is used again.
        m_knownCertificate.clear();
        m_shownCertificate.clear();
        m_shownChainNotSent = false;
        endItsLines();
        // Nor is what was known of contact with the last one, or asked of it. The calls that
        // waited to hear what answers there are not sent, and are told so a turn later.
        m_unsure = false;
        m_askingWhatAnswers = false;
        m_linkWaitSaidMs = 0;
        // Nor is how long the last one asked to be left alone.
        m_signInHeldUntilMs = 0;
        m_liveHeldUntilMs = 0;
        m_liveHeld = {};
        // Nor whether it names its machines, nor when it last said what it is.
        m_namesHere = false;
        m_saysBeforeNaming = false;
        m_versionUnread = false;
        m_versionDoubted = false;
        m_saysItActs = false;
        m_namedAsOf = m_wallsAsked;
        m_versionHeardAtMs.reset();
        // Nor which machine its tiles were at. (And what its lines show of their certificates is shown to nobody from
        // here on: letGoOfTheSession, above, and watchCertificate.)
        m_tileIs.clear();
        ++m_serverTurn;
        forgetTheTurns(m_historyReads);
        const auto waiting = std::exchange(m_waiting, {});
        for (const auto& told : waiting) {
            QTimer::singleShot(0, this, [told] { told(base::Error{notSent, anotherNamedSaid}); });
        }
    }
    m_address = url.value();
    return {};
}

QString ServerClient::asTyped(const QUrl& address)
{
    return address.scheme() == "https"_L1 ? address.toString(QUrl::RemovePath) : address.authority();
}

void ServerClient::setSession(const QByteArray& session)
{
    if (m_address.isEmpty()) {
        return;
    }
    // A visit of its own, with a session kept or none, the same as it was too: an answer to an attempt before it is
    // nothing to it (the fifth re-check of the outside review of 0.2.1, v3.5 and of u3.3; and the sixth, of v3.5, v3.6
    // and u3.3: with none kept, nothing changed, and a display link's late yes gave that visit its session, or its late
    // refusal took contact from it).
    ++m_sessionsHad;
    ++m_visits;
    // What was kept comes from outside the program: what is not of the shape of one is not taken, and the session there
    // (of a sign-in earlier while the program runs) goes on.
    if (isSession(session)) {
        m_session = session;
    }
}

void ServerClient::letGoOfTheSession()
{
    m_session.clear();
    ++m_sessionTurn;
    ++m_sessionsHad;
    ++m_visits;
}

void ServerClient::endTheVisit()
{
    // (A display link's yes that came between the leaving and the return gave the next visit its session where nothing
    // was kept: the seventh re-check of the outside review of 0.2.1, v3.5.)
    ++m_sessionsHad;
    ++m_visits;
}

bool ServerClient::leftSince(quint64 had) const
{
    return had != m_sessionsHad;
}

void ServerClient::takeSession(const QByteArray& given, quint64 had)
{
    // (Of an attempt that was left: nothing to the session of the one after it, the fifth re-check of the outside
    // review of 0.2.1, v3.5. What a server hands out comes from outside the program as well: only the server's, read
    // once, comes here, sessionGiven.)
    if (leftSince(had) || given.isEmpty()) {
        return;
    }
    ++m_sessionsHad;
    m_session = given;
}

QNetworkRequest ServerClient::marked(QNetworkRequest request, quint64 had)
{
    request.setAttribute(attemptMark, QVariant::fromValue(had));
    return request;
}

QNetworkRequest ServerClient::request(const QString& path, int limitMs, bool withSession) const
{
    QNetworkRequest request(m_address.resolved(QUrl(path)));
    request.setTransferTimeout(limitMs);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    // The server's guard against other sites' pages: a call that changes something has to carry it,
    // and the others may.
    request.setRawHeader("X-QKVM"_ba, "1"_ba);
    request.setRawHeader("Accept"_ba, "application/json, image/jpeg"_ba);
    // The session is carried by hand. Qt's store of cookies is never written, and so has nothing
    // to add to a question.
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    if (withSession && !m_session.isEmpty()) {
        request.setRawHeader("Cookie"_ba, QByteArray(sessionCookie) + '=' + m_session);
    }
    // Nor does Qt sign on to anything by itself. Asked to in some ways (NTLM, Negotiate), it would
    // answer with the account of whoever is signed in to Windows, and send the question again, the
    // session with it: a server, or whatever answers in its place, is not handed that.
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    // One way of speaking, the plain one, as the KVM's driver has it: that a question has gone out
    // is told for it (sendOut), and on that hangs what is given up where contact is lost, and
    // whether something may have been done. Behind something that offers the other way, a
    // question that had left would count as not left until its answer began. (Set, and not shown
    // by a test: the tests' server speaks no other way.)
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    // A line the server kept is let go of here once it has been idle idleLineSeconds (b11): a server closes a line it
    // keeps idle after a while of its own (qKVM's web server after five seconds, a proxy before it maybe sooner), and a
    // question written on it just as it closes never reaches it. Told as "could not be reached", and for an action
    // as something that may have been done, though nothing arrived; and nothing is sent twice to find out.
    request.setAttribute(QNetworkRequest::ConnectionCacheExpiryTimeoutSecondsAttribute, idleLineSeconds);
    if (isEncrypted() && !m_knownCertificate.isEmpty()) {
        // Known by its certificate alone: Windows vouches for nobody here and objects to every
        // certificate, the server's own included, so that the look in watchCertificate is made for
        // every line that is made, also for one that comes up when no question is waiting for it.
        QSslConfiguration line = QSslConfiguration::defaultConfiguration();
        line.setCaCertificates({});
        request.setSslConfiguration(line);
    } else if (const QString nobodys = kvm::nobodysName(m_address.host()); isEncrypted() && !nobodys.isEmpty()) {
        // By Windows' word at an IPv6 address: whether it is made out to that is looked at in watchCertificate, for
        // every line as well.
        request.setPeerVerifyName(nobodys);
    }
    return request;
}

void ServerClient::setKnownCertificate(const QByteArray& sha256)
{
    if (sha256 != m_knownCertificate) {
        m_knownCertificate = sha256;
        // A line that was opened under the old rule is not used under the new one.
        endItsLines();
    }
}

QString ServerClient::written(const QByteArray& sha256)
{
    return QString::fromLatin1(sha256.toHex(':')).toUpper();
}

void ServerClient::watchCertificate(QNetworkReply* reply)
{
    const auto shownBy = [](const QNetworkReply* from) {
        const QSslCertificate shown = from->sslConfiguration().peerCertificate();
        return shown.isNull() ? QByteArray() : shown.digest(QCryptographicHash::Sha256);
    };
    // Windows does not trust what the server showed. Where the server is known by a certificate,
    // that says nothing: Windows was given nobody to vouch for anybody (request), and objects to
    // every certificate there. Where it is known by none, that is the end of it.
    // (Of the server named and the visit under way when it was asked. Another server named since: the line is ended
    // before anything goes on it, and is not let through under that one's certificate, a password typed for this one
    // among it (the seventh re-check of the outside review of 0.2.1, x3.1). Another visit since: what it shows is
    // shown to nobody, nor is it what a yes would keep (x3.2).)
    const auto current = [this, turn = m_serverTurn](QNetworkReply* of) {
        if (turn != m_serverTurn) {
            of->abort();
            return false;
        }
        return true;
    };
    const auto ofThisVisit = [this, visit = m_visits] { return visit == m_visits; };
    const auto objectedTo = [this, reply, shownBy, current, ofThisVisit](const QList<QSslError>& errors) {
        if (!current(reply)) {
            return;
        }
        // Decided here, by the certificate: what Qt is told to pass over holds for every line to
        // this server from now on, the ones that come up with no question waiting among them, and
        // those are looked at by nobody later. So it is told that only where the server showed the
        // certificate it is known by, and only where every one of Windows' objections names that
        // certificate itself. Each objection names a certificate: for one that nobody signed but
        // its own maker, that one; for one that somebody else signed, the signer's. Passing over
        // an objection to a signer would pass it over for every other certificate of that
        // signer's that is good for the same name, on a line that no question waits for (tried).
        // So a certificate that somebody else signed is not one a server is known by here: it is
        // let in where Windows trusts its signer, and by that.
        const QSslCertificate certificate = reply->sslConfiguration().peerCertificate();
        const QByteArray shown = shownBy(reply);
        const bool isTheOne = !m_knownCertificate.isEmpty() && shown == m_knownCertificate;
        const bool allNameIt = std::ranges::all_of(
            errors, [&certificate](const QSslError& objection) { return objection.certificate() == certificate; });
        if (isTheOne && allNameIt) {
            reply->ignoreSslErrors(errors);
            return;
        }
        // (Known by Windows' word, by kvm::objectedTo's rule: at an IPv6 address it may be made out to that; and where
        // the chain as sent stops short, that is told with its own words.)
        const kvm::Objected byWord = kvm::objectedTo(certificate, errors, false, {}, m_address.host());
        if (m_knownCertificate.isEmpty() && byWord == kvm::Objected::PassedOver) {
            reply->ignoreSslErrors(errors);
            return;
        }
        const bool chainNotSent = m_knownCertificate.isEmpty() && byWord == kvm::Objected::ChainNotSent;
        if (ofThisVisit()) {
            m_shownCertificate = shown;
            m_shownChainNotSent = chainNotSent;
        }
        reply->setProperty("chainNotSent", chainNotSent);
        if (isTheOne) {
            reply->setProperty("certificate", QByteArray(certificateSignerUnknown));
        } else {
            reply->setProperty("certificate",
                               QByteArray(m_knownCertificate.isEmpty() ? certificateUnknown : certificateChanged));
        }
    };
    connect(reply, &QNetworkReply::sslErrors, this, objectedTo);
    // The two have agreed on how to speak, and nothing has been sent yet: the second look. A server
    // that is known by a certificate has to have shown exactly that one, whoever else vouches for
    // the one it showed.
    connect(reply, &QNetworkReply::encrypted, this, [this, reply, shownBy, current, ofThisVisit] {
        if (!current(reply)) {
            return;
        }
        // (Held to the one it showed before, whoever vouches for this one; of a server known by its certificate, the
        // look below says so. Nobody is asked whether to trust it: Windows does.)
        const QByteArray held = reply->request().attribute(certificateMark).toByteArray();
        if (m_knownCertificate.isEmpty()) {
            if (!held.isEmpty() && shownBy(reply) != held) {
                reply->setProperty("certificate", QByteArray(anotherCertificate));
                reply->abort();
                return;
            }
            // One that Windows trusts for its name: let in, but where its maker is known to have revoked it. (Whether
            // one did is asked beside the lines, and none waits for it.) Nobody is asked to say yes to it.
            if (!m_onWindowsWord.letIn(m_address, reply)) {
                reply->setProperty("certificate", QByteArray(certificateRevoked));
                reply->abort();
            }
            return;
        }
        const QByteArray sha256 = shownBy(reply);
        if (sha256 != m_knownCertificate) {
            if (ofThisVisit()) {
                m_shownCertificate = sha256;
                m_shownChainNotSent = false;
            }
            reply->setProperty("certificate", QByteArray(certificateChanged));
            reply->abort();
        }
    });
}

void ServerClient::sendOut(const std::function<QNetworkReply*()>& send, qsizetype largest, bool signInCall, Answer done,
                           int takenBack, bool unnamed, bool does, Aim aimed, bool bound, const QString& tile)
{
    // What acts on a machine goes only to a server whose word of what it is, asked after it (ask), says 0.4.0 or
    // later, and only where it names its machine: refused here otherwise, a turn later, with nothing sent (the outside
    // security review of 0.3.0, 8-F2).
    if (does) {
        if (std::optional<base::Error> refused = refusedToAct(unnamed)) {
            QTimer::singleShot(0, this, [done = std::move(done), why = std::move(*refused)] { done(why, nullptr); });
            return;
        }
    }
    QNetworkReply* made = send();
    if (made == nullptr) {
        // (Held back by whoever made it as it was to go: an upload stopped while it waited for contact, or a live pass
        // held by a refusal that came while it waited, askLive. Told so a turn later, as a call that is not sent is;
        // nothing went.)
        QTimer::singleShot(0, this, [done = std::move(done)] {
            done(base::Error{uploadStopped, "The upload was stopped before all of it had gone."}, nullptr);
        });
        return;
    }
    // Over plain HTTP it waits for a line on which a qKVM has said that it is one, which may take as long as a call
    // may: what is looked at here and in ask is looked at once more right before a byte of it goes, and with it what
    // that very line's server said (8-F2). Held back then, it is told so (finish), and nothing went.
    if (auto* const own = qobject_cast<OwnLineReply*>(made);
        own != nullptr && !own->request().attribute(leavingMark).toBool()) {
        lines().askFirst(own,
                         [this, does, bound, tile, seen = m_tileIs.value(tile), of = m_serverTurn, turn = m_sessionTurn,
                          had = m_sessionsHad,
                          stopped = m_actsStopped](bool acts) -> std::optional<OwnLineReply::Unsent> {
                             if (of != m_serverTurn) {
                                 return OwnLineReply::Unsent{base::Error{notSent, anotherNamedSaid}};
                             }
                             if (turn != m_sessionTurn) {
                                 return OwnLineReply::Unsent{base::Error{notSent, signedOutSaid}};
                             }
                             if ((does || bound) && (leftSince(had) || stopped != m_actsStopped)) {
                                 return OwnLineReply::Unsent{base::Error{notSent, changedSaid}};
                             }
                             if (!seen.picture.isEmpty() && m_tileIs.value(tile) != seen) {
                                 return OwnLineReply::Unsent{base::Error{notWhereItWas, notWhereItWasSaid}};
                             }
                             if (does && !acts) {
                                 return OwnLineReply::Unsent{toAnOlderServer()};
                             }
                             return std::nullopt;
                         });
    }
    // (Its bound first of all: boundAtOnce.)
    QNetworkReply* reply = boundAtOnce(made, largest);
    // (Those that are over are forgotten here, and not when each goes: the last of them go
    // with this object, when the list is no longer there to be written to.)
    m_out.removeIf([](const QPointer<QNetworkReply>& was) { return was == nullptr || was->isFinished(); });
    m_out.append(reply);
    const auto wentOut = [reply] { reply->setProperty("wentOut", true); };
    connect(reply, &QNetworkReply::requestSent, reply, wentOut);
    connect(reply, &QNetworkReply::metaDataChanged, reply, wentOut);
    // (And its answer has begun: Qt sends nothing again by itself from then on.)
    connect(reply, &QNetworkReply::metaDataChanged, reply, [reply] { reply->setProperty("answerBegun", true); });
    if (reply->operation() != QNetworkAccessManager::GetOperation) {
        finish(reply, largest, signInCall, std::move(done));
        return;
    }
    // A question that only asks, and that was taken back before it left this PC because contact
    // was lost (lostContact), is not over for whoever asked: it is asked anew, which puts it
    // behind the question for what answers there now, and it goes out where that is a QKVM.
    // (So is one whose line nobody had looked at as the certificate before was learnt to be
    // revoked: lookAtWhatWasLetIn. Contact was not lost then, and it goes out at once.)
    // Whoever asked is told then, as of any call that was held back. Not where another server
    // was named meanwhile, or whoever was signed in was signed out (`send` makes the question
    // for the server and with the session there are when it is called); not where the question
    // had been stopped for the server's certificate, which is told as that; and not for ever:
    // then it is told as given up.
    finish(reply, largest, signInCall,
           [this, send, largest, signInCall, takenBack, unnamed, does, aimed, bound, tile, of = m_serverTurn,
            turn = m_sessionTurn, done = std::move(done)](const base::Result<QByteArray>& answer, QNetworkReply* from) {
               const bool again = from != nullptr && from->property("takenBack").toBool() &&
                                  from->property("certificate").toByteArray().isEmpty();
               if (again && takenBack < mostTakenBack && of == m_serverTurn && turn == m_sessionTurn) {
                   // (Held to what it names as it was the first time: the second re-check of the outside review of
                   // 0.2.1, r3.1.)
                   ask(send, largest, signInCall, done, takenBack + 1, unnamed, does, aimed, bound, tile);
                   return;
               }
               done(answer, from);
           });
}

void ServerClient::lostContact(quint64 of)
{
    if (of != m_serverTurn) {
        return;
    }
    // (Counted also where contact was lost already: a word of a QKVM's asked before this brings nothing back, the
    // fifth re-check of the outside review of 0.2.1, v3.1, where a word that found something else there, asked after
    // the QKVM's and answered before it, counted for nothing, and the QKVM's let go what waited.)
    ++m_lost;
    // (Nor does any line that is open to it now carry another question.)
    if (m_lines != nullptr) {
        m_lines->letGoOfWhatIsKept();
    }
    if (std::exchange(m_unsure, true)) {
        return;
    }
    // What has left, and is answered already, or is a POST (which Qt never sends twice), stays out:
    // its session went with it, giving it up would take nothing back, and it would end what a QKVM
    // is answering, an action that takes its time among it. What has left and is not answered yet,
    // and is of what Qt sends again by itself where its line falls (a GET, a PUT), is taken back
    // as what has not left is (below): Qt would send it once more, on a line it makes to the
    // address by then, which Windows goes on trying to make for seconds, and that line may reach
    // whatever begins to listen there meanwhile (seen: a picture, session and all). A question
    // that only asks is asked anew, and whoever asked it hears nothing of that; the wall's own
    // question for how the machines are among them.
    // What has NOT left this PC yet is taken back, whatever it is: Windows goes on
    // trying to reach a place for seconds on behalf of a question, and Qt keeps what it has no
    // line for, and either would hand it, session and all, to whatever answers at the address
    // by then. What does something (a POST, a PUT) is given up with that: it does not follow a
    // server that was replaced with a password or an action. A question that only asks is asked
    // anew behind the question for what answers there now (sendOut), so that the wall's own look
    // is not lost for it. (For a while only what does something was taken back, and a look or a
    // picture that waited for a line went to a program that had taken the server's place.)
    // A turn later: giving one up tells whoever asked there and then, and this is called from
    // inside the answer to somebody else. Nothing more that carries the session is handed to Qt
    // meanwhile (ask). What Qt gets a line for before the taking back has reached it, it sends:
    // within that turn, and for as long after it as the word takes to reach Qt's own thread,
    // where its questions wait. That much is not closed, nor is the moment between a question's
    // leaving and Qt's word of it.
    QMetaObject::invokeMethod(this, [out = m_out] { takeBack(out); }, Qt::QueuedConnection);
}

void ServerClient::ask(std::function<QNetworkReply*()> send, qsizetype largest, bool signInCall, Answer done,
                       int takenBack, bool unnamed, bool does, Aim aimed, bool bound, const QString& tile,
                       std::optional<quint64> askedAfter)
{
    // Of a machine, and naming none, to a server that names the machine at each tile: a server 0.4.0 takes it as an
    // older program's, and gives what is of whatever machine is at the tile by then (the outside review of 0.2.1, 3.1).
    // Not sent; told a turn later. So too what names it by a `target` where the server last said a version before
    // 0.4.0, which reads none: also where contact came back by another call before this one was made, which then had
    // nothing to wait for (the fourth re-check of the outside review of 0.2.1, of t3.1, r3.1 and n3.3: it went, and
    // reached whatever machine of that name was at the tile).
    // (Not where it is refused by what the server last said of its version, and that word is older than one look of
    // the wall: a server put to 0.3.2 or 0.4.0 in place since says so in nothing the wall hears, and is asked anew,
    // below; the fifth re-check of the outside review of 0.2.1, v3.7, where such a call stayed refused until contact
    // was lost and found again.)
    // (What acts on a machine is not refused here, but held to the server's word asked after it, and refused or let go
    // as it leaves, sendOut: the outside security review of 0.3.0, 8-F2.)
    const bool byItsVersion =
        (aimed == Aim::byTarget && m_saysBeforeNaming) || (unnamed && m_versionUnread && !m_namesHere);
    if (!does && notForWhatAnswers(unnamed, aimed) && !(byItsVersion && versionWordIsOld())) {
        QTimer::singleShot(0, this,
                           [done = std::move(done)] { done(base::Error{notWhereItWas, notWhereItWasSaid}, nullptr); });
        return;
    }
    // Something done to a machine that names none goes nowhere (sendOut); where what the server last said of what it is
    // may be out of date (older than one look of the wall: a server put to 0.4.0 in place since says so in nothing the
    // wall heard yet), that is asked anew first, as after contact was lost, below, and the refusal says what answers
    // now (the review of the 0.2.1 round, of the limit of 3.1). So is what was refused by that word, above (v3.7).
    // So is what names its machine, whatever that word says (a server put back in place before 0.4.0, with
    // nothing failing meanwhile, says so in nothing the wall hears either: the sixth re-check of the outside review of
    // 0.2.1, of t3.1, r3.1 and n3.3, where such a call went by the word of before).
    // And what names its machine and does something to it, or asks a pass of it, waits for a word asked after it,
    // however fresh the last one: a server put back a moment before says so in nothing the wall hears (the seventh
    // re-check of the outside review of 0.2.1, t3.1, r3.1 and n3.3, where such a call went in the time a word was
    // fresh). What is left is the moment between that answer and this call reaching the server. (A pass with none
    // heard: nothing to hold it to, as for a word that is old, versionWordIsOld.) What acts on a machine and names it
    // waits for a word asked after it also where none was heard yet: it goes only where that word says 0.4.0 or later
    // (sendOut; the outside security review of 0.3.0, 8-F2).
    const bool wordAfterIt = aimed != Aim::none && (does || (bound && m_versionHeardAtMs));
    // (A pass of a machine that names none, a live view's or a console's, as something done to it: the outside review
    // of 0.3.0, part B, z3.1, where such a pass went at once after a word that was old.)
    const bool askItsVersion =
        wordAfterIt || (((unnamed && (does || bound)) || aimed != Aim::none || byItsVersion) && versionWordIsOld());
    if (!m_unsure && !askItsVersion) {
        sendOut(send, largest, signInCall, std::move(done), takenBack, unnamed, does, aimed, bound, tile);
        return;
    }
    // Contact was lost (or its version is asked anew, above): not sent before what answers there now has said that it
    // is a QKVM this program speaks to. Nor after that, where the session it was to carry was let go of
    // meanwhile; nor where it names no machine and what answers now names them (a server put to 0.4.0 meanwhile says
    // so in its word of what it is, askHealth).
    m_waiting.append([this, send = std::move(send), largest, signInCall, done = std::move(done), takenBack, unnamed,
                      does, aimed, bound, tile, wordAfterIt, after = askedAfter.value_or(m_wordsAsked),
                      seen = m_tileIs.value(tile), turn = m_sessionTurn, had = m_sessionsHad,
                      stopped = m_actsStopped](const std::optional<base::Error>& why) {
        // (Where the wall names another machine at its tile by now, or none: what was seen there is not what it would
        // reach, below; the seventh re-check of the outside review of 0.2.1, x3.3.)
        const bool elsewhere = !seen.picture.isEmpty() && m_tileIs.value(tile) != seen;
        if (why) {
            done(*why, nullptr);
        } else if (turn != m_sessionTurn) {
            done(base::Error{notSent, signedOutSaid}, nullptr);
        } else if ((does || bound) && (leftSince(had) || stopped != m_actsStopped)) {
            // (Something done to a machine goes with the session it was asked with, and while it may be done: not where
            // the session was set, taken or let go of since (a visit as another account), nor where what waits to act
            // was stopped (the program locked, the wall left); the sixth re-check of the outside review of 0.2.1,
            // w3.2. So too a pass, a wall's order, a file of the wall: the seventh re-check, x3.6 to x3.8.)
            done(base::Error{notSent, changedSaid}, nullptr);
        } else if (!elsewhere && ((wordAfterIt && (does ? m_actsAsOf : m_versionAsOf) <= after) ||
                                  (aimed != Aim::none && m_versionDoubted))) {
            // (A word asked before it, an asking under way as it was made: the one asked after it is waited for, t3.1.
            // Its tile is held to where it was from here, as it is now. Any word asked after it lets it go, the next
            // asking's as well as one asked for another call that waited: y3.2. And a word that came after a wall that
            // named no machine, and was asked before that wall, says nothing of what answers since: of r3.1.)
            ask(send, largest, signInCall, done, takenBack, unnamed, does, aimed, bound, tile, after);
        } else if (elsewhere || (!does && notForWhatAnswers(unnamed, aimed))) {
            // (Its tile elsewhere, above. Or it reads of the machine by its `target`, and what answers now says it is a
            // server before 0.4.0, put back in place meanwhile, which reads none, and would give what is of whatever
            // machine is at the tile; the outside re-check of 0.2.1, n3.3, and the third, t3.1. What acts on a machine
            // is held to that word as it leaves, sendOut.)
            done(base::Error{notWhereItWas, notWhereItWasSaid}, nullptr);
        } else {
            sendOut(send, largest, signInCall, done, takenBack, unnamed, does, aimed, bound, tile);
        }
    });
    if (!m_askingWhatAnswers) {
        askWhatAnswersNow();
    }
}

bool ServerClient::notForWhatAnswers(bool unnamed, Aim aimed) const
{
    return (unnamed && (m_namesHere || m_versionUnread)) || (aimed == Aim::byTarget && m_saysBeforeNaming);
}

std::optional<base::Error> ServerClient::refusedToAct(bool unnamed) const
{
    if (!m_saysItActs) {
        return toAnOlderServer();
    }
    // (A server 0.4.0 takes what names no machine as an older program's, and does it to whatever machine is at the
    // tile: the outside review of 0.2.1, 3.1. Its wall names each machine, and is asked for again.)
    if (unnamed) {
        return base::Error{notWhereItWas, notWhereItWasSaid};
    }
    return std::nullopt;
}

bool ServerClient::versionWordIsOld() const
{
    // (None heard: nothing to hold an action to. Whoever keeps a wall asks it before anything else, ServerSource.)
    return m_versionHeardAtMs && (m_versionDoubted || m_clock.elapsed() - *m_versionHeardAtMs > m_versionWordMs);
}

void ServerClient::askWhatAnswersNow()
{
    m_askingWhatAnswers = true;
    askHealth([this, of = m_serverTurn](const base::Result<Health>& health) {
        if (of != m_serverTurn) {
            return; // another server was named meanwhile: who waited was told there
        }
        m_askingWhatAnswers = false;
        std::optional<base::Error> why;
        if (!health) {
            // A certificate that is not the server's is told as that: whoever keeps a wall asks
            // about it. So is a QKVM that speaks another version of its API: it is there, and
            // will not be this program's however long it is asked, which whoever keeps a wall
            // says where a server is named. Anything else is "not sent", with what was found.
            const std::string& code = health.error().code;
            const bool toldAsItIs = code == certificateUnknown || code == certificateChanged ||
                                    code == certificateSignerUnknown || code == certificateRevoked ||
                                    code == otherVersion;
            why = toldAsItIs ? health.error() : notThere(health.error().message);
        } else if (m_unsure) {
            // A QKVM answered, to a question that somebody else's answer has overtaken: contact
            // was there again by that one, and was lost once more since this was asked. Asked
            // anew, for the calls that wait.
            askWhatAnswersNow();
            return;
        }
        // (Whoever is told may ask again there and then: that one waits for the next asking.)
        const QPointer<ServerClient> self(this);
        const auto waiting = std::exchange(m_waiting, {});
        for (const auto& told : waiting) {
            if (self == nullptr) {
                return;
            }
            told(why);
        }
    });
}

void ServerClient::finish(QNetworkReply* reply, qsizetype largest, bool signInCall, Answer done)
{
    // (Its bound, a byte over `largest`, it was told the moment it was made: boundAtOnce.)
    watchCertificate(reply);
    // An answer that says it is too large, or that turns out to be, is cut off: nothing of it is kept.
    connect(reply, &QNetworkReply::metaDataChanged, reply, [reply, largest] {
        const QVariant length = reply->header(QNetworkRequest::ContentLengthHeader);
        if (length.isValid() && length.toLongLong() > largest) {
            reply->setProperty("tooLarge", true);
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::readyRead, reply, [reply, largest] {
        if (reply->bytesAvailable() > largest) {
            reply->setProperty("tooLarge", true);
            reply->abort();
        }
    });
    // Nor may an answer take as long as it likes, a byte at a time. The limit a question is sent
    // with (request()) is on how long nothing comes, and what dribbles never reaches it: whoever
    // waits for the answer would wait for hours. So the whole of a call has a limit too, twice
    // as long as it may be silent for, and every call alike. What keeps that time goes with its
    // answer: a child of the reply, it ends with the reply. (A timer that only fires once lives
    // out its whole time whether or not anybody waits for it: thirty seconds for every picture
    // of a wall.) So does whoever is to hear the answer (`done`): both are the reply's, and end
    // on its thread, never with what listens to the reply below, which Qt may let go of on its
    // own network thread (kept_with.h; that timer ended there once, and with it the program).
    auto* whole = new QTimer(reply); // NOLINT(cppcoreguidelines-owning-memory): the reply's
    whole->setSingleShot(true);
    ++*m_limits;
    connect(whole, &QObject::destroyed, whole, [alive = m_limits] { --*alive; });
    connect(whole, &QTimer::timeout, reply, [reply] {
        if (!reply->isFinished()) {
            reply->setProperty("gaveUp", true);
            reply->abort();
        }
    });
    // (An upload names its own: it may take hours, and is given as long as it moves: uploadMedia.)
    const QVariant wholeMs = reply->property("wholeWithinMs");
    whole->start(wholeMs.isValid() ? wholeMs.toInt() : wholeWithinTimes * reply->request().transferTimeout());
    // Once: as Qt says the reply is over, or a turn of the loop from now where it is over already. An upload stopped
    // while it waited for contact is ended by a call queued to its reply as it is made, which the call that starts it
    // delivers along (boundAtOnce), before anybody here listens: told so, it was never answered, and its reply and
    // file were kept (the outside re-check of 0.2.1, n3.6).
    const auto over = [this, reply, whole, signInCall, of = m_serverTurn, hears = &keptWith(*reply, std::move(done)),
                       told = std::make_shared<bool>(false)] {
        if (std::exchange(*told, true)) {
            return;
        }
        // (An attempt's answer, a sign-in's, a display link's or a session question's, where another began since, or
        // the session was set or let go of: whatever it says of who answers was of the attempt that was left, and loses
        // no contact for the newer one; the fifth re-check of the outside review of 0.2.1, of u3.3, where a late
        // gateway's page of a display link did.)
        // (Nor a word of what answers, where the visit it was asked in has ended since: askHealth, the outside review
        // of 0.3.0, part B, z3.4.)
        const QVariant attempt = reply->request().attribute(attemptMark);
        const QVariant visit = reply->request().attribute(visitMark);
        const auto lose = [this, of,
                           left = (attempt.isValid() && leftSince(attempt.toULongLong())) ||
                                  (visit.isValid() && visit.toULongLong() != m_visits)] {
            if (!left) {
                lostContact(of);
            }
        };
        whole->stop();
        reply->deleteLater();
        // (A copy: whoever hears it may end the reply, and what it keeps with it, there and then.)
        const Answer done = *hears;
        if (const auto* const own = qobject_cast<const OwnLineReply*>(reply); own != nullptr && own->unsent()) {
            // Held back as it was to go (sendOut), or what answers on its line is no qKVM to send it to
            // (judgedByItsWord): nothing went, and it is told as any call that is not sent.
            const OwnLineReply::Unsent unsent = *own->unsent();
            if (unsent.contactLost) {
                lose();
            }
            done(unsent.why, nullptr);
            return;
        }
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool saidYes = status >= 200 && status < 300;
        // A picture of a machine's screen may be larger than is taken, and the server fetches
        // it from the machine while it is asked: an answer to that question that is too large
        // or too slow says nothing of who answers. That picture fails, and nothing else.
        const bool aPicture = reply->request().attribute(pictureMark).toBool();
        // Nothing came for as long as nothing may: the limit the question was sent with, which
        // Qt keeps and tells so (seen). It tells a line that did not come up in time the
        // same way; of that one the question never went.
        const bool nothingCameInTime = reply->error() == QNetworkReply::TimeoutError;
        if (const QByteArray certificate = reply->property("certificate").toByteArray(); !certificate.isEmpty()) {
            // (No matter of contact: nothing was sent, and whoever keeps the wall asks about
            // the certificate.)
            const char* sentence = "This qKVM shows a certificate that Windows does not know.";
            if (certificate == certificateChanged) {
                sentence = "This qKVM shows another certificate than the one it is known by.";
            } else if (certificate == anotherCertificate) {
                sentence = "This qKVM shows another certificate than when this sign-in was begun. Begin again.";
            } else if (certificate == certificateRevoked) {
                sentence = revokedSentence;
            } else if (certificate == certificateUnknown && reply->property("chainNotSent").toBool()) {
                sentence = chainNotSentSentence;
            } else if (certificate == certificateSignerUnknown) {
                sentence = signerUnknownSentence(m_address.host());
            }
            done(base::Error{certificate.toStdString(), sentence}, reply);
        } else if (reply->property("stopped").toBool()) {
            // Stopped by whoever began it (an upload): nothing of who answers, and nothing to wait for.
            done(base::Error{uploadStopped, "The upload was stopped before all of it had gone."}, reply);
        } else if (reply->property("tooLarge").toBool()) {
            // Cut off, and read by nobody: not the server's own words, whatever they were
            // (noted for whoever asked something to be done: act).
            reply->setProperty("notTheServers", true);
            // Of who answers: nothing, where it is a picture that was begun with a yes. Any
            // other answer of a QKVM's has a shape, and none of them is that large: said by
            // something else.
            if (!aPicture || !saidYes) {
                lose();
            }
            done(base::Error{"too_large", "The server's answer is larger than this program takes."}, reply);
        } else if (reply->property("gaveUp").toBool()) {
            // Whatever had come of it by then is no answer: not a part of one either. Of who
            // answers: no QKVM takes twice a call's time over an answer, a byte now and then.
            // Unless it is a picture, which only is too slow; not a refusal of one, which is a few words, whole at
            // once (the second re-check of the outside review of 0.2.1, r3.5).
            if (!aPicture || (status != 0 && !saidYes)) {
                lose();
            }
            done(base::Error{unreachable, "qKVM did not answer in time."}, reply);
        } else if (reply->property("lostMeanwhile").toBool() || reply->property("takenBack").toBool()) {
            // Given up here (lostContact). Told as a server that did not answer, and not as
            // something that was never sent: Qt's word that a question went comes a moment
            // after it went. (A question that only asks is asked anew by who sent it out,
            // sendOut, and whoever asked it hears this only where that is not done.)
            done(base::Error{unreachable, "qKVM did not answer: contact with it was lost meanwhile."}, reply);
        } else if (status == 0 && aPicture && nothingCameInTime && reply->property("wentOut").toBool()) {
            // The question for a picture left, on a line that stood, and nothing came in a
            // picture's time: the server is still fetching it. Too slow, and no more.
            done(base::Error{unreachable, "qKVM did not answer in time."}, reply);
        } else if (status == 0) {
            // No answer at all: refused, no route, the line fell, nothing came in time, a
            // certificate that is not trusted. Of who answers: nobody may, or anybody.
            lose();
            done(notReached(*reply), reply);
        } else if (!saidYes && !lineFailed(reply->error())) {
            // (Not one whose line fell, or fell silent, after its number: what came of its words is no word of the
            // server's, below; the outside re-check of 0.2.1, 3.6.)
            // In the server's own shape it is the server's word, and its 401 the news that the
            // session is gone (but for a sign-in, where it is the server's word about what was
            // typed). In any other shape it was said by something else in the server's place:
            // noted on the answer for whoever asked something to be done (act), and contact
            // lost. A 401 among them: what wants a sign-in of its own for everything signs
            // nobody out here.
            const QByteArray said = reply->readAll();
            const bool itsOwnWords = isRefusalOfAServers(said);
            reply->setProperty(itsOwnWords ? "itsOwnWords" : "notTheServers", true);
            if (!itsOwnWords) {
                lose();
            }
            done(itsOwnWords && status == 401 && !signInCall ? base::Error{signedOut, "You are signed out."}
                                                             : refusalFrom(status, said),
                 reply);
        } else if (reply->error() != QNetworkReply::NoError) {
            // An answer was begun (a refusal as well: a number and some of its words are no refusal of the server's
            // where the rest never came), and not all of it came: the line fell under it, or it
            // fell silent. What came is not read as the answer: half a picture would be handed
            // on as a picture, and words that happen to read whole would be taken for the
            // server's. Told as a server that did not answer, which is what leaves open whether
            // something that was asked of a machine was done. Of who answers: a line that
            // fell may have fallen with the server. A picture that fell silent is too slow; a refusal of one that fell
            // silent is not (r3.5, above).
            if (!aPicture || !nothingCameInTime || !saidYes) {
                lose();
            }
            done(base::Error{unreachable, "qKVM's answer broke off before all of it had come."}, reply);
        } else {
            done(reply->readAll(), reply);
        }
    };
    connect(reply, &QNetworkReply::finished, this, over);
    if (reply->isFinished()) {
        QTimer::singleShot(0, this, [reply = QPointer<QNetworkReply>(reply), over] {
            if (reply != nullptr) {
                over();
            }
        });
    }
}

void ServerClient::askHealth(std::function<void(base::Result<Health>)> done)
{
    askWhatItIs(std::move(done), false);
}

void ServerClient::askWhatItIs(std::function<void(base::Result<Health>)> done, bool onceMore)
{
    // (Its 401 would not be the news that a session is gone: none went with the question. Marked with its visit, whose
    // end since takes no contact by what it finds: finish, and below.)
    // (Always on a line made for it, over plain HTTP: what answers at the address now. Its answer is that line's own
    // proof, and what waits for it goes on that line: ServerLines.)
    QNetworkRequest question = request(u"healthz"_s, answerWithinMs, false);
    question.setAttribute(visitMark, QVariant::fromValue(m_visits));
    QNetworkReply* const reply = isEncrypted() ? asked(question) : lines().whatItIsNow(question);
    finish(boundAtOnce(reply, largestHealthBytes), largestHealthBytes, true,
           [this, of = m_serverTurn, lost = m_lost, word = ++m_wordsAsked, visit = m_visits, onceMore,
            done = std::move(done)](const base::Result<QByteArray>& answer, QNetworkReply* from) {
               // (Taken back before anybody saw who is there: it goes once more, on a new line. It comes ahead of a
               // password and of whatever waits for contact, and a server that is there would be told as one that is
               // not, or one that still shows the revoked certificate as one that did not answer: lookAtWhatWasLetIn.)
               if (!onceMore && from != nullptr && from->property("takenBack").toBool() &&
                   from->property("certificate").toByteArray().isEmpty() && of == m_serverTurn && visit == m_visits) {
                   askWhatItIs(done, true);
                   return;
               }
               if (!answer && isOwnFinding(answer.error())) {
                   done(answer.error());
                   return;
               }
               // Something answered. What is no QKVM is said in one way, whatever it sent: a page, a
               // refusal of its own, more than a QKVM says of itself.
               const base::Result<Health> health = healthFrom(answer ? answer.value() : QByteArray());
               const bool speaksOurs = health && health.value().apis.contains(spokenApi);
               // What is no QKVM this program speaks to, where it says what it is: contact is
               // lost, or stays lost, whatever it answered with. A QKVM this program speaks to
               // brings contact back, and what carries the session goes out again, where it was
               // asked after contact was last lost: whoever asked, the wall's keeper before a
               // password as well as this class for a call that waits, since what counts is that
               // the question left after that moment. Asked before it, the answer may be the
               // last word of what was there then, and says nothing of what answers now.
               // (Not where it was asked in a visit that has ended since: it is told to whoever asked, and says nothing
               // of what answers in the visit after it, at the same address; the outside review of 0.3.0, part B, z3.4,
               // where it took back a sign-in of that visit.)
               if (!speaksOurs) {
                   if (visit == m_visits) {
                       lostContact(of);
                   }
               } else if (of == m_serverTurn && lost == m_lost) {
                   m_unsure = false;
               }
               // (0.4.0 and later name the machine at each tile: what names none is not sent from now on, a call that
               // waited for this answer among them, ask. Only where nothing asked after it said what the server is
               // already: an answer that comes after a later one is of what answered before, a server since put back,
               // perhaps, or put forward; the fourth re-check of the outside review of 0.2.1, of t3.1.)
               if (speaksOurs && of == m_serverTurn && word > m_versionAsOf) {
                   m_versionAsOf = word;
                   m_versionHeardAtMs = m_clock.elapsed();
                   // (Not where a wall asked after it named no machine: the eighth re-check, of r3.1.)
                   m_versionDoubted = m_versionDoubted && word < m_doubtedAsOf;
                   if (namesItsMachines(health.value().version, &m_saysBeforeNaming)) {
                       heardItNames(word);
                   }
                   // (One said in a shape this program does not read may be of a server that names its machines: what
                   // names none is not sent while it is so, ask. None said is of a server from before it was said; the
                   // sixth re-check of the outside review of 0.2.1, w3.1. Said, in no shape a QKVM says it in, as a
                   // number or nothing among them, is not none: the seventh re-check, w3.1.)
                   m_versionUnread = health.value().versionSaid && !versionRead(health.value().version);
               }
               // And whether what acts on a machine may go to it: 0.4.0 or later, by this word alone, a wall that names
               // its machines among nothing (a pre-release of 0.4.0 names them too). By the newest word of its own
               // asked, whatever was asked since of the wall (the outside security review of 0.3.0, 8-F2; ask).
               if (speaksOurs && of == m_serverTurn && word > m_actsAsOf) {
                   m_actsAsOf = word;
                   m_saysItActs = actsByItsMarks(health.value().version);
               }
               if (health && !speaksOurs) {
                   done(speaksOtherVersions(health.value().apis));
                   return;
               }
               done(health);
           });
}

void ServerClient::askSession(std::function<void(base::Result<Session>)> done)
{
    // (Where a proxy in front of the server vouches for somebody, this answer signs them in.)
    ask([this, had = m_sessionsHad] { return asked(marked(request(u"api/v1/session"_s, answerWithinMs), had)); },
        largestAnswerBytes, true,
        [this, had = m_sessionsHad, of = m_serverTurn, done = std::move(done)](base::Result<QByteArray> answer,
                                                                               QNetworkReply* reply) {
            if (!answer) {
                done(answer.error());
                return;
            }
            // (Asked before the session was set, taken or let go of, or another attempt began: nothing of it is
            // taken, nor told as the answer it was; the sixth re-check of the outside review of 0.2.1, w3.4.)
            if (leftSince(had)) {
                done(base::Error{superseded, supersededSaid});
                return;
            }
            // A QKVM always answers this with who is signed in, or that nobody is. What is none
            // of that was said by something else: contact is lost, and no session is taken
            // from it. (Not where a sign-in began since, or the session was set or let go of: an answer to the
            // question before that is nothing to it, the fifth re-check of the outside review of 0.2.1, v3.6.)
            // Its sessions are read where it signs somebody in: one that signs nobody in gives the server's none, and
            // a proxy's beside it for its own path is nothing to it (the sixth re-check, w3.3).
            base::Result<Session> session = sessionFrom(answer.value());
            if (session && session.value().account) {
                if (const SessionGiven given = sessionGiven(*reply); given.unclear) {
                    // (Two sessions given, or one of another path's only: the fourth re-check of the outside review of
                    // 0.2.1, u3.1, and the fifth, v3.4.)
                    session =
                        base::Error{"bad_answer", "The server answered in a way this program does not understand."};
                } else {
                    takeSession(given.value, had);
                }
            }
            if (!session) {
                lostContact(of);
            }
            done(std::move(session));
        });
}

std::optional<base::Error> ServerClient::signInHeld() const
{
    const qint64 left = m_signInHeldUntilMs - m_clock.elapsed();
    return left > 0 ? std::optional(base::Error{"rate_limited", "Too many attempts. Try again in " +
                                                                    std::to_string((left + 999) / 1000) + " s."})
                    : std::nullopt;
}

void ServerClient::signIn(const QString& name, const QString& password, const QString& code, bool keepSignedIn,
                          std::function<void(base::Result<Account>)> done)
{
    // Locked out for as long as the server said: nothing goes to it before that time.
    if (std::optional<base::Error> held = signInHeld()) {
        QTimer::singleShot(0, this, [done = std::move(done), held = std::move(*held)] { done(held); });
        return;
    }
    // (Made once, the password as it is, and written over once nothing holds it: SecretBody.)
    const auto said = std::make_shared<const SecretBody>(secretJson(
        {{"name", name}, {"password", password}, {"code", code}}, QJsonObject{{u"remember"_s, keepSignedIn}}));
    // (An attempt of its own: an answer to one before it is nothing to it, the fifth re-check of the outside review of
    // 0.2.1, v3.6, where a display link's late refusal let go of the session, and this one's with it.)
    const quint64 had = ++m_sessionsHad;
    ask(
        [this, had, said] {
            return sent("POST"_ba, asJson(marked(request(u"api/v1/login"_s, answerWithinMs), had)), said->bytes(),
                        said);
        },
        largestAnswerBytes, true,
        [this, had, of = m_serverTurn, done = std::move(done)](base::Result<QByteArray> answer, QNetworkReply* reply) {
            // (A yes of a sign-in that was left: told so, never as a sign-in done; the sixth re-check of the outside
            // review of 0.2.1, of w3.4.)
            if (answer && leftSince(had)) {
                done(base::Error{superseded, supersededSaid});
                return;
            }
            const SessionGiven given = answer ? sessionGiven(*reply) : SessionGiven{};
            // (A QKVM's yes says `ok`, and names whoever it signed in: one that does not is no QKVM's either, and its
            // session is not taken; the seventh re-check of the outside review of 0.2.1, x3.9, where it was, and kept.)
            const base::Result<Account> account =
                answer ? accountFromSignIn(answer.value()) : base::Result<Account>(answer.error());
            const bool saysOk =
                answer && QJsonDocument::fromJson(answer.value()).object().value("ok"_L1) == QJsonValue(true);
            if (answer && !leftSince(had) && (given.unclear || given.value.isEmpty() || !account || !saysOk)) {
                // Two sessions given, of which the server's is not known, or none of the server's (none at all, only an
                // ending of it, one for another path or host): no QKVM's answer, which gives its own. Contact is lost,
                // and the sign-in told as not understood (the fourth re-check of the outside review of 0.2.1, u3.1: it
                // was told as done, nobody signed in, and the wall met a refusal; and the fifth, of u3.1 and v3.4).
                lostContact(of);
                done(base::Error{"bad_answer", "The server answered in a way this program does not understand."});
                return;
            }
            if (answer) {
                takeSession(given.value, had);
            }
            if (!answer) {
                if (const int wait = waitSaidMs(reply, longestSignInWaitMs); wait > 0 && of == m_serverTurn) {
                    m_signInHeldUntilMs = m_clock.elapsed() + wait;
                }
            }
            done(account);
        });
}

void ServerClient::beginHandoff(const QString& challenge, std::function<void(base::Result<Handoff>)> done)
{
    // One count of the server's with the passwords typed: held back as a sign-in is (signIn).
    if (std::optional<base::Error> held = signInHeld()) {
        QTimer::singleShot(0, this, [done = std::move(done), held = std::move(*held)] { done(held); });
        return;
    }
    if (browserOrigin(m_address).isEmpty()) {
        QTimer::singleShot(0, this, [done = std::move(done)] {
            done(base::Error{noBrowserOpens, "No browser opens this address, which is one network adapter's (%). "
                                             "Connect to this qKVM at another address to sign in in your browser."});
        });
        return;
    }
    // (An attempt of its own, and with no session, whatever this PC had for the server: openDisplay.)
    const quint64 had = ++m_sessionsHad;
    // Where the question went, taken from the question as it is made: what the server is told of it, and what the code
    // is made of here, is this one address.
    const auto went = std::make_shared<QUrl>();
    ask(
        [this, had, challenge, went] {
            const QNetworkRequest question =
                asJson(marked(request(u"api/v1/handoff/begin"_s, answerWithinMs, false), had));
            *went = question.url();
            const QByteArray said =
                QJsonDocument(QJsonObject{{u"challenge"_s, challenge}, {u"wall"_s, browserOrigin(*went)}})
                    .toJson(QJsonDocument::Compact);
            return sent("POST"_ba, question, said);
        },
        largestAnswerBytes, true,
        [this, had, went, of = m_serverTurn, done = std::move(done)](const base::Result<QByteArray>& answer,
                                                                     QNetworkReply* reply) {
            if (!answer) {
                // (Its other 429, too many begun and not finished, is no word of the passwords' count.)
                if (const int wait = waitSaidMs(reply, longestSignInWaitMs);
                    wait > 0 && of == m_serverTurn && answer.error().code == "rate_limited") {
                    m_signInHeldUntilMs = m_clock.elapsed() + wait;
                }
                done(answer.error());
                return;
            }
            if (leftSince(had)) {
                done(base::Error{superseded, supersededSaid});
                return;
            }
            base::Result<Handoff> begun = handoffFrom(answer.value(), *went);
            if (begun) {
                const QSslCertificate shown = reply->sslConfiguration().peerCertificate();
                begun.value().certificate = shown.isNull() ? QByteArray() : shown.digest(QCryptographicHash::Sha256);
            }
            if (!begun || (isEncrypted() && begun.value().certificate.isEmpty())) {
                lostContact(of);
                begun = base::Error{"bad_answer", "The server answered in a way this program does not understand."};
            }
            done(std::move(begun));
        });
}

void ServerClient::pollHandoff(const Handoff& begun, const HandoffVerifier& verifier,
                               std::function<void(base::Result<HandoffWord>)> done)
{
    // (The verifier, which lets in whoever holds it with the id, made into the question once and written over once
    // nothing holds it: SecretBody. An attempt of its own, with no session: openDisplay.)
    const auto said = std::make_shared<const SecretBody>(secretJson({{"id", begun.id}, {"verifier", verifier.text()}}));
    const quint64 had = ++m_sessionsHad;
    ask(
        [this, had, said, held = begun.certificate] {
            QNetworkRequest question = asJson(marked(request(u"api/v1/handoff/poll"_s, answerWithinMs, false), had));
            question.setAttribute(certificateMark, held);
            return sent("POST"_ba, question, said->bytes(), said);
        },
        largestAnswerBytes, true,
        [this, had, of = m_serverTurn, done = std::move(done)](const base::Result<QByteArray>& answer,
                                                               QNetworkReply* reply) {
            if (!answer) {
                // Asked sooner than it takes: nothing of the sign-in, nor of the passwords' count.
                if (answer.error().code == "rate_limited") {
                    done(HandoffWord{std::nullopt, waitSaidMs(reply, longestHandoffPauseSeconds * 1000)});
                } else {
                    done(answer.error());
                }
                return;
            }
            if (leftSince(had)) {
                done(base::Error{superseded, supersededSaid});
                return;
            }
            base::Result<HandoffWord> word = handoffWordFrom(answer.value());
            const bool signsIn = word && word.value().account;
            const SessionGiven given = signsIn ? sessionGiven(*reply) : SessionGiven{};
            if (!word || (signsIn && (given.unclear || given.value.isEmpty()))) {
                // (As a sign-in's yes that is not whole: no QKVM's answer, and nothing of it is taken.)
                lostContact(of);
                done(base::Error{"bad_answer", "The server answered in a way this program does not understand."});
                return;
            }
            if (signsIn) {
                takeSession(given.value, had);
            }
            done(std::move(word));
        });
}

void ServerClient::signOut(std::function<void(base::Result<void>)> done)
{
    // The question carries the session that is to be ended. Here it is let go of before the answer:
    // a sign-out that never reaches the server leaves nothing behind to come back in with.
    QNetworkRequest leaving = asJson(request(u"api/v1/logout"_s, answerWithinMs));
    leaving.setAttribute(leavingMark, true);
    letGoOfTheSession();
    ask([this, leaving] { return sent("POST"_ba, leaving, "{}"_ba); }, largestAnswerBytes, true,
        [done = std::move(done)](const base::Result<QByteArray>& answer, QNetworkReply*) {
            done(answer ? base::Result<void>() : base::Result<void>(answer.error()));
        });
}

void ServerClient::openDisplay(const QByteArray& key, std::function<void(base::Result<Account>)> done)
{
    // (The link's key, which lets in whoever holds it as the screen, made once and written over once nothing holds it,
    // as a sign-in's password is: SecretBody. It went in JSON that Qt's documents made, and nothing wrote that over;
    // what the second security review of 0.3.0, 1-C4, left of the server client.)
    QString text = QString::fromLatin1(key);
    const auto said = std::make_shared<const SecretBody>(secretJson({{"key", text}}));
    wipeInPlace(text);
    // Its refusal is the server's own word about the link, and not the news that a session is gone. Sent with no
    // session, whatever session this PC had for the server (a person's, or one a proxy vouched for): a QKVM gives the
    // screen's own then, always, and none where the question carries the screen's already (the second re-check of the
    // outside review of 0.2.1, r3.2).
    // (An attempt of its own, as a sign-in is: signIn.)
    const quint64 had = ++m_sessionsHad;
    ask(
        [this, had, said] {
            return sent("POST"_ba, asJson(marked(request(u"api/v1/display"_s, answerWithinMs, false), had)),
                        said->bytes(), said);
        },
        largestAnswerBytes, true,
        [this, of = m_serverTurn, had, done = std::move(done)](base::Result<QByteArray> answer, QNetworkReply* reply) {
            // (So too a display link's: signIn.)
            if (answer && leftSince(had)) {
                done(base::Error{superseded, supersededSaid});
                return;
            }
            base::Result<Account> screen =
                answer ? accountFromSignIn(answer.value()) : base::Result<Account>(answer.error());
            // (A QKVM's yes says `ok`, and gives the screen's session: the server's, one and only one, counted as every
            // answer's sessions are, and read once (sessionGiven); an ending of one of that name beside it gives none,
            // the fourth re-check of the outside review of 0.2.1, u3.2.)
            const SessionGiven given = answer ? sessionGiven(*reply) : SessionGiven{};
            bool whole = false;
            if (screen) {
                const bool saysOk = QJsonDocument::fromJson(answer.value()).object().value("ok"_L1) == QJsonValue(true);
                whole = saysOk && !given.unclear && !given.value.isEmpty();
            }
            if (answer && (!screen || !screen.value().isDisplay || !whole)) {
                // A QKVM says of a display link's account that it is a screen's (`token`), always: a yes that says
                // otherwise was said by something else, and its session is taken for nobody's. Contact is lost. (It
                // would have this PC show a person's wall as if it were not a screen: the outside re-check of 0.2.1,
                // n3.4.) So is one that does not say ok, or gives no session: the session this PC had before would go
                // on, shown as a screen's (the second re-check, r3.2). So is one that gives two (the third re-check,
                // t3.2), or whose account cannot be read at all (t3.3: the session before went on in contact). And the
                // session this PC had is let go of, as a display link's own answer ends it (SPEC 6.1; the fourth
                // re-check, of t3.3: it went on, sent with the next call). Only where nothing changed the session since
                // this was asked: a sign-in at the same address meanwhile is nothing to it (the fourth re-check, u3.3:
                // a late refusal took contact from it), nor one under way, nor the session set anew, the same as it was
                // (the fifth re-check, v3.6 and of u3.3).
                if (!leftSince(had)) {
                    letGoOfTheSession();
                    lostContact(of);
                }
                screen = base::Error{"bad_answer", "The server answered in a way this program does not understand."};
            } else if (screen) {
                takeSession(given.value, had);
            }
            // How long it asks to be left alone, where it says so with a refusal: in whole
            // seconds, as a server says it (a date there is not read). Only where the refusal is
            // in the server's own shape: what a gateway's page names is the gateway's guess, and
            // would hold a wall screen for as long while its QKVM is back in a minute. And no
            // longer than this program waits by itself at the longest, whoever says so. (Of the
            // server that is spoken to now: not of one before it.)
            if (of == m_serverTurn) {
                const bool itsOwnWords = !answer && reply != nullptr && reply->property("itsOwnWords").toBool();
                bool isNumber = false;
                const qlonglong seconds =
                    itsOwnWords ? reply->rawHeader("Retry-After"_ba).trimmed().toLongLong(&isNumber) : 0;
                m_linkWaitSaidMs =
                    isNumber ? static_cast<int>(std::clamp<qlonglong>(seconds, 0, longestLinkWaitMs / 1000) * 1000) : 0;
            }
            done(std::move(screen));
        });
}

QByteArray ServerClient::displayKeyIn(const QString& typed)
{
    // As the page reads it: behind the "#", a key of the server's making and of no other shape.
    static const QRegularExpression key(u"#(?:.*&)?key=(qkvm_[A-Za-z0-9_-]{20,80})(?:&.*)?$"_s);
    const QRegularExpressionMatch found = key.match(typed.trimmed());
    return found.hasMatch() ? found.captured(1).toLatin1() : QByteArray();
}

void ServerClient::askWall(std::function<void(base::Result<Wall>)> done)
{
    ask([this] { return asked(request(u"api/v1/wall"_s, answerWithinMs)); }, largestAnswerBytes, false,
        [this, of = m_serverTurn, asked = ++m_wallsAsked, word = ++m_wordsAsked,
         done = std::move(done)](base::Result<QByteArray> answer, QNetworkReply*) {
            if (!answer) {
                done(answer.error());
                return;
            }
            // A wall keeps asking this by itself, and a QKVM always answers it with its
            // machines. An answer that is no wall was not a QKVM's: contact is lost, and the
            // next asking has what answers there asked what it is.
            base::Result<Wall> wall = wallFrom(answer.value());
            // (0.4.0) No MeshCentral page, nor a machine's own page (Open console), on the host name this server is
            // reached under (sharesHostName): a browser would hand that page what signs it in to the server (the
            // outside review of 0.4.0, A1, as the server's page offers no console there).
            if (wall) {
                for (Machine& machine : wall.value().machines) {
                    if (sharesHostName(QUrl(machine.openIn.meshCentral), m_address)) {
                        machine.openIn.meshCentral.clear();
                    }
                    if (sharesHostName(machine.page, m_address)) {
                        machine.page.clear();
                    }
                }
            }
            if (!wall) {
                lostContact(of);
            } else if (of == m_serverTurn) {
                // (Where its tiles are, by the newest wall answered: one asked before it, of a visit before perhaps,
                // whose answer comes after it, says nothing of where they are now; y3.5.)
                if (asked > m_tilesAsOf) {
                    m_tilesAsOf = asked;
                    noteWhereTheyAre(wall.value().machines);
                }
                // Whether it names the machine at each tile: one tile that it names none at (by a fault of the
                // server's) is no word that it does not; a wall that names none, asked after its last word that it
                // does, is (heardItNames). (What a live line's pass is asked for, the view that asks says: openLive.)
                // (A target in a shape this program does not read is neither: namesAMachine.)
                if (std::ranges::any_of(wall.value().machines,
                                        [](const Machine& machine) { return namesAMachine(machine.target); })) {
                    heardItNames(word);
                } else if (asked > m_namedAsOf &&
                           std::ranges::all_of(wall.value().machines,
                                               [](const Machine& machine) { return machine.target.isEmpty(); })) {
                    m_namesHere = false;
                    // (And its last word that it names them is in doubt: what names its machine asks it anew first;
                    // the seventh re-check of the outside review of 0.2.1, r3.1, where only what names none heard it.)
                    if (m_versionHeardAtMs && !m_saysBeforeNaming) {
                        m_versionDoubted = true;
                        m_doubtedAsOf = std::max(m_doubtedAsOf, word);
                    }
                }
            }
            done(std::move(wall));
        });
}

void ServerClient::askHistory(const QString& machine, std::function<void(base::Result<HistorySummary>)> done)
{
    auto unsent = [done](const base::Error& why) { done(why); };
    readInTurn(
        m_historyReads,
        [this, machine, done = std::move(done)](const std::function<void(QNetworkReply*)>& over) {
            ask([this, machine] { return asked(request(ofMachine(machine, u"history"_s), answerWithinMs)); },
                largestAnswerBytes, false,
                [over, done](const base::Result<QByteArray>& answer, QNetworkReply* reply) {
                    over(reply);
                    done(answer ? historySummaryFrom(answer.value()) : base::Result<HistorySummary>(answer.error()));
                });
        },
        std::move(unsent));
}

void ServerClient::askHistorySamples(const QString& machine, std::function<void(base::Result<HistorySamples>)> done)
{
    auto unsent = [done](const base::Error& why) { done(why); };
    readInTurn(
        m_historyReads,
        [this, machine, done = std::move(done)](const std::function<void(QNetworkReply*)>& over) {
            ask(
                [this, machine] {
                    return asked(
                        request(ofMachine(machine, u"history?what=samples&every=900&limit=5000"_s), answerWithinMs));
                },
                largestAnswerBytes, false,
                [over, done](const base::Result<QByteArray>& answer, QNetworkReply* reply) {
                    over(reply);
                    done(answer ? historySamplesFrom(answer.value()) : base::Result<HistorySamples>(answer.error()));
                });
        },
        std::move(unsent));
}

void ServerClient::readInTurn(InTurn& reads, std::function<void(std::function<void(QNetworkReply*)>)> go,
                              std::function<void(const base::Error&)> unsent)
{
    reads.waiting.append(InTurn::Waiting{std::move(go), std::move(unsent), m_serverTurn, m_sessionTurn});
    nextInTurn(reads);
}

void ServerClient::nextInTurn(InTurn& reads)
{
    while (!reads.out && !reads.waiting.isEmpty()) {
        // Not before the time the server named.
        if (const qint64 left = reads.heldUntilMs - m_clock.elapsed(); left > 0) {
            reads.later.start(static_cast<int>(left));
            return;
        }
        InTurn::Waiting one = reads.waiting.takeFirst();
        if (one.serverTurn != m_serverTurn || one.sessionTurn != m_sessionTurn) {
            // Asked of another server, or of a session that is gone: nothing of it goes now.
            QTimer::singleShot(0, this, [told = std::move(one.unsent)] {
                told(base::Error{notSent, "Another qKVM was named, or you were signed out, before this was asked. "
                                          "Nothing was sent."});
            });
            continue;
        }
        reads.out = true;
        one.go([this, &reads, of = m_serverTurn](QNetworkReply* reply) {
            reads.out = false;
            if (const int wait = waitSaidMs(reply, longestReadWaitMs); wait > 0 && of == m_serverTurn) {
                reads.heldUntilMs = std::max(reads.heldUntilMs, m_clock.elapsed() + wait);
            }
            // (A turn later: this is said from inside an answer, whose own word comes after it.)
            QTimer::singleShot(0, this, [this, &reads] { nextInTurn(reads); });
        });
    }
}

void ServerClient::forgetTheTurns(InTurn& reads)
{
    reads.heldUntilMs = 0;
    reads.later.stop();
    const auto waiting = std::exchange(reads.waiting, {});
    for (const InTurn::Waiting& one : waiting) {
        QTimer::singleShot(0, this, [told = one.unsent] { told(base::Error{notSent, anotherNamedSaid}); });
    }
}

void ServerClient::askDeviceActivity(const QString& machine, std::function<void(base::Result<DeviceActivity>)> done)
{
    ask(
        [this, machine] {
            return asked(request(u"api/v1/audit?device="_s + QString::fromLatin1(QUrl::toPercentEncoding(machine)) +
                                     u"&limit=100"_s,
                                 answerWithinMs));
        },
        largestAnswerBytes, false,
        [done = std::move(done)](const base::Result<QByteArray>& answer, QNetworkReply*) {
            done(answer ? deviceActivityFrom(answer.value()) : base::Result<DeviceActivity>(answer.error()));
        });
}

void ServerClient::askStatus(std::function<void(base::Result<QHash<QString, Status>>)> done)
{
    ask([this] { return asked(request(u"api/v1/status"_s, answerWithinMs)); }, largestAnswerBytes, false,
        [this, of = m_serverTurn, word = ++m_wordsAsked, done = std::move(done)](base::Result<QByteArray> answer,
                                                                                 QNetworkReply*) {
            if (!answer) {
                done(answer.error());
                return;
            }
            // (As for the wall: asked by itself every few seconds, and what is no list of how
            // the machines are was not a QKVM's answer.)
            base::Result<QHash<QString, Status>> status = statusFrom(answer.value());
            if (!status) {
                lostContact(of);
            } else if (of == m_serverTurn) {
                // (A row that says the machine it was found at: of a server 0.4.0 or later, heardItNames.)
                for (const Status& row : std::as_const(status.value())) {
                    if (namesAMachine(row.target)) {
                        heardItNames(word);
                        break;
                    }
                }
            }
            done(std::move(status));
        });
}

QString ServerClient::ofMachine(const QString& machine, const QString& what)
{
    // The machine's name in the address is the server's own, and still not trusted to be only letters.
    return u"api/v1/devices/"_s + QString::fromLatin1(QUrl::toPercentEncoding(machine)) + u'/' + what;
}

QString ServerClient::ofMachineAt(const QString& machine, const QString& what, const QString& target)
{
    // (A mark goes only in its own shape, which refusesTheMark holds: 32 hex digits, which nothing changes on the way.)
    return ofMachine(machine, what) +
           (target.isEmpty() ? QString() : u"?target="_s + QString::fromLatin1(QUrl::toPercentEncoding(target)));
}

void ServerClient::askLive(const QString& machine, const QString& target,
                           std::function<void(base::Result<QByteArray>)> done)
{
    // An account's lines are counted together: where the server said it has as many as it may, and for how long, no
    // pass of any machine is asked for before that time. Told in the words it was refused in.
    if (m_clock.elapsed() < m_liveHeldUntilMs) {
        QTimer::singleShot(0, this, [done = std::move(done), said = m_liveHeld] { done(said); });
        return;
    }
    // (0.4.0) For the machine the view that asks shows at the tile, where its wall named one.
    QString path = ofMachine(machine, u"live"_s);
    if (refusesTheMark(this, target, done)) {
        return;
    }
    if (!target.isEmpty()) {
        path += u"?target="_s + target;
    }
    // And looked at again right before it goes: a pass that waited for a word of what answers (ask) is not sent where
    // such a refusal came meanwhile, and is told in its words likewise (z3.2).
    const auto heldBy = std::make_shared<std::optional<base::Error>>();
    ask(
        [this, path, heldBy]() -> QNetworkReply* {
            if (m_clock.elapsed() < m_liveHeldUntilMs) {
                *heldBy = m_liveHeld;
                return nullptr;
            }
            return sent("POST"_ba, asJson(request(path, answerWithinMs)), "{}"_ba);
        },
        largestAnswerBytes, false,
        [this, of = m_serverTurn, heldBy, done = std::move(done)](const base::Result<QByteArray>& answer,
                                                                  QNetworkReply* reply) {
            if (heldBy->has_value()) {
                done(base::Result<QByteArray>(**heldBy));
                return;
            }
            if (!answer) {
                if (const int wait = waitSaidMs(reply, longestLiveWaitMs); wait > 0 && of == m_serverTurn) {
                    m_liveHeldUntilMs = m_clock.elapsed() + wait;
                    m_liveHeld = answer.error();
                }
                heardOfAChange(answer.error());
            }
            done(answer ? livePassFrom(answer.value()) : base::Result<QByteArray>(answer.error()));
        },
        0, target.isEmpty(), false, target.isEmpty() ? Aim::none : Aim::byTarget, true, machine);
}

std::unique_ptr<LiveLink> ServerClient::openLive(const QString& machine, QByteArray pass, LiveLink::Need need,
                                                 LiveLink::Watch watch)
{
    QUrl where = m_address.resolved(QUrl(ofMachine(machine, u"live"_s)));
    where.setScheme(isEncrypted() ? u"wss"_s : u"ws"_s);
    QNetworkRequest asked(where);
    // What every call carries to say that it is this program's; and not the session, which is
    // what the pass is for.
    asked.setRawHeader("X-QKVM"_ba, "1"_ba);
    auto line = std::make_unique<LiveLink>(asked, std::move(pass), need, m_knownCertificate, watch);
    // Keyboard and mouse only on a line of a server whose word of what it is says 0.4.0 or later: on any other its
    // machines are only looked at, and the line asks for neither (the outside security review of 0.3.0, 8-F2).
    if (!m_saysItActs) {
        line->keepToLooking(QString::fromLatin1(olderServer), QString::fromUtf8(olderServerSaid));
    }
    // And by its word asked anew at each asking for them, as an action's is, on a line that stays open while the server
    // is put to another version in place: by that word, not the one heard as the line was opened (the outside review
    // of 0.4.0, F3).
    line->askFirst([self = QPointer<ServerClient>(this),
                    of = m_serverTurn](std::function<void(LiveLink::Refusal)> told) {
        const auto left = [] {
            return LiveLink::Refusal{std::pair{QString::fromLatin1(notSent),
                                               u"qKVM was left before keyboard and mouse could be asked for."_s}};
        };
        if (self == nullptr || of != self->m_serverTurn) {
            told(left());
            return;
        }
        self->askHealth([self, of, told = std::move(told), left](const base::Result<Health>& health) {
            if (self == nullptr || of != self->m_serverTurn) {
                told(left());
            } else if (!health) {
                told(LiveLink::Refusal{std::pair{QString::fromStdString(health.error().code),
                                                 QString::fromStdString(health.error().message)}});
            } else if (!self->m_saysItActs) {
                told(
                    LiveLink::Refusal{std::pair{QString::fromLatin1(olderServer), QString::fromUtf8(olderServerSaid)}});
            } else {
                told(std::nullopt);
            }
        });
    });
    // Ended since its tile was edited or removed (`bye gone`; 0.4.0 also for a pass given before such an edit): the
    // wall is asked for again, so that every view shows the tile as it is now. The line is not opened again by itself.
    connect(line.get(), &Live::closed, this, [this](const QString& code, const QString&) {
        if (code == "gone"_L1) {
            emit wallToAskAgain();
        }
    });
    return line;
}

void ServerClient::openLive(const QString& machine, const QString& target, Live::Need need,
                            std::function<void(base::Result<std::unique_ptr<Live>>)> done)
{
    askLive(machine, target,
            [this, machine, need, of = m_address, done = std::move(done)](base::Result<QByteArray> pass) {
                if (!pass) {
                    done(pass.error());
                    return;
                }
                WipedOnLeaving ticket(pass.value());
                if (of != m_address) {
                    // Another server was named meanwhile. The pass is the one before's, and is said to nobody.
                    done(base::Error{unreachable, "qKVM was left before its live picture could be opened."});
                    return;
                }
                done(std::unique_ptr<Live>(openLive(machine, ticket.handOn(), need)));
            });
}

void ServerClient::exportWall(const QString& password, const QString& passphrase, const QStringList& parts,
                              std::function<void(base::Result<WallFile>)> done)
{
    // (A password that is not right is answered with 401, as a sign-in is: the server's word for
    // it is what is told, and nobody is signed out by it.)
    // (The password and the passphrase as a sign-in's: SecretBody.)
    ask(
        [this, said = std::make_shared<const SecretBody>(exportBody(password, passphrase, parts))] {
            return sent("POST"_ba, asJson(request(u"api/v1/export"_s, fileWithinMs)), said->bytes(), said);
        },
        largestFileBytes, true,
        [done = std::move(done)](const base::Result<QByteArray>& answer, QNetworkReply* reply) {
            done(answer ? wallFileFrom(answer.value(), reply->rawHeader("X-QKVM-Not-Opened"_ba))
                        : base::Result<WallFile>(answer.error()));
        },
        0, false, false, Aim::none, true);
}

void ServerClient::readFile(const QByteArray& file, const QString& passphrase,
                            std::function<void(base::Result<FileContents>)> done)
{
    ask(
        [this, said = std::make_shared<const SecretBody>(importBody(file, passphrase, nullptr))] {
            return sent("POST"_ba, asJson(request(u"api/v1/import/read"_s, fileWithinMs)), said->bytes(), said);
        },
        largestFileBytes, false,
        [done = std::move(done)](const base::Result<QByteArray>& answer, QNetworkReply*) {
            done(answer ? fileContentsFrom(answer.value()) : base::Result<FileContents>(answer.error()));
        },
        0, false, false, Aim::none, true);
}

void ServerClient::takeFile(const QByteArray& file, const QString& passphrase, const QStringList& parts,
                            std::function<void(base::Result<Taken>)> done)
{
    ask(
        [this, said = std::make_shared<const SecretBody>(importBody(file, passphrase, &parts))] {
            return sent("POST"_ba, asJson(request(u"api/v1/import"_s, takeWithinMs)), said->bytes(), said);
        },
        largestAnswerBytes, false,
        [done = std::move(done)](const base::Result<QByteArray>& answer, QNetworkReply*) {
            done(answer ? takenFrom(answer.value()) : base::Result<Taken>(answer.error()));
        },
        0, false, false, Aim::none, true);
}

void ServerClient::arrange(const QStringList& machines, std::function<void(base::Result<QStringList>)> done)
{
    const QJsonObject body{{u"ids"_s, QJsonArray::fromStringList(machines)}};
    ask(
        [this, said = QJsonDocument(body).toJson(QJsonDocument::Compact)] {
            return sent("PUT"_ba, asJson(request(u"api/v1/wall/order"_s, answerWithinMs)), said);
        },
        largestAnswerBytes, false,
        [done = std::move(done)](const base::Result<QByteArray>& answer, QNetworkReply*) {
            done(answer ? orderFrom(answer.value()) : base::Result<QStringList>(answer.error()));
        },
        0, false, false, Aim::none, true);
}

void ServerClient::act(const QString& machine, const Action& what, std::function<void(base::Result<Done>)> done)
{
    if (refusesTheMark(this, what.target, done)) {
        return;
    }
    // (Held as a sign-in's body is, and written over by whichever lets go of it last: a text typed may be a password.
    // The second security review of 0.3.0, follow-up of 1-C4.)
    std::function<QNetworkReply*()> send = [this, machine, said = std::make_shared<const SecretBody>(bodyOf(what)),
                                            within = what.kind == "bios_setup"_L1 ? setupWithinMs : doneWithinMs] {
        return sent("POST"_ba, asJson(request(ofMachine(machine, u"actions"_s), within)), said->bytes(), said);
    };
    Answer answered = [this, of = m_serverTurn, done](base::Result<QByteArray> answer, QNetworkReply* reply) {
        // Only the server's own no is a no to something that was to be done. Whatever else
        // came of a question that went out leaves open whether the machine did it, and is
        // told as no answer of the server's: never as a refusal, after which the button
        // would be offered again.
        const int status = reply == nullptr ? 0 : reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool saidYes = status >= 200 && status < 300;
        if (answer) {
            base::Result<Done> read = doneFrom(answer.value());
            if (read) {
                done(std::move(read));
                return;
            }
            // It said yes, and what it said with that is not understood. A QKVM's yes to
            // this always reads as one: said by something else, and contact is lost.
            lostContact(of);
            done(base::Error{unreachable, "qKVM said yes, and what it said with that is not understood."});
        } else if (reply != nullptr && reply->property("tooLarge").toBool()) {
            // The answer was cut off here for its size, and nobody read it: a yes, or
            // whatever else its number says, it is no refusal of anybody's.
            done(base::Error{unreachable, saidYes
                                              ? "qKVM said yes, and its answer was cut off: it is larger than is taken."
                                              : "The answer was cut off, since it is larger than is taken: whether it "
                                                "was a refusal is not known."});
        } else if (status >= 500 && reply->property("notTheServers").toBool()) {
            // An error of what stands before the server, in the middle of what was asked: a
            // gateway that gave up on a long action, or lost the server under it.
            done(base::Error{unreachable, "qKVM did not answer: what stands before it reported an error (" +
                                              std::to_string(status) + ")."});
        } else if (status == 500) {
            done(itsOwnError(answer.error()));
        } else {
            // (A refusal for another machine at the tile, or another computer on its screen, by now: whoever keeps
            // the wall asks for it, or how the machines are, again. So for one of this program's, ask.)
            heardOfAChange(answer.error());
            done(answer.error());
        }
    };
    if (what.kind == "bios_setup"_L1) {
        startIntoSetup(machine, what, std::move(send), std::move(answered), std::move(done));
        return;
    }
    ask(std::move(send), largestAnswerBytes, false, std::move(answered), 0, what.target.isEmpty(), true,
        what.target.isEmpty() ? Aim::none : Aim::byTarget, false, machine);
}

QString ServerClient::keptToLooking() const
{
    return m_saysItActs ? QString() : QString::fromUtf8(olderServerSaid);
}

void ServerClient::startIntoSetup(const QString& machine, const Action& what, std::function<QNetworkReply*()> send,
                                  Answer answered, std::function<void(base::Result<Done>)> done)
{
    // (Asked with the power it was asked in, always, by whoever asks (MachineActions): one that says none is not
    // sent.)
    if (!what.askedOn) {
        QTimer::singleShot(0, this, [done = std::move(done)] {
            done(base::Error{notSent, "A start into BIOS setup goes with the power it is asked in. Nothing was sent."});
        });
        return;
    }
    // Its power read anew as something done to it is (`does`, and its place: ask), after the server's word of what it
    // is where the start would wait for that; and the start sent right after the answer, where nothing changed since,
    // and the power is as the question said: a start into setup is a restart of a machine that runs. What is left is
    // the server's own look, which may be up to 4 seconds old (MachineActions::askPowerAnew), and the time its answer
    // takes to come, which is held to powerReadWithinMs (y3.1).
    const bool unnamed = what.target.isEmpty();
    const Aim aimed = unnamed ? Aim::none : Aim::byTarget;
    const auto readFrom = std::make_shared<qint64>(0);
    ask(
        [this, readFrom] {
            *readFrom = m_clock.elapsed();
            return asked(request(u"api/v1/status"_s, answerWithinMs));
        },
        largestAnswerBytes, false,
        [this, machine, on = *what.askedOn, target = what.target, unnamed, aimed, send = std::move(send),
         answered = std::move(answered), done = std::move(done), of = m_serverTurn, turn = m_sessionTurn,
         had = m_sessionsHad, stopped = m_actsStopped, seen = m_tileIs.value(machine),
         readFrom](const base::Result<QByteArray>& answer, QNetworkReply*) {
            if (!answer && (answer.error().code == notWhereItWas || answer.error().code == olderServer)) {
                // (Not asked, for another machine at its tile by now: told so, and the wall asked for again, as for the
                // start itself, below; the eighth re-check of the outside review of 0.2.1, y3.4. Nor of a server that
                // does not say 0.4.0 or later, which is told that: 8-F2.)
                heardOfAChange(answer.error());
                done(answer.error());
                return;
            }
            if (!answer) {
                done(base::Error{notSent, "Its power could not be read anew right before the start. Nothing was sent: "
                                          "ask again. (" +
                                              answer.error().message + ")"});
                return;
            }
            const base::Result<QHash<QString, Status>> rows = statusFrom(answer.value());
            if (!rows) {
                // (As for the wall's own look: what is no list of how the machines are was not a QKVM's answer.)
                lostContact(of);
                done(base::Error{notSent, "Its power could not be read anew right before the start. Nothing was sent: "
                                          "ask again."});
                return;
            }
            if (of != m_serverTurn || turn != m_sessionTurn || leftSince(had) || stopped != m_actsStopped || m_unsure) {
                done(base::Error{notSent, "The session changed, the program was locked, the wall was left, or contact "
                                          "was lost before this was sent. Nothing was sent."});
                return;
            }
            const Status row = rows.value().value(machine);
            if ((!seen.picture.isEmpty() && m_tileIs.value(machine) != seen) || row.target != target) {
                // (And the wall asked for again, as where the server refuses an action for another machine at the tile:
                // y3.4.)
                const base::Error why{notWhereItWas, notWhereItWasSaid};
                heardOfAChange(why);
                done(why);
                return;
            }
            // (An answer slower than powerReadWithinMs is of a look older by that much: a machine switched on
            // meanwhile, which the wall may have heard of already, would be restarted; y3.1.)
            if (m_clock.elapsed() - *readFrom > powerReadWithinMs) {
                done(base::Error{notSent,
                                 "Its power, read anew right before the start, came too late to go by. Nothing "
                                 "was sent: ask again."});
                return;
            }
            if (!row.powerIsKnown || row.power != on) {
                done(base::Error{notSent, "Its power is not as the question said any more (switched on or off since, "
                                          "or not known). Nothing was sent: ask again."});
                return;
            }
            sendOut(send, largestAnswerBytes, false, answered, 0, unnamed, true, aimed, false, machine);
        },
        0, unnamed, true, aimed, false, machine);
}

base::Error ServerClient::itsOwnError(const base::Error& said)
{
    // The server's own 500: an error inside it, which its middleware answers for any error in a handler, one raised
    // after what it sent to the machine went out among them (the web's server.py, `guard`). Whatever its word, it may
    // have been done, as the page has it (its `unanswered` takes `internal`): never a refusal (from the merged review,
    // 5, 2026-11-06). Its sentence is kept.
    return {"internal", said.message};
}

bool ServerClient::mayHaveBeenDone(const QString& /*machine*/, const base::Error& error) const
{
    // "timeout" and "dropped" are the server's own words for it: what it sent to the machine went out,
    // and no answer came, or a broken one (on a line that was taken away meanwhile, or that broke off).
    // Neither is a refusal, and neither is offered again. Nor is its own 500, "internal": an error inside
    // it, after which what it sent may have gone out (itsOwnError). Its other words for the machine
    // (unreachable, no_stream and the like) say that nothing was sent, and are refusals.
    return error.code == unreachable || error.code == "timeout" || error.code == "dropped" || error.code == "internal";
}

void ServerClient::askConsole(const QString& machine, const QString& target,
                              std::function<void(base::Result<QUrl>)> done)
{
    if (refusesTheMark(this, target, done)) {
        return;
    }
    ask([this, path = ofMachineAt(machine, u"console"_s,
                                  target)] { return sent("POST"_ba, asJson(request(path, consoleWithinMs)), "{}"_ba); },
        largestAnswerBytes, false,
        [this, done = std::move(done)](base::Result<QByteArray> answer, QNetworkReply*) {
            if (!answer) {
                heardOfAChange(answer.error());
            }
            done(answer ? consoleFrom(answer.value()) : base::Result<QUrl>(answer.error()));
        },
        // (Acts on the machine, as an action does: a pass into its console signs whoever has it in there. The outside
        // security review of 0.3.0, 8-F2.)
        0, target.isEmpty(), true, target.isEmpty() ? Aim::none : Aim::byTarget, true, machine);
}

void ServerClient::askSavedActions(std::function<void(base::Result<QList<SavedAction>>)> done)
{
    ask([this] { return asked(request(u"api/v1/actions"_s, answerWithinMs)); }, largestAnswerBytes, false,
        [done = std::move(done)](base::Result<QByteArray> answer, QNetworkReply*) {
            done(answer ? savedActionsFrom(answer.value()) : base::Result<QList<SavedAction>>(answer.error()));
        });
}

void ServerClient::askWakeTargets(const QString& machine, const QString& target,
                                  std::function<void(base::Result<QList<WakeTarget>>)> done)
{
    if (refusesTheMark(this, target, done)) {
        return;
    }
    const QString path = ofMachineAt(machine, u"wol"_s, target);
    ask([this, path] { return asked(request(path, answerWithinMs)); }, largestAnswerBytes, false,
        [this, done = std::move(done)](base::Result<QByteArray> answer, QNetworkReply*) {
            if (!answer) {
                heardOfAChange(answer.error());
            }
            done(answer ? wakeTargetsFrom(answer.value()) : base::Result<QList<WakeTarget>>(answer.error()));
        },
        0, target.isEmpty(), false, target.isEmpty() ? Aim::none : Aim::byTarget);
}

void ServerClient::heardOfAChange(const base::Error& error)
{
    // (A question to a server named before is given up when another is named, and is told as one that was not
    // answered: no refusal of that one's comes here. Where it did, the wall would be asked for once more.)
    // (And "moved", the change of media's word from 0.3.2 on for another machine at the tile: the fourth re-check of
    // the outside review of 0.2.1, of n3.8.)
    if (error.code == "machine_changed" || error.code == "moved" || error.code == notWhereItWas) {
        emit wallToAskAgain();
    } else if (error.code == "input_changed") {
        emit statusToAskAgain();
    }
}

void ServerClient::heardItNames(quint64 word)
{
    m_namesHere = true;
    m_namedAsOf = m_wallsAsked;
    // (A server that names them reads `target` and `listed`: where this word was asked after its last word of its
    // version, that one is out of date, a server put to 0.4.0 since.)
    // It is a word of its version as fresh as this one: what names its machine need not ask it anew right after (the
    // sixth re-check of the outside review of 0.2.1, of t3.1, r3.1 and n3.3).
    if (word > m_versionAsOf) {
        m_versionAsOf = word;
        m_versionHeardAtMs = m_clock.elapsed();
        m_saysBeforeNaming = false;
        m_versionUnread = false;
        m_versionDoubted = m_versionDoubted && word < m_doubtedAsOf; // (r3.1, as askHealth)
    }
}

void ServerClient::noteWhereTheyAre(const QList<Machine>& machines)
{
    ++m_wallsNoted;
    QHash<QString, Tile> now;
    for (const Machine& machine : machines) {
        // (The same machine there as on the wall before: as it was. Another, or one there again after a wall that had
        // the tile no more, or another machine there between: there since this wall.)
        const QString picture = pictureOf(machine);
        const Tile before = m_tileIs.value(machine.id);
        now.insert(machine.id, before.picture == picture ? before : Tile{picture, m_wallsNoted});
    }
    m_tileIs = std::move(now);
}

void ServerClient::setView(const QString& machine, const QString& view, const QString& target,
                           std::function<void(base::Result<QString>)> done)
{
    if (refusesTheMark(this, target, done)) {
        return;
    }
    // (0.4.0: the PC the tile was at. One that names none goes to no server: sendOut.)
    const QJsonObject body{{u"view"_s, view}, {u"target"_s, target}};
    ask(
        [this, machine, said = QJsonDocument(body).toJson(QJsonDocument::Compact)] {
            return sent("PUT"_ba, asJson(request(ofMachine(machine, u"view"_s), answerWithinMs)), said);
        },
        largestAnswerBytes, false,
        [this, done = std::move(done)](const base::Result<QByteArray>& answer, QNetworkReply*) {
            if (!answer) {
                heardOfAChange(answer.error());
            }
            done(answer ? amtViewFrom(answer.value()) : base::Result<QString>(answer.error()));
        },
        0, target.isEmpty(), true, target.isEmpty() ? Aim::none : Aim::byTarget, false, machine);
}

// NOLINTNEXTLINE(performance-unnecessary-value-param): its own copy of the code, which is written over
void ServerClient::typeCode(const QString& machine, QString code, const QString& target, const QString& /*ownMark*/,
                            std::function<void(base::Result<void>)> done)
{
    const WipedOnLeaving overIt(code);
    if (refusesTheMark(this, target, done)) {
        return;
    }
    const auto said = std::make_shared<const SecretBody>(secretJson({{"code", code}, {"target", target}}));
    ask(
        [this, machine, said] {
            return sent("POST"_ba, asJson(request(ofMachine(machine, u"code"_s), codeWithinMs)), said->bytes(), said);
        },
        largestAnswerBytes, false,
        [this, of = m_serverTurn, done = std::move(done)](const base::Result<QByteArray>& answer,
                                                          QNetworkReply* reply) {
            if (answer) {
                if (QJsonDocument::fromJson(answer.value()).object().value("ok"_L1).toBool()) {
                    done({});
                    return;
                }
                // (A QKVM's yes to this reads as one: said by something else, and contact is lost, as in act.)
                lostContact(of);
                done(base::Error{unreachable, "qKVM said yes, and what it said with that is not understood."});
                return;
            }
            heardOfAChange(answer.error());
            // Only the server's own no is a no: whatever else came of a question that went leaves open whether the code
            // reached the KVM.
            if (reply != nullptr && reply->property("wentOut").toBool() && !reply->property("itsOwnWords").toBool()) {
                done(base::Error{answer.error().code,
                                 answer.error().message + " The code may have been used: type the next one."});
                return;
            }
            done(answer.error());
        },
        0, target.isEmpty(), true, target.isEmpty() ? Aim::none : Aim::byTarget, false, machine);
}

void ServerClient::askAlertPicture(const QString& machine, const QString& stamp,
                                   std::function<void(base::Result<QByteArray>)> done)
{
    // Only a stamp of the server's making goes into the address: digits, as many as it writes.
    static const QRegularExpression isStamp(u"\\A[0-9]{1,16}\\z"_s);
    if (!isStamp.match(stamp).hasMatch()) {
        QTimer::singleShot(0, this, [done = std::move(done)] {
            done(base::Error{"invalid", "That picture is not one the server names. Nothing was asked."});
        });
        return;
    }
    ask(
        [this, path = ofMachine(machine, u"alert-picture/"_s + stamp)] {
            // (What is too large or too slow of this one says nothing of who answers, as of a snapshot: pictureMark.)
            QNetworkRequest picture = request(path, m_pictureWithinMs);
            picture.setAttribute(pictureMark, true);
            return asked(picture);
        },
        largestPictureBytes, false,
        [this, of = m_serverTurn, done = std::move(done)](base::Result<QByteArray> answer, QNetworkReply* reply) {
            if (!answer) {
                done(answer.error());
                return;
            }
            // A picture is a picture, as a snapshot is one: what says otherwise was said by
            // something else, and contact is lost.
            base::Result<Snapshot> picture =
                snapshotFrom(std::move(answer).value(), reply->rawHeader("Content-Type"_ba), {});
            if (!picture) {
                lostContact(of);
                done(picture.error());
                return;
            }
            done(std::move(picture.value().picture));
        });
}

void ServerClient::askSnapshot(const QString& machine, int width, double mayBeOldSeconds, const QString& target,
                               std::function<void(base::Result<Snapshot>)> done)
{
    if (refusesTheMark(this, target, done)) {
        return;
    }
    QUrl path(ofMachine(machine, u"snapshot"_s));
    QUrlQuery query;
    query.addQueryItem(u"w"_s, QString::number(std::clamp(width, 1, 16384)));
    query.addQueryItem(u"age"_s, QString::number(std::clamp(mayBeOldSeconds, 0.0, 3600.0), 'f', 2));
    // (0.4.0: the machine the tile is at as the wall shown names it, where it names one; none as before.)
    if (!target.isEmpty()) {
        query.addQueryItem(u"target"_s, target);
    }
    path.setQuery(query);
    ask(
        [this, written = path.toString(QUrl::FullyEncoded)] {
            // (What is too large or too slow of this one says nothing of who answers: finish, by pictureMark.)
            QNetworkRequest picture = request(written, m_pictureWithinMs);
            picture.setAttribute(pictureMark, true);
            return asked(picture);
        },
        largestPictureBytes, false,
        [this, of = m_serverTurn, done = std::move(done)](base::Result<QByteArray> answer, QNetworkReply* reply) {
            if (!answer) {
                // (Of another machine at the tile by now: the wall is asked for again.)
                heardOfAChange(answer.error());
                done(answer.error());
                return;
            }
            // A picture is a picture. A QKVM answers this with one, which says what it is and
            // begins as that; a yes with anything else (a page, another program's words) was said
            // by something else: contact is lost.
            base::Result<Snapshot> snapshot = snapshotFrom(
                std::move(answer).value(), reply->rawHeader("Content-Type"_ba), reply->rawHeader("X-KVM-Signal"_ba));
            if (!snapshot) {
                lostContact(of);
            } else {
                // (A still kept between sessions, and how old it is: the tile says it.)
                readStill(snapshot.value(), reply->rawHeader("X-KVM-Still"_ba), reply->rawHeader("X-KVM-Age"_ba));
            }
            done(std::move(snapshot));
        },
        0, target.isEmpty(), false, target.isEmpty() ? Aim::none : Aim::byTarget);
}

base::Result<QByteArray> ServerClient::doneOrNot(base::Result<QByteArray> answer, const QNetworkReply* reply,
                                                 quint64 of, const std::function<bool(const QByteArray&)>& understood)
{
    // As act() reads what came back to something that was to be done: only the server's own no is a no.
    const int status = reply == nullptr ? 0 : reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool saidYes = status >= 200 && status < 300;
    if (answer) {
        if (understood(answer.value())) {
            return answer;
        }
        lostContact(of);
        return base::Error{unreachable, "qKVM said yes, and what it said with that is not understood."};
    }
    if (reply != nullptr && reply->property("tooLarge").toBool()) {
        return base::Error{unreachable, saidYes ? "qKVM said yes, and its answer was cut off: it is larger than is "
                                                  "taken."
                                                : "The answer was cut off, since it is larger than is taken: whether "
                                                  "it was a refusal is not known."};
    }
    if (status >= 500 && reply->property("notTheServers").toBool()) {
        return base::Error{unreachable, "qKVM did not answer: what stands before it reported an error (" +
                                            std::to_string(status) + ")."};
    }
    if (status == 500) {
        return itsOwnError(answer.error());
    }
    return answer.error();
}

void ServerClient::askMedia(const QString& machine, const QString& target,
                            std::function<void(base::Result<MediaList>)> done)
{
    if (refusesTheMark(this, target, done)) {
        return;
    }
    const QString path = ofMachineAt(machine, u"media"_s, target);
    ask([this, path] { return asked(request(path, mediaListWithinMs)); }, largestAnswerBytes, false,
        [this, named = !target.isEmpty(), done = std::move(done)](const base::Result<QByteArray>& answer,
                                                                  QNetworkReply*) {
            if (!answer) {
                heardOfAChange(answer.error());
                done(answer.error());
                return;
            }
            base::Result<MediaList> list = mediaListFrom(answer.value());
            // A list asked of the machine a server 0.4.0 names at the tile says the mark of the one it was made of, as
            // every server from 0.3.2 does: one that says none is not understood, as nothing picked from it could be
            // held to its machine (a change would go named by nothing, and is not sent: ask; the outside review of
            // 0.2.1, 3.7).
            if (list && named && list.value().listed.isEmpty()) {
                done(base::Error{MediaPlace::listedByNone,
                                 "The server answered in a way this program does not understand."});
                return;
            }
            done(std::move(list));
        },
        0, target.isEmpty(), false, target.isEmpty() ? Aim::none : Aim::byTarget);
}

void ServerClient::askUpload(const QString& machine,
                             std::function<void(base::Result<std::optional<MediaUploading>>)> done)
{
    ask([this, machine] { return asked(request(ofMachine(machine, u"media/upload"_s), answerWithinMs)); },
        largestAnswerBytes, false,
        [done = std::move(done)](const base::Result<QByteArray>& answer, QNetworkReply*) {
            done(answer ? uploadingFrom(answer.value()) : base::Result<std::optional<MediaUploading>>(answer.error()));
        });
}

void ServerClient::changeMedia(const QString& machine, const QString& path, const QByteArray& body, bool unnamed,
                               std::function<void(base::Result<MediaDone>)> done)
{
    ask([this, path, body] { return sent("POST"_ba, asJson(request(path, mediaWithinMs)), body); }, largestAnswerBytes,
        false,
        [this, of = m_serverTurn, done = std::move(done)](base::Result<QByteArray> answer, QNetworkReply* reply) {
            const base::Result<QByteArray> said =
                doneOrNot(std::move(answer), reply, of, [](const QByteArray& yes) { return mediaDoneFrom(yes).ok(); });
            if (!said) {
                // (Of another machine at the tile by now, or refused here as one that names none: the wall is asked
                // for again, as for any other call of a machine; the outside re-check of 0.2.1, n3.8.)
                heardOfAChange(said.error());
            }
            done(said ? mediaDoneFrom(said.value()) : base::Result<MediaDone>(said.error()));
        },
        0, unnamed, true, unnamed ? Aim::none : Aim::byListed, false, machine);
}

void ServerClient::mountMedia(const QString& machine, const MediaMount& mount,
                              std::function<void(base::Result<MediaDone>)> done)
{
    changeMedia(machine, ofMachine(machine, u"media"_s), mountBody(mount), mount.listed.isEmpty(), std::move(done));
}

void ServerClient::unmountMedia(const QString& machine, const QString& image, const QString& named,
                                const QString& listed, std::function<void(base::Result<MediaDone>)> done)
{
    changeMedia(machine, ofMachine(machine, u"media/unmount"_s), imageBody(image, named, listed), listed.isEmpty(),
                std::move(done));
}

void ServerClient::deleteMedia(const QString& machine, const QString& image, const QString& named,
                               const QString& listed, std::function<void(base::Result<MediaDone>)> done)
{
    changeMedia(machine, ofMachine(machine, u"media/delete"_s), imageBody(image, named, listed), listed.isEmpty(),
                std::move(done));
}

QByteArray ServerClient::mediaIdentity() const
{
    return QCryptographicHash::hash(m_address.toEncoded() + '\n' + m_session, QCryptographicHash::Sha256);
}

bool ServerClient::saidNothing(const base::Error& error) const
{
    return error.code == unreachable || error.code == "internal";
}

std::function<void()> ServerClient::uploadMedia(const QString& machine, const QString& name, const QString& named,
                                                const QString& listed, std::unique_ptr<QIODevice> image,
                                                std::function<void(base::Result<MediaUploaded>)> done)
{
    // Only from a file that is read at a place, whose length is known before a byte goes: what has none is not
    // taken (Qt would read all of it in first, to know how long it is). And read on a thread of its own, never on
    // this one, which sends it: Qt reads what it sends on the thread of its reply, and a read of a share that answers
    // slowly, or not at all, would hold everything here still (ReadAhead). One of those as it is; any other moved to
    // one.
    std::shared_ptr<QIODevice> file;
    if (qobject_cast<ReadAhead*>(image.get()) != nullptr) {
        file = std::move(image);
    } else {
        file = ReadAhead::of(std::move(image));
    }
    // (Held with the file, by the answer: what it says of reading it, where it is one that reads ahead.)
    const auto* reader = qobject_cast<const ReadAhead*>(file.get());
    const bool readable = file != nullptr && file->isOpen() && file->isReadable() && !file->isSequential();
    const qint64 size = readable ? file->size() - file->pos() : 0;
    std::optional<base::Error> refused;
    if (!readable) {
        refused = base::Error{"invalid", "An image is carried from a file."};
    } else if (size <= 0) {
        refused = base::Error{"invalid", "An empty file is no image."};
    } else if (size > mostUploadBytes) {
        refused = base::Error{"too_large", "An image carried through qKVM may be 16 GB at the most."};
    } else if (!isImageName(name)) {
        refused = base::Error{"invalid", imageNameRule};
    }
    if (refused) {
        QTimer::singleShot(0, this, [done = std::move(done), why = *refused] { done(why); });
        return [] {};
    }
    struct Carrying {
        bool stopped = false;
        QPointer<QNetworkReply> reply;
    };
    const auto carrying = std::make_shared<Carrying>();
    // (With the mark of the list it was picked from: one without it goes to no server, sendOut.)
    const QString path = ofMachine(machine, u"media/upload"_s) + u"?name="_s +
                         QString::fromLatin1(QUrl::toPercentEncoding(name)) + u"&machine="_s +
                         QString::fromLatin1(QUrl::toPercentEncoding(named)) + u"&listed="_s +
                         QString::fromLatin1(QUrl::toPercentEncoding(listed));
    ask(
        [this, path, file, size, carrying]() -> QNetworkReply* {
            // Stopped while it waited for contact: not begun (its question made and its stop queued to it a turn
            // later, whatever held this program's loop meanwhile let Qt send it, a small image whole: the second
            // re-check of the outside review of 0.2.1, r3.4). Told so a turn later (sendOut).
            if (carrying->stopped) {
                return nullptr;
            }
            QNetworkRequest question = request(path, m_uploadQuietMs);
            question.setHeader(QNetworkRequest::ContentTypeHeader, u"application/octet-stream"_s);
            QNetworkReply* reply = sentFrom(question, *file, size);
            // (The file is the reply's for as long as it is out, and ends with it on its thread: kept_with.h.)
            keptWith(*reply, file);
            reply->setProperty("wholeWithinMs", uploadWholeWithinMs);
            // (Once it has begun to go, Qt says that it went (sendOut), before all of it has: from then on it is not
            // taken back where contact is lost, as no POST that went is. Held by test_core_server_client_upload,
            // anUploadUnderWayGoesOnWhereContactIsLostByAnotherCall.)
            carrying->reply = reply;
            if (carrying->stopped) {
                // (A turn later: whoever waits for it hears that it was stopped.)
                reply->setProperty("stopped", true);
                QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
            }
            return reply;
        },
        largestAnswerBytes, false,
        [this, of = m_serverTurn, file, reader, carrying, done = std::move(done)](base::Result<QByteArray> answer,
                                                                                  QNetworkReply* reply) {
            if (!answer && answer.error().code == uploadStopped) {
                done(answer.error());
                return;
            }
            // Stopped while it waited for contact, and ended unsent (what answered then was no QKVM to send it to, or
            // not the server it was for): told as stopped, which is what the person did; nothing of it went either way
            // (the third re-check of the outside review of 0.2.1, t3.4).
            if (!answer && reply == nullptr && carrying->stopped) {
                done(base::Error{uploadStopped, "The upload was stopped before all of it had gone."});
                return;
            }
            // (Where its file could not be read on the way, that is why, whatever the line said of it after.)
            if (const QString failed = reader != nullptr ? reader->failure() : QString();
                !answer && !failed.isEmpty()) {
                done(base::Error{imageUnreadable,
                                 "The image could not be read on the way, and nothing more of it went: " +
                                     failed.toStdString()});
                return;
            }
            const base::Result<QByteArray> said =
                doneOrNot(std::move(answer), reply, of, [](const QByteArray& yes) { return uploadedFrom(yes).ok(); });
            if (!said) {
                heardOfAChange(said.error());
            }
            done(said ? uploadedFrom(said.value()) : base::Result<MediaUploaded>(said.error()));
        },
        0, listed.isEmpty(), true, listed.isEmpty() ? Aim::none : Aim::byListed, false, machine);
    return [carrying] {
        carrying->stopped = true;
        if (carrying->reply != nullptr && !carrying->reply->isFinished()) {
            carrying->reply->setProperty("stopped", true);
            carrying->reply->abort();
        }
    };
}
} // namespace qkvm::core
