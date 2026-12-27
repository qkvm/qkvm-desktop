#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <stop_token>
#include <thread>

#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QThread>
#include <QTimer>

// For the tests of what may not hold up the thread the program draws its windows on. (stillness.h has a finer measure
// of that, in thousandths of a second, which has the thread run above the PC's other work meanwhile.)
namespace qkvm::core::testing {

// Looks every 10 ms whether the thread it was made on runs, and keeps the longest it did not. What the whole PC stood
// still for is none of that thread's: another one, which has nothing else to do, looks the same way beside it, and for
// as long as neither ran, nothing is counted. And a thread that would run and is given no processor is not held still
// either (one stood 1.2 s so, beside programs that wanted twice the processors of the PC): it goes above the other work
// of the PC for as long as it is watched.
class Stillness : public QObject {
public:
    Stillness()
    {
        QThread::currentThread()->setPriority(QThread::HighestPriority);
        m_clock.start();
        m_beside = std::jthread([this](const std::stop_token& over) {
            for (qint64 last = 0; !over.stop_requested();) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                const qint64 now = m_clock.elapsed();
                if (now - last > ofNote) {
                    const std::scoped_lock locked(m_mutex);
                    m_pcStood.append({last, now});
                }
                last = now;
                m_besideAt = now;
            }
        });
        m_tick.setInterval(10);
        m_tick.setTimerType(Qt::PreciseTimer);
        connect(&m_tick, &QTimer::timeout, this, [this] {
            const qint64 now = m_clock.elapsed();
            if (now - m_last > ofNote) {
                m_stood.append({m_last, now});
            }
            m_longest = std::max(m_longest, std::min(now - m_last, ofNote));
            m_last = now;
        });
        m_tick.start();
    }

    ~Stillness() override { QThread::currentThread()->setPriority(QThread::NormalPriority); }
    Stillness(const Stillness&) = delete;
    Stillness& operator=(const Stillness&) = delete;
    Stillness(Stillness&&) = delete;
    Stillness& operator=(Stillness&&) = delete;

    // From now on.
    void again()
    {
        m_last = m_clock.elapsed();
        m_longest = 0;
        m_stood.clear();
    }
    qint64 longestMs() const
    {
        // (Asked as the PC goes on after it stood still, before the other has looked again: what it stood for is not
        // known yet, and counted as this thread's. So the other's next look is waited for.)
        const qint64 upTo = m_clock.elapsed();
        while (m_besideAt < upTo) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const std::scoped_lock locked(m_mutex);
        qint64 longest = m_longest;
        for (const Time& one : m_stood + QList<Time>{{m_last, upTo}}) {
            qint64 its = one.to - one.from;
            for (const Time& pc : m_pcStood) {
                its -= std::max(qint64{0}, std::min(one.to, pc.to) - std::max(one.from, pc.from));
            }
            longest = std::max(longest, its);
        }
        return longest;
    }

private:
    static constexpr qint64 ofNote = 100;
    struct Time {
        qint64 from = 0;
        qint64 to = 0;
    };
    QElapsedTimer m_clock;
    QTimer m_tick;
    qint64 m_last = 0;
    qint64 m_longest = 0;
    QList<Time> m_stood;
    mutable std::mutex m_mutex;
    QList<Time> m_pcStood;
    std::atomic<qint64> m_besideAt = -1; // when it looked last
    std::jthread m_beside;               // (the last: it ends before anything it looks at)
};

} // namespace qkvm::core::testing
