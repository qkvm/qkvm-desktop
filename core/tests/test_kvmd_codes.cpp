#include <limits>
#include <type_traits>

#include <QObject>
#include <QTest>
#include <QUrl>

#include <qkvm/core/kvmd_codes.h>

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::KvmdCodes;

namespace {

constexpr qint64 aMinute = 60'000;

// On a clock of the test's own.
struct Kept {
    qint64 nowMs = 1'000'000;
    KvmdCodes codes{[this] { return nowMs; }};
};

const QUrl pi(u"https://192.0.2.20"_s);
const QUrl another(u"https://192.0.2.21"_s);
const QByteArray certificate(32, 'c');
const QByteArray anotherCertificate(32, 'd');

KvmdCodes::SignIn of(const QUrl& address = pi, const QString& user = u"admin"_s, const QString& password = u"secret"_s,
                     bool known = true, const QByteArray& shown = certificate)
{
    return KvmdCodes::what(address, user, password, known, shown);
}

// Why no code may go to that KVM just now; "none" where one may.
base::Error against(const Kept& kept)
{
    return kept.codes.against(of()).value_or(base::Error{"none", ""});
}

static_assert(!std::is_copy_constructible_v<KvmdCodes> && !std::is_copy_assignable_v<KvmdCodes>);

} // namespace

// What is kept in memory of the KVMs that ask for a two-factor code (API-CHANGES-0.6.0.md, "pikvm2fa", rules 3, 7, 8).
class TestKvmdCodes : public QObject {
    Q_OBJECT

private slots:
    void aSessionBelongsToOneSignInAndToNoOther()
    {
        // Rule 3: address, user name, password, how the certificate is checked, and the certificate.
        Kept kept;
        kept.codes.began(of(), "pass1"_ba, kept.codes.goesOut(of()));
        QCOMPARE(kept.codes.session(of()), "pass1"_ba);
        QVERIFY(kept.codes.session(of(QUrl(u"https://192.0.2.21"_s))).isEmpty());
        QVERIFY(kept.codes.session(of(pi, u"qkvm"_s)).isEmpty());
        QVERIFY(kept.codes.session(of(pi, u"admin"_s, u"other"_s)).isEmpty());
        QVERIFY(kept.codes.session(of(pi, u"admin"_s, u"secret"_s, false)).isEmpty());
        QVERIFY(kept.codes.session(of(pi, u"admin"_s, u"secret"_s, true, QByteArray(32, 'd'))).isEmpty());
        QCOMPARE(kept.codes.sessions(), 1);
        // (And nothing of the password is in what it is known by.)
        QVERIFY(!of().session.contains("secret"));
        QVERIFY(!of().place.contains("secret"));
    }

    void aSessionIsOverOnlyWhereItIsTheOneHeld()
    {
        Kept kept;
        kept.codes.began(of(), "pass1"_ba, kept.codes.goesOut(of()));
        QVERIFY(!kept.codes.wasEnded(of()));
        kept.codes.over(of(), "older"_ba);
        QCOMPARE(kept.codes.session(of()), "pass1"_ba);
        kept.codes.over(of(), "pass1"_ba);
        QVERIFY(kept.codes.session(of()).isEmpty());
        QVERIFY(kept.codes.wasEnded(of()));
        // A new one: that the last was ended is said no more.
        kept.codes.began(of(), "pass2"_ba, kept.codes.goesOut(of()));
        QVERIFY(!kept.codes.wasEnded(of()));
        // Forgotten, as where its KVM is taken off the wall: there was none, for all that is known.
        kept.codes.forget(of());
        QVERIFY(kept.codes.session(of()).isEmpty());
        QVERIFY(!kept.codes.wasEnded(of()));
    }

    void aSessionOutlivesItsDriversForAWhile()
    {
        Kept kept;
        kept.codes.use(of());
        kept.codes.began(of(), "pass1"_ba, kept.codes.goesOut(of()));
        kept.nowMs += qint64{24} * 60 * aMinute;
        kept.codes.use(of(pi, u"another"_s)); // (whatever is done with it tidies)
        QCOMPARE(kept.codes.session(of()), "pass1"_ba);
        kept.codes.useNoMore(of());
        kept.nowMs += KvmdCodes::keptUnusedMs - 1;
        kept.codes.use(of(pi, u"another"_s));
        QCOMPARE(kept.codes.session(of()), "pass1"_ba);
        ++kept.nowMs;
        kept.codes.use(of(pi, u"another"_s));
        QVERIFY(kept.codes.session(of()).isEmpty());
        QCOMPARE(kept.codes.sessions(), 0);
    }

    void fiveCodesNotTakenHoldTheNextBackUntilTheOldestIsTenMinutesOld()
    {
        // Rule 7.
        Kept kept;
        for (int one = 0; one < 5; ++one) {
            QVERIFY(!kept.codes.against(of()));
            kept.codes.goesOut(of());
            kept.nowMs += aMinute;
        }
        QCOMPARE(against(kept).code, std::string("rate_limited"));
        QCOMPARE(QString::fromStdString(against(kept).message),
                 u"Five codes typed for this KVM were not taken within ten minutes. No more are sent for 5 minutes, so "
                 "that it does not lock qKVM out."_s);
        QCOMPARE(kept.codes.waitLeftMs(of()), 5 * aMinute);
        // Whatever password and certificate, and whoever signs in: the count is the address's.
        QVERIFY(kept.codes.against(of(pi, u"admin"_s, u"other"_s, false)).has_value());
        QVERIFY(kept.codes.against(of(pi, u"qkvm"_s)).has_value());
        QVERIFY(!kept.codes.against(of(another, u"admin"_s, u"secret"_s, true, anotherCertificate)).has_value());
        // It outlives the KVM's being taken off the wall.
        kept.codes.forget(of());
        QVERIFY(kept.codes.against(of()).has_value());
        kept.nowMs += 5 * aMinute - 1;
        QVERIFY(QString::fromStdString(against(kept).message).contains(u"for 1 minute,"_s));
        ++kept.nowMs;
        QVERIFY(!kept.codes.against(of()).has_value());
        // One more that is not taken, and the next is held back until the second is ten minutes old.
        kept.codes.goesOut(of());
        QCOMPARE(kept.codes.waitLeftMs(of()), aMinute);
    }

    void codesAreCountedForTheAddressAskedAndForNothingElse()
    {
        // Rule 7, as it stands since the web's last change of it: one certificate says nothing of which KVM it is. Two
        // behind one front door show the same, and codes typed for one of them held up the other.
        Kept kept;
        for (int one = 0; one < 5; ++one) {
            kept.codes.goesOut(of());
        }
        kept.codes.comeBackIn(of(), 300'000);
        QCOMPARE(kept.codes.waitLeftMs(of()), 10 * aMinute);
        QVERIFY(!kept.codes.against(of(another)).has_value());
        // The same host and port however they are written, whoever signs in there, and however its certificate is
        // checked.
        for (const QString& same :
             {u"https://192.0.2.20:443"_s, u"https://192.0.2.20/"_s, u"http://192.0.2.20:443"_s}) {
            const KvmdCodes::SignIn otherwise = of(QUrl(same), u"qkvm"_s, u"other"_s, false, {});
            QVERIFY2(kept.codes.against(otherwise).has_value(), qPrintable(same));
        }
        for (const QString& other : {u"https://192.0.2.20:8443"_s, u"http://192.0.2.20"_s}) {
            QVERIFY2(!kept.codes.against(of(QUrl(other))).has_value(), qPrintable(other));
        }
        for (const QString& name : {u"https://kvm.lan"_s, u"https://KVM.lan."_s, u"HTTPS://kvm.LAN:443/"_s}) {
            QCOMPARE(KvmdCodes::placeOf(QUrl(name)), "kvm.lan:443"_ba);
        }
        // One that is taken: the KVM there takes sign-ins again, whatever it said of when to come back. Of another
        // address it says nothing.
        kept.codes.comeBackIn(of(), 1'200'000);
        kept.codes.comeBackIn(of(another), 300'000);
        kept.codes.began(of(another), "pass1"_ba, kept.codes.goesOut(of(another)));
        QVERIFY(!kept.codes.against(of(another)).has_value());
        QCOMPARE(kept.codes.waitLeftMs(of()), 20 * aMinute);
        kept.codes.began(of(), "pass2"_ba, kept.codes.goesOut(of()));
        QCOMPARE(kept.codes.waitLeftMs(of()), 10 * aMinute); // (the five that were not taken)
    }

    void theCountOfACardComesAlongToItsNewAddress()
    {
        // Three that were not taken where it was, a second apart, and one where it goes to.
        Kept kept;
        const QByteArray here = KvmdCodes::placeOf(pi);
        const QByteArray there = KvmdCodes::placeOf(another);
        const qint64 began = kept.nowMs;
        for (int one = 0; one < 4; ++one) {
            kept.codes.goesOut(one < 3 ? of() : of(another));
            kept.nowMs += 1000;
        }
        // (A code typed with the edit is weighed with what would come along, before it does.)
        QVERIFY(!kept.codes.against(of(another), here).has_value());
        kept.codes.moved(here, there);
        QCOMPARE(kept.codes.waitLeftMs(of(another)), 0);
        kept.codes.goesOut(of(another));
        QCOMPARE(kept.codes.waitLeftMs(of(another)), began + 10 * aMinute - kept.nowMs);
        QCOMPARE(kept.codes.waitLeftMs(of()), 0);
        // There and back again: each counts once at an address, and what went to the first counts there still.
        kept.codes.moved(there, here);
        QCOMPARE(kept.codes.waitLeftMs(of()), kept.codes.waitLeftMs(of(another)));
        QVERIFY(kept.codes.waitLeftMs(of()) > 0);
        kept.codes.moved(here, there);
        kept.nowMs = began + 1000 + 10 * aMinute; // (two of the five are too old by now)
        QCOMPARE(kept.codes.waitLeftMs(of()), 0);
        QCOMPARE(kept.codes.waitLeftMs(of(another)), 0);
        kept.codes.goesOut(of());
        kept.codes.goesOut(of());
        QCOMPARE(kept.codes.waitLeftMs(of()), 1000);
        QCOMPARE(kept.codes.waitLeftMs(of(another)), 0);
        // What the KVM said itself of when to come back does not: that is the word of what answers at that address.
        Kept said;
        said.codes.comeBackIn(of(), 90'000);
        QVERIFY(!said.codes.against(of(another), here).has_value());
        said.codes.moved(here, there);
        QCOMPARE(said.codes.waitLeftMs(of(another)), 0);
        QCOMPARE(said.codes.waitLeftMs(of()), 90'000);
    }

    void theCountComesAlongAlsoWhereTheNewAddressTookACode()
    {
        Kept kept;
        const QByteArray here = KvmdCodes::placeOf(pi);
        const QByteArray there = KvmdCodes::placeOf(another);
        for (int one = 0; one < 4; ++one) {
            kept.codes.goesOut(of());
        }
        // The one typed with the edit goes to the new address, and is taken.
        QVERIFY(!kept.codes.against(of(another), here).has_value());
        kept.codes.began(of(another), "pass1"_ba, kept.codes.goesOut(of(another)));
        kept.codes.moved(here, there);
        QVERIFY(!kept.codes.against(of(another)).has_value());
        kept.codes.goesOut(of(another));
        QCOMPARE(kept.codes.waitLeftMs(of(another)), 10 * aMinute);
        QCOMPARE(kept.codes.waitLeftMs(of()), 0);
    }

    void aCodeThatIsTakenIsNotCountedAndClearsNothing()
    {
        // Rule 7: a Comet's own count of ten in ten minutes forgets nothing for a sign-in that went well. Four that
        // were not taken, one that was, four that were not, one that was, two that were not: ten there, and never five
        // here, where a code that was taken cleared the count.
        Kept kept;
        int notTaken = 0;
        for (const bool taken : {false, false, false, false, true, false, false, false, false, true, false, false}) {
            if (kept.codes.against(of())) {
                break;
            }
            const quint64 number = kept.codes.goesOut(of());
            if (taken) {
                kept.codes.began(of(), "pass"_ba, number);
            } else {
                ++notTaken;
            }
            kept.nowMs += 10'000;
        }
        QCOMPARE(notTaken, KvmdCodes::mostNotTaken);
        QCOMPARE(against(kept).code, std::string("rate_limited"));
        // Six went, ten seconds apart: the first of the five is a minute old, and nothing but its age lets the next go.
        QCOMPARE(kept.codes.waitLeftMs(of()), 9 * aMinute);
        kept.nowMs += 9 * aMinute;
        QVERIFY(!kept.codes.against(of()).has_value());
    }

    void oneThatNeverWentIsNotCounted()
    {
        Kept kept;
        for (int one = 0; one < 4; ++one) {
            kept.codes.goesOut(of());
        }
        const quint64 fifth = kept.codes.goesOut(of());
        QVERIFY(kept.codes.against(of()).has_value());
        kept.codes.neverWent(fifth);
        QVERIFY(!kept.codes.against(of()).has_value());
        kept.codes.goesOut(of());
        QVERIFY(kept.codes.against(of()).has_value());
    }

    void aKvmThatSaysWhenToComeBackIsSentNoneUntilThen_data()
    {
        QTest::addColumn<qint64>("saidMs");
        QTest::addColumn<qint64>("waitsMs");
        QTest::addColumn<QString>("minutes");
        QTest::newRow("a minute and a half") << 90'000LL << 90'000LL << u"2 minutes"_s;
        QTest::newRow("a day: an hour at the most") << 86'400'000LL << 60 * aMinute << u"60 minutes"_s;
        QTest::newRow("the largest there is") << std::numeric_limits<qint64>::max() << 60 * aMinute << u"60 minutes"_s;
        QTest::newRow("the smallest there is") << std::numeric_limits<qint64>::min() << 10 * aMinute << u"10 minutes"_s;
        QTest::newRow("a moment: a second at the least") << 1LL << 1000LL << u"1 minute"_s;
        QTest::newRow("nothing said: ten minutes") << 0LL << 10 * aMinute << u"10 minutes"_s;
        QTest::newRow("no time at all: ten minutes") << -5LL << 10 * aMinute << u"10 minutes"_s;
    }
    void aKvmThatSaysWhenToComeBackIsSentNoneUntilThen()
    {
        QFETCH(const qint64, saidMs);
        QFETCH(const qint64, waitsMs);
        QFETCH(const QString, minutes);
        Kept kept;
        kept.codes.comeBackIn(of(), saidMs == 0 ? std::nullopt : std::optional(saidMs));
        QCOMPARE(against(kept).code, std::string("no_sign_in"));
        QCOMPARE(QString::fromStdString(against(kept).message),
                 u"The KVM takes no sign-in from qKVM for %1: too many did not go through. No code is sent until "
                 "then."_s.arg(minutes));
        kept.nowMs += waitsMs - 1;
        QVERIFY(kept.codes.against(of()).has_value());
        ++kept.nowMs;
        QVERIFY(!kept.codes.against(of()).has_value());
    }

    void oneCodeAtATimeForOneKvm()
    {
        // Rule 8.
        Kept kept;
        QVERIFY(kept.codes.claim(of()));
        QVERIFY(!kept.codes.claim(of()));
        QVERIFY(!kept.codes.claim(of(pi, u"admin"_s, u"other"_s)));
        QVERIFY(!kept.codes.claim(of(pi, u"qkvm"_s)));
        QVERIFY(!kept.codes.claim(of(QUrl(u"https://192.0.2.20:443"_s))));
        QVERIFY(kept.codes.claim(of(another)));
        kept.codes.release(of());
        QVERIFY(kept.codes.claim(of()));
    }

    void aCodeIsSixDigitsWithItsBlanksLeftOut_data()
    {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("digits");
        QTest::newRow("six digits") << u"012345"_s << u"012345"_s;
        QTest::newRow("as an authenticator shows it") << u" 012 345\n"_s << u"012345"_s;
        QTest::newRow("nothing") << QString() << QString();
        QTest::newRow("five") << u"12345"_s << QString();
        QTest::newRow("seven") << u"1234567"_s << QString();
        QTest::newRow("a letter") << u"12345a"_s << QString();
        QTest::newRow("a dash") << u"123-456"_s << QString();
        QTest::newRow("digits of another script") << QString(6, QChar(0x0661)) << QString();
    }
    void aCodeIsSixDigitsWithItsBlanksLeftOut()
    {
        QFETCH(QString, typed);
        QFETCH(const QString, digits);
        QCOMPARE(KvmdCodes::digitsOf(typed), digits);
    }
};

QTEST_GUILESS_MAIN(TestKvmdCodes)
#include "test_kvmd_codes.moc"
