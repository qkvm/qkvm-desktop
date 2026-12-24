#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QHostAddress>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <qkvm/base/result.h>
#include <qkvm/core/amt_device.h>
#include <qkvm/core/amt_identity.h>
#include <qkvm/core/discovery.h>
#include <qkvm/core/kvm_adding.h>
#include <qkvm/core/kvm_editing.h>
#include <qkvm/core/kvm_probe.h>
#include <qkvm/core/kvm_times.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/server_types.h>
#include <qkvm/core/tls.h>

#include "amt_by_hand.h"
#include "held_in_the_clear.h"
#include "jetkvm_by_hand.h"
#include "memory_secrets.h"
#include "stand_in.h"

// A PC with Intel AMT put on this PC's own wall, changed there and found by a search (docs/amt-design.md section 5,
// step 4): its engine asked what it is with no password, at its TLS port or at its plain one by the web's rule (the
// web's amt.detect, at_its_port and discover; added the plain way only where http:// was typed, P1), and signed in to
// once, which tells which PC it is; against the stand-in engine (amt_by_hand.h) with each fault the step names (not an
// engine, TLS refused or failing its handshake, no number), on this PC's loopback address only.
using namespace Qt::StringLiterals;
using namespace qkvm;
using core::AmtIdentity;
using core::Discovery;
using core::KvmAdding;
using core::KvmEditing;
using core::KvmProbe;
using core::LocalWall;
using core::OwnKvm;
using core::testing::AmtByHand;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::HandshakeFails;
using core::testing::MemorySecrets;
using core::testing::savedFor;
using core::testing::StandIn;
using Kind = core::KvmProbe::Kind;

namespace {

// The stand-in's PC by the number it gives (its PlatformGUID), as the web makes it (own_number); and the PC that has
// its address after a new lease (AmtByHand::Lease).
constexpr const char* itsPc = "amt:a9cb0a06b098ed28c40ac5d008ea80c6";
constexpr const char* anotherPc = "amt:d7c0cbcfa1bcd49742fe55cae8943d03";
constexpr const char* anotherGuid = "99887766554433221100FFEEDDCCBBAA";

// What every one of Add's words of a PC that answers over plain HTTP says that gives away (the second security review
// of 0.3.0, 3-C1: not its screen and keys alone, but whatever its account may do there, and a weak password worked
// out from what is seen on the way; test_amt_device pins it).
QString givenAway()
{
    return u"Over plain HTTP, anything on the way can make its engine do whatever its account may (switch the PC on or "
           "off, change how it starts, change the engine's own accounts), type into its screen while that is open, "
           "and work out a weak password from what it sees."_s;
}

core::testing::Tls tls(const char* name)
{
    const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
    return {folder + QLatin1StringView(name) + u".crt"_s, folder + QLatin1StringView(name) + u".key"_s};
}

QByteArray sha256Of(const char* name)
{
    return StandIn::certificateIn(tls(name).certificateFile).digest(QCryptographicHash::Sha256);
}

// While one of these is there, the program's lines trust what these makers of certificates signed, as they trust what
// the makers that Windows knows signed (as test_kvm_adding's).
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

// A port of this PC's loopback address where nothing listens, for as long as this program runs: one Windows chose,
// bound by this program alone (DontShareAddress, Windows' SO_EXCLUSIVEADDRUSE) and never listened at. A line called
// there is refused, as at any port where nothing is (once Windows has tried again: probeRoomMs below), and no listener
// at 127.0.0.1 can take the port meanwhile, in this program or another. (A4: one chosen and let go of again could be
// taken before the line called, by any listener at a port Windows did not choose, as the stand-in engine's redirection
// port two above its own, in another test program on the same machine; and the TLS port of an engine typed http://
// would then let a line in.) 0 where Windows binds none: nothing is there to ask.
quint16 nobodyListens()
{
    auto held = std::make_unique<QTcpSocket>();
    if (!held->bind(QHostAddress(QHostAddress::LocalHost), 0, QAbstractSocket::DontShareAddress)) {
        return 0;
    }
    const quint16 port = held->localPort();
    held.release()->setParent(QCoreApplication::instance()); // (held by the application, and closed with it)
    return port;
}

// How long Windows takes, now, to say that a line called to a port of this PC where nothing listens is refused (it
// calls again, twice, first: probeRoomMs below); -1 where it is not refused.
qint64 refusalTakesMs()
{
    QTcpSocket held;
    if (!held.bind(QHostAddress(QHostAddress::LocalHost), 0, QAbstractSocket::DontShareAddress)) {
        return -1;
    }
    QTcpSocket caller;
    QElapsedTimer took;
    took.start();
    caller.connectToHost(QHostAddress(QHostAddress::LocalHost), held.localPort());
    if (caller.waitForConnected(20'000) || caller.error() != QAbstractSocket::ConnectionRefusedError) {
        return -1;
    }
    return took.elapsed();
}

// What answers at an address and is no engine (and no KVM): a page, whatever is asked of it.
Answered asAPage(const Asked&)
{
    return {200, "<!doctype html><html><body><h1>Sign in</h1></body></html>"_ba, "text/html"_ba};
}

// The times a real KVM is given, made short, as test_kvm_adding has them.
core::KvmdDevice::Pace quickDriver()
{
    core::KvmdDevice::Pace pace;
    pace.connectWithinMs = 5000;
    pace.quietMs = 5000;
    pace.transferMs = 5000;
    pace.holdMs = 400;
    pace.longestHoldMs = 1600;
    pace.freshMs = 200;
    pace.firstContactMs = 400;
    pace.patienceMs = 400;
    return pace;
}

// This PC's own wall for one test: its settings in a folder that goes with the test, its secrets in memory.
struct OwnWall {
    OwnWall() : settings(folder.filePath(u"settings.json"_s)), wall(settings, secrets, quickDriver()) {}

    QTemporaryDir folder;
    core::Settings settings;
    MemorySecrets secrets;
    LocalWall wall;
};

// This PC's own wall with one PC's card on it as a wall file brings it (N1): over plain HTTP at `engine`'s address,
// signed in to as its "admin" with the password "secret" kept for it, and no number for its PC. So it knows none and is
// held to no certificate (T24). `written`: whether its settings were written before the wall read them.
struct WallOfAnUnboundCard {
    explicit WallOfAnUnboundCard(const AmtByHand& engine)
    {
        const QString file = folder.filePath(u"settings.json"_s);
        QJsonObject pc;
        pc.insert(u"id"_s, u"0d0a0003"_s);
        pc.insert(u"kind"_s, u"amt"_s);
        pc.insert(u"name"_s, u"Lab PC"_s);
        pc.insert(u"address"_s, engine.address());
        pc.insert(u"user"_s, u"admin"_s);
        pc.insert(u"group"_s, QString());
        pc.insert(u"known_by_certificate"_s, false);
        pc.insert(u"certificate"_s, QString());
        pc.insert(u"machine"_s, QString());
        pc.insert(u"number"_s, QString());
        pc.insert(u"secret_kept"_s, true);
        pc.insert(u"asked"_s, true);
        QFile settingsFile(file);
        written = settingsFile.open(QIODevice::WriteOnly) &&
                  settingsFile.write(QJsonDocument(QJsonObject{{u"kvms"_s, QJsonArray{pc}}}).toJson()) > 0;
        settingsFile.close();
        secrets.all.insert(u"kvm:0d0a0003"_s, "QKVM-KVM-2\n" + engine.address().toUtf8() + "\nnone\nsecret");
        settings = std::make_unique<core::Settings>(file);
        wall = std::make_unique<LocalWall>(*settings, secrets, quickDriver());
    }

    QTemporaryDir folder;
    MemorySecrets secrets;
    bool written = false;
    std::unique_ptr<core::Settings> settings;
    std::unique_ptr<LocalWall> wall;
};

// This PC's own wall whose settings keep beside it an entry this build does not read at `address`: a PC with Intel AMT
// of a view it does not know, as a later build may write one (T33).
struct WallKeepingAside {
    explicit WallKeepingAside(const QString& address)
    {
        const QString file = folder.filePath(u"settings.json"_s);
        QJsonObject pc;
        pc.insert(u"id"_s, u"0d0a0009"_s);
        pc.insert(u"kind"_s, u"amt"_s);
        pc.insert(u"name"_s, u"Lab PC"_s);
        pc.insert(u"address"_s, address);
        pc.insert(u"user"_s, u"admin"_s);
        pc.insert(u"secret_kept"_s, true);
        pc.insert(u"amt_view"_s, u"split"_s);
        QFile settingsFile(file);
        written = settingsFile.open(QIODevice::WriteOnly) &&
                  settingsFile.write(QJsonDocument(QJsonObject{{u"kvms"_s, QJsonArray{pc}}}).toJson()) > 0;
        settingsFile.close();
        settings = std::make_unique<core::Settings>(file);
        wall = std::make_unique<LocalWall>(*settings, secrets, quickDriver());
    }

    QTemporaryDir folder;
    MemorySecrets secrets;
    bool written = false;
    std::unique_ptr<core::Settings> settings;
    std::unique_ptr<LocalWall> wall;
};

// How long the probe of a test waits for a line to be let in, or refused: Windows says that a line is refused only
// after it has called again, twice, 2 s after the call on one PC and 4.1 s on a test machine, every time (A4: the 4.5 s
// of the program's own probe, kvm::letInWithinMs, left that machine 0.4 s; behind a load it was out first now and then,
// the question was given up, and the TLS port of nobody beside an engine typed http:// was told as one that "did not
// answer in time", plain_only, in rows that need it refused). Room enough for that on a loaded machine, and within the
// 30 s an adding is given here (addedBy) and the 20 s an engine's question alone (engineAt). (No row here asks where a
// line is neither let in nor refused, and waits for the probe to give up on it: the silent address of a name, Y3, is
// passed over once the next one answers.)
constexpr int probeRoomMs = 15'000;

// The program's probe, with room to hear a refusal (probeRoomMs): every probe of this program's rows.
KvmProbe::Pace probeWithRoom()
{
    KvmProbe::Pace pace;
    pace.connectWithinMs = probeRoomMs;
    return pace;
}

// The program's probe, with room to hear a refusal (probeWithRoom), and an engine's two ports where a test's stand-ins
// are (nothing listens where none is named).
KvmAdding::Pace pacedFor(std::optional<quint16> tlsPort, std::optional<quint16> plainPort)
{
    KvmAdding::Pace pace;
    pace.probe = probeWithRoom();
    pace.driver = quickDriver();
    pace.enginePorts.tls = tlsPort.value_or(nobodyListens());
    pace.enginePorts.plain = plainPort.value_or(nobodyListens());
    return pace;
}

KvmAdding::Typed typedAt(const QString& address, const QString& password = u"secret"_s)
{
    KvmAdding::Typed typed;
    typed.address = address;
    typed.password = password;
    return typed;
}

base::Result<KvmAdding::Added> addedBy(KvmAdding& adding, const KvmAdding::Typed& typed)
{
    QList<base::Result<KvmAdding::Added>> told;
    adding.add(typed, [&told](const base::Result<KvmAdding::Added>& result) { told.append(result); });
    // (Either a failure of the test itself, whatever refusal it goes on to accept: 030c-3-F6.)
    if (!told.isEmpty()) {
        QTest::qFail("The result was handed over before add() had come back.", __FILE__, __LINE__);
        return base::Error{"at_once", "The result was handed over before add() had come back."};
    }
    if (!QTest::qWaitFor([&told] { return !told.isEmpty(); }, 30000)) {
        QTest::qFail("The adding never ended.", __FILE__, __LINE__);
        return base::Error{"never", "The adding never ended."};
    }
    return told.constFirst();
}

base::Result<KvmEditing::Changed> changedBy(KvmEditing& editing, const QString& id, const KvmEditing::Typed& typed)
{
    QList<KvmEditing::Outcome> told;
    editing.change(id, typed, [&told](const KvmEditing::Outcome& outcome) { told.append(outcome); });
    if (!told.isEmpty()) {
        QTest::qFail("The result was handed over before change() had come back.", __FILE__, __LINE__);
        return base::Error{"at_once", "The result was handed over before change() had come back."};
    }
    if (!QTest::qWaitFor([&told] { return !told.isEmpty(); }, 30000)) {
        QTest::qFail("The change never ended.", __FILE__, __LINE__);
        return base::Error{"never", "The change never ended."};
    }
    return told.constFirst().result;
}

std::string codeOf(const base::Result<KvmAdding::Added>& result)
{
    return result.ok() ? std::string("(added)") : result.error().code;
}

KvmProbe::Found foundAs(Kind kind, bool nothingListens = false, const QByteArray& shown = {})
{
    KvmProbe::Found found;
    found.kind = kind;
    found.nothingListens = nothingListens;
    found.shown = shown;
    return found;
}

// Asks an engine's question alone, with room to hear a refusal (probeWithRoom), and hands over what came of it.
std::optional<KvmProbe::Found> engineAt(const QUrl& address)
{
    KvmProbe probe(probeWithRoom());
    std::optional<KvmProbe::Found> came;
    probe.askForAnEngine(address, [&came](const KvmProbe::Found& found) { came = found; });
    if (!QTest::qWaitFor([&came] { return came.has_value(); }, 20000)) {
        return std::nullopt;
    }
    return came;
}

// Whether nothing but questions with no password went to an engine: none signed, every one a GET.
bool heardNoPassword(const AmtByHand& engine)
{
    return engine.signIns == 0 && engine.requests.isEmpty() &&
           std::ranges::all_of(engine.stand->asked, [](const Asked& one) {
               return one.method == "GET" && one.body.isEmpty() && !one.headers.contains("authorization");
           });
}

// How often an engine was asked its question (GET /wsman, no password); a sign-in's first question, the POST that
// draws its challenge, is not that.
qsizetype questionsAsked(const AmtByHand& engine)
{
    return std::ranges::count_if(engine.stand->asked,
                                 [](const Asked& one) { return one.method == "GET" && one.path == "/wsman"; });
}

// A search's probes, made up: every family's question answered "nothing", and each engine place as a test says.
struct Seam {
    QHash<QString, KvmProbe::Found> atEngines;
    QStringList engineAsked;
    // What an engine's TLS port says when a search asks it once more (L1), and where that was asked.
    KvmProbe::Found atTlsAgain;
    QStringList askedAgain;

    Discovery::Probe families()
    {
        return [](const QUrl&, QObject*, const std::function<void(KvmProbe::Found)>& done) {
            done(foundAs(Kind::Nothing, true));
        };
    }
    Discovery::Probe engines()
    {
        return [this](const QUrl& place, QObject*, const std::function<void(KvmProbe::Found)>& done) {
            const QString at = place.toString(QUrl::FullyEncoded);
            engineAsked.append(at);
            done(atEngines.value(at, foundAs(Kind::Nothing, true)));
        };
    }
    Discovery::Probe again()
    {
        return [this](const QUrl& place, QObject*, const std::function<void(KvmProbe::Found)>& done) {
            askedAgain.append(place.toString(QUrl::FullyEncoded));
            done(atTlsAgain);
        };
    }
};

} // namespace

class TestAmtAdding : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // The probe chooses Windows' own TLS, which is refused once TLS is in use: one is made before anything else
        // touches TLS (the stand-ins do).
        const core::KvmProbe firstProbe;
        QVERIFY(core::useWindowsOwnTls());
    }

    // A4: the port where nothing listens, on which every refusal of the plain way beside a TLS port of nobody rests,
    // stays so while the program runs: nothing can come to listen there (a stand-in at a port of its own choosing, in
    // this program or another), and a line called there is refused, in less than half the time the probe of a test
    // waits for a line to be let in: room for a loaded machine.
    void aPortWhereNobodyListensStaysSoAndRefusesWithRoom()
    {
        const quint16 port = nobodyListens();
        QVERIFY(port != 0);
        QTcpServer comes;
        QVERIFY2(!comes.listen(QHostAddress::LocalHost, port), "something came to listen at the port of nobody");
        const int waits = pacedFor(port, port).probe.connectWithinMs;
        QTcpSocket line;
        bool told = false;
        QObject::connect(&line, &QAbstractSocket::errorOccurred, &line, [&told] { told = true; });
        QElapsedTimer clock;
        clock.start();
        line.connectToHost(QHostAddress(QHostAddress::LocalHost), port);
        QVERIFY2(QTest::qWaitFor([&told] { return told; }, 2 * probeRoomMs), "no word on the line");
        const qint64 refusedAfterMs = clock.elapsed();
        QCOMPARE(line.error(), QAbstractSocket::ConnectionRefusedError);
        const QString said = u"refused after %1 ms, where the probe waits %2 ms"_s.arg(refusedAfterMs).arg(waits);
        QVERIFY2(refusedAfterMs * 2 < waits, qPrintable(said));
    }

    // --- Where an engine is asked, and which way it is taken (the web's rules, asking nothing) --------------------

    void whereAnEngineIsAskedIsTheWebs_data()
    {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<bool>("portTyped");
        QTest::addColumn<QString>("places");    // where its engine is asked, in that order
        QTest::addColumn<QString>("atItsPort"); // where a card's address is, typed so in the Edit box
        QTest::newRow("a name") << u"pc-3.lan"_s << false << u"https://pc-3.lan:16993 http://pc-3.lan:16992"_s
                                << u"https://pc-3.lan:16993"_s;
        QTest::newRow("plain typed") << u"http://pc-3.lan"_s << false
                                     << u"https://pc-3.lan:16993 http://pc-3.lan:16992"_s << u"http://pc-3.lan:16992"_s;
        QTest::newRow("an address") << u" 192.0.2.31/"_s << false
                                    << u"https://192.0.2.31:16993 http://192.0.2.31:16992"_s
                                    << u"https://192.0.2.31:16993"_s;
        QTest::newRow("IPv6") << u"[fd00::31]"_s << false << u"https://[fd00::31]:16993 http://[fd00::31]:16992"_s
                              << u"https://[fd00::31]:16993"_s;
        // A port typed: there alone, and kept, 443 too (the web's "https://pc-3.invalid:443").
        QTest::newRow("its plain port") << u"pc-3.lan:16992"_s << true << u"https://pc-3.lan:16992"_s
                                        << u"https://pc-3.lan:16992"_s;
        QTest::newRow("443 typed") << u"https://pc-3.lan:443"_s << true << u"https://pc-3.lan"_s
                                   << u"https://pc-3.lan"_s;
        QTest::newRow("IPv6 and a port") << u"http://[fd00::31]:16992"_s << true << u"http://[fd00::31]:16992"_s
                                         << u"http://[fd00::31]:16992"_s;
        // What only looks like a port: behind a path, or nothing behind the colon.
        QTest::newRow("a colon in the path")
            << u"pc-3.lan/a:1"_s << false << u"https://pc-3.lan:16993 http://pc-3.lan:16992"_s
            << u"https://pc-3.lan:16993"_s;
    }

    void whereAnEngineIsAskedIsTheWebs()
    {
        QFETCH(QString, typed);
        QFETCH(bool, portTyped);
        QFETCH(QString, places);
        QFETCH(QString, atItsPort);
        QCOMPARE(core::kvm::portWasTyped(typed), portTyped);
        const base::Result<QUrl> address = core::kvm::addressFrom(typed);
        QVERIFY(address.ok());
        QStringList asked;
        for (const QUrl& place : core::kvm::enginePlacesOf(address.value(), portTyped)) {
            asked.append(place.toString(QUrl::FullyEncoded));
        }
        QCOMPARE(asked.join(u' '), places);
        QCOMPARE(core::kvm::atItsPort(address.value(), portTyped).toString(QUrl::FullyEncoded), atItsPort);
        // (And the ports a test names.)
        if (!portTyped) {
            const QList<QUrl> ours = core::kvm::enginePlacesOf(address.value(), false, {7001, 7002});
            QCOMPARE(ours.size(), 2);
            QCOMPARE(ours.at(0).port(), 7001);
            QCOMPARE(ours.at(1).port(), 7002);
        }
        QCOMPARE(core::kvm::portWasTyped(u"pc-3.lan:"_s), false);
    }

    void whichWayAnEngineIsTakenIsTheWebs_data()
    {
        QTest::addColumn<int>("overTls");
        QTest::addColumn<bool>("nothingListensThere");
        QTest::addColumn<int>("plain");
        QTest::addColumn<int>("typed");     // a SchemeTyped: what was typed before the address
        QTest::addColumn<QString>("taken"); // the place, "none", or a refusal's code and sentence
        const auto kind = [](Kind one) { return static_cast<int>(one); };
        using Typed = core::kvm::SchemeTyped;
        const int neither = static_cast<int>(Typed::Neither);
        const int https = static_cast<int>(Typed::Https);
        const int http = static_cast<int>(Typed::Http);
        const QString secure = u"https://pc-3.lan:16993"_s;
        const QString plainOne = u"http://pc-3.lan:16992"_s;
        // (2-N5: every one of the plain way's words says what it gives away, as P1's; 3-C1: whatever its account may
        // do there.)
        const QString typeIt = u"plain_only: Nothing answers over TLS at this address, but an Intel AMT machine "
                               "answers over plain HTTP. "_s +
                               givenAway() + u" To add it that way, type http://pc-3.lan:16992"_s;
        const QString tryAgain =
            u"plain_only: An Intel AMT machine answers over plain HTTP at this address, and "
            "something on its TLS port did not answer in time or did not finish a TLS handshake. "_s +
            givenAway() + u" To add it the plain way, type http://pc-3.lan:16992; for TLS, try again."_s;
        // (P1: the plain way is the person's to type, also where nothing listens on its TLS port.)
        const QString notByItself = u"plain_only: Nothing answers over TLS at this address, but an Intel AMT machine "
                                    "answers over plain HTTP. "_s +
                                    givenAway() + u" To add it that way, type http://pc-3.lan:16992"_s;
        // (030c-3-F5: what answers over TLS there and is no engine, a gateway's page, is said as that.)
        const QString noEngine = u"plain_only: An Intel AMT machine answers over plain HTTP at this address, and what "
                                 "answers on its TLS port is not an Intel AMT engine. "_s +
                                 givenAway() + u" To add it the plain way, type http://pc-3.lan:16992"_s;
        const QString noEngineTyped = u"plain_only: What answers over TLS at this address is not an Intel AMT engine, "
                                      "but an Intel AMT machine answers over plain HTTP. "_s +
                                      givenAway() + u" To add it that way, type http://pc-3.lan:16992"_s;
        QTest::newRow("over TLS") << kind(Kind::Amt) << false << kind(Kind::Amt) << neither << secure;
        QTest::newRow("over TLS, http typed") << kind(Kind::Amt) << false << kind(Kind::Amt) << http << secure;
        QTest::newRow("over TLS alone") << kind(Kind::Amt) << false << kind(Kind::Nothing) << neither << secure;
        QTest::newRow("plain, its TLS port refused")
            << kind(Kind::Nothing) << true << kind(Kind::Amt) << neither << notByItself;
        QTest::newRow("plain, its TLS port refused, http typed")
            << kind(Kind::Nothing) << true << kind(Kind::Amt) << http << plainOne;
        QTest::newRow("plain, https typed") << kind(Kind::Nothing) << true << kind(Kind::Amt) << https << typeIt;
        QTest::newRow("plain, its TLS port slow or failing its handshake")
            << kind(Kind::Nothing) << false << kind(Kind::Amt) << neither << tryAgain;
        QTest::newRow("plain, its TLS port slow or failing its handshake, http typed")
            << kind(Kind::Nothing) << false << kind(Kind::Amt) << http << tryAgain;
        QTest::newRow("plain, something else on its TLS port")
            << kind(Kind::SomethingElse) << false << kind(Kind::Amt) << neither << noEngine;
        QTest::newRow("plain, something else on its TLS port, http typed")
            << kind(Kind::SomethingElse) << false << kind(Kind::Amt) << http << noEngine;
        QTest::newRow("plain, something else on its TLS port, https typed")
            << kind(Kind::SomethingElse) << false << kind(Kind::Amt) << https << noEngineTyped;
        QTest::newRow("TLS not asked") << kind(Kind::NotAsked) << false << kind(Kind::Amt) << neither << secure;
        QTest::newRow("no engine") << kind(Kind::SomethingElse) << false << kind(Kind::Nothing) << neither << u"none"_s;
    }

    void whichWayAnEngineIsTakenIsTheWebs()
    {
        QFETCH(int, overTls);
        QFETCH(bool, nothingListensThere);
        QFETCH(int, plain);
        QFETCH(int, typed);
        QFETCH(QString, taken);
        const QList<QUrl> places{QUrl(u"https://pc-3.lan:16993"_s), QUrl(u"http://pc-3.lan:16992"_s)};
        const QList<KvmProbe::Found> found{foundAs(static_cast<Kind>(overTls), nothingListensThere),
                                           foundAs(static_cast<Kind>(plain))};
        const base::Result<std::optional<core::kvm::Way>> way =
            core::kvm::engineWayOf(places, found, static_cast<core::kvm::SchemeTyped>(typed));
        QString said = u"none"_s;
        if (!way.ok()) {
            said = QString::fromStdString(way.error().code + ": " + way.error().message);
        } else if (const std::optional<core::kvm::Way>& it = way.value(); it.has_value()) {
            said = it->address.toString(QUrl::FullyEncoded);
        }
        QCOMPARE(said, taken);
        // A port typed: the one place asked, the address as it was typed (http://pc-3.lan:16992).
        const QList<QUrl> one{QUrl(u"http://pc-3.lan:16992"_s)};
        const auto there = core::kvm::engineWayOf(one, {foundAs(Kind::Amt)}, core::kvm::SchemeTyped::Http);
        QVERIFY(there.ok());
        const std::optional<core::kvm::Way>& thereIs = there.value();
        if (!thereIs.has_value()) {
            QFAIL("the one place typed was not taken");
        }
        QCOMPARE(thereIs->address, one.constFirst());
    }

    void aPcIsKnownByItsNumberAsTheWebKnowsIt()
    {
        QCOMPARE(AmtIdentity::numberOf(u"3C4A5B6C7D8E4F60A1B2C3D4E5F60718"),
                 std::optional<QString>(QString::fromLatin1(itsPc)));
        QCOMPARE(AmtIdentity::numberOf(u"3c4a5b6c7d8e4f60a1b2c3d4e5f60718"),
                 std::optional<QString>(QString::fromLatin1(itsPc)));
        QCOMPARE(AmtIdentity::numberOf(QString::fromLatin1(anotherGuid)),
                 std::optional<QString>(QString::fromLatin1(anotherPc)));
        // None worth the name: all zeros, too few signs, too short, what is no hexadecimal, braces around it.
        for (const QString& none : {u"00000000000000000000000000000000"_s, u"01010101010101010101010101010101"_s,
                                    u"0"_s, u""_s, u"3C4A5B6C7D8E4F60A1B2C3D4E5F6071"_s,
                                    u"3C4A5B6C7D8E4F60A1B2C3D4E5F6071G"_s, u"{3C4A5B6C7D8E4F60A1B2C3D4E5F60718}"_s}) {
            QVERIFY2(!AmtIdentity::numberOf(none), qPrintable(none));
        }
    }

    // --- What answers, asked with no password -------------------------------------------------------------------

    void anEngineIsToldByWhatItSaysOfItself_data()
    {
        QTest::addColumn<QString>("what");
        QTest::addColumn<int>("kind");
        QTest::addColumn<bool>("nothingListens");
        QTest::newRow("an engine over TLS") << u"tls"_s << static_cast<int>(Kind::Amt) << false;
        QTest::newRow("an engine plain") << u"plain"_s << static_cast<int>(Kind::Amt) << false;
        QTest::newRow("by the realm of its sign-in alone") << u"realm"_s << static_cast<int>(Kind::Amt) << false;
        QTest::newRow("a realm of another shape") << u"other realm"_s << static_cast<int>(Kind::SomethingElse) << false;
        QTest::newRow("a page") << u"page"_s << static_cast<int>(Kind::SomethingElse) << false;
        QTest::newRow("nothing listens") << u"nobody"_s << static_cast<int>(Kind::Nothing) << true;
        QTest::newRow("a TLS handshake that fails") << u"handshake"_s << static_cast<int>(Kind::Nothing) << false;
    }

    void anEngineIsToldByWhatItSaysOfItself()
    {
        QFETCH(QString, what);
        QFETCH(int, kind);
        QFETCH(bool, nothingListens);
        std::unique_ptr<AmtByHand> engine;
        std::unique_ptr<StandIn> page;
        std::unique_ptr<HandshakeFails> failing;
        QUrl at;
        if (what == "page"_L1) {
            page = std::make_unique<StandIn>(asAPage);
            at = QUrl(page->address());
        } else if (what == "nobody"_L1) {
            at = QUrl(u"http://127.0.0.1:%1"_s.arg(nobodyListens()));
        } else if (what == "handshake"_L1) {
            failing = std::make_unique<HandshakeFails>();
            at = QUrl(u"https://127.0.0.1:%1"_s.arg(failing->port()));
        } else {
            engine = what == "tls"_L1 ? std::make_unique<AmtByHand>(tls("first")) : std::make_unique<AmtByHand>();
            engine->saysWhatItIs = what == "tls"_L1 || what == "plain"_L1;
            if (what == "other realm"_L1) {
                engine->realm = "Somebody's own";
            }
            QVERIFY(engine->isListening());
            at = QUrl(engine->address());
        }
        const std::optional<KvmProbe::Found> found = engineAt(at);
        if (!found.has_value()) {
            QFAIL("the question had no answer in time");
        }
        QCOMPARE(static_cast<int>(found->kind), kind);
        QCOMPARE(found->nothingListens, nothingListens);
        if (what == "tls"_L1) {
            QCOMPARE(found->shown, sha256Of("first"));
        }
        // Its one question, with nothing of a password: GET /wsman.
        if (engine) {
            QTest::qWait(100);
            QVERIFY(heardNoPassword(*engine));
            QCOMPARE(engine->stand->asked.size(), 1);
            QCOMPARE(engine->stand->asked.constFirst().path, "/wsman"_ba);
            QCOMPARE(engine->unsignedAsked, 1);
        }
        if (page) {
            QCOMPARE(page->asked.size(), 1);
            QCOMPARE(page->asked.constFirst().path, "/wsman"_ba);
        }
    }

    // --- Adding ---------------------------------------------------------------------------------------------------

    void anEngineOverTlsIsAddedPinnedToWhatItShowed()
    {
        OwnWall own;
        AmtByHand engine(tls("first"));
        AmtByHand plain; // (the same PC's plain port: not taken while its TLS port answers)
        QVERIFY(engine.isListening() && plain.isListening());
        KvmAdding adding(own.wall, pacedFor(engine.port(), plain.port()));
        // (What its engine heard of the add itself, counted as its result is handed over: the wall's own first look,
        // which signs in too, comes after that. T44.)
        int challenges = -1;
        int signedQuestions = -1;
        qsizetype letIn = -1;
        QList<base::Result<KvmAdding::Added>> told;
        adding.add(typedAt(u"127.0.0.1"_s), [&](const base::Result<KvmAdding::Added>& result) {
            told.append(result);
            challenges = engine.unsignedAsked;
            signedQuestions = engine.signIns;
            letIn = engine.requests.size();
        });
        QVERIFY(QTest::qWaitFor([&told] { return !told.isEmpty(); }, 30000));
        const base::Result<KvmAdding::Added> added = told.constFirst();
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        QVERIFY(!added.value().overPlainHttp);
        QCOMPARE(added.value().certificate, sha256Of("first"));
        QCOMPARE(added.value().name, u"desk-7"_s);
        QCOMPARE(added.value().model, u"Example Computers Example Desk"_s);
        QCOMPARE(added.value().version, u"99.2.10"_s);
        QCOMPARE(own.wall.kvms().size(), 1);
        const OwnKvm kvm = own.wall.kvms().constFirst();
        QCOMPARE(kvm.kind, u"amt"_s);
        QCOMPARE(kvm.address, engine.address());
        QVERIFY(kvm.knownByCertificate);
        QCOMPARE(kvm.certificate, sha256Of("first"));
        QCOMPARE(kvm.number, QString::fromLatin1(itsPc));
        QCOMPARE(kvm.machine, kvm.number);
        QVERIFY(!kvm.isInTheClear());
        QCOMPARE(own.secrets.all.value(LocalWall::secretOf(kvm.id)),
                 savedFor("secret", engine.address(), sha256Of("first")));
        // Signed in to once by the add (T44): its engine's question and the one challenge its sign-in drew, and every
        // signed question of it let in (none refused, none signed again). And looked at: nothing done to the PC. Its
        // plain port heard the question alone.
        QCOMPARE(challenges, 2);
        QVERIFY(signedQuestions >= 1);
        QCOMPARE(qsizetype{signedQuestions}, letIn);
        // ...and no read of it asked again (030c-3-F9): each once, but AMT_GeneralSettings, the sign-in's own question
        // and then the PC's name that the identity reads.
        const QList<std::pair<QByteArray, QByteArray>> read = engine.requests.first(letIn);
        for (const auto& one : read) {
            const qsizetype times = one == std::pair<QByteArray, QByteArray>{"Get", "AMT_GeneralSettings"} ? 2 : 1;
            QVERIFY2(read.count(one) == times, QByteArray(one.first + ' ' + one.second).constData());
        }
        QVERIFY(engine.powerChanges.isEmpty());
        QVERIFY(engine.kvmChanges.isEmpty());
        QVERIFY(engine.bootSteps.isEmpty());
        QVERIFY(heardNoPassword(plain));
        QCOMPARE(plain.unsignedAsked, 1);
    }

    // Typed with http://, where nothing listens on its TLS port: added the plain way, as before P1 (the person typed
    // the plain way; a bare address or a name is refused there, aPlainEngineIsNotTakenPlainWithoutAWord).
    void aPlainEngineIsAddedPlainWhereHttpWasTyped()
    {
        OwnWall own;
        AmtByHand plain;
        QVERIFY(plain.isListening());
        KvmAdding adding(own.wall, pacedFor(std::nullopt, plain.port()));
        const auto added = addedBy(adding, typedAt(u"http://127.0.0.1"_s));
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        // Said to be in the clear, and known by nothing: its card says so (OwnKvm::isInTheClear).
        QVERIFY(added.value().overPlainHttp);
        QVERIFY(added.value().certificate.isEmpty());
        const OwnKvm kvm = own.wall.kvms().constFirst();
        QCOMPARE(kvm.kind, u"amt"_s);
        QCOMPARE(kvm.address, plain.address());
        QVERIFY(!kvm.knownByCertificate);
        QVERIFY(kvm.isInTheClear());
        QCOMPARE(kvm.number, QString::fromLatin1(itsPc));
        QCOMPARE(own.secrets.all.value(LocalWall::secretOf(kvm.id)), savedFor("secret", plain.address()));
    }

    // Y3: an address of a name that stays silent keeps none after it from being asked. "localhost" is found (the
    // probe's lookUp) at 127.0.0.2 first, where no line is let in (the call goes unanswered, as at an address whose
    // packets are dropped), and at 127.0.0.1, where an engine answers at the same port: it is asked there within a
    // moment, beside the silent one, and the PC is added there. (Typed with http://: its plain port is the one asked.)
    void aSilentAddressOfANameKeepsNoneAfterItFromBeingAsked()
    {
        const QHostAddress silentAt(u"127.0.0.2"_s);
        std::unique_ptr<AmtByHand> engine;
        std::unique_ptr<QTcpServer> held;
        for (int tries = 0; tries < 50 && engine == nullptr; ++tries) {
            auto one = std::make_unique<AmtByHand>();
            if (!one->isListening()) {
                continue;
            }
            held = core::testing::heldInTheClear(silentAt, one->port());
            if (held != nullptr) {
                held->pauseAccepting();
                engine = std::move(one);
            }
        }
        QVERIFY(engine != nullptr);
        KvmAdding::Pace pace = pacedFor(std::nullopt, engine->port());
        pace.probe.lookUp = [silentAt](const QString&, QObject* context,
                                       const std::function<void(QList<QHostAddress>)>& found) {
            QTimer::singleShot(0, context,
                               [found, silentAt] { found({silentAt, QHostAddress(QHostAddress::LocalHost)}); });
        };
        QElapsedTimer clock;
        qint64 firstAskedAfterMs = -1;
        engine->stand->beforeAnswer = [&clock, &firstAskedAfterMs] {
            if (firstAskedAfterMs < 0) {
                firstAskedAfterMs = clock.elapsed();
            }
        };
        OwnWall own;
        KvmAdding adding(own.wall, pace);
        clock.start();
        const auto added = addedBy(adding, typedAt(u"http://localhost"_s));
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        QCOMPARE(own.wall.kvms().constFirst().kind, u"amt"_s);
        QVERIFY(engine->signIns > 0);
        // Within a moment: before the silent one's time to let a line in was out.
        QVERIFY2(firstAskedAfterMs >= 0 && firstAskedAfterMs < core::kvm::letInWithinMs,
                 qPrintable(u"asked after %1 ms"_s.arg(firstAskedAfterMs)));
    }

    // T30: a PC's engine at a name is signed in to at the address of that name its engine answered at, and at no other.
    // "localhost" is ::1 and 127.0.0.1. At the first of them an engine answers the engine's question, and lets nobody
    // in after that (its address became another's, or it went away); at the other, another engine. The sign-in goes to
    // the first, and is refused there: the other hears no password, nor anything else. (Typed with http://, its plain
    // port being the one an engine answers at.)
    void anEnginesSignInGoesToTheAddressThatAnsweredItsQuestion()
    {
        const QList<QHostAddress> found = QHostInfo::fromName(u"localhost"_s).addresses();
        const QHostAddress v4(QHostAddress::LocalHost);
        const QHostAddress v6(QHostAddress::LocalHostIPv6);
        QVERIFY2(found.contains(v4) && found.contains(v6), "localhost is found at ::1 and at 127.0.0.1");
        const QHostAddress& first = found.constFirst();
        const QHostAddress other = first == v4 ? v6 : v4;
        int lines = 0;
        bool signedAtTheFirst = false;
        QTcpServer once;
        std::unique_ptr<AmtByHand> beside;
        for (int tries = 0; tries < 50 && beside == nullptr; ++tries) {
            once.close();
            if (!once.listen(first, 0)) {
                continue;
            }
            auto made =
                std::make_unique<AmtByHand>(std::nullopt, std::nullopt, AmtByHand::Where{other, once.serverPort()});
            if (made->isListening()) {
                beside = std::move(made);
            }
        }
        QVERIFY(beside != nullptr);
        QObject::connect(&once, &QTcpServer::newConnection, &once, [&once, &lines, &signedAtTheFirst] {
            QTcpSocket* const line = once.nextPendingConnection();
            if (line == nullptr) {
                return;
            }
            ++lines;
            once.close();
            auto heard = std::make_shared<QByteArray>();
            QObject::connect(line, &QTcpSocket::readyRead, line, [line, heard, &signedAtTheFirst] {
                *heard += line->readAll();
                if (!heard->contains("\r\n\r\n")) {
                    return;
                }
                signedAtTheFirst = signedAtTheFirst || heard->toLower().contains("authorization:");
                line->write("HTTP/1.1 401 Unauthorized\r\nServer: "_ba + core::testing::amt_names::server +
                            "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"_ba);
                line->disconnectFromHost();
            });
        });
        OwnWall own;
        KvmAdding adding(own.wall, pacedFor(std::nullopt, beside->port()));
        const auto added = addedBy(adding, typedAt(u"http://localhost"_s));
        QVERIFY(heardNoPassword(*beside));
        QVERIFY(beside->stand->asked.isEmpty());
        QCOMPARE(lines, 1);
        QVERIFY(!signedAtTheFirst);
        QVERIFY(!added.ok());
        QVERIFY(own.wall.kvms().isEmpty());
    }

    // X5: a PC moved to a name with its password typed is signed in to at the address of that name its engine answered
    // at, and at no other, as when it is added (T30). "localhost" is ::1 and 127.0.0.1. At the first of them an engine
    // answers the engine's question, and lets nobody in after that; at the other, another engine: it hears nothing, and
    // the card stays where it was.
    void aChangesSignInGoesToTheAddressThatAnsweredItsQuestion()
    {
        OwnWall own;
        AmtByHand before;
        QVERIFY(before.isListening());
        {
            KvmAdding adding(own.wall, pacedFor(std::nullopt, before.port()));
            const auto added = addedBy(adding, typedAt(u"http://127.0.0.1"_s));
            QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        }
        const QString id = own.wall.kvms().constFirst().id;
        const QList<QHostAddress> found = QHostInfo::fromName(u"localhost"_s).addresses();
        const QHostAddress v4(QHostAddress::LocalHost);
        const QHostAddress v6(QHostAddress::LocalHostIPv6);
        QVERIFY2(found.contains(v4) && found.contains(v6), "localhost is found at ::1 and at 127.0.0.1");
        const QHostAddress& first = found.constFirst();
        const QHostAddress other = first == v4 ? v6 : v4;
        int lines = 0;
        bool signedAtTheFirst = false;
        QTcpServer once;
        std::unique_ptr<AmtByHand> beside;
        for (int tries = 0; tries < 50 && beside == nullptr; ++tries) {
            once.close();
            if (!once.listen(first, 0)) {
                continue;
            }
            auto made =
                std::make_unique<AmtByHand>(std::nullopt, std::nullopt, AmtByHand::Where{other, once.serverPort()});
            if (made->isListening()) {
                beside = std::move(made);
            }
        }
        QVERIFY(beside != nullptr);
        QObject::connect(&once, &QTcpServer::newConnection, &once, [&once, &lines, &signedAtTheFirst] {
            QTcpSocket* const line = once.nextPendingConnection();
            if (line == nullptr) {
                return;
            }
            ++lines;
            once.close();
            auto heard = std::make_shared<QByteArray>();
            QObject::connect(line, &QTcpSocket::readyRead, line, [line, heard, &signedAtTheFirst] {
                *heard += line->readAll();
                if (!heard->contains("\r\n\r\n")) {
                    return;
                }
                signedAtTheFirst = signedAtTheFirst || heard->toLower().contains("authorization:");
                line->write("HTTP/1.1 401 Unauthorized\r\nServer: "_ba + core::testing::amt_names::server +
                            "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"_ba);
                line->disconnectFromHost();
            });
        });
        KvmEditing editing(own.wall, pacedFor(std::nullopt, std::nullopt));
        KvmEditing::Typed typed;
        typed.address = u"http://localhost:%1"_s.arg(once.serverPort());
        typed.password = u"secret"_s;
        const auto changed = changedBy(editing, id, typed);
        QVERIFY(heardNoPassword(*beside));
        QVERIFY(beside->stand->asked.isEmpty());
        QCOMPARE(lines, 1);
        QVERIFY(!signedAtTheFirst);
        QVERIFY(!changed.ok());
        QCOMPARE(own.wall.kvms().constFirst().address, before.address());
    }

    // Only the person takes an engine the plain way, by typing http://: nothing typed before its address or name, or
    // https:// typed, the plain way is refused wherever only its plain port answers, saying what to type; and nothing
    // of its password, nor a Digest answer, goes anywhere. Nothing listening on its TLS port included (P1, the owner's
    // decision of 2026-12-11: before it, the program took the plain way there by itself).
    void aPlainEngineIsNotTakenPlainWithoutAWord_data()
    {
        QTest::addColumn<QString>("onItsTlsPort");
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("said"); // "type it", "nothing over TLS" (P1's own), or "try again"
        QTest::newRow("https typed, nothing on its TLS port") << u"nobody"_s << u"https://127.0.0.1"_s << u"type it"_s;
        QTest::newRow("its address typed, nothing on its TLS port")
            << u"nobody"_s << u"127.0.0.1"_s << u"nothing over TLS"_s;
        QTest::newRow("its name typed, nothing on its TLS port")
            << u"nobody"_s << u"localhost"_s << u"nothing over TLS"_s;
        QTest::newRow("its TLS handshake fails") << u"handshake"_s << u"127.0.0.1"_s << u"try again"_s;
        QTest::newRow("something else on its TLS port") << u"page"_s << u"127.0.0.1"_s << u"no engine"_s;
        QTest::newRow("https typed, something else on its TLS port")
            << u"page"_s << u"https://127.0.0.1"_s << u"no engine typed"_s;
    }

    void aPlainEngineIsNotTakenPlainWithoutAWord()
    {
        QFETCH(QString, onItsTlsPort);
        QFETCH(QString, typed);
        QFETCH(QString, said);
        OwnWall own;
        AmtByHand plain;
        QVERIFY(plain.isListening());
        std::unique_ptr<HandshakeFails> failing;
        std::unique_ptr<StandIn> page;
        std::optional<quint16> overTls;
        if (onItsTlsPort == "handshake"_L1) {
            failing = std::make_unique<HandshakeFails>();
            overTls = failing->port();
        } else if (onItsTlsPort == "page"_L1) {
            page = std::make_unique<StandIn>(asAPage, tls("second"));
            overTls = page->serverPort();
        }
        KvmAdding adding(own.wall, pacedFor(overTls, plain.port()));
        const auto refused = addedBy(adding, typedAt(typed));
        QCOMPARE(codeOf(refused), std::string("plain_only"));
        // (Its plain port at the host typed: a name's as the name.)
        QUrl plainPort = QUrl(typed.contains(u"://"_s) ? typed : u"https://"_s + typed);
        plainPort.setScheme(u"http"_s);
        plainPort.setPort(plain.port());
        const QString there = plainPort.toString(QUrl::FullyEncoded);
        const QString sentence =
            said == "type it"_L1 || said == "nothing over TLS"_L1
                ? u"Nothing answers over TLS at this address, but an Intel AMT machine answers over plain HTTP. "_s +
                      givenAway() + u" To add it that way, type "_s + there
            : said == "no engine"_L1
                ? u"An Intel AMT machine answers over plain HTTP at this address, and what answers on its TLS port is "
                  "not an Intel AMT engine. "_s +
                      givenAway() + u" To add it the plain way, type "_s + there
            : said == "no engine typed"_L1
                ? u"What answers over TLS at this address is not an Intel AMT engine, but an Intel AMT machine answers "
                  "over plain HTTP. "_s +
                      givenAway() + u" To add it that way, type "_s + there
                : u"An Intel AMT machine answers over plain HTTP at this address, and something on its TLS port did "
                  "not answer in time or did not finish a TLS handshake. "_s +
                      givenAway() + u" To add it the plain way, type %1; for TLS, try again."_s.arg(there);
        QCOMPARE(QString::fromStdString(refused.error().message), sentence);
        // Its password went nowhere, and nothing was added.
        QTest::qWait(100);
        QVERIFY(heardNoPassword(plain));
        QVERIFY(own.wall.kvms().isEmpty());
        QVERIFY(own.secrets.all.isEmpty());
        // Typed as the sentence says, it is added the plain way.
        KvmAdding again(own.wall, pacedFor(overTls, plain.port()));
        const auto added = addedBy(again, typedAt(there));
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        QVERIFY(added.value().overPlainHttp);
        QCOMPARE(own.wall.kvms().constFirst().address, there);
    }

    // P5: where nothing listens on an engine's TLS port and Windows says so late (a refusal took 4.1 s on a loaded PC,
    // against the 4.5 s the program's probe gives a line to be let in), that port is one where nothing listens all the
    // same, and not one that "did not answer in time": P1's own words where no way was typed, and the plain way where
    // http:// was. Its stand-in holds each caller unanswered for as long as the probe gives a line to be let in, and
    // then listens no more: the line is refused a moment after that. Under the program's own let-in.
    void aTlsPortRefusedLateIsOneWhereNothingListens()
    {
        OwnWall own;
        AmtByHand plain;
        QVERIFY(plain.isListening());
        QUrl there(u"http://127.0.0.1"_s);
        there.setPort(plain.port());
        for (const QString& typed : {u"127.0.0.1"_s, u"http://127.0.0.1"_s}) {
            const std::unique_ptr<QTcpServer> late = core::testing::heldInTheClear();
            QVERIFY(late);
            late->pauseAccepting();
            const quint16 port = late->serverPort();
            // (Its port held by this program alone once it listens no more, as nobodyListens holds one.)
            QTcpSocket kept;
            QTimer::singleShot(core::kvm::letInWithinMs, late.get(), [&late, &kept, port] {
                late->close();
                kept.bind(QHostAddress(QHostAddress::LocalHost), port, QAbstractSocket::DontShareAddress);
            });
            KvmAdding::Pace pace = pacedFor(port, plain.port());
            pace.probe.connectWithinMs = core::kvm::letInWithinMs;
            KvmAdding adding(own.wall, pace);
            const auto result = addedBy(adding, typedAt(typed));
            if (typed.startsWith(u"http://"_s)) {
                QVERIFY2(result.ok(), result.ok() ? "" : result.error().message.c_str());
                QVERIFY(result.value().overPlainHttp);
                QCOMPARE(own.wall.kvms().constFirst().address, there.toString(QUrl::FullyEncoded));
            } else {
                QCOMPARE(codeOf(result), std::string("plain_only"));
                QCOMPARE(QString::fromStdString(result.error().message),
                         u"Nothing answers over TLS at this address, but an Intel AMT machine answers over plain "
                         "HTTP. "_s +
                             givenAway() + u" To add it that way, type "_s + there.toString(QUrl::FullyEncoded));
            }
        }
    }

    // P5's second asking of an engine's TLS port goes only where an engine answered at its plain port, and once: where
    // no engine answers, an adding whose engine's TLS port holds every caller is over once the let-in is, as before it;
    // and beside an engine the plain way, a TLS port that holds every caller is asked once more, and then said as one
    // that did not answer in time.
    void anEnginesTlsPortIsAskedAgainOnlyBesideAnEngineAndOnce()
    {
        OwnWall own;
        const std::unique_ptr<QTcpServer> silent = core::testing::heldInTheClear();
        QVERIFY(silent);
        silent->pauseAccepting();
        {
            KvmAdding::Pace pace = pacedFor(silent->serverPort(), std::nullopt);
            pace.probe.connectWithinMs = core::kvm::letInWithinMs;
            KvmAdding adding(own.wall, pace);
            QElapsedTimer clock;
            clock.start();
            const auto result = addedBy(adding, typedAt(u"127.0.0.1"_s));
            const qint64 took = clock.elapsed();
            QVERIFY(!result.ok());
            // (Asked once more, it would have taken the second asking's 9 s besides.)
            QVERIFY2(took < core::kvm::letInWithinMs + (pace.tlsRefusedWithinMs / 2),
                     qPrintable(QString::number(took)));
        }
        AmtByHand plain;
        QVERIFY(plain.isListening());
        KvmAdding::Pace pace = pacedFor(silent->serverPort(), plain.port());
        pace.probe.connectWithinMs = core::kvm::letInWithinMs;
        pace.tlsRefusedWithinMs = 1000; // (its second asking given a moment only)
        KvmAdding adding(own.wall, pace);
        const auto result = addedBy(adding, typedAt(u"127.0.0.1"_s));
        QCOMPARE(codeOf(result), std::string("plain_only"));
        QVERIFY2(QString::fromStdString(result.error().message).contains(u"did not answer in time"_s),
                 result.error().message.c_str());
    }

    // 030e, P5's let-in: the second asking of an engine's TLS port is given its whole let-in. Qt's quiet for a question
    // runs from the call too, and was the probe's own (8 s against the 9 s let-in): a refusal that came after the
    // probe's quiet, within the let-in, was a port that "did not answer in time". Here the probe's quiet is 1 s, the
    // let-in 12 s, and the port is refused 2.5 s into the second asking, or near the let-in's end; and a port that is
    // neither let in nor refused is waited for the whole let-in, from the second asking's start (F11 of the outside
    // code review of 0.4.0: a quiet of 6 s for it, against the let-in of 8 s, passed, the port refused before it ran
    // out; and the refusal was timed from the case's start, not the asking's). The times are those of the asking and
    // of the refusal themselves, each by a precise timer, and what is allowed short of the let-in is what its timer may
    // come early, a twentieth (F14 of the second outside code review of 0.4.0: 7.4 s of 8 was allowed, a let-in of
    // 7.5 s passed, and the refusal was a coarse timer's, which may come early itself). A refusal is seen as long after
    // the port stops listening as Windows takes to say so, measured here (refusalTakesMs): near the end is that, and
    // two twentieths, short of the let-in.
    void anEnginesTlsPortAskedAgainIsGivenItsWholeLetIn_data()
    {
        QTest::addColumn<int>("refusedAfterMs"); // into the second asking; 0: never; -1: near the let-in's end
        QTest::newRow("refused within it") << 2500;
        QTest::newRow("refused near its end") << -1;
        QTest::newRow("neither let in nor refused") << 0;
    }
    void anEnginesTlsPortAskedAgainIsGivenItsWholeLetIn()
    {
        QFETCH(const int, refusedAfterMs);
        constexpr int letInMs = 12'000;
        constexpr int earlyMs = letInMs / 20;
        const qint64 refusalMs = refusalTakesMs();
        QVERIFY2(refusalMs >= 0, "a port where nothing listens was not refused");
        const auto refusedAfter =
            static_cast<int>(refusedAfterMs >= 0 ? refusedAfterMs : letInMs - (2 * earlyMs) - refusalMs);
        QVERIFY2(refusedAfter >= 0, qPrintable(u"Windows takes %1 ms to refuse a line"_s.arg(refusalMs)));
        OwnWall own;
        AmtByHand plain;
        QVERIFY(plain.isListening());
        const std::unique_ptr<QTcpServer> late = core::testing::heldInTheClear();
        QVERIFY(late);
        late->pauseAccepting();
        const quint16 port = late->serverPort();
        // (Its port held by this program alone once it listens no more, as nobodyListens holds one.)
        QTcpSocket kept;
        std::optional<bool> boundThere;
        QElapsedTimer clock;
        qint64 askedAgainAtMs = -1;
        qint64 refusedAtMs = -1;
        KvmAdding::Pace pace = pacedFor(port, plain.port());
        pace.probe.connectWithinMs = 1000;
        pace.probe.quietMs = 1000;
        pace.tlsRefusedWithinMs = letInMs;
        pace.askingAgain = [&] {
            askedAgainAtMs = clock.elapsed();
            if (refusedAfterMs != 0) {
                QTimer::singleShot(refusedAfter, Qt::PreciseTimer, late.get(),
                                   [&late, &kept, &boundThere, &refusedAtMs, &clock, port] {
                                       refusedAtMs = clock.elapsed();
                                       late->close();
                                       boundThere = kept.bind(QHostAddress(QHostAddress::LocalHost), port,
                                                              QAbstractSocket::DontShareAddress);
                                   });
            }
        };
        KvmAdding adding(own.wall, pace);
        clock.start();
        const auto result = addedBy(adding, typedAt(u"127.0.0.1"_s));
        const qint64 endedAtMs = clock.elapsed();
        QVERIFY2(askedAgainAtMs >= 0, "its TLS port was not asked once more");
        QCOMPARE(codeOf(result), std::string("plain_only"));
        if (refusedAfterMs != 0) {
            QVERIFY2(refusedAtMs >= 0, "the port was not refused");
            QVERIFY2(boundThere.value_or(false), "its port could not be held once it listened no more");
            // (Seen refused within the let-in less what its timer may come early: the case stands.)
            const qint64 seenMs = refusedAtMs - askedAgainAtMs + refusalMs;
            QVERIFY2(seenMs < letInMs - earlyMs,
                     qPrintable(u"refused %1 ms into the asking, and seen so some %2 ms later"_s.arg(
                         refusedAtMs - askedAgainAtMs, refusalMs)));
            QVERIFY2(QString::fromStdString(result.error().message).startsWith(u"Nothing answers over TLS"_s),
                     qPrintable(u"refused %1 ms into the asking, Windows taking %2 ms to say so, ended %3 ms into it: "
                                u"%4"_s.arg(refusedAtMs - askedAgainAtMs)
                                    .arg(refusalMs)
                                    .arg(endedAtMs - askedAgainAtMs)
                                    .arg(QString::fromStdString(result.error().message))));
            QVERIFY2(endedAtMs >= refusedAtMs,
                     qPrintable(u"ended %1 ms before the refusal"_s.arg(refusedAtMs - endedAtMs)));
            return;
        }
        QVERIFY2(QString::fromStdString(result.error().message).contains(u"did not answer in time"_s),
                 result.error().message.c_str());
        const qint64 givenMs = endedAtMs - askedAgainAtMs;
        QVERIFY2(givenMs >= letInMs - earlyMs,
                 qPrintable(u"given %1 ms of the let-in's %2"_s.arg(givenMs).arg(letInMs)));
    }

    // 2-N4: P5's asks of an engine's TLS port, counted at a port that lets every line in and answers no TLS handshake
    // on it (P5's other condition, beside a line not let in): asked once more beside an engine the plain way, and only
    // once; beside none, asked once.
    void anEnginesTlsPortIsAskedAgainOnceByTheCount_data()
    {
        QTest::addColumn<bool>("engineThePlainWay");
        QTest::addColumn<int>("asked");
        QTest::newRow("beside an engine") << true << 2;
        QTest::newRow("beside no engine") << false << 1;
    }
    void anEnginesTlsPortIsAskedAgainOnceByTheCount()
    {
        QFETCH(bool, engineThePlainWay);
        QFETCH(int, asked);
        OwnWall own;
        QTcpServer silent; // (its lines, its children, kept open and said nothing on)
        QVERIFY(silent.listen(QHostAddress(QHostAddress::LocalHost)));
        int asks = 0;
        QObject::connect(&silent, &QTcpServer::newConnection, &silent, [&silent, &asks] {
            while (silent.nextPendingConnection() != nullptr) {
                ++asks;
            }
        });
        AmtByHand plain;
        QVERIFY(plain.isListening());
        KvmAdding::Pace pace =
            pacedFor(silent.serverPort(), engineThePlainWay ? std::optional<quint16>(plain.port()) : std::nullopt);
        pace.probe.quietMs = 1500; // (a handshake never answered given up soon, each time)
        pace.probe.withinMs = 3000;
        KvmAdding adding(own.wall, pace);
        const auto result = addedBy(adding, typedAt(u"127.0.0.1"_s));
        QVERIFY(!result.ok());
        if (engineThePlainWay) {
            QCOMPARE(codeOf(result), std::string("plain_only"));
            QVERIFY2(QString::fromStdString(result.error().message).contains(u"did not answer in time"_s),
                     result.error().message.c_str());
        }
        QTest::qWait(500); // (and none after the end)
        QCOMPARE(asks, asked);
    }

    void aPlainEngineIsNotSignedInToBesideACardOverTlsOfTheSameHost()
    {
        // T27: a PC on the wall over TLS whose TLS port answers nothing now, while its plain port does: added again by
        // its host typed with http:// (by its bare host the plain way is refused before this, P1), its password does
        // not go in the clear to the plain port of that host.
        OwnWall own;
        quint16 tlsPort = 0;
        {
            AmtByHand engine(tls("first"));
            QVERIFY(engine.isListening());
            tlsPort = engine.port();
            KvmAdding adding(own.wall, pacedFor(engine.port(), std::nullopt));
            const auto added = addedBy(adding, typedAt(u"127.0.0.1"_s));
            QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        }
        AmtByHand plain;
        QVERIFY(plain.isListening());
        KvmAdding again(own.wall, pacedFor(tlsPort, plain.port()));
        const auto refused = addedBy(again, typedAt(u"http://127.0.0.1"_s));
        QCOMPARE(codeOf(refused), std::string("not_in_the_clear"));
        // (Not that its password would travel: its engine signs in by Digest. What would go is what its account may do
        // there, and a weak password worked out, 3-C1.)
        QCOMPARE(QString::fromStdString(refused.error().message),
                 u"A PC at this address is on the wall over TLS. It is not signed in to over plain HTTP at the same "
                 "address, where anything on the way could make its engine do whatever its account may and work out "
                 "a weak password from what it sees. To use it that way, remove it from the wall and add it again."_s);
        QTest::qWait(100);
        QVERIFY(heardNoPassword(plain));
        QCOMPARE(own.wall.kvms().size(), 1);
        QVERIFY(!own.wall.kvms().constFirst().isInTheClear());
    }

    // A1 (T27 in an edit, as Add and a file hold it): a PC's card moved to plain HTTP at a host where another card of
    // the wall is over TLS at the engine's TLS port is refused in Add's words before anything goes to that address,
    // the plain-HTTP question included: over plain HTTP already or over TLS, its password typed or kept, the yes said
    // or not. That host's plain port hears nothing, the Digest answer of the password least of all, and the card stays
    // where it was.
    void aCardIsNotMovedToPlainHttpBesideACardOverTlsOfTheSameHost_data()
    {
        QTest::addColumn<bool>("wasOverTls"); // the card moved was over TLS (the plain-HTTP yes is asked of it)
        QTest::addColumn<bool>("saidYes");    // ...and the yes was said to the address typed
        QTest::addColumn<bool>("typed");      // its password typed; or the one that is kept
        QTest::newRow("plain, its password typed") << false << false << true;
        QTest::newRow("plain, its password kept") << false << false << false;
        QTest::newRow("over TLS, its password typed") << true << false << true;
        QTest::newRow("over TLS, the yes said, its password typed") << true << true << true;
    }
    void aCardIsNotMovedToPlainHttpBesideACardOverTlsOfTheSameHost()
    {
        QFETCH(bool, wasOverTls);
        QFETCH(bool, saidYes);
        QFETCH(bool, typed);
        OwnWall own;
        // The card that is moved (PC A), at an engine port of its own of this host.
        AmtByHand mine(wasOverTls ? std::optional<core::testing::Tls>(tls("first")) : std::nullopt);
        QVERIFY(mine.isListening());
        {
            const KvmAdding::Pace itsWay =
                wasOverTls ? pacedFor(mine.port(), std::nullopt) : pacedFor(std::nullopt, mine.port());
            KvmAdding adding(own.wall, itsWay);
            const auto added = addedBy(adding, typedAt(wasOverTls ? u"127.0.0.1"_s : u"http://127.0.0.1"_s));
            QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        }
        const OwnKvm before = own.wall.kvms().constFirst();
        QCOMPARE(before.address, mine.address());
        // PC B on the wall over TLS at the engine's TLS port of the same host; and B's plain port beside it.
        AmtByHand overTls(tls("second"));
        AmtByHand plain;
        QVERIFY(overTls.isListening() && plain.isListening());
        overTls.guid = anotherGuid;
        plain.guid = anotherGuid;
        {
            KvmAdding adding(own.wall, pacedFor(overTls.port(), std::nullopt));
            const auto added = addedBy(adding, typedAt(u"127.0.0.1"_s));
            QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        }
        const auto at = [&own](const QString& id) {
            const auto one = std::ranges::find_if(own.wall.kvms(), [&id](const OwnKvm& kvm) { return kvm.id == id; });
            return one == own.wall.kvms().end() ? QString() : one->address;
        };
        QCOMPARE(own.wall.kvms().size(), 2);
        QVERIFY(std::ranges::any_of(own.wall.kvms(),
                                    [&overTls](const OwnKvm& kvm) { return kvm.address == overTls.address(); }));
        KvmEditing editing(own.wall, pacedFor(overTls.port(), plain.port()));
        KvmEditing::Typed change;
        change.address = u"http://127.0.0.1"_s;
        change.password = typed ? u"secret"_s : QString();
        if (saidYes) {
            change.saidYesToPlainHttpAt = u"127.0.0.1:%1"_s.arg(plain.port());
        }
        const auto refused = changedBy(editing, before.id, change);
        QTest::qWait(100);
        QVERIFY2(heardNoPassword(plain), "the plain port beside the card over TLS heard a password");
        QVERIFY2(plain.stand->asked.isEmpty(), "the plain port beside the card over TLS was asked something");
        QVERIFY2(!refused.ok(), "saved");
        QCOMPARE(refused.error().code, std::string("not_in_the_clear"));
        QCOMPARE(QString::fromStdString(refused.error().message),
                 u"A PC at this address is on the wall over TLS. It is not signed in to over plain HTTP at the same "
                 "address, where anything on the way could make its engine do whatever its account may and work out "
                 "a weak password from what it sees. To use it that way, remove it from the wall and add it again."_s);
        QCOMPARE(own.wall.kvms().size(), 2);
        QCOMPARE(at(before.id), before.address);
    }

    // 3-C1: a PC's card moved from TLS to plain HTTP at another place is put before somebody first, as every family's
    // is, in its family's words: what anything on the way could make its engine do there, and that a weak password
    // could be worked out from what it sees, but not that its password travels (it signs in by Digest, and no password
    // goes). Nothing goes to that address meanwhile.
    void aCardMovedToPlainHttpIsAskedAboutInItsFamilysWords()
    {
        OwnWall own;
        AmtByHand engine(tls("first"));
        AmtByHand plain;
        QVERIFY(engine.isListening() && plain.isListening());
        {
            KvmAdding adding(own.wall, pacedFor(engine.port(), std::nullopt));
            const auto added = addedBy(adding, typedAt(u"127.0.0.1"_s));
            QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        }
        const OwnKvm before = own.wall.kvms().constFirst();
        KvmEditing editing(own.wall, pacedFor(engine.port(), plain.port()));
        KvmEditing::Typed change;
        change.address = plain.address();
        change.user = u"admin"_s;
        change.password = u"secret"_s;
        const auto refused = changedBy(editing, before.id, change);
        QVERIFY2(!refused.ok(), "saved");
        QCOMPARE(refused.error().code, std::string("plain_http_there"));
        const QString said = QString::fromStdString(refused.error().message);
        QCOMPARE(said,
                 u"At the new address this PC's Intel AMT engine would be spoken to over plain HTTP, where "
                 "nothing shows who answers, and anything on the way could make it do whatever its account may "
                 "(switch the PC on or off, change how it starts, change the engine's own accounts), type into its "
                 "screen while that is open, and work out a weak password from what it sees"_s);
        QVERIFY2(!said.contains(u"password travels"_s) && !said.contains(u"its password"_s), qPrintable(said));
        // ...and at the very place it is at, where the plain way is refused outright: in its family's words too.
        KvmEditing::Typed inPlace = change;
        inPlace.address = u"http://127.0.0.1:%1"_s.arg(engine.port());
        const auto notThere = changedBy(editing, before.id, inPlace);
        QVERIFY2(!notThere.ok(), "saved");
        QCOMPARE(notThere.error().code, std::string("not_in_the_clear"));
        QCOMPARE(
            QString::fromStdString(notThere.error().message),
            u"This PC is on the wall over TLS. It is not changed to plain HTTP at the same address, where anything "
            "on the way could make its engine do whatever its account may and work out a weak password from what "
            "it sees. To use it that way, remove it from the wall and add it again."_s);
        QTest::qWait(100);
        QVERIFY(plain.stand->asked.isEmpty());
        QVERIFY(heardNoPassword(plain));
        QCOMPARE(own.wall.kvms().constFirst().address, before.address);
    }

    // T33: where the settings keep an entry this build does not read (a later build's PC) at the address typed, or at
    // the engine's port chosen for the host typed, nothing is added there and nothing of a password goes: refused
    // before anything is asked at the address typed, and before a sign-in at the way chosen, in the wall's own words.
    void anAddressKeptAsideIsNotAskedOrSignedInTo_data()
    {
        QTest::addColumn<bool>("bare"); // the host alone typed: its engine's TLS port is the way chosen
        QTest::newRow("its address typed") << false;
        QTest::newRow("its host typed") << true;
    }
    void anAddressKeptAsideIsNotAskedOrSignedInTo()
    {
        QFETCH(bool, bare);
        AmtByHand engine(tls("first"));
        QVERIFY(engine.isListening());
        WallKeepingAside own(engine.address());
        QVERIFY(own.written);
        QCOMPARE(own.wall->keptAside().size(), 1);
        KvmAdding adding(*own.wall, pacedFor(engine.port(), std::nullopt));
        const auto refused = addedBy(adding, typedAt(bare ? u"127.0.0.1"_s : engine.address()));
        QCOMPARE(codeOf(refused), std::string("duplicate"));
        OwnKvm there;
        there.kind = u"amt"_s;
        there.address = engine.address();
        QCOMPARE(refused.error().message, own.wall->add(there, u"secret"_s).error().message);
        QTest::qWait(100);
        if (bare) {
            QVERIFY(heardNoPassword(engine));
            QCOMPARE(questionsAsked(engine), 1);
        } else {
            QVERIFY(engine.stand->asked.isEmpty());
        }
        QVERIFY(own.wall->kvms().isEmpty());
        QVERIFY(own.secrets.all.isEmpty());
    }

    // T28: a JetKVM at the way chosen for the address typed (over HTTPS, beside the plain way typed) and a PC's Intel
    // AMT engine at its own TLS port of that host: which was meant is not known. Refused before any sign-in, both named
    // with what to type, and neither hears a password; each typed so is added alone.
    void twoFamiliesAtTheAddressTypedAreNamedAndHearNoPassword()
    {
        OwnWall own;
        AmtByHand engine(tls("first"));
        core::testing::JetKvmByHand jet(tls("second"));
        QVERIFY(engine.isListening());
        KvmAdding::Pace pace = pacedFor(engine.port(), std::nullopt);
        const QUrl typed(u"http://127.0.0.1"_s);
        pace.otherWay = [typed, beside = jet.address()](const QUrl& address) {
            return address == typed ? std::optional<QUrl>(beside) : std::nullopt;
        };
        KvmAdding adding(own.wall, pace);
        const auto refused = addedBy(adding, typedAt(typed.toString()));
        QCOMPARE(codeOf(refused), std::string("two_families"));
        const QString jetAt = jet.address().toString();
        QCOMPARE(QString::fromStdString(refused.error().message),
                 u"Two devices answer at this address: a JetKVM at %1 and a PC with Intel AMT at %2. No password went "
                 "to either. To add the JetKVM, type %1; to add the PC with Intel AMT, type %2."_s.arg(
                     jetAt, engine.address()));
        QTest::qWait(100);
        QCOMPARE(jet.signIns, 0);
        QVERIFY(heardNoPassword(engine));
        QVERIFY(own.wall.kvms().isEmpty());
        QVERIFY(own.secrets.all.isEmpty());
        // Typed as the sentence says, each is added, and nothing of its password goes to the other.
        const auto theJetKvm = addedBy(adding, typedAt(jetAt));
        QVERIFY2(theJetKvm.ok(), theJetKvm.ok() ? "" : theJetKvm.error().message.c_str());
        QCOMPARE(own.wall.kvms().constLast().kind, u"jetkvm"_s);
        QCOMPARE(jet.signIns, 1);
        QVERIFY(heardNoPassword(engine));
        const auto thePc = addedBy(adding, typedAt(engine.address()));
        QVERIFY2(thePc.ok(), thePc.ok() ? "" : thePc.error().message.c_str());
        QCOMPARE(own.wall.kvms().constLast().kind, u"amt"_s);
        QCOMPARE(own.wall.kvms().constLast().address, engine.address());
    }

    void anEngineAtAPortTypedIsAskedThereWhateverTheFamiliesHeard()
    {
        // T37: typed with its port, where no family answered there (a gateway's 503 to each of the families'
        // questions), its engine's question is asked there all the same, as a search asks it; and nothing of a
        // password goes where no engine answers.
        OwnWall own;
        StandIn front([](const Asked&) { return Answered{503, "Service Unavailable", "text/plain"}; });
        KvmAdding adding(own.wall, pacedFor(std::nullopt, std::nullopt));
        const auto refused = addedBy(adding, typedAt(front.address()));
        QCOMPARE(codeOf(refused), std::string("not_a_kvm"));
        QTest::qWait(100);
        QCOMPARE(front.count("/wsman"), 1);
        QVERIFY(std::ranges::all_of(front.asked, [](const Asked& one) {
            return one.method == "GET" && !one.headers.contains("authorization");
        }));
        QVERIFY(own.wall.kvms().isEmpty());
        QVERIFY(own.secrets.all.isEmpty());
    }

    void anEngineAtAPortTypedIsAskedThereAlone()
    {
        // Typed with its port (and with nothing before it: HTTPS), it is asked the families' questions there, and its
        // engine's there once something that is no KVM answered; at no other port.
        OwnWall own;
        AmtByHand engine(tls("first"));
        AmtByHand plain;
        QVERIFY(engine.isListening() && plain.isListening());
        KvmAdding adding(own.wall, pacedFor(nobodyListens(), plain.port()));
        const auto added = addedBy(adding, typedAt(u"127.0.0.1:%1"_s.arg(engine.port())));
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        QCOMPARE(own.wall.kvms().constFirst().address, engine.address());
        QCOMPARE(own.wall.kvms().constFirst().kind, u"amt"_s);
        QCOMPARE(questionsAsked(engine), 1);
        QVERIFY(plain.stand->asked.isEmpty());
    }

    void whatIsNoEngineIsSaidAndHearsNoPassword()
    {
        OwnWall own;
        StandIn page(asAPage);
        KvmAdding adding(own.wall, pacedFor(std::nullopt, std::nullopt));
        const auto refused = addedBy(adding, typedAt(page.address()));
        QCOMPARE(codeOf(refused), std::string("not_a_kvm"));
        QCOMPARE(QString::fromStdString(refused.error().message),
                 u"Something answers at this address, but it is not a KVM that this program speaks to"_s);
        // The families' three questions and the engine's, and nothing of a password.
        QTest::qWait(100);
        QCOMPARE(page.asked.size(), 4);
        QCOMPARE(page.count("/wsman"), 1);
        QVERIFY(std::ranges::all_of(page.asked, [](const Asked& one) {
            return one.method == "GET" && !one.headers.contains("authorization");
        }));
        QVERIFY(own.wall.kvms().isEmpty());
        QVERIFY(own.secrets.all.isEmpty());
    }

    void whichPcAnswersIsTakenAsItsEngineSaysIt_data()
    {
        QTest::addColumn<QString>("how");
        QTest::addColumn<QString>("number"); // or the refusal's code and sentence
        const QString none;
        QTest::newRow("its number") << u"number"_s << QString::fromLatin1(itsPc);
        QTest::newRow("no number") << u"no number"_s << none;
        QTest::newRow("a number not worth the name") << u"zeros"_s << none;
        QTest::newRow("its number not to be read by this account") << u"denied"_s << none;
        QTest::newRow("its number failing")
            << u"failing"_s
            << u"bad_response: Which PC answers at this address could not be told: The machine answered: The service "
               "cannot comply with the request due to internal processing errors."_s;
        // M3: said, and in a way that cannot be read, it is no "no number": nothing is added on it.
        const QString unreadable = u"bad_response: Which PC answers at this address could not be told: its management "
                                   "engine gives a number for its PC (PlatformGUID) that cannot be read"_s;
        QTest::newRow("its number in another shape") << u"shape"_s << unreadable;
        QTest::newRow("its number twice") << u"twice"_s << unreadable;
        QTest::newRow("its number as a record") << u"record"_s << unreadable;
        // T6: nor where its text is not as written, or where another instance says another number or none; two that
        // say the same say it.
        QTest::newRow("its number cut short") << u"cut"_s << unreadable;
        QTest::newRow("its number with a sign that prints nothing") << u"unseen"_s << unreadable;
        QTest::newRow("its number beside another") << u"another"_s << unreadable;
        QTest::newRow("its number beside none") << u"beside none"_s << unreadable;
        QTest::newRow("its number said by two") << u"two"_s << QString::fromLatin1(itsPc);
    }

    void whichPcAnswersIsTakenAsItsEngineSaysIt()
    {
        QFETCH(QString, how);
        QFETCH(QString, number);
        OwnWall own;
        AmtByHand engine(tls("first"));
        QVERIFY(engine.isListening());
        if (how == "no number"_L1) {
            engine.guid.clear();
        } else if (how == "zeros"_L1) {
            engine.guid = QByteArray(32, '0');
        } else if (how == "denied"_L1) {
            engine.troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{AmtByHand::Odd::Fault});
        } else if (how == "failing"_L1) {
            engine.troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{AmtByHand::Odd::FaultOther});
        } else if (how == "shape"_L1) {
            engine.guid = "a PC";
        } else if (how == "twice"_L1) {
            engine.reshaped.insert("PlatformGUID", AmtByHand::Shape::Twice);
        } else if (how == "record"_L1) {
            engine.reshaped.insert("PlatformGUID", AmtByHand::Shape::AsARecord);
        } else if (how == "cut"_L1) {
            engine.guid += QByteArray(2000, ' ') + "and more";
        } else if (how == "unseen"_L1) {
            engine.guid = engine.guid.left(16) + QString(QChar(0x200b)).toUtf8() + engine.guid.mid(16);
        } else if (how == "another"_L1) {
            engine.morePackages.append("0f1e2d3c4b5a69788796a5b4c3d2e1f0");
        } else if (how == "beside none"_L1) {
            engine.morePackages.append(QByteArray());
        } else if (how == "two"_L1) {
            engine.morePackages.append(engine.guid);
        }
        KvmAdding adding(own.wall, pacedFor(engine.port(), std::nullopt));
        const auto added = addedBy(adding, typedAt(u"127.0.0.1"_s));
        if (number.contains(u':') && !number.startsWith(u"amt:"_s)) {
            QVERIFY2(!added.ok(), "added");
            QCOMPARE(QString::fromStdString(added.error().code + ": " + added.error().message), number);
            QVERIFY(own.wall.kvms().isEmpty());
            QVERIFY(own.secrets.all.isEmpty());
            return;
        }
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        QCOMPARE(own.wall.kvms().constFirst().number, number);
        QCOMPARE(own.wall.kvms().constFirst().machine, number);
    }

    // T24: over plain HTTP, where nothing else would tell its PC from another later, an engine that gives this account
    // no number for its PC (none said, none worth the name, or not to be read by it) is not added: refused, saying why
    // and what to change, and nothing kept. (Over TLS with its own certificate it is added unbound: above.)
    void anUnboundPlainEngineIsNotAdded_data()
    {
        QTest::addColumn<QString>("how");
        QTest::newRow("no number") << u"no number"_s;
        QTest::newRow("a number not worth the name") << u"zeros"_s;
        QTest::newRow("its number not to be read by this account") << u"denied"_s;
    }
    void anUnboundPlainEngineIsNotAdded()
    {
        QFETCH(QString, how);
        OwnWall own;
        AmtByHand plain;
        QVERIFY(plain.isListening());
        if (how == "no number"_L1) {
            plain.guid.clear();
        } else if (how == "zeros"_L1) {
            plain.guid = QByteArray(32, '0');
        } else {
            plain.troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{AmtByHand::Odd::Fault});
        }
        KvmAdding adding(own.wall, pacedFor(std::nullopt, plain.port()));
        const auto refused = addedBy(adding, typedAt(u"http://127.0.0.1"_s));
        QCOMPARE(codeOf(refused), std::string("invalid"));
        QCOMPARE(QString::fromStdString(refused.error().message), core::AmtDevice::notAddedUnheld());
        QVERIFY(core::AmtDevice::notAddedUnheld().contains(
            u"Add it with an account that may read the PC's number, or over TLS with the engine's own certificate."_s));
        QVERIFY(own.wall.kvms().isEmpty());
        QVERIFY(own.secrets.all.isEmpty());
        QVERIFY(plain.powerChanges.isEmpty());
    }

    // R5 (T24's test): over TLS, an engine whose certificate Windows vouches for is known by Windows' word, which holds
    // it to no engine of its own: where it gives this account no number for its PC, it is not added either. (With its
    // number to be read, it is added on Windows' word: the refusal is the number's.)
    void anUnboundEngineOnWindowsWordIsNotAdded()
    {
        const VouchedFor vouched(QStringLiteral(QKVM_TESTDATA "/tls/makers.crt"));
        OwnWall own;
        AmtByHand engine(tls("signed"));
        QVERIFY(engine.isListening());
        const QByteArray itsGuid = engine.guid;
        engine.guid.clear();
        KvmAdding adding(own.wall, pacedFor(engine.port(), std::nullopt));
        const auto refused = addedBy(adding, typedAt(u"127.0.0.1"_s));
        QCOMPARE(codeOf(refused), std::string("invalid"));
        QCOMPARE(QString::fromStdString(refused.error().message), core::AmtDevice::notAddedUnheld());
        QVERIFY(own.wall.kvms().isEmpty());
        QVERIFY(own.secrets.all.isEmpty());
        engine.guid = itsGuid;
        const auto added = addedBy(adding, typedAt(u"127.0.0.1"_s));
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        QVERIFY(!own.wall.kvms().constFirst().knownByCertificate);
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // R1 (T24): a card changed with its password typed, where the engine that answers then gives this account no number
    // for its PC and the card would not be held to the engine's own certificate, is not saved: refused in Add's words,
    // and the card stays as it was (moved to another such engine, or at its own address once its engine says none).
    void anEditThatWouldLeaveACardUnboundAndUnheldIsNotSaved_data()
    {
        QTest::addColumn<bool>("moved");
        QTest::newRow("moved to an engine that gives none") << true;
        QTest::newRow("at its address, its engine giving none now") << false;
    }
    void anEditThatWouldLeaveACardUnboundAndUnheldIsNotSaved()
    {
        QFETCH(bool, moved);
        OwnWall own;
        AmtByHand first;
        AmtByHand second;
        QVERIFY(first.isListening() && second.isListening());
        KvmAdding adding(own.wall, pacedFor(std::nullopt, first.port()));
        const auto added = addedBy(adding, typedAt(u"http://127.0.0.1"_s));
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        const OwnKvm before = own.wall.kvms().constFirst();
        QCOMPARE(before.machine, QString::fromLatin1(itsPc));
        AmtByHand& there = moved ? second : first;
        there.guid.clear();
        KvmEditing editing(own.wall, pacedFor(std::nullopt, first.port()));
        KvmEditing::Typed typed;
        typed.address = there.address();
        typed.password = u"secret"_s;
        const auto refused = changedBy(editing, added.value().id, typed);
        QVERIFY2(!refused.ok(), "saved");
        QCOMPARE(refused.error().code, std::string("invalid"));
        QCOMPARE(QString::fromStdString(refused.error().message), core::AmtDevice::notAddedUnheld());
        const OwnKvm now = own.wall.kvms().constFirst();
        QCOMPARE(now.address, before.address);
        QCOMPARE(now.machine, before.machine);
        QCOMPARE(now.number, before.number);
        QVERIFY(there.powerChanges.isEmpty());
    }

    // N1 (R1, T24): a card that knows no number for its PC and is not held to its engine's own certificate (one over
    // plain HTTP, as a wall file brings it) is sent nothing by an edit, whatever is changed and whether its password is
    // typed or kept: refused in Add's words before any question, sign-in or identity, and the card stays as it was. No
    // engine hears anything at all. Nor does the wall make a sign-in of it with its kept password, whoever asks.
    void anUnboundUnheldCardIsSentNothingByAnEdit_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("its user, its password kept") << 0;
        QTest::newRow("its password typed") << 1;
        QTest::newRow("its user and its password typed") << 2;
        QTest::newRow("its name alone") << 3;
        QTest::newRow("moved, its password typed") << 4;
        QTest::newRow("moved, its password kept") << 5;
    }
    void anUnboundUnheldCardIsSentNothingByAnEdit()
    {
        QFETCH(int, how);
        AmtByHand engine;
        AmtByHand other;
        QVERIFY(engine.isListening() && other.isListening());
        const WallOfAnUnboundCard on(engine);
        QVERIFY(on.written);
        LocalWall& wall = *on.wall;
        QCOMPARE(wall.kvms().size(), 1);
        const OwnKvm before = wall.kvms().constFirst();
        QVERIFY(before.machine.isEmpty());
        QCOMPARE(before.address, engine.address());
        KvmEditing editing(wall, pacedFor(std::nullopt, engine.port()));
        KvmEditing::Typed typed;
        typed.address = how >= 4 ? other.address() : engine.address();
        typed.user = how == 0 || how == 2 ? u"operator"_s : u"admin"_s;
        typed.password = how == 1 || how == 2 || how == 4 ? u"secret"_s : QString();
        typed.name = how == 3 ? u"Front desk"_s : QString();
        const auto refused = changedBy(editing, before.id, typed);
        QVERIFY2(!refused.ok(), "saved");
        QCOMPARE(refused.error().code, std::string("invalid"));
        QCOMPARE(QString::fromStdString(refused.error().message), core::AmtDevice::notAddedUnheld());
        const OwnKvm now = wall.kvms().constFirst();
        QCOMPARE(now.address, before.address);
        QCOMPARE(now.user, before.user);
        QCOMPARE(now.name, before.name);
        QVERIFY(now.machine.isEmpty());
        // (The wall's own refusal, of a sign-in with the kept password, under another user or not.)
        const auto signer =
            wall.signerIn(before.id, QUrl(engine.address()), u"operator"_s, core::DriverPaces::alike(quickDriver()));
        QCOMPARE(signer ? std::string("made") : signer.error().code, std::string("invalid"));
        QTest::qWait(200);
        QVERIFY2(engine.stand->asked.isEmpty(), "the card's engine was asked something");
        QVERIFY2(other.stand->asked.isEmpty(), "the engine at the address typed was asked something");
        QCOMPARE(engine.signIns + other.signIns, 0);
    }

    // N1: the one change of such a card that goes on is a move over TLS with its password typed. What answers there is
    // asked first, unsigned, and is signed in to only where the card is then held to the certificate its engine showed,
    // its own (said yes to, as any certificate at a new address): saved there, known by that certificate and by its
    // PC's number. Known there by Windows' word, the card is refused in Add's words, and the engine hears no password.
    void anUnboundCardMovedOverTlsIsSignedInToOnlyWhereHeldToItsEnginesCertificate_data()
    {
        QTest::addColumn<bool>("onWindowsWord");
        QTest::newRow("the engine's own certificate") << false;
        QTest::newRow("a certificate Windows vouches for") << true;
    }
    void anUnboundCardMovedOverTlsIsSignedInToOnlyWhereHeldToItsEnginesCertificate()
    {
        QFETCH(bool, onWindowsWord);
        std::optional<VouchedFor> vouched;
        if (onWindowsWord) {
            vouched.emplace(QStringLiteral(QKVM_TESTDATA "/tls/makers.crt"));
        }
        const char* const shown = onWindowsWord ? "signed" : "first";
        AmtByHand plain;
        AmtByHand engine(tls(shown));
        QVERIFY(plain.isListening() && engine.isListening());
        const WallOfAnUnboundCard on(plain);
        QVERIFY(on.written);
        LocalWall& wall = *on.wall;
        const QString id = wall.kvms().constFirst().id;
        KvmEditing editing(wall, pacedFor(engine.port(), plain.port()));
        KvmEditing::Typed typed;
        typed.address = engine.address();
        typed.password = u"secret"_s;
        typed.saidYesTo = sha256Of(shown);
        typed.saidYesOnWindowsWord = onWindowsWord;
        const auto came = changedBy(editing, id, typed);
        QTest::qWait(100);
        QVERIFY2(plain.stand->asked.isEmpty(), "the card's engine was asked something");
        const OwnKvm now = wall.kvms().constFirst();
        if (onWindowsWord) {
            QVERIFY2(!came.ok(), "saved on Windows' word");
            QCOMPARE(came.error().code, std::string("invalid"));
            QCOMPARE(QString::fromStdString(came.error().message), core::AmtDevice::notAddedUnheld());
            QVERIFY(heardNoPassword(engine));
            QCOMPARE(now.address, plain.address());
            QVERIFY(now.machine.isEmpty());
            return;
        }
        QVERIFY2(came.ok(), came.ok() ? "" : came.error().message.c_str());
        QCOMPARE(now.address, engine.address());
        QVERIFY(now.knownByCertificate);
        QCOMPARE(now.certificate, sha256Of("first"));
        QCOMPARE(now.machine, QString::fromLatin1(itsPc));
    }

    // T24: a card held to its engine's own certificate, added where its engine did not let this account read its PC's
    // number, keeps first-use binding on the wall: the first number its engine gives once it does is taken (here by a
    // press, which asks it first), and written down with the card, as its number and the machine it is held to (L4).
    void aPinnedCardLearnsItsNumberOnTheWall()
    {
        OwnWall own;
        AmtByHand engine(tls("first"));
        QVERIFY(engine.isListening());
        engine.troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{AmtByHand::Odd::Fault});
        KvmAdding adding(own.wall, pacedFor(engine.port(), std::nullopt));
        const auto added = addedBy(adding, typedAt(u"127.0.0.1"_s));
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        QVERIFY(own.wall.kvms().constFirst().machine.isEmpty());
        const QString id = added.value().id;
        const auto stateOf = [&own, &id] {
            const auto state = std::make_shared<std::optional<QString>>();
            own.wall.askStatus([state, id](const base::Result<QHash<QString, core::Status>>& said) {
                *state = said ? said.value().value(id).state : QString();
            });
            static_cast<void>(QTest::qWaitFor([&state] { return state->has_value(); }, 20'000));
            return state->value_or(QString());
        };
        // On the wall, its number still not to be read: looked at, and held to no PC yet (R18). Its engine lets it be
        // read from here on.
        QTRY_COMPARE_WITH_TIMEOUT(stateOf(), u"online"_s, 20'000);
        QVERIFY(own.wall.kvms().constFirst().machine.isEmpty());
        engine.troubles.clear();
        const auto came = std::make_shared<std::optional<base::Result<core::Done>>>();
        own.wall.act(id, core::Action::plain(u"atx_reset"_s),
                     [came](base::Result<core::Done> said) { came->emplace(std::move(said)); });
        QVERIFY(QTest::qWaitFor([&came] { return came->has_value(); }, 20'000));
        const base::Result<core::Done> reset = came->value_or(base::Error{"test", "nothing came"});
        QVERIFY2(reset.ok(), reset.ok() ? "" : reset.error().message.c_str());
        QCOMPARE(engine.powerChanges.size(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(own.wall.kvms().constFirst().machine, QString::fromLatin1(itsPc), 5000);
        QCOMPARE(own.wall.kvms().constFirst().number, QString::fromLatin1(itsPc));
        const auto written = [&own](const char* field) {
            QFile file(own.folder.filePath(u"settings.json"_s));
            if (!file.open(QIODevice::ReadOnly)) {
                return QString();
            }
            return QJsonDocument::fromJson(file.readAll())
                .object()
                .value("kvms"_L1)
                .toArray()
                .at(0)
                .toObject()
                .value(QLatin1StringView(field))
                .toString();
        };
        QTRY_COMPARE_WITH_TIMEOUT(written("machine"), QString::fromLatin1(itsPc), 10'000);
        QTRY_COMPARE_WITH_TIMEOUT(written("number"), QString::fromLatin1(itsPc), 10'000);
    }

    void aWrongPasswordAddsNothingAndKeepsNothing()
    {
        OwnWall own;
        AmtByHand engine(tls("first"));
        QVERIFY(engine.isListening());
        KvmAdding adding(own.wall, pacedFor(engine.port(), std::nullopt));
        const QSignalSpy changed(&own.wall, &LocalWall::changed);
        const auto refused = addedBy(adding, typedAt(u"127.0.0.1"_s, u"not it"_s));
        QCOMPARE(codeOf(refused), std::string("auth_failed"));
        QCOMPARE(refused.error().message, std::string("Login rejected - check the username and password"));
        QVERIFY(engine.rejections >= 1);
        QVERIFY(engine.requests.isEmpty());
        QVERIFY(own.wall.kvms().isEmpty());
        QVERIFY(own.secrets.all.isEmpty());
        QVERIFY(changed.isEmpty());
        // With the right one it is added after all.
        const auto added = addedBy(adding, typedAt(u"127.0.0.1"_s));
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        QCOMPARE(own.secrets.all.size(), 1);
    }

    void withoutAPasswordNothingGoesOutButTheQuestions()
    {
        OwnWall own;
        AmtByHand engine(tls("first"));
        QVERIFY(engine.isListening());
        KvmAdding adding(own.wall, pacedFor(engine.port(), std::nullopt));
        const auto refused = addedBy(adding, typedAt(u"127.0.0.1"_s, QString()));
        QCOMPARE(codeOf(refused), std::string("no_password"));
        QTest::qWait(100);
        QVERIFY(heardNoPassword(engine));
        QCOMPARE(engine.unsignedAsked, 1);
        QVERIFY(own.wall.kvms().isEmpty());
    }

    void theSamePcTwiceIsSaidAndKeptBesideOnlyWhenAsked()
    {
        // One PC's engine reached at two addresses (another certificate at each: as two engines that say one PC).
        OwnWall own;
        AmtByHand here(tls("first"));
        AmtByHand there(tls("second"));
        QVERIFY(here.isListening() && there.isListening());
        KvmAdding adding(own.wall, pacedFor(std::nullopt, std::nullopt));
        QVERIFY(addedBy(adding, typedAt(here.address())).ok());
        KvmAdding::Typed again = typedAt(there.address());
        const auto refused = addedBy(adding, again);
        QCOMPARE(codeOf(refused), std::string("same_device"));
        QVERIFY(LocalWall::saysItIsTheSame(refused.error()));
        QCOMPARE(own.wall.kvms().size(), 1);
        // Kept beside it where somebody says so (the web's keep_both, which it allows a PC too).
        again.keepBoth = true;
        const auto added = addedBy(adding, again);
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        QCOMPARE(own.wall.kvms().size(), 2);
        QVERIFY(own.wall.kvms().at(1).keptBesideItsTwin);
        QCOMPARE(own.wall.kvms().at(1).number, QString::fromLatin1(itsPc));
    }

    // 3-V1 (the second security review of 0.3.0): a PC has no card over plain HTTP beside its card over TLS, whichever
    // comes second and whatever is said of keeping both: the plain card's looks would hand a signed question to
    // anything on the way every few seconds, for good. Keep both is not offered for it (no saysItIsTheSame), and its
    // sentence says which way the card on the wall is. (Two the same way are kept both as before: above.)
    void aPcIsNotKeptOverPlainHttpBesideItsCardOverTls_data()
    {
        QTest::addColumn<bool>("tlsFirst"); // the card on the wall is over TLS, and the one that comes over plain HTTP
        QTest::newRow("plain beside TLS") << true;
        QTest::newRow("TLS beside plain") << false;
    }
    void aPcIsNotKeptOverPlainHttpBesideItsCardOverTls()
    {
        QFETCH(bool, tlsFirst);
        OwnWall own;
        AmtByHand overTls(tls("first"));
        AmtByHand plain;
        QVERIFY(overTls.isListening() && plain.isListening());
        KvmAdding adding(own.wall, pacedFor(std::nullopt, std::nullopt));
        const auto first = addedBy(adding, typedAt(tlsFirst ? overTls.address() : plain.address()));
        QVERIFY2(first.ok(), first.ok() ? "" : first.error().message.c_str());
        KvmAdding::Typed again = typedAt(tlsFirst ? plain.address() : overTls.address());
        const QString ending =
            tlsFirst ? u" That card is over TLS, and a PC with Intel AMT has no card over plain HTTP beside one over "
                       "TLS. Use that card, or remove it first to use this PC over plain HTTP."_s
                     : u" That card is over plain HTTP, and a PC with Intel AMT has no card over plain HTTP beside one "
                       "over TLS. To use this PC over TLS, change that card's address, or remove it first."_s;
        for (const bool keepBoth : {false, true}) {
            again.keepBoth = keepBoth;
            const auto refused = addedBy(adding, again);
            QCOMPARE(codeOf(refused), std::string("same_device"));
            const QString said = QString::fromStdString(refused.error().message);
            QVERIFY2(said.startsWith(u"This says it is the same device as "_s) && said.endsWith(ending),
                     qPrintable(said));
            QVERIFY(!LocalWall::saysItIsTheSame(refused.error()));
            QCOMPARE(own.wall.kvms().size(), 1);
        }
    }

    // ...nor moved there: a PC's second card over TLS, kept beside its first, changed to plain HTTP with the plain way
    // said yes to and Keep both said again, is not saved (3-V1).
    void aPcsCardIsNotMovedToPlainHttpBesideItsCardOverTls()
    {
        OwnWall own;
        AmtByHand here(tls("first"));
        AmtByHand there(tls("second"));
        AmtByHand plain;
        QVERIFY(here.isListening() && there.isListening() && plain.isListening());
        KvmAdding adding(own.wall, pacedFor(std::nullopt, std::nullopt));
        QVERIFY(addedBy(adding, typedAt(here.address())).ok());
        KvmAdding::Typed beside = typedAt(there.address());
        beside.keepBoth = true;
        QVERIFY(addedBy(adding, beside).ok());
        QCOMPARE(own.wall.kvms().size(), 2);
        const OwnKvm before = own.wall.kvms().at(1);
        KvmEditing editing(own.wall, pacedFor(std::nullopt, std::nullopt));
        KvmEditing::Typed change;
        change.address = plain.address();
        change.password = u"secret"_s;
        change.saidYesToPlainHttpAt = u"127.0.0.1:%1"_s.arg(plain.port());
        change.keepBoth = true;
        const auto refused = changedBy(editing, before.id, change);
        QVERIFY2(!refused.ok(), "saved");
        QCOMPARE(refused.error().code, std::string("same_device"));
        const QString said = QString::fromStdString(refused.error().message);
        QVERIFY2(said.endsWith(u" That card is over TLS, and a PC with Intel AMT has no card over plain HTTP beside "
                               "one over TLS. Use that card, or remove it first to use this PC over plain HTTP."_s),
                 qPrintable(said));
        QVERIFY(!LocalWall::saysItIsTheSame(refused.error()));
        QCOMPARE(own.wall.kvms().at(1).address, before.address);
    }

    // 3-C2 of the first security review of 0.3.0, and the rest of 3-V1: a card over TLS that knows no number of its PC
    // (its account may not read it: held to its engine's certificate alone) is told by that certificate, and by nothing
    // else. A PC typed at its engine's own plain port, by another of its addresses, with an account that may read the
    // number, was signed in to in the clear and put beside it. The engine's TLS port at that very host is asked what it
    // shows first, with no password, and where that is the certificate such a card is known by, nothing is signed in
    // to. Looked at only where it could tell something: a card that knows its number is told by it, as before, also
    // from another PC whose engine has the same certificate; and at a plain port that is not the engine's own (a
    // gateway's, that sends each port on to another PC), 16993 beside it says nothing of this PC.
    void aPlainPcIsLookedAtOverTlsWhereACardKnowsNoNumber_data()
    {
        QTest::addColumn<bool>("numberless"); // the card over TLS knows no number of its PC
        QTest::addColumn<bool>("shownThere"); // the TLS port beside the plain one shows that card's certificate
        QTest::addColumn<bool>("samePc");     // the plain engine gives that card's PC's number
        QTest::addColumn<bool>("ownPort");    // the plain port typed is an engine's own
        QTest::addColumn<bool>("looked");     // the TLS port beside it is asked
        QTest::addColumn<QString>("said");    // how the refusal begins; empty: added
        const QString byCertificate = u"This may be the same PC as "_s;
        const QString byNumber = u"This says it is the same device as "_s;
        QTest::newRow("no number, its certificate shown there")
            << true << true << true << true << true << byCertificate;
        QTest::newRow("no number, another certificate there") << true << false << false << true << true << QString();
        QTest::newRow("no number, a port of a gateway's") << true << true << false << false << false << QString();
        QTest::newRow("its number known") << false << true << true << true << false << byNumber;
        QTest::newRow("its number known, another PC of its certificate")
            << false << true << false << true << false << QString();
    }
    void aPlainPcIsLookedAtOverTlsWhereACardKnowsNoNumber()
    {
        QFETCH(const bool, numberless);
        QFETCH(const bool, shownThere);
        QFETCH(const bool, samePc);
        QFETCH(const bool, ownPort);
        QFETCH(const bool, looked);
        QFETCH(const QString, said);
        OwnWall own;
        AmtByHand onTheWall(tls("first"));
        AmtByHand another(tls("second"));
        AmtByHand plain;
        QVERIFY(onTheWall.isListening() && another.isListening() && plain.isListening());
        // (Its PC by another of its addresses: 127.0.0.2 on the wall, 127.0.0.1 typed.)
        QVERIFY(onTheWall.stand->alsoAt(QHostAddress(u"127.0.0.2"_s), onTheWall.port()));
        if (numberless) {
            onTheWall.troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{AmtByHand::Odd::Fault});
        }
        if (!samePc) {
            plain.guid = anotherGuid;
        }
        {
            KvmAdding adding(own.wall, pacedFor(std::nullopt, std::nullopt));
            KvmAdding::Typed first = typedAt(u"https://127.0.0.2:%1"_s.arg(onTheWall.port()));
            first.name = u"Lab PC"_s;
            const auto added = addedBy(adding, first);
            QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        }
        QCOMPARE(own.wall.kvms().constFirst().number.isEmpty(), numberless);
        const AmtByHand& beside = shownThere ? onTheWall : another;
        KvmAdding::Pace pace = pacedFor(beside.port(), ownPort ? plain.port() : nobodyListens());
        KvmAdding adding(own.wall, pace);
        const auto came = addedBy(adding, typedAt(u"http://127.0.0.1:%1"_s.arg(plain.port())));
        const std::string told = came.ok() ? "added" : came.error().message;
        const auto askedThere = std::ranges::count_if(
            beside.stand->asked, [](const Asked& one) { return one.at == QHostAddress(QHostAddress::LocalHost); });
        if (said.isEmpty()) {
            QVERIFY2(came.ok(), told.c_str());
            QCOMPARE(own.wall.kvms().size(), 2);
            QCOMPARE(askedThere, looked ? 1 : 0);
            return;
        }
        QVERIFY2(!came.ok(), "added");
        QCOMPARE(askedThere, looked ? 1 : 0);
        QCOMPARE(came.error().code, std::string("same_device"));
        QCOMPARE(own.wall.kvms().size(), 1);
        QVERIFY2(QString::fromStdString(told).startsWith(said), told.c_str());
        QVERIFY(!LocalWall::saysItIsTheSame(came.error()));
        if (numberless) {
            QCOMPARE(
                QString::fromStdString(told),
                u"This may be the same PC as \"Lab PC\", which is on the wall over TLS (127.0.0.2:%1): its TLS port "
                "shows the certificate that card is known by, and that card knows no number of its PC that would "
                "tell. A PC with Intel AMT has no card over plain HTTP beside one over TLS. Use that card, or "
                "remove it first to use this PC over plain HTTP."_s.arg(onTheWall.port()));
            QTest::qWait(100);
            QVERIFY2(heardNoPassword(plain), "signed in to over plain HTTP");
        }
    }

    // ...and a card moved there alike, before its plain port hears anything: another PC's card, its password typed.
    void aCardIsNotMovedToThePlainPortOfAPcACardOverTlsKnowsByItsCertificateAlone_data()
    {
        QTest::addColumn<bool>("shownThere");
        QTest::newRow("its certificate shown there") << true;
        QTest::newRow("another certificate there") << false;
    }
    void aCardIsNotMovedToThePlainPortOfAPcACardOverTlsKnowsByItsCertificateAlone()
    {
        QFETCH(const bool, shownThere);
        OwnWall own;
        AmtByHand onTheWall(tls("first"));
        AmtByHand another(tls("second"));
        AmtByHand mine;
        AmtByHand plain;
        QVERIFY(onTheWall.isListening() && another.isListening() && mine.isListening() && plain.isListening());
        QVERIFY(onTheWall.stand->alsoAt(QHostAddress(u"127.0.0.2"_s), onTheWall.port()));
        mine.guid = anotherGuid;
        KvmAdding adding(own.wall, pacedFor(std::nullopt, std::nullopt));
        const auto moved = addedBy(adding, typedAt(mine.address()));
        QVERIFY2(moved.ok(), moved.ok() ? "" : moved.error().message.c_str());
        onTheWall.troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{AmtByHand::Odd::Fault});
        const auto overTls = addedBy(adding, typedAt(u"https://127.0.0.2:%1"_s.arg(onTheWall.port())));
        QVERIFY2(overTls.ok(), overTls.ok() ? "" : overTls.error().message.c_str());
        QCOMPARE(own.wall.kvms().size(), 2);
        KvmEditing editing(own.wall, pacedFor((shownThere ? onTheWall : another).port(), plain.port()));
        KvmEditing::Typed change;
        change.address = u"http://127.0.0.1"_s;
        change.password = u"secret"_s;
        const auto came = changedBy(editing, moved.value().id, change);
        const std::string told = came.ok() ? "saved" : came.error().message;
        const auto card =
            std::ranges::find_if(own.wall.kvms(), [&moved](const OwnKvm& kvm) { return kvm.id == moved.value().id; });
        QVERIFY(card != own.wall.kvms().end());
        if (!shownThere) {
            QVERIFY2(came.ok(), told.c_str());
            QCOMPARE(card->address, plain.address());
            return;
        }
        QVERIFY2(!came.ok(), "saved");
        QCOMPARE(came.error().code, std::string("same_device"));
        QVERIFY2(QString::fromStdString(told).startsWith(u"This may be the same PC as "_s), told.c_str());
        QCOMPARE(card->address, mine.address());
        QTest::qWait(100);
        QVERIFY2(plain.stand->asked.isEmpty(), "the plain port was asked something");
    }

    // --- Editing --------------------------------------------------------------------------------------------------

    void aCardTypedWithoutAPortStaysAtItsEnginesPort()
    {
        OwnWall own;
        AmtByHand engine(tls("first"));
        QVERIFY(engine.isListening());
        const KvmAdding::Pace pace = pacedFor(engine.port(), std::nullopt);
        KvmAdding adding(own.wall, pace);
        const auto added = addedBy(adding, typedAt(u"127.0.0.1"_s));
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        const qsizetype asked = engine.stand->asked.size();
        // Its name changed, and its address typed as it was: at its engine's port still, and nothing asked.
        KvmEditing editing(own.wall, pace);
        KvmEditing::Typed typed;
        typed.address = u"127.0.0.1"_s;
        typed.name = u"Front desk"_s;
        const auto saved = changedBy(editing, added.value().id, typed);
        QVERIFY2(saved.ok(), saved.ok() ? "" : saved.error().message.c_str());
        QCOMPARE(own.wall.kvms().constFirst().address, engine.address());
        QCOMPARE(own.wall.kvms().constFirst().name, u"Front desk"_s);
        QTest::qWait(100);
        QCOMPARE(engine.stand->asked.size(), asked);
    }

    void aPcMovedIsTheOneItsPasswordWasTypedFor()
    {
        // Moved with its password typed: whichever PC answers there is taken (the web's take), by its engine's
        // question first. With the password kept: not moved, whatever certificate shows there, as a server's
        // controller (T26: one certificate and key may be on several engines, and which PC answers is read only once
        // signed in), so another engine hears no password at all.
        OwnWall own;
        AmtByHand first(tls("first"));
        AmtByHand second(tls("first")); // (one certificate, as one engine after a new lease would show it)
        second.guid = anotherGuid;
        QVERIFY(first.isListening() && second.isListening());
        const KvmAdding::Pace pace = pacedFor(std::nullopt, std::nullopt);
        KvmAdding adding(own.wall, pace);
        const auto added = addedBy(adding, typedAt(first.address()));
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        const QString id = added.value().id;
        KvmEditing editing(own.wall, pace);

        // The kept password, at another PC that shows the card's certificate: it stays behind, and its password is
        // asked for; the card as it was.
        KvmEditing::Typed kept;
        kept.address = second.address();
        auto refused = changedBy(editing, id, kept);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("password_needed"));
        QCOMPARE(own.wall.kvms().constFirst().address, first.address());
        QCOMPARE(own.wall.kvms().constFirst().number, QString::fromLatin1(itsPc));
        QVERIFY(heardNoPassword(second));
        QVERIFY(second.powerChanges.isEmpty());

        // ...at an engine that gives no number now: the same.
        second.guid.clear();
        refused = changedBy(editing, id, kept);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("password_needed"));
        QVERIFY(heardNoPassword(second));
        QCOMPARE(own.wall.kvms().constFirst().address, first.address());

        // The password typed for it: the PC that answers there is taken, known by its number from now on.
        second.guid = anotherGuid;
        const qsizetype askedBefore = questionsAsked(second);
        KvmEditing::Typed typed = kept;
        typed.password = u"secret"_s;
        const auto moved = changedBy(editing, id, typed);
        QVERIFY2(moved.ok(), moved.ok() ? "" : moved.error().message.c_str());
        QCOMPARE(questionsAsked(second), askedBefore + 1); // (its engine's question, asked first)
        const OwnKvm now = own.wall.kvms().constFirst();
        QCOMPARE(now.address, second.address());
        QCOMPARE(now.number, QString::fromLatin1(anotherPc));
        QCOMPARE(now.machine, now.number);

        // And back with the kept password, to the PC it was added for: it stays behind there too, and that engine
        // hears no password for it.
        KvmEditing::Typed back;
        back.address = first.address();
        const int firstSignIns = first.signIns;
        refused = changedBy(editing, id, back);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("password_needed"));
        QCOMPARE(first.signIns, firstSignIns);
        QCOMPARE(own.wall.kvms().constFirst().address, second.address());
    }

    // --- Discovery ------------------------------------------------------------------------------------------------

    void anEngineIsListedAsTheWebListsIt_data()
    {
        QTest::addColumn<int>("overTls");
        QTest::addColumn<bool>("nothingListensThere");
        QTest::addColumn<int>("plain");
        QTest::addColumn<QString>("listedAt"); // empty: not listed
        const auto kind = [](Kind one) { return static_cast<int>(one); };
        const QString secure = u"https://192.168.1.20:16993"_s;
        QTest::newRow("over TLS") << kind(Kind::Amt) << false << kind(Kind::Amt) << secure;
        QTest::newRow("plain, nothing on its TLS port")
            << kind(Kind::Nothing) << true << kind(Kind::Amt) << u"http://192.168.1.20:16992"_s;
        // (Adding it says what is wrong there: the plain way is the person's to type.)
        QTest::newRow("plain, its TLS port slow or failing its handshake")
            << kind(Kind::Nothing) << false << kind(Kind::Amt) << secure;
        QTest::newRow("plain, something else on its TLS port")
            << kind(Kind::SomethingElse) << false << kind(Kind::Amt) << QString();
        QTest::newRow("no engine") << kind(Kind::Nothing) << true << kind(Kind::SomethingElse) << QString();
    }

    void anEngineIsListedAsTheWebListsIt()
    {
        QFETCH(int, overTls);
        QFETCH(bool, nothingListensThere);
        QFETCH(int, plain);
        QFETCH(QString, listedAt);
        Seam seam;
        seam.atEngines.insert(u"https://192.168.1.20:16993"_s,
                              foundAs(static_cast<Kind>(overTls), nothingListensThere, "its certificate"_ba));
        seam.atEngines.insert(u"http://192.168.1.20:16992"_s, foundAs(static_cast<Kind>(plain)));
        Discovery discovery(seam.families(), seam.engines());
        QSignalSpy found(&discovery, &Discovery::found);
        QSignalSpy finished(&discovery, &Discovery::finished);
        QVERIFY(discovery.start({u"192.168.1.20"_s}));
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(seam.engineAsked, (QStringList{u"https://192.168.1.20:16993"_s, u"http://192.168.1.20:16992"_s}));
        if (listedAt.isEmpty()) {
            QVERIFY(found.isEmpty());
            return;
        }
        QCOMPARE(found.size(), 1);
        const auto device = qvariant_cast<Discovery::Device>(found.constFirst().constFirst());
        QCOMPARE(device.kind, Kind::Amt);
        QCOMPARE(device.address.toString(QUrl::FullyEncoded), listedAt);
    }

    void anEngineAtAPortTypedIsLookedForThereAlone()
    {
        Seam seam;
        seam.atEngines.insert(u"https://192.168.1.20:16993"_s, foundAs(Kind::Amt));
        Discovery discovery(seam.families(), seam.engines());
        QSignalSpy found(&discovery, &Discovery::found);
        QSignalSpy finished(&discovery, &Discovery::finished);
        QVERIFY(discovery.start({u"192.168.1.20:16993"_s}));
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(seam.engineAsked, QStringList{u"https://192.168.1.20:16993"_s});
        QCOMPARE(found.size(), 1);
        QCOMPARE(qvariant_cast<Discovery::Device>(found.constFirst().constFirst()).kind, Kind::Amt);
    }

    // 030c-3-F1: typed at the port its way has anyway (443), an engine found there is listed with that port written
    // out: the address Use address hands to Add is asked there, and not at the engine's own two ports.
    void anEngineAtThePortItsWayHasAnywayIsListedWithIt()
    {
        Seam seam;
        seam.atEngines.insert(u"https://192.168.1.20"_s, foundAs(Kind::Amt));
        Discovery discovery(seam.families(), seam.engines());
        QSignalSpy found(&discovery, &Discovery::found);
        QSignalSpy finished(&discovery, &Discovery::finished);
        QVERIFY(discovery.start({u"https://192.168.1.20:443"_s}));
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(seam.engineAsked, QStringList{u"https://192.168.1.20"_s});
        QCOMPARE(found.size(), 1);
        const QString listed =
            qvariant_cast<Discovery::Device>(found.constFirst().constFirst()).address.toString(QUrl::FullyEncoded);
        QCOMPARE(listed, u"https://192.168.1.20:443"_s);
        QVERIFY(core::kvm::portWasTyped(listed));
    }

    void aSearchTypedWithHttpsAsksAnEngineOverTlsAlone_data()
    {
        QTest::addColumn<QStringList>("scopes");
        const QString typed = u"https://192.168.1.20"_s;
        const QString range = u"192.168.1.20-192.168.1.20"_s;
        QTest::newRow("alone") << QStringList{typed};
        // (An overlapping range before or after it does not undo that, as of the families' questions.)
        QTest::newRow("with a range over it") << QStringList{typed, range};
        QTest::newRow("after a range over it") << QStringList{range, typed};
    }

    void aSearchTypedWithHttpsAsksAnEngineOverTlsAlone()
    {
        // T35: a search typed with https:// asks a PC's engine at its TLS port alone, and lists none that answers only
        // the plain way.
        QFETCH(QStringList, scopes);
        Seam seam;
        seam.atEngines.insert(u"https://192.168.1.20:16993"_s, foundAs(Kind::Nothing, true));
        seam.atEngines.insert(u"http://192.168.1.20:16992"_s, foundAs(Kind::Amt));
        Discovery discovery(seam.families(), seam.engines());
        QSignalSpy found(&discovery, &Discovery::found);
        QSignalSpy finished(&discovery, &Discovery::finished);
        QVERIFY(discovery.start(scopes));
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(seam.engineAsked, QStringList{u"https://192.168.1.20:16993"_s});
        QVERIFY(found.isEmpty());
    }

    void overlappingScopesJudgeTheFallbackAtTheEnginesTlsPort()
    {
        // T36: a scope typed at 443 and a range over the same address: the engine is asked at its own two ports alone
        // (its families' address is asked the families' questions), and its plain port is judged by its TLS port,
        // which did not answer in time: listed at its TLS address, and not at the plain one.
        Seam seam;
        seam.atEngines.insert(u"https://192.168.1.20"_s, foundAs(Kind::Nothing, true));
        seam.atEngines.insert(u"https://192.168.1.20:16993"_s, foundAs(Kind::Nothing, false, "its certificate"_ba));
        seam.atEngines.insert(u"http://192.168.1.20:16992"_s, foundAs(Kind::Amt));
        Discovery discovery(seam.families(), seam.engines());
        QSignalSpy found(&discovery, &Discovery::found);
        QSignalSpy finished(&discovery, &Discovery::finished);
        QVERIFY(discovery.start({u"192.168.1.20:443"_s, u"192.168.1.20-192.168.1.20"_s}));
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(seam.engineAsked, (QStringList{u"https://192.168.1.20:16993"_s, u"http://192.168.1.20:16992"_s}));
        QCOMPARE(found.size(), 1);
        const auto device = qvariant_cast<Discovery::Device>(found.constFirst().constFirst());
        QCOMPARE(device.kind, Kind::Amt);
        QCOMPARE(device.address.toString(QUrl::FullyEncoded), u"https://192.168.1.20:16993"_s);
    }

    // L1 (P5's root in a search; 3-F2): a PC whose engine answers the plain way alone, beside its TLS port where
    // nothing listens, which Windows refuses only after it has called again, later than the search's let-in: that port
    // is asked once more, given an adding's let-in, its refusal is heard, and the PC is listed at its plain address,
    // where Add finds it (it was listed at its TLS address, where Add said that nothing answers). By the program's own
    // probe at the search's own paces, at stand-in ports.
    void aSearchListsAPlainEngineBesideATlsPortRefusedLateAtItsPlainAddress()
    {
        AmtByHand plain;
        QVERIFY(plain.isListening());
        const quint16 tlsPort = nobodyListens();
        QVERIFY(tlsPort != 0);
        // (The engine's two places at the address searched, at the stand-ins' ports here.)
        const quint16 plainPort = plain.port();
        const auto asking = [tlsPort, plainPort](const KvmProbe::Pace& pace) -> Discovery::Probe {
            return [tlsPort, plainPort, pace](const QUrl& place, QObject* lifetime,
                                              std::function<void(KvmProbe::Found)> done) {
                QUrl here = place;
                here.setHost(u"127.0.0.1"_s);
                here.setPort(place.scheme() == "https"_L1 ? tlsPort : plainPort);
                // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): owned by the attempt's Qt lifetime
                auto* probe = new KvmProbe(pace, lifetime);
                probe->askForAnEngine(here, std::move(done));
            };
        };
        Seam seam;
        Discovery discovery(seam.families(), asking(Discovery::searchPace()), asking(Discovery::tlsAgainPace()));
        QSignalSpy found(&discovery, &Discovery::found);
        QSignalSpy finished(&discovery, &Discovery::finished);
        QVERIFY(discovery.start({u"192.168.1.20"_s}));
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 30'000);
        QCOMPARE(found.size(), 1);
        const auto device = qvariant_cast<Discovery::Device>(found.constFirst().constFirst());
        QCOMPARE(device.kind, Kind::Amt);
        QCOMPARE(device.address.toString(QUrl::FullyEncoded), u"http://192.168.1.20:16992"_s);
    }

    // L1: a search asks an engine's TLS port once more only where its line was neither let in nor refused within the
    // search's let-in (no certificate shown), beside a plain port where an engine answered, and once: a search of
    // addresses where no engine answers is not kept waiting the longer.
    void aSearchAsksAnEnginesTlsPortAgainOnlyBesideAnEngineAndOnce_data()
    {
        QTest::addColumn<bool>("engineThePlainWay");
        QTest::addColumn<QByteArray>("shownOverTls");
        QTest::addColumn<bool>("refusedWhenAskedAgain");
        QTest::addColumn<int>("askedAgain");
        QTest::addColumn<QString>("listedAt"); // empty: not listed
        const QString plain = u"http://192.168.1.20:16992"_s;
        const QString secure = u"https://192.168.1.20:16993"_s;
        QTest::newRow("beside an engine, refused when asked again") << true << QByteArray() << true << 1 << plain;
        QTest::newRow("beside an engine, silent again") << true << QByteArray() << false << 1 << secure;
        QTest::newRow("beside an engine, its TLS handshake failed")
            << true << "its certificate"_ba << true << 0 << secure;
        QTest::newRow("beside no engine") << false << QByteArray() << true << 0 << QString();
    }
    void aSearchAsksAnEnginesTlsPortAgainOnlyBesideAnEngineAndOnce()
    {
        QFETCH(bool, engineThePlainWay);
        QFETCH(QByteArray, shownOverTls);
        QFETCH(bool, refusedWhenAskedAgain);
        QFETCH(int, askedAgain);
        QFETCH(QString, listedAt);
        const QString secure = u"https://192.168.1.20:16993"_s;
        Seam seam;
        seam.atEngines.insert(secure, foundAs(Kind::Nothing, false, shownOverTls));
        seam.atEngines.insert(u"http://192.168.1.20:16992"_s,
                              foundAs(engineThePlainWay ? Kind::Amt : Kind::SomethingElse));
        seam.atTlsAgain = foundAs(Kind::Nothing, refusedWhenAskedAgain);
        Discovery discovery(seam.families(), seam.engines(), seam.again());
        QSignalSpy found(&discovery, &Discovery::found);
        QSignalSpy finished(&discovery, &Discovery::finished);
        QVERIFY(discovery.start({u"192.168.1.20"_s}));
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(seam.engineAsked, (QStringList{secure, u"http://192.168.1.20:16992"_s}));
        QCOMPARE(seam.askedAgain, QStringList(askedAgain, secure));
        if (listedAt.isEmpty()) {
            QVERIFY(found.isEmpty());
            return;
        }
        QCOMPARE(found.size(), 1);
        const auto device = qvariant_cast<Discovery::Device>(found.constFirst().constFirst());
        QCOMPARE(device.kind, Kind::Amt);
        QCOMPARE(device.address.toString(QUrl::FullyEncoded), listedAt);
    }

    // 3-F11: a scope at an engine's TLS port and another at its host are two targets, and each finds the engine at that
    // port: it is listed once.
    void anEngineFoundByTwoScopesIsListedOnce()
    {
        const QString secure = u"https://192.168.1.20:16993"_s;
        Seam seam;
        seam.atEngines.insert(secure, foundAs(Kind::Amt));
        Discovery discovery(seam.families(), seam.engines());
        QSignalSpy found(&discovery, &Discovery::found);
        QSignalSpy finished(&discovery, &Discovery::finished);
        QVERIFY(discovery.start({u"192.168.1.20"_s, u"192.168.1.20:16993"_s}));
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(seam.engineAsked.count(secure), 2);
        QCOMPARE(found.size(), 1);
        QCOMPARE(qvariant_cast<Discovery::Device>(found.constFirst().constFirst()).address.toString(QUrl::FullyEncoded),
                 secure);
    }

    // 030e-N1: listed once by its kind and its address. A KVM of a known family that answers at an engine's TLS port,
    // typed so, and the engine a range over its host infers there, are two finds, and each is listed. (By the address
    // alone, whichever came second was not.)
    void aKvmAndAnEngineAtOneAddressAreEachListed()
    {
        const QString secure = u"https://192.168.1.20:16993"_s;
        Seam seam;
        seam.atEngines.insert(secure, foundAs(Kind::Amt));
        const Discovery::Probe families = [&secure](const QUrl& place, QObject*,
                                                    const std::function<void(KvmProbe::Found)>& done) {
            done(place.toString(QUrl::FullyEncoded) == secure ? foundAs(Kind::Kvmd) : foundAs(Kind::Nothing, true));
        };
        Discovery discovery(families, seam.engines());
        QSignalSpy found(&discovery, &Discovery::found);
        QSignalSpy finished(&discovery, &Discovery::finished);
        QVERIFY(discovery.start({u"192.168.1.20"_s, secure}));
        QTRY_COMPARE(finished.size(), 1);
        QList<Kind> kinds;
        for (const QList<QVariant>& one : found) {
            const auto device = qvariant_cast<Discovery::Device>(one.constFirst());
            QCOMPARE(device.address.toString(QUrl::FullyEncoded), secure);
            kinds.append(device.kind);
        }
        std::ranges::sort(kinds);
        QCOMPARE(kinds, (QList<Kind>{Kind::Kvmd, Kind::Amt}));
    }

    // F5 of the outside code review of 0.4.0: a target is counted done once each of its finds is said. Its KVM was
    // said, a handler turned the event loop meanwhile (a box that opened), the last other target ended the search in
    // it, and the engine found at the same address was never said.
    void aSearchEndsOnlyOnceEveryFindOfATargetIsSaid()
    {
        const QString secure = u"https://192.168.1.20:16993"_s;
        Seam seam;
        seam.atEngines.insert(secure, foundAs(Kind::Amt));
        const Discovery::Probe families = [&secure](const QUrl& place, QObject* context,
                                                    const std::function<void(KvmProbe::Found)>& done) {
            const QString at = place.toString(QUrl::FullyEncoded);
            const bool first = at == secure;
            const KvmProbe::Found found =
                first || at.startsWith(u"https://192.168.1.21"_s) ? foundAs(Kind::Kvmd) : foundAs(Kind::Nothing, true);
            QTimer::singleShot(first ? 20 : 150, context, [done, found] { done(found); });
        };
        Discovery discovery(families, seam.engines());
        QList<std::pair<QString, Kind>> said;
        int finished = 0;
        int saidWhenFinished = -1;
        connect(&discovery, &Discovery::found, this, [&said](const Discovery::Device& device) {
            said.append({device.address.toString(QUrl::FullyEncoded), device.kind});
            if (said.size() == 1) {
                QTest::qWait(500);
            }
        });
        connect(&discovery, &Discovery::finished, this, [&] {
            ++finished;
            saidWhenFinished = static_cast<int>(said.size());
        });
        QVERIFY(discovery.start({secure, u"192.168.1.21"_s}));
        QTRY_COMPARE_WITH_TIMEOUT(finished, 1, 10'000);
        QVERIFY2(said.contains(std::pair{secure, Kind::Amt}), "the engine at the first target's address was not said");
        QVERIFY(said.contains(std::pair{secure, Kind::Kvmd}));
        QCOMPARE(said.size(), 3);
        QCOMPARE(saidWhenFinished, 3);
    }
};

QTEST_GUILESS_MAIN(TestAmtAdding)
#include "test_amt_adding.moc"
