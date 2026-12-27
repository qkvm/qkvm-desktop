#pragma once

#include <functional>
#include <optional>

#include <QByteArray>
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>

#include <qkvm/base/result.h>
#include <qkvm/core/kvm_certificate.h>
#include <qkvm/core/kvm_times.h>

// Adding a KVM begins here (SPEC.md section 4, M3a): what somebody typed as its address is made
// the address that is used, and that address is asked what answers there, before any password
// goes anywhere.
namespace qkvm::core {

namespace kvm {

// The longest text that is read as an address at all. The server's own box takes no longer one.
inline constexpr qsizetype longestTypedAddress = 255;
// The most that is taken of an answer to "what are you?": it is asked of an address nothing is
// known about, and what a KVM says to it is a few hundred bytes. As the server has it.
inline constexpr qsizetype largestProbeAnswerBytes = qsizetype{64} * 1024;

// The address somebody typed ("192.168.1.20", "kvm.lan:8443", a pasted "https://192.168.1.20/#/"),
// written the one way. It is what the server makes of the same text (device_url, in
// ../app/qkvm/store.py), so that one KVM has one address here and there, and whether it "is on the
// wall already" can be asked by that address:
// * Typed with neither http:// nor https:// in front, it is HTTPS. Nothing but those two is taken.
// * What follows the host and its port is dropped: a path, and what stands behind a question
//   mark or a cross.
// * The host is in small letters, without the dot a name may end in, and made of letters, digits,
//   dots, hyphens and underscores. One that looks like numbers is four numbers written the plain
//   way, or none: "127.1" and "010.1.1.1" are 127.0.0.1 and 8.1.1.1 to Qt, and no address at all
//   to the server. IPv6 stands in brackets, and is written the short way.
// * The port every such address has anyway (443, 80) is not written. Port 0, a port that is no
//   number, and anything with an "@" in it are refused.
// What is refused is "invalid", with the server's sentence as its page shows it. What is taken has
// a scheme, a host, a port where one was typed, and nothing else; written out with
// toString(QUrl::FullyEncoded) it is the server's text.
//
// Not the server's rule to the letter. Stricter than the server in a few places, each said where
// it is done (kvm_probe.cpp): a tab or a line's end inside the text is not dropped and read over,
// brackets hold an IPv6 address and nothing else, and a host that Qt will not have as one is none
// here either. And in two it takes what a server may not, since the last word on a name is Qt's
// here and a library's there: a name with a part in its "xn--" form, which Qt reads by its own
// rule under the endings it has a list of (.de, .com), and takes under any other (.lan, .example,
// none) also where it refuses the same part under those; and a name of digits with single signs
// between them ("192-168-1-20"), which the library some servers connect with reads as numbers
// that are no address. (The tests of core/exchange show both, name by name; whoever writes a wall
// as a file is told of such a KVM.)
base::Result<QUrl> addressFrom(const QString& typed);
// Whether whoever typed this said how the KVM is to be spoken to, http:// or https://, or left it
// to the program. (The server asks the same of the same text, and treats the two differently
// for a JetKVM.)
bool schemeWasTyped(const QString& typed);

// Where what answers was asked, for whoever says what came of it: at the address a KVM of the wall
// stands at (which its card says), or at one it is to be moved to (which the box that changes it says).
enum class AskedAt { ItsAddress, ANewAddress };

// The same JetKVM's address the other way, as the web has it (other_way in ../app/qkvm/kvm.py): over
// HTTPS for one that is spoken to the plain way, and the plain way for one over HTTPS, at the same
// host. A JetKVM serves plain HTTP on port 80 and, once its owner turns HTTPS on, HTTPS on port 443
// beside it; it sends nobody from the one to the other. Nothing for an address with a port of its own
// (`address` writes none of the port its way has anyway): that is somebody's own arrangement, a
// forwarded port or a front door, and where the other way would be there is not known.
std::optional<QUrl> otherWayOf(const QUrl& address);
// Where a JetKVM is asked beside `address` (addressFrom(typed)) when it is added, as the web asks
// (detect_kind in ../app/qkvm/server.py): typed with neither http:// nor https://, the plain way at the
// same host and the same port as was typed, read from the text as typed ("kvm.lan:443" is
// http://kvm.lan:443, though `address` does not write the 443; "kvm.lan" is http://kvm.lan); typed
// with one of them, otherWayOf. Nothing where there is no such address.
std::optional<QUrl> bothWaysOf(const QString& typed, const QUrl& address);

// Where a KVM's plain address sends everybody on to HTTPS at the same host, by one answer from there (the web's
// https_instead, ../app/qkvm/kvm.py of web 0.3.2): a PiKVM's or a Comet's web server once HTTPS is its only way in
// answers its plain address with a redirect (301, 302, 303, 307 or 308) to https:// at the same host. The address that
// names, its scheme, host and port and nothing else of it, written as addressFrom writes one. Nothing for anything
// else: no redirect, an address that is not plain HTTP, a redirect elsewhere (another host, plain HTTP, nowhere that
// can be read). Never followed by the program: it is said (httpsOnly), and offered to whoever adds or changes the KVM.
std::optional<QUrl> httpsInstead(const QUrl& address, int status, const QByteArray& location);
// What is said of a KVM whose plain address sends everybody on to HTTPS at `to`, in the web's code and sentence
// (on_https): "https_only". Its card says it (a KVM that is there and wants HTTPS: "error"), and the boxes that add and
// change a KVM offer `to` (httpsOffered).
base::Error httpsOnly(const QUrl& to);
// The same of a KVM that was found to do so by the answer to a sign-in with a two-factor code (the web's words): the
// code went out, and may be spent, which is said before the sentence, whose last word stays the address.
base::Error httpsOnlyAfterACode(const QUrl& to);
// Whether an "https_only" says so: the code is not to go there a second time, and the next is typed.
bool saysACodeWent(const base::Error& refusal);
// The HTTPS address an "https_only" offers, read back from its sentence (made by the two above alone); nothing for any
// other refusal.
std::optional<QUrl> httpsOffered(const base::Error& refusal);

} // namespace kvm

// Asks an address what answers there, with nothing that says who asks: no password, no session,
// no name. What the server does when a device is added (detect_kind in ../app/qkvm/server.py)
// and when it looks for devices (_what_is in ../app/qkvm/discover.py), this does here: three
// questions that each family of device answers to anyone, asked together, so that an address
// where nothing answers costs one wait and not three.
//
// Otherwise than the server in two things. There, what is neither a JetKVM nor a controller is
// taken to speak kvmd, and is found out when it is signed in to; here it is a kvmd only if it
// answered in kvmd's shape, and "something else" if it did not: a password is not sent to
// something to find out what it is. And an address is asked as it was given: the way beside it,
// where a JetKVM may answer, is asked by itself (askForAJetKvm), by whoever adds or changes one,
// and the two are weighed there (kvm::wayOf).
//
// On the interface thread. ask() comes back at once; the answer is handed to `done` later, on the
// same thread, exactly once, unless the probe is gone by then. Whoever is handed it does not end
// the probe there and then, but a turn of the loop later (deleteLater).
//
// Towards the address (SPEC.md section 8), as KvmdDevice keeps it: straight to it, whatever proxy
// this PC uses for the web; followed nowhere; Qt's store of cookies neither written nor read;
// signed on to nothing; the answer asked for unpacked, and a packed one not unpacked; every answer
// limited in size and in time.
//
// The one thing that is otherwise: over HTTPS a certificate Windows does not trust is no reason to
// stop. Nothing secret is sent, and the answer only says what is there. What was shown is told,
// and whether Windows objected to it: the certificate a KVM shows at this first contact is what
// it is known by from then on, unless Windows trusts it for its name as it is.
class KvmProbe : public QObject {
    Q_OBJECT

public:
    // How long the walk of a name's addresses waits for a line to the address it asks to be let in before it asks the
    // next beside it (NameWalk; RFC 8305's wait between attempts, a little longer: a line to a device on the local
    // network is let in within a few milliseconds, and a busy PC is not to ask a name's every address for that alone).
    static constexpr int nextAddressAfterMs = 500;

    enum class Kind {
        Kvmd,    // a KVM that runs kvmd (PiKVM, GL.iNet Comet): it answered in kvmd's own shape
        JetKvm,  // a JetKVM: it says so itself
        Redfish, // a server's management controller: it shows the root of its Redfish service
        // A business PC's Intel AMT management engine: what answers its WS-Management question asked with no
        // password says so in every answer, by its Server header or the realm of its sign-in
        // (amt::looksLikeAnEngine). Found by askForAnEngine alone, which asks nothing else.
        Amt,
        SomethingElse, // something answers there, and is none of these
        Nothing,       // nothing answers there, in the time it is given
        // Nothing was asked there: the address is an HTTPS one, and what this copy of the program
        // speaks over TLS is not Windows' own (tls.h). Whoever asked for somebody tells them so
        // in the one code and sentence there is for that (damagedTls).
        NotAsked,
    };
    Q_ENUM(Kind)

    struct Found {
        Kind kind = Kind::Nothing;
        // Over HTTPS: the SHA-256 of the certificate shown on the line by which the answer came
        // that said what is there. Where none said so: on the first line that answered at all,
        // or, where none did, that showed one. Empty: plain HTTP, or no certificate was shown.
        QByteArray shown;
        // Whether Windows trusts that certificate for the address's name as it is. False as soon as
        // it objected to anything shown at this address while it was asked.
        bool trustedByWindows = false;
        // Of an asking that was held to what a KVM is known by (askAsKnown), and of no other: a
        // line showed what the KVM is not known by, and how (kvm_certificate.h). Nothing was
        // said on such a line, `kind` is Nothing whatever another line answered, and `shown` is
        // what that line showed. Nothing: every line that came up was the KVM's.
        std::optional<kvm::Objected> refused;
        // All that answered there was a gateway, which said that what stands behind it does not
        // answer: every question that was answered at all was answered with 502, 503 or 504, in
        // anything but kvmd's own shape. That is the rule the driver has for what a gateway says
        // of a KVM (kvmd_stream.h): in kvmd's own shape it is kvmd that speaks, and anything else
        // under one of those three numbers is the page of what stands before it (a reverse proxy
        // before a KVM that restarts, a tunnel whose far end is away). `kind` is SomethingElse
        // then, as of anything that answers and is none of the three: a gateway is something.
        // But its word says nothing of what is behind it, and whoever tells a person what was
        // found there does not say "this is no KVM" of it (LocalWall::notTheKvm). False wherever
        // one question was answered otherwise: with a page, a 404, a 401, a 500, by a device.
        bool saidByAGatewayAlone = false;
        // Every question to the address was refused outright as it called (connection refused):
        // nothing listens on its port. Read from the questions' own lines, and from nothing else. A
        // line that was let in, that took too long, or that failed in any other way, counts as one to
        // something that listens: where in doubt, something listens. (Whether a JetKVM beside it is
        // signed in to the plain way rests on this: kvm::wayOf.)
        bool nothingListens = false;
        // Nothing answered as a family of the three at a plain address, and a question there was answered by sending it
        // on to HTTPS at the same host (kvm::httpsInstead): that address, kvmd's question's first (a web server may
        // send its API on alone), else another's. Nothing anywhere else. Not followed: whoever adds or changes a KVM
        // there says "https_only" (kvm::whyNotSignedInTo), and nothing goes to that address by itself.
        std::optional<QUrl> sentOnTo;
        // Of a question at a name that was asked at each of its addresses (askForAnEngine; ask and
        // askForAJetKvm of a probe that asks so, askAtEachAddress): the address of that name where something answered
        // it. A sign-in that follows goes there and nowhere else (each family's Where::at, H1; T30). Null at an address
        // that is one already, of a name asked as Qt finds it (none of its addresses one a line can be held to, Y3),
        // and where nothing answered.
        QHostAddress at;
    };

    // What a KVM of the wall is known by, for an asking that is held to it: by a certificate,
    // and that certificate's SHA-256; or by none, and then by Windows' word for its name.
    struct Known {
        bool byCertificate = false;
        QByteArray certificate;
    };

    // The times an address is given: for each step what the driver that signs in afterwards gives
    // the KVM for it, from the one place both have them from (kvm_times.h). Never less: what is
    // not asked is not signed in to, so an asking that gave up sooner than the driver would kept
    // a KVM off the wall that the driver could have reached. (They were the server's once, two
    // seconds to be let in and five in all, under a driver with four and a half and more.) A test
    // makes them short.
    struct Pace {
        int connectWithinMs = kvm::letInWithinMs; // to be let in at all
        int quietMs = kvm::quietMs;               // the longest nothing may come while an answer is waited for
        // And all of it, from the asking to the last byte: as long as a driver's question may take.
        int withinMs = kvm::letInWithinMs + kvm::quietMs + kvm::transferMs;
        // The longest nothing may come while a server's controller is asked for its service root, where that is
        // longer than `quietMs` (0: it is not): as long as a controller's driver waits for it before a sign-in
        // (RedfishDevice::Pace::rootUnsignedMs, the web's ROOT_WAIT_TIMES). An older board took nine to twenty
        // seconds to show it, and is no "nothing" for that. Its question may take as much longer in all.
        int rootQuietMs = 0;
        // How a name is found where each of its addresses is asked (askForAnEngine; askAtEachAddress): its addresses,
        // in their order, handed to `found` on `context`'s thread, and not at all once `context` has ended. `found`
        // holds only `context`'s pointer. None: as Windows finds it (QHostInfo). A test has a name found at addresses
        // of its choosing (one that stays silent first, one with a zone).
        using LookUp =
            std::function<void(const QString& name, QObject* context, std::function<void(QList<QHostAddress>)> found)>;
        LookUp lookUp{};

        // The times of an asking that goes before a sign-in by a driver with these times of its
        // own (KvmdDevice::Pace: connectWithinMs, quietMs, transferMs): the same, step for step;
        // and, before a controller's, its root's (`driversRootMs`, as above).
        static Pace beforeASignInWith(int driversConnectMs, int driversQuietMs, int driversTransferMs,
                                      int driversRootMs = 0)
        {
            return Pace{driversConnectMs, driversQuietMs, driversConnectMs + driversQuietMs + driversTransferMs,
                        driversRootMs};
        }
    };

    explicit KvmProbe(QObject* parent = nullptr);
    explicit KvmProbe(Pace pace, QObject* parent = nullptr);

    // What answers at `address`: one that addressFrom has made. Of an address that is none (no
    // host, another scheme than the two) nothing is asked, and nothing answers. Nor is anything
    // asked of an HTTPS address where TLS is not Windows' own (tls.h): Kind::NotAsked. Several
    // addresses may be asked at once; each is told by itself.
    void ask(const QUrl& address, std::function<void(Found)> done);
    // The same three questions, asked of a KVM that is known already, and of nothing else that
    // answers at its address: for a KVM that came to the wall with nothing asked (from a file),
    // before its password goes anywhere (local_wall.h). Its lines are held as the lines of the
    // KVM's driver are (KvmdDevice, kvm_certificate.h), which is the one thing that is otherwise
    // than in ask(): over HTTPS a line that shows another certificate than the one the KVM is
    // known by, or, where it is known by none, one that Windows does not trust for its name, is
    // not passed over. That is looked at when the two have agreed on how to speak and before a
    // byte of a question goes out: what is not the KVM hears nothing at all, not even the three
    // questions. `Found::refused` says so, and then nothing that answered counts. Over plain
    // HTTP there is nothing to hold a line to, and it is asked as ask() asks.
    void askAsKnown(const QUrl& address, const Known& known, std::function<void(Found)> done);
    // A JetKVM's question alone (`GET /device/status`), asked as ask() asks it: for the way beside an
    // address a JetKVM may answer at (kvm::bothWaysOf, kvm::otherWayOf), where nothing else is asked.
    // Its certificate is not judged, as ask() does not, and is told (`shown`, `trustedByWindows`): only
    // `kind` JetKvm, of an answer that says `isSetup`, counts; anything else that answered is
    // SomethingElse. Nothing travels on its line but that question. `at`: an address of the address's name that its
    // line goes to, and no other, as to the name in every other way (its name said to it, and over TLS its certificate
    // judged by the name): a JetKVM's look at its HTTPS before a sign-in held to that address (JetKvmDevice::Where::at,
    // T30). One a line cannot be held to (one with a zone) is not asked, and nothing answers. Null: as ask() asks.
    void askForAJetKvm(const QUrl& address, std::function<void(Found)> done, const QHostAddress& at = QHostAddress());
    // An Intel AMT engine's question alone (`GET /wsman`, with no password), asked as ask() asks it: for the places an
    // engine listens at (kvm::enginePlacesOf), where nothing else is asked (the web's what_answers). Only `kind` Amt,
    // of what says it is an engine, counts; anything else that answered is SomethingElse; Nothing where nothing did,
    // and `nothingListens` where its line was refused as it called (a TLS handshake that failed, and a line that
    // took too long, are something that listens). Its certificate is not judged, as ask() does not, and is told.
    // Nothing travels on its line but that question. At a name, the name is looked up here, and each of its addresses
    // asked in its order on a line held to it, as AmtDevice walks a name's addresses: the name is said to it, and over
    // TLS its certificate is judged by the name. The first where something answers is the one (`Found::at`). Each
    // address is given a question's whole time; the next is asked beside it once no line of it was let in within a
    // moment, or once it ended with nothing: one that stays silent keeps none after it from being asked (Y3). A name
    // none of whose addresses a line can be held to (each one with a zone) answers nothing here.
    void askForAnEngine(const QUrl& address, std::function<void(Found)> done);
    // From now on ask() and askForAJetKvm() at a name ask as askForAnEngine does: the name is looked up here, and its
    // addresses asked on lines held to each; the first where something answers, whatever it said, is the one, and is
    // told (`Found::at`). For an addition (KvmAdding), whose sign-in goes to that address alone (T30). A name none of
    // whose addresses a line can be held to (each an IPv6 address with a zone, fe80::1%12) is asked where Qt finds it,
    // as before T30, and told with no address: its sign-in goes by the name (Y3). Else each line goes where Qt finds
    // the name, as ever (the wall's looks, an edit's).
    void askAtEachAddress() { m_atEachAddress = true; }

private:
    // Which question alone is asked, where not the three.
    enum class Alone { No, JetKvm, Engine };
    void asked(const QUrl& address, const std::optional<Known>& heldTo, Alone alone, std::function<void(Found)> done,
               const QHostAddress& at = QHostAddress());

    Pace m_pace;
    // Whether TLS is Windows' own: chosen when the probe is made, before any of its lines is.
    bool m_windowsOwnTls;
    bool m_atEachAddress = false; // (askAtEachAddress)
};

namespace kvm {

// The ports a PC's Intel AMT engine answers WS-Management at (the web's PORTS): with TLS, and plain beside it. A test's
// stand-ins are at ports of their own (KvmAdding::Pace::enginePorts, Discovery's engine seam).
struct EnginePorts {
    int tls = 16993;
    int plain = 16992;
};
// Whether a port was typed in the text an address was made of (addressFrom), whichever it is: 443 and 80 too, which an
// address does not write where its way has them anyway.
bool portWasTyped(const QString& typed);
// Where an engine is asked for an address (the web's amt.detect): typed with a port (`portTyped`), there and nowhere
// else; typed without one, at its host on the engine's own two ports, TLS first. Nothing for an address that is none.
QList<QUrl> enginePlacesOf(const QUrl& address, bool portTyped, EnginePorts ports = {});
// A PC with Intel AMT's address where its card is changed (the web's at_its_port): typed without a port, at the
// engine's own port of its way (16993 over TLS, 16992 plain), not at 443 or 80, beside which its redirection port is
// not known; typed with one, as it was typed.
QUrl atItsPort(const QUrl& address, bool portTyped, EnginePorts ports = {});

} // namespace kvm

} // namespace qkvm::core
