#pragma once

#include <memory>

#include <QObject>

namespace qkvm::core {

// The calls a driver makes out of itself, and how whoever made it lets go of it: a driver made for one question (one
// sign-in, one list of a Proxmox's guests), by a box that may be closed at any moment. How it is known whether that
// driver is on the stack just then is said here, and nowhere else.
//
// One that is let go of goes at once: what answers to it from then on is heard by nobody, and what it had given to a
// line that is still being made goes no more (DeviceAsker::Ask::wantedBy). So neither a password nor a code leaves
// after somebody pressed Cancel, closed the box or the program was locked. (Each was there for one more pass of the
// loop, and sent them where the answer to the question before them came in that very pass; and one whose line was still
// being made then went once the KVM let that line in, seconds later.) What it had given to an open line is on its way,
// and nothing calls it back. But never while it is in the middle of its work, which would go on in what is freed: then
// it goes once that is over, and until then it goes on as if nobody had let go of it.
//
// It is in the middle of its work, for whoever is not the driver, while a call it made out of itself has not come back:
// what it answers, what it says by a signal, what it asks whoever made it (a JetKVM's twin check). Each of these, and
// the call that set it to work, is marked by an Open for as long as it lasts, so that whatever runs meanwhile, a loop
// of events that somebody begins in there among it, finds the mark. It has no other way out: its maker alone has it,
// hands it its functions and hears its signals, and marks them where it does (OneSignIn::of and identify,
// ProxmoxAdding::listAt and judge). Whoever adds one marks it there.
//
// Where that cannot be known it goes later too, and not at once: in a loop of events deeper than the one it was made
// in, which was begun under a call nobody marked, for all that can be told from there. It goes once that loop has
// ended.
//
// On the interface thread. (A copy is of the same driver's calls: what is handed to the driver holds one.)
class CallsOut {
    struct State;

public:
    // (Made with the driver, in the loop of events it is made in.)
    CallsOut();

    // One call out of it, for as long as this is there.
    class Open {
    public:
        explicit Open(const CallsOut& its);
        ~Open();
        Open(const Open&) = delete;
        Open& operator=(const Open&) = delete;
        Open(Open&&) = delete;
        Open& operator=(Open&&) = delete;

    private:
        std::shared_ptr<State> m_state;
    };

    // Whether it is known to be off the stack, as said above.
    bool isAtRest() const;
    // Whether it was let go of: whatever it asks from then on is answered so that it sends nothing more.
    bool wasLetGo() const;

    // Lets go of the driver whose calls these are: at once where it is at rest, and else once it is. (None: nothing.)
    void letGo(std::unique_ptr<QObject> driver) const;

private:
    std::shared_ptr<State> m_state;
};

} // namespace qkvm::core
