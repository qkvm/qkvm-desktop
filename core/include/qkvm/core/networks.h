#pragma once

#include <array>
#include <optional>

#include <QByteArray>
#include <QList>
#include <QMultiHash>
#include <QSet>
#include <QString>
#include <QtTypes>

#include <qkvm/base/result.h>

// The networks "Find devices" may look through: those this PC is on, and those somebody types. The rules and the words
// are the web's (0.6.1; its networks.py), and nothing is sent for any of it: Windows is asked what it knows.
//
// Two things are this program's own, as it looks from the PC somebody sits at and not from a server somebody else runs:
// link-local addresses (169.254.0.0/16) may be typed, as a KVM or a server's controller on a cable straight to the PC
// often has no other; and what else may be typed beside a network (an address, a range, an address with its port) is
// the search's to read (discovery.h).
//
// An IPv4 address is a number here, its first part the highest, as QHostAddress::toIPv4Address has it.
namespace qkvm::core::networks {

// A network of more addresses than this is listed as the part around this PC's own address.
inline constexpr int mostAround = 1024;
// That part, and what a VPN that gives one address and names no network is listed as: the 254 around it.
inline constexpr int aroundPrefix = 24;
// So many networks are listed at the most (a PC with many virtual switches has one for each).
inline constexpr qsizetype mostListed = 32;
// The addresses clouds' metadata services answer at that are inside the private spaces: what one says may be a
// machine's passwords. Never asked.
inline constexpr std::array<quint32, 2> metadataAddresses{0x646464C8U, 0xA9FEA9FEU}; // 100.100.100.200, 169.254.169.254

// A network, by its first address and the length of its mask.
struct Range {
    quint32 first = 0;
    int prefix = 32;

    quint32 last() const;
    // Every address of it.
    quint64 all() const { return quint64{last()} - first + 1; }
    // Those that can be a machine's: its first and its last are the network's own, but for a /31 and a /32.
    quint32 firstMachine() const { return prefix < 31 ? first + 1 : first; }
    quint32 lastMachine() const { return prefix < 31 ? last() - 1 : last(); }
    quint64 machines() const { return quint64{lastMachine()} - firstMachine() + 1; }
    QString text() const; // 10.0.5.0/24

    bool operator==(const Range&) const = default;
};

// The network an address is in, by the length of its mask.
Range networkOf(quint32 address, int prefix);
QString textOf(quint32 address);
// An address of four decimal numbers, and nothing else that is one to Windows or to Qt (three numbers, octal,
// hexadecimal): what is asked is precisely what was read.
std::optional<quint32> addressFrom(const QString& text);

// The private spaces of IPv4: RFC 1918's three, the shared space (100.64.0.0/10, a tailnet's addresses), and
// link-local.
enum class Space { None, Ten, OneSevenTwo, OneNineTwo, Shared, LinkLocal };
Space spaceOf(quint32 address);
// Whether both are of one private space, and with them everything between.
bool inOneSpace(quint32 first, quint32 last);

// An IPv4 address of this PC, and what Windows says of the interface it is on.
struct Interface {
    quint32 address = 0;
    int prefix = 32;
    QString name; // "Ethernet", "vEthernet (Default Switch)"
    // No hardware is behind it (a virtual switch, a VPN), and what Windows says it is then: "Hyper-V Virtual Ethernet
    // Adapter".
    bool isVirtual = false;
    QString about;
    // A switch of Hyper-V: its driver is Hyper-V's, or that of what it stands on is (standsOn). Its name is in the
    // language of the PC, and says nothing.
    bool ofASwitch = false;
    bool loopback = false; // this PC itself, whatever range the address is of
    // It has a way out: an IPv4 default route. How much Windows would rather take another: its metric, the interface's
    // with the route's.
    std::optional<quint64> wayOut;
    QByteArray mac; // its adapter's; none of a tunnel
    // Its medium is Bluetooth: a phone's connection, shared with this PC. Windows says of that adapter that no hardware
    // is behind it, and it is this PC's own all the same (hereOf).
    bool bluetooth = false;
};

// An adapter with hardware behind it that is up: the MAC address it has now, and the one it was made with. (They differ
// where Windows gives a Wi-Fi card another one for each network.)
struct Card {
    QByteArray mac;
    QByteArray permanentMac;
};

// A network a search may look through, as the box lists it.
struct Network {
    Range range;
    quint32 address = 0; // this PC's own there
    // Of its interface; of each, where two of them are on it (a cable and a Wi-Fi). Of those a virtual one is called
    // that beside a real one: a VPN into another network of the same numbers is on this line too, and which of the two
    // is asked is up to Windows' routes.
    QString name;
    bool isVirtual = false; // every one of them is
    QString about;
    bool main = false;           // the one that is ticked until somebody unticks it (hereOf)
    std::optional<Range> partOf; // the whole network, where only the part around this PC is listed
    bool sizeUnknown = false;    // Windows says one address and no network (a /32): what is listed is what is around it

    bool operator==(const Network&) const = default;
};

// What this PC is on: the networks there are to choose from, and its own addresses, which a search never asks.
struct Here {
    QList<Network> networks;
    QSet<quint32> own;
    QString leftOut; // why none of them is the main one, where none is: a sentence for the box

    bool operator==(const Here&) const = default;
};

// Every IPv4 address of this PC's interfaces that are up. None where Windows does not say.
QList<Interface> interfaces();
// This PC's cards that are up, whether they have an address or not.
QList<Card> cards();
// Whether an adapter is one of `these`, or stands on one, in as many layers as there are: by their numbers, `below` as
// Windows has it (each layer to the one under it).
bool standsOn(quint32 adapter, const QMultiHash<quint32, quint32>& below, const QSet<quint32>& these);
// The address this PC's internet traffic leaves by, as Windows' routes have it. None without a way out.
std::optional<quint32> mainAddress();
// What a search may look through, of a PC with these addresses and cards whose internet traffic leaves by `out`.
//
// An adapter that has taken over the MAC address of a card is that card to the network, and not a virtual one: the
// switch of Hyper-V that goes out by a card has this PC's address in the card's place, and a team has it in its cards'.
// Nor is one over Bluetooth virtual, whatever Windows says of it: a phone's shared connection, as one over Wi-Fi is.
//
// The main network is one of a real adapter with a way out, never one of a VPN, a tailnet or another virtual adapter,
// also where that is the PC's way out: what is behind it is often somebody else's. The one virtual adapter that can
// have it is a switch of Hyper-V with a way out, where a card is up and no real adapter has an address (a link-local
// one is none): the cards are under the switch then, whatever its MAC address, and its network is this PC's own. It is
// called virtual all the same. Of several it is the one Windows prefers. It comes first, as large as it is, and of a
// larger one than a /24 the 254 around the PC. There is none, and `leftOut` says why, where neither has a way out, and
// where that one is in the shared space (a carrier's: others are on it) or in no private one.
//
// Then every other private one, each as large as it is or as the part around this PC. Not among them: a public network,
// a link-local one, one of the shared space on any other virtual adapter (a tailnet lists its machines itself), and
// whatever is on the loopback interface.
Here hereOf(std::optional<quint32> out, QList<Interface> there, const QList<Card>& cards = {});
Here here();

// A network as it is written (10.0.5.0/24; an address inside it does as well), where a search may be given it: wholly
// in one of the private spaces. How large it is, is not looked at. "invalid", in a sentence for whoever typed it.
base::Result<Range> read(const QString& text);
// A number as the web writes one, in thousands ("1,276"), and so many addresses in words ("1 address").
QString numberOf(quint64 number);
QString counted(quint64 addresses);
// The sentence for what is not private: `written`, and what it is no private one of ("network", "address", "range").
base::Error notPrivate(const QString& written, const QString& what);

} // namespace qkvm::core::networks
