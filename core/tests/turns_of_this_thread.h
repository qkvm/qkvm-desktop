#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QTest>
#include <QTimer>

#include <algorithm>

namespace qkvm::core::testing {

// The time this thread had turns in: what of a moment went by with none of its loop, as where the PC stood still or had
// other work, counts for a twentieth of a second at the most. By it a driver that waits for a time of its own, by a
// timer, is seen to, and a PC that is slow is not taken for one. So:
//
// - "no later than" is measured by it (ms), and never by the PC's clock alone;
// - "at least so many in this time" is counted over a time of it (wait). "At most so many" is counted by the PC's
//   clock (pcMs), by which the driver's own timers run: never less than this.
class TurnsOfThisThread final : public QObject {
public:
    TurnsOfThisThread()
    {
        m_pc.start();
        m_since.start();
        m_turn.setTimerType(Qt::PreciseTimer);
        m_turn.setInterval(5);
        connect(&m_turn, &QTimer::timeout, this, [this] { static_cast<void>(ms()); });
        m_turn.start();
    }
    qint64 ms()
    {
        m_ms += std::min<qint64>(m_since.restart(), 50);
        return m_ms;
    }
    qint64 pcMs() const { return m_pc.elapsed(); }

    // Turns the loop until this thread had so much more of it; from now on ms() and pcMs() count from here.
    void wait(qint64 forMs)
    {
        again();
        while (ms() < forMs) {
            QTest::qWait(static_cast<int>(std::clamp<qint64>(forMs - m_ms, 1, 20)));
        }
    }
    void again()
    {
        m_pc.restart();
        m_since.restart();
        m_ms = 0;
    }

private:
    QElapsedTimer m_pc;
    QElapsedTimer m_since;
    QTimer m_turn;
    qint64 m_ms = 0;
};

} // namespace qkvm::core::testing
