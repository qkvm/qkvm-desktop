#include "profile_lock.h"

#include <string>
#include <utility>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

// Windows' own header.
#include <windows.h>

#include <qkvm/base/write_under_way.h>

namespace qkvm::ui {

namespace {

// The file's bytes that are locked: the first by the copy that writes the profile, the second by that copy once it is
// ending. (The file is empty: Windows locks what is past a file's end too.)
constexpr DWORD writes = 0;
constexpr DWORD ends = 1;
constexpr DWORD lookAgainMs = 50;

// One of them, exclusively, at once or not at all: a lock Windows takes back from a program that ends.
bool locked(HANDLE file, DWORD byte)
{
    OVERLAPPED at{};
    at.Offset = byte;
    return LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at) != FALSE;
}

// The copy that holds the first is ending. (Asked for by taking the second for a moment: mark() tries again.)
bool itsHolderEnds(HANDLE file)
{
    if (!locked(file, ends)) {
        return true;
    }
    OVERLAPPED at{};
    at.Offset = ends;
    UnlockFileEx(file, 0, 1, 0, &at);
    return false;
}

void mark(HANDLE file)
{
    for (int tries = 0; tries < 20 && !locked(file, ends); ++tries) {
        Sleep(10);
    }
}

} // namespace

ProfileLock::ProfileLock(const QString& file, std::chrono::milliseconds forOneThatEnds)
    : m_folder(QDir::toNativeSeparators(QFileInfo(file).absolutePath()))
{
    // (A first start: the folder is made here, as the settings' first writing would make it.)
    if (!QDir().mkpath(QFileInfo(file).absolutePath())) {
        m_error = ERROR_PATH_NOT_FOUND;
        return;
    }
    const std::wstring path = QDir::toNativeSeparators(file).toStdWString();
    // Opened for the lock alone, by any copy (that is how a later one asks for it); nobody may delete it meanwhile.
    const HANDLE opened = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (opened == INVALID_HANDLE_VALUE) {
        m_error = GetLastError();
        return;
    }
    const auto until = std::chrono::steady_clock::now() + forOneThatEnds;
    bool lookedAgain = false;
    while (!locked(opened, writes)) {
        m_error = GetLastError();
        m_held = m_error == ERROR_LOCK_VIOLATION;
        m_ending = m_held && itsHolderEnds(opened);
        // (One that seems to run is looked at once more: it may have come to its end between the two looks.)
        const bool over = !m_held || (!m_ending && std::exchange(lookedAgain, true));
        if (over || std::chrono::steady_clock::now() >= until) {
            CloseHandle(opened);
            return;
        }
        Sleep(lookAgainMs);
    }
    m_error = 0;
    m_held = false;
    m_ending = false;
    m_file = opened;
}

ProfileLock::~ProfileLock()
{
    if (m_file == nullptr) {
        return;
    }
    if (base::WriteUnderWay::any()) {
        mark(static_cast<HANDLE>(m_file));
        return; // (Windows lets go of both with the process, which goes as soon as that is written: ui::LastEnd.)
    }
    // (Closing the handle lets the lock go.)
    CloseHandle(static_cast<HANDLE>(m_file));
}

QString ProfileLock::whyNot() const
{
    if (taken()) {
        return {};
    }
    if (m_ending) {
        return QCoreApplication::translate("ProfileLock",
                                           "qKVM was quit a moment ago and is still writing its files. Wait a "
                                           "moment, then start qKVM again.");
    }
    if (m_held) {
        return QCoreApplication::translate("ProfileLock",
                                           "qKVM is already running for this Windows account, in another Windows "
                                           "session (this account is signed in twice, at this PC and by Remote "
                                           "Desktop, for one). Quit it there, or go back to that session.");
    }
    return QCoreApplication::translate("ProfileLock",
                                       "qKVM cannot start: Windows did not let it see whether another copy of qKVM "
                                       "writes its settings (error %1). It could not see whether one runs for this "
                                       "Windows account in another session. Check the folder %2, then start qKVM "
                                       "again.")
        .arg(m_error)
        .arg(m_folder);
}

} // namespace qkvm::ui
