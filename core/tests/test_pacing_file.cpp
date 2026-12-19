#include <memory>
#include <optional>

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <qkvm/core/pacing_file.h>
#include <qkvm/core/sign_in_pacing.h>

#include "deny_this_user.h"
#include "memory_secrets.h"

using namespace Qt::StringLiterals;
using qkvm::core::PacingFile;
using qkvm::core::SignInPacing;
using qkvm::core::testing::MemorySecrets;

namespace {

const QUrl kvm(u"https://192.0.2.20"_s);
const QUrl other(u"http://192.0.2.21"_s);
const SignInPacing::Steps steps; // a minute after a no, ten seconds after one that came to nothing

// One run of the program: its pacing on a clock of the test's own, and the file kept beside the settings, on a wall
// clock of the test's own as well (`wallMs`, shared by the runs: the PC's clock, which goes on across a restart).
struct Run {
    Run(const QString& file, MemorySecrets& secrets, qint64& wallMs, qint64 startsAt = 5'000)
        : steadyMs(startsAt), pacing(SignInPacing::mostKept, [this] { return steadyMs; }),
          kept(pacing, file, secrets, pace(wallMs))
    {}
    static PacingFile::Pace pace(qint64& wallMs)
    {
        PacingFile::Pace pace;
        pace.writtenAfterMs = 20;
        pace.wallMs = [&wallMs] { return wallMs; };
        return pace;
    }
    qint64 steadyMs;
    SignInPacing pacing;
    PacingFile kept;
};

QByteArray bytesOf(const QString& file)
{
    QFile read(file);
    return read.open(QIODevice::ReadOnly) ? read.readAll() : QByteArray();
}

} // namespace

class TestPacingFile : public QObject {
    Q_OBJECT

private slots:
    void aHoldAndItsCountsSurviveARestart()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        const SignInPacing::Mark refused = SignInPacing::what(u"login", kvm, u"admin"_s, u"wrong"_s);
        const SignInPacing::Mark silent = SignInPacing::what(u"login", other, QString(), u"secret"_s);
        {
            Run first(file, secrets, wallMs);
            first.kept.read();
            QVERIFY(first.kept.keeps());
            QCOMPARE(first.pacing.saidNo(refused, steps), 60'000);
            QCOMPARE(first.pacing.unanswered(silent, steps), 10'000);
            first.steadyMs += 4'000;
            wallMs += 4'000;
            QVERIFY(first.kept.waitForWritten(5000));
        }
        // The program ends, and starts again 6 s later: its steady clock begins anew elsewhere, the PC's goes on.
        wallMs += 6'000;
        Run second(file, secrets, wallMs, 70);
        second.kept.read();
        QVERIFY(second.kept.putAside().isEmpty());
        QCOMPARE(second.pacing.waitLeftMs(refused), 50'000);
        QCOMPARE(second.pacing.times(refused), 1);
        QCOMPARE(second.pacing.waitLeftMs(silent), 0);
        QCOMPARE(second.pacing.silent(silent), 1);
        // Its count goes on: the next no in a row waits five minutes, not one.
        second.steadyMs += 50'000;
        QCOMPARE(second.pacing.saidNo(refused, steps), 300'000);
        // (What was read back is never a sign-in out: none of the run before is there to end it.)
        QVERIFY(!second.pacing.onlyOut(refused));
    }

    void aHoldReadBackIsNeverLongerThanTheLongest()
    {
        // The PC's clock set back an hour and more since it was written: the hold is the longest there is, no more.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        const SignInPacing::Mark refused = SignInPacing::what(u"login", kvm, u"admin"_s, u"wrong"_s);
        {
            Run first(file, secrets, wallMs);
            first.kept.read();
            first.pacing.saidNo(refused, steps);
            QVERIFY(first.kept.waitForWritten(5000));
        }
        wallMs -= 10'000'000;
        Run second(file, secrets, wallMs);
        second.kept.read();
        QCOMPARE(second.pacing.waitLeftMs(refused), 3'600'000);
    }

    void theFileHoldsNoPasswordAndNothingToTryOneAgainst()
    {
        // No password, and not the digest it is known by either, which is a fast hash of what a password is tried
        // against: the file is sealed under a key kept in the store of the program's secrets.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        const QString password = u"Correct-Horse-7"_s;
        const SignInPacing::Mark refused = SignInPacing::what(u"login", kvm, u"operator"_s, password);
        Run run(file, secrets, wallMs);
        run.kept.read();
        run.pacing.saidNo(refused, steps);
        QVERIFY(run.kept.waitForWritten(5000));
        const QByteArray written = bytesOf(file);
        QVERIFY(!written.isEmpty());
        for (const QByteArray& never :
             {password.toUtf8(), QByteArray(reinterpret_cast<const char*>(password.utf16()), password.size() * 2),
              refused.digest, refused.digest.toHex(), refused.digest.toBase64(), "192.0.2.20"_ba, "operator"_ba}) {
            QVERIFY2(!written.contains(never), never.constData());
        }
        // Its version outside, and the key in the store, of its own size, under its own name.
        QCOMPARE(QJsonDocument::fromJson(written).object().value("version"_L1).toInt(), PacingFile::version);
        QCOMPARE(secrets.all.value(QString::fromLatin1(PacingFile::keyName)).size(), 32);
        QCOMPARE(secrets.all.size(), 1);
    }

    void aRemovedKvmsEntriesGo()
    {
        // A KVM taken off the wall: what was kept of its sign-ins goes, whoever signed in and with whatever password,
        // in memory and at the next writing; but a sign-in to it that is out still, which its line's end settles.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        const SignInPacing::Mark one = SignInPacing::what(u"login", kvm, u"admin"_s, u"wrong"_s);
        const SignInPacing::Mark another = SignInPacing::what(u"session", kvm, u"root"_s, u"older"_s);
        const SignInPacing::Mark out = SignInPacing::what(u"web", kvm, u"admin"_s, u"secret"_s);
        const SignInPacing::Mark elsewhere = SignInPacing::what(u"login", other, QString(), u"wrong"_s);
        {
            Run first(file, secrets, wallMs);
            first.kept.read();
            first.pacing.saidNo(one, steps);
            first.pacing.saidNo(another, steps);
            first.pacing.saidNo(elsewhere, steps);
            static_cast<void>(first.pacing.sent(out, steps));
            first.pacing.forgetPlace(kvm);
            QVERIFY(!first.pacing.standing(one));
            QVERIFY(!first.pacing.standing(another));
            QVERIFY(first.pacing.standing(out));
            QCOMPARE(first.pacing.times(elsewhere), 1);
            first.pacing.accepted(out);
            QVERIFY(first.kept.waitForWritten(5000));
        }
        Run second(file, secrets, wallMs);
        second.kept.read();
        QVERIFY(!second.pacing.standing(one));
        QVERIFY(!second.pacing.standing(another));
        QCOMPARE(second.pacing.times(elsewhere), 1);
        QCOMPARE(second.pacing.kept(), 1);
    }

    void whatIsWrittenIsHeldBelowWhatIsReadBack()
    {
        // (The outside security review of 0.3.0, 1-F3.) Nothing bounded what was written, and a file past what is read
        // back (16 MiB) was put aside at the next start, every count in it lost. Written now: the newest entries that
        // fit in PacingFile::mostWrittenBytes, the oldest left out, and the file is read back. Here entries of some
        // 4 KB each (a long user name), twice as many as fit, more than 16 MiB together.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        const QString user(4000, u'u');
        constexpr qsizetype many = 4200;
        QList<SignInPacing::Mark> refused;
        {
            Run first(file, secrets, wallMs);
            first.kept.read();
            for (qsizetype one = 0; one < many; ++one) {
                refused.append(SignInPacing::what(u"login", kvm, user, u"wrong-%1"_s.arg(one)));
                first.pacing.saidNo(refused.constLast(), steps);
            }
            QVERIFY(first.kept.waitForWritten(60'000));
        }
        const qsizetype written = bytesOf(file).size();
        QVERIFY2(written > 0 && written < qsizetype{16} * 1024 * 1024, qPrintable(QString::number(written)));
        Run second(file, secrets, wallMs);
        second.kept.read();
        QVERIFY(second.kept.putAside().isEmpty());
        // The newest are read back, as many as fit (some 4.2 KB each as written, no fewer), and none of the oldest.
        qsizetype back = 0;
        while (back < many && second.pacing.times(refused.at(many - 1 - back)) == 1) {
            ++back;
        }
        QVERIFY2(back * 4000 < PacingFile::mostWrittenBytes && (back + 1) * 4400 > PacingFile::mostWrittenBytes,
                 qPrintable(QString::number(back)));
        QCOMPARE(second.pacing.kept(), back);
        for (qsizetype one = 0; one < many - back; ++one) {
            QCOMPARE(second.pacing.times(refused.at(one)), 0);
        }
        // In their order still, the oldest first: room is made of the oldest.
        const QList<SignInPacing::Saved> order = second.pacing.saved();
        QCOMPARE(order.constFirst().mark.digest, refused.at(many - back).digest);
        QCOMPARE(order.constLast().mark.digest, refused.constLast().digest);
    }

    void whatStandsIsWrittenBeforeWhatProtectsNothingAnyMore()
    {
        // (1-F3, as its verify found it.) Where not all that is kept fits in PacingFile::mostWrittenBytes, a hold that
        // has not run out is written first, and a sign-in that is out (which a restart takes as one that came to
        // nothing), however new the rest: written as the newest that fit, a password refused four times in a row, the
        // oldest of all, was left out though its hour stood, and offered as soon as the program started again. Here
        // that one and one that is out, its hold run out, are the oldest; beside them entries of some 40 KB each (a
        // long user name), twice as many as fit, whose holds have run out.
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        const SignInPacing::Mark hour = SignInPacing::what(u"login", kvm, u"admin"_s, u"wrong"_s);
        const SignInPacing::Mark out = SignInPacing::what(u"login", other, u"admin"_s, u"secret"_s);
        const QString user(40'000, u'u');
        constexpr qsizetype many = 420;
        QList<SignInPacing::Mark> refused;
        {
            Run first(file, secrets, wallMs);
            first.kept.read();
            for (int no = 0; no < 4; ++no) {
                first.pacing.saidNo(hour, steps);
            }
            QCOMPARE(first.pacing.waitLeftMs(hour), 3'600'000);
            static_cast<void>(first.pacing.sent(out, steps));
            for (qsizetype one = 0; one < many; ++one) {
                refused.append(SignInPacing::what(u"login", kvm, user, u"wrong-%1"_s.arg(one)));
                first.pacing.saidNo(refused.constLast(), steps);
            }
            // Two minutes on: their minute has run out, as has the hold of the one that is out; the hour has not.
            first.steadyMs += 120'000;
            wallMs += 120'000;
            const QList<SignInPacing::Saved> kept = first.pacing.saved();
            QVERIFY(kept.at(1).mark == out && kept.at(1).leftMs == 0);
            QVERIFY(first.pacing.standing(out).value_or(SignInPacing::Kept{}).out != 0);
            QVERIFY(first.kept.waitForWritten(60'000));
        }
        Run second(file, secrets, wallMs);
        second.kept.read();
        QVERIFY(second.kept.putAside().isEmpty());
        QCOMPARE(second.pacing.times(hour), 4);
        QCOMPARE(second.pacing.waitLeftMs(hour), 3'480'000);
        QCOMPARE(second.pacing.silent(out), 1);
        // Beside them the newest of the rest that fit, and none of the oldest; in their order still, the oldest first.
        qsizetype back = 0;
        while (back < many && second.pacing.times(refused.at(many - 1 - back)) == 1) {
            ++back;
        }
        QVERIFY2(back > 0 && back < many / 2, qPrintable(QString::number(back)));
        QCOMPARE(second.pacing.kept(), back + 2);
        const QList<SignInPacing::Saved> order = second.pacing.saved();
        QCOMPARE(order.at(0).mark.digest, hour.digest);
        QCOMPARE(order.at(1).mark.digest, out.digest);
        QCOMPARE(order.at(2).mark.digest, refused.at(many - back).digest);
        QCOMPARE(order.constLast().mark.digest, refused.constLast().digest);
    }

    // F7 of the second outside code review of 0.4.0: holds taken back at a start and not kept, for want of room past
    // four times the most, hold every one not kept as long as the longest of them (of unequal lengths here: an hour and
    // five minutes); that is written down with the rest, and holds after the next start too.
    void holdsThatWereNotKeptHoldAfterARestartToo()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        qint64 steadyMs = 5'000;
        QList<SignInPacing::Mark> marks;
        {
            SignInPacing pacing(SignInPacing::mostKept, [&steadyMs] { return steadyMs; });
            PacingFile kept(pacing, file, secrets, Run::pace(wallMs));
            kept.read();
            // Four of a minute, then one of an hour and one of five minutes, the newest.
            for (const int noes : {1, 1, 1, 1, 4, 2}) {
                marks.append(SignInPacing::what(u"login", kvm, u"admin"_s, u"wrong-%1"_s.arg(marks.size())));
                for (int no = 0; no < noes; ++no) {
                    pacing.saidNo(marks.constLast(), steps);
                }
            }
            QCOMPARE(pacing.waitLeftMs(marks.at(4)), 3'600'000);
            QCOMPARE(pacing.waitLeftMs(marks.at(5)), 300'000);
            QVERIFY(kept.waitForWritten(5000));
        }
        // Read back by a pacing that keeps four at all times: the hour and the five minutes are not kept.
        wallMs += 10'000;
        steadyMs = 70;
        const SignInPacing::Mark another = SignInPacing::what(u"login", other, u"admin"_s, u"another"_s);
        {
            SignInPacing pacing(1, [&steadyMs] { return steadyMs; });
            PacingFile kept(pacing, file, secrets, Run::pace(wallMs));
            kept.read();
            QVERIFY(kept.putAside().isEmpty());
            QCOMPARE(pacing.kept(), SignInPacing::mostAtAllTimes);
            QCOMPARE(pacing.waitLeftMs(marks.at(0)), 50'000);
            QCOMPARE(pacing.times(marks.at(4)), 0);
            QCOMPARE(pacing.waitLeftMs(marks.at(4)), 3'590'000);
            QCOMPARE(pacing.waitLeftMs(marks.at(5)), 3'590'000);
            QCOMPARE(pacing.waitLeftMs(another), 3'590'000);
            QCOMPARE(pacing.overflowLeftMs(), 3'590'000);
            // Written down again with the next change.
            pacing.saidNo(marks.at(0), steps);
            QVERIFY(kept.waitForWritten(5000));
        }
        wallMs += 10'000;
        steadyMs = 900;
        SignInPacing pacing(SignInPacing::mostKept, [&steadyMs] { return steadyMs; });
        PacingFile kept(pacing, file, secrets, Run::pace(wallMs));
        kept.read();
        QVERIFY(kept.putAside().isEmpty());
        QCOMPARE(pacing.waitLeftMs(marks.at(4)), 3'580'000);
        QCOMPARE(pacing.waitLeftMs(another), 3'580'000);
        QCOMPARE(pacing.times(marks.at(0)), 2);
        steadyMs += 3'580'000;
        QCOMPARE(pacing.waitLeftMs(another), 0);
    }

    // F7 still: a hold that stands and does not fit in what is written (the oldest of holds of some 40 KB each, its
    // hold an hour and theirs a minute) holds every one not written as long, after the next start: behind twice as many
    // as fit, or as the one that does not fit itself (a name of 3 MB behind 6 MB of the others).
    void aHoldThatDoesNotFitInTheFileStillHolds_data()
    {
        QTest::addColumn<int>("hoursUser"); // characters of its user's name
        QTest::addColumn<int>("many");      // minute holds after it
        QTest::newRow("older than those that fill the file") << 40'000 << 420;
        QTest::newRow("itself the one that does not fit") << 3'000'000 << 150;
    }
    void aHoldThatDoesNotFitInTheFileStillHolds()
    {
        QFETCH(const int, hoursUser);
        QFETCH(const int, many);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        const QString user(40'000, u'u');
        const SignInPacing::Mark hour = SignInPacing::what(u"login", kvm, QString(hoursUser, u'h'), u"wrong"_s);
        QList<SignInPacing::Mark> refused;
        {
            Run first(file, secrets, wallMs);
            first.kept.read();
            for (int no = 0; no < 4; ++no) {
                first.pacing.saidNo(hour, steps);
            }
            for (qsizetype one = 0; one < many; ++one) {
                refused.append(SignInPacing::what(u"login", kvm, user, u"wrong-%1"_s.arg(one)));
                first.pacing.saidNo(refused.constLast(), steps);
            }
            QVERIFY(first.kept.waitForWritten(60'000));
        }
        wallMs += 10'000;
        Run second(file, secrets, wallMs);
        second.kept.read();
        QVERIFY(second.kept.putAside().isEmpty());
        QCOMPARE(second.pacing.times(hour), 0);
        QCOMPARE(second.pacing.waitLeftMs(hour), 3'590'000);
        QCOMPARE(second.pacing.waitLeftMs(refused.constLast()), 50'000);
    }

    void aFileThatCannotBeReadIsPutAsideAndNothingIsHeld_data()
    {
        QTest::addColumn<int>("how"); // 0: not JSON; 1: another version; 2: sealed under another key; 3: cut short;
                                      // 4: its key gone from the store; 5: larger than is read
        QTest::newRow("not JSON") << 0;
        QTest::newRow("another version") << 1;
        QTest::newRow("sealed under another key") << 2;
        QTest::newRow("cut short") << 3;
        QTest::newRow("its key gone") << 4;
        // (F8 of the outside code review of 0.4.0: the reader held it open as it moved it, and Windows refused the
        // move; nothing was kept on disk in that run, nor in any after it.)
        QTest::newRow("larger than is read") << 5;
    }

    void aFileThatCannotBeReadIsPutAsideAndNothingIsHeld()
    {
        QFETCH(int, how);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        const SignInPacing::Mark refused = SignInPacing::what(u"login", kvm, u"admin"_s, u"wrong"_s);
        {
            Run first(file, secrets, wallMs);
            first.kept.read();
            first.pacing.saidNo(refused, steps);
            QVERIFY(first.kept.waitForWritten(5000));
        }
        QByteArray written = bytesOf(file);
        QJsonObject top = QJsonDocument::fromJson(written).object();
        if (how == 0) {
            written = "{\"version\":1,\"nonce\":"_ba;
        } else if (how == 1) {
            top.insert(u"version"_s, 2);
            written = QJsonDocument(top).toJson();
        } else if (how == 2) {
            secrets.all.insert(QString::fromLatin1(PacingFile::keyName), QByteArray(32, 'k'));
        } else if (how == 3) {
            top.insert(u"sealed"_s, top.value("sealed"_L1).toString().left(20));
            written = QJsonDocument(top).toJson();
        } else if (how == 5) {
            written.append(QByteArray(qint64{16} * 1024 * 1024 + 1 - written.size(), ' '));
        } else {
            secrets.all.remove(QString::fromLatin1(PacingFile::keyName));
        }
        if (how != 2 && how != 4) {
            QFile damaged(file);
            QVERIFY(damaged.open(QIODevice::WriteOnly | QIODevice::Truncate));
            damaged.write(written);
        }
        const QByteArray asItWas = bytesOf(file);
        Run second(file, secrets, wallMs);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"could not be read .* put aside as .* nothing held"_s));
        second.kept.read();
        QCOMPARE(second.pacing.kept(), 0);
        QCOMPARE(second.pacing.waitLeftMs(refused), 0);
        QCOMPARE(second.kept.putAside(), file + u".unreadable"_s);
        QCOMPARE(bytesOf(second.kept.putAside()), asItWas);
        QVERIFY(!QFile::exists(file));
        // And from then on it is kept anew, and read back at the next start.
        QVERIFY(second.kept.keeps());
        second.pacing.saidNo(refused, steps);
        QVERIFY(second.kept.waitForWritten(5000));
        Run third(file, secrets, wallMs);
        third.kept.read();
        QCOMPARE(third.pacing.times(refused), 1);
    }

    // F1 of the outside code review of 0.4.0: a file Windows cannot tell of (a share gone for a moment, a folder this
    // user may not look into, a file whose own list shuts them out: Qt's look says "not there" for each) is not taken
    // for none, for the next change to write a file of its own over it. It is tried, and put aside where it cannot be
    // read; where it cannot be put aside either, nothing is written over it.
    void aFileThatCannotBeLookedAtIsNotTakenForNone()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        const SignInPacing::Mark refused = SignInPacing::what(u"login", kvm, u"admin"_s, u"wrong"_s);
        const SignInPacing::Mark later = SignInPacing::what(u"login", other, u"admin"_s, u"wrong"_s);
        {
            Run first(file, secrets, wallMs);
            first.kept.read();
            first.pacing.saidNo(refused, steps);
            QVERIFY(first.kept.waitForWritten(5000));
        }
        const QByteArray written = bytesOf(file);
        Run second(file, secrets, wallMs);
        {
            const qkvm::core::testing::DenyThisUser listing(folder.path(), FILE_LIST_DIRECTORY);
            const qkvm::core::testing::DenyThisUser looking(file, FILE_READ_ATTRIBUTES | FILE_READ_DATA | FILE_READ_EA);
            QVERIFY(listing.ok() && looking.ok());
            QVERIFY2(!QFileInfo::exists(file), "the file could still be looked at: the case does not stand");
            second.kept.read();
        }
        second.pacing.saidNo(later, steps);
        if (second.kept.keeps()) {
            QVERIFY(second.kept.waitForWritten(5000));
        }
        QVERIFY2(bytesOf(file) == written || bytesOf(second.kept.putAside()) == written,
                 "a file that could not be looked at was written over");
    }

    void itIsWrittenOffTheInterfaceThreadOneWriteForWhatChangesMeanwhile()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        Run run(file, secrets, wallMs);
        run.kept.read();
        for (int each = 0; each < 50; ++each) {
            run.pacing.saidNo(SignInPacing::what(u"login", kvm, u"admin"_s, QString::number(each)), steps);
        }
        QVERIFY(!QFile::exists(file)); // (not written from within the change: a while after it)
        QVERIFY(run.kept.waitForWritten(5000));
        QCOMPARE(run.kept.writings(), 1);
        QVERIFY(run.kept.lastWrittenOn() != nullptr);
        QVERIFY(run.kept.lastWrittenOn() != QThread::currentThread());
        QVERIFY(QFile::exists(file));
    }

    void whatIsStillToWriteIsWrittenAsItGoesWithNoLoopRun()
    {
        // The merged review's LOW 8 (2026-11-06): at the program's end the file goes after the loop has ended and the
        // wall has gone (main.cpp). What was still to write is written then, and waited for, without running the loop:
        // what was handed to it meanwhile is not run from inside the going (rule 6).
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        const SignInPacing::Mark refused = SignInPacing::what(u"login", kvm, u"admin"_s, u"wrong"_s);
        bool ranInside = false;
        {
            Run first(file, secrets, wallMs);
            first.kept.read();
            first.pacing.saidNo(refused, steps); // (still to write: a while after the change)
            QMetaObject::invokeMethod(
                QCoreApplication::instance(), [&ranInside] { ranInside = true; }, Qt::QueuedConnection);
        }
        QVERIFY(!ranInside);
        QCoreApplication::processEvents();
        QVERIFY(ranInside);
        Run second(file, secrets, wallMs);
        second.kept.read();
        QCOMPARE(second.pacing.times(refused), 1);
    }

    void aWritingUnderWayIsWaitedForAsItGoesAndWhatCameAfterItIsWrittenToo()
    {
        // (As above, with a writing on its way off the interface thread when it goes, and a change after that.)
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        qint64 wallMs = 1'750'000'000'000;
        const SignInPacing::Mark first = SignInPacing::what(u"login", kvm, u"admin"_s, u"wrong"_s);
        const SignInPacing::Mark second = SignInPacing::what(u"login", other, QString(), u"wrong"_s);
        bool ranInside = false;
        {
            Run run(file, secrets, wallMs);
            run.kept.read();
            run.pacing.saidNo(first, steps);
            // Its while over: the writing goes to the pool, and nothing of the loop is run after it.
            QTRY_VERIFY(run.kept.isWriting() || run.kept.writings() > 0);
            run.pacing.saidNo(second, steps);
            QMetaObject::invokeMethod(
                QCoreApplication::instance(), [&ranInside] { ranInside = true; }, Qt::QueuedConnection);
        }
        QVERIFY(!ranInside);
        QCoreApplication::processEvents();
        Run again(file, secrets, wallMs);
        again.kept.read();
        QCOMPARE(again.pacing.times(first), 1);
        QCOMPARE(again.pacing.times(second), 1);
    }

    void whereTheStoreHandsOverNoKeyNothingIsReadOrWritten()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.sign-ins"_s);
        MemorySecrets secrets;
        secrets.refusesReads = true;
        qint64 wallMs = 1'750'000'000'000;
        Run run(file, secrets, wallMs);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"was not handed over"_s));
        run.kept.read();
        QVERIFY(!run.kept.keeps());
        run.pacing.saidNo(SignInPacing::what(u"login", kvm, u"admin"_s, u"wrong"_s), steps);
        QVERIFY(run.kept.waitForWritten(1000));
        QVERIFY(!QFile::exists(file));
        QCOMPARE(run.kept.writings(), 0);
    }
};

QTEST_GUILESS_MAIN(TestPacingFile)
#include "test_pacing_file.moc"
