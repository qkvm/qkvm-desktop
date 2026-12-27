#include <qkvm/core/calls_out.h>

#include <QPointer>
#include <QThread>
#include <QTimer>

namespace qkvm::core {

struct CallsOut::State {
    int open = 0;                                     // calls out of it that have not come back
    int loop = QThread::currentThread()->loopLevel(); // how deep in loops of events it was made
    bool letGo = false;
    QPointer<QObject> goes; // it, let go of under one of its own calls: it goes once the first of them has come back
};

CallsOut::CallsOut() : m_state(std::make_shared<State>()) {}

CallsOut::Open::Open(const CallsOut& its) : m_state(its.m_state)
{
    ++m_state->open;
}

CallsOut::Open::~Open()
{
    if (--m_state->open == 0 && m_state->goes != nullptr) {
        // (Asked for from here and not where it was let go of: a deleteLater() goes with the loop of events it was
        // asked for in, which may have been one that was begun under this very call.)
        m_state->goes->deleteLater();
    }
}

bool CallsOut::isAtRest() const
{
    return m_state->open == 0 && QThread::currentThread()->loopLevel() <= m_state->loop;
}

bool CallsOut::wasLetGo() const
{
    return m_state->letGo;
}

void CallsOut::letGo(std::unique_ptr<QObject> driver) const
{
    m_state->letGo = true;
    if (driver == nullptr || isAtRest()) {
        return; // (it goes here, with what holds it)
    }
    QObject* const goes = driver.release();
    if (m_state->open > 0) {
        m_state->goes = goes;
        return;
    }
    // Not known what this deeper loop was begun under: looked at again until it has ended.
    auto* const again = new QTimer(goes); // NOLINT(cppcoreguidelines-owning-memory): the driver's, and goes with it
    QObject::connect(again, &QTimer::timeout, goes, [its = *this, goes] {
        if (its.isAtRest()) {
            goes->deleteLater();
        }
    });
    again->start(25);
}

} // namespace qkvm::core
