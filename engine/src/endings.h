#pragma once

#include <atomic>
#include <list>
#include <memory>
#include <mutex>
#include <thread>

namespace qkvm::engine {

class GpuCore;

// The devices that could not end with their Gpu, since a picture of theirs was still being decoded (gpu_door.cpp): each
// ends on a thread of its own, which waits for that decoding, so that nobody who closes a window does. One for the
// program, and the last of the engine to go: as the program ends (its statics, after main has returned), it waits for
// the endings that are still under way, each as long as one decoding takes at the most. Left to Windows' own end of the
// process, the threads would be cut inside FFmpeg or the graphics driver while the rest of the program goes.
class Endings {
public:
    // Made as it is first asked for, which is before the first device is (Gpu::create): so what the engine keeps for
    // the whole program and a device uses is still there when this goes.
    static Endings& ofTheProgram();

    Endings(const Endings&) = delete;
    Endings& operator=(const Endings&) = delete;

    // Ends this device on a thread of its own, and comes back at once. Where Windows gives no thread for it, the device
    // ends here, and is waited for. Any thread but one of the device's own.
    void end(std::unique_ptr<GpuCore> core);
    // How many are under way. Any thread.
    int underWay() const noexcept { return m_underWay.load(std::memory_order_acquire); }

private:
    Endings() = default;
    ~Endings();

    struct Ending {
        std::thread thread;
        // The last thing its thread does: it is joined without a wait.
        std::atomic<bool> over{false};
    };

    std::mutex m_lock;
    std::list<Ending> m_endings;
    std::atomic<int> m_underWay{0};
};

} // namespace qkvm::engine
