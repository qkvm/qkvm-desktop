#pragma once

// A place where a certificate's signer is said to be (its AIA, "where to fetch the one who signed me"), at this PC's
// own address. Windows, judging a line whose certificate names it (tls\stalls-<program>, which tools/make_testdata.ps1
// makes: signed by a maker that is in no store, and that a TLS server does not send, being a root), would fetch the
// signer from there while it builds the certificate's chain, and wait for the answer on the thread that judges the
// line, as on a PC without internet a fetch from a real signer's address waits. It fetches nothing for this program
// now (certificate_fetches.h, the second security review of 0.3.0, 2-C1): it asks the program's own fetcher, which
// refuses. So the place holds that asking instead (fetches::whileRefusing), on that thread, for as long as Windows held
// its fetch: Qt speaks HTTP on a thread of its own for each manager of it (QNetworkAccessManager), that thread is held
// meanwhile, and a manager that ends then waits up to five seconds for it (seen: 5000 ms, every time). And it listens
// at its address as well, where nothing of this program's is to come (reached).
//
// And a server that shows that certificate, and a watch on the thread that runs a test: the longest it was held still.

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslServer>
#include <QString>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

#include <qkvm/core/tls.h>

#include "stand_in.h"

namespace qkvm::core::testing {

// The certificate of one stall case (tls\<name>, tools/make_testdata.ps1, whose table of names and ports this is), and
// the three ports it names as its signer's place, in that order (Windows asks the next where nobody listens at one).
// Each case has its own and its own ports:
// - CTest runs four programs at once, and with one for all, a program's fetch landed on whichever listened first: a
//   case could take another program's fetch for its own and go on before its own line was held at all, and pass
//   without proving the wait.
// - In one program, Windows does not fetch from a place again once a fetch from it came to nothing (a second run of a
//   case in one program, 2026-11-11: no fetch in 60 s, from the program or from Windows' LSASS).
struct Stalls {
    const char* name;
    std::array<quint16, 3> ports;
};
// Nor is any of them a port another test takes: 47391 and 47392 are the profile fixtures' stand-in servers', where
// every published version made its fixture and which the upgrade tests listen at again (ui/tests/profile_maker.cpp).
// The asker's were 47391-47393 until 2026-11-21: run beside test_ui_upgrade_continuity, whichever listened first had
// it, and the other failed, "port 47391 of this PC is taken" (review arm 1, L7). tools/test_review_guards.ps1 holds the
// table to that, and to tools/make_testdata.ps1's.
inline constexpr Stalls stallsOfTheAsker{"stalls-asker-own", {47448, 47449, 47450}};
inline constexpr Stalls stallsOfTheProbe{"stalls-probe", {47394, 47395, 47396}};
inline constexpr Stalls stallsOfTheClient{"stalls-client", {47397, 47398, 47399}};
inline constexpr Stalls stallsOfAnotherServer{"stalls-client-address", {47400, 47401, 47402}};
inline constexpr Stalls stallsOfAnotherCertificate{"stalls-client-certificate", {47403, 47404, 47405}};
inline constexpr Stalls stallsOfAVncCertificate{"stalls-vnc-certificate", {47406, 47407, 47408}};
inline constexpr Stalls stallsOfAVncSession{"stalls-vnc-session", {47409, 47410, 47411}};
// test_device_line_tls: a line of each kind, and the program's end while a line or an asking waits.
inline constexpr Stalls stallsOfAnAwakeLine{"stalls-line-awake", {47412, 47413, 47414}};
inline constexpr Stalls stallsOfAConsoleLine{"stalls-line-console", {47415, 47416, 47417}};
inline constexpr Stalls stallsOfJanus{"stalls-line-janus", {47418, 47419, 47420}};
inline constexpr Stalls stallsOfAJetKvm{"stalls-line-jetkvm", {47421, 47422, 47423}};
inline constexpr Stalls stallsOfALiveLink{"stalls-line-live", {47424, 47425, 47426}};
inline constexpr Stalls stallsOfOpenBmc{"stalls-line-openbmc", {47427, 47428, 47429}};
inline constexpr Stalls stallsOfAProxmoxGuest{"stalls-line-proxmox", {47430, 47431, 47432}};
inline constexpr Stalls stallsOfAmi{"stalls-line-ami", {47433, 47434, 47435}};
inline constexpr Stalls stallsOfAnRfbScreen{"stalls-line-rfb", {47436, 47437, 47438}};
inline constexpr Stalls stallsOfAQuitLine{"stalls-line-quit", {47439, 47440, 47441}};
inline constexpr Stalls stallsOfAQuitAsking{"stalls-vnc-quit", {47442, 47443, 47444}};
inline constexpr Stalls stallsOfAJudgementAgain{"stalls-line-again", {47445, 47446, 47447}};

// The certificate of one case of what is fetched for it (tls\<name>, tools/make_testdata.ps1, whose table of names and
// ports this is too): like a stall case's, it names two places for its signer, an http one and an ldap one, each at a
// port of its own (2-C1: Windows fetched both kinds from inside the program, and signed on at an http one that asked).
// Nothing of this program's is to reach either; the program's fetcher is asked, and refuses at once.
struct Fetches {
    const char* name;
    quint16 http;
    quint16 ldap;
};
inline constexpr Fetches fetchesOfALine{"fetches-line", 47480, 47481};
inline constexpr Fetches fetchesOfTheAsker{"fetches-asker", 47482, 47483};
inline constexpr Fetches fetchesOfTheProbe{"fetches-probe", 47484, 47485};
inline constexpr Fetches fetchesOfAVncServer{"fetches-vnc", 47486, 47487};
inline constexpr Fetches fetchesOfTheClient{"fetches-client", 47488, 47489};

// The program a line on this PC's own address comes from, by Windows' table of lines and their programs: the one whose
// end of it is at theirPort and calls ourPort. 0 where there is none (it has gone meanwhile). (signer_far_away.cpp:
// Windows' headers, which make "far" a word of their own, stay there.)
qint64 programOfALine(quint16 theirPort, quint16 ourPort);

// What the program's fetcher was asked for at a place of the tests (any of its ports), from whichever thread Windows
// asks on: shared by the place and the asking it holds, which may outlive it.
struct AskedAtAPlace {
    std::array<quint16, 3> ports{};
    int toldFirst = 0; // so many are refused at once before one is held
    bool holds = true; // whether one is held at all
    std::mutex mutex;
    std::condition_variable gone;
    bool over = false; // the place is gone: nothing is held any more
    int asked = 0;
    int held = 0;
    QStringList addresses;
};
// (signer_far_away.cpp: one hook of the fetcher's for all places, which finds the place by the port asked for.)
void keepAskedAt(const std::shared_ptr<AskedAtAPlace>& place);
void forgetAskedAt(const std::shared_ptr<AskedAtAPlace>& place);

class SignerFarAway : public QObject {
public:
    // At the first of the stalls' ports that is free (one is taken where a second run of the same program listens).
    // `toldFirst`: this program's first so many askings are refused at once, and only the ones after them are held (a
    // judgement after the handshake's, which asks anew).
    explicit SignerFarAway(const Stalls& stalls, int toldFirst = 0)
        : m_name(stalls.name), m_place(std::make_shared<AskedAtAPlace>())
    {
        m_place->ports = stalls.ports;
        m_place->toldFirst = toldFirst;
        m_clock.start();
        for (const quint16 port : stalls.ports) {
            if (m_server.listen(QHostAddress::LocalHost, port)) {
                break;
            }
        }
        listen(m_server, false);
        keepAskedAt(m_place);
    }
    // A case of what is fetched (Fetches): its http place and its ldap place, each listened at. Nothing is held: the
    // fetcher refuses each asking at once, and whatever reaches either place is told at once that nothing is there.
    // On a thread of its own: a test's server on the test's own thread (a StandIn) is held there while Windows' side of
    // it fetches here, as it shows its certificate, and the place has to answer that meanwhile (seen: a question to a
    // StandIn never answered in 20 s, with the place on the test's thread).
    explicit SignerFarAway(const Fetches& fetches)
        : m_name(fetches.name), m_place(std::make_shared<AskedAtAPlace>()), m_answersAll(true)
    {
        m_place->ports = {fetches.http, fetches.ldap, 0};
        m_place->holds = false;
        m_clock.start();
        m_here.moveToThread(&m_thread);
        m_server.moveToThread(&m_thread);
        m_ldap.moveToThread(&m_thread);
        m_thread.start();
        QMetaObject::invokeMethod(
            &m_here,
            [this, &fetches] {
                static_cast<void>(m_server.listen(QHostAddress::LocalHost, fetches.http));
                static_cast<void>(m_ldap.listen(QHostAddress::LocalHost, fetches.ldap));
                listen(m_server, false);
                listen(m_ldap, true);
            },
            Qt::BlockingQueuedConnection);
        keepAskedAt(m_place);
    }
    // What it held is let go of: the fetcher refuses it, as Windows gave up on a place that did not answer.
    ~SignerFarAway() override
    {
        forgetAskedAt(m_place);
        {
            const std::lock_guard<std::mutex> locked(m_place->mutex);
            m_place->over = true;
        }
        m_place->gone.notify_all();
        if (m_thread.isRunning()) {
            // (Its lines end there, and what listened comes back here to end with the place.)
            QThread* const here = thread();
            QMetaObject::invokeMethod(
                &m_here,
                [this, here] {
                    for (QTcpServer* const server : {&m_server, &m_ldap}) {
                        server->close();
                        qDeleteAll(server->findChildren<QTcpSocket*>());
                        server->moveToThread(here);
                    }
                    m_here.moveToThread(here);
                },
                Qt::BlockingQueuedConnection);
            m_thread.quit();
            m_thread.wait();
        }
    }
    SignerFarAway(const SignerFarAway&) = delete;
    SignerFarAway& operator=(const SignerFarAway&) = delete;
    SignerFarAway(SignerFarAway&&) = delete;
    SignerFarAway& operator=(SignerFarAway&&) = delete;

    // tls\<this>: the certificate that names this place.
    QString certificate() const { return QString::fromLatin1(m_name); }
    bool isListening() const { return m_server.isListening() && (!m_answersAll || m_ldap.isListening()); }
    quint16 port() const { return m_server.serverPort(); }
    // How often Windows asked the program's fetcher for the signer here, judging one of this program's lines: for this
    // program's certificate (whose ports no other program's names).
    int asked() const
    {
        const std::lock_guard<std::mutex> locked(m_place->mutex);
        return m_place->asked;
    }
    // And how many of those askings it holds still.
    int waitedOn() const
    {
        const std::lock_guard<std::mutex> locked(m_place->mutex);
        return m_place->held;
    }
    // How many lines of this program's reached the place itself: a fetch Windows made for it. None is to.
    int reached() const
    {
        const std::lock_guard<std::mutex> locked(m_seen);
        return static_cast<int>(std::count_if(m_fetches.begin(), m_fetches.end(), own));
    }
    // What a case says of it: what the fetcher was asked, and each line that reached the place, by which program,
    // when, and when it ended.
    QString said() const
    {
        QStringList fetches;
        std::unique_lock<std::mutex> seen(m_seen);
        for (const auto& fetch : m_fetches) {
            const QString who = own(fetch) ? QStringLiteral("this program")
                                           : QStringLiteral("program %1 (told: none here)").arg(fetch->program);
            fetches.append(QStringLiteral("%1%2 at %3 ms, %4")
                               .arg(who, fetch->ldap ? QStringLiteral(" (ldap)") : QString())
                               .arg(fetch->atMs)
                               .arg(fetch->endedAtMs < 0
                                        ? QStringLiteral("still open")
                                        : QStringLiteral("ended after %1 ms").arg(fetch->endedAtMs - fetch->atMs)));
        }
        const int ownLines = static_cast<int>(std::count_if(m_fetches.begin(), m_fetches.end(), own));
        seen.unlock();
        QStringList addresses;
        {
            const std::lock_guard<std::mutex> locked(m_place->mutex);
            addresses = m_place->addresses;
        }
        // (In one pass: an address may hold a % of its own.)
        return QStringLiteral(
                   "%1 at port %2: the fetcher asked %3 times, %4 still held [%5]; lines that reached it from "
                   "this program %6: [%7]")
            .arg(certificate(), QString::number(m_server.serverPort()), QString::number(asked()),
                 QString::number(waitedOn()), addresses.join(u", "), QString::number(ownLines), fetches.join(u"; "));
    }

private:
    struct Fetch {
        QPointer<QTcpSocket> line;
        qint64 program = 0;
        qint64 atMs = 0;
        qint64 endedAtMs = -1;
        QByteArray asking;
        bool answered = false;
        bool ldap = false;
    };

    // (On the thread the server is on: the place's own, or the test's.)
    void listen(QTcpServer& server, bool ldap)
    {
        connect(&server, &QTcpServer::newConnection, &server, [this, &server, ldap] {
            while (QTcpSocket* one = server.nextPendingConnection()) {
                auto fetch = std::make_shared<Fetch>();
                fetch->line = one;
                fetch->program = programOfALine(one->peerPort(), server.serverPort());
                fetch->atMs = m_clock.elapsed();
                fetch->ldap = ldap;
                connect(one, &QTcpSocket::disconnected, one, [this, fetch] {
                    const std::lock_guard<std::mutex> locked(m_seen);
                    fetch->endedAtMs = m_clock.elapsed();
                });
                {
                    const std::lock_guard<std::mutex> locked(m_seen);
                    m_fetches.append(fetch);
                }
                if (fetch->program == QCoreApplication::applicationPid() && !m_answersAll) {
                    continue; // this program's own: taken, answered never (none is to come: reached)
                }
                // Another program's: Windows' own side of the test's server (LSASS, which does a server's TLS for it)
                // builds the chain of the certificate the server shows as well, and fetches its signer too: the signer
                // the server was given stays in this program. Held, it held the server's handshake (17 s, seen), and
                // the line being judged never came to be judged here. So it hears at once that there is nothing here
                // (an ldap place closes the line at once), and the server shows its certificate. (And a second run of
                // the same program at once, whose fetch may come here, goes on to its own ports.)
                if (ldap) {
                    one->disconnectFromHost();
                    continue;
                }
                connect(one, &QTcpSocket::readyRead, one, [one, fetch] {
                    fetch->asking += one->readAll();
                    if (fetch->asking.contains("\r\n\r\n") && !fetch->answered) {
                        fetch->answered = true;
                        one->write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                        one->disconnectFromHost();
                    }
                });
            }
        });
    }

    static bool own(const std::shared_ptr<Fetch>& fetch)
    {
        return fetch->program == QCoreApplication::applicationPid();
    }

    const char* m_name;
    std::shared_ptr<AskedAtAPlace> m_place;
    bool m_answersAll = false;
    QElapsedTimer m_clock;
    QTcpServer m_server;
    QTcpServer m_ldap;
    // What reached it, read here and written on the place's thread.
    mutable std::mutex m_seen;
    QList<std::shared_ptr<Fetch>> m_fetches;
    // A case of what is fetched: the place's thread, and its things' there.
    QThread m_thread;
    QObject m_here;
};

// A server over TLS, showing a certificate (a tls\stalls-<program>, with its signer, which Windows' own side of the
// server does not see: it fetches the signer all the same, and SignerFarAway tells it at once that there is none), that
// lets lines in, counts what they say, and answers nothing on them. On a thread of its own: while Windows' side of it
// fetches, it holds the thread that lets the line in.
class TlsDoorElsewhere {
public:
    // (Windows' own TLS, as the program's: chosen before the server is made, which would take Qt's own pick.)
    explicit TlsDoorElsewhere(const Tls& tls) : m_windowsOwnTls(useWindowsOwnTls())
    {
        m_here.moveToThread(&m_thread);
        m_thread.start();
        QMetaObject::invokeMethod(&m_here, [this, tls] { open(tls); }, Qt::BlockingQueuedConnection);
    }
    // (Waits for its thread, which Windows may still hold for a while.)
    ~TlsDoorElsewhere()
    {
        QMetaObject::invokeMethod(&m_here, [this] { m_server.reset(); }, Qt::BlockingQueuedConnection);
        m_thread.quit();
        m_thread.wait();
    }
    TlsDoorElsewhere(const TlsDoorElsewhere&) = delete;
    TlsDoorElsewhere& operator=(const TlsDoorElsewhere&) = delete;
    TlsDoorElsewhere(TlsDoorElsewhere&&) = delete;
    TlsDoorElsewhere& operator=(TlsDoorElsewhere&&) = delete;

    QString address() const { return QStringLiteral("https://127.0.0.1:%1").arg(m_port.load()); }
    bool speaksWindowsOwnTls() const { return m_windowsOwnTls; }
    // How many lines it has let in: whose TLS was spoken to its end, the caller's judgement of the certificate among it
    // (its last word comes after that). And how many bytes all of them said to it since.
    int letIn() const { return m_letIn.load(); }
    qint64 heard() const { return m_heard.load(); }

private:
    void open(const Tls& tls)
    {
        m_server = std::make_unique<QSslServer>();
        QSslConfiguration configuration = QSslConfiguration::defaultConfiguration();
        configuration.setLocalCertificateChain(QSslCertificate::fromPath(tls.certificateFile, QSsl::Pem));
        QFile key(tls.keyFile);
        if (key.open(QIODevice::ReadOnly)) {
            configuration.setPrivateKey(QSslKey(key.readAll(), QSsl::Rsa, QSsl::Pem));
        }
        m_server->setSslConfiguration(configuration);
        // (A caller that takes its time over the certificate is not dropped for that.)
        m_server->setHandshakeTimeout(120'000);
        QObject::connect(m_server.get(), &QTcpServer::pendingConnectionAvailable, &m_here, [this] {
            while (QTcpSocket* one = m_server->nextPendingConnection()) {
                ++m_letIn;
                QObject::connect(one, &QTcpSocket::readyRead, &m_here,
                                 [this, one] { m_heard += one->readAll().size(); });
            }
        });
        if (m_server->listen(QHostAddress::LocalHost)) {
            m_port = m_server->serverPort();
        }
    }

    bool m_windowsOwnTls;
    QThread m_thread;
    QObject m_here;
    std::unique_ptr<QSslServer> m_server;
    std::atomic<quint16> m_port{0};
    std::atomic<int> m_letIn{0};
    std::atomic<qint64> m_heard{0};
};

// Looks every 10 ms whether the thread it was made on runs, and keeps the longest it did not.
class Stillness : public QObject {
public:
    Stillness()
    {
        m_clock.start();
        m_tick.setInterval(10);
        m_tick.setTimerType(Qt::PreciseTimer);
        connect(&m_tick, &QTimer::timeout, this, [this] {
            const qint64 now = m_clock.elapsed();
            m_longest = std::max(m_longest, now - m_last);
            m_last = now;
        });
        m_tick.start();
    }

    // From now on.
    void again()
    {
        m_last = m_clock.elapsed();
        m_longest = 0;
    }
    qint64 longestMs() const { return std::max(m_longest, m_clock.elapsed() - m_last); }

private:
    QElapsedTimer m_clock;
    QTimer m_tick;
    qint64 m_last = 0;
    qint64 m_longest = 0;
};

} // namespace qkvm::core::testing
