#pragma once

#include <functional>

#include <QByteArray>
#include <QList>
#include <QString>

class QObject;

// The other machines of this PC's tailnets, for Find devices, as the web finds them for its search (tailnet.py of web
// 0.4): Tailscale's own command and NetBird's are asked, each where it is installed on this PC (`status --json`), and
// nothing else is: nothing over a network, and not the named pipe Tailscale keeps its local API behind.
//
// What comes back is somebody else's text: read up to a size and within a time, and by its kind. A machine of it is
// asked whether it is a KVM only at an address of the shared space both give out (100.64.0.0/10), and nowhere else: not
// at this PC itself, a cloud's own address for its machines, or somewhere on the internet.
//
// The web's other way to NetBird, its management API with a token, is for a server in a container beside NetBird's. A
// PC without NetBird's client has no way to the machines of its network, so there is nothing here for it to find.
namespace qkvm::core::tailnet {

enum class Network { Tailscale, NetBird };

// The machines of a tailnet asked at the most: a search is for KVMs, not for a company's laptops. (As the web has it.)
inline constexpr qsizetype mostPeers = 256;

QString nameOf(Network network);

// Whether this is an address of the shared space (RFC 6598), written the plain way.
bool inSharedSpace(const QString& said);

struct Peer {
    QString address;
    QString name; // what that machine calls itself, as one short line; empty where it says none

    bool operator==(const Peer&) const = default;
};
struct Said {
    QList<Peer> peers;
    // What whoever searches is to know of it, a sentence: why the tailnet could not be asked, that it lists no machine,
    // or that it lists more than are asked. Empty where there is nothing to say.
    QString note;
};
// What `status --json` printed, read. Of Tailscale, the machines it says are online. Of NetBird, every machine it
// lists: one it shows as idle is one its client connects to with the first packet sent to it.
Said peersIn(Network network, const QByteArray& printed);

struct Program {
    Network network = Network::Tailscale;
    QString path;
};
// The tailnets whose command is installed on this PC, Tailscale's first: looked for, never run. In its own folder under
// Program Files, then in the folders of PATH; by its full path, so that a file of that name in the folder this program
// was started from is never taken for it. A folder on a network is not looked in (one that does not answer would hold
// the window), and neither is a link followed.
QList<Program> installed();
// The same, in the folders named: `programFiles`, and `path` as the environment writes PATH.
QList<Program> installedIn(const QString& programFiles, const QString& path);

struct Limits {
    int withinMs = 5'000;                             // for its whole answer, as the web gives it
    qsizetype mostBytes = qsizetype{8} * 1024 * 1024; // of its answer: some two thousand machines (the web's)
};
// Asks `program` for its machines, on a thread of its own: `done` is called once, with what came of it, on `lifetime`'s
// thread, never before this returns, and never once `lifetime` is gone, which ends the command at once.
//
// The command is run by its full path, with no window, no input and none of this program's handles, and is ended with
// whatever it started, at the latest when its time is over or this program ends. It is not run at all where another
// account of this PC could have changed it: its file, its folder, or a folder above it (folder_rights.h).
void ask(const Program& program, QObject* lifetime, std::function<void(Said)> done, Limits limits = {});

} // namespace qkvm::core::tailnet
