#pragma once

#include <optional>

#include <QAnyStringView>
#include <QByteArray>
#include <QByteArrayView>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringView>

#include <qkvm/base/result.h>

// What a business PC's Intel AMT management engine says, and what is made of it (docs/amt-design.md): without input
// or output of its own.
namespace qkvm::core::amt {

// Whether a text is the number a PC with Intel AMT is known by, as the program makes one (the web's own_number): "amt:"
// and the 32 first small hex digits of the SHA-256 of its PlatformGUID, lowercased. Nothing else: one in another shape
// is no PC's of this family, whatever another family's numbers look like.
bool isOwnNumber(QStringView text) noexcept;
// That number, of the PlatformGUID an engine says for its PC (CIM_ComputerSystemPackage): 32 hex digits, of at least
// four different ones (all noughts, or "0" again and again, is no PC's number), and not AMI's placeholder UUID in
// either byte order (SPEC section 8, T9: what boards whose maker left it in all say); empty where it is none worth the
// name.
QString ownNumber(QStringView guid);
// What an engine's CIM_ComputerSystemPackage says of its PC's number: `said`, PlatformGUID's text each time it says it;
// `asARecord`, whether it says it as a record of its own (a reference, not a text), or in a text not as written
// (Node::exact: cut short, or cleaned of signs that cannot be shown; T6).
// Its number (ownNumber) where it says it once, as 32 hex digits. Empty where it says none: not at all, empty, noughts
// alone, 32 hex digits of fewer than four different ones (the web's own_number: what is no PC's own), or AMI's
// placeholder (T9).
// Nothing where it cannot be read: said twice, as a record, or in any other shape. Unreadable is not none (the outside
// review of AMT steps 1 to 4, M3): no card is added or bound on it, and nothing is sent where it is said.
std::optional<QString> numberSaid(const QList<QString>& said, bool asARecord);

// --- WS-Management, the few shapes it takes (the web's amt.py) ------------------------------------------------------

// Where the engine listens for WS-Management, on either of its ports (16993 with TLS, 16992 plain).
inline constexpr char wsman[] = "/wsman";
// What a question is said to be.
inline constexpr char soapKind[] = "application/soap+xml; charset=utf-8";
// The most of an answer that is taken: a question's answer is a few kilobytes, a list's a few dozen.
inline constexpr qsizetype mostAnswerBytes = qsizetype{128} * 1024;
// Instances asked for in one Pull.
inline constexpr int mostItems = 64;
// What the questions are written in.
inline constexpr char soapNamespace[] = "http://www.w3.org/2003/05/soap-envelope";
inline constexpr char addressing[] = "http://schemas.xmlsoap.org/ws/2004/08/addressing";
inline constexpr char wsmanNamespace[] = "http://schemas.dmtf.org/wbem/wsman/1/wsman.xsd";
inline constexpr char enumeration[] = "http://schemas.xmlsoap.org/ws/2004/09/enumeration";
inline constexpr char transfer[] = "http://schemas.xmlsoap.org/ws/2004/09/transfer";
inline constexpr char anonymous[] = "http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous";
inline constexpr char cimSchema[] = "http://schemas.dmtf.org/wbem/wscim/1/cim-schema/2/";
inline constexpr char amtSchema[] = "http://intel.com/wbem/wscim/1/amt-schema/1/";
inline constexpr char ipsSchema[] = "http://intel.com/wbem/wscim/1/ips-schema/1/";
// The class every account may read and that changes nothing: what a sign-in asks.
inline constexpr char generalSettings[] = "http://intel.com/wbem/wscim/1/amt-schema/1/AMT_GeneralSettings";

// The question "what is the one instance of this class" (a class with a single instance needs no selector on Intel
// AMT), to list every instance of a class, and to go on with a listing by the handle the engine gave for it (escaped
// as text; what is no handle the engine could have given is the caller's to refuse first: isAListingHandle).
QByteArray getOf(QByteArrayView resource);
QByteArray enumerateOf(QByteArrayView resource);
QByteArray pullOf(QByteArrayView resource, QStringView handle);
// Whether a text could be a handle of a listing the engine gave (the web's CONTEXT): a short one, of the few signs a
// handle is written with, which goes back into a question as it is.
bool isAListingHandle(QStringView handle) noexcept;
// Where the PC's power is said, and asked to change (the web's POWER_STATE and POWER_SERVICE).
inline constexpr char powerState[] =
    "http://schemas.dmtf.org/wbem/wscim/1/cim-schema/2/CIM_AssociatedPowerManagementService";
inline constexpr char powerService[] = "http://schemas.dmtf.org/wbem/wscim/1/cim-schema/2/CIM_PowerManagementService";
// The command "this power, now" (RequestPowerStateChange) of the PC itself, the "ManagedSystem" computer system: 2 on,
// 8 off, 10 reset, 5 a power cycle, 12 a shutdown by the operating system (the web's power_change).
QByteArray powerChangeOf(int state);

// --- Starting into the BIOS setup (the web's boot_setting_put and set_boot_config_role) -----------------------------
// Intel's class reference: AMT_BootCapabilities.BIOSSetup says the engine can do it; AMT_BootSettingData.BIOSSetup arms
// the setup screen for the next boot; CIM_BootService.SetBootConfigRole, Role 1 (IsNextSingleUse) on the one boot
// configuration, makes those settings the next boot's, once (DMTF's DSP1012).
inline constexpr char bootCapabilities[] = "http://intel.com/wbem/wscim/1/amt-schema/1/AMT_BootCapabilities";
inline constexpr char bootSettings[] = "http://intel.com/wbem/wscim/1/amt-schema/1/AMT_BootSettingData";
// The boot options that destroy data or reset the machine, which qKVM never arms (the web's BOOT_DESTRUCTIVE).
const QList<QString>& destructiveBootOptions();
// A Put of AMT_BootSettingData that arms (true) or clears (false) the BIOS setup boot, with every other option the
// engine said (`said`: each property's texts by its name, as read) at its own safe value, not as the engine gave it:
// the identifiers (InstanceID, ElementName, OwningEntity) as said once, the numbers 0, every other false; one it did
// not say is not sent (a real engine refused a Put that left out one it has, and older firmware one it has not).
QByteArray bootSettingsPutOf(const QHash<QString, QList<QString>>& said, bool biosSetup);
// The command that makes the boot settings the next boot's (`role` 1: once).
QByteArray bootConfigRoleOf(int role);

// --- HTTP Digest, by hand (RFC 7616) ---------------------------------------------------------------------------------
// Qt's own is not used: it would answer by itself, with whatever it was handed, a challenge of any kind, in any realm;
// and nothing of it bounds what a challenge hands out to be sent back. This is the standard's few lines, bounded, with
// every outcome one of the kinds a sign-in has here: yes, no, or neither.

// How the engine wants to be signed in to: what its 401 said.
struct Challenge {
    QByteArray realm;
    QByteArray nonce;
    std::optional<QByteArray> opaque;
    QByteArray algorithm; // "MD5", "MD5-SESS", "SHA-256" or "SHA-256-SESS", in capitals
    bool stale = false;   // the nonce ran out, and the password was not judged
    // (qop "auth" always: a challenge without it is not answered, challengeFrom.)
    bool operator==(const Challenge&) const = default;
};
// The first Digest challenge this program answers among what a 401 said (its WWW-Authenticate, one or several, as Qt
// joins them with commas); none where it offered none: a realm, a nonce or an opaque that could not stand in a header
// (printable ASCII but the quote and the backslash, 1024 at the most), a hash it has not got, or no qop "auth". (The
// older form without qop has no nonce of this program's in the answer: whoever answers at the address chooses the realm
// and the nonce once and works the password out from a table made for them, for every PC of a fleet with one password;
// the web's rule since 0.2.1.) None, too, where what was said is longer than 16 KiB, a challenge has more than 32
// fields, or a field's name more than 64 signs: no engine's is, and it is refused before it is weighed (M2).
std::optional<Challenge> challengeFrom(QByteArrayView said);
// Whether a user name can stand in the sign-in's header as it is (the web's USERNAME): printable ASCII but the blank,
// the quote and the backslash, 64 at the most. What cannot is no user name an engine knows.
bool isAUserName(QStringView user) noexcept;
// The Authorization header that answers `challenge` (qop "auth"), `count` being the nonce's use (1 the first), over
// `method` and `uri`; `cnonce`, this program's own nonce, made here where none is given (a test brings the standard's
// own). What is made of the password is made in one place and written over: nothing of it is left in a text made on the
// way. Empty where the password holds half a character, which no bytes say.
QByteArray answerTo(const Challenge& challenge, int count, QStringView user, QStringView password,
                    QByteArrayView method, QByteArrayView uri, QByteArrayView cnonce = {});
// Whether what answered is an Intel management engine, by what every answer of one carries: its name in the Server
// header ("Active Management Technology"), or a realm of a challenge that no other device writes so ("Digest:" and 8 to
// 64 hex digits).
bool looksLikeAnEngine(QByteArrayView server, const std::optional<Challenge>& challenge);

// --- Its answers --------------------------------------------------------------------------------------------------

// An element of an answer: its name without its prefix, its namespace (one copy for every element of an answer in it),
// its text (blanks made one and cut short), and the elements in it. `exact`: its text is the one written, but for
// blanks before and after it: not cut short, and nothing in it left out or made one (a sign that cannot be shown, two
// blanks in a row). A number read from a text that is not is not that number (T6).
struct Node {
    QString name;
    QString space;
    QString text;
    bool exact = true;
    QList<Node> children;
    // The first element in it of that name in that namespace; none: none is.
    const Node* child(QAnyStringView ofName, QAnyStringView inSpace) const;
};
// An answer that is SOAP: the Body, or a fault (its subcode without its prefix: "AccessDenied", let in and not allowed
// this; "DestinationUnreachable" or "InvalidResourceURI", no such class on this engine; and its reason), in words that
// can be shown (printable, cut short). A fault is one with a Fault element in its body, or with a status other than 200
// (`faultElement`: whether it had the element; one without it says nothing of what was asked, and a command so answered
// may have been done: T12).
struct Soap {
    int status = 0;
    Node body;
    bool isFault = false;
    bool faultElement = false;
    QString subcode;
    QString reason;
    bool notAllowed() const { return isFault && subcode == u"AccessDenied"; }
    bool noSuchThing() const
    {
        return isFault && (subcode == u"DestinationUnreachable" || subcode == u"InvalidResourceURI");
    }
};
// What `data`, said to be of `kind` with `status`, is: SOAP, a fault among it (not an error: whoever asked judges it),
// or the error that it is no SOAP at all. Refused before it is read: more than mostAnswerBytes; an answer that is
// written as UTF-16 (a byte-order mark, or a nought in its first four bytes) or declares an encoding other than UTF-8
// (the reader would decode it, and what is looked for below would pass unseen); one that holds a DOCTYPE or an ENTITY,
// in any case (no answer of an engine has one: a handful of entities unfolds to gigabytes); one with a comment, a
// section of character data or an instruction after its XML declaration (no answer of an engine has one, and a quote in
// one hid the attributes after it from the count: T8); one with an element of more than 64 attributes (Qt's reader
// weighs each against every one before it: M2); and a kind that is none of SOAP's or XML's. Read with bounds of its
// own: so deep, so many elements, each text so long, each namespace so long (256 signs, each kept once: T3).
base::Result<Soap> soapOf(int status, QByteArrayView kind, QByteArrayView data);
// What a fault is said as: the engine's own reason where it gave one, else its subcode, else its status
// ("bad_response"); in 300 bytes at the most as it is handed on (UTF-8), what does not fit cut short at a whole sign
// and never right after a blank (F1).
base::Error faultSaid(const Soap& fault);

} // namespace qkvm::core::amt
