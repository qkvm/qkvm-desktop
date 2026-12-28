#include <qkvm/core/discovery.h>

#include <algorithm>
#include <atomic>
#include <optional>
#include <utility>

#include <QJsonValue>
#include <QPointer>
#include <QSet>
#include <QTimer>

#include <qkvm/core/kvmd_answers.h>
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

// Whether an address is never asked: this PC's own, and a cloud's metadata service's.
bool neverAsked(quint32 address, const QSet<quint32>& own)
{
    return std::ranges::find(networks::metadataAddresses, address) != networks::metadataAddresses.end() ||
           own.contains(address);
}

// Where an address of a range is asked: over HTTPS, at the port that has anyway.
QUrl httpsAt(const QString& host)
{
    QUrl address;
    address.setScheme(u"https"_s);
    address.setHost(host);
    return address;
}

// One scope as it was read: every address from `first` to `last`; or, where its way or its port was typed too, that one
// place (`typed`).
struct Scope {
    QString name; // as it is said again
    quint32 first = 0;
    quint32 last = 0;
    QUrl typed;
    bool tryHttp = true;
    bool portTyped = false;

    // Whether it is asked at the place any address of a range is asked at: typed or not, it is one of the range's then.
    bool atTheUsualPlace() const { return typed.isEmpty() || (typed.scheme() == "https"_L1 && typed.port() < 0); }
    bool isWithin(const Scope& other) const { return first >= other.first && last <= other.last; }
    bool operator==(const Scope&) const = default;
};

base::Result<Scope> scopeFrom(const QString& text)
{
    if (text.size() > kvm::longestTypedAddress) {
        return invalid(u"A search address is too long."_s);
    }
    const bool schemeTyped = kvm::schemeWasTyped(text);
    if (!schemeTyped && text.contains(u'/')) {
        const auto network = networks::read(text);
        if (!network) {
            return network.error();
        }
        const networks::Range& range = network.value();
        return Scope{range.text(), range.firstMachine(), range.lastMachine(), {}, true, false};
    }
    if (!schemeTyped && text.contains(u'-')) {
        const QStringList parts = text.split(u'-');
        const auto first = parts.size() == 2 ? networks::addressFrom(parts.at(0).trimmed()) : std::nullopt;
        const auto last = parts.size() == 2 ? networks::addressFrom(parts.at(1).trimmed()) : std::nullopt;
        if (!first || !last) {
            return invalid(u"Enter two complete IPv4 addresses, for example 192.168.1.20-192.168.1.40."_s);
        }
        if (*first > *last) {
            return invalid(u"The first address must come before the last address."_s);
        }
        const QString name = networks::textOf(*first) + u'-' + networks::textOf(*last);
        if (!networks::inOneSpace(*first, *last)) {
            return networks::notPrivate(name, u"range"_s);
        }
        return Scope{name, *first, *last, {}, true, false};
    }
    const auto noAddress = [&text] {
        return invalid(
            u'"' + kvmd::plain(QJsonValue(text), 40) +
            u"\" is no network, range or address: write it as 10.0.5.0/24, 10.0.5.10-10.0.5.40 or 10.0.5.20."_s);
    };
    const std::optional<quint32> alone = networks::addressFrom(text);
    const auto place = kvm::addressFrom(text);
    if (!alone && !place) {
        // (What is wrong with an address that has a way or a port, its reader says better.)
        return text.contains(u':') ? place.error() : noAddress();
    }
    const std::optional<quint32> address = alone ? alone : networks::addressFrom(place.value().host());
    if (!address) {
        return noAddress(); // (a name, or IPv6)
    }
    if (networks::spaceOf(*address) == networks::Space::None) {
        return networks::notPrivate(networks::textOf(*address), u"address"_s);
    }
    if (alone) {
        return Scope{text, *address, *address, {}, true, false};
    }
    return Scope{place.value().toString(QUrl::FullyEncoded),
                 *address,
                 *address,
                 place.value(),
                 !schemeTyped,
                 kvm::portWasTyped(text)};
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

// What a search was given: its scopes, without those inside another, and how many addresses that is.
struct Discovery::Wanted {
    QList<Scope> scopes;
    quint64 size = 0;  // each address once, whoever's it is
    quint64 asked = 0; // ...without those that are never asked
    QStringList of;
};

base::Result<Discovery::Wanted> Discovery::wantedOf(const QStringList& scopes, qsizetype tailnets,
                                                    const QSet<quint32>& own)
{
    QList<Scope> read;
    for (const QString& input : scopes) {
        const QString text = input.trimmed();
        if (text.isEmpty()) {
            continue;
        }
        const auto scope = scopeFrom(text);
        if (!scope) {
            return scope.error();
        }
        if (!read.contains(scope.value())) {
            read.append(scope.value());
        }
        if (read.size() > maxScopes) {
            return invalid(
                u"That is more than %1 networks and addresses, and one search takes no more."_s.arg(maxScopes));
        }
    }
    if (read.isEmpty() && tailnets == 0) {
        return invalid(u"Nothing is ticked. Tick a network, or type one."_s);
    }
    Wanted wanted;
    // The parts of the address space it is, apart from one another: counted by their ends, so that a /8 is refused as
    // fast as a /19.
    QList<std::pair<quint32, quint32>> parts;
    QSet<QString> places; // ...and each place that is none of a range's
    const auto isNamed = [&wanted](const Scope& one) {
        if (!wanted.of.contains(one.name)) {
            wanted.of.append(one.name);
        }
    };
    // Whether another scope asks it as well: one it lies in, or of two that are as large, the first (and a range rather
    // than an address typed with its way).
    const auto isInAnother = [&read](qsizetype at) {
        const Scope& one = read.at(at);
        for (qsizetype place = 0; place < read.size(); ++place) {
            const Scope& other = read.at(place);
            if (place != at && other.typed.isEmpty() && one.isWithin(other) &&
                (!other.isWithin(one) || place < at || !one.typed.isEmpty())) {
                return true;
            }
        }
        return false;
    };
    for (qsizetype at = 0; at < read.size(); ++at) {
        const Scope& one = read.at(at);
        if (!one.atTheUsualPlace()) {
            wanted.scopes.append(one);
            const QString place = one.typed.toString(QUrl::FullyEncoded);
            if (!places.contains(place)) {
                places.insert(place);
                ++wanted.size;
                if (!neverAsked(one.first, own)) {
                    ++wanted.asked;
                    isNamed(one);
                }
            }
        } else if (!isInAnother(at)) {
            wanted.scopes.append(one);
            parts.append({one.first, one.last});
            if (one.first != one.last || !neverAsked(one.first, own)) {
                isNamed(one);
            }
        } else if (!one.typed.isEmpty()) {
            wanted.scopes.append(one); // (how it was typed holds for the range's address)
        }
    }
    std::ranges::sort(parts);
    QSet<quint32> never = own;
    never.unite(QSet<quint32>(networks::metadataAddresses.cbegin(), networks::metadataAddresses.cend()));
    std::optional<quint32> counted; // the last address that is counted already
    for (const auto& [first, last] : std::as_const(parts)) {
        const quint64 from = counted ? std::max(quint64{first}, quint64{*counted} + 1) : quint64{first};
        if (from > last) {
            continue;
        }
        counted = last;
        const auto ours = std::count_if(never.cbegin(), never.cend(),
                                        [from, to = quint64{last}](quint32 one) { return one >= from && one <= to; });
        wanted.size += quint64{last} - from + 1;
        wanted.asked += quint64{last} - from + 1 - static_cast<quint64>(ours);
    }
    if (wanted.size > quint64{maxTargets}) {
        return invalid(
            u"That is %1, and one search asks %2 at the most: untick a network, or type a smaller one (a /24 "
            "is 254)."_s.arg(networks::counted(wanted.size), networks::numberOf(maxTargets)));
    }
    if (wanted.asked == 0 && tailnets == 0) {
        return invalid(u"There is nothing to ask there: this PC's own addresses are never asked, nor are "
                       "100.100.100.200 and 169.254.169.254 (clouds' metadata addresses)."_s);
    }
    return wanted;
}

QList<Discovery::Target> Discovery::targetsFor(const Wanted& wanted, const QSet<quint32>& own)
{
    QList<Target> targets;
    targets.reserve(static_cast<qsizetype>(wanted.asked));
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
    const auto append = [&](const Scope& scope, const QUrl& address) {
        const QString key = address.toString(QUrl::FullyEncoded);
        const QList<QUrl> engines = kvm::enginePlacesOf(address, scope.portTyped);
        const auto existing = positions.constFind(key);
        if (existing != positions.cend()) {
            // An explicit HTTPS entry always wins over the anonymous fallback of an overlapping
            // range. No spelling of a second scope can quietly undo that choice.
            targets[*existing].tryHttp = targets[*existing].tryHttp && scope.tryHttp;
            // (And an engine is asked wherever either scope has it asked, by that rule as well.)
            for (const QUrl& place : engines) {
                if (!targets[*existing].engines.contains(place)) {
                    targets[*existing].engines.append(place);
                }
            }
            keptToItsScopes(targets[*existing]);
            if (!wanted.of.contains(targets[*existing].of)) {
                targets[*existing].of = scope.name; // (typed with its way before the network it is in)
            }
            return;
        }
        positions.insert(key, static_cast<int>(targets.size()));
        targets.append({address, scope.tryHttp, engines, {}, scope.name});
        keptToItsScopes(targets.last());
    };
    for (const Scope& scope : wanted.scopes) {
        // (Widened, so that a range that ends at the last address there is would end too.)
        for (quint64 number = scope.first; number <= scope.last; ++number) {
            const auto host = static_cast<quint32>(number);
            if (!neverAsked(host, own)) {
                append(scope, scope.typed.isEmpty() ? httpsAt(networks::textOf(host)) : scope.typed);
            }
        }
    }
    return targets;
}

base::Result<Discovery::Plan> Discovery::planFor(const QStringList& scopes, qsizetype tailnets,
                                                 const QSet<quint32>& own)
{
    const auto wanted = wantedOf(scopes, tailnets, own);
    if (!wanted) {
        return wanted.error();
    }
    const auto total = static_cast<int>(wanted.value().asked);
    return Plan{total, total > confirmationThreshold, wanted.value().of};
}

int Discovery::secondsFor(int addresses)
{
    // An address that answers nothing is waited for over HTTPS, and then over plain HTTP.
    const int turns = (addresses + maxConcurrent - 1) / maxConcurrent;
    return (turns * 2 * searchPace().connectWithinMs + 999) / 1000;
}

int Discovery::longestSeconds(int addresses)
{
    constexpr int each = 150;
    return each * std::max(1, (addresses + confirmationThreshold - 1) / confirmationThreshold);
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

Discovery::Discovery(Probe probe, QObject* parent) : Discovery(std::move(probe), Probe{}, Probe{}, parent) {}

Discovery::Discovery(Probe probe, Probe engines, Probe tlsAgain, QObject* parent)
    : QObject(parent), m_probe(std::move(probe)), m_engines(std::move(engines)), m_tlsAgain(std::move(tlsAgain))
{
    m_apart.setSingleShot(true);
    m_apart.setTimerType(Qt::PreciseTimer);
    connect(&m_apart, &QTimer::timeout, this, [this] { pump(m_generation); });
    m_end.setSingleShot(true);
    connect(&m_end, &QTimer::timeout, this, &Discovery::endOfItsTime);
}

Discovery::~Discovery()
{
    // No completion signals while an owner or a dialog is being destroyed.
    m_running = false;
    ++m_generation;
    m_run.reset();
    releaseSearch(this);
}

base::Result<void> Discovery::start(const QStringList& scopes, bool confirmedLarge,
                                    const QList<tailnet::Program>& tailnets, const QSet<quint32>& own)
{
    if (m_running) {
        return base::Error{"busy", "A search is already running. Stop it before starting another."};
    }
    const auto wanted = wantedOf(scopes, tailnets.size(), own);
    if (!wanted) {
        return wanted.error();
    }
    if (wanted.value().asked > quint64{confirmationThreshold} && !confirmedLarge) {
        return base::Error{"confirmation_required",
                           "This search includes more than 1,024 addresses. Confirm it to continue."};
    }
    Discovery* expected = nullptr;
    if (!activeSearch.compare_exchange_strong(expected, this)) {
        return base::Error{"busy",
                           "A search is already running in another window. Stop it there before starting another."};
    }
    m_targets = targetsFor(wanted.value(), own);
    m_own = own;
    m_tailnets = m_askTailnet ? tailnets : QList<tailnet::Program>{};
    m_next = 0;
    m_completed = 0;
    m_listed.clear();
    m_run = std::make_unique<QObject>();
    m_running = true;
    // (From now on: the tailnets' commands are waited for in it too.)
    m_end.start(m_going.endsAfterMs > 0 ? m_going.endsAfterMs
                                        : longestSeconds(static_cast<int>(m_targets.size())) * 1000);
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
    // Asked after the networks, each once, and only at an address of the shared space: whatever a tailnet's command
    // says, nothing else is asked for it. One that is asked already, as an address of a network somebody typed, is not
    // asked again: it is given the name it has on its tailnet.
    QHash<QString, qsizetype> asked;
    for (qsizetype at = 0; at < m_targets.size(); ++at) {
        if (m_targets.at(at).address.scheme() == "https"_L1 && m_targets.at(at).address.port() < 0) {
            asked.insert(m_targets.at(at).address.host(), at);
        }
    }
    for (qsizetype which = 0; which < all.size(); ++which) {
        for (const tailnet::Peer& peer : all.at(which).peers) {
            const std::optional<quint32> number = networks::addressFrom(peer.address);
            if (!tailnet::inSharedSpace(peer.address) || !number || neverAsked(*number, m_own)) {
                continue;
            }
            if (const auto already = asked.constFind(peer.address); already != asked.cend()) {
                if (m_targets.at(*already).name.isEmpty()) {
                    m_targets[*already].name = peer.name;
                }
                continue;
            }
            asked.insert(peer.address, m_targets.size());
            const QUrl address = httpsAt(peer.address);
            m_targets.append({address, true, kvm::enginePlacesOf(address, false), peer.name,
                              tailnet::nameOf(m_tailnets.at(which).network)});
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
    tellProgress();
    if (!alive || !m_running || generation != m_generation) {
        return;
    }
    if (m_targets.isEmpty()) {
        stop(false); // (tailnets alone were searched, and none has a machine to ask)
    } else {
        pump(generation);
    }
}

void Discovery::tellProgress()
{
    const qsizetype last = std::max(m_next, 1) - 1;
    emit progress(m_completed, static_cast<int>(m_targets.size()),
                  last < m_targets.size() ? m_targets.at(last).of : QString());
}

void Discovery::endOfItsTime()
{
    if (!m_running) {
        return;
    }
    const QPointer<Discovery> alive(this);
    const quint64 generation = m_generation;
    emit tookTooLong(m_end.interval() / 1000);
    if (alive && m_running && generation == m_generation) {
        stop(true);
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
    m_apart.stop();
    m_end.stop();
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
    // (One, and the next once its time has come: each address that ends would begin another at once otherwise.)
    while (m_running && generation == m_generation && !m_apart.isActive() && m_pending.size() < m_going.atOnce &&
           m_next < m_targets.size()) {
        if (m_going.apartMs > 0) {
            m_apart.start(m_going.apartMs);
        }
        beginOne(m_next++);
    }
}

void Discovery::beginOne(int index)
{
    const quint64 generation = m_generation;
    Pending& pending = m_pending[index];
    pending.engines = QList<std::optional<KvmProbe::Found>>(m_engines ? m_targets[index].engines.size() : 0);
    ask(index, m_targets[index].address);
    if (m_running && generation == m_generation) {
        askTheEngines(index);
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
        m_apart.stop();
        m_end.stop();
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
    tellProgress();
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
