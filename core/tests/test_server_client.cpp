#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <QBuffer>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSet>
#include <QSignalSpy>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslServer>
#include <QSslSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThread>

#include <qkvm/core/device_line.h>
#include <qkvm/core/server_client.h>

#include "heard_of_threads.h"
#include "held_at.h"
#include "line_ends.h"
#include "signer_far_away.h"
#include "slow_way.h"
#include "stand_in.h"
#include "turns_of_this_thread.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::HeardOfThreads;
using core::testing::SlowWay;
using core::testing::StandIn;

namespace {

// While one of these is there, the program's lines trust what these makers of certificates signed,
// as they trust what the makers that Windows knows signed.
class VouchedFor {
public:
    explicit VouchedFor(const QString& makersFile) : m_before(QSslConfiguration::defaultConfiguration())
    {
        QSslConfiguration with = m_before;
        with.addCaCertificates(QSslCertificate::fromPath(makersFile, QSsl::Pem));
        QSslConfiguration::setDefaultConfiguration(with);
    }
    ~VouchedFor() { QSslConfiguration::setDefaultConfiguration(m_before); }
    VouchedFor(const VouchedFor&) = delete;
    VouchedFor& operator=(const VouchedFor&) = delete;
    VouchedFor(VouchedFor&&) = delete;
    VouchedFor& operator=(VouchedFor&&) = delete;

private:
    QSslConfiguration m_before;
};

// A server that answers the question that begins `asking` (the wall's) with no length, and then `bytes` of it as fast
// as the line takes them, in a thread of its own: the test's thread is then the only thing that is slow. It says
// nothing of its answer, once asked, until it is let go of (letGo), unless it is made `answeringAtOnce`. Anything else
// it is asked, it has none of but its word of what it is (a qKVM 0.4.0). It counts what it has handed to Windows to
// send. Over TLS where it is given a certificate to show.
class Gusher : public QThread {
public:
    explicit Gusher(qint64 bytes, QByteArray asking = "GET /api/v1/wall "_ba, bool answeringAtOnce = false,
                    std::optional<core::testing::Tls> tls = {})
        : m_bytes(bytes), m_asking(std::move(asking)), m_tls(std::move(tls)), m_held(!answeringAtOnce)
    {
        start();
        m_listening.acquire();
    }
    ~Gusher() override
    {
        requestInterruption();
        wait();
    }
    Gusher(const Gusher&) = delete;
    Gusher& operator=(const Gusher&) = delete;
    Gusher(Gusher&&) = delete;
    Gusher& operator=(Gusher&&) = delete;

    QString address() const
    {
        return u"%1://127.0.0.1:%2"_s.arg(m_tls ? u"https"_s : u"http"_s, QString::number(m_port.load()));
    }
    quint16 port() const { return m_port.load(); }
    // The port of whoever asked it, at the other end of its line (0 until it asked).
    quint16 askedFrom() const { return m_askedFrom.load(); }
    qint64 sent() const { return m_sent.load(); }
    void letGo() { m_held.store(false); }
    static QByteArray head()
    {
        return "HTTP/1.1 200 X\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n"_ba;
    }

protected:
    void run() override
    {
        Door server(m_tls);
        server.listen(QHostAddress::LocalHost, 0);
        m_port.store(server.serverPort());
        m_listening.release();
        const QByteArray piece(qsizetype{256} * 1024, ' ');
        while (!isInterruptionRequested()) {
            if (!server.waitForNewConnection(50)) {
                continue;
            }
            QTcpSocket* line = server.nextPendingConnection();
            if (auto* const secure = qobject_cast<QSslSocket*>(line);
                secure != nullptr && !secure->waitForEncrypted(5000)) {
                continue;
            }
            // (Over TLS the question may have come with the last of the greeting: read already, and no news to wait
            // for.)
            QByteArray asked = line->readAll();
            while (!asked.contains("\r\n\r\n") && line->waitForReadyRead(2000)) {
                asked += line->readAll();
            }
            if (!asked.startsWith(m_asking)) {
                // (What it is, where it gushes at something else: a qKVM 0.4.0, to which what acts on a machine goes.)
                const QByteArray itself = core::testing::aQkvm040;
                pushed(line, asked.startsWith("GET /healthz ")
                                 ? "HTTP/1.1 200 X\r\nContent-Type: application/json\r\nConnection: close\r\n"
                                   "Content-Length: " +
                                       QByteArray::number(itself.size()) + "\r\n\r\n" + itself
                                 : "HTTP/1.1 404 X\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"_ba);
                line->disconnectFromHost();
                if (line->state() != QAbstractSocket::UnconnectedState) {
                    line->waitForDisconnected(1000); // (over TLS its goodbye is still to go)
                }
                continue;
            }
            m_askedFrom.store(line->peerPort());
            while (m_held.load() && !isInterruptionRequested()) {
                QThread::msleep(1);
            }
            pushed(line, head());
            while (m_sent.load() < m_bytes && pushed(line, piece)) {
                m_sent.fetch_add(piece.size());
            }
            // The line is held until the test is over, or whoever asked has gone.
            while (!isInterruptionRequested() && line->state() == QAbstractSocket::ConnectedState) {
                line->waitForReadyRead(50);
            }
        }
    }

private:
    // Lets lines in, each over TLS where there is a certificate to show. (QSslServer hands a line over only once TLS is
    // agreed on, which takes a loop that turns: here none does.)
    class Door : public QTcpServer {
    public:
        explicit Door(const std::optional<core::testing::Tls>& tls)
        {
            if (!tls) {
                return;
            }
            m_configuration = QSslConfiguration::defaultConfiguration();
            m_configuration->setLocalCertificateChain(QSslCertificate::fromPath(tls->certificateFile, QSsl::Pem));
            QFile key(tls->keyFile);
            if (key.open(QIODevice::ReadOnly)) {
                m_configuration->setPrivateKey(QSslKey(key.readAll(), QSsl::Rsa, QSsl::Pem));
            }
        }

    protected:
        void incomingConnection(qintptr socket) override
        {
            if (!m_configuration) {
                QTcpServer::incomingConnection(socket);
                return;
            }
            auto* const line = new QSslSocket(this); // NOLINT(cppcoreguidelines-owning-memory): this server's child
            line->setSslConfiguration(*m_configuration);
            if (line->setSocketDescriptor(socket)) {
                line->startServerEncryption();
                addPendingConnection(line);
            }
        }

    private:
        std::optional<QSslConfiguration> m_configuration;
    };

    // Hands the bytes to Windows, waiting for as long as its line takes none; false: the line is gone, or the test is
    // over.
    bool pushed(QTcpSocket* line, const QByteArray& bytes) const
    {
        line->write(bytes);
        const auto* const secure = qobject_cast<const QSslSocket*>(line);
        while (line->bytesToWrite() > 0 || (secure != nullptr && secure->encryptedBytesToWrite() > 0)) {
            if (isInterruptionRequested() || line->state() != QAbstractSocket::ConnectedState) {
                return false;
            }
            line->waitForBytesWritten(50);
        }
        return true;
    }

    qint64 m_bytes;
    QByteArray m_asking;
    std::optional<core::testing::Tls> m_tls;
    std::atomic<bool> m_held;
    QSemaphore m_listening;
    std::atomic<quint16> m_port{0};
    std::atomic<quint16> m_askedFrom{0};
    std::atomic<qint64> m_sent{0};
};

// How each question of the busy case begins on its line (anAnswerIsNotTakenInBeyondItsLimitWhileThisThreadIsBusy).
QByteArray busyAsking(int question)
{
    switch (question) {
    case 0:
        return "GET /api/v1/wall "_ba;
    case 1:
        return "GET /healthz "_ba;
    case 2:
        return "GET /api/v1/devices/nas/snapshot?"_ba;
    case 3:
        return "POST /api/v1/login "_ba;
    case 4:
        return "POST /api/v1/devices/nas/actions "_ba;
    case 5:
        return "POST /api/v1/devices/nas/live "_ba;
    case 6:
        return "POST /api/v1/devices/nas/media/delete "_ba;
    case 7:
        return "POST /api/v1/devices/nas/media/upload?"_ba;
    default:
        return "PUT /api/v1/wall/order "_ba;
    }
}

} // namespace

// The calls to a server, against a stand-in that answers what each test tells it to.
class TestServerClient : public QObject {
    Q_OBJECT

private:
    static constexpr const char* signedInAs =
        R"({"ok": true, "user": {"id": "u1", "name": "anna", "role": "admin", "token": false}})";

    static Answered emptyWall(const Asked& /*asked*/) { return {200, R"({"interval": 1, "devices": []})"}; }

    // One of the two certificates tools/make_testdata.ps1 makes, with its key.
    static core::testing::Tls tls(const char* name)
    {
        const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
        return {folder + QLatin1StringView(name) + u".crt"_s, folder + QLatin1StringView(name) + u".key"_s};
    }

    static QByteArray sha256Of(const char* name)
    {
        return StandIn::certificateIn(tls(name).certificateFile).digest(QCryptographicHash::Sha256);
    }

    // Asks, lets the program's loop run until the answer is there, and gives it. A call that is never
    // answered gives an error of its own.
    template <typename Answer>
    static base::Result<Answer> answerTo(const std::function<void(std::function<void(base::Result<Answer>)>)>& ask)
    {
        QList<base::Result<Answer>> answers;
        ask([&](base::Result<Answer> answer) { answers.append(std::move(answer)); });
        if (!QTest::qWaitFor([&] { return !answers.isEmpty(); }, 20000)) {
            return base::Error{"never", "The call was never answered."};
        }
        return answers.takeFirst();
    }

    // Whether a look out on the client's own lines, which were ended under it (another qKVM named, another
    // certificate), was told so as it was while Qt's clearConnectionCache ended them
    // (aQuestionOutWhenAnotherServerIsNamedIsToldOnce): once, as a server that could not be reached; or, where
    // `orRefused` (another certificate), as refused under the new rule, which Qt's end of the lines told now and then
    // (3 of 8, 2026-11-11: Qt sent it again on a line it made anew, and the certificate was looked at there). Empty
    // where it was; else what it was told.
    static QString toldTheirLinesEnded(const QList<base::Result<core::Wall>>& told, bool orRefused = false)
    {
        QStringList said;
        for (const base::Result<core::Wall>& one : told) {
            said.append(one ? u"a wall"_s : QString::fromStdString(one.error().code + " / " + one.error().message));
        }
        const bool once = told.size() == 1 && !told.constFirst().ok();
        const bool canceled = once && told.constFirst().error().code == core::ServerClient::unreachable &&
                              told.constFirst().error().message == "qKVM could not be reached: Operation canceled";
        const bool refused =
            once && orRefused && told.constFirst().error().code == core::ServerClient::certificateChanged;
        return canceled || refused ? QString() : u"Told %1 times: [%2]"_s.arg(told.size()).arg(said.join(u"; "_s));
    }

    // What a QKVM says of itself; and a picture, as far as it has to be one here: how a JPEG begins.
    static constexpr const char* aQkvm = R"({"status": "ok", "version": "0.1.0", "api": ["v1"]})";
    static QByteArray aJpeg() { return QByteArray::fromHex("ffd8ffe000104a464946") + QByteArray(2000, 'x'); }

    // (0.4.0) What acts on a machine goes only to a server that says it is 0.4.0 or later, and only where it names its
    // machine (ServerClient, olderServer; the outside security review of 0.3.0, 8-F2). So a case's action names the
    // machine at its tile, as the wall of a qKVM 0.4.0 names it, and its server says it is one (StandIn::saysItIs,
    // aQkvm040), where the case is of something else.
    static QString itsMark() { return QString::fromLatin1(core::testing::aTarget); }
    static core::Action atItsTile(core::Action action)
    {
        action.target = itsMark();
        return action;
    }

private slots:
    // M-D3: the server client goes straight to the server, as the live line does: no proxy the
    // application names, none Windows names (WPAD, PAC, the system's own), and so no proxy that
    // could ask Windows to sign on. 0.0.0.0 is an address Qt would send through a proxy (127.0.0.1
    // it never does); each control shows that it would, here. (Before: every call went to the proxy.)
    void serverCallsNeverGoThroughAProxy()
    {
        const auto before = QNetworkProxy::applicationProxy();
        const auto restore = qScopeGuard([&] {
            QNetworkProxyFactory::setApplicationProxyFactory(nullptr);
            QNetworkProxy::setApplicationProxy(before);
        });
        int proxyCalls = 0;
        StandIn proxy([&](const Asked&) {
            ++proxyCalls;
            return Answered{502, {}, "text/plain"};
        });
        const QNetworkProxy throughIt(QNetworkProxy::HttpProxy, u"127.0.0.1"_s, proxy.serverPort());
        const core::testing::NobodyThere nobody;
        const QString address = u"http://0.0.0.0:%1"_s.arg(nobody.port());
        const auto everyCall = [&] {
            core::ServerClient client;
            QVERIFY(client.setAddress(address).ok());
            client.setSession("synthetic-session-for-the-proxy-test");
            int answered = 0;
            client.askHealth([&](const auto&) { ++answered; });
            client.askSession([&](const auto&) { ++answered; });
            client.signIn(u"name"_s, u"synthetic password"_s, {}, false, [&](const auto&) { ++answered; });
            client.askWall([&](const auto&) { ++answered; });
            client.askStatus([&](const auto&) { ++answered; });
            client.askLive(u"a"_s, {}, [&](const auto&) { ++answered; });
            client.exportWall(u"synthetic password"_s, {}, {u"devices"_s}, [&](const auto&) { ++answered; });
            client.readFile("{}", {}, [&](const auto&) { ++answered; });
            client.takeFile("{}", {}, {u"devices"_s}, [&](const auto&) { ++answered; });
            QTRY_COMPARE_WITH_TIMEOUT(answered, 9, 30000);
        };
        const auto plainCall = [&] {
            QNetworkAccessManager plain;
            std::unique_ptr<QNetworkReply> reply(plain.get(QNetworkRequest(QUrl(address + u"/healthz"_s))));
            QTRY_VERIFY_WITH_TIMEOUT(reply->isFinished(), 10000);
        };
        // A proxy the application names.
        QNetworkProxy::setApplicationProxy(throughIt);
        plainCall();
        QVERIFY2(proxyCalls > 0, "control: Qt sends 0.0.0.0 through the application's proxy");
        proxyCalls = 0;
        everyCall();
        QCOMPARE(proxyCalls, 0);
        // A proxy that is asked for each address, as Windows' own (WPAD, PAC) is.
        class Counting final : public QNetworkProxyFactory {
        public:
            explicit Counting(const QNetworkProxy& proxy) : m_proxy(proxy) {}
            QList<QNetworkProxy> queryProxy(const QNetworkProxyQuery&) override
            {
                ++asked;
                return {m_proxy};
            }
            int asked = 0;

        private:
            QNetworkProxy m_proxy;
        };
        auto made = std::make_unique<Counting>(throughIt);
        Counting* factory = made.get();
        QNetworkProxyFactory::setApplicationProxyFactory(made.release()); // Qt takes it, and the guard above frees it
        plainCall();
        QVERIFY2(factory->asked > 0 && proxyCalls > 0, "control: Qt asks the factory, and goes its way");
        factory->asked = 0;
        proxyCalls = 0;
        everyCall();
        QCOMPARE(factory->asked, 0);
        QCOMPARE(proxyCalls, 0);
    }
    void serverPathPrefixesAreRefusedBeforeAnyRequest()
    {
        StandIn server(emptyWall);
        for (const auto& suffix : {u"/qkvm/"_s, u"/a%2Fb"_s, u"/./"_s}) {
            core::ServerClient client;
            QVERIFY(!client.setAddress(server.address() + suffix));
            QVERIFY(client.address().isEmpty());
        }
        QCOMPARE(server.asked.size(), 0);
    }

    void anAddressIsTakenAsTyped_data()
    {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("is");
        QTest::newRow("a name and a port") << u"qkvm.lan:8787"_s << u"http://qkvm.lan:8787/"_s;
        QTest::newRow("numbers") << u" 192.168.1.10:8787 "_s << u"http://192.168.1.10:8787/"_s;
        QTest::newRow("with https") << u"https://qkvm.example"_s << u"https://qkvm.example/"_s;
        QTest::newRow("with a root fragment") << u"http://qkvm.lan:8787/?x=1#top"_s << u"http://qkvm.lan:8787/"_s;
    }

    void anAddressIsTakenAsTyped()
    {
        QFETCH(QString, typed);
        QFETCH(QString, is);
        core::ServerClient client;
        QVERIFY(client.setAddress(typed).ok());
        QCOMPARE(client.address().toString(), is);
    }

    void whatWasTypedWithHttpsStaysEncrypted()
    {
        core::ServerClient client;
        QVERIFY(client.setAddress(u"https://qkvm.example"_s).ok());
        QVERIFY(client.isEncrypted());
        QVERIFY(client.setAddress(u"qkvm.example"_s).ok());
        QVERIFY(!client.isEncrypted());
    }

    void whatIsNoAddressOfAServerIsRefused_data()
    {
        QTest::addColumn<QString>("typed");
        QTest::newRow("nothing") << QString();
        QTest::newRow("spaces") << u"   "_s;
        QTest::newRow("a file") << u"file:///C:/Windows/win.ini"_s;
        QTest::newRow("another kind of server") << u"ftp://qkvm.lan"_s;
        QTest::newRow("a password in it") << u"http://admin:secret@qkvm.lan:8787"_s;
        QTest::newRow("no host") << u"http://"_s;
    }

    void whatIsNoAddressOfAServerIsRefused()
    {
        QFETCH(QString, typed);
        core::ServerClient client;
        const base::Result<void> set = client.setAddress(typed);
        QVERIFY(!set.ok());
        QCOMPARE(set.error().code, std::string("invalid"));
    }

    void whatAQkvmSaysOfItselfIsAskedWithoutTheSession()
    {
        // As a QKVM answers; and with it, what no QKVM sends: a session nobody asked for.
        StandIn server([](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{
                    200,
                    R"({"status": "ok", "version": "0.1.0", "api": ["v1"], "page": "3f2a9c", "locked": true})",
                    "application/json",
                    {"Set-Cookie: qkvm_session=handed-in-unasked; Path=/; HttpOnly"}};
            }
            return emptyWall(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        // Somebody stayed signed in to the server that was here last. Who answers now is not known
        // yet: the session does not go with this question.
        client.setSession("kept-one");
        const base::Result<core::Health> health =
            answerTo<core::Health>([&](const auto& done) { client.askHealth(done); });
        QVERIFY2(health.ok(), health.ok() ? "" : health.error().message.c_str());
        QCOMPARE(health.value().version, u"0.1.0"_s);
        QCOMPARE(health.value().apis, QStringList{u"v1"_s});
        QVERIFY(health.value().locked);
        QCOMPARE(server.asked.size(), 1);
        QCOMPARE(server.asked[0].method, QByteArray("GET"));
        QCOMPARE(server.asked[0].path, QByteArray("/healthz"));
        QVERIFY(!server.asked[0].headers.contains("cookie"));
        QVERIFY(!server.asked[0].headers.contains("authorization"));
        // The session is the one it was, whatever came with the answer, and goes with what is
        // asked next.
        QCOMPARE(client.session(), QByteArray("kept-one"));
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
        QCOMPARE(server.asked[1].headers.value("cookie"), QByteArray("qkvm_session=kept-one"));
    }

    void whatAnswersAndIsNoQkvmIsSaidInOneWay_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QByteArray>("header");
        QTest::addColumn<bool>("withoutALength");
        const QByteArray none;
        QTest::newRow("a page") << 200 << "<html>A router</html>"_ba << none << false;
        QTest::newRow("nothing at that place") << 404 << "<html>Not Found</html>"_ba << none << false;
        QTest::newRow("a refusal in a qKVM's own shape")
            << 404 << R"({"code": "not_found", "message": "As some server says"})"_ba << none << false;
        QTest::newRow("something that wants a sign-in first")
            << 401 << R"({"code": "unauthorized", "message": "Sign in first"})"_ba << none << false;
        QTest::newRow("a refusal written as this program writes its own findings")
            << 400 << R"({"code": "desktop:unreachable", "message": "As some server says"})"_ba << none << false;
        QTest::newRow("something that sends elsewhere")
            << 302 << QByteArray() << "Location: http://127.0.0.1:1/healthz"_ba << false;
        QTest::newRow("something that fell over") << 500 << "Internal Server Error"_ba << none << false;
        QTest::newRow("a qKVM from before its API had versions")
            << 200 << R"({"status": "ok", "version": "0.0.9", "locked": false})"_ba << none << false;
        QTest::newRow("something that is not ok")
            << 200 << R"({"status": "starting", "api": ["v1"]})"_ba << none << false;
        const QByteArray large = R"({"status": "ok", "api": ["v1"]})"_ba + QByteArray(core::largestHealthBytes, ' ');
        QTest::newRow("more than a qKVM says of itself") << 200 << large << none << false;
        QTest::newRow("more than that, without saying how much") << 200 << large + large << none << true;
    }

    void whatAnswersAndIsNoQkvmIsSaidInOneWay()
    {
        QFETCH(const int, status);
        QFETCH(const QByteArray, body);
        QFETCH(const QByteArray, header);
        QFETCH(const bool, withoutALength);
        StandIn server([&](const Asked&) {
            Answered answer{status, body, "application/json", header.isEmpty() ? QList<QByteArray>() : QList{header}};
            answer.streams = withoutALength;
            return answer;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("kept-one");
        const base::Result<core::Health> health =
            answerTo<core::Health>([&](const auto& done) { client.askHealth(done); });
        QVERIFY(!health.ok());
        // One word and one sentence for all of them, and none of what the other end said.
        QCOMPARE(health.error().code, std::string("bad_answer"));
        QCOMPARE(health.error().message, std::string("The server answered in a way this program does not understand."));
        // Asked once, followed nowhere, and nobody is signed out by it.
        QTest::qWait(200);
        QCOMPARE(server.asked.size(), 1);
        QVERIFY(!server.asked[0].headers.contains("cookie"));
        QCOMPARE(client.session(), QByteArray("kept-one"));
    }

    void aQkvmThatSpeaksOtherVersionsIsSaidWithTheOnesItSpeaks_data()
    {
        QTest::addColumn<QByteArray>("listed");
        QTest::addColumn<QString>("sentence");
        const QString ending = u", and this program speaks v1. One of the two has to be updated."_s;
        QTest::newRow("another one") << R"(["v2"])"_ba << u"This qKVM speaks v2 of its API"_s + ending;
        QTest::newRow("two others") << R"(["v2", "v3"])"_ba << u"This qKVM speaks v2 and v3 of its API"_s + ending;
        QTest::newRow("several others") << R"(["v2", "v3", "v10"])"_ba
                                        << u"This qKVM speaks v2, v3 and v10 of its API"_s + ending;
        QTest::newRow("none") << "[]"_ba << u"This qKVM names no version of its API"_s + ending;
        // What is not written as a version is not said after it, and is not taken for v1.
        QTest::newRow("none that can be read")
            << R"(["V1", 1, "v1.0", " v1", "<b>v1</b>"])"_ba << u"This qKVM names no version of its API"_s + ending;
    }

    void aQkvmThatSpeaksOtherVersionsIsSaidWithTheOnesItSpeaks()
    {
        QFETCH(const QByteArray, listed);
        QFETCH(const QString, sentence);
        StandIn server([&](const Asked&) {
            return Answered{200, R"({"status": "ok", "version": "3.0.0", "api": )" + listed + "}"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Health> health =
            answerTo<core::Health>([&](const auto& done) { client.askHealth(done); });
        QVERIFY(!health.ok());
        QCOMPARE(health.error().code, std::string(core::ServerClient::otherVersion));
        QCOMPARE(QString::fromStdString(health.error().message), sentence);
        // It answered, and nothing was asked of a machine: no "maybe it was done".
        QVERIFY(!client.mayHaveBeenDone(u"any"_s, health.error()));
    }

    void whatAServerSaysOfItselfIsNotAskedBeforeItsCertificateWasLookedAt()
    {
        StandIn server(
            [](const Asked&) { return Answered{200, R"({"status": "ok", "version": "0.1.0", "api": ["v1"]})"}; },
            tls("first"));
        QVERIFY(server.isListening());
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Health> unknown =
            answerTo<core::Health>([&](const auto& done) { client.askHealth(done); });
        QVERIFY(!unknown.ok());
        QCOMPARE(unknown.error().code, std::string(core::ServerClient::certificateUnknown));
        QCOMPARE(client.shownCertificate(), sha256Of("first"));
        QVERIFY(!client.shownChainNotSent()); // (one of its own making: no chain to send)
        QCOMPARE(unknown.error().message, std::string("This qKVM shows a certificate that Windows does not know."));
        QCOMPARE(server.asked.size(), 0);

        // Known by the certificate it shows: asked, and answered.
        client.setKnownCertificate(sha256Of("first"));
        const base::Result<core::Health> health =
            answerTo<core::Health>([&](const auto& done) { client.askHealth(done); });
        QVERIFY2(health.ok(), health.ok() ? "" : health.error().message.c_str());
        QCOMPARE(server.asked.size(), 1);

        // Known by another: not asked.
        client.setKnownCertificate(sha256Of("second"));
        const base::Result<core::Health> changed =
            answerTo<core::Health>([&](const auto& done) { client.askHealth(done); });
        QVERIFY(!changed.ok());
        QCOMPARE(changed.error().code, std::string(core::ServerClient::certificateChanged));
        QCOMPARE(server.asked.size(), 1);
    }

    void aServerHasNothingFetchedForTheCertificateItShows()
    {
        // (The second security review of 0.3.0, 2-C1.) A qKVM server whose certificate's signer is not sent and is
        // named at an http and an ldap place (signer_far_away.h: Fetches). Windows fetched it from inside the program
        // and signed on at an http place that asked who fetches. Nothing of this program's reaches either place now:
        // the program's fetcher is asked, and refuses (certificate_fetches.h). Known by Windows' word, the server is
        // not asked, and the person is told what to do (certificateUnknown, so the certificate can be trusted, with
        // chainNotSentSentence); known by its certificate, it is asked and answers.
        const auto& fetches = core::testing::fetchesOfTheClient;
        const core::testing::SignerFarAway far(fetches);
        QVERIFY2(far.isListening(), qPrintable(far.said()));
        StandIn server(
            [](const Asked&) { return Answered{200, R"({"status": "ok", "version": "0.1.0", "api": ["v1"]})"}; },
            tls(fetches.name));
        QVERIFY(server.isListening());
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Health> unknown =
            answerTo<core::Health>([&](const auto& done) { client.askHealth(done); });
        QVERIFY(!unknown.ok());
        QCOMPARE(unknown.error().code, std::string(core::ServerClient::certificateUnknown));
        QCOMPARE(unknown.error().message, std::string(core::ServerClient::chainNotSentSentence));
        QVERIFY(client.shownChainNotSent());
        QCOMPARE(client.shownCertificate(), sha256Of(fetches.name));
        QCOMPARE(server.asked.size(), 0);
        client.setKnownCertificate(sha256Of(fetches.name));
        const base::Result<core::Health> health =
            answerTo<core::Health>([&](const auto& done) { client.askHealth(done); });
        QVERIFY2(health.ok(), health.ok() ? "" : health.error().message.c_str());
        QCOMPARE(server.asked.size(), 1);
        QTest::qWait(500);
        qInfo("%s", qPrintable(far.said()));
        QVERIFY2(far.reached() == 0, qPrintable(far.said()));
        QVERIFY2(far.asked() > 0, qPrintable(far.said())); // (Windows asked the program's fetcher, which refused)
    }

    void aServerThatIsNotThereOrSaysNothingIsNotSaidToBeNoQkvm()
    {
        // A port nothing listens on.
        const core::testing::NobodyThere nobody;
        core::ServerClient client;
        QVERIFY(client.setAddress(nobody.address()).ok());
        const base::Result<core::Health> none =
            answerTo<core::Health>([&](const auto& done) { client.askHealth(done); });
        QVERIFY(!none.ok());
        QCOMPARE(none.error().code, std::string(core::ServerClient::unreachable));

        // One that takes the question and never answers: given up on after ten seconds, as every
        // ordinary question is.
        StandIn silent([](const Asked&) {
            Answered nothing;
            nothing.never = true;
            return nothing;
        });
        QVERIFY(client.setAddress(silent.address()).ok());
        const base::Result<core::Health> late =
            answerTo<core::Health>([&](const auto& done) { client.askHealth(done); });
        QVERIFY(!late.ok());
        QCOMPARE(late.error().code, std::string(core::ServerClient::unreachable));
        QCOMPARE(silent.asked.size(), 1);
    }

    void theSessionIsAsked()
    {
        StandIn server([](const Asked&) {
            return Answered{200, R"({"initialized": true, "authenticated": false, "user": null, "ask_name": true})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Session> answer =
            answerTo<core::Session>([&](const auto& done) { client.askSession(done); });
        QVERIFY(answer.ok());
        QVERIFY(answer.value().asksName);
        QCOMPARE(server.asked.size(), 1);
        QCOMPARE(server.asked[0].method, QByteArray("GET"));
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/session"));
    }

    void aSignInSendsWhatWasTypedAndKeepsTheSession()
    {
        StandIn server([](const Asked& asked) {
            if (asked.path == "/api/v1/login") {
                return Answered{
                    200, signedInAs, "application/json", {"Set-Cookie: qkvm_session=abc123; Path=/; HttpOnly"}};
            }
            return Answered{200, R"({"interval": 1, "devices": []})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());

        const base::Result<core::Account> account = answerTo<core::Account>(
            [&](const auto& done) { client.signIn(u"anna"_s, u"correct horse"_s, u"123456"_s, true, done); });
        QVERIFY(account.ok());
        QCOMPARE(account.value().name, u"anna"_s);
        QCOMPARE(account.value().role, u"admin"_s);

        const Asked& login = server.asked[0];
        QCOMPARE(login.method, QByteArray("POST"));
        // The server's guard against other sites' pages.
        QCOMPARE(login.headers.value("x-qkvm"), QByteArray("1"));
        const QJsonObject sent = QJsonDocument::fromJson(login.body).object();
        QCOMPARE(sent["name"_L1].toString(), u"anna"_s);
        QCOMPARE(sent["password"_L1].toString(), u"correct horse"_s);
        QCOMPARE(sent["code"_L1].toString(), u"123456"_s);
        QCOMPARE(sent["remember"_L1].toBool(), true);

        // The next call carries the session the sign-in was given.
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(wall.ok());
        QCOMPARE(server.asked[1].headers.value("cookie"), QByteArray("qkvm_session=abc123"));
    }

    void aSessionIsNotCarriedToAnotherServer()
    {
        const auto signsIn = [](const Asked& asked) {
            if (asked.path == "/api/v1/login") {
                return Answered{
                    200, signedInAs, "application/json", {"Set-Cookie: qkvm_session=abc123; Path=/; HttpOnly"}};
            }
            return Answered{200, R"({"interval": 1, "devices": []})"};
        };
        StandIn first(signsIn);
        // On the same computer, at another port: to a cookie by itself that is the same place.
        StandIn second(signsIn);
        core::ServerClient client;
        QVERIFY(client.setAddress(first.address()).ok());
        QCOMPARE(client.session(), QByteArray());
        const base::Result<core::Account> account = answerTo<core::Account>(
            [&](const auto& done) { client.signIn(u"anna"_s, u"correct horse"_s, {}, false, done); });
        QVERIFY(account.ok());
        QCOMPARE(client.session(), QByteArray("abc123"));

        QVERIFY(client.setAddress(second.address()).ok());
        QCOMPARE(client.session(), QByteArray());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(wall.ok());
        QCOMPARE(second.asked.size(), 1);
        QVERIFY(!second.asked[0].headers.contains("cookie"));

        // Naming the same server again is not naming another.
        QVERIFY(client.setAddress(second.address()).ok());
        client.setSession("kept-one");
        QVERIFY(client.setAddress(second.address()).ok());
        QCOMPARE(client.session(), QByteArray("kept-one"));
    }

    // (0.4.0, B10r) A machine's MeshCentral page on the host name the server is reached under is not offered, whatever
    // its port, as the page offers none on the name it is looked at under: a browser would hand it what signs it in to
    // the server. Its other links stay, and so does a page on another host.
    void aMeshCentralPageOnTheServersOwnHostNameIsNotOffered()
    {
        // (Built here: written out as one raw string over three lines, holding https://, it had moc find no class in
        // this file.)
        const QJsonObject a{{u"id"_s, u"a"_s},
                            {u"name"_s, u"A"_s},
                            {u"open_in"_s, QJsonObject{{u"meshcentral"_s, u"https://127.0.0.1:4430/?gotonode=a"_s},
                                                       {u"rustdesk"_s, u"123456789"_s}}}};
        const QJsonObject b{{u"id"_s, u"b"_s},
                            {u"name"_s, u"B"_s},
                            {u"open_in"_s, QJsonObject{{u"meshcentral"_s, u"https://mesh.example.org/?gotonode=b"_s}}}};
        // (The same address in spellings a browser reads as it: in hexadecimal, as one number, in octal parts, short,
        // with leading zeros, with a dot at its end. None is offered: the outside security review of 0.4.0's Open in,
        // F1.)
        QJsonArray devices{a, b};
        const QStringList spellings{u"https://0x7f000001:4430/"_s,   u"https://2130706433:4430/"_s,
                                    u"https://0177.0.0.01:4430/"_s,  u"https://0x7f.1:4430/"_s,
                                    u"https://127.1:4430/"_s,        u"https://0X7F000001:4430/"_s,
                                    u"https://017700000001:4430/"_s, u"https://0x00000000007f000001:4430/"_s,
                                    u"https://127.0.0.0x1:4430/"_s,  u"https://0x7f.0x0.0x0.0x1:4430/"_s,
                                    u"https://127.0.0.1.:4430/"_s,   u"https://127.000.000.001:4430/"_s,
                                    u"https://0177.0.0.1:4430/"_s,   u"https://127.0.1:4430/"_s};
        for (const QString& spelling : spellings) {
            devices.append(QJsonObject{{u"id"_s, u"x%1"_s.arg(devices.size())},
                                       {u"name"_s, spelling},
                                       {u"open_in"_s, QJsonObject{{u"meshcentral"_s, spelling}}}});
        }
        const QByteArray wallSaid = QJsonDocument(QJsonObject{{u"interval"_s, 1}, {u"devices"_s, devices}}).toJson();
        StandIn server([wallSaid](const Asked&) { return Answered{200, wallSaid}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(wall.ok());
        QCOMPARE(wall.value().machines.size(), 2 + spellings.size());
        QCOMPARE(wall.value().machines[0].openIn.meshCentral, QString());
        QCOMPARE(wall.value().machines[0].openIn.rustDesk, u"123456789"_s);
        QCOMPARE(wall.value().machines[1].openIn.meshCentral, u"https://mesh.example.org/?gotonode=b"_s);
        for (qsizetype one = 2; one < wall.value().machines.size(); ++one) {
            QVERIFY2(wall.value().machines[one].openIn.meshCentral.isEmpty(),
                     qPrintable(wall.value().machines[one].openIn.meshCentral));
        }
    }

    // (0.4.0) Nor is a machine's own page, which Open console opens, on the host name the server is reached under,
    // whatever its port, as the server's page offers no console there (and its pass for one is refused, 409
    // same_host): a browser would hand that page what signs it in to the server (the outside review of 0.4.0, A1). So
    // also where the server is reached through a tunnel on this PC, as localhost. A page on another host is offered.
    void aMachinesPageOnTheServersOwnHostNameIsNotOffered()
    {
        for (const QString& host : {u"127.0.0.1"_s, u"localhost"_s}) {
            QByteArray wallSaid;
            StandIn server([&wallSaid](const Asked&) { return Answered{200, wallSaid}; });
            const QString address = u"http://%1:%2"_s.arg(host).arg(server.serverPort());
            const auto machine = [](const QString& id, const QString& page) {
                return QJsonObject{{u"id"_s, id}, {u"name"_s, id}, {u"open_url"_s, page}};
            };
            const QStringList same{u"https://%1:8443/"_s.arg(host),
                                   u"http://%1:%2/console"_s.arg(host).arg(server.serverPort()),
                                   u"https://%1.:8443/"_s.arg(host.toUpper())};
            QJsonArray devices{machine(u"elsewhere"_s, u"https://kvm.example.org:8443/"_s)};
            for (const QString& page : same) {
                devices.append(machine(u"m%1"_s.arg(devices.size()), page));
            }
            wallSaid = QJsonDocument(QJsonObject{{u"interval"_s, 1}, {u"devices"_s, devices}}).toJson();
            core::ServerClient client;
            QVERIFY(client.setAddress(address).ok());
            const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
            QVERIFY2(wall.ok(), qPrintable(host));
            QCOMPARE(wall.value().machines.size(), 1 + same.size());
            QCOMPARE(wall.value().machines[0].page, QUrl(u"https://kvm.example.org:8443/"_s));
            for (qsizetype one = 1; one < wall.value().machines.size(); ++one) {
                QVERIFY2(wall.value().machines[one].page.isEmpty(),
                         qPrintable(host + u": "_s + wall.value().machines[one].page.toString()));
            }
        }
    }

    void aKeptSessionIsCarriedOn()
    {
        StandIn server([](const Asked&) { return Answered{200, R"({"interval": 1, "devices": []})"}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("kept-one");
        QCOMPARE(client.session(), QByteArray("kept-one"));
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(wall.ok());
        QCOMPARE(server.asked[0].headers.value("cookie"), QByteArray("qkvm_session=kept-one"));
    }

    void whoeverSignsOutIsSignedOutHereBeforeTheServerAnswers()
    {
        // A server that never answers the sign-out: the cable was pulled, say.
        StandIn server([](const Asked& asked) {
            Answered answer{200, R"({"interval": 1, "devices": []})"};
            answer.never = asked.path == "/api/v1/logout";
            return answer;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("the-old-one");
        client.signOut([](const base::Result<void>&) {});
        // Here nobody is signed in from this moment on.
        QCOMPARE(client.session(), QByteArray());
        // The question itself names the session that is to be ended.
        QTRY_COMPARE(server.count("/api/v1/logout"), 1);
        QCOMPARE(server.asked[0].headers.value("cookie"), QByteArray("qkvm_session=the-old-one"));
        // And what is asked next carries none, also where the same server is named anew.
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(wall.ok());
        QCOMPARE(server.asked.size(), 2);
        QVERIFY(!server.asked[1].headers.contains("cookie"));
    }

    void aSignOutThatIsAnsweredLateTakesNoLaterSessionAway()
    {
        // As a QKVM answers a sign-out: it takes its cookie back. Here that answer is on its way for
        // a while, and somebody has signed in again before it is there.
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        StandIn server([held](const Asked& asked) {
            if (asked.path == "/api/v1/logout") {
                Answered late{
                    200, R"({"ok": true})", "application/json", {"Set-Cookie: qkvm_session=\"\"; Max-Age=0; Path=/"}};
                late.held = held;
                return late;
            }
            if (asked.path == "/api/v1/login") {
                return Answered{
                    200, signedInAs, "application/json", {"Set-Cookie: qkvm_session=the-new-one; Path=/; HttpOnly"}};
            }
            return Answered{200, R"({"interval": 1, "devices": []})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("the-old-one");
        bool signedOut = false;
        client.signOut([&](const base::Result<void>& answer) { signedOut = answer.ok(); });
        const base::Result<core::Account> account = answerTo<core::Account>(
            [&](const auto& done) { client.signIn(u"anna"_s, u"correct horse"_s, {}, false, done); });
        QVERIFY(account.ok());
        QVERIFY(!signedOut);
        QCOMPARE(client.session(), QByteArray("the-new-one"));
        held->store(false);
        QTRY_VERIFY(signedOut);
        QCOMPARE(client.session(), QByteArray("the-new-one"));
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(wall.ok());
        QCOMPARE(server.asked.constLast().headers.value("cookie"), QByteArray("qkvm_session=the-new-one"));
        // What the sign-out named was the session before it, and the sign-in named none.
        for (const Asked& asked : std::as_const(server.asked)) {
            if (asked.path == "/api/v1/logout") {
                QCOMPARE(asked.headers.value("cookie"), QByteArray("qkvm_session=the-old-one"));
            } else if (asked.path == "/api/v1/login") {
                QVERIFY(!asked.headers.contains("cookie"));
            }
        }
    }

    void aSignInThatIsAnsweredAfterAnotherServerWasNamedLeavesNoSession()
    {
        // The first server takes its time over the sign-in, and meanwhile another is named: on the
        // same computer at another port, which to a cookie by itself is the same place.
        StandIn first([](const Asked&) {
            Answered late{
                200, signedInAs, "application/json", {"Set-Cookie: qkvm_session=the-first-ones; Path=/; HttpOnly"}};
            late.afterMs = 300;
            return late;
        });
        StandIn second(emptyWall);
        core::ServerClient client;
        QVERIFY(client.setAddress(first.address()).ok());
        client.signIn(u"anna"_s, u"correct horse"_s, {}, false, [](const base::Result<core::Account>&) {});
        QTRY_COMPARE(first.asked.size(), 1);
        QVERIFY(client.setAddress(second.address()).ok());
        // Whether the first one's answer still comes or not: its session is nothing to the second.
        QTest::qWait(700);
        QCOMPARE(client.session(), QByteArray());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(wall.ok());
        QCOMPARE(second.asked.size(), 1);
        QVERIFY(!second.asked[0].headers.contains("cookie"));
    }

    // (Its yes, which comes after the sign-out, is told as of a session left: the sixth re-check of the outside review
    // of 0.2.1, w3.4, where it was told as done, with nobody signed in.)
    void aSignInThatIsAnsweredAfterASignOutLeavesNoSession()
    {
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        StandIn server([held](const Asked& asked) {
            if (asked.path == "/api/v1/login") {
                Answered late{
                    200, signedInAs, "application/json", {"Set-Cookie: qkvm_session=too-late; Path=/; HttpOnly"}};
                late.held = held;
                return late;
            }
            return Answered{200, R"({"ok": true})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        QList<base::Result<core::Account>> answered;
        client.signIn(u"anna"_s, u"correct horse"_s, {}, false,
                      [&answered](const base::Result<core::Account>& account) { answered.append(account); });
        QTRY_COMPARE(server.count("/api/v1/login"), 1);
        client.signOut([](const base::Result<void>&) {});
        // The sign-in's answer comes after that: whoever signed out stays signed out.
        held->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(answered.size(), 1, 10'000);
        QVERIFY(!answered.constFirst().ok());
        QCOMPARE(answered.constFirst().error().code, std::string(core::ServerClient::superseded));
        QCOMPARE(client.session(), QByteArray());
    }

    void whereAProxyVouchesForSomebodyTheSessionQuestionSignsThemIn()
    {
        // As a QKVM answers behind a proxy it trusts: the question whether somebody is signed in
        // comes back with a session for whom the proxy named.
        StandIn server([](const Asked& asked) {
            if (asked.path == "/api/v1/session") {
                return Answered{200,
                                R"({"initialized": true, "authenticated": true, "ask_name": false,
                        "user": {"id": "u1", "name": "anna", "role": "admin", "token": false}})",
                                "application/json",
                                {"Set-Cookie: qkvm_session=vouched-for; Path=/; HttpOnly"}};
            }
            return Answered{200, R"({"interval": 1, "devices": []})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Session> session =
            answerTo<core::Session>([&](const auto& done) { client.askSession(done); });
        QVERIFY(session.ok());
        QCOMPARE(client.session(), QByteArray("vouched-for"));
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(wall.ok());
        QCOMPARE(server.asked[1].headers.value("cookie"), QByteArray("qkvm_session=vouched-for"));
    }

    // (And the sign-in's yes that gives none of the shape of one is no QKVM's, which gives its own: told as not
    // understood, and contact lost, the next call asking what answers there first; the fifth re-check of the outside
    // review of 0.2.1, of u3.1.)
    void whatAServerGivesForASessionAndIsNotOfTheShapeOfOneIsNotTaken()
    {
        StandIn server([](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            if (asked.path == "/api/v1/login") {
                return Answered{200,
                                signedInAs,
                                "application/json",
                                {"Set-Cookie: qkvm_session=" + QByteArray(600, 'a') + "; Path=/; HttpOnly",
                                 "Set-Cookie: other=1; Path=/"}};
            }
            return Answered{200, R"({"interval": 1, "devices": []})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Account> account = answerTo<core::Account>(
            [&](const auto& done) { client.signIn(u"anna"_s, u"correct horse"_s, {}, false, done); });
        QVERIFY(!account.ok());
        QCOMPARE(account.error().code, std::string("bad_answer"));
        QCOMPARE(client.session(), QByteArray());
        // And nothing else a server hands out with its answers is carried back to it.
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(wall.ok());
        QCOMPARE(server.asked.size(), 3);
        QCOMPARE(server.asked[1].path, QByteArray("/healthz"));
        QVERIFY(!server.asked[2].headers.contains("cookie"));
    }

    // The third re-check of the outside review of 0.2.1, t3.2: of two sessions a sign-in's answer gives (a proxy's for
    // another path of the host beside the server's, say), which is the server's is not known: neither is taken, in
    // either order (before, the last was), and none is carried back. And the answer is no QKVM's, which gives one: told
    // as not understood, and contact lost, the next call asking what answers there first; so the session question's
    // too (the fourth re-check, u3.1: the sign-in was told as done, nobody signed in, and the wall met a refusal).
    void ofTwoSessionsAnAnswerGivesNeitherIsTaken()
    {
        for (const bool itsOwnFirst : {true, false}) {
            for (const bool bySignIn : {true, false}) {
                const QByteArray its = "Set-Cookie: qkvm_session=abc123; Path=/; HttpOnly";
                const QByteArray another = "Set-Cookie: qkvm_session=proxy22; Path=/other; HttpOnly";
                const QList<QByteArray> both =
                    itsOwnFirst ? QList<QByteArray>{its, another} : QList<QByteArray>{another, its};
                StandIn server([&](const Asked& asked) {
                    if (asked.path == "/healthz") {
                        return Answered{200, aQkvm};
                    }
                    if (asked.path == "/api/v1/login") {
                        return Answered{200, signedInAs, "application/json", both};
                    }
                    if (asked.path == "/api/v1/session") {
                        return Answered{200,
                                        R"({"initialized": true, "authenticated": true, "ask_name": false,
                                "user": {"id": "u1", "name": "anna", "role": "admin", "token": false}})",
                                        "application/json", both};
                    }
                    return Answered{200, R"({"interval": 1, "devices": []})"};
                });
                core::ServerClient client;
                QVERIFY(client.setAddress(server.address()).ok());
                std::string code;
                if (bySignIn) {
                    const base::Result<core::Account> account = answerTo<core::Account>(
                        [&](const auto& done) { client.signIn(u"anna"_s, u"correct horse"_s, {}, false, done); });
                    code = account.ok() ? "ok" : account.error().code;
                } else {
                    const base::Result<core::Session> session =
                        answerTo<core::Session>([&](const auto& done) { client.askSession(done); });
                    code = session.ok() ? "ok" : session.error().code;
                }
                QCOMPARE(code, std::string("bad_answer"));
                QCOMPARE(client.session(), QByteArray());
                QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
                QCOMPARE(server.asked.size(), 3);
                QCOMPARE(server.asked[1].path, QByteArray("/healthz"));
                QVERIFY2(!server.asked.constLast().headers.contains("cookie"),
                         server.asked.constLast().headers.value("cookie").constData());
            }
        }
    }

    // The fifth re-check of the outside review of 0.2.1, of u3.1 and v3.4: a QKVM's yes to a sign-in gives the server's
    // session, always: one cookie of its name, for the whole of the server (Path=/, no other host named). A yes that
    // gives none (no cookie, only an ending of it, one for another path or host only, or one for another path beside an
    // ending of the server's) is no QKVM's: told as not understood, nothing taken, and contact lost, the next call
    // asking what answers there first (before, it was told as done, with no session, or with the other path's).
    void aSignInYesWithoutTheServersSessionIsNoWordOfAQkvm_data()
    {
        QTest::addColumn<QList<QByteArray>>("cookies");
        const QByteArray endsIts = "Set-Cookie: qkvm_session=; Path=/; Max-Age=0";
        const QByteArray another = "Set-Cookie: qkvm_session=proxy22; Path=/other; HttpOnly";
        QTest::newRow("none") << QList<QByteArray>{};
        QTest::newRow("only an ending of its own") << QList<QByteArray>{endsIts};
        QTest::newRow("only one for another path") << QList<QByteArray>{another};
        QTest::newRow("an ending of its own, and one for another path") << QList<QByteArray>{endsIts, another};
        QTest::newRow("one for another host")
            << QList<QByteArray>{"Set-Cookie: qkvm_session=abc123; Path=/; Domain=other.example; HttpOnly"};
        // (One that says no path, which a browser takes for the path asked, and one that names the server's own host,
        // which a QKVM's never does: the sixth re-check of the outside review of 0.2.1, of v3.4.)
        QTest::newRow("one that says no path") << QList<QByteArray>{"Set-Cookie: qkvm_session=abc123; HttpOnly"};
        QTest::newRow("one that names the server's own host")
            << QList<QByteArray>{"Set-Cookie: qkvm_session=abc123; Path=/; Domain=127.0.0.1; HttpOnly"};
    }

    void aSignInYesWithoutTheServersSessionIsNoWordOfAQkvm()
    {
        QFETCH(const QList<QByteArray>, cookies);
        StandIn server([&cookies](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            if (asked.path == "/api/v1/login") {
                return Answered{200, signedInAs, "application/json", cookies};
            }
            return emptyWall(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Account> account = answerTo<core::Account>(
            [&](const auto& done) { client.signIn(u"anna"_s, u"correct horse"_s, {}, false, done); });
        QVERIFY(!account.ok());
        QCOMPARE(account.error().code, std::string("bad_answer"));
        QCOMPARE(client.session(), QByteArray());
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
        QCOMPARE(server.asked.size(), 3);
        QCOMPARE(server.asked[1].path, QByteArray("/healthz"));
        QVERIFY2(!server.asked[2].headers.contains("cookie"), server.asked[2].headers.value("cookie").constData());
    }

    void whatIsNotOfTheShapeOfASessionIsNotSent_data()
    {
        QTest::addColumn<QByteArray>("kept");
        QTest::newRow("nothing") << QByteArray();
        QTest::newRow("a second cookie behind it") << QByteArray("abc; other=1");
        QTest::newRow("a line break and a header") << QByteArray("abc\r\nX-Other: 1");
        QTest::newRow("a space") << QByteArray("abc def");
        QTest::newRow("letters that are none") << QByteArray("abc\x01\xff");
        QTest::newRow("longer than a session is") << QByteArray(600, 'a');
    }

    void whatIsNotOfTheShapeOfASessionIsNotSent()
    {
        QFETCH(QByteArray, kept);
        StandIn server([](const Asked&) { return Answered{200, R"({"interval": 1, "devices": []})"}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession(kept);
        QCOMPARE(client.session(), QByteArray());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(wall.ok());
        QVERIFY(!server.asked[0].headers.contains("cookie"));
        QVERIFY(!server.asked[0].headers.contains("x-other"));
    }

    void anAddressIsWrittenAsItWouldBeTypedAgain_data()
    {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("again");
        QTest::newRow("numbers and a port") << u"192.168.1.10:8787"_s << u"192.168.1.10:8787"_s;
        QTest::newRow("said to be http") << u"http://qkvm.lan:8787/"_s << u"qkvm.lan:8787"_s;
        QTest::newRow("https") << u"https://qkvm.example/"_s << u"https://qkvm.example"_s;
        QTest::newRow("https and a port") << u"https://qkvm.example:8443"_s << u"https://qkvm.example:8443"_s;
    }

    void anAddressIsWrittenAsItWouldBeTypedAgain()
    {
        QFETCH(QString, typed);
        QFETCH(QString, again);
        const base::Result<QUrl> address = core::ServerClient::addressFrom(typed);
        QVERIFY(address.ok());
        QCOMPARE(core::ServerClient::asTyped(address.value()), again);
        // And typed again, it is the same server.
        QCOMPARE(core::ServerClient::addressFrom(again).value(), address.value());
    }

    void aCertificateWindowsDoesNotKnowIsRefusedAndShown()
    {
        StandIn server(emptyWall, tls("first"));
        QVERIFY(server.isListening());
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        QVERIFY(client.isEncrypted());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string(core::ServerClient::certificateUnknown));
        // Nothing was asked of it: the certificate is looked at before a question goes out.
        QCOMPARE(server.asked.size(), 0);
        // And what it showed is there to be shown to whoever has to decide.
        QCOMPARE(client.shownCertificate(), sha256Of("first"));
        QCOMPARE(client.shownCertificate().size(), 32);
    }

    void theCertificateAServerIsKnownByIsTakenAndOnlyThat()
    {
        StandIn server(emptyWall, tls("first"));
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("kept-one");
        client.setKnownCertificate(sha256Of("first"));
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY2(wall.ok(), wall.ok() ? "" : wall.error().message.c_str());
        QCOMPARE(server.asked.size(), 1);
        QCOMPARE(server.asked[0].headers.value("cookie"), QByteArray("qkvm_session=kept-one"));

        // Known by another: refused as changed, with what it showed; and the session stays here.
        client.setKnownCertificate(sha256Of("second"));
        const base::Result<core::Wall> again = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!again.ok());
        QCOMPARE(again.error().code, std::string(core::ServerClient::certificateChanged));
        QCOMPARE(client.shownCertificate(), sha256Of("first"));
        QCOMPARE(server.asked.size(), 1);
    }

    void aServerThatComesBackWithAnotherCertificateIsRefused()
    {
        // The same address, one certificate and then another: as after somebody put a server of
        // their own where the QKVM was.
        auto server = std::make_unique<StandIn>(emptyWall, tls("first"));
        const quint16 port = server->serverPort();
        core::ServerClient client;
        QVERIFY(client.setAddress(server->address()).ok());
        client.setKnownCertificate(sha256Of("first"));
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
        server.reset();

        int askedOfTheOther = 0;
        QSslServer other;
        QSslConfiguration configuration = QSslConfiguration::defaultConfiguration();
        configuration.setLocalCertificate(StandIn::certificateIn(tls("second").certificateFile));
        QFile key(tls("second").keyFile);
        QVERIFY(key.open(QIODevice::ReadOnly));
        configuration.setPrivateKey(QSslKey(key.readAll(), QSsl::Rsa, QSsl::Pem));
        other.setSslConfiguration(configuration);
        if (!other.listen(QHostAddress::LocalHost, port)) {
            QSKIP("Windows has given the port to somebody else in the meantime.");
        }
        connect(&other, &QTcpServer::pendingConnectionAvailable, &other, [&] {
            while (QTcpSocket* line = other.nextPendingConnection()) {
                connect(line, &QTcpSocket::readyRead, line,
                        [&askedOfTheOther, line] { askedOfTheOther += line->readAll().isEmpty() ? 0 : 1; });
            }
        });
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string(core::ServerClient::certificateChanged));
        QCOMPARE(client.shownCertificate(), sha256Of("second"));
        QTest::qWait(200);
        QCOMPARE(askedOfTheOther, 0);
    }

    void theCertificateOneServerIsKnownByIsNotAnothers()
    {
        // Two servers that show the same certificate. What was said of the one is not said of the
        // other: whoever has to decide is asked about each.
        StandIn first(emptyWall, tls("first"));
        StandIn second(emptyWall, tls("first"));
        core::ServerClient client;
        QVERIFY(client.setAddress(first.address()).ok());
        client.setKnownCertificate(sha256Of("first"));
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());

        QVERIFY(client.setAddress(second.address()).ok());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string(core::ServerClient::certificateUnknown));
        QCOMPARE(second.asked.size(), 0);
    }

    void anotherCertificateOfTheSameSignerIsNotTheServer()
    {
        // A certificate that somebody else signed, whom Windows does not know. What Windows
        // objects to in it names the certificate itself (its signer is not sent along): so it is
        // one to be known by, and what is passed over for it holds for no other.
        auto server = std::make_unique<StandIn>(emptyWall, tls("twin-one"));
        core::ServerClient client;
        QVERIFY(client.setAddress(server->address()).ok());
        client.setKnownCertificate(sha256Of("twin-one"));
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());

        // Something else at its address, with another certificate of the same signer's, good for
        // the same name: that is not the server, and hears nothing.
        const quint16 port = server->serverPort();
        server.reset();
        StandIn other(emptyWall, tls("twin-two"), port);
        QVERIFY(other.isListening());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string(core::ServerClient::certificateChanged));
        QCOMPARE(client.shownCertificate(), sha256Of("twin-two"));
        QVERIFY(other.asked.isEmpty());
        // (Where a signer's own certificate is sent along, Windows' objection names the signer,
        // and such a certificate is not one to be known by at all: the client says so
        // (certificateSignerUnknown) and lets nothing through. The tests' own server sends none
        // along, so that is not tried here.)
    }

    void aCertificateWindowsTrustsIsNotTheOneAServerIsKnownByEither()
    {
        // Known by a certificate, a server is whatever shows that one and nothing else: what answers
        // at its address with another hears nothing, also where Windows trusts that other one for
        // the name.
        const VouchedFor vouched(QStringLiteral(QKVM_TESTDATA "/tls/makers.crt"));
        StandIn server(emptyWall, tls("signed"));
        QVERIFY(server.isListening());
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("kept-one");
        client.setKnownCertificate(sha256Of("first"));
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string(core::ServerClient::certificateChanged));
        QCOMPARE(client.shownCertificate(), sha256Of("signed"));
        QCOMPARE(server.asked.size(), 0);

        // (Known by none, the same one is let in: it is one that Windows trusts, which is what
        // this was tried with.)
        client.setKnownCertificate({});
        const base::Result<core::Wall> trusted = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY2(trusted.ok(), trusted.ok() ? "" : trusted.error().message.c_str());
        QCOMPARE(server.asked.size(), 1);
    }

    void aLineThatComesUpWithNoQuestionWaitingCarriesNoneLater()
    {
        // Where the earlier shape of the look failed. Something else stands where the server was,
        // with a certificate of its own. It is met once, and refused. Then it is slow: the line
        // to it is still coming up when the question that wanted the line is given up, and comes
        // up after that, when no question is waiting that could look at it. What is asked next
        // finds that line there, and must not go out on it.
        StandIn server(emptyWall, tls("first"));
        StandIn other(emptyWall, tls("second"));
        QVERIFY(server.isListening());
        QVERIFY(other.isListening());
        SlowWay way;
        way.to = server.serverPort();
        core::ServerClient client;
        QVERIFY(client.setAddress(way.address()).ok());
        client.setSession("kept-one");
        client.setKnownCertificate(sha256Of("first"));
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
        QCOMPARE(server.asked.size(), 1);

        way.to = other.serverPort();
        const base::Result<core::Wall> met = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!met.ok());
        QCOMPARE(met.error().code, std::string(core::ServerClient::certificateChanged));

        way.holds = true;
        const base::Result<core::Wall> givenUp = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!givenUp.ok());
        QCOMPARE(givenUp.error().code, std::string(core::ServerClient::unreachable));
        // (Qt has kept the line coming up though its question is gone. Should it stop doing that,
        // nothing is tried here any more, and this says so.)
        QCOMPARE(way.letThrough(), 1);
        QTest::qWait(1000); // (the line is up by now, where it comes up at all)

        const base::Result<core::Wall> next = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!next.ok());
        QCOMPARE(next.error().code, std::string(core::ServerClient::certificateChanged));
        QCOMPARE(client.shownCertificate(), sha256Of("second"));
        QTest::qWait(200);
        QCOMPARE(other.asked.size(), 0);
    }

    void aCertificateIsWrittenAsTheServerPrintsIt()
    {
        // The server prints the SHA-256 of the certificate as it goes over the wire: of what stands
        // between the two lines of its file, decoded. Worked out here by hand, it is the same.
        QFile file(tls("first").certificateFile);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QByteArray between;
        const QList<QByteArray> lines = file.readAll().split('\n');
        for (const QByteArray& line : lines) {
            between += line.startsWith("-----") ? QByteArray() : line.trimmed();
        }
        QCOMPARE(sha256Of("first"),
                 QCryptographicHash::hash(QByteArray::fromBase64(between), QCryptographicHash::Sha256));

        QCOMPARE(core::ServerClient::written(QByteArray::fromHex("00ab10ff")), u"00:AB:10:FF"_s);
        QCOMPARE(core::ServerClient::written(sha256Of("first")).size(), 32 * 3 - 1);
    }

    void aDisplayLinksKeyIsFoundWhereThereIsOne_data()
    {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QByteArray>("key");
        const QByteArray key = "qkvm_" + QByteArray(43, 'k');
        const QString link = u"192.168.1.10:8787/#display&key="_s + QString::fromLatin1(key);
        QTest::newRow("a display link as the page makes it") << u"http://"_s + link << key;
        QTest::newRow("without the http") << link << key;
        QTest::newRow("with spaces around it") << u"  "_s + link + u"\n"_s << key;
        QTest::newRow("the key alone behind the cross")
            << u"https://qkvm.example/#key="_s + QString::fromLatin1(key) << key;
        QTest::newRow("an address") << u"192.168.1.10:8787"_s << QByteArray();
        QTest::newRow("a wall screen's address without a key")
            << u"http://192.168.1.10:8787/#display"_s << QByteArray();
        QTest::newRow("a key in front of the cross")
            << u"http://192.168.1.10:8787/?key="_s + QString::fromLatin1(key) << QByteArray();
        QTest::newRow("too short for a key") << u"http://192.168.1.10:8787/#display&key=qkvm_short"_s << QByteArray();
        QTest::newRow("not of the server's making")
            << u"http://192.168.1.10:8787/#display&key="_s + QString(43, u'k') << QByteArray();
        QTest::newRow("with what no key has in it")
            << u"http://192.168.1.10:8787/#display&key=qkvm_"_s + QString(30, u'k') + u"\"; rm"_s << QByteArray();
        QTest::newRow("longer than a key is")
            << u"http://192.168.1.10:8787/#display&key=qkvm_"_s + QString(200, u'k') << QByteArray();
    }

    void aDisplayLinksKeyIsFoundWhereThereIsOne()
    {
        QFETCH(QString, typed);
        QFETCH(QByteArray, key);
        QCOMPARE(core::ServerClient::displayKeyIn(typed), key);
        // And the address is read from the same text, key or none.
        if (!key.isEmpty()) {
            const base::Result<QUrl> address = core::ServerClient::addressFrom(typed);
            QVERIFY(address.ok());
            QVERIFY(!address.value().toString().contains(u"qkvm_"_s));
            QVERIFY(!address.value().hasFragment());
        }
    }

    void aDisplayLinkOpensASession()
    {
        const QByteArray key = "qkvm_" + QByteArray(43, 'k');
        StandIn server([](const Asked& asked) {
            if (asked.path == "/api/v1/display") {
                return Answered{
                    200,
                    R"({"ok": true, "user": {"id": "token:t1", "name": "Lobby screen", "role": "viewer", "token": true}})",
                    "application/json",
                    {"Set-Cookie: qkvm_session=shown1; Path=/; HttpOnly"}};
            }
            return Answered{200, R"({"interval": 1, "devices": []})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Account> screen =
            answerTo<core::Account>([&](const auto& done) { client.openDisplay(key, done); });
        QVERIFY(screen.ok());
        QCOMPARE(screen.value().name, u"Lobby screen"_s);
        QCOMPARE(screen.value().role, u"viewer"_s);
        QVERIFY(screen.value().isDisplay);
        QCOMPARE(server.asked[0].method, QByteArray("POST"));
        QCOMPARE(server.asked[0].headers.value("x-qkvm"), QByteArray("1"));
        QCOMPARE(QJsonDocument::fromJson(server.asked[0].body).object()["key"_L1].toString().toLatin1(), key);
        // And what is asked afterwards carries the session it was given.
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
        QCOMPARE(server.asked[1].headers.value("cookie"), QByteArray("qkvm_session=shown1"));
    }

    // The outside re-check of 0.2.1, n3.4: a QKVM says of a display link's account that it is a screen's (`token`),
    // always. A yes that says otherwise was said by something else, whoever it signs in: its session is taken for
    // nobody's, contact is lost (the next call asks what answers there first), and it is told as an answer not
    // understood, so that this PC is never shown as a screen of what is no screen's account.
    void aDisplayLinkAnswerThatIsNoScreensAccountIsNoWordOfAQkvm()
    {
        StandIn server([](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": "0.4.0", "api": ["v1"]})"};
            }
            if (asked.path == "/api/v1/display") {
                return Answered{
                    200,
                    R"({"ok": true, "user": {"id": "u1", "name": "anna", "role": "admin", "token": false}})",
                    "application/json",
                    {"Set-Cookie: qkvm_session=hers1; Path=/; HttpOnly"}};
            }
            return Answered{200, R"({"interval": 1, "devices": []})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Account> screen =
            answerTo<core::Account>([&](const auto& done) { client.openDisplay("qkvm_" + QByteArray(43, 'k'), done); });
        QVERIFY(!screen.ok());
        QCOMPARE(screen.error().code, std::string("bad_answer"));
        QVERIFY(client.session().isEmpty());
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
        QCOMPARE(server.asked.size(), 3);
        QCOMPARE(server.asked[1].path, QByteArray("/healthz"));
        QVERIFY(!server.asked[2].headers.contains("cookie"));
    }

    void aDisplayLinkAnswerWithoutItsSessionOrNotOkIsNoWordOfAQkvm_data()
    {
        QTest::addColumn<QList<QByteArray>>("cookies");
        QTest::addColumn<QByteArray>("ok");
        QTest::addColumn<QByteArray>("user");
        QTest::addColumn<bool>("taken"); // a QKVM's answer, its session taken
        const QByteArray its = "Set-Cookie: qkvm_session=shown1; Path=/; HttpOnly";
        const QByteArray another = "Set-Cookie: qkvm_session=proxy22; Path=/other; HttpOnly";
        const QByteArray ended = "Set-Cookie: qkvm_session=; Path=/other; Max-Age=0";
        const QByteArray goneBy = "Set-Cookie: qkvm_session=old9; Path=/other; Expires=Thu, 01 Jan 1970 00:00:00 GMT";
        const QByteArray screens = R"({"id": "token:t1", "name": "Lobby screen", "role": "viewer", "token": true})";
        QTest::newRow("as a QKVM answers") << QList<QByteArray>{its} << "true"_ba << screens << true;
        QTest::newRow("no session given") << QList<QByteArray>{} << "true"_ba << screens << false;
        QTest::newRow("not ok") << QList<QByteArray>{its} << "false"_ba << screens << false;
        QTest::newRow("ok not said") << QList<QByteArray>{its} << "null"_ba << screens << false;
        QTest::newRow("a second session, for another path, after its own")
            << QList<QByteArray>{its, another} << "true"_ba << screens << false;
        QTest::newRow("a second session, for another path, before its own")
            << QList<QByteArray>{another, its} << "true"_ba << screens << false;
        QTest::newRow("no account said") << QList<QByteArray>{its} << "true"_ba << QByteArray() << false;
        QTest::newRow("an account of no shape")
            << QList<QByteArray>{its} << "true"_ba << R"("Lobby screen")"_ba << false;
        QTest::newRow("its own, and an ending of one for another path")
            << QList<QByteArray>{its, ended} << "true"_ba << screens << true;
        QTest::newRow("its own, and one for another path gone by")
            << QList<QByteArray>{goneBy, its} << "true"_ba << screens << true;
        QTest::newRow("only one gone by") << QList<QByteArray>{goneBy} << "true"_ba << screens << false;
        const QByteArray endsIts = "Set-Cookie: qkvm_session=; Path=/; Max-Age=0";
        QTest::newRow("an ending of its own, and one for another path")
            << QList<QByteArray>{endsIts, another} << "true"_ba << screens << false;
        QTest::newRow("only one for another path") << QList<QByteArray>{another} << "true"_ba << screens << false;
        // (The sixth re-check of the outside review of 0.2.1, of v3.4: no path said, which for a display link's answer
        // a browser takes for /api/v1.)
        QTest::newRow("only one that says no path")
            << QList<QByteArray>{"Set-Cookie: qkvm_session=shown1; HttpOnly"} << "true"_ba << screens << false;
    }

    // The fourth re-check of the outside review of 0.2.1, u3.3: a display link's refusal that comes after the session
    // this PC has was taken (a sign-in at the same address meanwhile) or set (a kept one) is nothing to that session:
    // it is not let go of, and contact is not lost (before, the next call asked what answers there first).
    void aLateRefusalOfADisplayLinkIsNothingToASessionTakenSince()
    {
        for (const bool bySignIn : {true, false}) {
            const auto held = std::make_shared<std::atomic<bool>>(true);
            StandIn server([&](const Asked& asked) {
                if (asked.path == "/healthz") {
                    return Answered{200, R"({"status": "ok", "version": "0.4.0", "api": ["v1"]})"};
                }
                if (asked.path == "/api/v1/display") {
                    // (No session given: a refusal, as above.)
                    Answered late{
                        200, R"({"ok": true, "user": {"id": "token:t1", "name": "Lobby screen", "role": "viewer", )"
                             R"("token": true}})"};
                    late.held = held;
                    return late;
                }
                if (asked.path == "/api/v1/login") {
                    return Answered{
                        200, signedInAs, "application/json", {"Set-Cookie: qkvm_session=anna1; Path=/; HttpOnly"}};
                }
                return Answered{200, R"({"interval": 1, "devices": []})"};
            });
            core::ServerClient client;
            QVERIFY(client.setAddress(server.address()).ok());
            QList<base::Result<core::Account>> screens;
            client.openDisplay("qkvm_" + QByteArray(43, 'k'),
                               [&screens](const base::Result<core::Account>& one) { screens.append(one); });
            QTRY_COMPARE(server.count("/api/v1/display"), 1);
            if (bySignIn) {
                QVERIFY(answerTo<core::Account>([&](const auto& done) {
                            client.signIn(u"anna"_s, u"correct horse"_s, {}, false, done);
                        }).ok());
            } else {
                client.setSession("kept1");
            }
            const QByteArray now = client.session();
            QCOMPARE(now, bySignIn ? QByteArray("anna1") : QByteArray("kept1"));
            held->store(false);
            QTRY_COMPARE_WITH_TIMEOUT(screens.size(), 1, 10'000);
            QVERIFY(!screens.constFirst().ok());
            // (Of a session left: the sixth re-check of the outside review of 0.2.1, w3.4.)
            QCOMPARE(screens.constFirst().error().code, std::string(core::ServerClient::superseded));
            QCOMPARE(client.session(), now);
            const qsizetype before = server.asked.size();
            QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
            QCOMPARE(server.asked.size(), before + 1);
            QCOMPARE(server.asked.constLast().path, QByteArray("/api/v1/wall"));
            QCOMPARE(server.asked.constLast().headers.value("cookie"), QByteArray("qkvm_session=") + now);
        }
    }

    // The fifth re-check of the outside review of 0.2.1, v3.5: a display link's yes, or a sign-in's, that comes after
    // the session was set anew at the same address (a visit that takes a kept one) gives its session to nobody: the
    // visit's stays (before, the late one was put in its place).
    void aLateYesIsNothingToASessionSetSince()
    {
        for (const bool byDisplay : {true, false}) {
            const auto held = std::make_shared<std::atomic<bool>>(true);
            const auto letGo = qScopeGuard([held] { held->store(false); });
            StandIn server([&](const Asked& asked) {
                if (asked.path == "/healthz") {
                    return Answered{200, aQkvm};
                }
                if (asked.path == "/api/v1/display") {
                    Answered late{
                        200,
                        R"({"ok": true, "user": {"id": "token:t1", "name": "Lobby screen", "role": "viewer", )"
                        R"("token": true}})",
                        "application/json",
                        {"Set-Cookie: qkvm_session=shown1; Path=/; HttpOnly"}};
                    late.held = held;
                    return late;
                }
                if (asked.path == "/api/v1/login") {
                    Answered late{
                        200, signedInAs, "application/json", {"Set-Cookie: qkvm_session=anna1; Path=/; HttpOnly"}};
                    late.held = held;
                    return late;
                }
                return emptyWall(asked);
            });
            core::ServerClient client;
            QVERIFY(client.setAddress(server.address()).ok());
            QList<base::Result<core::Account>> answers;
            const auto note = [&answers](const base::Result<core::Account>& one) { answers.append(one); };
            if (byDisplay) {
                client.openDisplay("qkvm_" + QByteArray(43, 'k'), note);
            } else {
                client.signIn(u"anna"_s, u"correct horse"_s, {}, false, note);
            }
            QTRY_COMPARE(server.count(byDisplay ? "/api/v1/display" : "/api/v1/login"), 1);
            client.setSession("visit2");
            held->store(false);
            QTRY_COMPARE_WITH_TIMEOUT(answers.size(), 1, 10'000);
            // (Its yes came, and is told as of a session left: the sixth re-check of the outside review of 0.2.1, w3.8,
            // where an answer that never came, told as not in time, passed as well; and w3.4.)
            QVERIFY(!answers.constFirst().ok());
            QCOMPARE(answers.constFirst().error().code, std::string(core::ServerClient::superseded));
            QCOMPARE(client.session(), QByteArray("visit2"));
            const qsizetype before = server.asked.size();
            QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
            QCOMPARE(server.asked.size(), before + 1);
            QCOMPARE(server.asked.constLast().headers.value("cookie"), QByteArray("qkvm_session=visit2"));
        }
    }

    // The fifth re-check of the outside review of 0.2.1, v3.6 and of u3.3: the answer of an attempt that was left (a
    // display link's, a session question's) that comes after another began at the same address (a sign-in, under way
    // or done; or the session set anew, the same as it was) is nothing to the newer one: the session is not let go of,
    // contact is not lost, and a sign-in under way takes its own. Before, a late display yes with no session let go of
    // the session, and with it the sign-in's, told as done with none; and a late gateway's page, or a session
    // question's two sessions, lost contact for the newer one.
    void aLateAnswerOfAnAttemptLeftIsNothingToTheNewerOne_data()
    {
        QTest::addColumn<QByteArray>("late"); // what was asked
        QTest::addColumn<int>("how");   // its answer: 0 a yes with no session, 1 a gateway's page, 2 two sessions, 3 a
                                        // whole yes
        QTest::addColumn<int>("newer"); // 0 a sign-in under way, 1 a sign-in done, 2 the same session set again, 3 a
                                        // visit with nothing kept, 4 the visit ended before the answer came, and one
                                        // with nothing kept after it
        QTest::newRow("a display's yes with no session, a sign-in under way") << "/api/v1/display"_ba << 0 << 0;
        QTest::newRow("a display's gateway page, a sign-in done") << "/api/v1/display"_ba << 1 << 1;
        QTest::newRow("a session question's two sessions, a sign-in done") << "/api/v1/session"_ba << 2 << 1;
        QTest::newRow("a display's yes with no session, the same session set again") << "/api/v1/display"_ba << 0 << 2;
        QTest::newRow("a display's gateway page, the same session set again") << "/api/v1/display"_ba << 1 << 2;
        // (A visit at the same address with nothing kept: the sixth re-check of the outside review of 0.2.1, of v3.5,
        // v3.6 and u3.3, where the display link's yes gave the visit its session, and the rest lost it contact.)
        QTest::newRow("a display's whole yes, a visit with nothing kept") << "/api/v1/display"_ba << 3 << 3;
        QTest::newRow("a display's yes with no session, a visit with nothing kept") << "/api/v1/display"_ba << 0 << 3;
        QTest::newRow("a display's gateway page, a visit with nothing kept") << "/api/v1/display"_ba << 1 << 3;
        QTest::newRow("a session question's two sessions, a visit with nothing kept") << "/api/v1/session"_ba << 2 << 3;
        // (The visit left, its source stood aside, before the answer came; the next with nothing kept: the seventh
        // re-check of the outside review of 0.2.1, v3.5, where the late yes was the session that visit went with.)
        QTest::newRow("a display's whole yes after the visit ended, then a visit with nothing kept")
            << "/api/v1/display"_ba << 3 << 4;
    }

    void aLateAnswerOfAnAttemptLeftIsNothingToTheNewerOne()
    {
        QFETCH(const QByteArray, late);
        QFETCH(const int, how);
        QFETCH(const int, newer);
        const auto lateHeld = std::make_shared<std::atomic<bool>>(true);
        const auto signInHeld = std::make_shared<std::atomic<bool>>(newer == 0);
        const auto letGo = qScopeGuard([lateHeld, signInHeld] {
            lateHeld->store(false);
            signInHeld->store(false);
        });
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            if (asked.path == late) {
                Answered answer{200,
                                R"({"ok": true, "user": {"id": "token:t1", "name": "Lobby screen", "role": "viewer", )"
                                R"("token": true}})"};
                if (how == 1) {
                    answer = Answered{502, "<html>Bad Gateway</html>"_ba, "text/html"_ba};
                } else if (how == 2) {
                    answer = Answered{200,
                                      R"({"initialized": true, "authenticated": true, "ask_name": false, )"
                                      R"("user": {"id": "u1", "name": "anna", "role": "admin", "token": false}})",
                                      "application/json",
                                      {"Set-Cookie: qkvm_session=abc123; Path=/; HttpOnly",
                                       "Set-Cookie: qkvm_session=proxy22; Path=/other; HttpOnly"}};
                } else if (how == 3) {
                    answer.more = {"Set-Cookie: qkvm_session=shown1; Path=/; HttpOnly"};
                }
                answer.held = lateHeld;
                return answer;
            }
            if (asked.path == "/api/v1/login") {
                Answered yes{200, signedInAs, "application/json", {"Set-Cookie: qkvm_session=anna1; Path=/; HttpOnly"}};
                yes.held = signInHeld;
                return yes;
            }
            return emptyWall(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("kept1");
        bool lateTold = false;
        if (late == "/api/v1/display") {
            client.openDisplay("qkvm_" + QByteArray(43, 'k'),
                               [&lateTold](const base::Result<core::Account>&) { lateTold = true; });
        } else {
            client.askSession([&lateTold](const base::Result<core::Session>&) { lateTold = true; });
        }
        QTRY_COMPARE(server.count(late.constData()), 1);
        QList<base::Result<core::Account>> signedIn;
        if (newer == 2) {
            client.setSession("kept1");
        } else if (newer == 3) {
            client.setSession({});
        } else if (newer == 4) {
            client.endTheVisit();
        } else {
            client.signIn(u"anna"_s, u"correct horse"_s, {}, false,
                          [&signedIn](const base::Result<core::Account>& one) { signedIn.append(one); });
            QTRY_COMPARE(server.count("/api/v1/login"), 1);
            if (newer == 1) {
                QTRY_COMPARE_WITH_TIMEOUT(signedIn.size(), 1, 10'000);
            }
        }
        lateHeld->store(false);
        QTRY_VERIFY_WITH_TIMEOUT(lateTold, 10'000);
        if (newer == 4) {
            client.setSession({});
        }
        signInHeld->store(false);
        if (newer < 2) {
            QTRY_COMPARE_WITH_TIMEOUT(signedIn.size(), 1, 10'000);
            QVERIFY2(signedIn.constFirst().ok(),
                     signedIn.constFirst().ok() ? "" : signedIn.constFirst().error().message.c_str());
        }
        const QByteArray now = newer >= 2 ? QByteArray("kept1") : QByteArray("anna1");
        QCOMPARE(client.session(), now);
        const qsizetype before = server.asked.size();
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
        QCOMPARE(server.asked.size(), before + 1);
        QCOMPARE(server.asked.constLast().path, QByteArray("/api/v1/wall"));
        QCOMPARE(server.asked.constLast().headers.value("cookie"), QByteArray("qkvm_session=") + now);
    }

    // The second re-check of the outside review of 0.2.1, r3.2: a QKVM that takes a display link says `ok`, and gives
    // the screen's session, always, where the question carries none; and this one carries none, whatever session this
    // PC had for the server before (a QKVM gives no new one where the question carries the screen's own, and that one
    // was taken where it was another's). A yes without the session, or that does not say ok, was said by something
    // else: no session is taken, contact is lost, and it is told as an answer not understood. Before, the session this
    // PC had went on, shown as a screen's. So is a yes that gives two sessions, one of them for another path (which is
    // the screen's is not known: before, the last was taken), and one whose account cannot be read at all (before,
    // contact went on, and the session this PC had with it): the third re-check of the outside review of 0.2.1, t3.2
    // and t3.3. The session this PC had is let go of with each (the fourth re-check, of t3.3: it went with the next
    // call). An ending of a session of that name beside its own (a proxy's, for another path) gives none, and the
    // answer is a QKVM's (the fourth re-check, u3.2: it was counted as a second, and refused). One for another path is
    // not the server's, which gives its own for the whole of it: alone, or beside an ending of the server's, the answer
    // gives none (the fifth re-check, v3.4: the other path's was taken).
    void aDisplayLinkAnswerWithoutItsSessionOrNotOkIsNoWordOfAQkvm()
    {
        QFETCH(const QList<QByteArray>, cookies);
        QFETCH(const QByteArray, ok);
        QFETCH(const QByteArray, user);
        QFETCH(const bool, taken);
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": "0.4.0", "api": ["v1"]})"};
            }
            if (asked.path == "/api/v1/display") {
                return Answered{200, R"({"ok": )" + ok + (user.isEmpty() ? QByteArray() : R"(, "user": )" + user) + "}",
                                "application/json", cookies};
            }
            return Answered{200, R"({"interval": 1, "devices": []})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("before1");
        const base::Result<core::Account> screen =
            answerTo<core::Account>([&](const auto& done) { client.openDisplay("qkvm_" + QByteArray(43, 'k'), done); });
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/display"));
        QVERIFY2(!server.asked[0].headers.contains("cookie"), server.asked[0].headers.value("cookie").constData());
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
        if (taken) {
            QVERIFY2(screen.ok(), screen.ok() ? "" : screen.error().message.c_str());
            QCOMPARE(client.session(), QByteArray("shown1"));
            QCOMPARE(server.asked.size(), 2);
            QCOMPARE(server.asked[1].headers.value("cookie"), QByteArray("qkvm_session=shown1"));
            return;
        }
        QVERIFY(!screen.ok());
        QCOMPARE(screen.error().code, std::string("bad_answer"));
        // (The session this PC had, "before1", is let go of as well: the fourth re-check of the outside review of
        // 0.2.1, of t3.3.)
        QCOMPARE(client.session(), QByteArray());
        QCOMPARE(server.asked.size(), 3);
        QCOMPARE(server.asked[1].path, QByteArray("/healthz"));
        QVERIFY2(!server.asked[2].headers.contains("cookie"), server.asked[2].headers.value("cookie").constData());
    }

    // The fourth re-check of the outside review of 0.2.1, of n3.8: a server's "moved", its word from 0.3.2 on for a
    // change of media of another machine than the one at the tile, has the wall asked for again, as its
    // "machine_changed" and a refusal here do (it had none asked).
    void aServersMovedHasTheWallAskedForAgain()
    {
        StandIn server([](const Asked& asked) {
            if (asked.path.startsWith("/api/v1/devices/a/media")) {
                return Answered{409, R"({"code": "moved", "message": "Another machine is at this tile now."})"};
            }
            return Answered{200, R"({"ok": true})"};
        });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        int wallAgain = 0;
        connect(&client, &core::ServerClient::wallToAskAgain, &client, [&] { ++wallAgain; });
        const QString listed = u"l-7f3a"_s;
        core::MediaMount mount;
        mount.image = u"x.iso"_s;
        mount.machine = u"Build server"_s;
        mount.listed = listed;
        QStringList codes;
        const auto note = [&codes](const auto& answer) {
            codes.append(QString::fromStdString(answer.ok() ? "went" : answer.error().code));
        };
        note(answerTo<core::MediaDone>([&](const auto& done) { client.mountMedia(u"a"_s, mount, done); }));
        note(answerTo<core::MediaDone>(
            [&](const auto& done) { client.unmountMedia(u"a"_s, u"x.iso"_s, u"Build server"_s, listed, done); }));
        note(answerTo<core::MediaDone>(
            [&](const auto& done) { client.deleteMedia(u"a"_s, u"x.iso"_s, u"Build server"_s, listed, done); }));
        auto image = std::make_unique<QBuffer>();
        image->setData(QByteArray(100, 'x'));
        image->open(QIODevice::ReadOnly);
        note(answerTo<core::MediaUploaded>([&](const auto& done) {
            static_cast<void>(
                client.uploadMedia(u"a"_s, u"x.iso"_s, u"Build server"_s, listed, std::move(image), done));
        }));
        QCOMPARE(codes, QStringList(4, u"moved"_s));
        QTRY_COMPARE(wallAgain, 4);
    }

    void aDisplayLinkThatWasTakenBackIsToldInTheServersWords()
    {
        StandIn server([](const Asked&) {
            return Answered{
                401,
                R"({"code": "bad_key", "message": "This display link is not valid any more. Ask an admin for a new one."})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Account> screen =
            answerTo<core::Account>([&](const auto& done) { client.openDisplay("qkvm_" + QByteArray(43, 'k'), done); });
        QVERIFY(!screen.ok());
        QCOMPARE(screen.error().code, std::string("bad_key"));
        QCOMPARE(screen.error().message,
                 std::string("This display link is not valid any more. Ask an admin for a new one."));
    }

    void aWrongPasswordIsToldInTheServersWords()
    {
        StandIn server(
            [](const Asked&) { return Answered{401, R"({"code": "bad_password", "message": "Wrong password"})"}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Account> account =
            answerTo<core::Account>([&](const auto& done) { client.signIn({}, u"wrong"_s, {}, false, done); });
        QVERIFY(!account.ok());
        QCOMPARE(account.error().code, std::string("bad_password"));
        QCOMPARE(account.error().message, std::string("Wrong password"));
    }

    void aSessionThatIsGoneIsToldAsThat()
    {
        StandIn server(
            [](const Asked&) { return Answered{401, R"({"code": "unauthorized", "message": "Sign in first"})"}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string(core::ServerClient::signedOut));
    }

    void aServerThatAsksForAWindowsSignOnGetsNone_data()
    {
        QTest::addColumn<QByteArray>("way");
        QTest::addColumn<bool>("keepsLines");
        QTest::newRow("NTLM") << "NTLM"_ba << false;
        QTest::newRow("NTLM, on a line that is kept") << "NTLM"_ba << true;
        QTest::newRow("Negotiate") << "Negotiate"_ba << false;
        QTest::newRow("Negotiate, on a line that is kept") << "Negotiate"_ba << true;
        QTest::newRow("a name and a password") << "Basic realm=qkvm"_ba << true;
    }

    void aServerThatAsksForAWindowsSignOnGetsNone()
    {
        // Asked to sign on in some ways, Qt would answer by itself with the account of whoever is
        // signed in to Windows, and send the question again, the session it carries included.
        QFETCH(QByteArray, way);
        QFETCH(bool, keepsLines);
        StandIn server([&way](const Asked& asked) {
            return Answered{401,
                            asked.path == "/api/v1/login" ? R"({"code": "bad_password", "message": "Wrong password"})"
                                                          : R"({"code": "unauthorized", "message": "Sign in first"})",
                            "application/json",
                            {"WWW-Authenticate: " + way}};
        });
        server.keepsLines = keepsLines;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        // An ordinary call is asked once, and ends as the 401 it is: the session is gone.
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QTest::qWait(300); // (a second asking would have arrived by now)
        QCOMPARE(server.count("/api/v1/wall"), 1);
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string(core::ServerClient::signedOut));
        // So is a sign-in, which ends as the server's refusal of it, in the server's words.
        const base::Result<core::Account> account =
            answerTo<core::Account>([&](const auto& done) { client.signIn(u"anna"_s, u"wrong"_s, {}, false, done); });
        QTest::qWait(300);
        QCOMPARE(server.count("/api/v1/login"), 1);
        QVERIFY(!account.ok());
        QCOMPARE(account.error().code, std::string("bad_password"));
        QCOMPARE(account.error().message, std::string("Wrong password"));
        // And nothing that went out carried a sign-on of Qt's making.
        QCOMPARE(server.asked.size(), 2);
        for (const Asked& one : std::as_const(server.asked)) {
            QVERIFY(!one.headers.contains("authorization"));
        }
    }

    void aPictureComesWithWhetherTheMachineSendsOne()
    {
        const QByteArray jpeg = QByteArray::fromHex("ffd8ffe000104a464946") + QByteArray(2000, 'x');
        StandIn server([&](const Asked&) { return Answered{200, jpeg, "image/jpeg", {"X-KVM-Signal: 0"}}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Snapshot> picture =
            answerTo<core::Snapshot>([&](const auto& done) { client.askSnapshot(u"a b/c"_s, 480, 0.5, {}, done); });
        QVERIFY(picture.ok());
        QCOMPARE(picture.value().picture, jpeg);
        QVERIFY(!picture.value().signal);
        // The machine's name cannot reach into the address, whatever is in it.
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/devices/a%20b%2Fc/snapshot?w=480&age=0.50"));
    }

    // b5: a still kept between sessions comes with its age, which the tile says.
    void aStillComesWithHowOldItIs()
    {
        const QByteArray jpeg = aJpeg();
        StandIn server([&](const Asked& asked) {
            return asked.path.contains("/devices/amt/")
                       ? Answered{200, jpeg, "image/jpeg", {"X-KVM-Signal: 1", "X-KVM-Still: 1", "X-KVM-Age: 137"}}
                       : Answered{200, jpeg, "image/jpeg", {"X-KVM-Signal: 1"}};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Snapshot> still =
            answerTo<core::Snapshot>([&](const auto& done) { client.askSnapshot(u"amt"_s, 480, 0.5, {}, done); });
        QVERIFY(still.ok());
        QVERIFY(still.value().still);
        QCOMPARE(still.value().ageSeconds, std::optional<int>(137));
        const base::Result<core::Snapshot> live =
            answerTo<core::Snapshot>([&](const auto& done) { client.askSnapshot(u"kvm"_s, 480, 0.5, {}, done); });
        QVERIFY(live.ok());
        QVERIFY(!live.value().still);
        QVERIFY(!live.value().ageSeconds.has_value());
    }

    // b5: a PC with Intel AMT is put in another view by its own call, and the server's word for the
    // view it is in now is what comes back; a token's 403 is the server's refusal, said as it is.
    void aPcIsPutInAnotherViewByItsOwnCall()
    {
        StandIn server([](const Asked& asked) {
            if (asked.path.contains("/devices/tok/")) {
                return Answered{403,
                                R"({"code": "not_allowed", "message": "A token does not change how a tile is set."})"};
            }
            return Answered{200, R"({"ok": true, "amt_view": "health"})"};
        });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        // (With the PC its tile was at: one that names none goes to no server, ServerClient.)
        const base::Result<QString> done =
            answerTo<QString>([&](const auto& told) { client.setView(u"a b/c"_s, u"health"_s, itsMark(), told); });
        QVERIFY(done.ok());
        QCOMPARE(done.value(), u"health"_s);
        QCOMPARE(server.asked.size(), 1);
        QCOMPARE(server.asked[0].method, QByteArray("PUT"));
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/devices/a%20b%2Fc/view"));
        QCOMPARE(server.asked[0].headers.value("x-qkvm"), QByteArray("1"));
        QCOMPARE(server.asked[0].headers.value("cookie"), QByteArray("qkvm_session=s1"));
        QCOMPARE(QJsonDocument::fromJson(server.asked[0].body).object(),
                 (QJsonObject{{u"view"_s, u"health"_s}, {u"target"_s, itsMark()}}));
        const base::Result<QString> refused =
            answerTo<QString>([&](const auto& told) { client.setView(u"tok"_s, u"live"_s, itsMark(), told); });
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("not_allowed"));
        QCOMPARE(refused.error().message, std::string("A token does not change how a tile is set."));
    }

    // 0.6.0: a two-factor code typed for a KVM of the server's goes to its own route once, with the KVM its tile was
    // at, and is told in the server's words; after an answer that was none, that the code may have been used; and where
    // the tile is at another by then the wall is asked for again.
    void aTwoFactorCodeGoesOnceAndIsToldInTheServersWords()
    {
        int status = 200;
        QByteArray answer = R"({"ok": true})"_ba;
        bool hangsUp = false;
        StandIn server([&](const Asked&) {
            Answered said{status, answer};
            said.hangUp = hangsUp;
            return said;
        });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        int wallAgain = 0;
        connect(&client, &core::ServerClient::wallToAskAgain, &client, [&] { ++wallAgain; });
        const auto type = [&](const QString& code) {
            return answerTo<void>(
                [&](const auto& told) { client.typeCode(u"a b/c"_s, code, itsMark(), QString(), told); });
        };
        QVERIFY(type(u"123456"_s).ok());
        QCOMPARE(server.asked.size(), 1);
        QCOMPARE(server.asked[0].method, QByteArray("POST"));
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/devices/a%20b%2Fc/code"));
        QCOMPARE(server.asked[0].headers.value("cookie"), QByteArray("qkvm_session=s1"));
        QCOMPARE(QJsonDocument::fromJson(server.asked[0].body).object(),
                 (QJsonObject{{u"code"_s, u"123456"_s}, {u"target"_s, itsMark()}}));
        struct Refusal {
            int status;
            const char* code;
            const char* said;
        };
        for (const Refusal& one :
             {Refusal{422, "code_refused", "The KVM did not take it."},
              Refusal{429, "rate_limited", "No more are sent."}, Refusal{409, "busy", "Another code is being tried."},
              Refusal{503, "no_sign_in", "No code is sent."},
              Refusal{504, "timeout", "The code may have been used: type the next one."},
              Refusal{502, "cert_mismatch", "Another certificate."},
              Refusal{403, "not_allowed", "Not for a viewer."}}) {
            status = one.status;
            answer = QByteArray(R"({"code": ")") + one.code + R"(", "message": ")" + one.said + "\"}";
            const base::Result<void> refused = type(u"123456"_s);
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string(one.code));
            QCOMPARE(refused.error().message, std::string(one.said));
        }
        QCOMPARE(wallAgain, 0);
        status = 409;
        answer = R"({"code": "machine_changed", "message": "Another KVM is there now."})"_ba;
        QCOMPARE(type(u"123456"_s).error().code, std::string("machine_changed"));
        QTRY_COMPARE(wallAgain, 1);
        // No answer of the server's, though the question went: the code may have been used, and it is never sent again.
        hangsUp = true;
        const qsizetype before = server.asked.size();
        const base::Result<void> none = type(u"123456"_s);
        QCOMPARE(none.error().code, std::string(core::ServerClient::unreachable));
        QVERIFY(none.error().message.ends_with(" The code may have been used: type the next one."));
        QVERIFY(!QString::fromStdString(none.error().message).contains(u"123456"_s));
        QCOMPARE(std::ranges::count_if(server.asked.mid(before),
                                       [](const Asked& one) { return one.path.endsWith("/code"); }),
                 1);
    }

    // 0.4.0: what is asked of a machine goes with what its question was shown for (the machine its tile was at, and of
    // keys the computer on screen), and where the server sent nothing since that is so no longer (409 machine_changed,
    // input_changed), it is told in the server's words, as a refusal, and whoever keeps the wall is told to ask for the
    // wall, or how the machines are, again; never anything else.
    void aRefusalForAnotherMachineOrComputerHasTheWallOrItsStatusAskedAgain()
    {
        const QString mark = u"9f86d081884c7d659a2feaa0c55ad015"_s;
        QByteArray code;
        StandIn server([&](const Asked& asked) {
            if (!code.isEmpty()) {
                return Answered{409, "{\"code\": \"" + code +
                                         "\", \"message\": \"NAS is not as you saw it. Nothing was sent: look at it "
                                         "again.\"}"};
            }
            return asked.method == "PUT" ? Answered{200, R"({"ok": true, "amt_view": "health"})"}
                                         : Answered{200, R"({"ok": true, "note": null})"};
        });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        int wallAgain = 0;
        int statusAgain = 0;
        connect(&client, &core::ServerClient::wallToAskAgain, &client, [&] { ++wallAgain; });
        connect(&client, &core::ServerClient::statusToAskAgain, &client, [&] { ++statusAgain; });
        core::Action keys = core::Action::press(u"ShiftLeft"_s);
        keys.target = mark;
        keys.input = 1;
        const auto act = [&] {
            return answerTo<core::Done>([&](const auto& told) { client.act(u"kvm"_s, keys, told); });
        };
        QVERIFY(act().ok());
        QCOMPARE(
            QJsonDocument::fromJson(server.asked.constLast().body).object(),
            (QJsonObject{{u"action"_s, u"keys"_s}, {u"keys"_s, u"ShiftLeft"_s}, {u"target"_s, mark}, {u"input"_s, 1}}));
        QCOMPARE(wallAgain, 0);
        QCOMPARE(statusAgain, 0);

        code = "machine_changed";
        const base::Result<core::Done> moved = act();
        QVERIFY(!moved.ok());
        QCOMPARE(moved.error().code, std::string("machine_changed"));
        QCOMPARE(moved.error().message, std::string("NAS is not as you saw it. Nothing was sent: look at it again."));
        // Nothing was sent: a refusal, which is not offered as "may have been done".
        QVERIFY(!client.mayHaveBeenDone(u"kvm"_s, moved.error()));
        QTRY_COMPARE(wallAgain, 1);
        QCOMPARE(statusAgain, 0);

        code = "input_changed";
        const base::Result<core::Done> otherInput = act();
        QCOMPARE(otherInput.error().code, std::string("input_changed"));
        QVERIFY(!client.mayHaveBeenDone(u"kvm"_s, otherInput.error()));
        QTRY_COMPARE(statusAgain, 1);
        QCOMPARE(wallAgain, 1);

        // A PC's view goes with the PC its tile was at; and is refused alike.
        code.clear();
        QVERIFY(answerTo<QString>([&](const auto& told) { client.setView(u"amt"_s, u"health"_s, mark, told); }).ok());
        QCOMPARE(QJsonDocument::fromJson(server.asked.constLast().body).object(),
                 (QJsonObject{{u"view"_s, u"health"_s}, {u"target"_s, mark}}));
        code = "machine_changed";
        const base::Result<QString> view =
            answerTo<QString>([&](const auto& told) { client.setView(u"amt"_s, u"health"_s, mark, told); });
        QCOMPARE(view.error().code, std::string("machine_changed"));
        QTRY_COMPARE(wallAgain, 2);

        // Any other refusal says nothing of the wall.
        code = "busy";
        QCOMPARE(act().error().code, std::string("busy"));
        code = "changed";
        QCOMPARE(act().error().code, std::string("changed"));
        QTest::qWait(100);
        QCOMPARE(wallAgain, 2);
        QCOMPARE(statusAgain, 1);
    }

    // b7: the picture that set off an alert is asked for by its machine and its stamp, and is one only
    // where it says it is a picture and begins as one; once it is kept no more, the server says so; a
    // stamp that is not of the server's shape is not asked for at all.
    void anAlertsPictureIsAskedForByItsStamp()
    {
        StandIn server([&](const Asked& asked) {
            if (asked.path.endsWith("/alert-picture/17")) {
                return Answered{200, aJpeg(), "image/jpeg"};
            }
            if (asked.path.endsWith("/alert-picture/18")) {
                return Answered{200, "<html>a page</html>", "text/html"};
            }
            return Answered{404, R"({"code": "no_picture", "message": "That picture is no longer kept"})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const auto ask = [&](const QString& stamp) {
            return answerTo<QByteArray>([&](const auto& done) { client.askAlertPicture(u"a b/c"_s, stamp, done); });
        };
        const base::Result<QByteArray> picture = ask(u"17"_s);
        QVERIFY(picture.ok());
        QCOMPARE(picture.value(), aJpeg());
        QCOMPARE(server.asked.size(), 1);
        QCOMPARE(server.asked[0].method, QByteArray("GET"));
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/devices/a%20b%2Fc/alert-picture/17"));
        QCOMPARE(server.asked[0].headers.value("cookie"), QByteArray("qkvm_session=s1"));
        const base::Result<QByteArray> gone = ask(u"19"_s);
        QVERIFY(!gone.ok());
        QCOMPARE(gone.error().code, std::string("no_picture"));
        for (const QString& stamp : {u"../17"_s, u"17?w=1"_s, u""_s, u"12345678901234567"_s, u"1 7"_s}) {
            const base::Result<QByteArray> refused = ask(stamp);
            QVERIFY2(!refused.ok(), qPrintable(stamp));
        }
        QCOMPARE(server.asked.size(), 2);
        const base::Result<QByteArray> page = ask(u"18"_s);
        QVERIFY(!page.ok());
        QCOMPARE(page.error().code, std::string("bad_answer"));
    }

    void somethingIsAskedOfAMachine()
    {
        StandIn server([](const Asked&) { return Answered{200, R"({"ok": true, "note": "already on"})"}; });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const base::Result<core::Done> done = answerTo<core::Done>([&](const auto& told) {
            client.act(u"a b/c"_s, atItsTile(core::Action::press(u"ControlLeft,AltLeft,Delete"_s)), told);
        });
        QVERIFY(done.ok());
        QCOMPARE(done.value().note, u"already on"_s);
        QCOMPARE(server.asked.size(), 1);
        QCOMPARE(server.asked[0].method, QByteArray("POST"));
        // The machine's name cannot reach into the address, whatever is in it.
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/devices/a%20b%2Fc/actions"));
        // What makes the server take a change at all, and who asks.
        QCOMPARE(server.asked[0].headers.value("x-qkvm"), QByteArray("1"));
        QCOMPARE(server.asked[0].headers.value("content-type"), QByteArray("application/json"));
        QCOMPARE(server.asked[0].headers.value("cookie"), QByteArray("qkvm_session=s1"));
        QCOMPARE(QJsonDocument::fromJson(server.asked[0].body).object(),
                 (QJsonObject{{u"action"_s, u"keys"_s},
                              {u"keys"_s, u"ControlLeft,AltLeft,Delete"_s},
                              {u"target"_s, itsMark()}}));
    }

    // b11: a line the server kept is not used once it has been idle long enough for the server to be closing it: the
    // server's own keep-alive is five seconds (uvicorn's, which qKVM keeps), and an action sent on such a line just as
    // the server closed it never reached it (the joint run, 0.3.0: "qKVM could not be reached", a press lost). The
    // stand-in here closes a kept line on the next question once it was idle three seconds, which is the race made
    // sure of. What only asks is kept on one line, and after that idle time goes on another, as a question that
    // arrives: not taken for contact lost (no look at what answers there).
    void aLineKeptIdleUntilTheServerMayBeClosingItIsNotUsed()
    {
        StandIn server(emptyWall);
        server.keepsLines = true;
        server.forgetsIdleAfterMs = 3000;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const auto look = [&] { return answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }); };
        QVERIFY(look().ok());
        QVERIFY(look().ok());
        QCOMPARE(server.lines, 1);
        QTest::qWait(3500);
        const base::Result<core::Wall> after = look();
        QVERIFY2(after.ok(), after ? "" : after.error().message.c_str());
        QCOMPARE(server.forgotten, 0);
        QCOMPARE(server.count("/healthz"), 0);
        QCOMPARE(server.count("/api/v1/wall"), 3);
        QCOMPARE(server.lines, 2);
    }

    // b11: what changes something goes on a line of its own, every time: never on a line the client kept (one idle
    // past the server's keep-alive among them), and on none another question comes on. Each arrives once.
    void aChangeGoesOnALineOfItsOwnEveryTime()
    {
        StandIn server([](const Asked& asked) {
            return asked.path == "/api/v1/wall" ? emptyWall(asked) : Answered{200, R"({"ok": true, "note": null})"};
        });
        server.keepsLines = true;
        server.forgetsIdleAfterMs = 3000;
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const auto press = [&] {
            return answerTo<core::Done>(
                [&](const auto& told) { client.act(u"pc"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told); });
        };
        QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        QVERIFY(press().ok());
        QVERIFY(press().ok());
        QTest::qWait(3500);
        const base::Result<core::Done> after = press();
        QVERIFY2(after.ok(), after ? "" : after.error().message.c_str());
        QCOMPARE(server.forgotten, 0);
        QCOMPARE(server.count("/api/v1/devices/pc/actions"), 3);
        QSet<int> lines;
        for (const Asked& one : std::as_const(server.asked)) {
            lines.insert(one.line);
        }
        QCOMPARE(lines.size(), server.asked.size());
    }

    // The LOW of beta 2's review: every manager of Qt's for HTTP speaks on a thread of its own, and its end waits up to
    // five seconds for that thread, which Windows may hold (below). A line made for one question ends a turn after its
    // answer, and not on the interface thread (network_end.h). (Over HTTPS. In the clear the line is the program's own,
    // and is held to the same: test_core_server_hold's aLineEndsOffTheInterfaceThread.)
    void aLineMadeForOneQuestionEndsOffTheInterfaceThread()
    {
        // (Its answer held until its line is found: an action goes once the server's word of what it is came, asked
        // right before it, and its line is made then.)
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        StandIn server(
            [held](const Asked& /*asked*/) {
                Answered done{200, R"({"ok": true, "note": null})"};
                done.held = held;
                return done;
            },
            tls("first"));
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setKnownCertificate(sha256Of("first"));
        client.setSession("s1");
        QList<base::Result<core::Done>> told;
        client.act(u"pc"_s, atItsTile(core::Action::plain(u"atx_power"_s)),
                   [&told](const base::Result<core::Done>& done) { told.append(done); });
        QTRY_COMPARE(client.findChildren<QNetworkAccessManager*>().size(), 1);
        const QList<QNetworkAccessManager*> lines = client.findChildren<QNetworkAccessManager*>();
        std::atomic<QThread*> endedOn{nullptr};
        connect(lines.constFirst(), &QObject::destroyed, [&endedOn] { endedOn = QThread::currentThread(); });
        held->store(false);
        QTRY_COMPARE(told.size(), 1);
        QVERIFY2(told.constFirst().ok(), told.constFirst() ? "" : told.constFirst().error().message.c_str());
        QTRY_VERIFY(endedOn.load() != nullptr);
        QVERIFY(endedOn.load() != QThread::currentThread());
        QVERIFY(client.findChildren<QNetworkAccessManager*>().isEmpty());
    }

    // And the client's own end, with a look on its own lines and a change on a line of its own (the wall's order: an
    // action asks first, on those lines, what the server is), each being let in,
    // their certificate being judged, and Windows fetching that certificate's signer from an address that does not
    // answer (an AIA fetch on a PC without internet): both threads are held, and the interface thread was held with
    // them, five seconds for each, as the client ended. It is not.
    void aClientThatEndsWhileWindowsFetchesASignerDoesNotHoldTheInterfaceThread()
    {
        // (This program's own certificate and ports: signer_far_away.h.)
        const auto& stalls = core::testing::stallsOfTheClient;
        const core::testing::SignerFarAway far(stalls);
        QVERIFY2(far.isListening(), qPrintable(far.said()));
        const core::testing::TlsDoorElsewhere door(tls(stalls.name));
        QVERIFY(door.speaksWindowsOwnTls());
        auto client = std::make_unique<core::ServerClient>();
        QVERIFY(client->setAddress(door.address()).ok());
        client->setSession("s1");
        client->askWall([](const base::Result<core::Wall>& /*wall*/) {});
        client->arrange({u"pc"_s}, [](const base::Result<QStringList>& /*order*/) {});
        // Their lines' certificate judged: Windows fetches the signer from where the certificate says, for this program
        // here, on each of the two lines, and waits on both as the client ends.
        QVERIFY2(QTest::qWaitFor([&far] { return far.asked() >= 2; }, 60'000),
                 qPrintable(u"Windows did not ask for the signer here for both lines: "_s + far.said()));
        QVERIFY2(far.waitedOn() >= 2, qPrintable(far.said()));
        const core::testing::Stillness still;
        client.reset();
        QTest::qWait(6000);
        QVERIFY2(still.longestMs() < 1000,
                 qPrintable(
                     u"The interface thread was held still for %1 ms (%2)."_s.arg(still.longestMs()).arg(far.said())));
        // (And Windows still waited on both all through: what was measured is an end while their threads were held.)
        QVERIFY2(far.waitedOn() >= 2, qPrintable(far.said()));
        QVERIFY2(far.reached() == 0, qPrintable(far.said())); // (nothing of this program's reached it: 2-C1)
        qInfo("%s", qPrintable(far.said()));
    }

    // What whoever asked is told where another qKVM is named while their question is out to the last one: once, and
    // this. (Pinned on 2026-11-11 as it was told while Qt's clearConnectionCache ended the client's lines there, before
    // they were ended another way: it stays so.)
    void aQuestionOutWhenAnotherServerIsNamedIsToldOnce()
    {
        StandIn server([](const Asked& /*asked*/) {
            Answered never;
            never.never = true;
            return never;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        QList<base::Result<core::Wall>> told;
        client.askWall([&told](const base::Result<core::Wall>& wall) { told.append(wall); });
        QTRY_COMPARE(server.asked.size(), 1);
        const core::testing::NobodyThere nobody;
        QVERIFY(client.setAddress(nobody.address()).ok());
        // Not there and then: whoever is told may ask again at once, of the server named by then.
        QCOMPARE(told.size(), 0);
        QTRY_COMPARE(told.size(), 1);
        QTest::qWait(1000);
        const QString notAsPinned = toldTheirLinesEnded(told);
        QVERIFY2(notAsPinned.isEmpty(), qPrintable(notAsPinned));
        // And it was not asked of the last one again.
        QCOMPARE(server.asked.size(), 1);
    }

    // And where the certificate the server is known by changes.
    void aQuestionOutWhenTheCertificateChangesIsToldOnce()
    {
        StandIn server(
            [](const Asked& /*asked*/) {
                Answered never;
                never.never = true;
                return never;
            },
            tls("first"));
        QVERIFY(server.isListening());
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setKnownCertificate(sha256Of("first"));
        client.setSession("s1");
        QList<base::Result<core::Wall>> told;
        client.askWall([&told](const base::Result<core::Wall>& wall) { told.append(wall); });
        QTRY_COMPARE(server.asked.size(), 1);
        client.setKnownCertificate(sha256Of("second"));
        // Not there and then: whoever is told may ask again at once, under the rule there is by then.
        QCOMPARE(told.size(), 0);
        QTRY_COMPARE(told.size(), 1);
        QTest::qWait(1000);
        const QString notAsPinned = toldTheirLinesEnded(told, true);
        QVERIFY2(notAsPinned.isEmpty(), qPrintable(notAsPinned));
        // And nothing more of it reached the server, under either rule.
        QCOMPARE(server.asked.size(), 1);
    }

    // Nothing of a line to a server named before is used once another was named, nor when it is named again.
    void aLineToAServerNamedBeforeIsNotUsedWhenItIsNamedAgain()
    {
        StandIn server(emptyWall);
        server.keepsLines = true;
        StandIn other(emptyWall);
        core::ServerClient client;
        const auto look = [&] { return answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }); };
        QVERIFY(client.setAddress(server.address()).ok());
        QVERIFY(look().ok());
        QCOMPARE(server.lines, 1);
        QVERIFY(client.setAddress(other.address()).ok());
        QVERIFY(look().ok());
        QVERIFY(client.setAddress(server.address()).ok());
        QVERIFY(look().ok());
        QCOMPARE(server.asked.size(), 2);
        QCOMPARE(server.lines, 2);
    }

    // Nor is a line opened under one certificate rule used under another.
    void aLineKeptUnderOneCertificateIsNotUsedUnderAnother()
    {
        StandIn server(emptyWall, tls("first"));
        QVERIFY(server.isListening());
        server.keepsLines = true;
        core::ServerClient client;
        const auto look = [&] { return answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }); };
        QVERIFY(client.setAddress(server.address()).ok());
        client.setKnownCertificate(sha256Of("first"));
        const base::Result<core::Wall> known = look();
        QVERIFY2(known.ok(), known ? "" : known.error().message.c_str());
        QCOMPARE(server.asked.size(), 1);
        client.setKnownCertificate(sha256Of("second"));
        const base::Result<core::Wall> other = look();
        QVERIFY(!other.ok());
        QCOMPARE(other.error().code, std::string(core::ServerClient::certificateChanged));
        QCOMPARE(server.asked.size(), 1);
    }

    // Another qKVM named while a look is out to the last one, its line being let in, its certificate judged, and
    // Windows fetching that certificate's signer from an address that does not answer (an AIA fetch on a PC without
    // internet): Qt's clearConnectionCache ended the client's lines there, and waited five seconds for the thread they
    // were spoken on, which Windows held, on the interface thread. It does not: they end with their manager off the
    // interface thread, and the client speaks on new ones.
    void anotherServerNamedWhileWindowsFetchesASignerDoesNotHoldTheInterfaceThread()
    {
        // (This case's own certificate and ports: signer_far_away.h.)
        const auto& stalls = core::testing::stallsOfAnotherServer;
        const core::testing::SignerFarAway far(stalls);
        QVERIFY2(far.isListening(), qPrintable(far.said()));
        const core::testing::TlsDoorElsewhere door(tls(stalls.name));
        QVERIFY(door.speaksWindowsOwnTls());
        core::ServerClient client;
        QVERIFY(client.setAddress(door.address()).ok());
        client.setSession("s1");
        QList<base::Result<core::Wall>> told;
        client.askWall([&told](const base::Result<core::Wall>& wall) { told.append(wall); });
        QVERIFY2(QTest::qWaitFor([&far] { return far.asked() > 0; }, 60'000),
                 qPrintable(u"Windows did not ask for the signer here for this program: "_s + far.said()));
        QVERIFY2(far.waitedOn() > 0, qPrintable(far.said()));
        const core::testing::NobodyThere nobody;
        const core::testing::Stillness still;
        QVERIFY(client.setAddress(nobody.address()).ok());
        QTest::qWait(6000);
        QVERIFY2(still.longestMs() < 1000,
                 qPrintable(
                     u"The interface thread was held still for %1 ms (%2)."_s.arg(still.longestMs()).arg(far.said())));
        QVERIFY2(far.waitedOn() > 0, qPrintable(far.said()));
        // And whoever asked was told, once, as where Windows held nothing.
        const QString notAsPinned = toldTheirLinesEnded(told);
        QVERIFY2(notAsPinned.isEmpty(), qPrintable(notAsPinned));
        QVERIFY2(far.reached() == 0, qPrintable(far.said())); // (nothing of this program's reached it: 2-C1)
        qInfo("%s", qPrintable(far.said()));
    }

    // And the certificate the server is known by changed meanwhile: the same.
    void anotherCertificateWhileWindowsFetchesASignerDoesNotHoldTheInterfaceThread()
    {
        // (This case's own certificate and ports: signer_far_away.h.)
        const auto& stalls = core::testing::stallsOfAnotherCertificate;
        const core::testing::SignerFarAway far(stalls);
        QVERIFY2(far.isListening(), qPrintable(far.said()));
        const core::testing::TlsDoorElsewhere door(tls(stalls.name));
        QVERIFY(door.speaksWindowsOwnTls());
        core::ServerClient client;
        QVERIFY(client.setAddress(door.address()).ok());
        client.setSession("s1");
        QList<base::Result<core::Wall>> told;
        client.askWall([&told](const base::Result<core::Wall>& wall) { told.append(wall); });
        QVERIFY2(QTest::qWaitFor([&far] { return far.asked() > 0; }, 60'000),
                 qPrintable(u"Windows did not ask for the signer here for this program: "_s + far.said()));
        QVERIFY2(far.waitedOn() > 0, qPrintable(far.said()));
        const core::testing::Stillness still;
        client.setKnownCertificate(sha256Of("first"));
        QTest::qWait(6000);
        QVERIFY2(still.longestMs() < 1000,
                 qPrintable(
                     u"The interface thread was held still for %1 ms (%2)."_s.arg(still.longestMs()).arg(far.said())));
        QVERIFY2(far.waitedOn() > 0, qPrintable(far.said()));
        // And whoever asked was told, once, as where Windows held nothing.
        const QString notAsPinned = toldTheirLinesEnded(told, true);
        QVERIFY2(notAsPinned.isEmpty(), qPrintable(notAsPinned));
        QVERIFY2(far.reached() == 0, qPrintable(far.said())); // (nothing of this program's reached it: 2-C1)
        qInfo("%s", qPrintable(far.said()));
    }

    // b11: a change on a line of its own is held to the server's certificate as every question is: known by the one it
    // shows, it arrives; known by another, or by none Windows trusts, nothing of it is sent, and why is said.
    void aChangeOnALineOfItsOwnKeepsTheCertificateRule()
    {
        StandIn server([](const Asked&) { return Answered{200, R"({"ok": true, "note": null})"}; }, tls("first"));
        QVERIFY(server.isListening());
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const auto press = [&] {
            return answerTo<core::Done>(
                [&](const auto& told) { client.act(u"pc"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told); });
        };
        const base::Result<core::Done> unknown = press();
        QVERIFY(!unknown.ok());
        QCOMPARE(unknown.error().code, std::string(core::ServerClient::certificateUnknown));
        QCOMPARE(server.asked.size(), 0);
        client.setKnownCertificate(sha256Of("first"));
        const base::Result<core::Done> known = press();
        QVERIFY2(known.ok(), known ? "" : known.error().message.c_str());
        QCOMPARE(server.asked.size(), 1);
        client.setKnownCertificate(sha256Of("second"));
        const base::Result<core::Done> other = press();
        QVERIFY(!other.ok());
        QCOMPARE(other.error().code, std::string(core::ServerClient::certificateChanged));
        QCOMPARE(server.asked.size(), 1);
        QCOMPARE(server.notHttp, 0);
    }

    // b11: and it carries the session, as every question does: the server takes it as whoever is signed in here.
    void aChangeOnALineOfItsOwnCarriesTheSession()
    {
        StandIn server([](const Asked& asked) {
            return asked.headers.value("cookie") == "qkvm_session=s1"
                       ? Answered{200, R"({"ok": true, "note": null})"}
                       : Answered{401, R"({"code": "unauthorized", "message": "Sign in first"})"};
        });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const base::Result<core::Done> done = answerTo<core::Done>(
            [&](const auto& told) { client.act(u"pc"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told); });
        QVERIFY2(done.ok(), done ? "" : done.error().message.c_str());
        QCOMPARE(server.asked.size(), 1);
    }

    // b11: nor is it sent somewhere else on a server's word: an answer that says "go there" is not followed.
    void aChangeOnALineOfItsOwnFollowsNoRedirect()
    {
        StandIn elsewhere([](const Asked&) { return Answered{200, R"({"ok": true, "note": null})"}; });
        const QByteArray there = "Location: " + elsewhere.address().toLatin1() + "/api/v1/devices/pc/actions";
        StandIn server([&there](const Asked&) { return Answered{307, {}, "text/plain", {there}}; });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const base::Result<core::Done> done = answerTo<core::Done>(
            [&](const auto& told) { client.act(u"pc"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told); });
        QVERIFY(!done.ok());
        QCOMPARE(server.asked.size(), 1);
        QTest::qWait(300);
        QCOMPARE(elsewhere.asked.size(), 0);
    }

    // b11: a run on many machines at once, each on a line of its own: each machine is asked exactly once.
    void manyChangesAtOnceAreEachSentOnce()
    {
        StandIn server([](const Asked&) { return Answered{200, R"({"ok": true, "note": null})"}; });
        server.keepsLines = true;
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        QList<base::Result<core::Done>> answers;
        constexpr int machines = 12;
        for (int at = 0; at < machines; ++at) {
            client.act(u"m%1"_s.arg(at), atItsTile(core::Action::plain(u"atx_reset"_s)),
                       [&answers](base::Result<core::Done> done) { answers.append(std::move(done)); });
        }
        QTRY_COMPARE_WITH_TIMEOUT(answers.size(), machines, 20'000);
        for (const auto& done : std::as_const(answers)) {
            QVERIFY2(done.ok(), done ? "" : done.error().message.c_str());
        }
        QTest::qWait(300);
        QCOMPARE(server.asked.size(), machines);
        for (int at = 0; at < machines; ++at) {
            QCOMPARE(server.count("/api/v1/devices/m" + QByteArray::number(at) + "/actions"), 1);
        }
    }

    // The same where the client has more than one line to the server, and keeps one of them busy: the other, idle as
    // long, is not used for a question that changes something either, which goes out on a line of its own. (Qt lets go
    // of a whole pool, never of one idle line while another is busy: a GET can still meet such a line, and is asked
    // anew.)
    void aLineOfSeveralKeptIdleUntilTheServerMayBeClosingItIsNotUsed()
    {
        StandIn server([](const Asked& asked) {
            Answered answer{200, R"({"ok": true, "note": null})"};
            if (asked.path.startsWith("/api/v1/devices/slow/")) {
                answer.afterMs = 700;
            }
            return answer;
        });
        server.keepsLines = true;
        server.forgetsIdleAfterMs = 3000;
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const auto act = [&](const QString& machine, QList<base::Result<core::Done>>& into) {
            client.act(machine, atItsTile(core::Action::plain(u"atx_power"_s)),
                       [&into](base::Result<core::Done> done) { into.append(std::move(done)); });
        };
        // Two at once: two lines.
        QList<base::Result<core::Done>> first;
        act(u"slow"_s, first);
        act(u"pc"_s, first);
        QTRY_COMPARE_WITH_TIMEOUT(first.size(), 2, 10'000);
        // (Of the two: the server's word of what it is, asked before them, goes on the client's own lines.)
        QSet<int> lines;
        for (const Asked& one : std::as_const(server.asked)) {
            lines.insert(one.line);
        }
        QCOMPARE(lines.size(), 2);
        // One line kept busy for longer than the server keeps an idle one, the other idle meanwhile.
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < 3500) {
            QList<base::Result<core::Done>> one;
            act(u"pc"_s, one);
            QTRY_COMPARE_WITH_TIMEOUT(one.size(), 1, 10'000);
            QVERIFY(one.first().ok());
            QTest::qWait(300);
        }
        // Then two at once again: the second goes beside the first, and not on a line the server may be closing.
        QList<base::Result<core::Done>> last;
        act(u"slow"_s, last);
        act(u"pc"_s, last);
        QTRY_COMPARE_WITH_TIMEOUT(last.size(), 2, 10'000);
        for (const auto& done : std::as_const(last)) {
            QVERIFY2(done.ok(), done ? "" : done.error().message.c_str());
        }
        QCOMPARE(server.forgotten, 0);
    }

    void theWallsOrderIsToldToTheServerWhichHandsItBackWhole()
    {
        // (The server puts the machines that were not named after those that were.)
        StandIn server([](const Asked&) { return Answered{200, R"({"ok": true, "ids": ["b", "a", "s"]})"}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const base::Result<QStringList> done =
            answerTo<QStringList>([&](const auto& told) { client.arrange({u"b"_s, u"a"_s}, told); });
        QVERIFY(done.ok());
        QCOMPARE(done.value(), (QStringList{u"b"_s, u"a"_s, u"s"_s}));
        QCOMPARE(server.asked.size(), 1);
        QCOMPARE(server.asked[0].method, QByteArray("PUT"));
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/wall/order"));
        // What makes the server take a change at all, and who asks.
        QCOMPARE(server.asked[0].headers.value("x-qkvm"), QByteArray("1"));
        QCOMPARE(server.asked[0].headers.value("content-type"), QByteArray("application/json"));
        QCOMPARE(server.asked[0].headers.value("cookie"), QByteArray("qkvm_session=s1"));
        QCOMPARE(QJsonDocument::fromJson(server.asked[0].body).object(),
                 (QJsonObject{{u"ids"_s, QJsonArray{u"b"_s, u"a"_s}}}));
    }

    void aRefusalToArrangeIsToldInTheServersWords()
    {
        StandIn server([](const Asked&) {
            return Answered{403, R"({"code": "forbidden", "message": "Only an admin can do that"})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<QStringList> done =
            answerTo<QStringList>([&](const auto& told) { client.arrange({u"a"_s}, told); });
        QVERIFY(!done.ok());
        QCOMPARE(done.error().code, std::string("forbidden"));
        QCOMPARE(done.error().message, std::string("Only an admin can do that"));
    }

    void aRefusalToDoItIsToldInTheServersWords()
    {
        StandIn server([](const Asked&) {
            return Answered{
                409,
                R"({"code": "busy", "message": "Something else is being done to NAS at this moment. Wait for it to finish."})"};
        });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Done> done = answerTo<core::Done>(
            [&](const auto& told) { client.act(u"nas"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told); });
        QVERIFY(!done.ok());
        QCOMPARE(done.error().code, std::string("busy"));
        QCOMPARE(done.error().message,
                 std::string("Something else is being done to NAS at this moment. Wait for it to finish."));
        // The server said no: nothing was done.
        QVERIFY(!client.mayHaveBeenDone(u"any"_s, done.error()));
    }

    void aMachineTheServerCannotReachIsARefusalAndNotAMissingAnswer()
    {
        // The server answers, and says that the machine did not: nothing was done there. The server's
        // word for that is not this program's finding that the server itself could not be reached.
        StandIn server([](const Asked&) {
            return Answered{502, R"({"code": "unreachable", "message": "Device is unreachable"})"};
        });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Done> done = answerTo<core::Done>(
            [&](const auto& told) { client.act(u"nas"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told); });
        QVERIFY(!done.ok());
        QCOMPARE(done.error().message, std::string("Device is unreachable"));
        QVERIFY(done.error().code != std::string(core::ServerClient::unreachable));
        QVERIFY(!client.mayHaveBeenDone(u"any"_s, done.error()));
    }

    void aServersWordIsNotTakenForWhatThisProgramFindsItself_data()
    {
        QTest::addColumn<QString>("word");
        QTest::newRow("a machine that is not reached") << u"unreachable"_s;
        QTest::newRow("signed out, in a word") << u"signed_out"_s;
        QTest::newRow("another certificate, in a word") << u"certificate_changed"_s;
        QTest::newRow("an unknown certificate, in a word") << u"certificate_unknown"_s;
        QTest::newRow("as this program writes: not reached") << QString::fromLatin1(core::ServerClient::unreachable);
        QTest::newRow("as this program writes: signed out") << QString::fromLatin1(core::ServerClient::signedOut);
        QTest::newRow("as this program writes: another certificate")
            << QString::fromLatin1(core::ServerClient::certificateChanged);
        QTest::newRow("as this program writes: an unknown certificate")
            << QString::fromLatin1(core::ServerClient::certificateUnknown);
    }

    void aServersWordIsNotTakenForWhatThisProgramFindsItself()
    {
        // That the server was not reached, that the session is gone, that the certificate is not the
        // server's: the program finds these itself, and much hangs on each. A refusal that merely
        // says one of them in its answer is a refusal like any other.
        QFETCH(QString, word);
        StandIn server([&word](const Asked&) {
            const QJsonObject said{{u"code"_s, word}, {u"message"_s, u"As the server says"_s}};
            return Answered{400, QJsonDocument(said).toJson(QJsonDocument::Compact)};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().message, std::string("As the server says"));
        for (const char* own : {core::ServerClient::unreachable, core::ServerClient::signedOut,
                                core::ServerClient::certificateChanged, core::ServerClient::certificateUnknown}) {
            QVERIFY2(wall.error().code != std::string(own), own);
        }
        QVERIFY(!client.mayHaveBeenDone(u"any"_s, wall.error()));
    }

    void noAnswerToWhatWasAskedIsNoRefusal()
    {
        // The line falls dead when the question has gone out: whether the machine did it nobody knows.
        StandIn silent([](const Asked&) {
            Answered none;
            none.hangUp = true;
            return none;
        });
        silent.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(silent.address()).ok());
        const base::Result<core::Done> done = answerTo<core::Done>(
            [&](const auto& told) { client.act(u"nas"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told); });
        QVERIFY(!done.ok());
        QVERIFY(client.mayHaveBeenDone(u"any"_s, done.error()));
        // And it was asked once: a power button is not pressed again because the first press was not
        // answered.
        QTest::qWait(300);
        QCOMPARE(silent.asked.size(), 1);

        // The server's own word for having lost sight of it on the way to the machine.
        StandIn lost([](const Asked&) {
            return Answered{504,
                            R"({"code": "timeout", "message": "NAS was being changed while this was under way."})"};
        });
        lost.saysItIs = core::testing::aQkvm040;
        QVERIFY(client.setAddress(lost.address()).ok());
        const base::Result<core::Done> unknown = answerTo<core::Done>(
            [&](const auto& told) { client.act(u"nas"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told); });
        QVERIFY(!unknown.ok());
        QVERIFY(client.mayHaveBeenDone(u"any"_s, unknown.error()));
        QCOMPARE(lost.asked.size(), 1);

        // And its word for an answer of the machine's that broke off, or a broken one: what it sent
        // went out, and the machine may have done it (the web app's guide for clients, on `timeout` and `dropped`).
        StandIn broken([](const Asked&) {
            return Answered{502, R"({"code": "dropped", "message": "The connection to the JetKVM ended"})"};
        });
        broken.saysItIs = core::testing::aQkvm040;
        QVERIFY(client.setAddress(broken.address()).ok());
        const base::Result<core::Done> cut = answerTo<core::Done>(
            [&](const auto& told) { client.act(u"nas"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told); });
        QVERIFY(!cut.ok());
        QCOMPARE(cut.error().code, std::string("dropped"));
        QVERIFY(client.mayHaveBeenDone(u"any"_s, cut.error()));
        QTest::qWait(300);
        QCOMPARE(broken.asked.size(), 1);

        // A session that is gone and a certificate that is not the server's are neither: nothing went
        // out to a machine.
        QVERIFY(!client.mayHaveBeenDone(u"any"_s, {core::ServerClient::signedOut, "You are signed out."}));
        QVERIFY(!client.mayHaveBeenDone(u"any"_s, {core::ServerClient::certificateChanged, "Another one."}));
    }

    void whateverBreaksOffAfterTheServerSaidYesMayHaveBeenDone_data()
    {
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QString>("otherwise");
        // (An answer that says it is longer than what comes is in a test of its own, below.)
        QTest::newRow("its answer is larger than is taken, and is cut off")
            << QByteArray(core::largestAnswerBytes + 1000, ' ') << u"too_large"_s;
        QTest::newRow("its answer is not what a qKVM says of something done")
            << "<html>done</html>"_ba << u"bad_answer"_s;
    }

    void whateverBreaksOffAfterTheServerSaidYesMayHaveBeenDone()
    {
        // The server answered 200 to what was to be done to a machine: it said yes. That what it
        // said with the yes was cut off here, or is not understood, is no refusal.
        QFETCH(QByteArray, body);
        QFETCH(QString, otherwise);
        StandIn server([&body](const Asked& /*asked*/) { return Answered{200, body}; });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Done> done = answerTo<core::Done>(
            [&](const auto& told) { client.act(u"nas"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told); });
        QVERIFY(!done.ok());
        QVERIFY2(client.mayHaveBeenDone(u"any"_s, done.error()), done.error().code.c_str());
        QTest::qWait(200);
        QCOMPARE(server.count("/api/v1/devices/nas/actions"), 1);
        // Of a question that does nothing, the same answer is what it was: there is nothing
        // that may have been done.
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& told) { client.askWall(told); });
        QVERIFY(!wall.ok());
        QCOMPARE(QString::fromStdString(wall.error().code), otherwise);
        QVERIFY(!client.mayHaveBeenDone(u"any"_s, wall.error()));
    }

    void whatAGatewaySaysOfSomethingThatWasToBeDoneIsNoRefusal_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<bool>("mayBeDone");
        const QByteArray page = "<html><head><title>502 Bad Gateway</title></head><body>502</body></html>"_ba;
        // What stands before the server, in the middle of something that takes the machine long.
        QTest::newRow("a gateway's page: nothing behind it") << 502 << page << true;
        QTest::newRow("a gateway's page: it gave up waiting") << 504 << page << true;
        QTest::newRow("an error with nothing said") << 500 << QByteArray() << true;
        QTest::newRow("an error in other words than a qKVM's") << 503 << R"({"error": "upstream"})"_ba << true;
        // The server's own words for the device are its own: a no, where they say that nothing was sent.
        QTest::newRow("the server's word for a machine it cannot reach")
            << 502 << R"({"code": "unreachable", "message": "Device is unreachable"})"_ba << false;
        QTest::newRow("the server's word for a picture it has not")
            << 503 << R"({"code": "no_stream", "message": "Waiting for the first picture"})"_ba << false;
        // But not its own 500, whatever its word: an error inside the server, which its middleware answers for any
        // error of a handler, one raised after a press went out among them (the web's server.py, `guard`). It may have
        // been done. (Turned from "a no" by the merged review, 5, 2026-11-06.)
        QTest::newRow("the server's own error")
            << 500 << R"({"code": "failed", "message": "The machine refused"})"_ba << true;
        QTest::newRow("the server's own error, as its middleware says it")
            << 500
            << R"({"code": "internal", "message": "Something went wrong inside qKVM. The details are in its log."})"_ba
            << true;
        // Except where they say that it went out and no answer came, or a broken one.
        QTest::newRow("the server's word for a machine that lost what it was sent")
            << 504 << R"({"code": "timeout", "message": "NAS was being changed"})"_ba << true;
        QTest::newRow("the server's word for a machine's answer that broke off")
            << 502 << R"({"code": "dropped", "message": "The connection to the JetKVM ended"})"_ba << true;
        // And what was not passed on at all: a no of whatever answered.
        QTest::newRow("a page that says there is no such place") << 404 << page << false;
        // An answer that is cut off here for its size was read by nobody: no refusal, whatever
        // its number.
        const QByteArray large = page + QByteArray(core::largestAnswerBytes + 1000, ' ');
        QTest::newRow("a gateway's page that is larger than is read") << 502 << large << true;
        QTest::newRow("a page of another number that is larger than is read") << 404 << large << true;
    }

    void whatAGatewaySaysOfSomethingThatWasToBeDoneIsNoRefusal()
    {
        QFETCH(int, status);
        QFETCH(QByteArray, body);
        QFETCH(bool, mayBeDone);
        StandIn server([&](const Asked&) { return Answered{status, body}; });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Done> done = answerTo<core::Done>([&](const auto& told) {
            client.act(u"nas"_s, atItsTile(core::Action::type(u"a long text"_s, true)), told);
        });
        QVERIFY(!done.ok());
        QCOMPARE(client.mayHaveBeenDone(u"any"_s, done.error()), mayBeDone);
        QTest::qWait(200);
        QCOMPARE(server.asked.size(), 1);
    }

    void afterContactWasLostNothingCarriesTheSessionBeforeAQkvmHasSaidWhatItIs()
    {
        const auto asAQkvm = [](const Asked& asked) {
            return asked.path == "/healthz" ? Answered{200, R"({"status": "ok", "version": "0.1.0", "api": ["v1"]})"}
                                            : emptyWall(asked);
        };
        const auto wallOf = [](core::ServerClient& client) {
            return answerTo<core::Wall>([&](const auto& told) { client.askWall(told); });
        };
        auto server = std::make_unique<StandIn>(asAQkvm);
        const quint16 port = server->serverPort();
        core::ServerClient client;
        QVERIFY(client.setAddress(server->address()).ok());
        client.setSession("s1");
        // While the server answers, nothing is asked beside what is asked.
        QVERIFY(wallOf(client).ok());
        QVERIFY(wallOf(client).ok());
        QCOMPARE(server->asked.size(), 2);
        // The server goes away: a call gets no answer.
        server.reset();
        const base::Result<core::Wall> none = wallOf(client);
        QVERIFY(!none.ok());
        QCOMPARE(none.error().code, std::string(core::ServerClient::unreachable));
        {
            // Something else answers at its address, whatever it is asked. Each call that would
            // carry the session has it asked what it is first, with nothing that says who asks;
            // it is no QKVM, and the call is not sent.
            StandIn other([](const Asked&) { return Answered{200, "<html>It works!</html>"_ba, "text/html"_ba}; },
                          port);
            QVERIFY(other.isListening());
            for (int round = 0; round < 2; ++round) {
                const base::Result<core::Wall> wall = wallOf(client);
                QVERIFY(!wall.ok());
                QCOMPARE(wall.error().code, std::string(core::ServerClient::notSent));
                const base::Result<core::Snapshot> picture = answerTo<core::Snapshot>(
                    [&](const auto& told) { client.askSnapshot(u"nas"_s, 480, 0.5, {}, told); });
                QVERIFY(!picture.ok());
                QCOMPARE(picture.error().code, std::string(core::ServerClient::notSent));
                // What was to be done was not sent either: that is no "may have been done".
                const base::Result<core::Done> done = answerTo<core::Done>(
                    [&](const auto& told) { client.act(u"nas"_s, core::Action::plain(u"atx_power"_s), told); });
                QVERIFY(!done.ok());
                QCOMPARE(done.error().code, std::string(core::ServerClient::notSent));
                QVERIFY(!client.mayHaveBeenDone(u"any"_s, done.error()));
            }
            QTest::qWait(200);
            QVERIFY(!other.asked.isEmpty());
            for (const Asked& one : std::as_const(other.asked)) {
                QCOMPARE(one.path, QByteArray("/healthz"));
                QVERIFY(!one.headers.contains("cookie"));
            }
        }
        // The QKVM is back. The next call has it asked what it is, and goes out behind its
        // answer, with the session; from then on nothing is asked first.
        StandIn back(asAQkvm, port);
        QVERIFY(back.isListening());
        QVERIFY(wallOf(client).ok());
        QCOMPARE(back.asked.size(), 2);
        QCOMPARE(back.asked[0].path, QByteArray("/healthz"));
        QVERIFY(!back.asked[0].headers.contains("cookie"));
        QCOMPARE(back.asked[1].path, QByteArray("/api/v1/wall"));
        QCOMPARE(back.asked[1].headers.value("cookie"), QByteArray("qkvm_session=s1"));
        QVERIFY(wallOf(client).ok());
        QCOMPARE(back.asked.size(), 3);
    }

    void whatIsOutWhenContactIsLostIsNotGivenUpAndWhatIsAskedNextWaitsForWhatAnswers()
    {
        // The question for how the machines are is out when another call gets a gateway's page:
        // contact is lost. What is out has left, and its session with it: it is answered. And the
        // next call that carries the session waits until what answers there has said what it is.
        // (This test had a picture that was out given up at that moment, so that Qt would not
        // ask it a second time of whatever takes the server's place. Given up with it was the
        // wall's own question, and the wall went away for one machine's picture. What Qt asks
        // again by itself has a test of its own, below.)
        StandIn server([](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            if (asked.path == "/api/v1/status") {
                Answered late{200, R"({"a": {"state": "online"}})"};
                late.afterMs = 2500;
                return late;
            }
            if (asked.path.contains("/snapshot")) {
                return Answered{404, "<html>Not Found</html>"_ba, "text/html"_ba};
            }
            return emptyWall(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        QList<base::Result<QHash<QString, core::Status>>> looks;
        client.askStatus([&looks](const base::Result<QHash<QString, core::Status>>& look) { looks.append(look); });
        QTRY_COMPARE(server.count("/api/v1/status"), 1);
        const base::Result<core::Snapshot> picture =
            answerTo<core::Snapshot>([&](const auto& told) { client.askSnapshot(u"nas"_s, 480, 0.5, {}, told); });
        QVERIFY(!picture.ok());
        QCOMPARE(picture.error().code, std::string("refused"));
        QVERIFY(looks.isEmpty());
        QList<base::Result<core::Wall>> walls;
        client.askWall([&walls](const base::Result<core::Wall>& wall) { walls.append(wall); });
        QTRY_COMPARE_WITH_TIMEOUT(looks.size(), 1, 10'000);
        QVERIFY2(looks[0].ok(), looks[0].ok() ? "" : looks[0].error().message.c_str());
        QTRY_COMPARE(walls.size(), 1);
        QVERIFY2(walls[0].ok(), walls[0].ok() ? "" : walls[0].error().message.c_str());
        // The wall was asked for behind the question what answers there, which carried nothing.
        QCOMPARE(server.count("/healthz"), 1);
        qsizetype whatItIs = -1;
        qsizetype theWall = -1;
        for (qsizetype at = 0; at < server.asked.size(); ++at) {
            whatItIs = server.asked[at].path == "/healthz" ? at : whatItIs;
            theWall = server.asked[at].path == "/api/v1/wall" ? at : theWall;
        }
        QVERIFY(whatItIs >= 0 && whatItIs < theWall);
        QVERIFY(!server.asked[whatItIs].headers.contains("cookie"));
        QCOMPARE(server.asked[theWall].headers.value("cookie"), QByteArray("qkvm_session=s1"));
    }

    void aPictureThatIsTooLargeOrTooSlowFailsAloneAndContactIsNotLost_data()
    {
        // (And the picture that set off an alert, which is marked as a picture as a snapshot is: askAlertPicture. Its
        // mark had no case: outside review of 0.2.1.)
        QTest::addColumn<bool>("slow");
        QTest::addColumn<bool>("ofAnAlert");
        QTest::newRow("larger than is taken") << false << false;
        QTest::newRow("an alert's, larger than is taken") << false << true;
        QTest::newRow("longer on its way than a picture may be") << true << false;
    }

    void aPictureThatIsTooLargeOrTooSlowFailsAloneAndContactIsNotLost()
    {
        // One machine's picture is larger than is taken, or the server is still fetching it from
        // the machine when a picture's time is up. Neither says anything of who answers: that
        // picture fails, the question for how the machines are, which is out, is answered, and
        // what is asked next goes straight out.
        QFETCH(const bool, slow);
        QFETCH(const bool, ofAnAlert);
        StandIn server([slow](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            if (asked.path == "/api/v1/status") {
                Answered late{200, R"({"a": {"state": "online"}})"};
                late.afterMs = 4000;
                return late;
            }
            if (asked.path.contains("/snapshot") || asked.path.contains("/alert-picture/")) {
                Answered picture{200, aJpeg(), "image/jpeg"_ba};
                if (slow) {
                    picture.never = true;
                } else {
                    picture.moreToCome = static_cast<int>(core::largestPictureBytes) + 1;
                }
                return picture;
            }
            return emptyWall(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        QList<base::Error> pictures; // of each picture: one of no code where it came
        QList<base::Result<QHash<QString, core::Status>>> looks;
        const auto look = [&client, &looks] {
            client.askStatus([&looks](const base::Result<QHash<QString, core::Status>>& one) { looks.append(one); });
        };
        if (!slow) {
            look();
            QTRY_COMPARE(server.count("/api/v1/status"), 1);
        }
        const auto told = [&pictures](const auto& picture) {
            pictures.append(picture ? base::Error{} : base::Error(picture.error()));
        };
        if (ofAnAlert) {
            client.askAlertPicture(u"nas"_s, u"17"_s, told);
        } else {
            client.askSnapshot(u"nas"_s, 480, 0.5, {}, told);
        }
        if (slow) {
            // (A picture is given fifteen seconds: the look is out when that time is up.)
            QTest::qWait(13'500);
            look();
        }
        QTRY_COMPARE_WITH_TIMEOUT(pictures.size(), 1, 10'000);
        QCOMPARE(pictures[0].code, std::string(slow ? core::ServerClient::unreachable : "too_large"));
        if (slow) {
            QCOMPARE(pictures[0].message, std::string("qKVM did not answer in time."));
        }
        QVERIFY(looks.isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(looks.size(), 1, 10'000);
        QVERIFY2(looks[0].ok(), looks[0].ok() ? "" : looks[0].error().message.c_str());
        // Contact is not lost: what answers there is not asked what it is first.
        QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        QCOMPARE(server.count("/healthz"), 0);
    }

    void aRefusalOfAPictureWhoseWordsStallIsNoWordOfAQkvm_data()
    {
        QTest::addColumn<bool>("dribbles");
        QTest::addColumn<QString>("said");
        QTest::addColumn<int>("notBeforeMs");
        QTest::addColumn<int>("notAfterMs"); // (its deadline and 300 ms: the other row's comes later than that)
        QTest::newRow("falls silent after its number")
            << false << u"qKVM's answer broke off before all of it had come."_s << 2950 << 3300;
        QTest::newRow("a byte now and then, past twice a picture's time")
            << true << u"qKVM did not answer in time."_s << 5950 << 6300;
    }

    // The second re-check of the outside review of 0.2.1, r3.5: a picture too slow or too large says nothing of who
    // answers (above), and a refusal of one was let be so too. A refusal is no picture: a QKVM's is a few words, whole
    // at once. One whose words stall after its number (nothing more in a picture's time, or a byte now and then past
    // twice that) was said by something else, as for any other call: contact is lost, and the next call asks what
    // answers there first. Each at its own deadline, and told as that one: the line silent for a picture's time is an
    // answer broken off, the words that kept coming are cut at twice that (the third re-check of the outside review of
    // 0.2.1, t3.7: before, both rows passed where either deadline ended both), and no later than its deadline (the
    // fourth re-check, u3.6: a cut at 1.8 s of a 1 s deadline passed), within 0.3 s of it (the fifth re-check, of u3.6:
    // a cut at 1.65 s passed the bound of 0.7 s; and the sixth, a cut at 1.35 s that of 0.4 s). A picture's time is 3 s
    // here, so that a cut a tenth of it late fails (the seventh re-check, u3.6: one at 1.25 s of a 1 s deadline
    // passed); nearer than 0.3 s is the machine's own scheduling, which no bound on a clock tells apart from a late
    // cut.
    void aRefusalOfAPictureWhoseWordsStallIsNoWordOfAQkvm()
    {
        QFETCH(const bool, dribbles);
        QFETCH(const QString, said);
        QFETCH(const int, notBeforeMs);
        QFETCH(const int, notAfterMs);
        StandIn server([dribbles](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            if (asked.path.startsWith("/api/v1/devices/nas/snapshot")) {
                Answered refused{409, R"({"code": "machine_changed", "message": "Another machine is there now."})"};
                if (dribbles) {
                    refused.byteEveryMs = 100;
                } else {
                    refused.moreToCome = 10;
                }
                return refused;
            }
            return emptyWall(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setPictureWithinMs(3000);
        core::testing::TurnsOfThisThread clock;
        const base::Result<core::Snapshot> picture =
            answerTo<core::Snapshot>([&](const auto& told) { client.askSnapshot(u"nas"_s, 480, 0.5, {}, told); });
        // (Not before its deadline by the PC's clock, which that runs by; and not late by this thread's own time.)
        const qint64 tookMs = clock.pcMs();
        const qint64 ofItsOwnMs = clock.ms();
        QVERIFY(!picture.ok());
        QCOMPARE(picture.error().code, std::string(core::ServerClient::unreachable));
        QCOMPARE(QString::fromStdString(picture.error().message), said);
        QVERIFY2(tookMs >= notBeforeMs, qPrintable(QString::number(tookMs)));
        QVERIFY2(ofItsOwnMs < notAfterMs, qPrintable(QString::number(ofItsOwnMs)));
        if (dribbles) {
            // (Its words kept coming past a picture's time, which alone would have ended it as the silent one.)
            QVERIFY2(server.dripped >= 31, qPrintable(QString::number(server.dripped)));
        }
        QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        QCOMPARE(server.count("/healthz"), 1);
        QCOMPARE(server.asked.size(), 3);
        QCOMPARE(server.asked[1].path, QByteArray("/healthz"));
        QCOMPARE(server.asked[2].path, QByteArray("/api/v1/wall"));
    }

    void whatHadNotLeftWhenContactWasLostIsTakenBackAndNotHandedToWhateverAnswersThereNext_data()
    {
        QTest::addColumn<bool>("aQkvmAnswersNext");
        QTest::addColumn<bool>("doesSomething");
        QTest::newRow("another program answers there next, and the question only asks") << false << false;
        QTest::newRow("the qKVM answers there again, and the question only asks") << true << false;
        QTest::newRow("another program answers there next, and something was to be done") << false << true;
        QTest::newRow("the qKVM answers there again, and something was to be done") << true << true;
    }

    void whatHadNotLeftWhenContactWasLostIsTakenBackAndNotHandedToWhateverAnswersThereNext()
    {
        // Nothing answers at the server's address: Windows goes on trying to reach it for a second
        // or two on behalf of a question. The first question fails; while that waits to be heard
        // (the interface thread is busy), a second is asked, and is on its way to a line of its
        // own. Then the first is heard: contact is lost, and at that moment something begins to
        // answer there. The second carries the session and has not left: it is taken back.
        // Something that was to be done waits for the server's word of what it is, asked after
        // it, and goes neither to another program nor to a qKVM before 0.4.0 (8-F2). A
        // question that only asks waits behind the question for what answers there, which goes
        // with nothing that says who asks: it goes out behind a QKVM's yes, and is answered,
        // once; to another program it never goes. (It did: Windows reached the newcomer for it,
        // and Qt sent it, session and all.)
        QFETCH(const bool, aQkvmAnswersNext);
        QFETCH(const bool, doesSomething);
        // (A port that is held, so that Windows gives it to nobody else, until the newcomer has it.)
        auto nobody = std::make_unique<core::testing::NobodyThere>();
        const quint16 port = nobody->port();
        const QString address = nobody->address();
        // How long a question to an address where nothing answers is tried for, before it fails:
        // found out with a client of its own, so that the one below has not lost contact by it.
        QElapsedTimer clock;
        clock.start();
        {
            core::ServerClient before;
            QVERIFY(before.setAddress(address).ok());
            bool heard = false;
            before.askStatus([&heard](const base::Result<QHash<QString, core::Status>>&) { heard = true; });
            QTRY_VERIFY_WITH_TIMEOUT(heard, 30'000);
        }
        const int triedFor = static_cast<int>(clock.elapsed());
        core::ServerClient client;
        QVERIFY(client.setAddress(address).ok());
        client.setSession("s1");
        std::unique_ptr<StandIn> other;
        int firstTold = 0;
        QTimer comes;
        comes.setSingleShot(true);
        connect(&comes, &QTimer::timeout, &comes, [&] {
            nobody.reset();
            other = std::make_unique<StandIn>(
                [aQkvmAnswersNext](const Asked& asked) {
                    if (!aQkvmAnswersNext) {
                        return Answered{200, "<html>It works!</html>"_ba, "text/html"_ba};
                    }
                    if (asked.path == "/healthz") {
                        return Answered{200, aQkvm};
                    }
                    return Answered{200, R"({"a": {"state": "online"}})"};
                },
                port);
        });
        client.askStatus([&](const base::Result<QHash<QString, core::Status>>&) {
            ++firstTold;
            // The first is heard: a moment later something answers there. (Not in this very
            // moment: what Qt gets a line for before the taking back has reached it, it sends,
            // and that much is not closed. On a busy PC the newcomer's first moment and a try
            // for the second fell together once, and the second went out twice.)
            comes.start(150);
        });
        // (Its line is called for a turn after it is asked, ServerLines::serveSoon: before this thread is busy.)
        QTest::qWait(20);
        // (Busy for longer than Windows tries: what became of the first is not heard meanwhile.)
        QThread::msleep(triedFor + 500);
        int secondTold = 0;
        bool secondCame = false;
        base::Error secondFailed;
        if (doesSomething) {
            client.act(u"nas"_s, atItsTile(core::Action::plain(u"atx_power"_s)),
                       [&](const base::Result<core::Done>& done) {
                           ++secondTold;
                           secondCame = done.ok();
                           secondFailed = done.ok() ? base::Error{} : done.error();
                       });
        } else {
            client.askStatus([&](const base::Result<QHash<QString, core::Status>>& look) {
                ++secondTold;
                secondCame = look.ok();
                secondFailed = look.ok() ? base::Error{} : look.error();
            });
        }
        QTRY_VERIFY_WITH_TIMEOUT(other != nullptr, 20'000);
        QVERIFY2(other->isListening(), "the port that was held went to somebody else all the same");
        QTRY_COMPARE_WITH_TIMEOUT(secondTold, 1, 20'000);
        // (As long as Windows would have gone on trying for the second, and then some.)
        QTest::qWait(triedFor + 500);
        QCOMPARE(firstTold, 1);
        QCOMPARE(secondTold, 1);
        int looks = 0;
        for (const Asked& one : std::as_const(other->asked)) {
            if (one.path == "/healthz") {
                QVERIFY(!one.headers.contains("cookie"));
                continue;
            }
            // Nothing else but a look, only to the QKVM, and only once.
            QVERIFY2(aQkvmAnswersNext && !doesSomething, one.path.constData());
            QCOMPARE(one.path, QByteArray("/api/v1/status"));
            QCOMPARE(one.headers.value("cookie"), QByteArray("qkvm_session=s1"));
            ++looks;
        }
        if (doesSomething) {
            // It never left: told as not sent where nothing was there to be asked what it is, or as refused by the
            // word of the qKVM that answers next, which is older than 0.4.0 (aQkvm).
            QVERIFY(!secondCame);
            QVERIFY2(secondFailed.code == core::ServerClient::notSent ||
                         (aQkvmAnswersNext && secondFailed.code == core::olderServer),
                     secondFailed.code.c_str());
            QCOMPARE(looks, 0);
        } else if (aQkvmAnswersNext) {
            // Behind the QKVM's word of itself, and whoever asked heard nothing of the taking back.
            QVERIFY2(secondCame, secondFailed.message.c_str());
            QCOMPARE(looks, 1);
            QCOMPARE(other->asked.constFirst().path, QByteArray("/healthz"));
        } else {
            // Asked what it is, which says that the second was taken back and waited behind that
            // question: had it failed with the first, nothing would be shown here.
            QVERIFY2(!other->asked.isEmpty(), "the second question was not on its way when the first was heard");
            QVERIFY(!secondCame);
            QCOMPARE(secondFailed.code, std::string(core::ServerClient::notSent));
            QCOMPARE(looks, 0);
        }
    }

    void whatQtAsksAgainByItselfWhereItsLineFellBeforeAnAnswer_data()
    {
        QTest::addColumn<QByteArray>("method");
        QTest::addColumn<bool>("overTls");
        QTest::addColumn<bool>("again");
        QTest::newRow("a question that only asks") << "GET"_ba << true << true;
        QTest::newRow("the wall's order") << "PUT"_ba << true << true;
        QTest::newRow("something to be done to a machine") << "POST"_ba << true << false;
        QTest::newRow("in the clear, a question that only asks") << "GET"_ba << false << true;
        QTest::newRow("in the clear, the wall's order") << "PUT"_ba << false << false;
        QTest::newRow("in the clear, something to be done to a machine") << "POST"_ba << false << false;
    }

    void whatQtAsksAgainByItselfWhereItsLineFellBeforeAnAnswer()
    {
        // For the record, and so that it is noticed when another Qt does otherwise. Where the
        // line falls before an answer, Qt sends a question that only asks (GET), and one that
        // puts something where it belongs (PUT), again by itself, session and all, to whatever
        // listens at the address by then; this program hears of the last failure only. What
        // is not the same done twice (POST) it sends once. Qt's QNetworkRequest and
        // QNetworkAccessManager offer nothing that turns this off (server_client.h). (Over
        // HTTPS, where whatever listens there shows its certificate before a byte of it goes.
        // In the clear the lines are the program's own, ServerLines: what only asks goes once
        // more there, on a line on which a QKVM has said what it is, and nothing else does.)
        QFETCH(const QByteArray, method);
        QFETCH(const bool, overTls);
        QFETCH(const bool, again);
        const auto hangsUp = [](const Asked&) {
            Answered none;
            none.hangUp = true;
            return none;
        };
        const auto standsIn =
            overTls ? std::make_unique<StandIn>(hangsUp, tls("first")) : std::make_unique<StandIn>(hangsUp);
        StandIn& server = *standsIn;
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        if (overTls) {
            client.setKnownCertificate(sha256Of("first"));
        }
        client.setSession("s1");
        std::string code;
        if (method == "GET") {
            const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& told) { client.askWall(told); });
            code = wall.ok() ? std::string() : wall.error().code;
        } else if (method == "PUT") {
            const base::Result<QStringList> order =
                answerTo<QStringList>([&](const auto& told) { client.arrange({u"a"_s}, told); });
            code = order.ok() ? std::string() : order.error().code;
        } else {
            const base::Result<core::Done> done = answerTo<core::Done>(
                [&](const auto& told) { client.act(u"nas"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told); });
            code = done.ok() ? std::string() : done.error().code;
        }
        QCOMPARE(code, std::string(core::ServerClient::unreachable));
        QTest::qWait(500);
        QVERIFY2(again ? server.asked.size() > 1 : server.asked.size() == 1,
                 QByteArray::number(server.asked.size()).constData());
        if (!overTls) {
            // (Once more at the most, on another line, and each on a line on which a QKVM had said what it is.)
            QVERIFY2(server.asked.size() <= 2, QByteArray::number(server.asked.size()).constData());
            QSet<int> proven;
            for (const Asked& one : server.proofs + server.healthAsked) {
                proven.insert(one.line);
            }
            QSet<int> on;
            for (const Asked& one : std::as_const(server.asked)) {
                QVERIFY2(proven.contains(one.line), one.path.constData());
                on.insert(one.line);
            }
            QCOMPARE(on.size(), server.asked.size());
        }
        for (const Asked& one : std::as_const(server.asked)) {
            QCOMPARE(one.method, method);
            QCOMPARE(one.headers.value("cookie"), QByteArray("qkvm_session=s1"));
        }
    }

    void whatQtSendsAgainByItselfToWhatIsNotThereIsTakenBackWhereContactIsLost_data()
    {
        QTest::addColumn<bool>("lostFirst");
        QTest::newRow("contact was lost before the line fell") << true;
        QTest::newRow("contact is lost while Qt tries to make the new line") << false;
    }

    void whatQtSendsAgainByItselfToWhatIsNotThereIsTakenBackWhereContactIsLost()
    {
        // A picture is out to the server, which is still fetching it from the machine: it has
        // left, with the session. Then the server goes, and the picture's line with it, before
        // an answer: Qt sends the question again by itself, on a new line, and Windows goes on
        // trying for a second or two to make that one where nothing listens any more. Contact
        // is lost, before the server goes (a gateway's page in its place) or while Windows
        // tries (a look that finds nobody there). Then something else begins to answer at the
        // address. Nothing that carries the session reaches it: what Qt was sending again had
        // not left again, and is taken back as such. (Before, it went to the newcomer, session
        // and all: seen in a full run of the session's tests, as the first question the newcomer
        // was asked.)
        QFETCH(const bool, lostFirst);
        // How long a question to an address where nothing answers is tried for, as Windows tries
        // it on this PC: found out with a client of its own.
        int triedFor = 0;
        {
            const core::testing::NobodyThere nobody;
            core::ServerClient before;
            QVERIFY(before.setAddress(nobody.address()).ok());
            QElapsedTimer clock;
            clock.start();
            bool heard = false;
            before.askStatus([&heard](const base::Result<QHash<QString, core::Status>>&) { heard = true; });
            QTRY_VERIFY_WITH_TIMEOUT(heard, 30'000);
            triedFor = static_cast<int>(clock.elapsed());
        }
        if (triedFor < 400) {
            QSKIP("Windows does not go on trying to reach an address where nothing listens on this PC.");
        }
        auto server = std::make_unique<StandIn>([](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            if (asked.path.contains("/snapshot")) {
                Answered fetching;
                fetching.never = true;
                return fetching;
            }
            if (asked.path == "/api/v1/status") {
                return Answered{502, "<html>Bad Gateway</html>"_ba, "text/html"_ba};
            }
            return emptyWall(asked);
        });
        const quint16 port = server->serverPort();
        core::ServerClient client;
        QVERIFY(client.setAddress(server->address()).ok());
        client.setSession("s1");
        QList<base::Result<core::Snapshot>> pictures;
        client.askSnapshot(u"nas"_s, 480, 0.5, {},
                           [&pictures](const base::Result<core::Snapshot>& picture) { pictures.append(picture); });
        QTRY_COMPARE(server->count("/api/v1/devices/"), 1);
        if (lostFirst) {
            // A gateway's page in the server's place: contact is lost while the picture is out.
            const base::Result<QHash<QString, core::Status>> look =
                answerTo<QHash<QString, core::Status>>([&](const auto& told) { client.askStatus(told); });
            QVERIFY(!look.ok());
            QCOMPARE(look.error().code, std::string("refused"));
            // The server goes, its lines with it; and a moment later, while Windows still tries
            // for the picture once more, something else answers at the address.
            server.reset();
            QTest::qWait(triedFor / 4);
        } else {
            // Nobody new is let in at the server's address from now on, and a look finds nobody
            // there: Windows tries for it for its second or two. Half way, the server goes, and
            // the picture's line with it: Qt tries for the picture again, and is still trying when
            // the look fails and contact is lost. A moment later something else answers there.
            server->takeNoMore();
            QList<base::Result<QHash<QString, core::Status>>> looks;
            client.askStatus([&looks](const base::Result<QHash<QString, core::Status>>& look) { looks.append(look); });
            QTest::qWait(triedFor / 2);
            QVERIFY(looks.isEmpty());
            server.reset();
            QTRY_COMPARE_WITH_TIMEOUT(looks.size(), 1, 30'000);
            QVERIFY(!looks[0].ok());
            QCOMPARE(looks[0].error().code, std::string(core::ServerClient::unreachable));
            QVERIFY(pictures.isEmpty());
        }
        // Something else answers there now, whatever it is asked.
        StandIn other([](const Asked&) { return Answered{200, "<html>It works!</html>"_ba, "text/html"_ba}; }, port);
        if (!other.isListening()) {
            QSKIP("Windows has given the port to somebody else in the meantime.");
        }
        QTRY_COMPARE_WITH_TIMEOUT(pictures.size(), 1, 30'000);
        QVERIFY(!pictures[0].ok());
        // (As long as Windows would have gone on trying, and then some.)
        QTest::qWait(triedFor + 500);
        QCOMPARE(pictures.size(), 1);
        for (const Asked& one : std::as_const(other.asked)) {
            QCOMPARE(one.path, QByteArray("/healthz"));
            QVERIFY(!one.headers.contains("cookie"));
        }
    }

    void a401InAnotherShapeThanTheServersIsNotTheNewsThatASessionIsGone()
    {
        // Something that has taken the server's place and wants a sign-in of its own for
        // whatever it is asked. That is no QKVM's word that the session is gone: nobody is
        // signed out by it, contact is lost, and what answers there is asked what it is.
        StandIn server([](const Asked& asked) {
            return asked.path == "/healthz" ? Answered{200, aQkvm}
                                            : Answered{401, "<html>Sign in to go on</html>"_ba, "text/html"_ba};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& told) { client.askWall(told); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string("refused"));
        QCOMPARE(client.session(), QByteArray("s1"));
        QVERIFY(!answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        QCOMPARE(server.asked.size(), 3);
        QCOMPARE(server.asked[1].path, QByteArray("/healthz"));
        QVERIFY(!server.asked[1].headers.contains("cookie"));
    }

    // The server's own 401 whose line falls before all of it came (here: it said ten bytes more than it sent, and hung
    // up), however whole what came reads: no news that the session is gone, nor any no of the server's. Nobody is
    // signed out, contact is lost, and the next call asks what answers there first. The same 401 come whole signs out,
    // as ever. (The outside review of 0.2.1, 3.6, read the code as signing out there: not so with Qt 6.12, which gives
    // such an answer as one that broke off with no number, and this case held before any change for it.)
    void aRefusalThatBrokeOffIsNoWordOfTheServers()
    {
        bool cut = true;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            Answered gone{401, R"({"code": "unauthorized", "message": "Sign in first"})"};
            gone.shortBy = cut ? 10 : 0;
            return gone;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& told) { client.askWall(told); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string(core::ServerClient::unreachable));
        QCOMPARE(client.session(), QByteArray("s1"));
        QVERIFY(!answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        QCOMPARE(server.count("/healthz"), 1);
        QCOMPARE(client.session(), QByteArray("s1"));
        cut = false;
        const base::Result<core::Wall> whole = answerTo<core::Wall>([&](const auto& told) { client.askWall(told); });
        QVERIFY(!whole.ok());
        QCOMPARE(whole.error().code, std::string(core::ServerClient::signedOut));
    }

    void whatIsNoPictureOfAKindThisProgramDrawsIsNoQkvmsAnswer_data()
    {
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QByteArray>("calledItself");
        QTest::addColumn<bool>("isOne");
        const QByteArray png = QByteArray::fromHex("89504e470d0a1a0a") + QByteArray(200, 'x');
        QTest::newRow("a JPEG") << aJpeg() << "image/jpeg"_ba << true;
        QTest::newRow("a PNG") << png << "image/png"_ba << true;
        QTest::newRow("a JPEG, with more said of its kind") << aJpeg() << "image/jpeg; q=1"_ba << true;
        QTest::newRow("a page") << "<html>Welcome</html>"_ba << "text/html"_ba << false;
        QTest::newRow("what calls itself a picture and begins as none") << "{}"_ba << "image/jpeg"_ba << false;
        QTest::newRow("a picture that does not say it is one") << aJpeg() << "application/octet-stream"_ba << false;
        QTest::newRow("a picture of a kind that is not drawn")
            << "GIF89a"_ba + QByteArray(200, 'x') << "image/gif"_ba << false;
    }

    void whatIsNoPictureOfAKindThisProgramDrawsIsNoQkvmsAnswer()
    {
        QFETCH(const QByteArray, body);
        QFETCH(const QByteArray, calledItself);
        QFETCH(const bool, isOne);
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            return asked.path.contains("/snapshot") ? Answered{200, body, calledItself} : emptyWall(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Snapshot> picture =
            answerTo<core::Snapshot>([&](const auto& told) { client.askSnapshot(u"nas"_s, 480, 0.5, {}, told); });
        QCOMPARE(picture.ok(), isOne);
        if (!isOne) {
            QCOMPARE(picture.error().code, std::string("bad_answer"));
        }
        // What is none was not a QKVM's answer: contact is lost, and the next call asks first.
        QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        QCOMPARE(server.count("/healthz"), isOne ? 0 : 1);
    }

    void whatAQkvmSaidOfItselfBeforeContactWasLostDoesNotBringContactBack()
    {
        // What answers there was asked what it is, by whoever keeps the wall, and is slow to
        // say. Before it has, a call gets a gateway's page: contact is lost. The answer that
        // comes then was to a question from before that, and says nothing of what answers now.
        int saidOfItself = 0;
        bool gateway = true;
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                Answered itself{200, aQkvm};
                if (++saidOfItself == 1) {
                    itself.held = held;
                }
                return itself;
            }
            return gateway ? Answered{502, "<html>Bad Gateway</html>"_ba, "text/html"_ba} : emptyWall(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        QList<base::Result<core::Health>> early;
        client.askHealth([&early](const base::Result<core::Health>& health) { early.append(health); });
        QTRY_COMPARE(server.count("/healthz"), 1);
        QVERIFY(!answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        QVERIFY(early.isEmpty());
        held->store(false);
        QTRY_COMPARE(early.size(), 1);
        QVERIFY(early[0].ok());
        gateway = false;
        QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        // Asked anew, since contact was lost; and the wall behind that answer.
        QCOMPARE(server.count("/healthz"), 2);
        QCOMPARE(server.asked.constLast().path, QByteArray("/api/v1/wall"));
        QCOMPARE(server.asked[server.asked.size() - 2].path, QByteArray("/healthz"));

        // Whoever asks it after contact was lost has asked for everybody: the next call goes out
        // behind that answer, and it is not asked a second time.
        gateway = true;
        QVERIFY(!answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        gateway = false;
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        QCOMPARE(server.count("/healthz"), 3);
        QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        QCOMPARE(server.count("/healthz"), 3);
    }

    void aQkvmThatComesBackSpeakingAnotherVersionIsToldAsThat()
    {
        // Contact is lost, and what answers there afterwards is a QKVM that speaks another
        // version of its API: one of the two has to be updated. Told as that, with the versions
        // it speaks, and not as a call that was merely not sent.
        QByteArray apis = R"(["v1"])";
        bool gateway = false;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": "3.0.0", "api": )" + apis + "}"};
            }
            return gateway ? Answered{502, "<html>Bad Gateway</html>"_ba, "text/html"_ba} : emptyWall(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        gateway = true;
        QVERIFY(!answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        gateway = false;
        apis = R"(["v2"])";
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& told) { client.askWall(told); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string(core::ServerClient::otherVersion));
        QCOMPARE(wall.error().message,
                 std::string("This qKVM speaks v2 of its API, and this program speaks v1. One of the two has to be "
                             "updated."));
        // Nothing went to it with the session, and nothing may have been done.
        QCOMPARE(server.count("/api/v1/wall"), 1);
        QVERIFY(!client.mayHaveBeenDone(u"any"_s, wall.error()));
    }

    void howLongAServerAsksToBeLeftAloneCountsOnlyInItsOwnAnswerAndNotForLongerThanFiveMinutes_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QByteArray>("says");
        QTest::addColumn<int>("waitMs");
        const QByteArray tooMany =
            R"({"code": "rate_limited", "message": "Too many attempts. Try again in a minute."})";
        const QByteArray page = "<html><head><title>503 Service Unavailable</title></head></html>";
        QTest::newRow("the server's own refusal") << 429 << tooMany << "7"_ba << 7000;
        QTest::newRow("the server's own refusal, for an hour") << 429 << tooMany << "3600"_ba << 300'000;
        QTest::newRow("a gateway's page") << 503 << page << "3600"_ba << 0;
        QTest::newRow("a refusal in other words than a qKVM's") << 503 << R"({"error": "upstream"})"_ba << "30"_ba << 0;
        QTest::newRow("what is no number") << 429 << tooMany << "Wed, 21 Oct 2026 07:28:00 GMT"_ba << 0;
    }

    void howLongAServerAsksToBeLeftAloneCountsOnlyInItsOwnAnswerAndNotForLongerThanFiveMinutes()
    {
        QFETCH(const int, status);
        QFETCH(const QByteArray, body);
        QFETCH(const QByteArray, says);
        QFETCH(const int, waitMs);
        StandIn server([&](const Asked& asked) {
            return asked.path == "/healthz" ? Answered{200, aQkvm}
                                            : Answered{status, body, "application/json", {"Retry-After: " + says}};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Account> screen =
            answerTo<core::Account>([&](const auto& done) { client.openDisplay("qkvm_" + QByteArray(43, 'k'), done); });
        QVERIFY(!screen.ok());
        QCOMPARE(client.linkWaitSaidMs(), waitMs);
    }

    void theLimitOnAWholeAnswerGoesWithItsAnswer()
    {
        // Every call has a limit on its whole, twice as long as nothing may come: half a minute
        // for a picture. What keeps that time is let go with the answer, and does not live it out
        // for every picture of a wall.
        const QByteArray jpeg = QByteArray::fromHex("ffd8ffe000104a464946") + QByteArray(2000, 'x');
        StandIn server([&jpeg](const Asked&) { return Answered{200, jpeg, "image/jpeg"_ba}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        QCOMPARE(client.limitsAlive(), 0);
        int came = 0;
        for (int one = 0; one < 12; ++one) {
            client.askSnapshot(u"nas"_s, 480, 0.5, {},
                               [&came](const base::Result<core::Snapshot>& picture) { came += picture.ok() ? 1 : 0; });
        }
        QCOMPARE(client.limitsAlive(), 12);
        QTRY_COMPARE(came, 12);
        QTRY_COMPARE_WITH_TIMEOUT(client.limitsAlive(), 0, 3000);
    }

    // What a call keeps while it is out, its limit and whoever is to hear its answer, ends on this thread, wherever Qt
    // lets go of what listens to its reply. Qt lets go of a connection's slot on whatever thread cleans up after the
    // connection, and a reply's connections are cleaned up on Qt's own network thread too, as it ends what it had of a
    // reply that ends here: test_ui_wall_windows and test_ui_merged_wall each ended once at "QObject::killTimer: Timers
    // cannot be stopped from another thread", the limit of a call that was out, a timer of this thread, ended there
    // with the slot that held it. Played here by another thread that is inside a signal of the reply, and so holds its
    // connections, while the client ends with the call out: Qt lets go of them there, as the signal ends.
    void whatACallKeepsEndsOnThisThreadWhereverQtLetsGoOfItsReply()
    {
        StandIn server([](const Asked& /*asked*/) {
            Answered never;
            never.never = true;
            return never;
        });
        server.saysItIs = core::testing::aQkvm040;
        auto client = std::make_unique<core::ServerClient>();
        QVERIFY(client->setAddress(server.address()).ok());
        client->setSession(QByteArray(43, 's'));
        std::atomic<QThread*> hearerEndedOn{nullptr};
        {
            // (Whoever is to hear the answer holds this, and lets go of it as it ends.)
            const std::shared_ptr<void> hearer(nullptr,
                                               [&hearerEndedOn](void*) { hearerEndedOn = QThread::currentThread(); });
            client->act(u"pc"_s, atItsTile(core::Action::plain(u"atx_power"_s)),
                        [hearer](const base::Result<core::Done>&) {});
        }
        QTRY_COMPARE(server.asked.size(), 1);
        QNetworkReply* const reply = client->findChild<QNetworkReply*>();
        QVERIFY(reply != nullptr);
        // (The limit of the word of what it is, asked before it, gone too.)
        QTRY_COMPARE(client->limitsAlive(), 1);
        const HeardOfThreads heard;
        QSemaphore inside;
        QSemaphore ended;
        std::thread elsewhere([reply, &inside, &ended] {
            const QObject here; // (of this thread)
            QObject::connect(
                reply, &QIODevice::channelBytesWritten, &here,
                [&inside, &ended] {
                    inside.release();
                    ended.acquire();
                },
                Qt::DirectConnection);
            emit reply->channelBytesWritten(0, 0);
        });
        if (!inside.tryAcquire(1, 10'000)) {
            ended.release();
            elsewhere.join();
            QFAIL("The other thread never came inside the reply's signal.");
        }
        client.reset();
        ended.release();
        elsewhere.join();
        QVERIFY2(hearerEndedOn.load() == QThread::currentThread(),
                 "Whoever was to hear the answer ended on another thread.");
        QVERIFY2(HeardOfThreads::said().isEmpty(), qPrintable(HeardOfThreads::said().join(u" | "_s)));
    }

    void whatIsAskedOfAMachineIsGivenLongerThanAnOrdinaryCall()
    {
        // An ordinary call is given ten seconds. A machine that types a text, or has its power button
        // held, takes its time: giving up on it would invite a second try.
        StandIn server([](const Asked&) {
            Answered late{200, R"({"ok": true, "note": null})"};
            late.afterMs = 12'000;
            return late;
        });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Done> done = answerTo<core::Done>([&](const auto& told) {
            client.act(u"nas"_s, atItsTile(core::Action::type(u"a long text"_s, true)), told);
        });
        QVERIFY2(done.ok(), done.ok() ? "" : done.error().message.c_str());
        QCOMPARE(server.asked.size(), 1);
    }

    void theWayIntoAMachinesConsoleIsAsked()
    {
        const QByteArray way =
            QJsonDocument(QJsonObject{{u"url"_s, u"https://192.168.1.60/console?pass=abc"_s}}).toJson();
        StandIn server([&](const Asked&) { return Answered{200, way}; });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const base::Result<QUrl> entered =
            answerTo<QUrl>([&](const auto& done) { client.askConsole(u"a b/c"_s, itsMark(), done); });
        QVERIFY(entered.ok());
        QCOMPARE(entered.value(), QUrl(u"https://192.168.1.60/console?pass=abc"_s));
        QCOMPARE(server.asked.size(), 1);
        // Making a pass out changes something on the machine: asked as a change is.
        QCOMPARE(server.asked[0].method, QByteArray("POST"));
        QCOMPARE(server.asked[0].path,
                 QByteArray("/api/v1/devices/a%20b%2Fc/console?target=") + core::testing::aTarget);
        QCOMPARE(server.asked[0].headers.value("x-qkvm"), QByteArray("1"));
        QCOMPARE(server.asked[0].headers.value("cookie"), QByteArray("qkvm_session=s1"));
    }

    void aPassThatIsRefusedOrNamesNoWebAddressIsNone()
    {
        // (Built, not written out: what moc reads of a test may hold neither two slashes in a row nor
        // an apostrophe by itself.)
        const QByteArray no =
            QJsonDocument(QJsonObject{{u"code"_s, u"not_allowed"_s},
                                      {u"message"_s, u"A way into a console is for a person's browser"_s}})
                .toJson();
        StandIn refusing([&](const Asked&) { return Answered{403, no}; });
        refusing.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(refusing.address()).ok());
        const base::Result<QUrl> refused =
            answerTo<QUrl>([&](const auto& done) { client.askConsole(u"s"_s, itsMark(), done); });
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("not_allowed"));
        QCOMPARE(refused.error().message, std::string("A way into a console is for a person's browser"));

        const QByteArray program =
            QJsonDocument(QJsonObject{{u"url"_s, u"file:///C:/Windows/System32/calc.exe"_s}}).toJson();
        StandIn odd([&](const Asked&) { return Answered{200, program}; });
        odd.saysItIs = core::testing::aQkvm040;
        QVERIFY(client.setAddress(odd.address()).ok());
        const base::Result<QUrl> none =
            answerTo<QUrl>([&](const auto& done) { client.askConsole(u"s"_s, itsMark(), done); });
        QVERIFY(!none.ok());
        QCOMPARE(none.error().code, std::string("bad_answer"));
    }

    void theSavedActionsAreAsked()
    {
        StandIn server([](const Asked&) {
            return Answered{
                200,
                R"({"actions": [{"id": "a1b2", "name": "Lock", "kind": "keys", "keys": "MetaLeft,KeyL", "enter": false,
                                 "danger": false, "changed": 1}]})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<QList<core::SavedAction>> saved =
            answerTo<QList<core::SavedAction>>([&](const auto& done) { client.askSavedActions(done); });
        QVERIFY(saved.ok());
        QCOMPARE(saved.value().size(), 1);
        QCOMPARE(saved.value().constFirst().name, u"Lock"_s);
        QCOMPARE(server.asked[0].method, QByteArray("GET"));
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/actions"));
    }

    void theComputersAKvmCanWakeAreAsked()
    {
        StandIn server([](const Asked&) {
            return Answered{200, R"({"targets": [{"mac": "00:11:22:aa:bb:cc", "name": "NAS"}]})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<QList<core::WakeTarget>> targets =
            answerTo<QList<core::WakeTarget>>([&](const auto& done) { client.askWakeTargets(u"a b/c"_s, {}, done); });
        QVERIFY(targets.ok());
        QCOMPARE(targets.value().size(), 1);
        QCOMPARE(targets.value().constFirst().mac, u"00:11:22:aa:bb:cc"_s);
        QCOMPARE(server.asked[0].method, QByteArray("GET"));
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/devices/a%20b%2Fc/wol"));
    }

    void anAnswerThatIsTooLargeIsCutOff()
    {
        StandIn server([](const Asked&) { return Answered{200, QByteArray(core::largestAnswerBytes + 1000, ' ')}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string("too_large"));
    }

    void anAnswerIsNotTakenInBeyondItsLimitWhileThisThreadIsBusy_data()
    {
        // Which question: the wall (0), what answers there (1: asked by itself, finish), a picture (2: its question
        // made with its mark, which is the question's own: askSnapshot), and each way of asking that sends a body: a
        // sign-in (3), an action (4), a live picture's pass (5), a change of media (6: its removal), an upload (7: a
        // body read as it goes) and the wall's order (8: a PUT). And whether this thread is busy once the server
        // answers (it answers when let go of), or is held at the first word said to the question once it is made, the
        // server answering at once (held_at.h). Qt starts a GET from inside get(), and its own thread reads the answer
        // without a bound until the reply's bound reaches it by a word queued to it, and never counts what it took
        // before that (Qt 6.12: QNetworkReplyHttpImpl, QHttpThreadDelegate): so the bound is told the reply the moment
        // it is made, before any word (sendOut). (Told after the picture's mark, four connects and a sweep of the list,
        // as before, Qt's thread took all the server sent meanwhile: outside review of 0.2.1.) A question with a
        // body Qt starts a turn later, and the bound told before that reached nobody: Qt's thread read its answer
        // without one (outside review of 0.2.1). So Qt's start of it is given at once, and the bound told right after,
        // with no turn of this thread between (boundAtOnce: the outside review of 0.2.1, 3.8). No row holds this thread
        // there: held right after the start, nothing of such a question goes (Qt's thread waits for this one for its
        // body: 0 bytes answered in a hold of 1.5 s on vm17, 2026-12-02), so no answer comes then. What is said of
        // each: the code of its end, and of those that do something, its words.
        // All that is of Qt's lines, which are those over HTTPS now: rows of their own. None of them is held at the
        // first word to it: the certificate is judged on this thread, and nothing goes before that. And what only asks
        // shows nothing there by how much is taken: Qt's thread mostly leaves off after some 130 KB until this thread
        // turns again, told a bound or none (measured on 2026-12-22, 21 rows of each). So that row (2) shows that its
        // bound was told before the first word to it, and that no more was taken; not what Qt makes of the bound. In
        // the clear the lines are the program's own (ServerLines), and a thread that is busy takes nothing off them.
        QTest::addColumn<int>("question");
        QTest::addColumn<int>("hold");        // 0: busy as it comes; 1: at the first word to it; 2: 0, its bound seen
        QTest::addColumn<QByteArray>("code"); // empty: any refusal
        QTest::addColumn<QByteArray>("message");
        const QByteArray cutOff = "qKVM said yes, and its answer was cut off: it is larger than is taken."_ba;
        const QByteArray unreachable(core::ServerClient::unreachable);
        QTest::newRow("the wall, this thread busy as it comes") << 0 << 0 << "too_large"_ba << QByteArray();
        QTest::newRow("what answers there, this thread busy as it comes") << 1 << 0 << QByteArray() << QByteArray();
        QTest::newRow("a picture, this thread held at the first word to its question")
            << 2 << 1 << "too_large"_ba << QByteArray();
        QTest::newRow("a sign-in, this thread busy as it comes") << 3 << 0 << "too_large"_ba << QByteArray();
        QTest::newRow("an action, this thread busy as it comes") << 4 << 0 << unreachable << cutOff;
        QTest::newRow("a live picture's pass, this thread busy as it comes")
            << 5 << 0 << "too_large"_ba << QByteArray();
        QTest::newRow("a change of media, this thread busy as it comes") << 6 << 0 << unreachable << cutOff;
        QTest::newRow("an upload, this thread busy as it comes") << 7 << 0 << unreachable << cutOff;
        QTest::newRow("the wall's order (a PUT), this thread busy as it comes")
            << 8 << 0 << "too_large"_ba << QByteArray();
        QTest::newRow("over TLS, the wall") << 0 << 2 << "too_large"_ba << QByteArray();
        QTest::newRow("over TLS, a sign-in") << 3 << 0 << "too_large"_ba << QByteArray();
        QTest::newRow("over TLS, an action") << 4 << 0 << unreachable << cutOff;
        QTest::newRow("over TLS, an upload") << 7 << 0 << unreachable << cutOff;
        QTest::newRow("over TLS, the wall's order (a PUT)") << 8 << 0 << "too_large"_ba << QByteArray();
    }

    void anAnswerIsNotTakenInBeyondItsLimitWhileThisThreadIsBusy()
    {
        // A server that answers with no length, and goes on as fast as its line takes it, while this thread is busy
        // elsewhere, as the interface may be for a second: what this program takes off its line of that stays within
        // what the answer may be and a read of what Windows holds at this end (Qt's: server_client.cpp says it; in the
        // clear, within what a line of this program's own holds, whatever the answer may be), and the rest waits with
        // Windows and the server, which is held back. Then it is cut off, as one too
        // large. (Without a limit on what a reply gathers, Qt took all of it into this program on its own thread
        // meanwhile.) Two seconds, or a second and a half held, are far longer than the line takes over the 96
        // megabytes here, and only a program that takes more than it may is told so by them; what is counted is what
        // Windows says came to this program's end of the line and was taken off it (line_ends.h).
        QFETCH(int, question);
        QFETCH(int, hold);
        QFETCH(QByteArray, code);
        QFETCH(QByteArray, message);
        qsizetype largest = core::largestAnswerBytes;
        if (question == 1) {
            largest = core::largestHealthBytes;
        } else if (question == 2) {
            largest = core::largestPictureBytes;
        }
        const bool overTls = QByteArrayView(QTest::currentDataTag()).startsWith("over TLS");
        Gusher server(qint64{96} * 1024 * 1024, busyAsking(question), hold == 1,
                      overTls ? std::optional(tls("first")) : std::nullopt);
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        if (overTls) {
            client.setKnownCertificate(sha256Of("first"));
        }
        std::optional<base::Error> said; // of the answer: one of no code for a yes
        const auto told = [&said](const auto& answer) { said = answer ? base::Error{} : base::Error(answer.error()); };
        const auto ask = [&] {
            if (question == 0) {
                client.askWall(told);
            } else if (question == 1) {
                client.askHealth(told);
            } else if (question == 2) {
                client.askSnapshot(u"nas"_s, 480, 0.5, {}, told);
            } else if (question == 3) {
                client.signIn(u"anna"_s, u"synthetic password"_s, {}, false, told);
            } else if (question == 4) {
                client.act(u"nas"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told);
            } else if (question == 5) {
                client.askLive(u"nas"_s, {}, told);
            } else if (question == 6) {
                client.deleteMedia(u"nas"_s, u"busy.iso"_s, u"nas"_s, itsMark(), told);
            } else if (question == 7) {
                auto image = std::make_unique<QBuffer>();
                image->setData(QByteArray(4096, 'i'));
                static_cast<void>(image->open(QIODevice::ReadOnly));
                static_cast<void>(
                    client.uploadMedia(u"nas"_s, u"busy.iso"_s, u"nas"_s, itsMark(), std::move(image), told));
            } else {
                client.arrange({u"nas"_s}, told);
            }
        };
        // (What waits at this end of the line as well, at that moment: see below.)
        qint64 waitingThen = -1;
        const auto takenOff = [&server, &waitingThen] {
            const core::testing::Socket end = core::testing::socketOfThisProgram(server.askedFrom(), server.port());
            if (end == core::testing::noSocket) {
                return qint64{-1};
            }
            const qint64 taken = core::testing::takenOffAt(end) - Gusher::head().size();
            waitingThen = core::testing::waitingAt(end);
            return taken;
        };
        qint64 taken = -1;
        qint64 sentThen = -1;
        qint64 boundThen = -1;
        // (A second and a half: the server sends beyond the bound well within it, also on a loaded VM, so that the
        // bound is what holds it back. Outside review of 0.2.1.)
        const auto atTheEnd = [&] {
            taken = takenOff();
            sentThen = server.sent();
        };
        if (hold == 1) {
            const core::testing::HeldAt held(QEvent::DynamicPropertyChange, u"/api/v1/devices/nas/snapshot"_s, 1500,
                                             atTheEnd);
            ask();
            QVERIFY(QTest::qWaitFor([&said] { return said.has_value(); }, 20'000));
            QVERIFY(held.held);
            boundThen = held.boundThen;
        } else {
            {
                const core::testing::HeldAt seenAt(QEvent::DynamicPropertyChange, u"/api/v1/wall"_s, 0);
                ask();
                // (Where the bound is asked for below, both: the server has a thread of its own, and may have the
                // question before this one hears that it went.)
                QVERIFY2(QTest::qWaitFor([&] { return server.askedFrom() != 0 && (hold != 2 || seenAt.held); }, 20'000),
                         "it was never asked, or never said to have gone");
                boundThen = seenAt.boundThen;
            }
            const core::testing::Socket end = core::testing::socketOfThisProgram(server.askedFrom(), server.port());
            QVERIFY2(end != core::testing::noSocket, "this program's end of the line was not found");
            // The server answers only now, while this thread is busy, so that nothing of its answer is read here before
            // (read here, it is cut off at its limit at once).
            server.letGo();
            QThread::sleep(2);
            taken = core::testing::takenOffAt(end) - Gusher::head().size();
            waitingThen = core::testing::waitingAt(end);
            sentThen = server.sent();
            QVERIFY(QTest::qWaitFor([&said] { return said.has_value(); }, 20'000));
        }
        // (A line of the program's own holds a frame of 256 KiB with its head on its socket's thread, and as much in
        // that socket, until this thread takes it: server_lines.cpp, device_line.h.)
        const qint64 ofTheLine = 2 * (qint64{256} * 1024 + core::DeviceLine::mostFrameHeadBytes);
        const qint64 bound = overTls ? largest + 1 : ofTheLine;
        // (And never more than Qt's lines were held to, where an answer may be less than a line holds.)
        const qint64 most = std::min<qint64>(bound, largest + 1) + qint64{1024} * 1024;
        const QString seen =
            u"taken off the line: %1 (it may be %2), of %3 sent, %4 waiting at this end; the bound at the hold: %5"_s
                .arg(QString::number(taken), QString::number(most), QString::number(sentThen),
                     QString::number(waitingThen), QString::number(boundThen));
        qInfo().noquote() << seen;
        QVERIFY2(taken >= 0 && taken <= most, qPrintable(seen));
        // The server sent beyond the bound meanwhile, held or busy: else the row shows nothing (a hold before the
        // question went, or a server that did not press on, passes with nothing sent; the outside review of 0.2.1,
        // 3.14). And a hold at the first word to the question was where its bound was told it already.
        if (hold == 2) {
            QCOMPARE(boundThen, bound);
        } else {
            QVERIFY2(sentThen > bound, qPrintable(seen));
        }
        // And it was the line that held the server back, not its own pace: of what it sent, some waits at this end,
        // not taken off (a server that sent just over the bound and no more, slow on a loaded PC, would have all of it
        // taken by a program that took what it was sent: nothing waits then). Where the server is held it is by a line
        // that is full, the receiving end's queue filled first, so what waits there is more than nothing. (The outside
        // re-check of 0.2.1, 3.14: a count just over the bound proved no more than that the server sent it.)
        QVERIFY2(waitingThen > 0, qPrintable(seen));
        if (hold == 1) {
            QVERIFY2(boundThen > 0, qPrintable(seen));
        }
        const base::Error got = said.value_or(base::Error{"none", {}});
        QVERIFY2(!got.code.empty(), "an answer larger than it may be was taken");
        if (!code.isEmpty()) {
            QCOMPARE(QByteArray::fromStdString(got.code), code);
        }
        if (!message.isEmpty()) {
            QCOMPARE(QByteArray::fromStdString(got.message), message);
        }
    }

    void brokenJsonIsRefused()
    {
        StandIn server([](const Asked&) { return Answered{200, R"({"interval": 1, "devices": [)"}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string("bad_answer"));
    }

    void anAnswerThatBreaksOffIsNoAnswer()
    {
        // The server says how long its answer is, sends less, and the line falls under it. What
        // came is read as nothing: half a picture is no picture, and of something that was
        // asked of a machine nobody knows whether it was done.
        const QByteArray jpeg = QByteArray::fromHex("ffd8ffe000104a464946") + QByteArray(20'000, 'x');
        const QByteArray done = R"({"ok": true, "note": null})";
        const QByteArray file = "{\"format\": \"qkvm-export\", \"sealed\": {\"v\": 1}}";
        // How much of each answer comes before the line falls: all but the last of it; or all
        // of it, with more said to follow (the one cut after which what came still reads whole).
        bool allOfIt = false;
        StandIn server([&](const Asked& asked) {
            // (After an answer that broke off, what answers there is asked what it is before
            // anything else goes to it, and before an action: a qKVM 0.4.0, here.)
            if (asked.path == "/healthz") {
                return Answered{200, core::testing::aQkvm040};
            }
            const bool picture = asked.path.contains("/snapshot");
            const QByteArray whole = picture ? jpeg : asked.path == "/api/v1/export" ? file : done;
            const qsizetype missing = allOfIt ? 0 : whole.size() / 4;
            Answered cut(200, whole.first(whole.size() - missing), picture ? "image/jpeg"_ba : "application/json"_ba);
            cut.shortBy = static_cast<int>(missing) + (allOfIt ? 9 : 0);
            return cut;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        for (const bool whole : {false, true}) {
            allOfIt = whole;
            const base::Result<core::Snapshot> picture = answerTo<core::Snapshot>(
                [&](const auto& told) { client.askSnapshot(u"nas"_s, 480, 0.5, itsMark(), told); });
            QVERIFY2(!picture.ok(), "a picture that broke off was handed on as a picture");
            QCOMPARE(picture.error().code, std::string(core::ServerClient::unreachable));
            QCOMPARE(picture.error().message, std::string("qKVM's answer broke off before all of it had come."));
            const base::Result<core::Done> acted = answerTo<core::Done>(
                [&](const auto& told) { client.act(u"nas"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told); });
            QVERIFY2(!acted.ok(), "an answer that broke off was taken for the machine's word that it is done");
            QCOMPARE(acted.error().code, std::string(core::ServerClient::unreachable));
            // That is no refusal: it may have been done, and is not asked a second time.
            QVERIFY(client.mayHaveBeenDone(u"any"_s, acted.error()));
            const base::Result<core::WallFile> written = answerTo<core::WallFile>(
                [&](const auto& told) { client.exportWall(u"my own"_s, u"for the file"_s, {u"devices"_s}, told); });
            QVERIFY2(!written.ok(), "a file that broke off was handed on to be written");
            QCOMPARE(written.error().code, std::string(core::ServerClient::unreachable));
        }
        QTest::qWait(300);
        QCOMPARE(server.count("/api/v1/devices/nas/actions"), 2);
        QCOMPARE(server.asked.size() - server.count("/healthz"), 6);
    }

    void aServerThatSendsElsewhereIsNotFollowed()
    {
        StandIn server(
            [](const Asked&) { return Answered{302, {}, "text/plain", {"Location: http://127.0.0.1:1/elsewhere"}}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!wall.ok());
        QCOMPARE(server.asked.size(), 1);
    }

    void aFileOfTheWallIsAskedForWithThePasswordTypedAgain()
    {
        StandIn server([](const Asked&) {
            return Answered{
                200,
                "{\"format\": \"qkvm-export\", \"sealed\": {\"v\": 1}}",
                "application/json",
                {"Content-Disposition: attachment; filename=\"qkvm-2026-10-11.qkvm\"", "X-QKVM-Not-Opened: 1"}};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const base::Result<core::WallFile> file = answerTo<core::WallFile>([&](const auto& done) {
            client.exportWall(u"my own"_s, u"for the file"_s, {u"devices"_s, u"actions"_s}, done);
        });
        QVERIFY(file.ok());
        QCOMPARE(file.value().text, QByteArray("{\"format\": \"qkvm-export\", \"sealed\": {\"v\": 1}}"));
        QCOMPARE(file.value().notOpened, 1);
        QCOMPARE(server.asked.size(), 1);
        QCOMPARE(server.asked[0].method, QByteArray("POST"));
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/export"));
        QCOMPARE(server.asked[0].headers.value("x-qkvm"), QByteArray("1"));
        QCOMPARE(server.asked[0].headers.value("cookie"), QByteArray("qkvm_session=s1"));
        QCOMPARE(QJsonDocument::fromJson(server.asked[0].body).object(),
                 (QJsonObject{{u"password"_s, u"my own"_s},
                              {u"passphrase"_s, u"for the file"_s},
                              {u"parts"_s, QJsonArray{u"devices"_s, u"actions"_s}}}));
    }

    void aFileAndWhatIsSaidOfOneMayBeLargerThanAnyOtherAnswer()
    {
        // A wall of two thousand machines, with a certificate each, is megabytes.
        const QByteArray large =
            "{\"format\": \"qkvm-export\", \"devices\": [" + QByteArray(core::largestAnswerBytes + 1000, ' ') + "]}";
        QJsonArray leftOut;
        for (int number = 0; number < 3000; ++number) {
            leftOut.append(QString(1000, u'a'));
        }
        const QByteArray told = QJsonDocument(QJsonObject{{u"encrypted"_s, false},
                                                          {u"devices"_s, QJsonValue::Null},
                                                          {u"actions"_s, QJsonValue::Null},
                                                          {u"alerts"_s, QJsonValue::Null},
                                                          {u"wall"_s, QJsonValue::Null},
                                                          {u"left_out"_s, leftOut}})
                                    .toJson(QJsonDocument::Compact);
        QVERIFY(told.size() > core::largestAnswerBytes);
        StandIn server(
            [&](const Asked& asked) { return Answered{200, asked.path == "/api/v1/export" ? large : told}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const base::Result<core::WallFile> file = answerTo<core::WallFile>(
            [&](const auto& done) { client.exportWall(u"my own"_s, {}, {u"devices"_s}, done); });
        QVERIFY(file.ok());
        QCOMPARE(file.value().text.size(), large.size());
        const base::Result<core::FileContents> read =
            answerTo<core::FileContents>([&](const auto& done) { client.readFile(large, {}, done); });
        QVERIFY(read.ok());
        QCOMPARE(read.value().leftOut.size(), 200);
        // (And the file went to the server whole.)
        QCOMPARE(QJsonDocument::fromJson(server.asked[1].body).object()["file"_L1].toString().size(), large.size());
    }

    void aWrongPasswordForAFileIsTheServersWordAndNotTheSessionsEnd()
    {
        StandIn server(
            [](const Asked&) { return Answered{401, R"({"code": "bad_password", "message": "Wrong password"})"}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const base::Result<core::WallFile> file = answerTo<core::WallFile>(
            [&](const auto& done) { client.exportWall(u"not it"_s, {}, {u"devices"_s}, done); });
        QVERIFY(!file.ok());
        QCOMPARE(file.error().code, std::string("bad_password"));
        QCOMPARE(file.error().message, std::string("Wrong password"));
    }

    void aFileIsReadAndTakenInByTheServer()
    {
        const QByteArray told =
            R"({"encrypted": false, "secrets": false, "made": 1791676800, "program": "0.1.0", "devices": [], "actions": null, "alerts": null, "wall": {}, "left_out": []})";
        StandIn server([&](const Asked& asked) {
            return asked.path == "/api/v1/import/read"
                       ? Answered{200, told}
                       : Answered{200,
                                  R"({"devices": 2, "actions": 0, "alerts": false, "wall": false, "left_out": []})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const QByteArray file = "{\"devices\": []}";
        const base::Result<core::FileContents> read =
            answerTo<core::FileContents>([&](const auto& done) { client.readFile(file, u"of the file"_s, done); });
        QVERIFY(read.ok());
        QCOMPARE(read.value().program, u"0.1.0"_s);
        QVERIFY(read.value().devices.has_value());
        QCOMPARE(server.asked[0].method, QByteArray("POST"));
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/import/read"));
        QCOMPARE(QJsonDocument::fromJson(server.asked[0].body).object(),
                 (QJsonObject{{u"file"_s, u"{\"devices\": []}"_s}, {u"passphrase"_s, u"of the file"_s}}));

        const base::Result<core::Taken> taken = answerTo<core::Taken>(
            [&](const auto& done) { client.takeFile(file, u"of the file"_s, {u"devices"_s}, done); });
        QVERIFY(taken.ok());
        QCOMPARE(taken.value().devices, 2);
        QCOMPARE(server.asked[1].path, QByteArray("/api/v1/import"));
        QCOMPARE(QJsonDocument::fromJson(server.asked[1].body).object(),
                 (QJsonObject{{u"file"_s, u"{\"devices\": []}"_s},
                              {u"passphrase"_s, u"of the file"_s},
                              {u"take"_s, QJsonArray{u"devices"_s}}}));
    }

    void aFileThatIsNotOneIsRefusedInTheServersWords()
    {
        StandIn server([](const Asked& asked) {
            return asked.path == "/api/v1/import/read"
                       ? Answered{422,
                                  R"({"code": "passphrase_needed", "message": "This file is encrypted. Enter the passphrase it was made with."})"}
                       : Answered{401, R"({"code": "unauthorized", "message": "Sign in first"})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const base::Result<core::FileContents> read =
            answerTo<core::FileContents>([&](const auto& done) { client.readFile("{}", {}, done); });
        QVERIFY(!read.ok());
        QCOMPARE(read.error().code, std::string("passphrase_needed"));
        // A session that is gone is that, as for every call but the one that asks for a password.
        const base::Result<core::Taken> taken =
            answerTo<core::Taken>([&](const auto& done) { client.takeFile("{}", {}, {u"devices"_s}, done); });
        QVERIFY(!taken.ok());
        QCOMPARE(taken.error().code, std::string(core::ServerClient::signedOut));
    }

    void aServerThatIsNotThereIsToldAsThat()
    {
        // A port nothing listens on.
        const core::testing::NobodyThere nobody;
        core::ServerClient client;
        QVERIFY(client.setAddress(nobody.address()).ok());
        const base::Result<core::Session> session =
            answerTo<core::Session>([&](const auto& done) { client.askSession(done); });
        QVERIFY(!session.ok());
        QCOMPARE(session.error().code, std::string(core::ServerClient::unreachable));
    }

    void nothingIsHandedToACallerThatIsGone()
    {
        StandIn server([](const Asked&) { return Answered{200, R"({"interval": 1, "devices": []})"}; });
        bool called = false;
        {
            core::ServerClient client;
            QVERIFY(client.setAddress(server.address()).ok());
            client.askWall([&](const base::Result<core::Wall>&) { called = true; });
        }
        QTest::qWait(300);
        QVERIFY(!called);
    }

    void everyQuestionGoesToTheVersionOfTheApiThisProgramSpeaks()
    {
        // The stand-in says yes to whatever comes: what counts here is where each question went.
        // (Of itself it says what a QKVM 0.4.0 says: an answer that is none is contact lost, and
        // what had not left by then is given up, which is not what this is about; and what acts
        // on a machine goes to no other. Each call of a machine names it, as to such a server.)
        StandIn server([](const Asked& asked) {
            return asked.path == "/healthz" ? Answered{200, core::testing::aQkvm040} : Answered{200, "{}"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        // What each asking is given to tell its answer to: the asking is counted, and the answer
        // when it comes.
        int asked = 0;
        int answered = 0;
        const auto noted = [&asked, &answered] {
            ++asked;
            return [&answered](const auto&) { ++answered; };
        };

        // Every asking the client has, each once, and each when the one before was answered: a
        // "{}" is no QKVM's answer to most of them, which is contact lost, and what has not left
        // by then is given up (it would never be seen where it goes). One that is added to the
        // client is added here: only then is it seen where it goes.
        const auto came = [&asked, &answered] {
            return QTest::qWaitFor([&asked, &answered] { return answered == asked; }, 20000);
        };
        client.askHealth(noted());
        QVERIFY(came());
        client.askSession(noted());
        QVERIFY(came());
        client.signIn(u"anna"_s, u"correct horse"_s, u"123456"_s, true, noted());
        QVERIFY(came());
        client.openDisplay("qkvm_" + QByteArray(43, 'k'), noted());
        QVERIFY(came());
        client.askWall(noted());
        QVERIFY(came());
        client.arrange({u"a b/c"_s}, noted());
        QVERIFY(came());
        client.askStatus(noted());
        QVERIFY(came());
        client.askSnapshot(u"a b/c"_s, 480, 0.5, itsMark(), noted());
        QVERIFY(came());
        client.exportWall(u"my own"_s, u"for the file"_s, core::wallFileParts(), noted());
        QVERIFY(came());
        client.readFile("{}", u"of the file"_s, noted());
        QVERIFY(came());
        client.takeFile("{}", u"of the file"_s, core::wallFileParts(), noted());
        QVERIFY(came());
        client.askLive(u"a b/c"_s, itsMark(), noted());
        QVERIFY(came());
        // (The stand-in's yes holds no pass: the question goes out, and no line is opened for it.)
        client.openLive(u"a b/c"_s, itsMark(), core::Live::Need{1280, 20}, noted());
        QVERIFY(came());
        client.act(u"a b/c"_s, atItsTile(core::Action::press(u"ShiftLeft"_s)), noted());
        QVERIFY(came());
        client.askSavedActions(noted());
        QVERIFY(came());
        client.askConsole(u"a b/c"_s, itsMark(), noted());
        QVERIFY(came());
        client.askWakeTargets(u"a b/c"_s, itsMark(), noted());
        QVERIFY(came());
        client.signOut(noted());
        QVERIFY(came());
        // (Every one of them reached the server, and beside them only what the server says of
        // itself, which is asked anew after an answer that was none: said with where each went.)
        QByteArrayList went;
        for (const Asked& one : std::as_const(server.asked)) {
            went.append(one.path);
        }
        QVERIFY2(server.asked.size() - server.count("/healthz") == asked - 1, went.join(' ').constData());

        // What the server says of itself has one place, whatever version it speaks. Everything
        // else is under the version this program speaks, and nowhere else.
        const QByteArray versioned = "/api/" + QByteArray(core::spokenApi.data(), core::spokenApi.size()) + '/';
        QCOMPARE(versioned, QByteArray("/api/v1/"));
        int ofItself = 0;
        for (const Asked& one : std::as_const(server.asked)) {
            if (one.path == "/healthz") {
                ++ofItself;
                continue;
            }
            QVERIFY2(one.path.startsWith(versioned) && one.path.size() > versioned.size(), one.path.constData());
        }
        QVERIFY(ofItself >= 1);

        // And so is a machine's live line, which is no question like the others.
        const std::unique_ptr<core::LiveLink> line =
            client.openLive(u"a b/c"_s, "p4ss-for-one-line_0123456789", {1280, 20});
        QTRY_COMPARE(server.live.lines, 1);
        QVERIFY2(server.live.path.startsWith(versioned), server.live.path.constData());
    }

    // --- a machine live, as a wall asks the place its machines come from for it ---

    void aMachineIsHadLiveByThePassAndThenTheLine()
    {
        StandIn server(
            [](const Asked&) { return Answered{200, R"({"v": 2, "ticket": "p4ss-for-one-line_0123456789"})"}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        core::WallSource& source = client;
        std::unique_ptr<core::Live> live;
        QList<base::Error> refused;
        source.openLive(u"a b"_s, {}, {1280, 20}, [&](base::Result<std::unique_ptr<core::Live>> made) {
            if (made) {
                live = std::move(made).value();
            } else {
                refused.append(made.error());
            }
        });
        // Nothing is handed over before the server has answered.
        QVERIFY(live == nullptr);
        QTRY_VERIFY(live != nullptr);
        QVERIFY(refused.isEmpty());
        // The pass was asked for as everything is asked, with the session.
        QCOMPARE(server.asked.size(), 1);
        QCOMPARE(server.asked[0].method, QByteArray("POST"));
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/devices/a%20b/live"));
        QCOMPARE(server.asked[0].headers.value("cookie"), QByteArray("qkvm_session=s1"));
        // And the line opened with it: the pass is its first word, with what was asked for, and
        // the session is not on it.
        QList<QByteArray> pictures;
        connect(live.get(), &core::Live::pictureCame, live.get(),
                [&](const core::Live::Picture& picture) { pictures.append(picture.data); });
        QTRY_COMPARE(server.live.lines, 1);
        QCOMPARE(server.live.path, QByteArray("/api/v1/devices/a%20b/live"));
        QVERIFY(!server.live.headers.contains("cookie"));
        QTRY_COMPARE(server.live.said.size(), 1);
        QCOMPARE(server.live.said.at(0)[u"ticket"_s].toString(), u"p4ss-for-one-line_0123456789"_s);
        QCOMPARE(server.live.said.at(0)[u"max_w"_s].toInt(), 1280);
        QCOMPARE(server.live.said.at(0)[u"max_fps"_s].toInt(), 20);
        QTRY_VERIFY(live->isOpen());
        // What comes over the line comes out of what was handed over, and that ends the line.
        server.live.send(2, true, 1, 0, "a JPEG");
        QTRY_COMPARE(pictures, (QList<QByteArray>{"a JPEG"}));
        live->close();
        QTRY_VERIFY(!server.live.isConnected());
        QCOMPARE(server.asked.size(), 1);
    }

    void aServerThatHasNoLivePictureOfTheMachineOpensNoLine()
    {
        StandIn server([](const Asked&) {
            return Answered{404, R"({"code": "no_live", "message": "This machine has no live picture"})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        QList<base::Error> refused;
        int handedOver = 0;
        client.openLive(u"a"_s, {}, {800, 30}, [&](const base::Result<std::unique_ptr<core::Live>>& made) {
            if (made) {
                ++handedOver;
            } else {
                refused.append(made.error());
            }
        });
        QTRY_COMPARE(refused.size(), 1);
        // The server's own words, as for every question.
        QCOMPARE(refused[0].code, std::string("no_live"));
        QCOMPARE(refused[0].message, std::string("This machine has no live picture"));
        QTest::qWait(200);
        QCOMPARE(handedOver, 0);
        QCOMPARE(server.live.lines, 0);
        QCOMPARE(server.asked.size(), 1);
    }

    void aPassIsNotSaidToAnotherServerThanTheOneThatGaveIt()
    {
        // The first is slow to give its pass, and another server is named meanwhile.
        StandIn first([](const Asked&) {
            Answered late{200, R"({"v": 2, "ticket": "p4ss-for-one-line_0123456789"})"};
            late.afterMs = 300;
            return late;
        });
        StandIn second([](const Asked&) { return Answered{200, "{}"}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(first.address()).ok());
        client.setSession("s1");
        QList<base::Error> refused;
        int handedOver = 0;
        client.openLive(u"a"_s, {}, {800, 30}, [&](const base::Result<std::unique_ptr<core::Live>>& made) {
            if (made) {
                ++handedOver;
            } else {
                refused.append(made.error());
            }
        });
        QTRY_COMPARE(first.asked.size(), 1);
        QVERIFY(client.setAddress(second.address()).ok());
        // Whoever asked is told once, and no line is opened: not to the server that was named
        // since, which would hear the first one's pass, and not to the one that was left. (Qt
        // gives up a question that is out when another server is named, so the pass never comes;
        // where it came all the same, the client's own rule is in its way.)
        QTRY_COMPARE(refused.size(), 1);
        QCOMPARE(refused[0].code, std::string(core::ServerClient::unreachable));
        QTest::qWait(400);
        QCOMPARE(handedOver, 0);
        QCOMPARE(second.live.lines, 0);
        QCOMPARE(first.live.lines, 0);
        QVERIFY(second.asked.isEmpty());
    }

    // 0.4.0: a live line's pass is asked for the machine the view that asks shows at the tile, `?target=` as the view
    // took it from the wall it showed; none for a view of a wall that names none (a server before 0.4.0), as before.
    // Never for what an answer of the wall's that came to this client named: the outside review of 0.2.1, 3.2 (a wall
    // asked before a sign-out, and answered after the next sign-in to the same server, named the machine of before at
    // the tile, and the pass was asked for that one while the views showed another). Where the tile is at another
    // machine by then, the server gives no pass (409 machine_changed), and the wall is asked for again.
    void aLivePassIsAskedForTheMachineTheViewShows()
    {
        const QByteArray mark = "9f86d081884c7d659a2feaa0c55ad015";
        const QByteArray before = "0123456789abcdef0123456789abcdef";
        QByteArray wall = R"({"devices": []})";
        bool wallHeld = false;
        bool refuses = false;
        StandIn server([&](const Asked& asked) {
            // (What it is, as a server that names its machines says it: a pass for a machine named is asked after that
            // word, once a wall that names them was heard; the seventh re-check of the outside review of 0.2.1, r3.1.)
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": "0.4.0", "api": ["v1"]})"};
            }
            if (asked.path == "/api/v1/wall") {
                Answered answer{200, wall};
                answer.streams = std::exchange(wallHeld, false);
                return answer;
            }
            if (asked.path == "/api/v1/logout") {
                return Answered{200, R"({"ok": true})"};
            }
            if (refuses) {
                return Answered{409, R"({"code": "machine_changed", "message": "NAS is not the machine you saw any )"
                                     R"(more. Nothing was sent: look at it again."})"};
            }
            return Answered{200, R"({"v": 2, "ticket": "p4ss-for-one-line_0123456789"})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        int wallAgain = 0;
        connect(&client, &core::ServerClient::wallToAskAgain, &client, [&] { ++wallAgain; });
        const auto pass = [&](const QByteArray& target) {
            return answerTo<QByteArray>(
                [&](const auto& told) { client.askLive(u"a b"_s, QString::fromLatin1(target), told); });
        };
        const auto lastPath = [&] { return server.asked.constLast().path; };
        // A view of a wall that names none: none.
        QVERIFY(pass({}).ok());
        QCOMPARE(lastPath(), QByteArray("/api/v1/devices/a%20b/live"));
        // The machine the view shows, whether or not any wall came here.
        QVERIFY(pass(mark).ok());
        QCOMPARE(lastPath(), "/api/v1/devices/a%20b/live?target=" + mark);
        // A wall asked under the sign-in before, held until after the next sign-in, naming the machine of before at the
        // tile: what the view shows is asked for, not that.
        wall = "{\"devices\": [{\"id\": \"a b\", \"target\": \"" + before + "\"}]}";
        wallHeld = true;
        QList<base::Result<core::Wall>> late;
        client.askWall([&late](const base::Result<core::Wall>& one) { late.append(one); });
        QTRY_VERIFY(server.isStreaming());
        QVERIFY(answerTo<void>([&](const auto& told) { client.signOut(told); }).ok());
        client.setSession("s2");
        server.endStream();
        QTRY_COMPARE(late.size(), 1);
        QVERIFY(pass(mark).ok());
        QCOMPARE(lastPath(), "/api/v1/devices/a%20b/live?target=" + mark);
        QCOMPARE(server.asked.constLast().headers.value("cookie"), QByteArray("qkvm_session=s2"));
        // Refused for another machine at the tile: in the server's words, and the wall is asked for again.
        QCOMPARE(wallAgain, 0);
        refuses = true;
        const base::Result<QByteArray> refused = pass(mark);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("machine_changed"));
        QTRY_COMPARE(wallAgain, 1);
    }

    // L5 of the fresh review of the 0.4.0 manners: a machine whose wall gave its `target` in a shape this program does
    // not know (a later server's longer mark, say) has its actions, its view and its live line's pass refused here,
    // with nothing sent and in words that say why; the other machines of that wall are asked as ever.
    void aMachineNamedInAnotherShapeIsSentNothingAndTheOthersAsEver()
    {
        const QByteArray mark = "9f86d081884c7d659a2feaa0c55ad015";
        StandIn server([&](const Asked& asked) {
            // (What it is, as a server that names its machines says it: what names its machine is sent after that word,
            // its wall heard; the seventh re-check of the outside review of 0.2.1, t3.1.)
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": "0.4.0", "api": ["v1"]})"};
            }
            if (asked.path == "/api/v1/wall") {
                return Answered{200, "{\"devices\": [{\"id\": \"a\", \"target\": \"" + mark + mark +
                                         "\"}, {\"id\": \"b\", \"target\": \"" + mark + "\"}]}"};
            }
            if (asked.path.contains("/live")) {
                return Answered{200, R"({"v": 2, "ticket": "p4ss-for-one-line_0123456789"})"};
            }
            return asked.method == "PUT" ? Answered{200, R"({"ok": true, "amt_view": "health"})"}
                                         : Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& told) { client.askWall(told); });
        QVERIFY(wall.ok());
        QCOMPARE(wall.value().machines.size(), 2);
        const core::Machine a = wall.value().machines.value(0);
        const core::Machine b = wall.value().machines.value(1);
        QCOMPARE(a.target, QString::fromLatin1(core::unknownMark));
        const auto aimed = [](const core::Machine& machine) {
            return core::aimed(core::Action::plain(u"atx_power_long"_s), machine, nullptr).value();
        };
        const qsizetype before = server.asked.size();
        const base::Result<core::Done> acted =
            answerTo<core::Done>([&](const auto& told) { client.act(u"a"_s, aimed(a), told); });
        QVERIFY(!acted.ok());
        QCOMPARE(acted.error().code, std::string(core::unknownMark));
        QCOMPARE(acted.error().message, std::string(core::unknownMarkSaid));
        QVERIFY(!client.mayHaveBeenDone(u"a"_s, acted.error()));
        const base::Result<QString> viewed =
            answerTo<QString>([&](const auto& told) { client.setView(u"a"_s, u"health"_s, a.target, told); });
        QVERIFY(!viewed.ok());
        QCOMPARE(viewed.error().code, std::string(core::unknownMark));
        const base::Result<QByteArray> passed =
            answerTo<QByteArray>([&](const auto& told) { client.askLive(u"a"_s, a.target, told); });
        QVERIFY(!passed.ok());
        QCOMPARE(passed.error().code, std::string(core::unknownMark));
        QTest::qWait(100);
        QCOMPARE(server.asked.size(), before);
        // The machine beside it: as ever.
        QVERIFY(answerTo<core::Done>([&](const auto& told) { client.act(u"b"_s, aimed(b), told); }).ok());
        QCOMPARE(server.asked.constLast().path, QByteArray("/api/v1/devices/b/actions"));
        QCOMPARE(QJsonDocument::fromJson(server.asked.constLast().body).object(),
                 (QJsonObject{{u"action"_s, u"atx_power_long"_s}, {u"target"_s, QString::fromLatin1(mark)}}));
        QVERIFY(answerTo<QString>([&](const auto& told) { client.setView(u"b"_s, u"health"_s, b.target, told); }).ok());
        QVERIFY(answerTo<QByteArray>([&](const auto& told) { client.askLive(u"b"_s, b.target, told); }).ok());
        QCOMPARE(server.asked.constLast().path, "/api/v1/devices/b/live?target=" + mark);
    }

    // 0.4.0 as released: a picture, the computers a KVM can wake, a way into a console and a list of images name the
    // machine they were asked for (`&target=`, `?target=`), as the page asks them. Asked with none (a server before
    // 0.4.0, this PC's own wall), each read is asked as before (the cases above hold those paths whole); a way into a
    // console, which acts on the machine, goes to no server so (olderServer: the outside security review of 0.3.0,
    // 8-F2). Where the tile is at another machine by then (409 machine_changed), each is told in the server's words and
    // has the wall asked for again, and is never asked again by itself; one of a mark in a shape this program does not
    // know is refused here, nothing asked.
    void whatIsReadOfAMachineNamesTheMachineItWasAskedFor()
    {
        const QByteArray mark = "9f86d081884c7d659a2feaa0c55ad015";
        const QByteArray jpeg = QByteArray::fromHex("ffd8ffe000104a464946") + QByteArray(2000, 'x');
        bool refuses = false;
        bool unmarkedList = false;
        StandIn server([&](const Asked& asked) {
            if (unmarkedList) {
                return Answered{200, R"({"images": [], "offers": {"drives": ["cd"], "where": "device"}, )"
                                     R"("mounted": null})"};
            }
            if (refuses) {
                return Answered{409, R"({"code": "machine_changed", "message": "NAS is not the machine you saw any )"
                                     R"(more. Nothing was sent: look at it again."})"};
            }
            if (asked.path.contains("/snapshot")) {
                return Answered{200, jpeg, "image/jpeg", {"X-KVM-Signal: 1"}};
            }
            if (asked.path.contains("/wol")) {
                return Answered{200, R"({"targets": [{"mac": "00:11:22:aa:bb:cc", "name": "NAS"}]})"};
            }
            if (asked.path.contains("/console")) {
                // (Built, not written out, as above: what moc reads may hold no two slashes in a row.)
                return Answered{
                    200, QJsonDocument(QJsonObject{{u"url"_s, u"https://192.168.1.60/console?pass=abc"_s}}).toJson()};
            }
            return Answered{200, R"({"images": [], "offers": {"drives": ["cd"], "where": "device"}, "mounted": null,)"
                                 R"( "listed": "5d41402abc4b2a76b9719d911017c592"})"};
        });
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        // (And one that heard no word of a qKVM 0.4.0, as of a server before it.)
        core::ServerClient before;
        QVERIFY(before.setAddress(server.address()).ok());
        before.setSession("s1");
        int wallAgain = 0;
        connect(&client, &core::ServerClient::wallToAskAgain, &client, [&] { ++wallAgain; });
        const QString target = QString::fromLatin1(mark);
        const auto read = [&](core::ServerClient& by, const QString& with) {
            QStringList codes;
            const auto codeOf = [&codes](const auto& answer) {
                codes.append(answer.ok() ? QString() : QString::fromStdString(answer.error().code));
            };
            codeOf(answerTo<core::Snapshot>([&](const auto& told) { by.askSnapshot(u"a b"_s, 480, 0.5, with, told); }));
            codeOf(
                answerTo<QList<core::WakeTarget>>([&](const auto& told) { by.askWakeTargets(u"a b"_s, with, told); }));
            codeOf(answerTo<QUrl>([&](const auto& told) { by.askConsole(u"a b"_s, with, told); }));
            codeOf(answerTo<core::MediaList>([&](const auto& told) { by.askMedia(u"a b"_s, with, told); }));
            return codes;
        };
        const auto pathsSince = [&](qsizetype from) {
            QList<QByteArray> paths;
            for (qsizetype at = from; at < server.asked.size(); ++at) {
                paths.append(server.asked.at(at).path);
            }
            return paths;
        };
        QCOMPARE(read(client, target), QStringList(4, QString()));
        QCOMPARE(pathsSince(0), (QList<QByteArray>{"/api/v1/devices/a%20b/snapshot?w=480&age=0.50&target=" + mark,
                                                   "/api/v1/devices/a%20b/wol?target=" + mark,
                                                   "/api/v1/devices/a%20b/console?target=" + mark,
                                                   "/api/v1/devices/a%20b/media?target=" + mark}));
        // With none: as before, but for the way into its console, which goes nowhere.
        QCOMPARE(read(before, {}),
                 (QStringList{QString(), QString(), QString::fromLatin1(core::olderServer), QString()}));
        QCOMPARE(pathsSince(4), (QList<QByteArray>{"/api/v1/devices/a%20b/snapshot?w=480&age=0.50",
                                                   "/api/v1/devices/a%20b/wol", "/api/v1/devices/a%20b/media"}));
        QCOMPARE(wallAgain, 0);
        // Refused for another machine at the tile: the server's words, and the wall asked for again, each.
        refuses = true;
        QCOMPARE(read(client, target), QStringList(4, u"machine_changed"_s));
        QTRY_COMPARE(wallAgain, 4);
        QCOMPARE(server.asked.size(), 11);
        // A mark in another shape: refused here, and nothing asked.
        refuses = false;
        QCOMPARE(read(client, QString::fromLatin1(core::unknownMark)),
                 QStringList(4, QString::fromLatin1(core::unknownMark)));
        QTest::qWait(100);
        QCOMPARE(server.asked.size(), 11);
        QCOMPARE(wallAgain, 4);
        // A list of images asked of the machine a tile is at, that says no mark of the machine it was made of (as every
        // server from 0.3.2 does): not understood, as nothing picked from it could be held to its machine (the outside
        // review of 0.2.1, 3.7). Asked with none (a server before 0.3.2), as ever.
        unmarkedList = true;
        const auto listOf = [&](core::ServerClient& by, const QString& with) {
            return answerTo<core::MediaList>([&](const auto& told) { by.askMedia(u"a b"_s, with, told); });
        };
        const base::Result<core::MediaList> unmarked = listOf(client, target);
        QVERIFY(!unmarked.ok());
        QCOMPARE(unmarked.error().code, std::string(core::MediaPlace::listedByNone));
        QCOMPARE(server.asked.constLast().path, "/api/v1/devices/a%20b/media?target=" + mark);
        QVERIFY(listOf(before, {}).ok());
        QCOMPARE(server.asked.constLast().path, QByteArray("/api/v1/devices/a%20b/media"));
    }

    // The outside review of 0.2.1, 3.1: once a server has said that it names the machine at each tile (a wall or a row
    // of how the machines are with a `target`, or its version, 0.4.0 or later), nothing that reads of a machine and
    // names none goes to it: the computers a KVM can wake, a list of images, a live line's pass, a picture. A server
    // 0.4.0 takes such a call as an older program's, and gives what is of whatever machine is at the tile by then (a
    // tile a 0.4 wall names none at). Refused here, nothing sent, in this program's words, and the wall asked for
    // again; so too for a call that waited for contact to come back, where what answers then says it is 0.4.0. A
    // server that names none (before 0.4.0) is sent them as ever; so is one put back to such a version, from a wall
    // asked after its last word of marks that names none; a wall asked before that word says nothing. (What acts on a
    // machine and names none goes to no server at all, from 0.4.0: the outside security review of 0.3.0, 8-F2, in
    // test_core_server_client_older.)
    void nothingThatNamesNoMachineGoesToAServerThatNamesThem()
    {
        const QByteArray mark = "9f86d081884c7d659a2feaa0c55ad015";
        QByteArray version = "0.3.1";
        const QByteArray unnamedWall = R"({"devices": [{"id": "a"}]})";
        QByteArray wall = unnamedWall;
        const QByteArray unnamedRows = R"({"a": {"state": "online"}})";
        QByteArray rows = unnamedRows;
        bool wallHeld = false;
        bool gateway = false;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
            }
            if (std::exchange(gateway, false)) {
                return Answered{502, "<html>Bad Gateway</html>"_ba, "text/html"_ba};
            }
            if (asked.path == "/api/v1/wall") {
                Answered answer{200, wall};
                answer.streams = std::exchange(wallHeld, false);
                return answer;
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200, rows};
            }
            if (asked.path.contains("/live")) {
                return Answered{200, R"({"v": 2, "ticket": "p4ss-for-one-line_0123456789"})"};
            }
            return Answered{404, R"({"code": "not_found", "message": "Unknown"})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        // (Its word of what it is is not asked again for its age here, however long this takes on a busy PC: that is
        // the next case's.)
        client.setVersionWordMs(600'000);
        int wallAgain = 0;
        connect(&client, &core::ServerClient::wallToAskAgain, &client, [&] { ++wallAgain; });
        const auto wallIs = [&] { return answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok(); };
        const auto rowsAre = [&] {
            return answerTo<QHash<QString, core::Status>>([&](const auto& told) { client.askStatus(told); }).ok();
        };
        // Everything that reads of machine "a" and names none: whether each went (whatever the server said to it) or
        // was refused here as not where it was; and how many questions of it reached the server (its words of what it
        // is apart).
        const auto everyUnnamed = [&] {
            const qsizetype before = server.asked.size();
            const int words = server.count("/healthz");
            QStringList told;
            const auto note = [&told](const auto& answer) {
                told.append(!answer.ok() && answer.error().code == core::notWhereItWas ? u"refused"_s : u"went"_s);
            };
            note(answerTo<QList<core::WakeTarget>>([&](const auto& done) { client.askWakeTargets(u"a"_s, {}, done); }));
            note(answerTo<core::MediaList>([&](const auto& done) { client.askMedia(u"a"_s, {}, done); }));
            note(answerTo<QByteArray>([&](const auto& done) { client.askLive(u"a"_s, {}, done); }));
            // (A picture of a tile that names none: refused as the rest, the outside re-check of 0.2.1, n3.7.)
            note(answerTo<core::Snapshot>([&](const auto& done) { client.askSnapshot(u"a"_s, 480, 0.5, {}, done); }));
            return std::pair{told, server.asked.size() - before - (server.count("/healthz") - words)};
        };
        const auto went = std::pair{QStringList(4, u"went"_s), qsizetype(4)};
        const auto refused = std::pair{QStringList(4, u"refused"_s), qsizetype(0)};
        const auto wakeTargets = [&] {
            return answerTo<QList<core::WakeTarget>>(
                [&](const auto& done) { client.askWakeTargets(u"a"_s, {}, done); });
        };
        // A server before 0.4.0: its word of what it is, its wall and its rows name none; all of it goes, as ever.
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        QVERIFY(wallIs());
        QVERIFY(rowsAre());
        QCOMPARE(everyUnnamed(), went);
        QCOMPARE(wallAgain, 0);
        // ...also a call that waited for contact to come back.
        gateway = true;
        QVERIFY(!wallIs());
        const int wakes = server.count("/api/v1/devices/a/wol");
        QVERIFY(wakeTargets().error().code != core::notWhereItWas);
        QCOMPARE(server.count("/api/v1/devices/a/wol"), wakes + 1);
        // A row that names the machine it was found at (the server put to 0.4.0 meanwhile): nothing that names none
        // goes from then on, and the wall is asked for again for what would have reached the machine.
        rows = "{\"a\": {\"state\": \"online\", \"target\": \"" + mark + "\"}}";
        QVERIFY(rowsAre());
        QCOMPARE(everyUnnamed(), refused);
        // (Every one of them has the wall asked for again.)
        QCOMPARE(wallAgain, 4);
        // A wall asked after that, that names none (the server put back to 0.3.x): as ever again.
        rows = unnamedRows;
        QVERIFY(wallIs());
        QCOMPARE(everyUnnamed(), went);
        // A wall that names the machine at one tile and none at the other: nothing that names none goes, of either;
        // what names its machine goes.
        wall = "{\"devices\": [{\"id\": \"a\"}, {\"id\": \"b\", \"target\": \"" + mark + "\"}]}";
        QVERIFY(wallIs());
        QCOMPARE(everyUnnamed(), refused);
        core::Action aimed = core::Action::plain(u"atx_power_short"_s);
        aimed.target = QString::fromLatin1(mark);
        // (It has the server's word asked after it, which says 0.4.0, as a server that names a machine at a tile is:
        // the seventh re-check of the outside review of 0.2.1, t3.1. Put back to 0.3.1 right after.)
        version = "0.4.0";
        static_cast<void>(answerTo<core::Done>([&](const auto& done) { client.act(u"b"_s, aimed, done); }));
        QCOMPARE(server.asked.constLast().path, QByteArray("/api/v1/devices/b/actions"));
        version = "0.3.1";
        // A wall asked before the last word of marks says nothing of what answers since, however late it comes.
        wall = unnamedWall;
        QVERIFY(wallIs());
        QCOMPARE(everyUnnamed(), went);
        wallHeld = true;
        QList<base::Result<core::Wall>> late;
        client.askWall([&late](const base::Result<core::Wall>& one) { late.append(one); });
        QTRY_VERIFY(server.isStreaming());
        rows = "{\"a\": {\"state\": \"online\", \"target\": \"" + mark + "\"}}";
        QVERIFY(rowsAre());
        server.endStream();
        QTRY_COMPARE(late.size(), 1);
        QVERIFY(late.constFirst().ok());
        QVERIFY(late.constFirst().value().machines.value(0).target.isEmpty());
        QCOMPARE(everyUnnamed(), refused);
        rows = unnamedRows;
        QVERIFY(wallIs());
        QCOMPARE(everyUnnamed(), went);
        // Its word of what it is, 0.4.0, before any wall or row says so: as of a wall that names the machines.
        version = "0.4.0";
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        QCOMPARE(everyUnnamed(), refused);
        // A call that waited for contact to come back, where what answers then says that it is 0.4.0 (the server put
        // to it meanwhile, its wall here still one of before): not sent.
        version = "0.3.1";
        QVERIFY(wallIs());
        QCOMPARE(everyUnnamed(), went);
        gateway = true;
        QVERIFY(!wallIs());
        version = "0.4.0";
        const int wakesBefore = server.count("/api/v1/devices/a/wol");
        const int asksBefore = server.count("/healthz");
        const base::Result<QList<core::WakeTarget>> waited = wakeTargets();
        QVERIFY(!waited.ok());
        QCOMPARE(waited.error().code, std::string(core::notWhereItWas));
        QCOMPARE(waited.error().message, std::string(core::notWhereItWasSaid));
        QCOMPARE(server.count("/healthz"), asksBefore + 1);
        QTest::qWait(100);
        QCOMPARE(server.count("/api/v1/devices/a/wol"), wakesBefore);
        // Another server: what the one before said is nothing to it.
        StandIn other([](const Asked& asked) {
            return asked.path.contains("/live") ? Answered{200, R"({"v": 2, "ticket": "p4ss-for-one-line_0123456789"})"}
                                                : Answered{404, R"({"code": "not_found", "message": "Unknown"})"};
        });
        QVERIFY(client.setAddress(other.address()).ok());
        client.setSession("s2");
        QVERIFY(answerTo<QByteArray>([&](const auto& done) { client.askLive(u"a"_s, {}, done); }).ok());
        QCOMPARE(other.count("/api/v1/devices/a/live"), 1);
    }

    // The review of the 0.2.1 round (the limit of 3.1): a server put to 0.4.0 in place between two of the wall's looks
    // says so in nothing the wall has heard yet. An action that names no machine goes to no server (from 0.4.0: the
    // outside security review of 0.3.0, 8-F2); where the server's last word of what it is (its version) is older than
    // one look of the wall, it is asked what it is first (its health, which every server answers), and the refusal
    // says what answers now: one before 0.4.0, which takes no action, or one that names its machines. Where that word
    // is fresh, nothing is asked.
    void anActionNamingNoMachineAsksTheServersVersionWhereItsLastWordIsOlderThanALook()
    {
        QByteArray version = "0.3.2";
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200, R"({"a": {"state": "online"}})"};
            }
            return Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        const auto press = [&client] {
            return answerTo<core::Done>(
                [&](const auto& done) { client.act(u"a"_s, core::Action::plain(u"atx_power_short"_s), done); });
        };
        // Its word just heard: refused by it, and nothing more is asked.
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        const base::Result<core::Done> older = press();
        QVERIFY(!older.ok());
        QCOMPARE(older.error().code, std::string(core::olderServer));
        QCOMPARE(server.count("/healthz"), 1);
        // A look of the wall later (its rows name no machine, as before 0.4.0), the server is put to 0.4.0: the action
        // asks what it is first, and is refused as one that names no machine.
        QTest::qWait(4300);
        using Rows = QHash<QString, core::Status>;
        QVERIFY(answerTo<Rows>([&](const auto& told) { client.askStatus(told); }).ok());
        version = "0.4.0";
        const base::Result<core::Done> refused = press();
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string(core::notWhereItWas));
        QCOMPARE(server.count("/healthz"), 2);
        QTest::qWait(100);
        QCOMPARE(server.count("/api/v1/devices/a/actions"), 0);
    }

    // The outside re-check of 0.2.1, n3.1: an upload that names no list of images (as a server before 0.3.2 was
    // asked) is such a call as well: where its last word of what it is is older than one look of the wall, that is
    // asked anew first, and the upload is refused by what answers then, a server before 0.4.0 as one that names its
    // machines. Nothing of the image is sent.
    void anUploadNamingNoListAsksTheServersVersionWhereItsLastWordIsOld()
    {
        QByteArray version = "0.3.1";
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
            }
            return Answered{200, R"({"ok": true, "image": null, "sha256": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(50);
        const auto upload = [&](const QString& listed) {
            auto image = std::make_unique<QBuffer>();
            image->setData(QByteArray(100, 'x'));
            image->open(QIODevice::ReadOnly);
            return answerTo<core::MediaUploaded>([&](const auto& done) {
                static_cast<void>(
                    client.uploadMedia(u"a"_s, u"x.iso"_s, u"Build server"_s, listed, std::move(image), done));
            });
        };
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        QTest::qWait(200);
        // Old word, the server as it was: asked, and refused by it, nothing of the image sent.
        const base::Result<core::MediaUploaded> older = upload({});
        QVERIFY(!older.ok());
        QCOMPARE(older.error().code, std::string(core::olderServer));
        QCOMPARE(server.count("/healthz"), 2);
        QCOMPARE(server.count("/api/v1/devices/a/media/upload"), 0);
        // The server put to 0.4.0 in place meanwhile: asked, and refused, nothing of the image sent.
        QTest::qWait(200);
        version = "0.4.0";
        const base::Result<core::MediaUploaded> refused = upload({});
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string(core::notWhereItWas));
        QCOMPARE(server.count("/healthz"), 3);
        QTest::qWait(100);
        QCOMPARE(server.count("/api/v1/devices/a/media/upload"), 0);
    }

    void anUnnamedPassAfterAnOldWordAsksTheVersionFirst_data()
    {
        QTest::addColumn<bool>("console");
        QTest::newRow("a live view's pass") << false;
        QTest::newRow("a console's pass") << true;
    }

    // The outside review of 0.3.0, part B, z3.1: a pass of a machine that names none (a live view's, a console's), to a
    // server whose last word of what it is is older than one look of the wall, waits for that word asked anew, as
    // something done to such a machine does: where the server names its machines by then (put to 0.4.0 in place), it
    // is refused, and no pass is asked for. (Red before: it went at once, and such a server takes it for whatever
    // machine is at the tile.)
    void anUnnamedPassAfterAnOldWordAsksTheVersionFirst()
    {
        QFETCH(const bool, console);
        QByteArray version = "0.3.2";
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
            }
            return Answered{200, R"({"ok": true})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(50);
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        // The server put to 0.4.0 in place after its last word was heard.
        QTest::qWait(200);
        version = "0.4.0";
        std::string code;
        if (console) {
            const base::Result<QUrl> refused =
                answerTo<QUrl>([&](const auto& done) { client.askConsole(u"a"_s, {}, done); });
            QVERIFY(!refused.ok());
            code = refused.error().code;
        } else {
            const base::Result<QByteArray> refused =
                answerTo<QByteArray>([&](const auto& done) { client.askLive(u"a"_s, {}, done); });
            QVERIFY(!refused.ok());
            code = refused.error().code;
        }
        QCOMPARE(code, std::string(core::notWhereItWas));
        QCOMPARE(server.count("/healthz"), 2);
        QTest::qWait(100);
        QCOMPARE(server.count("/api/v1/devices/a/live"), 0);
        QCOMPARE(server.count("/api/v1/devices/a/console"), 0);
    }

    void aLateFailureOfAWordAskedInAVisitThatEndedTakesNoContactFromTheNext_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QByteArray>("type");
        // (Lost by what any answer says, finish; and by what a word of what answers says, askHealth.)
        QTest::newRow("a gateway's page") << 502 << "<html>Bad Gateway</html>"_ba << "text/html"_ba;
        QTest::newRow("a word of another API")
            << 200 << R"({"status": "ok", "version": "9.0.0", "api": ["v9"]})"_ba << "application/json"_ba;
    }

    // The outside review of 0.3.0, part B, z3.4: a word of what answers at its address, asked in a visit that has ended
    // since (a screen's asking again was stopped, and the same address come to again), that finds no qKVM there says
    // nothing of what answers in the visit after it: whoever asked is told, and contact is not lost by it, nor is what
    // waits to go taken back (a sign-in among it). (Red before: contact was lost, and the next question waited for what
    // answers there to be asked again.)
    void aLateFailureOfAWordAskedInAVisitThatEndedTakesNoContactFromTheNext()
    {
        QFETCH(int, status);
        QFETCH(QByteArray, body);
        QFETCH(QByteArray, type);
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        std::atomic<bool> first = true;
        StandIn server([&first, held, status, body, type](const Asked& asked) {
            if (asked.path == "/healthz" && first.exchange(false)) {
                Answered page{status, body, type};
                page.held = held;
                return page;
            }
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": "0.4.0", "api": ["v1"]})"};
            }
            return Answered{200, R"({"devices": []})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        std::optional<base::Result<core::Health>> before;
        client.askHealth([&before](const base::Result<core::Health>& health) { before = health; });
        QTRY_COMPARE(server.count("/healthz"), 1);
        // That visit ends, and the next one finds a qKVM there.
        client.endTheVisit();
        client.setSession("s1");
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        // The word asked in the visit before comes, of no qKVM this program speaks to.
        held->store(false);
        QTRY_VERIFY(before.has_value());
        QVERIFY(before.has_value() && !before->ok());
        // The next question goes as it is: what answers there is not asked again first.
        QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        QCOMPARE(server.count("/healthz"), 2);
        QCOMPARE(server.count("/api/v1/wall"), 1);
    }

    // The outside re-check of 0.2.1, n3.3: a call that names its machine by a `target` and waited for contact to come
    // back is not sent where what answers then says it is a server before 0.4.0 (put back in place meanwhile): that
    // reads no `target`, and would do it to whatever machine is at the tile. Refused, nothing sent, in this program's
    // words (as by a server before 0.4.0, which takes nothing that acts: the outside security review of 0.3.0, 8-F2);
    // where it is 0.4.0 or later again, it goes.
    void aCallNamingItsMachineIsNotSentToAServerThatWasPutBackBefore040()
    {
        QByteArray version = "0.4.0";
        bool gateway = false;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
            }
            if (std::exchange(gateway, false)) {
                return Answered{502, "<html>Bad Gateway</html>"_ba, "text/html"_ba};
            }
            if (asked.path == "/api/v1/wall") {
                return Answered{200, R"({"devices": [{"id": "a", "target": "9f86d081884c7d659a2feaa0c55ad015"}]})"};
            }
            return Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(600'000);
        int wallAgain = 0;
        connect(&client, &core::ServerClient::wallToAskAgain, &client, [&] { ++wallAgain; });
        const auto wallIs = [&] { return answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok(); };
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        QVERIFY(wallIs());
        core::Action aimed = core::Action::plain(u"atx_power_short"_s);
        aimed.target = u"9f86d081884c7d659a2feaa0c55ad015"_s;
        const auto press = [&] {
            return answerTo<core::Done>([&](const auto& done) { client.act(u"a"_s, aimed, done); });
        };
        const auto view = [&] {
            return answerTo<QString>(
                [&](const auto& done) { client.setView(u"a"_s, u"health"_s, aimed.target, done); });
        };
        // Contact lost, and back as the server it was: the call goes.
        gateway = true;
        QVERIFY(!wallIs());
        QVERIFY(press().ok());
        QCOMPARE(server.count("/api/v1/devices/a/actions"), 1);
        // Contact lost, and what answers is a server before 0.4.0: refused as the call it is, nothing sent.
        gateway = true;
        QVERIFY(!wallIs());
        version = "0.3.2";
        const base::Result<core::Done> refused = press();
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string(core::olderServer));
        QCOMPARE(refused.error().message, std::string(core::olderServerSaid) + " Nothing was sent.");
        // (Its wall, of a server that names no machine, is not asked for again for it.)
        QCOMPARE(wallAgain, 0);
        QCOMPARE(server.count("/api/v1/devices/a/actions"), 1);
        const qsizetype viewsBefore = server.asked.size();
        gateway = true;
        QVERIFY(!wallIs());
        const base::Result<QString> viewRefused = view();
        QVERIFY(!viewRefused.ok());
        QCOMPARE(viewRefused.error().code, std::string(core::olderServer));
        QVERIFY(server.asked.size() > viewsBefore);
        for (qsizetype at = viewsBefore; at < server.asked.size(); ++at) {
            QVERIFY(!server.asked.at(at).path.contains("/view"));
        }
    }

    // The second re-check of the outside review of 0.2.1, r3.1: so is every other call of the machine at a tile that
    // names it by its `target`: the pass of its live picture, its console, its wake-on-LAN targets, a picture of it,
    // its images. Waited for contact to come back, and what answers then is a server before 0.4.0 (put back in place
    // meanwhile, another machine at the tile by then): refused, nothing sent (a pass or a list of the other machine's
    // under this one's name, before). So too a picture already out as contact was lost, taken back and asked anew
    // behind the server's word of what it is.
    void everyCallOfTheMachineAtATileIsNotSentToAServerThatWasPutBackBefore040()
    {
        QByteArray version = "0.4.0";
        bool gateway = false;
        bool pictureHangs = false;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
            }
            if (std::exchange(gateway, false)) {
                return Answered{502, "<html>Bad Gateway</html>"_ba, "text/html"_ba};
            }
            if (asked.path == "/api/v1/wall") {
                return Answered{200, R"({"devices": [{"id": "a", "target": "9f86d081884c7d659a2feaa0c55ad015"}]})"};
            }
            if (asked.path.startsWith("/api/v1/devices/a/snapshot")) {
                Answered picture{200, aJpeg(), "image/jpeg"_ba};
                picture.never = std::exchange(pictureHangs, false);
                return picture;
            }
            return Answered{200, R"({"ok": true})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(600'000);
        const auto wallIs = [&] { return answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok(); };
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        QVERIFY(wallIs());
        const QString target = u"9f86d081884c7d659a2feaa0c55ad015"_s;
        const auto refusedAsPutBack = [](const auto& answer) {
            return !answer.ok() && answer.error().code == std::string(core::notWhereItWas);
        };
        // (A way into its console acts on it: refused as by a server before 0.4.0, which takes nothing that acts.)
        const auto refusedAsOlder = [](const auto& answer) {
            return !answer.ok() && answer.error().code == std::string(core::olderServer);
        };
        version = "0.3.2";
        gateway = true;
        QVERIFY(!wallIs());
        QVERIFY(
            refusedAsPutBack(answerTo<QByteArray>([&](const auto& done) { client.askLive(u"a"_s, target, done); })));
        gateway = true;
        QVERIFY(!wallIs());
        QVERIFY(refusedAsOlder(answerTo<QUrl>([&](const auto& done) { client.askConsole(u"a"_s, target, done); })));
        gateway = true;
        QVERIFY(!wallIs());
        QVERIFY(refusedAsPutBack(
            answerTo<QList<core::WakeTarget>>([&](const auto& done) { client.askWakeTargets(u"a"_s, target, done); })));
        gateway = true;
        QVERIFY(!wallIs());
        QVERIFY(refusedAsPutBack(
            answerTo<core::Snapshot>([&](const auto& done) { client.askSnapshot(u"a"_s, 480, 0.5, target, done); })));
        gateway = true;
        QVERIFY(!wallIs());
        QVERIFY(refusedAsPutBack(
            answerTo<core::MediaList>([&](const auto& done) { client.askMedia(u"a"_s, target, done); })));
        QTest::qWait(100);
        for (const Asked& one : std::as_const(server.asked)) {
            QVERIFY2(!one.path.startsWith("/api/v1/devices/a/"), one.path.constData());
        }
        // A picture out as contact is lost, at 0.4.0, and asked anew once a server before 0.4.0 answers there.
        version = "0.4.0";
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        pictureHangs = true;
        QList<base::Result<core::Snapshot>> pictures;
        client.askSnapshot(u"a"_s, 480, 0.5, target, [&pictures](const auto& one) { pictures.append(one); });
        QTRY_COMPARE(server.count("/api/v1/devices/a/snapshot"), 1);
        version = "0.3.2";
        gateway = true;
        QVERIFY(!wallIs());
        QTRY_COMPARE_WITH_TIMEOUT(pictures.size(), 1, 10'000);
        QVERIFY2(refusedAsPutBack(pictures.constFirst()),
                 pictures.constFirst().ok() ? "a picture" : pictures.constFirst().error().message.c_str());
        QTest::qWait(100);
        QCOMPARE(server.count("/api/v1/devices/a/snapshot"), 1);
    }

    // The third re-check of the outside review of 0.2.1, t3.1: so is a change of media that carries the mark of the
    // list its image was picked from (`listed`), where what answers once contact is back is a server before 0.4.0 (put
    // back in place meanwhile), which takes nothing that acts on a machine (the outside security review of 0.3.0, 8-F2;
    // before, one of 0.3.2 was sent it, and one before that reads no `listed`, and would mount, take out or delete on
    // whatever machine of that name the tile is at by then). Refused, nothing sent. A server of 0.4.0 by then is sent
    // it.
    void aMediaChangeIsNotSentToAServerThatWasPutBackBefore040()
    {
        QByteArray version = "0.3.2";
        bool gateway = false;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
            }
            if (std::exchange(gateway, false)) {
                return Answered{502, "<html>Bad Gateway</html>"_ba, "text/html"_ba};
            }
            if (asked.path == "/api/v1/wall") {
                const QByteArray named = R"({"devices": [{"id": "a", "target": "9f86d081884c7d659a2feaa0c55ad015"}]})";
                return Answered{200, version.startsWith("0.4") ? named : R"({"devices": [{"id": "a"}]})"_ba};
            }
            // (As a server from 0.3.2 reads it: a change that does not carry the mark of its list is refused as one of
            // another machine, the fourth re-check of the outside review of 0.2.1, u3.4: a change that dropped it
            // went.)
            if (asked.path.startsWith("/api/v1/devices/a/media")) {
                const bool carried =
                    asked.path.startsWith("/api/v1/devices/a/media/upload")
                        ? asked.path.contains("&listed=l-7f3a")
                        : QJsonDocument::fromJson(asked.body).object().value("listed"_L1) == QJsonValue(u"l-7f3a"_s);
                if (!carried) {
                    return Answered{409, R"({"code": "moved", "message": "Another machine is at this tile now."})"};
                }
            }
            return Answered{200, R"({"ok": true})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(600'000);
        const auto wallIs = [&] { return answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok(); };
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        QVERIFY(wallIs());
        const auto refusedAsPutBack = [](const auto& answer) {
            return !answer.ok() && answer.error().code == std::string(core::olderServer);
        };
        const QString listed = u"l-7f3a"_s;
        core::MediaMount mount;
        mount.image = u"x.iso"_s;
        mount.machine = u"Build server"_s;
        mount.listed = listed;
        const auto changes = [&] {
            QStringList told;
            const auto note = [&told, &refusedAsPutBack](const auto& answer) {
                told.append(refusedAsPutBack(answer)
                                ? u"refused"_s
                                : QString::fromStdString(answer.ok() ? "went" : answer.error().code));
            };
            gateway = true;
            static_cast<void>(wallIs());
            note(answerTo<core::MediaDone>([&](const auto& done) { client.mountMedia(u"a"_s, mount, done); }));
            gateway = true;
            static_cast<void>(wallIs());
            note(answerTo<core::MediaDone>(
                [&](const auto& done) { client.unmountMedia(u"a"_s, u"x.iso"_s, u"Build server"_s, listed, done); }));
            gateway = true;
            static_cast<void>(wallIs());
            note(answerTo<core::MediaDone>(
                [&](const auto& done) { client.deleteMedia(u"a"_s, u"x.iso"_s, u"Build server"_s, listed, done); }));
            gateway = true;
            static_cast<void>(wallIs());
            auto image = std::make_unique<QBuffer>();
            image->setData(QByteArray(100, 'x'));
            image->open(QIODevice::ReadOnly);
            note(answerTo<core::MediaUploaded>([&](const auto& done) {
                static_cast<void>(
                    client.uploadMedia(u"a"_s, u"x.iso"_s, u"Build server"_s, listed, std::move(image), done));
            }));
            return told;
        };
        const auto sentToTheMachine = [&] {
            return std::ranges::count_if(
                server.asked, [](const Asked& one) { return one.path.startsWith("/api/v1/devices/a/media"); });
        };
        for (const QByteArray& before : {"0.3.1"_ba, "0.3.2"_ba}) {
            version = before;
            QVERIFY2(changes() == QStringList(4, u"refused"_s), before.constData());
        }
        QTest::qWait(100);
        QCOMPARE(sentToTheMachine(), qsizetype{0});
        version = "0.4.0";
        QCOMPARE(changes(), QStringList(4, u"went"_s));
        QCOMPARE(sentToTheMachine(), qsizetype{4});
    }

    // The fourth re-check of the outside review of 0.2.1, of t3.1, r3.1 and n3.3: so where contact came back by another
    // call before this one was made (the wall's own look, say), which then had nothing to wait for: what names its
    // machine by a `target` is not sent to what last said it is a server before 0.4.0 (they went, and reached whatever
    // machine of that name was at the tile), nor, from 0.4.0, anything that acts on a machine, a change of media by the
    // mark of its list among it (the outside security review of 0.3.0, 8-F2: refused as by a server before 0.4.0). So
    // too where its word of what it is says no version that can be read (taken as one that reads neither), and where
    // that word comes after a later one (a server put back answered last: its 0.3.2 came after 0.3.1, and was taken).
    void whatNamesItsMachineIsNotSentWhereContactCameBackBeforeItWasMade()
    {
        QByteArray version = "0.4.0";
        bool gateway = false;
        std::shared_ptr<std::atomic<bool>> healthHeld;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                Answered itIs{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
                itIs.held = std::exchange(healthHeld, nullptr);
                return itIs;
            }
            if (std::exchange(gateway, false)) {
                return Answered{502, "<html>Bad Gateway</html>"_ba, "text/html"_ba};
            }
            if (asked.path == "/api/v1/wall") {
                return Answered{200, R"({"devices": [{"id": "a", "target": "9f86d081884c7d659a2feaa0c55ad015"}]})"};
            }
            if (asked.path.startsWith("/api/v1/devices/a/snapshot")) {
                return Answered{200, aJpeg(), "image/jpeg"_ba};
            }
            return Answered{200, R"({"ok": true})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(600'000);
        const auto wallIs = [&] { return answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok(); };
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        QVERIFY(wallIs());
        const QString target = u"9f86d081884c7d659a2feaa0c55ad015"_s;
        const QString listed = u"l-7f3a"_s;
        // Contact lost, and back by the server's word of itself, asked by another call: `now` answers there.
        const auto backAs = [&](const QByteArray& now) {
            gateway = true;
            static_cast<void>(wallIs());
            version = now;
            return answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok();
        };
        // (Each answer: went; refused as not where it was; or refused as by a server before 0.4.0, which takes nothing
        // that acts on a machine.)
        const auto outcome = [](const auto& answer) {
            if (answer.ok()) {
                return u"went"_s;
            }
            const std::string& code = answer.error().code;
            return code == core::notWhereItWas ? u"refused"_s
                   : code == core::olderServer ? u"older"_s
                                               : QString::fromStdString(code);
        };
        // (Of what names it by its `target`, a press, a PC's view and a way into a console act on it.)
        const QStringList allRefused{u"older"_s,   u"older"_s,   u"refused"_s, u"older"_s,
                                     u"refused"_s, u"refused"_s, u"refused"_s};
        const QStringList changesRefused(4, u"older"_s);
        core::Action aimed = core::Action::plain(u"atx_power_short"_s);
        aimed.target = target;
        const auto byTarget = [&] {
            QStringList told;
            const auto note = [&told, &outcome](const auto& answer) { told.append(outcome(answer)); };
            note(answerTo<core::Done>([&](const auto& done) { client.act(u"a"_s, aimed, done); }));
            note(answerTo<QString>([&](const auto& done) { client.setView(u"a"_s, u"health"_s, target, done); }));
            note(answerTo<QByteArray>([&](const auto& done) { client.askLive(u"a"_s, target, done); }));
            note(answerTo<QUrl>([&](const auto& done) { client.askConsole(u"a"_s, target, done); }));
            note(answerTo<QList<core::WakeTarget>>(
                [&](const auto& done) { client.askWakeTargets(u"a"_s, target, done); }));
            note(answerTo<core::Snapshot>(
                [&](const auto& done) { client.askSnapshot(u"a"_s, 480, 0.5, target, done); }));
            // (The Media box's list, which names its machine by its `target` as well: the fifth re-check of the outside
            // review of 0.2.1, v3.8.)
            note(answerTo<core::MediaList>([&](const auto& done) { client.askMedia(u"a"_s, target, done); }));
            return told;
        };
        const auto byListed = [&] {
            QStringList told;
            const auto note = [&told, &outcome](const auto& answer) { told.append(outcome(answer)); };
            core::MediaMount mount;
            mount.image = u"x.iso"_s;
            mount.machine = u"Build server"_s;
            mount.listed = listed;
            note(answerTo<core::MediaDone>([&](const auto& done) { client.mountMedia(u"a"_s, mount, done); }));
            note(answerTo<core::MediaDone>(
                [&](const auto& done) { client.unmountMedia(u"a"_s, u"x.iso"_s, u"Build server"_s, listed, done); }));
            note(answerTo<core::MediaDone>(
                [&](const auto& done) { client.deleteMedia(u"a"_s, u"x.iso"_s, u"Build server"_s, listed, done); }));
            auto image = std::make_unique<QBuffer>();
            image->setData(QByteArray(100, 'x'));
            image->open(QIODevice::ReadOnly);
            note(answerTo<core::MediaUploaded>([&](const auto& done) {
                static_cast<void>(
                    client.uploadMedia(u"a"_s, u"x.iso"_s, u"Build server"_s, listed, std::move(image), done));
            }));
            return told;
        };
        const auto sentToTheMachine = [&] {
            return std::ranges::count_if(server.asked,
                                         [](const Asked& one) { return one.path.startsWith("/api/v1/devices/a/"); });
        };
        // Put back to 0.3.2: nothing that names its machine by its `target` goes, nor a change of media.
        QVERIFY(backAs("0.3.2"));
        QCOMPARE(byTarget(), allRefused);
        QCOMPARE(byListed(), changesRefused);
        QCOMPARE(sentToTheMachine(), qsizetype{0});
        // Put back to 0.3.1: the same.
        QVERIFY(backAs("0.3.1"));
        const qsizetype sent = sentToTheMachine();
        QCOMPARE(byListed(), changesRefused);
        QCOMPARE(byTarget(), allRefused);
        // A word of itself whose version cannot be read: as one before both.
        QVERIFY(backAs("five"));
        QCOMPARE(byListed(), changesRefused);
        QCOMPARE(byTarget(), allRefused);
        // So is one damaged after numbers that read (the fifth re-check of the outside review of 0.2.1, of t3.1, r3.1
        // and n3.3: "0.4.." was read as 0.4, and "0.3.2..0" as 0.3.2).
        for (const QByteArray& damaged : {"0.4.."_ba, "0.3.2..0"_ba, "0.4.0-"_ba, "0.4.0 x"_ba}) {
            QVERIFY(backAs(damaged));
            QVERIFY2(byListed() == changesRefused, damaged.constData());
            QVERIFY2(byTarget() == allRefused, damaged.constData());
        }
        QCOMPARE(sentToTheMachine(), sent);
        // 0.4.0 again: all of it goes (what the stand-in answers to it is not this test's).
        QVERIFY(backAs("0.4.0"));
        const QStringList went = byTarget();
        QVERIFY2(!went.contains(u"refused"_s) && !went.contains(u"older"_s), qPrintable(went.join(u", "_s)));
        QCOMPARE(sentToTheMachine(), sent + 7);
        QCOMPARE(byListed(), QStringList(4, u"went"_s));
        // A word asked at 0.3.2 and held, a later one at 0.3.1 answered first: the later one counts.
        version = "0.3.2";
        healthHeld = std::make_shared<std::atomic<bool>>(true);
        const std::shared_ptr<std::atomic<bool>> first = healthHeld;
        QList<base::Result<core::Health>> late;
        client.askHealth([&late](const base::Result<core::Health>& one) { late.append(one); });
        QTRY_VERIFY(healthHeld == nullptr);
        version = "0.3.1";
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        first->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(late.size(), 1, 10'000);
        QVERIFY(late.constFirst().ok());
        const qsizetype sentBefore = sentToTheMachine();
        QCOMPARE(byListed(), changesRefused);
        QCOMPARE(byTarget(), allRefused);
        QCOMPARE(sentToTheMachine(), sentBefore);
    }

    // The fifth re-check of the outside review of 0.2.1, v3.1: contact lost, a call with the session waits for the
    // word of what answers there, that word is held, and a later one finds something else there (no QKVM) before it
    // comes. The older word, a QKVM's, lets nothing go then: the call is not sent, and a call made after it waits for a
    // word asked after the other's (before, the older word let the call go to whatever answered, and every call after
    // it).
    void anOlderWordOfAQkvmAnsweredAfterANewerOneOfSomethingElseLetsNothingGo()
    {
        bool another = false;
        bool gateway = false;
        std::shared_ptr<std::atomic<bool>> healthHeld;
        StandIn server([&](const Asked& asked) {
            if (another) {
                return Answered{200, "<html>Another service</html>"_ba, "text/html"_ba};
            }
            if (asked.path == "/healthz") {
                Answered itIs{200, aQkvm};
                itIs.held = std::exchange(healthHeld, nullptr);
                return itIs;
            }
            if (std::exchange(gateway, false)) {
                return Answered{502, "<html>Bad Gateway</html>"_ba, "text/html"_ba};
            }
            return emptyWall(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        // Contact lost.
        gateway = true;
        QVERIFY(!answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        // A call with the session waits; the word of what answers that it waits for is held.
        healthHeld = std::make_shared<std::atomic<bool>>(true);
        const std::shared_ptr<std::atomic<bool>> older = healthHeld;
        const auto letGo = qScopeGuard([older] { older->store(false); });
        QList<base::Result<core::Wall>> waited;
        client.askWall([&waited](const base::Result<core::Wall>& one) { waited.append(one); });
        QTRY_VERIFY(healthHeld == nullptr);
        // Something else answers there now, and a later word finds it.
        another = true;
        QVERIFY(!answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        const qsizetype before = server.asked.size();
        older->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(waited.size(), 1, 10'000);
        QVERIFY(!waited.constFirst().ok());
        QCOMPARE(waited.constFirst().error().code, std::string(core::ServerClient::notSent));
        QVERIFY(!answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        QCOMPARE(server.count("/api/v1/wall"), 1);
        for (const Asked& one : server.asked.mid(before)) {
            QVERIFY2(!one.headers.contains("cookie"), one.path.constData());
        }
        // A QKVM answers there again: the next call has the word of what answers asked anew, and goes after it, with
        // the session (no dead end: the sixth re-check of the outside review of 0.2.1, w3.7).
        another = false;
        const qsizetype again = server.asked.size();
        const base::Result<core::Wall> back = answerTo<core::Wall>([&](const auto& told) { client.askWall(told); });
        QVERIFY2(back.ok(), back.ok() ? "" : back.error().message.c_str());
        QCOMPARE(server.asked.size(), again + 2);
        QCOMPARE(server.asked.at(again).path, QByteArray("/healthz"));
        QVERIFY(!server.asked.at(again).headers.contains("cookie"));
        QCOMPARE(server.asked.at(again + 1).path, QByteArray("/api/v1/wall"));
        QCOMPARE(server.asked.at(again + 1).headers.value("cookie"), QByteArray("qkvm_session=s1"));
    }

    // The sixth re-check of the outside review of 0.2.1, w3.1: a version in a shape this program does not read
    // ("0.4..", one with words after it, a word: none said is a server's from before it was said) is no word that the
    // server names no machine either. What names none and is of the machine at a tile (a live view's pass, here: what
    // acts on one and names none goes to no server at all, from 0.4.0) is refused, also where it waited for that word
    // asked anew (before, it went, and a server 0.4.0 that took it for an older program's did it to, or gave it of,
    // whatever machine was at the tile). With a version that reads, it goes again. So too one said as a number, as
    // nothing, as an object, as no text, or as a text that would have to be cut or cleaned to read (the seventh
    // re-check of the outside review of 0.2.1, w3.1: those were read as none said, and the press went).
    void anUnreadableVersionHoldsWhatNamesNoMachine()
    {
        // (As it stands in the answer: a text in its quotes, or whatever else.)
        QByteArray version = R"("0.3.1")";
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": )" + version + R"(, "api": ["v1"]})"};
            }
            return Answered{200, R"({"v": 2, "ticket": "p4ss-for-one-line_0123456789"})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(50);
        const auto pass = [&] {
            return answerTo<QByteArray>([&](const auto& told) { client.askLive(u"pc"_s, {}, told); });
        };
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        QVERIFY(pass().ok());
        QCOMPARE(server.count("/api/v1/devices/pc/live"), 1);
        for (const QByteArray& unread : {R"("0.4..")"_ba, R"("0.4.0 x")"_ba, R"("four")"_ba, "4"_ba, "null"_ba, "{}"_ba,
                                         R"("")"_ba, R"(" 0.3.1")"_ba}) {
            version = unread;
            // (Its word older than allowed: asked anew before the pass goes. Waited for longer, it is only older.)
            QTest::qWait(200);
            const int asked = server.count("/healthz");
            const base::Result<QByteArray> passed = pass();
            QVERIFY2(!passed.ok(), unread.constData());
            QCOMPARE(passed.error().code, std::string(core::notWhereItWas));
            QCOMPARE(server.count("/healthz"), asked + 1);
            QCOMPARE(server.count("/api/v1/devices/pc/live"), 1);
        }
        version = R"("0.3.1")";
        QTest::qWait(200);
        QVERIFY(pass().ok());
        QCOMPARE(server.count("/api/v1/devices/pc/live"), 2);
    }

    // The sixth re-check of the outside review of 0.2.1, w3.2: a change of media that waits for the server's word of
    // its version asked anew goes no more where the session is another by the time that word comes (a visit since, as
    // another account), or what waits to act there was stopped (the program locked, its wall left: stopWhatWaitsToAct).
    // Before, it went with the other session, or behind the lock.
    void aChangeThatWaitsForTheVersionGoesNoMoreAfterTheSessionChangedOrTheLock()
    {
        for (const bool byLock : {false, true}) {
            QByteArray version = "0.3.1";
            std::shared_ptr<std::atomic<bool>> healthHeld;
            StandIn server([&](const Asked& asked) {
                if (asked.path == "/healthz") {
                    Answered itIs{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
                    itIs.held = std::exchange(healthHeld, nullptr);
                    return itIs;
                }
                return Answered{200, R"({"ok": true})"};
            });
            core::ServerClient client;
            QVERIFY(client.setAddress(server.address()).ok());
            client.setSession("s1");
            client.setVersionWordMs(50);
            core::MediaMount mount;
            mount.image = u"x.iso"_s;
            mount.machine = u"Build server"_s;
            mount.listed = u"0f1e2d3c4b5a69788796a5b4c3d2e1f0"_s;
            QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
            // Its word old, and the server put to 0.4.0 in place: the change waits for that word asked anew, which is
            // held.
            QTest::qWait(200);
            version = "0.4.0";
            const auto held = std::make_shared<std::atomic<bool>>(true);
            const auto letGo = qScopeGuard([held] { held->store(false); });
            healthHeld = held;
            QList<base::Result<core::MediaDone>> told;
            client.mountMedia(u"a"_s, mount, [&told](const base::Result<core::MediaDone>& one) { told.append(one); });
            QTRY_VERIFY(healthHeld == nullptr);
            if (byLock) {
                client.stopWhatWaitsToAct();
            } else {
                client.setSession("s2");
            }
            held->store(false);
            QTRY_COMPARE_WITH_TIMEOUT(told.size(), 1, 10'000);
            QVERIFY2(!told.constFirst().ok(), byLock ? "by the lock" : "by another session");
            QCOMPARE(told.constFirst().error().code, std::string(core::ServerClient::notSent));
            QCOMPARE(server.count("/api/v1/devices/a/media"), 0);
        }
    }

    // The sixth re-check of the outside review of 0.2.1, w3.3: an answer to the session question that signs nobody in,
    // with a cookie of the server's name that a proxy before it gives for its own path, is the server's answer: nobody
    // is signed in, nothing is taken, and contact is not lost (before, it was told as not understood, and the address
    // was asked for again, every time).
    void aSessionAnswerThatSignsNobodyInLeavesAProxysCookieAside()
    {
        StandIn server([](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            if (asked.path == "/api/v1/session") {
                return Answered{200,
                                R"({"initialized": true, "authenticated": false, "user": null, "ask_name": true})",
                                "application/json",
                                {"Set-Cookie: qkvm_session=proxy22; Path=/other; HttpOnly"}};
            }
            return emptyWall(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const base::Result<core::Session> session =
            answerTo<core::Session>([&](const auto& done) { client.askSession(done); });
        QVERIFY2(session.ok(), session.ok() ? "" : session.error().message.c_str());
        QVERIFY(!session.value().account);
        QVERIFY(client.session().isEmpty());
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
        QCOMPARE(server.count("/healthz"), 0);
        QVERIFY(!server.asked.constLast().headers.contains("cookie"));
    }

    // The sixth re-check of the outside review of 0.2.1, w3.4: of two session questions at once, behind a proxy that
    // vouches for somebody and gives a session with each answer, the later answer is of a session left (the earlier
    // one took its own): told as such, and nothing of it taken (before, it gave its account while the session stayed
    // the other one's).
    void ofTwoSessionQuestionsAtOnceTheLaterAnswerIsSuperseded()
    {
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        const auto asked = std::make_shared<std::atomic<int>>(0);
        StandIn server([held, asked](const Asked& one) {
            if (one.path == "/api/v1/session") {
                const bool first = asked->fetch_add(1) == 0;
                const QByteArray who = first ? "anna" : "berta";
                Answered answer{200,
                                R"({"initialized": true, "authenticated": true, "ask_name": false, "user": {"id": ")" +
                                    who + R"(", "name": ")" + who + R"(", "role": "admin", "token": false}})",
                                "application/json",
                                {"Set-Cookie: qkvm_session=" + who + "1; Path=/; HttpOnly"}};
                if (!first) {
                    answer.held = held;
                }
                return answer;
            }
            return emptyWall(one);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        QList<base::Result<core::Session>> answers;
        const auto note = [&answers](const base::Result<core::Session>& one) { answers.append(one); };
        client.askSession(note);
        client.askSession(note);
        QTRY_COMPARE(server.count("/api/v1/session"), 2);
        QTRY_COMPARE_WITH_TIMEOUT(answers.size(), 1, 10'000);
        QVERIFY(answers.constFirst().ok());
        QCOMPARE(answers.constFirst().value().account.value_or(core::Account{}).name, u"anna"_s);
        QCOMPARE(client.session(), QByteArray("anna1"));
        held->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(answers.size(), 2, 10'000);
        QVERIFY(!answers.constLast().ok());
        QCOMPARE(answers.constLast().error().code, std::string(core::ServerClient::superseded));
        QCOMPARE(client.session(), QByteArray("anna1"));
    }

    // The sixth re-check of the outside review of 0.2.1, of t3.1, r3.1 and n3.3: a server put back from 0.4.0 to 0.3.1
    // in place, with nothing failing meanwhile and no wall asked since. What names its machine (a press by the machine
    // at the tile, a picture of it, a change of media by the mark of its list) has the server's word of its version
    // asked anew where that word is older than a look of the wall, and is refused by the answer (before, it went by the
    // old word, to a server that reads neither, which did it to whatever machine of that name was at the tile). Each
    // from a word of its own that the server names its machines (the seventh re-check, x3.11: the picture and the
    // change met the word of 0.3.1 the press had asked, and would have been refused without asking). A wall that names
    // its machines is such a word: right after one, a picture asks nothing anew; a press asks it always (the seventh
    // re-check, t3.1).
    void aServerPutBackInPlaceIsAskedItsVersionBeforeWhatNamesItsMachine()
    {
        QByteArray version = "0.4.0";
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
            }
            if (asked.path == "/api/v1/wall") {
                return Answered{200, R"({"devices": [{"id": "a", "target": "9f86d081884c7d659a2feaa0c55ad015"}]})"};
            }
            if (asked.path.startsWith("/api/v1/devices/a/snapshot")) {
                return Answered{200, aJpeg(), "image/jpeg"_ba};
            }
            return Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(500);
        const QString target = u"9f86d081884c7d659a2feaa0c55ad015"_s;
        core::Action aimed = core::Action::plain(u"atx_power_short"_s);
        aimed.target = target;
        const auto wallIs = [&] { return answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok(); };
        const auto wordIs = [&](const QByteArray& is) {
            version = is;
            return answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok();
        };
        core::MediaMount mount;
        mount.image = u"x.iso"_s;
        mount.machine = u"Build server"_s;
        mount.listed = u"0f1e2d3c4b5a69788796a5b4c3d2e1f0"_s;
        const auto press = [&] {
            return answerTo<core::Done>([&](const auto& done) { client.act(u"a"_s, aimed, done); });
        };
        const auto picture = [&] {
            return answerTo<core::Snapshot>(
                [&](const auto& done) { client.askSnapshot(u"a"_s, 480, 0.5, target, done); });
        };
        const auto change = [&] {
            return answerTo<core::MediaDone>([&](const auto& done) { client.mountMedia(u"a"_s, mount, done); });
        };
        QVERIFY(wordIs("0.4.0"));
        // Its word older than allowed, and a wall that names the machines right before: a picture goes, asking nothing
        // anew; a press asks it anew, and goes.
        QTest::qWait(700);
        QVERIFY(wallIs());
        int asked = server.count("/healthz");
        QVERIFY(picture().ok());
        QCOMPARE(server.count("/healthz"), asked);
        QVERIFY(press().ok());
        QCOMPARE(server.count("/healthz"), asked + 1);
        QCOMPARE(server.count("/api/v1/devices/a/actions"), 1);
        const int pictures = server.count("/api/v1/devices/a/snapshot");
        // Put back to 0.3.1 in place, no wall since, each from a word of its own that it is 0.4.0, older than allowed:
        // asked anew, and each refused (what acts on the machine as by a server before 0.4.0, which takes none).
        const auto refused = [](const auto& answer, const char* code) {
            return !answer.ok() && answer.error().code == std::string(code);
        };
        for (int which = 0; which < 3; ++which) {
            QVERIFY(wordIs("0.4.0"));
            version = "0.3.1";
            QTest::qWait(700);
            asked = server.count("/healthz");
            QVERIFY2(which == 0   ? refused(press(), core::olderServer)
                     : which == 1 ? refused(picture(), core::notWhereItWas)
                                  : refused(change(), core::olderServer),
                     qPrintable(QString::number(which)));
            QCOMPARE(server.count("/healthz"), asked + 1);
        }
        QCOMPARE(server.count("/api/v1/devices/a/actions"), 1);
        QCOMPARE(server.count("/api/v1/devices/a/snapshot"), pictures);
        QCOMPARE(server.count("/api/v1/devices/a/media"), 0);
    }

    // The seventh re-check of the outside review of 0.2.1, t3.1, r3.1 and n3.3: a server put back in place a moment
    // after it said what it is, its word still fresh. What names its machine and does something to it (a press, a
    // change of media by the mark of its list), or asks a pass of it (a console, a live picture), has that word asked
    // after it, and is refused by the answer: before, it went in the time the word was fresh, to a server that reads
    // no name, which did it to, or gave the pass of, whatever machine of that name was at the tile. And a wall that
    // names none of its machines right after a word that it names them puts that word in doubt: a picture by its name
    // asks it anew.
    void aServerPutBackAMomentAfterItsWordIsAskedAgainBeforeWhatNamesItsMachine()
    {
        QByteArray version = "0.4.0";
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
            }
            if (asked.path == "/api/v1/wall") {
                const QByteArray named = R"({"devices": [{"id": "a", "target": "9f86d081884c7d659a2feaa0c55ad015"}]})";
                return Answered{200, version.startsWith("0.4") ? named : R"({"devices": [{"id": "a"}]})"_ba};
            }
            if (asked.path.startsWith("/api/v1/devices/a/snapshot")) {
                return Answered{200, aJpeg(), "image/jpeg"_ba};
            }
            return Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        // (Fresh all along, however slow the machine.)
        client.setVersionWordMs(600'000);
        const QString target = u"9f86d081884c7d659a2feaa0c55ad015"_s;
        core::Action aimed = core::Action::plain(u"atx_power_short"_s);
        aimed.target = target;
        core::MediaMount mount;
        mount.image = u"x.iso"_s;
        mount.machine = u"Build server"_s;
        mount.listed = u"0f1e2d3c4b5a69788796a5b4c3d2e1f0"_s;
        const auto wordIs = [&](const QByteArray& is) {
            version = is;
            return answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok();
        };
        // (What acts on the machine, a press, a way into its console and a change of media, is refused as by a server
        // before 0.4.0, which takes none; a live picture's pass as not where it was.)
        const auto refused = [](const auto& answer, const char* code = core::olderServer) {
            return !answer.ok() && answer.error().code == std::string(code);
        };
        for (int which = 0; which < 4; ++which) {
            QVERIFY(wordIs("0.4.0"));
            version = "0.3.1";
            const int asked = server.count("/healthz");
            if (which == 0) {
                QVERIFY(refused(answerTo<core::Done>([&](const auto& done) { client.act(u"a"_s, aimed, done); })));
            } else if (which == 1) {
                QVERIFY(refused(answerTo<QUrl>([&](const auto& done) { client.askConsole(u"a"_s, target, done); })));
            } else if (which == 2) {
                QVERIFY(refused(answerTo<QByteArray>([&](const auto& done) { client.askLive(u"a"_s, target, done); }),
                                core::notWhereItWas));
            } else {
                // (Put back from 0.4.0 to 0.3.1, which takes no change of media.)
                QVERIFY(refused(
                    answerTo<core::MediaDone>([&](const auto& done) { client.mountMedia(u"a"_s, mount, done); })));
            }
            QCOMPARE(server.count("/healthz"), asked + 1);
        }
        // A wall that names none of its machines, asked right after a word that they are named.
        QVERIFY(wordIs("0.4.0"));
        version = "0.3.1";
        QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        const int asked = server.count("/healthz");
        QVERIFY(refused(
            answerTo<core::Snapshot>([&](const auto& done) { client.askSnapshot(u"a"_s, 480, 0.5, target, done); }),
            core::notWhereItWas));
        QCOMPARE(server.count("/healthz"), asked + 1);
        QCOMPARE(server.count("/api/v1/devices/a/"), 0);
    }

    // The seventh re-check of the outside review of 0.2.1, x3.3: a press that waits for the server's word of what it is
    // goes no more where a wall asked meanwhile names another machine at its tile (before, it went, to the machine the
    // tile was given to), or none, nor where it named another and then the one of before again: that one is there
    // anew. Where the wall names the same machine there throughout, it goes.
    void aPressThatWaitsGoesNoMoreWhereTheWallPutAnotherMachineAtItsTile()
    {
        std::shared_ptr<std::atomic<bool>> healthHeld;
        QByteArray at = "192.168.1.21";
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                Answered itIs{200, core::testing::aQkvm040};
                itIs.held = std::exchange(healthHeld, nullptr);
                return itIs;
            }
            if (asked.path == "/api/v1/wall") {
                return at.isEmpty() ? Answered{200, R"({"devices": []})"}
                                    : Answered{200, R"({"devices": [{"id": "a", "name": "pc", "host": ")" + at +
                                                        R"(", "target": "0123456789abcdef0123456789abcdef"}]})"};
            }
            return Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(50);
        const auto wallIs = [&] { return answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok(); };
        const auto press = [&](const auto& told) {
            client.act(u"a"_s, atItsTile(core::Action::plain(u"atx_power"_s)), told);
        };
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        QVERIFY(wallIs());
        // (1: another machine there by then; 2: another, and then the one of before again; 3: none there by then; 0:
        // the same throughout.)
        for (const int then : {1, 2, 3, 0}) {
            // (Its word older than allowed: the press waits for it asked anew, held; the wall is asked meanwhile.)
            QTest::qWait(200);
            const auto held = std::make_shared<std::atomic<bool>>(true);
            const auto letGo = qScopeGuard([held] { held->store(false); });
            healthHeld = held;
            QList<base::Result<core::Done>> told;
            press([&told](const base::Result<core::Done>& one) { told.append(one); });
            QTRY_VERIFY(healthHeld == nullptr);
            const QByteArray was = at;
            if (then == 3) {
                at.clear();
            } else if (then != 0) {
                at = was == "192.168.1.21" ? "192.168.1.22" : "192.168.1.21";
            }
            QVERIFY(wallIs());
            if (then == 2) {
                at = was;
                QVERIFY(wallIs());
            }
            held->store(false);
            QTRY_COMPARE_WITH_TIMEOUT(told.size(), 1, 10'000);
            if (then != 0) {
                QVERIFY(!told.constFirst().ok());
                QCOMPARE(told.constFirst().error().code, std::string(core::notWhereItWas));
                QCOMPARE(server.count("/api/v1/devices/a/actions"), 0);
                if (then == 3) {
                    // (The machine on the wall again for the next.)
                    at = was;
                    QVERIFY(wallIs());
                }
            } else {
                QVERIFY2(told.constFirst().ok(),
                         told.constFirst().ok() ? "" : told.constFirst().error().message.c_str());
                QCOMPARE(server.count("/api/v1/devices/a/actions"), 1);
            }
        }
    }

    // The seventh re-check of the outside review of 0.2.1, x3.4: a change of media picked from a list with no mark (one
    // a server before 0.3.2 gives) goes to no server (from 0.4.0; before, it went with no mark to a server before
    // 0.3.2, to whatever machine of that name was at the tile): one before 0.4.0 takes no change of media at all
    // (the outside security review of 0.3.0, 8-F2), and one 0.4.0 or later refuses it, its list to be asked again.
    void aChangeOfMediaFromAListWithNoMarkGoesToNoServer()
    {
        QByteArray version = "0.3.1";
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
            }
            return Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(600'000);
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        core::MediaMount mount;
        mount.image = u"x.iso"_s;
        mount.machine = u"Build server"_s;
        const auto refused = [](const auto& answer, const char* code) {
            return !answer.ok() && answer.error().code == std::string(code);
        };
        const auto mounted = [&] {
            return answerTo<core::MediaDone>([&](const auto& done) { client.mountMedia(u"a"_s, mount, done); });
        };
        QVERIFY(refused(mounted(), core::olderServer));
        version = "0.4.0";
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        QVERIFY(refused(mounted(), core::notWhereItWas));
        QVERIFY(refused(answerTo<core::MediaDone>([&](const auto& done) {
                            client.unmountMedia(u"a"_s, u"x.iso"_s, u"Build server"_s, {}, done);
                        }),
                        core::notWhereItWas));
        QVERIFY(refused(answerTo<core::MediaDone>([&](const auto& done) {
                            client.deleteMedia(u"a"_s, u"x.iso"_s, u"Build server"_s, {}, done);
                        }),
                        core::notWhereItWas));
        QTest::qWait(100);
        QCOMPARE(server.count("/api/v1/devices/a/media"), 0);
    }

    // The seventh re-check of the outside review of 0.2.1, x3.5: a start into BIOS setup has the machine's power read
    // anew after the server's word of what it is, and goes only where that power is as the question said (before, the
    // word asked anew came between the read at the Yes and the start, for as long as it took, and a machine switched on
    // meanwhile was restarted). One asked with no power goes nowhere.
    void aStartIntoSetupHasItsPowerReadAnewAfterTheServersWord()
    {
        std::shared_ptr<std::atomic<bool>> healthHeld;
        bool on = false;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                Answered itIs{200, core::testing::aQkvm040};
                itIs.held = std::exchange(healthHeld, nullptr);
                return itIs;
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200, R"({"a": {"state": "online", "target": "0123456789abcdef0123456789abcdef", )"
                                     R"("atx": {"enabled": true, "power": )" +
                                         QByteArray(on ? "true" : "false") + "}}}"};
            }
            return Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(50);
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        core::Action setup = atItsTile(core::Action::plain(u"bios_setup"_s));
        setup.askedOn = false;
        // Its word older than allowed: asked anew, and held; meanwhile the machine is switched on.
        QTest::qWait(200);
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        healthHeld = held;
        QList<base::Result<core::Done>> told;
        client.act(u"a"_s, setup, [&told](const base::Result<core::Done>& one) { told.append(one); });
        QTRY_VERIFY(healthHeld == nullptr);
        on = true;
        held->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(told.size(), 1, 10'000);
        QVERIFY(!told.constFirst().ok());
        QCOMPARE(told.constFirst().error().code, std::string(core::ServerClient::notSent));
        QCOMPARE(server.count("/api/v1/devices/a/actions"), 0);
        // Asked as it is now: it goes, its power read right before.
        setup.askedOn = true;
        const int looks = server.count("/api/v1/status");
        const base::Result<core::Done> started =
            answerTo<core::Done>([&](const auto& done) { client.act(u"a"_s, setup, done); });
        QVERIFY2(started.ok(), started.ok() ? "" : started.error().message.c_str());
        QCOMPARE(server.count("/api/v1/status"), looks + 1);
        QCOMPARE(server.count("/api/v1/devices/a/actions"), 1);
        QCOMPARE(server.asked.constLast().path, QByteArray("/api/v1/devices/a/actions"));
        // One that says no power it was asked in: nothing.
        setup.askedOn.reset();
        const base::Result<core::Done> unsaid =
            answerTo<core::Done>([&](const auto& done) { client.act(u"a"_s, setup, done); });
        QVERIFY(!unsaid.ok());
        QCOMPARE(unsaid.error().code, std::string(core::ServerClient::notSent));
        QCOMPARE(server.count("/api/v1/devices/a/actions"), 1);
    }

    // The eighth re-check of the outside review of 0.2.1, y3.1: a start into BIOS setup does not go by a read of its
    // power whose answer came more than 4 seconds after it went out: the server's look it gives is older by that much,
    // and a machine switched on meanwhile would be restarted (before, an answer up to 10 seconds late was gone by).
    // Answered at once, it goes.
    void aStartIntoSetupGoesNotByAReadOfItsPowerThatCameLate()
    {
        std::shared_ptr<std::atomic<bool>> statusHeld;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, core::testing::aQkvm040};
            }
            if (asked.path == "/api/v1/status") {
                Answered off{200, R"({"a": {"state": "online", "target": "0123456789abcdef0123456789abcdef", )"
                                  R"("atx": {"enabled": true, "power": false}}})"};
                off.held = std::exchange(statusHeld, nullptr);
                return off;
            }
            return Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(600'000);
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        core::Action setup = atItsTile(core::Action::plain(u"bios_setup"_s));
        setup.askedOn = false;
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        statusHeld = held;
        QList<base::Result<core::Done>> told;
        client.act(u"a"_s, setup, [&told](const base::Result<core::Done>& one) { told.append(one); });
        QTRY_VERIFY(statusHeld == nullptr);
        QTest::qWait(4'600);
        held->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(told.size(), 1, 10'000);
        QVERIFY(!told.constFirst().ok());
        QCOMPARE(told.constFirst().error().code, std::string(core::ServerClient::notSent));
        QVERIFY2(QString::fromStdString(told.constFirst().error().message).contains(u"came too late"_s),
                 told.constFirst().error().message.c_str());
        QCOMPARE(server.count("/api/v1/devices/a/actions"), 0);
        const base::Result<core::Done> started =
            answerTo<core::Done>([&](const auto& done) { client.act(u"a"_s, setup, done); });
        QVERIFY2(started.ok(), started.ok() ? "" : started.error().message.c_str());
        QCOMPARE(server.count("/api/v1/devices/a/actions"), 1);
    }

    // ...and y3.4: a start into BIOS setup refused for another machine at its tile by its power's read (the read's row
    // names another PC) has the wall asked for again, as an action the server refuses so has (before, the refusal was
    // told and the wall left as it was). Where the server says a version that reads no `target`, the read is not asked,
    // and the start is refused as by a server before 0.4.0, which takes nothing that acts (the outside security review
    // of 0.3.0, 8-F2): its wall, which names no machine, is not asked again for it.
    void aStartIntoSetupRefusedForAnotherMachineAtItsTileHasTheWallAskedAgain()
    {
        QByteArray version = "0.4.0";
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200, R"({"a": {"state": "online", "target": "0f1e2d3c4b5a69788796a5b4c3d2e1f0", )"
                                     R"("atx": {"enabled": true, "power": true}}})"};
            }
            return Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(600'000);
        core::Action setup = core::Action::plain(u"bios_setup"_s);
        setup.askedOn = true;
        setup.target = u"9f86d081884c7d659a2feaa0c55ad015"_s;
        for (const QByteArray& is : {"0.4.0"_ba, "0.3.1"_ba}) {
            version = is;
            QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
            const QSignalSpy wallAsked(&client, &core::ServerClient::wallToAskAgain);
            const int looks = server.count("/api/v1/status");
            const base::Result<core::Done> refused =
                answerTo<core::Done>([&](const auto& done) { client.act(u"a"_s, setup, done); });
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string(is == "0.4.0" ? core::notWhereItWas : core::olderServer));
            QCOMPARE(wallAsked.count(), is == "0.4.0" ? 1 : 0);
            // (0.4.0: its row names another PC; 0.3.1: not asked at all.)
            QCOMPARE(server.count("/api/v1/status"), looks + (is == "0.4.0" ? 1 : 0));
        }
        QCOMPARE(server.count("/api/v1/devices/a/actions"), 0);
    }

    // ...and y3.2: calls that name their machine and wait together for the server's word asked after them are let go
    // by one word asked after them all (before, each waited for one more asking than the one before it: the fourth of
    // four waited for four, one after another).
    void callsThatWaitTogetherForTheServersWordAreLetGoByOneAskedAfterThemAll()
    {
        std::shared_ptr<std::atomic<bool>> healthHeld;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                Answered itIs{200, R"({"status": "ok", "version": "0.4.0", "api": ["v1"]})"};
                itIs.held = std::exchange(healthHeld, nullptr);
                return itIs;
            }
            return Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(600'000);
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        core::Action aimed = core::Action::plain(u"atx_power_short"_s);
        aimed.target = u"9f86d081884c7d659a2feaa0c55ad015"_s;
        const int asked = server.count("/healthz");
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        healthHeld = held;
        QList<base::Result<core::Done>> told;
        for (const QString& machine : {u"a"_s, u"b"_s, u"c"_s, u"d"_s}) {
            client.act(machine, aimed, [&told](const base::Result<core::Done>& one) { told.append(one); });
            QTRY_VERIFY(healthHeld == nullptr);
        }
        held->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(told.size(), 4, 20'000);
        for (const base::Result<core::Done>& one : std::as_const(told)) {
            QVERIFY2(one.ok(), one.ok() ? "" : one.error().message.c_str());
        }
        // (The first, by the word asked for it; the other three, by one word asked after them.)
        QCOMPARE(server.count("/healthz"), asked + 2);
    }

    // ...and y3.5: a wall asked before the last one and answered after it does not move the machines at its tiles: a
    // press that waits for the server's word goes where the newest wall still names the machine it was asked for
    // (before, the older wall's answer put the machine of before at the tile, and the press was refused as for another
    // machine).
    void aWallAnsweredLateDoesNotMoveTheMachinesAtItsTiles()
    {
        std::shared_ptr<std::atomic<bool>> healthHeld;
        std::shared_ptr<std::atomic<bool>> wallHeld;
        QByteArray at = "192.168.1.22";
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                Answered itIs{200, core::testing::aQkvm040};
                itIs.held = std::exchange(healthHeld, nullptr);
                return itIs;
            }
            if (asked.path == "/api/v1/wall") {
                Answered wall{200, R"({"devices": [{"id": "a", "name": "pc", "host": ")" + at +
                                       R"(", "target": "0123456789abcdef0123456789abcdef"}]})"};
                wall.held = std::exchange(wallHeld, nullptr);
                return wall;
            }
            return Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(50);
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        // A wall asked while the machine of before was at the tile, its answer held.
        const auto wallLate = std::make_shared<std::atomic<bool>>(true);
        const auto letWallGo = qScopeGuard([wallLate] { wallLate->store(false); });
        wallHeld = wallLate;
        QList<base::Result<core::Wall>> late;
        client.askWall([&late](const base::Result<core::Wall>& one) { late.append(one); });
        QTRY_VERIFY(wallHeld == nullptr);
        // Another machine there since, as a wall asked after it says.
        at = "192.168.1.21";
        QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        // A press that waits for the server's word asked anew; the older wall's answer comes meanwhile.
        QTest::qWait(200);
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        healthHeld = held;
        QList<base::Result<core::Done>> told;
        client.act(u"a"_s, atItsTile(core::Action::plain(u"atx_power"_s)),
                   [&told](const base::Result<core::Done>& one) { told.append(one); });
        QTRY_VERIFY(healthHeld == nullptr);
        wallLate->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(late.size(), 1, 10'000);
        QVERIFY(late.constFirst().ok());
        held->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(told.size(), 1, 10'000);
        QVERIFY2(told.constFirst().ok(), told.constFirst().ok() ? "" : told.constFirst().error().message.c_str());
        QCOMPARE(server.count("/api/v1/devices/a/actions"), 1);
    }

    // The eighth re-check of the outside review of 0.2.1, of r3.1: the server's word that it names its machines, asked
    // before a wall that names none of them and answered after that wall, does not end the doubt the wall cast. What
    // names its machine asks the word anew first, a picture as well as a press that was waiting for a word asked after
    // it (before, the older answer ended the doubt, and both went to a server put back to 0.3.1, to whatever machine
    // was at the tile).
    void aWordAskedBeforeAWallThatNamesNoMachineDoesNotEndTheDoubtOfThatWall()
    {
        QByteArray version = "0.4.0";
        std::shared_ptr<std::atomic<bool>> healthHeld;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                Answered itIs{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
                itIs.held = std::exchange(healthHeld, nullptr);
                return itIs;
            }
            if (asked.path == "/api/v1/wall") {
                const QByteArray named = R"({"devices": [{"id": "a", "target": "9f86d081884c7d659a2feaa0c55ad015"}]})";
                return Answered{200, version.startsWith("0.4") ? named : R"({"devices": [{"id": "a"}]})"_ba};
            }
            if (asked.path.startsWith("/api/v1/devices/a/snapshot")) {
                return Answered{200, aJpeg(), "image/jpeg"_ba};
            }
            return Answered{200, R"({"ok": true, "note": null})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(600'000);
        const QString target = u"9f86d081884c7d659a2feaa0c55ad015"_s;
        const auto refused = [](const auto& answer) {
            return !answer.ok() && answer.error().code == std::string(core::notWhereItWas);
        };
        for (const bool waiting : {false, true}) {
            version = "0.4.0";
            QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
            // Its word asked again (as a press that names its machine asks it), its answer of 0.4.0 held; the server
            // put back to 0.3.1 meanwhile, as a wall asked after that says.
            const auto held = std::make_shared<std::atomic<bool>>(true);
            const auto letGo = qScopeGuard([held] { held->store(false); });
            healthHeld = held;
            QList<base::Result<core::Health>> late;
            QList<base::Result<core::Done>> pressed;
            if (waiting) {
                core::Action aimed = core::Action::plain(u"atx_power_short"_s);
                aimed.target = target;
                client.act(u"a"_s, aimed, [&pressed](const base::Result<core::Done>& one) { pressed.append(one); });
            } else {
                client.askHealth([&late](const base::Result<core::Health>& one) { late.append(one); });
            }
            QTRY_VERIFY(healthHeld == nullptr);
            version = "0.3.1";
            QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
            held->store(false);
            if (waiting) {
                QTRY_COMPARE_WITH_TIMEOUT(pressed.size(), 1, 10'000);
                // (As by a server before 0.4.0, which the word asked anew says it is: it takes nothing that acts.)
                QVERIFY(!pressed.constFirst().ok());
                QCOMPARE(pressed.constFirst().error().code, std::string(core::olderServer));
            } else {
                QTRY_COMPARE_WITH_TIMEOUT(late.size(), 1, 10'000);
                QVERIFY(late.constFirst().ok());
                const int asked = server.count("/healthz");
                QVERIFY(refused(answerTo<core::Snapshot>(
                    [&](const auto& done) { client.askSnapshot(u"a"_s, 480, 0.5, target, done); })));
                QCOMPARE(server.count("/healthz"), asked + 1);
            }
            QCOMPARE(server.count("/api/v1/devices/a/"), 0);
        }
    }

    // The seventh re-check of the outside review of 0.2.1, x3.6 to x3.8: a pass for a console or a live picture, the
    // wall's order and a file of the wall, which wait for what answers there to say it is a QKVM (contact was lost),
    // go no more where the session was set anew meanwhile, or the program was locked (stopWhatWaitsToAct), as something
    // done to a machine goes no more: told as not sent. Before, they went once the word came, with the session of that
    // moment, or behind the lock.
    void whatGoesWithTheSessionGoesNoMoreAfterTheSessionChangedOrTheLock()
    {
        for (const bool byLock : {false, true}) {
            std::shared_ptr<std::atomic<bool>> healthHeld;
            bool another = false;
            StandIn server([&](const Asked& asked) {
                if (asked.path == "/healthz") {
                    Answered itIs{200, aQkvm};
                    itIs.held = std::exchange(healthHeld, nullptr);
                    return itIs;
                }
                if (asked.path == "/api/v1/wall") {
                    return another ? Answered{200, "<html>Something else</html>"_ba, "text/html"_ba} : emptyWall(asked);
                }
                return Answered{200, R"({"ok": true})"};
            });
            core::ServerClient client;
            QVERIFY(client.setAddress(server.address()).ok());
            client.setSession("s1");
            // Contact is lost: what answered the wall was no QKVM.
            another = true;
            QVERIFY(!answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
            another = false;
            const auto held = std::make_shared<std::atomic<bool>>(true);
            const auto letGo = qScopeGuard([held] { held->store(false); });
            healthHeld = held;
            QStringList told;
            const auto note = [&told](const QString& what) {
                return [&told, what](const auto& one) {
                    told.append(what + u": "_s + (one.ok() ? u"went"_s : QString::fromStdString(one.error().code)));
                };
            };
            client.askConsole(u"a"_s, {}, note(u"console"_s));
            client.askLive(u"a"_s, {}, note(u"live"_s));
            client.arrange({u"a"_s}, note(u"order"_s));
            client.exportWall(u"correct horse"_s, {}, {u"devices"_s}, note(u"export"_s));
            client.readFile("a file"_ba, {}, note(u"reading"_s));
            client.takeFile("a file"_ba, {}, {u"devices"_s}, note(u"taking"_s));
            QTRY_VERIFY(healthHeld == nullptr);
            if (byLock) {
                client.stopWhatWaitsToAct();
            } else {
                client.setSession("s2");
            }
            held->store(false);
            QTRY_COMPARE_WITH_TIMEOUT(told.size(), 6, 10'000);
            for (const QString& one : std::as_const(told)) {
                QVERIFY2(one.endsWith(QString::fromLatin1(core::ServerClient::notSent)), qPrintable(one));
            }
            for (const Asked& one : std::as_const(server.asked)) {
                QVERIFY2(one.path == "/healthz" || one.path == "/api/v1/wall", one.path.constData());
            }
        }
    }

    // The seventh re-check of the outside review of 0.2.1, x3.9: a yes to a sign-in that does not say `ok`, or names
    // nobody, is no QKVM's (one always says both): told as not understood, and its session is not taken (before, it
    // was, and kept).
    void aSignInsYesThatDoesNotSayOkOrNamesNobodyGivesNoSession_data()
    {
        QTest::addColumn<QByteArray>("said");
        QTest::newRow("names nobody") << QByteArray(R"({"ok": true})");
        QTest::newRow("says no ok") << QByteArray(R"({"user": {"id": "u1", "name": "anna", "role": "admin"}})");
        QTest::newRow("says it is not ok")
            << QByteArray(R"({"ok": false, "user": {"id": "u1", "name": "anna", "role": "admin"}})");
        QTest::newRow("says ok as a word")
            << QByteArray(R"({"ok": "true", "user": {"id": "u1", "name": "anna", "role": "admin"}})");
    }

    void aSignInsYesThatDoesNotSayOkOrNamesNobodyGivesNoSession()
    {
        QFETCH(const QByteArray, said);
        StandIn server([&said](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            if (asked.path == "/api/v1/login") {
                return Answered{200, said, "application/json", {"Set-Cookie: qkvm_session=anna1; Path=/; HttpOnly"}};
            }
            return emptyWall(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("kept1");
        const base::Result<core::Account> signedIn = answerTo<core::Account>(
            [&](const auto& done) { client.signIn(u"anna"_s, u"correct horse"_s, {}, false, done); });
        QVERIFY(!signedIn.ok());
        QCOMPARE(signedIn.error().code, std::string("bad_answer"));
        QCOMPARE(client.session(), QByteArray("kept1"));
    }

    // The seventh re-check of the outside review of 0.2.1, x3.1: a sign-in to a server, still in its handshake when
    // another is named, is ended there: it is not let through by the certificate the other one is known by (before, it
    // was, where the first showed that one, and the password went to it).
    void aSignInLeftInItsHandshakeIsNotLetThroughByTheNextServersCertificate()
    {
        StandIn first(emptyWall, tls("first"));
        StandIn second(emptyWall, tls("first"));
        core::ServerClient client;
        QVERIFY(client.setAddress(first.address()).ok());
        bool told = false;
        client.signIn(u"anna"_s, u"correct horse"_s, {}, false,
                      [&told](const base::Result<core::Account>&) { told = true; });
        QVERIFY(client.setAddress(second.address()).ok());
        client.setKnownCertificate(sha256Of("first"));
        QTRY_VERIFY_WITH_TIMEOUT(told, 10'000);
        QCOMPARE(first.count("/api/v1/login"), 0);
        QCOMPARE(second.count("/api/v1/login"), 0);
        // (The next server is spoken to as it is known.)
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
    }

    // The seventh re-check of the outside review of 0.2.1, x3.2: what a line of a visit that ended shows of its
    // certificate is shown to nobody: the certificate shown, which a yes keeps, stays the one of the visit under way
    // (before, a late line of the one before put its own there).
    void whatALineOfAVisitEndedShowsOfItsCertificateIsShownToNobody()
    {
        StandIn server(emptyWall, tls("first"));
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        bool told = false;
        client.askWall([&told](const base::Result<core::Wall>&) { told = true; });
        client.endTheVisit();
        QTRY_VERIFY_WITH_TIMEOUT(told, 10'000);
        QVERIFY(client.shownCertificate().isEmpty());
        // (A line of the visit under way shows it.)
        const base::Result<core::Wall> wall = answerTo<core::Wall>([&](const auto& done) { client.askWall(done); });
        QVERIFY(!wall.ok());
        QCOMPARE(wall.error().code, std::string(core::ServerClient::certificateUnknown));
        QCOMPARE(client.shownCertificate(), sha256Of("first"));
    }

    // The fifth re-check of the outside review of 0.2.1, v3.2: a `target` in a shape this program does not read
    // (unknownMark) is no word that the server names the machine at each tile. Where it last said it is a version
    // before 0.4.0, what names its machine by a `target` (a live view's pass, here: what acts on a machine goes to no
    // server before 0.4.0 at all) stays refused after a wall, or a row of how the machines are, that carries such a one
    // (before, it lifted that for every tile).
    void aTargetOfNoShapeIsNoWordThatTheServerNamesItsMachines()
    {
        for (const bool byTheWall : {true, false}) {
            QByteArray version = "0.4.0";
            QByteArray target = R"("9f86d081884c7d659a2feaa0c55ad015")";
            StandIn server([&](const Asked& asked) {
                if (asked.path == "/healthz") {
                    return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
                }
                if (asked.path == "/api/v1/wall") {
                    return Answered{200, R"({"devices": [{"id": "a", "target": )" + target + "}]}"};
                }
                if (asked.path == "/api/v1/status") {
                    return Answered{200, R"({"a": {"state": "online", "target": )" + target + "}}"};
                }
                return Answered{200, R"({"ok": true})"};
            });
            core::ServerClient client;
            QVERIFY(client.setAddress(server.address()).ok());
            client.setSession("s1");
            client.setVersionWordMs(600'000);
            QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
            QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
            // Put back to 0.3.1, and after that word a target of no shape.
            version = "0.3.1";
            QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
            target = "5";
            if (byTheWall) {
                QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
            } else {
                using Rows = QHash<QString, core::Status>;
                QVERIFY(answerTo<Rows>([&](const auto& told) { client.askStatus(told); }).ok());
            }
            const base::Result<QByteArray> passed = answerTo<QByteArray>(
                [&](const auto& done) { client.askLive(u"a"_s, u"9f86d081884c7d659a2feaa0c55ad015"_s, done); });
            QVERIFY2(!passed.ok(), byTheWall ? "by the wall" : "by a row");
            QCOMPARE(passed.error().code, std::string(core::notWhereItWas));
            QVERIFY(std::ranges::none_of(server.asked,
                                         [](const Asked& one) { return one.path.startsWith("/api/v1/devices/a/"); }));
        }
    }

    // The fifth re-check of the outside review of 0.2.1, v3.7: a server put from 0.3.1 to 0.4.0 in place, with nothing
    // failing meanwhile. A change of media that carries the mark of its list, refused by the server's last word of its
    // version, has that word asked anew (from 0.4.0 always, as all that acts on a machine), and goes where it says
    // 0.4.0 by then (before, it stayed refused until contact was lost and found again); where it still says 0.3.1,
    // refused as by a server before 0.4.0, which takes no change of media (the outside security review of 0.3.0,
    // 8-F2). (With a mark of a list as a server makes it, and taken only with that mark, as a server from 0.3.2 does:
    // the sixth re-check of the outside review of 0.2.1, w3.6, where any mark and any change were taken.)
    void aServerPutTo040InPlaceTakesAMarkedChangeOnceItsVersionIsAskedAnew()
    {
        QByteArray version = "0.3.1";
        const QString mark = u"0f1e2d3c4b5a69788796a5b4c3d2e1f0"_s;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
            }
            if (asked.path.startsWith("/api/v1/devices/a/media")) {
                return QJsonDocument::fromJson(asked.body).object().value("listed"_L1).toString() == mark
                           ? Answered{200, R"({"ok": true})"}
                           : Answered{409, R"({"code": "moved", "message": "The list moved on."})"};
            }
            return Answered{200, R"({"ok": true})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        client.setVersionWordMs(50);
        core::MediaMount mount;
        mount.image = u"x.iso"_s;
        mount.machine = u"Build server"_s;
        mount.listed = mark;
        const auto mounted = [&] {
            return answerTo<core::MediaDone>([&](const auto& done) { client.mountMedia(u"a"_s, mount, done); });
        };
        QVERIFY(answerTo<core::Health>([&](const auto& told) { client.askHealth(told); }).ok());
        base::Result<core::MediaDone> answer = mounted();
        QVERIFY(!answer.ok());
        QCOMPARE(answer.error().code, std::string(core::olderServer));
        // Its word old, the server still 0.3.1: asked anew, and refused.
        QTest::qWait(200);
        const int asked = server.count("/healthz");
        answer = mounted();
        QVERIFY(!answer.ok());
        QCOMPARE(answer.error().code, std::string(core::olderServer));
        QCOMPARE(server.count("/healthz"), asked + 1);
        QCOMPARE(server.count("/api/v1/devices/a/media"), 0);
        // Put to 0.4.0 in place: asked anew, and it goes.
        QTest::qWait(200);
        version = "0.4.0";
        answer = mounted();
        QVERIFY2(answer.ok(), answer.ok() ? "" : answer.error().message.c_str());
        QCOMPARE(server.count("/api/v1/devices/a/media"), 1);
    }

    // A live line that the server ends because the machine's tile was edited or removed (`bye gone`; also from 0.3.x)
    // has the wall asked for again, so that the large view's header shows the tile as it is now (the joint test of
    // 2026-11-24: it kept the old address). Its other goodbyes say nothing of the wall.
    void aLiveLineEndedForAnEditOfItsTileHasTheWallAskedAgain()
    {
        StandIn server(
            [](const Asked&) { return Answered{200, R"({"v": 2, "ticket": "p4ss-for-one-line_0123456789"})"}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        int wallAgain = 0;
        connect(&client, &core::ServerClient::wallToAskAgain, &client, [&] { ++wallAgain; });
        core::WallSource& source = client;
        const auto open = [&] {
            std::unique_ptr<core::Live> live;
            source.openLive(u"a"_s, {}, {800, 30}, [&](base::Result<std::unique_ptr<core::Live>> made) {
                if (made) {
                    live = std::move(made).value();
                }
            });
            // (Whoever calls looks that it is open.)
            static_cast<void>(QTest::qWaitFor([&] { return live != nullptr && live->isOpen(); }, 10000));
            return live;
        };
        std::unique_ptr<core::Live> first = open();
        QVERIFY(first != nullptr && first->isOpen());
        QSignalSpy firstClosed(first.get(), &core::Live::closed);
        server.live.hangUp(u"closing"_s, u"qKVM is restarting"_s);
        QTRY_COMPARE(firstClosed.size(), 1);
        QTest::qWait(100);
        QCOMPARE(wallAgain, 0);
        std::unique_ptr<core::Live> second = open();
        QVERIFY(second != nullptr && second->isOpen());
        QSignalSpy secondClosed(second.get(), &core::Live::closed);
        server.live.hangUp(u"gone"_s, u"This machine was changed or removed"_s);
        QTRY_COMPARE(secondClosed.size(), 1);
        QCOMPARE(secondClosed.at(0).at(0).toString(), u"gone"_s);
        QTRY_COMPARE(wallAgain, 1);
    }

    void anAnswerThatComesAByteAtATimeIsGivenUpOn()
    {
        // What answers begins at once, and then sends a byte every half second, without end:
        // it never falls silent for as long as an answer may be waited for. The whole of an
        // answer has a limit of its own, twice that long: for what a server says of itself,
        // which is asked of whatever stands at an address, and for every other call.
        StandIn dripping([](const Asked&) {
            Answered slow{200, QByteArray(60'000, ' ')};
            slow.byteEveryMs = 500;
            return slow;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(dripping.address()).ok());
        QElapsedTimer waited;
        waited.start();
        QList<base::Result<core::Health>> ofItself;
        QList<base::Result<QHash<QString, core::Status>>> ofTheMachines;
        client.askHealth([&](const base::Result<core::Health>& health) { ofItself.append(health); });
        client.askStatus(
            [&](const base::Result<QHash<QString, core::Status>>& status) { ofTheMachines.append(status); });
        QVERIFY2(QTest::qWaitFor([&] { return !ofItself.isEmpty() && !ofTheMachines.isEmpty(); }, 35'000),
                 "what dribbles was never given up on");
        // Not before an answer has had its time (ten seconds without a byte would have ended it
        // sooner, and there were none), and told as a server that did not answer: not as one
        // that is no QKVM, and not as a refusal.
        QVERIFY2(waited.elapsed() >= 15'000, QByteArray::number(waited.elapsed()).constData());
        QVERIFY(!ofItself.constFirst().ok());
        QCOMPARE(ofItself.constFirst().error().code, std::string(core::ServerClient::unreachable));
        QCOMPARE(ofItself.constFirst().error().message, std::string("qKVM did not answer in time."));
        QVERIFY(!ofTheMachines.constFirst().ok());
        QCOMPARE(ofTheMachines.constFirst().error().code, std::string(core::ServerClient::unreachable));
        QCOMPARE(dripping.asked.size(), 2);
    }
};

QTEST_GUILESS_MAIN(TestServerClient)
#include "test_server_client.moc"
