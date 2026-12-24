// The lines to a qKVM server over plain HTTP by themselves (ServerLines): where they go, and when one is kept. What
// goes on them, and what does not, is test_server_hold's.
#include <cstddef>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include <QElapsedTimer>
#include <QHostAddress>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QUrl>

#include <qkvm/base/result.h>

#include "own_line_reply.h"
#include "server_lines.h"
#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::OwnLineReply;
using core::ServerLines;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::StandIn;

namespace {

QNetworkRequest to(const QUrl& address, const QString& path, int limitMs = 5000)
{
    QNetworkRequest request(address.resolved(QUrl(path)));
    request.setTransferTimeout(limitMs);
    request.setRawHeader("X-QKVM"_ba, "1"_ba);
    return request;
}

// Lines to `address` that take whatever says it is well for a qKVM.
std::unique_ptr<ServerLines> linesTo(const QUrl& address)
{
    return std::make_unique<ServerLines>(
        address,
        [](const base::Result<QByteArray>& answer) -> ServerLines::Judged {
            if (answer.ok() && answer.value().contains("\"ok\"")) {
                return {std::nullopt, true};
            }
            return {OwnLineReply::Unsent{base::Error{"no_qkvm", "It is none."}, true}, false};
        },
        nullptr);
}

} // namespace

class TestServerLines : public QObject {
    Q_OBJECT

private slots:
    // A server's name found at several addresses, one of which leads nowhere: the next is called without waiting for
    // that one, and what answered is called first after that.
    void aNameIsCalledAtItsNextAddressWithoutWaitingForTheFirst()
    {
        StandIn server([](const Asked&) { return Answered{200, "{}"}; });
        server.keepsLines = true;
        QUrl address(server.address());
        address.setHost(u"qkvm.test"_s);
        const auto lines = linesTo(address);
        int lookedUp = 0;
        lines->lookUpBy(
            [&lookedUp](const QString& name, QObject*, const std::function<void(const QList<QHostAddress>&)>& heard) {
                ++lookedUp;
                heard(name == "qkvm.test"_L1 ? QList{QHostAddress(u"127.0.0.77"_s), QHostAddress(u"127.0.0.1"_s)}
                                             : QList<QHostAddress>());
            });
        for (const int within : {1500, ServerLines::nextAddressAfterMs - 50}) {
            QElapsedTimer clock;
            clock.start();
            const QPointer<OwnLineReply> reply(lines->get(to(address, u"/api/v1/wall"_s)));
            QVERIFY(core::testing::turnUntil([&] { return reply->isFinished(); }, 8000));
            QCOMPARE(reply->error(), QNetworkReply::NoError);
            QVERIFY2(clock.elapsed() < within, qPrintable(QString::number(clock.elapsed())));
            QCOMPARE(server.asked.constLast().headers.value("host"), "qkvm.test:" + QByteArray::number(address.port()));
            lines->letGoOfWhatIsKept();
        }
        QCOMPARE(lookedUp, 2);
        QCOMPARE(server.proofs.size(), 2);
    }

    void aNameThatIsNowhereIsToldAsThat()
    {
        const QUrl address(u"http://qkvm.test:18080/"_s);
        const auto lines = linesTo(address);
        lines->lookUpBy(
            [](const QString&, QObject*, const std::function<void(const QList<QHostAddress>&)>& heard) { heard({}); });
        const QPointer<OwnLineReply> reply(lines->get(to(address, u"/api/v1/wall"_s)));
        QVERIFY(core::testing::turnUntil([&] { return reply->isFinished(); }, 5000));
        QCOMPARE(reply->error(), QNetworkReply::HostNotFoundError);
        QCOMPARE(reply->errorString(), u"Host qkvm.test not found"_s);
    }

    // A server that is not reached for one question is told to all that only ask and have waited as long, in one turn.
    // Told each by its own call, the others were taken back by whoever heard the first, and the wall said that contact
    // was lost only after twice the time. Not to one asked later, which is taken back and asked anew where a server
    // answers by then; nor to what sends something or asks what answers there now: those have calls of their own. And a
    // call whose question is gone says nothing of those asked since.
    void aServerThatIsNotReachedIsToldToAllThatWaitToAsk()
    {
        const QUrl address(u"http://qkvm.test:18080/"_s);
        const auto lines = linesTo(address);
        using Heard = std::function<void(const QList<QHostAddress>&)>;
        std::vector<std::pair<QPointer<QObject>, Heard>> calls;
        lines->lookUpBy(
            [&calls](const QString&, QObject* context, const Heard& heard) { calls.emplace_back(context, heard); });
        const auto asked = [&](const QString& path) {
            return QPointer<OwnLineReply>(lines->get(to(address, path, 30'000)));
        };
        const auto called = [&](std::size_t number) {
            return core::testing::turnUntil([&] { return calls.size() == number; }, 5000);
        };

        std::unique_ptr<OwnLineReply> gone(lines->get(to(address, u"/api/v1/wall"_s, 30'000)));
        QVERIFY(called(1));
        gone.reset();
        const QPointer<OwnLineReply> picture = asked(u"/api/v1/devices/pc/snapshot"_s);
        const QPointer<OwnLineReply> status = asked(u"/api/v1/status"_s);
        const QPointer<OwnLineReply> order(
            lines->send("POST"_ba, to(address, u"/api/v1/devices/pc/actions"_s, 30'000), "{}"_ba));
        const QPointer<OwnLineReply> now(lines->whatItIsNow(to(address, u"/healthz"_s, 30'000)));
        QVERIFY(called(5));
        QTest::qWait(ServerLines::togetherMs + 100);
        const QPointer<OwnLineReply> later = asked(u"/api/v1/devices"_s);
        QVERIFY(called(6));

        calls[0].second({});
        QTest::qWait(100);
        QVERIFY(!picture->isFinished() && !status->isFinished() && !order->isFinished() && !now->isFinished());

        calls[1].second({});
        QVERIFY(core::testing::turnUntil([&] { return picture->isFinished(); }, 5000));
        QVERIFY(status->isFinished());
        QCOMPARE(picture->error(), QNetworkReply::HostNotFoundError);
        QCOMPARE(status->error(), QNetworkReply::HostNotFoundError);
        QTest::qWait(100);
        QVERIFY(calls[2].first.isNull()); // (and nothing more is called for it)
        QCOMPARE(calls.size(), 6U);
        QVERIFY(!order->isFinished() && !now->isFinished() && !later->isFinished());
        calls[5].second({});
        QVERIFY(core::testing::turnUntil([&] { return later->isFinished(); }, 5000));

        calls[4].second({});
        QVERIFY(core::testing::turnUntil([&] { return now->isFinished(); }, 5000));
        QVERIFY(!order->isFinished());
        calls[3].second({});
        QVERIFY(core::testing::turnUntil([&] { return order->isFinished(); }, 5000));
        QCOMPARE(order->error(), QNetworkReply::HostNotFoundError);

        // The same where it is the question for what answers there now that is not reached.
        const QPointer<OwnLineReply> again(lines->whatItIsNow(to(address, u"/healthz"_s, 30'000)));
        const QPointer<OwnLineReply> look = asked(u"/api/v1/status"_s);
        QVERIFY(called(8));
        calls[6].second({});
        QVERIFY(core::testing::turnUntil([&] { return again->isFinished(); }, 5000));
        QVERIFY(look->isFinished());
    }

    // A line that was let in and fell before what answers there said what it is ends its own question alone: the server
    // is there, and the others have lines of their own.
    void aLineThatFallsAsItIsProvenEndsItsOwnQuestionAlone()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QUrl address(u"http://127.0.0.1:%1/"_s.arg(server.serverPort()));
        const auto lines = linesTo(address);
        const QPointer<OwnLineReply> first(lines->get(to(address, u"/api/v1/status"_s, 30'000)));
        QVERIFY(core::testing::turnUntil([&] { return server.hasPendingConnections(); }, 5000));
        QTcpSocket* const itsLine = server.nextPendingConnection();
        QVERIFY(core::testing::turnUntil([&] { return itsLine->bytesAvailable() > 0; }, 5000)); // (asked what it is)
        const QPointer<OwnLineReply> second(lines->get(to(address, u"/api/v1/wall"_s, 30'000)));
        QVERIFY(core::testing::turnUntil([&] { return server.hasPendingConnections(); }, 5000));
        QTcpSocket* const other = server.nextPendingConnection();
        QVERIFY(core::testing::turnUntil([&] { return other->bytesAvailable() > 0; }, 5000));

        itsLine->abort();
        QVERIFY(core::testing::turnUntil([&] { return first->isFinished(); }, 5000));
        QTest::qWait(100);
        QVERIFY(!second->isFinished());
        other->abort();
        QVERIFY(core::testing::turnUntil([&] { return second->isFinished(); }, 5000));
    }

    // The answer to a name's lookup that was on its way as its call ended, or as all of this did, is heard no more: no
    // line is made for it, and nothing that has gone is asked.
    void aLookupAnsweredAfterItsCallWasLetGoOfIsHeardNoMore()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QUrl address(u"http://qkvm.test:%1/"_s.arg(server.serverPort()));
        auto lines = linesTo(address);
        using Heard = std::function<void(const QList<QHostAddress>&)>;
        std::vector<std::pair<QPointer<QObject>, Heard>> calls;
        lines->lookUpBy(
            [&calls](const QString&, QObject* context, const Heard& heard) { calls.emplace_back(context, heard); });
        const auto called = [&](std::size_t number) {
            return core::testing::turnUntil([&] { return calls.size() == number; }, 5000);
        };
        const QPointer<OwnLineReply> one(lines->get(to(address, u"/api/v1/status"_s, 30'000)));
        const QPointer<OwnLineReply> two(lines->get(to(address, u"/api/v1/wall"_s, 30'000)));
        QVERIFY(called(2));
        calls[0].second({});
        QVERIFY(!calls[1].first.isNull()); // (it goes a turn later)
        calls[1].second({QHostAddress(QHostAddress::LocalHost)});
        QTest::qWait(300);
        QVERIFY(one->isFinished() && two->isFinished());
        QVERIFY(!server.hasPendingConnections());

        lines->get(to(address, u"/api/v1/status"_s, 30'000));
        QVERIFY(called(3));
        lines.reset();
        QVERIFY(!calls[2].first.isNull());
        calls[2].second({QHostAddress(QHostAddress::LocalHost)});
        QTest::qWait(300);
        QVERIFY(!server.hasPendingConnections());
    }

    // Contact lost: no line that is there then carries anything more, also one that is under a question still.
    void noLineFromBeforeContactWasLostIsKept()
    {
        StandIn server([](const Asked&) { return Answered{200, "{}"}; });
        server.keepsLines = true;
        const auto lines = linesTo(QUrl(server.address()));
        const auto ask = [&](bool lostMeanwhile) {
            const QPointer<OwnLineReply> reply(lines->get(to(QUrl(server.address()), u"/api/v1/wall"_s)));
            if (lostMeanwhile) {
                QObject::connect(reply, &QNetworkReply::metaDataChanged, reply, [&] { lines->letGoOfWhatIsKept(); });
            }
            return core::testing::turnUntil([&] { return reply->isFinished(); }, 5000) &&
                   reply->error() == QNetworkReply::NoError;
        };
        QVERIFY(ask(false));
        QVERIFY(ask(false));
        QCOMPARE(server.lines, 1);
        lines->letGoOfWhatIsKept();
        QVERIFY(ask(true));
        QCOMPARE(server.lines, 2);
        QVERIFY(ask(false));
        QCOMPARE(server.lines, 3);
        QCOMPARE(server.proofs.size(), 3);
    }

    // Anything that comes on a line kept is an answer to nothing: the line goes, and no question goes on it.
    void aLineThatSpeaksUnaskedIsLetGoOf()
    {
        StandIn server([](const Asked&) { return Answered{200, "{}"}; });
        server.keepsLines = true;
        QTcpSocket* kept = nullptr;
        server.upgrade = [&kept](QTcpSocket* line, const QByteArray&) {
            kept = line;
            return false;
        };
        const auto lines = linesTo(QUrl(server.address()));
        const auto ask = [&] {
            const QPointer<OwnLineReply> reply(lines->get(to(QUrl(server.address()), u"/api/v1/wall"_s)));
            return core::testing::turnUntil([&] { return reply->isFinished(); }, 5000) &&
                   reply->error() == QNetworkReply::NoError && reply->readAll() == "{}";
        };
        QVERIFY(ask());
        QVERIFY(kept != nullptr);
        kept->write("HTTP/1.1 200 OK\r\nContent-Length: 7\r\n\r\nanother");
        QVERIFY(core::testing::turnUntil([&] { return !server.lineOpen(1); }, 1500));
        QVERIFY(ask());
        QCOMPARE(server.lines, 2);
    }
};

QTEST_GUILESS_MAIN(TestServerLines)
#include "test_server_lines.moc"
