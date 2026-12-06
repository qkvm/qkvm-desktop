#pragma once

#include <cstdint>
#include <set>
#include <utility>
#include <vector>

#include <QObject>
#include <QString>
#include <QTimer>

namespace qkvm::ui {

// The keys that were kept from Windows while a machine was controlled and were not heard to go up
// since: fingers may still be on them, Windows does not know that they are down, and a listening
// that begins anew did not hear them go down. What is physically down is one thing for the whole
// program, whichever window's keys heard of it: one of these is shared by the controls of all the
// windows (WallWindows owns it, and hands it to each MachineControl). A key swallowed in one
// window is known in the next one that takes keyboard and mouse, and its going up, heard by
// whichever window's keys, is known to all.
//
// A key stays here until it was heard to go up, or seen to go down anew, however long that is
// while a machine is controlled. While none is, no longer than a minute: no finger stays on a key
// for a minute, the listening itself ends by then, and nothing of the keyboard is kept by a
// program that controls nothing.
//
// By their USB numbers: which keys, and nothing else. On the interface thread.
class KeysKept : public QObject {
    Q_OBJECT

public:
    // `forgetAfterMs`: for how long a key is remembered while no machine is controlled.
    explicit KeysKept(int forgetAfterMs = 60'000, QObject* parent = nullptr);

    // A key went down and was kept from Windows.
    void keep(std::uint16_t usage);
    // It was heard to go up, by whoever; or it was seen to go down anew, so it had gone up.
    void letGo(std::uint16_t usage);
    bool isIn(std::uint16_t usage) const { return m_down.contains(usage); }
    bool isEmpty() const { return m_down.empty(); }
    const std::set<std::uint16_t>& all() const { return m_down; }

    // A window holds keyboard and mouse of a machine from now on, and no longer: while one does,
    // nothing is forgotten for the time it took.
    void controlBegan();
    void controlEnded();

    // Something pressed from here may still be down on `machine` (by its key on the wall: Live::leftDown), or not any
    // more (keyboard and mouse were taken anew there). One thing for the whole program, as what is down here is: kept
    // however that machine was left, and known in every window, until then (the outside review of 0.2.1, 4.12: a
    // window that showed another machine forgot it, and keys from elsewhere went beside what was still down).
    // `mark`: which machine the key's tile was at as it was pressed (MachineActions::markOf: the machine the wall named
    // there, and where it is reached), so that a tile pointed at another machine is not held to what is down on the
    // one before, and keyboard and mouse taken on the one now there do not make the one before known to be clear (the
    // outside re-check of 0.2.1, n4.5). Empty: not known, which is taken for any (warned of rather than not).
    void setMayBeDown(const QString& machine, const QString& mark, bool mayBe);
    bool mayBeDownOn(const QString& machine, const QString& mark = {}) const;

signals:
    void changed();

private:
    void forgetLater();

    std::set<std::uint16_t> m_down;
    // Each as the key of a machine's tile and the machine's mark.
    std::vector<std::pair<QString, QString>> m_mayBeDown;
    int m_controlling = 0;
    QTimer m_forget;
};

} // namespace qkvm::ui
