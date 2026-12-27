#include <qkvm/core/amt_asker.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

#include <QElapsedTimer>
#include <QTimer>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

qint64 steadyMs()
{
    static const QElapsedTimer since = [] {
        QElapsedTimer started;
        started.start();
        return started;
    }();
    return since.elapsed();
}

SignInPacing& pacingOf(const AmtAsker::Pace& pace)
{
    return pace.pacing ? *pace.pacing : SignInPacing::program();
}

AmtSignIns& signInsOf(const AmtAsker::Pace& pace)
{
    return pace.signIns ? *pace.signIns : AmtSignIns::program();
}

SignInPacing::Steps stepsOf(const AmtAsker::Pace& pace)
{
    // (A sign-in is out at most its line's whole: to be let in, its own wait for an answer, the rest of it.)
    return SignInPacing::Steps{pace.refusedHoldMs, pace.signInRetryMs,
                               SignInPacing::outFor(pace.connectWithinMs, pace.signInQuietMs, pace.transferMs)};
}

int minutesOf(qint64 ms)
{
    return std::max(1, static_cast<int>(std::lround(static_cast<double>(ms) / 60'000.0)));
}

// Whether an asker's line fell while it sat idle, the engine having closed it: the question is asked once more (the
// web's `again`). Not an answer that was too large, which is told by the same code.
bool lineFellIdle(const base::Error& why)
{
    return why.code == DeviceAsker::lineFell().code && why.message == DeviceAsker::lineFell().message;
}

} // namespace

// --- AmtSignIns ---------------------------------------------------------------------------------------------------

AmtSignIns::AmtSignIns(std::function<qint64()> clockMs)
    : m_clockMs(clockMs ? std::move(clockMs) : std::function<qint64()>(steadyMs))
{}

AmtSignIns& AmtSignIns::program()
{
    static AmtSignIns kept;
    return kept;
}

qint64 AmtSignIns::now() const
{
    return m_clockMs();
}

void AmtSignIns::taken(const SignInPacing::Mark& mark)
{
    m_kept.insert(mark, Kept{true, 0, false, ++m_order});
    while (m_kept.size() > mostKept) {
        auto oldest = m_kept.begin();
        for (auto one = m_kept.begin(); one != m_kept.end(); ++one) {
            if (one->order < oldest->order) {
                oldest = one;
            }
        }
        m_kept.erase(oldest);
    }
}

bool AmtSignIns::takenBefore(const SignInPacing::Mark& mark) const
{
    const auto found = m_kept.constFind(mark);
    return found != m_kept.constEnd() && found->taken;
}

bool AmtSignIns::refusing(const SignInPacing::Mark& mark) const
{
    // (Until the wait its refusal set has run out: a hold after that is of another kind, and said as its own. R9.)
    const auto found = m_kept.constFind(mark);
    return found != m_kept.constEnd() && !found->taken && now() < found->untilMs;
}

bool AmtSignIns::lastTry(const SignInPacing::Mark& mark) const
{
    const auto found = m_kept.constFind(mark);
    return found != m_kept.constEnd() && found->lastTried;
}

bool AmtSignIns::refused(const SignInPacing::Mark& mark, SignInPacing& pacing, const SignInPacing::Steps& steps,
                         qint64 refusingWaitMs, qint64 lastTryMs, const std::optional<SignInPacing::Sent>& answering)
{
    const qint64 at = now();
    const auto waits = [&](qint64 waitMs) {
        if (answering) {
            pacing.later(mark, waitMs, *answering);
        } else {
            pacing.later(mark, waitMs);
        }
    };
    const auto found = m_kept.find(mark);
    if (found != m_kept.end() && (found->taken || at < found->untilMs)) {
        // Taken before and not refused since, or refused and tried again before the wait was over (a person who typed
        // it, say: each try keeps the engine refusing): the engine refusing this PC, and nothing sent for the wait.
        found->taken = false;
        found->untilMs = at + refusingWaitMs;
        found->lastTried = false;
        waits(refusingWaitMs);
        return true;
    }
    if (found != m_kept.end() && !found->lastTried) {
        // Refused the first time after that wait: tried once more, a while later, before it is a verdict (a real engine
        // left quiet that long refused the next sign-in still, and let the web in 75 s later).
        found->untilMs = at + lastTryMs;
        found->lastTried = true;
        waits(lastTryMs);
        return true;
    }
    if (found != m_kept.end()) {
        m_kept.erase(found);
    }
    pacing.saidNo(mark, steps);
    return false;
}

void AmtSignIns::forgetPlace(const QUrl& address, const SignInPacing& pacing)
{
    const QString where = address.toString(QUrl::FullyEncoded);
    for (auto one = m_kept.begin(); one != m_kept.end();) {
        // (A sign-in that is out stays, as in the pacing: its answer settles it, by the asker or its line alone.)
        const std::optional<SignInPacing::Kept> standing = pacing.standing(one.key());
        const bool out = standing && standing->out != 0;
        one = one.key().address == where && !out ? m_kept.erase(one) : std::next(one);
    }
}

// --- AmtAsker -----------------------------------------------------------------------------------------------------

struct AmtAsker::Question {
    QByteArray envelope;
    std::function<void(base::Result<amt::Soap>)> then;
    bool relogged = false;      // signed in once more after a no to it
    bool answeredStale = false; // a nonce that ran out was answered once
    bool askedAgain = false;    // its line fell, or was gone before it went (T1), and it was asked once more
    bool movesOn = false;       // it moves the engine on (a Pull): never asked again where its line fell (T5)
    QByteArray signedUnder;     // the nonce it was last signed with
    // A command: the nonce it is bound to (command()). It is never signed in for, nor sent twice.
    std::optional<QByteArray> under;
};

// A sign-in that is out: what its answer is told to, by this asker, or where it went meanwhile, by its line alone.
struct AmtAsker::SignInOut {
    QPointer<AmtAsker> asker;
    DeviceAsker* line = nullptr;
    std::shared_ptr<SignInPacing> pacing;
    std::shared_ptr<AmtSignIns> signIns;
    SignInPacing::Mark mark;
    SignInPacing::Steps steps;
    SignInPacing::Sent sent;
    qint64 refusingWaitMs = 0;
    qint64 lastTryMs = 0;
    QByteArray realm;           // of the challenge it answers
    bool answeredStale = false; // a nonce that ran out was answered once
    bool retried = false;       // a plain no to a password taken before was answered once, or it is signIn's afterANo
    // A sign-in of it reached the engine and was answered (a no, a nonce that ran out), and it went once more: whatever
    // that comes to, it is never put back (R3).
    bool heard = false;
    // ...and one of those answers was a plain no to a password the engine took before: whatever the once more comes to
    // short of a yes, that no is counted (N2).
    bool plainNoHeard = false;
};

base::Error AmtAsker::passwordRefused()
{
    return {"auth_failed", "Login rejected - check the username and password"};
}

base::Error AmtAsker::noPasswordSaved()
{
    return {"no_password", "No password saved for this device"};
}

base::Error AmtAsker::notSigningIn(const std::string& why)
{
    return {"no_sign_in", "The device does not sign qKVM in (" + why + "). It is asked again shortly."};
}

base::Error AmtAsker::engineRefusing(bool last, const Pace& pace)
{
    const int waited = minutesOf(pace.refusingWaitMs);
    if (last) {
        return {
            "no_sign_in",
            u"Its management engine still refused sign-ins from qKVM after %1 minutes of quiet, with the password it "
            u"took before: qKVM tries once more in %2 minutes, and takes the password for wrong if it is refused "
            u"then. If the password was changed on the PC, edit the card and type it."_s.arg(waited)
                .arg(minutesOf(pace.lastTryMs))
                .toStdString()};
    }
    return {"no_sign_in",
            u"Its management engine refuses sign-ins from qKVM for now, with the password it took before. Intel AMT "
            u"does so for a while after failed sign-ins from one address (another tool's on this computer count too), "
            u"and every try meanwhile keeps it refusing: qKVM tries again in %1 minutes. If the password was changed "
            u"on the PC, edit the card and type it."_s.arg(waited)
                .toStdString()};
}

base::Error AmtAsker::notAnEngine(bool itRefusedASignedOne)
{
    if (itRefusedASignedOne) {
        // (The question it refused went signed, for the engine signed in to: a Digest answer made with the password,
        // not the password itself. Nothing went to it after that: 1-N3.)
        return {"bad_response", "What answers at this address asks for a Digest sign-in, and does not say that it is "
                                "an Intel AMT engine (by its Server header or its realm): the question it refused went "
                                "with a Digest answer made with the password, not the password itself, and nothing "
                                "more goes to it"};
    }
    return {"bad_response", "What answers at this address asks for a Digest sign-in, and does not say that it is an "
                            "Intel AMT engine (by its Server header or its realm): nothing of the password went to it"};
}

base::Error AmtAsker::notBound()
{
    return {notBoundCode, "The engine handed out another nonce since it said which PC it is"};
}

base::Error AmtAsker::refusedBound()
{
    return {refusedBoundCode, "The engine refused the command, which was signed under the nonce of its word on which "
                              "PC it is"};
}

base::Error AmtAsker::perhapsDone()
{
    return {"timeout", "The machine's answer to the command did not come back: it may have been done. Look at the PC "
                       "before trying again."};
}

base::Error AmtAsker::unreadableAnswer()
{
    return {"timeout", "The machine's answer to the command could not be read: it may have been done. Look at the PC "
                       "before trying again."};
}

AmtAsker::AmtAsker(Where where, QString password, Pace pace, QObject* parent)
    : QObject(parent), m_where(std::move(where)), m_password(SecretText::takenFrom(password)), m_pace(std::move(pace))
{
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): this asker's, or a sign-in's that outlives it (~AmtAsker)
    m_line = new DeviceAsker(DeviceAsker::Where{m_where.address, m_where.knownByCertificate, m_where.certificate},
                             DeviceAsker::Times{m_pace.connectWithinMs, m_pace.quietMs, m_pace.transferMs},
                             DeviceAsker::Carried{DeviceAsker::Carried::In::Digest, {}}, this);
    // (One question at a time, each signed with a count one higher than the last: two that crossed on two connections
    // would be a replay to an engine that checks the counts.)
    m_line->keepToOneConnection();
    if (!m_where.at.isNull()) {
        // (To that one address alone, before anything is asked; where it cannot be, nothing is: go.)
        if (const base::Result<void> held = m_line->onlyTo(m_where.at); !held) {
            m_heldToNone = held.error();
        }
    }
    connect(m_line, &DeviceAsker::showedItsCertificate, this, &AmtAsker::showedItsCertificate);
}

AmtAsker::~AmtAsker()
{
    if (m_line == nullptr || (m_out == nullptr && !m_commandOut)) {
        return;
    }
    // Its sign-in's answer, or its command's, is still to come: the line goes once it came, and the pacing is told what
    // a sign-in came to (cameAfterwards); a command's answer, nobody. Nothing else of this asker's is asked on it. (One
    // question is out at a time: never both.) A sign-in of which nothing has gone, its line still being made, goes no
    // more once this is gone (DeviceAsker::Ask::wantedBy); a command goes on, as ever (sendCommand).
    if (m_out != nullptr) {
        m_out->asker.clear();
    }
    disconnect(m_line, nullptr, this, nullptr);
    m_line->setParent(nullptr);
}

SignInPacing& AmtAsker::pacing() const
{
    return pacingOf(m_pace);
}

AmtSignIns& AmtAsker::signIns() const
{
    return signInsOf(m_pace);
}

SignInPacing::Mark AmtAsker::markOf(const Where& where, QStringView password)
{
    return SignInPacing::what(u"login", where.address, where.user, password);
}

SignInPacing::Mark AmtAsker::mark() const
{
    return markOf(m_where, m_password.view());
}

void AmtAsker::tryAfresh(const Where& where, const QString& password, const Pace& pace)
{
    // (One mark for both ports: this lifts the redirection port's wait as well.)
    pacingOf(pace).forget(where.address, where.user, password);
}

void AmtAsker::forgetPlace(const QUrl& address, const Pace& pace)
{
    pacingOf(pace).forgetPlace(address);
    signInsOf(pace).forgetPlace(address, pacingOf(pace));
}

bool AmtAsker::refusedOnTheOtherPort(const Where& where, QStringView password, const Pace& pace,
                                     const std::optional<SignInPacing::Sent>& answering)
{
    return signInsOf(pace).refused(markOf(where, password), pacingOf(pace), stepsOf(pace), pace.refusingWaitMs,
                                   pace.lastTryMs, answering);
}

std::optional<base::Error> AmtAsker::heldNow(const Where& where, QStringView password, const Pace& pace)
{
    const SignInPacing::Mark mark = markOf(where, password);
    const SignInPacing& pacing = pacingOf(pace);
    if (pacing.waitLeftMs(mark) <= 0) {
        return std::nullopt;
    }
    const AmtSignIns& signIns = signInsOf(pace);
    if (signIns.refusing(mark)) {
        // (The engine refusing this PC, as either port found: said as that, also to an asker made anew.)
        return engineRefusing(signIns.lastTry(mark), pace);
    }
    if (pacing.times(mark) > 0) {
        return passwordRefused();
    }
    return notSigningIn("a sign-in to it is under way, or the last one came to nothing");
}

std::optional<base::Error> AmtAsker::held() const
{
    std::optional<base::Error> standing = heldNow(m_where, m_password.view(), m_pace);
    if (standing && standing->code == "no_sign_in" && !signIns().refusing(mark()) && m_signInError && m_heldAs &&
        pacing().standing(mark()) == m_heldAs) {
        // (In its own words while the hold it noted itself is the one that stands, as the web says it: `_not_yet`.)
        return m_signInError;
    }
    return standing;
}

base::Error AmtAsker::heldBack(const base::Error& why, const std::optional<SignInPacing::Sent>& answering)
{
    const SignInPacing::Mark mark = this->mark();
    if (answering) {
        pacing().unanswered(mark, stepsOf(m_pace), *answering);
    } else {
        pacing().unanswered(mark, stepsOf(m_pace));
    }
    m_signInError = pacing().times(mark) > 0 ? passwordRefused() : notSigningIn(why.message);
    m_heldAs = pacing().standing(mark);
    return *m_signInError;
}

base::Error AmtAsker::cameToNothing(const SignInOut& out, const base::Error& why)
{
    // (Where the engine said a plain no to a password it took before, and the once more came to nothing: held back as a
    // sign-in that came to nothing, ten seconds at first, that password would go again and again while the engine
    // refuses this PC, each try keeping it refusing, and a password changed on the PC would never be judged. Counted as
    // the no it is, once. N2.)
    return out.plainNoHeard ? countedNo(out) : heldBack(why, out.sent);
}

base::Error AmtAsker::countedNo(const SignInOut& out)
{
    const bool engineRefuses =
        signIns().refused(out.mark, pacing(), out.steps, out.refusingWaitMs, out.lastTryMs, out.sent);
    m_signInError = engineRefuses ? engineRefusing(signIns().lastTry(out.mark), m_pace) : passwordRefused();
    m_heldAs = pacing().standing(out.mark);
    return *m_signInError;
}

bool AmtAsker::signedOnItsLineAlone() const
{
    // Over TLS every line, a new one too, shows the certificate the engine is known by (or one Windows trusts for its
    // name) before a byte of a question goes, and Qt makes a new line after every 401 it does not answer itself: there
    // the line is the engine's already. Over plain HTTP nothing but the question asked without the password says what
    // answers on a line (T1).
    return m_where.address.scheme() != "https"_L1;
}

DeviceAsker::Ask AmtAsker::asking(const QByteArray& envelope, int quietMs, bool signIn, bool withThePassword,
                                  bool answersTheChallenge)
{
    // (The challenge the last 401 gave is answered right behind it or not at all on its word: whatever is asked now
    // takes that turn.)
    const bool justGiven = std::exchange(m_challengeJustGiven, false);
    DeviceAsker::Ask ask;
    ask.method = "POST"_ba;
    ask.path = QString::fromLatin1(amt::wsman);
    ask.body = envelope;
    ask.bodyIs = amt::soapKind;
    ask.largest = amt::mostAnswerBytes;
    ask.quietMs = quietMs;
    // (A sign-in carries what the engine counts: it may have reached it before Qt says it went, and is never told "not
    // there" on a guess.)
    ask.doesSomething = signIn;
    // Over plain HTTP what carries an answer made of the password goes only on the line the engine was asked on without
    // it, and said there that it is an engine: never on a line made anew meanwhile, where whoever answers was not asked
    // (lineMadeAnew, nothing sent: T1). The question asked without it is the one that line is read by.
    // But an engine may say with every 401 that it closes the line it came on, and close it (step 6 found one doing so
    // on every 401, signed or not, and taking its nonce on a new line): what answers that 401 with its challenge goes
    // once on a line made anew to the very address that line reached and its port, which said it is an engine; never to
    // whatever the name is found at then, and nothing but that answer (no command, nothing asked later on its word).
    if (signedOnItsLineAlone()) {
        ask.beforeAPassword = !withThePassword;
        ask.onItsLine = withThePassword;
        ask.anewToItsPeer = answersTheChallenge && justGiven;
    }
    ask.headersAsSent.append("www-authenticate"_ba);
    ask.headersAsSent.append("server"_ba);
    return ask;
}

void AmtAsker::later(std::function<void()> what)
{
    QTimer::singleShot(0, this, std::move(what));
}

void AmtAsker::ask(QByteArray envelope, std::function<void(base::Result<amt::Soap>)> then, bool movesOn)
{
    auto question = std::make_shared<Question>();
    question->envelope = std::move(envelope);
    question->then = std::move(then);
    question->movesOn = movesOn;
    m_waiting.append(std::move(question));
    later([this] { next(); });
}

void AmtAsker::command(QByteArray envelope, QByteArray under, std::function<void(base::Result<amt::Soap>)> then)
{
    auto question = std::make_shared<Question>();
    question->envelope = std::move(envelope);
    question->then = std::move(then);
    question->under = std::move(under);
    // (Before the questions that wait: a command waits for the one out, never for a look's queue. M7.)
    m_waiting.prepend(std::move(question));
    later([this] { next(); });
}

void AmtAsker::next()
{
    if (m_busy || m_waiting.isEmpty()) {
        return;
    }
    m_busy = true;
    go(m_waiting.takeFirst());
}

QByteArray AmtAsker::boundTo(const QByteArray& nonce) const
{
    // (A nonce is printable ASCII without a line's end: the mark cannot be another nonce's of another line.)
    return nonce.isEmpty() ? QByteArray() : nonce + '\n' + QByteArray::number(m_era);
}

void AmtAsker::finish(const std::shared_ptr<Question>& question, base::Result<amt::Soap> came, const QByteArray& under)
{
    m_busy = false;
    // (A 401 this question ended on is no word for the next: that one asks without the password first where its line
    // is gone.)
    m_challengeJustGiven = false;
    m_answeredUnder = came ? boundTo(under) : QByteArray();
    const QPointer<AmtAsker> self(this);
    if (question->then) {
        std::exchange(question->then, {})(std::move(came));
    }
    if (self != nullptr && !m_waiting.isEmpty()) {
        later([this] { next(); });
    }
}

void AmtAsker::go(const std::shared_ptr<Question>& question)
{
    if (m_heldToNone) {
        // (No sign-in either, and nothing noted against the password: none went.)
        finish(question, *m_heldToNone);
        return;
    }
    if (question->under) {
        sendCommand(question);
        return;
    }
    signIn(question->relogged, [this, question](std::optional<base::Error> why) {
        if (why && why->code == DeviceAsker::lineMadeAnewCode && !question->askedAgain) {
            // The sign-in found the line the engine was asked on gone, and went nowhere: asked again from the start,
            // once (T1).
            question->askedAgain = true;
            go(question);
            return;
        }
        if (why) {
            finish(question, std::move(*why));
            return;
        }
        sendSigned(question);
    });
}

void AmtAsker::forgetTheLine()
{
    // The line the engine was asked on without the password is gone, and with it what its 401 said (T1): the next
    // question asks it without the password on the new line first. (The realm the password was taken in stays: an
    // engine that answers in it there is asked the question with no sign-in counted, signIn.)
    m_challenge.reset();
    m_challengeOfAnEngine = false;
}

void AmtAsker::heedTheRefusal()
{
    // The engine refusing this PC, as either port found, with its wait not over: nothing signed goes meanwhile, signed
    // in or not (T16). Signed in no longer, this asker says the hold as a new one would.
    if (!m_realm.isEmpty() && signIns().refusing(mark()) && pacing().waitLeftMs(mark()) > 0) {
        m_realm.clear();
    }
}

void AmtAsker::sendSigned(const std::shared_ptr<Question>& question)
{
    if (!m_challenge) {
        // (Signed in means a challenge was answered: none is a sign-in let go of meanwhile. Signed in again.)
        m_realm.clear();
        go(question);
        return;
    }
    const QByteArray authorization = signedWith(*m_challenge);
    if (authorization.isEmpty()) {
        finish(question, unsignedWhy());
        return;
    }
    question->signedUnder = m_challenge->nonce;
    m_line->send(asking(question->envelope, m_pace.quietMs, false, true, true), authorization,
                 [this, question](const base::Result<DeviceAsker::Reply>& reply) { answered(question, reply); });
}

void AmtAsker::sendCommand(const std::shared_ptr<Question>& question)
{
    // Only under the nonce it is bound to, and only while signed in under it: an engine takes only nonces it handed
    // out, so what takes the command is what answered under it, however the address changed hands meanwhile. Another
    // nonce since (a no, one that ran out, a sign-in, a line made anew: T1) is another answer than that one: nothing
    // goes; nor while the engine refuses this PC (T16). Nor where the nonce is the same text, handed out again on
    // another line or in another realm since (R7): what hands it out there was not asked which PC it is.
    heedTheRefusal();
    const QByteArray under = question->under.value_or(QByteArray());
    if (m_realm.isEmpty() || !m_challenge || under.isEmpty() || boundTo(m_challenge->nonce) != under) {
        finish(question, notBound());
        return;
    }
    const QByteArray authorization = signedWith(*m_challenge);
    if (authorization.isEmpty()) {
        finish(question, unsignedWhy());
        return;
    }
    question->signedUnder = m_challenge->nonce;
    // (As one that does something: never told "not there" on a guess, nor asked again by Qt where its line falls.)
    // Where this asker goes while it is out, it is not aborted (the design's section 4, the outside review of AMT steps
    // 1 to 4, L2): its line stays until its answer, which nobody is told of, and goes then.
    m_commandOut = true;
    m_line->send(
        asking(question->envelope, m_pace.quietMs, true, true, false), authorization,
        [self = QPointer<AmtAsker>(this), line = m_line, question](const base::Result<DeviceAsker::Reply>& reply) {
            if (self == nullptr) {
                line->deleteLater();
                return;
            }
            self->m_commandOut = false;
            self->commandAnswered(question, reply);
        });
}

void AmtAsker::commandAnswered(const std::shared_ptr<Question>& question, const base::Result<DeviceAsker::Reply>& reply)
{
    if (!reply && reply.error().code == DeviceAsker::lineMadeAnewCode) {
        // The line the nonce it is bound to was handed out on is gone, and nothing of it went on the new one (T1):
        // not bound, and whoever sent it asks which PC answers again, without the password first.
        forgetTheLine();
        finish(question, notBound());
        return;
    }
    if (!reply) {
        // It went on its way, and its answer broke off or did not come in time: it may have been done, and it is not
        // pressed twice. (Not where it never went: no line, another certificate, a question not fit to be sent.)
        const std::string& code = reply.error().code;
        finish(question, code == "timeout" || code == "dropped" ? perhapsDone() : reply.error());
        return;
    }
    const DeviceAsker::Reply& said = reply.value();
    if (said.status == 401) {
        // A no to a command bound to a nonce: it was not done. However it is worded (a nonce that ran out, another
        // engine's no, a sign-in that ran out), whoever sent it asks which PC answers again; nothing signs in for it.
        // (It went signed: where what said no does not say it is an engine, what is said of that from now on says so.)
        const bool fresh = challenged(said).has_value();
        m_signedToNoEngine = m_signedToNoEngine || !m_challengeOfAnEngine;
        if (!fresh) {
            // (And that it went signed, as every word of an answer that refused a signed one says: F15 of the outside
            // code review of 0.4.0.)
            finish(question, base::Error{"action_failed", "It was not done: the machine refused the command without "
                                                          "saying how it is to be signed in to. The command went with "
                                                          "a Digest answer made with the password, not the password "
                                                          "itself"});
            return;
        }
        finish(question, refusedBound());
        return;
    }
    base::Result<amt::Soap> soap = amt::soapOf(said.status, said.kind, said.body);
    if (!soap && !(said.status >= 400 && said.status < 500)) {
        // Taken in, and answered with what says neither yes nor no: it may have been done (a 4xx is a no).
        finish(question, unreadableAnswer());
        return;
    }
    finish(question, std::move(soap), question->signedUnder);
}

void AmtAsker::answered(const std::shared_ptr<Question>& question, const base::Result<DeviceAsker::Reply>& reply)
{
    if (!reply) {
        if (question->movesOn && lineFellIdle(reply.error())) {
            // It may have reached the engine before its line fell, and moved it on (a Pull, its place in a listing):
            // not asked again, which could skip what it moved past; whoever asked begins again (T5). The line is gone,
            // as below.
            if (signedOnItsLineAlone()) {
                forgetTheLine();
            }
            finish(question, reply.error());
            return;
        }
        const bool lineGone = lineFellIdle(reply.error()) || reply.error().code == DeviceAsker::lineMadeAnewCode;
        if (lineGone && !question->askedAgain) {
            // A connection the engine closed while it sat idle, under the question or before it went: asked once more
            // (a question changes nothing). Over plain HTTP nothing signed goes on the new line before the engine was
            // asked there without the password (T1). Through signIn, as every question: where the engine began refusing
            // this PC meanwhile, nothing signed goes (T16, R8).
            question->askedAgain = true;
            if (signedOnItsLineAlone()) {
                forgetTheLine();
            }
            go(question);
            return;
        }
        finish(question, reply.error());
        return;
    }
    const DeviceAsker::Reply& said = reply.value();
    if (said.status != 401) {
        finish(question, amt::soapOf(said.status, said.kind, said.body), question->signedUnder);
        return;
    }
    const std::optional<amt::Challenge> fresh = challenged(said);
    m_signedToNoEngine = m_signedToNoEngine || (!question->signedUnder.isEmpty() && !m_challengeOfAnEngine);
    if (fresh && !m_challengeOfAnEngine) {
        // What refused it does not say it is an engine (M1, T2): nothing made of the password answers it, nor is a
        // sign-in tried on its word. (The question it refused went signed: said so, 1-N3.)
        m_realm.clear();
        finish(question, notAnEngine(true));
        return;
    }
    if (fresh && fresh->stale && !question->answeredStale) {
        // The nonce ran out, and the engine says so: the same question, with the new one. Through signIn: where the
        // engine began refusing this PC while it was out, nothing signed goes (T16, R8).
        question->answeredStale = true;
        go(question);
        return;
    }
    m_realm.clear();
    if (question->relogged) {
        // It takes the password and refuses the question after it. No verdict on the password (it was just taken):
        // held back as a sign-in that came to nothing, so that it is not sent again at every look.
        finish(question,
               heldBack(base::Error{"bad_response", "The machine takes the sign-in and refuses the request after it"},
                        std::nullopt));
        return;
    }
    // The password was changed on the PC, or the engine restarted, or another client had the nonce: signed in once
    // more, counted. Or another engine has the address now, in the same realm, and knows none of the nonces the one
    // before handed out: what is answered from here on is that sign-in's (T14).
    question->relogged = true;
    ++m_era;
    go(question);
}

std::optional<amt::Challenge> AmtAsker::challenged(const DeviceAsker::Reply& reply)
{
    std::optional<amt::Challenge> challenge = amt::challengeFrom(reply.headersAsSent.value("www-authenticate"_ba));
    // Every 401 is judged whole, whatever nonce it hands out, one it handed out before among them (T2): the challenge
    // that stands is the last 401's, and only where what gave it says it is an engine (M1). A 401 with none this
    // answers, or one from what does not say it is an engine, leaves none: the next sign-in asks without the password.
    const QByteArray server = reply.headersAsSent.value("server"_ba);
    m_challengeOfAnEngine = challenge.has_value() && amt::looksLikeAnEngine(server, challenge);
    m_challenge = m_challengeOfAnEngine ? challenge : std::nullopt;
    m_challengeJustGiven = m_challengeOfAnEngine;
    m_signedToNoEngine = m_signedToNoEngine && !m_challengeOfAnEngine;
    if (!challenge) {
        return std::nullopt;
    }
    if (!m_realmSeen.isEmpty() && challenge->realm != m_realmSeen) {
        // Another realm than the engine had: perhaps another engine has the address now (a new lease), whether its no
        // was a plain one or said that a nonce ran out. A command bound before it is not bound, whatever nonce it hands
        // out (R7).
        m_realmChanged = true;
        ++m_era;
    }
    m_realmSeen = challenge->realm;
    return challenge;
}

QByteArray AmtAsker::signedWith(const amt::Challenge& challenge)
{
    if (!m_challengeOfAnEngine) {
        return {};
    }
    int count = 1;
    for (qsizetype at = 0; at < m_counts.size(); ++at) {
        if (m_counts.at(at).first == challenge.nonce) {
            count = m_counts.at(at).second + 1;
            m_counts.removeAt(at);
            break;
        }
    }
    m_counts.append({challenge.nonce, count});
    constexpr qsizetype fewNonces = 8;
    while (m_counts.size() > fewNonces) {
        m_counts.removeFirst();
    }
    return amt::answerTo(challenge, count, m_where.user, m_password.view(), "POST", amt::wsman);
}

base::Error AmtAsker::unsignedWhy() const
{
    return m_challengeOfAnEngine ? DeviceAsker::notFitToBeSent() : notAnEngine(m_signedToNoEngine);
}

void AmtAsker::signIn(bool afterANo, SignedIn done)
{
    heedTheRefusal();
    if (!m_realm.isEmpty() && m_challenge) {
        done(std::nullopt);
        return;
    }
    if (!m_realm.isEmpty()) {
        // Signed in, and the line it was signed in on is gone (T1): the engine is asked without the password on the new
        // one first (askTheChallenge).
        askTheChallenge(afterANo, std::move(done));
        return;
    }
    if (m_password.isEmpty()) {
        done(noPasswordSaved());
        return;
    }
    if (!amt::isAUserName(m_where.user)) {
        done(base::Error{"invalid", "The user name holds characters a sign-in header cannot carry"});
        return;
    }
    if (std::optional<base::Error> standing = held()) {
        if (pacing().onlyOut(mark())) {
            waitForTheOther(afterANo, std::move(done));
            return;
        }
        done(std::move(*standing));
        return;
    }
    if (!m_challenge) {
        askTheChallenge(afterANo, std::move(done));
        return;
    }
    signInWith(afterANo, std::move(done));
}

void AmtAsker::waitForTheOther(bool afterANo, SignedIn done)
{
    // Another asker's sign-in with it is out (this engine's other port's, a box's): what it comes to is waited for, as
    // the web's second asker waits for the one sign-in, and then looked at again: its no is this one's no too; after a
    // yes this one signs in itself. The 401 it would have answered is no word for it after the wait (W1): what answers
    // a 401 follows it only right behind it, so a line that 401 closed is found gone, and the engine is asked without
    // the password again (go, lineMadeAnew), its 401 followed at once.
    m_challengeJustGiven = false;
    const SignInPacing::Mark mark = this->mark();
    pacing().whenSettled(mark, this, pacing().waitLeftMs(mark) + 5,
                         [this, afterANo, done = std::move(done)]() mutable { signIn(afterANo, std::move(done)); });
}

void AmtAsker::askTheChallenge(bool afterANo, SignedIn done)
{
    // Asked without the password first: the engine says how it wants to be signed in to (its realm, a nonce). Nothing
    // of the password is made before that is known. (The smallest question there is, and one every account may ask.)
    // Where it was signed in on a line that is gone (T1), it is signed in no longer until this answers: an engine's
    // 401 in the realm the password was taken in signs it in again on this line, with no sign-in counted (one question
    // more for each new line, and no more); another realm is signed in to as any engine is, and what does not say it
    // is an engine gets nothing.
    const QByteArray signedIn = std::exchange(m_realm, {});
    // (What is signed from here on goes on the line this is answered on: a command bound before it is not bound, R7.)
    ++m_era;
    m_line->send(
        asking(amt::getOf(amt::generalSettings), m_pace.quietMs, false, false, false), {},
        [this, afterANo, signedIn, done = std::move(done)](const base::Result<DeviceAsker::Reply>& reply) mutable {
            if (!reply) {
                // (Nothing learned of what answers: signed in as it was, and still asked without the password first.)
                m_realm = signedIn;
                done(reply.error());
                return;
            }
            const int status = reply.value().status;
            if (status >= 500 || status == 429) {
                // One of its moments, or too many asking: it said neither what it is nor how it is to be
                // signed in to. Asked again after a while, not at every look.
                done(heldBack(
                    base::Error{
                        "bad_response",
                        u"The machine did not say whether it asks for a sign-in (HTTP %1)"_s.arg(status).toStdString()},
                    std::nullopt));
                return;
            }
            if (status != 401 || !challenged(reply.value())) {
                // It answers a question that needs a sign-in without asking for one, or asks for one of another
                // kind (Basic, say): not something this program signs in to, and the password is not sent
                // anywhere on the strength of it.
                done(base::Error{
                    "bad_response",
                    u"The machine does not ask for a Digest sign-in as Intel AMT does (HTTP %1)"_s.arg(status)
                        .toStdString()});
                return;
            }
            if (!m_challengeOfAnEngine) {
                // It asks for one, and does not say it is an engine (its Server header, its realm): over plain HTTP
                // nothing else says what answers at the address, and no answer to it is made of the password. (The
                // outside review of AMT steps 1 to 4, M1. Where a question signed with it met what is no engine since
                // an engine's last word, that is said: 030e-1-N3.)
                done(notAnEngine(m_signedToNoEngine));
                return;
            }
            if (!signedIn.isEmpty() && m_challenge->realm == signedIn) {
                // Signed in again on this line; looked at as every sign-in is (signIn): where the engine began refusing
                // this PC while this was out, nothing signed goes (T16, R8).
                m_realm = signedIn;
                signIn(afterANo, std::move(done));
                return;
            }
            signInWith(afterANo, std::move(done));
        });
}

void AmtAsker::signInWith(bool afterANo, SignedIn done)
{
    // Looked at again just before it is counted: another asker of this engine may have sent the same password while the
    // challenge was asked, and heard a no, or have it out still.
    if (std::optional<base::Error> standing = held()) {
        if (pacing().onlyOut(mark())) {
            waitForTheOther(afterANo, std::move(done));
            return;
        }
        done(std::move(*standing));
        return;
    }
    auto out = std::make_shared<SignInOut>();
    out->asker = this;
    out->line = m_line;
    out->pacing = m_pace.pacing;
    out->signIns = m_pace.signIns;
    out->mark = mark();
    out->steps = stepsOf(m_pace);
    out->refusingWaitMs = m_pace.refusingWaitMs;
    out->lastTryMs = m_pace.lastTryMs;
    out->retried = afterANo;
    // Counted as it goes out (SignInPacing::sent), once, whatever is answered once more below.
    out->sent = pacing().sent(out->mark, out->steps);
    m_out = out;
    sendSignIn(out, std::move(done));
}

void AmtAsker::sendSignIn(const std::shared_ptr<SignInOut>& out, SignedIn done)
{
    // (Sent with the challenge the engine gave last: none is nothing to answer, and nothing goes; nor does anything
    // where what gave it does not say it is an engine.)
    const QByteArray authorization = m_challenge ? signedWith(*m_challenge) : QByteArray();
    if (m_challenge) {
        out->realm = m_challenge->realm;
    }
    if (authorization.isEmpty()) {
        m_out.reset();
        pacing().putBack(out->mark, out->sent);
        done(m_challenge ? unsignedWhy() : DeviceAsker::notFitToBeSent());
        return;
    }
    DeviceAsker::Ask answer = asking(amt::getOf(amt::generalSettings), m_pace.signInQuietMs, true, true, true);
    answer.wantedBy = this; // (let go of before it went: never sent)
    m_line->send(answer, authorization,
                 [out, done = std::move(done)](const base::Result<DeviceAsker::Reply>& reply) mutable {
                     if (AmtAsker* const asker = out->asker) {
                         asker->signInCame(out, reply, std::move(done));
                         return;
                     }
                     cameAfterwards(*out, reply);
                     out->line->deleteLater();
                 });
}

void AmtAsker::signInCame(const std::shared_ptr<SignInOut>& out, const base::Result<DeviceAsker::Reply>& reply,
                          SignedIn done)
{
    if (!reply) {
        m_out.reset();
        const base::Error& why = reply.error();
        // (The line it was to go on gone: the next asks without the password on the new one first, T1.)
        if (why.code == DeviceAsker::lineMadeAnewCode) {
            forgetTheLine();
        }
        if (why.code == "timeout" || why.code == "dropped" || out->heard) {
            // It went out and nothing answered it; or the engine answered it before, and its once more went nowhere
            // (the engine closed the line after its answer, R3): held back as one that came to neither yes nor no, so
            // that it is not sent again at every look. Where that answer was a plain no to a password the engine took
            // before, it is that no: the engine refusing this PC (N2).
            done(cameToNothing(*out, why));
            return;
        }
        // Nothing reached the engine, or what answered is not the engine (its certificate): nothing is kept of it.
        pacing().putBack(out->mark, out->sent);
        done(why);
        return;
    }
    const DeviceAsker::Reply& said = reply.value();
    if (said.status != 401) {
        // Not a no. A yes is an answer in SOAP: the answer to the question, or the fault an engine gives an account
        // that was let in and may not ask this (the sign-in is checked before the question is). Anything else is an
        // answer this program makes nothing of, and no verdict on the password, which is then not offered at every
        // look.
        const base::Result<amt::Soap> soap = amt::soapOf(said.status, said.kind, said.body);
        if (!soap || (soap.value().isFault && !soap.value().notAllowed())) {
            m_out.reset();
            done(cameToNothing(*out, soap ? amt::faultSaid(soap.value()) : soap.error()));
            return;
        }
        m_out.reset();
        pacing().accepted(out->mark);
        signIns().taken(out->mark);
        m_signInError.reset();
        m_heldAs.reset();
        m_realm = out->realm;
        done(std::nullopt);
        return;
    }
    const std::optional<amt::Challenge> fresh = challenged(said);
    if (!fresh) {
        // A no is said with a new challenge. Said without one it is an answer this program makes nothing of, and not a
        // verdict on the password.
        m_out.reset();
        done(cameToNothing(*out, base::Error{"bad_response", "The machine refused the sign-in without saying how it is "
                                                             "to be signed in to (HTTP 401)"}));
        return;
    }
    if (!m_challengeOfAnEngine) {
        // What refused it does not say it is an engine (T2): no word on the password, and nothing more of it goes.
        m_out.reset();
        const base::Error why{"bad_response", "What refused the sign-in does not say that it is an Intel AMT engine"};
        done(cameToNothing(*out, why));
        return;
    }
    if (fresh->stale && !out->answeredStale) {
        // The nonce ran out, and the engine says so: the password was not judged. Answered once more with the new one.
        out->answeredStale = true;
        out->heard = true;
        sendSignIn(out, std::move(done));
        return;
    }
    if (fresh->stale) {
        // Said again (another client churning the engine's nonces): still no verdict on the password, but a sign-in
        // that came to neither (T15).
        m_out.reset();
        const base::Error why{"bad_response", "The machine said twice that the nonce it handed out ran out"};
        done(cameToNothing(*out, why));
        return;
    }
    if (!out->retried && signIns().takenBefore(out->mark)) {
        // A plain no to a password this engine took before (a real one answered so, once, while another client used
        // it): the fresh challenge is answered once more before anything is made of it. Once: a password that is wrong
        // now costs one more try, never more.
        out->retried = true;
        out->heard = true;
        out->plainNoHeard = true;
        sendSignIn(out, std::move(done));
        return;
    }
    m_out.reset();
    done(countedNo(*out));
}

void AmtAsker::cameAfterwards(const SignInOut& out, const base::Result<DeviceAsker::Reply>& reply)
{
    // Told to the pacing, which outlives askers: what it came to, where that is a word on it; where the answer would
    // have been answered once more (a nonce that ran out, a no to a password taken before), nothing was judged, and
    // nothing is kept of it. But a sign-in the engine answered before, which went once more (R3), is never put back: it
    // is held back as one that came to nothing, where it comes to neither yes nor no; and where one of those answers
    // was a plain no to a password the engine took before, that no is counted, once, as where the asker is (N2).
    SignInPacing& pacing = out.pacing ? *out.pacing : SignInPacing::program();
    AmtSignIns& signIns = out.signIns ? *out.signIns : AmtSignIns::program();
    const auto counted = [&] {
        signIns.refused(out.mark, pacing, out.steps, out.refusingWaitMs, out.lastTryMs, out.sent);
    };
    const auto cameToNothing = [&] {
        if (out.plainNoHeard) {
            counted();
        } else {
            pacing.unanswered(out.mark, out.steps, out.sent);
        }
    };
    if (!reply) {
        if (reply.error().code == "timeout" || reply.error().code == "dropped" || out.heard) {
            cameToNothing();
        } else {
            pacing.putBack(out.mark, out.sent);
        }
        return;
    }
    const DeviceAsker::Reply& said = reply.value();
    if (said.status != 401) {
        const base::Result<amt::Soap> soap = amt::soapOf(said.status, said.kind, said.body);
        if (!soap || (soap.value().isFault && !soap.value().notAllowed())) {
            cameToNothing();
            return;
        }
        pacing.accepted(out.mark);
        signIns.taken(out.mark);
        return;
    }
    const std::optional<amt::Challenge> fresh = amt::challengeFrom(said.headersAsSent.value("www-authenticate"_ba));
    if (!fresh || !amt::looksLikeAnEngine(said.headersAsSent.value("server"_ba), fresh)) {
        // None, or one from what does not say it is an engine (T2): no word on the password.
        cameToNothing();
        return;
    }
    if (fresh->stale && out.answeredStale) {
        // A nonce said twice to have run out: a sign-in that came to neither, never a verdict (T15).
        cameToNothing();
        return;
    }
    if (fresh->stale || (!out.retried && signIns.takenBefore(out.mark))) {
        // (Heard before, this is a plain no to a password the engine took before, or a nonce that ran out after one:
        // that no, counted. N2.)
        if (out.heard) {
            counted();
        } else {
            pacing.putBack(out.mark, out.sent);
        }
        return;
    }
    counted();
}

} // namespace qkvm::core
