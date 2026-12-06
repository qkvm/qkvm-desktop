#pragma once

#include <functional>
#include <utility>

#include <QByteArray>
#include <QCoreApplication>
#include <QEvent>
#include <QList>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QThread>

// Holds this thread, `ms` long, at the first event of the kind `at` that is sent on this thread to a question at
// `path`: where a loaded PC may take the interface off its core while the question is asked. Its reply's bound at
// that moment (readBufferSize) is kept, and `then` is called at the end of the hold. Where `until` is given, it is
// asked at the start of each hold for what that hold waits for: it goes on past `ms`, to the moment that says yes or
// ten seconds have gone, so that what is to come meanwhile comes on a loaded PC too, however late its thread is. Qt
// 6.12 sends a question two such events in its first moments: the first child Qt gives its reply (ChildAdded: the timer
// of its transfer, made inside get() once Qt's own thread has the question:
// QNetworkReplyHttpImplPrivate::setupTransferTimeout), and the first word whoever asked says to it
// (DynamicPropertyChange: a property set). A word of one name alone, where `property` names one (as "wentOut":
// DeviceAsker::sendOut sets it once the question went). So `times` questions at that path, each once (a question asked
// anew, as a stream is: kvmd_stream.cpp). (test_device_asker, test_kvmd_stream, test_server_client: outside review of
// 0.2.1.)
namespace qkvm::core::testing {

class HeldAt final : public QObject {
public:
    HeldAt(QEvent::Type at, QString path, int ms, std::function<void()> then = {}, QByteArray property = {},
           int times = 1, std::function<std::function<bool()>()> until = {})
        : m_at(at), m_path(std::move(path)), m_ms(ms), m_then(std::move(then)), m_property(std::move(property)),
          m_times(times), m_until(std::move(until))
    {
        QCoreApplication::instance()->installEventFilter(this);
    }
    ~HeldAt() override { QCoreApplication::instance()->removeEventFilter(this); }
    HeldAt(const HeldAt&) = delete;
    HeldAt& operator=(const HeldAt&) = delete;
    HeldAt(HeldAt&&) = delete;
    HeldAt& operator=(HeldAt&&) = delete;

    bool held = false;     // at least once
    int heldTimes = 0;     // how often
    qint64 boundThen = -1; // at the first hold

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (heldTimes < m_times && event->type() == m_at) {
            const auto* reply = qobject_cast<QNetworkReply*>(watched);
            const auto* change = dynamic_cast<const QDynamicPropertyChangeEvent*>(event);
            const bool named = m_property.isEmpty() || (change != nullptr && change->propertyName() == m_property);
            if (reply != nullptr && named && reply->url().path() == m_path && !m_heldOnes.contains(reply)) {
                m_heldOnes.append(reply);
                if (!held) {
                    boundThen = reply->readBufferSize();
                }
                held = true;
                ++heldTimes;
                const std::function<bool()> enough = m_until ? m_until() : std::function<bool()>();
                QThread::msleep(static_cast<unsigned long>(m_ms));
                for (int more = 0; enough && !enough() && more < 500; ++more) {
                    QThread::msleep(20);
                }
                if (m_then) {
                    m_then();
                }
            }
        }
        return false;
    }

private:
    QEvent::Type m_at;
    QString m_path;
    int m_ms;
    std::function<void()> m_then;
    QByteArray m_property;
    int m_times;
    std::function<std::function<bool()>()> m_until;
    // Each question once: a reply gets more than one child. Held by a guarded pointer, as a reply let go of may leave
    // its place in memory to the next one made, a question asked anew among them (seen: a stream's second question
    // not held, as one held before).
    QList<QPointer<const QObject>> m_heldOnes;
};

} // namespace qkvm::core::testing
