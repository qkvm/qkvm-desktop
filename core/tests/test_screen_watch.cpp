#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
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

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::ScreenWatch;
using core::testing::MadeUpKvm;
using core::testing::MemorySecrets;

// The screen watches of this PC's own wall (c7; the web's screens.py): no signal, or a screen unchanged, for N minutes,
// told once with the picture that set it off, kept beside the settings; back to normal when it is over, also after a
// restart; pictures compared off the interface thread; kept 30 days, and gone with their KVM.
class TestScreenWatch : public QObject {
    Q_OBJECT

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
    // What the file in `folder` says of a KVM: {told, said}, as it stands there now (empty where nothing is).
    static QJsonObject keptOf(const QString& folder, const QString& machine)
    {
        QFile file(QDir(folder).filePath(u"screens.json"_s));
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        return QJsonDocument::fromJson(file.readAll())
            .object()
            .value(u"machines"_s)
            .toObject()
            .value(machine)
            .toObject();
    }

private slots:
    void initTestCase()
    {
        qRegisterMetaType<ScreenWatch::Event>();
        const core::KvmdDevice first(core::KvmdDevice::Where{}, QString());
    }

    // A watch that goes while its file thread is still at work says so, and leaves what is left to the program: no case
    // but the one of that bound leaves a write that would come after its folder is gone (the fifth re-check of the
    // outside review of 0.2.1, u5.7).
    void init()
    {
        QTest::failOnWarning(QRegularExpression(u"screen watches. files were still being read or written"_s));
    }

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
        // finds the screen back.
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
        QTRY_VERIFY_WITH_TIMEOUT(keptOf(folder.path(), u"k1"_s).value(u"said"_s).toArray().size() == 2, 20'000);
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
                between = keptOf(folder.path(), u"k1"_s);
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
        QTRY_VERIFY_WITH_TIMEOUT(keptOf(folder.path(), u"k1"_s).value(u"said"_s).toArray().size() == 1, 20'000);
        QCOMPARE(keptOf(folder.path(), u"k1"_s).value(u"told"_s).toArray(), QJsonArray{});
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
    // notice), and what was found and not said is no entry of the history at the next start, found again as it is
    // told and not entered twice (x5.4).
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
        // At the next start: the outage is in the history and stands; the recovery is not, and is told when found.
        ScreenWatch next(timesOf(clocks));
        next.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!next.isReading(), 20'000);
        QCOMPARE(next.standing(u"k1"_s), QStringList{u"no_signal"_s});
        QCOMPARE(next.told(u"k1"_s).size(), 1);
        next.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"online"_s, 1, 0}}; });
        const QList<ScreenWatch::Event> told = round(next, 1);
        QCOMPARE(told.size(), 1);
        QVERIFY(told.constFirst().back);
        QCOMPARE(next.told(u"k1"_s).size(), 2);
    }

    // ...and an outage that was found and not said before the program ended is found again at the next start, and is
    // one entry of the history, and not two (x5.4).
    void anOutageFoundAndNotSaidBeforeTheProgramEndedIsEnteredOnceWhenFoundAgain()
    {
        const QTemporaryDir folder;
        Clocks clocks;
        QJsonObject card = kvmOf(QJsonArray{}, QJsonArray{entry(u"no_signal"_s, false)});
        card.insert(u"unsaid"_s, QJsonObject{{u"no_signal"_s, 1}});
        QVERIFY(seed(folder.path(), {{u"k1"_s, card}}));
        ScreenWatch watch(timesOf(clocks));
        watch.keepIn(folder.path());
        QTRY_VERIFY_WITH_TIMEOUT(!watch.isReading(), 20'000);
        QVERIFY(watch.told(u"k1"_s).isEmpty());
        QVERIFY(watch.standing(u"k1"_s).isEmpty());
        watch.watch([] { return QList<ScreenWatch::Watched>{{u"k1"_s, u"no_signal"_s, 1, 0}}; });
        QVERIFY(round(watch).isEmpty());
        clocks.ms += 1000;
        QCOMPARE(round(watch, 1).size(), 1);
        QCOMPARE(watch.told(u"k1"_s).size(), 1);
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
        times.whileFiling = [held, elsewhere, lost, here, state = QDir(folder.path()).filePath(u"screens.json"_s)] {
            *elsewhere = QThread::currentThread() != here;
            QFile file(state);
            if (!file.open(QIODevice::ReadOnly) || !file.readAll().contains("\"k1\"")) {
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
        // Written so (k1 kept, k2 gone), and read back so by a third.
        QTest::qWait(300);
        ScreenWatch third(timesOf(clocks));
        third.keepIn(folder.path());
        QTRY_VERIFY(!third.isReading());
        QCOMPARE(third.standing(u"k1"_s), QStringList{u"unchanged"_s});
        QVERIFY(third.told(u"k2"_s).isEmpty());
        QVERIFY(!*lost);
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
