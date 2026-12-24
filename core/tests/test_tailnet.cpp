#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <windows.h>

#include <fcntl.h>
#include <io.h>

#include <qkvm/core/folder_rights.h>
#include <qkvm/core/tailnet.h>

#include "rights_by_hand.h"

using namespace Qt::StringLiterals;
using namespace qkvm::core;
using tailnet::Network;
using tailnet::Peer;
using tailnet::Said;

Q_DECLARE_METATYPE(Network)

namespace {

// The made-up command: this program itself, copied into a folder of the test's and started by tailnet::ask as
// Tailscale's or NetBird's is. What it does is in its environment, which it takes from the test. The real commands are
// never looked for here, and never run.
constexpr const char* doesWhat = "QKVM_TAILNET_STAND_IN"; // prints, waits, floods or leaves
constexpr const char* printsWhat = "QKVM_TAILNET_PRINTS"; // the file whose bytes it prints
constexpr const char* endsWith = "QKVM_TAILNET_CODE";     // its exit code
constexpr const char* notesIn = "QKVM_TAILNET_NOTES";     // the folder it writes what it saw into
constexpr const char* notItsOwn = "QKVM_TAILNET_HANDLE";  // a handle of the test's that can be inherited, by its number

std::string environment(const char* name)
{
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) {
        return {};
    }
    const std::string said(value);
    std::free(value); // NOLINT(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory): _dupenv_s's own
    return said;
}

// A note is there whole or not at all: written beside its name, and then given it.
void note(const std::string& name, const std::string& said)
{
    const std::string path = environment(notesIn) + "/" + name;
    const std::string beside = path + ".part";
    std::FILE* file = nullptr;
    if (fopen_s(&file, beside.c_str(), "wb") == 0) {
        std::fwrite(said.data(), 1, said.size(), file);
        std::fclose(file); // NOLINT(cppcoreguidelines-owning-memory): fopen_s's own
        MoveFileA(beside.c_str(), path.c_str());
    }
}

int standIn(int argc, char** argv)
{
    const std::string mode = environment(doesWhat);
    _setmode(_fileno(stdout), _O_BINARY);
    std::string arguments;
    for (int index = 1; index < argc; ++index) {
        arguments += std::string(argv[index]) + "\n";
    }
    std::string where(32768, '\0');
    where.resize(GetCurrentDirectoryA(static_cast<DWORD>(where.size()), where.data()));
    char typed = 0;
    const std::size_t input = std::fread(&typed, 1, 1, stdin);
    // (Whether that number is the test's file here too, or something of this program's own.)
    const auto handle = reinterpret_cast<HANDLE>(std::strtoull(environment(notItsOwn).c_str(), nullptr, 10));
    std::string file(32768, '\0');
    file.resize(std::min<std::size_t>(
        GetFinalPathNameByHandleA(handle, file.data(), static_cast<DWORD>(file.size()), 0), file.size()));
    const bool given = file.ends_with("the-tests-own");
    note("arguments", arguments);
    note("folder", where);
    note("input", std::to_string(input));
    note("window", GetConsoleWindow() != nullptr ? "seen" : "none");
    note("handle", given ? "given" : "not given");
    note(mode == "waits" ? "waiting" : "process", std::to_string(GetCurrentProcessId()));
    if (mode == "waits") {
        Sleep(60'000);
        return 0;
    }
    if (mode == "floods") {
        const std::string piece(4096, '[');
        while (std::fwrite(piece.data(), 1, piece.size(), stdout) == piece.size()) {
        }
        return 0;
    }
    if (mode == "leaves") {
        // It starts another that goes on, and holds what it prints into, and ends itself.
        _putenv_s(doesWhat, "waits");
        STARTUPINFOA start{};
        start.cb = sizeof(start);
        start.dwFlags = STARTF_USESTDHANDLES;
        start.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        start.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        start.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION made{};
        std::string line = std::string("\"") + argv[0] + "\" status --json";
        if (CreateProcessA(argv[0], line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &start,
                           &made) == FALSE) {
            return 3;
        }
        CloseHandle(made.hThread);
        CloseHandle(made.hProcess);
        // (Once that one is under way: it is what the test looks for.)
        for (int looked = 0; looked < 1000 &&
                             GetFileAttributesA((environment(notesIn) + "/waiting").c_str()) == INVALID_FILE_ATTRIBUTES;
             ++looked) {
            Sleep(10);
        }
    }
    std::FILE* prints = nullptr;
    if (fopen_s(&prints, environment(printsWhat).c_str(), "rb") == 0) {
        std::vector<char> piece(65536);
        for (std::size_t got = 0; (got = std::fread(piece.data(), 1, piece.size(), prints)) > 0;) {
            std::fwrite(piece.data(), 1, got, stdout);
        }
        std::fclose(prints); // NOLINT(cppcoreguidelines-owning-memory): fopen_s's own
    }
    std::fflush(stdout);
    return std::atoi(environment(endsWith).c_str());
}

QByteArray json(const QJsonObject& said)
{
    return QJsonDocument(said).toJson(QJsonDocument::Compact);
}

QJsonObject tailscaleMachine(const QString& name, const QJsonArray& addresses, const QJsonValue& online = true)
{
    return {{u"HostName"_s, name}, {u"TailscaleIPs"_s, addresses}, {u"Online"_s, online}};
}

// As Tailscale's status names them: each under a key of its own, in the order given.
QByteArray tailscaleSays(const QList<QJsonObject>& machines)
{
    QJsonObject peers;
    for (qsizetype index = 0; index < machines.size(); ++index) {
        peers.insert(u"nodekey:%1"_s.arg(index, 5, 10, u'0'), machines.at(index));
    }
    const QJsonObject itself = tailscaleMachine(u"this-pc"_s, {u"100.64.0.1"_s});
    return json({{u"BackendState"_s, u"Running"_s}, {u"Self"_s, itself}, {u"Peer"_s, peers}});
}

QJsonObject netbirdMachine(const QString& name, const QString& address, const QString& status = u"Connected"_s)
{
    return {{u"fqdn"_s, name}, {u"netbirdIp"_s, address}, {u"status"_s, status}};
}

QByteArray netbirdSays(const QList<QJsonObject>& machines)
{
    QJsonArray details;
    for (const QJsonObject& each : machines) {
        details.append(each);
    }
    return json({{u"peers"_s, QJsonObject{{u"total"_s, details.size()}, {u"details"_s, details}}},
                 {u"netbirdIp"_s, u"100.92.0.1/16"_s},
                 {u"fqdn"_s, u"this-pc.netbird.cloud"_s}});
}

bool write(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

// The made-up command in a folder of this test's own, that only this user may change, and what it saw.
struct Command {
    QTemporaryDir made;
    QTemporaryDir notes;
    QString folder = made.filePath(u"in place of it"_s);
    tailnet::Program program{Network::Tailscale, folder + u"/tailscale.exe"_s};

    bool ready(const char* does, const QByteArray& prints = {}, int code = 0)
    {
        qputenv(doesWhat, does);
        qputenv(printsWhat, notes.filePath(u"prints"_s).toLocal8Bit());
        qputenv(notesIn, notes.path().toLocal8Bit());
        qputenv(endsWith, QByteArray::number(code));
        return made.isValid() && notes.isValid() && testing::setList(made.path(), testing::onlyYours) &&
               QDir().mkpath(folder) && QFile::copy(QCoreApplication::applicationFilePath(), program.path) &&
               write(notes.filePath(u"prints"_s), prints);
    }
    ~Command()
    {
        qunsetenv(doesWhat);
        qunsetenv(notItsOwn);
    }
    Command() = default;
    Q_DISABLE_COPY_MOVE(Command)

    QByteArray saw(const QString& name) const
    {
        QFile file(notes.filePath(name));
        return file.open(QIODevice::ReadOnly) ? file.readAll() : "(nothing)"_ba;
    }
    bool wasRun() const { return QFileInfo::exists(notes.filePath(u"arguments"_s)); }

    // What came of asking it, and how often it was told.
    QList<Said> asked(tailnet::Limits limits = {}) const
    {
        QObject lifetime;
        QList<Said> told;
        tailnet::ask(program, &lifetime, [&told](const Said& said) { told.append(said); }, limits);
        // (Never before the call has returned.)
        if (!told.isEmpty()) {
            return {};
        }
        static_cast<void>(QTest::qWaitFor([&told] { return !told.isEmpty(); }, 60'000));
        QTest::qWait(30);
        return told;
    }
};

// Whether a process of the made-up command's, by the number it wrote down, has ended, or ends within ten seconds.
bool hasEnded(const QByteArray& process)
{
    const HANDLE one = OpenProcess(SYNCHRONIZE, FALSE, process.toUInt());
    if (one == nullptr) {
        return process.toUInt() != 0; // (there is none any more)
    }
    const bool ended = WaitForSingleObject(one, 10'000) == WAIT_OBJECT_0;
    CloseHandle(one);
    return ended;
}

} // namespace

class TestTailnet : public QObject {
    Q_OBJECT

private slots:
    void theMachinesTailscaleSaysAreOnline()
    {
        const Said said = tailnet::peersIn(
            Network::Tailscale,
            tailscaleSays({
                tailscaleMachine(u"rack-kvm"_s, {u"fd7a:115c:a1e0::7"_s, u"100.64.0.7"_s, u"100.64.0.77"_s}),
                tailscaleMachine(u"off"_s, {u"100.64.0.8"_s}, false),
                tailscaleMachine(u"not said"_s, {u"100.64.0.9"_s}, QJsonValue::Null),
                tailscaleMachine(u"said in words"_s, {u"100.64.0.10"_s}, u"true"_s),
                tailscaleMachine(u"only elsewhere"_s, {u"192.168.1.20"_s}),
                tailscaleMachine(u"nas"_s, {u"100.127.255.254"_s}),
            }));
        QCOMPARE(said.peers, (QList<Peer>{{u"100.64.0.7"_s, u"rack-kvm"_s}, {u"100.127.255.254"_s, u"nas"_s}}));
        QVERIFY(said.note.isEmpty());
    }

    void theMachinesNetbirdLists()
    {
        // (An idle one too: its client connects to it with the first packet sent to it.)
        const Said said = tailnet::peersIn(Network::NetBird,
                                           netbirdSays({
                                               netbirdMachine(u"rack-kvm.netbird.cloud"_s, u"100.92.0.7"_s),
                                               netbirdMachine(u"lazy.netbird.cloud"_s, u"100.92.0.9/32"_s, u"Idle"_s),
                                               netbirdMachine(u""_s, u"100.92.0.10"_s),
                                               netbirdMachine(u"elsewhere.netbird.cloud"_s, u"10.0.0.7"_s),
                                           }));
        QCOMPARE(said.peers,
                 (QList<Peer>{
                     {u"100.92.0.7"_s, u"rack-kvm"_s}, {u"100.92.0.9"_s, u"lazy"_s}, {u"100.92.0.10"_s, QString()}}));
        QVERIFY(said.note.isEmpty());
    }

    void onlyAnAddressOfTheSharedSpaceIsAMachineOfATailnet_data()
    {
        QTest::addColumn<QString>("address");
        QTest::addColumn<bool>("asked");
        const QList<std::pair<QString, bool>> rows{
            {u"100.64.0.0"_s, true},         {u"100.92.0.7"_s, true},    {u"100.127.255.255"_s, true},
            {u"100.63.255.255"_s, false},    {u"100.128.0.1"_s, false},  {u"127.0.0.1"_s, false},
            {u"169.254.169.254"_s, false},   {u"192.168.1.1"_s, false},  {u"8.8.8.8"_s, false},
            {u"100.92.0.07"_s, false},       {u" 100.92.0.7"_s, false},  {u"100.92.0.7 "_s, false},
            {u"100.92.7"_s, false},          {u"0x64.92.0.7"_s, false},  {u"1683750919"_s, false},
            {u"::ffff:100.92.0.7"_s, false}, {u"fd00::1"_s, false},      {u"rack.example"_s, false},
            {u"100.92.0.7:80"_s, false},     {u"100.92.0.7#x"_s, false}, {u""_s, false},
        };
        for (const auto& [address, asked] : rows) {
            QTest::newRow(address.isEmpty() ? "nothing" : qPrintable(address)) << address << asked;
        }
    }
    void onlyAnAddressOfTheSharedSpaceIsAMachineOfATailnet()
    {
        QFETCH(QString, address);
        QFETCH(bool, asked);
        QCOMPARE(tailnet::inSharedSpace(address), asked);
        const QList<Peer> wanted = asked ? QList<Peer>{{address, u"x"_s}} : QList<Peer>{};
        QCOMPARE(tailnet::peersIn(Network::Tailscale, tailscaleSays({tailscaleMachine(u"x"_s, {address})})).peers,
                 wanted);
        QCOMPARE(tailnet::peersIn(Network::NetBird, netbirdSays({netbirdMachine(u"x.netbird.cloud"_s, address)})).peers,
                 wanted);
    }

    // A machine's name is what somebody else calls it: one short line, whatever is in it.
    void aNameIsOneShortLine()
    {
        const QString turned = QString(QChar(0x202e)) + u"kvm"_s; // (a sign that turns what follows around)
        const QString forged = u"rack\r\nforged"_s + turned + QString(300, u'y');
        const Said tailscale =
            tailnet::peersIn(Network::Tailscale, tailscaleSays({tailscaleMachine(forged, {u"100.64.0.7"_s})}));
        const Said netbird = tailnet::peersIn(
            Network::NetBird, netbirdSays({netbirdMachine(forged + u".netbird.cloud"_s, u"100.92.0.7"_s)}));
        const QString wanted = (u"rack forged kvm"_s + QString(300, u'y')).left(60);
        QCOMPARE(tailscale.peers, (QList<Peer>{{u"100.64.0.7"_s, wanted}}));
        QCOMPARE(netbird.peers, (QList<Peer>{{u"100.92.0.7"_s, wanted}}));
        // Something else where a name belongs is none.
        QJsonObject odd = tailscaleMachine({}, {u"100.64.0.7"_s});
        odd.insert(u"HostName"_s, QJsonArray{u"x"_s});
        QCOMPARE(tailnet::peersIn(Network::Tailscale, tailscaleSays({odd})).peers,
                 (QList<Peer>{{u"100.64.0.7"_s, QString()}}));
    }

    // One name with bytes that are no text leaves nothing else unread.
    void aNameThatIsNoTextLeavesTheRestReadable()
    {
        QByteArray printed = tailscaleSays(
            {tailscaleMachine(u"HERE"_s, {u"100.64.0.7"_s}), tailscaleMachine(u"nas"_s, {u"100.64.0.8"_s})});
        printed.replace("HERE", "r\xff\xfek");
        const Said said = tailnet::peersIn(Network::Tailscale, printed);
        QCOMPARE(said.peers.size(), 2);
        QCOMPARE(said.peers.at(0).address, u"100.64.0.7"_s);
        QCOMPARE(said.peers.at(1), (Peer{u"100.64.0.8"_s, u"nas"_s}));
    }

    void whatIsNoStatusIsSaidSo_data()
    {
        QTest::addColumn<QByteArray>("printed");
        QTest::newRow("nothing") << QByteArray();
        QTest::newRow("words") << "Daemon status: NeedsLogin\n"_ba;
        QTest::newRow("null") << "null"_ba;
        QTest::newRow("a list") << "[]"_ba;
        QTest::newRow("another record") << "{\"error\": \"x\"}"_ba;
        QTest::newRow("machines of another kind") << "{\"Peer\": [1], \"peers\": {\"details\": {\"a\": 1}}}"_ba;
        QTest::newRow("cut short") << tailscaleSays({tailscaleMachine(u"x"_s, {u"100.64.0.7"_s})}).chopped(1);
        QTest::newRow("nested too deep") << "{\"Peer\": "_ba + QByteArray(100'000, '[');
    }
    void whatIsNoStatusIsSaidSo()
    {
        QFETCH(QByteArray, printed);
        for (const Network network : {Network::Tailscale, Network::NetBird}) {
            const Said said = tailnet::peersIn(network, printed);
            QVERIFY(said.peers.isEmpty());
            QCOMPARE(said.note,
                     tailnet::nameOf(network) +
                         u" could not say which machines it knows. Is it running, signed in and connected?"_s);
        }
    }

    void aTailnetWithNobodyElseIsSaidSo()
    {
        const QList<QByteArray> alone{"{\"Peer\": null}"_ba, "{\"Peer\": {}}"_ba,
                                      tailscaleSays({tailscaleMachine(u"off"_s, {u"100.64.0.8"_s}, false)}),
                                      "{\"Peer\": {\"a\": 7, \"b\": null, \"c\": {\"Online\": true}}}"_ba};
        for (const QByteArray& printed : alone) {
            const Said said = tailnet::peersIn(Network::Tailscale, printed);
            QVERIFY(said.peers.isEmpty());
            QCOMPARE(said.note, u"Tailscale lists no other machine that is online."_s);
        }
        for (const QByteArray& printed :
             {"{\"peers\": {\"total\": 0, \"details\": null}}"_ba, "{\"peers\": {\"details\": [7, null, {}]}}"_ba}) {
            const Said said = tailnet::peersIn(Network::NetBird, printed);
            QVERIFY(said.peers.isEmpty());
            QCOMPARE(said.note, u"NetBird lists no other machine."_s);
        }
    }

    void soManyMachinesAreAskedAtTheMost()
    {
        const auto many = [](int count) {
            QList<QJsonObject> machines;
            for (int index = 0; index < count; ++index) {
                machines.append(netbirdMachine(u"m%1.netbird.cloud"_s.arg(index),
                                               u"100.92.%1.%2"_s.arg(index / 250).arg(index % 250 + 1)));
            }
            return tailnet::peersIn(Network::NetBird, netbirdSays(machines));
        };
        const Said all = many(tailnet::mostPeers);
        QCOMPARE(all.peers.size(), tailnet::mostPeers);
        QVERIFY(all.note.isEmpty());
        const Said more = many(400);
        QCOMPARE(more.peers.size(), tailnet::mostPeers);
        QCOMPARE(more.peers.constFirst().name, u"m0"_s);
        QCOMPARE(more.note, u"NetBird lists 400 machines: only the first 256 were asked."_s);
    }

    // Where they are installed: in their own folder, then on PATH, by the full path; and never in a folder that is
    // wherever this program was started from, or on a network.
    void aCommandIsLookedForWhereItIsInstalled()
    {
        QTemporaryDir made;
        QVERIFY(made.isValid());
        const QString own = made.filePath(u"Program Files"_s);
        const QString first = made.filePath(u"first"_s);
        const QString second = made.filePath(u"second"_s);
        for (const QString& folder : {own + u"/Tailscale"_s, first, second + u"/netbird.exe"_s}) {
            QVERIFY(QDir().mkpath(folder));
        }
        QVERIFY(tailnet::installedIn(own, first + u';' + second).isEmpty());

        QVERIFY(write(first + u"/tailscale.exe"_s, "x"));
        QVERIFY(write(first + u"/netbird.exe"_s, "x"));
        const auto pathsOf = [](const QList<tailnet::Program>& programs) {
            QStringList paths;
            for (const tailnet::Program& each : programs) {
                paths.append(tailnet::nameOf(each.network) + u' ' + each.path);
            }
            return paths;
        };
        const QStringList onPath{u"Tailscale "_s + first + u"/tailscale.exe"_s,
                                 u"NetBird "_s + first + u"/netbird.exe"_s};
        // (A folder of that name, in `second`, is no program.)
        QCOMPARE(pathsOf(tailnet::installedIn(own, second + u';' + QDir::toNativeSeparators(first) + u";;"_s)), onPath);
        QVERIFY(write(own + u"/Tailscale/tailscale.exe"_s, "x"));
        QCOMPARE(pathsOf(tailnet::installedIn(own, first)),
                 (QStringList{u"Tailscale "_s + own + u"/Tailscale/tailscale.exe"_s, onPath.at(1)}));

        const QString was = QDir::currentPath();
        const auto back = qScopeGuard([was] { QDir::setCurrent(was); });
        QVERIFY(QDir::setCurrent(first));
        QVERIFY(tailnet::installedIn(QString(), u".;"_s).isEmpty());
        QVERIFY(tailnet::installedIn(u"."_s, u"..\\first;first;\\;"_s + first.left(2)).isEmpty());
        // This PC's own drive, by its name on the network: not looked in, whether it would answer or not.
        const QString share = u"\\\\127.0.0.1\\"_s + first.at(0) + u'$' + QDir::toNativeSeparators(first.mid(2));
        QVERIFY(tailnet::installedIn(share, share + u";\\\\?\\UNC"_s + share.mid(1)).isEmpty());
    }

    // What a link leads to lies in another folder, which is not judged with the link's: none is followed.
    void aLinkOfThatNameIsNotFollowed()
    {
        QTemporaryDir made;
        QVERIFY(made.isValid());
        const QString first = made.filePath(u"first"_s);
        const QString linked = made.filePath(u"linked"_s);
        QVERIFY(QDir().mkpath(first) && QDir().mkpath(linked) && write(first + u"/tailscale.exe"_s, "x"));
        if (CreateSymbolicLinkW(QDir::toNativeSeparators(linked + u"/tailscale.exe"_s).toStdWString().c_str(),
                                QDir::toNativeSeparators(first + u"/tailscale.exe"_s).toStdWString().c_str(),
                                SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) == FALSE) {
            QSKIP(qPrintable(u"this account may not make a symbolic link (%1)"_s.arg(GetLastError())));
        }
        QCOMPARE(tailnet::installedIn(QString(), first).size(), 1);
        QVERIFY(tailnet::installedIn(QString(), linked).isEmpty());
    }

    void theCommandIsAskedForItsStatusAndGivenNothingElse()
    {
        Command command;
        QVERIFY(command.ready("prints", tailscaleSays({tailscaleMachine(u"rack-kvm"_s, {u"100.64.0.7"_s})})));
        // A handle of this program's that can be inherited, as a line of a library's is: it is not given on.
        SECURITY_ATTRIBUTES inherited{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        const HANDLE own = CreateFileW(command.notes.filePath(u"the-tests-own"_s).toStdWString().c_str(), GENERIC_WRITE,
                                       FILE_SHARE_READ, &inherited, CREATE_NEW, 0, nullptr);
        QVERIFY(own != INVALID_HANDLE_VALUE);
        const auto closed = qScopeGuard([own] { CloseHandle(own); });
        qputenv(notItsOwn, QByteArray::number(static_cast<qulonglong>(reinterpret_cast<quintptr>(own))));

        const QList<Said> told = command.asked();
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.constFirst().note, QString());
        QCOMPARE(told.constFirst().peers, (QList<Peer>{{u"100.64.0.7"_s, u"rack-kvm"_s}}));
        QCOMPARE(command.saw(u"arguments"_s), "status\n--json\n"_ba);
        QCOMPARE(QFileInfo(QString::fromLocal8Bit(command.saw(u"folder"_s))), QFileInfo(command.folder));
        QCOMPARE(command.saw(u"input"_s), "0"_ba);
        QCOMPARE(command.saw(u"window"_s), "none"_ba);
        QCOMPARE(command.saw(u"handle"_s), "not given"_ba);
    }

    void aLongAnswerIsReadWhole()
    {
        Command command;
        QList<QJsonObject> machines;
        for (int index = 0; index < 2000; ++index) {
            machines.append(
                tailscaleMachine(QString(400, u'x'), {u"100.64.%1.%2"_s.arg(index / 250).arg(index % 250)}));
        }
        const QByteArray printed = tailscaleSays(machines);
        QVERIFY(printed.size() > 900'000);
        QVERIFY(command.ready("prints", printed));
        const QList<Said> told = command.asked({30'000, printed.size()});
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.constFirst().peers.size(), tailnet::mostPeers);
        QCOMPARE(told.constFirst().note, u"Tailscale lists 2000 machines: only the first 256 were asked."_s);
        // A byte more than is read of it: nothing is taken.
        const QList<Said> cut = command.asked({30'000, printed.size() - 1});
        QCOMPARE(cut.size(), 1);
        QVERIFY(cut.constFirst().peers.isEmpty());
        QVERIFY2(
            cut.constFirst().note.startsWith(u"Tailscale could not be asked: it said more than qKVM reads of it"_s),
            qPrintable(cut.constFirst().note));
    }

    void aCommandThatSaysNoIsSaidSoWithoutItsWords()
    {
        Command command;
        QVERIFY(command.ready("prints", tailscaleSays({tailscaleMachine(u"rack-kvm"_s, {u"100.64.0.7"_s})}), 1));
        const QList<Said> told = command.asked();
        QCOMPARE(told.size(), 1);
        QVERIFY(told.constFirst().peers.isEmpty());
        QCOMPARE(told.constFirst().note,
                 u"Tailscale could not say which machines it knows. Is it running, signed in and connected?"_s);
    }

    void aCommandThatDoesNotAnswerIsEndedInTime()
    {
        Command command;
        QVERIFY(command.ready("waits"));
        QElapsedTimer took;
        took.start();
        const QList<Said> told = command.asked({8'000, 1'000'000});
        QVERIFY2(took.elapsed() >= 7'900 && took.elapsed() < 40'000, QByteArray::number(took.elapsed()).constData());
        QCOMPARE(told.size(), 1);
        QVERIFY(told.constFirst().peers.isEmpty());
        QCOMPARE(told.constFirst().note, u"Tailscale could not be asked: it did not answer within 8 seconds."_s);
        QVERIFY(command.wasRun());
        QVERIFY(hasEnded(command.saw(u"waiting"_s)));
    }

    void aCommandThatNeverStopsTalkingIsEnded()
    {
        Command command;
        QVERIFY(command.ready("floods"));
        const QList<Said> told = command.asked({30'000, 1'000'000});
        QCOMPARE(told.size(), 1);
        QVERIFY(told.constFirst().peers.isEmpty());
        QCOMPARE(told.constFirst().note,
                 u"Tailscale could not be asked: it said more than qKVM reads of it (976 KB)."_s);
        QVERIFY(hasEnded(command.saw(u"process"_s)));
    }

    // Its end is its answer's end: one it started, which goes on and holds what it printed into, is not waited for, and
    // is ended with it.
    void whatTheCommandLeavesBehindIsEndedWithIt()
    {
        Command command;
        QVERIFY(command.ready("leaves", tailscaleSays({tailscaleMachine(u"rack-kvm"_s, {u"100.64.0.7"_s})})));
        const QList<Said> told = command.asked({30'000, 1'000'000});
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.constFirst().note, QString());
        QCOMPARE(told.constFirst().peers.size(), 1);
        QVERIFY(hasEnded(command.saw(u"waiting"_s)));
    }

    void whoeverAskedIsGoneSoTheCommandIsEndedAndNothingIsTold()
    {
        Command command;
        QVERIFY(command.ready("waits"));
        int told = 0;
        auto lifetime = std::make_unique<QObject>();
        tailnet::ask(command.program, lifetime.get(), [&told](const Said&) { ++told; }, {60'000, 1'000'000});
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(command.notes.filePath(u"waiting"_s)), 20'000);
        QElapsedTimer took;
        took.start();
        lifetime.reset();
        // (Not waited for by whoever lets go: the window it belongs to.)
        QVERIFY2(took.elapsed() < 1'000, QByteArray::number(took.elapsed()).constData());
        QVERIFY(hasEnded(command.saw(u"waiting"_s)));
        QTest::qWait(100);
        QCOMPARE(told, 0);
    }

    void whatIsNoProgramIsSaidSo()
    {
        Command command;
        QVERIFY(command.ready("prints"));
        QVERIFY(QFile::remove(command.program.path));
        QVERIFY(write(command.program.path, "no program"));
        const QList<Said> told = command.asked();
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.constFirst().note, u"Tailscale could not be asked: its program (%1) did not start."_s.arg(
                                             QDir::toNativeSeparators(command.program.path)));
        // And one that is not there any more: whose it is, Windows does not say.
        QVERIFY(QFile::remove(command.program.path));
        const QList<Said> gone = command.asked();
        QCOMPARE(gone.size(), 1);
        QCOMPARE(
            gone.constFirst().note,
            u"Tailscale was not asked: Windows did not say who may change its program or a folder it is in (%1)."_s.arg(
                QDir::toNativeSeparators(command.program.path)));
    }

    // One another account of this PC could have put there runs as whoever runs qKVM: it is not run at all.
    void aCommandAnotherAccountMayChangeIsNotRun_data()
    {
        QTest::addColumn<int>("which"); // 0: its file, 1: its folder, 2: the folder above that
        QTest::addColumn<QString>("rights");
        QTest::newRow("its file may be written") << 0 << u"(A;;0x1301bf;;;BU)"_s;
        QTest::newRow("a file may be put beside it") << 1 << u"(A;;0x2;;;BU)"_s;
        QTest::newRow("its folder may be put elsewhere") << 2 << u"(A;;0x40;;;BU)"_s;
    }
    void aCommandAnotherAccountMayChangeIsNotRun()
    {
        QFETCH(int, which);
        QFETCH(QString, rights);
        Command command;
        QVERIFY(command.ready("prints", tailscaleSays({tailscaleMachine(u"rack-kvm"_s, {u"100.64.0.7"_s})})));
        const QString changed = QStringList{command.program.path, command.folder, command.made.path()}.at(which);
        QVERIFY(testing::setList(changed, testing::onlyYours + rights));
        const QList<Said> told = command.asked();
        QCOMPARE(told.size(), 1);
        QVERIFY(told.constFirst().peers.isEmpty());
        QCOMPARE(
            told.constFirst().note,
            u"Tailscale was not asked: another account of this PC may change its program or a folder it is in (%1)."_s
                .arg(QDir::toNativeSeparators(changed)));
        QVERIFY(!command.wasRun());
        // Set right, it is asked.
        QVERIFY(testing::setList(changed, testing::onlyYours));
        const QList<Said> again = command.asked();
        QCOMPARE(again.size(), 1);
        QCOMPARE(again.constFirst().peers.size(), 1);
    }

    // As Windows writes the rights of a folder under Program Files, and of a file in it, where their installers put
    // them: it may be run.
    void aCommandWhereItsInstallerPutsItMayBeRun()
    {
        const QString installer = u"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464"_s;
        const QString folder = u"O:BAD:AI(A;ID;FA;;;"_s + installer + u")(A;CIIOID;GA;;;"_s + installer +
                               u")(A;ID;FA;;;SY)(A;OICIIOID;GA;;;SY)(A;ID;FA;;;BA)(A;OICIIOID;GA;;;BA)"
                               "(A;ID;0x1200a9;;;BU)(A;OICIIOID;GXGR;;;BU)(A;OICIIOID;GA;;;CO)(A;ID;0x1200a9;;;AC)"
                               "(A;OICIIOID;GXGR;;;AC)(A;ID;0x1200a9;;;S-1-15-2-2)(A;OICIIOID;GXGR;;;S-1-15-2-2)"_s;
        const QString file = u"O:BAD:AI(A;ID;FA;;;SY)(A;ID;FA;;;BA)(A;ID;0x1200a9;;;BU)(A;ID;0x1200a9;;;AC)"
                             "(A;ID;0x1200a9;;;S-1-15-2-2)"_s;
        for (const QString& written : {folder, file}) {
            PSECURITY_DESCRIPTOR descriptor = testing::descriptorOf(written);
            QVERIFY(descriptor != nullptr);
            const auto freed = qScopeGuard([descriptor] { LocalFree(descriptor); });
            QCOMPARE(changedByDescriptor(descriptor), ChangedBy::OnlyYou);
            QCOMPARE(aboveChangedByDescriptor(descriptor, true), ChangedBy::OnlyYou);
        }
    }
};

int main(int argc, char** argv)
try {
    if (!environment(doesWhat).empty()) {
        return standIn(argc, argv);
    }
    const QCoreApplication application(argc, argv);
    TestTailnet test;
    return QTest::qExec(&test, argc, argv);
} catch (...) {
    return 97;
}

#include "test_tailnet.moc"
