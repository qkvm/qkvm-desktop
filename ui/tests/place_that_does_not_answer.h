#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

#include <QByteArray>
#include <QString>

#include <qkvm/base/result.h>

#include "file_door.h"

// What the tests of the boxes that keep a file or read one (1-F2) play for a place a file is kept that does not answer:
// a share whose server went away. Its reading and writing, as a door hands them out (FileDoor::read, FileDoor::write),
// begin and then wait until the test lets them go; or, where a test never does, for 3 s (so that a window that waited
// for them on its own thread comes back, and fails its test, rather than hang it). Then they read what they were given,
// or write, as Windows would once the place answers again, put in place as they are asked to. (What they hold is
// shared with the thread that reads or writes, which may outlast the test's case.) A write stops as it is put in place,
// past the moment a box could have given it up: nothing gives it up (F1 of the second outside code review of 0.4.0).
namespace qkvm::ui::testing {

class PlaceThatDoesNotAnswer {
public:
    static constexpr std::chrono::seconds mostHeld{3};

    // The door's own reading and writing, through this place.
    void into(FileDoor& door, std::chrono::milliseconds within) const
    {
        door.within = within;
        door.read = [held = m_held](const QString& /*path*/, qsizetype /*atMostBytes*/) -> base::Result<QByteArray> {
            held->hold();
            QByteArray text;
            {
                const std::lock_guard locked(held->lock);
                text = held->text;
            }
            held->done = true;
            return text;
        };
        door.write = [held = m_held](const QString& path, const QByteArray& text,
                                     Placing placing) -> base::Result<void> {
            held->hold();
            base::Result<void> kept = writeWholeFile(path, text, placing);
            held->wrote = kept.ok();
            held->done = true;
            return kept;
        };
    }

    // What its file holds, where one is read.
    void holds(const QByteArray& text) const
    {
        const std::lock_guard locked(m_held->lock);
        m_held->text = text;
    }

    void letGo() const
    {
        {
            const std::lock_guard locked(m_held->lock);
            m_held->letGo = true;
        }
        m_held->moved.notify_all();
    }

    bool began() const { return m_held->began.load(); }
    // Its reading or writing is over, and said what it came to.
    bool ended() const { return m_held->done.load(); }
    bool wrote() const { return m_held->wrote.load(); }

private:
    struct Held {
        void hold()
        {
            began = true;
            std::unique_lock locked(lock);
            moved.wait_for(locked, mostHeld, [this] { return letGo; });
        }

        std::mutex lock;
        std::condition_variable moved;
        bool letGo = false;
        QByteArray text;
        std::atomic_bool began{false};
        std::atomic_bool done{false};
        std::atomic_bool wrote{false};
    };
    std::shared_ptr<Held> m_held = std::make_shared<Held>();
};

} // namespace qkvm::ui::testing
