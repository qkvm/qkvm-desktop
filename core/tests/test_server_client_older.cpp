#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <qkvm/core/server_client.h>

#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::StandIn;

namespace {

constexpr const char* aMark = core::testing::aTarget;

// A file of an image to upload, of its own each time, in a folder that goes with the program.
std::unique_ptr<QFile> anImage()
{
    static QTemporaryDir folder;
    static int made = 0;
    return std::make_unique<QFile>(folder.filePath(u"small-%1.iso"_s.arg(++made)));
}

// What a qKVM server says of itself where it says this version; nothing: none.
QByteArray healthOf(const std::optional<QByteArray>& version)
{
    QJsonObject said{{u"status"_s, u"ok"_s}, {u"api"_s, QJsonArray{u"v1"_s}}};
    if (version) {
        said[u"version"_s] = QString::fromLatin1(*version);
    }
    return QJsonDocument(said).toJson(QJsonDocument::Compact);
}

// A qKVM server of one machine, "pc", at a tile it marks (from 0.4.0; `marks`): it says what it is as `health` says
// (as it is when it is asked, its answer held back while `healthHeld` says so), and does whatever it is asked.
struct Server {
    QByteArray health;
    bool marks = true;
    std::shared_ptr<std::atomic<bool>> healthHeld;
    StandIn server{[this](const Asked& asked) {
        const QByteArray path = asked.path;
        if (path == "/healthz") {
            Answered said{200, health};
            said.held = healthHeld;
            return said;
        }
        if (path == "/api/v1/status") {
            // (Written by QJsonDocument: moc misreads a raw text that ends in a quote.)
            QJsonObject row{{u"state"_s, u"online"_s},
                            {u"atx"_s, QJsonObject{{u"enabled"_s, true}, {u"power"_s, true}}}};
            if (marks) {
                row[u"target"_s] = QString::fromLatin1(aMark);
            }
            return Answered{200, QJsonDocument(QJsonObject{{u"pc"_s, row}}).toJson(QJsonDocument::Compact)};
        }
        if (path.startsWith("/api/v1/devices/pc/actions")) {
            return Answered{200, R"({"ok": true, "note": null})"};
        }
        if (path.startsWith("/api/v1/devices/pc/console")) {
            return Answered{200, QJsonDocument(QJsonObject{{u"url"_s, u"https://pc.example/console?pass=abc"_s}})
                                     .toJson(QJsonDocument::Compact)};
        }
        if (path.startsWith("/api/v1/devices/pc/view")) {
            return Answered{200, R"({"ok": true, "amt_view": "live"})"};
        }
        if (path.startsWith("/api/v1/devices/pc/media/upload")) {
            return Answered{200, R"({"ok": true, "sha256": null})"};
        }
        if (path.startsWith("/api/v1/devices/pc/media")) {
            return Answered{200, R"({"ok": true, "note": null, "mounted": null})"};
        }
        if (path.startsWith("/api/v1/devices/pc/live")) {
            return Answered{200, R"({"v": 2, "ticket": "p4ss-for-one-line_0123456789"})"};
        }
        return Answered{404, R"({"code": "not_found", "message": "Unknown"})"};
    }};
    core::ServerClient client;
    explicit Server(QByteArray said) : health(std::move(said))
    {
        static_cast<void>(client.setAddress(server.address()));
        client.setSession(QByteArray(43, 's'));
    }
    // Whether anything but what the server is (and a live line's pass) was asked of it, from the question of this
    // number on.
    bool actedOn(qsizetype from = 0) const
    {
        return std::any_of(server.asked.cbegin() + from, server.asked.cend(), [](const Asked& asked) {
            return asked.path != "/healthz" && !asked.path.startsWith("/api/v1/devices/pc/live");
        });
    }
};

// Has `kind` done to "pc", named as a wall 0.4.0 names it (`target`, of media its list's `listed`), or by nothing
// (`named` false); and what came of it: nothing, or why not.
std::optional<base::Error> doTo(Server& at, const QString& kind, bool named = true)
{
    std::optional<std::optional<base::Error>> came;
    const auto heard = [&came](const auto& answer) {
        came = answer.ok() ? std::optional<base::Error>() : std::optional<base::Error>(answer.error());
    };
    const QString mark = named ? QString::fromLatin1(aMark) : QString();
    core::ServerClient& client = at.client;
    if (kind == "power"_L1 || kind == "keys"_L1 || kind == "text"_L1 || kind == "setup"_L1) {
        core::Action what = core::Action::plain(kind == "power"_L1 ? u"atx_power"_s : kind);
        if (kind == "keys"_L1) {
            what.keys = u"ControlLeft,KeyC"_s;
        } else if (kind == "text"_L1) {
            what.kind = u"text"_s;
            what.text = u"secret words"_s;
        } else if (kind == "setup"_L1) {
            what.kind = u"bios_setup"_s;
            what.askedOn = true;
        }
        what.target = mark;
        client.act(u"pc"_s, what, heard);
    } else if (kind == "mount"_L1) {
        core::MediaMount mount;
        mount.image = u"debian-13.iso"_s;
        mount.machine = u"PC"_s;
        mount.listed = mark;
        client.mountMedia(u"pc"_s, mount, heard);
    } else if (kind == "unmount"_L1) {
        client.unmountMedia(u"pc"_s, u"debian-13.iso"_s, u"PC"_s, mark, heard);
    } else if (kind == "delete"_L1) {
        client.deleteMedia(u"pc"_s, u"debian-13.iso"_s, u"PC"_s, mark, heard);
    } else if (kind == "upload"_L1) {
        std::unique_ptr<QFile> image = anImage();
        if (!image->open(QIODevice::ReadWrite) || image->write(QByteArray(1000, 'i')) != 1000 || !image->seek(0)) {
            return base::Error{"test", "The image could not be made."};
        }
        client.uploadMedia(u"pc"_s, u"small.iso"_s, u"PC"_s, mark, std::move(image), heard);
        if (!QTest::qWaitFor([&came] { return came.has_value(); }, 20000)) {
            return base::Error{"never", "It was never answered."};
        }
        return *came;
    } else if (kind == "console"_L1) {
        client.askConsole(u"pc"_s, mark, heard);
    } else if (kind == "view"_L1) {
        client.setView(u"pc"_s, u"live"_s, mark, heard);
    }
    if (!QTest::qWaitFor([&came] { return came.has_value(); }, 20000)) {
        return base::Error{"never", "It was never answered."};
    }
    return *came;
}

const QStringList& kinds()
{
    static const QStringList all{u"power"_s,  u"keys"_s,   u"text"_s,    u"setup"_s, u"mount"_s,  u"unmount"_s,
                                 u"delete"_s, u"upload"_s, u"console"_s, u"view"_s,  u"control"_s};
    return all;
}

// Whether keyboard and mouse were had on a live line of "pc", by its pass and the line: what the line said when
// they were asked for; nothing on the line but its pass where they were not. Its pass asked for as the wall would
// name the machine: by its target where the server reads one, and else by its tile alone (a server before 0.4.0,
// whose machines are looked at as ever); where neither is given (a version that cannot be read, of a server that may
// name them), there is no line, and why.
// A live line of "pc", open, as controlOf opens it; or why there is none.
base::Result<std::unique_ptr<core::Live>> lineOf(Server& at)
{
    std::unique_ptr<core::Live> live;
    std::optional<base::Error> refused;
    for (const QString& target : {QString::fromLatin1(aMark), QString()}) {
        refused.reset();
        at.client.openLive(u"pc"_s, target, {1280, 20}, [&](base::Result<std::unique_ptr<core::Live>> made) {
            if (made) {
                live = std::move(made).value();
            } else {
                refused = made.error();
            }
        });
        if (!QTest::qWaitFor([&] { return live != nullptr || refused.has_value(); }, 20000)) {
            return base::Error{"never", "No live line came."};
        }
        if (!refused || refused->code != core::notWhereItWas) {
            break;
        }
    }
    if (refused) {
        return *refused;
    }
    if (!QTest::qWaitFor([&] { return live->isOpen(); }, 20000)) {
        return base::Error{"never", "The live line did not open."};
    }
    return live;
}

std::optional<base::Error> controlOf(Server& at)
{
    base::Result<std::unique_ptr<core::Live>> made = lineOf(at);
    if (!made) {
        return made.error();
    }
    std::unique_ptr<core::Live> live = std::move(made).value();
    std::optional<std::optional<base::Error>> came;
    QObject::connect(live.get(), &core::Live::controlChanged, live.get(),
                     [&came](bool on, const QString& code, const QString& message) {
                         came = on ? std::optional<base::Error>()
                                   : std::optional<base::Error>(base::Error{code.toStdString(), message.toStdString()});
                     });
    const qsizetype words = at.server.count("/healthz");
    live->askControl(true);
    // (A server's yes, where the asking went: the line says it as the server says it.)
    if (!QTest::qWaitFor([&] { return came.has_value() || !at.server.live.saidOf(u"control"_s).isEmpty(); }, 20000)) {
        return base::Error{"never", "Keyboard and mouse were neither asked for nor refused."};
    }
    // The asking had the server's word asked anew, once, whatever was heard as the line opened (the outside review of
    // 0.4.0, F3).
    if (at.server.count("/healthz") != words + 1) {
        return base::Error{"not_asked_anew", "The server's word was not asked once as keyboard and mouse were."};
    }
    if (!came) {
        at.server.live.say({{u"t"_s, u"control"_s}, {u"on"_s, true}});
        if (!QTest::qWaitFor([&came] { return came.has_value(); }, 20000)) {
            return base::Error{"never", "The server's yes was not heard."};
        }
    }
    // (Nothing more said on the line meanwhile, however long: whatever was to go has gone.)
    QTest::qWait(50);
    live->close();
    return *came;
}

} // namespace

// What acts on a machine goes only to a qKVM server that says it is 0.4.0 or later (the outside security review of
// 0.3.0, 8-F2). One before 0.4.0 picks the machine an action is for by its tile alone, and does it to whatever machine
// is at the tile by then: an action, a start into BIOS setup, a change of media or an upload, a way into a console, a
// PC's view, and keyboard and mouse on a live line are refused for it, and nothing of them is sent. So for one that
// says no version, one whose version cannot be read, and a pre-release of 0.4.0; and its word is asked anew right
// before anything acts, however fresh. Its machines are still looked at.
class TestServerClientOlder : public QObject {
    Q_OBJECT

private slots:
    void whatActsOnAMachineGoesOnlyToAServerThatSays040OrLater_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<QByteArray>("now");
        QTest::addColumn<bool>("goes");
        const QByteArray v032 = healthOf("0.3.2");
        const QByteArray v040 = healthOf("0.4.0");
        const QList<std::pair<const char*, QByteArray>> older{
            {"0.3.2", v032},
            {"0.3.9", healthOf("0.3.9")},
            {"no version said", healthOf(std::nullopt)},
            {"a version that cannot be read", healthOf("0.4.x")},
            {"a version said as nothing", healthOf("")},
            {"a version said as a number", R"({"status": "ok", "version": 4, "api": ["v1"]})"},
            {"a version with a space before it", healthOf(" 0.4.0")},
            {"two numbers", healthOf("0.4")},
            {"an alpha of 0.4.0", healthOf("0.4.0a1")},
            {"a beta of 0.4.0", healthOf("0.4.0b2")},
            {"a release candidate of 0.4.0", healthOf("0.4.0rc1")},
            {"a development build of 0.4.0", healthOf("0.4.0.dev0")},
        };
        for (const QString& kind : kinds()) {
            for (const auto& [name, said] : older) {
                QTest::addRow("%s, %s", qPrintable(kind), name) << kind << said << said << false;
            }
            // A word heard before that said 0.4.0, and the server put back since: asked anew, and refused by what it
            // says now.
            QTest::addRow("%s, 0.3.2 after a word of 0.4.0", qPrintable(kind)) << kind << v040 << v032 << false;
            QTest::addRow("%s, 0.4.0", qPrintable(kind)) << kind << v040 << v040 << true;
            // And put forward to 0.4.0 since a word of 0.3.2: asked anew, and sent.
            QTest::addRow("%s, 0.4.0 after a word of 0.3.2", qPrintable(kind)) << kind << v032 << v040 << true;
        }
        // Its three numbers, as numbers; anything after them that is no pre-release changes nothing.
        for (const char* later : {"0.4.1", "0.4.10", "0.10.0", "1.0.0", "0.4.0.post1", "0.4.0+local.2", "0.4.1rc1"}) {
            QTest::addRow("power, %s", later) << u"power"_s << healthOf(later) << healthOf(later) << true;
        }
    }
    void whatActsOnAMachineGoesOnlyToAServerThatSays040OrLater()
    {
        QFETCH(const QString, kind);
        QFETCH(const QByteArray, before);
        QFETCH(const QByteArray, now);
        QFETCH(const bool, goes);
        // Its word heard first, a moment before; where the server was put back or forward since, the word heard says
        // the other version, and is older than one look of the wall by the time anything is asked (a live line's pass
        // is asked anew only then, or where it names its machine, as any picture of it).
        const bool control = kind == "control"_L1;
        const bool changed = before != now;
        Server at(before);
        if (changed) {
            at.client.setVersionWordMs(1);
        }
        std::optional<bool> heard;
        at.client.askHealth([&heard](const base::Result<core::Health>& said) { heard = said.ok(); });
        QTRY_VERIFY(heard.has_value());
        QVERIFY(*heard);
        if (changed) {
            QTest::qWait(20);
        }
        at.health = now;
        const std::optional<base::Error> came = control ? controlOf(at) : doTo(at, kind);
        if (goes) {
            QVERIFY2(!came, came ? came->message.c_str() : "");
            QVERIFY(control ? !at.server.live.saidOf(u"control"_s).isEmpty() : at.actedOn());
        } else if (control && came && came->code == core::notWhereItWas) {
            // (Its pass refused already: a version that cannot be read is no word that it names no machine, nor that
            // it reads a name. No line, and nothing said of keyboard and mouse.)
            QVERIFY(at.server.live.lines == 0);
        } else {
            if (!came) {
                QFAIL("it went");
            }
            QCOMPARE(came->code, std::string(core::olderServer));
            QVERIFY2(came->message.starts_with(core::olderServerSaid), came->message.c_str());
            // Nothing of it went: the server was asked what it is, and nothing else (a live line's pass aside, whose
            // line said nothing but its pass).
            QVERIFY(!at.actedOn());
            QVERIFY(at.server.live.saidOf(u"control"_s).isEmpty());
        }
        // The server's word was asked anew right before it, however fresh the one heard. (A live line's pass of a
        // machine named by its tile alone only where that word is older than a look of the wall: a pass is no more
        // than a picture of it, and what the line would take is refused on it, as above. Keyboard and mouse asked for
        // on a line that opened have it asked once more, as they are asked: controlOf holds that, F3.)
        const qsizetype asking = control && !(came && came->code == core::notWhereItWas) ? 1 : 0;
        if (!control || goes || changed) {
            QCOMPARE(at.server.count("/healthz") - asking, 2);
        }
        // And the menus of its machines say whether anything may be done to them.
        QCOMPARE(at.client.keptToLooking().isEmpty(), goes);
    }

    // What names no machine (a wall before 0.4.0 names none) goes to no server: refused as a server older than 0.4.0,
    // and, of one that says 0.4.0 or later (which would do it to whatever machine is at the tile), as a wall that is to
    // be looked at again.
    void whatNamesNoMachineGoesToNoServer_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QByteArray>("version");
        QTest::addColumn<QString>("code");
        for (const QString& kind : kinds()) {
            if (kind == "control"_L1) {
                continue;
            }
            QTest::addRow("%s, 0.3.2", qPrintable(kind))
                << kind << "0.3.2"_ba << QString::fromLatin1(core::olderServer);
            QTest::addRow("%s, 0.4.0", qPrintable(kind))
                << kind << "0.4.0"_ba << QString::fromLatin1(core::notWhereItWas);
        }
    }
    void whatNamesNoMachineGoesToNoServer()
    {
        QFETCH(const QString, kind);
        QFETCH(const QByteArray, version);
        QFETCH(const QString, code);
        Server at(healthOf(version));
        // (Its word heard first: what names none waits for nothing.)
        std::optional<bool> heard;
        at.client.askHealth([&heard](const base::Result<core::Health>& said) { heard = said.ok(); });
        QTRY_VERIFY(heard.has_value());
        const std::optional<base::Error> came = doTo(at, kind, false);
        if (!came) {
            QFAIL("it went");
        }
        QCOMPARE(QString::fromStdString(came->code), code);
        QVERIFY(!at.actedOn());
    }

    // Where its word was not heard yet, what acts on a machine asks it first, and goes by it; a live line opened before
    // any was heard keeps to looking. Its menus say that nothing may be done to its machines until a word says 0.4.0 or
    // later, and they are looked at meanwhile as ever.
    void whereNoWordWasHeardYetItIsAskedFirst_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QByteArray>("version");
        QTest::addColumn<bool>("goes");
        for (const QString& kind : {u"power"_s, u"setup"_s, u"upload"_s, u"console"_s, u"view"_s}) {
            QTest::addRow("%s, 0.3.2", qPrintable(kind)) << kind << "0.3.2"_ba << false;
            QTest::addRow("%s, 0.4.0", qPrintable(kind)) << kind << "0.4.0"_ba << true;
        }
        QTest::addRow("control, 0.3.2") << u"control"_s << "0.3.2"_ba << false;
        QTest::addRow("control, 0.4.0") << u"control"_s << "0.4.0"_ba << true;
    }
    void whereNoWordWasHeardYetItIsAskedFirst()
    {
        QFETCH(const QString, kind);
        QFETCH(const QByteArray, version);
        QFETCH(const bool, goes);
        Server at(healthOf(version));
        // (A server before 0.4.0 names no machine in its rows.)
        at.marks = goes;
        QCOMPARE(at.client.keptToLooking(), QString::fromUtf8(core::olderServerSaid));
        std::optional<bool> looked;
        at.client.askStatus([&looked](const auto& said) { looked = said.ok(); });
        QTRY_VERIFY(looked.has_value());
        QVERIFY(*looked);
        QCOMPARE(at.server.count("/healthz"), 0);
        const qsizetype looks = at.server.asked.size();
        const std::optional<base::Error> came = kind == "control"_L1 ? controlOf(at) : doTo(at, kind);
        if (goes) {
            QVERIFY2(!came, came ? came->message.c_str() : "");
            QVERIFY(kind == "control"_L1 ? !at.server.live.saidOf(u"control"_s).isEmpty() : at.actedOn(looks));
            // (Keyboard and mouse on a live line: asked for its pass, and again as they are asked for, F3.)
            QCOMPARE(at.server.count("/healthz"), kind == "control"_L1 ? 2 : 1);
            QCOMPARE(at.client.keptToLooking(), QString());
        } else {
            if (!came) {
                QFAIL("it went");
            }
            QCOMPARE(came->code, std::string(core::olderServer));
            QVERIFY(!at.actedOn(looks));
            QVERIFY(at.server.live.saidOf(u"control"_s).isEmpty());
            // (A live line's pass is no action: with no word heard it goes unasked, and its line keeps to looking, as
            // one of a server whose word is older does, until keyboard and mouse are asked for on it, which have the
            // word asked then, and are refused by it: the outside review of 0.4.0, F3.)
            QCOMPARE(at.server.count("/healthz"), 1);
        }
    }

    // What acts on a machine goes by the server's own word of what it is, asked after it: not by a look asked after it
    // (the rows of how its machines are, or its wall) that names its machines, as a pre-release of 0.4.0 names them
    // too, while the only word of its own that has come was asked before it.
    void whatActsWaitsForAWordOfItsOwnNotForALookThatNamesItsMachines()
    {
        Server at(healthOf("0.4.0"));
        std::optional<bool> heard;
        at.client.askHealth([&heard](const base::Result<core::Health>& said) { heard = said.ok(); });
        QTRY_VERIFY(heard.has_value());
        QVERIFY(*heard);
        const auto actOn = [&at](const QString& kind, std::optional<std::optional<base::Error>>& came) {
            core::Action what = core::Action::plain(kind);
            what.keys = kind == "keys"_L1 ? u"ControlLeft,KeyC"_s : QString();
            what.target = QString::fromLatin1(aMark);
            at.client.act(u"pc"_s, what, [&came](const base::Result<core::Done>& answer) {
                came = answer.ok() ? std::optional<base::Error>() : std::optional<base::Error>(answer.error());
            });
        };
        // A press: its word is asked after it, as 0.4.0 still, and held on its way.
        at.healthHeld = std::make_shared<std::atomic<bool>>(true);
        std::optional<std::optional<base::Error>> first;
        actOn(u"atx_power"_s, first);
        QTRY_COMPARE(at.server.count("/healthz"), 2);
        // The server is put to a pre-release of 0.4.0, which names its machines and is not acted on. Keys are pressed:
        // they wait for that asking; and the rows of how its machines are, asked after them, name the machine.
        at.health = healthOf("0.4.0rc1");
        std::optional<std::optional<base::Error>> second;
        actOn(u"keys"_s, second);
        std::optional<bool> looked;
        at.client.askStatus([&looked](const auto& said) { looked = said.ok(); });
        QTRY_VERIFY(looked.has_value());
        QVERIFY(*looked);
        // The word asked before the keys comes: the press, asked before it, goes by it; the keys wait for one asked
        // after them, and go by that one.
        at.healthHeld->store(false);
        QTRY_VERIFY(first.has_value() && second.has_value());
        if (!first || !second) {
            QFAIL("no answer came");
        }
        const std::optional<base::Error>& pressed = *first;
        const std::optional<base::Error>& typed = *second;
        QVERIFY2(!pressed, pressed ? pressed->message.c_str() : "");
        if (!typed) {
            QFAIL("the keys went");
        }
        QCOMPARE(typed->code, std::string(core::olderServer));
        QCOMPARE(at.server.count("/api/v1/devices/pc/actions"), 1);
        QCOMPARE(at.server.count("/healthz"), 3);
        const auto sent = std::find_if(at.server.asked.cbegin(), at.server.asked.cend(), [](const Asked& asked) {
            return asked.path.startsWith("/api/v1/devices/pc/actions");
        });
        QVERIFY(sent != at.server.asked.cend());
        QCOMPARE(QJsonDocument::fromJson(sent->body).object().value(u"action"_s).toString(), u"atx_power"_s);
    }

    // A live line that stays open while its server is put to another version in place: keyboard and mouse asked for
    // on it ask the server's word anew, and go by that, as an action does. A server put to 0.4.0 from before it has
    // them asked for on the line it showed its machine on, which is not opened again; one put back before 0.4.0, or to
    // a pre-release of it, refuses them, nothing said on the line (the outside review of 0.4.0, F3). So too where they
    // are taken over from whoever the server says holds them.
    void aLineThatStaysAsksTheServersWordAnewForKeyboardAndMouse_data()
    {
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<QByteArray>("after");
        QTest::addColumn<bool>("goes");
        QTest::addColumn<bool>("take");
        for (const bool take : {false, true}) {
            const QByteArray how = take ? ", taken over" : "";
            QTest::newRow(("put to 0.4.0" + how).constData())
                << QByteArray("0.3.2") << QByteArray("0.4.0") << true << take;
            QTest::newRow(("put to 0.4.1 from a pre-release" + how).constData())
                << QByteArray("0.4.0rc1") << QByteArray("0.4.1") << true << take;
            QTest::newRow(("put back to 0.3.2" + how).constData())
                << QByteArray("0.4.0") << QByteArray("0.3.2") << false << take;
            QTest::newRow(("put to a pre-release" + how).constData())
                << QByteArray("0.4.0") << QByteArray("0.4.0rc1") << false << take;
        }
    }
    void aLineThatStaysAsksTheServersWordAnewForKeyboardAndMouse()
    {
        QFETCH(QByteArray, before);
        QFETCH(QByteArray, after);
        QFETCH(bool, goes);
        QFETCH(bool, take);
        Server at(healthOf(before));
        std::optional<bool> heard;
        at.client.askHealth([&heard](const base::Result<core::Health>& said) { heard = said.ok(); });
        QTRY_VERIFY(heard.has_value());
        base::Result<std::unique_ptr<core::Live>> made = lineOf(at);
        if (!made) {
            QFAIL(made.error().message.c_str());
        }
        std::unique_ptr<core::Live> live = std::move(made).value();
        const qsizetype words = at.server.count("/healthz");
        at.health = healthOf(after);
        std::optional<std::optional<base::Error>> came;
        QObject::connect(live.get(), &core::Live::controlChanged, live.get(),
                         [&came](bool on, const QString& code, const QString& message) {
                             came = on ? std::optional<base::Error>()
                                       : std::optional<base::Error>(
                                             base::Error{code.toStdString(), message.toStdString()});
                         });
        if (take) {
            // (Held by somebody else, as the server says on the line.)
            at.server.live.say({{u"t"_s, u"control"_s},
                                {u"on"_s, false},
                                {u"code"_s, u"taken"_s},
                                {u"by"_s, u"Someone"_s},
                                {u"from"_s, u"ref-1"_s}});
            QTRY_COMPARE(live->controlOwner().reference, u"ref-1"_s);
            came.reset();
            live->takeOver(u"ref-1"_s);
        } else {
            live->askControl(true);
        }
        if (goes) {
            QTRY_VERIFY(!at.server.live.saidOf(u"control"_s).isEmpty());
            QVERIFY(at.server.count("/healthz") > words);
            QVERIFY(!came.has_value());
            QCOMPARE(at.server.live.saidOf(u"control"_s).last().value(u"take"_s).toBool(), take);
            at.server.live.say({{u"t"_s, u"control"_s}, {u"on"_s, true}});
            QTRY_VERIFY(came.has_value());
            if (!came || *came) {
                QFAIL("keyboard and mouse were not had");
            }
            QVERIFY(live->hasControl());
        } else {
            QTRY_VERIFY(came.has_value());
            if (!came || !*came) {
                QFAIL("keyboard and mouse were had");
            }
            const base::Error& why = **came;
            QCOMPARE(why.code, std::string(core::olderServer));
            QVERIFY(at.server.count("/healthz") > words);
            QTest::qWait(50);
            QVERIFY(at.server.live.saidOf(u"control"_s).isEmpty());
            QVERIFY(!live->hasControl());
        }
        live->close();
    }

    // Nor is anything taken over on a live line of such a server: refused with the same sentence, nothing said on the
    // line, and keyboard and mouse given back as nothing.
    void aLineOfAServerBefore040TakesNothingOver()
    {
        Server at(healthOf("0.3.2"));
        std::optional<bool> heard;
        at.client.askHealth([&heard](const base::Result<core::Health>& said) { heard = said.ok(); });
        QTRY_VERIFY(heard.has_value());
        std::unique_ptr<core::Live> live;
        at.client.openLive(u"pc"_s, QString(), {1280, 20}, [&live](base::Result<std::unique_ptr<core::Live>> made) {
            QVERIFY(made.ok());
            live = std::move(made).value();
        });
        QTRY_VERIFY(live != nullptr);
        QTRY_VERIFY(live->isOpen());
        QList<std::tuple<bool, QString, QString>> told;
        connect(live.get(), &core::Live::controlChanged, this,
                [&told](bool on, const QString& code, const QString& message) { told.append({on, code, message}); });
        live->takeOver(u"someone"_s);
        QTRY_COMPARE(told.size(), 1);
        QCOMPARE(told.constFirst(), std::make_tuple(false, QString::fromLatin1(core::olderServer),
                                                    QString::fromUtf8(core::olderServerSaid)));
        live->askControl(false);
        QTRY_COMPARE(told.size(), 2);
        QCOMPARE(told.constLast(), std::make_tuple(false, QString(), QString()));
        QVERIFY(!live->hasControl());
        QTest::qWait(50);
        QVERIFY(at.server.live.saidOf(u"control"_s).isEmpty());
        QCOMPARE(at.server.live.said.size(), 1); // its pass, and nothing else
        live->close();
    }
};

QTEST_GUILESS_MAIN(TestServerClientOlder)
#include "test_server_client_older.moc"
