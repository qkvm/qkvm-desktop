#pragma once

#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace qkvm::core::testing {

// Stands between the program and a server, and passes on what each says to the other. While it
// holds, whoever calls is let in and gets no further: the line to the server is made, and what the
// caller said meanwhile is passed on, only when the test lets it through. Or everything takes it a while, each way.
class SlowWay : public QObject {
public:
    // `at`: an address of this PC's own.
    explicit SlowWay(const QHostAddress& at = QHostAddress(QHostAddress::LocalHost))
    {
        m_door.listen(at, 0);
        connect(&m_door, &QTcpServer::pendingConnectionAvailable, this, [this] { take(); });
    }

    // (Not where this PC has no such address.)
    bool isThere() const { return m_door.isListening(); }
    QString address() const
    {
        const bool six = m_door.serverAddress().protocol() == QAbstractSocket::IPv6Protocol;
        return (six ? QStringLiteral("https://[::1]:%1") : QStringLiteral("https://127.0.0.1:%1"))
            .arg(m_door.serverPort());
    }

    // Lets through whoever was held up, and says how many of them were still waiting.
    int letThrough()
    {
        holds = false;
        int waiting = 0;
        for (const auto& way : m_ways) {
            if (!way->open && way->caller->state() == QAbstractSocket::ConnectedState) {
                goOn(*way);
                ++waiting;
            }
        }
        return waiting;
    }

    // Closes on whoever is held up.
    void cutOff()
    {
        for (const auto& way : m_ways) {
            if (!way->open) {
                way->caller->abort();
            }
        }
    }

    // How many wait at the door now; and how many are still there of all who came, let through or not.
    int waiting() const
    {
        int count = 0;
        for (const auto& way : m_ways) {
            count += !way->open && way->caller->state() == QAbstractSocket::ConnectedState ? 1 : 0;
        }
        return count;
    }
    int callers() const
    {
        int count = 0;
        for (const auto& way : m_ways) {
            count += way->caller->state() == QAbstractSocket::ConnectedState ? 1 : 0;
        }
        return count;
    }

    // All who ever called.
    qsizetype came() const { return static_cast<qsizetype>(m_ways.size()); }

    // The port of the server behind it, for whoever calls from now on.
    quint16 to = 0;
    bool holds = false;
    int delayMs = 0;
    // Told each piece a caller says, as it came off its line, before it is passed on.
    std::function<void(const QByteArray&)> hears;

private:
    struct Way {
        // What is on its way, as it came: each timer takes the first, whichever it was for. (Before the sockets, which
        // say that they are over as they go.)
        QList<std::function<void()>> later;
        QTcpSocket* caller = nullptr; // the door's own
        QTcpSocket onward;
        bool open = false;
    };

    // Now, or once the way has taken its time over it.
    void inItsTime(Way& way, std::function<void()> what) const
    {
        if (delayMs == 0) {
            what();
            return;
        }
        way.later.append(std::move(what));
        QTimer::singleShot(delayMs, Qt::PreciseTimer, &way.onward, [&way] { way.later.takeFirst()(); });
    }

    void goOn(Way& way) const
    {
        way.open = true;
        way.onward.connectToHost(QHostAddress::LocalHost, to);
        way.onward.write(way.caller->readAll());
    }

    void take()
    {
        while (QTcpSocket* caller = m_door.nextPendingConnection()) {
            Way& way = *m_ways.emplace_back(std::make_unique<Way>());
            way.caller = caller;
            connect(caller, &QTcpSocket::readyRead, &way.onward, [this, &way] {
                if (way.open) {
                    const QByteArray piece = way.caller->readAll();
                    if (hears) {
                        hears(piece);
                    }
                    inItsTime(way, [&way, said = piece] { way.onward.write(said); });
                }
            });
            connect(&way.onward, &QTcpSocket::readyRead, caller,
                    [this, &way] { inItsTime(way, [&way, said = way.onward.readAll()] { way.caller->write(said); }); });
            connect(caller, &QTcpSocket::disconnected, &way.onward,
                    [this, &way] { inItsTime(way, [&way] { way.onward.disconnectFromHost(); }); });
            connect(&way.onward, &QTcpSocket::disconnected, caller,
                    [this, &way] { inItsTime(way, [&way] { way.caller->disconnectFromHost(); }); });
            if (!holds) {
                goOn(way);
            }
        }
    }

    QTcpServer m_door;
    std::vector<std::unique_ptr<Way>> m_ways;
};

} // namespace qkvm::core::testing
