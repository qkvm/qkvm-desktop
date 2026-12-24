#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslServer>
#include <QSslSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUrl>

#include <qkvm/core/device_line.h>
#include <qkvm/core/tls.h>
#include <qkvm/core/video_diagnostics.h>

#include "line_threads.h"

#include <winsock2.h>

using namespace Qt::StringLiterals;
using qkvm::core::DeviceLine;

namespace {

// The tests' certificate "first", which a device's line over TLS is known by here.
QString firstCertificate()
{
    return QStringLiteral(QKVM_TESTDATA "/tls/first.crt");
}
QString firstKey()
{
    return QStringLiteral(QKVM_TESTDATA "/tls/first.key");
}
QByteArray firstsSha256()
{
    const QList<QSslCertificate> chain = QSslCertificate::fromPath(firstCertificate(), QSsl::Pem);
    return chain.isEmpty() ? QByteArray() : chain.first().digest(QCryptographicHash::Sha256);
}

// A device's line made by hand, for what one that speaks WebSocket properly cannot be made to do: it
// takes the asking, answers it with "you are in" and whatever a test puts beside that, and sends what a
// test gives it as WebSocket messages. In the clear, or over TLS (with the certificate "first") where asked.
class HandMadeLine : public QObject {
public:
    explicit HandMadeLine(bool overTls = false) : m_overTls(overTls)
    {
        if (overTls) {
            // (Windows' own TLS, as the program's: chosen before the server is made, which would take Qt's own pick.)
            static_cast<void>(qkvm::core::useWindowsOwnTls());
            auto server = std::make_unique<QSslServer>();
            QSslConfiguration configuration = QSslConfiguration::defaultConfiguration();
            configuration.setLocalCertificateChain(QSslCertificate::fromPath(firstCertificate(), QSsl::Pem));
            QFile key(firstKey());
            if (key.open(QIODevice::ReadOnly)) {
                configuration.setPrivateKey(QSslKey(key.readAll(), QSsl::Rsa, QSsl::Pem));
            }
            server->setSslConfiguration(configuration);
            m_server = std::move(server);
        } else {
            m_server = std::make_unique<QTcpServer>();
        }
        m_server->listen(QHostAddress::LocalHost);
        const auto take = [this] {
            while (QTcpSocket* line = m_server->nextPendingConnection()) {
                m_line = line;
                connect(line, &QTcpSocket::readyRead, this, [this, line] { hear(line); });
                connect(line, &QTcpSocket::disconnected, this, [this, line] {
                    hear(line);
                    m_ended = true;
                });
                if (auto* const tls = qobject_cast<QSslSocket*>(line)) {
                    connect(tls, &QSslSocket::encryptedBytesWritten, this,
                            [this](qint64 written) { m_hiddenWritten += written; });
                }
            }
        };
        // (Over TLS a line is pending once its handshake is over.)
        if (overTls) {
            connect(m_server.get(), &QTcpServer::pendingConnectionAvailable, this, take);
        } else {
            connect(m_server.get(), &QTcpServer::newConnection, this, take);
        }
    }

    // What stands beside "you are in" and its mark.
    QByteArray besides = "Upgrade: websocket\r\nConnection: Upgrade\r\n";
    // What it answers the asking with instead of "you are in", where set.
    QByteArray instead;
    // The asking, as it came.
    QByteArray asking;

    QUrl address() const
    {
        return QUrl(u"%1://127.0.0.1:%2"_s.arg(m_overTls ? u"https"_s : u"http"_s).arg(m_server->serverPort()));
    }

    // One whole message, of text (0x81) or of bytes (0x82), of up to 65535 bytes.
    void send(char kind, const QByteArray& message)
    {
        QByteArray frame;
        frame.append(kind);
        if (message.size() < 126) {
            frame.append(static_cast<char>(message.size()));
        } else {
            frame.append(static_cast<char>(126));
            frame.append(static_cast<char>((message.size() >> 8) & 0xFF));
            frame.append(static_cast<char>(message.size() & 0xFF));
        }
        if (m_line != nullptr) {
            m_line->write(frame + message);
        }
    }

    // What it sent that has not left for the line yet (Windows took the rest). (Over TLS, what is sent is hidden at
    // once, and waits as that.)
    qint64 waiting() const
    {
        if (m_line == nullptr) {
            return 0;
        }
        const auto* const tls = qobject_cast<const QSslSocket*>(m_line.data());
        return m_line->bytesToWrite() + (tls != nullptr ? tls->encryptedBytesToWrite() : 0);
    }

    // Over TLS, all it has made of what it sent, as that is on the line (hidden, in records): what Windows took of it,
    // and what waits for Windows in its socket. So a case can tell how long a record it made is.
    qint64 hiddenSoFar() const
    {
        const auto* const tls = qobject_cast<const QSslSocket*>(m_line.data());
        return tls == nullptr ? 0 : m_hiddenWritten + tls->encryptedBytesToWrite();
    }

    // Bytes as they are, whatever they say of themselves.
    void sendRaw(const QByteArray& bytes)
    {
        if (m_line != nullptr) {
            m_line->write(bytes);
        }
    }

    // Hands what was sent to Windows now, and not at the next turn of the loop: for a test in which what it sent is
    // to be on the line before the program next looks.
    void pushOut()
    {
        if (m_line != nullptr) {
            m_line->flush();
        }
    }
    // What came after the asking, as it came (hidden as a caller hides it); and whether the line has ended.
    QByteArray afterAsking() const
    {
        const qsizetype end = asking.indexOf("\r\n\r\n");
        return end < 0 ? QByteArray() : asking.mid(end + 4);
    }
    bool ended() const { return m_ended; }

    // Takes nothing more off the line (what Windows keeps for it fills, and then what is said waits in the line's
    // program), until it reads again.
    void stopReading()
    {
        m_reads = false;
        if (m_line != nullptr) {
            m_line->setReadBufferSize(1024);
            m_line->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 4096);
        }
    }
    void readAgain()
    {
        m_reads = true;
        if (m_line != nullptr) {
            m_line->setReadBufferSize(0);
            m_line->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 1024 * 1024);
            hear(m_line);
        }
    }

private:
    void hear(QTcpSocket* line)
    {
        if (!m_reads) {
            return;
        }
        asking += line->readAll();
        if (m_answered || !asking.contains("\r\n\r\n")) {
            return;
        }
        m_answered = true;
        if (!instead.isEmpty()) {
            line->write(instead);
            return;
        }
        const qsizetype at = asking.toLower().indexOf("sec-websocket-key:");
        const QByteArray key = asking.mid(at + 18, asking.indexOf("\r\n", at) - at - 18).trimmed();
        const QByteArray mark =
            QCryptographicHash::hash(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", QCryptographicHash::Sha1).toBase64();
        line->write("HTTP/1.1 101 Switching Protocols\r\n" + besides + "Sec-WebSocket-Accept: " + mark + "\r\n\r\n");
    }

    bool m_overTls = false;
    std::unique_ptr<QTcpServer> m_server;
    QPointer<QTcpSocket> m_line;
    qint64 m_hiddenWritten = 0;
    bool m_answered = false;
    bool m_reads = true;
    bool m_ended = false;
};

// The far end of a raw line (a VNC server's TCP connection): it keeps every byte it is sent, sends what a test gives
// it, and notes the end of the line.
class RawPeer : public QObject {
public:
    RawPeer()
    {
        m_server.listen(QHostAddress::LocalHost);
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket* line = m_server.nextPendingConnection()) {
                m_line = line;
                connect(line, &QTcpSocket::readyRead, this, [this, line] { heard += line->readAll(); });
                connect(line, &QTcpSocket::disconnected, this, [this, line] {
                    heard += line->readAll();
                    ended = true;
                });
            }
        });
    }

    QUrl address() const { return QUrl(u"http://127.0.0.1:%1"_s.arg(m_server.serverPort())); }
    void say(const QByteArray& bytes)
    {
        if (m_line != nullptr) {
            m_line->write(bytes);
        }
    }

    QByteArray heard;
    bool ended = false;

private:
    QTcpServer m_server;
    QPointer<QTcpSocket> m_line;
};

// When, on a clock both threads read.
qint64 nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// A device's far end on a thread of its own, by Windows' own calls and nothing of Qt's, for a test that has to see
// what arrives, whatever this program's threads are doing: it lets the line in (WebSocket's "you are in" to whatever
// asking comes), takes nothing off it until it is told to read, and from then on takes everything, and counts it. Its
// thread waits in Windows' recv. What arrived just before a reset and was not read yet Windows may throw away here, and
// when it came is known only once this thread has run: what went to Windows, and when, a case sees where the line's
// thread hands it on (HandedToWindows), and holds what arrived here to that by count alone. Windows is given little
// room for the line on this side (four kilobytes), so that what is said soon waits in the line's program. `raw`: no
// WebSocket (a VNC server's TCP connection): nothing is waited for or answered before it reads.
class FarEndOnItsOwnThread {
public:
    explicit FarEndOnItsOwnThread(bool raw = false) : m_raw(raw)
    {
        WSADATA winsock{};
        ::WSAStartup(MAKEWORD(2, 2), &winsock);
        m_listening = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in here{};
        here.sin_family = AF_INET;
        here.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int size = static_cast<int>(sizeof(here));
        // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): Winsock takes every address as a sockaddr
        const bool listening =
            ::bind(m_listening, reinterpret_cast<const sockaddr*>(&here), static_cast<int>(sizeof(here))) == 0 &&
            ::listen(m_listening, 1) == 0 && ::getsockname(m_listening, reinterpret_cast<sockaddr*>(&here), &size) == 0;
        // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
        if (!listening) {
            return; // (no port: the line to it is not reached, and the case says so)
        }
        m_port = ntohs(here.sin_port);
        m_thread = std::thread([this] { run(); });
    }
    // (Its sockets closed under it end whatever its thread waits for.)
    ~FarEndOnItsOwnThread()
    {
        m_reading = true;
        ::closesocket(m_listening);
        if (const SOCKET line = m_line.load(); line != INVALID_SOCKET) {
            ::closesocket(line);
        }
        if (m_thread.joinable()) {
            m_thread.join();
        }
        ::WSACleanup();
    }
    FarEndOnItsOwnThread(const FarEndOnItsOwnThread&) = delete;
    FarEndOnItsOwnThread& operator=(const FarEndOnItsOwnThread&) = delete;
    FarEndOnItsOwnThread(FarEndOnItsOwnThread&&) = delete;
    FarEndOnItsOwnThread& operator=(FarEndOnItsOwnThread&&) = delete;

    QUrl address() const { return QUrl(u"http://127.0.0.1:%1"_s.arg(m_port)); }
    void startReading() { m_reading = true; }
    // Whether the line came (Windows' accept returned).
    bool accepted() const { return m_accepted.load(); }
    // Sends these on the line, from the calling thread (Windows takes both ways at once).
    void send(QByteArrayView bytes)
    {
        if (const SOCKET line = m_line.load(); line != INVALID_SOCKET) {
            ::send(line, bytes.data(), static_cast<int>(bytes.size()), 0);
        }
    }
    // Ends its side of the line, as a device that closes it does: the line hears its end, and this hears on.
    void endItsSide()
    {
        if (const SOCKET line = m_line.load(); line != INVALID_SOCKET) {
            ::shutdown(line, SD_SEND);
        }
    }
    // All that came after the asking (and its answer), and of the asking (a WebSocket's) what came; and how the line
    // ended ("" while it stands, "closed", "reset", or Windows' number).
    qint64 heard() const { return m_heard.load(); }
    qint64 askingCame() const { return m_askingCame.load(); }
    QByteArray end() const
    {
        const std::scoped_lock locked(m_mutex);
        return m_end;
    }

private:
    void run()
    {
        const SOCKET line = ::accept(m_listening, nullptr, nullptr);
        if (line == INVALID_SOCKET) {
            return;
        }
        m_line = line;
        const int room = 4096;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Winsock takes every option as bytes
        ::setsockopt(line, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&room), static_cast<int>(sizeof(room)));
        m_accepted = true;
        std::vector<char> some(std::size_t{1024} * 1024);
        if (!m_raw) {
            QByteArray asking;
            while (!asking.contains("\r\n\r\n")) {
                const int came = ::recv(line, some.data(), 4096, 0);
                if (came <= 0) {
                    endedSo(came);
                    return;
                }
                m_askingCame += came;
                asking.append(some.data(), came);
            }
            const qsizetype at = asking.toLower().indexOf("sec-websocket-key:");
            const QByteArray key = asking.mid(at + 18, asking.indexOf("\r\n", at) - at - 18).trimmed();
            const QByteArray answer =
                "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: "
                "Upgrade\r\nSec-WebSocket-Accept: " +
                QCryptographicHash::hash(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", QCryptographicHash::Sha1)
                    .toBase64() +
                "\r\n\r\n";
            ::send(line, answer.constData(), static_cast<int>(answer.size()), 0);
        }
        while (!m_reading) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        while (true) {
            const int came = ::recv(line, some.data(), static_cast<int>(some.size()), 0);
            if (came > 0) {
                m_heard += came;
                continue;
            }
            endedSo(came);
            return;
        }
    }
    // (What recv's end of the line said: none, or an error.)
    void endedSo(int came)
    {
        const int why = ::WSAGetLastError();
        const std::scoped_lock locked(m_mutex);
        m_end = came == 0 ? "closed"_ba : why == WSAECONNRESET ? "reset"_ba : QByteArray::number(why);
    }

    bool m_raw = false;
    SOCKET m_listening = INVALID_SOCKET;
    std::atomic<SOCKET> m_line{INVALID_SOCKET};
    quint16 m_port = 0;
    std::atomic<bool> m_reading{false};
    std::atomic<bool> m_accepted{false};
    std::atomic<qint64> m_heard{0};
    std::atomic<qint64> m_askingCame{0};
    mutable std::mutex m_mutex;
    QByteArray m_end;
    std::thread m_thread;
};

// A HandMadeLine on a thread of its own: a device that goes on sending while this thread is busy.
class HandMadeLineElsewhere {
public:
    explicit HandMadeLineElsewhere(bool overTls)
    {
        m_there->moveToThread(&m_thread);
        m_thread.start();
        QMetaObject::invokeMethod(
            m_there.get(),
            [this, overTls] {
                m_device = std::make_unique<HandMadeLine>(overTls);
                m_address = m_device->address();
            },
            Qt::BlockingQueuedConnection);
    }
    ~HandMadeLineElsewhere()
    {
        QMetaObject::invokeMethod(m_there.get(), [this] { m_device.reset(); }, Qt::BlockingQueuedConnection);
        m_thread.quit();
        m_thread.wait();
    }
    HandMadeLineElsewhere(const HandMadeLineElsewhere&) = delete;
    HandMadeLineElsewhere& operator=(const HandMadeLineElsewhere&) = delete;
    HandMadeLineElsewhere(HandMadeLineElsewhere&&) = delete;
    HandMadeLineElsewhere& operator=(HandMadeLineElsewhere&&) = delete;

    QUrl address() const { return m_address; }
    // So many messages of bytes, of so many bytes each (65535 at the most), all handed to its socket at once.
    void sendMany(int messages, qsizetype bytes)
    {
        QMetaObject::invokeMethod(
            m_there.get(),
            [this, messages, bytes] {
                const QByteArray one(bytes, 'f');
                for (int sent = 0; sent < messages; ++sent) {
                    m_device->send('\x82', one);
                }
                m_device->pushOut();
            },
            Qt::BlockingQueuedConnection);
    }
    // What it sent that has not left for the line yet (HandMadeLine::waiting).
    qint64 waiting()
    {
        qint64 waits = 0;
        QMetaObject::invokeMethod(
            m_there.get(), [this, &waits] { waits = m_device->waiting(); }, Qt::BlockingQueuedConnection);
        return waits;
    }

private:
    QThread m_thread;
    std::unique_ptr<QObject> m_there = std::make_unique<QObject>();
    std::unique_ptr<HandMadeLine> m_device;
    QUrl m_address;
};

// When a line's thread was held, on the clock of nowNs (both 0 until it was). What it is told is its own: a thread
// held there could go on after the case that held it.
struct Held {
    std::atomic<qint64> fromNs{0};
    std::atomic<qint64> untilNs{0};
};

// Each line's thread that runs now held there for `ms`, at its next turn, as Windows holds it while it judges a
// certificate (lines::askEach): once all `threads` of them are held, when; none where not so many were, or not in 2 s.
std::vector<std::shared_ptr<Held>> holdLinesThreads(int ms, int threads)
{
    std::vector<std::shared_ptr<Held>> all;
    all.reserve(static_cast<std::size_t>(threads));
    for (int one = 0; one < threads; ++one) {
        all.push_back(std::make_shared<Held>());
    }
    auto next = std::make_shared<std::atomic<int>>(0);
    const int asked = qkvm::core::lines::askEach([all, next, ms] {
        const auto at = static_cast<std::size_t>(next->fetch_add(1));
        const std::shared_ptr<Held> it = at < all.size() ? all.at(at) : std::make_shared<Held>();
        it->fromNs = nowNs();
        QThread::msleep(static_cast<unsigned long>(ms));
        it->untilNs = nowNs();
    });
    if (asked != threads) {
        return {};
    }
    for (int waited = 0; waited < 2000; ++waited) {
        if (std::ranges::all_of(all, [](const std::shared_ptr<Held>& one) { return one->fromNs.load() != 0; })) {
            return all;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return {};
}

// What a line's thread said it had handed Windows of all that was said on its line, and when, on the clock of nowNs
// (lines::whatWasHanded), from its making to its end: for a case that has to see what went to Windows, and when, on the
// thread that handed it on. The far end cannot: what came just before a reset Windows may throw away there unread, and
// its times are its own thread's, taken after it read (outside review 2, 2.3). Taken on that thread as Held is, so that
// what was handed by the end of a hold there is known to the instant. For one line at a time, in the clear, ended from
// this program alone (as the seam says).
class HandedToWindows {
public:
    HandedToWindows()
    {
        qkvm::core::lines::whatWasHanded([said = m_said](qint64 bytes) {
            const qint64 atNs = nowNs();
            const std::scoped_lock locked(said->mutex);
            said->all.emplace_back(bytes, atNs);
        });
    }
    ~HandedToWindows() { qkvm::core::lines::whatWasHanded({}); }
    HandedToWindows(const HandedToWindows&) = delete;
    HandedToWindows& operator=(const HandedToWindows&) = delete;
    HandedToWindows(HandedToWindows&&) = delete;
    HandedToWindows& operator=(HandedToWindows&&) = delete;

    // All that was handed to Windows before `atNs` (as that thread said it last before then); and all, by now.
    qint64 before(qint64 atNs) const
    {
        const std::scoped_lock locked(m_said->mutex);
        qint64 most = 0;
        for (const auto& [bytes, saidNs] : m_said->all) {
            if (saidNs < atNs) {
                most = std::max(most, bytes);
            }
        }
        return most;
    }
    qint64 inAll() const { return before(std::numeric_limits<qint64>::max()); }

private:
    struct Said {
        std::mutex mutex;
        std::vector<std::pair<qint64, qint64>> all; // (bytes, when)
    };
    std::shared_ptr<Said> m_said = std::make_shared<Said>();
};

// Waits on this thread, with its loop not turning (as a busy thread's), until `done` says so: a minute at the most on
// the PC's own clock, against a hang alone (no verdict here is how long anything took); whether it did.
template <typename Done>
bool untilWithoutTheLoop(const Done& done)
{
    QElapsedTimer waiting;
    waiting.start();
    while (!done()) {
        if (waiting.elapsed() > 60'000) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// Turns this thread's loop until `done` says so, for as long as `count` keeps changing: false only where it stood still
// for a minute (what is waited for hung), never because a loaded PC took longer over it.
template <typename Done, typename Count>
bool untilDoneWhileItMoves(const Done& done, const Count& count)
{
    QElapsedTimer still;
    still.start();
    auto last = count();
    while (!done()) {
        QTest::qWait(10);
        if (const auto now = count(); now != last) {
            last = now;
            still.restart();
        } else if (still.elapsed() > 60'000) {
            return false;
        }
    }
    return true;
}

// A line's thread held where a case holds it, as Windows holds it while it judges a certificate, until the case lets
// it go: a gate, not a time (a minute at the most, against a hang alone, and then said: timedOut). When it was held
// and when it went on, on the clock of nowNs, as Held; shared with that thread, which may go on after the case.
struct Gate {
    std::atomic<qint64> fromNs{0};
    std::atomic<qint64> untilNs{0};
    std::atomic<bool> timedOut{false};
    std::mutex lock;
    std::condition_variable opened;
    bool shut = true; // (under `lock`)

    void holdHere()
    {
        fromNs = nowNs();
        {
            std::unique_lock held(lock);
            if (!opened.wait_for(held, std::chrono::minutes(1), [this] { return !shut; })) {
                timedOut = true;
            }
        }
        untilNs = nowNs();
    }
    void letGo()
    {
        {
            const std::scoped_lock held(lock);
            shut = false;
        }
        opened.notify_all();
    }
};

// The one line's thread that runs now held at its next turn (lines::askEach) until the case lets it go: once it is
// held, its gate; none where there was not one such thread, or it was not held within a minute.
std::shared_ptr<Gate> holdTheLinesThread()
{
    auto gate = std::make_shared<Gate>();
    if (qkvm::core::lines::askEach([gate] { gate->holdHere(); }) != 1) {
        return {};
    }
    if (!untilWithoutTheLoop([&gate] { return gate->fromNs.load() != 0; })) {
        gate->letGo();
        return {};
    }
    return gate;
}

// Messages of `size` bytes said on `line` one at a time until one waits in its socket (Windows would not take all of
// it, and it is the only one the socket was given), then `behind` more behind it; and the line's thread held there:
// its gate; none where none came to wait so in 2000. That one waits is looked at where that thread is held after each
// (holdTheLinesThread), which hands Windows nothing while it is held: what it said it had handed by then
// (HandedToWindows) is all it has. Each is said before that hold is asked for, and so taken by that thread before it
// (both are calls posted to it, in their order). Where all that was said had gone to Windows, that thread is let go
// and the next said. Each of `behind` is said while it is held so, and it is let go and held again after that: it has
// taken that one with the one before still in the socket, which is so still at that hold (where that one had gone
// meanwhile, the next is said, and so on). No verdict here is how long anything took. (2026-11-27: one at a time
// until the line said one waited, a turn of the loop apart. On a loaded PC the line's thread had not taken the one said
// last by then: what waited in this program was taken for what waits in the socket, Windows took it all at that
// thread's next turn, nothing waited at the hold, nothing could be late, and the case hung, 3 of 40 runs on a test VM
// among four copies. Outside review of 0.2.1.)
std::shared_ptr<Gate> holdWithOneInTheSocket(DeviceLine& line, const HandedToWindows& handed, int size, int behind)
{
    for (int one = 0; one < 2000; ++one) {
        if (!line.say(QByteArray(size, 'k'))) {
            return {};
        }
        std::shared_ptr<Gate> held = holdTheLinesThread();
        if (held == nullptr) {
            return {};
        }
        const qint64 upToIt = line.mark(); // (all that was said, this one with it)
        for (int more = 0; more < behind && handed.inAll() < upToIt; ++more) {
            const bool saidIt = line.say(QByteArray(size, 'k'));
            held->letGo();
            held = saidIt ? holdTheLinesThread() : nullptr;
            if (held == nullptr) {
                return {};
            }
        }
        if (handed.inAll() < upToIt) {
            return held;
        }
        held->letGo();
    }
    return {};
}

// Whether the far end hears the line reset (a minute at the most, against a hang alone), while this thread neither
// turns its loop nor touches the line: so where it does, the line's own thread reset it, of its own accord (this
// thread's looks, say() or the line's watch, would end the line too, and have that thread reset it then).
bool resetBeforeThisThreadLooks(const FarEndOnItsOwnThread& device)
{
    untilWithoutTheLoop([&device] { return !device.end().isEmpty(); });
    return device.end() == "reset"_ba;
}

// What a case that wanted the line reset says where the far end heard otherwise.
QString notReset(const FarEndOnItsOwnThread& device)
{
    return device.end().isEmpty() ? u"the far end heard nothing of the line's end in a minute: it hung"_s
                                  : u"the far end heard \"%1\""_s.arg(QString::fromLatin1(device.end()));
}

// What Qt's loop on Windows says of a socket's message (qeventdispatcher_win.cpp: WM_QT_SOCKETNOTIFIER, which is
// WM_USER, with Winsock's FD_ event in the low word of lParam): whether `message` is that, for that event. For a test
// that puts a line's thread aside at one such message (lines::afterALook).
bool socketSays(const void* message, int event)
{
    const auto* const msg = static_cast<const MSG*>(message);
    return msg != nullptr && msg->message == static_cast<UINT>(WM_USER) &&
           static_cast<int>(WSAGETSELECTEVENT(msg->lParam)) == event;
}

// A JetKVM's signalling line, as its driver asks for it.
DeviceLine::Where signalling(const QUrl& address)
{
    DeviceLine::Where where;
    where.address = address;
    where.asking = "/webrtc/signaling/client"_ba;
    where.cookie = "authToken=a.pass-1"_ba;
    return where;
}

DeviceLine::End endOf(const QSignalSpy& ended)
{
    return ended.first().first().value<DeviceLine::End>();
}

// The name a TLS ClientHello says it is for (its server_name, RFC 6066 section 3); none where it says none.
QByteArray serverNameIn(const QByteArray& hello)
{
    const auto oneAt = [&hello](qsizetype at) {
        return at < hello.size() ? static_cast<qsizetype>(static_cast<quint8>(hello.at(at))) : qsizetype{0};
    };
    const auto twoAt = [&oneAt](qsizetype at) { return oneAt(at) * 256 + oneAt(at + 1); };
    qsizetype at = 5 + 4 + 2 + 32; // (the record's head, the handshake's, the version, the random)
    at += 1 + oneAt(at);           // the session
    at += 2 + twoAt(at);           // the cipher suites
    at += 1 + oneAt(at);           // the compressions
    const qsizetype end = std::min(hello.size(), at + 2 + twoAt(at));
    for (at += 2; at + 4 <= end; at += 4 + twoAt(at + 2)) {
        if (twoAt(at) == 0) {
            // (Its list's length, the kind of the name, host_name 0, and the name's length.)
            return oneAt(at + 6) == 0 ? hello.mid(at + 9, twoAt(at + 7)) : QByteArray();
        }
    }
    return {};
}

} // namespace

class TestDeviceLine : public QObject {
    Q_OBJECT

private slots:
    void aLineThatReadsTextWithoutASubprotocolHearsWhatTheDeviceSays()
    {
        HandMadeLine device;
        DeviceLine line(signalling(device.address()), {});
        line.receiveText();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy text(&line, &DeviceLine::textCame);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        // (It asked for none.)
        QVERIFY(!device.asking.toLower().contains("sec-websocket-protocol"));
        QVERIFY(device.asking.contains("\r\nCookie: authToken=a.pass-1\r\n"));
        device.send('\x81', R"({"type":"device-metadata"})"_ba);
        QTRY_COMPARE(text.size(), 1);
        QCOMPARE(text.first().first().toByteArray(), R"({"type":"device-metadata"})"_ba);
    }

    void aLineThatReadsNoTextThrowsItAway()
    {
        HandMadeLine device;
        DeviceLine line(signalling(device.address()), {});
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy text(&line, &DeviceLine::textCame);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        device.send('\x81', "said"_ba);
        QTest::qWait(200);
        QVERIFY(text.isEmpty());
        QVERIFY(line.isIn());
    }

    void aNoSaysWhetherWhoeverAsksIsNotSignedInOrMayNotHaveTheLine_data()
    {
        // (The web's lines: a kvmd KVM signs in anew on either, a JetKVM only where it is not signed in.)
        QTest::addColumn<QByteArray>("answer");
        QTest::addColumn<DeviceLine::End>("end");
        QTest::newRow("not signed in (401)")
            << "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n"_ba << DeviceLine::End::SignedOut;
        QTest::newRow("may not have it (403)")
            << "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n"_ba << DeviceLine::End::Refused;
        QTest::newRow("anything else (404)")
            << "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n"_ba << DeviceLine::End::NotLetIn;
    }

    void aNoSaysWhetherWhoeverAsksIsNotSignedInOrMayNotHaveTheLine()
    {
        QFETCH(QByteArray, answer);
        QFETCH(DeviceLine::End, end);
        HandMadeLine device;
        device.instead = answer;
        DeviceLine line(signalling(device.address()), {});
        line.receiveText();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), end);
        QVERIFY(in.isEmpty());
    }

    void whatNobodyAskedForEndsALineThatReadsTextWithoutASubprotocol_data()
    {
        QTest::addColumn<QByteArray>("besides");
        QTest::newRow("a subprotocol")
            << "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Protocol: janus-protocol\r\n"_ba;
        QTest::newRow("an extension")
            << "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Extensions: permessage-deflate\r\n"_ba;
        QTest::newRow("no word that it upgrades") << "Connection: Upgrade\r\n"_ba;
    }

    void whatNobodyAskedForEndsALineThatReadsTextWithoutASubprotocol()
    {
        QFETCH(QByteArray, besides);
        HandMadeLine device;
        device.besides = besides;
        DeviceLine line(signalling(device.address()), {});
        line.receiveText();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::NotLetIn);
        QVERIFY(in.isEmpty());
    }

    void aLineOfASubprotocolIsLetInOnlyInWebSocketsOwnWords_data()
    {
        QTest::addColumn<QByteArray>("protocol");
        QTest::addColumn<QByteArray>("besides");
        QTest::addColumn<bool>("letIn");
        for (const QByteArray& protocol : {"binary"_ba, "janus-protocol"_ba}) {
            const QByteArray its = "Sec-WebSocket-Protocol: " + protocol + "\r\n";
            const QByteArray upgrade = "Upgrade: websocket\r\n"_ba;
            const QByteArray connection = "Connection: Upgrade\r\n"_ba;
            QTest::addRow("%s, as it should be", protocol.constData())
                << protocol << upgrade + connection + its << true;
            QTest::addRow("%s, no word that it upgrades", protocol.constData())
                << protocol << connection + its << false;
            QTest::addRow("%s, no word of the connection", protocol.constData()) << protocol << upgrade + its << false;
            QTest::addRow("%s, upgraded to another", protocol.constData())
                << protocol << "Upgrade: h2c\r\n" + connection + its << false;
            QTest::addRow("%s, an extension", protocol.constData())
                << protocol << upgrade + connection + its + "Sec-WebSocket-Extensions: permessage-deflate\r\n"
                << false;
            QTest::addRow("%s, two marks", protocol.constData())
                << protocol << upgrade + connection + its + "Sec-WebSocket-Accept: x\r\n"
                << false;
        }
    }

    // A line of a subprotocol (an AMI console's `binary`, Janus' own) is let in only by a 101 in WebSocket's own words:
    // an upgrade to WebSocket, the connection said to upgrade, one mark, and no extension nobody asked for, as a line
    // with none, and as the web's WebSocket library holds every line to. (Red before: those were looked at only on a
    // server's live line and one with no subprotocol: the outside review of 0.2.1, 1.18.)
    void aLineOfASubprotocolIsLetInOnlyInWebSocketsOwnWords()
    {
        QFETCH(QByteArray, protocol);
        QFETCH(QByteArray, besides);
        QFETCH(bool, letIn);
        HandMadeLine device;
        device.besides = besides;
        DeviceLine line(signalling(device.address()), {});
        if (protocol == "binary"_ba) {
            line.receiveBytes(protocol);
        } else {
            line.receiveText(protocol);
        }
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        if (letIn) {
            QTRY_COMPARE(in.size(), 1);
            QVERIFY(ended.isEmpty());
            return;
        }
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::NotLetIn);
        QVERIFY(in.isEmpty());
    }

    void aMessageInPartsIsHeldToItsPartsOnALineThatTakesNoneOfIt_data()
    {
        QTest::addColumn<QByteArray>("said");
        QTest::addColumn<bool>("misbehaves");
        // (Bytes in two parts, which this line throws away; a short text, which it hears.)
        QTest::newRow("a short text after a whole message in parts") << "\x02\x01x\x80\x01y\x81\x02hi"_ba << false;
        QTest::newRow("a short text in the middle of a message in parts") << "\x02\x01x\x81\x02hi"_ba << true;
        QTest::newRow("a part with no message begun") << "\x80\x01y\x81\x02hi"_ba << true;
        QTest::newRow("bytes in the middle of a message in parts") << "\x02\x01x\x82\x01z"_ba << true;
    }

    // On a line that hears short texts alone (hearShortTexts) and throws away the rest, a message in parts is followed
    // by its own parts alone, and a part follows only a message begun, as on a line that takes them: otherwise the line
    // ends, the device misbehaving, and nothing of it is heard. (Red before: the short text in the middle was handed
    // out, and a part with nothing begun passed over: the outside review of 0.2.1, 1.19.)
    void aMessageInPartsIsHeldToItsPartsOnALineThatTakesNoneOfIt()
    {
        QFETCH(QByteArray, said);
        QFETCH(bool, misbehaves);
        HandMadeLine device;
        DeviceLine line(signalling(device.address()), {});
        line.hearShortTexts(64);
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy texts(&line, &DeviceLine::textCame);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        device.sendRaw(said);
        if (misbehaves) {
            QTRY_COMPARE(ended.size(), 1);
            QCOMPARE(endOf(ended), DeviceLine::End::Misbehaved);
            QVERIFY(texts.isEmpty());
        } else {
            QTRY_COMPARE(texts.size(), 1);
            QCOMPARE(texts.at(0).at(0).toByteArray(), "hi"_ba);
            QVERIFY(ended.isEmpty());
        }
    }

    void bytesOrTooMuchTextEndALineThatReadsText_data()
    {
        QTest::addColumn<char>("kind");
        QTest::addColumn<QByteArray>("message");
        QTest::newRow("bytes") << '\x82' << "\x01\x02"_ba;
        QTest::newRow("a text longer than may be") << '\x81' << QByteArray(301, 'a');
    }

    void bytesOrTooMuchTextEndALineThatReadsText()
    {
        QFETCH(char, kind);
        QFETCH(QByteArray, message);
        HandMadeLine device;
        // (Room for the answer that lets it in, which is read through the same buffer.)
        DeviceLine::Limits limits;
        limits.largestFrameBytes = 300;
        DeviceLine line(signalling(device.address()), limits);
        line.receiveText();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        device.send(kind, message);
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::Misbehaved);
    }

    void aTextInPartsIsHeardWholeAndHeldToTheLimitWhole_data()
    {
        QTest::addColumn<int>("first");
        QTest::addColumn<int>("second");
        QTest::addColumn<bool>("heard");
        // (Each part within the limit of 300: only the whole of the two is over it in the second row.)
        QTest::newRow("within the limit") << 150 << 100 << true;
        QTest::newRow("over the limit together") << 200 << 200 << false;
    }

    void aTextInPartsIsHeardWholeAndHeldToTheLimitWhole()
    {
        QFETCH(int, first);
        QFETCH(int, second);
        QFETCH(bool, heard);
        HandMadeLine device;
        DeviceLine::Limits limits;
        limits.largestFrameBytes = 300;
        DeviceLine line(signalling(device.address()), limits);
        line.receiveText();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy text(&line, &DeviceLine::textCame);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        device.send('\x01', QByteArray(first, 'a'));  // text, more to come
        device.send('\x80', QByteArray(second, 'b')); // the rest of it
        if (heard) {
            QTRY_COMPARE(text.size(), 1);
            QCOMPARE(text.first().first().toByteArray(), QByteArray(first, 'a') + QByteArray(second, 'b'));
            QVERIFY(ended.isEmpty());
        } else {
            QTRY_COMPARE(ended.size(), 1);
            QCOMPARE(endOf(ended), DeviceLine::End::Misbehaved);
            QVERIFY(text.isEmpty());
        }
    }

    void aLimitSmallerThanTheAnswerThatLetsItInStillLetsItIn()
    {
        // (What may wait to be read is never less than that answer, whatever a message may be.)
        HandMadeLine device;
        DeviceLine::Limits limits;
        limits.largestFrameBytes = 32;
        DeviceLine line(signalling(device.address()), limits);
        line.receiveText();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        device.send('\x81', QByteArray(33, 'a'));
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::Misbehaved);
    }

    void aLineThatReadsTextIsNoServersLiveLine()
    {
        // Asked to be one after it was asked to read text, it stays what it was: bytes end it.
        HandMadeLine device;
        DeviceLine line(signalling(device.address()), {});
        line.receiveText();
        line.receiveLive();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        QVERIFY(device.asking.contains("\r\nCookie: authToken=a.pass-1\r\n"));
        device.send('\x82', "\x01\x02"_ba);
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::Misbehaved);
    }

    void aLineAskedForWithoutACookieCarriesNone()
    {
        HandMadeLine device;
        DeviceLine::Where where = signalling(device.address());
        where.cookie.clear();
        where.withoutCookie = true;
        DeviceLine line(where, {});
        line.receiveText();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        QVERIFY(!device.asking.toLower().contains("cookie"));
        QVERIFY(!device.asking.toLower().contains("x-qkvm"));
    }

    void aLineIsAskedForWithACookieOrExpresslyWithoutOne_data()
    {
        QTest::addColumn<QByteArray>("cookie");
        QTest::addColumn<bool>("withoutCookie");
        QTest::addColumn<QByteArray>("asking");
        const QByteArray line = "/webrtc/signaling/client"_ba;
        QTest::newRow("none, and not said to be without") << QByteArray() << false << line;
        QTest::newRow("one, though said to be without") << "authToken=a.pass-1"_ba << true << line;
        QTest::newRow("none, as said, with an asking that splits")
            << QByteArray() << true << "/webrtc/signaling/client\r\nX-More: 1"_ba;
        QTest::newRow("none, as said, with an asking that is no path") << QByteArray() << true << "webrtc"_ba;
    }

    void aLineIsAskedForWithACookieOrExpresslyWithoutOne()
    {
        QFETCH(QByteArray, cookie);
        QFETCH(bool, withoutCookie);
        QFETCH(QByteArray, asking);
        HandMadeLine device;
        DeviceLine::Where where = signalling(device.address());
        where.cookie = cookie;
        where.withoutCookie = withoutCookie;
        where.asking = asking;
        DeviceLine line(where, {});
        line.receiveText();
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::NotAsked);
        QTest::qWait(100);
        QVERIFY(device.asking.isEmpty());
    }

    // --- a raw line: a VNC server's RFB straight on its TCP connection ----------------------------------------------

    void aRawLineIsInAtOnceAndCarriesBytesAsTheyAre()
    {
        RawPeer peer;
        DeviceLine::Where where;
        where.address = peer.address();
        DeviceLine line(where, {});
        line.receiveRaw();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        QByteArray came;
        connect(&line, &DeviceLine::bytesCame, this, [&came](const QByteArray& bytes) { came += bytes; });
        line.open();
        QTRY_COMPARE(in.size(), 1);
        QTest::qWait(100);
        QCOMPARE(peer.heard, QByteArray()); // (nothing asked: no WebSocket, no header, no word of its own)
        peer.say("RFB 003.008\n"_ba);
        QTRY_COMPARE(came, "RFB 003.008\n"_ba);
        QVERIFY(line.sayBytes("RFB 003.008\n"_ba));
        QVERIFY(line.say("\x01"_ba));
        QTRY_COMPARE(peer.heard, "RFB 003.008\n\x01"_ba); // (as it is, without a frame)
        QVERIFY(!line.ping());
        QVERIFY(ended.isEmpty());
    }

    void aRawLineHandsOutWhatComesInPiecesOfItsLargestAndHoldsItToItsSecond()
    {
        RawPeer peer;
        DeviceLine::Where where;
        where.address = peer.address();
        DeviceLine::Limits limits;
        limits.largestFrameBytes = 1024;
        limits.mostBytesASecond = 6000;
        DeviceLine line(where, limits);
        line.receiveRaw();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        qint64 total = 0;
        qsizetype largest = 0;
        connect(&line, &DeviceLine::bytesCame, this, [&total, &largest](const QByteArray& bytes) {
            total += bytes.size();
            largest = std::max(largest, bytes.size());
        });
        line.open();
        QTRY_COMPARE(in.size(), 1);
        peer.say(QByteArray(5000, 'x'));
        QTRY_COMPARE(total, qint64{5000});
        QVERIFY(largest <= 1024);
        QVERIFY(ended.isEmpty());
        // More in a second than it may take: over.
        peer.say(QByteArray(7000, 'y'));
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::Misbehaved);
    }

    void whatCameBeforeARawLineEndedIsReadToItsLastByteWhereItIsToldTo_data()
    {
        QTest::addColumn<bool>("readsOutItsEnd");
        QTest::newRow("read to its last byte") << true;
        QTest::newRow("not told to") << false;
    }

    void whatCameBeforeARawLineEndedIsReadToItsLastByteWhereItIsToldTo()
    {
        // (A question to a qKVM server in the clear: an answer whose sender closes the line right behind it. More came
        // than the line takes in here, held back as it is, the rest in its socket, and then its end.)
        QFETCH(const bool, readsOutItsEnd);
        FarEndOnItsOwnThread server(true);
        DeviceLine::Limits limits;
        limits.largestFrameBytes = 1024; // (the room, then, is 8196 bytes, and as much in the socket)
        limits.readsOutItsEnd = readsOutItsEnd;
        DeviceLine::Where where;
        where.address = server.address();
        DeviceLine line(where, limits);
        line.receiveRaw();
        line.holdBack(true);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        QByteArray came;
        connect(&line, &DeviceLine::bytesCame, this, [&](const QByteArray& bytes) {
            QVERIFY(ended.isEmpty());
            came += bytes;
        });
        line.open();
        QTRY_VERIFY(line.isIn());
        QTRY_VERIFY(server.accepted());
        const QByteArray said = QByteArray(8196 + 500, 'a') + "the last of it";
        server.send(said);
        QTest::qWait(300);
        QVERIFY(came.isEmpty());
        server.endItsSide();
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(line.fellUnread(), !readsOutItsEnd);
        QCOMPARE(came.size(), readsOutItsEnd ? said.size() : 0);
        QVERIFY(!readsOutItsEnd || came == said);
    }

    void aLineSaysThatSomeOfWhatWasSaidHasLeftWhereItIsToldTo()
    {
        // (An image that is uploaded through a qKVM server is read as the line takes it, and never held whole here.)
        for (const bool saysWhatLeft : {true, false}) {
            FarEndOnItsOwnThread server(true);
            DeviceLine::Limits limits;
            limits.mostUnsentBytes = qint64{64} * 1024 * 1024;
            limits.lateAfterMs = 600'000;
            limits.saysWhatLeft = saysWhatLeft;
            DeviceLine::Where where;
            where.address = server.address();
            DeviceLine line(where, limits);
            line.receiveRaw();
            const QSignalSpy left(&line, &DeviceLine::left);
            line.open();
            QTRY_VERIFY(line.isIn());
            QTRY_VERIFY(server.accepted());
            QCOMPARE(line.waitsToLeave(), qint64{0});
            // (In eight messages: Windows takes the first two whole, whatever their size, and no more until the far end
            // reads. All of it in one was with Windows some ten milliseconds later, and nothing waited any more where
            // this thread was put aside that long, as on a loaded PC on 2026-12-23. So it is looked at late here.)
            constexpr qint64 each = qint64{1024} * 1024;
            constexpr qint64 much = 8 * each;
            for (qint64 said = 0; said < much; said += each) {
                QVERIFY(line.sayBytes(QByteArray(each, 'k')));
            }
            QThread::msleep(100);
            QVERIFY(line.waitsToLeave() > 0);
            server.startReading();
            QTRY_COMPARE_WITH_TIMEOUT(server.heard(), much, 20'000);
            QTRY_COMPARE(line.waitsToLeave(), qint64{0});
            // (Told on this thread, at a turn of its loop.)
            QTRY_COMPARE(!left.isEmpty(), saysWhatLeft);
        }
    }

    void aRawLineClosedFromHereGoesAfterWhatWasSaid_data()
    {
        QTest::addColumn<int>("words");
        QTest::newRow("a few words") << 1;
        // (More than Windows takes at once while the far end reads nothing: the rest waits on the line's socket's
        // thread, which gives its socket one at a time, and ends the connection behind the last.)
        QTest::newRow("far more than Windows takes at once") << 400;
    }

    void aRawLineClosedFromHereGoesAfterWhatWasSaid()
    {
        QFETCH(int, words);
        RawPeer peer;
        DeviceLine::Where where;
        where.address = peer.address();
        DeviceLine::Limits limits;
        limits.goodbyeWithinMs = 4000; // (ended by itself at once: not by the reset after this)
        limits.mostUnsentBytes = qint64{4} * 1024 * 1024;
        limits.lateAfterMs = 5000; // (nor as late: the far end reads on this thread, a turn of its loop at a time)
        DeviceLine line(where, limits);
        line.receiveRaw();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy gone(&line, &DeviceLine::gone);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        QByteArray said;
        for (int one = 0; one < words; ++one) {
            const QByteArray word = one + 1 == words ? "last words"_ba : QByteArray(1000, 'w');
            QVERIFY(line.sayBytes(word));
            said += word;
        }
        QVERIFY(line.close());
        QCOMPARE(gone.size(), 0); // (never from inside close())
        QTRY_VERIFY_WITH_TIMEOUT(peer.ended, 3000);
        QCOMPARE(peer.heard.size(), said.size());
        QCOMPARE(peer.heard, said);
        QTRY_COMPARE(gone.size(), 1);
        QVERIFY(ended.isEmpty());
    }

    // A message said with a time (sayBytes' `by`) goes out by then or not at all, and that is looked at by the line's
    // own thread, where it goes out, however soon it was said here: said in its time, the line's thread held past it
    // before it takes it (as Windows or a busy PC may hold it), none of it goes, nothing is given the socket, and the
    // line ends Late, past its time. Said with time to spare, it goes. (The outside review of 0.2.1: over plain HTTP
    // a key's time was kept by a timer on the interface thread, and the thread that writes could write it later.)
    void aMessageSaidInItsTimeIsNotGivenItsSocketPastIt()
    {
        RawPeer peer;
        DeviceLine::Where where;
        where.address = peer.address();
        // (Nothing waits longer than its own limit before its time here: the message's time alone ends it.)
        DeviceLine::Limits limits;
        limits.lateAfterMs = 30'000;
        DeviceLine line(where, limits);
        line.receiveRaw();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        const qint64 first = line.mark();
        QVERIFY(line.sayBytes("first"_ba, QDeadlineTimer(10'000, Qt::PreciseTimer)));
        QTRY_COMPARE(peer.heard, "first"_ba);
        QVERIFY(line.givenPast(first));
        // Held past its time before the line's thread takes it.
        const std::shared_ptr<Gate> held = holdTheLinesThread();
        QVERIFY(held != nullptr);
        const qint64 late = line.mark();
        QVERIFY(line.sayBytes("late"_ba, QDeadlineTimer(200, Qt::PreciseTimer)));
        QTest::qWait(500);
        held->letGo();
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(ended.at(0).at(0).value<DeviceLine::End>(), DeviceLine::End::Late);
        QVERIFY(line.pastItsTime());
        QVERIFY(!line.givenPast(late));
        QTest::qWait(300);
        QCOMPARE(peer.heard, "first"_ba);
    }

    // A line reset from its own thread (cut, or ended) while its socket's thread is past its last look for that and
    // about to give the socket a message: it is looked at once more, under the lock the message is counted under, and
    // where the line was reset by then the message goes nowhere, and is not counted as given. So what givenPast says
    // of a line that has ended stays so, and a question of which nothing was given then may be asked on another line
    // (OwnLineReply: keys, which would be typed twice otherwise). That thread is put aside right there
    // (lines::aboutToGive) until the line is cut. (The outside review of 0.2.1.)
    void aLineResetAsItsThreadIsAboutToGiveAMessageGivesNothing_data()
    {
        QTest::addColumn<bool>("cut");
        QTest::newRow("cut meanwhile") << true;
        QTest::newRow("not cut") << false; // (put aside alone, it goes: the case holds that thread where it gives)
    }

    void aLineResetAsItsThreadIsAboutToGiveAMessageGivesNothing()
    {
        QFETCH(bool, cut);
        RawPeer peer;
        DeviceLine::Where where;
        where.address = peer.address();
        DeviceLine::Limits limits;
        limits.lateAfterMs = 120'000; // (nothing is late here)
        DeviceLine line(where, limits);
        line.receiveRaw();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        const auto aside = std::make_shared<Gate>();
        qkvm::core::lines::aboutToGive([aside] {
            aside->holdHere();
            return true;
        });
        const auto noMore = qScopeGuard([aside] {
            aside->letGo();
            qkvm::core::lines::aboutToGive({});
        });
        const qint64 before = line.mark();
        QVERIFY(line.sayBytes("keys"_ba));
        QVERIFY2(untilWithoutTheLoop([&aside] { return aside->fromNs.load() != 0; }),
                 "the line's thread was never about to give the message in a minute: it hung");
        QVERIFY(!line.givenPast(before));
        if (cut) {
            line.cut();
        }
        aside->letGo();
        if (cut) {
            QTRY_VERIFY_WITH_TIMEOUT(peer.ended, 20'000);
            QVERIFY(!line.givenPast(before));
            QCOMPARE(peer.heard, QByteArray());
        } else {
            QTRY_COMPARE_WITH_TIMEOUT(peer.heard, "keys"_ba, 20'000);
            QVERIFY(line.givenPast(before));
        }
        QVERIFY(!aside->timedOut);
    }

    void aRawLineToNobodyIsNotReached()
    {
        quint16 nobody = 0;
        {
            QTcpServer server;
            server.listen(QHostAddress::LocalHost);
            nobody = server.serverPort();
        }
        DeviceLine::Where where;
        where.address = QUrl(u"http://127.0.0.1:%1"_s.arg(nobody));
        DeviceLine line(where, {});
        line.receiveRaw();
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::NotReached);
    }

    // --- a line held to one address (Where::at: H1 of docs/amt-design.md) ------------------------------------------

    // It goes to that address alone, and is to its address's name in every other way (its Host here). The name is
    // "localhost", which both of this PC's loopback addresses answer to: another at ::1, at the very port, hears
    // nothing.
    void aLineHeldToOneAddressGoesThereAloneUnderItsName_data()
    {
        QTest::addColumn<bool>("overTls");
        QTest::newRow("in the clear") << false;
        QTest::newRow("over TLS") << true;
    }
    void aLineHeldToOneAddressGoesThereAloneUnderItsName()
    {
        QFETCH(bool, overTls);
        HandMadeLine device(overTls);
        const auto port = static_cast<quint16>(device.address().port());
        QTcpServer beside;
        QVERIFY(beside.listen(QHostAddress::LocalHostIPv6, port));
        int besideHeard = 0;
        connect(&beside, &QTcpServer::newConnection, this, [&besideHeard] { ++besideHeard; });
        QUrl named = device.address();
        named.setHost(u"localhost"_s);
        DeviceLine::Where where = signalling(named);
        where.at = QHostAddress(QHostAddress::LocalHost);
        if (overTls) {
            where.knownByCertificate = true;
            where.certificate = firstsSha256();
        }
        DeviceLine line(where, {});
        line.receiveText();
        const QSignalSpy in(&line, &DeviceLine::letIn);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        const QByteArray host = QByteArray("\r\nHost: localhost:") + QByteArray::number(port) + QByteArray("\r\n");
        QVERIFY(device.asking.contains(host));
        QCOMPARE(besideHeard, 0);
        // A raw line too.
        RawPeer raw;
        QUrl rawNamed = raw.address();
        rawNamed.setHost(u"localhost"_s);
        QTcpServer rawBeside;
        QVERIFY(rawBeside.listen(QHostAddress::LocalHostIPv6, static_cast<quint16>(rawNamed.port())));
        connect(&rawBeside, &QTcpServer::newConnection, this, [&besideHeard] { ++besideHeard; });
        DeviceLine::Where rawWhere;
        rawWhere.address = rawNamed;
        rawWhere.at = QHostAddress(QHostAddress::LocalHost);
        DeviceLine rawLine(rawWhere, {});
        rawLine.receiveRaw();
        const QSignalSpy rawIn(&rawLine, &DeviceLine::letIn);
        rawLine.open();
        QTRY_COMPARE(rawIn.size(), 1);
        QVERIFY(rawLine.sayBytes("RFB 003.008\n"_ba));
        QTRY_COMPARE(raw.heard, "RFB 003.008\n"_ba);
        QCOMPARE(besideHeard, 0);
    }

    // Over TLS it says the address's name (SNI), not the address it goes to (which TLS never says).
    void aLineHeldToOneAddressSaysItsNameToItsTls()
    {
        QTcpServer silent; // (takes the TLS's first words, and answers nothing)
        QVERIFY(silent.listen(QHostAddress::LocalHost));
        QByteArray heard;
        connect(&silent, &QTcpServer::newConnection, this, [&silent, &heard] {
            while (QTcpSocket* const one = silent.nextPendingConnection()) {
                connect(one, &QTcpSocket::readyRead, one, [one, &heard] { heard += one->readAll(); });
            }
        });
        DeviceLine::Where where = signalling(QUrl(u"https://localhost:%1"_s.arg(silent.serverPort())));
        where.knownByCertificate = true;
        where.certificate = firstsSha256();
        where.at = QHostAddress(QHostAddress::LocalHost);
        DeviceLine::Limits limits;
        limits.letInWithinMs = 1500;
        DeviceLine line(where, limits);
        line.receiveText();
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        // (A ClientHello: a record of the handshake's, 0x16, whole by its stated length.)
        const auto whole = [&heard] {
            return heard.size() >= 5 &&
                   heard.size() >= 5 + (static_cast<quint8>(heard.at(3)) * 256 + static_cast<quint8>(heard.at(4)));
        };
        QTRY_VERIFY(whole());
        QCOMPARE(heard.at(0), '\x16');
        QCOMPARE(serverNameIn(heard), "localhost"_ba);
        QTRY_COMPARE(ended.size(), 1);
    }

    // Held to an address where something shows a certificate other than the one its name is known by, or where its
    // name is known by none: refused there, and its asking never goes.
    void aLineHeldToOneAddressRefusesAnotherCertificateThere_data()
    {
        QTest::addColumn<bool>("known");
        QTest::addColumn<DeviceLine::End>("expected");
        QTest::newRow("known by another") << true << DeviceLine::End::CertificateChanged;
        QTest::newRow("known by none") << false << DeviceLine::End::CertificateUntrusted;
    }
    void aLineHeldToOneAddressRefusesAnotherCertificateThere()
    {
        QFETCH(bool, known);
        QFETCH(DeviceLine::End, expected);
        HandMadeLine device(true); // (it shows "first")
        QUrl named = device.address();
        named.setHost(u"localhost"_s);
        DeviceLine::Where where = signalling(named);
        where.knownByCertificate = known;
        where.certificate = known ? QCryptographicHash::hash("another PC's", QCryptographicHash::Sha256) : QByteArray();
        where.at = QHostAddress(QHostAddress::LocalHost);
        DeviceLine line(where, {});
        line.receiveText();
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), expected);
        QTest::qWait(100);
        QVERIFY(device.asking.isEmpty());
    }

    // An address with a zone is none a line is held to: it is not asked for (on this PC's own address here).
    void aLineHeldToAnAddressWithAZoneIsNotAsked()
    {
        RawPeer peer;
        DeviceLine::Where where;
        where.address = peer.address();
        where.at = QHostAddress(QHostAddress::LocalHostIPv6);
        where.at.setScopeId(u"1"_s);
        DeviceLine line(where, {});
        line.receiveRaw();
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::NotAsked);
    }

    void aRawLineNotLetInInItsTimeIsSilent()
    {
        // Taken, and its TLS never answered: a line that did not answer in time, not one to nobody (outside review).
        QTcpServer silent;
        QVERIFY(silent.listen(QHostAddress::LocalHost));
        QList<QTcpSocket*> held;
        connect(&silent, &QTcpServer::newConnection, this, [&silent, &held] {
            while (QTcpSocket* one = silent.nextPendingConnection()) {
                held.append(one);
            }
        });
        DeviceLine::Where where;
        where.address = QUrl(u"https://127.0.0.1:%1"_s.arg(silent.serverPort()));
        DeviceLine::Limits limits;
        limits.letInWithinMs = 600;
        DeviceLine line(where, limits);
        line.receiveRaw();
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::Silent);
        QVERIFY(!held.isEmpty());
    }

    // --- a line that reads bytes: a management controller's console (AMI's, at /kvm) ----------------------------

    void aLineThatReadsBytesHearsThemWholeAndSaysWhatItIsAndWhereFrom()
    {
        HandMadeLine device;
        device.besides += "Sec-WebSocket-Protocol: binary\r\n";
        DeviceLine::Where where = signalling(device.address());
        where.asking = "/kvm"_ba;
        where.cookie = "QSESSIONID=a1b2c3"_ba;
        DeviceLine line(where, {});
        line.receiveBytes("binary"_ba);
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy bytes(&line, &DeviceLine::bytesCame);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        QVERIFY(device.asking.contains("\r\nSec-WebSocket-Protocol: binary\r\n"));
        QVERIFY(device.asking.contains("\r\nOrigin: " + device.address().toString().toLatin1() + "\r\n"));
        QVERIFY(device.asking.contains("\r\nCookie: QSESSIONID=a1b2c3\r\n"));
        device.send('\x82', "\x17\x00\x00\x00\x00\x00\x02\x00"_ba);
        QTRY_COMPARE(bytes.size(), 1);
        QCOMPARE(bytes.first().first().toByteArray(), "\x17\x00\x00\x00\x00\x00\x02\x00"_ba);
        // ...and one in parts, whole.
        device.send('\x02', QByteArray(300, 'a'));
        device.send('\x00', QByteArray(300, 'b'));
        device.send('\x80', "end"_ba);
        QTRY_COMPARE(bytes.size(), 2);
        QCOMPARE(bytes.last().first().toByteArray(), QByteArray(300, 'a') + QByteArray(300, 'b') + "end"_ba);
        QVERIFY(ended.isEmpty());
    }

    void aLineHeldBackTakesNothingMoreUntilItIsLetGo_data()
    {
        QTest::addColumn<bool>("overTls");
        QTest::newRow("in the clear") << false;
        // (A server's console is over TLS: what waits is held by Qt hidden and in the clear, and by Windows, there.)
        QTest::newRow("over TLS") << true;
    }

    void aLineHeldBackTakesNothingMoreUntilItIsLetGo()
    {
        // (Review 3's HIGH 1, 2026-11-06: a server's console whose frames wait to be read on a thread of their own is
        // held back, as it was while the interface thread read them.) Held back from inside what it hands out, a line
        // hands out nothing more: what comes waits, in here no more than the line takes of one message, the rest with
        // Windows and then with whoever sends it. Let go, all of it comes in its order, a turn of the loop later.
        QFETCH(bool, overTls);
        HandMadeLine device(overTls);
        device.besides += "Sec-WebSocket-Protocol: binary\r\n";
        DeviceLine::Limits limits;
        limits.mostBytesASecond = qint64{64} * 1024 * 1024; // (as much as it may send: a console's)
        limits.mostMessagesASecond = 20000;
        DeviceLine::Where where = signalling(device.address());
        if (overTls) {
            where.knownByCertificate = true;
            where.certificate = firstsSha256();
        }
        DeviceLine line(where, limits);
        line.receiveBytes("binary"_ba);
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        QList<QByteArray> came;
        connect(&line, &DeviceLine::bytesCame, this, [&came, &line](const QByteArray& bytes) {
            came.append(bytes.first(std::min<qsizetype>(bytes.size(), 8)));
            if (came.size() == 1) {
                line.holdBack(true);
            }
        });
        line.open();
        QTRY_COMPARE(in.size(), 1);
        constexpr int messages = 512; // (of 64000 bytes each: 32 MB)
        for (int one = 0; one < messages; ++one) {
            device.send('\x82', QByteArray::number(one).rightJustified(8, '0') + QByteArray(64000 - 8, 'x'));
        }
        QTRY_COMPARE(came.size(), 1);
        QTest::qWait(400);
        QCOMPARE(came.size(), 1);
        QVERIFY2(device.waiting() > qint64{16} * 1024 * 1024, QByteArray::number(device.waiting()));
        line.holdBack(false);
        QCOMPARE(came.size(), 1); // (not from inside)
        // (However long a loaded PC takes over 32 MB, over TLS under the sanitizer or on Windows on Arm, 2026-11-19 and
        // 11-23: 285 of them in the 20 s this had. A line that stands still fails it.)
        const auto allCame = [&came] { return came.size() == messages; };
        const auto howMany = [&came] { return came.size(); };
        const bool moved = untilDoneWhileItMoves(allCame, howMany);
        QVERIFY2(moved, qPrintable(u"the line stood still a minute after it was let go: %1 came"_s.arg(came.size())));
        for (int one = 0; one < messages; ++one) {
            QCOMPARE(came.at(one), QByteArray::number(one).rightJustified(8, '0'));
        }
        QVERIFY(ended.isEmpty());
    }

    void roomTheLineGivesBackWhileItsThreadFindsNoneIsNotMissed()
    {
        // (Outside review 2, 2.1.) What the line holds of what came fills all its room, and what its socket's thread
        // took last left nothing in the socket. More comes: that thread finds no room for it, and is put aside right
        // there (lines::afterTheRoom), as Windows or a busier PC may put it aside. Meanwhile the line reads all it held
        // and gives its room back. When that thread goes on, what waits in its socket is taken, with nothing more sent:
        // whichever of the two looks last sees the other. (Looked at once and said after, the line found nothing said
        // yet and asked for nothing, and that thread then said it waited and was told nothing more: a VNC server that
        // waits for the next question sends nothing more, and a console stalled until its watch ended it.)
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this line's alone)
        FarEndOnItsOwnThread device(true);
        DeviceLine::Limits limits;
        limits.largestFrameBytes = 1024; // (the room, then, is that of the longest answer that lets a line in)
        constexpr qint64 room = 8192 + 4;
        DeviceLine::Where where;
        where.address = device.address();
        DeviceLine line(where, limits);
        line.receiveRaw();
        line.holdBack(true);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        qint64 came = 0;
        connect(&line, &DeviceLine::bytesCame, this, [&came](const QByteArray& bytes) { came += bytes.size(); });
        line.open();
        QTRY_VERIFY(line.isIn());
        QTRY_VERIFY(device.accepted());
        // All the room there is, taken off the socket by that thread, and nothing left in it.
        device.send(QByteArray(room, 'r'));
        QTest::qWait(500);
        QCOMPARE(came, qint64{0});
        // More comes, and that thread finds no room for it: put aside there (1), until it is let go on (2).
        auto aside = std::make_shared<std::atomic<int>>(0);
        qkvm::core::lines::afterTheRoom([aside](qint64 found) {
            if (found > 0) {
                return false;
            }
            aside->store(1);
            for (int waited = 0; aside->load() == 1 && waited < 10'000; ++waited) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return true;
        });
        const auto noMore = qScopeGuard([aside] {
            aside->store(2);
            qkvm::core::lines::afterTheRoom({});
        });
        constexpr qint64 more = 100;
        device.send(QByteArray(more, 'm'));
        for (int waited = 0; aside->load() == 0 && waited < 3000; ++waited) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        QVERIFY2(aside->load() == 1, "what came after never found the line's thread without room");
        // The line reads all it held, and gives its room back, while that thread is aside.
        line.holdBack(false);
        QTRY_COMPARE(came, room);
        QTest::qWait(200);
        aside->store(2);
        QTRY_COMPARE_WITH_TIMEOUT(came, room + more, 3000);
        QVERIFY(ended.isEmpty());
    }

    void aLineOverTlsReadsOnWhereQtKeptAPieceOfARecordAtItsBound_data()
    {
        QTest::addColumn<bool>("roomFilled");
        QTest::newRow("with room to spare") << false;
        // (What Qt makes of what it takes from Windows again then waits for the line's room, as anything does.)
        QTest::newRow("its room filled to the byte") << true;
    }

    void aLineOverTlsReadsOnWhereQtKeptAPieceOfARecordAtItsBound()
    {
        // Over TLS the socket's bound holds for what came hidden as well, in Qt's own socket below the one the line's
        // thread reads. Qt takes no more from Windows once that one was full as Windows said more came, and takes again
        // once a read empties it; and Qt's TLS (Windows' own, in Qt 6.12) reads 16 KiB of it at a time and decrypts a
        // record at a time. Where what it read left there a piece of a record shorter than the rest of that record, it
        // waited for the rest, which nothing took from Windows: the line stood still with room to spare (seen under
        // load on the Windows on Arm test PC, as aLineHeldBackTakesNothingMoreUntilItIsLetGo over TLS, 14 bytes left
        // there: the bound is four times 16 KiB and 14). Here the device's records make that happen every time. The
        // line is held back until it holds all its room and Qt has decrypted as much again, its own bound, in records
        // sent one by one, so that Qt's TLS has nothing of a record left; then that socket below fills to its bound
        // with records the first of which is so long that Qt's fourth read leaves those 14 bytes with more of their
        // record to come, and Windows holds more; then the line is let go. Where that socket below stands is seen, by
        // what the line's thread says Qt holds there (lines::whatWaitsHidden): full at the bound before the line is let
        // go, and the piece once Qt's TLS has read what it would, so that the case is the one it means, on a PC however
        // busy (outside review of 8053a53c, L1: taken from 300 ms of quiet, a thread put aside longer let go too soon),
        // and fails, not passes for nothing, with a Qt that reads otherwise (L2).
        QFETCH(bool, roomFilled);
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this line's alone)
        HandMadeLine device(true);
        device.besides += "Sec-WebSocket-Protocol: binary\r\n";
        DeviceLine::Limits limits;
        limits.mostBytesASecond = qint64{64} * 1024 * 1024; // (as much as it may send: a console's)
        limits.mostMessagesASecond = 20000;
        // The bound, as the line sets it (a whole frame of the largest message: readBufferFor), which is also the room
        // the line has, and Qt's own bound on what it decrypts; what Qt's TLS reads at a time, which is also the most a
        // record carries (Qt 6.12's: what it holds there before and after says whether Qt still does); and what is left
        // of the bound once Qt has read that as often as it fits.
        const qint64 bound = limits.largestFrameBytes + 14;
        constexpr qint64 aRead = 16384;
        const qint64 reads = bound / aRead;
        const qint64 piece = bound % aRead;
        DeviceLine::Where where = signalling(device.address());
        where.knownByCertificate = true;
        where.certificate = firstsSha256();
        DeviceLine line(where, limits);
        line.receiveBytes("binary"_ba);
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        QList<QByteArray> came;
        connect(&line, &DeviceLine::bytesCame, this, [&came, &line](const QByteArray& bytes) {
            came.append(bytes.first(std::min<qsizetype>(bytes.size(), 8)));
            if (came.size() == 1) {
                line.holdBack(true);
            }
        });
        // What the line's thread does: each look at the room (as it takes what came, which over TLS is each time Qt has
        // decrypted something), and the last room it found; whether it found Qt's socket below full at the bound at a
        // word of Windows' that more came; and the room it finds first, and what Qt holds hidden then, once it goes on
        // from where it is put aside below.
        struct Seen {
            std::atomic<int> takings{0};
            std::atomic<qint64> lastRoom{-1};
            std::atomic<bool> fullAtAWord{false};
            std::atomic<bool> wentOn{false};
            std::atomic<qint64> roomThen{-1};
            std::atomic<qint64> hiddenThen{-1};
        };
        const auto seen = std::make_shared<Seen>();
        qkvm::core::lines::afterTheRoom([seen](qint64 room) {
            seen->takings.fetch_add(1);
            seen->lastRoom.store(room);
            if (seen->wentOn.load()) {
                qint64 none = -1;
                seen->roomThen.compare_exchange_strong(none, room);
            }
            return false;
        });
        qkvm::core::lines::whatWaitsHidden([seen, bound](const void* message, bool taking, qint64 hidden) {
            if (taking && seen->wentOn.load()) {
                qint64 none = -1;
                seen->hiddenThen.compare_exchange_strong(none, hidden);
            } else if (!taking && hidden == bound && socketSays(message, FD_READ)) {
                seen->fullAtAWord.store(true);
            }
        });
        const auto noMore = qScopeGuard([] {
            qkvm::core::lines::afterTheRoom({});
            qkvm::core::lines::whatWaitsHidden({});
            qkvm::core::lines::beforeALook({});
        });
        line.open();
        QTRY_COMPARE(in.size(), 1);
        // A record the device makes of these alone, and how long it is on the line; and one sent once the one before
        // was decrypted and taken.
        const auto record = [&device](const QByteArray& bytes) {
            const qint64 before = device.hiddenSoFar();
            device.sendRaw(bytes);
            device.pushOut();
            return device.hiddenSoFar() - before;
        };
        const auto recordTaken = [&record, &seen](const QByteArray& bytes) {
            const int before = seen->takings.load();
            const qint64 onTheLine = record(bytes);
            const bool taken = QTest::qWaitFor([&seen, before] { return seen->takings.load() > before; }, 5000);
            return taken ? onTheLine : qint64{-1};
        };
        // The first message, alone in a record: the line hears it and is held back from inside. What that record is on
        // the line besides what it carries, every record of this line is (a header and a tag, and over TLS 1.3 a byte
        // that says what it is).
        const QByteArray first = "\x82\x08"_ba + QByteArray(8, '0');
        const qint64 firstOnTheLine = recordTaken(first);
        QVERIFY2(firstOnTheLine > 0, "the first record was never taken");
        QTRY_COMPARE(came.size(), 1);
        const qint64 besides = firstOnTheLine - first.size();
        // The records that fill the socket below: the first carries so much that Qt, having decrypted it after its
        // first read, has `left` bytes of the next; each full record after it, decrypted as Qt reads 16 KiB more,
        // leaves `besides` fewer, so that Qt's last read of 16 KiB falls short of its record by more than the piece.
        const qint64 left = ((reads - 2) * besides) + ((besides - piece) / 2);
        const qint64 firstCarries = aRead - left - besides;
        QVERIFY2(reads >= 3 && piece > 0 && besides > piece && besides < 256, QByteArray::number(besides));
        // What Qt decrypts of those before it waits for the rest, and what the line holds then of the message under
        // way: so much that that fills its room to the byte, or a thousand bytes.
        const qint64 decrypted = firstCarries + ((reads - 2) * aRead);
        const qint64 holds = roomFilled ? bound - decrypted : 1000;
        QVERIFY(holds > 0 && holds + decrypted <= bound);
        // How many full records the line takes its room of and Qt decrypts its bound of (it decrypts nothing more once
        // its decrypted buffer holds that much); where they end; and what the device sends: messages of bytes, each
        // beginning with its number, in frames that say their length in two bytes (130 to 65539 bytes), the one under
        // way there beginning `holds` bytes before, and much more behind it.
        const qint64 fullRecords = ((2 * bound) + aRead - 1) / aRead;
        const qint64 at = first.size() + (fullRecords * aRead);
        QByteArray stream = first;
        int messages = 1;
        const auto add = [&stream, &messages](qsizetype frame) {
            const qsizetype length = frame - 4;
            stream.append('\x82');
            stream.append(static_cast<char>(126));
            stream.append(static_cast<char>((length >> 8) & 0xFF));
            stream.append(static_cast<char>(length & 0xFF));
            stream.append(QByteArray::number(messages).rightJustified(8, '0'));
            stream.append(QByteArray(length - 8, 'x'));
            ++messages;
        };
        while (stream.size() < at - holds) {
            const qint64 toGo = at - holds - stream.size();
            add(toGo >= 16004 + 130 ? 16004 : toGo);
        }
        QCOMPARE(stream.size(), at - holds);
        add(60004);
        while (stream.size() < at + (6 * bound)) {
            add(16004);
        }
        for (qint64 one = 0; one < fullRecords; ++one) {
            const qint64 onTheLine = recordTaken(stream.mid(first.size() + (one * aRead), aRead));
            QCOMPARE(onTheLine, aRead + besides);
            if (one == 0) {
                QCOMPARE(seen->lastRoom.load(), bound); // (the room the line had, all of it: the bound laid out by)
            }
        }
        // Then the records that fill the socket below, and more: Qt decrypts none of them, and once Windows says more
        // came while that socket is full, Qt, finding it so, takes no more from Windows and hears nothing more of it.
        // That is seen, as the line's thread says what that socket holds at such a word.
        const int takenBefore = seen->takings.load();
        QCOMPARE(record(stream.mid(at, firstCarries)), firstCarries + besides);
        device.sendRaw(stream.sliced(at + firstCarries));
        device.pushOut();
        QVERIFY2(QTest::qWaitFor([&seen] { return seen->fullAtAWord.load(); }, 10'000),
                 "Qt's socket below never stood full at the line's bound as Windows said that more came");
        QCOMPARE(seen->takings.load(), takenBefore);
        QCOMPARE(came.size(), 1);
        // Let go, the line reads what it held and gives its room back, and its thread takes all Qt had decrypted; that
        // read has Qt look at the socket below by a call of its own, before which that thread is put aside until the
        // line's own thread has done with all it was handed (a call posted to it behind that has come back): then the
        // line holds `holds` bytes, and nothing waits for it, as Qt's TLS reads to the piece, which it leaves there.
        qkvm::core::lines::beforeALook([seen](const void* message) {
            if (message != nullptr) {
                return false; // (a message of Windows')
            }
            const auto back = std::make_shared<std::atomic<bool>>(false);
            QMetaObject::invokeMethod(
                QCoreApplication::instance(), [back] { back->store(true); }, Qt::QueuedConnection);
            for (int waited = 0; !back->load() && waited < 10'000; ++waited) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            seen->wentOn.store(true);
            return true;
        });
        line.holdBack(false);
        QTRY_VERIFY_WITH_TIMEOUT(seen->roomThen.load() >= 0 && seen->hiddenThen.load() >= 0, 10'000);
        QCOMPARE(seen->roomThen.load(), bound - holds);
        QCOMPARE(seen->hiddenThen.load(), piece);
        // ...and all of it comes, in its order. (Half a megabyte in all: here in a second at the most. A line that
        // stood still is said within the program's own time, with the twice as long that Qt then waits to say whether
        // more time would have done.)
        QTRY_COMPARE_WITH_TIMEOUT(came.size(), messages, 5000);
        for (int one = 0; one < messages; ++one) {
            QCOMPARE(came.at(one), QByteArray::number(one).rightJustified(8, '0'));
        }
        QVERIFY(ended.isEmpty());
    }

    void aLineOverTlsWhoseBoundIsALittleOver16KiBReadsOn()
    {
        // A line whose largest frame and its 14 bytes come a little over the 16 KiB Qt's TLS reads at a time, by fewer
        // bytes than a record has besides what it carries (16380 and 14: 16394), had a bound that the head of a whole
        // record fills: held back until its room and Qt's decrypted bound are full, in records sent one by one, its
        // socket below then filled to the bound with the head of a record, Windows holding more; let go, Qt's TLS read
        // 16 KiB of it and waited for the rest, more than was left there, taking nothing more from Windows, as that
        // socket had been full, and decrypted nothing, so nothing came to the line's thread to tell Qt to read on: the
        // line stood still (outside review of 8053a53c, L3: held by a comment alone). readBufferFor makes such a bound
        // that of the largest record, and all comes. The bound is the line's own, the room it has at first.
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this line's alone)
        HandMadeLine device(true);
        device.besides += "Sec-WebSocket-Protocol: binary\r\n";
        DeviceLine::Limits limits;
        limits.mostBytesASecond = qint64{64} * 1024 * 1024;
        limits.mostMessagesASecond = 20000;
        limits.largestFrameBytes = 16380;
        constexpr qint64 aRead = 16384; // (what Qt's TLS reads at a time, and the most a record carries)
        DeviceLine::Where where = signalling(device.address());
        where.knownByCertificate = true;
        where.certificate = firstsSha256();
        DeviceLine line(where, limits);
        line.receiveBytes("binary"_ba);
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        QList<QByteArray> came;
        connect(&line, &DeviceLine::bytesCame, this, [&came, &line](const QByteArray& bytes) {
            came.append(bytes.first(std::min<qsizetype>(bytes.size(), 8)));
            if (came.size() == 1) {
                line.holdBack(true);
            }
        });
        // Each look at the room, and the last room found; and whether Qt's socket below stood full at the bound at a
        // word of Windows' that more came.
        struct Seen {
            std::atomic<int> takings{0};
            std::atomic<qint64> lastRoom{-1};
            std::atomic<qint64> bound{-1};
            std::atomic<bool> fullAtAWord{false};
        };
        const auto seen = std::make_shared<Seen>();
        qkvm::core::lines::afterTheRoom([seen](qint64 room) {
            seen->takings.fetch_add(1);
            seen->lastRoom.store(room);
            return false;
        });
        qkvm::core::lines::whatWaitsHidden([seen](const void* message, bool taking, qint64 hidden) {
            if (!taking && hidden == seen->bound.load() && socketSays(message, FD_READ)) {
                seen->fullAtAWord.store(true);
            }
        });
        const auto noMore = qScopeGuard([] {
            qkvm::core::lines::afterTheRoom({});
            qkvm::core::lines::whatWaitsHidden({});
        });
        line.open();
        QTRY_COMPARE(in.size(), 1);
        const auto recordTaken = [&device, &seen](const QByteArray& bytes) {
            const int before = seen->takings.load();
            const qint64 hidden = device.hiddenSoFar();
            device.sendRaw(bytes);
            device.pushOut();
            const qint64 onTheLine = device.hiddenSoFar() - hidden;
            const bool taken = QTest::qWaitFor([&seen, before] { return seen->takings.load() > before; }, 5000);
            return taken ? onTheLine : qint64{-1};
        };
        // The first message alone, which holds the line back; and what the device sends: messages of bytes, each
        // beginning with its number, in frames of 4004 bytes, half a megabyte of them.
        const QByteArray first = "\x82\x08"_ba + QByteArray(8, '0');
        QVERIFY2(recordTaken(first) > 0, "the first record was never taken");
        QTRY_COMPARE(came.size(), 1);
        QByteArray stream = first;
        int messages = 1;
        while (stream.size() < first.size() + (32 * aRead)) {
            constexpr qsizetype length = 4000;
            stream.append('\x82');
            stream.append(static_cast<char>(126));
            stream.append(static_cast<char>((length >> 8) & 0xFF));
            stream.append(static_cast<char>(length & 0xFF));
            stream.append(QByteArray::number(messages).rightJustified(8, '0'));
            stream.append(QByteArray(length - 8, 'x'));
            ++messages;
        }
        // Full records, one by one, as long as the line takes its room of them and Qt decrypts its bound of them; the
        // first tells the bound, the room the line has then (none of it held).
        const qint64 firstTaken = recordTaken(stream.mid(first.size(), aRead));
        QVERIFY2(firstTaken > aRead, "the first full record was never taken");
        const qint64 bound = seen->lastRoom.load();
        seen->bound.store(bound);
        qInfo() << "the bound:" << bound << "a full record on the line:" << firstTaken;
        const qint64 fullRecords = ((2 * bound) + aRead - 1) / aRead;
        QVERIFY2(bound > aRead && fullRecords >= 2 && first.size() + ((fullRecords + 8) * aRead) < stream.size(),
                 QByteArray::number(bound));
        for (qint64 one = 1; one < fullRecords; ++one) {
            QCOMPARE(recordTaken(stream.mid(first.size() + (one * aRead), aRead)), firstTaken);
        }
        // Then the rest: Qt decrypts none of it, and its socket below fills to the bound as Windows says more came.
        const int takenBefore = seen->takings.load();
        device.sendRaw(stream.sliced(first.size() + (fullRecords * aRead)));
        device.pushOut();
        QVERIFY2(QTest::qWaitFor([&seen] { return seen->fullAtAWord.load(); }, 10'000),
                 "Qt's socket below never stood full at the line's bound as Windows said that more came");
        QCOMPARE(seen->takings.load(), takenBefore);
        QCOMPARE(came.size(), 1);
        // Let go: all of it comes, in its order.
        line.holdBack(false);
        QTRY_COMPARE_WITH_TIMEOUT(came.size(), messages, 5000);
        for (int one = 0; one < messages; ++one) {
            QCOMPARE(came.at(one), QByteArray::number(one).rightJustified(8, '0'));
        }
        QVERIFY(ended.isEmpty());
    }

    void whatALineSaidLastArrivesWhereItIsThrownAwayAfterItsGoodbyeOverMoreThanItTook_data()
    {
        // More than this program takes off a line that it does not read: the line's socket's thread takes what comes
        // as it comes (outside review 2.2), as far as there is room for it here and in its socket (one message's worth
        // each, and over TLS once more hidden), and the rest lies with Windows.
        QTest::addColumn<bool>("overTls");
        QTest::addColumn<int>("kilobytes");
        QTest::newRow("in the clear") << false << 160;
        QTest::newRow("over TLS") << true << 224;
    }

    void whatALineSaidLastArrivesWhereItIsThrownAwayAfterItsGoodbyeOverMoreThanItTook()
    {
        // A line closed and thrown away in the same breath, over what the device had sent and nobody read: Windows
        // resets a line that is closed over what it holds unread, and a far end that is Windows too then loses what
        // it had not taken yet. So what lies on the line is taken off it as the socket goes, and the device gets what
        // was said last and the goodbye, and the line's end in order.
        QFETCH(bool, overTls);
        QFETCH(int, kilobytes);
        HandMadeLine device(overTls);
        device.besides += "Sec-WebSocket-Protocol: binary\r\n";
        DeviceLine::Where where = signalling(device.address());
        if (overTls) {
            where.knownByCertificate = true;
            where.certificate = firstsSha256();
        }
        auto line = std::make_unique<DeviceLine>(where, DeviceLine::Limits{});
        line->receiveBytes("binary"_ba);
        const QSignalSpy in(line.get(), &DeviceLine::letIn);
        line->open();
        QTRY_COMPARE(in.size(), 1);
        const qsizetype heardBefore = device.afterAsking().size();
        for (int sent = 0; sent < kilobytes; sent += 32) {
            device.send('\x82', QByteArray(qsizetype{32} * 1024, 'k'));
        }
        device.pushOut();
        QThread::msleep(300); // (nothing of this thread's loop meanwhile: the line reads none of it)
        QVERIFY(line->sayBytes("last"_ba));
        QVERIFY(line->close());
        line.reset();
        QTRY_VERIFY_WITH_TIMEOUT(device.ended(), 10'000);
        // "last" (two bytes, four that hide it, four) and the goodbye (two, four, its two), each as a caller hides it.
        const QByteArray heard = device.afterAsking().mid(heardBefore);
        QCOMPARE(heard.size(), qsizetype{18});
        QCOMPARE(static_cast<quint8>(heard.at(0)), quint8{0x82});
        QCOMPARE(static_cast<quint8>(heard.at(10)), quint8{0x88});
    }

    // The outside review of 0.2.1, 1.15, the rest of it: the socket's thread takes what was said a few times over in
    // one call of its own (eight takings) and then asks itself to come back for the rest. A line closed and thrown away
    // while that thread is at its eighth taking had its end posted behind it and ahead of that call's return: the end
    // ran first, and the goodbye, said and not taken yet, went with what waited. The thread is put aside at each of
    // the eight messages it hands over (lines::aboutToGive, a step at a time: one message is said for each taking), and
    // once more where its call has taken all eight and is about to ask itself to come back (lines::aboutToRepost: the
    // second re-check of the outside review of 0.2.1, r1.9, which counted the messages handed to the socket for the
    // takings, and a socket that holds one gives the next from a turn of the loop of its own, outside the call). The
    // line is closed and thrown away there, and the thread is let go: all eight and the goodbye reach the device, in
    // order, each as it was said. Nothing here is aged by this case's own waits: the line is given the time a slow
    // PC takes (the limits that look at how long something waited).
    void aGoodbyeSaidWhileTheSocketsThreadIsAtItsEighthTakingStillGoesBeforeTheLineEnds()
    {
        struct Steps {
            std::mutex lock;
            std::condition_variable moved;
            int arrived = 0;
            int released = 0;
            bool atTheRepost = false;
            bool repostReleased = false;
            bool timedOut = false;
        };
        constexpr int takings = 8;
        HandMadeLine device;
        device.besides += "Sec-WebSocket-Protocol: binary\r\n";
        DeviceLine::Limits limits;
        limits.lateAfterMs = 10 * 60 * 1000;
        limits.goodbyeWithinMs = 10 * 60 * 1000;
        auto line = std::make_unique<DeviceLine>(signalling(device.address()), limits);
        line->receiveBytes("binary"_ba);
        const QSignalSpy in(line.get(), &DeviceLine::letIn);
        line->open();
        QTRY_COMPARE(in.size(), 1);
        const qsizetype heardBefore = device.afterAsking().size();
        const auto steps = std::make_shared<Steps>();
        // (Each message handed over from here on, the first eight held until the case lets that one go.)
        qkvm::core::lines::aboutToGive([steps] {
            std::unique_lock held(steps->lock);
            const int mine = ++steps->arrived;
            steps->moved.notify_all();
            if (mine <= takings &&
                !steps->moved.wait_for(held, std::chrono::minutes(1), [&] { return steps->released >= mine; })) {
                steps->timedOut = true;
            }
            return false;
        });
        // (And once, where the call that took the eight is about to ask for the rest.)
        qkvm::core::lines::aboutToRepost([steps] {
            std::unique_lock held(steps->lock);
            steps->atTheRepost = true;
            steps->moved.notify_all();
            if (!steps->moved.wait_for(held, std::chrono::minutes(1), [&] { return steps->repostReleased; })) {
                steps->timedOut = true;
            }
            return true;
        });
        const auto noMore = qScopeGuard([steps] {
            qkvm::core::lines::aboutToGive({});
            qkvm::core::lines::aboutToRepost({});
            {
                const std::scoped_lock held(steps->lock);
                steps->released = 1'000;
                steps->repostReleased = true;
            }
            steps->moved.notify_all();
        });
        const auto arrivedBy = [&steps](int number) {
            return untilWithoutTheLoop([&steps, number] {
                const std::scoped_lock held(steps->lock);
                return steps->arrived >= number;
            });
        };
        const auto letGoOf = [&steps](int number) {
            {
                const std::scoped_lock held(steps->lock);
                steps->released = number;
            }
            steps->moved.notify_all();
        };
        QVERIFY(line->sayBytes("m1"_ba));
        for (int taking = 1; taking < takings; ++taking) {
            QVERIFY2(arrivedBy(taking), "the line's thread never handed a message over in a minute: it hung");
            // (Said while that thread holds the one before: it takes it next, in the same call of its own.)
            QVERIFY(line->sayBytes("m"_ba + QByteArray::number(taking + 1)));
            letGoOf(taking);
        }
        QVERIFY2(arrivedBy(takings), "the line's thread never came to its eighth message in a minute: it hung");
        letGoOf(takings);
        // Its call has taken all eight and is about to ask itself to come back: put aside there.
        QVERIFY2(untilWithoutTheLoop([&steps] {
                     const std::scoped_lock held(steps->lock);
                     return steps->atTheRepost;
                 }),
                 "the line's thread never came to ask itself to come back after eight takings in a minute");
        // Closed and thrown away there: its goodbye is said and not taken, and its end is posted ahead of the call that
        // is asked for.
        QVERIFY(line->close());
        line.reset();
        {
            const std::scoped_lock held(steps->lock);
            steps->repostReleased = true;
        }
        steps->moved.notify_all();
        QTRY_VERIFY_WITH_TIMEOUT(device.ended(), 20'000);
        QVERIFY(!steps->timedOut);
        // Eight messages of two bytes, and the goodbye (two bytes, four that hide it, two), each as a caller hides it:
        // read as the device reads them, and each in the order it was said (the pair of two bytes that a reordering
        // would swap are the same size). Each as the kind of frame it is, and as it is sent: a message is a binary
        // frame (0x82), the goodbye a close (0x88), each hidden (the mask bit) and of two bytes; where the messages
        // went as text frames, a console that wants binary ones would turn them away, and the decoded words alone
        // would be the same (the third re-check of the outside review of 0.2.1, t1.7).
        const QByteArray heard = device.afterAsking().mid(heardBefore);
        QCOMPARE(heard.size(), qsizetype{72}); // (nine of eight bytes)
        QStringList said;
        qsizetype at = 0;
        while (at + 6 <= heard.size()) {
            const auto opcode = static_cast<quint8>(heard.at(at));
            const auto second = static_cast<quint8>(heard.at(at + 1));
            const qsizetype size = second & 0x7f;
            QVERIFY2((second & 0x80) != 0, "a frame that was not hidden (masked) as a caller's must be");
            QCOMPARE(size, qsizetype{2});
            QByteArray message;
            for (qsizetype place = 0; place < size && at + 6 + place < heard.size(); ++place) {
                message.append(static_cast<char>(heard.at(at + 6 + place) ^ heard.at(at + 2 + (place % 4))));
            }
            if (opcode == 0x88) {
                said.append(u"goodbye"_s);
            } else if (opcode == 0x82) {
                said.append(u"binary "_s + QString::fromLatin1(message));
            } else {
                said.append(u"opcode %1"_s.arg(static_cast<int>(opcode), 2, 16));
            }
            at += 6 + size;
        }
        QCOMPARE(at, heard.size());
        const QStringList want{u"binary m1"_s, u"binary m2"_s, u"binary m3"_s, u"binary m4"_s, u"binary m5"_s,
                               u"binary m6"_s, u"binary m7"_s, u"binary m8"_s, u"goodbye"_s};
        QCOMPARE(said, want);
    }

    void whatWaitedTooLongIsNotHandedOnWhereTheLinesOwnThreadWasHeldPastIt_data()
    {
        QTest::addColumn<bool>("muchWaits");
        QTest::addColumn<bool>("looked");
        QTest::addColumn<int>("behind"); // (said after the one that waits alone, one at a time as it)
        QTest::newRow("behind much that waits") << true << true << 0;
        QTest::newRow("where the one said last alone waits") << false << true << 0;
        // (Outside review of tls, L3: the guards behind the look before Qt, on their own. Without that look, Qt hands
        // on what its socket holds at the first word of Windows' it acts on; that is one message, and it is found late
        // as it leaves.)
        QTest::newRow("behind much that waits, no look before Qt") << true << false << 0;
        QTest::newRow("where the one said last alone waits, no look before Qt") << false << false << 0;
        // (2026-11-27: one more said behind the one that waits, a moment after it. Given to the socket while it held
        // the first, both would leave at Windows' word: the socket is given one message at a time, and only while it
        // holds nothing. Behind much that waits that is seen only where Windows' word comes to that thread before the
        // call that takes what was said last, which the case cannot choose: the removal of that rule went uncaught in
        // 3 of 8 runs once the hold was a gate, caught in 3 of 3 with the old hold of 700 ms. Here nothing waits to be
        // taken by then.)
        QTest::newRow("where one waits behind the one said first") << false << true << 1;
        QTest::newRow("where one waits behind the one said first, no look before Qt") << false << false << 1;
    }

    void whatWaitedTooLongIsNotHandedOnWhereTheLinesOwnThreadWasHeldPastIt()
    {
        // (Outside review 2.6, where review 2.2 put the line's socket.) The line's socket's thread is held past
        // lateAfterMs, as Windows holds it while it judges the certificate again (at a session ticket of TLS 1.3, a key
        // update, a renegotiation), and meanwhile the way comes back: the far end takes all that Windows had for it,
        // and Windows has room again. When that thread goes on, Qt would hand what it holds to Windows at the first
        // turn of its loop, before this program's watch on what waits has its own turn: what that loop takes from
        // Windows is looked at first, and of what had waited too long nothing leaves; the line ends Late there and then
        // (reset, so that Windows throws away whatever it held for it). This thread is busy meanwhile too. Without that
        // look (`looked` false: lines::looksBeforeQt), no more than the one message the socket was given leaves (it is
        // given one at a time, and only while it holds nothing), and it ends the line Late as it leaves. (Outside
        // review 2, 2.3: what went to Windows is seen where that thread hands it on, HandedToWindows, and the far end
        // is held to that by count; and that the line was found late on that thread, by the far end's reset before
        // this thread does anything with the line, whose own looks would find it late too.)
        // (2026-11-27: what is said comes to be late only where the case says so, never by how long a loaded PC takes
        // over saying it: the limit is a minute, and the line's clocks are moved on past it while its thread is held,
        // lines::clocksAhead, as a hold that long would. The hold is a gate the case opens once the far end took all
        // that Windows had for it, not a time.)
        QFETCH(bool, muchWaits);
        QFETCH(bool, looked);
        QFETCH(int, behind);
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this line's alone)
        FarEndOnItsOwnThread device;
        const HandedToWindows handed;
        DeviceLine::Limits limits;
        limits.lateAfterMs = 60'000;
        limits.mostUnsentBytes = qint64{64} * 1024 * 1024;
        const auto clocksBack = qScopeGuard([] { qkvm::core::lines::clocksAhead(0); });
        DeviceLine line(signalling(device.address()), limits);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_VERIFY(line.isIn());
        const qint64 asked = line.mark(); // (the asking: all that was said on it before it was let in)
        const int size = muchWaits ? 100 : 1000;
        const qint64 onTheLine = size + 8; // (its beginning, the four bytes that hide it, and itself, at the most)
        std::shared_ptr<Gate> held;
        if (muchWaits) {
            for (int one = 0; one < 3000; ++one) {
                QVERIFY(line.say(QByteArray(size, 'k')));
            }
            held = holdTheLinesThread();
            QVERIFY2(held != nullptr, "the line's thread was not held");
        } else {
            // One at a time, until one waits in the socket: Windows took each before it. (The one that waits is what
            // the socket holds, the only one it was given; `behind` are said behind it, and none of them goes, which
            // is seen below.) Held there.
            held = holdWithOneInTheSocket(line, handed, size, behind);
            QVERIFY2(held != nullptr, "no message came to wait in the socket, or the line's thread was not held");
        }
        const auto open = qScopeGuard([held] { held->letGo(); });
        const qint64 said = line.mark();
        // Held there, past lateAfterMs.
        qkvm::core::lines::looksBeforeQt(looked);
        const auto lookAgain = qScopeGuard([] { qkvm::core::lines::looksBeforeQt(true); });
        // The way comes back: the far end takes all that Windows had for it (all that thread handed it before the hold,
        // which it hands no more of while it is held), and Windows has room again. The line's clocks moved on past
        // lateAfterMs, that thread goes on; and this thread is busy until well after that.
        device.startReading();
        QVERIFY2(untilWithoutTheLoop([&] { return device.heard() >= handed.inAll() - asked; }),
                 "the far end never took all that Windows had for it: it hung");
        qkvm::core::lines::clocksAhead(limits.lateAfterMs + 1000);
        held->letGo();
        // Found late on that thread as it went on, and reset there: the far end hears the reset while this thread has
        // done nothing with the line since. Then what is said on the line is not said.
        QVERIFY2(resetBeforeThisThreadLooks(device), qPrintable(notReset(device)));
        QVERIFY(held->untilNs.load() != 0 && !held->timedOut);
        QVERIFY(!line.say("x"_ba));
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20'000); // (against a hang alone)
        QCOMPARE(ended.at(0).at(0).value<DeviceLine::End>(), DeviceLine::End::Late);
        // What went to Windows after that thread went on: nothing after the look, one message at the most without it.
        // And the far end heard no more than had gone to Windows: after the look, no more than had gone before.
        const qint64 before = handed.before(held->untilNs.load());
        const qint64 late = handed.inAll() - before;
        const QString seen = u"%1 bytes handed to Windows after that thread went on, %2 before it, of %3 said; %4 "
                             "reached the far end after the asking"_s.arg(late)
                                 .arg(before)
                                 .arg(said)
                                 .arg(device.heard());
        qInfo("%s", qPrintable(seen));
        QVERIFY2(looked ? late == 0 : late <= onTheLine, qPrintable(seen));
        QVERIFY2(device.heard() <= (looked ? before : handed.inAll()) - asked, qPrintable(seen));
        if (!muchWaits) {
            // All but the one the socket held went to Windows before the hold (and some of that one, where Windows had
            // room for part of it), and after the look nothing more. (Without the look, the rest of it may have gone,
            // late, as it ended the line.) And what was said behind it, none of it.
            const qint64 missing = said - handed.inAll();
            QVERIFY2((looked ? missing > 0 : missing >= 0) && missing <= (1 + behind) * onTheLine, qPrintable(seen));
            QVERIFY2(missing >= behind * onTheLine, qPrintable(seen));
        }
    }

    void aLineThatTakesNothingHoldsTheDeviceBackWhileItsUserIsBusy_data()
    {
        QTest::addColumn<bool>("shortTexts");
        QTest::addColumn<bool>("overTls");
        // (Outside review of tls, M1: kvmd's console line reads nothing, its awake line short texts alone.)
        QTest::newRow("a line that reads nothing, in the clear") << false << false;
        QTest::newRow("a line that reads nothing, over TLS") << false << true;
        QTest::newRow("a line that hears short texts, in the clear") << true << false;
        QTest::newRow("a line that hears short texts, over TLS") << true << true;
    }

    void aLineThatTakesNothingHoldsTheDeviceBackWhileItsUserIsBusy()
    {
        // A device floods a line that throws away what comes, while the thread the line lives on is busy: the line's
        // socket's thread takes no more off the line than the line has room for (a message's worth there and one
        // here), and the rest waits with Windows and then with the device, which is held back by that, as it was while
        // the socket was on this thread. Then the line takes what comes, and ends as more than a KVM has reason to send
        // in a second ends it.
        QFETCH(bool, shortTexts);
        QFETCH(bool, overTls);
        HandMadeLineElsewhere device(overTls);
        DeviceLine::Where where = signalling(device.address());
        if (overTls) {
            where.knownByCertificate = true;
            where.certificate = firstsSha256();
        }
        DeviceLine line(where, {});
        if (shortTexts) {
            line.hearShortTexts(512);
        }
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        constexpr int messages = 512; // (of 64000 bytes each: 32 MB)
        constexpr qint64 sent = qint64{messages} * (64000 + 4);
        device.sendMany(messages, 64000);
        QThread::msleep(2000); // (nothing of this thread's loop meanwhile)
        const qint64 waiting = device.waiting();
        QVERIFY2(waiting > sent * 3 / 4,
                 qPrintable(u"of %1 bytes sent, %2 still waited with the device"_s.arg(sent).arg(waiting)));
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 10'000);
        QCOMPARE(endOf(ended), DeviceLine::End::Misbehaved);
    }

    void whatWaitedTooLongIsNotHandedOnWhereTheLinesThreadIsPutAsideAfterItsLook_data()
    {
        QTest::addColumn<bool>("muchWaits");
        QTest::newRow("behind much that waits") << true;
        QTest::newRow("where the one said last alone waits") << false;
    }

    void whatWaitedTooLongIsNotHandedOnWhereTheLinesThreadIsPutAsideAfterItsLook()
    {
        // (Outside review of tls, L3.) As the case above, but the line's socket's thread is put aside after its look
        // at Windows' word that it has room again, before Qt hands on what the socket holds (lines::afterALook): as
        // Windows or a busier PC may put it aside, and no look of this program's can come closer to Qt's own work.
        // Of what waited too long, no more than the one message the socket was given can leave then (it is given one
        // at a time, and only while it holds nothing), and that one is found late as it leaves: the line ends Late
        // there, and is reset. (Seen as the case above sees it: outside review 2, 2.3.)
        QFETCH(bool, muchWaits);
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this line's alone)
        FarEndOnItsOwnThread device;
        const HandedToWindows handed;
        DeviceLine::Limits limits;
        // (Nothing is late before that thread is put aside, however long a loaded PC takes over saying much in a
        // breath: the look itself would find it late first, a road of the case above. 1500 ms was not enough on the
        // builders' VMs, 2026-11-19 and 11-24: the line's own thread found it late before Windows' word came. A minute,
        // and the line's clocks moved on past it while that thread is put aside, as the case above.)
        limits.lateAfterMs = 60'000;
        limits.mostUnsentBytes = qint64{64} * 1024 * 1024;
        const auto clocksBack = qScopeGuard([] { qkvm::core::lines::clocksAhead(0); });
        DeviceLine line(signalling(device.address()), limits);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_VERIFY(line.isIn());
        const qint64 asked = line.mark(); // (the asking)
        const int size = muchWaits ? 100 : 1000;
        const qint64 onTheLine = size + 8; // (its beginning, the four bytes that hide it, and itself, at the most)
        if (muchWaits) {
            // (More than Windows takes on this PC's own address while the far end reads nothing: some waits here.)
            for (int one = 0; one < 3000; ++one) {
                QVERIFY(line.say(QByteArray(size, 'k')));
            }
            QTest::qWait(200);
            QVERIFY2(line.waitedMs() >= 150, QByteArray::number(line.waitedMs()).constData());
        }
        // One at a time, until one waits in the socket, as the case above, with the line's thread held there until it
        // is put aside below: Windows' word that it has room again is then to come.
        std::shared_ptr<Gate> held;
        if (!muchWaits) {
            held = holdWithOneInTheSocket(line, handed, size, 0);
            QVERIFY2(held != nullptr, "no message came to wait in the socket, or the line's thread was not held");
        }
        // Put aside at Windows' word that it has room again, once the far end reads again, until the case lets it go:
        // past lateAfterMs, by the line's clocks moved on meanwhile.
        const auto aside = std::make_shared<Gate>();
        const auto open = qScopeGuard([aside] { aside->letGo(); });
        qkvm::core::lines::afterALook([aside](const void* message) {
            if (!socketSays(message, FD_WRITE)) {
                return false;
            }
            aside->holdHere();
            return true;
        });
        const auto noMore = qScopeGuard([] { qkvm::core::lines::afterALook({}); });
        if (held != nullptr) {
            held->letGo();
        }
        device.startReading();
        // (This thread busy until well after that thread went on: its own watch would find the line late first.)
        QVERIFY2(untilWithoutTheLoop([&aside] { return aside->fromNs.load() != 0; }),
                 "Windows' word that it had room again never came to the line's thread in a minute: it hung");
        qkvm::core::lines::clocksAhead(limits.lateAfterMs + 1000);
        aside->letGo();
        // Found late on that thread as it went on, and reset there, while this thread has done nothing with the line
        // since; then what is said on the line is not said.
        QVERIFY2(resetBeforeThisThreadLooks(device), qPrintable(notReset(device)));
        QVERIFY(aside->untilNs.load() != 0 && !aside->timedOut);
        QVERIFY(!line.say("x"_ba));
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20'000); // (against a hang alone)
        QCOMPARE(ended.at(0).at(0).value<DeviceLine::End>(), DeviceLine::End::Late);
        // No more than the one message its socket held went to Windows after that thread went on; and the far end
        // heard no more than went to Windows.
        const qint64 late = handed.inAll() - handed.before(aside->untilNs.load());
        const QString seen = u"%1 bytes handed to Windows after that thread went on, of one message of %2 at the most; "
                             "%3 of %4 reached the far end after the asking"_s.arg(late)
                                 .arg(onTheLine)
                                 .arg(device.heard())
                                 .arg(handed.inAll() - asked);
        qInfo("%s", qPrintable(seen));
        QVERIFY2(late <= onTheLine, qPrintable(seen));
        QVERIFY2(device.heard() <= handed.inAll() - asked, qPrintable(seen));
    }

    void aLineCutWhileItsThreadIsPutAsideHandsNothingMoreOn()
    {
        // (Outside review of tls, L3 and L2.) The line's socket's thread is put aside at a message its loop took from
        // Windows (here: that the device sent something; lines::afterALook), and meanwhile the way comes back (Windows'
        // word that it has room again waits behind that message) and the line is cut here: the call that tells that
        // thread so may wait behind Windows' word. At whichever of the two comes first, the line is reset on its own
        // thread before Qt has it (at that word, by the look before Qt), so that what the socket held never goes:
        // nothing more of a line that ended is handed to Windows. (Seen where that thread hands it on, and the far end
        // held to that by count: outside review 2, 2.3. Which of the two comes first this case does not choose, as
        // Qt's loop keeps no one order for them: a removal of the look's own reset was caught in one of two runs. The
        // case below chooses it: aLineCutWhileItsThreadIsPutAsideBeforeItsLookHandsNothingMoreOn.)
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this line's alone)
        FarEndOnItsOwnThread device;
        const HandedToWindows handed;
        DeviceLine::Limits limits;
        limits.lateAfterMs = 60'000; // (nothing is late here)
        limits.mostUnsentBytes = qint64{64} * 1024 * 1024;
        DeviceLine line(signalling(device.address()), limits);
        line.open();
        QTRY_VERIFY(line.isIn());
        const qint64 asked = line.mark(); // (the asking)
        // One at a time, until one waits in the socket (holdWithOneInTheSocket), with the line's thread held there
        // until it is put aside below.
        const std::shared_ptr<Gate> held = holdWithOneInTheSocket(line, handed, 1000, 0);
        QVERIFY2(held != nullptr, "no message came to wait in the socket, or the line's thread was not held");
        // (Put aside until the case lets it go, after the cut: a gate, not a time, 2026-11-27.)
        const auto aside = std::make_shared<Gate>();
        const auto open = qScopeGuard([aside] { aside->letGo(); });
        qkvm::core::lines::afterALook([aside](const void* message) {
            if (!socketSays(message, FD_READ)) {
                return false;
            }
            aside->holdHere();
            return true;
        });
        const auto noMore = qScopeGuard([] { qkvm::core::lines::afterALook({}); });
        held->letGo();
        device.send("\x81\x01x"_ba); // (a short text, which the line throws away)
        QVERIFY2(untilWithoutTheLoop([&aside] { return aside->fromNs.load() != 0; }),
                 "Windows' word that something came never reached the line's thread in a minute: it hung");
        device.startReading();
        QVERIFY2(untilWithoutTheLoop([&device] { return device.heard() > 0; }),
                 "the far end took nothing of what Windows held in a minute: it hung");
        std::this_thread::sleep_for(std::chrono::milliseconds(100)); // (its room is free again, and it says so behind)
        QVERIFY(aside->untilNs.load() == 0);
        line.cut();
        aside->letGo();
        QTRY_COMPARE_WITH_TIMEOUT(device.end(), "reset"_ba, 20'000); // (against a hang alone)
        QVERIFY(aside->untilNs.load() != 0 && !aside->timedOut);
        const qint64 before = handed.before(aside->untilNs.load());
        const QString seen = u"%1 bytes handed to Windows after the line was cut, %2 before; %3 reached the far end "
                             "after the asking"_s.arg(handed.inAll() - before)
                                 .arg(before)
                                 .arg(device.heard());
        qInfo("%s", qPrintable(seen));
        QVERIFY2(handed.inAll() == before, qPrintable(seen));
        QVERIFY2(device.heard() <= before - asked, qPrintable(seen));
    }

    void aLineCutWhileItsThreadIsPutAsideBeforeItsLookHandsNothingMoreOn_data()
    {
        QTest::addColumn<bool>("cut");
        QTest::newRow("cut meanwhile") << true;
        // (Not cut, Qt hands on what the socket holds at that very word: the case puts that thread aside where Qt
        // would hand it on.)
        QTest::newRow("not cut") << false;
    }

    void aLineCutWhileItsThreadIsPutAsideBeforeItsLookHandsNothingMoreOn()
    {
        // (Review cx2-cxl, L1, of the outside review of tls, L2.) As the case above, but the line's socket's thread is
        // put aside at Windows' word that its socket has room again before the look before Qt looks at anything
        // (lines::beforeALook), and the line is cut here meanwhile: the call that tells that thread so waits behind
        // that word, so that only the look can reset the line there before Qt hands on what the socket holds. Nothing
        // more goes to Windows. (Seen where that thread hands it on, and the far end held to that by count.)
        QFETCH(bool, cut);
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this line's alone)
        FarEndOnItsOwnThread device;
        const HandedToWindows handed;
        DeviceLine::Limits limits;
        limits.lateAfterMs = 60'000; // (nothing is late here)
        limits.mostUnsentBytes = qint64{64} * 1024 * 1024;
        DeviceLine line(signalling(device.address()), limits);
        line.open();
        QTRY_VERIFY(line.isIn());
        const qint64 asked = line.mark(); // (the asking)
        // One at a time, until one waits in the socket, and Windows has no room for it (holdWithOneInTheSocket), with
        // the line's thread held there until it is put aside below.
        const std::shared_ptr<Gate> held = holdWithOneInTheSocket(line, handed, 1000, 0);
        QVERIFY2(held != nullptr, "no message came to wait in the socket, or the line's thread was not held");
        // Put aside at Windows' word that it has room again, once the far end reads, until it is let go on (a gate,
        // with a minute's bound against a hang alone).
        const auto aside = std::make_shared<Gate>();
        qkvm::core::lines::beforeALook([aside](const void* message) {
            if (!socketSays(message, FD_WRITE)) {
                return false;
            }
            aside->holdHere();
            return true;
        });
        const auto noMore = qScopeGuard([aside] {
            aside->letGo();
            qkvm::core::lines::beforeALook({});
        });
        held->letGo();
        device.startReading();
        QVERIFY2(untilWithoutTheLoop([&aside] { return aside->fromNs.load() != 0; }),
                 "Windows' word that it had room again never came to the line's thread in a minute: it hung");
        if (cut) {
            line.cut();
        }
        aside->letGo();
        QVERIFY2(untilWithoutTheLoop([&aside] { return aside->untilNs.load() != 0; }),
                 "the line's thread never went on: it hung");
        QVERIFY(!aside->timedOut);
        if (cut) {
            QTRY_COMPARE_WITH_TIMEOUT(device.end(), "reset"_ba, 20'000); // (against a hang alone)
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(handed.inAll() > handed.before(aside->untilNs.load()), 20'000);
        }
        const qint64 before = handed.before(aside->untilNs.load());
        const QString seen = u"%1 bytes handed to Windows after that thread went on, %2 before; %3 reached the far end "
                             "after the asking"_s.arg(handed.inAll() - before)
                                 .arg(before)
                                 .arg(device.heard());
        qInfo("%s", qPrintable(seen));
        if (cut) {
            QVERIFY2(handed.inAll() == before, qPrintable(seen));
        }
        QVERIFY2(device.heard() <= handed.inAll() - asked, qPrintable(seen));
    }

    void aLineThrownAwayNeitherClosedNorCutHandsNothingMoreOn_data()
    {
        QTest::addColumn<bool>("in");
        QTest::newRow("its asking, which says who asks") << false;
        QTest::newRow("what was said once it was let in") << true;
    }

    void aLineThrownAwayNeitherClosedNorCutHandsNothingMoreOn()
    {
        // (Outside review 2, 2.2.) A line is thrown away (its destructor: deleteLater, or its owner's end, as kvmd's
        // AwakeLine goes) neither closed nor cut, while its socket's thread is held, as Windows holds it while it
        // judges the certificate again a moment after the handshake, and something said on it waits for that thread:
        // the asking, with the cookie that says who asks in it (a Proxmox guest's API token, on its line), or what was
        // said once it was in. Nothing of that goes to Windows once the thread is let go: the line is reset there, as
        // a cut one is. (Before, that thread handed it all over then, with no time limit, and closed the line behind
        // it.)
        QFETCH(bool, in);
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this line's alone)
        FarEndOnItsOwnThread device;
        const HandedToWindows handed;
        DeviceLine::Limits limits;
        limits.letInWithinMs = 10'000;
        limits.lateAfterMs = 60'000; // (nothing is late here)
        auto line = std::make_unique<DeviceLine>(signalling(device.address()), limits);
        line->open();
        if (in) {
            QTRY_VERIFY(line->isIn());
            device.startReading();
        } else {
            // That thread connects and tells this one, which does not turn its loop yet: the asking is made when it
            // does, and that thread is held by then.
            for (int waited = 0; !device.accepted() && waited < 5000; ++waited) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            QVERIFY(device.accepted());
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        const qint64 before = line->mark();
        const std::vector<std::shared_ptr<Held>> holding = holdLinesThreads(1000, 1);
        QVERIFY(!holding.empty());
        if (in) {
            QVERIFY(line->say("a key"_ba));
        } else {
            QTRY_VERIFY(line->mark() > 0); // (the asking, handed to that thread)
        }
        QVERIFY(line->mark() > before);
        QVERIFY(holding.front()->untilNs.load() == 0); // (still held)
        line.reset();
        device.startReading();
        QTRY_VERIFY_WITH_TIMEOUT(!device.end().isEmpty(), 5000);
        QVERIFY(holding.front()->untilNs.load() != 0);
        const qint64 handedBefore = handed.before(holding.front()->untilNs.load());
        const QString seen = u"%1 bytes handed to Windows after that thread was let go, %2 before; of the asking %3 "
                             "came, and %4 after it"_s.arg(handed.inAll() - handedBefore)
                                 .arg(handedBefore)
                                 .arg(device.askingCame())
                                 .arg(device.heard());
        qInfo("%s", qPrintable(seen));
        QVERIFY2(handed.inAll() == handedBefore, qPrintable(seen));
        QVERIFY2(in ? device.heard() == 0 : device.askingCame() == 0, qPrintable(seen));
        QCOMPARE(device.end(), "reset"_ba);
    }

    void aLinesThreadKeepsItsLoopUntilThePostOfItsEndIsOver_data()
    {
        QTest::addColumn<QString>("how");
        QTest::newRow("thrown away neither closed nor cut") << u"thrown away"_s; // (kvmd's AwakeLine goes so)
        QTest::newRow("closed, and thrown away before it has gone") << u"closed"_s;
        QTest::newRow("cut, and thrown away") << u"cut"_s;
        QTest::newRow("ended by the device, and thrown away") << u"ended by the device"_s;
        QTest::newRow("thrown away while Windows holds its thread") << u"held"_s;
    }

    void aLinesThreadKeepsItsLoopUntilThePostOfItsEndIsOver()
    {
        // A line that goes posts its end to its socket's thread, which ends that thread (Wire::end). Qt's post
        // (QCoreApplication::postEvent) puts the call in that thread's list and only then, outside its own lock, wakes
        // that thread's loop: where the thread took the call meanwhile, ended, and let go of its loop, Qt woke a loop
        // that was gone (an access violation in ~DeviceLine, one run of 450 of test_engine_native_video's
        // aStallOfAHundredMsLosesNoPicture on the build box, three at a time with real windows, 2026-11-24: in that
        // loop's wake-up, on what was let go). The thread that posts is held here right after the call is in that
        // list, as Windows may hold it inside Qt's post (lines::afterAPostThatMayEndIt), until the line's thread has
        // taken its end and is ending, and a second more: that thread does not let go of its loop meanwhile, however
        // the line went. And the line's end waits for none of that thread's (a thread Windows holds: the line goes at
        // once all the same, and the thread ends once Windows lets it go).
        //
        // That hold alone, after the whole post, shows that the lock is held from then on, not that the post was made
        // under it: an end posted first and the lock taken after (the line posting its end itself and then
        // letGo(thread, {}), or letGo taking the lock after the post) is held there too, as the poster takes the lock
        // long before the line's thread can take its end and end (outside review of 2f2d1552, L1). So the poster is
        // also held under that lock right before the end is posted (lines::beforeAPostThatMayEndIt), for a second by
        // the clock: the line's thread does not begin to end meanwhile, which one that had its end already does well
        // within that (and then waits in its count-out for this lock). The end is posted after the lock is taken, and
        // the lock is still held after the post: the post was made under it.
        // (aCallThatMayEndALinesThreadIsPostedUnderTheLockThatThreadTakesAsItEnds holds a poster inside the post.)
        QFETCH(QString, how);
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this line's alone)
        FarEndOnItsOwnThread device;
        DeviceLine::Limits limits;
        limits.lateAfterMs = 60'000; // (nothing is late here)
        auto line = std::make_unique<DeviceLine>(signalling(device.address()), limits);
        QSignalSpy ended(line.get(), &DeviceLine::ended);
        line->open();
        QTRY_VERIFY(line->isIn());
        device.startReading();
        std::vector<std::shared_ptr<Held>> holding;
        if (how == u"closed"_s) {
            QVERIFY(line->close()); // (the device never answers its goodbye: the line has not gone)
        } else if (how == u"cut"_s) {
            line->cut();
        } else if (how == u"ended by the device"_s) {
            device.endItsSide();
            QTRY_COMPARE(ended.count(), 1);
            QCOMPARE(endOf(ended), DeviceLine::End::Fell);
        } else if (how == u"held"_s) {
            holding = holdLinesThreads(1000, 1);
            QVERIFY(!holding.empty());
        }
        struct Seen {
            std::atomic<bool> before{false};              // the poster was held under the lock before the post
            std::atomic<bool> endingBeforeThePost{false}; // and the line's thread began to end meanwhile
            std::atomic<bool> posted{false};
            std::atomic<bool> loopAtThePost{false}; // the line's thread had its loop as the poster was held
            std::atomic<bool> ending{false};        // it took its end and began to end meanwhile
            std::atomic<bool> loopKept{false};      // and still had its loop a second after that
        };
        const auto seen = std::make_shared<Seen>();
        const bool waitForIt = how != u"held"_s;
        qkvm::core::lines::beforeAPostThatMayEndIt([seen, waitForIt](const QThread* thread) {
            seen->before = true;
            if (!waitForIt) {
                return true; // (a thread Windows holds takes nothing meanwhile, its end or any other)
            }
            // (By the clock, as below. Nothing but its end ends a line's thread: Wire::end.)
            const qint64 heldBy = nowNs() + qint64{1'000'000'000};
            while (!thread->isFinished() && nowNs() < heldBy) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            seen->endingBeforeThePost = thread->isFinished();
            return true;
        });
        qkvm::core::lines::afterAPostThatMayEndIt([seen, waitForIt](const QThread* thread) {
            seen->posted = true;
            seen->loopAtThePost = thread->eventDispatcher() != nullptr;
            if (!waitForIt) {
                return true; // (a thread Windows holds takes its end only once Windows lets it go)
            }
            // (By the clock: a sleep of Windows' may run 15.6 ms.)
            const qint64 endingBy = nowNs() + qint64{5'000'000'000};
            while (!thread->isFinished() && nowNs() < endingBy) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            seen->ending = thread->isFinished();
            // (A thread that is not held lets go of its loop within microseconds of its beginning to end.)
            const qint64 keptBy = nowNs() + qint64{1'000'000'000};
            while (thread->eventDispatcher() != nullptr && nowNs() < keptBy) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            seen->loopKept = thread->eventDispatcher() != nullptr;
            return true;
        });
        const auto noMore = qScopeGuard([] {
            qkvm::core::lines::beforeAPostThatMayEndIt({});
            qkvm::core::lines::afterAPostThatMayEndIt({});
        });
        QElapsedTimer went;
        went.start();
        line.reset();
        const qint64 wentMs = went.elapsed();
        QVERIFY2(seen->posted.load(), "no end was posted to the line's thread");
        if (waitForIt) {
            QVERIFY2(seen->ending.load(), "the line's thread did not take its end and begin to end in 5 s");
            QVERIFY2(seen->loopAtThePost.load() && seen->loopKept.load(),
                     "the line's thread ended, and let go of its loop, while its end was still being posted to it: "
                     "Qt's post wakes that loop after the call is in its list");
            QVERIFY2(!seen->endingBeforeThePost.load(),
                     "the line's thread began to end while the poster held the lock its end is posted under, before "
                     "that post: the end was posted before the lock was taken");
            QVERIFY2(seen->before.load(), "the line's end was not posted under the lock (lines::letGo with its end)");
        } else {
            QVERIFY(seen->before.load());
            QVERIFY(holding.front()->untilNs.load() == 0); // (still held as the line went)
            QVERIFY2(wentMs < 500, qPrintable(u"the line took %1 ms to go, its thread held"_s.arg(wentMs)));
            QVERIFY(seen->loopAtThePost.load());
        }
        QTRY_VERIFY_WITH_TIMEOUT(qkvm::core::lines::running() == 0, 5000); // (and the thread ends after the post)
    }

    void aCallThatMayEndALinesThreadIsPostedUnderTheLockThatThreadTakesAsItEnds_data()
    {
        QTest::addColumn<bool>("asItsEnd");
        QTest::newRow("its end, as its line lets go of it (lines::letGo)") << true;
        QTest::newRow("a call by which it may end (lines::postWhatMayEndIt)") << false;
    }

    void aCallThatMayEndALinesThreadIsPostedUnderTheLockThatThreadTakesAsItEnds()
    {
        // What lines::letGo and lines::postWhatMayEndIt are given to post is posted under the lock a line's thread
        // takes as it ends, before Qt lets go of its loop (aLinesThreadKeepsItsLoopUntilThePostOfItsEndIsOver says
        // why). Here that post is the case's own, with no seam: a call that ends the thread as Wire::end does, and the
        // poster then held inside the post itself, right after the call is in the thread's list, as Windows may hold
        // it inside Qt's post, until the thread has taken the call and is ending, and a second more. The thread does
        // not let go of its loop meanwhile: the post was made under that lock, wherever the lock is taken (outside
        // review of 2f2d1552, L1: a lock taken after the post, or let go of around it).
        QFETCH(bool, asItsEnd);
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this one's alone)
        QThread* const thread = qkvm::core::lines::aThreadOfItsOwn(u"qKVM device line"_s, u"127.0.0.1:9"_s);
        QVERIFY(thread != nullptr);
        auto* const there = new QObject; // NOLINT(cppcoreguidelines-owning-memory): let go of on that thread, below
        there->moveToThread(thread);
        struct Seen {
            std::atomic<bool> posted{false};
            std::atomic<bool> ending{false};   // the thread took the call and began to end as the poster was held
            std::atomic<bool> loopKept{false}; // and still had its loop a second after that
        };
        const auto seen = std::make_shared<Seen>();
        // Where the case's own post was not made (a failure before it; a letGo or postWhatMayEndIt that never makes
        // it), the thread is ended all the same, so that no later case waits 10 s for it and fails, and the first
        // failure stays the one in the log (outside review of 34f3c923, L2). By nothing the case tests: `there` let
        // go of by a post that does not end the thread, and then the thread told to quit, which wakes its loop only
        // under Qt's own lock, the one the thread leaves its loop under (QThread::exit), so never a loop that is gone.
        const auto endedAnyway = qScopeGuard([thread, there, seen] {
            if (!seen->posted.load()) {
                there->deleteLater();
                thread->quit();
            }
        });
        // (Qt wakes no loop that is not there yet: the thread makes it as it begins.)
        QVERIFY(QTest::qWaitFor([thread] { return thread->eventDispatcher() != nullptr; }, 5000));
        const auto post = [thread, there, seen] {
            QMetaObject::invokeMethod(
                there,
                [there] {
                    there->deleteLater();
                    there->thread()->quit();
                },
                Qt::QueuedConnection);
            seen->posted = true;
            // (By the clock: a sleep of Windows' may run 15.6 ms.)
            const qint64 endingBy = nowNs() + qint64{5'000'000'000};
            while (!thread->isFinished() && nowNs() < endingBy) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            seen->ending = thread->isFinished();
            // (A thread that is not held lets go of its loop within microseconds of its beginning to end.)
            const qint64 keptBy = nowNs() + qint64{1'000'000'000};
            while (thread->eventDispatcher() != nullptr && nowNs() < keptBy) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            seen->loopKept = thread->eventDispatcher() != nullptr;
        };
        if (asItsEnd) {
            qkvm::core::lines::letGo(thread, post);
        } else {
            qkvm::core::lines::postWhatMayEndIt(thread, post);
        }
        QVERIFY2(seen->posted.load(), "what was given to post was not posted");
        QVERIFY2(seen->ending.load(), "the thread did not take the call and begin to end in 5 s");
        QVERIFY2(seen->loopKept.load(),
                 "the thread ended, and let go of its loop, while the call that ended it was still being posted to "
                 "it: that post was not made under the lock the thread takes as it ends");
        QTRY_VERIFY_WITH_TIMEOUT(qkvm::core::lines::running() == 0, 5000); // (and the thread ends after the post)
    }

    void whatIsSaidBeforeALineIsLetInIsNotHeldToTheLateLimit()
    {
        // (Outside review of tls, L1.) The asking goes when the line's socket's thread takes it: where that thread is
        // held then (Windows judging the certificate again at a session ticket of TLS 1.3, a moment after the
        // handshake), the asking waits behind it. It is no input: it is not held to Limits::lateAfterMs, which would
        // end a sound line Late before it was let in, and again at every try (Limits::letInWithinMs bounds that part).
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000)); // (this line's alone)
        FarEndOnItsOwnThread device;
        const HandedToWindows handed;
        DeviceLine::Limits limits;
        limits.lateAfterMs = 300;
        limits.letInWithinMs = 10'000;
        DeviceLine line(signalling(device.address()), limits);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        // The socket's thread connects and tells this thread, which does not turn its loop yet: the asking is made and
        // handed over when it does, and that thread is held by then.
        for (int waited = 0; !device.accepted() && waited < 5000; ++waited) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        QVERIFY(device.accepted());
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const std::vector<std::shared_ptr<Held>> holding = holdLinesThreads(limits.lateAfterMs + 700, 1);
        QVERIFY(!holding.empty());
        QTRY_VERIFY_WITH_TIMEOUT(line.isIn() || !ended.isEmpty(), 5000);
        QVERIFY2(ended.isEmpty(),
                 qPrintable(u"the line ended (%1) before it was let in"_s.arg(
                     ended.isEmpty() ? -1 : static_cast<int>(ended.at(0).at(0).value<DeviceLine::End>()))));
        // (As that thread handed it on: nothing before the hold's end, the asking after it. The far end's own time for
        // it is its thread's, after it read: outside review 2, 2.3.)
        QVERIFY2(handed.before(holding.front()->untilNs.load()) == 0 && handed.inAll() > 0,
                 "the asking did not wait behind the hold: the case did not come to what it is about");
        // And what is said once it is in is held to the limit as ever.
        QVERIFY(line.say("in"_ba));
        QVERIFY(line.isIn());
    }

    void whatIsSaidAfterTheDeviceEndedTheLineIsNeverTakenToHaveLeft()
    {
        // (Outside review of tls, L6.) The device ends the line, and its socket's thread hears of it before the line
        // does (this thread busy). What is said meanwhile is not handed to a socket that has ended, nor counted as
        // having left (hasLeft: a key let go of that never was); the line ends as one that fell.
        FarEndOnItsOwnThread device;
        DeviceLine::Limits limits;
        limits.lateAfterMs = 60'000; // (nothing is late here)
        DeviceLine line(signalling(device.address()), limits);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_VERIFY(line.isIn());
        QVERIFY(line.say("before"_ba));
        const qint64 before = line.mark();
        QTRY_VERIFY(line.hasLeft(before));
        device.endItsSide();
        std::this_thread::sleep_for(std::chrono::milliseconds(500)); // (nothing of this thread's loop meanwhile)
        QVERIFY(line.isIn());                                        // (not heard of here yet)
        QVERIFY(line.say("after its end"_ba));
        const qint64 after = line.mark();
        std::this_thread::sleep_for(std::chrono::milliseconds(500)); // (that thread took it meanwhile)
        QVERIFY2(!line.hasLeft(after), "what was said after the device ended the line was taken to have left");
        QTRY_COMPARE(ended.count(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::Fell);
    }

    void linesToAPlaceWhoseThreadsWindowsStillHoldsAreNotReachedUntilItLetsGo()
    {
        // (Outside review of tls, L7.) A line's thread that Windows holds (judging a certificate, waiting for a signer
        // far away) is let go of with its line, and ends when Windows lets go: each line opened meanwhile has another.
        // So once lines::mostHeldToOnePlace such threads to one place are held past lines::heldAfterMs, a line to that
        // place is not reached (End::NotReached, at once, and nothing goes there), while lines to other places go on;
        // once Windows lets go, the place is reached again. Held here as Windows holds them (lines::askEach).
        using qkvm::core::lines::heldAfterMs;
        using qkvm::core::lines::mostHeldToOnePlace;
        QVERIFY(QTest::qWaitFor([] { return qkvm::core::lines::running() == 0; }, 10'000));
        const auto aPlace = [this](QTcpServer& server, int& came) {
            QVERIFY(server.listen(QHostAddress::LocalHost));
            connect(&server, &QTcpServer::newConnection, this, [&server, &came] {
                while (QTcpSocket* const one = server.nextPendingConnection()) {
                    ++came;
                    one->setParent(&server);
                }
            });
        };
        QTcpServer held;
        QTcpServer other;
        int cameToHeld = 0;
        int cameToOther = 0;
        aPlace(held, cameToHeld);
        aPlace(other, cameToOther);
        const auto rawLineTo = [](const QTcpServer& server) {
            DeviceLine::Where where;
            where.address = QUrl(u"http://127.0.0.1:%1"_s.arg(server.serverPort()));
            auto line = std::make_unique<DeviceLine>(where, DeviceLine::Limits{});
            line->receiveRaw();
            return line;
        };
        const int heldMs = heldAfterMs + 4000;
        {
            std::vector<std::unique_ptr<DeviceLine>> lines;
            for (int one = 0; one < mostHeldToOnePlace; ++one) {
                lines.push_back(rawLineTo(held));
                lines.back()->open();
            }
            QTRY_VERIFY(std::ranges::all_of(lines, [](const auto& one) { return one->isIn(); }));
            QVERIFY(!holdLinesThreads(heldMs, mostHeldToOnePlace).empty());
        } // (let go of, their threads held)
        QTest::qWait(heldAfterMs + 300);
        QCOMPARE(qkvm::core::lines::running(), mostHeldToOnePlace);
        const int cameBefore = cameToHeld;
        {
            const auto refused = rawLineTo(held);
            const QSignalSpy ended(refused.get(), &DeviceLine::ended);
            refused->open();
            QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 1000);
            QCOMPARE(endOf(ended), DeviceLine::End::NotReached);
            QTest::qWait(200);
            QCOMPARE(cameToHeld, cameBefore); // (nothing went there)
        }
        {
            const auto elsewhere = rawLineTo(other);
            elsewhere->open();
            QTRY_VERIFY(elsewhere->isIn());
            QTRY_COMPARE(cameToOther, 1);
        }
        // Once Windows lets go of them, the place is reached again.
        QTRY_VERIFY_WITH_TIMEOUT(qkvm::core::lines::running() == 0, heldMs + 5000);
        const auto again = rawLineTo(held);
        again->open();
        QTRY_VERIFY(again->isIn());
    }

    void aRawLineClosedFromHereGoesAfterAllThatWaitsWhereTheFarEndTakesItAtOnce()
    {
        // (Outside review of tls, L3: R17.) A raw line closed with much said that waits on its socket's thread, and a
        // far end that takes what comes as it comes (on a thread of its own, so that Windows always has room): the
        // connection is ended behind the last of it. (Qt's socket in its closing state ends the connection the moment
        // it holds nothing, which here is after each message Windows takes whole: told to close at once, it would end
        // the line behind the first.)
        FarEndOnItsOwnThread device(true);
        DeviceLine::Where where;
        where.address = device.address();
        DeviceLine::Limits limits;
        limits.goodbyeWithinMs = 4000; // (ended by itself: not by the reset after this)
        limits.mostUnsentBytes = qint64{4} * 1024 * 1024;
        limits.lateAfterMs = 5000; // (nor as late: the far end reads nothing until the close)
        DeviceLine line(where, limits);
        line.receiveRaw();
        const QSignalSpy gone(&line, &DeviceLine::gone);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_VERIFY(line.isIn());
        qint64 said = 0;
        for (int one = 0; one < 400; ++one) {
            QVERIFY(line.sayBytes(QByteArray(1000, 'w')));
            said += 1000;
        }
        QVERIFY(line.close());
        device.startReading();
        QTRY_COMPARE_WITH_TIMEOUT(device.end(), "closed"_ba, 5000);
        QCOMPARE(device.heard(), said);
        QTRY_COMPARE(gone.size(), 1);
        QVERIFY(ended.isEmpty());
    }

    void aLineSaysHowLongWhatWasSaidHasWaitedToLeave()
    {
        // (For a server's console, where keys are not said behind what has waited too long, and the line goes on.)
        // What Windows takes of a line leaves at once as far as the line knows; what it does not take waits in the
        // line's program, and how long the oldest of it has waited is said.
        HandMadeLine device;
        device.besides += "Sec-WebSocket-Protocol: binary\r\n";
        DeviceLine::Where where = signalling(device.address());
        where.asking = "/kvm"_ba;
        where.cookie = "QSESSIONID=a1b2c3"_ba;
        DeviceLine::Limits limits;
        limits.mostUnsentBytes = qint64{64} * 1024 * 1024;
        limits.lateAfterMs = 600'000;
        DeviceLine line(where, limits);
        line.receiveBytes("binary"_ba);
        line.open();
        QTRY_VERIFY(line.isIn());
        QCOMPARE(line.waitedMs(), qint64{0});
        QVERIFY(line.sayBytes("x"_ba));
        const qint64 first = line.mark();
        QVERIFY(first > 0);
        QTRY_VERIFY(line.hasLeft(first));
        QCOMPARE(line.waitedMs(), qint64{0});
        device.stopReading();
        // Two megabytes: far more than Windows keeps for a line that nobody reads.
        const QByteArray words(1000, 'k');
        for (int one = 0; one < 2000; ++one) {
            QVERIFY(line.sayBytes(words));
        }
        const qint64 last = line.mark();
        QCOMPARE(last, first + qint64{2000} * (1000 + 8)); // (each a message of its own: its head, its mask, its bytes)
        QTest::qWait(300);
        QVERIFY2(line.waitedMs() >= 250, QByteArray::number(line.waitedMs()).constData());
        QVERIFY(line.hasLeft(first));
        QVERIFY(!line.hasLeft(last));
        QVERIFY(line.isIn());
        // A way that comes back takes it, and nothing waits any more.
        device.readAgain();
        QTRY_COMPARE_WITH_TIMEOUT(line.waitedMs(), qint64{0}, 10000);
        QVERIFY(line.hasLeft(last));
        QVERIFY(line.isIn());
    }

    void aLineThatReadsBytesEndsAtAText()
    {
        HandMadeLine device;
        device.besides += "Sec-WebSocket-Protocol: binary\r\n";
        DeviceLine line(signalling(device.address()), {});
        line.receiveBytes("binary"_ba);
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        device.send('\x81', "AAAA"_ba);
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::Misbehaved);
    }

    void aLineThatReadsBytesIsNotLetInWithoutItsProtocol()
    {
        HandMadeLine device;
        DeviceLine line(signalling(device.address()), {});
        line.receiveBytes("binary"_ba);
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::NotLetIn);
        QVERIFY(in.isEmpty());
    }

    void aConsolesLineIsNoSignallingInTheVideoDiagnostics()
    {
        // (A review of the desktop's.) The video's diagnostics are the signalling's: a console's line that is not let
        // in, or ends, writes nothing there.
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(u"video.jsonl"_s);
        {
            qkvm::core::VideoDiagnostics log(path);
            QVERIFY(log.isOpen());
            HandMadeLine refusing;
            DeviceLine notIn(signalling(refusing.address()), {});
            notIn.receiveBytes("binary"_ba);
            const QSignalSpy refused(&notIn, &DeviceLine::ended);
            notIn.open();
            QTRY_COMPARE(refused.size(), 1);
            HandMadeLine device;
            device.besides += "Sec-WebSocket-Protocol: binary\r\n";
            DeviceLine line(signalling(device.address()), {});
            line.receiveBytes("binary"_ba);
            const QSignalSpy in(&line, &DeviceLine::letIn);
            const QSignalSpy ended(&line, &DeviceLine::ended);
            line.open();
            QTRY_COMPARE(in.size(), 1);
            device.send('\x81', "AAAA"_ba);
            QTRY_COMPARE(ended.size(), 1);
        }
        QCOMPARE(QFileInfo(path).size(), qint64{0});
    }

    void aLineTakesAsManyMessagesASecondAsItIsToldItMay()
    {
        HandMadeLine device;
        device.besides += "Sec-WebSocket-Protocol: binary\r\n";
        DeviceLine::Limits limits;
        limits.mostMessagesASecond = 5;
        DeviceLine line(signalling(device.address()), limits);
        line.receiveBytes("binary"_ba);
        const QSignalSpy in(&line, &DeviceLine::letIn);
        const QSignalSpy bytes(&line, &DeviceLine::bytesCame);
        const QSignalSpy ended(&line, &DeviceLine::ended);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        for (int one = 0; one < 8; ++one) { // (in one breath: in one second)
            device.send('\x82', "x"_ba);
        }
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(endOf(ended), DeviceLine::End::Misbehaved);
        QVERIFY(bytes.size() <= 5);
    }

    void aLineThatReadsBytesTakesWhateverComesInItsStride()
    {
        // (By seeded chance, the same at every run.) WebSocket's frames of every kind and none, of any length and
        // saying any length, whole, in parts and cut anywhere: what is handed out is a whole message no longer than
        // the line takes, and a line given what it does not take ends, for a reason there is.
        quint64 state = 2026;
        auto below = [&state](int limit) {
            state = state * 6364136223846793005ull + 1442695040888963407ull;
            return static_cast<int>((state >> 33) % static_cast<quint64>(limit));
        };
        int handed = 0;
        int ends = 0;
        for (int round = 0; round < 40; ++round) {
            HandMadeLine device;
            device.besides += "Sec-WebSocket-Protocol: binary\r\n";
            DeviceLine::Limits limits;
            limits.largestFrameBytes = 4096;
            DeviceLine line(signalling(device.address()), limits);
            line.receiveBytes("binary"_ba);
            const QSignalSpy in(&line, &DeviceLine::letIn);
            const QSignalSpy bytes(&line, &DeviceLine::bytesCame);
            const QSignalSpy ended(&line, &DeviceLine::ended);
            line.open();
            QTRY_COMPARE(in.size(), 1);
            QByteArray stream;
            for (int frame = below(30); frame > 0; --frame) {
                static constexpr std::array<char, 8> firsts = {'\x82', '\x02', '\x00', '\x80',
                                                               '\x81', '\x89', '\x8A', '\xC2'};
                // (Mostly a whole message of bytes, which it takes, and now and then anything at all.)
                stream +=
                    below(3) != 0 ? '\x82' : firsts[static_cast<std::size_t>(below(static_cast<int>(firsts.size())))];
                const int length = below(8) == 0 ? below(70000) : below(300);
                const int said = below(40) == 0 ? below(70000) : length; // (now and then not what follows)
                if (said < 126) {
                    stream += static_cast<char>(said);
                } else if (said < 65536) {
                    stream += '\x7E';
                    stream += static_cast<char>(said >> 8);
                    stream += static_cast<char>(said);
                } else {
                    stream += '\x7F';
                    for (int shift = 56; shift >= 0; shift -= 8) {
                        stream += static_cast<char>(static_cast<quint64>(said) >> shift);
                    }
                }
                for (int one = 0; one < length; ++one) {
                    stream += static_cast<char>(below(256));
                }
            }
            if (below(3) == 0) {
                stream.truncate(below(static_cast<int>(stream.size()) + 1));
            }
            for (qsizetype at = 0; at < stream.size();) {
                const qsizetype step = 1 + below(5000);
                device.sendRaw(stream.mid(at, step));
                at += step;
            }
            QTest::qWait(150);
            for (const auto& one : bytes) {
                QVERIFY(one.first().toByteArray().size() <= limits.largestFrameBytes);
            }
            for (const auto& one : ended) {
                const auto why = one.first().value<DeviceLine::End>();
                QVERIFY(why == DeviceLine::End::Misbehaved || why == DeviceLine::End::Fell);
            }
            handed += static_cast<int>(bytes.size());
            ends += static_cast<int>(ended.size());
        }
        qInfo("40 lines: %d messages handed out, %d lines ended", handed, ends);
    }
};

QTEST_GUILESS_MAIN(TestDeviceLine)
#include "test_device_line.moc"
