#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <source_location>
#include <thread>
#include <utility>

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPoint>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QThreadPool>
#include <QTimeZone>

#include <qkvm/core/kvm_editing.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/screen_watch.h>
#include <qkvm/core/settings.h>

#include "made_up_kvm.h"
#include "memory_secrets.h"
#include "stand_in.h"

#include <qt_windows.h>

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::ScreenWatch;
using core::testing::MadeUpKvm;
using core::testing::MemorySecrets;

namespace {

// The program's end while a picture is read from a disk or share that stalls (z5.4), in a program of its own that this
// test starts: a watch that reads one, gone with the application object after it as the program's main does at a
// quit. Its read is held for as long as the process is there.
constexpr char endWhileAPictureIsRead[] = "QKVM_TEST_END_WHILE_A_PICTURE_IS_READ";

int endingWhileAPictureIsRead()
{
    int argc = 1;
    char name[] = "test_core_screen_watch";
    char* argv[] = {name, nullptr};
    auto application = std::make_unique<QCoreApplication>(argc, argv);
    const QTemporaryDir folder;
    static std::atomic<bool> hold = false;
    static std::atomic<bool> held = false;
    ScreenWatch::Times times;
    times.filesWithinMs = 300;
    times.whileFiling = [] {
        while (hold) {
            held = true;
            QThread::msleep(50);
        }
    };
    auto watch = std::make_unique<ScreenWatch>(times);
    watch->keepIn(folder.path());
    if (!QTest::qWaitFor([&watch] { return !watch->isReading() && !watch->isFiling(); }, 20'000)) {
        return 2;
    }
    hold = true;
    watch->askPicture(u"k1"_s, u"1793000000000"_s, [](const std::optional<QByteArray>&) {});
    if (!QTest::qWaitFor([] { return held.load(); }, 20'000)) {
        return 3;
    }
    watch.reset();
    application.reset();
    std::puts("ENDED");
    static_cast<void>(std::fflush(stdout));
    return 0;
}

// And the same with a write of the history under way as the watch goes, which ends a moment after the watch has
// waited as long as it does (F3 of the outside code review of 0.4.0): the program's end waits for that write, and for
// no read. (The application object's end waited for the read too, for as long as the process was there.)
constexpr char endWhileAWriteEnds[] = "QKVM_TEST_END_WHILE_A_WRITE_ENDS";

int endingWhileAWriteEnds()
{
    int argc = 1;
    char name[] = "test_core_screen_watch";
    char* argv[] = {name, nullptr};
    auto application = std::make_unique<QCoreApplication>(argc, argv);
    const QTemporaryDir folder;
    static std::atomic<bool> holdRead = false;
    static std::atomic<bool> readHeld = false;
    static std::atomic<bool> holdWrite = false;
    static std::atomic<bool> writeHeld = false;
    ScreenWatch::Times times;
    times.filesWithinMs = 300;
    times.whileFiling = [] {
        while (holdRead) {
            readHeld = true;
            QThread::msleep(50);
        }
    };
    times.whileSaving = [] {
        while (holdWrite) {
            writeHeld = true;
            QThread::msleep(20);
        }
    };
    auto watch = std::make_unique<ScreenWatch>(times);
    watch->keepIn(folder.path());
    if (!QTest::qWaitFor([&watch] { return !watch->isReading() && !watch->isFiling(); }, 20'000)) {
        return 2;
    }
    holdRead = true;
    watch->askPicture(u"k1"_s, u"1793000000000"_s, [](const std::optional<QByteArray>&) {});
    if (!QTest::qWaitFor([] { return readHeld.load(); }, 20'000)) {
        return 3;
    }
    const QString history = QDir(folder.path()).filePath(u"screens.json"_s);
    QFile::remove(history);
    holdWrite = true;
    watch->forget(u"not one of its KVMs"_s); // (no id, and nothing of it: a write of the history alone)
    if (!QTest::qWaitFor([] { return writeHeld.load(); }, 20'000)) {
        return 4;
    }
    std::thread([] {
        QThread::msleep(1000);
        holdWrite = false;
    }).detach();
    watch.reset();
    application.reset();
    std::puts(QFile::exists(history) ? "ENDED, WRITTEN" : "ENDED, NOT WRITTEN");
    static_cast<void>(std::fflush(stdout));
    return 0;
}

// F3 of the second outside code review of 0.4.0: a KVM's own thread, where its pictures are kept, a read of one of them
// for Details that stalls, and then changes of that KVM behind the read (a new alert's picture to keep, and the KVM
// taken off the wall). And the security pass of the same round, F1: the history itself read from a share that stops
// answering, at the start. In a program of its own each (TestScreenWatch::endingWithAChangeBehindAStalledRead and
// endingWhileTheHistoryIsRead), whose read is held for as long as the process is there.
constexpr char endWithAChangeBehindARead[] = "QKVM_TEST_END_WITH_A_CHANGE_BEHIND_A_READ";
constexpr char endWhileTheHistoryIsRead[] = "QKVM_TEST_END_WHILE_THE_HISTORY_IS_READ";

} // namespace

// The screen watches of this PC's own wall (c7; the web's screens.py): no signal, or a screen unchanged, for N minutes,
// told once with the picture that set it off, kept beside the settings; back to normal when it is over, also after a
// restart; pictures compared off the interface thread; kept 30 days, and gone with their KVM.
class TestScreenWatch : public QObject {
    Q_OBJECT

public:
    // (Before the test's own application is made: the program of a case of the program's end, z5.4.)
    static void initMain()
    {
        if (qEnvironmentVariableIsSet(endWhileAPictureIsRead)) {
            std::exit(endingWhileAPictureIsRead());
        }
        if (qEnvironmentVariableIsSet(endWhileAWriteEnds)) {
            std::exit(endingWhileAWriteEnds());
        }
        if (qEnvironmentVariableIsSet(endWithAChangeBehindARead)) {
            std::exit(endingWithAChangeBehindAStalledRead());
        }
        if (qEnvironmentVariableIsSet(endWhileTheHistoryIsRead)) {
            std::exit(endingWhileTheHistoryIsRead());
        }
    }

private:
    // A screen of one shade, with a light box where one is asked for (a pointer, a window): the beginning of a JPEG
    // that says its size, and behind it what the test's decoder reads (shrunk). Core decodes no pictures: the program
    // hands its watches a decoder (ui's shrunkScreen, tried in test_ui_own_screen_alerts).
    static QByteArray screen(int shade, std::optional<QPoint> box = std::nullopt, int width = 640, int height = 360)
    {
        return core::testing::jpeg(width, height, 8) + static_cast<char>(shade) + (box ? 'b' : 'n');
    }
    static std::optional<QByteArray> shrunk(const QByteArray& picture)
    {
        if (picture.size() < 2) {
            return std::nullopt;
        }
        QByteArray squares(qsizetype{ScreenWatch::across} * ScreenWatch::down, picture.at(picture.size() - 2));
        if (picture.endsWith('b')) {
            for (int at = 0; at < 200; ++at) {
                squares[at] = static_cast<char>(255);
            }
        }
        return squares;
    }

    struct Clocks {
        qint64 ms = 1000;
        QDateTime wall = QDateTime(QDate(2026, 11, 6), QTime(12, 0), QTimeZone(QTimeZone::UTC));
    };
    static ScreenWatch::Times timesOf(Clocks& clocks)
    {
        ScreenWatch::Times times;
        times.roundMs = 3'600'000; // (the test has its rounds made: roundNow)
        times.minuteMs = 1000;
        times.clockMs = [&clocks] { return clocks.ms; };
        times.wallClock = [&clocks] { return clocks.wall.addMSecs(clocks.ms); };
        times.shrink = &TestScreenWatch::shrunk;
        // (The watch waits for its file thread as long as it takes where it goes, and not for the two seconds a program
        // gives it: a slow machine outruns those, and a write that is still to come would then recreate the folder of
        // a case that is over; the fifth re-check of the outside review of 0.2.1, u5.7. The case of the bound itself
        // sets its own.)
        times.filesWithinMs = 60'000;
        times.writeWithinMs = 100;
        return times;
    }
    // F3 of the second outside code review of 0.4.0, the program of that case: a KVM whose screen stood still is told
    // (its pictures kept in its own thread); a read of its picture, for Details, stalls there; the screen moves, and
    // stands still again, whose alert's picture is to be kept in that thread; and the KVM is taken off the wall
    // meanwhile, whose pictures go in that thread too. Then the program ends, as its main ends it.
    static int endingWithAChangeBehindAStalledRead()
    {
        int argc = 1;
        char name[] = "test_core_screen_watch";
        char* argv[] = {name, nullptr};
        auto application = std::make_unique<QCoreApplication>(argc, argv);
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        times.filesWithinMs = 300;
        // (The first thing a file thread begins once armed is held: the read.)
        static std::atomic<bool> armed = false;
        static std::atomic<bool> holdRead = false;
        static std::atomic<bool> readHeld = false;
        times.whileFiling = [] {
            if (armed.exchange(false)) {
                while (holdRead) {
                    readHeld = true;
                    QThread::msleep(50);
                }
            }
        };
        auto watch = std::make_unique<ScreenWatch>(times);
        QList<ScreenWatch::Event> told;
        QObject::connect(watch.get(), &ScreenWatch::alerted, watch.get(),
                         [&told](const ScreenWatch::Event& event) { told.append(event); });
        const auto idle = [&watch] {
            return QTest::qWaitFor(
                [&watch] {
                    return !watch->isReading() && !watch->isComparing() && !watch->isTelling() && !watch->isFiling();
                },
                20'000);
        };
        watch->keepIn(folder.path());
        watch->watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 0, 2}}; });
        if (!idle()) {
            return 2;
        }
        watch->roundNow();
        const QByteArray still = screen(40);
        for (int second = 0; second < 3; ++second) {
            if (!idle()) {
                return 3;
            }
            watch->saw(u"k1"_s, still, true);
            watch->roundNow();
            clocks.ms += 1000;
        }
        if (!idle() || told.size() != 1 || told.constFirst().stamp.isEmpty()) {
            return 4;
        }
        holdRead = true;
        armed = true;
        watch->askPicture(u"k1"_s, told.constFirst().stamp, [](const std::optional<QByteArray>&) {});
        if (!QTest::qWaitFor([] { return readHeld.load(); }, 20'000)) {
            return 5;
        }
        // (The screen moves, which is said at once; and then stands still again for its minutes, whose alert's picture
        // is kept in the KVM's thread, behind the read.)
        const QByteArray moved = screen(40, QPoint(100, 100));
        for (int second = 0; second < 3; ++second) {
            watch->saw(u"k1"_s, moved, true);
            watch->roundNow();
            if (!QTest::qWaitFor([&watch] { return !watch->isComparing(); }, 20'000)) {
                return 6;
            }
            clocks.ms += 1000;
        }
        if (!watch->isTelling() || told.size() != 2) {
            return 7; // (the case does not stand: nothing waits behind the read)
        }
        watch->forget(u"k1"_s);
        watch.reset();
        application.reset();
        std::puts("ENDED");
        static_cast<void>(std::fflush(stdout));
        return 0;
    }

    // The security pass's F1, the program of that case: the history read at the start, held, and the program ending.
    static int endingWhileTheHistoryIsRead()
    {
        int argc = 1;
        char name[] = "test_core_screen_watch";
        char* argv[] = {name, nullptr};
        auto application = std::make_unique<QCoreApplication>(argc, argv);
        const QTemporaryDir folder;
        static std::atomic<bool> hold = true;
        static std::atomic<bool> held = false;
        ScreenWatch::Times times;
        times.filesWithinMs = 300;
        times.whileFiling = [] {
            while (hold) {
                held = true;
                QThread::msleep(50);
            }
        };
        auto watch = std::make_unique<ScreenWatch>(times);
        watch->keepIn(folder.path());
        if (!QTest::qWaitFor([] { return held.load(); }, 20'000)) {
            return 2;
        }
        watch.reset();
        application.reset();
        std::puts("ENDED");
        static_cast<void>(std::fflush(stdout));
        return 0;
    }
    // A program of a case of the program's end, run to its end or for 30 s at the most: whether it ended, and what it
    // said.
    static std::pair<bool, QByteArray> ranInItsOwnProgram(const char* mode)
    {
        QProcess program;
        program.setProgram(QCoreApplication::applicationFilePath());
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QString::fromLatin1(mode), u"1"_s);
        program.setProcessEnvironment(environment);
        program.start();
        if (!program.waitForStarted(10'000)) {
            return {false, "it did not start"};
        }
        const bool ended = program.waitForFinished(30'000);
        if (!ended) {
            program.kill();
            program.waitForFinished(5000);
        }
        QByteArray said = program.readAllStandardOutput() + program.readAllStandardError();
        if (ended && (program.exitStatus() != QProcess::NormalExit || program.exitCode() != 0)) {
            said += "\n(it ended with " + QByteArray::number(program.exitCode()) + ")";
            return {false, said};
        }
        return {ended, said};
    }
    // A round, once what stands is read back (none is made before), and whatever it tells once it is over: its
    // comparing done and its alerts, pictures kept first, said (ScreenWatch::isTelling), taken then and not after a
    // time. A round that was not over within a minute, or in which what stands was not read back, fails the case where
    // it is made, and is no quiet round: what it told is then unknown, and an empty list from it would read as nothing
    // told (the second re-check of the outside review of 0.2.1, r5.2; `expected` is what a round is to tell, at the
    // least).
    static QList<ScreenWatch::Event> round(ScreenWatch& watch, qsizetype expected = 0,
                                           std::source_location where = std::source_location::current())
    {
        const auto failed = [&where](const char* why) {
            QTest::qFail(why, where.file_name(), static_cast<int>(where.line()));
            return QList<ScreenWatch::Event>();
        };
        if (!QTest::qWaitFor([&] { return !watch.isReading(); }, 60'000)) {
            return failed("what stands was not read back within a minute: no round was made");
        }
        // (A round before it is over by now: the one that follows is made of what it left.)
        if (!QTest::qWaitFor([&] { return !watch.isComparing() && !watch.isTelling(); }, 60'000)) {
            return failed("a round before it was not over within a minute: no round was made");
        }
        QSignalSpy said(&watch, &ScreenWatch::alerted);
        watch.roundNow();
        if (!QTest::qWaitFor([&] { return !watch.isComparing() && !watch.isTelling(); }, 60'000)) {
            return failed("the round was not over within a minute: what it told is not known");
        }
        QList<ScreenWatch::Event> told;
        for (const QList<QVariant>& one : std::as_const(said)) {
            told.append(one.at(0).value<ScreenWatch::Event>());
        }
        if (told.size() < expected) {
            QTest::qFail(qPrintable(u"the round told %1 of the %2 it was to tell"_s.arg(told.size()).arg(expected)),
                         where.file_name(), static_cast<int>(where.line()));
        }
        return told;
    }
    static QStringList pictures(const QString& folder) { return QDir(folder).entryList({u"*.jpg"_s}, QDir::Files); }
    // The file thread held where it is as it begins what it does next, for as long as the test says and not for a time
    // (a hold that lets go by itself after a while is one a slow machine outruns: the fourth re-check of the outside
    // review of 0.2.1, u5.7), and let go of where the test ends, whichever way, before the folder it writes in is gone.
    struct HeldFiles {
        std::shared_ptr<std::atomic<bool>> held = std::make_shared<std::atomic<bool>>(false);
        // How many things of its thread go by before it is held (it does one thing at a time): 1 lets the history
        // that is written as an alert is found through, and holds the picture that follows it.
        std::shared_ptr<std::atomic<int>> passes = std::make_shared<std::atomic<int>>(0);
        std::function<void()> hook() const
        {
            return [held = held, passes = passes] {
                if (*held && passes->load() > 0) {
                    --*passes;
                    return;
                }
                while (*held) {
                    QThread::msleep(5);
                }
            };
        }
        void hold(int letThrough = 0)
        {
            *passes = letThrough;
            *held = true;
        }
        void letGo() { *held = false; }
    };
    // What its file threads have been given so far is done, and what they made known is taken in. No call of its own is
    // left behind that could write where the case no longer is, and the result is the caller's to assert (the sixth
    // re-check of the outside review of 0.2.1, w5.6: the wait was a call that wrote into a local of the helper, and a
    // wait that ran out went back to a case that went on).
    static bool filesDone(ScreenWatch& watch)
    {
        return QTest::qWaitFor([&watch] { return !watch.isFiling() && !watch.isTelling() && !watch.isReading(); },
                               60'000);
    }
    // The picture a watch keeps under `stamp`, in `picture`; false where it did not answer within a minute. The answer
    // is held by something both share, so that a call that comes after the wait gave up writes nowhere that is gone
    // (the sixth, w5.6).
    static bool askedPicture(ScreenWatch& watch, const QString& machine, const QString& stamp,
                             std::optional<QByteArray>& picture)
    {
        const auto answer = std::make_shared<std::optional<std::optional<QByteArray>>>();
        watch.askPicture(machine, stamp, [answer](const std::optional<QByteArray>& bytes) { *answer = bytes; });
        if (!QTest::qWaitFor([&answer] { return answer->has_value(); }, 60'000)) {
            return false;
        }
        picture = **answer;
        return true;
    }
    // One alert as the state file holds it.
    static QJsonObject entry(const QString& watch, bool back, const QString& stamp = {})
    {
        return {{u"watch"_s, watch},
                {u"back"_s, back},
                {u"minutes"_s, 3},
                {u"lasted"_s, 0},
                {u"at"_s, u"2026-11-06T12:00:00.000Z"_s},
                {u"stamp"_s, stamp},
                {u"pictureAt"_s, stamp.isEmpty() ? QString() : u"2026-11-06T11:59:00.000Z"_s}};
    }
    // One KVM as the state file holds it: what stands, and its history, the newest first.
    static QJsonObject kvmOf(const QJsonArray& told, const QJsonArray& said)
    {
        return {{u"told"_s, told}, {u"said"_s, said}};
    }
    // The state file as a run before this one left it.
    static bool seed(const QString& folder, const QJsonObject& machines)
    {
        QFile file(QDir(folder).filePath(u"screens.json"_s));
        const QByteArray bytes =
            QJsonDocument(QJsonObject{{u"version"_s, 1}, {u"machines"_s, machines}}).toJson(QJsonDocument::Compact);
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    }
    // The state file in `folder` as it stands there now. (Where the watch may be writing it, read between its writes:
    // SavesApart.)
    static QByteArray stateOf(const QString& folder)
    {
        QFile file(QDir(folder).filePath(u"screens.json"_s));
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }
    // What a state file of `bytes` says of a KVM: {told, said} (empty where nothing is).
    static QJsonObject keptIn(const QByteArray& bytes, const QString& machine)
    {
        return QJsonDocument::fromJson(bytes).object().value(u"machines"_s).toObject().value(machine).toObject();
    }
    // What the file in `folder` says of a KVM, as it stands there now.
    static QJsonObject keptOf(const QString& folder, const QString& machine)
    {
        return keptIn(stateOf(folder), machine);
    }
    // The file read between the watch's writes of it, and not while one is under way (Times::whileSaving, whenSaved): a
    // write puts the newer file in place of the older one by renaming it over that, which anyone who has the older one
    // open then makes fail, whatever it shares, and what it held is not in the file until the next write (the review of
    // the eighth re-check's fixes: a case that read the file over and over as it waited for an entry waited in vain,
    // once, on a loaded machine).
    struct SavesApart {
        struct Shared {
            std::mutex lock;
            bool reading = false; // (a write that is to begin waits for it)
            bool writing = false;
        };
        std::shared_ptr<Shared> shared = std::make_shared<Shared>();
        std::function<void()> before() const
        {
            return [shared = shared] {
                std::unique_lock hold(shared->lock);
                while (shared->reading) {
                    hold.unlock();
                    QThread::msleep(2);
                    hold.lock();
                }
                shared->writing = true;
            };
        }
        std::function<void()> after() const
        {
            return [shared = shared] {
                const std::lock_guard hold(shared->lock);
                shared->writing = false;
            };
        }
        // The file as the last write that is done left it (empty where it is not there, or where a write under way
        // was not done within 20 s).
        QByteArray read(const QString& folder) const
        {
            {
                const std::lock_guard hold(shared->lock);
                shared->reading = true;
            }
            QElapsedTimer waited;
            waited.start();
            bool between = false;
            while (!between && waited.elapsed() < 20'000) {
                {
                    const std::lock_guard hold(shared->lock);
                    between = !shared->writing;
                }
                if (!between) {
                    QThread::msleep(2);
                }
            }
            QByteArray bytes = between ? stateOf(folder) : QByteArray();
            const std::lock_guard hold(shared->lock);
            shared->reading = false;
            return bytes;
        }
    };

private slots:
    void initTestCase()
    {
        qRegisterMetaType<ScreenWatch::Event>();
        const core::KvmdDevice first(core::KvmdDevice::Where{}, QString());
    }

    // A watch that goes while its file thread is still at work says so, and leaves what is left to the program: no case
    // but the one of that bound leaves a write that would come after its folder is gone (the fifth re-check of the
    // outside review of 0.2.1, u5.7), nor a picture's reading (z5.4) but those that say so.
    void init() { QTest::failOnWarning(QRegularExpression(u"screen watches. files were still being read"_s)); }

    void minutesAreHeldToADay()
    {
        QCOMPARE(ScreenWatch::minutesFrom(-5), 0);
        QCOMPARE(ScreenWatch::minutesFrom(0), 0);
        QCOMPARE(ScreenWatch::minutesFrom(30), 30);
        QCOMPARE(ScreenWatch::minutesFrom(5000), 1440);
    }

    void aScreenUnchangedForItsMinutesIsToldWithItsPictureAndBackWhenItChanges()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 0, 2}}; });
        static_cast<void>(round(watch)); // (who is watched is learnt at a round)
        const QByteArray still = screen(40);
        for (int second = 0; second < 2; ++second) {
            watch.saw(u"k1"_s, still, true);
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        watch.saw(u"k1"_s, still, true);
        const QList<ScreenWatch::Event> told = round(watch, 1);
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.constFirst().watch, u"unchanged"_s);
        QVERIFY(!told.constFirst().back);
        QCOMPARE(told.constFirst().minutes, 2);
        QVERIFY(!told.constFirst().stamp.isEmpty());
        QCOMPARE(pictures(folder.path()), QStringList{u"k1-"_s + told.constFirst().stamp + u".jpg"_s});
        QCOMPARE(watch.standing(u"k1"_s), QStringList{u"unchanged"_s});
        // Told once.
        clocks.ms += 1000;
        watch.saw(u"k1"_s, still, true);
        QVERIFY(round(watch).isEmpty());
        // Its picture, as it was kept.
        std::optional<QByteArray> kept;
        QVERIFY2(askedPicture(watch, u"k1"_s, told.constFirst().stamp, kept), "the watch did not give the picture");
        QCOMPARE(kept.value_or(QByteArray()), still);
        // A window that opened: back to normal.
        clocks.ms += 1000;
        watch.saw(u"k1"_s, screen(40, QPoint(100, 100)), true);
        const QList<ScreenWatch::Event> back = round(watch, 1);
        QCOMPARE(back.size(), 1);
        QVERIFY(back.constFirst().back);
        QVERIFY(watch.standing(u"k1"_s).isEmpty());
        QCOMPARE(watch.told(u"k1"_s).size(), 2);
        // Unchanged again: only the last alert's picture is kept.
        const QByteArray window = screen(40, QPoint(100, 100));
        for (int second = 0; second < 3; ++second) {
            clocks.ms += 1000;
            watch.saw(u"k1"_s, window, true);
            static_cast<void>(round(watch));
        }
        QCOMPARE(watch.standing(u"k1"_s), QStringList{u"unchanged"_s});
        QTRY_COMPARE(pictures(folder.path()).size(), 1);
        QVERIFY(pictures(folder.path()).constFirst() != u"k1-"_s + told.constFirst().stamp + u".jpg"_s);
    }

    void picturesAreComparedOffTheInterfaceThread()
    {
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        std::atomic<bool> elsewhere = false;
        QThread* const here = QThread::currentThread();
        times.whileComparing = [&elsewhere, here] { elsewhere = QThread::currentThread() != here; };
        ScreenWatch watch(times);
        watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 0, 2}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(40, std::nullopt, 3840, 2160), true);
        watch.roundNow();
        // (The round is back before the picture is shrunk: that is done in the pool, and told back.)
        QVERIFY(watch.isComparing());
        QTRY_VERIFY(!watch.isComparing());
        QVERIFY(elsewhere);
    }

    void noSignalForItsMinutesIsToldWithTheLastPictureAndBackWithAPicture()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 3, 0}}; });
        static_cast<void>(round(watch));
        const QByteArray last = screen(90);
        watch.saw(u"k1"_s, last, true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        for (int second = 0; second < 3; ++second) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        const QList<ScreenWatch::Event> told = round(watch, 1);
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.constFirst().watch, u"no_signal"_s);
        QVERIFY(!told.constFirst().stamp.isEmpty());
        std::optional<QByteArray> kept;
        QVERIFY2(askedPicture(watch, u"k1"_s, told.constFirst().stamp, kept), "the watch did not give the picture");
        QCOMPARE(kept.value_or(QByteArray()), last);
        // Away for a while is neither: it stands.
        state = u"offline"_s;
        QVERIFY(round(watch).isEmpty());
        state = u"online"_s;
        const QList<ScreenWatch::Event> back = round(watch, 1);
        QCOMPARE(back.size(), 1);
        QVERIFY(back.constFirst().back);
        QCOMPARE(back.constFirst().watch, u"no_signal"_s);
    }

    // The third re-check of the outside review of 0.2.1, t5.1: a handler of `alerted` that destroys the watch, told of
    // an alert whose picture was kept, is the last thing that happens to it: what is told after the alert (the count of
    // what is being told, the other alerts of the batch) does not touch what is gone. (Planted: the count taken down
    // without looking again, red as a crash; the batch said on, red as a second alert from a watch that is gone.)
    // The fifth, u5.5: the alert is told from the callback that was queued behind the file thread, and not by any path
    // at all: nothing is told while that thread is held, and the picture is in the folder as it is told, and the event
    // names it. (Planted: the picture not kept, red at the stamp; the alert told as it is found, red as one told while
    // the thread is held.) And v5.1: the other KVM's alert, whose callback never comes, is in the file all the same:
    // everything a round found is filed as it is found. (Planted: filed as each is told: red at the file.)
    void aHandlerThatDestroysTheWatchAsItIsToldOfAnAlertIsTheLastThingThatHappensToIt()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        auto watch = std::make_unique<ScreenWatch>(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        const QPointer<ScreenWatch> guard(watch.get());
        watch->keepIn(folder.path());
        watch->watch(
            [] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 0, 2}, {u"k2"_s, u"online"_s, 0, 2}}; });
        static_cast<void>(round(*watch)); // (who is watched is learnt at a round)
        const QByteArray still = screen(40);
        int told = 0;
        bool kept = false;
        QString first;
        QObject::connect(
            watch.get(), &ScreenWatch::alerted, watch.get(),
            [&told, &watch, &kept, &first, &folder](const ScreenWatch::Event& event) {
                ++told;
                if (told == 1) {
                    first = event.machine;
                    kept = !event.stamp.isEmpty() &&
                           QFile::exists(QDir(folder.path()).filePath(event.machine + u'-' + event.stamp + u".jpg"_s));
                    watch.reset();
                }
            });
        for (int second = 0; second < 2; ++second) {
            watch->saw(u"k1"_s, still, true);
            watch->saw(u"k2"_s, still, true);
            static_cast<void>(round(*watch));
            clocks.ms += 1000;
        }
        watch->saw(u"k1"_s, still, true);
        watch->saw(u"k2"_s, still, true);
        QVERIFY(filesDone(*watch));
        files.hold();
        watch->roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch->isComparing() && watch->isTelling(), 60'000);
        QCOMPARE(told, 0); // (the thread that keeps the pictures is held: nothing is told before they are kept)
        files.letGo();
        QTRY_VERIFY_WITH_TIMEOUT(guard.isNull(), 60'000);
        // (Whatever else the file thread has left to do for the folder was waited for as the watch went.)
        QCOMPARE(told, 1);
        QVERIFY2(kept, "the alert was told without its picture, kept in the folder first");
        // (Both are in the history. The one told stands in the file; the other was found and not told, so the file does
        // not say that it stands, and it is told at the next start: the sixth re-check of the outside review of 0.2.1,
        // w5.2. Which of the two is told first is not known: each KVM's picture is kept in a thread of its own.)
        for (const QString& machine : {u"k1"_s, u"k2"_s}) {
            const QJsonObject filed = keptOf(folder.path(), machine);
            QVERIFY2(filed.value(u"said"_s).toArray().size() == 1,
                     qPrintable(machine + u": its alert is not in the file the watch left"_s));
            QCOMPARE(filed.value(u"told"_s).toArray(), machine == first ? QJsonArray{u"unchanged"_s} : QJsonArray{});
        }
    }

    // ...and one told of the first of two alerts of one KVM that were found together is the last thing that happens to
    // it as well: the second is not told by a watch that is gone, and both are in the file. (The fifth re-check of the
    // outside review of 0.2.1, u5.5: the case above no longer had two alerts said by one call. Planted: the alerts said
    // on after the watch is gone, red as a second alert.)
    void aHandlerThatDestroysTheWatchAsItIsToldOfTheFirstOfTwoAlertsOfOneKvmIsToldOfNoSecond()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        auto watch = std::make_unique<ScreenWatch>(timesOf(clocks));
        const QPointer<ScreenWatch> guard(watch.get());
        watch->keepIn(folder.path());
        // No signal for three seconds, and its pictures the same for three: both are found by one round.
        watch->watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"no_signal"_s, 3, 3}}; });
        static_cast<void>(round(*watch));
        int told = 0;
        QObject::connect(watch.get(), &ScreenWatch::alerted, watch.get(), [&told, &watch](const ScreenWatch::Event&) {
            if (++told == 1) {
                watch.reset();
            }
        });
        const QByteArray still = screen(40);
        for (int second = 0; second < 3; ++second) {
            watch->saw(u"k1"_s, still, true);
            static_cast<void>(round(*watch));
            clocks.ms += 1000;
        }
        watch->saw(u"k1"_s, still, true);
        watch->roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(guard.isNull(), 60'000);
        QCOMPARE(told, 1);
        QCOMPARE(keptOf(folder.path(), u"k1"_s).value(u"said"_s).toArray().size(), 2);
    }

    // ...and an alert of a screen that came back, which has no picture to keep, is told behind the alert of the same
    // screen whose picture is still being kept, as they were found in: the one that came later was told first, and the
    // history had the alert of the screen with no signal as its newest. (The third re-check of the outside review of
    // 0.2.1, t5.3. Planted: an alert with no picture told at once: it is told first.)
    void anAlertWithNoPictureIsToldBehindTheEarlierOneWhosePictureIsStillBeingKept()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 3, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        for (int second = 0; second < 3; ++second) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        QSignalSpy said(&watch, &ScreenWatch::alerted);
        // The round that finds it: its picture is being kept, and held so.
        files.hold();
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing() && watch.isTelling(), 60'000);
        QCOMPARE(said.size(), 0);
        // The next round finds the screen back, which has no picture to keep.
        state = u"online"_s;
        clocks.ms += 1000;
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing(), 60'000);
        QCOMPARE(said.size(), 0);
        files.letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isTelling(), 60'000);
        QCOMPARE(said.size(), 2);
        const auto first = said.at(0).at(0).value<ScreenWatch::Event>();
        const auto second = said.at(1).at(0).value<ScreenWatch::Event>();
        QVERIFY(!first.back);
        QVERIFY(second.back);
        const QList<ScreenWatch::Event> history = watch.told(u"k1"_s);
        QCOMPARE(history.size(), 2);
        QVERIFY(history.at(0).back);
        QVERIFY(!history.at(1).back);
    }

    // ...also where the folder is given up while the picture is being kept: the alert of the screen that came back is
    // told behind it all the same, and the history has it as the newest. (The fifth re-check of the outside review of
    // 0.2.1, t5.3. Planted: the alert told at once where there is no folder: red as one told while the picture is
    // held.)
    void anAlertWithNoPictureIsToldBehindTheEarlierOneAlsoWhereTheFolderIsGivenUpMeanwhile()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 3, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        for (int second = 0; second < 3; ++second) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        QSignalSpy said(&watch, &ScreenWatch::alerted);
        QVERIFY(filesDone(watch));
        files.hold();
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing() && watch.isTelling(), 60'000);
        // Nothing is kept from now on, and the screen is back, with no picture to keep.
        watch.keepIn(QString());
        state = u"online"_s;
        clocks.ms += 1000;
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing(), 60'000);
        QCOMPARE(said.size(), 0);
        files.letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isTelling(), 60'000);
        QCOMPARE(said.size(), 2);
        QVERIFY(!said.at(0).at(0).value<ScreenWatch::Event>().back);
        QVERIFY(said.at(1).at(0).value<ScreenWatch::Event>().back);
        const QList<ScreenWatch::Event> history = watch.told(u"k1"_s);
        QCOMPARE(history.size(), 2);
        QVERIFY(history.at(0).back);
        QVERIFY(!history.at(1).back);
    }

    // The fourth re-check of the outside review of 0.2.1, u5.1, and the fifth: a recovery found while the outage's
    // picture is still being kept is in the file as the history has it as soon as it is found, and not only once it is
    // told: a program that ended between the two (as it does where its file thread is waited for) has the outage and
    // its recovery in its history and nothing standing, as the screen is; the file at the end of it says the same.
    // (Planted: the file written as each alert is told: red at the file as the outage is told, which has the outage
    // alone and the watch of it standing; the standing marks written as the screen is, the same red.)
    void aRecoveryFoundWhileTheOutagesPictureIsBeingKeptIsInTheFileAsItIsFound()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        const SavesApart saves;
        times.whileSaving = saves.before();
        times.whenSaved = saves.after();
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 3, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        for (int second = 0; second < 3; ++second) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        // The round that finds the outage: what it found is written, and its picture is being kept, held so; the next
        // finds the screen back. (The file is read between its writes here: SavesApart.)
        QVERIFY(filesDone(watch));
        files.hold();
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing() && watch.isTelling(), 60'000);
        state = u"online"_s;
        clocks.ms += 1000;
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing(), 60'000);
        // The picture is still held, and the file already has both: the history is written in a thread of its own, and
        // does not wait behind a picture that is slow to keep (the sixth re-check of the outside review of 0.2.1,
        // u5.1: it queued behind it, and a program that ended there lost the recovery).
        QTRY_VERIFY_WITH_TIMEOUT(keptIn(saves.read(folder.path()), u"k1"_s).value(u"said"_s).toArray().size() == 2,
                                 20'000);
        // What the file says once the outage is told and the recovery is not: both are on their way from the file
        // thread, and the handler of the outage, called as the first is told, reads the file as it is written by then
        // (the program ended before the second): as soon as it holds what was found, which it does without the
        // recovery being told, for the thread writes it behind the picture.
        QJsonObject between;
        bool read = false;
        QObject::connect(&watch, &ScreenWatch::alerted, &watch, [&](const ScreenWatch::Event& event) {
            if (event.back || read) {
                return;
            }
            read = true;
            QElapsedTimer waited;
            waited.start();
            do {
                between = keptIn(saves.read(folder.path()), u"k1"_s);
                if (between.value(u"said"_s).toArray().size() >= 2) {
                    return;
                }
                QThread::msleep(5);
            } while (waited.elapsed() < 20'000);
        });
        files.letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isTelling(), 60'000);
        QVERIFY2(read, "the outage was never told");
        QCOMPARE(between.value(u"said"_s).toArray().size(), 2);
        QCOMPARE(between.value(u"told"_s).toArray(), QJsonArray{});
        // Both told, nothing stands, in the watch and in the file (the fifth, v5.6: as the file has it at the end, and
        // not only as the watch has it).
        QCOMPARE(watch.told(u"k1"_s).size(), 2);
        QVERIFY(watch.standing(u"k1"_s).isEmpty());
        QVERIFY(filesDone(watch));
        const QJsonObject filed = keptOf(folder.path(), u"k1"_s);
        const QJsonArray said = filed.value(u"said"_s).toArray();
        QCOMPARE(said.size(), 2);
        QVERIFY(said.at(0).toObject().value(u"back"_s).toBool());
        QVERIFY(!said.at(1).toObject().value(u"back"_s).toBool());
        QCOMPARE(filed.value(u"told"_s).toArray(), QJsonArray{});
    }

    // The sixth re-check of the outside review of 0.2.1, w5.1: a file that would be more than can be read back (the
    // reader refuses over a million bytes, and takes such a file for none) is written with a shorter history, the last
    // of each KVM as many as fit; what stands is written whole. Here a file just under the limit, of some 360 KVMs with
    // a full history each, and 80 alerts of KVMs that are not in it.
    void aFileThatWouldBeMoreThanCanBeReadBackIsWrittenWithAShorterHistory()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        QJsonArray full;
        for (int each = 0; each < ScreenWatch::mostTold; ++each) {
            full.append(entry(u"unchanged"_s, each % 2 == 1));
        }
        const QJsonObject one{{u"told"_s, QJsonArray{}}, {u"said"_s, full}};
        const auto sizeOf = [](const QJsonObject& machines) {
            return QJsonDocument(QJsonObject{{u"version"_s, 1}, {u"machines"_s, machines}})
                .toJson(QJsonDocument::Compact)
                .size();
        };
        const qsizetype perKvm = sizeOf({{u"seed000"_s, one}}) - sizeOf({});
        QJsonObject machines;
        // (Their number worked out, and not found by making the file again for each: that took most of the case's
        // time under the address sanitizer.)
        const int howMany = static_cast<int>((992'000 - sizeOf({})) / perKvm);
        for (int each = 0; each < howMany; ++each) {
            machines.insert(u"seed%1"_s.arg(each, 3, 10, QLatin1Char('0')), one);
        }
        QVERIFY(sizeOf(machines) < 1'000'000);
        QVERIFY(seed(folder.path(), machines));
        const QString file = QDir(folder.path()).filePath(u"screens.json"_s);
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] {
            QList<ScreenWatch::Watched> all;
            for (int each = 0; each < 80; ++each) {
                all.append({u"zz%1"_s.arg(each, 2, 10, QLatin1Char('0')), state, 1, 0});
            }
            return all;
        });
        static_cast<void>(round(watch));
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        QCOMPARE(round(watch, 80).size(), 80);
        QVERIFY(filesDone(watch));
        const qint64 written = QFileInfo(file).size();
        QVERIFY2(written <= 1'000'000, qPrintable(u"the file is %1 bytes"_s.arg(written)));
        // What was written is what a start reads back: what stands, and a history.
        ScreenWatch next(timesOf(clocks));
        next.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!next.isReading(), 20'000);
        QCOMPARE(next.standing(u"zz00"_s), QStringList{u"no_signal"_s});
        QCOMPARE(next.standing(u"zz79"_s), QStringList{u"no_signal"_s});
        QVERIFY(!next.told(u"zz00"_s).isEmpty());
        QVERIFY(!next.told(u"seed000"_s).isEmpty());
    }

    // The sixth, w5.2: what was found and is not told yet is not what the file says stands: an outage found while its
    // picture is being kept, and a program that ended there, is told at the next start, where the file said nothing of
    // it standing; and once it is told the file says so.
    void anAlertFoundAndNotToldYetIsNotStandingInTheFileUntilItIs()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        const SavesApart saves;
        times.whileSaving = saves.before();
        times.whenSaved = saves.after();
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 3, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        for (int second = 0; second < 3; ++second) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        QVERIFY(filesDone(watch));
        files.hold();
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing() && watch.isTelling(), 20'000);
        // (Read between its writes: SavesApart.)
        QTRY_VERIFY_WITH_TIMEOUT(keptIn(saves.read(folder.path()), u"k1"_s).value(u"said"_s).toArray().size() == 1,
                                 20'000);
        QCOMPARE(keptIn(saves.read(folder.path()), u"k1"_s).value(u"told"_s).toArray(), QJsonArray{});
        QCOMPARE(watch.standing(u"k1"_s), QStringList{u"no_signal"_s}); // (it does stand, as the watch has it)
        files.letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isTelling(), 20'000);
        QVERIFY(filesDone(watch));
        QCOMPARE(keptOf(folder.path(), u"k1"_s).value(u"told"_s).toArray(), QJsonArray{u"no_signal"_s});
    }

    // The sixth, w5.3: a history that names a picture that is not in the folder (its save failed, and the program ended
    // before the alert was told) does not name it after a restart; the one that is there, it does. (Where the folder
    // holds no picture at all it names none either, the seventh, w5.3: below.)
    void aPictureThatWasNotKeptIsNotNamedByTheHistoryAfterARestart()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        const QJsonArray lost{entry(u"no_signal"_s, false, u"100"_s)};
        const QJsonArray replaced{entry(u"no_signal"_s, false, u"200"_s), entry(u"no_signal"_s, false, u"150"_s)};
        QVERIFY(seed(folder.path(),
                     {{u"k1"_s, kvmOf(QJsonArray{u"no_signal"_s}, lost)}, {u"k2"_s, kvmOf(QJsonArray{}, replaced)}}));
        // k2's last picture is there; the one before it was replaced by it, as it is meant to be.
        QFile picture(QDir(folder.path()).filePath(u"k2-200.jpg"_s));
        QVERIFY(picture.open(QIODevice::WriteOnly) && picture.write(screen(40)) > 0);
        picture.close();
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        // (The pictures are looked at after what stands is read back: the seventh, x5.6.)
        QTRY_VERIFY2_WITH_TIMEOUT(watch.told(u"k1"_s).constFirst().stamp.isEmpty(),
                                  "a picture that is not there is named", 20'000);
        QVERIFY(watch.told(u"k1"_s).constFirst().pictureAt.isNull());
        QCOMPARE(watch.told(u"k2"_s).at(0).stamp, u"200"_s);
        QCOMPARE(watch.told(u"k2"_s).at(1).stamp, u"150"_s);
    }

    // The sixth, w5.4: the stamps come back above every one of the history a run starts from, whatever the clock says:
    // a clock that was set back would otherwise give an alert the stamp of an older one, with its picture's name.
    void aStampIsAboveEveryOneOfTheHistoryItComesBackTo()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        // The alert below is found at 4 s of the test's clock: its wall time, in milliseconds, is the stamp a run that
        // knew nothing of the history would give it.
        const qint64 itsClock = clocks.wall.addMSecs(4000).toMSecsSinceEpoch();
        const QString older = QString::number(itsClock);
        QVERIFY(seed(folder.path(), {{u"k1"_s, kvmOf(QJsonArray{}, QJsonArray{entry(u"unchanged"_s, false, older)})}}));
        QFile picture(QDir(folder.path()).filePath(u"k1-"_s + older + u".jpg"_s));
        QVERIFY(picture.open(QIODevice::WriteOnly) && picture.write(screen(40)) > 0);
        picture.close();
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 3, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        for (int second = 0; second < 3; ++second) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        const QList<ScreenWatch::Event> told = round(watch, 1);
        QCOMPARE(told.size(), 1);
        QVERIFY2(told.constFirst().stamp.toLongLong() > older.toLongLong(),
                 qPrintable(u"the stamp %1 is not above %2"_s.arg(told.constFirst().stamp, older)));
        QCOMPARE(watch.told(u"k1"_s).size(), 2);
    }

    // The sixth, w5.5: while the history's thread is held by a write that does not come back, what waits for it is one
    // thing and the newest, and not one for each alert that is found meanwhile.
    void whileTheFileIsBeingWrittenNoMoreThanTheNewestContentWaits()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles saving;
        std::atomic<int> saves = 0;
        times.whileSaving = [&saves, hook = saving.hook()] {
            ++saves;
            hook();
        };
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&saving] { saving.letGo(); });
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        static_cast<void>(round(watch));
        saving.hold();
        for (int turn = 0; turn < 3; ++turn) {
            state = u"no_signal"_s;
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
            QCOMPARE(round(watch, 1).size(), 1);
            state = u"online"_s;
            QCOMPARE(round(watch, 1).size(), 1);
            clocks.ms += 1000;
        }
        QCOMPARE(watch.told(u"k1"_s).size(), 6);
        QVERIFY(watch.historiesMade() >= 6);
        QTRY_VERIFY_WITH_TIMEOUT(saves.load() >= 1, 20'000);
        // (The write in hand is the held one, with the content it took; what was found since waits behind it as one
        // thing, the newest: the seventh re-check of the outside review of 0.2.1, x5.9.)
        QCOMPARE(saves.load(), 1);
        saving.letGo();
        QVERIFY(filesDone(watch));
        QCOMPARE(saves.load(), 2);
        QCOMPARE(keptOf(folder.path(), u"k1"_s).value(u"said"_s).toArray().size(), 6);
    }

    // The seventh re-check of the outside review of 0.2.1, w5.1: a file over what is written (one of a build that had
    // no bound) is read all the same, and written shorter at the next write; one over what is read at all is put
    // aside as it is, and not taken for none for the next write to replace.
    void aFileOverWhatIsWrittenIsReadAllTheSameAndOneOverWhatIsReadIsPutAside()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        QJsonArray full;
        for (int each = 0; each < ScreenWatch::mostTold; ++each) {
            full.append(entry(u"unchanged"_s, each % 2 == 1));
        }
        const QJsonObject one{{u"told"_s, QJsonArray{}}, {u"said"_s, full}};
        QJsonObject machines;
        for (int each = 0; each < 30; ++each) {
            machines.insert(u"seed%1"_s.arg(each, 3, 10, QLatin1Char('0')), one);
        }
        QVERIFY(seed(folder.path(), machines));
        const QString file = QDir(folder.path()).filePath(u"screens.json"_s);
        // (The bounds smaller, as a file as big as the real ones is minutes in Debug: Times::mostWriteBytes and
        // mostReadBytes; that they are a million bytes and 64 MiB is the next case's.)
        ScreenWatch::Times times = timesOf(clocks);
        times.mostWriteBytes = 60'000;
        times.mostReadBytes = 500'000;
        QVERIFY(QFileInfo(file).size() > times.mostWriteBytes);
        QVERIFY(QFileInfo(file).size() <= times.mostReadBytes);
        ScreenWatch watch(times);
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        QCOMPARE(watch.told(u"seed000"_s).size(), ScreenWatch::mostTold);
        QCOMPARE(watch.told(u"seed029"_s).size(), ScreenWatch::mostTold);
        watch.forget(u"nobody"_s); // (a write)
        QVERIFY(filesDone(watch));
        QVERIFY(QFileInfo(file).size() <= times.mostWriteBytes);
        QVERIFY(!keptOf(folder.path(), u"seed000"_s).isEmpty());
        // Over what is read at all: put aside whole.
        const QTemporaryDir huge;
        QFile big(QDir(huge.path()).filePath(u"screens.json"_s));
        const qint64 hugeSize = times.mostReadBytes + 1;
        QVERIFY(big.open(QIODevice::WriteOnly) && big.resize(hugeSize));
        big.close();
        ScreenWatch other(times);
        QTest::ignoreMessage(QtWarningMsg,
                             "qKVM: the file of what the screen watches kept is too big to read: put aside");
        other.keepIn(huge.path());
        QTRY_VERIFY_WITH_TIMEOUT(!other.isReading(), 20'000);
        QVERIFY(!QFileInfo::exists(QDir(huge.path()).filePath(u"screens.json"_s)));
        QCOMPARE(QFileInfo(QDir(huge.path()).filePath(u"screens.json.too-big"_s)).size(), hugeSize);
    }

    // The eighth re-check of the outside review of 0.2.1, y5.2: a second history too big to read is put aside beside
    // the first one put aside, under a name of its own: the first, the only copy of what it held, stays as it is.
    void aSecondHistoryTooBigToReadIsPutAsideBesideTheFirst()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        times.mostReadBytes = 1000;
        const QDir dir(folder.path());
        const QByteArray first = "the history put aside before";
        {
            QFile aside(dir.filePath(u"screens.json.too-big"_s));
            QVERIFY(aside.open(QIODevice::WriteOnly) && aside.write(first) == first.size());
            QFile big(dir.filePath(u"screens.json"_s));
            QVERIFY(big.open(QIODevice::WriteOnly) && big.resize(times.mostReadBytes + 1));
        }
        ScreenWatch watch(times);
        QTest::ignoreMessage(QtWarningMsg,
                             "qKVM: the file of what the screen watches kept is too big to read: put aside");
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        QFile aside(dir.filePath(u"screens.json.too-big"_s));
        QVERIFY(aside.open(QIODevice::ReadOnly));
        QCOMPARE(aside.readAll(), first);
        QCOMPARE(QFileInfo(dir.filePath(u"screens.json.too-big-2"_s)).size(), times.mostReadBytes + 1);
        QVERIFY(!QFileInfo::exists(dir.filePath(u"screens.json"_s)));
    }

    // The eighth, w5.1's rest, and the review of its fixes, w5.1 and N1: a history that is there and cannot be read
    // (another program holds it), is too big to read, or is not what this reads (not such a file), and cannot be put
    // aside, is not taken for none: nothing of this run's is written over it, also once it is let go of, and no picture
    // is taken away for a newer one on its account (it may name them); the watches go on all the same.
    void aHistoryThatCannotBeReadNorPutAsideIsNotWrittenOver_data()
    {
        QTest::addColumn<QByteArray>("content"); // (none: a history of k9 that could be read)
        QTest::addColumn<bool>("shared");        // for reading, and not for being moved; or not at all
        QTest::addColumn<QByteArray>("warning");
        const QByteArray file = "qKVM: the file of what the screen watches kept ";
        const QByteArray tooBig = file + "is too big to read, and could not be put aside: it is left as it is";
        const QByteArray held = file + "could not be read: it is left as it is";
        const QByteArray notSuch = file + "could not be read, nor put aside: it is left as it is";
        QTest::newRow("too big, and held against being put aside") << QByteArray(1001, ' ') << true << tooBig;
        QTest::newRow("held against being read") << QByteArray() << false << held;
        QTest::newRow("not such a file, held against being put aside") << "not a history"_ba << true << notSuch;
    }
    void aHistoryThatCannotBeReadNorPutAsideIsNotWrittenOver()
    {
        QFETCH(const QByteArray, content);
        QFETCH(const bool, shared);
        QFETCH(const QByteArray, warning);
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        times.mostReadBytes = 1000;
        const QString path = QDir(folder.path()).filePath(u"screens.json"_s);
        if (content.isEmpty()) {
            QVERIFY(seed(folder.path(), {{u"k9"_s, kvmOf(QJsonArray{}, QJsonArray{entry(u"no_signal"_s, false)})}}));
        } else {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(content) == content.size());
        }
        const QByteArray was = stateOf(folder.path());
        QVERIFY(!was.isEmpty());
        // A picture of an alert of k1 before, which the history may name.
        const QString older = QDir(folder.path()).filePath(u"k1-100.jpg"_s);
        {
            QFile picture(older);
            QVERIFY(picture.open(QIODevice::WriteOnly) && picture.write(screen(40)) > 0);
        }
        // Held as another program may hold it: read, and shared for reading only (it is read, or looked at, and cannot
        // be moved), or not shared at all (it cannot be read).
        const QString native = QDir::toNativeSeparators(path);
        HANDLE held = CreateFileW(reinterpret_cast<const wchar_t*>(native.utf16()), GENERIC_READ,
                                  shared ? FILE_SHARE_READ : 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(held != INVALID_HANDLE_VALUE);
        const auto release = qScopeGuard([&held] {
            if (held != INVALID_HANDLE_VALUE) {
                CloseHandle(held);
            }
        });
        ScreenWatch watch(times);
        QTest::ignoreMessage(QtWarningMsg, warning.constData());
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        // An alert found while it is held is told all the same, with its picture, and written nowhere; and the picture
        // before it stays.
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        const QList<ScreenWatch::Event> told = round(watch, 1);
        QCOMPARE(told.size(), 1);
        QVERIFY(filesDone(watch));
        QVERIFY(QFileInfo::exists(QDir(folder.path()).filePath(u"k1-"_s + told.constFirst().stamp + u".jpg"_s)));
        QVERIFY2(QFileInfo::exists(older), "a picture the history may name was taken away for a newer one");
        // Let go of, after this run had something of its own to write: it stays as it is this run, and is not put
        // aside either.
        CloseHandle(std::exchange(held, INVALID_HANDLE_VALUE));
        static_cast<void>(round(watch));
        watch.forget(u"k2"_s); // (a write, made at once)
        static_cast<void>(round(watch));
        QVERIFY(filesDone(watch));
        QVERIFY(!QFileInfo::exists(path + u".too-big"_s));
        QVERIFY(!QFileInfo::exists(path + u".not-read"_s));
        QVERIFY2(stateOf(folder.path()) == was, "the history that could not be read was written over");
        QVERIFY(QFileInfo::exists(older));
    }

    // The review of the eighth re-check's fixes, w5.1 and N1: a history that could not be read as it was held, or that
    // is too big to read and could not be put aside then, is looked at again at the rounds while this run has nothing
    // of its own to write; once it is let go of it is read (or put aside), as at a start, and what is written after
    // that is written with it.
    void aHistoryHeldAtTheStartIsReadOnceItIsLetGoOf_data()
    {
        QTest::addColumn<bool>("tooBig");
        QTest::newRow("held against being read") << false;
        QTest::newRow("too big, and held against being put aside") << true;
    }
    void aHistoryHeldAtTheStartIsReadOnceItIsLetGoOf()
    {
        QFETCH(const bool, tooBig);
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        times.mostReadBytes = 1000;
        const QString path = QDir(folder.path()).filePath(u"screens.json"_s);
        if (tooBig) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.resize(times.mostReadBytes + 1));
        } else {
            const QJsonObject k9 = kvmOf(QJsonArray{u"no_signal"_s}, QJsonArray{entry(u"no_signal"_s, false)});
            QVERIFY(seed(folder.path(), {{u"k9"_s, k9}}));
        }
        const QByteArray was = stateOf(folder.path());
        const QString native = QDir::toNativeSeparators(path);
        HANDLE held = CreateFileW(reinterpret_cast<const wchar_t*>(native.utf16()), GENERIC_READ,
                                  tooBig ? FILE_SHARE_READ : 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(held != INVALID_HANDLE_VALUE);
        const auto release = qScopeGuard([&held] {
            if (held != INVALID_HANDLE_VALUE) {
                CloseHandle(held);
            }
        });
        ScreenWatch watch(times);
        QSignalSpy reads(&watch, &ScreenWatch::readBack);
        QTest::ignoreMessage(QtWarningMsg, tooBig ? "qKVM: the file of what the screen watches kept is too big to "
                                                    "read, and could not be put aside: it is left as it is"
                                                  : "qKVM: the file of what the screen watches kept could not be read: "
                                                    "it is left as it is");
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        // Rounds while it is held: looked at again, said no more, and nothing of it is known.
        for (int turn = 0; turn < 3; ++turn) {
            QVERIFY(round(watch).isEmpty());
        }
        QVERIFY(filesDone(watch));
        QCOMPARE(reads.size(), 1);
        QVERIFY(watch.told(u"k9"_s).isEmpty());
        // Let go of: the next round looks, and it is read.
        CloseHandle(std::exchange(held, INVALID_HANDLE_VALUE));
        if (tooBig) {
            QTest::ignoreMessage(QtWarningMsg,
                                 "qKVM: the file of what the screen watches kept is too big to read: put aside");
        }
        QVERIFY(round(watch).isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(reads.size(), 2, 20'000);
        if (tooBig) {
            QVERIFY(!QFileInfo::exists(path));
            QFile aside(path + u".too-big"_s);
            QVERIFY(aside.open(QIODevice::ReadOnly));
            QVERIFY(aside.readAll() == was);
        } else {
            QCOMPARE(watch.told(u"k9"_s).size(), 1);
            QCOMPARE(watch.standing(u"k9"_s), QStringList{u"no_signal"_s});
        }
        // An alert after that is written, with what was read beside it.
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        QCOMPARE(round(watch, 1).size(), 1);
        QVERIFY(filesDone(watch));
        QTRY_COMPARE_WITH_TIMEOUT(keptOf(folder.path(), u"k1"_s).value(u"said"_s).toArray().size(), 1, 20'000);
        QCOMPARE(keptOf(folder.path(), u"k9"_s).value(u"said"_s).toArray().size(), tooBig ? 0 : 1);
    }

    // ...and a look again that is under way as this run comes to write something of its own (a KVM taken off the wall)
    // is not taken in when it comes back, though it could read the file: the file stays as it is for the run, and
    // nothing of it is put beside what the run knows by then.
    void aLookAgainUnderWayAsThisRunWritesIsNotTakenIn()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        const QString path = QDir(folder.path()).filePath(u"screens.json"_s);
        QVERIFY(seed(folder.path(),
                     {{u"k9"_s, kvmOf(QJsonArray{u"no_signal"_s}, QJsonArray{entry(u"no_signal"_s, false)})}}));
        const QByteArray was = stateOf(folder.path());
        const QString native = QDir::toNativeSeparators(path);
        HANDLE held = CreateFileW(reinterpret_cast<const wchar_t*>(native.utf16()), GENERIC_READ, 0, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(held != INVALID_HANDLE_VALUE);
        const auto release = qScopeGuard([&held] {
            if (held != INVALID_HANDLE_VALUE) {
                CloseHandle(held);
            }
        });
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        QSignalSpy reads(&watch, &ScreenWatch::readBack);
        QTest::ignoreMessage(QtWarningMsg,
                             "qKVM: the file of what the screen watches kept could not be read: it is left as it is");
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        QVERIFY(filesDone(watch));
        // A round looks again, and its look is held where it begins; meanwhile the file is let go of, and a KVM is
        // taken off the wall.
        files.hold();
        watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 1, 0}}; });
        QVERIFY(round(watch).isEmpty());
        CloseHandle(std::exchange(held, INVALID_HANDLE_VALUE));
        watch.forget(u"k2"_s);
        files.letGo();
        QVERIFY(filesDone(watch));
        // (What the look made known was given to this thread before it was done: whatever is given after it now comes
        // after that.)
        bool after = false;
        QMetaObject::invokeMethod(QCoreApplication::instance(), [&after] { after = true; }, Qt::QueuedConnection);
        QTRY_VERIFY_WITH_TIMEOUT(after, 20'000);
        QVERIFY2(watch.told(u"k9"_s).isEmpty(), "what was looked at as this run wrote was taken in");
        QCOMPARE(reads.size(), 1);
        watch.forget(u"k3"_s);
        QVERIFY(filesDone(watch));
        QVERIFY2(stateOf(folder.path()) == was, "the history that could not be read was written over");
    }

    // The outside review of 0.3.0, part B, z5.5: ...and where that look puts the file aside (too big to read, and let
    // go of while it was under way), nothing stands there any more to be written over: this run's history is written
    // from then on. (Red before: the look was dropped, the file was taken to stand there still, and nothing was written
    // for the rest of the run.)
    void aLookAgainThatPutsTheHistoryAsideLetsTheRunWrite()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        times.mostReadBytes = 1000;
        HeldFiles files;
        times.whileFiling = files.hook();
        const QString path = QDir(folder.path()).filePath(u"screens.json"_s);
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.resize(times.mostReadBytes + 1));
        }
        const QByteArray was = stateOf(folder.path());
        const QString native = QDir::toNativeSeparators(path);
        HANDLE held = CreateFileW(reinterpret_cast<const wchar_t*>(native.utf16()), GENERIC_READ, FILE_SHARE_READ,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(held != INVALID_HANDLE_VALUE);
        const auto release = qScopeGuard([&held] {
            if (held != INVALID_HANDLE_VALUE) {
                CloseHandle(held);
            }
        });
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        QTest::ignoreMessage(QtWarningMsg, "qKVM: the file of what the screen watches kept is too big to read, and "
                                           "could not be put aside: it is left as it is");
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        QVERIFY(filesDone(watch));
        // A round looks again, and its look is held where it begins; meanwhile the file is let go of, and a KVM is
        // taken off the wall.
        files.hold();
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        QVERIFY(round(watch).isEmpty());
        CloseHandle(std::exchange(held, INVALID_HANDLE_VALUE));
        watch.forget(u"k2"_s);
        QTest::ignoreMessage(QtWarningMsg,
                             "qKVM: the file of what the screen watches kept is too big to read: put aside");
        files.letGo();
        QVERIFY(filesDone(watch));
        bool after = false;
        QMetaObject::invokeMethod(QCoreApplication::instance(), [&after] { after = true; }, Qt::QueuedConnection);
        QTRY_VERIFY_WITH_TIMEOUT(after, 20'000);
        {
            QFile aside(path + u".too-big"_s);
            QVERIFY(aside.open(QIODevice::ReadOnly));
            QVERIFY(aside.readAll() == was);
        }
        // An alert after that is written.
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        QCOMPARE(round(watch, 1).size(), 1);
        QVERIFY(filesDone(watch));
        QTRY_COMPARE_WITH_TIMEOUT(keptOf(folder.path(), u"k1"_s).value(u"said"_s).toArray().size(), 1, 20'000);
    }

    void aHistoryHeldAtItsWriteIsWrittenOnceLetGo_data()
    {
        QTest::addColumn<bool>("atTheEnd");
        QTest::newRow("at the next round") << false;
        QTest::newRow("as the watch ends") << true;
    }

    // The outside review of 0.3.0, part B, z5.1: a history whose write failed as another program held the file (open,
    // and not shared for being moved over) is written again once it is let go of: at the next round, or as the watch
    // ends. (Red before: what that write held was in no file until something else was written, and at the end nothing
    // was.)
    void aHistoryHeldAtItsWriteIsWrittenOnceLetGo()
    {
        QFETCH(const bool, atTheEnd);
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        const QString path = QDir(folder.path()).filePath(u"screens.json"_s);
        QVERIFY(seed(folder.path(), {}));
        const QByteArray was = stateOf(folder.path());
        auto watch = std::make_unique<ScreenWatch>(times);
        watch->keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch->isReading(), 20'000);
        // Held from here on as another program may hold it: read and written, and not moved.
        const QString native = QDir::toNativeSeparators(path);
        HANDLE held =
            CreateFileW(reinterpret_cast<const wchar_t*>(native.utf16()), GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(held != INVALID_HANDLE_VALUE);
        const auto release = qScopeGuard([&held] {
            if (held != INVALID_HANDLE_VALUE) {
                CloseHandle(held);
            }
        });
        QString state = u"online"_s;
        watch->watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        static_cast<void>(round(*watch));
        watch->saw(u"k1"_s, screen(90), true);
        QVERIFY(round(*watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(*watch).isEmpty());
        clocks.ms += 1000;
        QCOMPARE(round(*watch, 1).size(), 1);
        // (Its writes, the one after its notice too, are over.)
        QVERIFY(filesDone(*watch));
        QTest::qWait(3 * times.writeWithinMs);
        QVERIFY(filesDone(*watch));
        QVERIFY2(stateOf(folder.path()) == was, "the history that was held was written over");
        CloseHandle(std::exchange(held, INVALID_HANDLE_VALUE));
        if (atTheEnd) {
            watch.reset();
        } else {
            QTest::ignoreMessage(QtWarningMsg,
                                 "qKVM: the file of what the screen watches kept could not be written: it "
                                 "is written again at the next round");
            QVERIFY(round(*watch).isEmpty());
            QVERIFY(filesDone(*watch));
        }
        QTRY_COMPARE_WITH_TIMEOUT(keptOf(folder.path(), u"k1"_s).value(u"said"_s).toArray().size(), 1, 20'000);
    }

    // The outside review of 0.3.0, part B, z5.6: a picture of an alert is never put in the place of a file of the same
    // name that stands in the folder already (one of an older alert, which a history this run could not read may name,
    // where the clock was set back to its millisecond): that alert is told without a picture, and the file stays as it
    // was. (Red before: it was replaced, and the older entry showed the newer screen.)
    void aPictureOfAnAlertNeverReplacesOneOfTheSameName()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        // A picture of an older alert stands under the name the next one is to be kept under.
        const QString name =
            u"k1-"_s + QString::number(clocks.wall.addMSecs(clocks.ms).toMSecsSinceEpoch()) + u".jpg"_s;
        const QByteArray older = screen(40);
        {
            QFile picture(QDir(folder.path()).filePath(name));
            QVERIFY(picture.open(QIODevice::WriteOnly) && picture.write(older) == older.size());
        }
        const QList<ScreenWatch::Event> told = round(watch, 1);
        QCOMPARE(told.size(), 1);
        QVERIFY(filesDone(watch));
        QCOMPARE(told.constFirst().stamp, QString());
        QFile picture(QDir(folder.path()).filePath(name));
        QVERIFY(picture.open(QIODevice::ReadOnly));
        QVERIFY2(picture.readAll() == older, "the picture of the older alert was replaced");
    }

    // The outside review of 0.3.0, part B, z5.7: alerts held behind one whose handler runs an event loop of its own are
    // said one after another once it returns, in the order found, each from as deep in the stack as the first of them
    // (and not one call deeper for each: five hundred of them went half a megabyte down).
    void alertsHeldBehindAHandlerAreSaidAtOneDepth()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        static_cast<void>(round(watch));
        constexpr int cycles = 250; // (two alerts each: a recovery, and an outage)
        QList<ScreenWatch::Event> said;
        QList<quintptr> depths;
        bool first = true;
        bool behindIt = false;
        QObject::connect(&watch, &ScreenWatch::alerted, &watch, [&](const ScreenWatch::Event& event) {
            said.append(event);
            const int here = 0;
            depths.append(reinterpret_cast<quintptr>(&here));
            if (!std::exchange(first, false)) {
                return;
            }
            // The first outage's handler stays in loops of its own while the KVM's next alerts are found behind it.
            const auto roundHere = [&watch] {
                watch.roundNow();
                return QTest::qWaitFor([&watch] { return !watch.isComparing() && !watch.isFiling(); }, 60'000);
            };
            for (int cycle = 0; cycle < cycles; ++cycle) {
                state = u"online"_s;
                if (!roundHere()) {
                    return;
                }
                state = u"no_signal"_s;
                if (!roundHere()) {
                    return;
                }
                clocks.ms += 1000;
                if (!roundHere()) {
                    return;
                }
            }
            QCoreApplication::processEvents();
            behindIt = said.size() == 1;
        });
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        static_cast<void>(round(watch, 1));
        QVERIFY(filesDone(watch));
        QVERIFY2(behindIt, "the alerts found behind the first were not held while its handler ran");
        QCOMPARE(said.size(), 1 + 2 * cycles);
        for (qsizetype at = 0; at < said.size(); ++at) {
            QCOMPARE(said.at(at).back, at % 2 == 1);
        }
        const auto [least, most] = std::ranges::minmax(depths.mid(1));
        QVERIFY2(most - least < quintptr{64} * 1024,
                 qPrintable(u"they were said %1 bytes apart in the stack"_s.arg(most - least)));
    }

    // The review of the eighth re-check's fixes, w5.1: a history that is opened and is not what this reads (not such a
    // file, one of another version, one that is not read whole) is not taken for none either: it is put aside as it is,
    // as one that is too big is, and the watches begin a history of their own beside it.
    void aHistoryThatIsNotWhatThisReadsIsPutAside_data()
    {
        QTest::addColumn<QByteArray>("content");
        QTest::addColumn<bool>("locked"); // a part of it, against being read
        const QByteArray ofK9 =
            QJsonDocument(QJsonObject{{u"k9"_s, kvmOf(QJsonArray{}, QJsonArray{entry(u"no_signal"_s, false)})}})
                .toJson(QJsonDocument::Compact);
        QTest::newRow("not such a file") << "not a history"_ba << false;
        QTest::newRow("of another version") << R"({"version": 2, "machines": )"_ba + ofK9 + "}" << false;
        QTest::newRow("not read whole") << R"({"version": 1, "machines": )"_ba + ofK9 + "}" << true;
        // (030c-4-F1: and one whose parts are not as this program writes them, which was read short, and the next write
        // replaced it. Each beside a KVM of the writer's own shape, k9, which is not taken either.)
        const auto withK9 = [&ofK9](const QByteArray& more) {
            return R"({"version": 1, "machines": {)"_ba + more + "," + ofK9.mid(1) + "}";
        };
        QTest::newRow("its machines no object") << R"({"version": 1, "machines": [)"_ba + ofK9 + "]}" << false;
        QTest::newRow("its machines not said") << R"({"version": 1})"_ba << false;
        QTest::newRow("a KVM that is no object") << withK9(R"("k1": "no_signal")") << false;
        QTest::newRow("a KVM under no id") << withK9(R"("k 1": {"told": [], "said": []})") << false;
        QTest::newRow("its told no list") << withK9(R"("k1": {"told": "no_signal", "said": []})") << false;
        QTest::newRow("its said not said") << withK9(R"("k1": {"told": []})") << false;
        QTest::newRow("a watch it does not know") << withK9(R"("k1": {"told": ["flicker"], "said": []})") << false;
        QTest::newRow("an entry that is no entry")
            << withK9(R"("k1": {"told": [], "said": [{"watch": "no_signal", "back": false}]})") << false;
        QTest::newRow("its unsaid no object") << withK9(R"("k1": {"told": [], "said": [], "unsaid": 1})") << false;
        QTest::newRow("its unsaid no count")
            << withK9(R"("k1": {"told": [], "said": [], "unsaid": {"no_signal": "1"}})") << false;
        // (F6 of the outside code review of 0.4.0, F4 of its security pass: a count this never writes, which was taken
        // for none; and more entries, or KVMs, than this writes, past which nothing was looked at and the next write
        // replaced the rest, F2 and F4.)
        const auto unsaidOf = [&withK9](const QByteArray& count) {
            return withK9(R"("k1": {"told": [], "said": [], "unsaid": {"no_signal": )"_ba + count + "}}");
        };
        QTest::newRow("its unsaid count a fraction") << unsaidOf("1.5") << false;
        QTest::newRow("its unsaid count none") << unsaidOf("0") << false;
        QTest::newRow("its unsaid count below none") << unsaidOf("-1") << false;
        QTest::newRow("its unsaid count past an int") << unsaidOf("3000000000") << false;
        QJsonArray asMany;
        for (int number = 0; number < ScreenWatch::mostTold; ++number) {
            asMany.append(entry(u"no_signal"_s, number % 2 == 1));
        }
        const auto saidOf = [&withK9](const QJsonArray& said) {
            return withK9(R"("k1": )"_ba + QJsonDocument(kvmOf(QJsonArray{}, said)).toJson(QJsonDocument::Compact));
        };
        QJsonArray oneMore = asMany;
        oneMore.append(entry(u"no_signal"_s, false));
        QTest::newRow("more entries than are kept") << saidOf(oneMore) << false;
        QJsonArray aBadOneAfter = asMany;
        aBadOneAfter.append(QJsonObject{{u"watch"_s, u"no_signal"_s}});
        aBadOneAfter.append(entry(u"no_signal"_s, false));
        QTest::newRow("a bad entry past those kept") << saidOf(aBadOneAfter) << false;
        QJsonObject many;
        for (int number = 0; number <= ScreenWatch::mostMachinesKept; ++number) {
            many.insert(u"k%1"_s.arg(number), kvmOf(QJsonArray{}, QJsonArray{}));
        }
        QTest::newRow("more KVMs than are kept")
            << QJsonDocument(QJsonObject{{u"version"_s, 1}, {u"machines"_s, many}}).toJson(QJsonDocument::Compact)
            << false;
        // (F4 of the second outside code review of 0.4.0: a name that stands twice in one object, which Qt's reader
        // takes once, the other dropped without a word, and the next write lost it; and a watch told twice. As the
        // bytes of a file, which nothing of the test reads first.)
        QTest::newRow("a KVM named twice")
            << withK9(R"("k1": {"told": ["no_signal"], "said": []}, "k1": {"told": [], "said": []})") << false;
        QTest::newRow("a KVM named twice, once in escapes")
            << withK9(R"("k1": {"told": [], "said": []}, "k)"_ba + "\\u0031" + R"(": {"told": [], "said": []})")
            << false;
        QTest::newRow("a part of a KVM named twice")
            << withK9(R"("k1": {"told": [], "told": ["no_signal"], "said": []})") << false;
        QTest::newRow("a part of an entry named twice")
            << withK9(R"("k1": {"told": [], "said": [{"watch": "no_signal", "watch": "unchanged", "back": false, )"
                      R"("minutes": 3, "lasted": 0, "at": "2026-11-06T12:00:00.000Z", "stamp": "", "pictureAt": ""}]})")
            << false;
        QTest::newRow("the machines named twice")
            << R"({"version": 1, "machines": {}, "machines": )"_ba + ofK9 + "}" << false;
        QTest::newRow("a watch told twice")
            << withK9(R"("k1": {"told": ["no_signal", "no_signal"], "said": []})") << false;
    }
    void aHistoryThatIsNotWhatThisReadsIsPutAside()
    {
        QFETCH(const QByteArray, content);
        QFETCH(const bool, locked);
        const QTemporaryDir folder;
        Clocks clocks;
        const QString path = QDir(folder.path()).filePath(u"screens.json"_s);
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(content) == content.size());
        }
        // (Locked by a program that lets it be moved: the part is read by none but it.)
        HANDLE holder = INVALID_HANDLE_VALUE;
        OVERLAPPED where{};
        const auto release = qScopeGuard([&holder, &where] {
            if (holder != INVALID_HANDLE_VALUE) {
                UnlockFileEx(holder, 0, 1000, 0, &where);
                CloseHandle(holder);
            }
        });
        if (locked) {
            const QString native = QDir::toNativeSeparators(path);
            holder = CreateFileW(reinterpret_cast<const wchar_t*>(native.utf16()), GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
            QVERIFY(holder != INVALID_HANDLE_VALUE);
            constexpr DWORD alone = LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY;
            QVERIFY(LockFileEx(holder, alone, 0, 1000, 0, &where) != FALSE);
        }
        ScreenWatch watch(timesOf(clocks));
        QTest::ignoreMessage(QtWarningMsg,
                             "qKVM: the file of what the screen watches kept could not be read: put aside");
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        QVERIFY(!QFileInfo::exists(path));
        QVERIFY(watch.told(u"k9"_s).isEmpty());
        if (holder != INVALID_HANDLE_VALUE) {
            UnlockFileEx(holder, 0, 1000, 0, &where);
            CloseHandle(std::exchange(holder, INVALID_HANDLE_VALUE));
        }
        {
            QFile aside(path + u".not-read"_s);
            QVERIFY(aside.open(QIODevice::ReadOnly));
            QVERIFY(aside.readAll() == content);
        }
        // An alert after that is written in a history of its own, and what was put aside stays as it is.
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        static_cast<void>(round(watch));
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        QCOMPARE(round(watch, 1).size(), 1);
        QVERIFY(filesDone(watch));
        QTRY_COMPARE_WITH_TIMEOUT(keptOf(folder.path(), u"k1"_s).value(u"said"_s).toArray().size(), 1, 20'000);
        QFile aside(path + u".not-read"_s);
        QVERIFY(aside.open(QIODevice::ReadOnly));
        QVERIFY(aside.readAll() == content);
    }

    // The bounds of the state file as the program has them: a million bytes written, 64 MiB read.
    void theBoundsOfTheStateFileAreAMillionBytesWrittenAndSixtyFourMebibytesRead()
    {
        const ScreenWatch::Times times;
        QCOMPARE(times.mostWriteBytes, qint64{1'000'000});
        QCOMPARE(times.mostReadBytes, qint64{64} * 1024 * 1024);
    }

    // The seventh, x5.1: a file a few bytes over what is written loses only as many of the oldest entries as it must,
    // and not half of every KVM's.
    void aFileJustOverTheLimitLosesOnlyTheOldestEntriesItMust()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        QJsonArray full;
        for (int each = 0; each < ScreenWatch::mostTold; ++each) {
            full.append(entry(u"unchanged"_s, each % 2 == 1));
        }
        const QJsonObject one{{u"told"_s, QJsonArray{}}, {u"said"_s, full}};
        const auto sizeOf = [](const QJsonObject& all) {
            return QJsonDocument(QJsonObject{{u"version"_s, 1}, {u"machines"_s, all}})
                .toJson(QJsonDocument::Compact)
                .size();
        };
        const qsizetype perKvm = sizeOf({{u"seed000"_s, one}}) - sizeOf({});
        const qint64 most = 100'000; // (Times::mostWriteBytes of this case, as the real one is minutes in Debug)
        const int howMany = static_cast<int>((most - 1'000 - sizeOf({})) / perKvm);
        QJsonObject machines;
        for (int each = 0; each < howMany; ++each) {
            machines.insert(u"seed%1"_s.arg(each, 3, 10, QLatin1Char('0')), one);
        }
        // (Filled up to a few hundred bytes under the limit with the entries of a KVM of its own, so that the alerts of
        // the round put the file over it, and not under it for all the room that was left: nothing would be left out
        // then, and the case would show nothing.)
        QJsonArray padding;
        for (int more = 0; more < ScreenWatch::mostTold - 1; ++more) {
            QJsonArray next = padding;
            next.append(entry(u"unchanged"_s, false));
            QJsonObject padded = machines;
            padded.insert(u"pad000"_s, kvmOf({}, next));
            if (sizeOf(padded) > most - 100) {
                break;
            }
            padding = next;
        }
        machines.insert(u"pad000"_s, kvmOf({}, padding));
        QVERIFY(sizeOf(machines) <= most - 100);
        QVERIFY(sizeOf(machines) > most - 100 - 400);
        QVERIFY(seed(folder.path(), machines));
        const QString file = QDir(folder.path()).filePath(u"screens.json"_s);
        ScreenWatch::Times times = timesOf(clocks);
        times.mostWriteBytes = most;
        ScreenWatch watch(times);
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] {
            QList<ScreenWatch::Watched> all;
            for (int each = 0; each < 10; ++each) {
                all.append({u"zz%1"_s.arg(each), state, 1, 0});
            }
            return all;
        });
        static_cast<void>(round(watch));
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        QCOMPARE(round(watch, 10).size(), 10);
        QVERIFY(filesDone(watch));
        QVERIFY(QFileInfo(file).size() <= most);
        // (Ten KVMs' alerts, a few thousand bytes: a few of the oldest entries go, one of a KVM at the most, and not
        // half of each KVM's twenty.)
        qsizetype left = 0;
        qsizetype shortest = ScreenWatch::mostTold;
        for (int each = 0; each < howMany; ++each) {
            const QJsonObject card = keptOf(folder.path(), u"seed%1"_s.arg(each, 3, 10, QLatin1Char('0')));
            const qsizetype size = card.value(u"said"_s).toArray().size();
            left += size;
            shortest = std::min(shortest, size);
        }
        const qsizetype all = qsizetype{howMany} * ScreenWatch::mostTold;
        QVERIFY2(left >= all - 40 && left <= all - 5, qPrintable(u"%1 of %2 entries are left"_s.arg(left).arg(all)));
        QVERIFY2(shortest >= ScreenWatch::mostTold - 1, qPrintable(u"a KVM is left with %1"_s.arg(shortest)));
        for (int each = 0; each < 10; ++each) {
            QCOMPARE(keptOf(folder.path(), u"zz%1"_s.arg(each)).value(u"said"_s).toArray().size(), 1);
        }
    }

    // The seventh, w5.2, u5.1: what the file says stands is what was last said: an outage said, and its recovery found
    // and not said, stands in the file (a handler of the outage that ends the program does not lose the recovery's
    // notice), and what was found and not said is found again at the next start as it is told, and not entered twice
    // (x5.4): it is that entry of the history, kept from the start (the eighth, y5.3).
    void whatTheFileSaysStandsIsWhatWasLastSaidAndWhatWasNotSaidIsNotEnteredTwice()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        auto watch = std::make_unique<ScreenWatch>(times);
        const QPointer<ScreenWatch> guard(watch.get());
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        watch->keepIn(folder.path());
        QString state = u"online"_s;
        watch->watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        static_cast<void>(round(*watch));
        watch->saw(u"k1"_s, screen(90), true);
        QVERIFY(round(*watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(*watch).isEmpty());
        clocks.ms += 1000;
        QVERIFY(filesDone(*watch));
        files.hold();
        watch->roundNow(); // (the outage, its picture held)
        QTRY_VERIFY_WITH_TIMEOUT(!watch->isComparing() && watch->isTelling(), 20'000);
        state = u"online"_s;
        clocks.ms += 1000;
        watch->roundNow(); // (its recovery, found behind the outage)
        QTRY_VERIFY_WITH_TIMEOUT(!watch->isComparing(), 20'000);
        QObject::connect(watch.get(), &ScreenWatch::alerted, watch.get(), [&watch](const ScreenWatch::Event&) {
            watch.reset(); // (the program ends in the handler of the outage)
        });
        files.letGo();
        QTRY_VERIFY_WITH_TIMEOUT(guard.isNull(), 20'000);
        const QJsonObject filed = keptOf(folder.path(), u"k1"_s);
        QCOMPARE(filed.value(u"said"_s).toArray().size(), 2);
        QCOMPARE(filed.value(u"told"_s).toArray(), QJsonArray{u"no_signal"_s});
        QCOMPARE(filed.value(u"unsaid"_s).toObject(), (QJsonObject{{u"no_signal"_s, 1}}));
        // At the next start: the outage stands; the recovery is in the history and does not stand, and is told when it
        // is found, as that entry.
        ScreenWatch next(timesOf(clocks));
        next.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!next.isReading(), 20'000);
        QCOMPARE(next.standing(u"k1"_s), QStringList{u"no_signal"_s});
        QCOMPARE(next.told(u"k1"_s).size(), 2);
        next.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 1, 0}}; });
        const QList<ScreenWatch::Event> told = round(next, 1);
        QCOMPARE(told.size(), 1);
        QVERIFY(told.constFirst().back);
        QCOMPARE(next.told(u"k1"_s).size(), 2);
        QVERIFY(next.told(u"k1"_s).constFirst().back);
    }

    // ...and an outage that was found and not said before the program ended is found again at the next start, and is
    // one entry of the history, and not two (x5.4); also where the history is written before it is found again (y5.3).
    void anOutageFoundAndNotSaidBeforeTheProgramEndedIsEnteredOnceWhenFoundAgain()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        QJsonObject card = kvmOf(QJsonArray{}, QJsonArray{entry(u"no_signal"_s, false)});
        card.insert(u"unsaid"_s, QJsonObject{{u"no_signal"_s, 1}});
        QVERIFY(seed(folder.path(), {{u"k1"_s, card}}));
        auto watch = std::make_unique<ScreenWatch>(timesOf(clocks));
        watch->keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch->isReading(), 20'000);
        QCOMPARE(watch->told(u"k1"_s).size(), 1);
        QVERIFY(watch->standing(u"k1"_s).isEmpty());
        watch->forget(u"k2"_s); // (a write, made at once)
        QVERIFY(filesDone(*watch));
        QCOMPARE(keptOf(folder.path(), u"k1"_s).value(u"unsaid"_s).toObject(), (QJsonObject{{u"no_signal"_s, 1}}));
        watch.reset();
        ScreenWatch next(timesOf(clocks));
        next.keepIn(folder.path());
        next.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"no_signal"_s, 1, 0}}; });
        QVERIFY(round(next).isEmpty());
        clocks.ms += 1000;
        QCOMPARE(round(next, 1).size(), 1);
        QCOMPARE(next.told(u"k1"_s).size(), 1);
    }

    // The eighth, y5.3, u5.1: an alert the run before found and did not say, whose screen came back (or went dark, or
    // still, again for its minutes) while the program was closed, is kept in the history with its time and picture: it
    // is not found again, and the next alert of its watch is an entry of its own.
    void anAlertNotSaidThatIsOverByTheNextStartIsKept_data()
    {
        QTest::addColumn<QString>("watched");
        QTest::addColumn<bool>("back");
        QTest::newRow("an outage of no signal, the signal back") << u"no_signal"_s << false;
        QTest::newRow("an unchanged screen, the screen changing") << u"unchanged"_s << false;
        QTest::newRow("a recovery from an unchanged screen, the screen still") << u"unchanged"_s << true;
        QTest::newRow("a recovery from no signal, no signal again") << u"no_signal"_s << true;
    }
    void anAlertNotSaidThatIsOverByTheNextStartIsKept()
    {
        QFETCH(QString, watched);
        QFETCH(bool, back);
        const QTemporaryDir folder;
        Clocks clocks;
        const bool dark = watched == u"no_signal"_s;
        // The one not said, the newest; a recovery's outage before it, said. The outage's picture is there.
        QJsonArray said{back ? entry(watched, true) : entry(watched, false, u"100"_s)};
        if (back) {
            said.append(entry(watched, false, u"100"_s));
        }
        QFile picture(QDir(folder.path()).filePath(u"k1-100.jpg"_s));
        QVERIFY(picture.open(QIODevice::WriteOnly) && picture.write(screen(90)) > 0);
        picture.close();
        QJsonObject card = kvmOf(back ? QJsonArray{watched} : QJsonArray{}, said);
        card.insert(u"unsaid"_s, QJsonObject{{watched, 1}});
        QVERIFY(seed(folder.path(), {{u"k1"_s, card}}));
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        const qsizetype entries = said.size();
        QCOMPARE(watch.told(u"k1"_s).size(), entries);
        const ScreenWatch::Event kept = watch.told(u"k1"_s).constFirst();
        QCOMPARE(kept.back, back);
        QCOMPARE(kept.at, QDateTime(QDate(2026, 11, 6), QTime(12, 0), QTimeZone(QTimeZone::UTC)));
        QString state = dark && back ? u"no_signal"_s : u"online"_s;
        watch.watch(
            [&state, dark] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, dark ? 1 : 0, dark ? 0 : 1}}; });
        if (dark && !back) {
            // The signal is back: nothing is told, and the outage stays as it was.
            QVERIFY(round(watch).isEmpty());
            QCOMPARE(watch.told(u"k1"_s).size(), entries);
            state = u"no_signal"_s;
            QVERIFY(round(watch).isEmpty());
        } else if (dark) {
            QVERIFY(round(watch).isEmpty()); // (no signal, as before the recovery: the outage stands)
        } else {
            // A first picture, and then another: the screen changes. (Pictures are taken from its first round on.)
            QVERIFY(round(watch).isEmpty());
            watch.saw(u"k1"_s, screen(40), true);
            QVERIFY(round(watch).isEmpty());
            watch.saw(u"k1"_s, screen(back ? 40 : 80), true);
            QVERIFY(round(watch).isEmpty());
            QCOMPARE(watch.told(u"k1"_s).size(), entries);
            watch.saw(u"k1"_s, screen(back ? 40 : 80), true);
        }
        clocks.ms += 1000;
        if (back) {
            // The screen still, or with no signal, for its minutes, as it stood before the program was closed: the
            // recovery stays in the history, the outage stands, and nothing is told.
            QVERIFY(round(watch).isEmpty());
            QCOMPARE(watch.told(u"k1"_s).size(), entries);
            QCOMPARE(watch.told(u"k1"_s).constFirst(), kept);
            QCOMPARE(watch.standing(u"k1"_s), QStringList{watched});
            // ...and back later.
            if (dark) {
                state = u"online"_s;
            } else {
                watch.saw(u"k1"_s, screen(80), true);
            }
            clocks.ms += 1000;
        }
        // An outage again later (a recovery, where the one kept is one): an entry of its own, beside the one kept.
        const QList<ScreenWatch::Event> told = round(watch, 1);
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.constFirst().back, back);
        QCOMPARE(watch.told(u"k1"_s).size(), entries + 1);
        QCOMPARE(watch.told(u"k1"_s).at(1), kept);
        QVERIFY(filesDone(watch));
    }

    // The seventh, x5.3: a stamp of sixteen nines in the history (a file that was edited by hand) does not make every
    // later stamp one that a start cannot read back.
    void aStampOfSixteenNinesInTheHistoryDoesNotMakeLaterStampsTooLong()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        const QJsonArray said{entry(u"unchanged"_s, false, u"9999999999999999"_s)};
        QVERIFY(seed(folder.path(), {{u"k1"_s, kvmOf(QJsonArray{}, said)}}));
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        const QList<ScreenWatch::Event> told = round(watch, 1);
        QCOMPARE(told.size(), 1);
        QVERIFY2(told.constFirst().stamp.size() <= 15, qPrintable(u"the stamp is %1"_s.arg(told.constFirst().stamp)));
    }

    // The seventh, w5.3: where the folder is looked into and holds no picture at all, the history names none (a save
    // that failed, and no other picture there); and x5.6: the pictures are looked for after what stands is told to be
    // read back, and not before it: a listing that is slow holds nothing back.
    void thePicturesAreLookedForAfterWhatStandsIsReadBackAndNoneInTheFolderIsNoneNamed()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        const QJsonArray said{entry(u"no_signal"_s, false, u"100"_s)};
        QVERIFY(seed(folder.path(), {{u"k1"_s, kvmOf(QJsonArray{}, said)}}));
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        QSignalSpy reads(&watch, &ScreenWatch::readBack);
        files.hold(1); // (the reading goes through, the looking at the folder is held)
        watch.keepIn(folder.path());
        QTRY_COMPARE_WITH_TIMEOUT(reads.size(), 1, 20'000);
        QVERIFY(!watch.isReading());
        // (Not looked at yet: the watches are not held back.)
        QCOMPARE(watch.told(u"k1"_s).constFirst().stamp, u"100"_s);
        watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 1, 0}}; });
        QVERIFY(round(watch).isEmpty()); // (a round is made meanwhile)
        files.letGo();
        QVERIFY(filesDone(watch));
        QTRY_VERIFY2_WITH_TIMEOUT(watch.told(u"k1"_s).constFirst().stamp.isEmpty(),
                                  "a picture that is not there is named", 20'000);
    }

    // The eighth re-check of the outside review of 0.2.1, y5.4: a handler that destroys the watch as it is told what
    // stands is read back is the last thing that happens to it: the pictures its history names are not looked for by
    // a watch that is gone. (Where the watch were touched after it, the program stops here: under the address
    // sanitizer as a use of what was freed, and in Debug mostly as a crash. No case can say so by a failing line, as
    // what is freed may read as it was: the sanitizer's leg of the gate, which runs every program, is what says it.
    // The review of the eighth re-check's fixes, N5.)
    void aHandlerThatDestroysTheWatchAsWhatStandsIsReadBackIsTheLastThingThatHappensToIt()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        const QJsonArray said{entry(u"no_signal"_s, false, u"100"_s)};
        QVERIFY(seed(folder.path(), {{u"k1"_s, kvmOf(QJsonArray{}, said)}}));
        auto watch = std::make_unique<ScreenWatch>(timesOf(clocks));
        const QPointer<ScreenWatch> guard(watch.get());
        int reads = 0;
        connect(watch.get(), &ScreenWatch::readBack, this, [&watch, &reads] {
            ++reads;
            watch.reset();
        });
        watch->keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(guard == nullptr, 20'000);
        QCOMPARE(reads, 1);
        QTest::qWait(200); // (what a watch that went on would have given its file thread, and told back, comes by now)
    }

    // The eighth, y5.5: pictures with the hidden attribute are pictures all the same, as askPicture opens them by their
    // names: the history keeps naming one after a restart (a listing of the folder leaves it out; and only one that is
    // surely not there is taken for gone), and they go as the others do, once they are old or with their KVM.
    void picturesWithTheHiddenAttributeAreNamedAndGoAsTheOthers()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        // k1's newest picture is there, hidden; k2's is not there at all.
        const QJsonObject first = kvmOf(QJsonArray{}, QJsonArray{entry(u"no_signal"_s, false, u"100"_s)});
        const QJsonObject second = kvmOf(QJsonArray{}, QJsonArray{entry(u"no_signal"_s, false, u"200"_s)});
        QVERIFY(seed(folder.path(), {{u"k1"_s, first}, {u"k2"_s, second}}));
        const QDir dir(folder.path());
        const auto hidden = [](const QString& path, const QDateTime& at) {
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write(screen(90)) <= 0 ||
                !file.setFileTime(at, QFileDevice::FileModificationTime)) {
                return false;
            }
            file.close();
            return SetFileAttributesW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(path).utf16()),
                                      FILE_ATTRIBUTE_HIDDEN) != 0;
        };
        const QString named = dir.filePath(u"k1-100.jpg"_s);
        const QString old = dir.filePath(u"k3-1000.jpg"_s);
        QVERIFY(hidden(named, clocks.wall));
        QVERIFY(hidden(old, clocks.wall.addDays(-31)));
        QVERIFY(pictures(folder.path()).isEmpty()); // (as a listing has them)
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        QVERIFY(filesDone(watch));
        QTRY_VERIFY2_WITH_TIMEOUT(watch.told(u"k2"_s).constFirst().stamp.isEmpty(),
                                  "a picture that is not there is named", 20'000);
        QCOMPARE(watch.told(u"k1"_s).constFirst().stamp, u"100"_s);
        std::optional<QByteArray> picture;
        QVERIFY(askedPicture(watch, u"k1"_s, u"100"_s, picture));
        QCOMPARE(picture, std::optional<QByteArray>(screen(90)));
        // The first round's sweep takes the old one, and the KVM that leaves takes its own.
        watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 0, 1}}; });
        static_cast<void>(round(watch));
        QVERIFY(filesDone(watch));
        QVERIFY2(!QFileInfo::exists(old), "an old picture with the hidden attribute is left");
        QVERIFY(QFileInfo::exists(named));
        watch.forget(u"k1"_s);
        QVERIFY(filesDone(watch));
        QVERIFY2(!QFileInfo::exists(named), "the picture of a KVM that left is left, as it has the hidden attribute");
    }

    // The seventh, x5.5: a KVM taken off the wall, and the folder given again before its removal is written, does not
    // come back from the file as it stood: what is read is read behind what waits to be written.
    void aKvmTakenOffTheWallDoesNotComeBackWhenTheFolderIsGivenAgainBeforeItsRemovalIsWritten()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        const QJsonArray said{entry(u"no_signal"_s, false)};
        QVERIFY(seed(folder.path(), {{u"k1"_s, kvmOf(QJsonArray{}, said)}}));
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles saving;
        std::atomic<int> saves = 0;
        times.whileSaving = [&saves, hook = saving.hook()] {
            ++saves;
            hook();
        };
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&saving] { saving.letGo(); });
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        QCOMPARE(watch.told(u"k1"_s).size(), 1);
        saving.hold();
        watch.forget(u"k1"_s); // (its removal is written, and the write is held)
        QTRY_VERIFY_WITH_TIMEOUT(saves.load() >= 1, 20'000);
        watch.keepIn(folder.path());
        // (A read that is not held behind the write is done by now, given time to: not decided by it.)
        static_cast<void>(QTest::qWaitFor([&watch] { return !watch.isReading(); }, 1000));
        QVERIFY(watch.isReading());
        saving.letGo();
        QVERIFY(filesDone(watch));
        QVERIFY2(watch.told(u"k1"_s).isEmpty(), "the KVM that was taken off the wall is back");
    }

    // The seventh, x5.7: a picture asked for while it is being kept is answered with it once it is, and not with none.
    void aPictureAskedForWhileItIsBeingKeptIsAnsweredWhenItIsKept()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        std::atomic<bool> armed = false;
        std::atomic<bool> held = true;
        std::atomic<int> entered = 0;
        times.whileFiling = [&] {
            if (armed && entered++ == 0) {
                while (held) {
                    QThread::msleep(5);
                }
            }
        };
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&held] { held = false; });
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        QVERIFY(filesDone(watch));
        armed = true;
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing() && watch.isTelling(), 20'000);
        // (It is the keeping of the picture that is held, and not whatever else enters first: the picture is asked for
        // after it has begun, and so behind it where it is asked for. The seventh re-check, x5.7: asked at once, the
        // asking could be the first to enter and be held in place of it, and the case passed with the asking made
        // behind nothing.)
        QTRY_VERIFY_WITH_TIMEOUT(entered >= 1, 20'000);
        const QString stamp = watch.told(u"k1"_s).constFirst().stamp;
        QVERIFY(!stamp.isEmpty());
        const auto answer = std::make_shared<std::optional<std::optional<QByteArray>>>();
        watch.askPicture(u"k1"_s, stamp, [answer](const std::optional<QByteArray>& bytes) { *answer = bytes; });
        // (The picture is being kept, held: it is asked for behind it, and not answered before it is.)
        static_cast<void>(QTest::qWaitFor([&answer] { return answer->has_value(); }, 500));
        const bool answeredEarly = answer->has_value();
        held = false;
        QVERIFY2(QTest::qWaitFor([&answer] { return answer->has_value(); }, 20'000), "the picture was not answered");
        QVERIFY2(!answeredEarly, "answered before the picture was kept");
        const std::optional<std::optional<QByteArray>>& got = *answer;
        QVERIFY2(got.has_value() && got->has_value(), "answered with none, the picture being kept");
        QVERIFY(filesDone(watch));
    }

    // The seventh, u5.2, x5.2: a KVM put back under the id of one that left, whose picture is stalled, keeps its first
    // picture and tells its alert in a thread of its own; the picture of the one that left goes with it when it is
    // kept, and not the picture of the one put back.
    void aKvmPutBackUnderTheIdOfOneThatLeftKeepsItsPictureWhileTheOneThatLeftIsStalled()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        std::atomic<bool> armed = false;
        std::atomic<bool> held = true;
        std::atomic<int> entered = 0;
        times.whileFiling = [&] {
            if (armed && entered++ == 0) {
                while (held) {
                    QThread::msleep(5);
                }
            }
        };
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&held] { held = false; });
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        QVERIFY(filesDone(watch));
        QSignalSpy said(&watch, &ScreenWatch::alerted);
        armed = true;
        watch.roundNow(); // (the picture of the first is held)
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing() && watch.isTelling(), 20'000);
        QTRY_VERIFY_WITH_TIMEOUT(entered >= 1, 20'000); // (it is that one that is held, and no other that enters first)
        const QString firstStamp = watch.told(u"k1"_s).constFirst().stamp;
        QVERIFY(!firstStamp.isEmpty());
        watch.forget(u"k1"_s);
        // The KVM is put back under its id: its first round, a picture seen, no signal for a minute.
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing(), 20'000);
        watch.saw(u"k1"_s, screen(70), true);
        clocks.ms += 1000;
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(said.size() >= 1, 20'000);
        const auto alert = said.at(0).at(0).value<ScreenWatch::Event>();
        QVERIFY(!alert.stamp.isEmpty());
        QVERIFY(alert.stamp != firstStamp);
        held = false;
        QVERIFY(filesDone(watch));
        QCOMPARE(said.size(), 1); // (the one that left is told of nobody)
        // Only the picture of the one put back is left.
        QCOMPARE(pictures(folder.path()), QStringList{u"k1-"_s + alert.stamp + u".jpg"_s});
    }

    // The eighth re-check of the outside review of 0.2.1, y5.1: a KVM taken off the wall while its picture is being
    // read for Details, the read stalled on the disk: the interface goes on, the KVM's thread let go of once the read
    // is done and not waited for; and a watch that goes meanwhile waits for it only so long, as it does for its others.
    void aKvmTakenOffWhileItsPictureIsBeingReadHoldsNothing_data()
    {
        QTest::addColumn<bool>("goes");
        QTest::newRow("its thread is let go of once the read is done") << false;
        QTest::newRow("the watch goes while the read stalls") << true;
    }
    void aKvmTakenOffWhileItsPictureIsBeingReadHoldsNothing()
    {
        QFETCH(bool, goes);
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        if (goes) {
            times.filesWithinMs = 300;
        }
        // (Held for as long as the test says; and by itself no longer than ten seconds, where a build that waits for it
        // holds the test too. Shared: where the watch goes, its thread is the program's and outlives the case's
        // locals.)
        const auto armed = std::make_shared<std::atomic<bool>>(false);
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto entered = std::make_shared<std::atomic<int>>(0);
        times.whileFiling = [armed, held, entered] {
            if (*armed && (*entered)++ == 0) {
                QElapsedTimer waited;
                waited.start();
                while (*held && waited.elapsed() < 10'000) {
                    QThread::msleep(5);
                }
            }
        };
        const auto letGo = qScopeGuard([held] {
            *held = false;
            for (QThreadPool* const left :
                 QCoreApplication::instance()->findChildren<QThreadPool*>(Qt::FindDirectChildrenOnly)) {
                left->waitForDone(20'000);
            }
        });
        auto watch = std::make_unique<ScreenWatch>(times);
        watch->keepIn(folder.path());
        bool onWall = true;
        QString state = u"online"_s;
        watch->watch([&state, &onWall] {
            return onWall ? QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}} : QList<ScreenWatch::Watched>{};
        });
        static_cast<void>(round(*watch));
        watch->saw(u"k1"_s, screen(90), true);
        QVERIFY(round(*watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(*watch).isEmpty());
        clocks.ms += 1000;
        QCOMPARE(round(*watch, 1).size(), 1); // (its picture kept in the KVM's own thread)
        QVERIFY(filesDone(*watch));
        const QString stamp = watch->told(u"k1"_s).constFirst().stamp;
        QVERIFY(!stamp.isEmpty());
        QCOMPARE(watch->findChildren<QThreadPool*>().size(), 1);
        // Its picture asked for, as Details does, and the reading of it held as by a disk that stalls.
        *armed = true;
        const auto answered = std::make_shared<std::atomic<bool>>(false);
        watch->askPicture(u"k1"_s, stamp, [answered](const std::optional<QByteArray>&) { *answered = true; });
        QTRY_VERIFY_WITH_TIMEOUT(entered->load() >= 1, 20'000);
        onWall = false;
        QElapsedTimer took;
        took.start();
        watch->forget(u"k1"_s);
        if (goes) {
            // (Its picture's reading alone, or that and the deletion of its pictures where it is not done by then.)
            QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"screen watches. files were still being read"_s));
            watch.reset();
            QVERIFY2(took.elapsed() < 2000, QByteArray::number(took.elapsed()).constData());
            return;
        }
        // (What is put off to the next turns of the loop, a deletion, is done meanwhile.)
        QTest::qWait(200);
        QVERIFY2(took.elapsed() < 3000, QByteArray::number(took.elapsed()).constData());
        QVERIFY(!*answered);
        *held = false;
        QTRY_VERIFY_WITH_TIMEOUT(answered->load(), 20'000);
        QVERIFY(filesDone(*watch));
        // Let go of once its read is done: at the next round at the latest.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&watch] {
                watch->roundNow();
                return watch->findChildren<QThreadPool*>().isEmpty();
            }(),
            20'000);
    }

    // The seventh, t5.3: where a handler of an alert whose picture was kept runs an event loop of its own, the recovery
    // that was kept behind it is not told to the next handler before the outage.
    void aRecoveryKeptBehindAnOutageIsToldAfterItToEveryHandlerWhateverAHandlerDoes()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        QVERIFY(filesDone(watch));
        bool inside = false;
        QObject::connect(&watch, &ScreenWatch::alerted, &watch, [&](const ScreenWatch::Event&) {
            if (std::exchange(inside, true)) {
                return;
            }
            // (The recovery's thing in its thread is done and its callback is waiting: this loop takes it.)
            static_cast<void>(QTest::qWaitFor([&watch] { return !watch.isFiling(); }, 20'000));
            QCoreApplication::processEvents();
        });
        QList<bool> seenByTheSecond;
        QObject::connect(&watch, &ScreenWatch::alerted, &watch,
                         [&seenByTheSecond](const ScreenWatch::Event& event) { seenByTheSecond.append(event.back); });
        files.hold();
        watch.roundNow(); // (the outage: its picture is held)
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing() && watch.isTelling(), 20'000);
        state = u"online"_s;
        clocks.ms += 1000;
        watch.roundNow(); // (its recovery, behind it)
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing(), 20'000);
        files.letGo();
        QVERIFY(filesDone(watch));
        QCOMPARE(seenByTheSecond, (QList<bool>{false, true}));
    }

    // The seventh, v5.2: pictures kept one by one, each told as it is, do not put the whole history together for each:
    // what is to be written soon waits a little for the rest.
    void picturesKeptOneByOneDoNotPutTheHistoryTogetherForEach()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        times.writeWithinMs = 3000;
        std::atomic<bool> armed = false;
        std::atomic<int> began = 0;
        std::atomic<int> allowed = 0;
        times.whileFiling = [&] {
            if (!armed) {
                return;
            }
            const int mine = began++;
            while (allowed.load() <= mine) {
                QThread::msleep(5);
            }
        };
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&allowed] { allowed = 1'000; });
        watch.keepIn(folder.path());
        constexpr int kvms = 5;
        QString state = u"online"_s;
        watch.watch([&state] {
            QList<ScreenWatch::Watched> all;
            for (int each = 0; each < kvms; ++each) {
                all.append({u"k%1"_s.arg(each), state, 1, 0});
            }
            return all;
        });
        static_cast<void>(round(watch));
        for (int each = 0; each < kvms; ++each) {
            watch.saw(u"k%1"_s.arg(each), screen(50 + each), true);
        }
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        QVERIFY(filesDone(watch));
        const quint64 before = watch.historiesMade();
        QSignalSpy said(&watch, &ScreenWatch::alerted);
        armed = true;
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing(), 20'000);
        for (int each = 0; each < kvms; ++each) {
            allowed = each + 1; // (one picture is kept, and its alert told, before the next is let go)
            QTRY_COMPARE_WITH_TIMEOUT(said.size(), each + 1, 20'000);
        }
        QVERIFY(filesDone(watch));
        const quint64 made = watch.historiesMade() - before;
        QVERIFY2(made <= 3, qPrintable(u"the history was put together %1 times"_s.arg(made)));
    }

    // The sixth, v5.2: a burst of alerts whose pictures could not be kept (a folder that cannot be made) puts the
    // history together once for the round and once for all the callers that tell it so, and not once for each.
    void aBurstOfPicturesThatCouldNotBeKeptPutsTheHistoryTogetherOnce()
    {
        const QTemporaryDir root;
        QFile blocker(QDir(root.path()).filePath(u"blocker"_s));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        Clocks clocks;
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(QDir(root.path()).filePath(u"blocker/alerts"_s));
        constexpr int kvms = 5;
        QString state = u"online"_s;
        watch.watch([&state] {
            QList<ScreenWatch::Watched> all;
            for (int each = 0; each < kvms; ++each) {
                all.append({u"k%1"_s.arg(each), state, 3, 0});
            }
            return all;
        });
        static_cast<void>(round(watch));
        for (int each = 0; each < kvms; ++each) {
            watch.saw(u"k%1"_s.arg(each), screen(50 + each), true);
        }
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        for (int second = 0; second < 3; ++second) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        QVERIFY(filesDone(watch));
        const quint64 before = watch.historiesMade();
        QSignalSpy said(&watch, &ScreenWatch::alerted);
        watch.roundNow();
        QCOMPARE(watch.historiesMade() - before, quint64{1}); // (once for the round)
        // All the threads are done before anything they made known is taken in: the callers come at once.
        QElapsedTimer waited;
        waited.start();
        while (watch.isFiling() && waited.elapsed() < 60'000) {
            QThread::msleep(5);
        }
        QVERIFY(!watch.isFiling());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isTelling(), 20'000);
        QCOMPARE(said.size(), kvms);
        QCOMPARE(watch.historiesMade() - before, quint64{2}); // (and once for the five that were not kept)
        for (int each = 0; each < kvms; ++each) {
            QVERIFY(watch.told(u"k%1"_s.arg(each)).constFirst().stamp.isEmpty());
        }
    }

    // The sixth, u5.2: the picture of one KVM that is slow to keep does not hold back the alert of another: each KVM's
    // pictures are kept in a thread of their own. (The first thing of the pictures' threads that begins is held.)
    void aPictureOfOneKvmThatIsSlowToKeepDoesNotHoldBackTheAlertOfAnother()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        std::atomic<bool> armed = false;
        std::atomic<bool> held = true;
        std::atomic<int> entered = 0;
        times.whileFiling = [&] {
            if (armed && entered++ == 0) {
                while (held) {
                    QThread::msleep(5);
                }
            }
        };
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&held] { held = false; });
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 3, 0}, {u"k2"_s, state, 3, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(50), true);
        watch.saw(u"k2"_s, screen(60), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        for (int second = 0; second < 3; ++second) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        QVERIFY(filesDone(watch));
        QSignalSpy said(&watch, &ScreenWatch::alerted);
        armed = true;
        watch.roundNow();
        QTRY_COMPARE_WITH_TIMEOUT(said.size(), 1, 20'000);
        held = false;
        QTRY_COMPARE_WITH_TIMEOUT(said.size(), 2, 20'000);
    }

    // The sixth, t5.3: an alert found while a handler of an earlier one of the same round runs an event loop of its own
    // is told after the others of that round that are not told yet, and not before them: k2 is found dark with k1, and
    // back by a round that the handler of k1's alert makes; its recovery comes after its outage.
    void anAlertFoundWhileAHandlerRunsItsOwnLoopIsToldAfterThoseFoundBefore()
    {
        Clocks clocks;
        ScreenWatch watch(timesOf(clocks));
        QHash<QString, QString> states{{u"k1"_s, u"online"_s}, {u"k2"_s, u"online"_s}};
        watch.watch([&states] {
            return QList<ScreenWatch::Watched>{{u"k1"_s, states.value(u"k1"_s), 1, 0},
                                               {u"k2"_s, states.value(u"k2"_s), 1, 0}};
        });
        static_cast<void>(round(watch));
        states[u"k1"_s] = states[u"k2"_s] = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        bool inside = false;
        QObject::connect(&watch, &ScreenWatch::alerted, &watch, [&](const ScreenWatch::Event&) {
            if (std::exchange(inside, true)) {
                return;
            }
            states[u"k2"_s] = u"online"_s;
            watch.roundNow();
            static_cast<void>(QTest::qWaitFor([&watch] { return !watch.isFiling(); }, 60'000));
            QCoreApplication::processEvents();
        });
        const QList<ScreenWatch::Event> told = round(watch, 3);
        QCOMPARE(told.size(), 3);
        QCOMPARE(told.at(0).machine, u"k1"_s);
        QCOMPARE(told.at(1).machine, u"k2"_s);
        QVERIFY(!told.at(1).back);
        QCOMPARE(told.at(2).machine, u"k2"_s);
        QVERIFY(told.at(2).back);
    }

    // The eighth, t5.3: what was held back while a handler ran an event loop of its own is told in the order it was
    // found also where a handler of the first of it runs one too: what is found in that one is told behind the rest of
    // what was held, and not before it. k1 goes dark; the first handler finds it back and dark again (both held back),
    // and the handler of its being back finds it back once more. (Planted: what was held taken off the watch whole:
    // the last recovery is told before the outage held with the first.)
    void whatWasHeldBackIsToldInOrderAlsoWhereAHandlerOfTheFirstOfItRunsItsOwnLoop()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 1, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        QVERIFY(filesDone(watch));
        // A round made inside a handler: over, what its file thread was given done, and the calls that came of it taken
        // in (held back, where they are to be).
        bool roundsMade = true;
        const auto roundInside = [&watch, &roundsMade] {
            watch.roundNow();
            roundsMade =
                QTest::qWaitFor([&watch] { return !watch.isComparing() && !watch.isFiling(); }, 20'000) && roundsMade;
            QCoreApplication::processEvents();
        };
        int handled = 0;
        QObject::connect(&watch, &ScreenWatch::alerted, &watch, [&](const ScreenWatch::Event&) {
            const int which = ++handled;
            if (which == 1) {
                state = u"online"_s;
                clocks.ms += 1000;
                roundInside(); // (back: held)
                state = u"no_signal"_s;
                roundInside();
                clocks.ms += 1000;
                roundInside(); // (dark again: held)
            } else if (which == 2) {
                state = u"online"_s;
                clocks.ms += 1000;
                roundInside(); // (back again, found while the first of what was held is told)
            }
        });
        QList<bool> seenByTheSecond;
        QObject::connect(&watch, &ScreenWatch::alerted, &watch,
                         [&seenByTheSecond](const ScreenWatch::Event& event) { seenByTheSecond.append(event.back); });
        watch.roundNow(); // (the outage)
        QTRY_VERIFY_WITH_TIMEOUT(handled >= 1, 20'000);
        QVERIFY(filesDone(watch));
        QVERIFY2(roundsMade, "a round made inside a handler was not over within 20 s");
        QCOMPARE(seenByTheSecond, (QList<bool>{false, true, false, true}));
    }

    // The fourth re-check of the outside review of 0.2.1, u5.2: an alert with no picture of one KVM (a screen that came
    // back) is told as it is found, where it has no alert of its own kept waiting, and not behind the picture of
    // another KVM that is still being kept: its KVM's alerts are in the order they were found in, and the others'
    // are of no concern to it. (Planted: one count of what waits for the whole watch: told only once the other's
    // picture is kept.)
    void anAlertOfOneKvmIsNotHeldBackByThePictureOfAnothersStillBeingKept()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        watch.keepIn(folder.path());
        QString first = u"online"_s;
        QString second = u"online"_s;
        watch.watch([&] { return QList<ScreenWatch::Watched>{{u"k1"_s, first, 3, 0}, {u"k2"_s, second, 3, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        watch.saw(u"k2"_s, screen(70), true);
        QVERIFY(round(watch).isEmpty());
        // The second screen goes dark and its alert is told (kept and said, nothing held).
        second = u"no_signal"_s;
        for (int step = 0; step < 3; ++step) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        QCOMPARE(round(watch, 1).size(), 1);
        // The first screen goes dark, and the round that finds it keeps its picture, held so.
        first = u"no_signal"_s;
        for (int step = 0; step < 3; ++step) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        QSignalSpy said(&watch, &ScreenWatch::alerted);
        files.hold();
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing() && watch.isTelling(), 60'000);
        QCOMPARE(said.size(), 0);
        // The second screen is back, with the first's picture still being kept: its alert has no picture to keep.
        second = u"online"_s;
        clocks.ms += 1000;
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing(), 60'000);
        QTRY_COMPARE_WITH_TIMEOUT(said.size(), 1, 60'000);
        const auto back = said.at(0).at(0).value<ScreenWatch::Event>();
        QCOMPARE(back.machine, u"k2"_s);
        QVERIFY(back.back);
        QVERIFY(watch.isTelling()); // (the first's is still being kept)
        files.letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isTelling(), 60'000);
        QCOMPARE(said.size(), 2);
        QCOMPARE(said.at(1).at(0).value<ScreenWatch::Event>().machine, u"k1"_s);
    }

    // ...and the same of a KVM put back under the id of one that left, whose picture is still being kept: what waits
    // for that picture is of the one that left, and the one put back has its alerts told as they are found. (The fifth
    // re-check of the outside review of 0.2.1, u5.2. Planted: the count of what waits kept by id alone: told only once
    // the picture of the one that left is kept.)
    void anAlertOfAKvmPutBackUnderTheIdOfOneThatLeftIsNotHeldBackByThePictureOfTheOneThatLeft()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        watch.keepIn(folder.path());
        watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"no_signal"_s, 3, 0}}; });
        static_cast<void>(round(watch));
        // (A picture with a signal is kept in mind for the alert only where one was seen at a round before.)
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        for (int second = 0; second < 3; ++second) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        QSignalSpy said(&watch, &ScreenWatch::alerted);
        QVERIFY(filesDone(watch));
        files.hold();
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing() && watch.isTelling(), 60'000);
        QCOMPARE(said.size(), 0);
        // The KVM leaves the wall, and one is put back under its id: no signal either, and no picture of its own.
        watch.forget(u"k1"_s);
        for (int step = 0; step < 4; ++step) {
            clocks.ms += 1000;
            watch.roundNow();
            QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing(), 60'000);
        }
        QTRY_COMPARE_WITH_TIMEOUT(said.size(), 1, 60'000);
        const auto alert = said.at(0).at(0).value<ScreenWatch::Event>();
        QCOMPARE(alert.machine, u"k1"_s);
        QVERIFY(!alert.back);
        QVERIFY(alert.stamp.isEmpty());
        QVERIFY(watch.isTelling()); // (the one that left is still being kept)
        files.letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isTelling(), 60'000);
        QCOMPARE(said.size(), 1); // (the one that left is told of nobody)
    }

    // ...nor by a handler of an alert of the one that left that runs an event loop of its own: the alert of the one put
    // back under its id, whose picture is kept meanwhile, is told within that loop. (The eighth re-check of the outside
    // review of 0.2.1, u5.2. Planted: the alerts being told counted by id alone: told only once that handler is over.)
    void anAlertOfAKvmPutBackUnderTheIdOfOneThatLeftIsNotHeldBackByAHandlerOfTheOneThatLeft()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"no_signal"_s, 1, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        QVERIFY(filesDone(watch));
        QList<ScreenWatch::Event> told;
        bool inside = false;
        bool toldInside = false;
        QObject::connect(&watch, &ScreenWatch::alerted, &watch, [&](const ScreenWatch::Event&) {
            if (std::exchange(inside, true)) {
                return;
            }
            // The KVM leaves the wall, and one is put back under its id: its first round, a picture seen, no signal for
            // a minute.
            watch.forget(u"k1"_s);
            watch.roundNow();
            static_cast<void>(QTest::qWaitFor([&watch] { return !watch.isComparing(); }, 20'000));
            watch.saw(u"k1"_s, screen(70), true);
            clocks.ms += 1000;
            watch.roundNow();
            toldInside = QTest::qWaitFor([&told] { return !told.isEmpty(); }, 20'000);
        });
        QObject::connect(&watch, &ScreenWatch::alerted, &watch,
                         [&told](const ScreenWatch::Event& event) { told.append(event); });
        watch.roundNow(); // (the outage of the one that leaves, its picture kept)
        QTRY_VERIFY_WITH_TIMEOUT(inside, 20'000);
        QVERIFY(filesDone(watch));
        QVERIFY2(toldInside,
                 "the alert of the one put back was told only once the handler of the one that left was over");
        // (The one put back first, within the loop; the one that left behind it, to the handlers after the first.)
        QCOMPARE(told.size(), 2);
        QVERIFY(!told.at(0).back);
        QVERIFY(!told.at(0).stamp.isEmpty());
        QVERIFY(!told.at(1).stamp.isEmpty());
        QVERIFY(told.at(0).stamp != told.at(1).stamp);
    }

    // The fourth re-check of the outside review of 0.2.1, u5.3: an alert on its way for a KVM that left the wall is
    // told of nobody, also where a KVM is put back under the same id before it is told. (Planted: told as long as the
    // id is there.) What is kept of how often it left is kept as long as something is on its way for it (the fifth,
    // v5.8).
    void anAlertOnItsWayForAKvmThatLeftIsNotToldOfOneThatCameBackUnderItsId()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        watch.keepIn(folder.path());
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 3, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        for (int step = 0; step < 3; ++step) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        QSignalSpy said(&watch, &ScreenWatch::alerted);
        files.hold();
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing() && watch.isTelling(), 60'000);
        // The KVM leaves the wall, and one is put back under its id (watched from the next round).
        watch.forget(u"k1"_s);
        QCOMPARE(watch.epochsKept(), 1); // (what is on its way for it is of nobody now)
        state = u"online"_s;
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing(), 60'000);
        files.letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isTelling(), 60'000);
        QCOMPARE(said.size(), 0);
        QVERIFY(watch.told(u"k1"_s).isEmpty());
        QVERIFY(watch.standing(u"k1"_s).isEmpty());
    }

    // ...and two alerts of one KVM that were found together, told one after the other: where a handler of the first
    // takes the KVM off the wall and a round puts one back under its id before it returns, the second is of the one
    // that went, and is told of nobody. (The fifth re-check of the outside review of 0.2.1, u5.3. Planted: told as
    // long as the id is there.)
    void aHandlerThatTakesTheKvmOffAndPutsOneBackIsToldOfNoSecondAlertOfTheFirst()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"no_signal"_s, 3, 3}}; });
        static_cast<void>(round(watch));
        int told = 0;
        QObject::connect(&watch, &ScreenWatch::alerted, &watch, [&told, &watch](const ScreenWatch::Event&) {
            if (++told == 1) {
                watch.forget(u"k1"_s);
                watch.roundNow(); // (the one put back is watched from here)
            }
        });
        const QByteArray still = screen(40);
        for (int second = 0; second < 3; ++second) {
            watch.saw(u"k1"_s, still, true);
            static_cast<void>(round(watch));
            clocks.ms += 1000;
        }
        watch.saw(u"k1"_s, still, true);
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(told >= 1 && !watch.isComparing() && !watch.isTelling(), 60'000);
        QCOMPARE(told, 1);
        QVERIFY(watch.told(u"k1"_s).isEmpty());
    }

    // The fifth re-check of the outside review of 0.2.1, v5.2: what a round found is written once for the round, and
    // not once for each KVM's picture that is kept (with many KVMs, the whole history of each was made and written
    // that many times). Its file thread does one thing for each picture and one for the history: that is all. (Planted:
    // the history written as each is told: twice as many.)
    void aRoundThatFindsAlertsOfManyKvmsWritesTheHistoryOnce()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        std::atomic<int> things = 0;
        times.whileFiling = [&things] { ++things; };
        ScreenWatch watch(times);
        watch.keepIn(folder.path());
        constexpr int kvms = 5;
        QString state = u"online"_s;
        watch.watch([&state] {
            QList<ScreenWatch::Watched> all;
            for (int each = 0; each < kvms; ++each) {
                all.append({u"k%1"_s.arg(each), state, 3, 0});
            }
            return all;
        });
        static_cast<void>(round(watch));
        for (int each = 0; each < kvms; ++each) {
            watch.saw(u"k%1"_s.arg(each), screen(50 + each), true);
        }
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        for (int second = 0; second < 3; ++second) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        QVERIFY(filesDone(watch));
        things = 0;
        const quint64 before = watch.historiesMade();
        QSignalSpy said(&watch, &ScreenWatch::alerted);
        watch.roundNow();
        QCOMPARE(watch.historiesMade() - before, quint64{1}); // (once for the round, as it is found)
        QElapsedTimer waited;
        waited.start();
        while (watch.isFiling() && waited.elapsed() < 60'000) {
            QThread::msleep(5);
        }
        QVERIFY(!watch.isFiling());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isTelling(), 20'000);
        QCOMPARE(said.size(), kvms);
        // (One thing for each picture kept, and the history once more, for what was told: the callers come at once.)
        QCOMPARE(things.load(), kvms);
        QCOMPARE(watch.historiesMade() - before, quint64{2});
        QCOMPARE(pictures(folder.path()).size(), kvms);
    }

    // The fifth re-check of the outside review of 0.2.1, v5.8: how often a KVM left the wall is kept only for a KVM
    // that is on the wall or has something on its way, and not for every one that ever left in a run. (Planted: counted
    // for each that leaves, red as a count that grows.)
    void whatIsKeptOfHowOftenAKvmLeftDoesNotGrowWithEveryOneThatLeft()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        HeldFiles files;
        times.whileFiling = files.hook();
        ScreenWatch watch(times);
        const auto letGo = qScopeGuard([&files] { files.letGo(); });
        watch.keepIn(folder.path());
        for (int each = 0; each < 200; ++each) {
            watch.forget(u"gone%1"_s.arg(each));
        }
        QCOMPARE(watch.epochsKept(), 0);
        // One with an alert on its way is counted for as long as it is, and no longer.
        QString state = u"online"_s;
        watch.watch([&state] { return QList<ScreenWatch::Watched>{{u"k1"_s, state, 3, 0}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(90), true);
        QVERIFY(round(watch).isEmpty());
        state = u"no_signal"_s;
        for (int second = 0; second < 3; ++second) {
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 1000;
        }
        QVERIFY(filesDone(watch));
        files.hold();
        watch.roundNow();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isComparing() && watch.isTelling(), 60'000);
        watch.forget(u"k1"_s);
        QCOMPARE(watch.epochsKept(), 1);
        files.letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isTelling(), 60'000);
        QCOMPARE(watch.epochsKept(), 0);
    }

    void aKvmNotWatchedIsNotLookedAt()
    {
        // Not watched at all, and watched for no signal alone: no picture of either is ever compared.
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        watch.watch(
            [] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"no_signal"_s, 0, 0}, {u"k2"_s, u"online"_s, 5, 0}}; });
        static_cast<void>(round(watch));
        for (int second = 0; second < 3; ++second) {
            watch.saw(u"k1"_s, screen(40), true);
            watch.saw(u"k2"_s, screen(40), true);
            watch.roundNow();
            QVERIFY(!watch.isComparing());
            QVERIFY(round(watch).isEmpty());
            clocks.ms += 100'000;
        }
        QVERIFY(pictures(folder.path()).isEmpty());
    }

    void whatStandsIsReadBackAfterARestartAndBackIsToldThen()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        const QByteArray still = screen(40);
        {
            ScreenWatch watch(timesOf(clocks));
            watch.keepIn(folder.path());
            watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 0, 1}}; });
            static_cast<void>(round(watch));
            watch.saw(u"k1"_s, still, true);
            static_cast<void>(round(watch));
            clocks.ms += 1000;
            watch.saw(u"k1"_s, still, true);
            QCOMPARE(round(watch, 1).size(), 1);
        }
        ScreenWatch again(timesOf(clocks));
        again.keepIn(folder.path());
        QTRY_COMPARE(again.standing(u"k1"_s), QStringList{u"unchanged"_s});
        QCOMPARE(again.told(u"k1"_s).size(), 1);
        QVERIFY(!again.told(u"k1"_s).constFirst().stamp.isEmpty());
        again.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 0, 1}}; });
        static_cast<void>(round(again));
        again.saw(u"k1"_s, still, true);
        QVERIFY(round(again).isEmpty()); // (the first picture of the run)
        clocks.ms += 500;
        again.saw(u"k1"_s, screen(200), true);
        const QList<ScreenWatch::Event> back = round(again, 1);
        QCOMPARE(back.size(), 1);
        QVERIFY(back.constFirst().back);
    }

    void aKvmThatLeavesTheWallTakesItsPictureAlongAndOldOnesGo()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        times.sweepEveryMs = 1;
        ScreenWatch watch(times);
        watch.keepIn(folder.path());
        // One kept 31 days ago, of a KVM that is still on the wall.
        QFile old(QDir(folder.path()).filePath(u"k2-1000.jpg"_s));
        QVERIFY(old.open(QIODevice::WriteOnly));
        old.write(screen(10));
        old.setFileTime(clocks.wall.addDays(-31), QFileDevice::FileModificationTime);
        old.close();
        watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 0, 1}}; });
        static_cast<void>(round(watch));
        watch.saw(u"k1"_s, screen(40), true);
        static_cast<void>(round(watch));
        clocks.ms += 1000;
        watch.saw(u"k1"_s, screen(40), true);
        QCOMPARE(round(watch, 1).size(), 1);
        QTRY_COMPARE(pictures(folder.path()).size(), 1);
        QVERIFY(pictures(folder.path()).constFirst().startsWith(u"k1-"_s));
        watch.forget(u"k1"_s);
        clocks.ms += 1000;
        static_cast<void>(round(watch));
        QTRY_VERIFY(pictures(folder.path()).isEmpty());
        QVERIFY(watch.told(u"k1"_s).isEmpty());
    }

    void oldPicturesGoAtTheFirstRoundOfARun()
    {
        // Review 4's LOW 4: the pictures kept past their thirty days go at the first round of a run too, and not only
        // once the program has run for an hour (one that never runs that long kept them for ever).
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch watch(timesOf(clocks));
        QFile old(QDir(folder.path()).filePath(u"k2-1000.jpg"_s));
        QVERIFY(old.open(QIODevice::WriteOnly));
        old.write(screen(10));
        old.setFileTime(clocks.wall.addDays(-31), QFileDevice::FileModificationTime);
        old.close();
        QFile young(QDir(folder.path()).filePath(u"k3-2000.jpg"_s));
        QVERIFY(young.open(QIODevice::WriteOnly));
        young.write(screen(10));
        young.setFileTime(clocks.wall.addDays(-29), QFileDevice::FileModificationTime);
        young.close();
        watch.keepIn(folder.path());
        watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 0, 1}}; });
        static_cast<void>(round(watch));
        QTRY_COMPARE(pictures(folder.path()), QStringList{u"k3-2000.jpg"_s});
    }

    void theSweepTakesOnlyPicturesOfTheWatchesOwnNames()
    {
        // z5.8: what the sweep deletes is a watch's own picture, "<id>-<stamp>.jpg", hidden or not; another JPEG put in
        // the folder, however old, stays.
        const QTemporaryDir folder;
        Clocks clocks;
        const QDir dir(folder.path());
        const auto old = [&clocks](const QString& path, bool hidden) {
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write(screen(10)) <= 0 ||
                !file.setFileTime(clocks.wall.addDays(-31), QFileDevice::FileModificationTime)) {
                return false;
            }
            file.close();
            const QString native = QDir::toNativeSeparators(path);
            return !hidden ||
                   SetFileAttributesW(reinterpret_cast<const wchar_t*>(native.utf16()), FILE_ATTRIBUTE_HIDDEN) != 0;
        };
        const QString label = dir.filePath(u"rack-label.jpg"_s);
        const QString notes = dir.filePath(u"notes.jpg"_s);
        const QString own = dir.filePath(u"A-100.jpg"_s);
        QVERIFY(old(label, true));
        QVERIFY(old(notes, false));
        QVERIFY(old(own, true));
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 0, 1}}; });
        static_cast<void>(round(watch));
        QVERIFY(filesDone(watch));
        QVERIFY2(!QFileInfo::exists(own), "an old picture of a watch's own name is left");
        QVERIFY2(QFileInfo::exists(label), "an old hidden JPEG of another name is taken");
        QVERIFY2(QFileInfo::exists(notes), "an old JPEG of another name is taken");
    }

    void aKvmOfThisPcsWallIsWatchedByThePicturesItsCardsAreHanded()
    {
        // The wall shows its watches the pictures it hands out, and asks nothing of a KVM for them; and what a KVM is
        // watched for is kept with it.
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::LocalWall::Own own;
        own.screens.roundMs = 3'600'000;
        own.screens.minuteMs = 300;
        own.screens.shrink = &TestScreenWatch::shrunk;
        core::KvmdDevice::Pace pace;
        pace.connectWithinMs = 1500;
        pace.quietMs = 1500;
        pace.transferMs = 1500;
        pace.freshMs = 200;
        pace.firstContactMs = 400;
        pace.patienceMs = 400;
        pace.boards = std::make_shared<core::BoardHolds>();
        core::LocalWall wall(settings, secrets, pace, own);
        wall.screens().keepIn(folder.filePath(u"alert-pictures"_s));
        MadeUpKvm kvm;
        kvm.picture = screen(40);
        core::OwnKvm added;
        added.address = kvm.stand->address();
        added.unchangedMinutes = 1;
        added.noSignalMinutes = 5000; // (held to a day)
        const base::Result<QString> id = wall.add(added, u"secret"_s);
        QVERIFY(id.ok());
        QSignalSpy said(&wall.screens(), &ScreenWatch::alerted);
        QElapsedTimer took;
        took.start();
        while (said.isEmpty() && took.elapsed() < 10'000) {
            std::optional<base::Result<core::Snapshot>> picture;
            wall.askSnapshot(id.value(), 400, 0, {},
                             [&picture](const base::Result<core::Snapshot>& came) { picture = came; });
            QTRY_VERIFY(picture.has_value());
            wall.screens().roundNow();
            QTRY_VERIFY(!wall.screens().isComparing());
            QTest::qWait(150);
        }
        QCOMPARE(said.size(), 1);
        QCOMPARE(said.constFirst().at(0).value<ScreenWatch::Event>().watch, u"unchanged"_s);
        QCOMPARE(said.constFirst().at(0).value<ScreenWatch::Event>().machine, id.value());
        // Changed in its Change box: saved with the rest, nothing a sign-in guards.
        {
            core::KvmEditing editing(wall);
            core::KvmEditing::Typed typed;
            typed.address = wall.kvms().constFirst().address;
            typed.user = wall.kvms().constFirst().user;
            typed.noSignalMinutes = 3;
            typed.unchangedMinutes = 1;
            std::optional<core::KvmEditing::Outcome> came;
            editing.change(id.value(), typed, [&came](const core::KvmEditing::Outcome& outcome) { came = outcome; });
            QTRY_VERIFY(came.has_value());
            QVERIFY(came->result.ok());
            QCOMPARE(wall.kvms().constFirst().noSignalMinutes, 3);
            QCOMPARE(wall.kvms().constFirst().unchangedMinutes, 1);
        }
        // Kept with it, and read back so.
        QVERIFY(wall.screens().standing(id.value()) == QStringList{u"unchanged"_s});
        {
            static_cast<void>(settings.writeDown());
            const core::Settings reread(folder.filePath(u"settings.json"_s));
            QCOMPARE(reread.remembered().kvms.constFirst().unchangedMinutes, 1);
            QCOMPARE(reread.remembered().kvms.constFirst().noSignalMinutes, 3);
        }
        // Off the wall: nothing of it stands.
        QVERIFY(wall.remove(id.value()).ok());
        QVERIFY(wall.screens().standing(id.value()).isEmpty());
    }

    void whatStandsIsReadOffTheInterfaceThreadAndTakenInOnceItIs()
    {
        // Review 4's LOW 5: screens.json (up to a megabyte) is read in its file thread; until it is in, no round is
        // made, and what is written waits for it, so nothing read is written over; then it is said (readBack).
        const QTemporaryDir folder;
        Clocks clocks;
        {
            ScreenWatch first(timesOf(clocks));
            first.keepIn(folder.path());
            first.watch(
                [] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 0, 1}, {u"k2"_s, u"online"_s, 0, 1}}; });
            QTRY_VERIFY(!first.isReading());
            static_cast<void>(round(first));
            for (const QString& machine : {u"k1"_s, u"k2"_s}) {
                first.saw(machine, screen(40), true);
            }
            static_cast<void>(round(first));
            clocks.ms += 1000;
            for (const QString& machine : {u"k1"_s, u"k2"_s}) {
                first.saw(machine, screen(40), true);
            }
            QCOMPARE(round(first, 2).size(), 2);
        }
        ScreenWatch::Times times = timesOf(clocks);
        auto held = std::make_shared<std::atomic<bool>>(true);
        auto elsewhere = std::make_shared<std::atomic<bool>>(false);
        // (And between each two things its thread does, what stands for k1 is never gone from the file: nothing is
        // written over what is still being read.)
        auto lost = std::make_shared<std::atomic<bool>>(false);
        QThread* const here = QThread::currentThread();
        // (The file is read there between the watch's writes of it, and not while one is under way, SavesApart: a read
        // in another of its threads that held the file open as a write put the new one in its place had Windows refuse
        // that, and k2 stood in the file the third read. So it did too where that write came later than the 300 ms the
        // third was made after. One of the two failed the case once, in gate int030h, under the address sanitizer.)
        const SavesApart saves;
        times.whileSaving = saves.before();
        times.whenSaved = saves.after();
        times.whileFiling = [held, elsewhere, lost, here, saves, kept = folder.path()] {
            *elsewhere = QThread::currentThread() != here;
            if (!saves.read(kept).contains("\"k1\"")) {
                *lost = true;
            }
            QElapsedTimer waited;
            waited.start();
            while (*held && waited.elapsed() < 10'000) {
                QThread::msleep(5);
            }
        };
        ScreenWatch again(times);
        QSignalSpy read(&again, &ScreenWatch::readBack);
        again.keepIn(folder.path());
        // (Its file thread holds still: nothing of it is in yet, and nothing waits for it here.)
        QVERIFY(again.isReading());
        QVERIFY(again.standing(u"k1"_s).isEmpty());
        again.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 0, 1}}; });
        again.roundNow();
        QVERIFY(!again.isComparing());
        // A KVM that leaves the wall meanwhile: what is read of it goes too, and the file is written once all is in.
        again.forget(u"k2"_s);
        *held = false;
        QTRY_VERIFY(!again.isReading());
        QCOMPARE(read.size(), 1);
        QVERIFY(*elsewhere);
        QCOMPARE(again.standing(u"k1"_s), QStringList{u"unchanged"_s});
        QVERIFY(again.standing(u"k2"_s).isEmpty());
        QVERIFY(again.told(u"k2"_s).isEmpty());
        // Written so (k1 kept, k2 gone), and read back so by a third, once that write is done (and not after a time: a
        // loaded machine outruns that).
        QVERIFY(filesDone(again));
        ScreenWatch third(timesOf(clocks));
        third.keepIn(folder.path());
        QTRY_VERIFY(!third.isReading());
        QCOMPARE(third.standing(u"k1"_s), QStringList{u"unchanged"_s});
        QVERIFY(third.told(u"k2"_s).isEmpty());
        QVERIFY(!*lost);
    }

    // z5.4: the program's end while a picture is read from a disk or share that stalls. Nothing is lost with a read:
    // it is left to the process's end, which ends it, and the program ends (the application object's end waited for
    // it, and the program stayed, unseen, until the disk answered).
    void theProgramEndsWhileAPictureIsBeingRead()
    {
        QProcess program;
        program.setProgram(QCoreApplication::applicationFilePath());
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QString::fromLatin1(endWhileAPictureIsRead), u"1"_s);
        program.setProcessEnvironment(environment);
        QElapsedTimer took;
        took.start();
        program.start();
        QVERIFY(program.waitForStarted(10'000));
        const bool ended = program.waitForFinished(30'000);
        const qint64 tookMs = took.elapsed();
        if (!ended) {
            program.kill();
            program.waitForFinished(5000);
        }
        const QByteArray said = program.readAllStandardOutput() + program.readAllStandardError();
        QVERIFY2(
            ended,
            qPrintable(u"the program hung at its end while a picture was being read, for %1 ms: %2"_s.arg(tookMs).arg(
                QString::fromLocal8Bit(said.right(2000)))));
        QCOMPARE(program.exitStatus(), QProcess::NormalExit);
        QVERIFY2(program.exitCode() == 0, said.constData());
        QVERIFY2(said.contains("ENDED"), said.constData());
        QVERIFY2(said.contains("nothing written"), said.constData()); // (it said so)
    }

    // F3 of the outside code review of 0.4.0: the same while a write of the history is under way too, which ends a
    // moment after the watch has waited as long as it does. The program's end waits for the write, which is made, and
    // for no read: it ends.
    void theProgramEndsOnceAWriteEndsWhileAPictureIsBeingRead()
    {
        QProcess program;
        program.setProgram(QCoreApplication::applicationFilePath());
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QString::fromLatin1(endWhileAWriteEnds), u"1"_s);
        program.setProcessEnvironment(environment);
        QElapsedTimer took;
        took.start();
        program.start();
        QVERIFY(program.waitForStarted(10'000));
        const bool ended = program.waitForFinished(30'000);
        const qint64 tookMs = took.elapsed();
        if (!ended) {
            program.kill();
            program.waitForFinished(5000);
        }
        const QByteArray said = program.readAllStandardOutput() + program.readAllStandardError();
        QVERIFY2(
            ended,
            qPrintable(
                u"the program hung at its end, a write done and a picture being read, for %1 ms: %2"_s.arg(tookMs).arg(
                    QString::fromLocal8Bit(said.right(2000)))));
        QCOMPARE(program.exitStatus(), QProcess::NormalExit);
        QVERIFY2(program.exitCode() == 0, said.constData());
        QVERIFY2(said.contains("ENDED, WRITTEN"), said.constData());
        QVERIFY2(said.contains("left to end by themselves"), said.constData()); // (it said so)
    }

    // F3 of the second outside code review of 0.4.0: a read of a KVM's picture that stalls in that KVM's own thread
    // (its pictures kept there), and changes of that KVM queued behind it, as it is taken off the wall. No read
    // occupies what a change needs: the changes are made, and the program ends.
    void theProgramEndsWithAChangeQueuedBehindAStalledRead()
    {
        const auto [ended, said] = ranInItsOwnProgram(endWithAChangeBehindARead);
        QVERIFY2(ended, said.right(2000).constData());
        QVERIFY2(said.contains("ENDED"), said.constData());
    }

    // F1 of the second outside security pass of 0.4.0: the history read from a share that stops answering at the
    // start, and the program ending meanwhile. A read is never waited for at the end: the program ends.
    void theProgramEndsWhileTheHistoryIsBeingRead()
    {
        const auto [ended, said] = ranInItsOwnProgram(endWhileTheHistoryIsRead);
        QVERIFY2(ended, said.right(2000).constData());
        QVERIFY2(said.contains("ENDED"), said.constData());
    }

    // F13 of the outside code review of 0.4.0: a picture asked for that cannot be (no KVM of that name, no stamp, no
    // folder) is answered as none on a later turn of the loop, and not at all where the watch is gone by then, as
    // askPicture says of every other.
    void aPictureThatCannotBeIsNotAnsweredOnceTheWatchIsGone()
    {
        Clocks clocks;
        auto watch = std::make_unique<ScreenWatch>(timesOf(clocks));
        const auto answered = std::make_shared<int>(0);
        watch->askPicture(u"not a KVM's name"_s, QString(), [answered](const std::optional<QByteArray>& bytes) {
            QVERIFY(!bytes);
            ++*answered;
        });
        QCOMPARE(*answered, 0); // (not from within the asking)
        QTRY_COMPARE(*answered, 1);
        watch->askPicture(u"not a KVM's name"_s, QString(),
                          [answered](const std::optional<QByteArray>&) { ++*answered; });
        watch.reset();
        QTest::qWait(100);
        QCOMPARE(*answered, 1);
    }

    void itsGoingWaitsForItsFileThreadOnlySoLong()
    {
        // Review 4's LOW 5: a file thread that does not come back (a disk that hangs) holds the interface thread up no
        // longer than Times::filesWithinMs as this goes; what is left is the program's to see to the end of.
        const QTemporaryDir folder;
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        times.filesWithinMs = 300;
        auto held = std::make_shared<std::atomic<bool>>(true);
        times.whileFiling = [held] {
            QElapsedTimer waited;
            waited.start();
            while (*held && waited.elapsed() < 5000) {
                QThread::msleep(5);
            }
        };
        auto watch = std::make_unique<ScreenWatch>(times);
        watch->keepIn(folder.path());
        watch->forget(u"k1"_s); // (something for its thread to do)
        QTest::qWait(100);
        // (It says so, as it is meant to: this is the one case that leaves its thread at work as it goes. What is left
        // is a read, which writes nothing in the folder that is taken away after it.)
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression(u"screen watches. files were still being read or written"_s));
        QElapsedTimer took;
        took.start();
        watch.reset();
        const qint64 waited = took.elapsed();
        *held = false;
        QVERIFY2(waited < 2000, QByteArray::number(waited).constData());
    }

    void aRoundsComparingStopsWhenItGoes()
    {
        // Review 4's LOW 5: its comparing in the program's pool stops after the picture in hand as this goes, so the
        // program's end (which waits for that pool) does not wait out the rest of a round, up to Times::roundMostMs.
        Clocks clocks;
        ScreenWatch::Times times = timesOf(clocks);
        times.roundMostMs = 60'000;
        times.shrink = [](const QByteArray& picture) {
            QThread::msleep(200);
            return shrunk(picture);
        };
        QList<ScreenWatch::Watched> many;
        for (int machine = 0; machine < 30; ++machine) {
            many.append({u"k%1"_s.arg(machine), u"online"_s, 0, 1});
        }
        auto watch = std::make_unique<ScreenWatch>(times);
        watch->watch([many] { return many; });
        static_cast<void>(round(*watch));
        for (const ScreenWatch::Watched& each : std::as_const(many)) {
            watch->saw(each.machine, screen(40), true);
        }
        watch->roundNow();
        QVERIFY(watch->isComparing());
        QTest::qWait(300);
        watch.reset();
        QElapsedTimer took;
        took.start();
        QVERIFY(QThreadPool::globalInstance()->waitForDone(10'000));
        QVERIFY2(took.elapsed() < 1500, QByteArray::number(took.elapsed()).constData());
    }
};

QTEST_MAIN(TestScreenWatch)
#include "test_screen_watch.moc"
