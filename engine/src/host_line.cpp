#include "host_line.h"

#include <utility>

namespace qkvm::engine {

HostLine::HostLine(Host host) : m_host(std::move(host)) {}

HostLine::Telling::Telling(HostLine& line) : m_line(nullptr)
{
    const std::lock_guard guard(line.m_lock);
    if (!line.m_cut) {
        ++line.m_telling;
        m_line = &line;
    }
}

HostLine::Telling::~Telling()
{
    if (m_line == nullptr) {
        return;
    }
    const std::lock_guard guard(m_line->m_lock);
    if (--m_line->m_telling == 0) {
        m_line->m_none.notify_all();
    }
}

void HostLine::somethingNew()
{
    if (!m_host.somethingNew) {
        return;
    }
    if (const Telling telling(*this); telling) {
        m_host.somethingNew();
    }
}

void HostLine::somethingUrgent()
{
    if (!m_host.somethingUrgent) {
        somethingNew();
        return;
    }
    if (const Telling telling(*this); telling) {
        m_host.somethingUrgent();
    }
}

void HostLine::fault(Fault fault)
{
    if (!m_host.fault) {
        return;
    }
    if (const Telling telling(*this); telling) {
        m_host.fault(fault);
    }
}

void HostLine::cut()
{
    std::unique_lock guard(m_lock);
    m_cut = true;
    m_none.wait(guard, [this] { return m_telling == 0; });
}

} // namespace qkvm::engine
