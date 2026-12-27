#include <qkvm/core/kvmd_codes.h>

#include <algorithm>
#include <utility>

#include <QElapsedTimer>

#include <qkvm/core/sign_in_pacing.h>
#include <qkvm/core/wiped.h>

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

} // namespace

KvmdCodes::KvmdCodes(std::function<qint64()> clockMs)
    : m_clockMs(clockMs ? std::move(clockMs) : std::function<qint64()>(steadyMs))
{}

KvmdCodes::~KvmdCodes()
{
    for (Held& held : m_held) {
        wipeInPlace(held.session);
    }
}

KvmdCodes& KvmdCodes::program()
{
    static KvmdCodes kept;
    return kept;
}

QByteArray KvmdCodes::placeOf(const QUrl& address)
{
    QString host = address.host(QUrl::FullyEncoded).toLower();
    while (host.endsWith(u'.')) {
        host.chop(1);
    }
    const int port = address.port(address.scheme() == "https"_L1 ? 443 : 80);
    return host.toUtf8() + ':' + QByteArray::number(port);
}

KvmdCodes::SignIn KvmdCodes::what(const QUrl& address, QStringView user, QStringView password, bool knownByCertificate,
                                  const QByteArray& certificate)
{
    // (How the certificate is checked and which it is stand in the road, which is no secret.)
    const QString road = u"code "_s + (knownByCertificate ? QString::fromLatin1(certificate.toHex()) : u"windows"_s);
    return SignIn{SignInPacing::what(road, address, user, password).digest, placeOf(address)};
}

void KvmdCodes::use(const SignIn& of)
{
    tidy();
    ++m_held[of.session].users;
}

void KvmdCodes::useNoMore(const SignIn& of)
{
    const auto held = m_held.find(of.session);
    if (held != m_held.end() && held->users > 0) {
        --held->users;
        if (held->users == 0) {
            held->unusedSinceMs = now();
        }
    }
    tidy();
}

QByteArray KvmdCodes::session(const SignIn& of) const
{
    const auto held = m_held.constFind(of.session);
    return held != m_held.constEnd() ? held->session : QByteArray();
}

bool KvmdCodes::wasEnded(const SignIn& of) const
{
    const auto held = m_held.constFind(of.session);
    return held != m_held.constEnd() && held->ended;
}

void KvmdCodes::began(const SignIn& of, const QByteArray& session, quint64 byCode)
{
    tidy();
    Held& held = m_held[of.session];
    wipeInPlace(held.session);
    held.session = session;
    held.ended = false;
    if (held.users == 0) {
        held.unusedSinceMs = now();
    }
    // (That one alone: the ones that were not taken count until they are ten minutes old.)
    neverWent(byCode);
    m_heldBackUntilMs.remove(of.place);
}

void KvmdCodes::over(const SignIn& of, const QByteArray& session)
{
    const auto held = m_held.find(of.session);
    if (held == m_held.end() || session.isEmpty() || held->session != session) {
        return;
    }
    wipeInPlace(held->session);
    held->session.clear();
    held->ended = true;
}

void KvmdCodes::forget(const SignIn& of)
{
    const auto held = m_held.find(of.session);
    if (held == m_held.end()) {
        return;
    }
    wipeInPlace(held->session);
    held->session.clear();
    held->ended = false;
    if (held->users == 0) {
        m_held.erase(held);
    }
}

void KvmdCodes::moved(const QByteArray& from, const QByteArray& to)
{
    tidy();
    for (NotTaken& one : m_notTaken) {
        if (one.places.contains(from) && !one.places.contains(to)) {
            one.places.append(to);
        }
    }
}

qint64 KvmdCodes::untilByCount(const SignIn& of, const QByteArray& before) const
{
    const qint64 at = now();
    // (From the newest back: the fifth of those that count still is the one that has to be ten minutes old.)
    int counted = 0;
    for (auto one = m_notTaken.crbegin(); one != m_notTaken.crend() && one->atMs + countedForMs > at; ++one) {
        if (!one->places.contains(of.place) && !one->places.contains(before)) {
            continue;
        }
        ++counted;
        if (counted == mostNotTaken) {
            return one->atMs + countedForMs;
        }
    }
    return 0;
}

qint64 KvmdCodes::untilByItsWord(const SignIn& of) const
{
    return m_heldBackUntilMs.value(of.place);
}

qint64 KvmdCodes::waitLeftMs(const SignIn& of) const
{
    return std::max<qint64>(0, std::max(untilByCount(of), untilByItsWord(of)) - now());
}

base::Error KvmdCodes::takesNone(qint64 leftMs, bool sent)
{
    const QString ofTheCode =
        sent ? u"The code was sent and not taken. No more are sent until then."_s : u"No code is sent until then."_s;
    const QString said = u"The KVM takes no sign-in from qKVM for %1: too many did not go through. "_s;
    return {"no_sign_in", (said.arg(inMinutes(leftMs)) + ofTheCode).toStdString()};
}

std::optional<base::Error> KvmdCodes::against(const SignIn& of, const QByteArray& before) const
{
    if (const qint64 left = untilByItsWord(of) - now(); left > 0) {
        return takesNone(left, false);
    }
    if (const qint64 left = untilByCount(of, before) - now(); left > 0) {
        // (Not "this KVM did not take them": they may have gone to the address its card had before.)
        return base::Error{"rate_limited",
                           (u"Five codes typed for this KVM were not taken within ten minutes. No more are sent for "
                            "%1, so that it does not lock qKVM out."_s.arg(inMinutes(left)))
                               .toStdString()};
    }
    return std::nullopt;
}

bool KvmdCodes::claim(const SignIn& of)
{
    tidy();
    if (m_claimed.contains(of.place)) {
        return false;
    }
    m_claimed.insert(of.place);
    return true;
}

void KvmdCodes::release(const SignIn& of)
{
    m_claimed.remove(of.place);
}

quint64 KvmdCodes::goesOut(const SignIn& of)
{
    m_notTaken.append(NotTaken{{of.place}, ++m_sent, now()});
    return m_sent;
}

void KvmdCodes::neverWent(quint64 number)
{
    m_notTaken.removeIf([number](const NotTaken& one) { return one.number == number; });
}

qint64 KvmdCodes::comeBackIn(const SignIn& of, std::optional<qint64> ms)
{
    const qint64 wait = ms && *ms > 0 ? std::clamp(*ms, leastHoldMs, longestHoldMs) : countedForMs;
    m_heldBackUntilMs.insert(of.place, now() + wait);
    return wait;
}

QString KvmdCodes::digitsOf(QString& typed)
{
    const WipedOnLeaving overWhatWasTyped(typed);
    QString digits;
    // (Room for all six at once: a text that grows leaves what it held behind.)
    digits.reserve(6);
    for (const QChar one : std::as_const(typed)) {
        if (one.isSpace()) {
            continue;
        }
        if (one < u'0' || one > u'9' || digits.size() == 6) {
            wipeInPlace(digits);
            return {};
        }
        digits.append(one);
    }
    if (digits.size() != 6) {
        wipeInPlace(digits);
        return {};
    }
    return digits;
}

base::Error KvmdCodes::notSixDigits()
{
    return {"invalid", "A two-factor code is six digits. Nothing was sent."};
}

QString KvmdCodes::inMinutes(qint64 ms)
{
    const qint64 minutes = std::max<qint64>(1, (ms + 59'999) / 60'000);
    return minutes == 1 ? u"1 minute"_s : u"%1 minutes"_s.arg(minutes);
}

qsizetype KvmdCodes::sessions() const
{
    return std::ranges::count_if(m_held, [](const Held& held) { return !held.session.isEmpty(); });
}

void KvmdCodes::tidy()
{
    const qint64 at = now();
    m_held.removeIf([at](const auto& entry) {
        Held& held = *entry;
        if (held.users > 0 || at - held.unusedSinceMs < keptUnusedMs) {
            return false;
        }
        wipeInPlace(held.session);
        return true;
    });
    m_notTaken.removeIf([at](const NotTaken& one) { return one.atMs + countedForMs <= at; });
    m_heldBackUntilMs.removeIf([at](const auto& entry) { return *entry <= at; });
}

} // namespace qkvm::core
