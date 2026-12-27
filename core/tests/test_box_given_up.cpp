#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QEvent>
#include <QEventLoop>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrl>

#include <qkvm/core/calls_out.h>
#include <qkvm/core/kvm_adding.h>
#include <qkvm/core/kvm_editing.h>
#include <qkvm/core/kvmd_codes.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/own_sign_in.h>
#include <qkvm/core/proxmox_adding.h>
#include <qkvm/core/proxmox_device.h>
#include <qkvm/core/redfish_device.h>
#include <qkvm/core/settings.h>
#include <qkvm/core/sign_in_pacing.h>

#include "amt_by_hand.h"
#include "jetkvm_by_hand.h"
#include "made_up_kvm.h"
#include "memory_secrets.h"
#include "proxmox_by_hand.h"
#include "proxmox_device_tests.h"
#include "redfish_by_hand.h"
#include "stand_in.h"
#include "vnc_by_hand.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::CallsOut;
using core::KvmAdding;
using core::KvmEditing;
using core::LocalWall;
using core::OneSignIn;
using core::OwnKvm;
using core::ProxmoxAdding;
using core::ProxmoxDevice;
using core::testing::AmtByHand;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::JetKvmByHand;
using core::testing::MadeUpKvm;
using core::testing::MemorySecrets;
using core::testing::ProxmoxByHand;
using core::testing::RedfishByHand;
using core::testing::StandIn;
using core::testing::turnUntil;
using core::testing::VncByHand;

namespace {

// (While a test holds an answer nothing is to run out: long, and waited for by nobody.)
constexpr int longEnoughMs = 30'000;

core::testing::Tls tls(const char* name = "first")
{
    return core::testing::proxmoxTls(name);
}

using Held = std::shared_ptr<std::atomic<bool>>;

// Something of one family, as a box meets it: what it is asked right before its password goes to it, and whether its
// password (or what is made of it, of a VNC server and an engine) came.
class Met {
public:
    Met() = default;
    virtual ~Met() = default;
    Met(const Met&) = delete;
    Met& operator=(const Met&) = delete;
    Met(Met&&) = delete;
    Met& operator=(Met&&) = delete;

    // Its card, as it stands on the wall: where it is, and what it is known by.
    virtual OwnKvm card() const = 0;
    virtual QString secret() const { return u"secret"_s; }
    virtual void takesAnotherSecretOnly() = 0;
    virtual int passwords() const = 0;
    virtual qsizetype linesThere() const = 0;
    // What was asked on the lines that are there yet, for a case that fails.
    virtual QByteArray askedOnThem() const { return {}; }
    // What it was asked right before the first password came, and how often it had been asked that by then.
    struct Before {
        QByteArray question;
        int times = 0;
    };
    virtual Before beforeThePassword() const = 0;
    // From the `before.times`-th asking of that question on it answers nothing until `held` says false.
    virtual void holdFrom(const Before& before, const Held& held) = 0;
    virtual bool isHolding() const = 0;
    // The answer to its first password, and all after it, held until `held` says false.
    virtual void holdFromThePassword(const Held& held) = 0;
    // Over TLS, from the `before.times`-th asking of that question on: nobody new is let in (door()).
    virtual void shutItsDoorFrom(const Before& before) { static_cast<void>(before); }
    // Its door, over TLS, where it is a server that answers by HTTP.
    virtual core::testing::LateToLetIn* door() const { return nullptr; }

    OneSignIn::Where where() const
    {
        const OwnKvm kvm = card();
        OneSignIn::Where at;
        at.address = QUrl(kvm.address);
        at.user = kvm.user;
        at.knownByCertificate = kvm.knownByCertificate;
        at.certificate = kvm.certificate;
        at.node = kvm.node;
        at.vmid = kvm.vmid;
        at.twoFactor = kvm.twoFactor;
        return at;
    }
};

class MetByHttp : public Met {
public:
    int passwords() const override
    {
        return static_cast<int>(
            std::ranges::count_if(stand().asked, [this](const Asked& one) { return carriesThePassword(one); }));
    }
    qsizetype linesThere() const override { return stand().linesThere(); }
    QByteArray askedOnThem() const override
    {
        QByteArray all;
        for (const Asked& one : stand().asked) {
            if (stand().lineOpen(one.line)) {
                all += " " + QByteArray::number(one.line) + ": " + one.method + " " + one.path + ",";
            }
        }
        return QByteArray::number(linesThere()) + " lines there yet:" + all;
    }
    Before beforeThePassword() const override
    {
        const QList<Asked>& asked = stand().asked;
        const auto first = std::ranges::find_if(asked, [this](const Asked& one) { return carriesThePassword(one); });
        if (first == asked.end() || first == asked.begin()) {
            return {};
        }
        const QByteArray question = named(*std::prev(first));
        return {question, static_cast<int>(std::count_if(
                              asked.begin(), first, [&question](const Asked& one) { return named(one) == question; }))};
    }
    void holdFrom(const Before& before, const Held& held) override
    {
        stand().beforeAnswer = [this, before, held] {
            if (named(stand().asked.constLast()) == before.question && ++m_times == before.times) {
                stand().holds = held;
            }
        };
    }
    bool isHolding() const override { return stand().holds != nullptr; }
    void shutItsDoorFrom(const Before& before) override
    {
        stand().beforeAnswer = [this, before] {
            if (named(stand().asked.constLast()) == before.question && ++m_times == before.times) {
                door()->holdsThem = true;
            }
        };
    }
    core::testing::LateToLetIn* door() const override { return stand().door(); }
    void holdFromThePassword(const Held& held) override
    {
        stand().beforeAnswer = [this, held] {
            if (carriesThePassword(stand().asked.constLast())) {
                stand().holds = held;
            }
        };
    }

protected:
    virtual StandIn& stand() const = 0;
    virtual bool carriesThePassword(const Asked& one) const = 0;
    static QByteArray named(const Asked& one) { return one.method + ' ' + one.path; }

private:
    int m_times = 0;
};

class MetKvmd : public MetByHttp {
public:
    explicit MetKvmd(bool overTls) : m_tls(overTls), kvm(overTls ? std::optional(tls()) : std::nullopt) {}
    OwnKvm card() const override
    {
        OwnKvm card;
        card.address = kvm.address().toString(QUrl::FullyEncoded);
        card.knownByCertificate = m_tls;
        card.certificate = m_tls ? core::testing::certificateOf() : QByteArray();
        card.twoFactor = kvm.asksForACode;
        return card;
    }
    void takesAnotherSecretOnly() override { kvm.password = u"another"_s; }

protected:
    StandIn& stand() const override { return *kvm.stand; }
    bool carriesThePassword(const Asked& one) const override { return one.path == "/api/auth/login"; }

private:
    bool m_tls;

public:
    MadeUpKvm kvm;
};

class MetJetKvm : public MetByHttp {
public:
    explicit MetJetKvm(bool overTls) : m_tls(overTls), m_kvm(overTls ? std::optional(tls()) : std::nullopt) {}
    OwnKvm card() const override
    {
        OwnKvm card;
        card.kind = u"jetkvm"_s;
        card.address = m_kvm.address().toString(QUrl::FullyEncoded);
        card.knownByCertificate = m_tls;
        card.certificate = m_tls ? core::testing::certificateOf() : QByteArray();
        return card;
    }
    void takesAnotherSecretOnly() override { m_kvm.password = u"another"_s; }

protected:
    StandIn& stand() const override { return *m_kvm.stand; }
    bool carriesThePassword(const Asked& one) const override { return one.path == "/auth/login-local"; }

private:
    bool m_tls;
    JetKvmByHand m_kvm;
};

class MetServer : public MetByHttp {
public:
    explicit MetServer(bool overTls)
        : m_tls(overTls), m_server(RedfishByHand::Layout::Ami, overTls ? std::optional(tls()) : std::nullopt)
    {}
    OwnKvm card() const override
    {
        OwnKvm card;
        card.kind = u"redfish"_s;
        card.address = m_server.address().toString(QUrl::FullyEncoded);
        card.knownByCertificate = m_tls;
        card.certificate = m_tls ? core::testing::certificateOf() : QByteArray();
        return card;
    }
    void takesAnotherSecretOnly() override { m_server.password = u"another"_s; }

protected:
    StandIn& stand() const override { return *m_server.stand; }
    bool carriesThePassword(const Asked& one) const override
    {
        return one.method == "POST" && one.path.endsWith("/SessionService/Sessions");
    }

private:
    bool m_tls;
    RedfishByHand m_server;
};

class MetGuest : public MetByHttp {
public:
    MetGuest() : m_pve(tls()) { m_pve.guests[100].node = m_pve.nodes.constFirst(); }
    OwnKvm card() const override
    {
        OwnKvm card;
        card.kind = u"proxmox"_s;
        card.address = m_pve.address().toString(QUrl::FullyEncoded);
        card.user = m_pve.tokenId;
        card.node = m_pve.nodes.constFirst();
        card.vmid = 100;
        card.knownByCertificate = true;
        card.certificate = core::testing::certificateOf();
        return card;
    }
    QString secret() const override { return ProxmoxByHand(tls()).secret; }
    void takesAnotherSecretOnly() override { m_pve.secret = u"11111111-2222-3333-4444-555555555555"_s; }

protected:
    StandIn& stand() const override { return *m_pve.stand; }
    bool carriesThePassword(const Asked& one) const override { return one.headers.contains("authorization"); }

private:
    ProxmoxByHand m_pve;
};

class MetEngine : public MetByHttp {
public:
    explicit MetEngine(bool overTls) : m_tls(overTls), m_pc(overTls ? std::optional(tls()) : std::nullopt) {}
    OwnKvm card() const override
    {
        OwnKvm card;
        card.kind = u"amt"_s;
        card.address = m_pc.address();
        card.knownByCertificate = m_tls;
        card.certificate = m_tls ? core::testing::certificateOf() : QByteArray();
        card.number = u"amt:a9cb0a06b098ed28c40ac5d008ea80c6"_s; // (its PC's: test_core_amt_adding)
        card.machine = card.number;
        return card;
    }
    void takesAnotherSecretOnly() override { m_pc.password = "another"_ba; }

protected:
    StandIn& stand() const override { return *m_pc.stand; }
    bool carriesThePassword(const Asked& one) const override { return one.headers.contains("authorization"); }

private:
    bool m_tls;
    AmtByHand m_pc;
};

// (Asked for by its password, it sends a challenge, and what is made of the password goes back at once.)
class MetScreen : public Met {
public:
    explicit MetScreen(bool overTls) : m_tls(overTls), m_vnc(overTls ? std::optional(tls()) : std::nullopt) {}
    OwnKvm card() const override
    {
        OwnKvm card;
        card.kind = u"vnc"_s;
        card.address = m_vnc.url();
        card.user = QString();
        card.knownByCertificate = m_tls;
        card.certificate = m_tls ? core::testing::certificateOf() : QByteArray();
        return card;
    }
    void takesAnotherSecretOnly() override { m_vnc.password = "another"; }
    int passwords() const override { return m_vnc.passwordTries; }
    qsizetype linesThere() const override { return m_vnc.open; }
    Before beforeThePassword() const override { return {"its challenge"_ba, m_vnc.challenges}; }
    void holdFrom(const Before& before, const Held& held) override
    {
        static_cast<void>(before);
        m_vnc.challengesHeld = held;
    }
    bool isHolding() const override { return m_vnc.challenges > 0; }
    void holdFromThePassword(const Held& held) override { static_cast<void>(held); }

private:
    bool m_tls;
    VncByHand m_vnc;
};

// What the authenticator app of a KVM that asks for a code shows.
QString theCode()
{
    return u"123456"_s;
}

std::unique_ptr<Met> met(const QString& family, bool overTls = false)
{
    if (family == "kvmd"_L1 || family == "a kvmd with a code"_L1) {
        auto one = std::make_unique<MetKvmd>(overTls);
        if (family != "kvmd"_L1) {
            one->kvm.asksForACode = true;
            one->kvm.codes = {theCode()};
        }
        return one;
    }
    if (family == "jetkvm"_L1) {
        return std::make_unique<MetJetKvm>(overTls);
    }
    if (family == "redfish"_L1) {
        return std::make_unique<MetServer>(overTls);
    }
    if (family == "proxmox"_L1) {
        return std::make_unique<MetGuest>();
    }
    if (family == "amt"_L1) {
        return std::make_unique<MetEngine>(overTls);
    }
    return std::make_unique<MetScreen>(overTls);
}

const QStringList& families()
{
    static const QStringList all{u"kvmd"_s, u"jetkvm"_s, u"redfish"_s, u"proxmox"_s, u"amt"_s, u"vnc"_s};
    return all;
}

// This PC's own wall for one test, with its own pacing, sessions and goodbyes.
struct OwnWall {
    OwnWall() : settings(folder.filePath(u"settings.json"_s)), wall(settings, secrets, paces().drivers()) {}

    KvmAdding::Pace paces() const
    {
        KvmAdding::Pace pace;
        pace.probe.connectWithinMs = longEnoughMs;
        pace.probe.quietMs = longEnoughMs;
        pace.probe.withinMs = 2 * longEnoughMs;
        pace.driver.connectWithinMs = longEnoughMs;
        pace.driver.quietMs = longEnoughMs;
        pace.driver.transferMs = longEnoughMs;
        pace.driver.pacing = pacing;
        pace.driver.codes = codes;
        // (A JetKVM's and an engine's other ways are nobody's here.)
        pace.otherWay = [](const QUrl&) { return std::optional<QUrl>(); };
        core::DriverPaces alike = core::DriverPaces::alike(pace.driver);
        alike.jetkvm.otherWay = pace.otherWay;
        alike.redfish.goodbyes = goodbyes;
        pace.jetkvm = alike.jetkvm;
        pace.redfish = alike.redfish;
        return pace;
    }

    QTemporaryDir folder;
    std::shared_ptr<core::SignInPacing> pacing = std::make_shared<core::SignInPacing>();
    std::shared_ptr<core::KvmdCodes> codes = std::make_shared<core::KvmdCodes>();
    std::shared_ptr<core::ControllerGoodbyes> goodbyes = std::make_shared<core::ControllerGoodbyes>();
    core::Settings settings;
    MemorySecrets secrets;
    LocalWall wall;
};

template <typename Answer>
QString codeOf(const base::Result<Answer>& result)
{
    return result.ok() ? u"yes"_s : QString::fromStdString(result.error().code);
}

// A box that was opened and told to go on.
struct Box {
    std::unique_ptr<QObject> itself;
    std::function<void()> giveUp;
    QStringList told;
};

// The box that adds what was met, the one that changes it (its password typed anew, and once more where it is on the
// wall already), or the one that lists what a Proxmox has: filled in, and sent off.
std::shared_ptr<Box> begun(const QString& which, OwnWall& own, const Met& one)
{
    auto box = std::make_shared<Box>();
    const std::weak_ptr<Box> back = box;
    const auto note = [back](const QString& code) {
        if (const std::shared_ptr<Box> there = back.lock()) {
            there->told.append(code);
        }
    };
    const OwnKvm card = one.card();
    if (which == "change"_L1) {
        const base::Result<QString> id =
            own.wall.kvms().isEmpty() ? own.wall.add(card, one.secret()) : own.wall.kvms().constFirst().id;
        if (!id) {
            note(codeOf(id));
            return box;
        }
        auto editing = std::make_unique<KvmEditing>(own.wall, own.paces());
        KvmEditing::Typed typed;
        typed.name = u"Rack"_s;
        typed.address = card.address;
        typed.user = card.user;
        typed.password = one.secret();
        typed.code = card.twoFactor ? theCode() : QString();
        editing->change(id.value(), typed,
                        [note](const KvmEditing::Outcome& outcome) { note(codeOf(outcome.result)); });
        box->giveUp = [editing = editing.get()] { editing->giveUp(); };
        box->itself = std::move(editing);
        return box;
    }
    if (card.kind != "proxmox"_L1) {
        auto adding = std::make_unique<KvmAdding>(own.wall, own.paces());
        KvmAdding::Typed typed;
        typed.address = card.address;
        typed.user = card.user;
        typed.password = one.secret();
        typed.name = u"Rack"_s;
        typed.twoFactor = card.twoFactor;
        typed.code = card.twoFactor ? theCode() : QString();
        adding->add(typed, [note](const base::Result<KvmAdding::Added>& added) { note(codeOf(added)); });
        box->giveUp = [adding = adding.get()] { adding->giveUp(); };
        box->itself = std::move(adding);
        return box;
    }
    auto adding = std::make_unique<ProxmoxAdding>(own.wall, own.paces().drivers());
    const ProxmoxAdding::Typed typed{card.address, card.user, one.secret(), QString()};
    if (which == "list"_L1) {
        adding->list(typed, [note](const base::Result<ProxmoxAdding::Offered>& listed) { note(codeOf(listed)); });
    } else {
        // (As its listing offered it.)
        ProxmoxAdding::Offered offered;
        offered.origin = QUrl(card.address);
        offered.knownByCertificate = true;
        offered.certificate = card.certificate;
        core::proxmox::Listed guest;
        guest.vmid = card.vmid;
        guest.node = card.node;
        guest.name = u"web"_s;
        offered.guests.append(guest);
        adding->add(typed, offered, card.vmid,
                    [note](const base::Result<ProxmoxAdding::Added>& added) { note(codeOf(added)); });
    }
    box->giveUp = [adding = adding.get()] { adding->giveUp(); };
    box->itself = std::move(adding);
    return box;
}

// How many of one kind were deleted in their turn of the loop (deleteLater), and not where they were let go of: what a
// box keeps to itself is seen by nobody else, and a driver that is freed too early need not touch itself afterwards.
template <typename Kind>
class GoneLater : public QObject {
public:
    GoneLater() { QCoreApplication::instance()->installEventFilter(this); }
    bool eventFilter(QObject* to, QEvent* event) override
    {
        times += event->type() == QEvent::DeferredDelete && qobject_cast<Kind*>(to) != nullptr ? 1 : 0;
        return false;
    }
    int times = 0;
};

// Turns this thread's loop until `done` says so, as the stand-ins' own turnUntil does; but what is to be deleted later
// is not deleted in these turns where the case itself asked for that: what is let go of only so is there yet, and hears
// whatever comes.
bool turnedUntil(const std::function<bool()>& done)
{
    const QDeadlineTimer by(longEnoughMs);
    QTimer wake;
    wake.setTimerType(Qt::CoarseTimer);
    wake.start(25);
    while (!done()) {
        if (by.hasExpired()) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents);
    }
    return true;
}

// The families whose sign-in goes on a line made for it where the line before it has ended: over TLS nothing of it goes
// before the two have agreed on how to speak. (A controller's goes on the line its root was read on, or on none; a
// Proxmox's token on its driver's own line, which goes with that driver; and a VNC server sends its challenge first.)
const QStringList& onALineOfItsOwn()
{
    static const QStringList all{u"kvmd"_s, u"a kvmd with a code"_s, u"jetkvm"_s, u"amt"_s};
    return all;
}

// What is asked before its password where nobody gives the box up. (Begun anew where that came to nothing: a line of
// some families ends where the PC stands still for a quarter of a second.)
struct NotGivenUp {
    Met::Before before;
    QString why; // why it never went through
};
NotGivenUp whereNobodyGivesItUp(const QString& family, const QString& which, bool overTls)
{
    NotGivenUp seen;
    for (int beginning = 0; beginning < 5; ++beginning) {
        if (beginning > 0) {
            qInfo().noquote() << "begun anew:" << seen.why;
        }
        OwnWall own;
        const std::unique_ptr<Met> one = met(family, overTls);
        const std::shared_ptr<Box> box = begun(which, own, *one);
        if (turnedUntil([&] { return !box->told.isEmpty(); }) && box->told == QStringList{u"yes"_s}) {
            return {one->beforeThePassword(), {}};
        }
        seen.why = u"where nobody gives it up it ended with "_s + box->told.join(u' ');
    }
    return seen;
}

// What was met, over TLS, and a box that has given its sign-in to a line that waits at that server's door: nothing of
// it has gone.
struct AtTheDoor {
    std::unique_ptr<Met> one;
    std::shared_ptr<Box> box;
    QString why; // why it is not so
};
AtTheDoor atTheDoor(const QString& family, const QString& which, OwnWall& own)
{
    const auto [before, why] = whereNobodyGivesItUp(family, which, true);
    if (!why.isEmpty()) {
        return {{}, {}, why};
    }
    AtTheDoor made{met(family, true), {}, {}};
    made.one->shutItsDoorFrom(before);
    made.box = begun(which, own, *made.one);
    if (!turnedUntil([&] { return made.one->door()->atTheDoor() > 0 || !made.box->told.isEmpty(); }) ||
        !made.box->told.isEmpty()) {
        made.why = u"its sign-in never came to the door after "_s + QString::fromLatin1(before.question) + u" "_s +
                   made.box->told.join(u' ');
    } else if (made.one->passwords() > 0) {
        made.why = u"its password went on another line"_s;
    }
    return made;
}

// `what`, from inside a loop of events that is begun here and goes on for some turns after it.
void inALoopBegunHere(const std::function<void()>& what)
{
    QEventLoop here;
    int turns = 0;
    QTimer turning;
    QObject::connect(&turning, &QTimer::timeout, &here, [&] {
        if (turns++ == 0) {
            what();
        } else if (turns > 20) {
            here.quit();
        }
    });
    turning.start(0);
    here.exec();
}

} // namespace

// A box that adds or changes a KVM of this PC's own wall, and lists what a Proxmox has, given up at the worst moments:
// its password goes to nobody any more once it is; and its driver, which may be on the stack just then, is there until
// it is done (CallsOut).
class TestBoxGivenUp : public QObject {
    Q_OBJECT

private slots:
    // Given up while the answer to the question right before the password is on its way.
    void nothingOfItsPasswordGoesOnceABoxIsGivenUp_data()
    {
        QTest::addColumn<QString>("family");
        QTest::addColumn<QString>("which");
        QTest::addColumn<bool>("gone");
        for (const QString& family : families()) {
            for (const char* const which : {"add", "change", "list"}) {
                if (QLatin1StringView(which) == "list"_L1 && family != "proxmox"_L1) {
                    continue;
                }
                for (const bool gone : {false, true}) {
                    const QByteArray name = family.toLatin1() + ", " + which + (gone ? ", gone" : ", given up");
                    QTest::newRow(name.constData()) << family << QString::fromLatin1(which) << gone;
                }
            }
        }
    }
    void nothingOfItsPasswordGoesOnceABoxIsGivenUp()
    {
        QFETCH(const QString, family);
        QFETCH(const QString, which);
        QFETCH(const bool, gone);
        const NotGivenUp seen = whereNobodyGivesItUp(family, which, false);
        QVERIFY2(seen.why.isEmpty(), qPrintable(seen.why));
        const Met::Before& before = seen.before;
        QVERIFY(!before.question.isEmpty());

        OwnWall own;
        const std::unique_ptr<Met> one = met(family);
        const auto held = std::make_shared<std::atomic<bool>>(true);
        one->holdFrom(before, held);
        const std::shared_ptr<Box> box = begun(which, own, *one);
        const QByteArray never = "never asked " + before.question + ", " + QByteArray::number(before.times);
        QVERIFY2(turnedUntil([&] { return one->isHolding(); }), never.constData());
        QCOMPARE(one->passwords(), 0);
        if (gone) {
            box->itself.reset();
        } else {
            box->giveUp();
        }
        held->store(false);

        // Until each of its lines has ended; or until the password came after all.
        if (!gone && which != "list"_L1 && !(family == "proxmox"_L1 && which == "add"_L1)) {
            QVERIFY(turnedUntil([&] { return !box->told.isEmpty(); }));
            QCOMPARE(box->told, QStringList{u"given_up"_s});
        }
        QCOMPARE(one->passwords(), 0);
        box->itself.reset();
        QVERIFY2(turnedUntil([&] { return one->linesThere() == 0 || one->passwords() > 0; }),
                 "neither its password came, nor did its lines end");
        QVERIFY2(one->passwords() == 0, ("its password went after " + before.question).constData());
        QVERIFY(box->told.size() <= 1);
        QCOMPARE(own.wall.kvms().size(), which == "change"_L1 ? 1 : 0);
    }

    // Given up while the line its sign-in is to go on is still being made, over TLS: the KVM is slow to let it in, and
    // nothing of it has gone. Nor does it once that line is let in, however late (a-6 of the recheck of 0.6.0: it went
    // then, seconds after Cancel), and it is counted as none that went.
    void nothingGoesOnALineThatWasStillBeingMadeAsItsBoxWasGivenUp_data()
    {
        QTest::addColumn<QString>("family");
        QTest::addColumn<QString>("which");
        QTest::addColumn<bool>("gone");
        for (const QString& family : onALineOfItsOwn()) {
            for (const char* const which : {"add", "change"}) {
                for (const bool gone : {false, true}) {
                    const QByteArray name = family.toLatin1() + ", " + which + (gone ? ", gone" : ", given up");
                    QTest::newRow(name.constData()) << family << QString::fromLatin1(which) << gone;
                }
            }
        }
    }
    void nothingGoesOnALineThatWasStillBeingMadeAsItsBoxWasGivenUp()
    {
        QFETCH(const QString, family);
        QFETCH(const QString, which);
        QFETCH(const bool, gone);
        OwnWall own;
        const AtTheDoor its = atTheDoor(family, which, own);
        QVERIFY2(its.why.isEmpty(), qPrintable(its.why));
        if (gone) {
            its.box->itself.reset();
        } else {
            its.box->giveUp();
        }
        its.one->door()->holdsThem = false;
        its.one->door()->letThemIn();

        // Until each of its lines has ended; or until the password came after all.
        QVERIFY2(turnedUntil([&] { return its.one->door()->callersThere() == 0 || its.one->passwords() > 0; }),
                 "neither its password came, nor did its lines end");
        QCOMPARE(its.one->passwords(), 0);
        QVERIFY(turnedUntil([&] { return own.pacing->saved().isEmpty(); }));
        if (!gone) {
            QVERIFY(turnedUntil([&] { return !its.box->told.isEmpty(); }));
            QCOMPARE(its.box->told, QStringList{u"given_up"_s});
        }
        QCOMPARE(own.wall.kvms().size(), which == "change"_L1 ? 1 : 0);
    }

    // The next sign-in to that KVM does not wait for the one that was given up, which is at its door yet; with the same
    // password, and the same code, which was not spent. And nothing of the first goes once it is let in.
    void theNextSignInWaitsForNoneThatNeverWent_data()
    {
        QTest::addColumn<QString>("family");
        QTest::addColumn<QString>("which");
        for (const QString& family : onALineOfItsOwn()) {
            for (const char* const which : {"add", "change"}) {
                QTest::newRow((family.toLatin1() + ", " + which).constData()) << family << QString::fromLatin1(which);
            }
        }
    }
    void theNextSignInWaitsForNoneThatNeverWent()
    {
        QFETCH(const QString, family);
        QFETCH(const QString, which);
        OwnWall own;
        const AtTheDoor its = atTheDoor(family, which, own);
        QVERIFY2(its.why.isEmpty(), qPrintable(its.why));
        its.box->giveUp();
        its.one->door()->holdsThem = false;
        // (Once the first says that it was given up: a turn of the loop later, as whoever goes on to the next sees it.)
        QVERIFY(turnedUntil([&] { return !its.box->told.isEmpty(); }));
        QCOMPARE(its.box->told, QStringList{u"given_up"_s});
        // (One code at a time for one KVM, and a second is refused, not kept waiting: so it is typed once the first is
        // over. That is while its line is at the door yet: as soon as Qt has said that this line is being made, which
        // may come a moment after the KVM saw it.)
        const core::KvmdCodes::SignIn there{{}, core::KvmdCodes::placeOf(QUrl(its.one->card().address))};
        QVERIFY2(turnedUntil([&] {
                     const bool free = own.codes->claim(there);
                     if (free) {
                         own.codes->release(there);
                     }
                     return free;
                 }),
                 "the code that was given up is being tried yet");
        QVERIFY(its.one->door()->atTheDoor() > 0);
        const std::shared_ptr<Box> next = begun(which, own, *its.one);
        QVERIFY2(turnedUntil([&] { return !next->told.isEmpty(); }), "it waited for the one that was given up");
        QCOMPARE(next->told, QStringList{u"yes"_s});
        QVERIFY(its.one->door()->atTheDoor() > 0);
        const int passwords = its.one->passwords();
        QVERIFY(passwords > 0);
        its.one->door()->letThemIn();
        next->itself.reset();
        QVERIFY(turnedUntil([&] { return its.one->door()->callersThere() == 0; }));
        QCOMPARE(its.one->passwords(), passwords);
    }

    // And where nobody gives it up, it goes as ever once the line it is to go on is let in late; or, of the families
    // whose sign-in goes on a line that others went on before it, where every line is.
    void aSignInWhoseLineIsLetInLateGoesAsEver_data()
    {
        QTest::addColumn<QString>("family");
        QTest::addColumn<QString>("which");
        for (const QString& family :
             {u"kvmd"_s, u"a kvmd with a code"_s, u"jetkvm"_s, u"redfish"_s, u"proxmox"_s, u"amt"_s}) {
            for (const char* const which : {"add", "change"}) {
                QTest::newRow((family.toLatin1() + ", " + which).constData()) << family << QString::fromLatin1(which);
            }
        }
    }
    void aSignInWhoseLineIsLetInLateGoesAsEver()
    {
        QFETCH(const QString, family);
        QFETCH(const QString, which);
        OwnWall own;
        if (onALineOfItsOwn().contains(family)) {
            const AtTheDoor its = atTheDoor(family, which, own);
            QVERIFY2(its.why.isEmpty(), qPrintable(its.why));
            QTimer::singleShot(300, this, [&its] {
                its.one->door()->holdsThem = false;
                its.one->door()->letThemIn();
            });
            QVERIFY(turnedUntil([&] { return !its.box->told.isEmpty(); }));
            QCOMPARE(its.box->told, QStringList{u"yes"_s});
            QVERIFY(its.one->passwords() > 0);
            return;
        }
        const std::unique_ptr<Met> one = met(family, true);
        one->door()->afterMs = 300;
        const std::shared_ptr<Box> box = begun(which, own, *one);
        QVERIFY(turnedUntil([&] { return !box->told.isEmpty(); }));
        QCOMPARE(box->told, QStringList{u"yes"_s});
        QVERIFY(one->passwords() > 0);
    }

    // Let go of from inside each call its driver makes out of itself: there and then, or in a loop of events that is
    // begun in there, as a box with a question of its own begins one.
    void aSignInThatIsLetGoOfFromInsideIsThereUntilItIsDone_data()
    {
        QTest::addColumn<QString>("family");
        QTest::addColumn<QString>("way");
        QTest::addColumn<bool>("loop");
        const auto row = [](const QString& family, const char* way) {
            for (const bool loop : {false, true}) {
                const QByteArray name = family.toLatin1() + ", " + way + (loop ? ", in a loop" : ", there");
                QTest::newRow(name.constData()) << family << QString::fromLatin1(way) << loop;
            }
        };
        for (const QString& family : families()) {
            row(family, "what it is");
            row(family, "its password is refused");
            row(family, "another certificate");
        }
        // (An engine's sign-in and a VNC server's wait without a word.)
        for (const char* const family : {"kvmd", "jetkvm", "redfish", "proxmox"}) {
            row(QString::fromLatin1(family), "it waits");
        }
        row(u"jetkvm"_s, "its own HTTPS");
        row(u"kvmd"_s, "a code is needed");
        row(u"kvmd"_s, "its code is refused");
        row(u"kvmd"_s, "its code is taken");
    }
    void aSignInThatIsLetGoOfFromInsideIsThereUntilItIsDone()
    {
        QFETCH(const QString, family);
        QFETCH(const QString, way);
        QFETCH(const bool, loop);
        OwnWall own;
        core::DriverPaces paces = own.paces().drivers();
        const bool otherCertificate = way == "another certificate"_L1;
        const std::unique_ptr<Met> one = met(family, otherCertificate);
        if (way == "its password is refused"_L1) {
            one->takesAnotherSecretOnly();
        }
        if (way.contains("code"_L1)) {
            MadeUpKvm& kvm = static_cast<MetKvmd&>(*one).kvm; // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
            kvm.asksForACode = true;
            kvm.codes = {u"123456"_s};
        }
        OneSignIn::Where where = one->where();
        if (otherCertificate) {
            where.certificate = core::testing::certificateOf("second");
        }

        std::unique_ptr<OneSignIn> signIn;
        QPointer<OneSignIn> there;
        int calls = 0;
        bool thereYet = false;
        const auto letGoOfIt = [&] {
            OneSignIn::letGo(std::move(signIn));
            thereYet = there != nullptr;
        };
        const auto fromInside = [&] {
            ++calls;
            if (loop) {
                inALoopBegunHere(letGoOfIt);
                thereYet = thereYet && there != nullptr;
            } else {
                letGoOfIt();
            }
        };

        // Another's sign-in with the same password is out, for the one that waits for it.
        const auto held = std::make_shared<std::atomic<bool>>(true);
        std::unique_ptr<OneSignIn> another;
        int anothers = 0;
        if (way == "it waits"_L1) {
            one->holdFromThePassword(held);
            another = std::move(OneSignIn::of(family, where, one->secret(), paces, {})).value();
            another->identify([&anothers](const base::Result<OneSignIn::Said>&) { ++anothers; });
            QVERIFY(turnUntil([&] { return one->passwords() == 1; }, longEnoughMs));
        }
        core::JetKvmDevice::TwinCheck twins;
        const StandIn itsHttps([](const Asked&) { return Answered(404, "Not Found", "text/plain"); }, tls("second"));
        if (way == "its own HTTPS"_L1) {
            paces.jetkvm.otherWay = [&itsHttps](const QUrl&) { return std::optional<QUrl>(itsHttps.address()); };
            twins = [&fromInside](const QUrl&, const core::KvmProbe::Found&) {
                fromInside();
                return std::optional<base::Error>(); // (nothing that would keep the password back by itself)
            };
        }
        const int before = one->passwords();

        base::Result<std::unique_ptr<OneSignIn>> made = OneSignIn::of(family, where, one->secret(), paces, twins);
        QVERIFY(made.ok());
        signIn = std::move(made).value();
        there = signIn.get();
        if (way == "its code is refused"_L1) {
            QString code = u"654321"_s;
            signIn->withCode(core::SecretText::takenFrom(code));
        } else if (way == "its code is taken"_L1) {
            QString code = u"123456"_s;
            signIn->withCode(core::SecretText::takenFrom(code));
        }
        if (way == "it waits"_L1) {
            connect(signIn.get(), &OneSignIn::waitsForAnotherSignIn, this, fromInside);
        }
        std::optional<QString> told;
        signIn->identify([&](const base::Result<OneSignIn::Said>& said) {
            told = codeOf(said);
            if (signIn != nullptr) {
                fromInside();
            }
        });
        QVERIFY2(turnUntil([&] { return calls == 1; }, longEnoughMs), "it never came to that");
        QVERIFY2(thereYet, "it was freed while it was on the stack");
        QVERIFY2(turnUntil([&] { return there == nullptr; }, longEnoughMs), "it was never freed");
        QCOMPARE(calls, 1);

        const bool saysWhatItIs = way == "what it is"_L1 || way == "its code is taken"_L1;
        if (saysWhatItIs) {
            QCOMPARE(told.value_or(u"nothing"_s), u"yes"_s);
        } else if (way == "it waits"_L1) {
            // (Its own went to nobody: the other's was the only one, and is told as ever.)
            QVERIFY(!told.has_value());
            QCOMPARE(one->passwords(), before);
            held->store(false);
            QVERIFY(turnUntil([&] { return anothers == 1; }, longEnoughMs));
        } else if (way == "its own HTTPS"_L1) {
            QCOMPARE(one->passwords(), 0);
        } else {
            QVERIFY(told.has_value() && *told != "yes"_L1);
        }
    }

    // The box itself is ended where the wall says aloud that it has changed, inside the answer of its driver.
    void aBoxMayEndWhereTheWallSaysItHasChanged_data()
    {
        QTest::addColumn<QString>("family");
        QTest::addColumn<QString>("which");
        QTest::addColumn<bool>("loop");
        for (const QString& family : families()) {
            for (const char* const which : {"add", "change"}) {
                for (const bool loop : {false, true}) {
                    const QByteArray name = family.toLatin1() + ", " + which + (loop ? ", in a loop" : ", there");
                    QTest::newRow(name.constData()) << family << QString::fromLatin1(which) << loop;
                }
            }
        }
    }
    void aBoxMayEndWhereTheWallSaysItHasChanged()
    {
        QFETCH(const QString, family);
        QFETCH(const QString, which);
        QFETCH(const bool, loop);
        // (A screen's line ends where something on it waited longer than DeviceLine::Limits::lateAfterMs to leave, a
        // quarter of a second, as where the PC stood still for that long; and its box is told so, with nothing changed.
        // Not what is looked at here: such a one is begun anew.)
        for (int tries = family == "vnc"_L1 ? 3 : 1;; --tries) {
            OwnWall own;
            const std::unique_ptr<Met> one = met(family);
            const std::shared_ptr<Box> box = begun(which, own, *one);
            int changes = 0;
            GoneLater<OneSignIn> signIns;
            connect(&own.wall, &LocalWall::changed, this, [&] {
                if (box->itself == nullptr || ++changes > 1) {
                    return;
                }
                const auto end = [&box] { box->itself.reset(); };
                if (loop) {
                    inALoopBegunHere(end);
                } else {
                    end();
                }
            });
            QVERIFY(turnUntil([&] { return box->itself == nullptr || !box->told.isEmpty(); }, longEnoughMs));
            if (tries > 1 && changes == 0 && !box->told.isEmpty()) {
                qInfo().noquote() << "begun anew: the box was told" << box->told.join(u' ');
                continue;
            }
            QCOMPARE(box->told, QStringList());
            QCOMPARE(changes, 1);
            QCOMPARE(own.wall.kvms().size(), 1);
            QCOMPARE(own.wall.kvms().constFirst().kind, family);
            QVERIFY2(turnUntil([&] { return one->linesThere() == 0; }, longEnoughMs), one->askedOnThem().constData());
            QCOMPARE(box->told, QStringList());
            QVERIFY2(signIns.times == 1, "it was freed while it was on the stack");
            return;
        }
    }

    // And the list of a Proxmox's guests, let go of from inside each answer its driver gives.
    void aListThatIsLetGoOfFromInsideIsThereUntilItIsDone_data()
    {
        QTest::addColumn<QString>("way");
        QTest::addColumn<bool>("loop");
        for (const char* const way : {"its guests", "a card's number", "its token is refused"}) {
            for (const bool loop : {false, true}) {
                const QByteArray name = QByteArray(way) + (loop ? ", in a loop" : ", there");
                QTest::newRow(name.constData()) << QString::fromLatin1(way) << loop;
            }
        }
    }
    void aListThatIsLetGoOfFromInsideIsThereUntilItIsDone()
    {
        QFETCH(const QString, way);
        QFETCH(const bool, loop);
        OwnWall own;
        const std::unique_ptr<Met> one = met(u"proxmox"_s);
        if (way == "its token is refused"_L1) {
            one->takesAnotherSecretOnly();
        }
        const OwnKvm card = one->card();
        if (way == "a card's number"_L1) {
            // (What stands under a card's number is read for the number it gives for itself.)
            QVERIFY(own.wall.add(card, one->secret()).ok());
        }
        auto adding = std::make_unique<ProxmoxAdding>(own.wall, own.paces().drivers());
        QStringList told;
        GoneLater<ProxmoxDevice> listers;
        const auto end = [&adding] { adding.reset(); };
        adding->list(ProxmoxAdding::Typed{card.address, card.user, one->secret(), QString()},
                     [&](const base::Result<ProxmoxAdding::Offered>& listed) {
                         told.append(codeOf(listed));
                         if (loop) {
                             inALoopBegunHere(end);
                         } else {
                             end();
                         }
                     });
        QVERIFY(turnUntil([&] { return adding == nullptr; }, longEnoughMs));
        QVERIFY2(turnUntil([&] { return one->linesThere() == 0; }, longEnoughMs), one->askedOnThem().constData());
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.constFirst() == "yes"_L1, way != "its token is refused"_L1);
        // (Where no card knows its certificate there are two: the first, let go of from inside its own answer as well,
        // was shown it, and the second is held to it.)
        QCOMPARE(listers.times, way == "a card's number"_L1 ? 1 : 2);
    }

    // How it is known, by itself: at rest it goes at once; under a call out of it, once the first of them has come
    // back; and where a deeper loop was begun under nobody knows what, once that has ended.
    void whatIsKnownToBeAtRestGoesAtOnceAndAnythingElseLater()
    {
        const auto made = [](QPointer<QObject>& there) {
            auto one = std::make_unique<QObject>();
            there = one.get();
            return one;
        };
        QPointer<QObject> there;
        {
            const CallsOut calls;
            QVERIFY(calls.isAtRest());
            QVERIFY(!calls.wasLetGo());
            calls.letGo(made(there));
            QVERIFY(there == nullptr);
            QVERIFY(calls.wasLetGo());
            calls.letGo(nullptr);
        }
        {
            // Two of its calls, one inside of the other.
            const CallsOut calls;
            bool afterTheInner = false;
            QTimer::singleShot(0, this, [&] {
                const CallsOut::Open outer(calls);
                inALoopBegunHere([&] {
                    const CallsOut::Open inner(calls);
                    calls.letGo(made(there));
                });
                afterTheInner = there != nullptr;
            });
            QVERIFY(turnUntil([&] { return calls.wasLetGo(); }, longEnoughMs));
            QVERIFY(afterTheInner);
            QVERIFY(turnUntil([&] { return there == nullptr; }, longEnoughMs));
        }
        {
            // No call of its is marked, and yet this is a loop somebody has begun since it was made.
            const CallsOut calls;
            bool atRest = true;
            bool inThatLoop = false;
            inALoopBegunHere([&] {
                atRest = calls.isAtRest();
                calls.letGo(made(there));
                inThatLoop = there != nullptr;
            });
            QVERIFY(!atRest);
            QVERIFY(inThatLoop);
            QVERIFY(there != nullptr);
            QVERIFY(turnUntil([&] { return there == nullptr; }, longEnoughMs));
        }
        {
            // (Made in a deeper loop than the one it is let go of in: at rest.)
            std::unique_ptr<CallsOut> calls;
            inALoopBegunHere([&] { calls = std::make_unique<CallsOut>(); });
            QVERIFY(calls != nullptr && calls->isAtRest());
        }
    }
};

QTEST_GUILESS_MAIN(TestBoxGivenUp)
#include "test_box_given_up.moc"
