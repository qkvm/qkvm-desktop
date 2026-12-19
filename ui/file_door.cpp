#include "file_door.h"

#include <algorithm>
#include <exception>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QSet>
#include <QTimer>

#include <qt_windows.h>

using namespace Qt::StringLiterals;

namespace qkvm::ui {

namespace {

QString words(const char* text)
{
    return QCoreApplication::translate("Files", text);
}

} // namespace

QString suggestedFileName(bool encrypted)
{
    return u"qkvm-%1.%2"_s.arg(QDate::currentDate().toString(Qt::ISODate), encrypted ? u"qkvm"_s : u"json"_s);
}

QString asWindowsTakesIt(const QString& path)
{
    QString name = path;
    while (name.endsWith(u'.') || name.endsWith(u' ')) {
        name.chop(1);
    }
    return name;
}

QString namedAsWhatItIs(const QString& path, bool encrypted)
{
    const QLatin1StringView right = encrypted ? ".qkvm"_L1 : ".json"_L1;
    const QLatin1StringView other = encrypted ? ".json"_L1 : ".qkvm"_L1;
    // What Windows drops of a name anyway goes first: the dots and blanks at its end. (A name that
    // ends in a dot has no ending: the dot is the one of the ending it is given.)
    QString named = asWindowsTakesIt(path);
    // The other one's ending, where it stands last, is taken off; and then the right one is put
    // on where it does not end so already: "wall.qkvm.json", sealed, is "wall.qkvm".
    if (named.endsWith(other, Qt::CaseInsensitive)) {
        named = asWindowsTakesIt(named.chopped(other.size()));
    }
    return named.endsWith(right, Qt::CaseInsensitive) ? named : named + right;
}

base::Result<QByteArray> readChosenFile(const QString& path, qsizetype atMostBytes)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return base::Error{"unreadable", words("The file could not be read: %1").arg(file.errorString()).toStdString()};
    }
    // (What it holds as it is opened: a file whose reading ends before that came short.)
    const qint64 holds = file.isSequential() ? -1 : file.size();
    QByteArray text = file.read(atMostBytes + 1);
    if (file.error() != QFileDevice::NoError) {
        return base::Error{"unreadable", words("The file could not be read: %1").arg(file.errorString()).toStdString()};
    }
    if (text.size() > atMostBytes) {
        return base::Error{"too_large", words("The file is larger than anything qKVM writes.").toStdString()};
    }
    if (holds >= 0 && text.size() < std::min<qint64>(holds, atMostBytes + 1)) {
        return base::Error{"unreadable",
                           words("The file could not be read: less of it came than it holds.").toStdString()};
    }
    return text;
}

namespace {

// What Windows says of an error, in its own words.
QString windowsSays(DWORD error)
{
    LPWSTR text = nullptr;
    const DWORD length =
        FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, error, 0, reinterpret_cast<LPWSTR>(&text), 0, nullptr);
    QString said =
        length > 0 ? QString::fromWCharArray(text, static_cast<qsizetype>(length)).trimmed() : u"error %1"_s.arg(error);
    LocalFree(text);
    return said;
}

// Where nothing stands under its name, and only there: written whole beside it, under a name of its own, and then
// moved to its name by Windows, which refuses a name that is taken at that moment (no copy, no replace).
base::Result<void> placedWhereNothingIs(const QString& path, const QByteArray& text)
{
    const QFileInfo info(path);
    const std::wstring target = QDir::toNativeSeparators(info.absoluteFilePath()).toStdWString();
    const auto unwritten = [](const QString& why) {
        return base::Error{"unwritten", words("The file could not be written: %1").arg(why).toStdString()};
    };
    const auto lastSaid = [] { return windowsSays(GetLastError()); };
    std::wstring part;
    HANDLE out = INVALID_HANDLE_VALUE;
    for (int tries = 0; tries < 8 && out == INVALID_HANDLE_VALUE; ++tries) {
        part = QDir::toNativeSeparators(
                   info.absoluteDir().filePath(u"%1.%2.part"_s.arg(info.fileName())
                                                   .arg(QRandomGenerator::system()->generate64(), 16, 16, QChar(u'0'))))
                   .toStdWString();
        out = CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (out == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_EXISTS) {
            return unwritten(lastSaid());
        }
    }
    if (out == INVALID_HANDLE_VALUE) {
        return unwritten(lastSaid());
    }
    bool whole = true;
    for (qsizetype at = 0; whole && at < text.size();) {
        const auto some = static_cast<DWORD>(std::min<qsizetype>(text.size() - at, qsizetype{1} << 20));
        DWORD wrote = 0;
        whole = WriteFile(out, text.constData() + at, some, &wrote, nullptr) != FALSE && wrote == some;
        at += wrote;
    }
    whole = whole && FlushFileBuffers(out) != FALSE;
    const QString why = whole ? QString() : lastSaid();
    CloseHandle(out);
    if (!whole) {
        DeleteFileW(part.c_str());
        return unwritten(why);
    }
    if (MoveFileExW(part.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE) {
        return {};
    }
    const DWORD failed = GetLastError();
    const QString failure = windowsSays(failed);
    DeleteFileW(part.c_str());
    if (const DWORD there = GetFileAttributesW(target.c_str()); there != INVALID_FILE_ATTRIBUTES) {
        if ((there & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            return base::Error{"folder_there", {}};
        }
        if (failed == ERROR_ALREADY_EXISTS || failed == ERROR_FILE_EXISTS) {
            return base::Error{"file_there", {}};
        }
    }
    return unwritten(failure);
}

} // namespace

base::Result<void> writeWholeFile(const QString& path, const QByteArray& text, Placing placing)
{
    if (placing == Placing::WhereNothingIs) {
        return placedWhereNothingIs(path, text);
    }
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(text) != text.size() || !out.commit()) {
        return base::Error{"unwritten",
                           words("The file could not be written: %1").arg(out.errorString()).toStdString()};
    }
    return {};
}

namespace {

// What is under way beside the window in the whole program: how many files, and the names of those that are being
// written. Held by every thread that works too, so that it outlasts the program's own end, which does not wait for
// them.
struct UnderWay {
    std::mutex lock;
    int works = 0;
    QSet<QString> writing;
};

std::shared_ptr<UnderWay> underWay()
{
    static const std::shared_ptr<UnderWay> one = std::make_shared<UnderWay>();
    return one;
}

// A name as Windows takes it, the same however it is written: whole, and in one case.
QString placeOf(const QString& path)
{
    return QDir::cleanPath(QFileInfo(asWindowsTakesIt(path)).absoluteFilePath()).toCaseFolded();
}

// The place a file is written at as Windows finds it (B2 of the release review of 0.4.0): its folder's whole name as
// Windows resolves it through a handle, which is the same for a junction or a link to it, a drive that subst or a
// mapping to a share gives, and the long form after \\?\, and the file's own name, both in one case. Empty
// where the folder cannot be opened: the name as it is written then holds alone. On the thread that writes, as it
// asks the place, which may not answer. (Not a file's other names: its short name, a hard link to it.)
QString foundPlaceOf(const QString& path)
{
    const QString absolute = QDir::isRelativePath(path) ? QFileInfo(path).absoluteFilePath() : path;
    const QString whole = QDir::toNativeSeparators(asWindowsTakesIt(absolute));
    const qsizetype cut = whole.lastIndexOf(QChar(0x5C));
    if (cut <= 0 || cut == whole.size() - 1) {
        return {};
    }
    QString folder = whole.left(cut);
    if (folder.endsWith(u':')) {
        folder += QChar(0x5C);
    }
    const auto handleOn = [](const QString& name) {
        const std::wstring opened = name.toStdWString();
        return CreateFileW(opened.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    };
    HANDLE held = handleOn(folder);
    // (A share's own root is opened with the separator after it.)
    if (held == INVALID_HANDLE_VALUE && !folder.endsWith(QChar(0x5C))) {
        held = handleOn(folder + QChar(0x5C));
    }
    if (held == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::vector<wchar_t> found(32768);
    const DWORD length = GetFinalPathNameByHandleW(held, found.data(), static_cast<DWORD>(found.size()),
                                                   FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(held);
    if (length == 0 || length >= found.size()) {
        return {};
    }
    return (QString::fromWCharArray(found.data(), static_cast<qsizetype>(length)) + QChar(0x5C) + whole.mid(cut + 1))
        .toCaseFolded();
}

base::Error placeBusy()
{
    return base::Error{"place_busy", words("Earlier file work at this place has not ended: a file is still being "
                                           "written there. Try again once it has, or choose another name.")
                                         .toStdString()};
}

// A file's work, taken where there is room for it, and given back by the thread that did it once it has ended.
base::Result<void> take(UnderWay& under, const QString& place)
{
    const std::lock_guard held(under.lock);
    if (!place.isEmpty() && under.writing.contains(place)) {
        return placeBusy();
    }
    if (under.works >= mostFileWorks) {
        return base::Error{"files_busy",
                           words("Earlier file work has not ended: qKVM is still waiting for places that did not "
                                 "answer, and starts no more file work until one of them has. Try again later.")
                               .toStdString()};
    }
    ++under.works;
    if (!place.isEmpty()) {
        under.writing.insert(place);
    }
    return {};
}

void giveBack(UnderWay& under, const QString& place)
{
    const std::lock_guard held(under.lock);
    --under.works;
    if (!place.isEmpty()) {
        under.writing.remove(place);
    }
}

// The place as Windows finds it (foundPlaceOf), taken by a write beside the one as it is written, which its work holds
// already; and let go of once the write is over. Nothing where it was not found.
base::Result<void> takeFound(UnderWay& under, const QString& found)
{
    if (found.isEmpty()) {
        return {};
    }
    const std::lock_guard held(under.lock);
    if (under.writing.contains(found)) {
        return placeBusy();
    }
    under.writing.insert(found);
    return {};
}

void giveBackFound(UnderWay& under, const QString& found)
{
    if (!found.isEmpty()) {
        const std::lock_guard held(under.lock);
        under.writing.remove(found);
    }
}

// `due`, through `context`, once the steady clock has come to `deadline`, and not before: a timer that comes early
// (Windows' timers may) waits again for what is left.
void atTheDeadline(const QPointer<QObject>& context, std::chrono::steady_clock::time_point deadline,
                   const std::shared_ptr<std::function<void()>>& due)
{
    if (context == nullptr) {
        return;
    }
    const auto left =
        std::max(std::chrono::milliseconds(0),
                 std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()));
    QTimer::singleShot(left, Qt::PreciseTimer, context, [context, deadline, due] {
        if (std::chrono::steady_clock::now() < deadline) {
            atTheDeadline(context, deadline, due);
            return;
        }
        (*due)();
    });
}

// The work, on a thread of its own, detached, which holds only what it was handed: a program that ends meanwhile does
// not wait for a share that does not answer. Its room is given back however it ends. False where no thread could be
// had (its room given back then too). (Each work says what came of it, also where its reading or writing stopped on an
// error that was thrown; what reaches here met one as it was telling that, memory gone, and the log keeps it.)
bool besideTheWindow(const std::shared_ptr<UnderWay>& under, const QString& place, std::function<void()> work)
{
    try {
        std::thread([under, place, work = std::move(work)] {
            try {
                work();
            } catch (const std::exception& failed) {
                qWarning("File work beside the window could not say what came of it: %s", failed.what());
            }
            giveBack(*under, place);
        }).detach();
        return true;
    } catch (const std::exception&) {
        giveBack(*under, place);
        return false;
    }
}

const char* const notAnswered =
    QT_TRANSLATE_NOOP("Files", "The file did not come: the place it is kept did not answer within a minute. Choose it "
                               "again, or copy it to this PC first.");
const char* const readingStopped = QT_TRANSLATE_NOOP("Files", "The file could not be read: its reading stopped on an "
                                                              "error. Choose it again, or copy it to this PC first.");
// (Said where a write stopped on an error that was thrown: whether it was put in place by then is not known.)
const char* const writingStopped =
    QT_TRANSLATE_NOOP("Files", "The file may or may not be kept: its writing stopped on an error before it could say. "
                               "Look at the place before you count on the file.");

} // namespace

int fileWorksUnderWay()
{
    const std::shared_ptr<UnderWay> under = underWay();
    const std::lock_guard held(under->lock);
    return under->works;
}

struct FileWork::State {
    // (On the steady clock: by when what came is taken.)
    std::chrono::steady_clock::time_point deadline;
    // (On the interface thread alone.)
    bool told = false;
};

void FileWork::giveUp()
{
    m_state->told = true;
}

base::Result<std::shared_ptr<FileWork>> readBeside(const FileDoor& door, QObject* context, const QString& path,
                                                   qsizetype atMostBytes,
                                                   std::function<void(const base::Result<QByteArray>&)> done)
{
    std::function<base::Result<QByteArray>(const QString&, qsizetype)> read = door.read;
    if (!read) {
        read = &readChosenFile;
    }
    const std::shared_ptr<UnderWay> under = underWay();
    if (base::Result<void> room = take(*under, {}); !room) {
        return room.error();
    }
    auto state = std::make_shared<FileWork::State>();
    state->deadline = std::chrono::steady_clock::now() + door.within;
    auto tell = std::make_shared<std::function<void(const base::Result<QByteArray>&)>>(std::move(done));
    const QPointer<QObject> here(context);
    const auto late = [] {
        return base::Result<QByteArray>(base::Error{"not_answered", words(notAnswered).toStdString()});
    };
    const bool started =
        besideTheWindow(under, {}, [read = std::move(read), path, atMostBytes, state, tell, here, late] {
            base::Result<QByteArray> came = [&]() -> base::Result<QByteArray> {
                try {
                    return read(path, atMostBytes);
                } catch (const std::exception&) {
                    return base::Error{"unreadable", words(readingStopped).toStdString()};
                }
            }();
            // (What comes after its time is dropped here already, and its bytes with it.)
            if (std::chrono::steady_clock::now() > state->deadline) {
                came = late();
            }
            QCoreApplication* const application = QCoreApplication::instance();
            if (application == nullptr) {
                return;
            }
            QMetaObject::invokeMethod(
                application,
                [state, tell, here, late, came = std::move(came)] {
                    if (here == nullptr || state->told) {
                        return;
                    }
                    state->told = true;
                    (*tell)(std::chrono::steady_clock::now() > state->deadline ? late() : came);
                },
                Qt::QueuedConnection);
        });
    if (!started) {
        return base::Error{"unreadable",
                           words("The file could not be read: no thread could be had for it.").toStdString()};
    }
    atTheDeadline(here, state->deadline, std::make_shared<std::function<void()>>([state, tell, late] {
                      if (std::exchange(state->told, true)) {
                          return;
                      }
                      (*tell)(late());
                  }));
    return std::make_shared<FileWork>(state);
}

base::Result<void> writeBeside(const FileDoor& door, QObject* context, const QString& path, FileWriting writing)
{
    std::function<base::Result<void>(const QString&, const QByteArray&, Placing)> write = door.write;
    if (!write) {
        write = &writeWholeFile;
    }
    const std::shared_ptr<UnderWay> under = underWay();
    const QString place = placeOf(path);
    if (base::Result<void> room = take(*under, place); !room) {
        return room;
    }
    // (On the interface thread alone: whether it has ended, by then.)
    auto ended = std::make_shared<bool>(false);
    auto tell = std::make_shared<std::function<void(const base::Result<void>&)>>(std::move(writing.ended));
    const QPointer<QObject> here(context);
    const bool started = besideTheWindow(under, place,
                                         [write = std::move(write), bytes = std::move(writing.bytes),
                                          placing = writing.placing, path, under, ended, tell, here] {
                                             base::Result<void> came;
                                             QString found;
                                             bool holdsFound = false;
                                             try {
                                                 found = foundPlaceOf(path);
                                                 if (base::Result<void> room = takeFound(*under, found); !room) {
                                                     came = room.error();
                                                 } else {
                                                     holdsFound = true;
                                                     if (base::Result<QByteArray> made = bytes(); !made) {
                                                         came = made.error();
                                                     } else {
                                                         came = write(path, made.value(), placing);
                                                     }
                                                 }
                                             } catch (const std::exception&) {
                                                 came = base::Error{"untold", words(writingStopped).toStdString()};
                                             }
                                             if (holdsFound) {
                                                 giveBackFound(*under, found);
                                             }
                                             QCoreApplication* const application = QCoreApplication::instance();
                                             if (application == nullptr) {
                                                 return;
                                             }
                                             QMetaObject::invokeMethod(
                                                 application,
                                                 [ended, tell, here, came = std::move(came)] {
                                                     *ended = true;
                                                     if (here != nullptr && *tell) {
                                                         (*tell)(came);
                                                     }
                                                 },
                                                 Qt::QueuedConnection);
                                         });
    if (!started) {
        return base::Error{"unwritten",
                           words("The file could not be written: no thread could be had for it.").toStdString()};
    }
    if (writing.overdue) {
        atTheDeadline(here, std::chrono::steady_clock::now() + door.within,
                      std::make_shared<std::function<void()>>([ended, overdue = std::move(writing.overdue)] {
                          if (!*ended) {
                              overdue();
                          }
                      }));
    }
    return {};
}

QString saidOfAPlaceThatHasNotAnswered()
{
    return words("The place the file is to be kept has not answered for a minute. The file may still be kept there: "
                 "qKVM goes on waiting for it while the rest of the window works, and says in this window's corner "
                 "what came of it. This box can be closed meanwhile.");
}

QString saidOfAFileThatWasKept(bool encrypted, const QString& name)
{
    if (!name.isEmpty()) {
        return encrypted
                   ? words("Exported to %1. The file opens with its passphrase only: keep the two apart.").arg(name)
                   : words("Exported to %1, without passwords").arg(name);
    }
    return encrypted ? words("Exported. The file opens with its passphrase only: keep the two apart.")
                     : words("Exported, without passwords");
}

} // namespace qkvm::ui
