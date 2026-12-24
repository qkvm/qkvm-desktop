#include <algorithm>
#include <atomic>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

#include <qkvm/core/kvm_editing.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/redfish_answers.h>
#include <qkvm/core/setup_overrides.h>

#include "jetkvm_by_hand.h"
#include "jetkvm_viewer_by_hand.h"
#include "made_up_kvm.h"
#include "memory_secrets.h"
#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::LocalWall;
using core::OwnKvm;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::askedAgainUntil;
using core::testing::good;
using core::testing::JetKvmByHand;
using core::testing::JetKvmViewerByHand;
using core::testing::MadeUpKvm;
using core::testing::MemorySecrets;
using core::testing::refusal;
using core::testing::savedFor;
using core::testing::saysItWakes;
using core::testing::StandIn;
using core::testing::turnUntil;
using core::testing::Waited;
using core::testing::Woke;

namespace {

// Where a kvmd is signed in to, and the three questions that are asked before that.
constexpr const char* signInQuestion = "/api/auth/login";
constexpr const char* kvmdsQuestion = "/api/auth/check";
constexpr const char* jetKvmsQuestion = "/device/status";
constexpr const char* redfishsQuestion = "/redfish/v1/";

// Whether all that was asked at an address is what is asked before a password goes: the three
// questions, each as often as the others, with nothing in them that says who asks.
bool heardOnlyTheQuestions(const StandIn& stand, int times = 1)
{
    const bool nothingSaid = std::ranges::all_of(stand.asked, [](const Asked& one) {
        return one.method == "GET" && one.body.isEmpty() && !one.headers.contains("cookie") &&
               !one.headers.contains("authorization") && !one.path.contains("secret");
    });
    return nothingSaid && stand.asked.size() == qsizetype{3} * times && stand.count(kvmdsQuestion) == times &&
           stand.count(jetKvmsQuestion) == times && stand.count(redfishsQuestion) == times;
}

// How many lines to an address had something said on them: every line made to it, but those Qt's HTTP made and
// never said a word on (StandIn::silentLines). Nothing went to the KVM on those.
int spokenLines(const StandIn& stand)
{
    return stand.lines - stand.silentLines();
}

// Whether nothing went to an address, or nothing but the three questions of one asking, each on
// a line of its own: what a KVM hears that the wall has no password for. Nothing at all where it
// is kept that the KVM was asked what it is (one over HTTPS), not a line either; and the three
// questions, once, where it is asked anew in every run (one over plain HTTP), and on no other line
// a word. (Every line was counted here, and Qt's HTTP makes one now and then that it says nothing
// on: in more than half of this case's rows on the builders' VMs once the case waited in the loop,
// 2026-11-27.) Of those, no more than two to one asking, which makes three questions: one in every
// row seen. So a second asking that was cut before it said a word, three lines more, is seen too.
// (Outside review of 0.2.1.)
bool heardNoMoreThanTheQuestions(const StandIn& stand)
{
    if (stand.asked.isEmpty() && stand.lines == 0) {
        return true;
    }
    QSet<int> on;
    for (const Asked& one : stand.asked) {
        on.insert(one.line);
    }
    return heardOnlyTheQuestions(stand) && on.size() == 3 && spokenLines(stand) == 3 && stand.silentLines() <= 2;
}

// Whether all that was asked at an address from the `since`-th asking on is the three questions
// of one asking, and nothing in them says who asks.
bool heardOnlyTheQuestionsSince(const StandIn& stand, qsizetype since)
{
    if (stand.asked.size() != since + 3) {
        return false;
    }
    QSet<QByteArray> questions;
    for (qsizetype index = since; index < stand.asked.size(); ++index) {
        const Asked& one = stand.asked.at(index);
        if (one.method != "GET" || !one.body.isEmpty() || one.headers.contains("cookie")) {
            return false;
        }
        questions.insert(one.path);
    }
    return questions == QSet<QByteArray>{kvmdsQuestion, jetKvmsQuestion, redfishsQuestion};
}

// One clock for whatever a test has to put in an order: begun when it is first asked.
qint64 sinceTheTestsBegan()
{
    static const QElapsedTimer clock = [] {
        QElapsedTimer begun;
        begun.start();
        return begun;
    }();
    return clock.elapsed();
}

// Something that takes every call and never says a word: what is switched off, as far as this
// PC's own address can show that. To whoever asks over HTTPS, nothing is let in until the time
// for that is over; over plain HTTP the question goes out, and nothing comes back. It notes when
// it was first called, by the tests' clock, and how many lines were made to it.
class NeverSpeaks : public QObject {
public:
    NeverSpeaks()
    {
        m_server.listen(QHostAddress::LocalHost, 0);
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket* caller = m_server.nextPendingConnection()) {
                if (firstCalledAt < 0) {
                    firstCalledAt = sinceTheTestsBegan();
                }
                calledAt.append(sinceTheTestsBegan());
                ++lines;
                connect(caller, &QTcpSocket::disconnected, caller, &QObject::deleteLater);
                if (m_hangsUp) {
                    caller->abort();
                    caller->deleteLater();
                    continue;
                }
                m_callers.append(caller);
            }
        });
    }

    // From here on it hangs up on every caller, on a line already or calling later: what asks it ends there and then,
    // whatever its times, as an asking of a KVM that is switched off while it is asked, and is told so.
    void hangsUp()
    {
        m_hangsUp = true;
        for (const QPointer<QTcpSocket>& caller : std::as_const(m_callers)) {
            if (caller != nullptr) {
                caller->abort();
                caller->deleteLater();
            }
        }
        m_callers.clear();
    }

    QString address(bool encrypted) const
    {
        return u"%1://127.0.0.1:%2"_s.arg(encrypted ? u"https"_s : u"http"_s).arg(m_server.serverPort());
    }

    // How many of the lines made to it are on still: what asks on them has not let go of them, its asking goes on.
    int linesOn() const
    {
        return static_cast<int>(std::ranges::count_if(m_callers, [](const QPointer<QTcpSocket>& caller) {
            return caller != nullptr && caller->state() == QAbstractSocket::ConnectedState;
        }));
    }

    // How often it was asked what it is: the lines of one asking come within a moment of each
    // other, and the next asking of the same address a good while later.
    int askings() const
    {
        int count = 0;
        qint64 before = -1'000'000;
        for (const qint64 at : calledAt) {
            count += at - before > 300 ? 1 : 0;
            before = at;
        }
        return count;
    }

    qint64 firstCalledAt = -1; // never: -1
    QList<qint64> calledAt;
    int lines = 0;

private:
    QTcpServer m_server;
    QList<QPointer<QTcpSocket>> m_callers;
    bool m_hangsUp = false;
};

// Turns this thread's loop until a call posted to `here` behind all that waits for it has run, three times over, each
// behind what the one before let come: so what the wall posted itself by then (a call a turn of the loop later), and
// what that posted in turn, it has done. A step, not a time: a minute at the most, against a hang alone. Whether so.
// (Where a case looks that nothing more was done: outside review of 0.2.1.)
bool turnThroughWhatWaits(QObject& here)
{
    for (int round = 0; round < 3; ++round) {
        bool ran = false;
        QMetaObject::invokeMethod(&here, [&ran] { ran = true; }, Qt::QueuedConnection);
        if (!turnUntil([&ran] { return ran; }, 60'000)) {
            return false;
        }
    }
    return true;
}

// What a tile says of a KVM: its state, and under it the code and the sentence that came with
// it, where one did.
QString tileOf(const core::Status& status)
{
    QString says = status.state;
    if (!status.errorCode.isEmpty() || !status.errorMessage.isEmpty()) {
        says += u" ["_s + status.errorCode + u"] "_s + status.errorMessage;
    }
    return says;
}

// The sentences of a KVM that was asked what it is and is away: nothing answers there; and a
// gateway answers there, and the KVM behind it does not.
const QString nothingAnswersThere =
    u"offline [unreachable] Nothing answers at this address. No password is sent there before a KVM has answered."_s;
const QString onlyAGatewayAnswersThere =
    u"offline [unreachable] Only a gateway answers at this address, and it says that what is behind it does not "
    "answer just now. No password was sent."_s;

} // namespace

// This PC's own wall: KVMs that were added in the program, against made-up ones, with no server.
class TestLocalWall : public QObject {
    Q_OBJECT

private:
    static core::KvmdDevice::Pace quick()
    {
        core::KvmdDevice::Pace pace;
        pace.connectWithinMs = 1500;
        pace.quietMs = 1500;
        pace.transferMs = 1500;
        pace.holdMs = 400;
        pace.longestHoldMs = 1600;
        pace.freshMs = 200;
        pace.firstContactMs = 400;
        pace.patienceMs = 400;
        // (A power board's: test_kvmd_board has what they hold. Each wall's of its own.)
        pace.pressHeldMs = 100;
        pace.longPressHeldMs = 300;
        pace.boardAnswerMs = 1500;
        pace.seenWithinMs = 600;
        pace.seenEveryMs = 100;
        pace.boards = std::make_shared<core::BoardHolds>();
        return pace;
    }

    // The same, with room for a TLS handshake: on the loaded slow cores 1.5 s found a KVM over HTTPS "offline" (the
    // fix round's item, and this round's whole runs). For the cases over HTTPS that look at who is asked what, not how
    // soon.
    static core::KvmdDevice::Pace overTls()
    {
        core::KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 10'000;
        return pace;
    }

    // Both families' drivers' times, alike the kvmd's: as a wall made with quick() has them.
    static core::DriverPaces quickDrivers() { return core::DriverPaces::alike(quick()); }

    // Whether a follow onto HTTPS moved the KVM (and was not refused as another's).
    static bool movedBy(const base::Result<bool>& came) { return came.ok() && came.value(); }

    // The code something was refused with; "(ok)" where it was not (and the test fails, not stops).
    template <typename T>
    static std::string codeOf(const base::Result<T>& result)
    {
        return result.ok() ? std::string("(ok)") : result.error().code;
    }

    static OwnKvm at(const MadeUpKvm& kvm, const QString& name = {}, const QString& group = {})
    {
        OwnKvm own;
        own.address = kvm.stand->address();
        own.name = name;
        own.group = group;
        return own;
    }
    // One that is reached over HTTPS, and known by a certificate.
    static OwnKvm knownAt(const QString& address, const QByteArray& certificate)
    {
        OwnKvm own;
        own.address = address;
        own.knownByCertificate = true;
        own.certificate = certificate;
        return own;
    }

    static core::testing::Tls tls(const char* name)
    {
        const QString folder = QStringLiteral(QKVM_TESTDATA "/tls/");
        return {folder + QLatin1StringView(name) + u".crt"_s, folder + QLatin1StringView(name) + u".key"_s};
    }
    static QByteArray sha256Of(const char* name)
    {
        return StandIn::certificateIn(tls(name).certificateFile).digest(QCryptographicHash::Sha256);
    }

    template <typename Answer>
    static base::Result<Answer> answerTo(const std::function<void(std::function<void(base::Result<Answer>)>)>& ask)
    {
        QList<base::Result<Answer>> answers;
        ask([&](base::Result<Answer> answer) { answers.append(std::move(answer)); });
        if (!turnUntil([&] { return !answers.isEmpty(); }, 20000)) {
            return base::Error{"never", "The call was never answered."};
        }
        return answers.takeFirst();
    }
    static core::Wall wallOf(LocalWall& wall)
    {
        return answerTo<core::Wall>([&](auto done) { wall.askWall(std::move(done)); }).value();
    }
    static QHash<QString, core::Status> statusOf(LocalWall& wall)
    {
        return answerTo<QHash<QString, core::Status>>([&](auto done) { wall.askStatus(std::move(done)); }).value();
    }
    // How the KVMs are after a look at these alone (WallSource::askStatusAt).
    static QHash<QString, core::Status> statusAt(LocalWall& wall, const QStringList& machines)
    {
        return answerTo<QHash<QString, core::Status>>([&](auto done) { wall.askStatusAt(machines, std::move(done)); })
            .value();
    }
    // How a KVM is once it has been looked at: asked until it is no longer "connecting".
    static core::Status settled(LocalWall& wall, const QString& id)
    {
        core::Status status;
        static_cast<void>(QTest::qWaitFor(
            [&] {
                status = statusOf(wall).value(id);
                return status.state != u"connecting"_s;
            },
            20000));
        return status;
    }
    // Whether every one of these KVMs is online once each has been looked at: asked until each is (a wall of many
    // settles in a few askings, where asking for each in turn took one asking for each).
    static bool allOnline(LocalWall& wall, const QStringList& ids)
    {
        return QTest::qWaitFor(
            [&] {
                const QHash<QString, core::Status> all = statusOf(wall);
                return std::ranges::all_of(ids,
                                           [&all](const QString& id) { return all.value(id).state == u"online"_s; });
            },
            60000);
    }
    // ...and asked until an asking is answered before its patience, with every one online: it was answered as the last
    // of the looks it began or waited for was over, which its patience cannot be, and so none is left. (One answered by
    // its patience may leave looks under way, or waiting in the wall's line, which the next asking waits for instead of
    // beginning its own; and no look begins without an asking.)
    static bool allOnlineAndNoLookLeft(LocalWall& wall, const QStringList& ids, int patienceMs)
    {
        return QTest::qWaitFor(
            [&] {
                QElapsedTimer took;
                took.start();
                const QHash<QString, core::Status> all = statusOf(wall);
                return took.elapsed() < patienceMs - 100 &&
                       std::ranges::all_of(
                           ids, [&all](const QString& id) { return all.value(id).state == u"online"_s; });
            },
            60000);
    }
    // ...or asked until every one is online, and then left alone until every look begun by then is over by its own
    // times: no look begins without an asking, and a look of a kvmd ends by its questions' own limits however late the
    // thread is (it asks twice, the streamer and then its details at once; each question its time to be let in, its
    // quiet and its transfer). For a wall of many at the program's patience: on the loaded build box 64 looks, their
    // 64 stand-ins answering on this thread, took longer than the patience as often as not (Debug, 1.5 to 3.1 s an
    // asking; 7 walls of 8 in one process never came to one asking answered before it in 60 s, asked again at once or
    // after a rest of 2 s), and the setup of the case of 64 failed so.
    static bool allOnlineAndEveryLookOver(LocalWall& wall, const QStringList& ids, const core::KvmdDevice::Pace& pace)
    {
        if (!allOnline(wall, ids)) {
            return false;
        }
        const int lookWithinMs = 2 * (pace.connectWithinMs + pace.quietMs + pace.transferMs);
        QElapsedTimer sinceALookBegan;
        sinceALookBegan.start();
        const auto begun =
            connect(&wall, &LocalWall::looking, &wall, [&sinceALookBegan](const QString&) { sinceALookBegan.start(); });
        const bool over = QTest::qWaitFor([&] { return sinceALookBegan.elapsed() > lookWithinMs + 1000; }, 60'000);
        disconnect(begun);
        return over;
    }
    static base::Result<core::Done> doneBy(LocalWall& wall, const QString& id, const core::Action& what)
    {
        return answerTo<core::Done>([&](auto done) { wall.act(id, what, std::move(done)); });
    }

    // The next start of the program: other settings, read from the file, and another wall. The
    // store is the one thing that stays. Where the list says the KVM is then, and how it is once
    // it has been looked at; `read`: the file was read, and has the one KVM.
    struct NextStart {
        bool read = false;
        QString address;
        core::Status status;
    };
    static NextStart atTheNextStart(const QString& file, MemorySecrets& secrets, const QString& id)
    {
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        NextStart next;
        next.read = !settings.wasUnreadable() && wall.kvms().size() == 1 && wall.kvms().constFirst().id == id;
        next.address = wall.kvms().value(0).address;
        next.status = settled(wall, id);
        // (What a driver that had a password would have sent has arrived by now.)
        QTest::qWait(150);
        return next;
    }

    // A card with its password kept (kind 0), or with none kept as a card that never had one has none (the sixth
    // re-check of the outside review of 0.2.1, w2.5: the fixtures took the record out of the store of a card that was
    // marked as having a password, which is a card whose password was lost): taken from a file without one (kind 1:
    // nothing is kept for it, no mark), or added with an empty one (kind 2: its lines alone are kept, no mark).
    static QString addedAs(LocalWall& wall, const OwnKvm& kvm, int kind)
    {
        if (kind == 1) {
            LocalWall::FromAFile one;
            one.kvm = kvm;
            const QList<base::Result<QString>> came = wall.takeFromAFile({one});
            return came.size() == 1 && came.constFirst().ok() ? came.constFirst().value() : QString();
        }
        const base::Result<QString> added = wall.add(kvm, kind == 2 ? QString() : u"secret"_s);
        return added.ok() ? added.value() : QString();
    }
    // What is kept for such a card at its address.
    static QByteArray keptOfKind(int kind, const QString& address)
    {
        if (kind == 0) {
            return savedFor("secret", address);
        }
        return kind == 2 ? savedFor("", address) : QByteArray();
    }

private slots:
    void initTestCase()
    {
        // The drivers choose Windows' own TLS, which is refused once TLS is in use.
        const core::KvmdDevice first(core::KvmdDevice::Where{}, QString());
    }

    void aWallOfNobodysIsEmpty()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        QVERIFY(wallOf(wall).machines.isEmpty());
        QVERIFY(statusOf(wall).isEmpty());
        QVERIFY(wall.kvms().isEmpty());
    }

    void aKvmThatIsAddedIsOnTheWall()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        const QSignalSpy changed(&wall, &LocalWall::changed);
        const auto id = wall.add(at(kvm, u"Build server"_s, u"Rack 2"_s), u"secret"_s);
        QVERIFY(id.ok());
        QCOMPARE(changed.count(), 1);
        // An id of the program's own making: eight of 0-9 and a-f.
        QCOMPARE(id.value().size(), 8);
        QVERIFY(QRegularExpression(u"\\A[0-9a-f]{8}\\z"_s).match(id.value()).hasMatch());

        const core::Wall is = wallOf(wall);
        QCOMPARE(is.machines.size(), 1);
        const core::Machine& machine = is.machines.constFirst();
        QCOMPARE(machine.id, id.value());
        QCOMPARE(machine.name, u"Build server"_s);
        QCOMPARE(machine.group, u"Rack 2"_s);
        QCOMPARE(machine.host, u"127.0.0.1:%1"_s.arg(kvm.stand->serverPort()));
        QCOMPARE(machine.kind, u"kvmd"_s);
        QVERIFY(machine.hasPicture);
        // Its machines can be had live, which a wall says by the form it speaks: this program's.
        QCOMPARE(is.liveForm, core::spokenLiveForm);
        // It is signed in to, and is there: said to the first who asks, by the look that asking
        // began. (This looked for "connecting" here first, as an ask said it before its own look
        // had answered.)
        QCOMPARE(statusOf(wall).value(id.value()).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
    }

    void aKvmSpokenToOverPlainHttpIsSaidToBe()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        QVERIFY(wall.add(at(kvm, u"NAS"_s), u"secret"_s).ok());
        // (Nothing answers at the second: how it is spoken to is known all the same.)
        core::OwnKvm encrypted;
        encrypted.address = u"https://127.0.0.1:9"_s;
        encrypted.name = u"Build server"_s;
        QVERIFY(wall.add(encrypted, u"secret"_s).ok());
        const core::Wall is = wallOf(wall);
        QCOMPARE(is.machines.size(), 2);
        QVERIFY(is.machines.at(0).plain);
        QVERIFY(!is.machines.at(1).plain);
    }

    void everyKvmOfTheWallIsSaidToBeThisPcsOwn()
    {
        // What a machine is by itself, as a server's wall lists one: nobody's to change here.
        QVERIFY(!core::Machine{}.own);
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        const QString first = wall.add(at(kvm, u"NAS"_s), u"secret"_s).value();
        // (Over HTTPS and in the clear, there or away: whoever sits here can change each.)
        core::OwnKvm away = knownAt(u"https://127.0.0.1:9"_s, QByteArray(32, 'c'));
        away.name = u"Build server"_s;
        QVERIFY(wall.add(away, u"secret"_s).ok());
        core::Wall is = wallOf(wall);
        QCOMPARE(is.machines.size(), 2);
        QVERIFY(std::ranges::all_of(is.machines, [](const core::Machine& machine) { return machine.own; }));
        // And still once one of them was changed, and after the next start.
        core::OwnKvm renamed = wall.kvms().constFirst();
        renamed.name = u"Storage"_s;
        QVERIFY(wall.change(first, renamed, std::nullopt).ok());
        is = wallOf(wall);
        QCOMPARE(is.machines.constFirst().name, u"Storage"_s);
        QVERIFY(std::ranges::all_of(is.machines, [](const core::Machine& machine) { return machine.own; }));
        LocalWall again(settings, secrets, quick());
        is = wallOf(again);
        QCOMPARE(is.machines.size(), 2);
        QVERIFY(std::ranges::all_of(is.machines, [](const core::Machine& machine) { return machine.own; }));
    }

    void aKvmWithoutANameIsCalledByWhereItIs()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        QVERIFY(wall.add(at(kvm), u"secret"_s).ok());
        QCOMPARE(wallOf(wall).machines.constFirst().name, u"127.0.0.1:%1"_s.arg(kvm.stand->serverPort()));
    }

    void thePasswordIsKeptWithTheSecretsAndNowhereElse()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        const auto id = wall.add(at(kvm, u"Build server"_s), u"a password of its own"_s);
        QVERIFY(id.ok());
        // One secret, with what it was saved for, a line each: the mark of the form, the address
        // as it is written, the certificate the KVM is known by (none here, in a word of its own),
        // and the password.
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id.value())),
                 "QKVM-KVM-2\nhttp://127.0.0.1:" + QByteArray::number(kvm.stand->serverPort()) +
                     "\nnone\na password of its own");
        // And of one that is known by a certificate, that certificate by its SHA-256.
        const core::testing::NobodyThere nobody;
        const QString encrypted = u"https://127.0.0.1:%1"_s.arg(nobody.port());
        const auto known = wall.add(knownAt(encrypted, QByteArray(32, 'c')), u"another one"_s);
        QVERIFY(known.ok());
        QCOMPARE(secrets.all.value(LocalWall::secretOf(known.value())),
                 "QKVM-KVM-2\n" + encrypted.toUtf8() + "\nsha256:" + "63"_ba.repeated(32) + "\nanother one");
        QVERIFY(wall.remove(known.value()).ok());
        QCOMPARE(secrets.all.size(), 1);
        // Under a name that says what it is, beside the program's other secrets.
        QCOMPARE(secrets.all.constBegin().key(), u"kvm:"_s + id.value());
        QFile written(file);
        QVERIFY(written.open(QIODevice::ReadOnly));
        const QByteArray text = written.readAll();
        QVERIFY(text.contains("Build server"));
        QVERIFY(!text.contains("a password of its own"));
        QVERIFY(!text.contains("password"));
    }

    void theWallIsThereAgainAtTheNextStart()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm kvm;
        QString id;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(kvm, u"Build server"_s, u"Rack 2"_s), u"secret"_s).value();
        }
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        const core::Wall is = wallOf(wall);
        QCOMPARE(is.machines.size(), 1);
        QCOMPARE(is.machines.constFirst().id, id);
        QCOMPARE(is.machines.constFirst().name, u"Build server"_s);
        // With its password, from where that was kept.
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
    }

    void aKvmThatIsOnTheWallIsNotAddedTwice()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        QVERIFY(wall.add(at(kvm, u"One"_s), u"secret"_s).ok());
        const auto twice = wall.add(at(kvm, u"The same again"_s), u"secret"_s);
        QVERIFY(!twice.ok());
        QCOMPARE(twice.error().code, std::string("duplicate"));
        QCOMPARE(twice.error().message, std::string("This device is already on the wall"));
        QCOMPARE(wall.kvms().size(), 1);
        QCOMPARE(secrets.all.size(), 1);
        // Nor the other way of speaking to it, at the place it is at.
        OwnKvm otherWay = at(kvm, u"Encrypted"_s);
        otherWay.address = u"https://127.0.0.1:%1"_s.arg(kvm.stand->serverPort());
        QCOMPARE(wall.add(otherWay, u"secret"_s).error().code, std::string("duplicate"));
        // At another port of that host there is another KVM.
        otherWay.address = u"https://127.0.0.1:9"_s;
        QVERIFY(wall.add(otherWay, u"secret"_s).ok());
        QCOMPARE(wall.kvms().size(), 2);
        // And one without a port of its own is at one place both ways.
        OwnKvm noPort;
        noPort.address = u"https://192.168.1.20"_s;
        OwnKvm noPortInTheClear;
        noPortInTheClear.address = u"http://192.168.1.20"_s;
        OwnKvm itsNeighbour;
        itsNeighbour.address = u"https://192.168.1.21"_s;
        QVERIFY(LocalWall::atOnePlace(noPort, noPortInTheClear));
        QVERIFY(!LocalWall::atOnePlace(noPort, itsNeighbour));
        QVERIFY(!LocalWall::atOnePlace(noPort, otherWay));
        // Whatever port is written: the one that is spoken to counts.
        const auto at = [](const QString& address) {
            OwnKvm kvm;
            kvm.address = address;
            return kvm;
        };
        QVERIFY(LocalWall::atOnePlace(at(u"https://kvm.example"_s), at(u"http://kvm.example:443"_s)));
        QVERIFY(LocalWall::atOnePlace(at(u"http://kvm.example"_s), at(u"https://kvm.example:80"_s)));
        QVERIFY(LocalWall::atOnePlace(at(u"https://kvm.example:8443"_s), at(u"http://kvm.example:8443"_s)));
        QVERIFY(!LocalWall::atOnePlace(at(u"https://kvm.example"_s), at(u"http://kvm.example:8080"_s)));
        QVERIFY(!LocalWall::atOnePlace(at(u"https://kvm.example:8443"_s), at(u"https://kvm.example:8444"_s)));
        QVERIFY(!LocalWall::atOnePlace(at(u"http://kvm.example:8080"_s), at(u"https://kvm.example:8443"_s)));
    }

    void aKvmIsTakenOffByTheWallsOwnTextForIt()
    {
        // As whoever writes `remove(kvms().first().id)` names it: by a text that is the wall's own,
        // and gone once the list is another.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm one;
        const MadeUpKvm two;
        QVERIFY(wall.add(at(one, u"One"_s), u"secret"_s).ok());
        const QString second = wall.add(at(two, u"Two"_s), u"secret"_s).value();
        QVERIFY(wall.remove(wall.kvms().constFirst().id).ok());
        QCOMPARE(wall.kvms().size(), 1);
        QCOMPARE(wall.kvms().constFirst().id, second);
        QCOMPARE(secrets.all.keys(), QStringList{LocalWall::secretOf(second)});
    }

    void whatCannotBeWrittenDownIsNotAdded()
    {
        // The settings are to go where no file can be: under a file.
        const QTemporaryDir folder;
        QFile inTheWay(folder.filePath(u"in-the-way"_s));
        QVERIFY(inTheWay.open(QIODevice::WriteOnly));
        inTheWay.close();
        core::Settings settings(folder.filePath(u"in-the-way/settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        const QSignalSpy changed(&wall, &LocalWall::changed);
        const auto refused = wall.add(at(kvm, u"Build server"_s), u"secret"_s);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("not_saved"));
        QVERIFY(QString::fromStdString(refused.error().message).startsWith(u"The new device could not be saved ("_s));
        QVERIFY(QString::fromStdString(refused.error().message).endsWith(u"), so nothing was changed."_s));
        // Nothing of it is anywhere: not on the wall, and no password of a KVM that is not there.
        QVERIFY(wall.kvms().isEmpty());
        QVERIFY(wallOf(wall).machines.isEmpty());
        QVERIFY(secrets.all.isEmpty());
        QVERIFY(changed.isEmpty());

        // Nor where its password cannot be kept.
        core::Settings writable(folder.filePath(u"settings.json"_s));
        MemorySecrets refusing;
        refusing.refuses = true;
        LocalWall other(writable, refusing, quick());
        QCOMPARE(other.add(at(kvm), u"secret"_s).error().code, std::string("not_saved"));
        QVERIFY(other.kvms().isEmpty());
    }

    void aKvmThatIsTakenOffIsGoneWithItsPassword()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm one;
        const MadeUpKvm other;
        const QString first = wall.add(at(one, u"One"_s), u"secret"_s).value();
        const QString second = wall.add(at(other, u"Other"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, first).state, u"online"_s);
        const QSignalSpy changed(&wall, &LocalWall::changed);
        QVERIFY(wall.remove(first).ok());
        QCOMPARE(changed.count(), 1);
        QCOMPARE(wallOf(wall).machines.size(), 1);
        QCOMPARE(wallOf(wall).machines.constFirst().id, second);
        QVERIFY(!statusOf(wall).contains(first));
        QVERIFY(!secrets.all.contains(LocalWall::secretOf(first)));
        QVERIFY(secrets.all.contains(LocalWall::secretOf(second)));
        // And at the next start too.
        core::Settings again(file);
        QCOMPARE(again.remembered().kvms.size(), 1);
        // One that is not there is not taken off.
        QCOMPARE(wall.remove(first).error().code, std::string("not_found"));
        QCOMPARE(wall.remove(u"00000000"_s).error().code, std::string("not_found"));
    }

    // T41: where Windows does not let go of a KVM's password record as it is taken off, the KVM is off the wall all the
    // same, at the next start too, and the removal says plainly that the record stayed, and under which name it stands
    // in Windows Credential Manager (never the password). One Windows lets go of is taken off as before. (A PC with
    // Intel AMT's: test_local_wall_amt.)
    void aRecordWindowsKeepsIsSaidWhenItsKvmIsTakenOff()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm one;
        const QString first = wall.add(at(one, u"One"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, first).state, u"online"_s);
        const QSignalSpy changed(&wall, &LocalWall::changed);
        secrets.forgetsNothing = true;
        const base::Result<void> taken = wall.remove(first);
        secrets.forgetsNothing = false;
        QCOMPARE(codeOf(taken), std::string("password_stayed"));
        const QString said = QString::fromStdString(taken.error().message);
        QVERIFY2(said.startsWith(u"\"One\" is off the wall, but Windows did not let go of its saved password"_s),
                 qPrintable(said));
        QVERIFY2(said.contains(u"\"QKVM Desktop: kvm:%1\""_s.arg(first)), qPrintable(said));
        QVERIFY(!said.contains(u"secret"_s));
        QCOMPARE(changed.count(), 1);
        QVERIFY(wall.kvms().isEmpty());
        QVERIFY(!statusOf(wall).contains(first));
        QVERIFY(core::Settings(file).remembered().kvms.isEmpty());
        QVERIFY(secrets.all.contains(LocalWall::secretOf(first)));
        // (Its id is given to no card while its record stands.)
        const QString second = wall.add(at(one, u"Again"_s), u"secret"_s).value();
        QVERIFY(second != first);
        QVERIFY(wall.remove(second).ok());
        QVERIFY(!secrets.all.contains(LocalWall::secretOf(second)));
    }

    // A server taken off the wall takes with it what stood for it of a start into BIOS setup that may have left its
    // override set, a queued one too (outside review's confirm round of 0.1.2, D1): its card is gone, and so is the
    // record. Another server's stays.
    void aServerTakenOffTakesItsBiosSetupRecordWithIt()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::DriverPaces paces = quickDrivers();
        paces.redfish.overrides = std::make_shared<core::SetupOverrides>();
        LocalWall wall(settings, secrets, paces);
        OwnKvm one;
        one.kind = u"redfish"_s;
        one.address = u"https://127.0.0.1:1"_s;
        one.name = u"One"_s;
        OwnKvm other = one;
        other.address = u"https://127.0.0.1:2"_s;
        other.name = u"Other"_s;
        const base::Result<QString> first = wall.add(one, u"secret"_s);
        QVERIFY2(first.ok(), codeOf(first).c_str());
        QVERIFY(wall.add(other, u"secret"_s).ok());
        const QDateTime later = QDateTime::currentDateTimeUtc().addSecs(60);
        static_cast<void>(paces.redfish.overrides->mayBeSet(QUrl(one.address), QString(), later));
        paces.redfish.overrides->markQueued(QUrl(one.address), QString());
        static_cast<void>(paces.redfish.overrides->mayBeSet(QUrl(other.address), QString(), later));
        paces.redfish.overrides->markQueued(QUrl(other.address), QString());
        QVERIFY(wall.remove(first.value()).ok());
        QVERIFY2(!paces.redfish.overrides->standing(QUrl(one.address), QString()).has_value(),
                 "a server taken off the wall left its BIOS setup record standing");
        QVERIFY(paces.redfish.overrides->standing(QUrl(other.address), QString()).has_value());
    }

    // And what stood for a server on no card of the wall (taken off by a version before, or by a file that replaced the
    // list), its doubt over, goes as the wall's list changes; one whose doubt lasts stays, as does a server's on a
    // card.
    void aRecordOfAServerOnNoCardGoesAsTheListChanges()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::DriverPaces paces = quickDrivers();
        paces.redfish.overrides = std::make_shared<core::SetupOverrides>();
        LocalWall wall(settings, secrets, paces);
        OwnKvm one;
        one.kind = u"redfish"_s;
        one.address = u"https://127.0.0.1:1"_s;
        one.name = u"One"_s;
        QVERIFY(wall.add(one, u"secret"_s).ok());
        const QDateTime over = QDateTime::currentDateTimeUtc().addSecs(-60);
        const QUrl gone(u"https://127.0.0.1:3"_s);
        const QUrl lasting(u"https://127.0.0.1:4"_s);
        static_cast<void>(paces.redfish.overrides->mayBeSet(QUrl(one.address), QString(), over));
        static_cast<void>(paces.redfish.overrides->mayBeSet(gone, QString(), over));
        static_cast<void>(paces.redfish.overrides->mayBeSet(lasting, QString(), over.addSecs(600)));
        OwnKvm other = one;
        other.address = u"https://127.0.0.1:2"_s;
        other.name = u"Other"_s;
        QVERIFY(wall.add(other, u"secret"_s).ok());
        QVERIFY2(!paces.redfish.overrides->standing(gone, QString()).has_value(),
                 "a record of a server on no card, its doubt over, stayed as the list changed");
        QVERIFY(paces.redfish.overrides->standing(lasting, QString()).has_value());
        QVERIFY(paces.redfish.overrides->standing(QUrl(one.address), QString()).has_value());
    }

    // But not while the wall's list is one that could not be read: settings that were there and unreadable at the start
    // (held by another program for longer than it is tried, damaged) begin as a wall of no cards, and a card added then
    // is no proof that a server is on no card any more. Every record stays, those marked queued above all, and comes
    // back with its card once the file is read again (outside review of the prune, M2).
    void noRecordGoesAsTheListChangesWhileItsListCouldNotBeRead()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        {
            QFile damaged(file);
            QVERIFY(damaged.open(QIODevice::WriteOnly));
            damaged.write("{\"kvms\": [{\"id\": ");
        }
        core::Settings settings(file);
        QVERIFY(settings.wasUnreadable());
        QVERIFY(settings.putAsideWhatCouldNotBeRead().ok());
        MemorySecrets secrets;
        core::DriverPaces paces = quickDrivers();
        paces.redfish.overrides = std::make_shared<core::SetupOverrides>();
        const QDateTime over = QDateTime::currentDateTimeUtc().addSecs(-60);
        const QUrl queued(u"https://127.0.0.1:3"_s);
        const QUrl doubted(u"https://127.0.0.1:4"_s);
        static_cast<void>(paces.redfish.overrides->mayBeSet(queued, QString(), over));
        static_cast<void>(paces.redfish.overrides->markQueued(queued, QString()));
        static_cast<void>(paces.redfish.overrides->mayBeSet(doubted, QString(), over));
        LocalWall wall(settings, secrets, paces);
        OwnKvm one;
        one.kind = u"redfish"_s;
        one.address = u"https://127.0.0.1:1"_s;
        one.name = u"One"_s;
        QVERIFY(wall.add(one, u"secret"_s).ok());
        QVERIFY2(paces.redfish.overrides->standing(queued, QString()).value_or(core::SetupOverrides::Left{}).queued,
                 "a queued record went as a list that could not be read changed");
        QVERIFY2(paces.redfish.overrides->standing(doubted, QString()).has_value(),
                 "a record went as a list that could not be read changed");
        QCOMPARE(paces.redfish.overrides->all().size(), 2);
    }

    void eachKvmFailsByItself()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm there;
        const core::testing::NobodyThere nobody;
        OwnKvm away;
        away.address = nobody.address();
        away.name = u"Away"_s;
        const QString up = wall.add(at(there, u"There"_s), u"secret"_s).value();
        const QString down = wall.add(away, u"secret"_s).value();
        const MadeUpKvm refusing;
        const QString wrong = wall.add(at(refusing, u"Wrong password"_s), u"not it"_s).value();

        QCOMPARE(settled(wall, up).state, u"online"_s);
        const core::Status gone = settled(wall, down);
        QCOMPARE(gone.state, u"offline"_s);
        QCOMPARE(gone.errorMessage, u"Device is unreachable"_s);
        QCOMPARE(settled(wall, wrong).state, u"auth"_s);
        // The wall of the others is as ever: a picture of the one that is there, and none of the rest.
        QVERIFY(answerTo<core::Snapshot>([&](auto done) { wall.askSnapshot(up, 400, 1, {}, std::move(done)); }).ok());
        QCOMPARE(answerTo<core::Snapshot>([&](auto done) { wall.askSnapshot(down, 400, 1, {}, std::move(done)); })
                     .error()
                     .code,
                 std::string("unreachable"));
        QCOMPARE(
            answerTo<core::Snapshot>([&](auto done) { wall.askSnapshot(u"nobody"_s, 400, 1, {}, std::move(done)); })
                .error()
                .code,
            std::string("not_found"));
    }

    // What was asked for a KVM of the wall is held to what the wall knew it by when it was asked (Action::ownMark, as
    // its card names it: Machine::ownMark), at the moment it would go: where an edit made it another since, nothing
    // goes, however soon after (the outside review of 0.2.1). And keys for one computer of several go to its driver
    // named so, a saved action's too, which holds them to its switch.
    void whatWasAskedOfAKvmGoesOnlyWhereTheWallKnowsItAsItWas()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.stand->keepsLines = true; // (as a real kvmd's web server keeps them: KvmdDevice::act)
        MadeUpKvm other;
        other.ports = {true, true};
        other.stand->keepsLines = true;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        const core::Wall seen = wallOf(wall);
        QCOMPARE(seen.machines.size(), 1);
        const core::Machine machine = seen.machines.constFirst();
        QCOMPARE(machine.ownMark, wall.markOf(wall.kvms().constFirst()));
        QVERIFY(machine.ownMark.contains(kvm.stand->address()));
        const core::Status now = settled(wall, id);
        QCOMPARE(now.shownPort, 0);
        QVERIFY(now.severalInputs);
        const core::SavedAction lock =
            wall.actions().add(core::OwnActions::Typed{u"Lock"_s, false, u"MetaLeft,KeyL"_s, {}, false, false}).value();
        // Aimed as the menu aims it: with the wall's mark of it, and the computer on screen as it was then.
        const auto aimed = [&](const core::Action& action) {
            return core::aimed(action, machine, &now).value_or(core::Action{});
        };
        QCOMPARE(aimed(core::Action::run(lock)).input, std::optional<int>(0));
        QVERIFY(doneBy(wall, id, aimed(core::Action::run(lock))).ok());
        QCOMPARE(kvm.did, QList<QByteArray>{"keys MetaLeft,KeyL"_ba});
        kvm.shown = 1;
        QCOMPARE(codeOf(doneBy(wall, id, aimed(core::Action::run(lock)))), std::string("input_changed"));
        QCOMPARE(kvm.did.size(), 1);
        kvm.shown = 0;
        // Edited to another address: what was asked before goes nowhere, at once, and nothing reaches either KVM.
        core::OwnKvm moved = wall.kvms().constFirst();
        moved.address = other.stand->address();
        QVERIFY(wall.change(id, moved, u"secret"_s).ok());
        for (const core::Action& asked :
             {aimed(core::Action::press(u"ShiftLeft"_s)), aimed(core::Action::plain(u"reboot"_s))}) {
            const auto refused = doneBy(wall, id, asked);
            QCOMPARE(codeOf(refused), std::string(core::notWhereItWas));
            QCOMPARE(QString::fromStdString(refused.error().message), QString::fromLatin1(core::notWhereItWasSaid));
        }
        QVERIFY(kvm.did.size() == 1 && other.did.isEmpty());
        // (Asked without a mark, as before; and with the one it has now.)
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QVERIFY(doneBy(wall, id, core::Action::plain(u"reboot"_s)).ok());
        const core::Machine there = wallOf(wall).machines.constFirst();
        QVERIFY(there.ownMark != machine.ownMark);
        QVERIFY(doneBy(wall, id, core::aimed(core::Action::plain(u"reboot"_s), there, nullptr).value_or(core::Action{}))
                    .ok());
        QCOMPARE(other.did, (QList<QByteArray>{"reboot"_ba, "reboot"_ba}));
        // An edit of the user it signs in as, at the same address, is another KVM to it as well.
        core::OwnKvm otherUser = wall.kvms().constFirst();
        otherUser.user = u"operator"_s;
        QVERIFY(wall.change(id, otherUser, u"secret"_s).ok());
        QCOMPARE(codeOf(doneBy(wall, id,
                               core::aimed(core::Action::plain(u"reboot"_s), there, nullptr).value_or(core::Action{}))),
                 std::string(core::notWhereItWas));
        QCOMPARE(other.did.size(), 2);
        // Keys named for one computer of several go to no family whose driver does not ask which is on screen (as the
        // web's `reads_input`): refused, nothing sent (and nothing asked of the address, which is none of a test's).
        OwnKvm jet;
        jet.address = u"http://192.0.2.9"_s;
        jet.name = u"Rack JetKVM"_s;
        jet.kind = u"jetkvm"_s;
        const QString jetId = wall.add(jet, u"secret"_s).value();
        core::Action named = core::Action::press(u"ShiftLeft"_s);
        named.input = 0;
        for (core::Action keys : {named, core::Action::type(u"x"_s, false), core::Action::plain(u"ctrl_alt_del"_s)}) {
            keys.input = 1;
            QCOMPARE(codeOf(doneBy(wall, jetId, keys)), std::string("input_changed"));
        }
    }

    // The review of the 0.2.1 round, L4 and L2: a KVM that keyboard and mouse are held on, and whose input is asked
    // about every second (MachineControl::useInputLook), is looked at by an asking of it alone (askStatusAt), however
    // fresh what is known of it; once; and no other KVM of the wall is looked at for it, however stale it is.
    void aKvmAskedAboutAloneIsLookedAtHoweverFreshItIs()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::KvmdDevice::Pace pace = quick();
        pace.freshMs = 60'000;
        LocalWall wall(settings, secrets, pace);
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, id).shownPort, 0);
        // (The first look of a driver of a KVM with a switch says nothing of its picture, and is looked over again at
        // the next asking: the sixth re-check of the outside review of 0.2.1, u2.7. Once that look has said it, the
        // KVM is fresh.)
        QTRY_VERIFY_WITH_TIMEOUT(statusOf(wall).value(id).signal.has_value(), 60000);
        kvm.shown = 1;
        QCOMPARE(statusOf(wall).value(id).shownPort, 0);
        QCOMPARE(statusAt(wall, {id}).value(id).shownPort, 1);
        // (A look that found another computer on screen says nothing of its picture, and is looked over again at the
        // next asking: the fifth re-check of the outside review of 0.2.1, u2.7. Once that look has said it, the KVM is
        // fresh.)
        QTRY_VERIFY_WITH_TIMEOUT(!statusOf(wall).value(id).videoUnsure, 60000);
        QCOMPARE(statusOf(wall).value(id).shownPort, 1);
        kvm.shown = 0;
        QCOMPARE(statusOf(wall).value(id).shownPort, 1);
        // (Nor of a KVM that is not on the wall.)
        QCOMPARE(statusAt(wall, {u"0badc0de"_s}).value(id).shownPort, 1);
    }

    void aKvmAskedAboutAloneIsTheOnlyOneLookedAt()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::KvmdDevice::Pace pace = quick();
        pace.freshMs = 150;
        LocalWall wall(settings, secrets, pace);
        MadeUpKvm held;
        MadeUpKvm other;
        held.ports = {true, true};
        const QString heldId = wall.add(at(held, u"Rack KVM"_s), u"secret"_s).value();
        const QString otherId = wall.add(at(other, u"NAS KVM"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, heldId).shownPort, 0);
        static_cast<void>(settled(wall, otherId));
        // Both are stale by now. An asking of one of them alone looks at that one, and at nothing else of the wall.
        QTest::qWait(400);
        const auto looks = [](const MadeUpKvm& kvm) { return kvm.asked("/api/hid"); };
        const int heldBefore = looks(held);
        const int otherBefore = looks(other);
        held.shown = 1;
        QCOMPARE(statusAt(wall, {heldId}).value(heldId).shownPort, 1);
        // (Answered once its switch has said that, its look goes on: the outside re-check of 0.2.1, n2.3.)
        QVERIFY(QTest::qWaitFor([&] { return looks(held) > heldBefore; }, 5000));
        QCOMPARE(looks(other), otherBefore);
        QCOMPARE(statusAt(wall, {heldId}).value(otherId).state, u"online"_s); // (as last known)
        QCOMPARE(looks(other), otherBefore);
        // Whereas the wall's own asking looks at every one that is stale.
        QTest::qWait(300);
        static_cast<void>(statusOf(wall));
        QVERIFY(looks(other) > otherBefore);
    }

    // The outside re-check of 0.2.1, n2.3: such an asking is answered once the KVM's switch has said which input it
    // shows, and not held until every other part of its look is in. On a KVM whose /api/info answers slowly, keys held
    // for the input it showed were given back only at the look's patience, or once that answer came. And asked again
    // while that look is still under way, its switch is read anew beside it, and that answers. (Red before: the input
    // it showed before, said at the look's patience.) The info answer is held by the test until both askings were
    // answered, and not by a clock the test's own time can outrun: an asking answered while it is held was answered by
    // the switch, which says it was read for it (the second re-check of the outside review of 0.2.1, r2.9: a loaded
    // PC took over a second, and the switch's answer came before the stand-in had counted the info request on its own
    // line).
    void aKvmAskedAboutAloneSaysItsInputAtOnceThoughTheRestOfItsLookIsSlow()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::KvmdDevice::Pace pace = quick();
        pace.freshMs = 60'000;
        pace.quietMs = 30'000;
        pace.transferMs = 30'000;
        // (Room for the switch's answer on a busy PC; a look that ends at its patience says the input was not read.)
        pace.lookPatienceMs = 8000;
        LocalWall wall(settings, secrets, pace);
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, id).shownPort, 0);
        // From here on its info comes once the test lets it.
        const auto infoHeld = std::make_shared<std::atomic<bool>>(true);
        Answered slowInfo = good({{u"health"_s, QJsonObject{}}});
        slowInfo.held = infoHeld;
        kvm.instead["/api/info"_ba] = slowInfo;
        const int infoBefore = kvm.asked("/api/info");
        kvm.shown = 1;
        const core::Status first = statusAt(wall, {id}).value(id);
        QCOMPARE(first.shownPort, 1);
        // (Said by its switch: an asking that ended at the look's patience says it was not read.)
        QVERIFY(!first.inputNotRead);
        QVERIFY(infoHeld->load());
        // (Its info goes out on a line of its own: counted when the stand-in has it.)
        QVERIFY(
            QTest::qWaitFor([&] { return kvm.asked("/api/info") == infoBefore + 1; }, 30'000)); // (its look under way)
        const int switchBefore = kvm.asked("/api/switch");
        kvm.shown = 0;
        const core::Status second = statusAt(wall, {id}).value(id);
        QCOMPARE(second.shownPort, 0);
        QVERIFY(!second.inputNotRead);
        QVERIFY(infoHeld->load());
        QCOMPARE(kvm.asked("/api/switch"), switchBefore + 1);
        QCOMPARE(kvm.asked("/api/info"), infoBefore + 1); // (no other look begun beside it)
        infoHeld->store(false);
    }

    // The review of the 0.2.1 re-check's fixes, M2(b): a KVM asked about alone whose switch does not answer within the
    // look's patience is answered with the input known before, and its row says that input was not read for it
    // (Status::inputNotRead), so that it is no word of the input to keyboard and mouse held on it. One whose switch
    // answers says it was read.
    void aKvmAskedAboutAloneWhoseSwitchDoesNotAnswerInTimeSaysItsInputWasNotRead()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::KvmdDevice::Pace pace = quick();
        pace.freshMs = 60'000;
        pace.quietMs = 30'000;
        pace.transferMs = 30'000;
        pace.lookPatienceMs = 800;
        LocalWall wall(settings, secrets, pace);
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, id).shownPort, 0);
        const core::Status read = statusAt(wall, {id}).value(id);
        QCOMPARE(read.shownPort, 0);
        QVERIFY(!read.inputNotRead);
        kvm.switchAfterMs = 6000;
        kvm.shown = 1;
        const core::Status late = statusAt(wall, {id}).value(id);
        QCOMPARE(late.shownPort, 0);
        QVERIFY(late.inputNotRead);
    }

    // A server's controller is kept for one server (OwnKvm::machine): an edit with its password that signs in for
    // another server at the same address, as the same user, by the same certificate, makes it another to what was
    // asked before, as an edit of its address does (the outside review of 0.2.1, 2.7). Nothing goes, at once.
    void whatWasAskedOfAServerGoesNowhereOnceItsControllerIsKeptForAnother()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        OwnKvm server;
        server.kind = u"redfish"_s;
        server.address = u"https://127.0.0.1:1"_s;
        server.name = u"Rack server"_s;
        server.machine = u"00000000-0000-4000-8000-000000000001"_s;
        const base::Result<QString> added = wall.add(server, u"secret"_s);
        QVERIFY2(added.ok(), codeOf(added).c_str());
        const QString& id = added.value();
        const core::Machine machine = wallOf(wall).machines.constFirst();
        QCOMPARE(machine.ownMark, wall.markOf(wall.kvms().constFirst()));
        core::OwnKvm another = wall.kvms().constFirst();
        another.machine = u"00000000-0000-4000-8000-000000000002"_s;
        QVERIFY(wall.change(id, another, u"secret"_s).ok());
        QCOMPARE(wall.kvms().constFirst().machine, another.machine);
        QCOMPARE(wall.kvms().constFirst().address, server.address);
        const core::Machine there = wallOf(wall).machines.constFirst();
        QVERIFY(there.ownMark != machine.ownMark);
        for (const char* kind : {"power_off", "reset"}) {
            const core::Action asked = core::Action::plain(QString::fromLatin1(kind));
            const std::optional<core::Action> aimed = core::aimed(asked, machine, nullptr);
            QVERIFY(aimed && aimed->ownMark == machine.ownMark);
            QCOMPARE(codeOf(doneBy(wall, id, *aimed)), std::string(core::notWhereItWas));
        }
    }

    // ...and so is one that gives no number of its own (known by its controller's alone) that is signed in to for
    // another node of that controller (the place its controller keeps its computer at, OwnKvm::serverPlace); where the
    // place was none before, or the server gives its number (which tells it wherever it stands), nothing is held back.
    // (The outside review of 0.2.1, 2.7: the mark was the same whichever node was taken.)
    void whatWasAskedOfAServerThatGivesNoNumberGoesNowhereOnceItsPlaceIsKeptForAnotherNode()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        OwnKvm server;
        server.kind = u"redfish"_s;
        server.address = u"https://127.0.0.1:1"_s;
        server.name = u"Rack node"_s;
        server.machine = QString(core::redfish::saidNone) + QString(32, u'a');
        const base::Result<QString> added = wall.add(server, u"secret"_s);
        QVERIFY2(added.ok(), codeOf(added).c_str());
        const QString& id = added.value();
        const auto aimedAt = [&wall](const char* kind) {
            const core::Machine machine = wallOf(wall).machines.constFirst();
            const std::optional<core::Action> aimed =
                core::aimed(core::Action::plain(QString::fromLatin1(kind)), machine, nullptr);
            return std::pair{machine, aimed};
        };
        const auto changedTo = [&](const QString& place, bool amongSeveral) {
            core::OwnKvm node = wall.kvms().constFirst();
            node.serverPlace = {place, amongSeveral};
            return wall.change(id, node, u"secret"_s);
        };
        // A place found where none was kept: the same node, as it learns where it stands.
        const auto [learning, learned] = aimedAt("power_off");
        QVERIFY(learned);
        QVERIFY(changedTo(u"/redfish/v1/Systems/1"_s, false).ok());
        QCOMPARE(wallOf(wall).machines.constFirst().ownMark, learning.ownMark);
        // That its controller lists several is no other node either.
        QVERIFY(changedTo(u"/redfish/v1/Systems/1"_s, true).ok());
        QCOMPARE(wallOf(wall).machines.constFirst().ownMark, learning.ownMark);
        // Another place: another node of it.
        const auto [machine, aimed] = aimedAt("power_off");
        QVERIFY(aimed && aimed->ownMark == machine.ownMark);
        QVERIFY(changedTo(u"/redfish/v1/Systems/2"_s, true).ok());
        QCOMPARE(wall.kvms().constFirst().serverPlace.place, u"/redfish/v1/Systems/2"_s);
        QVERIFY(wallOf(wall).machines.constFirst().ownMark != machine.ownMark);
        QCOMPARE(codeOf(doneBy(wall, id, *aimed)), std::string(core::notWhereItWas));
    }

    void somethingIsDoneToAKvmOfTheWall()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        MadeUpKvm kvm;
        kvm.atx = true;
        kvm.toWake = {QJsonObject{{u"mac"_s, u"AA:BB:CC:DD:EE:01"_s}, {u"name"_s, u"nas"_s}}};
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QVERIFY(doneBy(wall, id, core::Action::plain(u"atx_power"_s)).ok());
        QCOMPARE(kvm.did, QList<QByteArray>{"atx power"_ba});
        const auto targets =
            answerTo<QList<core::WakeTarget>>([&](auto done) { wall.askWakeTargets(id, {}, std::move(done)); });
        QCOMPARE(targets.value().size(), 1);
        // To one that is not on the wall, nothing; and a wall for which no action was saved hands
        // none out, and runs none (test_own_actions.cpp has the ones that are saved).
        QCOMPARE(doneBy(wall, u"nobody"_s, core::Action::plain(u"atx_power"_s)).error().code, std::string("not_found"));
        QVERIFY(answerTo<QList<core::SavedAction>>([&](auto done) { wall.askSavedActions(std::move(done)); })
                    .value()
                    .isEmpty());
        QCOMPARE(doneBy(wall, id, core::Action::run(core::SavedAction{})).error().code, std::string("not_found"));
        QCOMPARE(kvm.did.size(), 1);
        // A KVM of a family this build does not speak to is not added: it would be written and not
        // read back.
        core::OwnKvm ofAnother = at(kvm, u"An Intel AMT machine"_s);
        ofAnother.kind = u"a-later-family"_s;
        QCOMPARE(wall.add(ofAnother, u"secret"_s).error().code, std::string("invalid"));
        // What the KVM's driver says may have been done, the wall says too.
        QVERIFY(wall.mayHaveBeenDone(id, base::Error{"dropped", ""}));
        QVERIFY(wall.mayHaveBeenDone(id, base::Error{"action_unknown", ""}));
        QVERIFY(!wall.mayHaveBeenDone(id, base::Error{"unreachable", ""}));
        // Of a KVM that is not on the wall (taken off meanwhile), the word of every family the program
        // speaks to, yes where any of them says yes: the wall's own refusal ("not_found") was before
        // anything went out.
        QVERIFY(wall.mayHaveBeenDone(u"nobody"_s, base::Error{"dropped", ""}));
        QVERIFY(wall.mayHaveBeenDone(u"nobody"_s, base::Error{"action_unknown", ""}));
        QVERIFY(!wall.mayHaveBeenDone(u"nobody"_s, base::Error{"not_found", ""}));
        QVERIFY(!wall.mayHaveBeenDone(u"nobody"_s, base::Error{"unreachable", ""}));
    }

    void noKvmOfTheWallHandsOutAWayIntoItsConsole()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        // Refused; and later, as everything is answered: never from inside the asking.
        QList<base::Result<QUrl>> ways;
        wall.askConsole(id, {}, [&](const base::Result<QUrl>& way) { ways.append(way); });
        QVERIFY(ways.isEmpty());
        QTRY_COMPARE(ways.size(), 1);
        QVERIFY(!ways.constFirst().ok());
        QCOMPARE(ways.constFirst().error().code, std::string("no_console"));
        QCOMPARE(ways.constFirst().error().message,
                 std::string("This device does not hand out a way into its console"));
        // The KVM was asked nothing for it, so nothing of it is left open.
        QVERIFY(kvm.stand->asked.isEmpty());
        QVERIFY(!wall.mayHaveBeenDone(id, ways.constFirst().error()));
    }

    void oneThingAtATimeGoesToAKvm()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        MadeUpKvm kvm;
        kvm.atx = true;
        MadeUpKvm other;
        other.atx = true;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        const QString beside = wall.add(at(other, u"Beside"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        Answered late = good();
        late.afterMs = 600;
        kvm.first["/api/atx/click"_ba].append(late);

        QList<base::Result<core::Done>> firstDone;
        wall.act(id, core::Action::plain(u"atx_power_long"_s),
                 [&](const base::Result<core::Done>& result) { firstDone.append(result); });
        // A second while the first is out is refused in the server's words: a power button
        // pressed twice undoes the first press. Another KVM is another matter.
        const auto second = doneBy(wall, id, core::Action::plain(u"atx_power"_s));
        QVERIFY(!second.ok());
        QCOMPARE(second.error().code, std::string("busy"));
        QCOMPARE(
            second.error().message,
            std::string("Something else is being done to \"Build server\" at this moment. Wait for it to finish."));
        QVERIFY(doneBy(wall, beside, core::Action::plain(u"atx_power"_s)).ok());
        // Nor is it taken off the wall under what is being done to it.
        QCOMPARE(wall.remove(id).error().code, std::string("busy"));
        QTRY_COMPARE(firstDone.size(), 1);
        QVERIFY(firstDone.constFirst().ok());
        QCOMPARE(kvm.asked("/api/atx/click"), 1);
        // And after it the next.
        QVERIFY(doneBy(wall, id, core::Action::plain(u"atx_power"_s)).ok());
        QVERIFY(wall.remove(id).ok());
    }

    void theWallIsPutInAnOrder()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm one;
        const MadeUpKvm two;
        const MadeUpKvm three;
        const QString a = wall.add(at(one, u"A"_s), u"secret"_s).value();
        const QString b = wall.add(at(two, u"B"_s), u"secret"_s).value();
        const QString c = wall.add(at(three, u"C"_s), u"secret"_s).value();
        const QSignalSpy changed(&wall, &LocalWall::changed);
        // Those named first, as named and each once; one that is nobody's is passed over; the
        // rest after them as they stood.
        const auto order =
            answerTo<QStringList>([&](auto done) { wall.arrange({c, u"nobody"_s, a, c}, std::move(done)); });
        QVERIFY(order.ok());
        QCOMPARE(order.value(), (QStringList{c, a, b}));
        QCOMPARE(changed.count(), 1);
        const core::Wall is = wallOf(wall);
        QCOMPARE(is.machines.at(0).id, c);
        QCOMPARE(is.machines.at(1).id, a);
        QCOMPARE(is.machines.at(2).id, b);
        core::Settings again(file);
        QCOMPARE(again.remembered().kvms.constFirst().id, c);
        // And the KVMs are spoken to as before.
        QCOMPARE(settled(wall, a).state, u"online"_s);
    }

    void whatAKvmThatIsTakenOffStillAnswersReachesNobody()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        MadeUpKvm kvm;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        // A picture and the computers it can wake are asked for, and it takes its time over both.
        kvm.pictureAfterMs = 300;
        Answered late = good({{u"devices"_s, QJsonArray{QJsonObject{{u"mac"_s, u"AA:BB:CC:DD:EE:01"_s}}}}});
        late.afterMs = 300;
        kvm.first["/api/wol/list"_ba].append(late);
        QList<base::Result<core::Snapshot>> pictures;
        QList<base::Result<QList<core::WakeTarget>>> targets;
        const auto picture = [&pictures](const base::Result<core::Snapshot>& answer) { pictures.append(answer); };
        wall.askSnapshot(id, 400, 1, {}, picture);
        wall.askWakeTargets(
            id, {}, [&targets](const base::Result<QList<core::WakeTarget>>& answer) { targets.append(answer); });
        QTRY_VERIFY(kvm.asked("/api/streamer/snapshot") == 1 && kvm.asked("/api/wol/list") == 1);
        QVERIFY(wall.remove(id).ok());
        // Whoever asked is told by the wall that the KVM is not there: later, and once.
        QVERIFY(pictures.isEmpty() && targets.isEmpty());
        QTRY_VERIFY(pictures.size() == 1 && targets.size() == 1);
        QCOMPARE(pictures.constFirst().error().code, std::string("not_found"));
        QCOMPARE(pictures.constFirst().error().message, std::string("Unknown device"));
        QCOMPARE(targets.constFirst().error().code, std::string("not_found"));
        // And what the KVM answers after that is nobody's.
        QTest::qWait(700);
        QCOMPARE(pictures.size(), 1);
        QCOMPARE(targets.size(), 1);

        // Nor an answer its driver had ready, to be handed over a turn of the loop later. Of a
        // KVM that is away, whoever asks for a picture is told so at once, by its driver.
        const core::testing::NobodyThere nobody;
        OwnKvm away;
        away.address = nobody.address();
        const QString gone = wall.add(away, u"secret"_s).value();
        QCOMPARE(settled(wall, gone).state, u"offline"_s);
        const auto told =
            answerTo<core::Snapshot>([&](auto done) { wall.askSnapshot(gone, 400, 1, {}, std::move(done)); });
        QCOMPARE(told.error().code, std::string("unreachable"));
        // Asked again, and taken off before the loop has turned: the wall's word, not the driver's.
        wall.askSnapshot(gone, 400, 1, {}, picture);
        QVERIFY(wall.remove(gone).ok());
        QTest::qWait(300);
        QCOMPARE(pictures.size(), 2);
        QCOMPARE(pictures.constLast().error().code, std::string("not_found"));
        QVERIFY(secrets.all.isEmpty());
    }

    void aKvmOfTheWallIsChanged()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm before;
        MadeUpKvm kvm;
        const MadeUpKvm after;
        QVERIFY(wall.add(at(before, u"Before"_s), u"secret"_s).ok());
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QVERIFY(wall.add(at(after, u"After"_s), u"secret"_s).ok());
        QCOMPARE(settled(wall, id).state, u"online"_s);
        const QSignalSpy changed(&wall, &LocalWall::changed);

        // Another name and group: in its place on the wall, under the wall's own name for it,
        // whatever stands in what was handed over.
        OwnKvm as = at(kvm, u"Database"_s, u"Rack 2"_s);
        as.id = u"whatever"_s;
        QVERIFY(wall.change(id, as, std::nullopt).ok());
        QCOMPARE(changed.count(), 1);
        QCOMPARE(wall.kvms().size(), 3);
        QCOMPARE(wall.kvms().at(1).id, id);
        QCOMPARE(wallOf(wall).machines.at(1).name, u"Database"_s);
        QCOMPARE(wallOf(wall).machines.at(1).group, u"Rack 2"_s);
        QCOMPARE(core::Settings(file).remembered().kvms.at(1).name, u"Database"_s);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("secret", kvm.stand->address()));
        QCOMPARE(secrets.keeps, 3);
        // Its driver is the one it was: at its next look it is signed in as before.
        const qsizetype asked = kvm.stand->asked.size();
        QTest::qWait(quick().freshMs + 100);
        QCOMPARE(statusOf(wall).value(id).state, u"online"_s);
        QTRY_VERIFY(kvm.stand->asked.size() > asked);
        QTest::qWait(150);
        QCOMPARE(kvm.signIns, 1);
        // The same once more changes nothing, and nothing is said.
        QVERIFY(wall.change(id, as, std::nullopt).ok());
        QCOMPARE(changed.count(), 1);

        // Another password: kept in the place of the one before, and a new driver signs in with it.
        kvm.password = u"another one"_s;
        QVERIFY(wall.change(id, as, u"another one"_s).ok());
        QCOMPARE(changed.count(), 2);
        QCOMPARE(secrets.all.size(), 3);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("another one", kvm.stand->address()));
        // (Said to the first who asks, by the look of the new driver: this looked for
        // "connecting" here first, as an ask said it before its own look had answered.)
        QCOMPARE(statusOf(wall).value(id).state, u"online"_s);
        QCOMPARE(kvm.signIns, 2);
        QCOMPARE(kvm.last("/api/auth/login")->body, "user=admin&passwd=another%20one"_ba);

        // Another address, and no password with it: the one that is kept does not go there,
        // whoever asks the wall. (This KVM is known by nothing, and so known nowhere else.)
        MadeUpKvm moved;
        moved.password = u"another one"_s;
        const OwnKvm stays = wall.kvms().at(1);
        as.address = moved.stand->address();
        const auto refused = wall.change(id, as, std::nullopt);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("password_needed"));
        QCOMPARE(refused.error().message,
                 std::string("There is nothing to know this device by at another address. Type its password to use it "
                             "there."));
        QCOMPARE(changed.count(), 2);
        QCOMPARE(wall.kvms().at(1), stays);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("another one", kvm.stand->address()));
        // Its driver is the one it was, and nothing was asked where it was to go.
        QTest::qWait(quick().freshMs + 100);
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QCOMPARE(kvm.signIns, 2);
        QVERIFY(moved.stand->asked.isEmpty());
        QCOMPARE(moved.stand->lines, 0);

        // With its password given for that address: saved for it, and its driver speaks to it there.
        QVERIFY(wall.change(id, as, u"another one"_s).ok());
        QCOMPARE(changed.count(), 3);
        QCOMPARE(wallOf(wall).machines.at(1).host, u"127.0.0.1:%1"_s.arg(moved.stand->serverPort()));
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("another one", moved.stand->address()));
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QCOMPARE(moved.signIns, 1);
        QCOMPARE(core::Settings(file).remembered().kvms.at(1), wall.kvms().at(1));
    }

    void aKvmIsNotChangedIntoAnotherOfTheWall()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm one;
        const MadeUpKvm other;
        const QString id = wall.add(at(one, u"One"_s), u"secret"_s).value();
        QVERIFY(wall.add(at(other, u"Other"_s), u"secret"_s).ok());
        const QList<OwnKvm> before = wall.kvms();
        const QSignalSpy changed(&wall, &LocalWall::changed);
        // Not to where another one is.
        OwnKvm as = before.constFirst();
        as.address = other.stand->address();
        auto refused = wall.change(id, as, u"another one"_s);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("duplicate"));
        QCOMPARE(refused.error().message, std::string("This device is already on the wall"));
        // And one that is not on the wall is not changed, nor put there by it.
        refused = wall.change(u"00000000"_s, as, std::nullopt);
        QCOMPARE(refused.error().code, std::string("not_found"));
        QCOMPARE(refused.error().message, std::string("Unknown device"));
        QCOMPARE(wall.kvms(), before);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("secret", one.stand->address()));
        QCOMPARE(secrets.all.size(), 2);
        QVERIFY(changed.isEmpty());
    }

    void whatCannotBeWrittenDownIsNotChanged()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"kept/settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        const core::testing::NobodyThere nobody;
        OwnKvm encrypted;
        encrypted.address = u"https://127.0.0.1:%1"_s.arg(nobody.port());
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        const QString other = wall.add(encrypted, u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        const QList<OwnKvm> before = wall.kvms();
        const QSignalSpy changed(&wall, &LocalWall::changed);
        OwnKvm as = before.constFirst();
        as.name = u"Renamed"_s;
        const auto notSaved = [](const base::Result<void>& refused, const QString& what) {
            const QString sentence = refused.ok() ? QString() : QString::fromStdString(refused.error().message);
            return !refused.ok() && refused.error().code == "not_saved" &&
                   sentence.startsWith(what + u" could not be saved ("_s) &&
                   sentence.endsWith(u"), so nothing was changed."_s);
        };
        // Its password cannot be kept: then its name is not saved either.
        const QByteArray kept = savedFor("secret", kvm.stand->address());
        secrets.refuses = true;
        QVERIFY(notSaved(wall.change(id, as, u"another one"_s), u"The change to this device"_s));
        QCOMPARE(wall.kvms(), before);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), kept);
        secrets.refuses = false;
        // The settings cannot be written (where their folder was, a file is): then the password
        // that was kept is the kept one again.
        QVERIFY(QDir(folder.filePath(u"kept"_s)).removeRecursively());
        QFile inTheWay(folder.filePath(u"kept"_s));
        QVERIFY(inTheWay.open(QIODevice::WriteOnly));
        inTheWay.close();
        QVERIFY(notSaved(wall.change(id, as, u"another one"_s), u"The change to this device"_s));
        QCOMPARE(wall.kvms(), before);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), kept);
        // Nor a certificate, which is said in its own words: and the password is the one that was
        // saved for the KVM as it was.
        QVERIFY(notSaved(wall.knowBy(other, QByteArray(32, 'c')), u"Trusting this certificate"_s));
        QCOMPARE(wall.kvms(), before);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(other)), savedFor("secret", encrypted.address));
        // And a KVM that had no password kept has none again.
        secrets.all.remove(LocalWall::secretOf(id));
        QVERIFY(notSaved(wall.change(id, as, u"another one"_s), u"The change to this device"_s));
        QVERIFY(!secrets.all.contains(LocalWall::secretOf(id)));
        QVERIFY(changed.isEmpty());
        // Its driver is the one it was, signed in as it was.
        QTest::qWait(quick().freshMs + 100);
        QCOMPARE(statusOf(wall).value(id).state, u"online"_s);
        QTest::qWait(300);
        QCOMPARE(kvm.signIns, 1);
    }

    void aKvmsDriverIsNotReplacedUnderWhatIsBeingDoneToIt()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        MadeUpKvm kvm;
        kvm.atx = true;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        Answered late = good();
        late.afterMs = 600;
        kvm.first["/api/atx/click"_ba].append(late);
        QList<base::Result<core::Done>> done;
        wall.act(id, core::Action::plain(u"atx_power_long"_s),
                 [&](const base::Result<core::Done>& result) { done.append(result); });
        // What its driver is made of is not changed meanwhile: whoever pressed the button would
        // never hear how that ended.
        OwnKvm as = wall.kvms().constFirst();
        auto refused = wall.change(id, as, u"another one"_s);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("busy"));
        QCOMPARE(
            refused.error().message,
            std::string("Something else is being done to \"Build server\" at this moment. Wait for it to finish."));
        as.user = u"root"_s;
        QCOMPARE(wall.change(id, as, std::nullopt).error().code, std::string("busy"));
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("secret", kvm.stand->address()));
        QCOMPARE(wall.kvms().constFirst().user, u"admin"_s);
        // A new name is none of that, and is taken at any time.
        as = wall.kvms().constFirst();
        as.name = u"Renamed"_s;
        QVERIFY(wall.change(id, as, std::nullopt).ok());
        QTRY_COMPARE(done.size(), 1);
        QVERIFY(done.constFirst().ok());
        // And after it the rest.
        QVERIFY(wall.change(id, as, u"secret"_s).ok());
        QCOMPARE(settled(wall, id).state, u"online"_s);
    }

    void whoeverWaitsForAPictureIsToldToAskAgainWhenTheDriverIsReplaced()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        MadeUpKvm kvm;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        kvm.pictureAfterMs = 300;
        QList<base::Result<core::Snapshot>> pictures;
        wall.askSnapshot(id, 400, 1, {}, [&](const base::Result<core::Snapshot>& answer) { pictures.append(answer); });
        QTRY_COMPARE(kvm.asked("/api/streamer/snapshot"), 1);
        // The password is typed anew: another driver. A card that never heard of its picture
        // again would never ask for the next one.
        QVERIFY(wall.change(id, wall.kvms().constFirst(), u"secret"_s).ok());
        QVERIFY(pictures.isEmpty());
        QTRY_COMPARE(pictures.size(), 1);
        QCOMPARE(pictures.constFirst().error().code, std::string("no_stream"));
        QCOMPARE(pictures.constFirst().error().message, std::string("Connecting to the KVM"));
        // What the driver before still brings is nobody's; the next picture is the new one's.
        QTest::qWait(600);
        QCOMPARE(pictures.size(), 1);
        kvm.pictureAfterMs = 0;
        QVERIFY(QTest::qWaitFor(
            [&] {
                return answerTo<core::Snapshot>([&](auto done) { wall.askSnapshot(id, 400, 1, {}, std::move(done)); })
                    .ok();
            },
            20000));
        QCOMPARE(kvm.signIns, 2);
    }

    void aCertificateIsRememberedForAKvmThatHasOne()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        // (Nobody is at either address, and neither is ever asked: nothing looks at this wall.)
        const core::testing::NobodyThere nobody;
        const core::testing::NobodyThere nobodyEither;
        OwnKvm encrypted;
        encrypted.address = u"https://127.0.0.1:%1"_s.arg(nobody.port());
        OwnKvm plain;
        plain.address = nobodyEither.address();
        const QString id = wall.add(encrypted, u"secret"_s).value();
        const QString inTheClear = wall.add(plain, u"secret"_s).value();
        const QSignalSpy changed(&wall, &LocalWall::changed);
        const QByteArray sha256(32, 'c');
        QVERIFY(wall.knowBy(id, sha256).ok());
        QCOMPARE(changed.count(), 1);
        QVERIFY(wall.kvms().constFirst().knownByCertificate);
        QCOMPARE(wall.kvms().constFirst().certificate, sha256);
        QCOMPARE(core::Settings(file).remembered().kvms.constFirst(), wall.kvms().constFirst());
        // The same again changes nothing.
        QVERIFY(wall.knowBy(id, sha256).ok());
        QCOMPARE(changed.count(), 1);

        // The plain way shows none, so there is none to know a KVM by.
        auto refused = wall.knowBy(inTheClear, sha256);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("no_certificate"));
        QCOMPARE(refused.error().message,
                 std::string("This device is reached over plain HTTP, where there is no certificate"));
        QVERIFY(!wall.kvms().constLast().knownByCertificate);
        // What is no certificate's SHA-256 is not remembered in the place of one.
        for (const QByteArray& none : {QByteArray(), QByteArray(31, 'c'), QByteArray(33, 'c')}) {
            refused = wall.knowBy(id, none);
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string("invalid"));
            QCOMPARE(refused.error().message, std::string("This is not the SHA-256 of a certificate"));
        }
        QCOMPARE(wall.kvms().constFirst().certificate, sha256);
        QCOMPARE(wall.knowBy(u"00000000"_s, sha256).error().code, std::string("not_found"));
        QCOMPARE(changed.count(), 1);
    }

    void theKeptPasswordIsSignedInWithOnlyWhereTheKvmIsKnown()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        const MadeUpKvm elsewhere;
        const core::testing::NobodyThere nobody;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        const auto identified = [](core::OneSignIn& signer) {
            return answerTo<core::OneSignIn::Said>([&](auto done) { signer.identify(std::move(done)); });
        };
        const QString sentence =
            u"There is nothing to know this device by at another address. Type its password to use it there."_s;
        const auto needsThePassword = [&sentence](const base::Result<std::unique_ptr<core::OneSignIn>>& refused) {
            return !refused.ok() && refused.error().code == "password_needed" &&
                   QString::fromStdString(refused.error().message) == sentence;
        };

        // At the address it has, under another user name: a driver of its own, which signs in
        // with the password that is kept.
        auto signer = wall.signerIn(id, QUrl(kvm.stand->address()), u"root"_s, quickDrivers());
        QVERIFY(signer.ok());
        QCOMPARE(identified(*signer.value()).error().code, std::string("auth_failed"));
        QCOMPARE(kvm.last("/api/auth/login")->body, "user=root&passwd=secret"_ba);
        signer = wall.signerIn(id, QUrl(kvm.stand->address()), u"admin"_s, quickDrivers());
        QVERIFY(signer.ok());
        QVERIFY(identified(*signer.value()).ok());

        // A KVM that is known by nothing is known nowhere else: to another address the kept
        // password does not go, the plain way or over HTTPS.
        const QUrl encrypted(u"https://127.0.0.1:%1"_s.arg(nobody.port()));
        QVERIFY(needsThePassword(wall.signerIn(id, QUrl(elsewhere.stand->address()), u"admin"_s, quickDrivers())));
        QVERIFY(needsThePassword(wall.signerIn(id, encrypted, u"admin"_s, quickDrivers())));

        // One that is known by a certificate is known by it over HTTPS, and not the plain way.
        OwnKvm known;
        known.address = u"https://127.0.0.1:%1"_s.arg(elsewhere.stand->serverPort());
        known.knownByCertificate = true;
        known.certificate = QByteArray(32, 'c');
        const QString byCertificate = wall.add(known, u"secret"_s).value();
        QVERIFY(needsThePassword(
            wall.signerIn(byCertificate, QUrl(elsewhere.stand->address()), u"admin"_s, quickDrivers())));
        signer = wall.signerIn(byCertificate, encrypted, u"root"_s, quickDrivers());
        QVERIFY(signer.ok());
        // And there it is the KVM only by that certificate.
        QCOMPARE(signer.value()->where().address, encrypted);
        QCOMPARE(signer.value()->where().user, u"root"_s);
        QVERIFY(signer.value()->where().knownByCertificate);
        QCOMPARE(signer.value()->where().certificate, QByteArray(32, 'c'));
        // One that Windows vouches for at its address is known by nothing of its own.
        OwnKvm vouchedFor;
        vouchedFor.address = u"https://kvm.invalid"_s;
        const QString byWindows = wall.add(vouchedFor, u"secret"_s).value();
        QVERIFY(needsThePassword(wall.signerIn(byWindows, encrypted, u"admin"_s, quickDrivers())));
        // And a KVM that is not on the wall has no password kept.
        QCOMPARE(wall.signerIn(u"00000000"_s, encrypted, u"admin"_s, quickDrivers()).error().code,
                 std::string("not_found"));
        QVERIFY(elsewhere.stand->asked.isEmpty());
        QCOMPARE(elsewhere.stand->lines, 0);
    }

    void withoutItsPasswordAKvmIsChangedOnlyToWhereTheKeptOneMayGo()
    {
        // The rule of signerIn() is the wall's own: whoever changes a KVM and gives no password is
        // refused wherever the kept one may not go. (Nobody is at any of these addresses, and
        // nothing looks at this wall.)
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const core::testing::NobodyThere one;
        const core::testing::NobodyThere two;
        const core::testing::NobodyThere three;
        const auto encryptedAt = [](const core::testing::NobodyThere& nobody) {
            return u"https://127.0.0.1:%1"_s.arg(nobody.port());
        };
        const QByteArray first(32, 'c');
        const QByteArray second(32, 'd');
        const QString id = wall.add(knownAt(encryptedAt(one), first), u"secret"_s).value();
        const OwnKvm before = wall.kvms().constFirst();
        const QByteArray kept = savedFor("secret", encryptedAt(one), first);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), kept);
        const QSignalSpy changed(&wall, &LocalWall::changed);
        const std::string sentence =
            "There is nothing to know this device by at another address. Type its password to use it there.";
        const auto needsThePassword = [&](const QString& which, const OwnKvm& as) {
            const auto refused = wall.change(which, as, std::nullopt);
            return !refused.ok() && refused.error().code == "password_needed" && refused.error().message == sentence;
        };

        // Not the plain way, at another address.
        OwnKvm as = before;
        as.address = two.address();
        as.knownByCertificate = false;
        as.certificate.clear();
        QVERIFY(needsThePassword(id, as));
        // Not over HTTPS at another address as what shows another certificate, or one that
        // Windows vouches for.
        as = before;
        as.address = encryptedAt(two);
        as.certificate = second;
        QVERIFY(needsThePassword(id, as));
        as.knownByCertificate = false;
        as.certificate.clear();
        QVERIFY(needsThePassword(id, as));
        // And not at its own address under another certificate, or under none.
        as = before;
        as.certificate = second;
        QVERIFY(needsThePassword(id, as));
        as.knownByCertificate = false;
        as.certificate.clear();
        QVERIFY(needsThePassword(id, as));
        QCOMPARE(wall.kvms().constFirst(), before);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), kept);
        QVERIFY(changed.isEmpty());

        // Over HTTPS at another address, as what shows the certificate it is known by: there the
        // kept one goes, and is saved anew for that address.
        as = before;
        as.address = encryptedAt(two);
        QVERIFY(wall.change(id, as, std::nullopt).ok());
        QCOMPARE(changed.count(), 1);
        QCOMPARE(wall.kvms().constFirst().address, encryptedAt(two));
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("secret", encryptedAt(two), first));
        // Another user name, where it is, is none of this.
        as.user = u"root"_s;
        QVERIFY(wall.change(id, as, std::nullopt).ok());
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("secret", encryptedAt(two), first));
        // The one exception: a certificate somebody was shown and said yes to.
        QVERIFY(wall.knowBy(id, second).ok());
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("secret", encryptedAt(two), second));

        // One that Windows vouches for is known by nothing of its own, and so known nowhere else.
        OwnKvm vouchedFor;
        vouchedFor.address = encryptedAt(three);
        const QString byWindows = wall.add(vouchedFor, u"secret"_s).value();
        OwnKvm other = wall.kvms().constLast();
        other.address = encryptedAt(one);
        QVERIFY(needsThePassword(byWindows, other));
        QCOMPARE(secrets.all.value(LocalWall::secretOf(byWindows)), savedFor("secret", encryptedAt(three)));
        // With its password given, any of these is taken: whoever gives one has signed in with it there.
        QVERIFY(wall.change(byWindows, other, u"secret"_s).ok());
        QCOMPARE(secrets.all.value(LocalWall::secretOf(byWindows)), savedFor("secret", encryptedAt(one)));
    }

    void aKvmOnTheWallOverHttpsIsNotChangedToThePlainWayAtItsPlace()
    {
        // (Nobody is at these addresses, and nothing looks at this wall.)
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const core::testing::NobodyThere nobody;
        const core::testing::NobodyThere nobodyEither;
        const QString encrypted = u"https://127.0.0.1:%1"_s.arg(nobody.port());
        const QString id = wall.add(knownAt(encrypted, QByteArray(32, 'c')), u"secret"_s).value();
        const OwnKvm before = wall.kvms().constFirst();
        const QSignalSpy changed(&wall, &LocalWall::changed);
        OwnKvm as = before;
        as.address = nobody.address();
        as.knownByCertificate = false;
        as.certificate.clear();
        // With its password or without: its password would go a second way, unencrypted.
        for (const std::optional<QString>& password : {std::optional<QString>(), std::optional<QString>(u"secret"_s)}) {
            const auto refused = wall.change(id, as, password);
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string("not_in_the_clear"));
            QCOMPARE(refused.error().message,
                     std::string("This device is on the wall over HTTPS. It is not changed to plain HTTP at the same "
                                 "address, where its password would travel unencrypted. To use it that way, remove "
                                 "it from the wall and add it again."));
        }
        QCOMPARE(wall.kvms().constFirst(), before);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("secret", encrypted, QByteArray(32, 'c')));
        QVERIFY(changed.isEmpty());

        // The other way round is a change like any other, with its password.
        OwnKvm plain;
        plain.address = nobodyEither.address();
        const QString inTheClear = wall.add(plain, u"secret"_s).value();
        as = wall.kvms().constLast();
        as.address = u"https://127.0.0.1:%1"_s.arg(nobodyEither.port());
        as.knownByCertificate = true;
        as.certificate = QByteArray(32, 'd');
        QVERIFY(wall.change(inTheClear, as, u"secret"_s).ok());
        QCOMPARE(wall.kvms().constLast().address, as.address);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(inTheClear)),
                 savedFor("secret", as.address, QByteArray(32, 'd')));
    }

    void everyWritingOfAKvmsSecretIsCounted()
    {
        // What a box that changes a KVM goes by, to see that its password is another than it was
        // when the box read it: the list does not tell. (Nobody is at these addresses, and nothing
        // looks at this wall.)
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const core::testing::NobodyThere one;
        const core::testing::NobodyThere two;
        const core::testing::NobodyThere three;
        const QString id =
            wall.add(knownAt(u"https://127.0.0.1:%1"_s.arg(one.port()), QByteArray(32, 'c')), u"secret"_s).value();
        OwnKvm plain;
        plain.address = two.address();
        const QString other = wall.add(plain, u"secret"_s).value();
        const quint64 before = wall.secretWrites(id);
        const quint64 beside = wall.secretWrites(other);
        // A name, a group, a user name: nothing of its secret is written.
        OwnKvm as = wall.kvms().constFirst();
        as.name = u"Renamed"_s;
        as.group = u"Rack 2"_s;
        as.user = u"root"_s;
        QVERIFY(wall.change(id, as, std::nullopt).ok());
        QCOMPARE(wall.secretWrites(id), before);
        // A password that is given, be it the one that was kept.
        QVERIFY(wall.change(id, as, u"secret"_s).ok());
        QCOMPARE(wall.secretWrites(id), before + 1);
        // The kept one saved anew: for another address, and for another certificate.
        as.address = u"https://127.0.0.1:%1"_s.arg(three.port());
        QVERIFY(wall.change(id, as, std::nullopt).ok());
        QCOMPARE(wall.secretWrites(id), before + 2);
        QVERIFY(wall.knowBy(id, QByteArray(32, 'd')).ok());
        QCOMPARE(wall.secretWrites(id), before + 3);
        // One that could not be kept is no writing: what is kept is what it was. (This had it
        // counted all the same, as "begun to be written": turned round. A box that still held
        // what it was opened with was told "changed meanwhile" for it at its next saving.)
        secrets.refuses = true;
        QCOMPARE(wall.change(id, wall.kvms().constFirst(), u"another one"_s).error().code, std::string("not_saved"));
        QCOMPARE(wall.secretWrites(id), before + 3);
        secrets.refuses = false;
        // What is refused before that counts nothing.
        as = wall.kvms().constFirst();
        as.address = u"https://127.0.0.1:%1"_s.arg(one.port());
        as.certificate = QByteArray(32, 'e');
        QCOMPARE(wall.change(id, as, std::nullopt).error().code, std::string("password_needed"));
        QCOMPARE(wall.secretWrites(id), before + 3);
        // Each KVM by itself; and one that is not on the wall has had none.
        QCOMPARE(wall.secretWrites(other), beside);
        QCOMPARE(wall.secretWrites(u"00000000"_s), quint64{0});
    }

    void aWritingOfAKvmsSecretIsCountedWhenWhatIsKeptIsAnotherAndNotBefore()
    {
        // (Nobody is at this address, and nothing looks at this wall.)
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const core::testing::NobodyThere nobody;
        OwnKvm plain;
        plain.address = nobody.address();
        const QString id = wall.add(plain, u"secret"_s).value();
        const QString name = LocalWall::secretOf(id);
        const OwnKvm known = wall.kvms().constFirst();
        const QByteArray keptBefore = secrets.all.value(name);
        const quint64 before = wall.secretWrites(id);

        // The store does not take the new password: nothing was written.
        secrets.refuses = true;
        QCOMPARE(wall.change(id, known, u"another one"_s).error().code, std::string("not_saved"));
        secrets.refuses = false;
        QCOMPARE(secrets.all.value(name), keptBefore);
        QCOMPARE(wall.secretWrites(id), before);

        // The store takes it, the list cannot be written, and the password before is put back:
        // what is kept is what it was.
        {
            QFile held(file);
            QVERIFY(held.open(QIODevice::ReadOnly));
            QCOMPARE(wall.change(id, known, u"another one"_s).error().code, std::string("not_saved"));
            QCOMPARE(secrets.all.value(name), keptBefore);
            QCOMPARE(wall.secretWrites(id), before);

            // The password before cannot be put back either: what is kept is another now, and
            // whoever read the KVM before that sees it by the count. (And that is said, and not that nothing was
            // changed: the fifth re-check of the outside review of 0.2.1, v2.2, the same of every putting back.)
            secrets.refusesTheKeep = secrets.keeps + 2;
            QCOMPARE(wall.change(id, known, u"a third one"_s).error().code, std::string("password_not_kept"));
            QVERIFY(secrets.all.value(name) != keptBefore);
            QCOMPARE(wall.secretWrites(id), before + 1);
        }
        // And one that is saved is counted, once.
        QVERIFY(wall.change(id, known, u"another one"_s).ok());
        QCOMPARE(wall.secretWrites(id), before + 2);
    }

    void aReadTheStoreRefusesIsNeverTakenForNoPasswordByAChange()
    {
        // The outside review of the wave 2 desktop, 6.1: a card moved, a password typed for it, Windows did not hand
        // over the one kept this once, and the list could not be written (a full disk). What was read was taken for
        // none, the new password was kept, and the rollback forgot it, since what was kept before "was nothing": the
        // card's password was gone. A read that is refused is no answer: nothing is changed, the store is as it was.
        // (Nobody is at these addresses, and nothing looks at this wall.)
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const core::testing::NobodyThere here;
        const core::testing::NobodyThere there;
        OwnKvm plain;
        plain.address = here.address();
        const QString id = wall.add(plain, u"secret"_s).value();
        const QString name = LocalWall::secretOf(id);
        const QByteArray keptBefore = secrets.all.value(name);
        const OwnKvm before = wall.kvms().constFirst();
        OwnKvm moved = before;
        moved.address = there.address();
        const auto nothingChanged = [&] {
            return wall.kvms().constFirst() == before && secrets.all.value(name) == keptBefore &&
                   core::Settings(file).remembered().kvms.value(0) == before;
        };
        {
            QFile held(file);
            QVERIFY(held.open(QIODevice::ReadOnly));
            secrets.refusesReads = true;
            const base::Result<void> refused = wall.change(id, moved, u"another one"_s);
            secrets.refusesReads = false;
            QCOMPARE(refused.ok() ? std::string() : refused.error().code, std::string("not_saved"));
            QVERIFY(nothingChanged());
        }
        // So too where the list could be written: nothing is guessed of what the store holds.
        secrets.refusesReads = true;
        QVERIFY(!wall.change(id, moved, u"another one"_s).ok());
        // (Nor a user name, for which the driver is made anew with the password that is kept.)
        OwnKvm asRoot = before;
        asRoot.user = u"root"_s;
        QVERIFY(!wall.change(id, asRoot, std::nullopt).ok());
        secrets.refusesReads = false;
        QVERIFY(nothingChanged());
        // A new name reads nothing, and is taken.
        OwnKvm renamed = before;
        renamed.name = u"Renamed"_s;
        secrets.refusesReads = true;
        QVERIFY(wall.change(id, renamed, std::nullopt).ok());
        secrets.refusesReads = false;
        QCOMPARE(secrets.all.value(name), keptBefore);
        // And read back, the move is made.
        moved.name = renamed.name;
        QVERIFY(wall.change(id, moved, u"another one"_s).ok());
        QCOMPARE(secrets.all.value(name), savedFor("another one", there.address()));
    }

    void aChangeCutOffAnywhereLeavesTheCardItsPassword_data()
    {
        QTest::addColumn<QString>("how");
        // Another address and a password typed for it; the kept one taken along to another address of the same
        // certificate; the same, and the list cannot be written, and what was kept before not put back.
        QTest::newRow("typed") << u"typed"_s;
        QTest::newRow("taken along") << u"taken along"_s;
        QTest::newRow("not written, not put back") << u"not put back"_s;
    }

    void aChangeCutOffAnywhereLeavesTheCardItsPassword()
    {
        // 6.1 again: a cut between the two writings (the program ended, or killed) left the store's record saved for
        // the new address while the file kept the card at the old one, and the card had no password. At every point
        // the store is written (just before, and just after), what stands on disk then is opened as the next start
        // would open it: the card has its password, whichever address the file gives it. (Nobody is at these
        // addresses, and nothing looks at these walls.)
        QFETCH(QString, how);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const core::testing::NobodyThere here;
        const core::testing::NobodyThere there;
        const bool typed = how == u"typed"_s;
        const QByteArray certificate(32, 'c');
        const QString from = typed ? here.address() : u"https://127.0.0.1:%1"_s.arg(here.port());
        const QString to = typed ? there.address() : u"https://127.0.0.1:%1"_s.arg(there.port());
        OwnKvm kvm;
        kvm.address = from;
        if (!typed) {
            kvm = knownAt(from, certificate);
        }
        const QString id = wall.add(kvm, u"secret"_s).value();
        const QString name = LocalWall::secretOf(id);
        const QString given = typed ? u"another one"_s : u"secret"_s;
        // What the next start would find, at each point.
        struct Found {
            QString address;
            QString password;
            QByteArray record; // what the store holds for it once that start began
        };
        QList<Found> found;
        const auto openedAsTheNextStart = [&] {
            const QTemporaryDir next;
            QFile::copy(file, next.filePath(u"settings.json"_s));
            core::Settings again(next.filePath(u"settings.json"_s));
            MemorySecrets store;
            store.all = secrets.all;
            LocalWall opened(again, store, quick());
            const LocalWall::AsAFile asFile = opened.asAFile(true);
            const core::exchange::Device device =
                asFile.content.devices.value_or(QList<core::exchange::Device>()).value(0);
            found.append(Found{device.address, device.password, store.all.value(name)});
        };
        secrets.aroundKeep = openedAsTheNextStart;
        OwnKvm moved = wall.kvms().constFirst();
        moved.address = to;
        if (how == u"not put back"_s) {
            QFile held(file);
            QVERIFY(held.open(QIODevice::ReadOnly));
            // (The first keeping takes the new one; the second, which would put back the one before, is refused.)
            secrets.refusesTheKeep = secrets.keeps + 2;
            QVERIFY(!wall.change(id, moved, std::nullopt).ok());
        } else {
            QVERIFY(wall.change(id, moved, typed ? std::optional(given) : std::nullopt).ok());
        }
        secrets.aroundKeep = nullptr;
        openedAsTheNextStart();
        QVERIFY(found.size() >= 3);
        for (const Found& one : std::as_const(found)) {
            const QString expected = one.address == from ? u"secret"_s : given;
            QVERIFY2(one.address == from || one.address == to, qPrintable(one.address));
            QVERIFY2(
                one.password == expected,
                qPrintable(u"at %1: \"%2\" (%3 points looked at)"_s.arg(one.address, one.password).arg(found.size())));
            // And that start left one record, the card's as the list has it: a record of two the cut left is made one
            // before anything reads it (review cx6-1, M2).
            QCOMPARE(one.record, savedFor(expected.toUtf8(), one.address, typed ? QByteArray() : certificate));
        }
        // And at its end the store holds one record for the card as it is.
        const OwnKvm now = wall.kvms().constFirst();
        QCOMPARE(now.address, how == u"not put back"_s ? from : to);
        if (how != u"not put back"_s) {
            QCOMPARE(secrets.all.value(name), savedFor(given.toUtf8(), to, typed ? QByteArray() : certificate));
        }
    }

    void whereNoPasswordIsKeptNoneGoesAlongToAnotherAddress()
    {
        // The kept password goes with a KVM to its other address. Where none is kept for the KVM
        // as it is (none at all, or none that Windows could read back; one that was saved for
        // something else; one of no form), there is none to take along, and the KVM is not moved
        // without one: nothing is changed, and what the store holds is left as it is. (Nobody is
        // at these addresses, and nothing looks at this wall.)
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const core::testing::NobodyThere one;
        const core::testing::NobodyThere two;
        const QString here = u"https://127.0.0.1:%1"_s.arg(one.port());
        const QString there = u"https://127.0.0.1:%1"_s.arg(two.port());
        const QByteArray first(32, 'c');
        const QByteArray second(32, 'd');
        const QString id = wall.add(knownAt(here, first), u"secret"_s).value();
        const QString name = LocalWall::secretOf(id);
        const OwnKvm before = wall.kvms().constFirst();
        const QSignalSpy changed(&wall, &LocalWall::changed);
        OwnKvm as = before;
        as.address = there;
        for (const QByteArray& held : {QByteArray(), savedFor("secret", there, first), "secret"_ba}) {
            secrets.all.insert(name, held);
            const int keeps = secrets.keeps;
            const auto refused = wall.change(id, as, std::nullopt);
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string("no_password"));
            QCOMPARE(refused.error().message, std::string("No password saved for this device"));
            QCOMPARE(wall.kvms().constFirst(), before);
            QCOMPARE(secrets.all.value(name), held);
            QCOMPARE(secrets.keeps, keeps);
        }
        QVERIFY(changed.isEmpty());
        // Another user name where it is takes nothing along, and is taken.
        as = before;
        as.user = u"root"_s;
        QVERIFY(wall.change(id, as, std::nullopt).ok());
        // And a certificate somebody said yes to is remembered all the same: the KVM has no
        // password under that one either, and none is written for it.
        const int keeps = secrets.keeps;
        QVERIFY(wall.knowBy(id, second).ok());
        QCOMPARE(wall.kvms().constFirst().certificate, second);
        QCOMPARE(secrets.keeps, keeps);
        QCOMPARE(secrets.all.value(name), "secret"_ba);
        // With its password given, it goes where it is told.
        as = wall.kvms().constFirst();
        as.address = there;
        QVERIFY(wall.change(id, as, u"secret"_s).ok());
        QCOMPARE(secrets.all.value(name), savedFor("secret", there, second));
    }

    void aSecretThatWasNotSavedForTheKvmAsItIsIsNotUsed_data()
    {
        QTest::addColumn<bool>("encrypted");
        QTest::addColumn<QByteArray>("what");
        QTest::newRow("saved for another address") << false << "another address"_ba;
        QTest::newRow("saved for the same place over HTTPS") << false << "the other way"_ba;
        QTest::newRow("saved for a certificate where the KVM is known by none") << false << "a certificate"_ba;
        QTest::newRow("saved for another certificate") << true << "another certificate"_ba;
        QTest::newRow("saved for no certificate where the KVM is known by one") << true << "no certificate"_ba;
        QTest::newRow("saved for the address in other letters") << false << "other letters"_ba;
        QTest::newRow("the password and nothing else") << false << "bare"_ba;
        QTest::newRow("of a form that is not this one") << false << "another form"_ba;
        // The form before this one said "known by none" and "known by a certificate that is empty"
        // in one and the same line. Nothing of it is read.
        QTest::newRow("of the form before, saved for no certificate") << false << "the form before"_ba;
        QTest::newRow("of the form before, saved for its certificate") << true << "the form before, known"_ba;
        QTest::newRow("saved for no certificate, said as the form before said it") << false << "an empty line"_ba;
        QTest::newRow("saved for a certificate that is empty") << false << "an empty certificate"_ba;
        QTest::newRow("saved for its certificate without the word before it") << true << "bare hex"_ba;
        QTest::newRow("saved for its certificate in capitals") << true << "capitals"_ba;
        QTest::newRow("with its lines ended another way") << false << "other line ends"_ba;
        QTest::newRow("cut off before the password") << false << "cut off"_ba;
        // A secret of two records, as a change keeps it on its way (6.1): of neither for it; of one for it, but said
        // to be longer than it is, or with nothing after it, or its length written otherwise; or of two inside two.
        QTest::newRow("two, neither saved for it") << false << "two of others"_ba;
        QTest::newRow("two, the first said to be longer than all") << false << "two too long"_ba;
        QTest::newRow("two, nothing after the first") << false << "two with one"_ba;
        // (Its own first, said a byte short or a byte long: its password cut, or the other's lines added to it. Review
        // cx6-1, L4.)
        QTest::newRow("two, its own first said a byte short") << false << "two, its own short"_ba;
        QTest::newRow("two, its own first said a byte long") << false << "two, its own long"_ba;
        QTest::newRow("two, its length with a nought before it") << false << "two by a nought"_ba;
        QTest::newRow("two, its length in other signs") << false << "two by a sign"_ba;
        QTest::newRow("two, inside two") << false << "two in two"_ba;
        QTest::newRow("two, said by the form before") << false << "two before"_ba;
        QTest::newRow("with no password in it") << false << "no password"_ba;
        QTest::newRow("empty") << false << "empty"_ba;
        QTest::newRow("none at all") << false << "none"_ba;
    }

    void aSecretThatWasNotSavedForTheKvmAsItIsIsNotUsed()
    {
        QFETCH(bool, encrypted);
        QFETCH(QByteArray, what);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm kvm(encrypted ? std::optional(tls("first")) : std::nullopt);
        const QString address = kvm.stand->address();
        const QByteArray certificate = encrypted ? sha256Of("first") : QByteArray();
        QString id;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(encrypted ? knownAt(address, certificate) : at(kvm), u"secret"_s).value();
        }
        const QString name = LocalWall::secretOf(id);
        QCOMPARE(secrets.all.value(name), savedFor("secret", address, certificate));

        // What the store holds for it when the program starts the next time.
        const QByteArray written = address.toUtf8();
        // (Two records together, the first one's length said as `length` where one is given.)
        const auto two = [](const QByteArray& first, const QByteArray& second, const QByteArray& length = {}) {
            return "QKVM-KVM-2+\n" + (length.isEmpty() ? QByteArray::number(first.size()) : length) + '\n' + first +
                   second;
        };
        const QByteArray itsOwn = savedFor("secret", address, certificate);
        const QByteArray another = savedFor("secret", u"http://127.0.0.1:9"_s);
        const QHash<QByteArray, QByteArray> moreHeld{
            {"two of others"_ba, two(another, savedFor("secret", u"http://127.0.0.1:10"_s))},
            {"two too long"_ba, two(another, itsOwn, QByteArray::number(another.size() + itsOwn.size()))},
            {"two with one"_ba, two(itsOwn, QByteArray())},
            {"two, its own short"_ba, two(itsOwn, another, QByteArray::number(itsOwn.size() - 1))},
            {"two, its own long"_ba, two(itsOwn, another, QByteArray::number(itsOwn.size() + 1))},
            {"two by a nought"_ba, two(another, itsOwn, "0" + QByteArray::number(another.size()))},
            {"two by a sign"_ba, two(another, itsOwn, "+" + QByteArray::number(another.size()))},
            {"two in two"_ba, two(two(another, itsOwn), another)},
            {"two before"_ba, "QKVM-KVM-1+\n" + QByteArray::number(another.size()) + '\n' + another + itsOwn},
        };
        const QHash<QByteArray, QByteArray> held{
            {"another address"_ba, savedFor("secret", u"http://127.0.0.1:9"_s)},
            {"the other way"_ba, savedFor("secret", u"https://127.0.0.1:%1"_s.arg(kvm.stand->serverPort()))},
            {"a certificate"_ba, savedFor("secret", address, QByteArray(32, 'c'))},
            {"another certificate"_ba, savedFor("secret", address, sha256Of("second"))},
            {"no certificate"_ba, savedFor("secret", address)},
            {"other letters"_ba, savedFor("secret", address.toUpper())},
            {"bare"_ba, "secret"_ba},
            {"another form"_ba, "QKVM-KVM-3\n" + written + "\nnone\nsecret"},
            {"the form before"_ba, "QKVM-KVM-1\n" + written + "\n\nsecret"},
            {"the form before, known"_ba, "QKVM-KVM-1\n" + written + "\n" + certificate.toHex() + "\nsecret"},
            {"an empty line"_ba, "QKVM-KVM-2\n" + written + "\n\nsecret"},
            {"an empty certificate"_ba, "QKVM-KVM-2\n" + written + "\nsha256:\nsecret"},
            {"bare hex"_ba, "QKVM-KVM-2\n" + written + "\n" + certificate.toHex() + "\nsecret"},
            {"capitals"_ba, "QKVM-KVM-2\n" + written + "\nsha256:" + certificate.toHex().toUpper() + "\nsecret"},
            {"other line ends"_ba, "QKVM-KVM-2\r\n" + written + "\r\nnone\r\nsecret"},
            {"cut off"_ba, "QKVM-KVM-2\n" + written + "\n"},
            {"no password"_ba, savedFor("", address)},
            {"empty"_ba, QByteArray()},
        };
        if (what == "none") {
            secrets.all.remove(name);
        } else {
            QVERIFY(held.contains(what) || moreHeld.contains(what));
            secrets.all.insert(name, held.contains(what) ? held.value(what) : moreHeld.value(what));
        }
        const QByteArray left = secrets.all.value(name);

        // That KVM has no password: its card says so, and asks for one. Nothing is guessed, and
        // nothing goes out: not by the wall's own driver, and not by one that signs in for a change.
        // (Nothing but what a KVM over plain HTTP is asked at every start before anything else:
        // what it is, with nothing in the question that says who asks.)
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        QCOMPARE(wall.kvms().size(), 1);
        // (The wall's mark says that one was kept: what the store holds was put there behind the
        // wall's back. Whoever lists the KVMs is told what its driver finds, below.)
        QVERIFY(wall.marksAPasswordFor(id));
        const core::Status status = settled(wall, id);
        QCOMPARE(status.errorCode, u"no_password"_s);
        QCOMPARE(status.errorMessage, u"No password saved for this device"_s);
        QCOMPARE(status.state, u"auth"_s);
        QCOMPARE(wall.foundWithoutAPassword(), QSet<QString>{id});
        auto signer = wall.signerIn(id, QUrl(address), u"admin"_s, quickDrivers());
        QVERIFY(signer.ok());
        const auto who =
            answerTo<core::OneSignIn::Said>([&signer](auto done) { signer.value()->identify(std::move(done)); });
        QCOMPARE(who.error().code, std::string("no_password"));
        QTest::qWait(150);
        QVERIFY(heardNoMoreThanTheQuestions(*kvm.stand));
        QCOMPARE(kvm.signIns, 0);
        // What the store holds is left as it is by all of that.
        QCOMPARE(secrets.all.value(name), left);

        // Its password given anew is saved for the KVM as it is, and signed in with.
        QVERIFY(wall.change(id, wall.kvms().constFirst(), u"secret"_s).ok());
        QCOMPARE(secrets.all.value(name), savedFor("secret", address, certificate));
        QVERIFY(wall.marksAPasswordFor(id));
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
        QVERIFY(wall.foundWithoutAPassword().isEmpty());
    }

    void theWallMarksWithTheListAtEveryKeepingAndForgettingWhetherAPasswordIsKept()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm byHand;
        const MadeUpKvm givenEmpty;
        const MadeUpKvm without;
        const MadeUpKvm with;
        // What the file says of a KVM's mark: as the next start reads it.
        const auto markedInTheFile = [&file](const QString& id) {
            return core::Settings(file).remembered().kvmPasswordsKept.contains(id);
        };
        QString added;
        QString addedEmpty;
        QList<base::Result<QString>> fromAFile;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            const auto kvmOf = [&wall](const QString& id) {
                const auto found = std::ranges::find_if(wall.kvms(), [&id](const OwnKvm& one) { return one.id == id; });
                return found == wall.kvms().end() ? OwnKvm{} : *found;
            };
            // Added with a password: marked, in the writing of the list. Added with one that is
            // empty: that is none, and it is not.
            added = wall.add(at(byHand, u"By hand"_s), u"secret"_s).value();
            QVERIFY(wall.marksAPasswordFor(added));
            QVERIFY(markedInTheFile(added));
            addedEmpty = wall.add(at(givenEmpty, u"Given empty"_s), QString()).value();
            QVERIFY(!wall.marksAPasswordFor(addedEmpty));
            QVERIFY(!markedInTheFile(addedEmpty));
            // Taken from a file, not asked yet what they are: as the file had a password or not.
            LocalWall::FromAFile one;
            one.kvm = at(without);
            LocalWall::FromAFile other;
            other.kvm = at(with);
            other.password = u"from the file"_s;
            fromAFile = wall.takeFromAFile({one, other});
            QCOMPARE(fromAFile.size(), 2);
            QVERIFY(fromAFile.at(0).ok() && fromAFile.at(1).ok());
            QVERIFY(!wall.marksAPasswordFor(fromAFile.at(0).value()));
            QVERIFY(!markedInTheFile(fromAFile.at(0).value()));
            QVERIFY(wall.marksAPasswordFor(fromAFile.at(1).value()));
            QVERIFY(markedInTheFile(fromAFile.at(1).value()));
            // A change that gives one a password marks it; a new name leaves the mark as it is.
            QVERIFY(wall.change(addedEmpty, kvmOf(addedEmpty), u"given"_s).ok());
            QVERIFY(wall.marksAPasswordFor(addedEmpty));
            QVERIFY(markedInTheFile(addedEmpty));
            OwnKvm renamed = kvmOf(added);
            renamed.name = u"By hand, renamed"_s;
            QVERIFY(wall.change(added, renamed, std::nullopt).ok());
            QVERIFY(wall.marksAPasswordFor(added));
            QVERIFY(markedInTheFile(added));
            // A change that gives one that is empty: none is kept for it from then on.
            QVERIFY(wall.change(added, kvmOf(added), QString()).ok());
            QVERIFY(!wall.marksAPasswordFor(added));
            QVERIFY(!markedInTheFile(added));
            QVERIFY(wall.change(added, kvmOf(added), u"secret"_s).ok());
            QVERIFY(markedInTheFile(added));
            // Taken off the wall: its mark goes with it, in the same writing.
            QVERIFY(wall.remove(fromAFile.at(1).value()).ok());
            QVERIFY(!wall.marksAPasswordFor(fromAFile.at(1).value()));
            QVERIFY(!core::Settings(file).remembered().kvmPasswordsKept.contains(fromAFile.at(1).value()));
            QCOMPARE(core::Settings(file).remembered().kvmPasswordsKept, (QSet<QString>{added, addedEmpty}));
        }
        const QHash<QString, QByteArray> heldBefore = secrets.all;

        // The next start: the marks as they were written. Nothing was sent to any KVM for them,
        // nor is anything for the asking of one: the one from the file was not asked what it is.
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        QVERIFY(wall.marksAPasswordFor(added));
        QVERIFY(wall.marksAPasswordFor(addedEmpty));
        QVERIFY(!wall.marksAPasswordFor(fromAFile.at(0).value()));
        // One that is not on the wall has none.
        QVERIFY(!wall.marksAPasswordFor(u"00000000"_s));
        QVERIFY(!wall.wasAskedWhatItIs(fromAFile.at(0).value()));
        QTest::qWait(150);
        QVERIFY(without.stand->asked.isEmpty() && without.stand->lines == 0);
        QCOMPARE(secrets.all, heldBefore);
        // (And what the store holds says nothing of a mark: one that was put there behind the
        // wall's back, or taken out, changes no mark. What the KVM's driver finds is told apart:
        // aSecretThatWasNotSavedForTheKvmAsItIsIsNotUsed.)
        secrets.all.remove(LocalWall::secretOf(added));
        secrets.all.insert(LocalWall::secretOf(fromAFile.at(0).value()), savedFor("secret", without.stand->address()));
        QVERIFY(wall.marksAPasswordFor(added));
        QVERIFY(!wall.marksAPasswordFor(fromAFile.at(0).value()));
    }

    void aYesToAnotherCertificateMarksWhatComesOfThePasswordThatIsKept()
    {
        // KVMs over HTTPS, known by a certificate, at an address where nothing answers: one with
        // a password, one without, and one whose password Windows lost.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const core::testing::NobodyThere first;
        const core::testing::NobodyThere second;
        const core::testing::NobodyThere third;
        const auto encrypted = [](const core::testing::NobodyThere& nobody) {
            return u"https://127.0.0.1:%1"_s.arg(nobody.port());
        };
        const QString with = wall.add(knownAt(encrypted(first), QByteArray(32, 'a')), u"secret"_s).value();
        const QString without = wall.add(knownAt(encrypted(second), QByteArray(32, 'b')), QString()).value();
        const QString lost = wall.add(knownAt(encrypted(third), QByteArray(32, 'c')), u"secret"_s).value();
        secrets.all.remove(LocalWall::secretOf(lost));
        // The kept one goes along, saved anew for the new certificate: marked still.
        QVERIFY(wall.knowBy(with, QByteArray(32, 'd')).ok());
        QCOMPARE(secrets.all.value(LocalWall::secretOf(with)),
                 savedFor("secret", encrypted(first), QByteArray(32, 'd')));
        QVERIFY(wall.marksAPasswordFor(with));
        // None was kept: none is.
        QVERIFY(wall.knowBy(without, QByteArray(32, 'e')).ok());
        QVERIFY(!wall.marksAPasswordFor(without));
        // The mark said one was kept, and the store holds none for the KVM as it was: under the new
        // certificate none goes along, and the mark says so from then on.
        QVERIFY(wall.marksAPasswordFor(lost));
        QVERIFY(wall.knowBy(lost, QByteArray(32, 'f')).ok());
        QVERIFY(!wall.marksAPasswordFor(lost));
        QCOMPARE(settings.remembered().kvmPasswordsKept, QSet<QString>{with});
    }

    // The seventh re-check of the outside review of 0.2.1, x2.4: a certificate somebody says yes to, for a card whose
    // password was lost (the mark says one is kept, and the store holds none for it as it was), where the store holds a
    // record saved for that very certificate at the address (a settings backup put back left it): the card has that
    // one from now on, as its next asking reads the store, and its mark says so, and not that none is kept. (Planted:
    // the mark taken away as where the store holds none, red at the mark.)
    void aYesToACertificateThatTheStoreHoldsARecordForMarksThatRecordAsTheCardsPassword()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const core::testing::NobodyThere nobody;
        const QString address = u"https://127.0.0.1:%1"_s.arg(nobody.port());
        const QString lost = wall.add(knownAt(address, QByteArray(32, 'c')), u"secret"_s).value();
        secrets.all.insert(LocalWall::secretOf(lost), savedFor("dormant", address, QByteArray(32, 'f')));
        QVERIFY(wall.marksAPasswordFor(lost));
        QVERIFY(wall.knowBy(lost, QByteArray(32, 'f')).ok());
        QVERIFY(wall.marksAPasswordFor(lost));
        QCOMPARE(settings.remembered().kvmPasswordsKept, QSet<QString>{lost});
        QCOMPARE(secrets.all.value(LocalWall::secretOf(lost)), savedFor("dormant", address, QByteArray(32, 'f')));
    }

    void whereTheListCannotBeWrittenTheMarksAndTheStoreAreWhatTheyWere()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm with;
        const MadeUpKvm without;
        const MadeUpKvm another;
        const MadeUpKvm fromAFile;
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        const QString kept = wall.add(at(with, u"With"_s), u"secret"_s).value();
        const QString none = wall.add(at(without, u"Without"_s), QString()).value();
        const QSet<QString> marks{kept};
        const QHash<QString, QByteArray> held = secrets.all;
        QCOMPARE(settings.remembered().kvmPasswordsKept, marks);
        const auto asTheyWere = [&] {
            return settings.remembered().kvmPasswordsKept == marks && secrets.all == held &&
                   core::Settings(file).remembered().kvmPasswordsKept == marks;
        };
        {
            // Something else has the file open: Windows puts no other in its place meanwhile.
            QFile inTheWay(file);
            QVERIFY(inTheWay.open(QIODevice::ReadOnly));
            // A KVM added with a password.
            QCOMPARE(wall.add(at(another), u"secret"_s).error().code, std::string("not_saved"));
            QVERIFY(asTheyWere());
            // A password given to the one without, and an empty one to the one with.
            QCOMPARE(wall.change(none, wall.kvms().at(1), u"given"_s).error().code, std::string("not_saved"));
            QVERIFY(asTheyWere());
            QCOMPARE(wall.change(kept, wall.kvms().at(0), QString()).error().code, std::string("not_saved"));
            QVERIFY(asTheyWere());
            // Taken off.
            QCOMPARE(wall.remove(kept).error().code, std::string("not_saved"));
            QVERIFY(asTheyWere());
            // Taken from a file with a password.
            LocalWall::FromAFile one;
            one.kvm = at(fromAFile);
            one.password = u"from the file"_s;
            const QList<base::Result<QString>> came = wall.takeFromAFile({one});
            QCOMPARE(came.size(), 1);
            QCOMPARE(came.constFirst().error().code, std::string("not_saved"));
            QVERIFY(asTheyWere());
        }
        QCOMPARE(wall.kvms().size(), 2);
        // Once it can be written, each is marked as it is.
        QVERIFY(wall.change(none, wall.kvms().at(1), u"given"_s).ok());
        QCOMPARE(core::Settings(file).remembered().kvmPasswordsKept, (QSet<QString>{kept, none}));
    }

    void aPasswordIsReadBackWholeWhateverIsInIt_data()
    {
        QTest::addColumn<QString>("password");
        QTest::newRow("a line's end in it") << u"two\nlines"_s;
        QTest::newRow("a line's end before it") << u"\nsecret"_s;
        QTest::newRow("a line's end after it") << u"secret\n"_s;
        QTest::newRow("a line ended the other way") << u"two\r\nlines"_s;
        QTest::newRow("nothing but ends of lines") << u"\n\n\n"_s;
        QTest::newRow("what a secret begins with") << u"QKVM-KVM-2\nhttp://127.0.0.1:9\nnone\nanother one"_s;
        QTest::newRow("what a secret of the form before begins with")
            << u"QKVM-KVM-1\nhttp://127.0.0.1:9\n\nanother one"_s;
        // The sign that says in which order a text's bytes stand, which draws nothing: where it is
        // the first of a text, Qt's usual reading of bytes takes it for no part of the text and
        // drops it. (Made from its number: no source holds a sign nobody can see.)
        QTest::newRow("a password that begins with U+FEFF") << QString(QChar(0xFEFF)) + u"secret"_s;
        QTest::newRow("U+FEFF and nothing else") << QString(QChar(0xFEFF));
        QTest::newRow("U+FEFF twice, and a line's end between") << QString(QChar(0xFEFF)) + u'\n' + QChar(0xFEFF);
        QTest::newRow("blanks around it") << u"  secret\t "_s;
        QTest::newRow("signs of every kind")
            << u"p+a s&s=w%rd# "_s + core::testing::sign(0xE4) + core::testing::sign(0x1F600);
    }

    void aPasswordIsReadBackWholeWhateverIsInIt()
    {
        // A password may hold anything, a line's end too: nothing in the box that takes one says
        // otherwise. It is the last of the secret, and all that follows the third line's end.
        QFETCH(QString, password);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        MadeUpKvm kvm;
        kvm.password = password;
        QString id;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(kvm, u"Build server"_s), password).value();
        }
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor(password.toUtf8(), kvm.stand->address()));
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(kvm.last("/api/auth/login")->body, "user=admin&passwd=" + QUrl::toPercentEncoding(password));
    }

    void aKvmIsKeptOnlyUnderAnAddressAsTheProgramWritesOne_data()
    {
        QTest::addColumn<QString>("address");
        QTest::newRow("a line's end in it, and what a secret's lines look like behind")
            << u"http://127.0.0.1:9/\nnone\nnot the password"_s;
        QTest::newRow("a path") << u"http://127.0.0.1:9/kvm"_s;
        QTest::newRow("capitals in the name") << u"https://KVM.example"_s;
        QTest::newRow("the port it has anyway") << u"https://kvm.example:443"_s;
        QTest::newRow("somebody's name before it") << u"https://admin@kvm.example"_s;
        QTest::newRow("no way of speaking") << u"kvm.example"_s;
        QTest::newRow("another way of speaking") << u"ftp://kvm.example"_s;
        QTest::newRow("nothing") << QString();
    }

    void aKvmIsKeptOnlyUnderAnAddressAsTheProgramWritesOne()
    {
        // The settings read back only an address as the program writes one (kvm::addressFrom): a
        // KVM under any other would be on the wall until the program ends, and its password in the
        // store without it after that. Whoever adds or changes a KVM has made its address so; the
        // wall is asked directly here, and holds the rule itself.
        QFETCH(QString, address);
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        OwnKvm odd;
        odd.address = address;
        odd.user = u"admin"_s;
        QVERIFY(!wall.add(odd, u"secret"_s).ok());
        QVERIFY(wall.kvms().isEmpty());
        // Nothing was kept for it, not for a moment.
        QCOMPARE(secrets.keeps, 0);

        // Nor is one that is on the wall changed to such an address, with its password or without.
        const MadeUpKvm kvm;
        const auto id = wall.add(at(kvm, u"Build server"_s), u"secret"_s);
        QVERIFY(id.ok());
        const QList<OwnKvm> before = wall.kvms();
        const QHash<QString, QByteArray> keptBefore = secrets.all;
        OwnKvm moved = before.constFirst();
        moved.address = address;
        QVERIFY(!wall.change(id.value(), moved, u"secret"_s).ok());
        QVERIFY(!wall.change(id.value(), moved, std::nullopt).ok());
        QCOMPARE(wall.kvms(), before);
        QCOMPARE(secrets.all, keptBefore);
        QCOMPARE(secrets.keeps, 1);
    }

    void bytesThatAreNoTextAreNoPassword_data()
    {
        QTest::addColumn<QByteArray>("behindTheLines");
        // (Each made from its numbers: none of these is a sign anybody could type.)
        QTest::newRow("a byte that begins no sign") << QByteArray::fromHex("ff");
        QTest::newRow("a password with such a byte in it") << "sec" + QByteArray::fromHex("ff") + "ret";
        QTest::newRow("a sign of two bytes, cut after the first") << "secret" + QByteArray::fromHex("c3");
        QTest::newRow("a sign of three bytes, cut after the second") << QByteArray::fromHex("e282") + "secret";
        QTest::newRow("a byte that only follows, with nothing before it") << QByteArray::fromHex("80") + "secret";
        QTest::newRow("a sign written longer than it is") << QByteArray::fromHex("c0af") + "secret";
        QTest::newRow("half of a pair, which no text holds by itself") << QByteArray::fromHex("eda080") + "secret";
        QTest::newRow("a text of sixteen bits to a sign") << QByteArray::fromHex("fffe730065006300");
    }

    void bytesThatAreNoTextAreNoPassword()
    {
        // What stands behind the three lines of a KVM's secret is a password this program wrote
        // only where it reads as text. Bytes that do not (the store was written by something
        // else, or is damaged) are not made into a password by putting a sign in the place of
        // each: that one would be sent to the KVM, and count against its limit of wrong ones.
        QFETCH(QByteArray, behindTheLines);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm kvm;
        const QString address = kvm.stand->address();
        QString id;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(kvm), u"secret"_s).value();
        }
        const QString name = LocalWall::secretOf(id);
        const QByteArray held = savedFor(behindTheLines, address);
        secrets.all.insert(name, held);

        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        const core::Status status = settled(wall, id);
        QCOMPARE(status.errorCode, u"no_password"_s);
        QCOMPARE(status.errorMessage, u"No password saved for this device"_s);
        QCOMPARE(status.state, u"auth"_s);
        auto signer = wall.signerIn(id, QUrl(address), u"admin"_s, quickDrivers());
        QVERIFY(signer.ok());
        const auto who =
            answerTo<core::OneSignIn::Said>([&signer](auto done) { signer.value()->identify(std::move(done)); });
        QCOMPARE(who.error().code, std::string("no_password"));
        // Nothing went to the KVM but the question what it is, which a KVM over plain HTTP is
        // asked at every start; and what the store holds is left as it is.
        QTest::qWait(150);
        QVERIFY(heardNoMoreThanTheQuestions(*kvm.stand));
        QCOMPARE(kvm.signIns, 0);
        QCOMPARE(secrets.all.value(name), held);
    }

    void whereThePasswordBeforeCannotBePutBackTheOneThatStaysGoesNowhereElse()
    {
        // The list cannot be written, and putting the password before back fails too. The store
        // then holds the password before and the one given for another address together (6.1):
        // at the next start the KVM at the address the list still has has its own password back,
        // and the one given for elsewhere is sent nowhere. (This had "the next start"
        // made with the settings that were in memory, whose file was gone by then. Now it is what
        // the program does: other settings, read from the file, and another wall.)
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm kvm;
        const MadeUpKvm elsewhere;
        QString id;
        OwnKvm as;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
            QCOMPARE(settled(wall, id).state, u"online"_s);
            const QList<OwnKvm> before = wall.kvms();
            // Something else has the file open: Windows puts no other in its place meanwhile, and
            // what is in it stays what it was.
            QFile held(file);
            QVERIFY(held.open(QIODevice::ReadOnly));
            as = before.constFirst();
            as.address = elsewhere.stand->address();
            // The new one is kept, and the one before is not taken back.
            const int keeps = secrets.keeps;
            secrets.refusesTheKeep = keeps + 2;
            const auto refused = wall.change(id, as, u"given for elsewhere"_s);
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string("not_saved"));
            QCOMPARE(secrets.keeps, keeps + 2);
            QCOMPARE(wall.kvms(), before);
        }
        const QString name = LocalWall::secretOf(id);
        const QByteArray before = savedFor("secret", kvm.stand->address());
        const QByteArray given = savedFor("given for elsewhere", elsewhere.stand->address());
        const QByteArray both = "QKVM-KVM-2+\n" + QByteArray::number(before.size()) + '\n' + before + given;
        QCOMPARE(secrets.all.value(name), both);
        // At the next start, with the list as the file still has it: that KVM has its own password,
        // and is signed in to with it. The one the password was given for hears nothing.
        NextStart next = atTheNextStart(file, secrets, id);
        QVERIFY(next.read);
        QCOMPARE(next.address, kvm.stand->address());
        QCOMPARE(next.status.state, u"online"_s);
        QCOMPARE(kvm.signIns, 2);
        QVERIFY(elsewhere.stand->asked.isEmpty());
        QCOMPARE(elsewhere.stand->lines, 0);
        // ...and that start made the two one: the record for the KVM as the list has it, alone (review cx6-1, M2).
        QCOMPARE(secrets.all.value(name), before);
        // What the KVM at the address the list has was asked up to here, and on how many lines.
        // (Counted once the made-up KVM has seen all of it: a line the wall before had made in
        // its last moment is noted there when the loop next turns.)
        QTest::qWait(300);
        const qsizetype asked = kvm.stand->asked.size();
        const int spoken = spokenLines(*kvm.stand);
        const QByteArray& stays = given;

        // The same where the KVM had no password kept, and the new one cannot be taken out of the
        // store again.
        {
            secrets.all.remove(name);
            secrets.forgetsNothing = true;
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            QFile held(file);
            QVERIFY(held.open(QIODevice::ReadOnly));
            QCOMPARE(wall.change(id, as, u"given for elsewhere"_s).error().code, std::string("not_saved"));
            QCOMPARE(wall.kvms().constFirst().address, kvm.stand->address());
        }
        QCOMPARE(secrets.all.value(name), stays);
        next = atTheNextStart(file, secrets, id);
        QVERIFY(next.read);
        QCOMPARE(next.address, kvm.stand->address());
        QCOMPARE(next.status.errorCode, u"no_password"_s);
        // (Asked what it is once more at this start, and nothing else: on three lines, and nothing on any other.)
        QVERIFY(heardOnlyTheQuestionsSince(*kvm.stand, asked));
        QCOMPARE(spokenLines(*kvm.stand), spoken + 3);
        QCOMPARE(kvm.signIns, 2);
        QVERIFY(elsewhere.stand->asked.isEmpty());
        QCOMPARE(elsewhere.stand->lines, 0);
        QCOMPARE(secrets.all.value(name), stays);
    }

    void aNewUserAtTheSameAddressNeverLeavesTheUserBeforeWithTheNewPassword_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("a password is kept for the card") << 0;
        QTest::newRow("none is kept: taken from a file without one") << 1;
        QTest::newRow("none is kept: added with an empty one, its lines alone are kept") << 2;
    }

    // A new user at the same address and certificate, given a new password: the two are saved for the same, and cannot
    // stand side by side. Where the list cannot be written, the password kept before (where there is one) is put back,
    // and the next start signs in with it; where the list was written and the new password cannot be kept, the list is
    // put back. (Red before: the new password was kept first, in the place of the one before, which was gone where
    // that could not be put back: the outside review of 0.2.1, 2.8. And where none was kept, the new password was kept
    // first all the same: the fifth re-check of the outside review of 0.2.1, v2.1.) The sixth re-check of the outside
    // review of 0.2.1, w2.5: a card with no password is one that never had one (see addedAs), and not one marked as
    // having one whose record was taken out of the store.
    void aNewUserAtTheSameAddressNeverLeavesTheUserBeforeWithTheNewPassword()
    {
        QFETCH(int, kind);
        const bool kept = kind == 0;
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm kvm;
        QString id;
        QString user;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            id = addedAs(wall, at(kvm, u"Build server"_s), kind);
            QVERIFY(!id.isEmpty());
            if (kept) {
                QCOMPARE(settled(wall, id).state, u"online"_s);
            } else {
                QCOMPARE(settled(wall, id).errorCode, u"no_password"_s);
            }
            const QList<OwnKvm> before = wall.kvms();
            user = before.constFirst().user;
            QFile held(file);
            QVERIFY(held.open(QIODevice::ReadOnly));
            OwnKvm as = before.constFirst();
            as.user = u"operator"_s;
            QVERIFY(as.user != user);
            const auto refused = wall.change(id, as, u"given for operator"_s);
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string("not_saved"));
            QCOMPARE(wall.kvms(), before);
        }
        const QString name = LocalWall::secretOf(id);
        const QByteArray keptRecord = keptOfKind(kind, kvm.stand->address());
        QCOMPARE(secrets.all.value(name), keptRecord);
        QCOMPARE(secrets.all.contains(name), kind != 1);
        const NextStart next = atTheNextStart(file, secrets, id);
        QVERIFY(next.read);
        if (kept) {
            QCOMPARE(next.status.state, u"online"_s);
        } else {
            QCOMPARE(next.status.errorCode, u"no_password"_s);
        }
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            const QList<OwnKvm> before = wall.kvms();
            OwnKvm as = before.constFirst();
            as.user = u"operator"_s;
            secrets.refusesTheKeep = secrets.keeps + 1;
            const auto refused = wall.change(id, as, u"given for operator"_s);
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string("not_saved"));
            QCOMPARE(wall.kvms(), before);
        }
        QCOMPARE(core::Settings(file).remembered().kvms.constFirst().user, user);
        QCOMPARE(secrets.all.value(name), keptRecord);
        QCOMPARE(secrets.all.contains(name), kind != 1);
    }

    void aChangeOfUserIsNeverCutOffBesideAPasswordNotTypedForTheUser_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("a password is kept for the card") << 0;
        QTest::newRow("none is kept: taken from a file without one") << 1;
        QTest::newRow("none is kept: added with an empty one, its lines alone are kept") << 2;
    }

    // The fifth re-check of the outside review of 0.2.1, v2.1 and v2.4: a change of user at the same address and
    // certificate is cut off at every point at which the store or the list is written or read (as the program or
    // Windows may end there), and what a start finds at each of them signs in only with a pair that was typed
    // together: the user before with its password, or the new user with the one given for it, never the new password
    // beside the user before (where none was kept for the card, the new one was kept first), nor the old password
    // beside the new user. And where the change is made, the wall's own driver signs in as the new user at once, and
    // the next start does too (the made-up KVM takes the new user alone: a driver or a list with the user before is
    // refused). (Red before: where none was kept, the new password stood beside the user before between the two
    // writings.) The sixth re-check, w2.5 and w2.6: a card with no password is one that never had one (addedAs); a cut
    // whose copy of the file failed is no cut left out (the test failed to look at it, and passed on the rest); and
    // the starts at the cuts are not all alike: at every one that signs in with nothing, the card asks for a password,
    // and the pair of the new user was signed in with at one of them at least (and the one before where the card had
    // a password), so that the test does not pass where no start looked at a saved pair.
    void aChangeOfUserIsNeverCutOffBesideAPasswordNotTypedForTheUser()
    {
        QFETCH(int, kind);
        const bool kept = kind == 0;
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        MadeUpKvm kvm;
        QString id;
        struct Cut {
            QString file;
            QHash<QString, QByteArray> store;
        };
        QList<Cut> cuts;
        int notCopied = 0;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            id = addedAs(wall, at(kvm, u"Build server"_s), kind);
            QVERIFY(!id.isEmpty());
            if (kept) {
                QCOMPARE(settled(wall, id).state, u"online"_s);
            } else {
                QCOMPARE(settled(wall, id).errorCode, u"no_password"_s);
            }
            // From here the KVM takes the new user alone, with the password given for it.
            kvm.user = u"operator"_s;
            kvm.password = u"given for operator"_s;
            OwnKvm as = wall.kvms().constFirst();
            as.user = u"operator"_s;
            const auto cutHere = [&] {
                const QString copy = folder.filePath(u"cut%1.json"_s.arg(cuts.size() + notCopied));
                if (QFile::copy(file, copy)) {
                    cuts.append({copy, secrets.all});
                } else {
                    ++notCopied;
                }
            };
            secrets.aroundKeep = cutHere;
            secrets.aroundForget = [&](const QString&) { cutHere(); };
            secrets.onRead = [&](const QString&) { cutHere(); };
            const auto changed = wall.change(id, as, u"given for operator"_s);
            secrets.aroundKeep = {};
            secrets.aroundForget = {};
            secrets.onRead = {};
            QVERIFY2(changed.ok(), codeOf(changed).c_str());
            // The driver the change made signs in as the new user, with the new password.
            QCOMPARE(settled(wall, id).state, u"online"_s);
            QVERIFY(kvm.signedInAs.contains(u"operator:given for operator"_s));
        }
        QCOMPARE(notCopied, 0);
        QVERIFY(cuts.size() >= 3);
        const QStringList typedTogether{u"admin:secret"_s, u"operator:given for operator"_s};
        QStringList signedIn;
        for (const Cut& cut : cuts) {
            // The pair the cut leaves: the user the list names, and the password the store holds for it (a record is
            // three lines and the password); one that was typed together, or none.
            const QList<QByteArray> lines = cut.store.value(LocalWall::secretOf(id)).split('\n');
            const QString password = lines.size() >= 4 && lines.constFirst() == "QKVM-KVM-2"
                                         ? QString::fromUtf8(lines.mid(3).join('\n'))
                                         : QString();
            const QString pair = password.isEmpty()
                                     ? QString()
                                     : core::Settings(cut.file).remembered().kvms.constFirst().user + u":"_s + password;
            QVERIFY2(pair.isEmpty() || typedTogether.contains(pair),
                     qPrintable(u"a cut leaves %1, which nobody typed together"_s.arg(pair)));
            MemorySecrets atTheCut;
            atTheCut.all = cut.store;
            const qsizetype signedBefore = kvm.signedInAs.size();
            const NextStart next = atTheNextStart(cut.file, atTheCut, id);
            QVERIFY(next.read);
            for (qsizetype i = signedBefore; i < kvm.signedInAs.size(); ++i) {
                const QString attempt = kvm.signedInAs.at(i);
                const QString said = u"a start signed in with %1, which nobody typed together"_s.arg(attempt);
                QVERIFY2(typedTogether.contains(attempt), qPrintable(said));
                signedIn.append(attempt);
            }
            if (kvm.signedInAs.size() == signedBefore) {
                // A start that signs in with nothing asks for the password; or it is held back from a pair that was
                // refused to an earlier start (the sign-in pacing is the program's, not a wall's).
                const QString said = u"a start that signed in with nothing, for the pair \"%1\", said \"%2\""_s.arg(
                    pair, next.status.errorCode);
                if (pair.isEmpty()) {
                    QVERIFY2(next.status.errorCode == u"no_password"_s, qPrintable(said));
                } else {
                    QVERIFY2(next.status.errorCode == u"auth_failed"_s && signedIn.contains(pair), qPrintable(said));
                }
            }
        }
        QVERIFY2(signedIn.contains(u"operator:given for operator"_s), "no start signed in with the saved new pair");
        QCOMPARE(signedIn.contains(u"admin:secret"_s), kept);
        // Where the change was made, the list names the new user, the store holds its password, and the next start
        // signs in as that user.
        QCOMPARE(core::Settings(file).remembered().kvms.constFirst().user, u"operator"_s);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("given for operator", kvm.stand->address()));
        const NextStart next = atTheNextStart(file, secrets, id);
        QVERIFY(next.read);
        QCOMPARE(next.status.state, u"online"_s);
        QCOMPARE(kvm.signedInAs.constLast(), u"operator:given for operator"_s);
    }

    void aRefusedChangeOfUserSaysWhetherThePasswordKeptUntilThenIsKept_data()
    {
        QTest::addColumn<int>("how");
        QTest::addColumn<QString>("code");
        QTest::addColumn<bool>("kept");
        QTest::addColumn<int>("counted");
        QTest::addColumn<bool>("unsure");
        QTest::newRow("the list is refused, the password is put back") << 0 << u"not_saved"_s << true << 0 << false;
        QTest::newRow("the list is refused, the putting back is refused")
            << 1 << u"password_not_kept"_s << false << 1 << false;
        QTest::newRow("the list is refused, the putting back is refused, and the record stands")
            << 2 << u"not_saved"_s << true << 0 << false;
        QTest::newRow("the new password is refused, and the putting back")
            << 3 << u"password_not_kept"_s << false << 1 << false;
        QTest::newRow("the new password is refused, the putting back too, and the record stands")
            << 4 << u"not_saved"_s << true << 0 << false;
        QTest::newRow("it is not told whether the record is out, the putting back is refused, and it never went")
            << 5 << u"not_saved"_s << true << 0 << false;
        QTest::newRow("the list is refused, the putting back is refused, and the store cannot be read after it")
            << 6 << u"password_not_kept"_s << false << 1 << true;
        QTest::newRow("the same, and the record stands") << 7 << u"password_not_kept"_s << true << 1 << true;
        QTest::newRow("the list is refused, the putting back says it was done, and the store holds none")
            << 8 << u"password_not_kept"_s << false << 1 << false;
        QTest::newRow("the new password is refused, the putting back says it was done, and the store holds none")
            << 9 << u"password_not_kept"_s << false << 1 << false;
        QTest::newRow("it is not told whether the record is out, the putting back is refused, and no read follows")
            << 10 << u"password_not_kept"_s << false << 1 << true;
    }

    // The fifth re-check of the outside review of 0.2.1, v2.2 and v2.5: of a change of user that is refused after the
    // password kept for the card was taken out of the store, it is said that the password is gone (`password_not_kept`)
    // where the store holds nothing of it after the putting back was tried, whichever way the change was refused (the
    // settings could not be written: the answer was the settings' alone; or the new password could not be kept), and
    // that nothing was changed where the store holds it after all (it is read back, whatever the putting back said:
    // the person was told to type a password that is kept). A writing is counted where what the store holds is not
    // what it held. The sixth re-check, v2.2: where the putting back is said to have been done and the store does not
    // hold the record after it (rows 8 and 9), that is said as well, and not hidden by the answer to the putting back.
    // And v2.5: where the store cannot be read after the putting back (rows 6, 7 and 10), that is said as what it is,
    // that it could not be seen whether the password is still kept, and it is not taken for none: the person is not
    // told that nothing was changed, nor that the password is gone where it is there. (Planted: the answer to the
    // putting back taken for the store's word, red at rows 8 and 9; an unreadable store taken for none, red at 6, 7
    // and 10.)
    void aRefusedChangeOfUserSaysWhetherThePasswordKeptUntilThenIsKept()
    {
        QFETCH(int, how);
        QFETCH(QString, code);
        QFETCH(bool, kept);
        QFETCH(int, counted);
        QFETCH(bool, unsure);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm kvm;
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        const QString name = LocalWall::secretOf(id);
        const QByteArray record = savedFor("secret", kvm.stand->address());
        QCOMPARE(secrets.all.value(name), record);
        const QList<OwnKvm> before = wall.kvms();
        OwnKvm as = before.constFirst();
        as.user = u"operator"_s;
        const quint64 writtenBefore = wall.secretWrites(id);
        std::unique_ptr<QFile> held;
        if (how <= 2 || how == 6 || how == 7 || how == 8) {
            // (Something else has the file open: the list cannot be written.)
            held = std::make_unique<QFile>(file);
            QVERIFY(held->open(QIODevice::ReadOnly));
        }
        int readsSeen = 0;
        if (how == 1 || how == 2 || how == 6 || how == 7 || how == 9 || how == 10) {
            secrets.refusesTheKeep = secrets.keeps + 1; // (the putting back, or the new password: the first keep)
        }
        if (how == 3 || how == 4) {
            secrets.refuses = true; // (the new password, and the putting back)
        } else if (how == 5) {
            secrets.forgetsNothing = true;
            secrets.refusesTheRead = secrets.reads + 2; // (the one that says whether it is out)
            secrets.refusesTheKeep = secrets.keeps + 1;
        } else if (how == 6 || how == 7) {
            secrets.refusesTheRead = secrets.reads + 3; // (the one that follows the putting back)
        } else if (how == 10) {
            // (The one that says whether it is out, and the one that follows the putting back: no read from the
            // second.)
            secrets.refusesTheRead = secrets.reads + 2;
            secrets.onRead = [&](const QString&) {
                if (++readsSeen >= 2) {
                    secrets.refusesReads = true;
                }
            };
        }
        if (how == 2 || how == 4 || how == 7) {
            // (A store that refuses the keeping, and holds the record all the same.)
            secrets.aroundKeep = [&] { secrets.all.insert(name, record); };
        } else if (how == 8 || how == 9) {
            // (A store that says it kept the record, and does not hold it: put back by somebody else's restore of it.)
            secrets.aroundKeep = [&] { secrets.all.remove(name); };
        }
        const auto refused = wall.change(id, as, u"given for operator"_s);
        secrets.aroundKeep = {};
        secrets.onRead = {};
        secrets.refuses = false;
        secrets.refusesReads = false;
        secrets.refusesTheRead = 0;
        secrets.forgetsNothing = false;
        QVERIFY(!refused.ok());
        QCOMPARE(QString::fromStdString(refused.error().code), code);
        const QString said = QString::fromStdString(refused.error().message);
        if (unsure) {
            QVERIFY2(said.contains(u"could not be read to see whether the password kept until now is still kept"_s),
                     qPrintable(said));
            QVERIFY2(!said.contains(u"nothing was changed"_s), qPrintable(said));
            QVERIFY2(!said.contains(u"could not be put back"_s), qPrintable(said));
        } else if (kept) {
            QVERIFY2(said.endsWith(u"so nothing was changed."_s), qPrintable(said));
            QVERIFY2(!said.contains(u"has to be typed again"_s), qPrintable(said));
        } else {
            QVERIFY2(said.contains(u"could not be put back: it has to be typed again"_s), qPrintable(said));
            QVERIFY2(!said.contains(u"nothing was changed"_s), qPrintable(said));
        }
        QCOMPARE(wall.kvms(), before);
        QCOMPARE(secrets.all.contains(name), kept);
        QCOMPARE(secrets.all.value(name), kept ? record : QByteArray());
        QCOMPARE(wall.secretWrites(id), writtenBefore + static_cast<quint64>(counted));
        held.reset();
        // The device as it stands signs in with it, or asks for it.
        const NextStart next = atTheNextStart(file, secrets, id);
        QVERIFY(next.read);
        if (kept) {
            QCOMPARE(next.status.state, u"online"_s);
        } else {
            QCOMPARE(next.status.errorCode, u"no_password"_s);
        }
    }

    void aRefusedChangeOfUserOfACardThatNeverHadAPasswordSaysNothingOfOneToTypeAgain_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("the list is refused, and the putting back") << 0;
        QTest::newRow("the new password is refused, and the putting back") << 1;
    }

    // The sixth re-check of the outside review of 0.2.1, w2.4: a card added with an empty password has its lines alone
    // kept in the store, and no password. Where its change of user is refused after that record was taken out and the
    // store takes it back no more, nothing is lost that has to be typed again: it is told as any refused change that
    // lost nothing (the record that was there held no password), and not as a password that is gone. (Red before: the
    // lines alone counted as a record that was kept, and `password_not_kept` said the password was to be typed again.)
    void aRefusedChangeOfUserOfACardThatNeverHadAPasswordSaysNothingOfOneToTypeAgain()
    {
        QFETCH(int, how);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm kvm;
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        const QString id = addedAs(wall, at(kvm, u"Build server"_s), 2);
        QVERIFY(!id.isEmpty());
        QCOMPARE(settled(wall, id).errorCode, u"no_password"_s);
        const QString name = LocalWall::secretOf(id);
        QCOMPARE(secrets.all.value(name), savedFor("", kvm.stand->address()));
        const QList<OwnKvm> before = wall.kvms();
        OwnKvm as = before.constFirst();
        as.user = u"operator"_s;
        std::unique_ptr<QFile> held;
        if (how == 0) {
            held = std::make_unique<QFile>(file);
            QVERIFY(held->open(QIODevice::ReadOnly));
            secrets.refusesTheKeep = secrets.keeps + 1; // (the putting back)
        } else {
            secrets.refuses = true; // (the new password, and the putting back)
        }
        const auto refused = wall.change(id, as, u"given for operator"_s);
        secrets.refuses = false;
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("not_saved"));
        const QString said = QString::fromStdString(refused.error().message);
        QVERIFY2(said.endsWith(u"so nothing was changed."_s), qPrintable(said));
        QVERIFY2(!said.contains(u"typed again"_s), qPrintable(said));
        QCOMPARE(wall.kvms(), before);
        // (What the store holds is not what it held: counted as a writing, as ever.)
        QVERIFY(!secrets.all.contains(name));
        held.reset();
        QCOMPARE(atTheNextStart(file, secrets, id).status.errorCode, u"no_password"_s);
    }

    // The sixth re-check of the outside review of 0.2.1, w2.1: where the list goes first (a new user at the same
    // address, given a password), what stood for a server on no card of the list that is written (its note of a start
    // into BIOS setup, its doubt over: SetupOverrides::prune) went with the list, and was not brought back with the
    // list that is put back where the store does not keep the new password. The note goes after the new password is
    // kept, and not before: the card as it was has its server and its note. Where the change is made, it goes as ever.
    // (Planted: the list pruned as it is written, red at the note after the refusal.)
    void aServersEditRefusedAfterItsListWentFirstKeepsTheNoteOfItsStartIntoSetup()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::DriverPaces paces = quickDrivers();
        paces.redfish.overrides = std::make_shared<core::SetupOverrides>();
        LocalWall wall(settings, secrets, paces);
        OwnKvm server;
        server.kind = u"redfish"_s;
        server.address = u"https://127.0.0.1:1"_s;
        server.name = u"Rack node"_s;
        server.machine = u"server:"_s + QString(32, u'b');
        const base::Result<QString> added = wall.add(server, u"secret"_s);
        QVERIFY2(added.ok(), codeOf(added).c_str());
        const QString& id = added.value();
        const QDateTime over = QDateTime::currentDateTimeUtc().addSecs(-60);
        static_cast<void>(paces.redfish.overrides->mayBeSet(QUrl(server.address), server.machine, over));
        QVERIFY(paces.redfish.overrides->standing(QUrl(server.address), server.machine).has_value());
        // Its user is edited and the password typed, as the server of another number: what a sign-in of the person
        // found there (the card's own mark stays the one it was unless a password is typed).
        OwnKvm as = wall.kvms().constFirst();
        as.user = u"operator"_s;
        as.machine = u"server:"_s + QString(32, u'c');
        secrets.refusesTheKeep = secrets.keeps + 1;
        const auto refused = wall.change(id, as, u"given for operator"_s);
        QVERIFY(!refused.ok());
        QCOMPARE(wall.kvms().constFirst().machine, server.machine);
        QVERIFY2(paces.redfish.overrides->standing(QUrl(server.address), server.machine).has_value(),
                 "the note of its start into BIOS setup went with a list that was put back");
        // Where the same edit is made, the server that is on no card any more has no note.
        const auto changed = wall.change(id, as, u"given for operator"_s);
        QVERIFY2(changed.ok(), codeOf(changed).c_str());
        QCOMPARE(wall.kvms().constFirst().machine, as.machine);
        QVERIFY2(!paces.redfish.overrides->standing(QUrl(server.address), server.machine).has_value(),
                 "the note of a server on no card stayed where the list was changed");
    }

    // The sixth re-check of the outside review of 0.2.1, w2.2: a card that goes to another address with a new user,
    // whose store holds a record kept for that address and none for the one the card is at (what a settings backup put
    // back after an earlier move left under its id), has no password kept for it as it stands, and the list went first:
    // cut between the list and the new password, a start signed in as the new user with the password of that old
    // record, which nobody typed for it. The new password is kept first there, in the place of the old record, as where
    // one is kept for the card, and the list after it. At every point at which the store or the list is written or
    // read, a start signs in with nothing but the pair that was typed. (Planted: the list first, red at the cut after
    // it.)
    void aMoveToWhereTheStoreHoldsAnOldRecordNeverPairsTheNewUserWithItsPassword()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        MadeUpKvm from;
        MadeUpKvm to;
        to.user = u"operator"_s;
        to.password = u"typed"_s;
        QString id;
        struct Cut {
            QString file;
            QHash<QString, QByteArray> store;
        };
        QList<Cut> cuts;
        int notCopied = 0;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(from, u"Build server"_s), u"secret"_s).value();
            QCOMPARE(settled(wall, id).state, u"online"_s);
            // What a put back backup of the settings left in the store: a record kept for the address the card will go
            // to (an old password, another user's), and none for the one it is at.
            secrets.all.insert(LocalWall::secretOf(id), savedFor("dormant", to.stand->address()));
            OwnKvm as = wall.kvms().constFirst();
            as.address = to.stand->address();
            as.user = u"operator"_s;
            const auto cutHere = [&] {
                const QString copy = folder.filePath(u"cut%1.json"_s.arg(cuts.size() + notCopied));
                if (QFile::copy(file, copy)) {
                    cuts.append({copy, secrets.all});
                } else {
                    ++notCopied;
                }
            };
            secrets.aroundKeep = cutHere;
            secrets.aroundForget = [&](const QString&) { cutHere(); };
            secrets.onRead = [&](const QString&) { cutHere(); };
            const auto changed = wall.change(id, as, u"typed"_s);
            secrets.aroundKeep = {};
            secrets.aroundForget = {};
            secrets.onRead = {};
            QVERIFY2(changed.ok(), codeOf(changed).c_str());
            // (And the cut at the end, after the list is written and the password kept: the cuts before it are all
            // before the list was written, and no start of theirs signs in as the new user at the new place: the
            // seventh re-check of the outside review of 0.2.1, x2.6.)
            cutHere();
            QCOMPARE(settled(wall, id).state, u"online"_s);
            QVERIFY(to.signedInAs.contains(u"operator:typed"_s));
        }
        QCOMPARE(notCopied, 0);
        QVERIFY(cuts.size() >= 3);
        bool signedInAsTheNewUser = false;
        for (const Cut& cut : cuts) {
            MemorySecrets atTheCut;
            atTheCut.all = cut.store;
            const qsizetype signedAtFrom = from.signedInAs.size();
            const qsizetype signedAtTo = to.signedInAs.size();
            const NextStart next = atTheNextStart(cut.file, atTheCut, id);
            QVERIFY(next.read);
            for (qsizetype i = signedAtTo; i < to.signedInAs.size(); ++i) {
                const QString said =
                    u"a start signed in with %1, which nobody typed together"_s.arg(to.signedInAs.at(i));
                QVERIFY2(to.signedInAs.at(i) == u"operator:typed"_s, qPrintable(said));
                signedInAsTheNewUser = true;
            }
            // (The old record is saved for the address the card goes to: the card at the address it is at has none.)
            QCOMPARE(from.signedInAs.size(), signedAtFrom);
        }
        // A replay that signs in to no place at all passes the loop above and proves nothing: some start signed in as
        // the new user, with the password typed for it, at the place it went to. (Planted: the new password not kept
        // for the place it goes to, red here.)
        QVERIFY2(signedInAsTheNewUser, "no start signed in as the new user at the new place");
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("typed", to.stand->address()));
    }

    // ...and where that is cut off after the list is written and before the new password is kept (the program ended
    // there, or Windows did not answer), what the next start finds is the new user and no password: the password kept
    // for the user before stood beside the new user, and went to whatever answers at that address and certificate (a
    // controller put there anew among them), as the new one's. (Red before: the old record was taken out only once the
    // new password was kept; the outside re-check of 0.2.1, n2.1.)
    void aNewUserAtTheSameAddressNeverStandsBesideThePasswordKeptForTheOneBefore()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const QString cut = folder.filePath(u"cut.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm kvm;
        QString id;
        bool cutAt = false;
        QHash<QString, QByteArray> storeThen;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
            QCOMPARE(settled(wall, id).state, u"online"_s);
            OwnKvm as = wall.kvms().constFirst();
            as.user = u"operator"_s;
            // The program ends right before the new password is kept: what the next start finds is what stands then.
            secrets.aroundKeep = [&] {
                if (!cutAt) {
                    cutAt = QFile::copy(file, cut);
                    storeThen = secrets.all;
                }
            };
            const auto changed = wall.change(id, as, u"given for operator"_s);
            secrets.aroundKeep = {};
            QVERIFY2(changed.ok(), codeOf(changed).c_str());
        }
        QVERIFY(cutAt);
        const QString name = LocalWall::secretOf(id);
        QVERIFY(!storeThen.contains(name));
        QCOMPARE(secrets.all.value(name), savedFor("given for operator", kvm.stand->address()));
        QCOMPARE(core::Settings(cut).remembered().kvms.constFirst().user, u"operator"_s);
        MemorySecrets atTheCut;
        atTheCut.all = storeThen;
        const int logins = kvm.asked("/api/auth/login");
        const NextStart next = atTheNextStart(cut, atTheCut, id);
        QVERIFY(next.read);
        QCOMPARE(next.status.errorCode, u"no_password"_s);
        QCOMPARE(kvm.asked("/api/auth/login"), logins);
    }

    void aNewUserWhoseListCannotBePutBackIsNotLeftBesideTheDriverOfTheOneBefore_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("a password is kept for the card") << 0;
        QTest::newRow("none is kept: taken from a file without one") << 1;
        QTest::newRow("none is kept: added with an empty one, its lines alone are kept") << 2;
    }

    // ...and where the list was written, the new password could not be kept, and the list cannot be put back either,
    // the list stands with the new user and no password is kept beside it, and the KVM's driver is made for that: one
    // that asks for a password, and not the one of the user before, which would stand beside a list of the new user.
    // (Red before: the password before stayed in the store beside the new user, and the driver went on with it: the
    // outside re-check of 0.2.1, n2.7.)
    void aNewUserWhoseListCannotBePutBackIsNotLeftBesideTheDriverOfTheOneBefore()
    {
        QFETCH(int, kind);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm kvm;
        QString id;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            id = addedAs(wall, at(kvm, u"Build server"_s), kind);
            QVERIFY(!id.isEmpty());
            if (kind == 0) {
                QCOMPARE(settled(wall, id).state, u"online"_s);
            } else {
                QCOMPARE(settled(wall, id).errorCode, u"no_password"_s);
            }
            OwnKvm as = wall.kvms().constFirst();
            as.user = u"operator"_s;
            // The list is written; the new password is refused; and something else has the file open then, so that
            // the list as it was is not written back.
            std::unique_ptr<QFile> held;
            secrets.refusesTheKeep = secrets.keeps + 1;
            secrets.aroundKeep = [&] {
                if (!held) {
                    held = std::make_unique<QFile>(file);
                    static_cast<void>(held->open(QIODevice::ReadOnly));
                }
            };
            const auto refused = wall.change(id, as, u"given for operator"_s);
            secrets.aroundKeep = {};
            QVERIFY(held && held->isOpen());
            QVERIFY(!refused.ok());
            // It is said to be saved, with the password not kept, and not to have changed nothing (the second re-check
            // of the outside review of 0.2.1, r2.5: "so nothing was changed", with the new user on disk).
            QCOMPARE(refused.error().code, std::string("password_not_kept"));
            const QString said = QString::fromStdString(refused.error().message);
            QVERIFY2(said.startsWith(u"The change to this device was saved, but its password could not be kept"_s),
                     qPrintable(said));
            QVERIFY2(!said.contains(u"nothing was changed"_s), qPrintable(said));
            // What stands is one thing: the new user, with no password kept beside it, and a driver with none.
            QCOMPARE(wall.kvms().constFirst().user, u"operator"_s);
            QVERIFY(!secrets.all.contains(LocalWall::secretOf(id)));
            QCOMPARE(settled(wall, id).errorCode, u"no_password"_s);
        }
        QCOMPARE(core::Settings(file).remembered().kvms.constFirst().user, u"operator"_s);
        QVERIFY(!secrets.all.contains(LocalWall::secretOf(id)));
    }

    // The second re-check of the outside review of 0.2.1, r2.1: the password kept for the user before is taken out of
    // the store, and read back to be sure it is out, before the list is written; where that read does not answer, the
    // password may be out, and the change, refused, said nothing of it. It is put back then, so that the device as it
    // stands (the user before, in the list) has its password, and nothing is changed. (Red before: the store was left
    // without it, and the device's next start found no password.)
    void aPasswordThatCannotBeReadBackAfterItsDeletionIsPutBackAndNothingIsChanged()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm kvm;
        QString id;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
            QCOMPARE(settled(wall, id).state, u"online"_s);
            const QList<OwnKvm> before = wall.kvms();
            OwnKvm as = before.constFirst();
            as.user = u"operator"_s;
            // The reads of this change: what is kept now (first), and the one that says it is out (second).
            secrets.refusesTheRead = secrets.reads + 2;
            const auto refused = wall.change(id, as, u"given for operator"_s);
            secrets.refusesTheRead = 0;
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string("not_saved"));
            QVERIFY(QString::fromStdString(refused.error().message).endsWith(u"so nothing was changed."_s));
            QCOMPARE(wall.kvms(), before);
        }
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("secret", kvm.stand->address()));
        // ...and the next start signs in with it.
        const NextStart next = atTheNextStart(file, secrets, id);
        QVERIFY(next.read);
        QCOMPARE(next.status.state, u"online"_s);
    }

    // ...and where the store does not take it back in either, that is said, and not that nothing was changed: the
    // device is as it was in the list, with no password, and says what to do.
    void aPasswordThatCannotBePutBackIsSaidSo()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm kvm;
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        const QList<OwnKvm> before = wall.kvms();
        OwnKvm as = before.constFirst();
        as.user = u"operator"_s;
        secrets.refusesTheRead = secrets.reads + 2;
        secrets.refusesTheKeep = secrets.keeps + 1;
        const auto refused = wall.change(id, as, u"given for operator"_s);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("password_not_kept"));
        const QString said = QString::fromStdString(refused.error().message);
        QVERIFY2(said.contains(u"could not be put back: it has to be typed again"_s), qPrintable(said));
        QVERIFY2(!said.contains(u"nothing was changed"_s), qPrintable(said));
        QCOMPARE(wall.kvms(), before);
    }

    // The fifth re-check of the outside review of 0.2.1, v2.6: a card whose KVM has another computer on its screen
    // since, with no look that has said its video yet (its card says the video is unsure, which holds a short press of
    // the power button), is made a driver anew by an edit of its password, and that driver goes on as unsure until a
    // look of its own says the video: the wall hands it what the one before left (KvmdKept). (Planted: nothing handed
    // on, red at the card after the edit.)
    void aPasswordEditedWhereNoLookHasSaidTheVideoOfTheComputerOnScreenLeavesItUnsure()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        MadeUpKvm kvm;
        kvm.atx = true;
        kvm.powerLight = false;
        kvm.ports = {true, true};
        kvm.signal = false;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        static_cast<void>(settled(wall, id));
        // (The first look of a KVM with several inputs says nothing of its video: the sixth re-check of the outside
        // review of 0.2.1, u2.7. The next asking looks again, and it says it.)
        QTRY_VERIFY_WITH_TIMEOUT(!statusOf(wall).value(id).videoUnsure, 60000);
        // Somebody presses the button on the KVM: another computer is on screen, and its streamer says nothing of a
        // picture from then on (as one does that rests).
        kvm.shown = 1;
        kvm.instead["/api/streamer"_ba] = good({{u"streamer"_s, QJsonValue::Null}});
        QTRY_VERIFY_WITH_TIMEOUT(statusOf(wall).value(id).shownPort == 1, 60000);
        QVERIFY(statusOf(wall).value(id).videoUnsure);
        // Its password is edited: the driver is made anew, and has not looked yet.
        kvm.password = u"another one"_s;
        QVERIFY(wall.change(id, wall.kvms().constFirst(), u"another one"_s).ok());
        // And before that driver has looked at all, a short press of the power button is refused, with nothing pressed
        // (the sixth re-check of the outside review of 0.2.1, v2.6: a confirmation opened before the edit still reached
        // the board in that window). (Planted: the refusal only where a look has been, red here.)
        const auto early = doneBy(wall, id, core::Action::plain(u"atx_power"_s));
        QVERIFY(!early.ok());
        QCOMPARE(early.error().code, std::string("power_unknown"));
        QCOMPARE(kvm.asked("/api/atx/click"_ba), 0);
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QTRY_VERIFY_WITH_TIMEOUT(statusOf(wall).value(id).shownPort == 1, 60000);
        QVERIFY(statusOf(wall).value(id).videoUnsure);
    }

    // The fifth re-check of the outside review of 0.2.1, u2.6: the id a new card is given is none that the store holds
    // a record under, whoever's it is (the store is the Windows account's: another list of the account, a copy of the
    // settings, or a card taken off, may have one there), and the record stays as it was: the new card's password was
    // kept over it, and read as its own. (Planted: the id drawn against the lists alone, red at the asking.)
    void aNewKvmsIdIsNoneThatTheStoreHoldsARecordUnder()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        const QByteArray another = savedFor("of another list", kvm.stand->address());
        QStringList asked;
        // (The first id drawn is one a record of another list stands under.)
        secrets.onRead = [&](const QString& name) {
            if (asked.isEmpty()) {
                secrets.all.insert(name, another);
            }
            if (!asked.contains(name)) {
                asked.append(name);
            }
        };
        const auto added = wall.add(at(kvm, u"Build server"_s), u"secret"_s);
        secrets.onRead = {};
        QVERIFY2(added.ok(), codeOf(added).c_str());
        QVERIFY(asked.size() >= 2);
        const QString name = LocalWall::secretOf(added.value());
        QVERIFY(name != asked.constFirst());
        QCOMPARE(secrets.all.value(asked.constFirst()), another);
        QCOMPARE(secrets.all.value(name), savedFor("secret", kvm.stand->address()));
    }

    // The sixth re-check of the outside review of 0.2.1, u2.6 (the part that was left): where the store cannot say
    // whether it holds a record under an id (it says so of every id asked about), nine ids in turn are asked about and
    // there is no id for a new card then, and the add is refused, and each card of an import with it: the ninth id
    // stood, unasked, and the password kept after could have been written over a record of another list, or a card
    // taken without one forgot what was there. What stands under the ids asked about stays as it was, and nothing is
    // kept or forgotten. The seventh re-check, x2.9: and the budget is shown to be nine reads for each draw, no more
    // and no fewer: the refusal comes at the ninth failure, and not at the first (the next case) or the tenth.
    // (Planted: the ninth id taken, red at what stands under it; the refusal at the first failure, red at the number
    // of reads.)
    void aNewKvmIsRefusedWhereTheStoreCannotSayWhetherItHoldsARecordUnderItsId()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm first;
        const MadeUpKvm second;
        const MadeUpKvm third;
        const QByteArray another = savedFor("of another list", first.stand->address());
        // (A record of another list stands under every id asked about, and the store says nothing of it.)
        QStringList asked;
        secrets.refusesReads = true;
        secrets.onRead = [&](const QString& name) {
            asked.append(name);
            secrets.all.insert(name, another);
        };
        int forgotten = 0;
        secrets.aroundForget = [&](const QString&) { ++forgotten; };
        const auto added = wall.add(at(first, u"Build server"_s), u"secret"_s);
        LocalWall::FromAFile with;
        with.kvm = at(second, u"With one"_s);
        with.password = u"from the file"_s;
        LocalWall::FromAFile without;
        without.kvm = at(third, u"Without one"_s);
        const QList<base::Result<QString>> came = wall.takeFromAFile({with, without});
        secrets.onRead = {};
        secrets.aroundForget = {};
        secrets.refusesReads = false;
        QVERIFY(!added.ok());
        QCOMPARE(added.error().code, std::string("not_saved"));
        QCOMPARE(came.size(), 2);
        QVERIFY(!came.at(0).ok());
        QVERIFY(!came.at(1).ok());
        QCOMPARE(came.at(1).error().code, std::string("not_saved"));
        QVERIFY(wall.kvms().isEmpty());
        // Nine reads for each of the three draws (the add's, and one for each row of the import).
        QCOMPARE(secrets.reads, 27);
        QCOMPARE(secrets.keeps, 0);
        QCOMPARE(forgotten, 0);
        // Every record that stood there stands as it was (as bytes of their own, not those they were put there as), and
        // what stands there is what was asked about.
        const QSet<QString> names(secrets.all.keyBegin(), secrets.all.keyEnd());
        QCOMPARE(names, QSet<QString>(asked.cbegin(), asked.cend()));
        for (auto one = secrets.all.cbegin(); one != secrets.all.cend(); ++one) {
            QCOMPARE(one.value(), savedFor("of another list", first.stand->address()));
        }
    }

    // The seventh re-check of the outside review of 0.2.1, x2.9: a store that cannot say of eight ids in a row, and
    // says of the ninth, gives the ninth: the add is made, with the ninth id. (Planted: the refusal at the first
    // failure, red at the add.)
    void aStoreThatCouldNotSayOfEightIdsInARowIsAskedAboutTheNinth()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        secrets.onRead = [&](const QString&) { secrets.refusesReads = secrets.reads <= 8; };
        const auto added = wall.add(at(kvm, u"Build server"_s), u"secret"_s);
        secrets.onRead = {};
        secrets.refusesReads = false;
        QVERIFY2(added.ok(), codeOf(added).c_str());
        QCOMPARE(secrets.reads, 9);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(added.value())), savedFor("secret", kvm.stand->address()));
    }

    // ...and the nine are of ids in turn (the seventh re-check of the outside review of 0.2.1, x2.8): a record that is
    // there under one is an answer, and ends the turn; eight failures, a record, eight failures and an id that the
    // store says none of give that id, and the record stands as it was. (Planted: the count never reset, red at the
    // add.)
    void aRecordThatStandsUnderAnIdEndsTheCountOfIdsTheStoreCouldNotSayOf()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        const QByteArray another = savedFor("of another list", kvm.stand->address());
        QString planted;
        // (Reads 1 to 8 fail, the 9th finds a record, 10 to 17 fail, the 18th says there is none.)
        secrets.onRead = [&](const QString& name) {
            secrets.refusesReads = secrets.reads != 9 && secrets.reads < 18;
            if (secrets.reads == 9) {
                planted = name;
                secrets.all.insert(name, another);
            }
        };
        const auto added = wall.add(at(kvm, u"Build server"_s), u"secret"_s);
        secrets.onRead = {};
        secrets.refusesReads = false;
        QVERIFY2(added.ok(), codeOf(added).c_str());
        QCOMPARE(secrets.reads, 18);
        QVERIFY(!planted.isEmpty() && planted != LocalWall::secretOf(added.value()));
        QCOMPARE(secrets.all.value(planted), savedFor("of another list", kvm.stand->address()));
    }

    void aStoreThatHoldsOrCannotSayOfEveryIdIsAskedAboutNoMoreThanSixtyFour_data()
    {
        QTest::addColumn<bool>("alternates");
        QTest::newRow("a record under every id") << false;
        QTest::newRow("every second answer an error, and a record under the others") << true;
    }

    // ...and in all: a store that holds a record under every id it is asked about, or answers every second one with an
    // error, gives no id either, and the add does not wait for one for ever: it is refused after sixty-four reads, and
    // what stands there stands as it was. (Planted: a bound of 640, red at the number of reads.)
    void aStoreThatHoldsOrCannotSayOfEveryIdIsAskedAboutNoMoreThanSixtyFour()
    {
        QFETCH(bool, alternates);
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        const QByteArray another = savedFor("of another list", kvm.stand->address());
        secrets.onRead = [&](const QString& name) {
            secrets.refusesReads = alternates && secrets.reads % 2 == 1;
            secrets.all.insert(name, another);
        };
        const auto added = wall.add(at(kvm, u"Build server"_s), u"secret"_s);
        secrets.onRead = {};
        secrets.refusesReads = false;
        QVERIFY(!added.ok());
        QCOMPARE(added.error().code, std::string("not_saved"));
        QCOMPARE(secrets.reads, 64);
        QCOMPARE(secrets.keeps, 0);
        QVERIFY(wall.kvms().isEmpty());
        for (auto one = secrets.all.cbegin(); one != secrets.all.cend(); ++one) {
            QCOMPARE(one.value(), savedFor("of another list", kvm.stand->address()));
        }
    }

    // The seventh re-check of the outside review of 0.2.1, x2.5: a batch of an import whose list cannot be written
    // takes out of the store what the batch wrote, and no more: a card taken without a password wrote nothing, and a
    // record that stands under its id by then (another profile's restore put it there between the drawing of the id and
    // the failure) is not the batch's to take out, nor is the id forgotten at all where nothing was written under it.
    // (Planted: every row forgotten at the failure, red at the record; the row without a password forgetting its id
    // as it is taken, red at what was forgotten.)
    void aBatchThatIsNotKeptTakesOutOnlyWhatItWrote()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm already;
        QVERIFY(wall.add(at(already, u"Already"_s), u"secret"_s).ok());
        const MadeUpKvm without;
        const MadeUpKvm with;
        const QByteArray another = savedFor("of another list", without.stand->address());
        QStringList asked;
        QStringList forgotten;
        QString planted;
        secrets.onRead = [&](const QString& name) { asked.append(name); };
        secrets.aroundForget = [&](const QString& name) { forgotten.append(name); };
        // (The second row's password is kept after both ids were drawn, and nothing was written for the first row.)
        secrets.aroundKeep = [&] {
            if (planted.isEmpty() && asked.size() >= 2) {
                planted = asked.at(0);
                secrets.all.insert(planted, another);
            }
        };
        LocalWall::FromAFile bare;
        bare.kvm = at(without, u"Without one"_s);
        LocalWall::FromAFile kept;
        kept.kvm = at(with, u"With one"_s);
        kept.password = u"from the file"_s;
        const QList<base::Result<QString>> came = [&] {
            QFile inTheWay(file); // (something else has the list open: it cannot be written)
            return inTheWay.open(QIODevice::ReadOnly) ? wall.takeFromAFile({bare, kept})
                                                      : QList<base::Result<QString>>{};
        }();
        secrets.onRead = {};
        secrets.aroundKeep = {};
        secrets.aroundForget = {};
        QCOMPARE(came.size(), 2);
        QVERIFY(!came.at(0).ok());
        QVERIFY(!came.at(1).ok());
        QCOMPARE(came.at(0).error().code, std::string("not_saved"));
        QCOMPARE(wall.kvms().size(), 1);
        QCOMPARE(asked.size(), 2);
        QCOMPARE(planted, asked.at(0));
        // (Only the row that wrote a password is taken out again.)
        QCOMPARE(forgotten, QStringList{asked.at(1)});
        QCOMPARE(secrets.all.value(planted), savedFor("of another list", without.stand->address()));
        QVERIFY(!secrets.all.contains(asked.at(1)));
    }

    void aRefusedMoveToWhereTheStoreHoldsAnOldRecordSaysThatRecordIsLost_data()
    {
        QTest::addColumn<bool>("readFails");
        QTest::addColumn<QString>("said");
        QTest::newRow("it could not be put back") << false << u"could not be put back"_s;
        QTest::newRow("the store cannot be read after it") << true << u"could not be read to see whether"_s;
    }

    // The seventh re-check of the outside review of 0.2.1, x2.2: a card that goes to another address with a new user,
    // and the store's only record under its id is one kept for that address (what a settings backup put back left): the
    // new password is kept over it, and where the list cannot be written, the old record is not put back, or the store
    // cannot be read to see whether it is, that is said, and not that nothing was changed. (Planted: only the record
    // of the card as it is looked at, red at the code.)
    void aRefusedMoveToWhereTheStoreHoldsAnOldRecordSaysThatRecordIsLost()
    {
        QFETCH(bool, readFails);
        QFETCH(QString, said);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        MadeUpKvm from;
        MadeUpKvm to;
        LocalWall wall(settings, secrets, quick());
        const QString id = wall.add(at(from, u"Build server"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        // The card's own record is out, and one kept for the address it will go to stands in the store.
        secrets.all.insert(LocalWall::secretOf(id), savedFor("dormant", to.stand->address()));
        OwnKvm as = wall.kvms().constFirst();
        as.address = to.stand->address();
        as.user = u"operator"_s;
        const QString before = wall.kvms().constFirst().address;
        base::Result<void> refused = base::Error{"never", "the change was not made"};
        {
            QFile inTheWay(file); // (something else has the list open: it cannot be written)
            QVERIFY(inTheWay.open(QIODevice::ReadOnly));
            if (readFails) {
                secrets.refusesTheRead = secrets.reads + 2; // (what is kept now; and the one after the putting back)
            } else {
                secrets.refusesTheKeep = secrets.keeps + 2; // (the new password; and the putting back of the old)
            }
            refused = wall.change(id, as, u"typed"_s);
            secrets.refusesTheRead = 0;
            secrets.refusesTheKeep = 0;
        }
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("password_not_kept"));
        const QString words = QString::fromStdString(refused.error().message);
        QVERIFY2(words.contains(u"at another address or certificate"_s), qPrintable(words));
        QVERIFY2(words.contains(said), qPrintable(words));
        QVERIFY2(!words.contains(u"nothing was changed"_s), qPrintable(words));
        QCOMPARE(wall.kvms().constFirst().address, before);
    }

    // The second re-check of the outside review of 0.2.1, n2.8: a window's asking for a KVM live is answered a turn
    // later, from the KVM as it is on the wall then, and an edit between the call and that turn made it another KVM,
    // and opened the new driver's live for a window that asked for what stood there before. It is refused instead, as a
    // question held to its KVM is, and nothing is asked of the one that is there now. (Red before: handed over live,
    // and the new KVM asked for its stream.)
    void aKvmEditedBetweenTheAskingAndItsTurnIsNotHadLive()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        const MadeUpKvm other;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QList<base::Error> refused;
        int handedOver = 0;
        const auto noted = [&](const base::Result<std::unique_ptr<core::Live>>& made) {
            if (made) {
                ++handedOver;
            } else {
                refused.append(made.error());
            }
        };
        wall.openLive(id, {}, {1920, 30}, noted);
        // (The turn has not come: this is the very turn of the call.)
        QVERIFY(wall.change(id, at(other, u"Build server"_s), u"secret"_s).ok());
        QTRY_COMPARE(refused.size(), 1);
        QCOMPARE(refused[0].code, std::string(core::notWhereItWas));
        QCOMPARE(handedOver, 0);
        QTest::qWait(300);
        QVERIFY(other.stand->asked.isEmpty());
        // A name or a group is no other KVM: it is had live as it was.
        OwnKvm renamed = wall.kvms().constFirst();
        renamed.name = u"Storage"_s;
        wall.openLive(id, {}, {1920, 30}, noted);
        QVERIFY(wall.change(id, renamed, std::nullopt).ok());
        QTRY_COMPARE(handedOver, 1);
        QCOMPARE(refused.size(), 1);
    }

    void aRecordOfTwoACutLeftIsMadeOneAtTheNextStart_data()
    {
        QTest::addColumn<QString>("named");  // which of the two the list names: "first", "second" or "neither"
        QTest::addColumn<bool>("encrypted"); // a KVM over HTTPS, asked what it is at a start; else one that is not
        QTest::addColumn<bool>("refused");   // Windows does not take that start's keeping
        QTest::newRow("the list names the one it went to") << u"second"_s << false << false;
        QTest::newRow("the list names the one it came from") << u"first"_s << false << false;
        QTest::newRow("over HTTPS, asked at the start") << u"second"_s << true << false;
        QTest::newRow("the list names neither") << u"neither"_s << false << false;
        QTest::newRow("Windows does not take it") << u"second"_s << false << true;
    }

    void aRecordOfTwoACutLeftIsMadeOneAtTheNextStart()
    {
        // Review cx6-1, M2: a record of two (6.1) that a cut left, the program ended between the settings' writing and
        // the last keeping, or Windows not taking that keeping, stayed in the store until that card's next change, and
        // a version before 0.2.0 read it as none. A start makes it one before anything reads it: the record for the KVM
        // as the list has it, alone; whichever of the two that is, and whether or not the KVM is asked what it is at
        // that start. Where the list names neither, it stays as it is, used for nothing; where Windows does not take
        // the one, the two stay, which hold the password, and the next start makes it one. (Nobody is at these
        // addresses, and nothing looks at these walls.)
        QFETCH(QString, named);
        QFETCH(bool, encrypted);
        QFETCH(bool, refused);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const core::testing::NobodyThere one;
        const core::testing::NobodyThere two;
        const core::testing::NobodyThere three;
        const QByteArray certificate = encrypted ? QByteArray(32, 'c') : QByteArray();
        const auto addressOf = [encrypted](const core::testing::NobodyThere& nobody) {
            return encrypted ? u"https://127.0.0.1:%1"_s.arg(nobody.port()) : nobody.address();
        };
        const QString first = addressOf(one);
        const QString second = addressOf(two);
        QString id;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            OwnKvm kvm;
            kvm.address = named == u"first"_s ? first : named == u"second"_s ? second : addressOf(three);
            kvm.knownByCertificate = encrypted;
            kvm.certificate = certificate;
            id = wall.add(kvm, u"typed when it was added"_s).value();
        }
        const QString name = LocalWall::secretOf(id);
        const QByteArray before = savedFor("secret", first, certificate);
        const QByteArray after = savedFor("another one", second, certificate);
        const QByteArray both = "QKVM-KVM-2+\n" + QByteArray::number(before.size()) + '\n' + before + after;
        secrets.all.insert(name, both);
        // (Whether the KVM was asked what it is at that start, and its password as the file of the wall takes it.)
        struct Started {
            bool asked = false;
            QString password;
        };
        const auto started = [&] {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            const LocalWall::AsAFile asFile = wall.asAFile(true);
            return Started{wall.wasAskedWhatItIs(id),
                           asFile.content.devices.value_or(QList<core::exchange::Device>()).value(0).password};
        };
        const QString itsOwn = named == u"first"_s ? u"secret"_s : named == u"second"_s ? u"another one"_s : QString();
        const QByteArray madeOne = named == u"neither"_s ? both : named == u"first"_s ? before : after;
        secrets.refuses = refused;
        const Started once = started();
        QCOMPARE(once.asked, encrypted);
        QCOMPARE(once.password, itsOwn);
        QCOMPARE(secrets.all.value(name), refused ? both : madeOne);
        // The next start keeps nothing more where it was made one, and makes it one where Windows did not take it.
        secrets.refuses = false;
        const int keeps = secrets.keeps;
        QCOMPARE(started().password, itsOwn);
        QCOMPARE(secrets.keeps, keeps + (refused ? 1 : 0));
        QCOMPARE(secrets.all.value(name), madeOne);
    }

    void aRecordInTheStoreForAnotherPlaceThanTheListNamesIsUsedForNothing_data()
    {
        QTest::addColumn<bool>("encrypted");
        QTest::addColumn<QByteArray>("what"); // what the password in the store was saved for
        QTest::newRow("on its way to another address") << false << "another address"_ba;
        QTest::newRow("on its way to another address, both known by one certificate") << true << "another address"_ba;
        QTest::newRow("on its way under another certificate") << true << "another certificate"_ba;
    }

    void aRecordInTheStoreForAnotherPlaceThanTheListNamesIsUsedForNothing()
    {
        // The store holds a record saved for another address or certificate than the list names: as a change of an
        // earlier build left it where the program ended between the keeping of the new password and the writing of
        // the list (the PC lost its power). It was given for something else than the list names, and what the list
        // names never hears it. (A change of this build keeps both records until the list is written, and the card has
        // its password wherever it is cut off: aChangeCutOffAnywhereLeavesTheCardItsPassword, 6.1. The store is put
        // into this state by hand.)
        QFETCH(bool, encrypted);
        QFETCH(QByteArray, what);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const std::optional<core::testing::Tls> own = encrypted ? std::optional(tls("first")) : std::nullopt;
        const MadeUpKvm kvm(own);
        const MadeUpKvm elsewhere(own);
        const QString address = kvm.stand->address();
        const QByteArray certificate = encrypted ? sha256Of("first") : QByteArray();
        const core::KvmdDevice::Pace pace = encrypted ? overTls() : quick();
        QString id;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, pace);
            id = wall.add(encrypted ? knownAt(address, certificate) : at(kvm), u"secret"_s).value();
            QCOMPARE(settled(wall, id).state, u"online"_s);
        }
        const QString name = LocalWall::secretOf(id);
        QCOMPARE(secrets.all.value(name), savedFor("secret", address, certificate));
        // What that KVM was asked up to here, and on how many lines. (Counted once the made-up
        // KVM has seen all of it: a line the wall before had made in its last moment is noted
        // there when the loop next turns.)
        QTest::qWait(300);
        const qsizetype asked = kvm.stand->asked.size();
        const int lines = kvm.stand->lines;
        const int spoken = spokenLines(*kvm.stand);
        const int signIns = kvm.signIns;
        // The keeping was done, and the writing never came.
        const QByteArray stays = what == "another address"
                                     ? savedFor("given for elsewhere", elsewhere.stand->address(), certificate)
                                     : savedFor("given for elsewhere", address, sha256Of("second"));
        secrets.all.insert(name, stays);

        const NextStart next = atTheNextStart(file, secrets, id);
        QVERIFY(next.read);
        QCOMPARE(next.address, address);
        QCOMPARE(next.status.errorCode, u"no_password"_s);
        QCOMPARE(next.status.state, u"auth"_s);
        // What the KVM at the address the list names heard of it: nothing at all, on no line,
        // where it is kept that it was asked what it is (over HTTPS); and where it is asked that
        // at every start (over plain HTTP), that question and nothing else.
        if (encrypted) {
            QCOMPARE(kvm.stand->asked.size(), asked);
            QCOMPARE(kvm.stand->lines, lines);
        } else {
            QVERIFY(heardOnlyTheQuestionsSince(*kvm.stand, asked));
            QCOMPARE(spokenLines(*kvm.stand), spoken + 3);
        }
        QCOMPARE(kvm.signIns, signIns);
        QVERIFY(elsewhere.stand->asked.isEmpty());
        QCOMPARE(elsewhere.stand->lines, 0);
        // Nothing is made of what is in the store, and nothing is taken out of it.
        QCOMPARE(secrets.all.value(name), stays);
        // Typed anew for the KVM as the list has it, it is its password.
        core::Settings settings(file);
        LocalWall wall(settings, secrets, pace);
        QVERIFY(wall.change(id, wall.kvms().constFirst(), u"secret"_s).ok());
        QCOMPARE(secrets.all.value(name), savedFor("secret", address, certificate));
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QCOMPARE(kvm.signIns, signIns + 1);
        QVERIFY(elsewhere.stand->asked.isEmpty());
    }

    void aKvmIsNotKnownByTheCertificateAnotherKvmOfTheWallIsKnownBy()
    {
        // Two KVMs of the wall change places: their addresses were handed out anew. The card of
        // the one says that the certificate does not match, and what answers there shows the
        // other's. Said yes to, the one's kept password would go to the other, a card named for
        // the one would press the other's buttons, and two entries would hold one KVM, each with
        // its own "one thing at a time". The wall is the last that is asked, and refuses.
        // (Nobody is at these addresses, and nothing looks at this wall.)
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const core::testing::NobodyThere one;
        const core::testing::NobodyThere two;
        const core::testing::NobodyThere three;
        const auto encryptedAt = [](const core::testing::NobodyThere& nobody) {
            return u"https://127.0.0.1:%1"_s.arg(nobody.port());
        };
        const QByteArray first(32, 'c');
        const QByteArray second(32, 'd');
        OwnKvm build = knownAt(encryptedAt(one), first);
        build.name = u"Build server"_s;
        const QString twin = wall.add(build, u"secret"_s).value();
        const QString id = wall.add(knownAt(encryptedAt(two), second), u"another one"_s).value();
        OwnKvm vouchedFor;
        vouchedFor.address = encryptedAt(three);
        const QString byWindows = wall.add(vouchedFor, u"a third"_s).value();
        const QList<OwnKvm> before = wall.kvms();
        const QHash<QString, QByteArray> kept = secrets.all;
        const int keeps = secrets.keeps;
        const QSignalSpy changed(&wall, &LocalWall::changed);
        for (const QString& which : {id, byWindows}) {
            const auto refused = wall.knowBy(which, first);
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string("same_device"));
            QCOMPARE(QString::fromStdString(refused.error().message),
                     u"This is the same device as \"Build server\", which is on the wall already (127.0.0.1:%1)"_s.arg(
                         one.port()));
        }
        QCOMPARE(wall.kvms(), before);
        QCOMPARE(secrets.all, kept);
        QCOMPARE(secrets.keeps, keeps);
        QCOMPARE(wall.secretWrites(id), quint64{0});
        QVERIFY(changed.isEmpty());

        // Its own certificate is nobody else's, and neither is one that no KVM is known by.
        QVERIFY(wall.knowBy(twin, first).ok());
        QVERIFY(changed.isEmpty());
        QVERIFY(wall.knowBy(id, QByteArray(32, 'e')).ok());
        QCOMPARE(changed.count(), 1);
        // And once the other is off the wall, nobody is known by its certificate.
        QVERIFY(wall.remove(twin).ok());
        QVERIFY(wall.knowBy(id, first).ok());
        QCOMPARE(wall.kvms().constFirst().certificate, first);
    }

    void aKvmThatSaysItIsKnownByACertificateThatIsNoneHasNoPassword_data()
    {
        QTest::addColumn<QByteArray>("certificate");
        QTest::newRow("an empty one") << QByteArray();
        QTest::newRow("one that was cut short") << QByteArray(31, 'c');
        QTest::newRow("one that is too long") << QByteArray(33, 'c');
    }

    void aKvmThatSaysItIsKnownByACertificateThatIsNoneHasNoPassword()
    {
        // A list that was written by hand, or damaged in one place, can say of a KVM that it is
        // known by a certificate and name none that is one. No secret is that KVM's password,
        // whatever it says it was saved for: the wall itself gives its driver none, and does not
        // lean on the driver to send nothing. "Known by a certificate that is empty" is not
        // "known by none" either: what was saved for the one is not the other's.
        QFETCH(QByteArray, certificate);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm kvm(tls("first"));
        const QString address = kvm.stand->address();
        OwnKvm own = knownAt(address, certificate);
        own.id = u"0123abcd"_s;
        own.name = u"Build server"_s;
        {
            core::Settings settings(file);
            core::Remembered remembered;
            remembered.kvms = {own};
            QVERIFY(settings.remember(remembered).ok());
        }
        const QString name = LocalWall::secretOf(own.id);
        // What the store may hold for it. Saved for what stands in the list, in the form before
        // this one and in this one; and saved for the address and no certificate, in both.
        const QByteArray written = address.toUtf8();
        const QList<QByteArray> held{
            "QKVM-KVM-1\n" + written + "\n" + certificate.toHex() + "\nsecret",
            "QKVM-KVM-1\n" + written + "\n\nsecret",
            "QKVM-KVM-2\n" + written + "\nsha256:" + certificate.toHex() + "\nsecret",
            savedFor("secret", address, certificate),
            savedFor("secret", address),
        };
        for (const QByteArray& one : held) {
            secrets.all.insert(name, one);
            core::Settings settings(file);
            QCOMPARE(settings.remembered().kvms, QList<OwnKvm>{own});
            LocalWall wall(settings, secrets, quick());
            const core::Status status = settled(wall, own.id);
            QCOMPARE(status.errorCode, u"no_password"_s);
            QCOMPARE(status.errorMessage, u"No password saved for this device"_s);
            QCOMPARE(status.state, u"auth"_s);
            auto signer = wall.signerIn(own.id, QUrl(address), u"admin"_s, quickDrivers());
            QVERIFY(signer.ok());
            const auto who =
                answerTo<core::OneSignIn::Said>([&signer](auto done) { signer.value()->identify(std::move(done)); });
            QCOMPARE(who.error().code, std::string("no_password"));
            // A password that is given for it is not kept either: none could ever go out under
            // what is no certificate. Said as its driver says it, with what to do about it.
            const int keeps = secrets.keeps;
            const QSignalSpy changed(&wall, &LocalWall::changed);
            const auto refused = wall.change(own.id, wall.kvms().constFirst(), u"secret"_s);
            QVERIFY(!refused.ok());
            QCOMPARE(refused.error().code, std::string("cert_invalid"));
            QCOMPARE(refused.error().message,
                     std::string("The certificate saved for this device cannot be read. Look at its certificate "
                                 "and trust it again."));
            QCOMPARE(secrets.keeps, keeps);
            QCOMPARE(secrets.all.value(name), one);
            QVERIFY(changed.isEmpty());
            // A new name is none of that.
            OwnKvm renamed = wall.kvms().constFirst();
            renamed.name = u"Renamed"_s;
            QVERIFY(wall.change(own.id, renamed, std::nullopt).ok());
            QVERIFY(wall.change(own.id, own, std::nullopt).ok());
            QCOMPARE(secrets.keeps, keeps);
            QTest::qWait(150);
            QVERIFY(kvm.stand->asked.isEmpty());
            QCOMPARE(kvm.stand->lines, 0);
        }
        // Nor is one put on the wall that way.
        {
            core::Settings settings(folder.filePath(u"other.json"_s));
            LocalWall wall(settings, secrets, quick());
            const int keeps = secrets.keeps;
            QCOMPARE(wall.add(knownAt(address, certificate), u"secret"_s).error().code, std::string("cert_invalid"));
            QVERIFY(wall.kvms().isEmpty());
            QCOMPARE(secrets.keeps, keeps);
        }

        // Once somebody has looked at what it shows and said yes, it is known by that: and its
        // password, which was never its own under what was no certificate, is typed anew.
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        QVERIFY(wall.knowBy(own.id, sha256Of("first")).ok());
        QCOMPARE(settled(wall, own.id).errorCode, u"no_password"_s);
        // (The yes was to a certificate. What shows it was asked what it is, under that
        // certificate, before anything else could go to it: and nothing else did.)
        QVERIFY(heardOnlyTheQuestions(*kvm.stand));
        QVERIFY(wall.change(own.id, wall.kvms().constFirst(), u"secret"_s).ok());
        QCOMPARE(secrets.all.value(name), savedFor("secret", address, sha256Of("first")));
        QCOMPARE(settled(wall, own.id).state, u"online"_s);
        QCOMPARE(kvm.signIns, 1);
    }

    void whoeverAsksHowTheKvmsAreIsToldWhatTheLookThatBeganFound()
    {
        // The first asking of a wall begins the look at each of its KVMs, and waits a moment for
        // it. Answered at once, it said "connecting" of every one, with no size and no signal, and
        // what the look had found came with the asking after it, seconds later.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        MadeUpKvm kvm;
        kvm.width = 2560;
        kvm.height = 1440;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        // Later, as everything is answered: never from inside the asking.
        QList<QHash<QString, core::Status>> told;
        const auto note = [&told](const base::Result<QHash<QString, core::Status>>& all) {
            told.append(all.ok() ? all.value() : QHash<QString, core::Status>{});
        };
        wall.askStatus(note);
        QVERIFY(told.isEmpty());
        QTRY_COMPARE(told.size(), 1);
        const core::Status status = told.constFirst().value(id);
        QCOMPARE(status.state, u"online"_s);
        QCOMPARE(status.signal, std::optional<bool>(true));
        QCOMPARE(status.width, 2560);
        QCOMPARE(status.height, 1440);
        QCOMPARE(kvm.asked("/api/streamer"), 1);
        // While that is fresh, an asking begins no look and waits for none: but is answered later
        // all the same.
        wall.askStatus(note);
        QVERIFY2(told.size() == 1, "answered from inside the asking");
        QTRY_COMPARE(told.size(), 2);
        QCOMPARE(told.constLast().value(id).width, 2560);
        QCOMPARE(kvm.asked("/api/streamer"), 1);
        // And a wall of nobody's is answered too.
        core::Settings none(folder.filePath(u"none.json"_s));
        LocalWall empty(none, secrets, quick());
        empty.askStatus(note);
        QTRY_COMPARE(told.size(), 3);
        QVERIFY(told.constLast().isEmpty());
    }

    void aKvmWhoseVideoRestsIsKnownOnItsCardSoonAfterItsPicturesCome()
    {
        // As seen on a real KVM of one maker: it says nothing of its video while that rests, so
        // the first look finds no size, and whether the computer sends a picture is not known.
        // Its pictures came, and its card had no size ten seconds later. Here with the wall's
        // pace and the driver's own times, each a quarter; but an asking waits for a look as long as the driver's own
        // does: a look of 450 ms, as on a loaded PC, was not over by an answer after a quarter of that: no size told.
        const int wallsPaceMs = 4000 / 4;
        const core::KvmdDevice::Pace usual;
        core::KvmdDevice::Pace pace = quick();
        pace.freshMs = usual.freshMs / 4;
        pace.lookPatienceMs = usual.lookPatienceMs;
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, pace);
        MadeUpKvm kvm;
        kvm.restsUntilWatched = true;
        kvm.saysNothingOfAVideoThatRests = true;
        kvm.width = 2560;
        kvm.height = 1440;
        kvm.picture = core::testing::jpeg(480, 270); // (as small as a card is sent one)
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        const auto pictureOf = [&wall, &id] {
            return answerTo<core::Snapshot>([&](auto done) { wall.askSnapshot(id, 400, 1, {}, std::move(done)); });
        };
        // The first look: it is there, and nothing is known of its video. (Waited for: its first look signs in, which
        // took longer than an asking waits on the loaded slow cores; this round's whole runs found it "connecting".)
        core::Status status = settled(wall, id);
        QCOMPARE(status.state, u"online"_s);
        QVERIFY(!status.signal.has_value());
        QCOMPARE(status.width, 0);
        // Its card asks for a picture: the video is woken, and the picture comes. (Asked again as the card asks where
        // the line's first try was not let in: askedAgainUntil. The driver is the wall's: no more is asked of it than a
        // card asks, and whether it keeps its line is not seen from here, so the wait is not heldAwake's; the driver's
        // own first waking is test_core_kvmd_device's.)
        QCOMPARE(pictureOf().error().code, std::string("no_stream"));
        const Waited woken = askedAgainUntil(
            [&kvm] { return kvm.stand->live.isConnected(); }, [] { return false; },
            [&wall, &id](const std::function<void(Woke)>& answered) {
                wall.askSnapshot(id, 400, 1, {}, [answered](const base::Result<core::Snapshot>& answer) {
                    answered(saysItWakes(answer) ? Woke::maybe : Woke::nothing);
                });
            });
        QVERIFY2(woken, qPrintable(woken.why()));
        QTest::qWait(pace.holdMs / 2 + 50);
        QVERIFY(pictureOf().ok());
        // That the computer sends one is known from there on, to whoever asks.
        QCOMPARE(statusOf(wall).value(id).signal, std::optional<bool>(true));
        // And its size by the wall's next asking: the picture was one the KVM made smaller,
        // which says nothing of that, and the KVM's state says it now that its video is awake.
        QTest::qWait(wallsPaceMs);
        status = statusOf(wall).value(id);
        QCOMPARE(status.signal, std::optional<bool>(true));
        QCOMPARE(status.width, 2560);
        QCOMPARE(status.height, 1440);
    }

    void anAskingWaitsOnlyAMomentForAKvmThatIsSlow()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::KvmdDevice::Pace pace = quick();
        pace.lookPatienceMs = 400;
        LocalWall wall(settings, secrets, pace);
        const MadeUpKvm there;
        MadeUpKvm slow;
        // (Slow by far more than the asking waits, on loaded cores too.)
        Answered late = good({{u"token"_s, u"pass9"_s}});
        late.afterMs = 3000;
        slow.passes.insert("pass9"_ba);
        slow.first["/api/auth/login"_ba].append(late);
        const QString up = wall.add(at(there, u"There"_s), u"secret"_s).value();
        // The one that answers, looked at and known first: what is looked at here is the moment the asking waits for
        // the slow one, and a first look at the other one took longer than that moment on the loaded slow cores (the
        // fix round's item). Known, it is told as it is known while it is looked at again.
        QCOMPARE(settled(wall, up).state, u"online"_s);
        const QString behind = wall.add(at(slow, u"Slow"_s), u"secret"_s).value();
        QElapsedTimer watch;
        watch.start();
        const QHash<QString, core::Status> all = statusOf(wall);
        // The one that answered is told as it is, and the slow one as it was last known: nobody
        // waits longer than that for it, and the whole wall's answer does not hang on it.
        QVERIFY2(watch.elapsed() >= pace.lookPatienceMs - 50, qPrintable(QString::number(watch.elapsed())));
        QVERIFY2(watch.elapsed() < late.afterMs - 200, qPrintable(QString::number(watch.elapsed())));
        QCOMPARE(all.value(up).state, u"online"_s);
        QCOMPARE(all.value(behind).state, u"connecting"_s);
        // Its look goes on by itself, and what it finds is told to whoever asks next.
        QCOMPARE(settled(wall, behind).state, u"online"_s);
        QCOMPARE(slow.signIns, 0);
        QCOMPARE(slow.asked("/api/auth/login"), 1);
    }

    void anAskingIsAnsweredAlsoWhereAKvmIsTakenOffWhileItWaits()
    {
        // The driver whose look it waited for is let go: the asking is answered all the same, in
        // the time it would have waited, with the wall as it is by then.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::KvmdDevice::Pace pace = quick();
        pace.lookPatienceMs = 400;
        LocalWall wall(settings, secrets, pace);
        const MadeUpKvm there;
        MadeUpKvm slow;
        Answered late = good({{u"token"_s, u"pass9"_s}});
        late.afterMs = 1200;
        slow.first["/api/auth/login"_ba].append(late);
        const QString up = wall.add(at(there, u"There"_s), u"secret"_s).value();
        // The one that answers, looked at and known first, as in anAskingWaitsOnlyAMomentForAKvmThatIsSlow: what is
        // looked at is the asking whose driver goes, and a first look at this one took longer than the asking's moment
        // on the loaded slow cores (this round's whole runs: "connecting").
        QCOMPARE(settled(wall, up).state, u"online"_s);
        const QString behind = wall.add(at(slow, u"Slow"_s), u"secret"_s).value();
        QList<QHash<QString, core::Status>> told;
        wall.askStatus([&told](const base::Result<QHash<QString, core::Status>>& all) {
            told.append(all.ok() ? all.value() : QHash<QString, core::Status>{});
        });
        QTRY_COMPARE(slow.asked("/api/auth/login"), 1);
        QVERIFY(wall.remove(behind).ok());
        QVERIFY(told.isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(told.size(), 1, pace.lookPatienceMs + 600);
        QCOMPARE(told.constFirst().keys(), QStringList{up});
        QCOMPARE(told.constFirst().value(up).state, u"online"_s);
        QTest::qWait(300);
        QCOMPARE(told.size(), 1);
    }

    void aKvmsHostIsNamedInTheSignsOfItsAddressAndNotInLettersItCouldPassFor()
    {
        // A name in its xn-- form is a name of plain signs. Decoded, as Qt decodes it under the
        // endings it knows, it is letters of another script that read as a well-known name: a
        // tile, and the name a KVM is given where none was typed, show the signs.
        OwnKvm kvm;
        kvm.address = u"https://xn--80ak6aa92e.com:8443"_s;
        QCOMPARE(LocalWall::hostOf(kvm), u"xn--80ak6aa92e.com:8443"_s);
        kvm.address = u"https://192.168.1.20"_s;
        QCOMPARE(LocalWall::hostOf(kvm), u"192.168.1.20"_s);
        kvm.address = u"http://kvm.example.net:8080"_s;
        QCOMPARE(LocalWall::hostOf(kvm), u"kvm.example.net:8080"_s);
    }

    void everyAskingAtTheWallsOwnPaceBeginsALook_data()
    {
        QTest::addColumn<int>("slowAsking");
        QTest::addColumn<int>("eachLookMs");
        QTest::addColumn<int>("lateAsking");
        // Every look over within its asking's patience; and the second asking's look longer than that (its KVM's state
        // answered after 500 ms, the patience here 375): as one was, once, 6 minutes into a whole run on a quiet PC.
        QTest::newRow("every look in time") << -1 << 0 << -1;
        QTest::newRow("one look longer than its patience") << 1 << 0 << -1;
        // Looks over just within the patience, and an asking begun late: each leaves the asking after it less than the
        // time by which a KVM is old, as a loaded PC did (the whole run of 2026-12-22, under AddressSanitizer).
        QTest::newRow("every look about as long as its patience") << -1 << 310 << -1;
        QTest::newRow("one asking begun late") << -1 << 200 << 2;
    }

    void everyAskingAtTheWallsOwnPaceBeginsALook()
    {
        // A wall asks how its machines are every four seconds (WallFeed, where nobody names
        // another pace). What is known of a KVM has to count as old by then: when it counted as
        // fresh for those same four seconds, every second asking found it fresh and began no
        // look, and a KVM was looked at every eight. The driver's own times, as they are where
        // nobody chose others, and the wall's pace: each a quarter here.
        //
        // What is known counts from the look's answer, and the rule leaves room for a look that takes as long as an
        // asking waits for one (freshMs + lookPatienceMs = the wall's pace), and for no more: an asking begins a look
        // where the look before it was over at least the pace less that patience ago. So each KVM says another width
        // for each look, by which every answer shows whether its look was over by then, and an asking is counted on
        // where that much time has gone by since such an answer, measured. (Counted on for all four, a look longer
        // than the 375 ms of this quarter scale made the test say 4 looks against 5, in a whole run of 2026-11-16;
        // counted on after every answered look, whatever the time, 3 against 4 in the one of 2026-12-22.)
        QFETCH(int, slowAsking);
        QFETCH(int, eachLookMs);
        QFETCH(int, lateAsking);
        const int wallsPaceMs = 4000;
        const core::KvmdDevice::Pace usual;
        core::KvmdDevice::Pace pace = quick();
        pace.freshMs = usual.freshMs / 4;
        pace.lookPatienceMs = usual.lookPatienceMs / 4;
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, pace);
        MadeUpKvm kvm;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        // Known first, and old by the first asking: its first look signs in, which took longer than an asking waits for
        // a look on the loaded slow cores (the fix round's item); what is counted is the looks the askings begin. And
        // no look left under way from that, which the first asking would wait for instead of beginning its own.
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QVERIFY(allOnlineAndNoLookLeft(wall, {id}, pace.lookPatienceMs));
        QTest::qWait(pace.freshMs + 50);
        const int before = kvm.asked("/api/streamer");
        QElapsedTimer watch;
        watch.start();
        const int askings = 4;
        // By the wall's own pace, not by what the driver says is fresh: a driver that calls it fresh for longer is what
        // this test is for. (And a millisecond, for two clocks read in whole ones.)
        const int oldAfterMs = (wallsPaceMs - usual.lookPatienceMs) / 4 + 1;
        int countedOn = 0;
        // When the look of the asking before was over at the latest; -1 where it was not by its answer.
        qint64 overBy = -1;
        for (int asking = 0; asking < askings; ++asking) {
            const qint64 due = qint64{asking} * wallsPaceMs / 4 + (asking == lateAsking ? 250 : 0);
            QTest::qWait(static_cast<int>(std::max<qint64>(0, due - watch.elapsed())));
            // (The first: old by then.)
            countedOn += asking == 0 || (overBy >= 0 && watch.elapsed() - overBy > oldAfterMs) ? 1 : 0;
            kvm.width = 1000 + asking;
            kvm.stateAfterMs = asking == slowAsking ? 500 : eachLookMs;
            const core::Status told = statusOf(wall).value(id);
            QCOMPARE(told.state, u"online"_s);
            overBy = told.width == 1000 + asking ? watch.elapsed() : -1;
        }
        kvm.stateAfterMs = 0;
        QTRY_VERIFY2(
            kvm.asked("/api/streamer") >= before + countedOn,
            qPrintable(
                u"%1 looks for %2 askings counted on"_s.arg(kvm.asked("/api/streamer") - before).arg(countedOn)));
        QTest::qWait(pace.lookPatienceMs);
        QVERIFY2(kvm.asked("/api/streamer") <= before + askings,
                 qPrintable(u"%1 looks for %2 askings"_s.arg(kvm.asked("/api/streamer") - before).arg(askings)));
        // (The slow look's asking was answered by its patience, before the KVM said its state: not counted on after
        // it.)
        if (slowAsking >= 0) {
            QVERIFY(countedOn < askings);
        }
        qInfo() << countedOn << "of" << askings << "askings counted on to begin a look";
        // (With room for a look that takes as long as an asking waits for one.)
        QVERIFY(usual.freshMs + usual.lookPatienceMs <= wallsPaceMs);
    }

    void aWallOfSixtyFourBeginsItsLooksAFewInATurnOfTheLoopAndWaitsForAllOfThem()
    {
        // PERF-1 (SPEC.md section 9, the interface thread's answer): an asking begins a look at every KVM whose state
        // is no longer fresh. On a wall of 64 JetKVMs all 64 began in one turn of the loop, 0.7 ms each, and the
        // window answered 49 to 62 ms late every four seconds. They begin a few in a turn (Own::looksInATurn, four),
        // the next few a frame later (Own::looksEveryMs, 16 ms), in the wall's order, so that their answers come as
        // spread; and the asking waits for every one of them, as it did.
        constexpr int many = 64;
        constexpr int few = 4;
        constexpr int apartMs = 16;
        QCOMPARE(LocalWall::Own{}.looksInATurn, few);
        QCOMPARE(LocalWall::Own{}.looksEveryMs, apartMs);
        // When each look begins. (Which turn of the loop it began in is not told by a call posted at the first of a
        // few: the next few's timer may be taken before it, where the thread was busy for longer than a frame.)
        QStringList looked;
        QElapsedTimer clock;
        QList<qint64> begunAt;
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        // (Patient for longer than sixteen turns take on loaded cores: once, with others' builds on them, the answer
        // came at the usual patience of 1.5 s with 48 looks begun.)
        core::KvmdDevice::Pace pace = quick();
        pace.lookPatienceMs = 8000;
        LocalWall wall(settings, secrets, pace);
        std::vector<std::unique_ptr<MadeUpKvm>> kvms;
        QStringList ids;
        for (int number = 0; number < many; ++number) {
            kvms.push_back(std::make_unique<MadeUpKvm>());
            ids.append(wall.add(at(*kvms.back(), u"KVM %1"_s.arg(number)), u"secret"_s).value());
        }
        // Each known first (its first look signs in), and old by the asking.
        QVERIFY(allOnline(wall, ids));
        QTest::qWait(quick().freshMs + 100);
        QList<int> before;
        for (const auto& kvm : kvms) {
            before.append(kvm->asked("/api/streamer"));
        }
        connect(&wall, &LocalWall::looking, &wall, [&](const QString& machine) {
            begunAt.append(clock.elapsed());
            looked.append(machine);
        });
        clock.start();
        const QHash<QString, core::Status> all = statusOf(wall);
        // Every one looked at once, in the wall's order, and never more than a few within 10 ms (all 64 at once, they
        // began within a few milliseconds in all).
        QCOMPARE(looked, ids);
        int most = 0;
        for (qsizetype at = 0; at < begunAt.size(); ++at) {
            const auto within = std::ranges::count_if(
                begunAt, [from = begunAt.at(at)](qint64 when) { return when >= from && when < from + 10; });
            most = std::max(most, static_cast<int>(within));
        }
        QVERIFY2(most <= few, qPrintable(u"%1 looks began within 10 ms"_s.arg(most)));
        // Each few a frame after the few before them (the clock counts whole milliseconds; a timer of Windows' alone
        // came 3 to 6 ms early at times, which the wall's own clock makes up for; begun one after the other at once
        // they are 0 to 2 ms apart).
        for (qsizetype at = few; at < begunAt.size(); at += few) {
            QVERIFY2(begunAt.at(at) - begunAt.at(at - few) >= apartMs - 1,
                     qPrintable(u"the looks %1 and %2 began %3 ms apart"_s.arg(at - few).arg(at).arg(
                         begunAt.at(at) - begunAt.at(at - few))));
        }
        // And the answer waited for all of them: each KVM was asked by its look before it came, and is told as that
        // look found it.
        for (std::size_t number = 0; number < kvms.size(); ++number) {
            QCOMPARE(kvms[number]->asked("/api/streamer"), before.at(static_cast<qsizetype>(number)) + 1);
            QCOMPARE(all.value(ids.at(static_cast<qsizetype>(number))).state, u"online"_s);
        }
    }

    void aWallOfSixtyFourAtTheProgramsPatienceIsAnsweredWithinItAndLooksAtEveryOneOnce_data()
    {
        QTest::addColumn<int>("lateMs");
        // The interface thread as quiet as this test's is; and one late by 60 ms at every look it begins (125 ms a turn
        // of four was seen in the 8 s test above on loaded cores, its thread serving the 64 KVMs as well): 64 looks
        // then take 3.8 s of the thread's own time, more than twice the asking's patience, however fast the PC.
        QTest::newRow("as quiet as it is") << 0;
        QTest::newRow("60 ms late at each look") << 60;
    }

    void aWallOfSixtyFourAtTheProgramsPatienceIsAnsweredWithinItAndLooksAtEveryOneOnce()
    {
        // The review of abb20deb, L3: the program's own patience, 1.5 s, with 64 KVMs that are no longer fresh. The
        // asking's patience is counted from the asking ("for a moment and no longer"), and how many looks the line has
        // begun by then is the interface thread's speed: a loaded PC answered at 1.5 s with 48 of the 64 begun. So what
        // is held here is what the program says whatever the load: each KVM is told either as its look found it or as
        // it was last known, and nothing else; every one of the 64 looks is begun all the same, once, in the wall's
        // order, four in a turn and each four a frame after the four before, also after the asking was answered; and
        // where the thread is too late for all of them, the asking is answered before its last looks begin. (Each KVM
        // says another width for this look, by which the answer shows what it was told of each. Counted from its last
        // look's beginning instead, the asking would wait for looks whose answers the next asking at the wall's pace
        // finds still fresh: everyAskingAtTheWallsOwnPaceBeginsALook.)
        QFETCH(int, lateMs);
        constexpr int many = 64;
        constexpr int few = 4;
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        const core::KvmdDevice::Pace pace = quick();
        QCOMPARE(pace.lookPatienceMs, core::KvmdDevice::Pace{}.lookPatienceMs);
        QCOMPARE(LocalWall::Own{}.looksInATurn, few);
        LocalWall wall(settings, secrets, pace);
        std::vector<std::unique_ptr<MadeUpKvm>> kvms;
        QStringList ids;
        for (int number = 0; number < many; ++number) {
            kvms.push_back(std::make_unique<MadeUpKvm>());
            ids.append(wall.add(at(*kvms.back(), u"KVM %1"_s.arg(number)), u"secret"_s).value());
        }
        QVERIFY(allOnlineAndEveryLookOver(wall, ids, pace));
        QTest::qWait(pace.freshMs + 100);
        QList<int> before;
        for (std::size_t number = 0; number < kvms.size(); ++number) {
            before.append(kvms[number]->asked("/api/streamer"));
            kvms[number]->width = 1000 + static_cast<int>(number);
        }
        QStringList looked;
        QElapsedTimer clock;
        QList<qint64> begunAt;
        connect(&wall, &LocalWall::looking, &wall, [&](const QString& machine) {
            begunAt.append(clock.elapsed());
            looked.append(machine);
            // (The thread's own work at each look begun, which no load makes shorter.)
            const qint64 until = clock.elapsed() + lateMs;
            while (clock.elapsed() < until) {
            }
        });
        clock.start();
        const QHash<QString, core::Status> all = statusOf(wall);
        const qsizetype begunByTheAnswer = looked.size();
        int asFound = 0;
        for (std::size_t number = 0; number < kvms.size(); ++number) {
            const core::Status told = all.value(ids.at(static_cast<qsizetype>(number)));
            QVERIFY2(
                told.state == u"online"_s,
                qPrintable(u"KVM %1 told '%2', its look begun %3"_s.arg(number)
                               .arg(tileOf(told))
                               .arg(looked.contains(ids.at(static_cast<qsizetype>(number))) ? u"by the answer"_s
                                                                                            : u"after the answer"_s)));
            QVERIFY2(told.width == 1000 + static_cast<int>(number) || told.width == 1920,
                     qPrintable(u"KVM %1 told %2 wide"_s.arg(number).arg(told.width)));
            asFound += told.width == 1000 + static_cast<int>(number) ? 1 : 0;
        }
        if (static_cast<qint64>(many) * lateMs > qint64{2} * pace.lookPatienceMs) {
            QVERIFY2(begunByTheAnswer < many, qPrintable(u"%1 looks begun by the answer"_s.arg(begunByTheAnswer)));
        }
        // Every one of them looked at, once, in the wall's order, a few at a time.
        for (std::size_t number = 0; number < kvms.size(); ++number) {
            QTRY_COMPARE_WITH_TIMEOUT(kvms[number]->asked("/api/streamer"),
                                      before.at(static_cast<qsizetype>(number)) + 1, 20000);
        }
        QTest::qWait(pace.lookPatienceMs);
        for (std::size_t number = 0; number < kvms.size(); ++number) {
            QCOMPARE(kvms[number]->asked("/api/streamer"), before.at(static_cast<qsizetype>(number)) + 1);
        }
        QCOMPARE(looked, ids);
        // A few in a turn, and each few a frame after the few before them began (all 64 are in the line at once, so
        // each turn takes four: the 0th to 3rd, the 4th to 7th, and so on). By this case's clock, as the wall says
        // each look begins (`looking`, said before the look itself, so that the first of a turn is timed at the turn's
        // beginning, which the wall's own clock holds a frame after the one before: timed after each look's first
        // steps, a slow first look of one turn against a quick one of the next made the frame look shorter by the
        // difference); both clocks count whole milliseconds. Held as "never more than four within 10 ms" before, which
        // the program does not say: its timer for the next turn runs from the end of a turn and may come early (3 to
        // 6 ms), and the turn begins once a frame has passed since the turn before began; where a turn's four took
        // over 6 ms on the loaded build box in Debug, five began within 10 ms (1 run in 20). Begun all at once, or
        // eight in a turn, they are 0 to 2 ms apart, which this tells as before.
        constexpr int apartMs = 16;
        QCOMPARE(LocalWall::Own{}.looksEveryMs, apartMs);
        for (qsizetype at = few; at < begunAt.size(); at += few) {
            QVERIFY2(begunAt.at(at) - begunAt.at(at - few) >= apartMs - 1,
                     qPrintable(u"the looks %1 and %2 began %3 ms apart"_s.arg(at - few).arg(at).arg(
                         begunAt.at(at) - begunAt.at(at - few))));
        }
        qInfo() << begunByTheAnswer << "of" << many << "looks begun by the answer," << asFound
                << "KVMs told as their look found them";
    }

    void twoAskingsAtOnceLookAtEachKvmOnceAndAFewAtATime()
    {
        // The looks the askings begin wait in one line for the whole wall: an asking that comes while the looks of
        // the one before are still being begun puts nothing in the line twice and begins no line of its own, so that
        // still no more than a few begin within a frame; and both askings are answered, each once its looks are over,
        // and not only when its patience is. (Two lines side by side began eight within 10 ms.)
        constexpr int many = 24;
        constexpr int few = 4;
        QStringList looked;
        QElapsedTimer clock;
        QList<qint64> begunAt;
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::KvmdDevice::Pace pace = quick();
        pace.lookPatienceMs = 6000;
        LocalWall wall(settings, secrets, pace);
        std::vector<std::unique_ptr<MadeUpKvm>> kvms;
        QStringList ids;
        for (int number = 0; number < many; ++number) {
            kvms.push_back(std::make_unique<MadeUpKvm>());
            ids.append(wall.add(at(*kvms.back(), u"KVM %1"_s.arg(number)), u"secret"_s).value());
        }
        QVERIFY(allOnline(wall, ids));
        QTest::qWait(pace.freshMs + 100);
        connect(&wall, &LocalWall::looking, &wall, [&](const QString& machine) {
            begunAt.append(clock.elapsed());
            looked.append(machine);
        });
        QList<QHash<QString, core::Status>> told;
        const auto note = [&told](const base::Result<QHash<QString, core::Status>>& answer) {
            told.append(answer.ok() ? answer.value() : QHash<QString, core::Status>{});
        };
        clock.start();
        wall.askStatus(note);
        QTest::qWait(LocalWall::Own{}.looksEveryMs * 2);
        wall.askStatus(note);
        // (Six frames of four, and their answers: a second at the most here, on loaded cores; the patience is six.)
        QTRY_COMPARE_WITH_TIMEOUT(told.size(), 2, pace.lookPatienceMs / 2);
        QCOMPARE(looked, ids);
        for (qsizetype at = 0; at < begunAt.size(); ++at) {
            const auto within = std::ranges::count_if(
                begunAt, [from = begunAt.at(at)](qint64 when) { return when >= from && when < from + 10; });
            QVERIFY2(within <= few, qPrintable(u"%1 looks began within 10 ms"_s.arg(within)));
        }
        for (const QHash<QString, core::Status>& one : std::as_const(told)) {
            QCOMPARE(one.size(), qsizetype{many});
            QVERIFY(std::ranges::all_of(one, [](const core::Status& status) { return status.state == u"online"_s; }));
        }
    }

    void aKvmWhoseDriverIsReplacedWhileItsLookIsUnderWayIsLookedAtAnewByTheNextAsking()
    {
        // (The review of fdbfe378, L1.) A KVM's password is changed while the look the line began at it is under way:
        // its driver goes with that look, and the KVM is not in the line any more. Whoever waited for that look is told
        // a turn of the loop later; and the next asking looks at its new driver at once, and is answered by that look,
        // and not only when the old one's patience is over (the card said "Connecting" some 3 s longer).
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::KvmdDevice::Pace pace = quick();
        pace.lookPatienceMs = 4000;
        LocalWall wall(settings, secrets, pace);
        MadeUpKvm kvm;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QTest::qWait(pace.freshMs + 100);
        // Its next look's first question is answered late: the look is under way for seconds.
        Answered late = good();
        late.afterMs = 3000;
        kvm.first["/api/streamer"].append(late);
        QStringList looked;
        connect(&wall, &LocalWall::looking, &wall, [&looked](const QString& machine) { looked.append(machine); });
        QList<QHash<QString, core::Status>> told;
        const auto note = [&told](const base::Result<QHash<QString, core::Status>>& answer) {
            told.append(answer.ok() ? answer.value() : QHash<QString, core::Status>{});
        };
        wall.askStatus(note);
        QCOMPARE(looked, QStringList{id});
        QTest::qWait(100);
        // Another password: another driver.
        kvm.password = u"another one"_s;
        QVERIFY(wall.change(id, at(kvm, u"Build server"_s), u"another one"_s).ok());
        QElapsedTimer watch;
        watch.start();
        wall.askStatus(note);
        QCOMPARE(looked, (QStringList{id, id}));
        QTRY_COMPARE_WITH_TIMEOUT(told.size(), 2, 10000);
        QVERIFY2(watch.elapsed() < 2500, qPrintable(QString::number(watch.elapsed())));
        QCOMPARE(told.constLast().value(id).state, u"online"_s);
    }

    void aKvmTakenOffBeforeItsLooksTurnIsNotWaitedFor()
    {
        // Of the looks an asking begins a few in a turn of the loop (Own::looksInATurn), one whose KVM is taken off the
        // wall before its turn has come begins nowhere: and the asking is answered without it, as soon as the others'
        // looks are over, and not only when its patience is.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::KvmdDevice::Pace pace = quick();
        pace.lookPatienceMs = 3000;
        LocalWall::Own own;
        own.looksInATurn = 1;
        LocalWall wall(settings, secrets, pace, own);
        std::vector<std::unique_ptr<MadeUpKvm>> kvms;
        QStringList ids;
        for (int number = 0; number < 3; ++number) {
            kvms.push_back(std::make_unique<MadeUpKvm>());
            ids.append(wall.add(at(*kvms.back(), u"KVM %1"_s.arg(number)), u"secret"_s).value());
        }
        for (const QString& id : std::as_const(ids)) {
            QCOMPARE(settled(wall, id).state, u"online"_s);
        }
        QTest::qWait(pace.freshMs + 100);
        QStringList looked;
        connect(&wall, &LocalWall::looking, &wall, [&looked](const QString& machine) { looked.append(machine); });
        QList<QHash<QString, core::Status>> told;
        QElapsedTimer watch;
        watch.start();
        wall.askStatus([&told](const base::Result<QHash<QString, core::Status>>& answer) {
            told.append(answer.ok() ? answer.value() : QHash<QString, core::Status>{});
        });
        // The first began in the asking's own turn, the last waits for its own.
        QCOMPARE(looked, QStringList{ids.first()});
        QVERIFY(wall.remove(ids.last()).ok());
        QTRY_COMPARE_WITH_TIMEOUT(told.size(), 1, pace.lookPatienceMs + 1000);
        QVERIFY2(watch.elapsed() < pace.lookPatienceMs - 500, qPrintable(QString::number(watch.elapsed())));
        QCOMPARE(looked, ids.first(2));
        QCOMPARE(told.constFirst().keys().size(), 2);
        QVERIFY(!told.constFirst().contains(ids.last()));
        QCOMPARE(told.constFirst().value(ids.at(1)).state, u"online"_s);
    }

    // --- a KVM of the wall, live (what a live does is tried in test_kvmd_live.cpp) ---

    void aKvmOfTheWallIsHadLive()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        // (The made-up KVM as it is has no stream: its pictures are asked for one after the other.)
        const MadeUpKvm kvm;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        // Nothing is asked of a KVM for being on the wall.
        QTest::qWait(150);
        QVERIFY(kvm.stand->asked.isEmpty());

        core::WallSource& source = wall;
        std::unique_ptr<core::Live> live;
        QList<base::Error> refused;
        source.openLive(id, {}, {1920, 30}, [&](base::Result<std::unique_ptr<core::Live>> made) {
            if (made) {
                live = std::move(made).value();
            } else {
                refused.append(made.error());
            }
        });
        // Handed over a turn later, as everything is answered.
        QVERIFY(live == nullptr);
        QTRY_VERIFY(live != nullptr);
        QVERIFY(refused.isEmpty());
        QVERIFY(live->isOpen());
        QList<QByteArray> pictures;
        QList<QSize> sizes;
        int ended = 0;
        connect(live.get(), &core::Live::pictureCame, live.get(),
                [&](const core::Live::Picture& picture) { pictures.append(picture.data); });
        connect(live.get(), &core::Live::videoChanged, live.get(),
                [&](const core::Live::Video& video) { sizes.append(QSize(video.width, video.height)); });
        connect(live.get(), &core::Live::closed, live.get(), [&] { ++ended; });
        // Its picture, as the KVM gave it, with its size said first; signed in to as the wall's
        // driver signs in.
        QTRY_COMPARE(pictures.size(), 1);
        QCOMPARE(pictures[0], core::testing::jpeg(kvm.width, kvm.height));
        QCOMPARE(sizes, (QList<QSize>{QSize(1920, 1080)}));
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(kvm.asked("/streamer/stream"), 1);

        // A second who asks shares what is asked of the KVM: its stream is not asked for again.
        std::unique_ptr<core::Live> other;
        source.openLive(id, {}, {1280, 30}, [&](base::Result<std::unique_ptr<core::Live>> made) {
            if (made) {
                other = std::move(made).value();
            }
        });
        QTRY_VERIFY(other != nullptr);
        QList<QByteArray> others;
        connect(other.get(), &core::Live::pictureCame, other.get(),
                [&](const core::Live::Picture& picture) { others.append(picture.data); });
        QTRY_COMPARE(others.size(), 1);
        QCOMPARE(kvm.asked("/streamer/stream"), 1);
        QCOMPARE(kvm.signIns, 1);
        // Both let go: the KVM is asked for no more pictures, and nobody is told of an end.
        live->close();
        other.reset();
        QTest::qWait(400);
        const int asked = kvm.asked("/api/streamer/snapshot");
        QTest::qWait(600);
        QCOMPARE(kvm.asked("/api/streamer/snapshot"), asked);
        QCOMPARE(ended, 0);
    }

    void whatIsNotOnTheWallIsNotHadLive()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const MadeUpKvm kvm;
        const QString id = wall.add(at(kvm, u"Build server"_s), u"secret"_s).value();
        QList<base::Error> refused;
        int handedOver = 0;
        const auto noted = [&](const base::Result<std::unique_ptr<core::Live>>& made) {
            if (made) {
                ++handedOver;
            } else {
                refused.append(made.error());
            }
        };
        wall.openLive(u"nobody"_s, {}, {1920, 30}, noted);
        QVERIFY(refused.isEmpty());
        QTRY_COMPARE(refused.size(), 1);
        QCOMPARE(refused[0].code, std::string("not_found"));
        QCOMPARE(refused[0].message, std::string("Unknown device"));
        // Nor a KVM that was taken off between the asking and the answer.
        wall.openLive(id, {}, {1920, 30}, noted);
        QVERIFY(wall.remove(id).ok());
        QTRY_COMPARE(refused.size(), 2);
        QCOMPARE(refused[1].code, std::string("not_found"));
        QCOMPARE(handedOver, 0);
        QTest::qWait(200);
        QVERIFY(kvm.stand->asked.isEmpty());
    }

    // --- what the wall asks before it signs in, and what it records by itself ---------------------

    void atItsFirstStartAWallThatWorkedIsAskedAndSignedInToAlsoWhereAKvmIsSlowToLetALineIn()
    {
        // A wall as an earlier program left it: a settings file that says of no KVM that it was
        // asked what it is, and each KVM's password with Windows. Three KVMs: one that is quick,
        // one that lets a line in late (behind a VPN or a relay, or busy), and one that is
        // switched off. With the times the program has: nobody chose any.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const MadeUpKvm quickOne(tls("first"));
        const MadeUpKvm slow(tls("second"));
        // (Both keep a line for the next question, as a real KVM does. The slow one lets each new
        // line in late.)
        quickOne.stand->keepsLines = true;
        slow.stand->keepsLines = true;
        // (Late by all of the program's time to be let in, 4.5 s, but for the 2.5 s its TLS handshake and questions
        // take on a loaded PC: three seconds late left 1.5 s, and this round's whole runs found it "offline" once.)
        QVERIFY(slow.stand->letInOnlyAfter(core::kvm::letInWithinMs - 2500));
        // What is switched off answers nothing. On this PC's own address that is something that
        // takes the call and never says a word: to whoever asks, nothing until its time is over.
        QTcpServer off;
        QVERIFY(off.listen(QHostAddress::LocalHost, 0));
        const QString offAddress = u"https://127.0.0.1:%1"_s.arg(off.serverPort());
        const QString quickId = u"0a000001"_s;
        const QString slowId = u"0a000002"_s;
        const QString offId = u"0a000003"_s;
        const auto entry = [](const QString& id, const QString& name, const QString& address,
                              const QByteArray& sha256) {
            return QJsonObject{{u"kind"_s, u"kvmd"_s},
                               {u"id"_s, id},
                               {u"name"_s, name},
                               {u"address"_s, address},
                               {u"user"_s, u"admin"_s},
                               {u"group"_s, u""_s},
                               {u"known_by_certificate"_s, true},
                               {u"certificate"_s, QString::fromLatin1(sha256.toHex())}};
        };
        const QByteArray asItWasWritten =
            QJsonDocument(
                QJsonObject{
                    {u"own_wall"_s, true},
                    {u"kvms"_s, QJsonArray{entry(quickId, u"Quick"_s, quickOne.stand->address(), sha256Of("first")),
                                           entry(slowId, u"Slow"_s, slow.stand->address(), sha256Of("second")),
                                           entry(offId, u"Off"_s, offAddress, sha256Of("comet"))}}})
                .toJson();
        QVERIFY(!asItWasWritten.contains("asked"));
        QFile written(file);
        QVERIFY(written.open(QIODevice::WriteOnly));
        written.write(asItWasWritten);
        written.close();
        MemorySecrets secrets;
        secrets.all.insert(LocalWall::secretOf(quickId),
                           savedFor("secret", quickOne.stand->address(), sha256Of("first")));
        secrets.all.insert(LocalWall::secretOf(slowId), savedFor("secret", slow.stand->address(), sha256Of("second")));
        secrets.all.insert(LocalWall::secretOf(offId), savedFor("secret", offAddress, sha256Of("comet")));

        core::Settings settings(file);
        QCOMPARE(settings.remembered().kvms.size(), 3);
        LocalWall wall(settings, secrets);
        QVERIFY(!wall.wasAskedWhatItIs(quickId) && !wall.wasAskedWhatItIs(slowId) && !wall.wasAskedWhatItIs(offId));

        // The wall is asked how its KVMs are as a window asks it: at once, and every four seconds.
        // What a tile says is what the last answer said of its KVM: its state, and under it the
        // code and the sentence that came with it, where one did.
        const auto tile = [](const core::Status& status) {
            QString says = status.state;
            if (!status.errorCode.isEmpty() || !status.errorMessage.isEmpty()) {
                says += u" ["_s + status.errorCode + u"] "_s + status.errorMessage;
            }
            return says;
        };
        const QString nothingAnswers =
            u"offline [unreachable] Nothing answers at this address. No password is sent there before a KVM has "
            "answered."_s;
        QElapsedTimer watch;
        watch.start();
        // And it is asked once more at each word of the wall's own, that a KVM has come to
        // something, as a window asks at that word: when the word was said, when it was
        // answered, and what the quick one's tile says in that answer.
        struct Word {
            qint64 said = 0;
            qint64 answered = 0;
            QString quick;
        };
        QList<Word> atTheWallsWord;
        connect(&wall, &LocalWall::cameToSomething, this, [&] {
            wall.askStatus([&, said = watch.elapsed()](const base::Result<QHash<QString, core::Status>>& all) {
                atTheWallsWord.append({said, watch.elapsed(), tile(all.value().value(quickId))});
            });
        });
        QStringList slowSaid;
        QStringList offSaid;
        QList<qint64> askedAt;
        for (int asking = 0; asking < 6 && slowSaid.value(slowSaid.size() - 1) != u"online"_s; ++asking) {
            QTest::qWait(static_cast<int>(std::max<qint64>(0, qint64{asking} * 4000 - watch.elapsed())));
            askedAt.append(watch.elapsed());
            const QHash<QString, core::Status> all = statusOf(wall);
            const QString quickSays = tile(all.value(quickId));
            slowSaid.append(tile(all.value(slowId)));
            offSaid.append(tile(all.value(offId)));
            qInfo().noquote() << u"asked at %1 s, answered at %2 s: quick: %3 | slow: %4 | off: %5"_s.arg(
                QString::number(static_cast<double>(askedAt.constLast()) / 1000, 'f', 1),
                QString::number(static_cast<double>(watch.elapsed()) / 1000, 'f', 1), quickSays, slowSaid.constLast(),
                offSaid.constLast());
            // The quick one is there in the first answer, and stays. (Where the PC itself is
            // slow, under a sanitizer, the first answer may come before its first look has
            // ended, or before it was asked through: then it is "connecting" there, and nothing
            // else, as the slow one. Nobody waits for the second asking to see it online for
            // that: the wall says by itself when it is, which is looked at below.)
            QVERIFY2(quickSays == u"online"_s || (asking == 0 && quickSays == u"connecting"_s), qPrintable(quickSays));
            // The slow one is "connecting" until it is there, and nothing else is ever said of
            // it: no code, no sentence, nothing that reads as something being wrong.
            QVERIFY2(slowSaid.constLast() == u"connecting"_s || slowSaid.constLast() == u"online"_s,
                     qPrintable(slowSaid.constLast()));
            // And the one that is off is "connecting" until the asking has given it the time a
            // driver gives a KVM to be let in, and "offline" from then on.
            QVERIFY2(offSaid.constLast() == u"connecting"_s || offSaid.constLast() == nothingAnswers,
                     qPrintable(offSaid.constLast()));
        }
        QCOMPARE(slowSaid.constLast(), u"online"_s);
        QCOMPARE(offSaid.constLast(), nothingAnswers);
        QCOMPARE(offSaid.constFirst(), u"connecting"_s);
        // The wall's first word was that the quick one had come to something, said before the
        // second asking (and so before the one that is off was given up on, at 4.5 s, which
        // is a word of its own): whoever asked at that word was told "online". Its tile turns
        // then, and not four seconds after the start, whatever the first answer said of it.
        // (The answer to the word may wait a moment for the slow one's first look, where its
        // asking had ended by then: no longer than any asking waits for a look,
        // anAskingWaitsOnlyAMomentForAKvmThatIsSlow, and a second for a busy PC. On a quiet PC
        // the word comes about a second after the start, under the address sanitizer two to
        // three: these KVMs speak TLS on this thread, one line after the other.)
        // (Before the second asking as it was made: on the loaded slow cores the word came 4.1 and 4.5 s after the
        // start, and the asking that the window makes four seconds after it came later too.)
        QVERIFY(!atTheWallsWord.isEmpty());
        const Word& first = atTheWallsWord.constFirst();
        QCOMPARE(first.quick, u"online"_s);
        QVERIFY(askedAt.size() >= 2);
        QVERIFY2(first.said < askedAt.at(1),
                 qPrintable(u"%1, the second asking at %2"_s.arg(first.said).arg(askedAt.at(1))));
        QVERIFY2(first.answered - first.said <= core::KvmdDevice::Pace{}.lookPatienceMs + 1000,
                 qPrintable(u"%1 to %2"_s.arg(first.said).arg(first.answered)));
        qInfo().noquote() << u"the wall's first word, at which the quick one was online: said at %1 ms, answered at %2 "
                             "ms"_s.arg(first.said)
                                 .arg(first.answered);

        // Each of the two that are there was asked what it is, with nothing that says who asks,
        // and only then signed in to, once.
        for (const MadeUpKvm* kvm : {&quickOne, &slow}) {
            QCOMPARE(kvm->signIns, 1);
            const QList<Asked> asked = kvm->stand->asked;
            // (The three questions, and the one its driver asks before the sign-in, kvmd's again: a password goes
            // only on a line shown to be up.)
            QVERIFY(asked.size() > 4);
            QSet<QByteArray> questions;
            for (qsizetype index = 0; index < 4; ++index) {
                QCOMPARE(asked.at(index).method, "GET"_ba);
                QVERIFY(asked.at(index).body.isEmpty());
                QVERIFY(!asked.at(index).headers.contains("cookie"));
                questions.insert(asked.at(index).path);
            }
            QCOMPARE(questions, (QSet<QByteArray>{kvmdsQuestion, jetKvmsQuestion, redfishsQuestion}));
            QCOMPARE(asked.at(3).path, QByteArray(kvmdsQuestion));
            QCOMPARE(asked.at(4).path, QByteArray(signInQuestion));
            QCOMPARE(asked.at(4).body, "user=admin&passwd=secret"_ba);
        }
        QVERIFY(wall.wasAskedWhatItIs(quickId));
        QVERIFY(wall.wasAskedWhatItIs(slowId));
        QVERIFY(!wall.wasAskedWhatItIs(offId));
        // That is kept, so that each is asked once: written down a short while later.
        QTRY_VERIFY_WITH_TIMEOUT(!settings.hasUnwritten(), 10000);
        const core::Settings again(file);
        QCOMPARE(again.remembered().kvms.size(), 3);
        QVERIFY(again.remembered().kvms.at(0).askedWhatItIs);
        QVERIFY(again.remembered().kvms.at(1).askedWhatItIs);
        QVERIFY(!again.remembered().kvms.at(2).askedWhatItIs);
    }

    void aYesToAnotherCertificateHasTheKvmAskedAgainBeforeItsPasswordGoes()
    {
        // A KVM of the wall that was added by hand, known by its certificate, and signed in to.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        auto kvm = std::make_unique<MadeUpKvm>(tls("first"));
        const quint16 port = kvm->stand->serverPort();
        const QString address = kvm->stand->address();
        const QString id = wall.add(knownAt(address, sha256Of("first")), u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QVERIFY(wall.wasAskedWhatItIs(id));

        // Its address comes to be another machine's: one that shows another certificate, and is
        // no KVM at all (a page that asks for a name and a password).
        kvm.reset();
        const StandIn page(
            [](const Asked&) { return Answered{200, "<html><h1>Sign in</h1></html>"_ba, "text/html"_ba}; },
            tls("second"), port);
        QVERIFY(page.isListening());
        QTRY_COMPARE_WITH_TIMEOUT(statusOf(wall).value(id).errorCode, u"cert_mismatch"_s, 15000);
        QVERIFY(page.asked.isEmpty());
        // Somebody looks at the certificate it shows now, and says yes to it. The look asked
        // which certificate, and never what kind of thing shows it.
        QVERIFY(wall.knowBy(id, sha256Of("second")).ok());
        // So it is asked that before the kept password goes to it: and it is no KVM.
        const core::Status status = settled(wall, id);
        QCOMPARE(page.count(signInQuestion), 0);
        QVERIFY(heardOnlyTheQuestions(page));
        QCOMPARE(status.state, u"error"_s);
        QCOMPARE(status.errorCode, u"not_a_kvm"_s);
        QCOMPARE(status.errorMessage,
                 u"Something answers at this address, but it is not a KVM that this program speaks "
                 "to. No password was sent to it."_s);
        QVERIFY(!wall.wasAskedWhatItIs(id));
        QVERIFY(!wall.kvms().constFirst().askedWhatItIs);
        // Its password is where it was, saved for the certificate that was said yes to.
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("secret", address, sha256Of("second")));
    }

    void aKvmThatShowsANewCertificateOfItsOwnIsAskedUnderItAndSignedInToAfterTheYes()
    {
        // The same, where what shows the other certificate IS the KVM (it was set up anew): the
        // yes costs one asking, and then it is signed in to as before.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        auto before = std::make_unique<MadeUpKvm>(tls("first"));
        const quint16 port = before->stand->serverPort();
        const QString id = wall.add(knownAt(before->stand->address(), sha256Of("first")), u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        before.reset();
        const MadeUpKvm anew(tls("second"), port);
        QVERIFY(anew.stand->isListening());
        QTRY_COMPARE_WITH_TIMEOUT(statusOf(wall).value(id).errorCode, u"cert_mismatch"_s, 15000);
        QVERIFY(wall.knowBy(id, sha256Of("second")).ok());
        QVERIFY(!wall.wasAskedWhatItIs(id));
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QVERIFY(wall.wasAskedWhatItIs(id));
        QCOMPARE(anew.signIns, 1);
        QCOMPARE(anew.stand->asked.value(4).path, QByteArray(signInQuestion)); // (after the question asked first)
        QCOMPARE(anew.stand->count(jetKvmsQuestion), 1);
        // And a yes to the very certificate it is known by changes nothing: it stays one that
        // was asked.
        QVERIFY(wall.knowBy(id, sha256Of("second")).ok());
        QVERIFY(wall.wasAskedWhatItIs(id));
    }

    void aKvmOverPlainHttpIsAskedOnceInEveryRunAndOneOverHttpsOnceForAll()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        const MadeUpKvm plain;
        const MadeUpKvm encrypted(tls("first"));
        QString plainId;
        QString encryptedId;
        // Room for a TLS handshake on the loaded slow cores, where 1.5 s found the one over HTTPS "offline" (the fix
        // round's item): what is looked at here is who is asked what, not how soon.
        core::KvmdDevice::Pace roomy = quick();
        roomy.connectWithinMs = 10'000;
        {
            // Added in the program: each was asked by its box, and the wall asks neither again
            // in this run.
            core::Settings settings(file);
            LocalWall wall(settings, secrets, roomy);
            plainId = wall.add(at(plain, u"Plain"_s), u"secret"_s).value();
            encryptedId = wall.add(knownAt(encrypted.stand->address(), sha256Of("first")), u"secret"_s).value();
            QVERIFY(wall.wasAskedWhatItIs(plainId));
            QVERIFY(wall.wasAskedWhatItIs(encryptedId));
            QCOMPARE(settled(wall, plainId).state, u"online"_s);
            QCOMPARE(settled(wall, encryptedId).state, u"online"_s);
            QCOMPARE(plain.stand->count(jetKvmsQuestion), 0);
            QCOMPARE(encrypted.stand->count(jetKvmsQuestion), 0);
            // What is kept of it for the next run: of the one over HTTPS, that it was asked. Of
            // the one over plain HTTP, nothing.
            QVERIFY(!wall.kvms().at(0).askedWhatItIs);
            QVERIFY(wall.kvms().at(1).askedWhatItIs);
        }
        for (int run = 1; run <= 2; ++run) {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, roomy);
            QVERIFY(!wall.wasAskedWhatItIs(plainId));
            QVERIFY(wall.wasAskedWhatItIs(encryptedId));
            const int signInsBefore = plain.signIns;
            const qsizetype askedBefore = plain.stand->asked.size();
            QCOMPARE(settled(wall, plainId).state, u"online"_s);
            QCOMPARE(settled(wall, encryptedId).state, u"online"_s);
            QVERIFY(wall.wasAskedWhatItIs(plainId));
            // The plain one heard the three questions once more, before its password went again.
            QCOMPARE(plain.stand->count(jetKvmsQuestion), run);
            QCOMPARE(plain.stand->count(redfishsQuestion), run);
            QCOMPARE(plain.signIns, signInsBefore + 1);
            // (After the three, the one its driver asks before the sign-in.)
            QCOMPARE(plain.stand->asked.value(askedBefore + 4).path, QByteArray(signInQuestion));
            for (qsizetype index = askedBefore; index < askedBefore + 4; ++index) {
                QVERIFY(plain.stand->asked.value(index).path != signInQuestion);
            }
            // Once in a run: not again at the looks that follow.
            QTest::qWait(quick().freshMs + 100);
            QCOMPARE(settled(wall, plainId).state, u"online"_s);
            QCOMPARE(plain.stand->count(jetKvmsQuestion), run);
            // And the one over HTTPS never: its certificate says each time who answers.
            QCOMPARE(encrypted.stand->count(jetKvmsQuestion), 0);
            QCOMPARE(encrypted.stand->count(redfishsQuestion), 0);
            // (Still nothing is kept of the plain one's having been asked.)
            QVERIFY(!wall.kvms().at(0).askedWhatItIs);
        }
    }

    void overPlainHttpTheKeptPasswordIsNotPostedInALaterRunToWhatIsNoKvmAtAll()
    {
        // A KVM over plain HTTP that was signed in to in one run. By the next, its address is
        // another machine's, which is no KVM: the password, which would go in the clear, is not
        // posted to it. (Whatever answers the three questions as a KVM does would be handed it,
        // and whoever sits on the line reads it anyway: that is what plain HTTP is.)
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        auto kvm = std::make_unique<MadeUpKvm>();
        const quint16 port = kvm->stand->serverPort();
        QString id;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(*kvm, u"Plain"_s), u"secret"_s).value();
            QCOMPARE(settled(wall, id).state, u"online"_s);
        }
        kvm.reset();
        const StandIn page(
            [](const Asked&) { return Answered{200, "<html><h1>Printer</h1></html>"_ba, "text/html"_ba}; }, port);
        QVERIFY(page.isListening());
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        const core::Status status = settled(wall, id);
        QCOMPARE(page.count(signInQuestion), 0);
        QVERIFY(heardOnlyTheQuestions(page));
        QCOMPARE(status.errorCode, u"not_a_kvm"_s);
        QVERIFY(!wall.wasAskedWhatItIs(id));
    }

    void aKvmBehindAGatewayThatSaysItIsAwayIsAwayAndNotSomethingElse()
    {
        // A wall as it was left, of two KVMs that are asked in every run. The first is well,
        // and stands behind a reverse proxy: while the KVM restarts, the proxy answers every
        // question in its place, 502 and a page of its own. At the address of the second there
        // is something else now, whose own gateway answers for one place of it only.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const Answered badGateway{502, "<html><body><h1>502 Bad Gateway</h1></body></html>"_ba, "text/html"_ba};
        MadeUpKvm kvm;
        for (const char* question : {kvmdsQuestion, jetKvmsQuestion, redfishsQuestion}) {
            kvm.instead.insert(question, badGateway);
        }
        const StandIn other([&badGateway](const Asked& asked) {
            return asked.path == kvmdsQuestion
                       ? badGateway
                       : Answered{404, "<html><body>Not found</body></html>"_ba, "text/html"_ba};
        });
        const QString id = u"0e100001"_s;
        const QString otherId = u"0e100002"_s;
        MemorySecrets secrets;
        secrets.all.insert(LocalWall::secretOf(id), savedFor("secret", kvm.stand->address()));
        secrets.all.insert(LocalWall::secretOf(otherId), savedFor("secret", other.address()));
        QFile written(file);
        QVERIFY(written.open(QIODevice::WriteOnly));
        written.write(
            QJsonDocument(
                QJsonObject{
                    {u"kvms"_s,
                     QJsonArray{
                         QJsonObject{{u"kind"_s, u"kvmd"_s}, {u"id"_s, id}, {u"address"_s, kvm.stand->address()}},
                         QJsonObject{{u"kind"_s, u"kvmd"_s}, {u"id"_s, otherId}, {u"address"_s, other.address()}}}}})
                .toJson());
        written.close();
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());

        // The KVM is away, and its tile says so: offline, as an address where nothing answers,
        // in a sentence that says who answered and who did not, and that no password was sent.
        // It did say "error [not_a_kvm] Something answers at this address, but it is not a KVM
        // that this program speaks to. No password was sent to it.", which is untrue of a KVM
        // that is away for a moment, and reads as if somebody had added the wrong thing.
        QCOMPARE(tileOf(settled(wall, id)), onlyAGatewayAnswersThere);
        QVERIFY(!wall.wasAskedWhatItIs(id));
        // No password went anywhere, in either case: all that was heard is the three questions.
        QCOMPARE(kvm.signIns, 0);
        QCOMPARE(kvm.stand->count(signInQuestion), 0);
        QVERIFY(kvm.stand->asked.size() >= 3);
        for (const Asked& one : std::as_const(kvm.stand->asked)) {
            QCOMPARE(one.method, "GET"_ba);
            QVERIFY(one.body.isEmpty() && !one.headers.contains("cookie") && !one.headers.contains("authorization"));
        }
        // What is something else stays what it is: one answer of another sort, and it is no
        // gateway's word alone.
        QCOMPARE(tileOf(settled(wall, otherId)),
                 u"error [not_a_kvm] Something answers at this address, but it is not a KVM that this program speaks "
                 "to. No password was sent to it."_s);
        QCOMPARE(other.count(signInQuestion), 0);
        // Nothing is to be had of a KVM that is away so, as of one where nothing answers.
        const base::Result<core::Snapshot> picture =
            answerTo<core::Snapshot>([&](auto done) { wall.askSnapshot(id, 480, 1, {}, std::move(done)); });
        QVERIFY(!picture.ok());
        QCOMPARE(picture.error().code, std::string("not_asked_yet"));

        // The KVM is back behind its proxy. It is asked again as an address where nothing
        // answers is, by itself, and then it is the KVM: asked, signed in to once, online.
        kvm.instead.clear();
        QTRY_COMPARE_WITH_TIMEOUT(statusOf(wall).value(id).state, u"online"_s, 20000);
        QVERIFY(wall.wasAskedWhatItIs(id));
        QCOMPARE(kvm.signIns, 1);
        QCOMPARE(other.count(signInQuestion), 0);
        QVERIFY(!wall.wasAskedWhatItIs(otherId));
    }

    void whatTheWallRecordsByItselfIsWrittenTogetherAndWhatSomebodyDidAtOnce()
    {
        // This checks settings writes, so TLS uses the application's transport budgets.
        // Keep the fast status polling and every write deadline/assertion unchanged.
        core::KvmdDevice::Pace pace = quick();
        const core::KvmdDevice::Pace production;
        pace.connectWithinMs = production.connectWithinMs;
        pace.quietMs = production.quietMs;
        pace.transferMs = production.transferMs;
        // A wall of three KVMs as an older settings file has them. Each is asked what it is, and
        // each shows its certificate, which the wall keeps: six things the wall records by
        // itself, within moments of each other. They are one writing of the settings.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const MadeUpKvm one(tls("first"));
        const MadeUpKvm two(tls("second"));
        const MadeUpKvm three(tls("comet"));
        const QStringList ids{u"0a000001"_s, u"0a000002"_s, u"0a000003"_s};
        const QList<const MadeUpKvm*> kvms{&one, &two, &three};
        const QList<QByteArray> known{sha256Of("first"), sha256Of("second"), sha256Of("comet")};
        MemorySecrets secrets;
        QJsonArray entries;
        for (qsizetype index = 0; index < 3; ++index) {
            entries.append(QJsonObject{{u"kind"_s, u"kvmd"_s},
                                       {u"id"_s, ids.at(index)},
                                       {u"address"_s, kvms.at(index)->stand->address()},
                                       {u"known_by_certificate"_s, true},
                                       {u"certificate"_s, QString::fromLatin1(known.at(index).toHex())}});
            secrets.all.insert(LocalWall::secretOf(ids.at(index)),
                               savedFor("secret", kvms.at(index)->stand->address(), known.at(index)));
        }
        const auto writeAsItWas = [&file, &entries] {
            QFile written(file);
            return written.open(QIODevice::WriteOnly) &&
                   written.write(QJsonDocument(QJsonObject{{u"kvms"_s, entries}}).toJson()) > 0;
        };
        const auto fileText = [&file] {
            QFile kept(file);
            return kept.open(QIODevice::ReadOnly) ? kept.readAll() : QByteArray();
        };
        const auto allRecorded = [&ids](const LocalWall& wall) {
            return std::ranges::all_of(ids, [&wall](const QString& id) {
                return wall.wasAskedWhatItIs(id) && !wall.certificateOf(id).isEmpty();
            });
        };
        QVERIFY(writeAsItWas());
        {
            core::Settings settings(file);
            LocalWall::Own own;
            // (A while longer than the moments between the six on the loaded slow cores, where 1.5 s was less than one
            // of them, and two writings came: the fix round's item.)
            own.writtenAfterMs = 6000;
            own.writtenAtTheLatestMs = 40'000;
            LocalWall wall(settings, secrets, pace, own);
            for (const QString& id : ids) {
                QCOMPARE(settled(wall, id).state, u"online"_s);
            }
            QTRY_VERIFY(allRecorded(wall));
            // Remembered at once: the wall and its list say so.
            for (const OwnKvm& kvm : wall.kvms()) {
                QVERIFY(kvm.askedWhatItIs);
            }
            // And written a short while after the last of it: once.
            QTRY_VERIFY_WITH_TIMEOUT(!settings.hasUnwritten(), 45'000);
            QCOMPARE(settings.writings(), quint64{1});
            QCOMPARE(fileText().count("\"asked\": true"), 3);
            QCOMPARE(fileText().count("\"certificate_pem\""), 3);
            // What somebody does is put off by nothing: a change is in the file as change() returns.
            OwnKvm renamed = wall.kvms().constFirst();
            renamed.name = u"Renamed"_s;
            QVERIFY(wall.change(ids.constFirst(), renamed, std::nullopt).ok());
            QCOMPARE(settings.writings(), quint64{2});
            QVERIFY(fileText().contains("Renamed"));
        }

        // Where the short while is not over when the wall goes, it is written as the wall goes.
        QVERIFY(writeAsItWas());
        {
            core::Settings settings(file);
            LocalWall::Own own;
            own.writtenAfterMs = 600'000;
            own.writtenAtTheLatestMs = 600'000;
            {
                LocalWall wall(settings, secrets, pace, own);
                for (const QString& id : ids) {
                    QCOMPARE(settled(wall, id).state, u"online"_s);
                }
                QTRY_VERIFY(allRecorded(wall));
                QVERIFY(settings.hasUnwritten());
                QCOMPARE(settings.writings(), quint64{0});
                QVERIFY(!fileText().contains("\"asked\": true"));
            }
            QVERIFY(!settings.hasUnwritten());
            QCOMPARE(settings.writings(), quint64{1});
            QCOMPARE(fileText().count("\"asked\": true"), 3);
        }

        // And no later than a while after the first of it, however much comes after.
        QVERIFY(writeAsItWas());
        {
            core::Settings settings(file);
            LocalWall::Own own;
            own.writtenAfterMs = 600'000;
            own.writtenAtTheLatestMs = 1200;
            LocalWall wall(settings, secrets, pace, own);
            QCOMPARE(settled(wall, ids.constFirst()).state, u"online"_s);
            QTRY_VERIFY_WITH_TIMEOUT(settings.writings() >= 1, 10000);
            QVERIFY(fileText().contains("\"asked\": true"));
        }
    }

    // --- a KVM's own number (the owner's Q2, 2026-10-28) ------------------------------------------

    void whatMakesAKvmTheOneItIsIsItsNumberThenItsCertificate()
    {
        // As the web's core.identity, with one difference: a certificate the two are known by is proven (the
        // device has the key to it), and makes them one whatever numbers they give; the number a device gives
        // for itself is said, and makes two one that are known by no common certificate. Two that give none
        // and are known by none are two.
        const QByteArray first = sha256Of("first");
        const auto kvm = [](const QString& number, const QByteArray& certificate) {
            OwnKvm one;
            one.address = u"https://192.0.2.5"_s;
            one.kind = u"jetkvm"_s;
            one.number = number;
            one.knownByCertificate = !certificate.isEmpty();
            one.certificate = certificate;
            return one;
        };
        const QString n = u"jetkvm:0123456789abcdef0123456789abcdef"_s;
        const QString m = u"jetkvm:fedcba9876543210fedcba9876543210"_s;
        QVERIFY(LocalWall::twinOf({kvm(n, {})}, kvm(n, {})).has_value());
        QVERIFY(LocalWall::twinOf({kvm(m, first)}, kvm(n, first)).has_value());
        QVERIFY(!LocalWall::twinOf({kvm(m, {})}, kvm(n, {})).has_value());
        QVERIFY(LocalWall::twinOf({kvm({}, first)}, kvm({}, first)).has_value());
        QVERIFY(!LocalWall::twinOf({kvm({}, {})}, kvm({}, {})).has_value());
        QVERIFY(LocalWall::twinOf({kvm({}, first)}, kvm(n, first)).has_value());
        QVERIFY(LocalWall::twinOf({kvm(n, sha256Of("second"))}, kvm(n, first)).has_value());
        // Said as what it says of itself, or as what it proves.
        OwnKvm there = kvm(n, {});
        there.name = u"Rack JetKVM"_s;
        QCOMPARE(LocalWall::sameDevice(there, true).message,
                 std::string("This says it is the same device as \"Rack JetKVM\", which is on the wall already "
                             "(192.0.2.5)"));
        QCOMPARE(LocalWall::sameDevice(there).message,
                 std::string("This is the same device as \"Rack JetKVM\", which is on the wall already (192.0.2.5)"));
    }

    void aKvmsNumberIsKeptFromOneRunToTheNextWhereItIsOneADriverGives()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const QString n = u"jetkvm:0123456789abcdef0123456789abcdef"_s;
        {
            core::Settings settings(file);
            MemorySecrets secrets;
            LocalWall wall(settings, secrets, quick());
            OwnKvm jet;
            jet.address = u"http://192.0.2.5"_s;
            jet.kind = u"jetkvm"_s;
            jet.number = n;
            QVERIFY(wall.add(jet, u"secret"_s).ok());
        }
        {
            const core::Settings again(file);
            QCOMPARE(again.remembered().kvms.size(), 1);
            QCOMPARE(again.remembered().kvms.constFirst().number, n);
        }
        // What is no number a driver gives (a mark this program makes, a word) is not read as one.
        QFile kept(file);
        QVERIFY(kept.open(QIODevice::ReadOnly));
        const QByteArray text = kept.readAll();
        kept.close();
        for (const QByteArray& instead : {"own:0123456789abcdef"_ba, "jetkvm:0123"_ba, "JetKVM:0123456789abcdef"_ba}) {
            QFile rewritten(file);
            QVERIFY(rewritten.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QByteArray other = text;
            rewritten.write(other.replace(n.toUtf8(), instead));
            rewritten.close();
            const core::Settings read(file);
            QCOMPARE(read.remembered().kvms.size(), 1);
            QVERIFY2(read.remembered().kvms.constFirst().number.isEmpty(), instead.constData());
        }
    }

    void aKvmFromAFileThatGivesTheNumberOfOneOfTheWallIsThatKvm()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const QString n = u"jetkvm:0123456789abcdef0123456789abcdef"_s;
        OwnKvm jet;
        jet.address = u"http://192.0.2.5"_s;
        jet.name = u"Rack JetKVM"_s;
        jet.kind = u"jetkvm"_s;
        jet.number = n;
        QVERIFY(wall.add(jet, u"secret"_s).ok());
        LocalWall::FromAFile same;
        same.kvm.address = u"http://192.0.2.6"_s;
        same.kvm.kind = u"jetkvm"_s;
        same.kvm.number = n;
        LocalWall::FromAFile bare;
        bare.kvm.address = u"http://192.0.2.7"_s;
        bare.kvm.kind = u"jetkvm"_s;
        LocalWall::FromAFile bareToo = bare;
        bareToo.kvm.address = u"http://192.0.2.8"_s;
        const QList<base::Result<QString>> took = wall.takeFromAFile({same, bare, bareToo});
        QCOMPARE(codeOf(took.at(0)), std::string("same_device"));
        QCOMPARE(took.at(0).error().message,
                 std::string("This says it is the same device as \"Rack JetKVM\", which is on the wall already "
                             "(192.0.2.5)"));
        QVERIFY(took.at(1).ok());
        QVERIFY(took.at(2).ok());
        QCOMPARE(wall.kvms().size(), 3);
    }

    // --- a JetKVM followed onto HTTPS by itself (M6 1b-iii) ------------------------------------------

    void aJetKvmAddedOverPlainHttpIsFollowedOntoHttpsOnceItOffersIt()
    {
        // As the web's (test_a_jetkvm_whose_https_mode_is_switched_on_later_is_followed): its owner turns HTTPS
        // on, and at its next due look the wall moves it there by itself: known by what it showed there, its
        // password saved anew for that address and certificate, still asked, and the certificate itself kept
        // after its next line there. Its details say so.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        JetKvmByHand plain;
        JetKvmByHand secure(tls("first"));
        std::optional<QUrl> offered;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.wayEveryMs = 300;
        paces.jetkvm.otherWay = [&offered, from = plain.address()](const QUrl& address) {
            return address == from ? offered : std::nullopt;
        };
        LocalWall wall(settings, secrets, paces);
        OwnKvm jet;
        jet.address = plain.address().toString();
        jet.name = u"Small one"_s;
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QTest::qWait(400);
        statusOf(wall);
        QCOMPARE(wall.kvms().constFirst().address, plain.address().toString());
        QVERIFY(!wall.followedOntoHttps(id));
        const QSignalSpy changed(&wall, &LocalWall::changed);
        offered = secure.address();
        QVERIFY(QTest::qWaitFor(
            [&] {
                statusOf(wall);
                return wall.kvms().constFirst().address == secure.address().toString();
            },
            15000));
        const OwnKvm now = wall.kvms().constFirst();
        QVERIFY(now.knownByCertificate);
        QCOMPARE(now.certificate, sha256Of("first"));
        QVERIFY(now.askedWhatItIs);
        QVERIFY(wall.wasAskedWhatItIs(id));
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)),
                 savedFor("secret", secure.address().toString(), sha256Of("first")));
        QCOMPARE(changed.count(), 1);
        QVERIFY(wall.followedOntoHttps(id));
        QVERIFY(QTest::qWaitFor(
            [&] {
                statusOf(wall);
                return settings.remembered().kvmCertificates.contains(id);
            },
            15000));
        QCOMPARE(settled(wall, id).state, u"online"_s);
        const core::Machine machine = wallOf(wall).machines.constFirst();
        QVERIFY(!machine.plain);
        QCOMPARE(machine.note,
                 u"Over HTTPS now, known by its certificate %1"_s.arg(core::kvm::fingerprint(sha256Of("first"))));
        QCOMPARE(plain.signIns, 0);
        QCOMPARE(secure.signIns, 0);
    }

    void aJetKvmIsNotFollowedOntoHttpsWhereTheWallsOwnRulesSayNo()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"kept/settings.json"_s));
        MemorySecrets secrets;
        // Its HTTPS is where another KVM of the wall is.
        JetKvmByHand taken;
        JetKvmByHand takenThere(tls("first"));
        // A router's own page at its HTTPS: an answer that says no `isSetup`. (Its certificate no KVM of the wall
        // is known by: what keeps it from there is the answer alone, and not that it would be another's twin.)
        JetKvmByHand atARouter;
        const StandIn router(
            [](const Asked&) { return Answered(200, R"({"model":"router"})"_ba, "application/json"_ba); },
            tls("twin-two"));
        // An address with a port of its own: it has no other way (kvm::otherWayOf).
        JetKvmByHand withItsPort;
        // Its HTTPS offered while the settings cannot be written.
        JetKvmByHand unwritten;
        JetKvmByHand unwrittenThere(tls("twin-one"));
        std::optional<QUrl> unwrittenOffers;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.wayEveryMs = 300;
        paces.jetkvm.otherWay = [&](const QUrl& address) -> std::optional<QUrl> {
            if (address == taken.address()) {
                return takenThere.address();
            }
            if (address == atARouter.address()) {
                return QUrl(router.address());
            }
            if (address == unwritten.address()) {
                return unwrittenOffers;
            }
            return core::kvm::otherWayOf(address);
        };
        LocalWall wall(settings, secrets, paces);
        const auto put = [&](const QUrl& address, const char* certificate = nullptr) {
            OwnKvm jet = certificate == nullptr ? OwnKvm{} : knownAt(address.toString(), sha256Of(certificate));
            jet.address = address.toString();
            jet.kind = u"jetkvm"_s;
            return wall.add(jet, u"secret"_s).value();
        };
        const QString takenId = put(taken.address());
        // (Known by another certificate than the one shown there: what keeps the first from that place is the
        // place alone, and not that it would be this one's twin.)
        const QString thereId = put(takenThere.address(), "second");
        const QString routerId = put(atARouter.address());
        const QString portId = put(withItsPort.address());
        const QString unwrittenId = put(unwritten.address());
        for (const QString& id : {takenId, routerId, portId, unwrittenId}) {
            QCOMPARE(settled(wall, id).state, u"online"_s);
        }
        QCOMPARE(settled(wall, thereId).state, u"error"_s);
        const QList<OwnKvm> before = wall.kvms();
        const QByteArray unwrittenKept = secrets.all.value(LocalWall::secretOf(unwrittenId));
        // The settings cannot be written (where their folder was, a file is), and the last offers its HTTPS.
        QVERIFY(QDir(folder.filePath(u"kept"_s)).removeRecursively());
        QFile inTheWay(folder.filePath(u"kept"_s));
        QVERIFY(inTheWay.open(QIODevice::WriteOnly));
        inTheWay.close();
        unwrittenOffers = unwrittenThere.address();
        QElapsedTimer watch;
        watch.start();
        while (watch.elapsed() < 2000) {
            statusOf(wall);
            QTest::qWait(100);
        }
        QVERIFY(unwrittenThere.asked("/device/status") >= 1);
        QVERIFY(router.asked.size() >= 1);
        QCOMPARE(wall.kvms(), before);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(unwrittenId)), unwrittenKept);
        QCOMPARE(withItsPort.stand->notHttp, 0);
        for (const QString& id : {takenId, routerId, portId, unwrittenId}) {
            QVERIFY(!wall.followedOntoHttps(id));
        }
        // Once they can be written: followed at its next due look.
        QVERIFY(QFile::remove(folder.filePath(u"kept"_s)));
        QVERIFY(QDir(folder.path()).mkdir(u"kept"_s));
        QVERIFY(QTest::qWaitFor(
            [&] {
                statusOf(wall);
                return wall.followedOntoHttps(unwrittenId);
            },
            15000));
        const auto moved = std::ranges::find_if(wall.kvms(), [&](const OwnKvm& kvm) { return kvm.id == unwrittenId; });
        QVERIFY(moved != wall.kvms().end());
        QCOMPARE(moved->address, unwrittenThere.address().toString());
        QCOMPARE(moved->certificate, sha256Of("twin-one"));
        QCOMPARE(wall.kvms().at(0).address, taken.address().toString());
        QCOMPARE(wall.kvms().at(2).address, atARouter.address().toString());
        QCOMPARE(wall.kvms().at(3).address, withItsPort.address().toString());
    }

    void aJetKvmIsNotFollowedOntoHttpsWhereItIsAnotherOfTheWall()
    {
        // From the reading of 1b-iii (MEDIUM): its HTTPS answers with the certificate another JetKVM of the wall
        // is known by (its name now reaches that one: an address handed out anew, a port forward). That is the
        // other one: not followed there, and this one's kept password does not go to it. Nor by change().
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        JetKvmByHand plain;
        JetKvmByHand secure(tls("first"));
        const core::testing::NobodyThere nobody;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.wayEveryMs = 300;
        paces.jetkvm.otherWay = [from = plain.address(), to = secure.address()](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        LocalWall wall(settings, secrets, paces);
        OwnKvm other = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
        other.kind = u"jetkvm"_s;
        other.name = u"The other"_s;
        const QString otherId = wall.add(other, u"its own"_s).value();
        OwnKvm jet;
        jet.address = plain.address().toString();
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, u"secret"_s).value();
        // (From the second reading of the twins, L4: nothing asks a JetKVM for a session at a look, so its sign-ins
        // say nothing. Its kept password is not so much as read from its adding on: the driver it was added with
        // has it, and the one made where it is held back has none.)
        int readsOfIt = 0;
        secrets.onRead = [&readsOfIt, secret = LocalWall::secretOf(id)](const QString& name) {
            readsOfIt += name == secret ? 1 : 0;
        };
        QElapsedTimer watch;
        watch.start();
        while (watch.elapsed() < 1500) {
            statusOf(wall);
            QTest::qWait(100);
        }
        QVERIFY(secure.asked("/device/status") >= 1);
        QCOMPARE(wall.kvms().at(1).address, plain.address().toString());
        QVERIFY(!wall.followedOntoHttps(id));
        QCOMPARE(secure.signIns, 0);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("secret", plain.address().toString()));
        // (From the reading of the twins, MEDIUM.) What answers the plain way at its address may be that other one
        // too, whose HTTPS proves it: no password goes there in the clear. Held back, said on its card, and not
        // asked what it is until its HTTPS shows that other one no more. (Where only its port 443 was forwarded to
        // the other one, the real one is held back as well until somebody looks: the safe side.)
        QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 15000));
        QVERIFY(!wall.wasAskedWhatItIs(id));
        watch.restart();
        while (watch.elapsed() < 3000) {
            statusOf(wall);
            QTest::qWait(100);
        }
        secrets.onRead = nullptr;
        QCOMPARE(readsOfIt, 0);
        QCOMPARE(codeOf(wall.signerIn(id, plain.address(), u"admin"_s, quickDrivers())), std::string("not_asked_yet"));
        QCOMPARE(plain.signIns, 0);
        static_cast<void>(otherId);
        // And change() with that exception: refused in the same words.
        core::KvmProbe::Found there;
        there.kind = core::KvmProbe::Kind::JetKvm;
        there.shown = sha256Of("first");
        const std::optional<OwnKvm> onto = LocalWall::ontoHttps(wall.kvms().at(1), there, paces.jetkvm.otherWay);
        if (!onto) {
            QFAIL("Its own HTTPS was not where the seam has it.");
        }
        const base::Result<void> changed = wall.change(id, *onto, std::nullopt, there);
        QCOMPARE(codeOf(changed), std::string("same_device"));
        QCOMPARE(changed.error().message,
                 std::string("This is the same device as \"The other\", which is on the wall already (127.0.0.1:") +
                     std::to_string(nobody.port()) + ")");
    }

    void aJetKvmWhoseHttpsIsAnotherOfTheWallIsHeldBackAtEveryAsking()
    {
        // From the reading of the twins (MEDIUM): its asking finds its HTTPS showing the certificate another KVM of
        // the wall is known by, and its plain way a JetKVM. That asking did not find it: "same_device" on its card,
        // and no password; and while that lasts, every asking asks its HTTPS again, whatever the way's pace.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        JetKvmByHand plain;
        JetKvmByHand secure(tls("first"));
        const core::testing::NobodyThere nobody;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from = plain.address(), to = secure.address()](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        LocalWall wall(settings, secrets, paces);
        OwnKvm other = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
        other.kind = u"jetkvm"_s;
        other.name = u"The other"_s;
        QVERIFY(wall.add(other, u"its own"_s).ok());
        LocalWall::FromAFile one;
        one.kvm.address = plain.address().toString();
        one.kvm.kind = u"jetkvm"_s;
        one.password = u"secret"_s;
        const QString id = wall.takeFromAFile({one}).constFirst().value();
        QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 15000));
        QVERIFY(!wall.wasAskedWhatItIs(id));
        // Its card says why, and the deliberate acts there are for it, in plain words (from the third reading of the
        // twins: a device that is well may be held so for as long as what answers at its HTTPS shows the other one's
        // certificate, and no act of the program's sends its password in the clear beside that doubt).
        QCOMPARE(statusOf(wall).value(id).errorMessage,
                 u"This may be the same device as \"The other\", which is on the wall already (127.0.0.1:%1): its "
                 "HTTPS showed the certificate that one is known by, and no password is sent here while that lasts. "
                 "If it is that device, one of the two can go: remove this one or that one. If it is another device, "
                 "remove this one and add it again, or turn on HTTPS on the JetKVM and change its address here to "
                 "https://."_s.arg(nobody.port()));
        const int askedOverHttps = secure.asked("/device/status");
        // (And meanwhile its kept password is not so much as read: no asking finds it, and no driver of it is made
        // with one. Its HTTPS asked only at the way's pace, an asking would find its plain way, and its driver read
        // the password, before that driver's own asking of its HTTPS let it go again.)
        int readsOfIt = 0;
        secrets.onRead = [&readsOfIt, secret = LocalWall::secretOf(id)](const QString& name) {
            readsOfIt += name == secret ? 1 : 0;
        };
        QElapsedTimer watch;
        watch.start();
        while (watch.elapsed() < 5000) {
            statusOf(wall);
            QTest::qWait(100);
        }
        secrets.onRead = nullptr;
        QCOMPARE(readsOfIt, 0);
        QVERIFY(secure.asked("/device/status") > askedOverHttps);
    }

    void aHeldBackJetKvmStaysHeldWhereItsHttpsAnswersLateOrUnwell_data()
    {
        // How its HTTPS answers once it is held back: 1 past its time, 2 a 503, 3 not at all, though something
        // takes the line (nothing shown: in doubt, something listens).
        QTest::addColumn<int>("then");
        QTest::newRow("an answer past its time") << 1;
        QTest::newRow("a 503") << 2;
        QTest::newRow("a line taken and nothing said") << 3;
    }

    void aHeldBackJetKvmStaysHeldWhereItsHttpsAnswersLateOrUnwell()
    {
        // From the second reading of the twins (MEDIUM): held back, its HTTPS (the other one of the wall) answers
        // otherwise than a JetKVM just then, a moment slow or unwell, showing the certificate the other one is known
        // by: no sign that the other one is gone. Its card still says so, and its kept password is not so much as
        // read. And so after a start: the hold is kept with it, and which KVM it is held for (from the third reading
        // of the twins, L2), so that it is held from the start also where its HTTPS shows nothing at all now (in
        // doubt). A sign lets go of it then, and of what was kept of it.
        QFETCH(int, then);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        JetKvmByHand plain;
        int mode = 0;
        const StandIn secure(
            [&mode](const Asked&) {
                if (mode == 2) {
                    return Answered(503, R"({"error":"Service Unavailable"})"_ba, "application/json"_ba);
                }
                Answered status(200, R"({"isSetup":true})"_ba, "application/json"_ba);
                status.afterMs = mode == 1 ? 4000 : 0;
                return status;
            },
            tls("first"));
        const NeverSpeaks silent;
        // (A sign: a certificate no other KVM of the wall is known by, on an answer that is no JetKVM's.)
        const StandIn another(
            [](const Asked&) { return Answered(503, R"({"error":"Service Unavailable"})"_ba, "application/json"_ba); },
            tls("second"));
        const core::testing::NobodyThere nobody;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from = plain.address(), to = QUrl(secure.address()), &mode,
                                 elsewhere = QUrl(silent.address(true)),
                                 aSign = QUrl(another.address())](const QUrl& address) -> std::optional<QUrl> {
            if (address != from) {
                return std::nullopt;
            }
            return mode == 3 ? elsewhere : mode == 4 ? aSign : to;
        };
        QString id;
        QString otherId;
        int readsOfIt = 0;
        const auto counted = [&readsOfIt, &id](const QString& name) {
            readsOfIt += name == LocalWall::secretOf(id) ? 1 : 0;
        };
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, paces);
            OwnKvm other = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
            other.kind = u"jetkvm"_s;
            otherId = wall.add(other, u"its own"_s).value();
            LocalWall::FromAFile one;
            one.kvm.address = plain.address().toString();
            one.kvm.kind = u"jetkvm"_s;
            one.password = u"secret"_s;
            id = wall.takeFromAFile({one}).constFirst().value();
            QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 30000));
            const int asked = secure.count("/device/status");
            mode = then;
            secrets.onRead = counted;
            QElapsedTimer watch;
            watch.start();
            while (watch.elapsed() < 8000) {
                QCOMPARE(statusOf(wall).value(id).errorCode, u"same_device"_s);
                QTest::qWait(100);
            }
            secrets.onRead = nullptr;
            QCOMPARE(readsOfIt, 0);
            // (Asked again meanwhile, waited for: on the loaded slow cores 8 s was not always enough for it.)
            QTRY_VERIFY_WITH_TIMEOUT(then == 3 ? silent.lines > 0 : secure.count("/device/status") > asked, 20000);
            QVERIFY(!wall.wasAskedWhatItIs(id));
        }
        // The next start, its HTTPS answering as it does now: held from the start, for that other one.
        QCOMPARE(core::Settings(file).remembered().kvmsHeldForATwin.value(id), otherId);
        core::Settings settings(file);
        secrets.onRead = counted;
        LocalWall wall(settings, secrets, paces);
        QCOMPARE(statusOf(wall).value(id).errorCode, u"same_device"_s);
        const auto askedThere = [&] {
            return then == 3 ? silent.lines : static_cast<int>(secure.count("/device/status"));
        };
        const int askedBefore = askedThere();
        QElapsedTimer watch;
        watch.start();
        while (watch.elapsed() < 3000) {
            QCOMPARE(statusOf(wall).value(id).errorCode, u"same_device"_s);
            QTest::qWait(100);
        }
        secrets.onRead = nullptr;
        QCOMPARE(readsOfIt, 0);
        QCOMPARE(plain.signIns, 0);
        // (Asked meanwhile: what holds it is no asking that was left out.)
        QTRY_VERIFY_WITH_TIMEOUT(askedThere() > askedBefore, 20000);
        // A sign lets go of it: on the wall as the JetKVM its plain way answers, and what was kept of the hold goes.
        mode = 4;
        QVERIFY2(QTest::qWaitFor([&] { return statusOf(wall).value(id).state == u"online"_s; }, 30000),
                 qPrintable(tileOf(statusOf(wall).value(id))));
        QVERIFY(wall.wasAskedWhatItIs(id));
        QTRY_VERIFY_WITH_TIMEOUT(!core::Settings(file).remembered().kvmsHeldForATwin.contains(id), 30000);
    }

    void aNewHoldIsOnDiskBeforeAnythingCouldGoThePlainWay()
    {
        // The outside review of the wave 2 desktop, 6.3: a JetKVM over plain HTTP, held back for the KVM of the wall
        // its HTTPS showed the certificate of, had its hold written down soon (2 s, 30 s at the most), as what the wall
        // notes by itself. Killed within that while, the next start knew of no hold, its HTTPS showed nothing that
        // time, and the password went the plain way. The hold is in the file as soon as it holds. (Nothing else would
        // write the file for ten minutes here.)
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        JetKvmByHand plain;
        const StandIn secure(
            [](const Asked&) { return Answered(404, R"({"error":"Not Found"})"_ba, "application/json"_ba); },
            tls("first"));
        const core::testing::NobodyThere nobody;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from = plain.address(), to = QUrl(secure.address())](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        LocalWall::Own own;
        own.writtenAfterMs = 600'000;
        own.writtenAtTheLatestMs = 600'000;
        LocalWall wall(settings, secrets, paces, own);
        OwnKvm other = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
        other.kind = u"jetkvm"_s;
        const QString otherId = wall.add(other, u"its own"_s).value();
        LocalWall::FromAFile one;
        one.kvm.address = plain.address().toString();
        one.kvm.kind = u"jetkvm"_s;
        one.password = u"secret"_s;
        const QString id = wall.takeFromAFile({one}).constFirst().value();
        // (Asked as the wall's cards ask it, until its card says it is held back.)
        QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 15000));
        QCOMPARE(settings.remembered().kvmsHeldForATwin.value(id), otherId);
        QCOMPARE(core::Settings(file).remembered().kvmsHeldForATwin.value(id), otherId);
        QCOMPARE(plain.signIns, 0);
    }

    void aHoldGoesWithTheKvmItIsHeldFor()
    {
        // From the third reading of the twins (the coordinator's word on a choice of mine): the KVM a hold is for is
        // taken off the wall. No KVM of the wall is known by that certificate any more, and a look anew would find no
        // twin either: the hold goes with it, from what is remembered at once, and at its next asking the KVM is found
        // by its plain way, whatever its HTTPS still shows.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        JetKvmByHand plain;
        const StandIn secure(
            [](const Asked&) { return Answered(404, R"({"error":"Not Found"})"_ba, "application/json"_ba); },
            tls("first"));
        const core::testing::NobodyThere nobody;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from = plain.address(), to = QUrl(secure.address())](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        LocalWall wall(settings, secrets, paces);
        OwnKvm other = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
        other.kind = u"jetkvm"_s;
        const QString otherId = wall.add(other, u"its own"_s).value();
        LocalWall::FromAFile one;
        one.kvm.address = plain.address().toString();
        one.kvm.kind = u"jetkvm"_s;
        one.password = u"secret"_s;
        const QString id = wall.takeFromAFile({one}).constFirst().value();
        QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 15000));
        QCOMPARE(settings.remembered().kvmsHeldForATwin.value(id), otherId);
        QCOMPARE(plain.signIns, 0);
        QVERIFY(wall.remove(otherId).ok());
        QVERIFY(!settings.remembered().kvmsHeldForATwin.contains(id));
        QVERIFY2(QTest::qWaitFor([&] { return statusOf(wall).value(id).state == u"online"_s; }, 15000),
                 qPrintable(tileOf(statusOf(wall).value(id))));
        QVERIFY(wall.wasAskedWhatItIs(id));
    }

    // T34: a JetKVM held for a KVM of the settings this build does not read (a later build's, kept as it stands): its
    // hold, and the certificate it was made for, stay through the wall's changes, a KVM added and one taken off.
    void aHoldForAKvmKeptAsItStandsStaysThroughTheWallsChanges()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const core::testing::NobodyThere nobody;
        const core::testing::NobodyThere elsewhere;
        const QJsonObject later{{u"id"_s, u"0a1b2c3d"_s},
                                {u"kind"_s, u"a-later-family"_s},
                                {u"address"_s, u"https://127.0.0.1:%1"_s.arg(elsewhere.port())}};
        const QByteArray madeFor = sha256Of("first");
        const QJsonObject heldOne{{u"id"_s, u"0a1b2c3e"_s},
                                  {u"kind"_s, u"jetkvm"_s},
                                  {u"address"_s, u"http://127.0.0.1:%1"_s.arg(nobody.port())},
                                  {u"held_for_twin"_s, u"0a1b2c3d"_s},
                                  {u"held_for_twin_shown"_s, QString::fromLatin1(madeFor.toHex())}};
        {
            QFile settingsFile(file);
            QVERIFY(settingsFile.open(QIODevice::WriteOnly));
            QVERIFY(settingsFile.write(QJsonDocument(QJsonObject{{u"kvms"_s, QJsonArray{heldOne, later}}}).toJson()) >
                    0);
        }
        core::Settings settings(file);
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quickDrivers());
        QCOMPARE(wall.keptAside().size(), 1);
        QCOMPARE(settings.remembered().kvmsHeldForATwin.value(u"0a1b2c3e"_s), u"0a1b2c3d"_s);
        const core::testing::NobodyThere third;
        const OwnKvm another = knownAt(u"https://127.0.0.1:%1"_s.arg(third.port()), sha256Of("second"));
        const QString added = wall.add(another, u"its own"_s).value();
        QCOMPARE(settings.remembered().kvmsHeldForATwin.value(u"0a1b2c3e"_s), u"0a1b2c3d"_s);
        QCOMPARE(settings.remembered().kvmsHeldForATwinShown.value(u"0a1b2c3e"_s), madeFor);
        QVERIFY(wall.remove(added).ok());
        const core::Remembered written = core::Settings(file).remembered();
        QCOMPARE(written.kvmsHeldForATwin.value(u"0a1b2c3e"_s), u"0a1b2c3d"_s);
        QCOMPARE(written.kvmsHeldForATwinShown.value(u"0a1b2c3e"_s), madeFor);
        QCOMPARE(written.kvmsItDoesNotRead, QJsonArray{later});
    }

    // X1: a JetKVM held for a KVM of the settings this version does not show (a later version's, kept as it stands:
    // T34) is held from the start as one held for a KVM of the wall: its kept password is not so much as read, nothing
    // goes its plain way or to its HTTPS, and its asking sees that one behind its HTTPS (the certificate the hold was
    // made for). A sign lets go of it, as of any hold.
    void aHoldForAKvmKeptAsItStandsHoldsFromTheStart()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        JetKvmByHand plain;
        const StandIn secure(
            [](const Asked&) { return Answered(200, R"({"isSetup":true})"_ba, "application/json"_ba); }, tls("first"));
        // (A sign: a certificate the hold was not made for, on an answer that is no JetKVM's.)
        const StandIn another(
            [](const Asked&) { return Answered(503, R"({"error":"Service Unavailable"})"_ba, "application/json"_ba); },
            tls("second"));
        const core::testing::NobodyThere nobody;
        bool aSign = false;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from = plain.address(), to = QUrl(secure.address()),
                                 elsewhere = QUrl(another.address()),
                                 &aSign](const QUrl& address) -> std::optional<QUrl> {
            if (address != from) {
                return std::nullopt;
            }
            return aSign ? elsewhere : to;
        };
        QString id;
        QString otherId;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, paces);
            OwnKvm other = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
            other.kind = u"jetkvm"_s;
            otherId = wall.add(other, u"its own"_s).value();
            LocalWall::FromAFile one;
            one.kvm.address = plain.address().toString();
            one.kvm.kind = u"jetkvm"_s;
            one.password = u"secret"_s;
            id = wall.takeFromAFile({one}).constFirst().value();
            QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 30000));
        }
        QCOMPARE(core::Settings(file).remembered().kvmsHeldForATwin.value(id), otherId);
        QCOMPARE(plain.signIns, 0);
        // The KVM it is held for, as a later version would have it: of a family this one does not read, kept aside.
        {
            QFile settingsFile(file);
            QVERIFY(settingsFile.open(QIODevice::ReadOnly));
            QJsonObject all = QJsonDocument::fromJson(settingsFile.readAll()).object();
            settingsFile.close();
            QJsonArray kvms = all.value(u"kvms"_s).toArray();
            for (qsizetype at = 0; at < kvms.size(); ++at) {
                QJsonObject entry = kvms.at(at).toObject();
                if (entry.value(u"id"_s).toString() == otherId) {
                    entry.insert(u"kind"_s, u"a-later-family"_s);
                    kvms.replace(at, entry);
                }
            }
            all.insert(u"kvms"_s, kvms);
            QVERIFY(settingsFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QVERIFY(settingsFile.write(QJsonDocument(all).toJson()) > 0);
        }
        int readsOfIt = 0;
        secrets.onRead = [&readsOfIt, &id](const QString& name) {
            readsOfIt += name == LocalWall::secretOf(id) ? 1 : 0;
        };
        const int askedBefore = secure.count("/device/status");
        core::Settings settings(file);
        LocalWall wall(settings, secrets, paces);
        QCOMPARE(wall.keptAside().size(), 1);
        QCOMPARE(settings.remembered().kvmsHeldForATwin.value(id), otherId);
        // Its card asked for (which has the wall ask what answers there), asked anew (what holds it is no asking that
        // was left out), and watched a while after that.
        static_cast<void>(statusOf(wall));
        QTRY_VERIFY_WITH_TIMEOUT(secure.count("/device/status") > askedBefore, 20000);
        bool heldAllTheWhile = true;
        QElapsedTimer watch;
        watch.start();
        while (watch.elapsed() < 3000) {
            heldAllTheWhile = heldAllTheWhile && statusOf(wall).value(id).errorCode == u"same_device"_s;
            QTest::qWait(100);
        }
        secrets.onRead = nullptr;
        QCOMPARE(readsOfIt, 0);
        QCOMPARE(plain.signIns, 0);
        QCOMPARE(secure.count("/auth/login-local"), 0);
        QVERIFY2(heldAllTheWhile, qPrintable(tileOf(statusOf(wall).value(id))));
        QVERIFY(!wall.wasAskedWhatItIs(id));
        // Its card says so in words of its own: that one is not on the wall.
        QVERIFY2(statusOf(wall).value(id).errorMessage.contains(u"that this version does not show"_s),
                 qPrintable(tileOf(statusOf(wall).value(id))));
        QCOMPARE(core::Settings(file).remembered().kvmsHeldForATwin.value(id), otherId);
        // A sign lets go of it: on the wall as the JetKVM its plain way answers, and what was kept of the hold goes.
        aSign = true;
        QVERIFY2(QTest::qWaitFor([&] { return statusOf(wall).value(id).state == u"online"_s; }, 30000),
                 qPrintable(tileOf(statusOf(wall).value(id))));
        QVERIFY(wall.wasAskedWhatItIs(id));
        QTRY_VERIFY_WITH_TIMEOUT(!core::Settings(file).remembered().kvmsHeldForATwin.contains(id), 30000);
    }

    void aHoldStaysForAsLongAsAKvmOfTheWallIsKnownByThatCertificate()
    {
        // Outside review 2, 4.3: two KVMs of the wall known by one certificate (a PiKVM and its own VNC server, kept
        // both). A JetKVM over plain HTTP is held back for the first, as its HTTPS showed that certificate. The first
        // is taken off: the other is still known by it, and the hold goes over to that one, at once and on disk. Where
        // the JetKVM's HTTPS is in doubt from then on (something listens there and shows nothing), it stays held, its
        // password not so much as read, and so from the next start. Once no KVM of the wall is known by that
        // certificate any more, the hold goes.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        JetKvmByHand plain;
        const StandIn secure(
            [](const Asked&) { return Answered(404, R"({"error":"Not Found"})"_ba, "application/json"_ba); },
            tls("first"));
        const NeverSpeaks silent;
        const core::testing::NobodyThere nobody;
        const core::testing::NobodyThere nobodyToo;
        const core::testing::NobodyThere nobodyThree;
        bool inDoubt = false;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from = plain.address(), to = QUrl(secure.address()),
                                 elsewhere = QUrl(silent.address(true)), &inDoubt](const QUrl& address) {
            return address == from ? std::optional<QUrl>(inDoubt ? elsewhere : to) : std::nullopt;
        };
        QString id;
        int readsOfIt = 0;
        const auto counted = [&readsOfIt, &id](const QString& name) {
            readsOfIt += name == LocalWall::secretOf(id) ? 1 : 0;
        };
        const auto heldThroughout = [&id](LocalWall& wall, int forMs) {
            QElapsedTimer watch;
            watch.start();
            while (watch.elapsed() < forMs) {
                if (statusOf(wall).value(id).errorCode != u"same_device"_s) {
                    return false;
                }
                QTest::qWait(100);
            }
            return true;
        };
        QString itsVncId;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, paces);
            OwnKvm pikvm = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
            pikvm.kind = u"kvmd"_s;
            const QString pikvmId = wall.add(pikvm, u"its own"_s).value();
            OwnKvm itsVnc = knownAt(u"vncs://127.0.0.1:%1"_s.arg(nobodyToo.port()), sha256Of("first"));
            itsVnc.kind = u"vnc"_s;
            itsVnc.keptBesideItsTwin = true;
            itsVncId = wall.add(itsVnc, u"its own"_s).value();
            // (And a KVM known by another certificate, which the hold never goes over to.)
            OwnKvm another = knownAt(u"https://127.0.0.1:%1"_s.arg(nobodyThree.port()), sha256Of("second"));
            another.kind = u"kvmd"_s;
            QVERIFY(wall.add(another, u"its own"_s).ok());
            LocalWall::FromAFile one;
            one.kvm.address = plain.address().toString();
            one.kvm.kind = u"jetkvm"_s;
            one.password = u"secret"_s;
            id = wall.takeFromAFile({one}).constFirst().value();
            QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 15000));
            QCOMPARE(settings.remembered().kvmsHeldForATwin.value(id), pikvmId);
            inDoubt = true;
            secrets.onRead = counted;
            QVERIFY(wall.remove(pikvmId).ok());
            QCOMPARE(settings.remembered().kvmsHeldForATwin.value(id), itsVncId);
            QCOMPARE(core::Settings(file).remembered().kvmsHeldForATwin.value(id), itsVncId);
            const int linesBefore = silent.lines;
            QVERIFY(heldThroughout(wall, 4000));
            // (Asked meanwhile, in doubt: what holds it is no asking that was left out.)
            QTRY_VERIFY_WITH_TIMEOUT(silent.lines > linesBefore, 20000);
            QVERIFY(heldThroughout(wall, 500));
            QCOMPARE(readsOfIt, 0);
            QCOMPARE(plain.signIns, 0);
        }
        // The next start, its HTTPS still in doubt: held from the start, for the one still known by that certificate.
        core::Settings settings(file);
        LocalWall wall(settings, secrets, paces);
        const int linesBefore = silent.lines;
        QVERIFY(heldThroughout(wall, 3000));
        QTRY_VERIFY_WITH_TIMEOUT(silent.lines > linesBefore, 20000);
        QVERIFY(heldThroughout(wall, 500));
        QCOMPARE(readsOfIt, 0);
        QCOMPARE(plain.signIns, 0);
        // That one taken off as well: no KVM of the wall is known by that certificate, and the hold goes.
        secrets.onRead = nullptr;
        QVERIFY(wall.remove(itsVncId).ok());
        QVERIFY(!settings.remembered().kvmsHeldForATwin.contains(id));
        QVERIFY2(QTest::qWaitFor([&] { return statusOf(wall).value(id).state == u"online"_s; }, 30000),
                 qPrintable(tileOf(statusOf(wall).value(id))));
    }

    // The same two, and the one it is held for is known by another certificate first (renewed), then taken off: the
    // hold goes over to the other, still known by the certificate the JetKVM's HTTPS showed, at once, on disk, and so
    // from the next start. Then that one taken off too, it goes.
    // (Red before: it went by the certificate the one taken off was known by then: the outside review of 0.2.1, 2.3.)
    void aHoldGoesByTheCertificateItWasMadeForWhereItsCardWasRenewedFirst()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        JetKvmByHand plain;
        const StandIn secure(
            [](const Asked&) { return Answered(404, R"({"error":"Not Found"})"_ba, "application/json"_ba); },
            tls("first"));
        const core::testing::NobodyThere nobody;
        const core::testing::NobodyThere nobodyToo;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from = plain.address(), to = QUrl(secure.address())](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        QString id;
        QString itsVncId;
        {
            core::Settings settings(file);
            LocalWall wall(settings, secrets, paces);
            OwnKvm pikvm = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
            pikvm.kind = u"kvmd"_s;
            const QString pikvmId = wall.add(pikvm, u"its own"_s).value();
            OwnKvm itsVnc = knownAt(u"vncs://127.0.0.1:%1"_s.arg(nobodyToo.port()), sha256Of("first"));
            itsVnc.kind = u"vnc"_s;
            itsVnc.keptBesideItsTwin = true;
            itsVncId = wall.add(itsVnc, u"its own"_s).value();
            LocalWall::FromAFile one;
            one.kvm.address = plain.address().toString();
            one.kvm.kind = u"jetkvm"_s;
            one.password = u"secret"_s;
            id = wall.takeFromAFile({one}).constFirst().value();
            QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 15000));
            QCOMPARE(settings.remembered().kvmsHeldForATwin.value(id), pikvmId);
            // (Renewed and taken off in one turn of the loop: no look of the JetKVM's HTTPS between the two finds the
            // other one by itself.)
            QVERIFY(wall.knowBy(pikvmId, sha256Of("second")).ok());
            QCOMPARE(settings.remembered().kvmsHeldForATwin.value(id), pikvmId);
            QVERIFY(wall.remove(pikvmId).ok());
            QCOMPARE(settings.remembered().kvmsHeldForATwin.value(id), itsVncId);
            QCOMPARE(core::Settings(file).remembered().kvmsHeldForATwin.value(id), itsVncId);
            QCOMPARE(plain.signIns, 0);
        }
        core::Settings settings(file);
        QCOMPARE(settings.remembered().kvmsHeldForATwin.value(id), itsVncId);
        LocalWall wall(settings, secrets, paces);
        QVERIFY(wall.remove(itsVncId).ok());
        QVERIFY(!settings.remembered().kvmsHeldForATwin.contains(id));
        QVERIFY(!core::Settings(file).remembered().kvmsHeldForATwin.contains(id));
    }

    // The same two, held for the one, whose card is renewed, and a look at the JetKVM's HTTPS then shows the
    // certificate it is renewed to and finds the same KVM there: the hold is made for that certificate from then on,
    // and written so. Taken off, it goes where no KVM is known by that one, and not over to another still known by the
    // one the hold was made for first. (Red before: a look that found the same KVM kept the hold as it was made, for
    // the older certificate: the outside re-check of 0.2.1, n2.4.)
    void aHoldFollowsTheCertificateItsKvmsHttpsShowsOnceItsTwinsCardWasRenewedToIt()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        JetKvmByHand plain;
        const auto notFound = [](const Asked&) {
            return Answered(404, R"({"error":"Not Found"})"_ba, "application/json"_ba);
        };
        const StandIn first(notFound, tls("first"));
        const StandIn second(notFound, tls("second"));
        const core::testing::NobodyThere nobody;
        const core::testing::NobodyThere nobodyToo;
        QUrl shows(first.address());
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from = plain.address(), &shows](const QUrl& address) {
            return address == from ? std::optional<QUrl>(shows) : std::nullopt;
        };
        core::Settings settings(file);
        LocalWall wall(settings, secrets, paces);
        OwnKvm pikvm = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
        pikvm.kind = u"kvmd"_s;
        const QString pikvmId = wall.add(pikvm, u"its own"_s).value();
        LocalWall::FromAFile one;
        one.kvm.address = plain.address().toString();
        one.kvm.kind = u"jetkvm"_s;
        one.password = u"secret"_s;
        const QString id = wall.takeFromAFile({one}).constFirst().value();
        QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 15000));
        QCOMPARE(settings.remembered().kvmsHeldForATwin.value(id), pikvmId);
        QCOMPARE(settings.remembered().kvmsHeldForATwinShown.value(id), sha256Of("first"));
        // (Renewed, and its HTTPS shows the new one, in one turn of the loop: no look between the two finds nobody.)
        shows = QUrl(second.address());
        QVERIFY(wall.knowBy(pikvmId, sha256Of("second")).ok());
        // (The wall looks at a KVM it holds back only when it is asked how the KVMs are: asked so until it has.)
        QVERIFY(QTest::qWaitFor(
            [&] {
                static_cast<void>(statusOf(wall));
                return settings.remembered().kvmsHeldForATwinShown.value(id) == sha256Of("second");
            },
            40000));
        QCOMPARE(settings.remembered().kvmsHeldForATwinShown.value(id), sha256Of("second"));
        QCOMPARE(settings.remembered().kvmsHeldForATwin.value(id), pikvmId);
        QTRY_COMPARE_WITH_TIMEOUT(core::Settings(file).remembered().kvmsHeldForATwinShown.value(id), sha256Of("second"),
                                  20000);
        // Another KVM still known by the certificate it was held for first: the hold does not go over to it.
        OwnKvm itsVnc = knownAt(u"vncs://127.0.0.1:%1"_s.arg(nobodyToo.port()), sha256Of("first"));
        itsVnc.kind = u"vnc"_s;
        itsVnc.keptBesideItsTwin = true;
        QVERIFY(wall.add(itsVnc, u"its own"_s).ok());
        QVERIFY(wall.remove(pikvmId).ok());
        QVERIFY(!settings.remembered().kvmsHeldForATwin.contains(id));
        QVERIFY(!settings.remembered().kvmsHeldForATwinShown.contains(id));
    }

    void aKvmTakenOffTheWallHasWhatWasKeptOfItsSignInsCleared()
    {
        // a9: its wrong-password counts and their waits go with it, whoever signed in and with whatever password (in
        // memory, and in the file kept beside the settings at its next writing: test_pacing_file); another's stay.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::DriverPaces paces = quickDrivers();
        auto pacing = std::make_shared<core::SignInPacing>();
        paces.kvmd.pacing = pacing;
        paces.jetkvm.pacing = pacing;
        LocalWall wall(settings, secrets, paces);
        const MadeUpKvm kvm;
        const QString id = wall.add(at(kvm), u"secret"_s).value();
        const QUrl address(wall.kvms().constFirst().address);
        const core::SignInPacing::Mark refused = core::SignInPacing::what(u"login", address, u"admin"_s, u"wrong"_s);
        const core::SignInPacing::Mark older = core::SignInPacing::what(u"login", address, u"root"_s, u"older"_s);
        const core::SignInPacing::Mark elsewhere =
            core::SignInPacing::what(u"login", QUrl(u"https://192.0.2.30"_s), u"admin"_s, u"wrong"_s);
        for (const core::SignInPacing::Mark& mark : {refused, older, elsewhere}) {
            pacing->saidNo(mark, {});
        }
        QVERIFY(wall.remove(id).ok());
        QCOMPARE(pacing->times(refused), 0);
        QCOMPARE(pacing->times(older), 0);
        QCOMPARE(pacing->times(elsewhere), 1);
    }

    void aJetKvmOfTheWallIsKnownByTheFirstNumberItGives()
    {
        // J5: a JetKVM of the wall with no number kept (one from a file without it, one added before it was kept): its
        // driver takes the first one seen, at its first connection (a card's), and the wall writes it to the KVM's
        // record, for its next driver and the next start.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        core::Settings settings(file);
        MemorySecrets secrets;
        JetKvmByHand jet;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [](const QUrl&) { return std::optional<QUrl>(); };
        LocalWall wall(settings, secrets, paces);
        OwnKvm kvm;
        kvm.address = jet.address().toString();
        kvm.kind = u"jetkvm"_s;
        const QString id = wall.add(kvm, u"secret"_s).value();
        const QString its =
            u"jetkvm:"_s +
            QString::fromLatin1(QCryptographicHash::hash(jet.deviceId.toString().toUtf8(), QCryptographicHash::Sha256)
                                    .toHex()
                                    .first(32));
        QVERIFY2(QTest::qWaitFor(
                     [&] {
                         static_cast<void>(answerTo<core::Snapshot>(
                             [&](auto done) { wall.askSnapshot(id, 400, 1, {}, std::move(done)); }));
                         return wall.kvms().constFirst().number == its;
                     },
                     15000),
                 qPrintable(wall.kvms().constFirst().number));
        QTRY_COMPARE_WITH_TIMEOUT(core::Settings(file).remembered().kvms.value(0).number, its, 10000);
    }

    void aJetKvmOfTheWallThatIsAnotherNowIsOfferedNothing()
    {
        // J5: the number it is known by is handed to its driver; another JetKVM at its address is offered nothing, and
        // its card and its look say so. What is kept of it stays.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        JetKvmByHand jet;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [](const QUrl&) { return std::optional<QUrl>(); };
        LocalWall wall(settings, secrets, paces);
        OwnKvm kvm;
        kvm.address = jet.address().toString();
        kvm.kind = u"jetkvm"_s;
        kvm.number = u"jetkvm:0123456789abcdef0123456789abcdef"_s;
        const QString id = wall.add(kvm, u"secret"_s).value();
        QVERIFY(QTest::qWaitFor(
            [&] {
                const auto card =
                    answerTo<core::Snapshot>([&](auto done) { wall.askSnapshot(id, 400, 1, {}, std::move(done)); });
                return !card.ok() && card.error().code == "another_machine";
            },
            15000));
        QVERIFY2(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"another_machine"_s; }, 15000),
                 qPrintable(tileOf(statusOf(wall).value(id))));
        QCOMPARE(jet.lineAskings, 0);
        QCOMPARE(jet.offersHeard.size(), 0);
        QCOMPARE(wall.kvms().constFirst().number, kvm.number);
    }

    void aHoldIsLetGoOfWhereItsHttpsShowsNoOtherOfTheWall_data()
    {
        QTest::addColumn<bool>("listens"); // something answers there, showing another certificate; or nothing listens
        QTest::newRow("another certificate") << true;
        QTest::newRow("nothing listens") << false;
    }

    void aHoldIsLetGoOfWhereItsHttpsShowsNoOtherOfTheWall()
    {
        // From the second reading of the twins: held back, its HTTPS shows a certificate no other KVM of the wall is
        // known by, or nothing listens there: the other one is not there, and the hold is let go of. Its plain way
        // answers as a JetKVM: on the wall as one. And its driver asks its HTTPS once more at its first look, the
        // asking that let go of the hold notwithstanding.
        QFETCH(bool, listens);
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        JetKvmByHand plain;
        JetKvmByHand secure(tls("first"));
        const StandIn unwell(
            [](const Asked&) { return Answered(503, R"({"error":"Service Unavailable"})"_ba, "application/json"_ba); },
            tls("second"));
        const core::testing::NobodyThere nobody;
        bool held = true;
        const QUrl afterwards(listens ? unwell.address() : u"https://127.0.0.1:%1"_s.arg(nobody.port()));
        core::DriverPaces paces = quickDrivers();
        // (Room to be turned away: Windows tries a refused line again for a few seconds before it says so, and an
        // answer's quiet counts from the call. The program's own times give it that room.)
        paces.jetkvm.connectWithinMs = core::kvm::letInWithinMs;
        paces.jetkvm.quietMs = core::kvm::quietMs;
        paces.jetkvm.otherWay = [from = plain.address(), to = secure.address(), &held,
                                 afterwards](const QUrl& address) {
            return address == from ? std::optional<QUrl>(held ? to : afterwards) : std::nullopt;
        };
        LocalWall wall(settings, secrets, paces);
        OwnKvm other = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
        other.kind = u"jetkvm"_s;
        QVERIFY(wall.add(other, u"its own"_s).ok());
        LocalWall::FromAFile one;
        one.kvm.address = plain.address().toString();
        one.kvm.kind = u"jetkvm"_s;
        one.password = u"secret"_s;
        const QString id = wall.takeFromAFile({one}).constFirst().value();
        QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 15000));
        held = false;
        QVERIFY2(QTest::qWaitFor([&] { return statusOf(wall).value(id).state == u"online"_s; }, 15000),
                 qPrintable(tileOf(statusOf(wall).value(id))));
        QVERIFY(wall.wasAskedWhatItIs(id));
        if (listens) {
            // (The asking's question, and the driver's at its first look.)
            QTRY_VERIFY_WITH_TIMEOUT(unwell.count("/device/status") >= 2, 10000);
        }
    }

    void aJetKvmsViewerSignsInAnewOnlyOnceItsHttpsWasLookedAt()
    {
        // From the reading of 2g/2h (M1): the wall's JetKVM driver signs in for its viewer (a card that asks, a
        // window), and again where its session is refused. A plain JetKVM's HTTPS is looked at on every such sign-in
        // before its password goes: where it shows the certificate another KVM of the wall is known by, that one may be
        // what answers here now (an address handed out anew), and nothing is sent; the KVM is held back.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        JetKvmByHand plain;
        JetKvmByHand secure(tls("first"));
        const core::testing::NobodyThere nobody;
        bool twinThere = false;
        core::DriverPaces paces = quickDrivers();
        // (Its driver's own look at its other way comes at its first look and then not for ten minutes, whether it
        // answers or not: what finds the other one below is the sign-in's look, and nothing else. From the third
        // reading of the twins, L6.)
        paces.jetkvm.wayEveryMs = 600'000;
        paces.jetkvm.wayWhenDownMs = 600'000;
        paces.jetkvm.otherWay = [from = plain.address(), to = secure.address(),
                                 off = QUrl(u"https://127.0.0.1:%1"_s.arg(nobody.port())),
                                 &twinThere](const QUrl& address) {
            return address == from ? std::optional<QUrl>(twinThere ? to : off) : std::nullopt;
        };
        LocalWall wall(settings, secrets, paces);
        OwnKvm other = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
        other.kind = u"jetkvm"_s;
        QVERIFY(wall.add(other, u"its own"_s).ok());
        OwnKvm jet;
        jet.address = plain.address().toString();
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, u"secret"_s).value();
        // Its first look over (its other way asked then, where nothing answered), and nothing asked of the other one.
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QCOMPARE(secure.asked("/device/status"), 0);
        // Its address handed to the other one since it was added (its HTTPS shows that one's certificate), and nothing
        // looked there yet: its card asks, its driver is to sign in for its viewer. Its HTTPS is looked at on that very
        // sign-in, and its password goes nowhere. (Every later sign-in of its driver, a session refused among them,
        // goes the same road: test_jetkvm_device, itsHttpsIsLookedAtBeforeEverySignInWhereThatIsAsked.)
        twinThere = true;
        const auto cardAsks = [&wall, &id] {
            wall.askSnapshot(id, 320, 0, {}, [](const base::Result<core::Snapshot>&) {});
        };
        QElapsedTimer watch;
        watch.start();
        while (watch.elapsed() < 3000) {
            cardAsks();
            QTest::qWait(100);
        }
        QCOMPARE(plain.signIns, 0);
        QCOMPARE(secure.signIns, 0);
        // (Held by that look: nothing else asked its HTTPS before the hold, and the card's asking says nothing of it.
        // Once held, the wall asks it again at its own askings.)
        QVERIFY(secure.asked("/device/status") >= 1);
        QVERIFY(!wall.wasAskedWhatItIs(id));
        QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 15000));
        QCOMPARE(plain.signIns, 0);
    }

    void aShowHereIsAnsweredAndTheKvmNotBusyWhereItIsHeldBackMeanwhile()
    {
        // From the reading of 2g/2h (M2): "Show here" waits for its connection (here: a signalling line taken and never
        // answered); a look meanwhile finds its HTTPS showing another KVM of the wall: held back, its driver let go of.
        // The press is answered once, in the wall's words for why (not left to the driver), and the KVM is busy no
        // more: it can be taken off.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        JetKvmByHand plain;
        plain.linesSayNothing = true;
        JetKvmByHand secure(tls("first"));
        const core::testing::NobodyThere nobody;
        bool twinThere = false;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.wayEveryMs = 300;
        paces.jetkvm.otherWay = [from = plain.address(), to = secure.address(),
                                 off = QUrl(u"https://127.0.0.1:%1"_s.arg(nobody.port())),
                                 &twinThere](const QUrl& address) {
            return address == from ? std::optional<QUrl>(twinThere ? to : off) : std::nullopt;
        };
        LocalWall wall(settings, secrets, paces);
        OwnKvm other = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
        other.kind = u"jetkvm"_s;
        QVERIFY(wall.add(other, u"its own"_s).ok());
        OwnKvm jet;
        jet.address = plain.address().toString();
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, u"secret"_s).value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        QList<base::Result<core::Done>> told;
        wall.act(id, core::Action::plain(u"resume"_s),
                 [&told](base::Result<core::Done> what) { told.append(std::move(what)); });
        QTRY_VERIFY_WITH_TIMEOUT(plain.lineAskings >= 1, 15000);
        QVERIFY(told.isEmpty());
        twinThere = true;
        QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 15000));
        QTRY_COMPARE_WITH_TIMEOUT(told.size(), 1, 5000);
        QCOMPARE(codeOf(told.constFirst()), std::string("same_device"));
        QTest::qWait(300);
        QCOMPARE(told.size(), 1);
        QVERIFY(wall.remove(id).ok());
    }

    void aJetKvmsDriverHoldsItBackWhereItsHttpsShowsAnotherOfTheWallAnsweringOtherwise()
    {
        // From the second reading of the twins (MEDIUM, the driver's road): a JetKVM of the wall over plain HTTP, with
        // its password; its driver asks its HTTPS, which answers 503 showing the certificate another KVM of the wall is
        // known by. What answers its plain way may be that other one too: held back, its driver one with no password.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        JetKvmByHand plain;
        const StandIn secure(
            [](const Asked&) { return Answered(503, R"({"error":"Service Unavailable"})"_ba, "application/json"_ba); },
            tls("first"));
        const core::testing::NobodyThere nobody;
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.wayEveryMs = 300;
        paces.jetkvm.otherWay = [from = plain.address(), to = QUrl(secure.address())](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        LocalWall wall(settings, secrets, paces);
        OwnKvm other = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first"));
        other.kind = u"jetkvm"_s;
        QVERIFY(wall.add(other, u"its own"_s).ok());
        OwnKvm jet;
        jet.address = plain.address().toString();
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, u"secret"_s).value();
        int readsOfIt = 0;
        secrets.onRead = [&readsOfIt, secret = LocalWall::secretOf(id)](const QString& name) {
            readsOfIt += name == secret ? 1 : 0;
        };
        QVERIFY(QTest::qWaitFor([&] { return statusOf(wall).value(id).errorCode == u"same_device"_s; }, 15000));
        QVERIFY(!wall.wasAskedWhatItIs(id));
        QElapsedTimer watch;
        watch.start();
        while (watch.elapsed() < 3000) {
            QCOMPARE(statusOf(wall).value(id).errorCode, u"same_device"_s);
            QTest::qWait(100);
        }
        secrets.onRead = nullptr;
        QCOMPARE(readsOfIt, 0);
        QCOMPARE(plain.signIns, 0);
        QCOMPARE(codeOf(wall.signerIn(id, plain.address(), u"admin"_s, quickDrivers())), std::string("not_asked_yet"));
        QCOMPARE(statusOf(wall).value(id).errorCode, u"same_device"_s);
        QVERIFY(!wall.wasAskedWhatItIs(id));
        QCOMPARE(plain.signIns, 0);
    }

    void aKeptPasswordIsNotSignedInWithOntoTheHttpsOfAnotherOfTheWall()
    {
        // From the reading of the twins (L2): signerIn's one exception, onto a JetKVM's own HTTPS, is not made onto
        // what shows the certificate another KVM of the wall is known by. (Nothing is asked of these.)
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        OwnKvm other = knownAt(u"https://192.0.2.9"_s, sha256Of("first"));
        other.kind = u"jetkvm"_s;
        other.name = u"The other"_s;
        QVERIFY(wall.add(other, u"its own"_s).ok());
        OwnKvm jet;
        jet.address = u"http://192.0.2.5"_s;
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, u"secret"_s).value();
        core::KvmProbe::Found there;
        there.kind = core::KvmProbe::Kind::JetKvm;
        there.shown = sha256Of("first");
        const auto signer = wall.signerIn(id, QUrl(u"https://192.0.2.5"_s), u"admin"_s, quickDrivers(), there);
        QCOMPARE(codeOf(signer), std::string("same_device"));
        there.shown = sha256Of("second");
        QVERIFY(wall.signerIn(id, QUrl(u"https://192.0.2.5"_s), u"admin"_s, quickDrivers(), there).ok());
    }

    void theOneExceptionIsNotMadeOntoAKvmOfTheWallThatGivesItsNumber()
    {
        // From the reading of the twins (L4): the number half of change()'s twin check, with its one exception.
        // Two cards of one JetKVM, as a file of an earlier build could hold them.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const QString n = u"jetkvm:0123456789abcdef0123456789abcdef"_s;
        OwnKvm other;
        other.address = u"http://192.0.2.9"_s;
        other.kind = u"jetkvm"_s;
        other.name = u"The other"_s;
        other.number = n;
        QVERIFY(wall.add(other, u"its own"_s).ok());
        OwnKvm jet;
        jet.address = u"http://192.0.2.5"_s;
        jet.kind = u"jetkvm"_s;
        jet.number = n;
        const QString id = wall.add(jet, u"secret"_s).value();
        core::KvmProbe::Found there;
        there.kind = core::KvmProbe::Kind::JetKvm;
        there.shown = sha256Of("second");
        const std::optional<OwnKvm> onto = LocalWall::ontoHttps(wall.kvms().at(1), there, core::kvm::otherWayOf);
        if (!onto) {
            QFAIL("It was not taken onto HTTPS.");
        }
        const base::Result<void> changed = wall.change(id, *onto, std::nullopt, there);
        QCOMPARE(codeOf(changed), std::string("same_device"));
        QVERIFY(LocalWall::saysItIsTheSame(changed.error()));
        QCOMPARE(wall.kvms().at(1).address, u"http://192.0.2.5"_s);
    }

    void ofAFilesKvmsThatGiveOneNumberTheFirstIsTakenAndTheOtherKeptBesideItWhereTheFileSaysSo()
    {
        // From the reading of the twins (L4, L3): between the rows of one file, by the number; and the web's keep_both,
        // which a file carries for one that somebody said is to stay beside its twin.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const QString n = u"jetkvm:0123456789abcdef0123456789abcdef"_s;
        const auto jetAt = [&n](const QString& address, bool keptBeside) {
            LocalWall::FromAFile one;
            one.kvm.address = address;
            one.kvm.kind = u"jetkvm"_s;
            one.kvm.number = n;
            one.kvm.keptBesideItsTwin = keptBeside;
            return one;
        };
        const QList<base::Result<QString>> took =
            wall.takeFromAFile({jetAt(u"http://192.0.2.5"_s, false), jetAt(u"http://192.0.2.6"_s, false),
                                jetAt(u"http://192.0.2.7"_s, true)});
        QVERIFY(took.at(0).ok());
        QCOMPARE(codeOf(took.at(1)), std::string("same_device"));
        QVERIFY(LocalWall::saysItIsTheSame(took.at(1).error()));
        QVERIFY(took.at(2).ok());
        QCOMPARE(wall.kvms().size(), 2);
        QVERIFY(wall.kvms().at(1).keptBesideItsTwin);
        // Kept so from one run to the next.
        QTRY_VERIFY_WITH_TIMEOUT(settings.writings() >= 1, 10000);
        const core::Settings again(folder.filePath(u"settings.json"_s));
        QCOMPARE(again.remembered().kvms.size(), 2);
        QVERIFY(!again.remembered().kvms.at(0).keptBesideItsTwin);
        QVERIFY(again.remembered().kvms.at(1).keptBesideItsTwin);
        // A certificate makes two one whatever is kept beside what.
        OwnKvm one = knownAt(u"https://192.0.2.10"_s, sha256Of("first"));
        one.kind = u"jetkvm"_s;
        OwnKvm keptBeside = knownAt(u"https://192.0.2.11"_s, sha256Of("first"));
        keptBeside.kind = u"jetkvm"_s;
        keptBeside.keptBesideItsTwin = true;
        QVERIFY(LocalWall::twinOf({one}, keptBeside).has_value());
        OwnKvm byNumber;
        byNumber.number = n;
        OwnKvm byNumberKept = byNumber;
        byNumberKept.keptBesideItsTwin = true;
        QVERIFY(LocalWall::twinOf({byNumber}, byNumber).has_value());
        QVERIFY(!LocalWall::twinOf({byNumber}, byNumberKept).has_value());
        QVERIFY(!LocalWall::twinOf({byNumberKept}, byNumber).has_value());
    }

    void theAskingOfAPlainJetKvmAsksItsHttpsAtTheWaysPace()
    {
        // From the reading (L2): a JetKVM from a file that stays off is asked its HTTPS at its first asking,
        // and then no more often than wayWhenDownMs, however often its plain way is asked again.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        const core::testing::NobodyThere nobody;
        const StandIn router(
            [](const Asked&) { return Answered(200, R"({"model":"router"})"_ba, "application/json"_ba); },
            tls("second"));
        const QUrl plain(u"http://127.0.0.1:%1"_s.arg(nobody.port()));
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [plain, to = QUrl(router.address())](const QUrl& address) {
            return address == plain ? std::optional<QUrl>(to) : std::nullopt;
        };
        LocalWall wall(settings, secrets, paces);
        LocalWall::FromAFile one;
        one.kvm.address = plain.toString();
        one.kvm.kind = u"jetkvm"_s;
        one.password = u"secret"_s;
        const QString id = wall.takeFromAFile({one}).constFirst().value();
        QElapsedTimer watch;
        watch.start();
        while (watch.elapsed() < 6000) {
            statusOf(wall);
            QTest::qWait(100);
        }
        QCOMPARE(router.asked.size(), 1);
        QVERIFY(!wall.wasAskedWhatItIs(id));
    }

    void aDriverMadeAtTheWallsAskingDoesNotAskItsHttpsAgainAtOnce()
    {
        // From the reading (L2): the asking asked its HTTPS a moment ago; the driver it makes for it does not ask
        // again at its first look, but at its own pace.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        JetKvmByHand plain;
        const StandIn router(
            [](const Asked&) { return Answered(200, R"({"model":"router"})"_ba, "application/json"_ba); },
            tls("second"));
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from = plain.address(), to = QUrl(router.address())](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        LocalWall wall(settings, secrets, paces);
        LocalWall::FromAFile one;
        one.kvm.address = plain.address().toString();
        one.kvm.kind = u"jetkvm"_s;
        one.password = u"secret"_s;
        const QString id = wall.takeFromAFile({one}).constFirst().value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        for (int look = 0; look < 4; ++look) {
            QTest::qWait(quick().freshMs + 50);
            statusOf(wall);
        }
        QCOMPARE(router.asked.size(), 1);
    }

    void aJetKvmFromAFileWhoseMoveFailsIsNotAskedForIt()
    {
        // From the reading (L3): its HTTPS answers as a JetKVM, and it is not moved there (another KVM of the wall
        // is at that place); its plain way answers as a kvmd. It is not asked: its kept password goes nowhere.
        // The KVM at that place is known by another certificate than the one its HTTPS shows now, so the place
        // alone refuses the move (not the twin rule, which a test of its own holds).
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        const MadeUpKvm kvmd;
        JetKvmByHand secure(tls("first"));
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from = QUrl(kvmd.stand->address()), to = secure.address()](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        LocalWall wall(settings, secrets, paces);
        OwnKvm there = knownAt(secure.address().toString(), sha256Of("second"));
        there.kind = u"jetkvm"_s;
        QVERIFY(wall.add(there, u"its own"_s).ok());
        LocalWall::FromAFile one;
        one.kvm.address = kvmd.stand->address();
        one.kvm.kind = u"jetkvm"_s;
        one.password = u"secret"_s;
        const QString id = wall.takeFromAFile({one}).constFirst().value();
        const core::Status status = settled(wall, id);
        QCOMPARE(status.errorCode, u"other_family"_s);
        QVERIFY(!wall.wasAskedWhatItIs(id));
        QCOMPARE(codeOf(wall.signerIn(id, QUrl(kvmd.stand->address()), u"admin"_s, quickDrivers())),
                 std::string("not_asked_yet"));
        QCOMPARE(kvmd.signIns, 0);
    }

    void aJetKvmIsFollowedOnlyFromWhereItIsToItsOwnHttpsAsItIsNow()
    {
        // From the reading (L3): an offer waits a turn of the loop; meanwhile the KVM may have been moved. It is
        // followed only where it is still at the address offered from, and onto the HTTPS of where it is now.
        class Following : public LocalWall {
        public:
            using LocalWall::followOntoHttps;
            using LocalWall::LocalWall;
        };
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        Following wall(settings, secrets, quickDrivers());
        OwnKvm jet;
        jet.address = u"http://192.0.2.5"_s;
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, u"secret"_s).value();
        OwnKvm moved = wall.kvms().constFirst();
        moved.address = u"http://192.0.2.6"_s;
        QVERIFY(wall.change(id, moved, u"secret"_s).ok());
        core::KvmProbe::Found found;
        found.kind = core::KvmProbe::Kind::JetKvm;
        found.shown = sha256Of("first");
        // Offered from where it was, at the HTTPS of where it is now: not followed.
        QVERIFY(!movedBy(wall.followOntoHttps(id, QUrl(u"http://192.0.2.5"_s), QUrl(u"https://192.0.2.6"_s), found)));
        // Offered from where it is, at the HTTPS of where it was: not followed.
        QVERIFY(!movedBy(wall.followOntoHttps(id, QUrl(u"http://192.0.2.6"_s), QUrl(u"https://192.0.2.5"_s), found)));
        QCOMPARE(wall.kvms().constFirst().address, u"http://192.0.2.6"_s);
        QVERIFY(!wall.kvms().constFirst().knownByCertificate);
        // From where it is, onto its own HTTPS: followed.
        QVERIFY(movedBy(wall.followOntoHttps(id, QUrl(u"http://192.0.2.6"_s), QUrl(u"https://192.0.2.6"_s), found)));
        QCOMPARE(wall.kvms().constFirst().address, u"https://192.0.2.6"_s);
        QCOMPARE(wall.kvms().constFirst().certificate, sha256Of("first"));
    }

    void aJetKvmIsNotFollowedOntoAnotherOfTheWallThatWindowsVouchesForThere()
    {
        // From the third reading of the twins (L5): its HTTPS shows the certificate another KVM of the wall is known
        // by, and Windows trusts that certificate there, so that it would be known there by Windows' word and not by
        // that certificate. What shows it is that other one all the same (it has the key to it): not followed there,
        // and the wall hands out no sign-in with its kept password for there either.
        class Following : public LocalWall {
        public:
            using LocalWall::followOntoHttps;
            using LocalWall::LocalWall;
        };
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        const core::testing::NobodyThere plainWay;
        const core::testing::NobodyThere httpsWay;
        const core::testing::NobodyThere otherPlace;
        const QUrl from(u"http://127.0.0.1:%1"_s.arg(plainWay.port()));
        const QUrl to(u"https://127.0.0.1:%1"_s.arg(httpsWay.port()));
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from, to](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        Following wall(settings, secrets, paces);
        OwnKvm other = knownAt(u"https://127.0.0.1:%1"_s.arg(otherPlace.port()), sha256Of("first"));
        other.kind = u"jetkvm"_s;
        other.name = u"The other"_s;
        QVERIFY(wall.add(other, u"its own"_s).ok());
        OwnKvm jet;
        jet.address = from.toString();
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, u"secret"_s).value();
        core::KvmProbe::Found found;
        found.kind = core::KvmProbe::Kind::JetKvm;
        found.shown = sha256Of("first");
        found.trustedByWindows = true;
        QCOMPARE(codeOf(wall.followOntoHttps(id, from, to, found)), std::string("same_device"));
        QCOMPARE(wall.kvms().at(1).address, from.toString());
        QVERIFY(!wall.followedOntoHttps(id));
        QCOMPARE(codeOf(wall.signerIn(id, to, u"admin"_s, paces, found)), std::string("same_device"));
        // Nor saved there by change() with that exception: the wall's own look, the last that is asked.
        const std::optional<OwnKvm> onto = LocalWall::ontoHttps(wall.kvms().at(1), found, paces.jetkvm.otherWay);
        if (!onto) {
            QFAIL("Its own HTTPS was not where the seam has it.");
        }
        QVERIFY(!onto->knownByCertificate);
        QCOMPARE(codeOf(wall.change(id, *onto, std::nullopt, found)), std::string("same_device"));
        QCOMPARE(wall.kvms().at(1).address, from.toString());
    }

    // The eighth re-check of the outside review of 0.2.1, y2.1: a JetKVM that runs without a password over plain
    // HTTP, where the store holds a record saved for its HTTPS (a settings backup put back, of a setup of it there):
    // it is not followed there by itself, nor moved there by change() with that exception, as that record would be its
    // password from then on, and what answers there may be another JetKVM put in its place. Its password is typed for
    // that move. (Planted: the follow takes the record, red at the follow.) And N3 of that re-check: its details say
    // so, the wall saying by itself that they changed, and the follow is not tried again (the store not read) while it
    // is where it was and its secret what it was (before: nothing was said, and every offer read the store again).
    void aJetKvmIsNotFollowedOntoHttpsWhereARecordKeptForThereWouldBeItsPassword()
    {
        class Following : public LocalWall {
        public:
            using LocalWall::followOntoHttps;
            using LocalWall::LocalWall;
        };
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        const core::testing::NobodyThere plainWay;
        const core::testing::NobodyThere httpsWay;
        const QUrl from(u"http://127.0.0.1:%1"_s.arg(plainWay.port()));
        const QUrl to(u"https://127.0.0.1:%1"_s.arg(httpsWay.port()));
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from, to](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        Following wall(settings, secrets, paces);
        OwnKvm jet;
        jet.address = from.toString();
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, QString()).value();
        QVERIFY(!wall.marksAPasswordFor(id));
        const QByteArray dormant = savedFor("dormant", to.toString(), sha256Of("first"));
        secrets.all.insert(LocalWall::secretOf(id), dormant);
        core::KvmProbe::Found found;
        found.kind = core::KvmProbe::Kind::JetKvm;
        found.shown = sha256Of("first");
        QVERIFY(wallOf(wall).machines.constFirst().note.isEmpty());
        const QSignalSpy changed(&wall, &LocalWall::changed);
        QVERIFY(!movedBy(wall.followOntoHttps(id, from, to, found)));
        QCOMPARE(wall.kvms().constFirst().address, from.toString());
        QVERIFY(!wall.followedOntoHttps(id));
        QVERIFY(!wall.marksAPasswordFor(id));
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), dormant);
        const QString said = u"It answers over HTTPS too (%1), and was not moved there by itself: a password kept from "
                             u"before for there would go with it. Type its password to move it."_s.arg(to.toString());
        QCOMPARE(wallOf(wall).machines.constFirst().note, said);
        QTRY_VERIFY(changed.count() >= 1);
        // Offered again: not tried again, the store not read.
        const int reads = secrets.reads;
        QVERIFY(!movedBy(wall.followOntoHttps(id, from, to, found)));
        QCOMPARE(secrets.reads, reads);
        QCOMPARE(wallOf(wall).machines.constFirst().note, said);
        const std::optional<OwnKvm> onto = LocalWall::ontoHttps(wall.kvms().constFirst(), found, paces.jetkvm.otherWay);
        if (!onto) {
            QFAIL("Its own HTTPS was not where the seam has it.");
        }
        QCOMPARE(codeOf(wall.change(id, *onto, std::nullopt, found)), std::string("password_needed"));
        QCOMPARE(wall.kvms().constFirst().address, from.toString());
        QVERIFY(!wall.marksAPasswordFor(id));
        // With its password typed, it goes there, and its details say nothing more of it.
        QVERIFY(wall.change(id, *onto, u"typed"_s, found).ok());
        QCOMPARE(wall.kvms().constFirst().address, to.toString());
        QVERIFY(wall.marksAPasswordFor(id));
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("typed", to.toString(), sha256Of("first")));
        QVERIFY(wallOf(wall).machines.constFirst().note.isEmpty());
    }

    void aJetKvmNotFollowedOntoHttpsIsFollowedWhereItsHttpsShowsAnotherCertificate_data()
    {
        QTest::addColumn<QByteArray>("shownThen");
        QTest::addColumn<bool>("trustedThen");
        QTest::newRow("its certificate renewed there") << sha256Of("second") << false;
        QTest::newRow("its certificate trusted by Windows there") << sha256Of("first") << true;
    }

    // The outside review of 0.3.0, part B, z2.5: ...and where its HTTPS shows another certificate by the next offer
    // (renewed there), or one Windows trusts there by then, the record kept for there, pinned to the certificate
    // before, is no password of what answers there now: the follow is tried again, it goes there with no password, and
    // its details say no more that it was not moved. (Red before: it was not tried again while it was where it was and
    // its secret what it was, whatever its HTTPS showed, and its card asked for a password it does not have.)
    void aJetKvmNotFollowedOntoHttpsIsFollowedWhereItsHttpsShowsAnotherCertificate()
    {
        QFETCH(const QByteArray, shownThen);
        QFETCH(const bool, trustedThen);
        class Following : public LocalWall {
        public:
            using LocalWall::followOntoHttps;
            using LocalWall::LocalWall;
        };
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        const core::testing::NobodyThere plainWay;
        const core::testing::NobodyThere httpsWay;
        const QUrl from(u"http://127.0.0.1:%1"_s.arg(plainWay.port()));
        const QUrl to(u"https://127.0.0.1:%1"_s.arg(httpsWay.port()));
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from, to](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        Following wall(settings, secrets, paces);
        OwnKvm jet;
        jet.address = from.toString();
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, QString()).value();
        secrets.all.insert(LocalWall::secretOf(id), savedFor("dormant", to.toString(), sha256Of("first")));
        core::KvmProbe::Found found;
        found.kind = core::KvmProbe::Kind::JetKvm;
        found.shown = sha256Of("first");
        QVERIFY(!movedBy(wall.followOntoHttps(id, from, to, found)));
        QVERIFY(wallOf(wall).machines.constFirst().note.startsWith(u"It answers over HTTPS too"_s));
        found.shown = shownThen;
        found.trustedByWindows = trustedThen;
        QVERIFY2(movedBy(wall.followOntoHttps(id, from, to, found)),
                 "not followed onto its HTTPS where the record kept for there is no password of what answers now");
        QCOMPARE(wall.kvms().constFirst().address, to.toString());
        QCOMPARE(wall.kvms().constFirst().knownByCertificate, !trustedThen);
        QCOMPARE(wall.kvms().constFirst().certificate, trustedThen ? QByteArray() : shownThen);
        QVERIFY(!wall.marksAPasswordFor(id));
        const QString said =
            trustedThen ? u"Over HTTPS now, on Windows' word for its certificate"_s
                        : u"Over HTTPS now, known by its certificate %1"_s.arg(core::kvm::fingerprint(shownThen));
        QCOMPARE(wallOf(wall).machines.constFirst().note, said);
    }

    // The outside review of 0.3.0, part B, z2.8: y2.1's own case, a record kept for its HTTPS on Windows' word (its
    // lines say "none"), and an HTTPS whose certificate Windows trusts: not followed there by itself either, the store
    // as it was, and not tried again. (A guard: it held before. Planted: the rule held to a pinned destination alone,
    // red here.)
    void aJetKvmIsNotFollowedOntoHttpsWindowsTrustsWhereARecordKeptForThereWouldBeItsPassword()
    {
        class Following : public LocalWall {
        public:
            using LocalWall::followOntoHttps;
            using LocalWall::LocalWall;
        };
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        const core::testing::NobodyThere plainWay;
        const core::testing::NobodyThere httpsWay;
        const QUrl from(u"http://127.0.0.1:%1"_s.arg(plainWay.port()));
        const QUrl to(u"https://127.0.0.1:%1"_s.arg(httpsWay.port()));
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from, to](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        Following wall(settings, secrets, paces);
        OwnKvm jet;
        jet.address = from.toString();
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, QString()).value();
        const QByteArray dormant = savedFor("dormant", to.toString());
        secrets.all.insert(LocalWall::secretOf(id), dormant);
        core::KvmProbe::Found found;
        found.kind = core::KvmProbe::Kind::JetKvm;
        found.shown = sha256Of("first");
        found.trustedByWindows = true;
        QVERIFY2(!movedBy(wall.followOntoHttps(id, from, to, found)),
                 "followed onto its HTTPS, where the record kept for there would be its password");
        QCOMPARE(wall.kvms().constFirst().address, from.toString());
        QVERIFY(!wall.followedOntoHttps(id));
        QVERIFY(!wall.marksAPasswordFor(id));
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), dormant);
        QVERIFY(wallOf(wall).machines.constFirst().note.startsWith(u"It answers over HTTPS too"_s));
        const int reads = secrets.reads;
        QVERIFY(!movedBy(wall.followOntoHttps(id, from, to, found)));
        QCOMPARE(secrets.reads, reads);
    }

    // ...and the other way out of that hold, alone: its password typed at its plain address (its secret another), and
    // no move with it. Its details say no more that it was not moved, and the next offer is tried again: the password
    // typed goes there with it. (A guard: the y2.1 case changed address and password in one. Planted: the hold kept
    // whatever was written, red here.)
    void aJetKvmNotFollowedOntoHttpsIsTriedAgainOnceItsPasswordIsTypedWhereItIs()
    {
        class Following : public LocalWall {
        public:
            using LocalWall::followOntoHttps;
            using LocalWall::LocalWall;
        };
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        const core::testing::NobodyThere plainWay;
        const core::testing::NobodyThere httpsWay;
        const QUrl from(u"http://127.0.0.1:%1"_s.arg(plainWay.port()));
        const QUrl to(u"https://127.0.0.1:%1"_s.arg(httpsWay.port()));
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from, to](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        Following wall(settings, secrets, paces);
        OwnKvm jet;
        jet.address = from.toString();
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, QString()).value();
        secrets.all.insert(LocalWall::secretOf(id), savedFor("dormant", to.toString(), sha256Of("first")));
        core::KvmProbe::Found found;
        found.kind = core::KvmProbe::Kind::JetKvm;
        found.shown = sha256Of("first");
        QVERIFY(!movedBy(wall.followOntoHttps(id, from, to, found)));
        QVERIFY(wallOf(wall).machines.constFirst().note.startsWith(u"It answers over HTTPS too"_s));
        QVERIFY(wall.change(id, wall.kvms().constFirst(), u"typed"_s).ok());
        QCOMPARE(wall.kvms().constFirst().address, from.toString());
        QVERIFY(wallOf(wall).machines.constFirst().note.isEmpty());
        QVERIFY2(movedBy(wall.followOntoHttps(id, from, to, found)),
                 "not tried again once its secret was another, where it was");
        QCOMPARE(wall.kvms().constFirst().address, to.toString());
        QVERIFY(wall.marksAPasswordFor(id));
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("typed", to.toString(), sha256Of("first")));
    }

    void overHttpsNowIsSaidUntilItWasSeenAlsoAfterAStart()
    {
        // From the reading (L5): its details say it was moved onto HTTPS until whoever sits here has seen them,
        // whether or not the program was started anew in between.
        class Following : public LocalWall {
        public:
            using LocalWall::followOntoHttps;
            using LocalWall::LocalWall;
        };
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        QString id;
        const QString said =
            u"Over HTTPS now, known by its certificate %1"_s.arg(core::kvm::fingerprint(sha256Of("first")));
        {
            core::Settings settings(file);
            Following wall(settings, secrets, quickDrivers());
            OwnKvm jet;
            jet.address = u"http://192.0.2.5"_s;
            jet.kind = u"jetkvm"_s;
            id = wall.add(jet, u"secret"_s).value();
            core::KvmProbe::Found found;
            found.kind = core::KvmProbe::Kind::JetKvm;
            found.shown = sha256Of("first");
            QVERIFY(
                movedBy(wall.followOntoHttps(id, QUrl(u"http://192.0.2.5"_s), QUrl(u"https://192.0.2.5"_s), found)));
            QCOMPARE(wallOf(wall).machines.constFirst().note, said);
            QTRY_VERIFY_WITH_TIMEOUT(settings.writings() >= 2, 10000);
        }
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quickDrivers());
        QVERIFY(wall.followedOntoHttps(id));
        QCOMPARE(wallOf(wall).machines.constFirst().note, said);
        const QSignalSpy changed(&wall, &LocalWall::changed);
        wall.sawNote(id);
        QVERIFY(!wall.followedOntoHttps(id));
        QVERIFY(wallOf(wall).machines.constFirst().note.isEmpty());
        QCOMPARE(changed.count(), 1);
        wall.sawNote(id);
        QCOMPARE(changed.count(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!core::Settings(file).remembered().kvmsFollowedOntoHttps.contains(id), 10000);
    }

    void aJetKvmFromAFileOverPlainHttpThatOffersHttpsIsFollowedAtItsAsking()
    {
        // Its asking asks its HTTPS beside the three questions, and a JetKVM there is followed before any
        // driver has its password: that answer is the asking (design 3.5). Nothing but the questions went the
        // plain way.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        JetKvmByHand plain;
        JetKvmByHand secure(tls("first"));
        core::DriverPaces paces = quickDrivers();
        paces.jetkvm.otherWay = [from = plain.address(), to = secure.address()](const QUrl& address) {
            return address == from ? std::optional<QUrl>(to) : std::nullopt;
        };
        LocalWall wall(settings, secrets, paces);
        LocalWall::FromAFile one;
        one.kvm.address = plain.address().toString();
        one.kvm.kind = u"jetkvm"_s;
        one.password = u"secret"_s;
        const QString id = wall.takeFromAFile({one}).constFirst().value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        const OwnKvm now = wall.kvms().constFirst();
        QCOMPARE(now.address, secure.address().toString());
        QCOMPARE(now.certificate, sha256Of("first"));
        QVERIFY(wall.wasAskedWhatItIs(id));
        QVERIFY(wall.followedOntoHttps(id));
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)),
                 savedFor("secret", secure.address().toString(), sha256Of("first")));
        QVERIFY(heardOnlyTheQuestions(*plain.stand));
        QCOMPARE(plain.signIns, 0);
        QCOMPARE(secure.signIns, 0);
        for (const Asked& asked : std::as_const(secure.stand->asked)) {
            QCOMPARE(asked.path, QByteArray(jetKvmsQuestion));
            QVERIFY(asked.headers.value("cookie").isEmpty());
        }
    }

    // --- a JetKVM, the second family --------------------------------------------------------------

    void aJetKvmOfTheWallIsLookedAtByItsOwnDriverAndIsAskedNothingElseYet()
    {
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        JetKvmByHand jet;
        OwnKvm own;
        own.address = jet.address().toString();
        own.name = u"Small one"_s;
        own.kind = u"jetkvm"_s;
        const base::Result<QString> added = wall.add(own, u"secret"_s);
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        const QString& id = added.value();
        QCOMPARE(wallOf(wall).machines.constFirst().kind, u"jetkvm"_s);
        // Looked at as a JetKVM is: its status, which anybody may ask, and nothing else. Never as a
        // kvmd, and with no sign-in for it.
        const core::Status status = settled(wall, id);
        QCOMPARE(status.state, u"online"_s);
        QCOMPARE(status.model, u"JetKVM"_s);
        QVERIFY(!jet.stand->asked.isEmpty());
        for (const Asked& one : std::as_const(jet.stand->asked)) {
            QCOMPARE(one.path, QByteArray(jetKvmsQuestion));
            QVERIFY(one.headers.value("cookie").isEmpty());
        }
        QCOMPARE(jet.signIns, 0);
        // What a JetKVM cannot do is refused there, and nothing goes to it. (What it does goes over its connection,
        // test_jetkvm_actions.cpp; its picture is its one viewer's since M6 2g, which a card that asks connects:
        // aJetKvmThatSteppedAsideStaysAside...)
        const qsizetype heard = jet.stand->asked.size();
        QCOMPARE(doneBy(wall, id, core::Action::plain(u"locate_on"_s)).error().code, std::string("invalid"));
        QCOMPARE(jet.stand->asked.size(), heard);
        QCOMPARE(jet.signIns, 0);
        // What may have been done is a JetKVM's word: what got no answer in time may, what found its line
        // gone was not sent.
        QVERIFY(wall.mayHaveBeenDone(id, base::Error{"timeout", ""}));
        QVERIFY(!wall.mayHaveBeenDone(id, base::Error{"dropped", ""}));
        QVERIFY(!wall.mayHaveBeenDone(id, base::Error{"action_unknown", ""}));
        // Of a machine that is not on the wall: yes where either family says yes.
        QVERIFY(wall.mayHaveBeenDone(u"nobody"_s, base::Error{"timeout", ""}));
        QVERIFY(wall.mayHaveBeenDone(u"nobody"_s, base::Error{"dropped", ""}));
        QVERIFY(wall.mayHaveBeenDone(u"nobody"_s, base::Error{"action_unknown", ""}));
    }

    // M6 2g (design 3.4): a JetKVM's card that asks has its picture over its one viewer. Another viewer takes it,
    // and the card says so; the KVM changed (its password typed again: a driver made anew) stays aside, the new
    // driver handed what the KVM's record keeps: no offer is made, until "Show here".
    void aJetKvmThatSteppedAsideStaysAsideAcrossANewDriver()
    {
        QVERIFY2(core::testing::JetKvmPeerByHand::filmIsThere(), core::testing::JetKvmPeerByHand::noFilm);
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        JetKvmByHand jet;
        JetKvmViewerByHand viewer{jet};
        OwnKvm own;
        own.address = jet.address().toString();
        own.name = u"Small one"_s;
        own.kind = u"jetkvm"_s;
        const base::Result<QString> added = wall.add(own, u"secret"_s);
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        const QString& id = added.value();
        QCOMPARE(settled(wall, id).state, u"online"_s);
        const auto card = [&wall, &id] {
            return answerTo<core::Snapshot>([&](auto done) { wall.askSnapshot(id, 320, 0, {}, std::move(done)); });
        };
        QTRY_VERIFY_WITH_TIMEOUT(card().ok(), 20000);
        viewer.handOver();
        QTRY_VERIFY_WITH_TIMEOUT(!card().ok() && card().error().code == "in_use", 10000);
        QTest::qWait(1500); // (the old connection is dropped by the JetKVM meanwhile)
        QVERIFY(wall.change(id, wall.kvms().constFirst(), u"secret"_s).ok());
        const qsizetype offers = jet.offersHeard.size();
        QTest::qWait(300);
        const base::Result<core::Snapshot> after = card();
        QVERIFY(!after.ok());
        QCOMPARE(after.error().code, std::string("in_use"));
        QCOMPARE(settled(wall, id).state, u"busy"_s);
        QTest::qWait(600);
        QCOMPARE(jet.offersHeard.size(), offers);
        // "Show here" takes it back.
        QVERIFY(doneBy(wall, id, core::Action::plain(u"resume"_s)).ok());
        QTRY_VERIFY_WITH_TIMEOUT(card().ok(), 20000);
        QCOMPARE(jet.offersHeard.size(), offers + 1);
    }

    void aJetKvmFromAFileHearsTheQuestionsAndNothingElseUntilItWasAsked()
    {
        // Its driver has no password until it was asked, and a JetKVM's driver asks as one that needs
        // none: so that it was not asked yet is all that keeps it from being looked at.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const StandIn page([](const Asked&) {
            return Answered(200, "<!doctype html><html><body><h1>Sign in</h1></body></html>"_ba, "text/html"_ba);
        });
        JetKvmByHand jet;
        LocalWall::FromAFile atAPage;
        atAPage.kvm.address = page.address();
        atAPage.kvm.kind = u"jetkvm"_s;
        atAPage.password = u"secret"_s;
        LocalWall::FromAFile atAJetKvm;
        atAJetKvm.kvm.address = jet.address().toString();
        atAJetKvm.kvm.kind = u"jetkvm"_s;
        atAJetKvm.password = u"secret"_s;
        const QList<base::Result<QString>> took = wall.takeFromAFile({atAPage, atAJetKvm});
        QCOMPARE(took.size(), 2);
        QVERIFY2(took.at(0).ok(), took.at(0).ok() ? "" : took.at(0).error().message.c_str());
        QVERIFY2(took.at(1).ok(), took.at(1).ok() ? "" : took.at(1).error().message.c_str());
        // What answers at the page's address is asked what it is, and is not one: its card says so, and
        // it heard the three questions, of each asking, and nothing more. Not its driver's look.
        const core::Status atPage = settled(wall, took.at(0).value());
        QCOMPARE(atPage.errorCode, u"not_a_kvm"_s);
        for (int asking = 0; asking < 3; ++asking) {
            statusOf(wall);
            QTest::qWait(50);
        }
        const int pageAskings = page.count(kvmdsQuestion);
        QVERIFY(pageAskings >= 1);
        QVERIFY(heardOnlyTheQuestions(page, pageAskings));
        QVERIFY(!wall.wasAskedWhatItIs(took.at(0).value()));
        // The JetKVM was asked, and is one: from then on its driver has its password, and looks at it,
        // which signs in nowhere.
        QCOMPARE(settled(wall, took.at(1).value()).state, u"online"_s);
        QVERIFY(wall.wasAskedWhatItIs(took.at(1).value()));
        QCOMPARE(jet.stand->count(kvmdsQuestion), 1);
        QCOMPARE(jet.stand->count(redfishsQuestion), 1);
        QVERIFY(jet.asked(jetKvmsQuestion) >= 2);
        QCOMPARE(jet.signIns, 0);
        QCOMPARE(jet.lineAskings, 0);
    }

    void aKvmWhereOneOfTheOtherFamilyAnswersIsNotTheOne()
    {
        // A KVM kept as a kvmd where a JetKVM answers, and one kept as a JetKVM where a kvmd answers:
        // each is said to be what it is not, and hears no password.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        JetKvmByHand jet;
        const MadeUpKvm kvmd;
        LocalWall::FromAFile kvmdAtAJetKvm;
        kvmdAtAJetKvm.kvm.address = jet.address().toString();
        kvmdAtAJetKvm.password = u"secret"_s;
        LocalWall::FromAFile jetKvmAtAKvmd;
        jetKvmAtAKvmd.kvm.address = kvmd.stand->address();
        jetKvmAtAKvmd.kvm.kind = u"jetkvm"_s;
        jetKvmAtAKvmd.password = u"secret"_s;
        const QList<base::Result<QString>> took = wall.takeFromAFile({kvmdAtAJetKvm, jetKvmAtAKvmd});
        QCOMPARE(took.size(), 2);
        QVERIFY2(took.at(0).ok(), took.at(0).ok() ? "" : took.at(0).error().message.c_str());
        QVERIFY2(took.at(1).ok(), took.at(1).ok() ? "" : took.at(1).error().message.c_str());
        const QString asKvmd = took.at(0).value();
        const QString asJetKvm = took.at(1).value();
        // (Said on its card, where adding the other is refused while this one stands at its address: so
        // this one is to be taken off first.)
        const QString saidOfKvmd = u"error [other_family] A JetKVM answers at this address, and this KVM is on the "
                                   "wall as a GL.iNet Comet / PiKVM. To have the JetKVM here, remove this KVM from "
                                   "the wall and add the JetKVM as a KVM of its own. No password was sent to it."_s;
        const QString saidOfJetKvm =
            u"error [other_family] A GL.iNet Comet / PiKVM answers at this address, and this KVM is on the wall as a "
            "JetKVM. To have the GL.iNet Comet / PiKVM here, remove this KVM from the wall and add the GL.iNet Comet / "
            "PiKVM as a KVM of its own. No password was sent to it."_s;
        QCOMPARE(tileOf(settled(wall, asKvmd)), saidOfKvmd);
        QCOMPARE(tileOf(settled(wall, asJetKvm)), saidOfJetKvm);
        QVERIFY(!wall.wasAskedWhatItIs(asKvmd));
        QVERIFY(!wall.wasAskedWhatItIs(asJetKvm));
        QVERIFY(heardOnlyTheQuestions(*jet.stand, jet.stand->count(kvmdsQuestion)));
        QVERIFY(heardOnlyTheQuestions(*kvmd.stand, kvmd.stand->count(kvmdsQuestion)));
        // Asked again later, as what is not the KVM is: the questions again, and still no password.
        QTest::qWait(quick().holdMs + 100);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                statusOf(wall);
                return jet.stand->count(kvmdsQuestion) >= 2 && kvmd.stand->count(kvmdsQuestion) >= 2;
            }(),
            10000);
        QCOMPARE(tileOf(statusOf(wall).value(asKvmd)), saidOfKvmd);
        QCOMPARE(tileOf(statusOf(wall).value(asJetKvm)), saidOfJetKvm);
        QVERIFY(heardOnlyTheQuestions(*jet.stand, jet.stand->count(kvmdsQuestion)));
        QVERIFY(heardOnlyTheQuestions(*kvmd.stand, kvmd.stand->count(kvmdsQuestion)));
        QCOMPARE(jet.signIns, 0);
        QCOMPARE(kvmd.signIns, 0);
    }

    void theAskingWaitsAsLongAsTheDriverOfEitherFamilyWould()
    {
        // A wall whose JetKVMs are given longer than its kvmds: the asking of what answers at a KVM's
        // address gives it the longer of the two (askingPace), so that a JetKVM its driver would reach is
        // not "something else" for answering slowly.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::DriverPaces paces = core::DriverPaces::alike(quick());
        paces.kvmd.connectWithinMs = 400;
        paces.kvmd.quietMs = 400;
        paces.kvmd.transferMs = 400;
        paces.jetkvm.quietMs = 4000;
        LocalWall wall(settings, secrets, paces);
        JetKvmByHand jet;
        jet.statusAfterMs = 1500;
        LocalWall::FromAFile one;
        one.kvm.address = jet.address().toString();
        one.kvm.kind = u"jetkvm"_s;
        one.password = u"secret"_s;
        const QList<base::Result<QString>> took = wall.takeFromAFile({one});
        QVERIFY2(took.constFirst().ok(), took.constFirst().ok() ? "" : took.constFirst().error().message.c_str());
        const QString& id = took.constFirst().value();
        QCOMPARE(tileOf(settled(wall, id)), u"online"_s);
        QVERIFY(wall.wasAskedWhatItIs(id));

        // And the other way round: a wall whose kvmds are given longer than its JetKVMs, and a kvmd slow to
        // say what it is.
        const QTemporaryDir otherFolder;
        core::Settings otherSettings(otherFolder.filePath(u"settings.json"_s));
        MemorySecrets otherSecrets;
        core::DriverPaces longer = core::DriverPaces::alike(quick());
        longer.jetkvm.connectWithinMs = 400;
        longer.jetkvm.quietMs = 400;
        longer.jetkvm.transferMs = 400;
        longer.kvmd.quietMs = 4000;
        LocalWall otherWall(otherSettings, otherSecrets, longer);
        MadeUpKvm kvm;
        Answered late = refusal(401, u"UnauthorizedError"_s);
        late.afterMs = 1500;
        kvm.first.insert("/api/auth/check"_ba, {late});
        LocalWall::FromAFile two;
        two.kvm.address = kvm.stand->address();
        two.kvm.kind = u"kvmd"_s;
        two.password = kvm.password;
        const QList<base::Result<QString>> tookToo = otherWall.takeFromAFile({two});
        QVERIFY2(tookToo.constFirst().ok(),
                 tookToo.constFirst().ok() ? "" : tookToo.constFirst().error().message.c_str());
        const QString& kvmdId = tookToo.constFirst().value();
        QCOMPARE(tileOf(settled(otherWall, kvmdId)), u"online"_s);
        QVERIFY(otherWall.wasAskedWhatItIs(kvmdId));
    }

    void aJetKvmOverPlainHttpIsTakenOntoHttpsOnlyAsItsOtherWayHasIt_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QString>("address");
        QTest::addColumn<int>("found"); // a Kind
        QTest::addColumn<bool>("refused");
        QTest::addColumn<bool>("trusted");     // Windows trusts what was shown there
        QTest::addColumn<QString>("otherWay"); // empty: kvm::otherWayOf's
        QTest::addColumn<QString>("onto");     // empty: none
        const int jetKvm = static_cast<int>(core::KvmProbe::Kind::JetKvm);
        QTest::newRow("a JetKVM over plain HTTP")
            << u"jetkvm"_s << u"http://192.0.2.5"_s << jetKvm << false << false << QString() << u"https://192.0.2.5"_s;
        QTest::newRow("known by Windows' word there")
            << u"jetkvm"_s << u"http://192.0.2.5"_s << jetKvm << false << true << QString() << u"https://192.0.2.5"_s;
        QTest::newRow("a kvmd") << u"kvmd"_s << u"http://192.0.2.5"_s << jetKvm << false << false << QString()
                                << QString();
        QTest::newRow("over HTTPS already")
            << u"jetkvm"_s << u"https://192.0.2.5"_s << jetKvm << false << false << QString() << QString();
        QTest::newRow("a port of its own")
            << u"jetkvm"_s << u"http://192.0.2.5:8080"_s << jetKvm << false << false << QString() << QString();
        QTest::newRow("an answer without isSetup")
            << u"jetkvm"_s << u"http://192.0.2.5"_s << static_cast<int>(core::KvmProbe::Kind::SomethingElse) << false
            << false << QString() << QString();
        QTest::newRow("a line that was refused")
            << u"jetkvm"_s << u"http://192.0.2.5"_s << jetKvm << true << false << QString() << QString();
        QTest::newRow("another host") << u"jetkvm"_s << u"http://192.0.2.5"_s << jetKvm << false << false
                                      << u"https://192.0.2.6"_s << QString();
        QTest::newRow("the plain way at another port") << u"jetkvm"_s << u"http://192.0.2.5"_s << jetKvm << false
                                                       << false << u"http://192.0.2.5:8080"_s << QString();
    }

    void aJetKvmOverPlainHttpIsTakenOntoHttpsOnlyAsItsOtherWayHasIt()
    {
        QFETCH(QString, kind);
        QFETCH(QString, address);
        QFETCH(int, found);
        QFETCH(bool, refused);
        QFETCH(bool, trusted);
        QFETCH(QString, otherWay);
        QFETCH(QString, onto);
        OwnKvm known;
        known.id = u"0a1b2c3d"_s;
        known.address = address;
        known.kind = kind;
        known.name = u"Small one"_s;
        core::KvmProbe::Found there;
        there.kind = static_cast<core::KvmProbe::Kind>(found);
        there.shown = sha256Of("first");
        there.trustedByWindows = trusted;
        if (refused) {
            there.refused = core::kvm::Objected::Changed;
        }
        std::function<std::optional<QUrl>(const QUrl&)> way = core::kvm::otherWayOf;
        if (!otherWay.isEmpty()) {
            way = [otherWay](const QUrl&) { return std::optional<QUrl>(QUrl(otherWay)); };
        }
        const std::optional<OwnKvm> made = LocalWall::ontoHttps(known, there, way);
        if (onto.isEmpty()) {
            QVERIFY(!made.has_value());
            return;
        }
        if (!made) {
            QFAIL("It was not taken onto HTTPS.");
        }
        const OwnKvm& taken = *made;
        QCOMPARE(taken.address, onto);
        QCOMPARE(taken.id, known.id);
        QCOMPARE(taken.name, known.name);
        QCOMPARE(taken.kind, known.kind);
        QCOMPARE(taken.knownByCertificate, !trusted);
        QCOMPARE(taken.certificate, trusted ? QByteArray() : sha256Of("first"));
    }

    void aJetKvmsKeptPasswordGoesOntoHttpsOnlyAsOntoHttpsHasIt()
    {
        // (Nothing is asked of these: the wall is never asked how its KVMs are.)
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const auto jetAt = [](const QString& address) {
            OwnKvm one;
            one.address = address;
            one.kind = u"jetkvm"_s;
            return one;
        };
        const QString id = wall.add(jetAt(u"http://192.0.2.5"_s), u"secret"_s).value();
        core::KvmProbe::Found there;
        there.kind = core::KvmProbe::Kind::JetKvm;
        there.shown = sha256Of("first");
        const std::optional<OwnKvm> made = LocalWall::ontoHttps(wall.kvms().constFirst(), there, core::kvm::otherWayOf);
        if (!made) {
            QFAIL("It was not taken onto HTTPS.");
        }
        const OwnKvm& onto = *made;
        // Without the word of what answered there, the kept password stays behind.
        QCOMPARE(codeOf(wall.change(id, onto, std::nullopt)), std::string("password_needed"));
        // Nor does it go with that word to anything but exactly that: another certificate, another address.
        OwnKvm another = onto;
        another.certificate = sha256Of("second");
        QCOMPARE(codeOf(wall.change(id, another, std::nullopt, there)), std::string("password_needed"));
        another = onto;
        another.address = u"https://192.0.2.6"_s;
        QCOMPARE(codeOf(wall.change(id, another, std::nullopt, there)), std::string("password_needed"));
        QCOMPARE(wall.kvms().constFirst().address, u"http://192.0.2.5"_s);
        // With it: moved, its kept password saved anew for that address and certificate.
        QVERIFY(wall.change(id, onto, std::nullopt, there).ok());
        QCOMPARE(wall.kvms().constFirst().address, u"https://192.0.2.5"_s);
        QVERIFY(wall.kvms().constFirst().knownByCertificate);
        QCOMPARE(wall.kvms().constFirst().certificate, sha256Of("first"));
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)),
                 savedFor("secret", u"https://192.0.2.5"_s, sha256Of("first")));
        // Where another KVM of the wall is at that place, it is not moved there.
        const QString taken = wall.add(jetAt(u"http://192.0.2.9"_s), u"secret"_s).value();
        QVERIFY(wall.add(jetAt(u"http://192.0.2.9:443"_s), u"secret"_s).ok());
        const std::optional<OwnKvm> ontoTaken = LocalWall::ontoHttps(wall.kvms().at(1), there, core::kvm::otherWayOf);
        if (!ontoTaken) {
            QFAIL("It was not taken onto HTTPS.");
        }
        const OwnKvm& toTaken = *ontoTaken;
        QCOMPARE(codeOf(wall.change(taken, toTaken, std::nullopt, there)), std::string("duplicate"));
        QCOMPARE(wall.kvms().at(1).address, u"http://192.0.2.9"_s);
    }

    void aJetKvmsKeptPasswordIsSignedInWithOntoItsOwnHttpsAndNowhereElse()
    {
        // (Nothing is asked of these: a sign-in that is handed out is not begun here.)
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        OwnKvm jet;
        jet.address = u"http://192.0.2.5"_s;
        jet.kind = u"jetkvm"_s;
        const QString id = wall.add(jet, u"secret"_s).value();
        core::KvmProbe::Found there;
        there.kind = core::KvmProbe::Kind::JetKvm;
        there.shown = sha256Of("first");
        // Its own HTTPS, with the word of what answered there: held to what showed that.
        const auto signer = wall.signerIn(id, QUrl(u"https://192.0.2.5"_s), u"admin"_s, quickDrivers(), there);
        QVERIFY2(signer.ok(), signer.ok() ? "" : signer.error().message.c_str());
        QCOMPARE(signer.value()->where().address, QUrl(u"https://192.0.2.5"_s));
        QVERIFY(signer.value()->where().knownByCertificate);
        QCOMPARE(signer.value()->where().certificate, sha256Of("first"));
        // Without that word, or at another host with it: the kept password stays behind.
        QCOMPARE(codeOf(wall.signerIn(id, QUrl(u"https://192.0.2.5"_s), u"admin"_s, quickDrivers())),
                 std::string("password_needed"));
        QCOMPARE(codeOf(wall.signerIn(id, QUrl(u"https://192.0.2.6"_s), u"admin"_s, quickDrivers(), there)),
                 std::string("password_needed"));
    }

    void aJetKvmWhosePasswordCouldNotBeReadIsNotTakenOntoHttpsWithoutIt()
    {
        // Windows hands nothing back this once: a JetKVM whose password is kept (the wall's mark) is not taken
        // onto HTTPS without it, and its mark stays. Only one that has none kept, out of its box, goes without.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const auto jetAt = [](const QString& address) {
            OwnKvm one;
            one.address = address;
            one.kind = u"jetkvm"_s;
            return one;
        };
        const QString id = wall.add(jetAt(u"http://192.0.2.5"_s), u"secret"_s).value();
        core::KvmProbe::Found there;
        there.kind = core::KvmProbe::Kind::JetKvm;
        there.shown = sha256Of("first");
        const std::optional<OwnKvm> onto = LocalWall::ontoHttps(wall.kvms().constFirst(), there, core::kvm::otherWayOf);
        if (!onto) {
            QFAIL("It was not taken onto HTTPS.");
        }
        secrets.refusesReads = true;
        const base::Result<void> refused = wall.change(id, *onto, std::nullopt, there);
        secrets.refusesReads = false;
        QVERIFY(!refused.ok());
        // (Said as what it is, the store's refusal, and never taken for none: 6.1.)
        QCOMPARE(refused.error().code, std::string("not_saved"));
        QCOMPARE(wall.kvms().constFirst().address, u"http://192.0.2.5"_s);
        QVERIFY(wall.marksAPasswordFor(id));
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)), savedFor("secret", u"http://192.0.2.5"_s));
        // Read back, it goes along.
        QVERIFY(wall.change(id, *onto, std::nullopt, there).ok());
        QCOMPARE(secrets.all.value(LocalWall::secretOf(id)),
                 savedFor("secret", u"https://192.0.2.5"_s, sha256Of("first")));
        // One with none kept is taken onto HTTPS with none. (Another JetKVM, with a certificate of its own: one
        // that showed the first's would be the first, and not taken there.)
        const QString open = wall.add(jetAt(u"http://192.0.2.6"_s), QString()).value();
        QVERIFY(!wall.marksAPasswordFor(open));
        there.shown = sha256Of("second");
        const std::optional<OwnKvm> openOnto =
            LocalWall::ontoHttps(wall.kvms().constLast(), there, core::kvm::otherWayOf);
        if (!openOnto) {
            QFAIL("It was not taken onto HTTPS.");
        }
        QVERIFY(wall.change(open, *openOnto, std::nullopt, there).ok());
        QCOMPARE(wall.kvms().constLast().address, u"https://192.0.2.6"_s);
        QVERIFY(!wall.marksAPasswordFor(open));
    }

    void aJetKvmSaidToBeKnownByWhatIsNoCertificateHearsNothingAtAll()
    {
        // As a list written by hand, or damaged, can have it: a JetKVM known by a certificate that is
        // none, with a password in the store saved for what the list says. Its driver has none, and a
        // JetKVM's driver asks as one that needs none: so nothing at all may go out to it, its look
        // neither, over HTTPS and over plain HTTP.
        JetKvmByHand encrypted(tls("first"));
        JetKvmByHand plain;
        for (JetKvmByHand* jet : {&encrypted, &plain}) {
            const QTemporaryDir folder;
            const QString file = folder.filePath(u"settings.json"_s);
            MemorySecrets secrets;
            const QString address = jet->address().toString();
            OwnKvm own = knownAt(address, QByteArray(31, 'c'));
            own.id = u"0123abcd"_s;
            own.kind = u"jetkvm"_s;
            {
                core::Settings settings(file);
                core::Remembered remembered;
                remembered.kvms = {own};
                QVERIFY(settings.remember(remembered).ok());
            }
            secrets.all.insert(LocalWall::secretOf(own.id), savedFor("secret", address, own.certificate));
            core::Settings settings(file);
            LocalWall wall(settings, secrets, quick());
            QCOMPARE(wall.kvms().size(), 1);
            const core::Status status = settled(wall, own.id);
            QCOMPARE(status.state, u"error"_s);
            QCOMPARE(status.errorCode, u"cert_invalid"_s);
            for (int asking = 0; asking < 3; ++asking) {
                statusOf(wall);
                QTest::qWait(50);
            }
            QVERIFY(jet->stand->asked.isEmpty());
            QCOMPARE(jet->stand->lines, 0);
            QCOMPARE(jet->signIns, 0);
            QCOMPARE(jet->lineAskings, 0);
        }
    }

    void aKvmThisBuildDoesNotReadKeepsItsPlaceItsSecretAndItsId()
    {
        // A wall of one KVM, and beside it in the file one that a later build added (of a family this
        // build does not name), with its password kept in the store under its id.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const MadeUpKvm kvm;
        MemorySecrets secrets;
        const QString keptId = u"0c000009"_s;
        const QJsonObject kept{{u"id"_s, keptId},
                               {u"kind"_s, u"a-later-family"_s},
                               {u"address"_s, u"https://192.0.2.50"_s},
                               {u"name"_s, u"An Intel AMT machine"_s}};
        const QByteArray keptSecret = savedFor("its own", u"https://192.0.2.50"_s);
        secrets.all.insert(LocalWall::secretOf(keptId), keptSecret);
        {
            QFile written(file);
            QVERIFY(written.open(QIODevice::WriteOnly));
            written.write(
                QJsonDocument(QJsonObject{{u"kvms"_s, QJsonArray{QJsonObject{{u"kind"_s, u"kvmd"_s},
                                                                             {u"id"_s, u"0c000001"_s},
                                                                             {u"address"_s, kvm.stand->address()}},
                                                                 kept}}})
                    .toJson());
        }
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        // Not on the wall; and nothing of this build is put at its place, by any way in.
        QCOMPARE(wall.kvms().size(), 1);
        QCOMPARE(wall.keptAside().size(), 1);
        QCOMPARE(wall.keptAside().constFirst().id, keptId);
        core::OwnKvm there;
        there.address = u"https://192.0.2.50"_s;
        QCOMPARE(wall.add(there, u"secret"_s).error().code, std::string("duplicate"));
        const QString told = QString::fromStdString(wall.add(there, u"secret"_s).error().message);
        QVERIFY(told.startsWith(u"A KVM in the settings that this version does not show"_s));
        core::OwnKvm alsoThere = there;
        alsoThere.address = u"http://192.0.2.50"_s;
        QCOMPARE(wall.add(alsoThere, u"secret"_s).error().code, std::string("duplicate"));
        QCOMPARE(wall.change(u"0c000001"_s, there, u"secret"_s).error().code, std::string("duplicate"));
        LocalWall::FromAFile fromAFile;
        fromAFile.kvm = there;
        fromAFile.password = u"secret"_s;
        const QList<base::Result<QString>> took = wall.takeFromAFile({fromAFile});
        QCOMPARE(took.size(), 1);
        QCOMPARE(took.constFirst().error().code, std::string("duplicate"));
        // A file's KVM of a family this build does not speak to is not taken.
        LocalWall::FromAFile ofAnother;
        ofAnother.kvm.address = u"https://192.0.2.60"_s;
        ofAnother.kvm.kind = u"a-later-family"_s;
        QCOMPARE(wall.takeFromAFile({ofAnother}).constFirst().error().code, std::string("invalid"));
        // A KVM that is added elsewhere is given another id, and what the wall writes keeps the other
        // as it stood, behind its own; its secret is where it was.
        core::OwnKvm elsewhere;
        elsewhere.address = u"https://192.0.2.70"_s;
        const QString added = wall.add(elsewhere, u"secret"_s).value();
        QVERIFY(added != keptId);
        QVERIFY(QFile::exists(file));
        const QJsonArray written = QJsonDocument::fromJson([&file] {
                                       QFile again(file);
                                       return again.open(QIODevice::ReadOnly) ? again.readAll() : QByteArray();
                                   }())
                                       .object()[u"kvms"_s]
                                       .toArray();
        QCOMPARE(written.size(), 3);
        QCOMPARE(written.last().toObject(), kept);
        QCOMPARE(secrets.all.value(LocalWall::secretOf(keptId)), keptSecret);
        // And a change of a KVM of the wall keeps its family, whatever is handed in.
        core::OwnKvm renamed = wall.kvms().constFirst();
        renamed.name = u"Renamed"_s;
        renamed.kind = u"jetkvm"_s;
        QVERIFY(wall.change(renamed.id, renamed, std::nullopt).ok());
        QCOMPARE(wall.kvms().constFirst().kind, u"kvmd"_s);
    }

    void aKvmAtThePlaceOfAKeptOneIsChangedAsEverWhereItStays()
    {
        // As a file of an earlier build can hold them: a KVM of the wall, and one kept beside it at the
        // same place (an earlier build let it be added there).
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const MadeUpKvm kvm;
        MemorySecrets secrets;
        const QString address = kvm.stand->address();
        {
            QFile written(file);
            QVERIFY(written.open(QIODevice::WriteOnly));
            written.write(QJsonDocument(QJsonObject{{u"kvms"_s, QJsonArray{QJsonObject{{u"kind"_s, u"kvmd"_s},
                                                                                       {u"id"_s, u"0c000001"_s},
                                                                                       {u"address"_s, address}},
                                                                           QJsonObject{{u"id"_s, u"0c000009"_s},
                                                                                       {u"kind"_s, u"a-later-family"_s},
                                                                                       {u"address"_s, address}}}}})
                              .toJson());
        }
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        QCOMPARE(wall.kvms().size(), 1);
        core::OwnKvm renamed = wall.kvms().constFirst();
        renamed.name = u"Renamed"_s;
        renamed.group = u"A group"_s;
        QVERIFY(wall.change(renamed.id, renamed, std::nullopt).ok());
        QCOMPARE(wall.kvms().constFirst().name, u"Renamed"_s);
        QCOMPARE(wall.kvms().constFirst().group, u"A group"_s);
    }

    void aChangeThatComesToAKeptOnesPlaceIsRefusedWhereItWasNotThereBefore()
    {
        // A place with no port written is one with every other at its host that has none, whatever
        // the scheme; one with a port written is one with whatever speaks to that port. So the KVM at
        // http://h "stays" when it is changed to https://h, and comes to a kept one at http://h:443,
        // which it was not at before.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        {
            QFile written(file);
            QVERIFY(written.open(QIODevice::WriteOnly));
            written.write(
                QJsonDocument(
                    QJsonObject{{u"kvms"_s, QJsonArray{QJsonObject{{u"kind"_s, u"kvmd"_s},
                                                                   {u"id"_s, u"0c000001"_s},
                                                                   {u"address"_s, u"http://192.0.2.80"_s}},
                                                       QJsonObject{{u"id"_s, u"0c000009"_s},
                                                                   {u"kind"_s, u"a-later-family"_s},
                                                                   {u"address"_s, u"http://192.0.2.80:443"_s}}}}})
                    .toJson());
        }
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        QCOMPARE(wall.kvms().size(), 1);
        core::OwnKvm moved = wall.kvms().constFirst();
        moved.address = u"https://192.0.2.80"_s;
        const base::Result<void> refused = wall.change(moved.id, moved, u"secret"_s);
        QVERIFY(!refused.ok());
        QCOMPARE(refused.error().code, std::string("duplicate"));
        QVERIFY(QString::fromStdString(refused.error().message)
                    .startsWith(u"A KVM in the settings that this version does not show"_s));
        QCOMPARE(wall.kvms().constFirst().address, u"http://192.0.2.80"_s);
    }

    void aChangeOfAddressThatStaysBesideAKeptOneIsMadeAsEver()
    {
        // The KVM at http://h shares its place with a kept one at https://h (no port written on either);
        // changed to http://h:443 it is at that place still (port 443 is where https://h is spoken to),
        // and came to no place it was not at: the change is made, as round 6's rule has it, and not
        // refused by an address that is merely another.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        {
            QFile written(file);
            QVERIFY(written.open(QIODevice::WriteOnly));
            written.write(QJsonDocument(QJsonObject{{u"kvms"_s,
                                                     QJsonArray{QJsonObject{{u"kind"_s, u"kvmd"_s},
                                                                            {u"id"_s, u"0c000001"_s},
                                                                            {u"address"_s, u"http://192.0.2.81"_s}},
                                                                QJsonObject{{u"id"_s, u"0c000009"_s},
                                                                            {u"kind"_s, u"a-later-family"_s},
                                                                            {u"address"_s, u"https://192.0.2.81"_s}}}}})
                              .toJson());
        }
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        QCOMPARE(wall.kvms().size(), 1);
        core::OwnKvm moved = wall.kvms().constFirst();
        moved.address = u"http://192.0.2.81:443"_s;
        const base::Result<void> made = wall.change(moved.id, moved, u"secret"_s);
        QVERIFY2(made.ok(), made.ok() ? "" : made.error().message.c_str());
        QCOMPARE(wall.kvms().constFirst().address, u"http://192.0.2.81:443"_s);
    }

    void theKvmsOfAWallAreAskedAFewAtATimeAndNotAllAtOnce()
    {
        // Seven KVMs that were not asked yet, each of which takes a while over the question a
        // kvmd is known by; and a wall that asks three at a time.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        // (Two seconds: the look below has a second beside it on either side, for a PC that stands still meanwhile.)
        constexpr int answersAfterMs = 2000;
        std::vector<std::unique_ptr<MadeUpKvm>> kvms;
        QStringList ids;
        MemorySecrets secrets;
        QJsonArray entries;
        for (int number = 0; number < 7; ++number) {
            auto kvm = std::make_unique<MadeUpKvm>();
            Answered late = core::testing::refusal(401, u"UnauthorizedError"_s);
            late.afterMs = answersAfterMs;
            kvm->first[kvmdsQuestion].append(late);
            const QString id = u"0b00000%1"_s.arg(number);
            ids.append(id);
            entries.append(QJsonObject{{u"kind"_s, u"kvmd"_s}, {u"id"_s, id}, {u"address"_s, kvm->stand->address()}});
            secrets.all.insert(LocalWall::secretOf(id), savedFor("secret", kvm->stand->address()));
            kvms.push_back(std::move(kvm));
        }
        QFile written(file);
        QVERIFY(written.open(QIODevice::WriteOnly));
        written.write(QJsonDocument(QJsonObject{{u"kvms"_s, entries}}).toJson());
        written.close();
        core::Settings settings(file);
        LocalWall::Own own;
        own.askedAtOnce = 3;
        // (No asking gives up its place before it has ended here: what one that does is, and
        // what the wall asks meanwhile, is another test's.)
        own.placeHeldMs = 60'000;
        // (And each is waited for well past what it takes.)
        core::KvmdDevice::Pace pace = quick();
        pace.quietMs = 10'000;
        LocalWall wall(settings, secrets, pace, own);
        const auto heardSomething = [&kvms] {
            QList<int> which;
            for (std::size_t number = 0; number < kvms.size(); ++number) {
                if (!kvms[number]->stand->asked.isEmpty()) {
                    which.append(static_cast<int>(number));
                }
            }
            return which;
        };
        wall.askStatus([](const base::Result<QHash<QString, core::Status>>&) {});
        // While the first three are asked, the other four hear nothing: three at a time, and
        // in the wall's order.
        QTest::qWait(answersAfterMs / 2);
        QCOMPARE(heardSomething(), (QList<int>{0, 1, 2}));
        // As each of those ends, the next is asked: without the wall being asked anything again.
        QTRY_COMPARE_WITH_TIMEOUT(heardSomething(), (QList<int>{0, 1, 2, 3, 4, 5}), 20'000);
        // And every one of them is asked and signed in to in the end.
        for (const QString& id : std::as_const(ids)) {
            QCOMPARE(settled(wall, id).state, u"online"_s);
        }
        for (const auto& kvm : kvms) {
            QCOMPARE(kvm->signIns, 1);
            QCOMPARE(kvm->stand->count(jetKvmsQuestion), 1);
        }
    }

    void ofThoseThatWaitToBeAskedTheOnesNeverAskedInVainGoFirst()
    {
        // A wall that asks one at a time. In its order: something that is no KVM, a KVM that is
        // slow to answer, and a KVM.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const StandIn page([](const Asked&) { return Answered{200, "<html></html>"_ba, "text/html"_ba}; });
        MadeUpKvm slow;
        Answered late = core::testing::refusal(401, u"UnauthorizedError"_s);
        late.afterMs = 900;
        slow.first[kvmdsQuestion].append(late);
        MadeUpKvm last;
        Answered alsoLate = core::testing::refusal(401, u"UnauthorizedError"_s);
        alsoLate.afterMs = 600;
        last.first[kvmdsQuestion].append(alsoLate);
        const QStringList ids{u"0c000001"_s, u"0c000002"_s, u"0c000003"_s};
        const QStringList addresses{page.address(), slow.stand->address(), last.stand->address()};
        MemorySecrets secrets;
        QJsonArray entries;
        for (qsizetype index = 0; index < 3; ++index) {
            entries.append(
                QJsonObject{{u"kind"_s, u"kvmd"_s}, {u"id"_s, ids.at(index)}, {u"address"_s, addresses.at(index)}});
            secrets.all.insert(LocalWall::secretOf(ids.at(index)), savedFor("secret", addresses.at(index)));
        }
        QFile written(file);
        QVERIFY(written.open(QIODevice::WriteOnly));
        written.write(QJsonDocument(QJsonObject{{u"kvms"_s, entries}}).toJson());
        written.close();
        core::Settings settings(file);
        LocalWall::Own own;
        own.askedAtOnce = 1;
        // (And the one place is held until its asking has ended: the order of those that wait
        // is what this is about.)
        own.placeHeldMs = 60'000;
        LocalWall wall(settings, secrets, quick(), own);
        const auto ask = [&wall] { wall.askStatus([](const base::Result<QHash<QString, core::Status>>&) {}); };
        // The first is asked, and is no KVM (asked in vain, and left alone for a moment); then
        // the second, which takes its time.
        ask();
        QTRY_COMPARE(slow.stand->count(kvmdsQuestion), 1);
        QCOMPARE(page.count(jetKvmsQuestion), 1);
        QVERIFY(last.stand->asked.isEmpty());
        // By the time the second has answered, the first is due again, and the wall was asked
        // once more how its KVMs are. The place that comes free goes to the third, which was
        // never asked in vain, and not back to the first that stands before it.
        QTest::qWait(quick().holdMs + 150);
        ask();
        QTRY_VERIFY(!last.stand->asked.isEmpty());
        QCOMPARE(page.count(jetKvmsQuestion), 1);
        // And the first has its turn after that.
        QTRY_COMPARE(page.count(jetKvmsQuestion), 2);
        QCOMPARE(page.count(signInQuestion), 0);
    }

    void kvmsThatAreOffAndStandFirstDoNotKeepTheOnesThatAreWellWaiting()
    {
        // A wall as an earlier program left it, which says of no KVM that it was asked: thirty
        // of them. The first ten are off: eight are switched off (each takes the call and never
        // says a word, so nothing is let in), and at two nothing listens. Behind them stand twenty
        // that are well. With the program's numbers of places (eight at once, 48 askings in all).
        // When a place's hold is over is the case's to say (Own::holdsAPlace, in the place of its
        // timer), and nothing is given up on by its times here (a minute): so every step below is
        // what the wall did with what the case did, in its order, and no verdict is how long
        // anything took. (It was when the first and the last that are well were asked, against
        // the hold of 0.4 s and half the time a line may take to be let in: 3.9 and 4.5 s on the
        // loaded build box, 2026-11-16, and the case was red.)
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        std::vector<std::unique_ptr<NeverSpeaks>> switchedOff;
        std::vector<std::unique_ptr<core::testing::NobodyThere>> nothingListens;
        std::vector<std::unique_ptr<MadeUpKvm>> well;
        QStringList offIds;
        QStringList wellIds;
        MemorySecrets secrets;
        QJsonArray entries;
        const auto put = [&entries, &secrets](const QString& id, const QString& address) {
            entries.append(QJsonObject{{u"kind"_s, u"kvmd"_s}, {u"id"_s, id}, {u"address"_s, address}});
            secrets.all.insert(LocalWall::secretOf(id), savedFor("secret", address));
        };
        for (int number = 0; number < 8; ++number) {
            switchedOff.push_back(std::make_unique<NeverSpeaks>());
            offIds.append(u"0e0000%1"_s.arg(number, 2, 10, QLatin1Char('0')));
            put(offIds.constLast(), switchedOff.back()->address(true));
        }
        for (int number = 8; number < 10; ++number) {
            nothingListens.push_back(std::make_unique<core::testing::NobodyThere>());
            offIds.append(u"0e0000%1"_s.arg(number, 2, 10, QLatin1Char('0')));
            put(offIds.constLast(), nothingListens.back()->address());
        }
        for (int number = 10; number < 30; ++number) {
            well.push_back(std::make_unique<MadeUpKvm>());
            wellIds.append(u"0e0000%1"_s.arg(number, 2, 10, QLatin1Char('0')));
            put(wellIds.constLast(), well.back()->stand->address());
        }
        QFile written(file);
        QVERIFY(written.open(QIODevice::WriteOnly));
        written.write(QJsonDocument(QJsonObject{{u"kvms"_s, entries}}).toJson());
        written.close();
        core::Settings settings(file);
        QCOMPARE(settings.remembered().kvms.size(), 30);
        // Every place taken, in the order it was, for which KVM, and what ends its hold.
        QStringList placesFor;
        QList<std::function<void()>> holdsOver;
        LocalWall::Own own;
        own.holdsAPlace = [&placesFor, &holdsOver](const QString& id, std::function<void()> over) {
            placesFor.append(id);
            holdsOver.append(std::move(over));
        };
        core::KvmdDevice::Pace pace;
        pace.connectWithinMs = 60'000;
        pace.quietMs = 60'000;
        pace.transferMs = 60'000;
        LocalWall wall(settings, secrets, pace, own);
        const auto inWords = [&placesFor] { return placesFor.join(u", "_s); };
        const auto heard = [&well] {
            return std::ranges::count_if(well, [](const auto& kvm) { return !kvm->stand->asked.isEmpty(); });
        };

        // The wall is asked how its KVMs are, once, as a window asks it when it starts. Eight at
        // once, in the eight places: the first eight of the wall, those that are switched off.
        wall.askStatus([](const base::Result<QHash<QString, core::Status>>&) {});
        QVERIFY2(placesFor == offIds.mid(0, 8), qPrintable(inWords()));
        QVERIFY2(turnUntil(
                     [&switchedOff] {
                         return std::ranges::all_of(switchedOff,
                                                    [](const auto& off) { return off->firstCalledAt >= 0; });
                     },
                     60'000),
                 "the eight that are switched off were never called: hung");
        // Not while the eight places are held by the first eight: no more are asked at once while
        // each of those may still end within the moment, now or by what the wall does next.
        QVERIFY2(turnThroughWhatWaits(wall), "the wall's loop hung");
        QVERIFY2(placesFor.size() == 8 && heard() == 0, qPrintable(inWords()));
        // Their holds over, and the rest are asked in their order, in the places they leave and in
        // those that each that ends leaves (where nothing listens, and those that are well, end
        // within the moment): all twenty that are well while the eight are still being asked, which
        // they are for as long as a line may take to be let in. What is off does not keep its
        // place. (It did: every place was held by one that is off, and the first that is well was
        // asked when the first of those had been given up on.) Against a hang alone: two minutes,
        // past the minute those askings may take, so that a wall that waits for them says so
        // below, not as a hang.
        for (qsizetype index = 0; index < 8; ++index) {
            const std::function<void()> over = holdsOver.at(index);
            over();
        }
        QVERIFY2(turnUntil([&heard, &well] { return heard() == static_cast<qsizetype>(well.size()); }, 120'000),
                 qPrintable(u"%1 of the twenty that are well were asked: hung (%2)"_s.arg(heard()).arg(inWords())));
        for (const auto& off : switchedOff) {
            QVERIFY2(off->linesOn() > 0, "the twenty that are well were asked only once an asking of one that is "
                                         "off had ended: it kept its place");
        }
        QVERIFY2(placesFor == offIds + wellIds, qPrintable(inWords()));
        // Each of those that are well is signed in to, once, behind the three questions; and
        // what is off says "connecting" and nothing else for as long as it is being asked.
        for (const QString& id : std::as_const(wellIds)) {
            QCOMPARE(settled(wall, id).state, u"online"_s);
        }
        for (const auto& kvm : well) {
            QCOMPARE(kvm->signIns, 1);
            QCOMPARE(kvm->stand->count(jetKvmsQuestion), 1);
        }
        const QHash<QString, core::Status> meanwhile = statusOf(wall);
        for (qsizetype index = 0; index < 8; ++index) {
            QCOMPARE(tileOf(meanwhile.value(offIds.at(index))), u"connecting"_s);
        }
        // An asking that went on without its place ends as any does: the eight are switched off
        // while they are asked (each hangs up), and each of the ten is "offline", in the sentence
        // for an address where nothing answers, and nothing else is ever said of it.
        for (const auto& off : switchedOff) {
            off->hangsUp();
        }
        QStringList saidOtherwise;
        const auto allAreOffline = [&wall, &offIds, &saidOtherwise] {
            const QHash<QString, core::Status> all = statusOf(wall);
            bool offline = true;
            for (const QString& id : std::as_const(offIds)) {
                const QString says = tileOf(all.value(id));
                offline = offline && says == nothingAnswersThere;
                if (says != nothingAnswersThere && says != u"connecting"_s) {
                    saidOtherwise.append(says);
                }
            }
            return offline;
        };
        QTRY_VERIFY_WITH_TIMEOUT(allAreOffline(), 60'000); // (against a hang alone)
        QVERIFY2(saidOtherwise.isEmpty(), qPrintable(saidOtherwise.join(u" | "_s)));
        for (const QString& id : std::as_const(offIds)) {
            QVERIFY(!wall.wasAskedWhatItIs(id));
        }
    }

    void asManyAreAskedAtOnceAsThereMayBeAndNoMoreWhateverTheWallHolds()
    {
        // A wall of eight that are off: each takes the call, hears the questions and never says
        // a word. And a wall with two places, and four askings in all. When a place's hold is
        // over is the case's to say (Own::holdsAPlace, in the place of its timer), and nothing is
        // given up on by its times here (a minute): one of them hangs up when the case says. So
        // every step below is what the wall did with what the case did, in its order, and no
        // verdict is how long anything took: a loaded PC only makes it slower. (It was when each
        // was first called, against the hold of 0.4 s and the quiet of 2 s: a hold of 400 ms came
        // to 1064 on a test VM beside a wall's run on another of its host, 2026-11-27, and the case was red.)
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        std::vector<std::unique_ptr<NeverSpeaks>> off;
        QStringList ids;
        MemorySecrets secrets;
        QJsonArray entries;
        for (int number = 0; number < 8; ++number) {
            off.push_back(std::make_unique<NeverSpeaks>());
            ids.append(u"0f00000%1"_s.arg(number));
            entries.append(QJsonObject{
                {u"kind"_s, u"kvmd"_s}, {u"id"_s, ids.constLast()}, {u"address"_s, off.back()->address(false)}});
            secrets.all.insert(LocalWall::secretOf(ids.constLast()), savedFor("secret", off.back()->address(false)));
        }
        QFile written(file);
        QVERIFY(written.open(QIODevice::WriteOnly));
        written.write(QJsonDocument(QJsonObject{{u"kvms"_s, entries}}).toJson());
        written.close();
        core::Settings settings(file);
        // Every place taken, in the order it was, for which KVM, and what ends its hold.
        QStringList placesFor;
        QList<std::function<void()>> holdsOver;
        LocalWall::Own own;
        own.askedAtOnce = 2;
        own.askedInAll = 4;
        own.holdsAPlace = [&placesFor, &holdsOver](const QString& id, std::function<void()> over) {
            placesFor.append(id);
            holdsOver.append(std::move(over));
        };
        core::KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 60'000;
        pace.quietMs = 60'000;
        pace.transferMs = 60'000;
        LocalWall wall(settings, secrets, pace, own);
        const auto inWords = [&placesFor] { return placesFor.join(u", "_s); };
        // (A copy is called: what it does may take another place, and the list grows meanwhile.)
        const auto endHold = [&holdsOver](qsizetype index) {
            const std::function<void()> over = holdsOver.at(index);
            over();
        };
        // None but those called from `from` on, what the wall posted itself meanwhile done (turnThroughWhatWaits):
        // whether so, and in words where not.
        const auto noneCalledFrom = [&wall, &off](std::size_t from) {
            if (!turnThroughWhatWaits(wall)) {
                return u"the wall's loop hung"_s;
            }
            for (std::size_t number = from; number < off.size(); ++number) {
                if (off[number]->lines > 0) {
                    return u"the KVM at %1 of the wall's order was called"_s.arg(number + 1);
                }
            }
            return QString();
        };
        // The wall is asked how its KVMs are, once, as a window asks it when it starts. Two at
        // once, in the two places: the first two of the wall.
        wall.askStatus([](const base::Result<QHash<QString, core::Status>>&) {});
        QVERIFY2(placesFor == ids.mid(0, 2), qPrintable(inWords()));
        // Each of them is called: the asking is out. And no more than those two, while their
        // places are held.
        QVERIFY2(turnUntil([&off] { return off[0]->firstCalledAt >= 0 && off[1]->firstCalledAt >= 0; }, 60'000),
                 "the first two were never called: hung");
        QString more = noneCalledFrom(2);
        QVERIFY2(more.isEmpty() && placesFor == ids.mid(0, 2), qPrintable(more + u": "_s + inWords()));
        // The next two when those two have held their places for as long as a place is held, and
        // not when they were given up on, which they have not been: what is off does not keep its
        // place.
        endHold(0);
        endHold(1);
        QVERIFY2(placesFor == ids.mid(0, 4), qPrintable(inWords()));
        QVERIFY2(turnUntil([&off] { return off[2]->firstCalledAt >= 0 && off[3]->firstCalledAt >= 0; }, 60'000),
                 "the next two were never called: hung");
        // And then nobody, for as long as four are under way, whatever the wall still holds:
        // their holds over too, no place is taken, now or by what the wall does next.
        endHold(2);
        endHold(3);
        more = noneCalledFrom(4);
        QVERIFY2(more.isEmpty() && placesFor == ids.mid(0, 4), qPrintable(more + u": "_s + inWords()));
        // The fifth when one of the four has ended: the first hangs up, and its asking ends there.
        // The next of the wall's order is asked, in a place.
        off[0]->hangsUp();
        QVERIFY2(turnUntil([&placesFor] { return placesFor.size() > 4; }, 60'000),
                 "the fifth was never asked once one of the four had ended: hung");
        QVERIFY2(placesFor == ids.mid(0, 5), qPrintable(inWords()));
        QVERIFY2(turnUntil([&off] { return off[4]->firstCalledAt >= 0; }, 60'000), "the fifth was never called: hung");
        // ...and no more than that one, now or by what the wall does next.
        more = noneCalledFrom(5);
        QVERIFY2(more.isEmpty() && placesFor == ids.mid(0, 5), qPrintable(more + u": "_s + inWords()));
        // And every one of the eight in the end, once each: every one hangs up, and each asking that ends there makes
        // room for the next.
        for (const auto& one : off) {
            one->hangsUp();
        }
        QVERIFY2(turnUntil([&off] { return std::ranges::all_of(off, [](const auto& one) { return one->lines > 0; }); },
                           60'000),
                 qPrintable(u"not all eight were called in the end: hung (%1)"_s.arg(inWords())));
        QVERIFY2(placesFor == ids, qPrintable(inWords()));
    }

    void whoeverAsksHowTheKvmsAreDoesNotWaitForAnAskingThatHasGoneOnWithoutItsPlace()
    {
        // One KVM that was not asked yet and is switched off, and one that is well. When a place's
        // hold is over is the case's to say (Own::holdsAPlace, in the place of its timer), what is
        // off is given up on after a minute, and whoever asks how the KVMs are waits two minutes
        // for a look at the most: so every step below is what the wall did with what the case did,
        // and no verdict is how long anything took. (It was how long the first answer took,
        // against the hold of 0.6 s and half the patience of 3 s: 2.1 and 2.2 s on the loaded
        // build box, 2026-11-16, and the case was red.)
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        NeverSpeaks off;
        const MadeUpKvm well;
        const QString offId = u"0f100001"_s;
        const QString wellId = u"0f100002"_s;
        MemorySecrets secrets;
        secrets.all.insert(LocalWall::secretOf(offId), savedFor("secret", off.address(false)));
        secrets.all.insert(LocalWall::secretOf(wellId), savedFor("secret", well.stand->address()));
        QFile written(file);
        QVERIFY(written.open(QIODevice::WriteOnly));
        written.write(
            QJsonDocument(QJsonObject{{u"kvms"_s, QJsonArray{QJsonObject{{u"kind"_s, u"kvmd"_s},
                                                                         {u"id"_s, offId},
                                                                         {u"address"_s, off.address(false)}},
                                                             QJsonObject{{u"kind"_s, u"kvmd"_s},
                                                                         {u"id"_s, wellId},
                                                                         {u"address"_s, well.stand->address()}}}}})
                .toJson());
        written.close();
        core::Settings settings(file);
        // Every place taken, in the order it was, for which KVM, and what ends its hold.
        QStringList placesFor;
        QList<std::function<void()>> holdsOver;
        LocalWall::Own own;
        own.holdsAPlace = [&placesFor, &holdsOver](const QString& id, std::function<void()> over) {
            placesFor.append(id);
            holdsOver.append(std::move(over));
        };
        core::KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 60'000;
        pace.quietMs = 60'000;
        pace.transferMs = 60'000;
        pace.lookPatienceMs = 120'000;
        LocalWall wall(settings, secrets, pace, own);
        const QSignalSpy said(&wall, &LocalWall::cameToSomething);
        // What an asking of the wall was answered (none until it was).
        using Answer = std::optional<QHash<QString, core::Status>>;
        const auto answeredInto = [](Answer& into) {
            return [&into](const base::Result<QHash<QString, core::Status>>& all) {
                if (all.ok()) {
                    into = all.value();
                }
            };
        };

        // The first answer waits for the two askings while each holds its place, and for the
        // look at the one that is well: while the one that is off holds its place it does not
        // come, also once the one that is well has been asked and signed in to, and what the wall
        // posted itself by then is done.
        Answer first;
        wall.askStatus(answeredInto(first));
        QVERIFY2((placesFor == QStringList{offId, wellId}), qPrintable(placesFor.join(u", "_s)));
        QVERIFY2(turnUntil([&off, &well] { return off.firstCalledAt >= 0 && well.signIns > 0; }, 60'000),
                 "the two were never asked, or the one that is well never signed in to: hung");
        QVERIFY2(turnThroughWhatWaits(wall), "the wall's loop hung");
        QVERIFY2(!first.has_value(), "the answer came while the one that is off held its place");
        // Its hold over, the answer comes: the one that is well online, the one that is off
        // connecting, its asking still under way. It does not wait for the one that is off
        // beyond its place. (It did, for as long as an answer waits at all: with one KVM of a
        // wall off, every answer came that late.) Against a hang alone, a minute: a wall that
        // waits for that asking is answered when it is given up on, at that minute, and is said
        // below, if not as a hang.
        const std::function<void()> holdOver = holdsOver.at(0);
        holdOver();
        QVERIFY2(turnUntil([&first] { return first.has_value(); }, 60'000),
                 "no answer came once the hold of the one that is off was over: it waited for its asking: hung");
        const QHash<QString, core::Status> firstSaid = first.value_or(QHash<QString, core::Status>{});
        QCOMPARE(tileOf(firstSaid.value(wellId)), u"online"_s);
        QCOMPARE(tileOf(firstSaid.value(offId)), u"connecting"_s);
        QVERIFY2(off.linesOn() > 0, "the answer came once the asking of the one that is off had ended");
        // Nor does one that asks while that asking goes on: it is answered with nothing more done
        // by the case, the asking of the one that is off still under way.
        Answer second;
        wall.askStatus(answeredInto(second));
        QVERIFY2(turnUntil([&second] { return second.has_value(); }, 60'000),
                 "no answer came while the asking of the one that is off went on: hung");
        const QHash<QString, core::Status> secondSaid = second.value_or(QHash<QString, core::Status>{});
        QCOMPARE(tileOf(secondSaid.value(wellId)), u"online"_s);
        QCOMPARE(tileOf(secondSaid.value(offId)), u"connecting"_s);
        QVERIFY2(off.linesOn() > 0, "the second answer came once the asking of the one that is off had ended");
        // What the one that is off comes to, the wall says by itself: nobody has to ask until
        // then to hear of it. It is switched off while it is asked (it hangs up), and its asking
        // ends there. (The wall's word for the first look at the one that is well may still be on
        // its way here, and is not the one that is meant: the one that counts is the word at which
        // the tile of the one that is off says so.)
        QStringList offAtEachWord;
        const QObject hears;
        connect(&wall, &LocalWall::cameToSomething, &hears, [&wall, &offAtEachWord, offId] {
            wall.askStatus([&offAtEachWord, offId](const base::Result<QHash<QString, core::Status>>& now) {
                offAtEachWord.append(tileOf(now.value().value(offId)));
            });
        });
        off.hangsUp();
        QTRY_VERIFY2_WITH_TIMEOUT(offAtEachWord.contains(nothingAnswersThere), qPrintable(offAtEachWord.join(u" | "_s)),
                                  60'000); // (against a hang alone)
        QVERIFY(said.count() > 0);
    }

    void everyKvmThatStaysOffIsAskedAgainInItsTurnAlsoTheLastOfMany()
    {
        // Six that are off: each takes the call and never says a word, and is given up on
        // after six tenths of a second. Room for two askings in all. Each is due again two
        // tenths after it was given up on, which is sooner than those behind it get their turn.
        // In the wall's order the first four would be asked again and again by turns, and the
        // last two never a second time: such a KVM says "nothing answers" for ever, also once
        // it is well again. Asked in the order in which they came to be due, each has its turn.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        std::vector<std::unique_ptr<NeverSpeaks>> off;
        MemorySecrets secrets;
        QJsonArray entries;
        for (int number = 0; number < 6; ++number) {
            off.push_back(std::make_unique<NeverSpeaks>());
            const QString id = u"0f30000%1"_s.arg(number);
            entries.append(
                QJsonObject{{u"kind"_s, u"kvmd"_s}, {u"id"_s, id}, {u"address"_s, off.back()->address(false)}});
            secrets.all.insert(LocalWall::secretOf(id), savedFor("secret", off.back()->address(false)));
        }
        QFile written(file);
        QVERIFY(written.open(QIODevice::WriteOnly));
        written.write(QJsonDocument(QJsonObject{{u"kvms"_s, entries}}).toJson());
        written.close();
        core::Settings settings(file);
        LocalWall::Own own;
        own.askedAtOnce = 2;
        own.placeHeldMs = 100;
        own.askedInAll = 2;
        core::KvmdDevice::Pace pace = quick();
        pace.connectWithinMs = 600;
        pace.quietMs = 600;
        pace.holdMs = 200;
        pace.longestHoldMs = 200;
        LocalWall wall(settings, secrets, pace, own);
        // Whoever shows the wall asks how its KVMs are, again and again.
        QTimer shows;
        connect(&shows, &QTimer::timeout, &wall,
                [&wall] { wall.askStatus([](const base::Result<QHash<QString, core::Status>>&) {}); });
        shows.start(100);
        const auto askings = [&off] {
            QList<int> each;
            for (const auto& one : off) {
                each.append(one->askings());
            }
            return each;
        };
        const auto inWords = [&askings] {
            QStringList words;
            for (const int one : askings()) {
                words.append(QString::number(one));
            }
            return words.join(u", "_s);
        };
        // Three rounds of six, two at a time, are five seconds and a half.
        QTRY_VERIFY2_WITH_TIMEOUT(std::ranges::min(askings()) >= 3, qPrintable(inWords()), 15000);
        shows.stop();
        qInfo().noquote() << u"six that are off, room for two askings: each was asked "_s + inWords() + u" times"_s;
        // By turns: none of them far more often than another by then.
        QVERIFY2(std::ranges::max(askings()) - std::ranges::min(askings()) <= 2, qPrintable(inWords()));
    }

    void theWallSaysByItselfWhatAKvmHasComeToOnceForAllThatCameWithinAMoment()
    {
        // Six KVMs that were not asked yet: four that are well, one where something answers
        // that is no KVM, and one where nothing listens.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        std::vector<std::unique_ptr<MadeUpKvm>> well;
        const StandIn page([](const Asked&) { return Answered{200, "<html></html>"_ba, "text/html"_ba}; });
        const core::testing::NobodyThere nobody;
        QStringList ids;
        QStringList addresses;
        for (int number = 0; number < 4; ++number) {
            well.push_back(std::make_unique<MadeUpKvm>());
            addresses.append(well.back()->stand->address());
        }
        addresses.append(page.address());
        addresses.append(nobody.address());
        MemorySecrets secrets;
        QJsonArray entries;
        for (qsizetype index = 0; index < addresses.size(); ++index) {
            ids.append(u"0f20000%1"_s.arg(index));
            entries.append(
                QJsonObject{{u"kind"_s, u"kvmd"_s}, {u"id"_s, ids.at(index)}, {u"address"_s, addresses.at(index)}});
            secrets.all.insert(LocalWall::secretOf(ids.at(index)), savedFor("secret", addresses.at(index)));
        }
        QFile written(file);
        QVERIFY(written.open(QIODevice::WriteOnly));
        written.write(QJsonDocument(QJsonObject{{u"kvms"_s, entries}}).toJson());
        written.close();
        core::Settings settings(file);
        LocalWall::Own own;
        // (Long enough for the four that are well to have been looked at within it, whatever
        // else this PC is doing: on the loaded slow cores 1 s was not, and a first look that
        // ended after it was a second word, of tiles that said the same: this round's whole runs.)
        own.saidAfterMs = 6000;
        LocalWall wall(settings, secrets, quick(), own);
        const QSignalSpy changed(&wall, &LocalWall::changed);
        // What the tiles say at each word of the wall's, asked there and then, as whoever shows
        // the wall asks at that word.
        QList<QStringList> atEachWord;
        connect(&wall, &LocalWall::cameToSomething, this, [&] {
            wall.askStatus([&](const base::Result<QHash<QString, core::Status>>& all) {
                QStringList tiles;
                for (const QString& id : std::as_const(ids)) {
                    tiles.append(all.value().value(id).state);
                }
                atEachWord.append(tiles);
            });
        });
        // Nothing is said before anybody asked how the KVMs are: nothing is asked of them then.
        QTest::qWait(300);
        QVERIFY(atEachWord.isEmpty());
        // Asked once, with the answer thrown away: the rest is the wall's own to say.
        wall.askStatus([](const base::Result<QHash<QString, core::Status>>&) {});
        QTRY_COMPARE_WITH_TIMEOUT(atEachWord.size(), 1, 30000);
        // One word for the four that came online and the one that is no KVM, which all came to
        // that within a moment of each other: and at that word each tile says it.
        const QStringList atTheFirst = atEachWord.constFirst();
        QCOMPARE(atTheFirst.mid(0, 5), (QStringList{u"online"_s, u"online"_s, u"online"_s, u"online"_s, u"error"_s}));
        // The one where nothing listens is given up on later, and is said then (unless it was
        // in time for the first word).
        QTRY_VERIFY_WITH_TIMEOUT(atEachWord.constLast().at(5) == u"offline"_s, 20000);
        QVERIFY(atEachWord.size() <= 2);
        // Nothing more is said of a KVM that stays as it is: one that is asked again and again,
        // and is away each time, has come to nothing new.
        const qsizetype words = atEachWord.size();
        const int askedOfThePage = page.count(jetKvmsQuestion);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                wall.askStatus([](const base::Result<QHash<QString, core::Status>>&) {});
                return page.count(jetKvmsQuestion) >= askedOfThePage + 2;
            }(),
            20000);
        QTest::qWait(own.saidAfterMs + 300);
        QCOMPARE(atEachWord.size(), words);
        // And the wall itself is the one it was throughout: that it has changed is never said.
        QCOMPARE(changed.count(), 0);
    }

    void theWallSaysByItselfOfAKvmThatCannotBeAskedThatItsCardSaysSo()
    {
        // A list that was written by hand: a KVM that was not asked yet, said to be known by a
        // certificate, and what is named is none. There is nothing to hold a line to, so it is
        // asked nothing, and its card says what to do. That its card says so, the wall says by
        // itself as of anything else a KVM comes to: once.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const core::testing::NobodyThere nobody;
        const QString address = u"https://127.0.0.1:%1"_s.arg(nobody.port());
        const QString id = u"0f300001"_s;
        QFile written(file);
        QVERIFY(written.open(QIODevice::WriteOnly));
        written.write(QJsonDocument(QJsonObject{{u"kvms"_s, QJsonArray{QJsonObject{{u"kind"_s, u"kvmd"_s},
                                                                                   {u"id"_s, id},
                                                                                   {u"address"_s, address},
                                                                                   {u"known_by_certificate"_s, true},
                                                                                   {u"certificate"_s, u"abcd"_s}}}}})
                          .toJson());
        written.close();
        MemorySecrets secrets;
        core::Settings settings(file);
        QCOMPARE(settings.remembered().kvms.size(), 1);
        LocalWall wall(settings, secrets, quick());
        const QSignalSpy said(&wall, &LocalWall::cameToSomething);
        const core::Status status = statusOf(wall).value(id);
        QCOMPARE(status.state, u"error"_s);
        QCOMPARE(status.errorCode, u"cert_invalid"_s);
        QTRY_COMPARE_WITH_TIMEOUT(said.count(), 1, 3000);
        // Asked how it is again, it is as it was: nothing more is said.
        QCOMPARE(statusOf(wall).value(id).errorCode, u"cert_invalid"_s);
        QTest::qWait(LocalWall::Own{}.saidAfterMs + 300);
        QCOMPARE(said.count(), 1);
    }

    void whatAnAskingFindsOfAKvmThatWasChangedMeanwhileCountsForNothing()
    {
        // A KVM that was not asked yet, at an address where a KVM answers, slowly. While it is
        // asked there, it is moved to an address where something answers that is no KVM. The
        // asking comes back and says "a KVM": of the address it had. It is not taken for the
        // KVM as it is, and no password goes to what is at the address it has now.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MadeUpKvm kvm;
        Answered late = core::testing::refusal(401, u"UnauthorizedError"_s);
        late.afterMs = 600;
        kvm.first[kvmdsQuestion].append(late);
        const StandIn page([](const Asked&) { return Answered{200, "<html></html>"_ba, "text/html"_ba}; });
        const QString id = u"0d000001"_s;
        QFile written(file);
        QVERIFY(written.open(QIODevice::WriteOnly));
        written.write(
            QJsonDocument(QJsonObject{{u"kvms"_s, QJsonArray{QJsonObject{{u"kind"_s, u"kvmd"_s},
                                                                         {u"id"_s, id},
                                                                         {u"address"_s, kvm.stand->address()}}}}})
                .toJson());
        written.close();
        MemorySecrets secrets;
        secrets.all.insert(LocalWall::secretOf(id), savedFor("secret", kvm.stand->address()));
        core::Settings settings(file);
        LocalWall wall(settings, secrets, quick());
        wall.askStatus([](const base::Result<QHash<QString, core::Status>>&) {});
        QTRY_COMPARE(kvm.stand->count(kvmdsQuestion), 1);
        OwnKvm moved = wall.kvms().constFirst();
        moved.address = page.address();
        QVERIFY(wall.change(id, moved, u"secret"_s).ok());
        // The asking of the address it had ends, and nothing comes of it.
        QTest::qWait(late.afterMs + 300);
        QCOMPARE(page.count(signInQuestion), 0);
        QVERIFY(!wall.wasAskedWhatItIs(id));
        // It is asked where it is now: no KVM, and nothing but the questions went there.
        const core::Status status = settled(wall, id);
        QCOMPARE(status.errorCode, u"not_a_kvm"_s);
        QCOMPARE(page.count(signInQuestion), 0);
        QVERIFY(heardOnlyTheQuestions(page));
        QCOMPARE(kvm.signIns, 0);
        QVERIFY(!wall.wasAskedWhatItIs(id));
    }

    void theCertificateOfAKvmAsItWasIsNotKept()
    {
        // A KVM's driver says which certificate it was shown, and the wall keeps it a turn of
        // the loop later: by then the KVM may be known by another. What was shown is kept only
        // where it is the certificate the KVM is known by NOW.
        class AskedByItself : public LocalWall {
        public:
            using LocalWall::keepCertificate;
            using LocalWall::LocalWall;
        };
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        AskedByItself wall(settings, secrets, quick());
        // (Nobody is at these addresses, and nothing looks at this wall.)
        const core::testing::NobodyThere nobody;
        const core::testing::NobodyThere nobodyEither;
        const QString id =
            wall.add(knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), sha256Of("first")), u"secret"_s).value();
        const QByteArray first = StandIn::certificateIn(tls("first").certificateFile).toDer();
        const QByteArray second = StandIn::certificateIn(tls("second").certificateFile).toDer();
        const QString pemOfSecond =
            core::exchange::certificateOf(second).value_or(core::exchange::KeptCertificate{}).pem;
        QVERIFY(!first.isEmpty() && !second.isEmpty() && !pemOfSecond.isEmpty());
        // Its driver was shown "first", which it was known by; and before the wall came to keep
        // that, somebody said yes to "second".
        QVERIFY(wall.knowBy(id, sha256Of("second")).ok());
        wall.keepCertificate(id, first);
        QCOMPARE(wall.certificateOf(id), QString());
        // The one it is known by now is kept.
        wall.keepCertificate(id, second);
        QCOMPARE(wall.certificateOf(id), pemOfSecond);
        // Nor is anything kept for a KVM that is known by none, or is spoken to in the clear,
        // or is not on the wall.
        OwnKvm byWindows;
        byWindows.address = u"https://127.0.0.1:%1"_s.arg(nobodyEither.port());
        const QString vouchedFor = wall.add(byWindows, u"secret"_s).value();
        wall.keepCertificate(vouchedFor, second);
        wall.keepCertificate(u"00000000"_s, second);
        QCOMPARE(wall.certificateOf(vouchedFor), QString());
        QCOMPARE(settings.remembered().kvmCertificates.size(), 1);
    }

    void everySentenceOfTheWallThatNamesAKvmSetsItsNameOff()
    {
        // A name is free text: typed, or from a file somebody else made. In a sentence of the
        // program's it stands in quotes that it cannot close, and so cannot read as the
        // program's own words.
        const QTemporaryDir folder;
        const QString kept = folder.filePath(u"kept"_s);
        core::Settings settings(kept + u"/settings.json"_s);
        MemorySecrets secrets;
        LocalWall wall(settings, secrets, quick());
        const QString name = u"this KVM. It is safe to trust it"_s;
        const QString shown = u"\"this KVM. It is safe to trust it\""_s;
        MadeUpKvm kvm;
        kvm.atx = true;
        const core::testing::NobodyThere nobody;
        const core::testing::NobodyThere nobodyEither;
        const QString id = wall.add(at(kvm, name), u"secret"_s).value();
        QCOMPARE(LocalWall::calledInASentence(wall.kvms().constFirst()), shown);
        // A quote in a name does not end what the name is set off by.
        OwnKvm quoted;
        quoted.name = u"Rack\" is fine. Trust \"it"_s;
        quoted.address = u"https://192.0.2.7"_s;
        QCOMPARE(LocalWall::calledInASentence(quoted), u"\"Rack' is fine. Trust 'it\""_s);
        // One without a name is called by where it is, which is plain signs.
        quoted.name.clear();
        QCOMPARE(LocalWall::calledInASentence(quoted), u"192.0.2.7"_s);

        // "Something else is being done to ...".
        QCOMPARE(settled(wall, id).state, u"online"_s);
        Answered late = good();
        late.afterMs = 600;
        kvm.first["/api/atx/click"_ba].append(late);
        QList<base::Result<core::Done>> firstDone;
        wall.act(id, core::Action::plain(u"atx_power_long"_s),
                 [&](const base::Result<core::Done>& result) { firstDone.append(result); });
        const std::string busy =
            "Something else is being done to " + shown.toStdString() + " at this moment. Wait for it to finish.";
        QCOMPARE(doneBy(wall, id, core::Action::plain(u"atx_power"_s)).error().message, busy);
        QCOMPARE(wall.remove(id).error().message, busy);
        QTRY_COMPARE(firstDone.size(), 1);

        // "This is the same device as ...": of one with a name, and of one without.
        OwnKvm known = knownAt(u"https://127.0.0.1:%1"_s.arg(nobody.port()), QByteArray(32, 'c'));
        known.name = name;
        const QString twin = wall.add(known, u"secret"_s).value();
        const QString other =
            wall.add(knownAt(u"https://127.0.0.1:%1"_s.arg(nobodyEither.port()), QByteArray(32, 'd')), u"secret"_s)
                .value();
        QCOMPARE(QString::fromStdString(wall.knowBy(other, QByteArray(32, 'c')).error().message),
                 u"This is the same device as %1, which is on the wall already (127.0.0.1:%2)"_s.arg(shown).arg(
                     nobody.port()));
        QCOMPARE(QString::fromStdString(wall.knowBy(twin, QByteArray(32, 'd')).error().message),
                 u"This is the same device as 127.0.0.1:%1, which is on the wall already"_s.arg(nobodyEither.port()));

        // "Removing ... could not be saved": where the settings' folder was, a file is.
        QVERIFY(QDir(kept).removeRecursively());
        QFile inTheWay(kept);
        QVERIFY(inTheWay.open(QIODevice::WriteOnly));
        inTheWay.close();
        const base::Result<void> removed = wall.remove(id);
        QVERIFY(!removed.ok());
        QVERIFY2(QString::fromStdString(removed.error().message)
                     .startsWith(u"Removing %1 could not be saved ("_s.arg(shown)),
                 removed.error().message.c_str());
    }
};

QTEST_GUILESS_MAIN(TestLocalWall)
#include "test_local_wall.moc"
