#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QPointer>
#include <QSet>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslServer>
#include <QSslSocket>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include "live_stand_in.h"

// A server for the tests of the program's own: a hundred lines over a TCP socket that answer what a
// test tells them to, and remember what they were asked (DESIGN.md section 8). On the loopback
// address, at a port Windows chooses. In the clear, or over TLS with a certificate a test names.
namespace qkvm::core::testing {

struct Asked {
    QByteArray method;
    QByteArray path;                       // with what stands behind the question mark
    QHash<QByteArray, QByteArray> headers; // names in small letters
    QByteArray body;
    int line = 0;    // the line it came on: counted from 1, in the order the lines came
    QHostAddress at; // the address of this PC's it came to (StandIn::alsoAt)
};

// Calls `what` once the thread had so many ms of turns, for as long as `context` is there: what the PC stood still for,
// or gave the thread no turn in, counts for a twentieth of a second at the most. So what a case does beside an answer
// that is to come later is done before it, however long the PC stood still between the two.
inline void afterTurns(int ms, QObject* context, std::function<void()> what)
{
    QElapsedTimer since;
    since.start();
    QTimer::singleShot(std::clamp(ms, 0, 25), context, [ms, since, context, what = std::move(what)]() mutable {
        const int had = static_cast<int>(std::min<qint64>(since.elapsed(), 50));
        if (had >= ms) {
            what();
            return;
        }
        afterTurns(ms - had, context, std::move(what));
    });
}

struct Answered {
    // NOLINTNEXTLINE(google-explicit-constructor): a test writes {200, "..."} where an answer is wanted
    Answered(int status = 200, QByteArray body = {}, QByteArray type = "application/json", QList<QByteArray> more = {})
        : status(status), body(std::move(body)), type(std::move(type)), more(std::move(more))
    {}

    int status;
    QByteArray body;
    QByteArray type;
    QList<QByteArray> more; // further header lines, each whole: "Set-Cookie: a=b"
    // The words of its status line, after the status: "X" unless a test says otherwise (a Proxmox says why it refused
    // there, and nowhere else).
    QByteArray reason = "X";
    bool never = false;  // say nothing at all, and keep the line open: a server that does not answer
    bool hangUp = false; // say nothing and close the line: a server that falls over at this question
    // Answer only after this long (by the thread's turns: afterTurns): a server that is waiting for a machine.
    int afterMs = 0;
    // Where a test holds the answer itself: it is written once afterMs have passed and this says false (looked at every
    // 10 ms), never by how long a loaded PC took over what the test waits for meanwhile (the outside re-check of
    // 0.2.1, n4.7c and n4.7e). The test lets go of it by storing false.
    std::shared_ptr<std::atomic<bool>> held;
    // Has the test hold it from now on: what comes back lets go of it (store(false)), and holds it again (store(true)).
    std::shared_ptr<std::atomic<bool>> hold()
    {
        held = std::make_shared<std::atomic<bool>>(true);
        return held;
    }
    int bodyAfterMs = 0; // and the body this much later than what comes before it
    int byteEveryMs = 0; // send the answer a byte at a time, this far apart, and never all of it
    int shortBy = 0;     // say the answer is this many bytes longer than it is, and close the line
    // An answer that does not end: what comes before the body, with no length to it, then the
    // body, and the line is kept. What follows on it is the test's to send (StandIn::sendMore).
    bool streams = false;
    // Say the answer is this many bytes longer than it is, and keep the line: a server that is
    // still sending. (As an answer that is too large looks to whoever cuts it off. A server that
    // hangs up under such an answer is another matter: Qt then fails, with that answer, every
    // question to the server that still waits for a line of its own, as if the server had hung up
    // on each. Seen.)
    int moreToCome = 0;
    // Told once, when the answer has been written whole, or, where its line has gone before that, when it would have
    // been written (as a real KVM works on): until then the server is at work on the question (a made-up KVM's books of
    // how many are with it at once). By the writing itself where there is one, not by a clock's guess of when that will
    // be: a timer may fire well before its time (one asked for 30 ms, at 15).
    std::function<void()> whenOver;
    // Whether the line it is written on is kept for the caller's next question, whatever the server keeps of lines
    // otherwise (StandIn::keepsLines; a server that closes silently closes it all the same); nothing: as the server
    // keeps them.
    std::optional<bool> keepsItsLine;
    // Where its line is not kept: closed this long after the answer is written, not at once, and nothing that comes on
    // it meanwhile is answered (a real engine's 401, step 6: "Connection: close", its close some 9 ms behind).
    int closesAfterMs = 0;
};

// A mark of the machine at a tile, in the shape a qKVM server 0.4.0 makes one (Machine::target): what an action of a
// case is sent with, where it goes to such a server.
inline constexpr const char* aTarget = "0123456789abcdef0123456789abcdef";

// A picture of a machine's screen, as far as a stand-in's has to be one: it begins as a JPEG
// does, which is what the program takes for a picture (with the kind "image/jpeg" said of it).
inline QByteArray aPicture()
{
    return QByteArray::fromHex("ffd8ffe0") + "a picture";
}

// Turns this thread's loop until `done` says so, `ms` at the most, as QTest::qWaitFor does, but waiting in the loop for
// what comes next, where qWaitFor sleeps up to 10 ms between its turns (15.6 ms at Windows' usual timer) whatever came
// meanwhile. A stand-in on this thread and the program it answers take a turn for each step of a question and its
// answer: some 54 ms a question over TLS so, where most of a case's time went (test_redfish_console, 2026-11-27).
// Woken every 25 ms all the same, for what another thread changes without a word to this one's loop: by a coarse timer
// of Windows' own, at its usual 15.6 ms ticks. (It was a precise one of 5 ms, which Qt makes a multimedia timer of a
// millisecond, and the whole process, the program's threads with it, then ran at timers of a millisecond, which a
// user's program does not: outside review of 0.2.1. Qt does so with every timer under 20 ms.) Whether `done` said
// so. (Nothing here is how long it took: a slower PC only takes longer.)
template <typename Done>
bool turnUntil(const Done& done, int ms)
{
    if (done()) {
        return true;
    }
    const QDeadlineTimer deadline(ms, Qt::PreciseTimer);
    QTimer wake;
    wake.setTimerType(Qt::CoarseTimer);
    wake.start(25);
    while (!done()) {
        if (deadline.hasExpired()) {
            return done();
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    return true;
}

// A place where no server is: a port that is held for as long as this is there, so that Windows
// gives it to nobody else, and that nothing listens on. (A port some server had a moment ago is
// not that: Windows gives it to whoever asks for a port next, another test program's server
// among them.)
class NobodyThere {
public:
    NobodyThere() { m_held.bind(QHostAddress::LocalHost, 0, QAbstractSocket::DontShareAddress); }

    quint16 port() const { return m_held.localPort(); }
    QString address() const { return QStringLiteral("http://127.0.0.1:%1").arg(port()); }

private:
    QTcpSocket m_held;
};

// A certificate and its key, as tools/make_testdata.ps1 makes them for these tests.
struct Tls {
    QString certificateFile;
    QString keyFile;
};

// A server over TLS that takes up a caller's conversation only after a while: a KVM that is slow
// to let a line in (one behind a VPN or a relay, or one that is busy). The caller is connected
// at once, as Windows connects whoever calls a port that somebody listens on, and nothing is
// agreed on how to speak until the while is over: whoever asks over HTTPS has not been let in
// until then, and sends nothing. (Over plain HTTP a caller is let in by Windows itself, the
// moment it calls: there, how soon a line is let in cannot be made slow on this PC's own
// address.)
class LateToLetIn : public QSslServer {
public:
    int afterMs = 0;
    // The next caller alone is let in after this long, then none is (0: no such caller); it goes before afterMs.
    int nextAfterMs = 0;
    // From here on callers wait at the door, for a case that lets them in once it has seen one there and done what it
    // is about (letThemIn), and by no time. Those that come once this is false again are let in as ever, and those
    // that wait by then go on waiting.
    bool holdsThem = false;
    // How many wait there. (One that has given up meanwhile is found gone only once it is let in.)
    qsizetype atTheDoor() const { return m_atTheDoor.size(); }
    void letThemIn()
    {
        for (const qintptr socket : std::exchange(m_atTheDoor, {})) {
            QSslServer::incomingConnection(socket);
        }
    }
    // Every caller that is there: at the door, in the middle of agreeing on how to speak, or on a line that was let in.
    qsizetype callersThere() const
    {
        const QList<QSslSocket*> lines = findChildren<QSslSocket*>(Qt::FindDirectChildrenOnly);
        return atTheDoor() + std::ranges::count_if(lines, [](const QSslSocket* line) {
                   return line->state() != QAbstractSocket::UnconnectedState;
               });
    }

protected:
    void incomingConnection(qintptr socket) override
    {
        if (holdsThem) {
            m_atTheDoor.append(socket);
            return;
        }
        int after = afterMs;
        if (nextAfterMs > 0) {
            after = std::exchange(nextAfterMs, 0);
        }
        if (after <= 0) {
            QSslServer::incomingConnection(socket);
            return;
        }
        // (A caller that has given up meanwhile is found gone when the conversation is taken
        // up, and Qt lets go of it. One that still waits when this server goes stays Windows'
        // until the test program ends.)
        afterTurns(after, this, [this, socket] { QSslServer::incomingConnection(socket); });
    }

private:
    QList<qintptr> m_atTheDoor;
};

// The hook a case installs to be told once an answer has left (StandIn::afterAnswer). What is installed is kept as it
// is, in one place, and each answer is told by that very callable as it stood when the answer was made, not by a copy
// of it: a hook that has state of its own (a counter it holds by value) goes on from one answer to the next, and a
// case that installs another, or takes it away, while an answer is held is not heard by that answer's hook (the third
// re-check of the outside review of 0.2.1, t1.8; the fourth, u1.6).
class AnswerHook {
public:
    AnswerHook& operator=(std::function<void()> hook)
    {
        m_hook = hook ? std::make_shared<std::function<void()>>(std::move(hook)) : nullptr;
        return *this;
    }
    AnswerHook& operator=(std::nullptr_t)
    {
        m_hook.reset();
        return *this;
    }
    explicit operator bool() const { return m_hook != nullptr; }
    // What tells an answer that is made now: the one that stands, and nothing where none does.
    std::function<void()> standing() const
    {
        if (m_hook == nullptr) {
            return {};
        }
        return [hook = m_hook] { (*hook)(); };
    }

private:
    std::shared_ptr<std::function<void()>> m_hook;
};

class StandIn : public QObject {
public:
    // At a port of the test's choosing where one server is to take the place of another; whether
    // Windows gave it that port is asked with isListening().
    explicit StandIn(std::function<Answered(const Asked&)> answer, quint16 port = 0)
        : m_answer(std::move(answer)), m_server(std::make_unique<QTcpServer>())
    {
        listen(port);
    }

    // In the clear, on a server of the test's own making that listens already at 127.0.0.1 (held_in_the_clear.h: one
    // whose callers Windows lets in only once it takes them, holdCallers).
    StandIn(std::function<Answered(const Asked&)> answer, std::unique_ptr<QTcpServer> server)
        : m_answer(std::move(answer)), m_server(std::move(server))
    {
        take(m_server.get());
    }

    StandIn(std::function<Answered(const Asked&)> answer, const Tls& tls, quint16 port = 0)
        : m_answer(std::move(answer)), m_encrypted(true)
    {
        auto server = std::make_unique<LateToLetIn>();
        m_late = server.get();
        QSslConfiguration configuration = QSslConfiguration::defaultConfiguration();
        // The server's own certificate, and after it whichever a server sends along with it.
        configuration.setLocalCertificateChain(QSslCertificate::fromPath(tls.certificateFile, QSsl::Pem));
        QFile key(tls.keyFile);
        if (key.open(QIODevice::ReadOnly)) {
            configuration.setPrivateKey(QSslKey(key.readAll(), QSsl::Rsa, QSsl::Pem));
        }
        server->setSslConfiguration(configuration);
        m_configuration = configuration;
        m_server = std::move(server);
        listen(port);
    }

    // The servers go first, and their callers with them, while what they are noted in is still there.
    ~StandIn() override
    {
        m_more.clear();
        m_server.reset();
    }

    // It answers at another address of this PC's loopback as well (127.0.0.2 and on: Windows has the whole of
    // 127.0.0.0/8 there), at `port` (0: its own), as one KVM that answers at two addresses would, over TLS where it
    // speaks so: what it is asked there is noted with the rest (Asked::at says where it came). Whether it was let
    // listen there.
    bool alsoAt(const QHostAddress& host, quint16 port = 0)
    {
        std::unique_ptr<QTcpServer> more;
        if (m_encrypted) {
            auto secure = std::make_unique<QSslServer>();
            secure->setSslConfiguration(m_configuration);
            more = std::move(secure);
        } else {
            more = std::make_unique<QTcpServer>();
        }
        if (!host.isLoopback() || !more->listen(host, port == 0 ? serverPort() : port)) {
            return false;
        }
        take(more.get());
        m_more.push_back(std::move(more));
        return true;
    }

    static QSslCertificate certificateIn(const QString& file)
    {
        QFile kept(file);
        return kept.open(QIODevice::ReadOnly) ? QSslCertificate(kept.readAll(), QSsl::Pem) : QSslCertificate();
    }

    bool isListening() const { return m_server->isListening(); }
    // Over TLS: from here on a caller is let in only after so long (LateToLetIn, above). Not in
    // the clear, where that cannot be had: there this does nothing, and says so (false).
    bool letInOnlyAfter(int ms)
    {
        if (m_late == nullptr) {
            return false;
        }
        m_late->afterMs = ms;
        return true;
    }
    // Over TLS: the next caller alone is let in only after so long, the ones after it as before. As letInOnlyAfter,
    // it does nothing in the clear, and says so (false).
    bool letTheNextInAfter(int ms)
    {
        if (m_late == nullptr) {
            return false;
        }
        m_late->nextAfterMs = ms;
        return true;
    }
    // Its door, over TLS (LateToLetIn: holdsThem, letThemIn, atTheDoor, callersThere). None in the clear.
    LateToLetIn* door() const { return m_late; }
    // From here on its callers are not taken until it is told so again (`held` false): on a server held in the clear
    // (held_in_the_clear.h) a caller then waits to be let in, as for a KVM that is slow to let a line in; on any other,
    // Windows lets it in all the same, and it waits for its first answer.
    void holdCallers(bool held)
    {
        if (held) {
            m_server->pauseAccepting();
        } else {
            m_server->resumeAccepting();
        }
    }
    // From here on nobody new is let in, as when its address has become another's: whoever is on
    // a line already is answered on it as before. (Its port is asked for before this.)
    void takeNoMore() { m_server->close(); }
    // ...and at the addresses it answers at besides (alsoAt) as well: whatever calls any of them is refused.
    void takeNoMoreAnywhere()
    {
        takeNoMore();
        for (const std::unique_ptr<QTcpServer>& more : m_more) {
            more->close();
        }
    }
    // Ends every line it holds, at once, as a server that goes away does: whoever asks next makes a new one.
    void endLines()
    {
        for (QTcpSocket* line : m_lineNumbers.keys()) {
            line->abort();
        }
        for (const QPointer<QTcpSocket>& line : QList(m_handedOn)) {
            if (line != nullptr) {
                line->abort();
            }
        }
    }
    quint16 serverPort() const { return m_server->serverPort(); }
    QString address() const
    {
        return QStringLiteral("%1://127.0.0.1:%2")
            .arg(m_encrypted ? QStringLiteral("https") : QStringLiteral("http"))
            .arg(serverPort());
    }

    // The live lines of this server: whoever asks this address to be made one (a WebSocket) is
    // handed to it, as a QKVM has its calls and its live lines at one address. What was asked for
    // and said on such a line is noted there, and not among the calls.
    LiveStandIn live{LiveStandIn::Handed::Over};

    // Everything that was asked, in the order it came.
    QList<Asked> asked;
    // Where it is set, what this server says of itself (`/healthz`), answered here and noted in healthAsked, not among
    // `asked`: for a case of something else that has to go to a qKVM server that says what it is. The program asks it
    // right before it sends anything that acts on a machine, which goes only to a server 0.4.0 or later (ServerClient,
    // olderServer): aQkvm040 says a qKVM 0.4.0. Empty: it is answered by the case's own answers, as anything else.
    QByteArray saysItIs;
    QList<Asked> healthAsked;
    // Over plain HTTP the program asks what answers there first of all on every line it makes to a qKVM server, and
    // keeps what follows to that line (its proof: ServerLines): `/healthz`, without the X-QKVM that each call of the
    // program's carries, the one that asks what the server is among them. It is answered here as a qKVM 0.4.0 answers
    // it (or as saysItIs has it), the line kept for what follows, whatever this server does with its lines otherwise,
    // and noted here and nowhere else: a case of something else counts its calls and not their lines' proofs.
    QList<Asked> proofs;
    // ...but where a case plays what answers there itself (another program at the server's address, a server that says
    // another version or ends that line): then it is answered by the case's own answers, and noted among `asked`.
    bool provesByItsAnswers = false;
    // Called after a complete request is recorded, before its answer is queued. Certificate
    // replacement tests can switch listeners at the last probe without racing a wall clock.
    std::function<void()> beforeAnswer;
    // Where it is set, as beforeAnswer may, each answer from then on is held until it says false (Answered::held).
    std::shared_ptr<std::atomic<bool>> holds;
    // The lines that are there now: let in, and closed by neither side yet. (Not those handed on as live lines.)
    qsizetype linesThere() const { return m_lineNumbers.size(); }
    // How many of those handed on are there now.
    qsizetype handedOnThere() const
    {
        return std::ranges::count_if(m_handedOn, [](const QPointer<QTcpSocket>& line) {
            return line != nullptr && line->state() == QAbstractSocket::ConnectedState;
        });
    }
    // Called right after an answer has been written whole and handed to Windows (flushed, and none of it left in this
    // program's sockets: afterTheAnswerLeft), before its line is closed where it is. That is all it says: Windows may
    // still hold some of it on its way to the caller, so that the caller has it is not known (the fifth re-check of the
    // outside review of 0.2.1, n1.8); a case that holds this thread, which is the program's too, as an interface busy
    // elsewhere (test_kvmd_keys), waits for what it needs to have been heard on its side. It is not called where the
    // write failed (a refused write is counted in writesFailed, which a case may look at).
    AnswerHook afterAnswer;
    // Calls `then` once nothing of an answer that was written waits any more in `line` to leave (the second re-check of
    // the outside review of 0.2.1, n1.8: afterAnswer was called after one flush, and a socket takes what Windows takes
    // of a large answer, and a TLS socket holds what it encrypted: the hold a case starts there began before the caller
    // had the last of it). At once where all of it has left, as before; else as it leaves, looked at every 5 ms for as
    // long as the line is there. An empty queue is told apart from a thrown away one (the sixth re-check of the outside
    // review of 0.2.1, n1.8: a line that is aborted, or fails, drops what it holds, and its queue is empty then): what
    // waited is counted as the socket says it was written (bytesWritten, of a plain one; encryptedBytesWritten, of a
    // TLS one, which holds what it encrypted: an abort of it says no error), and a line that said an error is taken as
    // thrown away, and then `then` is never called. Both are watched from before the flush, which may write and fail in
    // its own breath (the seventh re-check, n1.8).
    static void afterTheAnswerLeft(QTcpSocket* line, std::function<void()> then)
    {
        auto* const tls = qobject_cast<QSslSocket*>(line);
        const auto waiting = [line, tls] {
            qint64 left = line->bytesToWrite();
            if (tls != nullptr) {
                left += tls->encryptedBytesToWrite();
            }
            return left;
        };
        const auto flush = [line, tls] {
            if (tls != nullptr) {
                tls->flush();
            } else {
                line->flush();
            }
        };
        struct Written {
            qint64 waited = 0;       // what waited when this began
            qint64 written = 0;      // ...and what the socket said it wrote since
            bool thrownAway = false; // it said an error
            bool left() const { return !thrownAway && written >= waited; }
        };
        auto written = std::make_shared<Written>();
        written->waited = waiting();
        connect(line, &QAbstractSocket::errorOccurred, line, [written] { written->thrownAway = true; });
        if (tls != nullptr) {
            connect(tls, &QSslSocket::encryptedBytesWritten, line,
                    [written](qint64 bytes) { written->written += bytes; });
        } else {
            connect(line, &QIODevice::bytesWritten, line, [written](qint64 bytes) { written->written += bytes; });
        }
        flush();
        if (waiting() <= 0) {
            // (Nothing waits any more: where the flush wrote it, as it was always taken; not where it said an error.)
            if (!written->thrownAway) {
                then();
            }
            return;
        }
        auto* const poll = new QTimer(line); // NOLINT(cppcoreguidelines-owning-memory): the line's own
        poll->setInterval(5);
        connect(poll, &QTimer::timeout, line, [poll, waiting, flush, written, then = std::move(then)] {
            flush();
            if (waiting() > 0) {
                return;
            }
            poll->stop();
            if (!written->left()) {
                return; // (its queue is empty because it was thrown away, not because Windows took it)
            }
            then();
        });
        poll->start();
    }
    // Told how much of a question's body has come so far, each time more of it comes (an upload's, as it is sent).
    std::function<void(qint64 bodySoFar)> hearing;
    // Told the head of each question whose whole has come, as it stood on the wire.
    std::function<void(const QByteArray& head)> hearsTheHead;
    // How many writes of an answer's bytes this program's socket refused (it gives back fewer bytes than it was given).
    int writesFailed = 0;
    // Whether a caller's line is kept for its next question, as a real server keeps it; else it
    // is closed after every answer. And how many lines callers have made.
    bool keepsLines = false;
    int lines = 0;
    // How many bytes of answers that come a byte at a time (Answered::byteEveryMs) went out so far, on all lines.
    int dripped = 0;
    // How many of those lines have had not one byte said on them so far. Qt's HTTP makes such a line: where a question
    // waits for a line while another of its lines is still being let in, it calls once more, and leaves the line it
    // made unused when the question went on the other one (2026-11-27, a wall's asking on test VMs: its three
    // questions on three lines, and a fourth on which nothing came, closed as the asking ended). Nothing went to the
    // KVM there.
    int silentLines() const { return lines - static_cast<int>(m_spoke.size()); }
    // How many times bytes came on a line it was closing (Answered::closesAfterMs), and went unread.
    int unheard = 0;
    // Whether it closes a caller's line right after every answer without saying it would (no "Connection: close",
    // which HTTP/1.1 reads as a line that is kept), as a controller may: whoever asked finds the line gone only once
    // it uses it again.
    bool closesSilently = false;
    // A line it kept that has been idle this long since its last answer is one it is closing (as a web server closes a
    // line kept idle for its keep-alive, uvicorn's five seconds): a question that comes on it then meets the close on
    // the way, is not answered, and the line is gone at once. Counted in `forgotten`. 0: a kept line is kept.
    int forgetsIdleAfterMs = 0;
    int forgotten = 0;
    // Whether whoever asks to be made a live line is handed to `live`; else such an asking is
    // a question like any other, and is answered as one.
    bool handsLinesOver = true;
    std::function<bool(QTcpSocket*, const QByteArray&)> upgrade;
    // How often somebody began with what is no question to a web server: the opening of an encrypted
    // conversation, for one. Such a caller is hung up on.
    int notHttp = 0;

    int count(const QByteArray& pathBeginning) const
    {
        int found = 0;
        for (const Asked& one : asked) {
            found += one.path.startsWith(pathBeginning) ? 1 : 0;
        }
        return found;
    }
    // Whether the line of this number (Asked::line) is still there: neither the caller nor this server has closed it.
    // Of a line the server keeps (Answered::keepsItsLine), its end is the caller's: a caller that closes its line once
    // it has handled the answer on it says by that that it has (the eighth re-check of the outside review of 0.2.1, N5:
    // a case waited a fixed time for it).
    bool lineOpen(int number) const { return m_lineNumbers.key(number, nullptr) != nullptr; }

    // The answer that does not end (Answered::streams), on the line it was last begun on.
    // Whether that line is still there:
    bool isStreaming() const { return m_stream != nullptr && m_stream->state() == QAbstractSocket::ConnectedState; }
    // More of it, sent now. False: the line is gone.
    bool sendMore(const QByteArray& bytes)
    {
        if (!isStreaming()) {
            return false;
        }
        m_stream->write(bytes);
        m_stream->flush();
        return true;
    }
    // The server is done with it: what was sent arrives, and the line is closed.
    void endStream()
    {
        if (m_stream != nullptr) {
            m_stream->disconnectFromHost();
        }
    }
    // The server falls over under it: the line is gone without a word.
    void cutStream()
    {
        if (m_stream != nullptr) {
            m_stream->abort();
        }
    }

private:
    void listen(quint16 port)
    {
        m_server->listen(QHostAddress::LocalHost, port);
        take(m_server.get());
    }
    // The callers of `server`, which is this stand-in's.
    void take(QTcpServer* server)
    {
        // Over TLS a caller is there once the two have agreed on how they speak.
        connect(server, &QTcpServer::pendingConnectionAvailable, this, [this, server] {
            while (QTcpSocket* line = server->nextPendingConnection()) {
                ++lines;
                m_lineNumbers.insert(line, lines);
                connect(line, &QTcpSocket::readyRead, this, [this, line] { read(line); });
                connect(line, &QTcpSocket::disconnected, this, [this, line] {
                    m_reading.remove(line);
                    m_answeredAt.remove(line);
                    m_lineNumbers.remove(line);
                    m_closing.remove(line);
                    line->deleteLater();
                });
                read(line);
            }
        });
    }

    void read(QTcpSocket* line)
    {
        if (line->bytesAvailable() > 0) {
            m_spoke.insert(m_lineNumbers.value(line));
        }
        if (m_closing.contains(line)) {
            unheard += line->bytesAvailable() > 0 ? 1 : 0;
            static_cast<void>(line->readAll()); // (closing: Answered::closesAfterMs)
            return;
        }
        if (forgetsIdleAfterMs > 0 && m_reading.value(line).isEmpty() && m_answeredAt.contains(line) &&
            m_clock.elapsed() - m_answeredAt.value(line) >= forgetsIdleAfterMs && line->bytesAvailable() > 0) {
            ++forgotten;
            line->abort();
            return;
        }
        const QByteArray beginning = line->peek(8192);
        if (upgrade && beginning.contains("\r\n\r\n") && upgrade(line, beginning)) {
            disconnect(line, nullptr, this, nullptr);
            m_reading.remove(line);
            handedOn(line);
            return;
        }
        // Somebody who asks to be made a live line: nothing of the asking is taken from the
        // line here, and the line is the live stand-in's from now on.
        if (const QByteArray head = line->peek(4096).toLower();
            handsLinesOver && m_reading.value(line).isEmpty() && head.contains("\r\n\r\n") &&
            head.contains("upgrade: websocket") && !head.startsWith("get /janus/ws ")) {
            disconnect(line, nullptr, this, nullptr);
            m_reading.remove(line);
            handedOn(line);
            live.take(line);
            return;
        }
        QByteArray& soFar = m_reading[line];
        soFar += line->readAll();
        if (const qsizetype head = soFar.indexOf("\r\n\r\n"); hearing && head >= 0) {
            hearing(soFar.size() - head - 4);
        }
        if (!soFar.isEmpty() && (soFar.front() < 'A' || soFar.front() > 'Z')) {
            ++notHttp;
            m_reading.remove(line);
            line->disconnectFromHost();
            return;
        }
        const qsizetype end = soFar.indexOf("\r\n\r\n");
        if (end < 0) {
            return;
        }
        Asked one;
        const QList<QByteArray> head = soFar.left(end).split('\n');
        const QList<QByteArray> first = head.value(0).trimmed().split(' ');
        one.method = first.value(0);
        one.path = first.value(1);
        for (qsizetype index = 1; index < head.size(); ++index) {
            const qsizetype colon = head[index].indexOf(':');
            if (colon > 0) {
                one.headers.insert(head[index].left(colon).trimmed().toLower(), head[index].mid(colon + 1).trimmed());
            }
        }
        const qsizetype length = one.headers.value("content-length").toLongLong();
        if (soFar.size() < end + 4 + length) {
            return; // the body is still on its way
        }
        one.body = soFar.mid(end + 4, length);
        if (hearsTheHead) {
            hearsTheHead(soFar.left(end));
        }
        one.line = m_lineNumbers.value(line);
        one.at = line->localAddress();
        m_reading.remove(line);
        // (One that says who asks, or sends anything, is no proof: it is noted among `asked`, where a case sees it.)
        if (one.method == "GET" && one.path == "/healthz" && !one.headers.contains("x-qkvm") &&
            !one.headers.contains("cookie") && one.body.isEmpty() && !m_encrypted && !provesByItsAnswers) {
            proofs.append(one);
            const QByteArray says = saysItIs.isEmpty() ? QByteArray(aQkvm040) : saysItIs;
            line->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                        QByteArray::number(says.size()) + "\r\n\r\n" + says);
            m_answeredAt.insert(line, m_clock.elapsed());
            return;
        }
        const bool itself = !saysItIs.isEmpty() && one.path == "/healthz";
        (itself ? healthAsked : asked).append(one);

        if (beforeAnswer) {
            beforeAnswer();
        }
        Answered answer = itself ? Answered{200, saysItIs} : m_answer(one);
        if (holds != nullptr) {
            answer.held = holds;
        }
        // The hook this answer is told by, as it stands as the answer is made: a case that installs another for the
        // question after it, or takes this one away, while this answer is held or drains is not heard by it (the third
        // re-check of the outside review of 0.2.1, t1.8: the member was read where the answer was written, and a
        // later answer's hook was called for an earlier one, or none).
        const std::function<void()> hook = afterAnswer.standing();
        // Its end, told once: as the last of it is written below; or, where its line goes first, when it would have
        // been written: a real KVM works on a question whose asker has gone, and makes its picture all the same (a
        // driver that let go of a picture's line at its patience and asked again at once has two out, review arm 1,
        // L6). A server that never answers, hangs up, streams or drips is at work on the question for as long as the
        // line is there.
        const auto over = std::make_shared<std::function<void()>>(answer.whenOver);
        if (*over) {
            const bool written = !answer.never && !answer.hangUp && !answer.streams && answer.byteEveryMs <= 0;
            const qint64 writtenByMs =
                m_clock.elapsed() + (written ? std::max(0, answer.afterMs) + std::max(0, answer.bodyAfterMs) : 0);
            connect(line, &QObject::destroyed, this, [this, over, writtenByMs] {
                const qint64 leftMs = writtenByMs - m_clock.elapsed();
                if (!*over) {
                    return;
                }
                if (leftMs <= 0) {
                    std::exchange(*over, nullptr)();
                    return;
                }
                QTimer::singleShot(leftMs, this, [over] {
                    if (*over) {
                        std::exchange(*over, nullptr)();
                    }
                });
            });
        }
        if (answer.never) {
            return;
        }
        if (answer.hangUp) {
            line->abort();
            return;
        }
        if (answer.streams) {
            QByteArray begun = "HTTP/1.1 " + QByteArray::number(answer.status) + " " + answer.reason +
                               "\r\nContent-Type: " + answer.type + "\r\nConnection: close\r\n";
            for (const QByteArray& header : answer.more) {
                begun += header + "\r\n";
            }
            line->write(begun + "\r\n" + answer.body);
            m_stream = line;
            return;
        }
        const bool keeps = answer.keepsItsLine.value_or(keepsLines) && !closesSilently;
        QByteArray out =
            "HTTP/1.1 " + QByteArray::number(answer.status) + " " + answer.reason + "\r\nContent-Type: " + answer.type +
            "\r\nContent-Length: " + QByteArray::number(answer.body.size() + answer.shortBy + answer.moreToCome) +
            (closesSilently ? QByteArray("\r\n")
             : keeps        ? QByteArray("\r\nConnection: keep-alive\r\n")
                            : QByteArray("\r\nConnection: close\r\n"));
        for (const QByteArray& header : answer.more) {
            out += header + "\r\n";
        }
        out += "\r\n" + answer.body;
        // (A caller that has gone meanwhile takes the timer with it.)
        if (answer.byteEveryMs > 0) {
            // What comes before the body at once, and then the body a byte at a time, for as
            // long as the caller stays: never the last of it.
            line->write(out.left(out.size() - answer.body.size()));
            auto* drip = new QTimer(line); // NOLINT(cppcoreguidelines-owning-memory): the line's own
            connect(drip, &QTimer::timeout, line, [this, line] {
                line->write("x", 1);
                ++dripped;
            });
            drip->start(answer.byteEveryMs);
            return;
        }
        const qsizetype body = answer.body.size();
        afterAndLetGoOf(answer.afterMs, line, answer.held,
                        [this, line, out, body, keeps, breaksOff = answer.shortBy > 0, later = answer.bodyAfterMs,
                         goesOn = answer.moreToCome > 0, over, hook, closesAfterMs = answer.closesAfterMs] {
                            const auto rest = [this, line, keeps, breaksOff, goesOn, over, hook,
                                               closesAfterMs](const QByteArray& bytes) {
                                const bool written = line->write(bytes) == bytes.size();
                                if (!written) {
                                    ++writesFailed;
                                }
                                if (*over) {
                                    std::exchange(*over, nullptr)();
                                }
                                if (hook && written) {
                                    afterTheAnswerLeft(line, hook);
                                }
                                m_answeredAt.insert(line, m_clock.elapsed());
                                // (A server that is still sending keeps its line, whatever it
                                // said of keeping lines: whoever asked ends it.)
                                if (!keeps && !goesOn && !breaksOff && !closesSilently && closesAfterMs > 0) {
                                    m_closing.insert(line);
                                    QTimer::singleShot(closesAfterMs, line, [line] { line->disconnectFromHost(); });
                                } else if ((!keeps && !goesOn) || breaksOff) {
                                    line->disconnectFromHost();
                                    if (closesSilently) {
                                        // (At once, right behind its answer, as a KVM's own close comes: not when
                                        // this thread next turns to the line, by when a caller on a thread of its
                                        // own has sent its next question on it, which met the close here. The
                                        // keys' line, since the review of the 0.2.1 round, L2.)
                                        line->flush();
                                    }
                                }
                            };
                            if (later <= 0) {
                                rest(out);
                                return;
                            }
                            line->write(out.first(out.size() - body));
                            afterTurns(later, line, [rest, out, body] { rest(out.last(body)); });
                        });
    }

    // (Out of the book of its own lines: kept there, the next line that was given its place in memory was counted off
    // for it, with -1 lines there as that one ended.)
    void handedOn(QTcpSocket* line)
    {
        m_lineNumbers.remove(line);
        m_handedOn.append(line);
    }

    // Calls `what` once `afterMs` have passed and `held`, where a test holds the answer (Answered::held), says false:
    // looked at every 10 ms, for as long as `line` is there.
    static void afterAndLetGoOf(int afterMs, QTcpSocket* line, const std::shared_ptr<std::atomic<bool>>& held,
                                std::function<void()> what)
    {
        afterTurns(afterMs, line, [line, held, what = std::move(what)]() mutable {
            if (held == nullptr || !held->load()) {
                what();
                return;
            }
            auto* const poll = new QTimer(line); // NOLINT(cppcoreguidelines-owning-memory): the line's own
            poll->setInterval(10);
            connect(poll, &QTimer::timeout, line, [poll, held, what = std::move(what)]() mutable {
                if (!held->load()) {
                    poll->stop();
                    poll->deleteLater();
                    what();
                }
            });
            poll->start();
        });
    }

    std::function<Answered(const Asked&)> m_answer;
    bool m_encrypted = false;
    QSslConfiguration m_configuration; // over TLS: its certificate and key
    // The server, where it is one over TLS: it is `m_server`'s, and goes with it.
    LateToLetIn* m_late = nullptr;
    std::unique_ptr<QTcpServer> m_server;
    std::vector<std::unique_ptr<QTcpServer>> m_more; // at other addresses (alsoAt)
    QHash<QTcpSocket*, QByteArray> m_reading;
    QHash<QTcpSocket*, int> m_lineNumbers;
    // Those that are somebody else's by now, whose end is not heard here.
    QList<QPointer<QTcpSocket>> m_handedOn;
    QSet<int> m_spoke;           // the lines on which something has come, by their numbers
    QSet<QTcpSocket*> m_closing; // answered, and closing a while after (Answered::closesAfterMs)
    // When each line was last answered (forgetsIdleAfterMs), by m_clock.
    QHash<QTcpSocket*, qint64> m_answeredAt;
    QElapsedTimer m_clock = [] {
        QElapsedTimer started;
        started.start();
        return started;
    }();
    QPointer<QTcpSocket> m_stream;
};

// An HTTPS that answers one look as no JetKVM does (a 404), showing the certificate of `tls`, and from then on, at
// that very port, takes every line and says nothing (a TLS conversation that never begins): one that falls silent
// between two looks at it (from the outside review of the desktop, F1). Its address is the same throughout.
class FallsSilent {
public:
    explicit FallsSilent(const Tls& tls)
        : m_stand([](const Asked&) { return Answered(404, R"({"error":"Not Found"})", "application/json"); }, tls),
          m_port(m_stand.serverPort()), m_address(m_stand.address())
    {
        m_stand.beforeAnswer = [this] {
            if (!m_listening) {
                m_stand.takeNoMore();
                m_listening = m_silent.listen(QHostAddress::LocalHost, m_port);
            }
        };
    }

    QString address() const { return m_address; }
    // How often it answered: what was asked on the lines it had taken before it fell silent.
    qsizetype answered() const { return m_stand.asked.size(); }
    // Whether it listens at its port, silent, from its first answer on.
    bool fellSilent() const { return m_listening; }
    // Whether somebody has called it since it fell silent.
    bool calledSilently() const { return m_silent.hasPendingConnections(); }

private:
    StandIn m_stand;
    quint16 m_port;
    QString m_address;
    QTcpServer m_silent;
    bool m_listening = false;
};

} // namespace qkvm::core::testing
