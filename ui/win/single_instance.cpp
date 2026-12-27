#include "single_instance.h"

#include <optional>
#include <string>
#include <vector>

#include <QByteArray>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QThread>

// Windows' own headers; the first has to come first.
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

using namespace Qt::StringLiterals;

namespace qkvm::ui {

namespace {

// All that one copy says to another, and how long the other is waited for at each step. (A pipe
// hands nothing over until the other end reads: a first copy that is busy for longer than this is
// not told, and the later copy ends all the same.)
constexpr char showYourself[] = "show\n";
constexpr int waitMs = 2000;
// How often a pipe that is not there yet is looked for within that wait.
constexpr unsigned long lookAgainMs = 50;
// More than this is nothing a copy of the program says.
constexpr qint64 longestSaying = 64;

// A token's Windows user, as Windows names it (a SID: "S-1-5-21-..."); empty where it did not say.
std::wstring userOf(HANDLE token)
{
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> user(size);
    std::wstring sid;
    LPWSTR named = nullptr;
    if (size >= sizeof(TOKEN_USER) && GetTokenInformation(token, TokenUser, user.data(), size, &size) != FALSE &&
        ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &named) != FALSE) {
        sid = named;
        LocalFree(named);
    }
    return sid;
}

// This process's Windows user; empty where Windows did not say.
std::wstring thisUsersSid()
{
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) == FALSE) {
        return {};
    }
    std::wstring sid = userOf(token);
    CloseHandle(token);
    return sid;
}

// Who runs a process: its Windows user, where Windows lets this copy read its token; nothing where it does not.
std::optional<QString> whoRuns(DWORD process)
{
    const HANDLE opened = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process);
    if (opened == nullptr) {
        return std::nullopt;
    }
    HANDLE token = nullptr;
    std::optional<QString> user;
    if (OpenProcessToken(opened, TOKEN_QUERY, &token) != FALSE) {
        const std::wstring sid = userOf(token);
        if (!sid.empty()) {
            user = QString::fromStdWString(sid);
        }
        CloseHandle(token);
    }
    CloseHandle(opened);
    return user;
}

} // namespace

unsigned long SingleInstance::serverOfThisUser(void* pipe)
{
    ULONG server = 0;
    if (pipe == nullptr || pipe == INVALID_HANDLE_VALUE ||
        GetNamedPipeServerProcessId(static_cast<HANDLE>(pipe), &server) == FALSE || server == 0) {
        return 0;
    }
    return serverIfThisUsers(server, ownerOf(pipe), whoRuns(server), QString::fromStdWString(thisUsersSid()));
}

QString SingleInstance::ownerOf(void* object)
{
    if (object == nullptr || object == INVALID_HANDLE_VALUE) {
        return {};
    }
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR described = nullptr;
    QString sid;
    LPWSTR named = nullptr;
    if (GetSecurityInfo(static_cast<HANDLE>(object), SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr,
                        nullptr, nullptr, &described) == ERROR_SUCCESS &&
        owner != nullptr && ConvertSidToStringSidW(owner, &named) != FALSE) {
        sid = QString::fromWCharArray(named);
        LocalFree(named);
    }
    LocalFree(described);
    return sid;
}

unsigned long SingleInstance::serverIfThisUsers(unsigned long server, const QString& owner,
                                                const std::optional<QString>& runsAs, const QString& user)
{
    // Its owner first. Windows gives a process's number again once that process has ended: another account that keeps
    // instances of a pipe of this name, made by a program of its own that has ended (their handles held by another),
    // could wait until a process of this user has that number. Nobody but a privileged program makes a pipe whose
    // owner is another user (the second security review of 0.3.0, 10-C1).
    if (server == 0 || user.isEmpty() || owner != user) {
        return 0;
    }
    // Then who runs its server, where Windows lets this copy read that: a first copy of this account started as
    // administrator may not let a copy that runs as the person read its token, and is this account's all the same by
    // its pipe's owner (the second security review of 0.3.0, 10-C1: it was said to be somebody else's).
    return !runsAs || *runsAs == user ? server : 0;
}

QString SingleInstance::ownName(const QString& name)
{
    return name + u'-' + QString::fromStdWString(thisUsersSid());
}

SingleInstance::SingleInstance(const QString& name, QObject* parent)
    : SingleInstance(name, &SingleInstance::serverOfThisUser, parent)
{}

SingleInstance::SingleInstance(const QString& name, ServerCheck ofThisUser, QObject* parent) : QObject(parent)
{
    // Both mutexes with one list: this Windows user may do anything with them, and nobody else anything (from 0.2.0;
    // before, Windows' own list of the account's). Only waited on, never owned: SYNCHRONIZE is all a copy asks of one
    // that is there, which a list of the account's own admits even where the copy that made it runs above it.
    const std::wstring user = thisUsersSid();
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const std::wstring rules = L"D:P(A;;GA;;;" + user + L")";
    if (user.empty() || ConvertStringSecurityDescriptorToSecurityDescriptorW(rules.c_str(), SDDL_REVISION_1,
                                                                             &descriptor, nullptr) == FALSE) {
        m_cannotTell = true;
        m_error = GetLastError();
        return;
    }
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
    // This account's own, of the session of whoever is signed in ("Local"): which copy of this account is the first
    // here. Two accounts in one session (Run as different user) each have their own copy, and each its own profile
    // (outside review of 0.1.2, C3); which copy writes a profile, whatever session it runs in, is ProfileLock's.
    const std::wstring own = (u"Local\\"_s + ownName(name)).toStdWString();
    m_mutex = CreateMutexExW(&attributes, own.c_str(), 0, SYNCHRONIZE);
    const DWORD said = GetLastError();
    // The name Setup (AppMutex, and its uninstaller) and qKVM 0.1.0 to 0.1.2 look for, made too while this copy runs.
    const std::wstring shared = (u"Local\\"_s + name).toStdWString();
    m_shared = m_mutex != nullptr ? CreateMutexExW(&attributes, shared.c_str(), 0, SYNCHRONIZE) : nullptr;
    const DWORD sharedSaid = GetLastError();
    LocalFree(descriptor);
    // Where Windows makes none of this account's own and lets this copy at none (one made under its name by somebody
    // who lets nobody else at it), nothing is known of the others: never the first, which would let two copies write
    // one profile. Neither listened nor told; the program ends, saying why.
    if (m_mutex == nullptr) {
        m_cannotTell = true;
        m_error = said;
        return;
    }
    m_first = said != ERROR_ALREADY_EXISTS;
    // The shared name there already while this account's own was not: a copy of this account of a version before 0.2.0
    // runs in this session (it makes no name of the account's, and is told at its own pipe). Not the first, then. One
    // that Windows lets this copy at none of is another account's copy, whose list lets nobody else at it: this
    // account's copy is the first of its own all the same (Setup and the uninstaller of this account then see it by
    // ProfileLock's file: SECURITY.md).
    const bool older = m_first && m_shared != nullptr && sharedSaid == ERROR_ALREADY_EXISTS;
    if (older) {
        m_first = false;
    }

    // A pipe's name is the whole PC's: this account's own name and the session's number make it this account's in
    // this session (a version before 0.2.0 listens at the name and the session's number alone).
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    const QString pipe = u"%1-%2"_s.arg(older ? name : ownName(name)).arg(session);
    if (m_first) {
        listen(pipe);
        return;
    }
    // The name was there, and no copy of this account was told at its pipe: nothing is known of this account's copies
    // then. Said, and not ended without a word (the second security review of 0.3.0, 10-C1), as what it was: a pipe of
    // somebody else's answered (the name made first by another account's program that lets everybody at it), or none
    // answered within the wait (a copy of this account that does not listen, is hung or is ending; or such a name with
    // no pipe). Windows' number is what it said of the name that was there.
    const Answer answer = tellTheFirst(pipe, ofThisUser);
    if (answer != Answer::Told) {
        m_cannotTell = true;
        m_why = answer;
        m_error = older ? sharedSaid : said;
    }
}

QString SingleInstance::whyNot() const
{
    if (!m_cannotTell) {
        return {};
    }
    if (m_why == Answer::None) {
        return QCoreApplication::translate("SingleInstance",
                                           "qKVM cannot start: qKVM seems to be running already for this Windows "
                                           "account in this session, but no copy answered when asked to show its "
                                           "window. Use the qKVM icon by the clock if there is one, or wait a moment "
                                           "and start qKVM again. If this keeps happening, sign out of Windows and in "
                                           "again.");
    }
    return QCoreApplication::translate("SingleInstance",
                                       "qKVM cannot start: Windows did not let it see whether qKVM is running already "
                                       "for this Windows account in this session (error %1). Something else holds "
                                       "the name qKVM uses for that. Sign out of Windows and in again, then start "
                                       "qKVM again.")
        .arg(m_error);
}

SingleInstance::~SingleInstance()
{
    m_server.close();
    if (m_toTheProcessEnd) {
        return; // (Windows closes both with the process.)
    }
    for (void* const mutex : {m_shared, m_mutex}) {
        if (mutex != nullptr) {
            CloseHandle(static_cast<HANDLE>(mutex));
        }
    }
}

void SingleInstance::listen(const QString& pipe)
{
    // Only whoever is signed in as the same user may speak to it.
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket* caller = m_server.nextPendingConnection()) {
            // (Nothing of a caller has come before this: a pipe hands nothing over until it is
            // read, and it is read from here on.)
            connect(caller, &QLocalSocket::readyRead, this, [this, caller] { hear(caller); });
            connect(caller, &QLocalSocket::disconnected, caller, &QObject::deleteLater);
        }
    });
    // A copy that cannot listen is still the first: it is only not told of later ones.
    m_server.listen(pipe);
}

void SingleInstance::hear(QLocalSocket* caller)
{
    // One line, and the one line there is. What is too much to be one is hung up on.
    if (caller->bytesAvailable() > longestSaying) {
        caller->abort();
        return;
    }
    // (A later copy says its line once, and goes by itself.)
    while (caller->canReadLine()) {
        if (caller->readLine(longestSaying) == QByteArray(static_cast<const char*>(showYourself))) {
            emit askedToShow();
        }
    }
}

SingleInstance::Answer SingleInstance::tellTheFirst(const QString& pipe, ServerCheck ofThisUser)
{
    QLocalSocket first;
    // (Looked for again until the wait is over: a first copy started a moment before this one listens a moment after
    // its mutex is there.)
    const QDeadlineTimer wait(waitMs);
    first.connectToServer(pipe);
    while (!first.waitForConnected(static_cast<int>(wait.remainingTime()))) {
        if (wait.hasExpired()) {
            return Answer::None;
        }
        QThread::msleep(lookAgainMs);
        first.connectToServer(pipe);
    }
    // Said only to a copy whose pipe Windows says this user owns, and that runs as this user: the pipe's name is the
    // whole PC's, and another account could have made one of it first. Whoever started this copy is looking at this PC
    // now: that copy, and no other program, may come to the front on the strength of that, which Windows otherwise
    // lets only the program in front decide.
    const unsigned long server = ofThisUser(reinterpret_cast<void*>(first.socketDescriptor()));
    if (server == 0) {
        first.abort();
        return Answer::NotThisUsers;
    }
    AllowSetForegroundWindow(server);
    first.write(static_cast<const char*>(showYourself));
    first.waitForBytesWritten(waitMs);
    first.disconnectFromServer();
    if (first.state() != QLocalSocket::UnconnectedState) {
        first.waitForDisconnected(waitMs);
    }
    return Answer::Told;
}

} // namespace qkvm::ui
