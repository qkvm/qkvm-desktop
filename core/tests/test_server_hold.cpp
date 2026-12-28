#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <QBuffer>
#include <QElapsedTimer>
#include <QHash>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QScopeGuard>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThread>

#include <qkvm/core/server_client.h>

#include "line_threads.h"
#include "lost_with_its_line.h"
#include "server_lines.h"
#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::LostWithItsLine;
using core::testing::NobodyThere;
using core::testing::StandIn;

namespace {

constexpr const char* aMark = core::testing::aTarget;
constexpr const char* aKey = "qkvm_Display0Key1Of2This3Case";
constexpr const char* healthOfOne = core::testing::aQkvm040;
// A sign-in in the browser: its id, and what proves that it was this program that asked for it.
constexpr const char* aSignIn = "IdOfASignInBegunInTheBrowser_0123456789-abc";
constexpr const char* aVerifier = "VerifierOfOneSignInInTheBrowser_0123456789a";

// (Made anew for each use, as the text it is taken from is written over.)
core::HandoffVerifier theVerifier()
{
    QString text = QString::fromLatin1(aVerifier);
    return core::HandoffVerifier::takenFrom(text);
}

QByteArray theSession()
{
    return QByteArray(43, 's');
}

// What no program but the qKVM may be handed: each of these, wherever it stands in what came.
QList<QByteArray> secrets()
{
    return {
        theSession(), "typed-password",      "typed-phrase",          aKey,      "typed on the machine",
        "pc/actions", "what-the-file-holds", "the-image's-own-bytes", aVerifier, theVerifier().challenge().toLatin1()};
}

// A wall of one machine, "pc", whose mark is `there`. (Its JSON in one piece, and not in the class below: Qt's moc
// finds no class where one holds a raw string in pieces.)
QByteArray wallOf(const QByteArray& there)
{
    QByteArray wall =
        R"({"devices": [{"id": "pc", "name": "PC", "host": "192.0.2.7", "kind": "jetkvm", "target": "?"}]})";
    return wall.replace('?', there);
}

// A qKVM 0.4.0 of one machine, "pc", that keeps its lines and does whatever it is asked. Its lines' proofs are among
// what it was asked (StandIn::provesByItsAnswers).
Answered asAQkvm(const Asked& asked)
{
    const QByteArray& path = asked.path;
    if (path == "/healthz") {
        return {200, healthOfOne};
    }
    if (path == "/api/v1/login" || path == "/api/v1/display") {
        const bool screen = path == "/api/v1/display";
        return {200,
                screen ? R"({"ok": true, "user": {"id": "s1", "name": "Screen", "role": "viewer", "token": true}})"
                       : R"({"ok": true, "user": {"id": "a1", "name": "anna", "role": "admin"}})",
                "application/json",
                {"Set-Cookie: qkvm_session=" + QByteArray(43, 'n') + "; Path=/; HttpOnly"}};
    }
    if (path == "/api/v1/handoff/begin") {
        return {200, QByteArray(R"({"id": "?", "expires_in": 300, "interval": 3, "at": null})").replace('?', aSignIn)};
    }
    if (path == "/api/v1/handoff/poll") {
        return {200, R"({"state": "waiting", "left": 280})"};
    }
    if (path == "/api/v1/session") {
        return {200, R"({"initialized": true, "authenticated": false})"};
    }
    if (path == "/api/v1/wall") {
        return {200, R"({"devices": []})"};
    }
    if (path == "/api/v1/export") {
        return {200, R"({"format": "qkvm-export"})"};
    }
    if (path == "/api/v1/import/read") {
        return {200, R"({"encrypted":true,"devices":null,"actions":null,"alerts":null,"wall":null,"left_out":[]})"};
    }
    if (path == "/api/v1/status") {
        return {200, "{}"};
    }
    if (path.startsWith("/api/v1/devices/pc/snapshot")) {
        return {200, core::testing::aPicture(), "image/jpeg"};
    }
    if (path.startsWith("/api/v1/devices/pc/console")) {
        return {200, QJsonDocument(QJsonObject{{u"url"_s, u"https://pc.example/console?pass=abc"_s}})
                         .toJson(QJsonDocument::Compact)};
    }
    if (path.startsWith("/api/v1/devices/pc/media/upload")) {
        return {200, R"({"ok": true, "sha256": null})"};
    }
    if (path.startsWith("/api/v1/devices/pc/live")) {
        return {200, R"({"v": 2, "ticket": "p4ss-for-one-line_0123456789"})"};
    }
    return {200, R"({"ok": true, "note": null, "mounted": null, "ids": [], "amt_view": "live"})"};
}

struct Qkvm {
    std::function<Answered(const Asked&)> answers = asAQkvm;
    StandIn server;
    core::ServerClient client;

    explicit Qkvm(quint16 port = 0) : server([this](const Asked& asked) { return answers(asked); }, port)
    {
        server.keepsLines = true;
        server.provesByItsAnswers = true;
        static_cast<void>(client.setAddress(server.address()));
        client.setSession(theSession());
    }

    // What was asked on the line of this number, in its order.
    QList<Asked> on(int line) const
    {
        QList<Asked> found;
        std::ranges::copy_if(server.asked, std::back_inserter(found),
                             [line](const Asked& one) { return one.line == line; });
        return found;
    }
    // Everything asked but what the server is.
    QList<Asked> asked() const
    {
        QList<Asked> found;
        std::ranges::copy_if(server.asked, std::back_inserter(found),
                             [](const Asked& one) { return one.path != "/healthz"; });
        return found;
    }
    int proofs() const
    {
        return static_cast<int>(std::ranges::count_if(
            server.asked, [](const Asked& one) { return one.path == "/healthz" && !one.headers.contains("x-qkvm"); }));
    }
    // What is wrong with a line that carried anything: nothing where the first question on it was what answers there,
    // with nothing that says who asks.
    QStringList notHeld() const
    {
        QStringList wrong;
        for (const Asked& one : asked()) {
            const Asked first = on(one.line).constFirst();
            if (first.path != "/healthz" || first.headers.contains("cookie") || !first.body.isEmpty()) {
                wrong.append(
                    QString::fromLatin1(one.method + ' ' + one.path + " went on a line begun with " + first.path));
            }
        }
        return wrong;
    }
};

// Another program at the address the qKVM had: it takes every line, keeps all that came, and says yes to everything
// with a page.
class Another {
public:
    explicit Another(quint16 port,
                     const QByteArray& says = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n"
                                              "Content-Length: 4\r\n\r\nhey!",
                     qint64 pours = 0)
        : m_says(says), m_pours(pours)
    {
        QObject::connect(&m_server, &QTcpServer::newConnection, &m_server, [this] {
            while (QTcpSocket* const line = m_server.nextPendingConnection()) {
                ++lines;
                QObject::connect(line, &QTcpSocket::readyRead, line, [this, line] {
                    const QByteArray came = line->readAll();
                    heard += came;
                    if (came.contains("\r\n\r\n")) {
                        line->write(m_says);
                    }
                });
                // (A piece, and the next once Windows has taken it: it takes one of any size whole.)
                QObject::connect(line, &QTcpSocket::bytesWritten, line, [this, line] {
                    if (line->bytesToWrite() == 0 && poured < m_pours) {
                        const QByteArray piece(qsizetype{64} * 1024, ' ');
                        poured += piece.size();
                        line->write(piece);
                    }
                });
                QObject::connect(line, &QTcpSocket::disconnected, line, &QObject::deleteLater);
            }
        });
        listens = m_server.listen(QHostAddress::LocalHost, port);
    }

    quint16 port() const { return m_server.serverPort(); }
    bool listens = false;
    int lines = 0;
    qint64 poured = 0; // behind what it says, in pieces as the line takes them
    QByteArray heard;
    // The first secret among all that came; empty: none did.
    QByteArray secretHeard() const
    {
        const QList<QByteArray> all = secrets();
        const auto at = std::ranges::find_if(all, [this](const QByteArray& one) { return heard.contains(one); });
        return at == all.end() ? QByteArray() : *at;
    }

private:
    QByteArray m_says;
    qint64 m_pours;
    QTcpServer m_server;
};

// What came of a call: nothing yet, a yes (an empty code), or why not.
using Came = std::optional<std::string>;

core::Action typing()
{
    core::Action what = core::Action::type(u"typed on the machine"_s, true);
    what.target = QString::fromLatin1(aMark);
    return what;
}

// Every call that carries the session, or something else nobody but the server may see, by its name in a table.
// (words: and in which words it was told why not, where that is asked for.)
void callOf(core::ServerClient& client, const QString& kind, const std::shared_ptr<Came>& came,
            const std::shared_ptr<std::string>& words = nullptr)
{
    const auto heard = [came, words](const auto& answer) {
        *came = answer.ok() ? std::string() : answer.error().code;
        if (words != nullptr && !answer.ok()) {
            *words = answer.error().message;
        }
    };
    const QString mark = QString::fromLatin1(aMark);
    if (kind == "sign in"_L1) {
        client.signIn(u"anna"_s, u"typed-password"_s, {}, true, heard);
    } else if (kind == "display link"_L1) {
        client.openDisplay(aKey, heard);
    } else if (kind == "browser sign-in"_L1) {
        client.beginHandoff(theVerifier().challenge(), heard);
    } else if (kind == "browser poll"_L1) {
        core::Handoff begun;
        begun.id = QString::fromLatin1(aSignIn);
        client.pollHandoff(begun, theVerifier(), heard);
    } else if (kind == "session"_L1) {
        client.askSession([heard](const base::Result<core::Session>& said) { heard(said); });
    } else if (kind == "wall"_L1) {
        client.askWall(heard);
    } else if (kind == "status"_L1) {
        client.askStatus(heard);
    } else if (kind == "picture"_L1) {
        client.askSnapshot(u"pc"_s, 320, 0, mark, [heard](const base::Result<core::Snapshot>& said) { heard(said); });
    } else if (kind == "action"_L1) {
        client.act(u"pc"_s, typing(), heard);
    } else if (kind == "console"_L1) {
        client.askConsole(u"pc"_s, mark, heard);
    } else if (kind == "view"_L1) {
        client.setView(u"pc"_s, u"live"_s, mark, heard);
    } else if (kind == "order"_L1) {
        client.arrange({}, heard);
    } else if (kind == "export"_L1) {
        client.exportWall(u"typed-password"_s, u"typed-phrase"_s, {u"devices"_s}, heard);
    } else if (kind == "file"_L1) {
        client.readFile(R"({"format": "qkvm-export", "sealed": "what-the-file-holds"})", u"typed-phrase"_s, heard);
    } else if (kind == "live pass"_L1) {
        client.askLive(u"pc"_s, mark, heard);
    } else if (kind == "upload"_L1) {
        auto image = std::make_unique<QBuffer>();
        image->setData(QByteArray("the-image's-own-bytes").repeated(20'000));
        static_cast<void>(image->open(QIODevice::ReadOnly));
        client.uploadMedia(u"pc"_s, u"small.iso"_s, u"PC"_s, mark, std::move(image), heard);
    } else if (kind == "sign out"_L1) {
        client.signOut(heard);
    }
}

void everyCall()
{
    QTest::addColumn<QString>("kind");
    for (const char* kind :
         {"sign in", "display link", "browser sign-in", "browser poll", "session", "wall", "status", "picture",
          "action", "console", "view", "order", "export", "file", "live pass", "upload", "sign out"}) {
        QTest::newRow(kind) << QString::fromLatin1(kind);
    }
}

bool cameWithin(const std::shared_ptr<Came>& came, int ms = 15'000)
{
    return core::testing::turnUntil([&] { return came->has_value(); }, ms);
}

// Asks what answers at the address, and whether it is a qKVM.
bool saidWhatItIs(core::ServerClient& client)
{
    std::optional<bool> said;
    client.askHealth([&said](const base::Result<core::Health>& health) { said = health.ok(); });
    return core::testing::turnUntil([&] { return said.has_value(); }, 15'000) && said.value_or(false);
}

} // namespace

// Over plain HTTP nothing says who answers at an address, so what nobody but the server may be handed (the session, a
// password, a display link's key, a file, an action) goes only on a connection on which a qKVM has just said so
// itself (ServerLines; the outside security review of 0.3.0, 8-F1). Seen from the far end: what came on each line, and
// in which order.
class TestServerHold : public QObject {
    Q_OBJECT

    LostWithItsLine m_lost; // (a device that closes its lines without a word)

private slots:
    void init() { m_lost.rowBegins(); }
    void everyLineIsFirstAskedWhatAnswersThere_data() { everyCall(); }
    void everyLineIsFirstAskedWhatAnswersThere()
    {
        QFETCH(const QString, kind);
        Qkvm at;
        const auto came = std::make_shared<Came>();
        callOf(at.client, kind, came);
        QVERIFY(cameWithin(came));
        QCOMPARE(came->value_or("nothing came"), std::string());
        QVERIFY(!at.asked().isEmpty());
        const QStringList wrong = at.notHeld();
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u"; "_s)));
    }

    // The qKVM said what it is, and its address is another program's by the time of the call.
    void whateverTakesTheAddressIsHandedNothing_data() { everyCall(); }
    void whateverTakesTheAddressIsHandedNothing()
    {
        QFETCH(const QString, kind);
        Qkvm at;
        QVERIFY(saidWhatItIs(at.client));
        const quint16 port = at.server.serverPort();
        at.server.takeNoMore();
        at.server.endLines();
        const Another another(port);
        QVERIFY(another.listens);
        const auto came = std::make_shared<Came>();
        const auto words = std::make_shared<std::string>();
        callOf(at.client, kind, came, words);
        QVERIFY(cameWithin(came));
        QCOMPARE(another.secretHeard(), QByteArray());
        if (m_lost.beginsAnew(core::ServerClient::unreachable, {came->value_or(""), *words}, at.asked().size(),
                              {.tls = false})) {
            whateverTakesTheAddressIsHandedNothing();
            return;
        }
        QCOMPARE(came->value_or("nothing came"), std::string(core::ServerClient::notSent));
        QVERIFY(another.lines > 0);
        QVERIFY2(!another.heard.contains("POST ") && !another.heard.contains("PUT ") &&
                     !another.heard.contains("/api/"),
                 another.heard.constData());
    }

    // ...and where it takes it while a question waits for its line: the qKVM answered that line's proof, and fell
    // before the question went on it. It goes on no line that was not asked itself.
    void aLineThatEndedBeforeItsQuestionWentIsFollowedByOneThatIsAskedAnew()
    {
        const quint16 port = [] {
            const StandIn any([](const Asked&) { return Answered{}; });
            return any.serverPort();
        }();
        std::unique_ptr<Another> another;
        QTcpServer once;
        QObject::connect(&once, &QTcpServer::newConnection, &once, [&] {
            QTcpSocket* const line = once.nextPendingConnection();
            QObject::connect(line, &QTcpSocket::readyRead, line, [&, line] {
                if (!line->peek(8192).contains("\r\n\r\n")) {
                    return;
                }
                static_cast<void>(line->readAll());
                const QByteArray says(healthOfOne);
                line->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(says.size()) + "\r\n\r\n" +
                            says);
                line->flush();
                once.close();
                another = std::make_unique<Another>(port);
                line->disconnectFromHost();
            });
        });
        QVERIFY(once.listen(QHostAddress::LocalHost, port));
        core::ServerClient client;
        QVERIFY(client.setAddress(u"http://127.0.0.1:%1"_s.arg(port)).ok());
        client.setSession(theSession());
        const auto came = std::make_shared<Came>();
        const auto words = std::make_shared<std::string>();
        callOf(client, u"export"_s, came, words);
        QVERIFY(cameWithin(came));
        QVERIFY(another != nullptr && another->listens);
        QCOMPARE(another->secretHeard(), QByteArray());
        if (m_lost.beginsAnew(core::ServerClient::unreachable, {came->value_or(""), *words},
                              another->heard.count("/api/"), {.tls = false})) {
            aLineThatEndedBeforeItsQuestionWentIsFollowedByOneThatIsAskedAnew();
            return;
        }
        QCOMPARE(came->value_or("nothing came"), std::string(core::ServerClient::notSent));
    }

    // What answers there as a qKVM that this program does not speak to gets nothing either, and is told as that.
    void aLineOfAServerOfAnotherApiCarriesNothing()
    {
        Qkvm at;
        at.answers = [](const Asked& asked) {
            const bool proof = asked.path == "/healthz" && !asked.headers.contains("x-qkvm");
            return proof ? Answered{200, R"({"status": "ok", "version": "9.0.0", "api": ["v7"]})"} : asAQkvm(asked);
        };
        const auto came = std::make_shared<Came>();
        callOf(at.client, u"sign in"_s, came);
        QVERIFY(cameWithin(came));
        QCOMPARE(came->value_or("nothing came"), std::string(core::ServerClient::otherVersion));
        QCOMPARE(at.asked().size(), 0);
    }

    // What acts on a machine goes only on a line on which 0.4.0 or later was said, whatever was said on another.
    void anActionGoesOnNoLineOfAnOlderServer()
    {
        Qkvm at;
        at.answers = [](const Asked& asked) {
            const bool proof = asked.path == "/healthz" && !asked.headers.contains("x-qkvm");
            Answered said =
                proof ? Answered{200, R"({"status": "ok", "version": "0.3.2", "api": ["v1"]})"} : asAQkvm(asked);
            said.keepsItsLine = proof; // (so that the word asked right before the action is on another line than it is)
            return said;
        };
        const auto came = std::make_shared<Came>();
        callOf(at.client, u"action"_s, came);
        QVERIFY(cameWithin(came));
        QCOMPARE(came->value_or("nothing came"), std::string(core::olderServer));
        QCOMPARE(at.asked().size(), 0);
        // (Which is that line's alone: what only asks goes.)
        const auto wall = std::make_shared<Came>();
        callOf(at.client, u"wall"_s, wall);
        QVERIFY(cameWithin(wall));
        QCOMPARE(wall->value_or("nothing came"), std::string());
    }

    // A proof that is no answer of a qKVM's, in each way it may be none: nothing goes.
    void whatDoesNotSayItIsAQkvmIsHandedNothing_data()
    {
        QTest::addColumn<QByteArray>("says");
        const auto said = [](const QByteArray& status, const QByteArray& body) {
            return "HTTP/1.1 " + status +
                   "\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) +
                   "\r\n\r\n" + body;
        };
        const QByteArray itself(healthOfOne);
        QTest::newRow("a refusal, with a qKVM's words") << said("503 Busy", itself);
        QTest::newRow("a page") << said("200 OK", "<html></html>");
        QTest::newRow("a way elsewhere") << QByteArray(
            "HTTP/1.1 302 Found\r\nLocation: /login\r\nContent-Length: 0\r\n\r\n");
        QTest::newRow("too large") << said("200 OK", itself + QByteArray(80'000, ' '));
        QTest::newRow("no HTTP") << QByteArray("SSH-2.0-OpenSSH_9.9\r\n\r\n");
    }
    void whatDoesNotSayItIsAQkvmIsHandedNothing()
    {
        QFETCH(const QByteArray, says);
        const Another another(0, says);
        // (Its port: Windows chose it.)
        const quint16 port = another.port();
        core::ServerClient client;
        QVERIFY(client.setAddress(u"http://127.0.0.1:%1"_s.arg(port)).ok());
        client.setSession(theSession());
        for (const QString& kind : {u"sign in"_s, u"browser sign-in"_s, u"browser poll"_s, u"wall"_s}) {
            const auto came = std::make_shared<Came>();
            callOf(client, kind, came);
            QVERIFY(cameWithin(came));
            QVERIFY(!came->value_or("").empty());
        }
        QCOMPARE(another.secretHeard(), QByteArray());
        QVERIFY(!another.heard.contains("/api/"));
    }

    // Whoever answers there may pour out what it likes: no more is read of it than a qKVM's word of itself may be long.
    void aWordWithoutAnEndIsReadNoFurther()
    {
        constexpr qint64 all = qint64{64} * 1024 * 1024;
        const Another another(0,
                              "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                                  QByteArray::number(all) + "\r\n\r\n",
                              all);
        core::ServerClient client;
        QVERIFY(client.setAddress(u"http://127.0.0.1:%1"_s.arg(another.port())).ok());
        client.setSession(theSession());
        const auto came = std::make_shared<Came>();
        callOf(client, u"wall"_s, came);
        QVERIFY(cameWithin(came));
        QVERIFY(!came->value_or("").empty());
        QCOMPARE(another.secretHeard(), QByteArray());
        // (What Windows holds for the two ends of a line is far below this.)
        QVERIFY2(another.poured > 0 && another.poured < all / 8, qPrintable(QString::number(another.poured)));
    }

    // The word that is asked right before something is sent, and that, go on one line: no more round trips than before.
    void whatSendsGoesOnTheLineOfAWordJustHeard()
    {
        Qkvm at;
        QVERIFY(saidWhatItIs(at.client));
        const auto came = std::make_shared<Came>();
        callOf(at.client, u"sign in"_s, came);
        QVERIFY(cameWithin(came));
        QCOMPARE(at.server.lines, 1);
        QCOMPARE(at.server.asked.size(), 2);
        QCOMPARE(at.server.asked.constLast().path, "/api/v1/login"_ba);
        // ...and an action, which waits for a word asked after it.
        const auto acted = std::make_shared<Came>();
        callOf(at.client, u"action"_s, acted);
        QVERIFY(cameWithin(acted));
        QCOMPARE(at.server.lines, 2);
        QCOMPARE(at.on(2).size(), 2);
        QCOMPARE(at.proofs(), 0);
    }

    // Not on a line that said it a while ago, which its server may be closing just then, nor on one that carried
    // something since (b11).
    void whatSendsGoesOnNoOlderLine()
    {
        Qkvm at;
        QVERIFY(saidWhatItIs(at.client));
        QTest::qWait(core::ServerLines::freshMs + 150);
        const auto came = std::make_shared<Came>();
        callOf(at.client, u"order"_s, came);
        QVERIFY(cameWithin(came));
        QCOMPARE(at.asked().constLast().line, 2);
        QVERIFY(saidWhatItIs(at.client));
        for (const char* kind : {"wall", "order", "order"}) {
            const auto next = std::make_shared<Came>();
            callOf(at.client, QString::fromLatin1(kind), next);
            QVERIFY(cameWithin(next));
            QCOMPARE(next->value_or("nothing came"), std::string());
        }
        const QList<Asked> asked = at.asked();
        QCOMPARE(asked.size(), 4);
        QCOMPARE(asked.at(1).path, "/api/v1/wall"_ba);
        const QSet<int> lines{asked.at(0).line, asked.at(1).line, asked.at(2).line, asked.at(3).line};
        QCOMPARE(lines.size(), 4);
        QVERIFY2(at.notHeld().isEmpty(), qPrintable(at.notHeld().join(u"; "_s)));
    }

    // What only asks goes on a line kept, for as long as it is kept: idleMs, and not where anything came on it.
    void whatAsksGoesOnALineKept()
    {
        Qkvm at;
        const auto ask = [&at] {
            const auto came = std::make_shared<Came>();
            callOf(at.client, u"wall"_s, came);
            return cameWithin(came) && came->value_or("nothing came").empty();
        };
        QVERIFY(ask());
        QVERIFY(ask());
        QCOMPARE(at.server.lines, 1);
        QCOMPARE(at.server.asked.size(), 3);
        QVERIFY(core::testing::turnUntil([&] { return !at.server.lineOpen(1); }, core::ServerLines::idleMs + 3000));
        QVERIFY(ask());
        QCOMPARE(at.server.lines, 2);
        QCOMPARE(at.proofs(), 2);
        QVERIFY2(at.notHeld().isEmpty(), qPrintable(at.notHeld().join(u"; "_s)));
    }

    // At most six lines for what only asks, as with Qt; what sends something waits for none of them.
    void whatAsksHasSixLinesAtTheMostAndWhatSendsItsOwn()
    {
        Qkvm at;
        const auto held = std::make_shared<std::atomic<bool>>(true);
        at.answers = [held](const Asked& asked) {
            Answered said = asAQkvm(asked);
            if (asked.path.contains("/snapshot")) {
                said.held = held;
            }
            return said;
        };
        QList<std::shared_ptr<Came>> pictures;
        for (int number = 0; number < 10; ++number) {
            pictures.append(std::make_shared<Came>());
            callOf(at.client, u"picture"_s, pictures.constLast());
        }
        QTRY_COMPARE_WITH_TIMEOUT(at.asked().size(), core::ServerLines::mostAsking, 5000);
        const auto order = std::make_shared<Came>();
        callOf(at.client, u"order"_s, order);
        QVERIFY(cameWithin(order, 5000));
        QCOMPARE(at.asked().size(), core::ServerLines::mostAsking + 1);
        held->store(false);
        QVERIFY(core::testing::turnUntil(
            [&] { return std::ranges::all_of(pictures, [](const auto& one) { return one->has_value(); }); }, 10'000));
        QVERIFY(std::ranges::all_of(pictures, [](const auto& one) { return one->value().empty(); }));
        QCOMPARE(at.asked().size(), 11);
        // (The word asked before each picture, which names its machine, is not among the six.)
        QVERIFY2(at.notHeld().isEmpty(), qPrintable(at.notHeld().join(u"; "_s)));
    }

    // A question that only asks, whose line fell before a byte of its answer: once more, on a line asked anew. One that
    // sends something: never.
    void aQuestionWhoseLineFellGoesOnceMoreOnlyWhereItOnlyAsks_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<int>("times");
        QTest::newRow("the wall") << u"wall"_s << 2;
        QTest::newRow("a sign-in") << u"sign in"_s << 1;
        QTest::newRow("the wall's order, a PUT") << u"order"_s << 1;
        QTest::newRow("an action") << u"action"_s << 1;
        QTest::newRow("an upload") << u"upload"_s << 1;
    }
    void aQuestionWhoseLineFellGoesOnceMoreOnlyWhereItOnlyAsks()
    {
        QFETCH(const QString, kind);
        QFETCH(const int, times);
        Qkvm at;
        at.answers = [](const Asked& asked) {
            Answered said = asAQkvm(asked);
            said.hangUp = asked.path != "/healthz";
            return said;
        };
        const auto came = std::make_shared<Came>();
        callOf(at.client, kind, came);
        QVERIFY(cameWithin(came));
        QCOMPARE(came->value_or("nothing came"), std::string(core::ServerClient::unreachable));
        QTest::qWait(300);
        QCOMPARE(at.asked().size(), times);
        QVERIFY2(at.notHeld().isEmpty(), qPrintable(at.notHeld().join(u"; "_s)));
    }

    // The wall's order that left is waited for where contact is lost meanwhile, and its answer told: it is sent once
    // here, so nothing of it can follow a server that was replaced. (Qt sends a PUT again by itself, and one was given
    // up there, told as failed though the server may have saved it.)
    void anOrderThatLeftIsWaitedForWhereContactIsLostMeanwhile()
    {
        Qkvm at;
        const auto held = std::make_shared<std::atomic<bool>>(true);
        at.answers = [held](const Asked& asked) {
            if (asked.path == "/api/v1/status") {
                return Answered{502, "<html>Bad Gateway</html>", "text/html"};
            }
            Answered said = asAQkvm(asked);
            said.held = asked.method == "PUT" ? held : nullptr;
            return said;
        };
        const auto order = std::make_shared<Came>();
        callOf(at.client, u"order"_s, order);
        QVERIFY(core::testing::turnUntil([&] { return at.asked().size() == 1; }, 5000));
        const auto look = std::make_shared<Came>();
        callOf(at.client, u"status"_s, look);
        QVERIFY(cameWithin(look));
        QCOMPARE(look->value_or("nothing came"), std::string("refused"));
        QTest::qWait(300);
        QVERIFY(!order->has_value());
        held->store(false);
        QVERIFY(cameWithin(order));
        QCOMPARE(order->value_or("nothing came"), std::string());
        QCOMPARE(at.asked().size(), 2);
    }

    // A server, or a proxy before it, that ends each line with its answer: what it is asked still arrives, once, on a
    // line made anew to where that answer came from.
    void aServerThatEndsEveryLineIsStillAsked_data()
    {
        QTest::addColumn<bool>("silently");
        QTest::addColumn<QString>("kind");
        for (const char* kind : {"sign in", "wall", "action", "upload", "sign out"}) {
            QTest::addRow("%s, said so", kind) << false << QString::fromLatin1(kind);
            QTest::addRow("%s, without a word", kind) << true << QString::fromLatin1(kind);
        }
    }
    void aServerThatEndsEveryLineIsStillAsked()
    {
        QFETCH(const bool, silently);
        QFETCH(const QString, kind);
        Qkvm at;
        at.server.keepsLines = false;
        at.server.closesSilently = silently;
        const auto came = std::make_shared<Came>();
        const auto words = std::make_shared<std::string>();
        callOf(at.client, kind, came, words);
        QVERIFY(cameWithin(came));
        if (silently && m_lost.beginsAnew(core::ServerClient::unreachable, {came->value_or(""), *words},
                                          at.asked().size(), {.tls = false})) {
            aServerThatEndsEveryLineIsStillAsked();
            return;
        }
        QCOMPARE(came->value_or("nothing came"), std::string());
        QCOMPARE(at.asked().size(), 1);
        // (What only asks may meet the end of a proven line twice: once with its question out already, after which it
        // is asked once more on a line proven anew, and once before it went, after which it goes to the address of the
        // third proof. What sends goes out once at the most, so its line can only end before that.)
        const int most = kind == "wall"_L1 && silently ? 3 : 2;
        QVERIFY2(at.proofs() >= 1 && at.proofs() <= most,
                 qPrintable(u"proofs: %1, lines: %2"_s.arg(at.proofs()).arg(at.server.lines)));
        // (The line it went on carried nothing else, and nothing went on it but that.)
        QCOMPARE(at.on(at.asked().constFirst().line).size(), 1);
    }

    // Looked at again as it goes, whatever it waited for its line for: the session, the program's lock, the wall left.
    void whatChangedWhileALineWasAskedHoldsItBack_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QString>("meanwhile");
        QTest::addColumn<bool>("goes");
        QTest::addColumn<QByteArray>("words");
        const QByteArray signedOut("You were signed out before this was sent. Nothing was sent.");
        const QByteArray anotherNamed("Another qKVM was named before this was sent. Nothing was sent.");
        QTest::newRow("signed out") << u"order"_s << u"signed out"_s << false << signedOut;
        QTest::newRow("signed out, the wall asked") << u"wall"_s << u"signed out"_s << false << signedOut;
        QTest::newRow("locked") << u"action"_s << u"locked"_s << false << QByteArray();
        QTest::newRow("another session") << u"export"_s << u"another session"_s << false << QByteArray();
        QTest::newRow("another server named") << u"action"_s << u"another server"_s << false << anotherNamed;
        QTest::newRow("another server named, a sign-in in the browser begun")
            << u"browser sign-in"_s << u"another server"_s << false << anotherNamed;
        QTest::newRow("another server named, a sign-in in the browser asked of")
            << u"browser poll"_s << u"another server"_s << false << anotherNamed;
        QTest::newRow("another server named, a sign-out")
            << u"sign out"_s << u"another server"_s << true << QByteArray();
        QTest::newRow("nothing") << u"order"_s << u"nothing"_s << true << QByteArray();
    }
    void whatChangedWhileALineWasAskedHoldsItBack()
    {
        QFETCH(const QString, kind);
        QFETCH(const QString, meanwhile);
        QFETCH(const bool, goes);
        QFETCH(const QByteArray, words);
        Qkvm at;
        const auto held = std::make_shared<std::atomic<bool>>(true);
        at.answers = [held](const Asked& asked) {
            Answered said = asAQkvm(asked);
            if (asked.path == "/healthz") {
                // (The word an action waits for is said at once, and its line ended with that: the proof of the
                // action's own line is what is held.)
                said.keepsItsLine = !asked.headers.contains("x-qkvm");
                said.held = asked.headers.contains("x-qkvm") ? nullptr : held;
            }
            return said;
        };
        const NobodyThere elsewhere;
        const auto came = std::make_shared<Came>();
        const auto told = std::make_shared<std::string>();
        callOf(at.client, kind, came, told);
        QVERIFY(core::testing::turnUntil([&] { return at.proofs() == 1; }, 5000));
        if (meanwhile == "signed out"_L1) {
            at.client.letGoOfTheSession();
        } else if (meanwhile == "locked"_L1) {
            at.client.stopWhatWaitsToAct();
        } else if (meanwhile == "another session"_L1) {
            at.client.setSession(QByteArray(43, 'o'));
        } else if (meanwhile == "another server"_L1) {
            QVERIFY(at.client.setAddress(elsewhere.address()).ok());
        }
        held->store(false);
        QVERIFY(cameWithin(came));
        QTest::qWait(200);
        QCOMPARE(at.asked().size(), goes ? 1 : 0);
        QCOMPARE(came->value_or("nothing came").empty(), goes);
        if (!words.isEmpty()) { // (which of the two it was)
            QCOMPARE(QByteArray::fromStdString(*told), words);
        }
    }

    // ...and the machine at the tile: the wall says another is there while the action's line is being asked.
    void whatIsForAMachineThatIsElsewhereByThenIsHeldBack()
    {
        Qkvm at;
        const auto held = std::make_shared<std::atomic<bool>>(true);
        bool another = false;
        at.answers = [&, held](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                return Answered{200, wallOf(another ? QByteArray(32, 'e') : QByteArray(aMark))};
            }
            Answered said = asAQkvm(asked);
            if (asked.path == "/healthz") {
                // (As above. The first proof is the wall's own line's.)
                said.keepsItsLine = !asked.headers.contains("x-qkvm");
                said.held = asked.headers.contains("x-qkvm") || at.proofs() < 2 ? nullptr : held;
            }
            return said;
        };
        const auto wall = [&at] {
            const auto came = std::make_shared<Came>();
            callOf(at.client, u"wall"_s, came);
            return cameWithin(came) && came->value_or("nothing came").empty();
        };
        QVERIFY(wall());
        const auto came = std::make_shared<Came>();
        callOf(at.client, u"action"_s, came);
        QVERIFY(core::testing::turnUntil([&] { return at.proofs() == 2; }, 5000));
        another = true;
        QVERIFY(wall());
        held->store(false);
        QVERIFY(cameWithin(came));
        QCOMPARE(came->value_or("nothing came"), std::string(core::notWhereItWas));
        QCOMPARE(at.asked().size(), 2);
    }

    // A line ends off the interface thread, as one of Qt's over HTTPS does (test_core_server_client's
    // aLineMadeForOneQuestionEndsOffTheInterfaceThread): where Windows holds the line's own thread just then, nothing
    // here waits for it, neither behind an answer nor as the client ends.
    void aLineEndsOffTheInterfaceThread_data()
    {
        QTest::addColumn<bool>("answered");
        QTest::newRow("made for one question, behind its answer") << true;
        QTest::newRow("a question still out, as the client ends") << false;
    }
    void aLineEndsOffTheInterfaceThread()
    {
        QFETCH(const bool, answered);
        QVERIFY(core::testing::turnUntil([] { return core::lines::running() == 0; }, 10'000));
        Qkvm at;
        at.answers = [answered](const Asked& asked) {
            Answered said = asAQkvm(asked);
            said.never = !answered && asked.path != "/healthz";
            return said;
        };
        auto client = std::make_unique<core::ServerClient>();
        QVERIFY(client->setAddress(at.server.address()).ok());
        client->setSession(theSession());
        // (The thread of each line there is, held as Windows holds it: let go of as the case ends, 5 s at the most.)
        const auto letGo = std::make_shared<std::atomic<bool>>(false);
        const auto always = qScopeGuard([letGo] { letGo->store(true); });
        const auto holdThem = [letGo] {
            return core::lines::askEach([letGo] {
                for (int turn = 0; turn < 500 && !letGo->load(); ++turn) {
                    QThread::msleep(10);
                }
            });
        };
        int held = 0;
        std::optional<bool> told;
        client->arrange({}, [&](const base::Result<QStringList>& order) {
            told = order.ok();
            held = holdThem();
        });
        if (answered) {
            QVERIFY(core::testing::turnUntil([&] { return told.has_value(); }, 5000));
            QVERIFY(told.value_or(false));
        } else {
            QVERIFY(core::testing::turnUntil([&] { return at.asked().size() == 1; }, 5000));
            held = holdThem();
        }
        QCOMPARE(held, 1);
        QElapsedTimer clock;
        clock.start();
        if (!answered) {
            client.reset();
        }
        qint64 longest = clock.elapsed();
        for (qint64 last = clock.elapsed(); last < 1500;) {
            QTest::qWait(10);
            longest = std::max(longest, clock.elapsed() - last);
            last = clock.elapsed();
        }
        QVERIFY2(longest < 1000, qPrintable(u"The interface thread was held still for %1 ms."_s.arg(longest)));
        // (It was held all through, so its end was waited for by nobody. Then it goes, and its line with it.)
        QCOMPARE(core::lines::running(), 1);
        letGo->store(true);
        QVERIFY(core::testing::turnUntil([] { return core::lines::running() == 0; }, 5000));
        const int line = at.asked().constFirst().line;
        QVERIFY(core::testing::turnUntil([&] { return !at.server.lineOpen(line); }, 5000));
    }

    // A client that goes, wherever its questions are: none is told, and nothing of it is left on a line.
    void aClientThatGoesTakesItsLinesWithIt_data()
    {
        QTest::addColumn<bool>("fromInside");
        QTest::newRow("from outside") << false;
        QTest::newRow("from inside an answer") << true;
    }
    void aClientThatGoesTakesItsLinesWithIt()
    {
        QFETCH(const bool, fromInside);
        Qkvm at;
        const auto held = std::make_shared<std::atomic<bool>>(true);
        at.answers = [held](const Asked& asked) {
            Answered said = asAQkvm(asked);
            if (asked.path.contains("/wall")) {
                said.held = held;
            }
            return said;
        };
        auto client = std::make_unique<core::ServerClient>();
        QVERIFY(client->setAddress(at.server.address()).ok());
        client->setSession(theSession());
        int told = 0;
        client->askWall([&told](const base::Result<core::Wall>&) { ++told; });
        bool gone = false;
        if (fromInside) {
            client->askStatus([&](const base::Result<QHash<QString, core::Status>>&) {
                client.reset();
                gone = true;
            });
        } else {
            QVERIFY(core::testing::turnUntil([&] { return at.asked().size() == 1; }, 5000));
            client.reset();
            gone = true;
        }
        QVERIFY(core::testing::turnUntil([&] { return gone; }, 5000));
        QVERIFY(core::testing::turnUntil(
            [&] {
                for (int line = 1; line <= at.server.lines; ++line) {
                    if (at.server.lineOpen(line)) {
                        return false;
                    }
                }
                return true;
            },
            5000));
        held->store(false);
        QTest::qWait(100);
        QCOMPARE(told, 0);
    }
};

QTEST_GUILESS_MAIN(TestServerHold)
#include "test_server_hold.moc"
