#include <memory>
#include <optional>
#include <utility>

#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QProcess>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <windows.h>

#include <qkvm/core/folder_rights.h>

#include "rights_by_hand.h"

using namespace Qt::StringLiterals;
using qkvm::core::ChangedBy;
using qkvm::core::testing::descriptorOf;
using qkvm::core::testing::junction;
using qkvm::core::testing::me;
using qkvm::core::testing::onlyYours;
using qkvm::core::testing::setList;

Q_DECLARE_METATYPE(ChangedBy)

namespace {

// A made-up account of another PC's (a SID of no real one).
const QString another = u"S-1-5-21-1111111111-2222222222-3333333333-1001"_s;

bool write(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write("made up") == 7;
}

// What a copy says as it starts (programFolderNoticeAtStart), as it is handed over: never before the call returns,
// once. (Where it is not so, a sentence that is no notice.)
QString noticeAtStart(bool fromTheZip, const QString& folder)
{
    QObject receiver;
    QStringList told;
    qkvm::core::programFolderNoticeAtStart(fromTheZip, folder, &receiver,
                                           [&told](const QString& said) { told.append(said); });
    if (!told.isEmpty()) {
        return u"(told before the call returned)"_s;
    }
    if (!QTest::qWaitFor([&told] { return !told.isEmpty(); }, 20000)) {
        return u"(never told)"_s;
    }
    QTest::qWait(20);
    return told.size() == 1 ? told.constFirst() : u"(told more than once)"_s;
}

} // namespace

class TestFolderRights : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { QVERIFY(!me().isEmpty()); }

    // Who may change it, by its owner and its list: nobody but this user, SYSTEM and the administrators, or anybody
    // else (the outside security review of 0.3.0, 10-F2).
    void aFileOrFolderIsJudgedByItsOwnerAndItsList_data()
    {
        QTest::addColumn<QString>("written");
        QTest::addColumn<ChangedBy>("by");
        const QString mine = u"O:%1"_s + onlyYours;
        QTest::newRow("only this user, SYSTEM and the administrators") << mine << ChangedBy::OnlyYou;
        QTest::newRow("Users may read and run") << mine + u"(A;OICI;0x1200a9;;;BU)"_s << ChangedBy::OnlyYou;
        QTest::newRow("Users may change it") << mine + u"(A;OICI;0x1301bf;;;BU)"_s << ChangedBy::Others;
        QTest::newRow("Authenticated Users may change it") << mine + u"(A;OICI;0x1301bf;;;AU)"_s << ChangedBy::Others;
        QTest::newRow("Everyone may do everything") << mine + u"(A;OICI;FA;;;WD)"_s << ChangedBy::Others;
        QTest::newRow("another account may write") << mine + u"(A;;FW;;;"_s + another + u")"_s << ChangedBy::Others;
        QTest::newRow("Users may add a file") << mine + u"(A;;0x2;;;BU)"_s << ChangedBy::Others;
        QTest::newRow("Users may add a folder") << mine + u"(A;;0x4;;;BU)"_s << ChangedBy::Others;
        QTest::newRow("Users may take a file away") << mine + u"(A;;0x40;;;BU)"_s << ChangedBy::Others;
        QTest::newRow("Users may take it away") << mine + u"(A;;SD;;;BU)"_s << ChangedBy::Others;
        QTest::newRow("Users may change the list") << mine + u"(A;;WD;;;BU)"_s << ChangedBy::Others;
        QTest::newRow("Users may take it over") << mine + u"(A;;WO;;;BU)"_s << ChangedBy::Others;
        QTest::newRow("Users may write, generally") << mine + u"(A;;GW;;;BU)"_s << ChangedBy::Others;
        QTest::newRow("Users refused everything") << mine + u"(D;OICI;FA;;;BU)"_s << ChangedBy::OnlyYou;
        QTest::newRow("whoever makes a thing in it may change that")
            << mine + u"(A;OICIIO;FA;;;CO)"_s << ChangedBy::OnlyYou;
        QTest::newRow("the owner's own rights") << mine + u"(A;;FA;;;OW)"_s << ChangedBy::OnlyYou;
        QTest::newRow("another account, for what is made in it")
            << mine + u"(A;OICIIO;FA;;;"_s + another + u")"_s << ChangedBy::Others;
        QTest::newRow("owned by another account, with the owner's own rights")
            << u"O:"_s + another + onlyYours + u"(A;;FA;;;OW)"_s << ChangedBy::Others;
        QTest::newRow("owned by the administrators") << u"O:BA"_s + onlyYours << ChangedBy::OnlyYou;
        QTest::newRow("owned by SYSTEM") << u"O:SY"_s + onlyYours << ChangedBy::OnlyYou;
        QTest::newRow("owned by another account") << u"O:"_s + another + onlyYours << ChangedBy::Others;
        QTest::newRow("owned by Users") << u"O:BU"_s + onlyYours << ChangedBy::Others;
        QTest::newRow("no list: everybody may do everything") << u"O:%1D:NO_ACCESS_CONTROL"_s << ChangedBy::Others;
        QTest::newRow("no list said") << u"O:%1"_s << ChangedBy::Others;
        QTest::newRow("no owner said") << onlyYours << ChangedBy::Others;
    }
    void aFileOrFolderIsJudgedByItsOwnerAndItsList()
    {
        QFETCH(QString, written);
        QFETCH(ChangedBy, by);
        PSECURITY_DESCRIPTOR descriptor = descriptorOf(written);
        QVERIFY2(descriptor != nullptr, qPrintable(written));
        const ChangedBy judged = qkvm::core::changedByDescriptor(descriptor);
        LocalFree(descriptor);
        QCOMPARE(judged, by);
        QCOMPARE(qkvm::core::changedByDescriptor(nullptr), ChangedBy::NotRead);
    }

    // A folder above a copy's, as it is itself (the outside security review of 0.4.0, F1): by its owner, and by what of
    // its list lets another account take a thing in it away (and so put another folder in the place of one), change
    // the list or the owner, or, where it lies in a folder, take it away or rename it. What only what is made in it
    // takes is not it, and adding to it puts nothing in another's place.
    void aFolderAboveIsJudgedByWhatLetsAnotherPutAFolderInAPlace_data()
    {
        QTest::addColumn<QString>("written");
        QTest::addColumn<bool>("renamable");
        QTest::addColumn<ChangedBy>("by");
        const QString mine = u"O:%1"_s + onlyYours;
        QTest::newRow("only this user, SYSTEM and the administrators") << mine << true << ChangedBy::OnlyYou;
        QTest::newRow("Users may add to it") << mine + u"(A;;0x1200af;;;BU)"_s << true << ChangedBy::OnlyYou;
        QTest::newRow("Users may take a thing in it away") << mine + u"(A;;0x40;;;BU)"_s << true << ChangedBy::Others;
        QTest::newRow("Users may change its list") << mine + u"(A;;WD;;;BU)"_s << true << ChangedBy::Others;
        QTest::newRow("Users may take it over") << mine + u"(A;;WO;;;BU)"_s << true << ChangedBy::Others;
        QTest::newRow("Users may do everything, generally") << mine + u"(A;;GA;;;BU)"_s << true << ChangedBy::Others;
        QTest::newRow("Users may rename it") << mine + u"(A;;SD;;;BU)"_s << true << ChangedBy::Others;
        QTest::newRow("Users may rename a drive's root: it cannot be")
            << mine + u"(A;;SD;;;BU)"_s << false << ChangedBy::OnlyYou;
        QTest::newRow("Users may change what is made in it")
            << mine + u"(A;OICIIO;FA;;;BU)"_s << true << ChangedBy::OnlyYou;
        QTest::newRow("Users may take a thing away from what is made in it")
            << mine + u"(A;CIIO;0x40;;;BU)"_s << true << ChangedBy::OnlyYou;
        QTest::newRow("Users may take a thing in it away, and in what is made in it")
            << mine + u"(A;OICI;0x40;;;BU)"_s << true << ChangedBy::Others;
        QTest::newRow("owned by TrustedInstaller, as a drive's root is")
            << u"O:S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464"_s + onlyYours << false
            << ChangedBy::OnlyYou;
        QTest::newRow("owned by another account") << u"O:"_s + another + onlyYours << true << ChangedBy::Others;
        QTest::newRow("owned by Users") << u"O:BU"_s + onlyYours << false << ChangedBy::Others;
        QTest::newRow("no list: everybody may do everything")
            << u"O:%1D:NO_ACCESS_CONTROL"_s << true << ChangedBy::Others;
    }
    void aFolderAboveIsJudgedByWhatLetsAnotherPutAFolderInAPlace()
    {
        QFETCH(QString, written);
        QFETCH(bool, renamable);
        QFETCH(ChangedBy, by);
        PSECURITY_DESCRIPTOR descriptor = descriptorOf(written);
        QVERIFY2(descriptor != nullptr, qPrintable(written));
        const ChangedBy judged = qkvm::core::aboveChangedByDescriptor(descriptor, renamable);
        LocalFree(descriptor);
        QCOMPARE(judged, by);
        QCOMPARE(qkvm::core::aboveChangedByDescriptor(nullptr, true), ChangedBy::NotRead);
    }

    // A copy's folder, and every file and folder in it, as Windows reads them: the first that others may change, or
    // whose rights could not be read, is named.
    void aCopysFolderIsReadWithAllThatIsInIt_data()
    {
        QTest::addColumn<QString>("where");
        QTest::addColumn<QString>("written");
        QTest::addColumn<ChangedBy>("by");
        QTest::newRow("all of it only yours") << QString() << QString() << ChangedBy::OnlyYou;
        QTest::newRow("the folder, Users may change it")
            << QString() << onlyYours + u"(A;OICI;0x1301bf;;;BU)"_s << ChangedBy::Others;
        QTest::newRow("the folder, Authenticated Users may change it")
            << QString() << onlyYours + u"(A;OICI;0x1301bf;;;AU)"_s << ChangedBy::Others;
        QTest::newRow("the folder, Everyone may")
            << QString() << onlyYours + u"(A;OICI;FA;;;WD)"_s << ChangedBy::Others;
        QTest::newRow("the folder, another account may add to it")
            << QString() << onlyYours + u"(A;;0x2;;;"_s + another + u")"_s << ChangedBy::Others;
        QTest::newRow("the folder, no list") << QString() << u"D:NO_ACCESS_CONTROL"_s << ChangedBy::Others;
        QTest::newRow("the folder, whoever makes a thing in it may change that")
            << QString() << onlyYours + u"(A;OICIIO;FA;;;CO)"_s << ChangedBy::OnlyYou;
        QTest::newRow("the folder, Users may read and run")
            << QString() << onlyYours + u"(A;OICI;0x1200a9;;;BU)"_s << ChangedBy::OnlyYou;
        QTest::newRow("a program file, Users may write it")
            << u"Qt6Core.dll"_s << onlyYours + u"(A;;FW;;;BU)"_s << ChangedBy::Others;
        QTest::newRow("a folder in it, Users may add to it")
            << u"platforms"_s << onlyYours + u"(A;OICI;0x1301bf;;;BU)"_s << ChangedBy::Others;
        QTest::newRow("a file deep in it, Everyone may")
            << u"platforms/qwindows.dll"_s << onlyYours + u"(A;;FA;;;WD)"_s << ChangedBy::Others;
        // (Its owner kept from reading its list, as the owner's own rights are said by OWNER RIGHTS: nobody here may
        // read it, SYSTEM aside.)
        QTest::newRow("a file whose rights cannot be read")
            << u"platforms/qwindows.dll"_s << u"D:P(A;;FA;;;SY)(A;;0x100000;;;OW)"_s << ChangedBy::NotRead;
    }
    void aCopysFolderIsReadWithAllThatIsInIt()
    {
        QFETCH(QString, where);
        QFETCH(QString, written);
        QFETCH(ChangedBy, by);
        QTemporaryDir made;
        QVERIFY(made.isValid());
        const QString folder = made.filePath(u"qKVM-Desktop"_s);
        QVERIFY(QDir().mkpath(folder + u"/platforms"_s));
        QVERIFY(setList(folder, onlyYours));
        QVERIFY(setList(folder + u"/platforms"_s, onlyYours));
        for (const QString& file : {u"qkvm-desktop.exe"_s, u"Qt6Core.dll"_s, u"platforms/qwindows.dll"_s}) {
            QVERIFY(write(folder + u'/' + file));
        }
        const QString path = where.isEmpty() ? folder : folder + u'/' + where;
        if (!written.isEmpty()) {
            QVERIFY(setList(path, written));
        }
        const qkvm::core::ProgramFolder judged = qkvm::core::programFolderChangedBy(folder);
        QCOMPARE(judged.by, by);
        QCOMPARE(judged.path, by == ChangedBy::OnlyYou ? QString() : QDir::toNativeSeparators(path));
        // Said as it starts where it is a copy from the ZIP, and how to set it right; nothing where it is only yours,
        // and nothing for an installed copy, which is not asked.
        const QString said = noticeAtStart(true, folder);
        QCOMPARE(said, qkvm::core::programFolderNotice(judged));
        QCOMPARE(said.isEmpty(), by == ChangedBy::OnlyYou);
        if (by != ChangedBy::OnlyYou) {
            QVERIFY2(said.contains(QDir::toNativeSeparators(path)), qPrintable(said));
            // (Unpacked again into a new folder, not moved: a file moved keeps the rights it was given of its own, and
            // would be said again; the outside review of 0.4.0, F15.)
            QVERIFY2(said.contains(u"Unpack the ZIP again into a new folder that only your account can change"_s),
                     qPrintable(said));
            QVERIFY2(!said.contains(u"Move"_s) && !said.contains(u"move"_s), qPrintable(said));
        }
        QCOMPARE(noticeAtStart(false, folder), QString());
        // (What nobody here may read is taken away by whoever may change the folder it is in.)
        if (by == ChangedBy::NotRead) {
            QVERIFY(QFile::remove(path));
        }
    }

    // A copy's folder that is only yours, in a folder above it that lets another account take it away, or rename it,
    // or change its list: that one may put another folder, with other files, in its place, and is named (the outside
    // security review of 0.4.0, F1). Up to the drive's root; what only what is made in it takes is not it.
    void aFolderAboveACopysFolderIsReadToo_data()
    {
        QTest::addColumn<QString>("above");
        QTest::addColumn<QString>("twoAbove");
        QTest::addColumn<int>("named");
        // (`named`: 0, none; 1, the folder above; 2, the one above that.)
        QTest::newRow("both only yours") << onlyYours << onlyYours << 0;
        QTest::newRow("above: Users may take a thing in it away") << onlyYours + u"(A;;0x40;;;BU)"_s << onlyYours << 1;
        QTest::newRow("above: Users may do everything") << onlyYours + u"(A;OICI;FA;;;BU)"_s << onlyYours << 1;
        QTest::newRow("above: Users may change its list") << onlyYours + u"(A;;WD;;;BU)"_s << onlyYours << 1;
        QTest::newRow("above: Users may take it over") << onlyYours + u"(A;;WO;;;BU)"_s << onlyYours << 1;
        QTest::newRow("above: Users may take it away or rename it") << onlyYours + u"(A;;SD;;;BU)"_s << onlyYours << 1;
        QTest::newRow("above: Users may change it") << onlyYours + u"(A;OICI;0x1301bf;;;BU)"_s << onlyYours << 1;
        QTest::newRow("above: Everyone may take a thing in it away")
            << onlyYours + u"(A;;0x40;;;WD)"_s << onlyYours << 1;
        QTest::newRow("above: Users may add to it, not take from it")
            << onlyYours + u"(A;;0x1200af;;;BU)"_s << onlyYours << 0;
        QTest::newRow("above: Users may change what is made in it, not it")
            << onlyYours + u"(A;OICIIO;0x1301bf;;;BU)"_s << onlyYours << 0;
        QTest::newRow("two above: Users may take a thing in it away")
            << onlyYours << onlyYours + u"(A;;0x40;;;BU)"_s << 2;
        QTest::newRow("two above: Users may take it away or rename it")
            << onlyYours << onlyYours + u"(A;;SD;;;BU)"_s << 2;
        QTest::newRow("two above: Users may add to it") << onlyYours << onlyYours + u"(A;;0x1200af;;;BU)"_s << 0;
    }
    void aFolderAboveACopysFolderIsReadToo()
    {
        QFETCH(QString, above);
        QFETCH(QString, twoAbove);
        QFETCH(int, named);
        QTemporaryDir made;
        QVERIFY(made.isValid());
        const QString shared = made.filePath(u"shared"_s);
        const QString parent = shared + u"/above"_s;
        const QString folder = parent + u"/qKVM-Desktop"_s;
        QVERIFY(QDir().mkpath(folder + u"/platforms"_s));
        for (const QString& file : {u"qkvm-desktop.exe"_s, u"Qt6Core.dll"_s, u"platforms/qwindows.dll"_s}) {
            QVERIFY(write(folder + u'/' + file));
        }
        // (The copy's folder and all in it only yours, by lists of their own: nothing of the folders above is in them.)
        QVERIFY(setList(folder, onlyYours));
        QVERIFY(setList(folder + u"/platforms"_s, onlyYours));
        QVERIFY(setList(shared, twoAbove));
        QVERIFY(setList(parent, above));
        const qkvm::core::ProgramFolder judged = qkvm::core::programFolderChangedBy(folder);
        const QString path = named == 0 ? QString() : QDir::toNativeSeparators(named == 1 ? parent : shared);
        QCOMPARE(judged.by, named == 0 ? ChangedBy::OnlyYou : ChangedBy::Others);
        QCOMPARE(judged.path, path);
        const QString said = noticeAtStart(true, folder);
        QCOMPARE(said.isEmpty(), named == 0);
        if (named != 0) {
            QVERIFY2(said.contains(path), qPrintable(said));
        }
    }

    // As Windows gives this user's own folders and a drive's root, unchanged: a copy unpacked into a folder of its own
    // in Downloads, on the desktop, in Documents or in the user's own folder is only yours, with every folder above it;
    // one made right in the drive's root is not (what is made there takes Authenticated Users' right to change it).
    void theFoldersOfThisPcAreReadAsWindowsGivesThem_data()
    {
        QTest::addColumn<QString>("in");
        QTest::addColumn<bool>("onlyYou");
        QTest::addColumn<bool>("madePrivate");
        const QString root = QDir::fromNativeSeparators(qEnvironmentVariable("SystemDrive", u"C:"_s)) + u"/"_s;
        QTest::newRow("Downloads") << QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) << true
                                   << false;
        QTest::newRow("the desktop") << QStandardPaths::writableLocation(QStandardPaths::DesktopLocation) << true
                                     << false;
        QTest::newRow("Documents") << QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) << true
                                   << false;
        QTest::newRow("the user's own folder") << QDir::homePath() << true << false;
        // (Where this program keeps its data, and a Remote Desktop file: machine_actions.cpp.)
        QTest::newRow("AppData\\Local") << QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) << true
                                        << false;
        QTest::newRow("the drive's root") << root << false << false;
        // (The copy's folder made only its user's, in a folder of the root's that is not: that folder is named.)
        QTest::newRow("a private folder in a folder in the drive's root") << root << false << true;
    }
    void theFoldersOfThisPcAreReadAsWindowsGivesThem()
    {
        QFETCH(QString, in);
        QFETCH(bool, onlyYou);
        QFETCH(bool, madePrivate);
        // (A folder made as Explorer makes one, taking what the folder it is in gives it: not a QTemporaryDir, which
        // Qt makes only its user's.)
        const QString made =
            QDir(in).filePath(u"qkvm-rights-%1"_s.arg(QRandomGenerator::global()->generate(), 8, 16, u'0'));
        if (!QDir(in).mkdir(QFileInfo(made).fileName())) {
            QSKIP(qPrintable(u"no folder could be made in "_s + in));
        }
        const auto removed = qScopeGuard([made] { QDir(made).removeRecursively(); });
        const QString folder = made + u"/qKVM-Desktop"_s;
        QVERIFY(QDir().mkpath(folder));
        if (madePrivate) {
            QVERIFY(setList(folder, onlyYours));
        }
        QVERIFY(QDir().mkpath(folder + u"/platforms"_s));
        for (const QString& file : {u"qkvm-desktop.exe"_s, u"Qt6Core.dll"_s, u"platforms/qwindows.dll"_s}) {
            QVERIFY(write(folder + u'/' + file));
        }
        QElapsedTimer took;
        took.start();
        const qkvm::core::ProgramFolder judged = qkvm::core::programFolderChangedBy(folder);
        qInfo("%s: %s %s, %lld ms", qPrintable(QDir::toNativeSeparators(folder)),
              judged.by == ChangedBy::OnlyYou ? "only yours" : (judged.by == ChangedBy::Others ? "others" : "not read"),
              qPrintable(judged.path), static_cast<long long>(took.elapsed()));
        QCOMPARE(judged.by, onlyYou ? ChangedBy::OnlyYou : ChangedBy::Others);
        // (In the drive's root: the copy's folder itself, by the rights it takes from the root; or, where it is only
        // yours, the folder it is in, which takes them too.)
        QCOMPARE(judged.path, onlyYou ? QString() : QDir::toNativeSeparators(madePrivate ? made : folder));
        // The folders from it up to the drive's root, as a folder of this program's data is judged (the outside review
        // of 0.4.0, A4): the same.
        took.restart();
        const qkvm::core::ProgramFolder up = qkvm::core::foldersUpChangedBy(folder);
        qInfo("  from it up: %s %s, %lld ms",
              up.by == ChangedBy::OnlyYou ? "only yours" : (up.by == ChangedBy::Others ? "others" : "not read"),
              qPrintable(up.path), static_cast<long long>(took.elapsed()));
        QCOMPARE(up.by, judged.by);
        QCOMPARE(up.path, judged.path);
    }

    // A link in a copy's folder (a junction, or a symbolic link where this account may make one) is no part of the
    // copy: what it leads to lies under other folders, which are not judged with the copy's, so the link is taken as
    // could not be read, and named (the outside review of 0.4.0, B3). What Qt's walk through the folder gives is
    // written out as it is measured: whether it goes into the link.
    void aLinkInACopysFolderIsNotRead_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::newRow("a junction") << u"junction"_s;
        QTest::newRow("a symbolic link to a folder") << u"folder"_s;
        QTest::newRow("a symbolic link to a file") << u"file"_s;
    }
    void aLinkInACopysFolderIsNotRead()
    {
        QFETCH(QString, kind);
        QTemporaryDir made;
        QVERIFY(made.isValid());
        const QString folder = made.filePath(u"qKVM-Desktop"_s);
        const QString elsewhere = made.filePath(u"elsewhere"_s);
        QVERIFY(QDir().mkpath(folder + u"/plugins"_s));
        QVERIFY(QDir().mkpath(elsewhere));
        for (const QString& file : {folder + u"/qkvm-desktop.exe"_s, elsewhere + u"/qwindows.dll"_s}) {
            QVERIFY(write(file));
        }
        for (const QString& one : {folder, folder + u"/plugins"_s, elsewhere}) {
            QVERIFY(setList(one, onlyYours));
        }
        const QString link = folder + (kind == "file"_L1 ? u"/plugins/qwindows.dll"_s : u"/plugins/platforms"_s);
        const QString target = kind == "file"_L1 ? elsewhere + u"/qwindows.dll"_s : elsewhere;
        if (kind == "junction"_L1) {
            QVERIFY(junction(link, target));
        } else if (CreateSymbolicLinkW(QDir::toNativeSeparators(link).toStdWString().c_str(),
                                       QDir::toNativeSeparators(target).toStdWString().c_str(),
                                       (kind == "folder"_L1 ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0) |
                                           SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) == 0) {
            QSKIP(qPrintable(u"this account may not make a symbolic link (%1)"_s.arg(GetLastError())));
        }
        const auto unlinked = qScopeGuard(
            [link, kind] { static_cast<void>(kind == "file"_L1 ? QFile::remove(link) : QDir().rmdir(link)); });
        QStringList went;
        QDirIterator each(folder, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                          QDirIterator::Subdirectories);
        while (each.hasNext()) {
            went.append(QDir(folder).relativeFilePath(each.next()));
        }
        went.sort();
        qInfo("%s: Qt's walk gives %s", qPrintable(kind), qPrintable(went.join(u", "_s)));
        const qkvm::core::ProgramFolder judged = qkvm::core::programFolderChangedBy(folder);
        QCOMPARE(judged.by, ChangedBy::NotRead);
        QCOMPARE(judged.path, QDir::toNativeSeparators(link));
        QVERIFY(!judged.above);
        const QString said = noticeAtStart(true, folder);
        QVERIFY2(said.contains(u"could not be read"_s) && said.contains(QDir::toNativeSeparators(link)),
                 qPrintable(said));
    }

    // The ZIP as it is published (packaging/published-files.json: every file of the newest x64 build, in its folders),
    // unpacked as Explorer unpacks it into a folder of its own in Downloads: no link is in it, and nothing is said (the
    // outside review of 0.4.0, B3).
    void theZipAsPublishedIsOnlyYoursWithNoNotice()
    {
        QFile list(QStringLiteral(QKVM_PUBLISHED_FILES));
        QVERIFY(list.open(QIODevice::ReadOnly));
        const QJsonArray versions = QJsonDocument::fromJson(list.readAll()).object()[u"versions"_s].toArray();
        QVERIFY(!versions.isEmpty());
        QStringList files;
        for (const QJsonValue build : versions.last()[u"builds"_s].toArray()) {
            if (build[u"architecture"_s].toString() == u"x64"_s) {
                for (const QJsonValue file : build[u"files"_s].toArray()) {
                    files.append(file.toString());
                }
            }
        }
        QVERIFY(files.size() > 50);
        QVERIFY(files.contains(u"qkvm-desktop.exe"_s) && files.contains(u"plugins/platforms/qwindows.dll"_s));
        const QString in = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        const QString made =
            QDir(in).filePath(u"qkvm-zip-%1"_s.arg(QRandomGenerator::global()->generate(), 8, 16, u'0'));
        if (!QDir(in).mkdir(QFileInfo(made).fileName())) {
            QSKIP(qPrintable(u"no folder could be made in "_s + in));
        }
        const auto removed = qScopeGuard([made] { QDir(made).removeRecursively(); });
        const QString folder = made + u"/qKVM-Desktop"_s;
        for (const QString& file : files) {
            const QString path = folder + u'/' + file;
            QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
            QVERIFY2(write(path), qPrintable(path));
        }
        QDirIterator each(folder, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                          QDirIterator::Subdirectories);
        qsizetype links = 0;
        while (each.hasNext()) {
            const DWORD attributes = GetFileAttributesW(QDir::toNativeSeparators(each.next()).toStdWString().c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                ++links;
            }
        }
        QCOMPARE(links, 0);
        QElapsedTimer took;
        took.start();
        const qkvm::core::ProgramFolder judged = qkvm::core::programFolderChangedBy(folder);
        qInfo("%lld files: %s, %lld ms", static_cast<long long>(files.size()),
              judged.by == ChangedBy::OnlyYou ? "only yours" : qPrintable(judged.path),
              static_cast<long long>(took.elapsed()));
        QCOMPARE(judged.by, ChangedBy::OnlyYou);
        QCOMPARE(noticeAtStart(true, folder), QString());
    }

    // A copy's folder reached through a junction: judged by the folders above it as Windows resolves it, and by those
    // its path names, from itself up, as whoever may take the junction away may put another in its place.
    void aFolderReachedThroughAJunctionIsReadBothWays_data()
    {
        QTest::addColumn<bool>("sharedWhereItIs");
        QTest::addColumn<bool>("sharedWhereTheJunctionIs");
        QTest::newRow("both only yours") << false << false;
        QTest::newRow("where it is, Users may take a thing away") << true << false;
        QTest::newRow("where the junction is, Users may take a thing away") << false << true;
    }
    void aFolderReachedThroughAJunctionIsReadBothWays()
    {
        QFETCH(bool, sharedWhereItIs);
        QFETCH(bool, sharedWhereTheJunctionIs);
        QTemporaryDir made;
        QVERIFY(made.isValid());
        const QString real = made.filePath(u"real"_s);
        const QString ways = made.filePath(u"ways"_s);
        const QString target = real + u"/target"_s;
        const QString folder = target + u"/qKVM-Desktop"_s;
        QVERIFY(QDir().mkpath(folder + u"/platforms"_s));
        QVERIFY(QDir().mkpath(ways));
        for (const QString& file : {u"qkvm-desktop.exe"_s, u"Qt6Core.dll"_s, u"platforms/qwindows.dll"_s}) {
            QVERIFY(write(folder + u'/' + file));
        }
        QVERIFY(setList(folder, onlyYours));
        QVERIFY(setList(target, onlyYours));
        const QString link = ways + u"/link"_s;
        QVERIFY(junction(link, target));
        const auto unlinked = qScopeGuard([link] { QDir().rmdir(link); });
        QVERIFY(setList(real, onlyYours + (sharedWhereItIs ? u"(A;;0x40;;;BU)"_s : QString())));
        QVERIFY(setList(ways, onlyYours + (sharedWhereTheJunctionIs ? u"(A;;0x40;;;BU)"_s : QString())));
        const qkvm::core::ProgramFolder judged = qkvm::core::programFolderChangedBy(link + u"/qKVM-Desktop"_s);
        const bool shared = sharedWhereItIs || sharedWhereTheJunctionIs;
        QCOMPARE(judged.by, shared ? ChangedBy::Others : ChangedBy::OnlyYou);
        QCOMPARE(judged.path,
                 !shared ? QString()
                         : QDir::toNativeSeparators(QFileInfo(sharedWhereItIs ? real : ways).absoluteFilePath()));
        // So are the folders from it up, as a folder of this program's data is judged (the outside review of 0.4.0,
        // A4).
        const qkvm::core::ProgramFolder up = qkvm::core::foldersUpChangedBy(link + u"/qKVM-Desktop"_s);
        QCOMPARE(up.by, judged.by);
        QCOMPARE(up.path, judged.path);
    }

    // A folder not made yet is judged from the first folder above it that is there, up to the drive's root: what is
    // made in that one is judged once made (machine_actions.cpp).
    void aFolderNotThereYetIsJudgedFromTheFirstAboveItThatIs()
    {
        QTemporaryDir made;
        QVERIFY(made.isValid());
        const QString notYet = made.filePath(u"QKVM Desktop/remote-desktop"_s);
        QCOMPARE(qkvm::core::foldersUpChangedBy(notYet).by, ChangedBy::OnlyYou);
        QVERIFY(setList(made.path(), onlyYours + u"(A;;0x40;;;BU)"_s));
        const qkvm::core::ProgramFolder up = qkvm::core::foldersUpChangedBy(notYet);
        QCOMPARE(up.by, ChangedBy::Others);
        QCOMPARE(up.path, QDir::toNativeSeparators(made.path()));
        QVERIFY(up.above);
        QVERIFY(!QFileInfo::exists(made.filePath(u"QKVM Desktop"_s)));
    }

    // A drive's root lies in no folder, and nobody can rename it or take it away from one: what would let another do
    // that to a folder above (DELETE) does not count there. Of a drive made of a folder (`subst`), whose root has the
    // folder's list.
    void aDrivesRootIsNoFolderAnotherCanRename()
    {
        QTemporaryDir made;
        QVERIFY(made.isValid());
        QVERIFY(setList(made.path(), onlyYours + u"(A;;SD;;;BU)"_s));
        QString letter;
        for (char16_t one = u'Z'; one >= u'P' && letter.isEmpty(); --one) {
            if (!QFileInfo::exists(QString(QChar(one)) + u":/"_s)) {
                letter = QString(QChar(one)) + u':';
            }
        }
        if (letter.isEmpty()) {
            QSKIP("no drive letter is free");
        }
        QProcess subst;
        subst.start(u"subst.exe"_s, {letter, QDir::toNativeSeparators(made.path())});
        QVERIFY(subst.waitForFinished(10000) && subst.exitCode() == 0);
        const auto undone = qScopeGuard([letter] {
            QProcess gone;
            gone.start(u"subst.exe"_s, {letter, u"/d"_s});
            gone.waitForFinished(10000);
        });
        QCOMPARE(qkvm::core::aboveChangedBy(made.path()), ChangedBy::Others);
        QCOMPARE(qkvm::core::aboveChangedBy(letter + u"/"_s), ChangedBy::OnlyYou);
    }

    // Read on a thread of its own, as it may read many files (the outside review of 0.4.0, F4): what was found is
    // handed to the one it is told to, on that one's thread, after the call has returned, once; and to nobody once that
    // one is gone, which does not wait for it.
    void aCopysFolderIsReadOnAThreadOfItsOwn()
    {
        QTemporaryDir made;
        QVERIFY(made.isValid());
        const QString folder = made.filePath(u"qKVM-Desktop"_s);
        QVERIFY(QDir().mkpath(folder + u"/platforms"_s));
        for (const QString& file : {u"qkvm-desktop.exe"_s, u"Qt6Core.dll"_s, u"platforms/qwindows.dll"_s}) {
            QVERIFY(write(folder + u'/' + file));
        }
        QVERIFY(setList(folder, onlyYours + u"(A;OICI;0x1301bf;;;BU)"_s));
        QObject receiver;
        QList<std::pair<qkvm::core::ProgramFolder, QThread*>> came;
        qkvm::core::programFolderChangedByLater(folder, &receiver, [&came](const qkvm::core::ProgramFolder& found) {
            came.append({found, QThread::currentThread()});
        });
        QVERIFY(came.isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(came.size(), 1, 20000);
        QCOMPARE(came.constFirst().first.by, ChangedBy::Others);
        QCOMPARE(came.constFirst().first.path, QDir::toNativeSeparators(folder));
        QCOMPARE(came.constFirst().second, QThread::currentThread());
        QTest::qWait(100);
        QCOMPARE(came.size(), 1);
        // Gone before it was read: nothing is handed to it, then or later.
        int afterGone = 0;
        {
            auto gone = std::make_unique<QObject>();
            qkvm::core::programFolderChangedByLater(folder, gone.get(),
                                                    [&afterGone](const qkvm::core::ProgramFolder&) { ++afterGone; });
        }
        QTest::qWait(500);
        QCOMPARE(afterGone, 0);
        // And nothing is said of an installed copy, which is not read: told so, as for a folder only yours.
        QCOMPARE(noticeAtStart(false, folder), QString());
        // Not read where it is asked: of a copy of many files, only its user's, the call returns long before the folder
        // has been read (as read where it is asked, programFolderChangedBy, for a measure).
        const QString many = made.filePath(u"many"_s);
        QVERIFY(QDir().mkpath(many));
        QVERIFY(setList(many, onlyYours));
        for (int file = 0; file < 1000; ++file) {
            QVERIFY(write(many + u"/file-%1.dll"_s.arg(file)));
        }
        QElapsedTimer readHere;
        readHere.start();
        QCOMPARE(qkvm::core::programFolderChangedBy(many).by, ChangedBy::OnlyYou);
        const qint64 hereMs = readHere.elapsed();
        int manyCame = 0;
        QElapsedTimer returned;
        returned.start();
        qkvm::core::programFolderChangedByLater(many, &receiver, [&manyCame](const qkvm::core::ProgramFolder& found) {
            manyCame += found.by == ChangedBy::OnlyYou ? 1 : 100;
        });
        const qint64 returnedMs = returned.elapsed();
        QCOMPARE(manyCame, 0);
        QTRY_COMPARE_WITH_TIMEOUT(manyCame, 1, 60000);
        qInfo("1000 files: read where asked in %lld ms; the call returned in %lld ms", static_cast<long long>(hereMs),
              static_cast<long long>(returnedMs));
        QVERIFY2(returnedMs * 4 < hereMs, qPrintable(u"%1 ms of %2"_s.arg(returnedMs).arg(hereMs)));
    }

    // A folder for what this program writes for another program to read (a Remote Desktop file), made only its user's
    // in the one call that makes it, whatever the folder it is in lets others do, and never one that was there.
    void aPrivateFolderIsOnlyItsUsersFromTheStart()
    {
        QTemporaryDir made;
        QVERIFY(made.isValid());
        QVERIFY(setList(made.path(), onlyYours + u"(A;OICI;FA;;;BU)"_s));
        const QString first = qkvm::core::newPrivateFolder(made.path(), u"open-"_s);
        const QString second = qkvm::core::newPrivateFolder(made.path(), u"open-"_s);
        QVERIFY(!first.isEmpty() && !second.isEmpty() && first != second);
        QVERIFY2(QFileInfo(first).fileName().startsWith(u"open-"_s) && QFileInfo(first).fileName().size() == 11,
                 qPrintable(first));
        QCOMPARE(qkvm::core::changedBy(first), ChangedBy::OnlyYou);
        QVERIFY(write(first + u"/file.rdp"_s));
        QCOMPARE(qkvm::core::changedBy(first + u"/file.rdp"_s), ChangedBy::OnlyYou);
        // And it stays so where the list of the folder it is in is set anew later, which Windows hands on to whatever
        // in it does not keep a list of its own (as where a folder's rights are replaced in Explorer).
        QVERIFY(setList(made.path(), onlyYours + u"(A;OICI;FA;;;AU)"_s));
        QCOMPARE(qkvm::core::changedBy(first), ChangedBy::OnlyYou);
        QCOMPARE(qkvm::core::changedBy(first + u"/file.rdp"_s), ChangedBy::OnlyYou);
        QCOMPARE(qkvm::core::newPrivateFolder(made.filePath(u"not-there"_s), u"open-"_s), QString());
    }

    // What is not there has no rights to read: never taken for a folder that is only yours.
    void aFolderThatIsNotThereIsNotRead()
    {
        QTemporaryDir made;
        QVERIFY(made.isValid());
        const QString gone = made.filePath(u"gone"_s);
        QCOMPARE(qkvm::core::changedBy(gone), ChangedBy::NotRead);
        QCOMPARE(qkvm::core::changedBy(QString()), ChangedBy::NotRead);
        const qkvm::core::ProgramFolder judged = qkvm::core::programFolderChangedBy(gone);
        QCOMPARE(judged.by, ChangedBy::NotRead);
        QCOMPARE(judged.path, QDir::toNativeSeparators(gone));
        const QString said = qkvm::core::programFolderNotice(judged);
        QVERIFY2(said.contains(u"could not be read"_s) && said.contains(QDir::toNativeSeparators(gone)),
                 qPrintable(said));
        QVERIFY2(said.contains(u"Unpack the ZIP again into a new folder that only your account can change"_s),
                 qPrintable(said));
        QCOMPARE(qkvm::core::programFolderNotice({}), QString());
    }
};

QTEST_GUILESS_MAIN(TestFolderRights)
#include "test_folder_rights.moc"
