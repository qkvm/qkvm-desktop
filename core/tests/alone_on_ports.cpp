#include "alone_on_ports.h"

#include <string>

#include <windows.h>

namespace qkvm::core::testing {

AloneOnPorts::AloneOnPorts(const QString& name)
{
    const std::wstring named = L"Local\\qkvm-tests-" + name.toStdWString();
    m_mutex = CreateMutexW(nullptr, FALSE, named.c_str());
    if (m_mutex != nullptr) {
        const DWORD waited = WaitForSingleObject(m_mutex, 240'000);
        m_isOurs = waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED;
    }
}

AloneOnPorts::~AloneOnPorts()
{
    if (m_isOurs) {
        ReleaseMutex(m_mutex);
    }
    if (m_mutex != nullptr) {
        CloseHandle(m_mutex);
    }
}

} // namespace qkvm::core::testing
