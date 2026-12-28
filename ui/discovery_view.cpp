#include "discovery_view.h"

#include <algorithm>
#include <utility>

#include <QCoreApplication>
#include <QRegularExpression>
#include <QSet>
#include <QVariantMap>

#include <qkvm/core/kvm_adding.h>

using namespace Qt::StringLiterals;

namespace qkvm::ui {
namespace {

// The first line has room for the names of so many networks, and for so many letters of them (a range is as long as two
// networks): of more, the first are named and the rest counted.
constexpr qsizetype mostNamed = 4;
constexpr qsizetype roomForNames = 80;

// The box's words are the page's (app.js, findDialog), translated under one heading.
QString words(const char* text)
{
    return QCoreApplication::translate("Discovery", text);
}

// "10.0.5.0/24, 10.0.6.0/24 and 10.0.7.0/24"
QString inWords(const QStringList& list)
{
    if (list.size() < 2) {
        return list.join(QString());
    }
    return words("%1 and %2").arg(list.first(list.size() - 1).join(u", "_s), list.constLast());
}

// What is asked, as the first line names it.
QString named(const QStringList& of)
{
    qsizetype first = 0;
    for (qsizetype length = 0; first < std::min(of.size(), mostNamed); ++first) {
        length += of.at(first).size() + 2;
        if (first > 0 && length > roomForNames) {
            break;
        }
    }
    return first == of.size() ? inWords(of)
                              : words("%1 and %2 more").arg(of.first(first).join(u", "_s)).arg(of.size() - first);
}

// Whether it is one address, written alone or with its way and its port, and no network or range.
bool isAnAddress(const QString& name)
{
    return core::networks::addressFrom(name).has_value() || name.contains("://"_L1);
}

// About how long a search takes that may take so many seconds. (The page's words, as far as its search is allowed to
// go.)
QString howLong(int seconds)
{
    if (seconds < 45) {
        return seconds < 25 ? words("some seconds") : words("about half a minute");
    }
    return seconds < 90 ? words("about a minute") : words("about %1 minutes").arg((seconds + 30) / 60);
}

// What is said of a network beside its address and size.
QString hintOf(const core::networks::Network& one)
{
    QStringList said;
    if (!one.name.isEmpty()) {
        said.append(one.name);
    }
    if (one.main) {
        said.append(words("the main network of this PC"));
    }
    if (one.isVirtual) {
        said.append(one.about.isEmpty() ? words("virtual") : words("virtual (%1)").arg(one.about));
    }
    if (one.partOf) {
        said.append(words("the part of %1 around %2").arg(one.partOf->text(), core::networks::textOf(one.address)));
    }
    if (one.sizeUnknown) {
        said.append(
            words("the 254 addresses around %1, as its size is not known").arg(core::networks::textOf(one.address)));
    }
    return said.join(u", "_s);
}

} // namespace

DiscoveryView::DiscoveryView(QObject* parent)
    : QAbstractListModel(parent), m_scanner(new core::Discovery(this)),
      m_hereProvider([] { return core::networks::here(); }),
      m_tailnetsProvider([] { return core::tailnet::installed(); })
{
    listen();
}

DiscoveryView::DiscoveryView(core::Discovery& scanner, const core::networks::Here& here,
                             const QList<core::tailnet::Program>& tailnets, QObject* parent)
    : QAbstractListModel(parent), m_scanner(&scanner), m_hereProvider([here] { return here; }),
      m_tailnetsProvider([tailnets] { return tailnets; })
{
    listen();
}

DiscoveryView::~DiscoveryView()
{
    if (m_scanner != nullptr) {
        disconnect(m_scanner, nullptr, this, nullptr);
        m_scanner->cancel();
    }
}

void DiscoveryView::listen()
{
    connect(m_scanner, &core::Discovery::progress, this, [this](int completed, int total, const QString& at) {
        m_completed = completed;
        m_total = total;
        m_at = at;
        emit changed();
    });
    connect(m_scanner, &core::Discovery::found, this, [this](const core::Discovery::Device& device) {
        if (!m_active || !m_busy) {
            return;
        }
        list(device);
    });
    connect(m_scanner, &core::Discovery::problem, this, [this](const QString& problem) {
        m_problem = problem;
        emit changed();
    });
    connect(m_scanner, &core::Discovery::note, this, [this](const QString& said) {
        m_notes.append(said);
        emit changed();
    });
    connect(m_scanner, &core::Discovery::tookTooLong, this, [this](int seconds) { m_longestTaken = seconds; });
    connect(m_scanner, &core::Discovery::finished, this, [this](bool cancelled) {
        m_busy = false;
        m_state = cancelled ? u"stopped"_s : m_problem.isEmpty() ? u"complete"_s : u"failed"_s;
        emit changed();
    });
    connect(m_scanner, &QObject::destroyed, this, [this] {
        m_busy = false;
        m_state = u"stopped"_s;
        emit changed();
    });
}

// One KVM of the kvmd family (a Comet, a PiKVM) that answered at two addresses, on the network and over a tailnet say,
// is one row, as the web's search lists it (`once` of its discover.py): it makes its certificate itself, and shows the
// same one at both. No other kind is known by its certificate here: a maker may put one on every board. (The web asks
// the network's addresses first and lists at the end; here a row stays the one it is from the moment it is there, and
// the address that answers later is said on it.)
void DiscoveryView::list(const core::Discovery::Device& device)
{
    const auto first = std::ranges::find_if(m_devices, [&device](const Listed& one) {
        return device.kind == core::KvmProbe::Kind::Kvmd && one.device.kind == device.kind &&
               !device.certificate.isEmpty() && one.device.certificate == device.certificate;
    });
    if (first != m_devices.end()) {
        QList<int> roles;
        if (first->also.size() < mostOthers) {
            first->also.append(device.address.toString(QUrl::FullyEncoded));
            roles.append(AlsoRole);
        } else {
            ++first->more;
            roles.append(MoreRole);
        }
        if (first->device.name.isEmpty() && !device.name.isEmpty()) {
            first->device.name = device.name;
            roles.append(NameRole);
        }
        const QModelIndex row = index(static_cast<int>(first - m_devices.begin()));
        emit dataChanged(row, row, roles);
        return;
    }
    const int row = count();
    beginInsertRows({}, row, row);
    m_devices.append({device, {}, 0});
    endInsertRows();
    emit changed();
}

QList<DiscoveryView::Choice> DiscoveryView::choices() const
{
    QList<Choice> all;
    for (const core::networks::Network& one : m_here.networks) {
        all.append({one.range.text(), one.main});
    }
    for (const core::tailnet::Program& one : m_tailnets) {
        all.append({core::tailnet::nameOf(one.network), true});
    }
    return all;
}

QString DiscoveryView::leftOut() const
{
    return m_here.networks.isEmpty() && m_here.leftOut.isEmpty() ? words("No network of this PC is known. Type one.")
                                                                 : m_here.leftOut;
}

QVariantList DiscoveryView::networks() const
{
    QVariantList rows;
    const QList<Choice> all = choices();
    for (qsizetype index = 0; index < all.size(); ++index) {
        const bool tailnet = index >= m_here.networks.size();
        rows.append(QVariantMap{{u"network"_s, all.at(index).key},
                                {u"hint"_s, tailnet ? words("its other machines, whatever network they are on")
                                                    : hintOf(m_here.networks.at(index))},
                                {u"tailnet"_s, tailnet}});
    }
    return rows;
}

QList<bool> DiscoveryView::ticks() const
{
    QList<bool> ticked;
    for (const Choice& one : choices()) {
        ticked.append(isTicked(one));
    }
    return ticked;
}

void DiscoveryView::setManualScope(const QString& scope)
{
    if (m_busy || m_manualScope == scope) {
        return;
    }
    m_manualScope = scope;
    takeAim();
    emit changed();
}

void DiscoveryView::setActive(bool active)
{
    if (m_active == active) {
        return;
    }
    m_active = active;
    if (!active) {
        stop();
        m_confirmationNeeded = false;
    }
    emit changed();
}

void DiscoveryView::forgetResults()
{
    beginResetModel();
    m_devices.clear();
    endResetModel();
    m_notes.clear();
    m_problem.clear();
    m_at.clear();
    m_longestTaken = 0;
    m_completed = 0;
    m_total = 0;
    m_confirmationNeeded = false;
}

void DiscoveryView::prepare()
{
    closed();
    m_here = m_hereProvider();
    m_tailnets = m_tailnetsProvider();
    takeAim();
    emit networksChanged();
    emit ticksChanged();
    emit changed();
}

void DiscoveryView::closed()
{
    stop();
    forgetResults();
    m_showsFound = false;
    m_state = u"idle"_s;
    m_here = {};
    m_tailnets.clear();
    m_aim.clear();
    m_plan.reset();
    emit networksChanged();
    emit ticksChanged();
    emit changed();
}

void DiscoveryView::backToNetworks()
{
    if (m_busy) {
        return;
    }
    forgetResults();
    m_showsFound = false;
    m_state = u"idle"_s;
    emit changed();
}

void DiscoveryView::selectNetwork(int index, bool selected)
{
    const QList<Choice> all = choices();
    if (m_busy || index < 0 || index >= all.size()) {
        return;
    }
    m_ticks.insert(all.at(index).key, selected);
    takeAim();
    emit ticksChanged();
    emit changed();
}

QStringList DiscoveryView::scopes() const
{
    QStringList chosen;
    const QList<Choice> all = choices();
    for (const Choice& one : all.first(m_here.networks.size())) {
        if (isTicked(one)) {
            chosen.append(one.key);
        }
    }
    // (A range may be written with blanks around its dash.)
    static const QRegularExpression dash(u"\\s*-\\s*"_s);
    static const QRegularExpression between(u"[\\s,;]+"_s);
    QString typed = m_manualScope;
    chosen.append(typed.replace(dash, u"-"_s).split(between, Qt::SkipEmptyParts));
    return chosen;
}

QList<core::tailnet::Program> DiscoveryView::chosenTailnets() const
{
    QList<core::tailnet::Program> chosen;
    const QList<Choice> all = choices();
    for (qsizetype index = 0; index < m_tailnets.size(); ++index) {
        if (isTicked(all.at(m_here.networks.size() + index))) {
            chosen.append(m_tailnets.at(index));
        }
    }
    return chosen;
}

void DiscoveryView::takeAim()
{
    m_problem.clear();
    m_confirmationNeeded = false;
    const QList<core::tailnet::Program> tailnets = chosenTailnets();
    const auto plan = core::Discovery::planFor(scopes(), tailnets.size(), m_here.own);
    if (!plan) {
        m_plan.reset();
        m_aim = QString::fromStdString(plan.error().message);
        return;
    }
    m_plan = plan.value();
    QStringList names;
    for (const core::tailnet::Program& one : tailnets) {
        names.append(core::tailnet::nameOf(one.network));
    }
    if (m_plan->total == 0) {
        m_aim = words("Asks the machines of %1.").arg(inWords(names));
        return;
    }
    const QString of = named(m_plan->of);
    // (An address typed alone is what it is, and not one of itself.)
    const QString asks =
        m_plan->of.size() == 1 && isAnAddress(m_plan->of.constFirst())
            ? of
            : words("the %1 of %2").arg(core::networks::counted(static_cast<quint64>(m_plan->total)), of);
    const int seconds = core::Discovery::secondsFor(m_plan->total);
    m_aim = (names.isEmpty() ? words("Asks %1.").arg(asks)
                             : words("Asks %1, and the machines of %2.").arg(asks, inWords(names))) +
            u' ' + (seconds < 25 ? words("This takes %1.") : words("This can take %1.")).arg(howLong(seconds));
}

QString DiscoveryView::confirmation() const
{
    if (!m_confirmationNeeded || !m_plan) {
        return {};
    }
    return words(
               "That is %1, and asking them all can take %2. Stop ends it at any time, with what was found until then.")
        .arg(core::networks::counted(static_cast<quint64>(m_plan->total)),
             howLong(core::Discovery::secondsFor(m_plan->total)));
}

QString DiscoveryView::said() const
{
    if (!m_problem.isEmpty()) {
        return m_problem;
    }
    const auto number = [](int one) { return core::networks::numberOf(static_cast<quint64>(one)); };
    if (m_busy) {
        return m_at.isEmpty()
                   ? words("Asking which machines there are…")
                   : words("Asking %1: %2 of %3 done.")
                         .arg(m_at, number(m_completed), core::networks::counted(static_cast<quint64>(m_total)));
    }
    if (m_state != "complete"_L1 && m_state != "stopped"_L1) {
        return {};
    }
    const QString found = m_devices.isEmpty()     ? words("No device was found.")
                          : m_devices.size() == 1 ? words("1 device was found.")
                                                  : words("%1 devices were found.").arg(m_devices.size());
    if (m_state == "complete"_L1) {
        return m_total == 0
                   ? words("There was no machine to ask.")
                   : words("Asked %1.").arg(core::networks::counted(static_cast<quint64>(m_total))) + u' ' + found;
    }
    // (After those it is done with: others had been asked too, and had not answered yet.)
    const QString where = m_completed == 0
                              ? words("The search was stopped")
                              : words("The search was stopped after %1 of its %2")
                                    .arg(number(m_completed), core::networks::counted(static_cast<quint64>(m_total)));
    const QString why = m_longestTaken == 0 ? QString()
                                            : (m_longestTaken > core::Discovery::longestSeconds(0)
                                                   ? words(": one search of so many takes %1 seconds at the most")
                                                   : words(": one search takes %1 seconds at the most"))
                                                  .arg(core::networks::numberOf(static_cast<quint64>(m_longestTaken)));
    return where + why + u'.' + (m_completed == 0 ? QString() : u' ' + found);
}

// The box may have been open for an hour, and the laptop in another Wi-Fi since: nobody is asked on a network that was
// not shown, nor at an address this PC has by now. What changed beside what is ticked holds up nothing.
bool DiscoveryView::isStillThere()
{
    core::networks::Here now = m_hereProvider();
    if (now == m_here) {
        return true;
    }
    const auto ticked = [this] {
        const QStringList all = scopes();
        return QSet<QString>(all.cbegin(), all.cend());
    };
    const QSet<QString> shown = ticked();
    const bool asksFirst = m_confirmationNeeded;
    m_here = std::move(now);
    takeAim();
    const bool same = ticked() == shown;
    if (same) {
        m_confirmationNeeded = asksFirst && m_plan;
    } else {
        forgetResults(); // (as the search would have: it is the networks that are to be looked at)
        m_showsFound = false;
        m_state = u"idle"_s;
        m_problem = words("This PC's networks have changed since they were listed. Look at what is ticked, and press "
                          "Search again.");
    }
    emit networksChanged();
    emit ticksChanged();
    emit changed();
    return same;
}

void DiscoveryView::start(bool confirmed)
{
    if (!canSearch() || m_scanner == nullptr || !isStillThere() || !m_plan) {
        return; // (why is in the first line)
    }
    const auto plan = *m_plan;
    m_problem.clear();
    if (plan.needsConfirmation && (!confirmed || !m_confirmationNeeded)) {
        m_confirmationNeeded = true;
        emit changed();
        return;
    }
    const auto started = m_scanner->start(scopes(), confirmed && m_confirmationNeeded, chosenTailnets(), m_here.own);
    m_confirmationNeeded = false;
    if (!started) {
        m_problem = QString::fromStdString(started.error().message);
        emit changed();
        return;
    }
    forgetResults();
    m_total = plan.total;
    m_busy = true;
    m_showsFound = true;
    m_state = u"searching"_s;
    emit changed();
}

void DiscoveryView::answer(bool yes)
{
    if (!m_confirmationNeeded) {
        return;
    }
    if (yes) {
        start(true);
        return;
    }
    m_confirmationNeeded = false;
    emit changed();
}

void DiscoveryView::stop()
{
    if (m_scanner != nullptr && m_busy) {
        m_scanner->cancel();
    }
}

void DiscoveryView::choose(int index)
{
    if (index >= 0 && index < m_devices.size()) {
        const core::Discovery::Device device = m_devices.at(index).device;
        use(device.address.toString(QUrl::FullyEncoded), device.kind);
    }
}

void DiscoveryView::chooseOther(int index, int other)
{
    if (index >= 0 && index < m_devices.size() && other >= 0 && other < m_devices.at(index).also.size()) {
        const QString address = m_devices.at(index).also.at(other);
        use(address, m_devices.at(index).device.kind);
    }
}

void DiscoveryView::use(const QString& address, core::KvmProbe::Kind kind)
{
    // (Only of a family this program adds by itself: a kvmd, a JetKVM, a server's controller, a PC with Intel AMT.)
    const QString family = core::kvm::familyOf(kind);
    if (!m_active || family.isEmpty()) {
        return;
    }
    stop();
    emit addressChosen(address, family);
}

int DiscoveryView::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : count();
}

QVariant DiscoveryView::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_devices.size()) {
        return {};
    }
    const core::Discovery::Device& device = m_devices.at(index.row()).device;
    switch (role) {
    case AddressRole:
        return device.address.toString(QUrl::FullyEncoded);
    case FamilyRole:
        switch (device.kind) {
        case core::KvmProbe::Kind::Kvmd:
            return u"kvmd"_s;
        case core::KvmProbe::Kind::JetKvm:
            return u"jetkvm"_s;
        case core::KvmProbe::Kind::Redfish:
            return u"redfish"_s;
        case core::KvmProbe::Kind::Amt:
            return u"amt"_s;
        default:
            return QString();
        }
    case SupportedRole:
        return !core::kvm::familyOf(device.kind).isEmpty();
    case EncryptedRole:
        return device.address.scheme() == u"https";
    case NameRole:
        return device.name;
    case AlsoRole:
        return m_devices.at(index.row()).also;
    case MoreRole:
        return m_devices.at(index.row()).more;
    default:
        return {};
    }
}

QHash<int, QByteArray> DiscoveryView::roleNames() const
{
    return {{AddressRole, "address"},
            {FamilyRole, "family"},
            {SupportedRole, "supported"},
            {EncryptedRole, "encrypted"},
            {NameRole, "name"},
            {AlsoRole, "also"},
            {MoreRole, "more"}};
}

} // namespace qkvm::ui
