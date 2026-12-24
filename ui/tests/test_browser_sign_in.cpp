#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMessageAuthenticationCode>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

#include <qkvm/core/server_types.h>
#include <qkvm/core/settings.h>

#include "app_lock.h"
#include "memory_secrets.h"
#include "server_session.h"
#include "server_source.h"
#include "session_view.h"
#include "stand_in.h"
#include "wall_view.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::StandIn;

namespace {

constexpr const char* notKnownHere = "This sign-in is not known here: it took too long, was finished already, or qKVM "
                                     "was restarted. Begin it again.";

QByteArray json(const QJsonObject& said)
{
    return QJsonDocument(said).toJson(QJsonDocument::Compact);
}

QJsonObject account(const QString& id, const QString& name, const QString& role = u"operator"_s)
{
    return {
        {u"id"_s, id},     {u"name"_s, name},        {u"role"_s, role},  {u"totp"_s, false}, {u"must_enroll"_s, false},
        {u"sso"_s, false}, {u"recovery_codes"_s, 0}, {u"token"_s, false}};
}

Answered refusal(int status, const char* code, const char* message, const QByteArray& wait = {})
{
    Answered refused{status,
                     json({{u"code"_s, QString::fromLatin1(code)}, {u"message"_s, QString::fromLatin1(message)}})};
    if (!wait.isEmpty()) {
        refused.more.append("Retry-After: " + wait);
    }
    return refused;
}

core::testing::Tls tls(const char* name)
{
    const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
    return {folder + QLatin1StringView(name) + u".crt"_s, folder + QLatin1StringView(name) + u".key"_s};
}

// A qKVM 0.5.0 as far as a sign-in in the browser goes, answered as the web app answers it (its
// app/qkvm/handoff.py and server.py, w050-handoff b38999887; the contract is API-CHANGES-0.5.0): it has one request at
// a time, knows whoever asks by the verifier alone, works out the code of it, the id and the address it was told, from
// the first question on (change 1 of 2026-12-22), and gives one session, once, when somebody typed that code: the one
// of the program the test has them read (`reads`), signed in as `yes`.
class Wall050 {
public:
    explicit Wall050(std::optional<core::testing::Tls> with = {}, quint16 port = 0)
        : m_server(with ? std::make_unique<StandIn>([this](const Asked& asked) { return answer(asked); }, *with, port)
                        : std::make_unique<StandIn>([this](const Asked& asked) { return answer(asked); }, port))
    {}

    // As a qKVM answers this: its own, and what a machine in the middle hands on to it.
    Answered answers(const Asked& asked) { return answer(asked); }
    QString address() const { return m_server->address(); }
    quint16 port() const { return m_server->serverPort(); }
    StandIn& server() { return *m_server; }
    qsizetype count(const QByteArray& path) const
    {
        return std::ranges::count_if(m_server->asked, [&path](const Asked& one) { return one.path == path; });
    }
    qsizetype polls() const { return count("/api/v1/handoff/poll"); }
    qsizetype begins() const { return count("/api/v1/handoff/begin"); }
    QByteArray page() const { return address().toLatin1() + "/#handoff=" + id; }

    std::optional<bool> handoff = true; // of its session answer; nothing: a server before 0.5.0
    bool locked = false;
    QJsonValue at = QJsonValue::Null;
    int expiresIn = 300;
    std::optional<QJsonObject> yes; // whose the code is typed as
    std::function<QString()> reads; // the code read off the program, to be typed; empty: none is shown
    std::function<std::optional<Answered>(int)> poll; // the answer to the so-many-eth poll; nothing: as it is
    std::optional<Answered> begin;
    int pollAfterMs = 0;

    QByteArray id;
    QByteArray challenge;
    QString told;       // where the program said it is connected to, as the page names it
    QString code;       // worked out here at the first question; empty before it
    int wrongCodes = 0; // typed for it that were not that one
    QStringList verifiers;
    int out = 0;     // polls it is at work on
    int mostOut = 0; // the most at once
    QHash<QByteArray, QJsonObject> sessions;

private:
    Answered answer(const Asked& asked)
    {
        const QJsonObject sent = QJsonDocument::fromJson(asked.body).object();
        const QByteArray cookie = asked.headers.value("cookie");
        const QByteArray session = cookie.startsWith("qkvm_session=") ? cookie.sliced(13) : QByteArray();
        if (asked.path == "/healthz") {
            return {200, json({{u"status"_s, u"ok"_s},
                               {u"version"_s, handoff ? u"0.5.0"_s : u"0.4.1"_s},
                               {u"api"_s, QJsonArray{u"v1"_s}},
                               {u"locked"_s, locked}})};
        }
        if (asked.path == "/api/v1/session") {
            QJsonObject said{{u"initialized"_s, true},
                             {u"authenticated"_s, sessions.contains(session)},
                             {u"ask_name"_s, true},
                             {u"user"_s, sessions.contains(session) ? QJsonValue(sessions.value(session))
                                                                    : QJsonValue(QJsonValue::Null)}};
            if (handoff) {
                said[u"handoff"_s] = *handoff;
            }
            return {200, json(said)};
        }
        if (asked.path == "/api/v1/login") {
            return signedIn(account(u"u1"_s, sent["name"_L1].toString()), {{u"ok"_s, true}});
        }
        if (asked.path == "/api/v1/logout") {
            sessions.remove(session);
            return {200, R"({"ok": true})"};
        }
        if (asked.path == "/api/v1/handoff/begin") {
            if (begin) {
                return *begin;
            }
            static const QRegularExpression sha256(u"\\A[A-Za-z0-9_-]{43}\\z"_s);
            // (As the wall's is_an_address: a port where it is not the scheme's own.)
            static const QRegularExpression origin(
                uR"(\A(?:http://(?!.*:80\z)|https://(?!.*:443\z))(?:[a-z0-9_][a-z0-9._-]*|\[[0-9a-f:]*:[0-9a-f:]*\]))"
                uR"((?::[1-9][0-9]{0,4})?\z)"_s);
            if (!sha256.match(sent["challenge"_L1].toString()).hasMatch() ||
                !origin.match(sent["wall"_L1].toString()).hasMatch() || sent.size() != 2) {
                return refusal(422, "invalid", "Not of the shape of a beginning.");
            }
            challenge = sent["challenge"_L1].toString().toLatin1();
            told = sent["wall"_L1].toString();
            code.clear();
            id = QCryptographicHash::hash(challenge, QCryptographicHash::Sha256)
                     .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
            m_polled = 0;
            return {200, json({{u"id"_s, QString::fromLatin1(id)},
                               {u"expires_in"_s, expiresIn},
                               {u"interval"_s, 3},
                               {u"at"_s, at}})};
        }
        if (asked.path == "/api/v1/handoff/poll") {
            Answered said = polled(sent);
            ++out;
            mostOut = std::max(mostOut, out);
            said.afterMs = std::max(said.afterMs, pollAfterMs);
            said.whenOver = [this] { --out; };
            return said;
        }
        if (!sessions.contains(session)) {
            return refusal(401, "unauthorized", "Sign in first.");
        }
        if (asked.path == "/api/v1/wall") {
            return {200, R"({"interval": 0.25, "devices": []})"};
        }
        return {200, "{}"};
    }

    Answered polled(const QJsonObject& sent)
    {
        const QString verifier = sent["verifier"_L1].toString();
        if (!verifiers.contains(verifier)) {
            verifiers.append(verifier);
        }
        if (const std::optional<Answered> scripted = poll ? poll(++m_polled) : std::nullopt) {
            return *scripted;
        }
        const QByteArray proof = QCryptographicHash::hash(verifier.toLatin1(), QCryptographicHash::Sha256)
                                     .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        if (id.isEmpty() || sent["id"_L1].toString().toLatin1() != id || proof != challenge) {
            return refusal(404, "not_found", notKnownHere);
        }
        const auto waiting = [] { return Answered{200, R"({"state": "waiting", "left": 280})"}; };
        if (code.isEmpty()) {
            code = codeOf(verifier.toLatin1(), id, told.toLatin1());
            return waiting(); // (nobody could say yes before this one)
        }
        const QString typed = yes && reads ? reads() : QString();
        if (typed.isEmpty()) {
            return waiting();
        }
        if (typed != code) {
            ++wrongCodes;
            return waiting();
        }
        id.clear(); // (once, and once only)
        return signedIn(*yes, {{u"state"_s, u"signed_in"_s}, {u"lasts"_s, 28790}});
    }

    // (Worked out here as the contract writes it, and not with the program's own.)
    static QString codeOf(const QByteArray& verifier, const QByteArray& of, const QByteArray& wall)
    {
        const QByteArray said = QMessageAuthenticationCode::hash("qkvm-handoff-1\n" + of + "\n" + wall, verifier,
                                                                 QCryptographicHash::Sha256);
        quint64 left = 0;
        for (const char byte : said) {
            left = (left * 256 + static_cast<quint8>(byte)) % 25'600'000'000ULL;
        }
        QString written;
        for (int digit = 0; digit < 8; ++digit) {
            written.prepend(QLatin1Char("BCDFGHJKLMNPQRSTVWXZ"[left % 20]));
            left /= 20;
            if (digit == 3) {
                written.prepend(u'-');
            }
        }
        return written;
    }

    Answered signedIn(const QJsonObject& user, QJsonObject said)
    {
        const QByteArray session = "session-" + QByteArray::number(++m_given);
        sessions.insert(session, user);
        said[u"user"_s] = user;
        return {200, json(said), "application/json", {"Set-Cookie: qkvm_session=" + session + "; Path=/; HttpOnly"}};
    }

    int m_polled = 0;
    int m_given = 0;
    std::unique_ptr<StandIn> m_server;
};

// This PC and one server of its, with a browser that only notes what it was handed: none is ever opened.
struct ThisPc {
    ThisPc()
    {
        source.openPagesWith([this](const QUrl& page) {
            opened.append(QString::fromLatin1(page.toEncoded()));
            return browserThere;
        });
        source.setBrowserSecondMs(10);
        QObject::connect(&source, &ui::Source::entered, &source,
                         [this](const core::Account& who) { entered.append(who.id); });
    }

    // To where somebody signs in there, whoever is at its page reading the code off this program.
    [[nodiscard]] bool comeTo(Wall050& wall) { return comeTo(wall, wall.address()); }
    // (`through`: the address it is come to at, a machine's in the middle.)
    [[nodiscard]] bool comeTo(Wall050& wall, const QString& through)
    {
        wall.reads = [this] { return source.shown().browserCode; };
        source.connectTo(through);
        return QTest::qWaitFor([this] { return stage() == "signIn"_L1 && !source.shown().busy; }, 20'000);
    }
    // As somebody signs in there with a password, and out again.
    [[nodiscard]] bool useWithAPassword(Wall050& wall)
    {
        if (!comeTo(wall)) {
            return false;
        }
        source.signIn(u"anna"_s, u"correct horse"_s, {}, false);
        if (!QTest::qWaitFor([this] { return stage() == "wall"_L1; }, 20'000)) {
            return false;
        }
        source.signOut();
        entered.clear();
        return stage() == "signIn"_L1;
    }
    QString stage() const { return source.shown().stage; }

    QTemporaryDir folder;
    core::Settings settings{folder.filePath(u"settings.json"_s)};
    core::testing::MemorySecrets secrets;
    ui::ServerSource source{u"a1b2c3d4"_s, settings, secrets, 100};
    QStringList opened;
    QStringList entered;
    bool browserThere = true;
};

QStringList* heardByTheLog = nullptr;

} // namespace

// "Sign in in your browser" as the program does it with one server (0.5.0; API-CHANGES-0.5.0, "What the desktop must
// check and do", whose numbers stand beside the cases). What a server may answer, held to its shape, is
// test_core_server_client_handoff's.
class TestBrowserSignIn : public QObject {
    Q_OBJECT

private slots:
    void itIsOfferedOnlyWhereTheServerSaysItTakesOne()
    {
        for (const std::optional<bool> says :
             {std::optional<bool>(true), std::optional<bool>(false), std::optional<bool>()}) {
            Wall050 wall;
            wall.handoff = says;
            ThisPc pc;
            QVERIFY(pc.comeTo(wall));
            QCOMPARE(pc.source.shown().browserOffered, says == true);
            QCOMPARE(pc.source.shown().browserUnknown, !says);
            // Nothing is begun, and no browser opened, before somebody presses; nor where it is not offered.
            QTest::qWait(100);
            QCOMPARE(wall.begins(), 0);
            pc.source.signInInBrowser(false);
            if (says == true) {
                QTRY_COMPARE(pc.stage(), u"browser"_s);
                QCOMPARE(wall.begins(), 1);
            } else {
                QTest::qWait(100);
                QCOMPARE(pc.stage(), u"signIn"_s);
                QCOMPARE(wall.begins(), 0);
            }
            QCOMPARE(pc.opened.size(), says == true ? 1 : 0);
        }
    }

    // At an address of one network adapter, which no browser opens, it is not offered, and that is said. (By the rule
    // alone: no connection of Qt's comes to one, which takes the zone's "%25" for a part of its name.)
    void whereNoBrowserOpensTheAddressItIsNotOffered()
    {
        using Way = ui::ServerSource::BrowserWay;
        const QUrl zoned = core::ServerClient::addressFrom(u"http://[fe80::1%25eth0]:8787"_s).value();
        const QUrl plain = core::ServerClient::addressFrom(u"http://[fe80::1]:8787"_s).value();
        QCOMPARE(ui::ServerSource::browserWayAt(zoned, true), Way::NotAtThisAddress);
        QCOMPARE(ui::ServerSource::browserWayAt(plain, true), Way::Offered);
        // Where the server takes none, that is what is said, whatever the address.
        for (const std::optional<bool> says : {std::optional<bool>(false), std::optional<bool>()}) {
            QCOMPARE(ui::ServerSource::browserWayAt(zoned, says), Way::None);
            QCOMPARE(ui::ServerSource::browserWayAt(plain, says), Way::None);
        }
    }

    // An IPv6 address, as it goes to the server, onto the screen and into the code.
    void atAnIpv6AddressItIsAsAtAnyOther()
    {
        Wall050 wall;
        QVERIFY(wall.server().alsoAt(QHostAddress(QHostAddress::LocalHostIPv6)));
        wall.yes = account(u"u7"_s, u"berta"_s);
        const QString at = u"http://[::1]:%1"_s.arg(wall.port());
        ThisPc pc;
        // (Written longer than a browser writes it.)
        QVERIFY(pc.comeTo(wall, u"http://[0:0:0:0:0:0:0:1]:%1/"_s.arg(wall.port())));
        QVERIFY(pc.source.shown().browserOffered && !pc.source.shown().browserNotHere);
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
        QCOMPARE(wall.told, at);
        QCOMPARE(wall.wrongCodes, 0);
        QCOMPARE(pc.opened.size(), 1);
        QVERIFY(pc.opened[0].startsWith(at + u"/#handoff="_s));
    }

    // (1, 2, 4, 5, 6, 8): begun behind the question what answers there, its own page opened once, its code shown, and
    // whoever said yes signed in with the session they were given; nothing of it kept, logged or in the page's address.
    void whoeverSaysYesInTheBrowserIsSignedInHere()
    {
        QStringList logged;
        heardByTheLog = &logged;
        const auto before = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& said) {
            if (heardByTheLog != nullptr) {
                heardByTheLog->append(said);
            }
        });
        const auto restore = qScopeGuard([before] {
            qInstallMessageHandler(before);
            heardByTheLog = nullptr;
        });
        Wall050 wall;
        ThisPc pc;
        pc.source.tellTheTimeWith([] { return QDateTime(QDate(2026, 12, 21), QTime(14, 30)); });
        QVERIFY(pc.comeTo(wall));
        const qsizetype asked = wall.server().asked.size();
        pc.source.signInInBrowser(false);
        QVERIFY(pc.source.shown().busy);
        QTRY_COMPARE(pc.stage(), u"browser"_s);
        QCOMPARE(wall.server().asked[asked].path, QByteArray("/healthz"));
        QCOMPARE(wall.server().asked[asked + 1].path, QByteArray("/api/v1/handoff/begin"));
        QCOMPARE(pc.opened, QStringList{QString::fromLatin1(wall.page())});
        QTRY_VERIFY(!wall.code.isEmpty());
        const ui::SessionView::Shown shown = pc.source.shown();
        const QString code = shown.browserCode;
        QCOMPARE(code, wall.code);
        QCOMPARE(shown.browserConnectedTo, wall.address());
        QCOMPARE(wall.told, wall.address());
        QCOMPARE(shown.browserPlace, wall.address());
        QVERIFY(!shown.browserElsewhere && shown.browserOpened && !shown.browserFailed);
        QCOMPARE(shown.browserUntil, QLocale::system().toString(QTime(14, 35), QLocale::ShortFormat));
        QTRY_VERIFY(wall.polls() >= 3);
        QVERIFY(pc.entered.isEmpty());

        wall.yes = account(u"the-account-of-berta"_s, u"berta"_s, u"admin"_s);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
        QCOMPARE(pc.entered, QStringList{u"the-account-of-berta"_s});
        QCOMPARE(pc.source.shown().account, u"berta"_s);
        QCOMPARE(pc.source.shown().role, u"admin"_s);
        QVERIFY(pc.source.shown().browserCode.isEmpty());
        QTRY_VERIFY(wall.count("/api/v1/wall") > 0);
        const qsizetype polls = wall.polls();
        QTest::qWait(150);
        QCOMPARE(wall.polls(), polls);
        QCOMPARE(wall.begins(), 1);
        QCOMPARE(pc.opened.size(), 1);

        // One verifier, in the polls and nowhere else.
        QCOMPARE(wall.verifiers.size(), 1);
        const QString verifier = wall.verifiers.constFirst();
        QCOMPARE(verifier.size(), 43);
        QFile written(pc.folder.filePath(u"settings.json"_s));
        QVERIFY(written.open(QIODevice::ReadOnly));
        const QString kept = QString::fromUtf8(written.readAll()) + pc.opened.join(u' ') + logged.join(u' ');
        for (const QString& secret : {verifier, code, u"session-1"_s, u"the-account-of-berta"_s}) {
            QVERIFY2(!kept.contains(secret), qPrintable(secret));
        }
        // Nor is the code told to the server, which has its own.
        for (const Asked& one : wall.server().asked) {
            QVERIFY(!one.body.contains(code.toLatin1()));
        }
        QVERIFY(pc.secrets.all.isEmpty());
        for (const Asked& one : wall.server().asked) {
            QVERIFY(one.path == "/api/v1/handoff/poll" || !one.body.contains(verifier.toLatin1()));
        }
    }

    void itsSessionIsKeptOnlyWhereThatWasAskedFor()
    {
        Wall050 wall;
        wall.yes = account(u"u7"_s, u"berta"_s);
        ThisPc pc;
        QVERIFY(pc.comeTo(wall));
        pc.source.signInInBrowser(true);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
        QCOMPARE(pc.secrets.all.size(), 1);
        QCOMPARE(pc.secrets.all.constBegin().value(), QByteArray("session-1"));
        QVERIFY(pc.secrets.all.constBegin().key().startsWith(u"session at "_s));
        // And this PC comes back in with it.
        ui::ServerSource later(u"e5f60718"_s, pc.settings, pc.secrets, 100);
        later.connectTo(wall.address());
        QTRY_COMPARE(later.shown().stage, u"wall"_s);
        QCOMPARE(later.shown().account, u"berta"_s);
    }

    // (3)
    void anotherAddressIsSaidBeforeAnyBrowserOpens()
    {
        Wall050 wall;
        wall.at = u"https://kvm.example.org:8443"_s;
        ThisPc pc;
        QVERIFY(pc.comeTo(wall));
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"browser"_s);
        QTRY_VERIFY(wall.polls() >= 2);
        QVERIFY(pc.opened.isEmpty());
        QVERIFY(pc.source.shown().browserElsewhere && !pc.source.shown().browserOpened);
        QCOMPARE(pc.source.shown().browserPlace, u"https://kvm.example.org:8443"_s);
        QVERIFY(pc.source.shown().browserCode.isEmpty());
        // (What it is connected to is the server as it is spoken to, whatever `at` says.)
        QCOMPARE(pc.source.shown().browserConnectedTo, wall.address());
        QCOMPARE(wall.told, wall.address());
        pc.source.openTheBrowserPage();
        QCOMPARE(pc.opened, QStringList{u"https://kvm.example.org:8443/#handoff="_s + QString::fromLatin1(wall.id)});
        QCOMPARE(pc.source.shown().browserCode, wall.code);
        QVERIFY(pc.source.shown().browserOpened);
        // (The next one says it again.)
        pc.source.cancelBrowserSignIn();
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"browser"_s);
        QVERIFY(!pc.source.shown().browserOpened);
        QCOMPARE(pc.opened.size(), 1);
    }

    // The first question goes at once, whether or not the page is open yet: before it the server takes no code. The
    // next one waits as long as the server said.
    void itIsAskedOfAtOnceAndThenEverySoOften()
    {
        for (const bool elsewhere : {false, true}) {
            Wall050 wall;
            if (elsewhere) {
                wall.at = u"https://kvm.example.org"_s;
            }
            ThisPc pc;
            pc.source.setBrowserSecondMs(20'000); // (a pause of a minute: none of these comes by itself here)
            QVERIFY(pc.comeTo(wall));
            pc.source.signInInBrowser(false);
            QTRY_COMPARE(pc.stage(), u"browser"_s);
            QTRY_COMPARE(wall.polls(), 1);
            QTRY_VERIFY(!wall.code.isEmpty());
            QTest::qWait(150);
            QCOMPARE(wall.polls(), 1);
        }
    }

    // A machine that plays the wall hands on the real one's id, so that the person says yes for it on their own page.
    // Where it tells the real wall something else than the program said, the code the program shows is none that wall
    // takes; where it does not, that wall's page names the machine and not itself.
    void aMachineInTheMiddleGetsNoCodeTheRealWallTakes_data()
    {
        QTest::addColumn<bool>("claimsToBeIt");
        QTest::addColumn<bool>("withItsOwn");
        QTest::newRow("it says the program is connected to the real wall") << true << false;
        QTest::newRow("and begins with a verifier of its own") << true << true;
        QTest::newRow("it begins with a verifier of its own alone") << false << true;
        QTest::newRow("it hands on what the program said") << false << false;
    }

    void aMachineInTheMiddleGetsNoCodeTheRealWallTakes()
    {
        QFETCH(const bool, claimsToBeIt);
        QFETCH(const bool, withItsOwn);
        const QString its = u"dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk"_s;
        Wall050 real;
        StandIn between([&](const Asked& asked) {
            Asked on = asked;
            QJsonObject said = QJsonDocument::fromJson(asked.body).object();
            if (asked.path == "/api/v1/handoff/begin") {
                if (claimsToBeIt) {
                    said[u"wall"_s] = real.address();
                }
                if (withItsOwn) {
                    said[u"challenge"_s] = u"E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"_s;
                }
                on.body = json(said);
            } else if (withItsOwn && asked.path == "/api/v1/handoff/poll") {
                said[u"verifier"_s] = its;
                on.body = json(said);
            }
            return real.answers(on);
        });
        ThisPc pc;
        QVERIFY(pc.comeTo(real, between.address()));
        pc.source.signInInBrowser(true);
        QTRY_COMPARE(pc.stage(), u"browser"_s);
        QTRY_VERIFY(!real.code.isEmpty());
        QCOMPARE(pc.source.shown().browserConnectedTo, between.address());
        QCOMPARE(real.told, claimsToBeIt ? real.address() : between.address());
        QVERIFY(real.address() != between.address());
        const bool handedOn = !claimsToBeIt && !withItsOwn;
        QCOMPARE(pc.source.shown().browserCode == real.code, handedOn);

        real.yes = account(u"u7"_s, u"berta"_s, u"admin"_s);
        if (handedOn) {
            // (Named on the page, which asks about it. Whoever says yes all the same is in, there and here.)
            QTRY_COMPARE(pc.stage(), u"wall"_s);
            QCOMPARE(real.wrongCodes, 0);
        } else {
            QTRY_VERIFY(real.wrongCodes >= 3);
            QVERIFY(real.sessions.isEmpty());
            QCOMPARE(pc.stage(), u"browser"_s);
        }
    }

    // A server that sends a code of its own changes nothing of what is shown.
    void aCodeTheServerSendsIsNotShown()
    {
        Wall050 wall;
        StandIn sending([&wall](const Asked& asked) {
            Answered said = wall.answers(asked);
            if (asked.path == "/api/v1/handoff/begin") {
                QJsonObject with = QJsonDocument::fromJson(said.body).object();
                with[u"code"_s] = u"WDJB-MJHT"_s;
                said.body = json(with);
            }
            return said;
        });
        ThisPc pc;
        QVERIFY(pc.comeTo(wall, sending.address()));
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"browser"_s);
        QTRY_VERIFY(!wall.code.isEmpty());
        QCOMPARE(pc.source.shown().browserCode, wall.code);
        QVERIFY(wall.code != u"WDJB-MJHT"_s);
        wall.yes = account(u"u7"_s, u"berta"_s);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
        QCOMPARE(wall.wrongCodes, 0);
    }

    // (2)
    void aServerThatIsNotHonestHasNothingOpened()
    {
        for (const char* at : {"file:///C:/Windows/System32/calc.exe", "ms-settings:windowsupdate", "\\\\evil\\x",
                               "https://anna@evil.example", "https://kvm.example.org/login"}) {
            Wall050 wall;
            wall.at = QString::fromLatin1(at);
            ThisPc pc;
            QVERIFY(pc.comeTo(wall));
            pc.source.signInInBrowser(false);
            QTRY_VERIFY(pc.stage() == "signIn"_L1 && !pc.source.shown().busy);
            QVERIFY(!pc.source.shown().problem.isEmpty());
            pc.source.openTheBrowserPage();
            QVERIFY2(pc.opened.isEmpty(), at);
            QTest::qWait(50);
            QCOMPARE(wall.polls(), 0);
        }
    }

    void whereNoBrowserOpensThatIsSaidAndItIsTriedAgainByAPress()
    {
        Wall050 wall;
        ThisPc pc;
        pc.browserThere = false;
        QVERIFY(pc.comeTo(wall));
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"browser"_s);
        QVERIFY(pc.source.shown().browserFailed);
        pc.browserThere = true;
        pc.source.openTheBrowserPage();
        QVERIFY(!pc.source.shown().browserFailed);
        QCOMPARE(pc.opened.size(), 2);
        QCOMPARE(pc.opened[0], pc.opened[1]);
        QCOMPARE(wall.begins(), 1);
        wall.yes = account(u"u7"_s, u"berta"_s);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
    }

    // (7) One question at a time, however long its answer takes, and no sooner than the server said.
    void itIsAskedOfOneQuestionAtATimeAndNoSoonerThanTheServerSaid()
    {
        Wall050 wall;
        wall.pollAfterMs = 80; // (longer than the pause of 3 x 10 ms)
        ThisPc pc;
        QVERIFY(pc.comeTo(wall));
        pc.source.signInInBrowser(false);
        QTRY_VERIFY(wall.polls() >= 4);
        QCOMPARE(wall.mostOut, 1);
        pc.source.cancelBrowserSignIn();
        QTRY_COMPARE(wall.out, 0);

        // Asked too soon, the server says: left alone for as long as it asks. (Its seconds are true ones.)
        wall.pollAfterMs = 0;
        QElapsedTimer since;
        wall.poll = [&since](int which) -> std::optional<Answered> {
            if (which == 1) {
                since.start();
                return refusal(429, "rate_limited", "Ask again in 1 s.", "1");
            }
            return std::nullopt;
        };
        wall.yes = account(u"u7"_s, u"berta"_s);
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
        QVERIFY2(since.elapsed() >= 900, qPrintable(QString::number(since.elapsed())));
    }

    void whatSaysNothingOfTheSignInIsAskedAgain_data()
    {
        QTest::addColumn<Answered>("between");
        Answered fallen;
        fallen.hangUp = true;
        QTest::newRow("the line fell") << fallen;
        QTest::newRow("a gateway's page") << Answered{502, "<html>Bad gateway</html>", "text/html"};
        QTest::newRow("a fault of the server's") << refusal(500, "internal", "Something went wrong.");
        QTest::newRow("a state of a later server's") << Answered{200, R"({"state": "looking"})"};
    }

    void whatSaysNothingOfTheSignInIsAskedAgain()
    {
        QFETCH(const Answered, between);
        Wall050 wall;
        wall.poll = [&between](int which) {
            return which == 1 || which == 2 ? std::optional<Answered>(between) : std::nullopt;
        };
        wall.yes = account(u"u7"_s, u"berta"_s);
        ThisPc pc;
        QVERIFY(pc.comeTo(wall));
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
        QCOMPARE(wall.polls(), 4); // (the third is the first it understood, and nobody could say yes before it)
        QCOMPARE(wall.verifiers.size(), 1);
        QCOMPARE(pc.opened.size(), 1);
    }

    void whatTheServerSaysIsOverIsNotAskedOfAgain_data()
    {
        QTest::addColumn<Answered>("last");
        QTest::addColumn<QString>("problem");
        const QString ranOut = u"The code was not typed in time, or this qKVM was restarted. Begin again."_s;
        QTest::newRow("not known here") << refusal(404, "not_found", notKnownHere) << ranOut;
        QTest::newRow("No, this was not me")
            << refusal(403, "denied", "It was said not to be you.") << u"It was said not to be you."_s;
        QTest::newRow("the yes was taken back")
            << refusal(403, "stopped", "That sign-in has ended.") << u"That sign-in has ended."_s;
        QTest::newRow("locked meanwhile")
            << refusal(503, "locked", "This qKVM is locked.") << u"This qKVM is locked."_s;
        QTest::newRow("a wrong shape") << refusal(422, "invalid", "That is no id.") << u"That is no id."_s;
        QTest::newRow("a code of a later server's")
            << refusal(410, "gone_for_good", "That is over.") << u"That is over."_s;
        QTest::newRow("a yes with no session")
            << Answered{200, R"({"state": "signed_in", "user": {"id": "u7", "name": "berta", "role": "admin"}})"}
            << u"The server answered in a way this program does not understand."_s;
    }

    void whatTheServerSaysIsOverIsNotAskedOfAgain()
    {
        QFETCH(const Answered, last);
        QFETCH(const QString, problem);
        Wall050 wall;
        wall.poll = [&last](int which) { return which == 2 ? std::optional<Answered>(last) : std::nullopt; };
        ThisPc pc;
        QVERIFY(pc.comeTo(wall));
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.opened.size(), 1);
        QTRY_COMPARE(pc.stage(), u"signIn"_s);
        QCOMPARE(pc.source.shown().problem, problem);
        QVERIFY(!pc.source.shown().busy);
        QVERIFY(pc.source.shown().browserOffered);
        QTest::qWait(150);
        QCOMPARE(wall.polls(), 2);
        QVERIFY(pc.entered.isEmpty());
        QVERIFY(pc.secrets.all.isEmpty());

        // Begun again by a press, with another verifier and another page.
        wall.poll = {};
        wall.yes = account(u"u7"_s, u"berta"_s);
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
        QCOMPARE(wall.verifiers.size(), 2);
        QCOMPARE(pc.opened.size(), 2);
        QVERIFY(pc.opened[0] != pc.opened[1]);
    }

    void aRefusalToBeginIsToldWhereSomebodySignsIn()
    {
        Wall050 wall;
        wall.begin = refusal(429, "busy", "Too many sign-ins were begun here. Try again in a minute.", "60");
        ThisPc pc;
        QVERIFY(pc.comeTo(wall));
        pc.source.signInInBrowser(false);
        QTRY_VERIFY(!pc.source.shown().problem.isEmpty());
        QCOMPARE(pc.stage(), u"signIn"_s);
        QCOMPARE(pc.source.shown().problem, u"Too many sign-ins were begun here. Try again in a minute."_s);
        QVERIFY(pc.opened.isEmpty());
        // (A password goes on: this is no word of the passwords' count.)
        pc.source.signIn(u"anna"_s, u"correct horse"_s, {}, false);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
    }

    // It ends by itself a minute after its code can be typed no more, where the server says nothing of that.
    void itEndsByItselfOnceItsTimeIsOver()
    {
        Wall050 wall;
        wall.expiresIn = 40;
        ThisPc pc;
        QVERIFY(pc.comeTo(wall));
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"browser"_s);
        QElapsedTimer since;
        since.start();
        QTRY_COMPARE(pc.stage(), u"signIn"_s);
        // (40 s and a minute, at 10 ms a second here.)
        QVERIFY2(since.elapsed() >= 900, qPrintable(QString::number(since.elapsed())));
        QCOMPARE(pc.source.shown().problem,
                 u"The code was not typed in time, or this qKVM was restarted. Begin again."_s);
        // (One that was on its way as the time ran out may still come there.)
        QTest::qWait(150);
        const qsizetype polls = wall.polls();
        QTest::qWait(150);
        QCOMPARE(wall.polls(), polls);
    }

    // (7) Cancel, another server, this PC's own wall: nothing more is asked, and a yes still on its way is nothing.
    void leftItIsAskedOfNoMoreAndALateYesIsNothing_data()
    {
        QTest::addColumn<int>("way");
        QTest::newRow("cancel") << 0;
        QTest::newRow("another server") << 1;
        QTest::newRow("this PC's own wall") << 2;
    }

    void leftItIsAskedOfNoMoreAndALateYesIsNothing()
    {
        QFETCH(const int, way);
        Wall050 wall;
        wall.pollAfterMs = 150;
        wall.yes = account(u"u7"_s, u"berta"_s);
        ThisPc pc;
        QVERIFY(pc.comeTo(wall));
        pc.source.signInInBrowser(true);
        // (The second question is the first that a yes can be the answer to: it is on its way.)
        QTRY_VERIFY(wall.polls() == 2 && wall.out == 1);
        QCOMPARE(wall.sessions.size(), 1);
        if (way == 0) {
            pc.source.cancelBrowserSignIn();
        } else if (way == 1) {
            pc.source.leave();
        } else {
            pc.source.standAside();
        }
        QCOMPARE(pc.stage(), way == 0 ? u"signIn"_s : u"address"_s);
        QVERIFY(pc.source.shown().problem.isEmpty() && !pc.source.shown().busy);
        QTRY_COMPARE(wall.out, 0);
        QTest::qWait(200);
        QCOMPARE(wall.polls(), 2);
        QVERIFY(pc.entered.isEmpty());
        QVERIFY(pc.secrets.all.isEmpty());
        // Nor does this PC come in with that session when the server is named again.
        if (way == 0) {
            pc.source.leave();
        }
        const qsizetype sessions = wall.count("/api/v1/session");
        QVERIFY(pc.comeTo(wall));
        QCOMPARE(wall.count("/api/v1/session"), sessions + 1);
        QVERIFY(pc.entered.isEmpty());
    }

    // (6) Whoever knew the code said yes with an account of their own.
    void anotherAccountThanBeforeIsAskedAboutFirst()
    {
        Wall050 wall;
        ThisPc pc;
        QVERIFY(pc.useWithAPassword(wall)); // as u1
        wall.yes = account(u"u7"_s, u"berta"_s, u"admin"_s);
        pc.source.signInInBrowser(true);
        QTRY_COMPARE(pc.source.shown().browserAccount, u"berta"_s);
        QCOMPARE(pc.stage(), u"browser"_s);
        QCOMPARE(pc.source.shown().browserRole, u"admin"_s);
        // Nothing of the wall is come to, and nothing kept, before somebody here said so.
        const qsizetype walls = wall.count("/api/v1/wall");
        QTest::qWait(150);
        QVERIFY(pc.entered.isEmpty() && pc.secrets.all.isEmpty());
        QCOMPARE(wall.count("/api/v1/wall"), walls);

        // Not meant: signed out at the server, and nobody is signed in here.
        const qsizetype logouts = wall.count("/api/v1/logout");
        pc.source.useTheAccount(false);
        QCOMPARE(pc.stage(), u"signIn"_s);
        QTRY_COMPARE(wall.count("/api/v1/logout"), logouts + 1);
        QVERIFY(wall.sessions.isEmpty());
        QVERIFY(pc.entered.isEmpty());

        // Meant: in, kept as it was asked for, and the next time is no other account's.
        pc.source.signInInBrowser(true);
        QTRY_COMPARE(pc.source.shown().browserAccount, u"berta"_s);
        pc.source.useTheAccount(true);
        QCOMPARE(pc.stage(), u"wall"_s);
        QCOMPARE(pc.entered, QStringList{u"u7"_s});
        QCOMPARE(pc.secrets.all.size(), 1);
        pc.source.signOut();
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
        QCOMPARE(pc.entered, (QStringList{u"u7"_s, u"u7"_s}));
    }

    void theSameAccountIsNotAskedAboutNorOneAtAServerNobodyUsedBefore()
    {
        Wall050 wall;
        Wall050 another;
        ThisPc pc;
        QVERIFY(pc.useWithAPassword(wall));
        wall.yes = account(u"u1"_s, u"anna"_s);
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
        pc.source.leave();
        another.yes = account(u"u7"_s, u"berta"_s);
        QVERIFY(pc.comeTo(another));
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
        QCOMPARE(pc.entered, (QStringList{u"u1"_s, u"u7"_s}));
    }

    // The question left without an answer is a no: the session is no way back in.
    void anotherAccountsSessionEndsWhereTheQuestionIsLeft()
    {
        for (const bool aside : {true, false}) {
            Wall050 wall;
            ThisPc pc;
            QVERIFY(pc.useWithAPassword(wall));
            wall.yes = account(u"u7"_s, u"berta"_s);
            pc.source.signInInBrowser(true);
            QTRY_COMPARE(pc.source.shown().browserAccount, u"berta"_s);
            if (aside) {
                pc.source.standAside();
            } else {
                pc.source.leave();
            }
            QTRY_VERIFY(wall.sessions.isEmpty());
            QVERIFY(pc.comeTo(wall));
            QVERIFY(pc.entered.isEmpty() && pc.secrets.all.isEmpty());
            QVERIFY(pc.source.shown().browserAccount.isEmpty());
        }
    }

    // (9)
    void whoeverHasToSetUpASecondStepFirstIsSentToThePageAsAfterAPassword()
    {
        Wall050 wall;
        QJsonObject user = account(u"u7"_s, u"berta"_s);
        user[u"must_enroll"_s] = true;
        wall.yes = user;
        ThisPc pc;
        QVERIFY(pc.comeTo(wall));
        pc.source.signInInBrowser(true);
        QTRY_COMPARE(pc.stage(), u"address"_s);
        QVERIFY(pc.source.shown().problem.contains(u"must set up two-factor sign-in"_s));
        QVERIFY(pc.entered.isEmpty() && pc.secrets.all.isEmpty());
    }

    // When its session ends, the browser is offered again, and opened by nobody but a press.
    void whereItsSessionEndsTheBrowserIsOfferedAndNotOpened()
    {
        Wall050 wall;
        wall.yes = account(u"u7"_s, u"berta"_s);
        ThisPc pc;
        QVERIFY(pc.comeTo(wall));
        pc.source.signInInBrowser(true);
        QTRY_COMPARE(pc.stage(), u"wall"_s);
        wall.sessions.clear();
        QTRY_COMPARE(pc.stage(), u"signIn"_s);
        QVERIFY(pc.source.shown().browserOffered);
        QTest::qWait(150);
        QCOMPARE(wall.begins(), 1);
        QCOMPARE(pc.opened.size(), 1);
        QVERIFY(pc.secrets.all.isEmpty());
    }

    // (1) Another certificate between the beginning and the asking ends it: of a server Windows vouches for as told
    // where somebody signs in, of one known by its certificate as the question whether to trust the new one.
    void anotherCertificateEndsIt_data()
    {
        QTest::addColumn<bool>("vouchedFor");
        QTest::newRow("Windows vouches for both") << true;
        QTest::newRow("known by its certificate") << false;
    }

    void anotherCertificateEndsIt()
    {
        QFETCH(const bool, vouchedFor);
        const QSslConfiguration before = QSslConfiguration::defaultConfiguration();
        const auto restore = qScopeGuard([before] { QSslConfiguration::setDefaultConfiguration(before); });
        if (vouchedFor) {
            QSslConfiguration with = before;
            with.addCaCertificates(QSslCertificate::fromPath(tls("twin-one").certificateFile, QSsl::Pem));
            QSslConfiguration::setDefaultConfiguration(with);
        }
        auto wall = std::make_unique<Wall050>(tls(vouchedFor ? "twin-one" : "first"));
        ThisPc pc;
        pc.source.setBrowserSecondMs(100);
        pc.source.connectTo(wall->address());
        if (!vouchedFor) {
            QTRY_COMPARE(pc.stage(), u"trust"_s);
            pc.source.trust();
        }
        QTRY_VERIFY(pc.stage() == "signIn"_L1);
        pc.source.signInInBrowser(false);
        QTRY_COMPARE(pc.stage(), u"browser"_s);
        QVERIFY(pc.opened.value(0).startsWith(u"https://127.0.0.1:"_s));
        const quint16 port = wall->port();
        wall.reset();
        Wall050 other(tls(vouchedFor ? "twin-two" : "second"), port);
        QVERIFY(other.server().isListening());
        if (vouchedFor) {
            QTRY_COMPARE(pc.stage(), u"signIn"_s);
            QCOMPARE(pc.source.shown().problem,
                     u"This qKVM shows another certificate than when this sign-in was begun. Begin again."_s);
        } else {
            QTRY_COMPARE(pc.stage(), u"trust"_s);
            QVERIFY(!pc.source.shown().certificateBefore.isEmpty());
        }
        QCOMPARE(other.polls(), 0);
        QVERIFY(other.verifiers.isEmpty());
    }

    // The way it is wired in the program: the screens ask, and the program's own opener is handed the page.
    void theScreensAskAndTheProgramsOpenerIsHandedThePage()
    {
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        ui::SessionView view;
        ui::WallView wallView;
        ui::ServerSession session(view, wallView, settings, secrets, 100);
        QStringList opened;
        session.openPagesWith([&opened](const QUrl& page) {
            opened.append(QString::fromLatin1(page.toEncoded()));
            return true;
        });
        Wall050 wall;
        view.connectTo(wall.address());
        QTRY_VERIFY(view.browserOffered() && !view.busy());
        view.signInInBrowser(false);
        QTRY_COMPARE(view.stage(), u"browser"_s);
        QTRY_VERIFY(!wall.code.isEmpty());
        QCOMPARE(view.browserCode(), wall.code);
        QCOMPARE(view.browserConnectedTo(), wall.address());
        wall.reads = [&view] { return view.browserCode(); };
        QCOMPARE(opened, QStringList{QString::fromLatin1(wall.page())});
        view.openBrowserPage();
        QCOMPARE(opened.size(), 2);
        view.cancelBrowserSignIn();
        QCOMPARE(view.stage(), u"signIn"_s);
        view.signIn(u"anna"_s, u"correct horse"_s, {}, false);
        QTRY_COMPARE(view.stage(), u"wall"_s);
        view.signOut();
        wall.yes = account(u"u7"_s, u"berta"_s);
        view.signInInBrowser(false);
        // (Three seconds, as the server says them.)
        QTRY_COMPARE_WITH_TIMEOUT(view.browserAccount(), u"berta"_s, 20'000);
        view.answerBrowserAccount(true);
        QCOMPARE(view.stage(), u"wall"_s);
        QCOMPARE(view.account(), u"berta"_s);
    }

    // As a password's sign-in: while the app lock is closed the screens begin none, open no page and take no account.
    // It can be left: that lets nobody in.
    void whileTheProgramIsLockedNoneIsBegunNorItsPageOpened()
    {
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        core::testing::MemorySecrets locksSecrets;
        // (Where nobody has set an app password yet, it is closed.)
        ui::AppLock lock(
            locksSecrets,
            [](QByteArrayView, QByteArrayView, const std::stop_token&) -> base::Result<QByteArray> {
                return QByteArray(32, 'x');
            },
            [] { return 1000; });
        QVERIFY(lock.restricted());
        ui::SessionView view;
        ui::WallView wallView;
        Wall050 wall;
        ui::ServerSession session(view, wallView, settings, secrets, 100);
        int opened = 0;
        session.openPagesWith([&opened](const QUrl&) {
            ++opened;
            return true;
        });
        view.connectTo(wall.address());
        QTRY_VERIFY(view.browserOffered() && !view.busy());
        view.signInInBrowser(false);
        QTRY_COMPARE(view.stage(), u"browser"_s);
        QCOMPARE(opened, 1);
        session.useAppLock(lock);
        view.openBrowserPage();
        QCOMPARE(opened, 1);
        view.cancelBrowserSignIn();
        QCOMPARE(view.stage(), u"signIn"_s);
        const qsizetype begun = wall.begins();
        view.signInInBrowser(false);
        QVERIFY(!view.busy());
        QCOMPARE(view.stage(), u"signIn"_s);
        QTest::qWait(100);
        QCOMPARE(wall.begins(), begun);
        QCOMPARE(opened, 1);
    }
};

QTEST_GUILESS_MAIN(TestBrowserSignIn)
#include "test_browser_sign_in.moc"
