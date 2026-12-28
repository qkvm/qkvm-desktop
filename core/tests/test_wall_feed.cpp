#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSet>
#include <QSignalSpy>
#include <QTest>

#include <qkvm/core/server_client.h>
#include <qkvm/core/wall_feed.h>

#include "stand_in.h"
#include "turns_of_this_thread.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::StandIn;

// The feed that keeps a wall up to date, against a stand-in server.
class TestWallFeed : public QObject {
    Q_OBJECT

private:
    // A wall of so many KVMs, "m1" and so on, at four pictures a second; and how they are.
    static QByteArray wallOf(int machines)
    {
        QJsonArray devices;
        for (int number = 1; number <= machines; ++number) {
            devices.append(QJsonObject{{u"id"_s, u"m%1"_s.arg(number)},
                                       {u"name"_s, u"Machine %1"_s.arg(number)},
                                       {u"host"_s, u"192.168.1.%1"_s.arg(20 + number)},
                                       {u"kind"_s, u"kvmd"_s},
                                       {u"picture"_s, true}});
        }
        return QJsonDocument(QJsonObject{{u"interval"_s, 0.25}, {u"devices"_s, devices}}).toJson();
    }

    static QByteArray statusOf(int machines)
    {
        QJsonObject how;
        for (int number = 1; number <= machines; ++number) {
            how.insert(u"m%1"_s.arg(number), QJsonObject{{u"state"_s, u"online"_s}});
        }
        return QJsonDocument(how).toJson();
    }

    static QHash<QString, int> allOf(int machines)
    {
        QHash<QString, int> shown;
        for (int number = 1; number <= machines; ++number) {
            shown.insert(u"m%1"_s.arg(number), 320);
        }
        return shown;
    }

    // Which machine a picture is asked of.
    static QString machineOf(const Asked& asked) { return QString::fromLatin1(asked.path.split('/').value(4)); }

    // A wall of a KVM, a second KVM and a server, at four pictures a second.
    static constexpr const char* wall = R"({"interval": 0.25, "devices": [
        {"id": "a", "name": "Build server", "host": "192.168.1.21", "kind": "kvmd", "picture": true},
        {"id": "b", "name": "NAS", "host": "192.168.1.22", "kind": "kvmd", "picture": true},
        {"id": "s", "name": "Database server", "host": "192.168.1.71", "kind": "redfish", "picture": false}]})";
    static constexpr const char* status =
        R"({"a": {"state": "online"}, "b": {"state": "no_signal"}, "s": {"state": "online", "picture": false}})";

    static Answered ordinary(const Asked& asked)
    {
        if (asked.path == "/api/v1/wall") {
            return {200, wall};
        }
        if (asked.path == "/api/v1/status") {
            return {200, status};
        }
        return {200, core::testing::aPicture(), "image/jpeg"};
    }

private slots:
    void theWallAndHowItIsAreAskedAtOnce()
    {
        StandIn server(ordinary);
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        QSignalSpy wallChanged(&feed, &core::WallFeed::wallChanged);
        QSignalSpy statusChanged(&feed, &core::WallFeed::statusChanged);
        feed.start();
        QVERIFY(feed.isRunning());
        QTRY_VERIFY(wallChanged.count() >= 1 && statusChanged.count() >= 1);
        QCOMPARE(feed.machines().size(), 3);
        QCOMPARE(feed.machines()[1].name, u"NAS"_s);
        QCOMPARE(feed.status().value(u"b"_s).state, u"no_signal"_s);
        QVERIFY(feed.isInContact());
        // And how it is, again and again.
        QTRY_VERIFY(statusChanged.count() >= 3);
    }

    // The feed has a wall once its place has said one since it was started: an empty one counts, and those of before
    // do not. (Whoever ended what stands at machines that are gone took a feed that had only just been started for a
    // wall with none: last-changes, 1.)
    void aFeedHasAWallOnceItsPlaceHasSaidOneSinceItWasStarted()
    {
        const auto held = std::make_shared<std::atomic<bool>>(true);
        bool empty = true;
        StandIn server([&held, &empty](const Asked& asked) {
            Answered answer = ordinary(asked);
            if (empty && asked.path == "/api/v1/status") {
                answer.body = "{}";
            }
            if (asked.path == "/api/v1/wall") {
                if (empty) {
                    answer.body = R"({"interval": 0.25, "devices": []})";
                }
                answer.held = held;
            }
            return answer;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 60'000);
        QList<bool> toldWithIt;
        connect(&feed, &core::WallFeed::wallChanged, &feed, [&] { toldWithIt.append(feed.hasTheWall()); });
        const QSignalSpy looked(&feed, &core::WallFeed::statusChanged);
        QVERIFY(!feed.hasTheWall());
        // Asked, and not answered yet.
        feed.start();
        QTRY_COMPARE(server.count("/api/v1/wall"), 1);
        QTest::qWait(100);
        QVERIFY(!feed.hasTheWall());
        QVERIFY(toldWithIt.isEmpty());
        // A wall without machines is one. (Whoever is told of a wall is told of one the feed has.)
        held->store(false);
        QTRY_VERIFY(feed.hasTheWall());
        QVERIFY(feed.machines().isEmpty());
        QCOMPARE(toldWithIt, QList<bool>{true});

        // Stopped, it has none; and started again, not before its place has said one, though the machines of before
        // stand there still.
        feed.stop();
        QVERIFY(!feed.hasTheWall());
        empty = false;
        feed.start();
        QTRY_VERIFY(feed.hasTheWall());
        QCOMPARE(feed.machines().size(), 3);
        QTRY_VERIFY(looked.count() >= 1);
        held->store(true);
        const int asked = server.count("/api/v1/wall");
        feed.start(); // (as it runs: begun anew)
        QVERIFY(!feed.hasTheWall());
        QTRY_COMPARE(server.count("/api/v1/wall"), asked + 1);
        QTest::qWait(100);
        QCOMPARE(feed.machines().size(), 3);
        QVERIFY(!feed.hasTheWall());
        held->store(false);
        QTRY_VERIFY(feed.hasTheWall());
        QVERIFY(!toldWithIt.contains(false));
    }

    void afterSomethingWasDoneTheMachinesAreLookedAtSoonerThanAtTheUsualPace()
    {
        StandIn server(ordinary);
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        // (At its usual pace this feed looks once a minute.)
        core::WallFeed feed(client, 60'000);
        const QSignalSpy looked(&feed, &core::WallFeed::statusChanged);
        feed.start();
        QTRY_COMPARE(looked.count(), 1);
        QElapsedTimer since;
        since.start();
        feed.lookAgainSoon();
        // Something else was done meanwhile: that is still one round of looks, not two.
        feed.lookAgainSoon();
        // About a second after, and not at once: what was done takes the machine a moment.
        QTRY_COMPARE_WITH_TIMEOUT(looked.count(), 2, 3000);
        QVERIFY2(since.elapsed() >= 800, qPrintable(QString::number(since.elapsed())));
        QTest::qWait(400);
        QCOMPARE(looked.count(), 2);
        // And about three seconds after.
        QTRY_COMPARE_WITH_TIMEOUT(looked.count(), 3, 5000);
        QVERIFY2(since.elapsed() >= 2900, qPrintable(QString::number(since.elapsed())));
    }

    void aFeedThatIsStoppedLooksNoMore()
    {
        StandIn server(ordinary);
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 60'000);
        const QSignalSpy looked(&feed, &core::WallFeed::statusChanged);
        feed.start();
        QTRY_COMPARE(looked.count(), 1);
        feed.lookAgainSoon();
        feed.stop();
        // Nor is a round begun on one that is stopped.
        feed.lookAgainSoon();
        QTest::qWait(1400);
        QCOMPARE(looked.count(), 1);
        QCOMPARE(server.count("/api/v1/status"), 1);
    }

    void aPlaceThatSaysAMachineHasComeToSomethingIsAskedAtOnceAndOnceForAllItSaidMeanwhile()
    {
        // A place that takes a while over how its machines are.
        StandIn server([](const Asked& asked) {
            Answered answer = ordinary(asked);
            if (asked.path == "/api/v1/status") {
                answer.afterMs = 400;
            }
            return answer;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        // (At its usual pace this feed looks once a minute.)
        core::WallFeed feed(client, 60'000);
        const QSignalSpy looked(&feed, &core::WallFeed::statusChanged);
        const QSignalSpy wallChanged(&feed, &core::WallFeed::wallChanged);
        // Stopped, it asks nothing whatever it is told, and notes nothing for later.
        feed.lookNow();
        QTest::qWait(200);
        QVERIFY(server.asked.isEmpty());
        feed.start();
        QTRY_COMPARE(looked.count(), 1);
        QCOMPARE(server.count("/api/v1/status"), 1);
        QCOMPARE(server.count("/api/v1/wall"), 1);

        // The place says that a machine has come to something: how they are is asked there and
        // then, a minute before the feed's own turn. The list is not: it is the one it was.
        feed.lookNow();
        QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/status"), 2, 1000);
        // It says so three times more while that is being asked. The answer on its way may
        // have been made before any of them: so it is asked once more when that has come, and
        // that is one asking for the three, not three.
        feed.lookNow();
        feed.lookNow();
        feed.lookNow();
        QCOMPARE(server.count("/api/v1/status"), 2);
        QTRY_COMPARE(looked.count(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/status"), 3, 1000);
        QTRY_COMPARE(looked.count(), 3);
        // And then no more, until something is said again.
        QTest::qWait(700);
        QCOMPARE(server.count("/api/v1/status"), 3);
        QCOMPARE(looked.count(), 3);
        QCOMPARE(server.count("/api/v1/wall"), 1);
        QCOMPARE(wallChanged.count(), 1);
        // What was said to a feed that was then stopped is asked for by nobody afterwards: a
        // new start asks everything, once.
        feed.lookNow();
        feed.lookNow();
        feed.stop();
        feed.start();
        QTRY_COMPARE(looked.count(), 4);
        QTest::qWait(700);
        QCOMPARE(looked.count(), 4);
    }

    // The review of the 0.2.1 round, L2: said of one machine (lookNowAt), a server's wall is asked as for any: one ask
    // of how the machines are, which the server answers for the whole wall from its own looks; said while that is
    // asked, it is asked once more when it has come, however often and of whichever machines it was said meanwhile.
    void lookingAtOneMachineOfAServersWallIsOneAskingOfHowTheMachinesAre()
    {
        // (Its second answer of how they are is held, its line kept open, until the test lets it go: the three looks
        // are said while it is outstanding, however fast the PC answers; counting the request at the server proved no
        // more than that it came. The outside re-check of 0.2.1, n3.12.)
        int statusAsked = 0;
        StandIn server([&statusAsked](const Asked& asked) {
            Answered answer = ordinary(asked);
            if (asked.path == "/api/v1/status" && ++statusAsked == 2) {
                answer.streams = true;
            }
            return answer;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 60'000);
        const QSignalSpy looked(&feed, &core::WallFeed::statusChanged);
        // Stopped, it asks nothing, and notes nothing for later.
        feed.lookNowAt(u"a"_s);
        QTest::qWait(200);
        QVERIFY(server.asked.isEmpty());
        feed.start();
        QTRY_COMPARE(looked.count(), 1);
        QCOMPARE(server.count("/api/v1/status"), 1);
        feed.lookNowAt(u"a"_s);
        QTRY_VERIFY(server.isStreaming());
        QCOMPARE(server.count("/api/v1/status"), 2);
        feed.lookNowAt(u"a"_s);
        feed.lookNowAt(u"b"_s);
        feed.lookNowAt(u"a"_s);
        QTest::qWait(300);
        QCOMPARE(server.count("/api/v1/status"), 2);
        QCOMPARE(looked.count(), 1);
        server.endStream();
        QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/status"), 3, 1000);
        QTRY_COMPARE(looked.count(), 3);
        QTest::qWait(700);
        QCOMPARE(server.count("/api/v1/status"), 3);
        QCOMPARE(server.count("/api/v1/wall"), 1);
    }

    // L4 of the fresh review of the 0.4.0 manners: the wall asked for anew while how the machines are is being asked (a
    // tile was edited: a server's live line ended `bye gone`, or it refused 409 machine_changed) has how they are asked
    // once more when that answer has come, as the list is: the answer on its way may have been made before the edit,
    // and say of the tile's machine what was so of the one before (its ports, whether it has several inputs).
    void aWallAskedAnewWhileHowTheMachinesAreIsAskedAsksThatOnceMore()
    {
        // (Its second answer of how they are is held, its line kept open, until the test lets it go: no clock decides
        // which comes first; the fresh review of the round's fixes, L5.)
        int statusAsked = 0;
        StandIn server([&statusAsked](const Asked& asked) {
            Answered answer = ordinary(asked);
            if (asked.path == "/api/v1/status" && ++statusAsked == 2) {
                answer.streams = true;
            }
            return answer;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        // (At its usual pace this feed looks once a minute.)
        core::WallFeed feed(client, 60'000);
        const QSignalSpy looked(&feed, &core::WallFeed::statusChanged);
        feed.start();
        QTRY_COMPARE(looked.count(), 1);
        feed.lookNow();
        QTRY_VERIFY(server.isStreaming());
        // The list at once; how they are once more, when the answer on its way has come.
        feed.askAnew();
        QTRY_COMPARE(server.count("/api/v1/wall"), 2);
        QTest::qWait(300);
        QCOMPARE(server.count("/api/v1/status"), 2);
        QCOMPARE(looked.count(), 1);
        // (The look once more is asked as that answer comes, and may be answered before the test looks.)
        server.endStream();
        QTRY_COMPARE(server.count("/api/v1/status"), 3);
        QTRY_COMPARE(looked.count(), 3);
        // And then no more.
        QTest::qWait(1200);
        QCOMPARE(server.count("/api/v1/status"), 3);
        QCOMPARE(server.count("/api/v1/wall"), 2);
    }

    // 0.4.0 as released: every row of how the machines are says the machine it was found at (`target`). A row of
    // another machine than the wall names at the tile is not taken (its state, ports, inputs and what it can do are
    // that one's: its tile was pointed at it since the wall was fetched), the row taken before stays, and the wall is
    // asked for again; once the wall names the machine there now, the row taken before goes with the wall, and the next
    // row is taken. A row that names none is taken as ever (a server before 0.4.0), and two marks in a shape this
    // program does not know are no machine's, nor a reason to ask for the wall again.
    void aRowOfAnotherMachineThanTheWallNamesAtItsTileIsNotTaken()
    {
        const QString first = u"9f86d081884c7d659a2feaa0c55ad015"_s;
        const QString other = u"0123456789abcdef0123456789abcdef"_s;
        const QString beside = u"fedcba9876543210fedcba9876543210"_s;
        QString wallNamesA = first;
        QString rowNamesA = first;
        QString rowSaysA = u"online"_s;
        QString namesB = beside;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                const QJsonArray devices{
                    QJsonObject{{u"id"_s, u"a"_s}, {u"name"_s, u"Build server"_s}, {u"target"_s, wallNamesA}},
                    QJsonObject{{u"id"_s, u"b"_s}, {u"name"_s, u"NAS"_s}, {u"target"_s, namesB}},
                    QJsonObject{{u"id"_s, u"s"_s}, {u"name"_s, u"Database server"_s}, {u"picture"_s, false}}};
                return Answered{200, QJsonDocument(QJsonObject{{u"interval"_s, 1}, {u"devices"_s, devices}}).toJson()};
            }
            if (asked.path == "/api/v1/status") {
                const QJsonObject rows{{u"a"_s, QJsonObject{{u"state"_s, rowSaysA}, {u"target"_s, rowNamesA}}},
                                       {u"b"_s, QJsonObject{{u"state"_s, u"online"_s}, {u"target"_s, namesB}}},
                                       {u"s"_s, QJsonObject{{u"state"_s, u"online"_s}, {u"picture"_s, false}}}};
                return Answered{200, QJsonDocument(rows).toJson()};
            }
            return Answered{404, R"({"code": "not_found", "message": "Unknown"})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        // (At its usual pace this feed looks once a minute.)
        core::WallFeed feed(client, 60'000);
        const QSignalSpy observed(&feed, &core::WallFeed::statusObserved);
        feed.start();
        QTRY_COMPARE(feed.status().size(), 3);
        QCOMPARE(feed.status().value(u"a"_s).target, first);
        QCOMPARE(server.count("/api/v1/wall"), 1);
        // Its tile pointed at another machine, whose row comes before the wall says so: not taken; the row of the
        // machine the wall names there stays, and the wall is asked for again.
        rowNamesA = other;
        rowSaysA = u"no_signal"_s;
        feed.lookNow();
        QTRY_COMPARE(server.count("/api/v1/wall"), 2);
        QTRY_COMPARE(observed.count(), 2);
        QCOMPARE(feed.status().value(u"a"_s).state, u"online"_s);
        QCOMPARE(feed.status().value(u"a"_s).target, first);
        QVERIFY(feed.status().contains(u"b"_s) && feed.status().contains(u"s"_s));
        // The wall names it now: the row of the one before goes with that wall, before anybody is told of it (and they
        // are told of its going), and how the machine there now is is asked at once and taken.
        wallNamesA = other;
        // (Latched, at every notification of the wall that names the new machine: the first may show the row of the
        // one before beside it, and a later one not; the row taken after it, of the new machine, is no such row. The
        // outside re-check of 0.2.1, n3.10.)
        bool staleRowSeen = false;
        bool newWallSeen = false;
        bool toldWithout = false;
        connect(&feed, &core::WallFeed::wallChanged, this, [&] {
            const bool names = feed.machines().value(0).target == other;
            newWallSeen = newWallSeen || names;
            staleRowSeen = staleRowSeen ||
                           (names && feed.status().contains(u"a"_s) && feed.status().value(u"a"_s).target != other);
        });
        connect(&feed, &core::WallFeed::statusChanged, this, [&] {
            toldWithout = toldWithout || (feed.machines().value(0).target == other && !feed.status().contains(u"a"_s));
        });
        const int rowsAsked = server.count("/api/v1/status");
        feed.lookNow();
        QTRY_COMPARE(server.count("/api/v1/wall"), 3);
        QTRY_COMPARE(feed.machines().value(0).target, other);
        QVERIFY(newWallSeen);
        QVERIFY(!staleRowSeen);
        QVERIFY(toldWithout);
        QTRY_COMPARE(feed.status().value(u"a"_s).state, u"no_signal"_s);
        QCOMPARE(feed.status().value(u"a"_s).target, other);
        QCOMPARE(server.count("/api/v1/status"), rowsAsked + 2);
        QTest::qWait(300);
        QCOMPARE(server.count("/api/v1/wall"), 3);
        QCOMPARE(server.count("/api/v1/status"), rowsAsked + 2);
        // Marks in a shape this program does not know, the same in the wall and in the row: taken (nothing is sent to
        // such a machine, ServerClient), and no reason to ask for the wall again.
        namesB = u"not a mark"_s;
        feed.askAnew();
        QTRY_COMPARE(feed.machines().value(1).target, QString::fromLatin1(core::unknownMark));
        // (A row answered before that wall came, of the wall before, may have asked for it once more.)
        QTest::qWait(300);
        const int walls = server.count("/api/v1/wall");
        const qsizetype looks = observed.count();
        feed.lookNow();
        QTRY_VERIFY(observed.count() > looks);
        QCOMPARE(feed.status().value(u"b"_s).target, QString::fromLatin1(core::unknownMark));
        QCOMPARE(feed.status().value(u"a"_s).target, other);
        QVERIFY(feed.status().contains(u"s"_s));
        QTest::qWait(300);
        QCOMPARE(server.count("/api/v1/wall"), walls);
    }

    // The outside review of 0.2.1, 3.1: a row that names no machine (no `target`, as a server before 0.4.0 answers) is
    // not taken for a tile the wall names one at: it may be of the machine that was there before the server was put to
    // 0.4.0 and the tile pointed elsewhere, or come late from before. The row taken before of the machine there stays,
    // and the wall is asked for again. A tile that gains a mark loses the row it had, which named none, before anybody
    // is told of that wall. A tile the wall names none at takes a row that names none, as ever.
    void aRowThatNamesNoMachineIsNotTakenForATileTheWallNamesOneAt()
    {
        const QString mark = u"9f86d081884c7d659a2feaa0c55ad015"_s;
        QString wallNamesA;
        QString rowNamesA;
        QString rowSaysA = u"online"_s;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                QJsonObject a{{u"id"_s, u"a"_s}, {u"name"_s, u"Build server"_s}};
                if (!wallNamesA.isEmpty()) {
                    a.insert(u"target"_s, wallNamesA);
                }
                const QJsonArray devices{
                    a, QJsonObject{{u"id"_s, u"s"_s}, {u"name"_s, u"Database server"_s}, {u"picture"_s, false}}};
                return Answered{200, QJsonDocument(QJsonObject{{u"interval"_s, 1}, {u"devices"_s, devices}}).toJson()};
            }
            if (asked.path == "/api/v1/status") {
                QJsonObject a{{u"state"_s, rowSaysA}};
                if (!rowNamesA.isEmpty()) {
                    a.insert(u"target"_s, rowNamesA);
                }
                const QJsonObject rows{{u"a"_s, a},
                                       {u"s"_s, QJsonObject{{u"state"_s, u"online"_s}, {u"picture"_s, false}}}};
                return Answered{200, QJsonDocument(rows).toJson()};
            }
            return Answered{404, R"({"code": "not_found", "message": "Unknown"})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        // (At its usual pace this feed looks once a minute.)
        core::WallFeed feed(client, 60'000);
        const QSignalSpy observed(&feed, &core::WallFeed::statusObserved);
        feed.start();
        // A server before 0.4.0: rows that name none, of tiles that name none, taken.
        QTRY_COMPARE(feed.status().size(), 2);
        QCOMPARE(feed.status().value(u"a"_s).state, u"online"_s);
        // The server put to 0.4.0: its wall names the machine at the tile. The row of before goes with that wall,
        // before anybody is told of it; how the machine there is is asked at once (beside the look asked with the
        // wall, which may have been made before it, and so once more), and a row that still names none (made before)
        // is not taken, and has the wall asked for again.
        wallNamesA = mark;
        // (Latched at every notification of the wall that names it, as above: the outside re-check of 0.2.1, n3.10.)
        bool staleRowSeen = false;
        bool newWallSeen = false;
        connect(&feed, &core::WallFeed::wallChanged, this, [&] {
            const bool names = feed.machines().value(0).target == mark;
            newWallSeen = newWallSeen || names;
            staleRowSeen =
                staleRowSeen || (names && feed.status().contains(u"a"_s) && feed.status().value(u"a"_s).target != mark);
        });
        const int walls = server.count("/api/v1/wall");
        const int looks = server.count("/api/v1/status");
        feed.askAnew();
        QTRY_COMPARE(feed.machines().value(0).target, mark);
        QVERIFY(newWallSeen);
        QVERIFY(!staleRowSeen);
        QTRY_VERIFY(server.count("/api/v1/status") >= looks + 2);
        QTRY_VERIFY(server.count("/api/v1/wall") >= walls + 2);
        QTest::qWait(300);
        QVERIFY(!feed.status().contains(u"a"_s));
        QVERIFY(feed.status().contains(u"s"_s));
        // A row of the machine the wall names there: taken.
        rowNamesA = mark;
        feed.lookNow();
        QTRY_COMPARE(feed.status().value(u"a"_s).target, mark);
        // One that names none comes after it (made before; or the server put back): not taken, the row of the machine
        // there stays, and the wall is asked for again.
        rowNamesA.clear();
        rowSaysA = u"no_signal"_s;
        const int wallsNow = server.count("/api/v1/wall");
        const qsizetype seen = observed.count();
        feed.lookNow();
        QTRY_VERIFY(observed.count() > seen);
        QCOMPARE(feed.status().value(u"a"_s).state, u"online"_s);
        QCOMPARE(feed.status().value(u"a"_s).target, mark);
        QTRY_COMPARE(server.count("/api/v1/wall"), wallsNow + 1);
        QVERIFY(feed.status().contains(u"s"_s));
    }

    // 0.4.0 as released: a picture is asked for the machine the wall names at its tile (`&target=`); one that comes
    // once the wall names another machine there is that one's, and is not shown on the tile; and one the server refuses
    // for another machine at the tile (409 machine_changed) is no failure of the machine's: nothing is told of it, the
    // wall is asked for again (ServerClient), and the next picture is of the machine there now.
    void aPictureOfAMachineTheWallNamesAtItsTileNoLongerIsNotShown()
    {
        const QByteArray first = "9f86d081884c7d659a2feaa0c55ad015";
        const QByteArray other = "0123456789abcdef0123456789abcdef";
        QByteArray wallNames = first;
        QByteArray serverHas = first;
        bool slowFirst = true;
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                return Answered{200, R"({"interval": 0.25, "devices": [{"id": "a", "name": "Build server", )"
                                     R"("picture": true, "target": ")" +
                                         wallNames + R"("}]})"};
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200, R"({"a": {"state": "online", "target": ")" + serverHas + R"("}})"};
            }
            const QByteArray named = asked.path.mid(asked.path.indexOf("&target=") + 8);
            if (named != serverHas) {
                return Answered{409, R"({"code": "machine_changed", "message": "Build server is not the machine you )"
                                     R"(saw any more. Nothing was sent: look at it again."})"};
            }
            Answered picture{200, core::testing::aPicture() + named, "image/jpeg"};
            if (std::exchange(slowFirst, false)) {
                picture.held = held;
            }
            return picture;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 60'000);
        // (As the source of a server's wall has it: ServerSource.)
        connect(&client, &core::ServerClient::wallToAskAgain, &feed, &core::WallFeed::askAnew);
        QList<QByteArray> shown;
        QStringList failed;
        connect(&feed, &core::WallFeed::pictureCame, this,
                [&](const QString&, const QByteArray& picture, bool) { shown.append(picture.right(32)); });
        connect(&feed, &core::WallFeed::pictureFailed, this,
                [&](const QString&, const QString& code, const QString&) { failed.append(code); });
        const auto askedFor = [&server](const QByteArray& mark) {
            return std::ranges::count_if(server.asked, [&](const Asked& one) {
                return one.path.startsWith("/api/v1/devices/a/snapshot?") && one.path.endsWith("&target=" + mark);
            });
        };
        feed.setShown({{u"a"_s, 320}});
        feed.start();
        // The first picture is on its way, slowly; the wall names the machine put at the tile meanwhile.
        QTRY_COMPARE(askedFor(first), 1);
        wallNames = other;
        serverHas = other;
        feed.askAnew();
        QTRY_COMPARE(feed.machines().value(0).target, QString::fromLatin1(other));
        held->store(false);
        QTRY_VERIFY(askedFor(other) >= 2);
        QTRY_VERIFY(!shown.isEmpty());
        QVERIFY2(std::ranges::all_of(shown, [&](const QByteArray& one) { return one == other; }),
                 qPrintable(QString::fromLatin1(shown.join(' '))));
        QVERIFY(failed.isEmpty());
        // Its tile pointed elsewhere again before the wall says so: the pictures asked for the machine the wall names
        // are refused, which is told as no failure, and has the wall asked for again.
        const int walls = server.count("/api/v1/wall");
        serverHas = first;
        QTRY_VERIFY(server.count("/api/v1/wall") > walls);
        wallNames = first;
        QTRY_COMPARE(feed.machines().value(0).target, QString::fromLatin1(first));
        const qsizetype before = shown.size();
        QTRY_VERIFY(shown.size() > before);
        QCOMPARE(shown.constLast(), first);
        QVERIFY(failed.isEmpty());
    }

    // A tile pointed at another machine is a tile anew, as the page's buildTiles makes it (the outside review of
    // 0.2.1): what was known of its picture (that one came, a still's age, when the next is due) is the other
    // machine's, and the first picture of the one there now is asked at once, also while the wall's pictures are
    // paused.
    void aTilePointedAtAnotherMachineHasItsFirstPictureAskedAtOnceAlsoWhilePaused()
    {
        const QByteArray first = "9f86d081884c7d659a2feaa0c55ad015";
        const QByteArray other = "0123456789abcdef0123456789abcdef";
        QByteArray wallNames = first;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                return Answered{200, R"({"interval": 3600, "devices": [{"id": "a", "name": "Build server", )"
                                     R"("picture": true, "target": ")" +
                                         wallNames +
                                         R"("}, {"id": "b", "name": "Spare", "picture": true, )"
                                         R"("target": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}]})"};
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200,
                                R"({"a": {"state": "online", "target": ")" + wallNames +
                                    R"("}, "b": {"state": "online", "target": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}})"};
            }
            return Answered{200, core::testing::aPicture(), "image/jpeg"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 60'000);
        const auto askedFor = [&server](const char* machine, const QByteArray& mark) {
            return std::ranges::count_if(server.asked, [&](const Asked& one) {
                return one.path.startsWith("/api/v1/devices/"_ba + machine + "/snapshot?") &&
                       one.path.endsWith("&target=" + mark);
            });
        };
        feed.setPictureEvery(0); // (paused: each tile its first picture, and nothing more)
        feed.setShown({{u"a"_s, 320}, {u"b"_s, 320}});
        feed.start();
        QTRY_COMPARE(askedFor("a", first), 1);
        QTRY_COMPARE(askedFor("b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"), 1);
        QTest::qWait(300);
        QCOMPARE(askedFor("a", first), 1);
        // The wall comes naming another machine at the tile: its first picture asked at once, of that one; the other
        // tile's, not again.
        wallNames = other;
        feed.askAnew();
        QTRY_COMPARE(feed.machines().value(0).target, QString::fromLatin1(other));
        QTRY_COMPARE(askedFor("a", other), 1);
        QTest::qWait(300);
        QCOMPARE(askedFor("b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"), 1);
        QCOMPARE(askedFor("a", other), 1);
        // And a wall that names the same machine there again asks nothing more.
        feed.askAnew();
        QTest::qWait(300);
        QCOMPARE(askedFor("a", other), 1);
    }

    // ...also where the wall names the other machine while the first picture of the one before is still on its way:
    // that picture is not shown, and the first of the one there now is asked as soon as it is back, not a pace later
    // (the outside review of 0.2.1: here an hour, the server's pace while the wall's own is paused). (That picture held
    // by the test until the feed has the wall that names the other: the second re-check of the outside review of 0.2.1,
    // r3.8; it waited 1.5 s before, which a loaded PC can outrun.)
    void aTilePointedAtAnotherMachineWhileItsPictureIsOutHasItsFirstAskedOnceThatIsBack()
    {
        const QByteArray first = "9f86d081884c7d659a2feaa0c55ad015";
        const QByteArray other = "0123456789abcdef0123456789abcdef";
        QByteArray wallNames = first;
        const auto held = std::make_shared<std::atomic<bool>>(true);
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                return Answered{200, R"({"interval": 3600, "devices": [{"id": "a", "name": "Build server", )"
                                     R"("picture": true, "target": ")" +
                                         wallNames + R"("}]})"};
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200, R"({"a": {"state": "online", "target": ")" + wallNames + R"("}})"};
            }
            const QByteArray named = asked.path.mid(asked.path.indexOf("&target=") + 8);
            Answered picture{200, core::testing::aPicture() + named, "image/jpeg"};
            if (named == first) {
                picture.held = held;
            }
            return picture;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 60'000);
        QList<QByteArray> shown;
        connect(&feed, &core::WallFeed::pictureCame, this,
                [&](const QString&, const QByteArray& picture, bool) { shown.append(picture.right(32)); });
        const auto askedFor = [&server](const QByteArray& mark) {
            return std::ranges::count_if(server.asked, [&](const Asked& one) {
                return one.path.startsWith("/api/v1/devices/a/snapshot?") && one.path.endsWith("&target=" + mark);
            });
        };
        feed.setPictureEvery(0);
        feed.setShown({{u"a"_s, 320}});
        feed.start();
        QTRY_COMPARE(askedFor(first), 1);
        wallNames = other;
        feed.askAnew();
        QTRY_COMPARE(feed.machines().value(0).target, QString::fromLatin1(other));
        QCOMPARE(askedFor(other), 0);
        held->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(askedFor(other), 1, 5000);
        QTRY_VERIFY(!shown.isEmpty());
        QCOMPARE(shown, QList<QByteArray>{other});
        QTest::qWait(300);
        QCOMPARE(askedFor(other), 1);
    }

    // A server before 0.4.0 names no machine at its tiles: one its wall lists at another address now is another machine
    // all the same (the outside review of 0.2.1, 3.4). A picture asked for at the address before, that comes once the
    // wall lists the other, is not shown on the tile, and the first of the machine there now is asked as soon as it is
    // back, also while the wall's pictures are paused. And a tile the wall lists no more, and then again, has its first
    // picture asked at once, as any new tile has (3.9).
    void aTileOfAServerBefore040AtAnotherAddressIsAMachineAnewAndSoIsOneThatCameBack()
    {
        QByteArray host = "192.168.1.21";
        bool listed = true;
        // (The first picture held by the test until the feed lists the other address: r3.8, as above.)
        const auto held = std::make_shared<std::atomic<bool>>(true);
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                if (!listed) {
                    return Answered{200, R"({"interval": 3600, "devices": []})"};
                }
                return Answered{200, R"({"interval": 3600, "devices": [{"id": "a", "name": "Build server", "host": ")" +
                                         host + R"(", "kind": "kvmd", "picture": true}]})"};
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200, listed ? R"({"a": {"state": "online"}})" : "{}"};
            }
            // (Of the address the wall lists as it is asked.)
            Answered picture{200, core::testing::aPicture() + host, "image/jpeg"};
            if (host == "192.168.1.21") {
                picture.held = held;
            }
            return picture;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 60'000);
        QList<QByteArray> shown;
        connect(&feed, &core::WallFeed::pictureCame, this,
                [&](const QString&, const QByteArray& picture, bool) { shown.append(picture.right(12)); });
        const auto asked = [&server] { return server.count("/api/v1/devices/a/snapshot"); };
        feed.setPictureEvery(0);
        feed.setShown({{u"a"_s, 320}});
        feed.start();
        QTRY_COMPARE(asked(), 1);
        host = "192.168.1.99";
        feed.askAnew();
        QTRY_COMPARE(feed.machines().value(0).host, u"192.168.1.99"_s);
        QCOMPARE(asked(), 1);
        held->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(asked(), 2, 5000);
        QTRY_VERIFY(!shown.isEmpty());
        QTest::qWait(300);
        QCOMPARE(shown, QList<QByteArray>{"192.168.1.99"});
        QCOMPARE(asked(), 2);
        // Listed no more, then again: its first picture at once, though the wall's are paused.
        listed = false;
        feed.askAnew();
        QTRY_VERIFY(feed.machines().isEmpty());
        listed = true;
        feed.askAnew();
        QTRY_COMPARE(feed.machines().size(), 1);
        QTRY_COMPARE(asked(), 3);
        QTRY_COMPARE(shown.size(), 2);
    }

    // A picture that was asked for before its tile pointed at another machine (or was listed no more) and again at the
    // one it was asked for is not shown on the tile once it is back (the outside review of 0.2.1, 3.4 and 3.9, as it
    // stood after them): it left in the tile's time before, and says nothing of the machine that is there now, though
    // the mark (or the address, of a server before 0.4.0) is what it was. The first picture of the tile as it is now is
    // asked as soon as that one is back, and is the one shown. (That picture held by the test until the feed has the
    // wall that names the tile as it was again, so that it is out across both changes whatever the PC's load: the
    // second re-check of the outside review of 0.2.1, r3.6 and r3.8; it waited 1.5 s before.)
    void aPictureAskedBeforeATileWentAndCameBackIsNotShownOnTheTileThatCameBack_data()
    {
        QTest::addColumn<bool>("removed");
        QTest::newRow("pointed at another machine, then back") << false;
        QTest::newRow("listed no more, then again") << true;
    }

    void aPictureAskedBeforeATileWentAndCameBackIsNotShownOnTheTileThatCameBack()
    {
        QFETCH(const bool, removed);
        const QByteArray first = "9f86d081884c7d659a2feaa0c55ad015";
        const QByteArray other = "0123456789abcdef0123456789abcdef";
        QByteArray wallNames = first;
        bool listed = true;
        int pictures = 0;
        const auto held = std::make_shared<std::atomic<bool>>(true);
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                if (!listed) {
                    return Answered{200, R"({"interval": 3600, "devices": []})"};
                }
                // (A server of 0.4.0 names the machine at the tile; one before it names none.)
                const QByteArray names = removed ? QByteArray() : R"(, "target": ")" + wallNames + R"(")";
                return Answered{200, R"({"interval": 3600, "devices": [{"id": "a", "name": "Build server", )"
                                     R"("host": "192.168.1.21", "kind": "kvmd", "picture": true)" +
                                         names + "}]}"};
            }
            if (asked.path == "/api/v1/status") {
                if (!listed) {
                    return Answered{200, "{}"};
                }
                const QByteArray names = removed ? QByteArray() : R"(, "target": ")" + wallNames + R"(")";
                return Answered{200, R"({"a": {"state": "online")" + names + "}}"};
            }
            // (The first picture is held: all of what follows happens while it is out.)
            const int number = ++pictures;
            Answered picture{200, core::testing::aPicture() + "pic" + QByteArray::number(number), "image/jpeg"};
            if (number == 1) {
                picture.held = held;
            }
            return picture;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 60'000);
        QList<QByteArray> shown;
        connect(&feed, &core::WallFeed::pictureCame, this,
                [&](const QString&, const QByteArray& picture, bool) { shown.append(picture.right(4)); });
        feed.setPictureEvery(0);
        feed.setShown({{u"a"_s, 320}});
        feed.start();
        QTRY_COMPARE(server.count("/api/v1/devices/a/snapshot"), 1);
        if (removed) {
            listed = false;
            feed.askAnew();
            QTRY_VERIFY(feed.machines().isEmpty());
            listed = true;
            feed.askAnew();
            QTRY_COMPARE(feed.machines().size(), 1);
        } else {
            wallNames = other;
            feed.askAnew();
            QTRY_COMPARE(feed.machines().value(0).target, QString::fromLatin1(other));
            wallNames = first;
            feed.askAnew();
            QTRY_COMPARE(feed.machines().value(0).target, QString::fromLatin1(first));
        }
        // (Out across both changes: nothing of the tile as it is now asked yet, nothing shown.)
        QCOMPARE(server.count("/api/v1/devices/a/snapshot"), 1);
        QVERIFY(shown.isEmpty());
        held->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/devices/a/snapshot"), 2, 5000);
        QTRY_VERIFY(!shown.isEmpty());
        QTest::qWait(300);
        QCOMPARE(shown, QList<QByteArray>{"pic2"});
        QCOMPARE(server.count("/api/v1/devices/a/snapshot"), 2);
    }

    // The second re-check of the outside review of 0.2.1, r3.3: what the feed keeps of tiles that went, or now show
    // another machine, so that a picture on its way of one is not shown on it, is kept only while such a picture is
    // out. A server that numbers its tiles anew at every wall (or a hostile one) had every id that ever went kept for
    // as long as the program ran. (Here the first wall's tiles have their pictures out, held, as they go: a word is
    // kept of each of those, and of no other, and each goes as its picture's answer comes; the third re-check of the
    // outside review of 0.2.1, t3.5: no picture was out before, and nothing showed that a word is kept at all.) Each
    // picture is let go of by itself, and takes its own word only (the fourth re-check, u3.7: one let go of all four,
    // and one answer that took every word passed). What the feed is shown follows each wall, as the window's cards do:
    // nothing is asked of a tile that went, the fifth of the first wall among them, and only the last wall's tiles are
    // asked once pictures may go again (u3.8: the first wall's stayed shown, and a picture asked of a tile that went
    // was the fixture's own).
    void whatIsKeptOfTilesThatWentDoesNotGrowWithEveryWall()
    {
        int walls = 0;
        bool wallAsItIs = false; // (once the walls below are over, the wall stays as it is)
        QHash<QString, std::shared_ptr<std::atomic<bool>>> held; // (each tile's pictures, until the test lets them go)
        const auto tileOf = [](const QByteArray& path) { return QString::fromLatin1(path.split('/').value(4)); };
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                if (!wallAsItIs) {
                    ++walls;
                }
                QJsonArray devices;
                for (int tile = 0; tile < 5; ++tile) {
                    devices.append(QJsonObject{{u"id"_s, u"t%1-%2"_s.arg(walls).arg(tile)},
                                               {u"name"_s, u"Machine %1"_s.arg(tile)},
                                               {u"host"_s, u"192.168.1.%1"_s.arg(20 + tile)},
                                               {u"kind"_s, u"kvmd"_s},
                                               {u"picture"_s, true}});
                }
                return Answered{200,
                                QJsonDocument(QJsonObject{{u"interval"_s, 3600}, {u"devices"_s, devices}}).toJson()};
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200, "{}"};
            }
            Answered picture{200, core::testing::aPicture(), "image/jpeg"};
            const QString tile = tileOf(asked.path);
            if (!held.contains(tile)) {
                held.insert(tile, std::make_shared<std::atomic<bool>>(true));
            }
            picture.held = held.value(tile);
            return picture;
        });
        const auto tilesAsked = [&server, &tileOf] {
            QStringList tiles;
            for (const Asked& one : std::as_const(server.asked)) {
                if (one.path.contains("/snapshot")) {
                    tiles.append(tileOf(one.path));
                }
            }
            return tiles;
        };
        const auto tilesOf = [](int number) {
            QHash<QString, int> shown;
            for (int tile = 0; tile < 5; ++tile) {
                shown.insert(u"t%1-%2"_s.arg(number).arg(tile), 320);
            }
            return shown;
        };
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 60'000);
        const auto letGo = qScopeGuard([&held] {
            for (const auto& one : std::as_const(held)) {
                one->store(false);
            }
        });
        feed.setPictureEvery(0);
        feed.setShown(tilesOf(1));
        feed.start();
        // (Four at a time: the fifth waits.)
        QTRY_COMPARE(tilesAsked().size(), qsizetype{4});
        const QStringList out = tilesAsked();
        for (int again = 1; again <= 20; ++again) {
            const int was = walls;
            feed.askAnew();
            QTRY_VERIFY(walls > was);
            QTRY_COMPARE(feed.machines().value(0).id, u"t%1-0"_s.arg(walls));
            feed.setShown(tilesOf(walls));
        }
        // (From here the wall stays as it is. The feed asks for it once more by itself where a look at how the machines
        // are names none of the wall's, as this server's "{}" does; such a wall, answered after the last one shown
        // here, named tiles that are not shown and marked the picture on its way of one that is: one more marked than
        // below, and `walls` one ahead of the tiles whose pictures are asked at the end. Seen on the build machines in
        // one run of this case in eight to twenty.)
        wallAsItIs = true;
        QVERIFY(walls > 20);
        QCOMPARE(feed.picturesMarked(), 4);
        QCOMPARE(tilesAsked(), out);
        // Let go of one at a time: each answer takes its own word.
        for (qsizetype one = 0; one < out.size(); ++one) {
            QVERIFY2(out.at(one).startsWith(u"t1-"_s), qPrintable(out.at(one)));
            held.value(out.at(one))->store(false);
            QTRY_COMPARE_WITH_TIMEOUT(feed.picturesMarked(), out.size() - one - 1, 10'000);
        }
        // Pictures go again, of the last wall's tiles only.
        QTRY_VERIFY(tilesAsked().size() >= out.size() + 4);
        const QStringList asked = tilesAsked();
        for (qsizetype at = out.size(); at < asked.size(); ++at) {
            QVERIFY2(asked.at(at).startsWith(u"t%1-"_s.arg(walls)), qPrintable(asked.join(u", "_s)));
        }
    }

    void aPictureIsAskedOnlyForAMachineThatIsLookedAt()
    {
        StandIn server(ordinary);
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        QSignalSpy came(&feed, &core::WallFeed::pictureCame);
        // The first KVM is on the screen, 480 pixels wide; and so is the server, which has no picture.
        feed.setShown({{u"a"_s, 480}, {u"s"_s, 480}});
        feed.start();
        QTRY_VERIFY(came.count() >= 3);
        QCOMPARE(came[0][0].toString(), u"a"_s);
        QCOMPARE(came[0][1].toByteArray(), core::testing::aPicture());
        QVERIFY(server.count("/api/v1/devices/a/snapshot?w=480") >= 3);
        QCOMPARE(server.count("/api/v1/devices/b/"), 0);
        QCOMPARE(server.count("/api/v1/devices/s/"), 0);
    }

    void aServerWhoseScreenCanBeReadIsAskedForPicturesAsAKvmIs()
    {
        StandIn server([](const Asked& asked) {
            if (asked.path == "/api/v1/status") {
                return Answered{200, R"({"a": {"state": "online"}, "b": {"state": "no_signal"},
                                        "s": {"state": "online", "picture": false, "screen": true}})"};
            }
            return ordinary(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        QSignalSpy came(&feed, &core::WallFeed::pictureCame);
        feed.setShown({{u"s"_s, 480}});
        feed.start();
        QTRY_VERIFY(came.count() >= 2);
        QCOMPARE(came[0][0].toString(), u"s"_s);
        QVERIFY(server.count("/api/v1/devices/s/snapshot?w=480") >= 2);
    }

    // b5: a PC with Intel AMT in health only is asked for no picture, whatever its status says of
    // its screen (by the status's view, the fresher, as by the wall's); one in stills is, and its
    // still says how old it is.
    void aPcInHealthOnlyIsAskedForNoPicture()
    {
        StandIn server([](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                return Answered{200, R"({"interval": 0.25, "devices": [
                    {"id": "h", "name": "Front desk", "kind": "amt", "picture": false, "amt_view": "health"},
                    {"id": "v", "name": "Lab PC", "kind": "amt", "picture": false, "amt_view": "stills"},
                    {"id": "t", "name": "Till", "kind": "amt", "picture": false, "amt_view": "stills"}]})"};
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200, R"({"h": {"state": "online", "picture": false, "screen": true, "server": {}},
                    "v": {"state": "online", "picture": false, "screen": true, "server": {"amt": {"view": "health"}}},
                    "t": {"state": "online", "picture": false, "screen": true, "server": {"amt": {"view": "stills"}}}})"};
            }
            return Answered{200, core::testing::aPicture(), "image/jpeg", {"X-KVM-Still: 1", "X-KVM-Age: 90"}};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        QSignalSpy came(&feed, &core::WallFeed::pictureCame);
        feed.setShown({{u"h"_s, 480}, {u"v"_s, 480}, {u"t"_s, 480}});
        feed.start();
        QTRY_VERIFY(came.count() >= 3);
        QTest::qWait(300);
        QCOMPARE(server.count("/api/v1/devices/h/"), 0);
        QCOMPARE(server.count("/api/v1/devices/v/"), 0);
        QVERIFY(server.count("/api/v1/devices/t/snapshot") >= 3);
        QVERIFY(feed.isStill(u"t"_s));
        QVERIFY(!feed.isStill(u"h"_s));
        const std::optional<int> age = feed.stillAgeOf(u"t"_s);
        QVERIFY(age.has_value());
        QVERIFY2(*age >= 90 && *age <= 92, qPrintable(QString::number(age.value_or(-1))));
    }

    void picturesAreAskedForAsOftenAsWasChosenHere()
    {
        // The server names four a second.
        StandIn server(ordinary);
        server.keepsLines = true; // (as a qKVM does: the times here are the wall's, not new connections')
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        const auto pictures = [&] { return server.count("/api/v1/devices/a/snapshot"); };
        QCOMPARE(feed.serverPaceMs(), 1000);
        feed.setShown({{u"a"_s, 480}});
        // One a second was chosen here, before the wall was come to.
        feed.setPictureEvery(1000);
        feed.start();
        QTRY_COMPARE(pictures(), 1);
        QCOMPARE(feed.serverPaceMs(), 250);
        core::testing::TurnsOfThisThread turns;
        turns.wait(1600);
        // (At the server's pace it would have been six or seven.)
        QVERIFY2(pictures() >= 2 && pictures() <= turns.pcMs() / 1000 + 2, qPrintable(QString::number(pictures())));

        // As the server names, again.
        feed.setPictureEvery(std::nullopt);
        int before = pictures();
        turns.wait(1100);
        QVERIFY2(pictures() - before >= 3, qPrintable(QString::number(pictures() - before)));

        // Paused: none are asked for, and how the machines are is asked as ever.
        feed.setPictureEvery(0);
        QTest::qWait(300);
        before = pictures();
        const int looks = server.count("/api/v1/status");
        turns.wait(900);
        QCOMPARE(pictures(), before);
        QVERIFY(server.count("/api/v1/status") >= looks + 3);
        // A machine that comes into sight meanwhile has no picture to keep: it is given one, so
        // that its card does not show nothing, and no more than that one.
        feed.setShown({{u"a"_s, 480}, {u"b"_s, 320}});
        QTRY_COMPARE(server.count("/api/v1/devices/b/snapshot"), 1);
        QTest::qWait(700);
        QCOMPARE(server.count("/api/v1/devices/b/snapshot"), 1);
        QCOMPARE(pictures(), before);
        feed.setShown({{u"a"_s, 480}});
        // A machine that is looked at closely gets its pictures all the same, and only while it is.
        feed.setLookedAtClosely({u"a"_s});
        QTRY_VERIFY(pictures() >= before + 2);
        feed.setLookedAtClosely({});
        QTest::qWait(300);
        before = pictures();
        QTest::qWait(700);
        QCOMPARE(pictures(), before);

        // The pause ends: a picture is asked for at once, and then at the pace that was chosen.
        feed.setPictureEvery(5000);
        turns.again();
        QTRY_COMPARE(pictures(), before + 1);
        QVERIFY2(turns.ms() < 1000, qPrintable(QString::number(turns.ms())));
        QTest::qWait(800);
        QCOMPARE(pictures(), before + 1);
    }

    void aWallThatIsComeToPausedShowsEachMachineOnce()
    {
        // The first KVM's picture cannot be had at first.
        bool refuses = true;
        StandIn server([&](const Asked& asked) {
            if (refuses && asked.path.startsWith("/api/v1/devices/a/snapshot")) {
                return Answered{502, R"({"code": "no_stream", "message": "No picture just now"})"};
            }
            return ordinary(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        feed.setShown({{u"a"_s, 480}, {u"b"_s, 480}});
        feed.setPictureEvery(0);
        feed.start();
        // The second KVM is shown as it is now, once.
        QTRY_COMPARE(server.count("/api/v1/devices/b/snapshot"), 1);
        core::testing::TurnsOfThisThread turns;
        turns.wait(800);
        QCOMPARE(server.count("/api/v1/devices/b/snapshot"), 1);
        // The first has no picture yet, and is asked for one until one comes.
        QVERIFY(server.count("/api/v1/devices/a/snapshot") >= 3);
        const QSignalSpy shown(&feed, &core::WallFeed::pictureCame);
        refuses = false;
        QTRY_VERIFY(std::ranges::any_of(shown, [](const QVariantList& one) { return one.at(0).toString() == u"a"_s; }));
        QTest::qWait(300);
        const int asked = server.count("/api/v1/devices/a/snapshot");
        QTest::qWait(700);
        QCOMPARE(server.count("/api/v1/devices/a/snapshot"), asked);

        // Started anew (signed in again, say), still paused: each is shown once again.
        feed.stop();
        feed.start();
        QTRY_COMPARE(server.count("/api/v1/devices/b/snapshot"), 2);
        QTRY_COMPARE(server.count("/api/v1/devices/a/snapshot"), asked + 1);
        QTest::qWait(700);
        QCOMPARE(server.count("/api/v1/devices/b/snapshot"), 2);
        QCOMPARE(server.count("/api/v1/devices/a/snapshot"), asked + 1);
    }

    void noMoreThanAFewPicturesAreOutAtOnce()
    {
        // Twelve machines on the screen, and a server 0.4.0 that takes its time over each picture; its wall names
        // each machine (`target`, here its number written out), and so does each row of how they are, as a server
        // 0.4.0 says them (a row that named none was dropped, and the wall asked for again: the outside review of
        // 0.4.0, F11).
        QJsonArray devices;
        QJsonObject how;
        QHash<QString, int> shown;
        const auto markOf = [](int number) { return u"%1"_s.arg(number, 32, 10, u'0'); };
        for (int number = 1; number <= 12; ++number) {
            const QString id = u"m%1"_s.arg(number);
            devices.append(QJsonObject{{u"id"_s, id},
                                       {u"name"_s, u"Machine %1"_s.arg(number)},
                                       {u"host"_s, u"192.168.1.%1"_s.arg(20 + number)},
                                       {u"kind"_s, u"kvmd"_s},
                                       {u"picture"_s, true},
                                       {u"target"_s, markOf(number)}});
            how.insert(id, QJsonObject{{u"state"_s, u"online"_s}, {u"target"_s, markOf(number)}});
            shown.insert(id, 320);
        }
        const QByteArray wallSaid = QJsonDocument(QJsonObject{{u"interval"_s, 0.25}, {u"devices"_s, devices}}).toJson();
        const QByteArray statusSaid = QJsonDocument(how).toJson();
        QElapsedTimer clock;
        clock.start();
        QList<qint64> arrived;
        QStringList whose;
        int out = 0;     // pictures that are on their way: asked for, and not answered yet
        int heldOut = 0; // and those of them that this test holds
        int besideFour = 0;
        int besideTheAction = 0;
        const auto held = std::make_shared<std::atomic<bool>>(false);
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                return Answered{200, wallSaid};
            }
            if (asked.path == "/api/v1/status") {
                besideFour += out == 4 ? 1 : 0;
                return Answered{200, statusSaid};
            }
            // (What is done to a machine is done at once.)
            if (asked.method == "POST") {
                besideTheAction = heldOut;
                return Answered{200, R"({"ok": true, "note": null})"};
            }
            arrived.append(clock.elapsed());
            whose.append(QString::fromLatin1(asked.path.split('/').value(4)));
            Answered picture{200, core::testing::aPicture(), "image/jpeg"};
            picture.afterMs = 300;
            ++out;
            picture.whenOver = [&out] { --out; };
            if (held->load()) {
                ++heldOut;
                picture.held = held;
            }
            return picture;
        });
        server.keepsLines = true;
        // (What it is, as a qKVM 0.4.0 says it: asked right before what is done to a machine, which goes only there.)
        server.saysItIs = core::testing::aQkvm040;
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setPictureWithinMs(120'000); // (none is given up while it is held)
        core::WallFeed feed(client, 100);
        feed.setShown(shown);
        feed.start();
        // How all twelve are, taken as their wall's, before anything is measured: what follows is the wall's steady
        // pictures and rows, the wall asked for once.
        QTRY_VERIFY_WITH_TIMEOUT(std::ranges::all_of(shown.keys(),
                                                     [&](const QString& id) {
                                                         const auto row = feed.status().constFind(id);
                                                         return row != feed.status().constEnd() &&
                                                                row->target == markOf(id.mid(1).toInt());
                                                     }),
                                 10000);
        // Two rounds of them.
        QTRY_VERIFY_WITH_TIMEOUT(arrived.size() >= 24, 10000);
        // Each takes 300 ms. Had five been on their way at once, the fifth would have gone out
        // before the first was answered.
        for (qsizetype at = 4; at < arrived.size(); ++at) {
            QVERIFY2(arrived[at] - arrived[at - 4] >= 250,
                     qPrintable(u"the question after %1 went out %2 ms after the fourth before it"_s.arg(at).arg(
                         arrived[at] - arrived[at - 4])));
        }
        // Every machine has its turn before any has a second one.
        const QStringList firstRound = whose.mid(0, 12);
        QCOMPARE(QSet<QString>(firstRound.begin(), firstRound.end()).size(), 12);
        // And how the machines are is asked as ever meanwhile, while four pictures are on their way: two of the six
        // questions a program has out to one server stay free for it, and for what somebody does.
        QTRY_VERIFY_WITH_TIMEOUT(besideFour >= 4, 10000);

        // What somebody does to a machine while the pictures flow does not wait behind them: it comes to the server,
        // and is answered, while four of them are on their way that are held here until it is: behind one of them it
        // would wait for good. (No clock says so: on a busy PC a new connection alone took longer than a picture.)
        held->store(true);
        QTRY_COMPARE_WITH_TIMEOUT(heldOut, 4, 20'000);
        core::Action jiggler = core::Action::plain(u"jiggler_on"_s);
        jiggler.target = markOf(1);
        for (int time = 1; time <= 3; ++time) {
            bool done = false;
            besideTheAction = 0;
            client.act(u"m1"_s, jiggler, [&done](const base::Result<core::Done>& took) { done = took.ok(); });
            QTRY_VERIFY_WITH_TIMEOUT(done, 20'000);
            QCOMPARE(besideTheAction, 4);
            QCOMPARE(heldOut, 4); // (a fifth would have been asked for as one was answered)
        }
        QCOMPARE(server.count("/api/v1/wall"), 1);
        QCOMPARE(feed.status().size(), 12);
    }

    void whoeverWaitsForAFreeQuestionGoesAsSoonAsOneIs()
    {
        // Twelve machines, a picture of each every five seconds, and each picture takes 300 ms.
        QElapsedTimer clock;
        QList<qint64> arrived;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                return Answered{200, wallOf(12)};
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200, statusOf(12)};
            }
            if (arrived.isEmpty()) {
                clock.start();
            }
            arrived.append(clock.elapsed());
            Answered picture{200, core::testing::aPicture(), "image/jpeg"};
            picture.afterMs = 300;
            return picture;
        });
        server.keepsLines = true; // (as a qKVM does: the times here are the wall's, not new connections')
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        feed.setPictureEvery(5000);
        feed.setShown(allOf(12));
        feed.start();
        QTRY_COMPARE_WITH_TIMEOUT(arrived.size(), 12, 6000);
        // Four, and four more as soon as those are answered, some 300 ms later, and the last four after that. Not at
        // the feed's next look and the one after, a second apart. (The shorter of the two waits: a PC that stands still
        // once makes one of them longer.)
        const qint64 second = arrived.at(4) - arrived.at(3);
        const qint64 third = arrived.at(8) - arrived.at(7);
        QVERIFY2(
            std::min(second, third) < 800,
            qPrintable(u"the fifth went out %1 ms after the fourth, the ninth %2 ms after the eighth"_s.arg(second).arg(
                third)));
    }

    void aMachineThatWaitsForItsTurnWaitsOnce()
    {
        // Twelve machines whose pictures take 400 ms each at first: more than the wall's pace
        // lets through four at a time, so machines wait. Then the server is quick.
        bool slow = true;
        QElapsedTimer clock;
        clock.start();
        QList<qint64> arrived;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                return Answered{200, wallOf(12)};
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200, statusOf(12)};
            }
            arrived.append(clock.elapsed());
            Answered picture{200, core::testing::aPicture(), "image/jpeg"};
            picture.afterMs = slow ? 400 : 0;
            return picture;
        });
        server.keepsLines = true;
        // How long each answer took, from the wall's question until the wall has it. (Shared: an answer may come as the
        // client goes.) And how soon after its last question a machine was asked again.
        struct Timed final : core::ServerClient {
            const std::shared_ptr<QList<qint64>> took = std::make_shared<QList<qint64>>();
            QHash<QString, QElapsedTimer> asked;
            qint64 soonest = 10'000;
            void askSnapshot(const QString& machine, int width, double mayBeOldSeconds, const QString& target,
                             std::function<void(base::Result<core::Snapshot>)> done) override
            {
                QElapsedTimer& since = asked[machine];
                if (since.isValid()) {
                    soonest = std::min(soonest, since.elapsed());
                }
                since.start();
                core::ServerClient::askSnapshot(
                    machine, width, mayBeOldSeconds, target,
                    [took = took, since, done = std::move(done)](const base::Result<core::Snapshot>& answer) {
                        took->append(since.elapsed());
                        done(answer);
                    });
            }
        } client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        feed.setShown(allOf(12));
        feed.start();
        QTest::qWait(2500);
        slow = false;
        // What was on its way comes in; and from then on each machine is asked at the wall's pace,
        // four times a second, and not once for every look it had waited through: those would go out one behind the
        // other now that the answers are quick. (Half a look, 125 ms, is the soonest one is asked again.)
        core::testing::TurnsOfThisThread turns;
        turns.wait(600);
        client.took->clear();
        const qint64 from = clock.elapsed();
        turns.wait(3000);
        const auto within = static_cast<double>(std::ranges::count_if(arrived, [&](qint64 at) { return at >= from; }));
        // Never more than the pace; and five eighths of it at the least, or of what four questions at a time can bring
        // in where the answers take long. (They do on a busy PC, up to half a second: this thread sleeps between its
        // turns, and each answer needs several.)
        QList<qint64> took = *client.took;
        QVERIFY(!took.isEmpty());
        std::ranges::sort(took);
        const qint64 anAnswer = std::max<qint64>(took.at(took.size() / 2), 1);
        const double aSecond = std::min(48.0, 4000.0 / static_cast<double>(anAnswer));
        const QByteArray said =
            u"%1 pictures were asked for in %2 ms, an answer took %3; a machine again after %4"_s.arg(within)
                .arg(turns.pcMs())
                .arg(anAnswer)
                .arg(client.soonest)
                .toUtf8();
        QVERIFY2(within <= 60 * static_cast<double>(turns.pcMs()) / 1000, said.constData());
        QVERIFY2(within >= 0.625 * aSecond * 3, said.constData());
        QVERIFY2(client.soonest >= 100, said.constData());
    }

    void aMachineThatWentOutOfSightWhileItWaitedIsNotAskedAfterAll()
    {
        QStringList whose;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                return Answered{200, wallOf(12)};
            }
            if (asked.path == "/api/v1/status") {
                return Answered{200, statusOf(12)};
            }
            whose.append(machineOf(asked));
            Answered picture{200, core::testing::aPicture(), "image/jpeg"};
            picture.afterMs = 300;
            return picture;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        feed.setShown(allOf(12));
        feed.start();
        // The first four are on their way, the others wait for their turn. The wall is scrolled:
        // only the first machine's card is left in sight.
        QTRY_COMPARE(whose.size(), 4);
        const QStringList first = whose;
        feed.setShown({{u"m1"_s, 320}});
        QTRY_VERIFY_WITH_TIMEOUT(whose.size() >= 6, 15'000);
        // Nothing was asked of a machine nobody looks at: after those four, the first one alone.
        for (const QString& machine : whose.mid(4)) {
            QCOMPARE(machine, u"m1"_s);
        }
        QCOMPARE(QSet<QString>(first.begin(), first.end()).size(), 4);
    }

    void aCardThatComesIntoSightIsAskedForAtOnce()
    {
        // A picture of each every five seconds: the feed looks whose turn it is once a second.
        StandIn server(ordinary);
        server.keepsLines = true; // (as a qKVM does: the times here are the wall's, not new connections')
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        feed.setPictureEvery(5000);
        feed.setShown({{u"a"_s, 480}});
        feed.start();
        QTRY_COMPARE(server.count("/api/v1/devices/a/snapshot"), 1);
        QCOMPARE(server.count("/api/v1/devices/b/snapshot"), 0);
        // The second KVM's card comes into sight a moment later: not at the feed's next look.
        QTest::qWait(150);
        feed.setShown({{u"a"_s, 480}, {u"b"_s, 480}});
        QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/devices/b/snapshot"), 1, 450);
        // And the first is not asked again for that: its turn has not come.
        QTest::qWait(300);
        QCOMPARE(server.count("/api/v1/devices/a/snapshot"), 1);
    }

    void anOrderThatWasSetFromHereIsTheWallsAtOnce()
    {
        StandIn server(ordinary);
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        feed.start();
        QTRY_COMPARE(feed.machines().size(), 3);
        const auto ids = [&] {
            QStringList all;
            for (const core::Machine& machine : feed.machines()) {
                all.append(machine.id);
            }
            return all;
        };
        QCOMPARE(ids(), (QStringList{u"a"_s, u"b"_s, u"s"_s}));
        const QSignalSpy changed(&feed, &core::WallFeed::wallChanged);
        // The server's word after it was told an order: the machines are in it, and whoever shows
        // the wall is told; the wall is not asked for a second time.
        feed.takeOrder({u"s"_s, u"a"_s, u"b"_s});
        QCOMPARE(ids(), (QStringList{u"s"_s, u"a"_s, u"b"_s}));
        QCOMPARE(changed.count(), 1);
        QTest::qWait(250);
        QCOMPARE(server.count("/api/v1/wall"), 1);
        // The same order again is no news.
        feed.takeOrder({u"s"_s, u"a"_s, u"b"_s});
        QCOMPARE(changed.count(), 1);
        // A machine the list does not name stays after those it names, and one it names that the
        // wall does not have is nothing.
        feed.takeOrder({u"b"_s, u"gone"_s, u"s"_s});
        QCOMPARE(ids(), (QStringList{u"b"_s, u"s"_s, u"a"_s}));
        QCOMPARE(changed.count(), 2);
        // How the machines are is still each machine's own.
        QCOMPARE(feed.machines().at(0).name, u"NAS"_s);
    }

    void onlyAMachineThatIsLookedAtCloselyIsAskedMoreOften()
    {
        StandIn server(ordinary);
        server.keepsLines = true; // (as a qKVM does: the times here are the wall's, not new connections')
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        const auto ofA = [&] { return server.count("/api/v1/devices/a/snapshot"); };
        const auto ofB = [&] { return server.count("/api/v1/devices/b/snapshot"); };
        // A picture every ten seconds. Two machines are shown: one on the wall in one window, the
        // other large in a window beside it.
        feed.setPictureEvery(10000);
        feed.setShown({{u"a"_s, 1920}, {u"b"_s, 480}});
        const QSignalSpy came(&feed, &core::WallFeed::pictureCame);
        feed.start();
        QTRY_COMPARE(ofA(), 1);
        QTRY_COMPARE(ofB(), 1);
        // (Both have come, and not only been asked for: a machine whose picture is still on its
        // way is not asked for another, whatever begins anew.)
        QTRY_COMPARE(came.count(), 2);
        feed.setLookedAtClosely({u"a"_s});
        // Four a second of the one; of the other the one that a new beginning brings, and no more.
        // (Five more in two and a half seconds: one a second, which is how often the feed looks
        // at whose turn it is while no machine is looked at closely, would be three.)
        QTRY_VERIFY_WITH_TIMEOUT(ofA() >= 6, 2500);
        QTRY_COMPARE(ofB(), 2);
        QTest::qWait(700);
        QCOMPARE(ofB(), 2);

        // Paused: the one that is looked at closely goes on, the wall beside it stands still.
        feed.setPictureEvery(0);
        int before = ofA();
        QTRY_VERIFY(ofA() >= before + 2);
        QCOMPARE(ofB(), 2);
        feed.setLookedAtClosely({});
        QTest::qWait(400);
        before = ofA();
        QTest::qWait(600);
        QCOMPARE(ofA(), before);

        // A window more shows the wall: each shown machine is given a picture for it, paused or
        // not, and one only.
        feed.showAnew();
        QTRY_COMPARE(ofA(), before + 1);
        QTRY_COMPARE(ofB(), 3);
        QTest::qWait(700);
        QCOMPARE(ofA(), before + 1);
        QCOMPARE(ofB(), 3);

        // The same where the wall is not paused, and slow: now, and not when its ten seconds
        // are over.
        feed.setPictureEvery(10000);
        QTRY_COMPARE(ofA(), before + 2);
        QTRY_COMPARE(ofB(), 4);
        QTest::qWait(300);
        feed.showAnew();
        QTRY_COMPARE_WITH_TIMEOUT(ofA(), before + 3, 1500);
        QTRY_COMPARE_WITH_TIMEOUT(ofB(), 5, 1500);
    }

    void aNewPaceAndALookFromCloseHoldFromThatMoment()
    {
        StandIn server(ordinary);
        server.keepsLines = true; // (as a qKVM does: the times here are the wall's, not new connections')
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        const auto pictures = [&] { return server.count("/api/v1/devices/a/snapshot"); };
        // (Each step waits until the picture that was asked for has come: what is still on its way
        // when something is chosen is the next test's matter.)
        const QSignalSpy came(&feed, &core::WallFeed::pictureCame);
        // A picture every ten seconds.
        feed.setPictureEvery(10000);
        feed.setShown({{u"a"_s, 480}});
        feed.start();
        QTRY_COMPARE(came.count(), 1);
        QTest::qWait(300);
        QCOMPARE(pictures(), 1);
        // One every second is chosen: from now, and not when the ten seconds are over.
        feed.setPictureEvery(1000);
        QTRY_COMPARE_WITH_TIMEOUT(came.count(), 2, 2500);
        QTRY_COMPARE_WITH_TIMEOUT(came.count(), 3, 2500);
        // Ten seconds again: a picture at once, and then none for a while.
        feed.setPictureEvery(10000);
        QTRY_COMPARE_WITH_TIMEOUT(came.count(), 4, 2500);
        QTest::qWait(1300);
        QCOMPARE(pictures(), 4);
        // The machine is looked at from close: pictures at once, four a second.
        feed.setLookedAtClosely({u"a"_s});
        QTRY_VERIFY_WITH_TIMEOUT(came.count() >= 6, 2500);
        feed.setLookedAtClosely({});
        // (That, too, is a new beginning: one more, and then the ten seconds again.)
        QTest::qWait(1600);
        const int settled = pictures();
        QTest::qWait(700);
        QCOMPARE(pictures(), settled);
        QTRY_COMPARE(came.count(), settled);

        // The feed is stopped and started anew (somebody signed out and in): the first look of the
        // new run asks, whatever the turns of the old one were.
        feed.stop();
        feed.start();
        QTRY_COMPARE_WITH_TIMEOUT(pictures(), settled + 1, 2500);
    }

    void aPaceChosenWhileAPictureIsOnItsWayHoldsForThatMachinesNextTurn()
    {
        // A picture every ten seconds, and each takes 400 ms to come.
        StandIn server([](const Asked& asked) {
            Answered answer = ordinary(asked);
            if (asked.path.startsWith("/api/v1/devices/a/snapshot")) {
                answer.afterMs = 400;
            }
            return answer;
        });
        server.keepsLines = true; // (as a qKVM does: the times here are the wall's, not new connections')
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        const QSignalSpy came(&feed, &core::WallFeed::pictureCame);
        feed.setPictureEvery(10000);
        feed.setShown({{u"a"_s, 480}});
        feed.start();
        QTRY_COMPARE(server.count("/api/v1/devices/a/snapshot"), 1);
        QCOMPARE(came.count(), 0);
        // While the first is on its way, one every half second is chosen. The machine's next turn
        // is half a second after its question went out, and not ten.
        feed.setPictureEvery(500);
        QTRY_COMPARE_WITH_TIMEOUT(came.count(), 1, 2500);
        QTRY_VERIFY_WITH_TIMEOUT(server.count("/api/v1/devices/a/snapshot") >= 3, 3000);
    }

    void aPictureThatTakesLongDoesNotMakeTheNextOneLater()
    {
        // A picture of the first KVM every second, and each takes 600 ms to come.
        QElapsedTimer clock;
        clock.start();
        QList<qint64> went;
        StandIn server([&](const Asked& asked) {
            Answered answer = ordinary(asked);
            if (asked.path.startsWith("/api/v1/devices/a/snapshot")) {
                answer.afterMs = 600;
                went.append(clock.elapsed());
            }
            return answer;
        });
        server.keepsLines = true; // (as a qKVM does: the times here are the wall's, not new connections')
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        feed.setPictureEvery(1000);
        feed.setShown({{u"a"_s, 480}});
        feed.start();
        // Its turns are counted from when each question went out: one a second all the same, and
        // not one every 1.6 seconds, which the feed's looks would make every other second.
        QTRY_VERIFY_WITH_TIMEOUT(went.size() >= 6, 20'000);
        QList<qint64> gaps;
        for (qsizetype at = 1; at < went.size(); ++at) {
            gaps.append(went.at(at) - went.at(at - 1));
        }
        // (The middle one of them, and all of them together: a PC that stands still once makes one gap longer.)
        std::ranges::sort(gaps);
        QVERIFY2(gaps.at(gaps.size() / 2) < 1400, qPrintable(QString::number(gaps.at(gaps.size() / 2))));
        QVERIFY2(went.constLast() - went.constFirst() >= 900 * gaps.size(),
                 qPrintable(QString::number(went.constLast() - went.constFirst())));
    }

    void aMachineWhosePictureCannotBeHadIsAskedLessOften()
    {
        bool down = true;
        StandIn server([&](const Asked& asked) {
            if (down && asked.path.startsWith("/api/v1/devices/a/snapshot")) {
                return Answered{502, R"({"code": "unreachable", "message": "Device is unreachable"})"};
            }
            return ordinary(asked);
        });
        server.keepsLines = true; // (as a qKVM does: the times here are the wall's, not new connections')
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        const auto asked = [&](const char* machine) {
            return server.count(QByteArray("/api/v1/devices/") + machine + "/snapshot");
        };
        feed.setShown({{u"a"_s, 480}, {u"b"_s, 480}});
        feed.start();
        // The one that delivers is asked four times a second, as the server names; the one that is
        // down, every three seconds.
        QTRY_VERIFY(asked("b") >= 8);
        QVERIFY2(asked("a") <= 2, qPrintable(QString::number(asked("a"))));
        QTest::qWait(1500);
        QVERIFY2(asked("a") <= 2, qPrintable(QString::number(asked("a"))));
        // It is back: found at its next turn, and asked as the others from then on.
        down = false;
        const int before = asked("a");
        QTRY_VERIFY_WITH_TIMEOUT(asked("a") >= before + 4, 6000);
    }

    void aStreamThatIsBeingWokenIsAskedAgainSoon()
    {
        // A wall whose pictures are asked for every twenty seconds. The first KVM's stream was idle:
        // the server wakes it, and has no picture for the first three questions.
        int withoutOne = 3;
        StandIn server([&](const Asked& asked) {
            if (asked.path.startsWith("/api/v1/devices/a/snapshot") && withoutOne > 0) {
                --withoutOne;
                return Answered{503, R"({"code": "no_stream", "message": "The stream is starting"})"};
            }
            return ordinary(asked);
        });
        server.keepsLines = true; // (as a qKVM does: the times here are the wall's, not new connections')
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        QSignalSpy came(&feed, &core::WallFeed::pictureCame);
        feed.setPictureEvery(20'000);
        feed.setShown({{u"a"_s, 480}, {u"b"_s, 480}});
        feed.start();
        // Asked again a second later each time, and not twenty: its picture is there after three.
        core::testing::TurnsOfThisThread turns;
        QTRY_VERIFY_WITH_TIMEOUT(server.count("/api/v1/devices/a/snapshot") >= 4, 12'000);
        QVERIFY2(turns.ms() < 4500, qPrintable(QString::number(turns.ms())));
        // (The second KVM's next turn is far off, also where this PC stands still for a while.)
        QCOMPARE(server.count("/api/v1/devices/b/snapshot"), 1);
        // From then on at the wall's pace.
        QTest::qWait(1500);
        QCOMPARE(server.count("/api/v1/devices/a/snapshot"), 4);
        QCOMPARE(server.count("/api/v1/devices/b/snapshot"), 1);
    }

    void whoeverIsToldOfAPictureMaySayAtOnceWhatIsShown()
    {
        // A picture has come, and whoever was told lays the wall out anew there and then, as a
        // screen does when a card changes. That is not the machine's next turn.
        StandIn server(ordinary);
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        const QHash<QString, int> shown{{u"a"_s, 480}};
        connect(&feed, &core::WallFeed::pictureCame, &feed, [&] { feed.setShown(shown); });
        feed.setPictureEvery(5000);
        feed.setShown(shown);
        feed.start();
        QTRY_COMPARE(server.count("/api/v1/devices/a/snapshot"), 1);
        QTest::qWait(800);
        QCOMPARE(server.count("/api/v1/devices/a/snapshot"), 1);
    }

    void aMachineWhosePictureIsStillOutIsSkippedNotQueued()
    {
        StandIn server([](const Asked& asked) {
            Answered answer = ordinary(asked);
            // The first KVM's pictures never come; the second's do.
            answer.never = asked.path.startsWith("/api/v1/devices/a/");
            return answer;
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        QSignalSpy came(&feed, &core::WallFeed::pictureCame);
        feed.setShown({{u"a"_s, 480}, {u"b"_s, 320}});
        feed.start();
        QTRY_VERIFY(came.count() >= 4); // four of the second KVM's, a second's worth
        QCOMPARE(server.count("/api/v1/devices/a/"), 1);
    }

    void aMachineAddedElsewhereIsFollowed()
    {
        int walls = 0;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                // The first time the wall is asked it has one machine less than the status names.
                return ++walls == 1
                           ? Answered{200, R"({"interval": 1, "devices": [{"id": "a", "name": "Build server"}]})"}
                           : Answered{200, wall};
            }
            return ordinary(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        feed.start();
        QTRY_COMPARE(feed.machines().size(), 3);
        QVERIFY(walls >= 2);
    }

    void aSessionThatIsGoneEndsTheFeedAndSaysSo()
    {
        StandIn server(
            [](const Asked&) { return Answered{401, R"({"code": "unauthorized", "message": "Sign in first"})"}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        QSignalSpy signedOut(&feed, &core::WallFeed::signedOut);
        feed.start();
        QTRY_COMPARE(signedOut.count(), 1);
        QVERIFY(!feed.isRunning());
        // And nothing more is asked.
        const qsizetype asked = server.asked.size();
        QTest::qWait(400);
        QCOMPARE(server.asked.size(), asked);
        QCOMPARE(signedOut.count(), 1);
    }

    void aRefusalThatOnlySaysSoDoesNotEndTheFeed_data()
    {
        QTest::addColumn<QString>("word");
        QTest::newRow("signed out") << u"signed_out"_s;
        QTest::newRow("another certificate") << u"certificate_changed"_s;
        QTest::newRow("an unknown certificate") << u"certificate_unknown"_s;
        QTest::newRow("as the program writes: signed out") << QString::fromLatin1(core::ServerClient::signedOut);
        QTest::newRow("as the program writes: another certificate")
            << QString::fromLatin1(core::ServerClient::certificateChanged);
    }

    void aRefusalThatOnlySaysSoDoesNotEndTheFeed()
    {
        // The feed ends when the session is gone (the server answers 401) or the certificate is not
        // the server's (found on the line, before anything is sent). A picture that is refused with
        // one of those words in the answer is a picture that is refused.
        QFETCH(QString, word);
        StandIn server([&word](const Asked& asked) {
            if (asked.path.contains("/snapshot")) {
                return Answered{400, (u"{\"code\": \"%1\", \"message\": \"No\"}"_s).arg(word).toUtf8()};
            }
            return ordinary(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        const QSignalSpy signedOut(&feed, &core::WallFeed::signedOut);
        const QSignalSpy certificateRefused(&feed, &core::WallFeed::certificateRefused);
        const QSignalSpy pictureFailed(&feed, &core::WallFeed::pictureFailed);
        feed.setShown({{u"a"_s, 480}});
        feed.start();
        QTRY_VERIFY(pictureFailed.count() >= 1);
        QCOMPARE(pictureFailed[0][0].toString(), u"a"_s);
        QCOMPARE(pictureFailed[0][2].toString(), u"No"_s);
        // The feed goes on: the machines are asked how they are, again and again.
        const int looks = server.count("/api/v1/status");
        QTRY_VERIFY(server.count("/api/v1/status") >= looks + 3);
        QCOMPARE(signedOut.count(), 0);
        QCOMPARE(certificateRefused.count(), 0);
        QVERIFY(feed.isRunning());
        QVERIFY(feed.isInContact());
    }

    void lostContactIsSaidAndSoIsItsReturn()
    {
        bool down = true;
        StandIn server([&](const Asked& asked) {
            return down ? Answered{503, R"({"code": "starting", "message": "QKVM is starting"})"} : ordinary(asked);
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        QSignalSpy contact(&feed, &core::WallFeed::contactChanged);
        feed.start();
        QTRY_VERIFY(!feed.isInContact());
        QCOMPARE(contact.count(), 1);
        QVERIFY(feed.isRunning()); // it keeps asking

        down = false;
        QTRY_VERIFY(feed.isInContact());
        QCOMPARE(contact.count(), 2);
        QTRY_COMPARE(feed.machines().size(), 3);
    }

    void aNewStartBeginsInContactAndSaysSoWhenThatIsLostAgain()
    {
        StandIn server(
            [](const Asked&) { return Answered{503, R"({"code": "starting", "message": "QKVM is starting"})"}; });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        QSignalSpy contact(&feed, &core::WallFeed::contactChanged);
        feed.start();
        QTRY_VERIFY(!feed.isInContact());
        QCOMPARE(contact.count(), 1);
        feed.stop();

        // Whoever starts it again has just been answered by the server: it begins in contact, and
        // says so when that is lost once more.
        feed.start();
        QVERIFY(feed.isInContact());
        QTRY_COMPARE(contact.count(), 2);
        QVERIFY(!feed.isInContact());
    }

    void afterAStopNothingIsToldAnyMore()
    {
        StandIn server(ordinary);
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        core::WallFeed feed(client, 100);
        QSignalSpy wallChanged(&feed, &core::WallFeed::wallChanged);
        QSignalSpy came(&feed, &core::WallFeed::pictureCame);
        feed.setShown({{u"a"_s, 480}});
        feed.start();
        feed.stop(); // before a single answer has come
        QTest::qWait(500);
        QCOMPARE(wallChanged.count(), 0);
        QCOMPARE(came.count(), 0);
        QVERIFY(!feed.isRunning());
    }

    void aFeedThatIsGoneBeforeItsAnswersIsNotCalled()
    {
        StandIn server(ordinary);
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        {
            core::WallFeed feed(client, 100);
            feed.setShown({{u"a"_s, 480}});
            feed.start();
        }
        // The client lives on and its answers come: they find nobody, and nothing happens.
        QTest::qWait(400);
        QVERIFY(server.asked.size() >= 2);
    }
};

QTEST_GUILESS_MAIN(TestWallFeed)
#include "test_wall_feed.moc"
