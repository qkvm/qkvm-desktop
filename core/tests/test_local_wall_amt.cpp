#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <qkvm/base/result.h>
#include <qkvm/core/amt_answers.h>
#include <qkvm/core/amt_asker.h>
#include <qkvm/core/amt_device.h>
#include <qkvm/core/kvmd_device.h>
#include <qkvm/core/live.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/own_sign_in.h>
#include <qkvm/core/settings.h>
#include <qkvm/core/setup_overrides.h>
#include <qkvm/core/sign_in_pacing.h>

#include "amt_by_hand.h"
#include "live_on_the_wall.h"
#include "memory_secrets.h"

using namespace Qt::StringLiterals;
namespace base = qkvm::base;
namespace core = qkvm::core;
using namespace qkvm::core::testing;
using core::LocalWall;
using qkvm::rfb::tests::cameOn;

namespace {

// The fixture (tests/data/amt): two PCs with Intel AMT exactly as the settings keep them (docs/amt-design.md section 3:
// one over TLS, known by its certificate, with the certificate itself, its numbers and the view "health"; one plain,
// with another user, no number yet and the view "stills", which is not written), and their passwords' records as the
// secret store keeps them (SPEC.md section 11.4). At addresses set aside for examples: nothing of a test asks them.
QByteArray fixture(const QString& name)
{
    QFile file(QStringLiteral(QKVM_AMT_FIXTURE) + u'/' + name);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QJsonArray fixtureKvms()
{
    return QJsonDocument::fromJson(fixture(u"settings.json"_s)).object().value("kvms"_L1).toArray();
}

void putKvms(const QString& file, const QJsonArray& kvms)
{
    QFile settings(file);
    QVERIFY(settings.open(QIODevice::WriteOnly));
    QVERIFY(settings.write(QJsonDocument(QJsonObject{{u"kvms"_s, kvms}}).toJson()) > 0);
}

void putTheRecords(MemorySecrets& secrets)
{
    const QJsonObject records = QJsonDocument::fromJson(fixture(u"secrets.json"_s)).object();
    QCOMPARE(records.size(), 2);
    for (auto record = records.begin(); record != records.end(); ++record) {
        secrets.all.insert(record.key(), QByteArray::fromBase64(record.value().toString().toLatin1()));
    }
}

QJsonArray kvmsIn(const QString& file)
{
    QFile settings(file);
    if (!settings.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QJsonDocument::fromJson(settings.readAll()).object().value("kvms"_L1).toArray();
}

// Whether 0.2.1's reading of the settings (core/src/settings.cpp kvmFrom at e1d369171, its release) keeps an entry of a
// family it does not name as it stands: an id of eight of 0-9 and a-f, and its compact JSON 64 KiB at the most.
bool keptAsItStandsBy021(const QJsonObject& entry)
{
    static const QRegularExpression idShape(u"\\A[0-9a-f]{8}\\z"_s);
    return idShape.match(entry.value("id"_L1).toString()).hasMatch() &&
           QJsonDocument(entry).toJson(QJsonDocument::Compact).size() <= qsizetype{64} * 1024;
}

template <typename Answer>
base::Result<Answer> waitedFor(const std::function<void(std::function<void(base::Result<Answer>)>)>& ask)
{
    std::optional<base::Result<Answer>> came;
    ask([&came](base::Result<Answer> answer) { came.emplace(std::move(answer)); });
    if (!QTest::qWaitFor([&came] { return came.has_value(); }, 20'000)) {
        return base::Error{"never", "The call was never answered."};
    }
    return std::move(*came);
}

// The number the engine's PC is known by.
QString numberOf(const AmtByHand& engine)
{
    return core::amt::ownNumber(QString::fromLatin1(engine.guid));
}

// Every driver of a PC with Intel AMT that is told anything while this stands (a call queued to it, a timer of its):
// the wall's drivers, which the wall hands to nobody, seen by the application's own event filter (T42).
class DriversSeen : public QObject {
public:
    DriversSeen() { QCoreApplication::instance()->installEventFilter(this); }
    DriversSeen(const DriversSeen&) = delete;
    DriversSeen& operator=(const DriversSeen&) = delete;
    DriversSeen(DriversSeen&&) = delete;
    DriversSeen& operator=(DriversSeen&&) = delete;
    ~DriversSeen() override { QCoreApplication::instance()->removeEventFilter(this); }

    bool allGone() const
    {
        return std::ranges::all_of(seen, [](const QPointer<QObject>& one) { return one.isNull(); });
    }
    QList<QPointer<QObject>> seen;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (auto* driver = qobject_cast<core::AmtDevice*>(watched);
            driver != nullptr && !seen.contains(QPointer<QObject>(driver))) {
            seen.append(QPointer<QObject>(driver));
        }
        return QObject::eventFilter(watched, event);
    }
};

QHash<QString, core::Status> statusOf(LocalWall& wall)
{
    return waitedFor<QHash<QString, core::Status>>(
               [&wall](std::function<void(base::Result<QHash<QString, core::Status>>)> done) {
                   wall.askStatus(std::move(done));
               })
        .value();
}

// A wall of one card: the fixture's plain PC at the engine's address, signed in to as its "admin", its password
// "secret" kept as the wall keeps one (SPEC.md section 11.4), held to `machine` (none: the first its engine gives).
// Its sign-ins counted on its own (DriverPaces), and its looks as often as the program's.
class OnTheWall {
public:
    // `itsScreenToo`: its redirection port is where the stand-in has it (two above its own), its session's times short.
    OnTheWall(const AmtByHand& engine, const QString& machine, bool itsScreenToo = false)
    {
        m_file = m_folder.filePath(u"settings.json"_s);
        QJsonObject pc = fixtureKvms().at(1).toObject();
        pc.insert(u"address"_s, engine.address());
        pc.insert(u"user"_s, u"admin"_s);
        if (!machine.isEmpty()) {
            pc.insert(u"machine"_s, machine);
        }
        putKvms(m_file, QJsonArray{pc});
        m_secrets.all.insert(u"kvm:0d0a0003"_s, "QKVM-KVM-2\n" + engine.address().toUtf8() + "\nnone\nsecret");
        core::KvmdDevice::Pace kvmd;
        kvmd.pacing = std::make_shared<core::SignInPacing>();
        core::DriverPaces paces = core::DriverPaces::alike(kvmd);
        paces.amt.signIns = std::make_shared<core::AmtSignIns>();
        paces.amtTimes.freshMs = 1000;
        paces.amtTimes.retryLookMs = 400;
        if (itsScreenToo) {
            core::AmtScreenTimes& screen = paces.amtTimes.screen;
            screen.redirectionPorts = {{engine.port(), engine.port() + 2}};
            screen.limits.livePaceMs = 50;
            screen.limits.lookPaceMs = 100;
            screen.limits.tickMs = 50;
            screen.badHoldMs = 100;
        }
        m_settings = std::make_unique<core::Settings>(m_file);
        m_wall = std::make_unique<LocalWall>(*m_settings, m_secrets, paces);
    }
    OnTheWall(const OnTheWall&) = delete;
    OnTheWall& operator=(const OnTheWall&) = delete;
    OnTheWall(OnTheWall&&) = delete;
    OnTheWall& operator=(OnTheWall&&) = delete;
    ~OnTheWall() = default;

    LocalWall& wall() { return *m_wall; }
    const QString& file() const { return m_file; }

private:
    QTemporaryDir m_folder;
    QString m_file;
    MemorySecrets m_secrets;
    std::unique_ptr<core::Settings> m_settings;
    std::unique_ptr<LocalWall> m_wall;
};

} // namespace

// A PC with Intel AMT on this PC's own wall, as its card is kept (docs/amt-design.md section 3, SPEC.md section 11).
// (What 0.2.1 makes of the fixture was proven by this program at the commit that brought the fixture, whose settings
// and wall were 0.2.1's own; aShapeThisBuildDoesNotReadIsKeptAsItStands holds this build to the same rule.)
class TestLocalWallAmt : public QObject {
    Q_OBJECT

private slots:
    // Read as two PCs with Intel AMT, every field as it was stored, the records beside them untouched.
    void theFixtureIsReadAsTwoPcsWithIntelAmt()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        putKvms(file, fixtureKvms());
        core::Settings settings(file);
        QVERIFY(!settings.wasUnreadable());
        QVERIFY(!settings.heldKvmsItDoesNotRead());
        const QList<core::OwnKvm>& kvms = settings.remembered().kvms;
        QCOMPARE(kvms.size(), 2);
        const core::OwnKvm& secure = kvms.at(0);
        QCOMPARE(secure.id, u"0d0a0002"_s);
        QCOMPARE(secure.kind, u"amt"_s);
        QCOMPARE(secure.address, u"https://192.0.2.31:16993"_s);
        QCOMPARE(secure.user, u"admin"_s);
        QCOMPARE(secure.name, u"Reception PC"_s);
        QCOMPARE(secure.group, u"Office"_s);
        QVERIFY(secure.knownByCertificate);
        QCOMPARE(secure.certificate.toHex(), "de09352984d3d4c8d6e3bd2d8e29efba91f508b3e4a6950d69e5b1df7567ef24"_ba);
        QCOMPARE(secure.number, u"amt:a9cb0a06b098ed28c40ac5d008ea80c6"_s);
        QCOMPARE(secure.machine, secure.number);
        QCOMPARE(secure.amtView, u"health"_s);
        QVERIFY(secure.askedWhatItIs);
        const core::OwnKvm& plain = kvms.at(1);
        QCOMPARE(plain.id, u"0d0a0003"_s);
        QCOMPARE(plain.kind, u"amt"_s);
        QCOMPARE(plain.address, u"http://192.0.2.32:16992"_s);
        QCOMPARE(plain.user, u"operator"_s);
        QVERIFY(!plain.knownByCertificate);
        QVERIFY(plain.number.isEmpty());
        QVERIFY(plain.machine.isEmpty());
        QCOMPARE(plain.amtView, u"stills"_s);
        QVERIFY(!plain.askedWhatItIs);
    }

    // On the wall, written back as they were stored behind a card added beside them, which has another id; the
    // records of their passwords are where they were, as they were, whatever is added and taken off. (Taken off
    // itself, a card's record goes with it, as every card's.)
    void aProfileWithAnAmtPcIsWrittenBackAsItWasStored()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const QJsonArray stored = fixtureKvms();
        putKvms(file, stored);
        MemorySecrets secrets;
        putTheRecords(secrets);
        const QHash<QString, QByteArray> records = secrets.all;
        core::Settings settings(file);
        LocalWall wall(settings, secrets);
        QCOMPARE(wall.kvms().size(), 2);
        QVERIFY(wall.keptAside().isEmpty());
        QCOMPARE(wall.certificateOf(u"0d0a0002"_s), stored.at(0).toObject().value("certificate_pem"_L1).toString());
        core::OwnKvm added;
        added.address = u"https://127.0.0.1:1"_s;
        const QString id = wall.add(added, u"secret"_s).value();
        QVERIFY(id != u"0d0a0002"_s && id != u"0d0a0003"_s);
        const QJsonArray written = kvmsIn(file);
        QCOMPARE(written.size(), 3);
        QCOMPARE(written.at(0).toObject(), stored.at(0).toObject());
        QCOMPARE(written.at(1).toObject(), stored.at(1).toObject());
        QVERIFY(wall.remove(id).ok());
        QCOMPARE(kvmsIn(file), stored);
        QCOMPARE(secrets.all.value(u"kvm:0d0a0002"_s), records.value(u"kvm:0d0a0002"_s));
        QCOMPARE(secrets.all.value(u"kvm:0d0a0003"_s), records.value(u"kvm:0d0a0003"_s));
        QVERIFY(!records.value(u"kvm:0d0a0002"_s).isEmpty());
        // A version that reads them as one of a family it does not name keeps each as it stands, as 0.2.1 did.
        for (const QJsonValue entry : stored) {
            QVERIFY(keptAsItStandsBy021(entry.toObject()));
        }
    }

    // On the wall, its card is its engine's: how its PC is, and a press that goes once, to it, from the wall's own
    // power buttons. (Its number taken where a card held to its engine's own certificate kept none, and written down
    // with it: test_amt_adding, aPinnedCardLearnsItsNumberOnTheWall; one not so held takes none, below, T24.)
    void anAmtPcOnTheWallSaysItsPowerAndIsPressed()
    {
        AmtByHand engine;
        QVERIFY(engine.isListening());
        OnTheWall on(engine, numberOf(engine));
        LocalWall& wall = on.wall();
        QTRY_COMPARE_WITH_TIMEOUT(statusOf(wall).value(u"0d0a0003"_s).state, u"online"_s, 20'000);
        const core::Status said = statusOf(wall).value(u"0d0a0003"_s);
        QCOMPARE(said.power, std::optional<bool>(true));
        QVERIFY(!said.hasPicture);
        QCOMPARE(said.model, u"Example Computers Example Desk"_s);
        // A server's card on the wall: no picture of it, and its power buttons.
        const core::Wall seen = waitedFor<core::Wall>([&wall](std::function<void(base::Result<core::Wall>)> done) {
                                    wall.askWall(std::move(done));
                                }).value();
        QCOMPARE(seen.machines.size(), qsizetype{1});
        QVERIFY(!seen.machines.at(0).hasPicture);
        const base::Result<core::Done> came =
            waitedFor<core::Done>([&wall](std::function<void(base::Result<core::Done>)> done) {
                wall.act(u"0d0a0003"_s, core::Action::plain(u"atx_reset"_s), std::move(done));
            });
        QVERIFY2(came.ok(), came.ok() ? "" : came.error().message.c_str());
        QCOMPARE(engine.powerChanges.size(), 1);
        QCOMPARE(engine.powerChanges.at(0).asked, 10);
        QVERIFY(wall.mayHaveBeenDone(u"0d0a0003"_s, core::AmtAsker::perhapsDone()));
        QVERIFY(!wall.mayHaveBeenDone(u"0d0a0003"_s, base::Error{"action_failed", "no"}));
    }

    // What a session the engine ended left down on the PC is let go of by the driver an edit of its card makes, before
    // anything else goes, what went down last first (until 0.6.1 it went with the driver before, and stayed down).
    void whatIsDownOnAPcIsLetGoOfAfterAnEditOfItsCard()
    {
        AmtByHand engine;
        QVERIFY(engine.isListening());
        OnTheWall on(engine, numberOf(engine), true);
        LocalWall& wall = on.wall();
        const QString id = u"0d0a0003"_s;
        QTRY_VERIFY_WITH_TIMEOUT(statusOf(wall).value(id).capabilities.value_or(QStringList()).contains(u"control"_s),
                                 20'000);
        std::unique_ptr<core::Live> live = controlledOn(wall, id);
        QVERIFY(live != nullptr);
        live->key(0xE0, true); // left Ctrl
        live->key(0x04, true); // a
        const std::vector<std::string> down{"key ffe3 down", "key 61 down"};
        QTRY_VERIFY_WITH_TIMEOUT(cameOn(engine.kvmSessions, engine.wire) == down, 10'000);
        const int before = engine.kvmSessions;
        engine.endsItsSessions();
        QTRY_VERIFY_WITH_TIMEOUT(!live->hasControl(), 10'000);
        live.reset();
        // (Its password typed again, as somebody does who thinks that is why it went.)
        const base::Result<void> saved = wall.change(id, wall.kvms().at(0), u"secret"_s);
        QVERIFY2(saved.ok(), saved.ok() ? "" : saved.error().message.c_str());
        live = controlledOn(wall, id);
        QVERIFY(live != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(cameOn(before + 1, engine.wire).size() >= 2, 10'000);
        QVERIFY(cameOn(before + 1, engine.wire) == (std::vector<std::string>{"key 61 up", "key ffe3 up"}));
    }

    // Its view changed (its menu's View, the web's PUT .../view): kept with its card, in the file only where it is not
    // "stills" (amt_view), and said by its status and the wall from then on. A view that is none of the three is
    // refused, and so is one for a card that is not on the wall.
    void itsViewIsKeptWithItsCard()
    {
        AmtByHand engine;
        OnTheWall on(engine, numberOf(engine));
        LocalWall& wall = on.wall();
        QTRY_COMPARE_WITH_TIMEOUT(statusOf(wall).value(u"0d0a0003"_s).state, u"online"_s, 20'000);
        const auto viewed = [&wall](const QString& machine, const QString& view) {
            return waitedFor<QString>([&wall, machine, view](std::function<void(base::Result<QString>)> done) {
                wall.setView(machine, view, QString(), std::move(done));
            });
        };
        const base::Result<QString> health = viewed(u"0d0a0003"_s, u"health"_s);
        QVERIFY2(health.ok(), health.ok() ? "" : health.error().message.c_str());
        QCOMPARE(health.value(), u"health"_s);
        QCOMPARE(wall.kvms().at(0).amtView, u"health"_s);
        QCOMPARE(kvmsIn(on.file()).at(0).toObject().value("amt_view"_L1).toString(), u"health"_s);
        QTRY_COMPARE_WITH_TIMEOUT(statusOf(wall).value(u"0d0a0003"_s).server.value_or(core::ServerReadings{}).amtView,
                                  u"health"_s, 10'000);
        const core::Wall seen = waitedFor<core::Wall>([&wall](std::function<void(base::Result<core::Wall>)> done) {
                                    wall.askWall(std::move(done));
                                }).value();
        QCOMPARE(seen.machines.at(0).amtView, u"health"_s);
        QVERIFY(viewed(u"0d0a0003"_s, u"stills"_s).ok());
        QCOMPARE(wall.kvms().at(0).amtView, u"stills"_s);
        QVERIFY(!kvmsIn(on.file()).at(0).toObject().contains("amt_view"_L1));
        const base::Result<QString> none = viewed(u"0d0a0003"_s, u"films"_s);
        QVERIFY(!none.ok());
        QCOMPARE(none.error().code, std::string("invalid"));
        const base::Result<QString> nobody = viewed(u"0d0a00ff"_s, u"live"_s);
        QVERIFY(!nobody.ok());
        QCOMPARE(nobody.error().code, std::string("not_found"));
        QCOMPARE(wall.kvms().at(0).amtView, u"stills"_s);
    }

    // A card held to another PC than the one that answers at its address: said on the card, nothing pressed goes, and
    // its number is not taken for the other's.
    void aCardHeldToAnotherPcIsSentNothing()
    {
        AmtByHand engine;
        const QString other = u"amt:0f1e2d3c4b5a69788796a5b4c3d2e1f0"_s;
        OnTheWall on(engine, other);
        LocalWall& wall = on.wall();
        QTRY_COMPARE_WITH_TIMEOUT(statusOf(wall).value(u"0d0a0003"_s).errorCode, u"another_machine"_s, 20'000);
        const base::Result<core::Done> came =
            waitedFor<core::Done>([&wall](std::function<void(base::Result<core::Done>)> done) {
                wall.act(u"0d0a0003"_s, core::Action::plain(u"power_off"_s), std::move(done));
            });
        QVERIFY(!came.ok());
        QCOMPARE(came.error().code, std::string("another_machine"));
        QVERIFY(engine.powerChanges.isEmpty());
        QTest::qWait(300);
        QCOMPARE(wall.kvms().at(0).machine, other);
    }

    // T24: a card that knows no number for its PC, over plain HTTP (the fixture's plain PC as it is stored): its card
    // says why and what to change, the box that changes its sign-in offered by that code (another_machine), nothing
    // pressed goes, and no number is taken or written down for it, whatever PC answers with that account. Its engine is
    // asked nothing at all, signed or not, by its looks or its presses (R1).
    void anUnboundPlainCardOnTheWallSaysWhyAndIsSentNothing()
    {
        AmtByHand engine;
        OnTheWall on(engine, QString());
        LocalWall& wall = on.wall();
        QTRY_COMPARE_WITH_TIMEOUT(statusOf(wall).value(u"0d0a0003"_s).errorCode, u"another_machine"_s, 20'000);
        QCOMPARE(statusOf(wall).value(u"0d0a0003"_s).errorMessage, core::AmtDevice::notHeldToAPc());
        for (const QString& kind : {u"atx_reset"_s, u"power_off"_s, u"bios_setup"_s, u"kvm_off"_s}) {
            const base::Result<core::Done> came =
                waitedFor<core::Done>([&wall, kind](std::function<void(base::Result<core::Done>)> done) {
                    wall.act(u"0d0a0003"_s, core::Action::plain(kind), std::move(done));
                });
            QVERIFY(!came.ok());
            QCOMPARE(came.error().code, std::string("another_machine"));
        }
        QVERIFY(engine.powerChanges.isEmpty());
        QVERIFY(engine.bootSteps.isEmpty());
        QVERIFY(engine.kvmChanges.isEmpty());
        QVERIFY(heardOursAfter(engine));
        QCOMPARE(engine.signIns, 0);
        QCOMPARE(engine.unsignedAsked, 1); // (the test's own)
        QVERIFY(engine.requests.isEmpty());
        QVERIFY(wall.kvms().at(0).machine.isEmpty());
        QVERIFY(wall.kvms().at(0).number.isEmpty());
        QVERIFY(kvmsIn(on.file()).at(0).toObject().value("machine"_L1).toString().isEmpty());
    }

    // T31: a PC's card is known by one number, the PC it is held to: its number follows its machine. An edit with no
    // password typed keeps the machine it had (with the kept password it was held to that, KvmEditing), and the
    // number with it, whatever that sign-in handed in.
    void anEditKeepsItsNumberWithTheMachineItIsHeldTo()
    {
        AmtByHand engine;
        OnTheWall on(engine, QString());
        LocalWall& wall = on.wall();
        core::OwnKvm edited = wall.kvms().at(0);
        edited.user = u"operator"_s;
        edited.number = numberOf(engine);
        const base::Result<void> saved = wall.change(u"0d0a0003"_s, edited, std::nullopt);
        QVERIFY2(saved.ok(), saved.ok() ? "" : saved.error().message.c_str());
        QCOMPARE(wall.kvms().at(0).user, u"operator"_s);
        QVERIFY(wall.kvms().at(0).machine.isEmpty());
        QCOMPARE(wall.kvms().at(0).number, wall.kvms().at(0).machine);
    }

    // T31: as it is read, a PC's number and machine are one: one of them alone stands for both, and two that name
    // different PCs are none this program wrote, kept as they stand.
    void itsNumberAndMachineAreReadAsOne()
    {
        const QString itsOwn = u"amt:a9cb0a06b098ed28c40ac5d008ea80c6"_s;
        const QString another = u"amt:d7c0cbcfa1bcd49742fe55cae8943d03"_s;
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        QJsonObject numberAlone = fixtureKvms().at(0).toObject();
        numberAlone.insert(u"number"_s, itsOwn);
        numberAlone.remove(u"machine"_s);
        QJsonObject twoPcs = fixtureKvms().at(1).toObject();
        twoPcs.insert(u"number"_s, itsOwn);
        twoPcs.insert(u"machine"_s, another);
        QJsonObject machineAlone = fixtureKvms().at(1).toObject();
        machineAlone.insert(u"id"_s, u"0d0a0004"_s);
        machineAlone.insert(u"address"_s, u"http://192.0.2.33:16992"_s);
        machineAlone.insert(u"machine"_s, another);
        putKvms(file, QJsonArray{numberAlone, twoPcs, machineAlone});
        core::Settings settings(file);
        QVERIFY(settings.heldKvmsItDoesNotRead());
        const QList<core::OwnKvm>& kvms = settings.remembered().kvms;
        QCOMPARE(kvms.size(), 2);
        QCOMPARE(kvms.at(0).id, u"0d0a0002"_s);
        QCOMPARE(kvms.at(0).machine, itsOwn);
        QCOMPARE(kvms.at(0).number, itsOwn);
        QCOMPARE(kvms.at(1).id, u"0d0a0004"_s);
        QCOMPARE(kvms.at(1).machine, another);
        QCOMPARE(kvms.at(1).number, another);
    }

    // T32: a card held to no PC, bound by an edit with its password typed (in another window), is another card to what
    // was shown for it before: a press shown for the card as it was (Machine::ownMark) goes nowhere, as after any edit
    // that makes it another. (A number its driver learns by itself is no such change: the review of the 0.2.1 round,
    // L3.)
    void aCardBoundWithItsPasswordTypedIsAnotherToAPressShownBefore()
    {
        AmtByHand engine;
        OnTheWall on(engine, QString());
        LocalWall& wall = on.wall();
        const core::Wall seen = waitedFor<core::Wall>([&wall](std::function<void(base::Result<core::Wall>)> done) {
                                    wall.askWall(std::move(done));
                                }).value();
        QCOMPARE(seen.machines.size(), qsizetype{1});
        const QString shownFor = seen.machines.at(0).ownMark;
        QVERIFY(!shownFor.isEmpty());
        core::OwnKvm bound = wall.kvms().at(0);
        bound.machine = numberOf(engine);
        bound.number = bound.machine;
        const base::Result<void> saved = wall.change(u"0d0a0003"_s, bound, u"secret"_s);
        QVERIFY2(saved.ok(), saved.ok() ? "" : saved.error().message.c_str());
        QCOMPARE(wall.kvms().at(0).machine, numberOf(engine));
        core::Action press = core::Action::plain(u"atx_reset"_s);
        press.ownMark = shownFor;
        const base::Result<core::Done> came =
            waitedFor<core::Done>([&wall, press](std::function<void(base::Result<core::Done>)> done) {
                wall.act(u"0d0a0003"_s, press, std::move(done));
            });
        QVERIFY(!came.ok());
        QCOMPARE(came.error().code, std::string(core::notWhereItWas));
        QVERIFY(heardOursAfter(engine));
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // A card taken off the wall while its engine holds a read of its look: at once, not held by the read; and its
    // driver gone while the read is still held, the program's loop running all the while (0.2.1's y5.1: a driver let
    // go of waited for what it had out). The read is let go of only after that (T42).
    void aCardWhoseReadIsStalledIsTakenOffAtOnce()
    {
        DriversSeen drivers; // (not const: its own event filter writes what it sees, R17)
        AmtByHand engine;
        OnTheWall on(engine, numberOf(engine));
        LocalWall& wall = on.wall();
        QTRY_COMPARE_WITH_TIMEOUT(statusOf(wall).value(u"0d0a0003"_s).state, u"online"_s, 20'000);
        QVERIFY(!drivers.seen.isEmpty());
        engine.troubles.insert("*", AmtByHand::Trouble{std::nullopt, true, false, 0});
        const qsizetype before = engine.requests.size();
        QTest::qWait(2000); // (its look is due again: what it says is no longer fresh)
        wall.askStatus([](const base::Result<QHash<QString, core::Status>>& /*said*/) {});
        QTRY_VERIFY_WITH_TIMEOUT(engine.requests.size() > before, 15'000);
        // The loop's heartbeat, every 10 ms, and the longest it went without one.
        QElapsedTimer sinceBeat;
        qint64 longestMs = 0;
        int beats = 0;
        QTimer heartbeat;
        QObject::connect(&heartbeat, &QTimer::timeout, &heartbeat, [&sinceBeat, &longestMs, &beats] {
            longestMs = std::max(longestMs, sinceBeat.restart());
            ++beats;
        });
        // (Should the driver wait for its read, the read is let go of after all, so that the case fails, and ends.)
        bool letGoOf = false;
        QTimer::singleShot(4000, &engine, [&engine, &letGoOf] {
            letGoOf = true;
            engine.letGo();
        });
        QVERIFY(!drivers.allGone()); // (its driver among them, held by the wall)
        sinceBeat.start();
        heartbeat.start(10);
        QVERIFY(wall.remove(u"0d0a0003"_s).ok());
        // (At once, which a stalled read is not: it holds until it is let go of. Before that, however slow the
        // machine is; L5.)
        QVERIFY2(!letGoOf, "the card was taken off only once its stalled read was let go of");
        QVERIFY(wall.kvms().isEmpty());
        const bool gone = QTest::qWaitFor([&drivers] { return drivers.allGone(); }, 2000);
        // (A beat or two more, and the time since the last one counted too: a wait right before the driver was gone
        // shows only at the beat after it.)
        QTest::qWait(50);
        longestMs = std::max(longestMs, sinceBeat.elapsed());
        heartbeat.stop();
        QVERIFY2(!letGoOf, "the driver was gone only once its stalled read was let go of");
        QVERIFY2(gone, "the driver was not let go of within 2 s of its card's removal");
        QVERIFY(beats > 0);
        QVERIFY2(longestMs < 1000, qPrintable(u"the loop went %1 ms without a heartbeat"_s.arg(longestMs)));
        engine.letGo();
        engine.troubles.clear();
        QVERIFY(heardOursAfter(engine));
        QVERIFY(engine.powerChanges.isEmpty());
    }

    // A file of the wall carries its PCs with Intel AMT as the web's does (L9), each in its place beside the rest: the
    // PC its card is held to, its view, its certificate and its password.
    void aFileOfTheWallCarriesItsPcsWithIntelAmt()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        QJsonArray kvms = fixtureKvms();
        kvms.insert(1, QJsonObject{{u"id"_s, u"0d0a0009"_s},
                                   {u"kind"_s, u"kvmd"_s},
                                   {u"address"_s, u"https://127.0.0.1:1"_s},
                                   {u"name"_s, u"A KVM"_s}});
        putKvms(file, kvms);
        MemorySecrets secrets;
        putTheRecords(secrets);
        core::Settings settings(file);
        LocalWall wall(settings, secrets);
        QCOMPARE(wall.kvms().size(), 3);
        const LocalWall::AsAFile made = wall.asAFile(true);
        QVERIFY(made.content.devices.has_value());
        const auto devices = made.content.devices.value_or(decltype(made.content.devices)::value_type{});
        QCOMPARE(devices.size(), qsizetype{3});
        QCOMPARE(devices.at(0).name, u"Reception PC"_s);
        QCOMPARE(devices.at(0).kind, u"amt"_s);
        QCOMPARE(devices.at(0).machine, u"amt:a9cb0a06b098ed28c40ac5d008ea80c6"_s);
        QCOMPARE(devices.at(0).ident, u"amt:a9cb0a06b098ed28c40ac5d008ea80c6"_s);
        QCOMPARE(devices.at(0).amtView, u"health"_s);
        QCOMPARE(devices.at(0).tls, u"pinned"_s);
        QVERIFY(!devices.at(0).certificatePem.isEmpty());
        QVERIFY(!devices.at(0).password.isEmpty());
        QCOMPARE(devices.at(1).name, u"A KVM"_s);
        QCOMPARE(devices.at(2).name, u"Lab PC"_s);
        QCOMPARE(devices.at(2).kind, u"amt"_s);
        QCOMPARE(devices.at(2).user, u"operator"_s);
        QVERIFY(devices.at(2).machine.isEmpty());
        QCOMPARE(devices.at(2).amtView, u"stills"_s);
        QVERIFY(!devices.at(2).password.isEmpty());
        // (The KVM alone has no password kept.)
        QCOMPARE(made.withoutPassword, (QList<qsizetype>{1}));
    }

    // What this build does not read as a PC with Intel AMT it keeps as it stands, as 0.2.1 kept every one: its kind
    // another family's, a view it does not know, a PC held to a number of no engine's shape. Its record stays, and its
    // id is given to no other card.
    void aShapeThisBuildDoesNotReadIsKeptAsItStands_data()
    {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QJsonValue>("value");
        QTest::newRow("a later family") << u"kind"_s << QJsonValue(u"a-later-family"_s);
        QTest::newRow("a view not known") << u"amt_view"_s << QJsonValue(u"split"_s);
        QTest::newRow("a view that is no text") << u"amt_view"_s << QJsonValue(2);
        QTest::newRow("held to another family's number")
            << u"machine"_s << QJsonValue(u"proxmox:a9cb0a06b098ed28c40ac5d008ea80c6"_s);
    }
    void aShapeThisBuildDoesNotReadIsKeptAsItStands()
    {
        QFETCH(QString, field);
        QFETCH(QJsonValue, value);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        QJsonArray stored = fixtureKvms();
        QJsonObject odd = stored.at(0).toObject();
        odd.insert(field, value);
        stored.replace(0, odd);
        putKvms(file, stored);
        MemorySecrets secrets;
        putTheRecords(secrets);
        const QHash<QString, QByteArray> records = secrets.all;
        core::Settings settings(file);
        LocalWall wall(settings, secrets);
        QCOMPARE(wall.kvms().size(), 1);
        QCOMPARE(settings.remembered().kvmsItDoesNotRead, QJsonArray{odd});
        QCOMPARE(wall.keptAside().size(), 1);
        core::OwnKvm added;
        added.address = u"https://127.0.0.1:1"_s;
        const QString id = wall.add(added, u"secret"_s).value();
        QVERIFY(id != u"0d0a0002"_s && id != u"0d0a0003"_s);
        QVERIFY(wall.remove(id).ok());
        const QJsonArray written = kvmsIn(file);
        QCOMPARE(written.size(), 2);
        QVERIFY(written.contains(odd));
        QVERIFY(written.contains(stored.at(1)));
        QCOMPARE(secrets.all, records);
    }

    // ...and counts them, read or not: a wall as full as a wall may be with them is full.
    void anAmtPcCountsTowardsAFullWall_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::newRow("read") << u"amt"_s;
        QTest::newRow("kept as it stands") << u"a-later-family"_s;
    }
    void anAmtPcCountsTowardsAFullWall()
    {
        QFETCH(QString, kind);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        QJsonArray kvms;
        for (const QJsonValue entry : fixtureKvms()) {
            QJsonObject pc = entry.toObject();
            pc.insert(u"kind"_s, kind);
            kvms.append(pc);
        }
        for (qsizetype other = kvms.size(); other < core::Remembered::mostKvms; ++other) {
            kvms.append(
                QJsonObject{{u"id"_s, u"%1"_s.arg(other, 8, 16, QLatin1Char('0'))}, {u"kind"_s, u"a-later-family"_s}});
        }
        putKvms(file, kvms);
        core::Settings settings(file);
        LocalWall wall(settings, secrets);
        core::OwnKvm added;
        added.address = u"https://127.0.0.1:1"_s;
        QCOMPARE(wall.add(added, u"secret"_s).error().code, std::string("too_many"));
    }

    // A card taken off the wall takes what was kept of its engine's sign-ins with it, on both of its ports (one mark):
    // the waits, and what the engine took (M2 of docs/amt-design.md section 9). Another card's stay.
    void removingACardForgetsItsSignInsOnBothPorts()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const QJsonArray stored = fixtureKvms();
        putKvms(file, stored);
        MemorySecrets secrets;
        putTheRecords(secrets);
        auto pacing = std::make_shared<core::SignInPacing>();
        auto signIns = std::make_shared<core::AmtSignIns>();
        core::KvmdDevice::Pace kvmd;
        kvmd.pacing = pacing;
        core::DriverPaces paces = core::DriverPaces::alike(kvmd);
        paces.amt.signIns = signIns;
        core::Settings settings(file);
        LocalWall wall(settings, secrets, paces);
        QCOMPARE(wall.kvms().size(), 2);
        const auto whereOf = [](const QJsonObject& card) {
            return core::AmtAsker::Where{
                QUrl(card.value("address"_L1).toString()), card.value("user"_L1).toString(), false, {}, QHostAddress()};
        };
        const core::AmtAsker::Where gone = whereOf(stored.at(0).toObject());
        const core::AmtAsker::Where stays = whereOf(stored.at(1).toObject());
        const core::SignInPacing::Mark goneMark = core::AmtAsker::markOf(gone, u"secret");
        const core::SignInPacing::Mark staysMark = core::AmtAsker::markOf(stays, u"secret");
        // Its engine took the password, then refused it on its redirection port: the engine refusing this PC, a wait on
        // both ports. The other's refused it there, never having taken it: a verdict.
        signIns->taken(goneMark);
        QVERIFY(core::AmtAsker::refusedOnTheOtherPort(gone, u"secret", paces.amt));
        QVERIFY(!core::AmtAsker::refusedOnTheOtherPort(stays, u"secret", paces.amt));
        QVERIFY(core::AmtAsker::heldNow(gone, u"secret", paces.amt).has_value());
        QVERIFY(signIns->refusing(goneMark));
        QVERIFY(wall.remove(u"0d0a0002"_s).ok());
        QVERIFY(!pacing->standing(goneMark).has_value());
        QVERIFY(!signIns->refusing(goneMark) && !signIns->takenBefore(goneMark));
        QCOMPARE(signIns->kept(), 0);
        QVERIFY(!core::AmtAsker::heldNow(gone, u"secret", paces.amt).has_value());
        QCOMPARE(pacing->times(staysMark), 1);
        QCOMPARE(core::AmtAsker::heldNow(stays, u"secret", paces.amt).value_or(base::Error{}).code,
                 std::string("auth_failed"));
    }

    // T41: where Windows does not let go of a PC's password record as its card is taken off, the card is off the wall
    // all the same, and the removal says plainly that the record stayed, and under which name (never the password); the
    // other card's record stays as it was.
    void aRecordWindowsKeepsIsSaidWhenACardIsTakenOff()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        putKvms(file, fixtureKvms());
        MemorySecrets secrets;
        putTheRecords(secrets);
        const QHash<QString, QByteArray> records = secrets.all;
        core::Settings settings(file);
        LocalWall wall(settings, secrets);
        QCOMPARE(wall.kvms().size(), 2);
        secrets.forgetsNothing = true;
        const base::Result<void> taken = wall.remove(u"0d0a0002"_s);
        secrets.forgetsNothing = false;
        QVERIFY(!taken.ok());
        QCOMPARE(taken.error().code, std::string("password_stayed"));
        const QString said = QString::fromStdString(taken.error().message);
        QVERIFY2(said.contains(u"is off the wall, but Windows did not let go of its saved password"_s),
                 qPrintable(said));
        QVERIFY2(said.contains(u"\"QKVM Desktop: kvm:0d0a0002\""_s), qPrintable(said));
        QVERIFY(!said.contains(u"secret"_s));
        QCOMPARE(wall.kvms().size(), 1);
        QVERIFY(wall.kvms().constFirst().id != u"0d0a0002"_s);
        QCOMPARE(core::Settings(file).remembered().kvms.size(), 1);
        QCOMPARE(secrets.all, records);
    }

    // ...and its note that its BIOS setup boot may be armed (D1, as a server's card does): another card's stays.
    void removingACardForgetsItsSetupNote()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json"_s);
        const QJsonArray stored = fixtureKvms();
        putKvms(file, stored);
        MemorySecrets secrets;
        putTheRecords(secrets);
        core::KvmdDevice::Pace kvmd;
        kvmd.pacing = std::make_shared<core::SignInPacing>();
        core::DriverPaces paces = core::DriverPaces::alike(kvmd);
        paces.amt.signIns = std::make_shared<core::AmtSignIns>();
        const auto notes = std::make_shared<core::SetupOverrides>(folder.filePath(u"setup-overrides.json"_s));
        paces.redfish.overrides = notes;
        core::Settings settings(file);
        LocalWall wall(settings, secrets, paces);
        QCOMPARE(wall.kvms().size(), 2);
        const auto noteOf = [&notes](const QJsonObject& card) {
            return notes->standing(QUrl(card.value("address"_L1).toString()), card.value("machine"_L1).toString());
        };
        for (const QJsonValue entry : stored) {
            const QJsonObject card = entry.toObject();
            QVERIFY(notes
                        ->mayBeSet(QUrl(card.value("address"_L1).toString()), card.value("machine"_L1).toString(),
                                   QDateTime::currentDateTimeUtc().addSecs(600))
                        .written);
            QVERIFY(noteOf(card).has_value());
        }
        QVERIFY(wall.remove(u"0d0a0002"_s).ok());
        QVERIFY(!noteOf(stored.at(0).toObject()).has_value());
        QVERIFY(noteOf(stored.at(1).toObject()).has_value());
        QCOMPARE(notes->all().size(), 1);
    }

    // A PC's note that its BIOS setup boot may be armed (docs/amt-design.md section 9, item 3), as it is stored in the
    // file kept beside the settings (tests/data/amt/setup-overrides.json; SPEC.md section 11): read whole, kept, and
    // written back as it was stored when another server's note comes and goes; and 0.2.1, which reads that file with
    // this very code, prunes nothing of it and tells nothing of it at a start.
    void aPcsSetupNoteIsKeptAsItWasStored()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"setup-overrides.json"_s);
        QVERIFY(QFile::copy(QStringLiteral(QKVM_AMT_FIXTURE) + u"/setup-overrides.json"_s, file));
        QVERIFY(QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner));
        const QJsonObject stored = QJsonDocument::fromJson(fixture(u"setup-overrides.json"_s)).object();
        const QJsonObject record = stored.value("servers"_L1).toArray().at(0).toObject();
        // (After its doubt: nothing of it can come any more, by the wall clock.)
        const QDateTime later = QDateTime::fromString(u"2026-12-08T12:00:00.000Z"_s, Qt::ISODateWithMs);
        core::SetupOverrides kept(file, [&later] { return later.toUTC(); }, [] { return qint64{0}; });
        QVERIFY(!kept.wasUnreadable());
        QCOMPARE(kept.all().size(), 1);
        QCOMPARE(kept.all().at(0).machine, u"amt:a9cb0a06b098ed28c40ac5d008ea80c6"_s);
        QCOMPARE(kept.all().at(0).address, u"https://192.0.2.31:16993"_s);
        // Another server's note comes and goes: the file is written anew, the PC's record as it was stored.
        const QUrl server(u"https://192.0.2.41"_s);
        QVERIFY(kept.mayBeSet(server, {}, later.addSecs(60)).written);
        QVERIFY(kept.drop(server, {}));
        QFile written(file);
        QVERIFY(written.open(QIODevice::ReadOnly));
        const QJsonArray records = QJsonDocument::fromJson(written.readAll()).object().value("servers"_L1).toArray();
        QCOMPARE(records, QJsonArray{record});
        // 0.2.1 reads every card of a PC with Intel AMT as one of a family it does not name: its list is then not read
        // whole, and it prunes nothing. Read, not run: in 0.2.1's core/src/settings.cpp (at e1d369171, lines 604 to
        // 607, listWhole false for an entry of another family) and setup_overrides.cpp prune; here only the entry's
        // keeping is stood in for, as 0.2.1 judges it.
        for (const QJsonValue entry : fixtureKvms()) {
            QVERIFY(keptAsItStandsBy021(entry.toObject()));
        }
        // Nor does it tell of the PC at a start, however its card is read: it tells of its servers' cards alone. Run on
        // 0.2.1's own setup_overrides.cpp at 9e4f2a795 (its settings.cpp there is this build's). This build tells it,
        // in a PC's words, and keeps it while the card stands on the wall.
        const QString settingsFile = folder.filePath(u"settings.json"_s);
        putKvms(settingsFile, fixtureKvms());
        const core::Settings settings(settingsFile);
        QCOMPARE(settings.remembered().kvms.size(), 2);
        QCOMPARE(kept.toldAtStart(settings.remembered().kvms),
                 QStringList{u"Reception PC: its BIOS setup boot may still be armed from a start into BIOS setup, so "
                             u"the PC's next boot may land in the BIOS setup. Look at the PC when it next starts. Its "
                             u"card says so until qKVM reads that its next boot no longer goes into the BIOS "
                             u"setup."_s});
        QVERIFY(settings.listReadWhole());
        QVERIFY(!kept.prune(settings));
        QCOMPARE(kept.all().size(), 1);
    }
};

QTEST_GUILESS_MAIN(TestLocalWallAmt)
#include "test_local_wall_amt.moc"
