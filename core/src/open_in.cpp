#include <qkvm/core/open_in.h>

#include <algorithm>
#include <optional>
#include <utility>

#include <QCoreApplication>
#include <QHostAddress>
#include <QJsonObject>
#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QUrlQuery>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

QString words(const char* text)
{
    return QCoreApplication::translate("OpenIn", text);
}

base::Error refused(const QString& why)
{
    return {"invalid", why.toStdString()};
}

} // namespace

// A host as the web's open_in._host takes it: a host name of labels of letters, digits, hyphens and the underscore a
// home network's names have (not all digits at its end: 127.1 is no address as written), an IPv4 address as four
// numbers without leading zeros, or an IPv6 address, in brackets or bare, with no zone. In small letters, an IPv6
// address in brackets; empty: none of those.
// (Nor a name whose last label is a number in hexadecimal, 0x and its digits: a browser reads every host that ends in
// a number as an IPv4 address, in decimal, octal or hexadecimal parts, so that 0xc0a8010a is 192.168.1.10 there, and
// would be another host here than there; the outside security review of 0.4.0's Open in, F1.)
QString openInHost(const QString& said)
{
    if (said.contains(u'%')) {
        return {};
    }
    QString name = said.toLower();
    while (name.endsWith(u'.')) {
        name.chop(1);
    }
    const bool bracketed = name.startsWith(u'[') && name.endsWith(u']');
    if (bracketed || name.contains(u':')) {
        QHostAddress address;
        return address.setAddress(bracketed ? name.mid(1, name.size() - 2) : name) &&
                       address.protocol() == QAbstractSocket::IPv6Protocol
                   ? u"[%1]"_s.arg(address.toString())
                   : QString();
    }
    static const QRegularExpression ipv4(u"\\A(0|[1-9][0-9]{0,2})(\\.(0|[1-9][0-9]{0,2})){3}\\z"_s);
    if (ipv4.match(name).hasMatch()) {
        const QStringList parts = name.split(u'.');
        return std::ranges::all_of(parts, [](const QString& part) { return part.toInt() <= 255; }) ? name : QString();
    }
    static const QRegularExpression label(u"\\A[a-z0-9_](?:[a-z0-9_-]{0,61}[a-z0-9_])?\\z"_s);
    const QStringList labels = name.split(u'.');
    const bool named = !name.isEmpty() && name.size() <= 253 &&
                       std::ranges::all_of(labels, [](const QString& one) { return label.match(one).hasMatch(); });
    const QString& last = labels.last();
    static const QRegularExpression hexadecimal(u"\\A0x[0-9a-f]*\\z"_s);
    const bool aNumber =
        std::ranges::all_of(last, [](QChar sign) { return sign.isDigit(); }) || hexadecimal.match(last).hasMatch();
    return named && !aNumber ? name : QString();
}

namespace {

// An https:// address taken apart as it is written: what stands between its "//" and the first "/", "?" or "#", which
// begins its path, query or fragment; the host and the port in that; and what follows it. `port` is empty where none
// is written, and `host` where it has none to be read so.
struct Written {
    QString authority;
    QString host;
    QString port;
    QString rest;
};

Written takenApart(const QString& said)
{
    constexpr qsizetype afterScheme = 8; // "https://"
    static const QRegularExpression pathOrQuery(u"[/?#]"_s);
    Written written;
    written.authority = said.mid(afterScheme);
    if (const qsizetype at = written.authority.indexOf(pathOrQuery); at >= 0) {
        written.rest = written.authority.mid(at);
        written.authority.truncate(at);
    }
    qsizetype colon = -1;
    if (written.authority.startsWith(u'[')) {
        const qsizetype closed = written.authority.indexOf(u']');
        if (closed < 0) {
            return written;
        }
        colon = written.authority.indexOf(u':', closed);
        written.host = written.authority.left(closed + 1);
    } else {
        if (written.authority.count(u':') > 1) {
            return written;
        }
        colon = written.authority.indexOf(u':');
        written.host = colon < 0 ? written.authority : written.authority.left(colon);
    }
    written.port = colon < 0 ? QString() : written.authority.mid(colon + 1);
    return written;
}

// A port as it is written: a number from 1 to 65535, or none of those (0).
int portOf(const QString& written)
{
    static const QRegularExpression digits(u"\\A[0-9]{1,5}\\z"_s);
    const int port = digits.match(written).hasMatch() ? written.toInt() : 0;
    return port <= 65535 ? port : 0;
}

// An address's path, query and fragment without a "?" or "#" that nothing follows, as the web's urlunsplit writes them.
QString withoutEmptyParts(const QString& rest)
{
    const qsizetype hash = rest.indexOf(u'#');
    QString before = hash < 0 ? rest : rest.left(hash);
    if (before.endsWith(u'?') && before.indexOf(u'?') == before.size() - 1) {
        before.chop(1);
    }
    return hash < 0 || hash == rest.size() - 1 ? before : before + rest.mid(hash);
}

// A MeshCentral page as the web's _meshcentral keeps it: https, a host, no user or password, a port that is one, and
// no parameter of those a sign-in or its secret goes in.
base::Result<QString> meshCentralFrom(const QString& said)
{
    const auto noPage = [] {
        return refused(words("the MeshCentral link must be the https:// address of the machine's page on your "
                             "MeshCentral"));
    };
    if (!said.startsWith("https://"_L1, Qt::CaseInsensitive)) {
        return noPage();
    }
    const Written written = takenApart(said);
    if (written.authority.isEmpty()) {
        return noPage();
    }
    // (A user is looked for where one is written, before the host, and nowhere else: an "@" in a query or a fragment
    // with no "/" before it is none; the outside review of 0.4.0, F13.)
    if (written.authority.contains(u'@')) {
        return refused(words("the MeshCentral link must not have a user name or password in it"));
    }
    if (!written.port.isEmpty() && portOf(written.port) == 0) {
        return refused(words("the MeshCentral link's port is not one"));
    }
    const QString host = openInHost(written.host);
    if (host.isEmpty()) {
        return refused(words("the MeshCentral link's host is not a host name or an address"));
    }
    const QUrl address(said, QUrl::StrictMode);
    if (!address.isValid() || address.scheme() != "https"_L1 || !address.userInfo().isEmpty()) {
        return noPage();
    }
    // (Its host read once, the one way: as written, and as Qt reads it, which must be the same host. Where they are
    // not, a browser may read a third: refused; the outside security review of 0.4.0's Open in, F1.)
    if (host != openInHost(address.host(QUrl::FullyEncoded))) {
        return refused(words("the MeshCentral link's host is not a host name or an address"));
    }
    static const QSet<QString> signingIn{u"login"_s,  u"token"_s, u"key"_s,  u"auth"_s,     u"pass"_s,   u"password"_s,
                                         u"passwd"_s, u"pwd"_s,   u"user"_s, u"username"_s, u"secret"_s, u"session"_s};
    const QList<std::pair<QString, QString>> items = QUrlQuery(address).queryItems(QUrl::FullyDecoded);
    if (std::ranges::any_of(items, [](const auto& item) { return signingIn.contains(item.first.toLower()); })) {
        return refused(words("the MeshCentral link must not carry a login token or a password: the wall keeps no "
                             "secret for it"));
    }
    const int port = portOf(written.port);
    const QString at = port == 0 || port == 443 ? host : u"%1:%2"_s.arg(host).arg(port);
    return "https://"_L1 + at + withoutEmptyParts(written.rest);
}

// A Remote Desktop host as the web's _rdp keeps it: a host, or an IPv6 address, which stands in brackets where a port
// follows it, with a port from 1 to 65535.
base::Result<QString> rdpFrom(const QString& said)
{
    const auto noHost = [] {
        return refused(words("the Remote Desktop host is not a host name or an address, with a port if it is not "
                             "3389"));
    };
    static const QRegularExpression digits(u"\\A[0-9]{1,5}\\z"_s);
    QString host = said;
    std::optional<QString> port;
    if (said.startsWith(u'[')) {
        const qsizetype end = said.indexOf(u']');
        const QString rest = end < 0 ? QString() : said.mid(end + 1);
        if (end < 0 || (!rest.isEmpty() && (!rest.startsWith(u':') || !digits.match(rest.mid(1)).hasMatch()))) {
            return refused(words("the Remote Desktop host is not a host name or an address"));
        }
        host = said.left(end + 1);
        if (!rest.isEmpty()) {
            port = rest.mid(1);
        }
    } else if (said.count(u':') == 1) {
        host = said.section(u':', 0, 0);
        port = said.section(u':', 1);
    }
    // (A colon is followed by a port: pc-7: is not pc-7, as [fd00::7]: is not [fd00::7]; the outside review of
    // 0.4.0's Open in, F12.)
    if (port && !digits.match(*port).hasMatch()) {
        return refused(words("the Remote Desktop port is not a number"));
    }
    const QString found = openInHost(host);
    if (found.isEmpty()) {
        return noHost();
    }
    if (port && portOf(*port) == 0) {
        return refused(words("the Remote Desktop port is a number from 1 to 65535"));
    }
    return !port || portOf(*port) == 3389 ? found : u"%1:%2"_s.arg(found).arg(portOf(*port));
}

bool isARustDeskId(const QString& id)
{
    static const QRegularExpression rustDesk(u"\\A[A-Za-z0-9][A-Za-z0-9_-]{5,31}\\z"_s);
    return rustDesk.match(id).hasMatch();
}

} // namespace

base::Result<QString> openInChecked(const OpenInKind& kind, const QString& said)
{
    QString text = said.trimmed();
    if (kind.name == "rustdesk"_L1) {
        // (An ID as the RustDesk app shows it, 123 456 789: its blanks are no part of it.)
        text.removeIf([](QChar sign) { return sign.isSpace(); });
    }
    if (text.isEmpty()) {
        return QString();
    }
    if (text.size() > kind.most) {
        return refused(words("the %1 link may have %2 characters at the most").arg(kind.called).arg(kind.most));
    }
    // (Printable ASCII and no blank: nothing else becomes a link, or a line of an .rdp file.)
    if (!std::ranges::all_of(text, [](QChar sign) { return sign.unicode() >= u'!' && sign.unicode() <= u'~'; })) {
        return refused(
            words("the %1 link may have letters, digits and punctuation only, on one line").arg(kind.called));
    }
    if (kind.name == "meshcentral"_L1) {
        return meshCentralFrom(text);
    }
    if (kind.name == "rdp"_L1) {
        return rdpFrom(text);
    }
    if (!isARustDeskId(text)) {
        return refused(words("a RustDesk ID has 6 to 32 letters, digits, hyphens and underscores (the ID the RustDesk "
                             "app shows), and no password"));
    }
    return text;
}

base::Result<OpenIn> openInChecked(const OpenIn& said)
{
    OpenIn links;
    for (const OpenInKind& kind : openInKinds) {
        base::Result<QString> link = openInChecked(kind, said.*kind.link);
        if (!link) {
            return link.error();
        }
        links.*kind.link = std::move(link).value();
    }
    return links;
}

OpenIn openInFrom(const QJsonValue& said)
{
    OpenIn links;
    const QJsonObject is = said.toObject();
    for (const OpenInKind& kind : openInKinds) {
        const QJsonValue value = is[kind.name];
        if (base::Result<QString> link = openInChecked(kind, value.toString()); value.isString() && link) {
            links.*kind.link = std::move(link).value();
        }
    }
    return links;
}

QUrl rustDeskLink(const QString& id)
{
    return isARustDeskId(id) ? QUrl(u"rustdesk://connection/new/"_s + id, QUrl::StrictMode) : QUrl();
}

QByteArray rdpFileOf(const QString& host)
{
    const base::Result<QString> asKept = openInChecked(openInKinds.back(), host);
    return !host.isEmpty() && asKept && asKept.value() == host ? "full address:s:" + host.toLatin1() + "\r\n"
                                                               : QByteArray();
}

QString rdpFileName(const QString& machineName)
{
    QString name = machineName;
    name.replace(QRegularExpression(u"[^A-Za-z0-9._-]+"_s), u"-"_s);
    name.remove(QRegularExpression(u"\\A[-.]+|[-.]+\\z"_s));
    name = name.left(60);
    name.remove(QRegularExpression(u"[-.]+\\z"_s));
    // (Not a name Windows keeps for a device, whatever follows it: CON.rdp is no file.)
    static const QRegularExpression device(u"\\A(con|prn|aux|nul|com[0-9]|lpt[0-9])(\\.|\\z)"_s,
                                           QRegularExpression::CaseInsensitiveOption);
    if (name.isEmpty() || device.match(name).hasMatch()) {
        name = u"machine"_s;
    }
    return name + u".rdp"_s;
}

} // namespace qkvm::core
