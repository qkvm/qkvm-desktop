#include "last_end.h"

#include <system_error>
#include <thread>
#include <utility>

#include <windows.h>

#include <qkvm/base/write_under_way.h>

namespace qkvm::ui {

LastEnd::LastEnd(std::chrono::milliseconds within, std::function<void(int)> end, std::chrono::milliseconds writing)
    : m_within(within), m_writing(writing),
      m_end(end ? std::move(end) : [](int code) { TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code)); })
{}

LastEnd::~LastEnd()
{
    if (!m_code) {
        return;
    }
    try {
        std::thread([within = m_within, writing = m_writing, end = std::move(m_end), code = *m_code] {
            std::this_thread::sleep_for(within);
            const auto until = std::chrono::steady_clock::now() + writing;
            while (base::WriteUnderWay::any() && std::chrono::steady_clock::now() < until) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            end(code);
        }).detach();
    } catch (const std::system_error&) { // NOLINT(bugprone-empty-catch): Windows gives no thread: it ends as Qt ends
    }
}

int LastEnd::with(int code)
{
    m_code = code;
    return code;
}

} // namespace qkvm::ui
