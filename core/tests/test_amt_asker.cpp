#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <QByteArray>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QHostInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <qkvm/base/result.h>
#include <qkvm/core/amt_answers.h>
#include <qkvm/core/amt_asker.h>
#include <qkvm/core/amt_identity.h>
#include <qkvm/core/device_asker.h>
#include <qkvm/core/device_line.h>
#include <qkvm/core/own_sign_in.h>
#include <qkvm/core/pacing_file.h>
#include <qkvm/core/sign_in_pacing.h>

#include "amt_by_hand.h"
#include "memory_secrets.h"

// An engine's WS-Management questions and its Digest sign-ins (AmtAsker), against the stand-in engine (amt_by_hand.h)
// with each fault of the design's step 2 by its name (docs/amt-design.md section 5), on this PC's loopback address
// only; and what an engine says, read (amt_answers.h). Every pacing here is the test's own, on a clock of its own.
using namespace Qt::StringLiterals;
namespace base = qkvm::base;
namespace core = qkvm::core;
namespace amt = qkvm::core::amt;
using core::AmtAsker;
using core::AmtSignIns;
using core::SignInPacing;
using namespace qkvm::core::testing;
using Odd = AmtByHand::Odd;

namespace {

// What is said of what asks for a Digest sign-in and does not say it is an engine: where nothing signed went to it,
// and where it refused a question signed for the engine that was there (1-N3: a Digest answer went with that one).
const std::string nothingWent =
    "What answers at this address asks for a Digest sign-in, and does not say that it is an "
    "Intel AMT engine (by its Server header or its realm): nothing of the password went to "
    "it";
const std::string aSignedOneWent =
    "What answers at this address asks for a Digest sign-in, and does not say that it is "
    "an Intel AMT engine (by its Server header or its realm): the question it refused "
    "went with a Digest answer made with the password, not the password itself, and "
    "nothing more goes to it";

Tls tlsOf(const char* name)
{
    const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
    return {folder + QLatin1StringView(name) + QStringLiteral(".crt"),
            folder + QLatin1StringView(name) + QStringLiteral(".key")};
}

QByteArray fingerprintOf(const char* name)
{
    return StandIn::certificateIn(tlsOf(name).certificateFile).digest(QCryptographicHash::Sha256);
}

// A question every engine answers, and the sign-in's own.
QByteArray chassis()
{
    return amt::getOf(QByteArray(amt::cimSchema) + "CIM_Chassis");
}
QByteArray general()
{
    return amt::getOf(amt::generalSettings);
}

// The waits of one test: short to answer, a no held long (nothing here waits one out but by the test's clock).
struct Run {
    Run()
    {
        pacing = std::make_shared<SignInPacing>(SignInPacing::mostKept, [this] { return clockMs; });
        signIns = std::make_shared<AmtSignIns>([this] { return clockMs; });
    }
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;
    Run(Run&&) = delete;
    Run& operator=(Run&&) = delete;
    ~Run() = default;

    AmtAsker::Pace pace() const
    {
        AmtAsker::Pace made;
        made.connectWithinMs = 2000;
        made.quietMs = 1500;
        made.signInQuietMs = 1500;
        made.transferMs = 2000;
        made.refusingWaitMs = 960'000;
        made.lastTryMs = 90'000;
        made.pacing = pacing;
        made.signIns = signIns;
        return made;
    }
    qint64 clockMs = 1'000'000;
    std::shared_ptr<SignInPacing> pacing;
    std::shared_ptr<AmtSignIns> signIns;
};

AmtAsker::Where whereOf(const AmtByHand& engine, const QString& user = u"admin"_s)
{
    AmtAsker::Where where{QUrl(engine.address()), user, false, {}, QHostAddress()};
    if (engine.encrypted()) {
        where.knownByCertificate = true;
        where.certificate = fingerprintOf("first");
    }
    return where;
}

// One question and what came of it (a made-up error where nothing came in time).
base::Result<amt::Soap> askOf(AmtAsker& asker, const QByteArray& envelope, int withinMs = 15'000)
{
    std::optional<base::Result<amt::Soap>> came;
    asker.ask(envelope, [&came](base::Result<amt::Soap> said) { came.emplace(std::move(said)); });
    if (!QTest::qWaitFor([&came] { return came.has_value(); }, withinMs)) {
        return base::Error{"test", "nothing came"};
    }
    return std::move(*came);
}

std::string codeOf(const base::Result<amt::Soap>& came)
{
    return came ? std::string("answered") : came.error().code;
}

// One command bound to a nonce, and what came of it (held by the command, not by the test's frame).
base::Result<amt::Soap> commandOf(AmtAsker& asker, const QByteArray& under, int withinMs = 15'000)
{
    auto came = std::make_shared<std::optional<base::Result<amt::Soap>>>();
    asker.command(amt::powerChangeOf(10), under,
                  [came](base::Result<amt::Soap> said) { came->emplace(std::move(said)); });
    if (!QTest::qWaitFor([&came] { return came->has_value(); }, withinMs)) {
        return base::Error{"test", "nothing came"};
    }
    return **came;
}

qsizetype commandsIn(const AmtByHand& engine)
{
    return std::ranges::count_if(engine.requests, [](const std::pair<QByteArray, QByteArray>& one) {
        return one.first == "RequestPowerStateChange";
    });
}

// A header as it is sent, written here with ' for each of its quotes (moc reads no raw string).
QByteArray header(const QByteArray& written)
{
    return QByteArray(written).replace('\'', '"');
}

// The Authorization's fields, as a server reads them.
QHash<QByteArray, QByteArray> fieldsOf(const QByteArray& header)
{
    QHash<QByteArray, QByteArray> fields;
    for (const QByteArray& part : header.mid(header.indexOf(' ') + 1).split(',')) {
        const qsizetype equals = part.indexOf('=');
        QByteArray value = part.mid(equals + 1).trimmed();
        if (value.startsWith('"') && value.endsWith('"')) {
            value = value.mid(1, value.size() - 2);
        }
        fields.insert(part.left(equals).trimmed(), value);
    }
    return fields;
}

} // namespace

class TestAmtAsker : public QObject {
    Q_OBJECT

private slots:
    // --- What an engine says, read ------------------------------------------------------------------------------

    // The standard's own examples answered as the standard does (RFC 2617 section 3.5, RFC 7616 section 3.9.1), with
    // their own client nonces.
    void digestIsAnsweredAsTheStandardHasIt()
    {
        const std::optional<amt::Challenge> old =
            amt::challengeFrom(header("Digest realm='testrealm@host.com', qop='auth,auth-int', "
                                      "nonce='dcd98b7102dd2f0e8b11d0f600bfb0c093', "
                                      "opaque='5ccc069c403ebaf9f0171e9517f40e41'"));
        QVERIFY(old.has_value());
        const amt::Challenge md5 = old.value_or(amt::Challenge{});
        QCOMPARE(md5.algorithm, "MD5"_ba);
        QVERIFY(!md5.stale);
        QCOMPARE(fieldsOf(amt::answerTo(md5, 1, u"Mufasa", u"Circle Of Life", "GET", "/dir/index.html", "0a4f113b"))
                     .value("response"),
                 "6629fae49393a05397450978507c4ef1"_ba);
        const std::optional<amt::Challenge> sha =
            amt::challengeFrom(header("Digest realm='http-auth@example.org', qop='auth, auth-int', algorithm=SHA-256, "
                                      "nonce='7ypf/xlj9XXwfDPEoM4URrv/xwf94BcCAzFZH4GiTo0v', "
                                      "opaque='FQhe/qaU925kfnzjCev0ciny7QMkPqMAFRtzCUYo5tdS'"));
        QVERIFY(sha.has_value());
        const QByteArray cnonce = "f2/wE4q74E6zIJEtWaHKaf5wv/H5QzzpXusqGemxURZJ";
        const QHash<QByteArray, QByteArray> answer = fieldsOf(amt::answerTo(
            sha.value_or(amt::Challenge{}), 1, u"Mufasa", u"Circle of Life", "GET", "/dir/index.html", cnonce));
        QCOMPARE(answer.value("response"), "753927fa0e85d155564e2e272a28d1802ca10daf4496794697cf8db5856cb6c1"_ba);
        QCOMPARE(answer.value("nc"), "00000001"_ba);
        QCOMPARE(answer.value("opaque"), "FQhe/qaU925kfnzjCev0ciny7QMkPqMAFRtzCUYo5tdS"_ba);
        // Among others (a Basic beside it, as Qt joins them), and its nonce ran out.
        const std::optional<amt::Challenge> beside = amt::challengeFrom(
            header("Basic realm='x', Digest realm='Digest:A3F7C2E1', nonce='ab', stale='true', qop='auth'"));
        QVERIFY(beside.has_value());
        QVERIFY(beside.value_or(amt::Challenge{}).stale);
        QCOMPARE(beside.value_or(amt::Challenge{}).realm, "Digest:A3F7C2E1"_ba);
    }

    // What no engine says, or what could not stand in a header, is answered with nothing: no password goes for it.
    void aChallengeThisProgramDoesNotAnswerIsRefused_data()
    {
        QTest::addColumn<QByteArray>("said");
        QTest::newRow("Basic only") << header("Basic realm='Intel(r) AMT'");
        QTest::newRow("no qop") << header("Digest realm='r', nonce='n'");
        QTest::newRow("only auth-int") << header("Digest realm='r', nonce='n', qop='auth-int'");
        QTest::newRow("another hash") << header("Digest realm='r', nonce='n', qop='auth', algorithm=SHA-512-256");
        QTest::newRow("no nonce") << header("Digest realm='r', qop='auth'");
        QTest::newRow("unclosed") << header("Digest realm='r, nonce='n', qop='auth");
        QTest::newRow("a line in it") << header("Digest realm='r\nX: y', nonce='n', qop='auth'");
        QTest::newRow("too long") << header("Digest realm='" + QByteArray(2000, 'r') + "', nonce='n', qop=auth");
        QTest::newRow("nothing") << QByteArray();
        // (M2: what no engine's is, refused before it is weighed. Each field fit to be read, but too many of them; or
        // all of them longer than any engine's challenge; or a name longer than any field's.)
        QByteArray many = header("Digest realm='Digest:A3F7C2E1', nonce='n', qop='auth'");
        for (int field = 0; field < 30; ++field) {
            many += ", f" + QByteArray::number(field) + "=x";
        }
        QTest::newRow("too many fields") << many;
        QByteArray longest = header("Digest realm='Digest:A3F7C2E1', nonce='n', qop='auth'");
        for (int field = 0; field < 24; ++field) {
            longest += ", f" + QByteArray::number(field) + "=" + QByteArray(700, 'x');
        }
        QTest::newRow("longer than any engine's") << longest;
        QTest::newRow("a name longer than any field's")
            << header("Digest realm='Digest:A3F7C2E1', nonce='n', qop='auth', " + QByteArray(65, 'f') + "=x");
    }
    void aChallengeThisProgramDoesNotAnswerIsRefused()
    {
        QFETCH(QByteArray, said);
        QVERIFY(!amt::challengeFrom(said).has_value());
    }

    void aUserNameThatCannotStandInTheHeaderIsNone()
    {
        QVERIFY(amt::isAUserName(u"admin"));
        QVERIFY(!amt::isAUserName(QString()));
        QVERIFY(!amt::isAUserName(u"ad min"));
        QVERIFY(!amt::isAUserName(u"ad\"min"));
        QVERIFY(!amt::isAUserName(u"admin\r\nX: y"));
        QVERIFY(!amt::isAUserName(QString(65, u'a')));
    }

    void anEngineIsKnownByItsServerHeaderOrItsRealm()
    {
        const amt::Challenge engines{"Digest:A3F7C2E1A3F7C2E1", "n", std::nullopt, "MD5", false};
        const amt::Challenge others{"Router", "n", std::nullopt, "MD5", false};
        QVERIFY(amt::looksLikeAnEngine("Intel(R) Active Management Technology 99.2.10", others));
        QVERIFY(amt::looksLikeAnEngine({}, engines));
        QVERIFY(!amt::looksLikeAnEngine({}, others));
        QVERIFY(!amt::looksLikeAnEngine("nginx", std::nullopt));
    }

    // M2: a challenge is read on the interface thread, for every engine a discovery asks, at a cost no more than its
    // length. One made to be slow (as long as Qt lets a header be, of twenty thousand fields; or as long as one is
    // read, of one name said again and again) is refused a hundred times over in well under the time one such read
    // took. Of a field said twice the first counts, and of the challenges the first this program answers (L12).
    void aHostileChallengeIsRefusedQuickly()
    {
        QByteArray huge = header("Digest realm='Digest:A3F7C2E1', nonce='n', qop='auth'");
        for (int field = 0; field < 20'000; ++field) {
            huge += ", f" + QByteArray::number(field) + "=x";
        }
        QByteArray again = header("Digest realm='Digest:A3F7C2E1', nonce='n', qop='auth'");
        while (again.size() < qsizetype{16} * 1024 - 8) {
            again += ", f=x";
        }
        QElapsedTimer took;
        took.start();
        int read = 0;
        for (; read < 100 && took.elapsed() < 5000; ++read) {
            QVERIFY(!amt::challengeFrom(huge).has_value());
            QVERIFY(!amt::challengeFrom(again).has_value());
        }
        QVERIFY2(read == 100, qPrintable(u"%1 of 100 in %2 ms"_s.arg(read).arg(took.elapsed())));
        const std::optional<amt::Challenge> twice =
            amt::challengeFrom(header("Digest realm='Digest:A3F7C2E1', realm='Router', nonce='n', qop='auth'"));
        QVERIFY(twice.has_value());
        QCOMPARE(twice.value_or(amt::Challenge{}).realm, "Digest:A3F7C2E1"_ba);
        const std::optional<amt::Challenge> second =
            amt::challengeFrom(header("Digest realm='Digest:B0B0B0B0', nonce='m', qop='auth', algorithm=SHA-512-256, "
                                      "Digest realm='Digest:A3F7C2E1', nonce='n', qop='auth', algorithm=SHA-256"));
        QVERIFY(second.has_value());
        QCOMPARE(second.value_or(amt::Challenge{}).realm, "Digest:A3F7C2E1"_ba);
        QCOMPARE(second.value_or(amt::Challenge{}).algorithm, "SHA-256"_ba);
    }

    // M2: an answer is read on the interface thread too; one whose tags carry more attributes than any engine's (made
    // to make the reader's check of each against those before it slow) is refused unread, quickly; an engine's is read.
    // T8: so is one where a comment, a section of character data or an instruction comes before such a tag, a quote in
    // it hiding the tag's attributes from the count (no answer of an engine holds any of the three). R2: an instruction
    // whose name begins as the declaration's ("<?xml-stylesheet") is no declaration: refused as an instruction, with
    // one more attribute than an engine's tags carry after it, or thousands. The declaration is "<?xml" and XML's white
    // space after it, whichever.
    void aHostileAnswerIsRefusedQuickly()
    {
        const QByteArray declaration = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>";
        const QByteArray envelope = QByteArray("<a:Envelope xmlns:a=\"") + amt::soapNamespace + "\"";
        const QByteArray opening = declaration + envelope;
        QByteArray heavy = opening;
        for (int attribute = 0; heavy.size() < qsizetype{120} * 1024; ++attribute) {
            heavy += " b" + QByteArray::number(attribute) + "=\"\"";
        }
        heavy += "><a:Body></a:Body></a:Envelope>";
        QByteArray attributes;
        for (int attribute = 0; attribute < 10'000; ++attribute) {
            attributes += " b" + QByteArray::number(attribute) + "=\"\"";
        }
        const QByteArray end = "</a:Body></a:Envelope>";
        const QByteArray body = "><a:Body>" + end;
        const QByteArray inData = opening + "><a:Body><![CDATA[ it's ]]><a:List" + attributes + "/>" + end;
        const QList<std::pair<const char*, QByteArray>> hostile{
            {"attributes", heavy},
            {"a comment", declaration + "<!-- it's -->" + envelope + attributes + body},
            {"character data", inData},
            {"an instruction", declaration + "<?note it's?>" + envelope + attributes + body},
            {"the declaration", "<?xml version=\"1.0\"" + attributes + "?>" + envelope + body},
            {"an instruction named as the declaration begins", "<?xml-stylesheet '?>" + envelope + attributes + body},
        };
        for (const auto& [what, answer] : hostile) {
            QVERIFY(answer.size() <= amt::mostAnswerBytes);
            QElapsedTimer took;
            took.start();
            int read = 0;
            for (; read < 20 && took.elapsed() < 5000; ++read) {
                const base::Result<amt::Soap> said = amt::soapOf(200, amt::soapKind, answer);
                QVERIFY2(!said.ok(), what);
                QCOMPARE(said.error().code, std::string("bad_response"));
            }
            const QString said = u"%1: %2 of 20 in %3 ms"_s.arg(QLatin1StringView(what)).arg(read).arg(took.elapsed());
            QVERIFY2(read == 20, qPrintable(said));
        }
        QByteArray light = opening;
        for (int attribute = 0; attribute < 60; ++attribute) {
            light += " b" + QByteArray::number(attribute) + "=\"\"";
        }
        light += "><a:Body></a:Body></a:Envelope>";
        QVERIFY(amt::soapOf(200, amt::soapKind, light).ok());
        for (const QByteArray& space : {" "_ba, "\t"_ba, "\r\n"_ba}) {
            QVERIFY2(amt::soapOf(200, amt::soapKind, "<?xml" + space + light.mid(6)).ok(), space.toHex().constData());
        }
        QByteArray past = envelope;
        for (int attribute = 0; attribute < 65; ++attribute) {
            past += " b" + QByteArray::number(attribute) + "=\"\"";
        }
        const base::Result<amt::Soap> named =
            amt::soapOf(200, amt::soapKind, "<?xml-stylesheet '?>" + past + "><a:Body></a:Body></a:Envelope>");
        QVERIFY(!named.ok());
        QVERIFY(QString::fromStdString(named.error().message).contains(u"an instruction"_s));
    }

    // T3: a namespace is kept once, however many elements are in it. One declared on the root as long as an answer lets
    // it be, and inherited by as many elements as are read, is refused at once (each element held a copy of its own:
    // some 2 GiB from 128 KiB, on the interface thread); one as long as is let be (256 signs: an engine's are under a
    // hundred) is read, one copy for every element in it; one a sign longer is refused.
    void aLongNamespaceInheritedByManyElementsIsRefused()
    {
        QByteArray inherited = "<e xmlns=\"" + QByteArray(65'400, 'n') + "\">";
        for (int element = 1; element < 16'384; ++element) {
            inherited += "<a/>";
        }
        inherited += "</e>";
        QVERIFY(inherited.size() <= amt::mostAnswerBytes);
        QElapsedTimer took;
        took.start();
        int read = 0;
        for (; read < 20 && took.elapsed() < 5000; ++read) {
            const base::Result<amt::Soap> said = amt::soapOf(200, amt::soapKind, inherited);
            QVERIFY(!said.ok());
            QCOMPARE(said.error().code, std::string("bad_response"));
        }
        QVERIFY2(read == 20, qPrintable(u"%1 of 20 in %2 ms"_s.arg(read).arg(took.elapsed())));
        const auto listIn = [](const QByteArray& space) {
            QByteArray made = QByteArray("<a:Envelope xmlns:a=\"") + amt::soapNamespace + "\"><a:Body>";
            made += "<g:List xmlns:g=\"" + space + "\">";
            for (int item = 0; item < 100; ++item) {
                made += "<g:Item>1</g:Item>";
            }
            return made + "</g:List></a:Body></a:Envelope>";
        };
        const QByteArray longest = "urn:" + QByteArray(252, 's');
        const base::Result<amt::Soap> kept = amt::soapOf(200, amt::soapKind, listIn(longest));
        QVERIFY(kept.ok());
        const amt::Node* const list = kept.value().body.child(u"List", QString::fromLatin1(longest));
        QVERIFY(list != nullptr);
        QCOMPARE(list->children.size(), qsizetype{100});
        for (const amt::Node& item : list->children) {
            QCOMPARE(item.space, QString::fromLatin1(longest));
            QVERIFY(item.space.constData() == list->space.constData()); // (one copy for all of them)
        }
        const base::Result<amt::Soap> longer = amt::soapOf(200, amt::soapKind, listIn(longest + "s"));
        QCOMPARE(codeOf(longer), std::string("bad_response"));
    }

    // T9: AMI's placeholder UUID, which boards whose maker left it in give (SPEC section 8), is no PC's number in
    // either byte order: none, as an engine's word and as the identity reads it. One a digit away from it is a number.
    void aPlaceholderUuidIsNoNumber()
    {
        const QList<QString> placeholders{u"03000200040005000006000700080009"_s, u"00020003000400050006000700080009"_s};
        for (const QString& placeholder : placeholders) {
            QCOMPARE(amt::numberSaid({placeholder}, false), std::optional<QString>(QString()));
            QVERIFY(amt::ownNumber(placeholder).isEmpty());
            QVERIFY(!core::AmtIdentity::numberOf(placeholder).has_value());
        }
        const QString near = u"03000200040005000006000700080008"_s;
        QVERIFY(amt::isOwnNumber(amt::numberSaid({near}, false).value_or(QString())));
        QCOMPARE(core::AmtIdentity::numberOf(near), std::optional<QString>(amt::ownNumber(near)));
    }

    // F1: a fault is said within its line, 300 bytes as its words are handed on (UTF-8), whatever signs the engine
    // wrote its reason in: one held to 200 signs may be 600 bytes. fuzz_amt found one at gate int030l, a reason with
    // 112 bytes in it that are no UTF-8, each read as the sign that stands for one (three bytes): said in 435. Where
    // the words do not fit they are cut short at a whole sign, never right after a blank; where they fit, said whole:
    // the reason, else the subcode, else the status.
    void aFaultIsSaidWithinItsLine()
    {
        const QString opening = u"The machine answered: "_s;
        const auto faultOf = [](const QByteArray& subcode, const QByteArray& reason) {
            QByteArray made = QByteArray("<a:Envelope xmlns:a=\"") + amt::soapNamespace +
                              "\"><a:Body><a:Fault><a:Code><a:Value>a:Receiver</a:Value>";
            if (!subcode.isEmpty()) {
                made += "<a:Subcode><a:Value>b:" + subcode + "</a:Value></a:Subcode>";
            }
            made += "</a:Code>";
            if (!reason.isEmpty()) {
                made += "<a:Reason><a:Text xml:lang=\"en-US\">" + reason + "</a:Text></a:Reason>";
            }
            const base::Result<amt::Soap> read =
                amt::soapOf(500, amt::soapKind, made + "</a:Fault></a:Body></a:Envelope>");
            return read ? read.value() : amt::Soap{};
        };
        // Said within its line, in whole signs (its bytes read back as they are), and never ending in a blank.
        const auto saidOf = [](const amt::Soap& fault) {
            const base::Error said = amt::faultSaid(fault);
            const QString words = QString::fromStdString(said.message);
            const bool right = said.code == "bad_response" && said.message.size() <= 300 &&
                               words.toStdString() == said.message && !words.endsWith(u' ');
            return std::pair{words, right ? QString() : u"%1 bytes: %2"_s.arg(said.message.size()).arg(words)};
        };
        // The find's own shape: no subcode, and in the reason 112 bytes that are no UTF-8.
        const QByteArray found = "The service cannot comply with the request due to internal processing e" +
                                 QByteArray(112, '\xff') + "rrors.";
        const amt::Soap foundFault = faultOf({}, found);
        QVERIFY(foundFault.isFault);
        QVERIFY(foundFault.reason.size() <= 200);
        const auto [foundWords, foundWrong] = saidOf(foundFault);
        QVERIFY2(foundWrong.isEmpty(), qPrintable(foundWrong));
        QVERIFY(foundWords.startsWith(opening + u"The service cannot comply"_s));
        // 200 signs of three bytes each: as many as fit, 92 (278 bytes after the opening's 22).
        const QString euros(200, QChar(0x20AC));
        const amt::Soap many = faultOf({}, euros.toUtf8());
        QCOMPARE(many.reason, euros);
        const auto [manyWords, manyWrong] = saidOf(many);
        QVERIFY2(manyWrong.isEmpty(), qPrintable(manyWrong));
        QCOMPARE(manyWords, opening + QString(92, QChar(0x20AC)));
        // Cut where a blank would end it: the blank goes too.
        const QString blank = u"a"_s + QString(92, QChar(0x20AC)) + u" "_s + QString(40, QChar(0x20AC));
        const auto [blankWords, blankWrong] = saidOf(faultOf({}, blank.toUtf8()));
        QVERIFY2(blankWrong.isEmpty(), qPrintable(blankWrong));
        QCOMPARE(blankWords, opening + u"a"_s + QString(92, QChar(0x20AC)));
        // Signs of four bytes (two halves each), however a fault came to hold them: never half of one.
        amt::Soap wide;
        wide.status = 500;
        wide.isFault = true;
        const std::u32string faces(100, char32_t{0x1F600});
        wide.reason = QString::fromUcs4(faces.data(), static_cast<qsizetype>(faces.size()));
        QCOMPARE(wide.reason.size(), qsizetype{200});
        const auto [wideWords, wideWrong] = saidOf(wide);
        QVERIFY2(wideWrong.isEmpty(), qPrintable(wideWrong));
        QCOMPARE(wideWords, opening + wide.reason.first(qsizetype{69} * 2));
        // What fits is said whole: an engine's own reason, 200 signs of one byte, a subcode of 64 of three, a status.
        const QString usual = u"The service cannot comply with the request due to internal processing errors."_s;
        QCOMPARE(saidOf(faultOf("InternalError", usual.toUtf8())).first, opening + usual);
        const QString longest(200, u'x');
        QCOMPARE(saidOf(faultOf({}, longest.toUtf8())).first, opening + longest);
        const QString subcode(64, QChar(0x20AC));
        const amt::Soap coded = faultOf(subcode.toUtf8(), {});
        QCOMPARE(coded.subcode, subcode);
        QCOMPARE(saidOf(coded).first, opening + subcode);
        amt::Soap bare;
        bare.status = 500;
        bare.isFault = true;
        QCOMPARE(saidOf(bare).first, opening + u"HTTP 500"_s);
    }

    // --- Signing in and asking -----------------------------------------------------------------------------------

    // Asked without the password first, then signed in by Digest with what the engine handed out (each of its hashes;
    // over TLS and plain; with or without the Server header, which a question does not need), and every question after
    // that signed anew: the password once counted.
    void aQuestionIsSignedInAndAnswered_data()
    {
        QTest::addColumn<bool>("tls");
        QTest::addColumn<int>("algorithm");
        QTest::addColumn<bool>("saysWhatItIs");
        QTest::newRow("TLS, MD5") << true << int(AmtByHand::Algorithm::Md5) << true;
        QTest::newRow("plain, MD5") << false << int(AmtByHand::Algorithm::Md5) << true;
        QTest::newRow("plain, MD5-sess") << false << int(AmtByHand::Algorithm::Md5Sess) << true;
        QTest::newRow("TLS, SHA-256") << true << int(AmtByHand::Algorithm::Sha256) << true;
        QTest::newRow("plain, SHA-256-sess") << false << int(AmtByHand::Algorithm::Sha256Sess) << true;
        QTest::newRow("no Server header") << false << int(AmtByHand::Algorithm::Md5) << false;
    }
    void aQuestionIsSignedInAndAnswered()
    {
        QFETCH(bool, tls);
        QFETCH(int, algorithm);
        QFETCH(bool, saysWhatItIs);
        AmtByHand engine(tls ? std::optional<Tls>(tlsOf("first")) : std::nullopt);
        QVERIFY(engine.isListening());
        engine.algorithm = static_cast<AmtByHand::Algorithm>(algorithm);
        engine.saysWhatItIs = saysWhatItIs;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        const base::Result<amt::Soap> first = askOf(asker, chassis());
        QCOMPARE(codeOf(first), std::string("answered"));
        QVERIFY(!first.value().isFault);
        QVERIFY(first.value().body.child(u"CIM_Chassis", QString::fromLatin1(amt::cimSchema) + u"CIM_Chassis"_s));
        QCOMPARE(asker.signedInRealm(), engine.realm);
        QCOMPARE(engine.unsignedAsked, 1);
        QCOMPARE(engine.signIns, 2);
        QCOMPARE(engine.rejections, 0);
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
        QVERIFY(!run.pacing->standing(mark).has_value());
        QVERIFY(run.signIns->takenBefore(mark));
        // The next questions go signed, in the order asked, nothing asked without the password again.
        std::optional<base::Result<amt::Soap>> second;
        std::optional<base::Result<amt::Soap>> third;
        asker.ask(general(), [&](base::Result<amt::Soap> said) {
            QVERIFY(!third.has_value());
            second.emplace(std::move(said));
        });
        asker.ask(chassis(), [&](base::Result<amt::Soap> said) { third.emplace(std::move(said)); });
        QTRY_VERIFY_WITH_TIMEOUT(third.has_value(), 10'000);
        QVERIFY(second.has_value() && second->ok() && third.has_value() && third->ok());
        QCOMPARE(engine.unsignedAsked, 1);
        QCOMPARE(engine.signIns, 4);
        QCOMPARE(engine.requests.size(), 4);
        QCOMPARE(engine.requests.at(2).second, "AMT_GeneralSettings"_ba);
        QCOMPARE(engine.requests.at(3).second, "CIM_Chassis"_ba);
    }

    // A wrong password is a verdict: said as one, held as every family's, and not offered again meanwhile. One try,
    // also where the engine closes its line after every 401 (step 6) and the sign-in follows the first to a new line:
    // its 401 there is the verdict, as on a line kept.
    void aWrongPasswordIsAVerdictAndWaits_data()
    {
        QTest::addColumn<bool>("closesAfterEvery401");
        QTest::newRow("its line kept") << false;
        QTest::newRow("in the clear, every 401 closing its line") << true;
    }
    void aWrongPasswordIsAVerdictAndWaits()
    {
        QFETCH(bool, closesAfterEvery401);
        AmtByHand engine;
        if (closesAfterEvery401) {
            engine.closesAfterAChallenge = 1000;
            engine.closesAfterARefusal = true;
            engine.closesAfterMs = 9;
        }
        const Run run;
        AmtAsker asker(whereOf(engine), u"wrong"_s, run.pace());
        const base::Result<amt::Soap> came = askOf(asker, chassis());
        QCOMPARE(codeOf(came), std::string("auth_failed"));
        QCOMPARE(came.error().message, AmtAsker::passwordRefused().message);
        QCOMPARE(engine.signIns, 1);
        QCOMPARE(engine.rejections, 1);
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"wrong");
        QCOMPARE(run.pacing->times(mark), 1);
        QCOMPARE(run.pacing->waitLeftMs(mark), 60'000);
        // Asked again at once, by this asker or one made anew: nothing goes.
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("auth_failed"));
        AmtAsker anew(whereOf(engine), u"wrong"_s, run.pace());
        QCOMPARE(codeOf(askOf(anew, chassis())), std::string("auth_failed"));
        QCOMPARE(engine.signIns, 1);
        QCOMPARE(engine.unsignedAsked, 1);
        QCOMPARE(engine.stand->unheard, 0);
    }

    // What does not ask for a Digest sign-in as an engine does gets no password at all; what says it is busy is asked
    // again after a while, and not at every look.
    void noPasswordGoesWhereNoDigestIsAsked_data()
    {
        QTest::addColumn<bool>("basicOnly");
        QTest::addColumn<int>("unsignedStatus");
        QTest::addColumn<QString>("code");
        QTest::addColumn<bool>("held");
        QTest::newRow("Basic only") << true << 0 << u"bad_response"_s << false;
        QTest::newRow("no sign-in asked") << false << 200 << u"bad_response"_s << false;
        QTest::newRow("another refusal") << false << 403 << u"bad_response"_s << false;
        QTest::newRow("busy") << false << 503 << u"no_sign_in"_s << true;
        QTest::newRow("too many asking") << false << 429 << u"no_sign_in"_s << true;
    }
    void noPasswordGoesWhereNoDigestIsAsked()
    {
        QFETCH(bool, basicOnly);
        QFETCH(int, unsignedStatus);
        QFETCH(QString, code);
        QFETCH(bool, held);
        AmtByHand engine;
        engine.basicOnly = basicOnly;
        if (unsignedStatus != 0) {
            engine.unsignedStatus = unsignedStatus;
        }
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        QCOMPARE(QString::fromStdString(codeOf(askOf(asker, chassis()))), code);
        QCOMPARE(engine.signIns, 0);
        QCOMPARE(engine.unsignedAsked, 1);
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
        QCOMPARE(run.pacing->times(mark), 0);
        QCOMPARE(run.pacing->waitLeftMs(mark) > 0, held);
        // (Held: not asked again meanwhile. Not held: asked again, still with nothing of the password.)
        static_cast<void>(askOf(asker, chassis()));
        QCOMPARE(engine.unsignedAsked, held ? 1 : 2);
        QCOMPARE(engine.signIns, 0);
    }

    // M1: what asks for a Digest sign-in as an engine does, and does not say that it is one (neither its Server header
    // nor its realm), gets nothing of the password, over TLS or plain; nor does a fresh challenge from such a thing at
    // the address of an engine signed in to (a plain no in its realm, or a nonce said to have run out): the question
    // that met it goes no further. No verdict on the password either way.
    void noPasswordGoesToWhatIsNoEngine_data()
    {
        QTest::addColumn<bool>("tls");
        QTest::newRow("plain") << false;
        QTest::newRow("TLS") << true;
    }
    void noPasswordGoesToWhatIsNoEngine()
    {
        QFETCH(bool, tls);
        const auto made = [tls] {
            return std::make_unique<AmtByHand>(tls ? std::optional<Tls>(tlsOf("first")) : std::nullopt);
        };
        const Run run;
        const std::unique_ptr<AmtByHand> other = made();
        other->saysWhatItIs = false;
        other->realm = "Router";
        AmtAsker asker(whereOf(*other), u"secret"_s, run.pace());
        const base::Result<amt::Soap> came = askOf(asker, chassis());
        QCOMPARE(codeOf(came), std::string("bad_response"));
        QCOMPARE(came.error().message, nothingWent);
        QCOMPARE(other->unsignedAsked, 1);
        QCOMPARE(other->signIns, 0);
        for (const Asked& one : other->stand->asked) {
            QVERIFY(!one.headers.contains("authorization"));
        }
        QCOMPARE(run.pacing->times(AmtAsker::markOf(asker.where(), u"secret")), 0);
        for (const bool stale : {false, true}) {
            const std::unique_ptr<AmtByHand> engine = made();
            AmtAsker signedIn(whereOf(*engine), u"secret"_s, run.pace());
            QVERIFY(askOf(signedIn, chassis()).ok());
            const int signIns = engine->signIns;
            engine->saysWhatItIs = false;
            engine->realm = "Router";
            engine->checksRealm = !stale;
            engine->staleOnce = stale;
            const base::Result<amt::Soap> after = askOf(signedIn, chassis());
            QCOMPARE(codeOf(after), std::string("bad_response"));
            QCOMPARE(after.error().message, aSignedOneWent);
            QCOMPARE(engine->signIns, signIns + 1); // (the question that met it, signed for the engine it was)
            QCOMPARE(run.pacing->times(AmtAsker::markOf(signedIn.where(), u"secret")), 0);
        }
    }

    // T2: what said at the address that it is no engine leaves no challenge behind it. Once an engine answers there
    // again, the same asker asks it without the password, and signs in.
    void anEngineBackAfterANonEngineIsSignedIntoAgain()
    {
        AmtByHand engine;
        const QByteArray realm = engine.realm;
        engine.saysWhatItIs = false;
        engine.realm = "Router";
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        const base::Result<amt::Soap> first = askOf(asker, chassis());
        QCOMPARE(codeOf(first), std::string("bad_response"));
        QCOMPARE(first.error().message, nothingWent);
        QCOMPARE(engine.signIns, 0);
        engine.saysWhatItIs = true;
        engine.realm = realm;
        const base::Result<amt::Soap> back = askOf(asker, chassis());
        QVERIFY2(back.ok(), back ? "" : back.error().message.c_str());
        QCOMPARE(engine.unsignedAsked, 2);
        QCOMPARE(asker.signedInRealm(), realm);
    }

    // T2: every 401 is judged whole, whatever nonce it hands out: one from what says it is no engine that repeats the
    // nonce the engine handed out (the address changed hands, say) has nothing signed after it. The question that met
    // it was signed for the engine it was.
    void aRepeatedNonceIsJudgedAsAnyChallenge()
    {
        AmtByHand engine;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        QVERIFY(askOf(asker, chassis()).ok());
        const int signIns = engine.signIns;
        engine.saysWhatItIs = false;
        engine.realm = "Router";
        engine.repeatsItsNonce = true;
        const base::Result<amt::Soap> after = askOf(asker, chassis());
        QCOMPARE(codeOf(after), std::string("bad_response"));
        QCOMPARE(after.error().message, aSignedOneWent);
        QCOMPARE(engine.signIns, signIns + 1);
        QCOMPARE(run.pacing->times(AmtAsker::markOf(asker.where(), u"secret")), 0);
    }

    // T1: a question signed with the password goes only on the line the engine was asked on without it. Where that line
    // ended meanwhile (an engine closes a line it kept idle), the engine is asked without the password on the new one
    // first: one in the realm the password was taken in is asked the question, with no sign-in counted (one question
    // more for each new line); what says it is no engine gets nothing signed.
    void aNewLineIsAskedUnsignedBeforeAnythingSigned()
    {
        AmtByHand engine;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        QVERIFY(askOf(asker, chassis()).ok());
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
        engine.stand->endLines();
        QTest::qWait(300);
        int signIns = engine.signIns;
        const base::Result<amt::Soap> again = askOf(asker, chassis());
        QVERIFY2(again.ok(), again ? "" : again.error().message.c_str());
        QCOMPARE(engine.unsignedAsked, 2);
        QCOMPARE(engine.signIns, signIns + 1);
        QVERIFY(!run.pacing->standing(mark).has_value());
        // Ended again, and what answers on the new line says it is no engine.
        engine.stand->endLines();
        QTest::qWait(300);
        engine.saysWhatItIs = false;
        engine.realm = "Router";
        const qsizetype before = engine.stand->asked.size();
        const int lineBefore = engine.stand->asked.constLast().line;
        signIns = engine.signIns;
        const base::Result<amt::Soap> came = askOf(asker, chassis());
        QCOMPARE(codeOf(came), std::string("bad_response"));
        QCOMPARE(came.error().message, nothingWent);
        QCOMPARE(engine.signIns, signIns);
        QCOMPARE(engine.unsignedAsked, 3);
        QVERIFY(engine.stand->asked.size() > before);
        for (qsizetype at = before; at < engine.stand->asked.size(); ++at) {
            QVERIFY(engine.stand->asked.at(at).line > lineBefore);
            QVERIFY(!engine.stand->asked.at(at).headers.contains("authorization"));
        }
        QVERIFY(asker.signedInRealm().isEmpty());
        QCOMPARE(run.pacing->times(mark), 0);
    }

    // T1, R4, as step 6 found engines: the engine closes the line right after its 401 to the question asked without the
    // password, before the first sign-in. The sign-in answers that 401 on a line made anew to the very address it came
    // from, once, and is not asked without the password again first. An engine that answers there is signed in to on
    // that line, and the question goes on it. What answers there and says it is no engine had that one sign-in, which
    // answered the engine's 401, and nothing more: no verdict on the password, held back as a sign-in that came to
    // nothing, and nothing sent at the next look.
    void aLineClosedAfterTheFirst401HasTheSignInFollowItThereOnce()
    {
        for (const bool engineThere : {false, true}) {
            AmtByHand engine;
            engine.closesAfterAChallenge = 1;
            if (!engineThere) {
                // (From the second question on, what answers says it is no engine.)
                engine.stand->beforeAnswer = [&engine] {
                    if (engine.unsignedAsked > 0) {
                        engine.saysWhatItIs = false;
                        engine.realm = "Router";
                    }
                };
            }
            const Run run;
            AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
            const base::Result<amt::Soap> came = askOf(asker, chassis());
            engine.stand->beforeAnswer = nullptr;
            QCOMPARE(engine.unsignedAsked, 1);
            const QList<Asked>& asked = engine.stand->asked;
            QCOMPARE(asked.size(), qsizetype{engineThere ? 3 : 2});
            QVERIFY(!asked.at(0).headers.contains("authorization"));
            QVERIFY(asked.at(1).headers.contains("authorization"));
            QVERIFY(asked.at(1).line > asked.at(0).line);
            QCOMPARE(asked.at(1).at, asked.at(0).at);
            // (Signed with the nonce of the 401 it followed.)
            QCOMPARE(fieldsOf(asked.at(1).headers.value("authorization")).value("nonce"),
                     engine.noncesHandedOut.value(0));
            QCOMPARE(engine.stand->unheard, 0);
            const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
            if (engineThere) {
                QVERIFY2(came.ok(), came ? "" : came.error().message.c_str());
                QCOMPARE(engine.signIns, 2);
                QCOMPARE(asked.at(2).line, asked.at(1).line);
                QVERIFY(!run.pacing->standing(mark).has_value());
            } else {
                QCOMPARE(codeOf(came), std::string("no_sign_in"));
                QVERIFY2(QString::fromStdString(came.error().message).contains(u"does not say that it is an Intel"_s),
                         came.error().message.c_str());
                QCOMPARE(engine.signIns, 1);
                QCOMPARE(run.pacing->times(mark), 0);
                QCOMPARE(run.pacing->silent(mark), 1);
                QCOMPARE(codeOf(askOf(asker, chassis())), std::string("no_sign_in"));
                QCOMPARE(asked.size(), qsizetype{2});
            }
        }
    }

    // T1, as step 6 found engines: an asker held to no address goes by the card's name ("localhost" here, which both of
    // this PC's loopback addresses answer to), and what answers a 401 that closed its line follows it to the very
    // address that line reached, never to wherever the name is found then. The engine at the address first reached
    // closes its line after its 401; what is at the other address says it is no engine. Where the first address goes on
    // answering, the sign-in and the question go there; where it takes nobody new, they go nowhere, and the other
    // address gets nothing signed. Each way, whichever address the name is found at first.
    void aSignInFollowsA401ToItsAddressNeverToItsName_data()
    {
        QTest::addColumn<bool>("goesOn");
        QTest::newRow("the address goes on answering") << true;
        QTest::newRow("the address takes nobody new") << false;
    }
    void aSignInFollowsA401ToItsAddressNeverToItsName()
    {
        QFETCH(bool, goesOn);
        const QList<QHostAddress> found = QHostInfo::fromName(u"localhost"_s).addresses();
        QVERIFY2(found.contains(QHostAddress(QHostAddress::LocalHost)) &&
                     found.contains(QHostAddress(QHostAddress::LocalHostIPv6)),
                 "\"localhost\" is found at both loopback addresses");
        AmtByHand onV4;
        QVERIFY(onV4.isListening());
        AmtByHand onV6({}, {}, AmtByHand::Where{QHostAddress(QHostAddress::LocalHostIPv6), onV4.port()});
        QVERIFY2(onV6.isListening(), "another at ::1, at the first's ports");
        AmtByHand* first = nullptr;
        const auto reached = [&first, goesOn](AmtByHand& here, AmtByHand& other) {
            return [&first, goesOn, &here, &other] {
                if (first != nullptr) {
                    return;
                }
                first = &here;
                if (!goesOn) {
                    here.stand->takeNoMoreAnywhere();
                }
                other.saysWhatItIs = false;
                other.realm = "Router";
            };
        };
        for (AmtByHand* engine : {&onV4, &onV6}) {
            engine->closesAfterAChallenge = 1000;
            engine->closesAfterARefusal = true;
            engine->closesAfterMs = 9;
        }
        onV4.stand->beforeAnswer = reached(onV4, onV6);
        onV6.stand->beforeAnswer = reached(onV6, onV4);
        const Run run;
        // (Time for Windows' refusal of a loopback address nobody listens at, which takes it a while, before a line by
        // the name would try the other address.)
        AmtAsker::Pace pace = run.pace();
        pace.connectWithinMs = 10'000;
        pace.quietMs = 10'000;
        pace.signInQuietMs = 10'000;
        pace.transferMs = 10'000;
        AmtAsker::Where where = whereOf(onV4);
        where.address.setHost(u"localhost"_s);
        AmtAsker asker(where, u"secret"_s, pace);
        const base::Result<amt::Soap> came = askOf(asker, chassis(), 60'000);
        onV4.stand->beforeAnswer = nullptr;
        onV6.stand->beforeAnswer = nullptr;
        QVERIFY(first != nullptr);
        AmtByHand& other = first == &onV4 ? onV6 : onV4;
        QCOMPARE(first->unsignedAsked, 1);
        QCOMPARE(first->stand->unheard, 0);
        for (const Asked& one : std::as_const(other.stand->asked)) {
            QVERIFY(!one.headers.contains("authorization"));
        }
        QCOMPARE(other.signIns, 0);
        if (goesOn) {
            QVERIFY2(came.ok(), came ? "" : came.error().message.c_str());
            QCOMPARE(first->signIns, 2);
            QVERIFY(other.stand->asked.isEmpty());
        } else {
            QVERIFY(!came.ok());
            QCOMPARE(first->signIns, 0);
        }
    }

    // Step 6: a real engine said "Connection: close" with every 401, to a question without the password too, and closed
    // its line some 9 ms after it, answering nothing sent on it meanwhile, and took its nonce on a new line. Over TLS
    // the sign-in goes on a new line, never on the closing one, whatever the 401 says of its line: Qt's HTTP makes a
    // new line after every 401 it does not answer itself (signedOnItsLineAlone). Over plain HTTP what answers a 401
    // follows it, once, to a line made anew to the address it came from (DeviceAsker::Ask::anewToItsPeer): a nonce
    // said to have run out at the sign-in too. No line falls under it, nothing is sent on a closing one, and nothing is
    // asked again. A command goes on the line the answer it is bound to came on; after the engine ended that line,
    // the next question asks without the password first, and follows its 401 so too.
    void anEngineThatClosesAfterEvery401IsSignedInToOnANewLine_data()
    {
        QTest::addColumn<bool>("encrypted");
        QTest::addColumn<bool>("stale");
        QTest::newRow("over TLS") << true << false;
        QTest::newRow("in the clear") << false << false;
        QTest::newRow("in the clear, a nonce that ran out at the sign-in") << false << true;
    }
    void anEngineThatClosesAfterEvery401IsSignedInToOnANewLine()
    {
        QFETCH(bool, encrypted);
        QFETCH(bool, stale);
        AmtByHand engine(encrypted ? std::optional<Tls>(tlsOf("first")) : std::nullopt);
        QVERIFY(engine.isListening());
        engine.closesAfterAChallenge = 1000;
        engine.closesAfterARefusal = true;
        engine.closesAfterMs = 9;
        engine.staleOnce = stale;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        const base::Result<amt::Soap> came = askOf(asker, chassis());
        QVERIFY2(came.ok(), came ? "" : came.error().message.c_str());
        QCOMPARE(engine.stand->unheard, 0);
        QCOMPARE(engine.unsignedAsked, 1);
        QCOMPARE(engine.stalesSent, stale ? 1 : 0);
        QCOMPARE(engine.signIns, stale ? 3 : 2);
        QCOMPARE(engine.rejections, 0);
        const QList<Asked>& asked = engine.stand->asked;
        QCOMPARE(asked.size(), qsizetype{stale ? 4 : 3});
        QVERIFY(!asked.at(0).headers.contains("authorization"));
        for (qsizetype at = 1; at < asked.size(); ++at) {
            QVERIFY(asked.at(at).headers.contains("authorization"));
            QCOMPARE(asked.at(at).at, asked.at(0).at);
            // (Each 401 closed its line: what followed it went on a later one; the 200 kept its line for the question.)
            QVERIFY(asked.at(at).line > asked.at(0).line);
            QVERIFY(at + 1 == asked.size() || asked.at(at + 1).line >= asked.at(at).line);
        }
        if (stale) {
            QVERIFY(asked.at(2).line > asked.at(1).line);
        }
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
        QVERIFY(!run.pacing->standing(mark).has_value());
        // An act, bound to that answer.
        QCOMPARE(codeOf(commandOf(asker, asker.answeredUnder())), std::string("answered"));
        QCOMPARE(commandsIn(engine), 1);
        // The engine ends the line the answers came on: asked without the password once more, over plain HTTP alone.
        engine.stand->endLines();
        QTest::qWait(300);
        const base::Result<amt::Soap> again = askOf(asker, chassis());
        QVERIFY2(again.ok(), again ? "" : again.error().message.c_str());
        QCOMPARE(engine.unsignedAsked, encrypted ? 1 : 2);
        QCOMPARE(engine.stand->unheard, 0);
        QCOMPARE(engine.rejections, 0);
        QVERIFY(!run.pacing->standing(mark).has_value());
    }

    // Over plain HTTP only what answers a 401 follows it to a line made anew (AmtAsker::m_challengeJustGiven): where
    // the engine ends the line right behind its yes to the sign-in, the question signed after that yes, with the
    // challenge still in hand, finds no line and goes nowhere; it is asked again from the start, without the password
    // first on the new line (T1), and signed right behind that 401.
    void onlyWhatAnswersA401FollowsItToALineMadeAnew()
    {
        AmtByHand engine;
        QVERIFY(engine.isListening());
        engine.closesAfterAChallenge = 1000;
        engine.closesAfterARefusal = true;
        engine.closesAfterMs = 9;
        int signedSeen = 0;
        engine.stand->beforeAnswer = [&engine, &signedSeen] {
            // (The yes to the first signed question, the sign-in, ends its line right behind it, saying nothing.)
            const bool signedOne = engine.stand->asked.last().headers.contains("authorization");
            signedSeen += signedOne ? 1 : 0;
            engine.stand->closesSilently = signedOne && signedSeen == 1;
        };
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        const base::Result<amt::Soap> came = askOf(asker, chassis());
        QVERIFY2(came.ok(), came ? "" : came.error().message.c_str());
        QCOMPARE(engine.unsignedAsked, 2);
        QCOMPARE(engine.rejections, 0);
        const QList<Asked>& asked = engine.stand->asked;
        QVERIFY(!asked.at(0).headers.contains("authorization"));
        QVERIFY(asked.at(1).headers.contains("authorization"));
        QVERIFY(!asked.at(asked.size() - 2).headers.contains("authorization"));
        QVERIFY(asked.last().headers.contains("authorization"));
        QVERIFY(!run.pacing->standing(AmtAsker::markOf(asker.where(), u"secret")).has_value());
    }

    // W1: a sign-in follows a 401 that closed its line only right behind it. Where it waits first for another asker's
    // sign-in with the same password (the redirection port's, out as the 401 comes), that 401 is no word for it after
    // the wait: it finds no line, and the engine is asked without the password again on a new one; the sign-in follows
    // that 401, signed with its nonce, never with the one handed out before the wait.
    void aSignInThatWaitedForAnotherFollowsNoOld401()
    {
        AmtByHand engine;
        QVERIFY(engine.isListening());
        engine.closesAfterAChallenge = 1000;
        engine.closesAfterARefusal = true;
        engine.closesAfterMs = 9;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
        bool otherOut = false;
        engine.stand->beforeAnswer = [&run, &mark, &otherOut, &asker] {
            if (std::exchange(otherOut, true)) {
                return;
            }
            // (The other port's sign-in goes out as the first question is answered, and is taken a while later, long
            // after this 401's line has closed.)
            static_cast<void>(run.pacing->sent(mark, SignInPacing::Steps{60'000, 10'000, 30'000}));
            QTimer::singleShot(600, &asker, [&run, &mark] { run.pacing->accepted(mark); });
        };
        const base::Result<amt::Soap> came = askOf(asker, chassis());
        engine.stand->beforeAnswer = nullptr;
        QVERIFY2(came.ok(), came ? "" : came.error().message.c_str());
        QCOMPARE(engine.unsignedAsked, 2);
        QCOMPARE(engine.stand->unheard, 0);
        QCOMPARE(engine.rejections, 0);
        const QList<Asked>& asked = engine.stand->asked;
        QCOMPARE(asked.size(), qsizetype{4});
        QVERIFY(!asked.at(0).headers.contains("authorization"));
        QVERIFY(!asked.at(1).headers.contains("authorization"));
        QVERIFY(asked.at(1).line > asked.at(0).line);
        QVERIFY(asked.at(2).headers.contains("authorization"));
        QVERIFY(asked.at(2).line > asked.at(1).line);
        QCOMPARE(asked.at(2).at, asked.at(1).at);
        QCOMPARE(fieldsOf(asked.at(2).headers.value("authorization")).value("nonce"), engine.noncesHandedOut.value(1));
        QVERIFY(!run.pacing->standing(mark).has_value());
    }

    // A nonce that ran out, at the sign-in or at a question, is answered once more with the new one: no verdict.
    void aNonceThatRanOutIsAnsweredOnceMore()
    {
        AmtByHand engine;
        engine.staleOnce = true;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        QVERIFY(askOf(asker, chassis()).ok());
        QCOMPARE(engine.stalesSent, 1);
        engine.staleOnce = true;
        QVERIFY(askOf(asker, chassis()).ok());
        QCOMPARE(engine.stalesSent, 2);
        QCOMPARE(engine.rejections, 0);
        QVERIFY(!run.pacing->standing(AmtAsker::markOf(asker.where(), u"secret")).has_value());
        // (Its nonce runs out after each use: every question answered once more, and answered.)
        engine.nonceUses = 1;
        for (int question = 0; question < 3; ++question) {
            QVERIFY(askOf(asker, chassis()).ok());
        }
        QVERIFY(engine.stalesSent >= 5);
        QCOMPARE(engine.rejections, 0);
    }

    // Another client asked just before, and the engine kept only that one's nonce: said as a nonce that ran out, it is
    // answered once more; said as a plain no (forgetsWithoutSaying), the question signs in once more, and a sign-in
    // with a password the engine took before answers it once more too.
    void aNonceAnotherClientTookIsAnsweredOnceMore()
    {
        AmtByHand engine;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        QVERIFY(askOf(asker, chassis()).ok());
        engine.cutIn = 1;
        QVERIFY(askOf(asker, chassis()).ok());
        QCOMPARE(engine.stalesSent, 1);
        engine.forgetsWithoutSaying = true;
        engine.cutIn = 1;
        QVERIFY(askOf(asker, chassis()).ok());
        QCOMPARE(engine.stalesSent, 2);
        AmtAsker anew(whereOf(engine), u"secret"_s, run.pace());
        engine.cutIn = 1;
        QVERIFY(askOf(anew, chassis()).ok());
        QCOMPARE(engine.stalesSent, 3);
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
        QVERIFY(!run.pacing->standing(mark).has_value());
        QVERIFY(run.signIns->takenBefore(mark));
    }

    // R3, N2: a plain no to a password the engine took before is answered once more. Where the engine closed its line
    // after its no, the once more follows that 401 to a line made anew to its address (as step 6 found engines doing),
    // and its no is the engine's: counted once, as the engine refusing this PC (AmtSignIns::refused), its wait held
    // with nothing sent at any look (a), as on a line kept (theEngineRefusingThisPcIsNoVerdict). Refused after that
    // wait, tried once more a while later, and refused then, it is a verdict: a password changed on the PC is told
    // wrong, one sign-in at each step, each a question later than the 401 before it, which ended its line: the engine
    // is asked without the password first then (b).
    void aNoOnALineTheEngineClosedIsTheEngineRefusing()
    {
        AmtByHand engine;
        Run run;
        const AmtAsker::Pace pace = run.pace();
        {
            AmtAsker first(whereOf(engine), u"secret"_s, pace);
            QVERIFY(askOf(first, chassis()).ok());
        }
        engine.password = "changed";
        engine.closesAfterARefusal = true;
        AmtAsker asker(whereOf(engine), u"secret"_s, pace);
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
        const int signIns = engine.signIns;
        const int unsignedAsked = engine.unsignedAsked;
        for (int look = 0; look < 3; ++look) {
            const base::Result<amt::Soap> came = askOf(asker, chassis());
            QCOMPARE(codeOf(came), std::string("no_sign_in"));
            QCOMPARE(came.error().message, AmtAsker::engineRefusing(false, pace).message);
        }
        // (a) Two sign-ins went (the once more of a password taken before), and two noes came: counted once, as the
        // engine refusing, and its wait whole.
        QCOMPARE(engine.signIns, signIns + 2);
        QCOMPARE(engine.rejections, 2);
        QCOMPARE(engine.unsignedAsked, unsignedAsked + 1);
        QCOMPARE(engine.stand->unheard, 0);
        QVERIFY(run.signIns->refusing(mark));
        QVERIFY(!run.signIns->lastTry(mark));
        QCOMPARE(run.pacing->times(mark), 0);
        QCOMPARE(run.pacing->silent(mark), 0);
        QCOMPARE(run.pacing->waitLeftMs(mark), pace.refusingWaitMs);
        // ...said so to an asker made anew as well, which sends nothing either.
        AmtAsker anew(whereOf(engine), u"secret"_s, pace);
        QCOMPARE(askOf(anew, chassis()).error().message, AmtAsker::engineRefusing(false, pace).message);
        QCOMPARE(engine.signIns, signIns + 2);
        QCOMPARE(engine.unsignedAsked, unsignedAsked + 1);
        // (b) Its time over: refused still, the last try a while later; refused then, the password is told wrong.
        run.clockMs += pace.refusingWaitMs;
        base::Result<amt::Soap> came = askOf(asker, chassis());
        QCOMPARE(came.error().message, AmtAsker::engineRefusing(true, pace).message);
        QCOMPARE(engine.signIns, signIns + 3);
        QCOMPARE(engine.unsignedAsked, unsignedAsked + 2);
        QCOMPARE(run.pacing->waitLeftMs(mark), pace.lastTryMs);
        run.clockMs += pace.lastTryMs;
        came = askOf(asker, chassis());
        QCOMPARE(codeOf(came), std::string("auth_failed"));
        QCOMPARE(came.error().message, AmtAsker::passwordRefused().message);
        QCOMPARE(engine.signIns, signIns + 4);
        QCOMPARE(engine.unsignedAsked, unsignedAsked + 3);
        QCOMPARE(engine.rejections, 4);
        QCOMPARE(run.pacing->times(mark), 1);
        QVERIFY(!run.signIns->refusing(mark));
    }

    // R3, N2: where the once more after a plain no to a password the engine took before goes nowhere (the engine's
    // address takes nobody new once its 401 closed the line), the no it heard counts, once: the engine refusing this
    // PC, its wait held with nothing sent at any look, never put back.
    void aNoWhoseOnceMoreFindsNobodyIsTheEngineRefusing()
    {
        AmtByHand engine;
        const Run run;
        const AmtAsker::Pace pace = run.pace();
        {
            AmtAsker first(whereOf(engine), u"secret"_s, pace);
            QVERIFY(askOf(first, chassis()).ok());
        }
        engine.password = "changed";
        engine.closesAfterARefusal = true;
        const int signIns = engine.signIns;
        const int unsignedAsked = engine.unsignedAsked;
        engine.stand->beforeAnswer = [&engine, signIns] {
            if (engine.signIns == signIns) {
                engine.stand->takeNoMore(); // (from this asker's first question on: nobody new is let in)
            }
        };
        AmtAsker asker(whereOf(engine), u"secret"_s, pace);
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
        for (int look = 0; look < 3; ++look) {
            const base::Result<amt::Soap> came = askOf(asker, chassis());
            QCOMPARE(codeOf(came), std::string("no_sign_in"));
            QCOMPARE(came.error().message, AmtAsker::engineRefusing(false, pace).message);
        }
        engine.stand->beforeAnswer = nullptr;
        QCOMPARE(engine.signIns, signIns + 1);
        QCOMPARE(engine.rejections, 1);
        QCOMPARE(engine.unsignedAsked, unsignedAsked + 1);
        QVERIFY(run.signIns->refusing(mark));
        QCOMPARE(run.pacing->times(mark), 0);
        QCOMPARE(run.pacing->silent(mark), 0);
        QCOMPARE(run.pacing->waitLeftMs(mark), pace.refusingWaitMs);
    }

    // R3, N2 (c): what is not a plain no to a password the engine took before stays no verdict where its once more went
    // nowhere: a nonce said to have run out, on a line the engine closed after it, where the engine's address takes
    // nobody new by then, is held back as a sign-in that came to nothing, counted once, and nothing is sent at the
    // looks within that hold. (Where the address answers, the once more is answered there:
    // anEngineThatClosesAfterEvery401IsSignedInToOnANewLine.)
    void aStaleNoOnALineTheEngineClosedComesToNothing()
    {
        AmtByHand engine;
        const Run run;
        {
            AmtAsker first(whereOf(engine), u"secret"_s, run.pace());
            QVERIFY(askOf(first, chassis()).ok());
        }
        engine.staleOnce = true;
        engine.closesAfterARefusal = true;
        engine.stand->beforeAnswer = [&engine, signedBefore = engine.signIns] {
            if (engine.signIns == signedBefore) {
                engine.stand->takeNoMore(); // (from this asker's first question on: nobody new is let in)
            }
        };
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
        const int signIns = engine.signIns;
        const int unsignedAsked = engine.unsignedAsked;
        for (int look = 0; look < 3; ++look) {
            const base::Result<amt::Soap> came = askOf(asker, chassis());
            QCOMPARE(codeOf(came), std::string("no_sign_in"));
            QVERIFY(came.error().message != AmtAsker::engineRefusing(false, run.pace()).message);
            QVERIFY(run.pacing->waitLeftMs(mark) > 0);
        }
        QCOMPARE(engine.signIns, signIns + 1);
        QCOMPARE(engine.stalesSent, 1);
        QCOMPARE(engine.rejections, 0);
        QCOMPARE(engine.unsignedAsked, unsignedAsked + 1);
        QCOMPARE(run.pacing->times(mark), 0);
        QCOMPARE(run.pacing->silent(mark), 1);
        QVERIFY(run.pacing->waitLeftMs(mark) <= run.pace().signInRetryMs);
        QVERIFY(!run.signIns->refusing(mark));
        QVERIFY(run.signIns->takenBefore(mark));
    }

    // R3, N2, where the asker went: a sign-in told its nonce ran out is answered once more; the asker let go of while
    // that is out, and that refused with a plain no (the password changed on the PC meanwhile), the sign-in reached the
    // engine twice, and the plain no to a password the engine took before is counted, once, as where the asker is: the
    // engine refusing this PC, its wait held, never put back.
    void aPlainNoToASecondTryCountsWhereTheAskerWent()
    {
        AmtByHand engine;
        const Run run;
        {
            AmtAsker first(whereOf(engine), u"secret"_s, run.pace());
            QVERIFY(askOf(first, chassis()).ok());
        }
        const auto signedOne = [](const Asked& one) { return one.headers.contains("authorization"); };
        const qsizetype before = std::ranges::count_if(engine.stand->asked, signedOne);
        engine.staleOnce = true;
        auto asker = std::make_unique<AmtAsker>(whereOf(engine), u"secret"_s, run.pace());
        const SignInPacing::Mark mark = AmtAsker::markOf(asker->where(), u"secret");
        engine.stand->beforeAnswer = [&engine, &asker, signedOne, before] {
            if (std::ranges::count_if(engine.stand->asked, signedOne) == before + 2) {
                engine.password = "changed";
                asker.reset();
            }
        };
        bool told = false;
        asker->ask(chassis(), [&told](const base::Result<amt::Soap>& /*said*/) { told = true; });
        QTRY_VERIFY_WITH_TIMEOUT(engine.rejections == 1 && !run.pacing->onlyOut(mark), 5000);
        engine.stand->beforeAnswer = nullptr;
        QVERIFY(asker == nullptr);
        QVERIFY(!told);
        QCOMPARE(engine.stalesSent, 1);
        QCOMPARE(run.pacing->times(mark), 0);
        QCOMPARE(run.pacing->silent(mark), 0);
        QCOMPARE(run.pacing->waitLeftMs(mark), run.pace().refusingWaitMs);
        QVERIFY(run.signIns->refusing(mark));
    }

    // T15: a nonce said to have run out is answered once more; said so again (another client churning the engine's
    // nonces), it is no verdict either: a sign-in that came to nothing, held back. Whether the asker is there, or went
    // while its second sign-in was out.
    void aSecondStaleReplyIsNoVerdict()
    {
        for (const bool gone : {false, true}) {
            AmtByHand engine;
            engine.cutIn = 2;
            const Run run;
            auto asker = std::make_unique<AmtAsker>(whereOf(engine), u"secret"_s, run.pace());
            const SignInPacing::Mark mark = AmtAsker::markOf(asker->where(), u"secret");
            if (gone) {
                // (Let go of as its second sign-in reaches the engine, before that is answered.)
                const auto signedOne = [](const Asked& one) { return one.headers.contains("authorization"); };
                engine.stand->beforeAnswer = [&engine, &asker, signedOne] {
                    if (std::ranges::count_if(engine.stand->asked, signedOne) == 2) {
                        asker.reset();
                    }
                };
                bool told = false;
                asker->ask(chassis(), [&told](const base::Result<amt::Soap>& /*said*/) { told = true; });
                QTRY_VERIFY_WITH_TIMEOUT(engine.stalesSent == 2 && !run.pacing->onlyOut(mark), 5000);
                QVERIFY(asker == nullptr);
                QVERIFY(!told);
                engine.stand->beforeAnswer = nullptr;
            } else {
                const base::Result<amt::Soap> came = askOf(*asker, chassis());
                QCOMPARE(codeOf(came), std::string("no_sign_in"));
                QCOMPARE(engine.stalesSent, 2);
            }
            QCOMPARE(engine.signIns, 2);
            QCOMPARE(run.pacing->times(mark), 0);
            QCOMPARE(run.pacing->silent(mark), 1);
        }
    }

    // A count is never used twice for one nonce, whatever the engine holds it to (strictNc): under one nonce, and under
    // nonces that run out after each use (each of the last eight nonces is counted on its own; one handed out again
    // after eight others would start at 1 again, which a strict engine refuses once: engines hand out fresh ones). R10:
    // one of them handed out again, the first after three others, is counted on from its own last count.
    void aCountIsNeverUsedTwice()
    {
        AmtByHand engine;
        engine.strictNc = true;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        for (int question = 0; question < 6; ++question) {
            QVERIFY(askOf(asker, chassis()).ok());
        }
        QCOMPARE(engine.replays, 0);
        QCOMPARE(engine.rejections, 0);
        QCOMPARE(engine.signIns, 7);
        const auto lastSigned = [&engine] {
            return fieldsOf(engine.stand->asked.constLast().headers.value("authorization"));
        };
        const QByteArray first = lastSigned().value("nonce");
        QVERIFY(!first.isEmpty());
        engine.nonceUses = 1;
        for (int question = 0; question < 10; ++question) {
            if (question == 3) {
                engine.handsOutAgain = first;
            }
            QVERIFY(askOf(asker, chassis()).ok());
            if (question == 3) {
                // (Its last count was 8: the question that was told it ran out.)
                QCOMPARE(lastSigned().value("nonce"), first);
                QCOMPARE(lastSigned().value("nc"), "00000009"_ba);
            }
        }
        QVERIFY(engine.stalesSent >= 10);
        QCOMPARE(engine.replays, 0);
        QCOMPARE(engine.rejections, 0);
    }

    // A no without a challenge (bareNoes) is no verdict: held back as a sign-in that came to nothing.
    void aNoWithoutAChallengeIsNoVerdict()
    {
        AmtByHand engine;
        engine.bareNoes = 1;
        const Run run;
        AmtAsker asker(whereOf(engine), u"wrong"_s, run.pace());
        const base::Result<amt::Soap> came = askOf(asker, chassis());
        QCOMPARE(codeOf(came), std::string("no_sign_in"));
        QVERIFY(QString::fromStdString(came.error().message).contains(u"without saying how"_s));
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"wrong");
        QCOMPARE(run.pacing->times(mark), 0);
        QCOMPARE(run.pacing->silent(mark), 1);
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("no_sign_in"));
        QCOMPARE(engine.signIns, 1);
    }

    // It takes the password and refuses the question after it (refusesAfterSignIn): signed in once more, counted, and
    // then held back, with no verdict on the password.
    void aQuestionRefusedAfterTheSignInIsHeldBack()
    {
        AmtByHand engine;
        engine.refusesAfterSignIn = true;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        const base::Result<amt::Soap> came = askOf(asker, chassis());
        QCOMPARE(codeOf(came), std::string("no_sign_in"));
        QVERIFY(QString::fromStdString(came.error().message).contains(u"refuses the request after it"_s));
        QCOMPARE(engine.refusedAfterSignIn, 2);
        QCOMPARE(engine.signIns, 4);
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
        QCOMPARE(run.pacing->times(mark), 0);
        QVERIFY(run.pacing->waitLeftMs(mark) > 0);
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("no_sign_in"));
        QCOMPARE(engine.signIns, 4);
    }

    // An engine that refuses this PC after failed sign-ins (blockAfter) refuses a password it took before: that is said
    // as the engine refusing, and waited for its time; refused after it, tried once more a while later; only a
    // refusal then is a verdict. Typing the password lets it go at once (and the engine, quiet meanwhile, takes it).
    void theEngineRefusingThisPcIsNoVerdict()
    {
        AmtByHand engine;
        Run run;
        const AmtAsker::Pace pace = run.pace();
        {
            AmtAsker first(whereOf(engine), u"secret"_s, pace);
            QVERIFY(askOf(first, chassis()).ok());
        }
        engine.blockAfter = 1;
        engine.blockQuietMs = 600'000;
        AmtAsker another(whereOf(engine), u"wrong"_s, pace);
        QCOMPARE(codeOf(askOf(another, chassis())), std::string("auth_failed"));
        AmtAsker asker(whereOf(engine), u"secret"_s, pace);
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
        base::Result<amt::Soap> came = askOf(asker, chassis());
        QCOMPARE(codeOf(came), std::string("no_sign_in"));
        QCOMPARE(came.error().message, AmtAsker::engineRefusing(false, pace).message);
        QVERIFY(QString::fromStdString(came.error().message).contains(u"tries again in 16 minutes"_s));
        QCOMPARE(engine.blockedRefusals, 2); // (once more, a password it took before)
        QCOMPARE(run.pacing->times(mark), 0);
        QCOMPARE(run.pacing->waitLeftMs(mark), pace.refusingWaitMs);
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("no_sign_in"));
        QCOMPARE(engine.blockedRefusals, 2);
        // Its time over, and refused still: the last try, a while later.
        run.clockMs += pace.refusingWaitMs;
        came = askOf(asker, chassis());
        QCOMPARE(came.error().message, AmtAsker::engineRefusing(true, pace).message);
        QCOMPARE(engine.blockedRefusals, 3);
        QCOMPARE(run.pacing->waitLeftMs(mark), pace.lastTryMs);
        run.clockMs += pace.lastTryMs;
        came = askOf(asker, chassis());
        QCOMPARE(came.error().message, AmtAsker::passwordRefused().message);
        QCOMPARE(engine.blockedRefusals, 4);
        QCOMPARE(run.pacing->times(mark), 1);
        // The password typed (on the card): tried at once, and taken by an engine that was left alone long enough.
        engine.blockQuietMs = 0;
        AmtAsker::tryAfresh(asker.where(), u"secret"_s, pace);
        QVERIFY(askOf(asker, chassis()).ok());
        QVERIFY(run.signIns->takenBefore(mark));
    }

    // A challenge in another realm than the engine gave before is noted: which PC answers is to be asked strictly.
    void aRealmChangeIsNoted()
    {
        AmtByHand engine;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        QVERIFY(askOf(asker, chassis()).ok());
        QVERIFY(!asker.realmChanged());
        engine.realm = "Digest:B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0";
        QVERIFY(askOf(asker, chassis()).ok());
        QVERIFY(asker.realmChanged());
        QCOMPARE(asker.signedInRealm(), engine.realm);
        asker.looked();
        QVERIFY(!asker.realmChanged());
    }

    // What is not an engine's SOAP, or no answer at all, at the sign-in (signed in nowhere: held back, no verdict) and
    // at a question (said, the sign-in kept): every Odd of the stand-in, a stall, a slow answer, a cut line.
    void whatIsNoAnswerIsRefused_data()
    {
        QTest::addColumn<bool>("atSignIn");
        QTest::addColumn<int>("odd");     // -1: none
        QTest::addColumn<bool>("stalls"); // ...and the line's own troubles
        QTest::addColumn<bool>("hangsUp");
        QTest::addColumn<int>("slowMs");
        QTest::addColumn<QString>("code"); // "answered", "fault", "not allowed", or an error's code
        const QList<std::pair<const char*, Odd>> odd{{"Html", Odd::Html},         {"Json", Odd::Json},
                                                     {"Nonsense", Odd::Nonsense}, {"Doctype", Odd::Doctype},
                                                     {"Utf16", Odd::Utf16},       {"Latin1", Odd::Latin1},
                                                     {"Huge", Odd::Huge},         {"NoBody", Odd::NoBody},
                                                     {"Fault", Odd::Fault},       {"FaultOther", Odd::FaultOther},
                                                     {"Trickle", Odd::Trickle},   {"Dropped", Odd::Dropped}};
        for (const auto& [name, which] : odd) {
            const bool letIn = which == Odd::Fault;
            QTest::addRow("sign-in, %s", name)
                << true << int(which) << false << false << 0 << (letIn ? u"answered"_s : u"no_sign_in"_s);
            const QString atAQuestion = which == Odd::Fault                           ? u"not allowed"_s
                                        : which == Odd::FaultOther                    ? u"fault"_s
                                        : which == Odd::Trickle                       ? u"timeout"_s
                                        : which == Odd::Huge || which == Odd::Dropped ? u"dropped"_s
                                                                                      : u"bad_response"_s;
            QTest::addRow("question, %s", name) << false << int(which) << false << false << 0 << atAQuestion;
        }
        QTest::newRow("sign-in, stalled") << true << -1 << true << false << 0 << u"no_sign_in"_s;
        QTest::newRow("question, stalled") << false << -1 << true << false << 0 << u"timeout"_s;
        QTest::newRow("sign-in, slow") << true << -1 << false << false << 600 << u"answered"_s;
        QTest::newRow("question, slow") << false << -1 << false << false << 600 << u"answered"_s;
        QTest::newRow("sign-in, cut") << true << -1 << false << true << 0 << u"no_sign_in"_s;
        QTest::newRow("question, cut") << false << -1 << false << true << 0 << u"dropped"_s;
    }
    void whatIsNoAnswerIsRefused()
    {
        QFETCH(bool, atSignIn);
        QFETCH(int, odd);
        QFETCH(bool, stalls);
        QFETCH(bool, hangsUp);
        QFETCH(int, slowMs);
        QFETCH(QString, code);
        AmtByHand engine;
        AmtByHand::Trouble trouble;
        if (odd >= 0) {
            trouble.odd = static_cast<Odd>(odd);
        }
        trouble.stalls = stalls;
        trouble.hangsUp = hangsUp;
        trouble.slowMs = slowMs;
        engine.troubles.insert(atSignIn ? "Get AMT_GeneralSettings"_ba : "Get CIM_Chassis"_ba, trouble);
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        const base::Result<amt::Soap> came = askOf(asker, chassis());
        engine.letGo();
        const QString said = came.ok() && came.value().notAllowed() ? u"not allowed"_s
                             : came.ok() && came.value().isFault    ? u"fault"_s
                                                                    : QString::fromStdString(codeOf(came));
        QCOMPARE(said, code);
        const SignInPacing::Mark mark = AmtAsker::markOf(asker.where(), u"secret");
        // Never a verdict on the password.
        QCOMPARE(run.pacing->times(mark), 0);
        if (atSignIn && code != u"answered"_s) {
            QVERIFY(asker.signedInRealm().isEmpty());
            QCOMPARE(run.pacing->silent(mark), 1);
            const int signIns = engine.signIns;
            QCOMPARE(codeOf(askOf(asker, chassis())), std::string("no_sign_in"));
            QCOMPARE(engine.signIns, signIns);
        } else {
            QCOMPARE(asker.signedInRealm(), engine.realm);
            QVERIFY(!run.pacing->standing(mark).has_value());
        }
        if (!atSignIn && odd == int(Odd::Dropped)) {
            // (A line that fell while idle: asked once more.)
            QCOMPARE(engine.requests.count(std::pair<QByteArray, QByteArray>("Get", "CIM_Chassis")), 2);
        }
    }

    // Another certificate than the one the engine is known by: nothing is asked, the password least of all.
    void anotherCertificateGetsNothing()
    {
        AmtByHand engine(tlsOf("second"));
        QVERIFY(engine.isListening());
        const Run run;
        AmtAsker::Where where{QUrl(engine.address()), u"admin"_s, true, fingerprintOf("first"), QHostAddress()};
        AmtAsker asker(where, u"secret"_s, run.pace());
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("cert_mismatch"));
        QCOMPARE(engine.unsignedAsked, 0);
        QCOMPARE(engine.signIns, 0);
        QVERIFY(!run.pacing->standing(AmtAsker::markOf(where, u"secret")).has_value());
    }

    // --- One address (H1 of the design) -------------------------------------------------------------------------

    // An asker held to one address (Where::at) goes there alone, under the card's name: "localhost" here, which both of
    // this PC's loopback addresses answer to. Another engine at the other address, under that name and with the very
    // certificate the card is known by, gets no question, no password and no session start; the redirection port's
    // line, held to the same address, goes there alone too. Each way round: what decides is the address alone.
    void anAskerHeldToOneAddressGoesThereAlone_data()
    {
        QTest::addColumn<bool>("toV6");
        QTest::newRow("to 127.0.0.1, ::1 beside it") << false;
        QTest::newRow("to ::1, 127.0.0.1 beside it") << true;
    }
    void anAskerHeldToOneAddressGoesThereAlone()
    {
        QFETCH(bool, toV6);
        AmtByHand onV4(tlsOf("first"));
        QVERIFY(onV4.isListening());
        AmtByHand onV6(tlsOf("first"), {}, AmtByHand::Where{QHostAddress(QHostAddress::LocalHostIPv6), onV4.port()});
        QVERIFY2(onV6.isListening(), "another engine at ::1, at the first's ports");
        AmtByHand& goneTo = toV6 ? onV6 : onV4;
        AmtByHand& beside = toV6 ? onV4 : onV6;
        const QHostAddress at(toV6 ? QHostAddress::LocalHostIPv6 : QHostAddress::LocalHost);
        const Run run;
        AmtAsker::Where where = whereOf(onV4);
        where.address.setHost(u"localhost"_s);
        where.at = at;
        AmtAsker asker(where, u"secret"_s, run.pace());
        for (int question = 0; question < 3; ++question) {
            const base::Result<amt::Soap> came = askOf(asker, chassis());
            QVERIFY2(came.ok(), came ? "" : came.error().message.c_str());
        }
        QVERIFY(goneTo.signIns > 0);
        QVERIFY(goneTo.stand->asked.size() >= 4); // (the unsigned question, and three signed)
        const QByteArray host = QByteArray("localhost:") + QByteArray::number(onV4.port());
        for (const auto& asked : goneTo.stand->asked) {
            QVERIFY(asked.at == at);
            QCOMPARE(asked.headers.value("host"), host);
        }
        QCOMPARE(beside.unsignedAsked, 0);
        QCOMPARE(beside.signIns, 0);
        QVERIFY(beside.stand->asked.isEmpty());

        // The redirection port's line, to the same address under the same name, pinned as the card is.
        core::DeviceLine::Where redirection;
        redirection.address = QUrl(u"https://localhost:%1"_s.arg(onV4.port() + 2));
        redirection.knownByCertificate = true;
        redirection.certificate = fingerprintOf("first");
        redirection.at = at;
        core::DeviceLine line(redirection, {});
        line.receiveRaw();
        const QSignalSpy in(&line, &core::DeviceLine::letIn);
        line.open();
        QTRY_COMPARE(in.size(), 1);
        QVERIFY(line.sayBytes(amt_names::startKvm()));
        QTRY_COMPARE(goneTo.redirections, 1);
        // (Its one line went there, and was taken: none went beside it before.)
        QCOMPARE(beside.redirections, 0);
    }

    // An address an asker cannot be held to (one with a zone): every question is refused as that, and nothing goes,
    // to the name either; nothing is noted against the password.
    void anAddressAnAskerCannotBeHeldToGetsNothingSent()
    {
        AmtByHand engine(tlsOf("first"));
        QVERIFY(engine.isListening());
        const Run run;
        AmtAsker::Where where = whereOf(engine);
        where.at = QHostAddress(QHostAddress::LocalHostIPv6);
        where.at.setScopeId(u"1"_s); // (a loopback one: nothing would go off this PC even where it went)
        AmtAsker asker(where, u"secret"_s, run.pace());
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string(core::DeviceAsker::heldToNoneCode));
        QCOMPARE(codeOf(askOf(asker, general())), std::string(core::DeviceAsker::heldToNoneCode));
        QVERIFY(heardOursAfter(engine));
        QCOMPARE(engine.stand->asked.size(), 1); // (the test's own)
        QVERIFY(!run.pacing->standing(AmtAsker::markOf(where, u"secret")).has_value());
    }

    // No password saved, or a user name no header can carry: nothing goes.
    void nothingGoesWithoutAPasswordOrAUserName()
    {
        AmtByHand engine;
        const Run run;
        AmtAsker none(whereOf(engine), QString(), run.pace());
        QCOMPARE(codeOf(askOf(none, chassis())), std::string("no_password"));
        AmtAsker odd(whereOf(engine, u"ad min"_s), u"secret"_s, run.pace());
        QCOMPARE(codeOf(askOf(odd, chassis())), std::string("invalid"));
        QVERIFY(engine.stand->asked.isEmpty());
    }

    // An asker let go of while its sign-in is out: the line keeps until its answer, and what it came to is noted.
    void anAskerLetGoOfMidSignInLeavesItsMark()
    {
        AmtByHand engine;
        engine.troubles.insert("Get AMT_GeneralSettings"_ba, AmtByHand::Trouble{std::nullopt, true, false, 0});
        const Run run;
        auto* asker = new AmtAsker(whereOf(engine), u"secret"_s, run.pace()); // NOLINT(cppcoreguidelines-owning-memory)
        const SignInPacing::Mark mark = AmtAsker::markOf(asker->where(), u"secret");
        bool told = false;
        asker->ask(chassis(), [&told](const base::Result<amt::Soap>&) { told = true; });
        QTRY_COMPARE_WITH_TIMEOUT(engine.signIns, 1, 5000);
        QVERIFY(run.pacing->onlyOut(mark));
        delete asker; // NOLINT(cppcoreguidelines-owning-memory)
        // Another asker meanwhile waits for it, and is told what it came to.
        AmtAsker another(whereOf(engine), u"secret"_s, run.pace());
        const base::Result<amt::Soap> came = askOf(another, chassis());
        QCOMPARE(codeOf(came), std::string("no_sign_in"));
        QVERIFY(!told);
        QVERIFY(!run.pacing->onlyOut(mark));
        QCOMPARE(run.pacing->silent(mark), 1);
        QCOMPARE(engine.signIns, 1);
        engine.letGo();
    }

    // L2: an asker let go of while its command is out does not abort it (the design's section 4): its line keeps until
    // the engine's answer, which comes whole to it, and nobody is told.
    void anAskerLetGoOfWithACommandOutLeavesItGoing()
    {
        AmtByHand engine;
        const Run run;
        auto* asker = new AmtAsker(whereOf(engine), u"secret"_s, run.pace()); // NOLINT(cppcoreguidelines-owning-memory)
        QCOMPARE(codeOf(askOf(*asker, chassis())), std::string("answered"));
        engine.troubles.insert("RequestPowerStateChange", AmtByHand::Trouble{std::nullopt, true, false, 0});
        int heard = 0;
        engine.stand->afterAnswer = [&heard] { ++heard; };
        bool told = false;
        asker->command(amt::powerChangeOf(10), asker->answeredUnder(),
                       [&told](const base::Result<amt::Soap>& /*said*/) { told = true; });
        QTRY_COMPARE_WITH_TIMEOUT(commandsIn(engine), qsizetype{1}, 5000);
        QCOMPARE(heard, 0);
        delete asker;      // NOLINT(cppcoreguidelines-owning-memory)
        QTest::qWait(300); // (room for a line that went with its asker to be seen gone by the engine)
        engine.letGo();
        QTRY_COMPARE_WITH_TIMEOUT(heard, 1, 5000);
        QVERIFY(!told);
        QCOMPARE(engine.powerChanges.size(), 1);
        engine.stand->afterAnswer = nullptr;
    }

    // L3: an engine's card taken off the wall while a sign-in to it is out: what that sign-in stands on is kept, as the
    // pacing keeps its mark, for its answer to settle; the rest of what was kept of the engine is forgotten.
    void forgettingAPlaceKeepsWhatASignInOutStandsOn()
    {
        const Run run;
        const AmtAsker::Pace pace = run.pace();
        const AmtAsker::Where where{QUrl(u"https://127.0.0.1:16993"_s), u"admin"_s, false, {}, QHostAddress()};
        const SignInPacing::Mark out = AmtAsker::markOf(where, u"secret");
        const SignInPacing::Mark idle = AmtAsker::markOf(where, u"other");
        run.signIns->taken(out);
        run.signIns->taken(idle);
        static_cast<void>(run.pacing->sent(out, SignInPacing::Steps{60'000, 10'000, 30'000}));
        AmtAsker::forgetPlace(where.address, pace);
        QVERIFY(run.pacing->onlyOut(out));
        QVERIFY(run.signIns->takenBefore(out));
        QVERIFY(!run.signIns->takenBefore(idle));
        QCOMPARE(run.signIns->kept(), qsizetype{1});
    }

    // --- Both ports (M2 of the design) ---------------------------------------------------------------------------

    // A refusal on the engine's redirection port waits these questions too: one mark for both ports. Where the engine
    // took the password before, it is the engine refusing; else a verdict. Nothing is asked meanwhile, by an asker made
    // anew or by one signed in before it (T16: neither a command nor a question).
    void aRefusalOnTheOtherPortWaitsTheseQuestionsToo()
    {
        AmtByHand engine;
        const Run run;
        const AmtAsker::Pace pace = run.pace();
        AmtAsker taken(whereOf(engine), u"secret"_s, pace);
        QVERIFY(askOf(taken, chassis()).ok());
        AmtAsker alsoTaken(whereOf(engine), u"secret"_s, pace);
        QVERIFY(askOf(alsoTaken, chassis()).ok());
        const QByteArray under = taken.answeredUnder();
        QVERIFY(AmtAsker::refusedOnTheOtherPort(whereOf(engine), u"secret", pace));
        // (A question from an asker that sent no command since, which would have let go of its sign-in first: R13.)
        const base::Result<amt::Soap> first = askOf(alsoTaken, chassis());
        QCOMPARE(codeOf(first), std::string("no_sign_in"));
        QCOMPARE(first.error().message, AmtAsker::engineRefusing(false, pace).message);
        QCOMPARE(codeOf(commandOf(taken, under)), std::string(AmtAsker::notBoundCode));
        const base::Result<amt::Soap> again = askOf(taken, chassis());
        QCOMPARE(codeOf(again), std::string("no_sign_in"));
        QCOMPARE(again.error().message, AmtAsker::engineRefusing(false, pace).message);
        QCOMPARE(engine.signIns, 4);
        QCOMPARE(commandsIn(engine), 0);
        AmtAsker asker(whereOf(engine), u"secret"_s, pace);
        const base::Result<amt::Soap> came = askOf(asker, chassis());
        QCOMPARE(came.error().message, AmtAsker::engineRefusing(false, pace).message);
        QCOMPARE(engine.unsignedAsked, 2);
        QCOMPARE(engine.signIns, 4);
        // Never taken: a verdict.
        QVERIFY(!AmtAsker::refusedOnTheOtherPort(whereOf(engine, u"operator"_s), u"other", pace));
        AmtAsker refused(whereOf(engine, u"operator"_s), u"other"_s, pace);
        QCOMPARE(codeOf(askOf(refused, chassis())), std::string("auth_failed"));
        QCOMPARE(engine.unsignedAsked, 2);
        QCOMPARE(engine.signIns, 4);
    }

    // R8 (T16): the engine found refusing this PC, on its other port, while a question of an asker signed in before is
    // out: what comes of that question next goes no further, with nothing signed. A nonce that ran out (the question is
    // not signed again); a new line asked without the password (the question is not signed on it); a line that fell
    // under the question, over TLS (it is not asked once more).
    void aRefusalFoundWhileAQuestionIsOutStopsWhatIsSignedAfterIt_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("a nonce that ran out") << 0;
        QTest::newRow("a new line asked without the password") << 1;
        QTest::newRow("a line that fell under it, over TLS") << 2;
    }
    void aRefusalFoundWhileAQuestionIsOutStopsWhatIsSignedAfterIt()
    {
        QFETCH(int, how);
        AmtByHand engine(how == 2 ? std::optional<Tls>(tlsOf("first")) : std::nullopt);
        QVERIFY(engine.isListening());
        const Run run;
        const AmtAsker::Pace pace = run.pace();
        AmtAsker asker(whereOf(engine), u"secret"_s, pace);
        QVERIFY(askOf(asker, chassis()).ok());
        if (how == 0) {
            engine.staleOnce = true;
        } else if (how == 1) {
            engine.stand->endLines();
            QTest::qWait(300);
        } else {
            engine.troubles.insert("Get CIM_Chassis"_ba, AmtByHand::Trouble{Odd::Dropped, false, false, 0});
        }
        const int signIns = engine.signIns;
        const int unsignedAsked = engine.unsignedAsked;
        bool refusing = false;
        // (Found as the signed question reaches it; on the new line, as the question asked without the password does.)
        engine.stand->beforeAnswer = [&engine, &refusing, &pace, how] {
            if (!refusing && engine.stand->asked.constLast().headers.contains("authorization") == (how != 1)) {
                refusing = AmtAsker::refusedOnTheOtherPort(whereOf(engine), u"secret", pace);
            }
        };
        const base::Result<amt::Soap> came = askOf(asker, chassis());
        engine.stand->beforeAnswer = nullptr;
        QVERIFY(refusing);
        QCOMPARE(codeOf(came), std::string("no_sign_in"));
        QCOMPARE(came.error().message, AmtAsker::engineRefusing(false, pace).message);
        QCOMPARE(engine.signIns, signIns + (how == 1 ? 0 : 1));
        QCOMPARE(engine.unsignedAsked, unsignedAsked + (how == 1 ? 1 : 0));
        QCOMPARE(engine.stalesSent, how == 0 ? 1 : 0);
        QVERIFY(asker.signedInRealm().isEmpty());
    }

    // Typing the password lifts both ports' waits: by the asker's own word, and by the boxes' (OneSignIn::tryAfresh).
    void typingThePasswordLiftsBothPortsWaits()
    {
        AmtByHand engine;
        const Run run;
        core::DriverPaces paces;
        paces.amt = run.pace();
        QVERIFY(!AmtAsker::refusedOnTheOtherPort(whereOf(engine), u"secret", paces.amt));
        AmtAsker asker(whereOf(engine), u"secret"_s, paces.amt);
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("auth_failed"));
        QCOMPARE(engine.unsignedAsked, 0);
        const AmtAsker::Where where = whereOf(engine);
        core::OneSignIn::Where typedFor;
        typedFor.address = where.address;
        typedFor.user = where.user;
        core::OneSignIn::tryAfresh(u"amt"_s, typedFor, u"secret"_s, paces);
        QVERIFY(askOf(asker, chassis()).ok());
        QVERIFY(!AmtAsker::heldNow(where, u"secret", paces.amt).has_value());
    }

    // The pacing's file keeps its version (0.2.1 reads that one and no other: what reads it here is 0.2.1's own, since
    // pacing_file.cpp and sign_in_pacing.cpp are as 0.2.1 had them), and an engine's waits are in it as every family's:
    // a restart keeps the engine refusing this PC waited for, and what the engines took is not in it (memory only).
    void thePacingFileKeepsItsVersionAndAnEnginesWaits()
    {
        QCOMPARE(core::PacingFile::version, 1);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        core::PacingFile::Pace kept;
        kept.writtenAfterMs = 20;
        kept.wallMs = [&wallMs] { return wallMs; };
        const AmtAsker::Where where{QUrl(u"https://127.0.0.1:16993"_s), u"admin"_s, false, {}, QHostAddress()};
        const SignInPacing::Mark mark = AmtAsker::markOf(where, u"secret");
        {
            const Run run;
            core::PacingFile written(*run.pacing, file, secrets, kept);
            written.read();
            run.signIns->taken(mark);
            QVERIFY(AmtAsker::refusedOnTheOtherPort(where, u"secret", run.pace()));
            QVERIFY(written.waitForWritten(5000));
        }
        QFile read(file);
        QVERIFY(read.open(QIODevice::ReadOnly));
        const QJsonObject outside = QJsonDocument::fromJson(read.readAll()).object();
        QCOMPARE(outside.value("version"_L1).toInt(), 1);
        const Run again;
        core::PacingFile second(*again.pacing, file, secrets, kept);
        second.read();
        QVERIFY(second.putAside().isEmpty());
        QCOMPARE(again.pacing->times(mark), 0);
        QVERIFY(again.pacing->waitLeftMs(mark) > 0);
        QCOMPARE(again.signIns->kept(), 0);
        const std::optional<base::Error> held = AmtAsker::heldNow(where, u"secret", again.pace());
        QVERIFY(held.has_value());
        QCOMPARE(held.value_or(base::Error{}).code, std::string("no_sign_in"));
    }

    // --- A command (the design's step 3) ------------------------------------------------------------------------

    // A command goes only under the nonce it is bound to (that of an answer of the engine's), and once: bound to
    // another or to none, nothing goes; refused with a challenge, it was not done, and nothing signs in for it; refused
    // without one, said as that.
    void aCommandGoesOnlyUnderTheNonceItIsBoundTo()
    {
        AmtByHand engine;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        const QByteArray under = asker.answeredUnder();
        QVERIFY(!under.isEmpty());
        const int signedBefore = engine.signIns;
        for (const QByteArray& other : {"0123456789abcdef0123456789abcdef"_ba, QByteArray()}) {
            QCOMPARE(codeOf(commandOf(asker, other)), std::string(AmtAsker::notBoundCode));
        }
        QCOMPARE(engine.signIns, signedBefore);
        QCOMPARE(commandsIn(engine), 0);
        // Bound to the nonce of the answer: it goes, once, naming the PC's own system.
        QCOMPARE(codeOf(commandOf(asker, under)), std::string("answered"));
        QCOMPARE(engine.powerChanges.size(), 1);
        QCOMPARE(engine.powerChanges.at(0).asked, 10);
        QCOMPARE(engine.powerChanges.at(0).managed, "ManagedSystem"_ba);
        QCOMPARE(asker.answeredUnder(), under);
        // Its nonce ran out: refused, not done, and nothing after it (no sign-in, no second sending).
        engine.staleOnce = true;
        const int signedThen = engine.signIns;
        const int unsignedThen = engine.unsignedAsked;
        QCOMPARE(codeOf(commandOf(asker, under)), std::string(AmtAsker::refusedBoundCode));
        QCOMPARE(engine.powerChanges.size(), 1);
        // A question goes under the nonce the no handed out; a command bound to the old one does not. (Only that
        // question was signed since the no, and nothing asked without the password: nothing signed in for the command.)
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        QCOMPARE(engine.signIns, signedThen + 2);
        QCOMPARE(engine.unsignedAsked, unsignedThen);
        const QByteArray now = asker.answeredUnder();
        QVERIFY(!now.isEmpty() && now != under);
        QCOMPARE(codeOf(commandOf(asker, under)), std::string(AmtAsker::notBoundCode));
        // Refused without a challenge (the password changed on the engine meanwhile): said, and not signed in for;
        // and that the command went signed, with a Digest answer made with the password (F15 of the outside code
        // review of 0.4.0: what refused it may be no engine).
        engine.password = "changed";
        engine.bareNoes = 1;
        const int signedLast = engine.signIns;
        const int unsignedLast = engine.unsignedAsked;
        const base::Result<amt::Soap> bare = commandOf(asker, now);
        QCOMPARE(codeOf(bare), std::string("action_failed"));
        QCOMPARE(bare.error().message, std::string("It was not done: the machine refused the command without saying "
                                                   "how it is to be signed in to. The command went with a Digest "
                                                   "answer made with the password, not the password itself"));
        // (The password as it was again. The bare no left no challenge behind it (T2): the engine is asked without the
        // password once, in the realm it was signed in in, and the question goes under the nonce that hands out; only
        // it was signed since (R14). Nothing signed in for the command.)
        engine.password = "secret";
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        QCOMPARE(engine.unsignedAsked, unsignedLast + 1);
        QCOMPARE(engine.signIns, signedLast + 2);
        QCOMPARE(engine.powerChanges.size(), 1);
        QCOMPARE(commandsIn(engine), 1);
    }

    // 1-N3's variant (030e-1-N3): a command refused by what says it is no engine went
    // with a Digest answer made with the password, signed for the engine that was there. What is said after it, at the
    // next question that meets what is no engine, says so (not that nothing of the password went to it); nothing more
    // goes signed. Once an engine answers there again, it is as before: a new line where nothing signed went says so.
    void aCommandRefusedByWhatIsNoEngineIsSaidToHaveGoneSigned()
    {
        AmtByHand engine;
        const QByteArray realm = engine.realm;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        const QByteArray under = asker.answeredUnder();
        engine.saysWhatItIs = false;
        engine.realm = "Router";
        QCOMPARE(codeOf(commandOf(asker, under)), std::string(AmtAsker::refusedBoundCode));
        QCOMPARE(engine.powerChanges.size(), 0);
        const int signIns = engine.signIns;
        const base::Result<amt::Soap> after = askOf(asker, chassis());
        QCOMPARE(codeOf(after), std::string("bad_response"));
        QCOMPARE(after.error().message, aSignedOneWent);
        QCOMPARE(engine.signIns, signIns);
        // The engine back: signed in again; then a new line, on which what answers says it is no engine.
        engine.saysWhatItIs = true;
        engine.realm = realm;
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        engine.stand->endLines();
        QTest::qWait(300);
        engine.saysWhatItIs = false;
        engine.realm = "Router";
        const base::Result<amt::Soap> fresh = askOf(asker, chassis());
        QCOMPARE(codeOf(fresh), std::string("bad_response"));
        QCOMPARE(fresh.error().message, nothingWent);
    }

    // A command whose answer did not come back, or came and cannot be read, may have been done: said so (code
    // "timeout"), and not sent again, whatever happens to its line.
    void aCommandWhoseAnswerIsLostMayHaveBeenDone_data()
    {
        QTest::addColumn<int>("how");
        QTest::addColumn<bool>("unreadable");
        QTest::newRow("the line cut") << 0 << false;
        QTest::newRow("later than it is waited for") << 1 << false;
        QTest::newRow("broken off") << 2 << false;
        QTest::newRow("no SOAP") << 3 << true;
        QTest::newRow("dribbled") << 4 << false;
    }
    void aCommandWhoseAnswerIsLostMayHaveBeenDone()
    {
        QFETCH(int, how);
        QFETCH(bool, unreadable);
        AmtByHand engine;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        AmtByHand::Trouble trouble;
        trouble.hangsUp = how == 0;
        trouble.slowMs = how == 1 ? 3000 : 0;
        trouble.odd = how == 2   ? std::optional<Odd>(Odd::Dropped)
                      : how == 3 ? std::optional<Odd>(Odd::Nonsense)
                      : how == 4 ? std::optional<Odd>(Odd::Trickle)
                                 : std::nullopt;
        engine.troubles.insert("RequestPowerStateChange", trouble);
        const base::Result<amt::Soap> came = commandOf(asker, asker.answeredUnder());
        QCOMPARE(codeOf(came), std::string("timeout"));
        QCOMPARE(came.error().message, (unreadable ? AmtAsker::unreadableAnswer() : AmtAsker::perhapsDone()).message);
        // The asker goes on: a question is answered, and the command was not sent again before it.
        engine.troubles.clear();
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        QCOMPARE(commandsIn(engine), 1);
    }

    // A command whose line is slow to be let in (over TLS, longer than a question waits for that) is never told "not
    // there" on a guess, which would say that nothing was sent while it may be on its way: it waits for its line, and
    // goes once. (Over TLS a new line shows the certificate the engine is known by before a byte goes: T1 holds what is
    // signed to its line over plain HTTP alone.)
    void aCommandOnALineSlowToBeLetInIsNotGivenUpOnAGuess()
    {
        AmtByHand engine(tlsOf("first"));
        const Run run;
        AmtAsker::Pace pace = run.pace();
        pace.connectWithinMs = 1000;
        pace.quietMs = 8000;
        pace.transferMs = 8000;
        AmtAsker asker(whereOf(engine), u"secret"_s, pace);
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        const QByteArray under = asker.answeredUnder();
        // (Its line ended: the command goes on a new one, let in three seconds late.)
        engine.stand->endLines();
        QTest::qWait(300);
        QVERIFY(engine.stand->letTheNextInAfter(3000));
        const base::Result<amt::Soap> came = commandOf(asker, under, 20'000);
        QCOMPARE(codeOf(came), std::string("answered"));
        QCOMPARE(commandsIn(engine), 1);
    }

    // T1: over plain HTTP a command goes only on the line the nonce it is bound to was handed out on, as every signed
    // question. Where that line ended, nothing of it goes on a new one: it is not bound, and whoever sent it asks which
    // PC answers again, on the new line, without the password first; then it goes, once.
    void aCommandGoesOnNoLineMadeAnew()
    {
        AmtByHand engine;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        const QByteArray under = asker.answeredUnder();
        engine.stand->endLines();
        QTest::qWait(300);
        const qsizetype before = engine.stand->asked.size();
        QCOMPARE(codeOf(commandOf(asker, under)), std::string(AmtAsker::notBoundCode));
        QCOMPARE(engine.stand->asked.size(), before);
        const int unsignedBefore = engine.unsignedAsked;
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        QCOMPARE(engine.unsignedAsked, unsignedBefore + 1);
        QCOMPARE(codeOf(commandOf(asker, asker.answeredUnder())), std::string("answered"));
        QCOMPARE(commandsIn(engine), 1);
    }

    // --- The LOWs of the outside review of AMT 0.3.0 -------------------------------------------------------------

    // R7: a command is bound to the nonce of the answer it goes by and to the line and realm that answer came on, not
    // to the nonce's text alone: where what answers on a new line, or in another realm, hands out the same nonce
    // again, nothing goes under the old binding; under one of an answer on that line, it goes.
    void aCommandIsBoundToItsLineAndRealmToo_data()
    {
        QTest::addColumn<bool>("newRealm");
        QTest::newRow("a new line") << false;
        QTest::newRow("a new realm") << true;
    }
    void aCommandIsBoundToItsLineAndRealmToo()
    {
        QFETCH(bool, newRealm);
        AmtByHand engine;
        engine.repeatsItsNonce = true;
        const Run run;
        AmtAsker asker(whereOf(engine), u"secret"_s, run.pace());
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        const QByteArray under = asker.answeredUnder();
        const QByteArray nonceThen =
            fieldsOf(engine.stand->asked.constLast().headers.value("authorization")).value("nonce");
        if (newRealm) {
            // (Its no to the old realm hands out the same nonce in the new one, which is signed in to.)
            engine.realm = "Digest:B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0";
        } else {
            engine.stand->endLines();
            QTest::qWait(300);
        }
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        // (The same nonce, handed out again on the new line or in the new realm.)
        QCOMPARE(fieldsOf(engine.stand->asked.constLast().headers.value("authorization")).value("nonce"), nonceThen);
        QCOMPARE(codeOf(commandOf(asker, under)), std::string(AmtAsker::notBoundCode));
        QCOMPARE(commandsIn(engine), 0);
        QCOMPARE(codeOf(askOf(asker, chassis())), std::string("answered"));
        QCOMPARE(codeOf(commandOf(asker, asker.answeredUnder())), std::string("answered"));
        QCOMPARE(commandsIn(engine), 1);
    }

    // R9: once the wait an engine's refusal of this PC set has run out, a later hold of another kind (a sign-in whose
    // nonce was said twice to have run out, T15) is said as that, not as the engine refusing this PC.
    void aHoldAfterTheRefusalRanOutIsSaidAsItsOwn()
    {
        AmtByHand engine;
        Run run;
        const AmtAsker::Pace pace = run.pace();
        {
            AmtAsker first(whereOf(engine), u"secret"_s, pace);
            QVERIFY(askOf(first, chassis()).ok());
        }
        engine.blockAfter = 1;
        engine.blockQuietMs = 600'000;
        AmtAsker another(whereOf(engine), u"wrong"_s, pace);
        QCOMPARE(codeOf(askOf(another, chassis())), std::string("auth_failed"));
        AmtAsker asker(whereOf(engine), u"secret"_s, pace);
        base::Result<amt::Soap> came = askOf(asker, chassis());
        QCOMPARE(came.error().message, AmtAsker::engineRefusing(false, pace).message);
        // Its wait over, the engine lets this PC in again, and its nonces are said twice to have run out.
        run.clockMs += pace.refusingWaitMs;
        engine.blockAfter = 0;
        engine.blockQuietMs = 0;
        engine.cutIn = 2;
        came = askOf(asker, chassis());
        QCOMPARE(codeOf(came), std::string("no_sign_in"));
        const std::string heldBack = came.error().message;
        QVERIFY(heldBack != AmtAsker::engineRefusing(false, pace).message);
        came = askOf(asker, chassis());
        QCOMPARE(codeOf(came), std::string("no_sign_in"));
        QCOMPARE(came.error().message, heldBack);
        const std::optional<base::Error> held = AmtAsker::heldNow(asker.where(), u"secret", pace);
        QVERIFY(held.has_value());
        QCOMPARE(held.value_or(base::Error{}).message,
                 AmtAsker::notSigningIn("a sign-in to it is under way, or the last one came to nothing").message);
    }

    // T5: what a PC is, read once for its card, from listings read whole: one that is not at its end after every pull
    // is unreadable, and a pull whose line fell begins its listing again, once, never reading on from the next page.
    void anIdentityIsReadFromWholeListings_data()
    {
        QTest::addColumn<bool>("endless");
        QTest::newRow("a listing without its end") << true;
        QTest::newRow("a pull whose line fell") << false;
    }
    void anIdentityIsReadFromWholeListings()
    {
        QFETCH(bool, endless);
        AmtByHand engine;
        engine.emptyPagesAfter = endless ? 20 : 1;
        if (!endless) {
            engine.troubles.insert("Pull CIM_ComputerSystemPackage", AmtByHand::Trouble{std::nullopt, false, true, 0});
            engine.afterEach = [&engine](const QByteArray& answered) {
                if (answered == "Pull CIM_ComputerSystemPackage") {
                    engine.troubles.remove("Pull CIM_ComputerSystemPackage");
                }
            };
        }
        const Run run;
        core::AmtIdentity identity(whereOf(engine), QString(), u"secret"_s, run.pace());
        std::optional<base::Result<core::AmtIdentity::Identity>> came;
        identity.identify([&came](base::Result<core::AmtIdentity::Identity> said) { came.emplace(std::move(said)); });
        QVERIFY(QTest::qWaitFor([&came] { return came.has_value(); }, 30'000));
        engine.afterEach = nullptr;
        const base::Result<core::AmtIdentity::Identity> said = came.value_or(base::Error{"none", "no answer"});
        if (endless) {
            QVERIFY(!said.ok());
            QCOMPARE(said.error().code, std::string("bad_response"));
            return;
        }
        QVERIFY2(said.ok(), said.ok() ? "" : said.error().message.c_str());
        const std::optional<QString> number = said.value().number;
        QCOMPARE(number, core::AmtIdentity::numberOf(QString::fromLatin1(engine.guid)));
        QVERIFY(number.has_value());
    }
};

QTEST_MAIN(TestAmtAsker)
#include "test_amt_asker.moc"
