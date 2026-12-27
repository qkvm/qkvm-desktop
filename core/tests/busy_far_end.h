#pragma once

#include <memory>
#include <utility>

#include <QByteArray>
#include <QHostAddress>
#include <QObject>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

// A far end that reads nothing while it sends a picture, as a server with one thread for both: a relay between the
// program and a server by hand (amt_by_hand.h, vnc_by_hand.h), for raw lines on this PC's loopback address.
//
// * What the server says goes on to the program: a picture (anything of `pictureBytes` and more) in two halves,
//   `busyMs` apart, and between them, and for `restMs` after the second, nothing is taken from the program's line. It
//   lies with Windows then, as at any far end that has not read yet, and is gone with a line that is reset.
// * What the program says goes on to the server, and is kept (`read`): that is what this far end has read, also where
//   the server by hand, whose own line ends with the program's, had not come to it.
// * `keepsTheAnswers`: from then on nothing the server says goes on to the program.
namespace qkvm::core::testing {

class BusyFarEnd : public QObject {
public:
    explicit BusyFarEnd(quint16 server) : m_server(server)
    {
        m_front.listen(QHostAddress::LocalHost);
        connect(&m_front, &QTcpServer::pendingConnectionAvailable, this, [this] {
            while (QTcpSocket* const line = m_front.nextPendingConnection()) {
                take(line);
            }
        });
    }

    quint16 port() const { return m_front.serverPort(); }
    // In the middle of a picture: half of it has gone, and nothing is read.
    bool isSending() const { return m_sending; }

    int busyMs = 150;
    int restMs = 50;
    bool keepsTheAnswers = false;
    int open = 0;
    QByteArray read; // of every line, in its order

    // RFB's event of a key that goes down or comes up.
    static QByteArray keyEvent(quint32 keysym, bool down)
    {
        QByteArray event("\x04\0\0\0", 4);
        event[1] = down ? 1 : 0;
        for (const int shift : {24, 16, 8, 0}) {
            event.append(static_cast<char>(keysym >> shift & 0xFFU));
        }
        return event;
    }

private:
    static constexpr qsizetype pictureBytes = 8192;
    struct Line {
        QPointer<QTcpSocket> program;
        QPointer<QTcpSocket> server;
        QByteArray fromTheServer;
        bool busy = false;
    };

    void take(QTcpSocket* program)
    {
        ++open;
        auto* const server = new QTcpSocket(program); // NOLINT(cppcoreguidelines-owning-memory): its line's own
        auto line = std::make_shared<Line>();
        line->program = program;
        line->server = server;
        connect(program, &QTcpSocket::readyRead, this, [this, line] { toTheServer(*line); });
        connect(server, &QTcpSocket::connected, this, [this, line] { toTheServer(*line); });
        connect(server, &QTcpSocket::readyRead, this, [this, line] { toTheProgram(line); });
        connect(server, &QTcpSocket::disconnected, program, [program] { program->disconnectFromHost(); });
        connect(program, &QTcpSocket::disconnected, this, [this, program, line] {
            --open;
            if (line->server != nullptr) {
                line->server->disconnectFromHost(); // (behind what was read)
            }
            program->deleteLater();
        });
        server->connectToHost(QHostAddress::LocalHost, m_server);
    }

    void toTheServer(Line& line)
    {
        if (!line.busy && line.program != nullptr && line.server != nullptr &&
            line.server->state() == QAbstractSocket::ConnectedState) {
            const QByteArray said = line.program->readAll();
            read += said;
            line.server->write(said);
        }
    }

    void toTheProgram(const std::shared_ptr<Line>& line)
    {
        if (line->server != nullptr) {
            line->fromTheServer += line->server->readAll();
        }
        if (line->busy || line->program == nullptr || line->fromTheServer.isEmpty()) {
            return;
        }
        QByteArray said = std::exchange(line->fromTheServer, {});
        if (keepsTheAnswers) {
            return;
        }
        if (said.size() < pictureBytes) {
            line->program->write(said);
            return;
        }
        line->busy = true;
        m_sending = true;
        line->program->setReadBufferSize(1); // (Qt takes no more from Windows than that)
        line->program->write(said.first(said.size() / 2));
        QTimer::singleShot(busyMs, this, [this, line, rest = said.sliced(said.size() / 2)] {
            m_sending = false;
            if (line->program != nullptr) {
                line->program->write(rest);
            }
            QTimer::singleShot(restMs, this, [this, line] {
                line->busy = false;
                if (line->program != nullptr) {
                    line->program->setReadBufferSize(0);
                    toTheServer(*line);
                }
                toTheProgram(line);
            });
        });
    }

    quint16 m_server;
    QTcpServer m_front;
    bool m_sending = false;
};

} // namespace qkvm::core::testing
