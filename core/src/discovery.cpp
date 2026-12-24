#include <qkvm/core/discovery.h>

#include <algorithm>
#include <atomic>
#include <optional>
#include <utility>

#include <QHostAddress>
#include <QNetworkInterface>
#include <QPointer>
#include <QSet>
#include <QTimer>

#include <qkvm/core/tls.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {
namespace {

// Several windows may each have a discovery dialog. One search at a time keeps the stated
// request bound true for the whole application, including while another window is hidden.
std::atomic<Discovery*> activeSearch{nullptr};

void releaseSearch(Discovery* owner)
{
    auto* expected = owner;
    activeSearch.compare_exchange_strong(expected, nullptr);
}

base::Error invalid(const QString& message)
{
    return {"invalid", message.toStdString()};
}

// QHostAddress accepts shortened, octal and hexadecimal IPv4. Discovery does not: a scope must
// mean precisely the dotted-decimal address the person saw in its preview.
std::optional<quint32> ipv4(const QString& text)
{
    const QStringList parts = text.split(u'.');
    if (parts.size() != 4) {
        return std::nullopt;
    }
    quint32 result = 0;
    for (const QString& part : parts) {
        if (part.isEmpty() || part.size() > 3 || (part.size() > 1 && part.front() == u'0')) {
            return std::nullopt;
        }
        int number = 0;
        for (const QChar digit : part) {
            if (digit < u'0' || digit > u'9') {
                return std::nullopt;
            }
            number = number * 10 + digit.unicode() - u'0';
        }
        if (number > 255) {
            return std::nullopt;
        }
        result = (result << 8) | static_cast<quint32>(number);
    }
    return result;
}

int privateBlock(quint32 address)
{
    if ((address & 0xff000000U) == 0x0a000000U) {
        return 1;
    }
    if ((address & 0xfff00000U) == 0xac100000U) {
        return 2;
    }
    if ((address & 0xffff0000U) == 0xc0a80000U) {
        return 3;
    }
    if ((address & 0xffff0000U) == 0xa9fe0000U) {
        return 4;
    }
    return 0;
}

quint32 maskFor(int prefix)
{
    return prefix == 0 ? 0U : 0xffffffffU << (32 - prefix);
}

quint64 hostCountFor(int prefix)
{
    const quint64 all = quint64{1} << (32 - prefix);
    return prefix < 31 ? all - 2 : all;
}

bool recognized(KvmProbe::Kind kind)
{
    return kind == KvmProbe::Kind::Kvmd || kind == KvmProbe::Kind::JetKvm || kind == KvmProbe::Kind::Redfish;
}

bool isAnEngine(const std::optional<KvmProbe::Found>& one)
{
    return one && one->kind == KvmProbe::Kind::Amt && !one->refused;
}

// (An engine's plain port is judged by its TLS port, and by no other HTTPS place a scope had it asked at: T36.)
bool atItsTlsPort(const QUrl& one)
{
    return one.scheme() == "https"_L1 && one.port() == kvm::EnginePorts{}.tls;
}

// Where a PC with Intel AMT is listed, by what its engine places said (the web's discover; the header says the rule).
std::optional<std::pair<QUrl, KvmProbe::Found>> engineListed(const QList<QUrl>& places,
                                                             const QList<std::optional<KvmProbe::Found>>& said)
{
    const qsizetype engine = std::ranges::find_if(said, isAnEngine) - said.begin();
    if (engine >= said.size() || engine >= places.size()) {
        return std::nullopt;
    }
    const qsizetype secure = std::ranges::find_if(places, atItsTlsPort) - places.begin();
    if (places.at(engine).scheme() == "https"_L1 || secure >= places.size() || secure >= said.size() ||
        !said.at(secure)) {
        return std::pair{places.at(engine), *said.at(engine)};
    }
    const KvmProbe::Found& overTls = *said.at(secure);
    if (overTls.nothingListens) {
        return std::pair{places.at(engine), *said.at(engine)};
    }
    // Slow there, or a handshake that failed: at its TLS address. Something that is no engine there: not at all.
    if (overTls.kind == KvmProbe::Kind::Nothing) {
        return std::pair{places.at(secure), overTls};
    }
    return std::nullopt;
}

// Which of an engine's places a search asks once more (L1, as an adding does: P5): its TLS port where nothing answered,
// nothing listening was said and no certificate was shown (its line was neither let in nor refused within the search's
// let-in), beside a plain place where an engine answered. -1: none.
qsizetype tlsToAskAgain(const QList<QUrl>& places, const QList<std::optional<KvmProbe::Found>>& said)
{
    const qsizetype secure = std::ranges::find_if(places, atItsTlsPort) - places.begin();
    const qsizetype plain =
        std::ranges::find_if(places, [](const QUrl& one) { return one.scheme() == "http"_L1; }) - places.begin();
    if (secure >= places.size() || plain >= places.size() || secure >= said.size() || plain >= said.size() ||
        !said.at(secure)) {
        return -1;
    }
    const KvmProbe::Found& overTls = *said.at(secure);
    const bool notHeard = overTls.kind == KvmProbe::Kind::Nothing && !overTls.nothingListens && overTls.shown.isEmpty();
    return notHeard && isAnEngine(said.at(plain)) ? secure : -1;
}

} // namespace

QList<Discovery::Network> Discovery::networks()
{
    QList<Network> result;
    QSet<QString> seen;
    for (const QNetworkInterface& interface : QNetworkInterface::allInterfaces()) {
        const auto flags = interface.flags();
        if (!flags.testFlag(QNetworkInterface::IsUp) || !flags.testFlag(QNetworkInterface::IsRunning) ||
            flags.testFlag(QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry& entry : interface.addressEntries()) {
            const int prefix = entry.prefixLength();
            if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol || prefix < 0 || prefix > 32 ||
                privateBlock(entry.ip().toIPv4Address()) == 0) {
                continue;
            }
            const QString address = entry.ip().toString();
            const QString cidr =
                QHostAddress(entry.ip().toIPv4Address() & maskFor(prefix)).toString() + u'/' + QString::number(prefix);
            const QString key = interface.name() + u'\n' + cidr;
            if (seen.contains(key)) {
                continue;
            }
            seen.insert(key);
            const QString label =
                interface.humanReadableName().isEmpty() ? interface.name() : interface.humanReadableName();
            result.append({interface.name(), label, address, cidr, prefix, hostCountFor(prefix)});
        }
    }
    std::sort(result.begin(), result.end(), [](const Network& left, const Network& right) {
        if (left.label != right.label) {
            return left.label < right.label;
        }
        return left.cidr < right.cidr;
    });
    return result;
}

base::Result<QList<Discovery::Target>> Discovery::targetsFor(const QStringList& scopes, qsizetype tailnets)
{
    QList<Target> targets;
    QHash<QString, int> positions;
    // Where a target's engine is asked, by its scopes: an HTTPS target typed so (no fallback to plain HTTP) asks it
    // over TLS alone (T35); and where its engine's own ports are asked, its families' address is not asked as an
    // engine's too (T36: two questions where the header says one, and its TLS port judged at 443).
    const auto keptToItsScopes = [](Target& target) {
        if (!target.tryHttp && target.address.scheme() == "https"_L1) {
            target.engines.removeIf([](const QUrl& place) { return place.scheme() != "https"_L1; });
        }
        if (std::ranges::any_of(target.engines, [&target](const QUrl& place) { return place != target.address; })) {
            target.engines.removeAll(target.address);
        }
    };
    const auto append = [&](const QUrl& address, bool tryHttp, bool portTyped) -> base::Result<void> {
        const QString key = address.toString(QUrl::FullyEncoded);
        const QList<QUrl> engines = kvm::enginePlacesOf(address, portTyped);
        const auto existing = positions.constFind(key);
        if (existing != positions.cend()) {
            // An explicit HTTPS entry always wins over the anonymous fallback of an overlapping
            // range. No spelling of a second scope can quietly undo that choice.
            targets[*existing].tryHttp = targets[*existing].tryHttp && tryHttp;
            // (And an engine is asked wherever either scope has it asked, by that rule as well.)
            for (const QUrl& place : engines) {
                if (!targets[*existing].engines.contains(place)) {
                    targets[*existing].engines.append(place);
                }
            }
            keptToItsScopes(targets[*existing]);
            return {};
        }
        if (targets.size() >= maxTargets) {
            return invalid(u"A search can include at most %1 addresses. Choose a smaller range."_s.arg(maxTargets));
        }
        positions.insert(key, static_cast<int>(targets.size()));
        targets.append({address, tryHttp, engines, {}});
        keptToItsScopes(targets.last());
        return {};
    };
    const auto appendRange = [&](quint32 first, quint32 last) -> base::Result<void> {
        if (first > last) {
            return invalid(u"The first address must come before the last address."_s);
        }
        if (privateBlock(first) == 0 || privateBlock(first) != privateBlock(last)) {
            return invalid(u"Search only private IPv4 or link-local addresses on networks you can access."_s);
        }
        // Widen before subtraction, and check before allocating or iterating. A /0 or an
        // inverted range must never wrap into a small-looking search.
        const quint64 count = quint64{last} - first + 1;
        if (count > maxTargets) {
            return invalid(u"A search can include at most %1 addresses. Choose a smaller range."_s.arg(maxTargets));
        }
        for (quint64 number = first; number <= last; ++number) {
            QUrl address;
            address.setScheme(u"https"_s);
            address.setHost(QHostAddress(static_cast<quint32>(number)).toString());
            auto added = append(address, true, false);
            if (!added) {
                return added;
            }
        }
        return {};
    };

    for (const QString& input : scopes) {
        const QString scope = input.trimmed();
        if (scope.isEmpty()) {
            continue;
        }
        if (scope.size() > kvm::longestTypedAddress) {
            return invalid(u"A search address is too long."_s);
        }
        const bool schemeTyped = kvm::schemeWasTyped(scope);
        if (!schemeTyped && scope.contains(u'/')) {
            const QStringList parts = scope.split(u'/');
            if (parts.size() != 2 || parts[1].isEmpty() || parts[1].size() > 2 ||
                !std::all_of(parts[1].cbegin(), parts[1].cend(),
                             [](QChar digit) { return digit >= u'0' && digit <= u'9'; })) {
                return invalid(u"Enter a network as an IPv4 address and prefix, for example 192.168.1.0/24."_s);
            }
            const auto host = ipv4(parts[0]);
            const int prefix = parts[1].toInt();
            if (!host || prefix > 32) {
                return invalid(u"Enter a valid IPv4 address and a prefix from 20 to 32."_s);
            }
            if (prefix < 20) {
                return invalid(u"Choose a /20 or smaller network, with at most 4096 addresses."_s);
            }
            const quint32 mask = maskFor(prefix);
            const quint32 network = *host & mask;
            const quint32 last = network | ~mask;
            auto added = appendRange(prefix < 31 ? network + 1 : network, prefix < 31 ? last - 1 : last);
            if (!added) {
                return added.error();
            }
        } else if (!schemeTyped && scope.contains(u'-')) {
            const QStringList parts = scope.split(u'-');
            const auto first = parts.size() == 2 ? ipv4(parts[0].trimmed()) : std::nullopt;
            const auto last = parts.size() == 2 ? ipv4(parts[1].trimmed()) : std::nullopt;
            if (!first || !last) {
                return invalid(u"Enter two complete IPv4 addresses, for example 192.168.1.20-192.168.1.40."_s);
            }
            auto added = appendRange(*first, *last);
            if (!added) {
                return added.error();
            }
        } else {
            auto parsed = kvm::addressFrom(scope);
            if (!parsed) {
                return parsed.error();
            }
            const auto host = ipv4(parsed.value().host());
            if (!host || privateBlock(*host) == 0) {
                return invalid(
                    u"Enter a numeric private IPv4 or link-local address. Host names and IPv6 are not supported yet."_s);
            }
            auto added = append(parsed.value(), !schemeTyped, kvm::portWasTyped(scope));
            if (!added) {
                return added.error();
            }
        }
    }
    if (targets.isEmpty() && tailnets == 0) {
        return invalid(u"Choose a network or enter an address range to search."_s);
    }
    return targets;
}

base::Result<Discovery::Plan> Discovery::planFor(const QStringList& scopes, qsizetype tailnets)
{
    auto targets = targetsFor(scopes, tailnets);
    if (!targets) {
        return targets.error();
    }
    const int total = static_cast<int>(targets.value().size());
    return Plan{total, total > confirmationThreshold};
}

KvmProbe::Pace Discovery::searchPace()
{
    // Discovery asks less of a quiet host than an interactive sign-in. Its results are candidates, never a prerequisite
    // for manual addition or evidence a device is down.
    return KvmProbe::Pace{1500, 1500, 3000};
}

KvmProbe::Pace Discovery::tlsAgainPace()
{
    KvmProbe::Pace pace = searchPace();
    pace.connectWithinMs = kvm::tlsRefusedWithinMs;
    pace.withinMs = pace.connectWithinMs + pace.quietMs;
    // (Qt's quiet for a question, which a probe sets to its quietMs, runs from the call too: as long as the let-in, or
    // it ends the line at the search's 1.5 s first. The whole asking still ends within withinMs.)
    pace.quietMs = pace.connectWithinMs;
    return pace;
}

Discovery::Discovery(QObject* parent)
    : Discovery(
          [](const QUrl& address, QObject* lifetime, std::function<void(KvmProbe::Found)> done) {
              // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): owned by the attempt's Qt lifetime
              auto* probe = new KvmProbe(searchPace(), lifetime);
              probe->ask(address, std::move(done));
          },
          [](const QUrl& address, QObject* lifetime, std::function<void(KvmProbe::Found)> done) {
              // (An engine's question alone, at the same pace.)
              // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): owned by the attempt's Qt lifetime
              auto* probe = new KvmProbe(searchPace(), lifetime);
              probe->askForAnEngine(address, std::move(done));
          },
          [](const QUrl& address, QObject* lifetime, std::function<void(KvmProbe::Found)> done) {
              // (An engine's TLS port asked once more, given longer to be let in: L1.)
              // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): owned by the attempt's Qt lifetime
              auto* probe = new KvmProbe(tlsAgainPace(), lifetime);
              probe->askForAnEngine(address, std::move(done));
          },
          parent)
{
    m_askTailnet = [](const tailnet::Program& program, QObject* lifetime, std::function<void(tailnet::Said)> done) {
        tailnet::ask(program, lifetime, std::move(done));
    };
}

Discovery::Discovery(Probe probe, QObject* parent) : QObject(parent), m_probe(std::move(probe)) {}

Discovery::Discovery(Probe probe, Probe engines, Probe tlsAgain, QObject* parent)
    : QObject(parent), m_probe(std::move(probe)), m_engines(std::move(engines)), m_tlsAgain(std::move(tlsAgain))
{}

Discovery::~Discovery()
{
    // No completion signals while an owner or a dialog is being destroyed.
    m_running = false;
    ++m_generation;
    m_run.reset();
    releaseSearch(this);
}

base::Result<void> Discovery::start(const QStringList& scopes, bool confirmedLarge,
                                    const QList<tailnet::Program>& tailnets)
{
    if (m_running) {
        return base::Error{"busy", "A search is already running. Stop it before starting another."};
    }
    auto targets = targetsFor(scopes, tailnets.size());
    if (!targets) {
        return targets.error();
    }
    if (targets.value().size() > confirmationThreshold && !confirmedLarge) {
        return base::Error{"confirmation_required",
                           "This search includes more than 256 addresses. Confirm the range to continue."};
    }
    Discovery* expected = nullptr;
    if (!activeSearch.compare_exchange_strong(expected, this)) {
        return base::Error{"busy",
                           "A search is already running in another window. Stop it there before starting another."};
    }
    m_targets = std::move(targets).value();
    m_tailnets = m_askTailnet ? tailnets : QList<tailnet::Program>{};
    m_next = 0;
    m_completed = 0;
    m_listed.clear();
    m_run = std::make_unique<QObject>();
    m_running = true;
    const quint64 generation = ++m_generation;
    // No request, result or progress signal arrives until start() has returned.
    QTimer::singleShot(0, this, [this, generation] {
        if (m_running && m_generation == generation) {
            if (m_tailnets.isEmpty()) {
                begin(generation);
            } else {
                askTheTailnets(generation);
            }
        }
    });
    return {};
}

void Discovery::askTheTailnets(quint64 generation)
{
    m_tailnetsSaid = QList<std::optional<tailnet::Said>>(m_tailnets.size());
    auto* attempt = new QObject(m_run.get()); // NOLINT(cppcoreguidelines-owning-memory): owned by the run's Qt lifetime
    const QPointer<Discovery> scanner(this);
    const QPointer<QObject> lifetime(attempt);
    // (All at once: two that are slow take no longer than one.)
    for (qsizetype index = 0; index < m_tailnets.size(); ++index) {
        m_askTailnet(m_tailnets.at(index), attempt, [scanner, lifetime, generation, index](const tailnet::Said& said) {
            if (!scanner || !lifetime) {
                return;
            }
            // (As a probe's answer: never inside its own callback.)
            QTimer::singleShot(0, scanner, [scanner, generation, index, said] {
                if (scanner) {
                    scanner->tailnetAnswered(generation, index, said);
                }
            });
        });
    }
}

void Discovery::tailnetAnswered(quint64 generation, qsizetype index, const tailnet::Said& said)
{
    if (!m_running || generation != m_generation || index >= m_tailnetsSaid.size() || m_tailnetsSaid.at(index)) {
        return;
    }
    m_tailnetsSaid[index] = said;
    QList<tailnet::Said> all;
    for (const std::optional<tailnet::Said>& one : std::as_const(m_tailnetsSaid)) {
        if (!one) {
            return;
        }
        all.append(*one);
    }
    m_tailnetsSaid.clear();
    // Asked after this PC's own networks, each once, and only at an address of the shared space: whatever a tailnet's
    // command says, nothing else is asked for it.
    QSet<QString> listed;
    for (const tailnet::Said& one : std::as_const(all)) {
        for (const tailnet::Peer& peer : one.peers) {
            if (!tailnet::inSharedSpace(peer.address) || listed.contains(peer.address)) {
                continue;
            }
            listed.insert(peer.address);
            QUrl address;
            address.setScheme(u"https"_s);
            address.setHost(peer.address);
            m_targets.append({address, true, kvm::enginePlacesOf(address, false), peer.name});
        }
    }
    const QPointer<Discovery> alive(this);
    for (const tailnet::Said& one : std::as_const(all)) {
        if (!one.note.isEmpty()) {
            emit note(one.note);
            if (!alive || !m_running || generation != m_generation) {
                return;
            }
        }
    }
    begin(generation);
}

void Discovery::begin(quint64 generation)
{
    const QPointer<Discovery> alive(this);
    emit progress(0, static_cast<int>(m_targets.size()));
    if (!alive || !m_running || generation != m_generation) {
        return;
    }
    if (m_targets.isEmpty()) {
        stop(false); // (tailnets alone were searched, and none has a machine to ask)
    } else {
        pump(generation);
    }
}

void Discovery::cancel()
{
    if (m_running) {
        stop(true);
    }
}

void Discovery::stop(bool cancelled)
{
    m_running = false;
    ++m_generation;
    m_active.clear();
    m_enginesActive.clear();
    m_pending.clear();
    m_tailnetsSaid.clear();
    m_run.reset();
    releaseSearch(this);
    emit finished(cancelled);
}

void Discovery::pump(quint64 generation)
{
    while (m_running && generation == m_generation && m_pending.size() < maxConcurrent && m_next < m_targets.size()) {
        const int index = m_next++;
        Pending& pending = m_pending[index];
        pending.engines = QList<std::optional<KvmProbe::Found>>(m_engines ? m_targets[index].engines.size() : 0);
        ask(index, m_targets[index].address);
        if (m_running && generation == m_generation) {
            askTheEngines(index);
        }
    }
}

void Discovery::askTheEngines(int index)
{
    if (!m_engines || m_targets[index].engines.isEmpty()) {
        return;
    }
    auto* attempt = new QObject(m_run.get()); // NOLINT(cppcoreguidelines-owning-memory): owned by the run's Qt lifetime
    m_enginesActive.insert(index, attempt);
    const qsizetype places = m_targets[index].engines.size();
    for (qsizetype place = 0; place < places; ++place) {
        askAnEngine(m_engines, index, attempt, place);
    }
}

void Discovery::askAnEngine(const Probe& probe, int index, QObject* attempt, qsizetype place)
{
    const QPointer<Discovery> scanner(this);
    const QPointer<QObject> lifetime(attempt);
    const quint64 generation = m_generation;
    probe(m_targets[index].engines.at(place), attempt,
          [scanner, lifetime, generation, index, place](const KvmProbe::Found& answer) {
              if (!scanner || !lifetime) {
                  return;
              }
              // (As the families' answer: never inside the probe's own callback.)
              QTimer::singleShot(0, scanner, [scanner, lifetime, generation, index, place, answer] {
                  if (scanner && lifetime) {
                      scanner->engineAnswered(generation, index, lifetime, place, answer);
                  }
              });
          });
}

void Discovery::engineAnswered(quint64 generation, int index, QObject* attempt, qsizetype place,
                               const KvmProbe::Found& answer)
{
    if (!m_running || generation != m_generation || m_enginesActive.value(index) != attempt ||
        !m_pending.contains(index)) {
        return;
    }
    Pending& pending = m_pending[index];
    if (place < 0 || place >= pending.engines.size() || pending.engines.at(place)) {
        return;
    }
    pending.engines[place] = answer;
    if (std::ranges::all_of(pending.engines,
                            [](const std::optional<KvmProbe::Found>& one) { return one.has_value(); })) {
        // Its TLS port not heard within the let-in, beside an engine at its plain port: asked once more, given longer
        // to be let in, so that a refusal Windows says late is "nothing listens" there (L1).
        if (const qsizetype again = tlsToAskAgain(m_targets[index].engines, pending.engines);
            again >= 0 && m_tlsAgain && !pending.tlsAskedAgain) {
            pending.tlsAskedAgain = true;
            pending.engines[again].reset();
            askAnEngine(m_tlsAgain, index, attempt, again);
            return;
        }
        m_enginesActive.remove(index);
        delete attempt; // NOLINT(cppcoreguidelines-owning-memory): finish this run-owned Qt lifetime and its probes now
        over(generation, index);
    }
}

void Discovery::ask(int index, const QUrl& address)
{
    auto* attempt = new QObject(m_run.get()); // NOLINT(cppcoreguidelines-owning-memory): owned by the run's Qt lifetime
    m_active.insert(index, attempt);
    QPointer<Discovery> scanner(this);
    const QPointer<QObject> lifetime(attempt);
    const quint64 generation = m_generation;
    m_probe(address, attempt, [scanner, lifetime, generation, index, address](KvmProbe::Found answer) {
        if (!scanner || !lifetime) {
            return;
        }
        // KvmProbe must not be destroyed inside its own callback. Queue the result on the
        // scanner, and retain a guarded attempt so cancellation/restart also invalidates it.
        QTimer::singleShot(0, scanner, [scanner, lifetime, generation, index, address, answer = std::move(answer)] {
            if (scanner && lifetime) {
                scanner->answered(generation, index, lifetime, address, answer);
            }
        });
    });
}

void Discovery::answered(quint64 generation, int index, QObject* attempt, const QUrl& address,
                         const KvmProbe::Found& answer)
{
    if (!m_running || generation != m_generation || m_active.value(index) != attempt) {
        return;
    }
    m_active.remove(index);
    delete attempt; // NOLINT(cppcoreguidelines-owning-memory): finish this run-owned Qt lifetime and its probes now
    if (answer.kind == KvmProbe::Kind::NotAsked) {
        // The installation's TLS error is not evidence that a device only supports HTTP.
        // End all traffic before informing the UI, preserving a clear failure explanation.
        m_running = false;
        ++m_generation;
        m_active.clear();
        m_enginesActive.clear();
        m_pending.clear();
        m_run.reset();
        releaseSearch(this);
        QPointer<Discovery> alive(this);
        const quint64 stoppedGeneration = m_generation;
        emit problem(QString::fromLatin1(tlsDamagedSentence));
        if (alive && stoppedGeneration == m_generation) {
            emit finished(false);
        }
        return;
    }
    if (!recognized(answer.kind) && m_targets[index].tryHttp && address.scheme() == "https"_L1) {
        QUrl plain = address;
        plain.setScheme(u"http"_s);
        ask(index, plain);
        return;
    }
    m_pending[index].families = std::pair{address, answer};
    over(generation, index);
}

void Discovery::over(quint64 generation, int index)
{
    const auto pending = m_pending.constFind(index);
    if (pending == m_pending.cend() || !pending->families ||
        !std::ranges::all_of(pending->engines,
                             [](const std::optional<KvmProbe::Found>& one) { return one.has_value(); })) {
        return;
    }
    const Pending done = m_pending.take(index);
    const auto& [address, answer] = *done.families;
    const QString name = m_targets[index].name;
    QPointer<Discovery> alive(this);
    // (Listed once in a search: a scope at an address and a range over it are two targets, which may find one there
    // both, 3-F11. Once by its kind and its address: a KVM of a known family at an engine's TLS port, and the engine a
    // range infers there, are two finds, and the second was not listed by the address alone, 030e-N1.)
    const auto firstListing = [this](const QUrl& at, KvmProbe::Kind kind) {
        const QString key = QString::number(static_cast<int>(kind)) + u' ' + at.toString(QUrl::FullyEncoded);
        if (m_listed.contains(key)) {
            return false;
        }
        m_listed.insert(key);
        return true;
    };
    if (recognized(answer.kind) && firstListing(address, answer.kind)) {
        // A shared certificate is not an identity: two IPs may be different cloned devices.
        // Each is said, and no saved device is changed merely because their fingerprints match. (The box shows a
        // Comet or a PiKVM found so at two addresses in one row, with both, as the web does: DiscoveryView::list.)
        emit found(Device{address, answer.kind, answer.shown, answer.trustedByWindows, name});
        if (!alive || !m_running || generation != m_generation) {
            return;
        }
    }
    if (const auto engine = engineListed(m_targets[index].engines, done.engines)) {
        // Asked at the port its way has anyway (443 or 80, typed so): listed with that port written out, so that the
        // Add box it is handed to asks it there, and not at the engine's own two ports (030c-3-F1).
        QUrl listed = engine->first;
        if (listed.port() < 0) {
            listed.setPort(listed.scheme() == "https"_L1 ? 443 : 80);
        }
        if (firstListing(listed, KvmProbe::Kind::Amt)) {
            emit found(
                Device{listed, KvmProbe::Kind::Amt, engine->second.shown, engine->second.trustedByWindows, name});
            if (!alive || !m_running || generation != m_generation) {
                return;
            }
        }
    }
    // Done once each of its finds is said: a handler may turn the event loop while one is (a box that opens), and
    // another target that ends meanwhile, counted with this one, ended the search before this one's engine was said
    // (F5 of the outside code review of 0.4.0).
    ++m_completed;
    emit progress(m_completed, static_cast<int>(m_targets.size()));
    if (!alive || !m_running || generation != m_generation) {
        return;
    }
    if (m_completed == m_targets.size()) {
        stop(false);
    } else {
        pump(generation);
    }
}

} // namespace qkvm::core
