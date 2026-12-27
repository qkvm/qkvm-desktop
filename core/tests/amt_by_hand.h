#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslServer>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QTimer>
#include <QXmlStreamReader>
#include <QtEndian>

#include "rfb_by_hand.h"
#include "stand_in.h"

namespace qkvm::core::testing {

// What WS-Management and an engine's classes are written in (the web's amt.py), for the stand-in below and for the
// tests that ask it.
namespace amt_names {
inline constexpr char soap[] = "http://www.w3.org/2003/05/soap-envelope";
inline constexpr char addressing[] = "http://schemas.xmlsoap.org/ws/2004/08/addressing";
inline constexpr char wsman[] = "http://schemas.dmtf.org/wbem/wsman/1/wsman.xsd";
inline constexpr char enumeration[] = "http://schemas.xmlsoap.org/ws/2004/09/enumeration";
inline constexpr char transfer[] = "http://schemas.xmlsoap.org/ws/2004/09/transfer";
inline constexpr char anonymous[] = "http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous";
inline constexpr char cim[] = "http://schemas.dmtf.org/wbem/wscim/1/cim-schema/2/";
inline constexpr char amt[] = "http://intel.com/wbem/wscim/1/amt-schema/1/";
inline constexpr char ips[] = "http://intel.com/wbem/wscim/1/ips-schema/1/";
inline constexpr char bootConfiguration[] = "Intel(r) AMT: Boot Configuration 0";
inline constexpr char bootSettings[] = "Intel(r) AMT:BootSettingData 0";
// What every answer of an engine says of itself (its version made up, as the web's stand-in has it).
inline constexpr char server[] = "Intel(R) Active Management Technology 99.2.10";
// What a client sends first on the redirection port, for the screen and for the serial console; and "the KVM may
// begin".
inline QByteArray startKvm()
{
    return QByteArray::fromHex("10010000") + "KVMR";
}
inline QByteArray startSerial()
{
    return QByteArray::fromHex("10000000") + "SOL ";
}
inline QByteArray kvmGo()
{
    return QByteArray::fromHex("4000000000000000");
}
// Where a class is: its schema's namespace and its name.
inline QByteArray uriOf(const QByteArray& of)
{
    const char* const schema = of.startsWith("AMT_") ? amt : of.startsWith("IPS_") ? ips : cim;
    return schema + of;
}
// The properties of AMT_BootSettingData a Put must carry (a real engine refused one that left any out).
inline const QList<QByteArray>& bootPutRequired()
{
    static const QList<QByteArray> names{"UseSOL",
                                         "UseSafeMode",
                                         "ReflashBIOS",
                                         "BIOSSetup",
                                         "BIOSPause",
                                         "LockPowerButton",
                                         "LockResetButton",
                                         "LockKeyboard",
                                         "LockSleepButton",
                                         "UserPasswordBypass",
                                         "ForcedProgressEvents",
                                         "FirmwareVerbosity",
                                         "ConfigurationDataReset",
                                         "IDERBootDevice",
                                         "UseIDER",
                                         "BootMediaIndex",
                                         "EnforceSecureBoot",
                                         "PlatformErase",
                                         "SecureErase",
                                         "UefiBootNumberOfParams"};
    return names;
}
} // namespace amt_names

// Something on an engine's TLS port that takes a connection and fails every TLS handshake (an engine with an old TLS
// stack, or busy while its PC starts; the web's "plain only"): it answers with what is no TLS, and hangs up. At
// 127.0.0.1, at a port Windows chooses or one a test names. How many came is counted.
class HandshakeFails : public QObject {
public:
    explicit HandshakeFails(quint16 port = 0)
    {
        m_server.listen(QHostAddress::LocalHost, port);
        connect(&m_server, &QTcpServer::pendingConnectionAvailable, this, [this] {
            while (QTcpSocket* const line = m_server.nextPendingConnection()) {
                ++came;
                connect(line, &QTcpSocket::readyRead, line, [line] {
                    line->readAll();
                    line->write("HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n");
                    line->disconnectFromHost();
                });
                connect(line, &QTcpSocket::disconnected, line, &QObject::deleteLater);
            }
        });
    }
    bool isListening() const { return m_server.isListening(); }
    quint16 port() const { return m_server.serverPort(); }
    int came = 0;

private:
    QTcpServer m_server;
};

// A business PC's Intel AMT management engine by hand, as the web's stand-in answers for one (app/tests/fake_amt.py,
// which encodes what real engines did), for the tests of the program's own (docs/amt-design.md):
//
// * WS-Management at /wsman on a StandIn at 127.0.0.1 (TLS with a test's certificate, as on 16993, or plain, as on
//   16992), every answer saying what it is in its Server header. The calls the web makes are answered: Get, Enumerate
//   and Pull of the classes it reads, RequestPowerStateChange, the KVM's RequestStateChange, the Puts of the listener
//   and of the boot settings, SetBootConfigRole; and IPS_OptInService's StartOptIn, SendOptInCode and CancelOptIn
//   (consent, which the web does not do: its return values are this stand-in's own, as no real engine was seen
//   answering them).
// * HTTP Digest: a question without a sign-in is answered 401 with a challenge (qop "auth"; MD5 unless `algorithm` says
//   otherwise), and a signed one is checked as the web's stand-in checks it.
// * Its redirection port two above (a seam of the tests: the program knows 16995 and 16994 alone): Intel's handshake,
//   then the KVM as RFB (as a real engine's: "RFB 004.000", None, RGB565 only, a bell and a size first, keys dropped
//   for a moment), or the serial console.
// * It records every question, power change, boot setting, KVM change and consent step, and what came on its screen.
// * And the faults it can be told to have: by question (`troubles`: a stall until letGo(), a slow answer, a dropped
//   line, an answer of the wrong kind), at each step of the redirection handshake (stallAt, slowAt, hangUpAt), a wrong
//   certificate (another on either port), a 401 for a wrong password or for a password it took before (cutIn), stale
//   nonces and one handed out again (repeatsItsNonce), a refusal of the address after failed sign-ins, a power state
//   changed by someone else between two reads, another PC taking the address (newLease), another engine on the
//   redirection port (redirectionRealm), a reset during which the PC still reads "on", unreadable values (sayInstead;
//   reshaped: twice or as a record; saidLast: after hundreds of others; by name, or in one class alone), a refused
//   consent, one viewer at a time. And `afterEach`: a test's own change of the engine right after any one question is
//   answered (another PC taking the address then).
class AmtByHand : public QObject {
public:
    // The steps of the redirection handshake at which what the engine says can be held, made late or cut: what it
    // says to the start of a session, to "which sign-ins", to the account's name (the challenge), to the Digest answer
    // (the verdict), to "the KVM may begin", as RFB's greeting, and to the start of the serial console.
    enum class Step { Start, Kinds, Challenge, Verdict, KvmGoing, Greeting, SerialStart };
    // An answer of the wrong kind, as what is no engine (or a broken one) gives, instead of doing what was asked.
    // (Bare500: a 500 whose SOAP body holds no fault; OtherOutput: a 200 with another method's output and its
    // ReturnValue 0. T12.)
    enum class Odd {
        Html,
        Json,
        Nonsense,
        Doctype,
        Utf16,
        Latin1,
        Huge,
        NoBody,
        Fault,
        FaultOther,
        Trickle,
        Dropped,
        Bare500,
        OtherOutput
    };
    enum class SerialOdd { None, Silent, Ends, Nonsense, Huge, Flood };
    enum class Kvm { Enabled, Disabled, Mebx, Absent };
    enum class Algorithm { Md5, Md5Sess, Sha256, Sha256Sess };
    // What a second KVM session meets while one is open: the old engines' "in use", or the newer ones' reset.
    enum class Second { InUse, Reset };

    // What happens to the answer of one kind of question, looked up by "what of" ("Put AMT_BootSettingData"), by its
    // class, by its method ("RequestPowerStateChange", "Pull"), or "*" for every signed one; "challenge" is the 401
    // that asks for a sign-in. What was asked is done first, as by an engine that did it and is slow to say so or falls
    // over saying it; `odd` answers wrongly instead, and does nothing.
    struct Trouble {
        std::optional<Odd> odd{};
        bool stalls = false;  // the answer waits for letGo()
        bool hangsUp = false; // no answer: the line is cut
        int slowMs = 0;       // the answer comes this late
    };
    struct PowerChange {
        int asked = 0;
        int returned = 0;
        QByteArray managed{}; // the Name of the CIM_ComputerSystem the command named
    };
    // A power state somebody else brings about (at the PC, or with another tool) once the power was read so often
    // since this was set: what a read before a command and the command itself may fall between.
    struct SomeoneElse {
        int afterReads = 1;
        int power = 8;
    };
    // Another PC takes the address (a new lease) once the PC's number was read so often since this was set: from then
    // on its number and its realm are these.
    struct Lease {
        int afterReads = 1;
        QByteArray guid = "99887766554433221100FFEEDDCCBBAA";
        QByteArray realm = "Digest:B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0";
    };
    struct Key {
        std::uint32_t keysym = 0;
        bool down = false;
    };
    struct Pointer {
        int x = 0;
        int y = 0;
        std::uint8_t buttons = 0;
    };
    // Where it listens, where that is not 127.0.0.1 at a port Windows chooses: at another loopback address (::1, or
    // 127.0.0.2 and on) and a port of the test's choosing (one engine's port, for another PC under the same name).
    struct Where {
        QHostAddress host{};
        quint16 port = 0;
    };

    explicit AmtByHand(const std::optional<Tls>& tls = {}, const std::optional<Tls>& redirectionTls = {},
                       const std::optional<Where>& where = {})
        : m_encrypted(tls.has_value())
    {
        m_clock.start();
        m_gate = std::make_shared<std::atomic<bool>>(true);
        const auto answer = [this](const Asked& asked) { return answered(asked); };
        for (int tries = 0; tries < 50 && !m_listening; ++tries) {
            auto made = tls ? std::make_unique<StandIn>(answer, *tls) : std::make_unique<StandIn>(answer);
            const quint16 at = where ? where->port : made->serverPort();
            const QHostAddress host = where ? where->host : QHostAddress(QHostAddress::LocalHost);
            if (!made->isListening() || at == 0 || at > 65533) {
                continue;
            }
            if (where) {
                made->takeNoMore();
                if (!made->alsoAt(host, at)) {
                    continue;
                }
            }
            std::unique_ptr<QTcpServer> beside = redirectionServer(redirectionTls ? redirectionTls : tls);
            if (!beside->listen(host, static_cast<quint16>(at + 2))) {
                continue;
            }
            stand = std::move(made);
            stand->handsLinesOver = false;
            stand->keepsLines = true; // (an engine keeps a caller's line for the next question)
            m_redirection = std::move(beside);
            connect(m_redirection.get(), &QTcpServer::pendingConnectionAvailable, this, [this] { takeLines(); });
            if (auto* const encrypted = qobject_cast<QSslServer*>(m_redirection.get())) {
                connect(encrypted, &QSslServer::startedEncryptionHandshake, this, [this] { ++redirectionHandshakes; });
            }
            m_port = at;
            m_listening = true;
        }
    }
    ~AmtByHand() override
    {
        // (Its lines go with their server, first, and tell this nothing on the way.)
        if (m_redirection) {
            for (QTcpSocket* const line : m_redirection->findChildren<QTcpSocket*>()) {
                disconnect(line, nullptr, this, nullptr);
            }
        }
        m_redirection.reset();
        stand.reset();
    }
    AmtByHand(const AmtByHand&) = delete;
    AmtByHand& operator=(const AmtByHand&) = delete;
    AmtByHand(AmtByHand&&) = delete;
    AmtByHand& operator=(AmtByHand&&) = delete;

    bool isListening() const { return m_listening; }
    bool encrypted() const { return m_encrypted; }
    quint16 port() const { return m_port; }

    // Its KVM sessions ended from here at once, whatever was said to them and not read yet gone with them.
    void endsItsSessions()
    {
        for (const QPointer<QTcpSocket>& line : std::exchange(m_itsSessions, {})) {
            if (line != nullptr) {
                line->abort();
            }
        }
    }
    quint16 redirectionPort() const { return m_redirection ? m_redirection->serverPort() : 0; }
    QString address() const
    {
        return QStringLiteral("%1://127.0.0.1:%2")
            .arg(m_encrypted ? QStringLiteral("https") : QStringLiteral("http"))
            .arg(m_port);
    }

    // Another PC takes the address now, as a new lease does at its read: its number and its realm from now on, and none
    // of the nonces this one handed out is one it takes (in its realm or in the same).
    void takeTheAddress(const Lease& lease)
    {
        guid = lease.guid;
        realm = lease.realm;
        m_nonces.clear();
        m_nonceUsed.clear();
        ++leasesTaken;
    }

    // Every answer held (Trouble::stalls, stallAt) is let go of, and nothing more is held.
    void letGo()
    {
        m_gate->store(false);
        m_gate = std::make_shared<std::atomic<bool>>(true);
        stallAt.reset();
        for (Trouble& trouble : troubles) {
            trouble.stalls = false;
        }
    }
    // The six digits the engine shows on the PC's own screen, while it shows them (StartOptIn); empty otherwise.
    QByteArray codeOnScreen() { return optInState() == 2 ? m_code : QByteArray(); }
    // IPS_OptInService.OptInState: 0 none asked, 2 the code shown, 3 the right code given, 4 a session under it.
    int optInState()
    {
        if (m_optIn == 2 && m_clock.elapsed() - m_codeSince >= codeLastsMs) {
            m_optIn = 0;
            m_code.clear();
            consentSteps.append("the code timed out");
        }
        return m_optIn;
    }
    bool needsConsent() const { return consent || control == 1; }

    std::unique_ptr<StandIn> stand;

    // --- What it is ---------------------------------------------------------------------------------------------
    QByteArray user = "admin";
    QByteArray password = "secret";
    QByteArray realm = "Digest:A3F7C2E1A3F7C2E1A3F7C2E1A3F7C2E1";
    Algorithm algorithm = Algorithm::Md5;
    bool checksRealm = true;             // false: the realm an answer names is not held to its own
    bool basicOnly = false;              // it asks for Basic, which no engine does
    bool saysWhatItIs = true;            // its Server header
    std::optional<int> unsignedStatus;   // a question without a sign-in is answered with this instead of a challenge
    int power = 2;                       // PowerState: 2 on, 3 and 4 asleep, 7 hibernating, 8 off
    QList<int> offered{2, 5, 8, 10, 12}; // AvailableRequestedPowerStates; empty: none said
    int control = 2;                     // CurrentControlMode: 0 not provisioned, 1 client control, 2 admin control
    Kvm kvm = Kvm::Enabled;
    bool consent = false; // OptInRequired 1 (client control mode asks it whatever this says)
    bool listener = true; // AMT_RedirectionService.ListenerEnabled: the redirection port answers only while on
    QByteArray listenerName = "Intel(r) AMT Redirection Service"; // AMT_RedirectionService.ElementName
    int sessionTimeoutMinutes = 0;
    QByteArray guid = "3C4A5B6C7D8E4F60A1B2C3D4E5F60718"; // PlatformGUID; empty: none said
    QByteArray hostname = "desk-7";
    QByteArray make = "Example Computers";
    QByteArray model = "Example Desk";
    // CIM_PhysicalMemory: each bank's Capacity as said (none said where empty, as of an empty slot).
    QList<QByteArray> memory = {"8589934592", "8589934592"};
    QByteArray serial = "EX0000001";
    QByteArray bios = "EX.1.0";
    QByteArray engineVersion = "99.2.10";
    bool biosSetupSupported = true;
    // AMT_BootSettingData.BIOSSetup as Put: a start leaves it so, as a real engine did (step 6).
    bool biosSetupArmed = false;
    // The role makes the boot settings the next boot's (SetBootConfigRole answered 0), until a start uses it up.
    bool roleIsNext = false;
    bool secureEraseArmed = false;
    int pullsPerList = 1; // a list comes in this many pulls
    // ...and after its last instances this many empty pages more before it says it is at its end (T4, T5): a list of
    // one instance in two pulls, or one that does not end within the pulls a reader takes.
    int emptyPagesAfter = 0;
    // A property written as this text in whichever instance has it, whatever it holds ("SecureErase" as "maybe": a
    // value that cannot be read). Each of these three by the property's name, or by "Class.Property" in that class's
    // instances alone ("AMT_BootSettingData.BIOSSetup", not AMT_BootCapabilities'); the latter where both are told.
    QHash<QByteArray, QByteArray> sayInstead;
    // A property written in another shape in whichever instance has it: twice, as a record of its own (its text in a
    // Value inside it), or where it is and again after 300 other properties (past what a reader reads of an instance:
    // T6); and one written only after so many other properties (an instance longer than a reader reads whole). Values
    // that cannot be read, which are not "none said" either.
    enum class Shape { Twice, AsARecord, AgainLate };
    QHash<QByteArray, Shape> reshaped;
    QHash<QByteArray, int> saidLast;
    // A property written with a sign after its value that a reader cannot show (a zero-width space, U+200B): read as
    // the same text, and not as written (Node::exact; 3-F6). And one left out of whichever instance has it: not said.
    // By name or "Class.Property", as above.
    QSet<QByteArray> notAsWritten;
    QSet<QByteArray> unsaid;
    // CIM_ComputerSystemPackage lists one instance more for each, after its own, with this PlatformGUID (empty: none
    // said): which of them is the PC's is not known (T6).
    QList<QByteArray> morePackages;

    // --- How it answers -----------------------------------------------------------------------------------------
    QHash<QByteArray, Trouble> troubles;
    bool staleOnce = false;            // the next signed request is told its nonce ran out
    bool forgetsWithoutSaying = false; // a nonce it does not know gets a plain 401, not "stale"
    // The line a 401 is said on is closed after it (Connection: close): the next this many 401s to a question asked
    // without a sign-in (R4), and every 401 to a signed one, a nonce that ran out among them (R3). A real engine closed
    // its line after every 401 over TLS, some 9 ms behind it (step 6): closesAfterMs, where a question sent meanwhile
    // is never answered; 0 closes it at once.
    int closesAfterAChallenge = 0;
    bool closesAfterARefusal = false;
    int closesAfterMs = 0;
    // For each of the next `cutIn` signed requests, another client asks just before it, and the engine keeps only
    // that client's nonce (with forgetsWithoutSaying: a plain 401 to a password it took before, as a real one gave).
    int cutIn = 0;
    bool strictNc = false;           // a nonce count not above the last is a replay, and a plain 401
    int nonceUses = 0;               // a nonce takes this many signed requests (0: any number)
    int bareNoes = 0;                // the next this many 401s to signed requests carry no challenge
    bool refusesAfterSignIn = false; // a good sign-in to anything but AMT_GeneralSettings is answered 401 after all
    // A line on which a signed question was let in lets in what comes on it after without a sign-in too, as a real
    // engine did over TLS at step 6 (a question without the password on such a line was answered 200, not 401).
    bool keepsALineSignedIn = false;
    bool repeatsItsNonce = false; // every challenge hands out the nonce it handed out last (what no engine does)
    // The next challenge hands out this nonce, one it handed out before, again: counted on from the highest count seen
    // with it, and taking its uses afresh (R10). Empty: none.
    QByteArray handsOutAgain;
    // After `blockAfter` refusals in a row it refuses every sign-in (both ports), right or wrong, until it has been
    // left alone for `blockQuietMs`; each try meanwhile starts the quiet again. 0: never. By `blockClockMs` where a
    // test keeps that clock (and moves it by hand: a pause of the test's own is no quiet then), else by the stand-in's
    // own.
    int blockAfter = 0;
    qint64 blockQuietMs = 0;
    std::optional<qint64> blockClockMs;
    std::optional<int> returns; // every power command answered with this ReturnValue
    QList<int> drops;           // power states taken and not brought about
    qint64 powerTakesMs = 0;    // until a power command is seen done
    qint64 gracefulTakesMs = 0; // a graceful off (12) is seen off this late, said as `gracefulSays` meanwhile
    int gracefulSays = 2;
    QList<int> withheldWhileShutting{8};
    // A reset or a cycle takes this long, during which the PC reads as `resetSays` (unset: 2, as a real engine
    // read it all through one) and its redirection port is quiet as for a start.
    qint64 resetTakesMs = 0;
    std::optional<int> resetSays;
    std::optional<SomeoneElse> someoneElse;
    std::optional<Lease> newLease;
    int roleReturns = 0;
    // What CIM_ElementSettingData says of the boot configuration toward the PC (its IsNext, DSP1012) while the role
    // makes the boot settings the next boot's: 1 next, 3 next for single use (as a real engine said after a press, step
    // 6). 2 (not next) otherwise.
    int roleSays = 3;
    // How many settings of other kinds CIM_ElementSettingData lists before the boot configuration's (each wireless
    // profile toward its port, as each wireless or 802.1x profile and IP setting of a real engine adds one: W4).
    int otherSettings = 0;
    bool bootClearFails = false;      // a Put that clears BIOS setup fails
    bool eraseArmedMeanwhile = false; // another tool arms a secure erase as the role is set
    // Called with "what of" ("Put AMT_BootSettingData") right after each signed question let in is answered: what a
    // test changes there comes between that question and the next.
    std::function<void(const QByteArray&)> afterEach;
    // Written as it is at the start of the Body of every SOAP answer it gives with 200: a comment, a section of
    // character data or an instruction, which no engine's answer was seen to hold (R26). Empty: nothing.
    QByteArray rawInBody;
    bool putFails = false;             // the listener's Put fails
    std::optional<int> consentRefusal; // StartOptIn answered with this, and nothing shown
    int wrongCodeReturns = 1;          // SendOptInCode with another code
    qint64 codeLastsMs = 120'000;      // the code shown, before it times out (OptInCodeTimeout)
    // The listener's Put answered as done, and its listener left off; and its answer's ListenerEnabled written not as
    // written (with a sign after it that cannot be shown), as notAsWritten has it, in that answer alone.
    bool keepsListenerOff = false;
    bool putAnswerNotAsWritten = false;

    // --- Its redirection port -----------------------------------------------------------------------------------
    std::optional<QByteArray> redirectionPassword; // where it takes another than `password`
    std::optional<QByteArray> redirectionRealm;    // where another engine signs in there, in this realm
    QByteArray authKinds = QByteArray(1, '\x04');  // the sign-ins it says it takes (4: Digest)
    std::optional<int> startStatus;                // every start answered with this status
    int withoutConsentStatus = 1;                  // a KVM start where consent is needed and was not given (made up)
    std::optional<Second> secondSession;           // unset: a second KVM session is let in
    qint64 startingForMs = 0; // after the PC comes on, its redirection port answers nothing for this long
    int sessionLastsMs = 0;   // a KVM session ends this long after it began (SessionTimeout)
    bool recorded = false;    // "this session is being recorded" before the KVM begins
    std::optional<Step> stallAt;
    std::optional<Step> slowAt;
    std::optional<Step> hangUpAt;
    int slowMs = 0;
    rfb::tests::Picture picture = rfb::tests::pattern(320, 200, 5);
    QByteArray screenName = "Intel(r) AMT KVM";
    int takesBits = 16; // a SetPixelFormat of any other number of bits a pixel resets the line
    bool bellFirst = true;
    bool sizeFirst = true;
    bool pixelForAPixel = false; // an asking for one pixel answered with that one, not with the whole picture
    qint64 dropsKeysForMs = 300;
    bool answersChanges = true; // an incremental request is answered with the whole screen (false: with nothing)
    // A session's first picture in two writes this long apart, as a real engine sends a large screen over many reads
    // (S1): the update's start with the top half of its rows, then the rest; or, with `pictureEndsApart`, all of its
    // rows, then the empty rectangle that ends that update. 0: in one write.
    int firstPictureApartMs = 0;
    bool pictureEndsApart = false;
    // Where set, the second write is held, not sent firstPictureApartMs later: `pictureEndHeld` says when it waits, and
    // endThePicture() sends it (F13 of the outside code review of 0.4.0: a case can look at what was made of the
    // first write alone for as long as it likes).
    bool holdsPictureEnd = false;
    bool pictureEndHeld = false;
    // The held second write sent, where one waits.
    bool endThePicture()
    {
        if (!m_heldPictureEnd) {
            return false;
        }
        const std::function<void()> send = std::exchange(m_heldPictureEnd, {});
        pictureEndHeld = false;
        send();
        return true;
    }
    int serialStatus = 0;
    QList<QByteArray> serialText;
    SerialOdd serialOdd = SerialOdd::None;
    bool serialRecorded = false;

    // --- What it was asked, and what came of it -----------------------------------------------------------------
    QList<std::pair<QByteArray, QByteArray>> requests; // (what, class) of each signed question let in
    // Every nonce a challenge handed out (WS-Management's and its redirection port's), and the Digest answer and cnonce
    // of every sign-in that came (both ports): what a trace of the step 6 kit must never hold as it is.
    QList<QByteArray> noncesHandedOut;
    QList<QByteArray> signedWith;
    QList<PowerChange> powerChanges;
    QList<QHash<QByteArray, QByteArray>> bootPuts; // what each Put of the boot settings carried
    QList<QByteArray> bootSteps;                   // "Put BIOSSetup=true", "Role=1 of ...", "Role used by 2", in order
    QList<QByteArray> kvmChanges;                  // "RequestedState=2", "ListenerEnabled=true"
    QList<QByteArray> consentSteps;
    int powerReads = 0;
    int numberReads = 0;
    int changedBySomeoneElse = 0;
    int leasesTaken = 0;
    int signIns = 0;
    int rejections = 0;
    int stalesSent = 0;
    int replays = 0;
    int unsignedAsked = 0;
    int blockedRefusals = 0;
    int refusedAfterSignIn = 0;
    int redirections = 0;
    int redirectionHandshakes = 0; // TLS handshakes begun on its redirection port, whatever came of them
    int startsUnanswered = 0;
    int sessionsRefused = 0;
    int refusedForConsent = 0;
    int redirectionSignIns = 0;
    int redirectionRejections = 0;
    int hungUp = 0;
    int kvmSessions = 0;
    int picturesEnded = 0; // second writes of a first picture sent apart (firstPictureApartMs), counted as they go
    int kvmOpen = 0;
    int sessionsTimedOut = 0;
    QList<QByteArray> clientVersions;
    QList<int> pixelBits;
    QList<std::int32_t> encodingsSaid;
    int updateRequests = 0;
    QList<Key> keys;
    int keysDropped = 0;
    QList<Pointer> pointers;
    std::vector<std::string> wire; // the keys (not those dropped), the pointer and the requests, in the order they came
                                   // (rfbt::inWords)
    int resets = 0;
    int serialSessions = 0;
    int serialOpen = 0;
    int serialPings = 0;
    QList<QByteArray> serialToPc;
    int serialEnded = 0;

private:
    // A question, as far as this reads one.
    struct Message {
        bool read = false;
        QByteArray action{};
        QByteArray what{}; // the action's last part: Get, Enumerate, Pull, Put, or a method
        QByteArray resource{};
        QByteArray of{}; // the class
        QByteArray messageId{};
        QHash<QByteArray, QByteArray> selectors{};     // the header's
        QHash<QByteArray, QByteArray> fields{};        // the body's elements without elements in them, by local name
        QHash<QByteArray, QByteArray> bodySelectors{}; // the selectors of a reference in the body
    };
    using Props = QList<std::pair<QByteArray, QByteArray>>;

    static Message messageOf(const QByteArray& body)
    {
        Message made;
        QXmlStreamReader xml(body);
        int depth = 0;
        int part = 0; // 1 the header, 2 the body
        QByteArray current;
        QByteArray text;
        QByteArray selector;
        while (!xml.atEnd()) {
            xml.readNext();
            if (xml.isStartElement()) {
                ++depth;
                current = xml.name().toUtf8();
                text.clear();
                if (depth == 2) {
                    part = current == "Header" ? 1 : current == "Body" ? 2 : 0;
                }
                if (current == "Selector") {
                    selector = xml.attributes().value(u"Name").toUtf8();
                }
            } else if (xml.isCharacters()) {
                text += xml.text().toUtf8();
            } else if (xml.isEndElement()) {
                const QByteArray name = xml.name().toUtf8();
                if (name == current && part == 1) {
                    if (name == "Action") {
                        made.action = text.trimmed();
                    } else if (name == "ResourceURI") {
                        made.resource = text.trimmed();
                    } else if (name == "MessageID") {
                        made.messageId = text.trimmed();
                    } else if (name == "Selector") {
                        made.selectors.insert(selector, text.trimmed());
                    }
                } else if (name == current && part == 2) {
                    if (name == "Selector") {
                        made.bodySelectors.insert(selector, text.trimmed());
                    } else if (!made.fields.contains(name)) {
                        made.fields.insert(name, text.trimmed());
                    }
                }
                if (depth == 2) {
                    part = 0;
                }
                --depth;
                current.clear();
            }
        }
        made.read = !xml.hasError() && !made.action.isEmpty();
        made.what = made.action.mid(made.action.lastIndexOf('/') + 1);
        made.of = made.resource.mid(made.resource.lastIndexOf('/') + 1);
        return made;
    }

    static QByteArray randomHex(int bytes)
    {
        QByteArray raw(bytes, '\0');
        for (char& one : raw) {
            one = static_cast<char>(QRandomGenerator::global()->bounded(256));
        }
        return raw.toHex();
    }
    static QByteArray escaped(const QByteArray& text) { return QString::fromUtf8(text).toHtmlEscaped().toUtf8(); }
    static QByteArray number(qint64 value) { return QByteArray::number(value); }
    static QByteArray flag(bool value) { return value ? "true" : "false"; }
    static QByteArray fromBytes(const rfb::tests::Bytes& bytes)
    {
        return {reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())};
    }
    static QByteArray bytesOf(std::initializer_list<int> values)
    {
        QByteArray made;
        for (const int one : values) {
            made.append(static_cast<char>(one));
        }
        return made;
    }
    static QByteArray head()
    {
        // (No raw strings in this file: moc reads one as an ordinary string, and loses its way at one that is not.)
        return QByteArray("<?xml version=\"1.0\" encoding=\"UTF-8\"?><a:Envelope xmlns:a=\"") + amt_names::soap +
               "\" xmlns:b=\"" + amt_names::addressing + "\" xmlns:c=\"" + amt_names::wsman + "\" xmlns:d=\"" +
               amt_names::transfer + "\" xmlns:e=\"" + amt_names::enumeration +
               "\" xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\"";
    }
    static QByteArray envelope(const QByteArray& action, const Message& asked, const QByteArray& body)
    {
        return head() + "><a:Header><b:To>" + amt_names::anonymous + "</b:To><b:RelatesTo>" + escaped(asked.messageId) +
               "</b:RelatesTo><b:Action a:mustUnderstand=\"true\">" + action +
               "</b:Action><b:MessageID>uuid:" + randomHex(16) + "</b:MessageID><c:ResourceURI>" +
               escaped(asked.resource) + "</c:ResourceURI></a:Header><a:Body>" + body + "</a:Body></a:Envelope>";
    }
    static Answered soapAnswer(const QByteArray& action, const Message& asked, const QByteArray& body, int status = 200)
    {
        return {status, envelope(action, asked, body), "application/soap+xml; charset=UTF-8"};
    }
    static Answered fault(const Message& asked, const char* subcode, const char* why, int status = 400)
    {
        const QByteArray body = QByteArray("<a:Fault><a:Code><a:Value>a:Sender</a:Value><a:Subcode><a:Value>b:") +
                                subcode + "</a:Value></a:Subcode></a:Code><a:Reason><a:Text xml:lang=\"en-US\">" + why +
                                "</a:Text></a:Reason><a:Detail></a:Detail></a:Fault>";
        return soapAnswer(QByteArray(amt_names::addressing) + "/fault", asked, body, status);
    }
    static Answered schemaFault(const Message& asked)
    {
        return fault(asked, "SchemaValidationError",
                     "The supplied SOAP violates the corresponding XML schema definition.");
    }
    static Answered internalFault(const Message& asked)
    {
        return fault(asked, "InternalError",
                     "The service cannot comply with the request due to internal processing errors.", 500);
    }
    static Answered returned(const Message& asked, int value)
    {
        const QByteArray output = asked.what + "_OUTPUT";
        return soapAnswer(amt_names::uriOf(asked.of) + "/" + asked.what + "Response", asked,
                          "<g:" + output + " xmlns:g=\"" + amt_names::uriOf(asked.of) + "\"><g:ReturnValue>" +
                              number(value) + "</g:ReturnValue></g:" + output + ">");
    }

    QByteArray instance(const QByteArray& of, const Props& props, const QByteArray& inside = {}) const
    {
        QByteArray made = "<g:" + of + " xmlns:g=\"" + amt_names::uriOf(of) + "\">";
        QByteArray last;
        int others = 0;
        for (const auto& [name, value] : props) {
            if (unsaid.contains(faultKey(unsaid, of, name))) {
                continue;
            }
            QByteArray text = escaped(sayInstead.value(faultKey(sayInstead, of, name), value));
            if (notAsWritten.contains(faultKey(notAsWritten, of, name))) {
                text += "\xE2\x80\x8B"; // (U+200B in UTF-8)
            }
            QByteArray one = "<g:" + name + ">" + text + "</g:" + name + ">";
            if (const QByteArray shaped = faultKey(reshaped, of, name); reshaped.contains(shaped)) {
                const Shape shape = reshaped.value(shaped);
                if (shape == Shape::AgainLate) {
                    constexpr int pastWhatIsRead = 300;
                    others = std::max(others, pastWhatIsRead);
                    last += one;
                } else {
                    one = shape == Shape::Twice ? one + one
                                                : "<g:" + name + "><g:Value>" + text + "</g:Value></g:" + name + ">";
                }
            }
            if (const QByteArray late = faultKey(saidLast, of, name); saidLast.contains(late)) {
                others = std::max(others, saidLast.value(late));
                last += one;
            } else {
                made += one;
            }
        }
        return made + QByteArray("<g:Other>0</g:Other>").repeated(others) + last + inside + "</g:" + of + ">";
    }
    // The key under which a fault of property `name` of class `of` is told: "Class.Property" where that is, else the
    // name alone.
    template <typename Faults>
    static QByteArray faultKey(const Faults& faults, const QByteArray& of, const QByteArray& name)
    {
        const QByteArray mine = of + "." + name;
        return faults.contains(mine) ? mine : name;
    }
    static QByteArray reference(const QByteArray& name, const QByteArray& of, const Props& chosen)
    {
        QByteArray set;
        for (const auto& [key, value] : chosen) {
            set += "<c:Selector Name=\"" + key + "\">" + escaped(value) + "</c:Selector>";
        }
        return "<g:" + name + "><b:Address>" + amt_names::anonymous +
               "</b:Address><b:ReferenceParameters><c:ResourceURI>" + amt_names::uriOf(of) +
               "</c:ResourceURI><c:SelectorSet>" + set + "</c:SelectorSet></b:ReferenceParameters></g:" + name + ">";
    }

    bool has(const QByteArray& of) const
    {
        static const QSet<QByteArray> known{"CIM_AssociatedPowerManagementService",
                                            "CIM_Chassis",
                                            "CIM_Card",
                                            "CIM_Processor",
                                            "CIM_PhysicalMemory",
                                            "CIM_BIOSElement",
                                            "CIM_SoftwareIdentity",
                                            "CIM_ComputerSystemPackage",
                                            "AMT_GeneralSettings",
                                            "IPS_HostBasedSetupService",
                                            "IPS_KVMRedirectionSettingData",
                                            "CIM_KVMRedirectionSAP",
                                            "IPS_OptInService",
                                            "AMT_RedirectionService",
                                            "AMT_BootCapabilities",
                                            "AMT_BootSettingData",
                                            "CIM_BootConfigSetting",
                                            "CIM_BootService",
                                            "CIM_ElementSettingData"};
        const bool ofTheKvm =
            of == "CIM_KVMRedirectionSAP" || of == "IPS_KVMRedirectionSettingData" || of == "IPS_OptInService";
        return known.contains(of) && !(kvm == Kvm::Absent && ofTheKvm);
    }

    // Every instance of a class, as the engine writes it (has() says whether there is such a class).
    QList<QByteArray> instances(const QByteArray& of)
    {
        const QByteArray yes = "true";
        const QByteArray no = "false";
        if (of == "CIM_AssociatedPowerManagementService") {
            ++powerReads;
            const int now = powerNow();
            Props props;
            for (const int one : offered) {
                if (!(barring() && (one == 5 || one == 8)) && !(shutting() && withheldWhileShutting.contains(one))) {
                    props.append({"AvailableRequestedPowerStates", number(one)});
                }
            }
            props.append({"PowerState", number(now)});
            const QByteArray refs = reference("ServiceProvided", "CIM_PowerManagementService",
                                              {{"CreationClassName", "CIM_PowerManagementService"},
                                               {"Name", "Intel(r) AMT Power Management Service"},
                                               {"SystemCreationClassName", "CIM_ComputerSystem"},
                                               {"SystemName", "Intel(r) AMT"}}) +
                                    reference("UserOfService", "CIM_ComputerSystem",
                                              {{"CreationClassName", "CIM_ComputerSystem"}, {"Name", "ManagedSystem"}});
            const QList<QByteArray> made{instance(of, props, refs)};
            m_readsForSomeone += someoneElse ? 1 : 0;
            if (someoneElse && m_readsForSomeone >= someoneElse->afterReads) {
                power = someoneElse->power;
                m_powerLater.reset();
                someoneElse.reset();
                m_readsForSomeone = 0;
                ++changedBySomeoneElse;
            }
            return made;
        }
        if (of == "CIM_ComputerSystemPackage") {
            ++numberReads;
            QByteArray inside =
                reference("Antecedent", "CIM_Chassis", {{"CreationClassName", "CIM_Chassis"}, {"Tag", "CIM_Chassis"}}) +
                reference("Dependent", "CIM_ComputerSystem",
                          {{"CreationClassName", "CIM_ComputerSystem"}, {"Name", "ManagedSystem"}});
            QList<QByteArray> made{instance(of, guid.isEmpty() ? Props{} : Props{{"PlatformGUID", guid}}, inside)};
            for (const QByteArray& more : std::as_const(morePackages)) {
                made.append(instance(of, more.isEmpty() ? Props{} : Props{{"PlatformGUID", more}}, inside));
            }
            m_readsForLease += newLease ? 1 : 0;
            if (newLease && m_readsForLease >= newLease->afterReads) {
                takeTheAddress(*newLease);
                newLease.reset();
                m_readsForLease = 0;
            }
            return made;
        }
        if (of == "CIM_Chassis") {
            return {instance(of, {{"CreationClassName", "CIM_Chassis"},
                                  {"ElementName", "Managed System Chassis"},
                                  {"Manufacturer", make},
                                  {"Model", model},
                                  {"PackageType", "3"},
                                  {"SerialNumber", serial},
                                  {"Tag", "CIM_Chassis"}})};
        }
        if (of == "CIM_Card") {
            return {instance(of, {{"CreationClassName", "CIM_Card"},
                                  {"Manufacturer", make},
                                  {"Model", "Example Board"},
                                  {"SerialNumber", "BB0000000001"},
                                  {"Tag", "CIM_Card"}})};
        }
        if (of == "CIM_Processor") {
            return {instance(of, {{"CreationClassName", "CIM_Processor"},
                                  {"DeviceID", "CPU 0"},
                                  {"Family", "1"},
                                  {"MaxClockSpeed", "3000"},
                                  {"OtherFamilyDescription", "Example processor"}})};
        }
        if (of == "CIM_PhysicalMemory") {
            QList<QByteArray> banks;
            for (qsizetype bank = 0; bank < memory.size(); ++bank) {
                Props props{{"BankLabel", "BANK " + number(static_cast<int>(bank))}};
                // ("late 8589934592": its Capacity written after 300 other properties, past what a reader reads.)
                const bool late = memory.at(bank).startsWith("late ");
                if (!memory.at(bank).isEmpty() && !late) {
                    props.append({"Capacity", memory.at(bank)});
                }
                banks.append(instance(of, props,
                                      late ? QByteArray("<g:Other>0</g:Other>").repeated(300) + "<g:Capacity>" +
                                                 memory.at(bank).mid(5) + "</g:Capacity>"
                                           : QByteArray()));
            }
            return banks;
        }
        if (of == "CIM_BIOSElement") {
            return {instance(of, {{"Manufacturer", make}, {"PrimaryBIOS", yes}, {"Version", bios}})};
        }
        if (of == "CIM_SoftwareIdentity") {
            QList<QByteArray> made;
            for (const char* const named : {"Flash", "Netstack", "AMTApps", "AMT", "Sku", "VendorID"}) {
                const QByteArray said = QByteArray(named) == "Sku"        ? QByteArray("16392")
                                        : QByteArray(named) == "VendorID" ? QByteArray("8086")
                                                                          : engineVersion;
                made.append(instance(of, {{"InstanceID", named}, {"IsEntity", yes}, {"VersionString", said}}));
            }
            return made;
        }
        if (of == "AMT_GeneralSettings") {
            return {instance(of, {{"DigestRealm", realm},
                                  {"DomainName", "example.test"},
                                  {"ElementName", "Intel(r) AMT: General Settings"},
                                  {"HostName", hostname},
                                  {"InstanceID", "Intel(r) AMT: General Settings"}})};
        }
        if (of == "IPS_HostBasedSetupService") {
            return {instance(of, {{"AllowedControlModes", "1"},
                                  {"AllowedControlModes", "2"},
                                  {"CurrentControlMode", number(control)},
                                  {"Name", "Intel(r) AMT Host Based Setup Service"}})};
        }
        if (of == "IPS_KVMRedirectionSettingData") {
            return {instance(of, {{"ElementName", "Intel(r) KVM Redirection Settings"},
                                  {"EnabledByMEBx", kvm == Kvm::Mebx ? no : yes},
                                  {"InstanceID", "Intel(r) KVM Redirection Settings"},
                                  {"Is5900PortEnabled", no},
                                  {"OptInPolicy", flag(needsConsent())},
                                  {"OptInPolicyTimeout", "300"},
                                  {"SessionTimeout", number(sessionTimeoutMinutes)}})};
        }
        if (of == "CIM_KVMRedirectionSAP") {
            const int state = kvm == Kvm::Enabled ? (kvmOpen > 0 ? 2 : 6) : 3;
            return {instance(of, {{"CreationClassName", "CIM_KVMRedirectionSAP"},
                                  {"EnabledState", number(state)},
                                  {"Name", "KVM Redirection Service Access Point"},
                                  {"RequestedState", number(state == 3 ? 3 : 2)}})};
        }
        if (of == "IPS_OptInService") {
            return {instance(of, {{"CanModifyOptInPolicy", control == 1 ? "0" : "1"},
                                  {"Name", "Intel(r) AMT OptIn Service"},
                                  {"OptInCodeTimeout", number(codeLastsMs / 1000)},
                                  {"OptInDisplayTimeout", "300"},
                                  {"OptInRequired", needsConsent() ? "1" : "0"},
                                  {"OptInState", number(optInState())}})};
        }
        if (of == "AMT_RedirectionService") {
            return {redirectionInstance()};
        }
        if (of == "AMT_BootCapabilities") {
            return {instance(of, {{"BIOSSetup", flag(biosSetupSupported)},
                                  {"ElementName", "Intel(r) AMT: Boot Capabilities"},
                                  {"IDER", yes},
                                  {"InstanceID", "Intel(r) AMT:BootCapabilities 0"},
                                  {"SOL", yes}})};
        }
        if (of == "AMT_BootSettingData") {
            return {bootInstance()};
        }
        if (of == "CIM_BootConfigSetting") {
            return {instance(of, {{"ElementName", "Intel(r) AMT: Boot Configuration"},
                                  {"InstanceID", amt_names::bootConfiguration}})};
        }
        if (of == "CIM_BootService") {
            return {instance(of, {{"CreationClassName", "CIM_BootService"}, {"Name", "Intel(r) AMT Boot Service"}})};
        }
        if (of == "CIM_ElementSettingData") {
            // The boot configuration toward the PC, whose IsNext says whether it is the next boot's (DSP1012); and the
            // KVM's settings toward its access point, which say nothing of the boot; first, any of other kinds.
            QList<QByteArray> made;
            for (int other = 0; other < otherSettings; ++other) {
                const QByteArray id = "Intel(r) AMT:WiFi Endpoint Settings " + number(other);
                made.append(instance(of, {{"IsCurrent", "1"}, {"IsDefault", "0"}, {"IsNext", "1"}},
                                     reference("ManagedElement", "CIM_WiFiPort",
                                               {{"CreationClassName", "CIM_WiFiPort"}, {"DeviceID", "WiFi Port 0"}}) +
                                         reference("SettingData", "CIM_WiFiEndpointSettings", {{"InstanceID", id}})));
            }
            made.append(instance(
                of, {{"IsCurrent", "1"}, {"IsDefault", "1"}, {"IsNext", number(roleIsNext ? roleSays : 2)}},
                reference("ManagedElement", "CIM_ComputerSystem",
                          {{"CreationClassName", "CIM_ComputerSystem"}, {"Name", "ManagedSystem"}}) +
                    reference("SettingData", "CIM_BootConfigSetting", {{"InstanceID", amt_names::bootConfiguration}})));
            if (kvm != Kvm::Absent) {
                made.append(instance(of, {{"IsCurrent", "1"}, {"IsDefault", "1"}, {"IsNext", "1"}},
                                     reference("ManagedElement", "CIM_KVMRedirectionSAP",
                                               {{"CreationClassName", "CIM_KVMRedirectionSAP"},
                                                {"Name", "KVM Redirection Service Access Point"}}) +
                                         reference("SettingData", "IPS_KVMRedirectionSettingData",
                                                   {{"InstanceID", "Intel(r) KVM Redirection Settings"}})));
            }
            return made;
        }
        return {};
    }
    QByteArray redirectionInstance() const
    {
        return instance("AMT_RedirectionService", {{"CreationClassName", "AMT_RedirectionService"},
                                                   {"ElementName", listenerName},
                                                   {"EnabledState", "32771"},
                                                   {"ListenerEnabled", flag(listener)},
                                                   {"Name", "Intel(r) AMT Redirection Service"},
                                                   {"SystemCreationClassName", "CIM_ComputerSystem"},
                                                   {"SystemName", "Intel(r) AMT"}});
    }
    QByteArray bootInstance() const
    {
        Props props;
        for (const QByteArray& name : amt_names::bootPutRequired()) {
            const bool isNumber = name == "FirmwareVerbosity" || name == "IDERBootDevice" || name == "BootMediaIndex" ||
                                  name == "UefiBootNumberOfParams";
            props.append({name, isNumber                ? QByteArray("0")
                                : name == "BIOSSetup"   ? flag(biosSetupArmed)
                                : name == "SecureErase" ? flag(secureEraseArmed)
                                                        : flag(false)});
        }
        props.append({"ElementName", QByteArray("Intel(r) AMT Boot Configuration Settings")});
        props.append({"InstanceID", QByteArray(amt_names::bootSettings)});
        props.append({"OwningEntity", QByteArray("Intel(r) AMT")});
        return instance("AMT_BootSettingData", props);
    }

    // --- Power --------------------------------------------------------------------------------------------------
    int powerNow()
    {
        if (m_powerLater && m_clock.elapsed() >= m_powerLater->first) {
            power = m_powerLater->second;
            m_powerLater.reset();
        }
        return power;
    }
    bool shutting() const { return m_shuttingUntil && m_clock.elapsed() < *m_shuttingUntil; }
    bool barring() const { return kvmOpen > 0 || serialOpen > 0; }
    bool starting() const { return m_cameOnAt && m_clock.elapsed() - *m_cameOnAt < startingForMs; }

    Answered powerChange(const Message& asked)
    {
        bool isNumber = false;
        const int wanted = asked.fields.value("PowerState").toInt(&isNumber);
        const int state = isNumber ? wanted : -1;
        const bool barred =
            (barring() && (state == 5 || state == 8)) || (shutting() && withheldWhileShutting.contains(state));
        const int answer = returns ? *returns : ((offered.isEmpty() || offered.contains(state)) && !barred ? 0 : 2);
        powerChanges.append({state, answer, asked.bodySelectors.value("Name")});
        if (answer == 0 && !drops.contains(state)) {
            static const QHash<int, int> becomes{{2, 2}, {3, 3}, {4, 4}, {7, 7}, {8, 8}, {6, 6}, {12, 8}, {13, 6}};
            const int after = becomes.value(state, 2);
            const qint64 now = m_clock.elapsed();
            if (after == 2) {
                m_cameOnAt = now;
            }
            // (A boot into the setup is single-use, and only the role makes it the next boot's: every start uses the
            // role up, and leaves BIOSSetup as it was Put, as a real engine did (step 6). A start without the role
            // starts as usual.)
            if ((state == 2 || state == 5 || state == 10) && std::exchange(roleIsNext, false) && biosSetupArmed) {
                bootSteps.append("Role used by " + number(state));
            }
            if (shutting()) {
                m_shuttingUntil.reset();
                m_powerLater.reset();
            }
            if (state == 12 && gracefulTakesMs > 0) {
                m_shuttingUntil = now + gracefulTakesMs;
                power = gracefulSays;
                m_powerLater = std::pair{now + gracefulTakesMs, 8};
            } else if ((state == 5 || state == 10) && resetTakesMs > 0) {
                m_cameOnAt = now + resetTakesMs;
                power = resetSays.value_or(2);
                m_powerLater = std::pair{now + resetTakesMs, 2};
            } else if (powerTakesMs > 0) {
                m_powerLater = std::pair{now + powerTakesMs, after};
            } else {
                power = after;
            }
        }
        return returned(asked, answer);
    }

    // --- Consent, the KVM, the boot -----------------------------------------------------------------------------
    Answered optIn(const Message& asked)
    {
        int answer = 0;
        if (asked.what == "StartOptIn") {
            if (consentRefusal) {
                answer = *consentRefusal;
            } else if (optInState() != 0) {
                answer = 2; // (not in a state to show another)
            } else {
                m_optIn = 2;
                m_code = number(QRandomGenerator::global()->bounded(100000, 1000000));
                m_codeSince = m_clock.elapsed();
            }
        } else if (asked.what == "SendOptInCode") {
            bool isNumber = false;
            const uint given = asked.fields.value("OptInCode").toUInt(&isNumber);
            if (optInState() != 2) {
                answer = 2;
            } else if (!isNumber || given != m_code.toUInt()) {
                answer = wrongCodeReturns;
            } else {
                m_optIn = 3;
                m_code.clear();
            }
        } else {
            m_optIn = 0;
            m_code.clear();
        }
        consentSteps.append(asked.what + " " + number(answer));
        return returned(asked, answer);
    }

    Answered kvmChange(const Message& asked)
    {
        const QByteArray wanted = asked.fields.value("RequestedState");
        kvmChanges.append("RequestedState=" + wanted);
        const int answer = wanted == "2" || wanted == "3" ? 0 : 5;
        if (answer == 0 && (kvm == Kvm::Enabled || kvm == Kvm::Disabled)) {
            kvm = wanted == "2" ? Kvm::Enabled : Kvm::Disabled;
        }
        return returned(asked, answer);
    }

    Answered listenerPut(const Message& asked)
    {
        if (putFails) {
            return internalFault(asked);
        }
        // (As the class reference has it: the keys must come along, and as they are.)
        const Props wanted{{"CreationClassName", "AMT_RedirectionService"},
                           {"Name", "Intel(r) AMT Redirection Service"},
                           {"SystemCreationClassName", "CIM_ComputerSystem"},
                           {"SystemName", "Intel(r) AMT"}};
        const bool whole = std::ranges::all_of(
            wanted, [&asked](const auto& key) { return asked.fields.value(key.first) == key.second; });
        if (!whole || !asked.fields.contains("ListenerEnabled")) {
            return schemaFault(asked);
        }
        listener = asked.fields.value("ListenerEnabled") == "true" && !keepsListenerOff;
        listenerName = asked.fields.value("ElementName", listenerName); // (a Put sets what it is given)
        kvmChanges.append("ListenerEnabled=" + asked.fields.value("ListenerEnabled"));
        const QSet<QByteArray> asWritten = notAsWritten;
        if (putAnswerNotAsWritten) {
            notAsWritten.insert("AMT_RedirectionService.ListenerEnabled");
        }
        const QByteArray answer = redirectionInstance();
        notAsWritten = asWritten;
        return soapAnswer(QByteArray(amt_names::transfer) + "/PutResponse", asked, answer);
    }

    Answered bootPut(const Message& asked)
    {
        const bool whole = std::ranges::all_of(amt_names::bootPutRequired(),
                                               [&asked](const QByteArray& key) { return asked.fields.contains(key); });
        if (asked.fields.value("InstanceID") != amt_names::bootSettings || !whole) {
            return schemaFault(asked);
        }
        bootPuts.append(asked.fields);
        if (bootClearFails && asked.fields.value("BIOSSetup") != "true") {
            return internalFault(asked);
        }
        biosSetupArmed = asked.fields.value("BIOSSetup") == "true";
        secureEraseArmed = asked.fields.value("SecureErase") == "true";
        bootSteps.append("Put BIOSSetup=" + asked.fields.value("BIOSSetup"));
        return soapAnswer(QByteArray(amt_names::transfer) + "/PutResponse", asked, bootInstance());
    }

    Answered bootRole(const Message& asked)
    {
        bootSteps.append("Role=" + asked.fields.value("Role") + " of " + asked.bodySelectors.value("InstanceID"));
        roleIsNext = roleIsNext || roleReturns == 0;
        if (eraseArmedMeanwhile) {
            secureEraseArmed = true;
            eraseArmedMeanwhile = false;
        }
        return returned(asked, roleReturns);
    }

    // --- WS-Management ------------------------------------------------------------------------------------------
    Answered answered(const Asked& asked)
    {
        Answered made = answerOf(asked);
        if (!rawInBody.isEmpty() && made.status == 200) {
            made.body.replace("<a:Body>", "<a:Body>" + rawInBody);
        }
        if (saysWhatItIs) {
            made.more.append(QByteArray("Server: ") + amt_names::server);
        }
        return made;
    }

    Answered answerOf(const Asked& asked)
    {
        if (asked.path != "/wsman") {
            return {404, "no such page", "text/plain"};
        }
        const Message message = messageOf(asked.body);
        if (std::optional<Answered> no = signIn(asked)) {
            const bool signedOne = asked.headers.value("authorization").toLower().startsWith("digest ");
            if (no->status == 401 && (signedOne ? closesAfterARefusal : closesAfterAChallenge > 0)) {
                closesAfterAChallenge -= signedOne ? 0 : 1;
                no->keepsItsLine = false;
                no->closesAfterMs = closesAfterMs;
            }
            return troubled(troubles.value("challenge"), std::move(*no), message);
        }
        if (asked.method != "POST") {
            return {405, {}, "text/plain"};
        }
        if (refusesAfterSignIn && message.of != "AMT_GeneralSettings") {
            ++refusedAfterSignIn;
            return challenge(false); // (let in, then said no to: what no engine does, and a client must bear)
        }
        if (!message.read) {
            return fault(message, "InvalidMessageInformationHeader", "The message could not be read", 500);
        }
        const QByteArray of =
            message.what == "Pull" ? m_contexts.value(message.fields.value("EnumerationContext")).first : message.of;
        requests.append({message.what, of});
        const Trouble trouble = troubles.value(message.what + " " + of,
                                               troubles.value(of, troubles.value(message.what, troubles.value("*"))));
        if (trouble.odd) {
            return oddly(*trouble.odd, message);
        }
        Answered made = troubled(trouble, dispatch(message, of), message);
        if (afterEach) {
            afterEach(message.what + " " + of);
        }
        return made;
    }

    Answered troubled(const Trouble& trouble, Answered made, const Message& asked) const
    {
        if (trouble.odd) {
            return oddly(*trouble.odd, asked);
        }
        if (trouble.stalls) {
            made.held = m_gate;
        }
        made.hangUp = made.hangUp || trouble.hangsUp;
        made.afterMs = std::max(made.afterMs, trouble.slowMs);
        return made;
    }

    Answered dispatch(const Message& asked, const QByteArray& of)
    {
        const QByteArray& what = asked.what;
        if (what == "Pull") {
            const QByteArray handed = asked.fields.value("EnumerationContext");
            if (!m_contexts.contains(handed)) {
                return fault(asked, "InvalidEnumerationContext", "The supplied enumeration context is invalid.");
            }
            const qsizetype given = m_contexts.value(handed).second;
            const QList<QByteArray> found = instances(of);
            qsizetype each = std::max<qsizetype>(1, (found.size() + pullsPerList - 1) / std::max(1, pullsPerList));
            // (A Pull that asks for fewer instances than a page holds is given that many: MaxElements, as N6's listing
            // of one instance a page asks.)
            if (const int most = asked.fields.value("MaxElements").toInt(); most > 0) {
                each = std::min<qsizetype>(each, most);
            }
            // (Past its instances, an empty page for each of emptyPagesAfter: one place each.)
            const QList<QByteArray> page = given < found.size() ? found.mid(given, each) : QList<QByteArray>();
            const qsizetype after = given + std::max<qsizetype>(page.size(), 1);
            QByteArray tail = "<e:EndOfSequence/>";
            if (after >= found.size() + emptyPagesAfter) {
                m_contexts.remove(handed);
            } else {
                m_contexts.insert(handed, {of, after});
                tail = "<e:EnumerationContext>" + handed + "</e:EnumerationContext>";
            }
            return soapAnswer(QByteArray(amt_names::enumeration) + "/PullResponse", asked,
                              "<e:PullResponse><e:Items>" + page.join() + "</e:Items>" + tail + "</e:PullResponse>");
        }
        const char* const nowhere = "No route can be determined to reach the destination role defined by the "
                                    "WS-Addressing To.";
        if ((what == "Get" || what == "Enumerate" || of == "IPS_OptInService") && !has(of)) {
            return fault(asked, "DestinationUnreachable", nowhere);
        }
        if (what == "Get") {
            return soapAnswer(QByteArray(amt_names::transfer) + "/GetResponse", asked, instances(of).value(0));
        }
        if (what == "Enumerate") {
            const QByteArray handle = randomHex(4).toUpper() + "-0000-0000-0000-000000000000";
            m_contexts.insert(handle, {of, 0});
            return soapAnswer(QByteArray(amt_names::enumeration) + "/EnumerateResponse", asked,
                              "<e:EnumerateResponse><e:EnumerationContext>" + handle +
                                  "</e:EnumerationContext></e:EnumerateResponse>");
        }
        if (what == "RequestPowerStateChange" && of == "CIM_PowerManagementService") {
            return powerChange(asked);
        }
        if (what == "RequestStateChange" && of == "CIM_KVMRedirectionSAP") {
            return kvmChange(asked);
        }
        if (what == "Put" && of == "AMT_RedirectionService") {
            return listenerPut(asked);
        }
        if (what == "Put" && of == "AMT_BootSettingData") {
            return bootPut(asked);
        }
        if (what == "SetBootConfigRole" && of == "CIM_BootService") {
            return bootRole(asked);
        }
        if (of == "IPS_OptInService" && (what == "StartOptIn" || what == "SendOptInCode" || what == "CancelOptIn")) {
            return optIn(asked);
        }
        return fault(asked, "ActionNotSupported", "The action is not supported by the service.");
    }

    Answered oddly(Odd odd, const Message& asked) const
    {
        const QByteArray soapType = "application/soap+xml; charset=UTF-8";
        switch (odd) {
        case Odd::Html:
            return {200, "<!doctype html><title>Sign in</title><p>Somebody's web page.</p>", "text/html"};
        case Odd::Json:
            return {200, "{\"ok\":true,\"result\":{}}", "application/json"};
        case Odd::Nonsense:
            return {200, "this is not XML <<<", soapType};
        case Odd::Doctype: // (entities in entities: what a reader that expands them is brought down by)
            return {200,
                    QByteArray("<?xml version=\"1.0\" encoding=\"UTF-8\"?><!DOCTYPE a:Envelope [<!ENTITY x "
                               "\"xxxxxxxxxx\"><!ENTITY y \"&x;&x;&x;&x;&x;&x;&x;&x;&x;&x;\">]>") +
                        head().mid(head().indexOf("<a:Envelope")) + "><a:Body>&y;</a:Body></a:Envelope>",
                    soapType};
        case Odd::Utf16: {
            const QString said =
                QString::fromUtf8("<?xml version=\"1.0\" encoding=\"UTF-16\"?><a:Envelope xmlns:a=\"") +
                QString::fromLatin1(amt_names::soap) + QString::fromUtf8("\"><a:Body></a:Body></a:Envelope>");
            QByteArray bytes = QByteArray::fromHex("fffe");
            bytes.append(reinterpret_cast<const char*>(said.utf16()), said.size() * 2);
            return {200, bytes, "application/soap+xml; charset=UTF-16"};
        }
        case Odd::Latin1:
            return {200,
                    QByteArray("<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?>") +
                        head().mid(head().indexOf("<a:Envelope")) + "><a:Body></a:Body></a:Envelope>",
                    soapType};
        case Odd::Huge:
            return {200,
                    head() + "><a:Body><g:Padding>" + QByteArray(qsizetype{3} * 1024 * 1024, 'x') +
                        "</g:Padding></a:Body></a:Envelope>",
                    soapType};
        case Odd::NoBody:
            return {200, head() + "><a:Header></a:Header></a:Envelope>", soapType};
        case Odd::Fault:
            return fault(asked, "AccessDenied", "The sender was not authorized to access the resource.");
        case Odd::FaultOther:
            return internalFault(asked);
        case Odd::Trickle: {
            Answered slow(200, head() + "><a:Body>" + QByteArray(600, ' ') + "</a:Body></a:Envelope>", soapType);
            slow.byteEveryMs = 100;
            return slow;
        }
        case Odd::Dropped: {
            Answered gone;
            gone.hangUp = true;
            return gone;
        }
        case Odd::Bare500:
            return {500, head() + "><a:Body></a:Body></a:Envelope>", soapType};
        case Odd::OtherOutput:
            return soapAnswer(amt_names::uriOf(asked.of) + "/OtherResponse", asked,
                              "<g:Other_OUTPUT xmlns:g=\"" + amt_names::uriOf(asked.of) +
                                  "\"><g:ReturnValue>0</g:ReturnValue></g:Other_OUTPUT>");
        }
        return {500};
    }

    // --- Digest -------------------------------------------------------------------------------------------------
    Answered challenge(bool stale)
    {
        Answered asking(401, {}, "text/html");
        if (basicOnly) {
            asking.more.append("WWW-Authenticate: Basic realm=\"Intel(r) AMT\"");
            return asking;
        }
        QByteArray nonce = repeatsItsNonce && !m_lastNonce.isEmpty() ? m_lastNonce : randomHex(16);
        if (!handsOutAgain.isEmpty()) {
            nonce = std::exchange(handsOutAgain, {});
            m_nonceUsed.remove(nonce);
        }
        m_lastNonce = nonce;
        noncesHandedOut.append(nonce);
        m_nonces.insert(nonce, m_nonces.value(nonce));
        QByteArray said = "WWW-Authenticate: Digest realm=\"" + realm + "\", nonce=\"" + nonce + "\", stale=\"" +
                          flag(stale) + "\", qop=\"auth\"";
        if (algorithm != Algorithm::Md5) {
            said += ", algorithm=" + algorithmName();
        }
        asking.more.append(said);
        return asking;
    }
    // The 401 to a signed request that was refused: a challenge, or none (bareNoes).
    Answered refusal()
    {
        if (bareNoes > 0) {
            --bareNoes;
            return {401, {}, "text/html"};
        }
        return challenge(false);
    }
    QByteArray algorithmName() const
    {
        switch (algorithm) {
        case Algorithm::Md5:
            return "MD5";
        case Algorithm::Md5Sess:
            return "MD5-sess";
        case Algorithm::Sha256:
            return "SHA-256";
        case Algorithm::Sha256Sess:
            return "SHA-256-sess";
        }
        return "MD5";
    }
    static QHash<QByteArray, QByteArray> digestFields(const QByteArray& said)
    {
        static const QRegularExpression field(
            QString::fromLatin1("\\s*([A-Za-z0-9_-]+)\\s*=\\s*(?:\"((?:[^\"\\\\]|\\\\.)*)\"|([^\\s,\"]*))\\s*(?:,|$)"));
        QHash<QByteArray, QByteArray> found;
        const QString text = QString::fromLatin1(said);
        qsizetype at = 0;
        while (at < text.size()) {
            const QRegularExpressionMatch match =
                field.match(text, at, QRegularExpression::NormalMatch, QRegularExpression::AnchorAtOffsetMatchOption);
            if (!match.hasMatch() || match.capturedEnd() <= at) {
                break;
            }
            const QString value = match.capturedStart(2) >= 0 ? match.captured(2) : match.captured(3);
            found.insert(match.captured(1).toLower().toLatin1(), value.toLatin1());
            at = match.capturedEnd();
        }
        return found;
    }
    QByteArray expected(const QHash<QByteArray, QByteArray>& fields, const QByteArray& method) const
    {
        const bool sha = algorithm == Algorithm::Sha256 || algorithm == Algorithm::Sha256Sess;
        const auto hashed = [sha](const QByteArray& text) {
            return QCryptographicHash::hash(text, sha ? QCryptographicHash::Sha256 : QCryptographicHash::Md5).toHex();
        };
        QByteArray first = hashed(fields.value("username") + ':' + fields.value("realm") + ':' + password);
        if (algorithm == Algorithm::Md5Sess || algorithm == Algorithm::Sha256Sess) {
            first = hashed(first + ':' + fields.value("nonce") + ':' + fields.value("cnonce"));
        }
        const QByteArray second = hashed(method + ':' + fields.value("uri"));
        return hashed(first + ':' + fields.value("nonce") + ':' + fields.value("nc") + ':' + fields.value("cnonce") +
                      ':' + fields.value("qop") + ':' + second);
    }

    // The 401 that stands against a question, or nothing where its sign-in is good (as the web's stand-in judges it).
    std::optional<Answered> signIn(const Asked& asked)
    {
        const QByteArray header = asked.headers.value("authorization");
        if (!header.toLower().startsWith("digest ")) {
            ++unsignedAsked;
            if (keepsALineSignedIn && m_signedInLines.contains(asked.line)) {
                return std::nullopt;
            }
            if (unsignedStatus) {
                return Answered(*unsignedStatus, "busy", "text/plain");
            }
            return challenge(false);
        }
        ++signIns;
        const QHash<QByteArray, QByteArray> fields = digestFields(header.mid(7));
        signedWith << fields.value("response") << fields.value("cnonce");
        if (blocked()) {
            ++rejections;
            return refusal(); // (for the block alone, whatever the answer carries)
        }
        const QByteArray nonce = fields.value("nonce");
        // (The algorithm it names is the one offered, in any case; none named is MD5: RFC 7616 section 3.4. T21. One
        // named empty is none of them: R11.)
        const bool itsAlgorithm = fields.contains("algorithm")
                                      ? fields.value("algorithm").toLower() == algorithmName().toLower()
                                      : algorithm == Algorithm::Md5;
        const bool good = fields.value("username") == user && (fields.value("realm") == realm || !checksRealm) &&
                          fields.value("uri") == "/wsman" && fields.value("qop") == "auth" && itsAlgorithm &&
                          fields.value("response") == expected(fields, asked.method);
        if (!good) {
            ++rejections;
            refusedOnce();
            return refusal();
        }
        if (cutIn > 0 && m_nonces.contains(nonce)) {
            --cutIn;
            m_nonces.remove(nonce); // (another client asked just now, and only its nonce is kept)
            challenge(false);
        }
        if (!m_nonces.contains(nonce) || staleOnce || (nonceUses > 0 && m_nonceUsed.value(nonce) >= nonceUses)) {
            staleOnce = false;
            ++stalesSent;
            if (forgetsWithoutSaying) {
                refusedOnce(); // (a plain no, as to a wrong password: the engine counts it alike)
            }
            return challenge(!forgetsWithoutSaying);
        }
        const int count = fields.value("nc").toInt(nullptr, 16);
        if (strictNc && count <= m_nonces.value(nonce)) {
            ++replays;
            refusedOnce();
            return refusal();
        }
        m_nonces.insert(nonce, std::max(m_nonces.value(nonce) + 1, count));
        m_nonceUsed.insert(nonce, m_nonceUsed.value(nonce) + 1);
        m_refusedInARow = 0;
        m_signedInLines.insert(asked.line);
        return std::nullopt;
    }
    // Whether a sign-in is refused for the block alone (blockAfter); a try meanwhile starts the quiet again.
    bool blocked()
    {
        if (!m_blockedSince) {
            return false;
        }
        const qint64 now = blockClockMs.value_or(m_clock.elapsed());
        if (now - *m_blockedSince >= blockQuietMs) {
            m_blockedSince.reset();
            m_refusedInARow = 0;
            return false;
        }
        m_blockedSince = now;
        ++blockedRefusals;
        return true;
    }
    void refusedOnce()
    {
        ++m_refusedInARow;
        if (blockAfter > 0 && m_refusedInARow >= blockAfter) {
            m_blockedSince = blockClockMs.value_or(m_clock.elapsed());
        }
    }

    // --- The redirection port -----------------------------------------------------------------------------------
    struct Line {
        enum class At {
            Start,
            Kinds,
            Name,
            Answer,
            Go,
            Greet,
            Version,
            Security,
            ClientInit,
            Screen,
            SerialStart,
            SerialText,
            Serial,
            SerialEnd,
            Silent,
            Over
        };
        QPointer<QTcpSocket> socket{};
        QByteArray got{};
        At at = At::Start;
        bool serial = false;
        bool busy = false;    // what the engine says at a step is held back or late: nothing more is read meanwhile
        bool counted = false; // a session of it is open (kvmOpen, serialOpen)
        bool sized = false;
        bool pictured = false; // its first picture went (firstPictureApartMs)
        QByteArray nonce{};
        qint64 screenSince = 0;
        int number = 0; // which KVM session (1 the first)
    };

    static std::unique_ptr<QTcpServer> redirectionServer(const std::optional<Tls>& tls)
    {
        if (!tls) {
            return std::make_unique<QTcpServer>();
        }
        auto server = std::make_unique<QSslServer>();
        QSslConfiguration configuration = QSslConfiguration::defaultConfiguration();
        configuration.setLocalCertificateChain(QSslCertificate::fromPath(tls->certificateFile, QSsl::Pem));
        QFile key(tls->keyFile);
        if (key.open(QIODevice::ReadOnly)) {
            configuration.setPrivateKey(QSslKey(key.readAll(), QSsl::Rsa, QSsl::Pem));
        }
        server->setSslConfiguration(configuration);
        return server;
    }

    void takeLines()
    {
        while (QTcpSocket* const socket = m_redirection->nextPendingConnection()) {
            auto line = std::make_shared<Line>();
            line->socket = socket;
            connect(socket, &QTcpSocket::readyRead, this, [this, line] { heard(line); });
            connect(socket, &QTcpSocket::disconnected, this, [this, line] {
                ended(*line);
                line->socket->deleteLater();
            });
            heard(line);
        }
    }

    void ended(Line& line)
    {
        if (!line.counted) {
            return;
        }
        line.counted = false;
        if (line.serial) {
            --serialOpen;
            return;
        }
        --kvmOpen;
        if (m_optIn == 4) {
            m_optIn = 0;
        }
    }

    void heard(const std::shared_ptr<Line>& line)
    {
        if (line->socket == nullptr) {
            return;
        }
        line->got += line->socket->readAll();
        while (!line->busy && line->socket != nullptr && line->socket->state() == QAbstractSocket::ConnectedState &&
               step(line)) {
        }
    }

    static QByteArray take(Line& line, qsizetype count)
    {
        QByteArray first = line.got.left(count);
        line.got.remove(0, count);
        return first;
    }

    // Says `bytes` at the step `when`: at once; only once let go of (stallAt); later (slowAt); or not at all, the line
    // cut (hangUpAt: after what it said before, as an engine's own close comes). Whether the line goes on at once.
    bool say(const std::shared_ptr<Line>& line, Step when, const QByteArray& bytes)
    {
        if (hangUpAt == when) {
            ++hungUp;
            line->socket->disconnectFromHost();
            return false;
        }
        const bool holds = stallAt == when;
        const int later = slowAt == when ? slowMs : 0;
        if (!holds && later <= 0) {
            line->socket->write(bytes);
            return true;
        }
        line->busy = true;
        std::shared_ptr<std::atomic<bool>> gate = holds ? m_gate : nullptr;
        QTimer::singleShot(later, Qt::CoarseTimer, line->socket.data(),
                           [this, line, gate = std::move(gate), bytes] { sayOnceLetGo(line, gate, bytes); });
        return false;
    }
    void sayOnceLetGo(const std::shared_ptr<Line>& line, const std::shared_ptr<std::atomic<bool>>& gate,
                      const QByteArray& bytes)
    {
        if (line->socket == nullptr) {
            return;
        }
        if (gate != nullptr && gate->load()) {
            QTimer::singleShot(10, Qt::CoarseTimer, line->socket.data(),
                               [this, line, gate, bytes] { sayOnceLetGo(line, gate, bytes); });
            return;
        }
        line->socket->write(bytes);
        line->busy = false;
        heard(line);
    }

    // A sign-in message of the client's, whole: its kind and its texts; nothing yet where it has not all come; a kind
    // of -1 where it is none.
    struct SignIn {
        int kind = -1;
        QList<QByteArray> texts{};
    };
    static std::optional<SignIn> signInOf(Line& line)
    {
        if (line.got.size() < 9) {
            return std::nullopt;
        }
        const quint32 length = qFromLittleEndian<quint32>(line.got.constData() + 5);
        if (static_cast<std::uint8_t>(line.got[0]) != 0x13 || length > 1024) {
            return SignIn{};
        }
        if (line.got.size() < 9 + static_cast<qsizetype>(length)) {
            return std::nullopt;
        }
        SignIn made{static_cast<std::uint8_t>(line.got[4]), {}};
        const QByteArray data = line.got.mid(9, length);
        line.got.remove(0, 9 + static_cast<qsizetype>(length));
        for (qsizetype at = 0; at < data.size();) {
            const auto size = static_cast<std::uint8_t>(data[at]);
            made.texts.append(data.mid(at + 1, size));
            at += 1 + size;
        }
        return made;
    }
    static QByteArray signInAnswer(int status, int kind, const QList<QByteArray>& texts)
    {
        QByteArray data;
        for (const QByteArray& text : texts) {
            data.append(static_cast<char>(text.size()));
            data.append(text);
        }
        QByteArray length(4, '\0');
        qToLittleEndian<quint32>(static_cast<quint32>(data.size()), length.data());
        return bytesOf({0x14, status, 0, 0, kind}) + length + data;
    }
    static QByteArray serialMessage(const QByteArray& data)
    {
        QByteArray length(2, '\0');
        qToLittleEndian<quint16>(static_cast<quint16>(data.size()), length.data());
        return bytesOf({0x2A, 0, 0, 0, 1, 0, 0, 0}) + length + data;
    }
    QByteArray serverInit() const
    {
        rfb::tests::Bytes said;
        rfb::tests::be16(said, static_cast<std::uint32_t>(picture.width));
        rfb::tests::be16(said, static_cast<std::uint32_t>(picture.height));
        // (RGB565, little-endian, as a real engine said its screen is.)
        said.insert(said.end(), {16, 16, 0, 1, 0, 31, 0, 63, 0, 31, 11, 5, 0, 0, 0, 0});
        rfb::tests::be32(said, static_cast<std::uint32_t>(screenName.size()));
        return fromBytes(said) + screenName;
    }

    // One step of a line, where what it needs has come: whether to look again at once.
    bool step(const std::shared_ptr<Line>& line)
    {
        Line& on = *line;
        switch (on.at) {
        case Line::At::Start: {
            if (on.got.size() < 8) {
                return false;
            }
            const QByteArray start = take(on, 8);
            if (static_cast<std::uint8_t>(start[0]) != 0x10) {
                on.at = Line::At::Over; // (somebody else's: a browser, a viewer)
                return true;
            }
            ++redirections;
            if (!listener) {
                line->socket->abort(); // (a real engine does not listen then)
                return false;
            }
            if (starting()) {
                ++startsUnanswered; // (no answer while the PC starts)
                on.at = Line::At::Silent;
                return false;
            }
            on.serial = start == amt_names::startSerial();
            if (!on.serial && start != amt_names::startKvm()) {
                on.at = Line::At::Over;
                return true;
            }
            if (!on.serial && kvmOpen > 0 && secondSession) {
                ++sessionsRefused;
                if (*secondSession == Second::Reset) {
                    line->socket->abort();
                    return false;
                }
                on.at = Line::At::Over;
                return say(line, Step::Start, bytesOf({0x11, 2, 0, 0, 1, 0, 12, 0, 0, 0, 0, 0, 0}));
            }
            int status = startStatus.value_or(kvm == Kvm::Enabled || on.serial ? 0 : 1);
            if (!on.serial && status == 0 && needsConsent() && optInState() != 3) {
                status = withoutConsentStatus;
                ++refusedForConsent;
            }
            on.at = status == 0 ? Line::At::Kinds : Line::At::Over;
            return say(line, Step::Start, bytesOf({0x11, status, 0, 0, 1, 0, 12, 0, 0, 0, 0, 0, 0}));
        }
        case Line::At::Kinds: {
            if (on.got.size() < 9) {
                return false;
            }
            const QByteArray query = take(on, 9);
            if (static_cast<std::uint8_t>(query[0]) != 0x13 || query[4] != 0) {
                on.at = Line::At::Over;
                return true;
            }
            QByteArray length(4, '\0');
            qToLittleEndian<quint32>(static_cast<quint32>(authKinds.size()), length.data());
            on.at = Line::At::Name;
            return say(line, Step::Kinds, bytesOf({0x14, 0, 0, 0, 0}) + length + authKinds);
        }
        case Line::At::Name: {
            const std::optional<SignIn> named = signInOf(on);
            if (!named) {
                return false;
            }
            if (named->kind != 4 || named->texts.size() != 8 || !named->texts[1].isEmpty() ||
                !named->texts[2].isEmpty()) {
                on.at = Line::At::Over; // (the first Digest message names the account and where, and nothing else)
                return true;
            }
            on.nonce = randomHex(16);
            noncesHandedOut.append(on.nonce);
            on.at = Line::At::Answer;
            return say(line, Step::Challenge, signInAnswer(1, 4, {redirectionRealm.value_or(realm), on.nonce, "auth"}));
        }
        case Line::At::Answer: {
            const std::optional<SignIn> answer = signInOf(on);
            if (!answer) {
                return false;
            }
            if (answer->kind != 4 || answer->texts.size() != 8) {
                on.at = Line::At::Over;
                return true;
            }
            ++redirectionSignIns;
            const QList<QByteArray>& said = answer->texts; // user, realm, nonce, uri, cnonce, nc, response, qop
            signedWith << said[6] << said[4];
            const auto md5 = [](const QByteArray& text) {
                return QCryptographicHash::hash(text, QCryptographicHash::Md5).toHex();
            };
            const QByteArray first = md5(said[0] + ':' + said[1] + ':' + redirectionPassword.value_or(password));
            const QByteArray wanted = md5(first + ':' + on.nonce + ':' + said[5] + ':' + said[4] + ':' + said[7] + ':' +
                                          md5("POST:" + said[3]));
            const bool good = said[0] == user && said[1] == redirectionRealm.value_or(realm) && said[2] == on.nonce &&
                              said[3] == "/RedirectionService" && said[7] == "auth" && said[6] == wanted;
            const bool isBlocked = blocked();
            if (isBlocked || !good) {
                if (!good) {
                    refusedOnce();
                }
                ++redirectionRejections;
                on.at = Line::At::Over;
                return say(line, Step::Verdict, signInAnswer(1, 4, {}));
            }
            m_refusedInARow = 0;
            on.at = on.serial ? Line::At::SerialStart : Line::At::Go;
            return say(line, Step::Verdict, signInAnswer(0, 4, {}));
        }
        case Line::At::Go: {
            if (on.got.size() < 8) {
                return false;
            }
            if (take(on, 8) != amt_names::kvmGo()) {
                on.at = Line::At::Over;
                return true;
            }
            ++kvmSessions;
            ++kvmOpen;
            on.counted = true;
            on.number = kvmSessions;
            m_itsSessions.append(line->socket);
            if (needsConsent()) {
                m_optIn = 4;
            }
            if (sessionLastsMs > 0) {
                QTimer::singleShot(sessionLastsMs, Qt::CoarseTimer, line->socket.data(), [this, line] {
                    ++sessionsTimedOut;
                    line->socket->disconnectFromHost(); // (the engine's SessionTimeout: the line simply ends)
                });
            }
            on.at = Line::At::Greet;
            return say(line, Step::KvmGoing,
                       (recorded ? bytesOf({0xF0}) : QByteArray()) + bytesOf({0x41, 0, 0, 0, 0, 0, 0, 0}));
        }
        case Line::At::Greet:
            on.at = Line::At::Version;
            return say(line, Step::Greeting, "RFB 004.000\n");
        case Line::At::Version: {
            if (on.got.size() < 12) {
                return false;
            }
            const QByteArray version = take(on, 12);
            clientVersions.append(version);
            if (version != "RFB 003.008\n") {
                on.at = Line::At::Over;
                return true;
            }
            line->socket->write(fromBytes(rfb::tests::securityTypes({1, 128})));
            on.at = Line::At::Security;
            return true;
        }
        case Line::At::Security: {
            if (on.got.isEmpty()) {
                return false;
            }
            if (take(on, 1) != QByteArray(1, '\x01')) {
                line->socket->write(
                    fromBytes(rfb::tests::join({rfb::tests::word(1), rfb::tests::reason("None only")})));
                on.at = Line::At::Over;
                return true;
            }
            line->socket->write(fromBytes(rfb::tests::word(0)));
            on.at = Line::At::ClientInit;
            return true;
        }
        case Line::At::ClientInit:
            if (on.got.isEmpty()) {
                return false;
            }
            take(on, 1);
            line->socket->write(serverInit());
            on.screenSince = m_clock.elapsed();
            on.at = Line::At::Screen;
            return true;
        case Line::At::Screen:
            return screen(line);
        case Line::At::SerialStart: {
            if (on.got.size() < 24) {
                return false;
            }
            if (static_cast<std::uint8_t>(take(on, 24)[0]) != 0x20) {
                on.at = Line::At::Over;
                return true;
            }
            const QByteArray answer = (serialRecorded ? bytesOf({0xF0}) : QByteArray()) +
                                      bytesOf({0x21, serialStatus, 0,    0, 1, 0, 0,    0,    1, 0, 0x10, 0x01,
                                               0x00, 0x20,         0x01, 0, 0, 0, 0x57, 0x01, 0, 0, 0});
            if (serialStatus != 0) {
                on.at = Line::At::Over;
            } else {
                ++serialSessions;
                ++serialOpen;
                on.counted = true;
                on.at = Line::At::SerialText;
            }
            return say(line, Step::SerialStart, answer);
        }
        case Line::At::SerialText:
            serialWrites(line);
            on.at = Line::At::Serial;
            return true;
        case Line::At::Serial:
            return consoleStep(line);
        case Line::At::SerialEnd:
            if (on.got.size() < 4) {
                return false;
            }
            if (static_cast<std::uint8_t>(take(on, 4)[0]) == 0x12) {
                ++serialEnded;
            }
            on.at = Line::At::Over;
            return true;
        case Line::At::Silent:
            on.got.clear();
            return false;
        case Line::At::Over:
            line->socket->disconnectFromHost();
            return false;
        }
        return false;
    }

    bool screen(const std::shared_ptr<Line>& line)
    {
        Line& on = *line;
        if (on.got.isEmpty()) {
            return false;
        }
        const auto* const bytes = reinterpret_cast<const uchar*>(on.got.constData());
        switch (bytes[0]) {
        case 0: { // SetPixelFormat
            if (on.got.size() < 20) {
                return false;
            }
            const int bits = bytes[4];
            take(on, 20);
            pixelBits.append(bits);
            if (bits != takesBits) {
                ++resets; // (a real engine reset the line at 32 bits a pixel)
                line->socket->abort();
                return false;
            }
            return true;
        }
        case 2: { // SetEncodings
            if (on.got.size() < 4) {
                return false;
            }
            const qsizetype count = qFromBigEndian<quint16>(bytes + 2);
            if (on.got.size() < 4 + 4 * count) {
                return false;
            }
            for (qsizetype at = 0; at < count; ++at) {
                encodingsSaid.append(static_cast<std::int32_t>(qFromBigEndian<quint32>(bytes + 4 + 4 * at)));
            }
            take(on, 4 + 4 * count);
            return true;
        }
        case 3: { // FramebufferUpdateRequest
            if (on.got.size() < 10) {
                return false;
            }
            const bool incremental = bytes[1] != 0;
            const bool aPixel =
                !incremental && qFromBigEndian<quint16>(bytes + 6) == 1 && qFromBigEndian<quint16>(bytes + 8) == 1;
            wire.push_back(rfb::tests::inWords(on.number, {reinterpret_cast<const std::uint8_t*>(bytes), 10}));
            take(on, 10);
            ++updateRequests;
            QByteArray out;
            if (bellFirst && updateRequests == 1) {
                out += bytesOf({2});
            }
            if (sizeFirst && !on.sized) {
                on.sized = true;
                out += fromBytes(rfb::tests::update({rfb::tests::desktopSizeRect(picture.width, picture.height)}));
            } else if (pixelForAPixel && aPixel) {
                out += fromBytes(
                    rfb::tests::update({rfb::tests::raw565Rect(0, 0, rfb::tests::part(picture, 0, 0, 1, 1))}));
            } else if (firstPictureApartMs > 0 && !on.pictured && (!incremental || answersChanges)) {
                // (Its client asks for nothing more before that update is whole: nothing goes between the two writes.)
                on.pictured = true;
                const QByteArray update = fromBytes(
                    pictureEndsApart ? rfb::tests::update({rfb::tests::raw565Rect(0, 0, picture),
                                                           rfb::tests::raw565Rect(0, 0, rfb::tests::Picture{})})
                                     : rfb::tests::update({rfb::tests::raw565Rect(0, 0, picture)}));
                // (The empty rectangle's head; or half of the rows, at two bytes a pixel.)
                const qsizetype rest = pictureEndsApart ? 12 : qsizetype{picture.width} * picture.height;
                line->socket->write(out + update.first(update.size() - rest));
                const auto send = [this, line, last = update.last(rest)] {
                    if (line->socket == nullptr) {
                        return;
                    }
                    line->socket->write(last);
                    ++picturesEnded;
                };
                if (holdsPictureEnd) {
                    m_heldPictureEnd = send;
                    pictureEndHeld = true;
                } else {
                    QTimer::singleShot(firstPictureApartMs, Qt::CoarseTimer, line->socket.data(), send);
                }
                return true;
            } else if (!incremental || answersChanges) {
                out += fromBytes(rfb::tests::update({rfb::tests::raw565Rect(0, 0, picture)}));
            }
            line->socket->write(out);
            return true;
        }
        case 4: { // KeyEvent
            if (on.got.size() < 8) {
                return false;
            }
            const Key key{qFromBigEndian<quint32>(bytes + 4), bytes[1] != 0};
            const std::string said = rfb::tests::inWords(on.number, {reinterpret_cast<const std::uint8_t*>(bytes), 8});
            take(on, 8);
            if (m_clock.elapsed() - on.screenSince < dropsKeysForMs) {
                ++keysDropped; // (keys within moments of the handshake are lost on a real engine)
            } else {
                keys.append(key);
                wire.push_back(said);
            }
            return true;
        }
        case 5: { // PointerEvent
            if (on.got.size() < 6) {
                return false;
            }
            wire.push_back(rfb::tests::inWords(on.number, {reinterpret_cast<const std::uint8_t*>(bytes), 6}));
            pointers.append({qFromBigEndian<quint16>(bytes + 2), qFromBigEndian<quint16>(bytes + 4), bytes[1]});
            take(on, 6);
            return true;
        }
        case 6: { // ClientCutText
            if (on.got.size() < 8) {
                return false;
            }
            const quint32 length = qFromBigEndian<quint32>(bytes + 4);
            if (length > 65536) {
                line->socket->abort();
                return false;
            }
            if (on.got.size() < 8 + static_cast<qsizetype>(length)) {
                return false;
            }
            take(on, 8 + static_cast<qsizetype>(length));
            return true;
        }
        default:
            line->socket->abort();
            return false;
        }
    }

    void serialWrites(const std::shared_ptr<Line>& line)
    {
        QByteArray out;
        for (const QByteArray& piece : serialText) {
            out += serialMessage(piece);
        }
        switch (serialOdd) {
        case SerialOdd::Nonsense:
            out += bytesOf({0x77, 0, 0, 0, 0, 0, 0, 0});
            break;
        case SerialOdd::Huge:
            out += bytesOf({0x2A, 0, 0, 0, 1, 0, 0, 0, 0xFF, 0xFF}) + QByteArray(1000, 'x');
            break;
        case SerialOdd::Ends:
            out += bytesOf({0x23, 0, 0, 0, 1, 0, 0, 0});
            break;
        case SerialOdd::Flood: {
            // (The line's own, and gone with it.)
            auto* const flood = new QTimer(line->socket.data()); // NOLINT(cppcoreguidelines-owning-memory)
            flood->setTimerType(Qt::CoarseTimer);
            flood->setInterval(20);
            connect(flood, &QTimer::timeout, line->socket.data(), [line] {
                if (line->socket->bytesToWrite() < qint64{1024} * 1024) {
                    QByteArray many;
                    for (int each = 0; each < 200; ++each) {
                        many += serialMessage(QByteArray(200, 'y'));
                    }
                    line->socket->write(many);
                }
            });
            flood->start();
            break;
        }
        case SerialOdd::None:
        case SerialOdd::Silent:
            break;
        }
        line->socket->write(out);
    }

    bool consoleStep(const std::shared_ptr<Line>& line)
    {
        Line& on = *line;
        if (on.got.size() < 8) {
            return false;
        }
        switch (static_cast<std::uint8_t>(on.got[0])) {
        case 0x24: { // a ping
            const QByteArray ping = take(on, 8);
            ++serialPings;
            if (serialOdd != SerialOdd::Silent) {
                line->socket->write(bytesOf({0x25}) + ping.mid(1));
            }
            return true;
        }
        case 0x28: { // text to the PC (the program never sends any)
            if (on.got.size() < 10) {
                return false;
            }
            const quint16 length = qFromLittleEndian<quint16>(on.got.constData() + 8);
            if (on.got.size() < 10 + qsizetype{length}) {
                return false;
            }
            serialToPc.append(on.got.mid(10, length));
            take(on, 10 + qsizetype{length});
            return true;
        }
        case 0x22: { // the end of the console
            const QByteArray end = take(on, 8);
            line->socket->write(bytesOf({0x23}) + end.mid(1));
            on.at = Line::At::SerialEnd;
            return true;
        }
        default:
            on.at = Line::At::Over;
            return true;
        }
    }

    bool m_encrypted = false;
    bool m_listening = false;
    quint16 m_port = 0;
    QElapsedTimer m_clock;
    QList<QPointer<QTcpSocket>> m_itsSessions; // the lines of its KVM sessions (endsItsSessions)
    std::shared_ptr<std::atomic<bool>> m_gate;
    std::function<void()> m_heldPictureEnd; // (holdsPictureEnd)
    std::unique_ptr<QTcpServer> m_redirection;
    QHash<QByteArray, int> m_nonces; // each nonce given, and the highest count seen with it
    QHash<QByteArray, int> m_nonceUsed;
    QByteArray m_lastNonce; // the nonce the last challenge handed out (repeatsItsNonce)
    QHash<QByteArray, std::pair<QByteArray, qsizetype>> m_contexts; // an enumeration's class and how far it was pulled
    int m_refusedInARow = 0;
    std::optional<qint64> m_blockedSince;
    std::optional<std::pair<qint64, int>> m_powerLater; // the power the PC is seen in from then on
    std::optional<qint64> m_shuttingUntil;
    std::optional<qint64> m_cameOnAt;
    int m_readsForSomeone = 0;
    int m_readsForLease = 0;
    QSet<int> m_signedInLines; // the lines a signed question was let in on (keepsALineSignedIn)
    int m_optIn = 0;
    QByteArray m_code;
    qint64 m_codeSince = 0;
};

// A question of the test's own, unsigned, to the stand-in's WS-Management, answered: by then the stand-in has counted
// what came to it before (one more unsignedAsked, and one more in stand->asked: the test's). The positive event a check
// that nothing more was asked waits for, as no wait of a fixed time can be one (L5).
inline bool heardOursAfter(const AmtByHand& engine)
{
    QNetworkAccessManager network;
    network.setProxy(QNetworkProxy::NoProxy);
    QNetworkRequest request(QUrl(engine.address() + QStringLiteral("/wsman")));
    request.setHeader(QNetworkRequest::ContentTypeHeader, QByteArray("application/soap+xml; charset=utf-8"));
    QNetworkReply* const reply = network.post(request, QByteArray("<a/>"));
    reply->ignoreSslErrors(); // (the stand-in's own test certificate, on this PC's loopback address)
    const bool answered = QTest::qWaitFor([reply] { return reply->isFinished(); }, 10'000);
    delete reply; // NOLINT(cppcoreguidelines-owning-memory)
    return answered;
}

} // namespace qkvm::core::testing
