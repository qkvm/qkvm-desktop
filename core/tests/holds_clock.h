#pragma once

#include <algorithm>
#include <memory>

#include <QElapsedTimer>
#include <QtGlobal>

#include <qkvm/core/board_holds.h>

// The clock a test gives its drivers' holds (BoardHolds' clockMs, "a test's own"): the program's steady time, which a
// case may stop where it likes, set further on by hand, and let go on from there. So what a check finds held is what
// was held at the moment the case chose, however late a loaded PC runs the check, and a hold of a few hundred
// milliseconds cannot pass between two looks at it. (Gate int030m's first run: a check of a hold measured from after
// the press that took it came past the hold's end, K2, and a poll never saw a hold of 350 ms, K3, under the gate's
// load.) On the interface thread, as the holds are.
namespace qkvm::core::testing {

class HoldsClock {
public:
    HoldsClock() { m_since.start(); }

    // The holds of a test's drivers, kept by `clock`.
    static std::shared_ptr<BoardHolds> holdsBy(const std::shared_ptr<HoldsClock>& clock)
    {
        return std::make_shared<BoardHolds>(BoardHolds::mostKept, [clock] { return clock->now(); });
    }

    // Its time, in milliseconds.
    qint64 now() const { return m_stopped ? m_at : m_at + m_since.elapsed(); }
    // Stopped where it is: it says this time until it is set on or goes on.
    void stop()
    {
        m_at = now();
        m_stopped = true;
    }
    // Stopped at `at`, or where it is if that is later: a steady clock never goes back.
    void stopAt(qint64 at)
    {
        m_at = std::max(at, now());
        m_stopped = true;
    }
    // Goes on from where it stands, as the program's time goes.
    void go()
    {
        m_at = now();
        m_since.restart();
        m_stopped = false;
    }

private:
    QElapsedTimer m_since;
    qint64 m_at = 1000;
    bool m_stopped = false;
};

} // namespace qkvm::core::testing
