// test_engine_realtime: whether the engine does in time what test_engine_scene and test_engine_decode_pool show it
// does: taking a card away while its key frame decodes waits for nothing, the stills' line goes on at once after a
// card's turn, a server's screen whose copy failed is tried again at its time and drawn at the first try it can be,
// and retiring work that runs comes back at once. It judges by the clock, so it runs alone: registered with RUN_SERIAL,
// never beside other test programs, where a busy PC's holding of a thread is the same event as an engine that is slow.
// What no load can turn red (the order of things, what was counted, a hang) is judged by those two programs; how long
// it may take at the most is judged here, as before 0.2.1 (the review of 0.2.1). Each case holds
// the engine's thread where it has to wait (Hold, as test_engine_scene's) and times only what may not wait for it.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <QScopeGuard>
#include <QTest>

#include <qkvm/base/clock.h>
#include <qkvm/base/screen_changes.h>
#include <qkvm/base/still_shape.h>
#include <qkvm/engine/gpu.h>
#include <qkvm/engine/scene.h>

#include "clips.h"
#include "crafted_stills.h"
#include "decode_pool.h"
#include "stand_still.h"

using namespace qkvm;
using engine_tests::StandStill;

namespace {
// How long a wait may take before it is taken to hang (never a verdict: a case that comes to it says it hung).
constexpr std::int64_t hangUs = 30'000'000;
// How long nothing may move before the program ends itself and says where it stood (stand_still.h): inside two minutes
// with room for its words, and above every wait of its own, which says "hung" at 30 s. What it waits for
// beyond them is what it asks Windows for (the device, the clips) and the engine's ending of a scene.
constexpr std::chrono::seconds standsStillFor{75};
// How long it may take whole, moving or not: two minutes less what the watcher's report is given (ten seconds)
// and the time a program that moved late and then stood still is given to stand still (the fifth re-check of the
// outside review of 0.2.1, v5.4: one that moved at second 50 was cut at 120 by CTest, and not at 125 by the watcher).
// Counted from the program's launch, as CTest counts it, and not from where the watch begins (the sixth re-check of the
// outside review of 0.2.1, v5.4: a launch that took 23 s before initTestCase left 23 s less than this said). CTest's
// own limit for this program is above this, the report's ten seconds and the loader's minute that the watch does not
// count where the system's clock was stepped back before initTestCase (engine/CMakeLists.txt, 180 s; v5.4).
constexpr std::chrono::seconds mostFor{100};

// The second longest of five times: all but one of them are within it. (The fastest alone let four slow ones through:
// a wait of 100 ms at every other call passed, outside review of 0.2.1, 5.6.)
std::int64_t allButOne(std::vector<std::int64_t> times)
{
    std::ranges::sort(times);
    return times.size() < 2 ? 0 : times[times.size() - 2];
}

// The engine on Windows' software adapter, as test_engine_scene makes it: checked where Windows has the tools for
// that.
std::unique_ptr<engine::Gpu> softwareGpu(int decodeThreads = 0, int stillsAtOnce = engine::Gpu::Options{}.stillsAtOnce)
{
    for (const bool checked : {true, false}) {
        StandStill::moved(checked ? "making the engine on Windows' software adapter, with its checks"
                                  : "making the engine on Windows' software adapter, without its checks");
        engine::Gpu::Options options;
        options.software = true;
        options.checked = checked;
        options.decodeThreads = decodeThreads;
        options.stillsAtOnce = stillsAtOnce;
        if (base::Result<std::unique_ptr<engine::Gpu>> made = engine::Gpu::create(options)) {
            return std::move(made).value();
        }
    }
    return nullptr;
}

// The `nth` key frame of a clip tools/make_testdata.ps1 made, as the WebRTC assembler hands one over (test_scene.cpp's
// keyFrameOf): a four-byte start code and its SPS first. Empty where the clip is not there.
std::vector<std::byte> keyFrameOf(const char* clip, std::size_t nth)
{
    StandStill::moved(std::string("reading the clip ") + clip);
    const base::Result<std::vector<std::byte>> bytes = bench::readFile(std::filesystem::path(QKVM_TESTDATA) / clip);
    if (!bytes) {
        return {};
    }
    const std::span<const std::byte> all(bytes.value());
    std::size_t seen = 0;
    for (const bench::Cut& cut : bench::cutIntoPictures(all)) {
        if (!cut.keyFrame || seen++ != nth) {
            continue;
        }
        const std::span<const std::byte> picture = all.subspan(cut.from, cut.size);
        for (std::size_t at = 0; at + 3 < picture.size(); ++at) {
            const bool start =
                picture[at] == std::byte{0} && picture[at + 1] == std::byte{0} && picture[at + 2] == std::byte{1};
            if (start && (static_cast<std::uint8_t>(picture[at + 3]) & 0x1F) == 7) {
                std::vector<std::byte> key{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}};
                key.insert(key.end(), picture.begin() + static_cast<std::ptrdiff_t>(at + 3), picture.end());
                return key;
            }
        }
    }
    return {};
}

// A hold of the engine's telling of its host, which the test itself lets go of (test_scene.cpp's Hold): once armed, the
// next `count` tellings each wait in the host's callback, on the decoding thread that tells (with that stream's
// decoding in hand, and its place in the stills' line where it has one), until the test lets go; every other telling
// comes back at once. A telling held 30 s is let go of by the clock: only a test that hung comes to that. Made before
// the device and its scenes, and let go of before they end, however the test ends.
class Hold {
public:
    std::function<void()> telling()
    {
        return [this] { told(); };
    }
    void arm(int count)
    {
        const std::lock_guard guard(m_lock);
        m_armed = count;
    }
    // Waits until `count` tellings are held at once; false where that did not come within 30 s (a hang).
    bool waitUntilHeld(int count)
    {
        StandStill::moved("waiting for a decoding to be held in the host's telling (30 s at the most)");
        std::unique_lock guard(m_lock);
        return m_changed.wait_for(guard, std::chrono::seconds(30), [&] { return m_holding >= count; });
    }
    void letGo()
    {
        {
            const std::lock_guard guard(m_lock);
            m_armed = 0;
            m_holding = 0;
            ++m_letGo;
        }
        m_changed.notify_all();
    }
    int holding() const
    {
        const std::lock_guard guard(m_lock);
        return m_holding;
    }

private:
    void told()
    {
        std::unique_lock guard(m_lock);
        if (m_armed == 0) {
            return;
        }
        --m_armed;
        ++m_holding;
        const std::uint64_t round = m_letGo;
        m_changed.notify_all();
        if (!m_changed.wait_for(guard, std::chrono::seconds(30), [&] { return m_letGo != round; })) {
            --m_holding;
        }
    }

    mutable std::mutex m_lock;
    std::condition_variable m_changed;
    int m_armed = 0;
    int m_holding = 0;
    std::uint64_t m_letGo = 0;
};

// Work of the decoding pool that runs until it is let go (test_decode_pool.cpp's Held, as far as these need it).
class HeldWork final : public engine::DecodePool::Work {
public:
    HeldWork() = default;
    ~HeldWork() = default;
    HeldWork(const HeldWork&) = delete;
    HeldWork& operator=(const HeldWork&) = delete;
    HeldWork(HeldWork&&) = delete;
    HeldWork& operator=(HeldWork&&) = delete;

    void run() override
    {
        std::unique_lock lock(m_lock);
        m_running = true;
        m_changed.notify_all();
        m_changed.wait(lock, [this] { return m_letGo; });
        m_running = false;
    }
    void release()
    {
        {
            const std::lock_guard lock(m_lock);
            m_letGo = true;
        }
        m_changed.notify_all();
    }
    bool waitUntilRunning()
    {
        StandStill::moved("waiting for work of the pool to run (30 s at the most)");
        std::unique_lock lock(m_lock);
        return m_changed.wait_for(lock, std::chrono::seconds(30), [this] { return m_running; });
    }
    bool isRunning()
    {
        const std::lock_guard lock(m_lock);
        return m_running;
    }

private:
    std::mutex m_lock;
    std::condition_variable m_changed;
    bool m_letGo = false;
    bool m_running = false;
};
// A still that takes about as long to decode as one may that a KVM or a server sends (base/still_shape.h): a PNG of the
// largest picture there is, sixteen bits a channel with an opacity, each row of it predicted from its neighbours
// (Paeth), of a pattern that packs well.
std::vector<std::byte> theLongestStill()
{
    StandStill::moved("making the longest still");
    constexpr qsizetype width = base::mostStillWidth;
    constexpr qsizetype height = base::mostStillHeight;
    constexpr qsizetype row = 1 + width * 8;
    QByteArray rows(row * height, '\0');
    for (qsizetype y = 0; y < height; ++y) {
        char* const at = rows.data() + y * row;
        at[0] = 4;
        for (qsizetype x = 1; x < row; ++x) {
            at[x] = static_cast<char>((x * 7 + y) & 0x1F);
        }
    }
    const QByteArray packed = qCompress(rows, 1); // (its length first, four bytes)
    const engine::crafted::Bytes png =
        engine::crafted::pngOf(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), 16, 6, false, {},
                               engine::crafted::Bytes(packed.begin() + 4, packed.end()));
    std::vector<std::byte> bytes(png.size());
    std::ranges::transform(png, bytes.begin(), [](std::uint8_t byte) { return static_cast<std::byte>(byte); });
    return bytes;
}
} // namespace

class TestEngineRealtime : public QObject {
    Q_OBJECT
private slots:
    // Watched from here to the last case's end: a program that stands still says where (stand_still.h).
    void initTestCase() { StandStill::begin("test_engine_realtime", standsStillFor, mostFor); }
    void cleanupTestCase() { StandStill::end(); }
    void init() { StandStill::inCase(QTest::currentTestFunction()); }

    // 2c's reading, L4, by the clock: a card taken away while its key frame is being decoded waited, on the thread that
    // takes it away (the interface thread), for that decoding to end (9.8, 30.7 and 44.6 ms at the longest of five for
    // the pattern's 1080p and 2160p key frames and an 8 MB packet). Since 2d the pool ends it once its decoding is
    // over, and taking it away waits for nothing: five cards of each, each taken away while its decoding is held in the
    // host's telling of its picture (Hold), all but one of each five back within 10 ms, where it takes some
    // microseconds. A wait of the engine's for that decoding is in every one of them, as the decoding is held through
    // each; a busy PC that held this thread through one of the five does not make it red. (Before, the fastest alone:
    // a wait at every other one passed; outside review of 0.2.1, 5.6.) What it fails that
    // test_engine_scene does not (takingACardAwayWhileItsKeyFrameDecodesWaitsSoLong): a taking away that waits for the
    // decoding a while and goes on (100 ms or a second, then on), which freezes the interface thread at every card
    // taken away; one that waits for good is caught there, as a hang.
    void takingACardAwayWhileItsKeyFrameDecodesComesBackAtOnce()
    {
        Hold hold;
        const std::unique_ptr<engine::Gpu> gpu = softwareGpu();
        QVERIFY(gpu != nullptr);
        const std::unique_ptr<engine::Scene> scene = gpu->makeScene({hold.telling(), {}, {}});
        const auto letGoAtTheEnd = qScopeGuard([&hold] { hold.letGo(); });
        std::vector<std::byte> eight = keyFrameOf("pattern-2160p60.h264", 0);
        const std::size_t real = eight.size();
        for (const std::uint8_t byte :
             {std::uint8_t{0}, std::uint8_t{0}, std::uint8_t{0}, std::uint8_t{1}, std::uint8_t{0x0C}}) {
            eight.push_back(static_cast<std::byte>(byte));
        }
        eight.resize(std::size_t{8} * 1024 * 1024 - 64, std::byte{0xFF});
        eight.push_back(std::byte{0x80});
        const struct {
            const char* name;
            std::vector<std::byte> key;
        } kinds[] = {{"1080p", keyFrameOf("pattern-1080p30.h264", 0)},
                     {"2160p", keyFrameOf("pattern-2160p60.h264", 0)},
                     {"8 MB", eight}};
        engine::StreamId number = 1;
        for (const auto& kind : kinds) {
            QVERIFY2(!kind.key.empty() && real > 0, "tools\\make_testdata.ps1 makes the pictures this test needs");
            std::vector<std::int64_t> tookUs;
            for (int attempt = 0; attempt < 5; ++attempt) {
                StandStill::moved(std::string("the ") + kind.name + " card, attempt " + std::to_string(attempt + 1) +
                                  ": made, its key frame handed in");
                engine::Stream& card = scene->add(number, engine::Codec::KeyFrameStill);
                hold.arm(1);
                card.push({kind.key, base::steadyNowUs(), true});
                QVERIFY2(hold.waitUntilHeld(1),
                         qPrintable(QStringLiteral("hung: the %1 key frame was not decoded in 30 s").arg(kind.name)));
                // (Told before the clock is read: what the watcher is told takes its lock and a string of its own, and
                // is not what is measured here; the fifth re-check of the outside review of 0.2.1, v5.9.)
                StandStill::moved(std::string("the ") + kind.name + " card, attempt " + std::to_string(attempt + 1) +
                                  ": taken away while its decoding is held");
                const std::int64_t began = base::steadyNowUs();
                scene->remove(number++);
                tookUs.push_back(base::steadyNowUs() - began);
                // (Back while its decoding is still held: it did not wait for its end.)
                QVERIFY2(hold.holding() == 1, qPrintable(QStringLiteral("hung: taking the %1 card away came back only "
                                                                        "once its decoding was let go of by the clock")
                                                             .arg(kind.name)));
                StandStill::moved(std::string("the ") + kind.name + " card, attempt " + std::to_string(attempt + 1) +
                                  ": its decoding let go of");
                hold.letGo();
            }
            QString all;
            for (const std::int64_t us : tookUs) {
                all += QStringLiteral(" %1").arg(us);
            }
            qInfo().noquote() << kind.name << "key frame: taking its card away took" << all << "us";
            QVERIFY2(allButOne(tookUs) < 10'000,
                     qPrintable(QStringLiteral("taking a %1 card away while its key frame decodes took%2 us, more than "
                                               "one of five over 10 ms")
                                    .arg(kind.name, all)));
        }
    }

    // The stills' line goes on at once after a card's turn (b4d9ead5; test_engine_scene's
    // aCardDecodedAgainOnceItHoldsStillWaitsForItsTurnInTheLine, by the clock). One place: a busy card holds it, its
    // decoding held (Hold); a card drawn larger comes to wait in line for it; the busy card is handed another still and
    // let go, and the place is the larger card's, whose decoding is held in its turn while the busy card waits in line.
    // Let go, the larger card gives the place up as its decoding ends, and the busy card has it within a quarter of a
    // second, where it takes some microseconds (a thread woken, a line looked at). What it fails that test_engine_scene
    // does not: a line that stalls a while after a turn and goes on (5 s as the larger card gives up its place: the
    // order of everything is the same, and only a clock tells it). (Before 0.2.1: the busy card's next decoding within
    // ten times its slowest decoding, a second at the least.)
    void theLineGoesOnAtOnceAfterACardsTurn()
    {
        Hold busyHold;
        Hold largerHold;
        const std::unique_ptr<engine::Gpu> gpu = softwareGpu(4, 1);
        QVERIFY(gpu != nullptr);
        const std::unique_ptr<engine::Scene> scene = gpu->makeScene({largerHold.telling(), {}, {}});
        const std::unique_ptr<engine::Scene> busyScene = gpu->makeScene({busyHold.telling(), {}, {}});
        const auto letGoAtTheEnd = qScopeGuard([&] {
            busyHold.letGo();
            largerHold.letGo();
        });
        base::Result<std::unique_ptr<engine::Canvas>> canvas = gpu->makeCanvas({480, 270});
        QVERIFY(canvas.ok());
        const std::vector<std::byte> itsOwn = keyFrameOf("desktop-1080p30.h264", 0);
        const std::vector<std::byte> busyKeys[] = {keyFrameOf("pattern-2160p60.h264", 0),
                                                   keyFrameOf("pattern-2160p60.h264", 1)};
        QVERIFY2(!itsOwn.empty() && !busyKeys[0].empty() && !busyKeys[1].empty(),
                 "tools\\make_testdata.ps1 makes the pictures this test needs");
        engine::Stream& card = scene->add(1, engine::Codec::KeyFrameStill);
        engine::Stream& busy = busyScene->add(2, engine::Codec::KeyFrameStill);
        card.shownAsACard(true);
        busy.shownAsACard(true);
        const engine::Placed asACard[] = {{1, {0, 0, 240, 135}}};
        scene->place(asACard);
        const engine::Placed itsPlace[] = {{2, {240, 135, 240, 135}}};
        busyScene->place(itsPlace);
        card.push({itsOwn, base::steadyNowUs(), true});
        const auto until = [](const std::function<bool()>& done) {
            StandStill::moved("waiting for the stills' line to come to what the case waits for (30 s at the most)");
            const std::int64_t hungAt = base::steadyNowUs() + hangUs;
            while (!done() && base::steadyNowUs() < hungAt) {
                std::this_thread::yield();
            }
            return done();
        };
        QVERIFY2(until([&] { return card.stats().decoded == 1; }), "hung: the card's still was not decoded in 30 s");
        // What the line says as it stands (each asking empties what it counted, not this).
        int holdingNow = 0;
        int inLineNow = 0;
        const auto look = [&] {
            const engine::Gpu::Stills seen = gpu->stillsSeen();
            holdingNow = seen.holdingNow;
            inLineNow = seen.inLineNow;
        };
        // The busy card has the place, and holds it; drawn larger, the card waits in line for it.
        busyHold.arm(1);
        busy.push({busyKeys[0], base::steadyNowUs(), true});
        QVERIFY2(busyHold.waitUntilHeld(1), "hung: the busy card's key frame was not decoded in 30 s");
        const engine::Placed drawnLarger[] = {{1, {0, 0, 480, 270}}};
        scene->place(drawnLarger);
        QVERIFY(scene->draw(canvas.value()->target()));
        QVERIFY2(until([&] {
                     look();
                     return inLineNow == 1;
                 }),
                 "hung: the larger card did not come to the line in 30 s");
        // The busy card is handed another still and let go: the place is the larger card's, held in its turn, and the
        // busy card waits in line behind it.
        busy.push({busyKeys[1], base::steadyNowUs(), true});
        largerHold.arm(1);
        busyHold.letGo();
        QVERIFY2(largerHold.waitUntilHeld(1), "hung: the larger card was not decoded again in 30 s");
        QVERIFY2(
            until([&] {
                look();
                return holdingNow == 1 && inLineNow == 1;
            }),
            qPrintable(QStringLiteral("hung: the busy card did not come to wait in line in 30 s (%1 holding, %2 in "
                                      "line)")
                           .arg(holdingNow)
                           .arg(inLineNow)));
        // Let go, the larger card gives the place up, and the busy card has it.
        busyHold.arm(1);
        const std::int64_t letGoUs = base::steadyNowUs();
        largerHold.letGo();
        QVERIFY2(until([&] {
                     look();
                     return inLineNow == 0 && holdingNow == 1;
                 }),
                 "hung: the busy card had not the place 30 s after the larger card's turn");
        const std::int64_t tookUs = base::steadyNowUs() - letGoUs;
        qInfo() << "the busy card had the place" << tookUs << "us after the larger card's turn was let go";
        QVERIFY2(busyHold.waitUntilHeld(1), "hung: the busy card's second key frame was not decoded in 30 s");
        busyHold.letGo();
        QCOMPARE(card.stats().decoded, std::uint64_t{2});
        QVERIFY2(tookUs <= 250'000,
                 qPrintable(QStringLiteral("the busy card had the place %1 ms after the larger card's turn")
                                .arg(static_cast<double>(tookUs) / 1000.0)));
    }

    // (The outside review of 2026-11-05, F4; test_engine_scene's case of a screen whose copy goes on failing, by the
    // clock.) A server's screen comes once, and the card cannot take its copy for a while (its memory full); the host
    // draws when it is asked to, and at no other time. The copy is tried again at draws the engine asks for itself,
    // 50 ms after the first failure, twice as long after each one in a row up to a second, and once the card can take
    // it, the try after the seventh, a second after it, copies the screen (two tries at the second's cap: one that
    // doubled on, 1.6 and 3.2 s, passed when the card could take it after the fifth; outside review of 0.2.1, 5.6):
    // each try within a quarter of a second of its time but
    // one at the most (the decoding pool's timer and this host's looks, some tens of milliseconds here; one hold of a
    // builder VM's came to 259 ms), and that one within a second. What it fails that test_engine_scene does not (which
    // holds that no try comes before its time): a pace ten times too long and a try woken far later than its time (late
    // at every try), a screen left undrawn for seconds after the card can take it. (Before 0.2.1: three to ten tries in
    // two seconds, and the copy within two more.)
    void aScreenWhoseCopyGoesOnFailingIsTriedAtItsTime()
    {
        const std::unique_ptr<engine::Gpu> gpu = softwareGpu();
        QVERIFY(gpu != nullptr);
        std::atomic<int> asked{0};
        const auto ask = [&] { ++asked; };
        const std::unique_ptr<engine::Scene> scene = gpu->makeScene({ask, {}, ask});
        const engine::SizePx size{64, 32};
        base::Result<std::unique_ptr<engine::Canvas>> canvas = gpu->makeCanvas(size);
        QVERIFY(canvas.ok());
        engine::Stream& stream = scene->add(1, engine::Codec::Rgb);
        const engine::Placed whole[] = {{1, {0, 0, size.width, size.height}}};
        scene->place(whole);
        gpu->failTextures(std::numeric_limits<int>::max());
        const std::vector<std::uint8_t> grey(
            std::size_t{3} * static_cast<std::size_t>(size.width) * static_cast<std::size_t>(size.height), 0x80);
        const std::vector<std::byte> screen = base::screen::whole(size.width, size.height, grey);
        stream.push({screen, base::steadyNowUs(), false});
        // The host: a draw for every asking, as it comes, until `done` (30 s: a hang); when each draw began, on the
        // clock the engine reads, and whether it tried the copy and failed.
        int answered = 0;
        struct Draw {
            std::int64_t beganUs = 0;
            bool failed = false;
        };
        std::vector<Draw> draws;
        const auto host = [&](const std::function<bool()>& done) {
            StandStill::moved(
                "answering the engine's askings to draw, until the case's condition holds (30 s at the most)");
            const std::int64_t hungAt = base::steadyNowUs() + hangUs;
            while (!done()) {
                if (base::steadyNowUs() > hungAt) {
                    return false;
                }
                for (; answered < asked.load(); ++answered) {
                    const std::uint64_t refused = stream.stats().refused;
                    const std::int64_t began = base::steadyNowUs();
                    (void)scene->draw(canvas.value()->target());
                    draws.push_back({began, stream.stats().refused != refused});
                }
                QTest::qWait(5);
            }
            return true;
        };
        QVERIFY2(host([&] { return stream.stats().refused >= 7; }),
                 qPrintable(QStringLiteral("hung: %1 tries in 30 s").arg(stream.stats().refused)));
        gpu->failTextures(0);
        QVERIFY2(host([&] { return stream.stats().uploadedBytes != 0; }), "hung: not copied in 30 s");
        QCOMPARE(draws.size(), std::size_t{8});
        QString gaps;
        for (std::size_t at = 1; at < draws.size(); ++at) {
            gaps += QStringLiteral(" %1").arg(static_cast<double>(draws[at].beganUs - draws[at - 1].beganUs) / 1000.0);
        }
        qInfo().noquote() << "the tries, each after the one before (ms):" << gaps;
        std::int64_t timeUs = 50'000;
        int late = 0;
        for (std::size_t at = 1; at < draws.size(); ++at, timeUs = std::min<std::int64_t>(2 * timeUs, 1'000'000)) {
            QVERIFY(draws[at - 1].failed);
            const std::int64_t afterUs = draws[at].beganUs - draws[at - 1].beganUs;
            late += afterUs > timeUs + 250'000 ? 1 : 0;
            // (No try before its time, by this host's own clock, less ten milliseconds for where the engine reads its
            // moment: the upper bounds alone let a pace that stopped doubling at 800 ms pass. The outside re-check of
            // 0.2.1, 5.6.)
            QVERIFY2(
                afterUs + 10'000 >= timeUs,
                qPrintable(QStringLiteral("try %1 came %2 ms after the one before, before its time, %3 ms (tries:%4)")
                               .arg(at + 1)
                               .arg(static_cast<double>(afterUs) / 1000.0)
                               .arg(timeUs / 1000)
                               .arg(gaps)));
            QVERIFY2(afterUs <= timeUs + 1'000'000,
                     qPrintable(QStringLiteral("try %1 came %2 ms after the one before, its time is %3 ms (tries:%4)")
                                    .arg(at + 1)
                                    .arg(static_cast<double>(afterUs) / 1000.0)
                                    .arg(timeUs / 1000)
                                    .arg(gaps)));
        }
        QVERIFY2(late <= 1,
                 qPrintable(QStringLiteral("%1 of the tries came more than 250 ms after their time (tries:%2)")
                                .arg(late)
                                .arg(gaps)));
        QVERIFY(!draws.back().failed);
        QCOMPARE(stream.stats().uploadedBytes, std::uint64_t{3} * 64 * 32);
    }

    // 2c's reading, L4, by the clock: work that is retired while it runs is ended by the pool once its run is over, and
    // the one who retired it does not wait: five times, each retired from a thread of its own while its run is held,
    // all but one of the five back within 10 ms, where it takes some microseconds. A wait of the pool's for the run is
    // in every one of them, as the run is held through each. What it fails that test_engine_decode_pool does not
    // (retiredWorkEndsOnceItsRunIsOverAndNobodyWaits, which holds that it came back while the run was under way): a
    // retire that waits for the run a while and goes on (40 ms or a second, then on). (Before 0.2.1: under 50 ms.)
    void retiringWorkThatRunsComesBackAtOnce()
    {
        std::vector<std::int64_t> tookUs;
        for (int round = 0; round < 5; ++round) {
            // (Made before the pool, whose threads end the work by these: they end with it.)
            std::atomic<int> ended{0};
            std::atomic<std::int64_t> took{-1};
            engine::DecodePool pool(2);
            HeldWork work;
            const auto letGoAtTheEnd = qScopeGuard([&] {
                work.release();
                pool.forget(&work);
            });
            StandStill::moved("round " + std::to_string(round + 1) + ": its pool made, its work woken");
            pool.wake(&work, true);
            QVERIFY2(work.waitUntilRunning(), "hung: the work did not run in 30 s");
            std::thread retiring([&] {
                const std::int64_t began = base::steadyNowUs();
                pool.retire(&work, [&] { ++ended; });
                took = base::steadyNowUs() - began;
            });
            StandStill::moved("round " + std::to_string(round + 1) +
                              ": waiting for the retire to come back (30 s at the most)");
            const std::int64_t hungAt = base::steadyNowUs() + hangUs;
            while (took.load() < 0 && base::steadyNowUs() < hungAt) {
                std::this_thread::yield();
            }
            const bool back = took.load() >= 0;
            const bool underWay = work.isRunning();
            work.release();
            StandStill::moved("round " + std::to_string(round + 1) + ": its run let go of, the retiring thread joined");
            retiring.join();
            QVERIFY2(back, "hung: retiring work that runs waited 30 s for its run to be over");
            QVERIFY2(underWay, "retiring work that runs came back once its run was over");
            StandStill::moved("round " + std::to_string(round + 1) +
                              ": waiting for the work to be ended (30 s at the most)");
            const std::int64_t endedBy = base::steadyNowUs() + hangUs;
            while (ended.load() == 0 && base::steadyNowUs() < endedBy) {
                std::this_thread::yield();
            }
            QCOMPARE(ended.load(), 1);
            tookUs.push_back(took.load());
        }
        QString all;
        for (const std::int64_t us : tookUs) {
            all += QStringLiteral(" %1").arg(us);
        }
        qInfo().noquote() << "retiring work that runs took" << all << "us";
        QVERIFY2(
            allButOne(tookUs) < 10'000,
            qPrintable(QStringLiteral("retiring work that runs took%1 us, more than one of five over 10 ms").arg(all)));
    }

    // 9-C1 by the clock: a window's scene and its Gpu, ended on the interface thread while the longest still there may
    // be is being decoded, waited for the rest of that decoding (the second security review of 0.3.0). They do not:
    // three windows, all but one of them ended within 100 ms, where the device lives on until the decoding is over.
    // What it fails that test_engine_endings does not: an end that waits for the decoding a while and goes on.
    void closingAWindowWhileTheLongestStillDecodesTakesNoneOfIt()
    {
        const std::vector<std::byte> still = theLongestStill();
        std::vector<std::int64_t> tookUs;
        QString all;
        int underWay = 0;
        for (int window = 1; window <= 3; ++window) {
            const std::string which = "window " + std::to_string(window);
            std::unique_ptr<engine::Gpu> gpu = softwareGpu();
            QVERIFY(gpu != nullptr);
            std::unique_ptr<engine::Scene> scene = gpu->makeScene({});
            scene->add(1, engine::Codec::Still).push({still, base::steadyNowUs(), true});
            StandStill::moved(which + ": waiting for its decoding to begin (30 s at the most)");
            const std::int64_t hungAt = base::steadyNowUs() + hangUs;
            while (gpu->packetsTaken() == 0 && base::steadyNowUs() < hungAt) {
                std::this_thread::yield();
            }
            QVERIFY2(gpu->packetsTaken() == 1, "hung: the still was not begun in 30 s");
            StandStill::moved(which + ": its scene and its Gpu end");
            const std::int64_t began = base::steadyNowUs();
            scene.reset();
            gpu.reset();
            tookUs.push_back(base::steadyNowUs() - began);
            underWay += engine::Gpu::endingsUnderWay();
            StandStill::moved(which + ": waiting for its device to go (30 s at the most)");
            const std::int64_t goneBy = base::steadyNowUs() + hangUs;
            while (engine::Gpu::endingsUnderWay() != 0 && base::steadyNowUs() < goneBy) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            QCOMPARE(engine::Gpu::endingsUnderWay(), 0);
            all += QStringLiteral(" %1 (gone after %2)").arg(tookUs.back()).arg(base::steadyNowUs() - began);
        }
        qInfo().noquote() << "ending a window's engine while a still of" << still.size() << "bytes decodes took" << all
                          << "us";
        QVERIFY2(allButOne(tookUs) < 100'000,
                 qPrintable(QStringLiteral("ending a window's engine while a still decodes took%1 us, more than one of "
                                           "three over 100 ms")
                                .arg(all)));
        // (And it was being decoded: over by then, the case would show nothing.)
        QVERIFY2(underWay >= 2, qPrintable(QStringLiteral("only %1 of three were still being decoded").arg(underWay)));
    }
};
QTEST_GUILESS_MAIN(TestEngineRealtime)
#include "test_engine_realtime.moc"
