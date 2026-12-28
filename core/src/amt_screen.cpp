#include <qkvm/core/amt_screen.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <utility>

#include <QCryptographicHash>
#include <QHostInfo>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTimer>
#include <QUuid>

#include <qkvm/amt/redirection.h>
#include <qkvm/core/amt_answers.h>
#include <qkvm/core/amt_device.h>
#include <qkvm/core/kept_with.h>
#include <qkvm/core/server_live.h>
#include <qkvm/core/server_types.h>
#include <qkvm/rfb/rfb.h>

#include "amt_inside.h"

// The screen of a PC with Intel AMT on this PC's own wall, its views and its KVM switch (docs/amt-design.md section 5,
// step 5), and step 9's refusal: AmtDevice's parts of it, kept here, beside the handshake its sessions begin with.
using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

using Fields = amt::Fields;

constexpr qint64 never = std::numeric_limits<qint64>::min() / 2;
// Questions a command, or a read it is decided by, asks which PC answers before it goes (the web's MOST_ASKED).
constexpr int mostAsked = 3;
// What CIM_KVMRedirectionSAP.EnabledState says: a session open, switched off, enabled and idle (the web's KVM_ON).
constexpr qint64 kvmSessionOpen = 2;
constexpr qint64 kvmSwitchedOff = 3;
constexpr qint64 kvmIdle = 6;
// IPS_OptInService.OptInRequired at the most ("All"; 1 is "KVM", 0 "None").
constexpr qint64 consentAll = 4294967295;
// A method that answered this has started what it was asked (as 0 says it did it).
constexpr qint64 startedIt = 4096;
// How long a card without a password leaves its screen alone (the web's: a sign-in that cannot be).
constexpr qint64 noPasswordHoldMs = 300'000;
// The rungs of a doubling wait (as the web's: 2 to the 5th at the most).
constexpr int mostRungs = 5;
// A wait that has to be one, however short a test makes it.
constexpr qint64 leastHoldMs = 1000;

QByteArray ofSchema(const char* schema, const char* name)
{
    return QByteArray(schema) + name;
}

// The classes a look reads of the KVM, and the KVM switch writes (the web's SETUP, KVM_SAP, KVM_SETTINGS, OPT_IN,
// REDIRECTION).
QByteArray setupService()
{
    return ofSchema(amt::ipsSchema, "IPS_HostBasedSetupService");
}
QByteArray kvmSap()
{
    return ofSchema(amt::cimSchema, "CIM_KVMRedirectionSAP");
}
QByteArray kvmSettings()
{
    return ofSchema(amt::ipsSchema, "IPS_KVMRedirectionSettingData");
}
QByteArray optInService()
{
    return ofSchema(amt::ipsSchema, "IPS_OptInService");
}
QByteArray redirectionService()
{
    return ofSchema(amt::amtSchema, "AMT_RedirectionService");
}

// The properties of AMT_RedirectionService a Put gives back, in the order of the class reference (the web's
// REDIRECTION_PROPERTIES).
const QStringList& redirectionProperties()
{
    static const QStringList names{u"CreationClassName"_s, u"ElementName"_s, u"EnabledState"_s,
                                   u"ListenerEnabled"_s,   u"Name"_s,        u"SystemCreationClassName"_s,
                                   u"SystemName"_s};
    return names;
}

// An instance, and the PC's number, read as AmtDevice reads them (amt_inside.h): the first few hundred properties, and
// of each what stands in it as text (a property that is a record says none); a number that cannot be read is none of
// the PC's (T6).
using amt_inside::fieldsOf;
using amt_inside::numberIn;

// A property that is one text; none where it is not said, said more than once, or as a record.
std::optional<QString> textOf(const Fields& fields, const QString& name)
{
    const QStringList said = fields.texts.value(name);
    if (said.size() != 1 || fields.records.contains(name)) {
        return std::nullopt;
    }
    return said.first().trimmed();
}

// A property that is one text, read as it was written: none, as well, where its text is not
// as written (cut short, or cleaned of signs that cannot be shown), or its instance too long to be read whole, where it
// may be said again among what was not read (3-F6 of the outside security review of 0.3.0).
std::optional<QString> exactTextOf(const Fields& fields, const QString& name)
{
    if (fields.altered.contains(name) || !fields.whole) {
        return std::nullopt;
    }
    return textOf(fields, name);
}

// Whether a property is said at all: as a text, once or more, or as a record.
bool saidIn(const Fields& fields, const QString& name)
{
    return fields.texts.contains(name) || fields.records.contains(name);
}

// A property that is one whole number within `low` and `high`; none for anything else.
std::optional<qint64> wholeOf(const Fields& fields, const QString& name, qint64 low, qint64 high)
{
    static const QRegularExpression whole(u"\\A-?[0-9]{1,18}\\z"_s);
    const std::optional<QString> text = exactTextOf(fields, name);
    if (!text || !whole.match(*text).hasMatch()) {
        return std::nullopt;
    }
    const qint64 value = text->toLongLong();
    return value >= low && value <= high ? std::optional<qint64>(value) : std::nullopt;
}

// A property that is "true" or "false"; none for anything else.
std::optional<bool> truthOf(const Fields& fields, const QString& name)
{
    const std::optional<QString> text = exactTextOf(fields, name);
    if (text == u"true"_s) {
        return true;
    }
    if (text == u"false"_s) {
        return false;
    }
    return std::nullopt;
}

// A question of WS-Management's, as amt_answers.h writes them (the web's _envelope): for the two this file sends.
QByteArray envelopeOf(QByteArrayView action, QByteArrayView resource, QByteArrayView body)
{
    const QByteArray id = QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
    return "<?xml version=\"1.0\" encoding=\"utf-8\"?><s:Envelope xmlns:s=\"" + QByteArray(amt::soapNamespace) +
           "\" xmlns:a=\"" + amt::addressing + "\" xmlns:w=\"" + amt::wsmanNamespace +
           "\"><s:Header><a:Action s:mustUnderstand=\"true\">" + action.toByteArray() + "</a:Action><a:To>" +
           amt::wsman + "</a:To><w:ResourceURI>" + resource.toByteArray() + "</w:ResourceURI><a:MessageID>uuid:" + id +
           "</a:MessageID><a:ReplyTo><a:Address>" + amt::anonymous +
           "</a:Address></a:ReplyTo><w:OperationTimeout>PT30S</w:OperationTimeout></s:Header><s:Body>" +
           body.toByteArray() + "</s:Body></s:Envelope>";
}

// The one instance of a class asked to be in a state (the KVM's access point: 2 on, 3 off; the web's state_change).
QByteArray stateChangeOf(const QByteArray& resource, int state)
{
    return envelopeOf(resource + "/RequestStateChange", resource,
                      "<r:RequestStateChange_INPUT xmlns:r=\"" + resource + "\"><r:RequestedState>" +
                          QByteArray::number(state) + "</r:RequestedState></r:RequestStateChange_INPUT>");
}

// The one instance of a class asked to hold these properties (a Put; the web's put_of).
QByteArray putOf(const QByteArray& resource, const QList<std::pair<QString, QString>>& properties)
{
    const QByteArray name = resource.mid(resource.lastIndexOf('/') + 1);
    QByteArray held;
    for (const auto& [key, value] : properties) {
        const QByteArray tag = key.toLatin1();
        held += "<r:" + tag + ">" + value.toHtmlEscaped().toUtf8() + "</r:" + tag + ">";
    }
    return envelopeOf(QByteArray(amt::transfer) + "/Put", resource,
                      "<r:" + name + " xmlns:r=\"" + resource + "\">" + held + "</r:" + name + ">");
}

// --- its words (the web's, with "tile" said as this program's "card")
// -------------------------------------------------

const QString& codeNow()
{
    static const QString said = u"to see it now, use a tool that asks for the code while somebody at the PC reads it "
                                u"out. Power and status work as they are."_s;
    return said;
}

QString consentClient()
{
    // (What to set up again, and where, first, as consentOn: a card's three lines say it whole, W2.)
    return u"Client control mode: set the PC up again in admin control mode with user consent off (in its MEBx, or "
           u"with Intel's or MeshCentral's tools) to see its screen here. Intel AMT shows a six-digit code on the PC's "
           u"own screen for every remote screen session, which qKVM cannot type, so it opens none; "_s +
           codeNow();
}

QString consentOn()
{
    // (Where to change it first, so that a card's three lines say it whole: C5. The web says it last.)
    return u"User consent is on: set User Consent to None in the PC's MEBx to see its screen here. Intel AMT shows "
           u"a six-digit code on the PC's own screen for every remote screen session, which qKVM cannot type, so it "
           u"opens none; "_s +
           codeNow();
}

QString healthOnly()
{
    return u"This PC is set to health only: qKVM opens no KVM session to it. Its view can be changed in its menu, "
           u"under "
           u"View."_s;
}

QString startingWords()
{
    return u"The PC is starting, and its engine is too busy for a KVM session meanwhile"_s;
}

QString controlWords(const QString& control)
{
    return control == u"none"_s     ? u"not provisioned"_s
           : control == u"client"_s ? u"client control mode"_s
           : control == u"admin"_s  ? u"admin control mode"_s
                                    : QString();
}

QString kvmWords(const AmtKvm& kvm)
{
    switch (kvm.state) {
    case AmtKvm::State::Absent:
        return u"KVM: not on this machine (Essentials)"_s;
    case AmtKvm::State::Mebx:
        return u"KVM: disabled in the MEBx"_s;
    case AmtKvm::State::Disabled:
        return u"KVM: disabled"_s;
    case AmtKvm::State::Enabled:
        return u"KVM: enabled, "_s + (kvm.consent == std::optional<bool>(true)    ? u"consent required"_s
                                      : kvm.consent == std::optional<bool>(false) ? u"no consent needed"_s
                                                                                  : u"consent not known"_s);
    case AmtKvm::State::Unknown:
        break;
    }
    return u"KVM: not known"_s;
}

// Why no session to the PC's screen is opened, as the card says it; empty where one may be (the web's why_no_screen).
// Only where everything is known to allow it: the KVM switched on, its listener too, the control mode known and not
// client control, and no consent asked for (M3: what is not known is no yes). A session that would show a consent code
// on the PC's own screen is not opened: this program cannot type it, and the person at the PC would see a code appear
// for nothing (step 9).
QString whyNoScreen(const AmtKvm& kvm)
{
    if (!kvm.read) {
        return u"Looking at how its KVM is set up."_s;
    }
    switch (kvm.state) {
    case AmtKvm::State::Absent:
        return u"No remote screen on this PC: its Intel AMT has no KVM (vPro Essentials). Power and status work as "
               u"they are."_s;
    case AmtKvm::State::Mebx:
        return u"Its KVM is switched off in the PC's MEBx, which only somebody at the PC can change (Ctrl+P as it "
               u"starts)."_s;
    case AmtKvm::State::Disabled:
        return u"Its KVM is switched off on its management engine. It can be switched on from this card's menu."_s;
    case AmtKvm::State::Unknown:
        return u"Whether its KVM can be used is not known."_s;
    case AmtKvm::State::Enabled:
        break;
    }
    if (kvm.listener == std::optional<bool>(false)) {
        return u"Its KVM is switched off on its management engine. It can be switched on from this card's menu."_s;
    }
    if (!kvm.listener) {
        return u"Whether its KVM can be used is not known."_s; // (whether its redirection port listens)
    }
    if (kvm.control.isEmpty()) {
        return u"Which control mode the PC was set up in is not known, so no session is opened."_s;
    }
    if (kvm.control == u"client"_s) {
        return consentClient();
    }
    if (kvm.consent != std::optional<bool>(false)) {
        return kvm.consent ? consentOn()
                           : u"Whether a session needs the code shown on the PC is not known, so none is opened."_s;
    }
    return {};
}

// A failure's words without the screen's own lead ("The PC's screen: "), as a sentence goes on after a colon.
QString reasonOf(const QString& message)
{
    static const QString lead = u"The PC's screen: "_s;
    QString reason = message.startsWith(lead) ? message.mid(lead.size()) : message;
    if (!reason.isEmpty() && reason.at(0).isUpper() && (reason.size() < 2 || !reason.at(1).isUpper())) {
        reason[0] = reason.at(0).toLower();
    }
    return reason;
}

base::Error errorOf(const char* code, const QString& message)
{
    return {code, message.toStdString()};
}

// A live that is refused at once, as every driver has one.
class RefusedLive final : public Live {
public:
    explicit RefusedLive(base::Error why) : m_why(std::move(why))
    {
        QTimer::singleShot(0, this, [this] {
            if (!m_closed) {
                emit closed(QString::fromStdString(m_why.code), QString::fromStdString(m_why.message));
            }
        });
    }
    bool isOpen() const override { return false; }
    void setNeed(Need /*need*/) override {}
    void askForAKeyFrame() override {}
    void askControl(bool /*on*/) override {}
    bool hasControl() const override { return false; }
    void key(int /*usage*/, bool /*down*/) override {}
    void pointerAt(int /*x*/, int /*y*/) override {}
    void pointerBy(int /*dx*/, int /*dy*/) override {}
    void button(int /*number*/, bool /*down*/) override {}
    void wheel(int /*dx*/, int /*dy*/) override {}
    void releaseAll() override {}
    void close() override { m_closed = true; }

private:
    base::Error m_why;
    bool m_closed = false;
};

} // namespace

// --- the times ------------------------------------------------------------------------------------------------------

RfbScreen::Limits AmtScreenTimes::limitsOfItsOwn()
{
    // The web's AmtScreen over its VncDevice: a session held only while somebody looks, keys or a still go through it.
    RfbScreen::Limits limits;
    limits.thing = u"the PC's screen"_s;
    limits.idleMs = 60'000;      // LET_GO_AFTER
    limits.openingMs = 5000;     // CONNECT_WAIT, TLS included
    limits.handshakeMs = 20'000; // HANDSHAKE_WAIT, RFB's own after Intel's
    limits.lookPaceMs = 1000;    // LOOK_PACE
    limits.livePaceMs = 100;     // LIVE_PACE
    limits.liveForMs = 2000;     // (a live line's look)
    limits.heartbeatMs = 60'000;
    limits.settledMs = 30'000;
    limits.inputAfterMs = 500;      // INPUT_AFTER
    limits.inputWaitMs = 10'000;    // LIVE_WAIT
    limits.usShift = false;         // (a VNC server's way: the engine's keysyms are the PC's own layout's)
    limits.beforeStepMs = 8000;     // REDIRECTION_STEP
    limits.beforeWithinMs = 30'000; // REDIRECTION_WITHIN
    return limits;
}

// --- the handshake --------------------------------------------------------------------------------------------------

void AmtHandshake::Marks::settle()
{
    if (std::exchange(settled, true)) {
        return;
    }
    if (sent && !verdict) {
        // The password went, and was answered neither yes nor no: held back, as every sign-in that came to nothing.
        SignInPacing& pacing = pace.pacing ? *pace.pacing : SignInPacing::program();
        const SignInPacing::Steps steps{
            pace.refusedHoldMs, pace.signInRetryMs,
            SignInPacing::outFor(pace.connectWithinMs, pace.signInQuietMs, pace.transferMs)};
        static_cast<void>(pacing.unanswered(AmtAsker::markOf(where, password.view()), steps, *sent));
    }
}

AmtHandshake::Marks::~Marks()
{
    settle();
}

AmtHandshake::AmtHandshake(std::shared_ptr<Marks> marks, const QByteArray& realm)
    : m_marks(std::move(marks)),
      m_redirection(std::make_unique<qkvm::amt::Redirection>(m_marks->where.user.toStdString(), realm.toStdString()))
{}

AmtHandshake::~AmtHandshake() = default;

QString AmtHandshake::inUseWords()
{
    return u"In use by another viewer: Intel AMT gives its KVM to one viewer at a time, and another has it open "
           u"(another qKVM, or Intel's or MeshCentral's tools). qKVM asks again now and then, not so often as to "
           u"disturb that viewer."_s;
}

QString AmtHandshake::otherEngineWords()
{
    return u"Another engine answers on this PC's redirection port: it signs in in another realm than the engine that "
           u"said it is this card's PC. Nothing was sent to it: no password, no key, and its screen is not shown."_s;
}

QByteArray AmtHandshake::takeOutgoing()
{
    const qkvm::amt::Bytes out = m_redirection->takeOutgoing();
    return {reinterpret_cast<const char*>(out.data()), static_cast<qsizetype>(out.size())};
}

void AmtHandshake::feed(const QByteArray& bytes)
{
    if (m_failed) {
        return;
    }
    const bool before = m_redirection->taken();
    m_redirection->feed(
        std::span(reinterpret_cast<const std::uint8_t*>(bytes.constData()), static_cast<std::size_t>(bytes.size())));
    Marks& marks = *m_marks;
    if (m_redirection->taken() && !before) {
        // Yes: that is the sign-in, whatever RFB says after it.
        marks.verdict = true;
        marks.taken = true;
        SignInPacing& pacing = marks.pace.pacing ? *marks.pace.pacing : SignInPacing::program();
        AmtSignIns& signIns = marks.pace.signIns ? *marks.pace.signIns : AmtSignIns::program();
        const SignInPacing::Mark mark = AmtAsker::markOf(marks.where, marks.password.view());
        pacing.accepted(mark);
        signIns.taken(mark);
    }
    if (const std::optional<base::Error>& failed = m_redirection->failed()) {
        const std::string& code = failed->code;
        const QString said = QString::fromStdString(failed->message);
        if (code == qkvm::amt::code::auth && marks.sent) {
            // No: judged as a no on WS-Management's port, which it is to the engine (AmtAsker::refusedOnTheOtherPort).
            marks.verdict = true;
            marks.refusing =
                AmtAsker::refusedOnTheOtherPort(marks.where, marks.password.view(), marks.pace, marks.sent);
            const AmtSignIns& signIns = marks.pace.signIns ? *marks.pace.signIns : AmtSignIns::program();
            failWith(marks.refusing
                         ? AmtAsker::engineRefusing(
                               signIns.lastTry(AmtAsker::markOf(marks.where, marks.password.view())), marks.pace)
                         : AmtAsker::passwordRefused());
        } else if (code == qkvm::amt::code::inUse) {
            failWith(errorOf("in_use", inUseWords()));
        } else if (code == qkvm::amt::code::otherEngine) {
            failWith(errorOf("another_machine", otherEngineWords()));
        } else if (code == qkvm::amt::code::refused || code == qkvm::amt::code::unsupported) {
            failWith(errorOf("bad_response", u"The PC's screen is not shown: "_s + said));
        } else {
            failWith(errorOf("bad_response", u"The PC's screen: "_s + said));
        }
        return;
    }
    if (m_redirection->challenge() != nullptr && !m_answered) {
        answerTheChallenge();
    }
}

void AmtHandshake::answerTheChallenge()
{
    m_answered = true;
    Marks& marks = *m_marks;
    // Asked again the moment before the answer goes: a no heard on WS-Management's port meanwhile, or a sign-in of its
    // under way, stands for this password here too (the web's `sending`).
    if (const std::optional<base::Error> held = AmtAsker::heldNow(marks.where, marks.password.view(), marks.pace)) {
        failWith(*held);
        return;
    }
    const qkvm::amt::Challenge& asked = *m_redirection->challenge();
    const QByteArray cnonce = QByteArray::number(QRandomGenerator::system()->generate64(), 16).rightJustified(16, '0');
    const qkvm::core::amt::Challenge challenge{QByteArray::fromStdString(asked.realm),
                                               QByteArray::fromStdString(asked.nonce), std::nullopt, "MD5"};
    QByteArray header = qkvm::core::amt::answerTo(
        challenge, 2, marks.where.user, marks.password.view(),
        QByteArrayView(qkvm::amt::method.data(), static_cast<qsizetype>(qkvm::amt::method.size())),
        QByteArrayView(qkvm::amt::uri.data(), static_cast<qsizetype>(qkvm::amt::uri.size())), cnonce);
    // (The response, as the header has it: response="..." of hexadecimal.)
    static const QRegularExpression response(u"response=\"([0-9a-f]{32})\""_s);
    const QRegularExpressionMatch found = response.match(QString::fromLatin1(header));
    wipeInPlace(header);
    if (!found.hasMatch()) {
        failWith(errorOf("no_password", u"The saved password cannot be said to the engine"_s));
        return;
    }
    QString sum = found.captured(1);
    SignInPacing& pacing = marks.pace.pacing ? *marks.pace.pacing : SignInPacing::program();
    const SignInPacing::Steps steps{
        marks.pace.refusedHoldMs, marks.pace.signInRetryMs,
        SignInPacing::outFor(marks.pace.connectWithinMs, marks.pace.signInQuietMs, marks.pace.transferMs)};
    marks.sent = pacing.sent(AmtAsker::markOf(marks.where, marks.password.view()), steps);
    const std::string said = sum.toStdString();
    m_redirection->answer(cnonce.toStdString(), said);
    wipeInPlace(sum);
}

void AmtHandshake::failWith(base::Error why)
{
    if (!m_failed) {
        m_failed = why;
        m_marks->said = std::move(why);
    }
}

bool AmtHandshake::over() const
{
    return !m_failed && m_redirection->over();
}

QByteArray AmtHandshake::takeLeftover()
{
    const qkvm::amt::Bytes left = m_redirection->takeLeftover();
    return {reinterpret_cast<const char*>(left.data()), static_cast<qsizetype>(left.size())};
}

std::optional<base::Error> AmtHandshake::failed() const
{
    return m_failed;
}

int AmtHandshake::answersRead() const
{
    return m_redirection->answersRead();
}

bool AmtHandshake::awaitsServer() const
{
    return !m_failed && m_redirection->awaitsEngine();
}

base::Error AmtHandshake::tooLate() const
{
    return errorOf("timeout", u"The PC's screen: the engine did not finish its handshake in time"_s);
}

std::optional<base::Error> AmtHandshake::cut(DeviceLine::End /*why*/)
{
    // (Its line's own words. One cut before anything of the password went may be another viewer's session: whoever
    // ends the session asks the engine.)
    if (!m_redirection->passwordWent()) {
        m_marks->cutEarly = true;
    }
    return std::nullopt;
}

// --- the driver's parts ---------------------------------------------------------------------------------------------

// What a driver keeps of its PC's screen: the one session (RfbScreen), the lives over it, how its KVM is set up as the
// last look read it, its still between sessions, and what its last sessions came to.
struct AmtDevice::Screen {
    std::unique_ptr<RfbScreen> rfb;
    QList<QPointer<ServerLive>> lives;
    QString view;
    AmtKvm kvm;
    qint64 kvmAt = never;
    // The asker of a session's question which PC answers, held to the address its answer comes from (H1), and that
    // address: the session goes there.
    AmtAsker* asker = nullptr;
    QHostAddress askerAt;
    std::shared_ptr<AmtHandshake::Marks> marks; // of the session under way
    // Another viewer has the engine's KVM (until a session of this program's is let in, or a look finds it idle).
    bool inUse = false;
    qint64 inUseAt = never;
    int inUseRun = 0;
    int downs = 0; // its redirection port failing, in a row
    bool downByItsCertificate = false;
    qint64 cameToAt = never;        // a session last came to nothing (RfbScreen::refusedLast)
    qint64 cameOnAt = never;        // the PC was last seen starting
    qint64 ranOutAt = never;        // a session last ended at the engine's own time for it
    std::optional<bool> wasRunning; // as the last look found it; none before the first
    // The still handed out between stills (a card that is only shown), and its pace.
    std::optional<QByteArray> still;
    qint64 stillAt = never;
    bool refreshStill = false;
    bool taking = false;
    bool making = false;
    int stillWidth = 0;
    int stillFails = 0;
    qint64 triedAt = never;
    QTimer stillWait;
    // No session while its power is being switched (a power cut or cycle the engine does not do while one is open), and
    // when one of this program's last ended.
    int heldOff = 0;
    qint64 endedAt = never;
};

namespace {

// What has the PC's screen live for all who show it: its driver's one session, and a live of its own for each who asks
// (ServerLive over it), as a VNC server's. Refused where the driver says the screen may not be had now. Taken away
// (end): every live of it ends in those words, and none is opened after.
class AmtOwnLive final : public OwnLive {
public:
    using Allowed = std::function<std::optional<base::Error>()>;
    // `held`: why its lives' keys and mouse go nowhere now (another PC answers), asked as each would go.
    AmtOwnLive(QObject* driver, RfbScreen* screen, QList<QPointer<ServerLive>>* lives, Allowed allowed, Allowed held)
        : m_driver(driver), m_screen(screen), m_lives(lives), m_allowed(std::move(allowed)), m_held(std::move(held))
    {}

    std::unique_ptr<Live> open(Live::Need need) override
    {
        if (m_ended || m_driver == nullptr) {
            return std::make_unique<RefusedLive>(m_ended ? m_why
                                                         : base::Error{"no_picture", "The PC is not on the wall"});
        }
        if (const std::optional<base::Error> why = m_allowed(); why && why->code == "no_picture") {
            return std::make_unique<RefusedLive>(*why);
        }
        auto live = std::make_unique<ServerLive>(m_screen, ServerLive::Limits{});
        live->setNeed(need);
        live->holdInputWhile(m_held);
        m_lives->append(live.get());
        return live;
    }

    void end(const base::Error& why) override
    {
        m_ended = true;
        m_why = why;
        if (m_driver == nullptr) {
            return;
        }
        for (const QPointer<ServerLive>& live : std::as_const(*m_lives)) {
            if (live == nullptr) {
                continue;
            }
            live->close(); // (what is down is let go of first)
            // NOLINTNEXTLINE(bugprone-exception-escape)
            QTimer::singleShot(0, live.data(), [live, why] {
                if (live != nullptr) {
                    emit live->closed(QString::fromStdString(why.code), QString::fromStdString(why.message));
                }
            });
        }
        m_lives->clear();
    }

private:
    QPointer<QObject> m_driver;
    RfbScreen* m_screen;
    QList<QPointer<ServerLive>>* m_lives;
    Allowed m_allowed;
    Allowed m_held;
    bool m_ended = false;
    base::Error m_why;
};

} // namespace

void AmtDevice::ScreenGone::operator()(Screen* screen) const
{
    delete screen; // NOLINT(cppcoreguidelines-owning-memory): its unique_ptr's
}

void AmtDevice::makeItsScreen()
{
    m_screen.reset(new Screen()); // NOLINT(cppcoreguidelines-owning-memory): held by its unique_ptr at once
    Screen& screen = *m_screen;
    screen.view = isAmtView(m_where.view) ? m_where.view : u"stills"_s;
    screen.rfb = std::make_unique<RfbScreen>(
        [self = QPointer<AmtDevice>(this)](const RfbScreen::Answer& answer, const RfbScreen::Wanted& wanted) {
            if (self == nullptr || !wanted()) {
                answer(base::Error{"stopped", "Nobody waits for the PC's screen any more"});
                return;
            }
            self->sessionWay(answer, wanted);
        },
        [this](const bmc::aspeed::Picture& picture, std::span<const bmc::aspeed::Rect> changed) {
            shownOnTheScreen(picture, changed);
        },
        m_times.screen.limits);
    screen.rfb->setHold(
        [this](const QString& code, bool served, qint64 lastedMs) { return sessionHold(code, served, lastedMs); });
    connect(screen.rfb.get(), &RfbScreen::handshakeOver, this, [this] {
        // Let in: no other viewer has its KVM, and its port is well.
        m_screen->inUse = false;
        m_screen->inUseRun = 0;
        m_screen->downs = 0;
        m_screen->downByItsCertificate = false;
    });
    connect(screen.rfb.get(), &RfbScreen::ended, this,
            [this](const QString& code, const QString& message) { sessionEnded(code, message); });
    connect(screen.rfb.get(), &RfbScreen::certificateShown, this, [this](const QByteArray& der) {
        // (As its asker tells it: the certificate it is known by, the first time.)
        if (m_where.knownByCertificate &&
            QCryptographicHash::hash(der, QCryptographicHash::Sha256) == m_where.certificate) {
            emit showedItsCertificate(der);
        }
    });
    screen.stillWait.setSingleShot(true);
    connect(&screen.stillWait, &QTimer::timeout, this, [this] { stillOver(false); });
}

void AmtDevice::keepWith(std::shared_ptr<LeftDown> left)
{
    m_screen->rfb->shareLeftDown(std::move(left), m_where.knownByCertificate ? m_where.certificate : QByteArray());
}

AmtDevice::~AmtDevice()
{
    // Nothing is waited for: its starts into BIOS setup are let go of (amt_setup.cpp), and its screen goes with it,
    // letting go of what is down, and the lives over it are told.
    letGoOfTheSetups();
    if (m_screen != nullptr) {
        m_screen->stillWait.stop();
        disconnect(m_screen->rfb.get(), nullptr, this, nullptr);
        m_screen->rfb->close();
    }
}

void AmtDevice::setView(const QString& view)
{
    if (!isAmtView(view)) {
        return;
    }
    Screen& screen = *m_screen;
    const QString was = std::exchange(screen.view, view);
    m_where.view = view;
    if (view == was || view == u"live"_s) {
        return;
    }
    // A view that holds no session for a card that is only shown: the one held for it is let go of now, not a minute
    // later; set to health only, every session goes, a live's too (the web's let_go_now), and none comes after it that
    // could let go of what one before it left down: this one does (the engine drops what it is told so soon).
    const bool everybody = view == u"health"_s;
    if (screen.taking) {
        stillOver(false);
    }
    static_cast<void>(everybody ? screen.rfb->letGoTheLast() : screen.rfb->letGo());
    if (everybody) {
        const base::Error why = errorOf("no_picture", healthOnly());
        for (const QPointer<ServerLive>& live : std::as_const(screen.lives)) {
            if (live != nullptr) {
                live->close();
                // NOLINTNEXTLINE(bugprone-exception-escape)
                QTimer::singleShot(0, live.data(), [live, why] {
                    if (live != nullptr) {
                        emit live->closed(QString::fromStdString(why.code), QString::fromStdString(why.message));
                    }
                });
            }
        }
        screen.lives.clear();
    }
}

// --- how its KVM is set up -------------------------------------------------------------------------------------------

void AmtDevice::readAboutAndKvm(std::function<void(std::optional<base::Error>)> then)
{
    readAboutAndTheBoot([this, then = std::move(then)](std::optional<base::Error> why) mutable {
        if (why) {
            then(std::move(why));
            return;
        }
        if (now() - m_screen->kvmAt >= m_times.screen.kvmEveryMs || !m_screen->kvm.read) {
            readKvm(std::move(then));
            return;
        }
        if (!m_screen->inUse) {
            then(std::nullopt);
            return;
        }
        // Another viewer is said to have its KVM: whether the engine says a session is open, at each look (one small
        // question, not to the port that serves that viewer's screen).
        takeTurn(false, [this, then = std::move(then)]() mutable {
            getOne(kvmSap(), m_asker, [this, then = std::move(then)](const base::Result<std::optional<Fields>>& sap) {
                giveTurn();
                if (sap && sap.value()) {
                    sawItsKvmSession(wholeOf(*sap.value(), u"EnabledState"_s, 0, 65535));
                }
                then(std::nullopt);
            });
        });
    });
}

void AmtDevice::readKvm(std::function<void(std::optional<base::Error>)> then)
{
    // Each class in a turn of its own (a look gives way between its reads); one that may not be read, or says nothing
    // that can be, leaves its part not known (and no session is opened on what is not known).
    auto found = std::make_shared<AmtKvm>();
    found->read = true;
    auto steps = std::make_shared<QList<QByteArray>>(
        QList<QByteArray>{setupService(), kvmSap(), kvmSettings(), optInService(), redirectionService()});
    // (The next step is held by whoever waits to take it, a turn or an answer, and by nobody once the reads are over:
    // it knows itself only weakly.)
    auto first = std::make_shared<std::function<void()>>();
    *first = [this, found, steps, again = std::weak_ptr<std::function<void()>>(first), then = std::move(then)] {
        if (steps->isEmpty()) {
            if (answersUnderAnotherEra()) {
                // (Signed in anew while it read: none of it is the card's, and it is read again once which PC answers
                // was asked again: X6, N1.)
                then(std::nullopt);
                return;
            }
            if (found->control == u"client"_s) {
                found->consent = true; // (mandatory there, whatever the setting says: Intel's rule, not a choice)
            }
            m_screen->kvm = *found;
            m_screen->kvmAt = now();
            then(std::nullopt);
            return;
        }
        const std::shared_ptr<std::function<void()>> next = again.lock(); // (held by its caller)
        const QByteArray resource = steps->takeFirst();
        if (found->state == AmtKvm::State::Absent && (resource == optInService() || resource == redirectionService())) {
            (*next)();
            return;
        }
        takeTurn(false, [this, found, next, resource, then] {
            getOne(resource, m_asker,
                   [this, found, next, resource, then](const base::Result<std::optional<Fields>>& got) {
                       giveTurn();
                       if (!got && got.error().code != "bad_response") {
                           then(got.error());
                           return;
                       }
                       const std::optional<Fields> fields = got ? got.value() : std::nullopt;
                       if (resource == setupService() && fields) {
                           const std::optional<qint64> mode = wholeOf(*fields, u"CurrentControlMode"_s, 0, 255);
                           found->control = mode == std::optional<qint64>(0)   ? u"none"_s
                                            : mode == std::optional<qint64>(1) ? u"client"_s
                                            : mode == std::optional<qint64>(2) ? u"admin"_s
                                                                               : QString();
                       } else if (resource == kvmSap()) {
                           if (got && !fields) {
                               found->state = AmtKvm::State::Absent; // (vPro Essentials: the engine has no KVM)
                           } else if (fields) {
                               const std::optional<qint64> state = wholeOf(*fields, u"EnabledState"_s, 0, 65535);
                               found->state = state == std::optional<qint64>(kvmSessionOpen) ||
                                                      state == std::optional<qint64>(kvmIdle)
                                                  ? AmtKvm::State::Enabled
                                              : state == std::optional<qint64>(kvmSwitchedOff) ? AmtKvm::State::Disabled
                                                                                               : AmtKvm::State::Unknown;
                               sawItsKvmSession(state);
                           }
                       } else if (resource == kvmSettings() && fields) {
                           if (truthOf(*fields, u"EnabledByMEBx"_s) == std::optional<bool>(false) &&
                               found->state != AmtKvm::State::Absent) {
                               found->state = AmtKvm::State::Mebx; // (switched off in the BIOS menu)
                           }
                           found->consent = truthOf(*fields, u"OptInPolicy"_s);
                           const std::optional<qint64> minutes = wholeOf(*fields, u"SessionTimeout"_s, 0, 255);
                           found->sessionTimeoutMinutes =
                               minutes ? std::optional<int>(static_cast<int>(*minutes)) : std::nullopt;
                       } else if (resource == optInService() && fields) {
                           if (const std::optional<qint64> required =
                                   wholeOf(*fields, u"OptInRequired"_s, 0, consentAll)) {
                               found->consent = *required != 0;
                           }
                       } else if (resource == redirectionService() && fields) {
                           // (Its redirection ports are open only while this is on.)
                           found->listener = truthOf(*fields, u"ListenerEnabled"_s);
                       }
                       (*next)();
                   });
        });
    };
    (*first)();
}

void AmtDevice::getOne(const QByteArray& resource, AmtAsker* on,
                       std::function<void(base::Result<std::optional<Fields>>)> then)
{
    on->ask(amt::getOf(resource), [then = std::move(then)](const base::Result<amt::Soap>& came) {
        if (!came) {
            then(came.error());
            return;
        }
        const amt::Soap& said = came.value();
        if (said.noSuchThing()) {
            then(std::optional<Fields>());
            return;
        }
        if (said.isFault) {
            then(amt::faultSaid(said));
            return;
        }
        if (said.body.children.isEmpty()) {
            then(base::Error{"bad_response", "The machine answered the question with nothing"});
            return;
        }
        then(std::optional<Fields>(fieldsOf(said.body.children.first())));
    });
}

void AmtDevice::sawItsKvmSession(std::optional<qint64> state)
{
    if (answersUnderAnotherEra()) {
        return; // (read after a sign-in anew: no word on this card's PC until which PC answers is asked again: X6, N1)
    }
    Screen& screen = *m_screen;
    if (screen.inUse && state == std::optional<qint64>(kvmIdle)) {
        // Another viewer's session is over, as the engine says: the next is tried a while after the refusal (sooner
        // than the doubled wait; not at once, the web's free_again).
        screen.inUse = false;
        screen.inUseRun = 0;
        screen.stillFails = 0;
        if (now() - screen.inUseAt >= m_times.screen.badHoldMs) {
            screen.rfb->retryNow();
        }
    }
}

// --- what the card says of its screen --------------------------------------------------------------------------------

QString AmtDevice::redirectionUnknown() const
{
    const QUrl& address = m_where.address;
    const int at = address.port(address.scheme() == u"https"_s ? 443 : 80);
    if (m_times.screen.redirectionPorts.contains(at)) {
        return {};
    }
    return u"Its screen comes through the engine's redirection port, which qKVM knows only beside the engine's own "
           u"ports (16995 beside 16993, 16994 beside 16992), and this card reaches the engine at port %1. Forward the "
           u"engine's ports as they are to see its screen here."_s.arg(at);
}

QString AmtDevice::refusedNow() const
{
    const Screen& screen = *m_screen;
    if (screen.inUse) {
        return AmtHandshake::inUseWords(); // (said until a session is let in, or a look finds it idle)
    }
    const std::optional<base::Error> standing = screen.rfb->standing();
    return standing ? refusalSaid(*standing, now() - screen.cameOnAt < m_times.screen.startingMs) : QString();
}

QString AmtDevice::cameToLast(bool running) const
{
    // Said only within the pause after a refusal, the reason went from the card for the look at which its screen may be
    // asked for again, and for as long as it was not. An engine whose PC is off or starting may refuse a session or not
    // answer in time, which says nothing of the next; its certificate does. (The web's came_to.)
    const Screen& screen = *m_screen;
    const std::optional<base::Error> last = screen.rfb->refusedLast();
    if (!last || last->code == "in_use") {
        return {}; // (another viewer's: said for as long as one is there, refusedNow)
    }
    if (!last->code.starts_with("cert_") &&
        (!running || screen.cameToAt < screen.cameOnAt + m_times.screen.startingMs)) {
        return {};
    }
    return refusalSaid(*last, false);
}

QString AmtDevice::refusalSaid(const base::Error& why, bool starting) const
{
    const Screen& screen = *m_screen;
    const std::string& code = why.code;
    QString said = QString::fromStdString(why.message);
    if (code == "auth_failed") {
        return u"Its redirection port does not take the saved password: "_s + said;
    }
    if (code == "no_sign_in" || code == "in_use" || code == "another_machine" || code == "bad_response" ||
        code == "no_password") {
        return said;
    }
    if (code == "no_stream" || code == "no_picture" || code == "stopped" || code == "invalid") {
        return {}; // (of the moment, or said by the card otherwise)
    }
    // Its redirection port alone failing while the engine answers on its own: said where it is no moment of its
    // (another certificate there, or no answer time after time), until it is asked again.
    if (screen.downByItsCertificate || screen.downs >= 3) {
        if (!screen.downByItsCertificate && starting) {
            return startingWords();
        }
        return u"Its redirection port: "_s + reasonOf(said);
    }
    return {};
}

void AmtDevice::screenSaid(Status& status) const
{
    if (!status.server || (status.state != u"online"_s && status.state != u"no_signal"_s)) {
        return; // (a look that failed: as it is)
    }
    const Screen& screen = *m_screen;
    ServerReadings& readings = *status.server;
    readings.amtView = screen.view;
    QString why = whyNoScreen(screen.kvm);
    if (why.isEmpty()) {
        why = redirectionUnknown();
    }
    QString noScreen;
    // (Asked for again once nothing stands against it, or it would never be found well; what the last try came to is
    // said until one is let in all the same, as the web's no_screen beside its screen.)
    bool mayBeAsked = false;
    if (!why.isEmpty()) {
        QStringList how{kvmWords(screen.kvm)};
        if (const QString control = controlWords(screen.kvm.control); !control.isEmpty()) {
            how.append(control);
        }
        if (m_where.address.scheme() == u"http"_s) {
            how.append(u"over plain HTTP"_s);
        }
        noScreen = u"%1 (%2)"_s.arg(why, how.join(u", "_s));
    } else {
        noScreen = refusedNow();
        mayBeAsked = noScreen.isEmpty();
        if (mayBeAsked) {
            noScreen = cameToLast(status.power != std::optional<bool>(false));
        }
    }
    if (screen.view == u"health"_s) {
        noScreen = healthOnly();
        mayBeAsked = false;
    }
    readings.noScreen = noScreen;
    status.hasScreen = status.power != std::optional<bool>(false) && mayBeAsked;
    // Added to what its look said it can do (power, reset, power_state, and whatever else a look says), on a copy of
    // the look's status each time (status()): its screen's, and its KVM switch.
    QStringList can = status.capabilities.value_or(QStringList{});
    if (status.hasScreen) {
        can.append({u"screen"_s, u"keys"_s, u"text"_s, u"live"_s, u"control"_s});
    }
    // Its KVM switch, where the engine can be asked: on where it is switched off there (or its listener is), off where
    // it is on. Not where only the PC's MEBx switches it, nor where it has none, nor where how it is is not known.
    const AmtKvm& kvm = screen.kvm;
    if (kvm.read && (kvm.state == AmtKvm::State::Disabled ||
                     (kvm.state == AmtKvm::State::Enabled && kvm.listener == std::optional<bool>(false)))) {
        can.append(u"kvm_on"_s);
    } else if (kvm.read && kvm.state == AmtKvm::State::Enabled && kvm.listener == std::optional<bool>(true)) {
        can.append(u"kvm_off"_s);
    }
    status.capabilities = can;
}

std::optional<base::Error> AmtDevice::screenAllowed() const
{
    const Screen& screen = *m_screen;
    if (screen.view == u"health"_s) {
        return errorOf("no_picture", healthOnly()); // (its card's view: no session for anybody, whatever the PC is)
    }
    if (m_other) {
        return m_other; // (another PC answers at the address)
    }
    if (m_where.machine.isEmpty() &&
        !heldToItsOwnCertificate(m_where.address, m_where.knownByCertificate, m_where.certificate)) {
        // (Nothing tells its PC from another: no session, nor its question which PC answers, also before its first
        // look. T24, R1.)
        return base::Error{"another_machine", notHeldToAPc().toStdString()};
    }
    if (!m_status || !screen.kvm.read) {
        return errorOf("no_stream", u"Looking at how its KVM is set up"_s);
    }
    if (m_status->state != u"online"_s && m_status->state != u"no_signal"_s) {
        // Its engine is not there, or not itself, or does not let this program in: nor is its KVM asked.
        return base::Error{m_status->errorCode.isEmpty() ? std::string("unreachable")
                                                         : m_status->errorCode.toStdString(),
                           m_status->errorMessage.isEmpty() ? std::string("Device is unreachable")
                                                            : m_status->errorMessage.toStdString()};
    }
    if (m_status->power == std::optional<bool>(false)) {
        return errorOf("no_picture", u"The PC is off"_s);
    }
    QString why = whyNoScreen(screen.kvm);
    if (why.isEmpty()) {
        why = redirectionUnknown();
    }
    if (!why.isEmpty()) {
        return errorOf("no_picture", why);
    }
    return std::nullopt;
}

// --- a session ---------------------------------------------------------------------------------------------------

void AmtDevice::sessionWay(const RfbScreen::Answer& answer, const RfbScreen::Wanted& wanted)
{
    // The one place every session passes (a still, the live, keys): nothing opens where the card says it may not.
    if (const std::optional<base::Error> why = screenAllowed()) {
        answer(*why);
        return;
    }
    if (m_screen->heldOff > 0) {
        answer(errorOf("no_stream", u"Its power is being switched"_s));
        return;
    }
    if (m_password.isEmpty()) {
        answer(AmtAsker::noPasswordSaved());
        return;
    }
    // Where its name is: each of its addresses in turn (the one at which its PC last said it is this card's first),
    // each asked which PC it is, the session going there and nowhere else. One where nothing answers is passed over;
    // the first that answers is the one, whatever it says. All within the whole handshake's bound, a try under way
    // too (N2): answered once, at the bound, and its way no longer wanted, so what comes of the try is let go of.
    addressesOf([this, answer, wanted](const QList<QHostAddress>& found) {
        if (!wanted()) {
            answer(base::Error{"stopped", "Nobody waits for the PC's screen any more"});
            return;
        }
        if (found.isEmpty()) {
            answer(errorOf("offline", u"The PC's screen: its address could not be found"_s));
            return;
        }
        auto over = std::make_shared<bool>(false);
        const RfbScreen::Answer once = [answer, over](base::Result<RfbScreen::WayIn> way) {
            if (std::exchange(*over, true)) {
                if (way && way.value().done) {
                    way.value().done();
                }
                return;
            }
            answer(std::move(way));
        };
        const int withinMs = m_times.screen.limits.beforeWithinMs;
        QTimer::singleShot(withinMs, this, [once] {
            once(errorOf("timeout", u"The PC's screen: none of its addresses answered in time"_s));
        });
        auto tryAt = std::make_shared<std::function<void(qsizetype)>>();
        *tryAt = [this, found, once, wanted, until = now() + withinMs,
                  again = std::weak_ptr<std::function<void(qsizetype)>>(tryAt)](qsizetype index) {
            const std::shared_ptr<std::function<void(qsizetype)>> next = again.lock();
            sessionAt(
                found.at(index),
                [this, found, once, wanted, until, next, index](base::Result<RfbScreen::WayIn> way) {
                    const bool nobody = !way && (way.error().code == "unreachable" || way.error().code == "offline" ||
                                                 way.error().code == "timeout");
                    if (nobody && index + 1 < found.size() && now() < until && wanted()) {
                        (*next)(index + 1);
                        return;
                    }
                    once(std::move(way));
                },
                wanted);
        };
        (*tryAt)(0);
    });
}

void AmtDevice::addressesOf(std::function<void(QList<QHostAddress>)> then)
{
    auto first = [this, then = std::move(then)](QList<QHostAddress> found) {
        if (const qsizetype last = found.indexOf(m_answeredAt); last > 0) {
            found.move(last, 0);
        }
        then(std::move(found));
    };
    const QString name = m_where.address.host();
    if (const QHostAddress literal(name); !literal.isNull()) {
        later([first, literal] { first({literal}); });
        return;
    }
    // (Heard on a keeper of this driver's: the lookup's functor holds only its pointer, kept_with.h.)
    auto& waiting = keeperOf(*this, std::function<void(QList<QHostAddress>)>(std::move(first)));
    const auto heard = [waiting = &waiting](const QList<QHostAddress>& at) {
        const std::function<void(QList<QHostAddress>)> next = std::exchange(waiting->value, nullptr);
        waiting->deleteLater();
        if (next) {
            next(at);
        }
    };
    if (m_times.screen.lookUp) {
        m_times.screen.lookUp(name, &waiting, heard);
        return;
    }
    QHostInfo::lookupHost(name, &waiting, [heard](const QHostInfo& info) { heard(info.addresses()); });
}

void AmtDevice::sessionAt(const QHostAddress& at, const RfbScreen::Answer& answer, const RfbScreen::Wanted& wanted)
{
    // Which PC answers there, asked afresh before anything goes to its redirection port: another PC that took the
    // address, or that answers under the name beside it, is shown nothing, and sent no password and no key. In its
    // turn, as every question: a way let go of meanwhile asks nothing, and the asker is made or dropped only here,
    // where no question of another way is queued for it or out on it.
    takeTurn(false, [this, at, answer, wanted] {
        if (!wanted()) {
            giveTurn();
            answer(base::Error{"stopped", "Nobody waits for the PC's screen any more"});
            return;
        }
        Screen& screen = *m_screen;
        if (screen.asker == nullptr || screen.askerAt != at) {
            // An asker of its own for each address an identity answer may come from (H1): held to it before its first
            // question.
            if (screen.asker != nullptr) {
                screen.asker->deleteLater();
            }
            QString password(m_password.view().data(), m_password.view().size());
            // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): this driver's
            screen.asker = new AmtAsker(
                AmtAsker::Where{m_where.address, m_where.user, m_where.knownByCertificate, m_where.certificate, at},
                std::move(password), m_pace, this);
            screen.askerAt = at;
            connect(screen.asker, &AmtAsker::showedItsCertificate, this, &OwnDevice::showedItsCertificate);
        }
        AmtAsker* const asker = screen.asker;
        listOf(
            ofSchema(amt::cimSchema, "CIM_ComputerSystemPackage"),
            [this, asker, at, answer, wanted](const Listed& listed) {
                // (Its realm read while the turn is still its own: the asker stands until the next way's turn.)
                const QByteArray realm = asker->signedInRealm();
                giveTurn();
                if (!wanted()) {
                    answer(base::Error{"stopped", "Nobody waits for the PC's screen any more"});
                    return;
                }
                std::optional<QString> seen = QString();
                if (listed) {
                    seen = numberIn(listed.value());
                } else if (listed.error().code != "amt_restricted") {
                    const base::Error& why = listed.error();
                    const bool down = why.code == "unreachable" || why.code == "offline" || why.code == "timeout" ||
                                      why.code.starts_with("cert_") || why.code == "auth_failed" ||
                                      why.code == "no_sign_in" || why.code == "no_password";
                    answer(down ? why
                                : errorOf("bad_response", u"Which PC answers at this address could not be read: "_s +
                                                              QString::fromStdString(why.message)));
                    return;
                }
                if (std::optional<base::Error> refused = judge(seen, true)) {
                    answer(*refused);
                    return;
                }
                m_answeredAt = at; // (tried first the next time, N3)
                // Its realm, as the password was taken in there: the engine on the session's line must sign in in
                // it, or nothing made of the password goes.
                if (realm.isEmpty()) {
                    answer(errorOf("bad_response",
                                   u"Which PC answers at this address could not be read: it did not sign in"_s));
                    return;
                }
                answer(wayTo(at, realm));
            },
            asker);
    });
}

RfbScreen::WayIn AmtDevice::wayTo(const QHostAddress& at, const QByteArray& realm)
{
    const QUrl& card = m_where.address;
    RfbScreen::WayIn way;
    way.raw = true;
    QUrl address;
    address.setScheme(card.scheme());
    address.setHost(card.host());
    address.setPort(m_times.screen.redirectionPorts.value(card.port(card.scheme() == u"https"_s ? 443 : 80)));
    way.address = address;
    way.at = at;
    way.knownByCertificate = m_where.knownByCertificate;
    way.certificate = m_where.certificate;
    way.vncAuthentication = false; // (Intel's sign-in only: RFB's None after it)
    way.encodings = {rfb::raw, rfb::desktopSize};
    way.rgb565 = true; // (the engine resets the line at any format of 32 bits)
    way.greetedAs38 = {"RFB 004.000\n"};
    auto marks = std::make_shared<AmtHandshake::Marks>();
    marks->where = AmtAsker::Where{card, m_where.user, m_where.knownByCertificate, m_where.certificate, at};
    QString password(m_password.view().data(), m_password.view().size());
    marks->password = SecretText::takenFrom(password);
    marks->pace = m_pace;
    m_screen->marks = marks;
    way.before = std::make_shared<AmtHandshake>(marks, realm);
    return way;
}

qint64 AmtDevice::sessionHold(const QString& code, bool /*served*/, qint64 lastedMs)
{
    Screen& screen = *m_screen;
    const std::shared_ptr<AmtHandshake::Marks> marks = std::exchange(screen.marks, nullptr);
    if (marks) {
        marks->settle(); // (a password that went and was answered neither yes nor no: held back)
    }
    const AmtScreenTimes& times = m_times.screen;
    const auto doubling = [](qint64 first, qint64 most, int run) {
        return std::min(most, first << std::clamp(run - 1, 0, mostRungs));
    };
    if (code == u"in_use"_s) {
        screen.inUse = true;
        screen.inUseAt = now();
        return doubling(times.badHoldMs, times.inUseMostMs, ++screen.inUseRun);
    }
    if (code == u"auth_failed"_s || code == u"no_sign_in"_s) {
        const SignInPacing& pacing = m_pace.pacing ? *m_pace.pacing : SignInPacing::program();
        const AmtAsker::Where where{m_where.address, m_where.user, m_where.knownByCertificate, m_where.certificate,
                                    QHostAddress()};
        return std::max(leastHoldMs, pacing.waitLeftMs(AmtAsker::markOf(where, m_password.view())));
    }
    if (code == u"no_password"_s) {
        return noPasswordHoldMs;
    }
    if (code == u"another_machine"_s || code == u"bad_response"_s || code == u"no_picture"_s || code == u"invalid"_s) {
        // (Refused by the engine, its start perhaps for a consent switched on meanwhile: how its KVM is set up is read
        // again at the next look, so the card says why in its words.)
        screen.kvmAt = never;
        return times.badHoldMs;
    }
    if (code == u"no_stream"_s || code == u"stopped"_s) {
        return std::min<qint64>(leastHoldMs, times.badHoldMs);
    }
    // The engine's own time for a session (SessionTimeout), to the second: nothing went wrong, and the next look opens
    // another at once.
    const std::optional<int> minutes = screen.kvm.sessionTimeoutMinutes;
    if (marks && marks->taken && minutes && *minutes > 0 &&
        lastedMs >= qint64{*minutes} * 60'000 - times.timeoutSlackMs) {
        screen.ranOutAt = now();
        screen.downs = 0;
        return 0;
    }
    const bool byItsCertificate = code.startsWith(u"cert_"_s);
    if (marks && marks->cutEarly && !marks->sent && !byItsCertificate) {
        // Reset before anything of the password went: where the engine says a KVM session is open and this program
        // has none, another viewer's (a real engine resets a second viewer so, and says nothing). Not a line ended at
        // the certificate it showed, which no engine's reset is: that is said as its own, below (L2 of the outside
        // review of step 5).
        askWhetherInUse();
        return times.badHoldMs;
    }
    // Its redirection port down: asked again later and later.
    screen.downByItsCertificate = byItsCertificate;
    return doubling(times.badHoldMs, times.stillEveryMs, ++screen.downs);
}

void AmtDevice::askWhetherInUse()
{
    takeTurn(false, [this] {
        getOne(kvmSap(), m_asker, [this](const base::Result<std::optional<Fields>>& sap) {
            giveTurn();
            if (sap && sap.value() &&
                wholeOf(*sap.value(), u"EnabledState"_s, 0, 65535) == std::optional<qint64>(kvmSessionOpen) &&
                !m_screen->rfb->letIn()) {
                m_screen->inUse = true;
                m_screen->inUseAt = now();
                ++m_screen->inUseRun;
            }
        });
    });
}

void AmtDevice::sessionEnded(const QString& code, const QString& /*message*/)
{
    Screen& screen = *m_screen;
    if (code.isEmpty()) {
        // (Given back: nothing is held for it, but what its sign-in came to.)
        if (const std::shared_ptr<AmtHandshake::Marks> marks = std::exchange(screen.marks, nullptr)) {
            marks->settle();
        }
    } else {
        screen.cameToAt = now();
    }
    if (screen.rfb->lastEnded() == RfbScreen::Ended::Fell || screen.rfb->lastEnded() == RfbScreen::Ended::Otherwise) {
        screen.endedAt = now(); // (a session of this program's was open until now)
    }
    if (screen.taking && !code.isEmpty()) {
        stillOver(false);
    }
}

void AmtDevice::shownOnTheScreen(const bmc::aspeed::Picture& picture, std::span<const bmc::aspeed::Rect> changed)
{
    Screen& screen = *m_screen;
    screen.lives.removeIf([](const QPointer<ServerLive>& live) { return live == nullptr; });
    for (const QPointer<ServerLive>& live : std::as_const(screen.lives)) {
        live->shown(picture, changed);
    }
    // (A still of its first frame once that was read whole, never of the part of it read so far: S1.)
    if (screen.taking && !screen.making && screen.rfb->firstFrameRead()) {
        makeStill();
    }
}

// --- its stills -------------------------------------------------------------------------------------------------

void AmtDevice::askSnapshot(int width, std::function<void(base::Result<Snapshot>)> done)
{
    if (const std::optional<base::Error> why = screenAllowed()) {
        later([done = std::move(done), why = *why] { done(why); });
        return;
    }
    Screen& screen = *m_screen;
    if (screen.view == u"live"_s) {
        // Live KVM: the session held while its card is shown, as a VNC server's; and for the moments the next takes
        // after the engine ended one at its time, the last picture (the web's BRIDGE), where it is itself no older than
        // those moments (2-F7).
        const base::Result<void> looked = screen.rfb->look();
        if (!looked) {
            if (looked.error().code == "no_stream" && screen.still &&
                now() - screen.ranOutAt < m_times.screen.bridgeMs && now() - screen.stillAt < m_times.screen.bridgeMs) {
                later([done = std::move(done), picture = *screen.still] { done(Snapshot{picture}); });
                return;
            }
            later([done = std::move(done), why = looked.error()] { done(why); });
            return;
        }
        screen.rfb->still(
            width, [here = QPointer<AmtDevice>(this), done = std::move(done)](const base::Result<QByteArray>& made) {
                if (here == nullptr) {
                    return;
                }
                if (made) {
                    here->m_screen->still = made.value();
                    here->m_screen->stillAt = here->now();
                } else if (here->m_screen->still &&
                           here->now() - here->m_screen->ranOutAt < here->m_times.screen.bridgeMs &&
                           here->now() - here->m_screen->stillAt < here->m_times.screen.bridgeMs) {
                    // (Its session ended at the engine's time as the picture was waited for: the last one stands in.)
                    // NOLINTNEXTLINE(bugprone-exception-escape)
                    here->later([done, picture = *here->m_screen->still] { done(Snapshot{picture}); });
                    return;
                }
                // NOLINTNEXTLINE(bugprone-exception-escape)
                here->later([done, made] {
                    if (made) {
                        done(Snapshot{made.value()});
                    } else {
                        done(made.error());
                    }
                });
            });
        return;
    }
    // Stills: the one kept, with its age; a fresh one in the background where one is due and may be taken now (not
    // while a refusal stands; after stills that came to nothing, no sooner than a pause that grows to stillEveryMs).
    const AmtScreenTimes& times = m_times.screen;
    const bool due = !screen.still || screen.refreshStill || now() - screen.stillAt >= times.stillEveryMs;
    const qint64 hold = screen.stillFails > 0
                            ? std::min<qint64>(times.stillEveryMs,
                                               qint64{times.stillRetryMs} << std::min(screen.stillFails - 1, mostRungs))
                            : 0;
    if (due && !screen.taking && !screen.rfb->standing() && !screen.inUse && now() - screen.triedAt >= hold) {
        takeStill(width);
    } else if (screen.taking && !screen.making) {
        // (Begun while the session before it was still leaving, it had none opened for it: asked for again. Where its
        // session is under way, this changes nothing.)
        static_cast<void>(screen.rfb->look());
    }
    if (!screen.still) {
        const QString refused = refusedNow();
        const base::Error why = screen.inUse         ? errorOf("in_use", AmtHandshake::inUseWords())
                                : !refused.isEmpty() ? errorOf("no_picture", refused)
                                                     : errorOf("no_stream", u"Waiting for the PC's screen"_s);
        // NOLINTNEXTLINE(bugprone-exception-escape)
        later([done = std::move(done), why] { done(why); });
        return;
    }
    Snapshot made{*screen.still};
    made.still = true;
    made.ageSeconds = static_cast<int>(std::clamp<qint64>((now() - screen.stillAt) / 1000, 0, 2'000'000'000));
    later([done = std::move(done), made = std::move(made)] { done(made); });
}

void AmtDevice::takeStill(int width)
{
    Screen& screen = *m_screen;
    screen.taking = true;
    screen.making = false;
    screen.stillWidth = width;
    screen.triedAt = now();
    // One short session: opened (or the one open already, which gives its picture and is left as it was), its first
    // frame waited for until it was read whole (stillWaitMs, past the handshake's own bounds, so a session that fails
    // ends by itself first; look() says the screen is there only from then), the still made, and the session let go
    // of, so Intel's border on the PC goes.
    const base::Result<void> looked = screen.rfb->look();
    if (looked) {
        makeStill();
        return;
    }
    if (looked.error().code != "no_stream") {
        stillOver(false); // (refused at once: counted)
        return;
    }
    screen.stillWait.start(m_times.screen.stillWaitMs);
}

void AmtDevice::makeStill()
{
    Screen& screen = *m_screen;
    screen.making = true;
    screen.rfb->still(screen.stillWidth, [here = QPointer<AmtDevice>(this)](const base::Result<QByteArray>& made) {
        if (here == nullptr || !here->m_screen->taking) {
            return;
        }
        Screen& screen = *here->m_screen;
        screen.making = false;
        if (made) {
            screen.still = made.value();
            screen.stillAt = here->now();
        }
        here->stillOver(static_cast<bool>(made));
    });
}

void AmtDevice::stillOver(bool stored)
{
    Screen& screen = *m_screen;
    if (!screen.taking) {
        return;
    }
    screen.taking = false;
    screen.making = false;
    screen.stillWait.stop();
    screen.triedAt = now(); // (the pause after a still that came to nothing counts from its end)
    if (stored) {
        screen.stillFails = 0;
        screen.refreshStill = false;
    } else {
        ++screen.stillFails;
    }
    // The short session goes where only the still held it (not one a live, keys or a live view of the card hold).
    if (screen.view != u"live"_s) {
        static_cast<void>(screen.rfb->letGo());
    }
}

// --- the live, and keys ------------------------------------------------------------------------------------------

std::unique_ptr<OwnLive> AmtDevice::makeLive()
{
    return std::make_unique<AmtOwnLive>(
        this, m_screen->rfb.get(), &m_screen->lives,
        [here = QPointer<AmtDevice>(this)]() -> std::optional<base::Error> {
            if (here == nullptr) {
                return base::Error{"no_picture", "The PC is not on the wall"};
            }
            return here->screenAllowed();
        },
        // (Another PC found at its address: nothing goes, in the turn of the loop before its lives end too. 6-F2.)
        [here = QPointer<AmtDevice>(this)]() -> std::optional<base::Error> {
            return here != nullptr ? here->m_other : std::nullopt;
        });
}

void AmtDevice::typeOnTheScreen(const Action& what, std::function<void(base::Result<Done>)> done)
{
    if (const std::optional<base::Error> why = screenAllowed()) {
        later([done = std::move(done), why = *why] { done(why); });
        return;
    }
    const QPointer<AmtDevice> here(this);
    // (Nor does a typing go on once another PC is found at its address: 6-F2.)
    const ServerConsole::Still still = [here] { return here != nullptr && !here->m_other; };
    const auto said = [here, done = std::move(done)](const base::Result<void>& how) {
        if (here != nullptr) {
            here->m_screen->refreshStill = true; // (the keys likely changed the screen: a fresh still)
        }
        // (Stopped as another PC was found: said in the card's words for that, whatever the session said first.)
        if (!how) {
            done(here != nullptr && here->m_other ? *here->m_other : how.error());
            return;
        }
        done(Done{});
    };
    // Through its KVM, as a VNC server's (the web's AmtDevice.act: keys, text, Ctrl+Alt+Del).
    RfbScreen& screen = *m_screen->rfb;
    if (what.kind == u"keys"_s) {
        screen.press(what.keys, still, said);
    } else if (what.kind == u"ctrl_alt_del"_s) {
        screen.press(u"ControlLeft,AltLeft,Delete"_s, still, said);
    } else {
        screen.type(what.text, still, said, what.enter);
    }
}

void AmtDevice::stopTyping()
{
    m_screen->rfb->stopTyping();
}

// --- its power and its screen ------------------------------------------------------------------------------------

void AmtDevice::screenSawPower(int state)
{
    Screen& screen = *m_screen;
    const bool isRunning = state == 2 || state == 3 || state == 4;
    if (isRunning && screen.wasRunning != std::optional<bool>(true)) {
        if (screen.wasRunning) {
            // (Switched on, here or by another: seen off, and now on. One that runs at the first look may have run for
            // months, and what its engine refuses is no start's. The web's _saw_power.)
            screen.cameOnAt = now();
        }
        screen.refreshStill = true;
    } else if (!isRunning && screen.wasRunning == std::optional<bool>(true)) {
        screen.refreshStill = true; // (a power change: a still at the next look, to catch it going dark)
    }
    screen.wasRunning = isRunning;
}

void AmtDevice::screenStarting()
{
    m_screen->cameOnAt = now();
    m_screen->refreshStill = true;
}

bool AmtDevice::letsItsSessionGo(bool& held, qint64& offerUntil)
{
    Screen& screen = *m_screen;
    // A real engine neither offers nor carries out a power cut or a power cycle while a KVM session is open. This
    // program's own is closed for it, and none is opened until the command is answered; its offers read again a few
    // times meanwhile (a real one listed them again about a second after).
    const bool ours =
        screen.rfb->letIn() || screen.marks != nullptr || now() - screen.endedAt < m_times.screen.offerWaitMs;
    if (!held) {
        if (!ours) {
            return false;
        }
        held = true;
        ++screen.heldOff;
        offerUntil = now() + m_times.screen.offerWaitMs;
        if (screen.taking) {
            stillOver(false);
        }
        static_cast<void>(screen.rfb->letGo(true));
    } else if (now() >= offerUntil) {
        return false;
    }
    return true;
}

void AmtDevice::screenFreed(bool& held)
{
    if (std::exchange(held, false)) {
        m_screen->heldOff = std::max(0, m_screen->heldOff - 1);
    }
}

void AmtDevice::screenForgets(const base::Error& why)
{
    // Another PC answers: nothing of its screen is this card's.
    Screen& screen = *m_screen;
    screen.kvm = {};
    screen.kvmAt = never;
    screen.still.reset();
    screen.stillAt = never;
    // Nor does anything go to it over a session open from before: every live of it ends in `why`, and the session is
    // let go of, a typing under way with it (the outside security review of 0.3.0, 6-F2: the live's keys went on). A
    // turn of the loop later, as a Redfish card's console (the judge may run inside the session's own asking for its
    // way in), whatever is judged meanwhile: a look that finds the card's own PC again before that turn keeps none of
    // it (6-F2 again: a live whose key came meanwhile had lost its turn and let go of what it had down without a word
    // to the session, which stayed open). Their keys and the typing are held till then (makeLive, typeOnTheScreen).
    // NOLINTNEXTLINE(bugprone-exception-escape)
    later([this, why] {
        Screen& itsScreen = *m_screen;
        for (const QPointer<ServerLive>& live : std::as_const(itsScreen.lives)) {
            if (live != nullptr) {
                live->close(); // (nothing of what is down goes: its keys are held)
                // NOLINTNEXTLINE(bugprone-exception-escape)
                QTimer::singleShot(0, live.data(), [live, why] {
                    if (live != nullptr) {
                        emit live->closed(QString::fromStdString(why.code), QString::fromStdString(why.message));
                    }
                });
            }
        }
        itsScreen.lives.clear();
        static_cast<void>(itsScreen.rfb->letGo(true)); // (whoever has it: the typing too)
    });
}

// --- its KVM switch ----------------------------------------------------------------------------------------------

void AmtDevice::switchKvm(bool on, std::function<void(base::Result<Done>)> done)
{
    const QString what = on ? u"switch its KVM on"_s : u"switch its KVM off"_s;
    auto finish = std::make_shared<std::function<void(base::Result<Done>)>>(std::move(done));
    // No look between the question which PC answers and the writes: they are bound to the nonce of its answer.
    takeTurn(true, [this, on, what, finish] {
        whichPc(true, [this, on, what, finish](std::optional<base::Error> why) {
            if (why) {
                giveTurn();
                (*finish)(nothingSent(*why));
                return;
            }
            boundRead(kvmSettings(), 1, [this, on, what, finish](const base::Result<Fields>& settings) {
                if (!settings) {
                    giveTurn();
                    (*finish)(nothingSent(settings.error()));
                    return;
                }
                if (truthOf(settings.value(), u"EnabledByMEBx"_s) == std::optional<bool>(false)) {
                    giveTurn();
                    (*finish)(base::Error{"invalid", "Its KVM is switched off in the PC's MEBx, which only somebody at "
                                                     "the PC can change (Ctrl+P as it starts)"});
                    return;
                }
                ++m_commanded; // (a look under way meanwhile looks again)
                commandBound(stateChangeOf(kvmSap(), on ? 2 : 3), 0,
                             [this, on, what, finish](const base::Result<amt::Soap>& came) {
                                 // Read again at the next look, whatever happens next.
                                 m_screen->kvmAt = never;
                                 m_statusAt = never;
                                 if (const std::optional<base::Error> refused = returnedOf(came, what)) {
                                     giveTurn();
                                     (*finish)(*refused);
                                     return;
                                 }
                                 if (!on) {
                                     giveTurn();
                                     followUp();
                                     (*finish)(Done{});
                                     return;
                                 }
                                 listenerOn(finish);
                             });
            });
        });
    });
}

void AmtDevice::listenerOn(const std::shared_ptr<std::function<void(base::Result<Done>)>>& finish)
{
    // Half done from here: whoever asked is told what was changed on the PC, and what was not (or is not known).
    const auto halfDone = [this, finish](const base::Error& why) {
        giveTurn();
        followUp();
        QString said = QString::fromStdString(why.message);
        if (!said.isEmpty()) {
            said[0] = said.at(0).toLower();
        }
        if (mayHaveBeenDone(why)) {
            (*finish)(errorOf("timeout",
                              u"Its KVM was switched on on the engine, and whether its redirection listener was is not "
                              u"known: "_s +
                                  said));
            return;
        }
        (*finish)(base::Error{
            why.code == "another_machine" ? std::string("action_failed") : why.code,
            (u"Its KVM was switched on on the engine, and its redirection listener was not: "_s + said).toStdString()});
    };
    boundRead(redirectionService(), 1, [this, finish, halfDone](const base::Result<Fields>& service) {
        if (!service) {
            halfDone(service.error());
            return;
        }
        if (truthOf(service.value(), u"ListenerEnabled"_s) == std::optional<bool>(true)) {
            giveTurn();
            followUp();
            (*finish)(Done{});
            return;
        }
        // Given back as it was read, with the listener on: a Put sets what it is given, and only these are the
        // service's own. Only where each was read as written, as one text, of an instance read whole: one cut short,
        // or cleaned of signs that cannot be shown, would be set so (the outside security review of 0.4.0, its
        // question on texts not as written; the web reads them whole); and one said twice, or as a record, would be
        // left out, and the service set without it (F9 of the outside code review of 0.4.0). Only one not said at
        // all is left out.
        QList<std::pair<QString, QString>> held;
        for (const QString& key : redirectionProperties()) {
            if (key == u"ListenerEnabled"_s) {
                held.append({key, u"true"_s});
                continue;
            }
            const std::optional<QString> value = exactTextOf(service.value(), key);
            if (!value && (saidIn(service.value(), key) || !service.value().whole)) {
                halfDone(base::Error{"action_failed",
                                     "Its redirection service's settings could not be read as written, and a Put "
                                     "sets them as it gives them: nothing was given back. Switch its listener on "
                                     "with the engine's own tools"});
                return;
            }
            if (value) {
                held.append({key, *value});
            }
        }
        ++m_commanded;
        commandBound(putOf(redirectionService(), held), 0,
                     [this, finish, halfDone](const base::Result<amt::Soap>& came) {
                         if (!came) {
                             halfDone(came.error());
                             return;
                         }
                         if (came.value().isFault && came.value().faultElement) {
                             // (Refused: the web's action_failed, in the engine's words.)
                             halfDone(base::Error{"action_failed", amt::faultSaid(came.value()).message});
                             return;
                         }
                         if (came.value().isFault) {
                             // (A status other than 200 without a Fault element says neither yes nor no: it may
                             // have been done, T12.)
                             halfDone(AmtAsker::unreadableAnswer());
                             return;
                         }
                         // What the answer says of its listener: off, refused; said and not read (as no "true"
                         // or "false" as written, or in an answer not read whole, where it may be said among what
                         // was not read), not known, never done (F10 of the outside code review of 0.4.0).
                         // Not said at all: done, as the Put was answered.
                         const QList<amt::Node>& said = came.value().body.children;
                         const Fields answered = said.isEmpty() ? Fields{} : fieldsOf(said.first());
                         const std::optional<bool> on = truthOf(answered, u"ListenerEnabled"_s);
                         if (on == std::optional<bool>(false)) {
                             halfDone(base::Error{"action_failed", "the engine kept it switched off"});
                             return;
                         }
                         if (!said.isEmpty() && !on && (saidIn(answered, u"ListenerEnabled"_s) || !answered.whole)) {
                             halfDone(AmtAsker::unreadableAnswer());
                             return;
                         }
                         giveTurn();
                         followUp();
                         (*finish)(Done{});
                     });
    });
}

std::optional<base::Error> AmtDevice::returnedOf(const base::Result<amt::Soap>& came, const QString& what)
{
    if (!came) {
        return came.error();
    }
    if (came.value().isFault && came.value().faultElement) {
        return base::Error{"action_failed", u"The engine would not %1: %2"_s
                                                .arg(what, QString::fromStdString(amt::faultSaid(came.value()).message))
                                                .toStdString()};
    }
    // From the access point's own output alone; a status other than 200 without a Fault element, another output, or
    // none that can be read says neither yes nor no: it may have been done (T12).
    const std::optional<qint64> returned =
        amt_inside::returnedBy(came.value(), u"RequestStateChange", QByteArrayView(kvmSap()));
    if (!returned) {
        return errorOf("timeout", u"The engine did not say whether it would %1: it may have been done. Look at the "
                                  u"PC before trying again."_s.arg(what));
    }
    if (*returned != 0 && *returned != startedIt) {
        return errorOf("action_failed", u"The engine would not %1: it answered %2"_s.arg(what).arg(*returned));
    }
    return std::nullopt;
}

void AmtDevice::boundRead(const QByteArray& resource, int reads, std::function<void(base::Result<Fields>)> then)
{
    // Read under the nonce under which the engine just said it is this card's PC; or which PC answers asked again
    // under the read's own (the engine that handed it out answered both); else read again (the web's _bound_read).
    getOne(resource, m_asker,
           [this, resource, reads, then = std::move(then)](const base::Result<std::optional<Fields>>& got) mutable {
               const QByteArray under = m_asker->answeredUnder();
               if (!got) {
                   then(got.error());
                   return;
               }
               if (!got.value()) {
                   then(base::Error{"bad_response", "The machine has no such class"});
                   return;
               }
               const Fields read = *got.value();
               if (!under.isEmpty() && under == m_checkedNonce) {
                   then(read);
                   return;
               }
               if (reads >= mostAsked) {
                   then(base::Error{"action_failed", "the engine at this address handed out new nonces while it was "
                                                     "asked which PC it is. Try again."});
                   return;
               }
               whichPc(true, [this, resource, reads, under, read,
                              then = std::move(then)](std::optional<base::Error> why) mutable {
                   if (why) {
                       then(*why);
                       return;
                   }
                   if (!under.isEmpty() && m_checkedNonce == under) {
                       then(read);
                       return;
                   }
                   boundRead(resource, reads + 1, std::move(then));
               });
           });
}

void AmtDevice::commandBound(QByteArray envelope, int reasked, std::function<void(base::Result<amt::Soap>)> then)
{
    m_asker->command(envelope, m_checkedNonce,
                     [this, envelope, reasked, then = std::move(then)](const base::Result<amt::Soap>& came) mutable {
                         const std::string code = came ? std::string() : came.error().code;
                         if (code != AmtAsker::notBoundCode && code != AmtAsker::refusedBoundCode) {
                             then(came);
                             return;
                         }
                         // Not signed under the nonce that said which PC this is, or refused under it: which PC
                         // answers is asked again, and the same command goes under its answer's (a few times).
                         if (reasked + 1 > mostAsked) {
                             then(base::Error{"action_failed", "the engine at this address handed out new nonces "
                                                               "while it was asked which PC it is, or refused the "
                                                               "command. Try again."});
                             return;
                         }
                         whichPc(true, [this, envelope = std::move(envelope), reasked,
                                        then = std::move(then)](std::optional<base::Error> why) mutable {
                             if (why) {
                                 then(*why);
                                 return;
                             }
                             commandBound(std::move(envelope), reasked + 1, std::move(then));
                         });
                     });
}

} // namespace qkvm::core
