#include <qkvm/core/local_wall.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <list>
#include <optional>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QJsonObject>
#include <QPointer>
#include <QRandomGenerator>
#include <QSet>
#include <QStringDecoder>
#include <QUrl>

#include <qkvm/core/amt_asker.h>
#include <qkvm/core/amt_device.h>
#include <qkvm/core/jetkvm_device.h>
#include <qkvm/core/kvm_adding.h>
#include <qkvm/core/kvm_editing.h>
#include <qkvm/core/kvm_probe.h>
#include <qkvm/core/profile.h>
#include <qkvm/core/proxmox_device.h>
#include <qkvm/core/redfish_device.h>
#include <qkvm/core/setup_overrides.h>
#include <qkvm/core/tls.h>
#include <qkvm/core/vnc_device.h>
#include <qkvm/core/wiped.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

// The pace a wall's pictures are asked at where nobody chose another: the server's own.
constexpr double everySeconds = 1;

// A sentence of the wall's own, where the server has none.
QString words(const char* text)
{
    return QCoreApplication::translate("LocalWall", text);
}

base::Error unknown()
{
    return {"not_found", "Unknown device"};
}

// Whether the twin a hold is for is a KVM of the settings this version does not show, kept as it stands (T34), as
// LocalWall::heldFor hands one out: no family of its own, which no KVM of the wall is without (X1).
bool standsForOneKeptAside(const OwnKvm& twin)
{
    return twin.kind.isEmpty();
}

// The server's words for all of these: a card and a notice show them as they are. (Which KVM, as
// a sentence names one: LocalWall::calledInASentence.)
base::Error busyWith(const QString& called)
{
    return {"busy",
            u"Something else is being done to %1 at this moment. Wait for it to finish."_s.arg(called).toStdString()};
}

std::string notSavedHead(const char* what)
{
    return std::string(what) + " could not be saved (";
}

constexpr std::string_view notSavedTail = "), so nothing was changed.";

base::Error notSaved(const char* what, const base::Error& why)
{
    return {"not_saved", notSavedHead(what) + why.message + std::string(notSavedTail)};
}

// The reason inside what notSaved says, as it was given to it: the words between its brackets (where there are no
// such words, all of them).
std::string reasonOfNotSaved(const char* what, const base::Error& saidNotSaved)
{
    const std::string head = notSavedHead(what);
    const std::string& said = saidNotSaved.message;
    if (said.size() >= head.size() + notSavedTail.size() && said.starts_with(head) && said.ends_with(notSavedTail)) {
        return said.substr(head.size(), said.size() - head.size() - notSavedTail.size());
    }
    return said;
}

// A change that was refused, and whose refusal could not put back the password that was kept for the device as it was
// (it was taken out of the store before the list was written, and the store would not take it in again): the device
// is as it was, and has no password kept. (The second re-check of the outside review of 0.2.1, r2.1.)
base::Error notSavedAndPasswordGone(const char* what, const base::Error& why)
{
    return {"password_not_kept", std::string(what) + " could not be saved (" + why.message +
                                     "), and the password kept until now could not be put back: it has to be typed "
                                     "again."};
}

// A change that was refused, after which the store could not be read to see whether the password kept for the device
// as it was is still kept (it is not taken for none: the sixth re-check of the outside review of 0.2.1, v2.5).
base::Error notSavedAndPasswordUnsure(const char* what, const base::Error& why)
{
    return {"password_not_kept", std::string(what) + " could not be saved (" + why.message +
                                     "), and the store could not be read to see whether the password kept until now "
                                     "is still kept: if the card asks for a password, it has to be typed again."};
}

// A change that was refused, after which the password the store kept for the device at another address or
// certificate (what a settings file put back left under its id) could not be put back, or could not be read to see
// whether it is still kept: it is not the password of the device as it is, and is said all the same (the seventh
// re-check of the outside review of 0.2.1, x2.2).
base::Error notSavedAndAnotherPlacesPasswordGone(const char* what, const base::Error& why, bool unsure)
{
    return {"password_not_kept",
            std::string(what) + " could not be saved (" + why.message +
                (unsure ? "), and the store could not be read to see whether the password it kept for this device "
                          "at another address or certificate is still kept: "
                        : "), and the password the store kept for this device at another address or certificate "
                          "could not be put back: ") +
                "it has to be typed again if the device is put back there."};
}

// A change that is saved, whose new password is not: the list stands as written, with the user as it is now, and no
// password is kept for it. (The second re-check of the outside review of 0.2.1, r2.5: it was said to have changed
// nothing.)
base::Error savedWithoutItsPassword(const char* what, const base::Error& why)
{
    return {"password_not_kept", std::string(what) + " was saved, but its password could not be kept (" + why.message +
                                     "): it has to be typed again."};
}

base::Error onTheWall()
{
    return {"duplicate", "This device is already on the wall"};
}

// A KVM taken off the wall whose password record Windows did not let go of (T41): off the wall all the same, and said
// plainly, with the name the record stands under in Windows Credential Manager (never the password).
base::Error passwordStayed(const QString& called, const QString& id)
{
    return {"password_stayed", u"%1 is off the wall, but Windows did not let go of its saved password: it stays in "
                               "Windows Credential Manager (Windows Credentials) as \"%2\" until it is removed there."_s
                                   .arg(called, windowsTargetOf(LocalWall::secretOf(id)))
                                   .toStdString()};
}

base::Error keptThere()
{
    return {"duplicate", "A KVM in the settings that this version does not show is kept at this address. This "
                         "version puts no other there."};
}

// An address as the program writes one (kvm::addressFrom), which is the only kind the settings
// read back at the next start: a KVM under any other would be on the wall until the program ends,
// and its password in the store without it after that. Whoever adds or changes a KVM has made its
// address so already; the wall holds the rule whoever asks.
std::optional<base::Error> notAnAddress(const QString& address)
{
    const base::Result<QUrl> asWritten = kvm::addressFrom(address);
    if (!asWritten) {
        return asWritten.error();
    }
    if (asWritten.value().toString(QUrl::FullyEncoded) != address) {
        return base::Error{"invalid", "This address is not written the way the wall keeps one"};
    }
    return std::nullopt;
}

// ...and of a KVM of its family: a VNC server's as vnc::addressFrom writes it (vnc://, vncs://), every other family's
// as a KVM's address is (desktop 0.2.0).
std::optional<base::Error> notAnAddressOf(const OwnKvm& kvm)
{
    if (kvm.kind != "vnc"_L1) {
        return vnc::namesOne(kvm.address)
                   ? std::optional<base::Error>(base::Error{"invalid", "A KVM's address is no VNC server's"})
                   : notAnAddress(kvm.address);
    }
    const base::Result<QString> asWritten = vnc::addressFrom(kvm.address);
    if (!vnc::namesOne(kvm.address) || !asWritten) {
        return base::Error{"invalid", "Not the address of a VNC server"};
    }
    if (asWritten.value() != kvm.address) {
        return base::Error{"invalid", "This address is not written the way the wall keeps one"};
    }
    return std::nullopt;
}

base::Error passwordNeeded()
{
    return {"password_needed",
            "There is nothing to know this device by at another address. Type its password to use it there."};
}

// A Proxmox guest handed over as from a file, known otherwise than `guest`, a guest of its Proxmox on the wall or
// taken just before it, knows that Proxmox (takeFromAFile; the second security review of 0.3.0, 7-C1).
base::Error knownOtherwiseThanItsGuests(const OwnKvm& guest)
{
    return {"cert_mismatch",
            u"A guest of its Proxmox (%1) is on the wall, or was taken just before it, and knows that Proxmox "
            "otherwise than this one would: by another certificate, or the one by a certificate and the other by "
            "Windows' word. It is not taken: it would be one more way in to that Proxmox."_s
                .arg(LocalWall::calledInASentence(guest))
                .toStdString()};
}

// ...and a guest's card moved with its token's secret that is kept to a Proxmox whose guests on the wall know it
// otherwise than the card does (keptPasswordStaysBehind, change; 7-C1).
base::Error tokenStaysBehind(const OwnKvm& guest)
{
    return {"password_needed",
            u"A guest of the Proxmox at that address (%1) is on the wall and knows that Proxmox otherwise than this "
            "card does: the secret of its token that is kept does not go there. Type it to move this guest there, and "
            "look at what that Proxmox shows."_s.arg(LocalWall::calledInASentence(guest))
                .toStdString()};
}

// The guest of the Proxmox at `there` on this wall, beside the card `known` (all but it), that knows that Proxmox
// otherwise than `known` does, where `known` is a guest moved there: nothing, where none does or it stays where it is
// (LocalWall::waysOfItsProxmox; 7-C1).
std::optional<OwnKvm> knownOtherwiseByItsGuests(const QList<OwnKvm>& wall, const QUrl& there, const OwnKvm& known)
{
    if (known.kind != "proxmox"_L1 || QUrl(known.address) == there) {
        return std::nullopt;
    }
    OwnKvm moved = known;
    moved.address = there.toString(QUrl::FullyEncoded);
    QList<OwnKvm> besides = wall;
    besides.removeIf([&known](const OwnKvm& kvm) { return kvm.id == known.id; });
    const QList<qsizetype> ways = LocalWall::waysOfItsProxmox(besides, moved);
    if (ways.isEmpty() || std::ranges::any_of(ways, [&besides, &known](qsizetype way) {
            return LocalWall::knownTheSameWay(besides.at(way), known);
        })) {
        return std::nullopt;
    }
    return besides.at(ways.first());
}

// A KVM's driver says this of one it has no password for (kvmd_device.cpp), before it makes a
// line. Said for it where a kept password was to go along with a KVM, and there is none.
base::Error noPassword()
{
    return {"no_password", "No password saved for this device"};
}

// What a driver that has only just been made says to whoever asks it for a picture, said for
// it to those who had asked the one before: asking again soon is the thing to do.
base::Error connecting()
{
    return {"no_stream", "Connecting to the KVM"};
}

// Whoever is owed an answer by a driver that was let go of at the program's end.
base::Error stopped()
{
    return {"stopped", "The program is ending: nothing more is asked of this device."};
}

// What is said beside the web's sentence where a second card of a server is refused: the web's page would offer to
// keep both, and this program does not (the owner's word, M7 Q2).
constexpr QLatin1StringView oneCardOfAServer{" A server has one card on this PC's wall."};
// ...and a Proxmox guest (the web refuses one guest twice: same_device).
constexpr QLatin1StringView oneCardOfAGuest{" A guest has one card on this PC's wall."};
// ...and a PC with Intel AMT the other way, where that one is over TLS or over plain HTTP (the second security review
// of 0.3.0, 3-V1; the web has no words for it).
constexpr QLatin1StringView besideItsTls{" That card is over TLS, and a PC with Intel AMT has no card over plain HTTP "
                                         "beside one over TLS. Use that card, or remove it first to use this PC over "
                                         "plain HTTP."};
constexpr QLatin1StringView besideItsPlain{" That card is over plain HTTP, and a PC with Intel AMT has no card over "
                                           "plain HTTP beside one over TLS. To use this PC over TLS, change that "
                                           "card's address, or remove it first."};

// And this program's own, where the server has no words: there a certificate is looked at only
// where a device has one.
base::Error noCertificate()
{
    return {"no_certificate", "This device is reached over plain HTTP, where there is no certificate"};
}

base::Error noSha256()
{
    return {"invalid", "This is not the SHA-256 of a certificate"};
}

// A KVM's driver says this of one that is said to be known by a certificate and names none that
// is one (kvmd_device.cpp), with what to do about it. Said for it where a password was to be kept
// for such a KVM: none is.
base::Error certificateNotRead()
{
    return {"cert_invalid",
            "The certificate saved for this device cannot be read. Look at its certificate and trust it again."};
}

// A KVM's driver says these of what shows a certificate that is not the KVM's (kvmd_device.cpp).
// Said for it of a KVM that was not asked yet what it is, whose driver is asked nothing: a card
// shows them as it shows the driver's, with the way on that it has for each.
base::Error certificateChanged()
{
    return {"cert_mismatch", "Certificate does not match the one saved for this device"};
}

// And of one that is known by Windows' word, and shows what Windows does not trust: the driver's
// code, and more than its sentence, since this is where a KVM from a file stands whose file
// named no certificate for it. Nothing it shows first is taken on trust. (None of these
// sentences says "its password": a KVM that was taken from a file without one has none.)
base::Error certificateNotTrustedAndNothingSent()
{
    return {"cert_invalid", words("Windows does not trust the certificate this device shows, and no certificate is "
                                  "saved for it. Nothing was sent to it. Review its certificate and trust it; no "
                                  "password goes to it before that.")
                                .toStdString()};
}

// And of one known by Windows' word whose chain, as it sends it, stops short (kvm::Objected::ChainNotSent): the same,
// with what it is to do.
base::Error chainNotSentAndNothingSent()
{
    return {"cert_invalid",
            words("Windows cannot complete this device's certificate chain from what it sends, and no "
                  "part of it is fetched from elsewhere. Nothing was sent to it. Have it send its whole "
                  "chain, or review its certificate and trust it; no password goes to it before that.")
                .toStdString()};
}

// The times an asking of what answers keeps: what the KVMs' drivers are given, step for step,
// and never less (a test makes those short): of the two families, the longer each time. An
// asking that gave up sooner than the driver would said "nothing answers" of a KVM the driver
// reaches, and nothing is signed in to that was not asked.
KvmProbe::Pace askingPace(const DriverPaces& paces)
{
    return KvmProbe::Pace::beforeASignInWith(std::max(paces.kvmd.connectWithinMs, paces.jetkvm.connectWithinMs),
                                             std::max(paces.kvmd.quietMs, paces.jetkvm.quietMs),
                                             std::max(paces.kvmd.transferMs, paces.jetkvm.transferMs));
}

// And of a server's controller: as long as its driver too, and its service root as long as the driver waits for that
// before a sign-in (an older board takes nine to twenty seconds to show it). Only for a card of that family: a KVM
// that is off is given up on in a KVM's time.
KvmProbe::Pace serverAskingPace(const DriverPaces& paces)
{
    const KvmProbe::Pace asKvms = askingPace(paces);
    return KvmProbe::Pace::beforeASignInWith(
        std::max(asKvms.connectWithinMs, paces.redfish.connectWithinMs),
        std::max(asKvms.quietMs, paces.redfish.quietMs),
        std::max({paces.kvmd.transferMs, paces.jetkvm.transferMs, paces.redfish.transferMs}),
        paces.redfish.rootUnsignedMs);
}

// (What to do instead is said with it: a KVM that is taken off the wall and added anew is spoken
// to in the clear only where somebody typed "http://" for it.)
base::Error notInTheClear()
{
    return {"not_in_the_clear",
            "This device is on the wall over HTTPS. It is not changed to plain HTTP at the same address, where its "
            "password would travel unencrypted. To use it that way, remove it from the wall and add it again."};
}

// The same of a VNC server, in its family's words: VNC authentication sends no password, but an answer it can be worked
// out from (outside review c9a-3, L2).
base::Error vncNotInTheClear()
{
    return {"not_in_the_clear",
            "This VNC server is on the wall over TLS (vncs://). It is not changed to vnc:// at the same address, where "
            "what is seen and typed could be read on the way, and its password worked out from what goes. To use it "
            "that way, remove it from the wall and add it again."};
}

// ...and of a PC's Intel AMT engine: its password does not travel (it signs in by Digest), but whatever is on the way
// could send any question under a signed one (the second security review of 0.3.0, 3-C1).
base::Error amtNotInTheClear()
{
    return {"not_in_the_clear",
            "This PC is on the wall over TLS. It is not changed to plain HTTP at the same address, where anything on "
            "the way could make its engine do whatever its account may and work out a weak password from what it "
            "sees. To use it that way, remove it from the wall and add it again."};
}

// A certificate's SHA-256 is this long. What is said to be one and is not that long is none.
constexpr qsizetype sha256Bytes = 32;

// Where the password that is kept for a KVM may go without being given anew (SPEC.md section 8),
// for whoever signs in with it and for whoever changes the KVM alike: to the KVM as it is known,
// at the address it has; or to another address only where both are HTTPS and the KVM is known by
// a certificate, and then to what shows that certificate and to nothing else. (Under which user
// name it goes is none of this.) The one exception is not made here: a JetKVM over plain HTTP taken
// onto HTTPS at its own host, where a JetKVM answered there (LocalWall::ontoHttps, by change() and
// signerIn alone).
bool keptPasswordMayGoTo(const OwnKvm& there, const OwnKvm& known)
{
    if (there.knownByCertificate != known.knownByCertificate || there.certificate != known.certificate) {
        return false;
    }
    if (there.address == known.address) {
        return true;
    }
    // A server's controller: to its own address, and to no other, whatever certificate shows there. Its maker may
    // have put one certificate, and one key, on every board: what shows it is not known to be this server (the
    // web's known_again leaves out "redfish"). A PC's management engine with Intel AMT likewise (T26, the owner's
    // choice): one certificate and key may be on several engines (a fleet tool's, a TLS front before them), and which
    // PC answers is read only once signed in, so a card moved takes its password typed.
    const auto keptAtItsAddress = [](const OwnKvm& kvm) { return kvm.kind == "redfish"_L1 || kvm.kind == "amt"_L1; };
    if (keptAtItsAddress(there) || keptAtItsAddress(known)) {
        return false;
    }
    // Somewhere else, the KVM is the one that shows the certificate it is known by, and nothing
    // else is: so there has to be such a certificate, and a line on which one is shown, here
    // and there. Over HTTPS alone: not a VNC server's vncs://, whose certificate is often not one
    // server's (a TLS proxy before several displays of a host, each with a password of its own;
    // one certificate on every board of a maker). The web's known_again is for https:// alone, and
    // a VNC server moved takes its password typed again (outside review c9a-2, M2).
    const auto encrypted = [](const OwnKvm& kvm) { return QUrl(kvm.address).scheme() == "https"_L1; };
    return encrypted(known) && encrypted(there) && known.knownByCertificate && known.certificate.size() == sha256Bytes;
}

// The first line of a KVM's secret: what it is, and which form of it (local_wall.h).
constexpr QByteArrayView secretMark = "QKVM-KVM-2";
// Its third line: what the KVM is known by. A word for "by none", and a word before a
// certificate's SHA-256, so that neither can be read as the other, whatever the hex is.
constexpr QByteArrayView knownByNone = "none";
constexpr QByteArrayView knownBySha256 = "sha256:";

// The three lines a KVM's secret begins with: the mark, and what the password behind them is
// saved for. No line of them can end early. An address stands there as it is written, for every
// one the program writes (letters, digits and ".-_:/[]"), and anything else in one as a "%" and
// two hex digits; a certificate's SHA-256 is hex.
//
// Nothing for a KVM that is said to be known by a certificate and names none that is one: there
// are no such lines, so nothing is saved for it and nothing that is kept is its password.
std::optional<QByteArray> savedFor(const OwnKvm& kvm)
{
    if (kvm.knownByCertificate && kvm.certificate.size() != sha256Bytes) {
        return std::nullopt;
    }
    QByteArray lines = secretMark.toByteArray();
    lines += '\n';
    lines += kvm.address.toUtf8().toPercentEncoding(":/[]"_ba);
    lines += '\n';
    lines.append(kvm.knownByCertificate ? knownBySha256 : knownByNone);
    lines += kvm.knownByCertificate ? kvm.certificate.toHex() : QByteArray();
    lines += '\n';
    return lines;
}

// What is kept in the store for a KVM's password: the lines it is saved for (savedFor), and the
// password behind them in UTF-8. Put together in room that is asked for once, so that nothing of it
// is left behind where it grew, and written over when this goes, on every way out of where it
// stands (an exception's too); and so is the password's UTF-8 on its way there. What the store
// holds of it is the store's (wipeInPlace): whoever keeps a password holds one of these until it
// returns, so that what the store lets go of again meanwhile (told to forget it, or to keep what
// was kept before) is this one's to write over.
class KeptAs {
public:
    KeptAs(QByteArrayView lines, const QString& password)
    {
        QByteArray signs = password.toUtf8();
        const WipedOnLeaving overSigns(signs);
        m_bytes.reserve(lines.size() + signs.size());
        m_bytes.append(lines);
        m_bytes.append(QByteArrayView(signs));
    }
    // One record whole, as it stands in a record of two (makeOne).
    explicit KeptAs(QByteArrayView record)
    {
        m_bytes.reserve(record.size());
        m_bytes.append(record);
    }
    KeptAs(const KeptAs&) = delete;
    KeptAs& operator=(const KeptAs&) = delete;
    KeptAs(KeptAs&&) = delete;
    KeptAs& operator=(KeptAs&&) = delete;
    ~KeptAs() = default;

    const QByteArray& bytes() const noexcept { return m_bytes; }

private:
    QByteArray m_bytes;
    // (After what it writes over, so that it goes first.)
    WipedOnLeaving<QByteArray> m_over{m_bytes};
};

// The first line of a KVM's secret that holds two of the records above, while a change takes its
// password to another address or certificate (alter): this mark, a line feed, the length of the
// first record in decimal digits, a line feed, and the two records one after the other, each whole,
// the one saved for the KVM as it was first. So whichever of the two the settings say the KVM is
// when the change is cut off (the program ended, Windows refused the next writing), the store has
// its password for it (the outside review of the wave 2 desktop, 6.1). No form before reads it as
// one of its own: it begins with another line.
constexpr QByteArrayView secretMarkOfTwo = "QKVM-KVM-2+";

// The two records of a secret of two, as views of it; nothing where it is not one, or not whole.
std::optional<std::pair<QByteArrayView, QByteArrayView>> recordsIn(QByteArrayView secret)
{
    if (!secret.startsWith(secretMarkOfTwo) || secret.size() <= secretMarkOfTwo.size() ||
        secret.at(secretMarkOfTwo.size()) != '\n') {
        return std::nullopt;
    }
    const QByteArrayView rest = secret.sliced(secretMarkOfTwo.size() + 1);
    // (Four digits at the most, the first of them no nought: no record is longer than the store keeps.)
    const qsizetype end = rest.indexOf('\n');
    if (end < 1 || end > 4 || rest.at(0) == '0') {
        return std::nullopt;
    }
    qsizetype length = 0;
    for (const char digit : rest.first(end)) {
        if (digit < '0' || digit > '9') {
            return std::nullopt;
        }
        length = length * 10 + (digit - '0');
    }
    const QByteArrayView records = rest.sliced(end + 1);
    if (length >= records.size()) {
        return std::nullopt;
    }
    // Each of the two begins as a record does: a length a byte short or long of the first is no record of two, and
    // reads as none (where the first is the KVM's own, it cut its password, or added the second's lines to it: review
    // cx6-1, L4).
    const auto beginsAsOne = [](QByteArrayView record) {
        return record.size() > secretMark.size() && record.startsWith(secretMark) &&
               record.at(secretMark.size()) == '\n';
    };
    const QByteArrayView first = records.first(length);
    const QByteArrayView second = records.sliced(length);
    if (!beginsAsOne(first) || !beginsAsOne(second)) {
        return std::nullopt;
    }
    return std::pair(first, second);
}

// The record in a secret that was saved for this KVM as it is: the secret itself, or one of the two
// it holds. Nothing where none was.
QByteArrayView recordFor(QByteArrayView secret, const OwnKvm& kvm)
{
    const std::optional<QByteArray> lines = savedFor(kvm);
    if (!lines) {
        return {};
    }
    if (secret.startsWith(*lines)) {
        return secret;
    }
    if (const auto two = recordsIn(secret)) {
        for (const QByteArrayView one : {two->first, two->second}) {
            if (one.startsWith(*lines)) {
                return one;
            }
        }
    }
    return {};
}

// Whether a secret of the store holds a password: something past the three lines of a record, or of either of two
// kept together. A secret that is no record of this version's is taken as holding one: it is not looked at further.
bool holdsAPassword(QByteArrayView secret)
{
    const auto pastItsLines = [](QByteArrayView record) {
        qsizetype at = -1;
        for (int line = 0; line < 3; ++line) {
            at = record.indexOf('\n', at + 1);
            if (at < 0) {
                return true;
            }
        }
        return record.size() > at + 1;
    };
    if (const auto two = recordsIn(secret)) {
        return pastItsLines(two->first) || pastItsLines(two->second);
    }
    return !secret.isEmpty() && pastItsLines(secret);
}

// What is kept for a KVM's password while a change takes it elsewhere: the record kept for it as it
// was and the one for it as it is to be, in one secret of two (secretMarkOfTwo), put together in room
// that is asked for once and written over when this goes, as KeptAs.
class KeptTogether {
public:
    KeptTogether(QByteArrayView before, QByteArrayView after)
    {
        const QByteArray length = QByteArray::number(before.size());
        m_bytes.reserve(secretMarkOfTwo.size() + 1 + length.size() + 1 + before.size() + after.size());
        m_bytes.append(secretMarkOfTwo);
        m_bytes.append('\n');
        m_bytes.append(length);
        m_bytes.append('\n');
        m_bytes.append(before);
        m_bytes.append(after);
    }
    KeptTogether(const KeptTogether&) = delete;
    KeptTogether& operator=(const KeptTogether&) = delete;
    KeptTogether(KeptTogether&&) = delete;
    KeptTogether& operator=(KeptTogether&&) = delete;
    ~KeptTogether() = default;

    const QByteArray& bytes() const noexcept { return m_bytes; }

private:
    QByteArray m_bytes;
    WipedOnLeaving<QByteArray> m_over{m_bytes};
};

// The password in a secret, where the secret was saved for this KVM as it is (or one of the two it
// holds was: recordFor). Nothing where it was saved for another address or another certificate, is
// of another form, or is none at all: then the KVM has no password, and nothing is made of what is
// there.
QString passwordIn(QByteArrayView secret, const OwnKvm& kvm)
{
    const std::optional<QByteArray> lines = savedFor(kvm);
    const QByteArrayView record = recordFor(secret, kvm);
    if (!lines || !record.startsWith(*lines)) {
        return {};
    }
    // Every sign of it, as it was given. (QString::fromUtf8 takes a first U+FEFF for a mark of
    // the order of the bytes and drops it: a password that began with one came back without.)
    // Bytes that are no text are no password this program wrote.
    QStringDecoder signs(QStringConverter::Utf8,
                         QStringConverter::Flag::ConvertInitialBom | QStringConverter::Flag::Stateless);
    QString password = signs.decode(record.sliced(lines->size()));
    // What was read is written over on every way out of here but the one that hands it on: where
    // its signs are found wrong, and where something throws. (What Qt's decoder holds while it
    // decodes is Qt's, and is not reached from here.)
    WipedOnLeaving over(password);
    if (signs.hasError()) {
        return {};
    }
    return over.handOn();
}

// The password that is kept for a KVM, read from the store for one use of it, as passwordIn reads
// it: what the store handed over is written over before this returns, on every way out. (Where
// the store shares those bytes with what it holds itself, as one in memory does, they are the
// store's: wipeInPlace.) Every reading of a KVM's password goes through here, but the one of a
// change, which holds what it read to put it back where the list cannot be written (alter), and
// writes it over itself.
QString keptPasswordOf(SecretStore& secrets, const OwnKvm& kvm)
{
    QByteArray secret = secrets.kept(LocalWall::secretOf(kvm.id));
    const WipedOnLeaving over(secret);
    return passwordIn(secret, kvm);
}

// A record of two that a change cut off left behind (the program ended between the settings' writing and the last
// keeping, or Windows did not take that keeping: alter), made one again: the record in it saved for the KVM as the list
// has it, alone, taken from the secret read whole. Nothing where the secret is no record of two, or holds none for the
// KVM as it is: it stays as it is, used for nothing, as a record for another place does. Where Windows does not take
// the one, the two stay, which hold it, and the next start makes it one (SPEC.md section 11.4; review cx6-1, M2).
void makeOne(SecretStore& secrets, const OwnKvm& kvm, QByteArrayView secret)
{
    if (!recordsIn(secret)) {
        return;
    }
    const QByteArrayView record = recordFor(secret, kvm);
    if (record.isEmpty()) {
        return;
    }
    const KeptAs one(record);
    static_cast<void>(secrets.keep(LocalWall::secretOf(kvm.id), one.bytes()));
}

// Whether a KVM's card says another thing for what an asking came to than it said before.
bool saysAnother(const std::optional<base::Error>& said, const base::Error& now)
{
    return !said || said->code != now.code || said->message != now.message;
}

// How many ids a store that cannot say whether it holds a record under one is asked about in turn, before there is
// no id: an answer, a record or none, ends the turn (the seventh re-check of the outside review of 0.2.1, x2.8).
constexpr int maxIdsOfAStoreThatDoesNotSay = 8;
// And how many ids are asked about in all, whatever the store says of them: one that holds a record under every id,
// or answers every second one, has no id to give either, and the add does not wait for one for ever.
constexpr int maxIdsAskedAbout = 64;

base::Result<QString> newId(const QList<OwnKvm>& beside, const QJsonArray& keptAside, SecretStore& secrets)
{
    // Eight of 0-9 and a-f, and not one that is taken: by a KVM of the wall, or by one the file keeps
    // that this build does not read (its secret is kept under it), or by a record in the store that no card of this
    // list has: the store is the Windows account's, and what another list of that account keeps there (a copy of the
    // settings, another profile), or what a card taken off left, is not to be written over by a new card's password,
    // nor read as its own (the fifth re-check of the outside review of 0.2.1, u2.6: the lists alone were looked at).
    // A store that cannot say is asked again with another id, a few times in turn; then there is no id, and the add is
    // refused (the sixth re-check of the outside review of 0.2.1, u2.6: the ninth id stood, unasked, and a password
    // kept after could have written over a record that was there).
    int unsaid = 0;
    int asked = 0;
    for (;;) {
        const QString id = u"%1"_s.arg(QRandomGenerator::system()->generate(), 8, 16, QLatin1Char('0'));
        const bool taken = std::ranges::any_of(beside, [&id](const OwnKvm& one) { return one.id == id; }) ||
                           std::ranges::any_of(keptAside, [&id](const QJsonValue& one) {
                               return one.toObject()["id"_L1].toString() == id;
                           });
        if (taken) {
            continue;
        }
        base::Result<std::optional<QByteArray>> held = secrets.read(LocalWall::secretOf(id));
        if (held && held.value()) {
            wipeInPlace(*held.value());
            unsaid = 0;
        } else if (held) {
            return id;
        } else if (++unsaid > maxIdsOfAStoreThatDoesNotSay) {
            return base::Error{"secrets", "Windows could not say whether it keeps a password under the name the device "
                                          "would have: " +
                                              held.error().message};
        }
        if (++asked >= maxIdsAskedAbout) {
            return base::Error{"secrets", "Windows keeps a password under the names that were drawn for the device, or "
                                          "could not say whether it does"};
        }
    }
}

// Where a kvmd KVM of the wall is, as its driver is given it (driverFor), with its address as the settings keep it, by
// which it is known across a start (KvmdDevice::keptKey, SeveralInputsSeen).
KvmdDevice::Where kvmdWhereOf(const OwnKvm& kvm)
{
    KvmdDevice::Where where;
    where.address = QUrl(kvm.address);
    where.keptAs = kvm.address;
    where.user = kvm.user;
    where.knownByCertificate = kvm.knownByCertificate;
    where.certificate = kvm.certificate;
    where.twoFactor = kvm.twoFactor;
    return where;
}

// Whether a KVM of the wall runs kvmd: of none of the other families (driverFor's last).
bool runsKvmd(const OwnKvm& kvm)
{
    return kvm.kind != "jetkvm"_L1 && kvm.kind != "vnc"_L1 && kvm.kind != "redfish"_L1 && kvm.kind != "proxmox"_L1 &&
           kvm.kind != "amt"_L1;
}

} // namespace

LocalWall::LocalWall(Settings& settings, SecretStore& secrets, QObject* parent)
    : LocalWall(settings, secrets, DriverPaces{}, parent)
{}

LocalWall::LocalWall(Settings& settings, SecretStore& secrets, DriverPaces paces, QObject* parent)
    : LocalWall(settings, secrets, std::move(paces), Own{}, parent)
{}

LocalWall::LocalWall(Settings& settings, SecretStore& secrets, KvmdDevice::Pace pace, QObject* parent)
    : LocalWall(settings, secrets, DriverPaces::alike(std::move(pace)), Own{}, parent)
{}

LocalWall::LocalWall(Settings& settings, SecretStore& secrets, KvmdDevice::Pace pace, Own own, QObject* parent)
    : LocalWall(settings, secrets, DriverPaces::alike(std::move(pace)), std::move(own), parent)
{}

LocalWall::LocalWall(Settings& settings, SecretStore& secrets, DriverPaces paces, Own own, QObject* parent)
    : QObject(parent), m_settings(settings), m_secrets(secrets), m_actions(settings, secrets), m_screens(own.screens),
      m_paces(std::move(paces)), m_own(std::move(own))
{
    m_screens.watch([this] { return watchedScreens(); });
    // A change of the wall's saved actions is a change of the wall, to whoever shows it.
    connect(&m_actions, &OwnActions::changed, this, &LocalWall::changed);
    m_clock.start();
    // Which of its KVMs showed several inputs in a run before, by where they showed them (the outside review of 0.2.1;
    // the web's several_inputs_at): read before any of them has a driver. The time a switch was watched saying it has
    // none, grown alone, is written at most every half of the gap that ends a stretch of reads, and at the end.
    if (!m_settings.file().isEmpty()) {
        m_several = std::make_shared<SeveralInputsSeen>(profile::severalInputsFile(m_settings.file()),
                                                        Settings::Patience{}, m_paces.kvmd.noSwitchGapMs / 2);
    }
    if (m_several && m_several->unread()) {
        // Where it was there and could not be read (held past the settings' patience, damaged, a later version's),
        // none of them is taken for one of a single input: each kvmd KVM of the wall is kept as one that may have
        // several inputs, until its switch has said for the while that lets one go that it has none (the outside
        // review of 0.2.1; SPEC 11.2).
        QHash<QString, QByteArray> keys;
        for (const OwnKvm& kvm : m_settings.remembered().kvms) {
            if (runsKvmd(kvm)) {
                keys.insert(kvm.id, KvmdDevice::keyOf(kvm.address, kvm.knownByCertificate, kvm.certificate));
            }
        }
        qWarning(
            "qKVM: which KVMs showed several inputs was not read: each of the wall's %lld PiKVM or GL.iNet KVMs is "
            "taken for one that may have several inputs, and keys that name no computer are not sent to it until "
            "its switch has said for ten minutes that it has none",
            static_cast<long long>(keys.size()));
        // (Where the wall's own list was not read whole either, nothing is written in its place in this run: a KVM of
        // the wall that this start could not read is then kept so too, once read again. The outside review of 0.2.1,
        // 2.2. Nor where settings that could not be read stand put aside beside these: their KVMs may be put back, and
        // a record written now of the KVMs of these alone would have none of theirs.)
        if (!m_settings.listReadWhole() || m_settings.keepsAsideWhatCouldNotBeRead()) {
            m_several->writeNothing();
        }
        m_several->keepAsShown(keys);
    } else if (m_several && m_settings.listReadWhole() && !m_settings.keepsAsideWhatCouldNotBeRead()) {
        // Of the wall's KVMs alone, where its list was read whole: so that a file of a wall kept there before does not
        // stay full of KVMs that are not on it (the outside review of 0.2.1, 2.14). Not while settings that could not
        // be read stand put aside beside these: their list may be put back, and its cards with it, as the setup notes'
        // prune holds (SetupOverrides::prune; the outside re-check of 0.2.1, n2.5).
        QSet<QString> ids;
        for (const OwnKvm& kvm : m_settings.remembered().kvms) {
            ids.insert(kvm.id);
        }
        m_several->keepOnly(ids);
    }
    for (const OwnKvm& kvm : m_settings.remembered().kvms) {
        // Held back for a twin when the program last ran: so from the start, its card saying so, until a sign lets go
        // of it, as in that run (from the third reading of the twins, L2). Its first asking comes as any first one.
        const std::optional<OwnKvm> twin = heldFor(kvm.id);
        // Asked what it is: where the list says so, of a KVM of which that is kept at all. One
        // over plain HTTP is asked once in every run, whatever a file says of it.
        // (A Proxmox guest is asked by its driver alone, right before every sign-in, on the very line its token is to
        // go on: so it is one that was asked, over HTTPS, whatever the list says. Review c9b-1, M2;
        // keepsThatItWasAsked.)
        const bool asked = !twin && ((kvm.askedWhatItIs && keepsThatItWasAsked(kvm)) || askedByItsDriver(kvm));
        // (With the password that was saved for it as it is. One for which there is none is on
        // the wall all the same, and its driver says that it has none. Of one that was not
        // asked yet what it is, nothing of what the store holds goes to its driver: it is read
        // for that anew when an asking has found the KVM, wasAsked.)
        // What the store holds for it is read once at every start, and a record of two that a change cut off left is
        // made one before anything else reads it (makeOne): from then on the store holds one record for each KVM, and
        // a version before 0.2.0 started after this finds the one it reads (review cx6-1, M2). But nothing of one held
        // back for its twin, whose password is not so much as read while that lasts: its record is made one at the
        // first start after the hold is let go of, or by its next change.
        // (What was read is written over once the driver has its own copy: wiped.h, SecretText. F5.)
        QByteArray secret = twin ? QByteArray() : m_secrets.kept(secretOf(kvm.id));
        const WipedOnLeaving overSecret(secret);
        makeOne(m_secrets, kvm, secret);
        QString kept = asked ? passwordIn(secret, kvm) : QString();
        const WipedOnLeaving overKept(kept);
        hold(kvm, asked, kept);
        if (twin) {
            Held& one = m_held.back();
            one.heldBackByTwin = true;
            one.saidWhenAsked = heldBackFor(*twin);
        }
    }
    m_tidy.setInterval(std::max(1, m_own.tidyEveryMs));
    connect(&m_tidy, &QTimer::timeout, this, [this] {
        for (const Held& one : m_held) {
            one.device->tidy();
        }
        // (A writing of which KVMs showed several inputs that failed, written again: a change of it that could not be
        // written is not left until another change or the end of the run.)
        if (m_several) {
            m_several->writeAgain();
        }
    });
    m_tidy.start();
    m_writeSoon.setSingleShot(true);
    connect(&m_writeSoon, &QTimer::timeout, this, [this] {
        // (Where it cannot be written, it stays noted, and goes with the next writing or at the
        // end. What is lost with it is found out again by one asking.)
        static_cast<void>(m_settings.writeDown());
    });
    // What the wall says by itself of its KVMs: once for all that came to something within a
    // short while of the first.
    m_saySoon.setSingleShot(true);
    connect(&m_saySoon, &QTimer::timeout, this, &LocalWall::cameToSomething);
    // The looks the askings began, a few every frame (lookInTurns).
    m_looksTurn.setSingleShot(true);
    // (Not a coarse one, which may come a twentieth sooner or later; and the frame between is held to by the wall's own
    // clock all the same: beginDueLooks.)
    m_looksTurn.setTimerType(Qt::PreciseTimer);
    connect(&m_looksTurn, &QTimer::timeout, this, &LocalWall::beginDueLooks);
}

LocalWall::~LocalWall()
{
    // At the latest when the wall goes: what it noted by itself and has not written down yet.
    static_cast<void>(m_settings.writeDown());
}

bool LocalWall::keepsThatItWasAsked(const OwnKvm& kvm)
{
    // (A Proxmox guest is asked what it is by its driver, not by the wall: right before every sign-in with its token,
    // and before another guest's is taken for its own, the unsigned question of its API on the very line the token is
    // to go on, held to the certificate its Proxmox is known by (or one Windows trusts for its name), and the token
    // goes only where what answers says it is a Proxmox (ProxmoxDevice; outside review of 0.2.0, 3.2). That holds on
    // every road a card comes by, an add, an edit, a yes to another certificate, a file, a start of the program, so the
    // wall hands its driver the token as one asked from its adding on, and from a file as it is taken: kept so, over
    // HTTPS alone.)
    // Over HTTPS a certificate (the KVM's own, or one Windows trusts for its name) says at every
    // line who answers. Over plain HTTP nothing does: there it is asked anew in every run.
    return kvm.address.startsWith("https://"_L1) || kvm.address.startsWith("vncs://"_L1);
}

bool LocalWall::askedByItsDriver(const OwnKvm& kvm)
{
    return (kvm.kind == "proxmox"_L1 && keepsThatItWasAsked(kvm)) || kvm.kind == "amt"_L1;
}

void LocalWall::noteByItself(const QList<OwnKvm>& kvms, const QHash<QString, QString>& certificates)
{
    countServerChanges(this->kvms(), kvms);
    Remembered with = m_settings.remembered();
    with.kvms = kvms;
    with.kvmCertificates = certificates;
    m_settings.note(with);
    // Written a short while after the last of what is noted, and no later than a while after
    // the first: one writing for a wall of KVMs that are asked within moments of each other.
    if (!m_writeSoon.isActive()) {
        m_notedSince = m_clock.elapsed();
    }
    const qint64 atTheLatest = m_notedSince + m_own.writtenAtTheLatestMs - m_clock.elapsed();
    m_writeSoon.start(static_cast<int>(std::clamp<qint64>(atTheLatest, 0, std::max(0, m_own.writtenAfterMs))));
}

void LocalWall::later(std::function<void()> what)
{
    QTimer::singleShot(0, this, std::move(what));
}

const QList<OwnKvm>& LocalWall::kvms() const
{
    return m_settings.remembered().kvms;
}

QString LocalWall::hostOf(const OwnKvm& kvm)
{
    // In the signs of the address, as it was taken: Qt would decode a name in its xn-- form
    // under the endings it knows, into letters of another script that can read as a well-known
    // name. What a tile shows, and what a KVM is called where no name was typed, is what
    // somebody typed or a file held, and nothing that only looks like it.
    return QUrl(kvm.address).authority(QUrl::FullyEncoded);
}

QString LocalWall::secretOf(const QString& id)
{
    return u"kvm:"_s + id;
}

LocalWall::Held* LocalWall::held(const QString& id)
{
    const auto found = std::ranges::find_if(m_held, [&id](const Held& one) { return one.id == id; });
    return found == m_held.end() ? nullptr : &*found;
}

std::shared_ptr<LeftDown> LocalWall::leftDownOf(Held& one, const OwnKvm& kvm)
{
    // The same machine: of the same family, at the same address (and of one Proxmox the same guest), and bound to the
    // same server, PC or guest. Anything else is another, which is told nothing of what was pressed on this one.
    const std::optional<OwnKvm>& was = one.leftDownOn;
    const bool same = was && was->kind == kvm.kind && was->address == kvm.address && was->node == kvm.node &&
                      was->vmid == kvm.vmid && was->machine == kvm.machine;
    if (!same || one.leftDown == nullptr) {
        one.leftDown = std::make_shared<LeftDown>();
    }
    one.leftDownOn = kvm;
    return one.leftDown;
}

std::unique_ptr<OwnDevice> LocalWall::driverFor(Held& one, const OwnKvm& kvm, const QString& password) const
{
    // Of its family: a JetKVM's, a VNC server's, a server's controller's, a Proxmox guest's, a PC's with Intel AMT, or
    // a kvmd's. (Those are the only ones a KVM of the wall is ever of, add(), takeFromAFile() and the settings' file
    // seeing to that: OwnKvm::namesAFamily.)
    if (kvm.kind == "jetkvm"_L1) {
        // (A JetKVM has a password and no user name. And none of its password where it is said to be
        // known by what is no certificate, whoever hands one over, as for a kvmd's: and a JetKVM's
        // driver that has none asks as one that needs none.)
        // (And the number it is known by, which what answers at its address is held to before every connection: J5.)
        JetKvmDevice::Where where{QUrl(kvm.address), kvm.knownByCertificate, kvm.certificate, kvm.number};
        // What outlives each of its drivers goes to the next one (design 3.4): that the program stepped
        // aside for another viewer, and the connection the next one waits for.
        if (!one.jetkvm) {
            one.jetkvm = std::make_shared<JetKvmKept>();
        }
        return std::make_unique<JetKvmDevice>(std::move(where), savedFor(kvm) ? password : QString(), m_paces.jetkvm,
                                              one.jetkvm);
    }
    if (kvm.kind == "vnc"_L1) {
        // (A VNC server's: RFB on its own connection, a vncs:// one held to the certificate it is known by as a kvmd's
        // HTTPS line is; and none of its password where it is said to be known by what is no certificate.)
        VncDevice::Where where{kvm.address, kvm.knownByCertificate, kvm.certificate};
        auto made = std::make_unique<VncDevice>(std::move(where), savedFor(kvm) ? password : QString(), m_paces.vnc);
        made->keepWith(leftDownOf(one, kvm));
        return made;
    }
    if (kvm.kind == "redfish"_L1) {
        // (Held to the server it is kept by: which server answers is asked by that before anything goes.)
        RedfishDevice::Where where{QUrl(kvm.address), kvm.user,    kvm.knownByCertificate,
                                   kvm.certificate,   kvm.machine, kvm.serverPlace};
        auto made =
            std::make_unique<RedfishDevice>(std::move(where), savedFor(kvm) ? password : QString(), m_paces.redfish);
        made->keepWith(leftDownOf(one, kvm));
        return made;
    }
    if (kvm.kind == "amt"_L1) {
        // (A PC with Intel AMT's: held to the PC it is kept by, which PC answers asked before every command; and none
        // of its password where it is said to be known by what is no certificate. docs/amt-design.md, section 5.)
        AmtDevice::Where where{QUrl(kvm.address), kvm.user,    kvm.knownByCertificate,
                               kvm.certificate,   kvm.machine, kvm.amtView};
        // (Its start into BIOS setup noted where the wall's servers' are, and nowhere else: one note of what may be
        // left armed, the one its card's removal forgets.)
        AmtDevice::Times times = m_paces.amtTimes;
        times.overrides = m_paces.redfish.overrides;
        auto made = std::make_unique<AmtDevice>(std::move(where), savedFor(kvm) ? password : QString(), m_paces.amt,
                                                std::move(times));
        made->keepWith(leftDownOf(one, kvm));
        return made;
    }
    if (kvm.kind == "proxmox"_L1) {
        // (Held to the guest it was added for: which virtual machine has its number is asked by that before anything
        // goes, rule 30. Its password is its API token's secret.)
        // (And the boot order a driver of it replaced and has not put back yet, kept with it: keepsBootOrder.)
        ProxmoxDevice::Where where{QUrl(kvm.address),      kvm.node,        kvm.vmid,    kvm.user,
                                   kvm.knownByCertificate, kvm.certificate, kvm.machine, kvm.bootOrderWas};
        auto made =
            std::make_unique<ProxmoxDevice>(std::move(where), savedFor(kvm) ? password : QString(), m_paces.proxmox);
        made->keepWith(leftDownOf(one, kvm));
        return made;
    }
    // (No password for a KVM that is said to be known by what is no certificate, whoever hands
    // one over: that is the wall's to keep, whatever a driver does with one.)
    // (Its reset judged by the screen, whose pictures are shrunk as the screen watch's own are, as it is told how at
    // the time: C9l.)
    KvmdDevice::Pace pace = m_paces.kvmd;
    if (!pace.shrinkBy) {
        pace.shrinkBy = [screens = QPointer<const ScreenWatch>(&m_screens)] {
            return screens != nullptr ? screens->shrinker()
                                      : std::function<std::optional<QByteArray>(const QByteArray& jpeg)>();
        };
    }
    auto made = std::make_unique<KvmdDevice>(kvmdWhereOf(kvm), savedFor(kvm) ? password : QString(), pace);
    // What outlives each of its drivers goes to the next one of the same KVM: that it showed several inputs (KvmdKept).
    // And across a start (SeveralInputsSeen): the first driver of a run is told what a run before kept of it, where it
    // is still at that address and known by that, with how long its switch was watched saying it has none, and whoever
    // keeps it is told of every change from then on.
    if (!one.kvmd) {
        one.kvmd = std::make_shared<KvmdKept>();
        if (m_several) {
            if (m_several->shown(kvm.id, made->keptKey())) {
                one.kvmd->shownSeveralBy = made->keptKey();
                one.kvmd->noSwitchWatched = m_several->watchedNoSwitch(kvm.id, made->keptKey());
            }
            one.kvmd->changed = [several = m_several, id = kvm.id](const KvmdKept& now) {
                several->note(id, now.shownSeveralBy, now.noSwitchWatchedNow());
            };
        }
    }
    made->keepWith(one.kvmd);
    return made;
}

void LocalWall::hold(const OwnKvm& kvm, bool asked, const QString& password)
{
    if (m_ended) {
        return;
    }
    Held one;
    one.id = kvm.id;
    one.asked = asked;
    // No password for the driver of a KVM that was not asked yet what it is: none goes anywhere
    // before that, whatever is asked of that driver.
    one.device = driverFor(one, kvm, one.asked ? password : QString());
    listenTo(one);
    m_held.push_back(std::move(one));
}

void LocalWall::listenTo(const Held& one)
{
    connect(one.device.get(), &OwnDevice::showedItsCertificate, this, [this, id = one.id](const QByteArray& der) {
        // A turn of the loop later: the driver is in the middle of making a line, and what is
        // kept is written to a file.
        later([this, id, der] { keepCertificate(id, der); });
    });
    // The first look of a driver that was only just made: what it finds is what the KVM's card
    // says from then on, where it said "connecting" until then. The wall says so by itself, so
    // that nobody has to wait for their next turn to ask. (A driver that has no password
    // because its KVM was not asked yet is asked nothing, and takes no look.)
    connect(one.device.get(), &OwnDevice::looked, this, &LocalWall::noteThatOneCameToSomething,
            Qt::SingleShotConnection);
    // A JetKVM's other way offers HTTPS: a turn of the loop later, since the driver is in the middle of its
    // asking, and following it there lets this driver go.
    if (const auto* jet = qobject_cast<const JetKvmDevice*>(one.device.get())) {
        connect(jet, &JetKvmDevice::offersHttps, this,
                [this, id = one.id](const QUrl& from, const QUrl& at, const KvmProbe::Found& found) {
                    later([this, id, from, at, found] {
                        const base::Result<bool> came = followOntoHttps(id, from, at, found);
                        Held* one = held(id);
                        const auto known =
                            std::ranges::find_if(kvms(), [&id](const OwnKvm& kvm) { return kvm.id == id; });
                        if (came || one == nullptr || known == kvms().end()) {
                            return;
                        }
                        // Its HTTPS is another of the wall's: held back for it (the one judgement of such a look), its
                        // driver with no password from here on, and asked what it is anew.
                        static_cast<void>(judgeItsHttps(id, from, found));
                    });
                });
        // Every sign-in of its own (for its viewer: a card, a window, a session refused) looks at its HTTPS first, on
        // that very sign-in, and sends nothing where that shows the certificate another KVM of the wall is known by:
        // the KVM is held back then, as below (from the reading of 2g/2h, M1).
        if (auto* signsIn = qobject_cast<JetKvmDevice*>(one.device.get())) {
            signsIn->lookAtItsHttpsBeforeEverySignIn(twinCheckFor(one.id));
        }
        // Its driver took the number the JetKVM at its address gives (none was kept): kept with the KVM, for its next
        // driver and the next start (J5, the web's `known`). Only where it is still the driver of the KVM, at the
        // address it was seen at, and nothing else was kept meanwhile.
        connect(jet, &JetKvmDevice::knownAs, this,
                [this, id = one.id, by = QPointer<const JetKvmDevice>(jet)](const QUrl& from, const QString& before,
                                                                            const QString& now) {
                    Held* still = held(id);
                    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& kvm) { return kvm.id == id; });
                    if (by == nullptr || still == nullptr || still->device.get() != by.data() ||
                        known == kvms().end() || known->kind != "jetkvm"_L1 ||
                        known->address != from.toString(QUrl::FullyEncoded) || known->number != before ||
                        !exchange::isADevicesOwnNumber(now)) {
                        return;
                    }
                    QList<OwnKvm> with = kvms();
                    with[known - kvms().begin()].number = now;
                    // (Noted, and written down with what else the wall notes by itself, as a first certificate is.)
                    noteByItself(with, m_settings.remembered().kvmCertificates);
                });
        // And whatever else its HTTPS answered, what that line showed: the certificate another KVM of the wall is
        // known by is that one, answering otherwise just then (an error, an answer past its time). Of this driver,
        // still where it spoke to it.
        connect(
            jet, &JetKvmDevice::httpsShowed, this,
            [this, id = one.id, by = QPointer<const JetKvmDevice>(jet)](const QUrl& from, const QUrl& /*at*/,
                                                                        const QByteArray& shown) {
                later([this, id, by, from, shown] {
                    Held* one = held(id);
                    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& kvm) { return kvm.id == id; });
                    if (by == nullptr || one == nullptr || one->device.get() != by.data() || known == kvms().end() ||
                        known->address != from.toString(QUrl::FullyEncoded) || !one->asked) {
                        return;
                    }
                    // (The one judgement of such a look: held back where it is the certificate another is known by.)
                    KvmProbe::Found seen;
                    seen.shown = shown;
                    static_cast<void>(judgeItsHttps(id, from, seen));
                });
            });
    }
    // A guest's driver took the number the virtual machine at its place gives (none was kept): noted with it as a
    // controller's server is (rule 30, the web's on_known), a turn of the loop later.
    if (auto* guest = qobject_cast<ProxmoxDevice*>(one.device.get())) {
        connect(
            guest, &ProxmoxDevice::knownAs, this,
            [this, id = one.id, by = QPointer<const ProxmoxDevice>(guest)](const QString& before, const QString& now) {
                later([this, id, by, before, now] { knowsItsServer(id, by.data(), before, now); });
            });
        // The boot order it replaces, kept with the guest at once, before the order is written (review c9b-3, M1).
        guest->keepBootOrdersBy(
            [this, id = one.id, by = QPointer<const ProxmoxDevice>(guest)](const std::optional<BootOrderWas>& was) {
                return keepsBootOrder(id, by.data(), was);
            });
        // Its keyboard and mouse are not given to a window while the wall does something to it (as the web's live
        // lines are refused them while their machine is acted on: review c9b-4, L1), and a restart from its media is
        // refused while a window has them (mediaHeld): so no stop of it goes under somebody's keys.
        guest->refuseControlWhile([wall = QPointer<LocalWall>(this), id = one.id]() -> std::optional<base::Error> {
            return wall != nullptr ? wall->actedOn(id) : std::nullopt;
        });
    }
    // An engine's driver took the PC that answered for its own (its card kept none): noted with the card as a
    // controller's server is, a turn of the loop later (docs/amt-design.md, section 1).
    if (const auto* pc = qobject_cast<const AmtDevice*>(one.device.get())) {
        connect(pc, &AmtDevice::knownAs, this,
                [this, id = one.id, by = QPointer<const AmtDevice>(pc)](const QString& before, const QString& now) {
                    later([this, id, by, before, now] { knowsItsServer(id, by.data(), before, now); });
                });
    }
    // A controller's driver took the server that answered for its own: noted with the KVM, a turn of the loop later
    // (the driver is in the middle of its look, and what is kept is written to a file).
    if (const auto* server = qobject_cast<const RedfishDevice*>(one.device.get())) {
        connect(
            server, &RedfishDevice::knownAs, this,
            [this, id = one.id, by = QPointer<const RedfishDevice>(server)](const QString& before, const QString& now) {
                later([this, id, by, before, now] { knowsItsServer(id, by.data(), before, now); });
            });
        // ...and where its controller keeps that server's computer, found anew (outside review of 0.2.0's Redfish
        // fixes, M1): noted with the KVM too, so that its next driver, in this run or the next, holds to it.
        connect(server, &RedfishDevice::foundAt, this,
                [this, id = one.id, by = QPointer<const RedfishDevice>(server)](const QString& machine,
                                                                                const QString& place, bool several) {
                    later([this, id, by, machine, at = ServerPlace{place, several}] {
                        knowsWhereItsServerIs(id, by.data(), machine, at);
                    });
                });
    }
}

void LocalWall::knowsWhereItsServerIs(const QString& id, const OwnDevice* by, const QString& machine,
                                      const ServerPlace& at)
{
    // Of the KVM that driver was made for, as it is now, and of the server it is known by: a place found for another
    // mark (a change took another server meanwhile) is not that server's.
    Held* one = held(id);
    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& kvm) { return kvm.id == id; });
    if (by == nullptr || one == nullptr || one->device.get() != by || known == kvms().end() ||
        known->kind != "redfish"_L1 || known->machine != machine || known->serverPlace == at) {
        return;
    }
    QList<OwnKvm> asTheyAre = kvms();
    asTheyAre[known - kvms().begin()].serverPlace = at;
    noteByItself(asTheyAre, m_settings.remembered().kvmCertificates);
}

void LocalWall::knowsItsServer(const QString& id, const OwnDevice* by, const QString& before, const QString& now)
{
    Held* one = held(id);
    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& kvm) { return kvm.id == id; });
    // Of the KVM that driver was made for, as it is now: a driver is made anew with every change of where it is, who
    // signs in, what it is known by and its password; and the mark is the one it had.
    if (by == nullptr || one == nullptr || one->device.get() != by || known == kvms().end() ||
        known->machine != before) {
        return;
    }
    QList<OwnKvm> asTheyAre = kvms();
    OwnKvm& taken = asTheyAre[known - kvms().begin()];
    taken.machine = now;
    if (taken.kind == "amt"_L1) {
        // A PC with Intel AMT is known by that number as well, as its adding notes it (number and machine alike),
        // whatever number stood beside the machine before (T31): a card added beside it is told by it to be its twin
        // (the outside review of AMT steps 1 to 4, L4).
        taken.number = now;
    }
    noteByItself(asTheyAre, m_settings.remembered().kvmCertificates);
}

base::Result<void> LocalWall::keepsBootOrder(const QString& id, const OwnDevice* by,
                                             const std::optional<BootOrderWas>& was)
{
    // Of the guest that driver was made for, as it is now; written down at once, before the driver writes the order it
    // replaces (and the wall is what the file still says where that cannot be done: remember()).
    Held* one = held(id);
    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& kvm) { return kvm.id == id; });
    if (by == nullptr || one == nullptr || one->device.get() != by || known == kvms().end() ||
        known->kind != "proxmox"_L1) {
        return base::Error{"stopped", "The guest is no longer on the wall as it was"};
    }
    if (known->bootOrderWas == was) {
        return {};
    }
    QList<OwnKvm> with = kvms();
    with[known - kvms().begin()].bootOrderWas = was;
    return remember(with, "The guest's boot order from before");
}

std::optional<base::Error> LocalWall::actedOn(const QString& id)
{
    const Held* one = held(id);
    if (one == nullptr || !one->busy) {
        return std::nullopt;
    }
    const auto kvm = std::ranges::find_if(kvms(), [&id](const OwnKvm& known) { return known.id == id; });
    return busyWith(kvm == kvms().end() ? words("this device") : calledInASentence(*kvm));
}

void LocalWall::letGoOfEveryDriver()
{
    m_ended = true;
    m_tidy.stop();
    for (Held& one : m_held) {
        letGo(one, stopped());
    }
    m_held.clear();
}

void LocalWall::stopEveryTyping()
{
    // (A driver answers "stopped" a turn of the loop later, or now: whoever is told may change the wall, so the drivers
    // are told from a list of their own.)
    std::vector<QPointer<OwnDevice>> drivers;
    drivers.reserve(m_held.size());
    for (const Held& one : m_held) {
        drivers.emplace_back(one.device.get());
    }
    for (const QPointer<OwnDevice>& driver : drivers) {
        if (driver != nullptr) {
            driver->stopTyping();
        }
    }
}

JetKvmDevice::TwinCheck LocalWall::twinCheckFor(const QString& id)
{
    return [wall = QPointer<LocalWall>(this), id](const QUrl& from,
                                                  const KvmProbe::Found& found) -> std::optional<base::Error> {
        if (wall == nullptr) {
            return base::Error{"stopped", "The wall is gone: nothing is sent."};
        }
        return wall->judgeItsHttps(id, from, found);
    };
}

std::optional<OwnKvm> LocalWall::twinBehind(const QString& id, const KvmProbe::Found& found) const
{
    // What showed the certificate another KVM of the wall is known by: that one, whatever it answered.
    if (std::optional<OwnKvm> twin = anotherKnownBy(id, found.shown)) {
        return twin;
    }
    // Held for a KVM of the settings this version does not show, and showing the certificate the hold was made for:
    // that one, as one of the wall would be (X1).
    if (std::optional<OwnKvm> kept = heldForOneKeptAside(id, found.shown)) {
        return kept;
    }
    // Held back already: let go of only where a look showed a certificate no other KVM of the wall is known by, or
    // nothing listens there. In doubt (something listens, and showed nothing), it stays held, as kvm::wayOf takes what
    // listens for something (from the second reading of the twins, MEDIUM), for as long as a KVM of the wall is known
    // by that certificate (the one it is held for, or another the hold went over to when that one was taken off:
    // remember, outside review 2, 4.3).
    const auto one = std::ranges::find_if(m_held, [&id](const Held& held) { return held.id == id; });
    if (!id.isEmpty() && one != m_held.end() && one->heldBackByTwin && found.shown.isEmpty() && !found.nothingListens) {
        return heldFor(id);
    }
    return std::nullopt;
}

std::optional<base::Error> LocalWall::judgeItsHttps(const QString& id, const QUrl& from, const KvmProbe::Found& found)
{
    const std::optional<OwnKvm> twin = twinBehind(id, found);
    if (!twin) {
        return std::nullopt;
    }
    const bool shown = !found.shown.isEmpty();
    // Seen at its own HTTPS, at the address it has on the wall: held back for that one from now on, on the wall and
    // for the next start (from the outside review, F1: a box that saw it, and looked once more before it signed in and
    // found nothing there that time, forgot what it had seen and sent the password the plain way).
    Held* one = id.isEmpty() ? nullptr : held(id);
    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& kvm) { return kvm.id == id; });
    if (shown && one != nullptr && known != kvms().end() && known->kind == "jetkvm"_L1 &&
        known->address.startsWith("http://"_L1) && known->address == from.toString(QUrl::FullyEncoded)) {
        heldBackOnALook(*one, *twin);
    }
    // (One kept as it stands is on no wall to be the same device as: in doubt, as the hold for it says, X1.)
    return shown && !standsForOneKeptAside(*twin) ? sameDevice(*twin) : heldBackFor(*twin);
}

void LocalWall::heldBackOnALook(Held& one, const OwnKvm& twin)
{
    if (const std::optional<OwnKvm> already = heldFor(one.id);
        one.heldBackByTwin && already && already->id == twin.id) {
        // (Held for that one already. What this look showed, where that is another certificate than the hold was made
        // for (its card renewed to it since), is what the hold is made for from now on; what that one is known by at
        // any other time is not: markHeldFor. The outside re-check of 0.2.1, n2.4.)
        markWhatTheHoldWasShown(one.id, twin.certificate);
        return;
    }
    if (!one.asked) {
        // (Its driver has no password: nothing of it to let go of.)
        heldBackForItsTwin(one, twin);
        return;
    }
    // Noted at once: whatever signs in to it from now on is held to that (judgeItsHttps). Its driver, which may be the
    // very one whose look this is, is let go of a turn of the loop later, and one with no password made.
    one.heldBackByTwin = true;
    markHeldFor(one.id, twin.id, twin.certificate);
    later([this, id = one.id, twinId = twin.id] {
        Held* still = held(id);
        const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& kvm) { return kvm.id == id; });
        const std::optional<OwnKvm> heldForTwin = heldFor(id);
        if (still == nullptr || known == kvms().end() || !still->asked || !still->heldBackByTwin || !heldForTwin ||
            heldForTwin->id != twinId) {
            return;
        }
        heldBackFromItsDriver(*still, *known, *heldForTwin);
    });
}

void LocalWall::heldBackFromItsDriver(Held& one, const OwnKvm& known, const OwnKvm& twin)
{
    // (Whoever its driver still owed an answer is told why none comes: the other one is at this address.)
    const base::Error why = heldBackFor(twin);
    letGo(one, why);
    one.device = driverFor(one, known, QString());
    listenTo(one);
    one.asking = 0;
    one.afterAsking.clear();
    heldBackForItsTwin(one, twin);
}

std::optional<OwnKvm> LocalWall::heldFor(const QString& id) const
{
    const QString twin = m_settings.remembered().kvmsHeldForATwin.value(id);
    if (twin.isEmpty() || twin == id) {
        return std::nullopt;
    }
    const auto there = std::ranges::find_if(kvms(), [&twin](const OwnKvm& other) { return other.id == twin; });
    if (there != kvms().end()) {
        return *there;
    }
    // One of the settings this version does not show (a later version's, kept as it stands, T34), whose hold the
    // settings keep with the certificate it was made for: held for it as for one of the wall, from the start on, and
    // known by that certificate alone (X1). It stands here with no family (standsForOneKeptAside), and nothing of its
    // entry.
    const QJsonArray& kept = m_settings.remembered().kvmsItDoesNotRead;
    if (std::ranges::none_of(
            kept, [&twin](const QJsonValue& entry) { return entry.toObject()["id"_L1].toString() == twin; })) {
        return std::nullopt;
    }
    OwnKvm standIn;
    standIn.id = twin;
    standIn.kind.clear();
    standIn.certificate = m_settings.remembered().kvmsHeldForATwinShown.value(id);
    standIn.knownByCertificate = !standIn.certificate.isEmpty();
    return standIn;
}

std::optional<OwnKvm> LocalWall::heldForOneKeptAside(const QString& id, const QByteArray& shown) const
{
    if (shown.isEmpty()) {
        return std::nullopt;
    }
    std::optional<OwnKvm> kept = heldFor(id);
    return kept && standsForOneKeptAside(*kept) && kept->knownByCertificate && kept->certificate == shown
               ? kept
               : std::nullopt;
}

void LocalWall::markWhatTheHoldWasShown(const QString& id, const QByteArray& shown)
{
    Remembered with = m_settings.remembered();
    if (shown.isEmpty() || !with.kvmsHeldForATwin.contains(id) || with.kvmsHeldForATwinShown.value(id) == shown) {
        return;
    }
    with.kvmsHeldForATwinShown.insert(id, shown);
    m_settings.note(with);
    // (Written soon, as a hold let go of: held for the older certificate a little longer on disk, no password goes
    // anywhere for that.)
    noteByItself(with.kvms, with.kvmCertificates);
}

void LocalWall::markHeldFor(const QString& id, const QString& twin, const QByteArray& shown)
{
    Remembered with = m_settings.remembered();
    if (with.kvmsHeldForATwin.value(id) == twin) {
        return;
    }
    if (twin.isEmpty()) {
        with.kvmsHeldForATwin.remove(id);
        with.kvmsHeldForATwinShown.remove(id);
    } else {
        with.kvmsHeldForATwin.insert(id, twin);
        with.kvmsHeldForATwinShown.insert(id, shown);
    }
    m_settings.note(with);
    // A new hold is written at once: it holds this run already, and is kept "from the start of the next run" (SPEC 8)
    // only once it is on disk. (Written soon, as what the wall notes by itself, a program killed within that while
    // started the next time knowing of no hold, its HTTPS showed nothing that time, and the password went the plain
    // way: the outside review of the wave 2 desktop, 6.3.) Where it cannot be written now, it stays noted, and goes
    // with the next writing. A hold let go of is written soon: held a little longer on disk, nothing goes anywhere.
    if (!twin.isEmpty() && m_settings.writeDown().ok()) {
        return;
    }
    // (Written soon, as what the wall notes by itself: one writing for as long as it stays so, not one per asking.)
    noteByItself(with.kvms, with.kvmCertificates);
}

std::optional<OwnKvm> LocalWall::anotherKnownBy(const QString& id, const QByteArray& shown) const
{
    return knownBy(kvms(), id, shown);
}

std::optional<OwnKvm> LocalWall::knownBy(const QList<OwnKvm>& among, const QString& id, const QByteArray& shown)
{
    if (shown.isEmpty()) {
        return std::nullopt;
    }
    OwnKvm showing;
    showing.knownByCertificate = true;
    showing.certificate = shown;
    // (A VNC server's too, whose certificate is no proof of a twin (sameCertificate): what shows it at a JetKVM's own
    // HTTPS is not that JetKVM, and its password does not go the plain way beside it.)
    const auto twin = std::ranges::find_if(among, [&id, &showing](const OwnKvm& other) {
        return other.id != id && (sameCertificate(other, showing) || certificateSaysSo(other, showing));
    });
    return twin == among.end() ? std::nullopt : std::optional<OwnKvm>(*twin);
}

base::Result<bool> LocalWall::followOntoHttps(const QString& id, const QUrl& from, const QUrl& at,
                                              const KvmProbe::Found& found)
{
    Held* one = held(id);
    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& kvm) { return kvm.id == id; });
    // Still where its driver spoke to it, and asked what it is: else nothing (moved meanwhile, or taken off).
    if (one == nullptr || known == kvms().end() || known->address != from.toString(QUrl::FullyEncoded) || !one->asked) {
        return false;
    }
    // Onto HTTPS at the same host, a JetKVM's answer there, and nowhere else (ontoHttps); and the HTTPS that
    // was offered, which is that of where it is now (an offer waits a turn of the loop: it may be of where it
    // was). The rest of the rules, the place and its twins among them, are alter's, with that one exception
    // for the password.
    const std::optional<OwnKvm> onto = ontoHttps(*known, found, m_paces.jetkvm.otherWay);
    if (!onto || onto->address != at.toString(QUrl::FullyEncoded)) {
        return false;
    }
    // What shows the certificate another KVM of the wall is known by is that one (it has the key to it): not
    // followed there, and this one may be reached at that one's place (an address handed out anew): said so. Also
    // where Windows trusts that certificate there, and this one would be known there by Windows' word (from the third
    // reading of the twins, L5).
    if (const std::optional<OwnKvm> twin = anotherKnownBy(id, found.shown)) {
        return sameDevice(*twin);
    }
    // Nor where it is held for a KVM of the settings this version does not show, and that one's certificate shows
    // there: its password would go to that one (X1).
    if (const std::optional<OwnKvm> kept = heldForOneKeptAside(id, found.shown)) {
        return heldBackFor(*kept);
    }
    // Not followed there by itself where a password kept for there would go along (alter): its card says so, and
    // nothing is tried again (the store read, the follow noted and taken back) while it is where it was, its secret
    // what it was (the eighth re-check of the outside review of 0.2.1, N3), and its HTTPS shows what it showed then
    // (the outside review of 0.3.0, part B, z2.5).
    const Held::HttpsNeedsItsPassword asItIs{known->address, onto->address, one->secretWrites, onto->knownByCertificate,
                                             onto->certificate};
    if (one->httpsNeedsItsPassword == asItIs) {
        return false;
    }
    // Said in its details until whoever sits here has seen it, also after a start: noted here, and written
    // with the move itself (which writes all that is remembered), or not at all.
    Remembered marked = m_settings.remembered();
    marked.kvmsFollowedOntoHttps.insert(id, onto->address);
    m_settings.note(marked);
    const base::Result<void> taken = alter(id, *onto, std::nullopt, "Following this device onto HTTPS", false, found);
    if (!taken) {
        Remembered unmarked = m_settings.remembered();
        unmarked.kvmsFollowedOntoHttps.remove(id);
        m_settings.note(unmarked);
        if (Held* still = held(id); still != nullptr && taken.error().code == passwordNeeded().code) {
            still->httpsNeedsItsPassword = asItIs;
            // (Its details say another thing from here on: whoever shows the wall asks for it anew, a turn later.)
            later([this] { emit changed(); });
        }
        return false;
    }
    if (Held* still = held(id)) {
        still->httpsNeedsItsPassword.reset();
    }
    return true;
}

void LocalWall::heldBackForItsTwin(Held& one, const OwnKvm& twin)
{
    one.asked = false;
    one.heldBackByTwin = true;
    one.waitsToBeAsked = false;
    // (Kept with it, and which one it is held for, for the next start: from the third reading of the twins, L2.)
    markHeldFor(one.id, twin.id, twin.certificate);
    base::Error why = heldBackFor(twin);
    if (saysAnother(one.saidWhenAsked, why)) {
        noteThatOneCameToSomething();
    }
    one.saidWhenAsked = std::move(why);
    ++one.askedInVain;
    const qint64 rest = qint64{m_paces.kvmd.holdMs} << std::min(one.askedInVain - 1, 10);
    one.askAgainAt = m_clock.elapsed() + std::min<qint64>(m_paces.kvmd.longestHoldMs, rest);
}

void LocalWall::noteThatOneCameToSomething()
{
    // Said a short while after the first, for all that have come to something by then. (And
    // never from inside whatever brought it about: a driver is in the middle of ending a look,
    // or an asking has only just been taken in.)
    if (!m_saySoon.isActive()) {
        m_saySoon.start(std::max(0, m_own.saidAfterMs));
    }
}

void LocalWall::keepCertificate(const QString& id, const QByteArray& der)
{
    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& one) { return one.id == id; });
    if (known == kvms().end() || !known->knownByCertificate ||
        !(known->address.startsWith("https://"_L1) || known->address.startsWith("vncs://"_L1)) ||
        m_settings.remembered().kvmCertificates.contains(id)) {
        return;
    }
    // Never another than the one the KVM is known by, as it is known now: what a driver was
    // shown a moment ago may be the certificate of the KVM as it was. And only what a file of
    // the wall would hold: one that is too long for a file, or none to Windows, is not kept,
    // and whoever writes the wall to a file is told that only its fingerprint is known.
    const std::optional<exchange::KeptCertificate> kept = exchange::certificateOf(der);
    if (!kept || kept->sha256 != known->certificate) {
        return;
    }
    const QList<OwnKvm> asTheyAre = kvms();
    QHash<QString, QString> certificates = m_settings.remembered().kvmCertificates;
    certificates.insert(id, kept->pem);
    // Noted, and written down with what else the wall notes by itself. (Where the program ends
    // before that, or it cannot be written, the first line of the KVM's next driver brings the
    // certificate again.)
    noteByItself(asTheyAre, certificates);
}

template <typename Answer>
std::function<void(base::Result<Answer>)> LocalWall::owedBy(Held& one, std::function<void(base::Result<Answer>)> done)
{
    // Under a number that no other asking has, of whichever driver: a driver that takes the
    // place of this one owes nothing of what this one was asked.
    const quint64 number = ++m_asked;
    const auto tell = std::make_shared<std::function<void(base::Result<Answer>)>>(std::move(done));
    one.owed.insert(number, [tell](const base::Error& why) { (*tell)(why); });
    // (A driver that was let go is there for a turn of the loop longer, and so may be longer
    // than the wall.)
    return [wall = QPointer<LocalWall>(this), id = one.id, number, tell](base::Result<Answer> answer) {
        Held* still = wall != nullptr ? wall->held(id) : nullptr;
        if (still != nullptr && still->owed.remove(number)) {
            (*tell)(std::move(answer));
        }
    };
}

// (And for the answers of its KVMs' virtual media, which local_wall_media.cpp owes.)
template std::function<void(base::Result<MediaList>)>
LocalWall::owedBy<MediaList>(Held& one, std::function<void(base::Result<MediaList>)> done);
template std::function<void(base::Result<MediaDone>)>
LocalWall::owedBy<MediaDone>(Held& one, std::function<void(base::Result<MediaDone>)> done);
template std::function<void(base::Result<MediaUploaded>)>
LocalWall::owedBy<MediaUploaded>(Held& one, std::function<void(base::Result<MediaUploaded>)> done);

void LocalWall::endItsSession(OwnDevice* was) const
{
    auto* const kvmd = qobject_cast<KvmdDevice*>(was);
    const bool shared = kvmd == nullptr || std::ranges::any_of(m_held, [kvmd](const Held& one) {
                            const auto* other = qobject_cast<const KvmdDevice*>(one.device.get());
                            return other != nullptr && other != kvmd && kvmd->sharesItsSessionWith(*other);
                        });
    if (!shared) {
        kvmd->forgetTheSession();
    }
}

void LocalWall::letGo(Held& one, const base::Error& why)
{
    // Its driver a turn of the loop later: something of it may be in the middle of its work, and
    // an answer of it may be on its way already. What it was asked is owed by nobody from here
    // on, so that answer is nobody's; and those who asked are told by the wall, later, as
    // everything is answered.
    const auto owed = std::exchange(one.owed, {});
    // What a look of it that ends before it is gone finds is no word to leave for the driver that comes after it, which
    // has its own looks (KvmdKept: the sixth re-check of the outside review of 0.2.1, w2.3), but for one thing: that
    // the KVM shows several inputs, which a look that ends late may be the first to see, and which is told to the
    // driver that comes after it and to the next start (the seventh re-check of the outside review of 0.2.1, x2.3).
    if (auto* kvmd = qobject_cast<KvmdDevice*>(one.device.get())) {
        kvmd->retire();
    }
    one.device.release()->deleteLater();
    // A look the wall's line began at this driver goes with it, and the KVM is not in the line any
    // more: the next asking looks at the driver it has from now on, at once. Whoever waited for
    // that look is told a turn of the loop later, as everything is answered (the review of
    // fdbfe378, L1). One that waits in the line for its turn stays there: its turn looks at the
    // driver it has then.
    if (m_looksWaited.contains(one.id) && !m_looksDue.contains(one.id)) {
        const QList<std::function<void(bool)>> waiting = m_looksWaited.take(one.id).waiting;
        later([waiting] {
            for (const std::function<void(bool)>& tell : waiting) {
                tell(false);
            }
        });
    }
    for (const auto& tell : owed) {
        later([tell = std::function<void(const base::Error&)>(tell), why = base::Error(why)] { tell(why); });
    }
    // Whoever has the KVM live is told the same, a turn later as those above. Keyboard and
    // mouse are let go here and now, while their line can still say so.
    if (one.live != nullptr) {
        one.live->end(why);
        one.live.release()->deleteLater();
    }
}

base::Result<void> LocalWall::remember(const QList<OwnKvm>& kvms, const char* what)
{
    const QHash<QString, QString> certificates = m_settings.remembered().kvmCertificates;
    const QSet<QString> marks = m_settings.remembered().kvmPasswordsKept;
    return remember(kvms, certificates, marks, what);
}

base::Result<void> LocalWall::remember(const QList<OwnKvm>& kvms, const QHash<QString, QString>& certificates,
                                       const QSet<QString>& marks, const char* what, bool prune)
{
    const Remembered before = m_settings.remembered();
    Remembered after = before;
    after.kvms = kvms;
    after.kvmCertificates = certificates;
    after.kvmPasswordsKept = marks;
    // A hold for a twin goes with the KVM it was of (taken off, or no longer a JetKVM over plain HTTP: moved onto
    // HTTPS). The one it was held for taken off, it goes over to another KVM of the wall still known by the
    // certificate the hold was made for (two kept both under one certificate: a PiKVM and its own VNC server, two
    // displays behind one TLS proxy; outside review 2, 4.3), as a look anew would find that one behind its HTTPS; and
    // it goes only where none is: then no KVM of the wall is known by that certificate any more, and a look anew would
    // find no twin either. That certificate is the hold's own (Remembered::kvmsHeldForATwinShown), never the one the
    // KVM it was held for is known by as it is taken off: a card renewed meanwhile had it go where another card was
    // still known by the one shown (the outside review of 0.2.1, 2.3). As the file keeps it (settings.cpp).
    const auto ofTheList = [&kvms](const QString& id) -> const OwnKvm* {
        const auto there = std::ranges::find_if(kvms, [&id](const OwnKvm& kvm) { return kvm.id == id; });
        return there == kvms.end() ? nullptr : &*there;
    };
    // (Held for a KVM of the settings this build does not read, kept as it stands: that one is neither taken off nor
    // changed by this build, and the hold stays as it is, T34.)
    const auto keptAsItStands = [&after](const QString& id) {
        return std::ranges::any_of(after.kvmsItDoesNotRead,
                                   [&id](const QJsonValue& one) { return one.toObject()["id"_L1].toString() == id; });
    };
    for (auto held = after.kvmsHeldForATwin.begin(); held != after.kvmsHeldForATwin.end();) {
        const OwnKvm* kvm = ofTheList(held.key());
        if (kvm == nullptr || kvm->kind != "jetkvm"_L1 || !kvm->address.startsWith("http://"_L1) ||
            held.value() == held.key()) {
            after.kvmsHeldForATwinShown.remove(held.key());
            held = after.kvmsHeldForATwin.erase(held);
            continue;
        }
        if (ofTheList(held.value()) == nullptr && !keptAsItStands(held.value())) {
            const std::optional<OwnKvm> still =
                knownBy(kvms, held.key(), after.kvmsHeldForATwinShown.value(held.key()));
            if (!still) {
                after.kvmsHeldForATwinShown.remove(held.key());
                held = after.kvmsHeldForATwin.erase(held);
                continue;
            }
            held.value() = still->id;
        }
        ++held;
    }
    for (auto shown = after.kvmsHeldForATwinShown.begin(); shown != after.kvmsHeldForATwinShown.end();) {
        shown =
            after.kvmsHeldForATwin.contains(shown.key()) ? std::next(shown) : after.kvmsHeldForATwinShown.erase(shown);
    }
    // (Counted before anything hears of the list: a change that is not written after all makes what was opened for that
    // KVM go once, the strict side.)
    countServerChanges(before.kvms, kvms);
    if (const base::Result<void> written = m_settings.remember(after); !written) {
        // What is remembered changes even when the writing fails: so it is changed back, and
        // the wall is what the file still says.
        static_cast<void>(m_settings.remember(before));
        return notSaved(what, written.error());
    }
    if (prune) {
        pruneSetupOverrides();
    }
    return {};
}

void LocalWall::pruneSetupOverrides()
{
    // What stood for a server on no card any more of a start into BIOS setup, its doubt over, goes as the list changes
    // (SetupOverrides::prune): before 0.2.0 it stayed in its file for good. By the list the settings hold now, and only
    // where the start read theirs whole: a wall that began as new because its settings could not be read says nothing
    // of which servers are on no card (outside review of the prune, M2). Never one marked queued (round 2, M1).
    static_cast<void>(
        (m_paces.redfish.overrides ? *m_paces.redfish.overrides : SetupOverrides::program()).prune(m_settings));
}

void LocalWall::askWall(std::function<void(base::Result<Wall>)> done)
{
    Wall wall;
    wall.everySeconds = m_settings.remembered().wallPictureEveryMs > 0
                            ? m_settings.remembered().wallPictureEveryMs / 1000.0
                            : everySeconds;
    for (const OwnKvm& kvm : kvms()) {
        Machine machine;
        machine.id = kvm.id;
        machine.host = hostOf(kvm);
        machine.name = kvm.name.isEmpty() ? machine.host : kvm.name;
        machine.kind = kvm.kind;
        // (A server's controller hands out no picture of its screen here: its card shows how it is. Its screen comes
        // in M7 part 3d. Nor does a PC's Intel AMT engine, as the web's says none: its status says whether its screen
        // can be had, hasScreen, and its view which of its three ways, as the web's amt_view.)
        machine.hasPicture = kvm.kind != "redfish"_L1 && kvm.kind != "amt"_L1;
        machine.amtView = kvm.kind == "amt"_L1 ? kvm.amtView : QString();
        machine.group = kvm.group;
        // (A VNC server's address is no web page: it has none to open, as the web shows one only where it was typed.
        // Outside review M4.)
        machine.page = kvm.kind == "vnc"_L1 ? QUrl() : QUrl(kvm.address);
        // (In the clear by the one rule for it, which the bar and its row in the settings say it by too.)
        machine.plain = kvm.isInTheClear();
        machine.own = true;
        machine.ownMark = markOf(kvm);
        machine.noSignalMinutes = kvm.noSignalMinutes;
        machine.unchangedMinutes = kvm.unchangedMinutes;
        machine.openIn = kvm.openIn;
        if (followedOntoHttps(kvm.id)) {
            machine.note =
                kvm.knownByCertificate
                    ? words("Over HTTPS now, known by its certificate %1").arg(kvm::fingerprint(kvm.certificate))
                    : words("Over HTTPS now, on Windows' word for its certificate");
        }
        // (Its HTTPS not followed for want of its password typed, for as long as that stands: N3.)
        if (const Held* one = held(kvm.id); one != nullptr && one->httpsNeedsItsPassword &&
                                            one->httpsNeedsItsPassword->from == kvm.address &&
                                            one->httpsNeedsItsPassword->secretWrites == one->secretWrites) {
            machine.note = words("It answers over HTTPS too (%1), and was not moved there by itself: a password kept "
                                 "from before for there would go with it. Type its password to move it.")
                               .arg(one->httpsNeedsItsPassword->at);
        }
        wall.machines.append(machine);
    }
    // Each of them can be had live (openLive), which a wall says by the form it speaks: the one
    // this program has.
    wall.liveForm = spokenLiveForm;
    later([done = std::move(done), wall = std::move(wall)] { done(wall); });
}

void LocalWall::askStatus(std::function<void(base::Result<QHash<QString, Status>>)> done)
{
    askStatusOf(std::nullopt, std::move(done));
}

void LocalWall::askStatusAt(const QStringList& machines, std::function<void(base::Result<QHash<QString, Status>>)> done)
{
    askStatusOf(machines, std::move(done));
}

void LocalWall::askStatusOf(const std::optional<QStringList>& only,
                            std::function<void(base::Result<QHash<QString, Status>>)> done)
{
    // `only`: a look at these KVMs alone, however fresh what is known of them, and at nothing else of the wall; the
    // answer is how every KVM is as last known all the same (the review of the 0.2.1 round, L2: keyboard and mouse held
    // on a KVM with several inputs ask which it shows every second, which looked at every stale KVM of the wall).
    // A KVM whose state is no longer fresh is looked at, and the answer waits for those looks.
    // (Answered at once, an asking told what the look before it had found: a new KVM was
    // "connecting" until the wall asked again, seconds later, and every change came that late.)
    // For a moment and no longer: a KVM that is slow or away is told as it was last known, and
    // nobody waits for it beyond that.
    struct Waiting {
        std::function<void(base::Result<QHash<QString, Status>>)> done;
        int looks = 0;
        bool over = false;
        // The KVMs looked at for it, and those of them whose switch was read by the answer.
        QSet<QString> looked;
        QSet<QString> read;
    };
    const auto waiting = std::make_shared<Waiting>();
    waiting->done = std::move(done);
    // What is known of each by then, of the KVMs that are the wall's by then. Once: whichever
    // comes first, the last of the looks or the limit. (A driver that was let go is there for a
    // turn of the loop longer than its wall may be.) Each says whether the input it shows was read for this answer: not
    // where its look's switch had not answered by then, nor where it was not looked at and what is known of it is no
    // longer fresh (Status::inputNotRead; the review of the 0.2.1 re-check's fixes, M2: a look that ended at its
    // patience with the input known before held keyboard and mouse on it for ever).
    const auto answer = [wall = QPointer<LocalWall>(this), waiting] {
        if (wall == nullptr || std::exchange(waiting->over, true)) {
            return;
        }
        QHash<QString, Status> all;
        for (const Held& one : wall->m_held) {
            Status row = one.asked ? one.device->status() : wall->howItIsUnasked(one);
            row.inputNotRead = waiting->looked.contains(one.id) ? !waiting->read.contains(one.id)
                                                                : !one.asked || one.device->isStale();
            all.insert(one.id, row);
        }
        waiting->done(all);
    };
    QStringList stale;
    if (only) {
        // (One that was not asked yet what it is has no driver to look with: it is asked that by the wall's own turns.)
        for (const QString& id : *only) {
            if (const Held* one = held(id); one != nullptr && one->asked && !stale.contains(id)) {
                m_lookAgain.insert(id); // (once, as its look begins)
                stale.append(id);
            }
        }
    } else {
        // Those that were not asked yet what they are, are asked that first, with nothing that says
        // who asks, and their drivers not at all: a few at a time, and the others when their turn
        // comes (askThoseThatWait).
        for (Held& one : m_held) {
            one.waitsToBeAsked = !one.asked && one.asking == 0;
        }
        askThoseThatWait();
        for (Held& one : m_held) {
            if (!one.asked) {
                // The answer waits for an asking that is under way and holds a place, as it waits
                // for a look: such a one may well end within the moment. And where the KVM has
                // answered as one, for the first look of the driver it has from then on, which has
                // its password. Not for one whose asking is not due yet, or waits its turn, or has
                // gone on without its place (what is off does, for seconds): that one is told as
                // it was last known, and the wall says by itself when it has come to something.
                if (one.asking == 0 || !m_inAPlace.contains(one.asking)) {
                    continue;
                }
                ++waiting->looks;
                waiting->looked.insert(one.id);
                one.afterAsking.append([wall = QPointer<LocalWall>(this), id = one.id, waiting, answer,
                                        patience = m_paces.kvmd.lookPatienceMs] {
                    Held* now = wall != nullptr ? wall->held(id) : nullptr;
                    const auto over = [waiting, answer, id](bool read) {
                        if (read) {
                            waiting->read.insert(id);
                        }
                        if (--waiting->looks == 0) {
                            answer();
                        }
                    };
                    if (now == nullptr || !now->asked) {
                        over(false);
                        return;
                    }
                    now->device->look();
                    emit wall->looking(id);
                    now->device->afterLook(patience, [over](bool stillLooking) { over(!stillLooking); });
                });
                continue;
            }
            // (And one that askStatusAt marked to be looked at however fresh, whose look has not begun.)
            if (m_lookAgain.contains(one.id) || one.device->isStale()) {
                stale.append(one.id);
            }
        }
    }
    // Those whose state is no longer fresh are looked at a few in a turn of the loop, in the wall's order, and the
    // answer waits for every one of them (lookInTurns).
    waiting->looks += static_cast<int>(stale.size());
    for (const QString& id : std::as_const(stale)) {
        waiting->looked.insert(id);
    }
    lookInTurns(stale, [waiting, answer](const QString& machine, bool read) {
        if (read) {
            waiting->read.insert(machine);
        }
        if (--waiting->looks == 0) {
            answer();
        }
    });
    if (waiting->looks == 0) {
        later(answer);
        return;
    }
    // The limit is kept here too: a driver that is let go meanwhile says nothing of its look.
    QTimer::singleShot(m_paces.kvmd.lookPatienceMs, this, answer);
}

void LocalWall::lookInTurns(const QStringList& machines,
                            const std::function<void(const QString& machine, bool read)>& overOne)
{
    // One line for the whole wall, whoever asked: a KVM that waits in it, or whose look from it is under way, is not
    // put in it again, and whoever asks now waits for that look as well; one asked for anew joins the end. So however
    // the askings come, no more than a few looks begin in a frame.
    for (const QString& machine : machines) {
        std::function<void(bool)> over = [overOne, machine](bool read) { overOne(machine, read); };
        const auto there = m_looksWaited.find(machine);
        if (there == m_looksWaited.end()) {
            m_looksDue.append(machine);
            m_looksWaited.insert(machine, LookDue{++m_looksSerial, {std::move(over)}});
        } else {
            there->waiting.append(std::move(over));
        }
    }
    if (!m_looksTurn.isActive()) {
        beginDueLooks();
    }
}

void LocalWall::beginDueLooks()
{
    // A frame after the few before, by the wall's own clock: a timer of Windows' came 3 to 6 ms early at times, also a
    // precise one, and an asking that finds the line empty a moment after its last few began waits for the rest.
    const int frameMs = std::max(0, m_own.looksEveryMs);
    const int sinceMs = static_cast<int>(std::min<qint64>(m_clock.elapsed() - m_lastLooksAt, frameMs));
    if (sinceMs < frameMs) {
        m_looksTurn.start(frameMs - sinceMs);
        return;
    }
    m_lastLooksAt = m_clock.elapsed();
    // So many now, the first in the line, and the next so many a frame later: each look begins on this thread, and its
    // answer is taken there (Own::looksInATurn says what that cost all at once).
    const qsizetype now = std::min<qsizetype>(m_looksDue.size(), std::max(1, m_own.looksInATurn));
    for (qsizetype at = 0; at < now; ++at) {
        const QString machine = m_looksDue.takeFirst();
        // Whoever waits for its look is told when it is over, or when its patience is: all who waited by then, once.
        // (By its number: what waits for a later look of the same KVM is that one's.)
        // (With whether its switch was read by then: Status::inputNotRead.)
        const auto over = [wall = QPointer<LocalWall>(this), machine,
                           serial = m_looksWaited.value(machine).serial](bool read) {
            if (wall == nullptr) {
                return;
            }
            const auto due = wall->m_looksWaited.constFind(machine);
            if (due == wall->m_looksWaited.constEnd() || due->serial != serial) {
                return;
            }
            const QList<std::function<void(bool)>> waiting = wall->m_looksWaited.take(machine).waiting;
            for (const std::function<void(bool)>& one : waiting) {
                one(read);
            }
        };
        Held* one = held(machine);
        // Taken off the wall before its turn came, or its driver replaced by one that was not asked yet what it is:
        // nothing is begun, and nobody waits for it (told a turn of the loop later: never from inside an asking). One
        // that a look of another asking found as it is meanwhile is not looked at again, unless it is to be
        // (askStatusAt): what that look read is fresh.
        const bool again = m_lookAgain.remove(machine);
        if (one == nullptr || !one->asked || (!again && !one->device->isStale())) {
            const bool fresh = one != nullptr && one->asked;
            later([over, fresh] { over(fresh); });
            continue;
        }
        // (Said as it begins, before the look itself: whoever times the turns times them from their beginning, and not
        // from the end of each look's first steps on this thread.)
        emit looking(machine);
        if (again) {
            // Asked about alone (askStatusAt: keyboard and mouse held on it, which input it shows asked about every
            // second): over once its switch has said that, however long the rest of its look takes (the outside
            // re-check of 0.2.1, n2.3: a slow /api/info held the answer, and keys held for the input shown before
            // with it).
            one->device->lookAtItsInput(m_paces.kvmd.lookPatienceMs, over);
        } else {
            one->device->look();
            one->device->afterLook(m_paces.kvmd.lookPatienceMs, [over](bool stillLooking) { over(!stillLooking); });
        }
        // (Also where its driver is let go meanwhile, which then says nothing of its look: the line does not keep it.)
        QTimer::singleShot(m_paces.kvmd.lookPatienceMs, this, [over] { over(false); });
    }
    if (!m_looksDue.isEmpty()) {
        m_looksTurn.start(frameMs);
    }
}

void LocalWall::askSnapshot(const QString& machine, int width, double /*mayBeOldSeconds*/, const QString& /*target*/,
                            std::function<void(base::Result<Snapshot>)> done)
{
    // (How old a picture may be is for a place that many look at through one program. Here one
    // wall asks, at its own pace.)
    if (Held* one = held(machine)) {
        if (!one->asked) {
            later([done = std::move(done), why = whyNothingYet(*one)] { done(why); });
            return;
        }
        // (And shown to its screen watches, as it is handed out.)
        one->device->askSnapshot(
            width, owedBy<Snapshot>(*one, [wall = QPointer<LocalWall>(this), machine,
                                           done = std::move(done)](const base::Result<Snapshot>& picture) {
                if (picture && wall != nullptr) {
                    wall->m_screens.saw(machine, picture.value().picture, picture.value().signal);
                }
                done(picture);
            }));
        return;
    }
    later([done = std::move(done)] { done(unknown()); });
}

QList<ScreenWatch::Watched> LocalWall::watchedScreens() const
{
    QList<ScreenWatch::Watched> watched;
    for (const OwnKvm& kvm : kvms()) {
        // (A server's controller hands out no picture of a KVM's here: its card shows how it is.)
        if ((kvm.noSignalMinutes <= 0 && kvm.unchangedMinutes <= 0) || kvm.kind == "redfish"_L1) {
            continue;
        }
        const auto one = std::ranges::find_if(m_held, [&kvm](const Held& held) { return held.id == kvm.id; });
        QString state;
        if (one != m_held.end() && one->asked && one->device != nullptr) {
            state = one->device->status().state;
        }
        watched.append({kvm.id, state, kvm.noSignalMinutes, kvm.unchangedMinutes});
    }
    return watched;
}

void LocalWall::act(const QString& machine, const Action& what, std::function<void(base::Result<Done>)> done)
{
    Held* one = held(machine);
    if (one == nullptr) {
        later([done = std::move(done)] { done(unknown()); });
        return;
    }
    // Held to the KVM its question was shown for (Action::ownMark), at the moment it would go: where an edit has made
    // it another since (another address, user or certificate, and so another driver), nothing goes, however soon after
    // the edit, before the windows have heard of it (the outside review of 0.2.1). (Asked without one: as before.)
    if (const auto kvm = std::ranges::find_if(kvms(), [&machine](const OwnKvm& known) { return known.id == machine; });
        !what.ownMark.isEmpty() && (kvm == kvms().end() || markOf(*kvm) != what.ownMark)) {
        later([done = std::move(done)] { done(base::Error{notWhereItWas, notWhereItWasSaid}); });
        return;
    }
    // Keys or a text for one computer of several go only to a driver that asks its KVM which is on screen right before
    // them (a kvmd's): of any other family nothing is sent, as the web refuses them where its driver cannot (server.py,
    // `reads_input`). (Only a kvmd's status lists inputs here: core::aimed names none for another.)
    if (what.input && sendsKeys(what)) {
        const auto kvm = std::ranges::find_if(kvms(), [&machine](const OwnKvm& known) { return known.id == machine; });
        if (kvm == kvms().end() || kvm->kind != "kvmd"_L1) {
            later([done = std::move(done)] {
                done(base::Error{"input_changed",
                                 "qKVM could not tell which computer it shows now (it has no inputs to "
                                 "choose from), and keys and text go to the one on screen. Nothing "
                                 "was sent: look at it again."});
            });
            return;
        }
    }
    if (!one->asked) {
        // Nothing is done to what was never asked what it is: nothing is sent to it at all.
        later([done = std::move(done)] { done(notAskedYet()); });
        return;
    }
    // A saved action of this wall: the action as it is now, where that is still the state
    // whoever runs it looked at. Nothing of the store is read for that.
    std::optional<OwnAction> saved;
    if (what.kind == "custom"_L1) {
        base::Result<OwnAction> asItIs = m_actions.asLookedAt(what.savedId, what.savedChanged);
        if (!asItIs) {
            later([done = std::move(done), refusal = asItIs.error()] { done(refusal); });
            return;
        }
        saved = std::move(asItIs).value();
    }
    if (one->busy) {
        const auto kvm = std::ranges::find_if(kvms(), [&machine](const OwnKvm& known) { return known.id == machine; });
        const QString called = kvm == kvms().end() ? words("this device") : calledInASentence(*kvm);
        later([done = std::move(done), refusal = busyWith(called)] { done(refusal); });
        return;
    }
    // What a saved action is to the KVM's driver: its keys pressed, or its text typed. The text
    // is read from the store here, for this run and only now that the run goes out; and what
    // was made of it here is written over when this function is left, by when the driver has
    // taken what it sends.
    std::optional<OwnActions::ForOneRun> asSaved;
    if (saved) {
        base::Result<OwnActions::ForOneRun> made = m_actions.forOneRun(*saved);
        if (!made) {
            later([done = std::move(done), refusal = made.error()] { done(refusal); });
            return;
        }
        asSaved.emplace(std::move(made).value());
        asSaved->forInput(what.input, what.inputName);
    }
    one->busy = true;
    // Answered once, whatever replaces its driver or lets it go meanwhile (a KVM held back for its twin, the
    // program's end): owed by that driver, so the wall tells why where the driver is gone first, and what the
    // driver says after that reaches nobody. And the KVM is busy no longer than that (from the reading of 2g/2h,
    // M2: a "Show here" that its driver's going never answered left the KVM busy until the program ended).
    one->device->act(asSaved ? asSaved->action() : what,
                     owedBy<Done>(*one, [wall = QPointer<LocalWall>(this), machine,
                                         done = std::move(done)](base::Result<Done> result) {
                         // (Looked up anew: the list may have changed while the KVM was at it.)
                         if (Held* still = wall != nullptr ? wall->held(machine) : nullptr) {
                             still->busy = false;
                         }
                         done(std::move(result));
                     }));
}

bool LocalWall::mayHaveBeenDone(const QString& machine, const base::Error& error) const
{
    // Its family's word. Of a machine that is not on the wall (taken off meanwhile, or never there)
    // the family is not known: then the word of every family the program speaks to, yes where any
    // of them says yes (a KVM is not taken off while something is done to it, so what such a one
    // is told is a refusal from before anything went out, in the wall's own words, which no family
    // calls "may have been done").
    const auto known = std::ranges::find_if(kvms(), [&machine](const OwnKvm& one) { return one.id == machine; });
    if (known == kvms().end()) {
        return KvmdDevice::mayHaveBeenDone(error) || JetKvmDevice::mayHaveBeenDone(error) ||
               RedfishDevice::mayHaveBeenDone(error) || VncDevice::mayHaveBeenDone(error) ||
               ProxmoxDevice::mayHaveBeenDone(error) || AmtDevice::mayHaveBeenDone(error);
    }
    if (known->kind == "amt"_L1) {
        return AmtDevice::mayHaveBeenDone(error);
    }
    if (known->kind == "redfish"_L1) {
        return RedfishDevice::mayHaveBeenDone(error);
    }
    if (known->kind == "vnc"_L1) {
        return VncDevice::mayHaveBeenDone(error);
    }
    if (known->kind == "proxmox"_L1) {
        return ProxmoxDevice::mayHaveBeenDone(error);
    }
    return known->kind == "jetkvm"_L1 ? JetKvmDevice::mayHaveBeenDone(error) : KvmdDevice::mayHaveBeenDone(error);
}

void LocalWall::askSavedActions(std::function<void(base::Result<QList<SavedAction>>)> done)
{
    // (As they are when the answer is handed over: a change that came in between is in it.)
    later([this, done = std::move(done)] { done(m_actions.handedOut()); });
}

void LocalWall::askWakeTargets(const QString& machine, const QString& /*target*/,
                               std::function<void(base::Result<QList<WakeTarget>>)> done)
{
    if (Held* one = held(machine)) {
        if (!one->asked) {
            later([done = std::move(done)] { done(notAskedYet()); });
            return;
        }
        one->device->askWakeTargets(owedBy<QList<WakeTarget>>(*one, std::move(done)));
        return;
    }
    later([done = std::move(done)] { done(unknown()); });
}

void LocalWall::askConsole(const QString& /*machine*/, const QString& /*target*/,
                           std::function<void(base::Result<QUrl>)> done)
{
    // (Whichever KVM it is: no driver of this PC's has such a pass made out.)
    later([done = std::move(done)] {
        done(base::Error{"no_console", "This device does not hand out a way into its console"});
    });
}

void LocalWall::arrange(const QStringList& machines, std::function<void(base::Result<QStringList>)> done)
{
    // Those named first, as named and each once; the rest after them as they stood; a name that
    // is nobody's is passed over.
    QList<OwnKvm> ordered;
    QSet<QString> placed;
    for (const QString& id : machines) {
        const auto kvm = std::ranges::find_if(kvms(), [&id](const OwnKvm& known) { return known.id == id; });
        if (kvm != kvms().end() && !placed.contains(id)) {
            placed.insert(id);
            ordered.append(*kvm);
        }
    }
    for (const OwnKvm& kvm : kvms()) {
        if (!placed.contains(kvm.id)) {
            ordered.append(kvm);
        }
    }
    if (const base::Result<void> kept = remember(ordered, "The order"); !kept) {
        later([done = std::move(done), error = kept.error()] { done(error); });
        return;
    }
    QStringList order;
    for (const OwnKvm& kvm : std::as_const(ordered)) {
        order.append(kvm.id);
    }
    emit changed();
    later([done = std::move(done), order = std::move(order)] { done(order); });
}

void LocalWall::openLive(const QString& machine, const QString& /*target*/, Live::Need need,
                         std::function<void(base::Result<std::unique_ptr<Live>>)> done)
{
    // Handed over a turn later, as everything is answered, from the KVM as it is on the wall then: one that was taken
    // off meanwhile is not there. And one whose driver was replaced meanwhile (an edit between this call and its turn:
    // another address, user or certificate, so another driver, or another guest) is no more the KVM it was asked for,
    // and is not opened: its replacement is not had live for a window that asked for what stood there before (the
    // second re-check of the outside review of 0.2.1, n2.8). It is held to what it was when this was asked (a wall that
    // names no machine has no use for the `target` of a window: it is empty here).
    const auto before = std::ranges::find_if(kvms(), [&machine](const OwnKvm& known) { return known.id == machine; });
    const QString asked = before != kvms().end() ? markOf(*before) : QString();
    later([this, machine, asked, need, done = std::move(done)] {
        Held* one = held(machine);
        if (one == nullptr) {
            done(unknown());
            return;
        }
        if (const auto kvm =
                std::ranges::find_if(kvms(), [&machine](const OwnKvm& known) { return known.id == machine; });
            kvm == kvms().end() || (!asked.isEmpty() && markOf(*kvm) != asked)) {
            done(base::Error{notWhereItWas, notWhereItWasSaid});
            return;
        }
        if (!one->asked) {
            done(whyNothingYet(*one));
            return;
        }
        // One for each driver, made when it is first asked for, and shared by all who ask.
        if (one->live == nullptr) {
            one->live = one->device->makeLive();
        }
        done(one->live->open(need));
    });
}

base::Result<QString> LocalWall::add(OwnKvm kvm, const QString& password)
{
    if (m_ended) {
        return stopped();
    }
    if (kvms().size() + m_settings.remembered().kvmsItDoesNotRead.size() >= Remembered::mostKvms) {
        return base::Error{"too_many", "This wall is full."};
    }
    // (Only of a family this build speaks to: one of another would be written and not read back.)
    if (!OwnKvm::namesAFamily(kvm.kind)) {
        return base::Error{"invalid", "This program does not speak to that family of device itself."};
    }
    if (const std::optional<base::Error> refusal = notAnAddressOf(kvm)) {
        return *refusal;
    }
    const bool there = std::ranges::any_of(kvms(), [&kvm](const OwnKvm& known) { return atOnePlace(known, kvm); });
    if (there) {
        return onTheWall();
    }
    if (keptAt(kvm)) {
        return keptThere();
    }
    // What its password is saved for. None is kept for a KVM that is to be known by what is no
    // certificate: it could never be used.
    const std::optional<QByteArray> lines = savedFor(kvm);
    if (!lines) {
        return certificateNotRead();
    }
    base::Result<QString> drawn = newId(kvms(), m_settings.remembered().kvmsItDoesNotRead, m_secrets);
    if (!drawn) {
        return notSaved("The new device", drawn.error());
    }
    kvm.id = drawn.value();
    // Whoever adds a KVM here has asked what answers at its address, and signed in once: it is
    // one that was asked, in this run. That is kept for the next only of a KVM over HTTPS.
    kvm.askedWhatItIs = keepsThatItWasAsked(kvm);
    // (No driver of it replaced a boot order yet: that is the wall's own to note.)
    kvm.bootOrderWas.reset();
    // The password first: a KVM on the wall without one is a KVM that cannot be signed in to. (What
    // it is kept as is written over when this is left: KeptAs.)
    const KeptAs secret(*lines, password);
    if (const base::Result<void> kept = m_secrets.keep(secretOf(kvm.id), secret.bytes()); !kept) {
        return notSaved("The new device", kept.error());
    }
    QList<OwnKvm> with = kvms();
    with.append(kvm);
    // And beside it the mark that a password is kept for it, in the same writing: one that was
    // given empty is none.
    const QHash<QString, QString> certificates = m_settings.remembered().kvmCertificates;
    QSet<QString> marks = m_settings.remembered().kvmPasswordsKept;
    if (password.isEmpty()) {
        marks.remove(kvm.id);
    } else {
        marks.insert(kvm.id);
    }
    if (const base::Result<void> kept = remember(with, certificates, marks, "The new device"); !kept) {
        m_secrets.forget(secretOf(kvm.id));
        return kept.error();
    }
    hold(kvm, true, password);
    emit changed();
    return kvm.id;
}

bool LocalWall::atOnePlace(const OwnKvm& one, const OwnKvm& other)
{
    return atOnePlace(placeOf(one), placeOf(other));
}

QList<OwnKvm> LocalWall::keptAside() const
{
    QList<OwnKvm> all;
    for (const auto& kept : m_settings.remembered().kvmsItDoesNotRead) {
        const QJsonObject entry = kept.toObject();
        OwnKvm kvm;
        kvm.id = entry["id"_L1].toString();
        kvm.address = entry["address"_L1].toString();
        // Its family, as it says it; and of a Proxmox guest, its number where it says it as a guest's: it stands at
        // its own place, its Proxmox's and its number there, as its card would (placeOf). One whose number is in no
        // guest's shape stands at no guest's place, nor at its Proxmox's port, which is no guest's (review c9b-4, L3).
        kvm.kind = entry["kind"_L1].toString();
        if (kvm.kind == "proxmox"_L1) {
            const QJsonValue vmid = entry["vmid"_L1];
            const double number = vmid.toDouble(-1);
            kvm.vmid = vmid.isDouble() && std::floor(number) == number &&
                               number >= static_cast<double>(proxmox::lowestGuest) &&
                               number <= static_cast<double>(proxmox::highestGuest)
                           ? static_cast<qint64>(number)
                           : -1;
        }
        kvm.name = words("a KVM in the settings that this version does not show");
        all.append(kvm);
    }
    return all;
}

bool LocalWall::keptAt(const OwnKvm& kvm) const
{
    return std::ranges::any_of(keptAside(), [&kvm](const OwnKvm& kept) { return atOnePlace(kept, kvm); });
}

LocalWall::Place LocalWall::placeOf(const OwnKvm& kvm)
{
    // (A VNC server's, by the address alone: the web refuses one only where the very same url is on the wall. A KVM's
    // web page and a VNC server of one host, a PiKVM's, are two devices.)
    if (vnc::namesOne(kvm.address)) {
        return Place{QUrl(kvm.address).host(), -1, 0, kvm.address};
    }
    const QUrl address(kvm.address);
    return Place{address.host(), address.port(), address.port(address.scheme() == "http"_L1 ? 80 : 443), QString(),
                 kvm.kind == "proxmox"_L1 ? kvm.vmid : 0};
}

bool LocalWall::atOnePlace(const Place& one, const Place& other)
{
    if (!one.vnc.isEmpty() || !other.vnc.isEmpty()) {
        return one.vnc == other.vnc;
    }
    // (Two guests of one Proxmox are two machines: at one place only where they are one guest by its number there.)
    if (one.host != other.host || one.guest != other.guest) {
        return false;
    }
    // Neither with a port of its own: the same KVM over HTTPS and in the clear. Otherwise by
    // the port that is spoken to, written or not ("http://kvm:443" is where "https://kvm" is).
    return (one.written < 0 && other.written < 0) || one.spokenTo == other.spokenTo;
}

std::optional<base::Error> LocalWall::intoTheClear(const OwnKvm& from, const OwnKvm& to)
{
    // A VNC server: from TLS to the clear at its very host and port, whose place is otherwise its whole address.
    if (vnc::namesOne(from.address) && vnc::namesOne(to.address)) {
        const vnc::Place was = vnc::placeOf(from.address);
        const vnc::Place is = vnc::placeOf(to.address);
        const bool intoIt = was.tls && !is.tls && was.host == is.host && was.port == is.port;
        return intoIt ? std::optional<base::Error>(vncNotInTheClear()) : std::nullopt;
    }
    const bool lessGuarded = QUrl(from.address).scheme() == "https"_L1 && QUrl(to.address).scheme() == "http"_L1;
    if (!lessGuarded || !atOnePlace(from, to)) {
        return std::nullopt;
    }
    return from.kind == "amt"_L1 ? amtNotInTheClear() : notInTheClear();
}

std::optional<QString> LocalWall::overTlsAtAnEngine(const QString& address)
{
    const QUrl at(address);
    if (at.scheme() != "https"_L1 || at.port() != kvm::EnginePorts{}.tls || at.host().isEmpty()) {
        return std::nullopt;
    }
    return at.host();
}

std::optional<QString> LocalWall::engineInTheClear(const OwnKvm& kvm)
{
    const QUrl at(kvm.address);
    if (kvm.kind != "amt"_L1 || at.scheme() != "http"_L1 || at.host().isEmpty()) {
        return std::nullopt;
    }
    return at.host();
}

base::Error LocalWall::notTakenBesideTls()
{
    return {"not_in_the_clear",
            // (What to do, true of both: the one over TLS that came with it may not be on the wall, N2. What the plain
            // way gives away, as every sentence of it says that: 3-C1.)
            words("A PC at this address is on the wall over TLS, or comes over TLS with this one. It is not taken over "
                  "plain HTTP beside that, where anything on the way could make its engine do whatever its account "
                  "may and work out a weak password from what it sees. Use it over TLS; or, to use it over plain "
                  "HTTP, add it by hand once the wall has no card of it over TLS.")
                .toStdString()};
}

bool LocalWall::sameCertificate(const OwnKvm& one, const OwnKvm& other)
{
    // (Never a server's controller, whichever of the two: its maker may have put one certificate on every board.)
    // (Nor a Proxmox guest: its Proxmox's certificate is every guest's of it.)
    // (Nor a VNC server, whichever of the two: one TLS proxy before several displays of a host shows one certificate
    // for all of them, and a PiKVM's VNC server shows its web page's. That it is the other is what its certificate
    // says, and somebody may say to keep both: certificateSaysSo. The outside review of the wave 2 desktop, 6.5.)
    return one.knownByCertificate && other.knownByCertificate && one.certificate == other.certificate &&
           one.kind != "redfish"_L1 && other.kind != "redfish"_L1 && one.kind != "proxmox"_L1 &&
           other.kind != "proxmox"_L1 && one.kind != "vnc"_L1 && other.kind != "vnc"_L1;
}

bool LocalWall::certificateSaysSo(const OwnKvm& one, const OwnKvm& other)
{
    // (As the web knows every device but a server's controller and a Proxmox guest by its pinned certificate, a VNC
    // server's among them, and takes "Keep both" for an answer to that: core.identity, keep_both.)
    const auto byIt = [](const OwnKvm& kvm) {
        return kvm.knownByCertificate && kvm.kind != "redfish"_L1 && kvm.kind != "proxmox"_L1;
    };
    return byIt(one) && byIt(other) && one.certificate == other.certificate &&
           (one.kind == "vnc"_L1 || other.kind == "vnc"_L1);
}

std::optional<OwnKvm> LocalWall::knownByTheSameCertificate(const QList<OwnKvm>& there, const OwnKvm& kvm)
{
    const auto known = std::ranges::find_if(
        there, [&kvm](const OwnKvm& other) { return sameCertificate(other, kvm) || certificateSaysSo(other, kvm); });
    return known == there.end() ? std::nullopt : std::optional<OwnKvm>(*known);
}

QList<qsizetype> LocalWall::waysOfItsProxmox(const QList<OwnKvm>& there, const OwnKvm& kvm)
{
    QList<qsizetype> ways;
    if (kvm.kind != "proxmox"_L1) {
        return ways;
    }
    // (Its Proxmox's place: its host and port, whichever guest.)
    Place itsProxmox = placeOf(kvm);
    itsProxmox.guest = 0;
    for (qsizetype index = 0; index < there.size(); ++index) {
        const OwnKvm& card = there.at(index);
        if (card.kind != "proxmox"_L1) {
            continue;
        }
        Place place = placeOf(card);
        place.guest = 0;
        if (atOnePlace(place, itsProxmox) && std::ranges::none_of(ways, [&there, &card](qsizetype way) {
                return knownTheSameWay(there.at(way), card);
            })) {
            ways.append(index);
        }
    }
    return ways;
}

bool LocalWall::knownTheSameWay(const OwnKvm& one, const OwnKvm& other)
{
    return one.knownByCertificate == other.knownByCertificate &&
           (!one.knownByCertificate || one.certificate == other.certificate);
}

std::optional<OwnKvm> LocalWall::twinOf(const QList<OwnKvm>& there, const OwnKvm& kvm)
{
    // What shows the certificate another is known by first: that is proven (it has the key to it).
    const auto proven =
        std::ranges::find_if(there, [&kvm](const OwnKvm& known) { return sameCertificate(known, kvm); });
    if (proven != there.end()) {
        return *proven;
    }
    // A Proxmox guest by the number it gives for itself (its SMBIOS UUID, OwnKvm::machine): one guest by another
    // address of its Proxmox is the same guest (the web's same_device), and two that give none are two.
    if (kvm.kind == "proxmox"_L1) {
        const auto guest = std::ranges::find_if(there, [&kvm](const OwnKvm& known) {
            return known.kind == "proxmox"_L1 && !kvm.machine.isEmpty() && known.machine == kvm.machine;
        });
        return guest == there.end() ? std::nullopt : std::optional<OwnKvm>(*guest);
    }
    // A VNC server known by the certificate another is known by, or another by a VNC server's: the same device by what
    // that certificate says, and neither is one that somebody said is to stay beside its twin (6.5).
    if (!isKeptBeside(kvm)) {
        const auto says = std::ranges::find_if(
            there, [&kvm](const OwnKvm& known) { return !isKeptBeside(known) && certificateSaysSo(known, kvm); });
        if (says != there.end()) {
            return *says;
        }
    }
    // Then the number it gives for itself, which is said: of two that give none, neither is the other; and
    // neither is one that somebody said is to stay beside its twin (the web's keep_both), nor that twin of it.
    if (kvm.number.isEmpty() || isKeptBeside(kvm)) {
        return std::nullopt;
    }
    const auto said = std::ranges::find_if(
        there, [&kvm](const OwnKvm& known) { return !isKeptBeside(known) && known.number == kvm.number; });
    return said == there.end() ? std::nullopt : std::optional<OwnKvm>(*said);
}

std::optional<OwnKvm> LocalWall::twinOfOneComing(const QList<OwnKvm>& there, const OwnKvm& kvm)
{
    if (std::optional<OwnKvm> twin = twinOf(there, kvm)) {
        return twin;
    }
    if (isKeptBeside(kvm)) {
        return std::nullopt;
    }
    const auto says =
        std::ranges::find_if(there, [&kvm](const OwnKvm& known) { return certificateSaysSo(known, kvm); });
    return says == there.end() ? std::nullopt : std::optional<OwnKvm>(*says);
}

bool LocalWall::isKeptBeside(const OwnKvm& kvm)
{
    // (A Proxmox guest neither: one guest has one card, as the web refuses one twice.)
    return kvm.keptBesideItsTwin && kvm.kind != "redfish"_L1 && kvm.kind != "proxmox"_L1;
}

bool LocalWall::saysItIsTheSame(const base::Error& refusal)
{
    // (sameDevice's own sentence, built in that one place: its `saidSo`.)
    const QString said = QString::fromStdString(refusal.message);
    return refusal.code == "same_device" && said.startsWith(u"This says it is the same device as "_s) &&
           !said.endsWith(oneCardOfAServer) && !said.endsWith(oneCardOfAGuest) && !said.endsWith(besideItsTls) &&
           !said.endsWith(besideItsPlain);
}

std::optional<bool> LocalWall::overTlsAsAPc(const OwnKvm& kvm)
{
    if (kvm.kind != "amt"_L1 || kvm.number.isEmpty()) {
        return std::nullopt;
    }
    return QUrl(kvm.address).scheme() == "https"_L1;
}

std::optional<OwnKvm> LocalWall::otherWayOfTheSamePc(const QList<OwnKvm>& there, const OwnKvm& kvm)
{
    const std::optional<bool> overTls = overTlsAsAPc(kvm);
    if (!overTls) {
        return std::nullopt;
    }
    const auto other = std::ranges::find_if(there, [&kvm, &overTls](const OwnKvm& known) {
        return known.number == kvm.number && overTlsAsAPc(known) == !*overTls;
    });
    return other == there.end() ? std::nullopt : std::optional<OwnKvm>(*other);
}

base::Error LocalWall::notBothWays(const OwnKvm& twin)
{
    QString said = QString::fromStdString(sameDevice(twin, true).message) + u'.';
    said += overTlsAsAPc(twin) == true ? besideItsTls : besideItsPlain;
    return {"same_device", said.toStdString()};
}

base::Error LocalWall::sameDevice(const OwnKvm& twin, bool saidSo)
{
    // The server's sentence: what it is called, and where it is behind that unless it is called
    // by where it is. (The name set off: it may come from a file, and stood here as it was once.)
    // Known again by a number it gives, it "says it is" (the web's same_device, said_so).
    const QString host = hostOf(twin);
    const QString called = calledInASentence(twin);
    QString sentence = (saidSo ? u"This says it is the same device as %1, which is on the wall already"_s
                               : u"This is the same device as %1, which is on the wall already"_s)
                           .arg(called);
    if (called != host) {
        sentence += u" ("_s + host + u')';
    }
    // (A server's second card is not kept beside it either: nothing to answer, and so said. Nor a guest's.)
    if (twin.kind == "redfish"_L1) {
        sentence += u"."_s + oneCardOfAServer;
    } else if (twin.kind == "proxmox"_L1) {
        sentence += u"."_s + oneCardOfAGuest;
    }
    return {"same_device", sentence.toStdString()};
}

base::Error LocalWall::heldBackFor(const OwnKvm& twin)
{
    // Why (the other one may be what answers here), and the deliberate acts there are for it, in plain words: where it
    // is that device, one of the two goes; where it is another (a port 443 that is forwarded elsewhere, an HTTPS that
    // hangs), it is taken off and added again (the Add box looks anew), or moved onto its own HTTPS. No act sends a
    // password in the clear beside that doubt (from the third reading of the twins).
    if (standsForOneKeptAside(twin)) {
        // (Held for a KVM of the settings this version does not show: not on the wall to be taken off here, X1.)
        return {"same_device",
                words("This may be the same device as a KVM in the settings that this version does not show: its "
                      "HTTPS showed the certificate that one was known by, and no password is sent here while that "
                      "lasts. If it is that device, remove this one. If it is another device, remove this one and add "
                      "it again, or turn on HTTPS on the JetKVM and change its address here to https://.")
                    .toStdString()};
    }
    const QString host = hostOf(twin);
    const QString called = calledInASentence(twin);
    const QString there = called != host ? u" ("_s + host + u')' : QString();
    return {"same_device",
            words("This may be the same device as %1, which is on the wall already%2: its HTTPS showed the certificate "
                  "that one is known by, and no password is sent here while that lasts. If it is that device, one of "
                  "the two can go: remove this one or that one. If it is another device, remove this one and add it "
                  "again, or turn on HTTPS on the JetKVM and change its address here to https://.")
                .arg(called, there)
                .toStdString()};
}

QString LocalWall::calledInASentence(const OwnKvm& kvm)
{
    // By where it is, where it has no name, or none to show (one of nothing to see, one that is
    // no line), or is named by where it is: the box that adds a KVM names it so where nothing
    // was typed and the KVM calls itself nothing, and "the same device as "kvm.lan" (kvm.lan)"
    // says one thing twice.
    const QString host = hostOf(kvm);
    const QString shown = exchange::nameSetOff(kvm.name);
    return shown.isEmpty() || kvm.name == host ? host : shown;
}

QString LocalWall::markOf(const OwnKvm& kvm) const
{
    // (And the server or guest it is kept for, by how often it changed from one known to another: one signed in to for
    // another at the same address is another to what was asked before, the outside review of 0.2.1, 2.7. Not by the
    // numbers themselves: a driver that learns them where none was kept moved nothing, and nothing open then is lost,
    // the review of the 0.2.1 round, L3.)
    return QStringList{kvm.kind,
                       kvm.address,
                       kvm.user,
                       kvm.knownByCertificate ? QString::fromLatin1(kvm.certificate.toHex()) : u"windows"_s,
                       kvm.node,
                       QString::number(kvm.vmid),
                       QString::number(m_serverChanges.value(kvm.id))}
        .join(u'\n');
}

void LocalWall::countServerChanges(const QList<OwnKvm>& before, const QList<OwnKvm>& after)
{
    for (const OwnKvm& now : after) {
        const auto was = std::ranges::find_if(before, [&now](const OwnKvm& kvm) { return kvm.id == now.id; });
        if (was == before.end() || was->machine.isEmpty()) {
            continue;
        }
        // A server that gives no number of its own is known by its controller alone, and by where its controller keeps
        // its computer: the same controller, and another place than the one kept, is another node of it (the outside
        // review of 0.2.1, 2.7). A place found where none was kept, or one of a server that gives its number, which
        // tells it wherever it stands, is no change.
        const bool otherNode = was->machine == now.machine &&
                               redfish::marksOf(now.machine).server == redfish::saidNone &&
                               !was->serverPlace.place.isEmpty() && !now.serverPlace.place.isEmpty() &&
                               was->serverPlace.place != now.serverPlace.place;
        if (was->machine != now.machine || otherNode) {
            ++m_serverChanges[now.id];
        }
    }
}

bool LocalWall::isStillTheOne(const OwnKvm& now, const OwnKvm& seen)
{
    OwnKvm asSeen = now;
    asSeen.askedWhatItIs = seen.askedWhatItIs;
    asSeen.machine = seen.machine;
    asSeen.serverPlace = seen.serverPlace;
    return asSeen == seen;
}

quint64 LocalWall::secretWrites(const QString& id) const
{
    const auto found = std::ranges::find_if(m_held, [&id](const Held& one) { return one.id == id; });
    return found == m_held.end() ? 0 : found->secretWrites;
}

bool LocalWall::marksAPasswordFor(const QString& id) const
{
    // (The marks are those of the KVMs of the list, and of no other: each goes with its KVM.)
    return m_settings.remembered().kvmPasswordsKept.contains(id);
}

QSet<QString> LocalWall::foundWithoutAPassword() const
{
    QSet<QString> found;
    for (const Held& one : m_held) {
        // (What its driver said when it last looked, as its card says it. One that was not asked
        // yet what it is has a driver that looks at nothing.)
        if (one.asked && one.device->status().errorCode == "no_password"_L1) {
            found.insert(one.id);
        }
    }
    return found;
}

base::Result<void> LocalWall::remove(QString id)
{
    const auto kvm = std::ranges::find_if(kvms(), [&id](const OwnKvm& known) { return known.id == id; });
    Held* one = held(id);
    if (kvm == kvms().end() || one == nullptr) {
        return unknown();
    }
    if (one->busy || one->uploading) {
        // What is under way to it is not cut off, and not left without anybody to hear how it ended.
        return busyWith(calledInASentence(*kvm));
    }
    const QString name = calledInASentence(*kvm);
    const QUrl address(kvm->address);
    const bool noted = kvm->kind == "redfish"_L1 || kvm->kind == "amt"_L1; // (SetupOverrides: below)
    const QString machine = kvm->machine;
    QList<OwnKvm> without = kvms();
    without.removeIf([&id](const OwnKvm& known) { return known.id == id; });
    // (And the certificate itself that was kept beside it goes with it, and so does the mark that
    // a password is kept for it: in the same writing, before the password is forgotten.)
    QHash<QString, QString> certificates = m_settings.remembered().kvmCertificates;
    certificates.remove(id);
    QSet<QString> marks = m_settings.remembered().kvmPasswordsKept;
    marks.remove(id);
    if (const base::Result<void> kept =
            remember(without, certificates, marks, ("Removing " + name.toStdString()).c_str());
        !kept) {
        return kept.error();
    }
    // Its password goes with it. Where Windows did not let go of the record, the KVM is off the wall all the same, and
    // that is said once the rest is done (T41).
    const bool recordStayed = !m_secrets.forgetAndSay(secretOf(id)).ok();
    // And what was kept of its sign-ins (its wrong-password counts and their waits, in memory and on disk: a9), but a
    // sign-in to it that is out still, which its line's end settles.
    forgetSignInsAt(address);
    const auto gone = std::ranges::find_if(m_held, [&id](const Held& one) { return one.id == id; });
    // (Nor is anything held of its session, of one that asks for a two-factor code. How many codes were not taken at
    // its address stays counted there.)
    endItsSession(gone->device.get());
    letGo(*gone, unknown());
    m_held.erase(gone);
    // (And whether it showed several inputs, kept across a start.)
    if (m_several) {
        m_several->note(id, {});
    }
    // (And what its screen watches knew of it, and its picture; and, a server's or a PC's with Intel AMT, what stood
    // for it of a start into BIOS setup that may have left its override set or its boot armed, one the controller
    // only queued too: it goes with its card, D1.)
    m_screens.forget(id);
    if (noted) {
        (m_paces.redfish.overrides ? *m_paces.redfish.overrides : SetupOverrides::program()).forget(address, machine);
    }
    emit changed();
    if (recordStayed) {
        return passwordStayed(name, id);
    }
    return {};
}

void LocalWall::forgetSignInsAt(const QUrl& address)
{
    SignInPacing& kvmds = m_paces.kvmd.pacing ? *m_paces.kvmd.pacing : SignInPacing::program();
    SignInPacing& jetKvms = m_paces.jetkvm.pacing ? *m_paces.jetkvm.pacing : SignInPacing::program();
    kvmds.forgetPlace(address);
    if (&jetKvms != &kvmds) {
        jetKvms.forgetPlace(address);
    }
    // (An engine's, both of its ports: its pacing, and what it took, kept in memory beside that. M2 of the AMT design.)
    AmtAsker::forgetPlace(address, m_paces.amt);
}

// NOLINTNEXTLINE(performance-unnecessary-value-param): its own copy of the id, as the header says
base::Result<void> LocalWall::change(QString id, OwnKvm kvm, const std::optional<QString>& password,
                                     const std::optional<KvmProbe::Found>& overHttps)
{
    return alter(id, std::move(kvm), password, "The change to this device", false, overHttps);
}

std::optional<OwnKvm> LocalWall::ontoHttps(const OwnKvm& known, const KvmProbe::Found& found,
                                           const std::function<std::optional<QUrl>(const QUrl&)>& otherWay)
{
    // A JetKVM spoken to the plain way, and a JetKVM's answer there (one that says `isSetup`, on a line
    // that was not refused): a router's own page on port 443 is no JetKVM.
    const QUrl from(known.address);
    if (known.kind != "jetkvm"_L1 || from.scheme() != "http"_L1 || found.kind != KvmProbe::Kind::JetKvm ||
        found.refused || !otherWay) {
        return std::nullopt;
    }
    // Onto HTTPS at the same host, and never anywhere else.
    const std::optional<QUrl> to = otherWay(from);
    if (!to || to->scheme() != "https"_L1 || to->host() != from.host()) {
        return std::nullopt;
    }
    OwnKvm onto = known;
    onto.address = to->toString(QUrl::FullyEncoded);
    // Known by what it showed there, as a KVM that is added is known.
    kvm::knowByWhatItShowed(onto, *to, found);
    return onto;
}

base::Result<void> LocalWall::knowBy(QString id, const QByteArray& certificate)
{
    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& one) { return one.id == id; });
    if (known == kvms().end()) {
        return unknown();
    }
    if (QUrl(known->address).scheme() != "https"_L1 && QUrl(known->address).scheme() != "vncs"_L1) {
        return noCertificate();
    }
    if (certificate.size() != sha256Bytes) {
        // Nothing is remembered in the place of a certificate that is not one.
        return noSha256();
    }
    OwnKvm with = *known;
    with.knownByCertificate = true;
    with.certificate = certificate;
    // What shows the certificate another KVM of the wall is known by is that KVM, at this one's
    // address: this one's kept password does not go to it, whoever said yes, and whatever either was kept beside (a
    // VNC server's display behind one TLS proxy with another's too: review cx6-1, M1).
    QList<OwnKvm> others = kvms();
    others.removeIf([&id](const OwnKvm& one) { return one.id == id; });
    if (const std::optional<OwnKvm> another = knownByTheSameCertificate(others, with)) {
        return sameDevice(*another, !sameCertificate(*another, with));
    }
    if (const std::optional<OwnKvm> twin = twinOf(others, with)) {
        return sameDevice(*twin, !sameCertificate(*twin, with));
    }
    // The one way the kept password goes to what shows another certificate than it was saved
    // for: somebody was shown this certificate and said yes to it.
    return alter(id, std::move(with), std::nullopt, "Trusting this certificate", true);
}

base::Result<void> LocalWall::alter(const QString& id, OwnKvm kvm, const std::optional<QString>& password,
                                    const char* what, bool saidYesTo, const std::optional<KvmProbe::Found>& overHttps)
{
    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& one) { return one.id == id; });
    Held* one = held(id);
    if (known == kvms().end() || one == nullptr) {
        return unknown();
    }
    const qsizetype place = known - kvms().begin();
    kvm.id = id;
    // (Its family is what it is: no change makes a KVM of another.)
    kvm.kind = known->kind;
    // (And only a kvmd's asks for a two-factor code.)
    kvm.twoFactor = kvm.twoFactor && runsKvmd(kvm);
    // The server a controller is kept by stays the one it was, unless its password is typed with the change: whoever
    // types it says "this is the server" (the web's `take`), and the box hands the mark it signed in to then. No box
    // sets a mark it did not sign in for.
    if (!password) {
        kvm.machine = known->machine;
        // (And where its controller keeps that server's computer goes with the mark: outside review of 0.2.0's Redfish
        // fixes, M1.)
        kvm.serverPlace = known->serverPlace;
    } else if (kvm.kind == "redfish"_L1 && kvm.machine == known->machine) {
        // The same server signed in to with its password typed: where its computer is now is what that sign-in found,
        // and that its controller was seen to list several computers stays, as one sign-in that finds its computer
        // alone says nothing of the nodes its controller held before (outside review of 0.2.0's Redfish fixes, round
        // 2, L1 c: what was learnt was lost, and another node put in the card's own slot passed for it).
        kvm.serverPlace.amongSeveral = kvm.serverPlace.amongSeveral || known->serverPlace.amongSeveral;
    }
    // A PC with Intel AMT is known by one number, the PC it is held to: its number follows its machine, whatever a
    // sign-in with the kept password handed in beside the machine kept (T31: the two named two PCs).
    if (kvm.kind == "amt"_L1) {
        kvm.number = kvm.machine;
    }
    // The boot order a driver of it replaced and has not put back yet is the wall's own to keep, whatever a change
    // hands in: it goes along with every change (and is of no other guest than its own: ProxmoxDevice::Where).
    kvm.bootOrderWas = known->bootOrderWas;
    // Whether it was asked what it is, is the wall's own to say, whatever stands in what was
    // handed in: a KVM is not made one that was asked by being changed. And it is one that was
    // NOT asked from here on where somebody said yes to another certificate than it was known
    // by: whoever looked at that certificate did not ask what kind of thing shows it, and the
    // kept password does not go to it before the wall has. (What is kept of it for the next
    // run: only of a KVM over HTTPS.)
    const bool byAnotherCertificate =
        kvm.knownByCertificate != known->knownByCertificate || kvm.certificate != known->certificate;
    // (A Proxmox guest is asked by its driver alone, on lines held to the certificate said yes to: right before its
    // sign-in, what shows it is asked whether it is a Proxmox, and nothing of the token goes before it said so
    // (keepsThatItWasAsked). It stays one that was asked. Review c9b-1, M2.)
    const bool askedFromNowOn = askedByItsDriver(kvm) || (one->asked && !(saidYesTo && byAnotherCertificate));
    kvm.askedWhatItIs = askedFromNowOn && keepsThatItWasAsked(kvm);
    if (const std::optional<base::Error> refusal = notAnAddressOf(kvm)) {
        return *refusal;
    }
    const bool taken = std::ranges::any_of(
        kvms(), [&kvm](const OwnKvm& other) { return other.id != kvm.id && atOnePlace(other, kvm); });
    if (taken) {
        return onTheWall();
    }
    // Only where it comes to the place of a kept one that it was not at before: a KVM that shares
    // its place with a kept one, as a file of an earlier build can have it, is changed as ever where
    // it stays. (Asked of each kept one: two places with no port written are one place whatever the
    // scheme, so "it stays" is no answer by itself: http://h changed to https://h stays, and comes to
    // a kept one at http://h:443 that it was not at.)
    const bool keptNewly = std::ranges::any_of(
        keptAside(), [&kvm, &known](const OwnKvm& kept) { return atOnePlace(kept, kvm) && !atOnePlace(kept, *known); });
    if (keptNewly) {
        return keptThere();
    }
    if (const std::optional<base::Error> refusal = intoTheClear(*known, kvm)) {
        return *refusal;
    }
    // What its password is saved for from now on. None is kept for a KVM that is to be known by
    // what is no certificate: it could never be used.
    const std::optional<QByteArray> lines = savedFor(kvm);
    if (password && !lines) {
        return certificateNotRead();
    }
    // The one exception to that rule (change()): a JetKVM over plain HTTP taken onto HTTPS at the
    // same host, where a JetKVM answered there, exactly as ontoHttps() makes it of the KVM as it is:
    // its name and group may be new, and nothing else.
    // (By where the wall has a JetKVM's other way. A JetKVM has no user name: what stands there for one
    // is not a sign-in's.)
    bool ontoItsHttps = false;
    if (!password && !saidYesTo && overHttps) {
        if (std::optional<OwnKvm> onto = ontoHttps(*known, *overHttps, m_paces.jetkvm.otherWay)) {
            onto->name = kvm.name;
            onto->group = kvm.group;
            onto->user = kvm.user;
            onto->askedWhatItIs = kvm.askedWhatItIs;
            // (Nor is the number it gives for itself, as it says it now: that tells it from another, and lets
            // no password go anywhere.)
            onto->number = kvm.number;
            ontoItsHttps = *onto == kvm;
        }
    }
    // And not onto what is another KVM of the wall (twinOf: it shows the certificate that one is known by, or
    // gives its number): the name of this one may reach that one by now, and this one's kept password does not
    // go to it.
    if (ontoItsHttps) {
        // (By what its HTTPS showed first, whoever vouches for that there: from the third reading of the twins.)
        if (const std::optional<OwnKvm> twin = anotherKnownBy(id, overHttps->shown)) {
            return sameDevice(*twin);
        }
        QList<OwnKvm> others = kvms();
        others.removeIf([&id](const OwnKvm& other) { return other.id == id; });
        if (const std::optional<OwnKvm> twin = twinOf(others, kvm)) {
            return sameDevice(*twin, !sameCertificate(*twin, kvm));
        }
    }
    // The rule for the kept password is the wall's own, whoever asks: with none given, a KVM is
    // changed only to where the kept one may go.
    if (!password && !saidYesTo && !keptPasswordMayGoTo(kvm, *known) && !ontoItsHttps) {
        return passwordNeeded();
    }
    // ...nor a guest's token to a Proxmox whose guests on the wall know it otherwise than the card does (the second
    // security review of 0.3.0, 7-C1: keptPasswordStaysBehind).
    if (!password && !saidYesTo) {
        if (const std::optional<OwnKvm> guest = knownOtherwiseByItsGuests(kvms(), QUrl(kvm.address), *known)) {
            return tokenStaysBehind(*guest);
        }
    }
    // What its driver is made of. A new name or group is none of it.
    const bool anew = password.has_value() || kvm.address != known->address || kvm.user != known->user ||
                      kvm.knownByCertificate != known->knownByCertificate || kvm.certificate != known->certificate ||
                      kvm.twoFactor != known->twoFactor;
    if (!anew && kvm == *known) {
        return {};
    }
    if (anew && (one->busy || one->uploading)) {
        // What is under way to it is not cut off, and not left without anybody to hear how it ended.
        return busyWith(calledInASentence(*known));
    }
    // The kept one goes with the KVM to another address or another certificate, saved anew for
    // those. Where it has none, there is none to take along. To another address the KVM is not
    // moved without one then: it would stand there with what the store still holds for the place
    // it left, or with what Windows could not read back this once. A certificate somebody said
    // yes to is remembered all the same, and the KVM has no password under that one either.
    const bool goesAlong = !password && lines != savedFor(*known);
    // The password it has from now on: the one that is given, or the one that is kept. What is
    // kept is its password only where it was saved for the KVM as it was; otherwise it has none.
    // The store is read only where that is used: for the driver that is made anew, for the one
    // that goes along, and to be put back where the list cannot be written. (A new name or group
    // reads nothing.) What was read, and what was made of it, is written over when this is left.
    const QString secret = secretOf(id);
    // What the store does not hand over this once is not taken for none: nothing is changed then. (Taken for none, a
    // change whose list could not be written forgot what it had written in its place, and the password kept before was
    // gone: the outside review of the wave 2 desktop, 6.1.)
    QByteArray keptBefore;
    bool keptAny = false;
    if (anew || goesAlong) {
        base::Result<std::optional<QByteArray>> read = m_secrets.read(secret);
        if (!read) {
            return notSaved(what, read.error());
        }
        if (read.value()) {
            keptBefore = std::move(*read.value());
            keptAny = true;
        }
    }
    const WipedOnLeaving overKept(keptBefore);
    QString fromNowOn = password ? *password : passwordIn(keptBefore, *known);
    const WipedOnLeaving overFromNowOn(fromNowOn);
    // A card that goes on, with none to take along, to lines that the store holds a password for already (a record
    // kept for them, left by a settings backup put back: what a certificate somebody says yes to may be), has that
    // one from now on, as its next asking reads the store (wasAsked), and its mark says so, and not that it has none
    // (the seventh re-check of the outside review of 0.2.1, x2.4).
    QString storedForIt = !password && goesAlong && fromNowOn.isEmpty() ? passwordIn(keptBefore, kvm) : QString();
    const WipedOnLeaving overStoredForIt(storedForIt);
    // But a JetKVM is not taken onto its HTTPS by the exception alone where such a record would be its password from
    // then on: it was kept for what answered there once, and what answers there now may be another JetKVM put in its
    // place (one whose certificate Windows trusts, with no number of its own on the card to tell the two apart).
    // Whoever sits here types its password for that move (the eighth re-check of the outside review of 0.2.1, y2.1).
    if (ontoItsHttps && !storedForIt.isEmpty()) {
        return passwordNeeded();
    }
    // (A JetKVM that runs without one, taken onto HTTPS, has none to take along, and needs none: one that has
    // none kept by the wall's mark. One whose password is kept, and was not read back this once, is not moved
    // without it.)
    if (goesAlong && fromNowOn.isEmpty() && !saidYesTo && !(ontoItsHttps && !marksAPasswordFor(id))) {
        return noPassword();
    }
    // Written where one is given, and where the kept one goes along. Where none does, what the
    // store holds stays what it is: saved for something else, and used for nothing. (There is
    // something to save it for wherever there is one to write: looked at above for one that is
    // given, and a kept one goes only with a KVM that is known by what can be.)
    const bool written = lines.has_value() && (password.has_value() || (goesAlong && !fromNowOn.isEmpty()));
    // The password first, as when a KVM is added; and what was kept before is kept again where
    // the rest cannot be written down. (What it is kept as is written over when this is left: KeptAs.)
    // Where it is saved for another address or certificate than the one kept for the KVM as it was,
    // both stand in the store until the list is written, and the one for the KVM as it is from then
    // on alone after that: so wherever this is cut off, and where what was kept before cannot be put
    // back, the store holds the password for the KVM as the file has it (6.1).
    const QByteArrayView keptForIt = recordFor(keptBefore, *known);
    const bool moves = written && !keptForIt.isEmpty() && lines != savedFor(*known);
    // A new user at the same address and certificate, given a password: the two are saved for the same, and cannot
    // stand side by side as they do where it moves. The list is written first, and the password after it (below),
    // and the one kept before, where there is one, is taken out of the store before the list: cut off between any
    // two, the store holds no password beside a user it was not typed for (the one kept before beside the new user
    // went to whatever answers at that address and certificate, a KVM put there anew among them: the outside re-check
    // of 0.2.1, n2.1; and the new one beside the user before, where none was kept to be taken out: the fifth re-check
    // of the outside review of 0.2.1, v2.1), and the one typed is typed again. Where the list or the password is not
    // kept after all, what was there before is put back. (The outside review of 0.2.1, 2.8: the password first, the
    // user as it was stood with the new password, and the one kept before was gone.)
    // Only where the new record is saved for the same lines as the card has: where it goes to other lines (an address
    // or a certificate), what the store holds under the id is saved for the lines of the card as it is, or for others
    // that are read for neither, and the new record goes first and takes the place of it, as it does where one is kept.
    // (A record kept for the place the card goes to, left by a settings backup put back after an earlier move, stood
    // beside the new user when the list went first: the sixth re-check of the outside review of 0.2.1, w2.2.)
    const bool listFirst = written && lines == savedFor(*known) && kvm.user != known->user;
    // What is taken out first: the record kept for the KVM as it is. Where there is none, the store holds nothing that
    // would stand beside the new user, and nothing is taken out or put back.
    const bool takesOut = listFirst && !keptForIt.isEmpty();
    // Whether that record holds a password: one kept for a KVM that runs without any is its lines alone, and a
    // refusal to put it back loses no password (the sixth re-check of the outside review of 0.2.1, w2.4).
    const std::optional<QByteArray> linesBefore = savedFor(*known);
    const bool hadAPassword = linesBefore && keptForIt.size() > linesBefore->size();
    // And whether what the store held holds a password for another place than the card is at (a record kept for the
    // place it goes to, left by a settings backup put back): a new record of the move takes the place of it, and a
    // refusal to put it back loses it, which is said too (the seventh re-check of the outside review of 0.2.1, x2.2).
    const bool heldAnotherPlacesPassword = keptAny && !hadAPassword && holdsAPassword(keptBefore);
    // What the store holds is put back as it was before this change, where this change had written or taken out
    // something and the list is not written after all: the record kept, or none where none was. Whether that is so is
    // read back from the store, and not taken from its answer to the putting back alone: a store that refuses it may
    // hold the record all the same (it never went, or it is still there as it was), and one that takes it may not hold
    // it. Where the password kept for the KVM as it is is not kept any more, it is said so (`password_not_kept`: it has
    // to be typed again), whatever the store answered to the putting back (one that says it took it may not hold it:
    // v2.2), and nothing where it is kept (the fifth re-check of the outside review of 0.2.1, v2.2 and v2.5). Where the
    // store cannot be read after it, that is said, and it is not taken for none (the sixth re-check, v2.5). What is
    // held after it is counted as a writing where it is not what was kept before, or is not known, and written over.
    // (The KVM as it was, of its own: what `known` stands in is another list once this has been written down.)
    OwnKvm was = *known;
    const auto putBack = [&](const base::Error& whyNotSaved) -> std::optional<base::Error> {
        if (keptAny) {
            static_cast<void>(m_secrets.keep(secret, keptBefore));
        } else {
            m_secrets.forget(secret);
        }
        base::Result<std::optional<QByteArray>> now = m_secrets.read(secret);
        QByteArray stays;
        if (now && now.value()) {
            stays = std::move(*now.value());
        }
        const WipedOnLeaving overStays(stays);
        if (!now || stays != keptBefore) {
            ++one->secretWrites;
        }
        if (!hadAPassword && !heldAnotherPlacesPassword) {
            return std::nullopt;
        }
        if (!now) {
            return hadAPassword ? notSavedAndPasswordUnsure(what, whyNotSaved)
                                : notSavedAndAnotherPlacesPasswordGone(what, whyNotSaved, true);
        }
        // (Of two kept together, the record for the KVM as it is stands in them and is read: nothing is lost.)
        if (stays == keptBefore || (hadAPassword && recordFor(stays, was) == keptForIt)) {
            return std::nullopt;
        }
        return hadAPassword ? notSavedAndPasswordGone(what, whyNotSaved)
                            : notSavedAndAnotherPlacesPasswordGone(what, whyNotSaved, false);
    };
    std::optional<KeptAs> keptAs;
    std::optional<KeptTogether> keptBoth;
    if (written) {
        keptAs.emplace(*lines, fromNowOn);
    }
    if (takesOut) {
        m_secrets.forget(secret);
        // What the store holds now, read back, and written over on every way out: where Windows would not take the
        // record out it is the old password again, in a copy of its own (the second re-check of the outside review of
        // 0.2.1, r2.8).
        base::Result<std::optional<QByteArray>> still = m_secrets.read(secret);
        const bool stillThere = still && still.value().has_value();
        QByteArray stillBytes;
        if (stillThere) {
            stillBytes = std::move(*still.value());
        }
        const WipedOnLeaving overStill(stillBytes);
        if (stillThere) {
            // (Windows did not take it out: nothing is changed.)
            return notSaved(what, {"secrets", "the password kept until now could not be taken out of the store"});
        }
        if (!still) {
            // The store did not say whether it is out: it may well be. Put back what was kept, which changes nothing
            // where it was not taken out, so that the device as it is has its password whichever it was (the second
            // re-check of the outside review of 0.2.1, r2.1: the old password was lost, and nothing was said of it).
            // It is said to be gone only where the store does not hold it after that (v2.5: the putting back was
            // refused, and the record had never gone).
            const std::optional<base::Error> said = putBack(still.error());
            return said ? *said : notSaved(what, still.error());
        }
    }
    if (written && !listFirst) {
        const QByteArray* first = &keptAs->bytes();
        if (moves) {
            keptBoth.emplace(keptForIt, keptAs->bytes());
            first = &keptBoth->bytes();
            if (first->size() > largestSecretBytes) {
                return notSaved(what, {"secrets", "its password and the one kept for it until then are longer "
                                                  "together than Windows keeps in one entry"});
            }
        }
        if (const base::Result<void> kept = m_secrets.keep(secret, *first); !kept) {
            return notSaved(what, kept.error());
        }
    }
    // (What is remembered is another list once it has been written down: the KVM as it was is
    // not looked at after this.)
    const QList<OwnKvm> listBefore = kvms();
    const QHash<QString, QString> certificatesBefore = m_settings.remembered().kvmCertificates;
    const QSet<QString> marksBefore = m_settings.remembered().kvmPasswordsKept;
    QList<OwnKvm> with = kvms();
    with[place] = kvm;
    // The certificate itself that is kept beside it stays only while the KVM is known by the
    // certificate it is the text of: known by another, or by none, it is no longer this KVM's.
    QHash<QString, QString> certificates = m_settings.remembered().kvmCertificates;
    if (!kvm.knownByCertificate || !known->knownByCertificate || kvm.certificate != known->certificate) {
        certificates.remove(id);
    }
    // The mark beside it, in the same writing: a password is kept for it where one was written
    // that is one. Where what it is saved for went on without one (a certificate somebody said yes
    // to, with none kept for the KVM as it was), what the store holds is used for nothing from here
    // on, and no password is kept for it either. Otherwise the mark stays what it was.
    QSet<QString> marks = m_settings.remembered().kvmPasswordsKept;
    if ((written && fromNowOn.isEmpty()) || (!written && goesAlong && storedForIt.isEmpty())) {
        marks.remove(id);
    } else if (written || !storedForIt.isEmpty()) {
        marks.insert(id);
    }
    // A card held to no server or PC, bound to one by this change with its password typed: another to what was shown
    // for it before (Machine::ownMark), as one bound to another is (countServerChanges, which counts no number learnt
    // by a driver where none was kept). Counted before anything hears of the list, as there (T32).
    if (password && (kvm.kind == "amt"_L1 || kvm.kind == "redfish"_L1) && known->machine.isEmpty() &&
        !kvm.machine.isEmpty()) {
        ++m_serverChanges[id];
    }
    // Where the list goes first, what stood for a server on no card of it (SetupOverrides::prune) goes after the new
    // password is kept, and not before: the list put back where that is refused is the card's as it was, with its
    // server and the note of its start into setup (the sixth re-check of the outside review of 0.2.1, w2.1).
    if (const base::Result<void> kept = remember(with, certificates, marks, what, !listFirst); !kept) {
        // (The list and the marks are what the file still says: remember() put them back.) Nothing is kept again
        // where nothing was kept before; and where something was, that, whatever it held. (Where Windows does not
        // take it back, the two kept together stay, which hold the one for the KVM as it is: keptBoth.) A writing is
        // counted when it has happened: here only where what was kept before did not go back. Whoever read the KVM
        // before this, and nothing else was changed, still has it as it is. Where the store holds nothing of the
        // password kept for the KVM after that, it is said, and not only that the list was not written (the fifth
        // re-check of the outside review of 0.2.1, v2.2). Where this change had written and taken out nothing (the new
        // user, with none kept to take out: listFirst), there is nothing to put back.
        if (written && (!listFirst || takesOut)) {
            const base::Error why{"not_saved", reasonOfNotSaved(what, kept.error())};
            if (const std::optional<base::Error> said = putBack(why)) {
                return *said;
            }
        }
        return kept.error();
    }
    std::optional<base::Error> notKept;
    if (listFirst) {
        if (const base::Result<void> kept = m_secrets.keep(secret, keptAs->bytes()); !kept) {
            if (remember(listBefore, certificatesBefore, marksBefore, what, false)) {
                // (The list as it was, with what is kept for it: the one kept before, put back where it was taken out.
                // Where the store takes that back no more than the new one, the password kept until now is gone, and
                // that is said, as where it was taken out before the list was written (found at the merge of the
                // fourth re-check of the outside review of 0.2.1: it was said only that nothing was saved).)
                if (takesOut) {
                    if (const std::optional<base::Error> said = putBack(kept.error())) {
                        return *said;
                    }
                }
                return notSaved(what, kept.error());
            }
            // (The list could not be put back either: it stands as written, the user is the new one, and none of the
            // two passwords is kept beside it. The driver is made for it, with no password, and the card asks for
            // one, and not a driver of the user before beside a list of the new one: the outside re-check of 0.2.1,
            // n2.7.) That is a change that is saved, and not one that changed nothing, and it says so; and the mark
            // that says a password is kept for it is taken away where the list can be written once more (the second
            // re-check of the outside review of 0.2.1, r2.5). Where it cannot, the mark stays on the side of asking:
            // the card has no password in any case, and asks for it.
            notKept = savedWithoutItsPassword(what, kept.error());
            QSet<QString> without = marks;
            without.remove(id);
            static_cast<void>(remember(with, certificates, without, what));
        }
        // (The list stands from here, with the new password kept or without it.)
        pruneSetupOverrides();
    }
    if (moves) {
        // The KVM as it is from now on, alone. (Where Windows does not take that, the two kept together stay, and the
        // one for the KVM as it is is read of them: nothing is lost.)
        static_cast<void>(m_secrets.keep(secret, keptAs->bytes()));
    }
    if (written && !notKept) {
        ++one->secretWrites;
    }
    if (runsKvmd(kvm)) {
        // The codes it did not take count at its new address too: an edit does not begin them anew.
        KvmdCodes& codes = m_paces.kvmd.codes ? *m_paces.kvmd.codes : KvmdCodes::program();
        codes.moved(KvmdCodes::placeOf(QUrl(was.address)), KvmdCodes::placeOf(QUrl(kvm.address)));
    }
    if (anew) {
        // Whoever waits for a picture of it asks again, and is answered by the new driver.
        OwnDevice* const driverBefore = one->device.get(); // (there until the next turn of the loop)
        letGo(*one, connecting());
        // (What was left down on it was left on the machine it was bound to until now, which its driver may have learnt
        // after it was made: leftDownOf.)
        one->leftDownOn = was;
        // (Which has no password where the KVM was not asked yet what it is, or is to be asked
        // again under a certificate somebody said yes to: the one that is kept, or was given,
        // stays in the store until it was.)
        one->asked = askedFromNowOn;
        const QString& forIt = fromNowOn.isEmpty() ? storedForIt : fromNowOn;
        one->device = driverFor(*one, kvm, one->asked && !notKept ? forIt : QString());
        endItsSession(driverBefore);
        listenTo(*one);
        if (!one->asked) {
            // It is another to ask from now on: what an asking that is under way finds was
            // asked of the KVM as it was, and counts for nothing; and it is asked anew at once.
            one->asking = 0;
            one->waitsToBeAsked = false;
            one->afterAsking.clear();
            one->saidWhenAsked.reset();
            one->askAgainAt = 0;
            one->askedInVain = 0;
        }
    }
    emit changed();
    if (notKept) {
        return *notKept;
    }
    return {};
}

base::Result<std::unique_ptr<OneSignIn>> LocalWall::signerIn(const QString& id, const QUrl& address,
                                                             const QString& user, const DriverPaces& paces,
                                                             const std::optional<KvmProbe::Found>& overHttps,
                                                             std::optional<bool> twoFactor)
{
    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& one) { return one.id == id; });
    if (known == kvms().end()) {
        return unknown();
    }
    // The kept password goes nowhere before the KVM was asked what it is, whoever asks for it.
    if (!wasAskedWhatItIs(id)) {
        return notAskedYet();
    }
    // Nor to a PC with Intel AMT whose card knows no number for its PC and would not be held there to its engine's own
    // certificate: nothing tells its PC from another that answers there, and it is sent nothing, whoever asks (T24,
    // N1). In Add's words, as an edit refuses such a card (KvmEditing).
    if (known->kind == "amt"_L1 && known->machine.isEmpty() &&
        !AmtDevice::heldToItsOwnCertificate(address, known->knownByCertificate, known->certificate)) {
        return base::Error{"invalid", AmtDevice::notAddedUnheld().toStdString()};
    }
    // Every sign-in of it held to what the wall's own driver is held to before its password goes in the clear: its
    // HTTPS looked at first, where that shows another KVM of the wall nothing goes (from the third reading of the
    // twins, MEDIUM 1). (Over HTTPS the line itself is held to what the KVM is known by, and the driver looks no
    // further.)
    const JetKvmDevice::TwinCheck twins = twinCheckFor(id);
    // The one exception (change()'s): a JetKVM over plain HTTP at its other way, HTTPS at its own host, where
    // a JetKVM answered: to what shows what that answer showed, by the wall's own other way.
    if (overHttps) {
        if (const std::optional<OwnKvm> onto = ontoHttps(*known, *overHttps, m_paces.jetkvm.otherWay);
            onto && onto->address == address.toString(QUrl::FullyEncoded)) {
            // (Not onto what shows the certificate another KVM of the wall is known by: that is the other one, also
            // where Windows trusts that certificate there. From the third reading of the twins, L5.)
            if (const std::optional<OwnKvm> twin = anotherKnownBy(id, overHttps->shown)) {
                return sameDevice(*twin);
            }
            const OneSignIn::Where where{
                address, user, onto->knownByCertificate, onto->certificate, onto->number, {}, 0, ServerPlace{}};
            QString kept = keptPasswordOf(m_secrets, *known);
            const WipedOnLeaving overKept(kept);
            return OneSignIn::of(known->kind, where, kept, paces, twins);
        }
    }
    if (const std::optional<base::Error> refusal = keptPasswordStaysBehind(id, address)) {
        return *refusal;
    }
    // By a driver of its family, held to what the KVM is known by: its certificate, a JetKVM's number (J5), and a
    // controller's to the server it is kept by (another server there is not sent the kept password where its
    // controller's number tells it).
    const OneSignIn::Where where{address,
                                 user,
                                 known->knownByCertificate,
                                 known->certificate,
                                 markHeldTo(*known),
                                 known->node,
                                 known->vmid,
                                 known->serverPlace,
                                 twoFactor.value_or(known->twoFactor)};
    // (What was read is written over once the sign-in's driver has its own copy. F5.)
    QString kept = keptPasswordOf(m_secrets, *known);
    const WipedOnLeaving overKept(kept);
    return OneSignIn::of(known->kind, where, kept, paces, twins);
}

QString LocalWall::markHeldTo(const OwnKvm& kvm)
{
    return kvm.kind == "redfish"_L1 || kvm.kind == "proxmox"_L1 || kvm.kind == "amt"_L1 ? kvm.machine : kvm.number;
}

std::optional<base::Error> LocalWall::keptPasswordStaysBehind(const QString& id, const QUrl& address) const
{
    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& one) { return one.id == id; });
    if (known == kvms().end()) {
        return unknown();
    }
    // Where it would be signed in to, known as it is known. (One address is written one way, so
    // the same text it is: kvm::addressFrom.)
    OwnKvm there = *known;
    there.address = address.toString(QUrl::FullyEncoded);
    if (!keptPasswordMayGoTo(there, *known)) {
        return passwordNeeded();
    }
    // Nor a guest's token to a Proxmox whose guests on the wall know it otherwise (7-C1).
    if (const std::optional<OwnKvm> guest = knownOtherwiseByItsGuests(kvms(), address, *known)) {
        return tokenStaysBehind(*guest);
    }
    return std::nullopt;
}

bool LocalWall::ask(Held& one)
{
    if (one.asking != 0) {
        return true;
    }
    if (m_clock.elapsed() < one.askAgainAt) {
        return false;
    }
    const auto known = std::ranges::find_if(kvms(), [&one](const OwnKvm& kvm) { return kvm.id == one.id; });
    if (known == kvms().end()) {
        return false;
    }
    if (!savedFor(*known)) {
        // Said to be known by a certificate, and names none that is one: there is nothing to
        // hold a line to, and nothing is asked. Its card says what to do, as its driver would
        // (and the wall says by itself that it does, the first time).
        base::Error why = certificateNotRead();
        if (saysAnother(one.saidWhenAsked, why)) {
            noteThatOneCameToSomething();
        }
        one.saidWhenAsked = std::move(why);
        one.waitsToBeAsked = false;
        return false;
    }
    if (known->kind == "vnc"_L1) {
        // A VNC server is asked nothing beside its own connection, as the web asks none: its RFB greeting is the
        // asking, before which nothing that says who asks goes, and its password goes only as the answer to the
        // challenge of what greeted as RFB and asked for VNC authentication (a vncs:// one's only on a line held to
        // its certificate). So it has a driver with its password from here on.
        one.waitsToBeAsked = false;
        one.asked = true;
        one.saidWhenAsked.reset();
        letGo(one, connecting());
        QString kept = keptPasswordOf(m_secrets, *known);
        const WipedOnLeaving overKept(kept);
        one.device = driverFor(one, *known, kept);
        listenTo(one);
        one.device->look();
        return false;
    }
    if (!hasRoomToAsk()) {
        // No place is free, or as many askings are under way as there may be: this one waits
        // its turn.
        return false;
    }
    one.waitsToBeAsked = false;
    one.asking = ++m_asked;
    m_askingsOut.insert(one.asking);
    // It holds a place for a short while. What has not ended by then goes on without it.
    m_inAPlace.insert(one.asking);
    if (m_own.holdsAPlace) {
        // (A test's: it says when the hold is over.)
        m_own.holdsAPlace(one.id, [here = QPointer<LocalWall>(this), number = one.asking] {
            if (here != nullptr) {
                here->leavesItsPlace(number);
            }
        });
    } else {
        QTimer::singleShot(std::max(0, m_own.placeHeldMs), this,
                           [this, number = one.asking] { leavesItsPlace(number); });
    }
    // On lines that are held to what the KVM is known by, as its driver's are: what shows
    // another certificate than the one it came with, or one that Windows does not trust where
    // it is known by Windows' word, hears nothing, not the three questions either.
    const OwnKvm& askedAs = *known;
    if (m_probe == nullptr) {
        m_probe = std::make_unique<KvmProbe>(askingPace(m_paces));
    }
    if (askedAs.kind == "redfish"_L1 && m_serverProbe == nullptr) {
        m_serverProbe = std::make_unique<KvmProbe>(serverAskingPace(m_paces));
    }
    KvmProbe& probe = askedAs.kind == "redfish"_L1 ? *m_serverProbe : *m_probe;
    // A JetKVM over plain HTTP: its HTTPS at its own host is asked beside the three questions, the
    // JetKVM's question alone (design 3.5: before the first sign-in of a run). The asking has ended once
    // both have answered.
    std::optional<QUrl> overHttps;
    // (At its first asking, and then no more often than a driver asks it while it is away.)
    const bool overHttpsDue = !one.overHttpsAskedAt || one.heldBackByTwin ||
                              m_clock.elapsed() - *one.overHttpsAskedAt >= std::max(0, m_paces.jetkvm.wayWhenDownMs);
    if (askedAs.kind == "jetkvm"_L1 && QUrl(askedAs.address).scheme() == "http"_L1 && m_paces.jetkvm.otherWay &&
        overHttpsDue) {
        overHttps = m_paces.jetkvm.otherWay(QUrl(askedAs.address));
        if (overHttps && (overHttps->scheme() != "https"_L1 || overHttps->host() != QUrl(askedAs.address).host())) {
            overHttps.reset();
        }
    }
    struct Answers {
        std::optional<KvmProbe::Found> atItsAddress;
        std::optional<KvmProbe::Found> overHttps;
        int out = 1;
    };
    auto answers = std::make_shared<Answers>();
    answers->out = overHttps ? 2 : 1;
    const auto oneAnswered = [this, here = QPointer<LocalWall>(this), id = one.id, number = one.asking, askedAs,
                              answers] {
        if (--answers->out > 0) {
            return;
        }
        // There is room for one more, whoever the answer is still for: the next that wait are asked.
        // (Whoever is told what was found may do anything.)
        m_askingsOut.remove(number);
        m_inAPlace.remove(number);
        wasAsked(id, number, askedAs, answers->atItsAddress.value_or(KvmProbe::Found{}), answers->overHttps);
        if (here != nullptr) {
            askThoseThatWait();
        }
    };
    probe.askAsKnown(QUrl(askedAs.address), KvmProbe::Known{askedAs.knownByCertificate, askedAs.certificate},
                     [answers, oneAnswered](const KvmProbe::Found& found) {
                         answers->atItsAddress = found;
                         oneAnswered();
                     });
    if (overHttps) {
        one.overHttpsAskedAt = m_clock.elapsed();
        m_probe->askForAJetKvm(*overHttps, [answers, oneAnswered](const KvmProbe::Found& found) {
            answers->overHttps = found;
            oneAnswered();
        });
    }
    return true;
}

bool LocalWall::hasRoomToAsk() const
{
    return m_inAPlace.size() < std::max(1, m_own.askedAtOnce) && m_askingsOut.size() < std::max(1, m_own.askedInAll);
}

void LocalWall::askThoseThatWait()
{
    // Those first that were never asked in vain, in the wall's order: a KVM that waits for its
    // first asking does not wait behind the second asking of one that was not found. (Nor
    // behind the first asking of one that is off, for longer than that one holds its place:
    // leavesItsPlace.)
    for (Held& one : m_held) {
        if (!hasRoomToAsk()) {
            return;
        }
        if (!one.asked && one.waitsToBeAsked && one.askedInVain == 0) {
            static_cast<void>(ask(one));
        }
    }
    // Then those that were asked in vain: the one first that has been due for the longest, and
    // NOT in the wall's order. Where more of them stay off than can be asked at once, the
    // first of the wall are due again each time before the last have had their turn: in the
    // wall's order those at the end were never asked a second time, and said "nothing answers"
    // for ever, also once they were well again. By turns, each is asked again, later the more
    // of them there are.
    std::vector<Held*> again;
    for (Held& one : m_held) {
        if (!one.asked && one.waitsToBeAsked && one.askedInVain > 0) {
            again.push_back(&one);
        }
    }
    std::ranges::stable_sort(again, {}, [](const Held* one) { return one->askAgainAt; });
    for (Held* one : again) {
        if (!hasRoomToAsk()) {
            return;
        }
        static_cast<void>(ask(*one));
    }
}

void LocalWall::leavesItsPlace(quint64 number)
{
    if (!m_inAPlace.remove(number)) {
        // It has ended meanwhile, as the asking of a KVM that is well does.
        return;
    }
    // Still out, and its place is another's from here on: it goes on for as long as an asking
    // may take, which is the time the KVM's driver would give the KVM, and counts among all
    // that are under way until it has ended. Whoever waits for it waits no longer: the KVM is
    // told as it was last known, and the wall says when it has come to something.
    const auto asked = std::ranges::find_if(m_held, [number](const Held& one) { return one.asking == number; });
    const QList<std::function<void()>> waiting =
        asked == m_held.end() ? QList<std::function<void()>>() : std::exchange(asked->afterAsking, {});
    askThoseThatWait();
    // (Last: whoever is told may do anything.)
    for (const std::function<void()>& tell : waiting) {
        tell();
    }
}

void LocalWall::wasAsked(const QString& id, quint64 number, const OwnKvm& askedAs, const KvmProbe::Found& found,
                         const std::optional<KvmProbe::Found>& overHttps)
{
    Held* one = held(id);
    if (one == nullptr || one->asking != number) {
        // Taken off the wall meanwhile, or another to ask by now: what was asked is nobody's.
        return;
    }
    one->asking = 0;
    const QList<std::function<void()>> waiting = std::exchange(one->afterAsking, {});
    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& kvm) { return kvm.id == id; });
    const bool asItIs = known != kvms().end() && known->address == askedAs.address &&
                        known->knownByCertificate == askedAs.knownByCertificate &&
                        known->certificate == askedAs.certificate;
    // A JetKVM over plain HTTP that answers over HTTPS at its own host (with `isSetup`): followed there
    // before any driver has its password. That answer is its asking (design 3.5), and it is held to what
    // it showed there from then on. Where that cannot be saved, on as its plain way's answer says.
    const std::optional<OwnKvm> movedOnto =
        asItIs && overHttps ? ontoHttps(*known, *overHttps, m_paces.jetkvm.otherWay) : std::nullopt;
    if (movedOnto && overHttps) {
        one->asked = true;
        // (Not followed onto what shows the certificate another KVM of the wall is known by: that is held back below,
        // as whatever else its HTTPS showed.)
        const base::Result<bool> came = followOntoHttps(id, QUrl(known->address), QUrl(movedOnto->address), *overHttps);
        if (came.ok() && came.value()) {
            if (Held* followed = held(id)) {
                followed->heldBackByTwin = false;
                markHeldFor(id, QString());
                followed->waitsToBeAsked = false;
                followed->saidWhenAsked.reset();
                followed->askedInVain = 0;
                // And it is looked at there and then (listenTo says when that look has ended).
                followed->device->look();
            }
            for (const std::function<void()>& tell : waiting) {
                tell();
            }
            return;
        }
        one->asked = false;
    }
    // Its HTTPS was asked this time, and did not take it there. What that line showed, whatever it answered (a
    // JetKVM's answer, an error, an answer past its time, a page that is no JetKVM's): the certificate another KVM of
    // the wall is known by is that one, and this one is held back: this asking did not find it, whatever its plain
    // way says, and no password goes there in the clear. Also at its first asking after a start. Held back, it is let
    // go of that only where its HTTPS showed one no other KVM of the wall is known by, or nothing listens there; in
    // doubt (something listens, and showed nothing), it stays held, as kvm::wayOf takes what listens for something
    // (from the second reading of the twins, MEDIUM), for as long as a KVM of the wall is known by that certificate
    // (outside review 2, 4.3). A start keeps the hold (heldFor; from the third reading, L2): in doubt at its first
    // asking, it stays held.
    bool holdLifted = false;
    if (overHttps && asItIs) {
        // (The one rule for what holds it back, judgeItsHttps's: twinBehind.)
        if (const std::optional<OwnKvm> twin = twinBehind(id, *overHttps)) {
            heldBackForItsTwin(*one, *twin);
            // (A held KVM is looked at again by an asking like this one: where it showed a certificate, the hold is
            // made for that one from now on, as a look of a driver's does: heldBackOnALook. The outside re-check of
            // 0.2.1, n2.4.)
            if (!overHttps->shown.isEmpty()) {
                markWhatTheHoldWasShown(id, twin->certificate);
            }
            for (const std::function<void()>& tell : waiting) {
                tell();
            }
            return;
        }
        holdLifted = std::exchange(one->heldBackByTwin, false);
    }
    // (What it was found to be, against the family it is kept as: a KVM of one family that answers
    // as another is not the one.)
    const std::optional<KvmProbe::Kind> family = asItIs ? kvm::foundAs(known->kind) : std::nullopt;
    if (family && found.kind == *family && !found.refused) {
        // What answers there is the KVM, by what it is known by, and says that it is one of the
        // family: from here on it has a driver with its password. Of a KVM over HTTPS that is
        // noted, so that it is asked once (written down a short while later, with what else the
        // wall notes by itself; where the program ends before that, it is asked again at the
        // next start). Of one over plain HTTP nothing is kept: it is asked in every run.
        one->asked = true;
        one->waitsToBeAsked = false;
        one->saidWhenAsked.reset();
        OwnKvm asked = *known;
        asked.askedWhatItIs = keepsThatItWasAsked(asked);
        if (asked.askedWhatItIs != known->askedWhatItIs) {
            QList<OwnKvm> with = kvms();
            with[known - kvms().begin()] = asked;
            // (The list is another from here on: the KVM as it stood there is not looked at.)
            noteByItself(with, m_settings.remembered().kvmCertificates);
        }
        letGo(*one, connecting());
        // (What was read is written over once the driver has its own copy. F5.)
        QString kept = keptPasswordOf(m_secrets, asked);
        const WipedOnLeaving overKept(kept);
        one->device = driverFor(*one, asked, kept);
        listenTo(*one);
        // Its HTTPS was asked by this asking a moment ago: the driver asks it at its own pace, not at once. Not where
        // that asking has just let go of a hold: the driver asks it at its first look, and so looks once more.
        if (overHttps && !holdLifted) {
            if (auto* jet = qobject_cast<JetKvmDevice*>(one->device.get())) {
                jet->otherWayAskedJustNow();
            }
        }
        // And it is looked at there and then: how it is, is known when the wall is next asked,
        // and the wall says by itself when that look has ended (listenTo).
        one->device->look();
    } else if (asItIs) {
        // Not the KVM, or nothing: said on its card, with its password where it was. Asked
        // again later, and later each time, as a driver leaves a KVM alone that is away.
        base::Error why = notTheKvm(found, known->kind, kvm::AskedAt::ItsAddress, QUrl(known->address).host());
        // Where its card says another thing for that than it did, the wall says so by itself.
        // (Not at every asking of a KVM that stays away: nothing has come of that.)
        if (saysAnother(one->saidWhenAsked, why)) {
            noteThatOneCameToSomething();
        }
        one->saidWhenAsked = std::move(why);
        ++one->askedInVain;
        const qint64 rest = qint64{m_paces.kvmd.holdMs} << std::min(one->askedInVain - 1, 10);
        one->askAgainAt = m_clock.elapsed() + std::min<qint64>(m_paces.kvmd.longestHoldMs, rest);
    }
    // A hold let go of: and so is what was kept of it for the next start. (Last: the list is another from here on.)
    if (holdLifted) {
        markHeldFor(id, QString());
    }
    // (Changed while it was asked: nothing was learned of the KVM as it is, and it is asked anew.)
    for (const std::function<void()>& tell : waiting) {
        tell();
    }
}

base::Error LocalWall::whyNothingYet(const Held& one)
{
    // Not asked yet, and no asking has found anything amiss: as a driver that was only just
    // made says it, "asking again soon is the thing to do". A wall asks for the picture of each
    // of its KVMs as soon as it is shown, a second before or after the KVM was asked what it
    // is; told "not asked yet" for that, it leaves the KVM alone for seconds as one whose
    // picture failed, and a wall that is well had its pictures that much later at its start.
    return one.saidWhenAsked ? notAskedYet() : connecting();
}

Status LocalWall::howItIsUnasked(const Held& one) const
{
    Status status;
    if (!one.saidWhenAsked) {
        // Not asked yet, or being asked for the first time: as any KVM is that has not answered
        // once, "connecting", and nothing else. Nothing is wrong with it, and its card does not
        // read as if something were: every KVM of a wall that is well stands here for a moment
        // at the first start, and one that is slow to let a line in for some seconds. (The
        // sentence for a KVM that was not asked yet stood here once, under "connecting". It is
        // for whoever asks something of such a KVM that cannot be done yet: notAskedYet.)
        return status;
    }
    // As a driver's look says each of these: what does not answer is away, and everything else
    // (a certificate that is not the KVM's, something that is no KVM) is for whoever sits here
    // to look at.
    const base::Error& why = *one.saidWhenAsked;
    status.state = why.code == "unreachable" ? u"offline"_s : u"error"_s;
    status.errorCode = QString::fromStdString(why.code);
    status.errorMessage = QString::fromStdString(why.message);
    return status;
}

bool LocalWall::followedOntoHttps(const QString& id) const
{
    const auto known = std::ranges::find_if(kvms(), [&id](const OwnKvm& one) { return one.id == id; });
    const QString followedTo = m_settings.remembered().kvmsFollowedOntoHttps.value(id);
    return known != kvms().end() && !followedTo.isEmpty() && followedTo == known->address;
}

void LocalWall::setView(const QString& machine, const QString& view, const QString& /*target*/,
                        std::function<void(base::Result<QString>)> done)
{
    // A PC with Intel AMT put in another of its three views (the web's PUT .../view): kept with its card (amt_view, in
    // the file only where it is not "stills": settings.cpp), and its driver told at once, which lets go of a session
    // the view holds no more. (A wall that names no machine has no use for the `target` of a window.)
    const auto kvm = std::ranges::find_if(kvms(), [&machine](const OwnKvm& known) { return known.id == machine; });
    Held* one = held(machine);
    if (kvm == kvms().end() || one == nullptr || kvm->kind != "amt"_L1) {
        later([done = std::move(done)] { done(base::Error{"not_found", "No PC with Intel AMT is on this wall."}); });
        return;
    }
    if (!isAmtView(view)) {
        later([done = std::move(done)] {
            done(base::Error{"invalid", "A PC with Intel AMT is shown as health only, stills or live KVM"});
        });
        return;
    }
    if (kvm->amtView != view) {
        QList<OwnKvm> with = kvms();
        with[kvm - kvms().begin()].amtView = view;
        if (const base::Result<void> kept = remember(with, "Its view"); !kept) {
            later([done = std::move(done), error = kept.error()] { done(error); });
            return;
        }
    }
    if (auto* const pc = qobject_cast<AmtDevice*>(one->device.get())) {
        pc->setView(view);
    }
    emit changed();
    later([done = std::move(done), view] { done(view); });
}

void LocalWall::setOpenIn(const QString& machine, const OpenIn& typed, const QString& ownMark,
                          std::function<void(base::Result<OpenIn>)> done)
{
    const auto kvm = std::ranges::find_if(kvms(), [&machine](const OwnKvm& known) { return known.id == machine; });
    if (kvm == kvms().end()) {
        later([done = std::move(done)] { done(unknown()); });
        return;
    }
    if (!ownMark.isEmpty() && markOf(*kvm) != ownMark) {
        later([done = std::move(done)] { done(base::Error{notWhereItWas, notWhereItWasSaid}); });
        return;
    }
    const base::Result<OpenIn> links = openInChecked(typed);
    if (!links) {
        // (A sentence of its own here, as the web's box shows it: a capital, and a full stop.)
        QString why = QString::fromStdString(links.error().message);
        why = why.left(1).toUpper() + why.mid(1) + u'.';
        later([done = std::move(done), why] { done(base::Error{"invalid", why.toStdString()}); });
        return;
    }
    if (kvm->openIn != links.value()) {
        QList<OwnKvm> with = kvms();
        with[kvm - kvms().begin()].openIn = links.value();
        if (const base::Result<void> kept = remember(with, "Its Open in links"); !kept) {
            later([done = std::move(done), error = kept.error()] { done(error); });
            return;
        }
        emit changed();
    }
    later([done = std::move(done), kept = links.value()] { done(kept); });
}

// NOLINTNEXTLINE(performance-unnecessary-value-param): its own copy of the code, which is written over
void LocalWall::typeCode(const QString& machine, QString code, const QString& /*target*/, const QString& ownMark,
                         std::function<void(base::Result<void>)> done)
{
    const WipedOnLeaving overIt(code);
    const auto refuse = [this, &done](base::Error why) {
        later([done = std::move(done), why = std::move(why)] { done(why); });
    };
    const auto kvm = std::ranges::find_if(kvms(), [&machine](const OwnKvm& known) { return known.id == machine; });
    const Held* one = held(machine);
    if (kvm == kvms().end() || one == nullptr) {
        refuse(unknown());
        return;
    }
    // (The KVM its box was opened for: where an edit has made it another since, its code goes nowhere.)
    if (!ownMark.isEmpty() && markOf(*kvm) != ownMark) {
        refuse({notWhereItWas, notWhereItWasSaid});
        return;
    }
    auto* const driver = qobject_cast<KvmdDevice*>(one->device.get());
    if (driver == nullptr) {
        refuse({"not_offered", "This KVM is not set to ask for a two-factor code."});
        return;
    }
    if (!one->asked) {
        // (Nothing of a sign-in goes to what was never asked what it is.)
        refuse(whyNothingYet(*one));
        return;
    }
    driver->signInWithCode(std::exchange(code, QString()), std::move(done));
}

void LocalWall::sawNote(const QString& machine)
{
    Remembered with = m_settings.remembered();
    if (!with.kvmsFollowedOntoHttps.remove(machine)) {
        return;
    }
    m_settings.note(with);
    // (Written soon, as what the wall notes by itself: whoever saw it did nothing to the wall.)
    noteByItself(with.kvms, with.kvmCertificates);
    emit changed();
}

bool LocalWall::wasAskedWhatItIs(const QString& id) const
{
    const auto found = std::ranges::find_if(m_held, [&id](const Held& one) { return one.id == id; });
    return found != m_held.end() && found->asked;
}

std::optional<QUrl> LocalWall::sentOnToHttps(const QString& id) const
{
    const auto found = std::ranges::find_if(m_held, [&id](const Held& one) { return one.id == id; });
    if (found == m_held.end() || found->asked || !found->saidWhenAsked) {
        return std::nullopt;
    }
    return kvm::httpsOffered(*found->saidWhenAsked);
}

base::Error LocalWall::notAskedYet()
{
    return {"not_asked_yet", words("This device has not been asked yet what it is. Nothing is sent to it, and no "
                                   "password goes anywhere, before what answers at its address has said that it is a "
                                   "KVM.")
                                 .toStdString()};
}

base::Error LocalWall::notTheKvm(const KvmProbe::Found& found, const QString& family, kvm::AskedAt at,
                                 const QString& host)
{
    if (found.refused) {
        switch (*found.refused) {
        case kvm::Objected::Changed:
            return certificateChanged();
        case kvm::Objected::BySigner:
            return {"cert_invalid", kvm::bySignerSentence(host)};
        case kvm::Objected::Untrusted:
            return certificateNotTrustedAndNothingSent();
        case kvm::Objected::ChainNotSent:
            return chainNotSentAndNothingSent();
        case kvm::Objected::PassedOver:
            break;
        }
    }
    if (found.kind == KvmProbe::Kind::NotAsked) {
        return damagedTls();
    }
    // (Of its own family, and not refused, it is the KVM, and this is not asked of it: whoever would
    // anyway is told what is told of nothing.)
    const std::optional<KvmProbe::Kind> its = kvm::foundAs(family);
    if (found.kind == KvmProbe::Kind::Nothing || (its && found.kind == *its)) {
        return {"unreachable", words("Nothing answers at this address. No password is sent there before a KVM has "
                                     "answered.")
                                   .toStdString()};
    }
    if (found.kind == KvmProbe::Kind::SomethingElse && found.sentOnTo) {
        // Its plain address sends everybody on to HTTPS at the same host: said with that address, as it is made
        // (kvm::httpsOnly), for the box that offers it. Nothing goes there by itself, and no password went.
        return kvm::httpsOnly(*found.sentOnTo);
    }
    if (found.saidByAGatewayAlone) {
        // All that answered was a gateway, saying that what is behind it does not answer: a
        // reverse proxy before a KVM that restarts, a tunnel whose far end is away. That may
        // well be a KVM that is away, and is said as an address where nothing answers is
        // ("unreachable": offline on its card, and asked again as that is), in a sentence that
        // says who answered and who did not. "Not a KVM" would be untrue of such a one, and
        // reads as if somebody had added the wrong thing. What is behind it is not known, and
        // the sentence does not say that it is a KVM: a web server that is being mended says
        // 503 at an address that was mistyped, too.
        return {"unreachable", words("Only a gateway answers at this address, and it says that what is behind it "
                                     "does not answer just now. No password was sent.")
                                   .toStdString()};
    }
    // (The sentence a box that adds a KVM has for it, ended as a sentence, and one more. "No
    // password", and not "its password": a KVM that was taken without one has none. A KVM of the
    // other family that this program speaks to is another KVM than this one, and said to be.)
    base::Error why = kvm::familyOf(found.kind).isEmpty() ? kvm::whyNotSignedInTo(found.kind)
                                                          : kvm::ofAnotherFamily(found.kind, family, at);
    if (!why.message.ends_with('.')) {
        why.message += '.';
    }
    why.message += ' ' + words("No password was sent to it.").toStdString();
    return why;
}

QString LocalWall::certificateOf(const QString& id) const
{
    return m_settings.remembered().kvmCertificates.value(id);
}

QList<base::Result<QString>> LocalWall::takeFromAFile(const QList<FromAFile>& those)
{
    // The list as it would be, with each that is taken; and what was kept in the store for
    // them, to be taken out again where the list cannot be written down.
    QList<OwnKvm> with = kvms();
    QHash<QString, QString> certificates = m_settings.remembered().kvmCertificates;
    // And the marks of those for which a password is kept, which are written with them.
    QSet<QString> marks = m_settings.remembered().kvmPasswordsKept;
    QList<base::Result<QString>> came;
    QList<qsizetype> taken; // their places in `came`
    QList<OwnKvm> tookIn;
    QList<bool> wrote; // for each of them: whether its password was written (a row without one writes nothing)
    // What each password was kept as, written over when this is left (KeptAs): held in one place
    // each, never moved, until then.
    std::list<KeptAs> keptAs;
    // Who is at which host, who is known by which certificate, and who gives which number for
    // itself (twinOf), of the wall and of those that were just taken: a list of two thousand is not
    // held against two thousand one by one, with every address read anew for every pair.
    QHash<QString, QList<Place>> atHost;
    QHash<QByteArray, qsizetype> knownBy; // where in `with`
    QHash<QString, qsizetype> givesNumber;
    // And by what a certificate says where a VNC server is one of the two (certificateSaysSo), of those that are not
    // to stay beside a twin: the VNC servers, and the others.
    QHash<QByteArray, qsizetype> saidByAVncServer;
    QHash<QByteArray, qsizetype> saidByAnother;
    // And the PCs with Intel AMT by their number, of each way, whatever they were kept beside (otherWayOfTheSamePc).
    QHash<QString, qsizetype> pcOverTls;
    QHash<QString, qsizetype> pcInTheClear;
    // (A server's controller is no twin by a certificate, whichever of the two, nor a Proxmox guest, whose Proxmox's
    // certificate is every guest's of it, nor a VNC server, whose certificate says it: sameCertificate. Review c9b-1,
    // M1; 6.5.)
    const auto byCertificate = [](const OwnKvm& kvm) {
        return kvm.knownByCertificate && kvm.kind != "redfish"_L1 && kvm.kind != "proxmox"_L1;
    };
    const auto twinByCertificate = [&byCertificate](const OwnKvm& kvm) {
        return byCertificate(kvm) && kvm.kind != "vnc"_L1;
    };
    // And how the Proxmox guests at each host know their Proxmox, each Proxmox each way once (waysOfItsProxmox): the
    // first guest known so. Of a guest, the first of its Proxmox's that knows it otherwise, where none knows it so.
    QHash<QString, QList<OwnKvm>> guestsAt;
    const auto knownOtherwiseThere = [&guestsAt](const OwnKvm& kvm) -> std::optional<OwnKvm> {
        const auto there = guestsAt.constFind(placeOf(kvm).host);
        if (there == guestsAt.constEnd()) {
            return std::nullopt;
        }
        const QList<qsizetype> ways = waysOfItsProxmox(*there, kvm);
        if (ways.isEmpty() ||
            std::ranges::any_of(ways, [&there, &kvm](qsizetype way) { return knownTheSameWay(there->at(way), kvm); })) {
            return std::nullopt;
        }
        return there->at(ways.first());
    };
    const auto note = [&atHost, &knownBy, &givesNumber, &saidByAVncServer, &saidByAnother, &pcOverTls, &pcInTheClear,
                       &byCertificate, &twinByCertificate, &guestsAt](const OwnKvm& kvm, qsizetype index) {
        const Place place = placeOf(kvm);
        atHost[place.host].append(place);
        if (kvm.kind == "proxmox"_L1) {
            QList<OwnKvm>& guests = guestsAt[place.host];
            const auto knownSo = [&guests, &kvm](qsizetype way) { return knownTheSameWay(guests.at(way), kvm); };
            if (std::ranges::none_of(waysOfItsProxmox(guests, kvm), knownSo)) {
                guests.append(kvm);
            }
        }
        if (twinByCertificate(kvm) && !knownBy.contains(kvm.certificate)) {
            knownBy.insert(kvm.certificate, index);
        }
        if (byCertificate(kvm) && !isKeptBeside(kvm)) {
            QHash<QByteArray, qsizetype>& said = kvm.kind == "vnc"_L1 ? saidByAVncServer : saidByAnother;
            if (!said.contains(kvm.certificate)) {
                said.insert(kvm.certificate, index);
            }
        }
        if (!kvm.number.isEmpty() && !isKeptBeside(kvm) && !givesNumber.contains(kvm.number)) {
            givesNumber.insert(kvm.number, index);
        }
        if (const std::optional<bool> overTls = overTlsAsAPc(kvm)) {
            QHash<QString, qsizetype>& ofItsWay = *overTls ? pcOverTls : pcInTheClear;
            if (!ofItsWay.contains(kvm.number)) {
                ofItsWay.insert(kvm.number, index);
            }
        }
    };
    for (qsizetype index = 0; index < with.size(); ++index) {
        note(with.at(index), index);
    }
    // And where the KVMs are that the settings keep and this build does not read, once.
    QList<Place> keptPlaces;
    for (const OwnKvm& kept : keptAside()) {
        keptPlaces.append(placeOf(kept));
    }
    // And the hosts with a card over TLS at an engine's TLS port, of the wall and of all that is handed over, wherever
    // among it: a PC with Intel AMT over plain HTTP is not taken at one (X2, T27 as Add holds it).
    QSet<QString> overTls;
    for (const OwnKvm& kvm : std::as_const(with)) {
        if (const std::optional<QString> host = overTlsAtAnEngine(kvm.address)) {
            overTls.insert(*host);
        }
    }
    for (const FromAFile& one : those) {
        if (const std::optional<QString> host = overTlsAtAnEngine(one.kvm.address)) {
            overTls.insert(*host);
        }
    }
    for (const FromAFile& one : those) {
        OwnKvm kvm = one.kvm;
        // Nothing was asked at its address, whatever stands in what was handed in. (A Proxmox guest is asked by its
        // driver, before its first sign-in and every one after: keepsThatItWasAsked says how; it is taken as one
        // asked, over HTTPS alone.)
        kvm.askedWhatItIs = askedByItsDriver(kvm) && keepsThatItWasAsked(kvm);
        // (Nor did a driver of it replace a boot order here: that is the wall's own to note.)
        kvm.bootOrderWas.reset();
        // (Only of a family this build speaks to: one of another would be written and not read back.)
        if (!OwnKvm::namesAFamily(kvm.kind)) {
            came.append(base::Result<QString>(
                base::Error{"invalid", "This program does not speak to that family of device itself."}));
            continue;
        }
        if (with.size() + m_settings.remembered().kvmsItDoesNotRead.size() >= Remembered::mostKvms) {
            came.append(base::Result<QString>(base::Error{"too_many", "This wall is full."}));
            continue;
        }
        if (const std::optional<base::Error> refusal = notAnAddressOf(kvm)) {
            came.append(base::Result<QString>(*refusal));
            continue;
        }
        // A PC with Intel AMT is known by one number, the PC its card is held to (T31). One that would know none and
        // not be held to its engine's own certificate is not taken, whoever hands it over: nothing would tell its PC
        // from another that answers there, and its driver would send it nothing (T24). In words of its own: the file
        // names no number for it, and nothing was asked (X3).
        if (kvm.kind == "amt"_L1) {
            kvm.number = kvm.machine;
            if (kvm.machine.isEmpty() &&
                !AmtDevice::heldToItsOwnCertificate(QUrl(kvm.address), kvm.knownByCertificate, kvm.certificate)) {
                came.append(base::Result<QString>(base::Error{"invalid", AmtDevice::notTakenUnheld().toStdString()}));
                continue;
            }
        }
        // Never twice: not where a KVM of the wall is, or one that was just taken from this
        // list; and not as the twin of one of those, which is that KVM under another address.
        const Place place = placeOf(kvm);
        const QList<Place> thereAlready = atHost.value(place.host);
        if (std::ranges::any_of(thereAlready, [&place](const Place& known) { return atOnePlace(known, place); })) {
            came.append(base::Result<QString>(onTheWall()));
            continue;
        }
        if (std::ranges::any_of(keptPlaces, [&place](const Place& kept) { return atOnePlace(kept, place); })) {
            came.append(base::Result<QString>(keptThere()));
            continue;
        }
        if (const auto twin = knownBy.constFind(kvm.certificate);
            twinByCertificate(kvm) && twin != knownBy.constEnd()) {
            came.append(base::Result<QString>(sameDevice(with.at(*twin))));
            continue;
        }
        // A PC with Intel AMT whose card of the other way is there, over TLS beside over plain HTTP: whatever the file
        // says of keeping both (3-V1).
        if (const std::optional<bool> itsWay = overTlsAsAPc(kvm)) {
            const QHash<QString, qsizetype>& ofTheOther = *itsWay ? pcInTheClear : pcOverTls;
            if (const auto other = ofTheOther.constFind(kvm.number); other != ofTheOther.constEnd()) {
                came.append(base::Result<QString>(notBothWays(with.at(*other))));
                continue;
            }
        }
        // (By what a certificate says, where one of the two is a VNC server and neither is to stay beside its twin: as
        // twinOf, 6.5.)
        if (byCertificate(kvm) && !isKeptBeside(kvm)) {
            const auto byAVncServer = saidByAVncServer.constFind(kvm.certificate);
            const auto byAnother = saidByAnother.constFind(kvm.certificate);
            if (byAVncServer != saidByAVncServer.constEnd() ||
                (kvm.kind == "vnc"_L1 && byAnother != saidByAnother.constEnd())) {
                came.append(base::Result<QString>(sameDevice(
                    with.at(byAVncServer != saidByAVncServer.constEnd() ? *byAVncServer : *byAnother), true)));
                continue;
            }
        }
        if (const auto twin = givesNumber.constFind(kvm.number);
            !kvm.number.isEmpty() && !isKeptBeside(kvm) && twin != givesNumber.constEnd()) {
            came.append(base::Result<QString>(sameDevice(with.at(*twin), true)));
            continue;
        }
        // A guest of a Proxmox the wall knows, or one just taken knows, known otherwise than its guests there know it:
        // one more way in to that Proxmox, which every listing of its guests would try, and its token would go to what
        // shows that there. Only a yes to what shows there adds a way. (Held to the wall as it grows, whatever it was
        // when the file was laid out: WallExchange. The second security review of 0.3.0, 7-C1.)
        if (const std::optional<OwnKvm> guest = knownOtherwiseThere(kvm)) {
            came.append(base::Result<QString>(knownOtherwiseThanItsGuests(*guest)));
            continue;
        }
        // A PC with Intel AMT over plain HTTP at a host whose PC is over TLS, on the wall or among what is handed over:
        // not taken, before anything of it is kept (X2).
        if (const std::optional<QString> host = engineInTheClear(kvm); host && overTls.contains(*host)) {
            came.append(base::Result<QString>(notTakenBesideTls()));
            continue;
        }
        const std::optional<QByteArray> lines = savedFor(kvm);
        if (!lines) {
            came.append(base::Result<QString>(certificateNotRead()));
            continue;
        }
        base::Result<QString> drawn = newId(with, m_settings.remembered().kvmsItDoesNotRead, m_secrets);
        if (!drawn) {
            came.append(base::Result<QString>(notSaved("This device", drawn.error())));
            continue;
        }
        kvm.id = drawn.value();
        const QString secret = secretOf(kvm.id);
        if (one.password.isEmpty()) {
            // Taken without one: its card asks for it. Nothing is written for it, and nothing is forgotten: the store
            // held no record under this id when it was drawn (newId), and one that stands there by now is not this
            // card's to take out, nor to take out again where the batch is not kept (the seventh re-check of the
            // outside review of 0.2.1, x2.5).
            marks.remove(kvm.id);
        } else if (const base::Result<void> kept =
                       m_secrets.keep(secret, keptAs.emplace_back(*lines, one.password).bytes());
                   !kept) {
            // Where Windows will not keep its password, this one is not taken; the others are.
            came.append(base::Result<QString>(notSaved("This device", kept.error())));
            continue;
        } else {
            marks.insert(kvm.id);
        }
        // The certificate itself, where it is the one the KVM is to be known by; another is
        // none of this KVM's, and is dropped.
        if (kvm.knownByCertificate && !one.certificatePem.isEmpty()) {
            const std::optional<exchange::KeptCertificate> kept = exchange::certificateFrom(one.certificatePem);
            if (kept && kept->sha256 == kvm.certificate) {
                certificates.insert(kvm.id, kept->pem);
            }
        }
        with.append(kvm);
        note(kvm, with.size() - 1);
        tookIn.append(kvm);
        wrote.append(!one.password.isEmpty());
        taken.append(came.size());
        came.append(base::Result<QString>(kvm.id));
    }
    if (tookIn.isEmpty()) {
        return came;
    }
    // Written down once, for all of them, with their marks: a wall is never half written.
    if (const base::Result<void> kept = remember(with, certificates, marks, "The devices from the file"); !kept) {
        for (qsizetype index = 0; index < tookIn.size(); ++index) {
            // (Only what this batch wrote: a row without a password wrote nothing.)
            if (wrote.at(index)) {
                m_secrets.forget(secretOf(tookIn.at(index).id));
            }
            came[taken.at(index)] = base::Result<QString>(kept.error());
        }
        return came;
    }
    for (const OwnKvm& kvm : std::as_const(tookIn)) {
        // Not asked yet: its driver gets no password, and its password is not read here. It is
        // read when an asking has found the KVM (wasAsked), for its driver; for a sealed file of
        // the wall (asAFile); and for a sign-in of somebody's change, once it was asked
        // (signerIn). Whoever lists the KVMs is told by the mark, and reads nothing. (A Proxmox guest's driver has its
        // token at once: keepsThatItWasAsked.)
        if (kvm.askedWhatItIs || askedByItsDriver(kvm)) {
            QString kept = keptPasswordOf(m_secrets, kvm);
            const WipedOnLeaving overKept(kept);
            hold(kvm, true, kept);
            continue;
        }
        hold(kvm, false, QString());
    }
    emit changed();
    return came;
}

LocalWall::AsAFile LocalWall::asAFile(bool withPasswords)
{
    AsAFile made;
    QList<exchange::Device> devices;
    const QList<OwnKvm> all = kvms();
    for (qsizetype index = 0; index < all.size(); ++index) {
        const OwnKvm& kvm = all.at(index);
        exchange::Device device;
        device.name = kvm.name;
        device.address = kvm.address;
        device.user = kvm.user;
        device.kind = kvm.kind;
        device.group = kvm.group;
        // (The number it gives for itself, which tells it from another on the wall that takes the file.)
        device.ident = kvm.number;
        device.keepBoth = isKeptBeside(kvm);
        // (And the machine its card was added for: a server's, by the numbers it gave for itself; a guest's, by its
        // own; a PC's with Intel AMT, by its PC's, the one number it is known by. And such a PC's view, the web's
        // amt_view.)
        device.machine = kvm.machine;
        device.node = kvm.node;
        device.vmid = kvm.vmid;
        device.amtView = kvm.amtView;
        device.openIn = kvm.openIn;
        device.twoFactor = kvm.twoFactor;
        const bool encrypted = kvm.address.startsWith("https://"_L1) || kvm.address.startsWith("vncs://"_L1);
        // Over HTTPS (or vncs://) by its certificate, or by Windows' word. (Over plain HTTP there is nothing
        // to check, and a file says "pinned" of that.)
        device.tls = encrypted && !kvm.knownByCertificate ? u"system"_s : u"pinned"_s;
        if (encrypted && kvm.knownByCertificate) {
            device.certificate = kvm.certificate;
            device.certificatePem = certificateOf(kvm.id);
        }
        if (withPasswords) {
            // As it is kept for the KVM as it is, and none that was saved for something else.
            device.password = keptPasswordOf(m_secrets, kvm);
            if (device.password.isEmpty()) {
                made.withoutPassword.append(index);
            }
        }
        devices.append(device);
    }
    made.content.devices = devices;
    return made;
}

exchange::WallSettings LocalWall::portableSettings() const
{
    const Remembered& kept = m_settings.remembered();
    return {kept.wallPictureEveryMs > 0 ? kept.wallPictureEveryMs / 1000.0 : 1.0, kept.checkUpdates};
}

base::Result<void> LocalWall::takeSettings(const exchange::WallSettings& settings)
{
    const Remembered before = m_settings.remembered();
    Remembered after = before;
    if (settings.pictureEverySeconds) {
        const double seconds = *settings.pictureEverySeconds;
        if (!(seconds >= 0.2 && seconds <= 60.0)) {
            return base::Error{"invalid", "The picture interval must be between 0.2 and 60 seconds."};
        }
        after.wallPictureEveryMs = qRound(seconds * 1000.0);
    }
    if (settings.asksForNewerVersions) {
        after.checkUpdates = *settings.asksForNewerVersions;
    }
    if (const base::Result<void> saved = m_settings.remember(after); !saved) {
        static_cast<void>(m_settings.remember(before));
        return saved.error();
    }
    const QPointer<LocalWall> here(this);
    emit portableSettingsChanged();
    if (here != nullptr) {
        emit changed();
    }
    return {};
}

} // namespace qkvm::core
