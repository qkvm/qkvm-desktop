#include <qkvm/core/amt_answers.h>

#include <algorithm>
#include <cctype>
#include <initializer_list>

#include <QCryptographicHash>
#include <QRandomGenerator>
#include <QSet>
#include <QUuid>
#include <QXmlStreamReader>

#include <qkvm/core/wiped.h>

#include "cng.h"

using namespace Qt::StringLiterals;

namespace qkvm::core::amt {

bool isOwnNumber(QStringView text) noexcept
{
    constexpr qsizetype digits = 32;
    const QStringView prefix = u"amt:";
    if (text.size() != prefix.size() + digits || !text.startsWith(prefix)) {
        return false;
    }
    return std::ranges::all_of(text.sliced(prefix.size()), [](QChar sign) {
        return (sign >= u'0' && sign <= u'9') || (sign >= u'a' && sign <= u'f');
    });
}

QString ownNumber(QStringView guid)
{
    constexpr qsizetype digits = 32;
    constexpr qsizetype fewestDifferent = 4;
    // AMI's placeholder, which the firmware of boards whose maker left it in gives for every one of them, in either
    // byte order: no PC's number (SPEC section 8, as a server's controller's is read; T9).
    static const QList<QString> placeholders{u"03000200040005000006000700080009"_s,
                                             u"00020003000400050006000700080009"_s};
    const QString lowered = guid.toString().toLower();
    const auto hex = [](QChar sign) { return (sign >= u'0' && sign <= u'9') || (sign >= u'a' && sign <= u'f'); };
    const bool shaped = lowered.size() == digits && std::ranges::all_of(lowered, hex);
    if (!shaped || QSet<QChar>(lowered.begin(), lowered.end()).size() < fewestDifferent ||
        placeholders.contains(lowered)) {
        return {};
    }
    const QByteArray hashed = QCryptographicHash::hash(lowered.toLatin1(), QCryptographicHash::Sha256).toHex();
    return u"amt:"_s + QString::fromLatin1(hashed.left(digits));
}

std::optional<QString> numberSaid(const QList<QString>& said, bool asARecord)
{
    if (asARecord || said.size() > 1) {
        return std::nullopt;
    }
    const QString text = said.value(0).trimmed();
    if (std::ranges::all_of(text, [](QChar sign) { return sign == u'0'; })) {
        return QString(); // (not said, said empty, or noughts alone)
    }
    constexpr qsizetype digits = 32;
    const bool hex =
        text.size() == digits && std::ranges::all_of(text, [](QChar sign) {
            return (sign >= u'0' && sign <= u'9') || (sign >= u'a' && sign <= u'f') || (sign >= u'A' && sign <= u'F');
        });
    if (!hex) {
        return std::nullopt;
    }
    return ownNumber(text); // (empty where it has fewer than four different digits, or is AMI's placeholder)
}

namespace {

// How long the engine may take over a question, as the question says it (the web's TIMEOUT).
constexpr char operationTimeout[] = "PT30S";
// What a challenge hands out to be sent back may be so long, and of these signs (the web's HANDED).
constexpr qsizetype mostHanded = 1024;
// What a 401 says of how it is to be signed in to is read only so long, a challenge with so many fields at the most,
// each named in so many signs (an engine's is some 200 signs, of six fields): what is longer is no engine's, and is
// refused before anything of it is weighed, so that reading it costs as little as its length. It is read on the
// interface thread, for every engine a discovery asks (the outside review of AMT steps 1 to 4, M2).
constexpr qsizetype longestChallenges = qsizetype{16} * 1024;
constexpr int mostFields = 32;
constexpr qsizetype longestFieldName = 64;
// An answer's elements are read so deep, so many of them, each text so long; and each with so many attributes at the
// most, its namespaces among them (a few in every answer of a real engine): Qt's reader weighs each attribute of an
// element against every one before it, so that one of thousands would hold the interface thread (M2 too).
constexpr int deepest = 32;
constexpr int mostElements = 16'384;
constexpr qsizetype longestText = 512;
constexpr int mostAttributes = 64;
// The namespace an element is in is no longer than this (an engine's are under a hundred signs), and is kept once for
// every element in it: one declared on the root and copied into each of sixteen thousand elements was some 2 GiB, from
// an answer of 128 KiB (T3).
constexpr qsizetype longestNamespace = 256;
// A fault is said in so many bytes at the most, as its words are handed on (UTF-8): the opening's 22 and the engine's
// reason, which is held to 200 signs (each up to three bytes there), cut short to fit (F1).
constexpr qsizetype longestFaultSaid = 300;

bool isHanded(QByteArrayView said) noexcept
{
    return !said.isEmpty() && said.size() <= mostHanded && std::ranges::all_of(said, [](char sign) {
        return sign >= ' ' && sign <= '~' && sign != '"' && sign != '\\';
    });
}

// Text that goes into a question as text.
QByteArray escaped(QStringView text)
{
    return text.toString().toHtmlEscaped().toUtf8();
}

QByteArray envelope(QByteArrayView action, QByteArrayView resource, QByteArrayView body)
{
    const QByteArray id = QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
    return "<?xml version=\"1.0\" encoding=\"utf-8\"?><s:Envelope xmlns:s=\"" + QByteArray(soapNamespace) +
           "\" xmlns:a=\"" + addressing + "\" xmlns:w=\"" + wsmanNamespace +
           "\"><s:Header><a:Action s:mustUnderstand=\"true\">" + action.toByteArray() + "</a:Action><a:To>" + wsman +
           "</a:To><w:ResourceURI>" + resource.toByteArray() + "</w:ResourceURI><a:MessageID>uuid:" + id +
           "</a:MessageID><a:ReplyTo><a:Address>" + anonymous + "</a:Address></a:ReplyTo><w:OperationTimeout>" +
           operationTimeout + "</w:OperationTimeout></s:Header><s:Body>" + body.toByteArray() +
           "</s:Body></s:Envelope>";
}

// A hash of the bytes, by Windows (whatever it keeps of them while it works is Windows' to write over), in small hex;
// and Qt's where Windows makes none, which never comes about on a Windows this program runs on.
QByteArray hexHashOf(QByteArrayView bytes, bool sha256)
{
    const qsizetype length = sha256 ? 32 : 16;
    QByteArray made(length, Qt::Uninitialized);
    const BCRYPT_ALG_HANDLE algorithm = sha256 ? BCRYPT_SHA256_ALG_HANDLE : BCRYPT_MD5_ALG_HANDLE;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): Windows reads them and writes nothing there
    auto* const from = reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data()));
    if (!cng::worked(BCryptHash(algorithm, nullptr, 0, from, static_cast<ULONG>(bytes.size()),
                                reinterpret_cast<PUCHAR>(made.data()), static_cast<ULONG>(length)))) {
        made = QCryptographicHash::hash(bytes, sha256 ? QCryptographicHash::Sha256 : QCryptographicHash::Md5);
    }
    QByteArray hex = made.toHex();
    wipeInPlace(made);
    return hex;
}

// Shown as words: printable, its blanks one, cut short (never right after a blank). A sign past the first 65,536 comes
// as two halves: read as one sign, and kept whole or not at all (030c-1-F12); a half alone prints nothing.
QString plain(QStringView text, qsizetype most)
{
    QString said;
    bool blank = false;
    for (qsizetype at = 0; at < text.size(); ++at) {
        const qsizetype width =
            at + 1 < text.size() && text.at(at).isHighSurrogate() && text.at(at + 1).isLowSurrogate() ? 2 : 1;
        const char32_t sign =
            width == 2 ? QChar::surrogateToUcs4(text.at(at), text.at(at + 1)) : char32_t{text.at(at).unicode()};
        const QStringView whole = text.sliced(at, width);
        at += width - 1;
        if (QChar::isSpace(sign)) {
            blank = !said.isEmpty();
            continue;
        }
        if (!QChar::isPrint(sign)) {
            continue;
        }
        if (said.size() + (blank ? 1 : 0) + width > most) {
            break; // (a text cut short at its length ends in no blank, L7's harness found one; and in no half of a
                   // sign)
        }
        if (blank) {
            said.append(u' ');
            blank = false;
        }
        said.append(whole);
    }
    return said;
}

// Whether this begins with the XML declaration: "<?xml" and XML's white space after it. An instruction whose name only
// begins so ("<?xml-stylesheet") is none (R2).
bool isTheDeclaration(QByteArrayView rest)
{
    constexpr qsizetype opening = 5; // "<?xml"
    if (rest.size() <= opening || !rest.startsWith("<?xml")) {
        return false;
    }
    const char after = rest.at(opening);
    return after == ' ' || after == '\t' || after == '\r' || after == '\n';
}

// The encoding an XML declaration at the very beginning names, in small letters; empty where it names none or there is
// none.
QByteArray declaredEncoding(QByteArrayView data)
{
    QByteArrayView rest = data;
    if (rest.startsWith("\xEF\xBB\xBF")) {
        rest = rest.sliced(3);
    }
    if (!isTheDeclaration(rest)) {
        return {};
    }
    const qsizetype end = rest.indexOf("?>");
    const QByteArray declaration = (end < 0 ? rest : rest.first(end)).toByteArray().toLower();
    const qsizetype named = declaration.indexOf("encoding");
    if (named < 0) {
        return {};
    }
    qsizetype at = named + 8;
    // (Past XML's white space around its "=": a blank, a tab, a line's end, 030c-1-F14.)
    while (at < declaration.size() &&
           (declaration.at(at) == ' ' || declaration.at(at) == '\t' || declaration.at(at) == '\r' ||
            declaration.at(at) == '\n' || declaration.at(at) == '=')) {
        ++at;
    }
    if (at >= declaration.size() || (declaration.at(at) != '"' && declaration.at(at) != '\'')) {
        return "?";
    }
    const char quote = declaration.at(at);
    const qsizetype closed = declaration.indexOf(quote, at + 1);
    return closed < 0 ? QByteArray("?") : declaration.mid(at + 1, closed - at - 1);
}

// The answer after the XML declaration it begins with, where it begins with one (after a byte-order mark or not):
// whatever the declaration holds, a quote among it, ends with it. Nothing where the declaration does not end. An
// instruction that is no declaration stays in what this gives (R2).
QByteArrayView afterTheDeclaration(QByteArrayView data)
{
    QByteArrayView rest = data;
    if (rest.startsWith("\xEF\xBB\xBF")) {
        rest = rest.sliced(3);
    }
    if (!isTheDeclaration(rest)) {
        return rest;
    }
    const qsizetype end = rest.indexOf("?>");
    return end < 0 ? QByteArrayView() : rest.sliced(end + 2);
}

// Whether an element of the answer, or its XML declaration, as its bytes say it, has more than mostAttributes: its "="
// between its "<" and its ">", outside quotes. (No comment, section of character data or instruction after the
// declaration comes to it, which a quote in could hide what follows from this count: soapOf refuses them first, T8.)
bool overladen(QByteArrayView data)
{
    bool inside = false;
    char quote = 0;
    int said = 0;
    for (const char sign : data) {
        if (quote != 0) {
            quote = sign == quote ? char{0} : quote;
        } else if (!inside) {
            inside = sign == '<';
            said = 0;
        } else if (sign == '"' || sign == '\'') {
            quote = sign;
        } else if (sign == '>') {
            inside = false;
        } else if (sign == '=' && ++said > mostAttributes) {
            return true;
        }
    }
    return false;
}

base::Error notSoap(int status)
{
    return {"bad_response", u"The machine's answer is not SOAP (HTTP %1)"_s.arg(status).toStdString()};
}

} // namespace

QByteArray getOf(QByteArrayView resource)
{
    return envelope(QByteArray(transfer) + "/Get", resource, {});
}

QByteArray enumerateOf(QByteArrayView resource)
{
    return envelope(QByteArray(enumeration) + "/Enumerate", resource,
                    "<n:Enumerate xmlns:n=\"" + QByteArray(enumeration) + "\"/>");
}

QByteArray pullOf(QByteArrayView resource, QStringView handle)
{
    return envelope(QByteArray(enumeration) + "/Pull", resource,
                    "<n:Pull xmlns:n=\"" + QByteArray(enumeration) + "\"><n:EnumerationContext>" + escaped(handle) +
                        "</n:EnumerationContext><n:MaxElements>" + QByteArray::number(mostItems) +
                        "</n:MaxElements></n:Pull>");
}

QByteArray powerChangeOf(int state)
{
    const QByteArray service(powerService);
    return envelope(service + "/RequestPowerStateChange", service,
                    "<r:RequestPowerStateChange_INPUT xmlns:r=\"" + service + "\"><r:PowerState>" +
                        QByteArray::number(state) + "</r:PowerState><r:ManagedElement><a:Address>" + anonymous +
                        "</a:Address><a:ReferenceParameters><w:ResourceURI>" + cimSchema +
                        "CIM_ComputerSystem</w:ResourceURI><w:SelectorSet><w:Selector "
                        "Name=\"CreationClassName\">CIM_ComputerSystem</w:Selector><w:Selector "
                        "Name=\"Name\">ManagedSystem</w:Selector></w:SelectorSet></a:ReferenceParameters></"
                        "r:ManagedElement></r:RequestPowerStateChange_INPUT>");
}

const QList<QString>& destructiveBootOptions()
{
    static const QList<QString> options{u"PlatformErase"_s, u"SecureErase"_s, u"ConfigurationDataReset"_s,
                                        u"ReflashBIOS"_s,   u"UseIDER"_s,     u"UserPasswordBypass"_s};
    return options;
}

QByteArray bootSettingsPutOf(const QHash<QString, QList<QString>>& said, bool biosSetup)
{
    // In the order of the class reference (the web's BOOT_PUT_PROPERTIES).
    static const QList<QString> properties{
        u"BIOSPause"_s,       u"BIOSSetup"_s,         u"BootMediaIndex"_s,         u"ConfigurationDataReset"_s,
        u"ElementName"_s,     u"EnforceSecureBoot"_s, u"FirmwareVerbosity"_s,      u"ForcedProgressEvents"_s,
        u"IDERBootDevice"_s,  u"InstanceID"_s,        u"LockKeyboard"_s,           u"LockPowerButton"_s,
        u"LockResetButton"_s, u"LockSleepButton"_s,   u"OwningEntity"_s,           u"PlatformErase"_s,
        u"ReflashBIOS"_s,     u"SecureErase"_s,       u"UefiBootNumberOfParams"_s, u"UseIDER"_s,
        u"UseSOL"_s,          u"UseSafeMode"_s,       u"UserPasswordBypass"_s};
    static const QList<QString> identifiers{u"InstanceID"_s, u"ElementName"_s, u"OwningEntity"_s};
    static const QList<QString> numbers{u"BootMediaIndex"_s, u"FirmwareVerbosity"_s, u"IDERBootDevice"_s,
                                        u"UefiBootNumberOfParams"_s};
    const QByteArray resource(bootSettings);
    QByteArray held;
    for (const QString& key : properties) {
        QByteArray value;
        if (key == u"BIOSSetup"_s) {
            value = biosSetup ? "true" : "false";
        } else if (!said.contains(key)) {
            continue;
        } else if (identifiers.contains(key)) {
            const QList<QString> texts = said.value(key);
            if (texts.size() != 1 || texts.first().isEmpty()) {
                continue;
            }
            value = escaped(texts.first());
        } else {
            value = numbers.contains(key) ? "0" : "false";
        }
        held += "<r:" + key.toLatin1() + ">" + value + "</r:" + key.toLatin1() + ">";
    }
    return envelope(QByteArray(transfer) + "/Put", resource,
                    "<r:AMT_BootSettingData xmlns:r=\"" + resource + "\">" + held + "</r:AMT_BootSettingData>");
}

QByteArray bootConfigRoleOf(int role)
{
    const QByteArray service = QByteArray(cimSchema) + "CIM_BootService";
    return envelope(service + "/SetBootConfigRole", service,
                    "<r:SetBootConfigRole_INPUT xmlns:r=\"" + service + "\"><r:BootConfigSetting><a:Address>" +
                        anonymous + "</a:Address><a:ReferenceParameters><w:ResourceURI>" + cimSchema +
                        "CIM_BootConfigSetting</w:ResourceURI><w:SelectorSet><w:Selector "
                        "Name=\"InstanceID\">" +
                        escaped(u"Intel(r) AMT: Boot Configuration 0") +
                        "</w:Selector></w:SelectorSet></a:ReferenceParameters></r:BootConfigSetting><r:Role>" +
                        QByteArray::number(role) + "</r:Role></r:SetBootConfigRole_INPUT>");
}

bool isAListingHandle(QStringView handle) noexcept
{
    constexpr qsizetype longest = 256;
    return !handle.isEmpty() && handle.size() <= longest && std::ranges::all_of(handle, [](QChar sign) {
        const char16_t at = sign.unicode();
        return (at >= u'A' && at <= u'Z') || (at >= u'a' && at <= u'z') || (at >= u'0' && at <= u'9') || at == u'+' ||
               at == u'/' || at == u'=' || at == u':' || at == u'.' || at == u'_' || at == u'-';
    });
}

std::optional<Challenge> challengeFrom(QByteArrayView said)
{
    if (said.size() > longestChallenges) {
        return std::nullopt;
    }
    const auto isTokenSign = [](char sign) {
        return (sign >= 'A' && sign <= 'Z') || (sign >= 'a' && sign <= 'z') || (sign >= '0' && sign <= '9') ||
               QByteArrayView("!#$%&'*+.^_`|~-").contains(sign);
    };
    const auto skip = [&said](qsizetype& at, QByteArrayView signs) {
        while (at < said.size() && signs.contains(said.at(at))) {
            ++at;
        }
    };
    const auto token = [&said, &isTokenSign](qsizetype& at) {
        const qsizetype from = at;
        while (at < said.size() && isTokenSign(said.at(at))) {
            ++at;
        }
        return said.sliced(from, at - from).toByteArray();
    };
    qsizetype at = 0;
    while (at < said.size()) {
        // A challenge: its scheme, then its fields (name=value, a comma between each two), until the next challenge's
        // scheme, which is a word with no "=" behind it.
        skip(at, " \t,");
        const QByteArray scheme = token(at);
        if (scheme.isEmpty()) {
            return std::nullopt; // (what is no challenge at all: nothing of it is guessed at)
        }
        // Its fields by the names a Digest challenge has, the first of each (as the web's): any other is counted and
        // passed over. (Each looked up by its name at once: nothing is weighed against all that came before it.)
        std::optional<QByteArray> realm;
        std::optional<QByteArray> nonce;
        std::optional<QByteArray> opaque;
        std::optional<QByteArray> algorithm;
        std::optional<QByteArray> stale;
        std::optional<QByteArray> qop;
        int fields = 0;
        while (at < said.size()) {
            qsizetype from = at;
            skip(from, " \t,");
            qsizetype after = from;
            const QByteArray name = token(after);
            qsizetype equals = after;
            skip(equals, " \t");
            if (name.isEmpty() || equals >= said.size() || said.at(equals) != '=') {
                break; // (another challenge, or the end)
            }
            if (name.size() > longestFieldName || ++fields > mostFields) {
                return std::nullopt;
            }
            qsizetype value = equals + 1;
            skip(value, " \t");
            QByteArray text;
            if (value < said.size() && said.at(value) == '"') {
                ++value;
                bool closed = false;
                while (value < said.size() && text.size() <= mostHanded) {
                    const char sign = said.at(value++);
                    if (sign == '"') {
                        closed = true;
                        break;
                    }
                    if (sign == '\\' && value < said.size()) {
                        text.append(said.at(value++));
                        continue;
                    }
                    text.append(sign);
                }
                if (!closed) {
                    return std::nullopt;
                }
            } else {
                while (value < said.size() && said.at(value) != ',' && said.at(value) != ' ' &&
                       said.at(value) != '\t' && said.at(value) != '"' && text.size() <= mostHanded) {
                    text.append(said.at(value++));
                }
            }
            if (text.size() > mostHanded) {
                return std::nullopt;
            }
            const QByteArray lower = name.toLower();
            std::optional<QByteArray>* const kept = lower == "realm"       ? &realm
                                                    : lower == "nonce"     ? &nonce
                                                    : lower == "opaque"    ? &opaque
                                                    : lower == "algorithm" ? &algorithm
                                                    : lower == "stale"     ? &stale
                                                    : lower == "qop"       ? &qop
                                                                           : nullptr;
            if (kept != nullptr && !kept->has_value()) {
                *kept = text;
            }
            at = value;
            skip(at, " \t");
            if (at < said.size() && said.at(at) == ',') {
                ++at;
            }
        }
        if (scheme.toLower() != "digest") {
            continue;
        }
        Challenge made;
        made.realm = realm.value_or(QByteArray());
        made.nonce = nonce.value_or(QByteArray());
        made.opaque = opaque;
        made.algorithm = algorithm.value_or("MD5"_ba).toUpper();
        made.stale = stale.value_or(QByteArray()).toLower() == "true";
        const QByteArray hash = made.algorithm.endsWith("-SESS") ? made.algorithm.chopped(5) : made.algorithm;
        bool auth = false;
        for (const QByteArray& offered : qop.value_or(QByteArray()).split(',')) {
            auth = auth || offered.trimmed().toLower() == "auth";
        }
        if (!isHanded(made.realm) || !isHanded(made.nonce) || (made.opaque && !isHanded(*made.opaque)) ||
            (hash != "MD5" && hash != "SHA-256") || !auth) {
            // Not one this program answers: the next Digest challenge may be, and the first that is is taken (RFC 7616
            // section 3.7; the outside review of AMT steps 1 to 4, L12).
            continue;
        }
        return made;
    }
    return std::nullopt;
}

bool isAUserName(QStringView user) noexcept
{
    constexpr qsizetype longest = 64;
    return !user.isEmpty() && user.size() <= longest && std::ranges::all_of(user, [](QChar sign) {
        return sign.unicode() > u' ' && sign.unicode() <= u'~' && sign != u'"' && sign != u'\\';
    });
}

QByteArray answerTo(const Challenge& challenge, int count, QStringView user, QStringView password,
                    QByteArrayView method, QByteArrayView uri, QByteArrayView cnonce)
{
    const bool sha256 = challenge.algorithm.startsWith("SHA-256");
    const QByteArray name = user.toUtf8();
    const std::optional<SecretBytes> secret = SecretBytes::utf8Of(password);
    if (!secret) {
        return {};
    }
    const QByteArray ours =
        cnonce.isEmpty() ? QByteArray::number(QRandomGenerator::system()->generate64(), 16).rightJustified(16, '0')
                         : cnonce.toByteArray();
    const QByteArray nc = QByteArray::number(count, 16).rightJustified(8, '0');
    // H(user:realm:password), the password's part, made in one place that is written over; and of a "-sess" one,
    // H(that:nonce:cnonce), which stands for the password as long as the nonce does: written over too.
    SecretBytes said(name.size() + 1 + challenge.realm.size() + 1 + secret->size());
    if (!said.append(name) || !said.append(":") || !said.append(challenge.realm) || !said.append(":") ||
        !said.append(secret->view())) {
        return {};
    }
    QByteArray first = hexHashOf(said.view(), sha256);
    // (Each of what is made of it in one place, made at its size: one that grows leaves it behind where it stood.)
    const auto joined = [](std::initializer_list<QByteArrayView> parts) {
        qsizetype size = 0;
        for (const QByteArrayView part : parts) {
            size += part.size() + 1;
        }
        QByteArray made;
        made.reserve(size);
        for (const QByteArrayView part : parts) {
            if (!made.isEmpty()) {
                made.append(':');
            }
            made.append(part);
        }
        return made;
    };
    if (challenge.algorithm.endsWith("-SESS")) {
        QByteArray session = joined({first, challenge.nonce, ours});
        wipeInPlace(first);
        first = hexHashOf(session, sha256);
        wipeInPlace(session);
    }
    const QByteArray second = hexHashOf(joined({method, uri}), sha256);
    QByteArray whole = joined({first, challenge.nonce, nc, ours, "auth", second});
    wipeInPlace(first);
    const QByteArray response = hexHashOf(whole, sha256);
    wipeInPlace(whole);
    QByteArray header = "Digest username=\"" + name + "\", realm=\"" + challenge.realm + "\", nonce=\"" +
                        challenge.nonce + "\", uri=\"" + uri.toByteArray() + "\", response=\"" + response +
                        "\", algorithm=" + challenge.algorithm + ", qop=auth, nc=" + nc + ", cnonce=\"" + ours + "\"";
    if (challenge.opaque) {
        header += ", opaque=\"" + *challenge.opaque + "\"";
    }
    return header;
}

bool looksLikeAnEngine(QByteArrayView server, const std::optional<Challenge>& challenge)
{
    if (server.toByteArray().toLower().contains("active management technology")) {
        return true;
    }
    if (!challenge || !challenge->realm.startsWith("Digest:")) {
        return false;
    }
    const QByteArrayView digits = QByteArrayView(challenge->realm).sliced(7);
    constexpr qsizetype fewest = 8;
    constexpr qsizetype most = 64;
    return digits.size() >= fewest && digits.size() <= most &&
           std::ranges::all_of(digits, [](char sign) { return std::isxdigit(static_cast<unsigned char>(sign)) != 0; });
}

const Node* Node::child(QAnyStringView ofName, QAnyStringView inSpace) const
{
    const auto found = std::ranges::find_if(children, [&](const Node& one) {
        return QAnyStringView::equal(one.name, ofName) && QAnyStringView::equal(one.space, inSpace);
    });
    return found == children.end() ? nullptr : &*found;
}

base::Result<Soap> soapOf(int status, QByteArrayView kind, QByteArrayView data)
{
    const QByteArray type = kind.toByteArray().split(';').constFirst().trimmed().toLower();
    if (type != "application/soap+xml" && type != "application/xml" && type != "text/xml") {
        return base::Error{"bad_response",
                           u"The machine answered with %1 where SOAP was expected (HTTP %2)"_s
                               .arg(type.isEmpty() ? u"no kind of content"_s : plain(QString::fromLatin1(type), 40))
                               .arg(status)
                               .toStdString()};
    }
    if (data.size() > mostAnswerBytes) {
        return base::Error{"bad_response", "The machine's answer is longer than any SOAP answer of an engine"};
    }
    // No answer of an engine has a document type: one that brings its own is after the reader, not the wall. Looked for
    // as the bytes they are, which means the answer has to be in an encoding where they are those bytes.
    if (data.startsWith("\xFF\xFE") || data.startsWith("\xFE\xFF") ||
        data.first(std::min<qsizetype>(4, data.size())).contains('\0')) {
        return base::Error{"bad_response", "The machine's answer is not written the way SOAP is"};
    }
    if (const QByteArray encoding = declaredEncoding(data);
        !encoding.isEmpty() && encoding != "utf-8" && encoding != "utf8") {
        return base::Error{"bad_response", "The machine's answer is not written the way SOAP is"};
    }
    const QByteArray shouted = data.toByteArray().toUpper();
    if (shouted.contains("<!DOCTYPE") || shouted.contains("<!ENTITY")) {
        return base::Error{"bad_response", "The machine's answer declares a document type, which SOAP has no use for"};
    }
    // Nor a comment, a section of character data or an instruction after the declaration (one at the head whose name
    // only begins as the declaration's among them, R2): no answer of an engine holds one, and a quote in one would hide
    // the attributes after it from the count below (T8).
    const QByteArrayView afterIt = afterTheDeclaration(data);
    if (afterIt.contains("<!") || afterIt.contains("<?")) {
        return base::Error{"bad_response", "The machine's answer holds a comment or an instruction, which no answer of "
                                           "an engine has"};
    }
    if (overladen(data)) {
        return notSoap(status);
    }
    QXmlStreamReader reader(data);
    QList<Node> open;
    std::optional<Node> root;
    int elements = 0;
    QSet<QString> spaces; // each namespace an element is in, once
    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType token = reader.readNext();
        if (token == QXmlStreamReader::DTD || token == QXmlStreamReader::EntityReference) {
            return notSoap(status);
        }
        if (token == QXmlStreamReader::StartElement) {
            if (open.size() >= deepest || ++elements > mostElements || root.has_value() ||
                reader.namespaceUri().size() > longestNamespace) {
                return notSoap(status);
            }
            Node made;
            made.name = reader.name().toString();
            QSet<QString>::const_iterator space = spaces.constFind(reader.namespaceUri().toString());
            if (space == spaces.constEnd()) {
                space = spaces.insert(reader.namespaceUri().toString());
            }
            made.space = *space;
            open.append(std::move(made));
        } else if (token == QXmlStreamReader::Characters && !open.isEmpty()) {
            Node& into = open.last();
            const qsizetype room = std::max<qsizetype>(0, longestText * 2 - into.text.size());
            into.exact = into.exact && reader.text().size() <= room; // (cut short: T6)
            into.text.append(reader.text().first(std::min(reader.text().size(), room)));
        } else if (token == QXmlStreamReader::EndElement && !open.isEmpty()) {
            Node done = open.takeLast();
            const QString shown = plain(done.text, longestText);
            // (Shown as written, but for the blanks around it: else a sign was left out, blanks made one, or it was cut
            // short, and a number said in it is not that number. T6.)
            done.exact = done.exact && shown == QStringView(done.text).trimmed();
            done.text = shown;
            if (open.isEmpty()) {
                root = std::move(done);
            } else {
                open.last().children.append(std::move(done));
            }
        }
    }
    if (reader.hasError() || !root) {
        return notSoap(status);
    }
    const Node* const body = root->name == u"Envelope" && root->space == QLatin1StringView(soapNamespace)
                                 ? root->child(u"Body", QLatin1StringView(soapNamespace))
                                 : nullptr;
    if (body == nullptr) {
        return base::Error{"bad_response",
                           u"The machine's answer is not a SOAP envelope (HTTP %1)"_s.arg(status).toStdString()};
    }
    Soap made;
    made.status = status;
    made.body = *body;
    const Node* const fault = body->child(u"Fault", QLatin1StringView(soapNamespace));
    if (fault != nullptr || status != 200) {
        made.isFault = true;
        made.faultElement = fault != nullptr;
        if (fault != nullptr) {
            const QLatin1StringView soap(soapNamespace);
            const Node* const code = fault->child(u"Code", soap);
            const Node* const subcode = code != nullptr ? code->child(u"Subcode", soap) : nullptr;
            const Node* const value = subcode != nullptr ? subcode->child(u"Value", soap) : nullptr;
            if (value != nullptr) {
                const QString said = value->text.trimmed();
                made.subcode = plain(QStringView(said).sliced(said.lastIndexOf(u':') + 1), 64);
            }
            const Node* const reason = fault->child(u"Reason", soap);
            const Node* const text = reason != nullptr ? reason->child(u"Text", soap) : nullptr;
            if (text != nullptr) {
                made.reason = plain(text->text, 200);
            }
        }
    }
    return made;
}

base::Error faultSaid(const Soap& fault)
{
    const QString said = !fault.reason.isEmpty()    ? fault.reason
                         : !fault.subcode.isEmpty() ? fault.subcode
                                                    : u"HTTP %1"_s.arg(fault.status);
    // Held to its line in the bytes it is handed on in (UTF-8), not in signs: a reason of 200 signs may be 600 bytes
    // (F1). What does not fit is cut short at a whole sign, and never right after a blank.
    const QByteArray opening = "The machine answered: ";
    QByteArray words = said.toUtf8();
    const qsizetype room = longestFaultSaid - opening.size();
    if (words.size() > room) {
        qsizetype end = room;
        while (end > 0 && (static_cast<unsigned char>(words.at(end)) & 0xC0) == 0x80) {
            --end; // (the byte after the cut goes on a sign begun before it: that sign goes too)
        }
        words.truncate(end);
        while (words.endsWith(' ')) {
            words.chop(1);
        }
    }
    return {"bad_response", (opening + words).toStdString()};
}

} // namespace qkvm::core::amt
