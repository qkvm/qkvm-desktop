#include "vnc_by_hand.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QSslCertificate>
#include <QTest>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>

#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>

#include <qkvm/core/kvmd_device.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/own_sign_in.h>
#include <qkvm/core/rfb_screen.h>
#include <qkvm/core/settings.h>
#include <qkvm/core/sign_in_pacing.h>
#include <qkvm/core/tls.h>
#include <qkvm/core/vnc_device.h>

#include "busy_far_end.h"
#include "memory_secrets.h"

// A VNC server of this PC's own wall (kind "vnc"), against VNC servers by hand on this PC's own address: the web's
// tests/test_vnc.py and test_a_vnc_server_that_ends_every_connection.py, at the driver.
using namespace qkvm::core;
using namespace qkvm::core::testing;
using namespace Qt::StringLiterals;
namespace base = qkvm::base;

namespace {

Tls tlsOf(const QString& name)
{
    return {QStringLiteral(QKVM_TESTDATA "/tls/") + name + u".crt"_s,
            QStringLiteral(QKVM_TESTDATA "/tls/") + name + u".key"_s};
}

QByteArray sha256Of(const QString& name)
{
    const QList<QSslCertificate> certificates =
        QSslCertificate::fromPath(QStringLiteral(QKVM_TESTDATA "/tls/") + name + u".crt"_s, QSsl::Pem);
    return certificates.isEmpty() ? QByteArray() : certificates.first().digest(QCryptographicHash::Sha256);
}

// A VNC server by its address alone (in the clear, or known by Windows' trust for its name).
VncDevice::Where at(const QString& url)
{
    return {url, false, {}};
}

// The web's times, made short.
VncDevice::Pace quick(SignInPacing& pacing)
{
    VncDevice::Pace pace;
    pace.screen.handshakeMs = 3000;
    pace.screen.openingMs = 3000;
    pace.screen.lookPaceMs = 50;
    pace.screen.livePaceMs = 20;
    pace.screen.idlePaceMs = 1000;
    pace.screen.watchedForMs = 500;
    pace.screen.heartbeatMs = 1500;
    pace.screen.messageWithinMs = 1500;
    pace.screen.settledMs = 300;
    pace.screen.tickMs = 20;
    pace.screen.goodbyeWithinMs = 500;
    pace.screen.idleMs = 3000;
    pace.statusWaitMs = 2000;
    pace.freshMs = 100;
    pace.noPasswordHoldMs = 2000;
    pace.badHoldMs = 300;
    pace.badHoldMostMs = 1200;
    pace.errorHoldMs = 100;
    pace.backoffMostMs = 400;
    pace.cutLadderMs = {500, 1000, 2000};
    pace.servedLongMs = 60000;
    pace.signIns.refusedMs = 60000;
    pace.signIns.unansweredMs = 1000;
    pace.pacing = std::shared_ptr<SignInPacing>(&pacing, [](SignInPacing* /*the test's own*/) {});
    return pace;
}

// The web's times made short, with nothing that ends a session for its time short: a minute each to be let in, for
// the handshake, for an answer, a message and its next piece, and without anybody looking. Where a case counts each end
// as the server's, a loaded PC makes none of its own (a stalled reader's "timeout", a session given back unwatched).
VncDevice::Pace patient(SignInPacing& pacing)
{
    VncDevice::Pace pace = quick(pacing);
    pace.screen.openingMs = 60000;
    pace.screen.handshakeMs = 60000;
    pace.screen.heartbeatMs = 60000;
    pace.screen.messageWithinMs = 60000;
    pace.screen.pieceWithinMs = 60000;
    pace.screen.idleMs = 60000;
    return pace;
}

// What a callback answers, waited for at the most `withinMs`; `never` where nothing came. The answer is kept by the
// callback and by the wait, never in the caller's frame: one that comes after the wait was given up on writes into
// nothing of a later call's (outside review 2.9).
template <typename T, typename Ask>
T waitedFor(Ask ask, int withinMs, T never)
{
    const auto came = std::make_shared<std::optional<T>>();
    ask([came](T one) { *came = std::move(one); });
    static_cast<void>(QTest::qWaitFor([came] { return came->has_value(); }, withinMs));
    return came->value_or(std::move(never));
}

// A look at its status, waited for, and what it says then.
Status lookedAt(VncDevice& device)
{
    device.look();
    // (What a callback writes into is its own, never this frame's: one that answers after the wait is over writes
    // into nothing of a later call's. Outside review 2.9.)
    const auto over = std::make_shared<bool>(false);
    device.afterLook(5000, [over](bool /*still*/) { *over = true; });
    static_cast<void>(QTest::qWaitFor([over] { return *over; }, 6000));
    return device.status();
}

// How many looks a case makes at the most where it waits for a server's ends, as a hang limit: 300, some 30 s where
// nothing comes (a look is 0.1 s and little else then), so that a case that hangs fails in words that say so inside
// the program's own limit (CTest's 120 s, of which the whole program takes 70 to 90), and is not ended by CTest with
// nothing said. A loaded PC makes each look longer, and the program's paces with it: those cases need 10 to 80 looks.
constexpr int hangLooks = 300;

// Looks every 100 ms until `until` holds or `looks` looks are over (ten seconds and more: a slow PC makes each look
// longer), as the wall's rounds do (and the cards' pictures with `pictures`); the status then.
Status lookUntil(VncDevice& device, const std::function<bool(const Status&)>& until, bool pictures = false,
                 int looks = 100)
{
    Status now = device.status();
    for (int round = 0; round < looks && !until(now); ++round) {
        device.look();
        if (pictures) {
            device.askSnapshot(320, [](const base::Result<Snapshot>& /*made*/) {});
        }
        QTest::qWait(100);
        now = device.status();
    }
    return now;
}

// How long a VNC server's connections served, in whole seconds, as a status says it of a run of ends; -1 where it says
// no such thing.
int servedSecondsSaid(const QString& sentence)
{
    static const QRegularExpression said(
        u"^The VNC server ends every connection after about (\\d+) s: qKVM connects to it less often meanwhile, and at "
        u"once while somebody watches it enlarged$"_s);
    const QRegularExpressionMatch match = said.match(sentence);
    return match.hasMatch() ? match.captured(1).toInt() : -1;
}

base::Result<Snapshot> pictureOf(VncDevice& device)
{
    std::optional<base::Result<Snapshot>> last;
    for (int round = 0; round < 50; ++round) {
        // (A round's own: an answer to a round given up on writes into that round's, never into the next one's.)
        const auto made = std::make_shared<std::optional<base::Result<Snapshot>>>();
        device.askSnapshot(320, [made](base::Result<Snapshot> one) { *made = std::move(one); });
        static_cast<void>(QTest::qWaitFor([made] { return made->has_value(); }, 3000));
        last = *made;
        if (last && last->ok()) {
            return *last;
        }
        QTest::qWait(100);
    }
    return last.value_or(base::Error{"never", "No picture came"});
}

// An action's answer, as it comes: kept by whoever asks, and by the callback, so that one that answers after its wait
// was given up on writes into nothing of the caller's frame (outside review 2.9).
using ActAnswer = std::shared_ptr<std::optional<base::Result<Done>>>;

ActAnswer actFor(VncDevice& device, const Action& what)
{
    const auto said = std::make_shared<std::optional<base::Result<Done>>>();
    device.act(what, [said](base::Result<Done> how) { *said = std::move(how); });
    return said;
}

base::Result<Done> answerOf(const ActAnswer& said, int withinMs = 10000)
{
    static_cast<void>(QTest::qWaitFor([said] { return said->has_value(); }, withinMs));
    return said->value_or(base::Error{"never", "Not answered"});
}

base::Result<Done> actOn(VncDevice& device, const Action& what)
{
    return answerOf(actFor(device, what));
}

// A text of sixteen characters and its Enter, typed on a server that ends the connection the text came whole on as its
// last key came: a server and a driver of their own.
//
// The text comes on one connection, and on the first only where that is there as the text's turn comes. A PC that
// stands still for a quarter of a second can end the line of any session (what waited to leave for longer than
// DeviceLine::Limits::lateAfterMs goes with it): ended before the text's turn, the text is typed on the next, whole;
// ended as the text left, it came nowhere, and that says nothing here (`came`).
struct TextCutShort {
    static constexpr std::size_t itsEvents = 32;

    explicit TextCutShort(int pauseMs)
    {
        server.hangsUpAfterKeys = static_cast<int>(itsEvents);
        VncDevice::Pace pace = patient(pacing);
        pace.screen.piecePauseMs = pauseMs;
        pace.screen.inputAfterMs = 0;
        pace.screen.inputWaitMs = 60000;
        device = std::make_unique<VncDevice>(at(server.url()), u"secret"_s, pace);
        settledMs = pace.screen.settledMs;
    }
    bool online()
    {
        return lookUntil(
                   *device, [](const Status& one) { return one.state == u"online"_s; }, true)
                   .state == u"online"_s;
    }
    // The session there is ended by the server, after it served; the next is there at once for whoever types.
    bool endsTheSessionThereIs()
    {
        const QSignalSpy ended(&device->screen(), &ServerConsole::ended);
        if (!QTest::qWaitFor([this] { return device->screen().letInForMs() > settledMs; }, 30000)) {
            return false;
        }
        server.hangUp();
        return QTest::qWaitFor([&ended] { return !ended.isEmpty(); }, 30000);
    }
    // Typed, until the end of the connection the text came on is told, or it is known to come on none.
    void type()
    {
        typed = actFor(*device, Action::type(u"0123456789abcdef"_s, true));
        const QObject here;
        connect(&here);
        static_cast<void>(QTest::qWaitFor([this] { return atTheEnd.has_value() || nowhere(); }, 30000));
    }
    bool came() const { return atTheEnd.has_value(); }

    SignInPacing pacing;
    VncByHand server;
    std::unique_ptr<VncDevice> device;
    int settledMs = 0;
    ActAnswer typed;
    // What the typing had answered as the screen told that end, read before anything else ran.
    std::optional<std::optional<base::Result<Done>>> atTheEnd;
    int handshakesThen = 0;

private:
    void connect(const QObject* here)
    {
        QObject::connect(&device->screen(), &ServerConsole::ended, here, [this] {
            if (!atTheEnd && server.keys.size() >= itsEvents) {
                atTheEnd = *typed;
                handshakesThen = server.handshakes;
            }
        });
    }
    // (Answered, with nothing of it on the server: its session ended as the text left, or none was to be had.)
    bool nowhere() const { return typed->has_value() && server.keys.size() < itsEvents; }
};

} // namespace

class TestVncDevice : public QObject {
    Q_OBJECT

private slots:
    // (Windows' own TLS, chosen before anything else uses TLS.)
    void initTestCase() { QVERIFY(useWindowsOwnTls()); }

    void howAVncAddressIsWritten()
    {
        // The web's test_how_a_vnc_address_is_written.
        const auto written = [](const QString& typed) {
            const base::Result<QString> made = vnc::addressFrom(typed);
            return made.ok() ? made.value() : u"(none)"_s;
        };
        QCOMPARE(written(u"192.168.1.20"_s), u"vnc://192.168.1.20"_s);
        QCOMPARE(written(u" 192.168.1.20:5900 "_s), u"vnc://192.168.1.20"_s);
        QCOMPARE(written(u"192.168.1.20:5901"_s), u"vnc://192.168.1.20:5901"_s);
        QCOMPARE(written(u"VNC://Box.lan.:5902"_s), u"vnc://box.lan:5902"_s);
        QCOMPARE(written(u"vncs://box.lan"_s), u"vncs://box.lan"_s);
        QCOMPARE(written(u"[::1]:5901"_s), u"vnc://[::1]:5901"_s);
        QCOMPARE(written(u"vnc://box.lan/some/path"_s), u"vnc://box.lan"_s);
        for (const QString& bad :
             {u""_s, u"a b"_s, u"box:0"_s, u"box:70000"_s, u"http://box"_s, u"user@box"_s, u"box:x"_s, u"vnc://"_s}) {
            QVERIFY2(!vnc::addressFrom(bad).ok(), qPrintable(bad));
            QVERIFY(
                !QString::fromStdString(vnc::addressFrom(bad).error().message).contains(bad.isEmpty() ? u"#"_s : bad));
        }
        // Outside review c9a-3, L1: a scheme written amiss, with one slash or none ("vncs:/10.0.0.6:5901", "vncs//box",
        // "vnc:/box"), in any case, is no address at all, and not one at a host called "vncs" or "vnc", which the web
        // makes of it, and which anyone on the network may answer for. Said so, with nothing of what was typed.
        const QString amiss = u"This begins as a VNC server's address does, with vnc or vncs, but not with vnc:// or "
                              "vncs://. Write either in full, with both slashes."_s;
        for (const QString& typed :
             {u"vncs:/10.0.0.6:5901"_s, u"vncs//box.lan"_s, u"vnc:/box.lan"_s, u"VNCS:/10.0.0.6"_s, u"Vnc:/box.lan"_s,
              u"vNcS//box.lan"_s, u" vnc:box.lan"_s, u"vnc:5901"_s, u"vncs:"_s, u"vnc//box.lan:5902"_s}) {
            const base::Result<QString> refused = vnc::addressFrom(typed);
            QVERIFY2(!refused.ok(), qPrintable(typed + u" -> "_s + (refused.ok() ? refused.value() : QString())));
            QCOMPARE(refused.error().code, std::string("invalid"));
            QCOMPARE(QString::fromStdString(refused.error().message), amiss);
            QVERIFY(vnc::schemeAmiss(typed));
        }
        // (A host of that name, or that begins so, is one all the same; and with its scheme written whole.)
        QCOMPARE(written(u"vnc"_s), u"vnc://vnc"_s);
        QCOMPARE(written(u"vncs"_s), u"vnc://vncs"_s);
        QCOMPARE(written(u"vncbox.lan:5901"_s), u"vnc://vncbox.lan:5901"_s);
        QCOMPARE(written(u"vnc.lan"_s), u"vnc://vnc.lan"_s);
        QCOMPARE(written(u"vnc://vnc:5901"_s), u"vnc://vnc:5901"_s);
        QCOMPARE(written(u"VNCS://vncs.lan"_s), u"vncs://vncs.lan"_s);
        for (const QString& typed : {u"vnc"_s, u"vncbox.lan:5901"_s, u"vnc://vnc:5901"_s, u"VNCS://box"_s}) {
            QVERIFY2(!vnc::schemeAmiss(typed), qPrintable(typed));
        }
        // Outside review c9a-4, L1: what Qt drops from a host or makes another letter of, as it reads a name (a soft
        // hyphen, a sign of no width, a mark of the byte order; letters of the full width), passed the refusal above,
        // which looks at the text as typed: Qt read "vncs:/10.0.0.6" behind one as a server at a host called "vncs",
        // with no port, and so did a scheme typed twice, also as the box that adds one makes it where VNC servers are
        // chosen ("vnc://" before what was typed). The host is held to what was typed, as the web's vnc_url holds it to
        // its device_url: letters of the twenty-six, digits, dots, hyphens and the underscore, or numbers written the
        // one way; and a colon with no port behind it is no port.
        const auto sign = [](char16_t number) { return QString(QChar(number)); };
        const QString fullWidth = sign(0xFF56) + sign(0xFF4E) + sign(0xFF43) + sign(0xFF53); // "vncs" of the full width
        const QStringList droppedOrMapped{sign(0x00AD) + u"vncs:/10.0.0.6:5901"_s,
                                          sign(0x200B) + u"vncs:/10.0.0.6:5901"_s,
                                          sign(0x2060) + u"vncs:/10.0.0.6"_s,
                                          sign(0xFEFF) + u"vncs:/10.0.0.6"_s,
                                          u"vn"_s + sign(0x00AD) + u"cs:/10.0.0.6"_s,
                                          fullWidth + u":/10.0.0.6"_s,
                                          u"vnc"_s + sign(0x017F) + u":/10.0.0.6"_s,
                                          u"vnc://vncs:/10.0.0.6:5901"_s,
                                          u"vncs://vnc:/10.0.0.6"_s,
                                          u"VNC://VNCS:/10.0.0.6"_s,
                                          u"box.lan:"_s,
                                          u"vncs://box.lan:"_s,
                                          sign(0x00AD) + u"vncs:5901"_s, // (no slash: a host "vncs" at 5901)
                                          sign(0xFEFF) + u"vnc:5901"_s,
                                          fullWidth + u":5901"_s};
        for (const QString& typed : droppedOrMapped) {
            // As typed, and as the box makes it where VNC servers are chosen.
            for (const QString& made : {typed, u"vnc://"_s + typed}) {
                const base::Result<QString> refused = vnc::addressFrom(made);
                QVERIFY2(!refused.ok(), qPrintable(made + u" -> "_s + (refused.ok() ? refused.value() : QString())));
                QCOMPARE(refused.error().code, std::string("invalid"));
            }
        }
        // Outside review fin-1, A-L1: a question mark or a cross, where Qt and the web end a host and its port, is no
        // part of a VNC server's address anywhere (it has no question and no place in a page to be asked). Read so, a
        // colon before one was a host with no port ("vncs:" of "vnc://vncs:?/10.0.0.6": a server at a host called
        // "vncs"), and a port behind one was dropped ("10.0.0.6?:5901" was 10.0.0.6 at 5900). Refused, as typed and as
        // the box makes it where VNC servers are chosen, with nothing of what was typed (stricter than the web, which
        // reads them so).
        for (const QString& typed :
             {u"vnc://vncs:?/10.0.0.6"_s, u"vnc://vncs:?/10.0.0.6:5901"_s, u"vnc://vncs:?x"_s, u"vnc://vncs:#5901"_s,
              u"vncs://box:#"_s, u"vncs://box.lan:?x"_s, u"10.0.0.6?:5901"_s, u"10.0.0.6#5901"_s, u"10.0.0.6#:5901"_s,
              u"vnc://10.0.0.6?:5901"_s, u"box.lan?"_s, u"box.lan:5901#"_s, u"[::1]?:5901"_s, u"vnc://box.lan/a?b"_s}) {
            for (const QString& made : {typed, u"vnc://"_s + typed}) {
                const base::Result<QString> refused = vnc::addressFrom(made);
                QVERIFY2(!refused.ok(), qPrintable(made + u" -> "_s + (refused.ok() ? refused.value() : QString())));
                QCOMPARE(refused.error().code, std::string("invalid"));
                QCOMPARE(refused.error().message, std::string("Not the address of a VNC server"));
            }
        }
        // Stricter than the web's vnc_url in more than that, as SPEC lists it (Add a KVM): a tab, a line's end or
        // another sign of control anywhere, which the web drops, or strips at the ends, and reads on past; a name Qt
        // will not take (a part that begins or ends with a hyphen, one longer than 63 signs, two dots together), which
        // the web takes; and what Qt reads as numbers, which the web takes for a name ("0b0" is 0.0.0.0 to Qt, "123" is
        // 0.0.0.123). Each is refused here.
        for (const QString& typed : {u"10.0.0.6"_s + sign(0x09) + u":5901"_s, u"10.0.0.6"_s + sign(0x0A) + u":5901"_s,
                                     u"10.0."_s + sign(0x0D) + u"0.6"_s, sign(0x1F) + u"10.0.0.6"_s,
                                     sign(0x01) + u"box.lan"_s, u"box.lan"_s + sign(0x1C), u"-box.lan"_s, u"box-.lan"_s,
                                     QString(64, u'a') + u".lan"_s, u"a..b"_s, u"0b0"_s, u"123"_s}) {
            const base::Result<QString> made = vnc::addressFrom(typed);
            QVERIFY2(!made.ok(), qPrintable(typed + u" -> "_s + (made.ok() ? made.value() : QString())));
        }
        // A name of letters beyond the twenty-six, typed so, is refused as the web refuses it; written in its xn-- form
        // it is one. Numbers are written the one way, as a KVM's are (and as the web has them): "127.1" and "0x7f.1",
        // which Qt takes for 127.0.0.1, are none.
        for (const QString& typed :
             {u"m"_s + sign(0xFC) + u"nchen.lan"_s, u"127.1"_s, u"0x7f.0.0.1:5901"_s, u"010.1.1.1"_s, u"box.1"_s}) {
            QVERIFY2(!vnc::addressFrom(typed).ok(), qPrintable(typed));
        }
        QCOMPARE(written(u"xn--mnchen-3ya.lan:5901"_s), u"vnc://xn--mnchen-3ya.lan:5901"_s);
        QCOMPARE(written(u"vncs://[0:0:0:0:0:0:0:1]:5901"_s), u"vncs://[::1]:5901"_s);
        QCOMPARE(written(u"[::FFFF:127.0.0.1]"_s), u"vnc://[::ffff:127.0.0.1]"_s);
        QCOMPARE(written(u"vnc_box.lan:05901"_s), u"vnc://vnc_box.lan:5901"_s);
        QCOMPARE(written(u"10.0.0.6:5901/"_s), u"vnc://10.0.0.6:5901"_s);
        const vnc::Place plain = vnc::placeOf(u"vnc://box.lan"_s);
        QCOMPARE(plain.host, u"box.lan"_s);
        QCOMPARE(plain.port, 5900);
        QVERIFY(!plain.tls);
        const vnc::Place secure = vnc::placeOf(u"vncs://[::1]:5901"_s);
        QCOMPARE(secure.host, u"::1"_s);
        QCOMPARE(secure.port, 5901);
        QVERIFY(secure.tls);
        QCOMPARE(vnc::lineAddress(u"vncs://[::1]:5901"_s), QUrl(u"https://[::1]:5901"_s));
        QCOMPARE(vnc::lineAddress(u"vnc://box.lan"_s), QUrl(u"http://box.lan:5900"_s));
        QVERIFY(vnc::namesOne(u" VNCS://box"_s));
        QVERIFY(!vnc::namesOne(u"https://box"_s));
    }

    void aVncServerShowsItsScreenAndSaysWhatItIs()
    {
        SignInPacing pacing;
        VncByHand server;
        VncDevice device(at(server.url()), u"secret"_s, quick(pacing));
        const Status said = lookUntil(device, [](const Status& one) { return one.state == u"online"_s; });
        QCOMPARE(said.state, u"online"_s);
        QCOMPARE(said.signal, std::optional<bool>(true));
        QCOMPARE(said.width, 160);
        QCOMPARE(said.height, 100);
        QCOMPARE(said.model, u"stand-in VNC"_s);
        QCOMPARE(said.version, u"RFB 3.8"_s);
        QCOMPARE(said.capabilities, std::optional<QStringList>(VncDevice::can()));
        QCOMPARE(VncDevice::can(), (QStringList{u"screen"_s, u"keys"_s, u"text"_s, u"live"_s, u"control"_s}));
        const base::Result<Snapshot> picture = pictureOf(device);
        QVERIFY2(picture.ok(), picture.ok() ? "" : picture.error().message.c_str());
        QVERIFY(!picture.value().picture.isEmpty()); // (the card's still, as a server's screen has one)
        QCOMPARE(server.passwordTries, 1);
        QVERIFY(server.shared == std::vector<int>{1});
        // The password the server took is noted so: nothing stands for it any more (no sign-in out, no hold).
        QVERIFY(!pacing.standing(SignInPacing::what(u"login", QUrl(server.url()), {}, u"secret"_s)).has_value());
        QCOMPARE(server.connections, 1); // (the looks and the pictures share the one connection)
    }

    void aServersNameIsOneLineOfWhatCanBeShownCutAtAWholeCharacter()
    {
        // Outside review c9a-2, L5, the web's kvm.plain: a server's name as one line of what can be shown, each
        // character whole. One beyond the first plane (two UTF-16 units) is kept, as the web keeps what Python finds
        // printable; a format character (a bidi control) is a blank; and where the name is cut (80 for its name, 40
        // for the model its card shows) it is cut before such a character, never through it.
        const QString picture = QString::fromStdU32String(std::u32string(1, char32_t{0x1F5A5}));
        const auto identityOf = [](VncDevice& device) {
            return waitedFor<base::Result<VncDevice::Identity>>(
                [&device](auto done) { device.identify(std::move(done)); }, 15000,
                base::Error{"never", "Not answered"});
        };
        const struct {
            QString given;
            QString name;
            QString model;
        } cases[] = {
            {u"Rack "_s + picture + u" "_s + QChar(char16_t{0x202E}) + u"evil"_s, u"Rack "_s + picture + u" evil"_s,
             u"Rack "_s + picture + u" evil"_s},
            {QString(39, u'a') + picture, QString(39, u'a') + picture, QString(39, u'a')},
            {QString(79, u'b') + picture + u"c"_s, QString(79, u'b'), QString(40, u'b')},
        };
        for (const auto& one : cases) {
            SignInPacing pacing;
            VncByHand server;
            server.name = one.given.toStdString();
            VncDevice device(at(server.url()), u"secret"_s, quick(pacing));
            const base::Result<VncDevice::Identity> said = identityOf(device);
            QVERIFY2(said.ok(), said.ok() ? "" : said.error().message.c_str());
            QCOMPARE(said.value().model, one.name);
            const Status now = lookUntil(device, [](const Status& status) { return status.state == u"online"_s; });
            QCOMPARE(now.model, one.model);
        }
    }

    void aWrongPasswordIsSaidAndNotOfferedAgainAndAgain()
    {
        SignInPacing pacing;
        VncByHand server;
        VncDevice device(at(server.url()), u"wrong"_s, quick(pacing));
        const Status said = lookUntil(device, [](const Status& one) { return one.state == u"auth"_s; });
        QCOMPARE(said.state, u"auth"_s);
        QCOMPARE(said.errorCode, u"auth_failed"_s);
        QCOMPARE(said.errorMessage, u"Login rejected - check the username and password"_s);
        QVERIFY(!said.errorMessage.contains(u"wrong"_s));
        // Looked at and asked for pictures again and again, it is not sent again meanwhile.
        for (int round = 0; round < 15; ++round) {
            device.look();
            device.askSnapshot(320, [](const base::Result<Snapshot>& /*made*/) {});
            QTest::qWait(100);
        }
        QCOMPARE(server.passwordTries, 1);
        QCOMPARE(device.status().errorCode, u"auth_failed"_s);
        // Another driver of it (an edit made a new one) holds back the same.
        VncDevice again(at(server.url()), u"wrong"_s, quick(pacing));
        QCOMPARE(lookedAt(again).errorCode, u"auth_failed"_s);
        QTest::qWait(300);
        QCOMPARE(server.passwordTries, 1);
    }

    void twoDriversOfOneServerNeverBothSendItsPassword()
    {
        // Outside review 2.4: "one password at a time" holds when the answer goes, and not only when the way in is
        // made. The wall's driver and the Change box's (two drivers of one server, with one password) both make their
        // way in before either has sent: the first whose challenge comes answers it, and the other sends nothing while
        // that one is out (and, the password refused, nothing during its wait): a wrong password is tried once, not
        // twice at once.
        SignInPacing pacing;
        VncByHand server;
        VncDevice wall(at(server.url()), u"wrong"_s, quick(pacing));
        VncDevice box(at(server.url()), u"wrong"_s, quick(pacing));
        wall.look();
        box.look();
        QTRY_VERIFY_WITH_TIMEOUT(server.connections >= 2, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(server.rejected >= 1, 5000);
        for (int round = 0; round < 20; ++round) {
            wall.look();
            box.look();
            QTest::qWait(100);
        }
        QCOMPARE(server.passwordTries, 1);
        QCOMPARE(server.rejected, 1);
        QCOMPARE(lookedAt(wall).errorCode, u"auth_failed"_s);
        QCOMPARE(lookedAt(box).errorCode, u"auth_failed"_s);
    }

    void aServerThatWantsAPasswordNobodySavedIsSaidAsThat()
    {
        SignInPacing pacing;
        VncByHand server;
        VncDevice device(at(server.url()), QString(), quick(pacing));
        const Status said = lookUntil(device, [](const Status& one) { return one.state == u"auth"_s; });
        QCOMPARE(said.errorCode, u"no_password"_s);
        QCOMPARE(said.errorMessage, u"No password saved for this device"_s);
        QCOMPARE(server.passwordTries, 0); // (nothing was sent for a password that is not there)
        // ...and it is not connected to again at every look meanwhile (asked again after its hold, two seconds here).
        const int connections = server.connections;
        for (int round = 0; round < 10; ++round) {
            device.look();
            QTest::qWait(100);
        }
        QCOMPARE(server.connections, connections);
    }

    void aServerWhosePasswordWaitsIsAskedWhetherItIsThereAndIsOfflineWhenGone_data()
    {
        QTest::addColumn<QString>("password");
        QTest::addColumn<QString>("code");
        QTest::newRow("a rejected password") << u"wrong"_s << u"auth_failed"_s;
        QTest::newRow("none saved") << QString() << u"no_password"_s;
    }

    void aServerWhosePasswordWaitsIsAskedWhetherItIsThereAndIsOfflineWhenGone()
    {
        // Outside review L1, the web's _gone_meanwhile_vnc: while a password waits (rejected, or none saved), whether
        // the server is there at all is asked by its greeting every STILL_THERE_EVERY, with nothing sent; gone, it is
        // offline, and back, the password waits as it did.
        QFETCH(QString, password);
        QFETCH(QString, code);
        SignInPacing pacing;
        auto server = std::make_unique<VncByHand>();
        const quint16 port = server->port();
        VncDevice::Pace pace = quick(pacing);
        pace.stillThereEveryMs = 600;
        pace.noPasswordHoldMs = 60000;
        VncDevice device(at(server->url()), password, pace);
        QCOMPARE(lookUntil(device, [](const Status& one) { return one.state == u"auth"_s; }).errorCode, code);
        const int tries = password.isEmpty() ? 0 : 1;
        QCOMPARE(server->passwordTries, tries);
        const qint64 heard = server->bytesHeard;
        const int connections = server->connections;
        // Looked at for a while: asked by its greeting more than once, and sent nothing.
        static_cast<void>(lookUntil(
            device, [&server, connections](const Status& /*now*/) { return server->connections >= connections + 2; }));
        QVERIFY(server->connections >= connections + 2);
        // ...at most every STILL_THERE_EVERY (0.6 s here), and not at every look: looked at 15 times more, and then, by
        // the stand-in's clock, any two of its connections (the session, then the greetings) n apart came more than
        // (n - 1) times 0.6 s apart. A greeting is asked only once the last has come, and 0.6 s after that one was
        // asked (and the first 0.6 s after the session's end), and the last came after the server let the one before
        // in: so a slow PC only spreads them. (They were counted in the 15 looks until 2026-11-28, at most 4, which
        // a PC that makes the looks longer than 160 ms each turned into 5.)
        for (int round = 0; round < 15; ++round) {
            device.look();
            QTest::qWait(100);
        }
        const std::vector<qint64>& came = server->connectedAtMs;
        QString apart;
        for (std::size_t one = 1; one < came.size(); ++one) {
            apart += QString::number(came.at(one) - came.at(one - 1)) + u" "_s;
        }
        for (std::size_t later = 2; later < came.size(); ++later) {
            for (std::size_t one = 0; one + 1 < later; ++one) {
                const auto between = static_cast<qint64>(later - one - 1);
                QVERIFY2(came.at(later) - came.at(one) >= between * 600 - 50,
                         qPrintable(u"Greeted closer than every 0.6 s, apart: "_s + apart));
            }
        }
        QCOMPARE(server->bytesHeard, heard);
        QCOMPARE(server->passwordTries, tries);
        QCOMPARE(device.status().errorCode, code);
        server.reset();
        const Status gone = lookUntil(device, [](const Status& one) { return one.state == u"offline"_s; });
        QCOMPARE(gone.state, u"offline"_s);
        QCOMPARE(gone.errorCode, u"unreachable"_s);
        server = std::make_unique<VncByHand>(std::nullopt, port);
        QCOMPARE(server->port(), port);
        const Status back = lookUntil(device, [](const Status& one) { return one.state == u"auth"_s; });
        QCOMPARE(back.errorCode, code);
        QCOMPARE(server->passwordTries, 0);
        QCOMPARE(server->bytesHeard, qint64{0});
    }

    void aCertificateThatChangedWhileAPasswordWaitsIsSaidAsTheCertificatesError()
    {
        // Outside review c9a-2, L1 (the builder's difference 3, not taken), the web's _gone_meanwhile_vnc: while a
        // password waits, a greeting whose line shows another certificate than the server is known by is no server
        // gone. It is said as the screen says it ("cert_mismatch", "error", whose card offers "Review certificate"),
        // and not a byte goes to what shows it.
        SignInPacing pacing;
        auto first = std::make_unique<VncByHand>(tlsOf(u"first"_s));
        const quint16 port = first->port();
        VncDevice::Pace pace = quick(pacing);
        pace.stillThereEveryMs = 600;
        VncDevice device({first->url(), true, sha256Of(u"first"_s)}, u"wrong"_s, pace);
        QCOMPARE(lookUntil(device, [](const Status& one) { return one.state == u"auth"_s; }).errorCode,
                 u"auth_failed"_s);
        first.reset();
        VncByHand other(tlsOf(u"second"_s), port);
        QCOMPARE(other.port(), port);
        const Status said = lookUntil(device, [](const Status& one) { return one.errorCode == u"cert_mismatch"_s; });
        QCOMPARE(said.errorCode, u"cert_mismatch"_s);
        QCOMPARE(said.state, u"error"_s);
        QCOMPARE(said.errorMessage, u"Certificate does not match the one saved for this device"_s);
        QTest::qWait(300);
        QCOMPARE(other.passwordTries, 0);
        QCOMPARE(other.bytesHeard, qint64{0});
    }

    // Asked again and again, a server that shows another certificate went from "error" to "connecting" and back at each
    // try, and its card lost "Review certificate" for as long: the reason stays until a session is let in.
    void anotherCertificateIsSaidWhileItIsAskedAgainToo()
    {
        SignInPacing pacing;
        VncByHand server(tlsOf(u"second"_s));
        VncDevice::Pace pace = quick(pacing);
        pace.errorHoldMs = 50;
        pace.backoffMostMs = 50;
        VncDevice device({server.url(), true, sha256Of(u"first"_s)}, u"secret"_s, pace);
        const auto isSaid = [](const Status& one) {
            return one.errorCode == u"cert_mismatch"_s && one.state == u"error"_s;
        };
        QVERIFY(isSaid(lookUntil(device, isSaid)));
        // Looked at at each step of the tries that follow: as one may be begun, and as it is under way.
        int askedAgain = 0;
        QStringList otherwise;
        QElapsedTimer took;
        took.start();
        while (askedAgain < 3 && took.elapsed() < 20'000) {
            if (!device.screen().standing()) {
                ++askedAgain;
                for (const bool underWay : {false, true}) {
                    if (underWay) {
                        device.look();
                    }
                    if (const Status now = device.status(); !isSaid(now)) {
                        otherwise.append(now.state + u' ' + now.errorCode);
                    }
                }
                static_cast<void>(
                    QTest::qWaitFor([&device] { return device.screen().standing().has_value(); }, 10'000));
            }
            QTest::qWait(5);
        }
        QCOMPARE(askedAgain, 3);
        QVERIFY2(otherwise.isEmpty(), qPrintable(otherwise.join(u" | "_s)));
        QCOMPARE(server.passwordTries, 0);
    }

    void aSessionRefusedBeforeItsLineIsNoHearingOfTheServer()
    {
        // The second reading's note on the builder's difference 2: only a session that opened its line has heard the
        // server. One whose password the pacing held back by itself (another driver's refusal of that very password)
        // asks the greeting at its next look, and not a whole STILL_THERE_EVERY later.
        SignInPacing pacing;
        auto server = std::make_unique<VncByHand>();
        VncDevice::Pace pace = quick(pacing);
        pace.stillThereEveryMs = 30000;
        VncDevice first(at(server->url()), u"wrong"_s, pace);
        QCOMPARE(lookUntil(first, [](const Status& one) { return one.state == u"auth"_s; }).errorCode,
                 u"auth_failed"_s);
        QCOMPARE(server->passwordTries, 1);
        const int connections = server->connections;
        VncDevice second(at(server->url()), u"wrong"_s, pace);
        QCOMPARE(lookUntil(second, [](const Status& one) { return one.state == u"auth"_s; }).errorCode,
                 u"auth_failed"_s);
        QCOMPARE(server->passwordTries, 1); // (held back: nothing went)
        static_cast<void>(lookUntil(
            second, [&server, connections](const Status& /*now*/) { return server->connections > connections; }));
        QVERIFY(server->connections > connections);
        QCOMPARE(server->passwordTries, 1);
    }

    void duringAWaitBetweenEndsInARowAServerThatIsGoneIsOffline()
    {
        // Outside review c9a-2, L2, the web's STILL_THERE_IN_A_WAIT: during a wait between ends in a row, whether the
        // server is there at all is asked by its greeting every so often (two minutes; here 0.6 s), with nothing sent;
        // gone, it is offline, and not said to end every connection until the rung is over. (Each connection serves on
        // any PC, ended at its eighth request: see aServerThatEndsEveryConnectionIsSaidToDoSoAndAViewerHasItAtOnce. It
        // was 600 ms after its ServerInit by the stand-in's clock, settledMs 300 ms.)
        SignInPacing pacing;
        auto server = std::make_unique<VncByHand>();
        server->endsAtRequest = 8;
        VncDevice::Pace pace = patient(pacing);
        pace.cutLadderMs = {20000, 40000, 60000};
        pace.stillThereInAWaitMs = 600;
        VncDevice device(at(server->url()), u"secret"_s, pace);
        const Status waiting = lookUntil(
            device, [](const Status& one) { return one.state == u"error"_s && one.errorCode == u"bad_response"_s; },
            true, hangLooks);
        QVERIFY2(
            waiting.state == u"error"_s,
            qPrintable(u"It hung: no wait between ends in a row in %1 looks (%2, %3, %4 connections)"_s.arg(hangLooks)
                           .arg(waiting.state, waiting.errorMessage)
                           .arg(server->connections)));
        QVERIFY2(waiting.errorMessage.startsWith(u"The VNC server ends every connection"_s),
                 qPrintable(waiting.errorMessage));
        // Asked by its greeting while it waits, and sent nothing for that.
        const int connections = server->connections;
        const qint64 heard = server->bytesHeard;
        static_cast<void>(lookUntil(
            device, [&server, connections](const Status& /*now*/) { return server->connections > connections; }));
        QVERIFY(server->connections > connections);
        QCOMPARE(server->bytesHeard, heard);
        QCOMPARE(device.status().state, u"error"_s);
        server.reset();
        const Status gone = lookUntil(device, [](const Status& one) { return one.state == u"offline"_s; });
        QCOMPARE(gone.state, u"offline"_s);
        QCOMPARE(gone.errorCode, u"unreachable"_s);
    }

    void aServerThatAsksForNoPasswordIsShownWithoutOne()
    {
        SignInPacing pacing;
        VncByHand server;
        server.password.reset();
        VncDevice device(at(server.url()), QString(), quick(pacing));
        QCOMPARE(lookUntil(device, [](const Status& one) { return one.state == u"online"_s; }).state, u"online"_s);
        QVERIFY(pictureOf(device).ok());
    }

    void aServerThatGoesAwayIsOfflineAndBackWhenItReturns()
    {
        SignInPacing pacing;
        auto server = std::make_unique<VncByHand>();
        const quint16 port = server->port();
        const QString url = server->url();
        VncDevice device(at(url), u"secret"_s, quick(pacing));
        QCOMPARE(lookUntil(device, [](const Status& one) { return one.state == u"online"_s; }).state, u"online"_s);
        server.reset();
        const Status gone = lookUntil(device, [](const Status& one) { return one.state == u"offline"_s; });
        QCOMPARE(gone.state, u"offline"_s);
        server = std::make_unique<VncByHand>(std::nullopt, port);
        QCOMPARE(server->port(), port);
        QCOMPARE(lookUntil(device, [](const Status& one) { return one.state == u"online"_s; }).state, u"online"_s);
    }

    void keysAndCtrlAltDelReachTheServerAndNothingElseIsOffered()
    {
        SignInPacing pacing;
        VncByHand server;
        VncDevice device(at(server.url()), u"secret"_s, quick(pacing));
        QCOMPARE(lookUntil(device, [](const Status& one) { return one.state == u"online"_s; }).state, u"online"_s);
        QVERIFY(actOn(device, Action::press(u"MetaLeft,KeyL"_s)).ok());
        QVERIFY(!actOn(device, Action::press(u"not keys!"_s)).ok());
        // A key there is none of, in the web's words (outside review L4).
        const base::Result<Done> noKey = actOn(device, Action::press(u"Lang1"_s));
        QVERIFY(!noKey.ok());
        QCOMPARE(noKey.error().message, std::string("There is no Lang1 key to send to a VNC server"));
        QVERIFY(actOn(device, Action::plain(u"ctrl_alt_del"_s)).ok());
        for (const QString& other : {u"atx_power"_s, u"reboot"_s, u"jiggler_on"_s, u"power_on"_s}) {
            const base::Result<Done> refused = actOn(device, Action::plain(other));
            QVERIFY2(!refused.ok(), qPrintable(other));
            QCOMPARE(refused.error().code, std::string("invalid"));
        }
        QVERIFY(!actOn(device, Action::wake(u"AA:BB:CC:DD:EE:FF"_s)).ok());
        const base::Result<QList<WakeTarget>> listed =
            waitedFor<base::Result<QList<WakeTarget>>>([&device](auto done) { device.askWakeTargets(std::move(done)); },
                                                       5000, base::Error{"never", "Not answered"});
        QVERIFY(listed.ok() && listed.value().isEmpty());
        QTRY_COMPARE(server.keys.size(), std::size_t{4 + 6});
        const std::vector<std::pair<std::uint32_t, bool>> expected{
            {0xFFEB, true}, {0x6C, true},   {0x6C, false},  {0xFFEB, false}, // Super_L, l
            {0xFFE3, true}, {0xFFE9, true}, {0xFFFF, true}, {0xFFFF, false}, {0xFFE9, false}, {0xFFE3, false}};
        QVERIFY(server.keys == expected);
    }

    void textIsTypedByItsKeysymsWithNoShiftOfThisProgramsOwn()
    {
        // The server's keyboard layout makes each keysym a key: no US Shift around a capital or a sign (the web's
        // text_events with us_shift False), and what no keysym says is refused, by its place, before anything goes.
        SignInPacing pacing;
        VncByHand server;
        VncDevice device(at(server.url()), u"secret"_s, quick(pacing));
        QCOMPARE(lookUntil(device, [](const Status& one) { return one.state == u"online"_s; }).state, u"online"_s);
        QVERIFY(actOn(device, Action::type(u"Hi!"_s, true)).ok());
        QTRY_COMPARE(server.keys.size(), std::size_t{8});
        const std::vector<std::pair<std::uint32_t, bool>> typed{{0x48, true},   {0x48, false},  {0x69, true},
                                                                {0x69, false},  {0x21, true},   {0x21, false},
                                                                {0xFF0D, true}, {0xFF0D, false}};
        QVERIFY(server.keys == typed);
        QVERIFY(actOn(device, Action::type(u"caf"_s + QChar(0xE9) + u" "_s + QChar(0x20AC), false)).ok());
        QTRY_COMPARE(server.keys.size(), std::size_t{8 + 12});
        std::vector<std::uint32_t> down;
        for (std::size_t at = 8; at < server.keys.size(); ++at) {
            if (server.keys.at(at).second) {
                down.push_back(server.keys.at(at).first);
            }
        }
        QVERIFY(down == (std::vector<std::uint32_t>{0x63, 0x61, 0x66, 0xE9, 0x20, 0x01000000 + 0x20AC}));
        const base::Result<Done> empty = actOn(device, Action::type(QString(), false));
        QVERIFY(!empty.ok());
        QCOMPARE(empty.error().code, std::string("invalid"));
        const base::Result<Done> control = actOn(device, Action::type(u"ab"_s + QChar(0x01) + u"secret"_s, false));
        QVERIFY(!control.ok());
        QCOMPARE(control.error().code, std::string("invalid"));
        QCOMPARE(control.error().message, std::string("Character 3 of the text cannot be typed on a VNC server"));
        QTest::qWait(200);
        QCOMPARE(server.keys.size(), std::size_t{8 + 12}); // (nothing of a refused text went)
        // Half a character by itself (outside review L3): refused by its place, as the web's keysym_of refuses it; a
        // pair of halves is one character, a keysym of its own.
        const base::Result<Done> half = actOn(device, Action::type(u"ab"_s + QChar(0xD800) + u"c"_s, false));
        QVERIFY(!half.ok());
        QCOMPARE(half.error().message, std::string("Character 3 of the text cannot be typed on a VNC server"));
        QVERIFY(actOn(device, Action::type(QString(QChar(0xD83D)) + QChar(0xDE00), false)).ok());
        QTRY_COMPARE(server.keys.size(), std::size_t{8 + 12 + 2});
        QCOMPARE(server.keys.at(8 + 12).first, std::uint32_t{0x01000000 + 0x1F600});
    }

    void anEnterAfterATextIsPressedInTheTextsOwnTyping()
    {
        // Outside review 2.3: Enter after a text belongs to the text's own typing, in its turn of the keyboard, as the
        // web types it (the text with a line's end after it): never a typing of its own after it, which would wait
        // behind whatever was asked for meanwhile, and ask for the keyboard anew, and be given a new session's where
        // the text was lost on a line that fell. Here a key asked for just after the text comes after its Enter.
        const std::vector<std::pair<std::uint32_t, bool>> inTurn{{0x6C, true},  {0x6C, false},  {0x73, true},
                                                                 {0x73, false}, {0xFF0D, true}, {0xFF0D, false},
                                                                 {0x61, true},  {0x61, false}};
        // (Begun anew where its session ended under it, as where the PC stood still for a quarter of a second:
        // DeviceLine::Limits::lateAfterMs. What such a typing says is looked at in the cases after this one.)
        bool oneSession = false;
        for (int beginning = 0; beginning < 3 && !oneSession; ++beginning) {
            SignInPacing pacing;
            VncByHand server;
            VncDevice device(at(server.url()), u"secret"_s, quick(pacing));
            QCOMPARE(lookUntil(device, [](const Status& one) { return one.state == u"online"_s; }).state, u"online"_s);
            const QSignalSpy ended(&device.screen(), &ServerConsole::ended);
            const ActAnswer typed = actFor(device, Action::type(u"ls"_s, true));
            const ActAnswer pressed = actFor(device, Action::press(u"KeyA"_s));
            const base::Result<Done> asTyped = answerOf(typed);
            const base::Result<Done> asPressed = answerOf(pressed);
            QTRY_VERIFY(server.keys.size() >= inTurn.size() || !ended.isEmpty());
            oneSession = ended.isEmpty();
            if (!oneSession) {
                qInfo("begun anew: its session ended under it");
            } else {
                QVERIFY(asTyped.ok());
                QVERIFY(asPressed.ok());
                QVERIFY(server.keys == inTurn);
            }
        }
        QVERIFY2(oneSession, "Three times over, its session ended under it");
    }

    void aTextCutShortByItsLineIsNeverEnteredOnTheNextSession_data()
    {
        QTest::addColumn<int>("pauseMs");
        QTest::addColumn<bool>("afterAnEnd");
        // A minute between the text's piece and its Enter's: on any PC, the end is heard before the Enter's is due.
        QTest::newRow("its Enter's piece a minute after") << 60000 << false;
        // 0.3 s: the end is heard before it where the PC hears it within that, and after it on a PC that does not.
        QTest::newRow("its Enter's piece 0.3 s after") << 300 << false;
        // The session there was ended before the text had its turn: it is typed on the one after, whole, and cut short
        // there. (Until 0.6.0 the case had it that a text comes on the first connection, and was red where a PC that
        // stood still had ended that one.)
        QTest::newRow("typed on the session after one that ended, its Enter's piece a minute after") << 60000 << true;
    }

    void aTextCutShortByItsLineIsNeverEnteredOnTheNextSession()
    {
        // Outside review 2.3, the line that falls: a text of sixteen characters is a piece of its own (32 key events),
        // and its Enter the next. The server ends the connection once the text's piece has come: its Enter is pressed
        // on no session, the next one least of all, and the typing does not say it was done.
        // What the typing has answered is read as the screen tells the end, before anything else runs. With its Enter
        // a minute behind, nothing: the typing is under way, its Enter waits; it is stopped once the next session has
        // been looked at, as the wall's lock stops it. With its Enter 0.3 s behind: where it had not answered yet, it
        // ends at its next piece, which finds its session gone: "dropped", which may have been done, and never
        // "done"; where it had (the PC heard the end only after the Enter's piece was due), its Enter went on the
        // connection that had ended, which took nothing more. Until 2026-11-28 the case asked that of every PC, with
        // 0.3 s to hear the end in: a loaded PC can take longer. (As two typings, the text and then Enter as a typing
        // of its own, which asks for the keyboard anew, a minute's row is red either way: had the Enter's typing the
        // keyboard before the end was heard, it was done, and answered, at once; had it not, it has the next
        // session's, which takes keys at once here, as it is let in. anEnterAfterATextIsPressedInTheTextsOwnTyping
        // tells the two typings by their order.)
        QFETCH(int, pauseMs);
        QFETCH(bool, afterAnEnd);
        // (Begun anew where the text came nowhere: TextCutShort.)
        std::unique_ptr<TextCutShort> text;
        for (int beginning = 0; beginning < 30 && (text == nullptr || !text->came()); ++beginning) {
            if (beginning > 0) {
                qInfo("begun anew: the text came nowhere");
            }
            text = std::make_unique<TextCutShort>(pauseMs);
            QVERIFY(text->online());
            if (afterAnEnd) {
                QVERIFY2(text->endsTheSessionThereIs(), "It hung: the first session never ended");
            }
            text->type();
        }
        VncByHand& server = text->server;
        VncDevice& device = *text->device;
        const ActAnswer& typed = text->typed;
        QVERIFY2(text->came(), "Thirty times over, no connection had the whole text and ended");
        const std::optional<base::Result<Done>> answered = text->atTheEnd.value_or(std::nullopt);
        const QString said = !answered        ? u"nothing"_s
                             : answered->ok() ? u"done"_s
                                              : QString::fromStdString(answered->error().code);
        const bool aMinute = pauseMs >= 60000;
        if (aMinute) {
            QVERIFY2(!answered, qPrintable(u"The typing had answered as its line's end was told: "_s + said));
        } else if (!answered) {
            const base::Result<Done> ended = answerOf(typed, 30000);
            QVERIFY2(!ended.ok(), "A typing whose session had ended was said to be done");
            QVERIFY2(VncDevice::mayHaveBeenDone(ended.error()), ended.error().code.c_str());
        } else {
            QVERIFY2(answered->ok() || VncDevice::mayHaveBeenDone(answered->error()), qPrintable(said));
        }
        // The next session comes, and nothing of the text goes on it: the server has the text's own keys, once, and
        // all of them on the one connection. (Its keys may be let go of there, each, once more: whether the server read
        // that on a line that fell nobody can say.)
        const int before = text->handshakesThen;
        lookUntil(device, [&server, before](const Status& /*one*/) { return server.handshakes > before; });
        QVERIFY2(server.handshakes > before, qPrintable(QString::number(server.handshakes)));
        QTest::qWait(500);
        const int on = server.keysOn.front();
        QVERIFY2(!afterAnEnd || on > 1, "The text was typed on the session that had ended");
        std::vector<std::uint32_t> letGoOf;
        for (std::size_t at = 0; at < server.keys.size(); ++at) {
            const auto [keysym, down] = server.keys.at(at);
            QVERIFY2(keysym != 0xFF0D, qPrintable(u"An Enter on connection %1"_s.arg(server.keysOn.at(at))));
            if (server.keysOn.at(at) != on) {
                QVERIFY2(!down, qPrintable(u"%1 pressed on connection %2"_s.arg(keysym).arg(server.keysOn.at(at))));
                QVERIFY(std::ranges::find(letGoOf, keysym) == letGoOf.end());
                letGoOf.push_back(keysym);
            }
        }
        QCOMPARE(server.keys.size() - letGoOf.size(), TextCutShort::itsEvents);
        if (aMinute) {
            device.stopTyping();
            const base::Result<Done> stopped = answerOf(typed, 30000);
            QVERIFY(!stopped.ok());
            QCOMPARE(stopped.error().code, std::string("stopped"));
        }
    }

    void aTypingUnderWayStopsWhereItStandsWhenItIsToGoNoFurther()
    {
        // The outside review of the wave 2 desktop, 6.18: the lock stopped new actions and the rest of a run, and not
        // an action already handed to the driver: a long text, and its Enter, were typed to the end after Lock.
        // Stopped, the typing ends where it stands, with nothing down, no Enter after it, and its action said
        // "stopped"; and the wall stops every one of its drivers' (as the lock asks it).
        SignInPacing pacing;
        VncByHand server;
        VncDevice::Pace pace = quick(pacing);
        pace.screen.keysAtOnce = 2;
        pace.screen.piecePauseMs = 50;
        VncDevice device(at(server.url()), u"secret"_s, pace);
        QCOMPARE(lookUntil(device, [](const Status& one) { return one.state == u"online"_s; }).state, u"online"_s);
        const QString text(40, u'x');
        std::optional<base::Result<Done>> said;
        device.act(Action::type(text, true), [&said](base::Result<Done> how) { said = std::move(how); });
        QTRY_VERIFY(server.keys.size() >= 4);
        device.stopTyping();
        QTRY_VERIFY(said.has_value());
        const base::Result<Done> stopped = said.value_or(Done{});
        QVERIFY(!stopped.ok());
        QCOMPARE(stopped.error().code, std::string("stopped"));
        QTest::qWait(300);
        QVERIFY2(server.keys.size() < 2 * static_cast<std::size_t>(text.size()),
                 qPrintable(QString::number(server.keys.size())));
        QVERIFY(std::ranges::none_of(server.keys, [](const auto& key) { return key.first == 0xFF0D; }));
        QVERIFY(server.stillDown().empty());
        // And typed again, it goes whole.
        QVERIFY(actOn(device, Action::type(u"ok"_s, false)).ok());

        // The wall's, for every driver it holds.
        VncByHand walled;
        const QTemporaryDir folder;
        Settings settings(folder.filePath(u"settings.json"_s));
        testing::MemorySecrets secrets;
        KvmdDevice::Pace kvmd;
        kvmd.pacing = std::make_shared<SignInPacing>();
        DriverPaces paces = DriverPaces::alike(kvmd);
        paces.vnc = pace;
        LocalWall wall(settings, secrets, paces);
        OwnKvm kvm;
        kvm.kind = u"vnc"_s;
        kvm.address = walled.url();
        const base::Result<QString> id = wall.add(kvm, u"secret"_s);
        QVERIFY(id.ok());
        std::optional<base::Result<Done>> wallSaid;
        wall.act(id.value(), Action::type(text, true),
                 [&wallSaid](base::Result<Done> how) { wallSaid = std::move(how); });
        QTRY_VERIFY_WITH_TIMEOUT(walled.keys.size() >= 4, 10000);
        wall.stopEveryTyping();
        QTRY_VERIFY(wallSaid.has_value());
        const base::Result<Done> wallStopped = wallSaid.value_or(Done{});
        QVERIFY(!wallStopped.ok());
        QCOMPARE(wallStopped.error().code, std::string("stopped"));
        QTest::qWait(300);
        QVERIFY(walled.keys.size() < 2 * static_cast<std::size_t>(text.size()));
        QVERIFY(std::ranges::none_of(walled.keys, [](const auto& key) { return key.first == 0xFF0D; }));
    }

    void itsScreenLiveWithItsKeysAndPointer()
    {
        SignInPacing pacing;
        VncByHand server;
        VncDevice device(at(server.url()), u"secret"_s, quick(pacing));
        QCOMPARE(lookUntil(device, [](const Status& one) { return one.state == u"online"_s; }).state, u"online"_s);
        const std::unique_ptr<OwnLive> own = device.makeLive();
        const std::unique_ptr<Live> live = own->open(Live::Need{});
        int pictures = 0;
        QObject::connect(live.get(), &Live::pictureCame, live.get(), [&pictures] { ++pictures; });
        QTRY_VERIFY_WITH_TIMEOUT(pictures > 0, 5000);
        live->askControl(true);
        QTRY_VERIFY_WITH_TIMEOUT(live->hasControl(), 5000);
        live->key(0x04, true); // a
        live->key(0x04, false);
        live->pointerAt(16384, 16384);
        QTRY_VERIFY(std::ranges::find(server.keys, std::pair<std::uint32_t, bool>{0x61, false}) != server.keys.end());
        QVERIFY(std::ranges::find(server.keys, std::pair<std::uint32_t, bool>{0x61, true}) != server.keys.end());
        QTRY_VERIFY(!server.pointers.empty());
        QVERIFY(std::abs(server.pointers.back().x - 80) <= 1 && std::abs(server.pointers.back().y - 50) <= 1);
        // Taken away: the live ends in those words.
        QSignalSpy closed(live.get(), &Live::closed);
        own->end(base::Error{"removed", "The VNC server was taken off the wall"});
        QTRY_COMPARE(closed.size(), 1);
        QVERIFY(server.stillDown().empty());
    }

    // A key held as the VNC server is taken off the wall: its "up" is read by a server that reads nothing while it
    // sends a picture, and is in the middle of one; and nothing is said behind it but the asking that tells so.
    void aKeyHeldAsItIsTakenOffTheWallComesUpAtAServerInTheMiddleOfAPicture()
    {
        SignInPacing pacing;
        VncByHand server;
        BusyFarEnd farEnd(server.port());
        VncDevice::Pace pace = quick(pacing);
        pace.screen.goodbyeWithinMs = 10'000;
        auto device = std::make_unique<VncDevice>(at(u"vnc://127.0.0.1:%1"_s.arg(farEnd.port())), u"secret"_s, pace);
        QCOMPARE(lookUntil(*device, [](const Status& one) { return one.state == u"online"_s; }).state, u"online"_s);
        const std::unique_ptr<OwnLive> own = device->makeLive();
        const std::unique_ptr<Live> live = own->open(Live::Need{});
        const QSignalSpy pictures(live.get(), &Live::pictureCame);
        QTRY_VERIFY_WITH_TIMEOUT(!pictures.isEmpty(), 5000);
        live->askControl(true);
        QTRY_VERIFY_WITH_TIMEOUT(live->hasControl(), 5000);
        live->key(0x04, true); // a
        QTRY_COMPARE_WITH_TIMEOUT(server.stillDown().size(), std::size_t{1}, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!farEnd.isSending(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(farEnd.isSending(), 5000);
        // (As the wall lets go of a card: its driver a turn of the loop later, its live here and now.)
        device.release()->deleteLater();
        own->end(base::Error{"removed", "The VNC server was taken off the wall"});
        QTRY_COMPARE_WITH_TIMEOUT(farEnd.open, 0, 10000);
        QCOMPARE(farEnd.read.count(BusyFarEnd::keyEvent(0x61, false)), 1);
        QTRY_COMPARE_WITH_TIMEOUT(server.open, 0, 10000);
        QCOMPARE(server.connections, 1);
    }

    // A screen that stands still answers no asking for what changed: as a session on it says its last, more than one
    // asking is open. Its line still ends by the server's answers, and not only when its time is over.
    void onAStillScreenTheLastWordsAreAnsweredToo()
    {
        SignInPacing pacing;
        VncByHand server;
        BusyFarEnd farEnd(server.port());
        VncDevice::Pace pace = quick(pacing);
        pace.screen.heartbeatMs = 200;
        pace.screen.goodbyeWithinMs = 60'000;
        auto device = std::make_unique<VncDevice>(at(u"vnc://127.0.0.1:%1"_s.arg(farEnd.port())), u"secret"_s, pace);
        QCOMPARE(lookUntil(*device, [](const Status& one) { return one.state == u"online"_s; }).state, u"online"_s);
        const std::unique_ptr<OwnLive> own = device->makeLive();
        const std::unique_ptr<Live> live = own->open(Live::Need{});
        const QSignalSpy pictures(live.get(), &Live::pictureCame);
        QTRY_VERIFY_WITH_TIMEOUT(!pictures.isEmpty(), 5000);
        server.answersChanges = false;
        // (Some heartbeats: a pixel asked for outright behind each asking that got no answer.)
        const QByteArray aPixel("\x03\0\0\0\0\0\0\1\0\1", 10);
        const auto before = farEnd.read.count(aPixel);
        QTRY_VERIFY_WITH_TIMEOUT(farEnd.read.count(aPixel) >= before + 3, 10000);
        live->askControl(true);
        QTRY_VERIFY_WITH_TIMEOUT(live->hasControl(), 5000);
        live->key(0x04, true); // a
        QTRY_COMPARE_WITH_TIMEOUT(server.stillDown().size(), std::size_t{1}, 5000);
        device.release()->deleteLater();
        own->end(base::Error{"removed", "The VNC server was taken off the wall"});
        QTRY_COMPARE_WITH_TIMEOUT(farEnd.open, 0, 10000);
        QCOMPARE(farEnd.read.count(BusyFarEnd::keyEvent(0x61, false)), 1);
        QCOMPARE(server.connections, 1);
    }

    // At the program's end nothing is waited for: a session whose server has not answered yet ends its line at once,
    // behind the "up" it said.
    void aSessionThatStillWaitsAtTheProgramsEndIsEndedAtOnce()
    {
        SignInPacing pacing;
        VncByHand server;
        BusyFarEnd farEnd(server.port());
        VncDevice::Pace pace = quick(pacing);
        pace.screen.goodbyeWithinMs = 60'000;
        auto device = std::make_unique<VncDevice>(at(u"vnc://127.0.0.1:%1"_s.arg(farEnd.port())), u"secret"_s, pace);
        QCOMPARE(lookUntil(*device, [](const Status& one) { return one.state == u"online"_s; }).state, u"online"_s);
        const std::unique_ptr<OwnLive> own = device->makeLive();
        const std::unique_ptr<Live> live = own->open(Live::Need{});
        const QSignalSpy pictures(live.get(), &Live::pictureCame);
        QTRY_VERIFY_WITH_TIMEOUT(!pictures.isEmpty(), 5000);
        live->askControl(true);
        QTRY_VERIFY_WITH_TIMEOUT(live->hasControl(), 5000);
        live->key(0x04, true); // a
        QTRY_COMPARE_WITH_TIMEOUT(server.stillDown().size(), std::size_t{1}, 5000);
        farEnd.keepsTheAnswers = true;
        device.release()->deleteLater();
        own->end(base::Error{"removed", "The VNC server was taken off the wall"});
        QTRY_COMPARE_WITH_TIMEOUT(farEnd.read.count(BusyFarEnd::keyEvent(0x61, false)), 1, 5000);
        QTest::qWait(300);
        QCOMPARE(farEnd.open, 1); // (it waits)
        RfbScreen::endEveryLastWord();
        QTRY_COMPARE_WITH_TIMEOUT(farEnd.open, 0, 10000);
        QCOMPARE(farEnd.read.count(BusyFarEnd::keyEvent(0x61, false)), 1);
    }

    void aVncServerOfTheSettingsIsOnTheWallWithItsSavedPassword()
    {
        // A profile holding a VNC server (as settings.json and Credential Manager keep one: SPEC section 11) opens
        // with it on this PC's own wall: its driver is a VNC server's, with the password saved for it, and its RFB
        // greeting is the asking (nothing else is asked at its address first).
        VncByHand server;
        const QTemporaryDir folder;
        OwnKvm kvm;
        kvm.id = u"5c0ffee1"_s;
        kvm.kind = u"vnc"_s;
        kvm.name = u"Build box"_s;
        kvm.address = server.url();
        kvm.askedWhatItIs = false;
        Remembered what;
        what.kvms = {kvm};
        what.kvmPasswordsKept = {kvm.id};
        Settings settings(folder.filePath(u"settings.json"_s));
        QVERIFY(settings.remember(what).ok());
        testing::MemorySecrets secrets;
        QVERIFY(secrets
                    .keep(u"kvm:5c0ffee1"_s,
                          "QKVM-KVM-2\n" + server.url().toUtf8().toPercentEncoding(":/[]") + "\nnone\nsecret")
                    .ok());
        KvmdDevice::Pace kvmd;
        kvmd.pacing = std::make_shared<SignInPacing>();
        LocalWall wall(settings, secrets, DriverPaces::alike(kvmd));
        QString state;
        for (int round = 0; round < 100 && state != u"online"_s; ++round) {
            const base::Result<QHash<QString, Status>> said = waitedFor<base::Result<QHash<QString, Status>>>(
                [&wall](auto done) { wall.askStatus(std::move(done)); }, 3000, base::Error{"never", "Not answered"});
            if (said.ok()) {
                state = said.value().value(kvm.id).state;
            }
            QTest::qWait(100);
        }
        QCOMPARE(state, u"online"_s);
        // (Once on each line that got that far: a line may end by itself as the PC stands still.)
        QVERIFY(server.passwordTries >= 1 && server.passwordTries <= server.challenges);
        QCOMPARE(server.rejected, 0);
    }

    void aVncServerIsAtItsOwnAddressAndNoKvmIsWhereItIs()
    {
        // Outside review M1: a VNC server is one place with another only where it is the very same address (the web
        // refuses a VNC server only where the same url is on the wall), and never one with a KVM of its host, which
        // may be the same machine's web page beside its VNC server (a PiKVM's kvmd-vnc).
        const auto at = [](const QString& address, const QString& kind) {
            OwnKvm kvm;
            kvm.address = address;
            kvm.kind = kind;
            return kvm;
        };
        QVERIFY(!LocalWall::atOnePlace(at(u"vnc://box.lan"_s, u"vnc"_s), at(u"https://box.lan"_s, u"kvmd"_s)));
        QVERIFY(!LocalWall::atOnePlace(at(u"https://box.lan"_s, u"kvmd"_s), at(u"vnc://box.lan"_s, u"vnc"_s)));
        QVERIFY(!LocalWall::atOnePlace(at(u"vnc://box.lan:443"_s, u"vnc"_s), at(u"https://box.lan"_s, u"kvmd"_s)));
        QVERIFY(!LocalWall::atOnePlace(at(u"vnc://box.lan"_s, u"vnc"_s), at(u"http://box.lan:5900"_s, u"kvmd"_s)));
        QVERIFY(!LocalWall::atOnePlace(at(u"vnc://box.lan"_s, u"vnc"_s), at(u"vncs://box.lan"_s, u"vnc"_s)));
        QVERIFY(!LocalWall::atOnePlace(at(u"vnc://box.lan"_s, u"vnc"_s), at(u"vnc://box.lan:5901"_s, u"vnc"_s)));
        QVERIFY(LocalWall::atOnePlace(at(u"vnc://box.lan:5901"_s, u"vnc"_s), at(u"vnc://box.lan:5901"_s, u"vnc"_s)));
        // The places a file of two thousand is laid out against: the same.
        QVERIFY(!LocalWall::atOnePlace(LocalWall::placeOf(at(u"vnc://box.lan"_s, u"vnc"_s)),
                                       LocalWall::placeOf(at(u"https://box.lan"_s, u"kvmd"_s))));
        QVERIFY(LocalWall::atOnePlace(LocalWall::placeOf(at(u"vncs://box.lan"_s, u"vnc"_s)),
                                      LocalWall::placeOf(at(u"vncs://box.lan"_s, u"vnc"_s))));
        // A wall that holds a VNC server at a host takes a KVM at that host.
        const QTemporaryDir folder;
        OwnKvm vncServer = at(u"vnc://127.0.0.1"_s, u"vnc"_s);
        vncServer.id = u"5c0ffee1"_s;
        Remembered what;
        what.kvms = {vncServer};
        Settings settings(folder.filePath(u"settings.json"_s));
        QVERIFY(settings.remember(what).ok());
        testing::MemorySecrets secrets;
        KvmdDevice::Pace kvmd;
        kvmd.pacing = std::make_shared<SignInPacing>();
        LocalWall wall(settings, secrets, DriverPaces::alike(kvmd));
        OwnKvm page = at(u"https://127.0.0.1"_s, u"kvmd"_s);
        const base::Result<QString> added = wall.add(page, u"a password"_s);
        QVERIFY2(added.ok(), added.ok() ? "" : added.error().message.c_str());
        QCOMPARE(wall.kvms().size(), 2);
    }

    void aVncsServerOfTheWallHasItsCertificateKeptForTheWallsFile()
    {
        // Outside review M2: what its driver's line was let in by is kept beside its fingerprint, for the next file.
        VncByHand server(tlsOf(u"first"_s));
        const QTemporaryDir folder;
        OwnKvm kvm;
        kvm.id = u"5c0ffee1"_s;
        kvm.kind = u"vnc"_s;
        kvm.address = server.url();
        kvm.knownByCertificate = true;
        kvm.certificate = sha256Of(u"first"_s);
        kvm.askedWhatItIs = true;
        Remembered what;
        what.kvms = {kvm};
        what.kvmPasswordsKept = {kvm.id};
        Settings settings(folder.filePath(u"settings.json"_s));
        QVERIFY(settings.remember(what).ok());
        testing::MemorySecrets secrets;
        QVERIFY(secrets
                    .keep(u"kvm:5c0ffee1"_s, "QKVM-KVM-2\n" + server.url().toUtf8().toPercentEncoding(":/[]") +
                                                 "\nsha256:" + kvm.certificate.toHex() + "\nsecret")
                    .ok());
        KvmdDevice::Pace kvmd;
        kvmd.pacing = std::make_shared<SignInPacing>();
        DriverPaces paces = DriverPaces::alike(kvmd);
        LocalWall wall(settings, secrets, paces);
        for (int round = 0; round < 150 && settings.remembered().kvmCertificates.value(kvm.id).isEmpty(); ++round) {
            wall.askStatus([](const base::Result<QHash<QString, Status>>& /*all*/) {});
            QTest::qWait(100);
        }
        QVERIFY(settings.remembered().kvmCertificates.value(kvm.id).startsWith(u"-----BEGIN CERTIFICATE-----"_s));
    }

    void aServerThatDoesNotAnswerInTimeIsSaidAsTheWebSaysIt()
    {
        // Outside review L4: what takes a connection and never finishes TLS did not respond in time (the web's
        // _connect_error: "timeout"), where a port nobody listens at is unreachable.
        QTcpServer silent;
        QVERIFY(silent.listen(QHostAddress::LocalHost));
        QList<QTcpSocket*> held;
        QObject::connect(&silent, &QTcpServer::newConnection, &silent, [&silent, &held] {
            while (QTcpSocket* line = silent.nextPendingConnection()) {
                held.append(line); // (taken, and never answered)
            }
        });
        SignInPacing pacing;
        VncDevice::Pace pace = quick(pacing);
        pace.screen.openingMs = 800;
        VncDevice device(at(u"vncs://127.0.0.1:%1"_s.arg(silent.serverPort())), u"secret"_s, pace);
        const Status said = lookUntil(device, [](const Status& one) { return one.state == u"offline"_s; });
        QCOMPARE(said.errorCode, u"timeout"_s);
        QCOMPARE(said.errorMessage, u"Device did not respond in time"_s);
    }

    void aVncServerOnTheWallHasNoConsolePageToOpen()
    {
        // Outside review M4: its address is no web page, and nothing hands vnc:// to Windows to open (the web shows a
        // console link of a VNC server's only where one was typed). Its card is a machine with a picture of its own.
        const QTemporaryDir folder;
        // (At ports where nothing listens, which Windows gives nobody else meanwhile, and not at 5901 and 5902, where a
        // VNC server of this PC's own may be: outside review c9a-3, L3.)
        const testing::NobodyThere one;
        const testing::NobodyThere other;
        OwnKvm vncServer;
        vncServer.id = u"5c0ffee1"_s;
        vncServer.kind = u"vnc"_s;
        vncServer.address = u"vncs://127.0.0.1:%1"_s.arg(one.port());
        OwnKvm inTheClear = vncServer;
        inTheClear.id = u"5c0ffee2"_s;
        inTheClear.address = u"vnc://127.0.0.1:%1"_s.arg(other.port());
        Remembered what;
        what.kvms = {vncServer, inTheClear};
        Settings settings(folder.filePath(u"settings.json"_s));
        QVERIFY(settings.remember(what).ok());
        testing::MemorySecrets secrets;
        KvmdDevice::Pace kvmd;
        kvmd.pacing = std::make_shared<SignInPacing>();
        LocalWall wall(settings, secrets, DriverPaces::alike(kvmd));
        const base::Result<Wall> asked = waitedFor<base::Result<Wall>>(
            [&wall](auto done) { wall.askWall(std::move(done)); }, 5000, base::Error{"never", "Not answered"});
        QVERIFY(asked.ok());
        QCOMPARE(asked.value().machines.size(), 2);
        for (const Machine& machine : asked.value().machines) {
            QVERIFY2(machine.page.isEmpty(), qPrintable(machine.page.toString()));
            QVERIFY(machine.hasPicture);
            // (Spoken to in the clear, as its card says of a KVM over plain HTTP: the vnc:// one alone.)
            QCOMPARE(machine.plain, machine.id == inTheClear.id);
        }
    }

    void overTlsTheCertificateItIsKnownByIsHeldAndAnotherIsSentNothing()
    {
        SignInPacing pacing;
        auto first = std::make_unique<VncByHand>(tlsOf(u"first"_s));
        const quint16 port = first->port();
        const QString url = first->url();
        QVERIFY(url.startsWith(u"vncs://"_s));
        VncDevice device({url, true, sha256Of(u"first"_s)}, u"secret"_s, quick(pacing));
        const QSignalSpy showed(&device, &OwnDevice::showedItsCertificate);
        QCOMPARE(lookUntil(device, [](const Status& one) { return one.state == u"online"_s; }).state, u"online"_s);
        QCOMPARE(first->passwordTries, 1);
        // The certificate itself it is known by, told once, for the wall as a file (outside review M2).
        QCOMPARE(showed.size(), 1);
        QCOMPARE(QCryptographicHash::hash(showed.first().first().toByteArray(), QCryptographicHash::Sha256),
                 sha256Of(u"first"_s));
        first.reset();
        VncByHand other(tlsOf(u"second"_s), port);
        const Status refused = lookUntil(device, [](const Status& one) { return one.errorCode == u"cert_mismatch"_s; });
        QCOMPARE(refused.errorCode, u"cert_mismatch"_s);
        QCOMPARE(refused.state, u"error"_s);
        QTest::qWait(300);
        QCOMPARE(other.passwordTries, 0);
        QCOMPARE(other.bytesHeard, qint64{0}); // (it never got as far as the protocol)
        QVERIFY(other.versions.empty());
    }

    void overTlsOnWindowsTrustACertificateItDoesNotTrustIsSentNothing()
    {
        // Outside review L5: a vncs:// server known by Windows' trust for its name (no certificate of its own saved),
        // whose certificate Windows does not trust: "cert_invalid", and not a byte of RFB, the password with it, goes.
        SignInPacing pacing;
        VncByHand server(tlsOf(u"first"_s));
        VncDevice device(at(server.url()), u"secret"_s, quick(pacing));
        const Status refused = lookUntil(device, [](const Status& one) { return one.errorCode == u"cert_invalid"_s; });
        QCOMPARE(refused.errorCode, u"cert_invalid"_s);
        QCOMPARE(refused.errorMessage, u"The device's certificate is not trusted"_s);
        QCOMPARE(refused.state, u"error"_s);
        QTest::qWait(300);
        QCOMPARE(server.passwordTries, 0);
        QCOMPARE(server.bytesHeard, qint64{0});
        QVERIFY(server.versions.empty());
    }

    void aServerThatSendsWhatIsNotTakenIsLeftAloneLongerEachTime()
    {
        // One that lets this program in and then sends what it does not take: left alone a rung each time, the count
        // begun anew at every handshake (the web's REFUSALS_COUNT_TILL_SETTLED False). Its rung is a minute here, so
        // that what is said during it is there for the next look on any PC (it was 0.3 s, which a PC that held the
        // interface thread longer at every end had over before anybody looked).
        SignInPacing pacing;
        VncByHand garbling;
        garbling.garbles = true;
        VncDevice::Pace garbledPace = patient(pacing);
        garbledPace.badHoldMs = 60000;
        garbledPace.badHoldMostMs = 60000;
        VncDevice garbled(at(garbling.url()), u"secret"_s, garbledPace);
        const Status garbledSaid =
            lookUntil(garbled, [](const Status& one) { return one.errorCode == u"bad_response"_s; });
        QCOMPARE(garbledSaid.state, u"error"_s);
        QVERIFY2(garbledSaid.errorMessage.startsWith(u"The VNC server sent what qKVM does not take: "_s),
                 qPrintable(garbledSaid.errorMessage));
        // One that refuses before it lets this program in: twice as long each time, to its ceiling (the web's
        // _left_alone, 15 s to four minutes; here 0.2 s to 0.4, so that the ceiling shows, outside review L5: without
        // it, 0.2, 0.4, 0.8, 1.6, 3.2 and 6.4 s). Measured as waits, and no longer counted as connections in ten
        // seconds, which a slow PC made fewer or, its ten seconds longer, more:
        // - from each refusal to the next connection, at least its rung, so never one a look: by the stand-in's clock,
        //   from when it offered what is refused, which is before this program can have read it (and so before the
        //   screen's wait begins), to the next connection (a slow PC only widens it; until 2026-11-28 the refusal was
        //   stamped as the screen told it, after its wait had begun, and a PC that held the thread between the two
        //   for more than 50 ms narrowed it);
        // - from the third refusal on, its wait over once more than the ceiling has passed: the interface thread held
        //   still for 0.6 s from the moment the screen tells it (only the time changes; a slow PC only holds it
        //   longer), then nothing stands;
        // - and the next connection is asked for at once then: the first keep() (what every look does) that the last
        //   connection's line no longer holds back (closed from here, it is "Giving the server's console back" until
        //   it has gone, which a slow PC may lengthen) says "Connecting to the VNC server", and the server is connected
        //   to. Nothing else connects to it meanwhile.
        // Each refusal is said in the screen's words as it tells it (its status, "error" as the server's above, is not
        // looked for here: it stands no longer than these short rungs).
        VncByHand server;
        server.offers = std::vector<std::uint8_t>{19, 16};
        VncDevice::Pace capped = patient(pacing);
        capped.badHoldMs = 200;
        capped.badHoldMostMs = 400;
        VncDevice device(at(server.url()), u"secret"_s, capped);
        std::size_t refusals = 0;
        QStringList refusedSo;
        std::vector<bool> stoodPastTheCeiling;
        bool ceilingOver = false; // (the last refusal's wait is over, and its next connection asked for at once)
        const QMetaObject::Connection told =
            connect(&device.screen(), &ServerConsole::ended, this, [&](const QString& code, const QString& message) {
                refusedSo.append(code + u": "_s + message);
                if (++refusals >= 3) {
                    QElapsedTimer held;
                    held.start();
                    while (held.elapsed() < 600) {
                        QThread::msleep(20);
                    }
                    stoodPastTheCeiling.push_back(device.screen().standing().has_value());
                    ceilingOver = true;
                }
            });
        QStringList askedAfterTheCeiling;
        QString hung;
        for (int round = 0; round < hangLooks && refusals < 5 && hung.isEmpty(); ++round) {
            if (!ceilingOver) {
                device.look();
                QTest::qWait(100);
                continue;
            }
            const int connections = server.connections;
            const base::Result<void> kept = device.screen().keep();
            const QString keptSaid = kept ? u"(kept)"_s : QString::fromStdString(kept.error().message);
            if (keptSaid == u"Giving the server's console back"_s) {
                QTest::qWait(100);
                continue;
            }
            ceilingOver = false;
            askedAfterTheCeiling.append(keptSaid);
            if (keptSaid == u"Connecting to the VNC server"_s &&
                !QTest::qWaitFor([&server, connections] { return server.connections > connections; }, 30000)) {
                hung = u"It hung: no connection came after %1"_s.arg(keptSaid);
            }
        }
        disconnect(told);
        QVERIFY2(hung.isEmpty(), qPrintable(hung));
        QVERIFY2(refusals >= 5, qPrintable(u"It hung: %1 refusals in %2 looks"_s.arg(refusals).arg(hangLooks)));
        for (const QString& one : std::as_const(refusedSo)) {
            QVERIFY2(one.startsWith(u"bad_response: The VNC server does not let qKVM in: "_s), qPrintable(one));
        }
        // 0.2 s, then 0.4 each time (its ceiling here), less a little for the clocks: each refusal is its connection's,
        // one at a time.
        QCOMPARE(server.connections, static_cast<int>(refusals));
        QString waits;
        for (std::size_t one = 0; one + 1 < refusals; ++one) {
            waits += QString::number(server.connectedAtMs.at(one + 1) - server.offeredAtMs.at(one)) + u" "_s;
        }
        for (std::size_t one = 0; one + 1 < refusals; ++one) {
            QVERIFY2(server.offeredAtMs.at(one) >= 0, qPrintable(u"The waits: "_s + waits));
            QVERIFY2(server.connectedAtMs.at(one + 1) - server.offeredAtMs.at(one) >= (one == 0 ? 200 : 400) - 50,
                     qPrintable(u"The waits: "_s + waits));
        }
        QCOMPARE(stoodPastTheCeiling.size(), std::size_t{3});
        for (const bool stood : stoodPastTheCeiling) {
            QVERIFY2(!stood, "A wait stood longer than its ceiling");
        }
        QCOMPARE(askedAfterTheCeiling, QStringList(2, u"Connecting to the VNC server"_s));
    }

    void aServerThatEndsEveryConnectionIsSaidToDoSoAndAViewerHasItAtOnce_data()
    {
        QTest::addColumn<int>("stallMs");
        QTest::newRow("as it comes") << 0;
        // The PC stops for longer than a connection lasted where the stand-in ended it by its own clock (1.5 s after
        // its ServerInit), just after the second was let in.
        QTest::newRow("the PC stopped after a handshake") << 1600;
    }

    void aServerThatEndsEveryConnectionIsSaidToDoSoAndAViewerHasItAtOnce()
    {
        // Outside review M3, the web's _cut_said and in_a_run: from its second end in a row on, a wait says "error"
        // with its sentence, and from its third on, so does the connection between two waits; never "offline", which
        // an alert would report as gone and back at every end. And whoever has it live during a wait has it at once.
        // Each connection serves: it ends as its 13th request for an update comes, which this program asks once it has
        // the 12th's answer and its looking pace (50 ms here) is over, so after more than half a second of its own
        // time, answered, past settledMs (0.3 s), whatever the PC's speed. A slow PC only makes the case slower: what
        // is said is read as each end and each handshake is told, and the case looks until the fourth end, however
        // long that takes. (The stand-in ended each 1.5 s after its ServerInit by its own clock until 2026-11-28, when
        // the ARM PC's first run at 89c73bed, four programs at a time, let a connection in too late for it to have
        // served by then: its end was a failure, said "offline" as the web says it of one. The second row plants that:
        // the old case went red so.)
        // Each wait is a minute, so that it stands for as long as anything looks at it, from the moment the screen
        // tells its end: the case looks at it twice and then lets it go, as a live lets it go (retryNow), for the next
        // connection; the fourth it leaves to the live. (They were 0.3 s until 2026-11-28, and a PC that held the
        // interface thread longer than that between the end and its telling had the wait over, and "connecting" said,
        // before the case could read either.) Waits that run out by themselves are the next two cases'.
        QFETCH(int, stallMs);
        SignInPacing pacing;
        VncByHand server;
        server.endsAtRequest = 13;
        server.stallsForMs = stallMs;
        server.stallsAt = {2};
        VncDevice::Pace pace = patient(pacing);
        pace.cutLadderMs = {60000, 60000, 60000};
        VncDevice device(at(server.url()), u"secret"_s, pace);
        // At each end, as the screen tells it, before anything else runs: whether a wait stands, what is said, and how
        // long the connection was let in at the most (from its ServerInit until now, by the stand-in's clock). At each
        // handshake: what is said.
        struct Ended {
            bool waits = false;
            Status said;
            qint64 letInAtMostMs = -1;
        };
        std::vector<Ended> ends;
        std::vector<Status> letIn;
        const QMetaObject::Connection endsTold = connect(
            &device.screen(), &ServerConsole::ended, this, [&](const QString& /*code*/, const QString& /*message*/) {
                ends.push_back({device.screen().standing().has_value(), device.status(),
                                server.letInAtMs.empty() ? -1 : server.sinceMs() - server.letInAtMs.back()});
            });
        const QMetaObject::Connection letInTold =
            connect(&device.screen(), &RfbScreen::handshakeOver, this, [&] { letIn.push_back(device.status()); });
        // Looked at as the wall looks, its pictures asked for, until its fourth end: never "offline" meanwhile, and
        // what it says when it says "error" is the run's sentence.
        QStringList offline;
        QStringList otherwise;
        std::size_t lookedAtAfter = 0; // (the end whose wait the case has looked at, and how often)
        int looksInTheWait = 0;
        for (int round = 0; round < hangLooks && ends.size() < 4; ++round) {
            device.look();
            device.askSnapshot(320, [](const base::Result<Snapshot>& /*made*/) {});
            QTest::qWait(100);
            const Status now = device.status();
            if (now.state == u"offline"_s) {
                offline.append(now.errorMessage);
            } else if (now.state == u"error"_s && servedSecondsSaid(now.errorMessage) < 0) {
                otherwise.append(now.errorMessage);
            }
            if (ends.size() < 4 && device.screen().standing()) {
                if (lookedAtAfter != ends.size()) {
                    lookedAtAfter = ends.size();
                    looksInTheWait = 0;
                }
                if (++looksInTheWait >= 2) {
                    device.screen().retryNow();
                }
            }
        }
        disconnect(endsTold);
        disconnect(letInTold);
        QVERIFY2(ends.size() >= 4, qPrintable(u"It hung: %1 ends in %2 looks"_s.arg(ends.size()).arg(hangLooks)));
        QVERIFY2(offline.isEmpty(), qPrintable(offline.join(u" | "_s)));
        QVERIFY2(otherwise.isEmpty(), qPrintable(otherwise.join(u" | "_s)));
        // The first end is connected to again at once: nothing stands, and nothing is said of it.
        QVERIFY(!ends.at(0).waits);
        QCOMPARE(ends.at(0).said.state, u"connecting"_s);
        // From the second on, a wait stands and says so, with about how long the connection served: at least the half
        // second its pace held it to, which rounds to 1, and no more than it was let in by the stand-in's clock
        // (rounded as it is said, the two clocks a millisecond apart at either end).
        for (std::size_t one = 1; one < 4; ++one) {
            const Ended& end = ends.at(one);
            QVERIFY(end.waits);
            QCOMPARE(end.said.state, u"error"_s);
            QCOMPARE(end.said.errorCode, u"bad_response"_s);
            const int seconds = servedSecondsSaid(end.said.errorMessage);
            QVERIFY2(seconds >= 1 && seconds <= (end.letInAtMostMs + 2 + 500) / 1000,
                     qPrintable(end.said.errorMessage + u" (let in "_s + QString::number(end.letInAtMostMs) +
                                u" ms at the most)"_s));
        }
        // Each connection as it is let in: "online" until the third end, and from then on the run's sentence, the
        // last end's.
        QVERIFY(letIn.size() >= 4);
        for (std::size_t one = 0; one < 3; ++one) {
            QCOMPARE(letIn.at(one).state, u"online"_s);
        }
        QCOMPARE(letIn.at(3).state, u"error"_s);
        QCOMPARE(letIn.at(3).errorMessage, ends.at(2).said.errorMessage);
        // During a wait (the fourth end's, a minute here), a live has it at once: nothing stands from the moment it is
        // opened, and the next connection is made.
        QVERIFY(device.screen().standing().has_value());
        const int connections = server.connections;
        const std::unique_ptr<OwnLive> own = device.makeLive();
        const std::unique_ptr<Live> live = own->open(Live::Need{});
        QVERIFY(!device.screen().standing().has_value());
        QTRY_VERIFY_WITH_TIMEOUT(server.connections > connections, 30000);
    }

    void aWaitBetweenEndsInARowIsSaidSoUntilItsVeryEnd()
    {
        // A wait between ends in a row is its screen's own: said "error" with the run's sentence for as long as the
        // screen holds it (standing()), then "connecting", and never "offline" between, which an alert would report as
        // gone. Until 2026-11-28 the driver kept a deadline of its own beside the screen's, on a clock of its own
        // started some microseconds before the screen's: it ran out first, and 39 of 40 such waits said "offline" for
        // about 30 microseconds at their end, looked at without a pause. So here: from the moment the screen tells each
        // end until a little after its wait is over, the status is looked at without a pause, with nothing else running
        // meanwhile (only the time changes), each look followed by whether the wait still stands. The time says only
        // when to stop looking. Each connection serves: ended at its ninth request, past settledMs (0.3 s) by this
        // program's own pace. And after five such waits, an end that did not serve (at the connection's first
        // request, unanswered) is no wait of the run, whatever came before it: "offline" for its hold, as the web's
        // _failed says it.
        SignInPacing pacing;
        VncByHand server;
        server.endsAtRequest = 9;
        VncDevice::Pace pace = patient(pacing);
        pace.cutLadderMs = {150, 150, 150};
        VncDevice device(at(server.url()), u"secret"_s, pace);
        int waits = 0;
        QStringList amiss;
        std::optional<Status> failed;
        const QMetaObject::Connection told = connect(
            &device.screen(), &ServerConsole::ended, this, [&](const QString& /*code*/, const QString& /*message*/) {
                if (waits >= 5) {
                    if (!failed) {
                        failed = device.status();
                    }
                    return;
                }
                if (!device.screen().standing()) {
                    return; // (the first end, connected to again at once)
                }
                if (++waits == 5) {
                    server.endsAtRequest = 1; // (the next connection, which this wait holds back)
                }
                QElapsedTimer looking;
                looking.start();
                qint64 overAt = -1;
                const qsizetype amissBefore = amiss.size();
                while ((overAt < 0 || looking.elapsed() < overAt + 3) && looking.elapsed() < 30000) {
                    const Status now = device.status();
                    // (Standing after the look: it stood as the look was made.)
                    const bool stands = device.screen().standing().has_value();
                    const bool saysTheRun = now.state == u"error"_s && servedSecondsSaid(now.errorMessage) >= 0;
                    if (stands ? !saysTheRun : !saysTheRun && now.state != u"connecting"_s) {
                        amiss.append(u"%1: %2 (%3) at %4 us, %5"_s.arg(waits)
                                         .arg(now.state, now.errorMessage)
                                         .arg(looking.nsecsElapsed() / 1000)
                                         .arg(stands ? u"as the wait stood"_s : u"after the wait"_s));
                        break;
                    }
                    if (!stands && overAt < 0) {
                        overAt = looking.elapsed();
                    }
                }
                if (overAt < 0 && amiss.size() == amissBefore) {
                    amiss.append(u"%1: it hung: the wait never ended in 30 s"_s.arg(waits));
                }
            });
        for (int round = 0; round < hangLooks && !failed && amiss.isEmpty(); ++round) {
            device.look();
            device.askSnapshot(320, [](const base::Result<Snapshot>& /*made*/) {});
            QTest::qWait(100);
        }
        disconnect(told);
        QVERIFY2(amiss.isEmpty(), qPrintable(amiss.join(u" | "_s)));
        QVERIFY2(failed.has_value(), qPrintable(u"It hung: %1 waits in %2 looks"_s.arg(waits).arg(hangLooks)));
        const Status said = failed.value_or(Status{});
        QCOMPARE(said.state, u"offline"_s);
        QCOMPARE(said.errorCode, u"dropped"_s);
        QCOMPARE(said.errorMessage, u"The VNC server: the connection to the server ended"_s);
    }

    void aServerThatEndsEveryConnectionIsConnectedToLessAndLessOften()
    {
        // Watched (its pictures asked for), each connection answers and serves: it ends as its eighth request for an
        // update comes, after seven of this program's looking paces (50 ms), past `settledMs` (300 ms) on any PC
        // (outside review 2.10: a time of the stand-in's own clock, 400 ms against 300, left a loaded runner a tenth of
        // a second, which turned sessions that served into early failures; a second leaves less on a PC that hears the
        // handshake late enough, as 1.5 s did on the ARM PC in the case before). The first end is connected to again
        // at once: no wait stands as it is told, and the next look, with nothing else asked of it, connects to it (and
        // nothing connects to it before a look). Then after 0.5, 1 and 2 s, each wait the ladder's and no shorter one
        // of a session that failed: measured from each end to the next connection by the stand-in's clock, from its
        // end of the connection, which is before this program can hear it (and so before the screen's wait begins: a
        // slow PC only widens them), and waited for, never counted in a window of time. (Until 2026-11-28 whether a
        // wait stood was also read as the screen told each later end: a PC that held the interface thread longer than
        // the rung between the end and its telling had it over by then. What stands as the first end is told is
        // nothing on any PC, as its wait is none.)
        SignInPacing pacing;
        VncByHand server;
        server.endsAtRequest = 8;
        VncDevice device(at(server.url()), u"secret"_s, patient(pacing));
        std::vector<bool> waited; // at each end, as the screen tells it: whether a wait stands
        int connectionsAtTheFirstEnd = -1;
        const QMetaObject::Connection told = connect(&device.screen(), &ServerConsole::ended, this,
                                                     [&](const QString& /*code*/, const QString& /*message*/) {
                                                         waited.push_back(device.screen().standing().has_value());
                                                         if (waited.size() == 1) {
                                                             connectionsAtTheFirstEnd = server.connections;
                                                         }
                                                     });
        // Looked at as the wall looks, its pictures asked for, until the fifth connection; once the first end is told,
        // one look and nothing else, until the next connection.
        int connectionsAtTheLook = -1;
        bool connectedByTheLook = false;
        for (int round = 0; round < hangLooks && server.connections < 5; ++round) {
            if (connectionsAtTheLook < 0 && !waited.empty()) {
                connectionsAtTheLook = server.connections;
                device.look();
                connectedByTheLook = QTest::qWaitFor(
                    [&server, connectionsAtTheLook] { return server.connections > connectionsAtTheLook; }, 30000);
            }
            device.look();
            device.askSnapshot(320, [](const base::Result<Snapshot>& /*made*/) {});
            QTest::qWait(100);
        }
        disconnect(told);
        QVERIFY2(connectionsAtTheLook >= 0, "It hung: the first end was never told");
        QCOMPARE(connectionsAtTheLook, connectionsAtTheFirstEnd);
        QVERIFY2(connectedByTheLook, "It hung: the one look after the first end made no connection in 30 s");
        QVERIFY2(server.connections >= 5,
                 qPrintable(u"It hung: %1 connections in %2 looks"_s.arg(server.connections).arg(hangLooks)));
        QTRY_VERIFY_WITH_TIMEOUT(server.endedAtMs.size() >= 4, 30000);
        QVERIFY(waited.size() >= 4);
        QVERIFY2(!waited.at(0), "A wait stood after the first end");
        // From each end to the next connection: at once, then the ladder's rungs (less a little for the clocks).
        const std::vector<qint64> rungs{0, 500, 1000, 2000};
        QString waits;
        for (std::size_t one = 0; one < rungs.size(); ++one) {
            waits += QString::number(server.connectedAtMs.at(one + 1) - server.endedAtMs.at(one)) + u" "_s;
        }
        for (std::size_t one = 0; one < rungs.size(); ++one) {
            const qint64 between = server.connectedAtMs.at(one + 1) - server.endedAtMs.at(one);
            QVERIFY2(between >= rungs.at(one) - 50, qPrintable(u"The waits: "_s + waits));
        }
        // Each with its password: the fifth a moment after it was counted as a connection, as its line's socket's
        // thread speaks RFB to it a few turns of the two threads' loops later (outside review 2.2), which nothing above
        // waits for.
        QTRY_VERIFY_WITH_TIMEOUT(server.passwordTries >= 5, 30000);
    }
};

QTEST_GUILESS_MAIN(TestVncDevice)
#include "test_vnc_device.moc"
