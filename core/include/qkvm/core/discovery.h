#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include <QHash>
#include <QList>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QUrl>

#include <qkvm/base/result.h>
#include <qkvm/core/kvm_probe.h>
#include <qkvm/core/tailnet.h>

namespace qkvm::core {

// Discovery is explicitly started by a person. Listing interfaces and planning a search send
// nothing. Each target is asked anonymously by KvmProbe; adding and trusting it remain separate.
// This first slice accepts numeric private IPv4 addresses, CIDRs and inclusive address ranges.
// Names, IPv6 and announcements come later.
//
// Beside those scopes, the machines of this PC's tailnets (tailnet.h), where the person chose them: each chosen one's
// command is asked first, for a few seconds at the most, and then its machines after the scopes' addresses, as they
// are asked. A tailnet that could not be asked is said (note), and the search is made without it.
//
// Beside the families' questions, each target is asked whether a PC's Intel AMT engine answers
// (KvmProbe::askForAnEngine, with no password), at the same time: at its host's two engine ports (16993 with TLS, 16992
// plain; at the first alone where the scope was typed with https://, T35), or at the address itself where a port was
// typed (and not there too where another scope has its engine ports asked, T36). As the web lists one (its discover):
// at its TLS port where
// it answers there; at its plain port only where nothing listens on its TLS port; at its TLS address where only the
// plain port answers and something on the TLS port did not answer in time or did not finish a TLS handshake (adding it
// says what is wrong there, and the plain way is the person's to type); and not at all where something that is no
// engine answers on its TLS port. Looking is not signing in.
// Beside a plain port where an engine answered, a TLS port whose line was neither let in nor refused within the
// search's let-in is asked once more, given as long as an adding gives it (kvm::tlsRefusedWithinMs): Windows says that
// a line is refused only after it has called again, so a port where nothing listens is told as one, and the PC listed
// at its plain address, where Add finds it (L1, as an adding does, P5). Nowhere else, and once.
class Discovery : public QObject {
    Q_OBJECT

public:
    static constexpr int maxTargets = 4096;
    static constexpr int confirmationThreshold = 256;
    // A KvmProbe asks three family endpoints together, and an engine's two ports are asked beside them, so this is at
    // most 80 requests at once.
    static constexpr int maxConcurrent = 16;

    struct Network {
        QString interfaceName;
        QString label;
        QString address;
        QString cidr;
        int prefixLength = 0;
        quint64 hostCount = 0;
    };
    struct Plan {
        int total = 0;
        bool needsConfirmation = false;
    };
    struct Device {
        QUrl address;
        KvmProbe::Kind kind = KvmProbe::Kind::Nothing;
        QByteArray certificate;
        bool trustedByWindows = false;
        QString name; // what a machine of a tailnet calls itself there; empty for any other
    };

    // The adapter name, actual address and actual prefix; no /24 assumption. Unusable, down,
    // loopback and nonprivate IPv4 interfaces are omitted. Networks larger than the scan limit
    // are still listed so the person can enter a smaller range. Nothing is selected here.
    static QList<Network> networks();
    // Every nonblank item is one scope: 192.168.1.20, http(s)://192.168.1.20:8443,
    // 192.168.1.0/24 or 192.168.1.20-192.168.1.40. CIDRs exclude network/broadcast
    // addresses except /31 and /32. Only RFC1918 and 169.254/16 are accepted. The shared space
    // (100.64/10) is refused: of it only a tailnet's own machines are asked, never a range. A
    // network broader than /20 is refused, including one whose overlap would otherwise fit the
    // target limit. `tailnets`: how many are asked beside them; with one, there may be no scope.
    // Their machines are not counted in the plan (which are there is known once they are asked):
    // each adds tailnet::mostPeers at the most.
    static base::Result<Plan> planFor(const QStringList& scopes, qsizetype tailnets = 0);

    // Tests replace only the anonymous probe. The callback may be synchronous or asynchronous;
    // its result is processed on a later event-loop turn. Deleting lifetime must stop all
    // work, including network requests. A late callback cannot revive a cancelled search.
    using Probe = std::function<void(const QUrl&, QObject* lifetime, std::function<void(KvmProbe::Found)>)>;
    // ...and what asks a tailnet's command (tailnet::ask), by the same rules.
    using AskTailnet =
        std::function<void(const tailnet::Program&, QObject* lifetime, std::function<void(tailnet::Said)>)>;

    // The times of the search's own probes: an address's questions, and an engine's alone (searchPace); an engine's TLS
    // port asked once more (tlsAgainPace: let in within kvm::tlsRefusedWithinMs, L1).
    static KvmProbe::Pace searchPace();
    static KvmProbe::Pace tlsAgainPace();

    explicit Discovery(QObject* parent = nullptr);
    // A test's families' probe; no engine is asked.
    explicit Discovery(Probe probe, QObject* parent = nullptr);
    // ...and a test's engine's probe too (as KvmProbe::askForAnEngine is asked); and the one that asks an engine's TLS
    // port once more (as above; none: it is not asked again).
    Discovery(Probe probe, Probe engines, Probe tlsAgain = {}, QObject* parent = nullptr);
    ~Discovery() override;
    // A test's asking of a tailnet. (Made with a test's probe, a search has none of its own, and asks no tailnet.)
    void askTailnetsBy(AskTailnet ask) { m_askTailnet = std::move(ask); }

    // Validates before changing any existing run. Only one search may run across all windows. Searches
    // over 256 targets require a separate explicit confirmation. Traffic begins after return.
    // `tailnets`: the ones whose machines are asked too.
    base::Result<void> start(const QStringList& scopes, bool confirmedLarge = false,
                             const QList<tailnet::Program>& tailnets = {});
    // Stops pending and active work immediately; emits finished(true) only for an active run.
    void cancel();
    bool running() const { return m_running; }

signals:
    // (First once the tailnets have answered: how many addresses there are is known then.)
    void progress(int completed, int total);
    // What whoever searches is to know of a tailnet of this search (tailnet::Said::note).
    void note(const QString& said);
    void found(const qkvm::core::Discovery::Device& device);
    // A damaged TLS installation stops the search instead of falling back to plain HTTP.
    void problem(const QString& message);
    void finished(bool cancelled);

private:
    struct Target {
        QUrl address;
        bool tryHttp = false;
        // Where an engine is asked for it (kvm::enginePlacesOf).
        QList<QUrl> engines;
        QString name; // (Device::name)
    };
    // What came of a target that is under way: of the families' questions, where they ended; of each engine place.
    struct Pending {
        std::optional<std::pair<QUrl, KvmProbe::Found>> families;
        QList<std::optional<KvmProbe::Found>> engines;
        bool tlsAskedAgain = false; // its engine's TLS port has been asked once more (L1)
    };
    static base::Result<QList<Target>> targetsFor(const QStringList& scopes, qsizetype tailnets);
    void askTheTailnets(quint64 generation);
    void tailnetAnswered(quint64 generation, qsizetype index, const tailnet::Said& said);
    // Every address is known: they are asked.
    void begin(quint64 generation);
    void pump(quint64 generation);
    void ask(int index, const QUrl& address);
    void askTheEngines(int index);
    // Asks the engine's place `place` of target `index` by `probe`, under `attempt`; its answer goes to engineAnswered.
    void askAnEngine(const Probe& probe, int index, QObject* attempt, qsizetype place);
    void answered(quint64 generation, int index, QObject* attempt, const QUrl& address, const KvmProbe::Found& answer);
    void engineAnswered(quint64 generation, int index, QObject* attempt, qsizetype place,
                        const KvmProbe::Found& answer);
    // A target is over once its families and its engine places have all answered: what was found is told then.
    void over(quint64 generation, int index);
    void stop(bool cancelled);

    Probe m_probe;
    Probe m_engines;         // none: no engine is asked
    Probe m_tlsAgain;        // none: no engine's TLS port is asked again
    AskTailnet m_askTailnet; // none: no tailnet is asked
    QList<tailnet::Program> m_tailnets;
    QList<std::optional<tailnet::Said>> m_tailnetsSaid;
    QList<Target> m_targets;
    QHash<int, QObject*> m_active;
    QHash<int, QObject*> m_enginesActive;
    QHash<int, Pending> m_pending;
    // What this search listed, by its kind and its address: listed once, however many of its scopes found it there
    // (3-F11), and a find of another kind at the same address listed too (030e-N1).
    QSet<QString> m_listed;
    std::unique_ptr<QObject> m_run;
    quint64 m_generation = 0;
    int m_next = 0;
    int m_completed = 0;
    bool m_running = false;
};

} // namespace qkvm::core

Q_DECLARE_METATYPE(qkvm::core::Discovery::Device)
