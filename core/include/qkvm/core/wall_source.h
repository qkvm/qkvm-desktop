#pragma once

#include <functional>
#include <memory>

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>

#include <qkvm/base/result.h>
#include <qkvm/core/live.h>
#include <qkvm/core/server_types.h>
#include <qkvm/core/wiped.h>

namespace qkvm::core {

// Where a wall's machines come from, and what is asked of that place for them (SPEC.md section 1):
// a QKVM server, or this PC's own list of KVMs, which the program speaks to itself. Whatever shows
// a wall and does things to its machines asks this, and cannot tell which of the two answers: the
// types and the words are the same.
//
// On the interface thread. A call comes back at once; what it asked for is handed to `done` later,
// on the same thread, at most once.
class WallSource {
public:
    virtual ~WallSource() = default;
    WallSource(const WallSource&) = delete;
    WallSource& operator=(const WallSource&) = delete;
    WallSource(WallSource&&) = delete;
    WallSource& operator=(WallSource&&) = delete;

    // The machines of the wall, in its order.
    virtual void askWall(std::function<void(base::Result<Wall>)> done) = 0;
    // How each of them is, as last known: nobody waits for a machine that is slow or away.
    virtual void askStatus(std::function<void(base::Result<QHash<QString, Status>>)> done) = 0;
    // How each of them is, as last known, after a look at `machines` alone, however fresh what is known of them, and at
    // no other machine of the place for it: keyboard and mouse are held on a KVM that says it has several inputs, and
    // which input it shows is asked about every second (the review of the 0.2.1 round, L2). A place that answers from
    // looks of its own (a server) answers as askStatus does: one ask for the whole wall.
    virtual void askStatusAt(const QStringList& machines,
                             std::function<void(base::Result<QHash<QString, Status>>)> done)
    {
        static_cast<void>(machines);
        askStatus(std::move(done));
    }
    // A picture at least `width` pixels wide where the machine has that many, that may be up to
    // `mayBeOldSeconds` old.
    //
    // `target`, here and below: the machine the tile was at as the wall that showed it named it (Machine::target), the
    // wall's for a picture, and for the computers a KVM can wake and a way into a console the one the menu or the
    // view they are asked from was opened with. A qKVM server 0.4.0 asks nothing of the machine where the tile is at
    // another by then (409 machine_changed), and the wall is asked for again; empty: none is sent, as before (a server
    // before 0.4.0, this PC's own wall, which names none).
    virtual void askSnapshot(const QString& machine, int width, double mayBeOldSeconds, const QString& target,
                             std::function<void(base::Result<Snapshot>)> done) = 0;
    // Has something done to a machine. The answer comes when the machine has done it.
    virtual void act(const QString& machine, const Action& what, std::function<void(base::Result<Done>)> done) = 0;
    // Whether an error of act() for `machine` leaves open that the machine did it all the same.
    // That is the place's own to say, and of this PC's own wall the machine's family's: what "no
    // answer" means differs between a server and a KVM, and between two families of KVM. What
    // may have been done is never sent a second time on the strength of the error.
    virtual bool mayHaveBeenDone(const QString& machine, const base::Error& error) const = 0;
    // The actions saved for any machine of the wall, and the computers a KVM can wake.
    virtual void askSavedActions(std::function<void(base::Result<QList<SavedAction>>)> done) = 0;
    virtual void askWakeTargets(const QString& machine, const QString& target,
                                std::function<void(base::Result<QList<WakeTarget>>)> done) = 0;
    // Where a browser enters a machine's own console, signed in: a pass that is good for one use,
    // of a machine that says it hands such passes out (Status::opensSignedIn). A place that has
    // none to hand out refuses, as it refuses anything else.
    virtual void askConsole(const QString& machine, const QString& target,
                            std::function<void(base::Result<QUrl>)> done) = 0;
    // Puts the wall's machines in an order: those named first, as named, and the rest after them
    // as they stood. What comes back is the order of all of them as it is now.
    virtual void arrange(const QStringList& machines, std::function<void(base::Result<QStringList>)> done) = 0;
    // A machine of the wall, live (live.h): its pictures as they come, no wider and no more a
    // second than `need` says, and keyboard and mouse to it. What is handed over is the caller's
    // from then on, and says itself what becomes of it; it says nothing before it was handed
    // over. Or why there is none to be had, in the place's own words. Whether the wall's machines
    // can be had live at all, the wall says (Wall::liveForm): a place that says no is not asked.
    // `target`: the machine the view that asks shows at the tile (Machine::target, as the wall it shows named it, taken
    // when it was shown; empty where it named none), which a server is asked for (the outside review of 0.2.1, 3.2).
    // A place whose wall names none (this PC's own) has no use for it.
    virtual void openLive(const QString& machine, const QString& target, Live::Need need,
                          std::function<void(base::Result<std::unique_ptr<Live>>)> done) = 0;
    // Why nothing may be done to this place's machines from here, where nothing may: a qKVM server that does not say it
    // is 0.4.0 or later, whose machines are only looked at (olderServerSaid; the outside security review of 0.3.0,
    // 8-F2). Empty: as far as the place goes, they may be (this PC's own wall's always).
    virtual QString keptToLooking() const { return {}; }
    // Whoever sits here has seen what the place had to say of a machine in its details
    // (Machine::note): it need not be said again. A place that says nothing there ignores it.
    virtual void sawNote(const QString& machine) { static_cast<void>(machine); }
    // A PC with Intel AMT put in another of its three views (Machine::amtView: "health", "stills",
    // "live"): the view it is in after that, in the place's word. `target`: the PC its tile was at
    // when that was chosen (Machine::target), which a server 0.4.0 holds it to (409 machine_changed:
    // nothing changed); empty: none is sent, as before. A place without such PCs (this PC's own
    // wall) refuses, a turn later, as it refuses anything else.
    virtual void setView(const QString& machine, const QString& view, const QString& target,
                         std::function<void(base::Result<QString>)> done);
    // Where else a KVM of this PC's own wall is opened (Machine::openIn), all three links at once, an empty one none of
    // that kind; `typed` as somebody typed them (open_in.h), and what is kept of them after that. `ownMark`: what the
    // wall knew the KVM by as they were typed for it (Machine::ownMark), which it is held to. Any other place refuses,
    // a turn later: a qKVM server's machines have theirs set on its own page.
    virtual void setOpenIn(const QString& machine, const OpenIn& typed, const QString& ownMark,
                           std::function<void(base::Result<OpenIn>)> done);
    // Signs in to a KVM that asks for a two-factor code (its status says "code_needed") with the one its authenticator
    // app shows now, as somebody typed it: sent once, kept nowhere, and written over here. Yes: this place is signed in
    // to it, by this code or already. `target` (Machine::target) and `ownMark` (Machine::ownMark): the KVM the box was
    // opened for, as a server and as this PC's own wall know it, each of which holds the code to its own.
    //
    // Refused in the place's words. "code_refused" and "invalid": it is asked for again, the box stays. The others are
    // the web's ("rate_limited", "no_sign_in", "busy", "not_offered", "machine_changed", and what any question to a KVM
    // may come to); after "timeout" and "dropped" the code may have been used.
    virtual void typeCode(const QString& machine, QString code, const QString& target, const QString& ownMark,
                          std::function<void(base::Result<void>)> done);

protected:
    WallSource() = default;
};

inline void WallSource::setView(const QString& /*machine*/, const QString& /*view*/, const QString& /*target*/,
                                std::function<void(base::Result<QString>)> done)
{
    QTimer::singleShot(
        0, [done = std::move(done)] { done(base::Error{"not_found", "No PC with Intel AMT is on this wall."}); });
}

inline void WallSource::setOpenIn(const QString& /*machine*/, const OpenIn& /*typed*/, const QString& /*ownMark*/,
                                  std::function<void(base::Result<OpenIn>)> done)
{
    QTimer::singleShot(0, [done = std::move(done)] {
        done(base::Error{"not_found", "The Open in links of a qKVM server's machine are set on its own page."});
    });
}

inline void WallSource::typeCode(const QString& /*machine*/, QString code, const QString& /*target*/,
                                 const QString& /*ownMark*/, std::function<void(base::Result<void>)> done)
{
    const WipedOnLeaving overIt(code);
    QTimer::singleShot(0, [done = std::move(done)] {
        done(base::Error{"not_offered", "This KVM is not set to ask for a two-factor code."});
    });
}

} // namespace qkvm::core
