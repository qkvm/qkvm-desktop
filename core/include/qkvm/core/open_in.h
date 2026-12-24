#pragma once

#include <array>

#include <QByteArray>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QString>
#include <QUrl>

#include <qkvm/base/result.h>

// Where else a machine is opened, from its menu ("Open in"; the web's open_in.py): its page on a MeshCentral, its
// RustDesk ID, its Remote Desktop host. A qKVM server lists a machine's to its operators and admins (Machine::openIn);
// of a KVM of this PC's own wall whoever sits here sets them (OwnKvm::openIn), and a file of the wall carries them
// (exchange.h). Plain links: no secret is taken for them or kept in them, nothing is fetched from them, and whether
// anything answers there is not looked at. Each is held to one rule, wherever it comes from (openInChecked).
namespace qkvm::core {

// The links of one machine, each as openInChecked gives it, and empty where there is none of that kind. Nothing in it
// is a secret, nor run: each is opened as a link of its own scheme, or an .rdp file of the host alone (SECURITY.md,
// "Open in").
struct OpenIn {
    QString meshCentral; // an https:// address, with no user, password or sign-in parameter in it
    QString rustDesk;    // 6 to 32 letters, digits, hyphens and underscores, opened as rustdesk://connection/new/<ID>
    QString rdp;         // a host name or an address, with :port where it is not 3389
    bool isEmpty() const { return meshCentral.isEmpty() && rustDesk.isEmpty() && rdp.isEmpty(); }

    bool operator==(const OpenIn&) const = default;
};

// The kinds there are, in the web's order (open_in.py): the name the server, the settings' file and a file of the wall
// have for each (KINDS), what it is called (CALLED), how many characters one may have (MOST), and which link of an
// OpenIn it is.
struct OpenInKind {
    QLatin1StringView name;
    QLatin1StringView called;
    qsizetype most;
    QString OpenIn::* link;
};
inline constexpr std::array<OpenInKind, 3> openInKinds{{
    {QLatin1StringView("meshcentral"), QLatin1StringView("MeshCentral"), 512, &OpenIn::meshCentral},
    {QLatin1StringView("rustdesk"), QLatin1StringView("RustDesk"), 32, &OpenIn::rustDesk},
    {QLatin1StringView("rdp"), QLatin1StringView("Remote Desktop"), 260, &OpenIn::rdp},
}};

// What was said for a link of a kind (typed, or read somewhere), as it is kept, the web's open_in.checked: blanks at
// its ends dropped (all of a RustDesk ID's, 123 456 789), its host in small letters without a dot at its end, the port
// its kind has anyway left out. Nothing said: empty. What is not one is refused ("invalid"), in words that say what is
// wrong with it and begin in small letters, for the sentence they are put into, and never show what was said.
base::Result<QString> openInChecked(const OpenInKind& kind, const QString& said);
// All three at once, as a box has them; the first that is not one is what is refused.
base::Result<OpenIn> openInChecked(const OpenIn& said);

// One machine's `open_in` as it was read (the server's answer, the settings' file), the web's open_in.kept: each link
// that is one, as it is kept; what is not one is left out. An object of no such links, or no object at all: none.
OpenIn openInFrom(const QJsonValue& said);
// The one rule for a host this program hands to Windows to open somewhere, the web's open_in._host: a host name, an
// IPv4 address as four numbers or an IPv6 address, one that a browser reads as the same host as it is read here. In
// small letters, an IPv6 address in brackets; empty for anything else. (For where a server says its people sign in as
// well: handoffFrom.)
QString openInHost(const QString& said);
// The link RustDesk's app opens at an ID openInChecked took; empty for anything else.
QUrl rustDeskLink(const QString& id);
// The Remote Desktop file of a host openInChecked took, as the page saves it: one line, the host and nothing else
// (Windows' Remote Desktop asks for the account and password itself); empty for anything else.
QByteArray rdpFileOf(const QString& host);
// The name that file is saved under, made of the machine's name as the page makes it: letters, digits, dots, hyphens
// and underscores, 60 at the most, "machine" where nothing is left; with ".rdp".
QString rdpFileName(const QString& machineName);

} // namespace qkvm::core
