#include "machine_actions.h"

#include <algorithm>
#include <optional>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimeZone>

#include <qkvm/core/folder_rights.h>
#include <qkvm/core/kvmd_answers.h>
#include <qkvm/core/server_client.h>

#include "wall_cards.h"

using namespace Qt::StringLiterals;

namespace qkvm::ui {

namespace {

// What is told of an action is said as the page says it, and translated where the menu's words are.
QString words(const char* text)
{
    return QCoreApplication::translate("Actions", text);
}

void leaveOldRdpFiles(const QString& root)
{
    // The folders of openings a day old or more go, each with its one file, as Remote Desktop has read it by then: of
    // what is in the folder for them, only a folder of an opening's name (not a link), holding .rdp files alone (none a
    // link), the newest of them a day old. Nothing else there is touched. (Only once the folder and the data folder
    // above it are its user's alone: nobody else may have put a thing in it.)
    static const QRegularExpression opening(QRegularExpression::anchoredPattern(u"open-[A-Za-z0-9]{6}"_s));
    const QDateTime dayAgo = QDateTime::currentDateTimeUtc().addDays(-1);
    const QFileInfoList folders =
        QDir(root).entryInfoList(QDir::Dirs | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const QFileInfo& folder : folders) {
        if (!opening.match(folder.fileName()).hasMatch() || folder.isSymLink() || folder.isJunction() ||
            folder.isShortcut()) {
            continue;
        }
        const QFileInfoList files =
            QDir(folder.absoluteFilePath())
                .entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        const bool old = std::ranges::all_of(files, [&](const QFileInfo& one) {
            return one.isFile() && !one.isSymLink() && !one.isJunction() && !one.isShortcut() &&
                   one.suffix().compare(u"rdp"_s, Qt::CaseInsensitive) == 0 &&
                   one.lastModified(QTimeZone::UTC) <= dayAgo;
        });
        if (!old) {
            continue;
        }
        for (const QFileInfo& one : files) {
            QFile::remove(one.absoluteFilePath());
        }
        QDir(root).rmdir(folder.fileName());
    }
}

} // namespace

MachineActions::MachineActions(ActionsView& view, WallView& wall, WallMachines& machines, UnderWay& underWay,
                               QObject* parent)
    : QObject(parent), m_view(view), m_media(view.media()), m_keysOf(&view), m_wall(wall), m_machines(machines),
      m_underWay(underWay), m_bulk(waysOfARun())
{
    connect(&m_view, &ActionsView::pickedAsked, this, &MachineActions::openPicked);
    connect(&m_view, &ActionsView::runStopAsked, &m_bulk, &BulkRun::stop);
    connect(&m_view, &ActionsView::runRetryAsked, &m_bulk, &BulkRun::retry);
    connect(&m_view, &ActionsView::runCloseAsked, this, &MachineActions::closeRun);
    connect(&m_bulk, &BulkRun::changed, this, &MachineActions::showRun);
    connect(&m_bulk, &BulkRun::finished, this, &MachineActions::runFinished);
    connect(&m_view, &ActionsView::openAsked, this, &MachineActions::open);
    connect(&m_view, &ActionsView::closeAsked, this, &MachineActions::close);
    connect(&m_view, &ActionsView::chosen, this, &MachineActions::choose);
    connect(&m_view, &ActionsView::answered, this, &MachineActions::answer);
    connect(&m_view, &ActionsView::saidNo, this, &MachineActions::answerNo);
    connect(&m_view, &ActionsView::portAsked, this, &MachineActions::showPort);
    connect(&m_view, &ActionsView::consoleAsked, this, &MachineActions::openConsole);
    connect(&m_view, &ActionsView::cardActionAsked, this, &MachineActions::cardAction);
    connect(&m_view, &ActionsView::firmwareSourceAsked, this, &MachineActions::openFirmwareSource);
    connect(&m_view, &ActionsView::keysAsked, this, &MachineActions::sendKeys);
    connect(&m_view, &ActionsView::textAsked, this, &MachineActions::typeText);
    connect(&m_view, &ActionsView::openInAsked, this,
            [this](const QString& meshCentral, const QString& rustDesk, const QString& rdp) {
                saveTheLinks({meshCentral, rustDesk, rdp});
            });
    connect(&m_view, &ActionsView::codeAsked, this, &MachineActions::sendTheCode);
    connect(&m_view, &ActionsView::formCloseAsked, this, [this] { closeForm(); });
    connect(&m_view, &ActionsView::textFormAsked, this, [this](const QString& key) {
        const auto* machine = machineOf(key);
        if (machine != nullptr && mayActOn(key) && isFree(*machine)) {
            openForm(*machine, u"text"_s);
        }
    });
    connect(&m_machines, &WallMachines::wallChanged, this, &MachineActions::followTheWall);
    // An open menu is of the machine as it is now: a server that was switched on meanwhile is
    // offered "Shut down", and a machine that left the wall has no menu.
    connect(&m_machines, &WallMachines::wallChanged, this, &MachineActions::fill);
    connect(&m_machines, &WallMachines::statusChanged, this, &MachineActions::fill);
    connect(&m_machines, &WallMachines::statusChanged, this, &MachineActions::keepTheForm);
    // Ctrl+Alt+Del and Alt+F4 of a machine's large view, where they go as an action (keysOfTheView).
    m_view.takeViewKeysWith([this](const QString& key, const QString& which, const QList<int>& chord) {
        return keysOfTheView(key, which, chord);
    });
    // What the media box did may show on the machine's card: it is asked again soon.
    connect(m_view.media(), &MediaView::done, this, [this](const QString& key) { m_machines.lookAgainSoon(key); });
    // And what the wall says now of a KVM of this PC's own, which the box reads as a mount is asked, to name the input
    // on screen (the second security review of 0.3.0, 4-C2): nothing of a server's machine, whose mount names none.
    m_view.media()->setStatusOf([this](const QString& key) -> std::optional<core::Status> {
        const core::Machine* machine = machineOf(key);
        const auto status = m_machines.status().constFind(key);
        if (machine == nullptr || !machine->own || status == m_machines.status().constEnd()) {
            return std::nullopt;
        }
        return *status;
    });
}

MachineActions::~MachineActions()
{
    // (Nothing of this wall's is held by the media box once this is gone, nor by the view's keys: each reached only
    // where it still stands, since a view may end before this does, as tests have it: an ASAN run found the view's
    // keys reached so, as it once found the media box.)
    if (m_media != nullptr) {
        m_media->setStatusOf({});
        m_media->letGo();
    }
    if (m_keysOf != nullptr) {
        m_keysOf->takeViewKeysWith({});
    }
    if (m_control != nullptr) {
        // (Only what this one asked for: the controller may be another runner's now, with a text of its own pending.
        // The seventh re-check of the outside review of 0.2.1, x4.6.)
        m_control->cancelTextOf(this);
        // (What a text, keys or a saved action says as it is called off is what its caller makes of that, and may end
        // the controller: it is looked at again. The fifth re-check of the outside review of 0.2.1, v4.2. Of the
        // refusals this program gives, none does: the one MachineActions gives tells the notices, and nothing more. Of
        // the notices it tells from here: the views of the window end after this, as WallWindows has it.)
        if (m_control != nullptr) {
            m_control->dropUnderWayLook(this);
        }
    }
    endAll();
}

void MachineActions::useControl(MachineControl& control)
{
    // (Bound to another one than before: the look of the first one is not to reach into this, which may end before it.
    // The fifth re-check of the outside review of 0.2.1, v4.3. Only if it is this one's: another runner that took it
    // since keeps it, and with it what waits to be had again there; and where it is this one's, what waits to be had
    // again goes with it, for it would not be held to what is under way any more. The sixth, w4.4 and w4.5.)
    if (m_control != nullptr && m_control != &control) {
        // (What this one's Type text holds there is given back first, which nobody else would: the form's close goes to
        // the controller that is bound then. The seventh re-check of the outside review of 0.2.1, x4.7. What that says
        // as it is called off may end the controller: it is looked at again.)
        m_control->cancelTextOf(this);
        if (m_control != nullptr) {
            m_control->dropUnderWayLook(this);
        }
    }
    m_control = &control;
    // (What any window sent to the machine, as the wall has it: keyboard and mouse are not taken again beside it.)
    control.useUnderWayLook(
        [this](const QString& machine) { return m_underWay.contains(m_machines.actionKey(machine)); }, this);
}

// --- each source by itself -----------------------------------------------------------------------------

MachineActions::Side& MachineActions::sideOf(const QString& source)
{
    auto side = m_sides.find(source);
    if (side == m_sides.end()) {
        side = m_sides.insert(source, Side{});
        side->turn = ++m_turns;
    }
    return *side;
}

quint64 MachineActions::turnOf(const QString& source) const
{
    const auto side = m_sides.constFind(source);
    return side == m_sides.constEnd() ? 0 : side->turn;
}

bool MachineActions::mayActAt(const QString& source) const
{
    const auto side = m_sides.constFind(source);
    return side != m_sides.constEnd() && side->mayAct;
}

bool MachineActions::anyMayAct() const
{
    return std::any_of(m_sides.cbegin(), m_sides.cend(), [](const Side& side) { return side.mayAct; });
}

bool MachineActions::mayActOn(const QString& key) const
{
    const Reached at = m_machines.reach(key);
    return at && mayActAt(at.source);
}

bool MachineActions::mayActAs(const core::Account& account)
{
    return !account.mustEnroll && (account.role == "operator"_L1 || account.role == "admin"_L1);
}

bool MachineActions::supportsOn(const QString& key, const QString& ability) const
{
    const auto* machine = machineOf(key);
    const auto status = m_machines.status().constFind(key);
    return machine != nullptr &&
           core::supports(*machine, status == m_machines.status().constEnd() ? nullptr : &*status, ability);
}

void MachineActions::began(const QString& machine, const QString& title, const QString& source)
{
    const auto identity = m_machines.actionKey(machine);
    m_underWay.insert(identity, title);
    m_pendingKeys.insert(machine, identity);
    m_mine.insert(machine, source);
}

void MachineActions::ended(const QString& machine)
{
    m_mine.remove(machine);
    m_underWay.remove(m_pendingKeys.take(machine));
}

void MachineActions::endAll()
{
    for (auto mine = m_mine.cbegin(); mine != m_mine.cend(); ++mine) {
        m_underWay.remove(m_pendingKeys.take(mine.key()));
    }
    m_mine.clear();
}

void MachineActions::endAllOf(const QString& source)
{
    m_mine.removeIf([&](const auto& mine) {
        if (mine.value() != source) {
            return false;
        }
        m_underWay.remove(m_pendingKeys.take(mine.key()));
        return true;
    });
}

int MachineActions::underWay(const QString& text, const QString& source)
{
    const int notice = m_view.notices()->underWay(text);
    m_noticesOf.insert(notice, source);
    return notice;
}

void MachineActions::over(int notice)
{
    m_noticesOf.remove(notice);
    m_view.notices()->over(notice);
}

void MachineActions::enter(const QString& source, bool mayAct)
{
    if (sideOf(source).mayAct && !mayAct) {
        letGoOf(source);
        // And nothing of it stays picked; where nobody may act on anything any more, machines are
        // not being picked at all.
        if (anyMayAct()) {
            unpick(source);
        } else {
            m_wall.setSelecting(false);
        }
    }
    sideOf(source).mayAct = mayAct;
    m_view.setAllowed(anyMayAct());
    // An open menu is of who they are now: an admin who is one no longer is not told of its machine's firmware.
    if (!m_open.isEmpty() && m_openOf == source) {
        fill();
    }
    // The media box goes where whoever sits here may have that source's media no longer.
    keepTheMediaBox();
}

void MachineActions::enter(const core::Account& account)
{
    enter(QString(), mayActAs(account));
}

void MachineActions::leave(const QString& source)
{
    letGoOf(source);
}

void MachineActions::forgetSource(const QString& source)
{
    letGoOf(source);
    m_sides.remove(source);
    m_view.setAllowed(anyMayAct());
}

void MachineActions::leave()
{
    for (Side& side : m_sides) {
        side.turn = ++m_turns;
        side.mayAct = false;
        side.saved.clear();
    }
    forget(std::nullopt);
}

void MachineActions::letGoOf(const QString& source)
{
    Side& side = sideOf(source);
    side.turn = ++m_turns;
    side.mayAct = false;
    side.saved.clear();
    forget(anyMayAct() ? std::optional<QString>(source) : std::nullopt);
}

void MachineActions::forget(const std::optional<QString>& only)
{
    const auto isOf = [&](const QString& source) { return !only || source == *only; };
    const auto isOfAny = [&](const QSet<QString>& sources) { return !only || sources.contains(*only); };
    m_view.setAllowed(anyMayAct());
    const bool asked = m_asked && isOf(m_asked->source);
    const bool askedOfSeveral = m_askedOfSeveral && isOfAny(m_askedOfSeveral->sources);
    if (m_control != nullptr && (!only || asked || (m_formFor && isOf(m_formOf)))) {
        m_control->cancelTextOf(this);
    }
    if (asked) {
        m_asked.reset();
    }
    if (askedOfSeveral) {
        m_askedOfSeveral.reset();
    }
    if (!only || asked || askedOfSeveral) {
        m_view.showQuestion({});
    }
    if (!only || (!m_open.isEmpty() && isOf(m_openOf)) || (!m_several.isEmpty() && isOfAny(m_severalOf))) {
        close();
    }
    if (!only || (m_formFor && isOf(m_formOf)) || (!m_formForSeveral.isEmpty() && isOfAny(m_formSeveralOf))) {
        closeForm();
    }
    // What is being done to several is nobody's any more where one of them is of the source: nothing
    // more is sent, and nothing is told. (What it has out to the others frees them when answered.)
    if (!only || std::any_of(m_runAt.cbegin(), m_runAt.cend(), [&](const Reached& at) { return at.source == *only; })) {
        forgetTheRun();
    }
    if (m_entering && isOf(m_enteringOf)) {
        m_entering = false;
    }
    // (Also where the box is closed and something it sent is still out: its answer would be told in the corner after
    // this, under whoever sits here next. The outside re-check of 0.2.1, n4.4.)
    // The box, and what it sent at an earlier opening, are each of the source they were made at: leaving one is not
    // leaving the other (the second re-check of the outside review of 0.2.1, r4.6).
    MediaView& media = *m_view.media();
    if (media.opened() && isOf(media.source())) {
        media.letGoOfTheBox();
    }
    if (media.hasSomethingOut() && isOf(media.outOf())) {
        media.letGoOfWhatIsOut();
    }
    if (!only) {
        endAll();
        m_noticesOf.clear();
        m_view.notices()->clear();
        return;
    }
    endAllOf(*only);
    // (Its answers are nobody's: what says that one is on its way is over.)
    QList<int> notices;
    for (auto notice = m_noticesOf.cbegin(); notice != m_noticesOf.cend(); ++notice) {
        if (notice.value() == *only) {
            notices.append(notice.key());
        }
    }
    for (const int notice : std::as_const(notices)) {
        over(notice);
    }
}

void MachineActions::unpick(const QString& source)
{
    const QStringList picked = m_wall.pickedMachines();
    for (const QString& key : picked) {
        if (sourceOf(key) == source) {
            m_wall.machines()->setPicked(key, false);
        }
    }
}

void MachineActions::forgetTheRun()
{
    m_runShown = false;
    m_bulk.forget();
    m_runAt.clear();
    m_runSavedOf.reset();
    m_runSeen.clear();
    m_view.showRun({});
}

// --- one machine ---------------------------------------------------------------------------------------

const core::Machine* MachineActions::machineOf(const QString& id) const
{
    const QList<core::Machine>& machines = m_machines.machines();
    const auto found = std::ranges::find_if(machines, [&](const core::Machine& one) { return one.id == id; });
    return found == machines.end() ? nullptr : &*found;
}

void MachineActions::holdStill(bool still)
{
    m_view.setBusy(still);
}

void MachineActions::open(const QString& machine)
{
    const core::Machine* known = machineOf(machine);
    const Reached at = m_machines.reach(machine);
    if (known == nullptr || !at || !mayActAt(at.source) || refusedAsNotShown(*known)) {
        return;
    }
    close();
    m_open = machine;
    m_openOf = at.source;
    m_openTarget = known->target;
    m_openWhere = whereOf(*known);
    m_menuSavedOf = at.source;
    fill();
    askForSaved(*at.place, at.source);
    // A server's controller wakes nobody: only a KVM is asked whom it can wake. The answer is this menu's, and no
    // other's: not one opened since for the same key, whose tile may be at another machine by then (the fresh review of
    // the second fix round, L3).
    const quint64 opening = ++m_openings;
    if (known->hasPicture && supportsOn(machine, u"wol"_s)) {
        // (Of the machine the menu was opened for, as the page asks them: a server 0.4.0 names none of another put at
        // its tile since, 409 machine_changed, and the wall fetched again closes the menu.)
        at.place->askWakeTargets(at.machine, m_openTarget,
                                 [guard = QPointer<MachineActions>(this), source = at.source, turn = turnOf(at.source),
                                  machine, opening](const base::Result<QList<core::WakeTarget>>& targets) {
                                     // Where they cannot be had, the menu is without them, as the page's is.
                                     if (guard == nullptr || turn != guard->turnOf(source) ||
                                         guard->m_open != machine || guard->m_openings != opening || !targets) {
                                         return;
                                     }
                                     guard->m_wake = targets.value();
                                     guard->fill();
                                 });
    }
}

void MachineActions::askForSaved(core::WallSource& place, const QString& source)
{
    place.askSavedActions([guard = QPointer<MachineActions>(this), source,
                           turn = turnOf(source)](const base::Result<QList<core::SavedAction>>& saved) {
        // Where they cannot be had, the list that was there is kept.
        if (guard == nullptr || turn != guard->turnOf(source) || !saved) {
            return;
        }
        guard->sideOf(source).saved = saved.value();
        guard->fill();
    });
}

QList<core::SavedAction> MachineActions::savedOfTheMenu() const
{
    return m_menuSavedOf ? m_sides.value(*m_menuSavedOf).saved : QList<core::SavedAction>();
}

void MachineActions::close()
{
    // A question that was asked from the menu goes with it.
    if ((m_asked && m_asked->fromMenu) || m_askedOfSeveral) {
        m_asked.reset();
        m_askedOfSeveral.reset();
        m_view.showQuestion({});
    }
    m_open.clear();
    m_openOf.clear();
    m_openTarget.clear();
    m_openWhere.clear();
    m_several.clear();
    m_severalTargets.clear();
    m_severalWhere.clear();
    m_severalOf.clear();
    m_menuSavedOf.reset();
    m_menu = {};
    m_firmwareToldOf.reset();
    m_firmwareKept = false;
    m_wake.clear();
    m_still = 0;
    holdStill(false);
    m_view.showMenu({});
}

void MachineActions::fill()
{
    if (!m_several.isEmpty()) {
        fillForSeveral();
        return;
    }
    if (m_open.isEmpty()) {
        return;
    }
    // (Of the machine its tile was at as it opened, and of no other: where the wall names another there, the menu went,
    // as the wall came: followTheWall.)
    const core::Machine* machine = machineOf(m_open);
    if (machine == nullptr) {
        close();
        return;
    }
    MenuOf of;
    of.machine = *machine;
    if (const auto status = m_machines.status().constFind(m_open); status != m_machines.status().constEnd()) {
        of.status = *status;
    }
    of.saved = savedOfTheMenu();
    of.wake = m_wake;
    of.enlarged = m_wall.enlarged() == m_open;
    of.media = mediaOf(m_openOf) != nullptr;
    of.administered = m_administers && m_administers(m_openOf);
    // (Of a qKVM server that does not say it is 0.4.0 or later: only looked at, 8-F2.)
    if (const Reached at = m_machines.reach(m_open)) {
        of.keptToLooking = at.place->keptToLooking();
    }
    m_menu = menuFor(of);
    // (What is told of its firmware stays as it was when the menu opened: every row stands under it, and would move by
    // its height under the pointer. To an admin alone, all the same.)
    if (!m_firmwareKept) {
        m_firmwareToldOf = m_menu.firmware;
        m_firmwareKept = true;
    } else {
        m_menu.firmware = machine->own || of.administered ? m_firmwareToldOf : std::nullopt;
    }
    m_view.showMenu(shown(m_menu));
}

void MachineActions::choose(const QString& row)
{
    if (!m_several.isEmpty()) {
        chooseForSeveral(row);
        return;
    }
    // While one of its rows is being answered the menu holds still: a second click, or a key held
    // down, is not a second request.
    if (m_open.isEmpty() || m_view.busy()) {
        return;
    }
    const MenuRow* chosen = m_menu.row(row);
    const core::Machine* machine = machineOf(m_open);
    if (chosen == nullptr || !chosen->enabled || machine == nullptr) {
        return;
    }
    if (!chosen->ask) {
        // A row that leads elsewhere in the program.
        if (chosen->id == "console"_L1) {
            // (The menu stays: a console opens beside the program, not in its place.)
            openConsole(m_open);
        } else if (chosen->id == "enlarge"_L1) {
            const QString which = m_open;
            close();
            m_wall.enlarge(which);
        } else if (chosen->id == "edit"_L1) {
            // (The menu goes: the box that changes the KVM opens in its place, for the KVM by its
            // own id, which is what this PC's own wall knows it by.)
            const Reached at = m_machines.reach(m_open);
            close();
            if (at) {
                emit m_view.editAsked(at.machine, false);
            }
        } else if (chosen->id == "openInSet"_L1) {
            const core::Machine whom = *machine;
            openTheLinks(whom);
        } else if (chosen->id == "media"_L1) {
            // (The menu goes: the box opens in its place, as the page's does.)
            openMedia(m_open);
        } else if (chosen->id.startsWith("openIn:"_L1)) {
            // (The menu stays, as for a console: what it opens opens beside the program.)
            const core::Machine whom = *machine;
            openIn(whom, chosen->id.sliced(7));
        } else if (chosen->id == "sendKeys"_L1 || chosen->id == "typeText"_L1) {
            const core::Machine whom = *machine;
            openForm(whom, chosen->id == "sendKeys"_L1 ? u"keys"_s : u"text"_s);
        } else if (chosen->id.startsWith("view:"_L1)) {
            const core::Machine whom = *machine;
            putInView(whom, chosen->id.sliced(5));
        }
        return;
    }
    // (Its own: the menu may be filled anew while this is under way.)
    const core::Machine whom = *machine;
    const Ask ask = *chosen->ask;
    const std::optional<QString> savedOf = m_menuSavedOf;
    perform(whom, ask, true, savedOf);
}

void MachineActions::showPort(const QString& machine, int port)
{
    const core::Machine* known = machineOf(machine);
    const auto status = m_machines.status().constFind(machine);
    // The one that is on the screen already is not asked for again.
    if (!mayActAt(sourceOf(machine)) || known == nullptr || status == m_machines.status().constEnd() ||
        port == status->shownPort) {
        return;
    }
    if (const std::optional<Ask> ask = askToShow(*known, *status, port)) {
        const core::Machine whom = *known;
        perform(whom, *ask, false, std::nullopt);
    }
}

void MachineActions::cardAction(const QString& machine)
{
    const core::Machine* known = machineOf(machine);
    const Reached at = m_machines.reach(machine);
    if (known == nullptr || !at || !mayActAt(at.source)) {
        return;
    }
    const auto status = m_machines.status().constFind(machine);
    // By the rule that put the button on the card, for the machine as it is now: a card that
    // has none any more leads nowhere. (The box knows the KVM by its own id.)
    const CardWay way = cardWayOf(*known, status == m_machines.status().constEnd() ? nullptr : &*status);
    if (way == CardWay::ShowHere) {
        // Asked first, as the page asks it (app.js, showHere): taking it back throws whoever has its own
        // console open out of it.
        Ask ask;
        ask.title = words("Show here");
        ask.action = core::Action::plain(u"resume"_s);
        ask.done = words("shown here");
        ask.confirm = true;
        ask.question = words("Show %1 here?").arg(known->name);
        ask.warning = words("Whoever has its console open is disconnected from it.");
        const core::Machine whom = *known;
        perform(whom, ask, false, std::nullopt);
        return;
    }
    if (way == CardWay::ConfirmServer) {
        // Asked once, Yes or No (the owner's decision of 2026-11-22), of the number the card asks about (review cx2-2,
        // L1), with what that computer says of itself, and nothing of the card's words beside it (cx2-3, L-d): Yes is
        // said to the card's driver, which takes that number for the card; No, by its button, too, and the card
        // refuses that computer from then on, until it is changed with its password typed (M2), whatever the card
        // says by the time it is clicked (cx2-3, M-a: answerNo). The box put away sends nothing, and the card goes on
        // asking.
        const QString askedAbout = status == m_machines.status().constEnd() ? QString() : status->askedAbout;
        Ask ask;
        ask.title = words("Is it this server?");
        ask.action = core::Action::plain(u"its_server"_s);
        ask.action.text = askedAbout;
        ask.done = words("known by its number from now on");
        ask.confirm = true;
        ask.question =
            words("Is the server that answers now at %1's place the server you added as %1?").arg(known->name);
        ask.detail = status == m_machines.status().constEnd() ? QString() : status->saysOfItself;
        ask.warning =
            words("It gives a number of its own now (its UUID), and gave none when its card was added. Say yes "
                  "only if you know it is that server: the card then knows it by that number, and its power "
                  "buttons, its BIOS setup and its console go to it. If it is another computer, say no: the card "
                  "then refuses it, on or off. To take your own server there after that, once it stands there again, "
                  "switch it on from its BMC's own page, then change the card and type its password; or remove the "
                  "card and add it again.");
        ask.yes = words("Yes, it is");
        ask.no = words("No");
        core::Action no = core::Action::plain(u"not_its_server"_s);
        no.text = askedAbout;
        ask.noAction = no;
        const core::Machine whom = *known;
        perform(whom, ask, false, std::nullopt);
        return;
    }
    if (way == CardWay::TypeCode) {
        if (!refusedAsNotShown(*known) && !refusedAsUnknown(*known)) {
            openTheCode(core::Machine(*known));
        }
        return;
    }
    if (way != CardWay::None) {
        emit m_view.editAsked(at.machine, way == CardWay::ReviewCertificate);
    }
}

void MachineActions::openPagesWith(std::function<bool(const QUrl&)> opener)
{
    m_opener = std::move(opener);
}

void MachineActions::openThePage(const QUrl& address)
{
    const QUrl page = core::webAddress(address.toString());
    if (page.isEmpty() || !m_opener || !m_opener(page)) {
        m_view.notices()->tell(Notices::Kind::Failed, words("No browser could be opened for the qKVM page."));
    }
}

void MachineActions::browseTo(const core::Machine& machine, const QUrl& address)
{
    // Only a web address is handed on to be opened, whatever a machine's page says (outside review M4: a VNC server's
    // vnc:// would have Windows start whatever program took that scheme), as openThePage holds it.
    const QUrl page = core::webAddress(address.toString());
    if (page.isEmpty() || !m_opener || !m_opener(page)) {
        m_view.notices()->tell(Notices::Kind::Failed,
                               words("%1: no browser could be opened for its console.").arg(machine.name));
    }
}

void MachineActions::openFirmwareSource(int hole)
{
    if (m_open.isEmpty() || !m_menu.firmware || hole < 0 || hole >= m_menu.firmware->holes.size()) {
        return;
    }
    const QUrl source = m_menu.firmware->holes.at(hole).source;
    if (source.isEmpty() || !m_opener || !m_opener(source)) {
        m_view.notices()->tell(
            Notices::Kind::Failed,
            words("%1: no browser could be opened for what is known of its firmware.").arg(m_menu.title));
    }
}

void MachineActions::openIn(const core::Machine& machine, const QString& kind)
{
    Notices& notices = *m_view.notices();
    if (kind == "meshcentral"_L1) {
        const QUrl page = core::webAddress(machine.openIn.meshCentral);
        if (page.scheme() != "https"_L1 || !m_opener || !m_opener(page)) {
            notices.tell(Notices::Kind::Failed,
                         words("%1: no browser could be opened for its MeshCentral page.").arg(machine.name));
        }
        return;
    }
    if (kind == "rustdesk"_L1) {
        const QUrl link = core::rustDeskLink(machine.openIn.rustDesk);
        if (link.isEmpty() || !m_opener || !m_opener(link)) {
            notices.tell(Notices::Kind::Failed,
                         words("%1: RustDesk could not be opened. Is it installed on this PC?").arg(machine.name));
        }
        return;
    }
    if (kind != "rdp"_L1) {
        return;
    }
    // The host and nothing else, under a name made of the machine's, in a folder of this program's: Windows' Remote
    // Desktop asks for the account and the password itself, as the page's file leaves it to. Each opening its own
    // folder in it, left there for a day: two machines of one name, opened one after the other, each Remote Desktop
    // reads its own file, whenever it comes to read it (one file of that name was the second machine's for both; the
    // outside review of 0.4.0's Open in, F1).
    const QByteArray file = core::rdpFileOf(machine.openIn.rdp);
    if (file.isEmpty()) {
        notices.tell(Notices::Kind::Failed, words("%1: Remote Desktop could not be opened.").arg(machine.name));
        return;
    }
    // In this program's own data folder, never the account's temporary folder, which another account may be let write
    // in; each opening's folder made only its user's, and the file handed to Windows only where no other account can
    // change it or its folder, or put another folder in the place of one, up to the drive's root (the outside security
    // review of 0.4.0, F2; and A4, which found it stopped at the data folder). Its folders above it first, before
    // anything is made or taken away in them; and those made here, once made.
    const QString root = QDir::cleanPath(
        m_rdpFolder.isEmpty()
            ? QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(u"remote-desktop"_s)
            : m_rdpFolder);
    const auto refused = [&](core::ChangedBy by, const QString& where) {
        if (by == core::ChangedBy::OnlyYou) {
            return false;
        }
        notices.tell(Notices::Kind::Failed,
                     (by == core::ChangedBy::Others
                          ? words("%1: Remote Desktop was not opened: other accounts of this PC can change where its "
                                  "file would be (%2).")
                          : words("%1: Remote Desktop was not opened: whether other accounts of this PC can change "
                                  "where its file would be could not be read (%2)."))
                         .arg(machine.name, QDir::toNativeSeparators(where)));
        return true;
    };
    const QString data = QFileInfo(root).absolutePath();
    if (const core::ProgramFolder up = core::foldersUpChangedBy(data); refused(up.by, up.path)) {
        return;
    }
    if (!QDir().mkpath(root)) {
        notices.tell(Notices::Kind::Failed, words("%1: Remote Desktop could not be opened.").arg(machine.name));
        return;
    }
    if (refused(core::aboveChangedBy(root), root) || refused(core::aboveChangedBy(data), data)) {
        return;
    }
    leaveOldRdpFiles(root);
    const QString own = core::newPrivateFolder(root, u"open-"_s);
    const QString path = own.isEmpty() ? QString() : QDir(own).filePath(core::rdpFileName(machine.name));
    QSaveFile saved(path);
    if (path.isEmpty() || !saved.open(QIODevice::WriteOnly) || saved.write(file) != file.size() || !saved.commit()) {
        notices.tell(Notices::Kind::Failed, words("%1: Remote Desktop could not be opened.").arg(machine.name));
        return;
    }
    if (refused(core::changedBy(path), path) || refused(core::changedBy(own), own)) {
        return;
    }
    if (!m_opener || !m_opener(QUrl::fromLocalFile(path))) {
        notices.tell(Notices::Kind::Failed, words("%1: Remote Desktop could not be opened.").arg(machine.name));
    }
}

void MachineActions::openConsole(const QString& machine)
{
    const core::Machine* known = machineOf(machine);
    const Reached at = m_machines.reach(machine);
    // (From a large view, only the console of the machine in its picture: refusedAsNotShown.)
    if (known == nullptr || known->page.isEmpty() || !at || refusedAsNotShown(*known)) {
        return;
    }
    const auto status = m_machines.status().constFind(machine);
    // Straight in, signed in, only for whoever may act, and only where the machine hands out a pass
    // for it, of a place that lets anything be done to its machines (not a qKVM server that does not say it is 0.4.0
    // or later, 8-F2). Everybody else is sent to the console's door.
    if (!mayActAt(at.source) || !at.place->keptToLooking().isEmpty() || status == m_machines.status().constEnd() ||
        !status->opensSignedIn || !supportsOn(machine, u"console"_s)) {
        browseTo(*known, known->page);
        return;
    }
    if (m_entering) {
        return;
    }
    m_entering = true;
    m_enteringOf = at.source;
    const core::Machine whom = *known;
    const int notice = underWay(words("%1: %2…").arg(whom.name, words("Open console")), at.source);
    // (For the machine the menu or the large view showed: a server 0.4.0 hands no way into the console of another put
    // at its tile since, 409 machine_changed, and the wall is fetched again.)
    at.place->askConsole(
        at.machine, whom.target,
        [guard = QPointer<MachineActions>(this), source = at.source, turn = turnOf(at.source), whom,
         notice](const base::Result<QUrl>& way) {
            if (guard == nullptr || turn != guard->turnOf(source)) {
                return;
            }
            guard->m_entering = false;
            guard->over(notice);
            Notices& notices = *guard->m_view.notices();
            if (!way) {
                notices.tell(Notices::Kind::Failed,
                             words("%1: %2").arg(whom.name, QString::fromStdString(way.error().message)));
                return;
            }
            // The pass leads into this machine's console, at the address the machine is opened at,
            // and nowhere else: whatever the answer names, a browser is not sent elsewhere with it.
            if (!core::sameSite(way.value(), whom.page)) {
                notices.tell(Notices::Kind::Failed,
                             words("%1: the server named a console that is not this machine's. Nothing was opened.")
                                 .arg(whom.name));
                return;
            }
            // Nor where the wall shows another machine at its tile by the time the pass comes, or the machine
            // elsewhere, or not at all: the pass is of the one asked for, and no browser is sent with it (the outside
            // review of 0.2.1, 4.5: a move within the same signed-in wall changes no turn).
            if (guard->machineOf(whom.id) == nullptr || guard->elsewhere(whom)) {
                notices.tell(Notices::Kind::Failed,
                             words("%1: it is not the machine its console was asked for any more (another machine at "
                                   "its tile, or another address). Nothing was opened.")
                                 .arg(whom.name));
                return;
            }
            guard->browseTo(whom, way.value());
        });
}

void MachineActions::putInView(const core::Machine& machine, const QString& view)
{
    const Reached at = m_machines.reach(machine.id);
    if (!at || !mayActAt(at.source) || !core::isAmtView(view) || m_viewing) {
        return;
    }
    m_viewing = true;
    const int notice = underWay(words("%1: %2…").arg(machine.name, amtViewWord(view)), at.source);
    // (Sent with the PC its tile is at as the menu showed it: a server 0.4.0 changes nothing where it is another PC by
    // then, 409 machine_changed.)
    at.place->setView(at.machine, view, machine.target,
                      [guard = QPointer<MachineActions>(this), source = at.source, turn = turnOf(at.source),
                       key = machine.id, name = machine.name, notice](const base::Result<QString>& now) {
                          if (guard == nullptr) {
                              return;
                          }
                          guard->m_viewing = false;
                          if (turn != guard->turnOf(source)) {
                              return;
                          }
                          guard->over(notice);
                          Notices& notices = *guard->m_view.notices();
                          if (!now) {
                              // (The menu stays, as the page's box does.)
                              notices.tell(Notices::Kind::Failed,
                                           words("%1: %2").arg(name, QString::fromStdString(now.error().message)));
                              return;
                          }
                          // Said as the page's toast says it; the menu goes, and the tile follows at
                          // its next looks, which come sooner.
                          notices.tell(Notices::Kind::Done, words("%1: %2").arg(name, amtViewWord(now.value())));
                          if (guard->m_open == key) {
                              guard->close();
                          }
                          guard->m_machines.lookAgainSoon(key);
                      });
}

void MachineActions::openForm(const core::Machine& machine, const QString& kind)
{
    if (!supportsOn(machine.id, kind) || refusedAsNotShown(machine) || refusedAsUnknown(machine))
        return;
    const auto status = m_machines.status().constFind(machine.id);
    const std::optional<core::Status> seen =
        status == m_machines.status().constEnd() ? std::nullopt : std::optional<core::Status>(*status);
    // (Not opened where what is put into it could name no computer on the screen: it would not be sent, as the page
    // holds it, unnamed.)
    if (!core::aimed(core::Action::plain(kind), machine, seen ? &*seen : nullptr)) {
        m_view.notices()->tell(Notices::Kind::Failed, words("%1: %2").arg(machine.name, words(core::inputUnknownSaid)));
        return;
    }
    close();
    if (kind == "text"_L1 && m_control != nullptr) {
        m_control->pauseForText(machine.id, this);
    }
    m_formFor = machine;
    m_formOf = sourceOf(machine.id);
    m_formKind = kind;
    m_formSeen = seen;
    m_view.showForm({{u"kind"_s, kind}, {u"machine"_s, machine.name}, {u"problem"_s, QString()}});
}

void MachineActions::openTheLinks(const core::Machine& machine)
{
    close();
    m_formFor = machine;
    m_formOf = sourceOf(machine.id);
    m_formKind = u"openIn"_s;
    m_formSeen.reset();
    showTheLinks(machine, QString());
}

void MachineActions::showTheLinks(const core::Machine& machine, const QString& amiss)
{
    m_view.showForm({{u"kind"_s, u"openIn"_s},
                     {u"machine"_s, machine.name},
                     {u"problem"_s, amiss},
                     {u"meshCentral"_s, machine.openIn.meshCentral},
                     {u"rustDesk"_s, machine.openIn.rustDesk},
                     {u"rdp"_s, machine.openIn.rdp}});
}

void MachineActions::saveTheLinks(const core::OpenIn& typed)
{
    if (!m_formFor || m_formKind != "openIn"_L1) {
        return;
    }
    const core::Machine machine = *m_formFor;
    const Reached at = m_machines.reach(machine.id);
    if (!at || !mayActAt(at.source)) {
        return;
    }
    at.place->setOpenIn(
        at.machine, typed, machine.ownMark,
        [guard = QPointer<MachineActions>(this), machine](const base::Result<core::OpenIn>& kept) {
            if (guard == nullptr) {
                return;
            }
            // (Answered a turn later: the box may be gone by then, or be open for another.)
            const bool stillOpen =
                guard->m_formFor && guard->m_formKind == "openIn"_L1 && guard->m_formFor->id == machine.id;
            if (kept) {
                if (stillOpen) {
                    guard->closeForm();
                }
                guard->m_view.notices()->tell(Notices::Kind::Done, words("%1: Open in links saved").arg(machine.name));
                return;
            }
            const QString why = QString::fromStdString(kept.error().message);
            if (stillOpen) {
                guard->showTheLinks(machine, why);
            } else {
                guard->m_view.notices()->tell(Notices::Kind::Failed, words("%1: %2").arg(machine.name, why));
            }
        });
}

void MachineActions::openTheCode(const core::Machine& machine)
{
    close();
    m_formFor = machine;
    m_formOf = sourceOf(machine.id);
    m_formKind = u"code"_s;
    m_formSeen.reset();
    m_codeOut = 0;
    ++m_codeOpening;
    showTheCode(machine, QString());
}

void MachineActions::showTheCode(const core::Machine& machine, const QString& amiss)
{
    m_view.showForm({{u"kind"_s, u"code"_s},
                     {u"opening"_s, m_codeOpening},
                     {u"machine"_s, machine.name},
                     {u"problem"_s, amiss},
                     {u"own"_s, machine.own},
                     {u"sending"_s, m_codeOut != 0}});
}

void MachineActions::sendTheCode(const QString& code)
{
    if (!m_formFor || m_formKind != "code"_L1 || m_codeOut != 0) {
        return;
    }
    const core::Machine machine = *m_formFor;
    const Reached at = m_machines.reach(machine.id);
    if (!at || !mayActAt(at.source)) {
        return;
    }
    const quint64 sent = ++m_codesSent;
    m_codeOut = sent;
    showTheCode(machine, QString());
    // (Text of its own, which the place writes over: what is shared with the line it was typed in is written over by
    // nobody, wipeInPlace.)
    at.place->typeCode(at.machine, QString(code.constData(), code.size()), machine.target, machine.ownMark,
                       [guard = QPointer<MachineActions>(this), source = at.source, turn = turnOf(at.source), machine,
                        sent](const base::Result<void>& taken) {
                           if (guard != nullptr && turn == guard->turnOf(source)) {
                               guard->toldOfTheCode(machine, sent, taken);
                           }
                       });
}

void MachineActions::toldOfTheCode(const core::Machine& machine, quint64 sent, const base::Result<void>& taken)
{
    // (Answered in up to half a minute: the box may be gone by then, or be open for another, or anew for this one.)
    const bool stillOpen = m_formFor && m_formKind == "code"_L1 && m_codeOut == sent;
    if (stillOpen) {
        m_codeOut = 0;
    }
    // Its card says so at its next looks, which come sooner; so it does where this wall was told that it is not at all
    // as its card has it.
    m_machines.lookAgainSoon(machine.id);
    if (taken) {
        if (stillOpen) {
            closeForm();
        }
        m_view.notices()->tell(Notices::Kind::Done, words("%1 is signed in").arg(machine.name));
        return;
    }
    const std::string& code = taken.error().code;
    const QString why = QString::fromStdString(taken.error().message);
    // (The box is of a KVM that is not there any more, or asks for none, or whoever sits here may not type it any more:
    // there is nothing to type into it.)
    const bool ofNoUse = code == "not_offered" || code == "machine_changed" || code == "not_found" ||
                         code == "not_allowed" || code == "stopped" || code == core::notWhereItWas;
    if (!stillOpen || ofNoUse) {
        if (stillOpen) {
            closeForm();
        }
        m_view.notices()->tell(Notices::Kind::Failed, words("%1: %2").arg(machine.name, why));
        return;
    }
    showTheCode(machine, why);
    watchTheCode();
}

void MachineActions::watchTheCode()
{
    // (While one of this box's own is out, its answer says it.)
    if (!m_formFor || m_formKind != "code"_L1 || m_codeOut != 0) {
        return;
    }
    const core::Machine machine = *m_formFor;
    const auto status = m_machines.status().constFind(machine.id);
    // Signed in to: it answers, and shows its picture or that its computer is off. (Away, or in another trouble, it may
    // need the code still: the box stays, and says so where one is sent.)
    if (status == m_machines.status().constEnd() || (status->state != "online"_L1 && status->state != "no_signal"_L1)) {
        return;
    }
    closeForm();
    // (With no word of who typed the code: whoever sits here may have, in another box or window, or in this one, with
    // the answer lost on its way.)
    m_view.notices()->tell(Notices::Kind::Done, words("%1 is signed in").arg(machine.name));
}

void MachineActions::closeForm(bool continuing)
{
    if (!continuing && m_formKind == "text"_L1 && m_control != nullptr) {
        m_control->cancelTextOf(this, true);
    }
    m_formFor.reset();
    m_formOf.clear();
    m_formSeen.reset();
    m_formForSeveral.clear();
    m_formSeveralSeen.clear();
    m_formSeveralOf.clear();
    m_formKind.clear();
    m_codeOut = 0;
    m_view.showForm({});
}

void MachineActions::keepTheForm()
{
    if (m_formKind == "code"_L1) {
        watchTheCode();
        return;
    }
    const auto amiss = [this](const core::Machine& asOpened, const core::Status* seen) {
        const std::optional<core::Action> aim = core::aimed(core::Action::plain(m_formKind), asOpened, seen);
        const core::Machine* now = machineOf(asOpened.id);
        const auto status = m_machines.status().constFind(asOpened.id);
        return aim && now != nullptr &&
               core::aimedAmiss(*aim, *now, status == m_machines.status().constEnd() ? nullptr : &*status);
    };
    const bool one = m_formFor && amiss(*m_formFor, m_formSeen ? &*m_formSeen : nullptr);
    const bool ofSeveral = std::ranges::any_of(m_formForSeveral, [&](const core::Machine& machine) {
        const auto seen = m_formSeveralSeen.constFind(machine.id);
        return amiss(machine, seen == m_formSeveralSeen.constEnd() ? nullptr : &*seen);
    });
    if (one || ofSeveral) {
        closeForm();
    }
}

bool MachineActions::elsewhere(const core::Machine& asOpened) const
{
    return movedOn(asOpened.id, asOpened.target) || movedAway(asOpened.id, whereOf(asOpened));
}

bool MachineActions::movedAway(const QString& key, const QString& openedWhere) const
{
    // (Of a wall that names no machine at its tiles as of one that does: this PC's own, whose KVM an edit put at
    // another address, or a server before 0.4.0. Held so as the media box has been since the wave-1 review's
    // finding 7.)
    const core::Machine* now = machineOf(key);
    return now != nullptr && whereOf(*now) != openedWhere;
}

bool MachineActions::movedOn(const QString& key, const QString& openedWith) const
{
    // (Every mark in a shape this program does not know is the one word core::unknownMark: two of them are never taken
    // for one machine, the fresh review of the round's fixes, L6. What was opened for such a machine goes at every
    // wall.)
    const core::Machine* now = machineOf(key);
    return now != nullptr && (now->target != openedWith || openedWith == QLatin1StringView(core::unknownMark));
}

void MachineActions::openMedia(const QString& machine)
{
    // (A copy: what names it may be the open menu's, which close() empties before it is used.)
    const QString key = machine; // NOLINT(performance-unnecessary-copy-initialization): see above
    const core::Machine* known = machineOf(key);
    const Reached at = m_machines.reach(key);
    core::MediaPlace* place = at ? mediaOf(at.source) : nullptr;
    // (Nor for a machine its wall names in a shape this program does not know: no list of it is asked, ServerClient.)
    if (known == nullptr || place == nullptr || !mayActAt(at.source) || refusedAsUnknown(*known)) {
        return;
    }
    const QString name = known->name;
    m_mediaWhere = whereOf(*known);
    // (0.4.0) And the machine its tile is at as it opens, which every list it asks names (the page's mediaDialog).
    m_mediaTarget = known->target;
    // Of this PC's own KVM, what its wall knows it by as the box opens (Machine::ownMark), which every list it asks
    // names: its wall lists only that KVM, and the box binds itself to nothing else, also where the card was edited
    // before this window heard of it (the outside review of 0.2.1, 4.2: the box bound itself to whatever its first list
    // was of, and a mount went to the KVM the card was edited to).
    const QString listedFor = known->own ? known->ownMark : m_mediaTarget;
    close();
    m_view.media()->open(place, at.machine, listedFor, name, key, &m_underWay, m_machines.actionKey(key), at.source);
}

QString MachineActions::whereOf(const core::Machine& machine)
{
    // (And of this PC's own KVM what its wall knows it by: an edit at the same address that pins another certificate,
    // or signs in as another user, is another KVM to what was opened for it, as the web's target_of has it. The outside
    // review of 0.2.1.)
    return machine.host + u'\n' + machine.page.toString(QUrl::FullyEncoded) + u'\n' + machine.ownMark;
}

QString MachineActions::markOf(const core::Machine& machine)
{
    return machine.target + u'\n' + whereOf(machine);
}

core::MediaPlace* MachineActions::mediaOf(const QString& source) const
{
    return m_mediaOf && mayActAt(source) ? m_mediaOf(source) : nullptr;
}

void MachineActions::keepTheMediaBox()
{
    MediaView& media = *m_view.media();
    if (!media.opened()) {
        return;
    }
    // Of a source whose media whoever sits here may have no longer, or of another place by now: it goes.
    const core::MediaPlace* place = mediaOf(media.source());
    const Reached at = m_machines.reach(media.key());
    if (place == nullptr || place != media.place() || !at || at.source != media.source()) {
        media.letGo();
    }
}

void MachineActions::followTheWall()
{
    // The media box is of a machine on the wall, by the name it is called now: one that left takes it with it. (What
    // was sent from it goes on, and is told in the corner: the server holds to the machine it was sent to.)
    if (MediaView& media = *m_view.media(); media.opened()) {
        if (const core::Machine* machine = machineOf(media.key()); machine == nullptr) {
            media.close();
        } else if (whereOf(*machine) != m_mediaWhere) {
            // At another address now (finding 7 of the wave-1 review): nothing of the box goes there.
            media.movedElsewhere();
        } else if (movedOn(media.key(), m_mediaTarget)) {
            // At another machine now (0.4.0: the wall names another at its tile), as the page closes its box then
            // (watchPicks), and with it a question the box asked: nothing of the box goes there.
            media.atAnotherMachine();
        } else {
            media.rename(machine->name);
            keepTheMediaBox();
        }
    }
    // A menu opened for the machine a tile was at, or for several, where the wall names another machine at that tile
    // now (an admin pointed it elsewhere: a server 0.4.0 names the machine it is at): it goes with what it asked, as
    // the page closes it (watchPicks).
    if (!m_open.isEmpty() && movedOn(m_open, m_openTarget)) {
        close();
    }
    if (!m_several.isEmpty() && std::ranges::any_of(m_several, [this](const QString& key) {
            return movedOn(key, m_severalTargets.value(key));
        })) {
        close();
    }
    // And where the wall shows its machine, or one of them, at another address than as it opened (movedAway).
    if (!m_open.isEmpty() && movedAway(m_open, m_openWhere)) {
        close();
    }
    if (!m_several.isEmpty() && std::ranges::any_of(m_several, [this](const QString& key) {
            return movedAway(key, m_severalWhere.value(key));
        })) {
        close();
    }
    // A question asked of the machine a tile was at, where the wall names another there now: it goes, as a no does.
    if (m_asked && elsewhere(m_asked->machine)) {
        const Asked asked = *std::exchange(m_asked, std::nullopt);
        m_view.showQuestion({});
        if (asked.ask.action.kind == "text"_L1 && m_control != nullptr) {
            m_control->cancelTextOf(this, true);
        }
        if (asked.fromMenu) {
            holdStill(false);
        }
    }
    if (m_askedOfSeveral && std::ranges::any_of(m_askedOfSeveral->targets,
                                                [this](const core::Machine& machine) { return elsewhere(machine); })) {
        m_askedOfSeveral.reset();
        m_view.showQuestion({});
        holdStill(false);
    }
    // A machine that left the wall takes the box that was open for it with it; and where the box
    // was for several, they are the several they were, or the box goes. So does a box opened for the
    // machine a tile was at, where the wall names another there now.
    const bool oneLeft = m_formFor && (machineOf(m_formFor->id) == nullptr || elsewhere(*m_formFor));
    const bool ofSeveralLeft = std::ranges::any_of(m_formForSeveral, [this](const core::Machine& machine) {
        return machineOf(machine.id) == nullptr || elsewhere(machine);
    });
    if (oneLeft || ofSeveralLeft) {
        closeForm();
    }
}

bool MachineActions::keysOfTheView(const QString& key, const QString& which, const QList<int>& chord)
{
    const core::Machine* machine = machineOf(key);
    if (machine == nullptr) {
        return false;
    }
    // Held first, whichever way they then go (as an action, or over the large view's own line where its machine takes
    // no keys as one): to the machine in the large view's picture, and to a computer on its screen that its keys can
    // name, as the large view offers them (WallTile::keysUnnamed). Refused here, they are not asked about at all (the
    // outside review of 0.2.1, 4.4: the way over the line was taken before either was looked at).
    if (refusedAsNotShown(*machine)) {
        return true;
    }
    // Named in the question for the computer on screen as it is now, which is what goes (perform).
    const auto status = m_machines.status().constFind(key);
    const core::Status* now = status == m_machines.status().constEnd() ? nullptr : &*status;
    if (!core::aimed(core::Action::plain(u"keys"_s), *machine, now)) {
        m_machines.lookAgainSoon(key);
        m_view.notices()->tell(Notices::Kind::Failed,
                               words("%1: %2").arg(machine->name, words(core::inputUnknownSaid)));
        return true;
    }
    if (!supportsOn(key, u"keys"_s)) {
        return false;
    }
    // Of a server 0.4.0's machine, and of a KVM of this PC's own wall that runs kvmd (whose driver holds its keys to
    // the computer on screen, or to its switch's word that it has none, asked right before them: KvmdDevice::act; the
    // outside review of 0.2.1): as an action, as the page's sentAsAnAction sends them for every machine that takes
    // keys as one. Of any other, the large view's own, over its line.
    const bool ownKvmd = machine->own && machine->kind == "kvmd"_L1;
    if (machine->target.isEmpty() && !ownKvmd) {
        return false;
    }
    const std::optional<core::Action> aim = core::aimed(core::Action::plain(u"keys"_s), *machine, now);
    const std::optional<Ask> ask =
        askOfTheView(namedFor(machine->name, now, aim ? aim->input : std::nullopt), which, chord);
    // (Nor over the live line where the keys have no name here: they would go to whichever computer is on screen.)
    if (!ask) {
        m_view.notices()->tell(
            Notices::Kind::Failed,
            words("%1: these keys cannot be sent as an action. Nothing was sent.").arg(machine->name));
        return true;
    }
    const core::Machine whom = *machine;
    perform(whom, *ask, false, std::nullopt);
    return true;
}

QString MachineActions::formIsFor() const
{
    return m_formFor ? m_formFor->name : severalKvms(m_formForSeveral.size());
}

QString MachineActions::formAsks() const
{
    if (!m_formFor) {
        return formIsFor();
    }
    const core::Status* seen = m_formSeen ? &*m_formSeen : nullptr;
    const std::optional<core::Action> aim = core::aimed(core::Action::plain(m_formKind), *m_formFor, seen);
    return namedFor(m_formFor->name, seen, aim ? aim->input : std::nullopt);
}

void MachineActions::sendKeys(const QString& keys)
{
    if ((m_formFor || !m_formForSeveral.isEmpty()) && m_formKind == "keys"_L1) {
        fromTheForm(askToPress(formAsks(), keys), core::kvmd::namesThePowerKey(keys)
                                                      ? words(core::kvmd::powerKeyRefused)
                                                      : words("Choose at least one key."));
    }
}

void MachineActions::typeText(const QString& text, bool enter)
{
    if ((m_formFor || !m_formForSeveral.isEmpty()) && m_formKind == "text"_L1) {
        fromTheForm(askToType(formAsks(), text, enter),
                    text.isEmpty() ? words("Enter the text to type.")
                                   : words("Use at most 2,000 characters, including Enter afterwards, and complete "
                                           "Unicode characters. Nothing was sent."));
    }
}

void MachineActions::fromTheForm(const std::optional<Ask>& ask, const QString& amiss)
{
    if (!ask) {
        m_view.showForm({{u"kind"_s, m_formKind}, {u"machine"_s, formIsFor()}, {u"problem"_s, amiss}});
        return;
    }
    // (Aimed as the box was opened, for the machine and the computer on its screen then.)
    if (m_formFor) {
        const core::Machine machine = *m_formFor;
        const std::optional<core::Status> seen = m_formSeen;
        closeForm(true);
        performAsSeen(machine, *ask, false, std::nullopt, seen ? &*seen : nullptr);
        return;
    }
    // One run at a time: said before anything is asked about, as where a row is chosen for several
    // (chooseForSeveral). The box stays as it was, with what was typed in it, to be sent once the
    // run that goes on is over.
    if (refusedWhileARunGoes()) {
        return;
    }
    const QList<core::Machine> targets = m_formForSeveral;
    const QHash<QString, core::Status> seen = m_formSeveralSeen;
    closeForm();
    askOfSeveral(targets, *ask, std::nullopt, &seen);
}

// --- several machines ----------------------------------------------------------------------------------

void MachineActions::openPicked()
{
    // Of those that are picked, none whose source lets nobody act. (One that reaches nothing is
    // kept: what is done to it is refused as to one that is not on the wall.)
    // Nor one its wall names in a shape this program does not know, which nothing is sent to: said, and left out
    // here, where the several are taken, so that every word of their menu, their questions and their boxes counts the
    // machines that remain (the fresh review of the second fix round, L2).
    QStringList picked;
    for (const QString& key : m_wall.pickedMachines()) {
        const core::Machine* machine = machineOf(key);
        if (machine != nullptr && refusedAsUnknown(*machine)) {
            continue;
        }
        if (const Reached at = m_machines.reach(key); !at || mayActAt(at.source)) {
            picked.append(key);
        }
    }
    if (!anyMayAct() || picked.isEmpty()) {
        return;
    }
    // One machine alone has its own menu, with all that is its own.
    if (picked.size() == 1) {
        open(picked.constFirst());
        return;
    }
    close();
    m_several = picked;
    // (Of the machines their tiles are at now: fillForSeveral.)
    for (const QString& key : picked) {
        if (const core::Machine* machine = machineOf(key); machine != nullptr) {
            m_severalTargets.insert(key, machine->target);
            m_severalWhere.insert(key, whereOf(*machine));
        }
    }
    // Their saved actions are asked of the place they are of, where every one of them that is on
    // the wall is of one source; of more than one, none is offered.
    Reached first;
    bool ofOne = true;
    for (const QString& key : picked) {
        const Reached at = m_machines.reach(key);
        if (!at) {
            continue;
        }
        m_severalOf.insert(at.source);
        if (!first) {
            first = at;
        } else if (at.source != first.source) {
            ofOne = false;
        }
    }
    if (first && ofOne) {
        m_menuSavedOf = first.source;
    }
    fill();
    if (m_menuSavedOf) {
        askForSaved(*first.place, *m_menuSavedOf);
    }
}

QList<core::Machine> MachineActions::severalThere() const
{
    QList<core::Machine> there;
    for (const core::Machine& machine : m_machines.machines()) {
        if (m_several.contains(machine.id)) {
            there.append(machine);
        }
    }
    return there;
}

QSet<QString> MachineActions::sourcesOf(const QList<core::Machine>& machines) const
{
    QSet<QString> sources;
    for (const core::Machine& machine : machines) {
        if (const Reached at = m_machines.reach(machine.id)) {
            sources.insert(at.source);
        }
    }
    return sources;
}

void MachineActions::fillForSeveral()
{
    const QList<core::Machine> there = severalThere();
    // Machines have left the wall since: what is left is no longer several. (One whose tile is at
    // another machine now than as the menu opened took the menu with it as the wall came:
    // followTheWall.)
    if (there.size() < 2) {
        close();
        return;
    }
    QList<MenuOf> of;
    const QList<core::SavedAction> saved = savedOfTheMenu();
    for (const core::Machine& machine : there) {
        MenuOf one;
        one.machine = machine;
        if (const auto status = m_machines.status().constFind(machine.id); status != m_machines.status().constEnd()) {
            one.status = *status;
        }
        one.saved = saved;
        // Of more than one source: no saved action is any of theirs, and the menu has no place
        // for them. (How that is said is the screens' round's to word.)
        one.savedLeftOut = !m_menuSavedOf.has_value();
        if (const Reached at = m_machines.reach(machine.id)) {
            one.keptToLooking = at.place->keptToLooking();
        }
        of.append(one);
    }
    m_menu = menuForSeveral(of);
    m_view.showMenu(shown(m_menu));
}

void MachineActions::chooseForSeveral(const QString& row)
{
    if (m_view.busy()) {
        return;
    }
    const MenuRow* chosen = m_menu.row(row);
    const QList<core::Machine> targets = severalThere();
    if (chosen == nullptr || !chosen->enabled || targets.size() < 2) {
        return;
    }
    // One run at a time. Said before anything is asked about, or put into a box, for what would
    // not be begun: the run whose box was closed is waiting for the answers that are still out.
    if (refusedWhileARunGoes()) {
        return;
    }
    if (!chosen->ask) {
        if (chosen->id == "sendKeys"_L1 || chosen->id == "typeText"_L1) {
            const QString kind = chosen->id == "sendKeys"_L1 ? u"keys"_s : u"text"_s;
            close();
            m_formForSeveral = targets;
            // (Each as it is now, which is what its question will name and what goes to it: fromTheForm.)
            for (const core::Machine& machine : targets) {
                if (const auto status = m_machines.status().constFind(machine.id);
                    status != m_machines.status().constEnd()) {
                    m_formSeveralSeen.insert(machine.id, *status);
                }
            }
            m_formSeveralOf = sourcesOf(targets);
            m_formKind = kind;
            m_view.showForm({{u"kind"_s, kind}, {u"machine"_s, formIsFor()}, {u"problem"_s, QString()}});
        }
        return;
    }
    const Ask ask = *chosen->ask;
    const std::optional<QString> savedOf = m_menuSavedOf;
    askOfSeveral(targets, ask, savedOf);
}

void MachineActions::askOfSeveral(const QList<core::Machine>& targets, const Ask& ask,
                                  const std::optional<QString>& savedOf, const QHash<QString, core::Status>* seen)
{
    // (None of them is one its wall names in a shape this program does not know: those were left out where the several
    // were taken, openPicked, and one named so since took its menu or box with it as the wall came, followTheWall.)
    if (!anyMayAct() || targets.isEmpty()) {
        return;
    }
    // Whatever it is: done to several at once, it is asked about first, and they are named. How each is as the question
    // is shown, or as the box it comes from was opened, is what is sent to it (core::aimed), as the page takes its
    // picks; keys and text name the port they go to, where they are held to one (namedFor).
    m_askedOfSeveral = AskedOfSeveral{targets, ask, sourcesOf(targets), savedOf, {}};
    if (!m_several.isEmpty()) {
        holdStill(true);
    }
    QList<Target> listed;
    for (const core::Machine& machine : targets) {
        const auto status = m_machines.status().constFind(machine.id);
        const core::Status* now = status == m_machines.status().constEnd() ? nullptr : &*status;
        const auto then =
            seen != nullptr ? seen->constFind(machine.id) : QHash<QString, core::Status>::const_iterator();
        const core::Status* aimedBy = seen == nullptr ? now : then == seen->constEnd() ? nullptr : &*then;
        if (aimedBy != nullptr) {
            m_askedOfSeveral->seen.insert(machine.id, *aimedBy);
        }
        const std::optional<core::Action> aim = core::aimed(ask.action, machine, aimedBy);
        const WallTile card = cardFor(machine, now, 0, false);
        listed.append(Target{namedFor(machine.name, aimedBy, aim ? aim->input : std::nullopt), machine.host,
                             card.tone.isEmpty() ? card.state : card.tone, card.label});
    }
    m_view.showQuestion(shown(ask, listed));
}

void MachineActions::answerOfSeveral(bool yes, int paceSeconds, bool ticked)
{
    const AskedOfSeveral asked = *m_askedOfSeveral;
    m_askedOfSeveral.reset();
    m_view.showQuestion({});
    holdStill(false);
    // What can lose somebody's work on several machines at once takes a tick as well as a yes.
    if (!yes || ((asked.ask.danger || asked.ask.tick) && !ticked)) {
        return;
    }
    // (Machines may have left the wall while the question stood.)
    QList<core::Machine> targets;
    for (const core::Machine& machine : asked.targets) {
        if (machineOf(machine.id) != nullptr) {
            targets.append(machine);
        }
    }
    if (targets.isEmpty()) {
        return;
    }
    // One run at a time, here too: a question that stood while a run was sent once more begins
    // nothing. (A box for several that is sent while one goes is refused before it asks anything:
    // fromTheForm.) Where each machine of the run that goes on is sent, and whose word its answers
    // are, stays that run's.
    if (refusedWhileARunGoes()) {
        return;
    }
    // The menu goes, and how it goes is shown in its place, as on the page.
    close();
    // What ties this run's entries together in the server's activity log: when, and a few letters
    // of chance.
    const QString batch = QString::number(QDateTime::currentMSecsSinceEpoch(), 36) + u'-' +
                          QString::number(QRandomGenerator::global()->bounded(36 * 36 * 36 * 36 * 36), 36);
    m_runShown = true;
    // (Each of them is on the wall: what its key reaches is where the run sends to it, now and
    // when it is sent once more.)
    m_runAt.clear();
    for (const core::Machine& machine : targets) {
        m_runAt.insert(machine.id, m_machines.reach(machine.id));
    }
    m_runSavedOf = asked.savedOf;
    m_runSeen = asked.seen;
    m_bulk.start(targets, asked.ask, paceSeconds < 0 ? std::nullopt : std::optional<int>(std::min(paceSeconds, 3600)),
                 batch);
}

bool MachineActions::refusedWhileARunGoes()
{
    if (!m_bulk.isRunning()) {
        return false;
    }
    m_view.notices()->tell(
        Notices::Kind::Info,
        words("\"%1\" is still being done to several machines. Wait for it to finish.").arg(m_bulk.title()));
    return true;
}

BulkRun::Ways MachineActions::waysOfARun()
{
    BulkRun::Ways ways;
    ways.underWay = [this](const QString& machine) { return m_underWay.value(m_machines.actionKey(machine)); };
    ways.began = [this](const QString& machine, const QString& title) {
        began(machine, title, m_runAt.value(machine).source);
    };
    ways.ended = [this](const QString& machine) { ended(machine); };
    ways.send = [this](const core::Machine& machine, const core::Action& action,
                       std::function<void(base::Result<core::Done>)> told) {
        const Reached at = m_runAt.value(machine.id);
        if (!at) {
            // (Not so: every machine of a run is noted where the run begins. Refused, and so not
            // done, rather than left out of the run's count for ever.)
            told(base::Error{"not_found", words("Not on the wall any more.").toStdString()});
            return;
        }
        // A saved action is its source's: what has its id elsewhere is another action, and is not
        // run on a machine of another source, whatever the menu offered.
        if (!action.savedId.isEmpty() && (!m_runSavedOf || *m_runSavedOf != at.source)) {
            told(base::Error{"another_place", words("Not sent: this saved action is another place's.").toStdString()});
            return;
        }
        if (!mayActAt(at.source) || !supportsOn(machine.id, abilityFor(action))) {
            told(base::Error{"not_supported", "This machine no longer allows that action. Nothing was sent."});
            return;
        }
        // Held to the machine its question named across its wait for its turn: where the wall shows it elsewhere by
        // then (another address, as an edit of this PC's own KVM puts it; another machine at its tile), it is not sent,
        // of a wall that names no machine as of one that does. (Not offered again: core::notAsSeen.)
        if (elsewhere(machine)) {
            told(base::Error{core::notWhereItWas, words(core::notWhereItWasSaid).toStdString()});
            return;
        }
        // Nor keys or a text where something pressed from here may still be down on that machine, heard in whichever
        // window and however it was left since, as one machine's are held (MachineControl::textAfterRelease): what goes
        // could land beside it, a Delete as Ctrl+Delete (the outside review of 0.2.1, 4.12).
        if ((action.kind == "text"_L1 || action.kind == "keys"_L1 || action.kind == "custom"_L1) &&
            m_control != nullptr && m_control->mayBeDownOn(machine.id, markOf(machine))) {
            told(base::Error{"desktop:may_be_down", "Something that was pressed may still be down on this machine; "
                                                    "nothing was sent. Take keyboard and mouse again, and press and "
                                                    "let go of it."});
            return;
        }
        // With what its question was shown for (the machine as the question named it, and how it was then), however
        // long it waited its turn; keys and text that could name no computer on its screen then, or would name another
        // now, go nowhere, as the page's run holds them (unnamed). (Not offered again: core::notAsSeen.)
        const auto seen = m_runSeen.constFind(machine.id);
        const std::optional<core::Action> aim =
            core::aimed(action, machine, seen == m_runSeen.constEnd() ? nullptr : &*seen);
        const core::Machine* now = machineOf(machine.id);
        const auto status = m_machines.status().constFind(machine.id);
        if (!aim || (now != nullptr &&
                     core::aimedAmiss(*aim, *now, status == m_machines.status().constEnd() ? nullptr : &*status))) {
            m_machines.lookAgainSoon(machine.id);
            told(base::Error{core::inputUnknown, words(core::inputUnknownSaid).toStdString()});
            return;
        }
        at.place->act(at.machine, *aim,
                      [guard = QPointer<MachineActions>(this), source = at.source, turn = turnOf(at.source),
                       key = machine.id, told = std::move(told)](const base::Result<core::Done>& answer) {
                          // (An answer that comes after its source's wall was left is nobody's.)
                          if (guard != nullptr && turn == guard->turnOf(source)) {
                              // (Refused for the computer on its screen: how it is, asked again, as the page's run.)
                              if (!answer && answer.error().code == "input_changed") {
                                  guard->m_machines.lookAgainSoon(key);
                              }
                              told(answer);
                          }
                      });
    };
    // The word of the place the machine was sent to, which is what its key reached when the run
    // began. (An answer reaches the run only in the turn of its source it was sent in, and another
    // place is another source: so that is the place that was asked.)
    ways.mayHaveBeenDone = [this](const core::Machine& machine, const base::Error& error) {
        const Reached at = m_runAt.value(machine.id);
        return at && at.place->mayHaveBeenDone(at.machine, error);
    };
    ways.done = [this](const core::Machine& machine, const Ask& ask) {
        m_machines.lookAgainSoon(machine.id);
        if (ask.action.kind == "reboot"_L1) {
            emit restarted(machine.id);
        }
    };
    return ways;
}

void MachineActions::showRun()
{
    if (m_runShown) {
        m_view.showRun(m_bulk.shown());
    }
}

void MachineActions::runFinished()
{
    // Its box was closed while it ran: how it ended is said where it can still be seen. And with
    // the box, what it would have offered to send once more is gone.
    if (!m_runShown) {
        m_view.notices()->tell(m_bulk.allDone() ? Notices::Kind::Done : Notices::Kind::Failed,
                               words("%1: %2").arg(m_bulk.title(), m_bulk.told()));
        m_bulk.forget();
        m_runAt.clear();
        m_runSavedOf.reset();
        m_runSeen.clear();
    }
}

void MachineActions::closeRun()
{
    m_runShown = false;
    m_view.showRun({});
    if (m_bulk.isRunning()) {
        // Closing it while it runs is the fastest way to say "stop": nothing more is sent, and how
        // it ended is said in the corner, at once or when what is on its way was answered.
        m_bulk.stop();
    } else {
        m_bulk.forget();
        m_runAt.clear();
        m_runSavedOf.reset();
        m_runSeen.clear();
    }
}

bool MachineActions::isFree(const core::Machine& machine)
{
    const auto out = m_underWay.constFind(m_machines.actionKey(machine.id));
    if (out == m_underWay.constEnd()) {
        return true;
    }
    m_view.notices()->tell(Notices::Kind::Info,
                           words("%1: \"%2\" is still under way. Wait for its answer.").arg(machine.name, *out));
    return false;
}

void MachineActions::perform(const core::Machine& machine, const Ask& ask, bool fromMenu,
                             const std::optional<QString>& savedOf)
{
    const auto status = m_machines.status().constFind(machine.id);
    performAsSeen(machine, ask, fromMenu, savedOf, status == m_machines.status().constEnd() ? nullptr : &*status);
}

bool MachineActions::refusedAsNotShown(const core::Machine& machine)
{
    // For the machine in the large view's picture, and no other: where the wall names another at its tile by now than
    // the one its view was opened for (LivePicture::shownFor), nothing is asked or sent, however short the while (the
    // fresh reviews of the round's fixes, L1 of each; stricter than the page, which takes the tile as it is then). A
    // key has a mark there only while it is shown large in this window, where its card on the wall cannot be reached.
    // And held to where it was then (whereOf), which a wall that names no machine at its tiles changes alone: an edit
    // of this PC's own KVM to another address, user or certificate, or another place a server says its KVM is at (the
    // outside review of 0.2.1, 4.2: compared by `target` alone, empty for this PC's own, a large view left open in
    // another window sent its keys and opened its menu for the KVM the card was edited to). Once its view saw either
    // change, it holds to nothing until it is opened again (ShownAs::lost).
    const std::optional<ShownAs> shown = m_shownFor ? m_shownFor(machine.id) : std::nullopt;
    if (!shown || *shown == ShownAs{machine.target, whereOf(machine)}) {
        return false;
    }
    m_view.notices()->tell(Notices::Kind::Failed,
                           shown->target != machine.target
                               ? words("%1: the machine at its tile is not named as it was when its large view was "
                                       "opened. Nothing was sent: close its large view and open it again.")
                                     .arg(machine.name)
                               : words("%1: it is not the machine its large view was opened for (its address, or the "
                                       "KVM it is, changed since). Nothing was sent: close its large view and open it "
                                       "again.")
                                     .arg(machine.name));
    return true;
}

bool MachineActions::refusedAsPowerChanged(const core::Machine& machine, const core::Action& action,
                                           const core::Status& now)
{
    if (action.kind != "bios_setup"_L1) {
        return false;
    }
    // A start into BIOS setup is a restart where the machine runs and a switch-on where it is off: it goes only where
    // its power is as the question said it was (Action::askedOn), as its place says it now, asked anew on the Yes
    // (askPowerAnew), a power not known taken for neither: a question is only offered where the power is known, so
    // none that is not known by the Yes is the one that was asked. One switched on since a question that said "Switch
    // on into setup" is not restarted, and nothing is sent; asked again, the question says what is done now (the
    // outside review of 0.2.1, 4.1; and asked anew of a server, from the server's own look, which may be up to 4
    // seconds old, and not as the wall last heard it some seconds before: the review of the 0.2.1 round, L1). (Where
    // nothing says what it was asked in, nothing goes: every question for it says.) A server's own driver decides by
    // its own read of the power, a moment after this one, which this program cannot hold to; this PC's own server's
    // driver is held to it again right before it sends anything (RedfishDevice).
    const std::optional<bool> power = now.powerIsKnown ? now.power : std::nullopt;
    if (power && action.askedOn == power) {
        return false;
    }
    m_view.notices()->tell(Notices::Kind::Failed,
                           !action.askedOn ? words("%1: \"%2\" was not asked with its power, and was not sent.")
                                                 .arg(machine.name, words("Start into BIOS setup"))
                           : !power ? (*action.askedOn
                                           ? words("%1: its power is not known now, and it was on when you were asked "
                                                   "to restart it into its BIOS setup. Nothing was sent: ask again.")
                                           : words("%1: its power is not known now, and it was off when you were asked "
                                                   "to switch it on into its BIOS setup. Nothing was sent: ask again."))
                                          .arg(machine.name)
                           : *power ? words("%1: it is on now, and it was off when you were asked to switch it on into "
                                            "its BIOS setup. Nothing was sent: ask again.")
                                          .arg(machine.name)
                                    : words("%1: it is off now, and it was on when you were asked to restart it into "
                                            "its BIOS setup. Nothing was sent: ask again.")
                                          .arg(machine.name));
    return true;
}

void MachineActions::askPowerAnew(const core::Machine& machine, const Ask& ask, bool fromMenu,
                                  const std::optional<QString>& savedOf, const Reached& at)
{
    // (The menu holds still meanwhile, as it does while its question stands.) What a qKVM server answers is its own
    // look of the machine, cached up to 4 seconds (the web's STATUS_TTL): a server switched on within those seconds
    // before the Yes is still restarted. The window is that short and is not closed here: closing it needs the power
    // the question saw to go to the server with the start (an `asked_on` that web 0.4.0's API does not have; the
    // review of the 0.2.1 round, L1). On this PC's own wall the place's own look is what is asked.
    at.place->askStatus([guard = QPointer<MachineActions>(this), turn = turnOf(at.source), machine, ask, fromMenu,
                         savedOf, at](const base::Result<QHash<QString, core::Status>>& answer) {
        // (Leaving its source's wall took the question's menu and all with it.)
        if (guard == nullptr || turn != guard->turnOf(at.source)) {
            return;
        }
        const Reached now = guard->m_machines.reach(machine.id);
        const bool same = now.place == at.place && now.machine == at.machine && now.source == at.source;
        if (!answer || !same) {
            if (fromMenu) {
                guard->holdStill(false);
            }
            guard->m_view.notices()->tell(
                Notices::Kind::Failed,
                !same ? words("%1: %2").arg(machine.name, words(core::notWhereItWasSaid))
                      : words("%1: its power could not be read anew, and nothing was sent: ask again. (%2)")
                            .arg(machine.name, QString::fromStdString(answer.error().message)));
            return;
        }
        // (A row it does not give: its power not known.)
        const core::Status row = answer.value().value(at.machine);
        guard->send(machine, ask, fromMenu, savedOf, &row);
    });
}

bool MachineActions::refusedAsUnknown(const core::Machine& machine)
{
    if (machine.target != QLatin1StringView(core::unknownMark)) {
        return false;
    }
    m_view.notices()->tell(Notices::Kind::Failed, words("%1: %2").arg(machine.name, words(core::unknownMarkSaid)));
    return true;
}

void MachineActions::performAsSeen(const core::Machine& machine, const Ask& ask, bool fromMenu,
                                   const std::optional<QString>& savedOf, const core::Status* seen)
{
    // Said before asking "are you sure" about something that will not be sent.
    const QString source = sourceOf(machine.id);
    if (!mayActAt(source) || !supportsOn(machine.id, abilityFor(ask.action)) || !isFree(machine)) {
        if (ask.action.kind == "text"_L1 && m_control != nullptr) {
            m_control->cancelTextOf(this, mayActAt(source));
        }
        return;
    }
    // Nor of a machine its wall names in a shape this program does not know, which nothing is sent to (ServerClient);
    // nor from a large view to another machine than its picture's: said before any question, and before keyboard and
    // mouse are given back for it.
    if (refusedAsNotShown(machine) || refusedAsUnknown(machine)) {
        if (ask.action.kind == "text"_L1 && m_control != nullptr) {
            m_control->cancelTextOf(this, true);
        }
        return;
    }
    // What goes is taken now, as the question is shown (or, where none is asked, as the row is chosen), of the machine
    // as the wall shows it: the machine its tile is at, and of keys and text the computer on screen (core::aimed; a
    // server 0.4.0 sends nothing where that is so no longer); or, from a box, of the machine as the box was opened.
    // Keys and text where which computer would take them cannot be said are not sent, nor asked about, as the page
    // holds them (unnamed).
    const std::optional<core::Action> aim = core::aimed(ask.action, machine, seen);
    if (!aim) {
        if (ask.action.kind == "text"_L1 && m_control != nullptr) {
            m_control->cancelTextOf(this, true);
        }
        m_view.notices()->tell(Notices::Kind::Failed, words("%1: %2").arg(machine.name, words(core::inputUnknownSaid)));
        return;
    }
    Ask question = ask;
    question.action = *aim;
    if (!ask.confirm) {
        send(machine, question, fromMenu, savedOf);
        return;
    }
    if (ask.action.kind == "text"_L1 && m_control != nullptr && m_control->textHoldsControl()) {
        question.warning = words("Control is briefly released to type this text, then requested again. Another "
                                 "session holding control will still block this action.");
    }
    m_asked = Asked{machine, question, fromMenu, source, savedOf};
    if (fromMenu) {
        holdStill(true);
    }
    m_view.showQuestion(shown(question));
}

void MachineActions::answer(bool yes, int paceSeconds, bool ticked)
{
    if (m_askedOfSeveral) {
        answerOfSeveral(yes, paceSeconds, ticked);
        return;
    }
    if (!m_asked) {
        return;
    }
    const Asked asked = *m_asked;
    m_asked.reset();
    m_view.showQuestion({});
    // (The machine may have left the wall while the question stood.)
    if (yes && machineOf(asked.machine.id) != nullptr) {
        send(asked.machine, asked.ask, asked.fromMenu, asked.savedOf);
    } else {
        if (asked.ask.action.kind == "text"_L1 && m_control != nullptr) {
            m_control->cancelTextOf(this, true);
        }
        if (asked.fromMenu) {
            holdStill(false);
        }
    }
}

void MachineActions::answerNo()
{
    // A no that sends something (a card's No: Ask::noAction), said by its button; any other no, as ever.
    if (!m_asked || !m_asked->ask.noAction || m_askedOfSeveral) {
        answer(false, -1, false);
        return;
    }
    const Asked asked = *m_asked;
    m_asked.reset();
    m_view.showQuestion({});
    if (machineOf(asked.machine.id) == nullptr) {
        // (Never in silence: review cx2-3, M-a.)
        m_view.notices()->tell(Notices::Kind::Failed, notSaid(asked.machine));
        return;
    }
    Ask no = asked.ask;
    no.action = *asked.ask.noAction;
    no.done = words("refused from now on");
    send(asked.machine, no, asked.fromMenu, asked.savedOf);
}
QString MachineActions::notSaid(const core::Machine& machine)
{
    return words("%1: your No did not reach its card, and nothing was changed. Until it does, do not press its "
                 "buttons: say No again when the card asks, or remove the card.")
        .arg(machine.name);
}

bool MachineActions::heldToItsStatus(const core::Action& action)
{
    // A card's No only ever makes it refuse more, and sends nothing to any computer: it goes whatever the card says by
    // the time it is clicked (the computer it asked about gone off, a look that failed), for its driver to judge
    // (review cx2-3, M-a: dropped before, and the card then took that computer as its own).
    return action.kind != "not_its_server"_L1;
}

bool MachineActions::goesTo(const Ask& ask, const std::optional<QString>& savedOf, const QString& source)
{
    return ask.action.savedId.isEmpty() || (savedOf && *savedOf == source);
}

void MachineActions::send(const core::Machine& machine, const Ask& ask, bool fromMenu,
                          const std::optional<QString>& savedOf, const core::Status* readAnew)
{
    // Something may have been sent from elsewhere while the question stood. (And whoever sends
    // found the machine on the wall a moment ago: its key reaches it. A saved action goes only to a
    // machine of the source it is of.)
    const Reached at = m_machines.reach(machine.id);
    if (!isFree(machine) || !at || !goesTo(ask, savedOf, at.source) || !mayActAt(at.source) ||
        (heldToItsStatus(ask.action) && !supportsOn(machine.id, abilityFor(ask.action)))) {
        if (ask.action.kind == "text"_L1 && m_control != nullptr) {
            m_control->cancelTextOf(this, true);
        }
        if (fromMenu) {
            holdStill(false);
        }
        if (!heldToItsStatus(ask.action)) {
            m_view.notices()->tell(Notices::Kind::Failed, notSaid(machine));
        }
        return;
    }
    if (ask.action.kind == "bios_setup"_L1 && readAnew == nullptr) {
        askPowerAnew(machine, ask, fromMenu, savedOf, at);
        return;
    }
    if (readAnew != nullptr && refusedAsPowerChanged(machine, ask.action, *readAnew)) {
        if (fromMenu) {
            holdStill(false);
        }
        return;
    }
    core::Action action = ask.action;
    bool holds = fromMenu;
    // (Not for a machine the wall shows elsewhere by now, whose power was read anew for a question that asked of
    // another: its large view would open for whatever is at its tile before `start` refuses it below. The outside
    // re-check of 0.2.1, n4.3.)
    if (action.kind == "bios_setup"_L1 && !elsewhere(machine)) {
        // As the page starts into the BIOS setup (app.js, bootIntoSetup): the menu goes, and the machine's large view
        // opens first, so that the setup screen shows from the start. Not opened again where it is open already:
        // that would end its live line and give its keyboard back.
        if (holds) {
            close();
            holds = false;
        }
        if (m_wall.enlarged() != machine.id) {
            m_wall.enlarge(machine.id);
        }
    }
    // From the machine's large view the server is told so, as the page tells it (`watching`): a PC with Intel AMT then
    // opens a session before it switches on, to show the start.
    action.watching = m_wall.enlarged() == machine.id;
    // A switch of its KVM asked for from here is this window's own: keyboard and mouse held on the machine stay as it
    // comes to show it (the outside review of 0.2.1, 4.6). Expected as it goes, since the KVM may say it before its
    // answer comes; settled by that answer (completed, below; the outside re-check of 0.2.1, n4.1).
    quint64 askedInput = 0;
    if (action.kind == "port"_L1 && m_control != nullptr) {
        askedInput = m_control->expectInput(machine.id, action.port);
    }
    began(machine.id, ask.title, at.source);
    const int notice = underWay(words("%1: %2…").arg(machine.name, ask.title), at.source);
    const quint64 sent = ++m_lastSent;
    if (holds) {
        m_still = sent;
        holdStill(true);
    }
    const auto completed = [guard = QPointer<MachineActions>(this), turn = turnOf(at.source), machine, ask, notice,
                            sent, at, control = m_control, askedInput](const base::Result<core::Done>& answer) {
        // A switch of its KVM asked for from here: expected on as taken, and no more at once where it was refused or
        // not answered as done, whatever became of this window's wall (the outside re-check of 0.2.1, n4.1). Of this
        // asking alone: an answer that comes after another sign-in asked the same input again is none of that one's
        // (the second re-check of the outside review of 0.2.1, r4.7).
        if (ask.action.kind == "port"_L1 && control != nullptr) {
            control->switchAnswered(machine.id, ask.action.port, askedInput, answer.ok());
        }
        // (Leaving its source's wall took the notice away, and whatever else was this
        // one's.)
        if (guard == nullptr || turn != guard->turnOf(at.source)) {
            return;
        }
        guard->ended(machine.id);
        guard->over(notice);
        if (guard->m_still == sent) {
            guard->m_still = 0;
            guard->holdStill(false);
        }
        guard->told(machine, ask, answer, at);
    };
    // Keyboard and mouse given back for it (below) are asked for again once it went, and once it was refused with
    // nothing sent, as the page's takeBack has them (they were not, and the view was left without them); not where it
    // got no answer, whose keys may still be on their way, nor where whoever sits here may act there no longer, or was
    // signed out (`finish`'s yes: take them back).
    auto start = [guard = QPointer<MachineActions>(this), turn = turnOf(at.source), at, action, key = machine.id,
                  asked = machine, completed](std::function<void(bool)> finish) {
        if (guard == nullptr || turn != guard->turnOf(at.source) || !guard->mayActAt(at.source)) {
            finish(false);
            return;
        }
        // Held to the machine it was asked for across the wait for keyboard and mouse to be given back: where the wall
        // shows it elsewhere by then (another address, as an edit of this PC's own KVM puts it; another machine at its
        // tile), nothing goes, of a wall that names no machine as of one that does.
        if (guard->elsewhere(asked)) {
            completed(base::Error{core::notWhereItWas, words(core::notWhereItWasSaid).toStdString()});
            finish(true);
            return;
        }
        if (heldToItsStatus(action) && !guard->supportsOn(key, abilityFor(action))) {
            completed(base::Error{"not_supported", "This machine no longer allows that action. Nothing was sent."});
            finish(true);
            return;
        }
        // Looked at again after the question and the wait for keyboard and mouse to be given back, as the page does:
        // keys taken for a KVM of one input that is said since to have several go nowhere.
        if (const core::Machine* now = guard->machineOf(key); now != nullptr) {
            const auto status = guard->m_machines.status().constFind(key);
            if (core::aimedAmiss(action, *now, status == guard->m_machines.status().constEnd() ? nullptr : &*status)) {
                completed(base::Error{core::inputUnknown, words(core::inputUnknownSaid).toStdString()});
                finish(true);
                return;
            }
        }
        at.place->act(at.machine, action,
                      [guard, turn, at, completed, finish = std::move(finish)](const base::Result<core::Done>& answer) {
                          completed(answer);
                          finish(answer.ok() ||
                                 (guard != nullptr && turn == guard->turnOf(at.source) && guard->mayActAt(at.source) &&
                                  answer.error().code != core::ServerClient::signedOut &&
                                  !at.place->mayHaveBeenDone(at.machine, answer.error())));
                      });
    };
    // A typed text, keys and a saved action (which presses keys or types) wait for this window's
    // keyboard and mouse on that machine to be given back, and for that to be confirmed: an action
    // sent right after waits for the letting go, or a key combination lands beside a Ctrl that is
    // still on its way up (the web app's guide for clients). They are asked for again
    // after it. (Where this window holds nothing there, it goes at once.)
    const QString& kind = ask.action.kind;
    if ((kind == "text"_L1 || kind == "keys"_L1 || kind == "custom"_L1) && m_control != nullptr) {
        m_control->textAfterRelease(
            machine.id, std::move(start),
            [completed, typed = kind == "text"_L1, control = m_control, key = machine.id, mark = markOf(machine)] {
                // (Where something may still be down on it, that is why: what was picked could have landed beside it.)
                if (control != nullptr && control->mayBeDownOn(key, mark)) {
                    completed(
                        base::Error{"desktop:may_be_down",
                                    typed ? "Something that was pressed may still be down on this machine; no text "
                                            "was sent. Take keyboard and mouse again, and press and let go of it."
                                          : "Something that was pressed may still be down on this machine; nothing "
                                            "was sent. Take keyboard and mouse again, and press and let go of it."});
                    return;
                }
                completed(base::Error{"desktop:control_unconfirmed",
                                      typed ? "Control release was not confirmed; no text was sent."
                                            : "Control release was not confirmed; nothing was sent."});
            },
            markOf(machine), this);
    } else {
        start([](bool) {});
    }
}

void MachineActions::told(const core::Machine& machine, const Ask& ask, const base::Result<core::Done>& answer,
                          const Reached& sentTo)
{
    Notices& notices = *m_view.notices();
    if (!answer) {
        const base::Error& error = answer.error();
        if (ask.action.kind == "not_its_server"_L1 && error.code != "invalid") {
            // A No its wall did not hand on (something else under way on that card, say) is lost: what to do is said
            // with why. (The driver's own refusal says it already: review cx2-4, L2.)
            notices.tell(Notices::Kind::Failed,
                         words("%1 (%2)").arg(notSaid(machine), QString::fromStdString(error.message)));
            return;
        }
        // No answer is not a refusal: what was asked may have arrived, and been done. Which errors
        // are no answer is for the place it was sent to to say.
        const bool mayHaveBeenDone = sentTo.place->mayHaveBeenDone(sentTo.machine, error);
        if (ask.action.kind == "bios_setup"_L1) {
            // As the page tells it: where the server answered, its own words, which say whether the setup boot is left
            // set or was cleared again (a `504 timeout` says that it may be). Where no answer of its came (this
            // program's own finding: a code with a colon), it may have been done, and the boot may be set.
            const bool unanswered = mayHaveBeenDone && error.code.find(':') != std::string::npos;
            notices.tell(Notices::Kind::Failed,
                         unanswered ? words("%1: no answer to \"%2\". It may have been done, and its setup boot may be "
                                            "set for the next boot: look at the machine before sending it again (an "
                                            "admin finds how it ended in the activity log).")
                                          .arg(machine.name, ask.title)
                                    : words("%1: %2").arg(machine.name, QString::fromStdString(error.message)));
            return;
        }
        notices.tell(Notices::Kind::Failed,
                     mayHaveBeenDone ? words("%1: no answer to \"%2\". It may have been done all the same: look before "
                                             "sending it again.")
                                           .arg(machine.name, ask.title)
                                     : words("%1: %2").arg(machine.name, QString::fromStdString(error.message)));
        if (error.code == "changed" || error.code == "machine_changed" || error.code == "input_changed") {
            // A saved action is not what it was when the menu listed it, or the machine at the tile or the computer on
            // its screen is not what the menu showed (0.4.0; the wall, or how the machines are, is asked for again:
            // ServerClient): that menu is out of date, as the page closes its boxes then. That one only: a menu or a
            // question opened since for another machine (another source's saved actions) stays (the outside review of
            // 0.2.1, 4.8).
            const bool itsMenu = m_open == machine.id || m_several.contains(machine.id);
            // (A saved action's, only where the list now shown still has it as it was sent: a menu opened since for
            // another machine of that source has asked for the list anew, and is not out of date by what the answer to
            // an earlier choice says; the outside review of 0.2.1, 4.8.)
            const auto& listed = savedOfTheMenu();
            const bool itsSaved =
                error.code == "changed" && m_menuSavedOf && *m_menuSavedOf == sentTo.source &&
                (ask.action.savedId.isEmpty() || std::ranges::any_of(listed, [&](const core::SavedAction& one) {
                     return one.id == ask.action.savedId && one.changed == ask.action.savedChanged;
                 }));
            if (itsMenu || itsSaved) {
                close();
            }
            askForSaved(*sentTo.place, sentTo.source);
        }
        if (error.code == "input_changed") {
            // How it is, asked again at once, as the page's lookAgainAfter (of this PC's own KVM too, whose driver said
            // which computer is on screen as it refused).
            m_machines.lookAgainSoon(machine.id);
        }
        return;
    }
    // ("already on": left as it was, and that is no failure.)
    const QString& note = answer.value().note;
    notices.tell(Notices::Kind::Done, words("%1: %2").arg(machine.name, note.isEmpty() ? ask.done : note));
    // How the machine is now is worth knowing before the wall's next look at it.
    m_machines.lookAgainSoon(machine.id);
    if (ask.action.kind == "reboot"_L1) {
        emit restarted(machine.id);
        close();
    }
    if (ask.action.kind == "resume"_L1) {
        // Every window that shows it, and stopped on its "in use", asks for it again (MergedWall).
        emit resumed(machine.id);
    }
}

} // namespace qkvm::ui
