#pragma once

#include <functional>
#include <optional>
#include <utility>

#include <QAbstractListModel>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <qkvm/core/discovery.h>
#include <qkvm/core/networks.h>
#include <qkvm/core/tailnet.h>

namespace qkvm::ui {

// A discovery belongs to one window's Add KVM dialog. Nothing is asked on construction or when the
// dialog opens: the person sees which networks there are, ticks them, and presses Search. A result
// only supplies an address to the existing add workflow, which checks the device and its
// certificate again before signing in. No credentials, remembered trust, or wall changes belong to
// discovery. This PC's tailnets (core::tailnet) are rows beside its networks, listed where their
// command is installed: one is asked for its machines only once Search is pressed.
//
// As in the web's box (0.6.1), the main network of this PC is ticked, one of a real adapter with a way to the internet
// (core::networks::hereOf), and so are its tailnets; every other network is there to be ticked. What was ticked and
// typed is there again when the box is opened again, for as long as the window is there, and is kept nowhere.
class DiscoveryView : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    // This PC's networks, then its tailnets: `network`, `hint`, `tailnet`; and which of them are ticked, in that order.
    // (Two things: a list made anew at each tick would leave the keyboard, and where it was scrolled to.)
    Q_PROPERTY(QVariantList networks READ networks NOTIFY networksChanged)
    Q_PROPERTY(QList<bool> ticks READ ticks NOTIFY ticksChanged)
    // What is typed: networks, ranges and addresses, several with a blank, a comma or a semicolon between them.
    Q_PROPERTY(QString manualScope READ manualScope WRITE setManualScope NOTIFY changed)
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY changed)
    // Why none of this PC's networks is ticked at first, where none is.
    Q_PROPERTY(QString leftOut READ leftOut NOTIFY networksChanged)
    // What will be searched as it is ticked and typed now, and about how long that takes; or why it cannot be.
    Q_PROPERTY(QString aim READ aim NOTIFY changed)
    Q_PROPERTY(bool canSearch READ canSearch NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(int completed READ completed NOTIFY changed)
    Q_PROPERTY(int total READ total NOTIFY changed)
    Q_PROPERTY(int count READ count NOTIFY changed)
    Q_PROPERTY(QString state READ state NOTIFY changed)
    // How far the search has come, or what came of it, in a sentence; `saidBad`: it is what went wrong.
    Q_PROPERTY(QString said READ said NOTIFY changed)
    Q_PROPERTY(bool saidBad READ saidBad NOTIFY changed)
    // The list is of what was found (from Search on), and not of the networks to choose from.
    Q_PROPERTY(bool showsFound READ showsFound NOTIFY changed)
    // What is to be known of the tailnets of this search: why one could not be asked, say.
    Q_PROPERTY(QStringList notes READ notes NOTIFY changed)
    // Search was pressed for so many addresses that it is asked about first: the question, until it is answered.
    Q_PROPERTY(bool confirmationNeeded READ confirmationNeeded NOTIFY changed)
    Q_PROPERTY(QString confirmation READ confirmation NOTIFY changed)

public:
    enum Role {
        AddressRole = Qt::UserRole + 1,
        FamilyRole,
        SupportedRole,
        EncryptedRole,
        NameRole,
        AlsoRole,
        MoreRole
    };
    // So many other addresses of one KVM are on its row, and the rest are counted (`more`). Whoever answers at every
    // address with one certificate would else fill the box with one row, and its thread with laying that out.
    static constexpr qsizetype mostOthers = 8;

    explicit DiscoveryView(QObject* parent = nullptr);
    // Tests inject a scanner that never uses the network, and a fixed interface inventory, and tailnets.
    DiscoveryView(core::Discovery& scanner, const core::networks::Here& here,
                  const QList<core::tailnet::Program>& tailnets = {}, QObject* parent = nullptr);
    ~DiscoveryView() override;
    // Who says what this PC is on. (Tests change it while the box is open, as a laptop changes its Wi-Fi.)
    void readNetworksBy(std::function<core::networks::Here()> reading) { m_hereProvider = std::move(reading); }

    QVariantList networks() const;
    QList<bool> ticks() const;
    QString leftOut() const;
    QString manualScope() const { return m_manualScope; }
    void setManualScope(const QString& scope);
    bool active() const { return m_active; }
    void setActive(bool active);
    QString aim() const { return m_aim; }
    bool canSearch() const { return m_plan.has_value() && m_active && !m_busy; }
    bool busy() const { return m_busy; }
    int completed() const { return m_completed; }
    int total() const { return m_total; }
    int count() const { return static_cast<int>(m_devices.size()); }
    QString state() const { return m_state; }
    QString said() const;
    bool saidBad() const { return !m_problem.isEmpty(); }
    bool showsFound() const { return m_showsFound; }
    QStringList notes() const { return m_notes; }
    bool confirmationNeeded() const { return m_confirmationNeeded; }
    QString confirmation() const;

    // The box opens: which networks there are now, and what is ticked of them. Nothing is sent for it.
    Q_INVOKABLE void prepare();
    Q_INVOKABLE void closed();
    Q_INVOKABLE void selectNetwork(int index, bool selected);
    Q_INVOKABLE void start(bool confirmed = false);
    // The question before a large search, answered.
    Q_INVOKABLE void answer(bool yes);
    // No further address is asked; what was found stays.
    Q_INVOKABLE void stop();
    // From what was found back to the networks. (Not while it searches.)
    Q_INVOKABLE void backToNetworks();
    Q_INVOKABLE void choose(int index);
    // The same with one of the other addresses the KVM of that row answered at (`also`), by its place there.
    Q_INVOKABLE void chooseOther(int index, int other);

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

signals:
    void changed();
    void networksChanged();
    void ticksChanged();
    // A result's address, for the box that adds a KVM, and the family of what answered there ("kvmd",
    // "jetkvm": OwnKvm::kind), for the box to show what that family has (a JetKVM no user name).
    void addressChosen(const QString& address, const QString& family);

private:
    // A row: what was found, and the other addresses the same KVM answered at (list()).
    struct Listed {
        core::Discovery::Device device;
        QStringList also; // mostOthers of them at the most
        int more = 0;     // those there was no room for
    };

    // A row of networks(): what it is known by (its network, or a tailnet's name), and whether it is ticked until
    // somebody says otherwise.
    struct Choice {
        QString key;
        bool byItself = false;
    };

    void listen();
    void list(const core::Discovery::Device& device);
    void use(const QString& address, core::KvmProbe::Kind kind);
    void forgetResults();
    // What the first line says, of what is ticked and typed now.
    void takeAim();
    // This PC's networks once more, as the search starts: whether what is ticked is still what was shown.
    bool isStillThere();
    QList<Choice> choices() const;
    bool isTicked(const Choice& one) const { return m_ticks.value(one.key, one.byItself); }
    QStringList scopes() const;
    QList<core::tailnet::Program> chosenTailnets() const;

    QPointer<core::Discovery> m_scanner;
    std::function<core::networks::Here()> m_hereProvider;
    core::networks::Here m_here;
    std::function<QList<core::tailnet::Program>()> m_tailnetsProvider;
    QList<core::tailnet::Program> m_tailnets;
    QHash<QString, bool> m_ticks; // what somebody ticked or unticked, by Choice::key
    QString m_manualScope;
    QString m_aim;
    std::optional<core::Discovery::Plan> m_plan; // none: it cannot be searched as it is ticked now
    QList<Listed> m_devices;
    QString m_state = QStringLiteral("idle");
    QString m_problem;
    QStringList m_notes;
    QString m_at;           // what is being asked
    int m_longestTaken = 0; // the search ended by itself after so many seconds, as long as one may take
    bool m_active = false;
    bool m_busy = false;
    bool m_showsFound = false;
    int m_completed = 0;
    int m_total = 0;
    bool m_confirmationNeeded = false;
};

} // namespace qkvm::ui
