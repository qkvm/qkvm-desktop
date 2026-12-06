#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <qkvm/core/kvmd_device.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/profile.h>
#include <qkvm/core/several_inputs_seen.h>

#include "made_up_kvm.h"
#include "memory_secrets.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::LocalWall;
using core::OwnKvm;
using core::SeveralInputsSeen;
using core::testing::MadeUpKvm;
using core::testing::MemorySecrets;

namespace {

QByteArray bytesOf(const QString& file)
{
    QFile kept(file);
    return kept.open(QIODevice::ReadOnly) ? kept.readAll() : QByteArray();
}

bool write(const QString& file, const QByteArray& bytes)
{
    QFile out(file);
    return out.open(QIODevice::WriteOnly | QIODevice::Truncate) && out.write(bytes) == bytes.size();
}

// `file` held as nobody may share it (Windows' own, as a program that looks for viruses opens a file) while this is
// there, or until let go of.
class Held {
public:
    explicit Held(const QString& file)
        : m_handle(CreateFileW(QDir::toNativeSeparators(file).toStdWString().c_str(), GENERIC_READ, 0, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr))
    {}
    ~Held() { letGo(); }
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;
    Held(Held&&) = delete;
    Held& operator=(Held&&) = delete;

    bool isHeld() const { return m_handle != INVALID_HANDLE_VALUE; }
    void letGo()
    {
        if (m_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(m_handle);
            m_handle = INVALID_HANDLE_VALUE;
        }
    }

private:
    HANDLE m_handle;
};

} // namespace

// What this PC's own wall keeps across its starts of the KVMs that have shown several inputs (SeveralInputsSeen,
// `settings.json.several-inputs`; the web's DeviceRecord.several_inputs_at), and what that holds the wall to: a KVM
// that showed several in a run before is taken for one of several at the next start, while its switch says the same as
// none as it comes up, and what names no input is refused for it (the outside review of 0.2.1: a power cut that
// restarts the PC and the KVM together).
class TestSeveralInputsSeen : public QObject {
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
        pace.keysAfterReadMs = 3000; // (room on a busy PC: not what these cases look at)
        pace.boards = std::make_shared<core::BoardHolds>();
        return pace;
    }
    template <typename Answer>
    static base::Result<Answer> answerTo(const std::function<void(std::function<void(base::Result<Answer>)>)>& ask)
    {
        QList<base::Result<Answer>> answers;
        ask([&](base::Result<Answer> answer) { answers.append(std::move(answer)); });
        if (!QTest::qWaitFor([&] { return !answers.isEmpty(); }, 20000)) {
            return base::Error{"never", "The call was never answered."};
        }
        return answers.takeFirst();
    }
    static core::Status settled(LocalWall& wall, const QString& id)
    {
        core::Status status;
        static_cast<void>(QTest::qWaitFor(
            [&] {
                status = answerTo<QHash<QString, core::Status>>([&](auto done) { wall.askStatus(std::move(done)); })
                             .value()
                             .value(id);
                return status.state != u"connecting"_s;
            },
            20000));
        return status;
    }
    // How it is after a look of its own (a status that is fresh is answered as it is).
    static core::Status lookedAgain(LocalWall& wall, const QString& id)
    {
        QTest::qWait(quick().freshMs + 50);
        return settled(wall, id);
    }
    static base::Result<core::Done> doneBy(LocalWall& wall, const QString& id, const core::Action& what)
    {
        return answerTo<core::Done>([&](auto done) { wall.act(id, what, std::move(done)); });
    }
    static QString said(const base::Result<core::Done>& done)
    {
        return done.ok() ? u"(done)"_s : QString::fromStdString(done.error().code + ": " + done.error().message);
    }
    static OwnKvm at(const MadeUpKvm& kvm)
    {
        OwnKvm own;
        own.address = kvm.stand->address();
        own.name = u"NAS"_s;
        return own;
    }
    static QString sentAsForOne()
    {
        return u"input_changed: It has several inputs, and keys and text go to the computer on screen: this was sent "
               "as for a KVM of one input. Nothing was sent: look at it again."_s;
    }
    static QString key(const QString& address) { return address + u" windows"_s; }
    // A driver's look of its own, whole.
    static core::Status lookedAt(core::KvmdDevice& device)
    {
        QSignalSpy over(&device, &core::KvmdDevice::looked);
        device.look();
        if (!over.wait(20'000) || !QTest::qWaitFor([&device] { return !device.asksItsDrive(); }, 20'000)) {
            core::Status never;
            never.state = u"the look never ended"_s;
            return never;
        }
        return device.status();
    }
    // A run of the wall at these settings, its KVM kept as one that showed several inputs, whose switch then says at
    // every look that it has none: its KVM's id, empty where that was not so. The first run (`added` empty) adds it,
    // and it lists two inputs at its first look; a later run takes it as the file keeps it.
    static QString aRunThatHearsNoSwitch(const QString& settingsFile, MemorySecrets& secrets, MadeUpKvm& kvm,
                                         const core::KvmdDevice::Pace& pace, const QString& added)
    {
        core::Settings settings(settingsFile);
        LocalWall wall(settings, secrets, pace);
        return hearsNoSwitch(wall, kvm, added);
    }
    static QString hearsNoSwitch(LocalWall& wall, MadeUpKvm& kvm, const QString& added)
    {
        if (added.isEmpty()) {
            kvm.ports = {true, true};
        }
        QString id = added.isEmpty() ? wall.add(at(kvm), u"secret"_s).value() : added;
        if (!settled(wall, id).severalInputs) {
            return {};
        }
        kvm.ports.clear();
        return id;
    }
    // The drivers' clock (Pace::clockBy, the case's: it stands still but here) moved on by `byMs`, time for one more
    // look by that clock, and that look heard: what is kept of the time its switch was watched has changed by then, or
    // the KVM was let go of (which is said). Where neither comes within a few seconds (the first look of a run counts
    // nothing), so as well: the next step goes on from there.
    static bool letGoOnceWatchedOn(LocalWall& wall, const QString& id, const QString& file, qint64& clockMs, int byMs)
    {
        const QByteArray was = bytesOf(file);
        clockMs += byMs;
        bool several = true;
        static_cast<void>(QTest::qWaitFor(
            [&] {
                several = settled(wall, id).severalInputs;
                return !several || bytesOf(file) != was;
            },
            3000));
        return !several;
    }

private slots:
    // Written whole as it changes, and read back so; taken as so only where the KVM is known by the same key.
    void whatIsKeptIsWrittenWholeAndReadBack()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.several-inputs"_s);
        QCOMPARE(core::profile::severalInputsFile(folder.filePath(u"settings.json"_s)), file);
        const QByteArray nas = key(u"https://192.0.2.10"_s).toUtf8();
        {
            SeveralInputsSeen kept(file);
            QVERIFY(kept.kept().isEmpty());
            QVERIFY(!QFile::exists(file));
            kept.note(u"0000000a"_s, nas);
            QVERIFY(kept.shown(u"0000000a"_s, nas));
        }
        const QByteArray mark = SeveralInputsSeen::markOf(nas);
        QCOMPARE(mark.size(), 64);
        QCOMPARE(bytesOf(file), "{\"shown\":{\"0000000a\":\"" + mark + "\"},\"version\":1}");
        SeveralInputsSeen again(file);
        QVERIFY(again.shown(u"0000000a"_s, nas));
        QVERIFY(!again.shown(u"0000000a"_s, key(u"https://192.0.2.11"_s).toUtf8()));
        QVERIFY(!again.shown(u"0000000b"_s, nas));
        QVERIFY(!again.shown(u"0000000a"_s, {}));
        again.note(u"0000000b"_s, nas);
        again.note(u"0000000a"_s, {});
        QCOMPARE(bytesOf(file), "{\"shown\":{\"0000000b\":\"" + mark + "\"},\"version\":1}");
        again.note(u"0000000b"_s, {});
        QCOMPARE(bytesOf(file), "{\"shown\":{},\"version\":1}"_ba);
        // Of settings that are no file: nothing.
        SeveralInputsSeen none{QString()};
        none.note(u"0000000a"_s, nas);
        QVERIFY(none.shown(u"0000000a"_s, nas));
        QVERIFY(!none.unread());
    }

    // A KVM's mark is of its address as the settings keep it (OwnKvm::address, KvmdDevice::Where::keptAs) and what it
    // is known by, and never of an address as Qt writes one: a fixed address has a fixed mark, whatever Qt this is
    // built with makes of the address, so that no mark kept is taken for none after an update of Qt (the outside
    // review of 0.2.1). Here Qt's writing of where the driver goes is another than the settings' (as a Qt that wrote a
    // path's slash, or a port everybody has, would write it). A driver of a KVM nobody keeps has no key.
    void aFixedAddressHasAFixedMark_data()
    {
        QTest::addColumn<QString>("goesTo");
        QTest::newRow("as Qt writes it today") << u"https://192.0.2.10"_s;
        QTest::newRow("with a path's slash") << u"https://192.0.2.10/"_s;
        QTest::newRow("with its port") << u"https://192.0.2.10:443"_s;
    }

    void aFixedAddressHasAFixedMark()
    {
        QFETCH(QString, goesTo);
        core::KvmdDevice::Where where;
        where.address = QUrl(goesTo);
        QVERIFY(core::KvmdDevice(where, QString()).keptKey().isEmpty());
        where.keptAs = u"https://192.0.2.10"_s;
        const QByteArray windows = core::KvmdDevice(where, QString()).keptKey();
        QCOMPARE(windows, "https://192.0.2.10 windows"_ba);
        QCOMPARE(SeveralInputsSeen::markOf(windows),
                 "cc80f94d8caf0ccaca9026e1a4f93bc6471a9f20980283f70ebf9788101000f6"_ba);
        where.knownByCertificate = true;
        where.certificate = QByteArray::fromHex("e623fcaada7fbf8bcc0ca3baade2d54084b24f6ab7b933794f2e4135519c0161"_ba);
        QCOMPARE(SeveralInputsSeen::markOf(core::KvmdDevice(where, QString()).keptKey()),
                 "f58866b0b2ef0da21b5a262cc4c719eccb45b6b7addbe0510354aba6b5be47ce"_ba);
        QCOMPARE(core::KvmdDevice::keyOf(where.keptAs, where.knownByCertificate, where.certificate),
                 core::KvmdDevice(where, QString()).keptKey());
    }

    // How long this program watched a KVM kept so say through its switch that it has none (the outside review of 0.2.1)
    // is kept with its mark and read back so: written at once where it is shorter than what was written (a count begun
    // anew), and where it has grown alone, once it has grown by writeGrownEveryMs since it was written, and at the end,
    // for what was not written yet. So what a crash leaves is never longer than what was watched.
    void theTimeWatchedIsKeptWithItsMarkAndWrittenAsItGrows()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.several-inputs"_s);
        const QByteArray nas = key(u"https://192.0.2.10"_s).toUtf8();
        const QByteArray mark = SeveralInputsSeen::markOf(nas);
        const QByteArray none = "{\"shown\":{\"0000000a\":\"" + mark + "\"},\"version\":1}";
        const auto watched = [&mark](const char* ms) {
            return "{\"noSwitch\":{\"0000000a\":" + QByteArray(ms) + "},\"shown\":{\"0000000a\":\"" + mark +
                   "\"},\"version\":1}";
        };
        const QString a = u"0000000a"_s;
        {
            SeveralInputsSeen kept(file, {}, 1000);
            kept.note(a, nas);
            QCOMPARE(bytesOf(file), none);
            kept.note(a, nas, 900);
            QCOMPARE(bytesOf(file), none);
            QCOMPARE(kept.watchedNoSwitch(a, nas), 900);
            kept.note(a, nas, 1000);
            QCOMPARE(bytesOf(file), watched("1000"));
            kept.note(a, nas, 1500);
            QCOMPARE(bytesOf(file), watched("1000"));
            QCOMPARE(SeveralInputsSeen(file).watchedNoSwitch(a, nas), 1000);
        }
        // ...and at the end, what was not written yet.
        QCOMPARE(bytesOf(file), watched("1500"));
        SeveralInputsSeen again(file, {}, 1000);
        QCOMPARE(again.watchedNoSwitch(a, nas), 1500);
        QCOMPARE(again.watchedNoSwitch(a, key(u"https://192.0.2.11"_s).toUtf8()), 0);
        // Shorter (it said otherwise than none, and it begins anew): at once.
        again.note(a, nas, 200);
        QCOMPARE(bytesOf(file), watched("200"));
        again.note(a, nas);
        QCOMPARE(bytesOf(file), none);
        // Taken off with its mark.
        again.note(a, nas, 5000);
        again.note(a, {});
        QCOMPARE(bytesOf(file), "{\"shown\":{},\"version\":1}"_ba);
    }

    // A later version's file (a whole `version` above this one's) is not read, and never written over. It is one this
    // run could not read (unread): the wall keeps each of its kvmd KVMs as one that may have several inputs then
    // (keepAsShown), here and nowhere else.
    void aFileOfAnotherVersionIsNeverWrittenOver()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.several-inputs"_s);
        const QByteArray nas = key(u"https://192.0.2.10"_s).toUtf8();
        const QByteArray later = "{\"version\": 2, \"shown\": {\"0000000a\": \"" + SeveralInputsSeen::markOf(nas) +
                                 "\"}, \"since\": {\"0000000a\": 1}}";
        QVERIFY(write(file, later));
        {
            SeveralInputsSeen kept(file);
            QVERIFY(kept.unread());
            QVERIFY(!kept.shown(u"0000000a"_s, nas));
            kept.keepAsShown({{u"0000000a"_s, nas}, {u"0000000c"_s, nas}});
            QVERIFY(kept.shown(u"0000000a"_s, nas));
            QVERIFY(kept.shown(u"0000000c"_s, nas));
            kept.note(u"0000000b"_s, nas);
            kept.note(u"0000000a"_s, nas, 5000);
            QCOMPARE(bytesOf(file), later);
            QVERIFY(kept.putAside().isEmpty());
        }
        QCOMPARE(bytesOf(file), later);
    }

    void aFileThatCannotBeReadIsPutAsideBeforeAnythingIsWritten_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        const QByteArray mark = SeveralInputsSeen::markOf("a");
        const QByteArray shown = "\"shown\": {\"0000000a\": \"" + mark + "\"}";
        QTest::newRow("no JSON") << "{\"version\": 1, \"shown\": {"_ba;
        QTest::newRow("a list") << "[1, 2]"_ba;
        QTest::newRow("no version") << "{\"shown\": {}}"_ba;
        QTest::newRow("a version in words") << "{\"version\": \"1\", \"shown\": {}}"_ba;
        // (No version ever was or will be one of these: no later version's, the outside review of 0.2.1.)
        QTest::newRow("version 0") << "{\"version\": 0, \"shown\": {}}"_ba;
        QTest::newRow("version -1") << "{\"version\": -1, \"shown\": {}}"_ba;
        QTest::newRow("version 1.5") << "{\"version\": 1.5, \"shown\": {}}"_ba;
        QTest::newRow("shown as a list") << "{\"version\": 1, \"shown\": []}"_ba;
        QTest::newRow("an id of another shape") << "{\"version\": 1, \"shown\": {\"0000000A\": \"" + mark + "\"}}";
        QTest::newRow("a mark of another shape") << "{\"version\": 1, \"shown\": {\"0000000a\": \"abc\"}}"_ba;
        QTest::newRow("a mark that is no text") << "{\"version\": 1, \"shown\": {\"0000000a\": 1}}"_ba;
        QTest::newRow("a time watched not in an object") << "{\"version\": 1, " + shown + ", \"noSwitch\": []}";
        QTest::newRow("a time watched of a KVM not kept")
            << "{\"version\": 1, \"shown\": {}, \"noSwitch\": {\"0000000a\": 1500}}"_ba;
        QTest::newRow("a time watched as two")
            << "{\"version\": 1, " + shown + ", \"noSwitch\": {\"0000000a\": [1, 2]}}";
        QTest::newRow("a time watched that is no whole number")
            << "{\"version\": 1, " + shown + ", \"noSwitch\": {\"0000000a\": 1.5}}";
        QTest::newRow("a time watched below none")
            << "{\"version\": 1, " + shown + ", \"noSwitch\": {\"0000000a\": -1}}";
        QTest::newRow("a time watched in words")
            << "{\"version\": 1, " + shown + ", \"noSwitch\": {\"0000000a\": \"1500\"}}";
        QTest::newRow("larger than it may be")
            << "{\"version\": 1, \"shown\": {}, \"x\": \"" + QByteArray(SeveralInputsSeen::mostBytes, 'x') + "\"}";
    }

    // One that cannot be read whole keeps nothing of it, is one this run could not read (unread: the wall keeps each
    // of its kvmd KVMs as one that may have several inputs), and is put aside, byte for byte, before anything is
    // written where it was (`.unreadable`, then `.unreadable-2`): what was in it is never lost.
    void aFileThatCannotBeReadIsPutAsideBeforeAnythingIsWritten()
    {
        QFETCH(QByteArray, bytes);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.several-inputs"_s);
        const QByteArray nas = key(u"https://192.0.2.10"_s).toUtf8();
        QVERIFY(write(file, bytes));
        {
            SeveralInputsSeen kept(file);
            QVERIFY(kept.kept().isEmpty());
            QVERIFY(kept.unread());
            QCOMPARE(bytesOf(file), bytes);
            kept.note(u"0000000a"_s, nas);
            QCOMPARE(kept.putAside(), file + u".unreadable"_s);
        }
        QCOMPARE(bytesOf(file + u".unreadable"_s), bytes);
        QVERIFY(SeveralInputsSeen(file).shown(u"0000000a"_s, nas));
        QVERIFY(!SeveralInputsSeen(file).unread());
        QVERIFY(write(file, bytes));
        SeveralInputsSeen again(file);
        again.keepAsShown({{u"0000000b"_s, nas}});
        QCOMPARE(bytesOf(file + u".unreadable-2"_s), bytes);
        QCOMPARE(bytesOf(file + u".unreadable"_s), bytes);
        QVERIFY(SeveralInputsSeen(file).shown(u"0000000b"_s, nas));
    }

    void onePutAsideWithNoneWrittenInItsPlaceIsUnread_data()
    {
        QTest::addColumn<QString>("aside");
        QTest::newRow(".unreadable") << u".unreadable"_s;
        QTest::newRow(".unreadable-3") << u".unreadable-3"_s;
    }

    // One put aside (`.unreadable`, `.unreadable-N`) where none was written in its place (the disk full as the new one
    // was written, or the power gone between the two): unread, as the one put aside was, never taken for one that
    // keeps nothing; and what this run keeps is written in its place, the one put aside left as it was. (Red before:
    // read as one that keeps nothing, every KVM taken as one that never showed several inputs: the outside review of
    // 0.2.1, 2.2.)
    void onePutAsideWithNoneWrittenInItsPlaceIsUnread()
    {
        QFETCH(QString, aside);
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.several-inputs"_s);
        const QByteArray nas = key(u"https://192.0.2.10"_s).toUtf8();
        const QByteArray damaged = "{\"version\": 1, \"shown\": {"_ba;
        QVERIFY(write(file + aside, damaged));
        {
            SeveralInputsSeen kept(file);
            QVERIFY(kept.unread());
            QVERIFY(kept.kept().isEmpty());
            kept.keepAsShown({{u"0000000a"_s, nas}});
            QVERIFY(kept.putAside().isEmpty());
        }
        QCOMPARE(bytesOf(file + aside), damaged);
        const SeveralInputsSeen again(file);
        QVERIFY(!again.unread());
        QVERIFY(again.shown(u"0000000a"_s, nas));
    }

    // What could not be written as it changed (the file held by another program for that moment) is written at the next
    // word of it, the same word among them, and not only at the end: a run that has no end (the power gone) leaves it
    // on disk once it could be written. So too a time watched that was counted anew. (Red before: a word of what was
    // kept already wrote nothing, and what a held file kept from being written waited for the end: the outside review
    // of 0.2.1, 2.13.)
    void whatCouldNotBeWrittenIsWrittenAtTheNextWordOfItTheSameOneAmongThem()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.several-inputs"_s);
        const QString id = u"0000000a"_s;
        const QByteArray nas = key(u"https://192.0.2.10"_s).toUtf8();
        const QByteArray was = "{\"shown\":{},\"version\":1}"_ba;
        QVERIFY(write(file, was));
        SeveralInputsSeen kept(file);
        QVERIFY(!kept.unread());
        {
            Held held(file);
            QVERIFY(held.isHeld());
            QTest::ignoreMessage(QtWarningMsg, "qKVM: which KVMs showed several inputs could not be written down");
            kept.note(id, nas);
        }
        QCOMPARE(bytesOf(file), was);
        kept.note(id, nas);
        // (As the next start reads it, this run still under way.)
        QVERIFY(SeveralInputsSeen(file).shown(id, nas));
        kept.note(id, nas, 600'000);
        QCOMPARE(SeveralInputsSeen(file).watchedNoSwitch(id, nas), 600'000);
        {
            Held held(file);
            QVERIFY(held.isHeld());
            QTest::ignoreMessage(QtWarningMsg, "qKVM: which KVMs showed several inputs could not be written down");
            kept.note(id, nas, 0);
        }
        QCOMPARE(SeveralInputsSeen(file).watchedNoSwitch(id, nas), 600'000);
        kept.note(id, nas, 0);
        QCOMPARE(SeveralInputsSeen(file).watchedNoSwitch(id, nas), 0);
        // And a KVM let go of, the same.
        {
            Held held(file);
            QVERIFY(held.isHeld());
            QTest::ignoreMessage(QtWarningMsg, "qKVM: which KVMs showed several inputs could not be written down");
            kept.note(id, {});
        }
        QVERIFY(SeveralInputsSeen(file).shown(id, nas));
        kept.note(id, {});
        QVERIFY(SeveralInputsSeen(file).kept().isEmpty());
    }

    // A file of as many KVMs as it may hold, none of them on the wall now (a wall kept there before, its KVMs taken off
    // by a version that passes the file by): read with a list of the wall's KVMs read whole, what is of no KVM of the
    // wall is let go of, and a KVM of the wall that shows several inputs is kept so. (Red before: none was let go of,
    // and a full file kept no new one, without a word: the outside review of 0.2.1, 2.14.)
    void aFullFileOfKvmsNoLongerOnTheWallKeepsTheWallsOwn()
    {
        const QTemporaryDir folder;
        const QString settingsFile = folder.filePath(u"settings.json"_s);
        const QString file = core::profile::severalInputsFile(settingsFile);
        MemorySecrets secrets;
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.stand->keepsLines = true;
        QString id;
        {
            core::Settings settings(settingsFile);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(kvm), u"secret"_s).value();
            QVERIFY(settled(wall, id).severalInputs);
        }
        const QByteArray its = key(kvm.stand->address()).toUtf8();
        QJsonObject shown;
        for (int number = 0; shown.size() < SeveralInputsSeen::mostKvms; ++number) {
            const QString other = u"%1"_s.arg(0xf0000000U + static_cast<unsigned>(number), 8, 16, QLatin1Char('0'));
            if (other != id) {
                shown.insert(other, QString::fromLatin1(SeveralInputsSeen::markOf(other.toUtf8())));
            }
        }
        QVERIFY(write(file, QJsonDocument(QJsonObject{{u"version"_s, 1}, {u"shown"_s, shown}}).toJson()));
        // (A full file is read whole, and is full: a program that took it for unreadable would put it aside and keep
        // the wall's KVMs as ones that may have several, which ends the same way as letting the rest go. The outside
        // re-check of 0.2.1, n2.10: so the file is looked at before and after for what it is.)
        {
            const SeveralInputsSeen full(file);
            QVERIFY(!full.unread());
            QCOMPARE(full.kept().size(), SeveralInputsSeen::mostKvms);
            QVERIFY(!full.shown(id, its));
        }
        {
            core::Settings settings(settingsFile);
            QVERIFY(settings.listReadWhole());
            LocalWall wall(settings, secrets, quick());
            QVERIFY(settled(wall, id).severalInputs);
            QVERIFY(lookedAgain(wall, id).severalInputs);
            const SeveralInputsSeen now(file);
            QVERIFY(!now.unread());
            QVERIFY(now.shown(id, its));
            QCOMPARE(now.kept().size(), 1);
        }
        QVERIFY(!QFile::exists(file + u".unreadable"_s));
    }

    // Where settings that could not be read at a start stand put aside beside the ones read (a replacement written
    // since), a list read whole is no proof that a KVM is on no card: those settings may be put back, and their cards
    // with them. What the record keeps of their KVMs stays, as their servers' setup notes do then (SetupOverrides::
    // prune). (Red before: let go of at the next start, and once those settings were put back, their KVMs had to show
    // their inputs anew: the outside re-check of 0.2.1, n2.5.)
    void whatTheRecordKeepsOfKvmsOfSettingsPutAsideStays()
    {
        const QTemporaryDir folder;
        const QString settingsFile = folder.filePath(u"settings.json"_s);
        const QString file = core::profile::severalInputsFile(settingsFile);
        MemorySecrets secrets;
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.stand->keepsLines = true;
        QString id;
        {
            core::Settings settings(settingsFile);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(kvm), u"secret"_s).value();
            QVERIFY(settled(wall, id).severalInputs);
        }
        const QByteArray its = key(kvm.stand->address()).toUtf8();
        QVERIFY(SeveralInputsSeen(file).shown(id, its));
        // A start that could not read its settings puts them aside, and writes others in their place, of no KVM.
        QVERIFY(write(settingsFile, "{"));
        {
            core::Settings started(settingsFile);
            QVERIFY(started.wasUnreadable());
            QVERIFY(started.putAsideWhatCouldNotBeRead().ok());
            QVERIFY(started.remember(core::Remembered{}).ok());
        }
        // The start after reads those whole, beside the ones put aside.
        {
            core::Settings settings(settingsFile);
            QVERIFY(settings.listReadWhole());
            QVERIFY(settings.keepsAsideWhatCouldNotBeRead());
            QVERIFY(settings.remembered().kvms.isEmpty());
            const LocalWall wall(settings, secrets, quick());
        }
        const SeveralInputsSeen now(file);
        QVERIFY(!now.unread());
        QVERIFY2(now.shown(id, its), "a KVM of the settings put aside was let go of");
    }

    // A file that cannot be read, where settings that could not be read stand put aside beside the ones read, is left
    // as it is, and nothing is written in its place in that run, as where the list was not read whole: a record of the
    // KVMs of these settings alone would have none of those of the settings put aside, which may be put back (the
    // outside review of 0.2.1, 2.2). (Red before: put aside, and a record written in its place of the KVMs added
    // since.)
    void aFileThatCannotBeReadIsLeftAsItIsWhereSettingsStandPutAside()
    {
        const QTemporaryDir folder;
        const QString settingsFile = folder.filePath(u"settings.json"_s);
        const QString file = core::profile::severalInputsFile(settingsFile);
        MemorySecrets secrets;
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.stand->keepsLines = true;
        {
            core::Settings settings(settingsFile);
            LocalWall wall(settings, secrets, quick());
            const QString id = wall.add(at(kvm), u"secret"_s).value();
            QVERIFY(settled(wall, id).severalInputs);
        }
        const QByteArray damaged = "{\"version\": 1, \"shown\": {"_ba;
        QVERIFY(write(file, damaged));
        // A start that could not read its settings puts them aside, and writes others in their place.
        QVERIFY(write(settingsFile, "{"));
        {
            core::Settings started(settingsFile);
            QVERIFY(started.wasUnreadable());
            QVERIFY(started.putAsideWhatCouldNotBeRead().ok());
            QVERIFY(started.remember(core::Remembered{}).ok());
        }
        MadeUpKvm another;
        another.ports = {true, true};
        another.stand->keepsLines = true;
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression(u"each of the wall's 0 PiKVM or GL.iNet KVMs is taken for one that may "
                                                "have several inputs"_s));
        {
            core::Settings settings(settingsFile);
            QVERIFY(settings.listReadWhole());
            QVERIFY(settings.keepsAsideWhatCouldNotBeRead());
            LocalWall wall(settings, secrets, quick());
            const QString added = wall.add(at(another), u"secret"_s).value();
            QVERIFY(settled(wall, added).severalInputs);
        }
        QCOMPARE(bytesOf(file), damaged);
        QVERIFY(!QFile::exists(file + u".unreadable"_s));
        QVERIFY(SeveralInputsSeen(file).unread());
    }

    // What could not be written, a KVM let go of among it, is written again by the wall's own tidying, with no other
    // word of the record to come: a run that has no end (the power gone) leaves it on disk once it could be written
    // (the outside review of 0.2.1, 2.13). (Red before: it waited for a word of the record, or the run's end.)
    void whatCouldNotBeWrittenIsWrittenAgainByTheWallWithNoWordOfItToCome()
    {
        const QTemporaryDir folder;
        const QString settingsFile = folder.filePath(u"settings.json"_s);
        const QString file = core::profile::severalInputsFile(settingsFile);
        // (Alone: writeAgain says nothing, and nothing is written, while the last writing held.)
        {
            const QString other = folder.filePath(u"alone.several-inputs"_s);
            const QByteArray nas = key(u"https://192.0.2.10"_s).toUtf8();
            const QByteArray was = "{\"shown\":{},\"version\":1}"_ba;
            QVERIFY(write(other, was));
            SeveralInputsSeen kept(other);
            kept.writeAgain();
            QCOMPARE(bytesOf(other), was);
            {
                Held held(other);
                QVERIFY(held.isHeld());
                QTest::ignoreMessage(QtWarningMsg, "qKVM: which KVMs showed several inputs could not be written down");
                kept.note(u"0000000a"_s, nas);
                kept.writeAgain(); // (held still: tried, said no more)
            }
            QCOMPARE(bytesOf(other), was);
            kept.writeAgain();
            QVERIFY(SeveralInputsSeen(other).shown(u"0000000a"_s, nas));
        }
        MemorySecrets secrets;
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.stand->keepsLines = true;
        // (A second KVM that showed several inputs stays on the wall: the retry is held to keep what is kept of it, not
        // only to write a file where nothing is left to keep. The second re-check of the outside review of 0.2.1, r2.6:
        // a retry that deleted the file, wrote what cannot be read, or dropped every KVM's mark passed.)
        MadeUpKvm other;
        other.ports = {true, true};
        other.stand->keepsLines = true;
        core::Settings settings(settingsFile);
        LocalWall::Own own;
        own.tidyEveryMs = 100;
        LocalWall wall(settings, secrets, quick(), own);
        const QString id = wall.add(at(kvm), u"secret"_s).value();
        QVERIFY(settled(wall, id).severalInputs);
        const QString otherId = wall.add(at(other), u"secret"_s).value();
        QVERIFY(settled(wall, otherId).severalInputs);
        const QByteArray otherKey = key(other.stand->address()).toUtf8();
        QTRY_VERIFY_WITH_TIMEOUT(SeveralInputsSeen(file).shown(id, key(kvm.stand->address()).toUtf8()) &&
                                     SeveralInputsSeen(file).shown(otherId, otherKey),
                                 20000);
        {
            Held held(file);
            QVERIFY(held.isHeld());
            QTest::ignoreMessage(QtWarningMsg, "qKVM: which KVMs showed several inputs could not be written down");
            QVERIFY(wall.remove(id).ok());
            QTest::qWait(400); // (tidied meanwhile, the file still held)
        }
        // The file is there and reads, holds the mark of the KVM that stays exactly as it was, and none of the one that
        // went.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const SeveralInputsSeen now(file);
                return QFile::exists(file) && !now.unread() && now.kept().size() == 1 && now.shown(otherId, otherKey);
            }(),
            20000);
    }

    // Where the list of the wall's KVMs was not read whole at a start (one of its entries a later version's, or one
    // dropped), a file that cannot be read is left as it is, nothing written in its place in that run: what the wall
    // could not read may be read again later, and its KVMs are then kept as ones that may have several inputs, as this
    // start keeps its own. (Red before: put aside, and a file written in its place of the KVMs that were read alone:
    // the outside review of 0.2.1, 2.2.)
    void aFileThatCannotBeReadIsLeftAsItIsWhereTheWallWasNotReadWhole()
    {
        const QTemporaryDir folder;
        const QString settingsFile = folder.filePath(u"settings.json"_s);
        const QString file = core::profile::severalInputsFile(settingsFile);
        MemorySecrets secrets;
        MadeUpKvm kvm; // (its switch says it has none)
        kvm.stand->keepsLines = true;
        QString id;
        {
            core::Settings settings(settingsFile);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(kvm), u"secret"_s).value();
            QVERIFY(!settled(wall, id).severalInputs);
        }
        // An entry dropped in the reading: the same id twice.
        QFile settingsBytes(settingsFile);
        QVERIFY(settingsBytes.open(QIODevice::ReadOnly));
        QJsonObject settingsSaid = QJsonDocument::fromJson(settingsBytes.readAll()).object();
        settingsBytes.close();
        QJsonArray kvms = settingsSaid[u"kvms"_s].toArray();
        kvms.append(kvms.first());
        settingsSaid[u"kvms"_s] = kvms;
        QVERIFY(write(settingsFile, QJsonDocument(settingsSaid).toJson()));
        const QByteArray damaged = "{\"version\": 1, \"shown\": {"_ba;
        QVERIFY(write(file, damaged));
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression(u"each of the wall's 1 PiKVM or GL.iNet KVMs is taken for one that may "
                                                "have several inputs"_s));
        {
            core::Settings settings(settingsFile);
            QVERIFY(!settings.listReadWhole());
            LocalWall wall(settings, secrets, quick());
            QVERIFY(settled(wall, id).severalInputs);
            QCOMPARE(said(doneBy(wall, id, core::Action::press(u"ShiftLeft"_s))), sentAsForOne());
            QVERIFY(kvm.did.isEmpty());
        }
        QCOMPARE(bytesOf(file), damaged);
        QVERIFY(!QFile::exists(file + u".unreadable"_s));
        QVERIFY(SeveralInputsSeen(file).unread());
    }

    // One that is there and held by another program at the start (as one that looks for viruses holds a file for a
    // moment) is tried again, as the settings are (Settings::Patience), and read once it is let go of. (Before: taken
    // for one that keeps nothing, at once: the outside review of 0.2.1.)
    void oneHeldForAMomentAtTheStartIsReadAfterAll()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.several-inputs"_s);
        const QByteArray nas = key(u"https://192.0.2.10"_s).toUtf8();
        QVERIFY(write(file, "{\"shown\":{\"0000000a\":\"" + SeveralInputsSeen::markOf(nas) + "\"},\"version\":1}"));
        Held held(file);
        QVERIFY(held.isHeld());
        // (Let go of by another thread while this one tries: the settings' patience is two seconds.)
        std::thread letGo([&held] {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            held.letGo();
        });
        const SeveralInputsSeen kept(file);
        letGo.join();
        QVERIFY(kept.shown(u"0000000a"_s, nas));
    }

    // One that is held still once those tries are over is not written over in this run, whatever this run notes, and
    // is one this run could not read (unread): never taken for one that keeps nothing, as this case said before (the
    // outside review of 0.2.1). What the wall keeps meanwhile is kept in memory alone.
    void oneThatIsThereAndHeldIsNotWrittenOver()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.several-inputs"_s);
        const QByteArray nas = key(u"https://192.0.2.10"_s).toUtf8();
        const QByteArray was = "{\"shown\":{\"0000000a\":\"" + SeveralInputsSeen::markOf(nas) + "\"},\"version\":1}";
        QVERIFY(write(file, was));
        Held held(file);
        QVERIFY(held.isHeld());
        {
            SeveralInputsSeen kept(file, core::Settings::Patience{3, 10});
            held.letGo();
            QVERIFY(kept.unread());
            kept.keepAsShown({{u"0000000a"_s, nas}});
            QVERIFY(kept.shown(u"0000000a"_s, nas));
            kept.note(u"0000000b"_s, nas);
            kept.note(u"0000000a"_s, {});
            QCOMPARE(bytesOf(file), was);
        }
        QCOMPARE(bytesOf(file), was);
        QVERIFY(SeveralInputsSeen(file).shown(u"0000000a"_s, nas));
    }

    // ...and so is one that cannot be opened at all (here a folder of its name).
    void oneThatIsThereAndCannotBeOpenedIsNotWrittenOver()
    {
        const QTemporaryDir folder;
        const QString file = folder.filePath(u"settings.json.several-inputs"_s);
        QVERIFY(QDir(folder.path()).mkdir(u"settings.json.several-inputs"_s));
        SeveralInputsSeen kept(file);
        QVERIFY(kept.unread());
        kept.note(u"0000000a"_s, "a");
        QVERIFY(QFileInfo(file).isDir());
        QVERIFY(kept.putAside().isEmpty());
    }

    // The review's case: a KVM showed several inputs, the program ended, and at its next start the KVM's switch says
    // the same as none, as it does while it comes up. What names no input is refused at once, nothing asked or sent,
    // and the KVM says it has several. (Before: they went to the computer on screen.) A KVM at another address since is
    // kept as nothing of it, then and at the next start, where it is there and is sent what names no input. (The
    // outside review of 0.2.1, 2.16: the other KVM was gone by the last start, so that its card said "not several"
    // offline, and that start was held to nothing.)
    void aKvmThatShowedSeveralInputsIsKeptSoAcrossAStart()
    {
        const QTemporaryDir folder;
        const QString settingsFile = folder.filePath(u"settings.json"_s);
        MemorySecrets secrets;
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.stand->keepsLines = true;
        QString id;
        {
            core::Settings settings(settingsFile);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(kvm), u"secret"_s).value();
            QVERIFY(settled(wall, id).severalInputs);
        }
        QVERIFY(SeveralInputsSeen(core::profile::severalInputsFile(settingsFile))
                    .shown(id, key(kvm.stand->address()).toUtf8()));
        // The next start, its switch coming up: kvmd's word that it has none.
        kvm.ports.clear();
        MadeUpKvm other; // (of one input: its switch says it has none)
        other.stand->keepsLines = true;
        {
            core::Settings settings(settingsFile);
            LocalWall wall(settings, secrets, quick());
            QVERIFY(settled(wall, id).severalInputs);
            QTest::qWait(500); // (a look an asking began is over)
            const int read = kvm.asked("/api/switch");
            for (const core::Action& one :
                 {core::Action::press(u"ControlLeft,AltLeft,Delete"_s), core::Action::type(u"shutdown now"_s, true),
                  core::Action::plain(u"ctrl_alt_del"_s)}) {
                QCOMPARE(said(doneBy(wall, id, one)), sentAsForOne());
            }
            QVERIFY(kvm.did.isEmpty());
            QCOMPARE(kvm.asked("/api/switch"), read);
            // Moved to another KVM, of one input, under this build: taken as nothing of the one before, then and at the
            // next start.
            OwnKvm moved = wall.kvms().constFirst();
            moved.address = other.stand->address();
            QVERIFY(wall.change(id, moved, u"secret"_s).ok());
            QVERIFY(!settled(wall, id).severalInputs);
            QCOMPARE(said(doneBy(wall, id, core::Action::press(u"ShiftLeft"_s))), u"(done)"_s);
            QCOMPARE(other.did, QList<QByteArray>{"keys ShiftLeft"_ba});
        }
        core::Settings settings(settingsFile);
        LocalWall wall(settings, secrets, quick());
        const core::Status there = settled(wall, id);
        QCOMPARE(there.state, u"online"_s);
        QVERIFY(!there.severalInputs);
        QCOMPARE(said(doneBy(wall, id, core::Action::press(u"ShiftLeft"_s))), u"(done)"_s);
        QCOMPARE(other.did, (QList<QByteArray>{"keys ShiftLeft"_ba, "keys ShiftLeft"_ba}));
        QVERIFY(kvm.did.isEmpty());
    }

    // The seventh re-check of the outside review of 0.2.1, x2.3: a KVM never seen with several inputs, whose first
    // read of its switch is out when its password is edited: the driver that is let go of sees the several, late, and
    // that is kept for the card (what the next start finds, and what the driver made in its place has): where the KVM
    // then restarts and its switch says that it has none, what names no input is refused, and nothing goes to the
    // computer on screen. The driver let go of is alive until its read is in, as it is in the turn of the loop it is
    // let go of in: this case turns the loop with nothing that delivers its deletion. (Planted: the wall detaching
    // the driver, red at the mark.)
    void aKvmWhoseFirstSwitchReplyListsSeveralInputsAfterItsPasswordWasEditedIsKeptAsOneOfSeveral()
    {
        const QTemporaryDir folder;
        const QString settingsFile = folder.filePath(u"settings.json"_s);
        const QString file = core::profile::severalInputsFile(settingsFile);
        MemorySecrets secrets;
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.stand->keepsLines = true;
        const auto gate = std::make_shared<std::atomic<bool>>(true);
        core::testing::Answered held =
            core::testing::good({{u"model"_s, QJsonObject{{u"ports"_s, QJsonArray{QJsonObject{}, QJsonObject{}}}}},
                                 {u"summary"_s, QJsonObject{{u"active_port"_s, 0}}},
                                 {u"video"_s, QJsonObject{{u"links"_s, QJsonArray{true, true}}}}});
        held.held = gate;
        kvm.instead["/api/switch"_ba] = held;
        core::KvmdDevice::Pace pace = quick();
        pace.quietMs = 60'000; // (room for an answer that is held)
        pace.transferMs = 60'000;
        core::Settings settings(settingsFile);
        LocalWall wall(settings, secrets, pace);
        const QString id = wall.add(at(kvm), u"secret"_s).value();
        // Turns the loop, and nothing else: whatever was let go of stays alive (QTest's waits and the tests' own turns
        // deliver the deletion of what was).
        const auto turn = [](const std::function<bool()>& done) {
            QElapsedTimer took;
            took.start();
            while (!done() && took.elapsed() < 60'000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                QThread::msleep(2);
            }
            return done();
        };
        // Its first look, begun by an asking that nobody waits for: its read of its switch is out, held.
        wall.askStatus([](const base::Result<QHash<QString, core::Status>>&) {});
        QVERIFY2(turn([&] { return kvm.asked("/api/switch") >= 1; }), "its first read of the switch was never asked");
        // Its password is edited meanwhile: the driver is made anew, and the one before is let go of.
        kvm.password = u"another"_s;
        QVERIFY(wall.change(id, wall.kvms().constFirst(), u"another"_s).ok());
        gate->store(false);
        const QByteArray its = key(kvm.stand->address()).toUtf8();
        QVERIFY2(turn([&] { return SeveralInputsSeen(file).shown(id, its); }),
                 "what the driver let go of saw late was not kept for the card");
        // The KVM restarts: its switch says it has none, as it does while it comes up.
        kvm.instead["/api/switch"_ba] = core::testing::refusal(503, u"UnavailableError"_s);
        QCOMPARE(said(doneBy(wall, id, core::Action::press(u"ShiftLeft"_s))), sentAsForOne());
        QVERIFY2(kvm.did.isEmpty(), kvm.did.join(", ").constData());
    }

    // Let go of (its switch said it has none for the while that takes), or taken off the wall: kept so no longer.
    void aKvmLetGoOfOrTakenOffTheWallIsKeptSoNoLonger()
    {
        const QTemporaryDir folder;
        const QString settingsFile = folder.filePath(u"settings.json"_s);
        const QString file = core::profile::severalInputsFile(settingsFile);
        MemorySecrets secrets;
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.stand->keepsLines = true;
        core::KvmdDevice::Pace pace = quick();
        pace.noSwitchLetsGoMs = 1500;
        pace.letGoWatchedMs = 60'000;
        core::Settings settings(settingsFile);
        LocalWall wall(settings, secrets, pace);
        const QString id = wall.add(at(kvm), u"secret"_s).value();
        QVERIFY(settled(wall, id).severalInputs);
        const QByteArray its = key(kvm.stand->address()).toUtf8();
        QVERIFY(SeveralInputsSeen(file).shown(id, its));
        kvm.ports.clear();
        QVERIFY(QTest::qWaitFor([&] { return !lookedAgain(wall, id).severalInputs; }, 15'000));
        QVERIFY(!SeveralInputsSeen(file).shown(id, its));
        QVERIFY(SeveralInputsSeen(file).kept().isEmpty());
        // Several again, and taken off the wall.
        kvm.ports = {true, true};
        QVERIFY(QTest::qWaitFor([&] { return lookedAgain(wall, id).severalInputs; }, 15'000));
        QVERIFY(SeveralInputsSeen(file).shown(id, its));
        QVERIFY(wall.remove(id).ok());
        QVERIFY(SeveralInputsSeen(file).kept().isEmpty());
    }

    void aFileThatCannotBeReadKeepsEachKvmOfTheWallAsOneThatMayHaveSeveralInputs_data()
    {
        QTest::addColumn<QByteArray>("bytes"); // none: held by another program through the start
        QTest::addColumn<bool>("putAside");
        QTest::newRow("damaged") << "{\"version\": 1, \"shown\": {"_ba << true;
        QTest::newRow("of version 0") << "{\"version\": 0, \"shown\": {}}"_ba << true;
        QTest::newRow("a later version's") << "{\"version\": 2, \"shown\": {}}"_ba << false;
        QTest::newRow("held at the start") << QByteArray() << false;
    }

    // Where the file cannot be read at a start (damaged, a later version's, held past the settings' patience), none of
    // the wall's kvmd KVMs is taken for one of a single input: each is one that may have several from its first
    // driver on, what names no input is refused for it, nothing asked or sent, and the log says so. (Before: each was
    // taken for one that never showed several: the outside review of 0.2.1.) What was there is not lost.
    void aFileThatCannotBeReadKeepsEachKvmOfTheWallAsOneThatMayHaveSeveralInputs()
    {
        QFETCH(QByteArray, bytes);
        QFETCH(bool, putAside);
        const QTemporaryDir folder;
        const QString settingsFile = folder.filePath(u"settings.json"_s);
        const QString file = core::profile::severalInputsFile(settingsFile);
        MemorySecrets secrets;
        MadeUpKvm kvm; // (its switch says it has none)
        kvm.stand->keepsLines = true;
        QString id;
        {
            core::Settings settings(settingsFile);
            LocalWall wall(settings, secrets, quick());
            id = wall.add(at(kvm), u"secret"_s).value();
            QVERIFY(!settled(wall, id).severalInputs);
        }
        const QByteArray was = bytes.isEmpty() ? "{\"shown\":{},\"version\":1}"_ba : bytes;
        QVERIFY(write(file, was));
        Held held(file);
        if (!bytes.isEmpty()) {
            held.letGo();
        }
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression(u"each of the wall's 1 PiKVM or GL.iNet KVMs is taken for one that may "
                                                "have several inputs"_s));
        {
            core::Settings settings(settingsFile);
            LocalWall wall(settings, secrets, quick());
            held.letGo();
            QVERIFY(settled(wall, id).severalInputs);
            for (const core::Action& one :
                 {core::Action::press(u"ControlLeft,AltLeft,Delete"_s), core::Action::type(u"shutdown now"_s, true),
                  core::Action::plain(u"ctrl_alt_del"_s)}) {
                QCOMPARE(said(doneBy(wall, id, one)), sentAsForOne());
            }
            QVERIFY(kvm.did.isEmpty());
        }
        if (putAside) {
            QCOMPARE(bytesOf(file + u".unreadable"_s), was);
            QVERIFY(SeveralInputsSeen(file).shown(id, key(kvm.stand->address()).toUtf8()));
        } else {
            QCOMPARE(bytesOf(file), was);
        }
    }

    // The ten minutes that let a KVM that showed several inputs go add up over the starts of the program: what this
    // program watched of its switch saying it has none, in each run, the time between runs not counted (the outside
    // review of 0.2.1: they began again at every start, and a KVM used in short runs was never let go of). The
    // review's person, three runs of four minutes hours apart, by the drivers' clock, which is the case's: a look every
    // half minute of it, and hours between the runs. It is let go of in the third, before that run alone has watched
    // for the ten minutes, and then keys as for a KVM of one input go.
    void watchingThatAddsUpToTheWhileLetsAKvmGoHoweverItIsSplitOverStarts()
    {
        const QTemporaryDir folder;
        const QString settingsFile = folder.filePath(u"settings.json"_s);
        const QString file = core::profile::severalInputsFile(settingsFile);
        MemorySecrets secrets;
        MadeUpKvm kvm;
        kvm.stand->keepsLines = true;
        const auto clockMs = std::make_shared<qint64>(1'000'000);
        core::KvmdDevice::Pace pace = quick();
        pace.clockBy = [clockMs] { return *clockMs; };
        const QByteArray its = key(kvm.stand->address()).toUtf8();
        QString id;
        for (int run = 1; run <= 2; ++run) {
            core::Settings settings(settingsFile);
            LocalWall wall(settings, secrets, pace);
            id = hearsNoSwitch(wall, kvm, id);
            QVERIFY(!id.isEmpty());
            QElapsedTimer since; // (against a hang alone)
            since.start();
            while (SeveralInputsSeen(file).watchedNoSwitch(id, its) < run * qint64{240'000}) {
                QVERIFY(!letGoOnceWatchedOn(wall, id, file, *clockMs, 30'000));
                QVERIFY2(since.elapsed() < 40'000, "what was watched never came to four minutes: it hung");
            }
            *clockMs += 7'200'000;
        }
        // (Four minutes twice: the two hours between the runs are in neither. A look that came too late for its step
        // has the next one count a minute at once.)
        const qint64 watched = SeveralInputsSeen(file).watchedNoSwitch(id, its);
        QVERIFY2(watched >= 480'000 && watched < 480'000 + 60'000, qPrintable(u"watched: %1 ms"_s.arg(watched)));
        core::Settings settings(settingsFile);
        LocalWall wall(settings, secrets, pace);
        QVERIFY(settled(wall, id).severalInputs);
        bool letGo = false;
        for (qint64 from = *clockMs; !letGo && *clockMs - from < 540'000;) {
            letGo = letGoOnceWatchedOn(wall, id, file, *clockMs, 30'000);
        }
        QVERIFY2(letGo, "not let go of within what was left of the while");
        QCOMPARE(said(doneBy(wall, id, core::Action::press(u"ShiftLeft"_s))), u"(done)"_s);
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ShiftLeft"_ba});
    }

    void aSwitchPutBackWhileTheProgramIsShutIsNotLetGoOfWhileItStarts_data()
    {
        QTest::addColumn<int>("watchedMs");
        QTest::newRow("nine tenths of the while watched") << 7500;
        QTest::newRow("all of it watched") << 9000;
    }

    // ...but where its switch was put back while the program was shut, it starts as the program starts, and says the
    // same as none for a moment: however much was watched before, it is not let go of while the stretch of reads under
    // way is shorter than it must be (a switch that starts lists its inputs within a minute), and its listing ends all
    // that was watched. Here 8 s let it go, 9 s or 7.5 s of them watched in a run before, the stretch must be of all
    // 8 s, and the switch that starts says it has none at two looks, then lists its inputs. (A plain sum let it go at
    // its first look.)
    void aSwitchPutBackWhileTheProgramIsShutIsNotLetGoOfWhileItStarts()
    {
        QFETCH(int, watchedMs);
        const QTemporaryDir folder;
        const QString settingsFile = folder.filePath(u"settings.json"_s);
        const QString file = core::profile::severalInputsFile(settingsFile);
        MemorySecrets secrets;
        MadeUpKvm kvm;
        kvm.stand->keepsLines = true;
        core::KvmdDevice::Pace pace = quick();
        pace.noSwitchLetsGoMs = 8000;
        pace.noSwitchGapMs = 4000;
        pace.letGoWatchedMs = 60'000;
        const QString id = aRunThatHearsNoSwitch(settingsFile, secrets, kvm, pace, {});
        QVERIFY(!id.isEmpty());
        const QByteArray its = key(kvm.stand->address()).toUtf8();
        SeveralInputsSeen(file).note(id, its, watchedMs);
        QCOMPARE(SeveralInputsSeen(file).watchedNoSwitch(id, its), watchedMs);
        core::Settings settings(settingsFile);
        LocalWall wall(settings, secrets, pace);
        QVERIFY(settled(wall, id).severalInputs);
        QVERIFY(lookedAgain(wall, id).severalInputs);
        QVERIFY(lookedAgain(wall, id).severalInputs);
        QCOMPARE(said(doneBy(wall, id, core::Action::press(u"ShiftLeft"_s))), sentAsForOne());
        kvm.ports = {true, true};
        QCOMPARE(lookedAgain(wall, id).ports.size(), 2);
        QVERIFY(QTest::qWaitFor([&] { return SeveralInputsSeen(file).watchedNoSwitch(id, its) == 0; }, 5000));
        QVERIFY(SeveralInputsSeen(file).shown(id, its));
        QVERIFY(kvm.did.isEmpty());
    }

    // The time watched adds up over a break in a run too (two reads further apart than the gap: what was not watched is
    // neither counted nor an end), and lets go only once the stretch under way has itself lasted as long as it must.
    // By the driver's clock, the case's (Pace::clockBy): 3 s let go, a gap of 1 s, a stretch of 1 s.
    void theTimeWatchedAddsUpOverABreakAndAStretchLongEnoughLetsGo()
    {
        MadeUpKvm kvm; // (its switch says it has none)
        kvm.stand->keepsLines = true;
        const auto clockMs = std::make_shared<qint64>(1'000'000);
        core::KvmdDevice::Pace pace = quick();
        pace.clockBy = [clockMs] { return *clockMs; };
        pace.noSwitchLetsGoMs = 3000;
        pace.noSwitchGapMs = 1000;
        pace.noSwitchStretchMs = 1000;
        pace.letGoWatchedMs = 60'000;
        core::KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const auto kept = std::make_shared<core::KvmdKept>();
        kept->shownSeveralBy = device.keptKey();
        device.keepWith(kept);
        const auto severalAt = [&](qint64 ms) {
            *clockMs = ms;
            return lookedAt(device).severalInputs;
        };
        for (qint64 at = 1'000'000; at <= 1'002'000; at += 500) {
            QVERIFY(severalAt(at));
        }
        QCOMPARE(kept->noSwitchWatchedNow(), 2000);
        // Not looked at for ten seconds (a break): neither counted nor an end.
        QVERIFY(severalAt(1'012'000));
        QCOMPARE(kept->noSwitchWatchedNow(), 2000);
        QVERIFY(severalAt(1'012'500));
        QCOMPARE(kept->noSwitchWatchedNow(), 2500);
        QVERIFY(!severalAt(1'013'000));
        QCOMPARE(kept->noSwitchWatchedNow(), 0);
        QVERIFY(kept->shownSeveralBy.isEmpty());
    }

    void aSwitchThatStartsForOverAMinuteIsNotLetGoOf_data()
    {
        QTest::addColumn<int>("listsAtMs"); // its inputs, after the first read; none: never
        QTest::newRow("lists its inputs after 61 s") << 61'000;
        QTest::newRow("lists its inputs after 119 s") << 119'000;
        QTest::newRow("says it has none for two minutes") << -1;
    }

    // The stretch under way must be of two minutes (Pace as it is, read every ten seconds or less by the case's clock),
    // though reads a minute apart are one stretch still: a switch that starts says the same as none for seconds to a
    // minute, and one that takes a little longer, put back while the program was shut, ten minutes and more watched
    // before, is not let go of meanwhile (the outside review of 0.2.1: the stretch was of a minute, with no room over
    // what a switch takes; keys as for one input then went to whichever computer it showed). One that says it has none
    // for the two minutes is let go of, as it was.
    void aSwitchThatStartsForOverAMinuteIsNotLetGoOf()
    {
        QFETCH(int, listsAtMs);
        MadeUpKvm kvm; // (its switch says it has none)
        kvm.stand->keepsLines = true;
        const auto clockMs = std::make_shared<qint64>(1'000'000);
        core::KvmdDevice::Pace pace = quick();
        pace.clockBy = [clockMs] { return *clockMs; };
        core::KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const auto kept = std::make_shared<core::KvmdKept>();
        kept->shownSeveralBy = device.keptKey();
        kept->noSwitchWatched = 900'000;
        device.keepWith(kept);
        const auto severalAt = [&](qint64 ms) {
            *clockMs = 1'000'000 + ms;
            return lookedAt(device).severalInputs;
        };
        const int none = listsAtMs < 0 ? 120'000 : listsAtMs;
        for (int at = 0; at < none; at += 10'000) {
            QVERIFY2(severalAt(at), qPrintable(u"let go of %1 s into the stretch"_s.arg(at / 1000)));
        }
        QVERIFY2(severalAt(none - 1), "let go of a moment before that");
        if (listsAtMs < 0) {
            QVERIFY(!severalAt(none));
            return;
        }
        kvm.ports = {true, true};
        QVERIFY(severalAt(none));
        QCOMPARE(kept->noSwitchWatchedNow(), 0);
        QVERIFY(!kept->shownSeveralBy.isEmpty());
    }

    void readsAMinuteApartAreOneStretchStill_data()
    {
        QTest::addColumn<int>("apartMs");
        QTest::addColumn<bool>("letGo");
        QTest::newRow("a minute") << 60'000 << true;
        QTest::newRow("over a minute") << 61'000 << false;
    }

    // ...and the gap between two reads that ends a stretch is a minute as it was.
    void readsAMinuteApartAreOneStretchStill()
    {
        QFETCH(int, apartMs);
        QFETCH(bool, letGo);
        MadeUpKvm kvm; // (its switch says it has none)
        kvm.stand->keepsLines = true;
        const auto clockMs = std::make_shared<qint64>(1'000'000);
        core::KvmdDevice::Pace pace = quick();
        pace.clockBy = [clockMs] { return *clockMs; };
        core::KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const auto kept = std::make_shared<core::KvmdKept>();
        kept->shownSeveralBy = device.keptKey();
        kept->noSwitchWatched = 900'000;
        device.keepWith(kept);
        QVERIFY(lookedAt(device).severalInputs);
        *clockMs += apartMs;
        QVERIFY(lookedAt(device).severalInputs);
        *clockMs += 60'000;
        QCOMPARE(lookedAt(device).severalInputs, !letGo);
    }

    void whatWasWatchedBeforeLetsGoOnlyOnceTheStretchUnderWayIsLongEnough_data()
    {
        QTest::addColumn<bool>("listsItsInputs");
        QTest::newRow("its switch says none for the stretch") << false;
        QTest::newRow("its switch lists its inputs within it") << true;
    }

    // Of a KVM whose switch was watched saying it has none for longer than the while that lets it go, in a run before
    // (KvmdKept::noSwitchWatched, as the wall hands it at a start): not let go at its first read, nor until the
    // stretch under way has lasted as long as it must; and where its switch lists its inputs meanwhile, all that was
    // watched is ended. By the case's clock, 3 s let go, a gap of 1 s, a stretch of 1 s.
    void whatWasWatchedBeforeLetsGoOnlyOnceTheStretchUnderWayIsLongEnough()
    {
        QFETCH(bool, listsItsInputs);
        MadeUpKvm kvm; // (its switch says it has none)
        kvm.stand->keepsLines = true;
        const auto clockMs = std::make_shared<qint64>(1'000'000);
        core::KvmdDevice::Pace pace = quick();
        pace.clockBy = [clockMs] { return *clockMs; };
        pace.noSwitchLetsGoMs = 3000;
        pace.noSwitchGapMs = 1000;
        pace.noSwitchStretchMs = 1000;
        pace.letGoWatchedMs = 60'000;
        core::KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const auto kept = std::make_shared<core::KvmdKept>();
        kept->shownSeveralBy = device.keptKey();
        kept->noSwitchWatched = 10'000;
        device.keepWith(kept);
        const auto severalAt = [&](qint64 ms) {
            *clockMs = ms;
            return lookedAt(device).severalInputs;
        };
        QVERIFY(severalAt(1'000'000));
        QVERIFY(severalAt(1'000'500));
        if (listsItsInputs) {
            kvm.ports = {true, true};
            QVERIFY(severalAt(1'000'900));
            QCOMPARE(kept->noSwitchWatchedNow(), 0);
            kvm.ports.clear();
            QVERIFY(severalAt(1'001'000));
            QVERIFY(severalAt(1'002'000));
            QCOMPARE(kept->noSwitchWatchedNow(), 1000);
        } else {
            QVERIFY(!severalAt(1'001'000));
        }
    }

    void aDriverMadeAnewGoesOnWithWhatTheOneBeforeWatched_data()
    {
        QTest::addColumn<qint64>("heardAgoMs");
        QTest::addColumn<bool>("goneAtHalfASecond");
        QTest::newRow("its last read within the gap") << qint64{500} << true;
        QTest::newRow("its last read further back than the gap") << qint64{1500} << false;
    }

    // A driver made anew in a run goes on with the stretch of the one before it (KvmdKept::noSwitchStretch, by the
    // drivers' shared clock), where its first read comes within the gap of that stretch's last; else that stretch is
    // counted, and a new one begins. By the case's clock: 3 s let go, a gap of 1 s, the stretch before it begun 2.5 s
    // ago.
    void aDriverMadeAnewGoesOnWithWhatTheOneBeforeWatched()
    {
        QFETCH(qint64, heardAgoMs);
        QFETCH(bool, goneAtHalfASecond);
        MadeUpKvm kvm; // (its switch says it has none)
        kvm.stand->keepsLines = true;
        const auto clockMs = std::make_shared<qint64>(1'000'000);
        core::KvmdDevice::Pace pace = quick();
        pace.clockBy = [clockMs] { return *clockMs; };
        pace.noSwitchLetsGoMs = 3000;
        pace.noSwitchGapMs = 1000;
        pace.noSwitchStretchMs = 1000;
        pace.letGoWatchedMs = 60'000;
        core::KvmdDevice device(kvm.where(), u"secret"_s, pace);
        const auto kept = std::make_shared<core::KvmdKept>();
        kept->shownSeveralBy = device.keptKey();
        kept->noSwitchStretch = core::KvmdKept::Stretch{1'000'000 - 2500, 1'000'000 - heardAgoMs};
        device.keepWith(kept);
        const auto severalAt = [&](qint64 ms) {
            *clockMs = ms;
            return lookedAt(device).severalInputs;
        };
        QVERIFY(severalAt(1'000'000));
        QCOMPARE(severalAt(1'000'500), !goneAtHalfASecond);
        if (!goneAtHalfASecond) {
            QVERIFY(severalAt(1'001'500));
            QVERIFY(!severalAt(1'002'000));
        }
    }

    // What a driver hands the next of the same KVM is by one clock, its own where a test sets one (Pace::clockBy): a
    // let-go is watched for its while by that clock, by a driver made anew too, and not past it (the outside review of
    // 0.2.1: the let-go went by the PC's clock, into a sum with the test's).
    void aLetGoHandedToADriverMadeAnewIsWatchedByTheDriversClock()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true};
        kvm.stand->keepsLines = true;
        // The drivers' clock is the case's: it stands still but where the case moves it on.
        const auto clockMs = std::make_shared<qint64>(1'000'000);
        core::KvmdDevice::Pace pace = quick();
        pace.clockBy = [clockMs] { return *clockMs; };
        pace.noSwitchLetsGoMs = 1000;
        pace.letGoWatchedMs = 60'000;
        const auto kept = std::make_shared<core::KvmdKept>();
        core::KvmdDevice device(kvm.where(), u"secret"_s, pace);
        device.keepWith(kept);
        QVERIFY(lookedAt(device).severalInputs);
        kvm.ports.clear();
        QVERIFY(lookedAt(device).severalInputs);
        *clockMs += pace.noSwitchLetsGoMs;
        QVERIFY(!lookedAt(device).severalInputs);
        QVERIFY(!kept->letGoBy.isEmpty());
        // Within its while by that clock: a driver made anew asks its switch at every look.
        {
            core::KvmdDevice anew(kvm.where(), u"secret"_s, pace);
            anew.keepWith(kept);
            QVERIFY(lookedAt(anew).ports.isEmpty());
            const int read = kvm.asked("/api/switch");
            QVERIFY(lookedAt(anew).ports.isEmpty());
            QCOMPARE(kvm.asked("/api/switch"), read + 1);
        }
        // Past it by that clock, however short the while on the PC's: rarely.
        *clockMs += pace.letGoWatchedMs + 1;
        core::KvmdDevice anew(kvm.where(), u"secret"_s, pace);
        anew.keepWith(kept);
        QVERIFY(lookedAt(anew).ports.isEmpty());
        const int read = kvm.asked("/api/switch");
        QVERIFY(lookedAt(anew).ports.isEmpty());
        QCOMPARE(kvm.asked("/api/switch"), read);
    }
};

QTEST_GUILESS_MAIN(TestSeveralInputsSeen)
#include "test_several_inputs_seen.moc"
