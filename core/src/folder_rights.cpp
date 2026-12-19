#include <qkvm/core/folder_rights.h>

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QObject>
#include <QRandomGenerator>

#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {
namespace {

QString words(const char* text)
{
    return QCoreApplication::translate("ProgramFolder", text);
}

// Who is trusted, read once for a walk (the outside review of 0.4.0, F4): whoever runs this program, as Windows' token
// says it (a TOKEN_USER), SYSTEM, the administrators and TrustedInstaller (Windows' own, which owns a drive's root);
// and the two that name an owner, OWNER RIGHTS, the owner's own rights, and CREATOR OWNER, the rights whoever makes a
// file or folder in it has on that. `read`: false where any of it could not be made. (Windows compares them through
// pointers to what it may change: so they are held, though nothing changes them.)
struct Trusted {
    std::vector<unsigned char> user;
    mutable std::array<unsigned char, SECURITY_MAX_SID_SIZE> system{};
    mutable std::array<unsigned char, SECURITY_MAX_SID_SIZE> administrators{};
    mutable std::array<unsigned char, SECURITY_MAX_SID_SIZE> creatorOwner{};
    mutable std::array<unsigned char, SECURITY_MAX_SID_SIZE> ownerRights{};
    mutable std::vector<unsigned char> installer;
    bool read = false;

    // The owner must be one of these, as it may always change the list.
    bool owns(PSID sid) const
    {
        return EqualSid(sid, reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid) != FALSE ||
               EqualSid(sid, system.data()) != FALSE || EqualSid(sid, administrators.data()) != FALSE ||
               EqualSid(sid, installer.data()) != FALSE;
    }
    // An entry may also name the owner (OWNER RIGHTS, CREATOR OWNER): trusted as the owner is.
    bool entry(PSID sid) const
    {
        return owns(sid) || EqualSid(sid, ownerRights.data()) != FALSE || EqualSid(sid, creatorOwner.data()) != FALSE;
    }
};

bool wellKnown(WELL_KNOWN_SID_TYPE kind, std::array<unsigned char, SECURITY_MAX_SID_SIZE>& into)
{
    DWORD size = static_cast<DWORD>(into.size());
    return CreateWellKnownSid(kind, nullptr, into.data(), &size) != FALSE;
}

Trusted trustedOfThisProgram()
{
    Trusted trusted;
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) == FALSE) {
        return trusted;
    }
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    trusted.user.resize(size);
    if (size < sizeof(TOKEN_USER) || GetTokenInformation(token, TokenUser, trusted.user.data(), size, &size) == FALSE) {
        trusted.user.clear();
    }
    CloseHandle(token);
    PSID installer = nullptr;
    if (!trusted.user.empty() && wellKnown(WinLocalSystemSid, trusted.system) &&
        wellKnown(WinBuiltinAdministratorsSid, trusted.administrators) &&
        wellKnown(WinCreatorOwnerSid, trusted.creatorOwner) &&
        wellKnown(WinCreatorOwnerRightsSid, trusted.ownerRights) &&
        ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464", &installer) !=
            FALSE) {
        const auto* bytes = static_cast<const unsigned char*>(installer);
        trusted.installer.assign(bytes, bytes + GetLengthSid(installer));
        trusted.read = true;
    }
    LocalFree(installer);
    return trusted;
}

// What changes a file or a folder: writes to a file or adds to a folder, appends or adds a folder, its extended
// attributes or attributes, takes it or a thing in it away, or changes its list or its owner.
constexpr ACCESS_MASK changesItself = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_WRITE_EA | FILE_DELETE_CHILD |
                                      FILE_WRITE_ATTRIBUTES | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE |
                                      GENERIC_ALL;
// What lets another account put another folder in the place of one in a folder above: take a thing in it away, change
// its list or its owner (or what gives every right), as Setup reads the folders above its own.
constexpr ACCESS_MASK replacesWithin =
    FILE_DELETE_CHILD | WRITE_DAC | WRITE_OWNER | ACCESS_SYSTEM_SECURITY | MAXIMUM_ALLOWED | GENERIC_ALL;

// Its owner trusted, and no entry that allows an untrusted account any of `changes`; `itselfOnly`: an inherit-only
// entry, which only what is made in it takes, does not count.
ChangedBy judge(const Trusted& trusted, PSECURITY_DESCRIPTOR held, ACCESS_MASK changes, bool itselfOnly)
{
    if (held == nullptr || !trusted.read) {
        return ChangedBy::NotRead;
    }
    PSID owner = nullptr;
    BOOL ownerDefaulted = FALSE;
    PACL entries = nullptr;
    BOOL listed = FALSE;
    BOOL listDefaulted = FALSE;
    if (IsValidSecurityDescriptor(held) == FALSE ||
        GetSecurityDescriptorOwner(held, &owner, &ownerDefaulted) == FALSE ||
        GetSecurityDescriptorDacl(held, &listed, &entries, &listDefaulted) == FALSE) {
        return ChangedBy::NotRead;
    }
    bool only = owner != nullptr && trusted.owns(owner) && listed != FALSE && entries != nullptr;
    for (DWORD index = 0; only && index < entries->AceCount; ++index) {
        void* entry = nullptr;
        if (GetAce(entries, index, &entry) == FALSE) {
            only = false;
        } else if (const auto* header = static_cast<const ACE_HEADER*>(entry);
                   itselfOnly && (header->AceFlags & INHERIT_ONLY_ACE) != 0) {
            continue;
        } else if (header->AceType == ACCESS_ALLOWED_ACE_TYPE) {
            auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(entry);
            only = (allowed->Mask & changes) == 0 || trusted.entry(&allowed->SidStart);
        } else {
            // (What an entry that refuses takes away is never more than another let; one of another kind is not
            // read here, and counts against it.)
            only = header->AceType == ACCESS_DENIED_ACE_TYPE;
        }
    }
    return only ? ChangedBy::OnlyYou : ChangedBy::Others;
}

std::wstring native(const QString& path)
{
    return QDir::toNativeSeparators(path).toStdWString();
}

ChangedBy changedByOf(const Trusted& trusted, const QString& path)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (path.isEmpty() || GetNamedSecurityInfoW(native(path).c_str(), SE_FILE_OBJECT,
                                                OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, nullptr,
                                                nullptr, nullptr, nullptr, &descriptor) != ERROR_SUCCESS) {
        return ChangedBy::NotRead;
    }
    const ChangedBy said = judge(trusted, descriptor, changesItself, false);
    LocalFree(descriptor);
    return said;
}

// A file or a folder in a copy's folder, as it is itself, through a handle that does not follow a link. A link (a
// junction, a symbolic link: what names another place) is no part of the copy: what it leads to lies under other
// folders, which are not judged with the copy's, so it is taken as could not be read, and the notice says so (the
// outside review of 0.4.0, B3). (What is kept another way but names no other place, as a file OneDrive keeps in the
// cloud, is read as a file.)
ChangedBy withinOf(const Trusted& trusted, const QString& path)
{
    const HANDLE held = CreateFileW(native(path).c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (held == INVALID_HANDLE_VALUE) {
        return ChangedBy::NotRead;
    }
    FILE_ATTRIBUTE_TAG_INFO kind{};
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const bool readable =
        GetFileInformationByHandleEx(held, FileAttributeTagInfo, &kind, sizeof(kind)) != FALSE &&
        ((kind.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0 || !IsReparseTagNameSurrogate(kind.ReparseTag)) &&
        GetSecurityInfo(held, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, nullptr, nullptr,
                        nullptr, nullptr, &descriptor) == ERROR_SUCCESS;
    CloseHandle(held);
    if (!readable) {
        return ChangedBy::NotRead;
    }
    const ChangedBy said = judge(trusted, descriptor, changesItself, false);
    LocalFree(descriptor);
    return said;
}

// A folder above as it is itself, a link as the link (its rights read through a handle that does not follow it).
ChangedBy aboveOf(const Trusted& trusted, const QString& path)
{
    const QString cleaned = QDir::cleanPath(path);
    const HANDLE held =
        CreateFileW(native(cleaned).c_str(), READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (cleaned.isEmpty() || held == INVALID_HANDLE_VALUE) {
        return ChangedBy::NotRead;
    }
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const DWORD got = GetSecurityInfo(held, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                      nullptr, nullptr, nullptr, nullptr, &descriptor);
    CloseHandle(held);
    if (got != ERROR_SUCCESS) {
        return ChangedBy::NotRead;
    }
    // (A drive's root lies in no folder: it cannot be renamed.)
    const ChangedBy said = judge(trusted, descriptor, replacesWithin | (QDir(cleaned).isRoot() ? 0 : DELETE), true);
    LocalFree(descriptor);
    return said;
}

// The whole name of a folder as Windows resolves it, through no junction or link; empty where it is not there, or not
// said as a name on a drive.
QString resolved(const QString& folder)
{
    const HANDLE held = CreateFileW(native(folder).c_str(), FILE_READ_ATTRIBUTES,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (held == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::vector<wchar_t> name(32768);
    const DWORD length = GetFinalPathNameByHandleW(held, name.data(), static_cast<DWORD>(name.size()),
                                                   FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(held);
    if (length == 0 || length >= name.size()) {
        return {};
    }
    const QString path = QString::fromWCharArray(name.data(), static_cast<qsizetype>(length));
    const QString prefix = u"\\\\?\\"_s;
    if (!path.startsWith(prefix) || path.size() < prefix.size() + 3 || path.at(prefix.size() + 1) != u':') {
        return {};
    }
    return QDir::fromNativeSeparators(path.mid(prefix.size()));
}

// From `from` up to its drive's root, each folder judged as one above; the first that others may change, or whose
// rights could not be read.
ProgramFolder aboveFrom(const Trusted& trusted, const QString& from, const std::atomic<bool>* stop)
{
    QString at = QDir::cleanPath(from);
    while (!at.isEmpty() && (stop == nullptr || !stop->load())) {
        if (const ChangedBy said = aboveOf(trusted, at); said != ChangedBy::OnlyYou) {
            return {said, QDir::toNativeSeparators(at), true};
        }
        const QString up = QFileInfo(at).absolutePath();
        at = QDir(at).isRoot() || up == at ? QString() : QDir::cleanPath(up);
    }
    return {};
}

ProgramFolder walk(const QString& folder, const std::atomic<bool>* stop)
{
    const Trusted trusted = trustedOfThisProgram();
    if (const ChangedBy said = changedByOf(trusted, folder); said != ChangedBy::OnlyYou) {
        return {said, QDir::toNativeSeparators(folder)};
    }
    // (Every file and folder in it, hidden ones too, each as it is itself; a link in it is not read, withinOf.)
    QDirIterator each(folder, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                      QDirIterator::Subdirectories);
    while (each.hasNext() && (stop == nullptr || !stop->load())) {
        const QString path = each.next();
        if (const ChangedBy said = withinOf(trusted, path); said != ChangedBy::OnlyYou) {
            return {said, QDir::toNativeSeparators(path)};
        }
    }
    // And the folders above it, up to the drive's root: whoever may take it away from one of them, or rename one, may
    // put another folder with other files in its place (the outside security review of 0.4.0, F1). As Windows resolves
    // it, and, where its path goes through a junction or a link, as its path says it too, from itself up (the link
    // itself may be put elsewhere).
    const QString real = resolved(folder);
    if (const QString parent = QFileInfo(real.isEmpty() ? folder : real).absolutePath();
        parent != QDir::cleanPath(real.isEmpty() ? folder : real)) {
        if (ProgramFolder found = aboveFrom(trusted, parent, stop); found.by != ChangedBy::OnlyYou) {
            return found;
        }
    }
    if (!real.isEmpty() && QDir::cleanPath(real).compare(QDir::cleanPath(QFileInfo(folder).absoluteFilePath()),
                                                         Qt::CaseInsensitive) != 0) {
        if (ProgramFolder found = aboveFrom(trusted, QFileInfo(folder).absoluteFilePath(), stop);
            found.by != ChangedBy::OnlyYou) {
            return found;
        }
    }
    return {};
}

// What a walk on a thread of its own hands back: said only where the one it is said to is still there.
struct Later {
    std::mutex held;
    bool gone = false;
    std::atomic<bool> stop{false};
};

} // namespace

ChangedBy changedByDescriptor(void* descriptor)
{
    return judge(trustedOfThisProgram(), descriptor, changesItself, false);
}

ChangedBy aboveChangedByDescriptor(void* descriptor, bool renamable)
{
    return judge(trustedOfThisProgram(), descriptor, replacesWithin | (renamable ? DELETE : 0), true);
}

ChangedBy changedBy(const QString& path)
{
    return changedByOf(trustedOfThisProgram(), path);
}

ChangedBy aboveChangedBy(const QString& path)
{
    return aboveOf(trustedOfThisProgram(), path);
}

ProgramFolder programFolderChangedBy(const QString& folder)
{
    return walk(folder, nullptr);
}

ProgramFolder foldersUpChangedBy(const QString& folder)
{
    QString from = QDir::cleanPath(QFileInfo(folder).absoluteFilePath());
    while (!QFileInfo::exists(from) && !QDir(from).isRoot()) {
        from = QFileInfo(from).absolutePath();
    }
    // (As a copy's folders above it are walked: as Windows resolves it, and, where that is another, as its path says
    // it too.)
    const Trusted trusted = trustedOfThisProgram();
    const QString real = resolved(from);
    if (ProgramFolder found = aboveFrom(trusted, real.isEmpty() ? from : real, nullptr);
        found.by != ChangedBy::OnlyYou) {
        return found;
    }
    if (!real.isEmpty() && QDir::cleanPath(real).compare(from, Qt::CaseInsensitive) != 0) {
        return aboveFrom(trusted, from, nullptr);
    }
    return {};
}

void programFolderChangedByLater(const QString& folder, QObject* receiver, std::function<void(ProgramFolder)> done)
{
    auto later = std::make_shared<Later>();
    // (Its end is told from the receiver's own thread, as it goes: under the same lock as the walk's answer is handed
    // over, so that nothing is handed to it once it is going; what was handed and waits goes with it.)
    QObject::connect(receiver, &QObject::destroyed, [later] {
        const std::scoped_lock gone(later->held);
        later->gone = true;
        later->stop = true;
    });
    std::thread([later, folder, receiver, done = std::move(done)]() mutable {
        const ProgramFolder found = walk(folder, &later->stop);
        const std::scoped_lock handing(later->held);
        if (!later->gone) {
            QMetaObject::invokeMethod(receiver, [done = std::move(done), found] { done(found); }, Qt::QueuedConnection);
        }
    }).detach();
}

QString newPrivateFolder(const QString& in, const QString& prefix)
{
    const Trusted trusted = trustedOfThisProgram();
    LPWSTR me = nullptr;
    if (!trusted.read ||
        ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(trusted.user.data())->User.Sid, &me) == FALSE) {
        return {};
    }
    const std::wstring list = L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;" + std::wstring(me) + L")";
    LocalFree(me);
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(list.c_str(), SDDL_REVISION_1, &descriptor, nullptr) ==
        FALSE) {
        return {};
    }
    SECURITY_ATTRIBUTES made{};
    made.nLength = sizeof(made);
    made.lpSecurityDescriptor = descriptor;
    static constexpr char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    QString folder;
    for (int tried = 0; tried < 16 && folder.isEmpty(); ++tried) {
        QString name = prefix;
        for (int at = 0; at < 6; ++at) {
            name += QChar::fromLatin1(letters[QRandomGenerator::system()->bounded(int(sizeof(letters) - 1))]);
        }
        const QString path = QDir(in).filePath(name);
        if (CreateDirectoryW(native(path).c_str(), &made) != FALSE) {
            folder = path;
        } else if (GetLastError() != ERROR_ALREADY_EXISTS) {
            break;
        }
    }
    LocalFree(descriptor);
    return folder;
}

QString programFolderNotice(const ProgramFolder& folder)
{
    // (The way to set it right is a new folder, with the ZIP unpacked again: one moved keeps what rights its files were
    // given of their own, the outside review of 0.4.0, F15.)
    switch (folder.by) {
    case ChangedBy::OnlyYou:
        break;
    case ChangedBy::Others:
        return (folder.above ? words("Other accounts of this PC can put another folder in the place of the one this "
                                     "copy of qKVM runs from, through a folder above it (%1), and so change what it "
                                     "runs as you. Unpack the ZIP again into a new folder that only your account can "
                                     "change, such as one in your user folder, and start qKVM from there.")
                             : words("Other accounts of this PC can change the folder this copy of qKVM runs from, or "
                                     "a file in it (%1), and so what it runs as you. Unpack the ZIP again into a new "
                                     "folder that only your account can change, such as one in your user folder, and "
                                     "start qKVM from there."))
            .arg(folder.path);
    case ChangedBy::NotRead:
        return words("Whether other accounts of this PC can change the folder this copy of qKVM runs from could not be "
                     "read (%1). Unpack the ZIP again into a new folder that only your account can change, such as one "
                     "in your user folder, and start qKVM from there.")
            .arg(folder.path);
    }
    return {};
}

void programFolderNoticeAtStart(bool fromTheZip, const QString& folder, QObject* receiver,
                                std::function<void(const QString&)> tell)
{
    if (!fromTheZip) {
        QMetaObject::invokeMethod(receiver, [tell = std::move(tell)] { tell(QString()); }, Qt::QueuedConnection);
        return;
    }
    // (Its words made on the receiver's thread, the interface's, where they are translated.)
    programFolderChangedByLater(
        folder, receiver, [tell = std::move(tell)](const ProgramFolder& found) { tell(programFolderNotice(found)); });
}

} // namespace qkvm::core
