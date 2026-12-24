#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

namespace qkvm::engine_tests {

// A hold of the engine's decoding itself (Gpu::Options::packetTaken), which the test lets go of: once armed, the next
// `count` packets taken up each wait on their decoding thread, right before they are decoded, until the test lets go;
// every other one goes on at once. So a picture is "still being decoded" for as long as a test needs it to be, also
// past the end of its scene and of its Gpu, and no verdict rests on how long a decoding takes. One held 20 s is let go
// of by the clock and marked so: only a test that hung comes to that, and says it (twice as long, and CTest would end
// the program without its words).
//
// What the engine is handed is shared with it: a decoding may outlive the test's own objects.
class HeldDecoding {
public:
    HeldDecoding() = default;
    ~HeldDecoding() { letGo(); }
    HeldDecoding(const HeldDecoding&) = delete;
    HeldDecoding& operator=(const HeldDecoding&) = delete;
    HeldDecoding(HeldDecoding&&) = delete;
    HeldDecoding& operator=(HeldDecoding&&) = delete;

    std::function<void()> hook() const
    {
        return [state = m_state] { state->taken(); };
    }
    void arm(int count)
    {
        const std::lock_guard guard(m_state->lock);
        m_state->armed = count;
    }
    // Waits until `count` are held at once; false where that did not come within 20 s (a hang).
    bool waitUntilHeld(int count)
    {
        std::unique_lock guard(m_state->lock);
        return m_state->changed.wait_for(guard, longest, [&] { return m_state->holding >= count; });
    }
    void letGo()
    {
        {
            const std::lock_guard guard(m_state->lock);
            m_state->armed = 0;
            m_state->holding = 0;
            ++m_state->letGo;
        }
        m_state->changed.notify_all();
    }
    // `count` are held just now, and none was let go of by the clock: what the test did since it saw them held did not
    // wait for them.
    bool stillHolds(int count) const
    {
        const std::lock_guard guard(m_state->lock);
        return m_state->holding == count && !m_state->hung;
    }

private:
    static constexpr std::chrono::seconds longest{20};
    struct State {
        std::mutex lock;
        std::condition_variable changed;
        int armed = 0;
        int holding = 0;
        std::uint64_t letGo = 0;
        bool hung = false;

        void taken()
        {
            std::unique_lock guard(lock);
            if (armed == 0) {
                return;
            }
            --armed;
            ++holding;
            const std::uint64_t round = letGo;
            changed.notify_all();
            if (!changed.wait_for(guard, longest, [&] { return letGo != round; })) {
                hung = true;
                --holding;
            }
        }
    };
    const std::shared_ptr<State> m_state = std::make_shared<State>();
};

} // namespace qkvm::engine_tests
