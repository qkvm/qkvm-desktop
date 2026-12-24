// test_engine_endings: a window's engine ends without waiting for a picture that is still being decoded (the second
// security review of 0.3.0, 9-C1: a decoder's call cannot be stopped partway, and a still within base/still_shape.h may
// take it a second, for which the interface thread stood still). What is still being decoded ends by itself afterwards,
// and tells the window nothing more. The decoding is held by the test itself (held_decoding.h), so that nothing here is
// judged by how long anything takes; how long it takes by the clock is test_engine_realtime's.
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// Windows' own, for the window and the device a test looks at; the first of them has to come first.
#include <windows.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <QCoreApplication>
#include <QProcess>
#include <QScopeGuard>
#include <QTest>

#include <qkvm/base/clock.h>
#include <qkvm/base/screen_changes.h>
#include <qkvm/engine/gpu.h>
#include <qkvm/engine/scene.h>

#include "clips.h"
#include "held_decoding.h"

using namespace qkvm;
using engine_tests::HeldDecoding;

namespace {

// The engine on Windows' software adapter, as test_engine_scene makes it.
std::unique_ptr<engine::Gpu> softwareGpu(const std::function<void()>& packetTaken = {})
{
    for (const bool checked : {true, false}) {
        engine::Gpu::Options options;
        options.software = true;
        options.checked = checked;
        options.packetTaken = packetTaken;
        if (base::Result<std::unique_ptr<engine::Gpu>> made = engine::Gpu::create(options)) {
            return std::move(made).value();
        }
    }
    return nullptr;
}

std::vector<std::byte> fileOf(const char* name)
{
    base::Result<std::vector<std::byte>> bytes = bench::readFile(std::filesystem::path(QKVM_TESTDATA) / name);
    return bytes ? std::move(bytes).value() : std::vector<std::byte>{};
}

// The first key frame of a made clip as a JetKVM's connection hands one over: a four-byte start code and its SPS first.
std::vector<std::byte> keyFrameOf(const char* clip)
{
    const std::vector<std::byte> bytes = fileOf(clip);
    const std::span<const std::byte> all(bytes);
    for (const bench::Cut& cut : bench::cutIntoPictures(all)) {
        const std::span<const std::byte> picture = all.subspan(cut.from, cut.size);
        for (std::size_t at = 0; cut.keyFrame && at + 3 < picture.size(); ++at) {
            if (picture[at] == std::byte{0} && picture[at + 1] == std::byte{0} && picture[at + 2] == std::byte{1} &&
                (static_cast<std::uint8_t>(picture[at + 3]) & 0x1F) == 7) {
                std::vector<std::byte> key{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}};
                key.insert(key.end(), picture.begin() + static_cast<std::ptrdiff_t>(at + 3), picture.end());
                return key;
            }
        }
    }
    return {};
}

// A window's host that counts what it is told, of any kind.
engine::Host counting(std::atomic<int>& told)
{
    return {[&told] { ++told; }, [&told](engine::Fault) { ++told; }, [&told] { ++told; }};
}

// The child whose main returns while a picture of a window that has closed is still being decoded: the decoding goes on
// until the statics of this program end, and a little longer, so that only a program that waits for it then (Endings)
// says that the device is gone. Its exit code is 0; 2 where the pictures are not there, 3 where no decoding began, 4
// where the window's engine had ended with its Gpu, so that nothing was tried.
int endsWhileDecoding()
{
    struct Shared {
        std::atomic<bool> began{false};
        std::atomic<bool> mainIsOver{false};
        Shared() = default;
        ~Shared()
        {
            std::fputs("the device is gone\n", stderr);
            std::fflush(stderr);
        }
        Shared(const Shared&) = delete;
        Shared& operator=(const Shared&) = delete;
    };
    const std::vector<std::byte> jpeg = fileOf("desktop-preview-480/001.jpg");
    if (jpeg.empty()) {
        return 2;
    }
    const auto shared = std::make_shared<Shared>();
    const auto longest = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    std::unique_ptr<engine::Gpu> gpu = softwareGpu([shared, longest] {
        shared->began = true;
        while (!shared->mainIsOver && std::chrono::steady_clock::now() < longest) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    });
    if (gpu == nullptr) {
        return 3;
    }
    // (Made after the engine's own static, and so gone before it.)
    static struct AsTheStaticsEnd {
        std::weak_ptr<Shared> shared;
        ~AsTheStaticsEnd()
        {
            if (const std::shared_ptr<Shared> there = shared.lock()) {
                there->mainIsOver = true;
            }
        }
    } asTheStaticsEnd;
    asTheStaticsEnd.shared = shared;
    std::unique_ptr<engine::Scene> scene = gpu->makeScene({});
    scene->add(1, engine::Codec::Still).push({jpeg, base::steadyNowUs(), true});
    while (!shared->began) {
        if (std::chrono::steady_clock::now() >= longest) {
            return 3;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    scene.reset();
    gpu.reset();
    if (engine::Gpu::endingsUnderWay() != 1) {
        return 4;
    }
    std::fputs("main returns\n", stderr);
    std::fflush(stderr);
    return 0;
}

} // namespace

class TestEndings : public QObject {
    Q_OBJECT

private:
    // Every kind of stream there is, each with a picture of its own.
    static void everyKindOfStream()
    {
        QTest::addColumn<int>("codec");
        QTest::addColumn<bool>("card");
        QTest::addColumn<bool>("large");
        QTest::addColumn<QByteArray>("picture");
        const auto row = [](const char* name, engine::Codec codec, bool card, bool large,
                            const std::vector<std::byte>& bytes) {
            QTest::newRow(name) << static_cast<int>(codec) << card << large
                                << QByteArray(reinterpret_cast<const char*>(bytes.data()),
                                              static_cast<qsizetype>(bytes.size()));
        };
        const std::vector<std::byte> jpeg = fileOf("desktop-preview-480/001.jpg");
        const std::vector<std::byte> key = keyFrameOf("desktop-1080p30.h264");
        const std::vector<std::uint8_t> grey(std::size_t{3} * 64 * 32, 0x80);
        row("a card's JPEG", engine::Codec::Still, true, false, jpeg);
        row("a JPEG shown large", engine::Codec::Still, false, true, jpeg);
        row("a card's key frame", engine::Codec::KeyFrameStill, true, false, key);
        row("live H.264 shown large", engine::Codec::H264, false, true, key);
        row("a server's screen shown large", engine::Codec::Rgb, false, true, base::screen::whole(64, 32, grey));
    }

    // The row's stream in this scene, its first picture held as it begins to be decoded and a second one waiting; false
    // where that did not come about.
    static bool decodeInto(engine::Scene& scene, engine::StreamId id, HeldDecoding& held)
    {
        QFETCH(const int, codec);
        QFETCH(const bool, card);
        QFETCH(const bool, large);
        QFETCH(const QByteArray, picture);
        const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(picture.constData()),
                                               static_cast<std::size_t>(picture.size()));
        engine::Stream& stream = scene.add(id, static_cast<engine::Codec>(codec));
        stream.shownAsACard(card);
        stream.shownAt({64, 32}, large ? engine::Importance::ShownLarge : engine::Importance::Preview);
        held.arm(1);
        stream.push({bytes, base::steadyNowUs(), true});
        const bool isHeld = held.waitUntilHeld(1);
        stream.push({bytes, base::steadyNowUs(), true});
        return isHeld;
    }

private slots:
    // A scene ends while a picture of its stream is being decoded, and comes back while it still is; its host, which is
    // gone right after it, is told nothing of that picture; and the stream goes once its decoding is over. (Before: the
    // scene's end, on the interface thread, waited for the decoding.)
    void aSceneEndsWhileItsStreamDecodes_data() { everyKindOfStream(); }
    void aSceneEndsWhileItsStreamDecodes()
    {
        HeldDecoding held;
        const std::unique_ptr<engine::Gpu> gpu = softwareGpu(held.hook());
        QVERIFY(gpu != nullptr);
        const auto letGoAtTheEnd = qScopeGuard([&held] { held.letGo(); });
        std::atomic<int> told{0};
        std::unique_ptr<engine::Scene> scene = gpu->makeScene(counting(told));
        QVERIFY2(decodeInto(*scene, 1, held), "hung: no decoding began in 20 s (or tools\\make_testdata.ps1's "
                                              "pictures are not there)");
        QCOMPARE(gpu->streams(), 1);
        const std::uint64_t taken = gpu->packetsTaken();
        scene.reset();
        QVERIFY2(held.stillHolds(1), "hung: the scene's end came back only once the decoding was let go of by the "
                                     "clock");
        QCOMPARE(gpu->streams(), 1);
        held.letGo();
        QTRY_COMPARE_WITH_TIMEOUT(gpu->streams(), 0, 20'000);
        QCOMPARE(told.load(), 0);
        QCOMPARE(gpu->packetsTaken(), taken); // (what waited behind it was not begun)
    }

    // The same for a stream that was taken away while it decoded, before its scene ended: the scene waited for those by
    // themselves.
    void aSceneEndsWhileAStreamItTookAwayDecodes()
    {
        const std::vector<std::byte> jpeg = fileOf("desktop-preview-480/001.jpg");
        QVERIFY2(!jpeg.empty(), "tools\\make_testdata.ps1 makes the pictures this test needs");
        HeldDecoding held;
        const std::unique_ptr<engine::Gpu> gpu = softwareGpu(held.hook());
        QVERIFY(gpu != nullptr);
        const auto letGoAtTheEnd = qScopeGuard([&held] { held.letGo(); });
        std::atomic<int> told{0};
        std::unique_ptr<engine::Scene> scene = gpu->makeScene(counting(told));
        held.arm(1);
        scene->add(1, engine::Codec::Still).push({jpeg, base::steadyNowUs(), true});
        QVERIFY2(held.waitUntilHeld(1), "hung: no decoding began in 20 s");
        scene->remove(1);
        scene.reset();
        QVERIFY2(held.stillHolds(1), "hung: the scene's end came back only once the decoding was let go of by the "
                                     "clock");
        held.letGo();
        QTRY_COMPARE_WITH_TIMEOUT(gpu->streams(), 0, 20'000);
        QCOMPARE(told.load(), 0);
    }

    // What the scene's end does wait for: a telling of its host that is under way. Whoever hosts it may be gone the
    // moment the end comes back.
    void aSceneThatEndsWaitsForATellingUnderWay()
    {
        const std::vector<std::byte> jpeg = fileOf("desktop-preview-480/001.jpg");
        QVERIFY2(!jpeg.empty(), "tools\\make_testdata.ps1 makes the pictures this test needs");
        HeldDecoding telling;
        const std::unique_ptr<engine::Gpu> gpu = softwareGpu();
        QVERIFY(gpu != nullptr);
        std::unique_ptr<engine::Scene> scene = gpu->makeScene({telling.hook(), {}, {}});
        telling.arm(1);
        scene->add(1, engine::Codec::Still).push({jpeg, base::steadyNowUs(), true});
        QVERIFY2(telling.waitUntilHeld(1), "hung: the host was told of no picture in 20 s");
        std::atomic<bool> ended{false};
        std::thread ending([&] {
            scene.reset();
            ended = true;
        });
        QTest::qWait(200); // (time to come back in, where it did not wait: a slow PC makes this prove less, never fail)
        const bool cameBack = ended.load();
        telling.letGo();
        ending.join();
        QVERIFY2(!cameBack, "the scene's end came back while its host was being told");
        QTRY_COMPARE_WITH_TIMEOUT(gpu->streams(), 0, 20'000);
    }

    // Many streams at once, a wall of cards of which every decoding thread has one in hand and the rest wait: all go,
    // and only those in hand go later.
    void aWallOfCardsEndsWhileItsThreadsDecode()
    {
        const std::vector<std::byte> jpeg = fileOf("desktop-preview-480/001.jpg");
        QVERIFY2(!jpeg.empty(), "tools\\make_testdata.ps1 makes the pictures this test needs");
        HeldDecoding held;
        engine::Gpu::Options options;
        options.software = true;
        options.decodeThreads = 4; // (previews have three of them)
        options.packetTaken = held.hook();
        base::Result<std::unique_ptr<engine::Gpu>> made = engine::Gpu::create(options);
        QVERIFY(made.ok());
        const std::unique_ptr<engine::Gpu> gpu = std::move(made).value();
        const auto letGoAtTheEnd = qScopeGuard([&held] { held.letGo(); });
        std::atomic<int> told{0};
        std::unique_ptr<engine::Scene> scene = gpu->makeScene(counting(told));
        held.arm(3);
        for (engine::StreamId card = 1; card <= 64; ++card) {
            engine::Stream& stream = scene->add(card, engine::Codec::Still);
            stream.shownAsACard(true);
            stream.push({jpeg, base::steadyNowUs(), true});
        }
        QVERIFY2(held.waitUntilHeld(3), "hung: three cards were not being decoded in 20 s");
        scene.reset();
        QVERIFY2(held.stillHolds(3), "hung: the wall's end came back only once a decoding was let go of by the clock");
        QCOMPARE(gpu->streams(), 3);
        held.letGo();
        QTRY_COMPARE_WITH_TIMEOUT(gpu->streams(), 0, 20'000);
        QCOMPARE(told.load(), 0);
        QCOMPARE(gpu->packetsTaken(), std::uint64_t{3});
    }

    // And the window's Gpu, which ends on the interface thread right after its scene, comes back while the picture is
    // still being decoded too; what that decoding needs stays, and all of it goes once it is over. (Before: the Gpu's
    // end joined its decoding threads.)
    void aGpuEndsWhileAStreamDecodes_data() { everyKindOfStream(); }
    void aGpuEndsWhileAStreamDecodes()
    {
        HeldDecoding held;
        const auto letGoAtTheEnd = qScopeGuard([&held] { held.letGo(); });
        // (Held by the engine's options alone, and so there for as long as the device and all with it is.)
        auto device = std::make_shared<int>(0);
        const std::weak_ptr<int> stillThere = device;
        std::unique_ptr<engine::Gpu> gpu = softwareGpu([hook = held.hook(), device = std::move(device)] { hook(); });
        QVERIFY(gpu != nullptr);
        QCOMPARE(engine::Gpu::endingsUnderWay(), 0);
        std::atomic<int> told{0};
        std::unique_ptr<engine::Scene> scene = gpu->makeScene(counting(told));
        QVERIFY2(decodeInto(*scene, 1, held), "hung: no decoding began in 20 s (or tools\\make_testdata.ps1's "
                                              "pictures are not there)");
        scene.reset();
        gpu.reset();
        QVERIFY2(held.stillHolds(1), "hung: the Gpu's end came back only once the decoding was let go of by the clock");
        QCOMPARE(engine::Gpu::endingsUnderWay(), 1);
        QVERIFY(!stillThere.expired());
        held.letGo();
        QTRY_COMPARE_WITH_TIMEOUT(engine::Gpu::endingsUnderWay(), 0, 20'000);
        QVERIFY(stillThere.expired());
        QCOMPARE(told.load(), 0);
    }

    // The device itself, which a decoding on the card uses to its end: it stays while the picture is being decoded, and
    // is gone once that is over, with nothing left that holds it.
    void theDeviceStaysUntilTheDecodingIsOverAndThenGoes()
    {
        const std::vector<std::byte> jpeg = fileOf("desktop-preview-480/001.jpg");
        QVERIFY2(!jpeg.empty(), "tools\\make_testdata.ps1 makes the pictures this test needs");
        HeldDecoding held;
        const auto letGoAtTheEnd = qScopeGuard([&held] { held.letGo(); });
        std::unique_ptr<engine::Gpu> gpu = softwareGpu(held.hook());
        QVERIFY(gpu != nullptr);
        const Microsoft::WRL::ComPtr<ID3D11Device> device(static_cast<ID3D11Device*>(gpu->nativeDevice()));
        // (How many hold the device, this test's own among them.)
        const auto holders = [&device] {
            device->AddRef();
            return device->Release();
        };
        std::unique_ptr<engine::Scene> scene = gpu->makeScene({});
        held.arm(1);
        scene->add(1, engine::Codec::Still).push({jpeg, base::steadyNowUs(), true});
        QVERIFY2(held.waitUntilHeld(1), "hung: no decoding began in 20 s");
        scene.reset();
        gpu.reset();
        QTest::qWait(200); // (time for a device that does not wait to go: a slow PC makes this prove less, never fail)
        QVERIFY2(held.stillHolds(1), "hung: the Gpu's end came back only once the decoding was let go of by the clock");
        QVERIFY2(holders() > 1, "the device went while a picture of it was still being decoded");
        held.letGo();
        QTRY_COMPARE_WITH_TIMEOUT(engine::Gpu::endingsUnderWay(), 0, 20'000);
        QCOMPARE(holders(), 1UL);
    }

    // A window may have one chain of buffers. The one of an engine that ended during a decoding is gone as its Gpu is,
    // though the device is still there: the window's next engine makes its own at once.
    void theWindowOfAnEngineThatEndedCanBeDrawnInByTheNext()
    {
        const std::vector<std::byte> jpeg = fileOf("desktop-preview-480/001.jpg");
        QVERIFY2(!jpeg.empty(), "tools\\make_testdata.ps1 makes the pictures this test needs");
        const HWND window = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"qKVM engine endings", WS_OVERLAPPEDWINDOW, 0,
                                            0, 320, 180, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        QVERIFY(window != nullptr);
        HeldDecoding held;
        const auto atTheEnd = qScopeGuard([&held, window] {
            held.letGo();
            DestroyWindow(window);
        });
        std::unique_ptr<engine::Gpu> gpu = softwareGpu(held.hook());
        QVERIFY(gpu != nullptr);
        std::unique_ptr<engine::Scene> scene = gpu->makeScene({});
        {
            base::Result<std::unique_ptr<engine::Surface>> surface = gpu->makeSurface(window);
            QVERIFY2(surface.ok(), surface ? "" : surface.error().message.c_str());
            scene->draw(surface.value()->target());
        }
        held.arm(1);
        scene->add(1, engine::Codec::Still).push({jpeg, base::steadyNowUs(), true});
        QVERIFY2(held.waitUntilHeld(1), "hung: no decoding began in 20 s");
        scene.reset();
        gpu.reset();
        QVERIFY2(held.stillHolds(1), "hung: the Gpu's end came back only once the decoding was let go of by the clock");
        const std::unique_ptr<engine::Gpu> next = softwareGpu();
        QVERIFY(next != nullptr);
        base::Result<std::unique_ptr<engine::Surface>> surface = next->makeSurface(window);
        QVERIFY2(surface.ok(), surface ? "" : surface.error().message.c_str());
        QVERIFY(surface.value()->target().renderTargetView != nullptr);
        surface.value().reset();
    }

    // A Gpu of which nothing is being decoded ends with its end, as it always did: no thread is made for it.
    void aGpuThatDecodesNothingEndsAtOnce()
    {
        auto device = std::make_shared<int>(0);
        const std::weak_ptr<int> stillThere = device;
        std::unique_ptr<engine::Gpu> gpu = softwareGpu([device = std::move(device)] {});
        QVERIFY(gpu != nullptr);
        std::unique_ptr<engine::Scene> scene = gpu->makeScene({});
        scene->add(1, engine::Codec::Still);
        scene.reset();
        QVERIFY(!stillThere.expired());
        gpu.reset();
        QVERIFY(stillThere.expired());
        QCOMPARE(engine::Gpu::endingsUnderWay(), 0);
    }

    // Three windows closed one after the other, each during a decoding of its own, while a fourth is open: none of them
    // waits, the open one goes on showing pictures, and each device goes as its own decoding is over.
    void windowsClosedWhileTheyDecodeLeaveAnOpenOneAlone()
    {
        // (Two by turns: the same still again tells nobody anything.)
        const std::vector<std::byte> jpeg = fileOf("desktop-preview-480/001.jpg");
        const std::vector<std::byte> next = fileOf("desktop-preview-480/002.jpg");
        QVERIFY2(!jpeg.empty() && !next.empty(), "tools\\make_testdata.ps1 makes the pictures this test needs");
        const std::unique_ptr<engine::Gpu> open = softwareGpu();
        QVERIFY(open != nullptr);
        std::atomic<int> toldTheOpen{0};
        const std::unique_ptr<engine::Scene> openScene = open->makeScene(counting(toldTheOpen));
        engine::Stream& openStream = openScene->add(1, engine::Codec::Still);
        std::vector<std::unique_ptr<HeldDecoding>> held;
        const auto letGoAtTheEnd = qScopeGuard([&held] {
            for (const std::unique_ptr<HeldDecoding>& one : held) {
                one->letGo();
            }
        });
        for (int closed = 1; closed <= 3; ++closed) {
            held.push_back(std::make_unique<HeldDecoding>());
            std::unique_ptr<engine::Gpu> gpu = softwareGpu(held.back()->hook());
            QVERIFY(gpu != nullptr);
            std::unique_ptr<engine::Scene> scene = gpu->makeScene({});
            held.back()->arm(1);
            scene->add(1, engine::Codec::Still).push({jpeg, base::steadyNowUs(), true});
            QVERIFY2(held.back()->waitUntilHeld(1), "hung: no decoding began in 20 s");
            scene.reset();
            gpu.reset();
            QVERIFY2(held.back()->stillHolds(1), "hung: a window's end came back only once its decoding was let go of "
                                                 "by the clock");
            QCOMPARE(engine::Gpu::endingsUnderWay(), closed);
            const int before = toldTheOpen.load();
            openStream.push({closed % 2 == 0 ? next : jpeg, base::steadyNowUs(), true});
            QTRY_VERIFY_WITH_TIMEOUT(toldTheOpen.load() > before, 20'000);
        }
        for (int left = 2; left >= 0; --left) {
            held[static_cast<std::size_t>(left)]->letGo();
            QTRY_COMPARE_WITH_TIMEOUT(engine::Gpu::endingsUnderWay(), left, 20'000);
        }
        QCOMPARE(open->streams(), 1);
    }

    // The program itself may end while a picture of a window it closed is still being decoded: it waits for that then,
    // with the device, and ends as it should (a thread cut inside FFmpeg or a graphics driver is what may not be).
    void theProgramsEndWaitsForWhatIsStillDecoded()
    {
        QProcess child;
        child.setProgram(QCoreApplication::applicationFilePath());
        child.setArguments({QStringLiteral("--ends-while-decoding")});
        child.setProcessChannelMode(QProcess::MergedChannels);
        child.start();
        const bool ended = child.waitForFinished(60'000);
        if (!ended) {
            child.kill();
            child.waitForFinished();
        }
        const QString said = QString::fromLocal8Bit(child.readAll());
        QVERIFY2(ended, qPrintable(QStringLiteral("hung: the child had not ended in 60 s: %1").arg(said)));
        QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0,
                 qPrintable(QStringLiteral("the child ended with %1: %2").arg(child.exitCode()).arg(said)));
        const qsizetype returned = said.indexOf(QLatin1StringView("main returns"));
        QVERIFY2(returned >= 0, qPrintable(said));
        QVERIFY2(said.indexOf(QLatin1StringView("the device is gone")) > returned,
                 qPrintable(QStringLiteral("the program did not wait for the decoding as it ended: %1").arg(said)));
    }
};

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--ends-while-decoding") {
        return endsWhileDecoding();
    }
    QCoreApplication application(argc, argv);
    TestEndings test;
    return QTest::qExec(&test, argc, argv);
}
#include "test_endings.moc"
