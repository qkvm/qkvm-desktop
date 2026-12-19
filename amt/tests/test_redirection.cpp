#include "engine_says.h"

#include <QTest>
#include <qkvm/amt/redirection.h>

#include <string>

// Intel AMT's redirection handshake, step by step as an engine says it (engine_says.h): what goes out at each step,
// byte for byte; the KVM begun with RFB's first bytes left over; and every way an engine, or something else on its
// port, can refuse or go wrong, each with the web's words, and none of them with anything of the password sent.
using namespace qkvm::amt;
using namespace qkvm::amt::tests;

namespace {

const std::string user = "admin";

Bytes the(std::initializer_list<std::uint8_t> bytes)
{
    return Bytes(bytes);
}

// (A row's bytes, as Qt Test keeps them.)
QByteArray row(const Bytes& bytes)
{
    return {reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())};
}

Bytes fetched(const QByteArray& bytes)
{
    return {bytes.begin(), bytes.end()};
}

// Fed up to the challenge and answered, the verdict and on still to come.
Redirection challenged(const Engine& engine = {})
{
    Redirection handshake(user, std::string(realmOfIt));
    (void)handshake.takeOutgoing();
    handshake.feed(says(engine).beforeAnswer);
    (void)handshake.takeOutgoing();
    return handshake;
}

} // namespace

class TestRedirection : public QObject {
    Q_OBJECT

private slots:
    // Each step's bytes out, as an engine reads them; the challenge answered with what the caller made; RFB's first
    // bytes left over once the KVM began, after the marks that the session is recorded.
    void aWholeHandshake()
    {
        Redirection handshake(user, std::string(realmOfIt));
        QCOMPARE(handshake.takeOutgoing(), the({0x10, 0x01, 0x00, 0x00, 'K', 'V', 'M', 'R'}));
        QVERIFY(handshake.awaitsEngine());

        // (An answer is read whole once all of it is in, as one: the start answer with what the maker of the PC adds to
        // it, and below the KVM's beginning, its byte and the seven after it. A part alone is no answer, which would be
        // given its own time: 030d-1-F5.)
        const Bytes start = startedWith(0, {9, 8, 7});
        handshake.feed(Bytes(start.begin(), start.end() - 2));
        QCOMPARE(handshake.answersRead(), 0);
        QVERIFY(handshake.takeOutgoing().empty());
        handshake.feed(Bytes(start.end() - 2, start.end()));
        QCOMPARE(handshake.answersRead(), 1);
        QCOMPARE(handshake.takeOutgoing(), the({0x13, 0, 0, 0, 0, 0, 0, 0, 0}));
        handshake.feed(offering({1, 3, 4}));
        Bytes asked = {0x13, 0, 0, 0, 4, 32, 0, 0, 0, 5, 'a', 'd', 'm', 'i', 'n', 0, 0, 19};
        for (const char c : std::string("/RedirectionService")) {
            asked.push_back(static_cast<std::uint8_t>(c));
        }
        asked.insert(asked.end(), {0, 0, 0, 0});
        QCOMPARE(handshake.takeOutgoing(), asked);

        handshake.feed(challenging(realmOfIt, nonceOfIt, "auth"));
        QVERIFY(handshake.challenge() != nullptr);
        QCOMPARE(handshake.challenge()->realm, std::string(realmOfIt));
        QCOMPARE(handshake.challenge()->nonce, std::string(nonceOfIt));
        QVERIFY(!handshake.awaitsEngine());
        QVERIFY(handshake.takeOutgoing().empty());
        QVERIFY(!handshake.passwordWent());

        handshake.answer("c0ffee", "0123456789abcdef0123456789abcdef");
        QVERIFY(handshake.passwordWent());
        QVERIFY(handshake.challenge() == nullptr);
        QCOMPARE(handshake.takeOutgoing(),
                 signInMessage(digest, {"admin", realmOfIt, nonceOfIt, "/RedirectionService", "c0ffee", "00000002",
                                        "0123456789abcdef0123456789abcdef", "auth"}));
        QVERIFY(!handshake.taken());

        handshake.feed(signInAnswer(accepted, digest, {}));
        QVERIFY(handshake.taken());
        QCOMPARE(handshake.takeOutgoing(), the({0x40, 0, 0, 0, 0, 0, 0, 0}));
        QVERIFY(!handshake.over());

        const int before = handshake.answersRead();
        const Bytes begins = going(4);
        handshake.feed(Bytes(begins.begin(), begins.end() - 7));
        QCOMPARE(handshake.answersRead(), before + 4);
        QVERIFY(!handshake.over());
        handshake.feed(join({Bytes(begins.end() - 7, begins.end()), bytesOf(rfbGreeting)}));
        QVERIFY(handshake.over());
        QVERIFY(handshake.recorded());
        QVERIFY(!handshake.failed());
        QCOMPARE(handshake.answersRead(), 1 + 1 + 1 + 1 + 4 + 1);
        QCOMPARE(handshake.takeLeftover(), bytesOf(rfbGreeting));
        QVERIFY(handshake.takeLeftover().empty());
        // What comes after is kept as what is left over.
        handshake.feed(bytesOf("\x01\x01"));
        QCOMPARE(handshake.takeLeftover(), bytesOf("\x01\x01"));
        QVERIFY(handshake.takeOutgoing().empty());
    }

    // The same, the engine's bytes one at a time: the same bytes out, and the same end.
    void aHandshakeFedByteByByte()
    {
        const Said said = says(Engine{.maker = {1, 2}, .marks = 1});
        Redirection handshake(user, std::string(realmOfIt));
        Bytes out = handshake.takeOutgoing();
        for (const std::uint8_t byte : said.beforeAnswer) {
            handshake.feed(std::span(&byte, 1));
            const Bytes more = handshake.takeOutgoing();
            out.insert(out.end(), more.begin(), more.end());
        }
        QVERIFY(handshake.challenge() != nullptr);
        handshake.answer("cafe", "beef");
        Bytes left;
        for (const std::uint8_t byte : said.afterAnswer) {
            handshake.feed(std::span(&byte, 1));
            const Bytes more = handshake.takeOutgoing();
            out.insert(out.end(), more.begin(), more.end());
            const Bytes rest = handshake.takeLeftover();
            left.insert(left.end(), rest.begin(), rest.end());
        }
        QVERIFY(handshake.over());
        QCOMPARE(left, bytesOf(rfbGreeting));
        QCOMPARE(out, join({startKvm(), signInMessage(query, {}),
                            signInMessage(digest, {"admin", "", "", "/RedirectionService", "", "", "", ""}),
                            signInMessage(digest, {"admin", realmOfIt, nonceOfIt, "/RedirectionService", "cafe",
                                                   "00000002", "beef", "auth"}),
                            kvmGo()}));
    }

    // Before the password: each refusal and each wrong turn, with the web's words, and nothing of a password sent.
    void whatGoesWrongBeforeThePassword_data()
    {
        QTest::addColumn<QByteArray>("said");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("words");
        const Bytes start = startedWith(0);
        const Bytes offered = offering({4});
        QTest::newRow("not an engine") << row(the({0x15, 0, 0, 0})) << "protocol"
                                       << "what answers on the redirection port is not Intel AMT's redirection service";
        QTest::newRow("in use") << row(startedWith(2)) << "in_use"
                                << "another viewer has its KVM: the engine gives one session at a time";
        QTest::newRow("no session") << row(startedWith(7)) << "refused"
                                    << "the engine does not start a KVM session (it answers 7)";
        QTest::newRow("no answer's head") << row(join({start, the({0x99, 0, 0, 0, 0, 0, 0, 0, 0})})) << "protocol"
                                          << "the engine's handshake went wrong: it said 0x99 where its answer to the "
                                             "sign-in belongs";
        QTest::newRow("an answer longer than any")
            << row(join({start, signInAnswer(accepted, query, {}, 1025)})) << "limit"
            << "the engine's answer to the sign-in says it is 1025 bytes long, which no such answer is";
        QTest::newRow("offered as another kind")
            << row(join({start, signInAnswer(accepted, digest, {4})})) << "protocol"
            << "the engine answered which sign-ins it takes with another kind of answer";
        QTest::newRow("no Digest")
            << row(join({start, offering({3, 1, 1})})) << "unsupported"
            << "the engine does not take a Digest sign-in on its redirection port (it offers 1, 3)";
        QTest::newRow("no sign-in at all") << row(join({start, offering({})})) << "unsupported"
                                           << "the engine does not take a Digest sign-in on its redirection port (it "
                                              "offers none)";
        QTest::newRow("no challenge") << row(join({start, offered,
                                                   signInAnswer(accepted, digest, texts({"r", "n", "auth"}))}))
                                      << "protocol"
                                      << "the engine did not ask for the password the way Digest does (it answered 0 "
                                         "of kind 4)";
        QTest::newRow("a challenge cut short")
            << row(join({start, offered, signInAnswer(asking, digest, texts({realmOfIt, nonceOfIt}))})) << "protocol"
            << "the engine's answer to the sign-in is cut short";
        QTest::newRow("a quote in its realm")
            << row(join({start, offered, challenging("Digest:\"x", nonceOfIt)})) << "protocol"
            << "the engine's challenge holds what no challenge does";
        QTest::newRow("no nonce") << row(join({start, offered, challenging(realmOfIt, "")})) << "protocol"
                                  << "the engine's challenge holds what no challenge does";
        QTest::newRow("no auth") << row(join({start, offered, challenging(realmOfIt, nonceOfIt, "auth-int")}))
                                 << "unsupported"
                                 << "the engine wants a kind of Digest this program does not answer";
        QTest::newRow("another realm")
            << row(join({start, offered, challenging("Digest:FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF", nonceOfIt)}))
            << "other_engine"
            << "the engine on its redirection port signs in in another realm than the engine that said which PC it is";
        QTest::newRow("a yes before the answer")
            << row(join({start, offered, challenging(realmOfIt, nonceOfIt), signInAnswer(accepted, digest, {})}))
            << "protocol"
            << "the engine's handshake went wrong: it said more before its challenge was answered";
    }
    void whatGoesWrongBeforeThePassword()
    {
        QFETCH(QByteArray, said);
        QFETCH(QString, code);
        QFETCH(QString, words);
        Redirection handshake(user, std::string(realmOfIt));
        (void)handshake.takeOutgoing();
        handshake.feed(fetched(said));
        const qkvm::base::Error failure = handshake.failed().value_or(qkvm::base::Error{"none", "it did not fail"});
        QCOMPARE(QString::fromStdString(failure.code), code);
        QCOMPARE(QString::fromStdString(failure.message), words);
        QVERIFY(handshake.challenge() == nullptr);
        QVERIFY(!handshake.passwordWent());
        QVERIFY(!handshake.awaitsEngine());
        // Nothing to send, the step's own included; nothing more read.
        QVERIFY(handshake.takeOutgoing().empty());
        const int read = handshake.answersRead();
        handshake.feed(startedWith(0));
        QCOMPARE(handshake.answersRead(), read);
        QVERIFY(handshake.takeOutgoing().empty());
        handshake.answer("c0ffee", "beef");
        QVERIFY(handshake.takeOutgoing().empty());
        QVERIFY(!handshake.passwordWent());
    }

    // After the password went: a no, neither yes nor no, and a KVM that does not begin as the engine's does.
    void whatGoesWrongAfterThePassword_data()
    {
        QTest::addColumn<QByteArray>("said");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("words");
        QTest::addColumn<bool>("taken");
        QTest::newRow("a no") << row(signInAnswer(asking, digest, {})) << "auth"
                              << "the engine rejected the password" << false;
        QTest::newRow("neither") << row(signInAnswer(3, digest, {})) << "refused"
                                 << "the engine answered the sign-in with 3, which is neither yes nor no" << false;
        QTest::newRow("no KVM") << row(join({signInAnswer(accepted, digest, {}), the({0x42})})) << "protocol"
                                << "the engine's handshake went wrong: it said 0x42 where the KVM begins" << true;
        QTest::newRow("marks without end")
            << row(join({signInAnswer(accepted, digest, {}), going(5)})) << "protocol"
            << "the engine's handshake went wrong: it said 0xf0 where the KVM begins" << true;
    }
    void whatGoesWrongAfterThePassword()
    {
        QFETCH(QByteArray, said);
        QFETCH(QString, code);
        QFETCH(QString, words);
        QFETCH(bool, taken);
        Redirection handshake = challenged();
        handshake.answer("c0ffee", "beef");
        QVERIFY(!handshake.takeOutgoing().empty());
        handshake.feed(fetched(said));
        const qkvm::base::Error failure = handshake.failed().value_or(qkvm::base::Error{"none", "it did not fail"});
        QCOMPARE(QString::fromStdString(failure.code), code);
        QCOMPARE(QString::fromStdString(failure.message), words);
        QCOMPARE(handshake.taken(), taken);
        QVERIFY(!handshake.over());
        QVERIFY(handshake.takeLeftover().empty());
    }

    // A yes that comes while the challenge waits for its answer (fed on its own, after it) is no answer to it: the
    // handshake fails, and the answer is never made.
    void aYesBeforeTheAnswerFedAfterTheChallenge()
    {
        Redirection handshake = challenged();
        QVERIFY(handshake.challenge() != nullptr);
        handshake.feed(signInAnswer(accepted, digest, {}));
        QCOMPARE(handshake.failed().value_or(qkvm::base::Error{"none", "it did not fail"}).code,
                 std::string("protocol"));
        QVERIFY(!handshake.taken());
        handshake.answer("c0ffee", "beef");
        QVERIFY(!handshake.passwordWent());
        QVERIFY(handshake.takeOutgoing().empty());
    }

    // A name the sign-in cannot carry: nothing sent at all.
    void aNameItCannotCarry()
    {
        for (const std::string& name : {std::string(), std::string(256, 'a')}) {
            Redirection handshake(name, std::string(realmOfIt));
            QCOMPARE(handshake.failed().value_or(qkvm::base::Error{"none", "it did not fail"}).code,
                     std::string("unsupported"));
            QVERIFY(handshake.takeOutgoing().empty());
        }
        Redirection longest(std::string(255, 'a'), std::string(realmOfIt));
        QVERIFY(!longest.failed());
        QCOMPARE(longest.takeOutgoing(), startKvm());
    }

    // The qop is read as Digest's: parts by commas, blanks and case aside.
    void authAmongOthers()
    {
        Engine engine;
        engine.qop = " Auth-Int , AUTH ";
        Redirection handshake = challenged(engine);
        QVERIFY(handshake.challenge() != nullptr);
    }

    // No answer where no challenge waits; and none of a size the sign-in cannot carry.
    void noAnswerOutOfTurn()
    {
        Redirection early(user, std::string(realmOfIt));
        (void)early.takeOutgoing();
        early.answer("c0ffee", "beef");
        QVERIFY(early.takeOutgoing().empty());
        QVERIFY(!early.passwordWent());

        Redirection tooLong = challenged();
        tooLong.answer("c0ffee", std::string(256, 'b'));
        QVERIFY(tooLong.failed());
        QVERIFY(tooLong.takeOutgoing().empty());
        QVERIFY(!tooLong.passwordWent());
    }

    // While the engine is waited for, no more is kept than its longest answer: a head that says 1024 bytes is waited
    // out, and one that says more refused before anything of it is kept.
    void keptNoMoreThanTheLongestAnswer()
    {
        Redirection handshake(user, std::string(realmOfIt));
        (void)handshake.takeOutgoing();
        handshake.feed(join({startedWith(0), signInAnswer(accepted, query, {}, 1024), Bytes(1000, 4)}));
        QVERIFY(!handshake.failed());
        QCOMPARE(handshake.held(), std::size_t{9 + 1000});
        handshake.feed(Bytes(24, 4));
        QVERIFY(!handshake.failed());
        QCOMPARE(handshake.held(), std::size_t{0});
    }
};

QTEST_GUILESS_MAIN(TestRedirection)
#include "test_redirection.moc"
