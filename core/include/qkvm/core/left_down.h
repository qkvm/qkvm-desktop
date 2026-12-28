#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include <QByteArray>
#include <QObject>
#include <QPointer>

#include <qkvm/core/wiped.h>

namespace qkvm::core {

// What the sessions of one machine's screen that are over may have left down on it: keys by their keysyms, in the order
// they went down, and a button of the pointer, by where it was last down or let go of (in the screen's pixels). The
// next session lets go of it before anything else goes (RfbScreen). It outlives the screen it was left by: each driver
// a machine has keeps it for its screens, and the wall hands it on where a driver is made anew for the same machine, as
// an edit does (LocalWall::driverFor). In memory only, and on the interface thread.
//
// It is kept with what the server was known by: the SHA-256 of its certificate, nothing where it was known by none
// (Windows' word for its name, or no TLS). A server known by anything else is not told which characters were typed:
// somebody said yes to another certificate meanwhile, and what was cut short may have been a password, for the server
// before. A character that did stay down stays so there; a Ctrl, a Shift or a button does not. (As the web's.) And
// what held the keys is written over as it goes, for the same reason.
class LeftDown {
public:
    struct What {
        WipedList<std::uint32_t> keys;
        std::optional<std::pair<int, int>> pointer;
        bool any() const { return !keys.empty() || pointer.has_value(); }
    };

    bool any() const { return m_left.any(); }
    // What a session with the server known by `server` lets go of; `take`: and nothing is kept after it.
    What of(const QByteArray& server) const;
    What take(const QByteArray& server);
    // What a session with that server may have left down, behind what is kept already: of that, what was typed for a
    // server known by anything else is kept no longer.
    void add(const QByteArray& server, std::span<const std::uint32_t> keys,
             const std::optional<std::pair<int, int>>& pointer);
    // Nothing of it is owed any more: another machine is there from now on.
    void forget();

    // The session that has the machine's seat: from its beginning until its line has gone (it is deleted then), as it
    // may still be saying what came up last. A server may take one viewer alone, so whichever screen of the machine
    // asks for the next one waits for that, also one made anew while the screen before it has yet to let go of its own.
    void sits(QObject* session) { m_seated = session; }
    void getsUp(const QObject* session)
    {
        if (m_seated == session) {
            m_seated = nullptr;
        }
    }
    bool isTaken() const { return m_seated != nullptr; }

private:
    What m_left;
    QByteArray m_server;
    QPointer<QObject> m_seated;
};

} // namespace qkvm::core
