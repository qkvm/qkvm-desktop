#include "keys_kept.h"

#include <algorithm>

namespace qkvm::ui {

KeysKept::KeysKept(int forgetAfterMs, QObject* parent) : QObject(parent)
{
    m_forget.setSingleShot(true);
    m_forget.setInterval(forgetAfterMs);
    connect(&m_forget, &QTimer::timeout, this, [this] {
        // An "up" that has not come by now is not waited for any longer.
        if (!m_down.empty()) {
            m_down.clear();
            emit changed();
        }
    });
}

void KeysKept::keep(std::uint16_t usage)
{
    if (usage != 0 && m_down.insert(usage).second) {
        forgetLater();
        emit changed();
    }
}

void KeysKept::letGo(std::uint16_t usage)
{
    if (m_down.erase(usage) > 0) {
        if (m_down.empty()) {
            m_forget.stop();
        }
        emit changed();
    }
}

namespace {

// Of one machine's tile: the same mark, or one of them not known.
bool sameMark(const QString& one, const QString& other)
{
    return one.isEmpty() || other.isEmpty() || one == other;
}

} // namespace

bool KeysKept::mayBeDownOn(const QString& machine, const QString& mark) const
{
    return std::ranges::any_of(m_mayBeDown, [&](const std::pair<QString, QString>& one) {
        return one.first == machine && sameMark(one.second, mark);
    });
}

void KeysKept::setMayBeDown(const QString& machine, const QString& mark, bool mayBe)
{
    if (machine.isEmpty()) {
        return;
    }
    if (mayBe) {
        if (!mayBeDownOn(machine, mark)) {
            m_mayBeDown.emplace_back(machine, mark);
            emit changed();
        }
        return;
    }
    const auto gone = std::ranges::remove_if(m_mayBeDown, [&](const std::pair<QString, QString>& one) {
        return one.first == machine && sameMark(one.second, mark);
    });
    if (!gone.empty()) {
        m_mayBeDown.erase(gone.begin(), gone.end());
        emit changed();
    }
}

void KeysKept::controlBegan()
{
    ++m_controlling;
    m_forget.stop();
}

void KeysKept::controlEnded()
{
    if (m_controlling > 0) {
        --m_controlling;
    }
    forgetLater();
}

void KeysKept::forgetLater()
{
    // (From when the last window gave them back, and not anew with every key that is let go.)
    if (m_controlling == 0 && !m_down.empty() && !m_forget.isActive()) {
        m_forget.start();
    }
}

} // namespace qkvm::ui
