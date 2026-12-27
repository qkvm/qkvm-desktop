#pragma once

#include <functional>
#include <optional>

#include <QHash>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QUrl>

#include <qkvm/core/media_place.h>
#include <qkvm/core/server_types.h>
#include <qkvm/core/wall_source.h>

#include "actions_view.h"
#include "bulk_run.h"
#include "control.h"
#include "machine_menu.h"
#include "wall_machines.h"
#include "wall_view.h"

namespace qkvm::ui {

// What is being done to which machine at this moment, by what it is called, from whichever of the
// program's windows, by the machine's key on the wall (so that machines of two sources that have
// one id are two). One thing at a time for each machine: the answer to a power button can take
// half a minute, and a second press while the first is out does not do it again, it does the
// opposite.
using UnderWay = QHash<QString, QString>;

// Does what the screens ask to have done to a machine, the way the page does it: opens the machine's
// menu and keeps it as the machine is, asks first where that is called for, sends one thing at a
// time to a machine, and tells in the corner how it went.
//
// What is sent may not be answered: the line falls dead, or the server loses sight of it. That is
// said as what it is ("it may have been done all the same"), and nothing is sent again by itself.
// Which errors mean that is asked of the place it was sent to (core::WallSource), a QKVM server or
// this PC's own KVMs, and of nobody else: no answer from a server and no answer from a KVM are not
// the same error.
//
// Everything is asked through the wall's machines (WallMachines): a machine is named by its key on
// the wall, and what is asked for it goes to the place, and the machine of that place, that its key
// reaches. A key that reaches nothing is of no machine on the wall, and nothing is done to it.
//
// The wall may have the machines of several sources (Reached::source), and each source is a
// matter by itself here: whether whoever sits here may act on its machines (its word for them),
// its turn (an answer counts only in the turn of the source it came from), and its saved actions.
// What one source's wall leaving, or letting nobody act any more, drops is that source's alone: its
// questions, its menus and boxes, what is under way to its machines and their picks, and a run that
// touches one of them. Only where nobody may act on anything here any more does everything go.
//
// The same for several machines that were picked on the wall: their menu, the question about all of
// them (with a tick where it can lose somebody's work, and the choice of how fast), and the run
// itself (BulkRun), which knows through this what is under way on each machine. Of machines whose
// source lets nobody act, none is taken. Several of more than one source are offered no saved
// action, and their menu has no place for them ("Your actions" is left out until the screens'
// round words it): a saved action is its source's, and goes only to machines of that source, which
// is held where it is sent as well as in the menu.
//
// One for each window, all of them writing into one `underWay`: what one window sent to a machine
// is under way for the others too. A window that is closed takes what it sent out of it: nobody
// is left to hear the answer.
//
// On the interface thread. The views, the wall's machines (and the places they reach) and
// `underWay` outlive it.
class MachineActions : public QObject {
    Q_OBJECT

public:
    void useControl(MachineControl& control);
    MachineActions(ActionsView& view, WallView& wall, WallMachines& machines, UnderWay& underWay,
                   QObject* parent = nullptr);
    ~MachineActions() override;
    MachineActions(const MachineActions&) = delete;
    MachineActions& operator=(const MachineActions&) = delete;
    MachineActions(MachineActions&&) = delete;
    MachineActions& operator=(MachineActions&&) = delete;

    // Somebody is at this source's wall from now on, or whoever is there is somebody else from now
    // on: whether they may act on its machines is said (by the source's word for them, and by
    // whether anybody may act on anything: MergedWall). Whoever may act there no longer has nothing
    // of that source's open, under way or picked, as if its wall had been left by one and come to
    // by another. `source`: as a key reaches it (Reached::source).
    void enter(const QString& source, bool mayAct);
    // The same for the place of a wall that has one place by itself (OnePlace, whose keys reach no
    // source), by the server's word for this account.
    void enter(const core::Account& account);
    // Whether this account may act on machines: an operator or an admin.
    static bool mayActAs(const core::Account& account);
    // This source's wall was left. What was open of it is closed, and an answer of it that is
    // still out is nobody's.
    void leave(const QString& source);
    // Every source's.
    void leave();
    // This source is not on the wall at all any more: what was its goes as where its wall is left,
    // and nothing of it is kept here. (An answer of it that still comes is nobody's: no turn of
    // another source is ever one it had.)
    void forgetSource(const QString& source);
    // Whether whoever sits here may act on the machine this key reaches, by the word of its source.
    bool mayActOn(const QString& key) const;
    bool supportsOn(const QString& key, const QString& ability) const;
    // How an address is opened in the browser of whoever sits here, and whether that went. Without
    // one nothing is opened, and that is said: a test opens no browser.
    void openPagesWith(std::function<bool(const QUrl&)> opener);
    // Where a machine's Remote Desktop file is written before it is handed to Windows ("Open in", openIn): a folder of
    // this program's in its own data folder, unless told otherwise (a test's); each opening a folder of its own in it.
    void saveRdpFilesIn(const QString& folder) { m_rdpFolder = folder; }
    // Of which source whoever sits here may have the machines' virtual media, and where they are asked for: through
    // the client of a qKVM, for an admin of it signed in in person; this PC's own wall, for its kvmd KVMs; and neither
    // while the program only shows (the windows' wall says: MergedWall). Nothing: of none, as without this. Asked
    // whenever a menu is filled, a box opened, or who is there is told.
    void useMedia(std::function<core::MediaPlace*(const QString& source)> of) { m_mediaOf = std::move(of); }
    // Of which source whoever sits here is an admin, signed in in person: they are told of publicly known holes in the
    // firmware of its machines (MenuOf::administered). Without this, of none. Asked as useMedia's is.
    void useAdministers(std::function<bool(const QString& source)> of) { m_administers = std::move(of); }
    // The machine this window's large view shows a key for, as its live picture took it when it came to be shown
    // (LivePicture::shownFor: the wall's mark of its tile then, and where it was); nothing: the key is not shown large.
    // What is opened, asked or sent for it goes only where the wall still names that one, there (refusedAsNotShown).
    // Without this, none is asked.
    void useShownFor(std::function<std::optional<ShownAs>(const QString& key)> shown) { m_shownFor = std::move(shown); }
    // Where the wall shows a machine: its host and page, and of this PC's own KVM what its wall knows it by
    // (core::Machine::ownMark). What was opened for it is held to that (movedAway), and so is its large view
    // (LivePicture, ShownAs).
    static QString whereOf(const core::Machine& machine);
    // Which machine a tile is at, as what may still be down on it is told apart (KeysKept): the machine the wall names
    // there, and where it is reached. A tile pointed at another machine is another here (the outside re-check of 0.2.1,
    // n4.5).
    static QString markOf(const core::Machine& machine);
    // The QKVM's own page, in the same browser: only a web address is opened, and where none
    // opens, that is said.
    void openThePage(const QUrl& address);

signals:
    // A KVM, or a server's controller, was told to restart itself, and took it: by its key on the
    // wall.
    void restarted(const QString& key);
    // A JetKVM's picture was taken back ("Show here", act "resume"), and that was done: by its key on the wall.
    void resumed(const QString& key);

private:
    // What is each source's here.
    struct Side {
        // Raised whenever its wall is left, or whoever sits here may act there no longer: an answer
        // to what was asked of it before that is nobody's. Every side's turns are drawn from one
        // count, so no turn of one source is ever another's, nor one it had before.
        quint64 turn = 0;
        bool mayAct = false;
        QList<core::SavedAction> saved;
    };
    // This source's side, made where it has none yet, with a turn of its own.
    Side& sideOf(const QString& source);
    quint64 turnOf(const QString& source) const;
    bool mayActAt(const QString& source) const;
    bool anyMayAct() const;
    // The source a key reaches; nothing where it reaches none.
    QString sourceOf(const QString& key) const { return m_machines.reach(key).source; }
    // Nobody may act at this source any more: its turn is over, and what is its goes; where nobody
    // may act on anything here any more, everything goes, and what was told in the corner with it.
    void letGoOf(const QString& source);
    // What is this source's goes; nothing: everything does.
    void forget(const std::optional<QString>& only);
    // Its machines are picked no longer.
    void unpick(const QString& source);

    void open(const QString& machine);
    void close();
    void choose(const QString& row);
    void answer(bool yes, int paceSeconds, bool ticked);
    // The no of a question by its button, where that no sends something (a card's No: Ask::noAction).
    void answerNo();
    // Several machines: those that are picked on the wall get their menu (one alone gets its own). One its wall names
    // in a shape this program does not know is left out, and that is said (refusedAsUnknown): every word of the menu
    // and of what it asks counts the machines that remain.
    void openPicked();
    void chooseForSeveral(const QString& row);
    void fillForSeveral();
    // Of the machines the open menu is of, those that are still on the wall, in the wall's order.
    QList<core::Machine> severalThere() const;
    // The sources these machines are of, as their keys reach them now.
    QSet<QString> sourcesOf(const QList<core::Machine>& machines) const;
    // `savedOf`: the source whose saved actions the menu that asked listed; a saved action goes only
    // to machines of that source. `seen`: how each was as the box it comes from was opened, by its
    // key; nothing: as each is now.
    void askOfSeveral(const QList<core::Machine>& targets, const Ask& ask, const std::optional<QString>& savedOf,
                      const QHash<QString, core::Status>* seen = nullptr);
    void answerOfSeveral(bool yes, int paceSeconds, bool ticked);
    // Whether a run of several is going on, which nothing for several is begun beside; where one
    // is, that is said.
    bool refusedWhileARunGoes();
    void showRun();
    void runFinished();
    void closeRun();
    // The run that is there forgets what it did, and is shown no more.
    void forgetTheRun();
    BulkRun::Ways waysOfARun();
    void showPort(const QString& machine, int port);
    void openConsole(const QString& machine);
    // The button on a machine's card: for a KVM of this PC's own wall, the way to the box that
    // changes it, or to that box's look at its certificate (cardWayOf).
    void cardAction(const QString& machine);
    void browseTo(const core::Machine& machine, const QUrl& address);
    // (0.4.0) A row of "Open in": the machine's MeshCentral page, or its RustDesk ID, handed on as a link of that
    // scheme alone; or its Remote Desktop host, written alone into an .rdp file that is handed to Windows. Only what
    // core::openInFrom took, and checked again here; where it does not go, that is said.
    void openIn(const core::Machine& machine, const QString& kind);
    // The box for keys of one's own choosing, or for a text: opened for the machine whose menu led
    // there, which is closed for it, as on the page. What it sends is taken as it opens, as the page
    // takes its picks when its editor opens: for the machine its tile is at then, and of a KVM with
    // several inputs for the computer on screen then (m_formSeen), however long it stays open. Where
    // which computer that is cannot be said, it does not open, and that is said.
    void openForm(const core::Machine& machine, const QString& kind);
    // (0.5.0) The box for where else a KVM of this PC's own wall is opened, with the links it has now: nothing in it
    // goes to the KVM, so that which computer is on its screen is nothing to it (keepTheForm). What it hands over is
    // kept by the KVM's place, for the KVM the box was opened for alone (WallSource::setOpenIn); what is refused is
    // said in the box, which stays.
    void openTheLinks(const core::Machine& machine);
    void showTheLinks(const core::Machine& machine, const QString& amiss);
    void saveTheLinks(const core::OpenIn& typed);
    // (0.6.0) The box for the two-factor code of a KVM that asks for one to be signed in to, of this PC's own wall or a
    // server's: opened by the button on its card or in its large view, and never by itself. The code goes to the KVM's
    // place once (WallSource::typeCode), one at a time; not taken, the box stays, empty, and says why; and it closes,
    // which is said, where somebody else's was taken meanwhile (watchTheCode). Closed while one is out, what comes of
    // that is told in the corner.
    void openTheCode(const core::Machine& machine);
    void showTheCode(const core::Machine& machine, const QString& amiss);
    void sendTheCode(const QString& code);
    void toldOfTheCode(const core::Machine& machine, quint64 sent, const base::Result<void>& taken);
    void watchTheCode();
    void sendKeys(const QString& keys);
    void typeText(const QString& text, bool enter);
    void closeForm(bool continuing = false);
    // What was put into the box is sent on its way, or the box says what is amiss with it.
    void fromTheForm(const std::optional<Ask>& ask, const QString& amiss);
    // Whom the open box is for: a machine, or "3 KVMs"; and the same as its question names them, with the port its keys
    // or text go to where that is named (namedFor).
    QString formIsFor() const;
    QString formAsks() const;
    // The box was opened for a KVM taken to have one input, and it has said since that it has several, or which one is
    // on screen: what it would send names no computer, or another than when it opened. It goes, as the page closes its
    // editor then (learnedSeveral).
    void keepTheForm();
    // A menu, a question or a box was opened for the machine a tile was at (`asOpened`), and the wall names another
    // machine at that tile now (Machine::target: an admin pointed it elsewhere), or shows it at another address
    // (movedAway). It goes, so that nothing in it names one machine and sends to another, as the page closes them
    // (watchPicks), as the wall comes (followTheWall); and what was asked and waits to go (for keyboard and mouse to be
    // given back, for its turn in a run) does not go (core::notWhereItWas).
    bool elsewhere(const core::Machine& asOpened) const;
    // The same of a machine by its key and where the wall showed it as it was opened (whereOf): of a wall that names no
    // machine at its tiles (this PC's own, whose KVM an edit put at another address; a server before 0.4.0) as of one
    // that does, as the media box is held to where it was opened (m_mediaWhere).
    bool movedAway(const QString& key, const QString& openedWhere) const;
    // The same of a machine by its key and the mark it was opened with. A mark in a shape this program does not know
    // (core::unknownMark) is never taken for the same machine again: what was opened for it goes at every wall.
    bool movedOn(const QString& key, const QString& openedWith) const;
    void followTheWall();
    // Ctrl+Alt+Del or Alt+F4 asked for in a machine's large view (ActionsView::askViewKeys): of a machine whose wall
    // names the machine its tile is at (a server 0.4.0's) and that takes keys as an action, and of a KVM of this PC's
    // own wall that runs kvmd (with several inputs or one), asked and sent as an action named for the computer on
    // screen, as the page's sentAsAnAction does, and true; never over the live line, which names no input. Otherwise
    // false: the large view's own, over its line, as before (a server before 0.4.0, this PC's own machines of another
    // family, which have no inputs to choose from).
    bool keysOfTheView(const QString& key, const QString& which, const QList<int>& chord);
    // Where the hole at this place in the open menu's firmware is public, in the browser of whoever sits here: only
    // over https, and only an address with no name or password in it (core::firmwareSource).
    void openFirmwareSource(int hole);
    // The media box of this machine (by its key), for whoever may have its media; and where they are: the place of
    // that source where whoever sits here may have them, and nothing otherwise. The box goes where that is so no
    // longer (keepTheMediaBox).
    void openMedia(const QString& machine);
    core::MediaPlace* mediaOf(const QString& source) const;
    void keepTheMediaBox();
    // Asks first where that is called for, and sends otherwise. `fromMenu`: the menu holds still
    // until it is over. `savedOf`: as for several. What goes is aimed (core::aimed) by how the machine
    // is now; or, as seen, by how it was as the box it comes from was opened (`seen`; nothing: nothing
    // was heard of it then).
    void perform(const core::Machine& machine, const Ask& ask, bool fromMenu, const std::optional<QString>& savedOf);
    void performAsSeen(const core::Machine& machine, const Ask& ask, bool fromMenu,
                       const std::optional<QString>& savedOf, const core::Status* seen);
    // Whether the machine is one its wall names in a shape this program does not know (core::unknownMark), which
    // nothing is sent to; where it is, that is said in the corner, before anything is asked or given back for it.
    bool refusedAsUnknown(const core::Machine& machine);
    // Whether this is a start into BIOS setup of a machine whose power is not what its question was asked in
    // (core::Action::askedOn) by `now`, its status as its place said it when asked anew (askPowerAnew); where it is,
    // that is said, and nothing is sent (the outside review of 0.2.1, 4.1).
    bool refusedAsPowerChanged(const core::Machine& machine, const core::Action& action, const core::Status& now);
    // Asks the machine's place how it is, anew, for a start into BIOS setup about to go (the review of the 0.2.1 round,
    // L1: what the wall last heard may be seconds old, and a server decides by its own read); then sends it, held to
    // that answer (send's `readAnew`), where the place and the machine it reaches are the ones they were. Where the
    // asking fails, nothing is sent, and that is said.
    void askPowerAnew(const core::Machine& machine, const Ask& ask, bool fromMenu,
                      const std::optional<QString>& savedOf, const Reached& at);
    // Whether it is shown in this window's large view (useShownFor) for another machine than the wall names at its tile
    // now; where it is, that is said, and nothing is opened, asked or sent for it from there: its menu, its boxes, its
    // card's buttons, its console and its Ctrl+Alt+Del and Alt+F4 are the picture's machine's.
    bool refusedAsNotShown(const core::Machine& machine);
    // `readAnew`: of a start into BIOS setup, its machine's status as its place said it just now (askPowerAnew), which
    // it is held to; none: it is asked first.
    void send(const core::Machine& machine, const Ask& ask, bool fromMenu, const std::optional<QString>& savedOf,
              const core::Status* readAnew = nullptr);
    // Whether this goes to a machine of this source: a saved action only to the source it is of.
    static bool goesTo(const Ask& ask, const std::optional<QString>& savedOf, const QString& source);
    // Whether it goes only where the machine's status offers it: all but a card's No (review cx2-3, M-a); and what is
    // said where that No could not be sent.
    static bool heldToItsStatus(const core::Action& action);
    static QString notSaid(const core::Machine& machine);
    // The answer of the place it was sent to.
    void told(const core::Machine& machine, const Ask& ask, const base::Result<core::Done>& answer,
              const Reached& sentTo);
    // Whether nothing is out to this machine; where something is, that is said.
    bool isFree(const core::Machine& machine);
    void holdStill(bool still);
    // Something was sent to this machine from here, and its answer is out; it has come; and
    // nothing that was sent from here (of this source) is anybody's any more.
    void began(const QString& machine, const QString& title, const QString& source);
    void ended(const QString& machine);
    void endAll();
    void endAllOf(const QString& source);
    // A notice that says something is under way, of this source's; and it is over.
    int underWay(const QString& text, const QString& source);
    void over(int notice);
    // The saved actions of the place the open menu's machines are of, which is of this source.
    void askForSaved(core::WallSource& place, const QString& source);
    // The saved actions the open menu lists: of the source m_menuSavedOf names, or none.
    QList<core::SavedAction> savedOfTheMenu() const;
    void fill();
    const core::Machine* machineOf(const QString& id) const;

    ActionsView& m_view;
    // Its view's media box, as it stands: let go of where this goes, and never reached through a view that went
    // first (a window is taken from the wall before its views end; one that was not is no use-after-free here).
    QPointer<MediaView> m_media;
    // The same view, for the one thing this leaves in it, which it takes out again when it goes (its large view's keys:
    // ActionsView::takeViewKeysWith): never reached through a view that went first.
    QPointer<ActionsView> m_keysOf;
    QPointer<MachineControl> m_control;
    WallView& m_wall;
    WallMachines& m_machines;
    // By source (Reached::source).
    QHash<QString, Side> m_sides;
    quint64 m_turns = 0;
    // The machine whose menu is open, and its source; empty: none is. And the machine its tile was at
    // as the menu opened (Machine::target), which the menu is of for as long as it is open (elsewhere).
    QString m_open;
    QString m_openOf;
    QString m_openTarget;
    // And where the wall showed it (whereOf), which it is of too (movedAway).
    QString m_openWhere;
    // How many menus of one machine were opened: what is asked for one of them (the computers its KVM can wake) fills
    // that one only, not one opened since for the same key.
    quint64 m_openings = 0;
    Menu m_menu;
    // What the open menu tells of its machine's firmware, as it was when the menu opened (`m_firmwareKept`: it was
    // filled since).
    std::optional<core::FirmwareWarning> m_firmwareToldOf;
    bool m_firmwareKept = false;
    // The source whose saved actions the open menu lists: that of its machine, or the one source
    // all of its several are of; nothing where they are of more than one.
    std::optional<QString> m_menuSavedOf;
    QList<core::WakeTarget> m_wake;
    // What is under way on which machine, from any window; and of that, what was sent from here,
    // with the source it was sent to.
    UnderWay& m_underWay;
    QHash<QString, QString> m_mine;
    QHash<QString, QString> m_pendingKeys; // Captured before a source can change or leave.
    // The notices that say that something sent from here is under way, with its source.
    QHash<int, QString> m_noticesOf;
    // What was asked about and is not answered yet.
    struct Asked {
        core::Machine machine;
        Ask ask;
        bool fromMenu = false;
        QString source;
        std::optional<QString> savedOf;
    };
    std::optional<Asked> m_asked;
    // The machine the open box is for, its source, and which box it is; and how the machine was as the
    // box opened (none: nothing was heard of it then).
    std::optional<core::Machine> m_formFor;
    QString m_formOf;
    QString m_formKind;
    std::optional<core::Status> m_formSeen;
    // Which of the codes sent from here the open box waits for; 0: none.
    quint64 m_codeOut = 0;
    quint64 m_codesSent = 0;
    // Which opening of that box this is: what was typed in one is not there in the next, whosever KVM it is of.
    int m_codeOpening = 0;
    // The machines that were picked and whose menu is open, where it is the menu of several, and the
    // machine each tile was at as it opened, by its key; and those the open box is for, where it is for
    // several, and how each was as it opened; each with the sources they are of.
    QStringList m_several;
    QHash<QString, QString> m_severalTargets;
    QHash<QString, QString> m_severalWhere;
    QSet<QString> m_severalOf;
    QList<core::Machine> m_formForSeveral;
    QHash<QString, core::Status> m_formSeveralSeen;
    QSet<QString> m_formSeveralOf;
    // What was asked about several machines and is not answered yet; and how each of them was as the question was shown
    // (none: nothing was heard of it yet), by its key: what goes to each is aimed by that (core::aimed).
    struct AskedOfSeveral {
        QList<core::Machine> targets;
        Ask ask;
        QSet<QString> sources;
        std::optional<QString> savedOf;
        QHash<QString, core::Status> seen;
    };
    std::optional<AskedOfSeveral> m_askedOfSeveral;
    // One thing being done to several machines, and whether its box is on the screen.
    BulkRun m_bulk;
    bool m_runShown = false;
    // Where each machine of that run is sent, by its key: what the key reached when the run
    // began. What is answered is of that place, and what is sent once more goes there: also for a
    // machine that has left the wall since, which reaches nothing now. And whose saved action it
    // sends, where it sends one.
    QHash<QString, Reached> m_runAt;
    std::optional<QString> m_runSavedOf;
    // How each machine of that run was as its question was shown (AskedOfSeveral::seen): what goes to it, now and when
    // it is sent once more, is aimed by that, with the machine as the question named it.
    QHash<QString, core::Status> m_runSeen;
    // Which of the things the open menu sent it is holding still for; 0: none.
    quint64 m_still = 0;
    quint64 m_lastSent = 0;
    std::function<bool(const QUrl&)> m_opener;
    QString m_rdpFolder;
    // A pass into a console is being made out, of a machine of this source: a second click
    // meanwhile would have a second one made.
    bool m_entering = false;
    QString m_enteringOf;
    // A PC with Intel AMT is being put in another view (b5): not asked a second time meanwhile.
    void putInView(const core::Machine& machine, const QString& view);
    bool m_viewing = false;
    // Whose media whoever sits here may have (useMedia).
    std::function<core::MediaPlace*(const QString& source)> m_mediaOf;
    // Whose admin whoever sits here is (useAdministers).
    std::function<bool(const QString& source)> m_administers;
    std::function<std::optional<ShownAs>(const QString& key)> m_shownFor;
    // Where the wall said that machine is when its box was opened (its host and page): where it says another, the box
    // goes (MediaView::movedElsewhere).
    QString m_mediaWhere;
    // And the machine its tile was at then (Machine::target, 0.4.0): where the wall names another, the box goes
    // (MediaView::atAnotherMachine).
    QString m_mediaTarget;
};

} // namespace qkvm::ui
