#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QThreadPool>
#include <QUrl>

#include <qkvm/base/write_under_way.h>
#include <qkvm/core/pacing_file.h>
#include <qkvm/core/profile.h>
#include <qkvm/core/screen_watch.h>
#include <qkvm/core/sign_in_pacing.h>

#include "../program_end.h"
#include "../win/hand_over_end.h"
#include "../win/last_end.h"
#include "../win/profile_lock.h"
#include "../win/single_instance.h"
#include "memory_secrets.h"

// Windows' own headers; the first has to come first.
#include <windows.h>

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::PacingFile;
using core::ScreenWatch;
using core::SignInPacing;

namespace {

// This program, started by a case of its own, ends at once as main() does (ui/main.cpp): with what still being written
// (the first), and in which folder (the second).
constexpr char endsWith[] = "QKVM_TEST_LAST_END_WITH";
constexpr char inFolder[] = "QKVM_TEST_LAST_END_IN";
constexpr int endsWithCode = 7; // (nothing else gives it)

QString historyIn(const QString& folder)
{
    return QDir(folder).filePath(u"screens.json"_s);
}
// (Kept of a KVM of that id at an alert, long ago.)
QString pictureIn(const QString& folder)
{
    return QDir(folder).filePath(u"kvm-1-1000.jpg"_s);
}
QString countsIn(const QString& folder)
{
    return QDir(folder).filePath(u"settings.json.sign-ins"_s);
}
QString lockIn(const QString& folder)
{
    return core::profile::runningFile(QDir(folder).filePath(u"settings.json"_s));
}

// What the program started by a case is known by as its one running copy: no other's.
QString nameIn(const QString& folder)
{
    return u"qkvm-test-last-end-"_s + QFileInfo(folder).fileName();
}

// The screen watches go with a write of their history under way, or (atAPicture) with the pictures of a KVM that was
// taken away still to be removed, on a disk that takes this long over it, or never answers (0). 0: so it was.
int goesAtTheWatches(const QString& folder, int takesMs, bool atAPicture = false)
{
    static std::atomic<bool> hold = false;
    static std::atomic<bool> held = false;
    ScreenWatch::Times times;
    times.filesWithinMs = 100; // (2 s in the program)
    (atAPicture ? times.whileFiling : times.whileSaving) = [] {
        while (hold) {
            held = true;
            QThread::msleep(20);
        }
    };
    if (QFile picture(pictureIn(folder)); atAPicture && !picture.open(QIODevice::WriteOnly)) {
        return 8;
    }
    ScreenWatch watch(times);
    watch.keepIn(folder);
    if (!QTest::qWaitFor([&watch] { return !watch.isReading() && !watch.isFiling(); }, 20'000)) {
        return 2;
    }
    QFile::remove(historyIn(folder));
    hold = true;
    // (What is no id has no pictures: a write of the history alone.)
    watch.forget(atAPicture ? u"kvm-1"_s : u"not one of its KVMs"_s);
    if (!QTest::qWaitFor([] { return held.load(); }, 20'000)) {
        return 3;
    }
    if (takesMs > 0) {
        std::thread([takesMs] {
            QThread::msleep(static_cast<unsigned long>(takesMs));
            hold = false;
        }).detach();
    }
    return 0;
}

// The same as main() has it: the name of the one running copy goes after all that writes, and Setup has started or not.
int goesAsTheOneCopy(const QString& folder, bool handedOver)
{
    ui::SingleInstance only(nameIn(folder));
    ui::HandOverEnd end; // (50 s from the hand-over: the process is over before)
    if (!only.isFirst()) {
        return 6;
    }
    if (handedOver) {
        ui::handOverToSetup(only, end);
    }
    return goesAtTheWatches(folder, 8000);
}

// The wrong-password counts go with their write asked for and not begun: the one thread it could run on is taken for
// longer than they wait for it as they go (five seconds), and than what is left has after that.
int goesAtTheCounts(const QString& folder)
{
    core::testing::MemorySecrets secrets;
    SignInPacing pacing;
    PacingFile::Pace pace;
    pace.writtenAfterMs = 0;
    PacingFile kept(pacing, countsIn(folder), secrets, pace);
    kept.read();
    if (!kept.keeps()) {
        return 4;
    }
    QThreadPool::globalInstance()->setMaxThreadCount(1);
    QThreadPool::globalInstance()->start([] { QThread::msleep(8000); });
    pacing.saidNo(SignInPacing::what(u"login", QUrl(u"https://192.0.2.20"_s), u"admin"_s, u"wrong"_s),
                  SignInPacing::Steps());
    return QTest::qWaitFor([] { return base::WriteUnderWay::any(); }, 20'000) ? 0 : 5;
}

// The same as main() has it: the name of the one running copy and the profile's lock go after the counts.
int goesAtTheCountsAsTheOneCopy(const QString& folder)
{
    const ui::SingleInstance only(nameIn(folder));
    const ui::ProfileLock writes(lockIn(folder));
    return only.isFirst() && writes.taken() ? goesAtTheCounts(folder) : 6;
}

// As main() ends: Qt's application goes last, right before it LastEnd, and before those all of the program's own.
int endsAsTheProgramDoes(const QString& with, const QString& folder)
{
    int argc = 1;
    char name[] = "test_ui_last_end";
    char* argv[] = {name, nullptr};
    const QCoreApplication application(argc, argv);
    const bool hangs = with == u"a write that hangs"_s;
    ui::LastEnd last(std::chrono::milliseconds(hangs ? 200 : 1000), {}, std::chrono::seconds(hangs ? 1 : 30));
    const bool handedOver = with == u"handed over to Setup"_s;
    const int amiss = handedOver || with == u"a plain quit"_s ? goesAsTheOneCopy(folder, handedOver)
                      : with == u"the counts"_s               ? goesAtTheCounts(folder)
                      : with == u"the counts, started again"_s
                          ? goesAtTheCountsAsTheOneCopy(folder)
                          : goesAtTheWatches(folder, hangs ? 0 : 3000, with == u"the pictures"_s);
    return last.with(amiss != 0 ? amiss : endsWithCode);
}

} // namespace

// The very last of the program (ui::LastEnd) beside what is still being written as it ends.
class TestLastEnd : public QObject {
    Q_OBJECT

public:
    static void initMain()
    {
        if (qEnvironmentVariableIsSet(endsWith)) {
            std::exit(endsAsTheProgramDoes(qEnvironmentVariable(endsWith), qEnvironmentVariable(inFolder)));
        }
    }

private slots:
    // The program's end waits for a write that is under way (F3 of the outside code review of 0.4.0, which
    // test_core_screen_watch holds the watch to), and its end by force a second after that does not cut it in two: what
    // the watches told last would not be in their history, nor a wrong password counted. (last-changes, 2) Where the
    // write hangs, the program ends all the same, with the code it was to end with.
    void whatIsStillBeingWrittenIsNotCutAndHoldsTheProgramNoLongerThanItsTime_data()
    {
        QTest::addColumn<QString>("with");
        QTest::newRow("the screen watches' history") << u"the history"_s;
        QTest::newRow("the pictures of a KVM that was taken away") << u"the pictures"_s;
        QTest::newRow("the wrong-password counts") << u"the counts"_s;
        QTest::newRow("a write that hangs") << u"a write that hangs"_s;
    }
    void whatIsStillBeingWrittenIsNotCutAndHoldsTheProgramNoLongerThanItsTime()
    {
        QFETCH(const QString, with);
        const QTemporaryDir folder;
        QProcess program;
        startsItself(program, with, folder.path());
        QVERIFY(program.waitForStarted(20'000));
        const bool ended = program.waitForFinished(60'000);
        if (!ended) {
            program.kill();
            program.waitForFinished(20'000);
        }
        QVERIFY(ended);
        QCOMPARE(program.exitStatus(), QProcess::NormalExit);
        QCOMPARE(program.exitCode(), endsWithCode);
        QCOMPARE(QFile::exists(historyIn(folder.path())), with == u"the history"_s || with == u"the pictures"_s);
        QVERIFY(!QFile::exists(pictureIn(folder.path())));
        QCOMPARE(QFile::exists(countsIn(folder.path())), with == u"the counts"_s);
    }

    // Setup, once started, takes the name of the one running copy for the program: where the name went and a file was
    // still being written, Setup found the program's files in use for longer than the two seconds it gives them, gave
    // up, and qKVM stayed closed. (The recheck of last-changes, N2.) At a plain quit the name does not wait for that
    // write: a start in the next moment is the one copy.
    void theNameGoesOnlyWithTheProgramOnceSetupHasStarted_data()
    {
        QTest::addColumn<bool>("handedOver");
        QTest::newRow("handed over to Setup") << true;
        QTest::newRow("a plain quit") << false;
    }
    void theNameGoesOnlyWithTheProgramOnceSetupHasStarted()
    {
        QFETCH(const bool, handedOver);
        const QTemporaryDir folder;
        const QString name = nameIn(folder.path());
        QProcess program;
        startsItself(program, QString::fromLatin1(QTest::currentDataTag()), folder.path());
        QVERIFY(program.waitForStarted(20'000));
        const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(program.processId()));
        QVERIFY(process != nullptr);
        const auto letGo = qScopeGuard([process] { CloseHandle(process); });
        const auto endsWithin = [process](DWORD ms) { return WaitForSingleObject(process, ms) == WAIT_OBJECT_0; };
        // (As Setup looks for it: the name alone, without the account's.)
        const auto isNamed = [mutex = (u"Local\\"_s + name).toStdWString()] {
            const HANDLE opened = OpenMutexW(SYNCHRONIZE, FALSE, mutex.c_str());
            if (opened != nullptr) {
                CloseHandle(opened);
            }
            return opened != nullptr;
        };
        QVERIFY(QTest::qWaitFor([&] { return isNamed() || endsWithin(0); }, 20'000));
        QVERIFY(QTest::qWaitFor([&] { return !isNamed(); }, 60'000));
        if (handedOver) {
            QVERIFY(endsWithin(2000)); // (what Setup gives it from here)
        } else {
            QVERIFY(!endsWithin(0));
            QVERIFY(ui::SingleInstance(name).isFirst());
            QVERIFY(!endsWithin(0));
        }
        // (Its end may have been heard of already.)
        QVERIFY(program.state() == QProcess::NotRunning || program.waitForFinished(60'000));
        QCOMPARE(program.exitStatus(), QProcess::NormalExit);
        QCOMPARE(program.exitCode(), endsWithCode);
        QVERIFY(QFile::exists(historyIn(folder.path())));
    }

    // Started again in the next moment, while the copy that was quit still writes the wrong passwords it counted last:
    // the new one waits for that, and reads them. It had read the file from before, and one try more than the counts
    // allow went to the KVM. (The recheck of last-changes, N1.) It never says that qKVM runs in another session.
    void aStartInTheNextMomentReadsWhatTheCopyBeforeItWroteLast()
    {
        const QTemporaryDir folder;
        const QString name = nameIn(folder.path());
        QProcess program;
        startsItself(program, u"the counts, started again"_s, folder.path());
        QVERIFY(program.waitForStarted(20'000));
        const auto isNamed = [mutex = (u"Local\\"_s + name).toStdWString()] {
            const HANDLE opened = OpenMutexW(SYNCHRONIZE, FALSE, mutex.c_str());
            if (opened != nullptr) {
                CloseHandle(opened);
            }
            return opened != nullptr;
        };
        QVERIFY(QTest::qWaitFor([&] { return isNamed() || program.state() == QProcess::NotRunning; }, 20'000));
        QVERIFY(QTest::qWaitFor([&] { return !isNamed(); }, 60'000));
        QVERIFY(!QFile::exists(countsIn(folder.path()))); // (its write has not begun)
        const ui::ProfileLock atOnce(lockIn(folder.path()));
        QVERIFY(!atOnce.taken());
        QVERIFY2(atOnce.whyNot().contains(u"still writing its files"_s), qPrintable(atOnce.whyNot()));
        const ui::ProfileLock next(lockIn(folder.path()), std::chrono::seconds(35));
        QVERIFY2(next.taken(), qPrintable(next.whyNot()));
        QVERIFY(QFile::exists(countsIn(folder.path())));
        QVERIFY(program.state() == QProcess::NotRunning || program.waitForFinished(60'000));
        QCOMPARE(program.exitCode(), endsWithCode);
    }

private:
    // This program once more, to end at once with that in that folder.
    static void startsItself(QProcess& program, const QString& with, const QString& folder)
    {
        program.setProgram(QCoreApplication::applicationFilePath());
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QString::fromLatin1(endsWith), with);
        environment.insert(QString::fromLatin1(inFolder), folder);
        program.setProcessEnvironment(environment);
        program.setProcessChannelMode(QProcess::ForwardedChannels);
        program.start();
    }
};

QTEST_GUILESS_MAIN(TestLastEnd)
#include "test_last_end.moc"
