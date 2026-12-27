#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QNetworkReply>
#include <QPointer>
#include <QSemaphore>
#include <QSet>
#include <QSignalSpy>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <qkvm/core/device_asker.h>
#include <qkvm/core/device_line.h>
#include <qkvm/core/kvmd_answers.h>
#include <qkvm/core/kvmd_device.h>
#include <qkvm/core/kvmd_stream.h>

#include "held_at.h"
#include "line_ends.h"
#include "made_up_kvm.h"
#include "own_line_reply.h"
#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::KvmdDevice;
using core::KvmdStream;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::askedAgainUntil;
using core::testing::jpeg;
using core::testing::MadeUpKvm;
using core::testing::noSocket;
using core::testing::oneLineAWaking;
using core::testing::refusal;
using core::testing::roomAt;
using core::testing::Socket;
using core::testing::socketOfThisProgram;
using core::testing::StandIn;
using core::testing::takenOffAt;
using core::testing::turnUntil;
using core::testing::Waited;
using core::testing::waitingAt;
using core::testing::Woke;

Q_DECLARE_METATYPE(qkvm::core::testing::Answered)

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

// A driver whose line that wakes the video a case asks for again where its first try was not let in, as the next
// asking would (askedAgainUntil): a stream asked for again would be one more asking of the stream, and a picture would
// say the video is awake. (What the stream began itself is held as it ends: keptAtItsEnd.)
struct Woken : core::KvmdDevice {
    using KvmdDevice::keepAwake;
    using KvmdDevice::KvmdDevice;
};
// The line made again so (askedAgainUntil's `again`): it may have begun one where the driver kept none.
core::testing::Again aLineAskedFor(Woken& device)
{
    return [&device](const std::function<void(Woke)>& answered) {
        const bool kept = device.isKeptAwake();
        device.keepAwake();
        answered(kept ? Woke::nothing : Woke::maybe);
    };
}
// Whether the driver kept a line that wakes the video as the stream ended, read as it ended: a stream that ends "Video
// stream is idle - waking it up" has the driver begin one, or keep the one it began at its start (resting()). What a
// case asks again after it would hide a stream that began none.
std::shared_ptr<bool> keptAtItsEnd(const KvmdStream& stream, const KvmdDevice& device)
{
    auto kept = std::make_shared<bool>(false);
    QObject::connect(
        &stream, &KvmdStream::ended, &stream, [kept, &device] { *kept = device.isKeptAwake(); }, Qt::DirectConnection);
    return kept;
}

// Where a KVM has its stream of pictures.
QByteArray place()
{
    return "/streamer/stream"_ba;
}

// The word ustreamer puts between its pictures, and how it says so.
QByteArray word()
{
    return "boundarydonotcross"_ba;
}
QByteArray kind()
{
    return "multipart/x-mixed-replace;boundary=" + word();
}
QByteArray boundary()
{
    return "--" + word() + "\r\n";
}

// One picture as ustreamer sends it: its lines, the picture, and the boundary of the next.
QByteArray part(const QByteArray& picture)
{
    return "Content-Type: image/jpeg\r\nContent-Length: " + QByteArray::number(picture.size()) +
           "\r\nX-Timestamp: 1728000000.123456\r\n\r\n" + picture + "\r\n" + boundary();
}

// How a KVM begins its stream: the first boundary, and what the test wants sent with it.
Answered streaming(const QByteArray& first = {})
{
    Answered answer(200, boundary() + first, kind());
    answer.streams = true;
    return answer;
}

// What a stream says it holds at the most beside the picture under way (kvmd_stream.h, SPEC 8, DESIGN): 2.1 MiB. It
// is the sum of what holds it, and stays so: what waits to be read; a read of the line's piece in its socket and one in
// the line (each with what a frame's head may take beside it: DeviceLine::mostFrameHeadBytes, device_line.cpp's
// readBufferFor); a line of its framing (OwnLineReply::mostFramingBytes; its head is let go of before its body); and
// the stream's own read in hand (KvmdStream::readAtOnce). Each term is the code's own, so that a larger piece, room,
// framing or read is a larger sum, and past the words a build that fails. (Outside review of 0.2.1: the flood case's
// cap followed the piece, so that a larger one raised it unseen; and three of the terms were numbers written here,
// which a larger framing line or read passed.) A sum of bytes, each counted once, as the flood case counts them: not of
// the memory that holds them, which for the moment a piece is handed on holds its bytes twice (SPEC 8; the outside
// review of 0.2.1, 1.12).
constexpr qint64 statedHeldBytes = qint64{21} * 1024 * 1024 / 10;
static_assert(core::KvmdStream::mostUnreadBytes +
                      2 * (core::DeviceAsker::endlessPieceBytes + core::DeviceLine::mostFrameHeadBytes) +
                      core::OwnLineReply::mostFramingBytes + core::KvmdStream::readAtOnce <=
                  statedHeldBytes,
              "what a stream holds is more than the 2.1 MiB said of it");

// One piece of an answer that is sent in pieces, as the web server before kvmd's video sends it.
QByteArray chunk(const QByteArray& bytes)
{
    return QByteArray::number(bytes.size(), 16) + "\r\n" + bytes + "\r\n";
}

// A server that keeps what Windows hands it of each caller (its socket's handle), for whoever serves each caller on a
// thread of its own: one that waits on a caller who says nothing (Qt makes such a line, beside the one it asks on)
// holds no other up meanwhile (2026-11-28: the stream's line waited 20 s behind one, and was not let in in its 10 s).
class Callers : public QTcpServer {
public:
    std::vector<qintptr> came;

protected:
    void incomingConnection(qintptr handle) override { came.push_back(handle); }
};

// A KVM that sends pictures as fast as its line takes them, in a thread of its own: the test's
// thread is then the only thing that is slow. It signs in whoever asks, and counts what it has
// handed to Windows to send.
class Flood : public QThread {
public:
    // `held`: it sends nothing of its stream, once asked for it, until it is let go of (letGo). `inOnePiece`: the
    // stream is sent "chunked", all of it in one piece that says it is far longer than all of it. `everyMs`: not as
    // fast as the line takes them, but one at each such tick, as ustreamer sends a viewer its newest picture, and none
    // where the line has not taken all of the one before (dropped). `tls`: over TLS, with that certificate.
    Flood(QByteArray piece, int pieces, bool held = false, bool inOnePiece = false, int everyMs = 0,
          std::optional<core::testing::Tls> tls = {})
        : m_piece(std::move(piece)), m_pieces(pieces), m_held(held), m_inOnePiece(inOnePiece), m_everyMs(everyMs),
          m_tls(std::move(tls))
    {
        start();
        m_listening.acquire();
    }
    ~Flood() override
    {
        requestInterruption();
        wait();
    }
    Flood(const Flood&) = delete;
    Flood& operator=(const Flood&) = delete;
    Flood(Flood&&) = delete;
    Flood& operator=(Flood&&) = delete;

    QString address() const
    {
        return (m_tls ? u"https://127.0.0.1:%1"_s : u"http://127.0.0.1:%1"_s).arg(m_port.load());
    }
    qint64 sent() const { return m_sent.load(); }
    int dropped() const { return m_dropped.load(); }
    qint64 all() const { return m_piece.size() * m_pieces; }
    // Its port, and the port of whoever asked for the pictures at the other end of their line (0 until they asked).
    quint16 port() const { return m_port.load(); }
    quint16 askedFrom() const { return m_askedFrom.load(); }
    void letGo() { m_held.store(false); }
    // What goes ahead of the pictures on their line.
    QByteArray head() const
    {
        return "HTTP/1.1 200 X\r\nContent-Type: " + kind() +
               (m_inOnePiece ? "\r\nTransfer-Encoding: chunked"_ba : QByteArray()) + "\r\nConnection: close\r\n\r\n" +
               (m_inOnePiece ? "fffffffffffffff\r\n"_ba : QByteArray()) + boundary();
    }

protected:
    void run() override
    {
        Callers server;
        std::optional<QSslConfiguration> tls;
        if (m_tls) {
            QSslConfiguration configuration = QSslConfiguration::defaultConfiguration();
            configuration.setLocalCertificateChain(QSslCertificate::fromPath(m_tls->certificateFile, QSsl::Pem));
            QFile key(m_tls->keyFile);
            if (key.open(QIODevice::ReadOnly)) {
                configuration.setPrivateKey(QSslKey(key.readAll(), QSsl::Rsa, QSsl::Pem));
            }
            tls = configuration;
        }
        server.listen(QHostAddress::LocalHost, 0);
        m_port.store(server.serverPort());
        m_listening.release();
        std::vector<std::thread> lines;
        while (!isInterruptionRequested()) {
            static_cast<void>(server.waitForNewConnection(50));
            for (const qintptr handle : std::exchange(server.came, {})) {
                lines.emplace_back([this, handle, tls] { serve(handle, tls); });
            }
        }
        for (std::thread& line : lines) {
            line.join();
        }
    }

private:
    // One caller, on a thread of its own, its socket made there (no loop but its own waits).
    void serve(qintptr handle, const std::optional<QSslConfiguration>& tls)
    {
        QSslSocket socket;
        QSslSocket* const line = &socket;
        if (!line->setSocketDescriptor(handle)) {
            return;
        }
        if (tls) {
            line->setSslConfiguration(*tls);
            line->startServerEncryption();
            if (!line->waitForEncrypted(10'000)) {
                return;
            }
        }
        // (The line of the question asked before a sign-in is kept, as kvmd's web server keeps it: over plain HTTP the
        // password goes only on that line, 2-C2. Any other answer closes its line.)
        for (bool keeps = true; keeps;) {
            // The question, and what a sign-in carries behind it.
            QByteArray asked;
            const auto whole = [&asked] {
                const qsizetype end = asked.indexOf("\r\n\r\n");
                const qsizetype at = asked.toLower().indexOf("content-length:");
                const qsizetype stated = at < 0 ? 0 : asked.indexOf('\r', at) - at - 15;
                const qsizetype behind = asked.mid(at + 15, stated).trimmed().toLongLong();
                return end >= 0 && asked.size() >= end + 4 + behind;
            };
            // (Long enough for a loaded PC over TLS, looked at a tenth of a second at a time for the end of the test.
            // A line that asks nothing in that time is closed unanswered: what answered it would be taken for an answer
            // by whoever asked on it after all.)
            QElapsedTimer waited;
            waited.start();
            while (!whole() && !isInterruptionRequested() && waited.elapsed() < 20'000) {
                if (line->bytesAvailable() > 0 || line->waitForReadyRead(100)) {
                    asked += line->readAll();
                } else if (line->state() != QAbstractSocket::ConnectedState) {
                    break;
                }
            }
            if (asked.isEmpty()) {
                line->abort();
                return;
            }
            if (asked.startsWith("GET /streamer/stream ")) {
                m_askedFrom.store(line->peerPort());
                while (m_held.load() && !isInterruptionRequested()) {
                    QThread::msleep(1);
                }
                line->write(head());
                if (m_everyMs > 0) {
                    steadily(line);
                } else {
                    for (int piece = 0; piece < m_pieces && pushed(line, m_piece); ++piece) {
                        m_sent.fetch_add(m_piece.size());
                    }
                }
                // The line is held until the test is over, or whoever asked has gone.
                while (!isInterruptionRequested() && line->state() == QAbstractSocket::ConnectedState) {
                    line->waitForReadyRead(50);
                }
                return;
            }
            keeps = asked.startsWith("GET /api/auth/check ");
            const QByteArray answer = asked.startsWith("POST /api/auth/login ")
                                          ? "{\"ok\": true, \"result\": {\"token\": \"pass1\"}}"_ba
                                      : keeps ? "{\"ok\": false, \"result\": {\"error\": \"UnauthorizedError\"}}"_ba
                                              : QByteArray();
            pushed(line,
                   "HTTP/1.1 " +
                       (keeps              ? "401"_ba
                        : answer.isEmpty() ? "404"_ba
                                           : "200"_ba) +
                       " X\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(answer.size()) +
                       (keeps ? "\r\nConnection: keep-alive\r\n\r\n"_ba : "\r\nConnection: close\r\n\r\n"_ba) + answer);
        }
        line->disconnectFromHost();
        if (line->state() != QAbstractSocket::UnconnectedState) {
            line->waitForDisconnected(2000);
        }
    }

    // What waits in the socket for Windows to take it: in the clear, and over TLS what waits to be hidden and what was.
    static qint64 waiting(const QSslSocket* line) { return line->bytesToWrite() + line->encryptedBytesToWrite(); }

    // Hands the bytes to Windows, waiting for as long as its line takes none; false: the line
    // is gone, or the test is over.
    bool pushed(QSslSocket* line, const QByteArray& bytes) const
    {
        line->write(bytes);
        while (waiting(line) > 0) {
            if (isInterruptionRequested() || line->state() != QAbstractSocket::ConnectedState) {
                return false;
            }
            line->waitForBytesWritten(50);
        }
        return true;
    }

    // A piece at each tick of everyMs, by the clock from the first on (at once where its tick has passed while this
    // waited), where Windows has taken all of the piece before; else that tick's piece is not sent, and counted.
    void steadily(QSslSocket* line)
    {
        if (!pushed(line, {})) {
            return; // (what went ahead of the pictures first)
        }
        QElapsedTimer clock;
        clock.start();
        for (int piece = 0; piece < m_pieces; ++piece) {
            while (clock.elapsed() < qint64{piece} * m_everyMs) {
                if (isInterruptionRequested() || line->state() != QAbstractSocket::ConnectedState) {
                    return;
                }
                if (waiting(line) > 0) {
                    line->waitForBytesWritten(1);
                } else {
                    QThread::msleep(1);
                }
            }
            if (waiting(line) > 0) {
                m_dropped.fetch_add(1);
                continue;
            }
            line->write(m_piece);
            line->flush();
            m_sent.fetch_add(m_piece.size());
        }
    }

    QByteArray m_piece;
    int m_pieces;
    std::atomic<bool> m_held;
    bool m_inOnePiece;
    int m_everyMs;
    std::optional<core::testing::Tls> m_tls;
    std::atomic<int> m_dropped{0};
    QSemaphore m_listening;
    std::atomic<quint16> m_port{0};
    std::atomic<quint16> m_askedFrom{0};
    std::atomic<qint64> m_sent{0};
};

// Whether Qt's word that the question for a stream went out has come to this thread, by the mark the device's line puts
// on it then (DeviceAsker: "wentOut", which whyNoAnswer reads): heard wherever that mark is set, while this is there.
class WentOut final : public QObject {
public:
    WentOut() { QCoreApplication::instance()->installEventFilter(this); }
    ~WentOut() override { QCoreApplication::instance()->removeEventFilter(this); }
    WentOut(const WentOut&) = delete;
    WentOut& operator=(const WentOut&) = delete;
    WentOut(WentOut&&) = delete;
    WentOut& operator=(WentOut&&) = delete;

    int times = 0;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::DynamicPropertyChange &&
            static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "wentOut"_ba) {
            const auto* reply = qobject_cast<QNetworkReply*>(watched);
            if (reply != nullptr && reply->url().path() == QString::fromLatin1(place()) &&
                reply->property("wentOut").toBool()) {
                ++times;
            }
        }
        return false;
    }
};

// A made-up KVM on a thread of its own, its loop turning there, so that it answers while this thread is held
// (held_at.h). Its lines are kept between questions, as the web server before kvmd keeps them. Each time it is asked
// for its stream, it answers with the stream's head alone and sends `piece` `pieces` times behind it, each a
// millisecond after the one before by the clock, however slowly the line takes them (so that over TLS it begins to send
// at once: all of it written at once is all hidden before any goes, which on a test VM took longer than a case's hold).
// By the clock, as many at a turn of its timer as are due: Windows turns a timer of a millisecond each millisecond, or
// each sixteenth where the console the program runs in is minimized. (It sent one piece a turn, and had `pieces` for
// all its askings: on the build box all of them went within a hold of half a second, or some thirty with the console
// minimized, and a stream asked anew after all had gone had none to come and ended "timeout", 2026-11-29.)
// When the first of them comes is the case's to say, never the PC's. Of the first `atOnce` askings, with the answer:
// those a row holds this thread at while Qt makes the question, where Qt is to take in what comes before its bound. Of
// any other, once the first word was said to its question on this thread (piecesMayCome, FirstWords), and a second and
// a half after that: its bound has been said and queued to Qt's thread by then, which is given so long to take it in.
// So of this thread, only the hold a row makes lets Qt take in what comes before its bound, however long the PC holds
// it inside get(); and of Qt's own thread, only one held off its core all that while, which reads on with no bound
// first once the pieces are there. (They came from the answer on, then a fifth of a second after it where the stream
// was asked anew. Qt's thread took in what came in the moment left inside get(), at 250 MB a second, with no bound, and
// what it took so it never counts: a stream asked anew, held nowhere, ended "twice", 22 rounds of 61 on the build box,
// two copies at once, 2026-11-28; and the first asking, held at the first word alone, was asked anew on the ARM test
// PC, 2026-11-29, and on a test VM with a stall of 20 ms planted there. A fifth of a second after that word was little
// for Qt's thread: suspended there for 300 to 700 ms on a test VM, most were asked anew, 2026-12-01.) Its pictures come
// `pictureAfterMs` after they are asked for. Over TLS where it is given a certificate. What it was asked is kept once
// it stops.
class KvmElsewhere final : public QThread {
public:
    KvmElsewhere(std::optional<core::testing::Tls> tls, QByteArray piece, int pieces, int atOnce, int pictureAfterMs)
        : m_tls(std::move(tls)), m_piece(std::move(piece)), m_pieces(pieces), m_atOnce(atOnce),
          m_pictureAfterMs(pictureAfterMs)
    {
        start();
        m_ready.acquire();
    }
    ~KvmElsewhere() override { stop(); }
    KvmElsewhere(const KvmElsewhere&) = delete;
    KvmElsewhere& operator=(const KvmElsewhere&) = delete;
    KvmElsewhere(KvmElsewhere&&) = delete;
    KvmElsewhere& operator=(KvmElsewhere&&) = delete;

    KvmdDevice::Where where() const { return m_where; }
    // Ends it, and keeps what it was asked (asked()).
    void stop()
    {
        if (isRunning()) {
            quit();
            wait();
        }
    }
    const QList<Asked>& asked() const { return m_asked; }
    // The next of its askings had the first word said to its question: that asking's pieces may come.
    void piecesMayCome() { m_told.fetch_add(1); }
    // How many of the pieces it has handed its lines so far (0 until it was asked for the stream); and of those, how
    // many since it was asked for the stream the `asking`th time (1, 2; each asking has `pieces` of its own).
    int sent() const { return m_sent.load(); }
    int sentOfAsking(int asking) const
    {
        return asking >= 1 && asking <= static_cast<int>(m_sentOf.size())
                   ? m_sentOf.at(static_cast<std::size_t>(asking - 1)).load()
                   : 0;
    }

protected:
    void run() override
    {
        {
            MadeUpKvm kvm(m_tls);
            kvm.stand->keepsLines = true;
            kvm.pictureAfterMs = m_pictureAfterMs;
            kvm.instead.insert(place(), streaming());
            QTimer more;
            more.setInterval(1);
            more.setTimerType(Qt::PreciseTimer);
            int streams = 0; // the askings for the stream seen so far
            QElapsedTimer begun;
            QObject::connect(&more, &QTimer::timeout, &more, [&] {
                if (!kvm.stand->isStreaming()) {
                    return;
                }
                if (const int asked = kvm.asked(place()); asked != streams) {
                    streams = asked;
                    begun.invalidate();
                }
                if (streams < 1 || streams > static_cast<int>(m_sentOf.size())) {
                    return;
                }
                const bool atOnce = streams <= m_atOnce;
                if (!begun.isValid()) {
                    if (!atOnce && m_told.load() < streams) {
                        return;
                    }
                    begun.start();
                }
                std::atomic<int>& sentOfThis = m_sentOf.at(static_cast<std::size_t>(streams - 1));
                const qint64 due = std::min<qint64>(begun.elapsed() - (atOnce ? 0 : piecesAfterMs), m_pieces);
                for (int now = 0; now < mostAtATurn && sentOfThis.load() < due && kvm.stand->sendMore(m_piece); ++now) {
                    m_sent.fetch_add(1);
                    sentOfThis.fetch_add(1);
                }
            });
            more.start();
            m_where = kvm.where();
            m_ready.release();
            exec();
            more.stop();
            m_asked = kvm.stand->asked;
        }
    }

private:
    static constexpr qint64 piecesAfterMs = 1500;
    static constexpr int mostAtATurn = 16; // (a piece a millisecond where a turn is Windows' sixteen)
    std::optional<core::testing::Tls> m_tls;
    QByteArray m_piece;
    int m_pieces;
    int m_atOnce;
    int m_pictureAfterMs;
    std::atomic<int> m_told{0}; // (of the askings, so many had the first word said to their question)
    std::atomic<int> m_sent{0};
    std::array<std::atomic<int>, 4> m_sentOf{}; // of each asking for the stream (a row asks twice at the most)
    KvmdDevice::Where m_where;
    QList<Asked> m_asked;
    QSemaphore m_ready;
};

// Calls `said` at the first word said on this thread to each question for a stream (a property set: held_at.h), by when
// its bound has been said (DeviceAsker::sendOut). Made after a HeldAt, it is called before that one holds this thread
// there: Qt calls the event filter that was installed last first.
class FirstWords final : public QObject {
public:
    explicit FirstWords(std::function<void()> said) : m_said(std::move(said))
    {
        QCoreApplication::instance()->installEventFilter(this);
    }
    ~FirstWords() override { QCoreApplication::instance()->removeEventFilter(this); }
    FirstWords(const FirstWords&) = delete;
    FirstWords& operator=(const FirstWords&) = delete;
    FirstWords(FirstWords&&) = delete;
    FirstWords& operator=(FirstWords&&) = delete;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::DynamicPropertyChange) {
            const auto* reply = qobject_cast<QNetworkReply*>(watched);
            if (reply != nullptr && reply->url().path() == QString::fromLatin1(place()) && !m_told.contains(reply)) {
                m_told.append(reply);
                m_said();
            }
        }
        return false;
    }

private:
    std::function<void()> m_said;
    QList<QPointer<const QObject>> m_told; // (each question once; guarded, as HeldAt's)
};

// Calls the stream's silence look (the last the case's Pace::streamQuietBy was given) once, between two of the pieces
// Qt's thread hands the stream's reply, where more waits there than the stream may hold and the reply has not said
// readyRead for it yet: so that the look, and not readyRead, is first to find what Qt took in before its bound
// (kvmd_stream.cpp, quiet; outside review of 0.2.1). Each piece comes as a call queued to the reply, and Qt says
// readyRead only once no piece is pending (Qt 6.12: QNetworkReplyHttpImplPrivate::replyDownloadData).
class QuietAmidst final : public QObject {
public:
    explicit QuietAmidst(const QList<std::function<void()>>& quiets) : m_quiets(quiets)
    {
        QCoreApplication::instance()->installEventFilter(this);
    }
    ~QuietAmidst() override { QCoreApplication::instance()->removeEventFilter(this); }
    QuietAmidst(const QuietAmidst&) = delete;
    QuietAmidst& operator=(const QuietAmidst&) = delete;
    QuietAmidst(QuietAmidst&&) = delete;
    QuietAmidst& operator=(QuietAmidst&&) = delete;

    qint64 waitingThen = -1; // what waited to be read when the look was called; -1: never called

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (waitingThen < 0 && event->type() == QEvent::MetaCall && !m_quiets.isEmpty()) {
            const auto* reply = qobject_cast<QNetworkReply*>(watched);
            if (reply != nullptr && !reply->isFinished() && reply->url().path() == QString::fromLatin1(place()) &&
                reply->bytesAvailable() > KvmdStream::mostUnreadBytes + qint64{256} * 1024) {
                waitingThen = reply->bytesAvailable();
                const std::function<void()> over = m_quiets.constLast();
                over();
            }
        }
        return false;
    }

private:
    const QList<std::function<void()>>& m_quiets;
};

// What a stream said.
struct Heard {
    explicit Heard(const KvmdStream* stream)
        : pictures(stream, &KvmdStream::pictureCame), ended(stream, &KvmdStream::ended)
    {}

    QSignalSpy pictures;
    QSignalSpy ended;

    QByteArray picture(qsizetype index) const { return pictures.value(index).value(0).toByteArray(); }
    QString code() const { return ended.value(0).value(0).toString(); }
    QString message() const { return ended.value(0).value(1).toString(); }
};

} // namespace

// A KVM's stream of pictures on the driver's own line, against a made-up KVM that streams.
class TestKvmdStream : public QObject {
    Q_OBJECT

private:
    // The times a real KVM is given, made short.
    static KvmdDevice::Pace quick()
    {
        KvmdDevice::Pace pace;
        pace.connectWithinMs = 3000;
        pace.quietMs = 3000;
        pace.transferMs = 3000;
        pace.holdMs = 400;
        pace.longestHoldMs = 1600;
        pace.refusedHoldMs = 1200;
        pace.signInRetryMs = 800;
        pace.freshMs = 200;
        pace.firstContactMs = 400;
        // (A picture waits ten seconds for the made-up KVM, which answers on this test's own thread: no case here
        // counts a picture's patience, and a picture a case asks for before what it looks at only comes later under
        // load. At 400 ms, a loaded VM's round trip told the 504 row's first picture "The KVM is slow to answer", one
        // round in 40: outside review of 0.2.1. As test_kvmd_device.cpp's own patient pace gives it.)
        pace.patienceMs = 10'000;
        pace.restAfterMs = 900;
        pace.streamQuietMs = 3000;
        return pace;
    }
    // The same, with far longer to be let in: for a test of how a line that is there ends. Under
    // load, being let in has taken longer than quick() gives, and such a test then heard
    // "unreachable" of a KVM that was there, where it looks for "dropped". And as long to be quiet: beside programs
    // that wanted twice the PC's processors, a first look over TLS had no answer in the 1.5 s of quick() then.
    static KvmdDevice::Pace patient()
    {
        KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 10'000;
        pace.quietMs = 10'000;
        pace.transferMs = 10'000;
        return pace;
    }
    // The same, with half a minute for the stream's silence too, for the cases that count what a stream carries and
    // look at nothing of its silence: over TLS a loaded VM took more than quick()'s 3 s from the question to the first
    // bytes (one round of 40, two copies at once on a test VM, 2026-11-28: "timeout" before the first picture).
    static KvmdDevice::Pace roomy()
    {
        KvmdDevice::Pace pace = patient();
        pace.streamQuietMs = 30'000;
        return pace;
    }
    // The same as quick(), for a test in which a picture that came is to say that the video is
    // awake: what was seen of a KVM counts for far longer than a busy PC takes over the test.
    static KvmdDevice::Pace awakeForLong()
    {
        KvmdDevice::Pace pace = quick();
        pace.freshMs = 20'000;
        return pace;
    }

    // Has the KVM looked at, and says how it is once that look is over.
    static core::Status lookedAt(KvmdDevice& device)
    {
        QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        if (!over.wait(20000)) {
            core::Status never;
            never.state = u"the look never ended"_s;
            return never;
        }
        return device.status();
    }
    // Asks for a picture the other way, lets the loop run until the answer is there, and gives it.
    static base::Result<core::Snapshot> pictureOf(KvmdDevice& device)
    {
        QList<base::Result<core::Snapshot>> answers;
        device.askSnapshot(400, [&answers](const base::Result<core::Snapshot>& answer) { answers.append(answer); });
        if (!QTest::qWaitFor([&answers] { return !answers.isEmpty(); }, 20000)) {
            return base::Error{"never", "The call was never answered."};
        }
        return answers.constFirst();
    }
    // Why no picture came, for a failure's words: its code and what it said (nothing where one came).
    static QByteArray whyNot(const base::Result<core::Snapshot>& picture)
    {
        if (picture.ok()) {
            return {};
        }
        return QByteArray::fromStdString(picture.error().code + ": " + picture.error().message);
    }
    static base::Result<core::Done> doneBy(KvmdDevice& device, const core::Action& what)
    {
        QList<base::Result<core::Done>> answers;
        device.act(what, [&answers](const base::Result<core::Done>& answer) { answers.append(answer); });
        if (!QTest::qWaitFor([&answers] { return !answers.isEmpty(); }, 20000)) {
            return base::Error{"never", "The call was never answered."};
        }
        return answers.constFirst();
    }

    static core::testing::Tls tls(const char* name)
    {
        const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
        return {folder + QLatin1StringView(name) + u".crt"_s, folder + QLatin1StringView(name) + u".key"_s};
    }
    static QByteArray sha256Of(const char* name)
    {
        return StandIn::certificateIn(tls(name).certificateFile).digest(QCryptographicHash::Sha256);
    }

private slots:
    void initTestCase()
    {
        // The device chooses Windows' own TLS, which is refused once TLS is in use: so one is
        // made before anything else touches TLS (the stand-ins do).
        const KvmdDevice first(KvmdDevice::Where{}, QString());
    }

    void picturesArriveInTheOrderTheyWereSent()
    {
        MadeUpKvm kvm;
        const QByteArray first = jpeg(1920, 1080, 500);
        const QByteArray second = jpeg(1920, 1080, 90'000);
        const QByteArray third = jpeg(640, 480, 1);
        // The first of them in the same breath as the beginning of the answer.
        kvm.instead.insert(place(), streaming(part(first)));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        // It says nothing before whoever asked for it holds it.
        QVERIFY(heard.pictures.isEmpty());
        QVERIFY(!stream->isOver());
        QTRY_COMPARE(heard.pictures.size(), 1);
        QVERIFY(kvm.stand->sendMore(part(second) + part(third)));
        QTRY_COMPARE(heard.pictures.size(), 3);
        QCOMPARE(heard.picture(0), first);
        QCOMPARE(heard.picture(1), second);
        QCOMPARE(heard.picture(2), third);
        QVERIFY(heard.ended.isEmpty());
        QVERIFY(!stream->isOver());

        // Signed in first, once, and asked as the driver asks everything.
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(kvm.asked(place()), 1);
        const Asked* asked = kvm.last(place());
        QCOMPARE(asked->method, "GET"_ba);
        QCOMPARE(asked->path, place());
        QCOMPARE(asked->headers.value("cookie"), "auth_token=pass1"_ba);
        QCOMPARE(asked->headers.value("accept-encoding"), "identity"_ba);
        QVERIFY(!asked->headers.contains("authorization"));
    }

    void aPartCutAcrossWritesIsOnePicture()
    {
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming());
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_VERIFY(kvm.stand->isStreaming());

        // In its lines, in the picture, in the line end behind it and in the boundary.
        const QByteArray small = jpeg(800, 600, 300);
        const QByteArray sent = part(small);
        const QList<qsizetype> cuts{1, 9, 30, 70, 100, 250, sent.size() - 23, sent.size() - 10, sent.size() - 1};
        qsizetype from = 0;
        for (const qsizetype cut : cuts) {
            QVERIFY(kvm.stand->sendMore(sent.mid(from, cut - from)));
            from = cut;
            QTest::qWait(20);
        }
        // (All of the picture has come by now, and it is handed on before its line end has.)
        QTRY_COMPARE(heard.pictures.size(), 1);
        QVERIFY(kvm.stand->sendMore(sent.mid(from)));
        QCOMPARE(heard.picture(0), small);

        // And a large one, a piece at a time.
        const QByteArray large = jpeg(1920, 1080, 700'000);
        const QByteArray whole = part(large);
        for (qsizetype at = 0; at < whole.size(); at += 50'000) {
            QVERIFY(kvm.stand->sendMore(whole.mid(at, 50'000)));
            QTest::qWait(5);
        }
        QTRY_COMPARE(heard.pictures.size(), 2);
        QCOMPARE(heard.picture(1), large);
        QVERIFY(heard.ended.isEmpty());
    }

    void itComesInPiecesAsTheKvmsWebServerSendsIt()
    {
        // kvmd's video is passed on by a web server that sends an answer without end in pieces
        // ("chunked"). Qt puts them together; where they are cut is nothing to the pictures.
        MadeUpKvm kvm;
        const QByteArray first = jpeg(1920, 1080, 2000);
        const QByteArray second = jpeg(1920, 1080, 3000);
        const QByteArray sent = boundary() + part(first) + part(second);
        Answered answer(200, chunk(sent.first(700)), kind());
        answer.streams = true;
        answer.more = {"Transfer-Encoding: chunked"_ba};
        kvm.instead.insert(place(), answer);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_VERIFY(kvm.stand->isStreaming());
        QVERIFY(kvm.stand->sendMore(chunk(sent.mid(700, 1900)) + chunk(sent.mid(2600, 1)) + chunk(sent.mid(2601))));
        QTRY_COMPARE(heard.pictures.size(), 2);
        QCOMPARE(heard.picture(0), first);
        QCOMPARE(heard.picture(1), second);
        // A line that falls in the middle of such an answer is a line that fell.
        kvm.stand->endStream();
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"dropped"_s);
        QCOMPARE(heard.message(), u"The device closed the connection"_s);
    }

    void overTlsItIsTheKvmThatIsKnownByItsCertificate()
    {
        MadeUpKvm kvm(tls("first"));
        const QByteArray picture = jpeg(1920, 1080, 4000);
        kvm.instead.insert(place(), streaming(part(picture)));
        KvmdDevice::Where where = kvm.where();
        where.knownByCertificate = true;
        where.certificate = sha256Of("first");
        KvmdDevice device(where, u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.pictures.size(), 1);
        QCOMPARE(heard.picture(0), picture);
        QVERIFY(kvm.stand->sendMore(part(picture)));
        QTRY_COMPARE(heard.pictures.size(), 2);
        QVERIFY(heard.ended.isEmpty());
        QVERIFY(device.shownCertificate().isEmpty());
    }

    void whatShowsAnotherCertificateHearsNothing()
    {
        // Not the sign-in, and not the question for the stream.
        MadeUpKvm kvm(tls("second"));
        kvm.instead.insert(place(), streaming(part(jpeg(1920, 1080))));
        KvmdDevice::Where where = kvm.where();
        where.knownByCertificate = true;
        where.certificate = sha256Of("first");
        KvmdDevice device(where, u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"cert_mismatch"_s);
        QCOMPARE(heard.message(), u"Certificate does not match the one saved for this device"_s);
        QVERIFY(stream->isOver());
        QVERIFY(heard.pictures.isEmpty());
        QCOMPARE(device.shownCertificate(), sha256Of("second"));
        QVERIFY(kvm.stand->asked.isEmpty());
        QCOMPARE(kvm.signIns, 0);
    }

    void theSessionGoesOnlyToTheKvmItself()
    {
        // The driver is signed in, so the question for the stream would carry its session. Then
        // something else answers at the KVM's address, with a certificate that Windows trusts:
        // it is not the one the KVM is known by, and the question does not go out.
        const VouchedFor vouched(QStringLiteral(QKVM_TESTDATA "/tls/makers.crt"));
        auto kvm = std::make_unique<MadeUpKvm>(tls("first"));
        kvm->instead.insert(place(), streaming(part(jpeg(1920, 1080))));
        KvmdDevice::Where where = kvm->where();
        where.knownByCertificate = true;
        where.certificate = sha256Of("first");
        KvmdDevice device(where, u"secret"_s, quick());
        {
            const std::unique_ptr<KvmdStream> stream = device.watch();
            const Heard heard(stream.get());
            QTRY_COMPARE(heard.pictures.size(), 1);
        }
        const quint16 port = kvm->stand->serverPort();
        kvm.reset();
        StandIn other([](const Asked&) { return streaming(part(jpeg(1920, 1080))); }, tls("signed"), port);
        QVERIFY(other.isListening());

        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"cert_mismatch"_s);
        QVERIFY(heard.pictures.isEmpty());
        QCOMPARE(device.shownCertificate(), sha256Of("signed"));
        // No question, no session; and nobody asked for the line that keeps its video awake.
        QTest::qWait(300);
        QVERIFY(other.asked.isEmpty());
        QCOMPARE(other.live.lines, 0);
    }

    void aSessionTheKvmForgotIsSignedInToAnewAndThePicturesCome_data()
    {
        QTest::addColumn<int>("status");
        QTest::newRow("401") << 401;
        QTest::newRow("403") << 403;
    }

    void aSessionTheKvmForgotIsSignedInToAnewAndThePicturesCome()
    {
        QFETCH(int, status);
        MadeUpKvm kvm;
        const QByteArray picture = jpeg(1920, 1080, 1000);
        kvm.instead.insert(place(), streaming(part(picture)));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        {
            const std::unique_ptr<KvmdStream> stream = device.watch();
            const Heard heard(stream.get());
            QTRY_COMPARE(heard.pictures.size(), 1);
        }
        QCOMPARE(kvm.signIns, 1);
        // kvmd was started anew: the session it gave is refused, once.
        kvm.first[place()].append(refusal(status, u"UnauthorizedError"_s));
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.pictures.size(), 1);
        QCOMPARE(heard.picture(0), picture);
        QVERIFY(heard.ended.isEmpty());
        QCOMPARE(kvm.signIns, 2);
        QCOMPARE(kvm.asked(place()), 3);
        QCOMPARE(kvm.last(place())->headers.value("cookie"), "auth_token=pass2"_ba);
    }

    void aKvmThatKeepsRefusingTheSessionIsAskedTwiceAndNoMore()
    {
        MadeUpKvm kvm;
        // (Asked to sign on in a way Qt would answer by itself, with the Windows account.)
        Answered refuses = refusal(401, u"UnauthorizedError"_s);
        refuses.more = {"WWW-Authenticate: NTLM"_ba};
        kvm.instead.insert(place(), refuses);
        // The device's clock is the case's (Pace::clockBy): it stands still but where the case moves it on, so that the
        // second stream is asked for while the refusal still holds, however long a loaded PC takes, and the third once
        // it is over. (It was the PC's own: the second had to be asked for within quick()'s 800 ms of the refusal, and
        // a PC that held this thread longer had the KVM asked a third time there: outside review of 0.2.1.)
        KvmdDevice::Pace pace = quick();
        const auto clockMs = std::make_shared<std::atomic<qint64>>(0);
        pace.clockBy = [clockMs] { return clockMs->load(); };
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        // The stream's own failure, and not the session's: the KVM had only just given that one.
        // (This looked for "auth_failed" and "Device keeps rejecting the session" here: the words
        // with which the driver threw away a session that every other question was served under.)
        QCOMPARE(heard.code(), u"not_allowed"_s);
        QCOMPARE(heard.message(),
                 u"The device signed this program in and refuses its stream of pictures all the same"_s);
        QVERIFY(heard.pictures.isEmpty());
        // Signed in, refused, signed in once more, refused: and that is all.
        QCOMPARE(kvm.signIns, 2);
        QCOMPARE(kvm.asked(place()), 2);
        // Nor is the password sent again by whoever asks next, nor the KVM asked.
        const std::unique_ptr<KvmdStream> next = device.watch();
        const Heard again(next.get());
        QTRY_COMPARE(again.ended.size(), 1);
        QCOMPARE(again.code(), u"not_allowed"_s);
        QTest::qWait(200);
        QCOMPARE(kvm.signIns, 2);
        QCOMPARE(kvm.asked(place()), 2);
        for (const Asked& one : std::as_const(kvm.stand->asked)) {
            QVERIFY(!one.headers.contains("authorization"));
        }
        // After a while it is asked once more, under the session the driver has: no password goes
        // out for a stream that is refused under a session it was refused under before.
        *clockMs = qint64{pace.signInRetryMs} + 1;
        const std::unique_ptr<KvmdStream> later = device.watch();
        const Heard third(later.get());
        QTRY_COMPARE(third.ended.size(), 1);
        QCOMPARE(third.code(), u"not_allowed"_s);
        QCOMPARE(kvm.asked(place()), 3);
        QCOMPARE(kvm.last(place())->headers.value("cookie"), "auth_token=pass2"_ba);
        QCOMPARE(kvm.signIns, 2);
    }

    void aStreamThatIsRefusedCostsNoOtherQuestionItsSession_data()
    {
        QTest::addColumn<int>("status");
        QTest::newRow("401") << 401;
        QTest::newRow("403") << 403;
    }

    void aStreamThatIsRefusedCostsNoOtherQuestionItsSession()
    {
        // A KVM that refuses its stream for another reason than the session: whoever is signed
        // in may not watch one, or what stands before the KVM guards that one place by itself.
        // The driver signed in anew, was refused again, and gave the session up for lost: every
        // look, picture and button then heard "auth_failed" until the next sign-in was due, of a
        // KVM that had refused none of them anything.
        QFETCH(int, status);
        MadeUpKvm kvm;
        kvm.atx = true;
        kvm.instead.insert(place(), refusal(status, u"ForbiddenError"_s));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        // (Signed in anew once, as for any question: the session might have run out.)
        QCOMPARE(kvm.signIns, 2);
        QCOMPARE(kvm.asked(place()), 2);
        // The session the driver has is left alone: the look, the picture and the button after
        // it go out under it, and are answered.
        const core::Status after = lookedAt(device);
        QCOMPARE(after.errorCode, QString());
        QCOMPARE(after.state, u"online"_s);
        const base::Result<core::Snapshot> picture = pictureOf(device);
        QVERIFY2(picture.ok(), whyNot(picture).constData());
        QVERIFY(doneBy(device, core::Action::plain(u"atx_power"_s)).ok());
        QCOMPARE(kvm.signIns, 2);
        QCOMPARE(kvm.last("/api/atx/click")->headers.value("cookie"), "auth_token=pass2"_ba);
        // And the stream ended as its own failure.
        QCOMPARE(heard.code(), u"not_allowed"_s);
        QCOMPARE(heard.message(),
                 u"The device signed this program in and refuses its stream of pictures all the same"_s);
    }

    void aSessionTheKvmForgotAndAPasswordItNoLongerTakesIsAsEver()
    {
        // The sign-in itself is refused: that is the password's, and is said as for every question.
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming(part(jpeg(1920, 1080))));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        kvm.first[place()].append(refusal(401, u"UnauthorizedError"_s));
        kvm.password = u"another one"_s;
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"auth_failed"_s);
        QCOMPARE(
            heard.message(),
            u"Login rejected - check the username and password, and whether this KVM asks for a two-factor code"_s);
        QCOMPARE(kvm.signIns, 2);
        QCOMPARE(kvm.asked(place()), 1);
    }

    void withoutAPasswordNothingIsAsked()
    {
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming(part(jpeg(1920, 1080))));
        KvmdDevice device(kvm.where(), QString(), quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"no_password"_s);
        QVERIFY(kvm.stand->asked.isEmpty());
    }

    void aRefusedPasswordEndsItAndTheStreamIsNotAsked()
    {
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming(part(jpeg(1920, 1080))));
        KvmdDevice device(kvm.where(), u"not it"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"auth_failed"_s);
        QCOMPARE(
            heard.message(),
            u"Login rejected - check the username and password, and whether this KVM asks for a two-factor code"_s);
        QCOMPARE(kvm.asked(place()), 0);
    }

    void anotherAnswerThanAStreamIsSaid_data()
    {
        // (Its row "not there", 404, is with the KVMs that have no such stream now, below.)
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QByteArray>("calledItself");
        // With what would be a stream behind it: the status decides.
        const QByteArray stream = boundary() + part(jpeg(1920, 1080));
        const QByteArray kvmds = refusal(500, u"ServerError"_s).body;
        QTest::newRow("an error of its own") << 500 << stream << kind();
        QTest::newRow("an error of its own, in kvmd's words") << 500 << kvmds << "application/json"_ba;
        QTest::newRow("nothing to send") << 204 << stream << kind();
        // What a gateway says of what is behind it, said in kvmd's own shape: by nobody known.
        QTest::newRow("a gateway's word in kvmd's shape") << 502 << kvmds << "application/json"_ba;
        QTest::newRow("a gateway's other word in kvmd's shape") << 504 << kvmds << "application/json"_ba;
    }

    void anotherAnswerThanAStreamIsSaid()
    {
        QFETCH(int, status);
        QFETCH(QByteArray, body);
        QFETCH(QByteArray, calledItself);
        MadeUpKvm kvm;
        kvm.instead.insert(place(), Answered(status, body, calledItself));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"bad_response"_s);
        QCOMPARE(heard.message(), u"Stream failed (HTTP %1)"_s.arg(status));
        QVERIFY(heard.pictures.isEmpty());
        QCOMPARE(kvm.asked(place()), 1);
    }

    void aKvmWithoutSuchAStreamSaysSo()
    {
        // The made-up KVM as it is: it has nothing at that place. (This looked for "bad_response"
        // and "Stream failed (HTTP 404)" here, which is what a KVM that is broken is told as.)
        MadeUpKvm kvm;
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"no_stream_here"_s);
        QCOMPARE(heard.message(), u"This device does not send its picture as a stream of JPEGs"_s);
    }

    void aKvmThatHasNoSuchStreamIsToldApartFromOneThatRestsAndOneThatIsBroken_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QByteArray>("calledItself");
        const QByteArray page =
            "<html>\r\n<head><title>502 Bad Gateway</title></head>\r\n<body>\r\n<center><h1>502 Bad "
            "Gateway</h1></center>\r\n</body>\r\n</html>\r\n"_ba;
        const QByteArray html = "text/html"_ba;
        const QByteArray json = "application/json"_ba;
        QTest::newRow("no such place, in kvmd's words") << 404 << refusal(404, u"NotFoundError"_s).body << json;
        QTest::newRow("no such place, on a page") << 404 << page << html;
        // As seen on a real KVM of one maker, also while its video was awake.
        QTest::newRow("a gateway's page: nothing behind it") << 502 << page << html;
        QTest::newRow("a gateway's page: not to be had") << 503 << page << html;
        QTest::newRow("a gateway's page: it gave up waiting") << 504 << page << html;
        QTest::newRow("a gateway with nothing to say") << 502 << QByteArray() << html;
        // (This was "resting" for 502 and for 503, whatever came with them: the test of a KVM
        // whose video rests had both rows, with these few words.)
        QTest::newRow("a gateway's few words") << 502 << "resting"_ba << "text/plain"_ba;
        QTest::newRow("a gateway's few words, 503") << 503 << "resting"_ba << "text/plain"_ba;
        QTest::newRow("JSON that is not kvmd's") << 503 << R"({"error": "upstream"})"_ba << json;
        QTest::newRow("what calls itself JSON and is a page") << 503 << page << json;
        // (Far more than kvmd says in a refusal: told before the last of it has come.)
        QTest::newRow("a gateway's page without end") << 502 << QByteArray(3'000'000, 'x') << html;
        QTest::newRow("kvmd's words with far more behind them")
            << 503 << refusal(503, u"UnavailableError"_s).body + QByteArray(3'000'000, ' ') << json;
    }

    void aKvmThatHasNoSuchStreamIsToldApartFromOneThatRestsAndOneThatIsBroken()
    {
        // One maker's KVM serves no stream of JPEGs at all: its live picture comes another way,
        // and what stands before it answers this place with 502 and a page, also while its video
        // is awake. That is not "its video rests" (it was woken and asked again for ever), and
        // not "it is broken": whoever asked takes its pictures another way, one at a time, and
        // does not ask for this again.
        // (This test had every gateway's page told so, whatever was known of the video: the
        // defect. A stock KVM's gateway answers the same while its video only rests, and was
        // then never asked for its stream again. So a picture comes first here: its video is
        // awake, and what a gateway's page says of one that may rest has tests of its own, below.)
        QFETCH(int, status);
        QFETCH(QByteArray, body);
        QFETCH(QByteArray, calledItself);
        MadeUpKvm kvm;
        kvm.instead.insert(place(), Answered(status, body, calledItself));
        KvmdDevice device(kvm.where(), u"secret"_s, awakeForLong());
        QCOMPARE(lookedAt(device).state, u"online"_s);
        const base::Result<core::Snapshot> first = pictureOf(device);
        QVERIFY2(first.ok(), whyNot(first).constData());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"no_stream_here"_s);
        QCOMPARE(heard.message(), u"This device does not send its picture as a stream of JPEGs"_s);
        QVERIFY(heard.pictures.isEmpty());
        QVERIFY(stream->isOver());
        QCOMPARE(kvm.asked(place()), 1);
        QCOMPARE(kvm.signIns, 1);
        // The KVM is there, and is not left alone for it: its pictures are to be had the other way.
        const base::Result<core::Snapshot> again = pictureOf(device);
        QVERIFY2(again.ok(), whyNot(again).constData());
        QCOMPARE(kvm.signIns, 1);
    }

    void aGatewaysPageSaysThatTheVideoRestsUnlessAPictureHasJustCome_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("body");
        const QByteArray page =
            "<html>\r\n<head><title>502 Bad Gateway</title></head>\r\n<body>\r\n<center><h1>502 Bad "
            "Gateway</h1></center>\r\n</body>\r\n</html>\r\n"_ba;
        // What stands before kvmd on a stock KVM, while the program that makes the stream is not
        // running: which is whenever nobody watches.
        QTest::newRow("nothing behind it") << 502 << page;
        QTest::newRow("not to be had") << 503 << page;
        QTest::newRow("it gave up waiting") << 504 << page;
        QTest::newRow("nothing to say") << 502 << QByteArray();
        QTest::newRow("a page without end") << 502 << QByteArray(3'000'000, 'x');
    }

    void aGatewaysPageSaysThatTheVideoRestsUnlessAPictureHasJustCome()
    {
        // A gateway's page alone cannot tell a KVM that has no such stream from one whose video
        // rests; whether the video is awake can. Nothing has been seen of it here: it rests, is
        // woken, and whoever asked is told to ask again. Nothing is remembered against it.
        QFETCH(int, status);
        QFETCH(QByteArray, body);
        MadeUpKvm kvm;
        kvm.instead.insert(place(), Answered(status, body, "text/html"_ba));
        // (Its line is neither let rest nor taken for one that ended without a word within the case: the second asking
        // finds the line the first woke, kept, and begins none.)
        KvmdDevice::Pace pace = awakeForLong();
        pace.restAfterMs = 60'000;
        pace.quietMs = 60'000;
        Woken device(kvm.where(), u"secret"_s, pace);
        int wakings = 0;
        for (int time = 1; time <= 2; ++time) {
            const std::unique_ptr<KvmdStream> stream = device.watch();
            const Heard heard(stream.get());
            const std::shared_ptr<bool> kept = keptAtItsEnd(*stream, device);
            QTRY_COMPARE(heard.ended.size(), 1);
            QCOMPARE(heard.code(), u"no_stream"_s);
            QCOMPARE(heard.message(), u"Video stream is idle - waking it up"_s);
            QVERIFY(heard.pictures.isEmpty());
            QCOMPARE(kvm.asked(place()), time);
            // The line that wakes it is kept as that is said...
            QVERIFY2(*kept, "It said the video is being woken, and kept no line for it.");
            // ...and asked for once: none for the second asking (made_up_kvm.h's oneLineAWaking; made again where its
            // first try was not let in, askedAgainUntil, one more for each asking again that may have begun one).
            const Waited woken = askedAgainUntil([&kvm] { return kvm.stand->live.isConnected(); },
                                                 [&device] { return device.isKeptAwake(); }, aLineAskedFor(device));
            QVERIFY2(woken, qPrintable(woken.why()));
            wakings += time == 1 ? woken.wakings : woken.wakings - 1;
            const QString one = oneLineAWaking(kvm.stand->live.lines, wakings);
            QVERIFY2(one.isEmpty(), qPrintable(one));
        }
        // A picture of it comes: its video is awake. The same page then says that there is no
        // such stream here.
        const base::Result<core::Snapshot> picture = pictureOf(device);
        QVERIFY2(picture.ok(), whyNot(picture).constData());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"no_stream_here"_s);
        QCOMPARE(kvm.asked(place()), 3);
        QCOMPARE(kvm.signIns, 1);
    }

    void aPictureThatCameAWhileAgoSaysNothingOfAVideoThatMayRestSince()
    {
        MadeUpKvm kvm;
        kvm.instead.insert(place(), Answered(502, "<html>502 Bad Gateway</html>"_ba, "text/html"_ba));
        KvmdDevice::Pace pace = quick();
        pace.freshMs = 150;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        const base::Result<core::Snapshot> picture = pictureOf(device);
        QVERIFY2(picture.ok(), whyNot(picture).constData());
        QTest::qWait(3 * pace.freshMs);
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"no_stream"_s);
        QCOMPARE(heard.message(), u"Video stream is idle - waking it up"_s);
    }

    void aRefusalWhoseWordsNeverComeWholeIsARefusalAllTheSame()
    {
        // What comes with a refusal is waited for, to see whose words it is: no longer than a
        // stream's first picture is. Then it is read as far as it came.
        // (This test was "... is given up on", and looked for "timeout": the word for a KVM that
        // did not answer, which this one had. It counted as away for that, and its looks and
        // pictures were held back.)
        // How long that time is, is the case's to say (Pace::streamQuietBy): it is counted anew as the refusal begins,
        // and not by the bytes that come with it, however many; when that quiet is over, the stream ends. (It was a
        // quiet of 600 ms on the PC's own clock, and the end within four of them: outside review of 0.2.1.)
        MadeUpKvm kvm;
        Answered dripping(502, QByteArray(10'000, 'x'), "text/html"_ba);
        dripping.byteEveryMs = 100;
        kvm.instead.insert(place(), dripping);
        KvmdDevice::Pace pace = quick();
        pace.streamQuietMs = 60'000; // (never, here: the case's call ends the quiet)
        QList<std::function<void()>> quiets;
        pace.streamQuietBy = [&quiets](std::function<void()> over) { quiets.append(std::move(over)); };
        // (Long enough that a KVM which counted as away would still be left alone below.)
        pace.holdMs = 60'000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        // Counted as it was asked, and anew as its refusal began; then five of its bytes come (this thread's loop
        // turning meanwhile, so that those before the last are read), and count nothing anew.
        QVERIFY2(turnUntil([&quiets] { return quiets.size() >= 2; }, 60'000), "the refusal never began: hung");
        const qsizetype counted = quiets.size();
        QVERIFY2(turnUntil([&kvm] { return kvm.stand->dripped >= 5; }, 60'000), "no byte of the refusal came: hung");
        QCOMPARE(quiets.size(), counted);
        QVERIFY(heard.ended.isEmpty());
        const std::function<void()> over = quiets.constLast();
        over();
        QVERIFY(turnUntil([&heard] { return heard.ended.size() == 1; }, 60'000));
        // A gateway's few letters, of a video nothing was seen of: it rests.
        QCOMPARE(heard.code(), u"no_stream"_s);
        QCOMPARE(heard.message(), u"Video stream is idle - waking it up"_s);
        QCOMPARE(kvm.asked(place()), 1);
        // It answered, so it is there: the look and the picture after it are asked at once, and
        // answered.
        QCOMPARE(lookedAt(device).state, u"online"_s);
        const base::Result<core::Snapshot> picture = pictureOf(device);
        QVERIFY2(picture.ok(), whyNot(picture).constData());
    }

    void whatComesWithARefusalHasItsTimeAlsoWhereTheRefusalItselfCameLate()
    {
        // kvmd's own word that the video rests, of a KVM whose video was just seen awake. Read
        // whole, it is kvmd's and says "it rests"; read before its words have come, it is taken
        // for a gateway's, which says "no stream here" of a video that is awake. The answer
        // begins late, and its words come a while after its beginning: later, from the question,
        // than a stream may be silent. They are waited for as long as a stream may be silent,
        // from the beginning of the answer. (That time ran from the question: an answer that
        // began late left its words none.)
        // How long the quiets are, is the case's to say (Pace::streamQuietBy): the one counted as it was asked is over
        // as soon as the answer has begun, which leaves the words their time counted anew there; they come, and are
        // read whole. (It was a quiet of 750 ms on the PC's own clock against the words 950 ms after the question,
        // 450 after the answer's beginning: a loaded PC that took longer over the 450 had them read before they came,
        // as a gateway's. Outside review of 0.2.1.)
        MadeUpKvm kvm;
        Answered late = refusal(503, u"UnavailableError"_s);
        late.afterMs = 500;
        late.bodyAfterMs = 450;
        kvm.instead.insert(place(), late);
        KvmdDevice::Pace pace = awakeForLong();
        pace.streamQuietMs = 60'000; // (never, here: the case's call ends the quiet)
        QList<std::function<void()>> quiets;
        pace.streamQuietBy = [&quiets](std::function<void()> over) { quiets.append(std::move(over)); };
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        const base::Result<core::Snapshot> picture = pictureOf(device);
        QVERIFY2(picture.ok(), whyNot(picture).constData());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QVERIFY2(turnUntil([&quiets] { return quiets.size() >= 2; }, 60'000),
                 "the answer never began, or its beginning did not count the quiet anew: hung");
        const std::function<void()> fromTheQuestion = quiets.constFirst();
        fromTheQuestion();
        QVERIFY(turnUntil([&heard] { return heard.ended.size() == 1; }, 60'000));
        QCOMPARE(heard.code(), u"no_stream"_s);
        QCOMPARE(heard.message(), u"Video stream is idle - waking it up"_s);
        QCOMPARE(kvm.asked(place()), 1);
    }

    void aRefusalThatComesPackedIsARefusalAllTheSame()
    {
        // Packed, what came with it is not unpacked and not read: it is somebody's refusal all
        // the same, and not a KVM that is away.
        MadeUpKvm kvm;
        Answered packed(502, "<html>502 Bad Gateway</html>"_ba, "text/html"_ba);
        packed.more = {"Content-Encoding: gzip"_ba};
        kvm.instead.insert(place(), packed);
        KvmdDevice::Pace pace = patient();
        pace.holdMs = 5000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"no_stream"_s);
        QCOMPARE(kvm.asked(place()), 1);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        const base::Result<core::Snapshot> picture = pictureOf(device);
        QVERIFY2(picture.ok(), whyNot(picture).constData());
    }

    void aRefusalThatBreaksOffIsReadAsFarAsItCame_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QByteArray>("calledItself");
        QTest::addColumn<QString>("code");
        // Its video is awake (a picture has just come), so the two read differently: kvmd's own
        // words say that the video rests, and a gateway's that there is no such stream.
        QTest::newRow("kvmd's words, all of them")
            << 503 << refusal(503, u"UnavailableError"_s).body << "application/json"_ba << u"no_stream"_s;
        QTest::newRow("a gateway's page")
            << 502 << "<html>502 Bad Gateway</html>"_ba << "text/html"_ba << u"no_stream_here"_s;
    }

    void aRefusalThatBreaksOffIsReadAsFarAsItCame()
    {
        // It says that more follows than does, and the line falls: a refusal that was begun is a
        // refusal, and no KVM that is away.
        QFETCH(int, status);
        QFETCH(QByteArray, body);
        QFETCH(QByteArray, calledItself);
        QFETCH(QString, code);
        MadeUpKvm kvm;
        Answered cut(status, body, calledItself);
        cut.shortBy = 40;
        kvm.instead.insert(place(), cut);
        KvmdDevice::Pace pace = awakeForLong();
        pace.connectWithinMs = 10'000;
        pace.holdMs = 5000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        const base::Result<core::Snapshot> first = pictureOf(device);
        QVERIFY2(first.ok(), whyNot(first).constData());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), code);
        QCOMPARE(kvm.asked(place()), 1);
        // And is asked for its next picture, which a KVM that counts as away is not.
        QTest::qWait(250); // (so that it is asked anew, and not handed the picture of a moment ago)
        const auto picture = pictureOf(device);
        QVERIFY2(picture.ok(), whyNot(picture).constData());
        QCOMPARE(kvm.pictureAsks.size(), 2);
    }

    void aKvmThatSendsTheProgramElsewhereIsNotFollowed()
    {
        MadeUpKvm elsewhere;
        elsewhere.instead.insert(place(), streaming(part(jpeg(1920, 1080))));
        MadeUpKvm kvm;
        Answered moved(302, QByteArray());
        moved.more = {"Location: " + elsewhere.stand->address().toUtf8() + place()};
        kvm.instead.insert(place(), moved);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"bad_response"_s);
        QCOMPARE(heard.message(), u"Stream failed (HTTP 302)"_s);
        QTest::qWait(200);
        QVERIFY(elsewhere.stand->asked.isEmpty());
    }

    void whatIsNoStreamOfPicturesIsNotRead_data()
    {
        QTest::addColumn<QByteArray>("calledItself");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("sentence");
        // A yes with something of another kind than a stream of pictures: this KVM has none at
        // this place, and answers there with another thing (seen on one maker's real KVM while
        // its video was awake). Its pictures are to be had one at a time.
        // (These rows looked for "bad_response" here, which whoever has the KVM live takes for a
        // stream that broke and asks for again, for as long as the KVM is shown.)
        const QString none = u"no_stream_here"_s;
        const QString noStream = u"This device does not send its picture as a stream of JPEGs"_s;
        QTest::newRow("a picture") << "image/jpeg"_ba << none << noStream;
        QTest::newRow("a page") << "text/html; charset=utf-8"_ba << none << noStream;
        QTest::newRow("what kvmd answers with") << "application/json"_ba << none << noStream;
        QTest::newRow("several parts of another kind") << "multipart/mixed; boundary=" + word() << none << noStream;
        QTest::newRow("no kind at all") << QByteArray() << none << noStream;
        // What calls itself a stream of pictures and breaks the rules of one is a stream that
        // is not read here: that says nothing of whether the KVM has one.
        const QString broken = u"bad_response"_s;
        const QString notOne = u"The device sent something that is not a stream of pictures"_s;
        QTest::newRow("no word between the parts") << "multipart/x-mixed-replace"_ba << broken << notOne;
        QTest::newRow("a word that is none") << "multipart/x-mixed-replace; boundary=\"a\tb\""_ba << broken << notOne;
        QTest::newRow("the kind in capitals, and no word")
            << "Multipart/X-Mixed-Replace ; charset=utf-8"_ba << broken << notOne;
    }

    void whatIsNoStreamOfPicturesIsNotRead()
    {
        QFETCH(QByteArray, calledItself);
        QFETCH(QString, code);
        QFETCH(QString, sentence);
        MadeUpKvm kvm;
        Answered answer = streaming(part(jpeg(1920, 1080)));
        answer.type = calledItself;
        kvm.instead.insert(place(), answer);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), code);
        QCOMPARE(heard.message(), sentence);
        QVERIFY(heard.pictures.isEmpty());
        // And the line is given up: nothing more is taken of it.
        QTRY_VERIFY(!kvm.stand->isStreaming());
        QCOMPARE(kvm.asked(place()), 1);
    }

    void anAnswerThatIsPackedIsNotUnpacked()
    {
        MadeUpKvm kvm;
        Answered packed = streaming(part(jpeg(1920, 1080)));
        packed.more = {"Content-Encoding: gzip"_ba};
        kvm.instead.insert(place(), packed);
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"dropped"_s);
        QCOMPARE(heard.message(), u"The device packed its answer in a way this program does not unpack"_s);
        QVERIFY(heard.pictures.isEmpty());
    }

    void aStreamThatBreaksARuleIsEnded_data()
    {
        QTest::addColumn<QByteArray>("after"); // what follows a first picture that is right
        QTest::addColumn<int>("handedOn");     // the pictures that were whole before the rule was broken
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("message");
        const QString notRead = u"The device's stream is not one this program reads: "_s;
        const QByteArray picture = jpeg(1920, 1080);
        QTest::newRow("no length") << "Content-Type: image/jpeg\r\n\r\n" + picture + "\r\n" + boundary() << 1
                                   << u"bad_response"_s << notRead + u"it does not say how long a picture is"_s;
        QTest::newRow("a length that is none")
            << "Content-Length: -1\r\n\r\n" + picture + "\r\n" + boundary() << 1 << u"bad_response"_s
            << notRead + u"what it says a picture's length is, is none"_s;
        QTest::newRow("another word behind a picture")
            << "Content-Length: 4\r\n\r\nabcd\r\n--anotherword\r\n"_ba << 2 << u"bad_response"_s
            << notRead + u"its pictures are not set apart as it said they would be"_s;
        QTest::newRow("lines that end in LF alone")
            << "Content-Type: image/jpeg\nContent-Length: 4\n\nabcd\n"_ba << 1 << u"bad_response"_s
            << notRead + u"its lines do not end as lines do"_s;
        QTest::newRow("lines without end") << "X-More: " + QByteArray(6000, 'x') << 1 << u"bad_response"_s
                                           << notRead + u"it says far more of a picture than a KVM has reason to"_s;
        QTest::newRow("a picture larger than is taken")
            << "Content-Length: " + QByteArray::number(core::kvmd::largestPictureBytes + 1) + "\r\n\r\n" + picture << 1
            << u"dropped"_s << u"The device sent far more data than this program accepts"_s;
    }

    void aStreamThatBreaksARuleIsEnded()
    {
        QFETCH(QByteArray, after);
        QFETCH(int, handedOn);
        QFETCH(QString, code);
        QFETCH(QString, message);
        MadeUpKvm kvm;
        const QByteArray good = jpeg(1920, 1080, 800);
        kvm.instead.insert(place(), streaming(part(good)));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.pictures.size(), 1);
        QVERIFY(kvm.stand->sendMore(after));
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), code);
        QCOMPARE(heard.message(), message);
        // What was whole before it had been handed on, and nothing after it is.
        QCOMPARE(heard.pictures.size(), handedOn);
        QCOMPARE(heard.picture(0), good);
        // The line is given up there and then: a KVM is not heard out.
        QTRY_VERIFY(!kvm.stand->isStreaming());
        // And the KVM does not count as away for it.
        const std::unique_ptr<KvmdStream> next = device.watch();
        const Heard again(next.get());
        QTRY_COMPARE(again.pictures.size(), 1);
    }

    void whatIsNoAnswerOfHttpAsThisProgramReadsItEndsIt_data()
    {
        // Over plain HTTP the stream is read on a line of the program's own, which reads HTTP itself
        // (own_line_reply.h): what it does not read as an answer of HTTP ends the stream there and then, as a line that
        // fell, and nothing of it is held beyond its bounds. Each of these is read on without its rule, held for as
        // long as it goes on, or read as something else.
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArrayList>("more"); // header lines
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<int>("handedOn"); // the pictures that were whole before it
        const QByteArray stream = boundary() + part(jpeg(1920, 1080, 800));
        const QByteArrayList inPieces{"Transfer-Encoding: chunked"_ba};
        QByteArray goesOn;
        QByteArray wordsBefore;
        for (int line = 0; line < 1000; ++line) {
            goesOn += "X-After: " + QByteArray(20, 'y') + "\r\n";
            wordsBefore += "HTTP/1.1 100 X\r\n\r\n";
        }
        QTest::newRow("a status of four digits") << 2000 << QByteArrayList{} << stream << 0;
        // (Each of them short, and passed over: all of them count as the answer's head, which is read no further than
        // 16 KB. Read on, each cost the interface thread a look at a head, at the line's rate.)
        QTest::newRow("words before the answer without end")
            << 100 << QByteArrayList{}
            << wordsBefore + "HTTP/1.1 200 OK\r\nContent-Type: " + kind() + "\r\n\r\n" + stream << 0;
        QTest::newRow("a head longer than is read")
            << 200 << QByteArrayList{"X-More: " + QByteArray(20'000, 'x')} << stream << 0;
        QTest::newRow("a header without its colon") << 200 << QByteArrayList{"X-More"_ba} << stream << 0;
        QTest::newRow("a blank before a header's colon") << 200 << QByteArrayList{"X-More : y"_ba} << stream << 0;
        // (The made-up KVM says two headers of its own, its kind and that its line closes: these are the 101st on. Qt
        // reads 100 and no more: aHeadOfAHundredHeadersIsRead.)
        QByteArrayList manyHeaders;
        for (int header = 0; header < 99; ++header) {
            manyHeaders.append("X-Header-" + QByteArray::number(header) + ": y");
        }
        QTest::newRow("a head of more headers than Qt reads") << 200 << manyHeaders << stream << 0;
        // (Joined, as a header said twice is: no length. Read as the first, the stream would be read as its body, on.)
        QTest::newRow("a length said twice")
            << 200 << QByteArrayList{"Content-Length: 100000000"_ba, "Content-Length: 100000000"_ba} << stream << 0;
        QTest::newRow("a length that is none") << 200 << QByteArrayList{"Content-Length: 12ab"_ba} << stream << 0;
        // (Fifteen digits are more than any body is; more of them would be more than the count of a length holds.)
        QTest::newRow("a length of sixteen digits")
            << 200 << QByteArrayList{"Content-Length: 1000000000000000"_ba} << stream << 0;
        QTest::newRow("a piece of a length that sixteen digits say")
            << 200 << inPieces << "1000000000000000\r\n" + stream << 0;
        QTest::newRow("a piece of a length that is none") << 200 << inPieces << "x\r\n" + stream << 0;
        QTest::newRow("a piece's line longer than is read")
            << 200 << inPieces << QByteArray::number(stream.size(), 16) + ";" + QByteArray(2000, 'x') + "\r\n" + stream
            << 0;
        QTest::newRow("pieces not set apart")
            << 200 << inPieces << QByteArray::number(stream.size(), 16) + "\r\n" + stream + "XY\r\n"
            << 1;
        QTest::newRow("what follows the last piece, without end")
            << 200 << inPieces << chunk(stream) + "0\r\n" + goesOn << 1;
    }

    void whatIsNoAnswerOfHttpAsThisProgramReadsItEndsIt()
    {
        QFETCH(int, status);
        QFETCH(QByteArrayList, more);
        QFETCH(QByteArray, body);
        QFETCH(int, handedOn);
        MadeUpKvm kvm;
        Answered answer = streaming();
        answer.status = status;
        answer.more = more;
        answer.body = body;
        kvm.instead.insert(place(), answer);
        // (Neither the stream's quiet nor a picture's own time is ever over here: the case's to say, and it says
        // nothing. What ends the stream is what came.)
        KvmdDevice::Pace pace = quick();
        pace.streamQuietMs = 60'000;
        pace.streamPictureMs = 60'000;
        pace.streamQuietBy = [](const std::function<void()>&) {};
        pace.streamPictureBy = [](const std::function<void()>&) {};
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QVERIFY2(turnUntil([&heard] { return !heard.ended.isEmpty(); }, 30'000),
                 qPrintable(u"it was read on: %1 pictures"_s.arg(heard.pictures.size())));
        QCOMPARE(heard.code(), u"dropped"_s);
        QCOMPARE(heard.message(), u"The device closed the connection"_s);
        QCOMPARE(heard.pictures.size(), handedOn);
        QTRY_VERIFY(!kvm.stand->isStreaming());
    }

    void aHeadOfAHundredHeadersIsRead()
    {
        // As many as Qt 6.12 reads (QHttpHeaderParser: 100), and no fewer: the made-up KVM's two and 98 more.
        MadeUpKvm kvm;
        const QByteArray picture = jpeg(1920, 1080, 900);
        Answered answer = streaming(part(picture));
        for (int header = 0; header < 98; ++header) {
            answer.more.append("X-Header-" + QByteArray::number(header) + ": y");
        }
        kvm.instead.insert(place(), answer);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.pictures.size(), 1);
        QCOMPARE(heard.picture(0), picture);
        QVERIFY(heard.ended.isEmpty());
    }

    void aWordBeforeTheAnswerIsPassedOver()
    {
        // HTTP lets a server say "100 Continue", and others of the hundreds, before its answer: passed over, as Qt
        // passes them over, and the answer read behind them.
        MadeUpKvm kvm;
        const QByteArray picture = jpeg(1920, 1080, 900);
        Answered answer = streaming();
        answer.status = 100;
        answer.reason = "Continue";
        answer.body = "HTTP/1.1 103 Early Hints\r\nLink: </x>\r\n\r\nHTTP/1.1 200 OK\r\nContent-Type: " + kind() +
                      "\r\n\r\n" + boundary() + part(picture);
        kvm.instead.insert(place(), answer);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.pictures.size(), 1);
        QCOMPARE(heard.picture(0), picture);
        QVERIFY(heard.ended.isEmpty());
    }

    void partsSetApartByAnotherWordAreNoPictures()
    {
        // By another word than the answer named: none of them is a picture here.
        MadeUpKvm kvm;
        Answered answer = streaming();
        answer.body = QByteArray();
        kvm.instead.insert(place(), answer);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_VERIFY(kvm.stand->isStreaming());
        const QByteArray picture = jpeg(1920, 1080, 1500);
        const QByteArray other =
            "--anotherword\r\nContent-Type: image/jpeg\r\nContent-Length: " + QByteArray::number(picture.size()) +
            "\r\n\r\n" + picture + "\r\n";
        QVERIFY(kvm.stand->sendMore(other + other + other));
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"bad_response"_s);
        QCOMPARE(heard.message(),
                 u"The device's stream is not one this program reads: it does not begin with a picture"_s);
        QVERIFY(heard.pictures.isEmpty());
    }

    void theKvmSaysThatTheStreamIsOver()
    {
        MadeUpKvm kvm;
        const QByteArray last = jpeg(1920, 1080);
        // (The boundary behind the picture, with the two dashes that close.)
        QByteArray sent = part(last);
        sent.chop(2);
        kvm.instead.insert(place(), streaming(sent + "--\r\n"));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"dropped"_s);
        QCOMPARE(heard.message(), u"The device ended the stream"_s);
        QCOMPARE(heard.pictures.size(), 1);
        QCOMPARE(heard.picture(0), last);
        QTRY_VERIFY(!kvm.stand->isStreaming());
    }

    void silenceEndsIt()
    {
        // How long the stream's quiet is, is the case's to say (Pace::streamQuietBy, in the place of its timer): each
        // picture counts it anew, and every quiet counted before it is then over, as each would be long before; none
        // of them ends the stream. The quiet counted last over, with nothing come since, ends it. (It was a picture
        // every 100 ms on the PC's own clock against a quiet of 600 ms, and how long the end took after the last: a
        // loaded PC that held this thread longer than the quiet between two pictures ends the stream, and the case was
        // red by load alone. Outside review of 0.2.1.) No verdict here is how long anything took.
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming());
        KvmdDevice::Pace pace = quick();
        pace.streamQuietMs = 60'000; // (never, here: the case's calls end each quiet)
        QList<std::function<void()>> quiets;
        pace.streamQuietBy = [&quiets](std::function<void()> over) { quiets.append(std::move(over)); };
        // (A copy is called: what it does may count another quiet, and the list grows meanwhile.)
        const auto overIs = [&quiets](qsizetype index) {
            const std::function<void()> over = quiets.at(index);
            over();
        };
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QVERIFY(turnUntil([&kvm] { return kvm.stand->isStreaming(); }, 60'000));
        // There is no limit on the whole of it: for far longer than nothing may come, pictures do.
        const QByteArray picture = jpeg(1920, 1080, 2000);
        for (int sent = 1; sent <= 20; ++sent) {
            const qsizetype before = quiets.size();
            QVERIFY(kvm.stand->sendMore(part(picture)));
            QVERIFY2(turnUntil([&heard, sent] { return heard.pictures.size() == sent; }, 60'000),
                     qPrintable(u"picture %1 never came: hung"_s.arg(sent)));
            QVERIFY2(quiets.size() > before, qPrintable(u"picture %1 did not count the quiet anew"_s.arg(sent)));
            for (qsizetype index = 0; index < quiets.size() - 1; ++index) {
                overIs(index);
            }
            QVERIFY2(heard.ended.isEmpty(), qPrintable(heard.code() + u" after picture "_s + QString::number(sent)));
        }
        // Then nothing comes, and the quiet counted last is over.
        overIs(quiets.size() - 1);
        QVERIFY(turnUntil([&heard] { return heard.ended.size() == 1; }, 60'000));
        QCOMPARE(heard.code(), u"timeout"_s);
        QCOMPARE(heard.message(), u"Device did not respond in time"_s);
        QCOMPARE(heard.pictures.size(), 20);
        QTRY_VERIFY(!kvm.stand->isStreaming());
    }

    void onItsOwnTimerSilenceIsCountedFromTheLastPictureThatCame()
    {
        // The case above on the stream's own timer of its quiet (Pace::streamQuietMs, and no streamQuietBy), which is
        // what the program runs: pictures, each a moment after the one before was handed on, for several quiets of a
        // second; then nothing. Whenever the stream ends, it ends no sooner than a quiet after the last picture was
        // handed on, on the PC's clock, since each picture counts the quiet anew as it is handed on: a lower bound
        // alone, which load cannot break. (A loaded PC that held this thread for longer than a quiet between two
        // pictures has the stream ended rightly, and the bound holds all the same.) How much later it ends, the case
        // does not say, but for a minute against a hang alone. (Outside review of 0.2.1: with every case of the
        // quiet on the seam, a timer started only where none was running passed, which ends a healthy stream at its
        // first quiet.) The sign-in before it has a minute to be let in, answered and whole, and the stream's question
        // a minute to be let in, as the KVM answers at once: with the 1.5 s of quick() then, a PC that held this thread
        // that long between the question and Qt's word that it went had it told as "unreachable" (outside review of
        // 0.2.1).
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming());
        KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 60'000;
        pace.quietMs = 60'000;
        pace.transferMs = 60'000;
        pace.streamQuietMs = 1000;
        pace.streamPictureMs = 600'000; // (a picture's own time ends nothing here)
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QElapsedTimer clock;
        clock.start();
        qint64 lastHandedAt = -1;
        qint64 endedAt = -1;
        // Before the stream is asked for: the first quiet is counted from later than this.
        const qint64 askedAt = clock.elapsed();
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        connect(stream.get(), &KvmdStream::pictureCame, this,
                [&clock, &lastHandedAt] { lastHandedAt = clock.elapsed(); });
        connect(stream.get(), &KvmdStream::ended, this, [&clock, &endedAt] { endedAt = clock.elapsed(); });
        QVERIFY2(turnUntil([&kvm] { return kvm.stand->isStreaming(); }, 60'000), "never answered: hung");
        const QByteArray picture = jpeg(1920, 1080, 2000);
        const qint64 sendingFrom = clock.elapsed();
        int sent = 0;
        while (heard.ended.isEmpty() && clock.elapsed() - sendingFrom < qint64{4} * pace.streamQuietMs &&
               kvm.stand->sendMore(part(picture))) {
            ++sent;
            const auto came = [&heard, sent] { return heard.pictures.size() == sent || !heard.ended.isEmpty(); };
            QVERIFY2(turnUntil(came, 60'000), qPrintable(u"picture %1 never came: hung"_s.arg(sent)));
            QTest::qWait(100);
        }
        QVERIFY2(turnUntil([&heard] { return !heard.ended.isEmpty(); }, 60'000),
                 "nothing came, and the stream went on: hung");
        QCOMPARE(heard.code(), u"timeout"_s);
        QCOMPARE(heard.message(), u"Device did not respond in time"_s);
        // No sooner than its quiet after the last that came. (A timer of Windows' may come up to a tick of its clock
        // early: a tenth of the quiet is left for that.)
        const qint64 quietMs = endedAt - (lastHandedAt >= 0 ? lastHandedAt : askedAt);
        const QString said = u"ended %1 ms after the last of %2 pictures (%3 sent): the quiet was not counted anew"_s;
        QVERIFY2(quietMs >= qint64{pace.streamQuietMs} * 9 / 10,
                 qPrintable(said.arg(quietMs).arg(heard.pictures.size()).arg(sent)));
        QTRY_VERIFY(!kvm.stand->isStreaming());
    }

    void halfAPictureAndThenSilenceEndsItToo()
    {
        MadeUpKvm kvm;
        const QByteArray sent = part(jpeg(1920, 1080, 5000));
        kvm.instead.insert(place(), streaming(sent.first(3000)));
        KvmdDevice::Pace pace = quick();
        pace.streamQuietMs = 500;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"timeout"_s);
        QVERIFY(heard.pictures.isEmpty());
    }

    void aKvmThatTakesTheQuestionAndSaysNothingIsGivenUpOn()
    {
        // How long the stream's quiet is, is the case's to say (Pace::streamQuietBy), and the KVM counts as away for a
        // minute: so whoever asks next, asks within it however long a loaded PC takes. (It was a quiet of 500 ms on the
        // PC's own clock that the second stream had to end within, and a KVM away for 1.5 s. Outside review of 0.2.1.)
        MadeUpKvm kvm;
        Answered silent;
        silent.never = true;
        kvm.instead.insert(place(), silent);
        KvmdDevice::Pace pace = quick();
        pace.streamQuietMs = 60'000; // (never, here: the case's call ends the quiet)
        QList<std::function<void()>> quiets;
        pace.streamQuietBy = [&quiets](std::function<void()> over) { quiets.append(std::move(over)); };
        pace.holdMs = 60'000;
        pace.longestHoldMs = 60'000; // (the hold is the shorter of the two: with quick()'s 1.6 s it was not a minute)
        pace.connectWithinMs = 60'000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const WentOut went;
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        // Asked, and nothing comes: the quiet counted as it was asked is over, once the KVM has the question and Qt's
        // word that it went out has come to this thread. (Given up before that word, which may come after the KVM has
        // heard it, it is told as a KVM that never let the line in, DeviceAsker::whyNoAnswer, as designed: so this
        // took either word, and a stream that told a KVM which took the question by a word of its own passed. Outside
        // review of 0.2.1.)
        const auto wentOut = [&] { return kvm.asked(place()) == 1 && !quiets.isEmpty() && went.times > 0; };
        QVERIFY2(turnUntil(wentOut, 60'000), "the stream was never asked for, or Qt never said it went out: hung");
        const std::function<void()> over = quiets.constLast();
        over();
        QVERIFY(turnUntil([&heard] { return heard.ended.size() == 1; }, 60'000));
        QCOMPARE(heard.code(), u"timeout"_s);
        QCOMPARE(heard.message(), u"Device did not respond in time"_s);
        QCOMPARE(kvm.asked(place()), 1);
        // It did not answer, so it counts as away, as after every question: whoever asks at
        // once is told so, and the KVM is left alone: told with no quiet counted, and nothing asked.
        const qsizetype quietsBefore = quiets.size();
        const std::unique_ptr<KvmdStream> next = device.watch();
        const Heard again(next.get());
        QVERIFY(turnUntil([&again] { return again.ended.size() == 1; }, 60'000));
        QCOMPARE(again.code(), heard.code());
        QCOMPARE(quiets.size(), quietsBefore);
        QCOMPARE(kvm.asked(place()), 1);
    }

    void nobodyAtTheAddressIsUnreachable()
    {
        const core::testing::NobodyThere nobody;
        KvmdDevice::Where where;
        where.address = QUrl(nobody.address());
        KvmdDevice device(where, u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE_WITH_TIMEOUT(heard.ended.size(), 1, 15000);
        QCOMPARE(heard.code(), u"unreachable"_s);
        QCOMPARE(heard.message(), u"Device is unreachable"_s);
    }

    void aKvmThatHangsUpEndsIt()
    {
        MadeUpKvm kvm;
        const QByteArray picture = jpeg(1920, 1080, 3000);
        kvm.instead.insert(place(), streaming(part(picture)));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        {
            // It falls over, in the middle of a picture.
            const std::unique_ptr<KvmdStream> stream = device.watch();
            const Heard heard(stream.get());
            QTRY_COMPARE(heard.pictures.size(), 1);
            QVERIFY(kvm.stand->sendMore(part(picture).first(1000)));
            QTest::qWait(50);
            kvm.stand->cutStream();
            QTRY_COMPARE(heard.ended.size(), 1);
            QCOMPARE(heard.code(), u"dropped"_s);
            QCOMPARE(heard.pictures.size(), 1);
            QVERIFY(stream->isOver());
        }
        {
            // It closes the line as a server that is done: the pictures it sent before that
            // arrive, and half a one is none.
            const std::unique_ptr<KvmdStream> stream = device.watch();
            const Heard heard(stream.get());
            QTRY_COMPARE(heard.pictures.size(), 1);
            QVERIFY(kvm.stand->sendMore(part(picture) + part(picture).first(1000)));
            kvm.stand->endStream();
            QTRY_COMPARE(heard.ended.size(), 1);
            QCOMPARE(heard.code(), u"dropped"_s);
            QCOMPARE(heard.message(), u"The device ended the stream"_s);
            QCOMPARE(heard.pictures.size(), 2);
        }
        // Its stream fell, the KVM answered: it is not left alone for that.
        const std::unique_ptr<KvmdStream> next = device.watch();
        const Heard again(next.get());
        QTRY_COMPARE(again.pictures.size(), 1);
    }

    void aKvmThatHangsUpOnTheQuestionEndsIt()
    {
        MadeUpKvm kvm;
        Answered gone;
        gone.hangUp = true;
        kvm.instead.insert(place(), gone);
        KvmdDevice device(kvm.where(), u"secret"_s, patient());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"dropped"_s);
        QCOMPARE(heard.message(), u"The device closed the connection"_s);
    }

    void closedItSaysNothingMore()
    {
        MadeUpKvm kvm;
        const QByteArray picture = jpeg(1920, 1080, 3000);
        kvm.instead.insert(place(), streaming(part(picture)));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.pictures.size(), 1);
        // More is on its way when it is closed.
        QVERIFY(kvm.stand->sendMore(part(picture) + part(picture)));
        stream->close();
        QVERIFY(stream->isOver());
        // The line is given up, and nothing is said: no picture, and not that it ended.
        QTRY_VERIFY(!kvm.stand->isStreaming());
        QTest::qWait(300);
        QCOMPARE(heard.pictures.size(), 1);
        QVERIFY(heard.ended.isEmpty());
        stream->close(); // (a second time is nothing)
    }

    void closedBeforeItBeganNothingIsAsked()
    {
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming(part(jpeg(1920, 1080))));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        stream->close();
        QTest::qWait(400);
        QVERIFY(kvm.stand->asked.isEmpty());
        QVERIFY(heard.pictures.isEmpty());
        QVERIFY(heard.ended.isEmpty());

        // And one that is closed while it is being signed in asks for no stream after that.
        Answered late = core::testing::good({{u"token"_s, u"pass9"_s}});
        late.afterMs = 300;
        kvm.passes.insert("pass9"_ba);
        kvm.instead.insert("/api/auth/login"_ba, late);
        const std::unique_ptr<KvmdStream> next = device.watch();
        const Heard again(next.get());
        QTRY_COMPARE(kvm.stand->asked.size(), 2); // (the question asked first, and the sign-in, out)
        next->close();
        QTest::qWait(700);
        QCOMPARE(kvm.asked(place()), 0);
        QVERIFY(again.ended.isEmpty());
    }

    void whoeverIsHandedAPictureMayCloseItThere()
    {
        MadeUpKvm kvm;
        const QByteArray picture = jpeg(1920, 1080, 500);
        // Three pictures in one breath: the second and the third are in hand when the first is
        // handed on.
        kvm.instead.insert(place(), streaming(part(picture) + part(picture) + part(picture)));
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        {
            const std::unique_ptr<KvmdStream> stream = device.watch();
            const Heard heard(stream.get());
            connect(stream.get(), &KvmdStream::pictureCame, this, [&stream] { stream->close(); });
            QTRY_COMPARE(heard.pictures.size(), 1);
            QTest::qWait(300);
            QCOMPARE(heard.pictures.size(), 1);
            QVERIFY(heard.ended.isEmpty());
        }
        // Or let go of it.
        std::unique_ptr<KvmdStream> stream = device.watch();
        int came = 0;
        connect(stream.get(), &KvmdStream::pictureCame, this, [&stream, &came] {
            ++came;
            stream.reset();
        });
        QTRY_COMPARE(came, 1);
        QTest::qWait(300);
        QCOMPARE(came, 1);
        QTRY_VERIFY(!kvm.stand->isStreaming());
    }

    void whoeverHearsThatItEndedMayLetGoOfItThere()
    {
        MadeUpKvm kvm; // (it has no stream: the answer is its end)
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        std::unique_ptr<KvmdStream> stream = device.watch();
        int ends = 0;
        connect(stream.get(), &KvmdStream::ended, this, [&stream, &ends] {
            ++ends;
            stream.reset();
        });
        QTRY_COMPARE(ends, 1);
        QTest::qWait(200);
        QCOMPARE(ends, 1);
    }

    void aStreamOutlastsItsDeviceAndIsOverThen()
    {
        MadeUpKvm kvm;
        const QByteArray picture = jpeg(1920, 1080, 3000);
        kvm.instead.insert(place(), streaming(part(picture)));
        auto device = std::make_unique<KvmdDevice>(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device->watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.pictures.size(), 1);
        QVERIFY(kvm.stand->sendMore(part(picture) + part(picture)));
        device.reset();
        // Said once, a turn later, and nothing after it.
        QVERIFY(stream->isOver());
        QVERIFY(heard.ended.isEmpty());
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"closed"_s);
        QCOMPARE(heard.message(), u"The connection to the device was closed"_s);
        // The line went with the device.
        QTRY_VERIFY(!kvm.stand->isStreaming());
        QTest::qWait(300);
        QCOMPARE(heard.pictures.size(), 1);
        QCOMPARE(heard.ended.size(), 1);
        stream->close(); // (touches nothing of what is gone)
    }

    void aDeviceThatGoesWhileItsStreamIsBeingOpenedEndsItToo()
    {
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming(part(jpeg(1920, 1080))));
        Answered late = core::testing::good({{u"token"_s, u"pass9"_s}});
        late.afterMs = 400;
        kvm.instead.insert("/api/auth/login"_ba, late);
        auto device = std::make_unique<KvmdDevice>(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device->watch();
        const Heard heard(stream.get());
        // One that had ended by itself before hears nothing of the device's end.
        MadeUpKvm without;
        auto other = std::make_unique<KvmdDevice>(without.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> over = other->watch();
        const Heard before(over.get());
        QTRY_COMPARE(before.ended.size(), 1);
        other.reset();

        QTRY_COMPARE(kvm.stand->asked.size(), 2); // (the question asked first, and the sign-in, out)
        device.reset();
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"closed"_s);
        QTest::qWait(700);
        QCOMPARE(kvm.asked(place()), 0);
        QCOMPARE(heard.ended.size(), 1);
        QCOMPARE(before.ended.size(), 1);
        // (What a KVM without such a stream is told as: "bad_response" before that had a word.)
        QCOMPARE(before.code(), u"no_stream_here"_s);
    }

    void aStreamThatIsClosedAsItsDeviceGoesSaysNothing()
    {
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming(part(jpeg(1920, 1080))));
        auto device = std::make_unique<KvmdDevice>(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device->watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.pictures.size(), 1);
        device.reset();
        stream->close();
        QTest::qWait(200);
        QVERIFY(heard.ended.isEmpty());

        // And a stream that goes before its device leaves the device as it was.
        KvmdDevice next(kvm.where(), u"secret"_s, quick());
        {
            const std::unique_ptr<KvmdStream> first = next.watch();
            const Heard one(first.get());
            QTRY_COMPARE(one.pictures.size(), 1);
        }
        const std::unique_ptr<KvmdStream> second = next.watch();
        const Heard two(second.get());
        QTRY_COMPARE(two.pictures.size(), 1);
    }

    void aKvmThatSendsFasterThanItIsReadIsHeldBackByTheLine_data()
    {
        // The room Windows has at this program's end of the line for what came and was not taken off it: its own
        // choice, some 256 KB here; or 64 MB, as a line through a slow way far off may have Windows make, and as
        // anything that can set it may. (Over plain HTTP Qt took all of what Windows held there into this program at
        // once: 57 megabytes of the 60, while the stream's own count said under one. 2026-11-27.)
        // And the stream as ustreamer sends it, with no length; or as a web server before it may, in pieces
        // ("chunked"), here one piece that says it is far longer than all of it (Qt took all Windows held of that too).
        // And whoever is handed a picture holds this thread over it, or lets its loop turn meanwhile, as it may
        // (kvmd_stream.h). Held, nothing more comes off the line until the picture is taken (a line hands on its next
        // piece once the one under way is taken: device_line.h), and then the stream reads all that came. Turning, the
        // line reads on meanwhile, up to what may wait to be read, and is held back there. (Taken and not handed, with
        // a line of 512 KB a time: 1.0 to 1.6 MB in each row, 2026-11-28.)
        QTest::addColumn<int>("room");
        QTest::addColumn<bool>("inOnePiece");
        QTest::addColumn<bool>("turnsTheLoop");
        QTest::newRow("as Windows makes room at this end") << 0 << false << false;
        QTest::newRow("sixty-four megabytes of room at this end") << 64 * 1024 * 1024 << false << false;
        QTest::newRow("in one piece of no end, with sixty-four megabytes of room at this end")
            << 64 * 1024 * 1024 << true << false;
        QTest::newRow("the loop turned over each picture, with sixty-four megabytes of room at this end")
            << 64 * 1024 * 1024 << false << true;
    }

    void aKvmThatSendsFasterThanItIsReadIsHeldBackByTheLine()
    {
        // Sixty megabytes of pictures, sent as fast as the line takes them, to somebody who
        // takes a while over each. What this program has taken off its line and not handed on
        // yet is what it holds of them: that stays small, and the rest of it stays with Windows
        // on the line and with the KVM, which is held back. (1.0 to 1.6 MB on the program's own
        // line, 2026-11-28. On Qt's line before it 1.7, and 56 with the limit on what waits to be
        // read taken out; on the program's own line that limit does not hold it here, as the
        // stream reads all that waits at each turn: test_core_device_asker's
        // anAnswerWithoutEndOverPlainHttpHoldsNoMoreThanItMayAndReadsOn holds it to it.)
        QFETCH(int, room);
        QFETCH(bool, inOnePiece);
        QFETCH(bool, turnsTheLoop);
        const QByteArray picture = jpeg(1920, 1080, 250'000);
        Flood kvm(part(picture), 240, room > 0, inOnePiece);
        KvmdDevice::Where where;
        where.address = QUrl(kvm.address());
        KvmdDevice device(where, u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const qint64 each = part(picture).size();
        const qint64 head = kvm.head().size();
        Socket end = noSocket;
        qint64 handed = 0;
        qint64 taken = -1;
        // What had come off the line as the hundredth picture was handed: where the loop turns over each picture, the
        // stream may read on to the end before this thread's own loop looks again (a line of 256 KB a time did).
        qint64 takenByTheHundredth = -1;
        qint64 mostOwn = 0;
        qint64 mostSent = 0;
        qint64 mostHeld = 0;
        bool allTheSame = true;
        // Where Windows is given its room at this end: how much of the stream it held there when this thread let the
        // stream be read on after its first picture (below), -1 where it was not looked at; and whether the room was
        // made by then: Windows held eight megabytes there, or the KVM had handed Windows all it sends (which it
        // cannot where the room is what Windows makes itself, some 256 KB, and this program holds its stream back).
        qint64 heldByWindows = -1;
        bool roomLookedAt = false;
        bool roomMade = room == 0;
        constexpr qint64 eightMegabytes = qint64{8} * 1024 * 1024;
        // (This program's end of the line is looked for once, at the first picture where it was not found before: where
        // it is not found then, the case says so in its own words, and does not look again at every picture.)
        bool endLookedFor = room > 0;
        connect(stream.get(), &KvmdStream::pictureCame, this, [&](const QByteArray& came) {
            handed += each;
            if (!std::exchange(endLookedFor, true)) {
                end = socketOfThisProgram(kvm.askedFrom(), kvm.port());
            } else if (room > 0 && !std::exchange(roomLookedAt, true)) {
                // This thread, which the stream is read on, is held here at the first picture until Windows holds
                // eight megabytes of it at this end, or the KVM has handed Windows all it sends: what this program
                // takes off its line of that is what the case counts. (Held on what Windows and the KVM say, not for
                // a time: the half minute is against a hang alone. Over plain HTTP Qt then took all of it into this
                // program at once.)
                QElapsedTimer waited;
                waited.start();
                while ((heldByWindows = waitingAt(end)) < eightMegabytes && kvm.sent() < kvm.all() &&
                       waited.elapsed() < 30'000) {
                    QThread::msleep(2);
                }
                roomMade = heldByWindows >= eightMegabytes || kvm.sent() == kvm.all();
            }
            if (const qint64 now = end == noSocket ? -1 : takenOffAt(end); now >= 0) {
                taken = now - head;
                mostOwn = std::max(mostOwn, taken - handed);
            }
            if (handed == 100 * each) {
                takenByTheHundredth = taken;
            }
            mostSent = std::max(mostSent, kvm.sent() - handed);
            mostHeld = std::max(mostHeld, stream->held());
            allTheSame = allTheSame && came == picture;
            if (turnsTheLoop) {
                // (A loop of its own, which turns for all of the ten milliseconds: QTest::qWait looks at what waits
                // once, and then sleeps.)
                QEventLoop turning;
                QTimer::singleShot(10, &turning, &QEventLoop::quit);
                turning.exec();
            } else {
                QThread::msleep(10);
            }
            mostHeld = std::max(mostHeld, stream->held());
        });
        const Heard heard(stream.get());
        if (room > 0) {
            // That room is made before the KVM sends anything of its stream (it holds the stream until then): Windows
            // says how much room there is with each word it gives the KVM's end, and a room made larger while the line
            // stood full, nothing taken off it, was never said.
            QVERIFY2(QTest::qWaitFor([&kvm] { return kvm.askedFrom() != 0; }, 60'000),
                     "the stream was never asked for");
            end = socketOfThisProgram(kvm.askedFrom(), kvm.port());
            QVERIFY2(end != noSocket, "this program's end of the line was not found");
            QVERIFY(roomAt(end, room));
            kvm.letGo();
        }
        QVERIFY2(QTest::qWaitFor([&heard] { return heard.pictures.size() >= 100 || !heard.ended.isEmpty(); }, 60'000),
                 qPrintable(u"it hung: %1 pictures in a minute, and no end"_s.arg(heard.pictures.size())));
        QVERIFY2(heard.ended.isEmpty(), qPrintable(heard.code()));
        QVERIFY(allTheSame);
        // Two things are shown, and they are not one. `mostOwn` counts what came to this
        // program's end of the line and was taken off it, by Windows' count there (TCP_INFO's
        // BytesIn, less what waits to be read), and was not handed on yet: all that this program
        // holds of the stream, wherever in it, and it says that the KVM is held back. Neither end
        // of the line's own room in Windows is in it, which Windows makes as large as it likes.
        // (Until 2026-11-27 the count was what the made-up KVM had handed to Windows, `mostSent`
        // now, said with a failure, and so it took in Windows at both ends: two whole runs of this
        // program of 120 on a loaded VM saw 57 of the 60 megabytes sent while some ten pictures
        // were handed, and did not say where they were. Windows given 64 megabytes of room at the
        // KVM's end took 58 of them there, while this program held 1.7. Nor is the KVM's end's own
        // count of what it sent on any better: it ran up to 11 megabytes ahead of what came to
        // this end, with nothing sent again.) That stays under what the stream says it holds in
        // all (kvmd_stream.h, statedHeldBytes: 2.1 MiB) beside the picture under way, whatever
        // room Windows has at this end. Over plain HTTP that is so
        // since the stream is read on a line of the program's own: Qt took off the line at once
        // whatever Windows held at this end, and given 64 megabytes of room here it took 57 of
        // them into this program, which no count of the stream's showed (2026-11-27).
        // `mostHeld` is what this program itself can count of it, asked of the stream while
        // somebody is slow over a picture: what has come and waits to be read, and the room made
        // for the picture under way. That stays under what the stream promises
        // (KvmdStream::mostUnreadBytes), with one picture's room beside it.
        const QString said =
            u"taken off the line and not handed: %1; sent and not handed: %2; held by the stream: %3; taken: %4 (by "
            u"the "
            u"hundredth picture: %5); held by Windows at this end: %6"_s.arg(
                QString::number(mostOwn), QString::number(mostSent), QString::number(mostHeld), QString::number(taken),
                QString::number(takenByTheHundredth), QString::number(heldByWindows));
        qInfo().noquote() << said;
        QVERIFY2(roomMade, qPrintable(u"Windows at this end held too little of what the KVM sent, and the KVM did not "
                                      u"send it all: the room was not made. "_s +
                                      said));
        // Every picture handed came over that end of the line: less taken off it there says that Windows did not say,
        // or that the end is another's. (Windows' count is of one moment, line_ends.h; a picture's room for the
        // boundary behind the last, which may not have come off the line when that picture is whole.)
        QVERIFY2(taken >= handed - each, qPrintable(u"not this program's end of the line: "_s + said));
        QVERIFY2(mostHeld > 0 && mostHeld <= KvmdStream::mostUnreadBytes + each, qPrintable(said));
        QVERIFY2(mostOwn <= statedHeldBytes + each, qPrintable(said));
        // (And the KVM was held back: of all it sends, not all had come off the line by the hundredth picture.)
        QVERIFY2(takenByTheHundredth >= 0 && takenByTheHundredth < kvm.all(), qPrintable(said));
    }

    void aStreamIsNotGatheredBeyondItsBoundWhereThisThreadIsHeldAsItIsAsked_data()
    {
        // Qt starts a GET from inside get(), and its own thread reads the answer, with no bound, as fast as it comes,
        // until the reply's bound reaches it by a word queued to it; and what it took before that it never counts
        // against the bound (Qt 6.12: QNetworkReplyHttpImpl, QHttpThreadDelegate). So where this thread is held between
        // the question and its bound, as a loaded PC may hold it, Qt takes in what the KVM sends meanwhile (outside
        // review of 0.2.1: given a stall of 200 ms there, a stream held 13 MB of a bound of 1 MB). Over TLS on a
        // line Qt keeps from the questions before (a look's, as a wall asks them), as here: on a new one Qt waits for
        // this thread to hear that the two agreed on how to speak before it asks, and nothing comes meanwhile. Held at
        // the first word said to the question once it is made, the bound is there before it (DeviceAsker::sendOut), and
        // the stream holds no more than it says (a bound said after that word is told; a program that stands between
        // the question and its bound with no word said is not, the KVM sending nothing meanwhile: what comes then is
        // the next rows'). Held while Qt makes it, after Qt's thread has the question and before
        // any word can be said to it (where Qt gives the reply its first child, the timer of its transfer: held_at.h),
        // Qt takes in what comes. That is not read on with a bound that much looser: the stream is asked for anew,
        // once, and reads on as the KVM sends (outside review of 0.2.1: it was given up, and a first stream that
        // ended so closed a live view as "far more data than this program accepts"). Held so at that question as well,
        // the stream is over, in words of the program's own. In the clear the stream is on the program's own line,
        // which takes off it here alone, a piece a turn of this thread: held once its question went (DeviceAsker says
        // it: "wentOut"), the KVM sending far more meanwhile than the stream may hold, it holds no more than it says
        // (held at the first word, it was held before the line was up, which asks only then, and the
        // KVM had sent nothing by the end of the hold). And where it is the stream's silence look, not readyRead, that
        // is first to find what Qt took in (QuietAmidst), as where this thread comes back from being busy elsewhere
        // while Qt's thread still hands on what it took: the stream is asked for anew from inside that look, which then
        // gave up a question that was gone, and the program ended there (outside review of 0.2.1).
        QTest::addColumn<bool>("encrypted");
        QTest::addColumn<int>("heldAt");      // a QEvent::Type
        QTest::addColumn<QByteArray>("word"); // a word of this name alone (none: the first word, or no word)
        QTest::addColumn<int>("holds");       // the stream's questions held there, each once
        QTest::addColumn<int>("askings");     // how often the stream is asked for
        QTest::addColumn<bool>("givenUp");
        QTest::addColumn<bool>("quietFirst"); // the silence look first to find it
        const int atAWord = QEvent::DynamicPropertyChange;
        const int whileQtMakesIt = QEvent::ChildAdded;
        QTest::newRow("over TLS on a kept line, held at the first word to the question")
            << true << atAWord << QByteArray() << 1 << 1 << false << false;
        QTest::newRow("over TLS on a kept line, held while Qt makes the question")
            << true << whileQtMakesIt << QByteArray() << 1 << 2 << false << false;
        QTest::newRow("over TLS on kept lines, held while Qt makes the question and again as it is asked anew")
            << true << whileQtMakesIt << QByteArray() << 2 << 2 << true << false;
        QTest::newRow("in the clear, held once the question went")
            << false << atAWord << "wentOut"_ba << 1 << 1 << false << false;
        QTest::newRow("over TLS on a kept line, held while Qt makes the question, its silence look first to find it")
            << true << whileQtMakesIt << QByteArray() << 1 << 2 << false << true;
    }

    void aStreamIsNotGatheredBeyondItsBoundWhereThisThreadIsHeldAsItIsAsked()
    {
        QFETCH(bool, encrypted);
        QFETCH(int, heldAt);
        QFETCH(QByteArray, word);
        QFETCH(int, holds);
        QFETCH(int, askings);
        QFETCH(bool, givenUp);
        QFETCH(bool, quietFirst);
        const QByteArray picture = jpeg(1920, 1080, 250'000);
        const qint64 each = part(picture).size();
        // (Pieces enough, at each asking, for the hundred pictures the case looks for: at once at those this thread is
        // held at while Qt makes the question, and at any other only once its bound was said. Its pictures a while on
        // their way: below.)
        const std::optional<core::testing::Tls> certificate =
            encrypted ? std::optional<core::testing::Tls>(tls("first")) : std::nullopt;
        KvmElsewhere kvm(certificate, part(picture), 480, heldAt == QEvent::ChildAdded ? holds : 0, 150);
        KvmdDevice::Where where = kvm.where();
        if (encrypted) {
            where.knownByCertificate = true;
            where.certificate = sha256Of("first");
        }
        KvmdDevice::Pace pace = roomy();
        // (Where the silence look is the case's to call: when it is over, the case says, and otherwise it never is.)
        QList<std::function<void()>> quiets;
        std::optional<QuietAmidst> amidst;
        if (quietFirst) {
            pace.streamQuietBy = [&quiets](std::function<void()> over) { quiets.append(std::move(over)); };
            amidst.emplace(quiets);
        }
        KvmdDevice device(where, u"secret"_s, pace);
        // A look first, as a wall makes them: its lines are kept for the next question.
        device.look();
        std::optional<bool> stillLooking;
        device.afterLook(30'000, [&stillLooking](bool still) { stillLooking = still; });
        QVERIFY(turnUntil([&stillLooking] { return stillLooking.has_value(); }, 40'000));
        QVERIFY2(!*stillLooking && device.status().state == u"online"_s, qPrintable(device.status().state));
        // Then three pictures at once, of three sizes, each a while on its way: Qt makes a line for each, and keeps it,
        // so that a stream asked anew finds one that asked before (on one Qt makes anew over TLS nothing comes before
        // its bound, and the twice row's second hold showed nothing: it read on, 3 rounds of 62 on the loaded build
        // box, its second asking on a line that had asked nothing before).
        int opened = 0;
        for (const int width : {100, 700, 100'000}) {
            device.askSnapshot(width, [&opened](const base::Result<core::Snapshot>& /*picture*/) { ++opened; });
        }
        QVERIFY(turnUntil([&opened] { return opened == 3; }, 30'000));
        // And a second for the lines Qt made for it to settle: one made beside another, that went unused, may still be
        // agreeing on how to speak, and Qt's thread waits for this thread to hear that it has
        // (BlockingQueuedConnection), asking nothing meanwhile, the stream's question neither (seen on a test VM).
        static_cast<void>(turnUntil([] { return false; }, 1000));
        // Half a second: on this PC's own address far longer than the line takes over the 120 MB the KVM sends.
        int sentByTheEnd = -1; // (of the pieces, when the first hold ended)
        const core::testing::HeldAt held(
            static_cast<QEvent::Type>(heldAt), QString::fromLatin1(place()), 500,
            [&kvm, &sentByTheEnd] {
                if (sentByTheEnd < 0) {
                    sentByTheEnd = kvm.sent();
                }
            },
            word, holds,
            // (And on, where a loaded PC has Qt's thread ask late: a hold that the KVM sent nothing in shows nothing of
            // what comes before the bound, and the case fails. Twelve pictures of the stream that hold's question asks
            // for, the first hold's the first, are more than any row looks for.)
            [&kvm, hold = 0]() mutable {
                ++hold;
                return [&kvm, hold] { return kvm.sentOfAsking(hold) >= 12; };
            });
        const FirstWords firstWords([&kvm] { kvm.piecesMayCome(); }); // (made after `held`)
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        qint64 mostHeld = 0;
        connect(stream.get(), &KvmdStream::pictureCame, this, [&](const QByteArray& /*came*/) {
            mostHeld = std::max(mostHeld, stream->held());
            QThread::msleep(10); // (slow over each picture)
            mostHeld = std::max(mostHeld, stream->held());
        });
        QVERIFY(turnUntil([&heard] { return heard.pictures.size() >= 100 || !heard.ended.isEmpty(); }, 60'000));
        const qsizetype pictures = heard.pictures.size();
        stream->close();
        kvm.stop();
        // How often the stream was asked for, and whether each asking came on a line that asked something before it.
        QList<bool> kept;
        QSet<int> linesSoFar;
        for (const Asked& one : kvm.asked()) {
            if (one.path.startsWith(place())) {
                kept.append(linesSoFar.contains(one.line));
            }
            linesSoFar.insert(one.line);
        }
        QStringList keptSaid;
        for (const bool one : std::as_const(kept)) {
            keptSaid.append(one ? u"yes"_s : u"no"_s);
        }
        const QString said =
            u"held: %1 times (its reply's bound at the first %2, the KVM had sent %3 pictures by its end); held by the "
            u"stream: %4; %5 pictures; asked for %6 times, on a kept line: %7; ended: %8 %9"_s.arg(
                QString::number(held.heldTimes), QString::number(held.boundThen), QString::number(sentByTheEnd),
                QString::number(mostHeld), QString::number(pictures), QString::number(kept.size()),
                keptSaid.join(u", "_s), heard.code(), heard.message());
        const qint64 lookedWith = amidst.has_value() ? amidst->waitingThen : qint64{-1};
        const QString look = quietFirst ? u"; the silence look called with %1 waiting"_s.arg(lookedWith) : QString();
        qInfo().noquote() << said + look;
        QVERIFY2(held.heldTimes == holds, qPrintable(said));
        // (Where the row says so, the silence look was what found it: called while more waited than the stream reads on
        // with, mostUnreadBytes and a block of Qt's (kvmd_stream.cpp, take), before readyRead had said it. Else the row
        // shows nothing of that look.)
        QVERIFY2(!quietFirst || lookedWith > KvmdStream::mostUnreadBytes + qint64{128} * 1024,
                 qPrintable(u"the look found nothing: "_s + said + look));
        QVERIFY2(kept.size() == askings, qPrintable(u"not asked for as often as the row says: "_s + said));
        // (The first asking came on a line kept from the look: on a new one nothing comes in the hold, and the row
        // would show nothing. One asked anew may come on a line that asked nothing before, one Qt made beside the
        // look's and keeps as it keeps them, and took in as much there: seen under the sanitizer on a test VM.
        // Held on a line made for it, the row that gives up would read on, and fail.)
        QVERIFY2(!encrypted || kept.value(0), qPrintable(u"not asked on a line kept from the look: "_s + said));
        if (heldAt == QEvent::ChildAdded) {
            // (The hold came where the row says, before any bound was said, and Qt's thread asked meanwhile, and took
            // in more than may wait to be read: five pictures. Else it shows nothing.)
            QVERIFY2(held.boundThen == 0, qPrintable(said));
            QVERIFY2(sentByTheEnd > 5, qPrintable(u"Qt did not ask within the hold: "_s + said));
        } else {
            // (The hold came after the bound, and the KVM sent meanwhile far more than the stream may hold.)
            QVERIFY2(held.boundThen > 0 && sentByTheEnd * each > statedHeldBytes, qPrintable(said));
        }
        if (givenUp) {
            QVERIFY2(!heard.ended.isEmpty(), qPrintable(u"read on: "_s + said));
            QCOMPARE(heard.code(), u"dropped"_s);
            QCOMPARE(heard.message(),
                     u"More of the stream came in than this program holds, twice, while it was held up asking"_s);
            return;
        }
        QVERIFY2(heard.ended.isEmpty() && pictures >= 100, qPrintable(said));
        QVERIFY2(mostHeld > 0 && mostHeld <= KvmdStream::mostUnreadBytes + each, qPrintable(said));
    }

    void aStreamComesAsFastOverPlainHttpAsOverTlsWhileTheInterfaceIsBusy_data()
    {
        QTest::addColumn<bool>("encrypted");
        QTest::addColumn<int>("busyMs");
        QTest::newRow("over plain HTTP") << false << 10;
        QTest::newRow("over TLS") << true << 10;
        // (The turn for which the piece is as large as it is: at 256 KB a piece moves some 5 MB a second at 50 ms
        // turns, about 16 pictures, where 512 KB moved all 30, 472 KB a turn, over plain HTTP and over TLS alike: the
        // build box, 2026-11-28. Room for turns up to some 65 ms on a loaded VM. Outside review of 0.2.1.)
        QTest::newRow("over plain HTTP, busy 50 ms a turn") << false << 50;
    }

    void aStreamComesAsFastOverPlainHttpAsOverTlsWhileTheInterfaceIsBusy()
    {
        // A KVM of 1080p on its JPEG stream sends some thirty pictures a second of up to 300 KB, the newest each time
        // the line has taken the one before (ustreamer drops the rest for a slow viewer), while the interface thread is
        // busy elsewhere: 10 ms, or 50, at every turn of its loop. The stream comes to that thread a piece a turn: over
        // TLS Qt's line hands up to the reply's read buffer, and over plain HTTP the program's own line its own piece
        // (DeviceAsker::endlessPieceBytes). At the line's usual 64 KB that held the stream to 19 a second, and the KVM
        // dropped the rest; over TLS, and over plain HTTP on Qt's line (0.2.0), all 30 came (2026-11-28, the build
        // box). Five in six are to come here, either way: as much a turn as makes that, at as many turns as this thread
        // is to have. (Of a PC with twice the work for its processors it had 13 of the 20 a second, and 23 pictures
        // came with all of a piece at each turn.) (The count is of six seconds, after one to settle; the numbers are
        // said, a failure or not.)
        QFETCH(bool, encrypted);
        QFETCH(int, busyMs);
        const QByteArray picture = jpeg(1920, 1080, qsizetype{300} * 1024);
        const qint64 each = part(picture).size();
        constexpr int everyMs = 33;
        constexpr int settleMs = 1000;
        constexpr int countMs = 6000;
        Flood kvm(part(picture), 30 * 14, false, false, everyMs,
                  encrypted ? std::optional<core::testing::Tls>(tls("first")) : std::nullopt);
        KvmdDevice::Where where;
        where.address = QUrl(kvm.address());
        if (encrypted) {
            where.knownByCertificate = true;
            where.certificate = sha256Of("first");
        }
        KvmdDevice device(where, u"secret"_s, roomy());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        QSignalSpy ended(stream.get(), &KvmdStream::ended);
        qsizetype pictures = 0;
        bool allTheSame = true;
        connect(stream.get(), &KvmdStream::pictureCame, this, [&](const QByteArray& came) {
            ++pictures;
            allTheSame = allTheSame && came.size() == picture.size();
        });
        QVERIFY(turnUntil([&] { return pictures > 0 || !ended.isEmpty(); }, 30'000));
        QVERIFY2(ended.isEmpty(), qPrintable(ended.value(0).value(0).toString()));
        QEventLoop turning;
        QElapsedTimer clock;
        int turns = 0;
        qsizetype picturesThen = -1;
        int turnsThen = 0;
        int droppedThen = 0;
        qint64 then = 0;
        qsizetype picturesCounted = 0;
        int turnsCounted = 0;
        int droppedCounted = 0;
        qint64 counted = 0;
        QTimer busy;
        busy.setInterval(0);
        connect(&busy, &QTimer::timeout, this, [&] {
            ++turns;
            QElapsedTimer held;
            held.start();
            while (held.elapsed() < busyMs) {
            }
            const qint64 now = clock.elapsed();
            if (picturesThen < 0 && now >= settleMs) {
                picturesThen = pictures;
                turnsThen = turns;
                droppedThen = kvm.dropped();
                then = now;
            } else if (picturesThen >= 0 && now >= settleMs + countMs) {
                picturesCounted = pictures - picturesThen;
                turnsCounted = turns - turnsThen;
                droppedCounted = kvm.dropped() - droppedThen;
                counted = now - then;
                turning.quit();
            }
        });
        clock.start();
        busy.start();
        turning.exec();
        busy.stop();
        const double aSecond = static_cast<double>(picturesCounted) * 1000.0 / static_cast<double>(counted);
        const double turnsASecond = static_cast<double>(turnsCounted) * 1000.0 / static_cast<double>(counted);
        const double kbATurn = static_cast<double>(picturesCounted * each) / 1024.0 / std::max(1, turnsCounted);
        const QString said =
            u"%1 pictures a second (%2 in %3 ms), %4 turns a second, %5 KB a turn; the KVM dropped %6"_s.arg(
                QString::number(aSecond, 'f', 1), QString::number(picturesCounted), QString::number(counted),
                QString::number(turnsASecond, 'f', 1), QString::number(kbATurn, 'f', 1),
                QString::number(droppedCounted));
        qInfo().noquote() << said;
        QVERIFY2(ended.isEmpty(), qPrintable(ended.value(0).value(0).toString()));
        QVERIFY(allTheSame);
        const double neededATurn = 25.0 * static_cast<double>(each) / 1024.0 * busyMs / 1000.0;
        QVERIFY2(counted > 0 && turnsCounted > 0 && kbATurn >= neededATurn, qPrintable(said));
    }

    void picturesByTheThousandAreNotHandedOn()
    {
        // Each picture is handed to somebody on the program's own thread. A KVM has reason to
        // send some dozens a second; one that sends them a byte long, by the thousand, is ended.
        // The stream's clock is the case's (Pace::clockBy): its seconds are the case's to say, so that a slow PC does
        // not spread the pictures over more of them. (It was the PC's own: where reading the burst took a loaded PC
        // more than a second, more than a second's worth and another came through. Outside review of 0.2.1.)
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming());
        KvmdDevice::Pace pace = quick();
        const auto clockMs = std::make_shared<std::atomic<qint64>>(0);
        pace.clockBy = [clockMs] { return clockMs->load(); };
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_VERIFY(kvm.stand->isStreaming());
        // As many as a quick KVM sends in a second are taken, a second's worth in one breath.
        QByteArray many;
        for (int count = 0; count < 120; ++count) {
            many += part("x"_ba);
        }
        QVERIFY(kvm.stand->sendMore(many));
        QTRY_COMPARE(heard.pictures.size(), 120);
        QVERIFY(heard.ended.isEmpty());
        // In the next second, by the many: a second's worth of them, and the next ends it.
        *clockMs = 1000;
        for (int count = 0; count < 5000 - 120; ++count) {
            many += part("x"_ba);
        }
        QVERIFY(kvm.stand->sendMore(many));
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"bad_response"_s);
        QCOMPARE(heard.message(), u"The device sends more pictures than a KVM has reason to"_s);
        QCOMPARE(heard.pictures.size(), qsizetype{120 + 1000}); // (kvmd_stream.cpp's mostPicturesASecond)
        QTRY_VERIFY(!kvm.stand->isStreaming());
    }

    void aCookieTheStreamHandsOutIsNotCarriedBack()
    {
        // ustreamer hands every caller a cookie with its stream. Qt's store of cookies is neither
        // written nor read: what the next question carries is the session, and nothing else.
        MadeUpKvm kvm;
        Answered answer = streaming(part(jpeg(1920, 1080)));
        answer.more = {"Set-Cookie: stream_client=abc/123; path=/; max-age=30"_ba,
                       "Set-Cookie: auth_token=another; path=/"_ba};
        kvm.instead.insert(place(), answer);
        KvmdDevice device(kvm.where(), u"secret"_s, quick());
        for (int time = 0; time < 2; ++time) {
            const std::unique_ptr<KvmdStream> stream = device.watch();
            const Heard heard(stream.get());
            QTRY_COMPARE(heard.pictures.size(), 1);
            QCOMPARE(kvm.last(place())->headers.value("cookie"), "auth_token=pass1"_ba);
        }
        QCOMPARE(kvm.asked(place()), 2);
    }

    void whileAStreamIsOpenTheVideoIsKeptAwake()
    {
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming(part(jpeg(1920, 1080))));
        KvmdDevice::Pace pace = quick();
        pace.restAfterMs = 600;
        // The stream's quiet is the case's, and never over (Pace::streamQuietBy): the stream is open for as long as the
        // case takes. (With quick()'s three seconds from its one picture, a PC that held this thread some 0.9 s past
        // the waits below had the stream end by its quiet, and the case red by load alone: outside review of 0.2.1.)
        pace.streamQuietBy = [](const std::function<void()>& /*over*/) {};
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QVERIFY(!device.isKeptAwake());
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.pictures.size(), 1);
        // Somebody watches: the line that tells kvmd so is there, with the session.
        QTRY_VERIFY(kvm.stand->live.isConnected());
        QCOMPARE(kvm.stand->live.headers.value("cookie"), "auth_token=pass1"_ba);
        // And stays, for longer than a KVM is kept awake after a single picture.
        QTest::qWait(3 * pace.restAfterMs);
        QVERIFY(device.isKeptAwake());
        QVERIFY(kvm.stand->live.isConnected());
        QCOMPARE(kvm.stand->live.lines, 1);
        // Should it fall, it is asked for anew: kvmd would end the stream a little later.
        kvm.stand->live.fallOver();
        QTRY_COMPARE(kvm.stand->live.lines, 2);
        QVERIFY(heard.ended.isEmpty());
        // The stream closed, the KVM is let rest again.
        stream->close();
        QTRY_VERIFY(!device.isKeptAwake());
        QTRY_VERIFY(!kvm.stand->live.isConnected());
        QTest::qWait(400);
        QCOMPARE(kvm.stand->live.lines, 2);
    }

    void aSecondStreamOfOneKvmWhileOneIsOpenIsRefusedAtOnce()
    {
        // Qt keeps six lines to a place, and a stream holds one for as long as it is open. Six
        // streams of one KVM held them all: the driver's look then never left this PC and was
        // told as "unreachable", with six pictures playing, and a button waited out its limits
        // behind them and was told as "no answer, it may have been done". So one stream to a KVM
        // at a time. (This was "two streams of one KVM have a line each", and looked for the
        // second one's pictures.)
        MadeUpKvm kvm;
        const QByteArray picture = jpeg(1920, 1080, 2000);
        kvm.instead.insert(place(), streaming(part(picture)));
        KvmdDevice::Pace pace = quick();
        pace.restAfterMs = 600;
        // The streams' quiet is the case's, and never over (Pace::streamQuietBy): the first is open for as long as the
        // case takes. (With quick()'s three seconds from its one picture, against some 1.4 s of waits below before the
        // next, a PC that held this thread for the rest had it end by its quiet: outside review of 0.2.1.)
        pace.streamQuietBy = [](const std::function<void()>& /*over*/) {};
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const std::unique_ptr<KvmdStream> first = device.watch();
        const Heard one(first.get());
        // Also while the first is only being opened: nothing has been asked for it yet.
        const std::unique_ptr<KvmdStream> early = device.watch();
        const Heard hasty(early.get());
        QTRY_COMPARE(one.pictures.size(), 1);
        const qsizetype asked = kvm.stand->asked.size();
        const int lines = kvm.stand->lines;
        std::unique_ptr<KvmdStream> second = device.watch();
        const Heard other(second.get());
        // Refused a turn of the loop later, as everything is said: never from inside the asking.
        QVERIFY(other.ended.isEmpty());
        QTRY_COMPARE(other.ended.size(), 1);
        QCOMPARE(other.code(), u"busy"_s);
        QCOMPARE(other.message(), u"A stream of this device's pictures is open already. One is open at a time."_s);
        QVERIFY(second->isOver());
        QCOMPARE(hasty.ended.size(), 1);
        QCOMPARE(hasty.code(), u"busy"_s);
        // With nothing asked of the KVM for it, and on no line of its own.
        QTest::qWait(200);
        QCOMPARE(kvm.stand->asked.size(), asked);
        QCOMPARE(kvm.stand->lines, lines);
        QCOMPARE(kvm.asked(place()), 1);
        QCOMPARE(kvm.signIns, 1);
        QVERIFY(other.pictures.isEmpty() && hasty.pictures.isEmpty());
        // The ones that were refused take nothing from the first, also when they are let go of:
        // its pictures come on, and the KVM's video is kept awake for it.
        second.reset();
        early->close();
        QTest::qWait(2 * pace.restAfterMs);
        QVERIFY(kvm.stand->sendMore(part(picture)));
        QTRY_COMPARE(one.pictures.size(), 2);
        QVERIFY(one.ended.isEmpty());
        QVERIFY(device.isKeptAwake());
        QCOMPARE(kvm.stand->live.lines, 1);
        // Once the first is closed, the next that is asked for is opened.
        first->close();
        const std::unique_ptr<KvmdStream> third = device.watch();
        const Heard next(third.get());
        QTRY_COMPARE(next.pictures.size(), 1);
        QVERIFY(next.ended.isEmpty());
        QCOMPARE(kvm.asked(place()), 2);
        QCOMPARE(kvm.signIns, 1);
    }

    void aStreamThatIsRefusedOutlastsItsDeviceAndSaysSoAllTheSame()
    {
        // The device goes in the turn in which a second stream was asked of it: what was refused
        // knows of no device, and touches nothing of it.
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming(part(jpeg(1920, 1080))));
        auto device = std::make_unique<KvmdDevice>(kvm.where(), u"secret"_s, quick());
        const std::unique_ptr<KvmdStream> first = device->watch();
        const std::unique_ptr<KvmdStream> second = device->watch();
        const Heard one(first.get());
        const Heard other(second.get());
        device.reset();
        QTRY_VERIFY(one.ended.size() == 1 && other.ended.size() == 1);
        QCOMPARE(one.code(), u"closed"_s);
        QCOMPARE(other.code(), u"busy"_s);
        QTest::qWait(200);
        QVERIFY(kvm.stand->asked.isEmpty());
        second->close();
    }

    void whenAStreamHasEndedTheVideoIsKeptAwakeAMomentLonger_data()
    {
        QTest::addColumn<bool>("byTheKvm");
        QTest::newRow("closed by whoever watched") << false;
        QTest::newRow("ended by the KVM") << true;
    }

    void whenAStreamHasEndedTheVideoIsKeptAwakeAMomentLonger()
    {
        // Whoever watched and is told to ask again does so, in a moment: a KVM's video is not let
        // rest at once when its stream has ended. The moment it was last wanted was noted where a
        // stream was asked for and nowhere after: when one that had been open for longer than the
        // rest ended, the line that keeps the video awake was let go at the timer's next look.
        // The device's clock is the case's (Pace::clockBy): it stands still but where the case moves it on, so that the
        // looks of its timer, which turn every sixth of the rest at the PC's pace, find what the case says the time is.
        // (It was half the rest waited out on the PC's own clock after the end, with the video to be awake still: a
        // loaded PC that held this thread longer had it let rest, and the case red. Outside review of 0.2.1.)
        QFETCH(bool, byTheKvm);
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming(part(jpeg(1920, 1080))));
        KvmdDevice::Pace pace = quick();
        pace.restAfterMs = 900;
        const auto clockMs = std::make_shared<std::atomic<qint64>>(0);
        pace.clockBy = [clockMs] { return clockMs->load(); };
        // A few looks of the device's timer at the PC's pace, at least: this thread's loop turned for longer than three
        // of them (a wait for something to have happened, and no verdict: a slower PC only takes longer).
        const auto looksGoBy = [&pace] { QTest::qWait(pace.restAfterMs * 2 / 3); };
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QTRY_COMPARE(heard.pictures.size(), 1);
        QTRY_VERIFY(kvm.stand->live.isConnected());
        // Open for longer than the rest.
        *clockMs = qint64{2} * pace.restAfterMs;
        looksGoBy();
        QVERIFY(device.isKeptAwake());
        if (byTheKvm) {
            kvm.stand->endStream();
            QTRY_COMPARE(heard.ended.size(), 1);
        } else {
            stream->close();
        }
        // Ended at that time, and some looks later, at the same time: awake still, however long those took on the PC's
        // own clock (twice that, past the rest itself on it: the device goes by its own clock).
        looksGoBy();
        QVERIFY(device.isKeptAwake());
        looksGoBy();
        QVERIFY(device.isKeptAwake());
        QVERIFY(kvm.stand->live.isConnected());
        // And it is let rest once nobody has wanted its picture for that long.
        *clockMs = qint64{3} * pace.restAfterMs + 1;
        QVERIFY2(QTest::qWaitFor([&device] { return !device.isKeptAwake(); }, 60'000), // (against a hang alone)
                 "it hung: the KVM was kept awake for a minute past its rest");
        QTRY_VERIFY(!kvm.stand->live.isConnected());
        QCOMPARE(kvm.stand->live.lines, 1);
    }

    void bytesThatMakeNoPictureEndItToo()
    {
        // A KVM that says a picture of thirty-two megabytes follows, and sends a byte of it now
        // and then, never ends and never gives a picture: it holds a line, and whoever watches
        // keeps the last picture up as if it were live. Such bytes are no silence, and it is
        // not the limit on silence that ends this: a picture has a time of its own to come
        // whole in, from its first byte, and that one does.
        // (This test was "... are silence too", and had the stream ended by the limit on
        // silence, which then stood for both: a picture that took longer than that to come
        // never arrived, however fast its bytes came. The next test has that one.)
        // How long the stream's quiet is, and the time a picture has, is the case's to say (Pace::streamQuietBy,
        // streamPictureBy, in the place of their timers): each byte counts the quiet anew, and every quiet counted
        // before it is then over; the picture's time is counted once, as its first byte comes, and when the case says
        // it is over, the stream ends by it. (It was a byte every 50 ms on the PC's own clock against a quiet of 400
        // ms, and the stream's end between 0.95 and 2.4 s: load stretches both. Outside review of 0.2.1.)
        MadeUpKvm kvm;
        const QByteArray stated =
            "Content-Type: image/jpeg\r\nContent-Length: " + QByteArray::number(core::kvmd::largestPictureBytes) +
            "\r\n\r\n";
        kvm.instead.insert(place(), streaming(stated));
        KvmdDevice::Pace pace = quick();
        pace.streamQuietMs = 60'000;   // (never, here: the case's calls end each quiet)
        pace.streamPictureMs = 60'000; // (nor a picture's own time)
        QList<std::function<void()>> quiets;
        pace.streamQuietBy = [&quiets](std::function<void()> over) { quiets.append(std::move(over)); };
        QList<std::function<void()>> picturesBegun;
        pace.streamPictureBy = [&picturesBegun](std::function<void()> over) { picturesBegun.append(std::move(over)); };
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        // (A copy is called: what it does may count another, and the list grows meanwhile.)
        const auto overIs = [](const QList<std::function<void()>>& all, qsizetype index) {
            const std::function<void()> over = all.at(index);
            over();
        };
        // Thirty bytes, each once the quiet before it is over: no silence, for as long as the case likes, and the time
        // of the picture they are of counted no more than once (`begun` times in all by then). Then that time is over,
        // and the stream ends by it. In words where not so.
        const auto trickled = [&](const Heard& heard, qsizetype begun) -> QString {
            for (int byte = 1; byte <= 30; ++byte) {
                const qsizetype before = quiets.size();
                kvm.stand->sendMore("x"_ba);
                if (!turnUntil([&quiets, before] { return quiets.size() > before; }, 60'000)) {
                    return u"byte %1 did not count the quiet anew: hung"_s.arg(byte);
                }
                for (qsizetype index = 0; index < quiets.size() - 1; ++index) {
                    overIs(quiets, index);
                }
                if (!heard.ended.isEmpty()) {
                    return heard.code() + u" after byte "_s + QString::number(byte);
                }
            }
            if (picturesBegun.size() != begun) {
                return u"a picture's time was counted %1 times, not once from its first byte"_s.arg(
                    picturesBegun.size());
            }
            overIs(picturesBegun, picturesBegun.size() - 1);
            if (!turnUntil([&heard] { return !heard.ended.isEmpty(); }, 60'000)) {
                return u"the picture's time was over, and the stream went on: hung"_s;
            }
            return {};
        };
        {
            const std::unique_ptr<KvmdStream> stream = device.watch();
            const Heard heard(stream.get());
            QVERIFY(turnUntil([&kvm] { return kvm.stand->isStreaming(); }, 60'000));
            // (The picture's beginning came with the stream's: its time is counted from there.)
            QVERIFY2(turnUntil([&picturesBegun] { return !picturesBegun.isEmpty(); }, 60'000),
                     "the picture's time was never counted: hung");
            const QString went = trickled(heard, 1);
            QVERIFY2(went.isEmpty(), qPrintable(went));
            QCOMPARE(heard.ended.size(), 1);
            QCOMPARE(heard.code(), u"timeout"_s);
            QCOMPARE(heard.message(), u"Device did not respond in time"_s);
            QVERIFY(heard.pictures.isEmpty());
            // The line is given up, and nothing is held for a picture that never came.
            QTRY_VERIFY(!kvm.stand->isStreaming());
            QCOMPARE(stream->held(), qint64{0});
        }
        // The same after pictures: the next has its own time, from its first byte.
        const QByteArray picture = jpeg(1920, 1080, 2000);
        kvm.instead.insert(place(), streaming(part(picture)));
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        // (How many pictures' times had been counted as each picture came whole: the next is counted after that.)
        qsizetype begunAtTheLast = 0;
        connect(stream.get(), &KvmdStream::pictureCame, this,
                [&picturesBegun, &begunAtTheLast] { begunAtTheLast = picturesBegun.size(); });
        QVERIFY(turnUntil([&heard] { return heard.pictures.size() == 1; }, 60'000));
        // The second in two halves: its time counted from its first byte; then whole, and the next begun.
        const QByteArray second = part(picture);
        const qsizetype begunAtTheFirst = begunAtTheLast; // (the second's may be counted as the first ends)
        QVERIFY(kvm.stand->sendMore(second.first(second.size() / 2)));
        QVERIFY2(
            turnUntil([&picturesBegun, begunAtTheFirst] { return picturesBegun.size() > begunAtTheFirst; }, 60'000),
            "the second picture's time was never counted: hung");
        QVERIFY(kvm.stand->sendMore(second.sliced(second.size() / 2) + stated));
        QVERIFY(turnUntil([&heard] { return heard.pictures.size() == 2; }, 60'000));
        const qsizetype begunBefore = begunAtTheLast;
        QVERIFY2(turnUntil([&picturesBegun, begunBefore] { return picturesBegun.size() > begunBefore; }, 60'000),
                 "the next picture's time was never counted: hung");
        // The second's time is over now: it is whole, and that ends nothing.
        overIs(picturesBegun, begunBefore - 1);
        QVERIFY2(heard.ended.isEmpty(),
                 qPrintable(heard.code() + u" as the time of a picture whole before was over"_s));
        const QString went = trickled(heard, begunBefore + 1);
        QVERIFY2(went.isEmpty(), qPrintable(went));
        QCOMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"timeout"_s);
        QCOMPARE(heard.pictures.size(), 2);
        // The KVM answered all the while: it does not count as away for it.
        QCOMPARE(lookedAt(device).state, u"online"_s);
    }

    void onItsOwnTimerAPictureThatNeverComesWholeEndsIt()
    {
        // The case above on the stream's own timer of a picture's time (Pace::streamPictureMs, and no
        // streamPictureBy), which is what the program runs: a KVM that says a picture of thirty-two megabytes follows,
        // and sends a byte of it every 50 ms for as long as it takes. The stream ends by that time ("timeout"), with no
        // picture, and no sooner than the time after the picture's first byte came, on the PC's clock: a lower bound
        // alone, which load cannot break. How much later it ends, the case does not say, but for a minute against a
        // hang alone; its quiet, ten minutes, ends nothing here. The answer begins with nothing of the stream, and its
        // first byte comes a while later, so that a time counted from the question or from the answer is over too
        // soon. (Outside review of 0.2.1: with every case of a picture's time on the seam, a timer that was never
        // started passed, and a KVM that dripped held the stream for ever.) The sign-in before it has a minute to be
        // let in, answered and whole, and the stream's question a minute to be let in, as the KVM answers at once:
        // with the 1.5 s of quick() then, a PC that held this thread that long between the question and Qt's word that
        // it went had it told as "unreachable" before a byte of a picture came (outside review of 0.2.1).
        MadeUpKvm kvm;
        Answered head(200, {}, kind()); // (what comes before the body, and nothing of the stream yet)
        head.streams = true;
        kvm.instead.insert(place(), head);
        const QByteArray stated =
            "Content-Type: image/jpeg\r\nContent-Length: " + QByteArray::number(core::kvmd::largestPictureBytes) +
            "\r\n\r\n";
        KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 60'000;
        pace.quietMs = 60'000;
        pace.transferMs = 60'000;
        pace.streamPictureMs = 1000;
        pace.streamQuietMs = 600'000;
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        QElapsedTimer clock;
        clock.start();
        qint64 endedAt = -1;
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        connect(stream.get(), &KvmdStream::ended, this, [&clock, &endedAt] { endedAt = clock.elapsed(); });
        QVERIFY2(turnUntil([&kvm] { return kvm.stand->isStreaming(); }, 60'000), "never answered: hung");
        QTest::qWait(pace.streamPictureMs / 2);
        QVERIFY2(heard.ended.isEmpty(), qPrintable(heard.code() + u" before a byte of a picture came"_s));
        const qint64 firstByteAt = clock.elapsed(); // (it comes after this)
        QVERIFY(kvm.stand->sendMore(boundary() + stated));
        QTimer drip;
        connect(&drip, &QTimer::timeout, this, [&kvm] { kvm.stand->sendMore("x"_ba); });
        drip.start(50);
        QVERIFY2(turnUntil([&heard] { return !heard.ended.isEmpty(); }, 60'000),
                 "a byte came every 50 ms of a picture that never came whole, and the stream went on: hung");
        drip.stop();
        QCOMPARE(heard.code(), u"timeout"_s);
        QCOMPARE(heard.message(), u"Device did not respond in time"_s);
        QVERIFY(heard.pictures.isEmpty());
        // No sooner than its time after its first byte. (A timer of Windows' may come up to a tick of its clock early:
        // a tenth of the time is left for that.)
        const qint64 tookMs = endedAt - firstByteAt;
        const QString said = u"ended %1 ms after the picture's first byte was sent, within the %2 ms a picture has"_s;
        QVERIFY2(tookMs >= qint64{pace.streamPictureMs} * 9 / 10,
                 qPrintable(said.arg(tookMs).arg(pace.streamPictureMs)));
        // The line is given up, and nothing is held for a picture that never came.
        QTRY_VERIFY(!kvm.stand->isStreaming());
        QCOMPARE(stream->held(), qint64{0});
    }

    void aPictureThatTakesLongerToComeThanNothingMayComeForArrivesAllTheSame()
    {
        // A large picture over a slow way: its bytes come all the time, and it takes several
        // times as long to be whole as nothing may come for. That is no silence.
        // How long the stream's quiet is, is the case's to say (Pace::streamQuietBy, in the place of its timer): every
        // quiet the stream counts is noted, and each piece of the picture comes as the quiet before it is over (as
        // the case calls it), so that the picture takes fifteen quiets to be whole, and none of them was without a
        // byte. (It was a quiet of 400 ms and a piece every 100 ms on the PC's own clock: on a loaded test VM the
        // stream was over by its quiet before the first piece came, 2026-11-27. Now a slower PC only takes longer.)
        MadeUpKvm kvm;
        kvm.instead.insert(place(), streaming());
        KvmdDevice::Pace pace = quick();
        pace.streamQuietMs = 60'000;   // (never, here: the case's calls end each quiet)
        pace.streamPictureMs = 60'000; // (nor the picture's own time: as long as the case takes)
        QList<std::function<void()>> quiets;
        pace.streamQuietBy = [&quiets](std::function<void()> over) { quiets.append(std::move(over)); };
        // (A copy is called: what it does may count another quiet, and the list grows meanwhile.)
        const auto overIs = [&quiets](qsizetype index) {
            const std::function<void()> over = quiets.at(index);
            over();
        };
        KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        QVERIFY(turnUntil([&kvm] { return kvm.stand->isStreaming(); }, 60'000));
        const QByteArray picture = jpeg(1920, 1080, 60'000);
        const QByteArray sent = part(picture);
        const qsizetype piece = sent.size() / 15 + 1;
        // The quiet that stands when its first byte comes: counted as it was asked, and anew as it answered.
        QVERIFY2(turnUntil([&quiets] { return quiets.size() >= 2; }, 60'000),
                 "the stream never counted its quiet: hung");
        int pieces = 0;
        for (qsizetype at = 0; at < sent.size(); at += piece) {
            const qsizetype before = quiets.size();
            QVERIFY(kvm.stand->sendMore(sent.mid(at, piece)));
            // What came is read, and the quiet is counted anew from it...
            QVERIFY2(turnUntil([&quiets, before] { return quiets.size() > before; }, 60'000),
                     qPrintable(u"the stream's quiet was not counted anew when piece %1 came: hung"_s.arg(pieces + 1)));
            // ...and every quiet before it is over now, as it would be long before the picture is whole: none of
            // them ends the stream.
            for (qsizetype index = 0; index < quiets.size() - 1; ++index) {
                overIs(index);
            }
            ++pieces;
            QVERIFY2(heard.ended.isEmpty(), qPrintable(heard.code() + u" after piece "_s + QString::number(pieces)));
        }
        QVERIFY(pieces >= 15);
        QVERIFY(turnUntil([&heard] { return heard.pictures.size() == 1; }, 60'000));
        QCOMPARE(heard.picture(0), picture);
        QVERIFY(heard.ended.isEmpty());
        // And the one after it. Then nothing comes at all: the quiet counted last is over, and that is silence, as
        // ever.
        QVERIFY(kvm.stand->sendMore(part(picture)));
        QVERIFY(turnUntil([&heard] { return heard.pictures.size() == 2; }, 60'000));
        QVERIFY(heard.ended.isEmpty());
        overIs(quiets.size() - 1);
        QVERIFY(turnUntil([&heard] { return heard.ended.size() == 1; }, 60'000));
        QCOMPARE(heard.code(), u"timeout"_s);
        QCOMPARE(heard.message(), u"Device did not respond in time"_s);
    }

    void aKvmWhoseVideoRestsIsWokenAndWhoeverAskedIsToldToAskAgain_data()
    {
        QTest::addColumn<Answered>("resting");
        // As kvmd says it of a snapshot: 503, in its own shape. Seen at the stream's place of no
        // real KVM: there it is the gateway that answers while the video rests.
        QTest::newRow("kvmd's own word") << refusal(503, u"UnavailableError"_s);
        // As what stands before kvmd says it, on a stock KVM, while the program that makes the
        // stream is not running. (Once the test's second row, with the few words "resting"; then
        // taken for "no such stream", since one maker's KVM answers so always; back here, since
        // a page alone does not tell the two apart and nothing was seen of this video.)
        QTest::newRow("its gateway's page, nothing behind it")
            << Answered(502, "<html><head><title>502 Bad Gateway</title></head></html>"_ba, "text/html"_ba);
        QTest::newRow("its gateway's page, it gave up waiting")
            << Answered(504, "<html><head><title>504 Gateway Time-out</title></head></html>"_ba, "text/html"_ba);
    }

    void aKvmWhoseVideoRestsIsWokenAndWhoeverAskedIsToldToAskAgain()
    {
        QFETCH(Answered, resting);
        MadeUpKvm kvm;
        kvm.first[place()].append(resting);
        const QByteArray picture = jpeg(1920, 1080);
        kvm.instead.insert(place(), streaming(part(picture)));
        // (Its line is neither let rest nor taken for one that ended without a word within the case: the stream asked
        // again finds the line the first woke, kept, and begins none.)
        KvmdDevice::Pace pace = quick();
        pace.restAfterMs = 60'000;
        pace.quietMs = 60'000;
        Woken device(kvm.where(), u"secret"_s, pace);
        const std::unique_ptr<KvmdStream> stream = device.watch();
        const Heard heard(stream.get());
        const std::shared_ptr<bool> kept = keptAtItsEnd(*stream, device);
        QTRY_COMPARE(heard.ended.size(), 1);
        QCOMPARE(heard.code(), u"no_stream"_s);
        QCOMPARE(heard.message(), u"Video stream is idle - waking it up"_s);
        QVERIFY2(*kept, "It said the video is being woken, and kept no line for it.");
        // (Made again where its first try was not let in: askedAgainUntil.)
        const Waited woken = askedAgainUntil([&kvm] { return kvm.stand->live.isConnected(); },
                                             [&device] { return device.isKeptAwake(); }, aLineAskedFor(device));
        QVERIFY2(woken, qPrintable(woken.why()));
        // Asked again, the pictures come: one line for the waking, and none for the stream asked again
        // (made_up_kvm.h's oneLineAWaking: one more for each asking again that may have begun one).
        const std::unique_ptr<KvmdStream> next = device.watch();
        const Heard again(next.get());
        QTRY_COMPARE(again.pictures.size(), 1);
        const QString one = oneLineAWaking(kvm.stand->live.lines, woken.wakings);
        QVERIFY2(one.isEmpty(), qPrintable(one));
    }
};

QTEST_GUILESS_MAIN(TestKvmdStream)
#include "test_kvmd_stream.moc"
