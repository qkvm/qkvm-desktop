#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include <QByteArray>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QPointer>
#include <QSet>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QUrl>

#include <qkvm/base/result.h>
#include <qkvm/base/screen_changes.h>
#include <qkvm/core/amt_answers.h>
#include <qkvm/core/amt_asker.h>
#include <qkvm/core/amt_device.h>
#include <qkvm/core/amt_screen.h>
#include <qkvm/core/live.h>
#include <qkvm/core/server_types.h>
#include <qkvm/core/sign_in_pacing.h>

#include "amt_by_hand.h"
#include "busy_far_end.h"

// The screen of a PC with Intel AMT on this PC's own wall (docs/amt-design.md section 5, step 5, and step 9's
// refusal): its stills, its live, keys through it, its three views and its KVM switch, against the stand-in engine
// (amt_by_hand.h) on this PC's loopback address only, with each fault the step names. What went to the engine is read
// from the stand-in's own record of it (its redirections, sign-ins, sessions, keys and KVM changes), never from what
// the driver says of it.
using namespace Qt::StringLiterals;
namespace base = qkvm::base;
namespace core = qkvm::core;
namespace amt = qkvm::core::amt;
using core::AmtDevice;
using namespace qkvm::core::testing;

namespace {

// The waits of one test, as test_amt_device's: short to answer, sign-ins counted on a clock of the test's own.
struct Run {
    Run()
    {
        pacing = std::make_shared<core::SignInPacing>(core::SignInPacing::mostKept, [this] { return clockMs; });
        signIns = std::make_shared<core::AmtSignIns>([this] { return clockMs; });
    }
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;
    Run(Run&&) = delete;
    Run& operator=(Run&&) = delete;
    ~Run() = default;

    core::AmtAsker::Pace pace() const
    {
        core::AmtAsker::Pace made;
        made.connectWithinMs = connectWithinMs;
        made.quietMs = quietMs;
        made.signInQuietMs = 1500;
        made.transferMs = 2000;
        made.signInRetryMs = signInRetryMs;
        made.pacing = pacing;
        made.signIns = signIns;
        return made;
    }
    qint64 clockMs = 1'000'000;
    int signInRetryMs = 10'000; // (the wait after a sign-in that came to nothing, by the clock above)
    int connectWithinMs = 2000;
    int quietMs = 1500;
    std::shared_ptr<core::SignInPacing> pacing;
    std::shared_ptr<core::AmtSignIns> signIns;
};

// The web's times, made short; its redirection port where the stand-in has it (two above its own).
AmtDevice::Times quick(const AmtByHand& engine)
{
    AmtDevice::Times times;
    times.freshMs = 1000;
    times.retryLookMs = 400;
    times.hiccupMs = 4500;
    times.confirmWithinMs = 3000;
    times.confirmEveryMs = 200;
    times.followUpMs = {200, 400};
    core::AmtScreenTimes& screen = times.screen;
    screen.redirectionPorts = {{engine.port(), engine.port() + 2}};
    screen.limits.openingMs = 2000;
    screen.limits.handshakeMs = 3000;
    screen.limits.lookPaceMs = 100;
    screen.limits.livePaceMs = 50;
    screen.limits.idleMs = 5000;
    screen.limits.tickMs = 50;
    screen.limits.beforeStepMs = 700;
    screen.limits.beforeWithinMs = 3000;
    screen.limits.inputWaitMs = 3000;
    screen.stillRetryMs = 100;
    screen.stillWaitMs = 5000;
    screen.badHoldMs = 100;
    screen.inUseMostMs = 400;
    screen.bridgeMs = 3000;
    screen.kvmEveryMs = 0; // (read at every look)
    screen.offerWaitMs = 2500;
    screen.offerEveryMs = 100;
    return times;
}

// A certificate of the tests' own (tools/make_testdata.ps1), and its fingerprint, as a card pins it.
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

QString numberOf(const QByteArray& guid)
{
    return amt::ownNumber(QString::fromLatin1(guid));
}

// The driver of the engine's card, in this view, held to the PC it was added for.
std::unique_ptr<AmtDevice> driverOf(const AmtByHand& engine, const Run& run, const QString& view = u"stills"_s,
                                    const std::optional<AmtDevice::Times>& times = {})
{
    AmtDevice::Where where{QUrl(engine.address()), u"admin"_s, false, {}, numberOf(engine.guid), view};
    return std::make_unique<AmtDevice>(std::move(where), u"secret"_s, run.pace(), times.value_or(quick(engine)));
}

core::Status lookedAt(AmtDevice& device, int withinMs = 15'000)
{
    const QSignalSpy looked(&device, &core::OwnDevice::looked);
    device.look();
    if (!QTest::qWaitFor([&looked] { return !looked.isEmpty(); }, withinMs)) {
        // (A look that never ended says so, never what the one before it said: 030c-2-F10.)
        core::Status none;
        none.errorCode = u"test_no_look"_s;
        return none;
    }
    return device.status();
}

QString noScreenOf(const core::Status& said)
{
    return said.server.value_or(core::ServerReadings{}).noScreen;
}

bool can(const core::Status& said, const QString& what)
{
    return said.capabilities.value_or(QStringList{}).contains(what);
}

base::Result<core::Snapshot> snapshotOf(AmtDevice& device, int withinMs = 10'000)
{
    auto came = std::make_shared<std::optional<base::Result<core::Snapshot>>>();
    device.askSnapshot(320, [came](base::Result<core::Snapshot> made) { came->emplace(std::move(made)); });
    if (!QTest::qWaitFor([&came] { return came->has_value(); }, withinMs)) {
        return base::Error{"test", "nothing came"};
    }
    return **came;
}

// A card that is only shown: asked for its still until one comes (the first ask takes it, in the background).
base::Result<core::Snapshot> stillOf(AmtDevice& device, int withinMs = 15'000)
{
    QElapsedTimer took;
    took.start();
    base::Result<core::Snapshot> last = snapshotOf(device);
    while (!(last && last.value().still) && took.elapsed() < withinMs) {
        QTest::qWait(100);
        last = snapshotOf(device);
    }
    return last;
}

// A card in live KVM: asked until its picture comes (the first ask opens its session).
base::Result<core::Snapshot> shownOf(AmtDevice& device, int withinMs = 10'000)
{
    QElapsedTimer took;
    took.start();
    base::Result<core::Snapshot> last = snapshotOf(device);
    while (!last && took.elapsed() < withinMs) {
        QTest::qWait(100);
        last = snapshotOf(device);
    }
    return last;
}

// Asked for its still this long, whatever comes: what came last.
base::Result<core::Snapshot> askedFor(AmtDevice& device, int forMs)
{
    QElapsedTimer took;
    took.start();
    base::Result<core::Snapshot> last = snapshotOf(device);
    while (took.elapsed() < forMs) {
        QTest::qWait(100);
        last = snapshotOf(device);
    }
    return last;
}

using Came = std::shared_ptr<std::optional<base::Result<core::Done>>>;
Came pressing(AmtDevice& device, const core::Action& what)
{
    Came came = std::make_shared<std::optional<base::Result<core::Done>>>();
    device.act(what, [came](base::Result<core::Done> said) { came->emplace(std::move(said)); });
    return came;
}
base::Result<core::Done> pressed(AmtDevice& device, const core::Action& what, int withinMs = 20'000)
{
    const Came came = pressing(device, what);
    if (!QTest::qWaitFor([&came] { return came->has_value(); }, withinMs)) {
        return base::Error{"test", "nothing came"};
    }
    return **came;
}
base::Result<core::Done> pressed(AmtDevice& device, const QString& kind, int withinMs = 20'000)
{
    return pressed(device, core::Action::plain(kind), withinMs);
}

std::string codeOf(const base::Result<core::Done>& came)
{
    return came ? std::string("done") : came.error().code;
}
QString wordsOf(const base::Result<core::Done>& came)
{
    return came ? came.value().note : QString::fromStdString(came.error().message);
}
std::string codeOf(const base::Result<core::Snapshot>& came)
{
    return came ? std::string("picture") : came.error().code;
}
QString wordsOf(const base::Result<core::Snapshot>& came)
{
    return came ? QString() : QString::fromStdString(came.error().message);
}

// The rows of a still that are black from end to end: rows of a screen not drawn yet (no row of the stand-in's picture
// is black). -1 where it is not a still of a whole screen.
int blackRowsOf(const QByteArray& still)
{
    const std::optional<base::screen::Changes> read = base::screen::read(
        std::as_bytes(std::span<const char>(still.constData(), static_cast<std::size_t>(still.size()))));
    if (!read || !read->whole()) {
        return -1;
    }
    const std::size_t row = std::size_t{3} * static_cast<std::size_t>(read->width);
    int black = 0;
    for (int y = 0; y < read->height; ++y) {
        const std::span<const std::byte> pixels = read->pixels.subspan(static_cast<std::size_t>(y) * row, row);
        if (std::ranges::all_of(pixels, [](std::byte one) { return one == std::byte{0}; })) {
            ++black;
        }
    }
    return black;
}

// A live of the card's, opened; and whether, and how, it was refused.
struct Opened {
    std::unique_ptr<core::OwnLive> own;
    std::unique_ptr<core::Live> live;
    std::unique_ptr<QSignalSpy> closed;
    std::unique_ptr<QSignalSpy> pictures;
};
Opened liveOf(AmtDevice& device)
{
    Opened made;
    made.own = device.makeLive();
    made.live = made.own->open(core::Live::Need{});
    made.closed = std::make_unique<QSignalSpy>(made.live.get(), &core::Live::closed);
    made.pictures = std::make_unique<QSignalSpy>(made.live.get(), &core::Live::pictureCame);
    return made;
}

// Left Ctrl, as a live's keys are named (its place on a USB keyboard).
constexpr int leftCtrl = 0xE0;

// What came on a session (rfb_by_hand.h), and all of a wire for a check that failed.
using qkvm::rfb::tests::cameOn;
const char* listed(const std::vector<std::string>& wire)
{
    static std::string all;
    all.clear();
    for (const std::string& one : wire) {
        all += (all.empty() ? "" : ", ") + one;
    }
    return all.c_str();
}

// Keyboard and mouse of a live, asked for until it has them.
bool takesControl(core::Live& live, int withinMs = 15'000)
{
    QElapsedTimer took;
    took.start();
    while (!live.hasControl() && took.elapsed() < withinMs) {
        const QSignalSpy said(&live, &core::Live::controlChanged);
        live.askControl(true);
        static_cast<void>(QTest::qWaitFor([&said] { return !said.isEmpty(); }, withinMs));
    }
    return live.hasControl();
}

const QString healthOnly =
    u"This PC is set to health only: qKVM opens no KVM session to it. Its view can be changed in "
    u"its menu, under View."_s;
const QString otherEngine = u"Another engine answers on this PC's redirection port: it signs in in another realm than "
                            u"the engine that said it is this card's PC. Nothing was sent to it: no password, no key, "
                            u"and its screen is not shown."_s;
const QString inUse = u"In use by another viewer: Intel AMT gives its KVM to one viewer at a time, and another has it "
                      u"open (another qKVM, or Intel's or MeshCentral's tools). qKVM asks again now and then, not so "
                      u"often as to disturb that viewer."_s;

// Waits until `count` has stood still for a second, ten seconds at the most: what was on its way has come by then, on a
// loaded machine too (a fixed wait before a count was taken may end before the last of it came).
void steadyNow(const std::function<qsizetype()>& count)
{
    QElapsedTimer all;
    all.start();
    QElapsedTimer still;
    still.start();
    qsizetype last = count();
    while (still.elapsed() < 1000 && all.elapsed() < 10'000) {
        QTest::qWait(50);
        if (const qsizetype now = count(); now != last) {
            last = now;
            still.restart();
        }
    }
}

// The first turn of the loop the card's driver takes once a look said another PC answers, held until `meanwhile` is
// over: as where what `meanwhile` brings about is handled before that turn comes. `meanwhile` says whether it came
// about.
class TurnHeld : public QObject {
public:
    TurnHeld(AmtDevice& device, std::function<bool()> meanwhile) : m_device(&device), m_meanwhile(std::move(meanwhile))
    {
        device.installEventFilter(this);
    }
    ~TurnHeld() override
    {
        if (m_device != nullptr) {
            m_device->removeEventFilter(this);
        }
    }

    bool over() const { return m_over; }
    bool cameAbout() const { return m_cameAbout; }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (m_held || watched != m_device || event->type() != QEvent::MetaCall ||
            m_device->status().errorCode != u"another_machine"_s) {
            return false;
        }
        m_held = true;
        m_cameAbout = m_meanwhile();
        m_over = true;
        return m_device == nullptr; // (a driver let go of meanwhile has no turn to take)
    }

private:
    QPointer<AmtDevice> m_device;
    std::function<bool()> m_meanwhile;
    bool m_held = false;
    bool m_over = false;
    bool m_cameAbout = false;
};

// The keys of keysGoThroughItsKvm as the engine got them, whole and in their order (F12 of the outside code review of
// 0.4.0: a check of each key's moment let Control go down while b was still down): a down and up, b down and up,
// Ctrl+Alt+Del as one chord (Control and Alt down in either order, nothing else held, Delete down and up, the two let
// go of in either order), then c down and up, the mark of their end.
constexpr std::uint32_t controlKey = 0xFFE3U;
constexpr std::uint32_t altKey = 0xFFE9U;
constexpr std::uint32_t deleteKey = 0xFFFFU;
bool areTheKeysWanted(const QList<AmtByHand::Key>& keys)
{
    QList<std::pair<std::uint32_t, bool>> got;
    for (const AmtByHand::Key& key : keys) {
        got.append({key.keysym, key.down});
    }
    for (const bool controlFirst : {true, false}) {
        for (const bool controlUpFirst : {true, false}) {
            const std::uint32_t first = controlFirst ? controlKey : altKey;
            const std::uint32_t upFirst = controlUpFirst ? controlKey : altKey;
            const std::uint32_t second = first == controlKey ? altKey : controlKey;
            const std::uint32_t upSecond = upFirst == controlKey ? altKey : controlKey;
            QList<std::pair<std::uint32_t, bool>> wanted;
            for (const std::uint32_t key : {0x61U, 0x62U}) {
                wanted.append({key, true});
                wanted.append({key, false});
            }
            wanted.append({first, true});
            wanted.append({second, true});
            wanted.append({deleteKey, true});
            wanted.append({deleteKey, false});
            wanted.append({upFirst, false});
            wanted.append({upSecond, false});
            wanted.append({0x63U, true});
            wanted.append({0x63U, false});
            if (got == wanted) {
                return true;
            }
        }
    }
    return false;
}
QString namesOf(const QList<AmtByHand::Key>& keys)
{
    QStringList named;
    for (const AmtByHand::Key& key : keys) {
        named.append(QString::number(key.keysym, 16) + (key.down ? u" down"_s : u" up"_s));
    }
    return named.join(u", "_s);
}

} // namespace

class TestAmtScreen : public QObject {
    Q_OBJECT

private slots:
    // --- Stills: one short session each -------------------------------------------------------------------------

    // A card that is only shown has a still, taken in one short session: Intel's handshake with the saved password
    // (signed in once), RFB as the engine speaks it (its 4.0 greeting answered as 3.8, sixteen bits a pixel, Raw and
    // DesktopSize), the first frame, and the session let go of at once. The still is kept, with its age, and handed
    // out again without another session until it is due. A session the engine says it records is a session as any.
    void aStillIsOneShortSession_data()
    {
        QTest::addColumn<bool>("recorded");
        QTest::newRow("a session") << false;
        QTest::newRow("a session the engine records") << true;
    }
    void aStillIsOneShortSession()
    {
        QFETCH(bool, recorded);
        AmtByHand engine;
        engine.recorded = recorded;
        Run run;
        const auto device = driverOf(engine, run);
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"online"_s);
        QVERIFY(said.hasScreen);
        QVERIFY2(noScreenOf(said).isEmpty(), qPrintable(noScreenOf(said)));
        QCOMPARE(said.server.value_or(core::ServerReadings{}).amtView, u"stills"_s);
        for (const QString& one : {u"screen"_s, u"keys"_s, u"text"_s, u"live"_s, u"control"_s, u"kvm_off"_s}) {
            QVERIFY2(can(said, one), qPrintable(one));
        }
        QVERIFY(!can(said, u"kvm_on"_s));
        QCOMPARE(engine.redirections, 0); // (a look opens no session)

        const base::Result<core::Snapshot> first = snapshotOf(*device);
        QCOMPARE(codeOf(first), std::string("no_stream"));
        QCOMPARE(wordsOf(first), u"Waiting for the PC's screen"_s);
        const base::Result<core::Snapshot> still = stillOf(*device);
        QVERIFY2(still, qPrintable(wordsOf(still)));
        QVERIFY(still.value().still);
        QCOMPARE(still.value().ageSeconds, std::optional<int>(0));
        QVERIFY(!still.value().picture.isEmpty());
        QCOMPARE(engine.redirections, 1);
        QCOMPARE(engine.redirectionSignIns, 1);
        QCOMPARE(engine.redirectionRejections, 0);
        QCOMPARE(engine.kvmSessions, 1);
        QCOMPARE(engine.clientVersions, QList<QByteArray>{"RFB 003.008\n"});
        QCOMPARE(engine.pixelBits, QList<int>{16});
        QCOMPARE(engine.encodingsSaid, (QList<std::int32_t>{0, -223}));
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 3000); // (let go of: Intel's border on the PC goes)
        // Handed out again, as it is, without another session.
        const base::Result<core::Snapshot> again = snapshotOf(*device);
        QVERIFY(again && again.value().still);
        QCOMPARE(again.value().picture, still.value().picture);
        QTest::qWait(300);
        QCOMPARE(engine.redirections, 1);
        QVERIFY(engine.keys.isEmpty());
        QVERIFY(engine.powerChanges.isEmpty());
        QVERIFY(engine.kvmChanges.isEmpty());
    }

    // S1: a still is made of its session's first frame read whole, never of the part of it read so far. A real engine
    // sends a large screen over many reads: here its first picture's top half, and two seconds later the rest (or all
    // of its rows, and later the empty rectangle that ends its update, on a screen that then sends nothing more: no
    // other update tells of it), in a session the still opens or one that keys opened before it. The still that comes
    // holds the whole screen, no row of it black, from that one session. As the web's (amt.py _one_still: the client's
    // frames, its updates read whole).
    void aStillIsMadeOfAWholeFirstFrame_data()
    {
        QTest::addColumn<bool>("endsApart");
        QTest::addColumn<bool>("keysFirst");
        QTest::newRow("its rows in two writes") << false << false;
        QTest::newRow("the rectangle that ends its update apart") << true << false;
        QTest::newRow("its rows in two writes, in a session keys opened") << false << true;
    }
    void aStillIsMadeOfAWholeFirstFrame()
    {
        QFETCH(bool, endsApart);
        QFETCH(bool, keysFirst);
        AmtByHand engine;
        engine.firstPictureApartMs = 2000;
        engine.pictureEndsApart = endsApart;
        if (endsApart) {
            engine.sizeFirst = false;      // (its picture the answer to the first request)
            engine.answersChanges = false; // (a screen that does not change: nothing after that update)
        }
        Run run;
        // What its client had read whole as it read each piece, and as it made each still (F11 of the outside code
        // review of 0.4.0): seen where the client is, not where the engine wrote or a card was answered.
        struct Seen {
            std::atomic<bool> firstRectangleRead = false; // of its picture's update, the one that ends it still to come
            std::atomic<int> stills = 0;
            std::atomic<int> stillsOfAPart = 0; // made before an update that drew something was read whole
        };
        const auto seen = std::make_shared<Seen>();
        AmtDevice::Times times = quick(engine);
        times.screen.limits.readSeen = [seen](std::uint64_t updates, std::uint64_t frames, int left, bool still) {
            if (still) {
                ++seen->stills;
                if (updates == 0 || frames == 0) {
                    ++seen->stillsOfAPart;
                }
            } else if (frames == 0 && left == 1) {
                seen->firstRectangleRead = true;
            }
        };
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        if (keysFirst) {
            QCOMPARE(codeOf(pressed(*device, core::Action::press(u"KeyA"_s))), std::string("done"));
            QTRY_VERIFY_WITH_TIMEOUT(engine.updateRequests >= 2, 5000); // (its picture asked for: its top half came)
        }
        if (endsApart) {
            // (Every row there, and the rectangle that ends its update held for as long as the case likes: no still is
            // made of the rows alone meanwhile, and one is once it comes. F13 of the outside code review of 0.4.0:
            // a still made of them early and handed out late passed a count and a time looked at afterwards.)
            engine.holdsPictureEnd = true;
            const base::Result<core::Snapshot> first = snapshotOf(*device);
            QVERIFY(!(first && first.value().still));
            QTRY_VERIFY_WITH_TIMEOUT(engine.pictureEndHeld, 10'000);
            // (Its client has read the rectangle of rows whole, and waits for the one that ends the update.)
            QTRY_VERIFY_WITH_TIMEOUT(seen->firstRectangleRead, 10'000);
            QElapsedTimer held;
            held.start();
            while (held.elapsed() < 1500) {
                const base::Result<core::Snapshot> early = snapshotOf(*device);
                QVERIFY2(!(early && early.value().still), "a still handed out before its first frame was read whole");
                QTest::qWait(100);
            }
            QCOMPARE(seen->stills.load(), 0);
            QCOMPARE(engine.picturesEnded, 0);
            QVERIFY(engine.endThePicture());
        }
        const base::Result<core::Snapshot> still = stillOf(*device);
        QVERIFY2(still, qPrintable(wordsOf(still)));
        QVERIFY(still.value().still);
        QVERIFY(seen->stills >= 1);
        QCOMPARE(seen->stillsOfAPart.load(), 0);
        QCOMPARE(blackRowsOf(still.value().picture), 0);
        QCOMPARE(engine.kvmSessions, 1);
        // (Made once the second write of its first picture went: the rest of its rows, or the rectangle that ends its
        // update, held above. In that second case every row was there before, so only the rectangle tells a still
        // made too soon, 030c-2-F9.)
        QCOMPARE(engine.picturesEnded, 1);
    }

    // ...and where its first frame is not whole within the still's wait, no still is made: one that came to nothing,
    // its session let go of and another tried after the pause; the still kept from before is handed out as it was.
    void aFirstFrameNotWholeWithinTheWaitMakesNoStill()
    {
        AmtByHand engine;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.stillWaitMs = 1500;
        times.screen.stillEveryMs = 1000; // (a fresh still due again soon)
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const base::Result<core::Snapshot> kept = stillOf(*device);
        QVERIFY2(kept && kept.value().still, qPrintable(wordsOf(kept)));
        QCOMPARE(blackRowsOf(kept.value().picture), 0);
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 3000);
        engine.firstPictureApartMs = 60'000; // (from now on a session's first picture is never whole in time)
        const int sessions = engine.kvmSessions;
        const base::Result<core::Snapshot> later = askedFor(*device, 6000);
        QVERIFY2(later && later.value().still, qPrintable(wordsOf(later)));
        QCOMPARE(later.value().picture, kept.value().picture);
        QVERIFY2(engine.kvmSessions >= sessions + 2, qPrintable(QString::number(engine.kvmSessions - sessions)));
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 3000);
    }

    // S1, the live view's still the same: asked as its card asks while the first picture is half there, the first
    // picture that comes is the whole screen, no row of it black.
    void aLiveViewsStillIsMadeOfAWholeFirstFrame()
    {
        AmtByHand engine;
        engine.firstPictureApartMs = 2000;
        Run run;
        const auto device = driverOf(engine, run, u"live"_s);
        QVERIFY(lookedAt(*device).hasScreen);
        const base::Result<core::Snapshot> shown = shownOf(*device);
        QVERIFY2(shown, qPrintable(wordsOf(shown)));
        QVERIFY(!shown.value().still);
        QCOMPARE(blackRowsOf(shown.value().picture), 0);
    }

    // --- Step 9: no session where the PC would show a consent code, nor where anything is not known -------------

    // Where its KVM says no (consent asked for, client control mode, switched off, its listener off, switched off in
    // the MEBx, none at all), or what it says cannot be read (M3: not known is no yes), its card says why in the web's
    // words (User Consent's with where to change it first, C5) and how its KVM is: no session opens, nothing goes to
    // its redirection port (no code is ever shown on the PC), a still and the live are refused, and keys too. Its KVM
    // switch is offered where the engine can be asked.
    void noSessionWhereItsKvmSaysNo_data()
    {
        QTest::addColumn<int>("control");
        QTest::addColumn<int>("kvm");
        QTest::addColumn<bool>("consent");
        QTest::addColumn<bool>("listener");
        QTest::addColumn<QByteArray>("unreadable");
        QTest::addColumn<QString>("why");
        QTest::addColumn<QString>("how");
        QTest::addColumn<QString>("switches");
        const int enabled = static_cast<int>(AmtByHand::Kvm::Enabled);
        QTest::newRow("user consent on")
            << 2 << enabled << true << true << QByteArray()
            << u"User consent is on: set User Consent to None in the PC's MEBx to see its screen here. Intel AMT shows "
               u"a six-digit code on the PC's own screen for every remote screen session, which qKVM cannot type, so "
               u"it opens none; to see it now, use a tool that asks for the code while somebody at the PC reads it "
               u"out. Power and status work as they are."_s
            << u"KVM: enabled, consent required, admin control mode, over plain HTTP"_s << u"kvm_off"_s;
        QTest::newRow("client control mode")
            << 1 << enabled << false << true << QByteArray()
            << u"Client control mode: set the PC up again in admin control mode with user consent off (in its MEBx, "
               u"or with Intel's or MeshCentral's tools) to see its screen here. Intel AMT shows a six-digit code on "
               u"the PC's own screen for every remote screen session, which qKVM cannot type, so it opens none; to see "
               u"it now, use a tool that asks for the code while somebody at the PC reads it out. Power and status "
               u"work as they are."_s
            << u"KVM: enabled, consent required, client control mode, over plain HTTP"_s << u"kvm_off"_s;
        QTest::newRow("client control mode, its engine saying no consent is asked")
            << 1 << enabled << false << true << QByteArray("saysNoConsent")
            << u"Client control mode: set the PC up again in admin control mode with user consent off (in its MEBx, "
               u"or with Intel's or MeshCentral's tools) to see its screen here. Intel AMT shows a six-digit code on "
               u"the PC's own screen for every remote screen session, which qKVM cannot type, so it opens none; to see "
               u"it now, use a tool that asks for the code while somebody at the PC reads it out. Power and status "
               u"work as they are."_s
            << u"KVM: enabled, consent required, client control mode, over plain HTTP"_s << u"kvm_off"_s;
        QTest::newRow("switched off")
            << 2 << static_cast<int>(AmtByHand::Kvm::Disabled) << false << true << QByteArray()
            << u"Its KVM is switched off on its management engine. It can be switched on from this card's menu."_s
            << u"KVM: disabled, admin control mode, over plain HTTP"_s << u"kvm_on"_s;
        QTest::newRow("its listener off")
            << 2 << enabled << false << false << QByteArray()
            << u"Its KVM is switched off on its management engine. It can be switched on from this card's menu."_s
            << u"KVM: enabled, no consent needed, admin control mode, over plain HTTP"_s << u"kvm_on"_s;
        QTest::newRow("switched off in the MEBx")
            << 2 << static_cast<int>(AmtByHand::Kvm::Mebx) << false << true << QByteArray()
            << u"Its KVM is switched off in the PC's MEBx, which only somebody at the PC can change (Ctrl+P as it "
               u"starts)."_s
            << u"KVM: disabled in the MEBx, admin control mode, over plain HTTP"_s << QString();
        QTest::newRow("no KVM at all")
            << 2 << static_cast<int>(AmtByHand::Kvm::Absent) << false << true << QByteArray()
            << u"No remote screen on this PC: its Intel AMT has no KVM (vPro Essentials). Power and status work as "
               u"they are."_s
            << u"KVM: not on this machine (Essentials), admin control mode, over plain HTTP"_s << QString();
        QTest::newRow("whether consent is asked for unreadable")
            << 2 << enabled << false << true << QByteArray("OptInRequired")
            << u"Whether a session needs the code shown on the PC is not known, so none is opened."_s
            << u"KVM: enabled, consent not known, admin control mode, over plain HTTP"_s << u"kvm_off"_s;
        QTest::newRow("its control mode unreadable")
            << 2 << enabled << false << true << QByteArray("CurrentControlMode")
            << u"Which control mode the PC was set up in is not known, so no session is opened."_s
            << u"KVM: enabled, no consent needed, over plain HTTP"_s << u"kvm_off"_s;
        QTest::newRow("its KVM's state unreadable")
            << 2 << enabled << false << true << QByteArray("EnabledState")
            << u"Whether its KVM can be used is not known."_s
            << u"KVM: not known, admin control mode, over plain HTTP"_s << QString();
        QTest::newRow("its listener unreadable")
            << 2 << enabled << false << true << QByteArray("ListenerEnabled")
            << u"Whether its KVM can be used is not known."_s
            << u"KVM: enabled, no consent needed, admin control mode, over plain HTTP"_s << QString();
        // 3-F6: each of the four in a text not as written ("~": cleaned of a sign that cannot be shown), as unreadable.
        QTest::newRow("whether consent is asked for in a text not as written")
            << 2 << enabled << false << true << QByteArray("~OptInRequired")
            << u"Whether a session needs the code shown on the PC is not known, so none is opened."_s
            << u"KVM: enabled, consent not known, admin control mode, over plain HTTP"_s << u"kvm_off"_s;
        QTest::newRow("its control mode in a text not as written")
            << 2 << enabled << false << true << QByteArray("~CurrentControlMode")
            << u"Which control mode the PC was set up in is not known, so no session is opened."_s
            << u"KVM: enabled, no consent needed, over plain HTTP"_s << u"kvm_off"_s;
        QTest::newRow("its KVM's state in a text not as written")
            << 2 << enabled << false << true << QByteArray("~EnabledState")
            << u"Whether its KVM can be used is not known."_s
            << u"KVM: not known, admin control mode, over plain HTTP"_s << QString();
        QTest::newRow("its listener in a text not as written")
            << 2 << enabled << false << true << QByteArray("~ListenerEnabled")
            << u"Whether its KVM can be used is not known."_s
            << u"KVM: enabled, no consent needed, admin control mode, over plain HTTP"_s << QString();
    }
    void noSessionWhereItsKvmSaysNo()
    {
        QFETCH(int, control);
        QFETCH(int, kvm);
        QFETCH(bool, consent);
        QFETCH(bool, listener);
        QFETCH(QByteArray, unreadable);
        QFETCH(QString, why);
        QFETCH(QString, how);
        QFETCH(QString, switches);
        AmtByHand engine;
        engine.control = control;
        engine.kvm = static_cast<AmtByHand::Kvm>(kvm);
        engine.consent = consent;
        engine.listener = listener;
        if (unreadable == "saysNoConsent") {
            engine.sayInstead.insert("OptInRequired", "0"); // (Intel's rule says otherwise in client control mode)
            engine.sayInstead.insert("OptInPolicy", "false");
        } else if (unreadable.startsWith('~')) {
            engine.notAsWritten.insert(unreadable.mid(1));
            if (unreadable == "~OptInRequired") {
                engine.notAsWritten.insert("OptInPolicy");
            }
        } else if (!unreadable.isEmpty()) {
            engine.sayInstead.insert(unreadable, "maybe");
            if (unreadable == "OptInRequired") {
                engine.sayInstead.insert("OptInPolicy", "maybe"); // (both say it: neither can be read)
            }
        }
        Run run;
        const auto device = driverOf(engine, run);
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.state, u"online"_s);
        QVERIFY(!said.hasScreen);
        QCOMPARE(noScreenOf(said), u"%1 (%2)"_s.arg(why, how));
        for (const QString& one : {u"screen"_s, u"keys"_s, u"text"_s, u"live"_s, u"control"_s}) {
            QVERIFY2(!can(said, one), qPrintable(one));
        }
        QCOMPARE(can(said, u"kvm_on"_s), switches == u"kvm_on"_s);
        QCOMPARE(can(said, u"kvm_off"_s), switches == u"kvm_off"_s);
        QVERIFY(can(said, u"power"_s));

        const base::Result<core::Snapshot> still = askedFor(*device, 600);
        QCOMPARE(codeOf(still), std::string("no_picture"));
        QCOMPARE(wordsOf(still), why);
        const Opened live = liveOf(*device);
        QTRY_COMPARE(live.closed->size(), 1);
        QCOMPARE(live.closed->first().at(0).toString(), u"no_picture"_s);
        for (const core::Action& what : {core::Action::plain(u"ctrl_alt_del"_s), core::Action::press(u"KeyA"_s),
                                         core::Action::type(u"a"_s, false)}) {
            const base::Result<core::Done> came = pressed(*device, what);
            QCOMPARE(codeOf(came), std::string("no_picture"));
            QCOMPARE(wordsOf(came), why);
        }
        QTest::qWait(300);
        QCOMPARE(engine.redirections, 0);
        QCOMPARE(engine.redirectionSignIns, 0);
        QVERIFY(engine.consentSteps.isEmpty());
        QVERIFY(engine.kvmChanges.isEmpty());
        QVERIFY(engine.powerChanges.isEmpty());
        for (const auto& one : engine.requests) {
            QVERIFY2(one.first == "Get" || one.first == "Enumerate" || one.first == "Pull", one.first.constData());
        }
    }

    // Consent switched on after the look found it off: the engine refuses the session's start, before any sign-in
    // (no password goes, and the PC shows no code); the card says so, and the next look says why in its words.
    void consentSwitchedOnMeanwhileIsRefusedBeforeAnySignIn()
    {
        AmtByHand engine;
        engine.withoutConsentStatus = 1;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.kvmEveryMs = 600'000; // (read again after the refusal, not because it is due)
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        engine.consent = true;
        const base::Result<core::Snapshot> still = askedFor(*device, 1500);
        QVERIFY(!still);
        QVERIFY(engine.refusedForConsent >= 1);
        QCOMPARE(engine.redirectionSignIns, 0);
        QCOMPARE(engine.kvmSessions, 0);
        QVERIFY(engine.consentSteps.isEmpty());
        const core::Status said = lookedAt(*device);
        QVERIFY(!said.hasScreen);
        QVERIFY2(noScreenOf(said).startsWith(u"User consent is on: "_s), qPrintable(noScreenOf(said)));
        const int refused = engine.redirections;
        static_cast<void>(askedFor(*device, 500));
        QCOMPARE(engine.redirections, refused);
    }

    // --- Which PC its session goes to (H1, and another PC under the address) ------------------------------------

    // Under a name two engines answer to (this PC's two loopback addresses, "localhost", the same ports): the session
    // goes to the address the engine that said which PC it is answered at, and to no other: the other gets no line, no
    // password, no session. Each way round.
    void itsSessionGoesWhereItsPcAnswered_data()
    {
        QTest::addColumn<bool>("toV6");
        QTest::newRow("to 127.0.0.1, ::1 beside it") << false;
        QTest::newRow("to ::1, 127.0.0.1 beside it") << true;
    }
    void itsSessionGoesWhereItsPcAnswered()
    {
        QFETCH(bool, toV6);
        AmtByHand onV4;
        QVERIFY(onV4.isListening());
        AmtByHand onV6({}, {}, AmtByHand::Where{QHostAddress(QHostAddress::LocalHostIPv6), onV4.port()});
        QVERIFY2(onV6.isListening(), "another engine at ::1, at the first's ports");
        AmtByHand& goneTo = toV6 ? onV6 : onV4;
        AmtByHand& beside = toV6 ? onV4 : onV6;
        const QHostAddress at(toV6 ? QHostAddress::LocalHostIPv6 : QHostAddress::LocalHost);
        Run run;
        AmtDevice::Times times = quick(onV4);
        QStringList names;
        times.screen.lookUp = [at, &names](const QString& name, QObject* context,
                                           const std::function<void(QList<QHostAddress>)>& found) {
            names.append(name);
            QTimer::singleShot(0, context, [found, at] { found({at}); });
        };
        QUrl address(onV4.address());
        address.setHost(u"localhost"_s);
        AmtDevice::Where where{address, u"admin"_s, false, {}, numberOf(onV4.guid), u"stills"_s};
        AmtDevice device(std::move(where), u"secret"_s, run.pace(), times);
        QVERIFY(lookedAt(device).hasScreen);
        const qsizetype besideAsked = beside.stand->asked.size();
        const base::Result<core::Snapshot> still = stillOf(device);
        QVERIFY2(still, qPrintable(wordsOf(still)));
        QCOMPARE(goneTo.redirections, 1);
        QCOMPARE(goneTo.redirectionSignIns, 1);
        QCOMPARE(beside.redirections, 0);
        QCOMPARE(beside.redirectionSignIns, 0);
        // (Which PC answers was asked there too, and nowhere else.)
        QCOMPARE(beside.stand->asked.size(), besideAsked);
        QVERIFY(std::ranges::any_of(goneTo.stand->asked, [&at](const auto& one) { return one.at == at; }));
        QVERIFY(!names.isEmpty());
        QVERIFY(std::ranges::all_of(names, [](const QString& name) { return name == u"localhost"_s; }));
    }

    // A name whose first address answers nothing: the next is tried, each asked which PC it is there as ever, and the
    // session goes to the first that answers (M2). Each way round. Where the first that answers is another PC's,
    // nothing goes; and where the first takes the whole handshake's bound, the next is not tried, and the try under
    // way ends at the bound too (N2): the next session is asked for long before its question's own bound.
    void itsSessionTriesEachAddressOfItsName_data()
    {
        QTest::addColumn<bool>("toV6"); // the engine that answers at ::1, the silent address 127.0.0.1
        QTest::addColumn<int>("how");   // 0 its own engine, 1 another PC's, 2 the first held past the whole bound
        QTest::newRow("::1 silent, then 127.0.0.1") << false << 0;
        QTest::newRow("127.0.0.1 silent, then ::1") << true << 0;
        QTest::newRow("::1 silent, then another PC at 127.0.0.1") << false << 1;
        QTest::newRow("::1 held past the whole bound, 127.0.0.1 not tried") << false << 2;
    }
    void itsSessionTriesEachAddressOfItsName()
    {
        QFETCH(bool, toV6);
        QFETCH(int, how);
        std::optional<AmtByHand> onV4;
        onV4.emplace();
        QVERIFY(onV4->isListening());
        std::optional<AmtByHand> onV6;
        onV6.emplace(std::nullopt, std::nullopt,
                     AmtByHand::Where{QHostAddress(QHostAddress::LocalHostIPv6), onV4->port()});
        QVERIFY2(onV6->isListening(), "another engine at ::1, at the first's ports");
        const quint16 port = onV4->port();
        const QByteArray number = onV4->guid;
        AmtByHand& answers = toV6 ? *onV6 : *onV4;
        // (Windows takes some 2 s to say a connection to a loopback port is refused: the session's within its bounds.)
        const QHostAddress v4(QHostAddress::LocalHost);
        const QHostAddress v6(QHostAddress::LocalHostIPv6);
        const QList<QHostAddress> order = toV6 ? QList<QHostAddress>{v4, v6} : QList<QHostAddress>{v6, v4};
        Run run;
        run.connectWithinMs = 6000;
        run.quietMs = how == 2 ? 8000 : 1500;
        AmtDevice::Times times = quick(answers);
        times.screen.redirectionPorts = {{port, port + 2}};
        times.screen.limits.beforeWithinMs = how == 2 ? 1000 : 10'000; // (2: far shorter than its question's, 8 s)
        times.screen.stillWaitMs = 12'000;
        int lookUps = 0;
        times.screen.lookUp = [order, &lookUps](const QString& /*name*/, QObject* context,
                                                const std::function<void(QList<QHostAddress>)>& found) {
            ++lookUps;
            QTimer::singleShot(0, context, [found, order] { found(order); });
        };
        QUrl address(answers.address());
        address.setHost(u"localhost"_s);
        AmtDevice device(AmtDevice::Where{address, u"admin"_s, false, {}, numberOf(number), u"stills"_s}, u"secret"_s,
                         run.pace(), times);
        QVERIFY(lookedAt(device).hasScreen); // (by the name, both there: the look's own asker is steps 1 to 4's)
        if (how != 2) {
            (toV6 ? onV4 : onV6).reset(); // (nothing answers there now)
        }
        if (how == 0) {
            const base::Result<core::Snapshot> still = stillOf(device);
            QVERIFY2(still && still.value().still, qPrintable(wordsOf(still)));
            QCOMPARE(answers.redirections, 1);
            QCOMPARE(answers.redirectionSignIns, 1);
            return;
        }
        const int reads = answers.numberReads;
        const int lookedUp = lookUps;
        if (how == 1) {
            answers.guid = "11112222333344445555666677778888"; // (its realm and its password the same)
        } else {
            onV6->troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{.stalls = true});
        }
        const base::Result<core::Snapshot> still = askedFor(device, 4000);
        QVERIFY(!still);
        QCOMPARE(answers.redirections, 0);
        QCOMPARE(answers.redirectionSignIns, 0);
        if (how == 1) {
            QVERIFY(answers.numberReads > reads); // (asked, and refused)
        } else {
            QCOMPARE(answers.numberReads, reads); // (never asked: the bound ran out at ::1)
            QCOMPARE(onV6->redirections, 0);
            QVERIFY2(lookUps - lookedUp >= 2, qPrintable(QString::number(lookUps - lookedUp)));
            onV6->letGo();
        }
    }

    // Its sessions go first where its PC last said it is this card's, by its look or by a session; not where a session
    // that came to nothing tried last (N3). Its name: ::1, then 127.0.0.1.
    void aSessionTriesFirstWhereItsPcAnsweredLast()
    {
        AmtByHand onV4;
        QVERIFY(onV4.isListening());
        AmtByHand onV6({}, {}, AmtByHand::Where{QHostAddress(QHostAddress::LocalHostIPv6), onV4.port()});
        QVERIFY2(onV6.isListening(), "another engine at ::1, at the first's ports");
        Run run;
        AmtDevice::Times times = quick(onV4);
        times.screen.limits.beforeWithinMs = 10'000;
        times.screen.stillEveryMs = 300; // (a still due again soon: a session each)
        times.screen.lookUp = [](const QString& /*name*/, QObject* context,
                                 const std::function<void(QList<QHostAddress>)>& found) {
            QTimer::singleShot(0, context, [found] {
                found({QHostAddress(QHostAddress::LocalHostIPv6), QHostAddress(QHostAddress::LocalHost)});
            });
        };
        const auto silent = [](AmtByHand& engine) {
            engine.troubles.insert("challenge", AmtByHand::Trouble{.stalls = true}); // (takes the line, says nothing)
            engine.troubles.insert("*", AmtByHand::Trouble{.stalls = true});
        };
        const auto back = [](AmtByHand& engine) {
            engine.troubles.clear();
            engine.letGo();
        };
        QUrl address(onV4.address());
        address.setHost(u"localhost"_s);
        AmtDevice device(AmtDevice::Where{address, u"admin"_s, false, {}, numberOf(onV4.guid), u"stills"_s},
                         u"secret"_s, run.pace(), times);
        const auto stillFrom = [&device](AmtByHand& engine, int redirections) {
            QElapsedTimer took;
            took.start();
            while (engine.redirections < redirections && took.elapsed() < 15'000) {
                static_cast<void>(snapshotOf(device));
                QTest::qWait(100);
            }
            return engine.redirections == redirections;
        };
        // Its look found its PC at 127.0.0.1, past ::1, which said nothing: its session goes there first.
        silent(onV6);
        QVERIFY(lookedAt(device).hasScreen);
        qsizetype asked = onV6.stand->asked.size();
        QVERIFY(stillFrom(onV4, 1));
        QCOMPARE(onV6.stand->asked.size(), asked);
        // 127.0.0.1 says nothing now, ::1 is its PC's again: a session finds it there, past 127.0.0.1.
        back(onV6);
        silent(onV4);
        QVERIFY(stillFrom(onV6, 1));
        // Neither says anything: a session tries both, and comes to nothing (asked for until it has tried both, then
        // no more, and its last question there runs out: 1.5 s).
        silent(onV6);
        const qsizetype beforeV4 = onV4.stand->asked.size();
        const qsizetype beforeV6 = onV6.stand->asked.size();
        QElapsedTimer took;
        took.start();
        while ((onV4.stand->asked.size() == beforeV4 || onV6.stand->asked.size() == beforeV6) &&
               took.elapsed() < 10'000) {
            static_cast<void>(snapshotOf(device));
            QTest::qWait(100);
        }
        QVERIFY(onV4.stand->asked.size() > beforeV4);
        QVERIFY(onV6.stand->asked.size() > beforeV6);
        QTest::qWait(2500);
        // ::1 answers again: the next session goes there first, and asks nothing at 127.0.0.1.
        back(onV6);
        asked = onV4.stand->asked.size();
        QVERIFY(stillFrom(onV6, 2));
        QCOMPARE(onV4.stand->asked.size(), asked);
        QCOMPARE(onV4.redirections, 1);
        onV4.letGo();
    }

    // A session's way let go of while its question which PC answers is held (its still waited for past its time), and
    // the next asked while the name has moved to the PC's other address: the next waits for the first to end, makes
    // its asker only then, and goes where the name is now; nothing is left waiting, and the card answers after (M1).
    void aWayLetGoOfEndsBeforeTheNextMakesItsAsker()
    {
        AmtByHand onV4;
        QVERIFY(onV4.isListening());
        AmtByHand onV6({}, {}, AmtByHand::Where{QHostAddress(QHostAddress::LocalHostIPv6), onV4.port()});
        QVERIFY2(onV6.isListening(), "another engine at ::1, at the first's ports");
        Run run;
        AmtDevice::Times times = quick(onV4);
        times.screen.stillWaitMs = 1000; // (shorter than its held question's own bound: 1.5 s quiet)
        bool moved = false;              // (the name at 127.0.0.1 until the first way's question is held there)
        int lookUps = 0;
        times.screen.lookUp = [&moved, &lookUps](const QString& /*name*/, QObject* context,
                                                 const std::function<void(QList<QHostAddress>)>& found) {
            ++lookUps;
            const QHostAddress at(moved ? QHostAddress::LocalHostIPv6 : QHostAddress::LocalHost);
            QTimer::singleShot(0, context, [found, at] { found({at}); });
        };
        QUrl address(onV4.address());
        address.setHost(u"localhost"_s);
        AmtDevice device(AmtDevice::Where{address, u"admin"_s, false, {}, numberOf(onV4.guid), u"stills"_s},
                         u"secret"_s, run.pace(), times);
        QVERIFY(lookedAt(device).hasScreen);
        const qsizetype asked = onV4.requests.size();
        onV4.troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{.stalls = true});
        static_cast<void>(snapshotOf(device));
        QTRY_VERIFY(onV4.requests.size() > asked); // (the first way's question which PC answers, held at 127.0.0.1)
        const int lookedUp = lookUps;
        moved = true;
        const base::Result<core::Snapshot> still = stillOf(device, 15'000);
        QVERIFY2(still && still.value().still, qPrintable(wordsOf(still)));
        QVERIFY(lookUps > lookedUp);
        QVERIFY(onV6.redirections >= 1);
        QCOMPARE(onV4.redirections, 0);
        QCOMPARE(onV4.redirectionSignIns, 0);
        // And the card is not left busy: a look is answered.
        onV4.troubles.remove("CIM_ComputerSystemPackage");
        onV4.letGo();
        const QSignalSpy looked(&device, &core::OwnDevice::looked);
        device.look();
        QTRY_VERIFY_WITH_TIMEOUT(!looked.isEmpty(), 10'000);
    }

    // A way queued behind another question of the card's (its look's, held) and let go of before its turn: when the
    // turn comes it asks nothing, not even which PC answers (M1).
    void aWayLetGoOfInItsQueueAsksNothing()
    {
        AmtByHand engine;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.stillWaitMs = 500; // (shorter than the held question's own bound: 1.5 s quiet)
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        engine.troubles.insert("CIM_AssociatedPowerManagementService", AmtByHand::Trouble{.stalls = true});
        const qsizetype asked = engine.requests.size();
        const QSignalSpy looked(device.get(), &core::OwnDevice::looked);
        device->look();
        QTRY_VERIFY(engine.requests.size() > asked); // (its look's power read, held: the card's turn with it)
        const int reads = engine.numberReads;
        static_cast<void>(snapshotOf(*device)); // (a still: its way waits for the turn, and is let go of at 0.5 s)
        QTRY_VERIFY_WITH_TIMEOUT(!looked.isEmpty(), 10'000); // (the held read given up on: the turn given back)
        QTest::qWait(500);
        QCOMPARE(engine.numberReads, reads);
        QCOMPARE(engine.redirections, 0);
        engine.letGo();
    }

    // Over TLS, as an engine's 16993 and 16995: the session's line holds the certificate the card is known by, under
    // its name; another one on the redirection port is sent nothing, not even Intel's first bytes, and the card says so
    // (L2 of the outside review of step 5).
    void aSessionOverTlsHoldsItsCertificate_data()
    {
        QTest::addColumn<bool>("another");
        QTest::newRow("the card's certificate") << false;
        QTest::newRow("another certificate on its redirection port") << true;
    }
    void aSessionOverTlsHoldsItsCertificate()
    {
        QFETCH(bool, another);
        AmtByHand engine(tlsOf("first"), another ? std::optional<Tls>(tlsOf("second")) : std::nullopt);
        QVERIFY(engine.isListening());
        Run run;
        // (A still's wait longer than the test waits: a still that ends, ends with its session.)
        AmtDevice::Times times = quick(engine);
        times.screen.stillWaitMs = 60'000;
        AmtDevice device(AmtDevice::Where{QUrl(engine.address()), u"admin"_s, true, fingerprintOf("first"),
                                          numberOf(engine.guid), u"stills"_s},
                         u"secret"_s, run.pace(), times);
        QVERIFY(lookedAt(device).hasScreen);
        if (!another) {
            const base::Result<core::Snapshot> still = stillOf(device);
            QVERIFY2(still && still.value().still, qPrintable(wordsOf(still)));
            QCOMPARE(engine.redirections, 1);
            QCOMPARE(engine.redirectionSignIns, 1);
            return;
        }
        // Its session ends as the certificate is shown, and its still with it, not at the still's wait: a second
        // session is tried once the first one's hold is over (each one a TLS handshake begun there).
        QElapsedTimer took;
        took.start();
        base::Result<core::Snapshot> still = snapshotOf(device);
        while (engine.redirectionHandshakes < 2 && took.elapsed() < 20'000) {
            QTest::qWait(100);
            still = snapshotOf(device);
        }
        QVERIFY2(engine.redirectionHandshakes >= 2, qPrintable(QString::number(engine.redirectionHandshakes)));
        // The card says why while that stands (the words the still is refused in are the card's, refusedNow).
        while (!(!still && still.error().code == "no_picture") && took.elapsed() < 25'000) {
            QTest::qWait(50);
            still = snapshotOf(device);
        }
        QVERIFY(!still);
        QCOMPARE(still.error().code, std::string("no_picture"));
        QCOMPARE(QString::fromStdString(still.error().message),
                 u"Its redirection port: certificate does not match the one saved for this device"_s);
        // Nothing of Intel's handshake went.
        QCOMPARE(engine.redirections, 0);
        QCOMPARE(engine.redirectionSignIns, 0);
    }

    // The pause after a session that came to nothing is over, and the port may be asked again: the card still says why
    // there is no screen, until a session is let in, and that its picture may be asked for, or none ever would be.
    void whatKeepsItsScreenAwayIsSaidUntilASessionIsLetIn_data()
    {
        QTest::addColumn<bool>("another");
        QTest::newRow("another certificate on its redirection port") << true;
        QTest::newRow("its engine starts no session") << false;
    }
    void whatKeepsItsScreenAwayIsSaidUntilASessionIsLetIn()
    {
        QFETCH(bool, another);
        AmtByHand engine(another ? std::optional<Tls>(tlsOf("first")) : std::nullopt,
                         another ? std::optional<Tls>(tlsOf("second")) : std::nullopt);
        QVERIFY(engine.isListening());
        if (!another) {
            engine.startStatus = 1;
        }
        Run run;
        AmtDevice device(AmtDevice::Where{QUrl(engine.address()), u"admin"_s, another,
                                          another ? fingerprintOf("first") : QByteArray(), numberOf(engine.guid),
                                          u"stills"_s},
                         u"secret"_s, run.pace(), quick(engine));
        QVERIFY(lookedAt(device).hasScreen);
        static_cast<void>(snapshotOf(device));
        QTRY_VERIFY_WITH_TIMEOUT(!noScreenOf(device.status()).isEmpty(), 15'000);
        const QString reason = noScreenOf(device.status());
        if (another) {
            QCOMPARE(reason, u"Its redirection port: certificate does not match the one saved for this device"_s);
        }
        for (int tries = 0; tries < 3; ++tries) {
            QTRY_VERIFY_WITH_TIMEOUT(device.status().hasScreen, 15'000);
            QCOMPARE(noScreenOf(device.status()), reason);
            QCOMPARE(noScreenOf(lookedAt(device)), reason);
            // (Asked for, tried, and refused again: said all that while.)
            QStringList otherwise;
            const auto refusedAgain = [&] {
                static_cast<void>(snapshotOf(device));
                const core::Status now = device.status();
                if (noScreenOf(now) != reason) {
                    otherwise.append(u'"' + noScreenOf(now) + u'"');
                }
                return !now.hasScreen;
            };
            QVERIFY(QTest::qWaitFor(refusedAgain, 15'000));
            QVERIFY2(otherwise.isEmpty(), qPrintable(otherwise.join(u" | "_s)));
        }
        if (another) {
            QCOMPARE(engine.redirectionSignIns, 0);
            return;
        }
        engine.startStatus.reset();
        const base::Result<core::Snapshot> still = stillOf(device);
        QVERIFY2(still && still.value().still, qPrintable(wordsOf(still)));
        const core::Status well = lookedAt(device);
        QCOMPARE(noScreenOf(well), QString());
        QVERIFY(well.hasScreen);
    }

    // But what an engine refuses as its PC starts says nothing of the next session: gone with the pause. (Of a PC seen
    // off, and switched on by somebody else. One that runs at the first look was not switched on just now: above.)
    void whatAStartingPcsEngineRefusesIsNotHeldAgainstIt()
    {
        AmtByHand engine;
        engine.power = 8;
        engine.startStatus = 1;
        Run run;
        const auto device = driverOf(engine, run);
        QCOMPARE(lookedAt(*device).state, u"no_signal"_s);
        engine.power = 2;
        QTRY_VERIFY_WITH_TIMEOUT(lookedAt(*device).hasScreen, 15'000);
        static_cast<void>(snapshotOf(*device));
        QTRY_VERIFY_WITH_TIMEOUT(!noScreenOf(device->status()).isEmpty(), 15'000);
        QTRY_VERIFY_WITH_TIMEOUT(device->status().hasScreen, 15'000);
        QCOMPARE(noScreenOf(device->status()), QString());
    }

    // T24: a card held to its engine's own certificate keeps first-use binding where it remembers no number: it takes
    // the first its engine gives, says it, and holds to it from then on (another PC that takes the address, its engine
    // with the same certificate as after a new lease, is sent nothing, and its number is not taken); where its engine
    // gives none, or does not let this account read it, a press goes by the engine's word, as on the web, its line held
    // to that certificate; one said in a way that cannot be read is neither (M3). (One that is not so held takes
    // nothing: test_amt_device.)
    void aCardPinnedByItsOwnCertificateKeepsFirstUseBinding_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("a number") << 0;
        QTest::newRow("no number") << 1;
        QTest::newRow("its number not to be read by this account") << 2;
        QTest::newRow("its number twice") << 3;
    }
    void aCardPinnedByItsOwnCertificateKeepsFirstUseBinding()
    {
        QFETCH(int, how);
        AmtByHand engine(tlsOf("first"));
        QVERIFY(engine.isListening());
        const QString number = numberOf(engine.guid);
        if (how == 1) {
            engine.guid.clear();
        } else if (how == 2) {
            engine.troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{AmtByHand::Odd::Fault});
        } else if (how == 3) {
            engine.reshaped.insert("PlatformGUID", AmtByHand::Shape::Twice);
        }
        Run run;
        AmtDevice device(
            AmtDevice::Where{QUrl(engine.address()), u"admin"_s, true, fingerprintOf("first"), QString(), u"stills"_s},
            u"secret"_s, run.pace(), quick(engine));
        QSignalSpy known(&device, &AmtDevice::knownAs);
        if (how == 3) {
            const base::Result<core::Done> came = pressed(device, u"atx_reset"_s);
            QCOMPARE(codeOf(came), std::string("another_machine"));
            QCOMPARE(wordsOf(came), AmtDevice::unreadableNumber());
            QCOMPARE(lookedAt(device).errorCode, u"another_machine"_s);
            QVERIFY(engine.powerChanges.isEmpty());
            QVERIFY(known.isEmpty());
            QVERIFY(device.where().machine.isEmpty());
            return;
        }
        if (how != 0) {
            QCOMPARE(lookedAt(device).state, u"online"_s);
            QCOMPARE(codeOf(pressed(device, u"atx_reset"_s)), std::string("done"));
            QCOMPARE(engine.powerChanges.size(), 1);
            QTest::qWait(100);
            QVERIFY(known.isEmpty());
            QVERIFY(device.where().machine.isEmpty());
            return;
        }
        QCOMPARE(lookedAt(device).state, u"online"_s);
        QTRY_COMPARE(known.size(), 1);
        QCOMPARE(known.at(0).at(0).toString(), QString());
        QCOMPARE(known.at(0).at(1).toString(), number);
        QCOMPARE(device.where().machine, number);
        QCOMPARE(codeOf(pressed(device, u"atx_reset"_s)), std::string("done"));
        QCOMPARE(engine.powerChanges.size(), 1);
        // Held to it: another PC that takes the address (right after the press asked which PC answers) is sent nothing.
        engine.newLease = AmtByHand::Lease{};
        QCOMPARE(codeOf(pressed(device, u"atx_reset"_s)), std::string("another_machine"));
        QCOMPARE(engine.leasesTaken, 1);
        QCOMPARE(engine.powerChanges.size(), 1);
        QTest::qWait(100);
        QCOMPARE(known.size(), 1);
        QCOMPARE(device.where().machine, number);
    }

    // Another PC took the address between the question which PC answers and the session's start: its engine signs in
    // on the redirection port in its own realm, and nothing of the password goes to it. Another engine that answers on
    // that port alone, the same. The card says so in the web's words.
    void anotherEngineOnItsRedirectionPortIsSentNothing_data()
    {
        QTest::addColumn<int>("how"); // 0 another PC took the address, 1 another realm, 2 another number
        QTest::newRow("another PC took the address") << 0;
        QTest::newRow("another engine on its redirection port") << 1;
        QTest::newRow("another PC's number, in the same realm") << 2;
    }
    void anotherEngineOnItsRedirectionPortIsSentNothing()
    {
        QFETCH(int, how);
        AmtByHand engine;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.badHoldMs = 4000; // (its refusal stands while the card is looked at)
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        if (how == 0) {
            engine.newLease = AmtByHand::Lease{}; // (at the next read of which PC it is: the session's)
        } else if (how == 1) {
            engine.redirectionRealm = "Digest:C0C0C0C0C0C0C0C0C0C0C0C0C0C0C0C0";
        } else {
            engine.guid = "11112222333344445555666677778888"; // (its realm and its password the same)
        }
        const base::Result<core::Snapshot> still = askedFor(*device, 1500);
        QVERIFY(!still);
        if (how == 2) {
            // Which PC answers is asked before its redirection port is opened at all.
            QCOMPARE(engine.redirections, 0);
        } else {
            QVERIFY(engine.redirections >= 1);
        }
        QCOMPARE(engine.redirectionSignIns, 0);
        QCOMPARE(engine.kvmSessions, 0);
        if (how == 1) {
            const core::Status said = lookedAt(*device);
            QVERIFY(!said.hasScreen);
            QCOMPARE(noScreenOf(said), otherEngine);
        } else {
            // The next look finds the other PC: nothing of this card's is opened to it.
            const core::Status said = lookedAt(*device);
            QCOMPARE(said.errorCode, u"another_machine"_s);
            const int seen = engine.redirections;
            static_cast<void>(askedFor(*device, 500));
            QCOMPARE(engine.redirections, seen);
        }
    }

    // --- Each step of Intel's handshake held, late, or cut: bounded, and nothing waits ---------------------------

    void eachStepOfItsHandshakeIsBounded_data()
    {
        QTest::addColumn<int>("step");
        QTest::addColumn<int>("fault"); // 0 held, 1 late past a step's bound, 2 cut, 3 late within it
        const QList<std::pair<AmtByHand::Step, const char*>> steps{
            {AmtByHand::Step::Start, "start"},         {AmtByHand::Step::Kinds, "sign-in kinds"},
            {AmtByHand::Step::Challenge, "challenge"}, {AmtByHand::Step::Verdict, "verdict"},
            {AmtByHand::Step::KvmGoing, "KVM going"},  {AmtByHand::Step::Greeting, "RFB greeting"}};
        for (const auto& [step, name] : steps) {
            for (const auto& [fault, how] :
                 QList<std::pair<int, const char*>>{{0, "held"}, {1, "late"}, {2, "cut"}, {3, "a little late"}}) {
                QTest::newRow(qPrintable(u"%1, %2"_s.arg(QString::fromLatin1(name), QString::fromLatin1(how))))
                    << static_cast<int>(step) << fault;
            }
        }
    }
    void eachStepOfItsHandshakeIsBounded()
    {
        QFETCH(int, step);
        QFETCH(int, fault);
        AmtByHand engine;
        Run run;
        run.signInRetryMs = 300; // (shorter than the longest a password can be out: 2 times 5.5 s)
        // (The whole handshake's bound, and a still's wait, past the longest the test waits below: one that went
        // unbounded would end only at those, at 40 s, and no second session would begin within the wait; L4.)
        AmtDevice::Times times = quick(engine);
        times.screen.limits.beforeWithinMs = 40'000;
        times.screen.stillWaitMs = 42'000;
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const auto at = static_cast<AmtByHand::Step>(step);
        if (fault == 0) {
            engine.stallAt = at;
        } else if (fault == 2) {
            engine.hangUpAt = at;
        } else {
            engine.slowAt = at;
            engine.slowMs = fault == 1 ? 4000 : 300;
        }
        if (fault == 3) {
            const base::Result<core::Snapshot> still = stillOf(*device, 10'000);
            QVERIFY2(still && still.value().still, qPrintable(wordsOf(still)));
            QCOMPARE(engine.kvmSessions, 1);
            return;
        }
        // Not waited for past its bounds (a step 0.7 s, RFB's own 3 s): the session that met it is given up on, and
        // the next still is tried, in a few seconds, long before any other bound would end it; and no still came
        // meanwhile.
        QElapsedTimer took;
        took.start();
        bool pictured = false;
        while (engine.redirections < 2 && took.elapsed() < 30'000) {
            const base::Result<core::Snapshot> one = snapshotOf(*device);
            pictured = pictured || static_cast<bool>(one);
            QTest::qWait(100);
        }
        QVERIFY2(engine.redirections >= 2, qPrintable(QString::number(took.elapsed())));
        QVERIFY(!pictured);
        // A cut before the password went, or after it was taken, is no refusal of the password; no key went. One that
        // went and was answered neither yes nor no is not sent again meanwhile (its sign-in's hold, on both ports).
        QVERIFY(engine.keys.isEmpty());
        QCOMPARE(engine.redirectionRejections, 0);
        if (at < AmtByHand::Step::Verdict) {
            QCOMPARE(engine.redirectionSignIns, 0);
        } else if (at == AmtByHand::Step::Verdict) {
            QTest::qWait(500);
            QCOMPARE(engine.redirectionSignIns, 1);
        }
        engine.letGo();
        engine.stallAt.reset();
        engine.slowAt.reset();
        engine.hangUpAt.reset();
        if (at == AmtByHand::Step::Verdict) {
            // A password that went unanswered is held back from its session's end, as a sign-in that came to nothing
            // (the web's): nothing goes while that stands, by the pacing's clock; once it is over, and long before the
            // password could have been out, the next still signs in again.
            QTest::qWait(1500);
            QCOMPARE(engine.redirectionSignIns, 1);
            run.clockMs += 1000;
        }
        // And it is not given up on: once well, a still comes.
        const base::Result<core::Snapshot> later = stillOf(*device, 10'000);
        QVERIFY2(later && later.value().still, qPrintable(wordsOf(later)));
    }

    // The whole of Intel's handshake has a bound of its own, beside each step's: one step late within its own bound,
    // but past the whole's, ends the session too.
    void theWholeHandshakeIsBoundedToo()
    {
        AmtByHand engine;
        Run run;
        // (A step's bound, and a still's wait, past the longest the test waits below: the challenge held, only the
        // whole's bound can end the session within it; L4.)
        AmtDevice::Times times = quick(engine);
        times.screen.limits.beforeStepMs = 40'000;
        times.screen.limits.beforeWithinMs = 1500;
        times.screen.stillWaitMs = 42'000;
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        engine.stallAt = AmtByHand::Step::Challenge;
        QElapsedTimer took;
        took.start();
        bool pictured = false;
        while (engine.redirections < 2 && took.elapsed() < 30'000) {
            pictured = pictured || static_cast<bool>(snapshotOf(*device));
            QTest::qWait(100);
        }
        QVERIFY2(engine.redirections >= 2, qPrintable(QString::number(took.elapsed())));
        QVERIFY(!pictured);
        QCOMPARE(engine.redirectionSignIns, 0);
        engine.letGo();
    }

    // --- Another viewer -----------------------------------------------------------------------------------------

    // Another viewer has its KVM: the engine says "in use" (older ones) or resets a second session before anything of
    // the password goes (newer ones, which the engine's own state says). The card says so in the web's words, asks
    // again now and then, and once a look finds the KVM idle, a still comes.
    void anotherViewersSessionIsWaitedOut_data()
    {
        QTest::addColumn<int>("second");
        QTest::newRow("in use") << static_cast<int>(AmtByHand::Second::InUse);
        QTest::newRow("reset") << static_cast<int>(AmtByHand::Second::Reset);
    }
    void anotherViewersSessionIsWaitedOut()
    {
        QFETCH(int, second);
        AmtByHand engine;
        engine.secondSession = static_cast<AmtByHand::Second>(second);
        Run run;
        const auto device = driverOf(engine, run);
        engine.kvmOpen = 1; // (another viewer's session)
        QVERIFY(lookedAt(*device).hasScreen);
        static_cast<void>(askedFor(*device, 1500));
        QVERIFY(engine.sessionsRefused >= 1);
        QCOMPARE(engine.redirectionSignIns, 0);
        QTRY_COMPARE_WITH_TIMEOUT(noScreenOf(lookedAt(*device)), inUse, 5000);
        const base::Result<core::Snapshot> refused = snapshotOf(*device);
        QCOMPARE(codeOf(refused), std::string("in_use"));
        // Asked again now and then: not at every ask.
        const int refusals = engine.sessionsRefused;
        static_cast<void>(askedFor(*device, 1000));
        QVERIFY2(engine.sessionsRefused - refusals <= 4,
                 qPrintable(QString::number(engine.sessionsRefused - refusals)));
        // Its session is over: a look finds the KVM idle, and a still comes.
        engine.kvmOpen = 0;
        QVERIFY(lookedAt(*device).hasScreen);
        const base::Result<core::Snapshot> still = stillOf(*device);
        QVERIFY2(still && still.value().still, qPrintable(wordsOf(still)));
        QCOMPARE(engine.kvmSessions, 1);
    }

    // --- The PC starting, and the engine's own time for a session -----------------------------------------------

    // While the PC starts, its engine answers nothing on the redirection port: after some tries the card says the PC is
    // starting, and once it answers, a still comes.
    void aStartingPcIsSaidStarting()
    {
        AmtByHand engine;
        engine.power = 8;
        engine.startingForMs = 60'000;
        Run run;
        const auto device = driverOf(engine, run);
        QCOMPARE(lookedAt(*device).state, u"no_signal"_s);
        QCOMPARE(codeOf(pressed(*device, u"power_on"_s)), std::string("done"));
        QVERIFY(lookedAt(*device).hasScreen);
        const QString starting = u"The PC is starting, and its engine is too busy for a KVM session meanwhile"_s;
        QElapsedTimer took;
        took.start();
        core::Status said;
        while (took.elapsed() < 10'000) {
            static_cast<void>(snapshotOf(*device));
            said = lookedAt(*device);
            if (noScreenOf(said) == starting) {
                break;
            }
            QTest::qWait(100);
        }
        QCOMPARE(noScreenOf(said), starting);
        QVERIFY(!said.hasScreen);
        QVERIFY(engine.startsUnanswered >= 3);
        QCOMPARE(engine.redirectionSignIns, 0);
        engine.startingForMs = 0;
        QTRY_VERIFY_WITH_TIMEOUT(lookedAt(*device).hasScreen, 15'000);
        const base::Result<core::Snapshot> still = stillOf(*device, 15'000);
        QVERIFY2(still && still.value().still, qPrintable(wordsOf(still)));
    }

    // Live KVM: the engine ends a session at its own time (SessionTimeout); that is no failure, the last picture stands
    // in meanwhile, and the next session opens at once.
    void theEnginesOwnTimeForASessionIsNoFailure()
    {
        AmtByHand engine;
        engine.sessionTimeoutMinutes = 1;
        engine.sessionLastsMs = 1500;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.timeoutSlackMs = 59'500; // (a minute, made 1.5 s)
        const auto device = driverOf(engine, run, u"live"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        QVERIFY(shownOf(*device));
        QElapsedTimer took;
        took.start();
        int pictures = 0;
        while (took.elapsed() < 5000) {
            const base::Result<core::Snapshot> one = snapshotOf(*device);
            QVERIFY2(one, qPrintable(wordsOf(one)));
            QVERIFY(!one.value().still);
            ++pictures;
            QTest::qWait(100);
        }
        QVERIFY(pictures > 10);
        QVERIFY(engine.sessionsTimedOut >= 2);
        QVERIFY(engine.kvmSessions >= 3);
        const core::Status after = lookedAt(*device);
        QVERIFY2(after.errorCode != u"test_no_look"_s, "the look never ended"); // (no pass by a timeout: 030c-2-F10)
        QVERIFY(noScreenOf(after).isEmpty());
    }

    // 2-F7: the last picture stands in for the moments the next session takes only where it is itself no older than
    // those moments (the web's BRIDGE): one made long before the engine ended its session is not handed out as the
    // screen. Its age passes on the driver's own clock; the sessions after the first never show a whole first picture,
    // so none is made of them, and the last picture made is the one that grows old.
    void anOldPictureDoesNotStandInForTheNextSession()
    {
        AmtByHand engine;
        engine.sessionTimeoutMinutes = 1;
        engine.sessionLastsMs = 2000;
        Run run;
        QElapsedTimer real;
        real.start();
        qint64 jumped = 0;
        AmtDevice::Times times = quick(engine);
        times.screen.timeoutSlackMs = 59'500; // (a minute, made 0.5 s)
        times.steadyMs = [&real, &jumped] { return real.elapsed() + jumped; };
        const auto device = driverOf(engine, run, u"live"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const base::Result<core::Snapshot> shown = shownOf(*device);
        QVERIFY2(shown && !shown.value().still, qPrintable(wordsOf(shown)));
        QTRY_COMPARE_WITH_TIMEOUT(engine.sessionsTimedOut, 1, 10'000);
        engine.firstPictureApartMs = 60'000; // (from now on a session's first picture is never whole in time)
        // (The engine counts its session ended as it hangs up; until the driver has seen its line end, a picture asked
        // for is of that session, which it still holds, and made then, so the last picture made, and as young as any:
        // the debug build with its checks of memory asked so on 2026-12-18. Asked for until the next session is under
        // way, which comes only once that one is over, no picture is made after this.)
        QElapsedTimer took;
        took.start();
        while (engine.kvmSessions < 2 && took.elapsed() < 10'000) {
            static_cast<void>(snapshotOf(*device));
            QTest::qWait(100);
        }
        QVERIFY2(engine.kvmSessions >= 2, "the session after the one ended did not begin");
        const int atTheJump = engine.kvmSessions;
        // The last picture made grows older than the moments a next session takes; this session ends at the engine's
        // time as the first did, the next begins, and no picture stands in, all along. (An old picture standing in
        // would answer once this one ended, before the next began, and after.)
        jumped += times.screen.bridgeMs + 1000;
        took.restart();
        qint64 nextAt = -1;
        while ((nextAt < 0 || took.elapsed() - nextAt < 1500) && took.elapsed() < 15'000) {
            const base::Result<core::Snapshot> one = snapshotOf(*device);
            QVERIFY2(!one, "a picture older than the moments a next session takes stood in for it");
            if (nextAt < 0 && engine.kvmSessions > atTheJump) {
                nextAt = took.elapsed();
            }
            QTest::qWait(100);
        }
        QVERIFY2(nextAt >= 0, "the session after the second did not begin");
        QVERIFY(engine.sessionsTimedOut >= 2);
        // Its first picture whole again, the next session's own picture comes.
        engine.firstPictureApartMs = 0;
        const base::Result<core::Snapshot> next = shownOf(*device, 15'000);
        QVERIFY2(next && !next.value().still, qPrintable(wordsOf(next)));
    }

    // --- Its views ----------------------------------------------------------------------------------------------

    // Live KVM holds its session while its card is shown; stills let go of each at once; health only opens none, and
    // set so, lets go of every session, a live's too, in the web's words.
    void itsViewsHoldWhatTheySay()
    {
        AmtByHand engine;
        Run run;
        const auto device = driverOf(engine, run, u"live"_s);
        QVERIFY(lookedAt(*device).hasScreen);
        const base::Result<core::Snapshot> shown = shownOf(*device);
        QVERIFY2(shown, qPrintable(wordsOf(shown)));
        QVERIFY(!shown.value().still);
        QTest::qWait(500);
        QCOMPARE(engine.kvmOpen, 1);
        // Stills: the session goes.
        device->setView(u"stills"_s);
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 3000);
        QCOMPARE(lookedAt(*device).server.value_or(core::ServerReadings{}).amtView, u"stills"_s);
        // A live holds one; health only ends it, and opens none.
        const Opened live = liveOf(*device);
        QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 5000);
        QCOMPARE(engine.kvmOpen, 1);
        device->setView(u"health"_s);
        QTRY_COMPARE(live.closed->size(), 1);
        QCOMPARE(live.closed->first().at(0).toString(), u"no_picture"_s);
        QCOMPARE(live.closed->first().at(1).toString(), healthOnly);
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 3000);
        const core::Status said = lookedAt(*device);
        QCOMPARE(said.server.value_or(core::ServerReadings{}).amtView, u"health"_s);
        QCOMPARE(noScreenOf(said), healthOnly);
        QVERIFY(!said.hasScreen);
        const int sessions = engine.kvmSessions;
        const base::Result<core::Snapshot> refused = askedFor(*device, 500);
        QCOMPARE(codeOf(refused), std::string("no_picture"));
        QCOMPARE(wordsOf(refused), healthOnly);
        QCOMPARE(codeOf(pressed(*device, core::Action::press(u"KeyA"_s))), std::string("no_picture"));
        const Opened another = liveOf(*device);
        QTRY_COMPARE(another.closed->size(), 1);
        QTest::qWait(300);
        QCOMPARE(engine.kvmSessions, sessions);
        // A view that is none is not taken.
        device->setView(u"films"_s);
        QCOMPARE(lookedAt(*device).server.value_or(core::ServerReadings{}).amtView, u"health"_s);
    }

    // --- Keys through its KVM -----------------------------------------------------------------------------------

    // Keys, text and Ctrl+Alt+Del go through a session of its KVM, half a second after its handshake (the engine
    // drops what comes sooner): all of them come.
    void keysGoThroughItsKvm()
    {
        AmtByHand engine;
        Run run;
        const auto device = driverOf(engine, run);
        QVERIFY(lookedAt(*device).hasScreen);
        QCOMPARE(codeOf(pressed(*device, core::Action::press(u"KeyA"_s))), std::string("done"));
        QCOMPARE(codeOf(pressed(*device, core::Action::type(u"b"_s, false))), std::string("done"));
        QCOMPARE(codeOf(pressed(*device, u"ctrl_alt_del"_s)), std::string("done"));
        // (A key after them, whose letting go marks the end of what the engine got of them: they go in turn, on one
        // line. A wait of 300 ms was no such mark: F12 of the outside code review of 0.4.0.)
        QCOMPARE(codeOf(pressed(*device, core::Action::press(u"KeyC"_s))), std::string("done"));
        QTRY_VERIFY(!engine.keys.isEmpty() && engine.keys.constLast().keysym == 0x63U && !engine.keys.constLast().down);
        QCOMPARE(engine.keysDropped, 0);
        QCOMPARE(engine.kvmSessions, 1);
        // (Each down and let go of again, Alt among them, 030c-2-F12; in that order, and Ctrl+Alt+Del as one chord:
        // Control and Alt held, whichever went first, and nothing else, while Delete goes down and up again; no key
        // let go of that was not down; nothing held at the end, 2-F12 and 030e-2-F12. What the engine got, whole.)
        QVERIFY2(areTheKeysWanted(engine.keys), qPrintable(namesOf(engine.keys)));
        // (And the check tells from them the keys the review named, Control down before b was let go of.)
        QVERIFY(!areTheKeysWanted({{0x61U, true},
                                   {0x61U, false},
                                   {0x62U, true},
                                   {controlKey, true},
                                   {0x62U, false},
                                   {altKey, true},
                                   {deleteKey, true},
                                   {deleteKey, false},
                                   {altKey, false},
                                   {controlKey, false},
                                   {0x63U, true},
                                   {0x63U, false}}));
    }

    // (The outside security review of 0.3.0, 6-F2; another PC is sent no key: the design's section 1.) A live of the
    // card's holds keyboard and mouse; then another PC answers at the address (another number for its PC), and a look
    // finds it. A key and a pointer move said to the live as the look is said (before the live ends: they are held by
    // it), and again after: none of them reaches the engine; the live ends in the card's words for that, and its
    // session is let go of (before: the session stayed open, and they went to it).
    void aLiveEndsAndSendsNothingOnceALookFindsAnotherPc()
    {
        AmtByHand engine;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.aboutMs = 0; // (which PC it is, read at every look)
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const Opened live = liveOf(*device);
        QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 5000);
        const QSignalSpy control(live.live.get(), &core::Live::controlChanged);
        live.live->askControl(true);
        QTRY_VERIFY_WITH_TIMEOUT(!control.isEmpty() && control.constLast().at(0).toBool(), 10000);
        // (Its keys go, once the engine takes them: half a second after the handshake.)
        QElapsedTimer tried;
        tried.start();
        while (engine.keys.size() < 2 && tried.elapsed() < 10000) {
            live.live->key(0x04, true);
            live.live->key(0x04, false);
            QTest::qWait(200);
        }
        QVERIFY(engine.keys.size() >= 2);
        steadyNow([&engine] { return engine.keys.size() + engine.pointers.size(); });
        const qsizetype keys = engine.keys.size();
        const qsizetype pointers = engine.pointers.size();
        // As the look is said: the live still has keyboard and mouse then.
        bool heldAsSaid = false;
        bool openAsSaid = false;
        const QMetaObject::Connection said = connect(device.get(), &core::OwnDevice::looked, this, [&] {
            if (openAsSaid || device->status().errorCode != u"another_machine"_s) {
                return;
            }
            openAsSaid = live.closed->isEmpty() && live.live->hasControl();
            live.live->key(0x05, true);
            heldAsSaid = !live.live->hasControl();
            live.live->pointerAt(1000, 1000);
            live.live->key(0x05, false);
        });
        engine.guid = "11112222333344445555666677778888"; // (its realm and its password the same)
        QCOMPARE(lookedAt(*device).errorCode, u"another_machine"_s);
        disconnect(said);
        live.live->key(0x06, true);
        live.live->pointerAt(2000, 2000);
        live.live->key(0x06, false);
        QTest::qWait(500);
        QCOMPARE(engine.keys.size(), keys);
        QCOMPARE(engine.pointers.size(), pointers);
        QTRY_COMPARE(live.closed->size(), 1);
        QCOMPARE(live.closed->first().at(0).toString(), u"another_machine"_s);
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 3000);
        QVERIFY2(openAsSaid, "the live had ended before the look was said: this case no longer sees its keys held");
        QVERIFY(heldAsSaid);
    }

    // A typing under way when a look finds another PC at the address is stopped, its answer says it did not go through,
    // and no key goes after it, though most of the text was still to come (6-F2).
    void aTypingUnderWayStopsOnceALookFindsAnotherPc()
    {
        AmtByHand engine;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.aboutMs = 0; // (which PC it is, read at every look)
        times.screen.limits.keysAtOnce = 2;
        times.screen.limits.piecePauseMs = 40;
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const QString text(300, u'a');
        const Came typed = pressing(*device, core::Action::type(text, false));
        QTRY_VERIFY_WITH_TIMEOUT(engine.keys.size() >= 10, 10000);
        QVERIFY(!typed->has_value());
        engine.guid = "11112222333344445555666677778888";
        QCOMPARE(lookedAt(*device).errorCode, u"another_machine"_s);
        QTRY_VERIFY_WITH_TIMEOUT(typed->has_value(), 10000);
        QCOMPARE(codeOf(typed->value_or(core::Done{})), std::string("another_machine"));
        const qsizetype after = engine.keys.size();
        QTest::qWait(600);
        QCOMPARE(engine.keys.size(), after);
        QVERIFY2(after < 2 * text.size(), qPrintable(QString::number(after)));
    }

    // A live open when a look finds another PC at the address ends, and its session is let go of, though a look finds
    // the card's own PC there again before the turn of the loop that lets it go; a key said to it meanwhile is held,
    // and its turn lost (6-F2, as its verify found it open: the session was kept, and the live with it, its turn lost).
    void aLiveEndsOnceALookFindsAnotherPcThoughItsOwnAnswersBeforeThatTurn()
    {
        AmtByHand engine;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.aboutMs = 0; // (which PC it is, read at every look)
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const Opened live = liveOf(*device);
        QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 5000);
        const QSignalSpy control(live.live.get(), &core::Live::controlChanged);
        live.live->askControl(true);
        QTRY_VERIFY_WITH_TIMEOUT(!control.isEmpty() && control.constLast().at(0).toBool(), 10000);
        QVERIFY(engine.kvmOpen >= 1);
        const QByteArray itsOwn = engine.guid;
        bool heldAtOnce = false;
        const TurnHeld held(*device, [&] {
            live.live->key(0x05, true);
            heldAtOnce = !live.live->hasControl();
            engine.guid = itsOwn;
            return QTest::qWaitFor([&] { return lookedAt(*device).state == u"online"_s; }, 20000);
        });
        engine.guid = "11112222333344445555666677778888"; // (its realm and its password the same)
        static_cast<void>(lookedAt(*device));
        QTRY_VERIFY2_WITH_TIMEOUT(held.over(), "no look found another PC", 20000);
        QVERIFY2(held.cameAbout(), "no look found its own PC again before that turn");
        QVERIFY(heldAtOnce);
        QTRY_COMPARE(live.closed->size(), 1);
        QCOMPARE(live.closed->first().at(0).toString(), u"another_machine"_s);
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 3000);
    }

    // --- What a session the engine ended left down (0.6.0) ------------------------------------------------------

    // The engine ends a session at its own time, every few minutes, whatever is down then: the finger that lets go
    // afterwards says it to nobody, and what the engine does with a key its client left down nobody has tried. The next
    // session lets go of it first, once the engine takes keys. Nobody holds it by then: keyboard and mouse went with
    // the session, and whoever takes them again and presses has that after it.
    void whatAnEndedSessionLeftDownIsLetGoOfFirstOnTheNext_data()
    {
        QTest::addColumn<bool>("pressedAgain");
        QTest::newRow("nothing pressed after it") << false;
        QTest::newRow("the same pressed again after it") << true;
    }
    void whatAnEndedSessionLeftDownIsLetGoOfFirstOnTheNext()
    {
        QFETCH(bool, pressedAgain);
        AmtByHand engine;
        engine.sessionTimeoutMinutes = 1;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.timeoutSlackMs = 60'000; // (whenever it ends one, that is its time)
        const auto device = driverOf(engine, run, u"live"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const Opened live = liveOf(*device);
        QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 10000);
        const int first = engine.kvmSessions;
        QVERIFY(takesControl(*live.live));
        live.live->pointerAt(16384, 16384);
        live.live->button(1, true);
        live.live->key(leftCtrl, true);
        QTRY_COMPARE_WITH_TIMEOUT(cameOn(first, engine.wire).size(), std::size_t{3}, 10000);
        const std::vector<std::string> down = cameOn(first, engine.wire);
        QVERIFY2(down.at(1).starts_with("pointer 1 at "), down.at(1).c_str());
        const std::string there = down.at(1).substr(std::string_view("pointer 1 at ").size());
        QCOMPARE(down.at(2), std::string("key ffe3 down"));
        const QSignalSpy control(live.live.get(), &core::Live::controlChanged);
        engine.endsItsSessions();
        QTRY_VERIFY_WITH_TIMEOUT(!control.isEmpty() && !control.constLast().at(0).toBool(), 10000);
        std::vector<std::string> wanted{"key ffe3 up", "pointer 0 at " + there};
        if (pressedAgain) {
            QVERIFY(takesControl(*live.live));
            live.live->key(leftCtrl, true);
            live.live->button(1, true);
            wanted.insert(wanted.end(), {"key ffe3 down", "pointer 1 at " + there});
        } else {
            live.live->button(1, false);
            live.live->key(leftCtrl, false);
        }
        const int next = first + 1;
        QTRY_VERIFY2_WITH_TIMEOUT(cameOn(next, engine.wire).size() >= wanted.size(), listed(engine.wire), 10000);
        QVERIFY2(cameOn(next, engine.wire) == wanted, listed(engine.wire));
        QCOMPARE(engine.keysDropped, 0);
    }

    // The engine says its screen's size first, and alone; its picture is asked for a second after that, and what was
    // left down is let go of between the two. Whether that was read is asked for with the whole screen then, never with
    // one pixel: that would be the first of its picture, and the still made of it black, for minutes, of a PC that
    // runs.
    void aStillIsNoBlackPictureWhereSomethingWasLeftDown()
    {
        AmtByHand engine;
        engine.sessionTimeoutMinutes = 1;
        engine.pixelForAPixel = true;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.timeoutSlackMs = 60'000;
        times.screen.limits.lookPaceMs = 1500; // (keys are taken at 500 ms)
        times.screen.limits.liveForMs = 500;
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        int first = 0;
        {
            const Opened live = liveOf(*device);
            QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 10000);
            first = engine.kvmSessions;
            QVERIFY(takesControl(*live.live));
            live.live->key(leftCtrl, true);
            QTRY_COMPARE_WITH_TIMEOUT(cameOn(first, engine.wire).size(), std::size_t{1}, 10000);
            engine.endsItsSessions();
        }
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 10000);
        QTest::qWait(1000); // (no live had it for a while: its picture is asked for at the looking pace)
        const base::Result<core::Snapshot> still = stillOf(*device);
        QVERIFY2(still && still.value().still, qPrintable(wordsOf(still)));
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 10000);
        QCOMPARE(engine.kvmSessions, first + 1);
        QVERIFY2(cameOn(first + 1, engine.wire) == std::vector<std::string>{"key ffe3 up"}, listed(engine.wire));
        QCOMPARE(blackRowsOf(still.value().picture), 0);
        const std::vector<std::string> asked = cameOn(first + 1, engine.wire, {"asks", "key"});
        QVERIFY2(asked.size() >= 3 && asked.at(1) == "key ffe3 up" && asked.at(2) == "asks for the whole screen",
                 listed(engine.wire));
    }

    // "ls" typed as the engine ends the session between the two: the l went down, the s and both goings up came when
    // no session took them. A key belongs to the turn it is pressed in, and none waits for the next one: the l is let
    // go of there, and no letter is typed twice, nor late.
    void whatIsPressedBetweenTwoSessionsGoesToNone()
    {
        AmtByHand engine;
        engine.sessionTimeoutMinutes = 1;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.timeoutSlackMs = 60'000;
        const auto device = driverOf(engine, run, u"live"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const Opened live = liveOf(*device);
        QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 10000);
        const int first = engine.kvmSessions;
        QVERIFY(takesControl(*live.live));
        live.live->key(0x0F, true); // l
        QTRY_COMPARE_WITH_TIMEOUT(cameOn(first, engine.wire).size(), std::size_t{1}, 10000);
        engine.endsItsSessions();
        live.live->key(0x16, true); // s, before this program can have heard that the session ended
        live.live->pointerAt(100, 100);
        const QSignalSpy control(live.live.get(), &core::Live::controlChanged);
        QTRY_VERIFY_WITH_TIMEOUT(!control.isEmpty() && !control.constLast().at(0).toBool(), 10000);
        live.live->key(0x0F, false);
        live.live->key(0x16, false);
        live.live->pointerAt(200, 200);
        QVERIFY(takesControl(*live.live));
        live.live->key(0x04, true); // a, the mark of the end
        live.live->key(0x04, false);
        const int next = first + 1;
        QTRY_VERIFY2_WITH_TIMEOUT(!cameOn(next, engine.wire, {"key 61 up"}).empty(), listed(engine.wire), 10000);
        const std::vector<std::string> came = cameOn(next, engine.wire, {"key"});
        // (The s went into a line that had ended: whether it was read nobody here can know, so it is let go of too.)
        QVERIFY2(came == (std::vector<std::string>{"key 73 up", "key 6c up", "key 61 down", "key 61 up"}) ||
                     came == (std::vector<std::string>{"key 6c up", "key 61 down", "key 61 up"}),
                 listed(engine.wire));
        QCOMPARE(cameOn(first, engine.wire, {"key"}).size(), std::size_t{1});
    }

    // A session for a still alone does it too: it stays until the engine takes keys and has read them, and goes by
    // itself then (its border is on the PC's monitor meanwhile). The still after it has nothing to let go of, and
    // between them no session is opened for it.
    void aSessionForAStillAloneLetsGoOfItAndGoes()
    {
        AmtByHand engine;
        engine.sessionTimeoutMinutes = 1;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.timeoutSlackMs = 60'000;
        times.screen.stillEveryMs = 1000;
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        int first = 0;
        {
            const Opened live = liveOf(*device);
            QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 10000);
            first = engine.kvmSessions;
            QVERIFY(takesControl(*live.live));
            live.live->key(leftCtrl, true);
            QTRY_COMPARE_WITH_TIMEOUT(cameOn(first, engine.wire).size(), std::size_t{1}, 10000);
            engine.endsItsSessions();
        } // (the live goes in the same breath: what it lets go of comes nowhere)
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 10000);
        QTest::qWait(500);
        QCOMPARE(engine.kvmSessions, first);
        const base::Result<core::Snapshot> still = stillOf(*device);
        QVERIFY2(still && still.value().still, qPrintable(wordsOf(still)));
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 10000);
        QCOMPARE(engine.kvmSessions, first + 1);
        QVERIFY2(cameOn(first + 1, engine.wire) == std::vector<std::string>{"key ffe3 up"}, listed(engine.wire));
        QCOMPARE(engine.keysDropped, 0);
        // The next still, as it is due.
        QTRY_VERIFY_WITH_TIMEOUT((static_cast<void>(snapshotOf(*device)), engine.kvmSessions == first + 2), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 10000);
        QVERIFY2(cameOn(first + 2, engine.wire).empty(), listed(engine.wire));
    }

    // Set to health only with a key held, and back to stills while that session still waits to hear that the "up" was
    // read: no still's session can be opened yet, and it is once that one has gone. (The still was waited for in vain
    // for its whole time, and counted as one that came to nothing.)
    void aStillAskedForWhileTheLastSessionIsLeavingComesOnceItHasGone()
    {
        AmtByHand engine;
        BusyFarEnd farEnd(engine.redirectionPort());
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.redirectionPorts = {{engine.port(), farEnd.port()}};
        times.screen.limits.goodbyeWithinMs = 3000;
        times.screen.stillWaitMs = 60'000;
        const auto device = driverOf(engine, run, u"live"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const Opened live = liveOf(*device);
        QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 10000);
        QVERIFY(takesControl(*live.live));
        live.live->key(leftCtrl, true);
        QTRY_VERIFY2_WITH_TIMEOUT(cameOn(1, engine.wire) == std::vector<std::string>{"key ffe3 down"},
                                  listed(engine.wire), 10000);
        farEnd.keepsTheAnswers = true;
        device->setView(u"health"_s);
        device->setView(u"stills"_s);
        const base::Result<core::Snapshot> first = snapshotOf(*device);
        QCOMPARE(codeOf(first), std::string("no_stream"));
        QCOMPARE(farEnd.open, 1); // (asked for as that session was there)
        QTRY_COMPARE_WITH_TIMEOUT(farEnd.open, 0, 10000);
        farEnd.keepsTheAnswers = false;
        const base::Result<core::Snapshot> still = stillOf(*device, 20'000);
        QVERIFY2(still && still.value().still, qPrintable(wordsOf(still)));
        QCOMPARE(engine.kvmSessions, 2);
    }

    // Health only, set as a session has just begun: the engine still drops what it is told, and no session comes after
    // this one. It stays for that half second, lets go of what the one before it left down, and goes.
    void healthOnlySetAsASessionBeginsLeavesNothingDown()
    {
        AmtByHand engine;
        engine.sessionTimeoutMinutes = 1;
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.timeoutSlackMs = 60'000;
        const auto device = driverOf(engine, run, u"live"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const Opened live = liveOf(*device);
        QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 10000);
        const int first = engine.kvmSessions;
        QVERIFY(takesControl(*live.live));
        live.live->key(leftCtrl, true);
        QTRY_COMPARE_WITH_TIMEOUT(cameOn(first, engine.wire).size(), std::size_t{1}, 10000);
        engine.endsItsSessions();
        const int next = first + 1;
        QTRY_VERIFY2_WITH_TIMEOUT(!cameOn(next, engine.wire, {"asks"}).empty(), listed(engine.wire), 10000);
        device->setView(u"health"_s);
        QTRY_COMPARE_WITH_TIMEOUT(live.closed->size(), 1, 5000); // (whoever had it live hears it at once)
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 5000);
        QVERIFY2(cameOn(next, engine.wire) == std::vector<std::string>{"key ffe3 up"}, listed(engine.wire));
        QCOMPARE(engine.keysDropped, 0);
        QTest::qWait(500);
        QCOMPARE(engine.kvmSessions, next);
    }

    // A key held as this program ends the session itself, where none comes after it: its "up" is read by an engine that
    // reads nothing while it sends a picture, and is in the middle of one. (The line ended in the same breath as the
    // "up" was reset by Windows over the rest of that picture, and the "up", not read yet, was gone with it.)
    void aKeyHeldAsItsLastSessionEndsComesUpAtAnEngineInTheMiddleOfAPicture_data()
    {
        QTest::addColumn<bool>("takenOffTheWall");
        QTest::newRow("set to health only") << false;
        QTest::newRow("taken off the wall") << true;
    }
    void aKeyHeldAsItsLastSessionEndsComesUpAtAnEngineInTheMiddleOfAPicture()
    {
        QFETCH(bool, takenOffTheWall);
        AmtByHand engine;
        BusyFarEnd farEnd(engine.redirectionPort());
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.redirectionPorts = {{engine.port(), farEnd.port()}};
        times.screen.limits.goodbyeWithinMs = 10'000;
        auto device = driverOf(engine, run, u"live"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        Opened live = liveOf(*device);
        QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 10000);
        QVERIFY(takesControl(*live.live));
        live.live->key(leftCtrl, true);
        QTRY_VERIFY2_WITH_TIMEOUT(cameOn(1, engine.wire) == std::vector<std::string>{"key ffe3 down"},
                                  listed(engine.wire), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!farEnd.isSending(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(farEnd.isSending(), 10000);
        if (takenOffTheWall) {
            // (As the wall lets go of a card: its driver a turn of the loop later, its live here and now.)
            device.release()->deleteLater();
            live.own->end(base::Error{"removed", "The PC was taken off the wall"});
        } else {
            device->setView(u"health"_s);
        }
        QTRY_COMPARE_WITH_TIMEOUT(farEnd.open, 0, 10000);
        QCOMPARE(farEnd.read.count(BusyFarEnd::keyEvent(0xFFE3, false)), 1);
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 10000);
        QCOMPARE(engine.kvmSessions, 1);
    }

    // An engine that answers nothing any more is waited for no longer than its limit, and the next session has its
    // seat then.
    void anEngineThatAnswersNothingIsNotWaitedForAtTheLast()
    {
        AmtByHand engine;
        BusyFarEnd farEnd(engine.redirectionPort());
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.redirectionPorts = {{engine.port(), farEnd.port()}};
        times.screen.limits.goodbyeWithinMs = 700;
        const auto device = driverOf(engine, run, u"live"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const Opened live = liveOf(*device);
        QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 10000);
        QVERIFY(takesControl(*live.live));
        live.live->key(leftCtrl, true);
        QTRY_VERIFY2_WITH_TIMEOUT(cameOn(1, engine.wire) == std::vector<std::string>{"key ffe3 down"},
                                  listed(engine.wire), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!farEnd.isSending(), 10000);
        farEnd.keepsTheAnswers = true;
        QElapsedTimer took;
        took.start();
        device->setView(u"health"_s);
        QTRY_COMPARE_WITH_TIMEOUT(engine.kvmOpen, 0, 10000);
        QVERIFY2(took.elapsed() >= 650, qPrintable(QString::number(took.elapsed())));
        QCOMPARE(farEnd.read.count(BusyFarEnd::keyEvent(0xFFE3, false)), 1);
        farEnd.keepsTheAnswers = false;
        device->setView(u"live"_s);
        QVERIFY(lookedAt(*device).hasScreen);
        const base::Result<core::Snapshot> shown = shownOf(*device);
        QVERIFY2(shown, qPrintable(wordsOf(shown)));
        QCOMPARE(engine.kvmSessions, 2);
    }

    // An engine that ends the session itself while that waits to hear that the "up" was read: nothing more is waited
    // for, and the next session has its seat.
    void anEngineThatEndsTheSessionAtItsLastIsNotWaitedForEither()
    {
        AmtByHand engine;
        BusyFarEnd farEnd(engine.redirectionPort());
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.redirectionPorts = {{engine.port(), farEnd.port()}};
        times.screen.limits.goodbyeWithinMs = 60'000;
        const auto device = driverOf(engine, run, u"live"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const Opened live = liveOf(*device);
        QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 10000);
        QVERIFY(takesControl(*live.live));
        live.live->key(leftCtrl, true);
        QTRY_VERIFY2_WITH_TIMEOUT(cameOn(1, engine.wire) == std::vector<std::string>{"key ffe3 down"},
                                  listed(engine.wire), 10000);
        farEnd.keepsTheAnswers = true;
        device->setView(u"health"_s);
        QTRY_COMPARE_WITH_TIMEOUT(farEnd.read.count(BusyFarEnd::keyEvent(0xFFE3, false)), 1, 10000);
        QTest::qWait(300);
        QCOMPARE(engine.kvmOpen, 1); // (it waits)
        engine.endsItsSessions();
        QTRY_COMPARE_WITH_TIMEOUT(farEnd.open, 0, 10000);
        farEnd.keepsTheAnswers = false;
        device->setView(u"live"_s);
        QVERIFY(lookedAt(*device).hasScreen);
        const base::Result<core::Snapshot> shown = shownOf(*device);
        QVERIFY2(shown, qPrintable(wordsOf(shown)));
        QCOMPARE(engine.kvmSessions, 2);
    }

    // --- Power while its session is open ------------------------------------------------------------------------

    // A real engine neither offers nor does a power cut while a KVM session is open: this program's own is let go of
    // for it, the offers read again, and the cut goes. Another viewer's is not this program's to end: refused.
    void aPowerCutLetsItsOwnSessionGoFirst()
    {
        AmtByHand engine;
        Run run;
        const auto device = driverOf(engine, run, u"live"_s);
        QVERIFY(lookedAt(*device).hasScreen);
        QVERIFY(shownOf(*device));
        QCOMPARE(engine.kvmOpen, 1);
        const base::Result<core::Done> came = pressed(*device, u"atx_power_long"_s);
        QVERIFY2(came, qPrintable(wordsOf(came)));
        QCOMPARE(engine.powerChanges.size(), 1);
        QCOMPARE(engine.powerChanges.first().asked, 8);
        QCOMPARE(engine.kvmOpen, 0);
        // Another viewer's: refused, and nothing sent.
        AmtByHand other;
        other.kvmOpen = 1;
        const auto second = driverOf(other, run);
        QVERIFY(lookedAt(*second).hasScreen);
        const base::Result<core::Done> refused = pressed(*second, u"atx_power_long"_s);
        QCOMPARE(codeOf(refused), std::string("action_failed"));
        QVERIFY(other.powerChanges.isEmpty());
    }

    // The same with a key held and the engine in the middle of a picture: the "up" is read before the session has gone,
    // and the cut goes once it has.
    void aPowerCutWithAKeyHeldLetsGoOfTheKeyFirst()
    {
        AmtByHand engine;
        BusyFarEnd farEnd(engine.redirectionPort());
        Run run;
        AmtDevice::Times times = quick(engine);
        times.screen.redirectionPorts = {{engine.port(), farEnd.port()}};
        times.screen.limits.goodbyeWithinMs = 10'000;
        times.screen.offerWaitMs = 20'000;
        const auto device = driverOf(engine, run, u"live"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const Opened live = liveOf(*device);
        QTRY_VERIFY_WITH_TIMEOUT(!live.pictures->isEmpty(), 10000);
        QVERIFY(takesControl(*live.live));
        live.live->key(leftCtrl, true);
        QTRY_VERIFY2_WITH_TIMEOUT(cameOn(1, engine.wire) == std::vector<std::string>{"key ffe3 down"},
                                  listed(engine.wire), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!farEnd.isSending(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(farEnd.isSending(), 10000);
        const base::Result<core::Done> came = pressed(*device, u"atx_power_long"_s);
        QVERIFY2(came, qPrintable(wordsOf(came)));
        QCOMPARE(farEnd.read.count(BusyFarEnd::keyEvent(0xFFE3, false)), 1);
        QCOMPARE(engine.powerChanges.size(), 1);
        QCOMPARE(engine.powerChanges.first().asked, 8);
    }

    // 030c-1-F2: a shutdown the operating system did not take (the engine reads "on" all along) is late after its
    // time, and the card then says Hold power button cuts the power: where this program's own session holds the cut
    // back, it is let go of for it, as for any cut, and the cut goes. One under way and not late yet is refused at once
    // in the shutdown's words, its session kept: letting that go would not bring the cut.
    void aPowerCutAfterALateShutdownLetsItsOwnSessionGo()
    {
        {
            AmtByHand engine;
            engine.gracefulTakesMs = 60'000; // (under way all through: the engine offers no cut meanwhile)
            Run run;
            const auto device = driverOf(engine, run, u"live"_s);
            QVERIFY(lookedAt(*device).hasScreen);
            QVERIFY(shownOf(*device));
            QCOMPARE(codeOf(pressed(*device, u"power_off"_s)), std::string("done"));
            QVERIFY(shownOf(*device));
            QCOMPARE(engine.kvmOpen, 1);
            const int sessions = engine.kvmSessions;
            const base::Result<core::Done> refused = pressed(*device, u"atx_power_long"_s);
            QCOMPARE(codeOf(refused), std::string("action_failed"));
            QVERIFY2(wordsOf(refused).startsWith(u"Nothing was sent: a shutdown is under way, and the engine offers no "
                                                 u"power cut until it is done"_s),
                     qPrintable(wordsOf(refused)));
            QCOMPARE(engine.kvmOpen, 1);
            QCOMPARE(engine.kvmSessions, sessions);
            QCOMPARE(engine.powerChanges.size(), 1);
        }
        AmtByHand engine;
        engine.drops = {12}; // (taken, and not brought about: the PC stays on)
        Run run;
        AmtDevice::Times times = quick(engine);
        times.shutdownLateMs = 0; // (late from the moment it is taken)
        const auto device = driverOf(engine, run, u"live"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        QVERIFY(shownOf(*device));
        QCOMPARE(codeOf(pressed(*device, u"power_off"_s)), std::string("done"));
        const QString late = lookedAt(*device).server.value_or(core::ServerReadings{}).powerLate;
        QVERIFY2(late.endsWith(u"Hold power button cuts the power."_s), qPrintable(late));
        QVERIFY(shownOf(*device));
        QCOMPARE(engine.kvmOpen, 1);
        const base::Result<core::Done> came = pressed(*device, u"atx_power_long"_s);
        QVERIFY2(came, qPrintable(wordsOf(came)));
        QCOMPARE(engine.powerChanges.size(), 2);
        QCOMPARE(engine.powerChanges.first().asked, 12);
        QCOMPARE(engine.powerChanges.last().asked, 8);
        QCOMPARE(engine.kvmOpen, 0);
    }

    // --- Its password on the redirection port -------------------------------------------------------------------

    // The redirection port refuses the saved password (the engine takes it on its own port): the card says so, and it
    // is not tried there again at once.
    void aPasswordItsRedirectionPortRefusesIsSaidAndNotRetried()
    {
        AmtByHand engine;
        engine.redirectionPassword = "another";
        Run run;
        const auto device = driverOf(engine, run);
        QVERIFY(lookedAt(*device).hasScreen);
        static_cast<void>(askedFor(*device, 1500));
        QCOMPARE(engine.redirectionRejections, 1);
        QCOMPARE(engine.kvmSessions, 0);
        const core::Status said = lookedAt(*device);
        // (Taken on its own port, refused on this one: the engine refusing this PC for now, as AmtAsker says it.)
        QVERIFY2(noScreenOf(said).startsWith(u"Its management engine refuses sign-ins from qKVM for now"_s),
                 qPrintable(noScreenOf(said)));
        QVERIFY(!said.hasScreen);
        static_cast<void>(askedFor(*device, 800));
        QCOMPARE(engine.redirectionSignIns, 1);
    }

    // --- Its KVM switch -----------------------------------------------------------------------------------------

    // Switched off: the KVM's access point asked to be off, under which PC answers; switched on: on, and its listener
    // too where it is off (a Put of the service as it was read, with the listener on). Each said done, and the next
    // look says it.
    void itsKvmSwitchesOnAndOff_data()
    {
        QTest::addColumn<int>("kvm");
        QTest::addColumn<bool>("listener");
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QList<QByteArray>>("changes");
        QTest::newRow("off") << static_cast<int>(AmtByHand::Kvm::Enabled) << true << u"kvm_off"_s
                             << QList<QByteArray>{"RequestedState=3"};
        QTest::newRow("on") << static_cast<int>(AmtByHand::Kvm::Disabled) << true << u"kvm_on"_s
                            << QList<QByteArray>{"RequestedState=2"};
        QTest::newRow("on, and its listener") << static_cast<int>(AmtByHand::Kvm::Disabled) << false << u"kvm_on"_s
                                              << QList<QByteArray>{"RequestedState=2", "ListenerEnabled=true"};
        QTest::newRow("its listener alone") << static_cast<int>(AmtByHand::Kvm::Enabled) << false << u"kvm_on"_s
                                            << QList<QByteArray>{"RequestedState=2", "ListenerEnabled=true"};
    }
    void itsKvmSwitchesOnAndOff()
    {
        QFETCH(int, kvm);
        QFETCH(bool, listener);
        QFETCH(QString, kind);
        QFETCH(QList<QByteArray>, changes);
        AmtByHand engine;
        engine.kvm = static_cast<AmtByHand::Kvm>(kvm);
        engine.listener = listener;
        Run run;
        // (How its KVM is set up read again only where it is due, as a program's is: the switch makes it due at once,
        // 030c-2-F14.)
        AmtDevice::Times times = quick(engine);
        times.screen.kvmEveryMs = 600'000;
        const auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(can(lookedAt(*device), kind));
        const base::Result<core::Done> came = pressed(*device, kind);
        QVERIFY2(came, qPrintable(wordsOf(came)));
        QCOMPARE(engine.kvmChanges, changes);
        const bool on = kind == u"kvm_on"_s;
        QCOMPARE(engine.kvm == AmtByHand::Kvm::Enabled, on);
        QCOMPARE(engine.listener, on || listener);
        QTRY_VERIFY_WITH_TIMEOUT(can(lookedAt(*device), on ? u"kvm_off"_s : u"kvm_on"_s), 5000);
        const core::Status after = lookedAt(*device);
        QVERIFY2(after.errorCode != u"test_no_look"_s, "the look never ended"); // (no pass by a timeout: 030c-2-F10)
        QCOMPARE(after.hasScreen, on);
    }

    // What the switch cannot do: switched off in the MEBx (only somebody at the PC can), another PC at the address
    // (nothing sent), the listener's Put refused (said half done, in words of what was changed).
    void itsKvmSwitchSaysWhatItCouldNotDo()
    {
        {
            AmtByHand engine;
            engine.kvm = AmtByHand::Kvm::Mebx;
            Run run;
            const auto device = driverOf(engine, run);
            QVERIFY(lookedAt(*device).state == u"online"_s);
            const base::Result<core::Done> came = pressed(*device, u"kvm_on"_s);
            QCOMPARE(codeOf(came), std::string("invalid"));
            QVERIFY(wordsOf(came).contains(u"MEBx"_s));
            QVERIFY(engine.kvmChanges.isEmpty());
        }
        {
            AmtByHand engine;
            Run run;
            const auto device = driverOf(engine, run);
            QVERIFY(lookedAt(*device).hasScreen);
            engine.guid = "11112222333344445555666677778888";
            const base::Result<core::Done> came = pressed(*device, u"kvm_off"_s);
            QCOMPARE(codeOf(came), std::string("another_machine"));
            QVERIFY(engine.kvmChanges.isEmpty());
        }
        {
            AmtByHand engine;
            engine.kvm = AmtByHand::Kvm::Disabled;
            engine.listener = false;
            engine.putFails = true;
            Run run;
            const auto device = driverOf(engine, run);
            QVERIFY(lookedAt(*device).state == u"online"_s);
            const base::Result<core::Done> came = pressed(*device, u"kvm_on"_s);
            QCOMPARE(codeOf(came), std::string("action_failed"));
            QVERIFY2(wordsOf(came).startsWith(
                         u"Its KVM was switched on on the engine, and its redirection listener was not: "_s),
                     qPrintable(wordsOf(came)));
            QCOMPARE(engine.kvmChanges, QList<QByteArray>{"RequestedState=2"});
        }
    }

    // The listener's Put gives back what was read of its service: only where it was read as written. A name with two
    // blanks in a row is read as one blank, and would be set so (the outside security review of 0.4.0, its
    // question on texts not as written).
    void aListenerIsPutOnlyWithItsServiceReadAsWritten()
    {
        AmtByHand engine;
        engine.kvm = AmtByHand::Kvm::Disabled;
        engine.listener = false;
        engine.listenerName = "Intel(r) AMT  Redirection Service";
        Run run;
        const auto device = driverOf(engine, run);
        QVERIFY(lookedAt(*device).state == u"online"_s);
        const base::Result<core::Done> came = pressed(*device, u"kvm_on"_s);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QVERIFY2(wordsOf(came).startsWith(
                     u"Its KVM was switched on on the engine, and its redirection listener was not: "_s),
                 qPrintable(wordsOf(came)));
        QCOMPARE(engine.kvmChanges, QList<QByteArray>{"RequestedState=2"});
        QVERIFY(!engine.listener);
        QCOMPARE(engine.listenerName, "Intel(r) AMT  Redirection Service"_ba);
    }

    // F9 of the outside code review of 0.4.0: a property of its service the Put would give back that is said, but
    // not as one text (twice, or as a record), is not left out of it either, which would set the service without it:
    // nothing is given back. Only one not said at all is left out.
    void aListenerIsPutOnlyWithEachPropertyOfItsServiceReadAsOneText_data()
    {
        QTest::addColumn<int>("shape");
        QTest::newRow("its name said twice") << static_cast<int>(AmtByHand::Shape::Twice);
        QTest::newRow("its name as a record") << static_cast<int>(AmtByHand::Shape::AsARecord);
    }
    void aListenerIsPutOnlyWithEachPropertyOfItsServiceReadAsOneText()
    {
        QFETCH(int, shape);
        AmtByHand engine;
        engine.kvm = AmtByHand::Kvm::Disabled;
        engine.listener = false;
        Run run;
        const auto device = driverOf(engine, run);
        QVERIFY(lookedAt(*device).state == u"online"_s);
        engine.reshaped.insert("AMT_RedirectionService.ElementName", static_cast<AmtByHand::Shape>(shape));
        const base::Result<core::Done> came = pressed(*device, u"kvm_on"_s);
        QCOMPARE(codeOf(came), std::string("action_failed"));
        QVERIFY2(wordsOf(came).startsWith(u"Its KVM was switched on on the engine, and its redirection listener was "
                                          u"not: its redirection service's settings could not be read as written"_s),
                 qPrintable(wordsOf(came)));
        QCOMPARE(engine.kvmChanges, QList<QByteArray>{"RequestedState=2"});
        QVERIFY(!engine.listener);
        // (Not said at all: left out, and the Put goes.)
        engine.reshaped.clear();
        engine.unsaid.insert("AMT_RedirectionService.ElementName");
        engine.kvm = AmtByHand::Kvm::Disabled;
        QTRY_VERIFY_WITH_TIMEOUT(can(lookedAt(*device), u"kvm_on"_s), 5000);
        const base::Result<core::Done> again = pressed(*device, u"kvm_on"_s);
        QVERIFY2(again, qPrintable(wordsOf(again)));
        QVERIFY(engine.listener);
    }

    // F10 of the outside code review of 0.4.0: the Put's answer that says its listener, in a way that cannot be
    // read ("false" with a sign after it that cannot be shown), is no yes: whether its listener was switched on is
    // said not known, never done.
    void aListenerPutsAnswerThatCannotBeReadIsNoYes()
    {
        AmtByHand engine;
        engine.kvm = AmtByHand::Kvm::Disabled;
        engine.listener = false;
        engine.keepsListenerOff = true;
        engine.putAnswerNotAsWritten = true;
        Run run;
        const auto device = driverOf(engine, run);
        QVERIFY(lookedAt(*device).state == u"online"_s);
        const base::Result<core::Done> came = pressed(*device, u"kvm_on"_s);
        QCOMPARE(codeOf(came), std::string("timeout"));
        QVERIFY(AmtDevice::mayHaveBeenDone(came.error()));
        QVERIFY2(wordsOf(came).startsWith(u"Its KVM was switched on on the engine, and whether its redirection "
                                          u"listener was is not known"_s),
                 qPrintable(wordsOf(came)));
        QCOMPARE(engine.kvmChanges, (QList<QByteArray>{"RequestedState=2", "ListenerEnabled=true"}));
        QVERIFY(!engine.listener);
    }

    // T12, its rest: a status other than 200 without a Fault element, or another output than the method's own, says
    // neither yes nor no: the KVM's switch and its listener's Put may have been done, never a sure no or a done.
    void aKvmAnswerThatSaysNeitherMayHaveBeenDone_data()
    {
        QTest::addColumn<QByteArray>("asked");
        QTest::addColumn<int>("odd");
        QTest::addColumn<QString>("words");
        const QByteArray theSwitch = "RequestStateChange CIM_KVMRedirectionSAP";
        const QByteArray itsListener = "Put AMT_RedirectionService";
        const QString switchWords = u"The engine did not say whether it would switch its KVM off"_s;
        const QString listenerWords =
            u"Its KVM was switched on on the engine, and whether its redirection listener was is not known"_s;
        const int bare = static_cast<int>(AmtByHand::Odd::Bare500);
        const int other = static_cast<int>(AmtByHand::Odd::OtherOutput);
        QTest::newRow("the switch's, a 500 without a fault") << theSwitch << bare << switchWords;
        QTest::newRow("the switch's, another method's output") << theSwitch << other << switchWords;
        QTest::newRow("the listener's, a 500 without a fault") << itsListener << bare << listenerWords;
    }
    void aKvmAnswerThatSaysNeitherMayHaveBeenDone()
    {
        QFETCH(QByteArray, asked);
        QFETCH(int, odd);
        QFETCH(QString, words);
        const bool itsListener = asked.startsWith("Put");
        AmtByHand engine;
        engine.kvm = itsListener ? AmtByHand::Kvm::Disabled : AmtByHand::Kvm::Enabled;
        engine.listener = !itsListener;
        Run run;
        const auto device = driverOf(engine, run);
        const QString kind = itsListener ? u"kvm_on"_s : u"kvm_off"_s;
        QVERIFY(can(lookedAt(*device), kind));
        engine.troubles.insert(asked, AmtByHand::Trouble{static_cast<AmtByHand::Odd>(odd)});
        const base::Result<core::Done> came = pressed(*device, kind);
        QCOMPARE(codeOf(came), std::string("timeout"));
        QVERIFY(AmtDevice::mayHaveBeenDone(came.error()));
        QVERIFY2(wordsOf(came).startsWith(words), qPrintable(wordsOf(came)));
        const QList<QByteArray> sent = asked.split(' ');
        QCOMPARE(engine.requests.count(std::pair<QByteArray, QByteArray>(sent.at(0), sent.at(1))), 1);
    }

    // --- Taken off the wall mid-way: nothing waited for ---------------------------------------------------------

    // Its driver goes while its session's question which PC answers is held, or while the handshake is: at once,
    // nothing waited for, and nothing comes after.
    void itGoesAtOnceWhateverIsUnderWay_data()
    {
        QTest::addColumn<bool>("handshake");
        QTest::newRow("its question which PC answers held") << false;
        QTest::newRow("its handshake held") << true;
    }
    void itGoesAtOnceWhateverIsUnderWay()
    {
        QFETCH(bool, handshake);
        AmtByHand engine;
        Run run;
        // (Its steps' times made long: a wait for the rest of one, without the window's events, would show here,
        // 030c-2-F11.)
        AmtDevice::Times times = quick(engine);
        times.screen.limits.beforeStepMs = 5000;
        times.screen.limits.beforeWithinMs = 10'000;
        auto device = driverOf(engine, run, u"stills"_s, times);
        QVERIFY(lookedAt(*device).hasScreen);
        const qsizetype asked = engine.requests.size();
        if (handshake) {
            engine.stallAt = AmtByHand::Step::Challenge;
        } else {
            engine.troubles.insert("CIM_ComputerSystemPackage", AmtByHand::Trouble{.stalls = true});
        }
        static_cast<void>(snapshotOf(*device));
        if (handshake) {
            QTRY_COMPARE(engine.redirections, 1);
        } else {
            QTRY_VERIFY(engine.requests.size() > asked); // (its question which PC answers, held)
        }
        QTest::qWait(200);
        QElapsedTimer took;
        took.start();
        device.reset();
        QVERIFY2(took.elapsed() < 1000, qPrintable(QString::number(took.elapsed())));
        engine.letGo();
        QTest::qWait(500);
        QCOMPARE(engine.redirectionSignIns, 0);
        QCOMPARE(engine.kvmSessions, 0);
    }
};

QTEST_GUILESS_MAIN(TestAmtScreen)
#include "test_amt_screen.moc"
