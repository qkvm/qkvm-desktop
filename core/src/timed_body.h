#pragma once

#include <algorithm>
#include <functional>
#include <utility>

#include <QByteArray>
#include <QIODevice>

namespace qkvm::core {

// The body of a question that goes out by a time (DeviceAsker::Ask::outBy), over HTTPS. Qt comes for it once its line
// is up, what that line showed was looked at and whatever was asked on it before is answered, and writes it with the
// question's head: the last step in which anything of this program's has a word, and nothing waits after it. One that
// may not go any more by then gives nothing: its question is ended there (whoever hears `doesNotGo`), and a head
// without its body asks for nothing.
class TimedBody final : public QIODevice {
public:
    TimedBody(QByteArray bytes, std::function<bool()> mayGo, QObject* parent)
        : QIODevice(parent), m_bytes(std::move(bytes)), m_mayGo(std::move(mayGo))
    {
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    }

    qint64 size() const override { return m_bytes.size(); }
    // (Not once it has begun to go: it goes once, and what Qt would send a second time is no more looked at.)
    bool seek(qint64 at) override
    {
        if (m_begun) {
            return false;
        }
        m_at = at;
        return QIODevice::seek(at);
    }
    bool hasBegun() const { return m_begun; }

    std::function<void()> goes; // told as its first bytes are handed over
    std::function<void()> doesNotGo;

protected:
    qint64 readData(char* to, qint64 most) override
    {
        if (!m_begun && !m_mayGo()) {
            if (doesNotGo) {
                doesNotGo();
            }
            return 0;
        }
        if (!std::exchange(m_begun, true) && goes) {
            goes();
        }
        const qint64 now = std::min(most, m_bytes.size() - m_at);
        std::copy_n(m_bytes.constData() + m_at, now, to);
        m_at += now;
        return now;
    }
    qint64 writeData(const char* /*from*/, qint64 /*most*/) override { return -1; }

private:
    QByteArray m_bytes;
    std::function<bool()> m_mayGo;
    qint64 m_at = 0;
    bool m_begun = false;
};

} // namespace qkvm::core
