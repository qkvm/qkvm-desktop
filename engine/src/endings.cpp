#include "endings.h"

#include <system_error>
#include <utility>

#include <windows.h>

#include "gpu_core.h"

namespace qkvm::engine {

Endings& Endings::ofTheProgram()
{
    static Endings endings;
    return endings;
}

Endings::~Endings()
{
    for (Ending& ending : m_endings) {
        ending.thread.join();
    }
}

void Endings::end(std::unique_ptr<GpuCore> core)
{
    const std::lock_guard guard(m_lock);
    // What is over leaves its thread behind: gone here, so that a program whose windows come and go keeps none.
    m_endings.remove_if([](Ending& ending) {
        if (!ending.over.load(std::memory_order_acquire)) {
            return false;
        }
        ending.thread.join();
        return true;
    });
    Ending& ending = m_endings.emplace_back();
    m_underWay.fetch_add(1, std::memory_order_acq_rel);
    try {
        ending.thread = std::thread([this, &ending, going = std::move(core)]() mutable {
            SetThreadDescription(GetCurrentThread(), L"qkvm engine ending");
            going.reset();
            m_underWay.fetch_sub(1, std::memory_order_acq_rel);
            ending.over.store(true, std::memory_order_release);
        });
    } catch (const std::system_error&) {
        // No thread to be had: the device went with what that thread was to do, and was waited for here.
        m_endings.pop_back();
        m_underWay.fetch_sub(1, std::memory_order_acq_rel);
    }
}

} // namespace qkvm::engine
