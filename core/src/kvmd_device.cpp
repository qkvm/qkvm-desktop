#include <qkvm/core/kvmd_device.h>
#include <qkvm/core/kvmd_live.h>
#include <qkvm/core/kvmd_media.h>

#include <algorithm>
#include <array>
#include <memory>
#include <utility>

#include <QCoreApplication>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QJsonArray>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QNetworkCookie>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QThread>

#include <qkvm/core/certificate_revocation.h>
#include <qkvm/core/tls.h>

#include <qkvm/core/kvm_adding.h>
#include <qkvm/core/kvm_certificate.h>
#include <qkvm/core/kvm_probe.h>

#include "line_threads.h"

using namespace Qt::StringLiterals;

namespace qkvm::core {

// The line keys go on, with the read of the KVM's switch before them (KvmdDevice::keysFor): an asker of their own on a
// thread of its own (lines::aThreadOfItsOwn), made there and living there until it is let go of. Nothing else is done
// on that thread, so an answer is taken up there as it comes, whatever the driver's thread is busy with meanwhile: the
// moment the keys' half second is counted from (the review of the 0.2.1 round, L2: counted from the read's going out,
// it took in the read's round trip, and a KVM slow to answer, or one that closes its connection after each answer, had
// every key refused as "this PC was too busy").
struct KvmdKeysLine {
    QMutex mutex;
    // Where what it hears is told, on that driver's thread: none once the driver goes (under the mutex, which the
    // driver's end takes before anything of it goes: so nothing is told a driver that is going).
    KvmdDevice* driver = nullptr;
    QThread* thread = nullptr;
    // On that thread: what is asked there is posted to it, and the asker is its child.
    QObject* home = nullptr;
    // Made on that thread, and touched there alone.
    DeviceAsker* asker = nullptr;
    // On the driver's thread alone: who is told what the question asked on it came to; emptied there as it is told,
    // and as the line is let go of, so that nothing of the driver's goes with the line on its own thread.
    std::function<void(base::Result<DeviceAsker::Reply> said, QDeadlineTimer came, QByteArray shown)> heard;
    bool letGo = false;
};

namespace {

// The words are the server's driver's: a card shows them as they are, whoever said them.
base::Error slow(const char* how)
{
    return {"no_stream", how};
}
// (The stream's sentence for the same, said of keyboard and mouse: kvmd_stream.cpp.)
base::Error lineNotAllowed()
{
    return {"not_allowed", "The device signed this program in and refuses keyboard and mouse all the same"};
}

// What a refused password is said as.
base::Error passwordRefused()
{
    // (kvmd refuses a missing two-factor code with the same words as a wrong password: only a person can know.)
    return {"auth_failed", "Login rejected - check the username and password, and whether this KVM asks for a "
                           "two-factor code"};
}
// What stands against a KVM that is there and does not sign this program in, for another reason than
// the password (the web's `not_signing_in`): whatever waited for that sign-in was never sent, and is
// no question that may have been done.
base::Error notSigningIn(const std::string& why)
{
    return {"no_sign_in", "The device does not sign qKVM in (" + why + "). It is asked again shortly."};
}

// Failures that mean "the KVM is not there, or is not the KVM", and not "it said no".
bool meansAway(const std::string& code)
{
    return code == "unreachable" || code == "timeout" || code == "dropped" || code == "cert_mismatch" ||
           code == "cert_invalid";
}

// Pictures that were asked for close together are one picture.
constexpr qint64 sameLookMs = 200;

// From how many looks in a row, of a KVM kept as one of several inputs whose video is not known, that named no input on
// screen, a refused short press says that its switch says nothing (KvmdDevice::powerUnknown; B2): before that, a switch
// that restarts or a computer put on screen a moment ago is what is likely.
constexpr int looksNamingNoInputToSaySo = 3;

} // namespace

// A sign-in that is out, on its own line, which can outlive this driver: what is needed to tell the pacing what it came
// to, by this driver or, where it was let go of meanwhile, without it.
struct KvmdDevice::SignInOut {
    QPointer<KvmdDevice> driver; // none: let go of while this was out
    QPointer<DeviceAsker> line;
    std::shared_ptr<SignInPacing> pacing; // none: the program's
    SignInPacing::Mark mark;
    SignInPacing::Steps steps;
    SignInPacing::Sent sent;
    QUrl address; // the KVM's, where its answer may send it on to HTTPS (kvm::httpsInstead)
};

// What a sign-in came to, as the pacing was told it (cameOf).
struct KvmdDevice::SignInCame {
    enum class Kind {
        NotSent, // nothing reached the KVM (put back)
        Neither, // nothing answered it, or what answered said neither yes nor no
        Refused,
        In,
    };
    Kind kind = Kind::NotSent;
    bool heard = false; // the KVM answered, whatever it said
    base::Error why;
    QByteArray token;
};

// Over plain HTTP, why no password goes to what answered the question asked before a sign-in with nothing to sign in
// with: what is not kvmd answering it (200, 401 or 403, in kvmd's own shape, as the probe asks it). A gateway that says
// that what is behind it does not answer is said as a KVM that is away; anything else as what is no KVM.
std::optional<base::Error> KvmdDevice::notKvmd(int status, const QByteArray& body)
{
    const bool kvmdSpeaks = kvmd::isKvmd(body);
    if (kvmdSpeaks && (status == 200 || status == 401 || status == 403)) {
        return std::nullopt;
    }
    if (!kvmdSpeaks && status >= 502 && status <= 504) {
        return base::Error{"unreachable", "Only a gateway answers at this address, and it says that what is behind it "
                                          "does not answer just now. No password was sent."};
    }
    base::Error other = kvm::whyNotSignedInTo(KvmProbe::Kind::SomethingElse);
    other.message += ". No password was sent to it.";
    return other;
}

KvmdDevice::KvmdDevice(Where where, QString password, QObject* parent)
    : KvmdDevice(std::move(where), std::move(password), Pace{}, parent)
{}

KvmdDevice::KvmdDevice(Where where, QString password, Pace pace, QObject* parent)
    : OwnDevice(parent), m_where(std::move(where)), m_password(SecretText::takenFrom(password)),
      m_pace(std::move(pace)),
      m_asker(DeviceAsker::Where{m_where.address, m_where.knownByCertificate, m_where.certificate},
              DeviceAsker::Times{m_pace.connectWithinMs, m_pace.quietMs, m_pace.transferMs}, "auth_token"_ba)
{
    // Held to the address of its name where it answered the probe, where it is (Where::at, T30): before anything is
    // asked, and where it cannot be, nothing of its line goes (DeviceAsker::onlyTo refuses every question then).
    if (!m_where.at.isNull()) {
        static_cast<void>(m_asker.onlyTo(m_where.at));
    }
    // The KVM showed the certificate it is known by: said as every driver says it (own_device.h), once.
    connect(&m_asker, &DeviceAsker::showedItsCertificate, this, &KvmdDevice::showed);
    if (m_where.address.scheme() == "https"_L1 && !m_where.knownByCertificate) {
        connect(&RevokedCertificates::all(), &RevokedCertificates::another, this, [this] { m_toBeAskedAnew = true; });
    }
    if (m_where.twoFactor) {
        m_codesOf = KvmdCodes::what(m_where.address, m_where.user, m_password.view(), m_where.knownByCertificate,
                                    m_where.certificate);
        codes().use(m_codesOf);
    }
    m_clock.start();
    m_awakeTimer.setInterval(std::clamp(m_pace.restAfterMs / 6, 50, 5000));
    connect(&m_awakeTimer, &QTimer::timeout, this, [this] {
        // A stream of pictures that is open is somebody watching, for as long as it is: its
        // picture is wanted at every look of this timer. (And once more at the moment the stream
        // ends, which the stream notes: the video is not let rest at the look after that.)
        if (!m_streams.isEmpty() ||
            std::ranges::any_of(m_videoLines, [](const auto& line) { return line != nullptr && line->isIn(); })) {
            m_wantedAt = now();
        }
        if (m_streams.isEmpty() && (!m_awake || now() - m_wantedAt > m_pace.restAfterMs)) {
            if (AwakeLine* gone = m_awake.release()) {
                gone->deleteLater();
            }
            m_awakeTimer.stop();
        } else if (!m_awake) {
            // The line fell under an open stream. kvmd rests its video once the last such line
            // has gone, and the stream would end with it: asked for anew, at this timer's pace
            // and no faster.
            keepAwake();
        }
    });
}

KvmdDevice::~KvmdDevice()
{
    // The keys' lines: nothing of theirs is told this driver from now on, nothing more is asked on them, and each goes.
    const QList<std::shared_ptr<KvmdKeysLine>> keysLines = std::exchange(m_keysLines, {});
    for (const std::shared_ptr<KvmdKeysLine>& line : keysLines) {
        {
            const QMutexLocker locked(&line->mutex);
            line->driver = nullptr;
        }
        letGoOf(line);
    }
    // The streams of pictures are their callers' and outlast this. They are ended here, before
    // anything of this goes: each lets go of its question, which is the manager's and would go
    // with it unseen, and knows of no device from then on. (The list is taken first: a stream
    // that is ended takes itself off it.)
    const QList<KvmdStream*> streams = std::exchange(m_streams, {});
    for (KvmdStream* stream : streams) {
        stream->deviceGone();
    }
    // A sign-in that is out goes on without this driver: its line is the program's from now on, and what it comes to
    // is told to the pacing there (cameOf), which ends its hold for whoever waits for it, and a driver made anew. (Gone
    // with this, it was never heard: the hold lasted as long as it could be out, and a Save after Cancel waited 49.5
    // s.) One of which nothing has gone, its line still being made, goes no more once this is gone, and is told there
    // as one that never went (DeviceAsker::Ask::wantedBy).
    if (m_signInOut && m_signInOut->line != nullptr) {
        m_signInOut->line->setParent(QCoreApplication::instance());
    }
    // The same of a code that is out: what the KVM says to it is heard, and its session held for whoever is made next.
    letGoOfTheCode();
    if (m_where.twoFactor) {
        codes().useNoMore(m_codesOf);
    }
    // A press of its board whose click is out, and whose answer nobody will hear now: the board may take it as late as
    // the KVM goes on with it, and hold the button. Left alone from now for as long as an answer is waited for and the
    // button's hold, whoever asks (a driver made anew for the same KVM among them): the web's rule after a press that
    // came to no clear answer, "the tile edited meanwhile".
    if (m_pressOut != 0) {
        boards().mayBePressing(boardOf(), qint64{m_pace.boardAnswerMs} + m_pressOutHeldMs);
    } else if (m_pressReserved != 0) {
        // (Held for a press of its own whose click had not gone out: nothing went, and nothing holds the board for it.)
        boards().notPressed(boardOf(), m_pressReserved);
    }
    // The same for a Fingerbot's press (kvmd_fingerbot.cpp): the Comet goes on with it.
    if (m_fingerbotOut != 0) {
        boards().mayBePressing(boardOf(), m_fingerbotMayTakeMs, BoardHolds::By::fingerbot);
    } else if (m_fingerbotReserved != 0) {
        // (Held for a press of its own whose click had not gone out: nothing went, and nothing holds the buttons for
        // it.)
        boards().notPressed(boardOf(), m_fingerbotReserved);
    }
}

void KvmdDevice::showed(const QByteArray& der)
{
    if (!std::exchange(m_toldItsCertificate, true)) {
        emit showedItsCertificate(der);
    }
}

void KvmdDevice::later(std::function<void()> what)
{
    QTimer::singleShot(0, this, std::move(what));
}

base::Result<QNetworkReply*> KvmdDevice::sendOut(const Ask& question, const QByteArray& token)
{
    return m_asker.sendOut(question, token);
}

std::optional<base::Error> KvmdDevice::whyNoAnswer(const QNetworkReply* reply)
{
    return DeviceAsker::whyNoAnswer(reply);
}

KvmdDevice::Reply KvmdDevice::replyOf(DeviceAsker::Reply reply)
{
    Reply said;
    said.status = reply.status;
    said.body = std::move(reply.body);
    said.kind = reply.kind;
    said.online = reply.headers.value("x-ustreamer-online"_ba);
    said.cookies = reply.cookies;
    said.location = reply.headersAsSent.value("location"_ba);
    return said;
}

void KvmdDevice::send(const Ask& question, const QByteArray& token, std::function<void(base::Result<Reply>)> done)
{
    // (Where a redirect says to go is read of every answer: kvm::httpsInstead.)
    Ask asked = question;
    asked.headersAsSent.append("location"_ba);
    DeviceAsker& line = question.on ? *question.on : m_asker;
    line.send(asked, token, [this, on = question.on, done = std::move(done)](base::Result<DeviceAsker::Reply> reply) {
        if (on) {
            heardOn(*on, reply.ok());
        }
        if (!reply) {
            done(reply.error());
            return;
        }
        done(replyOf(std::move(reply).value()));
    });
}

std::optional<base::Error> KvmdDevice::sentOn(int status, const QByteArray& location) const
{
    // (The web's https_instead and on_https, web 0.3.2: its plain address sends everybody on to HTTPS at the same host,
    // a web server's before kvmd once HTTPS is its only way in. Said, with that address, which an edit offers; never
    // followed: the password would go wherever a redirect says.)
    if (const std::optional<QUrl> to = kvm::httpsInstead(m_where.address, status, location)) {
        return kvm::httpsOnly(*to);
    }
    return std::nullopt;
}

void KvmdDevice::request(const Ask& question, std::function<void(base::Result<Reply>)> done)
{
    request(question, std::move(done), Tries{});
}

void KvmdDevice::request(const Ask& question, std::function<void(base::Result<Reply>)> done, Tries tries)
{
    if (!question.urgent) {
        if (std::optional<base::Error> held = heldBack()) {
            later([done = std::move(done), held = std::move(*held)] { done(held); });
            return;
        }
    }
    // Its read first, where it has one (Ask::readFirst): it goes only on that, by the time that gives, or not at all.
    if (question.readFirst && !tries.read) {
        Ask going = question;
        if (!going.on) {
            going.on = lineOfItsOwn();
        }
        question.readFirst(going.on, [this, going, tries, done = std::move(done)](std::optional<base::Error> refused,
                                                                                  QDeadlineTimer by) mutable {
            if (refused) {
                done(std::move(*refused));
                return;
            }
            going.outBy = by;
            tries.read = true;
            request(going, std::move(done), tries);
        });
        return;
    }
    // A typing waits among those that a stop answers at once (stopTyping) until it is handed to its line: one answered
    // so is never handed to it. (Again where it is asked a second time, signed in anew.)
    std::shared_ptr<std::function<void(base::Result<Reply>)>> typing;
    if (question.types) {
        typing = std::make_shared<std::function<void(base::Result<Reply>)>>(std::move(done));
        m_typingsWaiting.append(typing);
        done = [typing](base::Result<Reply> reply) {
            if (*typing) {
                std::exchange(*typing, {})(std::move(reply));
            }
        };
    }
    withToken([this, question, tries, typing, done = std::move(done)](const base::Result<QByteArray>& token) mutable {
        if (typing != nullptr) {
            m_typingsWaiting.removeOne(typing);
            if (!*typing) {
                return; // (answered "stopped" while it waited: nothing of it goes)
            }
        }
        if (!token) {
            done(token.error());
            return;
        }
        const QByteArray& used = token.value();
        if (question.goingOut) {
            question.goingOut();
        }
        send(question, used, [this, question, tries, used, done = std::move(done)](base::Result<Reply> reply) mutable {
            if (!reply) {
                done(question.vital ? failed(reply.error(), question.urgent) : reply.error());
                return;
            }
            answered();
            // Its plain address sends everybody on to HTTPS since it was signed in to (HTTPS made its only way in):
            // said, with that address, and not followed. The card says so ("error": it is there), and an edit offers
            // it. And its pass goes on nothing more the plain way: let go of here, and what needs one is held back as
            // the sign-in's own https_only holds it (signIn), until a sign-in that asks first with no password, however
            // lately the KVM was heard, says it again or finds kvmd there (the merged review of 0.2.0, B-M1: the pass
            // went in the clear at every look, to an address that only sends everybody on).
            if (std::optional<base::Error> onto = sentOn(reply.value().status, reply.value().location)) {
                sentOnUnder(used, *onto);
                done(std::move(*onto));
                return;
            }
            if (reply.value().status != 401 && reply.value().status != 403) {
                done(std::move(reply));
                return;
            }
            judge(used, tries,
                  [this, question, reply = std::move(reply),
                   done = std::move(done)](Refusal came, const base::Error& why, Tries after) mutable {
                      if (came == Refusal::Over) {
                          done(why);
                          return;
                      }
                      if (came == Refusal::OnlyThat) {
                          done(std::move(reply));
                          return;
                      }
                      // (Read again first, where it is read first: what that read said may be no longer so. The second
                      // security review of 0.3.0, 4-C2: a mount's connect went again on the read before.)
                      after.read = false;
                      request(question, std::move(done), after);
                  });
        });
    });
}

std::optional<base::Error> KvmdDevice::sessionRefused(const QByteArray& used, Tries& tries)
{
    if (!tries.relogged) {
        // The session ran out, or kvmd was started anew: once more, signed in afresh.
        if (m_token == used) {
            m_token.clear();
        }
        tries.relogged = true;
        return std::nullopt;
    }
    // It signs this program in and refuses the session it has just given. Every look ends up
    // here: the password is not sent to it again with each of them.
    base::Error keeps{"auth_failed", "Device keeps rejecting the session"};
    if (m_token == used) {
        m_token.clear();
        m_signInError = keeps;
        m_signInRetryAt = now() + m_pace.signInRetryMs;
    }
    return keeps;
}

void KvmdDevice::ask(const Ask& question, std::function<void(base::Result<QJsonObject>)> done)
{
    request(question, [path = question.path, done = std::move(done)](const base::Result<Reply>& reply) {
        if (!reply) {
            done(reply.error());
            return;
        }
        if (reply.value().status != 200) {
            done(base::Error{"bad_response",
                             u"%1 failed (HTTP %2)"_s.arg(path).arg(reply.value().status).toStdString()});
            return;
        }
        base::Result<QJsonObject> said = kvmd::resultFrom(reply.value().body);
        if (!said) {
            done(base::Error{"bad_response", u"%1 returned unexpected data"_s.arg(path).toStdString()});
            return;
        }
        done(std::move(said));
    });
}

SignInPacing& KvmdDevice::pacing() const
{
    return m_pace.pacing ? *m_pace.pacing : SignInPacing::program();
}

SignInPacing::Mark KvmdDevice::offered() const
{
    return SignInPacing::what(u"login", m_where.address, m_where.user, m_password.view());
}

SignInPacing::Steps KvmdDevice::steps() const
{
    // (A sign-in is out at most its line's whole: to be let in, its own longer wait for an answer, the rest of it.)
    return SignInPacing::Steps{m_pace.refusedHoldMs, m_pace.signInRetryMs,
                               SignInPacing::outFor(m_pace.connectWithinMs, m_pace.quietMs * 5 / 2, m_pace.transferMs)};
}

std::optional<base::Error> KvmdDevice::heldSignIn() const
{
    const SignInPacing::Mark mark = offered();
    if (pacing().waitLeftMs(mark) <= 0) {
        return std::nullopt;
    }
    if (pacing().times(mark) > 0) {
        return passwordRefused();
    }
    // In its own words while the hold it noted itself is the one that stands; otherwise, whichever
    // driver of this KVM noted it (one before it, or one beside it whose sign-in is out), as the web
    // says it (`_not_yet`).
    if (m_signInError && m_heldAs && pacing().standing(mark) == m_heldAs) {
        return m_signInError;
    }
    return notSigningIn("a sign-in to it is under way, or the last one came to nothing");
}

void KvmdDevice::tryAfresh(const Where& where, const QString& password, const Pace& pace)
{
    (pace.pacing ? *pace.pacing : SignInPacing::program()).forget(where.address, where.user, password);
}

void KvmdDevice::withToken(std::function<void(base::Result<QByteArray>)> done)
{
    if (m_where.twoFactor) {
        // (The password alone is never sent to it: below this is the sign-in with that.)
        withTheHeldSession(std::move(done));
        return;
    }
    if (!m_token.isEmpty()) {
        later([done = std::move(done), token = m_token] { done(token); });
        return;
    }
    // (A session it was given and refuses, held here: sessionRefused.)
    if (m_signInError && now() < m_signInRetryAt) {
        later([done = std::move(done), error = *m_signInError] { done(error); });
        return;
    }
    if (m_password.isEmpty()) {
        later([done = std::move(done)] { done(base::Error{"no_password", "No password saved for this device"}); });
        return;
    }
    // Whoever asks while somebody is being signed in waits for that one sign-in.
    if (m_signingIn) {
        m_waitingForToken.append(std::move(done));
        return;
    }
    // What another driver of this KVM noted, or this one before it was made anew: a password that was
    // refused is not offered again before its time (SignInPacing).
    if (std::optional<base::Error> held = heldSignIn()) {
        if (mayWaitForTheOther()) {
            // Another driver's sign-in with it is out (the wall's, while the Edit box signs in): what it comes to
            // is waited for, as the web's second asker waits for the one sign-in, and not said as a failure.
            m_waitingForToken.append(std::move(done));
            m_signingIn = true;
            afterTheOtherSignIn();
            return;
        }
        later([done = std::move(done), held = std::move(*held)] { done(held); });
        return;
    }
    m_waitingForToken.append(std::move(done));
    signIn();
}

bool KvmdDevice::mayWaitForTheOther() const
{
    // Where nothing but another driver's sign-in with it stands; again where, after a yes, another that waited with
    // this one went first. (Each such sign-in ends with its line: a time from the first wait cut off the third of three
    // on a slow board, told "does not sign qKVM in" while the second was out.)
    return pacing().onlyOut(offered());
}

void KvmdDevice::afterTheOtherSignIn()
{
    // Then looked at again: a no it heard is this one's no; after a yes this one signs in itself. (Its line's end tells
    // it; the hold's cap, only where a line never ends.)
    emit waitsForAnotherSignIn();
    const SignInPacing::Mark mark = offered();
    pacing().whenSettled(mark, this, pacing().waitLeftMs(mark) + 5, [this] {
        if (std::optional<base::Error> held = heldSignIn()) {
            if (mayWaitForTheOther()) {
                afterTheOtherSignIn();
                return;
            }
            signedIn(*held);
            return;
        }
        signIn();
    });
}

DeviceAsker* KvmdDevice::lineForASignIn()
{
    auto* line =
        new DeviceAsker(DeviceAsker::Where{m_where.address, m_where.knownByCertificate, m_where.certificate},
                        DeviceAsker::Times{m_pace.connectWithinMs, m_pace.quietMs, m_pace.transferMs}, "auth_token"_ba,
                        this); // NOLINT(cppcoreguidelines-owning-memory): this driver's, or the program's (~KvmdDevice)
    if (m_where.address.scheme() == u"http"_s) {
        line->keepToOneConnection();
    }
    // (Held as its own line is: Where::at, T30.)
    if (!m_where.at.isNull()) {
        static_cast<void>(line->onlyTo(m_where.at));
    }
    connect(line, &DeviceAsker::showedItsCertificate, this, &KvmdDevice::showed);
    return line;
}

KvmdDevice::Ask::Line KvmdDevice::lineOfItsOwn()
{
    DeviceAsker* const line = lineForASignIn();
    line->keepToOneConnection();
    // (This driver's child: it goes with it, whoever holds it still. And never from inside an answer of its own.)
    return {line, [its = QPointer(line)](DeviceAsker* /*gone or not*/) {
                if (its != nullptr) {
                    its->deleteLater();
                }
            }};
}

void KvmdDevice::signIn()
{
    m_signingIn = true;
    Ask login;
    login.method = "POST"_ba;
    login.path = u"/api/auth/login"_s;
    // (Its body is made as it goes, in sendSignIn: nothing of the password waits in the lambdas below.)
    login.bodyIs = "application/x-www-form-urlencoded"_ba;
    // (It may have gone out, and been counted by the KVM, before Qt says it went: never "not there" on a guess.)
    login.doesSomething = true;
    // Its answer is waited for longer than any other's: some KVMs hold a no back on purpose, and a no
    // that came after the usual wait was heard as none, and the password went out again at the next
    // look (the web's SIGN_IN_PATIENCE).
    login.quietMs = m_pace.quietMs * 5 / 2;
    // (And where its answer says to go: cameOf.)
    login.headersAsSent.append("location"_ba);
    // A password goes only on a line shown to be up (DeviceAsker::whenUp): where nothing of the KVM's was heard just
    // now, whether it signs this program in is asked first with nothing to sign in with, under the guess that tells
    // a KVM that is not there. Nothing is counted or sent where that is not answered. Both go on a line made for this
    // sign-in, held to what the KVM is known by, which outlives this driver while the sign-in is out (~KvmdDevice): to
    // hear what it comes to, or to say that it never went.
    Ask up;
    up.path = u"/api/auth/check"_s;
    // (And where it says to go: a plain address that sends everybody on to HTTPS is said before the password goes the
    // plain way to be sent on, as the web asks its API with no credentials first, sent_on_to_https of web 0.3.2.)
    up.headersAsSent.append("location"_ba);
    // Over plain HTTP, where nothing shows who answers, that question is asked before every sign-in, however lately the
    // KVM was heard, and the password goes only where kvmd answers it (notKvmd), on the very line that answer came on,
    // or nowhere: as a controller's root and password go (DeviceAsker::keepToOneConnection). The second security review
    // of 0.3.0, 2-C2: it went, at each later sign-in of a run, to whatever answered there.
    const bool plain = m_where.address.scheme() == u"http"_s;
    up.beforeAPassword = plain;
    login.onItsLine = plain;
    DeviceAsker* line = lineForASignIn();
    const auto then = [this, line, login](const std::optional<base::Error>& down, bool heard) {
        heardOn(*line, heard);
        if (down && down->code == "https_only") {
            // Nothing was sent, and nothing is asked again at every look: held as a session refused is (withToken).
            line->deleteLater();
            answered();
            m_sentOnToHttps = true;
            m_signInError = *down;
            m_signInRetryAt = now() + m_pace.signInRetryMs;
            signedIn(*m_signInError);
            return;
        }
        if (down) {
            line->deleteLater();
            signedIn(failed(*down, false));
            return;
        }
        sendSignIn(line, login);
    };
    // (Over HTTPS, heard just now, on this driver's own line or a sign-in's, the KVM is there: as before, nothing is
    // asked first. But not where what it said last was that its plain address sends everybody on to HTTPS.)
    if (!plain && heardJustNow() && !m_sentOnToHttps) {
        later([then] { then(std::nullopt, true); });
        return;
    }
    // (As DeviceAsker::whenUp asks it, on a line that heard nothing yet, and its answer read.)
    line->send(up, {}, [this, then, plain](const base::Result<DeviceAsker::Reply>& reply) {
        if (!reply) {
            then(reply.error(), false);
            return;
        }
        std::optional<base::Error> down =
            sentOn(reply.value().status, reply.value().headersAsSent.value("location"_ba));
        if (!down && plain) {
            down = notKvmd(reply.value().status, reply.value().body);
        }
        then(down, true);
    });
}

void KvmdDevice::sendSignIn(DeviceAsker* line, const Ask& login)
{
    // Looked at again just before it is counted: the question asked first is a round trip, and another driver of this
    // KVM (the wall's, a box's) may have sent the same password meanwhile, and heard a no, or have it out still.
    if (std::optional<base::Error> held = heldSignIn()) {
        line->deleteLater();
        if (mayWaitForTheOther()) {
            afterTheOtherSignIn();
            return;
        }
        signedIn(*held);
        return;
    }
    // Counted as it goes out (SignInPacing::sent): a driver let go of while it is out leaves its mark, until what it
    // came to is heard on its line (cameOf).
    auto out = std::make_shared<SignInOut>();
    out->driver = this;
    out->line = line;
    out->pacing = m_pace.pacing;
    out->mark = offered();
    out->steps = steps();
    out->address = m_where.address;
    out->sent = pacing().sent(out->mark, out->steps);
    m_signInOut = out;
    // Made once, of the password as it is held, as it goes: nothing of it in a text made on the way (F5), and no copy
    // of it held but by what goes, which writes it over once its answer came (DeviceAsker; from the merged review, 3).
    // This one is written over here where nothing went.
    Ask sent = login;
    sent.body = secretForm({{"user", m_where.user}, {"passwd", m_password.view()}});
    const WipedOnLeaving overTheBody(sent.body);
    sent.wantedBy = this; // (let go of before it went: never sent)
    line->send(sent, {}, [out](const base::Result<DeviceAsker::Reply>& reply) {
        if (out->line != nullptr) {
            out->line->deleteLater();
        }
        const SignInCame came = cameOf(*out, reply);
        if (KvmdDevice* driver = out->driver) {
            if (out->line != nullptr) {
                driver->heardOn(*out->line, came.heard);
            }
            driver->m_signInOut.reset();
            driver->signInCame(came);
        }
    });
}

bool KvmdDevice::heardJustNow() const
{
    return m_asker.heardWithin(m_pace.connectWithinMs) ||
           (m_signInLineHeardAt >= 0 && now() - m_signInLineHeardAt <= m_pace.connectWithinMs);
}

void KvmdDevice::heardOn(const DeviceAsker& line, bool heard)
{
    heardOn(line.shownCertificate(), heard);
}

void KvmdDevice::heardOn(const QByteArray& shown, bool heard)
{
    if (heard) {
        m_signInLineHeardAt = now();
    }
    if (!shown.isEmpty()) {
        m_signInLineShowed = shown; // (as this driver's own line keeps what it was shown)
    }
}

std::shared_ptr<KvmdKeysLine> KvmdDevice::keysLine()
{
    const bool http = m_where.address.scheme() == u"http"_s;
    QThread* const thread =
        lines::aThreadOfItsOwn(u"qKVM keys line"_s, u"keys "_s + m_where.address.host() + u':' +
                                                        QString::number(m_where.address.port(http ? 80 : 443)));
    if (thread == nullptr) {
        return nullptr; // (no application, or one that is ending: line_threads.h)
    }
    auto line = std::make_shared<KvmdKeysLine>();
    line->driver = this;
    line->thread = thread;
    auto* home = new QObject; // NOLINT(cppcoreguidelines-owning-memory): ends on its thread, let go of (letGoOf)
    // (Its thread ends with it, the asker gone before it: nothing of that thread's is left behind.)
    QObject::connect(home, &QObject::destroyed, [thread] { thread->quit(); });
    home->moveToThread(thread);
    line->home = home;
    const DeviceAsker::Where where{m_where.address, m_where.knownByCertificate, m_where.certificate};
    const DeviceAsker::Times times{std::min(m_pace.connectWithinMs, m_pace.inputReadWithinMs), m_pace.quietMs,
                                   m_pace.transferMs};
    QMetaObject::invokeMethod(
        home,
        [line, where, times, http] {
            // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): its home's, which goes with it
            auto* asker = new DeviceAsker(where, times, "auth_token"_ba, line->home);
            if (http) {
                asker->keepToOneConnection();
            }
            line->asker = asker;
            const QMutexLocker locked(&line->mutex);
            if (line->driver != nullptr) {
                QObject::connect(asker, &DeviceAsker::showedItsCertificate, line->driver, &KvmdDevice::showed);
            }
        },
        Qt::QueuedConnection);
    m_keysLines.append(line);
    return line;
}

void KvmdDevice::askOnKeysLine(const std::shared_ptr<KvmdKeysLine>& line, const Ask& question, const QByteArray& token,
                               KeysHeard heard)
{
    line->heard = std::move(heard);
    QMetaObject::invokeMethod(
        line->home,
        [line, question, token] {
            {
                // (Its driver gone meanwhile: nothing more is asked on it.)
                const QMutexLocker locked(&line->mutex);
                if (line->driver == nullptr) {
                    return;
                }
            }
            line->asker->send(question, token, [line](base::Result<DeviceAsker::Reply> said) {
                // Taken up on this thread, which does nothing else: as it came.
                const QDeadlineTimer came = QDeadlineTimer::current(Qt::PreciseTimer);
                QByteArray shown = line->asker->shownCertificate();
                const QMutexLocker locked(&line->mutex);
                if (line->driver != nullptr) {
                    QMetaObject::invokeMethod(
                        line->driver,
                        [line, said = std::move(said), came, shown = std::move(shown)]() mutable {
                            if (const KeysHeard heard = std::exchange(line->heard, {})) {
                                heard(std::move(said), came, shown);
                            }
                        },
                        Qt::QueuedConnection);
                }
            });
        },
        Qt::QueuedConnection);
}

void KvmdDevice::letGoOf(const std::shared_ptr<KvmdKeysLine>& line)
{
    m_keysLines.removeOne(line);
    // (Whoever was to be told goes here, on this thread, whatever of the line goes later on its own.)
    line->heard = {};
    if (std::exchange(line->letGo, true)) {
        return;
    }
    QObject* const home = line->home;
    // (Its end posted under the lock its thread takes as it ends: line_threads.h.)
    lines::letGo(line->thread, [home] { home->deleteLater(); });
}

KvmdDevice::SignInCame KvmdDevice::cameOf(const SignInOut& out, const base::Result<DeviceAsker::Reply>& reply)
{
    // Told to the pacing, which outlives drivers: by the driver, or where it was let go of meanwhile, by its line
    // alone.
    SignInPacing& pacing = out.pacing ? *out.pacing : SignInPacing::program();
    SignInCame came;
    if (!reply) {
        // Where it went out and nothing answered it ("timeout", "dropped"), it is held back as one that came to neither
        // yes nor no; where nothing reached the KVM, or what answered is not the KVM (its certificate), nothing is kept
        // of it: the KVM is away, or not the one, and is asked again as such (the web's rule, `_came_to_nothing`).
        came.why = reply.error();
        if (reply.error().code == "timeout" || reply.error().code == "dropped") {
            pacing.unanswered(out.mark, out.steps, out.sent);
            came.kind = SignInCame::Kind::Neither;
        } else {
            pacing.putBack(out.mark, out.sent);
        }
        return came;
    }
    came.heard = true;
    const int status = reply.value().status;
    if (const std::optional<QUrl> to =
            kvm::httpsInstead(out.address, status, reply.value().headersAsSent.value("location"_ba))) {
        // Its plain address sends everybody on to HTTPS at the same host. Not followed: said, with that address, and
        // held back as a sign-in that was neither yes nor no, so that the password does not go out the plain way at
        // every look (the web's login, 0.3.2).
        pacing.unanswered(out.mark, out.steps, out.sent);
        came.kind = SignInCame::Kind::Neither;
        came.why = kvm::httpsOnly(*to);
        return came;
    }
    if (status == 401 || status == 403) {
        // Every look ends up here: a password the KVM has refused is not hammered at it, and is offered again later
        // each time it is refused once more (SignInPacing).
        pacing.saidNo(out.mark, out.steps);
        came.kind = SignInCame::Kind::Refused;
        return came;
    }
    came.token = status == 200 ? kvmd::tokenFrom(reply.value().body, reply.value().cookies) : QByteArray();
    if (came.token.isEmpty()) {
        // Whatever is at that address did not sign this program in, and not because of the password. Nor is the
        // password sent to it again and again meanwhile (the web's `_neither_yes_nor_no`).
        pacing.unanswered(out.mark, out.steps, out.sent);
        came.kind = SignInCame::Kind::Neither;
        came.why =
            base::Error{"bad_response", status != 200 ? u"Login failed (HTTP %1)"_s.arg(status).toStdString()
                                                      : "Login succeeded but the device returned no session token"};
        return came;
    }
    pacing.accepted(out.mark);
    came.kind = SignInCame::Kind::In;
    return came;
}

void KvmdDevice::signInCame(const SignInCame& came)
{
    if (came.heard) {
        answered();
    }
    const SignInPacing::Mark mark = offered();
    switch (came.kind) {
    case SignInCame::Kind::NotSent:
        if (came.why.code == DeviceAsker::lineMadeAnewCode) {
            // (Over plain HTTP its question's line was gone: not sent, signIn. Said as a controller's.)
            signedIn(base::Error{"no_sign_in", "The KVM closes the connection after every answer, so its password "
                                               "cannot go on the connection it was asked on: qKVM does not send it. It "
                                               "is asked again at the next look."});
            return;
        }
        signedIn(failed(came.why, false));
        return;
    case SignInCame::Kind::Neither:
        // (The web's `_held_back`.) Not sent again at every look, and said as what stands from now on: whether the KVM
        // is there is asked apart (stillThere), and a question that waited for this sign-in was never sent, which "no
        // answer" would say may have been done.
        m_sentOnToHttps = m_sentOnToHttps || came.why.code == "https_only";
        m_signInError = came.why.code == "https_only" ? came.why
                        : pacing().times(mark) > 0    ? passwordRefused()
                                                      : notSigningIn(came.why.message);
        m_heldAs = pacing().standing(mark);
        m_signInRetryAt = 0;
        signedIn(*m_signInError);
        return;
    case SignInCame::Kind::Refused:
        m_signInError = passwordRefused();
        m_heldAs = pacing().standing(mark);
        m_signInRetryAt = 0;
        signedIn(*m_signInError);
        return;
    case SignInCame::Kind::In:
        break;
    }
    m_signInError.reset();
    m_heldAs.reset();
    m_sentOnToHttps = false; // (kvmd itself signed it in there)
    m_token = came.token;
    // (The first pass after a line's refusal had the one before forgotten: passWasRefused. And what was noted of a pass
    // before this one is not kept beyond it.)
    m_givenAfterALinesRefusal = std::exchange(m_lineHadThePassForgotten, false) ? came.token : QByteArray();
    if (m_lineRefusedUnder != came.token) {
        m_lineRefusedUnder.clear();
    }
    const QPointer<KvmdDevice> self(this);
    signedIn(came.token);
    // (After whoever waited for the pass has it: what they do with it may end this.)
    if (self != nullptr) {
        emit passGiven();
    }
}

void KvmdDevice::signedIn(const base::Result<QByteArray>& token)
{
    m_signingIn = false;
    const auto waiting = std::exchange(m_waitingForToken, {});
    for (const auto& done : waiting) {
        done(token);
    }
}

void KvmdDevice::answered()
{
    m_failures = 0;
    m_downError.reset();
    m_lastOkAt = QDateTime::currentSecsSinceEpoch();
    m_heardAt = now();
}

base::Error KvmdDevice::failed(const base::Error& error, bool inPassing)
{
    if (meansAway(error.code)) {
        m_inPassing = inPassing;
        if (!m_downError || now() >= m_downUntil) {
            // Questions that were out together fail together: one failed attempt, not several.
            ++m_failures;
            const qint64 hold = qint64{m_pace.holdMs} << std::min(m_failures - 1, 10);
            m_downUntil = now() + std::min<qint64>(m_pace.longestHoldMs, hold);
        }
        m_downError = error;
    }
    return error;
}

std::optional<base::Error> KvmdDevice::heldBack() const
{
    if (m_downError && now() < m_downUntil) {
        return m_downError;
    }
    return std::nullopt;
}

void KvmdDevice::identify(std::function<void(base::Result<Identity>)> done)
{
    if (m_where.twoFactor && !m_password.isEmpty() && session().isEmpty()) {
        // A person is about to be asked for a code: not for a KVM that is refused (its certificate was withdrawn, or is
        // another), or that is not there. Asked with no password and no session.
        stillThere([this, done = std::move(done)](const std::optional<base::Error>& gone) {
            later([done, why = gone.value_or(codeNeeded())] { done(why); });
        });
        return;
    }
    Ask check;
    check.path = u"/api/auth/check"_s;
    check.urgent = true;
    ask(check, [this, done = std::move(done)](const base::Result<QJsonObject>& in) mutable {
        if (!in) {
            done(in.error());
            return;
        }
        // What only one maker's KVMs answer: one that does not is still the KVM.
        Ask version;
        version.path = u"/api/upgrade/version"_s;
        version.urgent = true;
        request(version, [this, done = std::move(done)](const base::Result<Reply>& reply) mutable {
            const base::Result<std::optional<QJsonObject>> said = familyFrom(reply);
            if (!said) {
                done(said.error());
                return;
            }
            const kvmd::About about = said.value() ? kvmd::aboutFrom(*said.value()) : kvmd::About{};
            Ask name;
            name.path = u"/api/system/get_hostname"_s;
            name.urgent = true;
            ask(name, [about, done = std::move(done)](const base::Result<QJsonObject>& named) {
                if (!named && named.error().code != "bad_response") {
                    done(named.error());
                    return;
                }
                done(Identity{about.model, about.version, named ? kvmd::hostnameFrom(named.value()) : QString()});
            });
        });
    });
}

Status KvmdDevice::status() const
{
    Status status = m_status.value_or(Status{});
    if (m_lastOkAt) {
        const qint64 ago = std::clamp<qint64>(QDateTime::currentSecsSinceEpoch() - *m_lastOkAt, 0, 2'000'000'000);
        status.lastSeenSecondsAgo = static_cast<int>(ago);
    }
    // (As the KVM said last on a line to its events, whichever driver of it heard it.)
    status.fingerbot = fingerbotNow();
    // (Also while its switch does not say which is on screen, or did not answer: its keys name none then.)
    status.severalInputs = severalShown();
    // (Another computer came onto its screen, and no look since has said its video: the card says nothing of its power
    // being off. The third re-check of the outside review of 0.2.1, t2.1.)
    status.videoUnsure = m_videoUnknownFrom.has_value();
    // What is in its drive, and whether it has one, as it was last said (kvmd_media.cpp): of a KVM that answered.
    if (m_status && m_status->errorCode.isEmpty() && m_msd) {
        status.media = kvmd::mountedOf(*m_msd, kvmd::MediaNotes::program(), mediaKey());
        status.offersMedia = mediaOffer().has_value();
    }
    return status;
}

bool KvmdDevice::isStale() const
{
    return !m_status || now() - m_statusAt > m_pace.freshMs;
}

void KvmdDevice::look()
{
    if (m_looking) {
        return;
    }
    m_looking = true;
    ++m_look;
    m_lookOrder = ++m_signalReads;
    m_boardWordsAtLook = m_boardWords;
    Ask streamer;
    streamer.path = u"/api/streamer"_s;
    ask(streamer, [this](const base::Result<QJsonObject>& said) {
        if (said) {
            lookFurther(said.value());
            return;
        }
        const base::Error& why = said.error();
        if (why.code == "auth_failed" || why.code == "no_sign_in" || why.code == "https_only" ||
            why.code == "code_needed") {
            // Nothing was asked that needs a sign-in, and so nothing said whether the KVM is there. (Not
            // where no password is saved, as the web does: a KVM of this wall that has none hears
            // nothing at all, withoutAPasswordNothingIsSent.)
            stillThere([this, held = why](const std::optional<base::Error>& gone) { lookFailed(gone.value_or(held)); });
            return;
        }
        lookFailed(why);
    });
}

void KvmdDevice::lookFailed(const base::Error& why)
{
    Status status;
    if (why.code == "auth_failed" || why.code == "no_password" || why.code == "code_needed") {
        status.state = u"auth"_s;
    } else if (why.code == "no_sign_in" || why.code == "https_only" || why.code == "not_a_kvm" ||
               why.code == "cert_mismatch" || why.code == "cert_invalid" || why.code == tlsDamaged) {
        // (Something for whoever sits here to look at, and not a KVM that is away: one that is there
        // and does not sign this program in is not "offline", which an alert tells as gone.)
        status.state = u"error"_s;
    } else {
        status.state = u"offline"_s;
    }
    status.errorCode = QString::fromStdString(why.code);
    status.errorMessage = QString::fromStdString(why.message);
    lookOver(std::move(status));
}

void KvmdDevice::stillThere(std::function<void(std::optional<base::Error>)> then)
{
    // (The web's `_gone_meanwhile`.) While a refused password waits to be offered again, up to an
    // hour, nothing that needs a sign-in is asked, and so nothing said that the KVM went away: its
    // card went on saying that the sign-in failed. This asks what anybody may ask, with no password
    // and no session; what it answers does not matter, only that it does. Not at every look: one
    // that answered of late (with the no, for one) is there. (But where a certificate was found withdrawn since, it is
    // asked at once: it may be this KVM's, and nobody is to be asked for a code for it then.)
    if (!m_toBeAskedAnew && m_heardAt >= 0 && now() - m_heardAt < m_pace.stillThereEveryMs) {
        then(std::nullopt);
        return;
    }
    if (std::optional<base::Error> away = heldBack()) {
        then(std::move(away));
        return;
    }
    Ask check;
    check.path = u"/api/auth/check"_s;
    send(check, {}, [this, then = std::move(then)](const base::Result<Reply>& reply) {
        // (Nor is anybody to be asked for a code where nothing goes out of this program at all: its TLS is not Windows'
        // own. The merged review of 0.6.0, a-3: a card without a session said that it needed one.)
        if (!reply && (meansAway(reply.error().code) || reply.error().code == tlsDamaged)) {
            then(failed(reply.error(), false));
            return;
        }
        if (reply) {
            m_toBeAskedAnew = false;
            answered();
            // (A redirect heard here is heard as one a question with a pass heard: the next sign-in asks first with no
            // password, however lately this answer came. Round 2 of the merged review of 0.2.0, L1.)
            if (std::optional<base::Error> onto = sentOn(reply.value().status, reply.value().location)) {
                m_sentOnToHttps = true;
                if (m_where.twoFactor) {
                    // (Nothing is asked of it after this that would say so.)
                    sentOnUnder({}, *onto);
                    then(std::move(onto));
                    return;
                }
            }
        }
        then(std::nullopt);
    });
}

void KvmdDevice::lookFurther(const QJsonObject& streamer)
{
    // The KVM is there: it has just answered. Whether each of these details comes changes what a
    // card can tell, and not whether the KVM counts as away, which would take its picture away.
    struct Gathered {
        kvmd::Looked looked;
        quint64 switchRead = 0; // the number of its read of the switch (m_switchAsked), or of the last asked before it
        // It reads its switch itself (or is told what the read beside it said): else it has no word of its switch to
        // bring, and what was shown of it stands.
        bool ownRead = false;
    };
    auto gathered = std::make_shared<Gathered>();
    m_lookPartsOut = 0;
    gathered->looked.streamer = streamer;
    gathered->looked.about = m_about;
    gathered->looked.isStock = m_glinet == std::optional<bool>(false);
    gathered->switchRead = m_switchAsked;
    const auto came = [this, gathered] {
        if (--m_lookPartsOut > 0) {
            return;
        }
        // A read of its switch asked after this look's is shown already (one right before keys): what it said stands,
        // and this look is no fresh word of it (the outside review of 0.2.1, 2.10).
        const bool newerRead = m_switchShownBy > gathered->switchRead;
        // A look that asked its switch nothing has no word of it: where a read shown by now says several inputs (one
        // right before keys, asked before this look began and answered while it was under way, has the same number as
        // the look's copy of the last asked), the look puts nothing of its own in its place (the second re-check of the
        // outside review of 0.2.1, r2.10).
        if (newerRead || (!gathered->ownRead && m_switchShown)) {
            gathered->looked.ports = m_switchShown;
        } else {
            m_switchShownBy = gathered->switchRead;
            m_switchShown = gathered->looked.ports;
        }
        m_sourceWidth = kvmd::sourceWidthFrom(gathered->looked.streamer);
        Status status = kvmd::statusFrom(gathered->looked);
        if (gathered->looked.ports && m_portSeen != std::optional<int>(gathered->looked.ports->shown)) {
            // Another computer is on its screen than this driver knew of: somebody pressed the
            // button on the KVM. A KVM with several goes on saying "no keyboard" after that until
            // a key has been sent: that is not knowing, and is told as not knowing, not as a cable
            // that is out. And what was seen of its screen was the other computer's. (The first look of all finds
            // which one is there, and it is no change; but what was seen of its screen before, a picture asked
            // for among it, was seen with no word of which computer was on it, and is let go of the same: the
            // seventh re-check of the outside review of 0.2.1, u2.7.)
            m_usbUnsure = m_portSeen.has_value();
            forgetWhatWasSeen();
            m_portSeen = gathered->looked.ports->shown;
        }
        if (gathered->looked.ports) {
            noteTheNameOfTheInputOnScreen(*gathered->looked.ports);
        }
        if (gathered->looked.hid) {
            // (Only a plain yes or no says how the mouse is set.)
            const QJsonValue absolute = gathered->looked.hid->value("mouse"_L1).toObject().value("absolute"_L1);
            m_mouseAbsolute = absolute.isBool() ? std::optional<bool>(absolute.toBool()) : std::nullopt;
        }
        if (status.keyboard == std::optional<bool>(true)) {
            m_usbUnsure = false;
        } else if (m_usbUnsure) {
            status.keyboard.reset();
        }
        // What this look's streamer said was said, perhaps, of the computer that was on screen before: where another
        // came onto it after this look began (this look found it, or a read of the switch shown meanwhile did), the
        // look's word of the picture is no word of this one, and the card does not show it under this one's port (the
        // fifth re-check of the outside review of 0.2.1, u2.7: the signal and the size of the one before came back
        // with this look, and were taken as fresh). So is the word of a look that began where no read of the switch had
        // said which computer is on screen, once one has (the sixth re-check of u2.7: the first look of a driver, also
        // the first after a replacement, could show the signal and the size of the computer before under the next
        // one's input): the first sight of the input on screen lets go of what was seen as a change does
        // (forgetWhatWasSeen), and that has noted the video as not said, which the card does not call "no picture":
        // it does not say Power off, and a short press is refused where the board says off, until a look that began
        // after has said the video. It is looked at again when next asked (lookOver).
        const bool videoForgotten = m_videoUnknownFrom && m_look < *m_videoUnknownFrom;
        if (videoForgotten) {
            forgetTheVideoOf(status);
        }
        seeTheLight(gathered->looked.atx, status);
        keepTheBoard(status);
        lookOver(std::move(status), newerRead, videoForgotten);
    };
    const auto detail = [this, gathered, came](const QString& path, std::optional<QJsonObject> kvmd::Looked::* into) {
        ++m_lookPartsOut;
        Ask one;
        one.path = path;
        one.vital = false;
        ask(one, [gathered, came, into](const base::Result<QJsonObject>& said) {
            if (said) {
                gathered->looked.*into = said.value();
            }
            came();
        });
    };
    ++m_lookPartsOut; // held until every question is out, so that none of them ends the look alone
    detail(u"/api/info"_s, &kvmd::Looked::info);
    detail(u"/api/hid"_s, &kvmd::Looked::hid);
    // The board as its line for events said it last, where that says the board is there; asked otherwise (a
    // Comet's line says "no board" too while the board answers somebody else's questions, which says nothing of it).
    if (const std::optional<QJsonObject> heard = boardOnTheLine(); heard && kvmd::boardIsThere(*heard)) {
        gathered->looked.atx = *heard;
    } else {
        detail(u"/api/atx"_s, &kvmd::Looked::atx);
    }
    const qint64 aboutMs = m_aboutUnsaid ? std::min(m_pace.aboutAgainMs, m_pace.aboutFreshMs) : m_pace.aboutFreshMs;
    if (!m_aboutAt || now() - *m_aboutAt > aboutMs) {
        ++m_lookPartsOut;
        Ask version;
        version.path = u"/api/upgrade/version"_s;
        version.vital = false;
        request(version, [this, gathered, came](const base::Result<Reply>& reply) {
            // (A KVM of the maker that has no such thing says so every time: asked rarely, too.)
            if (const base::Result<std::optional<QJsonObject>> said = familyFrom(reply)) {
                m_aboutUnsaid = !said.value() && m_glinet != std::optional<bool>(false);
                if (!m_aboutUnsaid) {
                    m_about = said.value() ? kvmd::aboutFrom(*said.value()) : kvmd::About{};
                }
                m_aboutAt = now();
                gathered->looked.about = m_about;
                gathered->looked.isStock = m_glinet == std::optional<bool>(false);
            }
            came();
        });
    }
    // Its switch: rarely once kvmd has said it has none, but at every look of a KVM that has shown several inputs (one
    // answer that was no word of kvmd's, a 502 while it restarts, left it without the input on screen, and so without
    // keys, for ten minutes: the web's _read_ports), and of one let go of lately (LET_GO_WATCHED).
    if (watchesTheSwitch() && m_besideReadOut) {
        // A read of it beside this look is out already (lookAtItsInput asked it while this look waited for its
        // streamer): one at a time, so this look is told what that one says, as it comes in (the second re-check of
        // the outside review of 0.2.1, r2.4: a second read went out beside it, and both were shown).
        ++m_lookPartsOut;
        gathered->ownRead = true;
        m_besideJoined.push_back([gathered, came](quint64 read, const std::optional<kvmd::Ports>& ports) {
            gathered->switchRead = read;
            gathered->looked.ports = ports;
            came();
        });
    } else if (watchesTheSwitch()) {
        ++m_lookPartsOut;
        gathered->ownRead = true;
        Ask ports;
        ports.path = u"/api/switch"_s;
        ports.vital = false;
        gathered->switchRead = ++m_switchAsked;
        ++m_switchReadsOut;
        request(ports, [this, gathered, came](const base::Result<Reply>& reply) {
            --m_switchReadsOut;
            const std::optional<kvmd::SwitchSaid> said =
                reply ? kvmd::switchSaid(reply.value().status, reply.value().body) : std::nullopt;
            gathered->looked.ports = said && !said->none ? kvmd::portsFrom(said->state) : std::nullopt;
            heardTheSwitch(said);
            // Shown as it comes, and not only once every other part of the look is in (the outside re-check of 0.2.1,
            // n2.3: a slow /api/info held it, and keys held for the input shown before with it).
            switchReadIn(gathered->switchRead, gathered->looked.ports);
            came();
        });
    }
    // Its drive (what is mounted, and whether it has one), where its line has not said it of late and it was not asked
    // within Pace::msdEveryMs; one that did not answer is asked again after that pause, not at every look. Asked beside
    // the look, last, and not waited for: a GL.iNet KVM looks at its storage's partitions for every such answer, and
    // the card is told when what it says of the drive changes (driveSaid).
    if (!m_askingTheDrive && driveIsDue()) {
        m_askingTheDrive = true;
        askTheDrive(false, false, [this](const base::Result<QJsonObject>& said) {
            m_askingTheDrive = false;
            if (!said) {
                m_msdAt = now();
            }
        });
    }
    came();
}

base::Result<std::optional<QJsonObject>> KvmdDevice::familyFrom(const base::Result<Reply>& reply)
{
    if (!reply) {
        return reply.error();
    }
    // Stock kvmd has none of GL.iNet's routes, and says so before it asks who asks (kvmd 4.226). One known for
    // GL.iNet's that says so is one still for a while (Pace::glinetHeldMs): taken for a PiKVM at the first, a Comet
    // whose program was starting was told of a PiKVM's holes, and to update as one, for ten minutes.
    if (reply.value().status == 404) {
        if (m_glinet == std::optional<bool>(true)) {
            m_glinetGoneAt = m_glinetGoneAt.value_or(now());
            if (now() - *m_glinetGoneAt < m_pace.glinetHeldMs) {
                return std::optional<QJsonObject>();
            }
        }
        m_glinet = false;
        return std::optional<QJsonObject>();
    }
    // Anything else that is not GL.iNet's answer says neither (an error of the moment, an answer of another kind):
    // what was known stays as it was.
    if (reply.value().status != 200) {
        return std::optional<QJsonObject>();
    }
    const base::Result<QJsonObject> said = kvmd::resultFrom(reply.value().body);
    if (!said) {
        return std::optional<QJsonObject>();
    }
    m_glinet = true;
    m_glinetGoneAt.reset();
    return std::optional<QJsonObject>(said.value());
}

void KvmdDevice::keepTheBoard(Status& status)
{
    // (The web's BOARD_KEPT and POWER_KEPT.) Only an answer in which the board says it is there says what it says of
    // the computer (kvmd::statusFrom). One that says it is not, or did not come, from a KVM whose board was there a
    // moment ago leaves the power buttons where they are, and what the board said last of the computer for a while: a
    // Comet's board says "none" and "off" to whoever asks while it answers somebody else (two askers at once on a real
    // one: one answer in five), and the card's buttons went with each such answer.
    if (status.powerIsKnown) {
        m_boardAt = now();
        m_boardPower = status.power;
        return;
    }
    if (m_boardAt && now() - *m_boardAt < m_pace.boardKeptMs) {
        status.powerIsKnown = true;
        status.power = now() - *m_boardAt < m_pace.powerKeptMs ? m_boardPower : std::nullopt;
    }
}

void KvmdDevice::keepWith(std::shared_ptr<KvmdKept> kept)
{
    // (No detaching by a null: that is retire, which tells the next driver what it must be told.)
    if (!kept || m_retired) {
        return;
    }
    m_kept = std::move(kept);
    m_kept->currentKey = keptKey();
    if (!m_kept->shownSeveralBy.isEmpty() && m_kept->shownSeveralBy == keptKey()) {
        m_shownSeveral = true;
        // kvmd's word that it has no switch, as the one before watched it, goes on (the outside review of 0.2.1): the
        // time watched, also in runs before; and the stretch under way, by the drivers' own clock, in this run alone.
        // (Its next read goes on with that stretch where it comes within the gap of its last: heardTheSwitch.)
        m_noSwitchWatched = std::max<qint64>(0, m_kept->noSwitchWatched);
        if (const std::optional<KvmdKept::Stretch>& stretch = m_kept->noSwitchStretch) {
            m_noSwitchSince = nowOf(stretch->since);
            m_noSwitchHeardAt = nowOf(stretch->heard);
        }
        // And which of its inputs is on screen is not known yet: its video is not known either, as at a first sight of
        // the input (forgetWhatWasSeen), so that a board's "off" is no witness of the power until a look that began
        // where the input on screen was known has said the video (lookOver). At a start the wall hands this alone, and
        // a first look whose read of the switch fails gives no first sight (the outside review of 0.3.0, part B, z2.2:
        // that look's "no picture", of any of its computers, let a short press through).
        if (!m_portSeen) {
            m_videoUnknownFrom = m_look + 1;
            m_looksNamingNoInput = 0;
        }
    }
    // (Let go of lately by one before it: watched for the rest of that while.)
    if (!m_kept->letGoBy.isEmpty() && m_kept->letGoBy == keptKey() && m_kept->letGoAt) {
        m_letGoAt = nowOf(*m_kept->letGoAt);
    }
    // Its video not said since another computer came onto its screen, by the driver before it of the same KVM: the
    // first look of this one that says whether there is a picture says it (forgetWhatWasSeen), and until then a
    // board's "off" is no witness of the power. One left of another KVM is of no use here, and goes.
    if (!m_kept->videoUnknownBy.isEmpty() && m_kept->videoUnknownBy == keptKey()) {
        m_videoUnknownFrom = m_look + 1;
        m_looksNamingNoInput = 0;
    } else {
        m_kept->videoUnknownBy.clear();
    }
    // (And that its power light is not wired to its board, as the one before found it: seeTheLight.)
    if (!m_kept->lightNotWiredBy.isEmpty() && m_kept->lightNotWiredBy == keptKey()) {
        m_light.foundNotWired();
    } else {
        m_kept->lightNotWiredBy.clear();
    }
}

void KvmdDevice::retire()
{
    if (m_retired) {
        return;
    }
    m_retired = true;
    m_severalTo = m_kept;
    m_kept.reset();
}

bool KvmdDevice::severalShown() const
{
    return m_shownSeveral || (m_kept && !m_kept->shownSeveralBy.isEmpty() && m_kept->shownSeveralBy == keptKey());
}

qint64 KvmdDevice::sharedNow() const
{
    if (m_pace.clockBy) {
        return m_pace.clockBy();
    }
    QElapsedTimer steady;
    steady.start();
    return steady.msecsSinceReference();
}

void KvmdDevice::keepTheNoSwitch()
{
    if (!m_kept || !severalShown() || m_kept->shownSeveralBy != keptKey()) {
        return;
    }
    std::optional<KvmdKept::Stretch> stretch;
    if (m_noSwitchSince) {
        const qint64 shared = sharedNow();
        stretch = KvmdKept::Stretch{shared - (now() - *m_noSwitchSince), shared - (now() - m_noSwitchHeardAt)};
    }
    m_kept->noSwitchWatched = m_noSwitchWatched;
    m_kept->noSwitchStretch = stretch;
    if (m_kept->changed) {
        m_kept->changed(*m_kept);
    }
}

bool KvmdDevice::letGoLately() const
{
    return m_letGoAt && now() - *m_letGoAt < m_pace.letGoWatchedMs;
}

bool KvmdDevice::watchesTheSwitch() const
{
    return severalShown() || letGoLately() || !m_onePortAt || now() - *m_onePortAt > m_pace.aboutFreshMs;
}

void KvmdDevice::lookAtItsInput(int withinMs, std::function<void(bool read)> then)
{
    const bool underWay = m_looking;
    // The read of its switch that was shown last, when this was asked: what this hears as a word of the input on screen
    // is a read shown after that, and never an older one that fails late, or a look that was outdone by a read before
    // this was asked (the second re-check of the outside review of 0.2.1, r2.2: both renewed the input word).
    const quint64 shownBefore = m_switchShownBy;
    look();
    // A look begun now reads its switch itself, where it watches it; one under way since before whose read is in
    // already (or not asked yet: its state is out still), while a slow part of it holds the rest, has its switch read
    // anew beside it, one at a time.
    if (underWay && m_switchReadsOut == 0 && watchesTheSwitch()) {
        readTheSwitchBeside();
    }
    // Whichever comes first, and that one alone: a read that came in after this asking (a turn of the loop later: never
    // from inside what reads it, keys among them), the look's end with no read of its switch out, the limit (which
    // says it was not read: the input known before is no word of it, the review of the 0.2.1 re-check's fixes, M2).
    const auto over = std::make_shared<bool>(false);
    const auto heard = std::make_shared<std::array<QMetaObject::Connection, 2>>();
    const auto run = [over, heard, then = std::move(then)](bool read) {
        if (std::exchange(*over, true)) {
            return;
        }
        for (const QMetaObject::Connection& one : *heard) {
            QObject::disconnect(one);
        }
        then(read);
    };
    (*heard)[0] = connect(
        this, &KvmdDevice::switchReadCame, this,
        [this, run, shownBefore] {
            if (m_switchShownBy > shownBefore) {
                run(true);
            }
        },
        Qt::QueuedConnection);
    (*heard)[1] = connect(this, &KvmdDevice::looked, this, [this, run, shownBefore] {
        if (m_switchReadsOut == 0) {
            run(!m_lastLookOutdone || m_switchShownBy > shownBefore);
        }
    });
    QTimer::singleShot(withinMs, this, [run] { run(false); });
}

void KvmdDevice::readTheSwitchBeside()
{
    Ask ports;
    ports.path = u"/api/switch"_s;
    ports.vital = false;
    const quint64 read = ++m_switchAsked;
    ++m_switchReadsOut;
    m_besideReadOut = true;
    request(ports, [this, read](const base::Result<Reply>& reply) {
        --m_switchReadsOut;
        m_besideReadOut = false;
        const std::optional<kvmd::SwitchSaid> said =
            reply ? kvmd::switchSaid(reply.value().status, reply.value().body) : std::nullopt;
        const std::optional<kvmd::Ports> shown = said && !said->none ? kvmd::portsFrom(said->state) : std::nullopt;
        heardTheSwitch(said);
        switchReadIn(read, shown);
        // The looks that came to read the switch while this was out take what it said as their own read.
        const auto joined = std::exchange(m_besideJoined, {});
        for (const auto& one : joined) {
            one(read, shown);
        }
    });
}

void KvmdDevice::switchReadIn(quint64 read, const std::optional<kvmd::Ports>& ports)
{
    if (read < m_switchShownBy) {
        // A read asked after this one is shown already: this says nothing more of what is on screen, shown by nothing
        // and said by nothing, and is no fresh word of it to whoever waits for one (the second re-check of the outside
        // review of 0.2.1, r2.2: it was said as one, and held keyboard and mouse on the input shown before).
        return;
    }
    showTheSwitch(read, ports);
    if (!m_status) {
        // (The first look is not over: a read that was asked after its own is kept for it, as the end of that look
        // takes it, and it is no fresh word then. The outside review of 0.2.1, 2.10.)
        return;
    }
    emit statusChanged();
    emit switchReadCame();
}

void KvmdDevice::showTheSwitch(quint64 read, const std::optional<kvmd::Ports>& ports)
{
    m_switchShownBy = read;
    m_switchShown = ports;
    bool inputChanged = false;
    if (ports && m_portSeen != std::optional<int>(ports->shown)) {
        m_usbUnsure = m_portSeen.has_value();
        // (Also the first sight of which computer is on screen: nothing seen before it was seen with a word of it, the
        // seventh re-check of the outside review of 0.2.1, u2.7.)
        forgetWhatWasSeen();
        inputChanged = true;
        m_portSeen = ports->shown;
    }
    if (ports) {
        noteTheNameOfTheInputOnScreen(*ports);
    }
    if (m_status) { // (not before the first look is over: what it will show is taken from m_switchShown then)
        m_status->ports = ports ? ports->list : QList<Port>{};
        m_status->shownPort = ports ? ports->shown : -1;
        if (inputChanged) {
            // The video it said was of the computer on screen before: of this one nothing is known of it until the
            // next look, which is due at once (the second re-check of the outside review of 0.2.1, r2.10: the card
            // showed this one with the signal and the size of that one).
            forgetTheVideoOf(*m_status);
            if (m_usbUnsure) {
                m_status->keyboard.reset(); // (as a look says of it after another input came: m_usbUnsure)
            }
            m_stateSaysSignal = false;
            m_stateSaysSize = false;
            m_statusAt = now() - m_pace.freshMs - 1;
        }
    }
}

void KvmdDevice::forgetTheVideoOf(Status& status)
{
    status.signal.reset();
    status.width = 0;
    status.height = 0;
    if (status.state == "no_signal"_L1) {
        status.state = u"online"_s;
    }
}

void KvmdDevice::noteTheNameOfTheInputOnScreen(const kvmd::Ports& ports)
{
    // The input that is on screen called otherwise than this driver saw it called, with no other on screen between: the
    // KVM's page renamed it, or another computer was put on it. Of that, kvmd says no more than its name: what was
    // seen of its screen is let go of as for another input (the outside review of 0.2.1, 2.15). The first name seen of
    // an input, or the one of an input just put on screen, is no change.
    const QString name = ports.list.at(ports.shown).name;
    if (m_portNameSeen && m_portNameSeenOf == ports.shown && *m_portNameSeen != name) {
        forgetWhatWasSeen();
    }
    m_portNameSeen = name;
    m_portNameSeenOf = ports.shown;
}

void KvmdDevice::sawSeveral()
{
    m_shownSeveral = true;
    // A driver let go of sees it late: told to what is kept for the KVM, where the driver made last with it is for the
    // same KVM (its key is this one's), and so to whoever keeps it across a start; and the one that stands in its place
    // has it from then on (severalShown). Nothing else of what it finds is told (the seventh re-check of the outside
    // review of 0.2.1, x2.3: the next driver read the switch of a KVM that had restarted, which says it has none, and
    // sent unaddressed text to the computer on screen).
    if (m_retired) {
        const std::shared_ptr<KvmdKept> next = m_severalTo.lock();
        if (next && !next->currentKey.isEmpty() && next->currentKey == keptKey() && next->shownSeveralBy != keptKey()) {
            next->shownSeveralBy = keptKey();
            next->noSwitchWatched = 0;
            next->noSwitchStretch.reset();
            if (next->changed) {
                next->changed(*next);
            }
        }
        return;
    }
    // (And whoever keeps it across a start is told, where it is news: SeveralInputsSeen. With kvmd's word of no switch
    // as this driver watched it, none where it has just listed several.)
    if (m_kept && m_kept->shownSeveralBy != keptKey()) {
        m_kept->shownSeveralBy = keptKey();
        keepTheNoSwitch();
    }
}

void KvmdDevice::heardTheSwitch(const std::optional<kvmd::SwitchSaid>& said)
{
    // (The web's _saw_several and _heard_switch.)
    if (!said || !said->none) {
        // Anything but kvmd's own word that it has none ends that word, and what was watched of it, in this run and
        // the runs before (a read that did not come among it: stricter than "a switch was shown"); and a switch that
        // is there, or not found whole yet, is asked again at the next look.
        m_noSwitchSince.reset();
        m_noSwitchWatched = 0;
        if (said) {
            m_onePortAt.reset();
        }
        // Several listed: so, whether or not it says which is on screen.
        if (said && kvmd::inputsListed(said->state) >= 2) {
            sawSeveral();
        }
        keepTheNoSwitch();
        return;
    }
    // It said that it has one computer: not asked every few seconds, unless it has shown several. What it showed of
    // them is let go of once this program has watched that word for a while (ten minutes without one means it is
    // gone), counted from read to read within stretches of reads none further apart than the gap: what was not
    // watched (two reads further apart, the program shut between two runs) is neither counted nor a break, and the
    // stretches add up, in this run and across starts (keepWith; SeveralInputsSeen). But only where the stretch under
    // way has itself lasted two minutes (Pace::noSwitchStretchMs; or the whole while, where that is shorter): a switch
    // that starts, also one put back while the program was shut, says the same as none for seconds to a minute, or a
    // little longer, and then lists its inputs, which ends all of it above (the outside review of 0.2.1).
    m_onePortAt = now();
    if (!m_noSwitchSince || now() - m_noSwitchHeardAt > m_pace.noSwitchGapMs) {
        if (m_noSwitchSince) {
            m_noSwitchWatched += m_noSwitchHeardAt - *m_noSwitchSince;
        }
        m_noSwitchSince = now();
    }
    m_noSwitchHeardAt = now();
    const qint64 stretch = now() - *m_noSwitchSince;
    if (severalShown() && m_noSwitchWatched + stretch >= m_pace.noSwitchLetsGoMs &&
        stretch >= std::min(m_pace.noSwitchStretchMs, m_pace.noSwitchLetsGoMs)) {
        m_shownSeveral = false;
        // (Its switch watched at every look for a while from here: letGoLately.)
        m_letGoAt = now();
        m_noSwitchWatched = 0;
        if (m_kept && m_kept->shownSeveralBy == keptKey()) {
            m_kept->shownSeveralBy.clear();
            m_kept->noSwitchWatched = 0;
            m_kept->noSwitchStretch.reset();
            if (m_kept->changed) {
                m_kept->changed(*m_kept);
            }
        }
        if (m_kept) {
            m_kept->letGoBy = keptKey();
            m_kept->letGoAt = sharedNow();
        }
        return;
    }
    keepTheNoSwitch();
}

QByteArray KvmdDevice::keptKey() const
{
    return keyOf(m_where.keptAs, m_where.knownByCertificate, m_where.certificate);
}

QByteArray KvmdDevice::keyOf(const QString& keptAs, bool knownByCertificate, const QByteArray& certificate)
{
    if (keptAs.isEmpty()) {
        return {};
    }
    return keptAs.toUtf8() + ' ' + (knownByCertificate ? certificate.toHex() : "windows"_ba);
}

void KvmdDevice::noteThePower(Status& status)
{
    // (The web's POWER_LED_UNWIRED, web 0.3.2.) A board that says the computer is off (its light, or GLKVM's word)
    // while the computer sends a picture is no witness of the power: its card says neither on nor off then. Why, in
    // the wall's words, beside the board's word. Not on a KVM that has ever shown this driver several inputs (this
    // look's among them): its board may be wired to another computer than the one on screen, and the wires may be as
    // they should; nor after one answer of its switch that was no yes, which has it taken for a KVM of one input for a
    // while (Pace::aboutFreshMs). Its card says "Power unknown" there, without a why, while the look says its inputs,
    // and nothing of the power after such an answer. Its short press is refused all the same (noWitnessOfThePower).
    if (!status.ports.isEmpty()) {
        sawSeveral();
    }
    if (status.powerIsKnown && status.power == std::optional<bool>(false) &&
        status.signal == std::optional<bool>(true) && !severalShown()) {
        status.powerNoteCode = u"power_led_unwired"_s;
        status.powerNote = u"The KVM's board says the power light is off while the screen shows a picture: its "
                           "power-LED wires are probably not connected."_s;
    }
}

void KvmdDevice::seeTheLight(const std::optional<QJsonObject>& board, const Status& status)
{
    const bool several = !status.ports.isEmpty() || severalShown();
    m_light.seen(board && kvmd::boardIsThere(*board) ? kvmd::powerLightSaid(*board) : std::nullopt,
                 several ? std::nullopt : status.signal, now(), m_pace.lightOutMs);
    if (m_kept) {
        m_kept->lightNotWiredBy = m_light.notWired() ? keptKey() : QByteArray();
    }
}

void KvmdDevice::lookOver(Status status, bool outdone, bool videoForgotten)
{
    // What the KVM's state said of its video, and what it left unsaid: there what the last
    // picture said stands in.
    const bool answered = status.errorCode.isEmpty();
    m_stateSaysSignal = answered && status.signal.has_value();
    m_stateSaysSize = answered && status.width > 0 && status.height > 0;
    static_cast<void>(standIn(status));
    // A look that answered, and began after another computer came onto the screen, and says whether it sends a
    // picture (its streamer's word, or the one a picture of this computer said: standIn), has said its video (a
    // look that began before may have asked its streamer of the one before). Not one that failed, and not one
    // that answered with no word of a picture: a streamer at rest says none, and the board's "off" is no witness
    // of the power then (the fourth re-check of the outside review of 0.2.1, t2.1: such an answer cleared it).
    // Not one that began where no read of its switch had said which computer is on screen, of a KVM that has shown
    // several inputs, and whose own read did not say it either: what its streamer said may be of any of them (the
    // seventh re-check of the outside review of 0.2.1, v2.6: the first look of a driver made in the place of one
    // whose KVM had another computer come onto its screen cleared the guard that way, and a short press passed). Nor,
    // of such a KVM, one whose own read did not say it where one before it had: the input found then may not be on
    // screen any more (the eighth re-check, of v2.6: a look whose switch went unread after one that found the input
    // cleared the guard).
    const bool ofNoKnownInput = severalShown() && status.ports.isEmpty();
    // (How many in a row of the looks that could have said it named no input: the words of a refused press, B2. A
    // look that failed says nothing of the switch, and counts neither way.)
    if (answered && m_videoUnknownFrom && m_look >= *m_videoUnknownFrom) {
        m_looksNamingNoInput = ofNoKnownInput ? m_looksNamingNoInput + 1 : 0;
    }
    if (answered && m_videoUnknownFrom && m_look >= *m_videoUnknownFrom && status.signal.has_value() &&
        !ofNoKnownInput) {
        m_videoUnknownFrom.reset();
        if (m_kept && m_kept->videoUnknownBy == keptKey()) {
            m_kept->videoUnknownBy.clear();
        }
    }
    // What its state (or a picture's word, pictureSays) last said of the signal of the computer on screen stands where
    // it says nothing (its streamer at rest) and no new picture says it either: a computer without one is not taken
    // for one with a picture each time nobody watches (m_signalSaid; D5). Only a word of a look whose video is known
    // to be of that computer is kept.
    if (answered && m_stateSaysSignal && !m_videoUnknownFrom) {
        writeSignal(m_lookOrder, status.signal);
    } else if (answered && !status.signal.has_value() && m_signalSaid == std::optional<bool>(false) &&
               status.state == "online"_L1) {
        status.state = u"no_signal"_s;
    }
    // (By what the look and the last picture say of the picture.)
    noteThePower(status);
    m_status = std::move(status);
    m_statusAt = now();
    m_lastLookOutdone = outdone;
    if (m_boardWords != m_boardWordsAtLook || outdone || videoForgotten) {
        // The board said something on its line while the look was under way, which the look may have read before it
        // (or a newer read of its switch came: lookFurther; or the video it said was let go of, as no word of the
        // computer on screen now: the fifth re-check of the outside review of 0.2.1, u2.7): looked at again when next
        // asked.
        m_statusAt = now() - m_pace.freshMs - 1;
    }
    m_looking = false;
    // A Fingerbot's battery, where it is time to ask it again.
    batterySoon();
    emit statusChanged();
    emit looked();
}

void KvmdDevice::afterLook(int withinMs, std::function<void(bool stillLooking)> then)
{
    if (!m_looking) {
        later([then = std::move(then)] { then(false); });
        return;
    }
    // Whichever of the two comes first, and that one alone.
    auto over = std::make_shared<bool>(false);
    auto heard = std::make_shared<QMetaObject::Connection>();
    const auto run = [this, over, heard, then = std::move(then)] {
        if (std::exchange(*over, true)) {
            return;
        }
        disconnect(*heard);
        then(m_looking);
    };
    *heard = connect(this, &KvmdDevice::looked, this, run);
    QTimer::singleShot(withinMs, this, run);
}

bool KvmdDevice::standIn(Status& status) const
{
    // Only for a KVM that answered, and only while the picture that said it is new: what a
    // picture said an hour ago says nothing of a computer that may have been switched off, or
    // set to another size, since.
    if (!status.errorCode.isEmpty() || !m_sight) {
        return false;
    }
    const auto isNew = [this](qint64 at) { return now() - at <= m_pace.restAfterMs; };
    bool stoodIn = false;
    if (!m_stateSaysSignal && m_sight->signal.has_value() && isNew(m_sight->at) && status.signal != m_sight->signal) {
        // (As the state says it where it does: kvmd_answers.cpp.)
        status.signal = m_sight->signal;
        status.state = *m_sight->signal ? u"online"_s : u"no_signal"_s;
        stoodIn = true;
    }
    // (The size by the time of the picture that said it, and not of the last that came.)
    const QSize size = m_sight->size;
    if (!m_stateSaysSize && size.isValid() && isNew(m_sight->sizeAt) &&
        (status.width != size.width() || status.height != size.height())) {
        status.width = size.width();
        status.height = size.height();
        stoodIn = true;
    }
    return stoodIn;
}

void KvmdDevice::writeSignal(quint64 order, std::optional<bool> signal)
{
    if (order < m_signalWritten) {
        return;
    }
    m_signalWritten = order;
    m_signalSaid = signal;
}

void KvmdDevice::pictureSays(quint64 order, std::optional<bool> signal, QSize size)
{
    // (One with kvmd's word on the signal, asked before a reading of the signal that was written first, says nothing of
    // the video, and nothing starts from it: writeSignal. F6 of the outside code review of 0.4.0.)
    if (signal && order < m_signalWritten) {
        return;
    }
    Sight sight{signal, now(), size, now()};
    if (!size.isValid() && m_sight) {
        // The size the computer sent last stays what is known of it under a picture that says
        // none, with the time it was said at: such a picture does not make it new.
        sight.size = m_sight->size;
        sight.sizeAt = m_sight->sizeAt;
    }
    m_sight = sight;
    // (kvmd's word on the signal with a picture of the screen as it is is its last word too, as a look's: D5.)
    if (signal) {
        writeSignal(order, signal);
    }
    if (m_status && standIn(*m_status)) {
        emit statusChanged();
    }
}

void KvmdDevice::forgetWhatWasSeen()
{
    m_frames.clear();
    m_unseen.clear();
    // (And what failed of the screen as it was, y2.2.)
    m_frameErrors.clear();
    m_sight.reset();
    // (And what its state said of the signal, which was of that computer: D5. And whatever a reading of it begun before
    // this will say: writeSignal.)
    m_signalSaid.reset();
    m_signalWritten = ++m_signalReads;
    // (A picture that is on its way was asked of the screen as it was: neither kept nor handed
    // to anybody, and whoever waits for it asks anew: picture.)
    ++m_screen;
    // Its video, too, is not known of the computer there is on screen now: the look under way has asked its streamer
    // before, perhaps, and what it says is no word of this one. The first look that begins after this and says
    // whether there is a picture has said it, and until then a board that says "off" is no witness of the power,
    // whatever the video said before (noWitnessOfThePower; the third re-check of the outside review of 0.2.1, t2.1:
    // it was taken for "no picture").
    noteTheVideoUnknown();
}

void KvmdDevice::noteTheVideoUnknown()
{
    m_videoUnknownFrom = m_look + 1;
    m_looksNamingNoInput = 0;
    // (And the next driver of this KVM, where this one is let go of before a look says it: keepWith.)
    if (m_kept) {
        m_kept->videoUnknownBy = keptKey();
    }
}

bool KvmdDevice::sawItsVideoAwake() const
{
    return m_sight && now() - m_sight->at <= m_pace.freshMs;
}

void KvmdDevice::expectUp(int firstContactMs, const std::function<void(std::optional<base::Error>)>& then)
{
    // Cards ask for pictures all the time, and a KVM that is not there takes seconds to fail.
    // Answered at that pace, a few dead KVMs hold up the pictures of all the live ones. So
    // finding out whether a KVM is there is the look's part, and a card is told at once what
    // is known.
    const auto further = [this, then, firstContactMs] {
        if (m_downError && now() >= m_downUntil) {
            // The pause after the failure is over: time to look again.
            look();
            const bool there = m_status && m_status->state != "offline"_L1 && m_status->state != "connecting"_L1;
            if (m_inPassing && there && m_failures < 2 && m_look != m_awaitedLook) {
                // One failed action is not an outage: it took too long, or went out on a line the
                // KVM had closed. A KVM that was there at last sight says so again within moments,
                // and has its picture taken after all. That is waited for once.
                m_awaitedLook = m_look;
                afterLook(firstContactMs, [this, then](bool) { then(m_downError); });
                return;
            }
        }
        then(m_downError);
    };
    if (!m_downError && !m_lastOkAt) {
        // Never heard from: the look makes the first contact, and gets a moment for it.
        if (isStale()) {
            look();
        }
        if (m_looking) {
            afterLook(firstContactMs, [then, further](bool stillLooking) {
                if (stillLooking) {
                    then(slow("Connecting to the KVM"));
                } else {
                    further();
                }
            });
            return;
        }
    }
    further();
}

void KvmdDevice::askSnapshot(int width, std::function<void(base::Result<Snapshot>)> done)
{
    askPicture(width, false, std::move(done));
}

void KvmdDevice::askNewSnapshot(int width, std::function<void(base::Result<Snapshot>)> done)
{
    askPicture(width, true, std::move(done));
}

void KvmdDevice::askPicture(int width, bool anew, std::function<void(base::Result<Snapshot>)> done, qint64 askedAt)
{
    m_wantedAt = now();
    const qint64 arrived = m_wantedAt;
    const qint64 since = askedAt < 0 ? arrived : askedAt;
    // Always a turn of the loop later, whichever way it comes about. A picture of the screen as it was when it was
    // handed out, where another computer came onto the screen in that turn, is handed to nobody either: asked anew,
    // with the patience of this asking (the eighth re-check of the outside review of 0.2.1, u2.7: it reached the wall,
    // and its screen watches, after the next computer was shown).
    const auto hand = [this, width, anew, since, done = std::move(done)](const base::Result<Snapshot>& result) {
        std::function<void()> handed = [this, width, anew, since, done, result = base::Result<Snapshot>(result),
                                        screen = m_screen] {
            if (result && screen != m_screen) {
                // (Not where that patience is spent by now: answered so, and the KVM asked nothing more for it. The
                // outside review of 0.3.0, part B, z2.6.)
                if (since + m_pace.patienceMs <= now()) {
                    done(slow("The KVM is slow to answer"));
                    return;
                }
                askPicture(width, anew, done, since);
                return;
            }
            done(result);
        };
        // (A test holds that turn: Pace::handBy.)
        if (m_pace.handBy) {
            m_pace.handBy([self = QPointer<KvmdDevice>(this), handed = std::move(handed)] {
                if (self) {
                    handed();
                }
            });
            return;
        }
        later(std::move(handed));
    };
    // (One asked anew waits for a first contact no longer than its patience has left: z2.6.)
    const int firstContactMs =
        since < arrived
            ? static_cast<int>(std::clamp<qint64>(since + m_pace.patienceMs - arrived, 0, m_pace.firstContactMs))
            : m_pace.firstContactMs;
    expectUp(firstContactMs, [this, width, anew, arrived, since, hand](const std::optional<base::Error>& away) {
        if (away) {
            hand(*away);
            return;
        }
        picture(kvmd::sizeFor(width, m_sourceWidth), arrived, anew, hand, since);
    });
}

void KvmdDevice::picture(const QString& size, qint64 arrived, bool anew,
                         const std::function<void(base::Result<Snapshot>)>& done, qint64 askedAt)
{
    // A picture nobody was handed yet is new to whoever asks. Otherwise its age counts from when
    // it was asked for to when this one was: nobody is handed, as new, the picture of last time.
    // And whoever asks for a new one is not handed one that somebody had before, however
    // closely the two askings follow on each other: that is five pictures a second at the
    // most, where a KVM gives one as captured in a few hundredths of a second.
    //
    // Nor is "nobody was handed it yet" new for ever. It lands after whoever asked had given up,
    // and is kept for as long as any picture of the KVM is wanted: whoever asked for a new one
    // minutes later was handed it at once, a live view's first picture, and took it for the
    // sign that the KVM's video is awake. So whoever asks for a new one is handed it only where
    // it was asked of the KVM after this asking began, or came no longer ago than a picture
    // that came says how the KVM is (Pace::freshMs, by which the stream's question judges the
    // same: sawItsVideoAwake). What is older is thrown away here. (Counted from when it came,
    // not from when it was asked for: a KVM that takes seconds over a picture has none that
    // is newer than that.)
    if (const auto frame = m_frames.constFind(size); frame != m_frames.constEnd()) {
        const bool unseen = m_unseen.contains(size);
        const bool tooOld = anew && unseen && frame->askedAt < arrived && now() - frame->cameAt > m_pace.freshMs;
        if (tooOld) {
            m_unseen.remove(size);
            m_frames.remove(size);
        } else if (unseen || (!anew && arrived - frame->askedAt < sameLookMs)) {
            const Snapshot kept = frame->picture;
            m_unseen.remove(size);
            done(kept);
            return;
        }
    }
    if (const auto refused = m_frameErrors.constFind(size); refused != m_frameErrors.constEnd()) {
        // A stream that is waking up has pictures within moments: not a whole pause for that.
        const int hold = refused->second.code == "no_stream" ? m_pace.holdMs / 2 : m_pace.holdMs;
        if (now() - refused->first < hold) {
            done(refused->second);
            return;
        }
    }
    // (Asked anew, of an asking whose patience is spent by now: answered so before the KVM is asked anything for it,
    // z2.6.)
    if (const qint64 from = askedAt < 0 ? arrived : askedAt; from < arrived && from + m_pace.patienceMs <= now()) {
        done(slow("The KVM is slow to answer"));
        return;
    }
    const bool mine = !m_fetching.contains(size);
    if (mine) {
        m_fetching.insert(size, arrived);
        fetch(size, arrived);
    }
    // The patience is with the KVM, not with whoever asks: a question that has been with the KVM
    // for long already is not waited for by one after the other.
    // (And not longer than whoever asked first has: an asking that begins anew because the screen changed under it
    // keeps the patience of the asking it came from, `askedAt`: the outside re-check of 0.2.1, n2.9.)
    const qint64 patience =
        std::min({arrived, askedAt < 0 ? arrived : askedAt, m_fetching.value(size)}) + m_pace.patienceMs - now();
    if (patience <= 0) {
        done(slow("The KVM is slow to answer"));
        return;
    }
    // The picture or the end of the patience, whichever comes first, and that one alone.
    auto over = std::make_shared<bool>(false);
    m_waitingForFrame[size].append(
        [this, over, mine, anew, size, arrived, askedAt, done](const base::Result<Snapshot>& result, quint64 screen) {
            if (std::exchange(*over, true)) {
                return;
            }
            if (result && screen != m_screen) {
                // A picture asked of the screen before another computer came onto it: none of the computer on screen
                // now, and handed to nobody. Asked anew, as from now (the outside review of 0.2.1, 2.15: it was handed
                // to whoever waited, also to one who came to wait after the other computer had come).
                picture(size, now(), anew, done, askedAt < 0 ? arrived : askedAt);
                return;
            }
            if (mine || anew) {
                // Its own question; or one that was under way when a new picture was asked for,
                // which that asking joined (the KVM is not asked twice at once for one size): what it
                // brought came after the asking, and is new to whoever asked.
                m_unseen.remove(size);
                done(result);
            } else {
                // Somebody else's question, now over: whether what it brought will do is looked
                // at anew.
                picture(size, arrived, false, done, askedAt);
            }
        });
    QTimer::singleShot(patience, this, [over, done] {
        if (std::exchange(*over, true)) {
            return;
        }
        // The question to the KVM carries on by itself, and what it brings goes to whoever asks next.
        done(slow("The KVM is slow to answer"));
    });
}

void KvmdDevice::fetch(const QString& size, qint64 asked)
{
    Ask question;
    question.path = u"/api/streamer/snapshot"_s;
    question.query = kvmd::snapshotQuery(size);
    question.largest = kvmd::largestPictureBytes;
    // (One the KVM makes smaller for a card has another size than the computer's own picture.)
    const bool asCaptured = !question.query.hasQueryItem(u"preview"_s);
    const quint64 order = ++m_signalReads;
    request(question, [this, size, asked, asCaptured, screen = m_screen, order](const base::Result<Reply>& reply) {
        const auto none = [this, &size, screen](const base::Error& why) {
            // (Those are held back for every question alike. And one of the screen as it was before another computer
            // came onto it is no word of the computer on screen now, as its picture would be none: the eighth re-check
            // of the outside review of 0.2.1, y2.2.)
            if (!meansAway(why.code) && screen == m_screen) {
                m_frameErrors.insert(size, {now(), why});
            }
            landed(size, why, screen);
        };
        if (!reply) {
            none(reply.error());
            return;
        }
        const Reply& said = reply.value();
        if (said.status == 503) {
            // (Only where it is of the screen on now: one of the screen before leaves the line that keeps the video
            // awake as it is. The outside review of 0.3.0, part B, z2.9.)
            none(screen == m_screen ? resting() : slow("Video stream is idle - waking it up"));
            return;
        }
        if (said.status != 200) {
            none({"bad_response", u"Snapshot failed (HTTP %1)"_s.arg(said.status).toStdString()});
            return;
        }
        const std::optional<QSize> stated = kvmd::pictureSize(said.body);
        const bool isPicture = said.kind.isEmpty() || said.kind == "image/jpeg"_ba || said.kind == "image/png"_ba;
        if (!isPicture || !stated) {
            none({"bad_response", "The device sent something that is not a picture"});
            return;
        }
        if (!kvmd::isShown(*stated)) {
            // Small to send, enormous to draw.
            none({"bad_response",
                  u"The device sent a picture of %1 by %2 pixels, which is not shown"_s.arg(stated->width())
                      .arg(stated->height())
                      .toStdString()});
            return;
        }
        Snapshot picture;
        picture.picture = said.body;
        picture.signal = said.online != "false"_ba;
        m_frameErrors.remove(size);
        if (screen == m_screen) { // else it may show the computer the KVM was switched away from meanwhile
            m_frames.insert(size, Frame{picture, asked, now()});
            m_unseen.insert(size);
            // What it says of the computer's video, for where the KVM's state says nothing:
            // whether the computer sends a picture, where it came with kvmd's word on that; and
            // its size, where it is the computer's own picture as the KVM captured it, and not
            // one the KVM sends in the place of none.
            pictureSays(order, said.online.isEmpty() ? std::nullopt : std::optional<bool>(picture.signal),
                        asCaptured && picture.signal ? *stated : QSize());
        }
        landed(size, picture, screen);
    });
}

void KvmdDevice::landed(const QString& size, const base::Result<Snapshot>& result, quint64 screen)
{
    m_fetching.remove(size);
    const auto waiting = m_waitingForFrame.take(size);
    for (const auto& one : waiting) {
        one(result, screen);
    }
}

QSslConfiguration KvmdDevice::knownByItsCertificateAlone(QSslConfiguration line)
{
    line = kvm::knownByItsCertificateAlone(line);
    return line;
}

std::unique_ptr<KvmdStream> KvmdDevice::watch()
{
    // Somebody wants its picture: as with a snapshot, its video is not let rest at once when
    // the stream has ended, since whoever was told to ask again soon does. (The stream notes
    // that moment itself when it ends. And where one is open already, what is made here asks
    // nothing and says "busy": the stream sees that for itself.)
    m_wantedAt = now();
    return std::make_unique<KvmdStream>(KvmdStream::Made{}, this);
}

base::Error KvmdDevice::resting()
{
    // kvmd rests its video while nobody is connected, and has no picture until somebody is.
    // And where this program is connected and it rests all the same, the line is one
    // that ended without a word (the KVM lost its power, a router forgot the line):
    // a new one.
    if (m_awake && now() - m_awakeSince > m_pace.quietMs) {
        m_awake.release()->deleteLater();
    }
    keepAwake();
    return slow("Video stream is idle - waking it up");
}

void KvmdDevice::keepAwake()
{
    // (Of a KVM that asks for a code, the session is kept while its plain address sends everybody on to HTTPS, and
    // goes there no more: sentOnUnder.)
    const QByteArray pass = session();
    if (m_awake || pass.isEmpty() || (m_where.twoFactor && m_sentOnToHttps)) {
        return;
    }
    AwakeLine::Where where;
    where.address = m_where.address;
    // GL.iNet's own page hands the pass over both ways, and so does this to a KVM known to be GL.iNet's; to any other
    // in the cookie alone (stock kvmd writes the address of every request into its log: SPEC.md section 8).
    where.asking =
        "/api/ws?stream=1"_ba + (m_glinet == std::optional<bool>(true) ? "&auth_token="_ba + pass : QByteArray());
    where.cookie = "auth_token="_ba + pass;
    where.knownByCertificate = m_where.knownByCertificate;
    where.certificate = m_where.certificate;
    m_awake = std::make_unique<AwakeLine>(std::move(where), m_pace.connectWithinMs);
    m_awakeSince = now();
    AwakeLine* line = m_awake.get();
    // It is the KVM's line for events: its power board says its state there, which a look reads there and does not
    // ask (boardOnTheLine). What a line before it said is no word of this one's.
    m_lineBoard.reset();
    // (Up to the longest state of its drive: kvmd_media.h.)
    line->hearWhatItSays(kvmd::mostMsdWord, m_pace.eventsPingMs);
    connect(line, &AwakeLine::heard, this, [this, line] {
        if (m_awake.get() == line) {
            m_eventsHeardAt = now();
        }
    });
    connect(line, &AwakeLine::said, this, [this, line](const QByteArray& message) {
        if (m_awake.get() == line) {
            heardOnTheLine(message);
        }
    });
    connect(line, &AwakeLine::ended, this, [this, line] {
        if (m_awake.get() == line) {
            m_awake.release()->deleteLater();
            // (Whoever waits for the board's next word there asks it instead.)
            emit boardSaid();
        }
    });
    line->open();
    m_awakeTimer.start();
}

bool KvmdDevice::noWitnessOfThePower(std::optional<bool> boardSays) const
{
    // Off, beside a picture (by the last look): its power light probably not wired (the card's "Power unknown" with its
    // why, noteThePower), or, on a KVM that has shown several inputs, its board perhaps wired to another computer than
    // the one on screen (the card's "Power unknown" alone, or nothing of the power where its switch did not answer the
    // last look). (The merged review of 0.2.0, A-M1: the second was pressed.) And off while no look has said the video
    // of the computer that came onto the screen since: unknown is never "off" (the third re-check of the outside review
    // of 0.2.1, t2.1: the video said before was let go of, and a press went through on a running machine in that look).
    // And off on a KVM that has shown several inputs whatever its screen shows: no picture there is the computer on
    // screen's, which may be another than the board's, so a dark screen is no witness of the board's computer either
    // (the second security review of 0.3.0: a running machine was pressed while another input's dark screen was shown).
    return boardSays == std::optional<bool>(false) &&
           (severalShown() ||
            (m_status && (m_status->signal == std::optional<bool>(true) || m_videoUnknownFrom.has_value())));
}

bool KvmdDevice::offIsNotKnown(bool saysNoPicture) const
{
    return !severalShown() && (!saysNoPicture || m_light.notWired() || noWitnessOfThePower(false));
}

base::Error KvmdDevice::powerUnknown() const
{
    // Its video not known while its switch, looks in a row, names no input on screen (it fails, or says it has none):
    // no look clears that until the switch names one, so the words of a moment ago, and of pressing again, would be
    // untrue however long it lasts (the release review of 0.3.0, part B, B2; ea N4: the logic is the owner's question,
    // and stays as it is).
    if (m_videoUnknownFrom && m_looksNamingNoInput >= looksNamingNoInputToSaySo) {
        return {"power_unknown",
                "Nothing was pressed: whether this machine is on is not known. Its KVM's switch does not say which of "
                "its inputs is on screen (it did not answer, or said it has none, at its last looks), so the picture "
                "there may be another computer's, and a press of the power button could shut a running machine down. "
                "That stays so for as long as the switch says nothing: check the KVM's switch, or press the power "
                "button on the KVM's own page."};
    }
    if (m_videoUnknownFrom && !m_status) {
        return {"power_unknown",
                "Nothing was pressed: whether this machine is on is not known. This program has not looked at the "
                "picture of the computer on the KVM's screen yet (another came onto it a moment ago, or this program "
                "has only just started to look at the KVM), so a press of the power button could shut a running "
                "machine down. A hold of the power button still goes; look again in a moment and press again."};
    }
    if (m_videoUnknownFrom && !(m_status && m_status->signal == std::optional<bool>(true))) {
        return {"power_unknown",
                "Nothing was pressed: whether this machine is on is not known. Its KVM's board says the power light is "
                "off, and the picture of the computer on the KVM's screen has not been looked at yet (it was put there "
                "a moment ago, or this is the first look at the KVM), so a press of the power button could shut a "
                "running machine down. A hold of the power button still goes; look again in a moment and press "
                "again."};
    }
    if (severalShown()) {
        // (Beside a picture or none: neither is the board's computer's for sure, and no input shown makes it so. The
        // second security review of 0.3.0.)
        return {"power_unknown",
                "Nothing was pressed: whether this machine is on is not known. Its KVM's board says the power light is "
                "off, and on a KVM with several inputs the board may be wired to another computer than the one on "
                "screen, and what the screen shows says nothing of that computer's power, so a press of the power "
                "button could shut a running machine down. A hold of the power button still goes; to switch on the "
                "computer the board is wired to, press the power button on the KVM's own page."};
    }
    return {"power_unknown",
            "Nothing was pressed: whether this machine is on is not known. Its KVM's board says the power light is off "
            "while the screen shows a picture, so its power-LED wires are probably not connected, and a press of the "
            "power button could shut a running machine down."};
}

void KvmdDevice::act(const Action& what, std::function<void(base::Result<Done>)> done)
{
    actAfterARead(what, {}, std::move(done));
}

void KvmdDevice::actAfterARead(const Action& what, Ask::ReadFirst readFirst,
                               std::function<void(base::Result<Done>)> done, ChosenByTheBoard chosen)
{
    // (The owner's rule of 2026-11-19, stricter than the web.) Where its board is no witness of the power (the board
    // says off beside a picture, or on a KVM that has shown several inputs: noWitnessOfThePower), a short press of the
    // power button, its board's or its Fingerbot's, may shut a running machine down where it was to switch it on:
    // refused, with nothing sent. A hold of the power button cuts the power, and a reset resets, whatever the machine
    // is doing: those go as before. (kvmd's own /api/atx/power, on, off, off_hard and reset_hard, is never asked:
    // kvmd_answers.cpp.)
    // And before the first look of a driver made anew in the place of one whose KVM had another computer come onto its
    // screen with no look to say its video since: it goes on without the word of it (KvmdKept::videoUnknownBy), and
    // nothing of its board says anything yet (the sixth re-check of the outside review of 0.2.1, v2.6: a confirmation
    // opened before a password edit still reached the board in that window); so, too, before the first look of a
    // driver of a KVM kept as one of several inputs, which knows of none on screen (keepWith, z2.2).
    if ((what.kind == "atx_power"_L1 || what.kind == "fingerbot_power"_L1) &&
        ((m_status && m_status->powerIsKnown && noWitnessOfThePower(m_status->power)) ||
         (!m_status && m_videoUnknownFrom))) {
        later([done = std::move(done), why = powerUnknown()] { done(why); });
        return;
    }
    if (pressesTheFingerbot(what.kind)) {
        pressFingerbot(what.kind, std::move(done));
        return;
    }
    const base::Result<kvmd::Call> call = kvmd::callFor(what, m_status ? static_cast<int>(m_status->ports.size()) : 0);
    if (!call) {
        later([done = std::move(done), error = call.error()] { done(error); });
        return;
    }
    Ask question;
    question.method = "POST"_ba;
    question.path = call.value().path;
    question.query = call.value().query;
    question.body = call.value().body;
    question.bodyIs = "text/plain; charset=utf-8"_ba;
    question.quietMs = call.value().quietMs;
    question.urgent = true;
    question.doesSomething = true;
    question.types = what.kind == "text"_L1 || what.kind == "keys"_L1 || what.kind == "ctrl_alt_del"_L1;
    question.readFirst = std::move(readFirst);
    // (The web's ONE_INPUT.) Keys that name no input, of a KVM that has shown several inputs: they would go to
    // whichever computer is on screen. Refused at once, nothing asked or sent.
    if (question.types && !what.input && severalShown()) {
        later([done = std::move(done)] { done(oneInputRefused()); });
        return;
    }
    if (pressesTheBoard(what.kind)) {
        pressBoard(what.kind, std::move(question), std::move(done), std::move(chosen));
        return;
    }
    std::function<void(base::Result<Reply>)> over = [this, kind = what.kind, port = what.port, types = question.types,
                                                     done = std::move(done)](const base::Result<Reply>& reply) {
        if (!reply) {
            // A KVM that is already going down may never answer its own restart.
            if (kind == "reboot"_L1 && (reply.error().code == "dropped" || reply.error().code == "timeout")) {
                done(Done{});
                return;
            }
            done(reply.error());
            return;
        }
        if (reply.value().status != 200) {
            // (Of keys and a text, in this program's words alone: what the KVM says of them may hold what was to be
            // typed, a password said back by its check of the text. The outside review of 0.2.1, 2.9.)
            base::Error refusal = kvmd::refusalOf(reply.value().status, types ? QByteArray() : reply.value().body);
            if (reply.value().status >= 500) {
                // An error of the KVM's own, or of what stands before it, in the middle of what
                // was asked: that is no "no". A long text may be typed on while the answer to
                // it has been given up.
                refusal.code = "action_unknown";
            }
            done(refusal);
            return;
        }
        if (kind == "port"_L1) {
            // What was on its screen belongs to the other computer now.
            forgetWhatWasSeen();
            if (m_status) {
                // The video the status had said was of the computer before: of this one nothing is known of it until
                // the look that follows, as where its switch says so (showTheSwitch; the fourth re-check of the outside
                // review of 0.2.1, u2.7: the card showed the old signal and size under the new port meanwhile).
                forgetTheVideoOf(*m_status);
                m_status->keyboard.reset();
                m_stateSaysSignal = false;
                m_stateSaysSize = false;
            }
            if (m_status && port >= 0 && port < m_status->ports.size()) {
                m_status->shownPort = port;
                // Which computer is there is known from here on: the look that follows
                // finds the one this driver put there, and what a picture has said of
                // that one meanwhile is not dropped a second time. (Its keyboard is not
                // known there until it is found, as after every switch: lookFurther.)
                m_portSeen = port;
                m_portNameSeen = m_status->ports.at(port).name;
                m_portNameSeenOf = port;
                m_usbUnsure = true;
                // (And as a read of its switch asked now would show it: a look under way whose own read was asked
                // before this does not put the computer before back. The outside review of 0.3.0, part B, z2.3.)
                m_switchShownBy = ++m_switchAsked;
                m_switchShown = kvmd::Ports{m_status->ports, port};
            }
            m_statusAt = now() - m_pace.freshMs - 1;
            emit statusChanged();
        }
        done(Done{});
    };
    // Keys and a text go only where its switch, asked right before them, shows the computer they are for, or says that
    // it has none to choose from (the web's _input_still, ONE_INPUT too: the outside review of 0.2.1).
    if (question.types) {
        keysFor(what.input, what.inputName, question, std::move(over), Tries{});
        return;
    }
    request(question, std::move(over));
}

void KvmdDevice::keysFor(std::optional<int> input, const QString& inputName, const Ask& keys,
                         std::function<void(base::Result<Reply>)> done, Tries tries)
{
    // Held as request() holds a typing until it is handed to its line, the read of its switch included: a stop answers
    // it "stopped", and nothing of it goes.
    auto typing = std::make_shared<std::function<void(base::Result<Reply>)>>(std::move(done));
    m_typingsWaiting.append(typing);
    const auto finish = [this, typing](base::Result<Reply> reply) {
        m_typingsWaiting.removeOne(typing);
        if (*typing) {
            std::exchange(*typing, {})(std::move(reply));
        }
    };
    withToken([this, input, inputName, keys, tries, typing, finish](const base::Result<QByteArray>& token) {
        if (!*typing) {
            return; // (answered "stopped" while it waited for its sign-in)
        }
        if (!token) {
            finish(token.error());
            return;
        }
        const QByteArray& used = token.value();
        // A line of their own to the KVM, with no question of anybody's on it: the switch is read on it, and they go on
        // it right after its answer, within Pace::keysAfterReadMs of it (Ask::outBy, the web's KEYS_AFTER_READ): at
        // once on the connection that answer came on where the KVM keeps it, else on one made for them and let in by
        // then. Which connection does not matter, only how soon (a KVM that closes its connection after each answer,
        // saying so or not, has its keys sent all the same: the outside review of 0.2.1). Over plain HTTP both go on
        // lines of this program's own, held to one connection, so that the connection the read came on is the one
        // kept for them, and their time is looked at where they go out (DeviceAsker::Ask::outBy; the outside review of
        // 0.2.1). That line's asker lives on a thread of its own (keysLine), so that the half second is counted from
        // its answer's coming, whatever this thread does meanwhile (the review of the 0.2.1 round, L2).
        const std::shared_ptr<KvmdKeysLine> line = keysLine();
        if (!line) {
            // (No thread to be had. Nothing was asked, and nothing of them goes: "closing" where the program is ending,
            // and where it is not (no thread could be started, or Windows still holds so many of that place's) that no
            // line could be had just now, and to ask again: the review of the 0.2.1 round, L3, where both were said
            // to be the program's end.)
            finish(inputRefused(input, std::nullopt,
                                lines::ending()
                                    ? u"its switch was not asked: qKVM is closing"_s
                                    : u"its switch was not asked: no line to it could be had just now, ask again"_s));
            return;
        }
        const int connectWithinMs = std::min(m_pace.connectWithinMs, m_pace.inputReadWithinMs);
        Ask read;
        read.path = u"/api/switch"_s;
        read.wholeMs = connectWithinMs + m_pace.inputReadWithinMs;
        read.headersAsSent.append("location"_ba);
        const quint64 readNumber = ++m_switchAsked;
        askOnKeysLine(
            line, read, used,
            [this, input, inputName, keys, tries, typing, finish, line, used,
             readNumber](base::Result<DeviceAsker::Reply> said, QDeadlineTimer came, const QByteArray& shown) mutable {
                heardOn(shown, said.ok());
                if (!*typing) {
                    letGoOf(line);
                    // (Stopped while its switch was read: nothing of it goes. What its switch said is taken all the
                    // same, as a look's read is, whatever it said: that it lists several is kept, kvmd's word that it
                    // has none is counted, and a read that failed or was no word of kvmd's ends that word, as one that
                    // was not stopped does. The outside review of 0.2.1, 2.12.)
                    if (!said) {
                        heardTheSwitch(std::nullopt);
                        switchReadBeforeKeys(readNumber, std::nullopt);
                        return;
                    }
                    const Reply stopped = replyOf(std::move(said).value());
                    if (stopped.status == 401 || stopped.status == 403 || sentOn(stopped.status, stopped.location)) {
                        return; // (refused for the session, or sent elsewhere: no word of its switch)
                    }
                    const std::optional<kvmd::SwitchSaid> switchSays = kvmd::switchSaid(stopped.status, stopped.body);
                    heardTheSwitch(switchSays);
                    switchReadBeforeKeys(readNumber, switchSays && !switchSays->none
                                                         ? kvmd::portsFrom(switchSays->state)
                                                         : std::nullopt);
                    return;
                }
                if (!said) {
                    letGoOf(line);
                    heardTheSwitch(std::nullopt);
                    switchReadBeforeKeys(readNumber, std::nullopt);
                    // (As for a KVM of one input, of one that has shown several meanwhile: that it has, as the web's.)
                    finish(!input && severalShown() ? oneInputRefused()
                                                    : inputRefused(input, std::nullopt,
                                                                   u"its switch did not answer: %1"_s.arg(
                                                                       QString::fromStdString(said.error().message))));
                    return;
                }
                answered();
                // (What it says holds from its answer on, for so long: the web's read_at and SENT_BY. From its answer's
                // coming, as their line's own thread took it up (`came`), not from when this thread took it up, which
                // may be much later where this thread was busy elsewhere (the outside review of 0.2.1, 2.1), nor from
                // when the read went out (the review of the 0.2.1 round, L2).)
                const QDeadlineTimer outBy = QDeadlineTimer::addNSecs(came, qint64{m_pace.keysAfterReadMs} * 1'000'000);
                const Reply reply = replyOf(std::move(said).value());
                if (std::optional<base::Error> onto = sentOn(reply.status, reply.location)) {
                    // (As request() hears it: nothing more goes the plain way, and nothing of these went.)
                    letGoOf(line);
                    sentOnUnder(used, *onto);
                    finish(std::move(*onto));
                    return;
                }
                if (reply.status == 401 || reply.status == 403) {
                    // (The session ran out: once more, signed in afresh, its switch asked again after that.)
                    letGoOf(line);
                    judge(used, tries,
                          [this, input, inputName, keys, typing, finish,
                           status = reply.status](Refusal came, const base::Error& why, Tries after) {
                              if (came == Refusal::Over) {
                                  finish(why);
                                  return;
                              }
                              if (came == Refusal::OnlyThat) {
                                  finish(inputRefused(
                                      input, std::nullopt,
                                      u"its switch did not answer: /api/switch failed (HTTP %1)"_s.arg(status)));
                                  return;
                              }
                              m_typingsWaiting.removeOne(typing);
                              if (*typing) {
                                  keysFor(input, inputName, keys, std::exchange(*typing, {}), after);
                              }
                          });
                    return;
                }
                const std::optional<kvmd::SwitchSaid> switchSays = kvmd::switchSaid(reply.status, reply.body);
                heardTheSwitch(switchSays);
                const std::optional<kvmd::Ports> ports =
                    switchSays && !switchSays->none ? kvmd::portsFrom(switchSays->state) : std::nullopt;
                switchReadBeforeKeys(readNumber, ports);
                if (!*typing) {
                    // (Stopped as that read was told: answered "stopped" already, and nothing of it goes. The outside
                    // review of 0.3.0, part B, z2.4.)
                    letGoOf(line);
                    return;
                }
                const QString unread = u"its switch did not answer: /api/switch failed (HTTP %1)"_s.arg(reply.status);
                if (!input && (severalShown() || !switchSays || !switchSays->none)) {
                    // As for a KVM of one input: only on kvmd's own word that it has none. Where the read listed
                    // several (heardTheSwitch: it has shown them), that it has; where it gave no word of kvmd's, or
                    // answered as a switch that is there (one listed, one starting, out of step), not known.
                    letGoOf(line);
                    finish(severalShown() ? oneInputRefused()
                           : !switchSays  ? inputRefused(std::nullopt, std::nullopt, unread)
                                          : inputRefused(std::nullopt, std::nullopt,
                                                         u"its switch answered, and not as one that is not there"_s));
                    return;
                }
                if (input && (!ports || ports->shown != *input)) {
                    letGoOf(line);
                    QString why;
                    if (!switchSays) {
                        why = unread;
                    } else if (!switchSays->none && kvmd::inputsListed(switchSays->state) >= 2) {
                        why = u"it does not say which of its inputs is on screen"_s;
                    } else {
                        why = u"it says it has no inputs to choose from"_s;
                    }
                    finish(inputRefused(input, ports ? std::optional<int>(ports->shown) : std::nullopt, why));
                    return;
                }
                if (readNumber < m_switchShownBy && input && !m_switchShown) {
                    // A read of its switch asked after this one, and shown already, said nothing of which computer is
                    // on screen (it failed, or did not say): this answer is no word of it now either (the outside
                    // review of 0.3.0, part B, z2.1).
                    letGoOf(line);
                    finish(inputRefused(input, std::nullopt,
                                        u"a newer read of its switch does not say which input is on screen"_s));
                    return;
                }
                if (readNumber < m_switchShownBy && input && m_switchShown) {
                    // A read of its switch asked after this one, and shown already (a look's, or another typing's),
                    // says another computer is on screen: this answer is superseded, and no word of what is on screen
                    // now (the outside re-check of 0.2.1, n2.2). Or it says the same computer, and calls it otherwise
                    // than it was called when the keys were named for it: this answer's own word of its name is the
                    // older, and was the one looked at (the seventh re-check of the outside review of 0.2.1, x2.1).
                    if (m_switchShown->shown != *input) {
                        letGoOf(line);
                        finish(
                            inputRefused(input, m_switchShown->shown, u"a newer read of its switch says otherwise"_s));
                        return;
                    }
                    if (const QString nowCalled = m_switchShown->list.at(*input).name; nowCalled != inputName) {
                        letGoOf(line);
                        finish(inputRenamed(*input, inputName, nowCalled));
                        return;
                    }
                }
                if (input && ports->list.at(*input).name != inputName) {
                    // The input named is on screen, and its switch calls it otherwise than it did when they were named:
                    // another computer may be on it (the outside review of 0.2.1, 2.5). (One put on it under the same
                    // name is not told, by this or by anything kvmd says.)
                    letGoOf(line);
                    finish(inputRenamed(*input, inputName, ports->list.at(*input).name));
                    return;
                }
                if (outBy.hasExpired()) {
                    // (Its answer came longer ago than they may follow it: this thread took it up too late. Nothing of
                    // them goes, and that is said as what it is: no connection kept them waiting.)
                    letGoOf(line);
                    finish(inputRefused(input, std::nullopt,
                                        u"this PC was too busy to send them within half a second of its answer"_s));
                    return;
                }
                // Handed to their line now: from here no stop reaches them, as for any typing (request()), but for
                // their being asked again (below).
                m_typingsWaiting.removeOne(typing);
                Ask sent = keys;
                sent.outBy = outBy;
                sent.headersAsSent.append("location"_ba);
                askOnKeysLine(line, sent, used,
                              [this, input, inputName, keys, tries, typing, finish, line, used,
                               stopsBefore = m_typingStops](base::Result<DeviceAsker::Reply> came,
                                                            QDeadlineTimer /*cameAt*/,
                                                            const QByteArray& shown) mutable {
                                  letGoOf(line);
                                  heardOn(shown, came.ok());
                                  if (!came) {
                                      // (Not out in its time, or not on a connection that spoke first: no word of the
                                      // KVM's being away.)
                                      std::optional<base::Error> never = keysThatNeverWent(input, came.error());
                                      finish(never ? std::move(*never) : failed(came.error(), true));
                                      return;
                                  }
                                  answered();
                                  Reply answer = replyOf(std::move(came).value());
                                  if (std::optional<base::Error> onto = sentOn(answer.status, answer.location)) {
                                      sentOnUnder(used, *onto);
                                      finish(std::move(*onto));
                                      return;
                                  }
                                  if (answer.status == 401 || answer.status == 403) {
                                      // (Refused for the session, and not done: asked again signed in afresh, and its
                                      // switch with them.)
                                      judge(used, tries,
                                            [this, input, inputName, keys, typing, finish, stopsBefore,
                                             answer = std::move(answer)](Refusal cameTo, const base::Error& why,
                                                                         Tries after) mutable {
                                                if (cameTo == Refusal::Over) {
                                                    finish(why);
                                                    return;
                                                }
                                                if (cameTo == Refusal::OnlyThat) {
                                                    finish(std::move(answer));
                                                    return;
                                                }
                                                if (m_typingStops != stopsBefore) {
                                                    // (And a stop was said since they were handed over: not signed in
                                                    // anew for, nor sent again. The outside review of 0.2.1, 2.4.)
                                                    finish(stoppedTyping());
                                                    return;
                                                }
                                                if (*typing) {
                                                    keysFor(input, inputName, keys, std::exchange(*typing, {}), after);
                                                }
                                            });
                                      return;
                                  }
                                  finish(std::move(answer));
                              });
            });
    });
}

void KvmdDevice::switchReadBeforeKeys(quint64 read, const std::optional<kvmd::Ports>& ports)
{
    // (The web's: what it says is what the status says from then on; where it did not say which, that is not known,
    // until the next look, which is due at once.) Another computer than this driver knew of is as a look finds one.
    // (Not where a read asked after it is shown already.)
    if (read < m_switchShownBy) {
        return;
    }
    showTheSwitch(read, ports);
    if (!m_status) {
        // (No look has ended yet: the first one, which is under way, takes what this read said as newer than its own
        // when it ends, and is looked at again then. The outside review of 0.2.1, 2.10.)
        return;
    }
    m_statusAt = now() - m_pace.freshMs - 1;
    emit statusChanged();
    emit switchReadCame();
}

base::Error KvmdDevice::inputRefused(std::optional<int> asked, std::optional<int> on, const QString& why)
{
    // (The web's input_refused, of a KVM that is not named: whoever tells it names it.)
    const QString said =
        on && asked
            ? u"It shows another computer than the one you saw (input %1): input %2 is on screen now."_s.arg(*asked + 1)
                  .arg(*on + 1)
            : u"qKVM could not tell which computer it shows now (%1), and keys and text go to the one on "
              "screen."_s.arg(why);
    return {"input_changed", (said + u" Nothing was sent: look at it again."_s).toStdString()};
}

base::Error KvmdDevice::inputRenamed(int input, const QString& was, const QString& is)
{
    const auto called = [](const QString& name) { return name.isEmpty() ? u"nothing"_s : u"\"%1\""_s.arg(name); };
    return {"input_changed", u"It may show another computer than the one you saw: input %1 was called %2 then, and is "
                             "called %3 now. Nothing was sent: look at it again."_s.arg(input + 1)
                                 .arg(called(was), called(is))
                                 .toStdString()};
}

base::Error KvmdDevice::oneInputRefused()
{
    // (The web's one_input_refused, of a KVM that is not named: whoever tells it names it.)
    return {"input_changed",
            "It has several inputs, and keys and text go to the computer on screen: this was sent as for a KVM of one "
            "input. Nothing was sent: look at it again."};
}

std::optional<base::Error> KvmdDevice::keysThatNeverWent(std::optional<int> asked, const base::Error& why)
{
    if (why.code == DeviceAsker::spokeFirstCode) {
        // (Over plain HTTP: something came on the connection made for them before they went. Nothing was sent, and
        // whatever speaks first there is not asked again.)
        return inputRefused(asked, std::nullopt, u"it sent something before its keys were sent"_s);
    }
    if (why.code == DeviceAsker::tooLateCode) {
        // (The web's _TooLate: nothing was sent, and what the KVM showed then is no witness of the computer the keys
        // would reach now.)
        return inputRefused(asked, std::nullopt, u"its keys waited for a connection to it after it was asked"_s);
    }
    return std::nullopt;
}

base::Error KvmdDevice::stoppedTyping()
{
    return {"stopped", "It was not done: whoever asked for it may no longer do that"};
}

void KvmdDevice::stopTyping()
{
    // (Counted first: a typing handed to its line already is not asked again after it.)
    ++m_typingStops;
    // (From a list of their own: whoever is answered may ask for another, which waits as this one did.)
    const auto waiting = std::exchange(m_typingsWaiting, {});
    for (const auto& typing : waiting) {
        if (*typing) {
            std::exchange(*typing, {})(stoppedTyping());
        }
    }
}

std::unique_ptr<OwnLive> KvmdDevice::makeLive()
{
    return std::make_unique<KvmdLive>(*this);
}

bool KvmdDevice::mayHaveBeenDone(const base::Error& error)
{
    // The question went out, and what came of it is not known. ("unreachable" is before anything
    // went out, and a certificate that is not the KVM's is before that.)
    return error.code == "timeout" || error.code == "dropped" || error.code == "action_unknown";
}

void KvmdDevice::openVideoLine(std::function<void(base::Result<std::unique_ptr<DeviceLine>>)> done)
{
    withToken([this, done = std::move(done)](const base::Result<QByteArray>& token) {
        if (!token) {
            done(token.error());
            return;
        }
        const QByteArray& pass = token.value();
        DeviceLine::Where where;
        where.address = m_where.address;
        where.asking = "/janus/ws"_ba;
        where.cookie = "auth_token="_ba + pass;
        where.knownByCertificate = m_where.knownByCertificate;
        where.certificate = m_where.certificate;
        DeviceLine::Limits limits;
        limits.letInWithinMs = m_pace.connectWithinMs;
        limits.largestFrameBytes = qint64{128} * 1024;
        limits.mostUnsentBytes = qint64{128} * 1024;
        auto line = std::make_unique<DeviceLine>(std::move(where), limits);
        line->receiveText("janus-protocol"_ba);
        m_videoLines.removeIf([](const auto& old) { return old == nullptr; });
        m_videoLines.append(line.get());
        connect(line.get(), &DeviceLine::letIn, this, [this] {
            m_wantedAt = now();
            keepAwake();
        });
        connect(line.get(), &DeviceLine::ended, this, [this, pass](DeviceLine::End why) {
            // (The web's _line: a session refused as not signed in, or as not allowed, is replaced once.)
            const bool refused = why == DeviceLine::End::SignedOut || why == DeviceLine::End::Refused;
            if (refused && session() == pass && now() >= m_videoAuthRetryAt) {
                m_videoAuthRetryAt = now() + m_pace.refusedHoldMs;
                if (m_where.twoFactor) {
                    askWhetherItHolds(pass, {});
                } else {
                    m_token.clear();
                }
            }
        });
        connect(this, &QObject::destroyed, line.get(), &DeviceLine::cut);
        done(std::move(line));
    });
}

void KvmdDevice::openConsole(std::function<void(base::Result<std::unique_ptr<KvmdConsoleLine>>)> done)
{
    withToken([this, done = std::move(done)](const base::Result<QByteArray>& token) {
        if (!token) {
            done(token.error());
            return;
        }
        const QByteArray& pass = token.value();
        // Under this very pass the KVM refused the line a moment ago, though it had only just
        // given the pass: it is not asked again so soon, and no password goes out.
        if (pass == m_lineRefusedUnder && now() < m_lineRefusedUntil) {
            done(lineNotAllowed());
            return;
        }
        KvmdConsoleLine::Where where;
        where.address = m_where.address;
        // Who asks is said as for the line that keeps the video awake: in the cookie, and in the address as well
        // only to a KVM known to be GL.iNet's, as its own page says it (SPEC.md section 8). "stream=0": this line
        // watches nothing.
        where.query = "stream=0"_ba + (m_glinet == std::optional<bool>(true) ? "&auth_token="_ba + pass : QByteArray());
        where.cookie = "auth_token="_ba + pass;
        where.knownByCertificate = m_where.knownByCertificate;
        where.certificate = m_where.certificate;
        auto line = std::make_unique<KvmdConsoleLine>(std::move(where));
        // A line that the KVM lets in under a pass says that it does not refuse the line under
        // that one: what was noted of it for the next refusal is noted no more.
        connect(line.get(), &KvmdConsoleLine::opened, this, [this, pass] {
            if (m_givenAfterALinesRefusal == pass) {
                m_givenAfterALinesRefusal.clear();
            }
            if (m_lineRefusedUnder == pass) {
                m_lineRefusedUnder.clear();
            }
        });
        done(std::move(line));
    });
}

void KvmdDevice::askWakeTargets(std::function<void(base::Result<QList<WakeTarget>>)> done)
{
    Ask list;
    list.path = u"/api/wol/list"_s;
    list.urgent = true;
    ask(list, [done = std::move(done)](const base::Result<QJsonObject>& said) {
        if (said) {
            done(kvmd::wakeTargetsFrom(said.value()));
        } else if (said.error().code == "bad_response") {
            done(QList<WakeTarget>{}); // a KVM of the maker that keeps no such list
        } else {
            done(said.error());
        }
    });
}

void KvmdDevice::tidy()
{
    if (now() - m_wantedAt > m_pace.restAfterMs) {
        // Nobody is looking: the last pictures, a megabyte each and more, need not be kept.
        m_frames.clear();
        m_unseen.clear();
        m_frameErrors.clear();
    }
}

std::optional<base::Error> KvmdDevice::passWasRefused(const QByteArray& pass)
{
    // Only the one that is held: a line that was made with an older pass says nothing of the
    // one that replaced it.
    if (pass.isEmpty() || session() != pass) {
        return std::nullopt;
    }
    if (m_where.twoFactor && pass != m_lineRefusedUnder) {
        // (Whether it is the pass or the line that the KVM refuses is asked of the KVM, and no pass is given up for
        // the asking: the next line asked for is told what it said.)
        askWhetherItHolds(pass, [this, pass](SessionIs is, const base::Error& /*why*/) {
            if (is == SessionIs::Held) {
                m_lineRefusedUnder = pass;
                m_lineRefusedUntil = now() + m_pace.signInRetryMs;
            }
        });
        return std::nullopt;
    }
    // Refused under a pass the KVM has only just given, or under which it refused the line in
    // this way before: it is the line that it refuses, and not the pass, which every other
    // question is served under. Given up for lost, it had every asking for keyboard and mouse
    // throw a session away that works, and post the password again.
    if (pass == m_givenAfterALinesRefusal || pass == m_lineRefusedUnder) {
        m_lineRefusedUnder = pass;
        m_lineRefusedUntil = now() + m_pace.signInRetryMs;
        return lineNotAllowed();
    }
    // The session ran out, or kvmd was started anew, for all that is known. What follows is the
    // next question's: it signs in anew (withToken), and the pass it is given is the one a line
    // is next asked for with.
    m_token.clear();
    m_lineHadThePassForgotten = true;
    return std::nullopt;
}

} // namespace qkvm::core
