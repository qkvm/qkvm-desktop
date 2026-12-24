#pragma once

#include <condition_variable>
#include <mutex>

#include <qkvm/engine/scene.h>

namespace qkvm::engine {

// What a scene and its streams tell the scene's host, until the scene ends. A stream that is being decoded then
// outlives its scene (SceneCore: closing a window waits for no picture), and what it still has to tell is told to
// nobody: whoever hosts the scene, a window as a rule, is gone. Shared by the scene and each of its streams, and holds
// nothing of the scene's.
//
// Its lock is asked for whatever other lock of the engine's is held (gpu_core.h), and no other is asked for while it is
// held; nor is it held while the host is told: a telling never waits for another, nor for the end.
class HostLine {
public:
    explicit HostLine(Host host);
    HostLine(const HostLine&) = delete;
    HostLine& operator=(const HostLine&) = delete;

    // Any thread. As Host says of each; nothing once this was cut.
    void somethingNew();
    void somethingUrgent();
    void fault(Fault fault);

    // The scene ends: from here on the host is told nothing. A telling under way on another thread is waited for, which
    // comes back at once (scene.h). With no lock of the engine's held, and never from inside a telling.
    void cut();

private:
    // One telling, from its beginning to its end; none where the line is cut.
    class Telling {
    public:
        explicit Telling(HostLine& line);
        ~Telling();
        Telling(const Telling&) = delete;
        Telling& operator=(const Telling&) = delete;
        explicit operator bool() const noexcept { return m_line != nullptr; }

    private:
        HostLine* m_line;
    };

    const Host m_host;
    std::mutex m_lock;
    std::condition_variable m_none;
    int m_telling = 0;
    bool m_cut = false;
};

} // namespace qkvm::engine
