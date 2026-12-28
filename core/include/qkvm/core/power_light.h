#pragma once

#include <optional>

#include <QtGlobal>

namespace qkvm::core {

// Whether the power light that a KVM's power board reads is wired to it, as the looks at that KVM found it (0.6.1). A
// board whose power-LED wires are not connected says "off" of a machine that runs. Beside its picture that shows; but
// once its screen is dark (asleep, or its video cable out), nothing tells it from a machine that is off, and "Restart
// it now" after a mount pressed its power button, which shuts it down. So a light found out beside a picture is
// remembered: at two looks in a row, the second at least `forMs` after the first, since a machine that is shut down
// shows both for a moment too. A look that finds the light on finds it wired, and ends that.
//
// Only that restart goes by it (KvmdDevice::restartForMedia, JetKvmDevice::restartForMedia): "off" is not known then,
// and the machine is reset, which does nothing to one that is off. What it does not reach: a machine whose picture no
// look has seen since the program started, or since its KVM's address or certificate changed. (The web's 0.6.1 has the
// same rule, for the same two kinds of KVM.)
//
// In memory only, and on the interface thread; handed to the next driver of the same KVM (KvmdKept, JetKvmKept).
class PowerLight {
public:
    // What a look found: the light, as the board said it (none: it did not), and whether the machine sent a picture
    // (none: not known). By the driver's clock.
    void seen(std::optional<bool> light, std::optional<bool> picture, qint64 now, int forMs)
    {
        if (light == std::optional<bool>(true)) {
            m_notWired = false;
        }
        if (light != std::optional<bool>(false) || picture != std::optional<bool>(true)) {
            m_outSince.reset();
            return;
        }
        if (!m_outSince) {
            m_outSince = now;
        } else if (now - *m_outSince >= forMs) {
            m_notWired = true;
        }
    }
    // The driver before this one of the same KVM had found it so.
    void foundNotWired() { m_notWired = true; }
    bool notWired() const { return m_notWired; }

private:
    bool m_notWired = false;
    // Since when every look has found it out beside a picture; none: the last one did not.
    std::optional<qint64> m_outSince;
};

} // namespace qkvm::core
