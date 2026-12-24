#include <qkvm/core/tailnet.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QStringList>

#include <windows.h>

#include <qkvm/core/folder_rights.h>
#include <qkvm/core/kvmd_answers.h>

using namespace Qt::StringLiterals;

namespace qkvm::core::tailnet {
namespace {

// How long a look at a command that has nothing to say waits before the next one.
constexpr DWORD lookEveryMs = 10;

struct Closes {
    void operator()(HANDLE held) const { CloseHandle(held); }
};
using Held = std::unique_ptr<void, Closes>;

Held held(HANDLE one)
{
    return Held(one == INVALID_HANDLE_VALUE ? nullptr : one);
}

std::wstring native(const QString& path)
{
    return QDir::toNativeSeparators(path).toStdWString();
}

QString unreadable(Network network)
{
    return u"%1 could not say which machines it knows. Is it running, signed in and connected?"_s.arg(nameOf(network));
}

// Tailscale's status: "Peer" is a record of its other machines (null where there are none). Nothing where it is none.
std::optional<QList<Peer>> tailscalePeers(const QJsonObject& status)
{
    const QJsonValue listed = status.value("Peer"_L1);
    if (!listed.isObject() && !listed.isNull()) {
        return std::nullopt;
    }
    QList<Peer> peers;
    for (const QJsonValue one : listed.toObject()) {
        const QJsonObject peer = one.toObject();
        if (peer.value("Online"_L1) != QJsonValue(true)) {
            continue;
        }
        for (const QJsonValue address : peer.value("TailscaleIPs"_L1).toArray()) {
            if (inSharedSpace(address.toString())) {
                peers.append({address.toString(), kvmd::plain(peer.value("HostName"_L1), 60)});
                break;
            }
        }
    }
    return peers;
}

// NetBird's overview: "peers" holds "details", a list of its other machines. Nothing where it is none.
std::optional<QList<Peer>> netbirdPeers(const QJsonObject& overview)
{
    const QJsonValue listed = overview.value("peers"_L1).toObject().value("details"_L1);
    if (!listed.isArray() && !listed.isNull()) {
        return std::nullopt;
    }
    QList<Peer> peers;
    for (const QJsonValue one : listed.toArray()) {
        const QJsonObject peer = one.toObject();
        // (Its own address is written with its network, "/16"; and its name is the first part of the one NetBird gives
        // it, rack-kvm of rack-kvm.netbird.cloud.)
        const QString address = peer.value("netbirdIp"_L1).toString().section(u'/', 0, 0);
        if (inSharedSpace(address)) {
            const QString whole = kvmd::plain(QJsonValue(peer.value("fqdn"_L1).toString()), 255);
            peers.append({address, kvmd::plain(QJsonValue(whole.section(u'.', 0, 0)), 60)});
        }
    }
    return peers;
}

// Why this command is not run: another account of this PC could have put it there, or changed it, and it would run as
// whoever runs this program. Empty where it may be run.
QString whyNotRun(const Program& program)
{
    const QString folder = QFileInfo(program.path).absolutePath();
    ProgramFolder found = {changedBy(program.path), program.path};
    if (found.by == ChangedBy::OnlyYou) {
        found = {changedBy(folder), folder};
    }
    if (found.by == ChangedBy::OnlyYou) {
        found = foldersUpChangedBy(folder);
    }
    const QString path = QDir::toNativeSeparators(found.path);
    switch (found.by) {
    case ChangedBy::OnlyYou:
        return {};
    case ChangedBy::Others:
        return u"%1 was not asked: another account of this PC may change its program or a folder it is in (%2)."_s.arg(
            nameOf(program.network), path);
    case ChangedBy::NotRead:
        break;
    }
    return u"%1 was not asked: Windows did not say who may change its program or a folder it is in (%2)."_s.arg(
        nameOf(program.network), path);
}

struct Ran {
    enum class End { ByItself, NotStarted, TookTooLong, SaidTooMuch, Stopped };
    End end = End::NotStarted;
    DWORD code = 0;
    QByteArray printed;
};

// The command under way: in a job of its own, which ends it, and whatever it started, as this goes.
struct Running {
    Held job;
    Held process;
    Held printed; // the end this program reads
};

std::optional<Running> started(const QString& program)
{
    Running running;
    running.job = held(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!running.job || SetInformationJobObject(running.job.get(), JobObjectExtendedLimitInformation, &limits,
                                                sizeof(limits)) == FALSE) {
        return std::nullopt;
    }
    SECURITY_ATTRIBUTES inherited{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE read = nullptr;
    HANDLE write = nullptr;
    if (CreatePipe(&read, &write, &inherited, 0) == FALSE) {
        return std::nullopt;
    }
    running.printed = held(read);
    const Held printing = held(write);
    const Held nothing = held(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                          &inherited, OPEN_EXISTING, 0, nullptr));
    if (!nothing) {
        return std::nullopt;
    }
    // The two handles it is given, and no other of this program's (a device's line, a file of the profile), whatever
    // else can be inherited; and its job, from its first moment on.
    std::array<HANDLE, 2> given{printing.get(), nothing.get()};
    HANDLE job = running.job.get();
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
    std::vector<std::byte> room(size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
    if (InitializeProcThreadAttributeList(attributes, 2, 0, &size) == FALSE) {
        return std::nullopt;
    }
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof(start);
    start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    start.StartupInfo.hStdInput = nothing.get();
    start.StartupInfo.hStdOutput = printing.get();
    start.StartupInfo.hStdError = nothing.get();
    start.lpAttributeList = attributes;
    PROCESS_INFORMATION made{};
    const std::wstring path = native(program);
    std::wstring line = L"\"" + path + L"\" status --json";
    const bool ran =
        UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, static_cast<void*>(given.data()),
                                  sizeof(given), nullptr, nullptr) != FALSE &&
        UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, static_cast<void*>(&job), sizeof(job),
                                  nullptr, nullptr) != FALSE &&
        CreateProcessW(path.c_str(), line.data(), nullptr, nullptr, TRUE,
                       CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                       native(QFileInfo(program).absolutePath()).c_str(), &start.StartupInfo, &made) != FALSE;
    DeleteProcThreadAttributeList(attributes);
    if (!ran) {
        return std::nullopt;
    }
    CloseHandle(made.hThread);
    running.process = held(made.hProcess);
    return running;
}

Ran ranToItsEnd(const QString& program, const Limits& limits, const std::atomic<bool>& stop)
{
    QElapsedTimer clock;
    clock.start();
    const std::optional<Running> running = started(program);
    Ran ran;
    if (!running) {
        return ran;
    }
    std::vector<char> piece(std::size_t{64} * 1024);
    bool ended = false;
    for (;;) {
        if (stop) {
            ran.end = Ran::End::Stopped;
            return ran;
        }
        if (clock.elapsed() >= limits.withinMs) {
            ran.end = Ran::End::TookTooLong;
            return ran;
        }
        // (Looked at before it is read: a read would wait, whatever the time, for a command that says nothing.)
        DWORD there = 0;
        if (PeekNamedPipe(running->printed.get(), nullptr, 0, nullptr, &there, nullptr) != FALSE && there > 0) {
            DWORD got = 0;
            if (ReadFile(running->printed.get(), piece.data(), std::min(there, static_cast<DWORD>(piece.size())), &got,
                         nullptr) == FALSE) {
                return ran;
            }
            ran.printed.append(piece.data(), static_cast<qsizetype>(got));
            if (ran.printed.size() > limits.mostBytes) {
                ran.end = Ran::End::SaidTooMuch;
                return ran;
            }
            continue;
        }
        // Over once it has ended and nothing it printed is left. (Not once its pipe is: a program it started may hold
        // that for as long as it likes.)
        if (ended) {
            ran.end = GetExitCodeProcess(running->process.get(), &ran.code) != FALSE ? Ran::End::ByItself
                                                                                     : Ran::End::NotStarted;
            return ran;
        }
        ended = WaitForSingleObject(running->process.get(), lookEveryMs) == WAIT_OBJECT_0;
    }
}

Said asked(const Program& program, const Limits& limits, const std::atomic<bool>& stop)
{
    if (const QString why = whyNotRun(program); !why.isEmpty()) {
        return {{}, why};
    }
    const Ran ran = ranToItsEnd(program.path, limits, stop);
    const QString name = nameOf(program.network);
    switch (ran.end) {
    case Ran::End::ByItself:
        // (Its words with a refusal are not repeated: they may name whoever is signed in, or hold a sign-in link.)
        return ran.code == 0 ? peersIn(program.network, ran.printed) : Said{{}, unreadable(program.network)};
    case Ran::End::NotStarted:
        return {{},
                u"%1 could not be asked: its program (%2) did not start."_s.arg(
                    name, QDir::toNativeSeparators(program.path))};
    case Ran::End::TookTooLong:
        return {{},
                u"%1 could not be asked: it did not answer within %2 seconds."_s.arg(
                    name, QString::number(limits.withinMs / 1000.0))};
    case Ran::End::SaidTooMuch:
        return {{},
                u"%1 could not be asked: it said more than qKVM reads of it (%2 KB)."_s.arg(name).arg(limits.mostBytes /
                                                                                                      1024)};
    case Ran::End::Stopped:
        break;
    }
    return {};
}

// What a thread of its own hands back: said only where the one it is said to is still there (as folder_rights.cpp's).
struct Later {
    std::mutex held;
    bool gone = false;
    std::atomic<bool> stop{false};
};

// The first of these folders that holds the file; empty where none does.
QString firstWith(const QStringList& folders, const QString& file)
{
    for (const QString& each : folders) {
        const QString folder = QDir::cleanPath(QDir::fromNativeSeparators(each));
        // A folder of a drive of this PC's own: no relative one ("." and the like, which is wherever this program was
        // started), and none on a network, by its name or by a drive's letter.
        const bool onADrive = folder.size() >= 3 && folder.at(1) == u':' && folder.at(2) == u'/';
        if (!onADrive || GetDriveTypeW(native(folder.left(3)).c_str()) != DRIVE_FIXED) {
            continue;
        }
        const QFileInfo program(QDir(folder).filePath(file));
        if (program.isFile() && !program.isSymLink()) {
            return program.absoluteFilePath();
        }
    }
    return {};
}

} // namespace

QString nameOf(Network network)
{
    return network == Network::Tailscale ? u"Tailscale"_s : u"NetBird"_s;
}

bool inSharedSpace(const QString& said)
{
    // (Read, and written again as it was: Qt takes "100.64.7" and "0x64.0100.0.7" for addresses too.)
    const QHostAddress address(said);
    return address.protocol() == QAbstractSocket::IPv4Protocol && address.toString() == said &&
           address.isInSubnet(QHostAddress(u"100.64.0.0"_s), 10);
}

Said peersIn(Network network, const QByteArray& printed)
{
    // (Written as UTF-8, and read so whatever is in it: one name with a sign that is none does not leave the whole of
    // it unread. Qt's reader refuses what is nested too deep by itself.)
    const QJsonDocument read = QJsonDocument::fromJson(QString::fromUtf8(printed).toUtf8());
    const std::optional<QList<Peer>> listed = !read.isObject()                ? std::nullopt
                                              : network == Network::Tailscale ? tailscalePeers(read.object())
                                                                              : netbirdPeers(read.object());
    if (!listed) {
        return {{}, unreadable(network)};
    }
    if (listed->isEmpty()) {
        return {{},
                network == Network::Tailscale ? u"Tailscale lists no other machine that is online."_s
                                              : u"NetBird lists no other machine."_s};
    }
    if (listed->size() > mostPeers) {
        return {listed->first(mostPeers), u"%1 lists %2 machines: only the first %3 were asked."_s.arg(nameOf(network))
                                              .arg(listed->size())
                                              .arg(mostPeers)};
    }
    return {*listed, {}};
}

QList<Program> installedIn(const QString& programFiles, const QString& path)
{
    const QStringList onPath = path.split(u';', Qt::SkipEmptyParts);
    QList<Program> found;
    for (const auto& [network, folder, file] : {std::tuple{Network::Tailscale, u"/Tailscale"_s, u"tailscale.exe"_s},
                                                std::tuple{Network::NetBird, u"/Netbird"_s, u"netbird.exe"_s}}) {
        if (const QString program = firstWith(QStringList{programFiles + folder} + onPath, file); !program.isEmpty()) {
            found.append({network, program});
        }
    }
    return found;
}

QList<Program> installed()
{
    return installedIn(qEnvironmentVariable("ProgramFiles", u"C:/Program Files"_s), qEnvironmentVariable("PATH"));
}

void ask(const Program& program, QObject* lifetime, std::function<void(Said)> done, Limits limits)
{
    auto later = std::make_shared<Later>();
    // (Its end is told from its own thread, as it goes, under the lock the answer is handed over under: nothing is
    // handed to it once it is going, and what was handed and waits goes with it.)
    QObject::connect(lifetime, &QObject::destroyed, [later] {
        const std::scoped_lock gone(later->held);
        later->gone = true;
        later->stop = true;
    });
    std::thread([later, program, lifetime, limits, done = std::move(done)]() mutable {
        const Said said = asked(program, limits, later->stop);
        const std::scoped_lock handing(later->held);
        if (!later->gone) {
            QMetaObject::invokeMethod(lifetime, [done = std::move(done), said] { done(said); }, Qt::QueuedConnection);
        }
    }).detach();
}

} // namespace qkvm::core::tailnet
