#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QByteArrayList>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QMetaEnum>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QSignalSpy>
#include <QSslCertificate>
#include <QSslCipher>
#include <QSslSocket>
#include <QStandardPaths>
#include <QString>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QUuid>

#include <qkvm/base/result.h>
#include <qkvm/core/amt_answers.h>
#include <qkvm/core/amt_asker.h>
#include <qkvm/core/amt_device.h>
#include <qkvm/core/amt_identity.h>
#include <qkvm/core/amt_screen.h>
#include <qkvm/core/device_line.h>
#include <qkvm/core/kvm_probe.h>
#include <qkvm/core/own_device.h>
#include <qkvm/core/server_types.h>
#include <qkvm/core/setup_overrides.h>
#include <qkvm/core/sign_in_pacing.h>
#include <qkvm/core/tls.h>
#include <qkvm/core/wiped.h>

#include "amt_by_hand.h"

// Windows' own headers; the first has to come first.
#include <windows.h>

#include <wincred.h>

// The step 6 kit (docs/amt-step6.md): the program's own AMT code pointed at a real PC's Intel AMT engine, and what the
// engine does written down item by item, for the design's step 6 (docs/amt-design.md section 5) and the review items
// left to it (R3, R4, R26, N6, amt5's L3, amt7's list). It runs against a real engine only where the environment names
// a PC (QKVM_AMT_REAL=<address>). The account and its password come from the Windows Credential Manager record
// qkvm-amt-trial/<address> of whoever runs it, which the owner makes with cmdkey: never from a command line or the
// environment, and the password is never written anywhere. It reads only, unless one act is named (QKVM_AMT_REAL_ACT),
// and then sends that act's command alone. Every question and answer goes to a trace folder (QKVM_AMT_REAL_TRACE), each
// nonce, cnonce, Digest answer and opaque written as a short hash of it, never as it is.
//
// What it asks by hand goes over the program's own line (DeviceLine, raw: TLS held to the pinned certificate by the
// program's own rule, or plain), signed by the program's own Digest (amt::answerTo), and is read by the program's own
// reader (amt::soapOf, amt::numberSaid); HTTP's few lines around it are said here, so that the trace shows exactly what
// went and came. The probe, the identity, the look and every act go through the program's own classes (KvmProbe,
// AmtIdentity, AmtDevice).
//
// The same kit runs in every build against two stand-in engines (amt_by_hand.h) on this PC's loopback address: every
// read runs, the trace holds no secret, nothing acts unnamed, and each act sends its one command.
using namespace Qt::StringLiterals;
namespace base = qkvm::base;
namespace core = qkvm::core;
namespace amt = qkvm::core::amt;
using core::AmtDevice;
using namespace qkvm::core::testing;

namespace {

// --- What the kit is told ------------------------------------------------------------------------------------------

// The owner's record of the account, under the PC's address: made by cmdkey, read here, never written here.
QString recordOf(const QString& host)
{
    return u"qkvm-amt-trial/"_s + host;
}

// The acts, one a run, and none unless named.
const QStringList& actNames()
{
    static const QStringList names{u"power_on"_s,   u"power_off"_s, u"power_cut"_s, u"reset"_s,
                                   u"bios_setup"_s, u"kvm_on"_s,    u"session"_s,   u"wrong_password"_s};
    return names;
}

// Whether what was said names one act, exactly as it is named, and nothing beside it.
bool isOneAct(const QString& said)
{
    return actNames().contains(said);
}

// Whether a text is a PC's address or name alone: no scheme, port, path or anything else beside it.
bool isAHost(const QString& said)
{
    if (said.isEmpty() || said.size() > 253 || said.contains(u'/') || said.contains(u'@') || said.contains(u' ')) {
        return false;
    }
    if (said.contains(u':')) {
        return QHostAddress(said).protocol() == QAbstractSocket::IPv6Protocol;
    }
    QUrl url;
    url.setScheme(u"https"_s);
    url.setHost(said, QUrl::StrictMode);
    return url.isValid() && !url.host().isEmpty();
}

// The certificate fingerprint the owner checked (QKVM_AMT_REAL_PIN), as 64 hex digits, colons and blanks allowed
// between them; empty where it is none.
QByteArray pinFrom(const QString& said)
{
    QString digits = said;
    digits.remove(u':').remove(u' ');
    static const QRegularExpression hex(u"\\A[0-9A-Fa-f]{64}\\z"_s);
    if (!hex.match(digits).hasMatch()) {
        return {};
    }
    return QByteArray::fromHex(digits.toLatin1());
}

// The account and its password, as the owner's record holds them: the password in characters of its own, written over
// when this goes.
struct Account {
    QString user;
    core::SecretText password;
};

// The record qkvm-amt-trial/<host> of whoever runs the kit (a generic one, as cmdkey makes it), or why there is none.
base::Result<Account> accountFrom(const QString& host)
{
    const QString name = recordOf(host);
    const QString howTo = u"Make it with: cmdkey /generic:"_s + name +
                          u" /user:<the engine's account> /pass (cmdkey asks for the password; docs/amt-step6.md)."_s;
    const std::wstring target = name.toStdWString();
    PCREDENTIALW entry = nullptr;
    if (CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &entry) == FALSE || entry == nullptr) {
        const DWORD error = GetLastError();
        const QString why =
            error == ERROR_NOT_FOUND
                ? u"There is no record "_s + name + u" in this Windows account's Credential Manager. "_s
                : u"Windows did not hand over the record "_s + name + u" (error "_s + QString::number(error) + u"). "_s;
        return base::Error{"no_record", (why + howTo).toStdString()};
    }
    const std::unique_ptr<CREDENTIALW, decltype(&CredFree)> handedOver(entry, &CredFree);
    Account account;
    account.user = entry->UserName == nullptr ? QString() : QString::fromWCharArray(entry->UserName);
    // The password as cmdkey keeps what is typed, its UTF-16: copied out of Windows' memory and written over there
    // (takenOut), then into characters of its own (SecretText); each copy on the way is written over.
    QByteArray bytes = core::takenOut(entry->CredentialBlob, entry->CredentialBlobSize, 1024);
    const core::WipedOnLeaving wipedBytes(bytes);
    const bool whole = bytes.size() % 2 == 0;
    QString text(reinterpret_cast<const QChar*>(bytes.constData()), bytes.size() / 2);
    account.password = core::SecretText::takenFrom(text);
    if (account.user.isEmpty() || account.password.isEmpty() || !whole) {
        return base::Error{"no_record",
                           (u"The record "_s + name + u" holds no user or no password. "_s + howTo).toStdString()};
    }
    return base::Result<Account>(std::move(account));
}

// --- The trace: what went and came, and nothing secret ---------------------------------------------------------------

// How a secret is written in a trace: '#' and the first 8 hex digits of its SHA-256, enough to tell one from another
// and to see where the same one comes again, and nothing of it.
QByteArray tagOf(QByteArrayView secret)
{
    return '#' + QCryptographicHash::hash(secret, QCryptographicHash::Sha256).toHex().left(8);
}

// The fields of a Digest header (a challenge, an answer to one, Authentication-Info) whose values are secrets or open
// the way to one: the nonces, the answer, the opaque.
const QRegularExpression& digestSecretField()
{
    static const QRegularExpression field(
        u"\\b(nonce|cnonce|response|opaque|nextnonce|rspauth)\\s*=\\s*(\"[^\"]*\"|[^,\\s\"]*)"_s,
        QRegularExpression::CaseInsensitiveOption);
    return field;
}

QString unquoted(const QString& value)
{
    return value.startsWith(u'"') && value.size() >= 2 ? value.mid(1, value.size() - 2) : value;
}

// Each such value in a header, without its quotes.
QList<QByteArray> digestSecretsIn(const QByteArray& header)
{
    QList<QByteArray> found;
    QRegularExpressionMatchIterator each = digestSecretField().globalMatch(QString::fromLatin1(header));
    while (each.hasNext()) {
        const QString value = unquoted(each.next().captured(2));
        if (!value.isEmpty()) {
            found.append(value.toLatin1());
        }
    }
    return found;
}

// The header with each such value written as its tag.
QByteArray withDigestHidden(const QByteArray& header)
{
    const QString text = QString::fromLatin1(header);
    QString made;
    qsizetype from = 0;
    QRegularExpressionMatchIterator each = digestSecretField().globalMatch(text);
    while (each.hasNext()) {
        const QRegularExpressionMatch match = each.next();
        made += text.mid(from, match.capturedStart(2) - from);
        const QString value = match.captured(2);
        const QString tag = QString::fromLatin1(tagOf(unquoted(value).toLatin1()));
        made += value.startsWith(u'"') ? u"\""_s + tag + u"\""_s : tag;
        from = match.capturedEnd(2);
    }
    made += text.mid(from);
    return made.toLatin1();
}

// An answer of the engine's, as it came: its status line and headers (in order), its body; and how long it took.
struct Answer {
    int status = 0;
    QByteArray reason;
    QList<std::pair<QByteArray, QByteArray>> headers;
    QByteArray head;
    QByteArray body;
    qint64 tookMs = 0;

    QByteArray header(QByteArrayView name) const
    {
        QByteArrayList found;
        for (const std::pair<QByteArray, QByteArray>& one : headers) {
            if (one.first.compare(name, Qt::CaseInsensitive) == 0) {
                found.append(one.second);
            }
        }
        return found.join(", ");
    }
    bool saysClose() const { return header("Connection").toLower().contains("close"); }
};

// A whole HTTP answer at the front of what came, taken off it; none while it is not whole yet (by its Content-Length,
// its chunks, or, where it gives neither, the line's end).
std::optional<Answer> takeAnswer(QByteArray& came, bool ended)
{
    const qsizetype headEnd = came.indexOf("\r\n\r\n");
    if (headEnd < 0) {
        return std::nullopt;
    }
    Answer made;
    made.head = came.left(headEnd);
    const QByteArrayList lines = made.head.split('\n');
    const QByteArrayList status = lines.value(0).trimmed().split(' ');
    made.status = status.value(1).toInt();
    made.reason = status.mid(2).join(' ');
    for (qsizetype at = 1; at < lines.size(); ++at) {
        const QByteArray& line = lines.at(at);
        const qsizetype colon = line.indexOf(':');
        if (colon > 0) {
            made.headers.append({line.left(colon).trimmed(), line.mid(colon + 1).trimmed()});
        }
    }
    const qsizetype bodyAt = headEnd + 4;
    qsizetype used = 0;
    if (made.header("Transfer-Encoding").toLower().contains("chunked")) {
        qsizetype at = bodyAt;
        for (;;) {
            const qsizetype sizeEnd = came.indexOf("\r\n", at);
            if (sizeEnd < 0) {
                return std::nullopt;
            }
            bool isNumber = false;
            const qsizetype size = came.mid(at, sizeEnd - at).split(';').value(0).trimmed().toLongLong(&isNumber, 16);
            if (!isNumber || size < 0) {
                made.body += came.mid(at);
                used = came.size();
                break;
            }
            if (size == 0) {
                const qsizetype end = came.indexOf("\r\n\r\n", sizeEnd);
                if (end < 0) {
                    return std::nullopt;
                }
                used = end + 4;
                break;
            }
            if (came.size() < sizeEnd + 2 + size + 2) {
                return std::nullopt;
            }
            made.body += came.mid(sizeEnd + 2, size);
            at = sizeEnd + 2 + size + 2;
        }
    } else if (const QByteArray length = made.header("Content-Length"); !length.isEmpty()) {
        const qsizetype size = length.toLongLong();
        if (came.size() < bodyAt + size) {
            return std::nullopt;
        }
        made.body = came.mid(bodyAt, size);
        used = bodyAt + size;
    } else if (ended) {
        made.body = came.mid(bodyAt);
        used = came.size();
    } else {
        return std::nullopt;
    }
    came.remove(0, used);
    return made;
}

// Where a run writes what it saw, in a folder of its own: trace.log (every question and answer whole, the program's own
// log lines, with times) and findings.txt (a line an item: what was seen, and what it means for the code). Each nonce,
// cnonce, Digest answer and opaque in a header is written as its tag; and whatever the kit knows to be secret (the
// password, every one of those it saw) that is still in a line as it is written is written as its tag too, and counted
// (caught): a net behind the first rule.
class Trace {
public:
    explicit Trace(QString folder) : m_folder(std::move(folder))
    {
        m_clock.start();
        m_log.setFileName(m_folder + u"/trace.log"_s);
        m_findings.setFileName(m_folder + u"/findings.txt"_s);
        const QIODevice::OpenMode mode = QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text;
        m_open = QDir().mkpath(m_folder) && m_log.open(mode) && m_findings.open(mode);
    }
    Trace(const Trace&) = delete;
    Trace& operator=(const Trace&) = delete;
    Trace(Trace&&) = delete;
    Trace& operator=(Trace&&) = delete;
    ~Trace() = default;

    bool isOpen() const { return m_open; }
    const QString& folder() const { return m_folder; }

    void knowSecret(QByteArrayView secret)
    {
        if (secret.isEmpty()) {
            return;
        }
        const QByteArray tag = tagOf(secret);
        const QMutexLocker held(&m_mutex);
        if (m_known.contains(tag)) {
            return;
        }
        m_known.insert(tag);
        m_secrets.push_back(core::SecretBytes::copyOf(secret));
    }
    void knowPassword(QStringView password)
    {
        std::optional<core::SecretBytes> utf8 = core::SecretBytes::utf8Of(password);
        if (!utf8 || utf8->size() == 0) {
            return;
        }
        const QMutexLocker held(&m_mutex);
        m_secrets.push_back(std::move(*utf8));
    }
    // The net: every secret known written as its tag, each one counted.
    QByteArray hidden(QByteArray text)
    {
        const QMutexLocker held(&m_mutex);
        for (const core::SecretBytes& secret : m_secrets) {
            const QByteArrayView view = secret.view();
            const qsizetype times = view.isEmpty() ? 0 : text.count(view);
            if (times > 0) {
                m_caught += times;
                text.replace(view, tagOf(view));
            }
        }
        return text;
    }
    qsizetype caught() const
    {
        const QMutexLocker held(&m_mutex);
        return m_caught;
    }

    void write(const QByteArray& text)
    {
        const QByteArray shown = hidden(text);
        const QByteArray stamp = '[' + QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toLatin1() + " +" +
                                 QByteArray::number(m_clock.elapsed()) + " ms] ";
        const QMutexLocker held(&m_mutex);
        m_log.write(stamp + shown + '\n');
        m_log.flush();
    }
    void note(const QString& text) { write(text.toUtf8()); }

    int nextLine() { return ++m_lines; }
    // A question as it went on a line: its head with each Digest secret as its tag, and its body.
    int question(int line, const QString& what, const QByteArray& request)
    {
        const int number = ++m_exchanges;
        const qsizetype split = request.indexOf("\r\n\r\n");
        const QByteArray head = split < 0 ? request : request.left(split);
        const QByteArray body = split < 0 ? QByteArray() : request.mid(split + 4);
        write('#' + QByteArray::number(number) + " line " + QByteArray::number(line) + " > " + what.toUtf8() + '\n' +
              withDigestHidden(head) + "\n\n" + body);
        return number;
    }
    void answer(int number, int line, const Answer& came)
    {
        write('#' + QByteArray::number(number) + " line " + QByteArray::number(line) + " < " +
              QByteArray::number(came.status) + " in " + QByteArray::number(came.tookMs) + " ms\n" +
              withDigestHidden(came.head) + "\n\n" + came.body);
    }
    void nothing(int number, int line, const QString& why)
    {
        write('#' + QByteArray::number(number) + " line " + QByteArray::number(line) + " < nothing: " + why.toUtf8());
    }

    // An item: what was seen, and what it means for the code.
    void finding(const QString& item, const QString& value, const QString& meaning)
    {
        const QByteArray said = hidden((item + u": "_s + value + u" | "_s + meaning).toUtf8());
        const QString shownValue = QString::fromUtf8(hidden(value.toUtf8()));
        {
            const QMutexLocker held(&m_mutex);
            m_found.insert(item, shownValue);
            m_said.append(QString::fromUtf8(said));
            m_findings.write(said + '\n');
            m_findings.flush();
        }
        write("finding " + said);
    }
    bool has(const QString& item) const
    {
        const QMutexLocker held(&m_mutex);
        return m_found.contains(item);
    }
    QString valueOf(const QString& item) const
    {
        const QMutexLocker held(&m_mutex);
        return m_found.value(item, u"(no finding)"_s);
    }
    QStringList findings() const
    {
        const QMutexLocker held(&m_mutex);
        return m_said;
    }

private:
    QString m_folder;
    QFile m_log;
    QFile m_findings;
    QElapsedTimer m_clock;
    mutable QMutex m_mutex;
    std::vector<core::SecretBytes> m_secrets;
    QSet<QByteArray> m_known;
    qsizetype m_caught = 0;
    std::atomic<int> m_exchanges{0};
    std::atomic<int> m_lines{0};
    QHash<QString, QString> m_found;
    QStringList m_said;
    bool m_open = false;
};

// While a run is traced, the program's own log lines go into its trace through its net, and on to the handler before
// (Qt Test's) as the net left them.
std::atomic<Trace*> routedTo{nullptr};
QtMessageHandler handlerBefore = nullptr;

void routed(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    Trace* const trace = routedTo.load();
    QString shown = message;
    if (trace != nullptr) {
        const QByteArray hiddenText = trace->hidden(message.toUtf8());
        trace->write("log " + hiddenText);
        shown = QString::fromUtf8(hiddenText);
    }
    if (handlerBefore != nullptr) {
        handlerBefore(type, context, shown);
    }
}

class Routing {
public:
    explicit Routing(Trace& trace)
    {
        routedTo.store(&trace);
        handlerBefore = qInstallMessageHandler(routed);
    }
    ~Routing()
    {
        qInstallMessageHandler(handlerBefore);
        routedTo.store(nullptr);
    }
    Routing(const Routing&) = delete;
    Routing& operator=(const Routing&) = delete;
    Routing(Routing&&) = delete;
    Routing& operator=(Routing&&) = delete;
};

// --- Where the engine is, and the times the kit gives it -------------------------------------------------------------

QUrl urlOf(const QString& scheme, const QString& host, quint16 port)
{
    QUrl made;
    made.setScheme(scheme);
    made.setHost(host);
    made.setPort(port);
    return made;
}

// One PC's engine: its TLS port and its redirection port beside it, its plain port and its redirection port beside
// that; which way the signed questions go; and the certificate fingerprint the owner checked (QKVM_AMT_REAL_PIN), which
// every TLS line is held to (none: nothing signed goes over TLS).
struct Place {
    QString host;
    quint16 tlsPort = 16993;
    quint16 tlsRedirection = 16995;
    quint16 plainPort = 16992;
    quint16 plainRedirection = 16994;
    bool plain = false;
    QByteArray pin;

    QUrl tlsAddress() const { return urlOf(u"https"_s, host, tlsPort); }
    QUrl plainAddress() const { return urlOf(u"http"_s, host, plainPort); }
    QUrl address() const { return plain ? plainAddress() : tlsAddress(); }
};

// How long the kit waits for each thing: a real engine's times by default, short ones for the stand-in.
struct Waits {
    int lineMs = 6000;     // a line let in
    int answerMs = 30'000; // an answer whole (the engine's own OperationTimeout is 30 s)
    int lingerMs = 3000;   // after a 401, whether the engine closes its line (R3, R4)
    int tcpMs = 5000;
    int probeMs = 60'000;
    int mostNonceUses = 64;
    int mostPages = 16;
    int pollMs = 2000;
    int powerWatchMs = 90'000;
    int gracefulWatchMs = 240'000;
    int setupWatchMs = 300'000;
    int setupPollMs = 5000;
    int stillWithinMs = 90'000;
    int sessionEndMs = 30'000;
    int afterWrongMs = 5000;
    int actWithinMs = 180'000;
    int lookWithinMs = 90'000;
};

// The program's own times for its classes, and the pacing and the setup note they keep: each of the kit's own, in
// memory, never the program's files.
struct Program {
    core::AmtAsker::Pace pace;
    AmtDevice::Times times;
};

void pause(int ms)
{
    static_cast<void>(turnUntil([] { return false; }, ms));
}

QString endName(core::DeviceLine::End why)
{
    return QString::fromLatin1(QMetaEnum::fromType<core::DeviceLine::End>().valueToKey(static_cast<int>(why)));
}

// One line of the kit's own to the engine, over the program's DeviceLine (raw: over TLS held to the pinned certificate
// by the program's own rule, or plain), with HTTP/1.1 said and read here by hand, so that what is written is exactly
// what went. Whether the engine ended the line, and when, is told (R3, R4). `at`: held to that one address
// (DeviceLine::Where::at), not to wherever the host is found.
class RawLine {
public:
    RawLine(const QUrl& address, const QByteArray& pin, int lineNumber, int letInWithinMs,
            const QHostAddress& at = QHostAddress())
        : m_number(lineNumber), m_plain(address.scheme() == u"http"_s)
    {
        m_clock.start();
        core::DeviceLine::Where where;
        where.address = address;
        where.at = at;
        where.knownByCertificate = !pin.isEmpty();
        where.certificate = pin;
        core::DeviceLine::Limits limits;
        limits.letInWithinMs = letInWithinMs;
        limits.mostBytesASecond = qint64{8} * 1024 * 1024;
        m_line = std::make_unique<core::DeviceLine>(std::move(where), limits);
        m_line->receiveRaw();
        QObject::connect(m_line.get(), &core::DeviceLine::letIn, m_line.get(), [this] { m_in = true; });
        QObject::connect(m_line.get(), &core::DeviceLine::bytesCame, m_line.get(),
                         [this](const QByteArray& bytes) { m_came += bytes; });
        QObject::connect(m_line.get(), &core::DeviceLine::ended, m_line.get(), [this](core::DeviceLine::End why) {
            m_ended = why;
            m_endedAtMs = m_clock.elapsed();
        });
    }
    RawLine(const RawLine&) = delete;
    RawLine& operator=(const RawLine&) = delete;
    RawLine(RawLine&&) = delete;
    RawLine& operator=(RawLine&&) = delete;
    ~RawLine() = default;

    int number() const { return m_number; }
    bool isUp() const { return m_in && !m_ended; }
    QHostAddress reached() const { return m_line->reached(); }
    bool open(int withinMs)
    {
        m_line->open();
        static_cast<void>(turnUntil([this] { return m_in || m_ended.has_value(); }, withinMs));
        return isUp();
    }
    // A question, and its whole answer within `withinMs`; none where none came whole (why says why).
    std::optional<Answer> exchange(const QByteArray& request, int withinMs)
    {
        if (!isUp()) {
            return std::nullopt;
        }
        m_came.clear();
        const bool said = m_plain ? m_line->askBytes(request) : m_line->sayBytes(request);
        if (!said) {
            return std::nullopt;
        }
        QElapsedTimer took;
        took.start();
        std::optional<Answer> made;
        static_cast<void>(turnUntil(
            [this, &made] {
                made = takeAnswer(m_came, m_ended.has_value());
                return made.has_value() || m_ended.has_value();
            },
            withinMs));
        if (!made && m_ended) {
            made = takeAnswer(m_came, true);
        }
        if (made) {
            made->tookMs = took.elapsed();
            m_answeredAtMs = m_clock.elapsed();
        }
        return made;
    }
    // Whether the engine ends the line within `ms` (from now): it stood until then otherwise.
    bool endsWithin(int ms)
    {
        return turnUntil([this] { return m_ended.has_value(); }, ms);
    }
    // How long after its last answer the engine ended it.
    qint64 endedAfterAnswerMs() const { return m_endedAtMs - m_answeredAtMs; }
    QString why() const
    {
        if (m_ended) {
            return u"the line ended ("_s + endName(*m_ended) + u") "_s + QString::number(m_endedAtMs) +
                   u" ms after it was asked for"_s;
        }
        if (!m_in) {
            return u"the line was not let in"_s;
        }
        return u"no whole answer in time"_s;
    }

private:
    QElapsedTimer m_clock;
    QByteArray m_came;
    std::optional<core::DeviceLine::End> m_ended;
    qint64 m_endedAtMs = 0;
    qint64 m_answeredAtMs = 0;
    int m_number = 0;
    bool m_plain = false;
    bool m_in = false;
    // (Last, so that it goes first: what it says as it goes finds everything above still there.)
    std::unique_ptr<core::DeviceLine> m_line;
};

// A WS-Management question as it goes: POST to /wsman, with the Authorization given (none: asked without the password).
QByteArray requestOf(const QUrl& address, const QByteArray& envelope, const QByteArray& authorization)
{
    QByteArray made = "POST " + QByteArray(amt::wsman) + " HTTP/1.1\r\nHost: " + address.authority().toUtf8() +
                      "\r\nContent-Type: " + QByteArray(amt::soapKind) +
                      "\r\nContent-Length: " + QByteArray::number(envelope.size()) + "\r\n";
    if (!authorization.isEmpty()) {
        made += "Authorization: " + authorization + "\r\n";
    }
    return made + "\r\n" + envelope;
}

// A question on a line, written into the trace with its answer: every Digest secret of both known to the net first.
std::optional<Answer> tracedExchange(RawLine& line, const QByteArray& request, const QString& what, Trace& trace,
                                     QList<Answer>& seen, int withinMs)
{
    const qsizetype split = request.indexOf("\r\n\r\n");
    for (const QByteArray& secret : digestSecretsIn(split < 0 ? request : request.left(split))) {
        trace.knowSecret(secret);
    }
    const int number = trace.question(line.number(), what, request);
    std::optional<Answer> came = line.exchange(request, withinMs);
    if (!came) {
        trace.nothing(number, line.number(), line.why());
        return came;
    }
    for (const std::pair<QByteArray, QByteArray>& header : came->headers) {
        for (const QByteArray& secret : digestSecretsIn(header.second)) {
            trace.knowSecret(secret);
        }
    }
    trace.answer(number, line.number(), *came);
    seen.append(*came);
    return came;
}

// What came of one question.
struct Asked {
    bool answered = false; // an answer came whole
    int status = 0;
    Answer answer;
    bool isSoap = false; // ...and the program's reader took it (amt::soapOf)
    amt::Soap soap;
    QString soapError;       // why it did not
    bool stale = false;      // a 401 on the way said the nonce ran out
    bool usedBefore = false; // a 401 to a signed question under a nonce taken before
    int challenges = 0;      // 401s met on the way, each handing out another nonce
    int line = 0;
    QByteArray nonceTag; // the nonce it was signed under, as its tag
    QString error;       // why nothing worth reading came; empty where something did

    bool ok() const { return error.isEmpty() && isSoap && !soap.isFault && status == 200; }
};

// WS-Management questions over lines of the kit's own, signed as the program signs (amt::answerTo, each use of a nonce
// counted one higher), every question and answer in the trace. Over plain HTTP a signed question goes only on the line
// that was asked without the password, or, right behind a 401 that closed its line, once on a line made anew to the
// address that line reached (T1, as the program does since step 6); over TLS on any line once there is a challenge. A
// 401 that says the nonce ran out is answered once more; a plain 401 to a nonce taken before is answered once more,
// with the nonce it hands out; a plain 401 to a fresh nonce is the password refused, and nothing signed goes after it:
// no more than one refused try in a run. Nothing goes with the password where what answers does not say it is an
// engine (M1).
class Wsman {
public:
    Wsman(Place place, const Account& account, Trace& trace, const Waits& waits, QList<Answer>& seen)
        : m_place(std::move(place)), m_account(account), m_trace(trace), m_waits(waits), m_seen(seen)
    {}
    Wsman(const Wsman&) = delete;
    Wsman& operator=(const Wsman&) = delete;
    Wsman(Wsman&&) = delete;
    Wsman& operator=(Wsman&&) = delete;
    ~Wsman() = default;

    bool refused() const { return m_refused; }
    bool signedIn() const { return m_signedIn; }
    bool hasChallenge() const { return m_challenge.has_value(); }
    RawLine* line() const { return m_line.get(); }
    void dropLine() { m_line.reset(); }

    // A question without the password on the line in hand (a new one where none stands), as the program asks first:
    // its 401's challenge is taken, its count starting again.
    Asked renew(const QString& what)
    {
        if (!lineUp()) {
            Asked none;
            none.error = m_lineWhy;
            return none;
        }
        Asked asked = send(amt::getOf(amt::generalSettings), what, false, std::nullopt);
        if (asked.error.isEmpty() && asked.status != 401) {
            asked.error = u"answered "_s + QString::number(asked.status) +
                          u" to a question without the password, not 401: no password goes"_s;
        } else if (asked.error.isEmpty() && !m_challenge) {
            asked.error = u"a 401 with no Digest challenge the program answers: no password goes"_s;
        } else if (asked.error.isEmpty() && m_notAnEngine) {
            asked.error = notAnEngine();
        }
        return asked;
    }
    // One signed question under the nonce in hand, on the line in hand, and nothing more: no 401 is answered (the
    // nonce's lifetime, a nonce across lines, the one wrong password). `password`: another than the account's.
    Asked once(const QByteArray& envelope, const QString& what, std::optional<QStringView> password = std::nullopt)
    {
        Asked none;
        if (m_refused || m_notAnEngine) {
            none.error = m_refused ? refusedWords() : notAnEngine();
            return none;
        }
        if (m_place.plain && !lineForTheSigned()) {
            none.error = onItsLineWords();
            return none;
        }
        if (!lineUp()) {
            none.error = m_lineWhy;
            return none;
        }
        return send(envelope, what, true, password);
    }
    // A question signed in for as the program does it.
    Asked ask(const QByteArray& envelope, const QString& what)
    {
        Asked last;
        int challenges = 0;
        bool stale = false;
        bool againAfterAUsedNonce = false;
        for (int round = 0; round < 4; ++round) {
            if (m_refused || m_notAnEngine) {
                last.error = m_refused ? refusedWords() : notAnEngine();
                break;
            }
            if (!m_challenge || (m_place.plain && !lineForTheSigned())) {
                const Asked first = renew(what + u", asked without the password first"_s);
                if (!first.error.isEmpty()) {
                    last = first;
                    break;
                }
                if (m_place.plain && !lineForTheSigned()) {
                    last.error = onItsLineWords();
                    break;
                }
            } else if (!lineUp()) {
                // (Over TLS the nonce in hand goes on a new line as it is, as the program's own does.)
                last.error = m_lineWhy;
                break;
            }
            last = send(envelope, what, true, std::nullopt);
            if (!last.answered) {
                // (Its line ended under it: asked once more on a new line, as the program asks a question whose line
                // fell.)
                m_line.reset();
                continue;
            }
            if (last.status != 401) {
                break;
            }
            ++challenges;
            stale = stale || last.stale;
            if (m_notAnEngine) {
                continue;
            }
            if (!m_challenge) {
                last.error = u"a 401 to a signed question with no challenge the program answers"_s;
                break;
            }
            if (last.stale) {
                continue;
            }
            if (last.usedBefore && !againAfterAUsedNonce) {
                againAfterAUsedNonce = true;
                continue;
            }
            m_refused = true;
            last.error = refusedWords();
            break;
        }
        last.challenges = challenges;
        last.stale = stale;
        if (last.error.isEmpty() && (!last.answered || last.status == 401)) {
            last.error = u"no answer to it after its tries"_s;
        }
        return last;
    }

private:
    static QString refusedWords()
    {
        return u"the engine refused the record's password: nothing signed goes any more"_s;
    }
    static QString notAnEngine()
    {
        return u"what answered does not say it is an engine (its Server header, its realm): no password goes (M1)"_s;
    }
    static QString onItsLineWords()
    {
        return u"over plain HTTP a signed question goes only on the line asked without the password, or right behind "
               u"its 401 on a line made anew to the address that line reached (T1)"_s;
    }

    // Over plain HTTP, the line a signed question goes on: the one its challenge came on, where that stands and its 401
    // did not say it closes; or, right behind that 401 (nothing asked since), once a line made anew held to the very
    // address its line reached, as the program's question that answers it (DeviceAsker::Ask::anewToItsPeer). False
    // where it goes on none.
    bool lineForTheSigned()
    {
        if (m_line && m_line->isUp() && m_line->number() == m_challengeLine && !m_challengeCloses) {
            return true;
        }
        if (!m_justChallenged || m_challengeAt.isNull()) {
            return false;
        }
        m_justChallenged = false;
        m_line = std::make_unique<RawLine>(m_place.address(), QByteArray(), m_trace.nextLine(), m_waits.lineMs,
                                           m_challengeAt);
        const QString named = u"line "_s + QString::number(m_line->number()) + u" to "_s +
                              m_place.address().toString() + u", held to "_s + m_challengeAt.toString() +
                              u" (right behind the 401 of line "_s + QString::number(m_challengeLine) + u")"_s;
        m_trace.note(named + u": asked for"_s);
        if (!m_line->open(m_waits.lineMs)) {
            m_lineWhy = named + u": "_s + m_line->why();
            m_trace.note(m_lineWhy);
            return false;
        }
        m_trace.note(named + u": let in"_s);
        m_challengeLine = m_line->number();
        m_challengeCloses = false;
        return true;
    }

    bool lineUp()
    {
        if (m_line && m_line->isUp()) {
            return true;
        }
        m_line = std::make_unique<RawLine>(m_place.address(), m_place.plain ? QByteArray() : m_place.pin,
                                           m_trace.nextLine(), m_waits.lineMs);
        const QString named = u"line "_s + QString::number(m_line->number()) + u" to "_s + m_place.address().toString();
        m_trace.note(named + u": asked for"_s);
        if (m_line->open(m_waits.lineMs)) {
            m_trace.note(named + u": let in"_s);
            return true;
        }
        m_lineWhy = named + u": "_s + m_line->why();
        m_trace.note(m_lineWhy);
        return false;
    }

    Asked send(const QByteArray& envelope, const QString& what, bool signedOne, std::optional<QStringView> password)
    {
        Asked asked;
        asked.line = m_line->number();
        QByteArray authorization;
        const core::WipedOnLeaving wipedAuthorization(authorization);
        QString label = what;
        if (signedOne) {
            if (!m_challenge) {
                asked.error = u"no challenge to sign under"_s;
                return asked;
            }
            const amt::Challenge& challenge = *m_challenge;
            ++m_count;
            asked.nonceTag = tagOf(challenge.nonce);
            authorization = amt::answerTo(challenge, m_count, m_account.user,
                                          password.value_or(m_account.password.view()), "POST", amt::wsman);
            label += u" (signed: nc "_s + QString::number(m_count) + u" under nonce "_s +
                     QString::fromLatin1(asked.nonceTag) + (password ? u", another password"_s : QString()) + u")"_s;
        } else {
            label += u" (without the password)"_s;
        }
        QByteArray request = requestOf(m_place.address(), envelope, authorization);
        const core::WipedOnLeaving wipedRequest(request);
        const bool usedBefore = signedOne && m_accepted > 0;
        m_justChallenged = false; // (whatever is asked takes the turn of the 401 before it)
        std::optional<Answer> came = tracedExchange(*m_line, request, label, m_trace, m_seen, m_waits.answerMs);
        if (!came) {
            asked.error = m_line->why();
            return asked;
        }
        asked.answered = true;
        asked.status = came->status;
        if (came->status == 401) {
            asked.usedBefore = usedBefore;
            m_challenge = amt::challengeFrom(came->header("WWW-Authenticate"));
            m_count = 0;
            m_accepted = 0;
            m_challengeLine = asked.line;
            m_challengeCloses = came->saysClose() || !m_line->isUp();
            m_challengeAt = m_line->reached();
            m_justChallenged = m_challenge.has_value();
            if (m_challenge) {
                asked.stale = m_challenge->stale;
                m_notAnEngine = m_notAnEngine || !amt::looksLikeAnEngine(came->header("Server"), m_challenge);
            }
        } else if (signedOne) {
            ++m_accepted;
            m_signedIn = true;
        }
        base::Result<amt::Soap> soap = amt::soapOf(came->status, came->header("Content-Type"), came->body);
        if (soap) {
            asked.isSoap = true;
            asked.soap = std::move(soap).value();
        } else {
            asked.soapError =
                QString::fromStdString(soap.error().code) + u": "_s + QString::fromStdString(soap.error().message);
        }
        asked.answer = std::move(*came);
        return asked;
    }

    Place m_place;
    const Account& m_account;
    Trace& m_trace;
    Waits m_waits;
    QList<Answer>& m_seen;
    std::unique_ptr<RawLine> m_line;
    QString m_lineWhy;
    std::optional<amt::Challenge> m_challenge;
    int m_count = 0;                // the nonce's uses so far
    int m_accepted = 0;             // ...that the engine took
    int m_challengeLine = 0;        // the line its challenge came on
    bool m_challengeCloses = false; // ...and its 401 said it closes that line, or the line ended with it
    QHostAddress m_challengeAt;     // ...and the address that line reached
    bool m_justChallenged = false;  // ...and nothing was asked since that 401
    bool m_refused = false;
    bool m_notAnEngine = false;
    bool m_signedIn = false; // a signed question was answered other than 401
};

// --- Reading what came ---------------------------------------------------------------------------------------------

const amt::Node* childNamed(const amt::Node& node, QStringView name)
{
    for (const amt::Node& child : node.children) {
        if (child.name == name) {
            return &child;
        }
    }
    return nullptr;
}

using Properties = QList<std::pair<QString, QString>>;

// The properties of an instance, in the order said: each name and its text (one said as a record of its own: "(a
// record)").
Properties propertiesOf(const amt::Node& instance)
{
    Properties made;
    for (const amt::Node& child : instance.children) {
        made.append({child.name, child.children.isEmpty() ? child.text : u"(a record)"_s});
    }
    return made;
}

QStringList textsOf(const Properties& properties, QStringView name)
{
    QStringList found;
    for (const std::pair<QString, QString>& one : properties) {
        if (one.first == name) {
            found.append(one.second);
        }
    }
    return found;
}

// A property's text where it is said once; "(not said)" or "(said N times)" otherwise.
QString textOf(const Properties& properties, QStringView name)
{
    const QStringList found = textsOf(properties, name);
    if (found.size() == 1) {
        return found.first();
    }
    return found.isEmpty() ? u"(not said)"_s : u"(said "_s + QString::number(found.size()) + u" times)"_s;
}

std::optional<qint64> wholeIn(const Properties& properties, QStringView name)
{
    const QStringList found = textsOf(properties, name);
    bool isNumber = false;
    const qint64 value = found.size() == 1 ? found.first().toLongLong(&isNumber) : 0;
    return isNumber ? std::optional<qint64>(value) : std::nullopt;
}

QString shownAll(const Properties& properties)
{
    QStringList parts;
    for (const std::pair<QString, QString>& one : properties) {
        parts.append(one.first + u"="_s + one.second);
    }
    return parts.join(u", "_s);
}

QString yesNo(bool value)
{
    return value ? u"yes"_s : u"no"_s;
}

// What a reference among an instance's properties (an end of an association) points at: its class, from its
// ResourceURI, and its selectors' values; "(no reference)" where it is none.
QString referenceText(const amt::Node* reference)
{
    const amt::Node* const parameters = reference != nullptr ? childNamed(*reference, u"ReferenceParameters") : nullptr;
    const amt::Node* const uri = parameters != nullptr ? childNamed(*parameters, u"ResourceURI") : nullptr;
    if (uri == nullptr) {
        return u"(no reference)"_s;
    }
    QStringList values;
    if (const amt::Node* const set = childNamed(*parameters, u"SelectorSet"); set != nullptr) {
        for (const amt::Node& selector : set->children) {
            values.append(selector.text);
        }
    }
    return uri->text.mid(uri->text.lastIndexOf(u'/') + 1) + u" ("_s + values.join(u", "_s) + u")"_s;
}

// What PowerState says, in words (DMTF's CIM_AssociatedPowerManagementService).
QString powerWord(qint64 state)
{
    static const QHash<qint64, QString> words{
        {2, u"on"_s},        {3, u"asleep, light"_s}, {4, u"asleep, deep"_s}, {5, u"power cycle"_s},
        {6, u"off, hard"_s}, {7, u"hibernating"_s},   {8, u"off"_s},          {9, u"power cycle"_s},
        {10, u"reset"_s},    {12, u"off, graceful"_s}};
    return words.value(state, u"state "_s + QString::number(state));
}

// What an answer holds after its XML declaration that no engine's answer was seen to hold (R26, T8: the program's
// reader refuses each).
QStringList odditiesIn(const QByteArray& body)
{
    qsizetype from = 0;
    if (body.startsWith("<?xml")) {
        const qsizetype end = body.indexOf("?>");
        from = end < 0 ? body.size() : end + 2;
    }
    QStringList found;
    if (body.indexOf("<![CDATA[", from) >= 0) {
        found.append(u"character data"_s);
    }
    if (body.indexOf("<!--", from) >= 0) {
        found.append(u"a comment"_s);
    }
    if (body.indexOf("<?", from) >= 0) {
        found.append(u"an instruction"_s);
    }
    return found;
}

// The properties a Put of the boot settings carries, in the order it carries them.
QStringList namesInPut(const QByteArray& put)
{
    static const QRegularExpression opening(u"<[A-Za-z0-9]+:([A-Za-z0-9_]+)>"_s);
    const qsizetype body = put.indexOf("Body>");
    QStringList names;
    QRegularExpressionMatchIterator each =
        opening.globalMatch(QString::fromUtf8(put.mid(std::max<qsizetype>(body, 0))));
    while (each.hasNext()) {
        const QString name = each.next().captured(1);
        if (!names.contains(name)) {
            names.append(name);
        }
    }
    return names;
}

QByteArray cim(const char* name)
{
    return QByteArray(amt::cimSchema) + name;
}
QByteArray amtClass(const char* name)
{
    return QByteArray(amt::amtSchema) + name;
}
QByteArray ips(const char* name)
{
    return QByteArray(amt::ipsSchema) + name;
}

// --- The program's own classes, as the wall drives them --------------------------------------------------------------

// What an engine's TLS port shows to Qt (Windows' own TLS): the handshake and its certificate; nothing is said on it.
struct TlsSeen {
    bool handshook = false;
    QString error;
    QString protocol;
    QString cipher;
    QString subject;
    QString issuer;
    QString expires;
    bool selfSigned = false;
    qsizetype chain = 0;
    QByteArray sha256;
};

QString protocolName(QSsl::SslProtocol protocol)
{
    if (protocol == QSsl::TlsV1_2) {
        return u"TLS 1.2"_s;
    }
    if (protocol == QSsl::TlsV1_3) {
        return u"TLS 1.3"_s;
    }
    return u"protocol "_s + QString::number(static_cast<int>(protocol));
}

TlsSeen tlsAt(const QString& host, quint16 port, int withinMs)
{
    TlsSeen seen;
    QSslSocket socket;
    // (The certificate is asked for and not judged here: what it is, is what is written down.)
    socket.setPeerVerifyMode(QSslSocket::QueryPeer);
    socket.connectToHostEncrypted(host, port);
    const bool came = turnUntil(
        [&socket] { return socket.isEncrypted() || socket.state() == QAbstractSocket::UnconnectedState; }, withinMs);
    if (!came || !socket.isEncrypted()) {
        seen.error = came ? socket.errorString() : u"nothing within "_s + QString::number(withinMs) + u" ms"_s;
        socket.abort();
        return seen;
    }
    seen.handshook = true;
    seen.protocol = protocolName(socket.sessionProtocol());
    seen.cipher = socket.sessionCipher().name();
    const QSslCertificate shown = socket.peerCertificate();
    seen.subject = shown.subjectDisplayName();
    seen.issuer = shown.issuerDisplayName();
    seen.selfSigned = shown.isSelfSigned();
    seen.expires = shown.expiryDate().toUTC().toString(Qt::ISODate);
    seen.chain = socket.peerCertificateChain().size();
    seen.sha256 = shown.digest(QCryptographicHash::Sha256);
    socket.abort();
    return seen;
}

// Whether something takes a TCP connection at a port; nothing is said on it.
QString tcpAt(const QString& host, quint16 port, int withinMs)
{
    QTcpSocket socket;
    socket.connectToHost(host, port);
    const bool came = turnUntil(
        [&socket] {
            return socket.state() == QAbstractSocket::ConnectedState ||
                   socket.state() == QAbstractSocket::UnconnectedState;
        },
        withinMs);
    const bool open = socket.state() == QAbstractSocket::ConnectedState;
    const QAbstractSocket::SocketError error = socket.error();
    const QString words = socket.errorString();
    socket.abort();
    if (open) {
        return u"open (a connection was taken; nothing was said on it)"_s;
    }
    if (!came) {
        return u"no answer within "_s + QString::number(withinMs) + u" ms (filtered, or nobody there)"_s;
    }
    return error == QAbstractSocket::ConnectionRefusedError ? u"refused (nothing listens)"_s
                                                            : u"not reached ("_s + words + u")"_s;
}

core::KvmProbe::Found probeAt(const QUrl& address, int withinMs)
{
    core::KvmProbe probe;
    auto came = std::make_shared<std::optional<core::KvmProbe::Found>>();
    probe.askForAnEngine(address, [came](core::KvmProbe::Found found) { came->emplace(std::move(found)); });
    static_cast<void>(turnUntil([&came] { return came->has_value(); }, withinMs));
    return came->value_or(core::KvmProbe::Found{});
}

QString kindName(core::KvmProbe::Kind kind)
{
    return QString::fromLatin1(QMetaEnum::fromType<core::KvmProbe::Kind>().valueToKey(static_cast<int>(kind)));
}

core::Status lookedAt(AmtDevice& device, int withinMs)
{
    const QSignalSpy looked(&device, &core::OwnDevice::looked);
    device.look();
    static_cast<void>(turnUntil([&looked] { return !looked.isEmpty(); }, withinMs));
    return device.status();
}

base::Result<core::Done> pressedOn(AmtDevice& device, const core::Action& action, int withinMs)
{
    auto came = std::make_shared<std::optional<base::Result<core::Done>>>();
    device.act(action, [came](base::Result<core::Done> said) { came->emplace(std::move(said)); });
    static_cast<void>(turnUntil([&came] { return came->has_value(); }, withinMs));
    return came->value_or(base::Error{"kit_no_answer", "The driver gave no answer within the kit's wait."});
}

// Asked for its still until one comes (the first ask takes it, in the background), as a card in "stills" is.
base::Result<core::Snapshot> stillOf(AmtDevice& device, int withinMs)
{
    QElapsedTimer took;
    took.start();
    base::Result<core::Snapshot> last = base::Error{"kit_no_answer", "No still came within the kit's wait."};
    while (took.elapsed() < withinMs) {
        auto came = std::make_shared<std::optional<base::Result<core::Snapshot>>>();
        device.askSnapshot(320, [came](base::Result<core::Snapshot> made) { came->emplace(std::move(made)); });
        static_cast<void>(turnUntil([&came] { return came->has_value(); }, 10'000));
        last = came->value_or(base::Error{"kit_no_answer", "The driver gave no picture within the kit's wait."});
        if (last && last.value().still) {
            break;
        }
        pause(250);
    }
    return last;
}

QString errorText(const base::Error& error)
{
    return QString::fromStdString(error.code) + u": "_s + QString::fromStdString(error.message);
}

QString doneText(const base::Result<core::Done>& said)
{
    if (!said) {
        return errorText(said.error());
    }
    return said.value().note.isEmpty() ? u"done"_s : u"done: "_s + said.value().note;
}

QString statusText(const core::Status& status)
{
    QStringList parts{u"state "_s + status.state};
    parts.append(u"power "_s + (status.power ? (*status.power ? u"on"_s : u"off"_s) : u"unknown"_s));
    if (!status.model.isEmpty()) {
        parts.append(u"model \""_s + status.model + u"\""_s);
    }
    if (!status.version.isEmpty()) {
        parts.append(u"version "_s + status.version);
    }
    if (!status.errorCode.isEmpty()) {
        parts.append(u"error "_s + status.errorCode + u": "_s + status.errorMessage);
    }
    if (status.server) {
        const core::ServerReadings& server = *status.server;
        if (!server.powerWord.isEmpty()) {
            parts.append(u"power word "_s + server.powerWord);
        }
        if (!server.noScreen.isEmpty()) {
            parts.append(u"no screen: "_s + server.noScreen);
        }
        if (!server.setupLeft.isEmpty()) {
            parts.append(u"setup left: "_s + server.setupLeft);
        }
    }
    return parts.join(u", "_s);
}

void settle()
{
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    pause(50);
}

// --- The kit ---------------------------------------------------------------------------------------------------------

// The one instance of a class (Get, as the program reads one: AmtDevice::getOne): its properties; none where the
// engine has no such class; why not where nothing could be read.
struct Got {
    bool read = false;
    bool absent = false;
    Properties properties;
    QString why;

    QString said(const QString& shown) const
    {
        if (read) {
            return shown;
        }
        return absent ? u"no such class on this engine"_s : u"not read: "_s + why;
    }
};

// A listing (Enumerate, then Pull after Pull): its instances; its pages; how often the nonce changed under a page (a
// 401 met on the way, the page asked again under the new nonce with the listing's same context), and how many such
// pages the engine answered all the same (N6).
struct Listing {
    QList<amt::Node> items;
    int pages = 0;
    int changes = 0;
    int takenAfterAChange = 0;
    bool whole = false;
    QString error;
};

// What the engine says of the boot configuration's role (CIM_ElementSettingData, DSP1012: IsNext 1 next, 2 not next, 3
// next for single use): each instance of the boot configuration (CIM_BootConfigSetting) or of the boot service, by its
// two ends and its IsDefault, IsCurrent and IsNext; the IsNext of each instance of the boot configuration, by the class
// it is toward; and that toward the PC itself (CIM_ComputerSystem) as a number, where it is said once as one.
struct RoleRead {
    QStringList boot;
    QStringList nextToward;
    std::optional<qint64> next;
    int others = 0;
    QStringList otherKinds;
    QString why; // why the listing was not read whole; empty where it was

    // In a few words: "IsNext 2 toward CIM_ComputerSystem", "none said" where the boot configuration has no such
    // instance, "?" where nothing could be read.
    QString words() const
    {
        if (!nextToward.isEmpty()) {
            return nextToward.join(u", "_s);
        }
        return why.isEmpty() ? u"none said"_s : u"?"_s;
    }
};

// How the PC is, read by hand before and after an act.
struct PcState {
    std::optional<qint64> power;
    QList<qint64> offers;
    std::optional<QString> setupOffered;
    std::optional<QString> setupArmed;
    QString role;
    std::optional<qint64> kvm;
    std::optional<QString> listener;

    QString text() const
    {
        const auto number = [](const std::optional<qint64>& value) { return value ? QString::number(*value) : u"?"_s; };
        QStringList offered;
        for (const qint64 one : offers) {
            offered.append(QString::number(one));
        }
        return u"PowerState "_s + number(power) + u", offers "_s + offered.join(u' ') + u", BIOSSetup offered "_s +
               setupOffered.value_or(u"?"_s) + u", BIOSSetup armed "_s + setupArmed.value_or(u"?"_s) +
               u", boot configuration "_s + role + u", KVM EnabledState "_s + number(kvm) + u", ListenerEnabled "_s +
               listener.value_or(u"?"_s);
    }
};

class Kit {
public:
    Kit(Place place, const Waits& waits, Program program, Trace& trace, const Account* account)
        : m_place(std::move(place)), m_waits(waits), m_program(std::move(program)), m_trace(trace), m_account(account)
    {}
    Kit(const Kit&) = delete;
    Kit& operator=(const Kit&) = delete;
    Kit(Kit&&) = delete;
    Kit& operator=(Kit&&) = delete;
    ~Kit() = default;

    // Every read, in the order of docs/amt-step6.md's table; `only`: these groups alone (the stand-in's proofs).
    void reads(const QStringList& only = {})
    {
        m_only = only;
        if (wanted(u"tls"_s)) {
            tlsItem(u"tls.16993"_s, m_place.tlsPort);
            tlsItem(u"tls.16995"_s, m_place.tlsRedirection);
        }
        if (wanted(u"plain"_s)) {
            plainItem(u"plain.16992"_s, m_place.plainPort,
                      u"the plain way can be taken (http://, said unencrypted on the card)"_s);
            plainItem(u"plain.16994"_s, m_place.plainRedirection,
                      u"the plain way's screen line (beside 16992 alone) can be had"_s);
        }
        if (wanted(u"probe"_s)) {
            probeItem(u"probe.16993"_s, m_place.tlsAddress());
            probeItem(u"probe.16992"_s, m_place.plainAddress());
        }
        if (wanted(u"challenge"_s)) {
            challengeItem();
        }
        if (!canSign()) {
            found(u"signed"_s, u"not run: "_s + whyNotSigned(), u"the reads that need the account were not asked"_s);
            r26Item();
            return;
        }
        m_wsman = std::make_unique<Wsman>(m_place, *m_account, m_trace, m_waits, m_seen);
        if (wanted(u"general"_s)) {
            generalItem();
        }
        if (wanted(u"identity"_s)) {
            identityItems();
        }
        if (wanted(u"power"_s)) {
            powerItem();
        }
        if (wanted(u"bios"_s)) {
            biosItems();
        }
        if (wanted(u"kvm"_s)) {
            kvmItems();
        }
        if (wanted(u"nonce"_s)) {
            nonceItems();
        }
        if (wanted(u"listing"_s)) {
            listingItem();
        }
        if (wanted(u"look"_s)) {
            lookItem();
        }
        r26Item();
        found(u"signed"_s,
              m_wsman->refused()    ? u"the record's password was refused, once; nothing signed went after it"_s
              : m_wsman->signedIn() ? u"the record's account was taken"_s
                                    : u"nothing signed was asked by hand"_s,
              u"no more than one refused try in a run (the engine holds an address that keeps trying)"_s);
    }

    // One act, by its name, and nothing else that changes the PC: false where it was refused or did not run to its end.
    bool act(const QString& name)
    {
        if (!isOneAct(name)) {
            found(u"act"_s,
                  u"refused: \""_s + name + u"\" is no act of the kit (one of "_s + actNames().join(u", "_s) + u")"_s,
                  u"nothing was sent"_s);
            return false;
        }
        const QString item = u"act."_s + name;
        if (!canSign()) {
            found(item, u"not run: "_s + whyNotSigned(), u"nothing was sent"_s);
            return false;
        }
        m_wsman = std::make_unique<Wsman>(m_place, *m_account, m_trace, m_waits, m_seen);
        const PcState before = state(u"act.before"_s);
        if (!before.power) {
            found(item, u"not run: the PC's power could not be read first"_s, u"nothing was sent"_s);
            return false;
        }
        const bool isOn = *before.power == 2;
        if (name == u"wrong_password"_s) {
            return wrongPassword();
        }
        if (name == u"session"_s) {
            return sessionAct();
        }
        if (name == u"bios_setup"_s) {
            return biosAct(isOn);
        }
        if (name == u"kvm_on"_s) {
            return kvmAct();
        }
        if (name == u"power_on"_s) {
            return powerAct(name, u"power_on"_s, 2, m_waits.powerWatchMs,
                            u"the driver waits for on (2) up to 25 s, read every 2 s (H2)"_s);
        }
        if (name == u"power_off"_s) {
            return powerAct(name, u"power_off"_s, 8, m_waits.gracefulWatchMs,
                            u"a graceful off (12) is \"Shutting down\" until the PC is seen off, late after 180 s"_s);
        }
        if (name == u"power_cut"_s) {
            return powerAct(name, u"atx_power_long"_s, 8, m_waits.powerWatchMs,
                            u"the long press (8) is waited for up to 25 s"_s);
        }
        return powerAct(name, u"atx_reset"_s, std::nullopt, m_waits.powerWatchMs,
                        u"H2: a real engine was taken to read PowerState 2 all through a reset, so the driver says a "
                        u"reset done when taken and waits for nothing"_s);
    }

private:
    void found(const QString& item, const QString& value, const QString& meaning)
    {
        m_trace.finding(item, value, meaning);
    }
    bool wanted(const QString& group) const { return m_only.isEmpty() || m_only.contains(group); }
    QString whyNotSigned() const
    {
        if (m_account == nullptr) {
            return u"no record "_s + recordOf(m_place.host) + u" (cmdkey makes it: docs/amt-step6.md)"_s;
        }
        if (!m_place.plain && m_place.pin.isEmpty()) {
            return u"no pin for the TLS port: QKVM_AMT_REAL_PIN=<the sha256 of tls.16993, once checked>, or "
                   u"QKVM_AMT_REAL_PLAIN=1"_s;
        }
        if (m_pinDiffers) {
            return u"the pin given is not the certificate the TLS port shows"_s;
        }
        return {};
    }
    bool canSign() const { return whyNotSigned().isEmpty(); }

    std::unique_ptr<AmtDevice> driver(const QString& view) const
    {
        AmtDevice::Where where{m_place.address(), m_account->user,
                               !m_place.plain,    m_place.plain ? QByteArray() : m_place.pin,
                               m_number,          view};
        return std::make_unique<AmtDevice>(std::move(where), m_account->password.view().toString(), m_program.pace,
                                           m_program.times);
    }

    Got get(const QByteArray& resource, const QString& what)
    {
        Got got;
        const Asked asked = m_wsman->ask(amt::getOf(resource), u"Get "_s + what);
        if (!asked.error.isEmpty()) {
            got.why = asked.error;
        } else if (!asked.isSoap) {
            got.why = u"no answer the program reads ("_s + asked.soapError + u")"_s;
        } else if (asked.soap.noSuchThing()) {
            got.absent = true;
        } else if (asked.soap.isFault) {
            got.why = u"a fault: "_s + asked.soap.subcode + u" "_s + asked.soap.reason;
        } else if (asked.soap.body.children.isEmpty()) {
            got.why = u"an answer with nothing in its body"_s;
        } else {
            got.read = true;
            got.properties = propertiesOf(asked.soap.body.children.first());
        }
        return got;
    }

    // `most`: instances asked for in a Pull (0: the program's own 64).
    Listing list(const QByteArray& resource, const QString& what, int most)
    {
        Listing listing;
        const Asked begun = m_wsman->ask(amt::enumerateOf(resource), u"Enumerate "_s + what);
        const amt::Node* response = begun.ok() ? childNamed(begun.soap.body, u"EnumerateResponse") : nullptr;
        const amt::Node* context = response != nullptr ? childNamed(*response, u"EnumerationContext") : nullptr;
        if (context == nullptr) {
            listing.error =
                begun.error.isEmpty() ? u"no listing begun ("_s + QString::number(begun.status) + u")"_s : begun.error;
            return listing;
        }
        QString handle = context->text;
        const QByteArray ours = "<n:MaxElements>" + QByteArray::number(amt::mostItems) + "</n:MaxElements>";
        while (listing.pages < m_waits.mostPages) {
            QByteArray pull = amt::pullOf(resource, handle);
            if (most > 0 && !pull.contains(ours)) {
                listing.error = u"the program's Pull no longer says MaxElements as the kit looks for it"_s;
                return listing;
            }
            if (most > 0) {
                pull.replace(ours, "<n:MaxElements>" + QByteArray::number(most) + "</n:MaxElements>");
            }
            const Asked page =
                m_wsman->ask(pull, u"Pull "_s + what + u", page "_s + QString::number(listing.pages + 1));
            ++listing.pages;
            listing.changes += page.challenges > 0 ? 1 : 0;
            const amt::Node* pulled = page.ok() ? childNamed(page.soap.body, u"PullResponse") : nullptr;
            if (pulled == nullptr) {
                listing.error = page.error.isEmpty() ? u"page "_s + QString::number(listing.pages) + u" answered "_s +
                                                           QString::number(page.status) + u" "_s + page.soap.subcode
                                                     : page.error;
                return listing;
            }
            listing.takenAfterAChange += page.challenges > 0 ? 1 : 0;
            if (const amt::Node* items = childNamed(*pulled, u"Items"); items != nullptr) {
                listing.items += items->children;
            }
            if (childNamed(*pulled, u"EndOfSequence") != nullptr) {
                listing.whole = true;
                return listing;
            }
            const amt::Node* next = childNamed(*pulled, u"EnumerationContext");
            if (next == nullptr) {
                listing.error = u"a page that neither ends the listing nor goes on"_s;
                return listing;
            }
            handle = next->text;
        }
        listing.error = u"more pages than the kit asks for ("_s + QString::number(m_waits.mostPages) + u")"_s;
        return listing;
    }

    // The PC's number from CIM_ComputerSystemPackage, as the program reads it (amt::numberSaid): readable (a number, or
    // empty for none) or not (nothing).
    struct Numbered {
        std::optional<QString> number;
        QString said;
    };
    static Numbered numberOf(const Listing& listing)
    {
        QList<QString> texts;
        bool asARecord = false;
        for (const amt::Node& item : listing.items) {
            for (const amt::Node& property : item.children) {
                if (property.name == u"PlatformGUID") {
                    asARecord = asARecord || !property.children.isEmpty();
                    if (property.children.isEmpty()) {
                        texts.append(property.text);
                    }
                }
            }
        }
        return {amt::numberSaid(texts, asARecord), u"PlatformGUID said "_s + QString::number(texts.size()) +
                                                       u" time(s)"_s + (asARecord ? u", as a record"_s : QString())};
    }

    struct PowerRead {
        std::optional<qint64> state;
        QList<qint64> offers;
        QString why;
    };
    PowerRead powerRead(const QString& what)
    {
        PowerRead read;
        const Listing listed = list(amt::powerState, what, 0);
        if (listed.items.isEmpty()) {
            read.why = listed.error.isEmpty() ? u"no instance"_s : listed.error;
            return read;
        }
        const Properties properties = propertiesOf(listed.items.first());
        read.state = wholeIn(properties, u"PowerState");
        for (const QString& one : textsOf(properties, u"AvailableRequestedPowerStates")) {
            read.offers.append(one.toLongLong());
        }
        if (!read.state) {
            read.why = u"PowerState "_s + textOf(properties, u"PowerState");
        }
        return read;
    }

    RoleRead roleRead(const QString& what)
    {
        RoleRead read;
        const Listing listed = list(cim("CIM_ElementSettingData"), what, 0);
        if (!listed.whole) {
            read.why = listed.error.isEmpty() ? u"not read whole"_s : listed.error;
        }
        QList<std::optional<qint64>> towardThePc;
        for (const amt::Node& item : listed.items) {
            const QString element = referenceText(childNamed(item, u"ManagedElement"));
            const QString setting = referenceText(childNamed(item, u"SettingData"));
            const bool ofTheConfiguration = setting.startsWith(u"CIM_BootConfigSetting "_s);
            if (!ofTheConfiguration && !element.startsWith(u"CIM_BootService "_s)) {
                ++read.others;
                const QString kind = setting.left(setting.indexOf(u' '));
                if (!read.otherKinds.contains(kind)) {
                    read.otherKinds.append(kind);
                }
                continue;
            }
            const Properties properties = propertiesOf(item);
            const QString isNext = textOf(properties, u"IsNext");
            read.boot.append(setting + u" toward "_s + element + u": IsDefault "_s + textOf(properties, u"IsDefault") +
                             u", IsCurrent "_s + textOf(properties, u"IsCurrent") + u", IsNext "_s + isNext);
            if (ofTheConfiguration) {
                read.nextToward.append(u"IsNext "_s + isNext + u" toward "_s + element.left(element.indexOf(u' ')));
                if (element.startsWith(u"CIM_ComputerSystem "_s)) {
                    towardThePc.append(wholeIn(properties, u"IsNext"));
                }
            }
        }
        read.next = towardThePc.size() == 1 ? towardThePc.first() : std::nullopt;
        return read;
    }

    PcState state(const QString& item)
    {
        PcState made;
        const Listing package = list(cim("CIM_ComputerSystemPackage"), u"CIM_ComputerSystemPackage"_s, 0);
        const Numbered numbered = numberOf(package);
        m_number = numbered.number.value_or(QString());
        const PowerRead power = powerRead(u"CIM_AssociatedPowerManagementService"_s);
        made.power = power.state;
        made.offers = power.offers;
        const Got offer = get(amtClass("AMT_BootCapabilities"), u"AMT_BootCapabilities"_s);
        if (offer.read) {
            made.setupOffered = textOf(offer.properties, u"BIOSSetup");
        }
        const Got settings = get(amt::bootSettings, u"AMT_BootSettingData"_s);
        if (settings.read) {
            made.setupArmed = textOf(settings.properties, u"BIOSSetup");
        }
        made.role = roleRead(u"CIM_ElementSettingData"_s).words();
        const Got sap = get(cim("CIM_KVMRedirectionSAP"), u"CIM_KVMRedirectionSAP"_s);
        made.kvm = wholeIn(sap.properties, u"EnabledState");
        const Got service = get(amtClass("AMT_RedirectionService"), u"AMT_RedirectionService"_s);
        if (service.read) {
            made.listener = textOf(service.properties, u"ListenerEnabled");
        }
        found(item, made.text() + u", number "_s + (m_number.isEmpty() ? u"none"_s : m_number),
              u"how the PC was, read by hand"_s);
        return made;
    }

    // --- The reads ---

    void tlsItem(const QString& item, quint16 port)
    {
        const TlsSeen seen = tlsAt(m_place.host, port, m_waits.lineMs);
        const bool isWsman = item == u"tls.16993"_s;
        if (!seen.handshook) {
            found(item, u"port "_s + QString::number(port) + u": no handshake ("_s + seen.error + u")"_s,
                  isWsman ? u"amt5: no session over TLS from Qt here: every TLS line of the program to it fails"_s
                          : u"no screen over TLS: the program's screen line to this port fails"_s);
            return;
        }
        const QString sha = QString::fromLatin1(seen.sha256.toHex());
        QString value = u"port "_s + QString::number(port) + u": "_s + seen.protocol + u", "_s + seen.cipher +
                        u"; subject \""_s + seen.subject + u"\", issuer \""_s + seen.issuer + u"\", self-signed "_s +
                        yesNo(seen.selfSigned) + u", a chain of "_s + QString::number(seen.chain) + u", expires "_s +
                        seen.expires + u"; sha256 "_s + sha;
        if (isWsman) {
            m_shownAtTls = seen.sha256;
            m_pinDiffers = !m_place.pin.isEmpty() && m_place.pin != seen.sha256;
            const QString pinWords = m_place.pin.isEmpty() ? u"QKVM_AMT_REAL_PIN takes it, once it is checked"_s
                                     : m_pinDiffers        ? u"the pin given is NOT it: nothing signed goes"_s
                                                           : u"the pin given is it"_s;
            found(item, value,
                  u"amt5: a session over TLS from Qt (Windows' own TLS) is made here. A card is known by this "
                  u"certificate's sha256: "_s +
                      pinWords);
            return;
        }
        const bool same = seen.sha256 == m_shownAtTls;
        value += u"; the same certificate as 16993's: "_s + yesNo(same);
        found(item, value,
              same ? u"the screen's line is held to the certificate the card is known by (16993's): holds"_s
                   : u"the screen's line is held to 16993's certificate, and this port shows another: DOES NOT HOLD "
                     u"(no session would open over TLS)"_s);
    }

    void plainItem(const QString& item, quint16 port, const QString& meansOpen)
    {
        const QString said = tcpAt(m_place.host, port, m_waits.tcpMs);
        found(item, u"port "_s + QString::number(port) + u": "_s + said,
              said.startsWith(u"open"_s) ? meansOpen : u"closed: TLS alone is offered there"_s);
    }

    void probeItem(const QString& item, const QUrl& address)
    {
        const core::KvmProbe::Found probed = probeAt(address, m_waits.probeMs);
        const bool engine = probed.kind == core::KvmProbe::Kind::Amt;
        const QString value = u"kind "_s + kindName(probed.kind) + u", shown sha256 "_s +
                              (probed.shown.isEmpty() ? u"none"_s : QString::fromLatin1(probed.shown.toHex())) +
                              u", trusted by Windows "_s + yesNo(probed.trustedByWindows) + u", nothing listens "_s +
                              yesNo(probed.nothingListens);
        found(item, value,
              engine ? u"adding takes this address for an engine (KvmProbe::askForAnEngine, asked without a password)"_s
                     : u"adding would not take this address for an engine"_s);
    }

    // The challenge a question without the password meets, on a line of its own; and whether the engine closes that
    // line after the 401 (R4).
    void challengeItem()
    {
        if (!m_place.plain && m_place.pin.isEmpty()) {
            found(u"challenge"_s, u"not asked: no pin for the TLS port"_s,
                  u"a line of the program's own over TLS is held to the pin; the probe above asked without one"_s);
            return;
        }
        RawLine line(m_place.address(), m_place.plain ? QByteArray() : m_place.pin, m_trace.nextLine(), m_waits.lineMs);
        if (!line.open(m_waits.lineMs)) {
            found(u"challenge"_s, u"no line: "_s + line.why(), u"nothing could be asked"_s);
            return;
        }
        const std::optional<Answer> came = tracedExchange(
            line, requestOf(m_place.address(), amt::getOf(amt::generalSettings), {}),
            u"challenge: Get AMT_GeneralSettings (without the password)"_s, m_trace, m_seen, m_waits.answerMs);
        if (!came) {
            found(u"challenge"_s, u"no answer: "_s + line.why(), u"nothing could be read"_s);
            return;
        }
        const std::optional<amt::Challenge> challenge = amt::challengeFrom(came->header("WWW-Authenticate"));
        const QByteArray server = came->header("Server");
        if (came->status != 401 || !challenge) {
            found(u"challenge"_s,
                  u"answered "_s + QString::number(came->status) + u" with no Digest challenge the program answers"_s,
                  u"the program sends no password here"_s);
            return;
        }
        const bool engine = amt::looksLikeAnEngine(server, challenge);
        found(u"challenge"_s,
              u"401, realm "_s + QString::fromLatin1(challenge->realm) + u", algorithm "_s +
                  QString::fromLatin1(challenge->algorithm) + u", qop auth, opaque "_s +
                  yesNo(challenge->opaque.has_value()) + u", stale "_s + yesNo(challenge->stale) + u"; Server \""_s +
                  QString::fromLatin1(server) + u"\""_s,
              engine ? u"the program takes it for an engine and answers it (challengeFrom, looksLikeAnEngine): holds"_s
                     : u"DOES NOT HOLD: the program takes it for no engine, and sends no password"_s);
        const bool saysClose = came->saysClose();
        const bool closed = line.endsWithin(m_waits.lingerMs);
        found(u"line.after-unsigned-401"_s,
              (closed ? u"closed by the engine "_s + QString::number(line.endedAfterAnswerMs()) + u" ms after the 401"_s
                      : u"kept for the "_s + QString::number(m_waits.lingerMs) + u" ms watched"_s) +
                  u" (Connection: close "_s + (saysClose ? u"said)"_s : u"not said)"_s),
              closed ? u"R4: every sign-in over plain HTTP takes the program's new-line path (asked again without the "
                       u"password on a new line first: one question more)"_s
                     : u"R4: the program's usual path (asked without the password, then signed, on one line)"_s);
    }

    void generalItem()
    {
        const Got general = get(QByteArray(amt::generalSettings), u"AMT_GeneralSettings"_s);
        found(u"general"_s, general.said(shownAll(general.properties)),
              general.read ? u"the account signs in and may read AMT_GeneralSettings, what a sign-in asks"_s
                           : u"the program's sign-in question was not answered as it reads it"_s);
    }

    void identityItems()
    {
        const Listing package = list(cim("CIM_ComputerSystemPackage"), u"CIM_ComputerSystemPackage"_s, 0);
        if (package.items.isEmpty()) {
            found(u"identity"_s, u"not read: "_s + (package.error.isEmpty() ? u"no instance"_s : package.error),
                  u"a card is bound to its PC's number before every command and session (R1): none is known here"_s);
        } else {
            const Numbered numbered = numberOf(package);
            if (!numbered.number) {
                found(u"identity"_s, u"unreadable ("_s + numbered.said + u")"_s,
                      u"M3: a number said and unreadable: no card is added or bound on it, and nothing is sent to "
                      u"it"_s);
            } else if (numbered.number->isEmpty()) {
                found(u"identity"_s, u"none ("_s + numbered.said + u")"_s,
                      u"T24, R1: none binds only a card held to its engine's own certificate (TLS, pinned); over "
                      u"plain HTTP nothing is sent to it"_s);
            } else {
                m_number = *numbered.number;
                found(u"identity"_s, u"number "_s + m_number + u" ("_s + numbered.said + u")"_s,
                      u"a card is bound to this number: every command and session reads it first (H1, R1)"_s);
            }
        }
        if (m_wsman->refused()) {
            found(u"identity.program"_s, u"not run: the password was refused"_s, u"nothing more was sent"_s);
            return;
        }
        const core::AmtAsker::Where where{
            m_place.address(), m_account->user, !m_place.plain, m_place.plain ? QByteArray() : m_place.pin, {}};
        core::AmtIdentity identity(where, QString(), m_account->password.view().toString(), m_program.pace);
        auto came = std::make_shared<std::optional<base::Result<core::AmtIdentity::Identity>>>();
        identity.identify([came](base::Result<core::AmtIdentity::Identity> said) { came->emplace(std::move(said)); });
        static_cast<void>(turnUntil([&came] { return came->has_value(); }, m_waits.actWithinMs));
        const std::optional<base::Result<core::AmtIdentity::Identity>>& got = *came;
        if (!got) {
            found(u"identity.program"_s, u"no answer within the kit's wait"_s, u"adding would wait as long"_s);
            return;
        }
        if (!*got) {
            found(u"identity.program"_s, errorText(got->error()),
                  u"adding this PC would be refused with these words"_s);
            return;
        }
        const core::AmtIdentity::Identity& said = got->value();
        const QString number = said.number.value_or(QString());
        found(u"identity.program"_s,
              u"model \""_s + said.model + u"\", version "_s + said.version + u", host name "_s + said.hostname +
                  u", number "_s + (number.isEmpty() ? u"none"_s : number),
              number == m_number ? u"what adding shows of this PC (AmtIdentity); its number is the one read by hand"_s
                                 : u"what adding shows of this PC (AmtIdentity); its number DIFFERS from the one read "
                                   u"by hand"_s);
    }

    void powerItem()
    {
        const PowerRead read = powerRead(u"CIM_AssociatedPowerManagementService"_s);
        if (!read.state) {
            found(u"power"_s, u"not read: "_s + read.why, u"the card cannot say on or off"_s);
            return;
        }
        QStringList offered;
        for (const qint64 one : read.offers) {
            offered.append(QString::number(one));
        }
        const auto offers = [&read](qint64 one) { return read.offers.contains(one) ? u"offered"_s : u"NOT offered"_s; };
        found(u"power"_s,
              u"PowerState "_s + QString::number(*read.state) + u" ("_s + powerWord(*read.state) + u"), offers "_s +
                  offered.join(u' '),
              u"power on asks 2 ("_s + offers(2) + u"), power off 12 ("_s + offers(12) +
                  u"; one not offered is refused, never made 8), the long press 8 ("_s + offers(8) +
                  u"), reset 10 ("_s + offers(10) + u", else 5: "_s + offers(5) + u")"_s);
    }

    void biosItems()
    {
        const Got offer = get(amtClass("AMT_BootCapabilities"), u"AMT_BootCapabilities"_s);
        found(u"bios.offer"_s, offer.said(u"BIOSSetup "_s + textOf(offer.properties, u"BIOSSetup")),
              u"the card offers a start into BIOS setup only where this says true"_s);
        const Got settings = get(amt::bootSettings, u"AMT_BootSettingData"_s);
        if (!settings.read) {
            found(u"bios.settings"_s, settings.said({}), u"the press refuses where the boot settings cannot be read"_s);
            roleItems();
            return;
        }
        QStringList onNow;
        for (const std::pair<QString, QString>& one : settings.properties) {
            if (one.second == u"true"_s) {
                onNow.append(one.first);
            }
        }
        QStringList armed;
        QStringList unreadable;
        for (const QString& option : amt::destructiveBootOptions()) {
            const QString text = textOf(settings.properties, option);
            if (text == u"true"_s) {
                armed.append(option);
            } else if (text != u"false"_s && text != u"(not said)"_s) {
                unreadable.append(option + u" "_s + text);
            }
        }
        found(u"bios.settings"_s,
              u"BIOSSetup "_s + textOf(settings.properties, u"BIOSSetup") + u"; true now: "_s +
                  (onNow.isEmpty() ? u"none"_s : onNow.join(u", "_s)) + u"; destructive armed: "_s +
                  (armed.isEmpty() ? u"none"_s : armed.join(u", "_s)) + u"; unreadable: "_s +
                  (unreadable.isEmpty() ? u"none"_s : unreadable.join(u", "_s)),
              u"the press refuses where a destructive option is armed or cannot be read (M1); a real engine leaves "
              u"BIOSSetup as last Put after a start (step 6): whether it is the next boot's is bios.role's"_s);
        QHash<QString, QList<QString>> said;
        for (const std::pair<QString, QString>& one : settings.properties) {
            said[one.first].append(one.second);
        }
        const QStringList carried = namesInPut(amt::bootSettingsPutOf(said, true));
        QStringList left;
        for (const std::pair<QString, QString>& one : settings.properties) {
            if (!carried.contains(one.first) && !left.contains(one.first)) {
                left.append(one.first);
            }
        }
        found(u"bios.put"_s,
              u"the Put would carry "_s + QString::number(carried.size()) +
                  u" properties (BIOSSetup true, the rest at safe values): "_s + carried.join(u", "_s) +
                  u"; said and not carried: "_s + (left.isEmpty() ? u"none"_s : left.join(u", "_s)),
              u"amt7: whether this engine takes the Put with this list is seen by the act bios_setup alone"_s);
        roleItems();
    }

    // What makes the boot settings the next boot's is the role (SetBootConfigRole), which the start uses: whether the
    // boot configuration is the next boot's, as the engine says it (DSP1012's IsNext of CIM_ElementSettingData), and
    // the boot configuration itself.
    void roleItems()
    {
        const RoleRead role = roleRead(u"CIM_ElementSettingData"_s);
        QString value = role.boot.isEmpty() ? u"no instance of the boot configuration or the boot service"_s
                                            : role.boot.join(u"; "_s);
        value += u"; "_s + QString::number(role.others) + u" other instance(s)"_s +
                 (role.otherKinds.isEmpty() ? QString() : u" ("_s + role.otherKinds.join(u", "_s) + u")"_s);
        if (!role.why.isEmpty()) {
            value += u"; not read whole: "_s + role.why;
        }
        found(u"bios.role"_s, value,
              u"IsNext (DSP1012): 1 next, 2 not next, 3 next for single use. After a press the role should read next, "
              u"and after the start not: then it, not BIOSSetup, says whether the setup boot is still the next boot's "
              u"(amt7 L3: act.before, act.bios_setup.after)"_s);
        const Listing configuration = list(cim("CIM_BootConfigSetting"), u"CIM_BootConfigSetting"_s, 0);
        QStringList each;
        for (const amt::Node& item : configuration.items) {
            each.append(shownAll(propertiesOf(item)));
        }
        found(u"bios.config"_s,
              (each.isEmpty() ? u"no instance"_s : each.join(u"; "_s)) +
                  (configuration.whole ? QString() : u"; not read whole: "_s + configuration.error),
              u"the boot configuration the role names (InstanceID \"Intel(r) AMT: Boot Configuration 0\"), and what "
              u"else it says of the next boot"_s);
    }

    void kvmItems()
    {
        const Got service = get(amtClass("AMT_RedirectionService"), u"AMT_RedirectionService"_s);
        found(u"kvm.listener"_s,
              service.said(u"ListenerEnabled "_s + textOf(service.properties, u"ListenerEnabled") +
                           u", EnabledState "_s + textOf(service.properties, u"EnabledState")),
              u"its redirection ports answer only while the listener is on; kvm_on Puts it on where it is off"_s);
        const Got sap = get(cim("CIM_KVMRedirectionSAP"), u"CIM_KVMRedirectionSAP"_s);
        const std::optional<qint64> sapState = wholeIn(sap.properties, u"EnabledState");
        found(u"kvm.sap"_s,
              sap.said(u"EnabledState "_s + textOf(sap.properties, u"EnabledState") + u", RequestedState "_s +
                       textOf(sap.properties, u"RequestedState")),
              sap.absent                             ? u"an engine without KVM: the card offers no screen"_s
              : sapState == std::optional<qint64>(2) ? u"2: a session is open (another viewer): the program waits"_s
              : sapState == std::optional<qint64>(6) ? u"6: on and idle: a session may open"_s
              : sapState == std::optional<qint64>(3) ? u"3: switched off: kvm_on switches it on"_s
                                                     : u"a state the program does not know: no session opens"_s);
        const Got settings = get(ips("IPS_KVMRedirectionSettingData"), u"IPS_KVMRedirectionSettingData"_s);
        found(u"kvm.settings"_s,
              settings.said(u"EnabledByMEBx "_s + textOf(settings.properties, u"EnabledByMEBx") + u", OptInPolicy "_s +
                            textOf(settings.properties, u"OptInPolicy") + u", Is5900PortEnabled "_s +
                            textOf(settings.properties, u"Is5900PortEnabled")),
              u"EnabledByMEBx false: the KVM is off in MEBx, which only somebody at the PC changes (kvm_on refuses)"_s);
        found(u"session-timeout"_s,
              settings.said(u"SessionTimeout "_s + textOf(settings.properties, u"SessionTimeout")),
              u"minutes; a session ends at the engine's time without a failure, the last picture kept 20 s"_s);
        const Got setup = get(ips("IPS_HostBasedSetupService"), u"IPS_HostBasedSetupService"_s);
        const std::optional<qint64> mode = wholeIn(setup.properties, u"CurrentControlMode");
        found(u"control-mode"_s, setup.said(u"CurrentControlMode "_s + textOf(setup.properties, u"CurrentControlMode")),
              mode == std::optional<qint64>(1) ? u"client control: consent is asked for every session (Intel's rule)"_s
              : mode == std::optional<qint64>(2) ? u"admin control: consent as its setting says"_s
                                                 : u"a mode the program does not know: no session opens"_s);
        const Got optIn = get(ips("IPS_OptInService"), u"IPS_OptInService"_s);
        const std::optional<qint64> required = wholeIn(optIn.properties, u"OptInRequired");
        const bool consent = mode == std::optional<qint64>(1) || (required && *required != 0);
        found(u"consent"_s,
              optIn.said(u"OptInRequired "_s + textOf(optIn.properties, u"OptInRequired") + u", OptInState "_s +
                         textOf(optIn.properties, u"OptInState") + u", CanModifyOptInPolicy "_s +
                         textOf(optIn.properties, u"CanModifyOptInPolicy") + u", OptInCodeTimeout "_s +
                         textOf(optIn.properties, u"OptInCodeTimeout")),
              consent ? u"consent is needed: the program opens no session and says how to turn it off (step 9); amt5 "
                        u"L3 (how the engine refuses a session under consent) is not seen, as none is asked for"_s
                      : u"no consent needed: sessions may open"_s);
    }

    // How many signed questions one nonce takes, and what ends it; whether the engine closes its line after that 401
    // (R3); and, over TLS, whether a nonce is taken on another line.
    void nonceItems()
    {
        if (m_wsman->refused()) {
            found(u"nonce.uses"_s, u"not run: the password was refused"_s, u"nothing more was sent"_s);
            return;
        }
        // On a line of its own: a real engine let a question without the password in on a line it had taken a signed
        // one on (step 6, over TLS), and gave no nonce.
        m_wsman->dropLine();
        const Asked fresh = m_wsman->renew(u"nonce.uses: a fresh nonce, on a new line"_s);
        if (!fresh.error.isEmpty()) {
            found(u"nonce.uses"_s, u"not read: "_s + fresh.error, u"nothing more was sent"_s);
            return;
        }
        if (fresh.answer.saysClose()) {
            // Nothing more on a line its engine said it closes, as the program sends nothing more on one: a real
            // engine closed it some 9 ms after its 401, under the first use (step 6).
            m_wsman->dropLine();
        }
        QElapsedTimer since;
        since.start();
        int uses = 0;
        bool ended = false;
        while (uses < m_waits.mostNonceUses && !ended) {
            const Asked once =
                m_wsman->once(amt::getOf(amt::generalSettings), u"nonce.uses: use "_s + QString::number(uses + 1));
            if (!once.answered || once.status == 401) {
                ended = true;
                nonceEnded(once, uses, since.elapsed());
            } else {
                ++uses;
            }
        }
        if (!ended) {
            found(u"nonce.uses"_s,
                  QString::number(uses) + u" signed questions under one nonce, every one taken, in "_s +
                      QString::number(since.elapsed()) + u" ms (the kit stops there)"_s,
                  u"a command needs three under one nonce (identity, the power read, the command: L11, amt7 M2): "
                  u"holds"_s);
        }
        if (m_place.plain) {
            found(u"nonce.across-lines"_s, u"not asked over plain HTTP"_s,
                  u"T1: over plain HTTP the program signs only on the line it asked without the password"_s);
            return;
        }
        const Asked here = m_wsman->ask(amt::getOf(amt::generalSettings), u"nonce.across-lines: on the line in hand"_s);
        if (!here.ok()) {
            found(u"nonce.across-lines"_s, u"not read: "_s + here.error, u"nothing more was sent"_s);
            return;
        }
        m_wsman->dropLine();
        const Asked there =
            m_wsman->once(amt::getOf(amt::generalSettings), u"nonce.across-lines: the same nonce on a new line"_s);
        found(u"nonce.across-lines"_s,
              !there.answered       ? u"no answer: "_s + there.error
              : there.status == 401 ? u"401 on the new line (stale "_s + yesNo(there.stale) + u")"_s
                                    : u"taken on the new line ("_s + QString::number(there.status) + u")"_s,
              u"over TLS the program signs on whichever line Qt gives, with the nonce in hand: taken, nothing more; "
              u"refused, a new line costs one 401 first"_s);
    }
    void nonceEnded(const Asked& once, int uses, qint64 ms)
    {
        if (!once.answered) {
            found(u"nonce.uses"_s, QString::number(uses) + u" signed questions taken, then no answer: "_s + once.error,
                  u"its line ended under a signed question"_s);
            return;
        }
        found(u"nonce.uses"_s,
              QString::number(uses) + u" signed questions under one nonce, then a "_s +
                  (once.stale ? u"401 saying it ran out (stale)"_s : u"plain 401 (not stale)"_s) + u" after "_s +
                  QString::number(ms) + u" ms"_s,
              (uses >= 3 ? u"a command's three questions under one nonce (L11, amt7 M2): hold"_s
                         : u"DOES NOT HOLD: a command's three questions under one nonce (L11, amt7 M2) do not fit"_s) +
                  (once.stale ? QString()
                              : u"; a plain no to a nonce taken before is asked once more by the program (N2)"_s));
        RawLine* const line = m_wsman->line();
        const bool closed = line != nullptr && line->endsWithin(m_waits.lingerMs);
        const QString seen =
            closed ? u"closed by the engine "_s + QString::number(line->endedAfterAnswerMs()) + u" ms after the 401"_s
                   : u"kept for the "_s + QString::number(m_waits.lingerMs) + u" ms watched"_s;
        found(u"line.after-401-to-a-used-nonce"_s,
              seen + u" (Connection: close "_s + (once.answer.saysClose() ? u"said)"_s : u"not said)"_s),
              closed ? u"R3: the program's once more after a nonce that ran out goes on a new line (asked without the "
                       u"password first over plain HTTP)"_s
                     : u"R3: the program's once more goes on the same line"_s);
    }

    // A listing forced to one instance a page, under nonces that change between its pages (N6).
    void listingItem()
    {
        const Listing listed = list(cim("CIM_SoftwareIdentity"), u"CIM_SoftwareIdentity (one a page)"_s, 1);
        const QString value = QString::number(listed.pages) + u" pages of one instance each ("_s +
                              QString::number(listed.items.size()) + u" instances"_s +
                              (listed.whole ? u", whole"_s : u", not whole: "_s + listed.error) +
                              u"); the nonce changed before "_s + QString::number(listed.changes) + u" of them"_s +
                              (listed.changes == 0 ? QString()
                               : listed.takenAfterAChange == listed.changes
                                   ? u", and the listing's context was taken after each change"_s
                                   : u", and the listing's context was NOT taken after a change"_s);
        found(u"listing"_s, value,
              u"N6: the program starts a listing again when the nonce changes between its pages, once, and fails it at "
              u"a second change; a context taken after a change says that going on is safe"_s);
    }

    void lookItem()
    {
        if (m_wsman->refused()) {
            found(u"look"_s, u"not run: the password was refused"_s, u"nothing more was sent"_s);
            return;
        }
        std::unique_ptr<AmtDevice> device = driver(u"health"_s);
        const core::Status status = lookedAt(*device, m_waits.lookWithinMs);
        device.reset();
        settle();
        found(u"look"_s, statusText(status), u"what the card says of this PC in the view \"health\" (no session)"_s);
    }

    void r26Item()
    {
        QStringList where;
        int refused = 0;
        for (const Answer& answer : std::as_const(m_seen)) {
            const QStringList odd = odditiesIn(answer.body);
            if (odd.isEmpty()) {
                continue;
            }
            refused += amt::soapOf(answer.status, answer.header("Content-Type"), answer.body) ? 0 : 1;
            where.append(odd.join(u" and "_s) + u" in a "_s + QString::number(answer.status));
        }
        if (where.isEmpty()) {
            found(u"r26"_s, u"none in "_s + QString::number(m_seen.size()) + u" answers"_s,
                  u"the program's reader refuses an answer with a comment, character data or an instruction after its "
                  u"declaration (T8); no answer here holds one: holds"_s);
            return;
        }
        found(u"r26"_s,
              QString::number(where.size()) + u" of "_s + QString::number(m_seen.size()) + u" answers: "_s +
                  where.join(u"; "_s) + u"; refused by the program's reader: "_s + QString::number(refused),
              u"DOES NOT HOLD: the program refuses such answers (bad_response) where it reads them"_s);
    }

    // --- The acts ---

    QString watchPower(std::optional<qint64> until, int withinMs)
    {
        QElapsedTimer since;
        since.start();
        QStringList seen;
        std::optional<qint64> last;
        bool first = true;
        while (since.elapsed() < withinMs) {
            const std::optional<qint64> now = powerRead(u"CIM_AssociatedPowerManagementService (watched)"_s).state;
            if (first || now != last) {
                seen.append((now ? QString::number(*now) : u"?"_s) + u" at +"_s +
                            QString::number(static_cast<double>(since.elapsed()) / 1000.0, 'f', 1) + u" s"_s);
                last = now;
                first = false;
            }
            if (until && now == until) {
                break;
            }
            pause(m_waits.pollMs);
        }
        return seen.join(u", "_s) + u" (watched "_s +
               QString::number(static_cast<double>(since.elapsed()) / 1000.0, 'f', 1) + u" s, every "_s +
               QString::number(m_waits.pollMs) + u" ms)"_s;
    }

    bool powerAct(const QString& name, const QString& kind, std::optional<qint64> until, int watchMs,
                  const QString& meaning)
    {
        std::unique_ptr<AmtDevice> device = driver(u"health"_s);
        m_trace.note(u"the card before the press: "_s + statusText(lookedAt(*device, m_waits.lookWithinMs)));
        QElapsedTimer took;
        took.start();
        const base::Result<core::Done> said = pressedOn(*device, core::Action::plain(kind), m_waits.actWithinMs);
        found(u"act."_s + name, doneText(said) + u" after "_s + QString::number(took.elapsed()) + u" ms"_s,
              u"the driver's words for the press ("_s + kind + u")"_s);
        device.reset();
        settle();
        found(u"act."_s + name + u".seen"_s, watchPower(until, watchMs), meaning);
        return said.ok();
    }

    bool biosAct(bool isOn)
    {
        std::unique_ptr<AmtDevice> device = driver(u"health"_s);
        m_trace.note(u"the card before the press: "_s + statusText(lookedAt(*device, m_waits.lookWithinMs)));
        core::Action action = core::Action::plain(u"bios_setup"_s);
        action.askedOn = isOn;
        QElapsedTimer took;
        took.start();
        const base::Result<core::Done> said = pressedOn(*device, action, m_waits.actWithinMs);
        found(u"act.bios_setup"_s, doneText(said) + u" after "_s + QString::number(took.elapsed()) + u" ms"_s,
              u"amt7: done is the Put taken with its list, the role taken (0 or 4096, not told apart) and the power "
              u"command taken ("_s +
                  (isOn ? u"a reset, the PC on"_s : u"power on, the PC off"_s) + u")"_s);
        device.reset();
        settle();
        // BIOSSetup, the power and the role, until BIOSSetup reads off, or the role reads not next (2) after the press
        // took it: the start used it (a real engine said next for some 25 s, until it booted, step 6).
        QElapsedTimer since;
        since.start();
        QStringList seen;
        QString last;
        bool seenNext = false;
        bool used = false;
        while (since.elapsed() < m_waits.setupWatchMs) {
            const Got settings = get(amt::bootSettings, u"AMT_BootSettingData (watched)"_s);
            const std::optional<qint64> power = powerRead(u"CIM_AssociatedPowerManagementService (watched)"_s).state;
            const RoleRead role = roleRead(u"CIM_ElementSettingData (watched)"_s);
            const QString now = u"BIOSSetup "_s + (settings.read ? textOf(settings.properties, u"BIOSSetup") : u"?"_s) +
                                u", PowerState "_s + (power ? QString::number(*power) : u"?"_s) + u", "_s +
                                role.words();
            if (now != last) {
                seen.append(now + u" at +"_s + QString::number(static_cast<double>(since.elapsed()) / 1000.0, 'f', 1) +
                            u" s"_s);
                last = now;
            }
            if (settings.read && textOf(settings.properties, u"BIOSSetup") == u"false"_s) {
                break;
            }
            used = said.ok() && role.next == std::optional<qint64>(2);
            seenNext = seenNext || role.next == std::optional<qint64>(1) || role.next == std::optional<qint64>(3);
            if (used) {
                break;
            }
            pause(m_waits.setupPollMs);
        }
        found(u"act.bios_setup.after"_s, seen.join(u"; "_s),
              last.startsWith(u"BIOSSetup false"_s)
                  ? u"amt7 L3: a look reads BIOSSetup off after the start, and the card's note goes: holds"_s
              : used ? u"amt7 L3: BIOSSetup stays as Put, and the role reads not next after the start: a look goes by "
                       u"the role, never by BIOSSetup alone, and the card's note goes: holds"_s
              : seenNext
                  ? u"amt7 L3: BIOSSetup and the role both still read on: DOES NOT HOLD within the watch (the PC "
                    u"was not seen to start, or the engine does not say the role so)"_s
                  : u"amt7 L3: BIOSSetup still reads on, and the role never read next: DOES NOT HOLD within the "
                    u"watch (how the engine says the role: bios.role)"_s);
        return said.ok();
    }

    bool kvmAct()
    {
        std::unique_ptr<AmtDevice> device = driver(u"health"_s);
        m_trace.note(u"the card before the press: "_s + statusText(lookedAt(*device, m_waits.lookWithinMs)));
        QElapsedTimer took;
        took.start();
        const base::Result<core::Done> said = pressedOn(*device, core::Action::plain(u"kvm_on"_s), m_waits.actWithinMs);
        found(u"act.kvm_on"_s, doneText(said) + u" after "_s + QString::number(took.elapsed()) + u" ms"_s,
              u"the switch (RequestStateChange 2) and, where the listener was off, its Put"_s);
        device.reset();
        settle();
        static_cast<void>(state(u"act.kvm_on.after"_s));
        return said.ok();
    }

    bool sessionAct()
    {
        std::unique_ptr<AmtDevice> device = driver(u"stills"_s);
        m_trace.note(u"the card before the session: "_s + statusText(lookedAt(*device, m_waits.lookWithinMs)));
        QElapsedTimer took;
        took.start();
        const base::Result<core::Snapshot> still = stillOf(*device, m_waits.stillWithinMs);
        const bool came = still && still.value().still;
        found(u"act.session"_s,
              came ? u"a still came after "_s + QString::number(took.elapsed()) + u" ms ("_s +
                         QString::number(still.value().picture.size()) + u" bytes of picture)"_s
                   : u"no still within "_s + QString::number(took.elapsed()) + u" ms: "_s +
                         (still ? u"a picture that is no still"_s : errorText(still.error())),
              u"amt5: a session over TLS from Qt, Intel's handshake (Digest, MD5, nc 00000002) and RFB inside "
              u"(RGB565); amt5 L3 under consent is not reached: the driver opens none there"_s);
        device.reset();
        settle();
        QElapsedTimer since;
        since.start();
        std::optional<qint64> sapState;
        while (since.elapsed() < m_waits.sessionEndMs) {
            sapState = wholeIn(get(cim("CIM_KVMRedirectionSAP"), u"CIM_KVMRedirectionSAP (watched)"_s).properties,
                               u"EnabledState");
            if (sapState != std::optional<qint64>(2)) {
                break;
            }
            pause(m_waits.pollMs);
        }
        found(u"act.session.closed"_s,
              u"EnabledState "_s + (sapState ? QString::number(*sapState) : u"?"_s) + u" after "_s +
                  QString::number(since.elapsed()) + u" ms"_s,
              sapState == std::optional<qint64>(2)
                  ? u"the engine still says a session is open: the next viewer would be told it is in use"_s
                  : u"the session the card took is over, as the engine says"_s);
        return came;
    }

    // One deliberate wrong password, never more (R3's open item): on a line of its own, asked without the password
    // first, then signed with a made-up one; whether the engine closes that line after its 401; then, after a pause,
    // the record's password once.
    bool wrongPassword()
    {
        Wsman wrongWay(m_place, *m_account, m_trace, m_waits, m_seen);
        const Asked first = wrongWay.renew(u"wrong_password: asked without the password"_s);
        if (!first.error.isEmpty()) {
            found(u"act.wrong_password"_s, u"not run: "_s + first.error, u"nothing signed was sent"_s);
            return false;
        }
        if (first.answer.saysClose()) {
            wrongWay.dropLine(); // (nothing more on a line said to close: nonceItems)
        }
        QString madeUp = u"Kit-"_s + QUuid::createUuid().toString(QUuid::Id128) + u"-x9"_s;
        m_trace.knowPassword(madeUp);
        const Asked wrong = wrongWay.once(amt::getOf(amt::generalSettings),
                                          u"wrong_password: signed with a made-up password"_s, QStringView(madeUp));
        core::wipeInPlace(madeUp);
        if (!wrong.answered) {
            found(u"act.wrong_password"_s, u"no answer: "_s + wrong.error, u"nothing more was sent"_s);
            return false;
        }
        RawLine* const line = wrongWay.line();
        const bool closed = line != nullptr && line->endsWithin(m_waits.lingerMs);
        const QString seen =
            closed ? u"closed by the engine "_s + QString::number(line->endedAfterAnswerMs()) + u" ms after it"_s
                   : u"kept for the "_s + QString::number(m_waits.lingerMs) + u" ms watched"_s;
        found(u"act.wrong_password"_s,
              (wrong.status == 401 ? u"401"_s : u"answered "_s + QString::number(wrong.status)) + u" (stale "_s +
                  yesNo(wrong.stale) + u"); its line "_s + seen + u" (Connection: close "_s +
                  (wrong.answer.saysClose() ? u"said)"_s : u"not said)"_s),
              closed ? u"R3: the engine closes its line after a signed 401: the path where a changed password is held "
                       u"back without a verdict (R3's open item) is the real one"_s
                     : u"R3: the engine keeps its line after a signed 401: the program's usual path"_s);
        pause(m_waits.afterWrongMs);
        Wsman rightWay(m_place, *m_account, m_trace, m_waits, m_seen);
        const Asked right =
            rightWay.ask(amt::getOf(amt::generalSettings), u"wrong_password: the record's password after it"_s);
        found(u"act.wrong_password.after"_s,
              right.ok()           ? u"taken "_s + QString::number(m_waits.afterWrongMs) + u" ms after the wrong one"_s
              : rightWay.refused() ? u"refused: the engine holds this address after one wrong try"_s
                                   : u"not read: "_s + right.error,
              u"the program takes a no to a password the engine took before for the engine refusing this PC (16 "
              u"minutes, then a last try)"_s);
        return wrong.status == 401;
    }

    Place m_place;
    Waits m_waits;
    Program m_program;
    Trace& m_trace;
    const Account* m_account;
    QList<Answer> m_seen;
    std::unique_ptr<Wsman> m_wsman;
    QString m_number;
    QByteArray m_shownAtTls;
    bool m_pinDiffers = false;
    QStringList m_only;
};

// The program's own times for a real engine; the pacing and the setup note the kit's own, in memory.
Program realProgram(const Place& place)
{
    Program made;
    made.pace.pacing = std::make_shared<core::SignInPacing>();
    made.pace.signIns = std::make_shared<core::AmtSignIns>();
    made.times.overrides = std::make_shared<core::SetupOverrides>();
    made.times.screen.redirectionPorts = {{place.tlsPort, place.tlsRedirection},
                                          {place.plainPort, place.plainRedirection}};
    return made;
}

// --- The stand-in's proofs -------------------------------------------------------------------------------------------

// A certificate of the tests' own (tools/make_testdata.ps1), and its fingerprint, as a card pins it.
Tls tlsOf(const char* name)
{
    const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
    return {folder + QLatin1StringView(name) + QStringLiteral(".crt"),
            folder + QLatin1StringView(name) + QStringLiteral(".key")};
}
QByteArray fingerprintOf(const char* name)
{
    return StandIn::certificateIn(tlsOf(name).certificateFile).digest(QCryptographicHash::Sha256);
}

// The kit's waits, made short for engines on this PC.
Waits quickWaits()
{
    Waits made;
    made.lineMs = 3000;
    made.answerMs = 5000;
    made.lingerMs = 500;
    made.tcpMs = 4000;
    made.probeMs = 15'000;
    made.mostNonceUses = 12;
    made.mostPages = 10;
    made.pollMs = 100;
    made.powerWatchMs = 1500;
    made.gracefulWatchMs = 1500;
    made.setupWatchMs = 1500;
    made.setupPollMs = 200;
    made.stillWithinMs = 15'000;
    made.sessionEndMs = 4000;
    made.afterWrongMs = 200;
    made.actWithinMs = 20'000;
    made.lookWithinMs = 15'000;
    return made;
}

// The program's own times made short, as its tests make them (test_amt_screen's), at the stand-ins' ports.
Program standProgram(const Place& place)
{
    Program made = realProgram(place);
    made.pace.connectWithinMs = 2000;
    made.pace.quietMs = 1500;
    made.pace.signInQuietMs = 1500;
    made.pace.transferMs = 2000;
    AmtDevice::Times& times = made.times;
    times.freshMs = 1000;
    times.retryLookMs = 400;
    times.hiccupMs = 4500;
    times.confirmWithinMs = 3000;
    times.confirmEveryMs = 200;
    times.followUpMs = {200, 400};
    core::AmtScreenTimes& screen = times.screen;
    screen.limits.openingMs = 2000;
    screen.limits.handshakeMs = 3000;
    screen.limits.lookPaceMs = 100;
    screen.limits.livePaceMs = 50;
    screen.limits.idleMs = 5000;
    screen.limits.tickMs = 50;
    screen.limits.beforeStepMs = 700;
    screen.limits.beforeWithinMs = 3000;
    screen.limits.inputWaitMs = 3000;
    screen.stillRetryMs = 100;
    screen.stillWaitMs = 5000;
    screen.badHoldMs = 100;
    screen.inUseMostMs = 400;
    screen.bridgeMs = 3000;
    screen.kvmEveryMs = 0;
    screen.offerWaitMs = 2500;
    screen.offerEveryMs = 100;
    return made;
}

// Two stand-in engines as one PC's ports: one over TLS (its WS-Management port and its redirection port two above it,
// as 16993 and 16995) and one plain (as 16992 and 16994); the kit's run on them with short waits, its trace in a folder
// of the test's own, the account as a record would hold it.
class StandRun {
public:
    explicit StandRun(bool plainWay, const QString& password = u"Kit-Trial-7f3e"_s) : m_password(password.toUtf8())
    {
        tls.password = engines;
        plain.password = engines;
        place.host = u"127.0.0.1"_s;
        place.tlsPort = tls.port();
        place.tlsRedirection = tls.redirectionPort();
        place.plainPort = plain.port();
        place.plainRedirection = plain.redirectionPort();
        place.plain = plainWay;
        place.pin = fingerprintOf("first");
        account.user = u"admin"_s;
        QString typed = password;
        account.password = core::SecretText::takenFrom(typed);
        trace = std::make_unique<Trace>(m_folder.path() + u"/run"_s);
        trace->knowPassword(account.password.view()); // (as a real run's)
    }
    StandRun(const StandRun&) = delete;
    StandRun& operator=(const StandRun&) = delete;
    StandRun(StandRun&&) = delete;
    StandRun& operator=(StandRun&&) = delete;
    // (Its trace's files closed before their folder goes.)
    ~StandRun() { trace.reset(); }

    bool ready() const { return tls.isListening() && plain.isListening() && trace->isOpen(); }
    std::unique_ptr<Kit> kit(bool withTheAccount = true)
    {
        return std::make_unique<Kit>(place, quickWaits(), standProgram(place), *trace,
                                     withTheAccount ? &account : nullptr);
    }
    // Every secret the stand-ins handed out or were sent, and the password: none of which is in the trace as it is.
    QList<QByteArray> secrets() const
    {
        QList<QByteArray> all = tls.noncesHandedOut + tls.signedWith + plain.noncesHandedOut + plain.signedWith;
        all.append(m_password);
        all.append(engines);
        all.removeAll(QByteArray());
        return all;
    }

    static constexpr char engines[] = "Kit-Trial-7f3e";
    AmtByHand tls{tlsOf("first")};
    AmtByHand plain;
    Place place;
    Account account;
    std::unique_ptr<Trace> trace;

private:
    QTemporaryDir m_folder;
    QByteArray m_password;
};

// Where any of `secrets` is in a file of the folder as it is: "<file>: <its tag>" for each.
QStringList leaksIn(const QString& folder, const QList<QByteArray>& secrets)
{
    QStringList found;
    for (const QFileInfo& info : QDir(folder).entryInfoList(QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly)) {
            found.append(info.fileName() + u": unread"_s);
            continue;
        }
        const QByteArray text = file.readAll();
        for (const QByteArray& secret : secrets) {
            if (!secret.isEmpty() && text.contains(secret)) {
                found.append(info.fileName() + u": "_s + QString::fromLatin1(tagOf(secret)));
            }
        }
    }
    return found;
}

QByteArray fileText(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// What an engine was asked that changes anything, or was done to it: nothing, after reads alone.
QString whatChanged(const AmtByHand& engine)
{
    QStringList said;
    for (const AmtByHand::PowerChange& change : engine.powerChanges) {
        said.append(u"power "_s + QString::number(change.asked));
    }
    for (const QByteArray& step : engine.bootSteps + engine.kvmChanges + engine.consentSteps) {
        said.append(QString::fromLatin1(step));
    }
    for (const std::pair<QByteArray, QByteArray>& request : engine.requests) {
        if (request.first != "Get" && request.first != "Enumerate" && request.first != "Pull") {
            said.append(QString::fromLatin1(request.first + ' ' + request.second));
        }
    }
    if (engine.kvmSessions > 0 || engine.redirections > 0 || engine.serialSessions > 0) {
        said.append(u"redirections "_s + QString::number(engine.redirections));
    }
    if (engine.rejections > 0) {
        said.append(u"refused sign-ins "_s + QString::number(engine.rejections));
    }
    return said.join(u"; "_s);
}

// The questions an engine took that are no reads: "<what> <class>", in order.
QByteArrayList commandsTo(const AmtByHand& engine)
{
    QByteArrayList made;
    for (const std::pair<QByteArray, QByteArray>& request : engine.requests) {
        if (request.first != "Get" && request.first != "Enumerate" && request.first != "Pull") {
            made.append(request.first + ' ' + request.second);
        }
    }
    return made;
}

// Every item a read run writes over TLS, pinned: docs/amt-step6.md's table.
const QStringList& everyReadItem()
{
    static const QStringList items{u"tls.16993"_s,
                                   u"tls.16995"_s,
                                   u"plain.16992"_s,
                                   u"plain.16994"_s,
                                   u"probe.16993"_s,
                                   u"probe.16992"_s,
                                   u"challenge"_s,
                                   u"line.after-unsigned-401"_s,
                                   u"general"_s,
                                   u"identity"_s,
                                   u"identity.program"_s,
                                   u"power"_s,
                                   u"bios.offer"_s,
                                   u"bios.settings"_s,
                                   u"bios.put"_s,
                                   u"bios.role"_s,
                                   u"bios.config"_s,
                                   u"kvm.listener"_s,
                                   u"kvm.sap"_s,
                                   u"kvm.settings"_s,
                                   u"session-timeout"_s,
                                   u"control-mode"_s,
                                   u"consent"_s,
                                   u"nonce.uses"_s,
                                   u"nonce.across-lines"_s,
                                   u"listing"_s,
                                   u"look"_s,
                                   u"r26"_s,
                                   u"signed"_s};
    return items;
}

} // namespace

class TestAmtReal : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        // The probe chooses Windows' own TLS, which is refused once TLS is in use: one is made before anything else
        // touches TLS (the stand-ins do).
        const core::KvmProbe firstProbe;
        QVERIFY(core::useWindowsOwnTls());
    }

    // --- The owner's run (docs/amt-step6.md) ------------------------------------------------------------------------

    void aRealEngine()
    {
        const QString host = qEnvironmentVariable("QKVM_AMT_REAL").trimmed();
        if (host.isEmpty()) {
            QSKIP("No PC named: QKVM_AMT_REAL=<address> runs the kit against a real engine (docs/amt-step6.md).");
        }
        // What is asked of the kit is judged before anything goes anywhere.
        const QString act = qEnvironmentVariable("QKVM_AMT_REAL_ACT").trimmed();
        QVERIFY2(act.isEmpty() || isOneAct(act),
                 qPrintable(u"QKVM_AMT_REAL_ACT names no act of the kit (one of "_s + actNames().join(u", "_s) +
                            u", and one alone): nothing was sent."_s));
        QVERIFY2(isAHost(host),
                 "QKVM_AMT_REAL is a PC's address or name alone (no scheme, port or path): nothing was sent.");
        Place place;
        place.host = host;
        place.plain = qEnvironmentVariable("QKVM_AMT_REAL_PLAIN") == u"1"_s;
        if (const QString pin = qEnvironmentVariable("QKVM_AMT_REAL_PIN"); !pin.isEmpty()) {
            place.pin = pinFrom(pin);
            QVERIFY2(!place.pin.isEmpty(),
                     "QKVM_AMT_REAL_PIN is the certificate's sha256 as 64 hex digits: nothing was sent.");
        }
        const QString root = qEnvironmentVariable("QKVM_AMT_REAL_TRACE", QDir::tempPath() + u"/qkvm-amt-real"_s);
        const QString folder = root + u"/"_s + QDateTime::currentDateTimeUtc().toString(u"yyyyMMdd-HHmmss"_s) + u"-"_s +
                               (act.isEmpty() ? u"reads"_s : act);
        Trace trace(folder);
        QVERIFY2(trace.isOpen(), qPrintable(u"The trace folder could not be written: "_s + folder));
        bool ran = true;
        base::Result<Account> account = accountFrom(host);
        {
            const Routing routing(trace);
            qInfo().noquote() << "The trace goes to" << folder;
            if (account) {
                trace.knowPassword(account.value().password.view());
            } else {
                trace.finding(u"record"_s, QString::fromStdString(account.error().message),
                              u"the reads that need the account are not asked"_s);
            }
            Kit kit(place, Waits{}, realProgram(place), trace, account ? &account.value() : nullptr);
            if (act.isEmpty()) {
                kit.reads();
            } else {
                ran = kit.act(act);
            }
        }
        for (const QString& line : trace.findings()) {
            qInfo().noquote() << line;
        }
        qInfo().noquote() << "Trace and findings in" << folder << "(the net caught" << trace.caught() << ")";
        QVERIFY2(account.ok(), account ? "" : account.error().message.c_str());
        QVERIFY2(ran, "The act did not run to its end: findings.txt says why.");
    }

    // --- The kit on the stand-ins ----------------------------------------------------------------------------------

    void aReadRunReadsEveryItemAndChangesNothing_data()
    {
        QTest::addColumn<bool>("plainWay");
        QTest::newRow("over TLS, pinned") << false;
        QTest::newRow("plain") << true;
    }
    void aReadRunReadsEveryItemAndChangesNothing()
    {
        QFETCH(bool, plainWay);
        StandRun run(plainWay);
        QVERIFY(run.ready());
        {
            const Routing routing(*run.trace);
            run.kit()->reads();
        }
        for (const QString& item : everyReadItem()) {
            QVERIFY2(run.trace->has(item), qPrintable(u"no finding "_s + item));
        }
        QVERIFY2(run.trace->valueOf(u"challenge"_s).startsWith(u"401, realm Digest:"_s),
                 qPrintable(run.trace->valueOf(u"challenge"_s)));
        const QString number = amt::ownNumber(QString::fromLatin1(run.tls.guid));
        QVERIFY2(run.trace->valueOf(u"identity"_s).startsWith(u"number "_s + number),
                 qPrintable(run.trace->valueOf(u"identity"_s)));
        QVERIFY2(run.trace->valueOf(u"identity.program"_s).endsWith(number),
                 qPrintable(run.trace->valueOf(u"identity.program"_s)));
        QVERIFY2(run.trace->valueOf(u"power"_s).startsWith(u"PowerState 2 (on), offers 2 5 8 10 12"_s),
                 qPrintable(run.trace->valueOf(u"power"_s)));
        // What the engine says of the boot configuration's role, toward the PC, and nothing else counted as it.
        QCOMPARE(run.trace->valueOf(u"bios.role"_s),
                 u"CIM_BootConfigSetting (Intel(r) AMT: Boot Configuration 0) toward CIM_ComputerSystem "
                 u"(CIM_ComputerSystem, ManagedSystem): IsDefault 1, IsCurrent 1, IsNext 2; 1 other instance(s) "
                 u"(IPS_KVMRedirectionSettingData)"_s);
        QVERIFY2(run.trace->valueOf(u"bios.config"_s).contains(u"InstanceID=Intel(r) AMT: Boot Configuration 0"_s),
                 qPrintable(run.trace->valueOf(u"bios.config"_s)));
        QVERIFY2(run.trace->valueOf(u"listing"_s).startsWith(u"6 pages of one instance each (6 instances, whole)"_s),
                 qPrintable(run.trace->valueOf(u"listing"_s)));
        QVERIFY2(run.trace->valueOf(u"look"_s).contains(u"power on"_s), qPrintable(run.trace->valueOf(u"look"_s)));
        QVERIFY2(run.trace->valueOf(u"r26"_s).startsWith(u"none in "_s), qPrintable(run.trace->valueOf(u"r26"_s)));
        QCOMPARE(run.trace->valueOf(u"signed"_s), u"the record's account was taken"_s);
        // Nothing was changed on either engine: reads alone, no session, no refused sign-in.
        QCOMPARE(whatChanged(run.tls), QString());
        QCOMPARE(whatChanged(run.plain), QString());
        QVERIFY((plainWay ? run.plain : run.tls).requests.size() > 20);
        // The trace holds no secret as it is, the nonces of its own questions are in it as their tags, and the net
        // caught nothing the first rule left.
        QCOMPARE(leaksIn(run.trace->folder(), run.secrets()), QStringList());
        const QByteArray log = fileText(run.trace->folder() + u"/trace.log"_s);
        const AmtByHand& signedTo = plainWay ? run.plain : run.tls;
        const auto tagged = [&log](const QByteArray& nonce) { return log.contains(tagOf(nonce)); };
        QVERIFY(std::any_of(signedTo.noncesHandedOut.cbegin(), signedTo.noncesHandedOut.cend(), tagged));
        QVERIFY(log.contains("Authorization: Digest username=\"admin\""));
        QCOMPARE(run.trace->caught(), qsizetype{0});
    }

    // The net and the leak check each see a secret: neither is a check of nothing.
    void theNetAndTheLeakCheckEachSeeASecret()
    {
        const QTemporaryDir folder;
        Trace trace(folder.path() + u"/net"_s);
        QVERIFY(trace.isOpen());
        const QByteArray nonce = "0123456789abcdef0123456789abcdef";
        trace.knowSecret(nonce);
        trace.write("an answer that says " + nonce + " where no header is");
        QCOMPARE(trace.caught(), qsizetype{1});
        QCOMPARE(leaksIn(trace.folder(), {nonce}), QStringList());
        QVERIFY(fileText(trace.folder() + u"/trace.log"_s).contains(tagOf(nonce)));
        QFile planted(trace.folder() + u"/planted.txt"_s);
        QVERIFY(planted.open(QIODevice::WriteOnly));
        planted.write("left as it is: " + nonce);
        planted.close();
        QCOMPARE(leaksIn(trace.folder(), {nonce}).size(), 1);
        // A Digest header's secrets are written as their tags by their names, before the net.
        QCOMPARE(withDigestHidden("Digest realm=\"r\", nonce=\"abc\", response=\"def\", qop=auth, nc=00000001, "
                                  "cnonce=\"ghi\", opaque=jkl"),
                 "Digest realm=\"r\", nonce=\"" + tagOf("abc") + "\", response=\"" + tagOf("def") +
                     "\", qop=auth, nc=00000001, cnonce=\"" + tagOf("ghi") + "\", opaque=" + tagOf("jkl"));
        QCOMPARE(digestSecretsIn("Digest realm=\"r\", nonce=\"abc\", stale=\"false\", qop=\"auth\""),
                 (QList<QByteArray>{"abc"}));
    }

    void eachActSendsItsOneCommand_data()
    {
        QTest::addColumn<QString>("act");
        QTest::addColumn<bool>("plainWay");
        QTest::addColumn<int>("power"); // the PC's power as the act finds it
        // The engine closes its line: 0 never; 1 after a signed 401, at once; 2 after every 401, some 9 ms on, and
        // answers nothing sent on it meanwhile (as a real one did, step 6).
        QTest::addColumn<int>("closes");
        QTest::addColumn<QList<int>>("powerSent");
        QTest::addColumn<QByteArrayList>("commands");
        const QByteArray power = "RequestPowerStateChange CIM_PowerManagementService";
        QTest::newRow("power_on") << u"power_on"_s << false << 8 << 0 << QList<int>{2} << QByteArrayList{power};
        QTest::newRow("power_on, plain") << u"power_on"_s << true << 8 << 0 << QList<int>{2} << QByteArrayList{power};
        QTest::newRow("power_off") << u"power_off"_s << false << 2 << 0 << QList<int>{12} << QByteArrayList{power};
        QTest::newRow("power_cut") << u"power_cut"_s << false << 2 << 0 << QList<int>{8} << QByteArrayList{power};
        QTest::newRow("reset") << u"reset"_s << false << 2 << 0 << QList<int>{10} << QByteArrayList{power};
        const QByteArrayList setup{"Put AMT_BootSettingData", "SetBootConfigRole CIM_BootService", power};
        QTest::newRow("bios_setup, the PC on") << u"bios_setup"_s << false << 2 << 0 << QList<int>{10} << setup;
        QTest::newRow("bios_setup, the PC off") << u"bios_setup"_s << false << 8 << 0 << QList<int>{2} << setup;
        QTest::newRow("bios_setup, every 401 closing its line")
            << u"bios_setup"_s << false << 2 << 2 << QList<int>{10} << setup;
        // Over plain HTTP too: what answers a 401 follows it to a line made anew to its address (T1, step 6).
        QTest::newRow("power_on, plain, every 401 closing its line")
            << u"power_on"_s << true << 8 << 2 << QList<int>{2} << QByteArrayList{power};
        QTest::newRow("bios_setup, plain, every 401 closing its line")
            << u"bios_setup"_s << true << 2 << 2 << QList<int>{10} << setup;
        QTest::newRow("session, plain, every 401 closing its line")
            << u"session"_s << true << 2 << 2 << QList<int>{} << QByteArrayList{};
        QTest::newRow("kvm_on") << u"kvm_on"_s << false << 2 << 0 << QList<int>{}
                                << QByteArrayList{"RequestStateChange CIM_KVMRedirectionSAP",
                                                  "Put AMT_RedirectionService"};
        QTest::newRow("session") << u"session"_s << false << 2 << 0 << QList<int>{} << QByteArrayList{};
        QTest::newRow("wrong_password, its line kept")
            << u"wrong_password"_s << false << 2 << 0 << QList<int>{} << QByteArrayList{};
        QTest::newRow("wrong_password, its line closed")
            << u"wrong_password"_s << false << 2 << 1 << QList<int>{} << QByteArrayList{};
        QTest::newRow("wrong_password, every 401 closing its line")
            << u"wrong_password"_s << false << 2 << 2 << QList<int>{} << QByteArrayList{};
    }
    void eachActSendsItsOneCommand()
    {
        QFETCH(QString, act);
        QFETCH(bool, plainWay);
        QFETCH(int, power);
        QFETCH(int, closes);
        QFETCH(QList<int>, powerSent);
        QFETCH(QByteArrayList, commands);
        StandRun run(plainWay);
        QVERIFY(run.ready());
        AmtByHand& engine = plainWay ? run.plain : run.tls;
        const AmtByHand& other = plainWay ? run.tls : run.plain;
        engine.power = power;
        engine.closesAfterARefusal = closes > 0;
        if (closes == 2) {
            engine.closesAfterAChallenge = 1000;
            engine.closesAfterMs = 9;
        }
        if (act == u"kvm_on"_s) {
            engine.kvm = AmtByHand::Kvm::Disabled;
            engine.listener = false;
        }
        bool ran = false;
        {
            const Routing routing(*run.trace);
            ran = run.kit()->act(act);
        }
        QVERIFY2(ran, qPrintable(run.trace->valueOf(u"act."_s + act)));
        if (act != u"wrong_password"_s) {
            // The program's look before the act, signed in to as the act is.
            QFile log(run.trace->folder() + u"/trace.log"_s);
            QVERIFY(log.open(QIODevice::ReadOnly));
            const QByteArray all = log.readAll();
            const qsizetype at = all.indexOf("the card before the ");
            QVERIFY(at >= 0);
            const QByteArray look = all.mid(at, all.indexOf('\n', at) - at);
            const bool good = look.contains(": state online") || look.contains(": state no_signal");
            QVERIFY2(good && !look.contains(" error "), look.constData());
        }
        QList<int> sent;
        for (const AmtByHand::PowerChange& change : engine.powerChanges) {
            sent.append(change.asked);
        }
        QCOMPARE(sent, powerSent);
        QCOMPARE(commandsTo(engine), commands);
        QCOMPARE(other.requests.size(), 0);
        QCOMPARE(other.signIns, 0);
        if (act == u"bios_setup"_s) {
            QCOMPARE(engine.bootPuts.size(), 1);
            QCOMPARE(engine.bootPuts.first().value("BIOSSetup"), QByteArray("true"));
            QCOMPARE(engine.bootSteps.size(), 3);
            QCOMPARE(engine.bootSteps.first(), QByteArray("Put BIOSSetup=true"));
            QVERIFY(engine.bootSteps.at(1).startsWith("Role=1 of "));
            QCOMPARE(engine.bootSteps.last(), "Role used by " + QByteArray::number(powerSent.value(0)));
            // BIOSSetup as Put after the start, as a real engine left it, and the role not next: L3 holds.
            QVERIFY2(run.trace->valueOf(u"act.bios_setup.after"_s).startsWith(u"BIOSSetup true"_s),
                     qPrintable(run.trace->valueOf(u"act.bios_setup.after"_s)));
            const QStringList said = run.trace->findings();
            const auto after = std::ranges::find_if(
                said, [](const QString& line) { return line.startsWith(u"act.bios_setup.after: "_s); });
            QVERIFY(after != said.end());
            QVERIFY2(after->endsWith(u"the card's note goes: holds"_s), qPrintable(*after));
            // The role, read before the press and watched after it.
            const QString role = u"boot configuration IsNext 2 toward CIM_ComputerSystem"_s;
            QVERIFY2(run.trace->valueOf(u"act.before"_s).contains(role),
                     qPrintable(run.trace->valueOf(u"act.before"_s)));
            QVERIFY2(run.trace->valueOf(u"act.bios_setup.after"_s).contains(u", IsNext 2 toward CIM_ComputerSystem"_s),
                     qPrintable(run.trace->valueOf(u"act.bios_setup.after"_s)));
        } else {
            QCOMPARE(engine.bootPuts.size(), 0);
        }
        if (act == u"kvm_on"_s) {
            QCOMPARE(engine.kvmChanges, (QByteArrayList{"RequestedState=2", "ListenerEnabled=true"}));
        } else {
            QCOMPARE(engine.kvmChanges, QByteArrayList());
        }
        if (act == u"session"_s) {
            QCOMPARE(engine.kvmSessions, 1);
            QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 3000);
            QVERIFY2(run.trace->valueOf(u"act.session"_s).startsWith(u"a still came after"_s),
                     qPrintable(run.trace->valueOf(u"act.session"_s)));
        } else {
            QCOMPARE(engine.kvmSessions, 0);
        }
        if (act == u"wrong_password"_s) {
            QCOMPARE(engine.rejections, 1);
            const QString said = run.trace->valueOf(u"act.wrong_password"_s);
            QVERIFY2(said.startsWith(u"401 (stale no); its line "_s + (closes > 0 ? u"closed"_s : u"kept"_s)),
                     qPrintable(said));
            QVERIFY2(run.trace->valueOf(u"act.wrong_password.after"_s).startsWith(u"taken"_s),
                     qPrintable(run.trace->valueOf(u"act.wrong_password.after"_s)));
        } else {
            QCOMPARE(engine.rejections, 0);
        }
        QCOMPARE(engine.consentSteps, QByteArrayList());
        QCOMPARE(leaksIn(run.trace->folder(), run.secrets()), QStringList());
        QCOMPARE(run.trace->caught(), qsizetype{0});
    }

    void anActNotNamedOrSeveralIsRefusedAndSendsNothing_data()
    {
        QTest::addColumn<QString>("said");
        QTest::addColumn<bool>("isAct");
        QTest::newRow("one act") << u"power_on"_s << true;
        QTest::newRow("two, with a comma") << u"power_on,reset"_s << false;
        QTest::newRow("two, with a blank") << u"power_on reset"_s << false;
        QTest::newRow("in other letters") << u"Power_On"_s << false;
        QTest::newRow("none of the kit's") << u"dance"_s << false;
        QTest::newRow("nothing") << QString() << false;
    }
    void anActNotNamedOrSeveralIsRefusedAndSendsNothing()
    {
        QFETCH(QString, said);
        QFETCH(bool, isAct);
        QCOMPARE(isOneAct(said), isAct);
        if (isAct) {
            return;
        }
        StandRun run(false);
        QVERIFY(run.ready());
        {
            const Routing routing(*run.trace);
            QVERIFY(!run.kit()->act(said));
        }
        QVERIFY2(run.trace->valueOf(u"act"_s).startsWith(u"refused"_s), qPrintable(run.trace->valueOf(u"act"_s)));
        for (const AmtByHand* engine : {&run.tls, &run.plain}) {
            QCOMPARE(engine->unsignedAsked, 0);
            QCOMPARE(engine->signIns, 0);
            QCOMPARE(engine->requests.size(), 0);
        }
    }

    // A refused password goes once, and nothing signed after it, through the program's classes neither.
    void aRefusedPasswordGoesOnceAndStops()
    {
        StandRun run(false, u"Not-The-Password-1"_s);
        QVERIFY(run.ready());
        {
            const Routing routing(*run.trace);
            run.kit()->reads({u"general"_s, u"identity"_s, u"power"_s, u"bios"_s, u"nonce"_s, u"look"_s});
        }
        QCOMPARE(run.tls.rejections, 1);
        QCOMPARE(run.tls.signIns, 1);
        QCOMPARE(run.tls.requests.size(), 0);
        QVERIFY2(run.trace->valueOf(u"signed"_s).contains(u"refused, once"_s),
                 qPrintable(run.trace->valueOf(u"signed"_s)));
        QVERIFY(run.trace->valueOf(u"identity.program"_s).startsWith(u"not run"_s));
        QVERIFY(run.trace->valueOf(u"look"_s).startsWith(u"not run"_s));
        QCOMPARE(leaksIn(run.trace->folder(), run.secrets()), QStringList());
    }

    // R4: whether the engine closes its line after a 401 to a question without the password.
    void theLineAfterAnUnsigned401IsSeen_data()
    {
        QTest::addColumn<int>("closes");
        QTest::addColumn<QString>("said");
        QTest::newRow("kept") << 0 << u"kept"_s;
        QTest::newRow("closed") << 1 << u"closed"_s;
    }
    void theLineAfterAnUnsigned401IsSeen()
    {
        QFETCH(int, closes);
        QFETCH(QString, said);
        StandRun run(false);
        QVERIFY(run.ready());
        run.tls.closesAfterAChallenge = closes;
        {
            const Routing routing(*run.trace);
            run.kit()->reads({u"challenge"_s});
        }
        const QString seen = run.trace->valueOf(u"line.after-unsigned-401"_s);
        QVERIFY2(seen.startsWith(said), qPrintable(seen));
        QVERIFY2(seen.endsWith(closes > 0 ? u"(Connection: close said)"_s : u"(Connection: close not said)"_s),
                 qPrintable(seen));
        QCOMPARE(run.tls.signIns, 0);
    }

    // How many signed questions a nonce takes and what ends it; and R3: whether the engine closes its line after that
    // 401. Asked after a signed read, as in a whole run: on a new line, as an engine lets a question without the
    // password in on a line it took a signed one on (step 6). An engine that closes its line some 9 ms after every 401,
    // as a real one did (step 6), has its fresh nonce used on a new line: nothing goes on a line said to close.
    void aNoncesLifetimeAndTheLineAfterItAreSeen_data()
    {
        QTest::addColumn<bool>("forgets");
        QTest::addColumn<bool>("closes");
        QTest::addColumn<bool>("signedIn");
        QTest::addColumn<bool>("everyOne"); // every 401 closes its line, 9 ms on
        QTest::addColumn<QString>("end");
        QTest::addColumn<QString>("line");
        QTest::newRow("said to run out, its line kept")
            << false << false << false << false << u"401 saying it ran out"_s << u"kept"_s;
        QTest::newRow("said to run out, its line closed")
            << false << true << false << false << u"401 saying it ran out"_s << u"closed"_s;
        QTest::newRow("a plain no, its line kept") << true << false << false << false << u"plain 401"_s << u"kept"_s;
        QTest::newRow("a line kept signed in, as a real engine's")
            << false << false << true << false << u"401 saying it ran out"_s << u"kept"_s;
        QTest::newRow("every 401 closes its line 9 ms on, as a real engine's")
            << false << true << true << true << u"401 saying it ran out"_s << u"closed"_s;
    }
    void aNoncesLifetimeAndTheLineAfterItAreSeen()
    {
        QFETCH(bool, forgets);
        QFETCH(bool, closes);
        QFETCH(bool, signedIn);
        QFETCH(bool, everyOne);
        QFETCH(QString, end);
        QFETCH(QString, line);
        StandRun run(false);
        QVERIFY(run.ready());
        run.tls.nonceUses = 4;
        run.tls.forgetsWithoutSaying = forgets;
        run.tls.closesAfterARefusal = closes;
        run.tls.keepsALineSignedIn = signedIn;
        if (everyOne) {
            run.tls.closesAfterAChallenge = 1000;
            run.tls.closesAfterMs = 9;
        }
        {
            const Routing routing(*run.trace);
            run.kit()->reads({u"general"_s, u"nonce"_s});
        }
        QVERIFY2(run.trace->valueOf(u"general"_s).contains(u"HostName=desk-7"_s),
                 qPrintable(run.trace->valueOf(u"general"_s)));
        const QString uses = run.trace->valueOf(u"nonce.uses"_s);
        QVERIFY2(uses.startsWith(u"4 signed questions under one nonce, then a "_s + end), qPrintable(uses));
        const QString after = run.trace->valueOf(u"line.after-401-to-a-used-nonce"_s);
        QVERIFY2(after.startsWith(line), qPrintable(after));
        QVERIFY2(run.trace->valueOf(u"nonce.across-lines"_s).startsWith(u"taken on the new line"_s),
                 qPrintable(run.trace->valueOf(u"nonce.across-lines"_s)));
        QCOMPARE(commandsTo(run.tls), QByteArrayList());
        QCOMPARE(leaksIn(run.trace->folder(), run.secrets()), QStringList());
    }

    // N6: a listing of one instance a page, whose nonce changes between its pages.
    void aListingWhoseNonceChangesBetweenPagesIsSeen()
    {
        StandRun run(false);
        QVERIFY(run.ready());
        run.tls.nonceUses = 3;
        {
            const Routing routing(*run.trace);
            run.kit()->reads({u"listing"_s});
        }
        const QString listing = run.trace->valueOf(u"listing"_s);
        QVERIFY2(listing.startsWith(u"6 pages of one instance each (6 instances, whole); the nonce changed before 2 of "
                                    u"them, and the listing's context was taken after each change"_s),
                 qPrintable(listing));
        qsizetype pulls = 0;
        for (const std::pair<QByteArray, QByteArray>& request : run.tls.requests) {
            pulls += request == std::pair<QByteArray, QByteArray>("Pull", "CIM_SoftwareIdentity") ? 1 : 0;
        }
        QCOMPARE(pulls, 6);
    }

    // R26: an answer with a comment, character data or an instruction after its declaration.
    void anAnswerWithAnOddityIsSeen_data()
    {
        QTest::addColumn<QByteArray>("raw");
        QTest::addColumn<QString>("said");
        QTest::newRow("a comment") << QByteArray("<!-- a note -->") << u"a comment"_s;
        QTest::newRow("character data") << QByteArray("<![CDATA[x]]>") << u"character data"_s;
        QTest::newRow("an instruction") << QByteArray("<?note x?>") << u"an instruction"_s;
    }
    void anAnswerWithAnOddityIsSeen()
    {
        QFETCH(QByteArray, raw);
        QFETCH(QString, said);
        StandRun run(false);
        QVERIFY(run.ready());
        run.tls.rawInBody = raw;
        {
            const Routing routing(*run.trace);
            run.kit()->reads({u"general"_s});
        }
        const QString r26 = run.trace->valueOf(u"r26"_s);
        QVERIFY2(r26.contains(said + u" in a 200"_s), qPrintable(r26));
        QVERIFY2(r26.contains(u"refused by the program's reader: 1"_s), qPrintable(r26));
        QVERIFY2(run.trace->valueOf(u"general"_s).startsWith(u"not read: no answer the program reads"_s),
                 qPrintable(run.trace->valueOf(u"general"_s)));
    }

    // Over TLS without a pin nothing signed goes: what the port shows is written down, for the owner to check.
    void tlsWithoutAPinSendsNothingSigned()
    {
        StandRun run(false);
        QVERIFY(run.ready());
        run.place.pin.clear();
        {
            const Routing routing(*run.trace);
            run.kit()->reads();
        }
        QVERIFY2(run.trace->valueOf(u"signed"_s).startsWith(u"not run: no pin"_s),
                 qPrintable(run.trace->valueOf(u"signed"_s)));
        QVERIFY(run.trace->valueOf(u"challenge"_s).startsWith(u"not asked"_s));
        QVERIFY(run.trace->valueOf(u"tls.16993"_s).endsWith(QString::fromLatin1(fingerprintOf("first").toHex())));
        QVERIFY(run.trace->valueOf(u"tls.16995"_s).endsWith(u"the same certificate as 16993's: yes"_s));
        QCOMPARE(run.tls.signIns + run.plain.signIns, 0);
        QCOMPARE(run.tls.requests.size() + run.plain.requests.size(), 0);
    }

    // The account comes from Windows Credential Manager, from the record cmdkey makes as the owner makes it (here with
    // the password on cmdkey's command line, a made-up one, where the owner's cmdkey asks for it): under a name of the
    // test's own, and taken out again.
    void theAccountIsReadFromWindowsCredentialManager()
    {
        const QString host = u"kit-test-"_s + QUuid::createUuid().toString(QUuid::WithoutBraces) + u".invalid"_s;
        const std::wstring target = recordOf(host).toStdWString();
        const auto cleanup =
            qScopeGuard([&target] { static_cast<void>(CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0)); });
        QProcess cmdkey;
        cmdkey.setProgram(u"cmdkey.exe"_s);
        cmdkey.setNativeArguments(u"/generic:"_s + recordOf(host) + u" /user:kit-user /pass:Kit-Record-Trial-9"_s);
        cmdkey.start();
        QVERIFY(cmdkey.waitForFinished(10'000));
        QCOMPARE(cmdkey.exitCode(), 0);
        const base::Result<Account> account = accountFrom(host);
        QVERIFY2(account.ok(), account ? "" : account.error().message.c_str());
        QCOMPARE(account.value().user, u"kit-user"_s);
        QVERIFY(account.value().password.view() == QStringView(u"Kit-Record-Trial-9"));
    }

    void aMissingRecordSaysHowToMakeIt()
    {
        const QString host = u"kit-none-"_s + QUuid::createUuid().toString(QUuid::WithoutBraces) + u".invalid"_s;
        const base::Result<Account> account = accountFrom(host);
        QVERIFY(!account.ok());
        QCOMPARE(QString::fromStdString(account.error().code), u"no_record"_s);
        QVERIFY(QString::fromStdString(account.error().message)
                    .contains(u"cmdkey /generic:qkvm-amt-trial/"_s + host + u" /user:"_s));
        // And a run without it reads what needs no account, and nothing signed.
        StandRun run(false);
        QVERIFY(run.ready());
        {
            const Routing routing(*run.trace);
            run.kit(false)->reads({u"challenge"_s, u"general"_s, u"power"_s});
        }
        QVERIFY2(run.trace->valueOf(u"signed"_s).startsWith(u"not run: no record"_s),
                 qPrintable(run.trace->valueOf(u"signed"_s)));
        QVERIFY(run.trace->valueOf(u"challenge"_s).startsWith(u"401"_s));
        QCOMPARE(run.tls.signIns, 0);
    }

    // What is said of a PC and of its fingerprint, before anything goes anywhere.
    void anAddressAndAPinAreJudgedFirst()
    {
        QVERIFY(isAHost(u"192.0.2.20"_s));
        QVERIFY(isAHost(u"desk-7.example.test"_s));
        QVERIFY(isAHost(u"2001:db8::20"_s));
        QVERIFY(!isAHost(u"https://192.0.2.20"_s));
        QVERIFY(!isAHost(u"192.0.2.20:16993"_s));
        QVERIFY(!isAHost(u"192.0.2.20/wsman"_s));
        QVERIFY(!isAHost(u"admin@192.0.2.20"_s));
        const QByteArray sha = fingerprintOf("first");
        QCOMPARE(pinFrom(QString::fromLatin1(sha.toHex())), sha);
        QCOMPARE(pinFrom(QString::fromLatin1(sha.toHex(':')).toUpper()), sha);
        QCOMPARE(pinFrom(u"12ab"_s), QByteArray());
    }
};

// A real engine's act may take longer than Qt Test gives a test function by default (five minutes): a start into BIOS
// setup is watched up to five minutes after its press. Where a PC is named, the run is given an hour unless it is told
// otherwise (QTEST_FUNCTION_TIMEOUT); the stand-ins' cases keep Qt Test's own limit.
int main(int argc, char** argv)
{
    if (qEnvironmentVariableIsSet("QKVM_AMT_REAL") && !qEnvironmentVariableIsSet("QTEST_FUNCTION_TIMEOUT")) {
        qputenv("QTEST_FUNCTION_TIMEOUT", "3600000");
    }
    QCoreApplication application(argc, argv);
    TestAmtReal test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_amt_real.moc"
