#include <qkvm/core/kvm_adding.h>

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <utility>

#include <QHostAddress>
#include <QList>
#include <QPointer>
#include <QStringView>
#include <QTimer>

#include <qkvm/core/amt_device.h>
#include <qkvm/core/tls.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

// How many times as long as what is kept of it a text may be as it was typed: the blanks around
// it and the signs nobody sees take room in a box without counting, and not without end. The
// server's own bound. What is longer is not gone through at all.
constexpr qsizetype timesAsLongTyped = 4;

// What a KVM is called when nobody has named it: the same on every one of its make, and so no
// name to tell it by. (The server's list; nothing at all is on it too.)
constexpr std::array namesOfEveryKvm{"glkvm"_L1, "pikvm"_L1, "localhost"_L1, "localhost.localdomain"_L1};

// The user every KVM of this family comes with.
constexpr QLatin1StringView usualUser = "admin"_L1;

// A blank as the server's language has one: what it takes off the two ends of a text, and what it
// parts a text at. Written out, since Qt's own list is shorter by four (U+001C to U+001F, which
// part the records of a file): at an end of a name those are blanks to the server, and gone.
bool isBlank(QChar sign)
{
    const char16_t code = sign.unicode();
    return (code >= 0x09 && code <= 0x0D) || (code >= 0x1C && code <= 0x20) || code == 0x85 || code == 0xA0 ||
           code == 0x1680 || (code >= 0x2000 && code <= 0x200A) || code == 0x2028 || code == 0x2029 || code == 0x202F ||
           code == 0x205F || code == 0x3000;
}

// What moves the cursor and nothing else: the signs Unicode calls "control", these and no others.
bool isControl(char16_t code)
{
    return code < 0x20 || (code >= 0x7F && code <= 0x9F);
}

// What ends a line or a paragraph, and what turns round the direction of the text after it.
bool isNotOfALine(char16_t code)
{
    return code == 0x2028 || code == 0x2029 || (code >= 0x202A && code <= 0x202E) || (code >= 0x2066 && code <= 0x2069);
}

// A blank of no width.
bool hasNoWidth(char16_t code)
{
    return code == 0x200B || code == 0x2060 || code == 0xFEFF;
}

QStringView withoutBlanksAround(QStringView text)
{
    while (!text.isEmpty() && isBlank(text.front())) {
        text = text.mid(1);
    }
    while (!text.isEmpty() && isBlank(text.back())) {
        text.chop(1);
    }
    return text;
}

// The same, and every run of blanks inside it one plain blank.
QString withOneBlankEach(QStringView text)
{
    QString spaced;
    bool owed = false; // a blank, before the next sign that is none
    for (const QChar sign : text) {
        if (isBlank(sign)) {
            owed = !spaced.isEmpty();
        } else {
            if (owed) {
                spaced += u' ';
            }
            owed = false;
            spaced += sign;
        }
    }
    return spaced;
}

// A text as one line that reads as it is written; nothing where it cannot be made one. The
// server's rule for a name, sign for sign (as_a_line in ../app/qkvm/store.py).
std::optional<QString> asALine(QStringView text)
{
    QString line;
    line.reserve(text.size());
    for (qsizetype index = 0; index < text.size(); ++index) {
        const QChar sign = text.at(index);
        const char16_t code = sign.unicode();
        if (code == u'\t') {
            line += u' ';
        } else if (hasNoWidth(code)) {
            // Typed without knowing, pasted without seeing: gone without a word.
        } else if (sign.isHighSurrogate() && index + 1 < text.size() && text.at(index + 1).isLowSurrogate()) {
            // A sign from far up, which takes two places: none of those is turned away.
            line += sign;
            line += text.at(++index);
        } else if (sign.isSurrogate() || isControl(code) || isNotOfALine(code)) {
            return std::nullopt;
        } else {
            line += sign;
        }
    }
    return line;
}

// One of the lines that are typed beside an address: what the server calls it, how long it may
// be, and whether a run of blanks in it is one blank.
struct Field {
    QLatin1StringView called;
    qsizetype longest = 0;
    bool oneBlank = false;
    // Something has to be kept of it: one of which nothing is, is refused.
    bool needed = false;
};

// The server's sentence for what a field does not take, as its page shows it: the field, and the
// rule. Never what was typed: it may be a password.
base::Error notTaken(QLatin1StringView field, const QString& rule)
{
    return {"invalid", (QString(field) + u": "_s + rule).toStdString()};
}

base::Error tooLong(QLatin1StringView field, qsizetype longest)
{
    return notTaken(field, u"this may have %1 characters at the most"_s.arg(longest));
}

// What is kept of a field as it was typed (_a_line in ../app/qkvm/server.py).
base::Result<QString> lineFrom(const QString& typed, const Field& field)
{
    if (typed.size() > field.longest * timesAsLongTyped) {
        // (The server says this one in the words of the library that reads its forms. The rule
        // is the same, and here it is said as the rule.)
        return tooLong(field.called, field.longest);
    }
    const std::optional<QString> line = asALine(withoutBlanksAround(typed));
    if (!line) {
        return notTaken(field.called, u"this has to be one line: no line breaks or control characters, and nothing "
                                      "that turns the direction of the writing round"_s);
    }
    // Once more without the blanks around it: a blank of no width may have stood between them
    // and the end. And only then counted.
    QString kept = field.oneBlank ? withOneBlankEach(*line) : withoutBlanksAround(*line).toString();
    if (kept.size() > field.longest) {
        return tooLong(field.called, field.longest);
    }
    if (field.needed && kept.isEmpty()) {
        return notTaken(field.called, u"a name is needed"_s);
    }
    return kept;
}

// Where a KVM is, as the server writes it: its host, and its port where it has one of its own.
QString hostOf(const QUrl& address)
{
    return address.authority(QUrl::FullyEncoded);
}

// The server's words for these: a box shows them as they are, whoever said them.
base::Error unreachable()
{
    return {"unreachable", "Device is unreachable"};
}

base::Error onTheWall()
{
    return {"duplicate", "This device is already on the wall"};
}

// And this program's own, where the server has no words: it signs in to whatever answers, speaks
// to all three families itself, and adds as many at a time as are asked of it.
base::Error somethingElse()
{
    return {"not_a_kvm", "Something answers at this address, but it is not a KVM that this program speaks to"};
}

// What the box that asks has a plain address typed for: the adding box adds it (the web's word, in both of
// its boxes); the change box keeps the KVM over plain HTTP where it is, or moves it there so (`changing`:
// the address of the KVM that is changed).
enum class Doing { Adding, Keeping, Moving };

Doing doingOf(const QUrl& plain, const std::optional<QUrl>& changing)
{
    if (!changing) {
        return Doing::Adding;
    }
    return changing->toString(QUrl::FullyEncoded) == plain.toString(QUrl::FullyEncoded) ? Doing::Keeping
                                                                                        : Doing::Moving;
}

// The web's words where a JetKVM answers only the plain way beside an HTTPS address (detect_kind
// in ../app/qkvm/server.py): "https://" was typed; or nothing was, and something on the HTTPS port
// did not answer in time. Each says what to type to have it the plain way.
base::Error answersOnlyThePlainWay(const QUrl& plain, const std::optional<QUrl>& changing)
{
    QString toDo = u"To add it that way"_s;
    if (const Doing doing = doingOf(plain, changing); doing != Doing::Adding) {
        toDo = doing == Doing::Keeping ? u"To keep it over plain HTTP"_s : u"To move it there over plain HTTP"_s;
    }
    return {"plain_only", (u"Nothing answers over HTTPS at this address, but a JetKVM answers over plain HTTP. "_s +
                           toDo + u", type "_s + plain.toString(QUrl::FullyEncoded))
                              .toStdString()};
}

base::Error somethingElseListensOverHttps(const QUrl& plain, const QUrl& encrypted, const std::optional<QUrl>& changing)
{
    QString toDo = u"To add the JetKVM"_s;
    if (const Doing doing = doingOf(plain, changing); doing != Doing::Adding) {
        toDo = doing == Doing::Keeping ? u"To keep the JetKVM over plain HTTP"_s
                                       : u"To move the JetKVM there over plain HTTP"_s;
    }
    return {"plain_only", u"A JetKVM answers over plain HTTP at this address, and something on its HTTPS port did "
                          "not answer in time. %1, type %2. For the device on HTTPS, type %3 and try again."_s
                              .arg(toDo, plain.toString(QUrl::FullyEncoded), encrypted.toString(QUrl::FullyEncoded))
                              .toStdString()};
}

base::Error givenUp()
{
    return {"given_up", "The adding was given up. Nothing was added."};
}

// What a family this program speaks to by itself is called in a sentence: as its screens call it.
QString calledInASentence(KvmProbe::Kind kind)
{
    if (kind == KvmProbe::Kind::Redfish) {
        return u"server's management controller (BMC)"_s;
    }
    if (kind == KvmProbe::Kind::Amt) {
        return u"PC with Intel AMT"_s;
    }
    return kind == KvmProbe::Kind::JetKvm ? u"JetKVM"_s : u"GL.iNet Comet / PiKVM"_s;
}

base::Error underWay()
{
    return {"busy", "Another KVM is being added at this moment. Wait for it to finish."};
}

// Where the address typed was answered as more than one family this program speaks to (a KVM at its HTTPS or plain way
// and a PC's Intel AMT engine at its own ports of that host, or two families at its two ways), which was meant is not
// known: neither is signed in to, and nothing of the password goes (T28). Each is named with the place it answered at,
// and with what to type to add it alone: an engine's place, which has its port; another's with its port too where an
// engine answered (a port typed asks no engine), and with its way (a way typed takes what answers as a family at the
// address typed over the way beside it). What answered at the way beside the address typed, where a way of speaking
// was typed and the address typed was taken, is not counted: that was asked for that JetKVM's other way alone.
std::optional<base::Error> twoFamilies(const kvm::Ways& ways, const QList<QUrl>& enginePlaces,
                                       const QList<KvmProbe::Found>& atEngines, const kvm::Way& chosen)
{
    if (kvm::familyOf(chosen.found.kind).isEmpty()) {
        return std::nullopt;
    }
    QList<std::pair<QUrl, KvmProbe::Kind>> families{{chosen.address, chosen.found.kind}};
    const auto note = [&families](const QUrl& place, const KvmProbe::Found& found) {
        const bool known =
            std::ranges::any_of(families, [&found](const auto& one) { return one.second == found.kind; });
        if (!known && !found.refused && !kvm::familyOf(found.kind).isEmpty()) {
            families.append({place, found.kind});
        }
    };
    note(ways.address, ways.atAddress);
    if (ways.twin && !(ways.schemeTyped && chosen.address == ways.address)) {
        note(*ways.twin, ways.atTwin);
    }
    for (qsizetype at = 0; at < enginePlaces.size() && at < atEngines.size(); ++at) {
        note(enginePlaces.at(at), atEngines.at(at));
    }
    if (families.size() < 2) {
        return std::nullopt;
    }
    const bool anEngine =
        std::ranges::any_of(families, [](const auto& one) { return one.second == KvmProbe::Kind::Amt; });
    QStringList answered;
    QStringList toAdd;
    for (const auto& [place, kind] : families) {
        QUrl typed = place;
        if (anEngine && kind != KvmProbe::Kind::Amt) {
            typed.setPort(place.port(place.scheme() == "https"_L1 ? 443 : 80));
        }
        answered.append(u"a %1 at %2"_s.arg(calledInASentence(kind), place.toString(QUrl::FullyEncoded)));
        toAdd.append(u"%1 add the %2, type %3"_s.arg(toAdd.isEmpty() ? u"To"_s : u"to"_s, calledInASentence(kind),
                                                     typed.toString(QUrl::FullyEncoded)));
    }
    const QString last = answered.takeLast();
    const bool two = families.size() == 2;
    return base::Error{"two_families", u"%1 answer at this address: %2 and %3. No password went to %4. %5."_s
                                           .arg(two ? u"Two devices"_s : u"Several devices"_s, answered.join(u", "_s),
                                                last, two ? u"either"_s : u"any of them"_s, toAdd.join(u"; "_s))
                                           .toStdString()};
}

// A KVM of the settings that this version does not show, kept as it stands at the place of this one
// (LocalWall::keptAt): no other is put there, so nothing is asked there for one, and no password goes there (T33). In
// the wall's own words (LocalWall::add's, which refuses it too).
std::optional<base::Error> keptThere(const LocalWall& wall, const OwnKvm& kvm)
{
    if (!wall.keptAt(kvm)) {
        return std::nullopt;
    }
    return base::Error{"duplicate", "A KVM in the settings that this version does not show is kept at this address. "
                                    "This version puts no other there."};
}

// Which of an engine's places is its TLS port to be asked once more (P5): the one where nothing answered, nothing
// listening was said and no certificate was shown (its line was neither let in nor refused within the let-in; or it
// was, and failed its TLS handshake), beside a plain port where an engine answered. -1: none.
qsizetype tlsPortToAskAgain(const QList<QUrl>& places, const QList<KvmProbe::Found>& found)
{
    const auto placeOf = [&places](QLatin1StringView way) {
        return std::ranges::find_if(places, [way](const QUrl& one) { return one.scheme() == way; }) - places.begin();
    };
    const qsizetype secure = placeOf("https"_L1);
    const qsizetype plain = placeOf("http"_L1);
    if (secure >= places.size() || plain >= places.size() || secure >= found.size() || plain >= found.size()) {
        return -1;
    }
    const KvmProbe::Found& overTls = found.at(secure);
    const bool notHeard = overTls.kind == KvmProbe::Kind::Nothing && !overTls.nothingListens && overTls.shown.isEmpty();
    return notHeard && found.at(plain).kind == KvmProbe::Kind::Amt ? secure : -1;
}

// A PC's engine the plain way, at a host whose PC is on the wall over TLS (T27). (Its password itself would not go,
// its engine signing in by Digest: what would is what its account may do there, and a weak one worked out, 3-C1.)
base::Error plainBesideTls()
{
    return {"not_in_the_clear",
            "A PC at this address is on the wall over TLS. It is not signed in to over plain HTTP at the same "
            "address, where anything on the way could make its engine do whatever its account may and work out a "
            "weak password from what it sees. To use it that way, remove it from the wall and add it again."};
}

// A PC with Intel AMT's card over TLS that knows no number of its PC: held to its engine's certificate, and told from
// another card by that alone.
bool knownByItsEnginesCertificateAlone(const OwnKvm& kvm)
{
    return kvm.kind == "amt"_L1 && kvm.number.isEmpty() && kvm.knownByCertificate && !kvm.certificate.isEmpty() &&
           QUrl(kvm.address).scheme() == "https"_L1;
}

} // namespace

namespace kvm {

std::optional<base::Error> inTheWay(const QList<OwnKvm>& there, const OwnKvm& kvm, const QByteArray& shown)
{
    // At its place: one address is written one way (kvm::addressFrom), and a KVM that is there
    // over HTTPS is not put there again in the clear, or the other way round.
    if (std::ranges::any_of(there, [&kvm](const OwnKvm& known) { return LocalWall::atOnePlace(known, kvm); })) {
        return onTheWall();
    }
    // What the line showed is the certificate one of them is known by: that one, whoever vouches for that
    // certificate here (it has the key to it). Proven, and before any number that is said. (By the wall's one rule
    // for that, LocalWall::sameCertificate: never of a server's controller, whichever of the two.)
    if (!shown.isEmpty()) {
        OwnKvm showing = kvm;
        showing.knownByCertificate = true;
        showing.certificate = shown;
        const auto twin = std::ranges::find_if(
            there, [&showing](const OwnKvm& known) { return LocalWall::sameCertificate(known, showing); });
        if (twin != there.end()) {
            return LocalWall::sameDevice(*twin);
        }
    }
    // A PC with Intel AMT whose card of the other way is on the wall, over TLS beside over plain HTTP: whatever
    // either was kept beside, and Keep both is not offered for it (the second security review of 0.3.0, 3-V1).
    if (const std::optional<OwnKvm> twin = LocalWall::otherWayOfTheSamePc(there, kvm)) {
        return LocalWall::notBothWays(*twin);
    }
    // Under another address: a KVM makes its certificate itself, so the one it is known by is its
    // own, by whichever address it is reached. (The wall's own rule and sentence, which it keeps
    // by itself where it is told to know a KVM by a certificate; and a VNC server's twin kept beside another is still
    // the twin of one that comes: review cx6-2, L1.)
    if (const std::optional<OwnKvm> twin = LocalWall::twinOfOneComing(there, kvm)) {
        return LocalWall::sameDevice(*twin, !LocalWall::sameCertificate(*twin, kvm));
    }
    return std::nullopt;
}

std::optional<QUrl> tlsToLookAtBeside(const QUrl& plain, const QList<OwnKvm>& there, const EnginePorts& ports)
{
    if (plain.scheme() != "http"_L1 || plain.port(80) != ports.plain ||
        std::ranges::none_of(there, knownByItsEnginesCertificateAlone)) {
        return std::nullopt;
    }
    QUrl overTls = plain;
    overTls.setScheme(u"https"_s);
    overTls.setPort(ports.tls);
    return overTls;
}

std::optional<base::Error> mayBeOverTlsAlready(const QList<OwnKvm>& there, const QByteArray& shown)
{
    const auto twin = std::ranges::find_if(there, [&shown](const OwnKvm& known) {
        return knownByItsEnginesCertificateAlone(known) && known.certificate == shown;
    });
    if (twin == there.end()) {
        return std::nullopt;
    }
    const QString called = LocalWall::calledInASentence(*twin);
    const QString host = LocalWall::hostOf(*twin);
    return base::Error{
        "same_device",
        u"This may be the same PC as %1, which is on the wall over TLS%2: its TLS port shows the "
        "certificate that card is known by, and that card knows no number of its PC that would tell. A "
        "PC with Intel AMT has no card over plain HTTP beside one over TLS. Use that card, or remove "
        "it first to use this PC over plain HTTP."_s.arg(called, called == host ? QString() : u" ("_s + host + u')')
            .toStdString()};
}

base::Result<QString> nameFrom(const QString& typed)
{
    return lineFrom(typed, Field{"name"_L1, longestName});
}

base::Result<QString> groupFrom(const QString& typed)
{
    return lineFrom(typed, Field{"group"_L1, longestGroup, true});
}

base::Result<QString> userFrom(const QString& typed)
{
    base::Result<QString> user = lineFrom(typed, Field{"username"_L1, longestUser});
    if (user && user.value().isEmpty()) {
        // (Otherwise than the server, which takes blanks for "admin" and refuses nothing at all:
        // its own page does not send a box that is empty.)
        return QString(usualUser);
    }
    return user;
}

base::Result<QString> neededLineFrom(const QString& typed, QLatin1StringView called, qsizetype longest)
{
    return lineFrom(typed, Field{called, longest, false, true});
}

QString nameWhereNoneWasTyped(const QString& hostname, const QUrl& address)
{
    // Compared as the server compares them: in the small letters its language makes of a text,
    // which knows a letter of another alphabet that becomes one of these (the sign for Kelvin
    // is a "k").
    const QString small = hostname.toLower();
    const bool saysNothing = small.isEmpty() || std::ranges::any_of(namesOfEveryKvm, [&small](QLatin1StringView one) {
                                 return small == one;
                             });
    QString name = saysNothing ? hostOf(address) : hostname;
    if (name.size() > longestName) {
        // (No longer than a name may be: a KVM named by an address of ninety letters could not be
        // read back from the settings. And not cut through the middle of a sign that takes two
        // places.)
        name.truncate(name.at(longestName - 1).isHighSurrogate() ? longestName - 1 : longestName);
    }
    return name;
}

base::Result<void> passwordFrom(const QString& typed)
{
    if (typed.size() > longestPassword) {
        return tooLong("password"_L1, longestPassword);
    }
    return {};
}

std::optional<KvmProbe::Kind> foundAs(const QString& family)
{
    if (family == "kvmd"_L1) {
        return KvmProbe::Kind::Kvmd;
    }
    if (family == "jetkvm"_L1) {
        return KvmProbe::Kind::JetKvm;
    }
    if (family == "redfish"_L1) {
        return KvmProbe::Kind::Redfish;
    }
    if (family == "amt"_L1) {
        return KvmProbe::Kind::Amt;
    }
    return std::nullopt;
}

QString familyOf(KvmProbe::Kind kind)
{
    switch (kind) {
    case KvmProbe::Kind::Kvmd:
        return u"kvmd"_s;
    case KvmProbe::Kind::JetKvm:
        return u"jetkvm"_s;
    case KvmProbe::Kind::Redfish:
        return u"redfish"_s;
    case KvmProbe::Kind::Amt:
        return u"amt"_s;
    case KvmProbe::Kind::SomethingElse:
    case KvmProbe::Kind::Nothing:
    case KvmProbe::Kind::NotAsked:
        break;
    }
    return {};
}

base::Error whyNotSignedInTo(KvmProbe::Kind kind)
{
    switch (kind) {
    case KvmProbe::Kind::SomethingElse:
        return somethingElse();
    case KvmProbe::Kind::NotAsked:
        // (Nothing was asked of it, and nothing is: this copy of the program speaks to nothing
        // over HTTPS.)
        return damagedTls();
    case KvmProbe::Kind::Kvmd:
    case KvmProbe::Kind::JetKvm:
    case KvmProbe::Kind::Redfish:
    case KvmProbe::Kind::Amt:
    case KvmProbe::Kind::Nothing:
        break;
    }
    return unreachable();
}

base::Error whyNotSignedInTo(const KvmProbe::Found& found)
{
    if (found.kind == KvmProbe::Kind::SomethingElse && found.sentOnTo) {
        return httpsOnly(*found.sentOnTo);
    }
    return whyNotSignedInTo(found.kind);
}

base::Error ofAnotherFamily(KvmProbe::Kind found, const QString& family, AskedAt at)
{
    // (Both by what the screens call them: the one that answers, and the one the KVM is kept as.)
    const std::optional<KvmProbe::Kind> kept = foundAs(family);
    const QString there = calledInASentence(found);
    const QString keptAs = kept ? calledInASentence(*kept) : family;
    // Where this KVM stands, the other is not added while it does ("duplicate"): this one goes first.
    const QString todo =
        at == AskedAt::ItsAddress
            ? u"To have the %1 here, remove this KVM from the wall and add the %1 as a KVM of its own."_s
            : u"To have the %1 here, add it as a KVM of its own."_s;
    return {"other_family", (u"A %1 answers at this address, and this KVM is on the wall as a %2. "_s + todo)
                                .arg(there, keptAs)
                                .toStdString()};
}

Ways waysFor(const QString& typed, const QUrl& address, const std::function<std::optional<QUrl>(const QUrl&)>& otherWay)
{
    Ways ways;
    ways.address = address;
    ways.schemeTyped = schemeWasTyped(typed);
    if (ways.schemeTyped) {
        ways.twin = otherWay ? otherWay(address) : std::nullopt;
    } else {
        ways.twin = bothWaysOf(typed, address);
    }
    if (ways.twin && *ways.twin == address) {
        ways.twin.reset();
    }
    // A port, where nothing was typed before the address: written in the address itself, or in the plain
    // way beside it (443, which the HTTPS address does not write).
    ways.portTyped = !ways.schemeTyped && (address.port() >= 0 || (ways.twin && ways.twin->port() >= 0));
    return ways;
}

base::Result<Way> wayOf(const Ways& ways, const std::optional<QUrl>& changing)
{
    using Kind = KvmProbe::Kind;
    const QUrl& address = ways.address;
    const KvmProbe::Found& there = ways.atAddress;
    const bool encrypted = address.scheme() == "https"_L1;
    // (An HTTPS address that was not asked, TLS not being Windows' own, is said as that, whatever
    // answered beside it: nothing of this copy of the program goes out over HTTPS.)
    if (encrypted && there.kind == Kind::NotAsked) {
        return Way{address, there};
    }
    const auto isAJetKvm = [](const KvmProbe::Found& found) { return found.kind == Kind::JetKvm && !found.refused; };
    const bool beside = ways.twin.has_value() && *ways.twin != address;
    const bool besideEncrypted = beside && ways.twin->scheme() == "https"_L1;
    // 1. A JetKVM over HTTPS, at the address or beside it: there, known by what was shown on that line. (Beside it, not
    // where the address typed answered as another family: what answers as a family at the address typed is what was
    // meant, and the JetKVM beside it is no other way of it. T28.)
    if (encrypted && isAJetKvm(there)) {
        return Way{address, there};
    }
    const bool anotherFamilyThere = there.kind != Kind::JetKvm && !there.refused && !familyOf(there.kind).isEmpty();
    if (besideEncrypted && isAJetKvm(ways.atTwin) && !anotherFamilyThere) {
        return Way{*ways.twin, ways.atTwin};
    }
    // 2. A JetKVM the plain way: where the plain way was typed, there.
    if (!encrypted && isAJetKvm(there)) {
        return Way{address, there};
    }
    // Beside an HTTPS address, only where nothing at all answered there, and that HTTPS was not
    // what was asked for in so many words: what answers there is what was meant, and what says
    // "JetKVM" beside it the plain way may be somebody else (the other port of a gateway, anybody
    // on the way), and is sent no password.
    if (encrypted && beside && !besideEncrypted && isAJetKvm(ways.atTwin)) {
        if (there.kind != Kind::Nothing) {
            return Way{address, there};
        }
        if (ways.schemeTyped) {
            return answersOnlyThePlainWay(*ways.twin, changing);
        }
        // Nothing answered over HTTPS in the time given, and yet something may be there: a device that
        // is only slow is no "nothing", and the password typed for it does not go the plain way beside
        // it unless somebody types that. (Where a port was typed, the two ways are one port, and what
        // answers the plain way there is all that listens on it.)
        if (!ways.portTyped && !there.nothingListens) {
            return somethingElseListensOverHttps(*ways.twin, address, changing);
        }
        return Way{*ways.twin, ways.atTwin};
    }
    // 3. What answers at the address, as it was typed.
    return Way{address, there};
}

base::Result<std::optional<Way>> engineWayOf(const QList<QUrl>& places, const QList<KvmProbe::Found>& found,
                                             SchemeTyped typed)
{
    const auto engine = std::ranges::find_if(
        found, [](const KvmProbe::Found& one) { return one.kind == KvmProbe::Kind::Amt && !one.refused; });
    const qsizetype at = engine - found.begin();
    if (engine == found.end() || at >= places.size()) {
        return std::optional<Way>();
    }
    const QUrl& chosen = places.at(at);
    // Over TLS: there. The plain way beside the TLS port: only where "http://" was typed and nothing listens on the TLS
    // port (the web's two sentences, and P1's own, which say what to type).
    const qsizetype secure =
        std::ranges::find_if(places, [](const QUrl& one) { return one.scheme() == "https"_L1; }) - places.begin();
    if (chosen.scheme() == "http"_L1 && secure < places.size() && secure < found.size()) {
        const KvmProbe::Found& overTls = found.at(secure);
        // (Not asked there, TLS not being Windows' own: said as that, as of every HTTPS address.)
        if (overTls.kind == KvmProbe::Kind::NotAsked) {
            return std::optional<Way>(Way{places.at(secure), overTls});
        }
        const QString plain = chosen.toString(QUrl::FullyEncoded);
        // (What answers over TLS there and is no engine, a gateway's page say, is said as that: neither nothing, nor
        // late or a failed handshake, 030c-3-F5. Each of these says what the plain way gives away, as P1's own words
        // do: 2-N5; in the words of the second security review of 0.3.0, 3-C1: not its screen and keys alone, but
        // whatever its account may do there, and a weak password worked out from what it sees.)
        const QString givenAway = u' ' + AmtDevice::givenAwayOverPlainHttp() + u' ';
        const bool noEngine = overTls.kind == KvmProbe::Kind::SomethingElse;
        if (typed == SchemeTyped::Https) {
            return base::Error{"plain_only", ((noEngine ? u"What answers over TLS at this address is not an Intel AMT "
                                                          "engine"_s
                                                        : u"Nothing answers over TLS at this address"_s) +
                                              u", but an Intel AMT machine answers over plain HTTP."_s + givenAway +
                                              u"To add it that way, type "_s + plain)
                                                 .toStdString()};
        }
        if (noEngine) {
            return base::Error{"plain_only", (u"An Intel AMT machine answers over plain HTTP at this address, and what "
                                              "answers on its TLS port is not an Intel AMT engine."_s +
                                              givenAway + u"To add it the plain way, type "_s + plain)
                                                 .toStdString()};
        }
        if (!overTls.nothingListens) {
            return base::Error{"plain_only", (u"An Intel AMT machine answers over plain HTTP at this address, and "
                                              "something on its TLS port did not answer in time or did not finish a "
                                              "TLS handshake."_s +
                                              givenAway + u"To add it the plain way, type %1; for TLS, try again."_s)
                                                 .arg(plain)
                                                 .toStdString()};
        }
        // Nothing listens on its TLS port, and "http://" was not typed: the plain way is the person's to type, never
        // the program's to choose (P1, the owner's decision of 2026-12-11; the web takes it here). Its card would say
        // so, but what the plain way gives away would go all the same.
        if (typed != SchemeTyped::Http) {
            return base::Error{"plain_only", (u"Nothing answers over TLS at this address, but an Intel AMT machine "
                                              "answers over plain HTTP."_s +
                                              givenAway + u"To add it that way, type "_s + plain)
                                                 .toStdString()};
        }
    }
    return std::optional<Way>(Way{chosen, *engine});
}

void knowByWhatItShowed(OwnKvm& kvm, const QUrl& address, const KvmProbe::Found& found)
{
    // Over plain HTTP there is nothing to know it by. Over HTTPS it is the certificate it has just
    // shown; unless Windows trusts that one for the address as it is, which is somebody's front
    // door, whose certificate changes every few weeks: not one to remember. (A line that showed
    // no certificate is none that Qt makes. Were there one, the KVM would be known by none
    // either, and so not let in unless Windows trusts it.)
    const bool encrypted = address.scheme() == "https"_L1;
    kvm.knownByCertificate = encrypted && !found.trustedByWindows && !found.shown.isEmpty();
    kvm.certificate = kvm.knownByCertificate ? found.shown : QByteArray();
}

} // namespace kvm

DriverPaces KvmAdding::Pace::drivers() const
{
    DriverPaces paces = DriverPaces::alike(driver);
    if (jetkvm) {
        paces.jetkvm = *jetkvm;
    }
    if (redfish) {
        paces.redfish = *redfish;
    }
    if (vnc) {
        paces.vnc = *vnc;
        if (!paces.vnc.pacing) {
            paces.vnc.pacing = driver.pacing;
        }
    }
    // (Where a JetKVM's other way is, the wall has as the boxes have it.)
    paces.jetkvm.otherWay = otherWay;
    return paces;
}

KvmAdding::KvmAdding(LocalWall& wall, QObject* parent) : KvmAdding(wall, Pace{}, parent) {}

KvmAdding::KvmAdding(LocalWall& wall, Pace pace, QObject* parent)
    : QObject(parent), m_wall(wall), m_pace(std::move(pace)), m_probe(m_pace.probe), m_tlsAgain([this] {
          KvmProbe::Pace withRoom = m_pace.probe;
          withRoom.connectWithinMs = m_pace.tlsRefusedWithinMs;
          // (Qt's quiet for a question, which a probe sets to its quietMs, runs from the call too: as long as the
          // let-in, or it ends the line at the probe's quiet first, 8 s against 9 s, and a refusal in between is a port
          // that did not answer in time; 030e, P5's let-in. The whole asking still has its quiet after the let-in, as a
          // search's has: Discovery::tlsAgainPace.)
          withRoom.withinMs = std::max(withRoom.withinMs, withRoom.connectWithinMs + withRoom.quietMs);
          withRoom.quietMs = std::max(withRoom.quietMs, withRoom.connectWithinMs);
          return withRoom;
      }())
{
    // At a name, each of its addresses asked, and the one where something answered told: the sign-in goes there
    // alone (T30).
    m_probe.askAtEachAddress();
}

KvmAdding::~KvmAdding()
{
    letTheDriverGo();
}

void KvmAdding::later(std::function<void()> what)
{
    QTimer::singleShot(0, this, std::move(what));
}

void KvmAdding::add(Typed typed, std::function<void(base::Result<Added>)> done)
{
    if (m_underWay) {
        later([done = std::move(done)] { done(underWay()); });
        return;
    }
    m_underWay = true;
    m_over = false;
    m_done = std::move(done);

    // What was typed beside the address, in the order the server looks at it.
    const base::Result<QString> name = kvm::nameFrom(typed.name);
    if (!name) {
        finish(name.error());
        return;
    }
    const base::Result<QString> user = kvm::userFrom(typed.user);
    if (!user) {
        finish(user.error());
        return;
    }
    if (const base::Result<void> password = kvm::passwordFrom(typed.password); !password) {
        finish(password.error());
        return;
    }
    const base::Result<QString> group = kvm::groupFrom(typed.group);
    if (!group) {
        finish(group.error());
        return;
    }
    // A VNC server, named so by its address's scheme (the web's is_vnc): asked nothing a KVM is asked (the web asks a
    // VNC server nothing else); a vncs:// one's certificate read first with nothing sent, then one sign-in by its own
    // driver.
    if (vnc::namesOne(typed.address)) {
        const base::Result<QString> at = vnc::addressFrom(typed.address);
        if (!at) {
            finish(at.error());
            return;
        }
        m_kvm = OwnKvm{};
        m_kvm.kind = u"vnc"_s;
        m_kvm.name = name.value();
        m_kvm.address = at.value();
        m_kvm.user = user.value();
        m_kvm.group = group.value();
        m_address = QUrl(at.value());
        m_password = SecretText::takenFrom(typed.password);
        // (Whether to keep it beside a display behind the same certificate: certificateShown, 6.5.)
        m_keepBoth = typed.keepBoth;
        if (const std::optional<base::Error> refusal = kvm::inTheWay(m_wall.kvms(), m_kvm)) {
            finish(*refusal);
            return;
        }
        // (Nor where the settings keep a KVM this version does not show: T33.)
        if (const std::optional<base::Error> refusal = keptThere(m_wall, m_kvm)) {
            finish(*refusal);
            return;
        }
        if (!vnc::placeOf(m_kvm.address).tls) {
            signIn();
            return;
        }
        vnc::askCertificate(m_kvm.address, m_pace.drivers().vnc.screen.openingMs, this,
                            [this, turn = m_turn](const base::Result<vnc::Certificate>& shown) {
                                if (turn == m_turn) {
                                    certificateShown(shown);
                                }
                            });
        return;
    }
    const base::Result<QUrl> address = kvm::addressFrom(typed.address);
    if (!address) {
        finish(address.error());
        return;
    }
    m_address = address.value();
    m_kvm = OwnKvm{};
    m_kvm.name = name.value();
    m_kvm.address = m_address.toString(QUrl::FullyEncoded);
    m_kvm.user = user.value();
    m_kvm.group = group.value();
    m_password = SecretText::takenFrom(typed.password);
    m_twoFactor = typed.twoFactor;
    m_code = SecretText::takenFrom(typed.code);
    m_keepBoth = typed.keepBoth;
    // One that is on the wall is not asked what it is: that is known. Nor is what stands where the settings keep a KVM
    // this version does not show: none is put there (T33).
    if (const std::optional<base::Error> refusal = kvm::inTheWay(m_wall.kvms(), m_kvm)) {
        finish(*refusal);
        return;
    }
    if (const std::optional<base::Error> refusal = keptThere(m_wall, m_kvm)) {
        finish(*refusal);
        return;
    }
    // Asked both ways at once (an address where nothing answers costs one wait, and not two): the
    // three questions at the address, and the JetKVM's alone beside it, where there is a way beside it.
    // And where no port was typed, a PC's Intel AMT engine's question alone at its own two ports of that host (the
    // web's amt.detect): an engine answers there, and at no port a KVM is asked at.
    m_ways = kvm::waysFor(typed.address, m_address, m_pace.otherWay);
    m_portTyped = kvm::portWasTyped(typed.address);
    m_schemeTyped = !m_ways.schemeTyped                ? kvm::SchemeTyped::Neither
                    : m_address.scheme() == "https"_L1 ? kvm::SchemeTyped::Https
                                                       : kvm::SchemeTyped::Http;
    m_enginePlaces = m_portTyped ? QList<QUrl>() : kvm::enginePlacesOf(m_address, false, m_pace.enginePorts);
    m_atEngines = QList<KvmProbe::Found>(m_enginePlaces.size());
    m_tlsAskedAgain = false;
    m_waysOut = (m_ways.twin ? 2 : 1) + static_cast<int>(m_enginePlaces.size());
    m_probe.ask(m_address, [this, turn = m_turn](const KvmProbe::Found& found) {
        if (turn == m_turn) {
            m_ways.atAddress = found;
            askedOneWay();
        }
    });
    if (m_ways.twin) {
        m_probe.askForAJetKvm(*m_ways.twin, [this, turn = m_turn](const KvmProbe::Found& found) {
            if (turn == m_turn) {
                m_ways.atTwin = found;
                askedOneWay();
            }
        });
    }
    askTheEngines();
}

void KvmAdding::askTheEngines()
{
    for (qsizetype at = 0; at < m_enginePlaces.size(); ++at) {
        m_probe.askForAnEngine(m_enginePlaces.at(at), [this, turn = m_turn, at](const KvmProbe::Found& found) {
            if (turn == m_turn) {
                m_atEngines[at] = found;
                askedOneWay();
            }
        });
    }
}

void KvmAdding::askedOneWay()
{
    if (--m_waysOut > 0) {
        return;
    }
    // What each HTTPS that was asked showed is judged first, whatever it answered and as whatever family, before a way
    // is chosen (the wall's one judgement, LocalWall::judgeItsHttps; from the outside review, F1): what shows the
    // certificate a KVM of the wall is known by is that one, and nothing goes, whatever a later look does not see. (An
    // engine's TLS port too.)
    QList<std::pair<QUrl, KvmProbe::Found>> asked{{m_ways.address, m_ways.atAddress},
                                                  {m_ways.twin.value_or(QUrl()), m_ways.atTwin}};
    for (qsizetype at = 0; at < m_enginePlaces.size() && at < m_atEngines.size(); ++at) {
        asked.append({m_enginePlaces.at(at), m_atEngines.at(at)});
    }
    for (const auto& [at, found] : asked) {
        if (at.scheme() != "https"_L1) {
            continue;
        }
        if (const std::optional<base::Error> refusal = m_wall.judgeItsHttps(QString(), QUrl(), found)) {
            finish(*refusal);
            return;
        }
    }
    const base::Result<kvm::Way> way = kvm::wayOf(m_ways);
    if (!way) {
        finish(way.error());
        return;
    }
    kvm::Way chosen = way.value();
    // What answers as a KVM of a family this program speaks to, at an address typed for it, is what was meant. Where
    // nothing there did: a PC's Intel AMT engine, where one answered. (A port typed: asked at the way chosen alone,
    // once no KVM answered there; the web asks an engine at that port and nowhere else.)
    if (kvm::familyOf(chosen.found.kind).isEmpty()) {
        // (Whatever answered the families' questions there, as a search asks it: a gateway's word alone, a line that
        // closed, a question sent on, T37. Not where nothing listens there at all, nor where nothing goes over HTTPS.)
        const KvmProbe::Found& there = chosen.found;
        if (m_portTyped && m_enginePlaces.isEmpty() && !there.nothingListens &&
            there.kind != KvmProbe::Kind::NotAsked) {
            m_enginePlaces = {chosen.address};
            m_atEngines = QList<KvmProbe::Found>(1);
            // (And its TLS port beside it, where only what that shows could tell that this PC is on the wall: one wait
            // for both. 3-C2.)
            const std::optional<QUrl> overTls =
                kvm::tlsToLookAtBeside(chosen.address, m_wall.kvms(), m_pace.enginePorts);
            m_waysOut = overTls ? 2 : 1;
            askTheEngines();
            if (overTls) {
                m_probe.askForAnEngine(*overTls, [this, turn = m_turn](const KvmProbe::Found& found) {
                    if (turn == m_turn) {
                        m_shownOverTls = found.shown;
                        askedOneWay();
                    }
                });
            }
            return;
        }
        // An engine that answers the plain way, beside a TLS port that was not heard within the let-in: that port is
        // asked once more, given longer to be let in, so that a refusal Windows says late is "nothing listens" there
        // (P1's words, and http:// typed taken), and not "try again" (P5).
        if (const qsizetype again = tlsPortToAskAgain(m_enginePlaces, m_atEngines); again >= 0 && !m_tlsAskedAgain) {
            m_tlsAskedAgain = true;
            m_waysOut = 1;
            if (m_pace.askingAgain) {
                m_pace.askingAgain();
            }
            m_tlsAgain.askForAnEngine(m_enginePlaces.at(again),
                                      [this, turn = m_turn, again](const KvmProbe::Found& found) {
                                          if (turn == m_turn) {
                                              m_atEngines[again] = found;
                                              askedOneWay();
                                          }
                                      });
            return;
        }
        const base::Result<std::optional<kvm::Way>> engine =
            kvm::engineWayOf(m_enginePlaces, m_atEngines, m_schemeTyped);
        if (!engine) {
            finish(engine.error());
            return;
        }
        if (engine.value()) {
            chosen = *engine.value();
        }
    }
    // Where two families answered at the address typed, neither is signed in to (T28).
    if (const std::optional<base::Error> refusal = twoFamilies(m_ways, m_enginePlaces, m_atEngines, chosen)) {
        finish(*refusal);
        return;
    }
    // A PC's engine the plain way at a host where a card of the wall is over TLS at the engine's TLS port: that PC is
    // on the wall over TLS, and its password does not go in the clear to the plain port beside it (T27; an edit that
    // moves a card there refuses it alike, KvmEditing::goOn, A1).
    if (chosen.found.kind == KvmProbe::Kind::Amt && chosen.address.scheme() == "http"_L1 &&
        std::ranges::any_of(m_wall.kvms(), [this, &chosen](const OwnKvm& known) {
            const QUrl at(known.address);
            return at.scheme() == "https"_L1 && at.host() == chosen.address.host() &&
                   at.port() == m_pace.enginePorts.tls;
        })) {
        finish(plainBesideTls());
        return;
    }
    // ...nor where the engine's TLS port, looked at beside the plain one typed, showed the certificate that a card of
    // the wall is known by that knows no number of its PC: before anything is signed there (3-C2, 3-V1).
    if (chosen.found.kind == KvmProbe::Kind::Amt) {
        if (const std::optional<base::Error> refusal = kvm::mayBeOverTlsAlready(m_wall.kvms(), m_shownOverTls)) {
            finish(*refusal);
            return;
        }
    }
    // The way chosen is where it is added, and where it is held to every rule from here on.
    m_address = chosen.address;
    m_kvm.address = m_address.toString(QUrl::FullyEncoded);
    probed(chosen.found);
}

void KvmAdding::probed(const KvmProbe::Found& found)
{
    // Before any password goes anywhere: only what answered as a family this program speaks to by
    // itself is signed in to (a kvmd in its own shape, a JetKVM in its).
    const QString family = kvm::familyOf(found.kind);
    if (family.isEmpty()) {
        finish(kvm::whyNotSignedInTo(found));
        return;
    }
    // Nor at the way chosen, where that is not the address typed, where the settings keep a KVM this version does not
    // show (T33).
    if (const std::optional<base::Error> refusal = keptThere(m_wall, m_kvm)) {
        finish(*refusal);
        return;
    }
    // (Of the family it said it is of: the one it is kept as, and signed in to as.)
    m_kvm.kind = family;
    m_kvm.twoFactor = m_twoFactor && family == "kvmd"_L1;
    // (And at the address of its name where it said so: KvmProbe::Found::at, null at an address typed as a number.)
    m_answeredAt = found.at;
    // What it is known by from now on: the certificate it has just shown, or Windows' word.
    kvm::knowByWhatItShowed(m_kvm, m_address, found);
    // The same KVM under another address is said before its password goes out a second way: by what it showed,
    // whoever vouches for that (from the third reading of the twins).
    m_shown = found.shown;
    if (const std::optional<base::Error> refusal = kvm::inTheWay(m_wall.kvms(), m_kvm, m_shown)) {
        finish(*refusal);
        return;
    }
    signIn();
}

void KvmAdding::certificateShown(const base::Result<vnc::Certificate>& shown)
{
    if (!shown) {
        finish(shown.error());
        return;
    }
    // What a vncs:// server is known by from now on, as a KVM over HTTPS: the certificate it has just shown, unless
    // Windows trusts that one for its name as it is (and then by Windows' word each time).
    m_kvm.knownByCertificate = !shown.value().trustedByWindows;
    m_kvm.certificate = m_kvm.knownByCertificate ? shown.value().sha256 : QByteArray();
    m_shown = shown.value().sha256;
    // Where it says by that certificate that it is a KVM of the wall (another display behind one TLS proxy), and the
    // person said to keep both: kept beside it, as a twin by its number is (the web's keep_both; 6.5).
    if (m_keepBoth) {
        if (const std::optional<OwnKvm> twin = LocalWall::twinOfOneComing(m_wall.kvms(), m_kvm);
            twin && !LocalWall::sameCertificate(*twin, m_kvm)) {
            m_kvm.keptBesideItsTwin = true;
        }
    }
    if (const std::optional<base::Error> refusal = kvm::inTheWay(m_wall.kvms(), m_kvm, m_shown)) {
        finish(*refusal);
        return;
    }
    signIn();
}

void KvmAdding::signIn()
{
    // One sign-in, by a driver of its family of its own: on lines of its own, none of them the
    // probe's, and each looked at for the certificate before a byte goes out on it. A JetKVM over plain HTTP has its
    // HTTPS looked at on that sign-in, as the wall's own driver has: where that shows the certificate a KVM of the wall
    // is known by, whatever it answers, that one may be what answers the plain way too, and nothing goes to it (from
    // the third reading of the twins, L4).
    // (Nothing is known of which JetKVM it is, nor of which server a controller serves: what answers is taken, J5.)
    const OneSignIn::Where where{m_address, m_kvm.user,    m_kvm.knownByCertificate, m_kvm.certificate, QString(), {},
                                 0,         ServerPlace{}, m_kvm.twoFactor};
    // What is added at a name is signed in to at the address of that name where it answered the probe, and at no other
    // that the name may be found at by then (T30): a kvmd, a JetKVM, a server's controller, a PC's engine. (A VNC
    // server is asked nothing first, and has none.)
    const DriverPaces paces = m_pace.drivers();
    // (A text of it for the driver's making, which takes a copy of its own: written over here once it has.)
    QString typed = m_password.view().toString();
    const WipedOnLeaving overTyped(typed);
    // (Typed just now: tried as for the first time, whatever was refused before.)
    OneSignIn::tryAfresh(m_kvm.kind, where, typed, paces);
    base::Result<std::unique_ptr<OneSignIn>> made =
        OneSignIn::of(m_kvm.kind, where, typed, paces, m_wall.twinCheckFor(QString()), m_answeredAt);
    if (!made) {
        finish(made.error());
        return;
    }
    m_device = std::move(made).value();
    m_device->withCode(std::exchange(m_code, SecretText()));
    // (Whether this is there first, and then whose answer it is, as KvmEditing::askWhoItIs asks it: a driver that was
    // let go of in the middle of its work ends that first.)
    m_device->identify([here = QPointer<KvmAdding>(this), turn = m_turn](const base::Result<OneSignIn::Said>& who) {
        if (here != nullptr && turn == here->m_turn) {
            here->identified(who);
        }
    });
}

void KvmAdding::identified(const base::Result<OneSignIn::Said>& who)
{
    if (!who) {
        finish(who.error());
        return;
    }
    if (m_kvm.name.isEmpty()) {
        // (A JetKVM calls itself nothing: it is named by where it is.)
        m_kvm.name = kvm::nameWhereNoneWasTyped(who.value().hostname, m_address);
    }
    // The number it gives for itself (a JetKVM's, a server's computer's), which tells it from another whatever its
    // address: a second card of a KVM that is on the wall is refused below (inTheWay, the web's same_device).
    m_kvm.number = who.value().number.value_or(QString());
    // A server's: the mark it is known by from now on, as its driver asked it (the server that answered, taken).
    m_kvm.machine = who.value().machine;
    // A PC with Intel AMT whose engine gives this account no number for it, where its card would not be held to the
    // engine's own certificate: nothing would tell its PC from another that answers there later, and its driver would
    // send it nothing (AmtDevice::judge). Not added, and nothing of it kept (T24).
    if (m_kvm.kind == "amt"_L1 && m_kvm.machine.isEmpty() &&
        !AmtDevice::heldToItsOwnCertificate(m_address, m_kvm.knownByCertificate, m_kvm.certificate)) {
        finish(base::Error{"invalid", AmtDevice::notAddedUnheld().toStdString()});
        return;
    }
    // ...and where its controller keeps that server's computer, as its driver found it (outside review of 0.2.0's
    // Redfish fixes, M1).
    m_kvm.serverPlace = who.value().serverPlace;
    // Where it says by its number that it is a KVM of the wall, and the person said to keep both: kept beside it (the
    // web's keep_both). A certificate's twin is not answered so (inTheWay goes by that first, whatever is kept); nor
    // is a server's (a server has one card on this PC's wall: the owner's word, M7 Q2); nor a PC's with Intel AMT the
    // other way, over plain HTTP beside over TLS (inTheWay refuses it whatever is kept: 3-V1).
    if (m_keepBoth && m_kvm.kind != "redfish"_L1) {
        if (const std::optional<OwnKvm> twin = LocalWall::twinOfOneComing(m_wall.kvms(), m_kvm);
            twin && !LocalWall::sameCertificate(*twin, m_kvm)) {
            m_kvm.keptBesideItsTwin = true;
        }
    }
    // The KVM was spoken to for a while, and the wall may have changed meanwhile: what was looked
    // at before that is looked at again.
    if (const std::optional<base::Error> refusal = kvm::inTheWay(m_wall.kvms(), m_kvm, m_shown)) {
        finish(*refusal);
        return;
    }
    Added added;
    added.name = m_kvm.name;
    added.model = who.value().model;
    added.version = who.value().version;
    added.overPlainHttp = m_address.scheme() == "http"_L1 || m_address.scheme() == "vnc"_L1;
    added.certificate = m_kvm.knownByCertificate ? m_kvm.certificate : QByteArray();
    // The wall says aloud that it has changed while it adds, and whoever hears that may end this
    // there and then. So the driver is its own before that, the password is out of here, and
    // nothing of this is touched after it unless this is still there.
    letTheDriverGo();
    // (A text of it for the wall, which keeps what it keeps of it: written over here once the wall has it.)
    QString password = m_password.view().toString();
    const WipedOnLeaving overPassword(password);
    m_password = SecretText();
    const QPointer<KvmAdding> here(this);
    // (And from here on it is not given up: it is on the wall in a moment.)
    m_over = true;
    const base::Result<QString> id = m_wall.add(m_kvm, password);
    if (!here) {
        return;
    }
    if (!id) {
        finish(id.error());
        return;
    }
    added.id = id.value();
    finish(std::move(added));
}

void KvmAdding::giveUp()
{
    if (m_underWay && !m_over) {
        finish(givenUp());
    }
}

void KvmAdding::letTheDriverGo()
{
    // The driver that signed in was made for this, and goes with it: no password and no code goes out once this is
    // given up (CallsOut).
    OneSignIn::letGo(std::move(m_device));
}

void KvmAdding::finish(base::Result<Added> result)
{
    // Over: whatever of it is still to answer, answers nobody.
    m_over = true;
    ++m_turn;
    // Nothing of what was typed is kept here any longer, the password least of all.
    letTheDriverGo();
    m_password = SecretText();
    m_twoFactor = false;
    m_code = SecretText();
    m_keepBoth = false;
    m_kvm = OwnKvm{};
    m_address.clear();
    m_answeredAt.clear();
    m_ways = kvm::Ways{};
    m_waysOut = 0;
    m_enginePlaces.clear();
    m_atEngines.clear();
    m_portTyped = false;
    m_schemeTyped = kvm::SchemeTyped::Neither;
    m_shownOverTls.clear();
    m_shown.clear();
    // Always a turn of the loop later, whichever way it came about, and not at all once this
    // is gone.
    later([this, result = std::move(result)] {
        // Over before it is said, so that whoever is told may begin the next.
        m_underWay = false;
        const std::function<void(base::Result<Added>)> done = std::exchange(m_done, nullptr);
        done(result);
    });
}

} // namespace qkvm::core
