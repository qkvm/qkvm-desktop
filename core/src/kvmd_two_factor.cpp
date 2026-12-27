#include <qkvm/core/kvmd_codes.h>
#include <qkvm/core/kvmd_device.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>

#include <qkvm/core/kvm_probe.h>
#include <qkvm/core/wiped.h>

// A KVM that asks for a two-factor code to sign in (the web's 0.6.0; a PiKVM with its two-factor login on). kvmd takes
// the code behind the password, in the one field it has for that, and never says that it wants one: a missing code is
// refused in the words of a wrong password. So a person says it of the KVM (KvmdDevice::Where::twoFactor), and from
// then on the password alone never goes. A code goes once, when somebody has just typed it; the session it brings is
// held by KvmdCodes, and given up only on the KVM's own word that it is over. Nothing here signs out: a stock PiKVM's
// sign-out ends the sessions of everybody who signed in as the same user.

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

// Told a turn later, from the program's loop: whoever asked is told also where the driver is gone by then.
void toldLater(std::function<void(base::Result<void>)> done, base::Result<void> came)
{
    if (QCoreApplication* program = QCoreApplication::instance(); program != nullptr && done) {
        QTimer::singleShot(0, program, [done = std::move(done), came = std::move(came)] { done(came); });
    }
}

// Its KVM is not there any more as it was when the code was typed, and the code had not gone.
base::Error notSentAnyMore()
{
    return {"machine_changed", "This KVM was changed or taken off the wall meanwhile. The code was not sent."};
}

// How long GL.iNet's kvmd says it takes no sign-in (429: `remaining_time`, in seconds, in its `result`, or beside that
// where nothing is in it), in milliseconds, a second at the least and a day at the most; none: it says nothing of it,
// or nothing that is a time.
std::optional<qint64> remainingOf(const QByteArray& body)
{
    constexpr double aSecond = 1;
    constexpr double aDay = 86'400;
    QJsonParseError amiss;
    const QJsonObject said = QJsonDocument::fromJson(body, &amiss).object();
    if (amiss.error == QJsonParseError::IllegalNumber) {
        // (A number too large for Qt to read, and with it nothing of the answer: a time all the same, the longest.)
        static const QRegularExpression itsNumber(u"\"remaining_time\"\\s*:\\s*(\\S)"_s);
        const QString first = itsNumber.match(QString::fromLatin1(body)).captured(1);
        return first >= u"1"_s && first <= u"9"_s ? std::optional(static_cast<qint64>(aDay * 1000)) : std::nullopt;
    }
    const QJsonValue inside = said.value("result"_L1).toObject().value("remaining_time"_L1);
    const QJsonValue seconds = inside.isUndefined() || inside.isNull() ? said.value("remaining_time"_L1) : inside;
    const double number = seconds.toDouble(0);
    return number > 0 ? std::optional(static_cast<qint64>(std::clamp(number, aSecond, aDay) * 1000)) : std::nullopt;
}

} // namespace

// A code on its way, from the first question to the KVM until what it came to is told. What it needs once it has gone
// outlives the driver, with the line it went on.
struct KvmdDevice::CodeOut {
    QPointer<KvmdDevice> driver; // none: let go of while this was out
    QPointer<DeviceAsker> line;
    std::shared_ptr<KvmdCodes> kept; // none: the program's
    KvmdCodes::SignIn of;
    QUrl address; // the KVM's, where its answer may send it on to HTTPS (kvm::httpsInstead)
    SecretText code;
    QByteArray before;  // where its card is yet, which an edit gives this address (KvmdCodes::placeOf); empty: none
    quint64 number = 0; // of this code as it was counted when it went out; 0: it has not gone
    QDeadlineTimer by;  // what came of it is told by then (Pace::codeWithinMs)
    bool claimed = false;
    bool unwanted = false; // its KVM was taken off the wall meanwhile, or is signed in to otherwise: no session is kept
    std::function<void(base::Result<void>)> done;

    CodeOut() = default;
    CodeOut(const CodeOut&) = delete;
    CodeOut& operator=(const CodeOut&) = delete;
    CodeOut(CodeOut&&) = delete;
    CodeOut& operator=(CodeOut&&) = delete;
    ~CodeOut() { letGo(); }

    KvmdCodes& codes() const { return kept ? *kept : KvmdCodes::program(); }
    // What whoever typed it is told: what the KVM said, and where this program itself has ended that sign-in since it
    // went (nobody is signed in to the KVM as its card has it, whatever it said), that.
    base::Result<void> toldAs(const base::Result<void>& came) const
    {
        if (!unwanted || number == 0) {
            return came;
        }
        return base::Error{"dropped", "qKVM let go of this KVM while it was signing in. The code may have been used: "
                                      "type the next one."};
    }
    void letGo()
    {
        if (std::exchange(claimed, false)) {
            codes().release(of);
        }
        code = SecretText();
    }
};

KvmdCodes& KvmdDevice::codes() const
{
    return m_pace.codes ? *m_pace.codes : KvmdCodes::program();
}

QByteArray KvmdDevice::session() const
{
    return m_where.twoFactor ? codes().session(m_codesOf) : m_token;
}

base::Error KvmdDevice::codeNeeded() const
{
    if (codes().wasEnded(m_codesOf)) {
        return {"code_needed", "The KVM ended qKVM's session, and asks for a two-factor code to sign in again. It was "
                               "restarted, its time limit ran out, or somebody signed out on its own page as the same "
                               "user."};
    }
    return {"code_needed", "This KVM asks for a two-factor code to sign in, and qKVM has no session on it yet: it "
                           "keeps none over a restart of its own."};
}

void KvmdDevice::forgetTheSession()
{
    if (m_where.twoFactor) {
        codes().forget(m_codesOf);
        if (m_codeOut != nullptr) {
            m_codeOut->unwanted = true;
        }
    }
}

bool KvmdDevice::sharesItsSessionWith(const KvmdDevice& other) const
{
    return m_where.twoFactor && other.m_where.twoFactor && &codes() == &other.codes() &&
           m_codesOf.session == other.m_codesOf.session;
}

void KvmdDevice::withTheHeldSession(std::function<void(base::Result<QByteArray>)> done)
{
    if (m_password.isEmpty()) {
        later([done = std::move(done)] { done(base::Error{"no_password", "No password saved for this device"}); });
        return;
    }
    const auto held = [this]() -> base::Result<QByteArray> {
        const QByteArray token = session();
        return token.isEmpty() ? base::Result<QByteArray>(codeNeeded()) : base::Result<QByteArray>(token);
    };
    if (!m_sentOnToHttps) {
        later([done = std::move(done), came = held()] { done(came); });
        return;
    }
    // Its plain address sent everybody on to HTTPS: what is held goes there again only once kvmd has answered there a
    // question that carries nothing.
    if (m_signInError && now() < m_signInRetryAt) {
        later([done = std::move(done), error = *m_signInError] { done(error); });
        return;
    }
    m_waitingForToken.append(std::move(done));
    if (std::exchange(m_signingIn, true)) {
        return;
    }
    Ask check;
    check.path = u"/api/auth/check"_s;
    send(check, {}, [this, held](const base::Result<Reply>& reply) {
        if (!reply) {
            signedIn(failed(reply.error(), false));
            return;
        }
        answered();
        const Reply& said = reply.value();
        if (const std::optional<base::Error> onto = sentOn(said.status, said.location)) {
            sentOnUnder({}, *onto);
            signedIn(*onto);
            return;
        }
        if (const std::optional<base::Error> other = notKvmd(said.status, said.body)) {
            signedIn(failed(*other, false));
            return;
        }
        m_sentOnToHttps = false;
        m_signInError.reset();
        signedIn(held());
    });
}

void KvmdDevice::sentOnUnder(const QByteArray& used, const base::Error& onto)
{
    m_sentOnToHttps = true;
    if (!m_where.twoFactor) {
        if (m_token != used) {
            return;
        }
        m_token.clear();
    }
    m_signInError = onto;
    m_signInRetryAt = now() + m_pace.signInRetryMs;
}

void KvmdDevice::judge(const QByteArray& used, Tries tries, Judged then)
{
    if (!m_where.twoFactor) {
        if (const std::optional<base::Error> keeps = sessionRefused(used, tries)) {
            then(Refusal::Over, *keeps, tries);
        } else {
            then(Refusal::AskAgain, {}, tries);
        }
        return;
    }
    if (const QByteArray held = session(); held != used) {
        // Another took its place while this question was out, or it is known to be over already.
        if (held.isEmpty()) {
            then(Refusal::Over, codeNeeded(), tries);
        } else if (!std::exchange(tries.relogged, true)) {
            then(Refusal::AskAgain, {}, tries);
        } else {
            then(Refusal::OnlyThat, {}, tries);
        }
        return;
    }
    askWhetherItHolds(used, [then = std::move(then), tries](SessionIs is, const base::Error& why) {
        then(is == SessionIs::Held ? Refusal::OnlyThat : Refusal::Over, why, tries);
    });
}

void KvmdDevice::askWhetherItHolds(const QByteArray& used, std::function<void(SessionIs, const base::Error& why)> then)
{
    auto& waiting = m_holdsAsked[used];
    waiting.append(then ? std::move(then) : [](SessionIs /*is*/, const base::Error& /*why*/) {});
    if (waiting.size() > 1) {
        return; // (asked already: its answer is this one's too)
    }
    Ask check;
    check.path = u"/api/auth/check"_s;
    send(check, used, [this, used](const base::Result<Reply>& reply) {
        SessionIs is = SessionIs::NotKnown;
        base::Error why;
        if (!reply) {
            why = failed(reply.error(), false);
        } else {
            answered();
            const int status = reply.value().status;
            if (const std::optional<base::Error> onto = sentOn(status, reply.value().location)) {
                sentOnUnder(used, *onto);
                why = *onto;
            } else if (status == 200) {
                is = SessionIs::Held;
            } else if (status == 401 || status == 403) {
                codes().over(m_codesOf, used);
                is = SessionIs::Over;
                why = codeNeeded();
            } else {
                why = base::Error{"bad_response", u"/api/auth/check failed (HTTP %1)"_s.arg(status).toStdString()};
            }
        }
        // (From a list of their own: whoever is told may ask again, and what they do may end this.)
        const auto all = m_holdsAsked.take(used);
        for (const auto& told : all) {
            told(is, why);
        }
    });
}

void KvmdDevice::signInWithCode(QString typed, std::function<void(base::Result<void>)> done, const QUrl& before)
{
    QString digits = KvmdCodes::digitsOf(typed);
    const WipedOnLeaving overTheDigits(digits);
    if (!m_where.twoFactor) {
        toldLater(std::move(done), base::Error{"not_offered", "This KVM is not set to ask for a two-factor code."});
        return;
    }
    if (digits.isEmpty()) {
        toldLater(std::move(done), KvmdCodes::notSixDigits());
        return;
    }
    if (m_password.isEmpty()) {
        toldLater(std::move(done), base::Error{"no_password", "No password saved for this device"});
        return;
    }
    const QByteArray held = session();
    const QByteArray comesFrom = before.isEmpty() ? QByteArray() : KvmdCodes::placeOf(before);
    if (held.isEmpty()) {
        if (std::optional<base::Error> against = codes().against(m_codesOf, comesFrom)) {
            toldLater(std::move(done), std::move(*against));
            return;
        }
    }
    if (!codes().claim(m_codesOf)) {
        toldLater(std::move(done), base::Error{"busy", "Another code is being tried on this KVM at this moment. Wait "
                                                       "for it to finish."});
        return;
    }
    auto out = std::make_shared<CodeOut>();
    out->driver = this;
    out->line = lineForASignIn();
    out->kept = m_pace.codes;
    out->of = m_codesOf;
    out->address = m_where.address;
    out->before = comesFrom;
    out->code = SecretText::takenFrom(digits);
    out->by = QDeadlineTimer(m_pace.codeWithinMs, Qt::PreciseTimer);
    out->claimed = true;
    out->done = std::move(done);
    m_codeOut = out;
    // Whether kvmd is there to take a code, before one is spent on it: under the session where one is held.
    Ask up;
    up.path = u"/api/auth/check"_s;
    up.headersAsSent.append("location"_ba);
    const bool plain = m_where.address.scheme() == u"http"_s;
    // (Over plain HTTP the code goes on the very line this was answered on, or nowhere: signIn.)
    up.beforeAPassword = plain;
    // (However it sends its answer: a byte now and then kept a code waiting until it was too old to be taken.)
    up.wholeMs = m_pace.codeAskedWithinMs;
    out->line->send(up, held, [this, out, held, plain](const base::Result<DeviceAsker::Reply>& reply) {
        heardOn(*out->line, reply.ok());
        if (!reply) {
            overWithTheCode(out, failed(reply.error(), false));
            return;
        }
        answered();
        const int status = reply.value().status;
        if (const std::optional<base::Error> onto = sentOn(status, reply.value().headersAsSent.value("location"_ba))) {
            sentOnUnder(held, *onto);
            overWithTheCode(out, *onto);
            return;
        }
        if (status != 200 && status != 401 && status != 403) {
            overWithTheCode(
                out, base::Error{"bad_response",
                                 u"The KVM is not ready to sign qKVM in (HTTP %1). The code was not sent."_s.arg(status)
                                     .toStdString()});
            return;
        }
        if (plain) {
            if (const std::optional<base::Error> other = notKvmd(status, reply.value().body)) {
                overWithTheCode(out, failed(*other, false));
                return;
            }
        }
        m_sentOnToHttps = false; // (kvmd itself answers there)
        m_signInError.reset();
        if (!held.isEmpty()) {
            if (status == 200) {
                overWithTheCode(out, {}); // signed in already: nothing is sent
                return;
            }
            codes().over(m_codesOf, held);
        }
        if (out->unwanted) {
            overWithTheCode(out, notSentAnyMore());
            return;
        }
        // (Weighed again: another may have gone meanwhile, to the address its card has yet.)
        if (const std::optional<base::Error> against = codes().against(m_codesOf, out->before)) {
            overWithTheCode(out, *against);
            return;
        }
        if (out->by.hasExpired()) {
            // (This program was held up: nobody would hear what the KVM says to it.)
            overWithTheCode(out, base::Error{"timeout", "The KVM did not answer in time. The code was not sent."});
            return;
        }
        sendTheCode(out);
    });
}

void KvmdDevice::sendTheCode(const std::shared_ptr<CodeOut>& out)
{
    Ask login;
    login.method = "POST"_ba;
    login.path = u"/api/auth/login"_s;
    login.bodyIs = "application/x-www-form-urlencoded"_ba;
    login.doesSomething = true;
    login.quietMs = m_pace.quietMs * 5 / 2; // (as a sign-in's: signIn)
    login.wholeMs = static_cast<int>(std::max<qint64>(1, out->by.remainingTime()));
    login.headersAsSent.append("location"_ba);
    login.onItsLine = m_where.address.scheme() == u"http"_s;
    {
        // (Behind the password, with nothing between: the one way kvmd reads it. In one text of the length it is to
        // be, which is written over when this is left.)
        const QStringView password = m_password.view();
        const QStringView code = out->code.view();
        QString both;
        both.reserve(password.size() + code.size());
        both.append(password).append(code);
        const WipedOnLeaving overBoth(both);
        login.body = secretForm({{"user", m_where.user}, {"passwd", both}});
    }
    const WipedOnLeaving overTheBody(login.body);
    login.wantedBy = this;    // (let go of before it went: never sent)
    out->code = SecretText(); // (sent once: nothing of it is held from here on but by what goes)
    out->number = codes().goesOut(out->of);
    out->line->send(login, {}, [out](const base::Result<DeviceAsker::Reply>& reply) {
        const base::Result<void> said = codeCameTo(*out, reply);
        const base::Result<void> came = out->toldAs(said);
        KvmdDevice* const driver = out->driver;
        if (driver == nullptr) {
            // Let go of meanwhile: what the KVM said is heard and held (codeCameTo), and whoever typed it is told.
            if (out->line != nullptr) {
                out->line->deleteLater();
            }
            out->letGo();
            if (out->done) {
                std::exchange(out->done, {})(came);
            }
            return;
        }
        driver->heardOn(*out->line, reply.ok());
        if (reply) {
            driver->answered();
        } else if (reply.error().code != "timeout" && reply.error().code != "dropped") {
            static_cast<void>(driver->failed(reply.error(), false));
        }
        if (const std::optional<QUrl> to = said ? std::nullopt : kvm::httpsOffered(said.error())) {
            // (What its card says is of the KVM, and not of this code.)
            driver->sentOnUnder({}, kvm::httpsOnly(*to));
        }
        driver->overWithTheCode(out, came);
    });
}

base::Result<void> KvmdDevice::codeCameTo(CodeOut& out, const base::Result<DeviceAsker::Reply>& reply)
{
    // (Counted as not taken since it went: SignInPacing's way. One that was taken, or never went, is taken back.)
    KvmdCodes& codes = out.codes();
    const auto notSignedIn = [](const QString& why) { return base::Error{"bad_response", why.toStdString()}; };
    if (!reply) {
        const std::string& why = reply.error().code;
        if (why == "timeout") {
            return base::Error{why, "The KVM did not answer in time. The code may have been used: type the next one."};
        }
        if (why == "dropped") {
            return base::Error{why, "The connection to the KVM broke off before it answered. The code may have been "
                                    "used: type the next one."};
        }
        codes.neverWent(std::exchange(out.number, 0));
        if (why == DeviceAsker::notWantedCode) {
            return notSentAnyMore(); // (its driver was let go of while its line was being made)
        }
        if (why == DeviceAsker::lineMadeAnewCode) {
            // (Over plain HTTP, its question's line was gone: signInCame.)
            return base::Error{"no_sign_in", "The KVM closes the connection after every answer, so its password cannot "
                                             "go on the connection it was asked on: qKVM does not send it."};
        }
        return reply.error();
    }
    const DeviceAsker::Reply& said = reply.value();
    if (const std::optional<QUrl> to =
            kvm::httpsInstead(out.address, said.status, said.headersAsSent.value("location"_ba))) {
        return kvm::httpsOnlyAfterACode(*to);
    }
    if (said.status == 401 || said.status == 403) {
        return base::Error{"code_refused", "The KVM did not take it. The code may be wrong or run out, the KVM's clock "
                                           "may be off, or the saved password may not be right any more: the KVM does "
                                           "not say which. Type the next code."};
    }
    if (said.status == 429) {
        return KvmdCodes::takesNone(codes.comeBackIn(out.of, remainingOf(said.body)), true);
    }
    if (said.status != 200) {
        return notSignedIn(
            u"The KVM did not sign qKVM in (HTTP %1). The code may have been used: type the next one."_s.arg(
                said.status));
    }
    const QByteArray token = kvmd::tokenFrom(said.body, said.cookies);
    if (token.isEmpty()) {
        return notSignedIn(u"The KVM answered and gave no session. If it asks for a yes on its own screen as well, "
                           "qKVM cannot sign in to it. The code may have been used: type the next one."_s);
    }
    codes.began(out.of, token, out.number);
    if (out.unwanted) {
        codes.forget(out.of);
    }
    return {};
}

void KvmdDevice::overWithTheCode(const std::shared_ptr<CodeOut>& out, const base::Result<void>& came)
{
    if (out->line != nullptr) {
        out->line->deleteLater();
    }
    m_codeOut.reset();
    out->letGo();
    if (came) {
        // Signed in: looked at again now, not when the last look is old.
        m_signInError.reset();
        m_sentOnToHttps = false;
        m_statusAt = now() - m_pace.freshMs - 1;
        look();
    }
    const QPointer<KvmdDevice> self(this);
    if (out->done) {
        std::exchange(out->done, {})(came);
    }
    if (came && self != nullptr) {
        emit passGiven();
    }
}

void KvmdDevice::letGoOfTheCode()
{
    const std::shared_ptr<CodeOut> out = std::exchange(m_codeOut, {});
    if (out == nullptr) {
        return;
    }
    if (out->number != 0) {
        // It went: its line is the program's from now on, and what the KVM says is heard there (sendTheCode). (Where
        // that line is still being made, nothing of it has gone, and nothing goes: DeviceAsker::Ask::wantedBy.)
        if (out->line != nullptr) {
            out->line->setParent(QCoreApplication::instance());
        }
        return;
    }
    out->letGo();
    toldLater(std::exchange(out->done, {}), notSentAnyMore());
}

} // namespace qkvm::core
