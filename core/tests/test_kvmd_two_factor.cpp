#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSignalSpy>
#include <QString>
#include <QTest>
#include <QUrlQuery>

#include <qkvm/core/certificate_revocation.h>
#include <qkvm/core/device_asker.h>
#include <qkvm/core/kvm_certificate.h>
#include <qkvm/core/kvm_probe.h>
#include <qkvm/core/kvmd_codes.h>
#include <qkvm/core/kvmd_console_line.h>
#include <qkvm/core/kvmd_device.h>
#include <qkvm/core/kvmd_stream.h>
#include <qkvm/core/own_sign_in.h>
#include <qkvm/core/wiped.h>

#include "made_up_kvm.h"
#include "revocation_by_hand.h"
#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::KvmdCodes;
using core::KvmdDevice;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::good;
using core::testing::MadeUpKvm;
using core::testing::refusal;
using core::testing::StandIn;
using core::testing::written;

namespace {

constexpr qint64 aMinute = 60'000;

QString ended()
{
    return u"The KVM ended qKVM's session, and asks for a two-factor code to sign in again. It was restarted, its time "
           "limit ran out, or somebody signed out on its own page as the same user."_s;
}
QString noneYet()
{
    return u"This KVM asks for a two-factor code to sign in, and qKVM has no session on it yet: it keeps none over a "
           "restart of its own."_s;
}

} // namespace

// Signing in to a KVM that asks for a two-factor code, by the rules both apps keep (API-CHANGES-0.6.0.md, "pikvm2fa"):
// each case names the rule it holds the driver to. Against a made-up KVM that asks for one as kvmd does: behind the
// password, in the one field, and a missing code refused as a wrong password is.
class TestKvmdTwoFactor : public QObject {
    Q_OBJECT

private:
    // The codes' books of one case, on its own clock.
    struct Books {
        qint64 nowMs = 1'000'000;
        std::shared_ptr<KvmdCodes> codes = std::make_shared<KvmdCodes>([this] { return nowMs; });
    };

    static KvmdDevice::Pace quick(const Books& books)
    {
        KvmdDevice::Pace pace;
        pace.connectWithinMs = 10'000;
        pace.quietMs = 10'000;
        pace.transferMs = 10'000;
        pace.holdMs = 50;
        pace.longestHoldMs = 50;
        pace.refusedHoldMs = 300;
        pace.signInRetryMs = 300;
        pace.freshMs = 200;
        pace.firstContactMs = 5000;
        pace.patienceMs = 5000;
        pace.stillThereEveryMs = 0; // (asked at every look: a case that looks at how often says so)
        pace.pacing = std::make_shared<core::SignInPacing>();
        pace.boards = std::make_shared<core::BoardHolds>();
        pace.codes = books.codes;
        return pace;
    }
    static KvmdDevice::Where askingForACode(const MadeUpKvm& kvm)
    {
        KvmdDevice::Where where = kvm.where();
        where.twoFactor = true;
        return where;
    }
    // A KVM that asks for a code, and takes this one.
    static void set(MadeUpKvm& kvm, const QString& code = u"123456"_s)
    {
        kvm.asksForACode = true;
        kvm.codes = {code};
    }

    template <typename Answer>
    static base::Result<Answer> answerTo(const std::function<void(std::function<void(base::Result<Answer>)>)>& ask)
    {
        auto answer = std::make_shared<std::optional<base::Result<Answer>>>();
        ask([answer](base::Result<Answer> came) { answer->emplace(std::move(came)); });
        if (!QTest::qWaitFor([&] { return answer->has_value(); }, 30'000)) {
            return base::Error{"never", "The call was never answered."};
        }
        return **answer;
    }
    static base::Result<void> typed(KvmdDevice& device, const QString& code = u"123456"_s)
    {
        return answerTo<void>([&](auto done) { device.signInWithCode(code, std::move(done)); });
    }
    static core::Status lookedAt(KvmdDevice& device)
    {
        // (A look that a sign-in began may be under way: the one asked for here is the one after it.)
        core::Status never;
        never.state = u"the look never ended"_s;
        if (!answerTo<void>([&](auto done) {
                 device.afterLook(20'000, [done = std::move(done)](bool) { done({}); });
             }).ok()) {
            return never;
        }
        QSignalSpy over(&device, &KvmdDevice::looked);
        device.look();
        return over.count() > 0 || over.wait(30'000) ? device.status() : never;
    }
    static QString codeOf(const base::Result<void>& came)
    {
        return came ? u"yes"_s : QString::fromStdString(came.error().code);
    }
    static QString sentenceOf(const base::Result<void>& came)
    {
        return came ? QString() : QString::fromStdString(came.error().message);
    }
    // Nothing at all went to it that carries a password, and nothing but the question anybody may ask.
    static bool heardNothingButWhetherItIsThere(const MadeUpKvm& kvm)
    {
        for (const Asked& one : kvm.stand->asked) {
            if (one.path != "/api/auth/check" || !one.body.isEmpty() || one.headers.contains("cookie") ||
                one.headers.contains("authorization") || one.headers.contains("x-kvmd-passwd")) {
                return false;
            }
        }
        return true;
    }
    // A KVM that is let in on Windows' word: by a maker this program trusts, whose list of withdrawn certificates a
    // case hands out when it says so. That list names this KVM's.
    struct Withdrawn {
        Withdrawn()
        {
            list.held = std::make_shared<std::atomic<bool>>(true);
            lists.answers.insert("/a.crl"_ba, list);
            set(kvm);
        }
        bool isLearnt()
        {
            list.held->store(false);
            return QTest::qWaitFor([this] { return core::RevokedCertificates::all().has(shown.sha256()); }, 30'000);
        }

        core::testing::ListPlace lists;
        core::testing::ShownByHand shown{core::testing::ToldOfAt{lists.at("/a.crl"), {}}};
        Answered list{200, shown.maker.listOf({7}, core::testing::MakerByHand::inAWeek()), "application/pkix-crl"_ba};
        MadeUpKvm kvm{shown.tls()};
        core::CertificateRevocation revocation{core::testing::askedAtOnce()};
    };
    static core::testing::Tls tls(const char* name)
    {
        const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
        return {folder + QLatin1StringView(name) + u".crt"_s, folder + QLatin1StringView(name) + u".key"_s};
    }

private slots:
    void initTestCase()
    {
        // (Windows' own TLS is chosen before anything else touches TLS: test_kvmd_device.)
        const KvmdDevice first(KvmdDevice::Where{}, QString());
    }

    void thePasswordAloneIsNeverSent()
    {
        // Rule 1, at a start: whatever is asked of it, nothing goes that carries the password; and rule 6: it is asked
        // whether it is there, and nothing else. Its card says what is needed, and is no failure of a password.
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"auth"_s);
        QCOMPARE(status.errorCode, u"code_needed"_s);
        QCOMPARE(status.errorMessage, noneYet());
        const auto picture = answerTo<core::Snapshot>([&](auto done) { device.askSnapshot(400, std::move(done)); });
        QVERIFY(!picture);
        QCOMPARE(picture.error().code, std::string("code_needed"));
        const core::Action press = core::Action::press(u"KeyA"_s);
        const auto done = answerTo<core::Done>([&](auto said) { device.act(press, std::move(said)); });
        QVERIFY(!done);
        QCOMPARE(done.error().code, std::string("code_needed"));
        lookedAt(device);
        QCOMPARE(kvm.signIns, 0);
        QVERIFY(heardNothingButWhetherItIsThere(kvm));
        QVERIFY(kvm.asked("/api/auth/check") >= 1);
    }

    void aCodeSignsInOnceBehindThePassword_data()
    {
        QTest::addColumn<bool>("secure");
        QTest::addColumn<QString>("typedAs");
        QTest::newRow("over plain HTTP") << false << u"123456"_s;
        QTest::newRow("over HTTPS") << true << u"123456"_s;
        QTest::newRow("as an authenticator shows it") << true << u"123 456 "_s;
    }
    void aCodeSignsInOnceBehindThePassword()
    {
        // Rule 2.
        QFETCH(const bool, secure);
        QFETCH(const QString, typedAs);
        MadeUpKvm kvm(secure ? std::optional(tls("first")) : std::nullopt);
        set(kvm);
        const Books books;
        KvmdDevice::Where where = askingForACode(kvm);
        where.knownByCertificate = secure;
        if (secure) {
            where.certificate = StandIn::certificateIn(tls("first").certificateFile).digest(QCryptographicHash::Sha256);
        }
        KvmdDevice device(where, u"secret"_s, quick(books));
        const QSignalSpy given(&device, &KvmdDevice::passGiven);
        QCOMPARE(codeOf(typed(device, typedAs)), u"yes"_s);
        QCOMPARE(kvm.signedInAs, QStringList{u"admin:secret123456"_s});
        QCOMPARE(given.count(), 1);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        lookedAt(device);
        // Its session is what every question goes under: no other sign-in, and the code nowhere but in that one.
        QCOMPARE(kvm.signIns, 1);
        for (const Asked& one : kvm.stand->asked) {
            QVERIFY(one.path == "/api/auth/login" || !one.body.contains("123456"));
            QVERIFY(!one.path.contains("123456"));
        }
        // Rule 5: whatever comes, it is never signed out.
        QCOMPARE(kvm.asked("/api/auth/logout"), 0);
    }

    void whatIsNotSixDigitsIsRefusedUnsent()
    {
        // Rule 2.
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        for (const QString& one : {QString(), u"12345"_s, u"1234567"_s, u"12345x"_s, QString(6, QChar(0x0661))}) {
            const base::Result<void> came = typed(device, one);
            QCOMPARE(codeOf(came), u"invalid"_s);
            QCOMPARE(sentenceOf(came), u"A two-factor code is six digits. Nothing was sent."_s);
        }
        QVERIFY(kvm.stand->asked.isEmpty());
        QVERIFY(!books.codes->against(KvmdCodes::what(kvm.address(), u"admin"_s, u"secret"_s, false, {})));
    }

    void aCodeThatIsRefusedIsSaidAndNeverSentAgain()
    {
        MadeUpKvm kvm;
        set(kvm, u"999999"_s);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        const base::Result<void> came = typed(device);
        QCOMPARE(codeOf(came), u"code_refused"_s);
        QCOMPARE(sentenceOf(came),
                 u"The KVM did not take it. The code may be wrong or run out, the KVM's clock may be off, or the saved "
                 "password may not be right any more: the KVM does not say which. Type the next code."_s);
        QCOMPARE(lookedAt(device).errorCode, u"code_needed"_s);
        lookedAt(device);
        QCOMPARE(kvm.signIns, 1);
        // The next one is taken.
        QCOMPARE(codeOf(typed(device, u"999999"_s)), u"yes"_s);
        QCOMPARE(kvm.signIns, 2);
    }

    void aSessionServesADriverMadeAnewForTheSameSignIn()
    {
        // Rule 3: an edit that changes nothing of the sign-in (a name, a group) costs no code; a change of one does.
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        auto device = std::make_unique<KvmdDevice>(askingForACode(kvm), u"secret"_s, quick(books));
        QCOMPARE(codeOf(typed(*device)), u"yes"_s);
        device.reset();
        device = std::make_unique<KvmdDevice>(askingForACode(kvm), u"secret"_s, quick(books));
        QCOMPARE(lookedAt(*device).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
        // Another user, another password: none is held.
        KvmdDevice::Where other = askingForACode(kvm);
        other.user = u"qkvm"_s;
        KvmdDevice byAnotherUser(other, u"secret"_s, quick(books));
        QCOMPARE(lookedAt(byAnotherUser).errorCode, u"code_needed"_s);
        KvmdDevice byAnotherPassword(askingForACode(kvm), u"changed"_s, quick(books));
        QCOMPARE(lookedAt(byAnotherPassword).errorCode, u"code_needed"_s);
        QVERIFY(!device->sharesItsSessionWith(byAnotherUser));
        // One beside it with the same sign-in has it as well: one answer is enough.
        KvmdDevice twin(askingForACode(kvm), u"secret"_s, quick(books));
        QVERIFY(device->sharesItsSessionWith(twin));
        QCOMPARE(lookedAt(twin).state, u"online"_s);
        // Forgotten, as where it is taken off the wall: a code is needed again.
        device->forgetTheSession();
        QCOMPARE(lookedAt(*device).errorCode, u"code_needed"_s);
        QCOMPARE(device->status().errorMessage, noneYet());
        QCOMPARE(kvm.signIns, 1);
    }

    void oneRefusedRequestThrowsNoSessionAway()
    {
        // Rule 4: the KVM is asked once whether the session holds, and it does.
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        kvm.instead.insert("/api/hid/events/send_key"_ba, refusal(403, u"ForbiddenError"_s));
        kvm.instead.insert("/api/hid/events/send_shortcut"_ba, refusal(403, u"ForbiddenError"_s));
        const int asked = kvm.asked("/api/auth/check");
        const core::Action press = core::Action::press(u"KeyA"_s);
        const auto done = answerTo<core::Done>([&](auto said) { device.act(press, std::move(said)); });
        QVERIFY(!done);
        QVERIFY(done.error().code != "code_needed");
        QCOMPARE(kvm.asked("/api/auth/check"), asked + 1);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
    }

    void aSessionTheKvmEndedIsOverAndSaidSo()
    {
        // Rule 4, and the second of the two sentences.
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        kvm.forgetsEverySession();
        const core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"auth"_s);
        QCOMPARE(status.errorCode, u"code_needed"_s);
        QCOMPARE(status.errorMessage, ended());
        // Rule 1: not after a session ended either.
        lookedAt(device);
        QCOMPARE(kvm.signIns, 1);
        // The next code brings the next session.
        kvm.codes = {u"654321"_s};
        QCOMPARE(codeOf(typed(device, u"654321"_s)), u"yes"_s);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.signedInAs.constLast(), u"admin:secret654321"_s);
    }

    void aSessionIsKeptThroughAnAnswerThatSaysNothingOfIt()
    {
        // Rule 4: a 502 while kvmd restarts, and no answer at all.
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        kvm.first.insert("/api/streamer"_ba, {refusal(403, u"ForbiddenError"_s)});
        kvm.first.insert("/api/auth/check"_ba, {Answered(502, "<html>502</html>"_ba, "text/html"_ba)});
        core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"offline"_s);
        QCOMPARE(status.errorCode, u"bad_response"_s);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        Answered hangsUp;
        hangsUp.hangUp = true;
        kvm.first.insert("/api/streamer"_ba, {refusal(403, u"ForbiddenError"_s)});
        kvm.first.insert("/api/auth/check"_ba, {hangsUp, hangsUp, hangsUp, hangsUp});
        status = lookedAt(device);
        QVERIFY(status.errorCode != u"code_needed"_s);
        kvm.first.clear();
        QTRY_COMPARE_WITH_TIMEOUT(lookedAt(device).state, u"online"_s, 20'000);
        QCOMPARE(kvm.signIns, 1);
    }

    void severalRefusedTogetherAskOnceWhetherTheSessionHolds()
    {
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        const int asked = kvm.asked("/api/auth/check");
        kvm.forgetsEverySession();
        QList<std::string> came;
        for (int one = 0; one < 3; ++one) {
            device.askWakeTargets([&came](const base::Result<QList<core::WakeTarget>>& said) {
                came.append(said ? "yes" : said.error().code);
            });
        }
        QTRY_COMPARE_WITH_TIMEOUT(came.size(), 3, 20'000);
        for (const std::string& one : std::as_const(came)) {
            QCOMPARE(one, std::string("code_needed"));
        }
        QVERIFY(kvm.asked("/api/auth/check") <= asked + 2);
        QCOMPARE(kvm.signIns, 1);
    }

    void aKvmThatNeedsACodeIsAskedNowAndThenWhetherItIsThere()
    {
        // Rule 6: so it can go offline and come back meanwhile, and says so.
        const Books books;
        KvmdDevice::Pace pace = quick(books);
        qint64 clock = 1'000'000;
        pace.clockBy = [&clock] { return clock; };
        pace.stillThereEveryMs = 30'000;
        auto kvm = std::make_unique<MadeUpKvm>();
        set(*kvm);
        const quint16 port = kvm->stand->serverPort();
        KvmdDevice device(askingForACode(*kvm), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).errorCode, u"code_needed"_s);
        QCOMPARE(kvm->asked("/api/auth/check"), 1);
        clock += 29'000;
        QCOMPARE(lookedAt(device).errorCode, u"code_needed"_s);
        QCOMPARE(kvm->asked("/api/auth/check"), 1);
        clock += 1'000;
        QCOMPARE(lookedAt(device).errorCode, u"code_needed"_s);
        QCOMPARE(kvm->asked("/api/auth/check"), 2);
        QVERIFY(heardNothingButWhetherItIsThere(*kvm));
        // It goes.
        kvm.reset();
        clock += 30'000;
        const core::Status gone = lookedAt(device);
        QCOMPARE(gone.state, u"offline"_s);
        QVERIFY(gone.errorCode != u"code_needed"_s);
        // And comes back, asking for a code still.
        kvm = std::make_unique<MadeUpKvm>(std::nullopt, port);
        QVERIFY(kvm->stand->isListening());
        set(*kvm);
        clock += 30'000;
        QCOMPARE(lookedAt(device).errorCode, u"code_needed"_s);
        QVERIFY(heardNothingButWhetherItIsThere(*kvm));
    }

    void fiveCodesNotTakenHoldTheNextBack()
    {
        // Rule 7: refused or unanswered, whoever typed them.
        MadeUpKvm kvm;
        set(kvm, u"999999"_s);
        Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        KvmdDevice another(askingForACode(kvm), u"secret"_s, quick(books));
        Answered hangsUp;
        hangsUp.hangUp = true;
        // (One that nothing answered, one that a gateway answered, one with no session in its yes: each left.)
        kvm.signInAnswers = {hangsUp, Answered(500, "{}"_ba), good({{u"two_step_required"_s, true}})};
        const base::Result<void> dropped = typed(device);
        QCOMPARE(codeOf(dropped), u"dropped"_s);
        QCOMPARE(sentenceOf(dropped), u"The connection to the KVM broke off before it answered. The code may have been "
                                      "used: type the next one."_s);
        const base::Result<void> failed = typed(device);
        QCOMPARE(codeOf(failed), u"bad_response"_s);
        QCOMPARE(sentenceOf(failed), u"The KVM did not sign qKVM in (HTTP 500). The code may have been used: type the "
                                     "next one."_s);
        const base::Result<void> noSession = typed(another);
        QCOMPARE(codeOf(noSession), u"bad_response"_s);
        QCOMPARE(sentenceOf(noSession),
                 u"The KVM answered and gave no session. If it asks for a yes on its own screen as well, qKVM cannot "
                 "sign in to it. The code may have been used: type the next one."_s);
        books.nowMs += aMinute;
        QCOMPARE(codeOf(typed(device)), u"code_refused"_s);
        QCOMPARE(codeOf(typed(another)), u"code_refused"_s);
        QCOMPARE(kvm.signIns, 5);
        const base::Result<void> held = typed(device, u"999999"_s);
        QCOMPARE(codeOf(held), u"rate_limited"_s);
        QCOMPARE(sentenceOf(held), u"Five codes typed for this KVM were not taken within ten minutes. No more are sent "
                                   "for 9 minutes, so that it does not lock qKVM out."_s);
        QCOMPARE(codeOf(typed(another, u"999999"_s)), u"rate_limited"_s);
        QCOMPARE(kvm.signIns, 5);
        books.nowMs += 9 * aMinute;
        QCOMPARE(codeOf(typed(device, u"999999"_s)), u"yes"_s);
        QCOMPARE(kvm.signIns, 6);
    }

    void aCodeThatIsTakenClearsNoCount()
    {
        // Rule 7: the codes that were not taken leave the count by their age, not by one that was.
        MadeUpKvm kvm;
        set(kvm);
        Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        for (int one = 0; one < 4; ++one) {
            QCOMPARE(codeOf(typed(device, u"222222"_s)), u"code_refused"_s);
        }
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
        kvm.forgetsEverySession();
        books.nowMs += aMinute;
        QCOMPARE(codeOf(typed(device, u"222222"_s)), u"code_refused"_s);
        const base::Result<void> held = typed(device);
        QCOMPARE(codeOf(held), u"rate_limited"_s);
        QVERIFY2(sentenceOf(held).contains(u"for 9 minutes,"_s), qPrintable(sentenceOf(held)));
        QCOMPARE(kvm.signIns, 6);
        books.nowMs += 9 * aMinute;
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
    }

    void aTryIsOverInItsTimeHoweverSlowlyTheKvmAnswers()
    {
        // (A KVM that sends a byte now and then is never quiet for long enough to be given up for that: nothing but a
        // time for the whole ends it.)
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        const KvmdCodes::SignIn at = KvmdCodes::what(kvm.address(), u"admin", u"secret", false, {});
        const auto counted = [&books, &at] {
            // (How many more may go until five were not taken.)
            int left = 0;
            for (QList<quint64> numbers;; ++left) {
                if (books.codes->against(at)) {
                    for (const quint64 number : std::as_const(numbers)) {
                        books.codes->neverWent(number);
                    }
                    return KvmdCodes::mostNotTaken - left;
                }
                numbers.append(books.codes->goesOut(at));
            }
        };
        const KvmdDevice::Pace usual;
        QCOMPARE(usual.codeWithinMs, 25'000);
        QCOMPARE(usual.codeAskedWithinMs, 10'000);
        KvmdDevice::Pace pace = quick(books);
        pace.transferMs = 600'000;
        // (Long enough that it does not come to its end by itself: more than three minutes, at a byte every 50 ms.)
        Answered drips = good({{u"token"_s, QString(4000, u'l')}});
        drips.byteEveryMs = 50;

        // The question before the code: the code does not go, and none is counted.
        pace.codeAskedWithinMs = 500;
        KvmdDevice atTheQuestion(askingForACode(kvm), u"secret"_s, pace);
        kvm.first.insert("/api/auth/check"_ba, {drips});
        QCOMPARE(codeOf(typed(atTheQuestion)), u"timeout"_s);
        QCOMPARE(kvm.signIns, 0);
        QCOMPARE(counted(), 0);
        QVERIFY(books.codes->claim(at)); // (nobody else's is held up by it any more)
        books.codes->release(at);

        // The code itself: it went, may have been used, and counts.
        pace.codeAskedWithinMs = usual.codeAskedWithinMs;
        pace.codeWithinMs = 6000;
        KvmdDevice atTheCode(askingForACode(kvm), u"secret"_s, pace);
        kvm.signInAnswers = {drips};
        const base::Result<void> late = typed(atTheCode);
        QCOMPARE(codeOf(late), u"timeout"_s);
        QCOMPARE(sentenceOf(late),
                 u"The KVM did not answer in time. The code may have been used: type the next one."_s);
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(counted(), 1);

        // Its time was over with the question already: nothing is sent that nobody would hear the answer of.
        pace.codeWithinMs = 1;
        KvmdDevice tooLate(askingForACode(kvm), u"secret"_s, pace);
        Answered slowly = refusal(401, u"UnauthorizedError"_s);
        slowly.afterMs = 100;
        kvm.first.insert("/api/auth/check"_ba, {slowly});
        const base::Result<void> notSent = typed(tooLate);
        QCOMPARE(codeOf(notSent), u"timeout"_s);
        QCOMPARE(sentenceOf(notSent), u"The KVM did not answer in time. The code was not sent."_s);
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(counted(), 1);
    }

    void aKvmsOwnWaitHoldsCodesBack()
    {
        // Rule 7: a 429 from the KVM, for its remaining_time.
        MadeUpKvm kvm;
        set(kvm);
        Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        kvm.signInAnswers = {
            Answered(429, written({{u"ok"_s, false},
                                   {u"result"_s, QJsonObject{{u"error"_s, u"RateLimitError"_s},
                                                             {u"error_msg"_s, u"Too many failed attempts"_s},
                                                             {u"remaining_time"_s, 150}}}}))};
        const base::Result<void> came = typed(device);
        QCOMPARE(codeOf(came), u"no_sign_in"_s);
        // That one went out, and is spent; those after it are not sent.
        QCOMPARE(sentenceOf(came), u"The KVM takes no sign-in from qKVM for 3 minutes: too many did not go through. "
                                   "The code was sent and not taken. No more are sent until then."_s);
        const base::Result<void> next = typed(device);
        QCOMPARE(codeOf(next), u"no_sign_in"_s);
        QCOMPARE(sentenceOf(next), u"The KVM takes no sign-in from qKVM for 3 minutes: too many did not go through. No "
                                   "code is sent until then."_s);
        QCOMPARE(kvm.signIns, 1);
        books.nowMs += 150'000;
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
        QCOMPARE(kvm.signIns, 2);
    }

    void aWaitThatIsNoTimeIsTakenForOneAndKept_data()
    {
        // A number too large, none, and what is no number at all: each is a wait like any other.
        QTest::addColumn<QByteArray>("remaining");
        QTest::addColumn<QString>("minutes");
        const QByteArray zeros(400, '0');
        QTest::newRow("a whole number no float holds") << QByteArray("1" + zeros) << u"60 minutes"_s;
        QTest::newRow("a float no float holds") << "1e999"_ba << u"60 minutes"_s;
        QTest::newRow("more than a day") << "100000000000000000000"_ba << u"60 minutes"_s;
        QTest::newRow("below nothing") << "-5"_ba << u"10 minutes"_s;
        QTest::newRow("far below nothing") << QByteArray("-1" + zeros) << u"10 minutes"_s;
        QTest::newRow("nothing") << "0"_ba << u"10 minutes"_s;
        QTest::newRow("a part of a second") << "0.0001"_ba << u"1 minute"_s;
        QTest::newRow("NaN") << "NaN"_ba << u"10 minutes"_s;
        QTest::newRow("a text") << "\"90\""_ba << u"10 minutes"_s;
        QTest::newRow("a yes") << "true"_ba << u"10 minutes"_s;
        QTest::newRow("a list") << "[90]"_ba << u"10 minutes"_s;
        QTest::newRow("null") << "null"_ba << u"2 minutes"_s; // (then the one beside its result: 90 seconds)
    }
    void aWaitThatIsNoTimeIsTakenForOneAndKept()
    {
        QFETCH(const QByteArray, remaining);
        QFETCH(const QString, minutes);
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        const QByteArray said =
            "{\"ok\": false, \"result\": {\"remaining_time\": " + remaining + "}, \"remaining_time\": 90}";
        kvm.signInAnswers = {Answered(429, said)};
        const base::Result<void> came = typed(device);
        QCOMPARE(codeOf(came), u"no_sign_in"_s);
        QCOMPARE(sentenceOf(came), u"The KVM takes no sign-in from qKVM for %1: too many did not go through. The code "
                                   "was sent and not taken. No more are sent until then."_s.arg(minutes));
        QCOMPARE(codeOf(typed(device)), u"no_sign_in"_s);
        QCOMPARE(kvm.signIns, 1);
    }

    void aCodeThatWasSentOnToHttpsIsSpentAndSaidSo()
    {
        // The KVM answers whether it is there at its plain address, and sends the sign-in itself on to HTTPS.
        MadeUpKvm kvm;
        set(kvm);
        kvm.httpsAt = u"https://127.0.0.1:8443"_s;
        kvm.sendsOn = [](const QByteArray& path) { return path == "/api/auth/login"; };
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        const QString plain = QString::fromStdString(core::kvm::httpsOnly(QUrl(kvm.httpsAt)).message);
        const base::Result<void> came = typed(device);
        QCOMPARE(codeOf(came), u"https_only"_s);
        QCOMPARE(sentenceOf(came), u"The code may have been used: type the next one. "_s + plain);
        QVERIFY(core::kvm::saysACodeWent(came.error()));
        // The address is offered as before; and what its card says of the KVM says nothing of a code.
        QCOMPARE(core::kvm::httpsOffered(came.error()).value_or(QUrl()), QUrl(kvm.httpsAt));
        QCOMPARE(lookedAt(device).errorCode, u"https_only"_s);
        QCOMPARE(device.status().errorMessage, plain);
        // Each counts: after five, none goes.
        for (int one = 0; one < 4; ++one) {
            QCOMPARE(codeOf(typed(device)), u"https_only"_s);
        }
        QCOMPARE(codeOf(typed(device)), u"rate_limited"_s);
        QCOMPARE(std::ranges::count(kvm.stand->asked, "/api/auth/login"_ba, &Asked::path), 5);
        // Found before one went: the sentence alone.
        Books others;
        kvm.sendsOn = {};
        KvmdDevice before(askingForACode(kvm), u"secret"_s, quick(others));
        const base::Result<void> unsent = typed(before);
        QCOMPARE(sentenceOf(unsent), plain);
        QVERIFY(!core::kvm::saysACodeWent(unsent.error()));
    }

    void aKvmsCodesAreCountedByItsAddressWhoeverSignsIn()
    {
        // Rule 7: another user name begins no count anew; another address of the KVM has five of its own, and another
        // KVM that shows the very same certificate is not held up.
        MadeUpKvm kvm(tls("first"));
        MadeUpKvm twin(tls("first"));
        set(kvm, u"999999"_s);
        set(twin);
        const Books books;
        const auto as = [&books](const MadeUpKvm& at, const QString& host, const QString& user) {
            KvmdDevice::Where where = askingForACode(at);
            where.address.setHost(host);
            where.user = user;
            where.knownByCertificate = true;
            where.certificate = StandIn::certificateIn(tls("first").certificateFile).digest(QCryptographicHash::Sha256);
            return std::make_unique<KvmdDevice>(where, u"secret"_s, quick(books));
        };
        const auto first = as(kvm, u"127.0.0.1"_s, u"admin"_s);
        const auto user = as(kvm, u"127.0.0.1"_s, u"qkvm"_s);
        const auto name = as(kvm, u"localhost"_s, u"admin"_s);
        for (KvmdDevice* const one : {first.get(), first.get(), first.get(), user.get(), user.get()}) {
            QCOMPARE(codeOf(typed(*one)), u"code_refused"_s);
        }
        QCOMPARE(codeOf(typed(*first, u"999999"_s)), u"rate_limited"_s);
        QCOMPARE(codeOf(typed(*user, u"999999"_s)), u"rate_limited"_s);
        for (int one = 0; one < 5; ++one) {
            QCOMPARE(codeOf(typed(*name)), u"code_refused"_s);
        }
        QCOMPARE(codeOf(typed(*name, u"999999"_s)), u"rate_limited"_s);
        QCOMPARE(kvm.signIns, 10);
        QCOMPARE(codeOf(typed(*as(twin, u"127.0.0.1"_s, u"admin"_s))), u"yes"_s);
    }

    void aCodeTypedWithAnEditIsWeighedWithWhatItsOldAddressWasSent()
    {
        // Rule 7: four that were not taken where its card is yet, and one at the address it is given, are five.
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        const QUrl before(u"https://192.0.2.20"_s);
        const KvmdCodes::SignIn there = KvmdCodes::what(before, u"admin", u"secret", false, {});
        for (int one = 0; one < 3; ++one) {
            books.codes->goesOut(there);
        }
        const auto typedWithAnEdit = [&](const QString& code, const std::function<void()>& meanwhile = {}) {
            return answerTo<void>([&](auto done) {
                device.signInWithCode(code, std::move(done), before);
                if (meanwhile) {
                    meanwhile();
                }
            });
        };
        QCOMPARE(codeOf(typedWithAnEdit(u"222222"_s)), u"code_refused"_s);
        QCOMPARE(kvm.signIns, 1);
        // Weighed again right before it goes: another goes to the old address while the KVM is asked whether it is
        // there.
        QCOMPARE(codeOf(typedWithAnEdit(u"123456"_s, [&] { books.codes->goesOut(there); })), u"rate_limited"_s);
        QCOMPARE(codeOf(typedWithAnEdit(u"123456"_s)), u"rate_limited"_s);
        QCOMPARE(kvm.signIns, 1);
        // (Not typed with that edit, it is no more than the second there.)
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
    }

    void whatThisProgramEndedItselfIsNotSaidToBeTheKvmsDoing_data()
    {
        QTest::addColumn<QString>("says"); // the KVM, of the code that is out
        QTest::addColumn<bool>("goes");    // and its driver goes before it does
        QTest::newRow("it takes the code") << u"yes"_s << true;
        QTest::newRow("it takes the code, and the driver is there still") << u"yes"_s << false;
        QTest::newRow("it refuses it") << u"no"_s << true;
        QTest::newRow("it hangs up") << u"nothing"_s << true;
    }
    void whatThisProgramEndedItselfIsNotSaidToBeTheKvmsDoing()
    {
        // Its KVM was taken off the wall, or is signed in to otherwise from now on, while the code was on its way.
        QFETCH(const QString, says);
        QFETCH(const bool, goes);
        MadeUpKvm kvm;
        set(kvm, says == u"no"_s ? u"999999"_s : u"123456"_s);
        if (says == u"nothing"_s) {
            Answered hangsUp;
            hangsUp.hangUp = true;
            kvm.signInAnswers = {hangsUp};
        }
        const Books books;
        auto device = std::make_unique<KvmdDevice>(askingForACode(kvm), u"secret"_s, quick(books));
        // (As the KVM has the code and before it says anything: a line that is closed at once does not wait.)
        kvm.whenSignedInTo = [&device, goes] {
            device->forgetTheSession();
            if (goes) {
                device.reset();
            }
        };
        std::optional<base::Result<void>> came;
        device->signInWithCode(u"123456"_s, [&came](base::Result<void> said) { came = std::move(said); });
        QTRY_VERIFY_WITH_TIMEOUT(came.has_value(), 30'000);
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(codeOf(*came), u"dropped"_s);
        QCOMPARE(sentenceOf(*came), u"qKVM let go of this KVM while it was signing in. The code may have been used: "
                                    "type the next one."_s);
        QCOMPARE(books.codes->sessions(), 0);
    }

    void aKvmWhoseCertificateIsWithdrawnIsRefusedBeforeACodeIsAskedOrSent()
    {
        // It answered a moment ago, and its card asks for a code: from the moment the certificate is known to be
        // withdrawn the card says that instead, and not when the KVM is due to be asked again whether it is there.
        Withdrawn one;
        const Books books;
        KvmdDevice::Pace pace = quick(books);
        pace.stillThereEveryMs = 60'000;
        KvmdDevice device(askingForACode(one.kvm), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).errorCode, u"code_needed"_s);
        QVERIFY(one.isLearnt());
        const qsizetype heard = one.kvm.stand->asked.size();
        const QString withdrawn = QString::fromUtf8(core::kvm::revokedSentence);
        core::Status status = lookedAt(device);
        QCOMPARE(status.state, u"error"_s);
        QCOMPARE(status.errorCode, u"cert_invalid"_s);
        QCOMPARE(status.errorMessage, withdrawn);
        // A code that is typed all the same, in a box that was open: it does not go, and counts as none.
        for (int again = 0; again < 6; ++again) {
            const base::Result<void> came = typed(device);
            QCOMPARE(codeOf(came), u"cert_invalid"_s);
            QCOMPARE(sentenceOf(came), withdrawn);
        }
        QCOMPARE(books.codes->waitLeftMs(KvmdCodes::what(one.kvm.where().address, u"admin", u"secret", false, {})), 0);
        // One that is met with it from the start (a program's, a box's that adds or changes a KVM) never says that a
        // code is needed.
        KvmdDevice other(askingForACode(one.kvm), u"secret"_s, pace);
        const auto who = answerTo<KvmdDevice::Identity>([&](auto done) { other.identify(std::move(done)); });
        QVERIFY(!who);
        QCOMPARE(who.error().code, std::string("cert_invalid"));
        QCOMPARE(QString::fromStdString(who.error().message), withdrawn);
        KvmdDevice third(askingForACode(one.kvm), u"secret"_s, pace);
        status = lookedAt(third);
        QCOMPARE(status.errorCode, u"cert_invalid"_s);
        // Nothing reached it since: no code, no password, and not a question.
        QCOMPARE(one.kvm.stand->asked.size(), heard);
        QCOMPARE(one.kvm.signIns, 0);
        QVERIFY(heardNothingButWhetherItIsThere(one.kvm));
    }

    void oneThatIsSignedInToKeepsItsSessionWhileItsCertificateIsWithdrawn()
    {
        // Refused for its certificate, and not for a session: nobody is asked for a code, and the session goes nowhere.
        Withdrawn one;
        const Books books;
        KvmdDevice device(askingForACode(one.kvm), u"secret"_s, quick(books));
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QVERIFY(one.isLearnt());
        const qsizetype heard = one.kvm.stand->asked.size();
        const core::Status status = lookedAt(device);
        QCOMPARE(status.errorCode, u"cert_invalid"_s);
        QCOMPARE(codeOf(typed(device)), u"cert_invalid"_s);
        QCOMPARE(one.kvm.stand->asked.size(), heard);
        QCOMPARE(books.codes->sessions(), 1);
    }

    void aCodeThatIsOutAsItsKvmsCertificateIsWithdrawnHasItsAnswer()
    {
        // It went before anybody knew: what the KVM says to it is heard, so that it is counted, or its session kept, as
        // it is; and it is not said that it was not sent. That the KVM said something so late asks nobody for the next.
        Withdrawn one;
        const Books books;
        KvmdDevice::Pace pace = quick(books);
        pace.stillThereEveryMs = 60'000;
        KvmdDevice device(askingForACode(one.kvm), u"secret"_s, pace);
        QCOMPARE(lookedAt(device).errorCode, u"code_needed"_s);
        one.kvm.signInAfterMs = 1500;
        std::optional<base::Result<void>> came;
        device.signInWithCode(u"222222"_s, [&came](base::Result<void> said) { came = std::move(said); });
        QTRY_COMPARE_WITH_TIMEOUT(one.kvm.signIns, 1, 30'000);
        QVERIFY(one.isLearnt());
        QVERIFY(!came.has_value());
        QTRY_VERIFY_WITH_TIMEOUT(came.has_value(), 30'000);
        QCOMPARE(codeOf(*came), u"code_refused"_s);
        QCOMPARE(lookedAt(device).errorCode, u"cert_invalid"_s);
        QCOMPARE(lookedAt(device).errorCode, u"cert_invalid"_s);
        QCOMPARE(one.kvm.signIns, 1);
    }

    void aCodeThatHadNotGoneAsItsKvmWasLetGoOfDoesNotGo()
    {
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        std::optional<base::Result<void>> came;
        device.signInWithCode(u"123456"_s, [&came](base::Result<void> said) { came = std::move(said); });
        device.forgetTheSession();
        QTRY_VERIFY_WITH_TIMEOUT(came.has_value(), 30'000);
        QCOMPARE(codeOf(*came), u"machine_changed"_s);
        QCOMPARE(kvm.signIns, 0);
    }

    void oneCodeAtATimeAndTheSecondIsAPlainYes()
    {
        // Rule 8.
        MadeUpKvm kvm;
        set(kvm);
        kvm.signInAfterMs = 300;
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        KvmdDevice another(askingForACode(kvm), u"secret"_s, quick(books));
        std::optional<base::Result<void>> first;
        device.signInWithCode(u"123456"_s, [&first](base::Result<void> came) { first = std::move(came); });
        for (KvmdDevice* const one : {&device, &another}) {
            const base::Result<void> second = typed(*one, u"222222"_s);
            QCOMPARE(codeOf(second), u"busy"_s);
            QCOMPARE(sentenceOf(second),
                     u"Another code is being tried on this KVM at this moment. Wait for it to finish."_s);
        }
        QTRY_VERIFY_WITH_TIMEOUT(first.has_value(), 30'000);
        QCOMPARE(codeOf(*first), u"yes"_s);
        // Whoever answers second: yes, and the code is not sent (it would be refused).
        QCOMPARE(codeOf(typed(device, u"222222"_s)), u"yes"_s);
        QCOMPARE(codeOf(typed(another, u"333333"_s)), u"yes"_s);
        QCOMPARE(kvm.signIns, 1);
    }

    void aCodeIsNotSpentOnAKvmThatCannotTakeIt()
    {
        // Rule 10.
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        kvm.first.insert("/api/auth/check"_ba, {Answered(502, "<html>502</html>"_ba, "text/html"_ba)});
        const base::Result<void> notReady = typed(device);
        QCOMPARE(codeOf(notReady), u"bad_response"_s);
        QCOMPARE(sentenceOf(notReady), u"The KVM is not ready to sign qKVM in (HTTP 502). The code was not sent."_s);
        QCOMPARE(kvm.signIns, 0);
        // A plain address that sends everybody on to HTTPS.
        kvm.httpsAt = u"https://127.0.0.1:8443"_s;
        QCOMPARE(codeOf(typed(device)), u"https_only"_s);
        kvm.httpsAt.clear();
        // What answers is no kvmd, over plain HTTP.
        kvm.first.insert("/api/auth/check"_ba, {Answered(200, "<html>hello</html>"_ba, "text/html"_ba)});
        QVERIFY(!typed(device).ok());
        QCOMPARE(kvm.signIns, 0);
        for (const Asked& one : kvm.stand->asked) {
            QVERIFY(!one.body.contains("secret") && !one.body.contains("123456"));
        }
        // None of these counts as one that was not taken.
        for (int one = 0; one < 5; ++one) {
            kvm.first.insert("/api/auth/check"_ba, {Answered(502, "<html>502</html>"_ba, "text/html"_ba)});
            QCOMPARE(codeOf(typed(device)), u"bad_response"_s);
        }
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
        QCOMPARE(kvm.signIns, 1);
        // Nobody there.
        const core::testing::NobodyThere nobody;
        KvmdDevice::Where nowhere;
        nowhere.address = QUrl(nobody.address());
        nowhere.twoFactor = true;
        KvmdDevice away(nowhere, u"secret"_s, quick(books));
        QCOMPARE(codeOf(typed(away)), u"unreachable"_s);
        QVERIFY(!books.codes->against(KvmdCodes::what(nowhere.address, u"admin"_s, u"secret"_s, false, {})));
    }

    void aCodeThatNeverLeftDoesNotCount()
    {
        // Rule 7. Over plain HTTP, a KVM that closes its line after every answer: there is none the code may go on.
        MadeUpKvm kvm;
        set(kvm);
        kvm.keepsItsChecksLine = false;
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        for (int one = 0; one < 6; ++one) {
            const base::Result<void> came = typed(device);
            QCOMPARE(codeOf(came), u"no_sign_in"_s);
            QVERIFY2(sentenceOf(came).contains(u"closes the connection after every answer"_s),
                     qPrintable(sentenceOf(came)));
        }
        QCOMPARE(kvm.signIns, 0);
        QVERIFY(heardNothingButWhetherItIsThere(kvm));
        kvm.keepsItsChecksLine = true;
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
        QCOMPARE(kvm.signIns, 1);
    }

    void aCodeWhoseDriverIsLetGoOfWhileItsLineIsMadeIsNotSpent()
    {
        // Rule 7, over HTTPS, where a line made for it is agreed on first: the KVM is slow to let it in, and whoever
        // typed it has gone by then (a-6 of the recheck of 0.6.0: it went once that line was let in, seconds later).
        // Six times, where five that were not taken would hold the next one back.
        MadeUpKvm kvm(tls("first"));
        set(kvm);
        const Books books;
        KvmdDevice::Where where = askingForACode(kvm);
        where.knownByCertificate = true;
        where.certificate = StandIn::certificateIn(tls("first").certificateFile).digest(QCryptographicHash::Sha256);
        core::testing::LateToLetIn* const door = kvm.stand->door();
        kvm.stand->beforeAnswer = [&kvm, door] {
            door->holdsThem = kvm.stand->asked.constLast().path == "/api/auth/check";
        };
        for (int one = 0; one < 6; ++one) {
            auto device = std::make_unique<KvmdDevice>(where, u"secret"_s, quick(books));
            std::optional<base::Result<void>> came;
            device->signInWithCode(u"123456"_s, [&came](base::Result<void> said) { came = std::move(said); });
            const qsizetype before = door->atTheDoor();
            QVERIFY(core::testing::turnUntil([&] { return door->atTheDoor() > before || came.has_value(); }, 30'000));
            QVERIFY2(!came.has_value(), qPrintable(sentenceOf(came.value_or(base::Result<void>{}))));
            device.reset();
            // (There and then, and the one after it is not held up: its line waits at the door for good.)
            QVERIFY(core::testing::turnUntil([&] { return came.has_value(); }, 30'000));
            QCOMPARE(codeOf(*came), u"machine_changed"_s);
            QVERIFY(sentenceOf(*came).contains(u"The code was not sent."_s));
            door->holdsThem = false;
        }
        door->letThemIn();
        QVERIFY(core::testing::turnUntil([&] { return door->callersThere() == 0; }, 30'000));
        QCOMPARE(kvm.signIns, 0);
        kvm.stand->beforeAnswer = {};
        KvmdDevice device(where, u"secret"_s, quick(books));
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
        QCOMPARE(kvm.signIns, 1);
    }

    void aSessionIsKeptAndNotSentToAnAddressThatSendsEverybodyOn()
    {
        // Rule 9, and the contract's word on a plain address that begins to redirect.
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        kvm.httpsAt = u"https://127.0.0.1:8443"_s;
        QCOMPARE(lookedAt(device).errorCode, u"https_only"_s);
        const qsizetype asked = kvm.stand->asked.size();
        for (int one = 0; one < 3; ++one) {
            QTest::qWait(350); // (past Pace::signInRetryMs: asked again whether kvmd answers there)
            QCOMPARE(lookedAt(device).errorCode, u"https_only"_s);
        }
        QVERIFY(kvm.stand->asked.size() > asked);
        for (qsizetype one = asked; one < kvm.stand->asked.size(); ++one) {
            QVERIFY(!kvm.stand->asked.at(one).headers.contains("cookie"));
        }
        // kvmd answers there again: under the session that was kept.
        kvm.httpsAt.clear();
        QTest::qWait(350);
        QTRY_COMPARE_WITH_TIMEOUT(lookedAt(device).state, u"online"_s, 20'000);
        QCOMPARE(kvm.signIns, 1);
    }

    void aDriverLetGoOfWhileItsCodeIsOutLeavesItsSession()
    {
        // An edit of the name while somebody signs in: the code went once, and what it brought is not lost.
        MadeUpKvm kvm;
        set(kvm);
        kvm.signInAfterMs = 300;
        const Books books;
        auto device = std::make_unique<KvmdDevice>(askingForACode(kvm), u"secret"_s, quick(books));
        std::optional<base::Result<void>> came;
        device->signInWithCode(u"123456"_s, [&came](base::Result<void> said) { came = std::move(said); });
        QTRY_COMPARE_WITH_TIMEOUT(kvm.signIns, 1, 30'000);
        device.reset();
        KvmdDevice next(askingForACode(kvm), u"secret"_s, quick(books));
        QCOMPARE(codeOf(typed(next, u"222222"_s)), u"busy"_s);
        QTRY_VERIFY_WITH_TIMEOUT(came.has_value(), 30'000);
        QCOMPARE(codeOf(*came), u"yes"_s);
        QCOMPARE(lookedAt(next).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
    }

    void aDriverLetGoOfBeforeItsCodeWentSendsNone()
    {
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        auto device = std::make_unique<KvmdDevice>(askingForACode(kvm), u"secret"_s, quick(books));
        std::optional<base::Result<void>> came;
        device->signInWithCode(u"123456"_s, [&came](base::Result<void> said) { came = std::move(said); });
        device.reset();
        QTRY_VERIFY_WITH_TIMEOUT(came.has_value(), 30'000);
        QCOMPARE(codeOf(*came), u"machine_changed"_s);
        // (And the next one is not held up by it.)
        KvmdDevice next(askingForACode(kvm), u"secret"_s, quick(books));
        QCOMPARE(codeOf(typed(next)), u"yes"_s);
        QCOMPARE(kvm.signedInAs, QStringList{u"admin:secret123456"_s});
    }

    void aStreamRefusedUnderASessionThatHoldsThrowsItNotAway()
    {
        // Rule 4, of the places that keep a session of their own: the stream of pictures, and keyboard and mouse.
        MadeUpKvm kvm;
        set(kvm);
        const Books books;
        KvmdDevice device(askingForACode(kvm), u"secret"_s, quick(books));
        QCOMPARE(codeOf(typed(device)), u"yes"_s);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        kvm.instead.insert("/streamer/stream"_ba, refusal(403, u"ForbiddenError"_s));
        QString code;
        const std::unique_ptr<core::KvmdStream> stream = device.watch();
        connect(stream.get(), &core::KvmdStream::ended, this, [&code](const QString& why) { code = why; });
        QTRY_COMPARE_WITH_TIMEOUT(code, u"not_allowed"_s, 20'000);
        QVERIFY(!device.passWasRefused("pass1"_ba).has_value());
        QTRY_VERIFY_WITH_TIMEOUT(device.passWasRefused("pass1"_ba).has_value(), 20'000);
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
        // Ended by the KVM, the stream says what is needed.
        kvm.instead.clear();
        kvm.forgetsEverySession();
        QTest::qWait(350);
        code.clear();
        const std::unique_ptr<core::KvmdStream> next = device.watch();
        connect(next.get(), &core::KvmdStream::ended, this, [&code](const QString& why) { code = why; });
        QTRY_COMPARE_WITH_TIMEOUT(code, u"code_needed"_s, 20'000);
        QCOMPARE(kvm.signIns, 1);
    }

    void aSignInThatIsGoneIsNotToldWhatItsCodeCameTo_data()
    {
        QTest::addColumn<bool>("atOnce");
        QTest::addColumn<QString>("answer"); // empty: gone before the code went
        QTest::newRow("ended at once, before its code went") << true << QString();
        QTest::newRow("ended a turn later, before its code went") << false << QString();
        QTest::newRow("ended at once, and the KVM says no") << true << u"no"_s;
        QTest::newRow("ended a turn later, and the KVM says no") << false << u"no"_s;
        QTest::newRow("ended at once, and the KVM never answers") << true << u"never"_s;
        // (The yes last: what went on with a sign-in that is gone ended the program there, and the rows after it.)
        QTest::newRow("ended at once, and the KVM says yes") << true << u"yes"_s;
        QTest::newRow("ended a turn later, and the KVM says yes") << false << u"yes"_s;
    }
    void aSignInThatIsGoneIsNotToldWhatItsCodeCameTo()
    {
        // OneSignIn's word: `done` is told exactly once, unless it is gone by then. A code is heard out whatever
        // becomes of its driver (its session is held for whoever is made next), but nobody is told of it by a sign-in
        // that is gone: whoever asked may be gone with it, and there is nothing left to go on with (review a of 0.6.0,
        // a-1).
        QFETCH(const bool, atOnce);
        QFETCH(const QString, answer);
        const auto linesLeftToTheProgram = [] {
            const QCoreApplication* const program = QCoreApplication::instance();
            return program->findChildren<core::DeviceAsker*>(Qt::FindDirectChildrenOnly).size();
        };
        QTRY_COMPARE_WITH_TIMEOUT(linesLeftToTheProgram(), 0, 60'000); // (of a case before this one)
        const Books books;
        KvmdDevice::Pace pace = quick(books);
        if (answer == u"never"_s) {
            pace.quietMs = 3000; // (a sign-in waits two and a half times that)
        }
        const auto holds = std::make_shared<std::atomic<bool>>(true);
        MadeUpKvm kvm;
        set(kvm);
        kvm.passes.insert("pass1"_ba);
        if (answer.isEmpty()) {
            Answered check = refusal(401, u"UnauthorizedError"_s);
            check.held = holds;
            kvm.first["/api/auth/check"_ba].append(check);
        } else {
            Answered said = answer == u"yes"_s ? good({{u"token"_s, u"pass1"_s}}) : refusal(403, u"ForbiddenError"_s);
            said.never = answer == u"never"_s;
            said.held = holds;
            kvm.signInAnswers.append(said);
        }

        core::OneSignIn::Where where;
        where.address = kvm.address();
        where.twoFactor = true;
        base::Result<std::unique_ptr<core::OneSignIn>> made =
            core::OneSignIn::of(u"kvmd"_s, where, u"secret"_s, core::DriverPaces::alike(pace), {});
        QVERIFY(made.ok());
        std::unique_ptr<core::OneSignIn> signIn = std::move(made).value();
        QString code = QString::number(123456);
        signIn->withCode(core::SecretText::takenFrom(code));
        const auto told = std::make_shared<int>(0);
        signIn->identify([told](const base::Result<core::OneSignIn::Said>& /*who*/) { ++*told; });
        // As far as it is to come: the question before the code is with the KVM, or the code is.
        if (answer.isEmpty()) {
            QTRY_COMPARE_WITH_TIMEOUT(kvm.asked("/api/auth/check"_ba), 1, 30'000);
        } else {
            QTRY_COMPARE_WITH_TIMEOUT(kvm.signedInAs.size(), 1, 30'000);
        }
        QCOMPARE(*told, 0);

        // And gone, as with the change it was made for (its window is closed), or as whoever gives it up lets it go.
        const QPointer<core::OneSignIn> there(signIn.get());
        if (atOnce) {
            signIn.reset();
        } else {
            signIn.release()->deleteLater();
        }
        QTRY_VERIFY_WITH_TIMEOUT(there == nullptr, 30'000);
        if (!answer.isEmpty()) {
            // The code that went is heard out, on a line that is the program's now.
            QCOMPARE(linesLeftToTheProgram(), 1);
        }
        const qsizetype asked = kvm.stand->asked.size();
        holds->store(false);
        // (The line goes as its answer is told, or its time is up: once it has gone, whoever was to be told was.)
        QTRY_COMPARE_WITH_TIMEOUT(linesLeftToTheProgram(), 0, 30'000);
        QTest::qWait(50); // (one whose code did not go is told of a turn or two later)
        QVERIFY2(*told == 0, "a sign-in that is gone told what its code came to");
        // Nothing more went to the KVM for it; and what the KVM said is held all the same, or that nothing went.
        QCOMPARE(kvm.stand->asked.size(), asked);
        QCOMPARE(kvm.signedInAs.size(), answer.isEmpty() ? 0 : 1);
        QCOMPARE(books.codes->session(KvmdCodes::what(kvm.address(), u"admin"_s, u"secret"_s, false, {})),
                 answer == u"yes"_s ? "pass1"_ba : QByteArray());
    }

    void aKvmWithoutTheSwitchIsSignedInToAsBefore()
    {
        // The switch off: the password alone, a session signed in for anew by itself, and no code is taken for it.
        // One whose password is refused says what else it may be (a KVM never says that it wants a code).
        MadeUpKvm kvm;
        const Books books;
        KvmdDevice device(kvm.where(), u"secret"_s, quick(books));
        QCOMPARE(lookedAt(device).state, u"online"_s);
        kvm.forgetsEverySession();
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QCOMPARE(kvm.signedInAs, (QStringList{u"admin:secret"_s, u"admin:secret"_s}));
        const base::Result<void> none = typed(device);
        QCOMPARE(codeOf(none), u"not_offered"_s);
        QCOMPARE(sentenceOf(none), u"This KVM is not set to ask for a two-factor code."_s);
        QCOMPARE(kvm.signIns, 2);
        MadeUpKvm asks;
        set(asks);
        KvmdDevice unsaid(asks.where(), u"secret"_s, quick(books));
        const core::Status status = lookedAt(unsaid);
        QCOMPARE(status.errorCode, u"auth_failed"_s);
        QCOMPARE(
            status.errorMessage,
            u"Login rejected - check the username and password, and whether this KVM asks for a two-factor code"_s);
    }
};

QTEST_GUILESS_MAIN(TestKvmdTwoFactor)
#include "test_kvmd_two_factor.moc"
