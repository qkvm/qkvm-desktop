#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QFile>
#include <QHash>
#include <QList>
#include <QSslCertificate>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QUrl>

#include <qkvm/core/certificate_revocation.h>
#include <qkvm/core/kvm_adding.h>
#include <qkvm/core/kvm_certificate.h>
#include <qkvm/core/kvm_editing.h>
#include <qkvm/core/kvmd_codes.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/settings.h>

#include "jetkvm_by_hand.h"
#include "made_up_kvm.h"
#include "memory_secrets.h"
#include "revocation_by_hand.h"
#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::KvmAdding;
using core::KvmEditing;
using core::LocalWall;
using core::OwnKvm;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::good;
using core::testing::MadeUpKvm;
using core::testing::MemorySecrets;
using core::testing::refusal;

namespace {

core::KvmdDevice::Pace quickDriver(const std::shared_ptr<core::KvmdCodes>& codes)
{
    core::KvmdDevice::Pace pace;
    pace.connectWithinMs = 10'000;
    pace.quietMs = 10'000;
    pace.transferMs = 10'000;
    pace.holdMs = 50;
    pace.longestHoldMs = 50;
    pace.refusedHoldMs = 300;
    pace.signInRetryMs = 300;
    pace.freshMs = -1; // (what is known is never fresh: every asking of the wall is a whole look, statusOf)
    pace.firstContactMs = 5000;
    pace.patienceMs = 5000;
    pace.stillThereEveryMs = 0;
    pace.pacing = std::make_shared<core::SignInPacing>();
    pace.codes = codes;
    return pace;
}

// This PC's own wall for one test, and the sessions and codes of one run of the program.
struct OwnWall {
    explicit OwnWall(const std::shared_ptr<QTemporaryDir>& at = std::make_shared<QTemporaryDir>(),
                     const std::shared_ptr<MemorySecrets>& kept = std::make_shared<MemorySecrets>())
        : folder(at), secrets(kept), settings(at->filePath(u"settings.json"_s)),
          wall(settings, *secrets, core::DriverPaces::alike(quickDriver(codes)))
    {}

    std::shared_ptr<QTemporaryDir> folder;
    std::shared_ptr<MemorySecrets> secrets;
    std::shared_ptr<core::KvmdCodes> codes = std::make_shared<core::KvmdCodes>();
    core::Settings settings;
    LocalWall wall;
};

} // namespace

// A KVM of this PC's own wall that asks for a two-factor code (OwnKvm::twoFactor): added, changed, taken off, asked for
// its code on its card, and found again after a restart. (What its driver does with a code: test_core_kvmd_two_factor.)
class TestLocalWallCodes : public QObject {
    Q_OBJECT

private:
    static void set(MadeUpKvm& kvm, const QString& code = u"123456"_s)
    {
        kvm.asksForACode = true;
        kvm.codes = {code};
    }
    static KvmAdding::Pace pace(const OwnWall& own)
    {
        KvmAdding::Pace pace;
        pace.probe.connectWithinMs = 10'000;
        pace.probe.quietMs = 10'000;
        pace.probe.withinMs = 20'000;
        pace.driver = quickDriver(own.codes);
        return pace;
    }
    template <typename Answer>
    static base::Result<Answer> answerTo(const std::function<void(std::function<void(base::Result<Answer>)>)>& ask)
    {
        auto answer = std::make_shared<std::optional<base::Result<Answer>>>();
        ask([answer](base::Result<Answer> came) { answer->emplace(std::move(came)); });
        if (!QTest::qWaitFor([&] { return answer->has_value(); }, 40'000)) {
            return base::Error{"never", "The call was never answered."};
        }
        return **answer;
    }
    static KvmAdding::Typed typedAt(const MadeUpKvm& kvm, const QString& code = {})
    {
        KvmAdding::Typed typed;
        typed.address = kvm.stand->address();
        typed.password = u"secret"_s;
        typed.name = u"Rack"_s;
        typed.twoFactor = true;
        typed.code = code;
        return typed;
    }
    static base::Result<KvmAdding::Added> add(OwnWall& own, const KvmAdding::Typed& typed)
    {
        KvmAdding adding(own.wall, pace(own));
        return answerTo<KvmAdding::Added>([&](auto done) { adding.add(typed, std::move(done)); });
    }
    static KvmEditing::Typed asItIs(const OwnWall& own)
    {
        const OwnKvm& kvm = own.wall.kvms().constFirst();
        KvmEditing::Typed typed;
        typed.name = kvm.name;
        typed.address = kvm.address;
        typed.user = kvm.user;
        typed.group = kvm.group;
        return typed;
    }
    // The code a change was refused with; "saved" where it was not.
    static QString change(OwnWall& own, const KvmEditing::Typed& typed)
    {
        KvmEditing editing(own.wall, pace(own));
        const auto came = answerTo<KvmEditing::Changed>([&](auto done) {
            editing.change(own.wall.kvms().constFirst().id, typed,
                           [done = std::move(done)](const KvmEditing::Outcome& outcome) { done(outcome.result); });
        });
        return codeOf(came, u"saved"_s);
    }
    template <typename Answer>
    static QString codeOf(const base::Result<Answer>& came, const QString& yes = u"yes"_s)
    {
        return came ? yes : QString::fromStdString(came.error().code);
    }
    static core::Status statusOf(OwnWall& own, const QString& id)
    {
        // (A whole look, begun now: askStatusAt's is over once its switch has said which input it shows.)
        const auto all =
            answerTo<QHash<QString, core::Status>>([&](auto done) { own.wall.askStatus(std::move(done)); });
        return all ? all.value().value(id) : core::Status{};
    }
    static QString firstId(const OwnWall& own) { return own.wall.kvms().constFirst().id; }
    static QString markOf(OwnWall& own)
    {
        const auto wall = answerTo<core::Wall>([&](auto done) { own.wall.askWall(std::move(done)); });
        return wall ? wall.value().machines.constFirst().ownMark : QString();
    }
    static QString typeCode(OwnWall& own, const QString& id, const QString& code, const QString& mark = {})
    {
        return codeOf(
            answerTo<void>([&](auto done) { own.wall.typeCode(id, code, QString(), mark, std::move(done)); }));
    }
    static bool sentNoPassword(const MadeUpKvm& kvm)
    {
        return std::ranges::none_of(kvm.stand->asked, [](const Asked& one) { return one.body.contains("secret"); });
    }

private slots:
    void initTestCase()
    {
        // (Windows' own TLS is chosen before anything else touches TLS: test_kvmd_device.)
        const core::KvmdDevice first(core::KvmdDevice::Where{}, QString());
    }

    void oneIsAddedWithItsCodeWhichIsKeptNowhere()
    {
        // One sign-in, by the box: the wall's own driver goes on under its session. (Signed in to again with the
        // password alone, or with the same code, it would be refused, or be a second use of a code.)
        MadeUpKvm kvm;
        set(kvm, u"481516"_s);
        OwnWall own;
        const base::Result<KvmAdding::Added> added = add(own, typedAt(kvm, u"481 516"_s));
        QCOMPARE(codeOf(added), u"yes"_s);
        QCOMPARE(kvm.signedInAs, QStringList{u"admin:secret481516"_s});
        QVERIFY(own.wall.kvms().constFirst().twoFactor);
        QCOMPARE(statusOf(own, added.value().id).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
        // Neither the code nor its session is in what is kept.
        QFile file(own.folder->filePath(u"settings.json"_s));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray kept = file.readAll();
        QVERIFY(kept.contains("\"two_factor\": true"));
        QVERIFY(!kept.contains("481516"));
        for (const QByteArray& secret : std::as_const(own.secrets->all)) {
            QVERIFY(secret.endsWith("secret"));
        }
    }

    void oneIsNotAddedWithoutACodeNorWithAWrongOne()
    {
        MadeUpKvm kvm;
        set(kvm);
        OwnWall own;
        const base::Result<KvmAdding::Added> none = add(own, typedAt(kvm));
        QCOMPARE(codeOf(none), u"code_needed"_s);
        QVERIFY(sentNoPassword(kvm));
        QCOMPARE(codeOf(add(own, typedAt(kvm, u"12345"_s))), u"invalid"_s);
        QVERIFY(sentNoPassword(kvm));
        QCOMPARE(codeOf(add(own, typedAt(kvm, u"222222"_s))), u"code_refused"_s);
        QCOMPARE(kvm.signIns, 1);
        QVERIFY(own.wall.kvms().isEmpty());
        // Without the switch it is told what it may be: a KVM never says that it wants a code.
        KvmAdding::Typed alone = typedAt(kvm);
        alone.twoFactor = false;
        const base::Result<KvmAdding::Added> refused = add(own, alone);
        QCOMPARE(codeOf(refused), u"auth_failed"_s);
        QVERIFY(refused.error().message.ends_with("whether this KVM asks for a two-factor code"));
    }

    void aNameCostsNoCodeAndAnotherSignInDoes()
    {
        MadeUpKvm kvm;
        set(kvm);
        OwnWall own;
        QCOMPARE(codeOf(add(own, typedAt(kvm, u"123456"_s))), u"yes"_s);
        const QString id = firstId(own);
        QCOMPARE(statusOf(own, id).state, u"online"_s);
        KvmEditing::Typed typed = asItIs(own);
        typed.name = u"Rack 2"_s;
        typed.group = u"Lab"_s;
        QCOMPARE(change(own, typed), u"saved"_s);
        QCOMPARE(statusOf(own, id).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
        // Its very password typed again: the same sign-in, whose session is held.
        typed.password = u"secret"_s;
        QCOMPARE(change(own, typed), u"saved"_s);
        QCOMPARE(statusOf(own, id).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
        // Another user name: a code is needed, and nothing is changed without one.
        typed = asItIs(own);
        typed.user = u"qkvm"_s;
        QCOMPARE(change(own, typed), u"code_needed"_s);
        QCOMPARE(own.wall.kvms().constFirst().user, u"admin"_s);
        QCOMPARE(statusOf(own, id).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
        kvm.user = u"qkvm"_s;
        kvm.codes = {u"654321"_s};
        typed.code = u"654321"_s;
        QCOMPARE(change(own, typed), u"saved"_s);
        QCOMPARE(kvm.signedInAs.constLast(), u"qkvm:secret654321"_s);
        QCOMPARE(statusOf(own, id).state, u"online"_s);
        QCOMPARE(kvm.signIns, 2);
        // The session of the sign-in it had is not held any more: back to that one, a code is needed.
        typed = asItIs(own);
        typed.user = u"admin"_s;
        QCOMPARE(change(own, typed), u"code_needed"_s);
        QCOMPARE(kvm.signIns, 2);
    }

    void theSwitchIsPutOnAndOffInItsBox()
    {
        // Two-factor login was switched on at the KVM: its password alone is refused, as its card says. Its box puts
        // the switch on, for which a code is needed; and off again, for which the password alone is tried.
        MadeUpKvm kvm;
        OwnWall own;
        KvmAdding::Typed plain = typedAt(kvm);
        plain.twoFactor = false;
        QCOMPARE(codeOf(add(own, plain)), u"yes"_s);
        const QString id = firstId(own);
        QCOMPARE(statusOf(own, id).state, u"online"_s);
        set(kvm);
        kvm.forgetsEverySession();
        QCOMPARE(statusOf(own, id).errorCode, u"auth_failed"_s);
        QCOMPARE(typeCode(own, id, u"123456"_s), u"not_offered"_s);
        const int signIns = kvm.signIns;
        KvmEditing::Typed typed = asItIs(own);
        typed.twoFactor = true;
        QCOMPARE(change(own, typed), u"code_needed"_s);
        QVERIFY(!own.wall.kvms().constFirst().twoFactor);
        QCOMPARE(kvm.signIns, signIns);
        typed.code = u"123456"_s;
        QCOMPARE(change(own, typed), u"saved"_s);
        QVERIFY(own.wall.kvms().constFirst().twoFactor);
        QCOMPARE(statusOf(own, id).state, u"online"_s);
        QCOMPARE(kvm.signIns, signIns + 1);
        // Left out, it stays as it is.
        QCOMPARE(change(own, asItIs(own)), u"saved"_s);
        QVERIFY(own.wall.kvms().constFirst().twoFactor);
        kvm.asksForACode = false;
        typed = asItIs(own);
        typed.twoFactor = false;
        QCOMPARE(change(own, typed), u"saved"_s);
        QVERIFY(!own.wall.kvms().constFirst().twoFactor);
        QCOMPARE(kvm.signedInAs.constLast(), u"admin:secret"_s);
    }

    void aCodeTypedInItsBoxAloneSignsIn()
    {
        // A KVM that says it needs a code, in its box, with nothing else changed.
        MadeUpKvm kvm;
        set(kvm);
        OwnWall own;
        QCOMPARE(codeOf(add(own, typedAt(kvm, u"123456"_s))), u"yes"_s);
        const QString id = firstId(own);
        kvm.forgetsEverySession();
        QCOMPARE(statusOf(own, id).errorCode, u"code_needed"_s);
        KvmEditing::Typed typed = asItIs(own);
        typed.code = u"222222"_s;
        QCOMPARE(change(own, typed), u"code_refused"_s);
        typed.code = u"123456"_s;
        QCOMPARE(change(own, typed), u"saved"_s);
        QCOMPARE(statusOf(own, id).state, u"online"_s);
    }

    void aCodeTypedForItsCardGoesToTheKvmItWasTypedFor()
    {
        MadeUpKvm kvm;
        set(kvm);
        OwnWall own;
        QCOMPARE(codeOf(add(own, typedAt(kvm, u"123456"_s))), u"yes"_s);
        const QString id = firstId(own);
        const QString mark = markOf(own);
        kvm.forgetsEverySession();
        QCOMPARE(statusOf(own, id).errorCode, u"code_needed"_s);
        const int signIns = kvm.signIns;
        QCOMPARE(typeCode(own, u"00000000"_s, u"123456"_s, mark), u"not_found"_s);
        QCOMPARE(typeCode(own, id, u"123456"_s, u"another"_s), QString::fromLatin1(core::notWhereItWas));
        QCOMPARE(kvm.signIns, signIns);
        QCOMPARE(typeCode(own, id, u"222222"_s, mark), u"code_refused"_s);
        QCOMPARE(typeCode(own, id, u"123456"_s, mark), u"yes"_s);
        QCOMPARE(statusOf(own, id).state, u"online"_s);
        QCOMPARE(kvm.signIns, signIns + 2);
    }

    void anEditOfTheAddressTakesTheCountOfItsCodesAlong()
    {
        // Rule 7. The same KVM, at another address of it.
        MadeUpKvm kvm;
        set(kvm);
        const QString door = kvm.stand->address().replace(u"127.0.0.1"_s, u"localhost"_s);
        OwnWall own;
        QCOMPARE(codeOf(add(own, typedAt(kvm, u"123456"_s))), u"yes"_s);
        const QString id = firstId(own);
        const QString first = own.wall.kvms().constFirst().address;
        kvm.forgetsEverySession();
        for (int one = 0; one < 4; ++one) {
            QCOMPARE(typeCode(own, id, u"222222"_s), u"code_refused"_s);
        }
        // Typed with the edit: the fifth for this KVM goes out, to its new address; it is refused, nothing is changed.
        KvmEditing::Typed typed = asItIs(own);
        typed.address = door;
        typed.password = u"secret"_s;
        typed.code = u"222222"_s;
        QCOMPARE(change(own, typed), u"code_refused"_s);
        QCOMPARE(own.wall.kvms().constFirst().address, first);
        // (That one counts where it went, and the four before it where they went: nothing has come along yet.)
        QCOMPARE(typeCode(own, id, u"222222"_s), u"code_refused"_s);
        const int signIns = kvm.signIns;
        typed.code = u"123456"_s;
        QCOMPARE(change(own, typed), u"rate_limited"_s);
        QCOMPARE(own.wall.kvms().constFirst().address, first);
        const auto at = [](const QString& address) {
            return core::KvmdCodes::what(QUrl(address), u"admin", u"secret", false, {});
        };
        QVERIFY(!own.codes->against(at(door)).has_value()); // (nor by an edit that is not saved)
        // Saved, by whatever saves an address: the card is there, and its count with it.
        OwnKvm moved = own.wall.kvms().constFirst();
        moved.address = door;
        QVERIFY(own.wall.change(id, moved, u"secret"_s).ok());
        QCOMPARE(typeCode(own, id, u"123456"_s), u"rate_limited"_s);
        QCOMPARE(kvm.signIns, signIns);
        QVERIFY(own.codes->against(at(first)).has_value());
    }

    void anEditWhoseCodeIsTakenTakesTheCountAlongAsWell()
    {
        MadeUpKvm kvm;
        set(kvm);
        OwnWall own;
        QCOMPARE(codeOf(add(own, typedAt(kvm, u"123456"_s))), u"yes"_s);
        const QString id = firstId(own);
        kvm.forgetsEverySession();
        for (int one = 0; one < 4; ++one) {
            QCOMPARE(typeCode(own, id, u"222222"_s), u"code_refused"_s);
        }
        KvmEditing::Typed typed = asItIs(own);
        typed.address = kvm.stand->address().replace(u"127.0.0.1"_s, u"localhost"_s);
        typed.password = u"secret"_s;
        typed.code = u"123456"_s;
        QCOMPARE(change(own, typed), u"saved"_s);
        kvm.forgetsEverySession();
        // The four that were not taken, and one here: five.
        QCOMPARE(typeCode(own, id, u"222222"_s), u"code_refused"_s);
        QCOMPARE(typeCode(own, id, u"123456"_s), u"rate_limited"_s);
    }

    void aCodeThatIsOutAsItsKvmGoesIsSaidToHaveBeenLetGoOf_data()
    {
        QTest::addColumn<bool>("removed");
        QTest::newRow("taken off the wall") << true;
        QTest::newRow("changed") << false;
    }
    void aCodeThatIsOutAsItsKvmGoesIsSaidToHaveBeenLetGoOf()
    {
        QFETCH(const bool, removed);
        MadeUpKvm kvm;
        set(kvm);
        OwnWall own;
        QCOMPARE(codeOf(add(own, typedAt(kvm, u"123456"_s))), u"yes"_s);
        const QString id = firstId(own);
        kvm.forgetsEverySession();
        QCOMPARE(statusOf(own, id).errorCode, u"code_needed"_s);
        // (As the KVM has the code and before it says anything.)
        bool gone = false;
        kvm.whenSignedInTo = [&own, &id, &gone, removed] {
            if (removed) {
                gone = own.wall.remove(id).ok();
                return;
            }
            OwnKvm other = own.wall.kvms().constFirst();
            other.user = u"qkvm"_s;
            gone = own.wall.change(id, other, u"secret"_s).ok();
        };
        std::optional<base::Result<void>> came;
        own.wall.typeCode(id, u"123456"_s, QString(), QString(),
                          [&came](base::Result<void> said) { came = std::move(said); });
        QTRY_VERIFY_WITH_TIMEOUT(came.has_value(), 30'000);
        QVERIFY(gone);
        const base::Result<void> said = came.value_or(base::Result<void>());
        QCOMPARE(codeOf(said), u"dropped"_s);
        QCOMPARE(said ? QString() : QString::fromStdString(said.error().message),
                 u"qKVM let go of this KVM while it was signing in. The code may have been used: type the next one."_s);
    }

    void aBoxThatGoesWhileItsCodeIsOutHearsNothingMoreOfIt_data()
    {
        // (The Add box's and the Change box's; given up is Cancel, ended is its window closed or the app locked, and
        // both can come in one turn. The code was still behind its question, or had gone.)
        QTest::addColumn<bool>("change");
        QTest::addColumn<bool>("givenUp");
        QTest::addColumn<bool>("ended");
        QTest::addColumn<QString>("answer");
        for (const bool change : {false, true}) {
            const auto row = [change](const char* goes, bool givenUp, bool ended) {
                for (const char* answer : {"none, the code had not gone", "yes", "no"}) {
                    QTest::addRow("%s, %s: %s", change ? "change" : "add", goes, answer)
                        << change << givenUp << ended << QString::fromLatin1(answer);
                }
            };
            QTest::addRow("%s, ended: nothing", change ? "change" : "add") << change << false << true << u"nothing"_s;
            row("given up", true, false);
            row("ended", false, true);
            row("given up and ended", true, true);
        }
    }
    void aBoxThatGoesWhileItsCodeIsOutHearsNothingMoreOfIt()
    {
        QFETCH(const bool, change);
        QFETCH(const bool, givenUp);
        QFETCH(const bool, ended);
        QFETCH(const QString, answer);
        const bool went = !answer.startsWith(u"none"_s);
        MadeUpKvm kvm;
        set(kvm);
        OwnWall own;
        if (change) {
            QCOMPARE(codeOf(add(own, typedAt(kvm, u"123456"_s))), u"yes"_s);
            kvm.user = u"qkvm"_s; // (another user signs in anew, with a code)
        }
        const int before = kvm.signIns;
        const int checks = kvm.asked("/api/auth/check");
        // The KVM has the question or the code, and its answer waits for this test.
        const auto held = std::make_shared<std::atomic<bool>>(true);
        Answered said = answer == u"yes"_s ? good({{u"token"_s, u"late"_s}}) : refusal(403, u"ForbiddenError"_s);
        said.held = held;
        said.never = answer == u"nothing"_s;
        KvmAdding::Pace pace = this->pace(own);
        if (went) {
            kvm.signInAnswers = {said};
            pace.driver.quietMs = said.never ? 2000 : pace.driver.quietMs;
        } else {
            // (An Add asks it once by itself before its sign-in, to hear what answers there.)
            Answered silent;
            silent.never = true;
            kvm.first.insert("/api/auth/check"_ba, change
                                                       ? QList<Answered>{silent}
                                                       : QList<Answered>{refusal(401, u"UnauthorizedError"_s), silent});
        }

        auto adding = std::make_unique<KvmAdding>(own.wall, pace);
        auto editing = std::make_unique<KvmEditing>(own.wall, pace);
        QStringList told;
        if (change) {
            KvmEditing::Typed typed = asItIs(own);
            typed.user = u"qkvm"_s;
            typed.password = u"secret"_s;
            typed.code = u"123456"_s;
            editing->change(firstId(own), typed,
                            [&told](const KvmEditing::Outcome& came) { told.append(codeOf(came.result)); });
        } else {
            adding->add(typedAt(kvm, u"123456"_s),
                        [&told](const base::Result<KvmAdding::Added>& came) { told.append(codeOf(came)); });
        }
        if (went) {
            QTRY_COMPARE_WITH_TIMEOUT(kvm.signIns, before + 1, 30'000);
        } else {
            QTRY_COMPARE_WITH_TIMEOUT(kvm.asked("/api/auth/check"), checks + (change ? 1 : 2), 30'000);
        }
        QVERIFY(told.isEmpty());
        const qsizetype asked = kvm.stand->asked.size();
        if (givenUp) {
            change ? editing->giveUp() : adding->giveUp();
        }
        if (ended) {
            adding.reset();
            editing.reset();
        } else {
            QTRY_COMPARE_WITH_TIMEOUT(told, QStringList{u"given_up"_s}, 30'000);
        }
        held->store(false);

        // What came of the code is heard to its end (it holds the KVM until then), and told to nobody: nothing more is
        // asked of the KVM, and nothing is on the wall that was not.
        const core::KvmdCodes::SignIn at{QByteArray(), core::KvmdCodes::placeOf(kvm.address())};
        bool free = false; // (claimed once: the macro reads what it waits for again)
        const auto claimed = [&] {
            if (!free) {
                free = own.codes->claim(at);
            }
            return free;
        };
        QTRY_VERIFY_WITH_TIMEOUT(claimed(), 30'000);
        own.codes->release(at);
        bool aTurnLater = false;
        QTimer::singleShot(0, QCoreApplication::instance(), [&aTurnLater] { aTurnLater = true; });
        QTRY_VERIFY(aTurnLater);
        QCOMPARE(told, ended ? QStringList() : QStringList{u"given_up"_s});
        QCOMPARE(kvm.stand->asked.size(), asked);
        QCOMPARE(kvm.signIns, went ? before + 1 : before);
        QCOMPARE(own.wall.kvms().size(), change ? 1 : 0);
        QVERIFY(!change || own.wall.kvms().constFirst().user == u"admin"_s);
    }

    void aCodeThatHasNotGoneGoesNoMoreOnceItsBoxIsGivenUp_data()
    {
        QTest::addColumn<bool>("change");
        QTest::newRow("add") << false;
        QTest::newRow("change") << true;
    }
    void aCodeThatHasNotGoneGoesNoMoreOnceItsBoxIsGivenUp()
    {
        // (The sign-in of a box that is given up was there for one more pass of the loop: the answer to the question
        // before its code comes in that very pass here.)
        QFETCH(const bool, change);
        MadeUpKvm kvm;
        set(kvm);
        OwnWall own;
        if (change) {
            QCOMPARE(codeOf(add(own, typedAt(kvm, u"123456"_s))), u"yes"_s);
            kvm.user = u"qkvm"_s; // (another user signs in anew, with a code)
        }
        const int before = kvm.signIns;
        const int checks = kvm.asked("/api/auth/check");
        const auto held = std::make_shared<std::atomic<bool>>(true);
        Answered question = refusal(401, u"UnauthorizedError"_s);
        question.held = held;
        // (An Add asks it once by itself before its sign-in, to hear what answers there.)
        kvm.first.insert("/api/auth/check"_ba, change
                                                   ? QList<Answered>{question}
                                                   : QList<Answered>{refusal(401, u"UnauthorizedError"_s), question});
        KvmAdding adding(own.wall, pace(own));
        KvmEditing editing(own.wall, pace(own));
        QStringList told;
        if (change) {
            KvmEditing::Typed typed = asItIs(own);
            typed.user = u"qkvm"_s;
            typed.password = u"secret"_s;
            typed.code = u"123456"_s;
            editing.change(firstId(own), typed,
                           [&told](const KvmEditing::Outcome& came) { told.append(codeOf(came.result)); });
        } else {
            adding.add(typedAt(kvm, u"123456"_s),
                       [&told](const base::Result<KvmAdding::Added>& came) { told.append(codeOf(came)); });
        }
        QTRY_COMPARE_WITH_TIMEOUT(kvm.asked("/api/auth/check"), checks + (change ? 1 : 2), 30'000);
        const qsizetype asked = kvm.stand->asked.size();
        change ? editing.giveUp() : adding.giveUp();
        held->store(false);

        // The answer comes. (Nothing that is to be deleted later goes by these passes of the loop alone: a sign-in let
        // go of only so is there yet, and hears it.) It is over once no code is on its way to this KVM any more, or
        // once one went after all.
        const core::KvmdCodes::SignIn at{QByteArray(), core::KvmdCodes::placeOf(kvm.address())};
        const QDeadlineTimer by(30'000);
        bool free = false;
        while (!(free = own.codes->claim(at)) && kvm.signIns == before && !by.hasExpired()) {
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }
        QCOMPARE(kvm.signIns, before);
        QVERIFY(free);
        own.codes->release(at);
        QTRY_COMPARE_WITH_TIMEOUT(told, QStringList{u"given_up"_s}, 30'000);
        QCOMPARE(kvm.stand->asked.size(), asked);
        QCOMPARE(own.wall.kvms().size(), change ? 1 : 0);
    }

    void aBoxGivenUpAndEndedInOneTurnHearsNoAnswerThatWasOnItsWay()
    {
        // (Cancel, and its window closed right after it: Windows hands both over back to back where the program was
        // held up. What is typed is no code, and that it is none is on its way to the box by then.)
        MadeUpKvm kvm;
        set(kvm);
        OwnWall own;
        QCOMPARE(codeOf(add(own, typedAt(kvm, u"123456"_s))), u"yes"_s);
        const qsizetype asked = kvm.stand->asked.size();
        auto editing = std::make_unique<KvmEditing>(own.wall, pace(own));
        KvmEditing::Typed typed = asItIs(own);
        typed.user = u"qkvm"_s;
        typed.password = u"secret"_s;
        typed.code = u"12345"_s;
        int told = 0;
        editing->change(firstId(own), typed, [&told](const KvmEditing::Outcome& /*came*/) { ++told; });
        editing->giveUp();
        editing.reset();
        bool aTurnLater = false;
        QTimer::singleShot(0, QCoreApplication::instance(), [&aTurnLater] { aTurnLater = true; });
        QTRY_VERIFY(aTurnLater);
        QCOMPARE(told, 0);
        QCOMPARE(kvm.stand->asked.size(), asked);
    }

    void nobodyIsAskedForACodeToAddAKvmWhoseCertificateIsWithdrawn()
    {
        // Nor to change one: the boxes say what they say of any KVM that shows such a certificate. (That it was
        // withdrawn is known from another card's line, which showed it.)
        core::testing::ListPlace lists;
        const core::testing::ShownByHand shown({lists.at("/a.crl"), {}});
        lists.keep("/a.crl"_ba, shown.maker.listOf({7}, core::testing::MakerByHand::inAWeek()));
        const core::CertificateRevocation revocation(core::testing::askedAtOnce());
        const QList<QSslCertificate> chain{shown.certificate, shown.maker.certificate()};
        QVERIFY(core::letInOnWindowsWord(QUrl(u"https://kvm.example"_s), chain));
        QTRY_VERIFY(core::RevokedCertificates::all().has(shown.sha256()));

        MadeUpKvm refused(shown.tls());
        set(refused);
        MadeUpKvm kvm;
        set(kvm);
        OwnWall own;
        const base::Result<KvmAdding::Added> none = add(own, typedAt(refused));
        QCOMPARE(codeOf(none), u"cert_invalid"_s);
        QCOMPARE(none ? std::string() : none.error().message, std::string(core::kvm::revokedSentence));
        QCOMPARE(codeOf(add(own, typedAt(refused, u"123456"_s))), u"cert_invalid"_s);
        QVERIFY(own.wall.kvms().isEmpty());

        QCOMPARE(codeOf(add(own, typedAt(kvm, u"123456"_s))), u"yes"_s);
        KvmEditing::Typed typed = asItIs(own);
        typed.address = refused.stand->address();
        typed.password = u"secret"_s;
        typed.saidYesTo = shown.sha256(); // (that it is known by Windows' word there is asked first, as of any KVM)
        typed.saidYesOnWindowsWord = true;
        QCOMPARE(change(own, typed), u"cert_invalid"_s);
        typed.code = u"123456"_s;
        QCOMPARE(change(own, typed), u"cert_invalid"_s);
        QCOMPARE(own.wall.kvms().constFirst().address, kvm.stand->address());
        QCOMPARE(refused.signIns, 0);
        QVERIFY(sentNoPassword(refused));
    }

    void takenOffTheWallItsSessionIsForgotten()
    {
        MadeUpKvm kvm;
        set(kvm);
        OwnWall own;
        QCOMPARE(codeOf(add(own, typedAt(kvm, u"123456"_s))), u"yes"_s);
        QCOMPARE(own.codes->sessions(), 1);
        QVERIFY(own.wall.remove(firstId(own)).ok());
        QCOMPARE(own.codes->sessions(), 0);
        QCOMPARE(codeOf(add(own, typedAt(kvm))), u"code_needed"_s);
        QCOMPARE(kvm.signIns, 1);
        // Never signed out: on a stock PiKVM that would end everybody's session of that user.
        QCOMPARE(kvm.asked("/api/auth/logout"), 0);
    }

    void afterARestartACodeIsNeededAndThePasswordStays()
    {
        MadeUpKvm kvm;
        set(kvm);
        const auto folder = std::make_shared<QTemporaryDir>();
        const auto secrets = std::make_shared<MemorySecrets>();
        {
            OwnWall before(folder, secrets);
            QCOMPARE(codeOf(add(before, typedAt(kvm, u"123456"_s))), u"yes"_s);
        }
        kvm.stand->asked.clear();
        OwnWall after(folder, secrets);
        const QString id = firstId(after);
        QTRY_COMPARE_WITH_TIMEOUT(statusOf(after, id).errorCode, u"code_needed"_s, 30'000);
        QVERIFY(sentNoPassword(kvm));
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(typeCode(after, id, u"123456"_s), u"yes"_s);
        QCOMPARE(kvm.signedInAs.constLast(), u"admin:secret123456"_s);
        QCOMPARE(statusOf(after, id).state, u"online"_s);
    }

    void aJetKvmHasNoSuchSwitch()
    {
        // The switch put on for what turns out to be a JetKVM: it is taken as off (the web's rule).
        core::testing::JetKvmByHand jet;
        jet.password = u"another"_s;
        OwnWall own;
        KvmAdding::Typed typed;
        typed.address = jet.address().toString();
        typed.password = u"secret"_s;
        typed.twoFactor = true;
        typed.code = u"123456"_s;
        QCOMPARE(codeOf(add(own, typed)), u"auth_failed"_s);
        QVERIFY(std::ranges::none_of(jet.stand->asked, [](const Asked& one) { return one.body.contains("123456"); }));
        // And on the wall, changed: kept as off.
        OwnKvm kvm;
        kvm.kind = u"jetkvm"_s;
        kvm.address = u"https://192.0.2.9"_s;
        const base::Result<QString> id = own.wall.add(kvm, u"secret"_s);
        QVERIFY(id.ok());
        OwnKvm with = own.wall.kvms().constFirst();
        with.name = u"Another"_s;
        with.twoFactor = true;
        QVERIFY(own.wall.change(id.value(), with, std::nullopt).ok());
        QCOMPARE(own.wall.kvms().constFirst().name, u"Another"_s);
        QVERIFY(!own.wall.kvms().constFirst().twoFactor);
        QCOMPARE(typeCode(own, id.value(), u"123456"_s), u"not_offered"_s);
    }
};

QTEST_GUILESS_MAIN(TestLocalWallCodes)
#include "test_local_wall_codes.moc"
