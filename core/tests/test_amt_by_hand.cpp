#include "amt_by_hand.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QRegularExpression>
#include <QSslSocket>
#include <QTcpSocket>
#include <QTest>
#include <QtEndian>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include <qkvm/rfb/rfb.h>

#include "rfb_by_hand.h"
#include "stand_in.h"

// The stand-in Intel AMT engine (amt_by_hand.h) against itself, before any program of the desktop's is held to it
// (docs/amt-design.md section 6): each thing it does and each fault it can be told to have, seen from a line to it on
// this PC's loopback address as a program's would see them, its screen read by the program's own RFB reader.
// (Every string here is an ordinary one: moc reads a raw string as one, and loses its way at one that is not.)
using namespace qkvm::core::testing;
using namespace Qt::StringLiterals;

namespace {

namespace names = qkvm::core::testing::amt_names;
namespace rfb_by_hand = qkvm::rfb::tests;
using Step = AmtByHand::Step;
using Odd = AmtByHand::Odd;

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

QByteArray bytesOf(const qkvm::rfb::Bytes& bytes)
{
    return {reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())};
}

// An HTTP answer, whole; status 0 where none came whole.
struct Reply {
    int status = 0;
    QHash<QByteArray, QByteArray> headers{}; // names in small letters
    QByteArray body{};
};

// A line to one of the engine's ports, as a program's would be: over TLS (whatever certificate is shown: a case looks
// at it itself) or in the clear. What came on it is kept until taken.
class Wire {
public:
    Wire(const QHostAddress& host, quint16 port, bool encrypted) : m_host(host), m_port(port)
    {
        if (encrypted) {
            auto secure = std::make_unique<QSslSocket>();
            secure->setPeerVerifyMode(QSslSocket::VerifyNone);
            m_secure = secure.get();
            m_socket = std::move(secure);
        } else {
            m_socket = std::make_unique<QTcpSocket>();
        }
        QTcpSocket* const socket = m_socket.get();
        QObject::connect(socket, &QIODevice::readyRead, socket, [this] { m_got += m_socket->readAll(); });
        const auto ended = [this] {
            m_got += m_socket->readAll();
            m_gone = true;
        };
        QObject::connect(socket, &QAbstractSocket::disconnected, socket, ended);
        QObject::connect(socket, &QAbstractSocket::errorOccurred, socket, ended);
    }
    ~Wire()
    {
        m_socket->disconnect();
        m_socket->abort();
    }
    Wire(const Wire&) = delete;
    Wire& operator=(const Wire&) = delete;
    Wire(Wire&&) = delete;
    Wire& operator=(Wire&&) = delete;

    // Whether the line was made (over TLS: and its handshake done) within `ms`.
    bool open(int ms = 5000)
    {
        if (m_secure != nullptr) {
            m_secure->connectToHostEncrypted(m_host.toString(), m_port);
            return turnUntil([this] { return m_secure->isEncrypted() || m_gone; }, ms) && !m_gone;
        }
        m_socket->connectToHost(m_host, m_port);
        return turnUntil([this] { return m_socket->state() == QAbstractSocket::ConnectedState || m_gone; }, ms) &&
               !m_gone;
    }
    void send(const QByteArray& bytes) { m_socket->write(bytes); }
    void sendBytes(const qkvm::rfb::Bytes& bytes) { send(bytesOf(bytes)); }
    void close() { m_socket->disconnectFromHost(); }
    // The next `count` bytes that came: fewer where the line ended or `ms` passed first.
    QByteArray take(qsizetype count, int ms = 5000)
    {
        turnUntil([this, count] { return m_got.size() >= count || m_gone; }, ms);
        QByteArray first = m_got.left(count);
        m_got.remove(0, first.size());
        return first;
    }
    QByteArray takeAll() { return std::exchange(m_got, QByteArray()); }
    qsizetype waiting() const { return m_got.size(); }
    // Whether anything came within `ms`.
    bool waitForMore(int ms)
    {
        return turnUntil([this] { return !m_got.isEmpty() || m_gone; }, ms) && !m_got.isEmpty();
    }
    // Whether the line ended within `ms` (the other end hung up, or reset it).
    bool ends(int ms = 5000)
    {
        return turnUntil([this] { return m_gone; }, ms);
    }
    // Whether nothing came for `ms`, and the line stayed.
    bool quietFor(int ms)
    {
        return !turnUntil([this] { return !m_got.isEmpty() || m_gone; }, ms);
    }
    bool gone() const { return m_gone; }
    QByteArray fingerprint() const
    {
        return m_secure != nullptr ? m_secure->peerCertificate().digest(QCryptographicHash::Sha256) : QByteArray();
    }
    // The next HTTP answer, whole within `ms`.
    Reply reply(int ms = 5000)
    {
        qsizetype end = -1;
        qsizetype length = 0;
        const auto whole = [this, &end, &length] {
            end = m_got.indexOf("\r\n\r\n");
            if (end < 0) {
                return false;
            }
            static const QRegularExpression said(QStringLiteral("\\r\\ncontent-length:\\s*(\\d+)"),
                                                 QRegularExpression::CaseInsensitiveOption);
            length = said.match(QString::fromLatin1(m_got.left(end + 2))).captured(1).toLongLong();
            return m_got.size() >= end + 4 + length;
        };
        if (!turnUntil([this, &whole] { return whole() || m_gone; }, ms) || !whole()) {
            return {};
        }
        Reply made;
        const QList<QByteArray> head = m_got.left(end).split('\n');
        made.status = head.value(0).split(' ').value(1).toInt();
        for (qsizetype at = 1; at < head.size(); ++at) {
            const qsizetype colon = head.at(at).indexOf(':');
            if (colon > 0) {
                made.headers.insert(head.at(at).left(colon).trimmed().toLower(), head.at(at).mid(colon + 1).trimmed());
            }
        }
        made.body = m_got.mid(end + 4, length);
        m_got.remove(0, end + 4 + length);
        return made;
    }

private:
    QHostAddress m_host;
    quint16 m_port = 0;
    std::unique_ptr<QTcpSocket> m_socket;
    QSslSocket* m_secure = nullptr; // m_socket, where it speaks TLS
    QByteArray m_got;
    bool m_gone = false;
};

// --- WS-Management, as the web asks it (amt.py) -------------------------------------------------------------------

QByteArray httpOf(const QByteArray& body, const QByteArray& authorization, const QByteArray& method)
{
    QByteArray made = method +
                      " /wsman HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/soap+xml; "
                      "charset=UTF-8\r\nContent-Length: " +
                      QByteArray::number(body.size()) + "\r\n";
    if (!authorization.isEmpty()) {
        made += "Authorization: " + authorization + "\r\n";
    }
    return made + "\r\n" + body;
}

struct Challenge {
    QByteArray realm{};
    QByteArray nonce{}; // empty: none taken
    QByteArray qop{};
    QByteArray algorithm{};
    bool stale = false;
};

Challenge challengeIn(const Reply& reply)
{
    const QByteArray said = reply.headers.value("www-authenticate");
    if (!said.startsWith("Digest ")) {
        return {};
    }
    static const QRegularExpression field(QStringLiteral("([A-Za-z]+)=(?:\"([^\"]*)\"|([^,\\s]*))"));
    QHash<QByteArray, QByteArray> found;
    QRegularExpressionMatchIterator each = field.globalMatch(QString::fromLatin1(said.mid(7)));
    while (each.hasNext()) {
        const QRegularExpressionMatch match = each.next();
        const QString value = match.capturedStart(2) >= 0 ? match.captured(2) : match.captured(3);
        found.insert(match.captured(1).toLower().toLatin1(), value.toLatin1());
    }
    return {found.value("realm"), found.value("nonce"), found.value("qop"), found.value("algorithm"),
            found.value("stale") == "true"};
}

// What a client signs a question with (RFC 7616, qop "auth"), in the algorithm the challenge named; its algorithm
// directive that one, or `directive` where given (empty: none written).
QByteArray authorizationFor(const Challenge& challenge, const QByteArray& user, const QByteArray& password, int count,
                            const QByteArray& realm, const QByteArray& method, const QByteArray& uri,
                            const std::optional<QByteArray>& directive = std::nullopt)
{
    const bool sha = challenge.algorithm.startsWith("SHA-256");
    const auto hashed = [sha](const QByteArray& text) {
        return QCryptographicHash::hash(text, sha ? QCryptographicHash::Sha256 : QCryptographicHash::Md5).toHex();
    };
    const QByteArray cnonce = "4a3f9c0e7b21d865";
    const QByteArray nc = QByteArray::number(count, 16).rightJustified(8, '0');
    QByteArray first = hashed(user + ':' + realm + ':' + password);
    if (challenge.algorithm.endsWith("-sess")) {
        first = hashed(first + ':' + challenge.nonce + ':' + cnonce);
    }
    const QByteArray response =
        hashed(first + ':' + challenge.nonce + ':' + nc + ':' + cnonce + ":auth:" + hashed(method + ':' + uri));
    QByteArray made = "Digest username=\"" + user + "\", realm=\"" + realm + "\", nonce=\"" + challenge.nonce +
                      "\", uri=\"" + uri + "\", qop=auth, nc=" + nc + ", cnonce=\"" + cnonce + "\", response=\"" +
                      response + "\"";
    if (const QByteArray named = directive.value_or(challenge.algorithm); !named.isEmpty()) {
        made += ", algorithm=" + named;
    }
    return made;
}

// A client of the engine's WS-Management as the program's will be: it asks without a sign-in first, takes the
// challenge, and signs each question after it with it, counting, on one line kept for all of them (a new one where the
// engine cut it).
struct Asker {
    const AmtByHand& engine;
    QHostAddress host = QHostAddress(QHostAddress::LocalHost);
    QByteArray user = "admin";
    QByteArray password = "secret";
    QByteArray realm{};        // the realm a sign-in names, where not the challenge's
    QByteArray uri = "/wsman"; // the page a sign-in names
    QByteArray method = "POST";
    std::optional<QByteArray> directive{}; // the algorithm a sign-in names, where not the challenge's (empty: none)
    Challenge challenge{};                 // the last taken
    int count = 0;                         // the questions signed with it
    std::unique_ptr<Wire> wire{};

    // One question as it stands, signed where a challenge was taken; its answer, waited for `ms` at the most.
    Reply once(const QByteArray& body, int ms = 5000)
    {
        if (wire == nullptr || wire->gone()) {
            wire = std::make_unique<Wire>(host, engine.port(), engine.encrypted());
            if (!wire->open()) {
                return {};
            }
        }
        QByteArray authorization;
        if (!challenge.nonce.isEmpty()) {
            ++count;
            authorization = authorizationFor(challenge, user, password, count,
                                             realm.isEmpty() ? challenge.realm : realm, method, uri, directive);
        }
        wire->send(httpOf(body, authorization, method));
        Reply got = wire->reply(ms);
        if (Challenge next = challengeIn(got); got.status == 401 && !next.nonce.isEmpty()) {
            challenge = std::move(next);
            count = 0;
        }
        return got;
    }
    // A question signed: asked without a sign-in first where no challenge was taken yet.
    Reply ask(const QByteArray& body)
    {
        if (challenge.nonce.isEmpty()) {
            Reply first = once(body);
            if (first.status != 401 || challenge.nonce.isEmpty()) {
                return first;
            }
        }
        return once(body);
    }
};

QByteArray messageId()
{
    static int made = 0;
    ++made;
    return "uuid:00000000-0000-4000-8000-" + QByteArray::number(made).rightJustified(12, '0');
}

QByteArray envelope(const QByteArray& action, const QByteArray& of, const QByteArray& body = {})
{
    return QByteArray("<?xml version=\"1.0\" encoding=\"UTF-8\"?><s:Envelope xmlns:s=\"") + names::soap +
           "\" xmlns:a=\"" + names::addressing + "\" xmlns:w=\"" + names::wsman +
           "\"><s:Header><a:To>/wsman</a:To><w:ResourceURI s:mustUnderstand=\"true\">" + names::uriOf(of) +
           "</w:ResourceURI><a:ReplyTo><a:Address s:mustUnderstand=\"true\">" + names::anonymous +
           "</a:Address></a:ReplyTo><a:Action s:mustUnderstand=\"true\">" + action + "</a:Action><a:MessageID>" +
           messageId() + "</a:MessageID></s:Header><s:Body>" + body + "</s:Body></s:Envelope>";
}

QByteArray getOf(const QByteArray& of)
{
    return envelope(QByteArray(names::transfer) + "/Get", of);
}

QByteArray enumerateOf(const QByteArray& of)
{
    return envelope(QByteArray(names::enumeration) + "/Enumerate", of,
                    QByteArray("<n:Enumerate xmlns:n=\"") + names::enumeration + "\"/>");
}

QByteArray pullOf(const QByteArray& of, const QByteArray& context)
{
    return envelope(QByteArray(names::enumeration) + "/Pull", of,
                    QByteArray("<n:Pull xmlns:n=\"") + names::enumeration + "\"><n:EnumerationContext>" + context +
                        "</n:EnumerationContext><n:MaxElements>999</n:MaxElements></n:Pull>");
}

QByteArray referenceTo(const QByteArray& name, const QByteArray& of,
                       const QList<std::pair<QByteArray, QByteArray>>& chosen)
{
    QByteArray set;
    for (const auto& [key, value] : chosen) {
        set += "<w:Selector Name=\"" + key + "\">" + value + "</w:Selector>";
    }
    return "<p:" + name + "><a:Address>" + names::anonymous + "</a:Address><a:ReferenceParameters><w:ResourceURI>" +
           names::uriOf(of) + "</w:ResourceURI><w:SelectorSet>" + set +
           "</w:SelectorSet></a:ReferenceParameters></p:" + name + ">";
}

QByteArray invoke(const QByteArray& of, const QByteArray& method, const QByteArray& inside = {})
{
    return envelope(names::uriOf(of) + "/" + method, of,
                    "<p:" + method + "_INPUT xmlns:p=\"" + names::uriOf(of) + "\">" + inside + "</p:" + method +
                        "_INPUT>");
}

QByteArray powerTo(int state, const QByteArray& managed = "ManagedSystem")
{
    return invoke("CIM_PowerManagementService", "RequestPowerStateChange",
                  "<p:PowerState>" + QByteArray::number(state) + "</p:PowerState>" +
                      referenceTo("ManagedElement", "CIM_ComputerSystem",
                                  {{"CreationClassName", "CIM_ComputerSystem"}, {"Name", managed}}));
}

QByteArray kvmTo(int state)
{
    return invoke("CIM_KVMRedirectionSAP", "RequestStateChange",
                  "<p:RequestedState>" + QByteArray::number(state) + "</p:RequestedState>");
}

// The redirection service's listener switched, with the class's keys (`whole`) or without them.
QByteArray listenerTo(bool on, bool whole = true)
{
    QByteArray inside = "<r:ListenerEnabled>" + QByteArray(on ? "true" : "false") + "</r:ListenerEnabled>";
    if (whole) {
        inside = "<r:CreationClassName>AMT_RedirectionService</r:CreationClassName><r:Name>Intel(r) AMT Redirection "
                 "Service</r:Name><r:SystemCreationClassName>CIM_ComputerSystem</r:SystemCreationClassName>"
                 "<r:SystemName>Intel(r) AMT</r:SystemName>" +
                 inside;
    }
    return envelope(QByteArray(names::transfer) + "/Put", "AMT_RedirectionService",
                    "<r:AMT_RedirectionService xmlns:r=\"" + names::uriOf("AMT_RedirectionService") + "\">" + inside +
                        "</r:AMT_RedirectionService>");
}

// The boot settings put with the BIOS setup armed (or not), every property a real engine wants but `leftOut`.
QByteArray bootPutOf(bool setup, const QByteArray& leftOut = {})
{
    QByteArray inside;
    for (const QByteArray& name : names::bootPutRequired()) {
        if (name != leftOut) {
            const QByteArray value = name == "BIOSSetup" && setup ? "true" : "false";
            inside += "<b:" + name + ">" + value + "</b:" + name + ">";
        }
    }
    inside += "<b:InstanceID>" + QByteArray(names::bootSettings) + "</b:InstanceID>";
    return envelope(QByteArray(names::transfer) + "/Put", "AMT_BootSettingData",
                    "<b:AMT_BootSettingData xmlns:b=\"" + names::uriOf("AMT_BootSettingData") + "\">" + inside +
                        "</b:AMT_BootSettingData>");
}

QByteArray roleOf()
{
    return invoke(
        "CIM_BootService", "SetBootConfigRole",
        referenceTo("BootConfigSetting", "CIM_BootConfigSetting", {{"InstanceID", names::bootConfiguration}}) +
            "<p:Role>1</p:Role>");
}

QByteArray optInOf(const QByteArray& method, const QByteArray& code = {})
{
    return invoke("IPS_OptInService", method,
                  code.isEmpty() ? QByteArray() : "<p:OptInCode>" + code + "</p:OptInCode>");
}

QList<QByteArray> valuesIn(const QByteArray& body, const char* name)
{
    const QRegularExpression said(QStringLiteral("<(?:[A-Za-z0-9]+:)?%1>([^<]*)</").arg(QLatin1StringView(name)));
    QList<QByteArray> found;
    QRegularExpressionMatchIterator each = said.globalMatch(QString::fromUtf8(body));
    while (each.hasNext()) {
        found.append(each.next().captured(1).toUtf8());
    }
    return found;
}

QByteArray valueIn(const QByteArray& body, const char* name)
{
    return valuesIn(body, name).value(0);
}

QByteArray returnOf(const Reply& reply)
{
    return valueIn(reply.body, "ReturnValue");
}

// A class's instances by Enumerate and Pull, as the web reads a list: their bodies, and how many pulls it took.
struct Listed {
    QByteArray items{};
    int pulls = 0;
    bool whole = false; // its end was said
};

Listed listOf(Asker& asker, const QByteArray& of)
{
    Listed made;
    const Reply begun = asker.ask(enumerateOf(of));
    QByteArray context = begun.status == 200 ? valueIn(begun.body, "EnumerationContext") : QByteArray();
    for (int pulls = 0; pulls < 20 && !context.isEmpty(); ++pulls) {
        const Reply page = asker.ask(pullOf(of, context));
        if (page.status != 200) {
            break;
        }
        ++made.pulls;
        made.items += page.body;
        made.whole = page.body.contains("EndOfSequence");
        context = made.whole ? QByteArray() : valueIn(page.body, "EnumerationContext");
    }
    return made;
}

QByteArray powerOf(Asker& asker)
{
    return valueIn(listOf(asker, "CIM_AssociatedPowerManagementService").items, "PowerState");
}

QList<QByteArray> offeredBy(Asker& asker)
{
    return valuesIn(listOf(asker, "CIM_AssociatedPowerManagementService").items, "AvailableRequestedPowerStates");
}

// --- The redirection port, as the web's client speaks there (amt_redirection.py) ----------------------------------

QByteArray signInMessage(const QList<QByteArray>& texts)
{
    QByteArray data;
    for (const QByteArray& text : texts) {
        data.append(static_cast<char>(text.size()));
        data.append(text);
    }
    QByteArray length(4, '\0');
    qToLittleEndian<quint32>(static_cast<quint32>(data.size()), length.data());
    return QByteArray::fromHex("1300000004") + length + data;
}

QList<QByteArray> textsOf(const QByteArray& data)
{
    QList<QByteArray> found;
    for (qsizetype at = 0; at < data.size();) {
        const auto size = static_cast<std::uint8_t>(data.at(at));
        found.append(data.mid(at + 1, size));
        at += 1 + size;
    }
    return found;
}

QList<QByteArray> redirectionAnswer(const QByteArray& user, const QByteArray& password, const QByteArray& realm,
                                    const QByteArray& nonce)
{
    const auto md5 = [](const QByteArray& text) {
        return QCryptographicHash::hash(text, QCryptographicHash::Md5).toHex();
    };
    const QByteArray uri = "/RedirectionService";
    const QByteArray cnonce = "0123456789abcdef";
    const QByteArray nc = "00000002";
    const QByteArray response = md5(md5(user + ':' + realm + ':' + password) + ':' + nonce + ':' + nc + ':' + cnonce +
                                    ":auth:" + md5("POST:" + uri));
    return {user, realm, nonce, uri, cnonce, nc, response, "auth"};
}

QByteArray serialTextOf(const QByteArray& data)
{
    QByteArray length(2, '\0');
    qToLittleEndian<quint16>(static_cast<quint16>(data.size()), length.data());
    return QByteArray::fromHex("2a00000001000000") + length + data;
}

// A redirection session a step at a time: say() sends what the client says at a step (nothing at RFB's greeting),
// hear() reads what the engine says to it, `ms` at the most (empty where none of it came).
struct Steps {
    Wire& wire;
    bool serial = false;
    QByteArray user = "admin";
    QByteArray password = "secret";
    QByteArray realmUsed{}; // the realm the answer signs in in, where not the one the challenge named
    QByteArray realm{};     // as the challenge named it
    QByteArray nonce{};

    void say(Step step)
    {
        switch (step) {
        case Step::Start:
            wire.send(serial ? names::startSerial() : names::startKvm());
            break;
        case Step::Kinds:
            wire.send(QByteArray::fromHex("130000000000000000"));
            break;
        case Step::Challenge:
            wire.send(signInMessage({user, {}, {}, "/RedirectionService", {}, {}, {}, {}}));
            break;
        case Step::Verdict:
            wire.send(signInMessage(redirectionAnswer(user, password, realmUsed.isEmpty() ? realm : realmUsed, nonce)));
            break;
        case Step::KvmGoing:
            wire.send(names::kvmGo());
            break;
        case Step::Greeting:
            break;
        case Step::SerialStart: // (its buffers and times, as the web's client asks for them)
            wire.send(QByteArray::fromHex("2000000002000000"
                                          "0010640000001027"
                                          "64002c0100000000"));
            break;
        }
    }
    QByteArray hear(Step step, int ms = 5000)
    {
        switch (step) {
        case Step::Start:
            return wire.take(13, ms);
        case Step::Kinds:
        case Step::Challenge:
        case Step::Verdict: {
            QByteArray head = wire.take(9, ms);
            if (head.size() < 9) {
                return head;
            }
            const QByteArray data = wire.take(qFromLittleEndian<quint32>(head.constData() + 5), ms);
            if (step == Step::Challenge) {
                realm = textsOf(data).value(0);
                nonce = textsOf(data).value(1);
            }
            return head + data;
        }
        case Step::KvmGoing:
            return wire.take(8, ms);
        case Step::Greeting:
            return wire.take(12, ms);
        case Step::SerialStart:
            return wire.take(23, ms);
        }
        return {};
    }
};

// How far a session's start went, and what the engine said on the way.
struct Begun {
    QByteArray started{}; // its answer to the start
    QByteArray kinds{};   // the sign-ins it said it takes
    QByteArray realm{};   // as its challenge named it
    int verdict = -1;     // 0 let in, 1 not; -1 none came
};

Begun startSession(Steps& steps)
{
    Begun made;
    steps.say(Step::Start);
    made.started = steps.hear(Step::Start);
    if (made.started.size() < 13 || made.started.at(1) != 0) {
        return made;
    }
    steps.say(Step::Kinds);
    made.kinds = steps.hear(Step::Kinds).mid(9);
    steps.say(Step::Challenge);
    if (steps.hear(Step::Challenge).size() < 9) {
        return made;
    }
    made.realm = steps.realm;
    steps.say(Step::Verdict);
    const QByteArray verdict = steps.hear(Step::Verdict);
    made.verdict = verdict.size() >= 9 ? static_cast<std::uint8_t>(verdict.at(1)) : -1;
    return made;
}

Begun startSession(Wire& wire, bool serial = false)
{
    Steps steps{wire, serial};
    return startSession(steps);
}

// A KVM session let in and told it may begin: what the engine said to that.
QByteArray kvmGoing(Wire& wire)
{
    wire.send(names::kvmGo());
    QByteArray said = wire.take(1);
    return said + wire.take(said == QByteArray::fromHex("f0") ? 8 : 7);
}

// The steps of a session in their order, as far as `last` (the serial console's where it is the last).
QList<Step> stepsTo(Step last)
{
    const QList<Step> all =
        last == Step::SerialStart
            ? QList<Step>{Step::Start, Step::Kinds, Step::Challenge, Step::Verdict, Step::SerialStart}
            : QList<Step>{Step::Start, Step::Kinds, Step::Challenge, Step::Verdict, Step::KvmGoing, Step::Greeting};
    return all.first(all.indexOf(last) + 1);
}

// The program's own RFB reader, as the desktop will read an engine's screen.
qkvm::rfb::Options amtScreen(qkvm::rfb::Pixels pixels = qkvm::rfb::Pixels::Rgb565)
{
    qkvm::rfb::Options options;
    options.pixels = pixels;
    options.encodings = {qkvm::rfb::raw, qkvm::rfb::desktopSize};
    options.signsIn = {qkvm::rfb::securityNone};
    options.greetedAs38 = {"RFB 004.000\n"};
    options.longStepMs = -1;
    return options;
}

// What came on `wire` fed to `client`, and what it says back sent, until `done` (true) or `ms` (false).
bool pump(Wire& wire, qkvm::rfb::Client& client, const std::function<bool()>& done, int ms = 5000)
{
    QElapsedTimer clock;
    clock.start();
    while (!done()) {
        if (client.over() || clock.elapsed() >= ms ||
            !wire.waitForMore(static_cast<int>(std::max<qint64>(1, ms - clock.elapsed())))) {
            return done();
        }
        const QByteArray got = wire.takeAll();
        const std::span<const std::uint8_t> fed(reinterpret_cast<const std::uint8_t*>(got.constData()),
                                                static_cast<std::size_t>(got.size()));
        if (!client.feed(fed, clock.elapsed()).ok()) {
            return false;
        }
        wire.sendBytes(client.takeOutgoing());
    }
    return true;
}

QHostAddress loopback()
{
    return QHostAddress(QHostAddress::LocalHost);
}

// A row's number for one of the engine's enums (a function's, so that no row's 0 reads as a null pointer).
template <typename Enum>
int numberOf(Enum value)
{
    return static_cast<int>(value);
}

} // namespace

class TestAmtByHand : public QObject {
    Q_OBJECT

private slots:
    // --- Signing in ---------------------------------------------------------------------------------------------

    void itSignsInWithDigestAndSaysWhatItIs()
    {
        AmtByHand engine(tlsOf("first"));
        QVERIFY(engine.isListening());
        QVERIFY(engine.encrypted());
        QCOMPARE(engine.address(), QStringLiteral("https://127.0.0.1:%1").arg(engine.port()));
        QCOMPARE(int{engine.redirectionPort()}, engine.port() + 2);
        Asker asker{engine};
        const Reply asked = asker.once(getOf("AMT_GeneralSettings"));
        QCOMPARE(asked.status, 401);
        QCOMPARE(asked.headers.value("server"), QByteArray(names::server));
        QCOMPARE(asker.challenge.realm, engine.realm);
        QCOMPARE(asker.challenge.qop, "auth"_ba);
        QVERIFY(asker.challenge.algorithm.isEmpty()); // (MD5, unsaid)
        QVERIFY(!asker.challenge.stale);
        QCOMPARE(engine.unsignedAsked, 1);
        const Reply settings = asker.once(getOf("AMT_GeneralSettings"));
        QCOMPARE(settings.status, 200);
        QCOMPARE(settings.headers.value("server"), QByteArray(names::server));
        QVERIFY(settings.headers.value("content-type").startsWith("application/soap+xml"));
        QCOMPARE(valueIn(settings.body, "DigestRealm"), engine.realm);
        QCOMPARE(valueIn(settings.body, "HostName"), "desk-7"_ba);
        QVERIFY(valueIn(settings.body, "RelatesTo").startsWith("uuid:"));
        QCOMPARE(engine.signIns, 1);
        QCOMPARE(engine.rejections, 0);
        QVERIFY((engine.requests == QList<std::pair<QByteArray, QByteArray>>{{"Get", "AMT_GeneralSettings"}}));
        // The next question signed with the same nonce, counted on, on the same line: an engine keeps it.
        QCOMPARE(asker.once(getOf("CIM_ComputerSystemPackage")).status, 200);
        QCOMPARE(engine.stand->lines, 1);
        QCOMPARE(engine.signIns, 2);
        // Without its Server header where told so.
        engine.saysWhatItIs = false;
        QVERIFY(!asker.once(getOf("AMT_GeneralSettings")).headers.contains("server"));
        // What it cannot read is a fault; a method other than POST is not allowed; and only /wsman is there.
        const Reply unread = asker.once("this is no envelope");
        QCOMPARE(unread.status, 500);
        QVERIFY(unread.body.contains("b:InvalidMessageInformationHeader"));
        asker.method = "PUT";
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 405);
        asker.wire->send("GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
        QCOMPARE(asker.wire->reply().status, 404);
        QCOMPARE(engine.requests.size(), 3);
    }

    void aWrongPasswordNameOrRealmIsAnsweredWithAnotherChallenge()
    {
        AmtByHand engine;
        QVERIFY(engine.isListening());
        QVERIFY(!engine.encrypted());
        QCOMPARE(engine.address(), QStringLiteral("http://127.0.0.1:%1").arg(engine.port()));
        Asker asker{engine};
        asker.password = "wrong";
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 401);
        QVERIFY(!asker.challenge.nonce.isEmpty());
        QVERIFY(!asker.challenge.stale);
        QCOMPARE(engine.rejections, 1);
        QVERIFY(engine.requests.isEmpty());
        asker.password = "secret";
        asker.user = "someone";
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        asker.user = "admin";
        asker.realm = "Digest:00000000000000000000000000000000";
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        // Signed for another page, rightly for it: refused all the same.
        const QByteArray realmUsed = std::exchange(asker.realm, QByteArray());
        asker.uri = "/RedirectionService";
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        asker.uri = "/wsman";
        QCOMPARE(engine.rejections, 4);
        // A realm not its own taken where told so.
        asker.realm = realmUsed;
        engine.checksRealm = false;
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
        engine.checksRealm = true;
        asker.realm.clear();
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
        QCOMPARE(engine.rejections, 4);
        QCOMPARE(engine.requests.size(), 2);
    }

    void itSignsInWithEachAlgorithm_data()
    {
        QTest::addColumn<int>("algorithm");
        QTest::addColumn<QByteArray>("said");
        QTest::newRow("MD5") << numberOf(AmtByHand::Algorithm::Md5) << QByteArray();
        QTest::newRow("MD5-sess") << numberOf(AmtByHand::Algorithm::Md5Sess) << "MD5-sess"_ba;
        QTest::newRow("SHA-256") << numberOf(AmtByHand::Algorithm::Sha256) << "SHA-256"_ba;
        QTest::newRow("SHA-256-sess") << numberOf(AmtByHand::Algorithm::Sha256Sess) << "SHA-256-sess"_ba;
    }

    void itSignsInWithEachAlgorithm()
    {
        QFETCH(int, algorithm);
        QFETCH(QByteArray, said);
        AmtByHand engine;
        engine.algorithm = static_cast<AmtByHand::Algorithm>(algorithm);
        Asker asker{engine};
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 200);
        QCOMPARE(asker.challenge.algorithm, said);
        // Signed in another algorithm: refused.
        asker.challenge.algorithm = said.isEmpty() ? "SHA-256"_ba : QByteArray();
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        QCOMPARE(engine.rejections, 1);
    }

    // T21: a sign-in's algorithm directive is held to the algorithm it offered, in any case; none said is MD5, one said
    // empty is none of them (R11). The response hashed rightly all the same, another directive, one said empty, or none
    // (where it offered another than MD5) is refused.
    void itHoldsTheAlgorithmDirectiveToItsOwn_data()
    {
        QTest::addColumn<int>("algorithm");
        QTest::addColumn<QByteArray>("directive"); // empty: none written
        QTest::addColumn<int>("status");
        QTest::newRow("MD5, none") << numberOf(AmtByHand::Algorithm::Md5) << QByteArray() << 200;
        QTest::newRow("MD5, md5") << numberOf(AmtByHand::Algorithm::Md5) << "md5"_ba << 200;
        QTest::newRow("MD5-sess, MD5-SESS") << numberOf(AmtByHand::Algorithm::Md5Sess) << "MD5-SESS"_ba << 200;
        QTest::newRow("SHA-256-sess, sha-256-sess")
            << numberOf(AmtByHand::Algorithm::Sha256Sess) << "sha-256-sess"_ba << 200;
        QTest::newRow("MD5-sess, none") << numberOf(AmtByHand::Algorithm::Md5Sess) << QByteArray() << 401;
        QTest::newRow("SHA-256, none") << numberOf(AmtByHand::Algorithm::Sha256) << QByteArray() << 401;
        QTest::newRow("SHA-256, MD5") << numberOf(AmtByHand::Algorithm::Sha256) << "MD5"_ba << 401;
        QTest::newRow("MD5, SHA-256") << numberOf(AmtByHand::Algorithm::Md5) << "SHA-256"_ba << 401;
        QTest::newRow("MD5-sess, MD5") << numberOf(AmtByHand::Algorithm::Md5Sess) << "MD5"_ba << 401;
        QTest::newRow("MD5, said empty") << numberOf(AmtByHand::Algorithm::Md5) << "\"\""_ba << 401;
    }
    void itHoldsTheAlgorithmDirectiveToItsOwn()
    {
        QFETCH(int, algorithm);
        QFETCH(QByteArray, directive);
        QFETCH(int, status);
        AmtByHand engine;
        engine.algorithm = static_cast<AmtByHand::Algorithm>(algorithm);
        Asker asker{engine};
        asker.directive = directive;
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, status);
        QCOMPARE(engine.rejections, status == 200 ? 0 : 1);
    }

    void itCanAskForBasicOrBeBusyInsteadOfChallenging()
    {
        AmtByHand engine;
        engine.basicOnly = true;
        Asker asker{engine};
        const Reply basic = asker.once(getOf("AMT_GeneralSettings"));
        QCOMPARE(basic.status, 401);
        QCOMPARE(basic.headers.value("www-authenticate"), "Basic realm=\"Intel(r) AMT\""_ba);
        QVERIFY(asker.challenge.nonce.isEmpty());
        engine.basicOnly = false;
        engine.unsignedStatus = 503;
        const Reply busy = asker.once(getOf("AMT_GeneralSettings"));
        QCOMPARE(busy.status, 503);
        QVERIFY(!busy.headers.contains("www-authenticate"));
        QCOMPARE(engine.unsignedAsked, 2);
        engine.unsignedStatus.reset();
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 200);
    }

    void aNonceRunsOutAsTold()
    {
        AmtByHand engine;
        Asker asker{engine};
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 200);
        engine.staleOnce = true;
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        QVERIFY(asker.challenge.stale);
        QVERIFY(!engine.staleOnce);
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
        // A nonce it does not know: stale; or, where it forgets without saying, a plain no.
        asker.challenge.nonce = "00000000000000000000000000000000";
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        QVERIFY(asker.challenge.stale);
        engine.forgetsWithoutSaying = true;
        asker.challenge.nonce = "00000000000000000000000000000000";
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        QVERIFY(!asker.challenge.stale);
        QCOMPARE(engine.stalesSent, 3);
        QCOMPARE(engine.rejections, 0);
        engine.forgetsWithoutSaying = false;
        // A nonce good for so many questions.
        engine.nonceUses = 2;
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        QVERIFY(asker.challenge.stale);
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
    }

    void anotherClientCutsInAndOnlyItsNonceIsKept()
    {
        AmtByHand engine;
        Asker asker{engine};
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 200);
        engine.cutIn = 1;
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        QVERIFY(asker.challenge.stale);
        QCOMPARE(engine.cutIn, 0);
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
        // As a real one gave it: a plain no to a password it took a moment before.
        engine.cutIn = 1;
        engine.forgetsWithoutSaying = true;
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        QVERIFY(!asker.challenge.stale);
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
        QCOMPARE(engine.rejections, 0);
    }

    void aCountNotAboveTheLastIsAReplayWhereTold()
    {
        AmtByHand engine;
        engine.strictNc = true;
        Asker asker{engine};
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 200);
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
        asker.count = 1; // (the next says 2 again)
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        QCOMPARE(engine.replays, 1);
        QVERIFY(!asker.challenge.stale);
        engine.strictNc = false;
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
        asker.count = 0;
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
        QCOMPARE(engine.replays, 1);
    }

    void aNoCanComeWithoutAChallengeOrAfterASignIn()
    {
        AmtByHand engine;
        engine.bareNoes = 1;
        Asker asker{engine};
        asker.password = "wrong";
        const Reply bare = asker.ask(getOf("AMT_GeneralSettings"));
        QCOMPARE(bare.status, 401);
        QVERIFY(!bare.headers.contains("www-authenticate"));
        QCOMPARE(engine.bareNoes, 0);
        QVERIFY(asker.once(getOf("AMT_GeneralSettings")).headers.value("www-authenticate").startsWith("Digest "));
        // Let in to its general settings, and refused everything else after all.
        asker.password = "secret";
        engine.refusesAfterSignIn = true;
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
        QCOMPARE(asker.once(getOf("CIM_ComputerSystemPackage")).status, 401);
        QCOMPARE(engine.refusedAfterSignIn, 1);
        QCOMPARE(engine.requests.size(), 1);
    }

    void afterSoManyRefusalsItRefusesEverySignInUntilLeftAlone()
    {
        AmtByHand engine;
        engine.blockAfter = 3;
        engine.blockQuietMs = 1200;
        engine.blockClockMs = 0; // (moved by hand: a pause of this test's own is no quiet, T22)
        Asker asker{engine};
        asker.password = "wrong";
        for (int each = 0; each < 3; ++each) {
            QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 401);
        }
        QCOMPARE(engine.rejections, 3);
        QCOMPARE(engine.blockedRefusals, 0);
        asker.password = "secret";
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        QCOMPARE(engine.blockedRefusals, 1);
        // On its redirection port as well.
        Wire line(loopback(), engine.redirectionPort(), false);
        QVERIFY(line.open());
        QCOMPARE(startSession(line).verdict, 1);
        QCOMPARE(engine.redirectionRejections, 1);
        QCOMPARE(engine.blockedRefusals, 2);
        // Each try meanwhile starts its quiet again.
        const auto leftAlone = [&engine](qint64 ms) { engine.blockClockMs = engine.blockClockMs.value_or(0) + ms; };
        leftAlone(700);
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        leftAlone(1199);
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        QCOMPARE(engine.blockedRefusals, 4);
        leftAlone(1200);
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 200);
        QCOMPARE(engine.blockedRefusals, 4);
        QCOMPARE(engine.rejections, 6);
        // Refusals in a row: a good sign-in between them starts the count again.
        asker.password = "wrong";
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 401);
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 401);
        asker.password = "secret";
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 200);
        asker.password = "wrong";
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 401);
        asker.password = "secret";
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 200);
        QCOMPARE(engine.blockedRefusals, 4);
        QCOMPARE(engine.rejections, 9);
    }

    // --- What it is -----------------------------------------------------------------------------------------------

    void itTellsWhatItIsAndHowItsPowerStands()
    {
        AmtByHand engine(tlsOf("first"));
        Asker asker{engine};
        const Listed power = listOf(asker, "CIM_AssociatedPowerManagementService");
        QVERIFY(power.whole);
        QCOMPARE(power.pulls, 1);
        QCOMPARE(valueIn(power.items, "PowerState"), "2"_ba);
        QCOMPARE(valuesIn(power.items, "AvailableRequestedPowerStates"),
                 (QList<QByteArray>{"2", "5", "8", "10", "12"}));
        QCOMPARE(engine.powerReads, 1);
        engine.power = 8;
        engine.offered.clear();
        QCOMPARE(powerOf(asker), "8"_ba);
        QVERIFY(offeredBy(asker).isEmpty());
        const QByteArray package = listOf(asker, "CIM_ComputerSystemPackage").items;
        QCOMPARE(valueIn(package, "PlatformGUID"), "3C4A5B6C7D8E4F60A1B2C3D4E5F60718"_ba);
        QCOMPARE(engine.numberReads, 1);
        engine.guid.clear();
        QVERIFY(valuesIn(listOf(asker, "CIM_ComputerSystemPackage").items, "PlatformGUID").isEmpty());
        const QByteArray chassis = listOf(asker, "CIM_Chassis").items;
        QCOMPARE(valueIn(chassis, "Manufacturer"), "Example Computers"_ba);
        QCOMPARE(valueIn(chassis, "Model"), "Example Desk"_ba);
        QCOMPARE(valueIn(chassis, "SerialNumber"), "EX0000001"_ba);
        QCOMPARE(valueIn(listOf(asker, "CIM_BIOSElement").items, "Version"), "EX.1.0"_ba);
        QCOMPARE(valueIn(listOf(asker, "CIM_Card").items, "Model"), "Example Board"_ba);
        QCOMPARE(valueIn(listOf(asker, "CIM_Processor").items, "DeviceID"), "CPU 0"_ba);
        const QByteArray versions = listOf(asker, "CIM_SoftwareIdentity").items;
        QCOMPARE(valuesIn(versions, "InstanceID"),
                 (QList<QByteArray>{"Flash", "Netstack", "AMTApps", "AMT", "Sku", "VendorID"}));
        QCOMPARE(valuesIn(versions, "VersionString").value(3), "99.2.10"_ba);
        QCOMPARE(valueIn(asker.ask(getOf("IPS_HostBasedSetupService")).body, "CurrentControlMode"), "2"_ba);
        QCOMPARE(valueIn(asker.ask(getOf("CIM_BootService")).body, "Name"), "Intel(r) AMT Boot Service"_ba);
        // A list in as many pulls as told.
        engine.pullsPerList = 2;
        const Listed memory = listOf(asker, "CIM_PhysicalMemory");
        QVERIFY(memory.whole);
        QCOMPARE(memory.pulls, 2);
        QCOMPARE(valuesIn(memory.items, "BankLabel"), (QList<QByteArray>{"BANK 0", "BANK 1"}));
        // A value as told, whatever it holds.
        engine.sayInstead.insert("PowerState", "on");
        QCOMPARE(powerOf(asker), "on"_ba);
        engine.sayInstead.clear();
        // A value in another shape: twice, or as a record of its own; or written after hundreds of others.
        engine.guid = "3C4A5B6C7D8E4F60A1B2C3D4E5F60718";
        engine.reshaped.insert("PlatformGUID", AmtByHand::Shape::Twice);
        QCOMPARE(valuesIn(listOf(asker, "CIM_ComputerSystemPackage").items, "PlatformGUID"),
                 (QList<QByteArray>{"3C4A5B6C7D8E4F60A1B2C3D4E5F60718", "3C4A5B6C7D8E4F60A1B2C3D4E5F60718"}));
        engine.reshaped.insert("PlatformGUID", AmtByHand::Shape::AsARecord);
        const QByteArray record = listOf(asker, "CIM_ComputerSystemPackage").items;
        QVERIFY(valuesIn(record, "PlatformGUID").isEmpty());
        QVERIFY(
            record.contains("<g:PlatformGUID><g:Value>3C4A5B6C7D8E4F60A1B2C3D4E5F60718</g:Value></g:PlatformGUID>"));
        // Said where it is and again after hundreds of others; and by one more instance (T6).
        engine.reshaped.insert("PlatformGUID", AmtByHand::Shape::AgainLate);
        const QByteArray again = listOf(asker, "CIM_ComputerSystemPackage").items;
        QCOMPARE(valuesIn(again, "PlatformGUID"),
                 (QList<QByteArray>{"3C4A5B6C7D8E4F60A1B2C3D4E5F60718", "3C4A5B6C7D8E4F60A1B2C3D4E5F60718"}));
        QCOMPARE(valuesIn(again, "Other").size(), qsizetype{300});
        QVERIFY(again.indexOf("<g:PlatformGUID>") < again.indexOf("<g:Other>"));
        QVERIFY(again.lastIndexOf("<g:Other>") < again.lastIndexOf("<g:PlatformGUID>"));
        engine.reshaped.clear();
        engine.morePackages = {"0F1E2D3C4B5A69788796A5B4C3D2E1F0", QByteArray()};
        const QByteArray packages = listOf(asker, "CIM_ComputerSystemPackage").items;
        QCOMPARE(packages.count("<g:CIM_ComputerSystemPackage "), qsizetype{3});
        QCOMPARE(valuesIn(packages, "PlatformGUID"),
                 (QList<QByteArray>{"3C4A5B6C7D8E4F60A1B2C3D4E5F60718", "0F1E2D3C4B5A69788796A5B4C3D2E1F0"}));
        engine.morePackages.clear();
        engine.offered = {2, 8};
        engine.saidLast.insert("AvailableRequestedPowerStates", 300);
        const QByteArray late = listOf(asker, "CIM_AssociatedPowerManagementService").items;
        QCOMPARE(valuesIn(late, "Other").size(), qsizetype{300});
        QCOMPARE(valuesIn(late, "AvailableRequestedPowerStates"), (QList<QByteArray>{"2", "8"}));
        QVERIFY(late.indexOf("<g:PowerState>") < late.indexOf("<g:Other>"));
        QVERIFY(late.lastIndexOf("<g:Other>") < late.indexOf("<g:AvailableRequestedPowerStates>"));
        engine.saidLast.clear();
        // A class it has not: no route there; a context it did not give: refused.
        const Reply nowhere = asker.ask(getOf("CIM_NoSuchClass"));
        QCOMPARE(nowhere.status, 400);
        QVERIFY(nowhere.body.contains("b:DestinationUnreachable"));
        const Reply unknown = asker.ask(pullOf("CIM_Chassis", "00000000-0000-0000-0000-000000000000"));
        QCOMPARE(unknown.status, 400);
        QVERIFY(unknown.body.contains("b:InvalidEnumerationContext"));
        const Reply unasked = asker.ask(invoke("CIM_Chassis", "Repaint"));
        QCOMPARE(unasked.status, 400);
        QVERIFY(unasked.body.contains("b:ActionNotSupported"));
    }

    void itTellsHowItsKvmAndConsentStand()
    {
        AmtByHand engine;
        Asker asker{engine};
        const auto read = [&asker](const char* of, const char* name) {
            return valueIn(asker.ask(getOf(of)).body, name);
        };
        QCOMPARE(read("CIM_KVMRedirectionSAP", "EnabledState"), "6"_ba);
        QCOMPARE(read("IPS_KVMRedirectionSettingData", "EnabledByMEBx"), "true"_ba);
        QCOMPARE(read("IPS_KVMRedirectionSettingData", "SessionTimeout"), "0"_ba);
        engine.kvm = AmtByHand::Kvm::Disabled;
        QCOMPARE(read("CIM_KVMRedirectionSAP", "EnabledState"), "3"_ba);
        engine.kvm = AmtByHand::Kvm::Mebx;
        QCOMPARE(read("CIM_KVMRedirectionSAP", "EnabledState"), "3"_ba);
        QCOMPARE(read("IPS_KVMRedirectionSettingData", "EnabledByMEBx"), "false"_ba);
        engine.kvm = AmtByHand::Kvm::Absent;
        for (const char* const of : {"CIM_KVMRedirectionSAP", "IPS_KVMRedirectionSettingData", "IPS_OptInService"}) {
            const Reply none = asker.ask(getOf(of));
            QCOMPARE(none.status, 400);
            QVERIFY(none.body.contains("b:DestinationUnreachable"));
        }
        engine.kvm = AmtByHand::Kvm::Enabled;
        // Consent: where told, and always in client control mode.
        QCOMPARE(read("IPS_OptInService", "OptInRequired"), "0"_ba);
        QCOMPARE(read("IPS_KVMRedirectionSettingData", "OptInPolicy"), "false"_ba);
        engine.consent = true;
        QCOMPARE(read("IPS_OptInService", "OptInRequired"), "1"_ba);
        QCOMPARE(read("IPS_KVMRedirectionSettingData", "OptInPolicy"), "true"_ba);
        QCOMPARE(read("IPS_OptInService", "CanModifyOptInPolicy"), "1"_ba);
        engine.consent = false;
        engine.control = 1;
        QCOMPARE(read("IPS_OptInService", "OptInRequired"), "1"_ba);
        QCOMPARE(read("IPS_OptInService", "CanModifyOptInPolicy"), "0"_ba);
        QCOMPARE(read("IPS_HostBasedSetupService", "CurrentControlMode"), "1"_ba);
        engine.sessionTimeoutMinutes = 15;
        QCOMPARE(read("IPS_KVMRedirectionSettingData", "SessionTimeout"), "15"_ba);
        QCOMPARE(read("AMT_RedirectionService", "ListenerEnabled"), "true"_ba);
        engine.listener = false;
        QCOMPARE(read("AMT_RedirectionService", "ListenerEnabled"), "false"_ba);
    }

    // --- Power ------------------------------------------------------------------------------------------------------

    void itChangesThePowerAsAsked()
    {
        AmtByHand engine;
        Asker asker{engine};
        const Reply off = asker.ask(powerTo(8));
        QCOMPARE(off.status, 200);
        QVERIFY(off.body.contains("RequestPowerStateChange_OUTPUT"));
        QCOMPARE(returnOf(off), "0"_ba);
        QCOMPARE(powerOf(asker), "8"_ba);
        QCOMPARE(returnOf(asker.ask(powerTo(2))), "0"_ba);
        QCOMPARE(powerOf(asker), "2"_ba);
        QCOMPARE(returnOf(asker.ask(powerTo(12))), "0"_ba); // (off, gracefully)
        QCOMPARE(powerOf(asker), "8"_ba);
        // Not offered: 2, and nothing done.
        engine.offered = {2, 8};
        QCOMPARE(returnOf(asker.ask(powerTo(10))), "2"_ba);
        QCOMPARE(powerOf(asker), "8"_ba);
        // Told what to return: that, and nothing done.
        engine.returns = 1;
        QCOMPARE(returnOf(asker.ask(powerTo(2))), "1"_ba);
        QCOMPARE(powerOf(asker), "8"_ba);
        engine.returns.reset();
        // Taken, and not brought about.
        engine.drops = {2};
        QCOMPARE(returnOf(asker.ask(powerTo(2))), "0"_ba);
        QCOMPARE(powerOf(asker), "8"_ba);
        engine.drops.clear();
        QCOMPARE(returnOf(asker.ask(powerTo(2, "Another"))), "0"_ba);
        QCOMPARE(engine.powerChanges.size(), 7);
        const QList<int> asked{8, 2, 12, 10, 2, 2, 2};
        const QList<int> returned{0, 0, 0, 2, 1, 0, 0};
        for (qsizetype each = 0; each < asked.size(); ++each) {
            QCOMPARE(engine.powerChanges.value(each).asked, asked.at(each));
            QCOMPARE(engine.powerChanges.value(each).returned, returned.at(each));
        }
        QCOMPARE(engine.powerChanges.value(0).managed, "ManagedSystem"_ba);
        QCOMPARE(engine.powerChanges.value(6).managed, "Another"_ba);
    }

    void aPowerChangeIsSeenDoneOnlyAfterItsTime()
    {
        AmtByHand engine;
        engine.powerTakesMs = 800;
        Asker asker{engine};
        QCOMPARE(returnOf(asker.ask(powerTo(8))), "0"_ba);
        QCOMPARE(powerOf(asker), "2"_ba);
        QTest::qWait(1000);
        QCOMPARE(powerOf(asker), "8"_ba);
    }

    void aGracefulOffWithholdsOffUntilItIsDone()
    {
        AmtByHand engine;
        engine.gracefulTakesMs = 800;
        engine.gracefulSays = 4;
        Asker asker{engine};
        QCOMPARE(returnOf(asker.ask(powerTo(12))), "0"_ba);
        QCOMPARE(powerOf(asker), "4"_ba);
        QCOMPARE(offeredBy(asker), (QList<QByteArray>{"2", "5", "10", "12"}));
        QCOMPARE(returnOf(asker.ask(powerTo(8))), "2"_ba);
        QTest::qWait(1000);
        QCOMPARE(powerOf(asker), "8"_ba);
        QCOMPARE(offeredBy(asker), (QList<QByteArray>{"2", "5", "8", "10", "12"}));
        // Another command meanwhile ends the shutting down.
        QCOMPARE(returnOf(asker.ask(powerTo(2))), "0"_ba);
        QCOMPARE(returnOf(asker.ask(powerTo(12))), "0"_ba);
        QCOMPARE(returnOf(asker.ask(powerTo(2))), "0"_ba);
        QTest::qWait(1000);
        QCOMPARE(powerOf(asker), "2"_ba);
    }

    void aResetReadsOnAllThroughAndItsRedirectionPortIsQuietMeanwhile()
    {
        AmtByHand engine;
        engine.resetTakesMs = 1000;
        Asker asker{engine};
        QCOMPARE(returnOf(asker.ask(powerTo(10))), "0"_ba);
        QCOMPARE(powerOf(asker), "2"_ba);
        Wire early(loopback(), engine.redirectionPort(), false);
        QVERIFY(early.open());
        early.send(names::startKvm());
        QVERIFY(early.quietFor(300));
        QCOMPARE(engine.startsUnanswered, 1);
        QTest::qWait(900);
        Wire later(loopback(), engine.redirectionPort(), false);
        QVERIFY(later.open());
        QCOMPARE(startSession(later).verdict, 0);
        // Read as told meanwhile, where told.
        engine.resetSays = 8;
        QCOMPARE(returnOf(asker.ask(powerTo(5))), "0"_ba);
        QCOMPARE(powerOf(asker), "8"_ba);
        QTest::qWait(1200);
        QCOMPARE(powerOf(asker), "2"_ba);
    }

    void afterThePcComesOnItsRedirectionPortIsQuietForAWhile()
    {
        AmtByHand engine;
        engine.power = 8;
        engine.startingForMs = 1000;
        Asker asker{engine};
        QCOMPARE(returnOf(asker.ask(powerTo(2))), "0"_ba);
        Wire early(loopback(), engine.redirectionPort(), false);
        QVERIFY(early.open());
        early.send(names::startKvm());
        QVERIFY(early.quietFor(300));
        QCOMPARE(engine.startsUnanswered, 1);
        QTest::qWait(900);
        Wire later(loopback(), engine.redirectionPort(), false);
        QVERIFY(later.open());
        QCOMPARE(startSession(later).verdict, 0);
        QCOMPARE(engine.startsUnanswered, 1);
    }

    void someoneElseChangesThePowerBetweenTwoReads()
    {
        AmtByHand engine;
        engine.someoneElse = AmtByHand::SomeoneElse{2, 8};
        Asker asker{engine};
        QCOMPARE(powerOf(asker), "2"_ba);
        QCOMPARE(engine.changedBySomeoneElse, 0);
        QCOMPARE(powerOf(asker), "2"_ba); // (and off right after it was read)
        QCOMPARE(engine.changedBySomeoneElse, 1);
        QVERIFY(!engine.someoneElse);
        QCOMPARE(powerOf(asker), "8"_ba);
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // Another PC in the same realm (one realm and one password across a fleet): a nonce the first engine handed out is
    // not one it takes. It says so (stale), and lets nothing in under it.
    void anotherPcInTheSameRealmTakesNoNonceOfTheFirst()
    {
        AmtByHand engine;
        engine.newLease = AmtByHand::Lease{};
        engine.newLease->realm = engine.realm;
        Asker asker{engine};
        QCOMPARE(valueIn(listOf(asker, "CIM_ComputerSystemPackage").items, "PlatformGUID"),
                 "3C4A5B6C7D8E4F60A1B2C3D4E5F60718"_ba);
        QCOMPARE(engine.leasesTaken, 1);
        const QByteArray before = asker.challenge.nonce;
        const int stales = engine.stalesSent;
        const qsizetype asked = engine.requests.size();
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        QCOMPARE(engine.stalesSent, stales + 1);
        QCOMPARE(engine.requests.size(), asked);
        QVERIFY(asker.challenge.stale);
        QVERIFY(asker.challenge.nonce != before);
        QCOMPARE(asker.challenge.realm, engine.realm);
        QCOMPARE(valueIn(listOf(asker, "CIM_ComputerSystemPackage").items, "PlatformGUID"),
                 "99887766554433221100FFEEDDCCBBAA"_ba);
    }

    void anotherPcTakesTheAddressBetweenTheCheckAndTheSession()
    {
        AmtByHand engine;
        engine.newLease = AmtByHand::Lease{};
        Asker asker{engine};
        QCOMPARE(valueIn(listOf(asker, "CIM_ComputerSystemPackage").items, "PlatformGUID"),
                 "3C4A5B6C7D8E4F60A1B2C3D4E5F60718"_ba);
        QCOMPARE(engine.leasesTaken, 1);
        QVERIFY(!engine.newLease);
        // Signed in the realm it had: refused, and challenged in the other's.
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 401);
        QCOMPARE(asker.challenge.realm, "Digest:B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0"_ba);
        QCOMPARE(valueIn(asker.once(getOf("AMT_GeneralSettings")).body, "DigestRealm"),
                 "Digest:B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0"_ba);
        QCOMPARE(valueIn(listOf(asker, "CIM_ComputerSystemPackage").items, "PlatformGUID"),
                 "99887766554433221100FFEEDDCCBBAA"_ba);
        Wire line(loopback(), engine.redirectionPort(), false);
        QVERIFY(line.open());
        QCOMPARE(startSession(line).realm, "Digest:B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0"_ba);
        // Another engine on its redirection port: its own realm there, and a sign-in in the other's refused.
        engine.redirectionRealm = "Digest:C0C0C0C0C0C0C0C0C0C0C0C0C0C0C0C0";
        Wire other(loopback(), engine.redirectionPort(), false);
        QVERIFY(other.open());
        const Begun begun = startSession(other);
        QCOMPARE(begun.realm, "Digest:C0C0C0C0C0C0C0C0C0C0C0C0C0C0C0C0"_ba);
        QCOMPARE(begun.verdict, 0);
        Wire held(loopback(), engine.redirectionPort(), false);
        QVERIFY(held.open());
        Steps steps{held};
        steps.realmUsed = engine.realm;
        QCOMPARE(startSession(steps).verdict, 1);
    }

    // --- The KVM, the boot, consent ---------------------------------------------------------------------------------

    void itSwitchesItsKvmAndItsListener()
    {
        AmtByHand engine;
        engine.kvm = AmtByHand::Kvm::Disabled;
        Asker asker{engine};
        QCOMPARE(returnOf(asker.ask(kvmTo(2))), "0"_ba);
        QVERIFY(engine.kvm == AmtByHand::Kvm::Enabled);
        QCOMPARE(returnOf(asker.ask(kvmTo(3))), "0"_ba);
        QVERIFY(engine.kvm == AmtByHand::Kvm::Disabled);
        QCOMPARE(returnOf(asker.ask(kvmTo(7))), "5"_ba);
        QVERIFY(engine.kvm == AmtByHand::Kvm::Disabled);
        engine.kvm = AmtByHand::Kvm::Mebx; // (MEBx's switch is at the PC alone)
        QCOMPARE(returnOf(asker.ask(kvmTo(2))), "0"_ba);
        QVERIFY(engine.kvm == AmtByHand::Kvm::Mebx);
        QCOMPARE(engine.kvmChanges,
                 (QList<QByteArray>{"RequestedState=2", "RequestedState=3", "RequestedState=7", "RequestedState=2"}));
        engine.listener = false;
        const Reply put = asker.ask(listenerTo(true));
        QCOMPARE(put.status, 200);
        QCOMPARE(valueIn(put.body, "ListenerEnabled"), "true"_ba);
        QVERIFY(engine.listener);
        QCOMPARE(engine.kvmChanges.value(4), "ListenerEnabled=true"_ba);
        // Without the class's keys: refused, and nothing changed.
        const Reply half = asker.ask(listenerTo(false, false));
        QCOMPARE(half.status, 400);
        QVERIFY(half.body.contains("b:SchemaValidationError"));
        QVERIFY(engine.listener);
        engine.putFails = true;
        const Reply failed = asker.ask(listenerTo(false));
        QCOMPARE(failed.status, 500);
        QVERIFY(failed.body.contains("b:InternalError"));
        QVERIFY(engine.listener);
        QCOMPARE(engine.kvmChanges.size(), 5);
    }

    void itBootsIntoTheBiosSetupOnceAsAsked()
    {
        AmtByHand engine;
        Asker asker{engine};
        QCOMPARE(valueIn(asker.ask(getOf("AMT_BootCapabilities")).body, "BIOSSetup"), "true"_ba);
        const Reply put = asker.ask(bootPutOf(true));
        QCOMPARE(put.status, 200);
        QCOMPARE(valueIn(put.body, "BIOSSetup"), "true"_ba);
        QVERIFY(engine.biosSetupArmed);
        QCOMPARE(engine.bootPuts.size(), 1);
        QCOMPARE(engine.bootPuts.value(0).value("BIOSSetup"), "true"_ba);
        QCOMPARE(engine.bootPuts.value(0).value("InstanceID"), QByteArray(names::bootSettings));
        QCOMPARE(returnOf(asker.ask(roleOf())), "0"_ba);
        QVERIFY(engine.roleIsNext);
        QCOMPARE(returnOf(asker.ask(powerTo(10))), "0"_ba);
        // The start uses the role up, and leaves BIOSSetup as it was Put, as a real engine did (step 6).
        QVERIFY(engine.biosSetupArmed && !engine.roleIsNext);
        QCOMPARE(engine.bootSteps,
                 (QList<QByteArray>{"Put BIOSSetup=true", "Role=1 of Intel(r) AMT: Boot Configuration 0",
                                    "Role used by 10"}));
        QCOMPARE(valueIn(asker.ask(getOf("AMT_BootSettingData")).body, "BIOSSetup"), "true"_ba);
        // A Put that leaves a property out: refused, nothing changed.
        QCOMPARE(asker.ask(bootPutOf(false)).status, 200);
        const Reply half = asker.ask(bootPutOf(true, "UefiBootNumberOfParams"));
        QCOMPARE(half.status, 400);
        QVERIFY(half.body.contains("b:SchemaValidationError"));
        QVERIFY(!engine.biosSetupArmed);
        QCOMPARE(engine.bootPuts.size(), 2);
        // A start without the role uses nothing; off does not use the role; a start after it does.
        QCOMPARE(asker.ask(bootPutOf(true)).status, 200);
        QCOMPARE(returnOf(asker.ask(powerTo(8))), "0"_ba);
        QCOMPARE(returnOf(asker.ask(powerTo(2))), "0"_ba);
        QCOMPARE(engine.bootSteps.size(), 5);
        QCOMPARE(returnOf(asker.ask(roleOf())), "0"_ba);
        QCOMPARE(returnOf(asker.ask(powerTo(8))), "0"_ba);
        QVERIFY(engine.roleIsNext);
        QCOMPARE(returnOf(asker.ask(powerTo(2))), "0"_ba);
        QVERIFY(engine.biosSetupArmed && !engine.roleIsNext);
        QCOMPARE(engine.bootSteps.value(6), "Role used by 2"_ba);
        engine.roleReturns = 1;
        QCOMPARE(returnOf(asker.ask(roleOf())), "1"_ba);
        // A secure erase armed by another tool as the role is set: read back.
        engine.roleReturns = 0;
        engine.eraseArmedMeanwhile = true;
        QCOMPARE(returnOf(asker.ask(roleOf())), "0"_ba);
        QVERIFY(engine.secureEraseArmed);
        QVERIFY(!engine.eraseArmedMeanwhile);
        QCOMPARE(valueIn(asker.ask(getOf("AMT_BootSettingData")).body, "SecureErase"), "true"_ba);
        // A Put that clears the setup fails where told; one that arms it does not.
        engine.bootClearFails = true;
        QCOMPARE(asker.ask(bootPutOf(true)).status, 200);
        const Reply clear = asker.ask(bootPutOf(false));
        QCOMPARE(clear.status, 500);
        QVERIFY(engine.biosSetupArmed);
        engine.biosSetupSupported = false;
        QCOMPARE(valueIn(asker.ask(getOf("AMT_BootCapabilities")).body, "BIOSSetup"), "false"_ba);
        engine.sayInstead.insert("SecureErase", "maybe");
        QCOMPARE(valueIn(asker.ask(getOf("AMT_BootSettingData")).body, "SecureErase"), "maybe"_ba);
        // A fault told for one class's property alone: the other class's of that name is said as it is.
        engine.biosSetupSupported = true;
        engine.sayInstead.insert("AMT_BootSettingData.BIOSSetup", "maybe");
        QCOMPARE(valueIn(asker.ask(getOf("AMT_BootSettingData")).body, "BIOSSetup"), "maybe"_ba);
        QCOMPARE(valueIn(asker.ask(getOf("AMT_BootCapabilities")).body, "BIOSSetup"), "true"_ba);
        engine.reshaped.insert("AMT_BootSettingData.BIOSSetup", AmtByHand::Shape::Twice);
        QCOMPARE(valuesIn(asker.ask(getOf("AMT_BootSettingData")).body, "BIOSSetup"),
                 (QList<QByteArray>{"maybe", "maybe"}));
        QCOMPARE(valuesIn(asker.ask(getOf("AMT_BootCapabilities")).body, "BIOSSetup"), QList<QByteArray>{"true"});
        engine.saidLast.insert("AMT_BootSettingData.BIOSSetup", 300);
        const QByteArray late = asker.ask(getOf("AMT_BootSettingData")).body;
        QVERIFY(late.lastIndexOf("<g:Other>") < late.indexOf("<g:BIOSSetup>"));
        QVERIFY(!asker.ask(getOf("AMT_BootCapabilities")).body.contains("<g:Other>"));
    }

    // What a test changes right after one question is answered comes before the next: another PC that takes the address
    // then is asked by none of the nonces the first handed out.
    void aTestChangesTheEngineRightAfterAnAnswer()
    {
        AmtByHand engine;
        Asker asker{engine};
        QList<QByteArray> answered;
        engine.afterEach = [&engine, &answered](const QByteArray& what) {
            answered.append(what);
            if (what == "Get AMT_BootCapabilities") {
                engine.takeTheAddress(AmtByHand::Lease{});
            }
        };
        QCOMPARE(valueIn(asker.ask(getOf("AMT_BootCapabilities")).body, "BIOSSetup"), "true"_ba);
        QCOMPARE(answered, QList<QByteArray>{"Get AMT_BootCapabilities"});
        QCOMPARE(engine.leasesTaken, 1);
        const QByteArray before = asker.challenge.nonce;
        QCOMPARE(asker.once(getOf("AMT_BootSettingData")).status, 401);
        QVERIFY(asker.challenge.nonce != before);
        QCOMPARE(asker.challenge.realm, "Digest:B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0"_ba);
        QCOMPARE(answered.size(), qsizetype{1}); // (nothing let in under the first's nonce)
        QCOMPARE(valueIn(listOf(asker, "CIM_ComputerSystemPackage").items, "PlatformGUID"),
                 "99887766554433221100FFEEDDCCBBAA"_ba);
        QCOMPARE(answered.constLast(), "Pull CIM_ComputerSystemPackage"_ba);
    }

    void consentIsGivenWithTheCodeOnThePcsScreen()
    {
        AmtByHand engine;
        engine.consent = true;
        Asker asker{engine};
        Wire refused(loopback(), engine.redirectionPort(), false);
        QVERIFY(refused.open());
        const Begun without = startSession(refused);
        QCOMPARE(without.started.size(), 13);
        QCOMPARE(without.started.at(1), '\x01');
        QCOMPARE(without.verdict, -1);
        QVERIFY(refused.ends());
        QCOMPARE(engine.refusedForConsent, 1);
        QVERIFY(engine.codeOnScreen().isEmpty());
        QCOMPARE(engine.optInState(), 0);
        QCOMPARE(returnOf(asker.ask(optInOf("StartOptIn"))), "0"_ba);
        const QByteArray code = engine.codeOnScreen();
        QCOMPARE(code.size(), 6);
        QCOMPARE(engine.optInState(), 2);
        QCOMPARE(valueIn(asker.ask(getOf("IPS_OptInService")).body, "OptInState"), "2"_ba);
        QCOMPARE(returnOf(asker.ask(optInOf("StartOptIn"))), "2"_ba);
        const QByteArray wrong = code == "123456" ? "654321"_ba : "123456"_ba;
        QCOMPARE(returnOf(asker.ask(optInOf("SendOptInCode", wrong))), "1"_ba);
        QCOMPARE(engine.optInState(), 2);
        QCOMPARE(returnOf(asker.ask(optInOf("SendOptInCode", code))), "0"_ba);
        QCOMPARE(engine.optInState(), 3);
        QVERIFY(engine.codeOnScreen().isEmpty());
        // A session under it, and none after it.
        Wire under(loopback(), engine.redirectionPort(), false);
        QVERIFY(under.open());
        QCOMPARE(startSession(under).verdict, 0);
        QCOMPARE(kvmGoing(under), QByteArray::fromHex("4100000000000000"));
        QCOMPARE(engine.optInState(), 4);
        under.close();
        QVERIFY(turnUntil([&engine] { return engine.optInState() == 0; }, 5000));
        QCOMPARE(engine.kvmOpen, 0);
        QCOMPARE(engine.consentSteps,
                 (QList<QByteArray>{"StartOptIn 0", "StartOptIn 2", "SendOptInCode 1", "SendOptInCode 0"}));
        // Cancelled.
        QCOMPARE(returnOf(asker.ask(optInOf("StartOptIn"))), "0"_ba);
        QCOMPARE(returnOf(asker.ask(optInOf("CancelOptIn"))), "0"_ba);
        QCOMPARE(engine.optInState(), 0);
        // Refused by the engine: nothing shown.
        engine.consentRefusal = 16;
        QCOMPARE(returnOf(asker.ask(optInOf("StartOptIn"))), "16"_ba);
        QVERIFY(engine.codeOnScreen().isEmpty());
        engine.consentRefusal.reset();
        // A wrong code answered as told; a code timed out.
        engine.wrongCodeReturns = 2066;
        engine.codeLastsMs = 400;
        QCOMPARE(returnOf(asker.ask(optInOf("StartOptIn"))), "0"_ba);
        QCOMPARE(returnOf(asker.ask(optInOf("SendOptInCode", "000000"))), "2066"_ba);
        QTest::qWait(500);
        QCOMPARE(engine.optInState(), 0);
        QCOMPARE(engine.consentSteps.value(engine.consentSteps.size() - 1), "the code timed out"_ba);
        QCOMPARE(returnOf(asker.ask(optInOf("SendOptInCode", "000000"))), "2"_ba);
        // In client control mode it is needed whatever it was told; the status it refuses with, as told.
        engine.consent = false;
        engine.control = 1;
        engine.withoutConsentStatus = 3;
        Wire client(loopback(), engine.redirectionPort(), false);
        QVERIFY(client.open());
        QCOMPARE(startSession(client).started.at(1), '\x03');
        QCOMPARE(engine.refusedForConsent, 2);
    }

    // --- How it answers -------------------------------------------------------------------------------------------

    void itAnswersOddlyAsTold_data()
    {
        QTest::addColumn<int>("odd");
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("type");
        QTest::addColumn<QByteArray>("within");
        const QByteArray soap = "application/soap+xml; charset=UTF-8";
        QTest::newRow("html") << numberOf(Odd::Html) << 200 << "text/html"_ba
                              << "<!doctype html>"_ba;
        QTest::newRow("json") << numberOf(Odd::Json) << 200 << "application/json"_ba
                              << "\"ok\":true"_ba;
        QTest::newRow("nonsense") << numberOf(Odd::Nonsense) << 200 << soap << "this is not XML"_ba;
        QTest::newRow("doctype") << numberOf(Odd::Doctype) << 200 << soap << "<!ENTITY y "_ba;
        QTest::newRow("utf-16") << numberOf(Odd::Utf16) << 200 << "application/soap+xml; charset=UTF-16"_ba
                                << QByteArray::fromHex("fffe3c003f00");
        QTest::newRow("latin-1") << numberOf(Odd::Latin1) << 200 << soap << "encoding=\"ISO-8859-1\""_ba;
        QTest::newRow("huge") << numberOf(Odd::Huge) << 200 << soap << QByteArray(qsizetype{1024} * 1024, 'x');
        QTest::newRow("no body") << numberOf(Odd::NoBody) << 200 << soap << "<a:Header></a:Header></a:Envelope>"_ba;
        QTest::newRow("access denied") << numberOf(Odd::Fault) << 400 << soap << "b:AccessDenied"_ba;
        QTest::newRow("another fault") << numberOf(Odd::FaultOther) << 500 << soap << "b:InternalError"_ba;
    }

    void itAnswersOddlyAsTold()
    {
        QFETCH(int, odd);
        QFETCH(int, status);
        QFETCH(QByteArray, type);
        QFETCH(QByteArray, within);
        AmtByHand engine;
        engine.troubles.insert("Get AMT_GeneralSettings", {static_cast<Odd>(odd)});
        Asker asker{engine};
        const Reply answer = asker.ask(getOf("AMT_GeneralSettings"));
        QCOMPARE(answer.status, status);
        QCOMPARE(answer.headers.value("content-type"), type);
        QVERIFY(answer.body.contains(within));
        QCOMPARE(answer.headers.value("server"), QByteArray(names::server));
        QVERIFY(!answer.body.contains("desk-7")); // (instead of the answer)
        QCOMPARE(asker.ask(getOf("CIM_ComputerSystemPackage")).status, 200);
    }

    void itDripsAnAnswerOrDropsTheLineAsTold()
    {
        AmtByHand engine;
        Asker asker{engine};
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 200);
        engine.troubles.insert("AMT_GeneralSettings", {Odd::Trickle});
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings"), 800).status, 0);
        QVERIFY(engine.stand->dripped > 0);
        QVERIFY(!asker.wire->gone());
        engine.troubles.insert("AMT_GeneralSettings", {Odd::Dropped});
        asker.wire.reset();
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings")).status, 0);
        QVERIFY(asker.wire->ends());
        // An odd answer does nothing of what was asked.
        engine.troubles.insert("RequestPowerStateChange", {Odd::Dropped});
        QCOMPARE(asker.once(powerTo(8)).status, 0);
        QVERIFY(engine.powerChanges.isEmpty());
        QCOMPARE(engine.power, 2);
    }

    void aTroubleIsFoundByWhatOfThenClassThenMethodThenEvery()
    {
        AmtByHand engine;
        engine.troubles.insert("*", {Odd::Json});
        engine.troubles.insert("Get", {Odd::Html});
        engine.troubles.insert("CIM_Chassis", {Odd::Nonsense});
        engine.troubles.insert("Get CIM_Chassis", {Odd::NoBody});
        Asker asker{engine};
        QVERIFY(asker.ask(getOf("CIM_Chassis")).body.contains("<a:Header></a:Header>"));
        QVERIFY(asker.ask(enumerateOf("CIM_Chassis")).body.contains("this is not XML"));
        QVERIFY(asker.ask(getOf("AMT_GeneralSettings")).body.contains("<!doctype html>"));
        QVERIFY(asker.ask(enumerateOf("AMT_GeneralSettings")).body.contains("\"ok\":true"));
        // "challenge": the 401 that asks for a sign-in.
        engine.troubles.clear();
        engine.troubles.insert("challenge", {Odd::Html});
        Asker another{engine};
        const Reply page = another.once(getOf("AMT_GeneralSettings"));
        QCOMPARE(page.status, 200);
        QVERIFY(page.body.contains("<!doctype html>"));
        engine.troubles.insert("challenge", {std::nullopt, false, true});
        QCOMPARE(another.once(getOf("AMT_GeneralSettings")).status, 0);
        QVERIFY(another.wire->ends());
    }

    void aStalledAnswerComesOnlyOnceLetGo()
    {
        AmtByHand engine;
        Asker asker{engine};
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 200);
        engine.troubles.insert("RequestPowerStateChange", {std::nullopt, true});
        QCOMPARE(asker.once(powerTo(8), 600).status, 0);
        QCOMPARE(engine.power, 8); // (done all the same)
        QCOMPARE(engine.powerChanges.size(), 1);
        engine.letGo();
        const Reply late = asker.wire->reply();
        QCOMPARE(late.status, 200);
        QCOMPARE(returnOf(late), "0"_ba);
        QVERIFY(!engine.troubles.value("RequestPowerStateChange").stalls);
        QCOMPARE(asker.once(powerTo(2)).status, 200);
    }

    void aSlowAnswerComesLate()
    {
        AmtByHand engine;
        Asker asker{engine};
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 200);
        engine.troubles.insert("Get", {std::nullopt, false, false, 700});
        QCOMPARE(asker.once(getOf("AMT_GeneralSettings"), 300).status, 0);
        QCOMPARE(asker.wire->reply().status, 200);
    }

    void anAnswerCanHangUpAfterTheDeed()
    {
        AmtByHand engine;
        Asker asker{engine};
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 200);
        engine.troubles.insert("RequestPowerStateChange", {std::nullopt, false, true});
        QCOMPARE(asker.once(powerTo(8)).status, 0);
        QVERIFY(asker.wire->ends());
        QCOMPARE(engine.power, 8);
    }

    // --- Where it is ----------------------------------------------------------------------------------------------

    void itShowsTheCertificateItIsGivenOnEachPort()
    {
        AmtByHand engine(tlsOf("first"), tlsOf("second"));
        Wire wsman(loopback(), engine.port(), true);
        QVERIFY(wsman.open());
        QCOMPARE(wsman.fingerprint(), fingerprintOf("first"));
        Wire redirection(loopback(), engine.redirectionPort(), true);
        QVERIFY(redirection.open());
        QCOMPARE(redirection.fingerprint(), fingerprintOf("second"));
        QCOMPARE(startSession(redirection).verdict, 0);
        AmtByHand one(tlsOf("second"));
        Wire both(loopback(), one.redirectionPort(), true);
        QVERIFY(both.open());
        QCOMPARE(both.fingerprint(), fingerprintOf("second"));
        AmtByHand plain;
        Wire clear(loopback(), plain.redirectionPort(), false);
        QVERIFY(clear.open());
        QCOMPARE(startSession(clear).verdict, 0);
    }

    void somethingOnTheTlsPortFailsEveryHandshake()
    {
        HandshakeFails fails;
        QVERIFY(fails.isListening());
        Wire secure(loopback(), fails.port(), true);
        QVERIFY(!secure.open());
        QCOMPARE(fails.came, 1);
        Wire plain(loopback(), fails.port(), false);
        QVERIFY(plain.open());
        plain.send(httpOf(getOf("AMT_GeneralSettings"), {}, "POST"));
        QCOMPARE(plain.reply().status, 400);
        QVERIFY(plain.ends());
        QCOMPARE(fails.came, 2);
    }

    void anotherEngineAnswersAtAnotherLoopbackAddressOnTheSamePorts()
    {
        AmtByHand first;
        AmtByHand second({}, {}, AmtByHand::Where{QHostAddress(QHostAddress::LocalHostIPv6), first.port()});
        QVERIFY(second.isListening());
        QVERIFY(!second.stand->isListening()); // (nowhere at 127.0.0.1)
        QCOMPARE(second.port(), first.port());
        QCOMPARE(second.redirectionPort(), first.redirectionPort());
        second.guid = "11112222333344445555666677778888";
        Asker atFirst{first};
        Asker atSecond{second};
        atSecond.host = QHostAddress(QHostAddress::LocalHostIPv6);
        QCOMPARE(valueIn(listOf(atFirst, "CIM_ComputerSystemPackage").items, "PlatformGUID"),
                 "3C4A5B6C7D8E4F60A1B2C3D4E5F60718"_ba);
        QCOMPARE(valueIn(listOf(atSecond, "CIM_ComputerSystemPackage").items, "PlatformGUID"),
                 "11112222333344445555666677778888"_ba);
        QVERIFY(std::ranges::all_of(
            second.stand->asked, [](const Asked& one) { return one.at == QHostAddress(QHostAddress::LocalHostIPv6); }));
        Wire line(QHostAddress(QHostAddress::LocalHostIPv6), second.redirectionPort(), false);
        QVERIFY(line.open());
        QCOMPARE(startSession(line).verdict, 0);
        QCOMPARE(second.redirections, 1);
        QCOMPARE(first.redirections, 0);
    }

    // --- Its redirection port: the KVM --------------------------------------------------------------------------

    void itsKvmIsReadByTheProgramsOwnRfbReader()
    {
        AmtByHand engine(tlsOf("first"));
        engine.dropsKeysForMs = 1500;
        Wire line(loopback(), engine.redirectionPort(), true);
        QVERIFY(line.open());
        const Begun begun = startSession(line);
        QCOMPARE(begun.started, QByteArray::fromHex("1100000001000c000000000000"));
        QCOMPARE(begun.kinds, QByteArray::fromHex("04"));
        QCOMPARE(begun.realm, engine.realm);
        QCOMPARE(begun.verdict, 0);
        QCOMPARE(engine.redirectionSignIns, 1);
        QCOMPARE(kvmGoing(line), QByteArray::fromHex("4100000000000000"));
        QCOMPARE(engine.kvmSessions, 1);
        QCOMPARE(engine.kvmOpen, 1);
        qkvm::rfb::Client client(amtScreen());
        QVERIFY(pump(line, client, [&client] { return client.ready(); }));
        QCOMPARE(engine.clientVersions, (QList<QByteArray>{"RFB 003.008\n"}));
        QCOMPARE(client.name(), std::string("Intel(r) AMT KVM"));
        QCOMPARE(client.width(), 320);
        QCOMPARE(client.height(), 200);
        line.sendBytes(client.request(false));
        QVERIFY(pump(line, client, [&client] { return client.updates() == 1; }));
        QCOMPARE(client.frames(), std::uint64_t{0}); // (its size alone, first)
        line.sendBytes(client.request(true));
        QVERIFY(pump(line, client, [&client] { return client.updates() == 2; }));
        QCOMPARE(client.frames(), std::uint64_t{1});
        QVERIFY(client.rgb() == rfb_by_hand::as565(engine.picture).rgb);
        QCOMPARE(engine.pixelBits, QList<int>{16});
        QCOMPARE(engine.encodingsSaid, (QList<std::int32_t>{qkvm::rfb::raw, qkvm::rfb::desktopSize}));
        QCOMPARE(engine.updateRequests, 2);
        // Keys within moments of the handshake are lost; later ones taken, and the pointer.
        line.sendBytes(qkvm::rfb::keyEvent(0x61, true));
        QVERIFY(turnUntil([&engine] { return engine.keysDropped == 1; }, 5000));
        QVERIFY(engine.keys.isEmpty());
        QTest::qWait(1600);
        line.sendBytes(qkvm::rfb::keyEvent(0x61, true));
        line.sendBytes(qkvm::rfb::keyEvent(0x61, false));
        line.sendBytes(qkvm::rfb::pointerEvent(10, 20, 1));
        QVERIFY(turnUntil([&engine] { return engine.keys.size() == 2 && engine.pointers.size() == 1; }, 5000));
        QCOMPARE(engine.keys.value(0).keysym, std::uint32_t{0x61});
        QVERIFY(engine.keys.value(0).down);
        QVERIFY(!engine.keys.value(1).down);
        QCOMPARE(engine.pointers.value(0).x, 10);
        QCOMPARE(engine.pointers.value(0).y, 20);
        QCOMPARE(engine.pointers.value(0).buttons, std::uint8_t{1});
        // While it is open: in use, and neither off nor a power cycle taken.
        Asker asker{engine};
        QCOMPARE(valueIn(asker.ask(getOf("CIM_KVMRedirectionSAP")).body, "EnabledState"), "2"_ba);
        QCOMPARE(offeredBy(asker), (QList<QByteArray>{"2", "10", "12"}));
        QCOMPARE(returnOf(asker.ask(powerTo(8))), "2"_ba);
        QCOMPARE(returnOf(asker.ask(powerTo(5))), "2"_ba);
        line.close();
        QVERIFY(turnUntil([&engine] { return engine.kvmOpen == 0; }, 5000));
        QCOMPARE(returnOf(asker.ask(powerTo(8))), "0"_ba);
    }

    void itsKvmSpeaksRfbAsARealEnginesDoes()
    {
        AmtByHand engine;
        engine.picture = rfb_by_hand::pattern(8, 4, 9);
        Wire line(loopback(), engine.redirectionPort(), false);
        QVERIFY(line.open());
        Steps steps{line};
        QCOMPARE(startSession(steps).verdict, 0);
        steps.say(Step::KvmGoing);
        QCOMPARE(steps.hear(Step::KvmGoing), QByteArray::fromHex("4100000000000000"));
        QCOMPARE(steps.hear(Step::Greeting), "RFB 004.000\n"_ba);
        line.send("RFB 003.008\n");
        QCOMPARE(line.take(3), QByteArray::fromHex("020180")); // (None, and Intel's own)
        line.send(QByteArray::fromHex("01"));
        QCOMPARE(line.take(4), QByteArray::fromHex("00000000"));
        line.send(QByteArray::fromHex("01"));
        QCOMPARE(line.take(40), QByteArray::fromHex("00080004"
                                                    "10100001001f003f001f0b0500000000"
                                                    "00000010") +
                                    "Intel(r) AMT KVM");
        line.sendBytes(rfb_by_hand::firstWords({qkvm::rfb::raw, qkvm::rfb::desktopSize}, true));
        // A bell and the size first, then the screen whole to every request.
        line.sendBytes(qkvm::rfb::updateRequest(false, 0, 0, 8, 4));
        const QByteArray size = bytesOf(rfb_by_hand::update({rfb_by_hand::desktopSizeRect(8, 4)}));
        QCOMPARE(line.take(1 + size.size()), QByteArray::fromHex("02") + size);
        QCOMPARE(engine.encodingsSaid, (QList<std::int32_t>{qkvm::rfb::raw, qkvm::rfb::desktopSize}));
        QCOMPARE(engine.pixelBits, QList<int>{16});
        const QByteArray whole = bytesOf(rfb_by_hand::update({rfb_by_hand::raw565Rect(0, 0, engine.picture)}));
        line.sendBytes(qkvm::rfb::updateRequest(true, 0, 0, 8, 4));
        QCOMPARE(line.take(whole.size()), whole);
        // Told not to answer changes: nothing to an incremental request, the whole to a full one.
        engine.answersChanges = false;
        line.sendBytes(qkvm::rfb::updateRequest(true, 0, 0, 8, 4));
        QVERIFY(line.quietFor(300));
        line.sendBytes(qkvm::rfb::updateRequest(false, 0, 0, 8, 4));
        QCOMPARE(line.take(whole.size()), whole);
        // Cut text taken and let go of; what is no RFB of a client's ends the line.
        line.send(QByteArray::fromHex("0600000000000003") + "abc");
        QVERIFY(line.quietFor(200));
        line.send(QByteArray::fromHex("09"));
        QVERIFY(line.ends());
        // Without a bell or the size first: the screen at once.
        engine.bellFirst = false;
        engine.sizeFirst = false;
        engine.answersChanges = true;
        Wire again(loopback(), engine.redirectionPort(), false);
        QVERIFY(again.open());
        QCOMPARE(startSession(again).verdict, 0);
        QCOMPARE(kvmGoing(again), QByteArray::fromHex("4100000000000000"));
        qkvm::rfb::Client client(amtScreen());
        QVERIFY(pump(again, client, [&client] { return client.ready(); }));
        again.sendBytes(client.request(false));
        QVERIFY(pump(again, client, [&client] { return client.updates() == 1; }));
        QCOMPARE(client.frames(), std::uint64_t{1});
        QCOMPARE(engine.kvmSessions, 2);
    }

    void itsKvmRefusesWhatARealEngineRefused()
    {
        AmtByHand engine;
        // A format of 32 bits a pixel resets the line.
        Wire line(loopback(), engine.redirectionPort(), false);
        QVERIFY(line.open());
        QCOMPARE(startSession(line).verdict, 0);
        QCOMPARE(kvmGoing(line), QByteArray::fromHex("4100000000000000"));
        qkvm::rfb::Client wide(amtScreen(qkvm::rfb::Pixels::Rgb888));
        QVERIFY(pump(line, wide, [&wide] { return wide.ready(); }));
        QVERIFY(line.ends());
        QCOMPARE(engine.resets, 1);
        QCOMPARE(engine.pixelBits, QList<int>{32});
        // ...unless it takes them.
        engine.takesBits = 32;
        Wire taken(loopback(), engine.redirectionPort(), false);
        QVERIFY(taken.open());
        QCOMPARE(startSession(taken).verdict, 0);
        QCOMPARE(kvmGoing(taken), QByteArray::fromHex("4100000000000000"));
        qkvm::rfb::Client wider(amtScreen(qkvm::rfb::Pixels::Rgb888));
        QVERIFY(pump(taken, wider, [&wider] { return wider.ready(); }));
        QVERIFY(taken.quietFor(300));
        QCOMPARE(engine.resets, 1);
        // Another version of RFB, or another security type: the line ends.
        Wire old(loopback(), engine.redirectionPort(), false);
        QVERIFY(old.open());
        QCOMPARE(startSession(old).verdict, 0);
        QCOMPARE(kvmGoing(old), QByteArray::fromHex("4100000000000000"));
        QCOMPARE(old.take(12), "RFB 004.000\n"_ba);
        old.send("RFB 003.003\n");
        QVERIFY(old.ends());
        QCOMPARE(engine.clientVersions.value(engine.clientVersions.size() - 1), "RFB 003.003\n"_ba);
        Wire vnc(loopback(), engine.redirectionPort(), false);
        QVERIFY(vnc.open());
        QCOMPARE(startSession(vnc).verdict, 0);
        QCOMPARE(kvmGoing(vnc), QByteArray::fromHex("4100000000000000"));
        QCOMPARE(vnc.take(12), "RFB 004.000\n"_ba);
        vnc.send("RFB 003.008\n");
        QCOMPARE(vnc.take(3), QByteArray::fromHex("020180"));
        vnc.send(QByteArray::fromHex("02"));
        QCOMPARE(vnc.take(17), bytesOf(rfb_by_hand::join({rfb_by_hand::word(1), rfb_by_hand::reason("None only")})));
        QVERIFY(vnc.ends());
        // A cut text said to be over 64 KiB is not waited for: the line ends at its first eight bytes.
        engine.takesBits = 16;
        Wire cut(loopback(), engine.redirectionPort(), false);
        QVERIFY(cut.open());
        QCOMPARE(startSession(cut).verdict, 0);
        QCOMPARE(kvmGoing(cut), QByteArray::fromHex("4100000000000000"));
        qkvm::rfb::Client reader(amtScreen());
        QVERIFY(pump(cut, reader, [&reader] { return reader.ready(); }));
        QVERIFY(cut.quietFor(300)); // (the line stays, its format taken)
        cut.send(QByteArray::fromHex("0600000000010001"));
        QVERIFY(cut.ends());
        QCOMPARE(engine.resets, 1);
    }

    void itsRedirectionPortAnswersAsItsSettingsSay()
    {
        AmtByHand engine;
        // The listener off: nobody answers there.
        engine.listener = false;
        Wire off(loopback(), engine.redirectionPort(), false);
        QVERIFY(off.open());
        off.send(names::startKvm());
        QVERIFY(off.ends());
        QCOMPARE(off.takeAll(), QByteArray());
        QCOMPARE(engine.redirections, 1);
        engine.listener = true;
        // The KVM off: its start refused, the serial console's not.
        engine.kvm = AmtByHand::Kvm::Disabled;
        Wire kvmOff(loopback(), engine.redirectionPort(), false);
        QVERIFY(kvmOff.open());
        QCOMPARE(startSession(kvmOff).started, QByteArray::fromHex("1101000001000c000000000000"));
        QVERIFY(kvmOff.ends());
        Wire console(loopback(), engine.redirectionPort(), false);
        QVERIFY(console.open());
        QCOMPARE(startSession(console, true).verdict, 0);
        engine.kvm = AmtByHand::Kvm::Enabled;
        // Every start answered as told.
        engine.startStatus = 3;
        Wire told(loopback(), engine.redirectionPort(), false);
        QVERIFY(told.open());
        QCOMPARE(startSession(told).started.at(1), '\x03');
        engine.startStatus.reset();
        // The sign-ins it says it takes, as told.
        engine.authKinds = QByteArray::fromHex("0103");
        Wire kinds(loopback(), engine.redirectionPort(), false);
        QVERIFY(kinds.open());
        QCOMPARE(startSession(kinds).kinds, QByteArray::fromHex("0103"));
        // What is none of its: the line ends.
        Wire browser(loopback(), engine.redirectionPort(), false);
        QVERIFY(browser.open());
        browser.send("GET / HTTP/1.1\r\n\r\n");
        QVERIFY(browser.ends());
        Wire media(loopback(), engine.redirectionPort(), false);
        QVERIFY(media.open());
        media.send(QByteArray::fromHex("10000000") + "IDER");
        QVERIFY(media.ends());
        QCOMPARE(engine.redirections, 6);
    }

    void theRedirectionPortTakesItsOwnPasswordWhereTold()
    {
        AmtByHand engine;
        engine.redirectionPassword = "other";
        Wire first(loopback(), engine.redirectionPort(), false);
        QVERIFY(first.open());
        QCOMPARE(startSession(first).verdict, 1);
        QVERIFY(first.ends());
        QCOMPARE(engine.redirectionRejections, 1);
        Wire second(loopback(), engine.redirectionPort(), false);
        QVERIFY(second.open());
        Steps steps{second};
        steps.password = "other";
        QCOMPARE(startSession(steps).verdict, 0);
        Wire third(loopback(), engine.redirectionPort(), false);
        QVERIFY(third.open());
        Steps someone{third};
        someone.user = "someone";
        someone.password = "other";
        QCOMPARE(startSession(someone).verdict, 1);
        QCOMPARE(engine.redirectionSignIns, 3);
        QCOMPARE(engine.redirectionRejections, 2);
        // Its WS-Management keeps the first.
        Asker asker{engine};
        QCOMPARE(asker.ask(getOf("AMT_GeneralSettings")).status, 200);
    }

    void aSecondKvmSessionMeetsWhatItIsTold_data()
    {
        QTest::addColumn<int>("second");
        QTest::newRow("let in") << -1;
        QTest::newRow("in use") << numberOf(AmtByHand::Second::InUse);
        QTest::newRow("reset") << numberOf(AmtByHand::Second::Reset);
    }

    void aSecondKvmSessionMeetsWhatItIsTold()
    {
        QFETCH(int, second);
        AmtByHand engine;
        if (second >= 0) {
            engine.secondSession = static_cast<AmtByHand::Second>(second);
        }
        Wire first(loopback(), engine.redirectionPort(), false);
        QVERIFY(first.open());
        QCOMPARE(startSession(first).verdict, 0);
        QCOMPARE(kvmGoing(first), QByteArray::fromHex("4100000000000000"));
        Wire other(loopback(), engine.redirectionPort(), false);
        QVERIFY(other.open());
        const Begun begun = startSession(other);
        if (second < 0) {
            QCOMPARE(begun.verdict, 0);
            QCOMPARE(kvmGoing(other), QByteArray::fromHex("4100000000000000"));
            QCOMPARE(engine.kvmOpen, 2);
            QCOMPARE(engine.sessionsRefused, 0);
        } else if (second == static_cast<int>(AmtByHand::Second::InUse)) {
            QCOMPARE(begun.started, QByteArray::fromHex("1102000001000c000000000000"));
            QVERIFY(other.ends());
            QCOMPARE(engine.sessionsRefused, 1);
        } else {
            QVERIFY(begun.started.isEmpty());
            QVERIFY(other.ends());
            QCOMPARE(engine.sessionsRefused, 1);
        }
        // The serial console is no second KVM session.
        Wire console(loopback(), engine.redirectionPort(), false);
        QVERIFY(console.open());
        QCOMPARE(startSession(console, true).verdict, 0);
        QVERIFY(!first.gone());
        // Once the first has ended, the next is let in.
        other.close();
        first.close();
        QVERIFY(turnUntil([&engine] { return engine.kvmOpen == 0; }, 5000));
        Wire next(loopback(), engine.redirectionPort(), false);
        QVERIFY(next.open());
        QCOMPARE(startSession(next).verdict, 0);
        QCOMPARE(kvmGoing(next), QByteArray::fromHex("4100000000000000"));
        QCOMPARE(engine.kvmOpen, 1);
    }

    void aKvmSessionEndsAtItsTimeoutAndMaySayItIsRecorded()
    {
        AmtByHand engine;
        engine.sessionLastsMs = 500;
        engine.recorded = true;
        Wire line(loopback(), engine.redirectionPort(), false);
        QVERIFY(line.open());
        QCOMPARE(startSession(line).verdict, 0);
        QCOMPARE(kvmGoing(line), QByteArray::fromHex("f04100000000000000"));
        QCOMPARE(engine.sessionsTimedOut, 0);
        QVERIFY(line.ends());
        QCOMPARE(engine.sessionsTimedOut, 1);
        QVERIFY(turnUntil([&engine] { return engine.kvmOpen == 0; }, 5000));
    }

    void eachStepOfTheHandshakeCanStallBeSlowOrHangUp_data()
    {
        QTest::addColumn<int>("step");
        QTest::addColumn<int>("fault");
        const QList<std::pair<Step, const char*>> steps{{Step::Start, "start"},
                                                        {Step::Kinds, "kinds"},
                                                        {Step::Challenge, "challenge"},
                                                        {Step::Verdict, "verdict"},
                                                        {Step::KvmGoing, "kvm going"},
                                                        {Step::Greeting, "greeting"},
                                                        {Step::SerialStart, "serial start"}};
        for (const auto& [step, name] : steps) {
            for (const auto& [fault, how] :
                 QList<std::pair<int, const char*>>{{0, "stalls"}, {1, "is slow"}, {2, "hangs up"}}) {
                QTest::addRow("%s %s", name, how) << numberOf(step) << fault;
            }
        }
    }

    void eachStepOfTheHandshakeCanStallBeSlowOrHangUp()
    {
        QFETCH(int, step);
        QFETCH(int, fault);
        const auto at = static_cast<Step>(step);
        AmtByHand engine;
        if (fault == 0) {
            engine.stallAt = at;
        } else if (fault == 1) {
            engine.slowAt = at;
            engine.slowMs = 700;
        } else {
            engine.hangUpAt = at;
        }
        Wire line(loopback(), engine.redirectionPort(), false);
        QVERIFY(line.open());
        Steps steps{line, at == Step::SerialStart};
        const QList<Step> order = stepsTo(at == Step::SerialStart ? Step::SerialStart : Step::Greeting);
        for (const Step each : order) {
            steps.say(each);
            if (each != at) {
                QVERIFY(!steps.hear(each).isEmpty());
                continue;
            }
            if (fault == 2) {
                QVERIFY(line.ends());
                QVERIFY(line.takeAll().isEmpty());
                QCOMPARE(engine.hungUp, 1);
                return;
            }
            QVERIFY(steps.hear(each, 300).isEmpty());
            QVERIFY(!line.gone());
            if (fault == 0) {
                engine.letGo();
                QVERIFY(!engine.stallAt);
            }
            QVERIFY(!steps.hear(each).isEmpty());
        }
        // The rest went on as ever.
        QCOMPARE(engine.hungUp, 0);
        QCOMPARE(at == Step::SerialStart ? engine.serialSessions : engine.kvmSessions, 1);
    }

    // --- Its redirection port: the serial console ---------------------------------------------------------------

    void itsSerialConsoleSaysWhatThePcWrites()
    {
        AmtByHand engine(tlsOf("first"));
        engine.serialText = {"BIOS ready\r\n", "boot: "};
        Wire line(loopback(), engine.redirectionPort(), true);
        QVERIFY(line.open());
        Steps steps{line, true};
        QCOMPARE(startSession(steps).verdict, 0);
        steps.say(Step::SerialStart);
        QCOMPARE(steps.hear(Step::SerialStart), QByteArray::fromHex("2100000001000000010010010020010000005701000000"));
        QCOMPARE(engine.serialSessions, 1);
        QCOMPARE(engine.serialOpen, 1);
        QCOMPARE(line.take(10 + 12), serialTextOf("BIOS ready\r\n"));
        QCOMPARE(line.take(10 + 6), serialTextOf("boot: "));
        // A ping, and its pong.
        line.send(QByteArray::fromHex("2400000002000000"));
        QCOMPARE(line.take(8), QByteArray::fromHex("2500000002000000"));
        QCOMPARE(engine.serialPings, 1);
        // Text to the PC, recorded.
        line.send(QByteArray::fromHex("28000000030000000200") + "ls");
        QVERIFY(turnUntil([&engine] { return engine.serialToPc == QList<QByteArray>{"ls"}; }, 5000));
        // While it is open: neither off nor a power cycle taken.
        Asker asker{engine};
        QCOMPARE(offeredBy(asker), (QList<QByteArray>{"2", "10", "12"}));
        // Its end: the client's, answered, and the client's last word.
        line.send(QByteArray::fromHex("2200000004000000"));
        QCOMPARE(line.take(8), QByteArray::fromHex("2300000004000000"));
        line.send(QByteArray::fromHex("12000000"));
        QVERIFY(line.ends());
        QCOMPARE(engine.serialEnded, 1);
        QCOMPARE(engine.serialOpen, 0);
        // Refused as told, after a note that it is recorded.
        engine.serialStatus = 1;
        engine.serialRecorded = true;
        Wire refused(loopback(), engine.redirectionPort(), true);
        QVERIFY(refused.open());
        Steps again{refused, true};
        QCOMPARE(startSession(again).verdict, 0);
        again.say(Step::SerialStart);
        QCOMPARE(refused.take(24), QByteArray::fromHex("f0"
                                                       "2101000001000000010010010020010000005701000000"));
        QVERIFY(refused.ends());
        QCOMPARE(engine.serialSessions, 1);
        // What is no console start ends the line, unanswered.
        engine.serialStatus = 0;
        engine.serialRecorded = false;
        Wire wrong(loopback(), engine.redirectionPort(), true);
        QVERIFY(wrong.open());
        QCOMPARE(startSession(wrong, true).verdict, 0);
        wrong.send(QByteArray(24, '\x21'));
        QVERIFY(wrong.ends());
        QCOMPARE(wrong.takeAll(), QByteArray());
        QCOMPARE(engine.serialSessions, 1);
    }

    void itsSerialConsoleMisbehavesAsTold_data()
    {
        QTest::addColumn<int>("odd");
        QTest::newRow("silent") << numberOf(AmtByHand::SerialOdd::Silent);
        QTest::newRow("ends") << numberOf(AmtByHand::SerialOdd::Ends);
        QTest::newRow("nonsense") << numberOf(AmtByHand::SerialOdd::Nonsense);
        QTest::newRow("huge") << numberOf(AmtByHand::SerialOdd::Huge);
        QTest::newRow("flood") << numberOf(AmtByHand::SerialOdd::Flood);
    }

    void itsSerialConsoleMisbehavesAsTold()
    {
        QFETCH(int, odd);
        AmtByHand engine;
        engine.serialOdd = static_cast<AmtByHand::SerialOdd>(odd);
        engine.serialText = {"hello"};
        Wire line(loopback(), engine.redirectionPort(), false);
        QVERIFY(line.open());
        Steps steps{line, true};
        QCOMPARE(startSession(steps).verdict, 0);
        steps.say(Step::SerialStart);
        QCOMPARE(steps.hear(Step::SerialStart).size(), 23);
        QCOMPARE(line.take(15), serialTextOf("hello"));
        switch (engine.serialOdd) {
        case AmtByHand::SerialOdd::Silent:
            line.send(QByteArray::fromHex("2400000002000000"));
            QVERIFY(line.quietFor(400));
            QCOMPARE(engine.serialPings, 1);
            break;
        case AmtByHand::SerialOdd::Ends:
            QCOMPARE(line.take(8), QByteArray::fromHex("2300000001000000"));
            break;
        case AmtByHand::SerialOdd::Nonsense:
            QCOMPARE(line.take(8), QByteArray::fromHex("7700000000000000"));
            break;
        case AmtByHand::SerialOdd::Huge:
            QCOMPARE(line.take(10), QByteArray::fromHex("2a00000001000000ffff"));
            QCOMPARE(line.take(1000), QByteArray(1000, 'x'));
            QVERIFY(line.quietFor(300));
            break;
        case AmtByHand::SerialOdd::Flood:
            QVERIFY(turnUntil([&line] { return line.waiting() >= 400'000; }, 5000));
            QCOMPARE(line.take(10), QByteArray::fromHex("2a00000001000000c800"));
            break;
        case AmtByHand::SerialOdd::None:
            QFAIL("a row of its own");
        }
    }
};

QTEST_GUILESS_MAIN(TestAmtByHand)
#include "test_amt_by_hand.moc"
