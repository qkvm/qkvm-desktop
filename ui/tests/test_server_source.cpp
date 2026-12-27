#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>

#include <QObject>
#include <QPointer>
#include <QScopeGuard>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

#include <qkvm/core/server_types.h>
#include <qkvm/core/settings.h>

#include "files_view.h"
#include "memory_secrets.h"
#include "server_source.h"
#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::StandIn;

namespace {

// A QKVM 0.4.0 as far as these tests go: one KVM on its wall, at a tile it marks, and whoever asks is signed in
// already as an admin, or nobody is.
Answered aQkvm(const Asked& asked, bool signedIn)
{
    if (asked.path == "/healthz") {
        return {200, R"({"status": "ok", "version": "0.4.0", "api": ["v1"], "page": "3f2a9c", "locked": false})"};
    }
    if (asked.path == "/api/v1/session") {
        return {200, signedIn ? QByteArray(R"({"initialized": true, "authenticated": true, "ask_name": false,
                                    "user": {"id": "u1", "name": "anna", "role": "admin", "token": false}})")
                              : QByteArray(R"({"initialized": true, "authenticated": false, "ask_name": false,
                                    "user": null})")};
    }
    if (asked.path == "/api/v1/wall") {
        return {200, R"({"interval": 0.25, "devices": [
            {"id": "a", "name": "Build server", "host": "192.168.1.21", "kind": "kvmd", "picture": true,
             "target": "0123456789abcdef0123456789abcdef"}]})"};
    }
    if (asked.path == "/api/v1/status") {
        return {200, R"({"a": {"state": "online", "target": "0123456789abcdef0123456789abcdef"}})"};
    }
    return {200, core::testing::aPicture(), "image/jpeg"};
}

// What a source says of itself, as "what happened: stage, whether somebody is at its wall, who,
// whether its feed runs", each at the moment it says it.
struct Heard {
    explicit Heard(ui::ServerSource& source) : m_source(source)
    {
        QObject::connect(&source, &ui::ServerSource::entered, &source,
                         [this](const core::Account& account) { note(u"entered "_s + account.name); });
        QObject::connect(&source, &ui::ServerSource::whoChanged, &source,
                         [this](const core::Account& account) { note(u"who "_s + account.name); });
        QObject::connect(&source, &ui::ServerSource::left, &source, [this] { note(u"left"_s); });
        QObject::connect(&source, &ui::ServerSource::emptied, &source, [this] { note(u"emptied"_s); });
        QObject::connect(&source, &ui::ServerSource::changed, &source, [this] { note(u"changed"_s); });
        QObject::connect(&source, &ui::ServerSource::stateChanged, &source, [this] { note(u"state"_s); });
    }

    void note(const QString& what)
    {
        const ui::SessionView::Shown shown = m_source.shown();
        said.append(u"%1: %2, %3, %4, %5"_s.arg(what, shown.stage, m_source.isAtTheWall() ? u"at"_s : u"away"_s,
                                                shown.account.isEmpty() ? u"nobody"_s : shown.account,
                                                m_source.feed().isRunning() ? u"runs"_s : u"stopped"_s));
    }

    QStringList said;

private:
    ui::ServerSource& m_source;
};

// Whether this PC has heard the answer to the one question asked at `path`, which the server wrote on a line it keeps
// (Answered::keepsItsLine): a question on a line of its own is handled, its reply let go of, and its line ended after
// that (ServerClient::onALineOfItsOwn), so that its line's end says it was heard. Waited for, not timed (the eighth
// re-check of the outside review of 0.2.1, N5: a fixed wait of half a second let a slow PC hear it only after the
// case had gone on, and pass with the fix taken out).
bool heardOnItsLine(const StandIn& server, const QByteArray& path)
{
    int line = 0;
    for (const Asked& one : server.asked) {
        if (one.path == path) {
            line = one.line;
        }
    }
    return line > 0 && QTest::qWaitFor([&server, line] { return !server.lineOpen(line); }, 20'000);
}

} // namespace

// One QKVM server's conversation, as a class by itself: what it holds that the session around it
// does not show.
class TestServerSource : public QObject {
    Q_OBJECT

private slots:
    void whatHappensIsSaidAtTheMomentItHappensAndInTheOrderItHappens()
    {
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        const StandIn server([](const Asked& asked) { return aQkvm(asked, true); });
        ui::ServerSource source(u"a1b2c3d4"_s, settings, secrets, 100);
        Heard heard(source);
        QCOMPARE(source.id(), u"a1b2c3d4"_s);

        // Named, and come to: whoever is at its wall is said before the state that follows is
        // shown, and the feed starts after that; what is shown is said before the state is.
        source.connectTo(server.address());
        QTRY_VERIFY(source.feed().isRunning());
        QCOMPARE(heard.said,
                 (QStringList{u"changed: address, away, nobody, stopped"_s, u"state: address, away, nobody, stopped"_s,
                              u"entered anna: address, away, anna, stopped"_s, u"changed: wall, at, anna, stopped"_s,
                              u"state: wall, at, anna, stopped"_s}));
        QTRY_COMPARE(source.feed().machines().size(), 1);
        QVERIFY(source.mayBeLive());
        QVERIFY(source.manages());

        // Left: nobody is at the wall from the moment its feed has stopped, while who was there is
        // still known; what was shown of it goes once that is forgotten; and then the state.
        heard.said.clear();
        source.leave();
        QCOMPARE(heard.said, (QStringList{u"left: wall, at, anna, stopped"_s, u"emptied: wall, at, nobody, stopped"_s,
                                          u"changed: address, away, nobody, stopped"_s,
                                          u"state: address, away, nobody, stopped"_s}));
        QVERIFY(!source.mayBeLive());
        QVERIFY(!source.manages());
        // (Its feed still knows the machines it had: what the windows had of them, they let go of.)
        QCOMPARE(source.feed().machines().size(), 1);
    }

    void itsTurnRisesWithEveryQuestionWhereItsWallIsLeftAndWhereItStandsAside()
    {
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        const StandIn server([](const Asked& asked) { return aQkvm(asked, true); });
        ui::ServerSource source(u"a1b2c3d4"_s, settings, secrets, 100);
        quint64 turn = source.turn();
        const auto rose = [&] {
            const bool did = source.turn() > turn;
            turn = source.turn();
            return did;
        };

        // What answers there is asked, and then who is signed in: a turn each.
        source.connectTo(server.address());
        QVERIFY(rose());
        QTRY_VERIFY(source.isAtTheWall());
        QVERIFY(rose());
        // The looks at the machines are not its questions, and neither is the asking who it is now
        // that comes with every fifteenth of them (as the windows' wall tells it of each).
        for (int look = 0; look < 15; ++look) {
            source.looked();
        }
        QTRY_COMPARE(server.count("/api/v1/session"), 2);
        QVERIFY(!rose());

        // Its wall is left, back to saying which server: whatever is out is nobody's. (Leaving the
        // wall asks nothing, so it is the leaving itself that raised it.)
        source.leave();
        QVERIFY(rose());
        QVERIFY(!source.isAtTheWall());
        // The same where it is left by signing out there.
        source.connectTo(server.address());
        QVERIFY(rose());
        QTRY_VERIFY(source.isAtTheWall());
        QVERIFY(rose());
        source.signOut();
        QVERIFY(rose());
        QVERIFY(!source.isAtTheWall());
        QCOMPARE(source.shown().stage, u"signIn"_s);

        // Standing aside for this PC's own wall: the wall is left, and whatever is out is nobody's.
        // (Back to saying which server first, from the line for a password: that ends a turn too.)
        source.leave();
        QVERIFY(rose());
        source.connectTo(server.address());
        QVERIFY(rose());
        QTRY_VERIFY(source.isAtTheWall());
        QVERIFY(rose());
        source.standAside();
        QVERIFY(rose());
        QVERIFY(!source.isAtTheWall());
        QVERIFY(!source.feed().isRunning());
        QCOMPARE(source.shown().stage, u"address"_s);
        QCOMPARE(source.shown().problem, QString());
        // Also where no wall was up: a question that was out is nobody's either.
        source.connectTo(server.address());
        QVERIFY(rose());
        source.standAside();
        QVERIFY(rose());
        QTest::qWait(300);
        QVERIFY(!source.isAtTheWall());
        QCOMPARE(source.shown().stage, u"address"_s);
        QVERIFY(!source.shown().busy);
        QVERIFY(!rose());
    }

    // The joint test of 2026-11-24: a tile pointed at another machine while its large view was open ended the live line
    // (`bye gone`), and the large view's header kept the old address, since the wall was not asked for again (how the
    // machines are, which is asked every few seconds, still listed the same ones). Now such a goodbye, and the server's
    // refusal of something asked for the machine that was there (409 machine_changed), has the wall asked for at once;
    // and its refusal of keys for another computer on screen (409 input_changed), how the machines are.
    void whatTheServerSaysOfAnEditOfATileHasItsWallAskedForAgain()
    {
        QString host = u"192.168.1.21"_s;
        QByteArray refusal;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/wall") {
                return Answered{200, R"({"interval": 1, "devices": [{"id": "a", "name": "Build server", "host": ")" +
                                         host.toLatin1() + R"(", "kind": "kvmd", "picture": true, "target": ")" +
                                         core::testing::aTarget + R"("}]})"};
            }
            if (asked.path.startsWith("/api/v1/devices/a/live")) {
                return Answered{200, R"({"v": 2, "ticket": "p4ss-for-one-line_0123456789"})"};
            }
            if (asked.path == "/api/v1/devices/a/actions") {
                return Answered{409, "{\"code\": \"" + refusal + "\", \"message\": \"Nothing was sent.\"}"};
            }
            return aQkvm(asked, true);
        });
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        // (How the machines are is asked by itself once a minute here: what asks it sooner is what is looked at.)
        ui::ServerSource source(u"a1b2c3d4"_s, settings, secrets, 60'000);
        source.connectTo(server.address());
        QTRY_COMPARE(source.feed().machines().size(), 1);
        QTRY_COMPARE(server.count("/api/v1/status"), 1);
        QCOMPARE(server.count("/api/v1/wall"), 1);

        // The tile is edited to another machine, and its live line ends so.
        std::unique_ptr<core::Live> live;
        source.place().openLive(u"a"_s, QString::fromLatin1(core::testing::aTarget), {800, 30},
                                [&](base::Result<std::unique_ptr<core::Live>> made) {
                                    if (made) {
                                        live = std::move(made).value();
                                    }
                                });
        QTRY_VERIFY(live != nullptr && live->isOpen());
        host = u"192.168.1.99"_s;
        server.live.hangUp(u"gone"_s, u"This machine was changed or removed"_s);
        QTRY_COMPARE(source.feed().machines().value(0).host, u"192.168.1.99"_s);
        QCOMPARE(server.count("/api/v1/wall"), 2);

        // Something asked for the machine that was there before: refused, and the wall is asked for again. (Each
        // names the machine, as the program's do: nothing that names none goes to a server.)
        const auto named = [](core::Action action) {
            action.target = QString::fromLatin1(core::testing::aTarget);
            return action;
        };
        host = u"192.168.1.100"_s;
        refusal = "machine_changed";
        bool answered = false;
        source.place().act(u"a"_s, named(core::Action::plain(u"atx_power"_s)),
                           [&](const base::Result<core::Done>& done) { answered = !done.ok(); });
        QTRY_VERIFY(answered);
        QTRY_COMPARE(source.feed().machines().value(0).host, u"192.168.1.100"_s);
        QCOMPARE(server.count("/api/v1/wall"), 3);

        // Keys for another computer on screen: how the machines are is asked again, and not the wall.
        const int looks = server.count("/api/v1/status");
        refusal = "input_changed";
        answered = false;
        core::Action shift = named(core::Action::press(u"ShiftLeft"_s));
        shift.input = 0;
        source.place().act(u"a"_s, shift, [&](const base::Result<core::Done>& done) { answered = !done.ok(); });
        QTRY_VERIFY(answered);
        QTRY_COMPARE(server.count("/api/v1/status"), looks + 1);
        QTest::qWait(200);
        QCOMPARE(server.count("/api/v1/wall"), 3);
        // Any other refusal asks neither.
        refusal = "busy";
        answered = false;
        source.place().act(u"a"_s, named(core::Action::plain(u"atx_power"_s)),
                           [&](const base::Result<core::Done>& done) { answered = !done.ok(); });
        QTRY_VERIFY(answered);
        QTest::qWait(200);
        QCOMPARE(server.count("/api/v1/wall"), 3);
        QCOMPARE(server.count("/api/v1/status"), looks + 1);
        live.reset();
        source.feed().stop();
    }

    void twoSourcesAtOnceEachHaveTheirOwnConversation()
    {
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        const StandIn signedIn([](const Asked& asked) { return aQkvm(asked, true); });
        const StandIn asksForAPassword([](const Asked& asked) { return aQkvm(asked, false); });
        ui::ServerSource first(u"a1b2c3d4"_s, settings, secrets, 100);
        ui::ServerSource second(u"e5f6a7b8"_s, settings, secrets, 100);
        first.connectTo(signedIn.address());
        second.connectTo(asksForAPassword.address());
        QTRY_VERIFY(first.feed().isRunning());
        QTRY_COMPARE(second.shown().stage, u"signIn"_s);
        QCOMPARE(first.shown().stage, u"wall"_s);
        QCOMPARE(first.shown().address, u"127.0.0.1:%1"_s.arg(signedIn.serverPort()));
        QCOMPARE(second.shown().address, u"127.0.0.1:%1"_s.arg(asksForAPassword.serverPort()));

        // One that leaves its wall leaves the other as it is, its turn too; and the other's
        // feed asks the other's server alone.
        const quint64 secondsTurn = second.turn();
        first.leave();
        QCOMPARE(second.shown().stage, u"signIn"_s);
        QCOMPARE(second.turn(), secondsTurn);
        QVERIFY(!second.feed().isRunning());
        QCOMPARE(asksForAPassword.count("/api/v1/status"), 0);
        QCOMPARE(asksForAPassword.count("/api/v1/wall"), 0);
    }

    void whatWasTypedForAFileGoesNowhereWhereTheWallWasComeToAgainByItsLinkMeanwhile()
    {
        // A screen signed in by its display link asks for the wall as a file, with a password;
        // before that goes, what answers at the address is asked what it is, slowly. Meanwhile
        // the server forgets the session, and the screen is back at its wall by its link: the
        // password goes nowhere. (The session's own test of this asks it of a program that is a
        // wall screen, which asks nothing of the wall as a file since R4b: so it is asked here of
        // the conversation by itself.)
        bool signedIn = false;
        bool slowOnce = false;
        const auto slow = std::make_shared<std::atomic<bool>>(true); // until the wall was come to again
        int displays = 0;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/display") {
                signedIn = true;
                ++displays;
                return Answered{
                    200,
                    R"({"ok": true, "user": {"id": "token:t1", "name": "Lobby screen", "role": "admin", "token": true}})",
                    "application/json",
                    {"Set-Cookie: qkvm_session=shown" + QByteArray::number(displays) + "; Path=/; HttpOnly"}};
            }
            if (!signedIn && asked.path != "/healthz" && asked.path != "/api/v1/session") {
                return Answered{401, R"({"code": "unauthorized", "message": "Sign in first"})"};
            }
            Answered answer = aQkvm(asked, signedIn);
            if (asked.path == "/healthz" && std::exchange(slowOnce, false)) {
                answer.held = slow;
            }
            return answer;
        });
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        ui::ServerSource source(u"a1b2c3d4"_s, settings, secrets, 100);
        ui::FilesView files;
        const QString keptAt = folder.filePath(u"wall.qkvm"_s);
        files.setDoor({[keptAt](const QString&) { return base::Result<QString>(keptAt); },
                       [] { return base::Result<QString>(QString()); }});
        const QPointer<ui::FilesView> asked(&files);
        QObject::connect(&files, &ui::FilesView::exportAsked, &source,
                         [&](quint64 turn, const QStringList& parts, const QString& passphrase,
                             const QString& password) { source.exportWall(asked, turn, parts, passphrase, password); });
        source.connectTo(server.address() + u"/#display&key=qkvm_"_s + QString(43, u'd'));
        QTRY_COMPARE(source.feed().machines().size(), 1);
        QTRY_VERIFY(server.count("/api/v1/status") >= 2);
        slowOnce = true;
        files.exportWall({u"devices"_s}, u"a passphrase of mine"_s, u"the right one"_s);
        signedIn = false;
        QTRY_COMPARE(displays, 2);
        const int looks = server.count("/api/v1/status"); // (the next is the wall's that was come to again)
        QTRY_VERIFY(server.count("/api/v1/status") > looks);
        slow->store(false);
        QTRY_VERIFY(!files.isBusy());
        QCOMPARE(files.problem(), u"The wall was left before this could be sent. Nothing was sent."_s);
        QTest::qWait(300);
        QCOMPARE(server.count("/api/v1/export"), 0);
        for (const Asked& one : std::as_const(server.asked)) {
            QVERIFY2(!one.body.contains("the right one") && !one.body.contains("a passphrase of mine"),
                     one.path.constData());
        }
        source.feed().stop();
    }

    // The outside review of 0.2.1, 3.3: a display link pasted with the address goes before a person's session kept for
    // that server ("Keep this PC signed in"). The window is a screen nobody sits at: with the person's session it
    // showed that person's wall, controls and all, the link unused and nothing said. Now the person's session goes
    // with nothing it asks, the link is handed in and its wall is the screen's, and once the link is taken the
    // person's kept session goes, so that the screen comes back by its link at its next start, never as the person.
    // Without a link pasted, the kept session is used as ever.
    void aDisplayLinkPastedWithTheAddressGoesBeforeAPersonsKeptSession()
    {
        const QByteArray hers = "s-of-anna-kept-for-thirty-days";
        bool displayed = false;
        int displays = 0;
        bool hersKeptAsTheLinkWentIn = false;
        core::testing::MemorySecrets secrets;
        QString hersKept;
        StandIn server([&](const Asked& asked) {
            const bool asHer = asked.headers.value("cookie") == "qkvm_session=" + hers;
            if (asked.path == "/api/v1/display") {
                // (Hers went with nothing, so nothing said of it then: it goes once the link is taken, not before.)
                hersKeptAsTheLinkWentIn = secrets.all.contains(hersKept);
                displayed = true;
                ++displays;
                return Answered{
                    200,
                    R"({"ok": true, "user": {"id": "token:t1", "name": "Lobby screen", )"
                    R"("role": "viewer", "token": true}})",
                    "application/json",
                    {"Set-Cookie: qkvm_session=shown" + QByteArray::number(displays) + "; Path=/; HttpOnly"}};
            }
            if (asked.path == "/api/v1/session" && !asHer && displayed) {
                return Answered{200, R"({"initialized": true, "authenticated": true, "ask_name": false, )"
                                     R"("user": {"id": "token:t1", "name": "Lobby screen", "role": "viewer", )"
                                     R"("token": true}})"};
            }
            if (!asHer && !displayed && asked.path != "/healthz" && asked.path != "/api/v1/session") {
                return Answered{401, R"({"code": "unauthorized", "message": "Sign in first"})"};
            }
            return aQkvm(asked, asHer);
        });
        const auto carriedHers = [&] {
            return std::ranges::count_if(server.asked,
                                         [&](const Asked& one) { return one.headers.value("cookie").contains(hers); });
        };
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::ServerClient named;
        QVERIFY(named.setAddress(server.address()).ok());
        hersKept = u"session at "_s + named.address().toString();
        const QString linkKept = u"display link at "_s + named.address().toString();
        secrets.all.insert(hersKept, hers);
        const QString link = u"/#display&key=qkvm_"_s + QString(43, u'd');
        const auto enteredAs = [&](const QString& address) {
            ui::ServerSource source(u"a1b2c3d4"_s, settings, secrets, 100);
            QString who;
            QObject::connect(&source, &ui::ServerSource::entered, &source,
                             [&who](const core::Account& account) { who = account.name; });
            source.connectTo(address);
            static_cast<void>(QTest::qWaitFor([&] { return !who.isEmpty(); }, 10'000));
            source.feed().stop();
            return who;
        };
        // Without a link: the person's wall, by the session kept, as ever.
        QCOMPARE(enteredAs(server.address()), u"anna"_s);
        QVERIFY(carriedHers() > 0);
        // (What her wall asked as it was left may reach the server a moment later: counted with hers before.)
        QTest::qWait(500);
        // A display link pasted with the address: the screen's wall, by the link, and nothing goes with her session.
        const qsizetype before = carriedHers();
        QCOMPARE(enteredAs(server.address() + link), u"Lobby screen"_s);
        QCOMPARE(displays, 1);
        QVERIFY(hersKeptAsTheLinkWentIn);
        QCOMPARE(carriedHers(), before);
        // The link is kept for the screen, and her session is not: at the next start it comes back by its link.
        QCOMPARE(secrets.all.value(linkKept), "qkvm_" + QByteArray(43, 'd'));
        QVERIFY(!secrets.all.contains(hersKept));
        displayed = false;
        QCOMPARE(enteredAs(server.address()), u"Lobby screen"_s);
        QCOMPARE(displays, 2);
        QCOMPARE(carriedHers(), before);
    }

    // The outside re-check of 0.2.1, n3.5, and the rest of the outside review of 0.2.1, 3.3: a display link that is
    // kept for the server goes before a person's session kept beside it (the link's taking writes the one and forgets
    // the other, and a crash between the two leaves both), as a pasted one does: the screen's wall, and nothing goes
    // with her session. And a link, kept or pasted, goes before a person whom a proxy in front of the server vouches
    // for in its word of who is signed in, which answers without any cookie: it was her wall, with its controls, on a
    // screen nobody sits at.
    void aDisplayLinkGoesBeforeAPersonsSessionKeptOrVouchedForByAProxy()
    {
        const QByteArray hers = "s-of-anna-kept-for-thirty-days";
        bool displayed = false;
        bool proxy = false;
        int displays = 0;
        core::testing::MemorySecrets secrets;
        StandIn server([&](const Asked& asked) {
            const bool asHer = asked.headers.value("cookie") == "qkvm_session=" + hers || (proxy && !displayed);
            if (asked.path == "/api/v1/display") {
                displayed = true;
                ++displays;
                return Answered{
                    200,
                    R"({"ok": true, "user": {"id": "token:t1", "name": "Lobby screen", )"
                    R"("role": "viewer", "token": true}})",
                    "application/json",
                    {"Set-Cookie: qkvm_session=shown" + QByteArray::number(displays) + "; Path=/; HttpOnly"}};
            }
            if (asked.path == "/api/v1/session" && displayed && !asHer) {
                return Answered{200, R"({"initialized": true, "authenticated": true, "ask_name": false, )"
                                     R"("user": {"id": "token:t1", "name": "Lobby screen", "role": "viewer", )"
                                     R"("token": true}})"};
            }
            if (!asHer && !displayed && asked.path != "/healthz" && asked.path != "/api/v1/session") {
                return Answered{401, R"({"code": "unauthorized", "message": "Sign in first"})"};
            }
            return aQkvm(asked, asHer);
        });
        const auto carriedHers = [&] {
            return std::ranges::count_if(server.asked,
                                         [&](const Asked& one) { return one.headers.value("cookie").contains(hers); });
        };
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::ServerClient named;
        QVERIFY(named.setAddress(server.address()).ok());
        const QString hersKept = u"session at "_s + named.address().toString();
        const QString linkKept = u"display link at "_s + named.address().toString();
        const QString link = u"/#display&key=qkvm_"_s + QString(43, u'd');
        const auto enteredAs = [&](const QString& address) {
            ui::ServerSource source(u"a1b2c3d4"_s, settings, secrets, 100);
            QString who;
            QObject::connect(&source, &ui::ServerSource::entered, &source,
                             [&who](const core::Account& account) { who = account.name; });
            source.connectTo(address);
            static_cast<void>(QTest::qWaitFor([&] { return !who.isEmpty(); }, 10'000));
            source.feed().stop();
            return who;
        };
        // Both kept (the link's taking was cut between its two writes): the screen's wall, her session not carried.
        secrets.all.insert(hersKept, hers);
        secrets.all.insert(linkKept, "qkvm_" + QByteArray(43, 'd'));
        QCOMPARE(enteredAs(server.address()), u"Lobby screen"_s);
        QCOMPARE(displays, 1);
        QCOMPARE(carriedHers(), qsizetype{0});
        QVERIFY(!secrets.all.contains(hersKept));
        // Kept and vouched for by a proxy: the link still goes first.
        displayed = false;
        proxy = true;
        QCOMPARE(enteredAs(server.address()), u"Lobby screen"_s);
        QCOMPARE(displays, 2);
        // Pasted and vouched for by a proxy.
        displayed = false;
        secrets.all.remove(linkKept);
        QCOMPARE(enteredAs(server.address() + link), u"Lobby screen"_s);
        QCOMPARE(displays, 3);
        // And with no link at all, a person the proxy vouches for has her wall, as ever.
        displayed = false;
        secrets.all.remove(linkKept);
        QCOMPARE(enteredAs(server.address()), u"anna"_s);
        QCOMPARE(displays, 3);
    }

    // The seventh re-check of the outside review of 0.2.1, v3.5: a display link's yes that comes after its source stood
    // aside gives nobody a session: come back to that server with nothing kept, nobody is signed in (before, the late
    // yes was the session that visit went with, and the screen's wall came up, with nothing pasted or kept).
    void aDisplayLinksYesAfterItsSourceStoodAsideGivesTheNextVisitNoSession()
    {
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        StandIn server([&held](const Asked& asked) {
            const bool shown = asked.headers.value("cookie") == "qkvm_session=shown1";
            if (asked.path == "/api/v1/display") {
                Answered yes{200,
                             R"({"ok": true, "user": {"id": "token:t1", "name": "Lobby screen", "role": "viewer", )"
                             R"("token": true}})",
                             "application/json",
                             {"Set-Cookie: qkvm_session=shown1; Path=/; HttpOnly"}};
                yes.held = held;
                yes.keepsItsLine = true; // (its line's end is this PC's: heardOnItsLine)
                return yes;
            }
            if (asked.path == "/api/v1/session" && shown) {
                return Answered{200, R"({"initialized": true, "authenticated": true, "ask_name": false, )"
                                     R"("user": {"id": "token:t1", "name": "Lobby screen", "role": "viewer", )"
                                     R"("token": true}})"};
            }
            if (!shown && asked.path != "/healthz" && asked.path != "/api/v1/session") {
                return Answered{401, R"({"code": "unauthorized", "message": "Sign in first"})"};
            }
            return aQkvm(asked, shown);
        });
        int answered = 0;
        server.afterAnswer = [&answered] { ++answered; };
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        ui::ServerSource source(u"a1b2c3d4"_s, settings, secrets, 100);
        QString who;
        QObject::connect(&source, &ui::ServerSource::entered, &source,
                         [&who](const core::Account& account) { who = account.name; });
        source.connectTo(server.address() + u"/#display&key=qkvm_"_s + QString(43, u'd'));
        QTRY_COMPARE(server.count("/api/v1/display"), 1);
        source.standAside();
        const int before = answered;
        held->store(false);
        // (Its yes has left the server, and this PC has heard it: heardOnItsLine.)
        QTRY_VERIFY(answered > before);
        QVERIFY(heardOnItsLine(server, "/api/v1/display"));
        // Come back with nothing pasted or kept: nobody is signed in, and nothing goes with the screen's session. (The
        // return visit's own question of who is signed in, answered, and the line for a password shown: the eighth
        // re-check of the outside review of 0.2.1, y3.3, where the first visit's question passed for it.)
        const int sessions = server.count("/api/v1/session");
        source.connectTo(server.address());
        QTRY_VERIFY(server.count("/api/v1/session") > sessions);
        QTRY_COMPARE(source.shown().stage, u"signIn"_s);
        QCOMPARE(who, QString());
        QVERIFY(!source.isAtTheWall());
        for (const Asked& one : std::as_const(server.asked)) {
            QVERIFY2(!one.headers.value("cookie").contains("shown1"), one.path.constData());
        }
        source.feed().stop();
    }

    // The eighth re-check of the outside review of 0.2.1, of v3.5: a display link's yes that comes after the source was
    // stopped asking its server again by itself (somebody typed where a server is named) gives nobody a session either:
    // come back to that server with nothing kept, nobody is signed in (before, only the source's own turn moved on, and
    // the late yes was the session of the next visit to that address, and the screen's wall came up).
    void aDisplayLinksYesAfterItsAskingAgainWasStoppedGivesTheNextVisitNoSession()
    {
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        bool up = false;
        StandIn server([&held, &up](const Asked& asked) {
            if (!up) {
                return Answered{502, "<html><head><title>502 Bad Gateway</title></head></html>", "text/html"};
            }
            const bool shown = asked.headers.value("cookie") == "qkvm_session=shown1";
            if (asked.path == "/api/v1/display") {
                Answered yes{200,
                             R"({"ok": true, "user": {"id": "token:t1", "name": "Lobby screen", "role": "viewer", )"
                             R"("token": true}})",
                             "application/json",
                             {"Set-Cookie: qkvm_session=shown1; Path=/; HttpOnly"}};
                yes.held = held;
                yes.keepsItsLine = true; // (its line's end is this PC's: heardOnItsLine)
                return yes;
            }
            if (asked.path == "/api/v1/session" && shown) {
                return Answered{200, R"({"initialized": true, "authenticated": true, "ask_name": false, )"
                                     R"("user": {"id": "token:t1", "name": "Lobby screen", "role": "viewer", )"
                                     R"("token": true}})"};
            }
            if (!shown && asked.path != "/healthz" && asked.path != "/api/v1/session") {
                return Answered{401, R"({"code": "unauthorized", "message": "Sign in first"})"};
            }
            return aQkvm(asked, shown);
        });
        int answered = 0;
        server.afterAnswer = [&answered] { ++answered; };
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        core::ServerClient named;
        QVERIFY(named.setAddress(server.address()).ok());
        const QString linkKept = u"display link at "_s + named.address().toString();
        secrets.all.insert(linkKept, "qkvm_" + QByteArray(43, 'd'));
        ui::ServerSource source(u"a1b2c3d4"_s, settings, secrets, 100);
        QString who;
        QObject::connect(&source, &ui::ServerSource::entered, &source,
                         [&who](const core::Account& account) { who = account.name; });
        // A screen that comes by its kept link, and asks its server again by itself while it is away.
        source.connectTo(server.address());
        QTRY_VERIFY(source.shown().tryingAgain);
        up = true;
        QTRY_COMPARE(server.count("/api/v1/display"), 1);
        source.stopTryingAgain();
        const int before = answered;
        held->store(false);
        // (Its yes has left the server, and this PC has heard it: heardOnItsLine.)
        QTRY_VERIFY(answered > before);
        QVERIFY(heardOnItsLine(server, "/api/v1/display"));
        // Come back with nothing kept: nobody is signed in, and nothing goes with the screen's session.
        secrets.all.remove(linkKept);
        const int sessions = server.count("/api/v1/session");
        source.connectTo(server.address());
        QTRY_VERIFY(server.count("/api/v1/session") > sessions);
        QTRY_COMPARE(source.shown().stage, u"signIn"_s);
        QCOMPARE(who, QString());
        QVERIFY(!source.isAtTheWall());
        for (const Asked& one : std::as_const(server.asked)) {
            QVERIFY2(!one.headers.value("cookie").contains("shown1"), one.path.constData());
        }
        source.feed().stop();
    }

    // The seventh re-check of the outside review of 0.2.1, x3.6: a file of the wall asked for while what answers there
    // is being asked what it is goes nowhere where the box no longer waits for it once the answer comes (it was reset:
    // the program locked, the box closed): before, it went, what was typed for it among it.
    void aFileOfTheWallGoesNowhereWhereItsBoxNoLongerWaitsOnceTheServerAnswers()
    {
        std::shared_ptr<std::atomic<bool>> healthHeld;
        // (Told as the held answer has left.)
        int answered = 0;
        StandIn server([&healthHeld, &answered](const Asked& asked) {
            Answered answer = aQkvm(asked, true);
            if (asked.path == "/healthz" && healthHeld != nullptr) {
                answer.held = std::exchange(healthHeld, nullptr);
                answer.whenOver = [&answered] { ++answered; };
            }
            return answer;
        });
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        ui::ServerSource source(u"a1b2c3d4"_s, settings, secrets, 100);
        ui::FilesView files;
        const QString keptAt = folder.filePath(u"wall.qkvm"_s);
        files.setDoor({[keptAt](const QString&) { return base::Result<QString>(keptAt); },
                       [] { return base::Result<QString>(QString()); }});
        const QPointer<ui::FilesView> asked(&files);
        QObject::connect(&files, &ui::FilesView::exportAsked, &source,
                         [&](quint64 turn, const QStringList& parts, const QString& passphrase,
                             const QString& password) { source.exportWall(asked, turn, parts, passphrase, password); });
        source.connectTo(server.address());
        QTRY_VERIFY(source.isAtTheWall());
        source.feed().stop();
        const auto held = std::make_shared<std::atomic<bool>>(true);
        const auto letGo = qScopeGuard([held] { held->store(false); });
        healthHeld = held;
        files.exportWall({u"devices"_s}, u"a passphrase of mine"_s, u"the right one"_s);
        QTRY_VERIFY(healthHeld == nullptr);
        QVERIFY(files.isBusy());
        files.reset();
        held->store(false);
        // (The server's answer has left; and this PC has had a moment to hear it.)
        QTRY_VERIFY(answered >= 1);
        QTest::qWait(500);
        QCOMPARE(server.count("/api/v1/export"), 0);
        for (const Asked& one : std::as_const(server.asked)) {
            QVERIFY2(!one.body.contains("the right one") && !one.body.contains("a passphrase of mine"),
                     one.path.constData());
        }
    }

    // The seventh re-check of the outside review of 0.2.1, x3.10: behind a proxy that gives a session with every
    // answer, of two questions of who is signed in at once the later one is told superseded. A verification of who is
    // signed in asks once more then, and is told the account (before, it was told nobody, and an incident could not be
    // opened).
    void aVerificationOfWhoIsSignedInThatIsOvertakenAsksOnceMore()
    {
        int given = 0;
        StandIn server([&given](const Asked& asked) {
            Answered answer = aQkvm(asked, true);
            if (asked.path == "/api/v1/session") {
                answer.more = {"Set-Cookie: qkvm_session=p" + QByteArray::number(++given) + "; Path=/; HttpOnly"};
            }
            return answer;
        });
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        ui::ServerSource source(u"a1b2c3d4"_s, settings, secrets, 100);
        source.connectTo(server.address());
        QTRY_VERIFY(source.isAtTheWall());
        source.feed().stop();
        QStringList told;
        const int asked = server.count("/api/v1/session");
        source.verifyAccount([&told](const QString& who) { told.append(who); });
        source.verifyAccount([&told](const QString& who) { told.append(who); });
        QTRY_COMPARE_WITH_TIMEOUT(told.size(), 2, 10'000);
        QCOMPARE(told, (QStringList{u"u1"_s, u"u1"_s}));
        // (Two asked, and one of them once more.)
        QVERIFY(server.count("/api/v1/session") >= asked + 3);
    }

    // Found in use of 0.4.0: every fifteenth look at the machines asks who is signed in, and "it is another now" was
    // said each time, whoever it was; by it the alerts page went back to the open wall once a minute. It is said where
    // the person is another, or may do other things now, and once each time.
    void thatItIsAnotherAtTheWallIsSaidOnlyWhereItIs()
    {
        QByteArray who = R"({"id": "u1", "name": "anna", "role": "admin", "token": false})";
        StandIn server([&who](const Asked& asked) {
            if (asked.path == "/api/v1/session") {
                return Answered{200, R"({"initialized": true, "authenticated": true, "ask_name": false, "user": )" +
                                         who + "}"};
            }
            return aQkvm(asked, true);
        });
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        ui::ServerSource source(u"a1b2c3d4"_s, settings, secrets, 100);
        source.connectTo(server.address());
        QTRY_VERIFY(source.isAtTheWall());
        // (Nothing else is asked from here on, so that what is shown changes by the answers of who it is alone.)
        source.feed().stop();
        Heard heard(source);
        const auto said = [&heard] { return heard.said.filter(u"who "_s); };
        // Looked at so often that it asks once, until the answer was heard: what is shown is said anew by each.
        const auto asksOnce = [&] {
            heard.said.clear();
            const int asked = server.count("/api/v1/session");
            for (int look = 0; look < 15; ++look) {
                source.looked();
            }
            return QTest::qWaitFor([&] { return !heard.said.filter(u"changed: "_s).isEmpty(); }, 20'000) &&
                   server.count("/api/v1/session") == asked + 1;
        };
        QVERIFY(asksOnce());
        QCOMPARE(said(), QStringList());
        QVERIFY(asksOnce());
        QCOMPARE(said(), QStringList());
        // Other rights of the same person, once.
        who.replace("\"admin\"", "\"operator\"");
        QVERIFY(asksOnce());
        QCOMPARE(said(), QStringList{u"who anna: wall, at, anna, stopped"_s});
        QVERIFY(!source.manages());
        QVERIFY(asksOnce());
        QCOMPARE(said(), QStringList());
        // Another name of the same person is shown, and that is all.
        who.replace("\"anna\"", "\"Anna\"");
        QVERIFY(asksOnce());
        QCOMPARE(said(), QStringList());
        QCOMPARE(source.shown().account, u"Anna"_s);
        // Another person, by the same name, once.
        who.replace("\"u1\"", "\"u2\"");
        QVERIFY(asksOnce());
        QCOMPARE(said(), QStringList{u"who Anna: wall, at, Anna, stopped"_s});
        QVERIFY(asksOnce());
        QCOMPARE(said(), QStringList());
        // And where it is asked as an incident is opened.
        const auto verified = [&] {
            heard.said.clear();
            QStringList told;
            source.verifyAccount([&told](const QString& id) { told.append(id); });
            return QTest::qWaitFor([&told] { return !told.isEmpty(); }, 20'000) ? told : QStringList();
        };
        QCOMPARE(verified(), QStringList{u"u2"_s});
        QCOMPARE(said(), QStringList());
        who.replace("\"u2\"", "\"u3\"");
        QCOMPARE(verified(), QStringList{u"u3"_s});
        QCOMPARE(said().size(), 1);
        // A display link's from now on: the wall only shows.
        who.replace("\"token\": false", "\"token\": true");
        QVERIFY(asksOnce());
        QCOMPARE(said().size(), 1);
        QVERIFY(asksOnce());
        QCOMPARE(said(), QStringList());
        // Left, and come to again: who is there then is told as somebody who came, and not once more after it.
        source.leave();
        QVERIFY(!source.isAtTheWall());
        source.connectTo(server.address());
        QTRY_VERIFY(source.isAtTheWall());
        source.feed().stop();
        QVERIFY(asksOnce());
        QCOMPARE(said(), QStringList());
    }

    // The same of a display link that is taken again once its session is gone: the screen is who it was.
    void aDisplayLinkThatIsTakenAgainIsNobodyElse()
    {
        const QByteArray screen = R"({"id": "token:t1", "name": "Lobby screen", "role": "viewer", "token": true})";
        bool signedIn = false;
        int displays = 0;
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/api/v1/display") {
                signedIn = true;
                ++displays;
                return Answered{
                    200,
                    R"({"ok": true, "user": )" + screen + "}",
                    "application/json",
                    {"Set-Cookie: qkvm_session=shown" + QByteArray::number(displays) + "; Path=/; HttpOnly"}};
            }
            if (asked.path == "/api/v1/session") {
                return Answered{200, R"({"initialized": true, "authenticated": )" +
                                         QByteArray(signedIn ? "true" : "false") + R"(, "ask_name": false, "user": )" +
                                         (signedIn ? screen : QByteArray("null")) + "}"};
            }
            if (!signedIn && asked.path != "/healthz") {
                return Answered{401, R"({"code": "unauthorized", "message": "Sign in first"})"};
            }
            return aQkvm(asked, true);
        });
        QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        core::testing::MemorySecrets secrets;
        ui::ServerSource source(u"a1b2c3d4"_s, settings, secrets, 100);
        source.connectTo(server.address() + u"/#display&key=qkvm_"_s + QString(43, u'd'));
        QTRY_COMPARE(source.feed().machines().size(), 1);
        const Heard heard(source);
        signedIn = false;
        QTRY_COMPARE(displays, 2);
        const int looks = server.count("/api/v1/status");
        QTRY_VERIFY(server.count("/api/v1/status") >= looks + 2);
        QCOMPARE(heard.said.filter(u"who "_s), QStringList());
        source.feed().stop();
    }
};

QTEST_GUILESS_MAIN(TestServerSource)
#include "test_server_source.moc"
