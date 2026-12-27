#include <functional>
#include <memory>
#include <utility>

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QTest>

#include <qkvm/core/handoff.h>
#include <qkvm/core/server_client.h>

#include "slow_way.h"
#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::SlowWay;
using core::testing::StandIn;

namespace {

constexpr const char* anId = "AbCdEfGhIjKlMnOpQrStUvWxYz0123456789-_aBcDe";
constexpr const char* aQkvm = R"({"status": "ok", "version": "0.5.0", "api": ["v1"]})";
constexpr const char* itsCookie = "Set-Cookie: qkvm_session=given-1; Path=/; HttpOnly; SameSite=Strict";

QByteArray json(const QJsonObject& said)
{
    return QJsonDocument(said).toJson(QJsonDocument::Compact);
}

// What a begin gives (API-CHANGES-0.5.0, 1), and the same with one of its fields as `value`.
QJsonObject begun()
{
    return {{u"id"_s, QString::fromLatin1(anId)},
            {u"expires_in"_s, 300},
            {u"interval"_s, 3},
            {u"at"_s, QJsonValue(QJsonValue::Null)}};
}

QByteArray begunWith(const QString& field, const QJsonValue& value)
{
    QJsonObject said = begun();
    said[field] = value;
    return json(said);
}

QJsonObject anna()
{
    return {{u"id"_s, u"u1"_s}, {u"name"_s, u"anna"_s}, {u"role"_s, u"admin"_s}, {u"token"_s, false}};
}

QByteArray signedIn(const QJsonValue& user = anna())
{
    return json({{u"state"_s, u"signed_in"_s}, {u"user"_s, user}, {u"lasts"_s, 28790}});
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

QByteArray sha256Of(const char* name)
{
    return StandIn::certificateIn(tls(name).certificateFile).digest(QCryptographicHash::Sha256);
}

// Windows vouches for the maker of the two twins, for as long as this is there: as for a server whose certificate a
// public maker signed.
class TwinsVouchedFor {
public:
    TwinsVouchedFor() : m_before(QSslConfiguration::defaultConfiguration())
    {
        QSslConfiguration with = m_before;
        with.addCaCertificates(QSslCertificate::fromPath(tls("twin-one").certificateFile, QSsl::Pem));
        QSslConfiguration::setDefaultConfiguration(with);
    }
    ~TwinsVouchedFor() { QSslConfiguration::setDefaultConfiguration(m_before); }
    TwinsVouchedFor(const TwinsVouchedFor&) = delete;
    TwinsVouchedFor& operator=(const TwinsVouchedFor&) = delete;
    TwinsVouchedFor(TwinsVouchedFor&&) = delete;
    TwinsVouchedFor& operator=(TwinsVouchedFor&&) = delete;

private:
    QSslConfiguration m_before;
};

template <typename Answer>
base::Result<Answer> answerTo(const std::function<void(std::function<void(base::Result<Answer>)>)>& ask)
{
    QList<base::Result<Answer>> answers;
    ask([&](base::Result<Answer> answer) { answers.append(std::move(answer)); });
    if (!QTest::qWaitFor([&] { return !answers.isEmpty(); }, 20000)) {
        return base::Error{"never", "The call was never answered."};
    }
    return answers.takeFirst();
}

base::Result<core::Handoff> begin(core::ServerClient& client, const core::HandoffVerifier& verifier)
{
    return answerTo<core::Handoff>([&](const auto& done) { client.beginHandoff(verifier.challenge(), done); });
}

base::Result<core::HandoffWord> poll(core::ServerClient& client, const core::Handoff& of,
                                     const core::HandoffVerifier& verifier)
{
    return answerTo<core::HandoffWord>([&](const auto& done) { client.pollHandoff(of, verifier, done); });
}

core::HandoffVerifier aVerifier()
{
    return std::move(core::HandoffVerifier::made()).value();
}

std::string codeOf(const auto& answer)
{
    return answer.ok() ? "ok" : answer.error().code;
}

} // namespace

// The sign-in in the browser as the server client has it (0.5.0; API-CHANGES-0.5.0, "What the desktop must check and
// do"): what a server answers is held to its shape, whatever it says; the page a browser is sent to is made here; and
// begin and poll go as a password does.
class TestServerClientHandoff : public QObject {
    Q_OBJECT

private slots:
    // --- the verifier (5) --------------------------------------------------------------------------------------------

    void aVerifierIsMadeAnewEachTimeAndItsChallengeIsItsSha256()
    {
        static const QRegularExpression shape(u"\\A[A-Za-z0-9_-]{43}\\z"_s);
        QSet<QString> seen;
        for (int made = 0; made < 200; ++made) {
            const base::Result<core::HandoffVerifier> verifier = core::HandoffVerifier::made();
            QVERIFY(verifier.ok());
            const QString text = verifier.value().text().toString();
            QVERIFY(shape.match(text).hasMatch());
            QVERIFY(!seen.contains(text));
            seen.insert(text);
            const QString challenge = verifier.value().challenge();
            QCOMPARE(challenge.toLatin1(),
                     QCryptographicHash::hash(text.toLatin1(), QCryptographicHash::Sha256)
                         .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
            QVERIFY(shape.match(challenge).hasMatch());
        }
    }

    // --- is it there? ------------------------------------------------------------------------------------------------

    void whetherAServerTakesOneIsReadAsItSaysIt()
    {
        const auto handoffOf = [](const QByteArray& more) {
            return core::sessionFrom(R"({"initialized": true, "authenticated": false, "user": null)" + more + "}")
                .value()
                .handoff;
        };
        QCOMPARE(handoffOf(R"(, "handoff": true)"), std::optional<bool>(true));
        QCOMPARE(handoffOf(R"(, "handoff": false)"), std::optional<bool>(false));
        // (A server before 0.5.0 says nothing of it; and only a plain yes is one.)
        QCOMPARE(handoffOf(""), std::optional<bool>());
        QCOMPARE(handoffOf(R"(, "handoff": 1)"), std::optional<bool>());
        QCOMPARE(handoffOf(R"(, "handoff": "true")"), std::optional<bool>());
    }

    // --- the code, worked out on both sides (change 1 of 2026-12-22) -------------------------------------------------

    void theCodeIsMadeOfTheVerifierTheIdAndTheAddress_data()
    {
        QTest::addColumn<QString>("wall");
        QTest::addColumn<QString>("code");
        // The contract's own values.
        QTest::newRow("a name") << u"https://kvm.example.org"_s << u"RCKG-DCWS"_s;
        QTest::newRow("numbers and a port") << u"https://192.0.2.7:8787"_s << u"KSBM-PLPZ"_s;
        QTest::newRow("IPv6") << u"http://[2001:db8::7]:8787"_s << u"QQPL-QNRG"_s;
        QTest::newRow("an IPv4 address in IPv6") << u"https://[::ffff:c000:207]"_s << u"GLBW-MQVT"_s;
    }

    void theCodeIsMadeOfTheVerifierTheIdAndTheAddress()
    {
        QFETCH(const QString, wall);
        QFETCH(const QString, code);
        const QString id = u"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdef-"_s;
        QString text = u"dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk"_s;
        const core::HandoffVerifier verifier = core::HandoffVerifier::takenFrom(text);
        QCOMPARE(verifier.challenge(), u"E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"_s);
        const base::Result<QString> made = verifier.code(id, wall);
        QCOMPARE(codeOf(made), std::string("ok"));
        QCOMPARE(made.value(), code);
        // Another in any of the three is another code.
        QVERIFY(verifier.code(id, wall + u'0').value() != code);
        QVERIFY(verifier.code(u'1' + id.sliced(1), wall).value() != code);
        QVERIFY(aVerifier().code(id, wall).value() != code);
    }

    void aCodeIsFourLettersADashAndFourLetters()
    {
        static const QRegularExpression shape(u"\\A[BCDFGHJKLMNPQRSTVWXZ]{4}-[BCDFGHJKLMNPQRSTVWXZ]{4}\\z"_s);
        QSet<QChar> seen;
        for (int made = 0; made < 200; ++made) {
            const QString code = aVerifier().code(QString::fromLatin1(anId), u"https://kvm.example.org"_s).value();
            QVERIFY2(shape.match(code).hasMatch(), qPrintable(code));
            for (const QChar letter : code) {
                seen.insert(letter);
            }
        }
        QCOMPARE(seen.size(), 21);
    }

    // An address as a browser writes where a page is from.
    void anAddressIsWrittenAsABrowserWritesIt_data()
    {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("origin");
        const auto row = [](const QString& typed, const QString& origin) {
            QTest::newRow(qPrintable(typed)) << typed << origin;
        };
        row(u"kvm.example.org"_s, u"http://kvm.example.org"_s);
        row(u"http://kvm.example.org:80/"_s, u"http://kvm.example.org"_s);
        row(u"https://kvm.example.org:443"_s, u"https://kvm.example.org"_s);
        row(u"http://kvm.example.org:443"_s, u"http://kvm.example.org:443"_s);
        row(u"https://kvm.example.org:80"_s, u"https://kvm.example.org:80"_s);
        row(u"HTTPS://KVM.Example.ORG:8443/"_s, u"https://kvm.example.org:8443"_s);
        row(u"https://kvm.example.org./"_s, u"https://kvm.example.org."_s);
        row(u"https://kvm_1.example.org"_s, u"https://kvm_1.example.org"_s);
        row(u"https://b%1cher.example"_s.arg(QChar(0xFC)), u"https://xn--bcher-kva.example"_s);
        row(u"192.168.1.10:8787"_s, u"http://192.168.1.10:8787"_s);
        row(u"http://[2001:DB8:0:0:0:0:0:7]:8787"_s, u"http://[2001:db8::7]:8787"_s);
        row(u"http://[2001:0db8::0007]"_s, u"http://[2001:db8::7]"_s);
        row(u"http://[::1]:8787"_s, u"http://[::1]:8787"_s);
        row(u"http://[::]:8787"_s, u"http://[::]:8787"_s);
        row(u"http://[fd00::]"_s, u"http://[fd00::]"_s);
        row(u"http://[1:0:0:2:0:0:0:3]"_s, u"http://[1:0:0:2::3]"_s);
        // (Of two as long the first, and one nought by itself stays.)
        row(u"http://[1:0:0:2:0:0:3:4]"_s, u"http://[1::2:0:0:3:4]"_s);
        row(u"http://[1:0:2:3:4:5:6:7]"_s, u"http://[1:0:2:3:4:5:6:7]"_s);
        row(u"http://[1:2:3:4:5:6:0:0]"_s, u"http://[1:2:3:4:5:6::]"_s);
        // (Qt writes this one with points.)
        row(u"https://[::ffff:192.0.2.7]"_s, u"https://[::ffff:c000:207]"_s);
        row(u"https://[::ffff:c000:207]:8787"_s, u"https://[::ffff:c000:207]:8787"_s);
    }

    void anAddressIsWrittenAsABrowserWritesIt()
    {
        QFETCH(const QString, typed);
        QFETCH(const QString, origin);
        const base::Result<QUrl> address = core::ServerClient::addressFrom(typed);
        QVERIFY(address.ok());
        QCOMPARE(core::browserOrigin(address.value()), origin);
        // It is what the code is made of; and another written so is told as this one is.
        const base::Result<core::Handoff> made = core::handoffFrom(json(begun()), address.value());
        QVERIFY(made.ok());
        QCOMPARE(made.value().wall, origin);
        QCOMPARE(core::browserOrigin(QUrl(origin)), origin);
    }

    // One network adapter's address, and what is no web address: no browser can be there.
    void whereNoBrowserCanBeNothingIsBegun()
    {
        for (const char* no : {"http://[fe80::1%25eth0]:8787/", "https://[fe80::1%251]/", "file:///C:/x", "ws://wall/",
                               "http:///", ""}) {
            QVERIFY2(core::browserOrigin(QUrl(QString::fromLatin1(no))).isEmpty(), no);
        }
        QVERIFY(core::browserOrigin(QUrl(u"https://"_s + QString(60, u'a') + u".example"_s)).size() > 60);
        core::ServerClient client;
        QVERIFY(client.setAddress(u"http://[::1%251]:9"_s).ok());
        const base::Result<core::Handoff> made = begin(client, aVerifier());
        QCOMPARE(codeOf(made), std::string(core::ServerClient::noBrowserOpens));
        // Nor is anything of the network's told: nothing went.
        QVERIFY(QString::fromStdString(made.error().message).startsWith(u"No browser opens this address"_s));
    }

    // Whatever a server says of a code is not read: it is no part of the answer.
    void aCodeOfTheServersIsNotRead()
    {
        for (const QJsonValue& said : {QJsonValue(u"WDJB-MJHT"_s), QJsonValue(u"Call us"_s), QJsonValue(7),
                                       QJsonValue(QJsonValue::Null), QJsonValue(QJsonArray{})}) {
            const base::Result<core::Handoff> made =
                core::handoffFrom(begunWith(u"code"_s, said), QUrl(u"https://wall.example/"_s));
            QVERIFY(made.ok());
            QCOMPARE(made.value().id, QString::fromLatin1(anId));
            QCOMPARE(made.value().wall, u"https://wall.example"_s);
        }
        // Nor is `at` the address this program is connected to.
        const base::Result<core::Handoff> elsewhere =
            core::handoffFrom(begunWith(u"at"_s, u"https://kvm.example.org"_s), QUrl(u"https://wall.example/"_s));
        QVERIFY(elsewhere.ok() && elsewhere.value().elsewhere);
        QCOMPARE(elsewhere.value().wall, u"https://wall.example"_s);
    }

    // --- what a begin gives, held to its shape, and the page made of it (2, 3) ---------------------------------------

    void thePageIsMadeOfTheServerAsItIsSpokenToAndTheId_data()
    {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("page");
        const QString hash = u"/#handoff="_s + QString::fromLatin1(anId);
        QTest::newRow("numbers") << u"192.168.1.10:8787"_s << u"http://192.168.1.10:8787"_s + hash;
        QTest::newRow("https") << u"https://qkvm.example"_s << u"https://qkvm.example"_s + hash;
        QTest::newRow("https and a port") << u"https://qkvm.example:8443/"_s << u"https://qkvm.example:8443"_s + hash;
        QTest::newRow("a display link of it")
            << u"https://qkvm.example/#display&key=qkvm_x"_s << u"https://qkvm.example"_s + hash;
        QTest::newRow("IPv6") << u"http://[fd00::7]:8787"_s << u"http://[fd00::7]:8787"_s + hash;
        QTest::newRow("a name in other letters")
            << u"https://b%1cher.example"_s.arg(QChar(0xFC)) << u"https://xn--bcher-kva.example"_s + hash;
    }

    void thePageIsMadeOfTheServerAsItIsSpokenToAndTheId()
    {
        QFETCH(const QString, typed);
        QFETCH(const QString, page);
        const QUrl address = core::ServerClient::addressFrom(typed).value();
        const base::Result<core::Handoff> made = core::handoffFrom(json(begun()), address);
        QVERIFY(made.ok());
        QCOMPARE(made.value().id, QString::fromLatin1(anId));
        QCOMPARE(made.value().expiresInSeconds, 300);
        QCOMPARE(made.value().everySeconds, 3);
        QVERIFY(!made.value().elsewhere);
        QCOMPARE(QString::fromLatin1(core::handoffPage(made.value()).toEncoded()), page);
    }

    void whereItsPeopleSignInIsTakenOnlyAsASchemeAHostAndAPort_data()
    {
        QTest::addColumn<bool>("overHttp"); // the server is spoken to over plain HTTP
        QTest::addColumn<QJsonValue>("at");
        QTest::addColumn<QString>("origin"); // empty: no answer of a qKVM's
        QTest::addColumn<bool>("elsewhere");
        const auto row = [](const char* name, bool overHttp, const QJsonValue& at, const QString& origin = {},
                            bool elsewhere = true) { QTest::newRow(name) << overHttp << at << origin << elsewhere; };
        row("another name", false, u"https://kvm.example.org"_s, u"https://kvm.example.org"_s);
        row("and a port", false, u"https://kvm.example.org:8443"_s, u"https://kvm.example.org:8443"_s);
        row("in capitals", false, u"https://KVM.Example.org"_s, u"https://kvm.example.org"_s);
        row("numbers", false, u"https://192.168.1.10:8443"_s, u"https://192.168.1.10:8443"_s);
        row("IPv6", false, u"https://[fd00::7]:8443"_s, u"https://[fd00::7]:8443"_s);
        row("https, of a server over http", true, u"https://kvm.example.org"_s, u"https://kvm.example.org"_s);
        row("http, of a server over http", true, u"http://kvm.example.org:8787"_s, u"http://kvm.example.org:8787"_s);
        // (The very place it is spoken to at, said in so many words: nothing to say of it.)
        row("the server itself", false, u"https://wall.example"_s, u"https://wall.example"_s, false);
        row("the server itself, its port said", false, u"https://wall.example:443"_s, u"https://wall.example:443"_s,
            false);
        row("the server's other port", false, u"https://wall.example:8443"_s, u"https://wall.example:8443"_s);
        row("the server's name over https", true, u"https://wall.example"_s, u"https://wall.example"_s);

        row("http, of a server over https", false, u"http://kvm.example.org"_s);
        for (const char* other : {"file:///C:/Windows/System32/calc.exe",
                                  "file://kvm.example.org",
                                  "C:\\Windows\\System32\\calc.exe",
                                  "\\\\kvm.example.org\\share",
                                  "//kvm.example.org",
                                  "kvm.example.org",
                                  "ms-settings:",
                                  "javascript:alert(1)",
                                  "data:text/html,x",
                                  "rustdesk://connection/new/123456789",
                                  "ssh://kvm.example.org",
                                  "search-ms:query=x",
                                  "https:kvm.example.org",
                                  "https:/kvm.example.org",
                                  "https:\\\\kvm.example.org",
                                  "HTTPS://kvm.example.org",
                                  " https://kvm.example.org",
                                  "https://kvm.example.org ",
                                  "https://kvm.example.org\n",
                                  "https://kvm.example.org/",
                                  "https://kvm.example.org/x",
                                  "https://kvm.example.org/#handoff=x",
                                  "https://kvm.example.org?x=1",
                                  "https://kvm.example.org#x",
                                  "https://anna@kvm.example.org",
                                  "https://anna:x@kvm.example.org",
                                  "https://kvm.example.org@evil.example",
                                  "https://@kvm.example.org",
                                  "https://kvm.example.org:",
                                  "https://kvm.example.org:0",
                                  "https://kvm.example.org:65536",
                                  "https://kvm.example.org:8443:1",
                                  "https://kvm.example.org:+443",
                                  "https://kvm.example.org:80 80",
                                  "https://",
                                  "https://:443",
                                  "https://.",
                                  "https://kvm..example.org",
                                  "https://kvm example.org",
                                  "https://kvm.example.org%2f",
                                  "https://%6bvm.example.org",
                                  "https://kvm.example.org\\@evil.example",
                                  "https://127.1",
                                  "https://0x7f000001",
                                  "https://2130706433",
                                  "https://192.168.1.256",
                                  "https://192.168.01.1",
                                  "https://[fd00::7",
                                  "https://fd00::7",
                                  "https://[fe80::1%25eth0]",
                                  "https://[kvm.example.org]",
                                  "https://kvm.example.org\"",
                                  "https://kvm.<x>",
                                  "https://kvm.example.org&calc",
                                  "https://kvm.example.org^",
                                  "https://-kvm.example.org",
                                  ""}) {
            row(qPrintable(u"%1"_s.arg(QString::fromLatin1(other).toHtmlEscaped())), false, QString::fromLatin1(other));
        }
        row("a name in other letters", false, u"https://b%1cher.example"_s.arg(QChar(0xFC)));
        row("a full stop of another script", false, u"https://kvm%1example"_s.arg(QChar(0x3002)));
        row("a digit of another script", false, u"https://%1.example"_s.arg(QChar(0x0661)));
        row("a port of another script's digits", false, u"https://kvm.example:%1"_s.arg(QChar(0x0661)));
        row("a tab in it", false, u"https://kvm.exa%1mple"_s.arg(QChar(9)));
        row("a nought in it", false, u"https://kvm.example.org%1"_s.arg(QChar(0)));
        row("no end of it", false, u"https://"_s + QString(5000, u'a'));
        row("a number", false, 1);
        row("no", false, false);
        row("a list", false, QJsonArray{u"https://kvm.example.org"_s});
    }

    void whereItsPeopleSignInIsTakenOnlyAsASchemeAHostAndAPort()
    {
        QFETCH(const bool, overHttp);
        QFETCH(const QJsonValue, at);
        QFETCH(const QString, origin);
        QFETCH(const bool, elsewhere);
        const QUrl address(overHttp ? u"http://wall.example/"_s : u"https://wall.example/"_s);
        const base::Result<core::Handoff> made = core::handoffFrom(begunWith(u"at"_s, at), address);
        if (origin.isEmpty()) {
            QCOMPARE(codeOf(made), std::string("bad_answer"));
            return;
        }
        QCOMPARE(codeOf(made), std::string("ok"));
        QCOMPARE(made.value().elsewhere, elsewhere);
        const QString page = QString::fromLatin1(core::handoffPage(made.value()).toEncoded());
        // (Its port said where it is the scheme's own: the same place.)
        QCOMPARE(page, origin + u"/#handoff="_s + QString::fromLatin1(anId));
    }

    void whatIsNotOfTheShapeOfABeginIsNoAnswerOfAQkvms_data()
    {
        QTest::addColumn<QByteArray>("answer");
        const auto row = [](const char* name, const QString& field, const QJsonValue& value) {
            QTest::newRow(name) << begunWith(field, value);
        };
        const QString id = QString::fromLatin1(anId);
        row("an id a letter short", u"id"_s, id.first(42));
        row("an id a letter long", u"id"_s, id + u'a');
        row("an id with a line behind it", u"id"_s, id + u'\n');
        row("an id with a slash", u"id"_s, id.first(42) + u'/');
        row("an id with a quote", u"id"_s, id.first(42) + u'"');
        row("an id with an ampersand", u"id"_s, id.first(42) + u'&');
        row("an id with another script's letter", u"id"_s, id.first(42) + QChar(0x0430));
        row("an id that is a number", u"id"_s, 7);
        row("no time at all", u"expires_in"_s, 0);
        row("a time before now", u"expires_in"_s, -300);
        row("a time of days", u"expires_in"_s, 86400);
        row("a time that is a text", u"expires_in"_s, u"300"_s);
        row("half a second", u"expires_in"_s, 0.5);
        row("asked without a pause", u"interval"_s, 0);
        row("asked once an hour", u"interval"_s, 3600);
        row("a pause that is a text", u"interval"_s, u"3"_s);
        row("a pause of half seconds", u"interval"_s, 2.5);
        for (const char* field : {"id", "expires_in", "interval", "at"}) {
            QJsonObject said = begun();
            said.remove(QLatin1StringView(field));
            QTest::addRow("without its %s", field) << json(said);
        }
        QTest::newRow("a list") << QByteArray("[]");
        QTest::newRow("a page") << QByteArray("<html></html>");
        QTest::newRow("nothing") << QByteArray();
    }

    void whatIsNotOfTheShapeOfABeginIsNoAnswerOfAQkvms()
    {
        QFETCH(const QByteArray, answer);
        QCOMPARE(codeOf(core::handoffFrom(answer, QUrl(u"https://wall.example/"_s))), std::string("bad_answer"));
    }

    // Whoever holds a Handoff that was not read so (a mistake of the program's) opens nothing with it.
    void aPageIsMadeOfNothingButItsShape()
    {
        const core::Handoff good = core::handoffFrom(json(begun()), QUrl(u"https://wall.example/"_s)).value();
        QVERIFY(!core::handoffPage(good).isEmpty());
        for (const char* at : {"file:///C:/x", "ms-settings:x", "https://anna@wall.example", "https:", "wall", "",
                               "https://wall.example/path", "https://wall.example/?x=1", "https://wall.example/#x"}) {
            core::Handoff other = good;
            other.at = QUrl(QString::fromLatin1(at));
            QVERIFY2(core::handoffPage(other).isEmpty(), at);
        }
        core::Handoff other = good;
        other.id = u"x&y"_s;
        QVERIFY(core::handoffPage(other).isEmpty());
        QVERIFY(core::handoffPage({}).isEmpty());
    }

    // --- begin (1, 5) ------------------------------------------------------------------------------------------------

    void aBeginTellsTheServerTheChallengeWhereItGoesAndNoSession()
    {
        StandIn server([](const Asked&) { return Answered{200, json(begun())}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("kept-one"_ba);
        const core::HandoffVerifier verifier = aVerifier();
        const base::Result<core::Handoff> made = begin(client, verifier);
        QCOMPARE(codeOf(made), std::string("ok"));
        QCOMPARE(core::handoffPage(made.value()).toString(),
                 server.address() + u"/#handoff="_s + QString::fromLatin1(anId));
        QVERIFY(made.value().certificate.isEmpty());

        QCOMPARE(server.asked.size(), 1);
        QCOMPARE(server.asked[0].method, QByteArray("POST"));
        QCOMPARE(server.asked[0].path, QByteArray("/api/v1/handoff/begin"));
        QCOMPARE(server.asked[0].headers.value("x-qkvm"), QByteArray("1"));
        QCOMPARE(server.asked[0].headers.value("content-type"), QByteArray("application/json"));
        QVERIFY(!server.asked[0].headers.contains("cookie"));
        QCOMPARE(QJsonDocument::fromJson(server.asked[0].body).object(),
                 (QJsonObject{{u"challenge"_s, verifier.challenge()}, {u"wall"_s, server.address()}}));
        QCOMPARE(made.value().wall, server.address());
        // The verifier is no part of it.
        QVERIFY(!server.asked[0].body.contains(verifier.text().toLatin1()));
    }

    void whatIsNoBeginningIsToldAsNotUnderstoodAndContactIsLost()
    {
        StandIn server([](const Asked& asked) {
            return asked.path == "/healthz" ? Answered{200, aQkvm}
                                            : Answered{200, begunWith(u"at"_s, u"file:///C:/Windows/x.exe"_s)};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const core::HandoffVerifier verifier = aVerifier();
        QCOMPARE(codeOf(begin(client, verifier)), std::string("bad_answer"));
        // What answers there is asked what it is before anything goes to it again.
        QCOMPARE(codeOf(begin(client, verifier)), std::string("bad_answer"));
        QCOMPARE(server.asked.size(), 3);
        QCOMPARE(server.asked[1].path, QByteArray("/healthz"));
    }

    // One count with the password's: where the server says its address is locked out, nothing of either goes to it
    // before that time. (Its other 429, too many begun, is no word of that.)
    void aBeginRefusedForTooManyAttemptsHoldsAPasswordBackAndTheOtherWayRound()
    {
        Answered next = refusal(429, "busy", "Too many sign-ins were begun. Try again in a minute.", "60");
        StandIn server([&next](const Asked&) { return next; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const core::HandoffVerifier verifier = aVerifier();
        const auto signIn = [&client] {
            return answerTo<core::Account>(
                [&client](const auto& done) { client.signIn(u"anna"_s, u"wrong"_s, {}, false, done); });
        };
        QCOMPARE(codeOf(begin(client, verifier)), std::string("busy"));
        next = refusal(429, "rate_limited", "Too many attempts. Try again in 30 s.", "30");
        QCOMPARE(codeOf(begin(client, verifier)), std::string("rate_limited"));
        QCOMPARE(server.asked.size(), 2);
        QCOMPARE(codeOf(signIn()), std::string("rate_limited"));
        const base::Result<core::Handoff> again = begin(client, verifier);
        QCOMPARE(codeOf(again), std::string("rate_limited"));
        QVERIFY(QString::fromStdString(again.error().message).startsWith(u"Too many attempts. Try again in "_s));
        QCOMPARE(server.asked.size(), 2);

        StandIn another([&next](const Asked&) { return next; });
        QVERIFY(client.setAddress(another.address()).ok());
        QCOMPARE(codeOf(signIn()), std::string("rate_limited"));
        QCOMPARE(codeOf(begin(client, verifier)), std::string("rate_limited"));
        QCOMPARE(another.asked.size(), 1);
    }

    void aBeginGoesWhereAPasswordWouldAndNowhereElse()
    {
        int elsewhereAsked = 0;
        StandIn elsewhere([&](const Asked&) {
            ++elsewhereAsked;
            return Answered{200, json(begun())};
        });
        // No redirect is followed, by either of the two.
        StandIn server([&](const Asked& asked) {
            return Answered{307, {}, "text/plain", {"Location: " + (elsewhere.address().toLatin1() + asked.path)}};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const core::HandoffVerifier verifier = aVerifier();
        QVERIFY(!begin(client, verifier).ok());
        core::Handoff made = core::handoffFrom(json(begun()), client.address()).value();
        core::ServerClient second;
        QVERIFY(second.setAddress(server.address()).ok());
        QVERIFY(!poll(second, made, verifier).ok());
        QCOMPARE(elsewhereAsked, 0);

        // A certificate nobody vouches for: not sent.
        StandIn unknown([](const Asked&) { return Answered{200, json(begun())}; }, tls("first"));
        core::ServerClient third;
        QVERIFY(third.setAddress(unknown.address()).ok());
        QCOMPARE(codeOf(begin(third, verifier)), std::string(core::ServerClient::certificateUnknown));
        QCOMPARE(codeOf(poll(third, made, verifier)), std::string(core::ServerClient::certificateUnknown));
        QCOMPARE(unknown.asked.size(), 0);
    }

    // --- poll (1, 5, 6, 8, 9) ----------------------------------------------------------------------------------------

    void aPollTellsTheIdAndTheVerifierAndTakesTheSessionOnce()
    {
        QList<Answered> answers{{200, json({{u"state"_s, u"waiting"_s}, {u"left"_s, 287}})},
                                {200, json({{u"state"_s, u"thinking"_s}})},
                                {200, signedIn(), "application/json", {itsCookie, "Set-Cookie: other=1; Path=/"}}};
        StandIn server([&answers](const Asked& asked) {
            return asked.path == "/api/v1/handoff/poll" ? answers.takeFirst()
                                                        : Answered{200, R"({"interval": 1, "devices": []})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("kept-one"_ba);
        const core::Handoff made = core::handoffFrom(json(begun()), client.address()).value();
        const core::HandoffVerifier verifier = aVerifier();

        // Nobody has typed it yet; and a state this program does not know is that as well.
        for (int asked = 1; asked <= 2; ++asked) {
            const base::Result<core::HandoffWord> word = poll(client, made, verifier);
            QCOMPARE(codeOf(word), std::string("ok"));
            QVERIFY(!word.value().account);
            QCOMPARE(word.value().waitMs, 0);
            QCOMPARE(server.asked.size(), asked);
            const Asked& question = server.asked.constLast();
            QCOMPARE(question.method, QByteArray("POST"));
            QCOMPARE(question.path, QByteArray("/api/v1/handoff/poll"));
            QCOMPARE(question.headers.value("x-qkvm"), QByteArray("1"));
            QVERIFY(!question.headers.contains("cookie"));
            QCOMPARE(QJsonDocument::fromJson(question.body).object(),
                     (QJsonObject{{u"id"_s, QString::fromLatin1(anId)}, {u"verifier"_s, verifier.text().toString()}}));
        }
        QCOMPARE(client.session(), QByteArray("kept-one"));

        const base::Result<core::HandoffWord> word = poll(client, made, verifier);
        QCOMPARE(codeOf(word), std::string("ok"));
        QVERIFY(word.value().account.has_value());
        const core::Account who = word.value().account.value_or(core::Account());
        QCOMPARE(who.id, u"u1"_s);
        QCOMPARE(who.name, u"anna"_s);
        QCOMPARE(who.role, u"admin"_s);
        QVERIFY(!who.mustEnroll);
        // The server's session, and no other cookie of its answer's.
        QCOMPARE(client.session(), QByteArray("given-1"));
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
        QCOMPARE(server.asked.constLast().headers.value("cookie"), QByteArray("qkvm_session=given-1"));
    }

    void whoeverHasToSetUpASecondStepFirstIsToldAsThat()
    {
        QJsonObject user = anna();
        user[u"must_enroll"_s] = true;
        StandIn server(
            [&user](const Asked&) { return Answered{200, signedIn(user), "application/json", {itsCookie}}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const core::Handoff made = core::handoffFrom(json(begun()), client.address()).value();
        const base::Result<core::HandoffWord> word = poll(client, made, aVerifier());
        QVERIFY(word.ok() && word.value().account.has_value());
        QVERIFY(word.value().account.value_or(core::Account()).mustEnroll);
    }

    void aYesThatIsNotWholeSignsNobodyIn_data()
    {
        QTest::addColumn<QByteArray>("answer");
        QTest::addColumn<QList<QByteArray>>("cookies");
        const QList<QByteArray> its{itsCookie};
        QJsonObject noId = anna();
        noId.remove("id"_L1);
        QJsonObject screen = anna();
        screen[u"token"_s] = true;
        QTest::newRow("no session") << signedIn() << QList<QByteArray>{};
        QTest::newRow("two sessions") << signedIn()
                                      << QList<QByteArray>{itsCookie, "Set-Cookie: qkvm_session=other-2; Path=/"};
        QTest::newRow("another path's") << signedIn()
                                        << QList<QByteArray>{"Set-Cookie: qkvm_session=given-1; Path=/other"};
        QTest::newRow("another host's") << signedIn()
                                        << QList<QByteArray>{
                                               "Set-Cookie: qkvm_session=given-1; Path=/; Domain=evil.example"};
        QTest::newRow("another name") << signedIn() << QList<QByteArray>{"Set-Cookie: session=given-1; Path=/"};
        QTest::newRow("nobody") << json({{u"state"_s, u"signed_in"_s}, {u"lasts"_s, 1}}) << its;
        QTest::newRow("nobody known") << signedIn(noId) << its;
        QTest::newRow("a wall screen") << signedIn(screen) << its;
        QTest::newRow("no state") << json({{u"user"_s, anna()}}) << its;
        QTest::newRow("a state that is a number") << json({{u"state"_s, 1}, {u"user"_s, anna()}}) << its;
        QTest::newRow("a page") << QByteArray("<html></html>") << its;
    }

    void aYesThatIsNotWholeSignsNobodyIn()
    {
        QFETCH(const QByteArray, answer);
        QFETCH(const QList<QByteArray>, cookies);
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            return asked.path == "/api/v1/handoff/poll" ? Answered{200, answer, "application/json", cookies}
                                                        : Answered{200, R"({"interval": 1, "devices": []})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const core::Handoff made = core::handoffFrom(json(begun()), client.address()).value();
        QCOMPARE(codeOf(poll(client, made, aVerifier())), std::string("bad_answer"));
        QCOMPARE(client.session(), QByteArray());
        // Contact is lost: what answers there says what it is before anything else goes.
        QVERIFY(answerTo<core::Wall>([&](const auto& done) { client.askWall(done); }).ok());
        QCOMPARE(server.asked.size(), 3);
        QCOMPARE(server.asked[1].path, QByteArray("/healthz"));
        QVERIFY(!server.asked[2].headers.contains("cookie"));
    }

    // Only the answer that says who is signed in gives a session: one beside any other is nobody's.
    void aSessionBesideAnyOtherAnswerIsNotTaken()
    {
        QList<Answered> answers{
            {200, json({{u"state"_s, u"waiting"_s}}), "application/json", {itsCookie}},
            {200, json({{u"state"_s, u"approved"_s}, {u"user"_s, anna()}}), "application/json", {itsCookie}},
            refusal(403, "denied", "It was said not to be you.")};
        answers[2].more.append(itsCookie);
        StandIn server([&answers](const Asked&) { return answers.takeFirst(); });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const core::Handoff made = core::handoffFrom(json(begun()), client.address()).value();
        const core::HandoffVerifier verifier = aVerifier();
        for (int asked = 0; asked < 2; ++asked) {
            const base::Result<core::HandoffWord> word = poll(client, made, verifier);
            QVERIFY(word.ok() && !word.value().account);
            QCOMPARE(client.session(), QByteArray());
        }
        QCOMPARE(codeOf(poll(client, made, verifier)), std::string("denied"));
        QCOMPARE(client.session(), QByteArray());
    }

    void aRefusalOfAPollIsToldInTheServersWords_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("code");
        QTest::newRow("not known here") << 404 << QByteArray("not_found");
        QTest::newRow("No, this was not me") << 403 << QByteArray("denied");
        QTest::newRow("the sign-in that said yes ended") << 403 << QByteArray("stopped");
        QTest::newRow("locked meanwhile") << 503 << QByteArray("locked");
        QTest::newRow("of a wrong shape") << 422 << QByteArray("invalid");
    }

    void aRefusalOfAPollIsToldInTheServersWords()
    {
        QFETCH(const int, status);
        QFETCH(const QByteArray, code);
        StandIn server([&](const Asked&) { return refusal(status, code.constData(), "The server's words."); });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const core::Handoff made = core::handoffFrom(json(begun()), client.address()).value();
        const base::Result<core::HandoffWord> word = poll(client, made, aVerifier());
        QCOMPARE(codeOf(word), code.toStdString());
        QCOMPARE(word.error().message, std::string("The server's words."));
    }

    // Asked too soon: nothing yet, and how long to wait, a minute at the most. No sign-in is held back by it, nor is it
    // a gateway's to say.
    void aPollAskedTooSoonIsToldHowLongToWait()
    {
        QList<Answered> answers{refusal(429, "rate_limited", "Too soon.", "3"),
                                refusal(429, "rate_limited", "Too soon.", "86400"),
                                refusal(429, "rate_limited", "Too soon."),
                                {429, "<html>Slow down</html>", "text/html", {"Retry-After: 3"}},
                                {200, aQkvm},
                                {200, json(begun())}};
        StandIn server([&answers](const Asked&) { return answers.takeFirst(); });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const core::Handoff made = core::handoffFrom(json(begun()), client.address()).value();
        const core::HandoffVerifier verifier = aVerifier();
        for (const int waitMs : {3000, 60'000, 0}) {
            const base::Result<core::HandoffWord> word = poll(client, made, verifier);
            QCOMPARE(codeOf(word), std::string("ok"));
            QVERIFY(!word.value().account);
            QCOMPARE(word.value().waitMs, waitMs);
        }
        QCOMPARE(codeOf(poll(client, made, verifier)), std::string("refused"));
        QCOMPARE(codeOf(begin(client, verifier)), std::string("ok"));
    }

    // Cancel (7): what comes after it is nothing to anybody, a yes among it.
    void aYesThatComesAfterItWasLeftGivesNoSession()
    {
        StandIn server([](const Asked&) {
            Answered late{200, signedIn(), "application/json", {itsCookie}};
            late.afterMs = 200;
            return late;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        const core::Handoff made = core::handoffFrom(json(begun()), client.address()).value();
        QList<base::Result<core::HandoffWord>> told;
        client.pollHandoff(made, aVerifier(), [&told](auto word) { told.append(std::move(word)); });
        QTRY_COMPARE(server.asked.size(), 1);
        client.endTheVisit();
        QTRY_COMPARE(told.size(), 1);
        QCOMPARE(codeOf(told.constFirst()), std::string(core::ServerClient::superseded));
        QCOMPARE(client.session(), QByteArray());
    }

    // --- the certificate of the begin (1) ----------------------------------------------------------------------------

    void aServerWindowsTrustsIsHeldToTheCertificateItShowedAtTheBegin()
    {
        const TwinsVouchedFor vouched;
        const auto answers = [](const Asked& asked) {
            return asked.path == "/api/v1/handoff/begin" ? Answered{200, json(begun())}
                                                         : Answered{200, signedIn(), "application/json", {itsCookie}};
        };
        auto server = std::make_unique<StandIn>(answers, tls("twin-one"));
        const quint16 port = server->serverPort();
        core::ServerClient client;
        QVERIFY(client.setAddress(server->address()).ok());
        const core::HandoffVerifier verifier = aVerifier();
        const base::Result<core::Handoff> made = begin(client, verifier);
        QCOMPARE(codeOf(made), std::string("ok"));
        QCOMPARE(made.value().certificate, sha256Of("twin-one"));
        QCOMPARE(core::handoffPage(made.value()).scheme(), u"https"_s);

        // What answers there next shows another, which Windows trusts as well: the verifier is not told it.
        server.reset();
        StandIn other(answers, tls("twin-two"), port);
        QVERIFY(other.isListening());
        QCOMPARE(codeOf(poll(client, made.value(), verifier)), std::string(core::ServerClient::anotherCertificate));
        QCOMPARE(other.asked.size(), 0);
        QCOMPARE(client.session(), QByteArray());
        // (No question of whether to trust it: it is one that Windows trusts, and begun with it, it is let in.)
        const base::Result<core::Handoff> again = begin(client, verifier);
        QCOMPARE(codeOf(again), std::string("ok"));
        QCOMPARE(codeOf(poll(client, again.value(), verifier)), std::string("ok"));
        QCOMPARE(client.session(), QByteArray("given-1"));
    }

    // A line is looked at for the question it is made for: /healthz, which is held to no certificate, may leave one
    // open to somebody else whom Windows trusts as well. No poll goes there: each has a line of its own.
    void aPollGoesOnNoLineThatWasMadeForAnotherQuestion()
    {
        const TwinsVouchedFor vouched;
        const auto answers = [](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, aQkvm};
            }
            return asked.path == "/api/v1/handoff/begin" ? Answered{200, json(begun())}
                                                         : Answered{200, signedIn(), "application/json", {itsCookie}};
        };
        StandIn server(answers, tls("twin-one"));
        StandIn other(answers, tls("twin-two"));
        QVERIFY(server.isListening() && other.isListening());
        server.keepsLines = true;
        other.keepsLines = true;
        SlowWay way;
        way.to = server.serverPort();
        core::ServerClient client;
        QVERIFY(client.setAddress(way.address()).ok());
        const core::HandoffVerifier verifier = aVerifier();
        const base::Result<core::Handoff> made = begin(client, verifier);
        QCOMPARE(codeOf(made), std::string("ok"));
        QCOMPARE(made.value().certificate, sha256Of("twin-one"));

        way.to = other.serverPort();
        QCOMPARE(codeOf(answerTo<core::Health>([&](const auto& done) { client.askHealth(done); })), std::string("ok"));
        QCOMPARE(other.asked.size(), 1);
        way.to = server.serverPort();
        QVERIFY(other.lineOpen(other.asked.constFirst().line));
        QCOMPARE(codeOf(poll(client, made.value(), verifier)), std::string("ok"));
        QCOMPARE(other.asked.size(), 1);
        QCOMPARE(server.asked.constLast().path, QByteArray("/api/v1/handoff/poll"));
        QCOMPARE(client.session(), QByteArray("given-1"));
    }

    void aServerKnownByItsCertificateThatShowsAnotherIsTheOldNews()
    {
        const auto answers = [](const Asked&) { return Answered{200, json(begun())}; };
        auto server = std::make_unique<StandIn>(answers, tls("first"));
        const quint16 port = server->serverPort();
        core::ServerClient client;
        QVERIFY(client.setAddress(server->address()).ok());
        client.setKnownCertificate(sha256Of("first"));
        const core::HandoffVerifier verifier = aVerifier();
        const base::Result<core::Handoff> made = begin(client, verifier);
        QCOMPARE(codeOf(made), std::string("ok"));
        QCOMPARE(made.value().certificate, sha256Of("first"));
        server.reset();
        StandIn other(answers, tls("second"), port);
        QVERIFY(other.isListening());
        QCOMPARE(codeOf(poll(client, made.value(), verifier)), std::string(core::ServerClient::certificateChanged));
        QCOMPARE(other.asked.size(), 0);
        QCOMPARE(client.shownCertificate(), sha256Of("second"));
    }
};

QTEST_GUILESS_MAIN(TestServerClientHandoff)
#include "test_server_client_handoff.moc"
