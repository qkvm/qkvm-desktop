// The soak of the real program (0.3.0): a wall of stand-ins on this PC's own loopback, a profile made for it by the
// program's own code, and the program itself (the release qkvm-desktop.exe) left running against them for hours. Every
// minute its working set, private bytes, handles, threads, GDI and USER objects, processor time, connections and
// visible windows are read, with the size of what it says (its error stream, each of Qt's messages with its kind) and
// of its diagnostics, and what each stand-in was asked meanwhile. A test tool, never in a package.
//
// ONLY on a virtual machine made a builder: its firmware names a hypervisor, and Windows names it as --machine says.
// The program has no other place for its profile than whoever runs it has (%LOCALAPPDATA%\QKVM Desktop, by
// Settings::usualFile) and no other for its secrets than that account's Windows Credential Manager. So this refuses
// where either holds anything of the program already, makes the profile in the run's own folder and copies it there,
// and at its end puts what the run left in that profile and in the program's cache into the run's folder and forgets
// every secret the program keeps: the account is left as it was found. Where the profile there is not the soak's (no
// mark of it: one made after a run that was cut off, which --clean may meet), it and every secret are left as they are.
//
//     qkvm-soak-wall --machine <NAME> --out <empty folder> --program <qkvm-desktop.exe> [--minutes 360] [--every 60]
//                    [--away 30,5]
//     qkvm-soak-wall --machine <NAME> --out <a run's folder> --clean     (what a run that was cut off left, taken away)
//
// The stand-ins, each with the password "secret" as the tests' (no real device's):
//   kvmd in the clear, its picture changing every few seconds; kvmd over TLS, known by its certificate; kvmd with four
//   inputs, the last with nothing on it; kvmd with a power board; kvmd that goes away and comes back (--away: for the
//   last 5 minutes of every 30); an address that takes every line and never answers; a JetKVM by hand sending its film;
//   and three PCs with Intel AMT, each at a loopback address of its own (127.0.0.2 to .4) at the ports the program
//   knows (16993 with 16995, 16992 with 16994): over TLS shown live, in the clear in stills, over TLS health only.
// The run's folder holds: samples.csv (a line each --every seconds), log.txt (the program's error stream), said.txt
// (its warnings and worse, with the minute), said-counts.txt, profile-made/ (as made), profile-after/ and cache-after/
// (as the run left them), shot-*.png (its windows), summary.txt.

#include <winsock2.h>

#include <ws2tcpip.h>

#include <windows.h>

#include <iphlpapi.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSslCertificate>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QTimer>

#include <qkvm/core/amt_answers.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/pacing_file.h>
#include <qkvm/core/profile.h>
#include <qkvm/core/secrets.h>
#include <qkvm/core/settings.h>
#include <qkvm/core/sign_in_pacing.h>

#include "amt_by_hand.h"
#include "app_lock.h"
#include "disposable_machine.h"
#include "jetkvm_by_hand.h"
#include "jetkvm_viewer_by_hand.h"
#include "made_up_kvm.h"
#include "win/single_instance.h"

using namespace Qt::StringLiterals;
namespace base = qkvm::base;
namespace core = qkvm::core;
using core::testing::AmtByHand;
using core::testing::JetKvmByHand;
using core::testing::JetKvmViewerByHand;
using core::testing::MadeUpKvm;
using core::testing::Tls;

namespace {

constexpr int ranWhole = 0;
constexpr int endedEarly = 1;
constexpr int notSetUp = 2;
constexpr int notCleaned = 3;
// The file in the profile that says the soak made it: only a profile that holds it is taken away at the end.
const QString madeMark = u"qkvm-soak-made.txt"_s;
// Every stand-in's password, as the tests' (no real device's); and the app password the profile is made with.
const QString standInPassword = u"secret"_s;
const QString appPassword = u"a made-up app password of the soak"_s;

void say(const QString& line)
{
    std::printf("%s %s\n", qPrintable(QDateTime::currentDateTimeUtc().toString(Qt::ISODate)), qPrintable(line));
    std::fflush(stdout);
}

QString testData(const QString& name)
{
    return QDir(QStringLiteral(QKVM_TESTDATA)).filePath(name);
}

Tls tlsOf(const QString& name)
{
    return Tls{testData(u"tls/%1.crt"_s.arg(name)), testData(u"tls/%1.key"_s.arg(name))};
}

QByteArray certificateOf(const Tls& tls)
{
    const QList<QSslCertificate> read = QSslCertificate::fromPath(tls.certificateFile, QSsl::Pem);
    return read.isEmpty() ? QByteArray() : read.first().digest(QCryptographicHash::Sha256);
}

// A JPEG's size, as its frame header says it; none where it says none.
std::optional<std::pair<int, int>> jpegSize(const QByteArray& jpeg)
{
    qsizetype at = 2;
    while (at + 9 < jpeg.size()) {
        if (static_cast<quint8>(jpeg.at(at)) != 0xFF) {
            return std::nullopt;
        }
        const auto marker = static_cast<quint8>(jpeg.at(at + 1));
        const int length = (static_cast<quint8>(jpeg.at(at + 2)) << 8) | static_cast<quint8>(jpeg.at(at + 3));
        if (marker >= 0xC0 && marker <= 0xC3) {
            const int height = (static_cast<quint8>(jpeg.at(at + 5)) << 8) | static_cast<quint8>(jpeg.at(at + 6));
            const int width = (static_cast<quint8>(jpeg.at(at + 7)) << 8) | static_cast<quint8>(jpeg.at(at + 8));
            return std::pair{width, height};
        }
        at += 2 + length;
    }
    return std::nullopt;
}

struct Picture {
    QByteArray jpeg;
    int width = 0;
    int height = 0;
};

QList<Picture> picturesIn(const QString& folder)
{
    QList<Picture> found;
    const QDir dir(testData(folder));
    for (const QString& name : dir.entryList({u"*.jpg"_s}, QDir::Files, QDir::Name)) {
        QFile file(dir.filePath(name));
        if (!file.open(QIODevice::ReadOnly)) {
            continue;
        }
        const QByteArray bytes = file.readAll();
        if (const auto size = jpegSize(bytes)) {
            found.append({bytes, size->first, size->second});
        }
    }
    return found;
}

// An address that takes every line and never answers on it: whoever asks there waits until it gives up. The lines it
// holds now say whether the program lets go of the ones it gave up on.
class Silent : public QObject {
public:
    Silent()
    {
        m_server.listen(QHostAddress::LocalHost);
        connect(&m_server, &QTcpServer::pendingConnectionAvailable, this, [this] {
            while (QTcpSocket* const line = m_server.nextPendingConnection()) {
                ++taken;
                connect(line, &QTcpSocket::readyRead, line, [line] { line->readAll(); });
                connect(line, &QTcpSocket::disconnected, line, &QObject::deleteLater);
            }
        });
    }
    bool isListening() const { return m_server.isListening(); }
    QString address() const { return u"http://127.0.0.1:%1"_s.arg(m_server.serverPort()); }
    int open() const { return static_cast<int>(m_server.findChildren<QTcpSocket*>(Qt::FindDirectChildrenOnly).size()); }
    int taken = 0;

private:
    QTcpServer m_server;
};

// One kvmd of the wall: its stand-in (none while it is away), and its pictures in turn.
struct Kvmd {
    QString name;
    QString group;
    std::optional<Tls> tls;
    std::unique_ptr<MadeUpKvm> kvm;
    quint16 port = 0;
    QList<Picture> pictures;
    qsizetype next = 0;
    std::function<void(MadeUpKvm&)> made;

    bool make()
    {
        kvm = std::make_unique<MadeUpKvm>(tls, port);
        if (!kvm->stand->isListening()) {
            kvm.reset();
            return false;
        }
        port = kvm->stand->serverPort();
        if (made) {
            made(*kvm);
        }
        turn();
        return true;
    }
    void turn()
    {
        if (!kvm || pictures.isEmpty()) {
            return;
        }
        const Picture& shown = pictures.at(next % pictures.size());
        ++next;
        kvm->picture = shown.jpeg;
        kvm->width = shown.width;
        kvm->height = shown.height;
    }
    // What it was asked for pictures since the last count; what it notes of its questions let go of.
    int count()
    {
        if (!kvm) {
            return 0;
        }
        const int pictured = kvm->asked("/api/streamer/snapshot");
        kvm->stand->asked.clear();
        kvm->pictureAsks.clear();
        kvm->signedInAs.clear();
        return pictured;
    }
};

struct Amt {
    QString name;
    QString group;
    QString view;
    QString host;
    std::optional<Tls> tls;
    std::unique_ptr<AmtByHand> engine;

    // (The stand-in's own address() names 127.0.0.1 whatever it listens at.)
    QString address() const { return u"%1://%2:%3"_s.arg(tls ? u"https"_s : u"http"_s, host).arg(engine->port()); }
};

// The program's process, as it is read every minute.
struct Reading {
    double workingSetMb = 0;
    double privateMb = 0;
    double handles = 0;
    double threads = 0;
    double gdi = 0;
    double user = 0;
    double processorSeconds = 0;
    double connections = 0;
    double windows = 0;
};

int threadsOf(DWORD process)
{
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (all == INVALID_HANDLE_VALUE) {
        return -1;
    }
    int count = 0;
    THREADENTRY32 thread{};
    thread.dwSize = sizeof(thread);
    for (BOOL more = Thread32First(all, &thread); more != FALSE; more = Thread32Next(all, &thread)) {
        count += thread.th32OwnerProcessID == process ? 1 : 0;
    }
    CloseHandle(all);
    return count;
}

template <typename Table>
int connectionsIn(ULONG family, DWORD process)
{
    std::vector<unsigned char> bytes(std::size_t{64} * 1024);
    for (int tries = 0; tries < 4; ++tries) {
        auto size = static_cast<DWORD>(bytes.size());
        const DWORD said = GetExtendedTcpTable(bytes.data(), &size, FALSE, family, TCP_TABLE_OWNER_PID_ALL, 0);
        if (said == ERROR_INSUFFICIENT_BUFFER) {
            bytes.resize(size + 4096);
            continue;
        }
        if (said != NO_ERROR) {
            return -1;
        }
        const auto* const table = reinterpret_cast<const Table*>(bytes.data());
        int count = 0;
        for (DWORD at = 0; at < table->dwNumEntries; ++at) {
            count += table->table[at].dwOwningPid == process ? 1 : 0;
        }
        return count;
    }
    return -1;
}

struct WindowsOf {
    DWORD process = 0;
    std::vector<HWND> found;
};

BOOL CALLBACK addWindow(HWND window, LPARAM into)
{
    auto* const of = reinterpret_cast<WindowsOf*>(into);
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner == of->process && IsWindowVisible(window) != FALSE) {
        of->found.push_back(window);
    }
    return TRUE;
}

std::vector<HWND> windowsOf(DWORD process)
{
    WindowsOf of;
    of.process = process;
    EnumWindows(&addWindow, reinterpret_cast<LPARAM>(&of));
    return of.found;
}

QString titleOf(HWND window)
{
    std::array<wchar_t, 256> title{};
    const int length = GetWindowTextW(window, title.data(), static_cast<int>(title.size()));
    return QString::fromWCharArray(title.data(), std::max(0, length));
}

Reading readingOf(HANDLE process, DWORD id)
{
    Reading read;
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    if (GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)) != FALSE) {
        read.workingSetMb = static_cast<double>(memory.WorkingSetSize) / (1024.0 * 1024.0);
        read.privateMb = static_cast<double>(memory.PrivateUsage) / (1024.0 * 1024.0);
    }
    DWORD handles = 0;
    read.handles = GetProcessHandleCount(process, &handles) != FALSE ? static_cast<double>(handles) : -1;
    read.gdi = static_cast<double>(GetGuiResources(process, GR_GDIOBJECTS));
    read.user = static_cast<double>(GetGuiResources(process, GR_USEROBJECTS));
    FILETIME began{};
    FILETIME ended{};
    FILETIME kernel{};
    FILETIME user{};
    if (GetProcessTimes(process, &began, &ended, &kernel, &user) != FALSE) {
        const auto ticks = [](const FILETIME& time) {
            return (static_cast<quint64>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
        };
        read.processorSeconds = static_cast<double>(ticks(kernel) + ticks(user)) / 1e7;
    }
    read.threads = threadsOf(id);
    const int four = connectionsIn<MIB_TCPTABLE_OWNER_PID>(AF_INET, id);
    const int six = connectionsIn<MIB_TCP6TABLE_OWNER_PID>(AF_INET6, id);
    read.connections = four < 0 || six < 0 ? -1 : four + six;
    read.windows = static_cast<double>(windowsOf(id).size());
    return read;
}

// Each visible window of the process into a PNG of the run's folder (as Windows has it drawn, with what Direct3D drew).
void shootWindows(DWORD process, const QDir& out, const QString& name)
{
    int number = 0;
    for (HWND window : windowsOf(process)) {
        RECT box{};
        if (GetWindowRect(window, &box) == FALSE || box.right <= box.left || box.bottom <= box.top) {
            continue;
        }
        const HDC screen = GetDC(nullptr);
        const HDC drawn = CreateCompatibleDC(screen);
        const HBITMAP picture = CreateCompatibleBitmap(screen, box.right - box.left, box.bottom - box.top);
        const HGDIOBJ was = SelectObject(drawn, picture);
        constexpr UINT fullContent = 2; // PW_RENDERFULLCONTENT
        const bool printed = PrintWindow(window, drawn, fullContent) != FALSE;
        SelectObject(drawn, was);
        if (printed) {
            QImage::fromHBITMAP(picture).save(out.filePath(u"shot-%1-%2.png"_s.arg(name).arg(++number)));
        }
        DeleteObject(picture);
        DeleteDC(drawn);
        ReleaseDC(nullptr, screen);
    }
}

// The program, started with its error stream into `log`, its windows shown, and nothing else of this process's.
struct Started {
    HANDLE process = nullptr;
    DWORD id = 0;
    QString problem;
};

Started startProgram(const QString& program, const QString& log)
{
    Started started;
    SECURITY_ATTRIBUTES inherited{};
    inherited.nLength = sizeof(inherited);
    inherited.bInheritHandle = TRUE;
    const std::wstring logName = QDir::toNativeSeparators(log).toStdWString();
    const HANDLE file =
        CreateFileW(logName.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    &inherited, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        started.problem = u"the log could not be made"_s;
        return started;
    }
    // Its environment: this one's, drawn in real windows (not the tests' offscreen), each message of Qt's to its error
    // stream with its time and its kind.
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.remove(u"QT_QPA_PLATFORM"_s);
    environment.insert(u"QT_FORCE_STDERR_LOGGING"_s, u"1"_s);
    // (And the few lines Qt's graphics layer says as each window's are made, as debug: they show that what it says
    // comes here.)
    environment.insert(u"QT_LOGGING_RULES"_s, u"qt.rhi.general=true"_s);
    environment.insert(u"QT_MESSAGE_PATTERN"_s,
                       u"%{time yyyy-MM-ddThh:mm:ss.zzz} %{type} %{if-category}%{category}: %{endif}%{message}"_s);
    std::wstring block;
    for (const QString& pair : environment.toStringList()) {
        block += pair.toStdWString();
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> attributes(size);
    auto* const list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    HANDLE handOver = file;
    if (InitializeProcThreadAttributeList(list, 1, 0, &size) == FALSE ||
        UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, static_cast<void*>(&handOver),
                                  sizeof(handOver), nullptr, nullptr) == FALSE) {
        CloseHandle(file);
        started.problem = u"the handles it is given could not be named"_s;
        return started;
    }
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof(start);
    start.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    start.StartupInfo.wShowWindow = SW_SHOWNORMAL;
    start.StartupInfo.hStdOutput = file;
    start.StartupInfo.hStdError = file;
    start.lpAttributeList = list;
    std::wstring line = L"\"" + QDir::toNativeSeparators(program).toStdWString() + L"\"";
    const std::wstring folder = QDir::toNativeSeparators(QFileInfo(program).absolutePath()).toStdWString();
    PROCESS_INFORMATION made{};
    const BOOL ran = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE,
                                    EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, block.data(),
                                    folder.c_str(), &start.StartupInfo, &made);
    DeleteProcThreadAttributeList(list);
    CloseHandle(file);
    if (ran == FALSE) {
        started.problem = u"it did not start (Windows said %1)"_s.arg(GetLastError());
        return started;
    }
    CloseHandle(made.hThread);
    started.process = made.hProcess;
    started.id = made.dwProcessId;
    return started;
}

// Whether a copy of the program runs for this account, as the program itself tells (its own mutex, ui/main.cpp).
bool programRuns()
{
    const std::wstring name = (u"Local\\"_s + qkvm::ui::SingleInstance::ownName(u"QKVM Desktop"_s)).toStdWString();
    const HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, name.c_str());
    if (mutex == nullptr) {
        return false;
    }
    CloseHandle(mutex);
    return true;
}

bool copyTree(const QString& from, const QString& to)
{
    bool whole = QDir().mkpath(to);
    QDirIterator each(from, QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                      QDirIterator::Subdirectories);
    while (each.hasNext()) {
        const QString file = each.next();
        const QString into = QDir(to).filePath(QDir(from).relativeFilePath(file));
        whole = QDir().mkpath(QFileInfo(into).absolutePath()) && QFile::copy(file, into) && whole;
    }
    return whole;
}

QString localAppData()
{
    PWSTR path = nullptr;
    QString found;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &path)) && path != nullptr) {
        found = QString::fromWCharArray(path);
    }
    CoTaskMemFree(path);
    return found;
}

struct Places {
    QString profile; // the program's profile folder, as it finds it
    QString cache;   // its cache (ui/win/cache_paths.cpp, of a program not in a package)
};

Places placesOfTheProgram()
{
    Places at;
    at.profile = QFileInfo(core::Settings::usualFile()).absolutePath();
    at.cache = QDir(localAppData()).filePath(u"qKVM/Cache"_s);
    return at;
}

// What the run left of the program, into the run's folder, and every secret the program keeps forgotten: only a profile
// the soak made (its mark in it), only what the cache did not hold before the run (cache-before.txt), and the secrets
// only where the profile there was the soak's or there is none (a profile of somebody else's, made after a run that was
// cut off, keeps its saved passwords: the release review of 0.3.0, part B, B1). What was done, a line each; `whole`
// false where something could not be.
QStringList cleanUp(const Places& at, const QDir& out, bool& whole)
{
    QStringList done;
    whole = true;
    if (programRuns()) {
        whole = false;
        return {u"the program still runs: nothing taken away"_s};
    }
    const QDir profile(at.profile);
    bool someoneElses = false;
    if (profile.exists()) {
        if (!QFileInfo::exists(profile.filePath(madeMark))) {
            whole = false;
            someoneElses = true;
            done << u"%1 is there and not the soak's (no %2 in it): left as it is"_s.arg(at.profile, madeMark);
        } else {
            const bool copied = copyTree(at.profile, out.filePath(u"profile-after"_s));
            const bool gone = copied && QDir(at.profile).removeRecursively();
            whole = whole && gone;
            done << u"the profile %1: %2"_s.arg(at.profile, gone     ? u"kept in profile-after/ and taken away"_s
                                                            : copied ? u"kept in profile-after/, NOT taken away"_s
                                                                     : u"could NOT be kept: left as it is"_s);
        }
    }
    QFile before(out.filePath(u"cache-before.txt"_s));
    if (!before.open(QIODevice::ReadOnly)) {
        whole = false;
        done << u"no cache-before.txt: the cache is left as it is"_s;
    } else {
        const QStringList had = QString::fromUtf8(before.readAll()).split(u'\n', Qt::SkipEmptyParts);
        const QDir cache(at.cache);
        for (const QString& name : cache.entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot)) {
            if (had.contains(name)) {
                continue;
            }
            const QString from = cache.filePath(name);
            const QString into = out.filePath(u"cache-after/"_s + name);
            bool gone = false;
            if (QFileInfo(from).isDir()) {
                gone = copyTree(from, into) && QDir(from).removeRecursively();
            } else {
                gone = QDir().mkpath(QFileInfo(into).absolutePath()) && QFile::copy(from, into) && QFile::remove(from);
            }
            whole = whole && gone;
            done << u"the cache's %1: %2"_s.arg(name, gone ? u"kept in cache-after/ and taken away"_s
                                                           : u"NOT taken away whole"_s);
        }
    }
    if (someoneElses) {
        // (`whole` is false already.)
        done << u"the program's secrets: none forgotten, since the profile there is not the soak's"_s;
        return done;
    }
    const std::unique_ptr<core::SecretStore> secrets = core::windowsSecrets();
    const base::Result<QStringList> names = secrets->names();
    if (!names) {
        whole = false;
        done << u"Windows did not list the program's secrets: none forgotten"_s;
    } else {
        for (const QString& name : names.value()) {
            secrets->forget(name);
        }
        const base::Result<QStringList> left = secrets->names();
        const bool none = left && left.value().isEmpty();
        whole = whole && none;
        done << u"the program's secrets: %1 forgotten%2"_s.arg(names.value().size())
                    .arg(none ? QString() : u", and some are still there"_s);
    }
    return done;
}

// Why this machine is not one this may run on; empty where it is.
QString whyNotHere(const QString& machine)
{
    if (qkvm::testing::hypervisorNamedBy(qkvm::testing::firmwareOfWindows()).isEmpty()) {
        return u"its firmware names no hypervisor: this is no virtual machine"_s;
    }
    const QString name = qkvm::testing::machineNameOfWindows();
    if (machine.isEmpty() || name.compare(machine, Qt::CaseInsensitive) != 0) {
        return u"this machine is %1, not %2"_s.arg(name, machine);
    }
    return {};
}

// The least squares slope of ys against xs (minutes), per hour, over the points from `from` on; nothing where fewer
// than three are there.
std::optional<double> slopePerHour(const std::vector<double>& xs, const std::vector<double>& ys, double from)
{
    double count = 0;
    double sumX = 0;
    double sumY = 0;
    double sumXX = 0;
    double sumXY = 0;
    for (std::size_t at = 0; at < xs.size() && at < ys.size(); ++at) {
        if (xs[at] < from) {
            continue;
        }
        ++count;
        sumX += xs[at];
        sumY += ys[at];
        sumXX += xs[at] * xs[at];
        sumXY += xs[at] * ys[at];
    }
    const double spread = count * sumXX - sumX * sumX;
    if (count < 3 || spread <= 0) {
        return std::nullopt;
    }
    return 60.0 * (count * sumXY - sumX * sumY) / spread;
}

struct Options {
    QString machine;
    QString out;
    QString program;
    bool clean = false;
    int minutes = 360;
    int everySeconds = 60;
    int awayEvery = 30;
    int awayFor = 5;
};

std::optional<Options> optionsOf(const QStringList& args)
{
    Options options;
    for (qsizetype at = 1; at < args.size(); ++at) {
        const QString& one = args.at(at);
        const QString next = args.value(at + 1);
        if (one == u"--clean"_s) {
            options.clean = true;
            continue;
        }
        if (at + 1 >= args.size()) {
            return std::nullopt;
        }
        ++at;
        if (one == u"--machine"_s) {
            options.machine = next;
        } else if (one == u"--out"_s) {
            options.out = next;
        } else if (one == u"--program"_s) {
            options.program = next;
        } else if (one == u"--minutes"_s) {
            options.minutes = std::clamp(next.toInt(), 1, 24 * 60);
        } else if (one == u"--every"_s) {
            options.everySeconds = std::clamp(next.toInt(), 5, 600);
        } else if (one == u"--away"_s) {
            const QStringList parts = next.split(u',');
            options.awayEvery = std::clamp(parts.value(0).toInt(), 2, 600);
            options.awayFor = std::clamp(parts.value(1).toInt(), 1, options.awayEvery - 1);
        } else {
            return std::nullopt;
        }
    }
    if (options.machine.isEmpty() || options.out.isEmpty() || (!options.clean && options.program.isEmpty())) {
        return std::nullopt;
    }
    return options;
}

// The soak itself, once its machine and its folder are known to be right.
class Soak : public QObject {
public:
    Soak(Options options, Places at) : m_options(std::move(options)), m_at(std::move(at)), m_out(m_options.out) {}

    // The stand-ins up, the profile made and put in place, the program started; the problem, where one stopped it.
    QString begin()
    {
        if (QString problem = standUp(); !problem.isEmpty()) {
            return problem;
        }
        if (QString problem = makeProfile(); !problem.isEmpty()) {
            return problem;
        }
        m_samples.setFileName(m_out.filePath(u"samples.csv"_s));
        if (!m_samples.open(QIODevice::WriteOnly | QIODevice::Text)) {
            return u"samples.csv could not be made"_s;
        }
        m_samples.write("utc,minute,working_set_mb,private_mb,handles,threads,gdi,user,processor_s,connections,"
                        "windows,log_bytes,log_warnings,diagnostics_bytes,kvmd_pictures,jetkvm_sessions,"
                        "jetkvm_sign_ins,amt_sign_ins,amt_kvm_sessions,amt_kvm_open,amt_updates,silent_open,"
                        "silent_taken,away\n");
        m_said.setFileName(m_out.filePath(u"said.txt"_s));
        if (!m_said.open(QIODevice::WriteOnly | QIODevice::Text)) {
            return u"said.txt could not be made"_s;
        }
        const Started started = startProgram(m_options.program, m_out.filePath(u"log.txt"_s));
        if (!started.problem.isEmpty()) {
            return u"the program: "_s + started.problem;
        }
        m_process = started.process;
        m_id = started.id;
        m_clock.start();
        say(u"the program runs (process %1), for %2 minutes"_s.arg(m_id).arg(m_options.minutes));
        connect(&m_tick, &QTimer::timeout, this, [this] { tick(); });
        m_tick.start(m_options.everySeconds * 1000);
        connect(&m_pictures, &QTimer::timeout, this, [this] {
            for (Kvmd& one : m_kvmds) {
                one.turn();
            }
        });
        m_pictures.start(3000);
        connect(&m_away, &QTimer::timeout, this, [this] { awayOrBack(); });
        m_away.start(5000);
        return {};
    }

    // Until its minutes are over, the program ends, or STOP is put in the run's folder; then the program closed. Its
    // exit code: ranWhole or endedEarly.
    int run()
    {
        while (!m_over) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
            if (WaitForSingleObject(m_process, 50) == WAIT_OBJECT_0) {
                m_endedBy = u"the program ended by itself after %1 minutes"_s.arg(minutes(), 0, 'f', 1);
                m_early = true;
                break;
            }
        }
        m_tick.stop();
        m_away.stop();
        return end();
    }

    void write(const QStringList& lines)
    {
        QFile summary(m_out.filePath(u"summary.txt"_s));
        if (summary.open(QIODevice::Append | QIODevice::Text)) {
            summary.write((lines.join(u'\n') + u'\n').toUtf8());
        }
    }

    ~Soak() override
    {
        if (m_process != nullptr) {
            CloseHandle(m_process);
        }
    }
    Soak(const Soak&) = delete;
    Soak& operator=(const Soak&) = delete;
    Soak(Soak&&) = delete;
    Soak& operator=(Soak&&) = delete;

private:
    double minutes() const { return static_cast<double>(m_clock.elapsed()) / 60'000.0; }

    QString standUp()
    {
        const QList<Picture> pattern = picturesIn(u"pattern-preview-640-422"_s);
        const QList<Picture> desktop = picturesIn(u"desktop-preview-640-422"_s);
        if (pattern.isEmpty() || desktop.isEmpty()) {
            return u"the test pictures are not there (.testdata)"_s;
        }
        if (!qkvm::core::testing::JetKvmPeerByHand::filmIsThere()) {
            return u"the JetKVM's film is not there (.testdata)"_s;
        }
        const auto kvmd = [&](const QString& name, const QString& group, std::optional<Tls> tls,
                              const QList<Picture>& pictures, std::function<void(MadeUpKvm&)> made) {
            Kvmd one;
            one.name = name;
            one.group = group;
            one.tls = std::move(tls);
            one.pictures = pictures;
            one.next = static_cast<qsizetype>(m_kvmds.size()) * 5;
            one.made = std::move(made);
            m_kvmds.push_back(std::move(one));
            return m_kvmds.back().make();
        };
        bool up = kvmd(u"Build server"_s, u"Rack A"_s, std::nullopt, pattern, {});
        up = kvmd(u"Lab KVM over TLS"_s, u"Rack A"_s, tlsOf(u"first"_s), desktop, {}) && up;
        up = kvmd(u"Switch KVM"_s, u"Rack B"_s, std::nullopt, pattern,
                  [](MadeUpKvm& kvm) {
                      kvm.glinet = false;
                      kvm.ports = {true, true, true, false};
                      kvm.portNames = {u"Server 1"_s, u"Server 2"_s, u"Server 3"_s, u"Spare"_s};
                  }) &&
             up;
        up = kvmd(u"Power KVM"_s, u"Rack B"_s, std::nullopt, desktop,
                  [](MadeUpKvm& kvm) {
                      kvm.glinet = false;
                      kvm.atx = true;
                  }) &&
             up;
        up = kvmd(u"Flaky KVM"_s, u"Rack C"_s, std::nullopt, pattern, {}) && up;
        m_awayAt = static_cast<int>(m_kvmds.size()) - 1;
        if (!up) {
            return u"a kvmd stand-in could not listen"_s;
        }
        if (!m_silent.isListening()) {
            return u"the silent address could not listen"_s;
        }
        m_jet = std::make_unique<JetKvmByHand>();
        m_jetViewer = std::make_unique<JetKvmViewerByHand>(*m_jet);
        const auto amt = [&](const QString& name, const QString& view, const char* host, const std::optional<Tls>& tls,
                             const QByteArray& guid, const QByteArray& hostname) {
            Amt one;
            one.name = name;
            one.group = u"Office"_s;
            one.view = view;
            one.host = QString::fromLatin1(host);
            one.tls = tls;
            const quint16 port = tls ? 16993 : 16992;
            one.engine =
                std::make_unique<AmtByHand>(tls, tls, AmtByHand::Where{QHostAddress(QString::fromLatin1(host)), port});
            one.engine->guid = guid;
            one.engine->hostname = hostname;
            one.engine->serial = "SOAK-" + hostname;
            const bool listens = one.engine->isListening();
            m_amts.push_back(std::move(one));
            return listens;
        };
        up = amt(u"Reception PC, live"_s, u"live"_s, "127.0.0.2", tlsOf(u"second"_s),
                 "0A1B2C3D4E5F40718293A4B5C6D7E8F9", "reception");
        up = amt(u"Lab PC, stills"_s, u"stills"_s, "127.0.0.3", std::nullopt, "1A2B3C4D5E6F40718293A4B5C6D7E8F0",
                 "lab") &&
             up;
        up = amt(u"Kiosk PC, health"_s, u"health"_s, "127.0.0.4", tlsOf(u"twin-one"_s),
                 "2A3B4C5D6E7F40718293A4B5C6D7E8F1", "kiosk") &&
             up;
        if (!up) {
            return u"an AMT stand-in could not listen at its address (127.0.0.2 to .4, 16992 to 16995)"_s;
        }
        say(u"the stand-ins are up"_s);
        return {};
    }

    QList<std::pair<core::OwnKvm, QString>> cards() const
    {
        QList<std::pair<core::OwnKvm, QString>> all;
        for (const Kvmd& one : m_kvmds) {
            core::OwnKvm kvm;
            kvm.kind = u"kvmd"_s;
            kvm.name = one.name;
            kvm.group = one.group;
            kvm.address = one.kvm->stand->address();
            if (one.tls) {
                kvm.knownByCertificate = true;
                kvm.certificate = certificateOf(*one.tls);
            }
            all.append({kvm, one.name});
        }
        {
            core::OwnKvm kvm;
            kvm.kind = u"kvmd"_s;
            kvm.name = u"Silent KVM"_s;
            kvm.group = u"Rack C"_s;
            kvm.address = m_silent.address();
            all.append({kvm, kvm.name});
        }
        {
            core::OwnKvm kvm;
            kvm.kind = u"jetkvm"_s;
            kvm.name = u"Desk JetKVM"_s;
            kvm.group = u"Desk"_s;
            kvm.address = m_jet->address().toString();
            all.append({kvm, kvm.name});
        }
        for (const Amt& one : m_amts) {
            core::OwnKvm kvm;
            kvm.kind = u"amt"_s;
            kvm.name = one.name;
            kvm.group = one.group;
            kvm.address = one.address();
            kvm.user = u"admin"_s;
            kvm.amtView = one.view;
            kvm.machine = core::amt::ownNumber(QString::fromLatin1(one.engine->guid));
            kvm.number = kvm.machine;
            if (one.tls) {
                kvm.knownByCertificate = true;
                kvm.certificate = certificateOf(*one.tls);
            }
            all.append({kvm, one.name});
        }
        return all;
    }

    // The profile, made as the program's first start and its Add box make one, by their own code, into the run's
    // folder, its secrets into Windows' Credential Manager; then put where the program finds it, with the soak's mark.
    QString makeProfile()
    {
        const QString file = m_out.filePath(u"profile-made/settings.json"_s);
        if (!QDir().mkpath(QFileInfo(file).absolutePath())) {
            return u"profile-made/ could not be made"_s;
        }
        const std::unique_ptr<core::SecretStore> secrets = core::windowsSecrets();
        static_cast<void>(core::profile::atStart(file, QCoreApplication::applicationVersion()));
        core::Settings settings(file);
        core::PacingFile signIns(core::SignInPacing::program(), core::profile::signInsFile(file), *secrets);
        signIns.read();
        {
            qkvm::ui::AppLock lock(*secrets, core::profile::lockFile(file));
            if (lock.mode() != u"setup"_s) {
                return u"the first start was not asked for an app password: "_s + lock.mode();
            }
            lock.submit({}, appPassword, appPassword, true);
            if (!QTest::qWaitFor([&lock] { return !lock.busy(); }, 300'000)) {
                return u"the app password took too long"_s;
            }
            if (lock.restricted() || !lock.automatic()) {
                return u"the app password was not set: "_s + lock.problem();
            }
        }
        {
            core::LocalWall wall(settings, *secrets);
            for (const auto& [kvm, name] : cards()) {
                const base::Result<QString> added = wall.add(kvm, standInPassword);
                if (!added) {
                    return u"%1 was not added: %2"_s.arg(name, QString::fromStdString(added.error().message));
                }
            }
        }
        core::Remembered chosen = settings.remembered();
        chosen.showsOwnWall = true;
        // (Never the release feed on the internet: nothing but this PC's own loopback is asked anything.)
        chosen.checkUpdates = false;
        chosen.staysInTray = false;
        core::WallWindow window;
        window.source = u"pc"_s;
        chosen.windows = {window};
        if (!settings.remember(chosen)) {
            return u"the settings were not written"_s;
        }
        if (!copyTree(QFileInfo(file).absolutePath(), m_at.profile)) {
            return u"the profile could not be put in %1"_s.arg(m_at.profile);
        }
        QFile mark(QDir(m_at.profile).filePath(madeMark));
        if (!mark.open(QIODevice::WriteOnly) || mark.write(m_out.absolutePath().toUtf8() + '\n') < 0) {
            return u"the soak's mark could not be put in the profile"_s;
        }
        say(u"the profile is in %1, with %2 cards"_s.arg(m_at.profile).arg(settings.remembered().kvms.size()));
        return {};
    }

    void awayOrBack()
    {
        if (m_awayAt < 0) {
            return;
        }
        Kvmd& flaky = m_kvmds[static_cast<std::size_t>(m_awayAt)];
        const auto minute = static_cast<int>(minutes());
        const bool away = minute % m_options.awayEvery >= m_options.awayEvery - m_options.awayFor;
        if (away && flaky.kvm) {
            flaky.kvm.reset();
            ++m_aways;
            say(u"%1 goes away"_s.arg(flaky.name));
        } else if (!away && !flaky.kvm) {
            if (flaky.make()) {
                say(u"%1 is back"_s.arg(flaky.name));
            }
        }
    }

    // What the program said since the last look: each of its lines counted by kind, its warnings and worse kept.
    void readLog()
    {
        QFile log(m_out.filePath(u"log.txt"_s));
        if (!log.open(QIODevice::ReadOnly) || !log.seek(m_logRead)) {
            return;
        }
        const QByteArray came = log.readAll();
        m_logRead += came.size();
        m_logRest += came;
        const qsizetype end = m_logRest.lastIndexOf('\n');
        if (end < 0) {
            return;
        }
        const QList<QByteArray> lines = m_logRest.left(end).split('\n');
        m_logRest.remove(0, end + 1);
        // A line in Qt's shape (QT_MESSAGE_PATTERN, startProgram) is one message of its kind; an indented one goes on
        // with the message before (kept where that was); any other is said by something else than Qt (a library),
        // and kept as a warning.
        static const QRegularExpression shape(u"^\\S+ (debug|info|warning|critical|fatal) (.*)$"_s);
        for (const QByteArray& bytes : lines) {
            const QString raw = QString::fromUtf8(bytes);
            const QString line = raw.trimmed();
            if (line.isEmpty()) {
                continue;
            }
            const QRegularExpressionMatch read = shape.match(line);
            const bool goesOn = !read.hasMatch() && raw.at(0).isSpace();
            const QString kind = read.hasMatch() ? read.captured(1) : goesOn ? u"continued"_s : u"other"_s;
            ++m_kinds[kind];
            const bool kept =
                goesOn ? m_lastKept
                       : kind == u"warning"_s || kind == u"critical"_s || kind == u"fatal"_s || kind == u"other"_s;
            if (!goesOn) {
                m_lastKept = kept;
            }
            if (!kept) {
                continue;
            }
            m_said.write(u"[%1 min] %2\n"_s.arg(minutes(), 0, 'f', 1).arg(raw.trimmed()).toUtf8());
            if (goesOn) {
                continue;
            }
            ++m_warnings;
            const QString message = read.hasMatch() ? kind + u' ' + read.captured(2) : line;
            if (m_messages.contains(message) || m_messages.size() < 5000) {
                ++m_messages[message];
            }
        }
        m_said.flush();
    }

    qint64 diagnosticsBytes() const
    {
        qint64 bytes = 0;
        QDirIterator each(QDir(m_at.cache).filePath(u"Diagnostics"_s), QDir::Files | QDir::Hidden,
                          QDirIterator::Subdirectories);
        while (each.hasNext()) {
            bytes += QFileInfo(each.next()).size();
        }
        return bytes;
    }

    void tick()
    {
        const double minute = minutes();
        if (QFileInfo::exists(m_out.filePath(u"STOP"_s))) {
            m_endedBy = u"STOP was put in the run's folder after %1 minutes"_s.arg(minute, 0, 'f', 1);
            m_over = true;
        }
        readLog();
        const Reading read = readingOf(m_process, m_id);
        int pictures = 0;
        for (Kvmd& one : m_kvmds) {
            pictures += one.count();
        }
        int amtSignIns = 0;
        int amtSessions = 0;
        int amtOpen = 0;
        int amtUpdates = 0;
        for (Amt& one : m_amts) {
            AmtByHand& engine = *one.engine;
            amtSignIns += engine.signIns + engine.redirectionSignIns;
            amtSessions += engine.kvmSessions;
            amtOpen += engine.kvmOpen;
            amtUpdates += engine.updateRequests;
            engine.requests.clear();
            engine.noncesHandedOut.clear();
            engine.signedWith.clear();
            engine.keys.clear();
            engine.pointers.clear();
            engine.powerChanges.clear();
            engine.kvmChanges.clear();
            engine.clientVersions.clear();
            engine.pixelBits.clear();
            engine.encodingsSaid.clear();
            engine.stand->asked.clear();
        }
        m_jet->signInBodies.clear();
        m_jet->lineCookies.clear();
        m_jet->offersHeard.clear();
        m_jet->offerMessages.clear();
        m_jet->stand->asked.clear();
        const QDateTime now = QDateTime::currentDateTimeUtc();
        const qint64 logBytes = QFileInfo(m_out.filePath(u"log.txt"_s)).size();
        const qint64 diagnostics = diagnosticsBytes();
        const bool away = m_awayAt >= 0 && !m_kvmds[static_cast<std::size_t>(m_awayAt)].kvm;
        const QStringList cells{now.toString(Qt::ISODate),
                                QString::number(minute, 'f', 2),
                                QString::number(read.workingSetMb, 'f', 2),
                                QString::number(read.privateMb, 'f', 2),
                                QString::number(read.handles),
                                QString::number(read.threads),
                                QString::number(read.gdi),
                                QString::number(read.user),
                                QString::number(read.processorSeconds, 'f', 2),
                                QString::number(read.connections),
                                QString::number(read.windows),
                                QString::number(logBytes),
                                QString::number(m_warnings),
                                QString::number(diagnostics),
                                QString::number(pictures),
                                QString::number(m_jetViewer->sessions),
                                QString::number(m_jet->signIns),
                                QString::number(amtSignIns),
                                QString::number(amtSessions),
                                QString::number(amtOpen),
                                QString::number(amtUpdates),
                                QString::number(m_silent.open()),
                                QString::number(m_silent.taken),
                                away ? u"1"_s : u"0"_s};
        m_samples.write((cells.join(u',') + u'\n').toUtf8());
        m_samples.flush();
        m_minutes.push_back(minute);
        const std::array<double, 10> values{read.workingSetMb,
                                            read.privateMb,
                                            read.handles,
                                            read.threads,
                                            read.gdi,
                                            read.user,
                                            read.processorSeconds,
                                            read.connections,
                                            static_cast<double>(logBytes),
                                            static_cast<double>(diagnostics)};
        for (std::size_t at = 0; at < values.size(); ++at) {
            m_values[at].push_back(values[at]);
        }
        if (!m_shot && minute >= 2.0) {
            m_shot = true;
            shootWindows(m_id, m_out, u"2min"_s);
            QStringList titles;
            for (HWND window : windowsOf(m_id)) {
                titles << titleOf(window);
            }
            say(u"its windows: %1"_s.arg(titles.join(u" | "_s)));
        }
        if (minute >= m_options.minutes) {
            m_endedBy = u"its %1 minutes were over"_s.arg(m_options.minutes);
            m_over = true;
        }
    }

    // The program closed as a person closes it (each of its windows asked to close), given a minute, and ended by
    // force where it is still there; the last of what it said read, and the summary written.
    int end()
    {
        QString howEnded = u"it had ended"_s;
        if (WaitForSingleObject(m_process, 0) != WAIT_OBJECT_0) {
            shootWindows(m_id, m_out, u"end"_s);
            for (HWND window : windowsOf(m_id)) {
                PostMessageW(window, WM_CLOSE, 0, 0);
            }
            QElapsedTimer waited;
            waited.start();
            while (WaitForSingleObject(m_process, 50) != WAIT_OBJECT_0 && waited.elapsed() < 60'000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
            }
            if (WaitForSingleObject(m_process, 0) == WAIT_OBJECT_0) {
                howEnded = u"its windows closed, it ended after %1 s"_s.arg(
                    static_cast<double>(waited.elapsed()) / 1000.0, 0, 'f', 1);
            } else {
                TerminateProcess(m_process, 1);
                WaitForSingleObject(m_process, 10'000);
                howEnded = u"its windows closed, it was STILL there after 60 s, and was ended by force"_s;
                m_early = true;
            }
        }
        DWORD code = 0;
        GetExitCodeProcess(m_process, &code);
        readLog();
        QStringList lines{
            u"ran: %1 minutes, the program's process %2; %3"_s.arg(minutes(), 0, 'f', 1).arg(m_id).arg(m_endedBy),
            u"ended: %1; its exit code %2"_s.arg(howEnded).arg(code),
            u"the flaky KVM went away %1 times"_s.arg(m_aways)};
        QStringList kinds;
        for (auto kind = m_kinds.cbegin(); kind != m_kinds.cend(); ++kind) {
            kinds << u"%1 %2"_s.arg(kind.key()).arg(kind.value());
        }
        lines << u"its error stream's lines by kind: %1"_s.arg(kinds.isEmpty() ? u"none"_s : kinds.join(u", "_s));
        const std::array<QString, 10> names{
            u"working set MB"_s, u"private MB"_s,  u"handles"_s,     u"threads"_s,   u"GDI objects"_s,
            u"USER objects"_s,   u"processor s"_s, u"connections"_s, u"log bytes"_s, u"diagnostics bytes"_s};
        lines << u"measure: first, at 1 h, last; slope per hour from minute 10, and over the second half"_s;
        const double last = m_minutes.empty() ? 0 : m_minutes.back();
        for (std::size_t at = 0; at < names.size(); ++at) {
            const std::vector<double>& ys = m_values[at];
            if (ys.empty()) {
                continue;
            }
            const auto hour = std::ranges::find_if(m_minutes, [](double minute) { return minute >= 60.0; });
            const QString atHour =
                hour == m_minutes.end()
                    ? u"-"_s
                    : QString::number(ys[static_cast<std::size_t>(hour - m_minutes.begin())], 'f', 1);
            const auto slope = slopePerHour(m_minutes, ys, 10.0);
            const auto later = slopePerHour(m_minutes, ys, last / 2.0);
            lines << u"  %1: %2, %3, %4; %5 /h, %6 /h"_s.arg(names[at])
                         .arg(ys.front(), 0, 'f', 1)
                         .arg(atHour)
                         .arg(ys.back(), 0, 'f', 1)
                         .arg(slope ? QString::number(*slope, 'f', 2) : u"-"_s)
                         .arg(later ? QString::number(*later, 'f', 2) : u"-"_s);
        }
        QList<std::pair<int, QString>> often;
        for (auto message = m_messages.cbegin(); message != m_messages.cend(); ++message) {
            often.append({message.value(), message.key()});
        }
        std::ranges::sort(often, [](const auto& one, const auto& other) { return one.first > other.first; });
        QFile counts(m_out.filePath(u"said-counts.txt"_s));
        if (counts.open(QIODevice::WriteOnly | QIODevice::Text)) {
            for (const auto& [count, message] : std::as_const(often)) {
                counts.write(u"%1\t%2\n"_s.arg(count).arg(message).toUtf8());
            }
        }
        write(lines);
        for (const QString& line : std::as_const(lines)) {
            say(line);
        }
        return m_early ? endedEarly : ranWhole;
    }

    Options m_options;
    Places m_at;
    QDir m_out;
    std::vector<Kvmd> m_kvmds;
    int m_awayAt = -1;
    int m_aways = 0;
    Silent m_silent;
    std::unique_ptr<JetKvmByHand> m_jet;
    std::unique_ptr<JetKvmViewerByHand> m_jetViewer;
    std::vector<Amt> m_amts;
    HANDLE m_process = nullptr;
    DWORD m_id = 0;
    QElapsedTimer m_clock;
    QTimer m_tick;
    QTimer m_pictures;
    QTimer m_away;
    QFile m_samples;
    QFile m_said;
    qint64 m_logRead = 0;
    QByteArray m_logRest;
    QHash<QString, int> m_kinds;
    QHash<QString, int> m_messages;
    int m_warnings = 0;
    bool m_lastKept = false;
    bool m_shot = false;
    bool m_over = false;
    bool m_early = false;
    QString m_endedBy = u"it was told to end"_s;
    std::vector<double> m_minutes;
    std::array<std::vector<double>, 10> m_values;
};

int run(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    // As the program names itself (ui/application.cpp): its profile is found by this name.
    QCoreApplication::setApplicationName(u"QKVM Desktop"_s);
    QCoreApplication::setApplicationVersion(QStringLiteral(QKVM_DESKTOP_VERSION));
    const std::optional<Options> options = optionsOf(QCoreApplication::arguments());
    if (!options) {
        std::fputs("qkvm-soak-wall --machine <NAME> --out <folder> (--program <qkvm-desktop.exe> [--minutes N] "
                   "[--every S] [--away M,F] | --clean)\n",
                   stderr);
        return notSetUp;
    }
    if (const QString why = whyNotHere(options->machine); !why.isEmpty()) {
        say(u"refused: "_s + why);
        return notSetUp;
    }
    const Places at = placesOfTheProgram();
    if (at.profile.isEmpty() || !at.profile.endsWith(u"/QKVM Desktop"_s) || localAppData().isEmpty()) {
        say(u"refused: the program's places cannot be told (%1)"_s.arg(at.profile));
        return notSetUp;
    }
    const QDir out(options->out);
    if (options->clean) {
        bool whole = false;
        for (const QString& line : cleanUp(at, out, whole)) {
            say(line);
        }
        return whole ? ranWhole : notCleaned;
    }
    if (!QFileInfo(options->program).isFile()) {
        say(u"refused: no program at %1"_s.arg(options->program));
        return notSetUp;
    }
    if (!QDir().mkpath(out.absolutePath()) ||
        !out.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
        say(u"refused: %1 is to be an empty folder"_s.arg(out.absolutePath()));
        return notSetUp;
    }
    if (programRuns()) {
        say(u"refused: the program runs already"_s);
        return notSetUp;
    }
    if (QFileInfo::exists(at.profile)) {
        say(u"refused: %1 is there already: nothing of it is to be lost"_s.arg(at.profile));
        return notSetUp;
    }
    const base::Result<QStringList> kept = core::windowsSecrets()->names();
    if (!kept || !kept.value().isEmpty()) {
        say(u"refused: Windows' Credential Manager holds secrets of the program already, or does not list them"_s);
        return notSetUp;
    }
    // What the program's cache holds now: only what the run adds to it is taken away at the end.
    QFile before(out.filePath(u"cache-before.txt"_s));
    if (!before.open(QIODevice::WriteOnly) ||
        before.write(
            QDir(at.cache).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).join(u'\n').toUtf8() +
            '\n') < 0) {
        say(u"refused: cache-before.txt could not be written"_s);
        return notSetUp;
    }
    before.close();
    int code = notSetUp;
    {
        Soak soak(*options, at);
        if (const QString problem = soak.begin(); !problem.isEmpty()) {
            say(u"not set up: "_s + problem);
            soak.write({u"not set up: "_s + problem});
        } else {
            code = soak.run();
        }
    }
    bool whole = false;
    const QStringList cleaned = cleanUp(at, out, whole);
    for (const QString& line : cleaned) {
        say(line);
    }
    QFile summary(out.filePath(u"summary.txt"_s));
    if (summary.open(QIODevice::Append | QIODevice::Text)) {
        summary.write((u"cleaned: "_s + cleaned.join(u"; "_s) + u'\n').toUtf8());
    }
    return whole ? code : notCleaned;
}

} // namespace

int main(int argc, char* argv[])
{
    try {
        return run(argc, argv);
    } catch (...) {
        std::fputs("the soak could not go on\n", stderr);
        return notSetUp;
    }
}
