#pragma once

#include <functional>
#include <mutex>
#include <utility>

namespace qkvm::core {

// A mutex, and a test's word each time a thread is about to let go of it, with it still held (none: a mutex alone). A
// call takes such a lock and lets go of it as it is over; one that waited on it (for room, for its line to be written,
// for a frame under way) let go of it before then, however short its wait, since what it waits for is done only under
// it. So a case sees a call that waited, and not by how long anything took
// (VideoDiagnostics::ForTests::beforeALockIsLetGo, ScreenReader::ForTests::beforeALockIsLetGo). What is told runs with
// the lock held, and may take no lock of the one that tells.
class WatchedLock {
public:
    WatchedLock() = default;
    explicit WatchedLock(std::function<void()> told) : m_told(std::move(told)) {}
    void lock() { m_lock.lock(); }
    void unlock()
    {
        if (m_told) {
            m_told();
        }
        m_lock.unlock();
    }

private:
    std::mutex m_lock;
    const std::function<void()> m_told;
};

} // namespace qkvm::core
