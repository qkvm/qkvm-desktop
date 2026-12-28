#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include <QBuffer>
#include <QByteArray>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QEvent>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProcess>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <qkvm/core/device_asker.h>
#include <qkvm/core/kvm_certificate.h>
#include <qkvm/core/network_end.h>

#include "heard_of_threads.h"
#include "held_at.h"
#include "held_in_the_clear.h"
#include "line_ends.h"
#include "line_threads.h"
#include "lost_with_its_line.h"
#include "own_line_reply.h"
#include "signer_far_away.h"
#include "slow_way.h"
#include "stand_in.h"

using namespace Qt::StringLiterals;
namespace base = qkvm::base;
using qkvm::core::DeviceAsker;
using qkvm::core::DeviceLine;
using qkvm::core::OwnLineReply;
using qkvm::core::testing::Answered;
using qkvm::core::testing::Asked;
using qkvm::core::testing::heldInTheClear;
using qkvm::core::testing::LostWithItsLine;
using qkvm::core::testing::NobodyThere;
using qkvm::core::testing::SlowWay;
using qkvm::core::testing::StandIn;
using qkvm::core::testing::Tls;

namespace {

// The times a real device is given, made short.
DeviceAsker::Times quick()
{
    return DeviceAsker::Times{1500, 1500, 1500};
}

DeviceAsker::Where at(const QString& address)
{
    DeviceAsker::Where where;
    where.address = QUrl(address);
    return where;
}

// A session in a header of its own, as a server's management controller has it (Redfish's X-Auth-Token).
DeviceAsker::Carried inAHeader()
{
    return DeviceAsker::Carried{DeviceAsker::Carried::In::Header, "X-Auth-Token"_ba};
}

DeviceAsker::Ask asking(const QByteArray& method, const QString& path)
{
    DeviceAsker::Ask question;
    question.method = method;
    question.path = path;
    question.largest = qsizetype{64} * 1024;
    // (A Redfish service root is the one read before a password: what goes only on its line goes behind it. The fifth
    // re-check of the outside review of 0.2.1, 1.3.)
    question.beforeAPassword = method == "GET"_ba && path == u"/redfish/v1/"_s;
    return question;
}

// Asks, lets the program's loop run until the answer is there, and gives it.
base::Result<DeviceAsker::Reply> answerTo(DeviceAsker& asker, const DeviceAsker::Ask& question,
                                          const QByteArray& token = {}, int withinMs = 20000)
{
    QList<base::Result<DeviceAsker::Reply>> answers;
    asker.send(question, token, [&](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
    if (!answers.isEmpty()) {
        return base::Error{"at_once", "The answer came before the call came back."};
    }
    if (!QTest::qWaitFor([&] { return !answers.isEmpty(); }, withinMs)) {
        return base::Error{"never", "The call was never answered."};
    }
    return answers.takeFirst();
}

std::string codeOf(const base::Result<DeviceAsker::Reply>& reply)
{
    return reply ? std::string("ok") : reply.error().code;
}

Tls tls(const char* name)
{
    const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
    return {folder + QLatin1StringView(name) + u".crt"_s, folder + QLatin1StringView(name) + u".key"_s};
}

// Reproduce a received request whose send notification was not recorded (as test_kvmd_device.cpp has it):
// only the reply's own note of it is undone; the loopback exchange still occurs.
class UnreportedSend final : public QObject {
protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::DynamicPropertyChange &&
            static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "wentOut"_ba &&
            watched->property("wentOut").toBool()) {
            watched->setProperty("wentOut", false);
        }
        return false;
    }
};

// A device that answers a question for /gush, asked in any way, with no length, and then `bytes` of it as fast as its
// line takes them, in a thread of its own: so it goes on while the test's thread is held. Made `held`, it says nothing,
// once asked, until it is let go of (letGo). Anything else it is asked, it has none of.
class Gush : public QThread {
public:
    explicit Gush(qint64 bytes, bool held = false) : m_bytes(bytes), m_held(held)
    {
        start();
        m_listening.acquire();
    }
    ~Gush() override
    {
        requestInterruption();
        wait();
    }
    Gush(const Gush&) = delete;
    Gush& operator=(const Gush&) = delete;
    Gush(Gush&&) = delete;
    Gush& operator=(Gush&&) = delete;

    QString address() const { return u"http://127.0.0.1:%1"_s.arg(m_port.load()); }
    quint16 port() const { return m_port.load(); }
    // The port of whoever asked, at the other end of its line (0 until it asked).
    quint16 askedFrom() const { return m_askedFrom.load(); }
    qint64 sent() const { return m_sent.load(); }
    void letGo() { m_held.store(false); }
    static QByteArray head() { return "HTTP/1.1 200 X\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\n"_ba; }

protected:
    void run() override
    {
        QTcpServer server;
        server.listen(QHostAddress::LocalHost, 0);
        m_port.store(server.serverPort());
        m_listening.release();
        const QByteArray piece(qsizetype{256} * 1024, ' ');
        while (!isInterruptionRequested()) {
            if (!server.waitForNewConnection(50)) {
                continue;
            }
            QTcpSocket* line = server.nextPendingConnection();
            QByteArray asked;
            while (!asked.contains("\r\n\r\n") && line->waitForReadyRead(5000)) {
                asked += line->readAll();
            }
            if (!asked.left(asked.indexOf("\r\n")).contains(" /gush ")) {
                pushed(line, "HTTP/1.1 404 X\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"_ba);
                line->disconnectFromHost();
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
    // Hands the bytes to Windows, waiting for as long as its line takes none; false: the line is gone, or the test is
    // over.
    bool pushed(QTcpSocket* line, const QByteArray& bytes) const
    {
        line->write(bytes);
        while (line->bytesToWrite() > 0) {
            if (isInterruptionRequested() || line->state() != QAbstractSocket::ConnectedState) {
                return false;
            }
            line->waitForBytesWritten(50);
        }
        return true;
    }

    qint64 m_bytes;
    std::atomic<bool> m_held;
    QSemaphore m_listening;
    std::atomic<quint16> m_port{0};
    std::atomic<quint16> m_askedFrom{0};
    std::atomic<qint64> m_sent{0};
};

// A device, on a thread of its own, that keeps every line, answers each question on it whole, and beside that says on a
// line whatever a case tells it to, whenever it tells it to, with nothing that asks for it: behind an answer in the
// same breath (which its answer says itself), while the line waits, before the question goes, or before any question
// (`first`). Made so, it `ends` each line right behind its answer. An empty answer is none: it says nothing. Where its
// callers are `held` (held_in_the_clear.h), it lets in no more of them once it is told so (letInNobody, endTheLine),
// until it is told to (letIn). What it heard, and on which line, is kept.
class SpeaksUnasked {
public:
    struct Heard {
        QByteArray method;
        QByteArray path;
        int line = 0; // counted from 1, in the order the lines came
    };

    explicit SpeaksUnasked(std::function<QByteArray(const Heard&)> answer, QByteArray first = {}, bool ends = false,
                           bool held = false)
        : m_answer(std::move(answer)), m_first(std::move(first)), m_ends(ends)
    {
        m_there.moveToThread(&m_thread);
        m_thread.start();
        there([this, held] {
            m_server = held ? heldInTheClear() : std::make_unique<QTcpServer>();
            QObject::connect(m_server.get(), &QTcpServer::pendingConnectionAvailable, &m_there, [this] {
                while (QTcpSocket* line = m_server->nextPendingConnection()) {
                    m_lines.append(line);
                    const int number = static_cast<int>(m_lines.size());
                    QObject::connect(line, &QTcpSocket::readyRead, &m_there,
                                     [this, line, number] { hear(line, number); });
                    put(line, m_first);
                }
            });
            if (!held) {
                m_server->listen(QHostAddress::LocalHost, 0);
            }
            m_port = m_server->serverPort();
        });
    }
    ~SpeaksUnasked()
    {
        there([this] { m_server.reset(); });
        m_thread.quit();
        m_thread.wait();
    }
    SpeaksUnasked(const SpeaksUnasked&) = delete;
    SpeaksUnasked& operator=(const SpeaksUnasked&) = delete;
    SpeaksUnasked(SpeaksUnasked&&) = delete;
    SpeaksUnasked& operator=(SpeaksUnasked&&) = delete;

    QString address() const { return u"http://127.0.0.1:%1"_s.arg(m_port); }
    // Says `bytes` on the line that came last: back once Windows has all of it, and a moment after, in which it is at
    // the other end.
    void say(const QByteArray& bytes)
    {
        there([this, &bytes] {
            if (!m_lines.isEmpty()) {
                put(m_lines.constLast(), bytes);
            }
        });
        QThread::msleep(50);
    }
    // Ends the line that came last, without a word: back a moment after, in which that is known at the other end. With
    // `letsInNoMore`, whoever calls from here on waits to be let in (callers held).
    void endTheLine(bool letsInNoMore = false)
    {
        there([this, letsInNoMore] {
            if (letsInNoMore) {
                m_server->pauseAccepting();
            }
            if (!m_lines.isEmpty()) {
                m_lines.constLast()->disconnectFromHost();
            }
        });
        QThread::msleep(50);
    }
    // Whoever calls from here on waits to be let in (callers held), until letIn.
    void letInNobody()
    {
        there([this] { m_server->pauseAccepting(); });
    }
    void letIn()
    {
        there([this] { m_server->resumeAccepting(); });
    }
    QList<Heard> heard()
    {
        QList<Heard> all;
        there([this, &all] { all = m_heard; });
        return all;
    }
    int lines()
    {
        int all = 0;
        there([this, &all] { all = static_cast<int>(m_lines.size()); });
        return all;
    }
    // Waits, this thread's loop not turning, until the device has answered `questions` of them, or taken as many lines
    // as `lines` (a minute at the most, against a hang alone), and a moment more, in which what it said is here.
    bool waitsUntil(int questions, int lineCount)
    {
        for (int tries = 0; tries < 6000; ++tries) {
            if (static_cast<int>(heard().size()) >= questions && lines() >= lineCount) {
                QThread::msleep(50);
                return true;
            }
            QThread::msleep(10);
        }
        return false;
    }

private:
    template <typename What>
    void there(What what)
    {
        QMetaObject::invokeMethod(&m_there, std::move(what), Qt::BlockingQueuedConnection);
    }
    static void put(QTcpSocket* line, const QByteArray& bytes)
    {
        line->write(bytes);
        while (line->bytesToWrite() > 0 && line->waitForBytesWritten(5000)) {
        }
    }
    void hear(QTcpSocket* line, int number)
    {
        QByteArray& soFar = m_reading[line];
        soFar += line->readAll();
        for (qsizetype end = soFar.indexOf("\r\n\r\n"); end >= 0; end = soFar.indexOf("\r\n\r\n")) {
            const QByteArray head = soFar.first(end);
            qsizetype body = 0;
            for (const QByteArray& header : head.split('\n')) {
                if (header.toLower().startsWith("content-length:")) {
                    body = header.sliced(15).trimmed().toLongLong();
                }
            }
            if (soFar.size() < end + 4 + body) {
                return;
            }
            soFar.remove(0, end + 4 + body);
            const QList<QByteArray> first = head.first(head.indexOf("\r\n")).split(' ');
            m_heard.append(Heard{first.value(0), first.value(1), number});
            put(line, m_answer(m_heard.constLast()));
            if (m_ends) {
                line->disconnectFromHost();
                return;
            }
        }
    }

    std::function<QByteArray(const Heard&)> m_answer;
    QByteArray m_first;
    bool m_ends;
    QThread m_thread;
    QObject m_there;
    std::unique_ptr<QTcpServer> m_server;
    quint16 m_port = 0;
    QList<QTcpSocket*> m_lines;
    QHash<QTcpSocket*, QByteArray> m_reading;
    QList<Heard> m_heard;
};

// An answer as a device says one of the length it says: HTTP/1.1, and its line kept.
QByteArray wholeAnswer(int status, const QByteArray& body)
{
    return "HTTP/1.1 " + QByteArray::number(status) +
           " X\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" +
           body;
}

// What was heard, as a case says it where it fails.
QString saidOf(const QList<SpeaksUnasked::Heard>& heard)
{
    QStringList said;
    for (const SpeaksUnasked::Heard& one : heard) {
        said.append(
            u"%1 %2 on line %3"_s.arg(QString::fromLatin1(one.method), QString::fromLatin1(one.path)).arg(one.line));
    }
    return said.join(u"; "_s);
}

// A line's thread put aside, and let go on (a minute at the most, against a hang alone).
struct Aside {
    QSemaphore there;
    QSemaphore on;

    void waitHere()
    {
        there.release();
        on.tryAcquire(1, 60'000);
    }
};

// The moments at which what a controller sends unasked is there before the question on a line handed on goes.
enum class Unasked {
    BehindTheAnswer,    // in the same breath as the answer before
    BehindAPiece,       // behind that answer, which fills the pieces its line is read in (64 KB)
    OnceItIsHeard,      // as that answer is heard, before the question is asked
    OnceItIsAsked,      // in the same turn, behind the asking
    WhileTheLineWaits,  // with nobody on it
    BeforeItIsHandedOn, // once it was said here, its line's thread not at it yet
    AsItIsSaid,         // come off the line by its thread, which is put aside there until it was said here
};

Answered silence()
{
    Answered never;
    never.never = true;
    return never;
}

// Where a stand-in is, over HTTPS known by its certificate.
DeviceAsker::Where whereOf(const StandIn& device, bool https)
{
    DeviceAsker::Where where = at(device.address());
    if (https) {
        where.knownByCertificate = true;
        where.certificate = StandIn::certificateIn(tls("first").certificateFile).digest(QCryptographicHash::Sha256);
    }
    return where;
}

// Keys for a kvmd, as its driver sends them after the read of its switch: by `outBy`.
DeviceAsker::Ask keysFor(QDeadlineTimer outBy)
{
    DeviceAsker::Ask keys = asking("POST"_ba, u"/api/hid/events/send_shortcut"_s);
    keys.query.addQueryItem(u"keys"_s, u"ShiftLeft"_s);
    keys.doesSomething = true;
    keys.outBy = outBy;
    return keys;
}

// A device that speaks before it is asked: to whoever calls, at once, on a thread of its own (so that this one may
// stand still meanwhile), and it keeps what it hears.
class SpeaksFirst final : public QThread {
public:
    explicit SpeaksFirst(QByteArray first) : m_first(std::move(first))
    {
        start();
        m_ready.acquire();
    }
    ~SpeaksFirst() override
    {
        quit();
        wait();
    }
    SpeaksFirst(const SpeaksFirst&) = delete;
    SpeaksFirst& operator=(const SpeaksFirst&) = delete;
    SpeaksFirst(SpeaksFirst&&) = delete;
    SpeaksFirst& operator=(SpeaksFirst&&) = delete;

    QString address() const { return u"http://127.0.0.1:%1"_s.arg(m_port); }
    QByteArray heard()
    {
        const std::scoped_lock held(m_lock);
        return m_heard;
    }

protected:
    void run() override
    {
        QTcpServer server;
        server.listen(QHostAddress::LocalHost);
        m_port = server.serverPort();
        connect(&server, &QTcpServer::newConnection, &server, [this, &server] {
            while (QTcpSocket* line = server.nextPendingConnection()) {
                connect(line, &QTcpSocket::readyRead, line, [this, line] {
                    const std::scoped_lock held(m_lock);
                    m_heard += line->readAll();
                });
                line->write(m_first);
                line->flush();
            }
        });
        m_ready.release();
        exec();
    }

private:
    QByteArray m_first;
    QSemaphore m_ready;
    quint16 m_port = 0;
    std::mutex m_lock;
    QByteArray m_heard;
};

// Every line's thread held at its next turn until let go of.
class LinesHeld {
public:
    // Each of them, once it is held; false where none ran, or not all were held within a minute.
    bool hold()
    {
        m_asked = qkvm::core::lines::askEach([this] {
            std::unique_lock held(m_lock);
            ++m_held;
            m_changed.notify_all();
            m_changed.wait_for(held, std::chrono::minutes(1), [this] { return m_letGo; });
        });
        std::unique_lock held(m_lock);
        return m_asked > 0 && m_changed.wait_for(held, std::chrono::minutes(1), [this] { return m_held == m_asked; });
    }
    void letGo()
    {
        {
            const std::scoped_lock held(m_lock);
            m_letGo = true;
        }
        m_changed.notify_all();
    }

private:
    std::mutex m_lock;
    std::condition_variable m_changed;
    int m_asked = 0;
    int m_held = 0;
    bool m_letGo = false;
};

// A line made for a question whose word Qt did not give in time (it comes a moment after the line began): only the
// reply's note of it is undone, the line is made as ever.
class UnheardLine final : public QObject {
protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::DynamicPropertyChange &&
            static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "lineMadeForIt"_ba &&
            watched->property("lineMadeForIt").toBool()) {
            watched->setProperty("lineMadeForIt", false);
        }
        return false;
    }
};

// A socket that says how much waits in it to leave, whatever Windows took.
class SocketThatHolds final : public QTcpSocket {
public:
    qint64 left = 0;
    qint64 bytesToWrite() const override { return left; }
};

// ...and one of TLS, which holds what it encrypted apart (QSslSocket::encryptedBytesToWrite, none for one that is not
// connected). It may fail, and throw what waits away, as it is looked at for the `failsAtLook`th time (the flush of the
// stand-in's hook, which cannot be made to fail in its own breath by a real socket).
class SocketThatHoldsOverTls final : public QSslSocket {
public:
    qint64 left = 0;
    int failsAtLook = 0;
    qint64 bytesToWrite() const override
    {
        if (failsAtLook > 0 && ++m_looks == failsAtLook) {
            auto* self = const_cast<SocketThatHoldsOverTls*>(this); // NOLINT(cppcoreguidelines-pro-type-const-cast)
            self->left = 0;
            emit self->errorOccurred(QAbstractSocket::RemoteHostClosedError);
        }
        return left;
    }

private:
    mutable int m_looks = 0;
};

} // namespace

// How the driver of a KVM or a server's controller of this PC's own asks it a question (device_asker.h),
// beyond what the kvmd's and the JetKVM's tests try of it: the questions a controller is asked (PATCH and
// DELETE), the headers a question may send, the session carried in a header of its own, and the headers of
// an answer read as they were sent.
class TestDeviceAsker : public QObject {
    Q_OBJECT

    LostWithItsLine m_lost; // (a device that closes its lines without a word)

private slots:
    void init() { m_lost.rowBegins(); }
    void initTestCase()
    {
        // The asker chooses Windows' own TLS, which is refused once TLS is in use: so one is made before
        // anything else touches TLS.
        const DeviceAsker first(DeviceAsker::Where{}, quick(), "auth_token"_ba);
    }

    void aManagerEndedOffThisThreadEndsItsQuestionsHereAndTheRestElsewhere()
    {
        // (network_end.h.) Its questions are this thread's, and go here and now, as its own end has them go; the rest
        // of it ends on a thread kept for that.
        StandIn silent([](const Asked&) { return silence(); });
        auto* network = new QNetworkAccessManager; // NOLINT(cppcoreguidelines-owning-memory): ended below
        QNetworkReply* question = network->get(QNetworkRequest(QUrl(silent.address() + u"/api/auth/check"_s)));
        QTRY_COMPARE(silent.asked.size(), 1);
        std::atomic<QThread*> questionOn{nullptr};
        std::atomic<QThread*> managerOn{nullptr};
        connect(question, &QObject::destroyed, [&questionOn] { questionOn = QThread::currentThread(); });
        connect(network, &QObject::destroyed, [&managerOn] { managerOn = QThread::currentThread(); });
        qkvm::core::endOffThisThread(network);
        QCOMPARE(questionOn.load(), QThread::currentThread());
        QTRY_VERIFY(managerOn.load() != nullptr);
        QVERIFY(managerOn.load() != QThread::currentThread());
    }

    // (kept_with.h, as test_core_server_client has it of a call to a server.) The question, and whoever is to hear its
    // answer, end on this thread wherever Qt lets go of what listens to its reply: played by another thread inside a
    // signal of the reply, which holds its connections while the asker ends with the question out; Qt lets go of them
    // there, as the signal ends.
    void whatAQuestionKeepsEndsOnThisThreadWhereverQtLetsGoOfItsReply()
    {
        StandIn silent([](const Asked&) { return silence(); });
        // (Times that do not end it meanwhile.)
        auto asker = std::make_unique<DeviceAsker>(at(silent.address()), DeviceAsker::Times{60'000, 60'000, 60'000},
                                                   "auth_token"_ba);
        std::atomic<QThread*> hearerEndedOn{nullptr};
        std::atomic<QThread*> questionEndedOn{nullptr};
        QNetworkReply* reply = nullptr;
        {
            // (Whoever is to hear the answer holds the first, and the question the second; each says where it ended.)
            const std::shared_ptr<void> hearer(nullptr,
                                               [&hearerEndedOn](void*) { hearerEndedOn = QThread::currentThread(); });
            const std::shared_ptr<void> ofTheQuestion(
                nullptr, [&questionEndedOn](void*) { questionEndedOn = QThread::currentThread(); });
            DeviceAsker::Ask question = asking("GET"_ba, u"/api/info"_s);
            question.handed = [&reply, ofTheQuestion](QNetworkReply* handed) { reply = handed; };
            asker->send(question, {}, [hearer](const base::Result<DeviceAsker::Reply>&) {});
        }
        QTRY_COMPARE(silent.asked.size(), 1);
        QVERIFY(reply != nullptr);
        const qkvm::core::testing::HeardOfThreads heard;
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
        asker.reset();
        ended.release();
        elsewhere.join();
        QVERIFY2(hearerEndedOn.load() == QThread::currentThread(),
                 "Whoever was to hear the answer ended on another thread.");
        QVERIFY2(questionEndedOn.load() == QThread::currentThread(), "The question ended on another thread.");
        const QStringList said = qkvm::core::testing::HeardOfThreads::said();
        QVERIFY2(said.isEmpty(), qPrintable(said.join(u" | "_s)));
    }

    void aLineAtASignersPlaceIsThisProgramsOnlyWhereThisProgramMadeIt()
    {
        // (signer_far_away.h.) What a place of a signer counts as reached is a line of this program's to it, none of
        // which is to come (2-C1). Windows' LSASS fetches there as well, on behalf of the test's server, and a second
        // run of the same program at once may fetch at the same place: another program's is told at once that there
        // is nothing there, and is not counted. Here Windows' own curl is the other program.
        const qkvm::core::testing::SignerFarAway far(qkvm::core::testing::stallsOfTheAsker);
        QVERIFY2(far.isListening(), qPrintable(far.said()));
        const QString curl = qEnvironmentVariable("SystemRoot") + u"/System32/curl.exe"_s;
        QVERIFY2(QFile::exists(curl), qPrintable(curl));
        QProcess other;
        other.start(curl, {u"--silent"_s, u"--max-time"_s, u"20"_s, u"--output"_s, u"NUL"_s, u"--write-out"_s,
                           u"%{http_code}"_s, u"http://127.0.0.1:%1/signer.crt"_s.arg(far.port())});
        QTRY_VERIFY_WITH_TIMEOUT(other.state() == QProcess::NotRunning, 30'000);
        QCOMPARE(other.readAllStandardOutput(), "404"_ba);
        QCOMPARE(far.reached(), 0);
        QTcpSocket mine;
        mine.connectToHost(QHostAddress::LocalHost, far.port());
        QTRY_COMPARE(far.reached(), 1);
        // (And a line is no asking of the program's fetcher: nothing asked it here.)
        QCOMPARE(far.asked(), 0);
        qInfo("%s", qPrintable(far.said()));
    }

    void aQuestionHasNothingFetchedForTheCertificateItIsShown()
    {
        // (The second security review of 0.3.0, 2-C1.) A device whose certificate's signer is not sent and is named at
        // an http and an ldap place (signer_far_away.h: Fetches). Windows fetched it from inside the program on an
        // asker's line, the one known by its certificate too, and signed on at an http place that asked who fetches.
        // Nothing of this program's reaches either place now: the program's fetcher is asked, and refuses
        // (certificate_fetches.h). Known by its certificate, the question is answered as before; known by Windows'
        // word, it is refused, and the person is told what to do (kvm::chainNotSentSentence).
        const auto& fetches = qkvm::core::testing::fetchesOfTheAsker;
        const qkvm::core::testing::SignerFarAway far(fetches);
        QVERIFY2(far.isListening(), qPrintable(far.said()));
        StandIn device([](const Asked&) { return Answered{200, "{}"}; }, tls(fetches.name));
        DeviceAsker::Where pinned = at(device.address());
        pinned.knownByCertificate = true;
        pinned.certificate =
            StandIn::certificateIn(tls(fetches.name).certificateFile).digest(QCryptographicHash::Sha256);
        DeviceAsker known(pinned, DeviceAsker::Times{10'000, 10'000, 10'000}, "auth_token"_ba);
        const auto answered = answerTo(known, asking("GET"_ba, u"/api/auth/check"_s));
        QVERIFY2(answered.ok(), answered ? "" : answered.error().message.c_str());
        DeviceAsker byWindows(at(device.address()), DeviceAsker::Times{10'000, 10'000, 10'000}, "auth_token"_ba);
        const auto refused = answerTo(byWindows, asking("GET"_ba, u"/api/auth/check"_s));
        QVERIFY(!refused.ok());
        QCOMPARE(QByteArray::fromStdString(refused.error().code), "cert_invalid"_ba);
        QCOMPARE(QByteArray::fromStdString(refused.error().message), QByteArray(qkvm::core::kvm::chainNotSentSentence));
        QTest::qWait(500);
        qInfo("%s", qPrintable(far.said()));
        QVERIFY2(far.reached() == 0, qPrintable(far.said()));
        QVERIFY2(far.asked() > 0, qPrintable(far.said())); // (Windows asked the program's fetcher, which refused)
    }

    void anAskerThatEndsWhileWindowsFetchesASignerDoesNotHoldTheInterfaceThread()
    {
        // (The LOW of beta 2's review.) Every manager of Qt's for HTTP speaks on a thread of its own, and its end
        // waits up to five seconds for that thread. An asker has one (a driver's, and one for each sign-in of a
        // kvmd's or a JetKVM's), and ends with its driver or its sign-in. Where a line's certificate is being judged
        // then, and Windows fetches its signer from an address that does not answer (an AIA fetch on a PC without
        // internet), that thread is held: the interface thread was held with it, as the asker ended. It is not
        // (network_end.h).
        // (This program's own certificate and ports: signer_far_away.h.)
        const auto& stalls = qkvm::core::testing::stallsOfTheAsker;
        const qkvm::core::testing::SignerFarAway far(stalls);
        QVERIFY2(far.isListening(), qPrintable(far.said()));
        const qkvm::core::testing::TlsDoorElsewhere door(tls(stalls.name));
        QVERIFY(door.speaksWindowsOwnTls());
        DeviceAsker::Where where;
        where.address = QUrl(door.address());
        auto asker = std::make_unique<DeviceAsker>(where, DeviceAsker::Times{30'000, 30'000, 30'000}, "auth_token"_ba);
        DeviceAsker::Ask look;
        look.path = u"/api/auth/check"_s;
        look.largest = 4096;
        QVERIFY(asker->sendOut(look, {}).ok());
        // Its line's certificate judged: Windows asks for the signer from where the certificate says, for this program
        // here, and is held there as the asker ends.
        QVERIFY2(QTest::qWaitFor([&far] { return far.asked() > 0; }, 60'000),
                 qPrintable(u"Windows did not ask for the signer here for this program: "_s + far.said()));
        QVERIFY2(far.waitedOn() > 0, qPrintable(far.said()));
        const qkvm::core::testing::Stillness still;
        asker.reset();
        QTest::qWait(6000);
        QVERIFY2(still.longestMs() < 1000,
                 qPrintable(
                     u"The interface thread was held still for %1 ms (%2)."_s.arg(still.longestMs()).arg(far.said())));
        // (And Windows still waited on that fetch all through: what was measured is an end while its thread was held.)
        QVERIFY2(far.waitedOn() > 0, qPrintable(far.said()));
        // Nothing of this program's reached the place itself (2-C1).
        QVERIFY2(far.reached() == 0, qPrintable(far.said()));
        qInfo("%s", qPrintable(far.said()));
    }

    void qtSaysWhenADeleteOrAPatchHasGoneOut()
    {
        // What the asker leans on, as for a GET and a POST (the kvmd's tests try those): whether a question
        // has gone out decides between "the device is not there" and "it may have been done".
        StandIn silent([](const Asked&) { return silence(); });
        QNetworkAccessManager network;
        QNetworkRequest request(QUrl(silent.address() + u"/redfish/v1/SessionService/Sessions/1"_s));
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        QNetworkReply* gone = network.deleteResource(request);
        QSignalSpy goneWent(gone, &QNetworkReply::requestSent);
        const bool deleteSaid = goneWent.wait(3000);
        request.setRawHeader("Content-Type"_ba, "application/json"_ba);
        QNetworkReply* changed = network.sendCustomRequest(request, "PATCH"_ba, R"({"IndicatorLED":"Lit"})"_ba);
        QSignalSpy changedWent(changed, &QNetworkReply::requestSent);
        const bool patchSaid = changedWent.wait(3000);
        QVERIFY(deleteSaid);
        QVERIFY(patchSaid);
        QTRY_COMPARE(silent.asked.size(), 2);
        QCOMPARE(silent.asked.at(0).method, "DELETE"_ba);
        QCOMPARE(silent.asked.at(1).method, "PATCH"_ba);

        // A PATCH with nothing to send along, as a POST with nothing: Qt does not say it went, although it
        // did. So the asker puts no limit on such a question's being let in. (If this ever fails, Qt has
        // mended it.)
        request.setRawHeader("Content-Type"_ba, "application/octet-stream"_ba);
        QNetworkReply* bare = network.sendCustomRequest(request, "PATCH"_ba, QByteArray());
        QSignalSpy bareWent(bare, &QNetworkReply::requestSent);
        QVERIFY(!bareWent.wait(1500));
        QCOMPARE(silent.asked.size(), 3);
        QCOMPARE(silent.asked.at(2).method, "PATCH"_ba);
    }

    void aDeleteAndAPatchAreHeardAsSuch()
    {
        StandIn device([](const Asked&) { return Answered{204, {}}; });
        DeviceAsker asker(at(device.address()), quick(), inAHeader());
        QCOMPARE(answerTo(asker, asking("DELETE"_ba, u"/redfish/v1/SessionService/Sessions/7"_s)).value().status, 204);
        DeviceAsker::Ask light = asking("PATCH"_ba, u"/redfish/v1/Systems/Self"_s);
        light.body = R"({"IndicatorLED":"Lit"})"_ba;
        light.bodyIs = "application/json"_ba;
        QVERIFY(answerTo(asker, light));
        DeviceAsker::Ask shutDown = asking("POST"_ba, u"/redfish/v1/Systems/Self/Actions/ComputerSystem.Reset"_s);
        shutDown.body = R"({"ResetType":"GracefulShutdown"})"_ba;
        shutDown.bodyIs = "application/json"_ba;
        QVERIFY(answerTo(asker, shutDown));
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1"_s)));
        QCOMPARE(device.asked.size(), 4);
        QCOMPARE(device.asked.at(0).method, "DELETE"_ba);
        QCOMPARE(device.asked.at(0).path, "/redfish/v1/SessionService/Sessions/7"_ba);
        QVERIFY(device.asked.at(0).body.isEmpty());
        QCOMPARE(device.asked.at(1).method, "PATCH"_ba);
        QCOMPARE(device.asked.at(1).path, "/redfish/v1/Systems/Self"_ba);
        QCOMPARE(device.asked.at(1).body, R"({"IndicatorLED":"Lit"})"_ba);
        QCOMPARE(device.asked.at(1).headers.value("content-type"), "application/json"_ba);
        QCOMPARE(device.asked.at(2).method, "POST"_ba);
        QCOMPARE(device.asked.at(2).body, R"({"ResetType":"GracefulShutdown"})"_ba);
        QCOMPARE(device.asked.at(3).method, "GET"_ba);
    }

    void aPathGoesAsItIsWritten()
    {
        // A place a controller points to is written with its escapes already: sent as it is, and not as
        // the place whose name has a "%" in it.
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        DeviceAsker asker(at(device.address()), quick(), inAHeader());
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1/Systems/a%20b/"_s)));
        QVERIFY(answerTo(asker, asking("DELETE"_ba, u"/redfish/v1/SessionService/Sessions/x%3Fy"_s)));
        QCOMPARE(device.asked.size(), 2);
        QCOMPARE(device.asked.at(0).path, "/redfish/v1/Systems/a%20b/"_ba);
        QCOMPARE(device.asked.at(1).path, "/redfish/v1/SessionService/Sessions/x%3Fy"_ba);
    }

    void aWayOfAskingThisProgramDoesNotUseIsRefusedBeforeAnythingGoes_data()
    {
        QTest::addColumn<QByteArray>("method");
        // (A PUT is one since wave 2: a Proxmox guest's settings are changed with it.)
        QTest::newRow("HEAD") << "HEAD"_ba;
        QTest::newRow("put in small letters") << "put"_ba;
        QTest::newRow("OPTIONS") << "OPTIONS"_ba;
        QTest::newRow("in small letters") << "delete"_ba;
        QTest::newRow("none") << QByteArray();
        QTest::newRow("a line of its own") << "GET /x HTTP/1.1\r\nX-A: b"_ba;
    }

    void aWayOfAskingThisProgramDoesNotUseIsRefusedBeforeAnythingGoes()
    {
        QFETCH(QByteArray, method);
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        DeviceAsker asker(at(device.address()), quick(), inAHeader());
        const auto reply = answerTo(asker, asking(method, u"/redfish/v1"_s), "the-pass"_ba);
        QCOMPARE(codeOf(reply), std::string("invalid"));
        // (Given a moment, whatever had gone would have arrived.)
        QTest::qWait(300);
        QCOMPARE(device.asked.size(), 0);
        QCOMPARE(device.lines, 0);
    }

    void theSessionGoesInItsOwnHeaderAndNoCookieGoesWithIt()
    {
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        DeviceAsker asker(at(device.address()), quick(), inAHeader());
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1/Systems"_s), "AbC+/9="_ba));
        DeviceAsker::Ask gone = asking("DELETE"_ba, u"/redfish/v1/SessionService/Sessions/1"_s);
        QVERIFY(answerTo(asker, gone, "AbC+/9="_ba));
        // Without a session, none.
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1"_s)));
        QCOMPARE(device.asked.size(), 3);
        for (const Asked& one : std::as_const(device.asked).first(2)) {
            QCOMPARE(one.headers.value("x-auth-token"), "AbC+/9="_ba);
            QVERIFY(!one.headers.contains("cookie"));
            QVERIFY(!one.headers.contains("authorization"));
        }
        QVERIFY(!device.asked.at(2).headers.contains("x-auth-token"));
        QVERIFY(!device.asked.at(2).headers.contains("cookie"));
    }

    void theSessionGoesInItsCookieAsBefore()
    {
        // A kvmd's and a JetKVM's: the cookie the family names, and no header of the controllers'.
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        DeviceAsker asker(at(device.address()), quick(), "authToken"_ba);
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/device"_s), "jet.1"_ba));
        QCOMPARE(device.asked.size(), 1);
        QCOMPARE(device.asked.at(0).headers.value("cookie"), "authToken=jet.1"_ba);
        QVERIFY(!device.asked.at(0).headers.contains("x-auth-token"));
    }

    void aWebPagesSessionGoesInItsCookiesAndTheHeaderBesideThem()
    {
        // A controller's own web page (AMI's): its cookies as a Cookie header says them, and its token in a header of
        // its own; handed over as two lines, each one that prints, or nothing goes.
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        DeviceAsker asker(at(device.address()), quick(),
                          DeviceAsker::Carried{DeviceAsker::Carried::In::CookiesAndHeader, "X-CSRFTOKEN"_ba});
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/kvm/token"_s), "QSESSIONID=ab12; other=cd\nt0k3n"_ba));
        QCOMPARE(device.asked.size(), 1);
        QCOMPARE(device.asked.at(0).headers.value("cookie"), "QSESSIONID=ab12; other=cd"_ba);
        QCOMPARE(device.asked.at(0).headers.value("x-csrftoken"), "t0k3n"_ba);
        const QList<QByteArray> none{"QSESSIONID=ab12"_ba, "QSESSIONID=ab12\n"_ba, "\nt0k3n"_ba,
                                     "QSESSIONID=ab12\nt0k\r3n"_ba, "QSESSIONID=a\tb\nt0k3n"_ba};
        for (const QByteArray& session : none) {
            const auto refused = answerTo(asker, asking("GET"_ba, u"/api/kvm/token"_s), session);
            QVERIFY(!refused);
            QCOMPARE(refused.error().code, std::string("invalid"));
        }
        QCOMPARE(device.asked.size(), 1);
    }

    void theHeadersAQuestionMaySendArrive()
    {
        StandIn device([](const Asked&) { return Answered{204, {}}; });
        DeviceAsker asker(at(device.address()), quick(), inAHeader());
        DeviceAsker::Ask light = asking("PATCH"_ba, u"/redfish/v1/Systems/Self"_s);
        light.body = R"({"IndicatorLED":"Off"})"_ba;
        light.bodyIs = "application/json"_ba;
        light.sent = {{"If-Match"_ba, R"(W/"1700000000")"_ba}, {"accept"_ba, "application/json"_ba}};
        QVERIFY(answerTo(asker, light, "the-pass"_ba));
        QCOMPARE(device.asked.size(), 1);
        QCOMPARE(device.asked.at(0).headers.value("if-match"), R"(W/"1700000000")"_ba);
        QCOMPARE(device.asked.at(0).headers.value("accept"), "application/json"_ba);
        QCOMPARE(device.asked.at(0).headers.value("x-auth-token"), "the-pass"_ba);
    }

    void noOtherHeaderGoesAndTheQuestionIsRefused_data()
    {
        QTest::addColumn<QByteArray>("name");
        QTest::addColumn<QByteArray>("value");
        // What would sign this program on, or have a secret leave in a header of the caller's.
        QTest::newRow("Authorization") << "Authorization"_ba << "Basic YWRtaW46c2VjcmV0"_ba;
        QTest::newRow("authorization") << "authorization"_ba << "Basic YWRtaW46c2VjcmV0"_ba;
        QTest::newRow("Proxy-Authorization") << "Proxy-Authorization"_ba << "Basic YWRtaW46c2VjcmV0"_ba;
        QTest::newRow("Cookie") << "Cookie"_ba << "QSESSIONID=abc"_ba;
        QTest::newRow("the session's own") << "X-Auth-Token"_ba << "another"_ba;
        // What says where it goes, or what it is.
        QTest::newRow("Host") << "Host"_ba << "elsewhere.example"_ba;
        QTest::newRow("Content-Type") << "Content-Type"_ba << "text/plain"_ba;
        QTest::newRow("Content-Length") << "Content-Length"_ba << "0"_ba;
        QTest::newRow("any other") << "X-Something"_ba << "1"_ba;
        QTest::newRow("no name") << QByteArray() << "1"_ba;
        // One of the list, whose value would end the line and begin another.
        QTest::newRow("a line of its own") << "If-Match"_ba << "*\r\nAuthorization: Basic YWRtaW46c2VjcmV0"_ba;
        QTest::newRow("a line feed") << "If-Match"_ba << "*\nX-A: b"_ba;
        QTest::newRow("a nought") << "Accept"_ba << QByteArray("a\0b", 3);
        QTest::newRow("what does not print") << "If-Match"_ba << "\"\x7f\""_ba;
    }

    void noOtherHeaderGoesAndTheQuestionIsRefused()
    {
        QFETCH(QByteArray, name);
        QFETCH(QByteArray, value);
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        DeviceAsker asker(at(device.address()), quick(), inAHeader());
        DeviceAsker::Ask question = asking("GET"_ba, u"/redfish/v1/Systems"_s);
        question.sent = {{"Accept"_ba, "application/json"_ba}, {name, value}};
        QCOMPARE(codeOf(answerTo(asker, question, "the-pass"_ba)), std::string("invalid"));
        QTest::qWait(300);
        QCOMPARE(device.asked.size(), 0);
        QCOMPARE(device.lines, 0);
    }

    void aHeaderWhoseCaseMattersComesBackAsSent()
    {
        // A controller's session, where to sign out of it, and the mark it puts on a state are all compared
        // as they were sent: in small letters each would be another.
        StandIn device([](const Asked&) {
            Answered in(201, R"({"Id":"AbC"})");
            in.more = {"X-Auth-Token:   AbC+/9xYz=  "_ba,
                       "Location: https://127.0.0.1/redfish/v1/SessionService/Sessions/AbC"_ba,
                       R"(ETag: W/"Mark-1")"_ba};
            return in;
        });
        DeviceAsker asker(at(device.address()), quick(), inAHeader());
        DeviceAsker::Ask login = asking("POST"_ba, u"/redfish/v1/SessionService/Sessions"_s);
        login.body = R"({"UserName":"admin","Password":"secret"})"_ba;
        login.bodyIs = "application/json"_ba;
        login.headersAsSent = {"X-Auth-Token"_ba, "Location"_ba, "ETag"_ba, "Not-There"_ba};
        login.headers = {"ETag"_ba};
        const auto reply = answerTo(asker, login);
        QVERIFY(reply);
        QCOMPARE(reply.value().status, 201);
        QCOMPARE(reply.value().headersAsSent.value("x-auth-token"), "AbC+/9xYz="_ba);
        QCOMPARE(reply.value().headersAsSent.value("location"),
                 "https://127.0.0.1/redfish/v1/SessionService/Sessions/AbC"_ba);
        QCOMPARE(reply.value().headersAsSent.value("etag"), R"(W/"Mark-1")"_ba);
        QVERIFY(reply.value().headersAsSent.value("not-there").isEmpty());
        // And those asked for as before: in small letters, as the kvmd's and the JetKVM's readers take them.
        QCOMPARE(reply.value().headers.value("etag"), R"(w/"mark-1")"_ba);
        QVERIFY(!reply.value().headers.contains("x-auth-token"));
    }

    // The words of an answer's status line come with it, as they came and cut to their bound: where a Proxmox says why
    // it refused (review c9b-2, H1), and nowhere else.
    void theWordsOfTheStatusLineComeWithTheAnswer()
    {
        QByteArray words = "Permission check failed (/vms/100, VM.Config.CDROM)";
        StandIn device([&words](const Asked&) {
            Answered no(403, R"({"data":null})");
            no.reason = words;
            return no;
        });
        DeviceAsker asker(at(device.address()), quick(), inAHeader());
        auto reply = answerTo(asker, asking("GET"_ba, u"/api2/json/nodes/pve1/qemu/100/config"_s));
        QVERIFY(reply);
        QCOMPARE(reply.value().status, 403);
        QCOMPARE(reply.value().reason, words);
        QCOMPARE(reply.value().body, R"({"data":null})"_ba);
        // As long as Qt reads them (its own bound, the same as this one: a longer status line is no answer to it, and
        // nothing of it is said).
        words = QByteArray(DeviceAsker::mostReasonBytes, 'x');
        reply = answerTo(asker, asking("GET"_ba, u"/api2/json/version"_s));
        QVERIFY(reply);
        QCOMPARE(reply.value().reason, words);
        words = QByteArray(DeviceAsker::mostReasonBytes + 1, 'x');
        QCOMPARE(codeOf(answerTo(asker, asking("GET"_ba, u"/api2/json/version"_s))), std::string("dropped"));
        words = "";
        reply = answerTo(asker, asking("GET"_ba, u"/api2/json/version"_s));
        QVERIFY(reply);
        QVERIFY(reply.value().reason.isEmpty());
    }

    void aQuestionThatIsNeverAnsweredMayHaveBeenDone_data()
    {
        QTest::addColumn<QByteArray>("method");
        QTest::addColumn<QByteArray>("body");
        QTest::newRow("DELETE") << "DELETE"_ba << QByteArray();
        QTest::newRow("PATCH") << "PATCH"_ba << R"({"IndicatorLED":"Lit"})"_ba;
        // (Qt does not say when this one went: it is not given up on as one that was never let in.)
        QTest::newRow("PATCH with nothing to send") << "PATCH"_ba << QByteArray();
        QTest::newRow("POST") << "POST"_ba << R"({"ResetType":"On"})"_ba;
        QTest::newRow("PUT") << "PUT"_ba << "ide2=none%2Cmedia%3Dcdrom"_ba;
    }

    void aQuestionThatIsNeverAnsweredMayHaveBeenDone()
    {
        QFETCH(QByteArray, method);
        QFETCH(QByteArray, body);
        StandIn device([](const Asked&) { return silence(); });
        // To be let in it has a short while, and to answer as long as a question is given: told apart.
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{300, 1500, 300}, inAHeader());
        DeviceAsker::Ask question = asking(method, u"/redfish/v1/SessionService/Sessions/3"_s);
        question.body = body;
        question.bodyIs = "application/json"_ba;
        const auto reply = answerTo(asker, question, "the-pass"_ba);
        QCOMPARE(codeOf(reply), std::string("timeout"));
        QCOMPARE(device.asked.size(), 1);
        QCOMPARE(device.asked.at(0).method, method);
    }

    void whatQtAsksAgainByItselfWhenTheLineFalls_data()
    {
        QTest::addColumn<QByteArray>("method");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<bool>("kept");
        QTest::addColumn<bool>("overTls");
        QTest::addColumn<int>("times");
        // The device takes the question and hangs up without a word, on a new line or on one kept from a
        // question before (a controller closes one that sat unused). Qt asks a GET again by itself, and
        // nothing else (tried): a DELETE, a POST and a PATCH (which goes as a way of Qt's own) go once, exactly. A
        // power button is not pressed twice, nor a light switched. A PUT is asked again, as a GET is (HTTP
        // holds it to be idempotent, and Qt takes it so: seen): only what a second one cannot do twice goes as a PUT
        // (a Proxmox guest's settings, by the digest of what was read for the change: proxmox_media.cpp).
        // (The same over HTTPS: a power button of a server's controller goes over it.)
        // How often Qt asks again is Qt's, by when it hears of the hang-up: at least once, and no more than its
        // channel's attempts (qtTriesAgainAtMost): `times` is the least, and exact where it is 1.
        for (const bool overTls : {false, true}) {
            for (const bool kept : {false, true}) {
                const QByteArray line =
                    QByteArray(kept ? "on a kept line" : "on a new line") + (overTls ? " over TLS" : "");
                QTest::addRow("GET %s", line.constData()) << "GET"_ba << QByteArray() << kept << overTls << 2;
                QTest::addRow("DELETE %s", line.constData()) << "DELETE"_ba << QByteArray() << kept << overTls << 1;
                QTest::addRow("POST %s", line.constData())
                    << "POST"_ba << R"({"ResetType":"On"})"_ba << kept << overTls << 1;
                QTest::addRow("PATCH %s", line.constData())
                    << "PATCH"_ba << R"({"IndicatorLED":"Lit"})"_ba << kept << overTls << 1;
                QTest::addRow("PUT %s", line.constData())
                    << "PUT"_ba << "ide2=none%2Cmedia%3Dcdrom"_ba << kept << overTls << 2;
            }
        }
    }

    void whatQtAsksAgainByItselfWhenTheLineFalls()
    {
        QFETCH(QByteArray, method);
        QFETCH(QByteArray, body);
        QFETCH(bool, kept);
        QFETCH(bool, overTls);
        QFETCH(int, times);
        const auto answer = [](const Asked& asked) {
            if (asked.path == "/redfish/v1") {
                return Answered{200, "{}"};
            }
            Answered gone;
            gone.hangUp = true;
            return gone;
        };
        const auto device =
            overTls ? std::make_unique<StandIn>(answer, tls("first")) : std::make_unique<StandIn>(answer);
        device->keepsLines = kept;
        DeviceAsker::Where where = at(device->address());
        if (overTls) {
            where.knownByCertificate = true;
            where.certificate = StandIn::certificateIn(tls("first").certificateFile).digest(QCryptographicHash::Sha256);
        }
        // (Room for the lines to be let in, and for the quiet while Qt makes its second one: what is looked at is
        // what is asked and what it is called, not how soon. Over TLS on the slow cores beside a build, a GET's two
        // lines took longer than 4 s to be let in, and longer than 7 s in all: "unreachable" and "timeout".)
        DeviceAsker asker(where, DeviceAsker::Times{20000, 20000, 20000}, inAHeader());
        if (kept) {
            QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1"_s), {}, 90000));
        }
        DeviceAsker::Ask question = asking(method, u"/redfish/v1/Systems/Self"_s);
        question.body = body;
        question.bodyIs = "application/json"_ba;
        QCOMPARE(codeOf(answerTo(asker, question, "the-pass"_ba, 90000)), std::string("dropped"));
        QTest::qWait(300);
        // Qt's channel tries again at most three times: qtbase's qhttpnetworkconnectionchannel.cpp sets
        // reconnectAttempts to reconnectAttemptsDefault, 3 (a _q_error can come three times, by the timing), in its
        // constructor and again in allDone(), and handleUnexpectedEOF() fails at once where none is left or where the
        // request is not idempotent (methodIsIdempotent()), and asks again otherwise. (The header's comment says
        // "maximum 2 reconnection attempts": not what the .cpp does.) Seen: a GET on a kept line asked three times in
        // gate int030c, twice elsewhere.
        constexpr int qtTriesAgainAtMost = 3;
        const int asked = device->count("/redfish/v1/Systems/Self");
        if (times == 1) {
            QCOMPARE(asked, 1);
        } else {
            QVERIFY2(asked >= times && asked <= 1 + qtTriesAgainAtMost, QByteArray::number(asked).constData());
        }
    }

    // Known by its certificate: a line that was made for a question which went on another one comes up with nobody
    // looking. What stands there shows another certificate, and the line falls by itself, since nobody passes over what
    // Windows objects to in it: of two questions that are out together later, none goes there.
    void aLineThatComesUpWithNoQuestionWaitingFallsWhereTheDeviceIsKnownByItsCertificate()
    {
        const auto hold = std::make_shared<std::atomic<bool>>(false);
        const auto answers = [hold](const Asked&) {
            Answered answer{200, "{}"};
            answer.held = hold;
            return answer;
        };
        StandIn device(answers, tls("first"));
        StandIn other(answers, tls("second"));
        QVERIFY(device.isListening() && other.isListening());
        device.keepsLines = true;
        other.keepsLines = true;
        SlowWay way;
        way.to = device.serverPort();
        DeviceAsker::Where where = at(way.address());
        where.knownByCertificate = true;
        where.certificate = StandIn::certificateIn(tls("first").certificateFile).digest(QCryptographicHash::Sha256);
        QList<std::string> said; // (there for longer than who writes it)
        DeviceAsker asker(where, DeviceAsker::Times{20000, 20000, 20000}, inAHeader());
        const auto asks = [&asker, &said] {
            asker.send(asking("GET"_ba, u"/redfish/v1/Systems/Self"_s), "the-session"_ba,
                       [&said](const base::Result<DeviceAsker::Reply>& reply) { said.append(codeOf(reply)); });
        };
        hold->store(true);
        asks();
        QTRY_COMPARE(device.asked.size(), 1);
        way.holds = true;
        asks();
        QTRY_COMPARE(way.waiting(), 1);
        hold->store(false);
        QTRY_COMPARE(said.size(), 2);
        QCOMPARE(device.asked.size(), 2);
        QCOMPARE(device.asked.at(1).line, device.asked.at(0).line);
        // (Should Qt stop keeping the line, nothing is tried here any more, and this says so.)
        way.to = other.serverPort();
        QCOMPARE(way.letThrough(), 1);
        way.to = device.serverPort();
        QTRY_COMPARE(way.callers(), 1);
        hold->store(true);
        asks();
        asks();
        QTRY_VERIFY(device.asked.size() == 4 || !other.asked.isEmpty() || said.size() > 2);
        hold->store(false);
        QTRY_COMPARE(said.size(), 4);
        QCOMPARE(other.asked.size(), 0);
        QCOMPARE(device.asked.size(), 4);
        for (const std::string& one : std::as_const(said)) {
            QCOMPARE(one, std::string("ok"));
        }
    }

    void aQuestionThatGoesOnlyOnItsLineIsStoppedWhereANewOneIsMadeForIt_data()
    {
        QTest::addColumn<bool>("silently");
        QTest::newRow("the line closed without a word") << true;
        QTest::newRow("the line said to be closed") << false;
    }

    void aQuestionThatGoesOnlyOnItsLineIsStoppedWhereANewOneIsMadeForIt()
    {
        // (Outside review of 0.2.0, area 5, MEDIUM 5.4.) Over TLS a question that goes only on the line the one before
        // it was answered on (Ask::onItsLine, a sign-in's password) is stopped as the two agree how to speak on a line
        // Qt made anew for it, before a byte of it goes; on the line kept, it goes. An answer that says its line ends
        // with it says so (Reply::lineEnds), one that keeps it does not.
        QFETCH(bool, silently);
        const auto answer = [](const Asked& asked) { return Answered{asked.method == "POST" ? 201 : 200, "{}"}; };
        StandIn device(answer, tls("first"));
        DeviceAsker::Where where = at(device.address());
        where.knownByCertificate = true;
        where.certificate = StandIn::certificateIn(tls("first").certificateFile).digest(QCryptographicHash::Sha256);
        DeviceAsker::Times times{20000, 20000, 20000}; // (TLS handshakes on a busy PC)
        DeviceAsker::Ask post = asking("POST"_ba, u"/redfish/v1/SessionService/Sessions"_s);
        post.body = "{\"Password\": \"the-password\"}"; // (a plain literal: a raw one hides the class from AutoMoc)
        post.bodyIs = "application/json"_ba;
        post.doesSomething = true;
        post.onItsLine = true;
        {
            // Kept: it goes on the line the root was read on.
            device.keepsLines = true;
            DeviceAsker asker(where, times, inAHeader());
            asker.keepToOneConnection(); // (an asker not held to one refuses it: the seventh re-check, 1.3, below)
            const auto root = answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s), {}, 90000);
            QVERIFY(root);
            QVERIFY(!root.value().lineEnds);
            QVERIFY(answerTo(asker, post, {}, 90000));
            QCOMPARE(device.lines, 1);
            QCOMPARE(device.count("/redfish/v1/SessionService"), 1);
        }
        device.keepsLines = false;
        device.closesSilently = silently;
        DeviceAsker asker(where, times, inAHeader());
        asker.keepToOneConnection();
        const auto root = answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s), {}, 90000);
        QVERIFY(root);
        QCOMPARE(root.value().lineEnds, !silently);
        const int before = device.lines;
        QElapsedTimer watch;
        watch.start();
        const auto sent = answerTo(asker, post, {}, 90000);
        const LostWithItsLine::Line line{.tls = true, .tookMs = watch.elapsed(), .itsTimeMs = times.quietMs};
        // (Once above, where the line was kept.)
        const int heard = device.count("/redfish/v1/SessionService") - 1;
        if (silently && !sent && m_lost.beginsAnew("dropped", sent.error(), heard, line)) {
            aQuestionThatGoesOnlyOnItsLineIsStoppedWhereANewOneIsMadeForIt();
            return;
        }
        QCOMPARE(codeOf(sent), std::string(DeviceAsker::lineMadeAnewCode));
        QTest::qWait(300);
        QVERIFY(device.lines <= before + 1); // (a new line made for it, and nothing came on it)
        QCOMPARE(device.count("/redfish/v1/SessionService"), 1);
        for (const Asked& one : std::as_const(device.asked)) {
            QVERIFY(!one.body.contains("the-password") || one.line == 1);
        }
    }

    void inTheClearAQuestionThatGoesOnlyOnItsLineGoesOnTheLineKeptOrNowhere_data()
    {
        QTest::addColumn<int>("how"); // the line after the root's answer: 0 kept, 1 ended without a word, 2 said to end
        QTest::newRow("kept") << 0;
        QTest::newRow("ended after the answer without a word of it") << 1;
        QTest::newRow("said to end with the answer") << 2;
    }

    void inTheClearAQuestionThatGoesOnlyOnItsLineGoesOnTheLineKeptOrNowhere()
    {
        // Over plain HTTP nothing of Qt's tells which connection a question goes on, and Qt's line made a new one for a
        // sign-in's password where the controller had ended the line after its root, or where Qt had closed it itself
        // (outside review of 0.2.0, area 5, MEDIUM 5.4, over plain HTTP: 3 runs of 10 on the build box, and forced so).
        // An asker of one connection asks every question in the clear on a line of this program's own, kept from one
        // answer to the next (DeviceAsker::keepToOneConnection): a question that goes only on its line goes on the line
        // the one before was answered on, or nowhere, and no other line is ever made for it.
        QFETCH(int, how);
        const auto answer = [](const Asked& asked) { return Answered{asked.method == "POST" ? 201 : 200, "{}"}; };
        StandIn device(answer);
        device.keepsLines = how != 2;
        device.closesSilently = how == 1;
        DeviceAsker::Ask post = asking("POST"_ba, u"/redfish/v1/SessionService/Sessions"_s);
        post.body = "{\"Password\": \"the-password\"}"; // (a plain literal: a raw one hides the class from AutoMoc)
        post.bodyIs = "application/json"_ba;
        post.doesSomething = true;
        post.onItsLine = true;
        {
            // The first question of an asker that goes only on its line has none: nothing goes, and no line is made.
            DeviceAsker first(at(device.address()), quick(), inAHeader());
            first.keepToOneConnection();
            QCOMPARE(codeOf(answerTo(first, post)), std::string(DeviceAsker::lineMadeAnewCode));
            QCOMPARE(device.lines, 0);
        }
        DeviceAsker asker(at(device.address()), quick(), inAHeader());
        asker.keepToOneConnection();
        const auto root = answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s));
        QVERIFY(root);
        QCOMPARE(root.value().lineEnds, how == 2);
        const auto sent = answerTo(asker, post);
        QTest::qWait(200); // (for a line that would be made for it, which would come by now)
        QStringList heard;
        for (const Asked& one : std::as_const(device.asked)) {
            heard.append(u"%1 %2 on line %3"_s.arg(QString::fromLatin1(one.method), QString::fromLatin1(one.path))
                             .arg(one.line));
        }
        const QString said =
            heard.join(u"; "_s) + u"; the password's question: "_s + QString::fromStdString(codeOf(sent));
        QVERIFY2(device.lines == 1, qPrintable(u"another line was made: "_s + said));
        QVERIFY2(std::ranges::all_of(device.asked, [](const Asked& one) { return one.line == 1; }), qPrintable(said));
        if (how == 0) {
            QVERIFY2(sent, qPrintable(said));
            QCOMPARE(device.count("/redfish/v1/SessionService"), 1);
            QCOMPARE(device.asked.constLast().body, post.body);
            QCOMPARE(device.asked.constLast().headers.value("content-type"), "application/json"_ba);
        } else if (how == 2) {
            // (No line kept: nothing went.)
            QCOMPARE(codeOf(sent), std::string(DeviceAsker::lineMadeAnewCode));
            QCOMPARE(device.count("/redfish/v1/SessionService"), 0);
        } else {
            // Ended without a word: found so before it went (nothing went), or as it went, on that line alone.
            QVERIFY2(!sent, qPrintable(said));
        }
    }

    void inTheClearAQuestionThatAnswersTheOneBeforeFollowsItToItsAddress_data()
    {
        QTest::addColumn<int>("how"); // 0 right behind the answer; 1 not said to answer it; 2 one asked between
        QTest::newRow("right behind the answer") << 0;
        QTest::newRow("not said to answer it") << 1;
        QTest::newRow("another asked between, and refused") << 2;
    }

    void inTheClearAQuestionThatAnswersTheOneBeforeFollowsItToItsAddress()
    {
        // An answer whose line is said to end with it, and right behind it a question that goes only on its line and
        // says it answers that one (Ask::anewToItsPeer: an Intel AMT engine's 401 and the sign-in that answers it, as a
        // real engine closed its line after every 401, step 6): it goes once on a line made anew to the address that
        // line reached. Not said so, or with another question asked between the two (one refused before it went
        // anywhere, which goes only on its line too, and disarms nothing), it goes nowhere (lineMadeAnew), as ever.
        QFETCH(int, how);
        const auto answer = [](const Asked& asked) { return Answered{asked.method == "POST" ? 201 : 200, "{}"}; };
        StandIn device(answer);
        device.keepsLines = false;
        DeviceAsker::Ask post = asking("POST"_ba, u"/redfish/v1/SessionService/Sessions"_s);
        post.body = "{\"Password\": \"the-password\"}"; // (a plain literal: a raw one hides the class from AutoMoc)
        post.bodyIs = "application/json"_ba;
        post.doesSomething = true;
        post.onItsLine = true;
        post.anewToItsPeer = how != 1;
        DeviceAsker asker(at(device.address()), quick(), inAHeader());
        asker.keepToOneConnection();
        const auto root = answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s));
        QVERIFY(root);
        QVERIFY(root.value().lineEnds);
        if (how == 2) {
            DeviceAsker::Ask between = post;
            between.method = "BREW"_ba; // (no way of asking: refused before it goes anywhere)
            QCOMPARE(codeOf(answerTo(asker, between)), std::string("invalid"));
        }
        const auto sent = answerTo(asker, post);
        QTest::qWait(200); // (for a line that would be made for it, which would come by now)
        if (how == 0) {
            QVERIFY2(sent, codeOf(sent).c_str());
            QCOMPARE(sent.value().status, 201);
            QCOMPARE(device.lines, 2);
            QCOMPARE(device.count("/redfish/v1/SessionService"), 1);
            QCOMPARE(device.asked.constLast().line, 2);
            QCOMPARE(device.asked.constLast().body, post.body);
            return;
        }
        QCOMPARE(codeOf(sent), std::string(DeviceAsker::lineMadeAnewCode));
        QCOMPARE(device.lines, 1);
        QCOMPARE(device.count("/redfish/v1/SessionService"), 0);
    }

    void aQuestionWhoseLineEndedBeforeItsTurnGoesOnALineMadeForItOrNowhere_data()
    {
        QTest::addColumn<QByteArray>("method");
        QTest::addColumn<bool>("onlyOnIt");
        QTest::newRow("a look") << "GET"_ba << false;
        QTest::newRow("an action") << "POST"_ba << false;
        QTest::newRow("a look that goes only on that line") << "GET"_ba << true;
        QTest::newRow("a password, which goes only on that line") << "POST"_ba << true;
    }

    void aQuestionWhoseLineEndedBeforeItsTurnGoesOnALineMadeForItOrNowhere()
    {
        // A question on a line handed on (OwnLineReply::Handed) asks a turn of the loop later. Where the line ended
        // before that turn, nothing of it went: one that goes only on that line goes nowhere (lineMadeAnew), and any
        // other, whatever it asks, on a line made for it, which is not in yet at that turn: it is not said to be the
        // line that ended (a GET ended "line made anew" on a line that had not failed; a POST, a KVM's key among them,
        // was never asked on another, as Qt asks one whose kept line had ended).
        QFETCH(QByteArray, method);
        QFETCH(bool, onlyOnIt);
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        device.keepsLines = true;
        const QUrl there(device.address());
        DeviceLine::Limits limits;
        limits.letInWithinMs = 5000;
        limits.lateAfterMs = 5000; // (as long as its answer may be silent, as the asker has it)
        const auto question = [&](const QByteArray& path) {
            const QByteArray& way = path == "/first" ? "GET"_ba : method;
            const QByteArray rest = way == "POST" ? "Content-Length: 2\r\n\r\n{}"_ba : "\r\n"_ba;
            OwnLineReply::Asked asked{there, there, way + ' ' + path + " HTTP/1.1\r\nHost: localhost\r\n" + rest,
                                      limits};
            asked.method = way;
            asked.keeps = true;
            asked.quietMs = 5000;
            asked.againOnce = way == "GET" && (path == "/first" || !onlyOnIt);
            asked.onlyOnThisLine = path != "/first" && onlyOnIt;
            return asked;
        };
        OwnLineReply first(question("/first"), nullptr);
        QSignalSpy firstOver(&first, &QNetworkReply::finished);
        QVERIFY(firstOver.wait(20'000));
        QCOMPARE(first.error(), QNetworkReply::NoError);
        std::unique_ptr<DeviceLine> line = first.takeLine();
        QVERIFY(line != nullptr);
        DeviceLine* const handed = line.get();
        const quint64 number = first.lineNumber();
        OwnLineReply second(question("/second"), OwnLineReply::Handed{std::move(line), number}, nullptr);
        QSignalSpy secondOver(&second, &QNetworkReply::finished);
        // (The line handed on has ended, and its word of it comes before this reply's turn.)
        emit handed->ended(DeviceLine::End::Fell);
        QVERIFY(!secondOver.isEmpty() || secondOver.wait(20'000)); // (one that goes nowhere is over by that word)
        if (onlyOnIt) {
            QCOMPARE(second.error(), QNetworkReply::RemoteHostClosedError);
            QCOMPARE(second.property("gaveUp").toByteArray(), "lineMadeAnew"_ba);
            QTest::qWait(100); // (for a line that would be made for it, which would come by now)
            QCOMPARE(device.lines, 1);
            QCOMPARE(device.asked.size(), 1);
            return;
        }
        QVERIFY2(second.error() == QNetworkReply::NoError && second.property("gaveUp").toByteArray().isEmpty(),
                 qPrintable(second.errorString()));
        QCOMPARE(second.readAll(), "{}"_ba);
        QCOMPARE(second.lineNumber(), number + 1); // (one line made for it, at that word, and none at its turn)
        QCOMPARE(device.lines, 2);
        QCOMPARE(device.asked.size(), 2);
        QCOMPARE(device.asked.at(1).path, "/second"_ba);
        QCOMPARE(device.asked.at(1).method, method);
        QCOMPARE(device.asked.at(1).line, 2);
    }

    void aQuestionThatMayFollowItsAnswerGoesOnceToWhereThatCameFrom()
    {
        // A question that goes only on the line handed on, and may go once on a line made anew to where the answer
        // before it came from (OwnLineReply::Asked::at, held to it: DeviceAsker::Ask::anewToItsPeer): where that
        // line ended before its turn, it goes on a new line held to that address, never to its address's host
        // (127.0.0.2 here, where nobody is). The answer before it says where it came from (OwnLineReply::answeredFrom,
        // the address its line reached: DeviceLine::reached).
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        device.keepsLines = true;
        const QUrl there(device.address());
        QUrl elsewhere = there;
        elsewhere.setHost(u"127.0.0.2"_s);
        DeviceLine::Limits limits;
        limits.letInWithinMs = 5000;
        limits.lateAfterMs = 5000; // (as above)
        OwnLineReply::Asked asked{there, there, "GET /first HTTP/1.1\r\nHost: localhost\r\n\r\n"_ba, limits};
        asked.keeps = true;
        asked.quietMs = 5000;
        OwnLineReply first(asked, nullptr);
        QSignalSpy firstOver(&first, &QNetworkReply::finished);
        QVERIFY(firstOver.wait(20'000));
        QCOMPARE(first.error(), QNetworkReply::NoError);
        QCOMPARE(first.answeredFrom(), QHostAddress(QHostAddress::LocalHost));
        std::unique_ptr<DeviceLine> line = first.takeLine();
        QVERIFY(line != nullptr);
        QCOMPARE(line->reached(), QHostAddress(QHostAddress::LocalHost));
        DeviceLine* const handed = line.get();
        OwnLineReply::Asked following{
            there, elsewhere, "POST /second HTTP/1.1\r\nHost: localhost\r\nContent-Length: 2\r\n\r\n{}"_ba, limits};
        following.method = "POST"_ba;
        following.keeps = true;
        following.quietMs = 5000;
        following.onlyOnThisLine = true;
        following.at = first.answeredFrom();
        OwnLineReply second(following, OwnLineReply::Handed{std::move(line), first.lineNumber()}, nullptr);
        QSignalSpy secondOver(&second, &QNetworkReply::finished);
        emit handed->ended(DeviceLine::End::Fell); // (before its turn)
        QVERIFY(!secondOver.isEmpty() || secondOver.wait(20'000));
        QVERIFY2(second.error() == QNetworkReply::NoError && second.property("gaveUp").toByteArray().isEmpty(),
                 qPrintable(second.errorString()));
        QCOMPARE(second.readAll(), "{}"_ba);
        QCOMPARE(second.answeredFrom(), QHostAddress(QHostAddress::LocalHost));
        QCOMPARE(device.lines, 2);
        QCOMPARE(device.asked.size(), 2);
        QCOMPARE(device.asked.at(1).path, "/second"_ba);
        QCOMPARE(device.asked.at(1).line, 2);
    }

    void aLineNobodyAskedToKeepIsNotHandedOn()
    {
        // (The stream's own line, whose question ends it: Asked::keeps.) Its answer whole, and the line standing: it is
        // not handed on, and goes with the reply.
        SpeaksUnasked device([](const SpeaksUnasked::Heard&) { return wholeAnswer(200, "{}"_ba); });
        const QUrl there(device.address());
        for (const bool keeps : {true, false}) {
            OwnLineReply::Asked asked{there, there, "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n"_ba, {}};
            asked.limits.letInWithinMs = 20'000;
            asked.limits.lateAfterMs = 20'000; // (as the asker has it: a PC that stands still ends no line of its)
            asked.keeps = keeps;
            OwnLineReply reply(asked, nullptr);
            const QSignalSpy over(&reply, &QNetworkReply::finished);
            QVERIFY(qkvm::core::testing::turnUntil([&over] { return !over.isEmpty(); }, 20'000));
            QCOMPARE(reply.error(), QNetworkReply::NoError);
            QCOMPARE(reply.takeLine() != nullptr, keeps);
        }
    }

    void anUnfitQuestionLeavesTheKeptLineAsItIs_data()
    {
        QTest::addColumn<bool>("fromInside"); // asked as the answer before it comes
        QTest::newRow("between two answers") << false;
        QTest::newRow("as an answer comes") << true;
    }

    void anUnfitQuestionLeavesTheKeptLineAsItIs()
    {
        // A question that is not fit to go on the one connection of its asker (a body read as it goes, which no such
        // question has) is refused before anything is done with the line kept, which it took and let go of, from inside
        // what that line says where it was asked as an answer came: the next question goes on that line.
        QFETCH(bool, fromInside);
        SpeaksUnasked device([](const SpeaksUnasked::Heard&) { return wholeAnswer(200, "{}"_ba); });
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20'000, 20'000, 20'000}, inAHeader());
        asker.keepToOneConnection();
        QBuffer body;
        body.setData("{}"_ba);
        QVERIFY(body.open(QIODevice::ReadOnly));
        DeviceAsker::Ask unfit = asking("POST"_ba, u"/unfit"_s);
        unfit.streamed = &body;
        QList<std::string> answered;
        const auto askUnfit = [&] {
            asker.send(unfit, {},
                       [&](const base::Result<DeviceAsker::Reply>& reply) { answered.append(codeOf(reply)); });
        };
        asker.send(asking("GET"_ba, u"/first"_s), {}, [&](const base::Result<DeviceAsker::Reply>& reply) {
            answered.append(codeOf(reply));
            if (fromInside) {
                askUnfit();
            }
        });
        QVERIFY(qkvm::core::testing::turnUntil([&] { return !answered.isEmpty(); }, 20'000));
        if (!fromInside) {
            askUnfit();
        }
        QVERIFY(qkvm::core::testing::turnUntil([&] { return answered.size() == 2; }, 20'000));
        QCOMPARE(answered, (QList<std::string>{"ok", "invalid"}));
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/second"_s)));
        const QString said = saidOf(device.heard());
        QVERIFY2(device.heard().size() == 2 && device.heard().constLast().line == 1, qPrintable(said));
        QCOMPARE(device.lines(), 1);
    }

    void anAnswerCutByTheLinesEndIsNeverTakenForWhole_data()
    {
        QTest::addColumn<bool>("saysItsLength");
        QTest::newRow("up to the line's end") << false;
        QTest::newRow("of the length it says") << true;
    }

    void anAnswerCutByTheLinesEndIsNeverTakenForWhole()
    {
        // An answer of more than its line holds here, and the line's end right behind it, while this thread is busy:
        // what has no room on the line's thread as the line ends goes with it (own_line_reply.h). It is told as a line
        // that fell then, and never taken for whole though cut, where it says no length too (a body up to the line's
        // end ended well wherever the end came).
        QFETCH(bool, saysItsLength);
        const QByteArray body(qsizetype{160} * 1024, 'x');
        const QByteArray head = saysItsLength ? "HTTP/1.1 200 X\r\nContent-Length: 163840\r\n\r\n"_ba
                                              : "HTTP/1.1 200 X\r\nConnection: close\r\n\r\n"_ba;
        SpeaksUnasked device([&](const SpeaksUnasked::Heard&) { return head + body; }, {}, true);
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20'000, 20'000, 20'000}, inAHeader());
        asker.keepToOneConnection();
        DeviceAsker::Ask question = asking("GET"_ba, u"/all"_s);
        question.largest = qsizetype{512} * 1024;
        bool held = false;
        question.handed = [&](QNetworkReply* reply) {
            // (This thread held once the question went, until the device has answered and ended the line.)
            connect(reply, &QNetworkReply::requestSent, reply, [&] {
                held = device.waitsUntil(1, 1);
                QThread::msleep(300);
            });
        };
        const base::Result<DeviceAsker::Reply> answer = answerTo(asker, question);
        QVERIFY2(held, "the device never answered: it hung");
        const QString said = u"%1, %2 of %3 bytes"_s.arg(QString::fromStdString(codeOf(answer)),
                                                         QString::number(answer ? answer.value().body.size() : 0),
                                                         QString::number(body.size()));
        qInfo().noquote() << said;
        QVERIFY2(answer ? answer.value().body == body : codeOf(answer) == "dropped", qPrintable(said));
    }

    void whatComesOnALineBeforeItsQuestionIsNeverItsAnswer_data()
    {
        QTest::addColumn<Unasked>("when");
        QTest::addColumn<QByteArray>("unasked");
        QTest::addColumn<bool>("queued");        // both asked at once, the second waiting its turn
        QTest::addColumn<bool>("onlyOnItsLine"); // (else it may go on any)
        QTest::addColumn<QByteArray>("method");
        QTest::addColumn<bool>("byATime"); // (Ask::outBy, long after)
        const QByteArray whole = wholeAnswer(201, R"({"unasked":true})"_ba);
        const QList<std::pair<const char*, QByteArray>> all = {
            {"a whole answer", whole}, {"half of one", whole.first(whole.size() / 2)}, {"one byte", "H"_ba}};
        const QList<std::pair<const char*, Unasked>> moments = {
            {"behind the answer", Unasked::BehindTheAnswer},
            {"behind a piece", Unasked::BehindAPiece},
            {"once it is heard", Unasked::OnceItIsHeard},
            {"once it is asked", Unasked::OnceItIsAsked},
            {"while the line waits", Unasked::WhileTheLineWaits},
            {"before it is handed on", Unasked::BeforeItIsHandedOn},
            {"as it is said", Unasked::AsItIsSaid},
        };
        for (const auto& [moment, when] : moments) {
            for (const auto& [what, bytes] : all) {
                QTest::addRow("a password, %s, %s", moment, what)
                    << when << bytes << false << true << "POST"_ba << false;
            }
            QTest::addRow("an action, %s", moment) << when << whole << false << false << "POST"_ba << false;
            QTest::addRow("a look, %s", moment) << when << whole << false << false << "GET"_ba << false;
            if (when == Unasked::BeforeItIsHandedOn || when == Unasked::AsItIsSaid) {
                QTest::addRow("keys by a time, %s", moment) << when << whole << false << false << "POST"_ba << true;
            }
            // (In the queue the second is begun as the first is over, before whoever asked hears it: these moments are
            // not there.)
            if (when != Unasked::OnceItIsHeard && when != Unasked::WhileTheLineWaits) {
                QTest::addRow("a password in the queue, %s", moment)
                    << when << whole << true << true << "POST"_ba << false;
                QTest::addRow("an action in the queue, %s", moment)
                    << when << whole << true << false << "POST"_ba << false;
            }
        }
    }

    void whatComesOnALineBeforeItsQuestionIsNeverItsAnswer()
    {
        // A controller that says something on a line it keeps before the question it is to carry goes: a whole answer,
        // half of one, or one byte of it. It is no answer to that question, which has not gone; it was told as one
        // (a sign-in "accepted", an action "done", with nothing of it said). A line that carried anything unasked
        // carries no question: one that goes only on it (Ask::onItsLine, a password) goes nowhere (lineMadeAnew), and
        // any other goes on a line made for it, and once, one that goes by a time (keys) by the same time. Each moment
        // is made, not waited for: what is said is there (Windows has it) before the question, and where it is to be
        // there after the question was said here and before its line's thread has it, that thread is held meanwhile.
        QFETCH(Unasked, when);
        QFETCH(QByteArray, unasked);
        QFETCH(bool, queued);
        QFETCH(bool, onlyOnItsLine);
        QFETCH(QByteArray, method);
        QFETCH(bool, byATime);
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this asker's alone)
        SpeaksUnasked device([when, unasked](const SpeaksUnasked::Heard& question) {
            if (question.path != "/redfish/v1/") {
                return wholeAnswer(200, R"({"asked":true})"_ba);
            }
            if (when == Unasked::BehindAPiece) {
                // (64 KB in all, head and body: the piece a line is read in.)
                const QByteArray room(qsizetype{64} * 1024, ' ');
                const qsizetype head = wholeAnswer(200, room).size() - room.size();
                return wholeAnswer(200, room.first(room.size() - head)) + unasked;
            }
            return wholeAnswer(200, "{}"_ba) + (when == Unasked::BehindTheAnswer ? unasked : QByteArray());
        });
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20'000, 20'000, 20'000}, inAHeader());
        asker.keepToOneConnection();
        DeviceAsker::Ask root = asking("GET"_ba, u"/redfish/v1/"_s);
        root.largest = qsizetype{256} * 1024;
        DeviceAsker::Ask second = asking(method, u"/second"_s);
        if (method == "POST") {
            second.body =
                "{\"Password\": \"the-password\"}"; // (a plain literal: a raw one hides the class from AutoMoc)
            second.bodyIs = "application/json"_ba;
            second.doesSomething = true;
        }
        second.onItsLine = onlyOnItsLine;
        if (byATime) {
            second.outBy = QDeadlineTimer(60'000, Qt::PreciseTimer);
        }
        const auto aside = std::make_shared<Aside>();
        const auto asideAgain = std::make_shared<Aside>();
        const auto noMore = qScopeGuard([aside, asideAgain] {
            qkvm::core::lines::beforeALook({});
            aside->on.release(100);
            asideAgain->on.release(100);
        });
        bool held = true;
        if (when == Unasked::BehindAPiece) {
            // (This thread held once the root went, until the device has answered it: what it said comes here at once.)
            root.handed = [&held, &device](QNetworkReply* reply) {
                connect(reply, &QNetworkReply::requestSent, reply,
                        [&held, &device] { held = device.waitsUntil(1, 1); });
            };
        } else if (when == Unasked::BeforeItIsHandedOn || when == Unasked::AsItIsSaid) {
            // (Said here, and its line's thread held: what the device says meanwhile is there before that thread has
            // the question, and that thread goes on. Held twice where it is to hand the question over before it reads:
            // the calls posted to it while it is held are run together at its next turn, the second hold, then the
            // handing over, and what comes is read only after those.)
            second.handed = [&device, aside, asideAgain, when, unasked, &held](QNetworkReply* reply) {
                const auto saidHere = [&device, aside, asideAgain, when, unasked, &held] {
                    aside->on.release();
                    if (when == Unasked::BeforeItIsHandedOn) {
                        held = held && asideAgain->there.tryAcquire(1, 60'000);
                        device.say(unasked);
                        asideAgain->on.release();
                    }
                };
                // (Once: asked again on a line of its own, it is said again.)
                connect(reply, &QNetworkReply::requestSent, reply, saidHere, Qt::SingleShotConnection);
            };
        }
        QList<base::Result<DeviceAsker::Reply>> roots;
        QList<base::Result<DeviceAsker::Reply>> seconds;
        const auto askSecond = [&] {
            asker.send(second, {}, [&](base::Result<DeviceAsker::Reply> reply) { seconds.append(std::move(reply)); });
        };
        asker.send(root, {}, [&](base::Result<DeviceAsker::Reply> reply) {
            roots.append(std::move(reply));
            if (when == Unasked::OnceItIsHeard) {
                device.say(unasked);
            } else if (when == Unasked::BeforeItIsHandedOn) {
                held = qkvm::core::lines::askEach([aside] { aside->waitHere(); }) == 1 &&
                       aside->there.tryAcquire(1, 60'000) &&
                       qkvm::core::lines::askEach([asideAgain] { asideAgain->waitHere(); }) == 1;
            } else if (when == Unasked::AsItIsSaid) {
                qkvm::core::lines::beforeALook([aside](const void* message) {
                    if (!qkvm::core::testing::saysThatMoreCame(message)) {
                        return false;
                    }
                    aside->waitHere();
                    return true;
                });
                device.say(unasked);
                held = aside->there.tryAcquire(1, 60'000);
            }
            if (!queued && when != Unasked::WhileTheLineWaits) {
                askSecond();
            }
            if (when == Unasked::OnceItIsAsked) {
                device.say(unasked);
            }
        });
        if (queued) {
            askSecond();
        }
        QVERIFY(qkvm::core::testing::turnUntil([&] { return !roots.isEmpty(); }, 20'000));
        if (when == Unasked::WhileTheLineWaits) {
            device.say(unasked);
            QTest::qWait(50);
            askSecond();
        }
        QVERIFY(qkvm::core::testing::turnUntil([&] { return !seconds.isEmpty(); }, 20'000));
        QTest::qWait(50); // (for a line that would be made for it, which would come by now)
        const QList<SpeaksUnasked::Heard> heard = device.heard();
        const QString said =
            saidOf(heard) + u"; the second was answered "_s + QString::fromStdString(codeOf(seconds.constFirst())) +
            u' ' + (seconds.constFirst() ? QString::fromLatin1(seconds.constFirst().value().body) : QString());
        QVERIFY2(held, "the line's thread was not held, or the device never came to its answer: it hung");
        QCOMPARE(codeOf(roots.constFirst()), std::string("ok"));
        QCOMPARE(roots.size(), 1);
        QCOMPARE(seconds.size(), 1);
        QVERIFY2(!heard.isEmpty() && heard.constFirst().path == "/redfish/v1/", qPrintable(said));
        if (onlyOnItsLine) {
            QVERIFY2(codeOf(seconds.constFirst()) == DeviceAsker::lineMadeAnewCode, qPrintable(said));
            QVERIFY2(heard.size() == 1 && device.lines() == 1, qPrintable(said));
            return;
        }
        QVERIFY2(seconds.constFirst() && seconds.constFirst().value().status == 200 &&
                     seconds.constFirst().value().body == R"({"asked":true})"_ba,
                 qPrintable(said));
        QVERIFY2(heard.size() == 2 && heard.constLast().path == "/second" && heard.constLast().line == 2,
                 qPrintable(said));
    }

    void aQuestionByATimeOnALineHandedOnIsAskedAnewInItsTimeAlone_data()
    {
        QTest::addColumn<bool>(
            "falls");                   // the line it is said on ends before any of it goes; else something comes on it
        QTest::addColumn<bool>("late"); // its time is over by then
        QTest::addColumn<bool>("letIn"); // another line is let in
        QTest::addColumn<QByteArray>("code");
        QTest::addColumn<bool>("timed"); // else they go out by no time (the outside review of 0.2.1, 1.8)
        QTest::addColumn<bool>("only");  // else it goes on any line: a password goes only on its line (the outside
                                         // review of 0.2.1, 1.8)
        const QByteArray tooLate(DeviceAsker::tooLateCode);
        const QByteArray madeAnew(DeviceAsker::lineMadeAnewCode);
        for (const bool falls : {true, false}) {
            const char* const how = falls ? "its line ended" : "something came on it";
            QTest::addRow("%s, in its time", how) << falls << false << true << "ok"_ba << true << false;
            QTest::addRow("%s, its time over", how) << falls << true << true << tooLate << true << false;
            QTest::addRow("%s, no other let in", how) << falls << false << false << tooLate << true << false;
            QTest::addRow("%s, by no time", how) << falls << false << true << "ok"_ba << false << false;
            // (A password: on the line its root was read on, or on none. Where that line ended before a byte of it
            // went, it is told so, never "dropped", which says that it may have gone; and no line is made for it.)
            QTest::addRow("%s, goes only on its line", how) << falls << false << true << madeAnew << false << true;
        }
    }

    // Keys (a question that goes out by a time) said on a line handed on that ended, or carried something, before any
    // of them went (its line's thread put aside there until they were said): asked on a line made for them in their
    // time, and once. Where their time is over by then, nothing goes, and no line is made for nothing: "too late" at
    // once. Where that line is not let in by their time, they are let go of then, as on any line made for them: what
    // was said of them on the line before holds no longer. (The outside review of 0.2.1.) So too keys by no time: asked
    // on a line made for them, never told that they may have gone (1.8).
    void aQuestionByATimeOnALineHandedOnIsAskedAnewInItsTimeAlone()
    {
        QFETCH(bool, falls);
        QFETCH(bool, late);
        QFETCH(bool, letIn);
        QFETCH(QByteArray, code);
        QFETCH(bool, timed);
        QFETCH(bool, only);
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this asker's alone)
        SpeaksUnasked device([](const SpeaksUnasked::Heard&) { return wholeAnswer(200, "{}"_ba); }, {}, false, true);
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{60'000, 60'000, 60'000}, inAHeader());
        asker.keepToOneConnection();
        const auto aside = std::make_shared<Aside>();
        const auto noMore = qScopeGuard([aside] {
            qkvm::core::lines::beforeALook({});
            aside->on.release(100);
        });
        bool held = false;
        bool said = false;
        QList<base::Result<DeviceAsker::Reply>> roots;
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(asking("GET"_ba, u"/redfish/v1/"_s), {}, [&](base::Result<DeviceAsker::Reply> reply) {
            roots.append(std::move(reply));
            qkvm::core::lines::beforeALook([aside, falls](const void* message) {
                if (!(falls ? qkvm::core::testing::saysThatItEnded(message)
                            : qkvm::core::testing::saysThatMoreCame(message))) {
                    return false;
                }
                aside->waitHere();
                return true;
            });
            if (falls) {
                device.endTheLine(!letIn);
            } else {
                device.say("H"_ba);
                if (!letIn) {
                    device.letInNobody();
                }
            }
            held = aside->there.tryAcquire(1, 60'000);
            // (Time for a loaded PC to say them, and go on, in their time; or none.)
            DeviceAsker::Ask keys = keysFor(!timed ? QDeadlineTimer(QDeadlineTimer::Forever)
                                                   : QDeadlineTimer(late    ? 300
                                                                    : letIn ? 60'000
                                                                            : 3000,
                                                                    Qt::PreciseTimer));
            keys.onItsLine = only;
            keys.handed = [&said](QNetworkReply* reply) {
                connect(reply, &QNetworkReply::requestSent, reply, [&said] { said = true; });
            };
            asker.send(keys, {},
                       [&answers](base::Result<DeviceAsker::Reply> answer) { answers.append(std::move(answer)); });
        });
        QVERIFY(qkvm::core::testing::turnUntil([&] { return said; }, 20'000));
        QVERIFY2(held, "the line's thread was not put aside: it hung");
        if (late) {
            QTest::qWait(900); // (its time is over, and the timer at its time had its turn)
            QVERIFY(answers.isEmpty());
        }
        QElapsedTimer since;
        since.start();
        aside->on.release();
        QVERIFY(qkvm::core::testing::turnUntil([&] { return !answers.isEmpty(); }, 30'000));
        const qint64 answeredMs = since.elapsed();
        QTest::qWait(300); // (for a line that would be made for it, which would come by now)
        const QList<SpeaksUnasked::Heard> heard = device.heard();
        const QString told = saidOf(heard) + u"; answered "_s + QString::fromStdString(codeOf(answers.constFirst())) +
                             u" after %1 ms, %2 lines"_s.arg(answeredMs).arg(device.lines());
        QCOMPARE(codeOf(roots.constFirst()), std::string("ok"));
        QVERIFY2(QByteArray::fromStdString(codeOf(answers.constFirst())) == code, qPrintable(told));
        QVERIFY2(heard.size() == (code == "ok"_ba ? 2 : 1), qPrintable(told));
        QVERIFY2(device.lines() == (code == "ok"_ba ? 2 : 1), qPrintable(told));
        if (code == "ok"_ba) {
            QVERIFY2(heard.constLast().line == 2 && heard.constLast().path.startsWith("/api/hid/events/send_shortcut"),
                     qPrintable(told));
        }
    }

    void aQuestionByATimeThatWentIsNotAskedAgainWhereItsLineFalls_data()
    {
        QTest::addColumn<QByteArray>("method");
        QTest::newRow("keys") << "POST"_ba;
        QTest::newRow("a look") << "GET"_ba;
    }

    // ...and one that went on the line handed on, which then ended without a word of an answer, is asked no second
    // time, whatever it asks: "too late" says that nothing of it went, and is never said of one that did. Keys are not
    // typed twice.
    void aQuestionByATimeThatWentIsNotAskedAgainWhereItsLineFalls()
    {
        QFETCH(QByteArray, method);
        SpeaksUnasked device([](const SpeaksUnasked::Heard& question) {
            return question.path == "/redfish/v1/" ? wholeAnswer(200, "{}"_ba) : QByteArray();
        });
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{60'000, 60'000, 60'000}, inAHeader());
        asker.keepToOneConnection();
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s)));
        DeviceAsker::Ask question = keysFor(QDeadlineTimer(60'000, Qt::PreciseTimer));
        question.method = method;
        question.doesSomething = method == "POST";
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(question, {},
                   [&answers](base::Result<DeviceAsker::Reply> answer) { answers.append(std::move(answer)); });
        QVERIFY(qkvm::core::testing::turnUntil([&] { return device.heard().size() == 2; }, 20'000));
        device.endTheLine();
        QVERIFY(
            qkvm::core::testing::turnUntil([&] { return !answers.isEmpty() || device.heard().size() > 2; }, 20'000));
        QTest::qWait(200);
        QVERIFY2(device.heard().size() == 2 && device.lines() == 1, qPrintable(saidOf(device.heard())));
        QCOMPARE(answers.size(), 1);
        QCOMPARE(codeOf(answers.constFirst()), std::string("dropped"));
    }

    // The fifth re-check of the outside review of 0.2.1, 1.3: a question that goes only on its line (a sign-in's
    // password) goes behind the question read before a password (the root) and behind no other: with another between
    // the two, a line made anew for that one would be the password's, on a connection that the root was never compared
    // on. Refused as where its line is gone, nothing of it sent; behind the root it goes, and what follows it on its
    // line as well. The sixth re-check, w1.3: also where the root's line ended and the question between the two went
    // on a second connection (the stand-in then holds two, and the password is heard on neither), and on an asker that
    // never had a root.
    void aQuestionThatGoesOnlyOnItsLineGoesBehindTheRootAndNoOtherQuestion()
    {
        bool closesTheRootsLine = false;
        const auto answer = [&closesTheRootsLine](const Asked& asked) {
            Answered said{asked.method == "POST" ? 201 : 200, "{}"};
            if (closesTheRootsLine && asked.path == "/redfish/v1/") {
                said.keepsItsLine = false;
            }
            return said;
        };
        StandIn device(answer);
        device.keepsLines = true;
        DeviceAsker asker(at(device.address()), quick(), inAHeader());
        asker.keepToOneConnection();
        DeviceAsker::Ask post = asking("POST"_ba, u"/redfish/v1/SessionService/Sessions"_s);
        post.body = "{\"Password\": \"the-password\"}"; // (a plain literal: a raw one hides the class from AutoMoc)
        post.bodyIs = "application/json"_ba;
        post.doesSomething = true;
        post.onItsLine = true;
        const auto root = [&asker] { return answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s)); };
        const auto noPasswordWasHeard = [&device] {
            for (const Asked& one : std::as_const(device.asked)) {
                QVERIFY(!one.body.contains("the-password"));
            }
        };
        // Another question between the root and the password.
        QVERIFY(root());
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/elsewhere"_s)));
        QCOMPARE(codeOf(answerTo(asker, post)), std::string(DeviceAsker::lineMadeAnewCode));
        QCOMPARE(device.count("/redfish/v1/SessionService"), 0);
        noPasswordWasHeard();
        // No root before it at all, on an asker of its own.
        {
            DeviceAsker fresh(at(device.address()), quick(), inAHeader());
            fresh.keepToOneConnection();
            QCOMPARE(codeOf(answerTo(fresh, post)), std::string(DeviceAsker::lineMadeAnewCode));
        }
        QCOMPARE(device.count("/redfish/v1/SessionService"), 0);
        // Right behind the root: it goes, and a second one that goes only on its line after it as well.
        QVERIFY(root());
        QVERIFY(answerTo(asker, post));
        QCOMPARE(device.count("/redfish/v1/SessionService"), 1);
        QVERIFY(answerTo(asker, post));
        QCOMPARE(device.count("/redfish/v1/SessionService"), 2);
        // ...and not once another question was asked after it.
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/elsewhere"_s)));
        QCOMPARE(codeOf(answerTo(asker, post)), std::string(DeviceAsker::lineMadeAnewCode));
        QCOMPARE(device.count("/redfish/v1/SessionService"), 2);
        // The root's line is ended by its answer, and the question between the two goes on a connection made for it:
        // the password goes on neither (the connection that came after the root was never compared, and the root's own
        // is gone).
        closesTheRootsLine = true;
        const int linesBefore = device.lines;
        const int rootsAsked = device.count("/redfish/v1/");
        QVERIFY(root());
        QCOMPARE(device.count("/redfish/v1/"), rootsAsked + 1);
        const int rootsLine = device.asked.constLast().line;
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/elsewhere"_s)));
        QVERIFY2(device.asked.constLast().line != rootsLine, "the question after the root went on the root's line");
        QCOMPARE(device.lines, linesBefore + 1); // (the root went on the line kept; the question after it on a new one)
        QCOMPARE(codeOf(answerTo(asker, post)), std::string(DeviceAsker::lineMadeAnewCode));
        QCOMPARE(device.count("/redfish/v1/SessionService"), 2);
        QCOMPARE(device.lines, linesBefore + 1); // (no line was made for the password)
    }

    // The sixth re-check of the outside review of 0.2.1, 1.3: a root that is refused before it goes arms nothing, so
    // that the line an earlier root was compared on is not the password's for it (an oversized or streamed question,
    // here a streamed one, goes nowhere), and an answer without end is no root.
    void aRootThatIsRefusedBeforeItGoesLeavesNoLineForAPassword()
    {
        StandIn device([](const Asked& asked) { return Answered{asked.method == "POST" ? 201 : 200, "{}"}; });
        device.keepsLines = true;
        DeviceAsker asker(at(device.address()), quick(), inAHeader());
        asker.keepToOneConnection();
        DeviceAsker::Ask post = asking("POST"_ba, u"/redfish/v1/SessionService/Sessions"_s);
        post.body = "{\"Password\": \"the-password\"}";
        post.bodyIs = "application/json"_ba;
        post.doesSomething = true;
        post.onItsLine = true;
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s))); // (a root, compared: its line is kept)
        QBuffer streamed;
        QVERIFY(streamed.open(QIODevice::ReadOnly));
        DeviceAsker::Ask refused = asking("GET"_ba, u"/redfish/v1/"_s);
        refused.streamed = &streamed;
        QCOMPARE(codeOf(answerTo(asker, refused)), std::string("invalid"));
        QCOMPARE(codeOf(answerTo(asker, post)), std::string(DeviceAsker::lineMadeAnewCode));
        QCOMPARE(device.count("/redfish/v1/SessionService"), 0);
        // An answer without end is no root: refused, and nothing is armed (nor kept armed).
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s)));
        DeviceAsker::Ask endless = asking("GET"_ba, u"/redfish/v1/"_s);
        endless.endless = true;
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(endless, {},
                   [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        QVERIFY2(QTest::qWaitFor([&answers] { return !answers.isEmpty(); }, 5000), "an endless root was let go on");
        QCOMPARE(codeOf(answers.constFirst()), std::string("invalid"));
        QCOMPARE(codeOf(answerTo(asker, post)), std::string(DeviceAsker::lineMadeAnewCode));
        QCOMPARE(device.count("/redfish/v1/SessionService"), 0);
        for (const Asked& one : std::as_const(device.asked)) {
            QVERIFY(!one.body.contains("the-password"));
        }
    }

    // What an asker cannot hold to, it refuses, and nothing of it goes: a question only on its line over plain HTTP of
    // an asker not held to one connection, where it could go on any of Qt's (the outside review of 0.2.1, 1.3), and an
    // address to keep to once a question was asked, as a line kept to the one before would carry what follows (1.4):
    // refused loudly, and nothing goes after it either, to any address (H1 of docs/amt-design.md section 9).
    void whatAnAskerCannotHoldToItRefuses()
    {
        StandIn device([](const Asked&) { return Answered(200, "{}"); });
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{5000, 5000, 1500}, inAHeader());
        DeviceAsker::Ask password = asking("POST"_ba, u"/password"_s);
        password.doesSomething = true;
        password.onItsLine = true;
        QCOMPARE(codeOf(answerTo(asker, password)), std::string("invalid"));
        const base::Result<DeviceAsker::Reply> root = answerTo(asker, asking("GET"_ba, u"/device"_s));
        QVERIFY2(root, codeOf(root).c_str());
        const base::Result<void> held = asker.onlyTo(QHostAddress(QHostAddress::LocalHost));
        QVERIFY(!held.ok());
        QCOMPARE(held.error().code, std::string(DeviceAsker::heldToNoneCode));
        QCOMPARE(codeOf(answerTo(asker, asking("GET"_ba, u"/device"_s))), std::string(DeviceAsker::heldToNoneCode));
        QCOMPARE(codeOf(answerTo(asker, asking("POST"_ba, u"/key"_s), "the-session"_ba)),
                 std::string(DeviceAsker::heldToNoneCode));
        QCOMPARE(device.count("/password"_ba), 0);
        QCOMPARE(device.count("/device"_ba), 1);
        QCOMPARE(device.count("/key"_ba), 0);
    }

    // The seventh re-check of the outside review of 0.2.1, 1.3: over HTTPS too, an asker not held to one connection
    // refuses a question that goes only on its line: it could go on a connection of Qt's that was open already,
    // another than the one its root was answered on, with nothing agreed on anew to tell it by. Nothing goes, and no
    // line is made for it (a root is asked first, so that the one line there is the root's alone).
    void aQuestionThatGoesOnlyOnItsLineIsRefusedByAnAskerOfSeveralConnectionsOverTlsToo()
    {
        const auto answer = [](const Asked& asked) { return Answered{asked.method == "POST" ? 201 : 200, "{}"}; };
        StandIn device(answer, tls("first"));
        device.keepsLines = true;
        DeviceAsker::Where where = at(device.address());
        where.knownByCertificate = true;
        where.certificate = StandIn::certificateIn(tls("first").certificateFile).digest(QCryptographicHash::Sha256);
        DeviceAsker asker(where, DeviceAsker::Times{20000, 20000, 20000}, inAHeader());
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s), {}, 90000));
        QCOMPARE(device.lines, 1);
        DeviceAsker::Ask post = asking("POST"_ba, u"/redfish/v1/SessionService/Sessions"_s);
        post.body = "{\"Password\": \"the-password\"}"; // (a plain literal: a raw one hides the class from AutoMoc)
        post.bodyIs = "application/json"_ba;
        post.doesSomething = true;
        post.onItsLine = true;
        QCOMPARE(codeOf(answerTo(asker, post, {}, 90000)), std::string("invalid"));
        QTest::qWait(300);
        QCOMPARE(device.lines, 1); // (no line was made for it)
        QCOMPARE(device.count("/redfish/v1/SessionService"), 0);
        for (const Asked& one : std::as_const(device.asked)) {
            QVERIFY(!one.body.contains("the-password"));
        }
    }

    void aRootThatWaitsAndIsLetGoOfLeavesNoLineForAPassword_data()
    {
        QTest::addColumn<bool>("asksAtOnce"); // the password is asked while the root waits, else after its turn went by
        QTest::newRow("the password asked while the root waits") << true;
        QTest::newRow("the password asked after the root's turn went by") << false;
    }

    // The seventh re-check of the outside review of 0.2.1, 1.3: a question read before a password (a root) that waits
    // behind another and is let go of before its turn never went, and nothing was read on any line for a password asked
    // behind it. The password (asked while the root still waits, or after the turn went by) was let through, to the
    // line the question before the root was answered on, a connection nobody compared: it is refused where it is
    // asked, or when its turn comes, and nothing of it goes.
    void aRootThatWaitsAndIsLetGoOfLeavesNoLineForAPassword()
    {
        QFETCH(bool, asksAtOnce);
        StandIn device([](const Asked& asked) {
            Answered said{asked.method == "POST" ? 201 : 200, "{}"};
            if (asked.path == "/slow") {
                said.afterMs = 600;
            }
            return said;
        });
        device.keepsLines = true;
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20'000, 20'000, 20'000}, inAHeader());
        asker.keepToOneConnection();
        DeviceAsker::Ask post = asking("POST"_ba, u"/redfish/v1/SessionService/Sessions"_s);
        post.body = "{\"Password\": \"the-password\"}";
        post.bodyIs = "application/json"_ba;
        post.doesSomething = true;
        post.onItsLine = true;
        QList<base::Result<DeviceAsker::Reply>> slow;
        QList<base::Result<DeviceAsker::Reply>> root;
        QList<base::Result<DeviceAsker::Reply>> password;
        asker.send(asking("GET"_ba, u"/slow"_s), {},
                   [&slow](base::Result<DeviceAsker::Reply> reply) { slow.append(std::move(reply)); });
        // The root waits behind it, and is let go of there and then.
        DeviceAsker::Ask waiting = asking("GET"_ba, u"/redfish/v1/"_s);
        waiting.handed = [](QNetworkReply* reply) { reply->abort(); };
        asker.send(waiting, {}, [&root](base::Result<DeviceAsker::Reply> reply) { root.append(std::move(reply)); });
        const auto asksThePassword = [&] {
            asker.send(post, {},
                       [&password](base::Result<DeviceAsker::Reply> reply) { password.append(std::move(reply)); });
        };
        if (asksAtOnce) {
            asksThePassword();
        }
        QVERIFY(QTest::qWaitFor([&slow] { return !slow.isEmpty(); }, 20'000));
        QVERIFY(slow.constFirst());
        if (!asksAtOnce) {
            // (The turn of the root went by with the answer before it: it is told before whoever asked hears of it.)
            asksThePassword();
        }
        QVERIFY(QTest::qWaitFor([&] { return !root.isEmpty() && !password.isEmpty(); }, 20'000));
        QVERIFY(!root.constFirst());
        QCOMPARE(codeOf(password.constFirst()), std::string(DeviceAsker::lineMadeAnewCode));
        QTest::qWait(300);
        QCOMPARE(device.count("/redfish/v1/SessionService"), 0);
        QCOMPARE(device.count("/redfish/v1/"), 0);
        for (const Asked& one : std::as_const(device.asked)) {
            QVERIFY(!one.body.contains("the-password"));
        }
        // A root that is not let go of, and its password behind it, still go on one line.
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s)));
        QVERIFY(answerTo(asker, post));
        QCOMPARE(device.count("/redfish/v1/SessionService"), 1);
    }

    // The eighth re-check of the outside review of 0.2.1, y1.6: a root that waits and is let go of, with another root
    // asked behind it, takes nothing from that other one: a password asked after that one was answered goes on its
    // line. (It was refused as on a line made anew: the turn of the root let go of disarmed what the other had armed.)
    void aRootLetGoOfWhileItWaitsLeavesTheRootAskedBehindItArmed()
    {
        StandIn device([](const Asked& asked) {
            Answered said{asked.method == "POST" ? 201 : 200, "{}"};
            if (asked.path == "/slow") {
                said.afterMs = 600;
            }
            return said;
        });
        device.keepsLines = true;
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20'000, 20'000, 20'000}, inAHeader());
        asker.keepToOneConnection();
        DeviceAsker::Ask post = asking("POST"_ba, u"/redfish/v1/SessionService/Sessions"_s);
        post.body = "{\"Password\": \"the-password\"}";
        post.bodyIs = "application/json"_ba;
        post.doesSomething = true;
        post.onItsLine = true;
        QList<base::Result<DeviceAsker::Reply>> slow;
        QList<base::Result<DeviceAsker::Reply>> first;
        QList<base::Result<DeviceAsker::Reply>> second;
        asker.send(asking("GET"_ba, u"/slow"_s), {},
                   [&slow](base::Result<DeviceAsker::Reply> reply) { slow.append(std::move(reply)); });
        // The first root waits behind it, and is let go of there and then; the second waits behind that one.
        DeviceAsker::Ask letGo = asking("GET"_ba, u"/redfish/v1/"_s);
        letGo.handed = [](QNetworkReply* reply) { reply->abort(); };
        asker.send(letGo, {}, [&first](base::Result<DeviceAsker::Reply> reply) { first.append(std::move(reply)); });
        asker.send(asking("GET"_ba, u"/redfish/v1/"_s), {},
                   [&second](base::Result<DeviceAsker::Reply> reply) { second.append(std::move(reply)); });
        QVERIFY(QTest::qWaitFor([&] { return !slow.isEmpty() && !first.isEmpty() && !second.isEmpty(); }, 20'000));
        QVERIFY(slow.constFirst());
        QVERIFY(!first.constFirst());
        QVERIFY2(second.constFirst(), codeOf(second.constFirst()).c_str());
        const base::Result<DeviceAsker::Reply> password = answerTo(asker, post);
        QVERIFY2(password, codeOf(password).c_str());
        QCOMPARE(device.count("/redfish/v1/SessionService"), 1);
        QCOMPARE(device.lines, 1);
    }

    void anAnswerFramedInAWayNotReadOrInTwoIsNoneOrEndsItsLine_data()
    {
        QTest::addColumn<QByteArray>("framing");
        QTest::addColumn<bool>("read"); // its answer is read (in its pieces), and its line not kept; else none
        QTest::newRow("a way this program does not read")
            << "Transfer-Encoding: xchunked\r\nContent-Length: 2\r\n"_ba << false;
        QTest::newRow("in pieces, a length beside") << "Transfer-Encoding: chunked\r\nContent-Length: 2\r\n"_ba << true;
        QTest::newRow("in pieces alone") << "Transfer-Encoding: chunked\r\n"_ba << true;
    }

    // An answer on a line of this program's own framed in a way it does not read is no answer; one framed in pieces and
    // with a length beside is read in its pieces, and its line is kept for no question after it: what came behind it
    // could be of either (the outside review of 0.2.1, 1.9: "chunked" found anywhere among its framing was read as
    // pieces, and the line kept).
    void anAnswerFramedInAWayNotReadOrInTwoIsNoneOrEndsItsLine()
    {
        QFETCH(QByteArray, framing);
        QFETCH(bool, read);
        SpeaksUnasked device([framing](const SpeaksUnasked::Heard& question) -> QByteArray {
            if (question.path == "/redfish/v1/"_ba) {
                return "HTTP/1.1 200 X\r\nContent-Type: application/json\r\n"_ba + framing +
                       "\r\n2\r\n{}\r\n0\r\n\r\n"_ba;
            }
            return wholeAnswer(200, "{}"_ba);
        });
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{60'000, 60'000, 60'000}, inAHeader());
        asker.keepToOneConnection();
        const base::Result<DeviceAsker::Reply> first = answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s));
        if (!read) {
            QVERIFY2(!first && codeOf(first) != "never" && codeOf(first) != "at_once", codeOf(first).c_str());
            return;
        }
        QVERIFY2(first, codeOf(first).c_str());
        QCOMPARE(first.value().body, "{}"_ba);
        const base::Result<DeviceAsker::Reply> second = answerTo(asker, asking("GET"_ba, u"/redfish/v1/Systems"_s));
        QVERIFY2(second, codeOf(second).c_str());
        const bool alone = !framing.contains("Content-Length");
        QVERIFY2(device.lines() == (alone ? 1 : 2), qPrintable(saidOf(device.heard())));
    }

    void anAnswerWithNoBodyThatSaysTwoFramingsEndsItsLine_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("framing");
        QTest::addColumn<bool>("kept"); // its line is kept for the next question
        const QByteArray both = "Transfer-Encoding: chunked\r\nContent-Length: 2\r\n"_ba;
        QTest::newRow("204, in pieces, a length beside") << 204 << both << false;
        QTest::newRow("304, in pieces, a length beside") << 304 << both << false;
        QTest::newRow("204, in pieces alone") << 204 << "Transfer-Encoding: chunked\r\n"_ba << true;
        QTest::newRow("204, a length alone") << 204 << "Content-Length: 0\r\n"_ba << true;
        QTest::newRow("204, no framing") << 204 << QByteArray() << true;
    }

    // The outside review of 0.2.1, 1.9, the rest of it: an answer that has no body whatever it says (204, 304) and that
    // says both ways to frame one is no answer to keep a line for either: what comes behind it could be of either.
    // 200 was held so; a 204 and a 304 kept their line (m_whole, the length beside it never looked at).
    void anAnswerWithNoBodyThatSaysTwoFramingsEndsItsLine()
    {
        QFETCH(int, status);
        QFETCH(QByteArray, framing);
        QFETCH(bool, kept);
        SpeaksUnasked device([status, framing](const SpeaksUnasked::Heard& question) -> QByteArray {
            if (question.path == "/redfish/v1/"_ba) {
                return "HTTP/1.1 " + QByteArray::number(status) + " X\r\n" + framing + "\r\n";
            }
            return wholeAnswer(200, "{}"_ba);
        });
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{60'000, 60'000, 60'000}, inAHeader());
        asker.keepToOneConnection();
        const base::Result<DeviceAsker::Reply> first = answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s));
        QVERIFY2(first, codeOf(first).c_str());
        QCOMPARE(first.value().status, status);
        const base::Result<DeviceAsker::Reply> second = answerTo(asker, asking("GET"_ba, u"/redfish/v1/Systems"_s));
        QVERIFY2(second, codeOf(second).c_str());
        QVERIFY2(device.lines() == (kept ? 1 : 2), qPrintable(saidOf(device.heard())));
    }

    void aQuestionEndedAsItIsHandedOutIsToldSoOnceLater_data()
    {
        QTest::addColumn<bool>("own"); // on a line of this program's own; else on Qt's
        QTest::newRow("on a line of its own") << true;
        QTest::newRow("on Qt's") << false;
    }

    // A question that whoever asked it ends as it is handed the reply (Ask::handed: abort, there and then) is told so,
    // once, a turn of the loop later, as every answer is (the outside review of 0.2.1, 1.16: its end, said before
    // anything listened, was never heard, and `done` never told).
    void aQuestionEndedAsItIsHandedOutIsToldSoOnceLater()
    {
        QFETCH(bool, own);
        StandIn device([](const Asked&) { return Answered(200, "{}"); });
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{5000, 5000, 1500}, inAHeader());
        if (own) {
            asker.keepToOneConnection();
        }
        DeviceAsker::Ask question = asking("GET"_ba, u"/device"_s);
        question.handed = [](QNetworkReply* reply) { reply->abort(); };
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(question, {},
                   [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        QVERIFY(answers.isEmpty());
        QVERIFY(qkvm::core::testing::turnUntil([&] { return !answers.isEmpty(); }, 10'000));
        QTest::qWait(300);
        QCOMPARE(answers.size(), 1);
        QVERIFY(!answers.constFirst());
        // Told as what it was, a question stopped by whoever asked it, on both ways of asking, and not as a connection
        // that failed (the third re-check of the outside review of 0.2.1, t1.3).
        QCOMPARE(codeOf(answers.constFirst()), std::string(DeviceAsker::cancelledCode));
    }

    void aQuestionWhoseReplyIsDeletedAsItIsHandedOutIsToldCancelledOnceAndNothingIsTouched_data()
    {
        QTest::addColumn<bool>("own"); // on a line of this program's own; else on Qt's
        QTest::newRow("on a line of its own") << true;
        QTest::newRow("on Qt's") << false;
    }

    // The outside re-check of 0.2.1, n1.3: whoever is handed the reply (Ask::handed) may end it there and then, and
    // may as well delete it (the reply is its own to end): what is heard of its end a turn of the loop later was held
    // by raw pointers to the reply and to what is kept with it, and read what was freed. The second re-check, r1.6: and
    // the question was then never answered, which left whoever asked waiting for the one word `send` promises. Now the
    // answer is made of the reply as it ends, and told from the asker alone: once, as a question that was cancelled,
    // and nothing is touched (the case holds under the address sanitizer).
    void aQuestionWhoseReplyIsDeletedAsItIsHandedOutIsToldCancelledOnceAndNothingIsTouched()
    {
        QFETCH(bool, own);
        StandIn device([](const Asked&) { return Answered(200, "{}"); });
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{5000, 5000, 1500}, inAHeader());
        if (own) {
            asker.keepToOneConnection();
        }
        DeviceAsker::Ask question = asking("GET"_ba, u"/device"_s);
        question.handed = [](QNetworkReply* reply) {
            reply->abort();
            delete reply; // NOLINT(cppcoreguidelines-owning-memory): the case's own to end
        };
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(question, {},
                   [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        QVERIFY(answers.isEmpty()); // (a turn of the loop later, as every answer is)
        QVERIFY(QTest::qWaitFor([&answers] { return !answers.isEmpty(); }, 20000));
        // (No second word comes for it.)
        QTest::qWait(300);
        QCOMPARE(answers.size(), 1);
        QVERIFY(!answers.constFirst());
        QCOMPARE(codeOf(answers.constFirst()), std::string(DeviceAsker::cancelledCode));
        // The asker stands and asks as before.
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/device"_s)));
    }

    void theReplyHandedOutIsStillThereWhereItsAnswerIsToldAndGoesAfterIt_data()
    {
        // (On a line of this program's own, else on Qt's; and an answer larger than the question takes, refused as its
        // status line comes.)
        QTest::addColumn<bool>("own");
        QTest::addColumn<bool>("large");
        QTest::newRow("answered, on Qt's") << false << false;
        QTest::newRow("answered, on a line of its own") << true << false;
        QTest::newRow("too large, on Qt's") << false << true;
        QTest::newRow("too large, on a line of its own") << true << true;
    }

    // The third re-check of the outside review of 0.2.1, found by the gate (the Proxmox driver, an answer said too
    // large): whoever asked reads, off the reply it was handed (Ask::handed), whether an answer began on it, to tell a
    // failure of contact from an answer that was refused for its size. The answer was told a turn of the loop after its
    // end, and the reply was let go of at the end: it was gone before it was heard of, and what was refused for its
    // size was taken for contact lost. The reply is there where its answer is told, with its status, and goes after.
    void theReplyHandedOutIsStillThereWhereItsAnswerIsToldAndGoesAfterIt()
    {
        QFETCH(bool, own);
        QFETCH(bool, large);
        constexpr qsizetype largest = qsizetype{64} * 1024;
        StandIn device([large](const Asked&) {
            return Answered{200, QByteArray(large ? largest + 1 : qsizetype{2}, 'x'), "text/plain"};
        });
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{5000, 2000, 5000}, inAHeader());
        if (own) {
            asker.keepToOneConnection();
        }
        DeviceAsker::Ask question = asking("GET"_ba, u"/all"_s);
        question.largest = largest;
        QPointer<QNetworkReply> line;
        question.handed = [&line](QNetworkReply* reply) { line = reply; };
        bool told = false;
        bool there = false;
        int status = 0;
        std::string code;
        asker.send(question, {}, [&](const base::Result<DeviceAsker::Reply>& reply) {
            there = line != nullptr;
            status = there ? line->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() : 0;
            code = reply ? std::string("ok") : reply.error().code;
            told = true;
        });
        QVERIFY(QTest::qWaitFor([&told] { return told; }, 20000));
        QVERIFY2(there, "the reply was gone before its answer was told");
        QCOMPARE(status, 200);
        QCOMPARE(code, large ? std::string("dropped") : std::string("ok"));
        // (Let go of after that, a turn of the loop later: nothing keeps it.)
        QVERIFY(QTest::qWaitFor([&line] { return line == nullptr; }, 20000));
    }

    void theReplyHandedOutIsNotFreedByADeferredDeleteDispatchedWhereItsAnswerIsTold_data()
    {
        QTest::addColumn<bool>("own");
        QTest::newRow("on Qt's") << false;
        QTest::newRow("on a line of its own") << true;
    }

    // The fourth re-check of the outside review of 0.2.1, u1.1: the reply was queued for deletion before its answer was
    // told, so that a callback that dispatches deferred deletes itself (sendPostedEvents with DeferredDelete) freed it
    // under its own reading of what became of it, which the header promises is there until `done` has returned. It is
    // queued for deletion after `done` has returned.
    void theReplyHandedOutIsNotFreedByADeferredDeleteDispatchedWhereItsAnswerIsTold()
    {
        QFETCH(bool, own);
        StandIn device([](const Asked&) { return Answered{200, QByteArray(2, 'x'), "text/plain"}; });
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{5000, 2000, 5000}, inAHeader());
        if (own) {
            asker.keepToOneConnection();
        }
        DeviceAsker::Ask question = asking("GET"_ba, u"/all"_s);
        QPointer<QNetworkReply> line;
        question.handed = [&line](QNetworkReply* reply) { line = reply; };
        bool told = false;
        bool there = false;
        asker.send(question, {}, [&](const base::Result<DeviceAsker::Reply>&) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            there = line != nullptr;
            told = true;
        });
        QVERIFY(QTest::qWaitFor([&told] { return told; }, 20000));
        QVERIFY2(there, "the reply was freed by a dispatch of deferred deletes inside its answer's telling");
        // (And goes after: nothing keeps it.)
        QVERIFY(QTest::qWaitFor([&line] { return line == nullptr; }, 20000));
    }

    // The second re-check of the outside review of 0.2.1, n1.4 (and r1.2, 1.13 with it): an answer was told from inside
    // the line's own delivery of it, and whoever was told it, asking again on the line kept and waiting for that
    // answer in a loop of its own, had the line's delivery held until it returned: the answer was there and was not
    // handed over, and the wait ended with the question's quiet time. Told a turn of the loop after, the next answer
    // is handed over inside the wait; and the line of the first is the one it came on.
    void aCallbackThatAsksAgainOnTheLineKeptAndWaitsInALoopOfItsOwnIsAnswered()
    {
        StandIn device([](const Asked& asked) { return Answered(200, asked.path); });
        device.keepsLines = true;
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{3000, 3000, 3000}, inAHeader());
        asker.keepToOneConnection();
        std::optional<base::Result<DeviceAsker::Reply>> first;
        std::optional<base::Result<DeviceAsker::Reply>> second;
        bool secondCameWhileItWaited = false;
        asker.send(asking("GET"_ba, u"/first"_s), {}, [&](base::Result<DeviceAsker::Reply> reply) {
            first = std::move(reply);
            asker.send(asking("GET"_ba, u"/second"_s), {},
                       [&second](base::Result<DeviceAsker::Reply> other) { second = std::move(other); });
            // (More than the question's own quiet: where the answer is held back, that ends the question, not this.)
            secondCameWhileItWaited = QTest::qWaitFor([&second] { return second.has_value(); }, 8000);
        });
        QVERIFY(QTest::qWaitFor([&] { return first.has_value() && second.has_value(); }, 30000));
        QVERIFY2(secondCameWhileItWaited, second && !*second ? codeOf(*second).c_str() : "not answered");
        QVERIFY(*first);
        QVERIFY(*second);
        QCOMPARE(device.lines, 1);
        QCOMPARE(device.count("/second"), 1);
    }

    // The second re-check of the outside review of 0.2.1, n1.4: the asker may be deleted from inside what is told it
    // (it is told from the loop now, the line that carried the answer is not on the stack).
    void aCallbackThatDeletesItsAskerWhereItIsToldAnAnswerLeavesNothingTouched()
    {
        StandIn device([](const Asked&) { return Answered(200, "{}"); });
        device.keepsLines = true;
        auto* asker = new DeviceAsker(at(device.address()), DeviceAsker::Times{3000, 3000, 3000}, inAHeader());
        asker->keepToOneConnection();
        bool told = false;
        asker->send(asking("GET"_ba, u"/first"_s), {}, [&told, asker](const base::Result<DeviceAsker::Reply>& reply) {
            told = reply.ok();
            delete asker; // NOLINT(cppcoreguidelines-owning-memory): the case's own to end
        });
        QVERIFY(QTest::qWaitFor([&told] { return told; }, 20000));
        QTest::qWait(300); // (what was in the loop behind it is gone, or the sanitizer says so)
    }

    void aLookAskedAnewHasItsFewSecondsToBeLetInAgain_data()
    {
        QTest::addColumn<int>("withinMs"); // the few seconds
        QTest::addColumn<int>("fallsAfterMs");
        QTest::addColumn<int>("letInAfterMs"); // another line, after the one before ended; -1: never
        QTest::newRow("its line fell at once, no other let in") << 3000 << 100 << -1;
        QTest::newRow("its line fell past the few seconds, no other let in") << 3000 << 4500 << -1;
        // (Let in half a second past the first few seconds, and five seconds before the second's are over: room for
        // a loaded PC, which is late with the one or the other.)
        QTest::newRow("its line fell before they were over, another let in past them") << 6000 << 5500 << 1000;
    }

    // A look whose line fell before a byte of its answer came is asked once more on a line made anew, and has the same
    // few seconds to be let in there as at first, counted anew: where the device takes no line it is "not there" after
    // them, however late the line before fell (before: it had gone, so nothing held it to them, and it waited for its
    // whole quiet to be told "took too long"), and where the new one is let in within them, it is answered.
    void aLookAskedAnewHasItsFewSecondsToBeLetInAgain()
    {
        QFETCH(int, withinMs);
        QFETCH(int, fallsAfterMs);
        QFETCH(int, letInAfterMs);
        const auto times = std::make_shared<std::atomic<int>>(0);
        SpeaksUnasked device(
            [times](const SpeaksUnasked::Heard& question) {
                return question.path == "/second" && times->fetch_add(1) == 0 ? QByteArray()
                                                                              : wholeAnswer(200, "{}"_ba);
            },
            {}, false, true);
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{withinMs, 30'000, 30'000}, inAHeader());
        asker.keepToOneConnection();
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/first"_s), {}, 60'000));
        QElapsedTimer since;
        since.start();
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(asking("GET"_ba, u"/second"_s), {},
                   [&answers](base::Result<DeviceAsker::Reply> answer) { answers.append(std::move(answer)); });
        QVERIFY(qkvm::core::testing::turnUntil([&] { return device.heard().size() == 2; }, 20'000));
        QTest::qWait(static_cast<int>(std::max<qint64>(0, fallsAfterMs - since.elapsed())));
        QVERIFY(answers.isEmpty());
        device.endTheLine(true);
        since.start();
        if (letInAfterMs >= 0) {
            QTest::qWait(letInAfterMs);
            const std::string meanwhile = answers.isEmpty() ? std::string() : codeOf(answers.constFirst());
            QVERIFY2(meanwhile.empty(), meanwhile.c_str());
            device.letIn();
        }
        QVERIFY(qkvm::core::testing::turnUntil([&] { return !answers.isEmpty(); }, 60'000));
        const QString told =
            u"%1 after %2 ms"_s.arg(QString::fromStdString(codeOf(answers.constFirst()))).arg(since.elapsed());
        QVERIFY2(codeOf(answers.constFirst()) == (letInAfterMs >= 0 ? "ok" : "unreachable"), qPrintable(told));
        QVERIFY2(since.elapsed() < 12'000, qPrintable(told));
    }

    void whatADeviceSaysBeforeItIsAskedAnythingIsNoAnswer_data()
    {
        const QByteArray whole = wholeAnswer(200, R"({"unasked":true})"_ba);
        QTest::addColumn<QByteArray>("unasked");
        QTest::newRow("a whole answer") << whole;
        QTest::newRow("half of one") << whole.first(whole.size() / 2);
        QTest::newRow("one byte") << "H"_ba;
    }

    void whatADeviceSaysBeforeItIsAskedAnythingIsNoAnswer()
    {
        // On a line made for the question as on one handed on: what a device said on it before the question goes is no
        // answer to it. Nothing of the question goes, and it is not asked again (a device that speaks first would do so
        // on the next line too): told as a line that fell, of an action as one that may have been done.
        QFETCH(QByteArray, unasked);
        SpeaksUnasked device([](const SpeaksUnasked::Heard&) { return wholeAnswer(200, R"({"asked":true})"_ba); },
                             unasked);
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20'000, 20'000, 20'000}, inAHeader());
        asker.keepToOneConnection();
        DeviceAsker::Ask post = asking("POST"_ba, u"/redfish/v1/Systems/Self"_s);
        post.body = "{}";
        post.bodyIs = "application/json"_ba;
        post.doesSomething = true;
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(post, {}, [&](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        // (This thread not turning its loop until the line is up and the device has spoken: the question goes then.)
        QVERIFY2(device.waitsUntil(0, 1), "no line came to the device: it hung");
        QVERIFY(qkvm::core::testing::turnUntil([&] { return !answers.isEmpty(); }, 20'000));
        QTest::qWait(50);
        const QString said =
            saidOf(device.heard()) + u"; answered "_s + QString::fromStdString(codeOf(answers.constFirst()));
        QVERIFY2(codeOf(answers.constFirst()) == "dropped", qPrintable(said));
        QVERIFY2(device.heard().isEmpty() && device.lines() == 1, qPrintable(said));
    }

    void aLineIsHandedOnOnlyWhereItsAnswerKeepsIt_data()
    {
        QTest::addColumn<QByteArray>("root");
        QTest::addColumn<bool>("kept");
        QTest::newRow("kept") << wholeAnswer(200, "{}"_ba) << true;
        QTest::newRow("kept, no body") << "HTTP/1.1 204 X\r\n\r\n"_ba << true;
        QTest::newRow("kept, in pieces")
            << "HTTP/1.1 200 X\r\nTransfer-Encoding: chunked\r\n\r\n2\r\n{}\r\n0\r\n\r\n"_ba << true;
        QTest::newRow("HTTP/1.0") << "HTTP/1.0 200 X\r\nContent-Length: 2\r\n\r\n{}"_ba << false;
        QTest::newRow("HTTP/1.0 that says it keeps it")
            << "HTTP/1.0 200 X\r\nConnection: keep-alive\r\nContent-Length: 2\r\n\r\n{}"_ba << false;
        QTest::newRow("said to end, and it stands")
            << "HTTP/1.1 200 X\r\nConnection: close\r\nContent-Length: 2\r\n\r\n{}"_ba << false;
        QTest::newRow("said to end among other words, and it stands")
            << "HTTP/1.1 200 X\r\nConnection: Keep-Alive, Close\r\nContent-Length: 2\r\n\r\n{}"_ba << false;
    }

    void aLineIsHandedOnOnlyWhereItsAnswerKeepsIt()
    {
        // The line a root was read on carries what goes only on it (a password) where the root's answer keeps it:
        // HTTP/1.1, and no word that it ends. Otherwise, the line standing all the same, nothing of that goes; and
        // the next question that goes on any line goes on one made for it.
        QFETCH(QByteArray, root);
        QFETCH(bool, kept);
        SpeaksUnasked device([root](const SpeaksUnasked::Heard& question) {
            return question.path == "/redfish/v1/" ? root : wholeAnswer(200, "{}"_ba);
        });
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20'000, 20'000, 20'000}, inAHeader());
        asker.keepToOneConnection();
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s)));
        DeviceAsker::Ask post = asking("POST"_ba, u"/redfish/v1/SessionService/Sessions"_s);
        post.body = "{\"Password\": \"the-password\"}";
        post.bodyIs = "application/json"_ba;
        post.doesSomething = true;
        post.onItsLine = true;
        const auto sent = answerTo(asker, post);
        const QString said =
            saidOf(device.heard()) + u"; the password's question: "_s + QString::fromStdString(codeOf(sent));
        QVERIFY2(codeOf(sent) == (kept ? "ok" : DeviceAsker::lineMadeAnewCode), qPrintable(said));
        QVERIFY2(device.heard().size() == (kept ? 2 : 1) && device.lines() == 1, qPrintable(said));
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/look"_s)));
        QCOMPARE(device.heard().constLast().line, kept ? 1 : 2);
    }

    void aWholeAnswerOnALineOfItsOwnComesWholeUpToItsLimit_data()
    {
        QTest::addColumn<qsizetype>("size");
        // Sizes around the limit, and one piece of the line (Limits::largestFrameBytes: 64 KB) below it: an answer that
        // ended within a piece of its limit was held back there, the rest of it left with the line, and never whole
        // (a whole answer's reader takes nothing until it is whole, so that nothing freed the hold).
        constexpr qsizetype largest = qsizetype{300} * 1024;
        constexpr qsizetype piece = qsizetype{64} * 1024;
        QTest::newRow("two pieces under the limit") << largest - piece - piece / 2;
        QTest::newRow("a byte under a piece of the limit") << largest - piece;
        QTest::newRow("a piece under the limit") << largest - piece + 1;
        QTest::newRow("a byte and a piece of the limit") << largest - piece + 2;
        QTest::newRow("half a piece of the limit") << largest - piece / 2;
        QTest::newRow("a byte under the limit") << largest - 1;
        QTest::newRow("the limit") << largest;
        QTest::newRow("a byte over the limit") << largest + 1;
        QTest::newRow("a piece over the limit") << largest + piece;
    }

    void aWholeAnswerOnALineOfItsOwnComesWholeUpToItsLimit()
    {
        QFETCH(qsizetype, size);
        constexpr qsizetype largest = qsizetype{300} * 1024;
        StandIn device([size](const Asked&) { return Answered{200, QByteArray(size, 'x'), "text/plain"}; });
        device.keepsLines = true;
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{5000, 2000, 5000}, inAHeader());
        asker.keepToOneConnection();
        DeviceAsker::Ask question = asking("GET"_ba, u"/all"_s);
        question.largest = largest;
        const auto all = answerTo(asker, question);
        if (size <= largest) {
            QVERIFY2(all, qPrintable(u"the whole did not come: "_s + QString::fromStdString(codeOf(all))));
            QCOMPARE(all.value().body.size(), size);
            QCOMPARE(all.value().body, QByteArray(size, 'x'));
            // (And the line carries the next question.)
            const auto more = answerTo(asker, question);
            QVERIFY(more);
            QCOMPARE(device.lines, 1);
        } else {
            QCOMPARE(codeOf(all), std::string("dropped"));
        }
    }

    void inTheClearTheQuestionsOfAnAskerOfOneConnectionGoOneAfterTheOther()
    {
        // Asked at once, three questions of an asker held to one connection go on one, each behind the one before it as
        // Qt queued a question behind the one on its only connection (a KVM's keys held so are taken in their order),
        // and not each on a line of its own. (Over plain HTTP: the line is this program's own.)
        StandIn device([](const Asked&) {
            Answered said(200, "{}");
            said.afterMs = 300;
            return said;
        });
        device.keepsLines = true;
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20'000, 20'000, 20'000}, inAHeader());
        asker.keepToOneConnection();
        QList<int> answered;
        for (int one = 0; one < 3; ++one) {
            asker.send(asking("GET"_ba, u"/%1"_s.arg(one)), {},
                       [&answered, one](const base::Result<DeviceAsker::Reply>& reply) {
                           if (reply) {
                               answered.append(one);
                           }
                       });
        }
        QVERIFY(qkvm::core::testing::turnUntil([&device] { return !device.asked.isEmpty(); }, 20'000));
        QTest::qWait(150); // (not yet answered: nothing else has gone by then)
        QCOMPARE(device.asked.size(), 1);
        QVERIFY(qkvm::core::testing::turnUntil([&answered] { return answered.size() == 3; }, 20'000));
        QCOMPARE(answered, (QList<int>{0, 1, 2}));
        QCOMPARE(device.lines, 1);
        for (int one = 0; one < 3; ++one) {
            QCOMPARE(device.asked.at(one).path, "/" + QByteArray::number(one));
            QCOMPARE(device.asked.at(one).line, 1);
        }
    }

    void overHttpsTheQuestionsOfAnAskerOfOneConnectionGoOnOneInTheirOrder()
    {
        // Over HTTPS the line is Qt's, which keeps up to six to a device: an asker held to one connection has it keep
        // one, and two questions asked at once go on it, the second behind the first's answer (a question that goes
        // only on its line then finds no other connection open that nobody asked anything on).
        StandIn device(
            [](const Asked&) {
                Answered said(200, "{}");
                said.afterMs = 300;
                return said;
            },
            tls("first"));
        device.keepsLines = true;
        DeviceAsker::Where where = at(device.address());
        where.knownByCertificate = true;
        where.certificate = StandIn::certificateIn(tls("first").certificateFile).digest(QCryptographicHash::Sha256);
        DeviceAsker asker(where, DeviceAsker::Times{20'000, 20'000, 20'000}, inAHeader());
        asker.keepToOneConnection();
        QList<int> answered;
        for (int one = 0; one < 2; ++one) {
            asker.send(
                asking("GET"_ba, u"/%1"_s.arg(one)), {},
                [&answered, one](const base::Result<DeviceAsker::Reply>& reply) { answered.append(reply ? one : -1); });
        }
        QVERIFY(qkvm::core::testing::turnUntil([&answered] { return answered.size() == 2; }, 60'000));
        QCOMPARE(answered, (QList<int>{0, 1}));
        QCOMPARE(device.lines, 1);
        QCOMPARE(device.asked.size(), 2);
        for (int one = 0; one < 2; ++one) {
            QCOMPARE(device.asked.at(one).path, "/" + QByteArray::number(one));
            QCOMPARE(device.asked.at(one).line, 1);
        }
    }

    void inTheClearAQuestionAskedInAnAnswerGoesBehindThoseThatWait()
    {
        // The next question, asked as an answer comes, waits behind one asked before it.
        StandIn device([](const Asked&) {
            Answered said(200, "{}");
            said.afterMs = 100;
            return said;
        });
        device.keepsLines = true;
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20'000, 20'000, 20'000}, inAHeader());
        asker.keepToOneConnection();
        QList<QByteArray> answered;
        asker.send(asking("GET"_ba, u"/first"_s), {}, [&](const base::Result<DeviceAsker::Reply>&) {
            asker.send(asking("GET"_ba, u"/third"_s), {}, [&answered](const base::Result<DeviceAsker::Reply>& reply) {
                answered.append(reply ? "third"_ba : "third failed"_ba);
            });
        });
        asker.send(asking("GET"_ba, u"/second"_s), {}, [&answered](const base::Result<DeviceAsker::Reply>& reply) {
            answered.append(reply ? "second"_ba : "second failed"_ba);
        });
        QVERIFY(qkvm::core::testing::turnUntil([&answered] { return answered.size() == 2; }, 20'000));
        QCOMPARE(answered, (QList<QByteArray>{"second"_ba, "third"_ba}));
        QCOMPARE(device.lines, 1);
        QCOMPARE(device.asked.size(), 3);
        QCOMPARE(device.asked.at(1).path, "/second"_ba);
        QCOMPARE(device.asked.at(2).path, "/third"_ba);
    }

    void inTheClearAQuestionOnlyOnItsLineWaitsForThatLineOrIsNotSent_data()
    {
        QTest::addColumn<int>("how"); // the line after the answer before it: 0 goes on, 1 ended with it, 2 made anew
        QTest::newRow("the line goes on") << 0;
        QTest::newRow("the answer before it said its line ends") << 1;
        QTest::newRow("the line fell under the question before it, which was asked anew") << 2;
    }

    void inTheClearAQuestionOnlyOnItsLineWaitsForThatLineOrIsNotSent()
    {
        // Asked while another is out, a question that goes only on its line waits for the line the one it was asked
        // behind is on, and goes on no other: on the line that one ended on, or that one's question was asked anew on,
        // the answer before it was not read, and what it goes only for (a password, a key) goes nowhere.
        QFETCH(int, how);
        int tries = 0;
        StandIn device([how, &tries](const Asked& asked) {
            Answered said(200, "{}");
            said.afterMs = 200;
            if (asked.method == "GET") {
                if (how == 1) {
                    said.more = {"Connection: close"_ba};
                }
                if (how == 2) {
                    said.hangUp = ++tries == 1; // (its line falls under the first asking)
                }
            }
            return said;
        });
        device.keepsLines = true;
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20'000, 20'000, 20'000}, inAHeader());
        asker.keepToOneConnection();
        DeviceAsker::Ask post = asking("POST"_ba, u"/redfish/v1/SessionService/Sessions"_s);
        post.body = "{\"Password\": \"the-password\"}";
        post.bodyIs = "application/json"_ba;
        post.doesSomething = true;
        post.onItsLine = true;
        QList<std::string> answered;
        asker.send(asking("GET"_ba, u"/redfish/v1/"_s), {}, [&answered](const base::Result<DeviceAsker::Reply>& reply) {
            answered.append("root " + codeOf(reply));
        });
        asker.send(post, {}, [&answered](const base::Result<DeviceAsker::Reply>& reply) {
            answered.append("password " + codeOf(reply));
        });
        QVERIFY(qkvm::core::testing::turnUntil([&answered] { return answered.size() == 2; }, 20'000));
        QTest::qWait(200); // (for a line that would be made for it, which would come by now)
        QStringList heard;
        for (const Asked& one : std::as_const(device.asked)) {
            heard.append(u"%1 %2 on line %3"_s.arg(QString::fromLatin1(one.method), QString::fromLatin1(one.path))
                             .arg(one.line));
        }
        const QString said = heard.join(u"; "_s) + u"; answered: "_s +
                             QString::fromStdString(answered.value(0) + ", " + answered.value(1));
        QCOMPARE(answered.value(0), std::string("root ok"));
        if (how == 0) {
            QCOMPARE(answered.value(1), std::string("password ok"));
            const Asked& last = device.asked.constLast();
            QVERIFY2(device.lines == 1 && last.method == "POST" && last.line == 1, qPrintable(said));
            QCOMPARE(device.asked.constLast().body, post.body);
        } else {
            QCOMPARE(answered.value(1), "password " + std::string(DeviceAsker::lineMadeAnewCode));
            QCOMPARE(device.count("/redfish/v1/SessionService"), 0);
            QVERIFY2(std::ranges::none_of(device.asked, [](const Asked& one) { return one.method == "POST"; }),
                     qPrintable(said));
            QVERIFY2(device.lines == (how == 1 ? 1 : 2), qPrintable(said)); // (2: made for the GET asked anew)
        }
    }

    void aQuestionLetGoOfDoesNotHoldUpTheOnesBehindIt_data()
    {
        // Which is let go of, and how: 0 one that waits, aborted; 1 one that waits, deleted; 2 the one on the line,
        // deleted.
        QTest::addColumn<int>("how");
        QTest::newRow("one that waits, aborted") << 0;
        QTest::newRow("one that waits, deleted") << 1;
        QTest::newRow("the one on the line, deleted") << 2;
    }

    void aQuestionLetGoOfDoesNotHoldUpTheOnesBehindIt()
    {
        // The question on the line, or one that waits, let go of before it is answered: those behind it go on in their
        // turn all the same (where the one on the line went, on a line made anew).
        QFETCH(int, how);
        StandIn device([](const Asked&) {
            Answered said(200, "{}");
            said.afterMs = 300;
            return said;
        });
        device.keepsLines = true;
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20'000, 20'000, 20'000}, inAHeader());
        asker.keepToOneConnection();
        QList<QPointer<QNetworkReply>> replies;
        QList<int> answered;
        for (int one = 0; one < 3; ++one) {
            DeviceAsker::Ask question = asking("GET"_ba, u"/%1"_s.arg(one));
            question.handed = [&replies](QNetworkReply* reply) { replies.append(QPointer<QNetworkReply>(reply)); };
            asker.send(question, {}, [&answered, one](const base::Result<DeviceAsker::Reply>& reply) {
                if (reply) {
                    answered.append(one);
                }
            });
        }
        QCOMPARE(replies.size(), 3);
        QVERIFY(qkvm::core::testing::turnUntil([&device] { return !device.asked.isEmpty(); }, 20'000));
        QVERIFY(!replies.at(0).isNull() && !replies.at(1).isNull());
        const int gone = how == 2 ? 0 : 1;
        if (how == 0) {
            replies.at(gone)->abort();
        } else {
            replies.at(gone)->deleteLater();
        }
        QVERIFY(qkvm::core::testing::turnUntil([&answered] { return answered.size() == 2; }, 20'000));
        QList<int> expected{0, 1, 2};
        expected.removeAll(gone);
        QCOMPARE(answered, expected);
        QTest::qWait(100);
        QCOMPARE(device.asked.size(), how == 0 || how == 1 ? 2 : 3);
        QCOMPARE(device.asked.constLast().path, "/2"_ba);
        QCOMPARE(device.lines, how == 2 ? 2 : 1);
    }

    void aPatchOrADeleteIsNeverToldAsNotThereOnAGuess_data()
    {
        QTest::addColumn<QByteArray>("method");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QByteArray>("code");
        // Let in only after longer than being let in is given, which Qt's word that a question went comes a
        // moment after: a look is given up on as "unreachable" (it is a look); a change or a goodbye is
        // waited for, whatever its caller said of it, and is not told as not there while it may have gone.
        QTest::newRow("GET") << "GET"_ba << QByteArray() << "unreachable"_ba;
        QTest::newRow("PATCH") << "PATCH"_ba << R"({"IndicatorLED":"Lit"})"_ba << "ok"_ba;
        QTest::newRow("PUT") << "PUT"_ba << "ide2=none%2Cmedia%3Dcdrom"_ba << "ok"_ba;
        QTest::newRow("DELETE") << "DELETE"_ba << QByteArray() << "ok"_ba;
    }

    void aPatchOrADeleteIsNeverToldAsNotThereOnAGuess()
    {
        QFETCH(QByteArray, method);
        QFETCH(QByteArray, body);
        QFETCH(QByteArray, code);
        StandIn device([](const Asked&) { return Answered{204, {}}; }, tls("first"));
        QVERIFY(device.letInOnlyAfter(1200));
        DeviceAsker::Where where = at(device.address());
        where.knownByCertificate = true;
        where.certificate = StandIn::certificateIn(tls("first").certificateFile).digest(QCryptographicHash::Sha256);
        // (Ten seconds for the quiet: being let in is given that much more where Qt says nothing.)
        DeviceAsker asker(where, DeviceAsker::Times{400, 10'000, 3000}, inAHeader());
        DeviceAsker::Ask question = asking(method, u"/redfish/v1/Systems/Self"_s);
        question.body = body;
        question.bodyIs = "application/json"_ba;
        QCOMPARE(QByteArray::fromStdString(codeOf(answerTo(asker, question, "the-pass"_ba))), code);
    }

    void aLineThatWasLetInIsNeverToldAsNotThere_data()
    {
        QTest::addColumn<int>("afterMs");
        QTest::addColumn<QByteArray>("code");
        // Over HTTPS the two agreed on how to speak: the line was let in, whatever Qt says (or does not say) of the
        // question going out. Answered late: answered. Never answered: it may have been done, not "not there".
        QTest::newRow("answered after being let in is waited for") << 700 << "ok"_ba;
        QTest::newRow("never answered") << -1 << "timeout"_ba;
    }

    void aLineThatWasLetInIsNeverToldAsNotThere()
    {
        QFETCH(int, afterMs);
        QFETCH(QByteArray, code);
        StandIn device(
            [afterMs](const Asked&) {
                Answered late(200, "{}");
                late.afterMs = std::max(afterMs, 0);
                late.never = afterMs < 0;
                return late;
            },
            tls("first"));
        DeviceAsker::Where where = at(device.address());
        where.knownByCertificate = true;
        where.certificate = StandIn::certificateIn(tls("first").certificateFile).digest(QCryptographicHash::Sha256);
        // (Let in within 5 s: what is looked at is what is said of the question once the line is let in, not how soon
        // it is; on vm17 beside other jobs a TLS let-in took longer than 300 ms, and the row never answered was told
        // "unreachable". The quiet is 4 s: an answer after 700 ms is waited for, also on a PC that stands still
        // for a second or two meanwhile, and none is a timeout.)
        DeviceAsker asker(where, DeviceAsker::Times{5000, 4000, 300}, inAHeader());
        DeviceAsker::Ask login = asking("POST"_ba, u"/redfish/v1/SessionService/Sessions"_s);
        login.body = R"({"UserName":"admin","Password":"secret"})"_ba;
        login.bodyIs = "application/json"_ba;
        const base::Result<QNetworkReply*> out = asker.sendOut(login, {});
        QVERIFY(out);
        UnreportedSend unreported;
        out.value()->installEventFilter(&unreported);
        QSignalSpy over(out.value(), &QNetworkReply::finished);
        QVERIFY(over.wait(20000));
        const std::optional<base::Error> why = DeviceAsker::whyNoAnswer(out.value());
        QCOMPARE(why ? QByteArray::fromStdString(why->code) : "ok"_ba, code);
        out.value()->deleteLater();
    }

    void aQuestionToNobodyIsUnreachable_data()
    {
        QTest::addColumn<QByteArray>("method");
        QTest::addColumn<QByteArray>("body");
        // (Not a PATCH with nothing to send: of that one Qt does not say when it went, so it is not given up
        // on as one that was never let in, and Windows takes longer to say that nobody is there than such a
        // question is waited for. It is told as one that may have been done, as a POST with nothing is.)
        QTest::newRow("DELETE") << "DELETE"_ba << QByteArray();
        QTest::newRow("PATCH") << "PATCH"_ba << R"({"IndicatorLED":"Lit"})"_ba;
        QTest::newRow("PUT") << "PUT"_ba << "ide2=none%2Cmedia%3Dcdrom"_ba;
    }

    void anAnswerIsNotGatheredBeyondItsLimitWhereThisThreadIsHeldAsItIsAsked()
    {
        // Qt starts a GET from inside get(), and its own thread reads the answer, with no bound, as fast as it comes,
        // until the reply's bound reaches it by a word queued to it; and what it took before that it never counts
        // against the bound (Qt 6.12: QNetworkReplyHttpImpl, QHttpThreadDelegate). So the bound is told the reply the
        // moment it is made (sendOut). Held here at the first word said to the question after that (held_at.h), for
        // half a second, far longer than the line takes over 64 MB here, while a device answers with no length as fast
        // as the line takes it: what came to this program's end of its line and was taken off it stays within what the
        // answer may be, as much again in Qt's own thread and a read of what Windows holds at this end (over plain
        // HTTP, SPEC 8); and the answer is given up as too much. (With the bound told after that word, Qt's thread took
        // all 64 MB in meanwhile: outside review of 0.2.1.)
        Gush device(qint64{64} * 1024 * 1024);
        DeviceAsker asker(at(device.address()), quick(), "auth_token"_ba);
        DeviceAsker::Ask question = asking("GET"_ba, u"/gush"_s);
        question.largest = qsizetype{1024} * 1024;
        qint64 taken = -1;
        qint64 sentThen = -1;
        base::Result<DeviceAsker::Reply> answer = base::Error{"never", "not asked"};
        {
            const qkvm::core::testing::HeldAt held(QEvent::DynamicPropertyChange, u"/gush"_s, 500, [&] {
                const qkvm::core::testing::Socket end =
                    qkvm::core::testing::socketOfThisProgram(device.askedFrom(), device.port());
                taken = end == qkvm::core::testing::noSocket
                            ? -1
                            : qkvm::core::testing::takenOffAt(end) - Gush::head().size();
                sentThen = device.sent();
            });
            answer = answerTo(asker, question);
            QVERIFY(held.held);
        }
        const qint64 most = 2 * (question.largest + 1) + qint64{1024} * 1024;
        const QString said = u"taken off the line by the end of the hold: %1 (it may be %2), of %3 sent then"_s.arg(
            QString::number(taken), QString::number(most), QString::number(sentThen));
        qInfo().noquote() << said;
        QVERIFY2(taken >= 0, qPrintable(u"this program's end of the line was not found by then: "_s + said));
        QVERIFY2(taken <= most, qPrintable(said));
        QCOMPARE(codeOf(answer), std::string("dropped"));
        QCOMPARE(answer.error().message, std::string("The device sent far more data than this program accepts"));
    }

    void anAnswerToAQuestionWithABodyIsNotGatheredBeyondItsLimitWhileThisThreadIsBusy_data()
    {
        QTest::addColumn<QByteArray>("method");
        QTest::addColumn<bool>("streamed");
        QTest::addColumn<bool>("oneConnection");
        QTest::newRow("POST") << "POST"_ba << false << false;
        QTest::newRow("PATCH") << "PATCH"_ba << false << false;
        QTest::newRow("PUT") << "PUT"_ba << false << false;
        QTest::newRow("POST, its body read as it goes") << "POST"_ba << true << false;
        // (On the line of the program's own of an asker of one connection: what its thread and its socket hold.)
        QTest::newRow("POST, on one connection") << "POST"_ba << false << true;
    }

    void anAnswerToAQuestionWithABodyIsNotGatheredBeyondItsLimitWhileThisThreadIsBusy()
    {
        // A question that sends a body Qt starts a turn of the loop after it is made, and the bound said to its reply
        // before that reaches nobody, so that Qt's own thread read its answer without one (Qt 6.12: post() and
        // sendCustomRequest() queue _q_startOperation, and readBufferSizeChanged is connected to the thread's delegate
        // only in postRequest, whose delegate holds no bound until that word: outside review of 0.2.1). A device
        // that answers with no length, as fast as the line takes it, once this thread is busy elsewhere for two
        // seconds, as the interface may be: what this program takes off its line stays within what the answer may be
        // and a read of what Windows holds at this end (over plain HTTP, SPEC 8), and the answer is given up as too
        // much. (Without the bound, Qt's thread took in all 64 MB meanwhile.) What is counted is what Windows says came
        // to this program's end of the line and was taken off it (line_ends.h).
        QFETCH(QByteArray, method);
        QFETCH(bool, streamed);
        QFETCH(bool, oneConnection);
        Gush device(qint64{64} * 1024 * 1024, true);
        DeviceAsker asker(at(device.address()), quick(), "auth_token"_ba);
        if (oneConnection) {
            asker.keepToOneConnection();
        }
        DeviceAsker::Ask question = asking(method, u"/gush"_s);
        question.largest = qsizetype{1024} * 1024;
        question.bodyIs = "application/json"_ba;
        QBuffer body;
        body.setData(R"({"IndicatorLED":"Lit"})"_ba);
        if (streamed) {
            QVERIFY(body.open(QIODevice::ReadOnly));
            question.streamed = &body;
        } else {
            question.body = body.data();
        }
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(question, {}, [&](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        QVERIFY2(QTest::qWaitFor([&device] { return device.askedFrom() != 0; }, 20'000), "it was never asked");
        const qkvm::core::testing::Socket end =
            qkvm::core::testing::socketOfThisProgram(device.askedFrom(), device.port());
        QVERIFY2(end != qkvm::core::testing::noSocket, "this program's end of the line was not found");
        // The device answers only now, while this thread is busy, so that nothing of its answer is read here before.
        device.letGo();
        QThread::sleep(2);
        const qint64 taken = qkvm::core::testing::takenOffAt(end) - Gush::head().size();
        const qint64 sentThen = device.sent();
        QVERIFY(QTest::qWaitFor([&answers] { return !answers.isEmpty(); }, 20'000));
        const qint64 most = question.largest + 1 + qint64{1024} * 1024;
        const QString said = u"taken off the line: %1 (it may be %2), of %3 sent by then"_s.arg(
            QString::number(taken), QString::number(most), QString::number(sentThen));
        qInfo().noquote() << said;
        QVERIFY2(taken >= 0 && taken <= most, qPrintable(said));
        QCOMPARE(codeOf(answers.constFirst()), std::string("dropped"));
        QCOMPARE(answers.constFirst().error().message,
                 std::string("The device sent far more data than this program accepts"));
    }

    void aQuestionToNobodyIsUnreachable()
    {
        QFETCH(QByteArray, method);
        QFETCH(QByteArray, body);
        const NobodyThere nobody;
        DeviceAsker asker(at(nobody.address()), quick(), inAHeader());
        DeviceAsker::Ask question = asking(method, u"/redfish/v1/SessionService/Sessions/3"_s);
        question.body = body;
        question.bodyIs = "application/json"_ba;
        QCOMPARE(codeOf(answerTo(asker, question, "the-pass"_ba)), std::string("unreachable"));
    }

    // Held to one address (onlyTo: one its name was found at), every question goes there, whatever Windows finds the
    // name at, with the name and port of its address in its Host header; over HTTPS held to the certificate it is
    // known by as ever. An address no address of the web is written with is refused, and nothing changes.
    void aQuestionHeldToOneAddressGoesThereByItsName_data()
    {
        QTest::addColumn<bool>("https");
        QTest::newRow("plain HTTP") << false;
        QTest::newRow("HTTPS, known by its certificate") << true;
    }
    void aQuestionHeldToOneAddressGoesThereByItsName()
    {
        QFETCH(bool, https);
        const QHostAddress there(u"127.0.0.3"_s);
        const auto answer = [](const Asked&) { return Answered(200, "{}"); };
        const std::unique_ptr<StandIn> device =
            https ? std::make_unique<StandIn>(answer, tls("first")) : std::make_unique<StandIn>(answer);
        QVERIFY(device->alsoAt(there));
        const quint16 port = device->serverPort();
        DeviceAsker::Where where =
            at(QStringLiteral("%1://localhost:%2").arg(https ? u"https"_s : u"http"_s).arg(port));
        if (https) {
            where.knownByCertificate = true;
            where.certificate = StandIn::certificateIn(tls("first").certificateFile).digest(QCryptographicHash::Sha256);
        }
        // (One that cannot be held refuses every question after, to any address: H1 of docs/amt-design.md section 9.)
        for (const QHostAddress& none : {QHostAddress(u"fe80::1%1"_s), QHostAddress()}) {
            DeviceAsker refused(where, DeviceAsker::Times{5000, 5000, 1500}, "authToken"_ba);
            QCOMPARE(refused.onlyTo(none).error().code, std::string(DeviceAsker::heldToNoneCode));
            QCOMPARE(codeOf(answerTo(refused, asking("GET"_ba, u"/device"_s))),
                     std::string(DeviceAsker::heldToNoneCode));
            QCOMPARE(refused.onlyTo(there).error().code, std::string(DeviceAsker::heldToNoneCode));
        }
        QVERIFY(device->asked.isEmpty());
        DeviceAsker asker(where, DeviceAsker::Times{5000, 5000, 1500}, "authToken"_ba);
        QVERIFY(asker.onlyTo(there).ok());
        for (int twice = 0; twice < 2; ++twice) {
            const base::Result<DeviceAsker::Reply> reply =
                answerTo(asker, asking("GET"_ba, u"/device"_s), "the-session"_ba);
            QVERIFY2(reply, reply ? "" : reply.error().message.c_str());
        }
        QCOMPARE(device->asked.size(), qsizetype{2});
        for (const Asked& one : std::as_const(device->asked)) {
            QCOMPARE(one.at, there);
            QCOMPARE(one.headers.value("host"), "localhost:" + QByteArray::number(port));
            QCOMPARE(one.headers.value("cookie"), "authToken=the-session"_ba);
        }
        // Not held, it goes by its name, as Windows finds it.
        DeviceAsker byName(where, DeviceAsker::Times{5000, 5000, 1500}, "authToken"_ba);
        QVERIFY(answerTo(byName, asking("GET"_ba, u"/device"_s)));
        QCOMPARE(device->asked.constLast().at, QHostAddress(QHostAddress::LocalHost));
        QCOMPARE(device->asked.constLast().headers.value("host"), "localhost:" + QByteArray::number(port));
    }

    void anAnswerWithoutEndOverPlainHttpIsAskedAsEveryQuestionIs()
    {
        // On a line of this program's own (own_line_reply.h), and asked as Qt asks every other: to the one address it
        // is held to, by its name; with the session, the KVM asked not to pack its answer, and the headers it may
        // send; and its line ends with it. What it answers is read as Qt's reply reads it, and an abort is Qt's.
        const QHostAddress there(u"127.0.0.3"_s);
        StandIn device([](const Asked&) {
            Answered going(200, "--part\r\nfirst", "multipart/x-mixed-replace;boundary=part", {"X-Said: Twice"_ba});
            going.streams = true;
            return going;
        });
        QVERIFY(device.alsoAt(there));
        const quint16 port = device.serverPort();
        DeviceAsker asker(at(u"http://localhost:%1"_s.arg(port)), quick(), "auth_token"_ba);
        QVERIFY(asker.onlyTo(there).ok());
        DeviceAsker::Ask question;
        question.path = u"/streamer/stream"_s;
        question.query.addQueryItem(u"key"_s, u"a b"_s);
        question.endless = true;
        question.largest = qint64{1024} * 1024;
        question.sent = {{"Accept"_ba, "*/*"_ba}};
        const base::Result<QNetworkReply*> out = asker.sendOut(question, "pass1"_ba);
        QVERIFY(out);
        QNetworkReply* const reply = out.value();
        QSignalSpy told(reply, &QNetworkReply::metaDataChanged);
        QSignalSpy over(reply, &QNetworkReply::finished);
        QVERIFY(QTest::qWaitFor([&] { return reply->bytesAvailable() >= 13; }, 20'000));
        QCOMPARE(told.size(), 1);
        QCOMPARE(device.asked.size(), qsizetype{1});
        const Asked& asked = device.asked.constFirst();
        QCOMPARE(asked.at, there);
        QCOMPARE(asked.method, "GET"_ba);
        QCOMPARE(asked.path, "/streamer/stream?key=a%20b"_ba);
        QCOMPARE(asked.headers.value("host"), "localhost:" + QByteArray::number(port));
        QCOMPARE(asked.headers.value("cookie"), "auth_token=pass1"_ba);
        QCOMPARE(asked.headers.value("accept-encoding"), "identity"_ba);
        QCOMPARE(asked.headers.value("accept"), "*/*"_ba);
        QCOMPARE(asked.headers.value("connection"), "close"_ba);
        QVERIFY(reply->property("wentOut").toBool());
        QCOMPARE(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 200);
        QCOMPARE(reply->attribute(QNetworkRequest::HttpReasonPhraseAttribute).toByteArray(), "X"_ba);
        QCOMPARE(reply->rawHeader("content-type"), "multipart/x-mixed-replace;boundary=part"_ba);
        QCOMPARE(reply->rawHeader("x-said"), "Twice"_ba);
        QCOMPARE(reply->url().path(), u"/streamer/stream"_s);
        QCOMPARE(reply->read(5), "--par"_ba);
        QCOMPARE(reply->readAll(), "t\r\nfirst"_ba);
        QVERIFY(!reply->isFinished());
        QVERIFY(device.isStreaming());
        reply->abort();
        QCOMPARE(over.size(), 1);
        QVERIFY(reply->isFinished());
        QCOMPARE(reply->error(), QNetworkReply::OperationCanceledError);
        QVERIFY(!reply->isOpen());
        QTRY_VERIFY(!device.isStreaming());
        reply->abort(); // (a second time is nothing)
        QCOMPARE(over.size(), 1);
        reply->deleteLater();
    }

    void anAnswerWithoutEndOverPlainHttpHoldsNoMoreThanItMayAndReadsOn()
    {
        // What waits to be read of it is no more than its question says may wait (Ask::largest, its reply's
        // setReadBufferSize), however fast it comes and however long nobody reads it: the line takes nothing more
        // meanwhile, and the KVM is held back (own_line_reply.h). Read, it takes what came on, all of it in its order.
        // (A kvmd stream reads all there is each time, so this is the reply's own word, which nothing but this holds it
        // to.)
        StandIn device([](const Asked&) {
            Answered going(200, {}, "multipart/x-mixed-replace;boundary=part");
            going.streams = true;
            return going;
        });
        DeviceAsker asker(at(device.address()), quick(), "auth_token"_ba);
        DeviceAsker::Ask question;
        question.path = u"/streamer/stream"_s;
        question.endless = true;
        // (Two of the line's pieces, as a stream's 1 MB is: the reply holds the line where one more piece would not fit
        // beside what waits, so what waits is full once it is more than most less a piece.)
        constexpr qint64 aRead = DeviceAsker::endlessPieceBytes;
        constexpr qint64 most = 2 * aRead;
        question.largest = most;
        const base::Result<QNetworkReply*> out = asker.sendOut(question, "pass1"_ba);
        QVERIFY(out);
        QNetworkReply* const reply = out.value();
        QCOMPARE(reply->readBufferSize(), most);
        QVERIFY(QTest::qWaitFor([&device] { return device.isStreaming(); }, 20'000));
        QByteArray sent;
        for (int piece = 0; piece < 128; ++piece) {
            sent += QByteArray(qsizetype{64} * 1024, static_cast<char>('a' + piece % 26));
        }
        QVERIFY(device.sendMore(sent));
        QByteArray read;
        qint64 mostWaiting = 0;
        while (read.size() < sent.size()) {
            // Until what waits is as much as it may be, or all that was sent is there; and then a while longer, the
            // loop turning all the while, for more to come where it would.
            const bool came = QTest::qWaitFor(
                [&] {
                    return reply->bytesAvailable() > most - aRead ||
                           read.size() + reply->bytesAvailable() >= sent.size();
                },
                20'000);
            QVERIFY2(came, qPrintable(u"it did not read on: %1 of %2 read"_s.arg(read.size()).arg(sent.size())));
            static_cast<void>(QTest::qWaitFor([] { return false; }, 100)); // (the loop turned for that long)
            mostWaiting = std::max(mostWaiting, reply->bytesAvailable());
            read += reply->readAll();
        }
        QVERIFY2(mostWaiting <= most, qPrintable(u"%1 waited to be read, of %2 it may"_s.arg(mostWaiting).arg(most)));
        QVERIFY(read == sent);
        QVERIFY(!reply->isFinished());
        reply->abort();
        reply->deleteLater();
    }

    void anAnswerWithoutEndToNobodyIsUnreachable()
    {
        // Over plain HTTP on a line of the program's own: one that came about to nothing is one that did not come
        // about, as Qt says it of its own (ConnectionRefusedError), whatever the time it had for it; and is told as a
        // device that is not there. (The time to be let in is long here, so that it is Windows' word, which comes after
        // a second or two at a port of this PC's where nothing listens, and not the limit's.)
        const NobodyThere nobody;
        DeviceAsker asker(at(nobody.address()), DeviceAsker::Times{30'000, 1500, 1500}, "auth_token"_ba);
        DeviceAsker::Ask question;
        question.path = u"/streamer/stream"_s;
        question.endless = true;
        question.largest = qint64{1024} * 1024;
        const base::Result<QNetworkReply*> out = asker.sendOut(question, "pass1"_ba);
        QVERIFY(out);
        QNetworkReply* const reply = out.value();
        QVERIFY2(QTest::qWaitFor([reply] { return reply->isFinished(); }, 25'000), "Windows never said");
        QCOMPARE(reply->error(), QNetworkReply::ConnectionRefusedError);
        const std::optional<base::Error> why = DeviceAsker::whyNoAnswer(reply);
        QCOMPARE(why.value_or(base::Error{"answered", "it answered"}).code, std::string("unreachable"));
        reply->deleteLater();
    }

    void anAnswerWithoutEndOverPlainHttpIsReadAsQtReadsIt_data()
    {
        // The line of this program's own reads HTTP itself (own_line_reply.h): what a server may say, and Qt reads, it
        // reads as Qt does. (Each answer goes behind a "100 Continue", which is passed over, so that its head is as it
        // stands here.) Where Qt is lax it is stricter, and ends the answer (SPEC 8; test_core_kvmd_stream's
        // whatIsNoAnswerOfHttpAsThisProgramReadsItEndsIt).
        QTest::addColumn<QByteArray>("said");
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("told"); // what the answer's X-Said reads
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<bool>("whole"); // the answer is over, and no more of it is read
        QTest::newRow("a head whose lines end in LF alone")
            << "HTTP/1.1 200 OK\nContent-Type: text/plain\nX-Said: one\n\nfirst"_ba << 200 << "one"_ba << "first"_ba
            << false;
        QTest::newRow("a header folded onto the next line")
            << "HTTP/1.1 200 OK\r\nX-Said: one\r\n two\r\n\r\nfirst"_ba << 200 << "one two"_ba << "first"_ba << false;
        QTest::newRow("a header said twice") << "HTTP/1.1 200 OK\r\nX-Said: one\r\nX-Said: two\r\n\r\nfirst"_ba << 200
                                             << "one, two"_ba << "first"_ba << false;
        // (On the line above it: the second X-Said, and not the X-Other said last before it.)
        QTest::newRow("a header said twice, the second folded")
            << "HTTP/1.1 200 OK\r\nX-Said: one\r\nX-Other: other\r\nX-Said: two\r\n three\r\n\r\nfirst"_ba << 200
            << "one, two three"_ba << "first"_ba << false;
        QTest::newRow("nothing after 204")
            << "HTTP/1.1 204 No Content\r\nX-Said: one\r\n\r\nfirst"_ba << 204 << "one"_ba << QByteArray() << true;
        QTest::newRow("nothing after 304")
            << "HTTP/1.1 304 Not Modified\r\nX-Said: one\r\n\r\nfirst"_ba << 304 << "one"_ba << QByteArray() << true;
    }

    void anAnswerWithoutEndOverPlainHttpIsReadAsQtReadsIt()
    {
        QFETCH(QByteArray, said);
        QFETCH(int, status);
        QFETCH(QByteArray, told);
        QFETCH(QByteArray, body);
        QFETCH(bool, whole);
        StandIn device([said](const Asked&) {
            Answered going(100, said, "text/plain");
            going.reason = "Continue";
            going.streams = true;
            return going;
        });
        DeviceAsker asker(at(device.address()), quick(), "auth_token"_ba);
        DeviceAsker::Ask question;
        question.path = u"/streamer/stream"_s;
        question.endless = true;
        question.largest = qint64{1024} * 1024;
        const base::Result<QNetworkReply*> out = asker.sendOut(question, "pass1"_ba);
        QVERIFY(out);
        QNetworkReply* const reply = out.value();
        QSignalSpy headed(reply, &QNetworkReply::metaDataChanged);
        QVERIFY(QTest::qWaitFor(
            [&] { return whole ? reply->isFinished() : reply->bytesAvailable() >= body.size() && !headed.isEmpty(); },
            20'000));
        QCOMPARE(headed.size(), 1);
        QCOMPARE(reply->error(), QNetworkReply::NoError);
        QCOMPARE(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), status);
        QCOMPARE(reply->rawHeader("x-said"), told);
        QCOMPARE(reply->readAll(), body);
        QCOMPARE(reply->isFinished(), whole);
        if (whole) {
            // (Nothing that came after it is read, then or later.)
            QTest::qWait(200);
            QCOMPARE(reply->bytesAvailable(), qint64{0});
        }
        reply->abort();
        reply->deleteLater();
    }

    void anAnswerWithoutEndIsAskedOnALineOfItsOwnInTheClearAlone()
    {
        // Its line is given the address alone (own_line_reply.cpp, lineTo), and no certificate a device is known by:
        // over TLS it would trust what Windows trusts, and not the device's own. So it goes nowhere but in the clear
        // (as DeviceAsker asks it): asked to go to an https address, it asks nothing, and says, a turn of the loop
        // later, that no line came about, as Qt says it of a line that did not.
        StandIn device(
            [](const Asked&) {
                Answered going(200, "first", "text/plain");
                going.streams = true;
                return going;
            },
            tls("first"));
        const QUrl there(device.address());
        QCOMPARE(there.scheme(), u"https"_s);
        OwnLineReply reply(OwnLineReply::Asked{there, there, "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n"_ba, {}},
                           nullptr);
        QSignalSpy over(&reply, &QNetworkReply::finished);
        QVERIFY(over.isEmpty());
        QVERIFY(over.wait(20'000));
        QCOMPARE(reply.error(), QNetworkReply::ConnectionRefusedError);
        QTest::qWait(200);
        QVERIFY(device.asked.isEmpty());
        QCOMPARE(over.size(), 1);
    }

    // A question that goes out by a time (Ask::outBy: keys after the read of a KVM's switch, the web's
    // KEYS_AFTER_READ; the outside review of 0.2.1), past it before it is handed over: nothing goes, no line is made.
    void aQuestionPastItsTimeIsNotSent()
    {
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        DeviceAsker asker(at(device.address()), quick(), "auth_token"_ba);
        DeviceAsker::Ask keys = keysFor(QDeadlineTimer(0));
        QCOMPARE(codeOf(answerTo(asker, keys)), std::string(DeviceAsker::tooLateCode));
        QTest::qWait(300);
        QCOMPARE(device.asked.size(), 0);
        QCOMPARE(device.lines, 0);
    }

    void whatNobodyWantsAnyMoreGoesOnNoLineThatIsMadeForIt_data()
    {
        QTest::addColumn<bool>("https");
        QTest::addColumn<bool>("wordHad");
        QTest::addColumn<bool>("wanted");
        QTest::newRow("HTTPS, Qt's word of that line had") << true << true << false;
        QTest::newRow("HTTPS, that word not had") << true << false << false;
        QTest::newRow("HTTPS, wanted yet") << true << true << true;
        QTest::newRow("plain HTTP") << false << true << false;
        QTest::newRow("plain HTTP, wanted yet") << false << true << true;
    }

    // Whom a question is for goes while the line made for it is not let in yet (Ask::wantedBy: a box's sign-in, and
    // Cancel; a-6 of the recheck of 0.6.0): it is let go of there and then, and nothing of it goes once that line is
    // let in; or, over HTTPS, where Qt's word that such a line is being made was not had, it is stopped as the two
    // agree on how to speak. Wanted yet, it goes, however late that is.
    void whatNobodyWantsAnyMoreGoesOnNoLineThatIsMadeForIt()
    {
        QFETCH(const bool, https);
        QFETCH(const bool, wordHad);
        QFETCH(const bool, wanted);
        const auto answer = [](const Asked&) { return Answered{200, "{}"}; };
        const auto device = https ? std::make_unique<StandIn>(answer, tls("first"))
                                  : std::make_unique<StandIn>(answer, heldInTheClear());
        QVERIFY(device->isListening());
        auto asker = std::make_unique<DeviceAsker>(whereOf(*device, https), DeviceAsker::Times{60'000, 60'000, 60'000},
                                                   "auth_token"_ba);
        if (https) {
            device->door()->holdsThem = true;
        } else {
            device->holdCallers(true);
        }
        auto whoever = std::make_unique<QObject>();
        DeviceAsker::Ask question = asking("POST"_ba, u"/api/auth/login"_s);
        question.body = "user=admin"_ba;
        question.bodyIs = "application/x-www-form-urlencoded"_ba;
        question.doesSomething = true;
        question.wantedBy = whoever.get();
        UnheardLine unheard;
        bool saidToBeMade = false;
        question.handed = [&](QNetworkReply* reply) {
            if (!wordHad) {
                reply->installEventFilter(&unheard);
            }
            connect(reply, &QNetworkReply::socketStartedConnecting, reply, [&saidToBeMade] { saidToBeMade = true; });
        };
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker->send(question, {},
                    [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        const auto isBeingMade = [&] { return !https || (device->door()->atTheDoor() > 0 && saidToBeMade); };
        QVERIFY(qkvm::core::testing::turnUntil(isBeingMade, 60'000));
        if (!wanted) {
            whoever.reset();
        }
        if (!wanted && wordHad) {
            // (Its line waits yet.)
            QVERIFY(qkvm::core::testing::turnUntil([&] { return !answers.isEmpty(); }, 60'000));
        }
        if (https) {
            device->door()->holdsThem = false;
            device->door()->letThemIn();
        } else {
            device->holdCallers(false);
        }
        QVERIFY(qkvm::core::testing::turnUntil([&] { return !answers.isEmpty(); }, 60'000));
        QCOMPARE(codeOf(answers.constFirst()), std::string(wanted ? "ok" : DeviceAsker::notWantedCode));
        asker.reset();
        QVERIFY(qkvm::core::testing::turnUntil(
            [&] { return https ? device->door()->callersThere() == 0 : device->linesThere() == 0; }, 60'000));
        QCOMPARE(device->count("/api/auth/login"), wanted ? 1 : 0);
    }

    void whatNobodyWantsAnyMoreGoesOnTheLineKeptOnlyWhereItHadGone_data()
    {
        QTest::addColumn<bool>("https");
        QTest::addColumn<bool>("had");
        QTest::newRow("HTTPS, before Qt starts it") << true << false;
        QTest::newRow("HTTPS, gone by then") << true << true;
        QTest::newRow("plain HTTP, before it is said") << false << false;
        QTest::newRow("plain HTTP, gone by then") << false << true;
    }

    // ...and on a line that is open it does not go either, up to where it is given to that line. What had gone by then
    // cannot be called back: it is not told as one that never went, and its answer is waited for.
    void whatNobodyWantsAnyMoreGoesOnTheLineKeptOnlyWhereItHadGone()
    {
        QFETCH(const bool, https);
        QFETCH(const bool, had);
        const auto answer = [](const Asked&) { return Answered{200, "{}"}; };
        const auto device = https ? std::make_unique<StandIn>(answer, tls("first")) : std::make_unique<StandIn>(answer);
        device->keepsLines = true;
        DeviceAsker asker(whereOf(*device, https), DeviceAsker::Times{60'000, 60'000, 60'000}, "auth_token"_ba);
        if (!https) {
            asker.keepToOneConnection();
        }
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/auth/check"_s), {}, 60'000));
        auto whoever = std::make_unique<QObject>();
        DeviceAsker::Ask question = asking("POST"_ba, u"/api/auth/login"_s);
        question.body = "user=admin"_ba;
        question.bodyIs = "application/x-www-form-urlencoded"_ba;
        question.doesSomething = true;
        question.wantedBy = whoever.get();
        if (had) {
            device->beforeAnswer = [&whoever] { whoever.reset(); };
        }
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(question, {},
                   [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        if (!had) {
            whoever.reset();
        }
        QVERIFY(qkvm::core::testing::turnUntil([&] { return !answers.isEmpty(); }, 60'000));
        QCOMPARE(codeOf(answers.constFirst()), std::string(had ? "ok" : DeviceAsker::notWantedCode));
        device->beforeAnswer = {};
        // (A question behind it, on whichever line: by its answer the one before would have come.)
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/auth/check"_s), {}, 60'000));
        QCOMPARE(device->count("/api/auth/login"), had ? 1 : 0);
    }

    // ...nor where it was said to a line over plain HTTP that ended before any of it went, and is to be said once more
    // to one made for it: whom it was for went in between.
    void whatNobodyWantsAnyMoreIsNotSaidASecondTime_data()
    {
        QTest::addColumn<bool>("wanted");
        QTest::newRow("wanted yet") << true;
        QTest::newRow("wanted no more") << false;
    }
    void whatNobodyWantsAnyMoreIsNotSaidASecondTime()
    {
        QFETCH(const bool, wanted);
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this asker's alone)
        SpeaksUnasked device([](const SpeaksUnasked::Heard&) { return wholeAnswer(200, "{}"_ba); }, {}, false, true);
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{60'000, 60'000, 60'000}, inAHeader());
        asker.keepToOneConnection();
        const auto aside = std::make_shared<Aside>();
        const auto noMore = qScopeGuard([aside] {
            qkvm::core::lines::beforeALook({});
            aside->on.release(100);
        });
        auto whoever = std::make_unique<QObject>();
        bool held = false;
        bool said = false;
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(asking("GET"_ba, u"/redfish/v1/"_s), {}, [&](const base::Result<DeviceAsker::Reply>&) {
            qkvm::core::lines::beforeALook([aside](const void* message) {
                if (!qkvm::core::testing::saysThatItEnded(message)) {
                    return false;
                }
                aside->waitHere();
                return true;
            });
            device.endTheLine();
            held = aside->there.tryAcquire(1, 60'000);
            DeviceAsker::Ask question = keysFor(QDeadlineTimer(QDeadlineTimer::Forever));
            question.wantedBy = whoever.get();
            question.handed = [&said](QNetworkReply* reply) {
                connect(reply, &QNetworkReply::requestSent, reply, [&said] { said = true; });
            };
            asker.send(question, {},
                       [&answers](base::Result<DeviceAsker::Reply> answer) { answers.append(std::move(answer)); });
        });
        QVERIFY(qkvm::core::testing::turnUntil([&] { return said; }, 60'000));
        QVERIFY2(held, "the line's thread was not put aside: it hung");
        if (!wanted) {
            whoever.reset();
        }
        QVERIFY(answers.isEmpty());
        aside->on.release();
        QVERIFY(qkvm::core::testing::turnUntil([&] { return !answers.isEmpty(); }, 60'000));
        QCOMPARE(codeOf(answers.constFirst()), std::string(wanted ? "ok" : DeviceAsker::notWantedCode));
        QCOMPARE(device.heard().size(), wanted ? 2 : 1);
    }

    // ...nor where nobody wanted it by the time it was asked: no line is made for it. And an answer without end is not
    // fit to be sent so, as one by a time is not (anAnswerWithoutEndByATimeIsNotFitToBeSent).
    void whatNobodyWantsAsItIsAskedMakesNoLine()
    {
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        DeviceAsker asker(at(device.address()), quick(), "auth_token"_ba);
        auto whoever = std::make_unique<QObject>();
        DeviceAsker::Ask question = asking("GET"_ba, u"/api/auth/check"_s);
        question.wantedBy = whoever.get();
        question.endless = true;
        QCOMPARE(codeOf(answerTo(asker, question)), std::string("invalid"));
        question.endless = false;
        whoever.reset();
        QCOMPARE(codeOf(answerTo(asker, question)), std::string(DeviceAsker::notWantedCode));
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/auth/check"_s), {}, 60'000));
        QCOMPARE(device.lines, 1);
        QCOMPARE(device.asked.size(), 1);
    }

    void aQuestionForATimeGoesOnTheLineKeptOrOnOneMadeForItInTime_data()
    {
        QTest::addColumn<bool>("https");
        QTest::addColumn<QString>("lines");
        for (const bool https : {false, true}) {
            for (const QString& lines : {u"kept"_s, u"closed saying so"_s, u"closed without a word"_s}) {
                QTest::addRow("%s, %s", https ? "HTTPS" : "plain HTTP", qPrintable(lines)) << https << lines;
            }
        }
    }

    // On the line kept it goes at once, and is never let go of for its time, however late its answer comes (here long
    // after); where the line before was closed, saying so or not, it goes on one made for it and let in in time.
    void aQuestionForATimeGoesOnTheLineKeptOrOnOneMadeForItInTime()
    {
        QFETCH(bool, https);
        QFETCH(QString, lines);
        const bool kept = lines == u"kept"_s;
        const bool silently = lines == u"closed without a word"_s;
        const auto answer = [](const Asked& asked) {
            Answered said(200, "{}");
            said.afterMs = asked.method == "POST" ? 1500 : 0;
            return said;
        };
        const auto device = https ? std::make_unique<StandIn>(answer, tls("first")) : std::make_unique<StandIn>(answer);
        device->keepsLines = kept;
        device->closesSilently = silently;
        DeviceAsker asker(whereOf(*device, https), DeviceAsker::Times{20000, 20000, 20000}, "auth_token"_ba);
        if (!https) {
            // (As the keys' asker is over plain HTTP: the line the read came on is a line of this program's own, kept
            // for the question after it: KvmdDevice::keysFor.)
            asker.keepToOneConnection();
        }
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/switch"_s), {}, 90000));
        QElapsedTimer watch;
        watch.start();
        const auto sent = answerTo(asker, keysFor(QDeadlineTimer(kept ? 300 : 10'000, Qt::PreciseTimer)), {}, 90000);
        const LostWithItsLine::Line line{.tls = https, .tookMs = watch.elapsed(), .itsTimeMs = 20000};
        if (silently && !sent && m_lost.beginsAnew("dropped", sent.error(), device->count("/api/hid/"), line)) {
            aQuestionForATimeGoesOnTheLineKeptOrOnOneMadeForItInTime();
            return;
        }
        QCOMPARE(codeOf(sent), std::string("ok"));
        QCOMPARE(device->count("/api/hid/"), 1);
        QCOMPARE(device->asked.size(), 2);
        QCOMPARE(device->asked.at(1).line == device->asked.at(0).line, kept);
    }

    void overHttpsALineAgreedOnAfterItsTimeCarriesNothing_data()
    {
        QTest::addColumn<bool>("wordHad");
        QTest::newRow("Qt's word of a line made for it had") << true;
        QTest::newRow("that word not had") << false;
    }

    // Over HTTPS, a line made for it that the two agree on after its time carries nothing of it: it is let go of at its
    // time where Qt said that a line is being made for it, and stopped where they agree, before a byte goes, where
    // that word was not had (as it comes a moment after the line began).
    void overHttpsALineAgreedOnAfterItsTimeCarriesNothing()
    {
        QFETCH(bool, wordHad);
        StandIn device([](const Asked&) { return Answered{200, "{}"}; }, tls("first"));
        DeviceAsker asker(whereOf(device, true), DeviceAsker::Times{20000, 20000, 20000}, "auth_token"_ba);
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/switch"_s), {}, 90000));
        QVERIFY(device.letInOnlyAfter(2000));
        const base::Result<QNetworkReply*> out = asker.sendOut(keysFor(QDeadlineTimer(400, Qt::PreciseTimer)), {});
        QVERIFY(out);
        UnheardLine unheard;
        if (!wordHad) {
            out.value()->installEventFilter(&unheard);
        }
        QSignalSpy over(out.value(), &QNetworkReply::finished);
        QElapsedTimer since;
        since.start();
        QVERIFY(over.wait(20000));
        const std::optional<base::Error> why = DeviceAsker::whyNoAnswer(out.value());
        QCOMPARE(why ? why->code : std::string("ok"), std::string(DeviceAsker::tooLateCode));
        if (wordHad) {
            QVERIFY2(since.elapsed() < 1500, qPrintable(u"let go of after %1 ms"_s.arg(since.elapsed())));
        }
        QTest::qWait(1000);
        QCOMPARE(device.count("/api/hid/"), 0);
        out.value()->deleteLater();
    }

    // ...and one agreed on in its time carries it, and its answer is waited for, however late (here after its time).
    void overHttpsALineAgreedOnInItsTimeIsWaitedForHoweverLateItsAnswer()
    {
        StandIn device(
            [](const Asked& asked) {
                Answered said(200, "{}");
                said.afterMs = asked.method == "POST" ? 4000 : 0;
                return said;
            },
            tls("first"));
        DeviceAsker asker(whereOf(device, true), DeviceAsker::Times{20000, 20000, 20000}, "auth_token"_ba);
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/switch"_s), {}, 90000));
        QCOMPARE(codeOf(answerTo(asker, keysFor(QDeadlineTimer(2500, Qt::PreciseTimer)), {}, 90000)),
                 std::string("ok"));
        QCOMPARE(device.count("/api/hid/"), 1);
        QVERIFY(device.asked.at(1).line != device.asked.at(0).line);
    }

    void overPlainHttpALineNotLetInInItsTimeCarriesNothingAndOneLetInIsWaitedFor_data()
    {
        QTest::addColumn<QString>("how");
        QTest::addColumn<QByteArray>("code");
        QTest::addColumn<int>("arrived");
        QTest::newRow("let in late") << u"let in late"_s << QByteArray(DeviceAsker::tooLateCode) << 0;
        QTest::newRow("let in at once, answered late") << u"answered late"_s << "ok"_ba << 1;
        QTest::newRow("with a body, answered late") << u"with a body"_s << "ok"_ba << 1;
    }

    // Over plain HTTP it goes on a line of this program's own (Ask::outBy), whose own thread looks at its time where it
    // goes out: a line made for it that is not let in by its time is let go of then, and nothing of it went ("too
    // late", as over HTTPS); one let in in time carried it, and its answer is waited for, however late, with a body or
    // without. (Before: let in late, it was let go of and "may have gone"; let in at once and answered late, the same,
    // though it had gone.)
    void overPlainHttpALineNotLetInInItsTimeCarriesNothingAndOneLetInIsWaitedFor()
    {
        QFETCH(QString, how);
        QFETCH(QByteArray, code);
        QFETCH(int, arrived);
        const auto answer = [](const Asked& asked) {
            Answered said(200, "{}");
            said.afterMs = asked.method == "POST" ? 1500 : 0;
            return said;
        };
        StandIn device(answer, heldInTheClear());
        QVERIFY(device.isListening());
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20000, 20000, 20000}, "auth_token"_ba);
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/switch"_s), {}, 90000));
        if (how == u"let in late"_s) {
            device.holdCallers(true);
            QTimer::singleShot(2500, &device, [&device] { device.holdCallers(false); });
        }
        DeviceAsker::Ask keys = keysFor(QDeadlineTimer(400, Qt::PreciseTimer));
        if (how == u"with a body"_s) {
            keys.path = u"/api/hid/print"_s;
            keys.body = "ls"_ba;
            keys.bodyIs = "text/plain"_ba;
        }
        QElapsedTimer since;
        since.start();
        const auto sent = answerTo(asker, keys, {}, 90000);
        QCOMPARE(QByteArray::fromStdString(codeOf(sent)), code);
        if (code != "ok"_ba) {
            QVERIFY2(since.elapsed() < 1300, qPrintable(u"let go of after %1 ms"_s.arg(since.elapsed())));
        }
        QTest::qWait(3000 - static_cast<int>(std::min<qint64>(since.elapsed(), 3000)));
        QCOMPARE(device.count("/api/hid/"), arrived);
    }

    // Over HTTPS, Qt's word that a line is being made for it comes a moment after the line began: where it comes after
    // its time (said here by the case, of a question on the line kept, whose time the asker judged as of a line kept),
    // it is let go of then, as at its time, before the two agree on how to speak.
    void aWordOfALineMadeForItAfterItsTimeLetsItGoThen()
    {
        StandIn device(
            [](const Asked& asked) {
                Answered said(200, "{}");
                said.afterMs = asked.method == "POST" ? 3000 : 0;
                return said;
            },
            tls("first"));
        device.keepsLines = true;
        DeviceAsker asker(whereOf(device, true), DeviceAsker::Times{20000, 20000, 20000}, "auth_token"_ba);
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/switch"_s), {}, 90000));
        const base::Result<QNetworkReply*> out = asker.sendOut(keysFor(QDeadlineTimer(300, Qt::PreciseTimer)), {});
        QVERIFY(out);
        QNetworkReply* const reply = out.value();
        QTest::qWait(800);
        QVERIFY(!reply->isFinished());
        QSignalSpy over(reply, &QNetworkReply::finished);
        emit reply->socketStartedConnecting();
        QVERIFY(over.count() == 1 || over.wait(1000));
        const std::optional<base::Error> why = DeviceAsker::whyNoAnswer(reply);
        QCOMPARE(why ? why->code : std::string("ok"), std::string(DeviceAsker::tooLateCode));
        reply->deleteLater();
    }

    void overHttpsOnTheLineKeptKeysQtWouldStartPastTheirTimeAreNotSent_data()
    {
        QTest::addColumn<bool>("held");
        QTest::newRow("this thread held across their time") << true;
        QTest::newRow("not held") << false;
    }

    // Over HTTPS, on the line kept, keys (a POST, which Qt starts a turn of this thread's loop after it was made) whose
    // time is over by that turn, this thread held across it as a busy interface may be: Qt does not start them, and
    // nothing of them goes ("too late"). Not held, they go. (Red before: Qt started them after their time, on the line
    // kept, and they went, answered "done": the outside review of 0.2.1, 1.1.)
    void overHttpsOnTheLineKeptKeysQtWouldStartPastTheirTimeAreNotSent()
    {
        QFETCH(bool, held);
        StandIn device([](const Asked&) { return Answered{200, "{}"}; }, tls("first"));
        device.keepsLines = true;
        DeviceAsker asker(whereOf(device, true), DeviceAsker::Times{20000, 20000, 20000}, "auth_token"_ba);
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/switch"_s), {}, 90000));
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(keysFor(QDeadlineTimer(held ? 300 : 10'000, Qt::PreciseTimer)), {},
                   [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        if (held) {
            QThread::msleep(900);
        }
        QVERIFY(QTest::qWaitFor([&answers] { return !answers.isEmpty(); }, 20000));
        QCOMPARE(codeOf(answers.constFirst()), std::string(held ? DeviceAsker::tooLateCode : "ok"));
        QTest::qWait(1000);
        QCOMPARE(device.count("/api/hid/"), held ? 0 : 1);
        QCOMPARE(device.asked.size(), held ? 1 : 2);
        // On the connection kept, and none made: that is what this case holds (the outside re-check of 0.2.1, n1.6: it
        // counted the requests alone, and counted the same where the keys had gone on a new connection).
        QCOMPARE(device.lines, 1);
        if (!held) {
            QCOMPARE(device.asked.at(1).line, device.asked.at(0).line);
        }
    }

    void overHttpsWhatGoesByATimeWaitsBehindNoOtherQuestion_data()
    {
        QTest::addColumn<QByteArray>("body");
        QTest::newRow("sends nothing") << QByteArray();
        QTest::newRow("sends a body") << "what is typed"_ba;
    }

    // Over HTTPS, six questions of this asker's held by the device, as many as Qt has out to one at a time. What goes
    // by a time (what follows a read of a KVM's switch, say) goes all the same, on a line made for it alone. (Before
    // 0.6.1 it waited behind the six in Qt, and went as one of them was answered, however long after its time, told as
    // done: another computer may be on screen by then.)
    void overHttpsWhatGoesByATimeWaitsBehindNoOtherQuestion()
    {
        QFETCH(const QByteArray, body);
        const auto held = std::make_shared<std::atomic<bool>>(true);
        StandIn device(
            [held](const Asked& asked) {
                Answered said(200, "{}");
                if (asked.path.startsWith("/api/streamer/snapshot")) {
                    said.held = held;
                }
                return said;
            },
            tls("first"));
        device.keepsLines = true;
        DeviceAsker asker(whereOf(device, true), DeviceAsker::Times{20000, 60000, 60000}, "auth_token"_ba);
        int pictures = 0;
        for (int one = 0; one < 6; ++one) {
            asker.send(asking("GET"_ba, u"/api/streamer/snapshot"_s), {},
                       [&pictures](const base::Result<DeviceAsker::Reply>& reply) { pictures += reply ? 1 : 0; });
        }
        QTRY_COMPARE_WITH_TIMEOUT(device.count("/api/streamer/snapshot"), 6, 60'000);
        const auto within = [&body](int ms) {
            DeviceAsker::Ask what = keysFor(QDeadlineTimer(ms, Qt::PreciseTimer));
            what.body = body;
            what.bodyIs = "text/plain"_ba;
            return what;
        };
        QCOMPARE(codeOf(answerTo(asker, within(10'000), {}, 30'000)), std::string("ok"));
        QCOMPARE(device.count("/api/hid/"), 1);
        QCOMPARE(device.asked.constLast().body, body);
        QCOMPARE(pictures, 0);
        held->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(pictures, 6, 60'000);
        QCOMPARE(device.count("/api/hid/"), 1);
        // With fewer out it goes on a line that is there, and has no new one to wait for.
        QCOMPARE(codeOf(answerTo(asker, within(10'000), {}, 90000)), std::string("ok"));
        QCOMPARE(device.count("/api/hid/"), 2);
        QCOMPARE(device.lines, 7);
    }

    void overHttpsWhatGoesByATimeIsLookedAtInTheLastWaitThereIs_data()
    {
        QTest::addColumn<bool>("oneConnection");
        QTest::addColumn<QByteArray>("body");
        QTest::newRow("the line made for it does not come up in time, it sends nothing") << false << QByteArray();
        QTest::newRow("the line made for it does not come up in time, it sends a body") << false << "a body"_ba;
        QTest::newRow("behind a question on the asker's one line") << true << "a body"_ba;
    }

    // Over HTTPS, what goes by a time held past it in the last wait there is: the line made for it to come up, or, of
    // an asker of one connection, the answer to the question before it on that one. It is let go of at its time, "too
    // late", and nothing of it goes when that wait is over after all. (Before 0.6.1 each of the three went as a
    // question before it was answered, and was told as done.)
    void overHttpsWhatGoesByATimeIsLookedAtInTheLastWaitThereIs()
    {
        QFETCH(const bool, oneConnection);
        QFETCH(const QByteArray, body);
        const auto held = std::make_shared<std::atomic<bool>>(true);
        StandIn device(
            [held](const Asked& asked) {
                Answered said(200, "{}");
                if (asked.path.startsWith("/api/streamer/snapshot")) {
                    said.held = held;
                }
                return said;
            },
            tls("first"));
        device.keepsLines = true;
        SlowWay way;
        way.to = device.serverPort();
        DeviceAsker::Where where = whereOf(device, true);
        where.address = QUrl(way.address());
        DeviceAsker asker(where, DeviceAsker::Times{20000, 60000, 60000}, "auth_token"_ba);
        if (oneConnection) {
            asker.keepToOneConnection();
        }
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/switch"_s), {}, 90000));
        const int before = oneConnection ? 1 : 6;
        int pictures = 0;
        for (int one = 0; one < before; ++one) {
            asker.send(asking("GET"_ba, u"/api/streamer/snapshot"_s), {},
                       [&pictures](const base::Result<DeviceAsker::Reply>& reply) { pictures += reply ? 1 : 0; });
        }
        QTRY_COMPARE_WITH_TIMEOUT(device.count("/api/streamer/snapshot"), before, 60'000);
        way.holds = true; // (whoever calls from now on)
        DeviceAsker::Ask what = keysFor(QDeadlineTimer(1500, Qt::PreciseTimer));
        what.body = body;
        what.bodyIs = "text/plain"_ba;
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(what, {}, [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        QElapsedTimer sinceAsked;
        sinceAsked.start();
        QTRY_VERIFY_WITH_TIMEOUT(!answers.isEmpty() || sinceAsked.elapsed() > 4000, 30'000);
        const bool toldInTime = !answers.isEmpty(); // (at its time, not once that wait is over)
        QCOMPARE(pictures, 0);
        way.letThrough();
        held->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(answers.size(), 1, 60'000);
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/switch"_s), {}, 90000));
        QTest::qWait(500);
        QCOMPARE(device.count("/api/hid/"), 0);
        QCOMPARE(codeOf(answers.constFirst()), std::string(DeviceAsker::tooLateCode));
        QVERIFY(toldInTime);
        // One in its time goes, whole, and once.
        what.outBy = QDeadlineTimer(30'000, Qt::PreciseTimer);
        QCOMPARE(codeOf(answerTo(asker, what, {}, 90000)), std::string("ok"));
        QCOMPARE(device.count("/api/hid/"), 1);
        QCOMPARE(device.asked.constLast().body, body);
    }

    void overHttpsWhatSendsNothingAndGoesByATimeGoesOnNoLineThatComesFreeForIt_data()
    {
        QTest::addColumn<bool>("anotherWaits");
        QTest::newRow("another question waits for a line before it, and one comes free after its time") << true;
        QTest::newRow("a line comes free in its time, and the answer comes after it") << false;
    }

    // Over HTTPS, one question of this asker's held by the device, on the one line it has, and no other line comes up.
    // What goes by a time and sends nothing (an image's connect, a press) has a line made for it alone all the same: Qt
    // says neither which line it goes on nor whether it went. (Before, with fewer than six out: behind another question
    // that waited for a line, it went as the first line came free, after its time, and was told as done; and where that
    // line came free in its time, it went there, and was told as one that never went once its time was over. The one
    // reading of 0.6.1's last part, M1 and M2.)
    void overHttpsWhatSendsNothingAndGoesByATimeGoesOnNoLineThatComesFreeForIt()
    {
        QFETCH(const bool, anotherWaits);
        const auto held = std::make_shared<std::atomic<bool>>(true);
        StandIn device(
            [held](const Asked& asked) {
                Answered said(200, "{}");
                if (asked.path.startsWith("/api/streamer/snapshot")) {
                    said.held = held;
                }
                said.afterMs = asked.method == "POST" ? 3000 : 0;
                return said;
            },
            tls("first"));
        device.keepsLines = true;
        SlowWay way;
        way.to = device.serverPort();
        DeviceAsker::Where where = whereOf(device, true);
        where.address = QUrl(way.address());
        DeviceAsker asker(where, DeviceAsker::Times{20000, 60000, 60000}, "auth_token"_ba);
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/switch"_s), {}, 90000));
        asker.send(asking("GET"_ba, u"/api/streamer/snapshot"_s), {}, [](const base::Result<DeviceAsker::Reply>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(device.count("/api/streamer/snapshot"), 1, 60'000);
        QCOMPARE(device.lines, 1);
        way.holds = true; // (whoever calls from now on)
        if (anotherWaits) {
            asker.send(asking("GET"_ba, u"/api/info"_s), {}, [](const base::Result<DeviceAsker::Reply>&) {});
        }
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(keysFor(QDeadlineTimer(1500, Qt::PreciseTimer)), {},
                   [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        QTest::qWait(anotherWaits ? 2500 : 200);
        held->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(answers.size(), 1, 60'000);
        way.letThrough();
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/switch"_s), {}, 90000));
        QTest::qWait(500);
        const QString what = u"it came to the device %1 times, and was told %2"_s.arg(
            QString::number(device.count("/api/hid/")), QString::fromStdString(codeOf(answers.constFirst())));
        QVERIFY2(device.count("/api/hid/") == 0, qPrintable(what));
        QVERIFY2(codeOf(answers.constFirst()) == DeviceAsker::tooLateCode, qPrintable(what));
        // With nothing out it goes on the line that is open.
        const int lines = device.lines;
        QCOMPARE(codeOf(answerTo(asker, keysFor(QDeadlineTimer(30'000, Qt::PreciseTimer)), {}, 90000)),
                 std::string("ok"));
        QCOMPARE(device.count("/api/hid/"), 1);
        QCOMPARE(device.lines, lines);
    }

    void overHttpsWhatIsSeenNotToHaveGoneIsNotSaidToHaveGone_data()
    {
        QTest::addColumn<QByteArray>("body");
        QTest::newRow("it sends nothing") << QByteArray();
        QTest::newRow("it sends a body") << "a body"_ba;
    }

    // Over HTTPS, the line made for it alone ends before the two agreed on how to speak: nothing of it went, and that
    // is what is said. (Before: "dropped", as of one that may have been done, and a power board was left alone for it.)
    void overHttpsWhatIsSeenNotToHaveGoneIsNotSaidToHaveGone()
    {
        QFETCH(const QByteArray, body);
        const auto held = std::make_shared<std::atomic<bool>>(true);
        StandIn device(
            [held](const Asked& asked) {
                Answered said(200, "{}");
                if (asked.path.startsWith("/api/streamer/snapshot")) {
                    said.held = held;
                }
                return said;
            },
            tls("first"));
        device.keepsLines = true;
        SlowWay way;
        way.to = device.serverPort();
        DeviceAsker::Where where = whereOf(device, true);
        where.address = QUrl(way.address());
        DeviceAsker asker(where, DeviceAsker::Times{20000, 60000, 60000}, "auth_token"_ba);
        for (int one = 0; one < 6; ++one) {
            asker.send(asking("GET"_ba, u"/api/streamer/snapshot"_s), {},
                       [](const base::Result<DeviceAsker::Reply>&) {});
        }
        QTRY_COMPARE_WITH_TIMEOUT(device.count("/api/streamer/snapshot"), 6, 60'000);
        way.holds = true;
        DeviceAsker::Ask what = keysFor(QDeadlineTimer(30'000, Qt::PreciseTimer));
        what.body = body;
        what.bodyIs = "text/plain"_ba;
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(what, {}, [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        QTRY_COMPARE_WITH_TIMEOUT(way.waiting(), 1, 20'000);
        QTest::qWait(300); // (what it says first has come)
        way.cutOff();
        QTRY_COMPARE_WITH_TIMEOUT(answers.size(), 1, 20'000);
        QCOMPARE(codeOf(answers.constFirst()), std::string("unreachable"));
        QCOMPARE(device.count("/api/hid/"), 0);
        held->store(false);
    }

    void overHttpsWhatGoesByATimeIsOnTheWireAsAnyOtherQuestionIs_data()
    {
        QTest::addColumn<QByteArray>("method");
        QTest::newRow("POST") << "POST"_ba;
        QTest::newRow("PATCH") << "PATCH"_ba;
    }

    // On one connection. Small servers, a controller's among them, read what comes in their own ways, so that what is
    // held to a time is sent in the very pieces any other question is: the same head to the letter, and as many TLS
    // records of the same lengths in the same order.
    void overHttpsWhatGoesByATimeIsOnTheWireAsAnyOtherQuestionIs()
    {
        QFETCH(const QByteArray, method);
        StandIn device([](const Asked&) { return Answered{200, "{}"}; }, tls("first"));
        device.keepsLines = true;
        QByteArray plain;
        device.hearsTheHead = [&plain](const QByteArray& head) { plain = head; };
        SlowWay way;
        way.to = device.serverPort();
        DeviceAsker::Where where = whereOf(device, true);
        where.address = QUrl(way.address());
        DeviceAsker asker(where, DeviceAsker::Times{20000, 60000, 60000}, "auth_token"_ba);
        asker.keepToOneConnection();
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1"_s), {}, 90000));
        QByteArray wire;
        way.hears = [&wire](const QByteArray& piece) { wire += piece; };
        // (Each TLS record says its length in the fourth and fifth of its first five bytes.)
        const auto records = [&wire] {
            QStringList lengths;
            for (qsizetype at = 0; at + 5 <= wire.size();) {
                const int length = static_cast<uchar>(wire.at(at + 3)) * 256 + static_cast<uchar>(wire.at(at + 4));
                lengths.append(u"%1 of kind %2"_s.arg(length).arg(static_cast<uchar>(wire.at(at))));
                at += 5 + length;
            }
            return lengths.join(u", "_s);
        };
        QHash<bool, QHash<QString, int>> shapes; // (of one by a time, and of any other)
        QHash<bool, QByteArray> heads;
        for (int one = 0; one < 40; ++one) {
            const bool byATime = one % 2 == 1;
            wire.clear();
            DeviceAsker::Ask what = asking(method, u"/redfish/v1/Systems/1/Actions/ComputerSystem.Reset"_s);
            what.body = R"({"ResetType":"ForceRestart"})"_ba;
            what.bodyIs = "application/json"_ba;
            what.doesSomething = true;
            if (byATime) {
                what.outBy = QDeadlineTimer(30'000, Qt::PreciseTimer);
            }
            QCOMPARE(codeOf(answerTo(asker, what, {}, 90000)), std::string("ok"));
            QCOMPARE(device.asked.constLast().body, what.body);
            ++shapes[byATime][records()];
            heads[byATime] = plain;
        }
        QCOMPARE(device.lines, 1);
        const QHash<QString, int> ofATime = shapes.value(true);
        for (auto shape = ofATime.cbegin(); shape != ofATime.cend(); ++shape) {
            qInfo().noquote() << "WIRE" << method << "by a time" << shape.value() << "of 20:" << shape.key();
        }
        QCOMPARE(heads.value(true), heads.value(false));
        QCOMPARE(shapes.value(true), shapes.value(false));
    }

    // The forced order of the outside review of 0.2.1: over plain HTTP, this thread busy across a question's time
    // while Windows lets the line made for it in (the device's server takes callers in its own backlog). Qt's own
    // thread wrote it then, after its time, and it was answered "done" or "may have gone"; on a line of this program's
    // own its time is looked at where it goes out, and none of it goes: "too late", nothing at the device.
    void overPlainHttpNothingGoesPastItsTimeWhileThisThreadIsBusyAcrossIt()
    {
        StandIn device([](const Asked&) { return Answered{200, "{}"}; }); // (its lines end with each answer)
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20000, 20000, 20000}, "auth_token"_ba);
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/api/switch"_s), {}, 90000));
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(keysFor(QDeadlineTimer(300, Qt::PreciseTimer)), {},
                   [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        QThread::msleep(900);
        QVERIFY(QTest::qWaitFor([&answers] { return !answers.isEmpty(); }, 20000));
        QCOMPARE(codeOf(answers.constFirst()), std::string(DeviceAsker::tooLateCode));
        QTest::qWait(1000);
        QCOMPARE(device.count("/api/hid/"), 0);
    }

    // What a device says on a line of the program's own before it is asked is not an answer to the question, and where
    // the question's bytes were not given its socket by then, none of it goes (as on a line handed on: what comes as
    // the question is said, the thread that would write it held; the outside review of 0.2.1): the line is cut, under
    // the lock that thread gives it under. The device here speaks first; the line's thread is held before it has the
    // question to give (this thread stands still while the line connects and the device speaks). Before: "ok" of a
    // question nothing of which was sent. It is told by a word of its own: the line was let in in time, so that it came
    // too late was not why (the outside review of 0.2.1).
    void whatADeviceSaysBeforeItIsAskedIsNoAnswerToTheQuestion()
    {
        SpeaksFirst device("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}"_ba);
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20000, 20000, 20000}, "auth_token"_ba);
        QList<base::Result<DeviceAsker::Reply>> answers;
        asker.send(keysFor(QDeadlineTimer(15'000, Qt::PreciseTimer)), {},
                   [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        // (On the line's own thread: it connects, and the device speaks.)
        QThread::msleep(500);
        LinesHeld held;
        QVERIFY(held.hold());
        QVERIFY(QTest::qWaitFor([&answers] { return !answers.isEmpty(); }, 20000));
        held.letGo();
        QCOMPARE(codeOf(answers.constFirst()), std::string(DeviceAsker::spokeFirstCode));
        QTest::qWait(500);
        QCOMPARE(device.heard(), QByteArray());
    }

    // An answer without end that goes by a time is not fit to be sent: its line of the program's own would never be let
    // go of at that time (the outside review of 0.2.1).
    void anAnswerWithoutEndByATimeIsNotFitToBeSent()
    {
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        DeviceAsker asker(at(device.address()), quick(), "auth_token"_ba);
        DeviceAsker::Ask endless = asking("GET"_ba, u"/api/streamer/stream"_s);
        endless.endless = true;
        endless.outBy = QDeadlineTimer(10'000);
        QCOMPARE(codeOf(answerTo(asker, endless)), std::string("invalid"));
        QTest::qWait(300);
        QCOMPARE(device.lines, 0);
    }

    void anEndlessAnswerThatGoesOnlyOnItsLineIsNotFitToBeSent_data()
    {
        QTest::addColumn<bool>("held"); // the asker is held to one connection
        QTest::newRow("held to one connection") << true;
        QTest::newRow("not held") << false;
    }

    // The outside re-check of 0.2.1, n1.2: an answer without end is read on a line of this program's own, which is
    // made for it, never the line kept; one that also goes only on its line (Ask::onItsLine) would have gone on a new
    // connection, past the rule that holds it to the one before. Refused, nothing sent, and no line made, held or not.
    void anEndlessAnswerThatGoesOnlyOnItsLineIsNotFitToBeSent()
    {
        QFETCH(bool, held);
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        DeviceAsker asker(at(device.address()), quick(), "auth_token"_ba);
        if (held) {
            asker.keepToOneConnection();
        }
        DeviceAsker::Ask both = asking("GET"_ba, u"/api/streamer/stream"_s);
        both.endless = true;
        both.onItsLine = true;
        QCOMPARE(codeOf(answerTo(asker, both)), std::string("invalid"));
        QTest::qWait(300);
        QCOMPARE(device.lines, 0);
        QCOMPARE(device.count("/api/streamer/stream"), 0);
    }

    // The outside re-check of 0.2.1, n1.5: a question larger than a line of this program's own takes to wait to be sent
    // (DeviceLine::Limits::mostUnsentBytes, 64 KB) is refused whole, before the line kept is touched: it was said to
    // that line, which took nothing, and then asked anew on a second connection that could carry it no better. Nothing
    // goes, no second line is made, and the line kept is still the next question's.
    void aQuestionLargerThanALineTakesIsRefusedAndTheLineKeptIsLeftAlone()
    {
        StandIn device([](const Asked&) { return Answered{200, "{}"}; });
        device.keepsLines = true;
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{5000, 5000, 5000}, inAHeader());
        asker.keepToOneConnection();
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1/"_s)));
        DeviceAsker::Ask large = asking("POST"_ba, u"/redfish/v1/Systems/1/Actions"_s);
        large.doesSomething = true;
        large.body = QByteArray(qsizetype{80} * 1024, 'x');
        large.bodyIs = "application/octet-stream"_ba;
        QCOMPARE(codeOf(answerTo(asker, large)), std::string("invalid"));
        QTest::qWait(300);
        QCOMPARE(device.lines, 1);
        QCOMPARE(device.count("/redfish/v1/Systems/1/Actions"), 0);
        // The line kept is the next question's.
        QVERIFY(answerTo(asker, asking("GET"_ba, u"/redfish/v1/Systems"_s)));
        QCOMPARE(device.lines, 1);
        QCOMPARE(device.count("/redfish/v1/Systems"), 1);
    }

    void questionsOfAnAskerHeldToOneConnectionGoOnOne_data()
    {
        QTest::addColumn<bool>("held");
        QTest::newRow("held to one") << true;
        QTest::newRow("not held") << false;
    }

    // Held to one connection (keepToOneConnection), two questions asked at once go on one, the second after the first;
    // not held, Qt makes a second connection for the second (the outside review of 0.2.1).
    void questionsOfAnAskerHeldToOneConnectionGoOnOne()
    {
        QFETCH(bool, held);
        StandIn device([](const Asked&) {
            Answered said(200, "{}");
            said.afterMs = 400;
            return said;
        });
        device.keepsLines = true;
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{20000, 20000, 20000}, "auth_token"_ba);
        if (held) {
            asker.keepToOneConnection();
        }
        QList<base::Result<DeviceAsker::Reply>> answers;
        for (const QString& path : {u"/api/streamer"_s, u"/api/switch"_s}) {
            asker.send(asking("GET"_ba, path), {},
                       [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); });
        }
        QVERIFY(QTest::qWaitFor([&answers] { return answers.size() == 2; }, 20000));
        QVERIFY(answers.at(0) && answers.at(1));
        QCOMPARE(device.asked.size(), 2);
        QCOMPARE(device.asked.at(0).line == device.asked.at(1).line, held);
        QCOMPARE(device.lines, held ? 1 : 2);
    }

    // The second re-check of the outside review of 0.2.1, n1.8: the stand-in's hook for after an answer was called
    // after one flush, with the rest of a large answer still in its socket; the hold a case starts there began before
    // the caller had the last of it. Called now once nothing of the answer waits to leave. Looked at with a socket that
    // says how much waits in it (Windows takes a whole large answer of one write at once, so that no real socket is
    // made to hold any by a test that a slow PC cannot make wrong), and the hook has not been called while it does.
    void theStandInsHookForAfterAnAnswerWaitsUntilNothingOfTheAnswerIsLeftToLeave()
    {
        SocketThatHolds clear;
        int atOnce = 0;
        StandIn::afterTheAnswerLeft(&clear, [&atOnce] { ++atOnce; });
        QCOMPARE(atOnce, 1); // (where nothing waits: at once, as it was)
        SocketThatHolds line;
        line.left = 100'000;
        int called = 0;
        StandIn::afterTheAnswerLeft(&line, [&called] { ++called; });
        QTest::qWait(300);
        QCOMPARE(called, 0);
        line.left = 10;
        QTest::qWait(100);
        QCOMPARE(called, 0);
        // (What Windows took is what the socket says it wrote.)
        line.left = 0;
        emit line.bytesWritten(100'000);
        QVERIFY(QTest::qWaitFor([&called] { return called > 0; }, 20000));
        QTest::qWait(100);
        QCOMPARE(called, 1); // (once)
    }

    // The sixth re-check of the outside review of 0.2.1, n1.8: a queue that is empty because the line was aborted, or
    // failed, and threw away what it held, is no answer that left: the hook is not called for it. Seen with a socket
    // whose queue empties with no word of its writing, as an aborted one's does. (Before: the empty queue was taken for
    // an answer that reached Windows.)
    void theStandInsHookForAfterAnAnswerIsNotToldOfAnAnswerThatWasThrownAway()
    {
        SocketThatHolds line;
        line.left = 100'000;
        int called = 0;
        StandIn::afterTheAnswerLeft(&line, [&called] { ++called; });
        QTest::qWait(100);
        QCOMPARE(called, 0);
        line.left = 0; // (thrown away: nothing was written)
        QTest::qWait(400);
        QCOMPARE(called, 0);
        // ...and a queue that was written in part, and the rest thrown away, is none either.
        SocketThatHolds partly;
        partly.left = 100'000;
        StandIn::afterTheAnswerLeft(&partly, [&called] { ++called; });
        emit partly.bytesWritten(60'000);
        partly.left = 0;
        QTest::qWait(400);
        QCOMPARE(called, 0);
    }

    // The seventh re-check of the outside review of 0.2.1, n1.8: a TLS socket holds what it encrypted apart from what
    // waits to be encrypted, and an abort of it says no error at all, so that its empty queue was taken for an answer
    // that left. Counted as it says it wrote (encryptedBytesWritten, which is more than the plain bytes that waited,
    // for the records' own bytes); a queue emptied with none of it is not an answer that left, and one that failed in
    // the flush itself, in its own breath, is none either.
    void theStandInsHookForAfterAnAnswerCountsWhatATlsSocketWroteToo_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("aborted: the queue is empty, and nothing was written") << 0;
        QTest::newRow("written, as the socket says") << 1;
        QTest::newRow("written in part, the rest thrown away") << 2;
        QTest::newRow("the flush itself failed") << 3;
    }

    void theStandInsHookForAfterAnAnswerCountsWhatATlsSocketWroteToo()
    {
        QFETCH(int, how);
        SocketThatHoldsOverTls line;
        line.left = 100'000;
        if (how == 3) {
            // (The second look at its queue is the one right after the flush.)
            line.failsAtLook = 2;
        }
        int called = 0;
        StandIn::afterTheAnswerLeft(&line, [&called] { ++called; });
        if (how == 2) {
            emit line.encryptedBytesWritten(60'000);
        }
        QTest::qWait(100);
        QCOMPARE(called, 0);
        line.left = 0;
        if (how == 1) {
            // (The bytes of the records are more than the ones that waited.)
            emit line.encryptedBytesWritten(100'000 + 29);
            QVERIFY(QTest::qWaitFor([&called] { return called > 0; }, 20'000));
        }
        QTest::qWait(400);
        QCOMPARE(called, how == 1 ? 1 : 0);
    }

    // The third re-check of the outside review of 0.2.1, t1.8: the hook was read from the stand-in where the answer was
    // written, so that an answer that was held or slow to leave told whatever hook stood by then, a later question's,
    // or none. The hook of an answer is the one that stood as the answer was made, called once, whatever is installed
    // or taken away while that answer is held; and the one installed for the next question is that question's alone.
    void aStandInsHookIsToldByTheAnswerItWasInstalledForAndNoOther()
    {
        const auto gate = std::make_shared<std::atomic<bool>>(true);
        StandIn device([gate](const Asked& asked) {
            Answered answer(200, "{}");
            if (asked.path == "/first") {
                answer.held = gate;
            }
            return answer;
        });
        int first = 0;
        int second = 0;
        device.afterAnswer = [&first] { ++first; };
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{5000, 5000, 5000}, inAHeader());
        QList<base::Result<DeviceAsker::Reply>> answers;
        const auto answered = [&answers](base::Result<DeviceAsker::Reply> reply) { answers.append(std::move(reply)); };
        asker.send(asking("GET"_ba, u"/first"_s), {}, answered);
        QVERIFY(QTest::qWaitFor([&device] { return !device.asked.isEmpty(); }, 20000));
        // (Held at the stand-in: the next question's hook is installed while the first answer is not yet written.)
        device.afterAnswer = [&second] { ++second; };
        gate->store(false);
        QVERIFY(QTest::qWaitFor([&answers] { return answers.size() == 1; }, 20000));
        QVERIFY(QTest::qWaitFor([&first] { return first > 0; }, 20000));
        QCOMPARE(first, 1);
        QCOMPARE(second, 0);
        asker.send(asking("GET"_ba, u"/second"_s), {}, answered);
        QVERIFY(QTest::qWaitFor([&answers] { return answers.size() == 2; }, 20000));
        QVERIFY(QTest::qWaitFor([&second] { return second > 0; }, 20000));
        QCOMPARE(first, 1);
        QCOMPARE(second, 1);
        // Taken away while an answer is held, a hook is still told by it.
        gate->store(true);
        device.afterAnswer = [&first] { ++first; };
        asker.send(asking("GET"_ba, u"/first"_s), {}, answered);
        QVERIFY(QTest::qWaitFor([&device] { return device.asked.size() == 3; }, 20000));
        device.afterAnswer = nullptr;
        gate->store(false);
        QVERIFY(QTest::qWaitFor([&answers] { return answers.size() == 3; }, 20000));
        QVERIFY(QTest::qWaitFor([&first] { return first > 1; }, 20000));
        QCOMPARE(first, 2);
        QCOMPARE(second, 1);
    }

    // The fourth re-check of the outside review of 0.2.1, u1.6: the hook was copied at each answer, so that a hook with
    // state of its own (a counter it holds by value) began again at each: it is the one that was installed that is
    // called, answer after answer.
    void aStandInsHookWithStateOfItsOwnGoesOnFromOneAnswerToTheNext()
    {
        StandIn device([](const Asked&) { return Answered(200, "{}"); });
        QList<int> counted;
        device.afterAnswer = [&counted, calls = 0]() mutable { counted.append(++calls); };
        DeviceAsker asker(at(device.address()), DeviceAsker::Times{5000, 5000, 5000}, inAHeader());
        int answers = 0;
        const auto answered = [&answers](const base::Result<DeviceAsker::Reply>&) { ++answers; };
        for (int one = 1; one <= 3; ++one) {
            asker.send(asking("GET"_ba, u"/one"_s), {}, answered);
            QVERIFY(QTest::qWaitFor([&] { return answers == one && counted.size() == one; }, 20000));
        }
        QCOMPARE(counted, (QList<int>{1, 2, 3}));
    }
};

QTEST_GUILESS_MAIN(TestDeviceAsker)
#include "test_device_asker.moc"
