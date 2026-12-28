#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrlQuery>

#include <qkvm/core/folder_rights.h>
#include <qkvm/core/kvmd_codes.h>
#include <qkvm/core/local_wall.h>
#include <qkvm/core/server_client.h>
#include <qkvm/core/wall_feed.h>

#include "actions_view.h"
#include "keys_by_hand.h"
#include "machine_actions.h"
#include "made_up_kvm.h"
#include "memory_secrets.h"
#include "rights_by_hand.h"
#include "stand_in.h"
#include "turns_of_this_thread.h"
#include "wall_view.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::MadeUpKvm;
using core::testing::MemorySecrets;
using core::testing::StandIn;

namespace {

class HeldLive final : public core::Live {
public:
    bool isOpen() const override { return true; }
    void setNeed(Need) override {}
    void askForAKeyFrame() override {}
    void askControl(bool on) override { requests.append(on); }
    bool hasControl() const override { return held; }
    void key(int usage, bool down) override { keys.append({usage, down}); }
    void pointerAt(int, int) override {}
    void pointerBy(int, int) override {}
    void button(int, bool) override {}
    void wheel(int, int) override {}
    void releaseAll() override {}
    void close() override {}
    // (And where it says a word of its own with it, `code` and `message`.)
    void answer(bool on, const QString& code = {}, const QString& message = {})
    {
        held = on;
        emit controlChanged(on, code, message);
    }
    bool held = false;
    QList<bool> requests;
    // Each key it was told of, by its USB number, and whether it went down.
    QList<std::pair<int, bool>> keys;
};

// A QKVM for these tests: a wall of a KVM with three computers behind it and a power board, and of
// a server. It does what it is asked, or what a test tells it to answer, and remembers what it was
// asked to do.
struct Pretended {
    // Everything that was asked to be done, in the order it came: the action as it was sent, and
    // under "machine" to which machine.
    QList<QJsonObject> acted;
    // What is answered to that; without one, that it was done.
    std::function<Answered(const QJsonObject& action)> onAction;
    QJsonArray saved{QJsonObject{{u"id"_s, u"a1"_s},
                                 {u"name"_s, u"Lock it"_s},
                                 {u"kind"_s, u"keys"_s},
                                 {u"keys"_s, u"MetaLeft,KeyL"_s},
                                 {u"enter"_s, false},
                                 {u"danger"_s, false},
                                 {u"changed"_s, 1}}};
    QJsonArray wake{QJsonObject{{u"mac"_s, u"00:11:22:aa:bb:cc"_s}, {u"name"_s, u"Backup box"_s}}};
    bool serverIsOn = true;
    // Whether its status says the server's power at all (null where it does not: not known).
    bool serverPowerSaid = true;
    bool kvmIsThere = true;
    // Where the server says its KVM is (an admin may edit that there).
    QString kvmHost = u"192.168.1.22"_s;
    std::optional<QStringList> capabilities;
    std::optional<QStringList> serverCapabilities;
    // What its KVM says it is (`about`), and what it says of its firmware to an admin (0.6.0: `firmware`); none: not
    // said.
    QJsonObject kvmAbout;
    std::optional<QJsonValue> kvmFirmware;
    // More KVMs on the wall, after the server: "n1", "n2", … called "Node 1", "Node 2", …, each
    // with one computer and no power board; and where the server says one of them is, where a test edits that.
    int more = 0;
    QHash<QString, QString> nodeHosts;
    // What their status says they can do, all of them alike (without it: nothing is said, as before).
    std::optional<QStringList> nodeCapabilities;
    int savedAsked = 0;
    int wakeAsked = 0;
    int statusAsked = 0;
    // Whether how the machines are is asked in vain: the line drops.
    bool statusDrops = false;
    // Where set: the answer to how the machines are is held back until this goes false (a read that is slow).
    std::shared_ptr<std::atomic<bool>> statusHeld;
    int mediaAsked = 0;
    // The images its media list names (without one, none), and what a change of them (a mount, an unmount, a deletion)
    // is answered with; without one, that it was done. How often one was asked.
    QJsonArray mediaImages;
    std::function<Answered()> onMediaChange;
    int mediaChanged = 0;
    // How often a pass into a console was asked for, and what is answered to that; without one, a
    // pass into the server's console.
    int consoleAsked = 0;
    std::function<Answered()> onConsole;
    // (0.4.0) Where else the server is opened, as its wall lists it (`open_in`); none where empty.
    QJsonObject openIn;
    // A PC with Intel AMT on the wall too, last: "amt", called "Front desk", in this view; every view
    // it was asked to be put in; and what is answered to that (without one, that it is in it now).
    bool amtIsThere = false;
    QString amtView = u"stills"_s;
    // (0.6.0) The KVM needs a two-factor code: its status says so until one is taken. Every code that was typed for it,
    // as it came; and what is answered to that (without one, that it was taken).
    bool kvmNeedsACode = false;
    QList<QJsonObject> codesTyped;
    std::function<Answered()> onCode;
    // Whether its server says its view at all (0.2.2 says none: no `amt_view`, no `amt.view`).
    bool amtViewSaid = true;
    QStringList viewsAsked;
    std::function<Answered()> onView;
    // What is answered to the computers a KVM can wake; without one, `wake`.
    std::function<Answered()> onWake;
    // Every view it was asked to be put in, as it was asked.
    QList<QJsonObject> viewBodies;
    // A server 0.4.0, as it is unless a test says otherwise: each machine of its wall is named with the machine its
    // tile is at (`target`), here a mark made of its id, or the one a test gives it; and a KVM's status says that it
    // has several inputs. As released, each row of its status says the machine it was found at, and a read asked for
    // another machine than its tile is at now (the computers to wake, a console, a list of images, `?target=`) is
    // refused, 409 machine_changed, nothing asked.
    bool targets = true;
    // What it says it is (/healthz).
    QByteArray version = "0.4.0";
    // A server before 0.4.0: it says an older version, and its wall names no machine. Nothing that acts on one of its
    // machines goes to it (the outside security review of 0.3.0, 8-F2).
    void before040()
    {
        targets = false;
        version = "0.3.2";
    }
    // The computers to wake, the consoles and the lists of images asked, each by its address as it came.
    QList<QByteArray> reads;
    QHash<QString, QString> marks;
    QString markOf(const QString& id) const
    {
        return marks.value(id,
                           QString::fromLatin1(QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Md5).toHex()));
    }
    // Which of the KVM's three computers is on screen; -1: its switch does not say (`ports` null, and on a server 0.4.0
    // `several_inputs`).
    int kvmShows = 0;
    // Of the KVMs after the server, those whose status says that they have several inputs and not which is on screen.
    QSet<QString> severalUnknown;

    QJsonObject wall() const
    {
        QJsonObject wall = wallAsBefore();
        if (targets) {
            QJsonArray devices = wall[u"devices"_s].toArray();
            for (auto device = devices.begin(); device != devices.end(); ++device) {
                QJsonObject one = device->toObject();
                one[u"target"_s] = markOf(one[u"id"_s].toString());
                *device = one;
            }
            wall[u"devices"_s] = devices;
        }
        return wall;
    }

    QJsonObject wallAsBefore() const
    {
        QJsonArray devices;
        if (kvmIsThere) {
            devices.append(QJsonObject{{u"id"_s, u"kvm"_s},
                                       {u"name"_s, u"NAS"_s},
                                       {u"host"_s, kvmHost},
                                       {u"kind"_s, u"kvmd"_s},
                                       {u"open_url"_s, u"http://%1/"_s.arg(kvmHost)},
                                       {u"picture"_s, true}});
        }
        QJsonObject server{{u"id"_s, u"srv"_s},
                           {u"name"_s, u"Rack server"_s},
                           {u"host"_s, u"192.168.1.60"_s},
                           {u"kind"_s, u"redfish"_s},
                           {u"open_url"_s, u"https://192.168.1.60/"_s},
                           {u"picture"_s, false}};
        if (!openIn.isEmpty()) {
            server[u"open_in"_s] = openIn;
        }
        devices.append(server);
        for (int node = 1; node <= more; ++node) {
            const QString host = nodeHosts.value(u"n%1"_s.arg(node), u"192.168.1.%1"_s.arg(30 + node));
            devices.append(QJsonObject{{u"id"_s, u"n%1"_s.arg(node)},
                                       {u"name"_s, u"Node %1"_s.arg(node)},
                                       {u"host"_s, host},
                                       {u"kind"_s, u"kvmd"_s},
                                       {u"open_url"_s, u"http://%1/"_s.arg(host)},
                                       {u"picture"_s, true}});
        }
        if (amtIsThere) {
            QJsonObject pc{{u"id"_s, u"amt"_s},
                           {u"name"_s, u"Front desk"_s},
                           {u"host"_s, u"192.168.1.80:16993"_s},
                           {u"kind"_s, u"amt"_s},
                           {u"picture"_s, false}};
            if (amtViewSaid) {
                pc[u"amt_view"_s] = amtView;
            }
            devices.append(pc);
        }
        return {{u"interval"_s, 60}, {u"devices"_s, devices}};
    }

    QJsonObject status() const
    {
        QJsonObject all;
        if (kvmIsThere) {
            all[u"kvm"_s] = QJsonObject{
                {u"state"_s, u"online"_s},
                {u"atx"_s, QJsonObject{{u"enabled"_s, true}, {u"power"_s, true}}},
                {u"ports"_s,
                 kvmShows < 0 ? QJsonValue()
                              : QJsonValue(QJsonObject{{u"active"_s, kvmShows},
                                                       {u"list"_s, QJsonArray{QJsonObject{{u"name"_s, QString()}},
                                                                              QJsonObject{{u"name"_s, u"Build box"_s}},
                                                                              QJsonObject{{u"name"_s, QString()}}}}})},
            };
            if (targets) {
                QJsonObject kvm = all[u"kvm"_s].toObject();
                kvm[u"several_inputs"_s] = true;
                all[u"kvm"_s] = kvm;
            }
            if (kvmNeedsACode) {
                all[u"kvm"_s] = QJsonObject{
                    {u"state"_s, u"auth"_s},
                    {u"error"_s, QJsonObject{{u"code"_s, u"code_needed"_s},
                                             {u"message"_s, u"This KVM asks for a two-factor code to sign in."_s}}}};
            }
        }
        all[u"srv"_s] = QJsonObject{
            {u"state"_s, serverIsOn ? u"online"_s : u"no_signal"_s},
            {u"picture"_s, false},
            {u"console"_s, true},
            {u"atx"_s,
             QJsonObject{{u"enabled"_s, true}, {u"power"_s, serverPowerSaid ? QJsonValue(serverIsOn) : QJsonValue()}}},
            {u"server"_s, QJsonObject{{u"health"_s, u"OK"_s}, {u"locator"_s, false}}},
        };
        if (serverCapabilities) {
            auto server = all[u"srv"_s].toObject();
            server[u"can"_s] = QJsonArray::fromStringList(*serverCapabilities);
            all[u"srv"_s] = server;
        }
        if (capabilities && kvmIsThere) {
            auto kvm = all[u"kvm"_s].toObject();
            kvm[u"can"_s] = QJsonArray::fromStringList(*capabilities);
            all[u"kvm"_s] = kvm;
        }
        if (kvmIsThere) {
            auto kvm = all[u"kvm"_s].toObject();
            kvm[u"about"_s] = kvmAbout;
            if (kvmFirmware) {
                kvm[u"firmware"_s] = *kvmFirmware;
            }
            all[u"kvm"_s] = kvm;
        }
        for (int node = 1; node <= more; ++node) {
            const QString id = u"n%1"_s.arg(node);
            QJsonObject one{{u"state"_s, u"online"_s}};
            if (severalUnknown.contains(id)) {
                one = QJsonObject{{u"state"_s, u"online"_s}, {u"ports"_s, QJsonValue()}, {u"several_inputs"_s, true}};
            }
            if (nodeCapabilities) {
                one[u"can"_s] = QJsonArray::fromStringList(*nodeCapabilities);
            }
            all[id] = one;
        }
        if (amtIsThere) {
            all[u"amt"_s] = QJsonObject{
                {u"state"_s, u"online"_s},
                {u"picture"_s, false},
                {u"screen"_s, amtView != u"health"_s},
                {u"server"_s, QJsonObject{{u"health"_s, QJsonValue()},
                                          {u"amt"_s, amtViewSaid ? QJsonObject{{u"view"_s, amtView}} : QJsonObject{}}}},
            };
        }
        if (targets) {
            for (auto row = all.begin(); row != all.end(); ++row) {
                QJsonObject one = row.value().toObject();
                one[u"target"_s] = markOf(row.key());
                row.value() = one;
            }
        }
        return all;
    }

    // A read of a machine asked for another than its tile is at now, as a server 0.4.0 refuses it; nothing otherwise.
    std::optional<Answered> refusedRead(const Asked& asked) const
    {
        const qsizetype question = asked.path.indexOf('?');
        const QUrlQuery query(QString::fromLatin1(asked.path.mid(question + 1)));
        const QString id = QString::fromLatin1(asked.path.split('/').value(4).split('?').value(0));
        if (!targets || question < 0 || !query.hasQueryItem(u"target"_s) ||
            query.queryItemValue(u"target"_s) == markOf(id)) {
            return std::nullopt;
        }
        return Answered{409, R"({"code": "machine_changed", "message": "NAS is not the machine you saw any more: its )"
                             R"(tile was pointed at another machine, or qKVM knows more of the machine since. Nothing )"
                             R"(was sent: look at it again."})"};
    }

    static Answered json(const QJsonObject& body) { return {200, QJsonDocument(body).toJson(QJsonDocument::Compact)}; }

    Answered answer(const Asked& asked)
    {
        // What a QKVM says of itself: asked first, before anything else goes to it after a call that got no answer,
        // and before what acts on a machine. (What acts goes only where it says 0.4.0 or later: 8-F2.)
        if (asked.path == "/healthz") {
            return {200, R"({"status": "ok", "version": ")" + version + R"(", "api": ["v1"]})"};
        }
        if (asked.path == "/api/v1/wall") {
            return json(wall());
        }
        if (asked.path == "/api/v1/status") {
            ++statusAsked;
            if (statusDrops) {
                Answered none;
                none.hangUp = true;
                return none;
            }
            Answered answered = json(status());
            answered.held = statusHeld;
            return answered;
        }
        if (asked.path == "/api/v1/actions") {
            ++savedAsked;
            return json({{u"actions"_s, saved}});
        }
        // (Where it is, whatever stands behind the question mark.)
        const QByteArray route = asked.path.contains('?') ? asked.path.left(asked.path.indexOf('?')) : asked.path;
        if (route.endsWith("/wol") || route.endsWith("/console") ||
            (asked.method == "GET" && route.endsWith("/media"))) {
            reads.append(asked.path);
            if (const std::optional<Answered> refused = refusedRead(asked)) {
                return *refused;
            }
        }
        if (route.endsWith("/wol")) {
            ++wakeAsked;
            return onWake ? onWake() : json({{u"targets"_s, wake}});
        }
        if (asked.method == "POST" && asked.path == "/api/v1/devices/kvm/code") {
            codesTyped.append(QJsonDocument::fromJson(asked.body).object());
            if (onCode) {
                return onCode();
            }
            kvmNeedsACode = false;
            return json({{u"ok"_s, true}});
        }
        if (asked.method == "PUT" && asked.path == "/api/v1/devices/amt/view") {
            const QString view = QJsonDocument::fromJson(asked.body).object().value(u"view"_s).toString();
            viewsAsked.append(view);
            viewBodies.append(QJsonDocument::fromJson(asked.body).object());
            if (onView) {
                return onView();
            }
            amtView = view;
            return json({{u"ok"_s, true}, {u"amt_view"_s, view}});
        }
        if (asked.method == "GET" && route.endsWith("/media")) {
            ++mediaAsked;
            if (!mediaImages.isEmpty()) {
                return json({{u"images"_s, mediaImages},
                             {u"offers"_s, QJsonObject{{u"drives"_s, QJsonArray{u"cd"_s}}, {u"where"_s, u"device"_s}}},
                             {u"mounted"_s, QJsonValue()},
                             {u"listed"_s, u"5d41402abc4b2a76b9719d911017c592"_s}});
            }
            return {200, R"({"images": [], "offers": {"drives": ["cd"], "where": "device"}, "mounted": null})"};
        }
        // (A mount is a POST to the machine's media; an unmount and a deletion to media/unmount and media/delete.)
        if (asked.method == "POST" && (route.endsWith("/media") || route.contains("/media/"))) {
            ++mediaChanged;
            return onMediaChange ? onMediaChange() : json({{u"ok"_s, true}, {u"note"_s, QJsonValue()}});
        }
        if (asked.method == "POST" && route.endsWith("/console")) {
            ++consoleAsked;
            return onConsole ? onConsole() : json({{u"url"_s, u"https://192.168.1.60/console?pass=one-use"_s}});
        }
        if (asked.method == "POST" && asked.path.endsWith("/actions")) {
            QJsonObject action = QJsonDocument::fromJson(asked.body).object();
            action[u"machine"_s] = QString::fromLatin1(asked.path.split('/').value(4));
            acted.append(action);
            return onAction ? onAction(action) : json({{u"ok"_s, true}, {u"note"_s, QJsonValue()}});
        }
        return {404, QByteArray("{\"code\": \"not_found\", \"message\": \"Unknown\"}")};
    }
};

// What stands on a desk for these tests: the stand-in server, a client and a feed that speak to it,
// the views, and what does things to machines. Somebody who may act is at the wall, and the wall
// has its machines and how they are.
// A server's client that counts the answers to mounts that it handed on, each once the one that asked was handed it: a
// case that holds an answer at the server waits for that, and not for a time (the third re-check of the outside review
// of 0.2.1, t4.3: it passed when the answer came after the case had looked, with or without what it claims).
class CountingClient : public core::ServerClient {
public:
    void mountMedia(const QString& machine, const core::MediaMount& mount,
                    std::function<void(base::Result<core::MediaDone>)> done) override
    {
        const QPointer<CountingClient> guard(this);
        core::ServerClient::mountMedia(machine, mount,
                                       [guard, done = std::move(done)](const base::Result<core::MediaDone>& said) {
                                           done(said);
                                           if (guard != nullptr) {
                                               ++guard->mountsAnswered;
                                           }
                                       });
    }

    // Answers to what was asked to be done, counted the same way (the fourth re-check of the outside review of 0.2.1,
    // u4.4: a case that holds one of them waits for it to have been handed on, and not for a time).
    void act(const QString& machine, const core::Action& what,
             std::function<void(base::Result<core::Done>)> done) override
    {
        const QPointer<CountingClient> guard(this);
        core::ServerClient::act(machine, what, [guard, done = std::move(done)](const base::Result<core::Done>& said) {
            done(said);
            if (guard != nullptr) {
                ++guard->actsAnswered;
                // (In the order they came, each as what it was: the fifth re-check of the outside review of 0.2.1,
                // t4.4: a count says neither which request was answered nor with what.)
                guard->actsSaid.append(said.ok() ? u"ok"_s : QString::fromStdString(said.error().code));
            }
        });
    }

    int mountsAnswered = 0;
    int actsAnswered = 0;
    QStringList actsSaid;
};

struct Desk {
    explicit Desk(Pretended& pretended, const QString& role = u"operator"_s, int statusEveryMs = 60'000)
        : server([&pretended](const Asked& asked) { return pretended.answer(asked); }), feed(client, statusEveryMs),
          place(client, feed), actions(view, wall, place, underWay),
          machines(2 + pretended.more + (pretended.amtIsThere ? 1 : 0))
    {
        QObject::connect(view.notices(), &QAbstractItemModel::rowsInserted, &view,
                         [this](const QModelIndex&, int first, int) {
                             const QModelIndex notice = view.notices()->index(first, 0);
                             told.append(notice.data(ui::Notices::KindRole).toString() + u": "_s +
                                         notice.data(ui::Notices::TextRole).toString());
                         });
        // A browser is never opened by a test: what would have been opened is noted.
        actions.openPagesWith([this](const QUrl& address) {
            opened.append(address);
            return opens;
        });
        static_cast<void>(client.setAddress(server.address()));
        client.askHealth([this](const base::Result<core::Health>& said) { heard = said.ok(); });
        feed.start();
        core::Account account;
        account.id = u"u1"_s;
        account.name = u"anna"_s;
        account.role = role;
        actions.enter(account);
    }

    bool isReady() const { return heard && feed.machines().size() == machines && feed.status().size() == machines; }

    // Picks these machines on the wall, and no others, as whoever sits here would: the wall has a
    // card for each machine the server named.
    void pick(const QStringList& ids)
    {
        QList<ui::WallTile> cards;
        for (const core::Machine& machine : feed.machines()) {
            ui::WallTile card;
            card.key = machine.id;
            card.name = machine.name;
            // (Whoever fills a wall says of each card that it may be acted on: none may be
            // picked otherwise.)
            card.actable = true;
            cards.append(card);
        }
        wall.machines()->setTiles(cards);
        wall.setSelecting(true);
        wall.pickNone();
        for (const QString& id : ids) {
            wall.togglePicked(id);
        }
    }

    // Of the run that is shown: a word of it, and its machines, each as "name: state: text".
    QString run(const QString& what) const { return view.run().value(what).toString(); }
    bool runIsOver() const { return !view.run().isEmpty() && !view.run().value(u"running"_s).toBool(); }
    QStringList runRows() const
    {
        const QVariantList rows = view.run().value(u"rows"_s).toList();
        QStringList said;
        for (const QVariant& row : rows) {
            const QVariantMap one = row.toMap();
            said.append(one.value(u"name"_s).toString() + u": "_s + one.value(u"state"_s).toString() + u": "_s +
                        one.value(u"text"_s).toString());
        }
        return said;
    }

    // Whether the open menu has a row of this id.
    bool offers(const QString& row) const
    {
        const QVariantList sections = view.menu().value(u"sections"_s).toList();
        for (const QVariant& section : sections) {
            const QVariantList rows = section.toMap().value(u"rows"_s).toList();
            for (const QVariant& one : rows) {
                if (one.toMap().value(u"id"_s).toString() == row) {
                    return true;
                }
            }
        }
        return false;
    }

    // What the views and the actions tell of lands here, and so it is declared first: it ends last. Ending `actions`
    // calls off a text that waits, whose refusal tells a notice, which is appended to `told` (the sixth re-check of the
    // outside review of 0.2.1: it stood after `actions` and was gone by then, as the address sanitizer found). Of the
    // program the same order holds: a window's actions end before its views do (ServerSession::remove, in
    // WallWindows::forget, before the window is erased), so that what they tell reaches a notice list that stands.
    // Every notice that was told, as "kind: text", in the order they came.
    QStringList told;
    // Every address a browser would have been sent to, and whether one "opens" at all.
    QList<QUrl> opened;
    bool opens = true;
    // Whether the server's word of what it is was heard (as ServerSource asks it first): what acts on its machines is
    // offered only where it says 0.4.0 or later (8-F2).
    bool heard = false;
    StandIn server;
    CountingClient client;
    core::WallFeed feed;
    // The machines of the wall, as what does things to them asks for them: the server's.
    ui::OnePlace place;
    ui::WallView wall;
    ui::ActionsView view;
    // What is under way on which machine: this window's actions write it, and any other's would.
    ui::UnderWay underWay;
    ui::MachineActions actions;
    // How many machines the wall has once it has them all.
    qsizetype machines;
};

// To which machines something was sent, whatever the order it arrived in.
QSet<QString> machinesOf(const QList<QJsonObject>& acted)
{
    QSet<QString> machines;
    for (const QJsonObject& action : acted) {
        machines.insert(action[u"machine"_s].toString());
    }
    return machines;
}

Answered late(int afterMs)
{
    Answered answer{200, QByteArray("{\"ok\": true, \"note\": null}")};
    answer.afterMs = afterMs;
    return answer;
}

// The times of a KVM's driver, for a test: none of them long.
core::KvmdDevice::Pace quick()
{
    core::KvmdDevice::Pace pace;
    pace.connectWithinMs = 1500;
    pace.quietMs = 1500;
    pace.transferMs = 1500;
    pace.holdMs = 400;
    pace.longestHoldMs = 1600;
    pace.freshMs = 200;
    pace.firstContactMs = 400;
    pace.patienceMs = 400;
    pace.keysAfterReadMs = 10'000; // (a PC that stood still between the two had its keys refused)
    return pace;
}

// What a made-up KVM is known by on this PC's own wall.
core::OwnKvm known(const MadeUpKvm& kvm, const QString& name)
{
    core::OwnKvm own;
    own.address = kvm.stand->address();
    own.name = name;
    return own;
}

// A desk at this PC's own wall, with no server anywhere: the wall of the KVMs that were added in the
// program, a feed that asks it, the views, and what does things to machines, which asks it too.
struct OwnDesk {
    // `statusEveryMs`: how often its feed asks how the KVMs are (a test of what has it asked sooner asks seldom).
    explicit OwnDesk(int statusEveryMs = 50) : feed{own, statusEveryMs}
    {
        QObject::connect(view.notices(), &QAbstractItemModel::rowsInserted, &view,
                         [this](const QModelIndex&, int first, int) {
                             const QModelIndex notice = view.notices()->index(first, 0);
                             told.append(notice.data(ui::Notices::KindRole).toString() + u": "_s +
                                         notice.data(ui::Notices::TextRole).toString());
                         });
    }

    // Puts a made-up KVM on the wall, and says what the wall calls it.
    QString add(const MadeUpKvm& kvm, const QString& name) { return own.add(known(kvm, name), u"secret"_s).value(); }

    // Somebody sits down at the wall. There are no accounts here: whoever sits at this PC may act.
    void sitDown()
    {
        feed.start();
        core::Account account;
        account.role = u"admin"_s;
        actions.enter(account);
    }

    // The wall has every KVM that was added, and each of them was spoken to and is there.
    bool isReady() const
    {
        return !feed.machines().isEmpty() && feed.machines().size() == own.kvms().size() &&
               std::ranges::all_of(feed.machines(), [this](const core::Machine& machine) {
                   return feed.status().value(machine.id).state == u"online"_s;
               });
    }

    // Picks these machines on the wall, and no others, as Desk does.
    void pick(const QStringList& ids)
    {
        QList<ui::WallTile> cards;
        for (const core::Machine& machine : feed.machines()) {
            ui::WallTile card;
            card.key = machine.id;
            card.name = machine.name;
            // (Whoever fills a wall says of each card that it may be acted on: none may be
            // picked otherwise.)
            card.actable = true;
            cards.append(card);
        }
        wall.machines()->setTiles(cards);
        wall.setSelecting(true);
        wall.pickNone();
        for (const QString& id : ids) {
            wall.togglePicked(id);
        }
    }

    // Of the run that is shown, as Desk tells it.
    QString run(const QString& what) const { return view.run().value(what).toString(); }
    bool runIsOver() const { return !view.run().isEmpty() && !view.run().value(u"running"_s).toBool(); }
    QStringList runRows() const
    {
        const QVariantList rows = view.run().value(u"rows"_s).toList();
        QStringList said;
        for (const QVariant& row : rows) {
            const QVariantMap one = row.toMap();
            said.append(one.value(u"name"_s).toString() + u": "_s + one.value(u"state"_s).toString() + u": "_s +
                        one.value(u"text"_s).toString());
        }
        return said;
    }

    // Every notice that was told, as "kind: text", in the order they came. First, so that it ends after `actions`,
    // whose ending may tell one (as in Desk: the sixth re-check of the outside review of 0.2.1).
    QStringList told;
    QTemporaryDir folder;
    core::Settings settings{folder.filePath(u"settings.json"_s)};
    MemorySecrets secrets;
    core::LocalWall own{settings, secrets, quick()};
    core::WallFeed feed;
    ui::OnePlace place{own, feed};
    ui::WallView wall;
    ui::ActionsView view;
    ui::UnderWay underWay;
    ui::MachineActions actions{view, wall, place, underWay};
};

// The rows of the open menu that lead elsewhere: those at its top, each by its id.
QStringList waysOf(const ui::ActionsView& view)
{
    QStringList ids;
    const QVariantList rows = view.menu().value(u"sections"_s).toList().value(0).toMap().value(u"rows"_s).toList();
    for (const QVariant& row : rows) {
        ids.append(row.toMap().value(u"id"_s).toString());
    }
    return ids;
}

// A place the wall's machines come from that says of them what a test tells it to, and does
// nothing to any: for a machine as no made-up one of these tests is (a KVM that shows another
// certificate than it is known by needs two certificates, and a line to show them on).
class ToldSource final : public QObject, public core::WallSource {
public:
    // A machine of this wall that is said to be so: by this state, and this code for what is amiss.
    void add(const QString& id, bool own, const QString& state, const QString& errorCode = {})
    {
        core::Machine machine;
        machine.id = id;
        machine.name = id;
        machine.kind = u"kvmd"_s;
        machine.own = own;
        wall.machines.append(machine);
        core::Status how;
        how.state = state;
        how.errorCode = errorCode;
        status.insert(id, how);
    }

    void askWall(std::function<void(base::Result<core::Wall>)> done) override
    {
        later([this, done = std::move(done)] { done(wall); });
    }
    void askStatus(std::function<void(base::Result<QHash<QString, core::Status>>)> done) override
    {
        later([this, done = std::move(done)] { done(status); });
    }
    void askSnapshot(const QString&, int, double, const QString&,
                     std::function<void(base::Result<core::Snapshot>)> done) override
    {
        later([done = std::move(done)] { done(base::Error{"no_stream", "No picture"}); });
    }
    void act(const QString& machine, const core::Action& what,
             std::function<void(base::Result<core::Done>)> done) override
    {
        ++acted;
        actions.append(machine + u':' + what.kind);
        texts.insert(machine + u':' + what.kind, what.text);
        later([this, done = std::move(done)] {
            if (refuses) {
                done(*refuses);
            } else {
                done(core::Done{});
            }
        });
    }
    bool mayHaveBeenDone(const QString& /*machine*/, const base::Error& /*error*/) const override { return false; }
    void askSavedActions(std::function<void(base::Result<QList<core::SavedAction>>)> done) override
    {
        later([done = std::move(done)] { done(QList<core::SavedAction>{}); });
    }
    void askWakeTargets(const QString&, const QString&,
                        std::function<void(base::Result<QList<core::WakeTarget>>)> done) override
    {
        later([done = std::move(done)] { done(QList<core::WakeTarget>{}); });
    }
    void askConsole(const QString&, const QString&, std::function<void(base::Result<QUrl>)> done) override
    {
        later([done = std::move(done)] { done(base::Error{"no_console", "No console"}); });
    }
    void arrange(const QStringList& machines, std::function<void(base::Result<QStringList>)> done) override
    {
        later([done = std::move(done), machines] { done(machines); });
    }
    void openLive(const QString&, const QString&, core::Live::Need,
                  std::function<void(base::Result<std::unique_ptr<core::Live>>)> done) override
    {
        later([done = std::move(done)] { done(base::Error{"no_live", "No live picture"}); });
    }

    void typeCode(const QString& machine, QString code, const QString&, const QString&,
                  std::function<void(base::Result<void>)> done) override
    {
        // (Text that is somebody else's as well is written over by nobody: wipeInPlace.)
        codes.append(machine + u':' + (code.isDetached() ? u"its own"_s : u"shared"_s));
        const core::WipedOnLeaving overIt(code);
        later([done = std::move(done)] { done(base::Error{"code_refused", "The KVM did not take it."}); });
    }

    core::Wall wall;
    QHash<QString, core::Status> status;
    QStringList codes; // for which machine a code came here, and whether its text was this place's alone
    // How often something was to be done to a machine, and what ("machine:kind"); what it is refused, where set.
    int acted = 0;
    QStringList actions;
    QHash<QString, QString> texts; // (each action's text, by "machine:kind")
    std::optional<base::Error> refuses;

private:
    void later(std::function<void()> what) { QTimer::singleShot(0, this, std::move(what)); }
};

// The wall's machines as a test has them: those of one place (OnePlace), each on the wall and told
// of as it is, of which no key reaches anything while `reachesNothing` is set.
class ReachesNothing final : public ui::WallMachines {
public:
    explicit ReachesNothing(ui::OnePlace& place) : m_place(place)
    {
        connect(&m_place, &ui::WallMachines::wallChanged, this, &ui::WallMachines::wallChanged);
        connect(&m_place, &ui::WallMachines::statusChanged, this, &ui::WallMachines::statusChanged);
    }

    const QList<core::Machine>& machines() const override { return m_place.machines(); }
    const QHash<QString, core::Status>& status() const override { return m_place.status(); }
    ui::Reached reach(const QString& key) const override { return reachesNothing ? ui::Reached{} : m_place.reach(key); }
    void lookAgainSoon(const QString& key) override { m_place.lookAgainSoon(key); }

    bool reachesNothing = true;

private:
    ui::OnePlace& m_place;
};

// A desk as Desk is, with an admin at the wall, whose actions ask through ReachesNothing.
struct CutDesk {
    explicit CutDesk(Pretended& pretended)
        : server([&pretended](const Asked& asked) { return pretended.answer(asked); }), feed(client, 60'000),
          place(client, feed), cut(place), actions(view, wall, cut, underWay), machines(2 + pretended.more)
    {
        QObject::connect(view.notices(), &QAbstractItemModel::rowsInserted, &view,
                         [this](const QModelIndex&, int first, int) {
                             const QModelIndex notice = view.notices()->index(first, 0);
                             told.append(notice.data(ui::Notices::KindRole).toString() + u": "_s +
                                         notice.data(ui::Notices::TextRole).toString());
                         });
        actions.openPagesWith([this](const QUrl& address) {
            opened.append(address);
            return true;
        });
        static_cast<void>(client.setAddress(server.address()));
        client.askHealth([this](const base::Result<core::Health>& said) { heard = said.ok(); });
        feed.start();
        core::Account account;
        account.role = u"admin"_s;
        actions.enter(account);
    }

    bool isReady() const { return heard && feed.machines().size() == machines && feed.status().size() == machines; }

    // Picks these machines on the wall, as Desk does.
    void pick(const QStringList& ids)
    {
        QList<ui::WallTile> cards;
        for (const core::Machine& machine : feed.machines()) {
            ui::WallTile card;
            card.key = machine.id;
            card.name = machine.name;
            // (Whoever fills a wall says of each card that it may be acted on: none may be
            // picked otherwise.)
            card.actable = true;
            cards.append(card);
        }
        wall.machines()->setTiles(cards);
        wall.setSelecting(true);
        wall.pickNone();
        for (const QString& id : ids) {
            wall.togglePicked(id);
        }
    }

    // Of the run that is shown, as Desk tells it.
    bool runIsOver() const { return !view.run().isEmpty() && !view.run().value(u"running"_s).toBool(); }
    QStringList runRows() const
    {
        const QVariantList rows = view.run().value(u"rows"_s).toList();
        QStringList said;
        for (const QVariant& row : rows) {
            const QVariantMap one = row.toMap();
            said.append(one.value(u"name"_s).toString() + u": "_s + one.value(u"state"_s).toString() + u": "_s +
                        one.value(u"text"_s).toString());
        }
        return said;
    }

    // What the views and the actions tell of lands here, and so it is declared first: it ends last, after `actions`,
    // whose ending may tell a notice (as in Desk: the sixth re-check of the outside review of 0.2.1).
    QStringList told;
    QList<QUrl> opened;
    bool heard = false; // (as Desk's)
    StandIn server;
    core::ServerClient client;
    core::WallFeed feed;
    ui::OnePlace place;
    ReachesNothing cut;
    ui::WallView wall;
    ui::ActionsView view;
    ui::UnderWay underWay;
    ui::MachineActions actions;
    qsizetype machines;
};

// The wall's machines as a test has them: those of one place (OnePlace), each on the wall and told
// of as it is, where a key reaches the source a test names for it (`sources`, by key; `fallback`
// for the others) and that source's place (`places`, by source; the one place's for a source it
// does not name). As the windows' wall has several sources, and as a test changes them under what
// is open, without a word.
class Routed final : public ui::WallMachines {
public:
    explicit Routed(ui::OnePlace& place) : m_place(place)
    {
        connect(&m_place, &ui::WallMachines::wallChanged, this, &ui::WallMachines::wallChanged);
        connect(&m_place, &ui::WallMachines::statusChanged, this, &ui::WallMachines::statusChanged);
    }

    const QList<core::Machine>& machines() const override { return m_place.machines(); }
    const QHash<QString, core::Status>& status() const override { return m_place.status(); }
    ui::Reached reach(const QString& key) const override
    {
        const ui::Reached there = m_place.reach(key);
        if (!there) {
            return {};
        }
        const QString source = sources.value(key, fallback);
        return ui::Reached{places.value(source, there.place), there.machine, source};
    }
    void lookAgainSoon(const QString& key) override { m_place.lookAgainSoon(key); }
    // What is under way is kept by this, and not by the machine's key itself, as a wall of several sources has it (the
    // fifth re-check of the outside review of 0.2.1, v4.6).
    QString actionKey(const QString& key) const override { return actionPrefix + key; }

    QString actionPrefix;
    QHash<QString, QString> sources;
    QHash<QString, core::WallSource*> places;
    QString fallback = u"one"_s;

private:
    ui::OnePlace& m_place;
};

// Two QKVM servers of one wall ("one" and "two"), whoever sits here allowed to act at both: the
// wall's machines are those of the first, and each key reaches the source Routed says, the first
// unless a test says otherwise.
struct TwoDesk {
    TwoDesk(Pretended& first, Pretended& second)
        : oneServer([&first](const Asked& asked) { return first.answer(asked); }),
          twoServer([&second](const Asked& asked) { return second.answer(asked); }), feed(oneClient, 60'000),
          place(oneClient, feed), routed(place), actions(view, wall, routed, underWay), machines(2 + first.more)
    {
        QObject::connect(view.notices(), &QAbstractItemModel::rowsInserted, &view,
                         [this](const QModelIndex&, int at, int) {
                             const QModelIndex notice = view.notices()->index(at, 0);
                             told.append(notice.data(ui::Notices::KindRole).toString() + u": "_s +
                                         notice.data(ui::Notices::TextRole).toString());
                         });
        actions.openPagesWith([this](const QUrl& address) {
            opened.append(address);
            return true;
        });
        static_cast<void>(oneClient.setAddress(oneServer.address()));
        static_cast<void>(twoClient.setAddress(twoServer.address()));
        routed.places = {{u"one"_s, &oneClient}, {u"two"_s, &twoClient}};
        for (core::ServerClient* client : {&oneClient, static_cast<core::ServerClient*>(&twoClient)}) {
            client->askHealth([this](const base::Result<core::Health>& said) { heard += said.ok() ? 1 : 0; });
        }
        feed.start();
        actions.enter(u"one"_s, true);
        actions.enter(u"two"_s, true);
    }

    bool isReady() const
    {
        return heard == 2 && feed.machines().size() == machines && feed.status().size() == machines;
    }

    // Picks these machines on the wall, as Desk does.
    void pick(const QStringList& ids)
    {
        QList<ui::WallTile> cards;
        for (const core::Machine& machine : feed.machines()) {
            ui::WallTile card;
            card.key = machine.id;
            card.name = machine.name;
            card.actable = true;
            cards.append(card);
        }
        wall.machines()->setTiles(cards);
        wall.setSelecting(true);
        wall.pickNone();
        for (const QString& id : ids) {
            wall.togglePicked(id);
        }
    }

    bool runIsOver() const { return !view.run().isEmpty() && !view.run().value(u"running"_s).toBool(); }
    QStringList runRows() const
    {
        const QVariantList rows = view.run().value(u"rows"_s).toList();
        QStringList said;
        for (const QVariant& row : rows) {
            const QVariantMap one = row.toMap();
            said.append(one.value(u"name"_s).toString() + u": "_s + one.value(u"state"_s).toString() + u": "_s +
                        one.value(u"text"_s).toString());
        }
        return said;
    }
    bool offers(const QString& row) const
    {
        const QVariantList sections = view.menu().value(u"sections"_s).toList();
        for (const QVariant& section : sections) {
            const QVariantList rows = section.toMap().value(u"rows"_s).toList();
            for (const QVariant& one : rows) {
                if (one.toMap().value(u"id"_s).toString() == row) {
                    return true;
                }
            }
        }
        return false;
    }

    // What the views and the actions tell of lands here, and so it is declared first: it ends last, after `actions`,
    // whose ending may tell a notice (as in Desk: the sixth re-check of the outside review of 0.2.1).
    QStringList told;
    QList<QUrl> opened;
    int heard = 0; // (of both servers, as Desk's)
    StandIn oneServer;
    StandIn twoServer;
    core::ServerClient oneClient;
    CountingClient twoClient;
    core::WallFeed feed;
    ui::OnePlace place;
    Routed routed;
    ui::WallView wall;
    ui::ActionsView view;
    ui::UnderWay underWay;
    ui::MachineActions actions;
    qsizetype machines;
};

// The second server's saved action of the same id as the first's: another one.
QJsonArray anotherSavedAction()
{
    return QJsonArray{QJsonObject{{u"id"_s, u"a1"_s},
                                  {u"name"_s, u"Wipe the screen"_s},
                                  {u"kind"_s, u"keys"_s},
                                  {u"keys"_s, u"MetaLeft,KeyD"_s},
                                  {u"enter"_s, false},
                                  {u"danger"_s, false},
                                  {u"changed"_s, 1}}};
}

} // namespace

// Doing things to machines from the screens: the menu, the question, what is sent, and what is told.
class TestMachineActions : public QObject {
    Q_OBJECT

private slots:
    void changedCapabilitiesStopTextBeforeConfirmationAndBeforeRelease()
    {
        for (const bool waitingForRelease : {false, true}) {
            Pretended server;
            server.capabilities = QStringList{u"text"_s, u"control"_s};
            Desk desk(server);
            HeldLive live;
            ui::ControlView view;
            ui::KeysByHand keys;
            ui::MachineControl control(view, keys);
            desk.actions.useControl(control);
            control.setAllowed(true);
            control.setInFront(true);
            control.have(&live, u"kvm"_s);
            control.take();
            live.answer(true);
            QTRY_VERIFY(desk.isReady());
            desk.view.openText(u"kvm"_s);
            QVERIFY(!desk.view.form().isEmpty());
            desk.view.typeText(u"fixture"_s, false);
            QVERIFY(!desk.view.question().isEmpty());
            if (waitingForRelease)
                desk.view.answer(true);
            server.capabilities = QStringList{};
            desk.feed.askAnew();
            QTRY_VERIFY(!desk.actions.supportsOn(u"kvm"_s, u"text"_s));
            if (waitingForRelease)
                live.answer(false);
            else
                desk.view.answer(true);
            QTest::qWait(100);
            QVERIFY(server.acted.isEmpty());
            QVERIFY(desk.underWay.isEmpty());
            desk.view.openText(u"kvm"_s);
            QVERIFY(desk.view.form().isEmpty());
        }
    }

    // As the page's takeBack: keyboard and mouse given back for keys or a text are asked for again once it went, and
    // once it was refused with nothing sent (the server's no, or the program's own before it went); not where it got no
    // answer, whose keys may still be on their way.
    void controlIsAskedForAgainAfterARefusalAndNotAfterNoAnswer_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("answer");
        QTest::addColumn<bool>("takenBack");
        QTest::newRow("done") << 200 << QByteArray(R"({"ok": true, "note": null})") << true;
        QTest::newRow("refused") << 409
                                 << QByteArray(R"({"code": "input_changed", "message": "NAS shows another computer )"
                                               R"(than the one you saw. Nothing was sent: look at it again."})")
                                 << true;
        QTest::newRow("refused as unsupported")
            << 400 << QByteArray(R"({"code": "unsupported", "message": "NAS takes no keys."})") << true;
        QTest::newRow("no answer") << 504
                                   << QByteArray(R"({"code": "timeout", "message": "NAS did not answer in time."})")
                                   << false;
        QTest::newRow("may have been done")
            << 500 << QByteArray(R"({"code": "internal", "message": "Something went wrong."})") << false;
    }

    void controlIsAskedForAgainAfterARefusalAndNotAfterNoAnswer()
    {
        QFETCH(const int, status);
        QFETCH(const QByteArray, answer);
        QFETCH(const bool, takenBack);
        Pretended server;
        server.onAction = [&](const QJsonObject&) { return Answered{status, answer}; };
        Desk desk(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"typeText"_s);
        desk.view.typeText(u"fixture"_s, false);
        desk.view.answer(true);
        QTRY_COMPARE(live.requests, (QList<bool>{true, false}));
        live.answer(false);
        QTRY_COMPARE(server.acted.size(), 1);
        QTRY_COMPARE(desk.told.size(), 2);
        QTest::qWait(200);
        QCOMPARE(live.requests, takenBack ? (QList<bool>{true, false, true}) : (QList<bool>{true, false}));
    }

    // ...and once this program itself sent nothing after the giving back, as the page's takeBack after its own refusal
    // (unnamed): the machine said since to have several inputs, shown at another address since, or no longer taking it;
    // or the machine answered the giving back with a word of its own, a code or a sentence, for which this program
    // sends nothing, and after which the page asks for them again (the outside review of 0.2.1).
    void controlIsAskedForAgainAfterWhatTheProgramDidNotSend_data()
    {
        QTest::addColumn<QString>("machine");
        QTest::addColumn<QString>("since");
        QTest::newRow("said to have several inputs") << u"n1"_s << u"several"_s;
        QTest::newRow("at another address") << u"n1"_s << u"address"_s;
        QTest::newRow("no longer taking text") << u"kvm"_s << u"capabilities"_s;
        QTest::newRow("the giving back answered with a sentence") << u"kvm"_s << u"sentence"_s;
        QTest::newRow("the giving back answered with a code") << u"kvm"_s << u"code"_s;
    }

    void controlIsAskedForAgainAfterWhatTheProgramDidNotSend()
    {
        QFETCH(const QString, machine);
        QFETCH(const QString, since);
        Pretended server;
        server.more = 1;
        server.capabilities = QStringList{u"text"_s, u"control"_s};
        Desk desk(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, machine);
        control.take();
        live.answer(true);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(machine);
        desk.view.choose(u"typeText"_s);
        desk.view.typeText(u"fixture"_s, false);
        desk.view.answer(true);
        QTRY_COMPARE(live.requests, (QList<bool>{true, false}));
        if (since == u"several"_s) {
            server.severalUnknown.insert(machine);
            desk.feed.lookNow();
            QTRY_VERIFY(desk.feed.status().value(machine).severalInputs);
        } else if (since == u"address"_s) {
            server.nodeHosts.insert(machine, u"192.168.1.99"_s);
            desk.feed.askAnew();
            QTRY_COMPARE(desk.feed.machines().value(2).host, u"192.168.1.99"_s);
        } else if (since == u"capabilities"_s) {
            server.capabilities = QStringList{};
            desk.feed.askAnew();
            QTRY_VERIFY(!desk.actions.supportsOn(machine, u"text"_s));
        }
        if (since == u"sentence"_s) {
            live.answer(false, {}, u"Keyboard and mouse were given back after a time without input."_s);
        } else if (since == u"code"_s) {
            live.answer(false, u"idle"_s);
        } else {
            live.answer(false);
        }
        QTRY_COMPARE(desk.told.size(), 2);
        QVERIFY(desk.told.constLast().startsWith(u"error: "_s));
        if (since == u"sentence"_s || since == u"code"_s) {
            QCOMPARE(desk.told.constLast(), u"error: NAS: Control release was not confirmed; no text was sent."_s);
        }
        QTRY_COMPARE(live.requests, (QList<bool>{true, false, true}));
        QVERIFY(server.acted.isEmpty());
    }

    // The fourth re-check of the outside review of 0.2.1, t4.2 (what stayed): keyboard and mouse asked for again after
    // keys that were not sent are not, where another window began something at that machine in the turn between (its
    // action is under way for every window: the wall's word of it), and the bar says so; what that one sends is not to
    // meet them. They are asked for again once nothing is under way there and the person takes them.
    void controlIsNotAskedForAgainWhereAnotherWindowBeganSomethingAtTheMachineMeanwhile()
    {
        Pretended server;
        const auto answerHeld = std::make_shared<std::atomic<bool>>(true);
        server.onAction = [answerHeld](const QJsonObject&) {
            Answered answer{200, QByteArray("{\"ok\": true, \"note\": null}")};
            answer.held = answerHeld;
            return answer;
        };
        Desk desk(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"typeText"_s);
        desk.view.typeText(u"fixture"_s, false);
        desk.view.answer(true);
        QTRY_COMPARE(live.requests, (QList<bool>{true, false}));
        // The giving back is refused with a sentence: nothing is sent, and keyboard and mouse are to be asked for again
        // a turn of the loop later.
        live.answer(false, {}, u"Keyboard and mouse were given back after a time without input."_s);
        QVERIFY(desk.underWay.isEmpty());
        // Another window sends something to that machine in that turn.
        ui::WallView otherWall;
        ui::ActionsView otherView;
        ui::MachineActions other(otherView, otherWall, desk.place, desk.underWay);
        core::Account account;
        account.id = u"u1"_s;
        account.name = u"anna"_s;
        account.role = u"operator"_s;
        other.enter(account);
        otherView.showPort(u"kvm"_s, 2);
        QVERIFY(desk.underWay.contains(u"kvm"_s));
        QCoreApplication::processEvents();
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        QVERIFY2(view.problem().contains(u"Something else was begun on this machine"_s), qPrintable(view.problem()));
        answerHeld->store(false);
        QTRY_VERIFY(desk.underWay.isEmpty());
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        // Taken by whoever sits here once it is over.
        control.take();
        QCOMPARE(live.requests, (QList<bool>{true, false, true}));
    }

    // The fifth re-check of the outside review of 0.2.1, v4.6: on a wall that keeps what is under way by a key of its
    // own for each machine (WallMachines::actionKey), a machine's retake is held back by what is under way at that
    // machine, looked up by that key, and by nothing that is under way at another machine.
    void controlIsAskedForAgainOnlyWhereSomethingIsUnderWayAtThatMachineByTheWallsKey_data()
    {
        QTest::addColumn<bool>("atThatMachine");
        QTest::newRow("at that machine") << true;
        QTest::newRow("at another machine") << false;
    }

    void controlIsAskedForAgainOnlyWhereSomethingIsUnderWayAtThatMachineByTheWallsKey()
    {
        QFETCH(const bool, atThatMachine);
        Pretended first;
        Pretended second;
        const auto answerHeld = std::make_shared<std::atomic<bool>>(true);
        first.onAction = [answerHeld](const QJsonObject&) {
            Answered answer{200, QByteArray("{\"ok\": true, \"note\": null}")};
            answer.held = answerHeld;
            return answer;
        };
        TwoDesk desk(first, second);
        desk.routed.actionPrefix = u"wall:"_s;
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"typeText"_s);
        desk.view.typeText(u"fixture"_s, false);
        desk.view.answer(true);
        QTRY_COMPARE(live.requests, (QList<bool>{true, false}));
        live.answer(false, {}, u"Keyboard and mouse were given back after a time without input."_s);
        QVERIFY(desk.underWay.isEmpty());
        // Another window sends something to the machine in that turn, or the wall says something is under way at
        // another one.
        ui::WallView otherWall;
        ui::ActionsView otherView;
        ui::MachineActions other(otherView, otherWall, desk.routed, desk.underWay);
        other.enter(u"one"_s, true);
        if (atThatMachine) {
            otherView.showPort(u"kvm"_s, 2);
            QVERIFY(desk.underWay.contains(u"wall:kvm"_s));
            QVERIFY(!desk.underWay.contains(u"kvm"_s));
        } else {
            desk.underWay.insert(u"wall:srv"_s, u"Switching off"_s);
        }
        QCoreApplication::processEvents();
        if (atThatMachine) {
            QCOMPARE(live.requests, (QList<bool>{true, false}));
            QVERIFY2(view.problem().contains(u"Something else was begun on this machine"_s),
                     qPrintable(view.problem()));
        } else {
            QCOMPARE(live.requests, (QList<bool>{true, false, true}));
        }
        answerHeld->store(false);
        QTRY_VERIFY(!desk.underWay.contains(u"wall:kvm"_s));
        desk.underWay.clear();
    }

    // The fifth re-check of the outside review of 0.2.1, v4.3: a window's actions bound to another controller than the
    // one before leave the one before without a look at what is under way: it is no longer this window's, and may
    // outlive it. Before, it kept a look that reached into these actions.
    void aControllerThatTheActionsLeftForAnotherIsNotHeldBackByWhatIsUnderWay()
    {
        Pretended server;
        ui::ControlView firstView;
        ui::KeysByHand firstKeys;
        ui::MachineControl first(firstView, firstKeys);
        ui::ControlView secondView;
        ui::KeysByHand secondKeys;
        ui::MachineControl second(secondView, secondKeys);
        HeldLive live;
        Desk desk(server);
        desk.actions.useControl(first);
        desk.actions.useControl(second);
        first.setAllowed(true);
        first.setInFront(true);
        first.have(&live, u"kvm"_s);
        first.take();
        live.answer(true);
        QVERIFY(first.isOn());
        desk.underWay.insert(u"kvm"_s, u"Typing"_s);
        first.textAfterRelease(u"kvm"_s, [](const auto&) {}, [] {});
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        live.answer(false, {}, u"Keyboard and mouse were given back after a time without input."_s);
        QCoreApplication::processEvents();
        QCOMPARE(live.requests, (QList<bool>{true, false, true}));
        desk.underWay.clear();
    }

    // The sixth re-check of the outside review of 0.2.1, w4.4: where a window's actions go on to another controller
    // while a taking again of keyboard and mouse waits at the one they leave, what waited goes with the look at what is
    // under way that held it back: it is not made then, where nothing holds it to what is under way any more.
    void aControllerThatTheActionsLeftForAnotherTakesNothingAgainThatWaitedForThem()
    {
        Pretended server;
        ui::ControlView firstView;
        ui::KeysByHand firstKeys;
        ui::MachineControl first(firstView, firstKeys);
        ui::ControlView secondView;
        ui::KeysByHand secondKeys;
        ui::MachineControl second(secondView, secondKeys);
        HeldLive live;
        Desk desk(server);
        desk.actions.useControl(first);
        first.setAllowed(true);
        first.setInFront(true);
        first.have(&live, u"kvm"_s);
        first.take();
        live.answer(true);
        QVERIFY(first.isOn());
        desk.underWay.insert(u"kvm"_s, u"Typing"_s);
        first.textAfterRelease(u"kvm"_s, [](const auto&) {}, [] {});
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        live.answer(false, {}, u"Keyboard and mouse were given back after a time without input."_s);
        // The taking again is posted, and not made yet: the actions go on to another controller.
        desk.actions.useControl(second);
        QCoreApplication::processEvents();
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        QVERIFY(!first.isAsking());
        desk.underWay.clear();
    }

    // The sixth re-check of the outside review of 0.2.1, w4.5: another runner took the look at what is under way at a
    // controller after these actions did, and these go on to another controller: the look that other runner gave stays,
    // and what waits to be had again at the controller is still held to what that one has under way.
    void aRunnerThatMovesOnLeavesTheLookAnotherRunnerGaveTheControllerItLeft()
    {
        Pretended server;
        ui::ControlView firstView;
        ui::KeysByHand firstKeys;
        ui::MachineControl first(firstView, firstKeys);
        ui::ControlView secondView;
        ui::KeysByHand secondKeys;
        ui::MachineControl second(secondView, secondKeys);
        HeldLive live;
        Desk desk(server);
        ui::UnderWay otherUnderWay;
        ui::WallView otherWall;
        ui::ActionsView otherView;
        ui::MachineActions other(otherView, otherWall, desk.place, otherUnderWay);
        desk.actions.useControl(first);
        other.useControl(first);
        desk.actions.useControl(second);
        first.setAllowed(true);
        first.setInFront(true);
        first.have(&live, u"kvm"_s);
        first.take();
        live.answer(true);
        QVERIFY(first.isOn());
        otherUnderWay.insert(u"kvm"_s, u"Typing"_s);
        first.textAfterRelease(u"kvm"_s, [](const auto&) {}, [] {});
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        live.answer(false, {}, u"Keyboard and mouse were given back after a time without input."_s);
        QCoreApplication::processEvents();
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        QVERIFY2(firstView.problem().contains(u"Something else was begun on this machine"_s),
                 qPrintable(firstView.problem()));
        otherUnderWay.clear();
    }

    // ...and the same where these actions end, not go on: the look that another runner gave stays.
    void aRunnerThatEndsLeavesTheLookAnotherRunnerGaveTheControllerItHad()
    {
        Pretended serverOfTheFirst;
        Pretended serverOfTheOther;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        HeldLive live;
        auto ending = std::make_unique<Desk>(serverOfTheFirst);
        Desk other(serverOfTheOther);
        ending->actions.useControl(control);
        other.actions.useControl(control);
        ending.reset();
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        other.underWay.insert(u"kvm"_s, u"Typing"_s);
        control.textAfterRelease(u"kvm"_s, [](const auto&) {}, [] {});
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        live.answer(false, {}, u"Keyboard and mouse were given back after a time without input."_s);
        QCoreApplication::processEvents();
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        QVERIFY2(view.problem().contains(u"Something else was begun on this machine"_s), qPrintable(view.problem()));
        other.underWay.clear();
    }

    // The seventh re-check of the outside review of 0.2.1, x4.6: a runner that ends, or that leaves what it acted on,
    // calls off the text it asked for at the controller, and not the one that another runner asked for there: that one
    // still waits for the machine's word, and starts with it.
    void aRunnerThatEndsOrLeavesLeavesTheTextAnotherRunnerHasPending_data()
    {
        QTest::addColumn<bool>("ends");
        QTest::newRow("it ends") << true;
        QTest::newRow("it leaves its sources") << false;
    }

    void aRunnerThatEndsOrLeavesLeavesTheTextAnotherRunnerHasPending()
    {
        QFETCH(const bool, ends);
        bool refused = false;
        bool started = false;
        Pretended serverOfTheFirst;
        Pretended serverOfTheOther;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        HeldLive live;
        auto ending = std::make_unique<Desk>(serverOfTheFirst);
        Desk other(serverOfTheOther);
        ending->actions.useControl(control);
        other.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        control.textAfterRelease(
            u"kvm"_s,
            [&started](const auto& done) {
                started = true;
                done(false);
            },
            [&refused] { refused = true; }, {}, &other.actions);
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        if (ends) {
            ending.reset();
        } else {
            ending->actions.leave();
        }
        QVERIFY2(!refused, "the text that another runner asked for was called off by this one");
        live.answer(false);
        QVERIFY(started);
    }

    // The seventh re-check of the outside review of 0.2.1, x4.7: a runner that goes on to another controller while its
    // Type text box is open gives back what the box held at the controller it leaves: the box's close goes to the
    // controller that is bound then, and would never reach that one.
    void aRunnerThatMovesOnGivesBackWhatItsTypeTextBoxHeldAtTheControllerItLeaves()
    {
        Pretended server;
        ui::ControlView firstView;
        ui::KeysByHand firstKeys;
        ui::MachineControl first(firstView, firstKeys);
        ui::ControlView secondView;
        ui::KeysByHand secondKeys;
        ui::MachineControl second(secondView, secondKeys);
        HeldLive live;
        Desk desk(server);
        desk.actions.useControl(first);
        first.setAllowed(true);
        first.setInFront(true);
        first.have(&live, u"kvm"_s);
        first.take();
        live.answer(true);
        QVERIFY(first.isOn());
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"typeText"_s);
        QVERIFY2(first.textHoldsControl(), "the Type text box did not hold keyboard and mouse");
        desk.actions.useControl(second);
        QVERIFY2(!first.textHoldsControl(),
                 "keyboard and mouse that the box held stayed held at the controller it left");
        QCOMPARE(live.requests, (QList<bool>{true, false}));
    }

    // The fifth re-check of the outside review of 0.2.1, v4.2: a window that ends while a text waits for keyboard and
    // mouse to be given back calls it off, and what that says may end the controller: nothing of it is touched after
    // that (no program's refusal does, nor does the one these actions give; the notice they tell here does).
    void aWindowThatEndsWhileATextWaitsLeavesTheControllerItsRefusalEndedUntouched()
    {
        Pretended server;
        auto desk = std::make_unique<Desk>(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        auto control = std::make_unique<ui::MachineControl>(view, keys);
        desk->actions.useControl(*control);
        control->setAllowed(true);
        control->setInFront(true);
        control->have(&live, u"kvm"_s);
        control->take();
        live.answer(true);
        QTRY_VERIFY(desk->isReady());
        desk->view.open(u"kvm"_s);
        desk->view.choose(u"typeText"_s);
        desk->view.typeText(u"fixture"_s, false);
        desk->view.answer(true);
        QTRY_COMPARE(live.requests, (QList<bool>{true, false}));
        const QPointer<ui::MachineControl> watched(control.get());
        QObject::connect(desk->view.notices(), &QAbstractItemModel::rowsInserted, &desk->view,
                         [&control] { control.reset(); });
        desk.reset();
        QVERIFY(watched.isNull());
    }

    // The outside review of 0.2.1, 4.6: a switch of the KVM asked for from here is this window's own: keyboard and
    // mouse held on the machine stay as it comes to show the input asked for; one not asked for here gives them back.
    void aSwitchAskedFromHereKeepsKeyboardAndMouseOnTheInputItCameToShow()
    {
        Pretended server;
        Desk desk(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.setShownInput(0);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        QTRY_VERIFY(desk.isReady());
        desk.view.showPort(u"kvm"_s, 1);
        QTRY_COMPARE(server.acted.size(), 1);
        QCOMPARE(server.acted.first().value(u"action"_s).toString(), u"port"_s);
        control.setShownInput(1);
        QVERIFY(control.isOn());
        QCOMPARE(live.requests, QList<bool>{true});
        control.setShownInput(2);
        QVERIFY(!control.isOn());
        QCOMPARE(live.requests, (QList<bool>{true, false}));
    }

    // The outside re-check of 0.2.1, n4.1: a switch asked for from here that was refused, or not answered as done, is
    // expected no more once its answer came: a switch to that input made elsewhere afterwards gives keyboard and mouse
    // back as any switch made elsewhere does. (Before: expected for half a minute whatever its answer, and kept them.)
    void aRefusedSwitchIsExpectedNoMore_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("answer");
        QTest::newRow("refused") << 409 << QByteArray(R"({"code": "busy", "message": "The KVM is busy."})");
        QTest::newRow("not answered as done")
            << 500 << QByteArray(R"({"code": "internal", "message": "Something went wrong."})");
    }

    void aRefusedSwitchIsExpectedNoMore()
    {
        QFETCH(const int, status);
        QFETCH(const QByteArray, answer);
        Pretended server;
        server.onAction = [&](const QJsonObject&) { return Answered{status, answer}; };
        Desk desk(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.setShownInput(0);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        QTRY_VERIFY(desk.isReady());
        desk.view.showPort(u"kvm"_s, 1);
        QTRY_COMPARE(server.acted.size(), 1);
        QTRY_VERIFY2(std::ranges::any_of(desk.told, [](const QString& said) { return said.startsWith(u"error: "_s); }),
                     qPrintable(desk.told.join(u" | "_s)));
        QVERIFY(control.isOn());
        // (Switched to it elsewhere, after the refusal.)
        control.setShownInput(1);
        QVERIFY(!control.isOn());
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        QVERIFY2(view.problem().contains(u"shows another computer now"_s), qPrintable(view.problem()));
    }

    // The second re-check of the outside review of 0.2.1, r4.7: the answer of a switch asked for from here, which comes
    // after the same input was asked for again (as another sign-in does after a leave and a return), is none of the
    // later asking's: it does not clear what that one expects. (The third re-check of the outside review of 0.2.1,
    // t4.4: the refusal is held at the server until the later asking was made, and let go of then, so that it comes
    // after it on any PC, however long that took; a clock of 700 ms let it come before on a slow one, and the case
    // passed without what it claims.)
    void theLateRefusalOfAnEarlierSwitchDoesNotClearTheExpectationOfALaterAskingOfTheSameInput()
    {
        Pretended server;
        const auto refusalHeld = std::make_shared<std::atomic<bool>>(true);
        server.onAction = [refusalHeld](const QJsonObject&) {
            Answered refused{409, QByteArray(R"({"code": "busy", "message": "The KVM is busy."})")};
            refused.held = refusalHeld;
            return refused;
        };
        Desk desk(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.setShownInput(0);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        QTRY_VERIFY(desk.isReady());
        desk.view.showPort(u"kvm"_s, 1);
        QTRY_COMPARE(server.acted.size(), 1);
        // The same input asked for again, from another sign-in (here: by hand), before the first's answer came: it is
        // not let come until then.
        QVERIFY(control.expectInput(u"kvm"_s, 1) != 0);
        refusalHeld->store(false);
        QTRY_VERIFY2(std::ranges::any_of(desk.told, [](const QString& said) { return said.startsWith(u"error: "_s); }),
                     qPrintable(desk.told.join(u" | "_s)));
        QVERIFY(control.isOn());
        // (Switched to it, as the later asking has it: kept.)
        control.setShownInput(1);
        QVERIFY(control.isOn());
        QCOMPARE(live.requests, QList<bool>{true});
    }

    // The fourth re-check of the outside review of 0.2.1, t4.4 (what stayed): the same as above, where the later asking
    // is a second request, made as another sign-in makes it: the wall was left and come to again (so that the first
    // one's hold of the machine was given back), and the same input is asked for again, and answered, before the
    // first's refusal came. The refusal is none of the later asking's, and what it expects stays.
    void theLateRefusalOfAnEarlierSwitchDoesNotClearTheExpectationOfALaterRequestForTheSameInput()
    {
        Pretended server;
        const auto refusalHeld = std::make_shared<std::atomic<bool>>(true);
        const auto asked = std::make_shared<int>(0);
        server.onAction = [refusalHeld, asked](const QJsonObject&) {
            if (++*asked > 1) {
                return Answered{200, QByteArray("{\"ok\": true, \"note\": null}")};
            }
            Answered refused{409, QByteArray(R"({"code": "busy", "message": "The KVM is busy."})")};
            refused.held = refusalHeld;
            return refused;
        };
        Desk desk(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.setShownInput(0);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        QTRY_VERIFY(desk.isReady());
        desk.view.showPort(u"kvm"_s, 1);
        QTRY_COMPARE(server.acted.size(), 1);
        // Another sign-in: the wall is left (what was under way is nobody's, its hold of the machine is given back),
        // and come to again.
        core::Account account;
        account.id = u"u1"_s;
        account.name = u"anna"_s;
        account.role = u"viewer"_s;
        desk.actions.enter(account);
        account.role = u"operator"_s;
        desk.actions.enter(account);
        QVERIFY(desk.underWay.isEmpty());
        // The same input is asked for again, for real, and answered, while the first's refusal is still held.
        desk.view.showPort(u"kvm"_s, 1);
        QTRY_COMPARE(server.acted.size(), 2);
        // The later request is the one that was answered, as done: the first is still held, and not timed out.
        QTRY_COMPARE_WITH_TIMEOUT(desk.client.actsSaid, QStringList{u"ok"_s}, 20'000);
        refusalHeld->store(false);
        // ...and the first's refusal came after it, as what it was.
        QTRY_COMPARE_WITH_TIMEOUT(desk.client.actsSaid, (QStringList{u"ok"_s, u"busy"_s}), 20'000);
        QVERIFY(control.isOn());
        // (Switched to it, as the later asking has it: kept.)
        control.setShownInput(1);
        QVERIFY(control.isOn());
        QCOMPARE(live.requests, QList<bool>{true});
    }

    void confirmedTextWaitsForOwnReleaseAndRequestsControlAgainAfterIt()
    {
        Pretended server;
        Desk desk(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"typeText"_s);
        desk.view.typeText(u"fixture"_s, false);
        desk.view.answer(true);
        QTest::qWait(100);
        QVERIFY(server.acted.isEmpty());
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        live.answer(false);
        QTRY_COMPARE(server.acted.size(), 1);
        QTRY_COMPARE(live.requests, (QList<bool>{true, false, true}));
        QCOMPARE(server.acted.first().value(u"text"_s).toString(), u"fixture"_s);
    }

    void keysAndSavedActionsWaitForTheirOwnReleaseAsATextDoes_data()
    {
        QTest::addColumn<QString>("row");
        QTest::newRow("keys from the menu") << u"keys:ShiftLeft"_s;
        QTest::newRow("keys of one's own choosing") << u"sendKeys"_s;
        QTest::newRow("a saved action") << u"saved:a1"_s;
    }

    void keysAndSavedActionsWaitForTheirOwnReleaseAsATextDoes()
    {
        // As the web app's guide for clients has it: an action sent right after keyboard and mouse were
        // let go of (a typed text, a key combination) waits for that letting go, or a key combination
        // lands beside a Ctrl of this window's that is still on its way up. As a typed text does:
        // given back first, sent once that was confirmed, and asked for again after it.
        QFETCH(QString, row);
        Pretended server;
        Desk desk(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        if (row == u"sendKeys"_s) {
            desk.view.choose(row);
            desk.view.sendKeys(u"ControlLeft,KeyC"_s);
            desk.view.answer(true);
        } else {
            QTRY_VERIFY(desk.offers(row));
            desk.view.choose(row);
        }
        QTest::qWait(100);
        QVERIFY(server.acted.isEmpty());
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        live.answer(false);
        QTRY_COMPARE(server.acted.size(), 1);
        QTRY_COMPARE(live.requests, (QList<bool>{true, false, true}));
        QVERIFY(server.acted.first().value(u"action"_s).toString() != u"text"_s);
    }

    // The review of the 0.2.1 re-check's fixes, M1: a saved action sent while keyboard and mouse were held on a KVM
    // with several inputs, which came to show another input while it went (a switch made elsewhere): sent, and
    // keyboard and mouse are not asked for again on that other computer; the large view says why.
    void aSavedActionSentAcrossASwitchMadeElsewhereDoesNotTakeKeyboardAndMouseAgain()
    {
        Pretended server;
        Desk desk(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.setShownInput(0);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        QTRY_VERIFY(desk.offers(u"saved:a1"_s));
        desk.view.choose(u"saved:a1"_s);
        QTRY_COMPARE(live.requests, (QList<bool>{true, false}));
        live.answer(false);
        control.setShownInput(1);
        QTRY_COMPARE(server.acted.size(), 1);
        QTest::qWait(200);
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        QVERIFY(!control.isOn());
        QVERIFY2(view.problem().contains(u"shows another computer now"_s), qPrintable(view.problem()));
    }

    void keysWhoseReleaseIsNotConfirmedAreNotSent()
    {
        Pretended server;
        Desk desk(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl::Pace pace;
        pace.textReleaseWithinMs = 150;
        ui::MachineControl control(view, keys, pace);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        QTRY_VERIFY(desk.told.contains(u"error: NAS: Control release was not confirmed; nothing was sent."_s));
        // A word that comes late sends nothing either. Nor are keyboard and mouse asked for again, before it or after:
        // its word was owed, and the page's takeBack asks nothing then (its askControl, while the line owes() a word).
        QTest::qWait(100);
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        live.answer(false);
        QTest::qWait(200);
        QVERIFY(server.acted.isEmpty());
        QCOMPARE(live.requests, (QList<bool>{true, false}));
    }

    void nothingThatPressesKeysGoesWhileSomethingMayStillBeDown_data()
    {
        QTest::addColumn<QString>("row");
        QTest::newRow("Delete, of one's own choosing") << u"sendKeys"_s;
        QTest::newRow("a saved action") << u"saved:a1"_s;
        QTest::newRow("a typed text") << u"typeText"_s;
    }

    void nothingThatPressesKeysGoesWhileSomethingMayStillBeDown()
    {
        // The merged review's MEDIUM 2 (2026-11-06): Ctrl held here, and an action that presses keys or types is
        // picked. Keyboard and mouse are given back first; the console line's goodbye does not come in time, the line
        // is reset, and its live says that something may still be down, then the plain word for the giving back
        // (KvmdLive, a7). Ctrl may still be down on the machine: the action is not sent (it could land as Ctrl+Delete),
        // it is refused in those words, and so is the next one, until keyboard and mouse were taken anew.
        QFETCH(QString, row);
        Pretended server;
        Desk desk(server);
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        constexpr input::Pressed leftCtrl{0x1D, false, 0xA2};
        keys.press(leftCtrl);
        QCOMPARE(live.keys, (QList<std::pair<int, bool>>{{0xE0, true}}));
        QTRY_VERIFY(desk.isReady());
        const auto pick = [&] {
            desk.view.open(u"kvm"_s);
            if (row == u"sendKeys"_s) {
                desk.view.choose(row);
                desk.view.sendKeys(u"Delete"_s);
                desk.view.answer(true);
            } else if (row == u"typeText"_s) {
                desk.view.choose(row);
                desk.view.typeText(u"fixture"_s, false);
                desk.view.answer(true);
            } else {
                QTRY_VERIFY(desk.offers(row));
                desk.view.choose(row);
            }
        };
        const QString refused = row == u"typeText"_s
                                    ? u"error: NAS: Something that was pressed may still be down on this machine; no "
                                      "text was sent. Take keyboard and mouse again, and press and let go of it."_s
                                    : u"error: NAS: Something that was pressed may still be down on this machine; "
                                      "nothing was sent. Take keyboard and mouse again, and press and let go of it."_s;
        pick();
        QTest::qWait(50);
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        emit live.leftDown();
        live.answer(false);
        QTRY_VERIFY2(desk.told.contains(refused), qPrintable(desk.told.join(u'\n')));
        QTest::qWait(100);
        QVERIFY(server.acted.isEmpty());
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        // The next one, with nothing taken anew: refused at once.
        desk.told.clear();
        pick();
        QTRY_VERIFY2(desk.told.contains(refused), qPrintable(desk.told.join(u'\n')));
        QTest::qWait(100);
        QVERIFY(server.acted.isEmpty());
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        // Taken anew, so that what stayed down can be pressed and let go there: the next one goes after its release.
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        pick();
        QTest::qWait(50);
        QVERIFY(server.acted.isEmpty());
        live.answer(false);
        QTRY_COMPARE(server.acted.size(), 1);
    }

    void clipboardTextIsReadOnlyOnRequestAndStillNeedsConfirmation()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        int reads = 0;
        QString clipboard = u"example text\nsecond line"_s;
        desk.view.readClipboardWith([&] {
            ++reads;
            return clipboard;
        });
        const QSignalSpy loaded(&desk.view, &ui::ActionsView::clipboardLoaded);
        desk.view.loadClipboard();
        QCOMPARE(reads, 0);
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"typeText"_s);
        QCOMPARE(reads, 0);
        desk.view.loadClipboard();
        QCOMPARE(reads, 1);
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded.first().first().toString(), clipboard);
        QVERIFY(pretended.acted.isEmpty());
        desk.view.typeText(clipboard, false);
        QVERIFY(pretended.acted.isEmpty());
        QVERIFY(!desk.view.question().isEmpty());
        desk.view.answer(false);
        QVERIFY(pretended.acted.isEmpty());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"typeText"_s);
        clipboard = QString(2001, u'x');
        desk.view.loadClipboard();
        QCOMPARE(loaded.size(), 1);
        QVERIFY(!desk.view.form().value(u"problem"_s).toString().isEmpty());
        clipboard.clear();
        desk.view.loadClipboard();
        QCOMPARE(loaded.size(), 1);
        desk.view.setAllowed(false);
        const int before = reads;
        desk.view.loadClipboard();
        QCOMPARE(reads, before);
        QVERIFY(pretended.acted.isEmpty());
    }

    void clipboardKeepsUnicodeWholeAndDiscardsAClosedForm()
    {
        ui::ActionsView view;
        view.setAllowed(true);
        const QVariantMap form{{u"kind"_s, u"text"_s}, {u"machine"_s, u"Fixture"_s}};
        view.showForm(form);
        const char32_t sign = 0x1F600;
        QString clipboard = QString::fromUcs4(&sign, 1).repeated(2000);
        view.readClipboardWith([&] { return clipboard; });
        const QSignalSpy loaded(&view, &ui::ActionsView::clipboardLoaded);
        view.loadClipboard();
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded.first().first().toString(), clipboard);
        clipboard += u'x';
        view.loadClipboard();
        QCOMPARE(loaded.size(), 1);
        clipboard = QString(QChar(0xD800));
        view.loadClipboard();
        QCOMPARE(loaded.size(), 1);
        view.showForm(form);
        view.readClipboardWith([&] {
            view.showForm({});
            return u"no longer wanted"_s;
        });
        view.loadClipboard();
        QCOMPARE(loaded.size(), 1);
    }

    void whoMayOnlyLookGetsNoMenuAndSendsNothing()
    {
        Pretended pretended;
        Desk desk(pretended, u"viewer"_s);
        QTRY_VERIFY(desk.isReady());
        QVERIFY(!desk.view.allowed());
        desk.view.open(u"kvm"_s);
        desk.view.showPort(u"kvm"_s, 1);
        QTest::qWait(200);
        QVERIFY(desk.view.menu().isEmpty());
        QVERIFY(pretended.acted.isEmpty());
        QCOMPARE(pretended.savedAsked, 0);

        // An operator may, and so may an admin.
        Pretended other;
        const Desk operatorsDesk(other, u"operator"_s);
        QVERIFY(operatorsDesk.view.allowed());
        const Desk adminsDesk(other, u"admin"_s);
        QVERIFY(adminsDesk.view.allowed());
    }

    void whoMayNoLongerActHasNothingOpenAndNothingUnderWay()
    {
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) { return late(300); };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        core::Account account;
        account.id = u"u1"_s;
        account.name = u"anna"_s;
        // Something is on its way to the KVM, a question stands over the server's menu, and
        // machines are being picked.
        desk.pick({u"kvm"_s, u"srv"_s});
        QVERIFY(desk.wall.selecting());
        desk.view.showPort(u"kvm"_s, 1);
        desk.view.open(u"srv"_s);
        desk.view.choose(u"power:power_off"_s);
        QVERIFY(!desk.view.question().isEmpty());
        QVERIFY(desk.view.busy());

        // Elsewhere an admin makes whoever sits here somebody who may only look: it is as if the
        // wall had been left by one and come to by another.
        account.role = u"viewer"_s;
        desk.actions.enter(account);
        QVERIFY(!desk.view.allowed());
        QVERIFY(desk.view.menu().isEmpty());
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        QVERIFY(!desk.wall.selecting());
        QCOMPARE(desk.view.notices()->count(), 0);
        // The answer to what was on its way is nobody's, and nothing is opened or sent.
        QTest::qWait(500);
        QCOMPARE(desk.told, QStringList{u"working: NAS: Show Build box…"_s});
        desk.view.answer(true);
        desk.view.open(u"kvm"_s);
        desk.view.openPicked();
        QVERIFY(desk.view.menu().isEmpty());
        QCOMPARE(pretended.acted.size(), 1);

        // An operator again: may act, and the machine is free.
        account.role = u"operator"_s;
        desk.actions.enter(account);
        QVERIFY(desk.view.allowed());
        desk.view.open(u"kvm"_s);
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"NAS"_s);
        desk.view.choose(u"power:atx_power_long"_s);
        QVERIFY(!desk.view.question().isEmpty());
        // Made an admin while a question stands over a menu: nothing that is open is taken away,
        // and nothing either when the server says the same of them a minute later.
        account.role = u"admin"_s;
        desk.actions.enter(account);
        desk.actions.enter(account);
        QVERIFY(desk.view.allowed());
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"NAS"_s);
        QVERIFY(!desk.view.question().isEmpty());
        QVERIFY(desk.view.busy());
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 2);
        QCOMPARE(pretended.acted.constLast()[u"action"_s].toString(), u"atx_power_long"_s);
    }

    void aMenuOpensForAMachineWithWhatTheServerHasSaved()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        QVERIFY(desk.view.menu().isEmpty());
        desk.view.open(u"kvm"_s);
        // At once, with what is known already.
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"NAS"_s);
        QVERIFY(desk.offers(u"keys:ShiftLeft"_s));
        QVERIFY(desk.offers(u"power:atx_power"_s));
        QVERIFY(desk.offers(u"port:1"_s));
        QVERIFY(!desk.offers(u"saved:a1"_s));
        // And then with the actions saved on the server, and whom the KVM can wake.
        QTRY_VERIFY(desk.offers(u"saved:a1"_s));
        QTRY_VERIFY(desk.offers(u"wake:00:11:22:aa:bb:cc"_s));
        QCOMPARE(pretended.savedAsked, 1);
        QCOMPARE(pretended.wakeAsked, 1);

        // Closed, and opened for the server: a controller wakes nobody, and is not asked.
        desk.view.close();
        QVERIFY(desk.view.menu().isEmpty());
        desk.view.open(u"srv"_s);
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"Rack server"_s);
        QVERIFY(desk.offers(u"power:power_off"_s));
        QVERIFY(!desk.offers(u"power:power_on"_s));
        QTRY_COMPARE(pretended.savedAsked, 2);
        QTest::qWait(150);
        QCOMPARE(pretended.wakeAsked, 1);
        QVERIFY(!desk.offers(u"wake:00:11:22:aa:bb:cc"_s));

        // A machine the wall does not have has no menu: the one that is open stays.
        desk.view.open(u"nobody"_s);
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"Rack server"_s);
    }

    void anOpenMenuIsOfTheMachineAsItIsNow()
    {
        Pretended pretended;
        Desk desk(pretended, u"operator"_s, 50);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"srv"_s);
        QVERIFY(desk.offers(u"power:power_off"_s));
        // Somebody switches the server off, elsewhere: it is offered "Power on" now, and says how it is.
        pretended.serverIsOn = false;
        QTRY_VERIFY(desk.offers(u"power:power_on"_s));
        QVERIFY(!desk.offers(u"power:power_off"_s));
        QCOMPARE(desk.view.menu().value(u"warning"_s).toString(), u"Powered off"_s);

        // A machine that leaves the wall takes its menu with it.
        desk.view.open(u"kvm"_s);
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"NAS"_s);
        pretended.kvmIsThere = false;
        QTRY_VERIFY(desk.view.menu().isEmpty());
    }

    void aRowIsSentAndToldInTheCorner()
    {
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) { return late(150); };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        // Under way: said so, and the menu holds still. A second click is not a second request.
        QCOMPARE(desk.told, QStringList{u"working: NAS: Wake screen…"_s});
        QVERIFY(desk.view.busy());
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.choose(u"keys:Enter"_s);
        // Done: the notice of what was under way goes, and what was done is told.
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(), u"ok: NAS: Shift sent"_s);
        QCOMPARE(desk.view.notices()->count(), 1);
        QVERIFY(!desk.view.busy());
        QCOMPARE(pretended.acted.size(), 1);
        QCOMPARE(pretended.acted.constFirst(), (QJsonObject{{u"machine"_s, u"kvm"_s},
                                                            {u"action"_s, u"keys"_s},
                                                            {u"keys"_s, u"ShiftLeft"_s},
                                                            {u"target"_s, pretended.markOf(u"kvm"_s)},
                                                            {u"input"_s, 0}}));
        // The menu stays open for the next thing.
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"NAS"_s);
        desk.view.choose(u"keys:Enter"_s);
        QTRY_COMPARE(pretended.acted.size(), 2);
        QTRY_COMPARE(desk.told.constLast(), u"ok: NAS: Enter sent"_s);

        // A row the menu does not have sends nothing.
        desk.view.choose(u"power:power_on"_s);
        desk.view.choose(u"no such row"_s);
        QTest::qWait(250);
        QCOMPARE(pretended.acted.size(), 2);
    }

    void whatCannotBeTakenBackIsAskedAboutFirst()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"power:atx_power_long"_s);
        // Asked, in the page's words; nothing is sent, and the menu holds still behind the question.
        QCOMPARE(desk.view.question(),
                 (QVariantMap{{u"title"_s, u"Hold power button"_s},
                              {u"text"_s, u"Hold power button on NAS?"_s},
                              {u"detail"_s, QString()},
                              {u"warning"_s, u"A long press cuts the power. Unsaved work is lost."_s},
                              {u"danger"_s, true},
                              {u"yes"_s, u"Hold power button"_s},
                              {u"targets"_s, QVariantList()},
                              {u"tick"_s, QString()},
                              {u"paces"_s, QVariantList()}}));
        QVERIFY(desk.view.busy());
        QVERIFY(pretended.acted.isEmpty());
        QVERIFY(desk.told.isEmpty());

        // No: nothing is sent, and the menu is there again.
        desk.view.answer(false);
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
        // An answer to nothing is nothing.
        desk.view.answer(true);
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());

        // Yes: sent, once.
        desk.view.choose(u"power:atx_power_long"_s);
        QVERIFY(!desk.view.question().isEmpty());
        desk.view.answer(true);
        QVERIFY(desk.view.question().isEmpty());
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told, (QStringList{u"working: NAS: Hold power button…"_s, u"ok: NAS: power button held"_s}));
        QCOMPARE(pretended.acted.size(), 1);
        QCOMPARE(pretended.acted.constFirst(), (QJsonObject{{u"machine"_s, u"kvm"_s},
                                                            {u"action"_s, u"atx_power_long"_s},
                                                            {u"target"_s, pretended.markOf(u"kvm"_s)}}));
        QVERIFY(!desk.view.busy());
    }

    void whatTheServerAddsIsTold()
    {
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) {
            return Answered{200, QByteArray("{\"ok\": true, \"note\": \"already on\"}")};
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        pretended.serverIsOn = false;
        desk.feed.lookAgainSoon();
        desk.view.open(u"srv"_s);
        QTRY_VERIFY_WITH_TIMEOUT(desk.offers(u"power:power_on"_s), 3000);
        desk.view.choose(u"power:power_on"_s);
        desk.view.answer(true);
        // Left as it was, and that is no failure.
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(), u"ok: Rack server: already on"_s);
        QCOMPARE(pretended.acted.constFirst(), (QJsonObject{{u"machine"_s, u"srv"_s},
                                                            {u"action"_s, u"power_on"_s},
                                                            {u"target"_s, pretended.markOf(u"srv"_s)}}));
    }

    void aRefusalIsToldInTheServersWords()
    {
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) {
            return Answered{409, QByteArray("{\"code\": \"busy\", \"message\": \"Something else is being done to NAS "
                                            "at this moment. Wait for it to finish.\"}")};
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"power:jiggler_on"_s);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(),
                 u"error: NAS: Something else is being done to NAS at this moment. Wait for it to finish."_s);
        // The menu is there, and can be used again.
        QVERIFY(!desk.view.busy());
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"NAS"_s);
        QCOMPARE(desk.view.notices()->count(), 1);
    }

    void noAnswerIsToldAsWhatItIsAndNothingIsSentAgain()
    {
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) {
            Answered none;
            none.hangUp = true;
            return none;
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"power:atx_power"_s);
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(), u"error: NAS: no answer to \"Press power button\". It may have been done all "
                                        "the same: look before sending it again."_s);
        QVERIFY(!desk.view.busy());
        QTest::qWait(300);
        QCOMPARE(pretended.acted.size(), 1);

        // The server's own word for having lost sight of it is told the same way, and not as the
        // server's sentence, which would read like a refusal.
        pretended.onAction = [](const QJsonObject&) {
            return Answered{504, QByteArray("{\"code\": \"timeout\", \"message\": \"NAS was being changed.\"}")};
        };
        desk.view.choose(u"power:atx_reset"_s);
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.size(), 4);
        QCOMPARE(desk.told.constLast(), u"error: NAS: no answer to \"Press reset button\". It may have been done all "
                                        "the same: look before sending it again."_s);
        QCOMPARE(pretended.acted.size(), 2);

        // And so is its word for an answer of the machine's that broke off: it went out.
        pretended.onAction = [](const QJsonObject&) {
            return Answered{502, QByteArray("{\"code\": \"dropped\", \"message\": \"The connection to the JetKVM "
                                            "ended\"}")};
        };
        desk.view.choose(u"power:atx_power"_s);
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.size(), 6);
        QCOMPARE(desk.told.constLast(), u"error: NAS: no answer to \"Press power button\". It may have been done all "
                                        "the same: look before sending it again."_s);
        QTest::qWait(300);
        QCOMPARE(pretended.acted.size(), 3);
    }

    void aMachineTheServerCannotReachIsARefusalThatCanBeSentAgain()
    {
        // The server answers that the KVM did not: nothing was done to it. That is the server's
        // sentence, and not "it may have been done all the same".
        Pretended pretended;
        pretended.onAction = [](const QJsonObject& action) -> Answered {
            if (action[u"machine"_s].toString() == u"kvm"_s) {
                return {502, QByteArray("{\"code\": \"unreachable\", \"message\": \"Device is unreachable\"}")};
            }
            return {200, QByteArray("{\"ok\": true, \"note\": null}")};
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(), u"error: NAS: Device is unreachable"_s);
        desk.view.close();

        // In a run on several it is one that failed, and is offered again.
        desk.pick({u"kvm"_s, u"srv"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, -1, false);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: bad: Device is unreachable"_s, u"Rack server: ok: Shift sent"_s}));
        QCOMPARE(desk.run(u"summary"_s), u"1 succeeded, 1 failed."_s);
        QCOMPARE(desk.run(u"again"_s), u"Retry failed"_s);
    }

    void oneThingAtATimeToAMachine()
    {
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) { return late(400); };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        // From the numbers on the machine's card: sent, and the wall is not held still for it.
        desk.view.showPort(u"kvm"_s, 1);
        QCOMPARE(desk.told, QStringList{u"working: NAS: Show Build box…"_s});
        QVERIFY(!desk.view.busy());
        // While that is out, nothing else goes to this machine: said, and not sent. Not from its
        // card, and not from its menu, where it is said before anything is asked about.
        desk.view.showPort(u"kvm"_s, 2);
        QCOMPARE(desk.told.constLast(), u"info: NAS: \"Show Build box\" is still under way. Wait for its answer."_s);
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"power:atx_power_long"_s);
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        QCOMPARE(desk.told.size(), 3);
        QCOMPARE(desk.told.constLast(), u"info: NAS: \"Show Build box\" is still under way. Wait for its answer."_s);
        // Another machine is free meanwhile.
        desk.view.open(u"srv"_s);
        desk.view.choose(u"light:on"_s);
        QCOMPARE(desk.told.constLast(), u"working: Rack server: Locator light on…"_s);
        QTRY_COMPARE(pretended.acted.size(), 2);
        // Both are answered: each is told, and the first machine is free again.
        QTRY_VERIFY(desk.told.contains(u"ok: NAS: showing Build box"_s));
        QTRY_VERIFY(desk.told.contains(u"ok: Rack server: locator light on"_s));
        desk.view.showPort(u"kvm"_s, 2);
        QTRY_COMPARE(pretended.acted.size(), 3);
        QCOMPARE(pretended.acted.constLast(), (QJsonObject{{u"machine"_s, u"kvm"_s},
                                                           {u"action"_s, u"port"_s},
                                                           {u"port"_s, 2},
                                                           {u"target"_s, pretended.markOf(u"kvm"_s)}}));
    }

    void whatOneWindowSentIsUnderWayForEveryWindow()
    {
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) { return late(400); };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        // A second window: a wall and screens of its own, and the same word of what is under way.
        ui::WallView otherWall;
        ui::ActionsView otherView;
        auto other = std::make_unique<ui::MachineActions>(otherView, otherWall, desk.place, desk.underWay);
        core::Account account;
        account.id = u"u1"_s;
        account.name = u"anna"_s;
        account.role = u"operator"_s;
        other->enter(account);
        const auto toldThere = [&] {
            const ui::Notices& notices = *otherView.notices();
            return notices.count() == 0 ? QString()
                                        : notices.index(notices.count() - 1, 0).data(ui::Notices::TextRole).toString();
        };

        // Sent from the first: the second sends nothing to that machine meanwhile, and says why
        // where it was asked.
        desk.view.showPort(u"kvm"_s, 1);
        otherView.showPort(u"kvm"_s, 2);
        QCOMPARE(toldThere(), u"NAS: \"Show Build box\" is still under way. Wait for its answer."_s);
        QCOMPARE(desk.told.size(), 1);
        QTRY_VERIFY(desk.told.contains(u"ok: NAS: showing Build box"_s));
        QCOMPARE(pretended.acted.size(), 1);
        // Answered: the machine is free for both.
        QVERIFY(desk.underWay.isEmpty());
        otherView.showPort(u"kvm"_s, 2);
        QVERIFY(desk.underWay.contains(u"kvm"_s));
        desk.view.showPort(u"kvm"_s, 1);
        QCOMPARE(desk.told.constLast(), u"info: NAS: \"Show Port 3\" is still under way. Wait for its answer."_s);
        QTRY_COMPARE(pretended.acted.size(), 2);

        // The second window leaves the wall, or is closed, while what it sent is out: nobody is
        // left to hear the answer, and the machine is free for the first. What the first has out
        // itself stays under way.
        desk.view.open(u"srv"_s);
        desk.view.choose(u"light:on"_s);
        QVERIFY(desk.underWay.contains(u"srv"_s));
        other.reset();
        QVERIFY(!desk.underWay.contains(u"kvm"_s));
        QVERIFY(desk.underWay.contains(u"srv"_s));
        desk.view.showPort(u"kvm"_s, 1);
        QTRY_COMPARE(pretended.acted.size(), 4);
        QTRY_VERIFY(desk.underWay.isEmpty());
    }

    void aMenuHoldsStillForWhatItSentAndNotForAnothersAnswer()
    {
        Pretended pretended;
        // The server's controller takes its time; the KVM answers quickly.
        const auto held = std::make_shared<std::atomic<bool>>(true);
        pretended.onAction = [held](const QJsonObject& action) {
            Answered answer = late(0);
            if (action[u"machine"_s].toString() == u"srv"_s) {
                answer.held = held;
            }
            return answer;
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"srv"_s);
        desk.view.choose(u"light:on"_s);
        QVERIFY(desk.view.busy());
        // Meanwhile a number on the KVM's card is clicked, and that is answered first.
        desk.view.showPort(u"kvm"_s, 1);
        QTRY_VERIFY(desk.told.contains(u"ok: NAS: showing Build box"_s));
        // The menu is still waiting for its own.
        QVERIFY(desk.view.busy());
        QVERIFY(!desk.told.contains(u"ok: Rack server: locator light on"_s));
        held->store(false);
        QTRY_VERIFY(desk.told.contains(u"ok: Rack server: locator light on"_s));
        QVERIFY(!desk.view.busy());
    }

    void whatWasSentWhileAQuestionStoodIsNotSentOnTopOf()
    {
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) { return late(300); };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"power:atx_power"_s);
        QVERIFY(!desk.view.question().isEmpty());
        // Meanwhile somebody clicks a number on the machine's card.
        desk.view.showPort(u"kvm"_s, 1);
        // Yes to the question: said that something is under way, not sent, and the menu is let go.
        desk.view.answer(true);
        QCOMPARE(desk.told.constLast(), u"info: NAS: \"Show Build box\" is still under way. Wait for its answer."_s);
        QVERIFY(!desk.view.busy());
        QTRY_VERIFY(desk.told.contains(u"ok: NAS: showing Build box"_s));
        QTest::qWait(150);
        QCOMPARE(pretended.acted.size(), 1);
    }

    void theNumbersOnACardShowAnotherComputer()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        // The one that is on the screen already, and a number the machine does not have: nothing.
        desk.view.showPort(u"kvm"_s, 0);
        desk.view.showPort(u"kvm"_s, 7);
        desk.view.showPort(u"srv"_s, 1);
        desk.view.showPort(u"nobody"_s, 1);
        QTest::qWait(200);
        QVERIFY(pretended.acted.isEmpty());
        QVERIFY(desk.told.isEmpty());

        desk.view.showPort(u"kvm"_s, 1);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(), u"ok: NAS: showing Build box"_s);
        QCOMPARE(pretended.acted.constFirst(), (QJsonObject{{u"machine"_s, u"kvm"_s},
                                                            {u"action"_s, u"port"_s},
                                                            {u"port"_s, 1},
                                                            {u"target"_s, pretended.markOf(u"kvm"_s)}}));
        // No menu was opened for it.
        QVERIFY(desk.view.menu().isEmpty());
    }

    void aSavedActionThatWasChangedSinceIsNotRunOnTheStrengthOfAnOldRow()
    {
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) {
            return Answered{409, QByteArray("{\"code\": \"changed\", \"message\": \"\\\"Lock it\\\" was changed since "
                                            "you opened this list. Look at it again before running it.\"}")};
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        QTRY_VERIFY(desk.offers(u"saved:a1"_s));
        QCOMPARE(pretended.savedAsked, 1);
        desk.view.choose(u"saved:a1"_s);
        QTRY_COMPARE(desk.told.size(), 2);
        // It went with the state it was looked at, and the server's refusal is told.
        QCOMPARE(pretended.acted.constFirst(), (QJsonObject{{u"machine"_s, u"kvm"_s},
                                                            {u"action"_s, u"custom"_s},
                                                            {u"custom_id"_s, u"a1"_s},
                                                            {u"custom_changed"_s, 1},
                                                            {u"target"_s, pretended.markOf(u"kvm"_s)},
                                                            {u"input"_s, 0}}));
        QCOMPARE(desk.told.constLast(), u"error: NAS: \"Lock it\" was changed since you opened this list. Look at it "
                                        "again before running it."_s);
        // The list it was chosen from is out of date: it is closed, and asked for anew.
        QVERIFY(desk.view.menu().isEmpty());
        QTRY_COMPARE(pretended.savedAsked, 2);
    }

    // The outside review of 0.2.1, 4.8: the refusal of a saved action that was changed since, said late, closes the
    // menu its list came from. Not the menu of another machine opened since, which asked for the list anew and lists it
    // as it is now.
    void aLateRefusalOfASavedActionLeavesAMenuOpenedSinceForAnotherMachineWithTheListAsItIsNow()
    {
        Pretended pretended;
        pretended.more = 1;
        pretended.onAction = [](const QJsonObject&) {
            Answered refused{409, QByteArray("{\"code\": \"changed\", \"message\": \"\\\"Lock it\\\" was changed since "
                                             "you opened this list. Look at it again before running it.\"}")};
            refused.afterMs = 700;
            return refused;
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        QTRY_VERIFY(desk.offers(u"saved:a1"_s));
        desk.view.choose(u"saved:a1"_s);
        QTRY_COMPARE(pretended.acted.size(), 1);
        // Edited meanwhile; another machine's menu is opened, and lists it as it is now.
        pretended.saved = QJsonArray{QJsonObject{{u"id"_s, u"a1"_s},
                                                 {u"name"_s, u"Lock it"_s},
                                                 {u"kind"_s, u"keys"_s},
                                                 {u"keys"_s, u"MetaLeft,KeyL"_s},
                                                 {u"enter"_s, false},
                                                 {u"danger"_s, false},
                                                 {u"changed"_s, 2}}};
        desk.view.open(u"n1"_s);
        QTRY_COMPARE(pretended.savedAsked, 2);
        QTRY_VERIFY(desk.offers(u"saved:a1"_s));
        // The late refusal comes: told, and the list asked for once more, but the menu that is open stays.
        QTRY_VERIFY(desk.told.constLast().contains(u"was changed since"_s));
        QTRY_COMPARE(pretended.savedAsked, 3);
        QVERIFY(!desk.view.menu().isEmpty());
        QVERIFY(desk.offers(u"saved:a1"_s));
    }

    void keysOfOnesOwnChoosingGoThroughTheirBoxAndAQuestion()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        QVERIFY(desk.view.form().isEmpty());
        desk.view.open(u"kvm"_s);
        QVERIFY(desk.offers(u"sendKeys"_s));
        desk.view.choose(u"sendKeys"_s);
        // The box opens in the menu's place, for that machine.
        QVERIFY(desk.view.menu().isEmpty());
        QCOMPARE(desk.view.form(),
                 (QVariantMap{{u"kind"_s, u"keys"_s}, {u"machine"_s, u"NAS"_s}, {u"problem"_s, QString()}}));

        // Nothing chosen: said in the box, which stays; nothing is asked or sent.
        desk.view.sendKeys(QString());
        QCOMPARE(desk.view.form().value(u"problem"_s).toString(), u"Choose at least one key."_s);
        QVERIFY(desk.view.question().isEmpty());
        // The keyboard's Power key: said in the box in the server's words, and neither asked nor sent.
        desk.view.sendKeys(u"ControlLeft,Power"_s);
        QCOMPARE(desk.view.form().value(u"problem"_s).toString(),
                 u"The keyboard's Power key is not sent. A machine's power is under Power."_s);
        QVERIFY(desk.view.question().isEmpty());
        // A text is not taken by the box for keys.
        desk.view.typeText(u"dir"_s, true);
        QVERIFY(desk.view.question().isEmpty());

        // Keys: the box goes, and what was chosen is asked about once more.
        desk.view.sendKeys(u"ControlLeft,KeyC"_s);
        QVERIFY(desk.view.form().isEmpty());
        QCOMPARE(desk.view.question().value(u"title"_s).toString(), u"Send Ctrl+C"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Send Ctrl+C on NAS, port 1?"_s);
        QVERIFY(pretended.acted.isEmpty());
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told, (QStringList{u"working: NAS: Send Ctrl+C…"_s, u"ok: NAS: Ctrl+C sent"_s}));
        QCOMPARE(pretended.acted.constFirst(), (QJsonObject{{u"machine"_s, u"kvm"_s},
                                                            {u"action"_s, u"keys"_s},
                                                            {u"keys"_s, u"ControlLeft,KeyC"_s},
                                                            {u"target"_s, pretended.markOf(u"kvm"_s)},
                                                            {u"input"_s, 0}}));
        // Keys with no box open go nowhere.
        desk.view.sendKeys(u"ControlLeft,KeyV"_s);
        QVERIFY(desk.view.question().isEmpty());
        QTest::qWait(150);
        QCOMPARE(pretended.acted.size(), 1);
    }

    void aTextGoesThroughItsBoxAndIsShownOnceMore()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"typeText"_s);
        QCOMPARE(desk.view.form(),
                 (QVariantMap{{u"kind"_s, u"text"_s}, {u"machine"_s, u"NAS"_s}, {u"problem"_s, QString()}}));
        desk.view.typeText(QString(), true);
        QCOMPARE(desk.view.form().value(u"problem"_s).toString(), u"Enter the text to type."_s);
        desk.view.sendKeys(u"F5"_s);
        QVERIFY(desk.view.question().isEmpty());

        desk.view.typeText(u"ipconfig /all"_s, true);
        QVERIFY(desk.view.form().isEmpty());
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Type this on NAS, port 1?"_s);
        QCOMPARE(desk.view.question().value(u"detail"_s).toString(), u"ipconfig /all ⏎"_s);
        // No: nothing is typed.
        desk.view.answer(false);
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());

        desk.view.open(u"kvm"_s);
        desk.view.choose(u"typeText"_s);
        desk.view.typeText(u"ipconfig /all"_s, false);
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.size(), 2);
        // What was typed is told nowhere: that it was, is.
        QCOMPARE(desk.told, (QStringList{u"working: NAS: Type text…"_s, u"ok: NAS: text typed"_s}));
        QCOMPARE(pretended.acted.constFirst(), (QJsonObject{{u"machine"_s, u"kvm"_s},
                                                            {u"action"_s, u"text"_s},
                                                            {u"text"_s, u"ipconfig /all"_s},
                                                            {u"enter"_s, false},
                                                            {u"target"_s, pretended.markOf(u"kvm"_s)},
                                                            {u"input"_s, 0}}));
    }

    void aBoxIsClosedByHandAndWithItsMachineAndWithTheWall()
    {
        Pretended pretended;
        Desk desk(pretended, u"operator"_s, 50);
        QTRY_VERIFY(desk.isReady());
        // By hand.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"typeText"_s);
        QVERIFY(!desk.view.form().isEmpty());
        desk.view.closeForm();
        QVERIFY(desk.view.form().isEmpty());
        desk.view.typeText(u"dir"_s, true);
        QVERIFY(desk.view.question().isEmpty());

        // The machine leaves the wall: the box that was open for it goes with it.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"sendKeys"_s);
        QVERIFY(!desk.view.form().isEmpty());
        pretended.kvmIsThere = false;
        QTRY_VERIFY(desk.view.form().isEmpty());
        pretended.kvmIsThere = true;
        QTRY_VERIFY(desk.isReady());

        // The wall is left.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"sendKeys"_s);
        QVERIFY(!desk.view.form().isEmpty());
        desk.actions.leave();
        QVERIFY(desk.view.form().isEmpty());
        desk.view.sendKeys(u"F5"_s);
        QVERIFY(desk.view.question().isEmpty());
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
    }

    void whatIsOutToAMachineIsSaidBeforeItsBoxAsksAnything()
    {
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) { return late(400); };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"sendKeys"_s);
        // Meanwhile a number on the machine's card is clicked.
        desk.view.showPort(u"kvm"_s, 1);
        desk.view.sendKeys(u"F5"_s);
        // Said, and not asked about: it would not be sent.
        QCOMPARE(desk.told.constLast(), u"info: NAS: \"Show Build box\" is still under way. Wait for its answer."_s);
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(desk.view.form().isEmpty());
        QTRY_VERIFY(desk.told.contains(u"ok: NAS: showing Build box"_s));
        QCOMPARE(pretended.acted.size(), 1);
    }

    // b5: a PC with Intel AMT is put in another of its three views from its menu, as from the page's
    // Actions box: by its own call, the server's word told as the page's toast says it, and the menu
    // goes; a refusal is told in the server's words, and the menu stays. Not twice while one is asked.
    void aPcIsPutInAnotherViewFromItsMenu()
    {
        Pretended pretended;
        pretended.amtIsThere = true;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"amt"_s);
        QVERIFY(desk.offers(u"view:health"_s));
        QVERIFY(desk.offers(u"view:live"_s));
        // (The view it is in leads nowhere.)
        desk.view.choose(u"view:stills"_s);
        QTest::qWait(150);
        QVERIFY(pretended.viewsAsked.isEmpty());
        pretended.onView = [] {
            Answered later = Pretended::json({{u"ok"_s, true}, {u"amt_view"_s, u"health"_s}});
            later.afterMs = 200;
            return later;
        };
        desk.view.choose(u"view:health"_s);
        desk.view.choose(u"view:health"_s);
        QTRY_VERIFY(desk.told.contains(u"ok: Front desk: Health only"_s));
        QCOMPARE(pretended.viewsAsked, QStringList{u"health"_s});
        QVERIFY(desk.view.menu().isEmpty());
        pretended.amtView = u"health"_s;
        pretended.onView = [] {
            return Answered{403, R"({"code": "not_allowed", "message": "A token does not change how a tile is set."})"};
        };
        desk.view.open(u"amt"_s);
        desk.view.choose(u"view:live"_s);
        QTRY_VERIFY(desk.told.contains(u"error: Front desk: A token does not change how a tile is set."_s));
        QCOMPARE(pretended.viewsAsked, (QStringList{u"health"_s, u"live"_s}));
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"Front desk"_s);
        // A KVM has no views.
        desk.view.open(u"kvm"_s);
        QVERIFY(!desk.offers(u"view:health"_s));
    }

    // b11: a PC with Intel AMT that its server lists with no view (0.2.2, which has none, and answers PUT .../view with
    // its 404) is offered no view, and none is asked for: what a server does not have is not shown.
    void aPcItsServerSaysNoViewOfIsPutInNone()
    {
        Pretended pretended;
        pretended.amtIsThere = true;
        pretended.amtViewSaid = false;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"amt"_s);
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"Front desk"_s);
        for (const QString& row : {u"view:health"_s, u"view:stills"_s, u"view:live"_s}) {
            QVERIFY2(!desk.offers(row), qPrintable(row));
            desk.view.choose(row);
        }
        QTest::qWait(150);
        QVERIFY(pretended.viewsAsked.isEmpty());
    }

    // 0.4.0, as the web app's guide for clients asks it: every action names the machine its question was shown for (the
    // wall's `target`), and keys and text the computer on screen (`input`) or that the KVM has one (`one_input`); so
    // does a PC's view.
    void aServer040IsSentWhatEachQuestionWasShownFor()
    {
        Pretended pretended;
        pretended.more = 1;
        pretended.amtIsThere = true;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        const QString kvm = pretended.markOf(u"kvm"_s);
        // Keys for the computer on screen.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        QTRY_COMPARE(pretended.acted.size(), 1);
        QCOMPARE(pretended.acted[0], (QJsonObject{{u"machine"_s, u"kvm"_s},
                                                  {u"action"_s, u"keys"_s},
                                                  {u"keys"_s, u"ShiftLeft"_s},
                                                  {u"target"_s, kvm},
                                                  {u"input"_s, 0}}));
        QTRY_VERIFY(!desk.view.busy());
        // A power button: the machine alone, whatever is on its screen.
        desk.view.choose(u"power:atx_power_long"_s);
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 2);
        QCOMPARE(pretended.acted[1],
                 (QJsonObject{{u"machine"_s, u"kvm"_s}, {u"action"_s, u"atx_power_long"_s}, {u"target"_s, kvm}}));
        QTRY_VERIFY(!desk.view.busy());
        // Keys for a KVM of one input: that it has one.
        desk.view.open(u"n1"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        QTRY_COMPARE(pretended.acted.size(), 3);
        QCOMPARE(pretended.acted[2], (QJsonObject{{u"machine"_s, u"n1"_s},
                                                  {u"action"_s, u"keys"_s},
                                                  {u"keys"_s, u"ShiftLeft"_s},
                                                  {u"target"_s, pretended.markOf(u"n1"_s)},
                                                  {u"one_input"_s, true}}));
        QTRY_VERIFY(!desk.view.busy());
        // A PC's view: with the PC its tile is at.
        desk.view.open(u"amt"_s);
        desk.view.choose(u"view:health"_s);
        QTRY_COMPARE(pretended.viewBodies.size(), 1);
        QCOMPARE(pretended.viewBodies[0],
                 (QJsonObject{{u"view"_s, u"health"_s}, {u"target"_s, pretended.markOf(u"amt"_s)}}));
    }

    // A server before 0.4.0 (it says an older version, and its wall names no `target`): its machines are only looked at
    // (the outside security review of 0.3.0, 8-F2; before, it was sent what 0.2.0 sent it). Each menu says why, and
    // what to do about it, and offers nothing that acts on the machine; what is chosen of it anyway sends nothing; its
    // console is opened at its page, not signed in (that pass acts on it); the large view's keys are the view's own,
    // whose line keeps to looking (LiveLink).
    void aServerBefore040IsSentNothingThatActs()
    {
        Pretended pretended;
        pretended.before040();
        pretended.more = 1;
        pretended.amtIsThere = true;
        pretended.capabilities = QStringList{u"keys"_s, u"text"_s, u"power"_s, u"ports"_s, u"media"_s, u"wol"_s};
        pretended.mediaImages = QJsonArray{QJsonObject{{u"name"_s, u"x.iso"_s}, {u"size"_s, 100}}};
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.actions.useMedia([&desk](const QString&) { return &desk.client; });
        core::Account admin;
        admin.id = u"u2"_s;
        admin.name = u"ben"_s;
        admin.role = u"admin"_s;
        desk.actions.enter(admin);
        const QStringList acting{
            u"keys:ShiftLeft"_s, u"power:atx_power_long"_s, u"power:atx_power"_s,        u"port:1"_s,  u"typeText"_s,
            u"media"_s,          u"view:health"_s,          u"wake:00:11:22:aa:bb:cc"_s, u"saved:a1"_s};
        for (const QString& machine : {u"kvm"_s, u"n1"_s, u"srv"_s, u"amt"_s}) {
            desk.view.open(machine);
            QCOMPARE(desk.view.menu().value(u"keptToLooking"_s).toString(), QString::fromUtf8(core::olderServerSaid));
            for (const QString& row : acting) {
                QVERIFY2(!desk.offers(row), qPrintable(machine + u' ' + row));
                desk.view.choose(row);
                if (!desk.view.question().isEmpty()) {
                    desk.view.answer(true);
                }
            }
            desk.view.close();
        }
        // Several of them picked: said, and nothing offered.
        desk.pick({u"kvm"_s, u"n1"_s});
        desk.view.openPicked();
        QCOMPARE(desk.view.menu().value(u"keptToLooking"_s).toString(), QString::fromUtf8(core::olderServerSaid));
        QVERIFY(desk.view.menu().value(u"sections"_s).toList().isEmpty());
        desk.view.close();
        desk.wall.setSelecting(false);
        desk.view.openConsole(u"srv"_s);
        QTRY_COMPARE(desk.opened, QList<QUrl>{QUrl(u"https://192.168.1.60/"_s)});
        QVERIFY(!desk.view.askViewKeys(u"kvm"_s, u"ctrlAltDel"_s, {}));
        QVERIFY(desk.view.question().isEmpty());
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
        QVERIFY(pretended.viewsAsked.isEmpty());
        QCOMPARE(pretended.consoleAsked, 0);
        QCOMPARE(pretended.mediaChanged, 0);
        // And a server put to 0.4.0 since, its word asked anew: its machines are acted on again.
        pretended.targets = true;
        pretended.version = "0.4.0";
        desk.heard = false;
        desk.client.askHealth([&desk](const base::Result<core::Health>& said) { desk.heard = said.ok(); });
        desk.feed.askAnew();
        QTRY_VERIFY(desk.heard);
        QTRY_VERIFY(!desk.feed.machines().value(0).target.isEmpty());
        // (Its status of the machine at the tile, too: a row of before, of none, is not the tile's machine's.)
        QTRY_COMPARE(desk.feed.status().value(u"kvm"_s).target, pretended.markOf(u"kvm"_s));
        desk.view.open(u"kvm"_s);
        QCOMPARE(desk.view.menu().value(u"keptToLooking"_s).toString(), QString());
        QVERIFY(desk.offers(u"keys:ShiftLeft"_s));
        desk.view.choose(u"keys:ShiftLeft"_s);
        QTRY_VERIFY2(pretended.acted.size() == 1, qPrintable(desk.told.join(u" | "_s)));
    }

    // 0.4.0 as released (server.py: wol_targets, open_console, media_list with `target`; app.js, actionsDialog,
    // openSignedIn, mediaDialog): what is read of a machine for a menu names the machine the menu was opened for
    // (`?target=`): the computers its KVM can wake, a way into its console, and every list its Media box asks. Where
    // its tile is at another machine by then, the server reads nothing of it (409 machine_changed): no computer to wake
    // is offered, no console is opened and the corner says why in the server's words, the box closes; and the wall
    // fetched again closes what was opened for the machine before.
    void aServer040IsAskedWhatAMenuReadsForTheMachineItWasOpenedFor()
    {
        Pretended pretended;
        pretended.capabilities = QStringList{u"keys"_s, u"text"_s, u"power"_s, u"ports"_s, u"media"_s, u"wol"_s};
        Desk desk(pretended, u"admin"_s);
        desk.actions.useMedia([&desk](const QString&) { return &desk.client; });
        // (As the source of a server's wall has it: ServerSource.)
        QObject::connect(&desk.client, &core::ServerClient::wallToAskAgain, &desk.feed, &core::WallFeed::askAnew);
        QTRY_VERIFY(desk.isReady());
        const QByteArray kvm = pretended.markOf(u"kvm"_s).toLatin1();
        const QByteArray srv = pretended.markOf(u"srv"_s).toLatin1();
        desk.view.open(u"kvm"_s);
        QTRY_VERIFY(desk.offers(u"wake:00:11:22:aa:bb:cc"_s));
        desk.view.choose(u"media"_s);
        ui::MediaView& box = *desk.view.media();
        QVERIFY(box.opened());
        QTRY_COMPARE(pretended.mediaAsked, 1);
        desk.view.openConsole(u"srv"_s);
        QTRY_COMPARE(desk.opened.size(), 1);
        QCOMPARE(pretended.reads,
                 (QList<QByteArray>{"/api/v1/devices/kvm/wol?target=" + kvm, "/api/v1/devices/kvm/media?target=" + kvm,
                                    "/api/v1/devices/srv/console?target=" + srv}));
        // The KVM's tile pointed at another machine, which the wall names once it is fetched again: the box goes, says
        // so, and nothing more is read for it.
        pretended.marks.insert(u"kvm"_s, u"0123456789abcdef0123456789abcdef"_s);
        desk.feed.askAnew();
        QTRY_VERIFY(!box.opened());
        QVERIFY2(
            desk.told.contains(u"error: NAS: its media box was closed: its tile is at another machine now. Open it "
                               "again from its menu."_s),
            qPrintable(desk.told.join(u" | "_s)));
        const qsizetype reads = pretended.reads.size();
        QTest::qWait(300);
        QCOMPARE(pretended.reads.size(), reads);
        // The server's tile pointed elsewhere before the wall says so: no way into the console of the one put there,
        // the corner says why, and the wall is asked for again.
        int walls = desk.server.count("/api/v1/wall");
        pretended.marks.insert(u"srv"_s, u"fedcba9876543210fedcba9876543211"_s);
        desk.told.clear();
        desk.view.openConsole(u"srv"_s);
        QTRY_VERIFY(desk.server.count("/api/v1/wall") > walls);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.at(1),
                 u"error: Rack server: NAS is not the machine you saw any more: its tile was pointed at "
                 "another machine, or qKVM knows more of the machine since. Nothing was sent: look at "
                 "it again."_s);
        QCOMPARE(desk.opened.size(), 1);
        QCOMPARE(pretended.consoleAsked, 1);
        QTRY_COMPARE(desk.feed.machines().value(1).target, pretended.markOf(u"srv"_s));
        // The KVM's likewise: its menu offers no computer to wake of the one put there, and goes when the wall comes.
        // (Once no wall is on its way any more: one that was would name the new machine, and close the menu before it
        // had read anything.)
        core::testing::TurnsOfThisThread turns;
        do {
            walls = desk.server.count("/api/v1/wall");
            turns.wait(300);
        } while (desk.server.count("/api/v1/wall") != walls);
        pretended.marks.insert(u"kvm"_s, u"fedcba9876543210fedcba9876543210"_s);
        desk.view.open(u"kvm"_s);
        QTRY_VERIFY(desk.server.count("/api/v1/wall") > walls);
        QTRY_VERIFY(desk.view.menu().isEmpty());
        QCOMPARE(pretended.wakeAsked, 1);
        QCOMPARE(pretended.reads.constLast(),
                 QByteArray("/api/v1/devices/kvm/wol?target=0123456789abcdef0123456789abcdef"));
    }

    // The web's rule for a native driver ("a native driver that queues an action across a wait must hold it to the
    // machine it was confirmed for"), held here of every wall, also where the mark of the machine at a tile stays (this
    // PC's own, whose KVM an edit puts at another address; a server's, as here, whose wall shows it at another address
    // with the same `target`): a menu, its question and a box opened for a machine the wall shows at another address
    // since go; and what was confirmed and waits (for keyboard and mouse to be given back, for its turn in a run) is
    // not sent where the wall shows its machine elsewhere by then, and is not offered again.
    void whatWasAskedOfAMachineTheWallShowsElsewhereSinceDoesNotGo()
    {
        Pretended pretended;
        pretended.more = 1;
        Desk desk(pretended);
        HeldLive live;
        ui::ControlView controlView;
        ui::KeysByHand keys;
        ui::MachineControl control(controlView, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        QTRY_VERIFY(desk.isReady());
        // A menu and its question: kept across a wall that shows the KVM where it was (another machine of the wall
        // put elsewhere), and gone once it shows the KVM at another address.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"power:atx_power_long"_s);
        QVERIFY(!desk.view.question().isEmpty());
        pretended.nodeHosts.insert(u"n1"_s, u"192.168.1.40"_s);
        desk.feed.askAnew();
        QTRY_COMPARE(desk.feed.machines().value(2).host, u"192.168.1.40"_s);
        QVERIFY(!desk.view.question().isEmpty());
        QVERIFY(!desk.view.menu().isEmpty());
        pretended.kvmHost = u"192.168.1.23"_s;
        desk.feed.askAnew();
        QTRY_VERIFY(desk.view.question().isEmpty());
        QVERIFY(desk.view.menu().isEmpty());
        QVERIFY(!desk.view.busy());
        // A text confirmed, waiting for keyboard and mouse to be given back, while it is put elsewhere again.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"typeText"_s);
        desk.view.typeText(u"fixture"_s, false);
        desk.view.answer(true);
        QTRY_COMPARE(live.requests, (QList<bool>{true, false}));
        pretended.kvmHost = u"192.168.1.24"_s;
        desk.feed.askAnew();
        QTRY_COMPARE(desk.feed.machines().value(0).host, u"192.168.1.24"_s);
        live.answer(false);
        const QString said = u"error: NAS: "_s + QString::fromLatin1(core::notWhereItWasSaid);
        QTRY_VERIFY2(desk.told.contains(said), qPrintable(desk.told.join(u" | "_s)));
        QVERIFY(pretended.acted.isEmpty());
        QVERIFY(desk.underWay.isEmpty());
        // A run, paced: its second machine put elsewhere while it waits its turn.
        desk.pick({u"kvm"_s, u"n1"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, 2, false);
        QTRY_COMPARE(pretended.acted.size(), 1);
        pretended.nodeHosts.insert(u"n1"_s, u"192.168.1.41"_s);
        desk.feed.askAnew();
        QTRY_COMPARE(desk.feed.machines().value(2).host, u"192.168.1.41"_s);
        QTRY_VERIFY_WITH_TIMEOUT(desk.runIsOver(), 10'000);
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: ok: Shift sent"_s,
                                              u"Node 1: bad: "_s + QString::fromLatin1(core::notWhereItWasSaid)}));
        QCOMPARE(pretended.acted.size(), 1);
        QCOMPARE(pretended.acted[0][u"machine"_s].toString(), u"kvm"_s);
        QCOMPARE(desk.run(u"again"_s), QString());
    }

    // The same of this PC's own wall, whose machines no server names: a question asked of its KVM goes when an edit
    // puts that KVM at another address (here another KVM's), and neither is sent anything.
    // Keys of a KVM of this PC's own wall with several inputs, as the page's for its KVMs: named for the one on screen
    // in their question (and in the large view's, as an action), held to it by the KVM's own switch right before they
    // go (KvmdDevice::act), and none while which is on screen is not known.
    void keysOfAKvmOfThisPcsOwnWithSeveralInputsGoOnlyToTheOneOnScreen()
    {
        MadeUpKvm kvm;
        kvm.ports = {true, true, true};
        kvm.stand->keepsLines = true; // (as a real kvmd's web server keeps them: KvmdDevice::act)
        OwnDesk desk;
        const QString id = desk.add(kvm, u"NAS"_s);
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());
        QTRY_COMPARE(desk.feed.status().value(id).shownPort, 0);
        QVERIFY(desk.feed.status().value(id).severalInputs);
        const auto shortcuts = [&kvm] { return kvm.asked("/api/hid/events/send_shortcut"); };
        desk.view.open(id);
        desk.view.choose(u"keys:ControlLeft,AltLeft,Delete"_s);
        QVERIFY2(desk.view.question().value(u"text"_s).toString().contains(u"NAS, port 1"_s),
                 qPrintable(desk.view.question().value(u"text"_s).toString()));
        desk.view.answer(true);
        QTRY_COMPARE(shortcuts(), 1);
        // Switched at its own buttons while the question stood: nothing goes, said in its driver's words, the menu
        // goes, and the wall looks again.
        QTRY_VERIFY(desk.underWay.isEmpty());
        desk.view.open(id);
        desk.view.choose(u"keys:ControlLeft,AltLeft,Delete"_s);
        QVERIFY(!desk.view.question().isEmpty());
        kvm.shown = 1;
        desk.view.answer(true);
        QTRY_VERIFY2(
            desk.told.contains(u"error: NAS: It shows another computer than the one you saw (input 1): input 2 "
                               "is on screen now. Nothing was sent: look at it again."_s),
            qPrintable(desk.told.join(u'\n')));
        QCOMPARE(shortcuts(), 1);
        QVERIFY(desk.view.menu().isEmpty());
        QTRY_COMPARE(desk.feed.status().value(id).shownPort, 1);
        // The large view's Ctrl+Alt+Del go as an action named for the one on screen now, as the page's sentAsAnAction.
        QVERIFY(desk.view.askViewKeys(id, u"ctrlAltDel"_s, {}));
        QVERIFY2(desk.view.question().value(u"text"_s).toString().contains(u"NAS, port 2"_s),
                 qPrintable(desk.view.question().value(u"text"_s).toString()));
        desk.view.answer(true);
        QTRY_COMPARE(shortcuts(), 2);
        // Its switch does not answer: which is on screen not known, and no keys go, nor is a box opened for them.
        QTRY_VERIFY(desk.underWay.isEmpty());
        kvm.instead.insert("/api/switch"_ba, Answered{502, "502 Bad Gateway"_ba});
        desk.feed.lookNow();
        QTRY_VERIFY(desk.feed.status().value(id).ports.isEmpty());
        QVERIFY(desk.feed.status().value(id).severalInputs);
        desk.told.clear();
        desk.view.open(id);
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.openText(id);
        QVERIFY(desk.view.askViewKeys(id, u"altF4"_s, {}));
        QCOMPARE(desk.told, QStringList(3, u"error: NAS: "_s + QString::fromLatin1(core::inputUnknownSaid)));
        QVERIFY(desk.view.form().isEmpty());
        QVERIFY(desk.view.question().isEmpty());
        QTest::qWait(200);
        QCOMPARE(shortcuts(), 2);
        // (A KVM of one input: keysOfAKvmOfThisPcsOwnWithOneInputGoOnlyAfterItsSwitchsWordAskedRightBeforeThem.)
    }

    // A KVM of one input: its large view's keys go as an action too, as the page's sentAsAnAction sends them for every
    // machine that takes keys as one, never over the live line: its driver sends them only on its switch's word, asked
    // right before them, that it has none (the outside review of 0.2.1). On a wall that looks only every minute, so
    // that nothing else asks its switch meanwhile (the outside review of 0.2.1, 4.9: a look of the wall's was taken for
    // that read): none goes while that word is held, and none at all where it says it has several by then.
    void keysOfAKvmOfThisPcsOwnWithOneInputGoOnlyAfterItsSwitchsWordAskedRightBeforeThem()
    {
        MadeUpKvm single;
        single.stand->keepsLines = true;
        MadeUpKvm switched;
        switched.stand->keepsLines = true;
        OwnDesk desk(60'000);
        const QString one = desk.add(single, u"Lab"_s);
        const QString two = desk.add(switched, u"Shop"_s);
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());
        QVERIFY(!desk.feed.status().value(one).severalInputs);
        QVERIFY(!desk.feed.status().value(two).severalInputs);
        const auto shortcuts = [](const MadeUpKvm& kvm) { return kvm.asked("/api/hid/events/send_shortcut"); };
        // Its switch's word held: nothing goes until it has come. Held by the case itself (Answered::held), until it
        // lets go of it: not by a clock that a loaded PC may outrun (the outside re-check of 0.2.1, n4.7c). (For less
        // than the line's quiet time, 1.5 s here: OwnDesk's pace.)
        const auto wordHeld = std::make_shared<std::atomic<bool>>(true);
        Answered held = core::testing::refusal(503, u"UnavailableError"_s);
        held.held = wordHeld;
        single.instead.insert("/api/switch"_ba, held);
        const int read = single.asked("/api/switch");
        QVERIFY(desk.view.askViewKeys(one, u"ctrlAltDel"_s, {}));
        const QString asked = desk.view.question().value(u"text"_s).toString();
        QVERIFY2(asked.contains(u"Lab"_s) && !asked.contains(u"port"_s), qPrintable(asked));
        desk.view.answer(true);
        QTRY_COMPARE(single.asked("/api/switch"), read + 1);
        QCOMPARE(shortcuts(single), 0);
        QTest::qWait(200);
        QCOMPARE(shortcuts(single), 0);
        wordHeld->store(false);
        QTRY_VERIFY2(shortcuts(single) == 1, qPrintable(desk.told.join(u" | "_s)));
        QCOMPARE(single.did, QList<QByteArray>{"keys ControlLeft,AltLeft,Delete"_ba});
        // A switch put in since the wall looked: the keys' own read finds it, and nothing goes.
        switched.ports = {true, true};
        QVERIFY(desk.view.askViewKeys(two, u"ctrlAltDel"_s, {}));
        desk.view.answer(true);
        QTRY_VERIFY(desk.underWay.isEmpty());
        QTest::qWait(300);
        QCOMPARE(shortcuts(switched), 0);
        QVERIFY(switched.did.isEmpty());
        QVERIFY2(!desk.told.isEmpty() && desk.told.constLast().startsWith(u"error: Shop: "_s),
                 qPrintable(desk.told.join(u'\n')));
    }

    // Keys of one KVM, and of a run over several, refused for another computer on screen: how they are is asked again
    // at once, as the page's lookAgainAfter, not at the wall's next look (here a minute away).
    void keysRefusedForAnotherComputerOnScreenHaveTheWallLookAgainAtOnce()
    {
        MadeUpKvm first;
        first.ports = {true, true};
        first.stand->keepsLines = true;
        MadeUpKvm second;
        second.ports = {true, true};
        second.stand->keepsLines = true;
        OwnDesk desk(60'000);
        const QString one = desk.add(first, u"NAS"_s);
        const QString two = desk.add(second, u"Lab"_s);
        desk.sitDown();
        const auto bothOnTheFirst = [&] {
            return desk.isReady() && desk.feed.status().value(one).shownPort == 0 &&
                   desk.feed.status().value(two).shownPort == 0;
        };
        QTRY_VERIFY_WITH_TIMEOUT((desk.feed.lookNow(), bothOnTheFirst()), 20'000);
        desk.view.open(one);
        desk.view.choose(u"keys:ControlLeft,AltLeft,Delete"_s);
        QVERIFY(!desk.view.question().isEmpty());
        first.shown = 1;
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.filter(u"It shows another computer"_s).size(), qsizetype{1});
        QTRY_COMPARE_WITH_TIMEOUT(desk.feed.status().value(one).shownPort, 1, 3000);
        // A run, each of whose machines is refused so (none done, which would have the wall looked at again too): they
        // are looked at again at once as well. (Once the looks the refusal above had asked for are over: four, within
        // ten seconds, WallFeed::lookAgainSoon.)
        QTest::qWait(11'000);
        QTRY_VERIFY(desk.underWay.isEmpty());
        desk.pick({one, two});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        QVERIFY(!desk.view.question().isEmpty());
        first.shown = 0;
        second.shown = 1;
        desk.view.answer(true);
        QTRY_VERIFY(desk.runIsOver());
        QTRY_COMPARE_WITH_TIMEOUT(desk.feed.status().value(two).shownPort, 1, 3000);
        QCOMPARE(desk.feed.status().value(one).shownPort, 0);
        QCOMPARE(first.asked("/api/hid/events/send_shortcut"), 0);
        QCOMPARE(second.asked("/api/hid/events/send_shortcut"), 0);
    }

    // What was asked of a KVM of this PC's own wall goes nowhere once an edit has made it another, at the moment it
    // would go, also before the windows have heard of the edit (the outside review of 0.2.1: held where it is sent,
    // LocalWall).
    void whatWasAskedOfAKvmOfThisPcsOwnGoesNowhereOnceItIsEditedBeforeTheWallSaysSo()
    {
        const MadeUpKvm first;
        const MadeUpKvm other;
        OwnDesk desk;
        const QString id = desk.add(first, u"NAS"_s);
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());
        desk.view.open(id);
        desk.view.choose(u"keys:ControlLeft,AltLeft,Delete"_s);
        QVERIFY(!desk.view.question().isEmpty());
        core::OwnKvm moved = desk.own.kvms().constFirst();
        moved.address = other.stand->address();
        QVERIFY(desk.own.change(id, moved, u"secret"_s).ok());
        // (The windows' wall has not heard of it: nothing asked it anew.)
        desk.view.answer(true);
        QTRY_VERIFY2(desk.told.contains(u"error: NAS: "_s + QString::fromLatin1(core::notWhereItWasSaid)),
                     qPrintable(desk.told.join(u'\n')));
        QTest::qWait(300);
        QCOMPARE(first.asked("/api/hid/events/send_shortcut"), 0);
        QCOMPARE(other.asked("/api/hid/events/send_shortcut"), 0);
    }

    // An edit at the same address that makes it another KVM to the wall (another user it signs in as) takes what was
    // opened for it with it, as an edit of its address does (the outside review of 0.2.1: as the web's target_of has
    // it).
    void aMenuOfAKvmOfThisPcsOwnGoesWhenWhatItIsKnownByIsEditedAtTheSameAddress()
    {
        const MadeUpKvm kvm;
        OwnDesk desk;
        const QString id = desk.add(kvm, u"NAS"_s);
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());
        desk.view.open(id);
        QVERIFY(!desk.view.menu().isEmpty());
        // (Renamed: the same KVM, and its menu stays.)
        core::OwnKvm renamed = desk.own.kvms().constFirst();
        renamed.name = u"NAS 2"_s;
        QVERIFY(desk.own.change(id, renamed, std::nullopt).ok());
        desk.feed.askAnew();
        QTRY_COMPARE(desk.feed.machines().value(0).name, u"NAS 2"_s);
        QVERIFY(!desk.view.menu().isEmpty());
        core::OwnKvm otherUser = desk.own.kvms().constFirst();
        otherUser.user = u"operator"_s;
        QVERIFY(desk.own.change(id, otherUser, u"secret"_s).ok());
        desk.feed.askAnew();
        QTRY_VERIFY(desk.view.menu().isEmpty());
    }

    // The outside review of 0.2.1, 4.2: a large view of a KVM of this PC's own wall, whose machines name no `target`,
    // is held to where its KVM was as it came to be shown (whereOf, with what its wall knows it by): edited since to
    // another KVM, at the same address, its menu, keys and buttons are refused, as for a server's tile pointed
    // elsewhere.
    void aLargeViewOfAKvmOfThisPcsOwnOpensAndSendsNothingOnceItIsEditedToAnother()
    {
        const MadeUpKvm kvm;
        OwnDesk desk;
        const QString id = desk.add(kvm, u"NAS"_s);
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());
        const core::Machine opened = desk.feed.machines().constFirst();
        QVERIFY(opened.target.isEmpty());
        QVERIFY(!opened.ownMark.isEmpty());
        const ui::ShownAs shown{opened.target, ui::MachineActions::whereOf(opened)};
        desk.actions.useShownFor(
            [&](const QString& key) { return key == id ? std::optional<ui::ShownAs>(shown) : std::nullopt; });
        desk.view.open(id);
        QVERIFY(!desk.view.menu().isEmpty());
        desk.view.close();
        core::OwnKvm otherUser = desk.own.kvms().constFirst();
        otherUser.user = u"operator"_s;
        QVERIFY(desk.own.change(id, otherUser, u"secret"_s).ok());
        desk.feed.askAnew();
        QTRY_VERIFY(desk.feed.machines().constFirst().ownMark != opened.ownMark);
        desk.told.clear();
        desk.view.open(id);
        QVERIFY(desk.view.menu().isEmpty());
        QVERIFY(desk.view.askViewKeys(id, u"ctrlAltDel"_s, {}));
        QVERIFY(desk.view.question().isEmpty());
        const QString said =
            u"error: NAS: it is not the machine its large view was opened for (its address, or the KVM "
            u"it is, changed since). Nothing was sent: close its large view and open it again."_s;
        QCOMPARE(desk.told, (QStringList{said, said}));
        QTest::qWait(300);
        QCOMPARE(kvm.asked("/api/hid/events/send_shortcut"), 0);
    }

    // The outside review of 0.2.1, 4.2: a media box of a KVM of this PC's own wall lists only the KVM its card named as
    // it opened (Machine::ownMark): edited to another before the windows heard of it, nothing is listed of that one,
    // and the box closes and says why.
    void theMediaBoxOfAKvmOfThisPcsOwnListsOnlyTheKvmItsCardNamed()
    {
        MadeUpKvm kvm;
        kvm.hasDrive = true;
        kvm.msd.images = {{u"debian.iso"_s, QJsonObject{{u"size"_s, 700'000'000}, {u"complete"_s, true}}}};
        OwnDesk desk;
        const QString id = desk.add(kvm, u"NAS"_s);
        desk.actions.useMedia([&desk](const QString&) { return &desk.own; });
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());
        QTRY_VERIFY(desk.feed.status().value(id).offersMedia);
        const auto offersMedia = [&desk] {
            const QVariantList sections = desk.view.menu().value(u"sections"_s).toList();
            return std::ranges::any_of(sections, [](const QVariant& section) {
                const QVariantList rows = section.toMap().value(u"rows"_s).toList();
                return std::ranges::any_of(
                    rows, [](const QVariant& row) { return row.toMap().value(u"id"_s).toString() == u"media"_s; });
            });
        };
        desk.view.open(id);
        QVERIFY(offersMedia());
        // As it is: listed.
        desk.view.choose(u"media"_s);
        ui::MediaView& box = *desk.view.media();
        QVERIFY(box.opened());
        QTRY_VERIFY(!box.images().isEmpty());
        box.close();
        // Edited to sign in as another user (another KVM to its wall), and the windows' wall not told yet.
        desk.view.open(id);
        QVERIFY(offersMedia());
        core::OwnKvm otherUser = desk.own.kvms().constFirst();
        otherUser.user = u"operator"_s;
        QVERIFY(desk.own.change(id, otherUser, u"secret"_s).ok());
        desk.told.clear();
        desk.view.choose(u"media"_s);
        QTRY_VERIFY(!box.opened());
        QVERIFY(box.images().isEmpty());
        QVERIFY2(desk.told.size() == 1 &&
                     desk.told.constFirst().contains(u"NAS is not the KVM this box was opened for any more"_s),
                 qPrintable(desk.told.join(u'\n')));
    }

    // The second security review of 0.3.0, 4-C2: a KVM's drive goes to whichever of its computers is on screen. The
    // media box of a KVM of this PC's own wall that has several inputs names the input on screen in its question, and
    // says that while the image is mounted it goes to whichever is on screen; and the mount carries that input, which
    // the KVM's driver holds the connect to (input 2 is on screen here, and the image is connected only where the mount
    // names it). Of a restart, that the KVM's reset and power buttons may be wired to another of its computers (4-C1).
    // Where which input is on screen is not known, nothing is asked. (Red before: the question named the card alone.)
    void aMountOfAKvmOfSeveralInputsNamesTheInputOnScreen()
    {
        MadeUpKvm kvm;
        kvm.hasDrive = true;
        kvm.msd.images = {{u"debian.iso"_s, QJsonObject{{u"size"_s, 700'000'000}, {u"complete"_s, true}}}};
        kvm.atx = true;
        kvm.ports = {true, true};
        kvm.portNames = {u"Build"_s, u"Web"_s};
        kvm.shown = 1;
        OwnDesk desk;
        const QString id = desk.add(kvm, u"NAS"_s);
        desk.actions.useMedia([&desk](const QString&) { return &desk.own; });
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());
        QTRY_VERIFY(desk.feed.status().value(id).offersMedia);
        QTRY_COMPARE(desk.feed.status().value(id).shownPort, 1);
        desk.view.open(id);
        desk.view.choose(u"media"_s);
        ui::MediaView& box = *desk.view.media();
        QVERIFY(box.opened());
        QTRY_VERIFY(!box.images().isEmpty());
        box.pick(u"debian.iso"_s);
        const QString onScreen = u" The KVM's drive goes to the computer on screen: input 2 (Web) now, and while the "
                                 "image is mounted whichever of its computers is on screen."_s;
        QVERIFY(box.restartEnabled());
        box.chooseRestart(true);
        box.mount();
        const QString restarted = box.question().value(u"text"_s).toString();
        QVERIFY2(restarted.endsWith(onScreen + u" The KVM's reset and power buttons may be wired to another of its "
                                               "computers than the one on screen: that one is restarted then."_s),
                 qPrintable(restarted));
        // (4-V1: its board's "off" is no witness on a KVM of several inputs, and its power button is not pressed for
        // the restart then.)
        QVERIFY2(restarted.contains(u", and is restarted now with its reset button (nothing is pressed where its board "
                                    "says it is off): unsaved work on it is lost. Pick the KVM's drive in its boot "
                                    "menu."_s),
                 qPrintable(restarted));
        QVERIFY2(!restarted.contains(u"its power button"_s), qPrintable(restarted));
        box.answer(false);
        box.chooseRestart(false);
        box.mount();
        const QString text = box.question().value(u"text"_s).toString();
        QVERIFY2(text.endsWith(onScreen), qPrintable(text));
        box.answer(true);
        QTRY_VERIFY_WITH_TIMEOUT(kvm.msd.connected, 20'000);
        QTRY_VERIFY_WITH_TIMEOUT(!box.busy(), 20'000);
        QCOMPARE(kvm.asked("/api/atx/click"_ba), 0);
        // Its switch does not answer from here: which input is on screen is not known, and nothing is asked.
        kvm.instead.insert("/api/switch"_ba, Answered{502, "<html>502 Bad Gateway</html>"_ba, "text/html"_ba});
        QTRY_VERIFY_WITH_TIMEOUT(desk.feed.status().value(id).shownPort < 0, 20'000);
        QVERIFY(desk.feed.status().value(id).severalInputs);
        box.mount();
        QVERIFY(box.question().isEmpty());
        QCOMPARE(box.said(),
                 u"qKVM could not tell which of its computers the KVM shows now (its switch did not answer, "
                 "or there was no word from it yet), and an image mounted goes to the one on screen. "
                 "Nothing was asked: look at it again."_s);
        QVERIFY(box.saidBad());
    }

    // 4-C2 holds on this PC's own wall: the media box of a KVM of several inputs on a qKVM server's wall (three listed,
    // the first on screen) asks as before, naming no input (the server's mount takes none: the web's client shape gives
    // `input` to keys, a text and saved actions only).
    void aMountOfAServersKvmOfSeveralInputsAsksAsBefore()
    {
        Pretended pretended;
        pretended.capabilities = QStringList{u"keys"_s, u"text"_s, u"power"_s, u"ports"_s, u"media"_s};
        pretended.mediaImages = QJsonArray{QJsonObject{{u"id"_s, u"debian-13.iso"_s},
                                                       {u"name"_s, u"debian-13.iso"_s},
                                                       {u"size"_s, 700'000'000},
                                                       {u"partial"_s, false},
                                                       {u"sha256"_s, QJsonValue()}}};
        Desk desk(pretended, u"admin"_s);
        desk.actions.useMedia([&desk](const QString&) { return &desk.client; });
        QTRY_VERIFY(desk.isReady());
        QTRY_COMPARE(desk.feed.status().value(u"kvm"_s).shownPort, 0);
        QCOMPARE(desk.feed.status().value(u"kvm"_s).ports.size(), 3);
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"media"_s);
        ui::MediaView& box = *desk.view.media();
        QVERIFY(box.opened());
        QTRY_VERIFY(!box.images().isEmpty());
        box.pick(u"debian-13.iso"_s);
        box.mount();
        const QString text = box.question().value(u"text"_s).toString();
        QVERIFY2(!text.isEmpty() && !text.contains(u"on screen"_s), qPrintable(text));
        box.answer(true);
        QTRY_COMPARE(pretended.mediaChanged, 1);
    }

    void aQuestionOfAKvmOfThisPcsOwnWallGoesWhenItsAddressIsEdited()
    {
        const MadeUpKvm first;
        const MadeUpKvm other;
        OwnDesk desk;
        const QString id = desk.add(first, u"NAS"_s);
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());
        desk.view.open(id);
        desk.view.choose(u"keys:ControlLeft,AltLeft,Delete"_s);
        QVERIFY(!desk.view.question().isEmpty());
        core::OwnKvm moved = desk.own.kvms().constFirst();
        moved.address = other.stand->address();
        QVERIFY(desk.own.change(id, moved, u"secret"_s).ok());
        // (As the program's source of this wall asks it anew when it changes: PcSource.)
        desk.feed.askAnew();
        QTRY_VERIFY(desk.view.question().isEmpty());
        QVERIFY(desk.view.menu().isEmpty());
        desk.view.answer(true);
        QTest::qWait(300);
        QCOMPARE(first.asked("/api/hid/events/send_shortcut"), 0);
        QCOMPARE(other.asked("/api/hid/events/send_shortcut"), 0);
    }

    // Keys and text where which computer would take them cannot be said (several inputs, and its switch does not say
    // which is on screen) are not sent, nor asked about first, as the page holds them (unnamed); what sends no keys
    // goes.
    void keysAreNotSentWhereWhichComputerIsOnScreenIsNotKnown()
    {
        Pretended pretended;
        pretended.kvmShows = -1;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        QVERIFY(desk.feed.status().value(u"kvm"_s).severalInputs);
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.choose(u"keys:ControlLeft,AltLeft,Delete"_s);
        QCOMPARE(desk.told, (QStringList{u"error: NAS: "_s + QString::fromLatin1(core::inputUnknownSaid),
                                         u"error: NAS: "_s + QString::fromLatin1(core::inputUnknownSaid)}));
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        desk.view.choose(u"power:atx_power_long"_s);
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 1);
        QCOMPARE(pretended.acted[0], (QJsonObject{{u"machine"_s, u"kvm"_s},
                                                  {u"action"_s, u"atx_power_long"_s},
                                                  {u"target"_s, pretended.markOf(u"kvm"_s)}}));
    }

    // What a question was shown for is what goes, however the machine has changed while it stood: the computer that was
    // on screen (the server refuses it where another is on screen by then: 409 input_changed).
    void keysGoForTheComputerThatWasOnScreenWhenTheyWereAsked()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"keys:ControlLeft,AltLeft,Delete"_s);
        QVERIFY(!desk.view.question().isEmpty());
        pretended.kvmShows = 2;
        desk.feed.lookNow();
        QTRY_COMPARE(desk.feed.status().value(u"kvm"_s).shownPort, 2);
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 1);
        QCOMPARE(pretended.acted[0][u"input"_s], QJsonValue(0));
        QCOMPARE(pretended.acted[0][u"target"_s], QJsonValue(pretended.markOf(u"kvm"_s)));
    }

    // Keys asked for a KVM taken for one of a single input go nowhere once its status says, before they go, that it has
    // several (the page's learnedSeveral): which computer would take them is not the one the question was shown for.
    void keysAskedForAKvmOfOneInputAreNotSentOnceItShowsSeveral()
    {
        Pretended pretended;
        pretended.more = 1;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"n1"_s);
        desk.view.choose(u"keys:ControlLeft,AltLeft,Delete"_s);
        QVERIFY(!desk.view.question().isEmpty());
        pretended.severalUnknown.insert(u"n1"_s);
        desk.feed.lookNow();
        QTRY_VERIFY(desk.feed.status().value(u"n1"_s).severalInputs);
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(), u"error: Node 1: "_s + QString::fromLatin1(core::inputUnknownSaid));
        QTest::qWait(200);
        QVERIFY(pretended.acted.isEmpty());
    }

    // The server sent nothing since the machine at its tile, or the computer on its screen, is not the one the question
    // was shown for: told in its words, the menu it was chosen from goes (its saved actions are asked again, as after a
    // saved action that was changed), and nothing is sent again by itself.
    void aRefusalForAnotherMachineOrComputerIsToldAndItsMenuGoes_data()
    {
        QTest::addColumn<QByteArray>("code");
        QTest::newRow("another machine at its tile") << QByteArray("machine_changed");
        QTest::newRow("another computer on its screen") << QByteArray("input_changed");
    }

    void aRefusalForAnotherMachineOrComputerIsToldAndItsMenuGoes()
    {
        QFETCH(const QByteArray, code);
        Pretended pretended;
        pretended.onAction = [code](const QJsonObject&) {
            return Answered{409, "{\"code\": \"" + code +
                                     "\", \"message\": \"NAS is not as you saw it. Nothing was sent: look at it "
                                     "again.\"}"};
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        QTRY_COMPARE(pretended.savedAsked, 1);
        desk.view.choose(u"keys:ShiftLeft"_s);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(), u"error: NAS: NAS is not as you saw it. Nothing was sent: look at it again."_s);
        QVERIFY(desk.view.menu().isEmpty());
        QTRY_COMPARE(pretended.savedAsked, 2);
        QTest::qWait(300);
        QCOMPARE(pretended.acted.size(), 1);
    }

    // A run over several: each machine with what its question was shown for (its own computer on screen as it was
    // then); one whose computer on screen is not known is not sent to; and what was not sent for another machine or
    // computer is not offered again, as the page's runBulk.
    void aRunSendsEachWhatItsQuestionWasShownForAndOffersNoneAgainThatIsAnotherNow()
    {
        Pretended pretended;
        pretended.more = 2;
        pretended.severalUnknown.insert(u"n2"_s);
        // As the server decides, as it takes each: by the machine and the computer on screen the run named (`target`,
        // `input`), against what is at the tile and on the screen then; and what it did is recorded on the machine
        // that did it (the outside review of 0.2.1, 4.9: the fixture refused Node 1 by its name, and took the KVM's
        // keys whatever it showed). Node 1's tile is pointed elsewhere on the server just before it takes the run's.
        QStringList done;
        bool srvHasAKeyboard = false;
        const QString n1Was = pretended.markOf(u"n1"_s);
        pretended.onAction = [&pretended, &done, &srvHasAKeyboard](const QJsonObject& action) -> Answered {
            static const QHash<QString, QByteArray> names{
                {u"kvm"_s, "NAS"}, {u"srv"_s, "Rack server"}, {u"n1"_s, "Node 1"}, {u"n2"_s, "Node 2"}};
            const QString machine = action[u"machine"_s].toString();
            if (machine == u"n1"_s) {
                pretended.marks.insert(u"n1"_s, u"fedcba9876543210fedcba9876543212"_s);
            }
            if (action[u"target"_s].toString() != pretended.markOf(machine)) {
                return {409, "{\"code\": \"machine_changed\", \"message\": \"" + names.value(machine) +
                                 " is not the machine you saw any more. Nothing was sent: look at it again.\"}"};
            }
            if (action.contains(u"input"_s) && action[u"input"_s].toInt() != pretended.kvmShows) {
                return {409,
                        "{\"code\": \"input_changed\", \"message\": \"" + names.value(machine) +
                            " shows another computer than the one you saw. Nothing was sent: look at it again.\"}"};
            }
            if (machine == u"srv"_s && !srvHasAKeyboard) {
                return {400, QByteArray("{\"code\": \"unsupported\", \"message\": \"Rack server has no keyboard to "
                                        "press keys on.\"}")};
            }
            done.append(machine);
            return {200, QByteArray("{\"ok\": true, \"note\": null}")};
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"srv"_s, u"n1"_s, u"n2"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        // (While the question stands, the KVM shows another computer: it is sent for the one it showed.)
        pretended.kvmShows = 1;
        desk.feed.lookNow();
        QTRY_COMPARE(desk.feed.status().value(u"kvm"_s).shownPort, 1);
        desk.view.answerWith(true, 0, false);
        QTRY_VERIFY(desk.runIsOver());
        // (The KVM's keys named the computer the question showed, which is not the one on its screen when the server
        // takes them: refused there, and done nowhere.)
        QCOMPARE(
            desk.runRows(),
            (QStringList{u"NAS: bad: NAS shows another computer than the one you saw. Nothing was sent: look at it "
                         u"again."_s,
                         u"Rack server: bad: Rack server has no keyboard to press keys on."_s,
                         u"Node 1: bad: Node 1 is not the machine you saw any more. Nothing was sent: look at it "
                         u"again."_s,
                         u"Node 2: bad: "_s + QString::fromLatin1(core::inputUnknownSaid)}));
        QVERIFY(done.isEmpty());
        QCOMPARE(pretended.acted.size(), 3);
        QCOMPARE(pretended.acted[0][u"input"_s], QJsonValue(0));
        QCOMPARE(pretended.acted[0][u"target"_s], QJsonValue(pretended.markOf(u"kvm"_s)));
        QCOMPARE(pretended.acted[1][u"one_input"_s], QJsonValue(true));
        QCOMPARE(pretended.acted[1][u"target"_s], QJsonValue(pretended.markOf(u"srv"_s)));
        QCOMPARE(pretended.acted[2][u"target"_s], QJsonValue(n1Was));
        QVERIFY(n1Was != pretended.markOf(u"n1"_s));
        QCOMPARE(desk.run(u"again"_s), u"Retry failed"_s);
        // Sent once more: the refusal alone, done where it was sent.
        srvHasAKeyboard = true;
        desk.view.retryRun();
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(pretended.acted.size(), 4);
        QCOMPARE(pretended.acted[3][u"machine"_s].toString(), u"srv"_s);
        QCOMPARE(done, QStringList{u"srv"_s});
        QCOMPARE(desk.run(u"again"_s), QString());
    }

    // M1 of the fresh review of the 0.4.0 manners, as the page's watchPicks: a menu, its question and a box keep the
    // machine they were opened for. Where the wall comes again naming another machine at their tile (an admin pointed
    // it elsewhere and kept its name; a `bye gone` has the wall asked for at once), they go, and nothing is sent to the
    // machine that is there now. So for one machine and for several, and for a question a box asked. A menu opened
    // after that is of the machine there then.
    void whatWasOpenedForTheMachineATileWasAtGoesOnceTheTileIsAtAnother()
    {
        Pretended pretended;
        pretended.more = 1;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        const auto targetOf = [&](const QString& id) {
            const QList<core::Machine>& machines = desk.feed.machines();
            const auto found = std::ranges::find(machines, id, &core::Machine::id);
            return found == machines.end() ? QString() : found->target;
        };
        int edits = 0;
        // (Once the wall names the machine there now, and a row of how that one is has come: the row of the one before
        // goes with the wall that names another, as 0.4.0's rows say the machine they were found at.)
        const auto pointedElsewhere = [&](const QString& id) {
            pretended.marks.insert(id, QString(32, u"123456789abcdef"_s.at(edits++ % 15)));
            desk.feed.askAnew();
            return QTest::qWaitFor([&] {
                return targetOf(id) == pretended.markOf(id) &&
                       desk.feed.status().value(id).target == pretended.markOf(id);
            });
        };

        // A menu, of one machine and of several, stays where the wall comes again naming another machine at another
        // tile only: it is of the machines it was opened for, and those are where they were.
        desk.view.open(u"kvm"_s);
        QVERIFY(pointedElsewhere(u"n1"_s));
        QVERIFY(!desk.view.menu().isEmpty());
        desk.view.close();
        desk.pick({u"kvm"_s, u"srv"_s});
        desk.view.openPicked();
        QVERIFY(!desk.view.menu().isEmpty());
        QVERIFY(pointedElsewhere(u"n1"_s));
        QVERIFY(!desk.view.menu().isEmpty());
        desk.view.close();

        // The menu of one machine.
        desk.view.open(u"kvm"_s);
        QVERIFY(!desk.view.menu().isEmpty());
        QVERIFY(pointedElsewhere(u"kvm"_s));
        QVERIFY(desk.view.menu().isEmpty());
        desk.view.choose(u"power:atx_power_long"_s);
        QVERIFY(desk.view.question().isEmpty());
        // Its question, which goes with it.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"power:atx_power_long"_s);
        QVERIFY(!desk.view.question().isEmpty());
        QVERIFY(desk.view.busy());
        QVERIFY(pointedElsewhere(u"kvm"_s));
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(desk.view.menu().isEmpty());
        QVERIFY(!desk.view.busy());
        desk.view.answer(true);
        // A box, and the question it asked.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"sendKeys"_s);
        QVERIFY(!desk.view.form().isEmpty());
        QVERIFY(pointedElsewhere(u"kvm"_s));
        QVERIFY(desk.view.form().isEmpty());
        desk.view.sendKeys(u"F5"_s);
        QVERIFY(desk.view.question().isEmpty());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"sendKeys"_s);
        desk.view.sendKeys(u"F5"_s);
        QVERIFY(!desk.view.question().isEmpty());
        QVERIFY(pointedElsewhere(u"kvm"_s));
        QVERIFY(desk.view.question().isEmpty());
        desk.view.answer(true);
        // Several: their menu, its question, and a box for them.
        desk.pick({u"kvm"_s, u"n1"_s});
        desk.view.openPicked();
        QVERIFY(!desk.view.menu().isEmpty());
        QVERIFY(pointedElsewhere(u"n1"_s));
        QVERIFY(desk.view.menu().isEmpty());
        desk.view.openPicked();
        desk.view.choose(u"power:atx_power_long"_s);
        QVERIFY(!desk.view.question().isEmpty());
        QVERIFY(pointedElsewhere(u"n1"_s));
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(desk.view.menu().isEmpty());
        desk.view.answerWith(true, 0, true);
        desk.view.openPicked();
        desk.view.choose(u"sendKeys"_s);
        QVERIFY(!desk.view.form().isEmpty());
        QVERIFY(pointedElsewhere(u"kvm"_s));
        QVERIFY(desk.view.form().isEmpty());
        desk.view.openPicked();
        desk.view.choose(u"sendKeys"_s);
        desk.view.sendKeys(u"F5"_s);
        QVERIFY(!desk.view.question().isEmpty());
        QVERIFY(pointedElsewhere(u"kvm"_s));
        QVERIFY(desk.view.question().isEmpty());
        desk.view.answerWith(true, 0, true);
        QTest::qWait(200);
        QVERIFY(pretended.acted.isEmpty());

        // A menu opened now is of the machine there now.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"power:atx_power_long"_s);
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 1);
        QCOMPARE(pretended.acted[0][u"target"_s].toString(), pretended.markOf(u"kvm"_s));
    }

    // M2 and L2 of that review: the boxes for keys and for a text take the machine and the computer on its screen as
    // they open, as the page's editors take their picks, for one machine and for several; a question names the port the
    // keys go to. Another computer shown meanwhile does not have them sent to it (the server refuses them then: 409
    // input_changed). A menu's question names the computer on screen as the menu shows it, which is what goes.
    void theBoxesSendForTheComputerOnScreenAsTheyOpenedAndTheQuestionsNameIt()
    {
        Pretended pretended;
        pretended.more = 1;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        const auto shows = [&](int port) {
            pretended.kvmShows = port;
            desk.feed.lookNow();
            return QTest::qWaitFor([&] { return desk.feed.status().value(u"kvm"_s).shownPort == port; });
        };
        const QString kvm = pretended.markOf(u"kvm"_s);
        // Keys of one's own choosing.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"sendKeys"_s);
        QVERIFY(shows(2));
        desk.view.sendKeys(u"ControlLeft,KeyC"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Send Ctrl+C on NAS, port 1?"_s);
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 1);
        QCOMPARE(pretended.acted[0], (QJsonObject{{u"machine"_s, u"kvm"_s},
                                                  {u"action"_s, u"keys"_s},
                                                  {u"keys"_s, u"ControlLeft,KeyC"_s},
                                                  {u"target"_s, kvm},
                                                  {u"input"_s, 0}}));
        QTRY_VERIFY(desk.underWay.isEmpty());
        // A text, its box opened while the third computer is on screen.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"typeText"_s);
        QVERIFY(shows(1));
        desk.view.typeText(u"dir"_s, true);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Type this on NAS, port 3?"_s);
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 2);
        QCOMPARE(pretended.acted[1][u"input"_s], QJsonValue(2));
        QTRY_VERIFY(desk.underWay.isEmpty());
        // A menu's question: the computer on screen as the menu shows it, filled anew as that changes.
        desk.view.open(u"kvm"_s);
        QVERIFY(shows(0));
        desk.view.choose(u"keys:ControlLeft,AltLeft,Delete"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Ctrl+Alt+Del on NAS, port 1?"_s);
        desk.view.answer(false);
        QVERIFY(shows(1));
        desk.view.choose(u"keys:ControlLeft,AltLeft,Delete"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Ctrl+Alt+Del on NAS, Build box (port 2)?"_s);
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 3);
        QCOMPARE(pretended.acted[2][u"input"_s], QJsonValue(1));
        QTRY_VERIFY(desk.underWay.isEmpty());
        // A box for several: each as it was when it opened, the KVM named with its port.
        desk.pick({u"kvm"_s, u"n1"_s});
        desk.view.openPicked();
        desk.view.choose(u"sendKeys"_s);
        QVERIFY(shows(2));
        desk.view.sendKeys(u"F5"_s);
        const QVariantList listed = desk.view.question().value(u"targets"_s).toList();
        QCOMPARE(listed.size(), 2);
        QCOMPARE(listed[0].toMap().value(u"name"_s).toString(), u"NAS, Build box (port 2)"_s);
        QCOMPARE(listed[1].toMap().value(u"name"_s).toString(), u"Node 1"_s);
        desk.view.answerWith(true, 0, false);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(pretended.acted.size(), 5);
        QCOMPARE(pretended.acted[3][u"input"_s], QJsonValue(1));
        QCOMPARE(pretended.acted[4][u"one_input"_s], QJsonValue(true));
    }

    // M2 of that review: a box is not opened where what is put into it could name no computer on screen (several
    // inputs, and which is shown not known), as the page sends none (unnamed): that is said instead. And a box opened
    // for a KVM taken to have one input goes, with nothing asked or sent, once it says it has several (learnedSeveral),
    // for one machine and for several.
    void aBoxThatCouldNameNoComputerIsNotOpenedAndOneThatWouldNameNoneGoes()
    {
        Pretended pretended;
        pretended.more = 1;
        pretended.kvmShows = -1;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"sendKeys"_s);
        QVERIFY(desk.view.form().isEmpty());
        desk.view.openText(u"kvm"_s);
        QVERIFY(desk.view.form().isEmpty());
        QCOMPARE(desk.told, (QStringList{u"error: NAS: "_s + QString::fromLatin1(core::inputUnknownSaid),
                                         u"error: NAS: "_s + QString::fromLatin1(core::inputUnknownSaid)}));
        const auto several = [&](bool says) {
            if (says) {
                pretended.severalUnknown.insert(u"n1"_s);
            } else {
                pretended.severalUnknown.clear();
            }
            desk.feed.lookNow();
            return QTest::qWaitFor([&] { return desk.feed.status().value(u"n1"_s).severalInputs == says; });
        };
        desk.view.open(u"n1"_s);
        desk.view.choose(u"typeText"_s);
        QVERIFY(!desk.view.form().isEmpty());
        QVERIFY(several(true));
        QTRY_VERIFY(desk.view.form().isEmpty());
        desk.view.typeText(u"dir"_s, true);
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(several(false));
        desk.pick({u"srv"_s, u"n1"_s});
        desk.view.openPicked();
        desk.view.choose(u"sendKeys"_s);
        QVERIFY(!desk.view.form().isEmpty());
        QVERIFY(several(true));
        QTRY_VERIFY(desk.view.form().isEmpty());
        desk.view.sendKeys(u"F5"_s);
        QVERIFY(desk.view.question().isEmpty());
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
    }

    // M3 of that review, as web 0.4.0's sentAsAnAction: the large view's Ctrl+Alt+Del and Alt+F4 of a qKVM server
    // 0.4.0's machine are asked in the program's question, named for the computer on screen, and sent as an action that
    // names it (`input`), or that the KVM has one, never over the live line; from the keyboard on the screen as the
    // chord was pressed. While this window holds its keyboard and mouse they are given back first, as for keys, and
    // asked for again after. Keys with no name here, or which computer is on screen not known: not sent, and said. A
    // machine that takes no keys as an action: the large view's own, as before.
    void theLargeViewsCtrlAltDelAndAltF4GoAsActionsNamedForTheComputerOnScreen()
    {
        Pretended pretended;
        pretended.serverCapabilities = QStringList{u"power_state"_s};
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        const auto shows = [&](int port) {
            pretended.kvmShows = port;
            desk.feed.lookNow();
            return QTest::qWaitFor([&] { return desk.feed.status().value(u"kvm"_s).shownPort == port; });
        };
        QVERIFY(desk.view.askViewKeys(u"kvm"_s, u"ctrlAltDel"_s, {}));
        QCOMPARE(desk.view.question().value(u"title"_s).toString(), u"Ctrl+Alt+Del"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Ctrl+Alt+Del on NAS, port 1?"_s);
        QCOMPARE(desk.view.question().value(u"warning"_s).toString(),
                 u"Control is briefly released to send these keys, then requested again."_s);
        QVERIFY(!desk.view.question().value(u"danger"_s).toBool());
        QVERIFY(shows(2));
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 1);
        QCOMPARE(pretended.acted[0], (QJsonObject{{u"machine"_s, u"kvm"_s},
                                                  {u"action"_s, u"keys"_s},
                                                  {u"keys"_s, u"ControlLeft,AltLeft,Delete"_s},
                                                  {u"target"_s, pretended.markOf(u"kvm"_s)},
                                                  {u"input"_s, 0}}));
        QTRY_VERIFY(desk.underWay.isEmpty());
        QVERIFY(desk.view.askViewKeys(u"kvm"_s, u"altF4"_s, {0xe2, 0x3d}));
        QCOMPARE(desk.view.question().value(u"title"_s).toString(), u"Alt+F4"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(),
                 u"Alt+F4 on NAS, port 3? It closes the window that is in front there."_s);
        desk.view.answer(false);
        // Asked as what is pressed, which is what goes: Shift beside it is not asked as Alt+F4, nor said to close a
        // window (the outside review of 0.2.1, 4.3).
        QVERIFY(desk.view.askViewKeys(u"kvm"_s, u"altF4"_s, {0xe1, 0xe2, 0x3d}));
        QCOMPARE(desk.view.question().value(u"title"_s).toString(), u"Shift+Alt+F4"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Shift+Alt+F4 on NAS, port 3?"_s);
        QVERIFY(desk.view.question().value(u"danger"_s).toBool());
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 2);
        QCOMPARE(pretended.acted[1][u"keys"_s].toString(), u"ShiftLeft,AltLeft,F4"_s);
        QCOMPARE(pretended.acted[1][u"input"_s], QJsonValue(2));
        QTRY_VERIFY(desk.underWay.isEmpty());
        QVERIFY(desk.view.askViewKeys(u"kvm"_s, u"ctrlAltDel"_s, {0x04}));
        QVERIFY(desk.view.question().isEmpty());
        QCOMPARE(desk.told.constLast(), u"error: NAS: these keys cannot be sent as an action. Nothing was sent."_s);
        QVERIFY(!desk.view.askViewKeys(u"srv"_s, u"ctrlAltDel"_s, {}));
        QVERIFY(desk.view.question().isEmpty());

        // With this window's keyboard and mouse on it.
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        QVERIFY(desk.view.askViewKeys(u"kvm"_s, u"ctrlAltDel"_s, {}));
        desk.view.answer(true);
        QTest::qWait(100);
        QCOMPARE(pretended.acted.size(), 2);
        QCOMPARE(live.requests, (QList<bool>{true, false}));
        live.answer(false);
        QTRY_COMPARE(pretended.acted.size(), 3);
        QCOMPARE(pretended.acted[2][u"input"_s], QJsonValue(2));
        QTRY_COMPARE(live.requests, (QList<bool>{true, false, true}));
        QVERIFY(live.keys.isEmpty());

        QVERIFY(shows(-1));
        QVERIFY(desk.view.askViewKeys(u"kvm"_s, u"ctrlAltDel"_s, {}));
        QVERIFY(desk.view.question().isEmpty());
        QCOMPARE(desk.told.constLast(), u"error: NAS: "_s + QString::fromLatin1(core::inputUnknownSaid));
        QTest::qWait(150);
        QCOMPARE(pretended.acted.size(), 3);
    }

    // Against a server before 0.4.0 the large view's Ctrl+Alt+Del and Alt+F4 are its own, over its line, as 0.2.0 sends
    // them (a line that keeps to looking there: LiveLink, 8-F2): nothing is asked or sent here.
    void theLargeViewsKeysOfAServerBefore040AreTheViewsOwn()
    {
        Pretended pretended;
        pretended.before040();
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        QVERIFY(!desk.view.askViewKeys(u"kvm"_s, u"ctrlAltDel"_s, {}));
        QVERIFY(!desk.view.askViewKeys(u"kvm"_s, u"altF4"_s, {0xe2, 0x3d}));
        QVERIFY(desk.view.question().isEmpty());
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
        QVERIFY(desk.told.isEmpty());
    }

    // L1 of the fresh review of the round's fixes: the large view's Ctrl+Alt+Del and Alt+F4 go for the machine in its
    // picture. Where the wall names another at its tile by now than the one its view was opened for (as its live
    // picture took it: useShownFor), nothing is asked or sent, and that is said; where it names that one, they are
    // asked.
    void theLargeViewsKeysGoOnlyForTheMachineInItsPicture()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        QString shown = u"0123456789abcdef0123456789abcdef"_s;
        const QString where = ui::MachineActions::whereOf(desk.feed.machines().value(0));
        desk.actions.useShownFor([&shown, &where](const QString& key) {
            return key == u"kvm"_s ? std::optional<ui::ShownAs>(ui::ShownAs{shown, where}) : std::nullopt;
        });
        QVERIFY(desk.view.askViewKeys(u"kvm"_s, u"ctrlAltDel"_s, {}));
        QVERIFY(desk.view.question().isEmpty());
        QCOMPARE(desk.told,
                 (QStringList{u"error: NAS: the machine at its tile is not named as it was when its large "
                              u"view was opened. Nothing was sent: close its large view and open it again."_s}));
        shown = pretended.markOf(u"kvm"_s);
        QVERIFY(desk.view.askViewKeys(u"kvm"_s, u"altF4"_s, {}));
        QCOMPARE(desk.view.question().value(u"text"_s).toString(),
                 u"Alt+F4 on NAS, port 1? It closes the window that is in front there."_s);
        desk.view.answer(false);
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
    }

    // The outside review of 0.2.1, 4.4: the large view's Ctrl+Alt+Del and Alt+F4 of a machine that takes no keys as an
    // action go over its own line, after the program's own question. Before that way is chosen, they are held to the
    // machine in its picture and to a computer on its screen its keys can name: refused there, nothing is asked.
    void theLargeViewsKeysAreHeldToItsMachineAndAKnownInputWhicheverWayTheyGo()
    {
        Pretended pretended;
        pretended.capabilities = QStringList{u"power"_s, u"ports"_s};
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        // As it is: over its line (false: the large view asks).
        QVERIFY(!desk.view.askViewKeys(u"kvm"_s, u"altF4"_s, {}));
        bool same = false;
        desk.actions.useShownFor([&](const QString& key) {
            const auto machine = std::ranges::find(desk.feed.machines(), key, &core::Machine::id);
            return std::optional<ui::ShownAs>(ui::ShownAs{
                same ? machine->target : u"0123456789abcdef0123456789abcdef"_s, ui::MachineActions::whereOf(*machine)});
        });
        QVERIFY(desk.view.askViewKeys(u"kvm"_s, u"altF4"_s, {}));
        QCOMPARE(desk.told.constLast(),
                 u"error: NAS: the machine at its tile is not named as it was when its large "
                 u"view was opened. Nothing was sent: close its large view and open it again."_s);
        QVERIFY(desk.view.question().isEmpty());
        same = true;
        QVERIFY(!desk.view.askViewKeys(u"kvm"_s, u"altF4"_s, {}));
        pretended.kvmShows = -1;
        desk.feed.lookNow();
        QVERIFY(QTest::qWaitFor([&] { return desk.feed.status().value(u"kvm"_s).shownPort == -1; }));
        QVERIFY(desk.view.askViewKeys(u"kvm"_s, u"ctrlAltDel"_s, {}));
        QCOMPARE(desk.told.constLast(), u"error: NAS: "_s + QString::fromLatin1(core::inputUnknownSaid));
        QVERIFY(desk.view.question().isEmpty());
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
    }

    // The outside review of 0.2.1, 4.5: the server handed a way into the console of the machine asked for, and the wall
    // came to show another machine at its tile before that answer was handled (the same signed-in wall: its turn the
    // same). The pass is of the one asked for: no browser is sent with it, and that is said.
    void aConsoleAnsweredAfterItsTileWasPointedElsewhereOpensNothing()
    {
        Pretended pretended;
        // (The outside re-check of 0.2.1, n4.7e: its answer is held by the case until the wall shows the machine now at
        // its tile, never by a clock that a loaded PC may outrun: it came, once, while the old one was still there.)
        const auto answerHeld = std::make_shared<std::atomic<bool>>(true);
        pretended.onConsole = [answerHeld] {
            Answered answer = Pretended::json({{u"url"_s, u"https://192.168.1.60/console?pass=one-use"_s}});
            answer.held = answerHeld;
            return answer;
        };
        Desk desk(pretended, u"admin"_s);
        QTRY_VERIFY(desk.isReady());
        desk.view.openConsole(u"srv"_s);
        QTRY_COMPARE(pretended.consoleAsked, 1);
        pretended.marks.insert(u"srv"_s, u"fedcba9876543210fedcba9876543211"_s);
        desk.feed.askAnew();
        QTRY_COMPARE(desk.feed.machines().value(1).target, pretended.markOf(u"srv"_s));
        answerHeld->store(false);
        const QString said = u"error: Rack server: it is not the machine its console was asked for any more (another "
                             u"machine at its tile, or another address). Nothing was opened."_s;
        QTRY_VERIFY2(desk.told.contains(said), qPrintable(desk.told.join(u" | "_s)));
        QTest::qWait(200);
        QVERIFY(desk.opened.isEmpty());
        // Asked again for the one there now: opened.
        pretended.onConsole = nullptr;
        desk.view.openConsole(u"srv"_s);
        QTRY_COMPARE(desk.opened.size(), 1);
    }

    // The outside review of 0.2.1, 4.8: a late refusal of what was sent to one machine for another machine or computer
    // closes that machine's menu, and not one opened since for another.
    void aLateRefusalForOneMachineLeavesAMenuOpenedSinceForAnother()
    {
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) {
            Answered refused{409, "{\"code\": \"input_changed\", \"message\": \"NAS is not as you saw it. Nothing was "
                                  "sent: look at it again.\"}"};
            refused.afterMs = 600;
            return refused;
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        QVERIFY(desk.view.askViewKeys(u"kvm"_s, u"ctrlAltDel"_s, {}));
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 1);
        desk.view.open(u"srv"_s);
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"Rack server"_s);
        QTRY_VERIFY(desk.told.contains(u"error: NAS: NAS is not as you saw it. Nothing was sent: look at it again."_s));
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"Rack server"_s);
    }

    // L1 of the fresh review of the second fix round: so does everything else the large view opens, asks or sends for
    // its machine: its Actions menu, its Type text box, the buttons of its card (a port's number), its console. Where
    // the wall names another machine at the tile than its picture's, nothing is opened, asked or sent, and that is said
    // each time; where it names that one, they open as ever.
    void whatTheLargeViewOpensOrSendsIsForTheMachineInItsPicture()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        bool sameMachine = false;
        desk.actions.useShownFor([&](const QString& key) {
            const auto machine = std::ranges::find(desk.feed.machines(), key, &core::Machine::id);
            return std::optional<ui::ShownAs>(
                ui::ShownAs{sameMachine ? pretended.markOf(key) : u"0123456789abcdef0123456789abcdef"_s,
                            ui::MachineActions::whereOf(*machine)});
        });
        desk.view.open(u"kvm"_s);
        QVERIFY(desk.view.menu().isEmpty());
        desk.view.openText(u"kvm"_s);
        QVERIFY(desk.view.form().isEmpty());
        desk.view.showPort(u"kvm"_s, 1);
        QVERIFY(desk.view.question().isEmpty());
        desk.view.openConsole(u"srv"_s);
        const QString said = u": the machine at its tile is not named as it was when its large view was opened. "
                             u"Nothing was sent: close its large view and open it again."_s;
        QCOMPARE(desk.told, (QStringList{u"error: NAS"_s + said, u"error: NAS"_s + said, u"error: NAS"_s + said,
                                         u"error: Rack server"_s + said}));
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
        QCOMPARE(pretended.consoleAsked, 0);
        QVERIFY(desk.opened.isEmpty());
        sameMachine = true;
        desk.view.open(u"kvm"_s);
        QVERIFY(!desk.view.menu().isEmpty());
        desk.view.openText(u"kvm"_s);
        QVERIFY(!desk.view.form().isEmpty());
        desk.view.closeForm();
    }

    // L3 of the fresh review of the second fix round: the computers a KVM can wake fill only the menu they were asked
    // for. A's menu asks for them; its tile is pointed at B, and the menu goes; B's menu is opened and asks; A's list,
    // answered late, is not put in B's menu.
    void aWakeListFillsOnlyTheMenuItWasAskedFor()
    {
        Pretended pretended;
        int asked = 0;
        pretended.onWake = [&asked] {
            const bool first = ++asked == 1;
            Answered answer = Pretended::json(
                {{u"targets"_s,
                  QJsonArray{QJsonObject{{u"mac"_s, first ? u"00:11:22:aa:bb:01"_s : u"00:11:22:aa:bb:02"_s},
                                         {u"name"_s, first ? u"Old desk"_s : u"New desk"_s}}}}});
            // (The first is held on its line, kept open, until the test lets it go: no clock decides which comes
            // first; the fresh review of the third fix round, L1.)
            answer.streams = first;
            return answer;
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        QTRY_VERIFY(desk.server.isStreaming());
        QCOMPARE(asked, 1);
        pretended.marks.insert(u"kvm"_s, QString(32, QChar(u'7')));
        desk.feed.askAnew();
        QTRY_VERIFY(desk.view.menu().isEmpty());
        desk.view.open(u"kvm"_s);
        QTRY_VERIFY(desk.offers(u"wake:00:11:22:aa:bb:02"_s));
        QCOMPARE(asked, 2);
        // A's list comes now, and is heard: the client keeps no call out once every answer is in and was handed on.
        desk.server.endStream();
        QTRY_COMPARE(desk.client.limitsAlive(), 0);
        QVERIFY(desk.offers(u"wake:00:11:22:aa:bb:02"_s));
        QVERIFY(!desk.offers(u"wake:00:11:22:aa:bb:01"_s));
    }

    // L2 and L6 of that review: a machine its wall names in a shape this program does not know is sent nothing
    // (ServerClient); that is said before any question, any box, or any giving back of keyboard and mouse, and it is
    // left out of a question about several. And what is opened for it goes at every wall that comes: two such names are
    // never taken for one machine.
    void aMachineNamedInAShapeNotKnownIsRefusedBeforeAnythingIsAsked()
    {
        Pretended pretended;
        pretended.more = 1;
        pretended.marks.insert(u"kvm"_s, u"a mark of a later server"_s);
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        const QString said = u"error: NAS: "_s + QString::fromLatin1(core::unknownMarkSaid);
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"power:atx_power_long"_s);
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.choose(u"sendKeys"_s);
        QVERIFY(desk.view.form().isEmpty());
        desk.view.openText(u"kvm"_s);
        QVERIFY(desk.view.form().isEmpty());
        QCOMPARE(desk.told, (QStringList{said, said, said, said}));
        // Several: left out where they are taken, and said; their menu and its question count the two that remain, and
        // so does what it says yes with (the fresh review of the second fix round, L2).
        desk.pick({u"kvm"_s, u"srv"_s, u"n1"_s});
        desk.view.openPicked();
        QCOMPARE(desk.told.size(), 5);
        QCOMPARE(desk.told.constLast(), said);
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"2 KVMs selected"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Wake screen on 2 KVMs?"_s);
        QCOMPARE(desk.view.question().value(u"yes"_s).toString(), u"Run on 2 KVMs"_s);
        const QVariantList listed = desk.view.question().value(u"targets"_s).toList();
        QCOMPARE(listed.size(), 2);
        QCOMPARE(listed[0].toMap().value(u"name"_s).toString(), u"Rack server"_s);
        QCOMPARE(listed[1].toMap().value(u"name"_s).toString(), u"Node 1"_s);
        QCOMPARE(desk.told.size(), 5);
        desk.view.answerWith(false, -1, false);
        // A box for them alike: its question counts the two.
        desk.view.openPicked();
        QCOMPARE(desk.told.size(), 6);
        desk.view.choose(u"sendKeys"_s);
        desk.view.sendKeys(u"F5"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Send F5 on 2 KVMs?"_s);
        desk.view.answerWith(false, -1, false);
        // The large view's keys, with this window's keyboard and mouse on it: nothing asked, nothing given back.
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        QVERIFY(desk.view.askViewKeys(u"kvm"_s, u"ctrlAltDel"_s, {}));
        QVERIFY(desk.view.question().isEmpty());
        QCOMPARE(desk.told.size(), 7);
        QCOMPARE(desk.told.constLast(), said);
        QTest::qWait(100);
        QCOMPARE(live.requests, (QList<bool>{true}));
        // Its menu goes at the next wall, though it names that machine so again. (The menu of the several picked with
        // it, which leaves it out, stays.)
        const QSignalSpy walls(&desk.feed, &core::WallFeed::wallChanged);
        desk.view.open(u"kvm"_s);
        QVERIFY(!desk.view.menu().isEmpty());
        desk.feed.askAnew();
        QTRY_COMPARE(walls.count(), 1);
        QVERIFY(desk.view.menu().isEmpty());
        desk.view.openPicked();
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"2 KVMs selected"_s);
        desk.feed.askAnew();
        QTRY_COMPARE(walls.count(), 2);
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"2 KVMs selected"_s);
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
    }

    void aKvmsOwnConsoleIsOpenedAtItsDoor()
    {
        Pretended pretended;
        // A normal browser URL needs no signed-in console capability (kvmd advertises none).
        pretended.capabilities = QStringList{u"screen"_s, u"keys"_s, u"text"_s, u"live"_s, u"control"_s};
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        // From its card: the address the wall names for it, in a browser. A KVM hands out no pass.
        desk.view.openConsole(u"kvm"_s);
        QCOMPARE(desk.opened, QList<QUrl>{QUrl(u"http://192.168.1.22/"_s)});
        // From its menu, which stays: a console opens beside the program, not in its place.
        desk.view.open(u"kvm"_s);
        QVERIFY(desk.offers(u"console"_s));
        desk.view.choose(u"console"_s);
        QCOMPARE(desk.opened.size(), 2);
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"NAS"_s);
        // A machine the wall does not have has no console.
        desk.view.openConsole(u"nobody"_s);
        QCOMPARE(desk.opened.size(), 2);
        QTest::qWait(150);
        QCOMPARE(pretended.consoleAsked, 0);
        QVERIFY(desk.told.isEmpty());
    }

    // (0.4.0, B10r) "Open in", as the page's menu has it (app.js, openInLinks): a row for each link the server lists of
    // the machine, which opens that link alone and leaves the menu where it is: MeshCentral's https page and RustDesk's
    // app at the ID, by whatever Windows opens them with; Remote Desktop as an .rdp file of the host alone, written in
    // the program's folder for them and handed to Windows. Where none opens, that is said. What the server sends that
    // is no such link is no row, and none is offered where it lists none.
    void aServersMachineIsOpenedInWhatItsServerListsAndInNothingElse()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        {
            Pretended pretended;
            Desk desk(pretended);
            QTRY_VERIFY(desk.isReady());
            desk.view.open(u"srv"_s);
            QVERIFY(desk.offers(u"console"_s));
            QVERIFY(!desk.offers(u"openIn:meshcentral"_s));
            QVERIFY(!desk.offers(u"openIn:rustdesk"_s));
            QVERIFY(!desk.offers(u"openIn:rdp"_s));
        }
        {
            Pretended pretended;
            pretended.openIn = QJsonObject{{u"meshcentral"_s, u"https://mesh.example.org/?gotonode=abc"_s},
                                           {u"rustdesk"_s, u"123456789"_s},
                                           {u"rdp"_s, u"pc-7.example.org:3390"_s}};
            Desk desk(pretended);
            desk.actions.saveRdpFilesIn(folder.filePath(u"rdp"_s));
            QTRY_VERIFY(desk.isReady());
            desk.view.open(u"srv"_s);
            QVERIFY(desk.offers(u"openIn:meshcentral"_s));
            QVERIFY(desk.offers(u"openIn:rustdesk"_s));
            QVERIFY(desk.offers(u"openIn:rdp"_s));
            desk.view.choose(u"openIn:meshcentral"_s);
            desk.view.choose(u"openIn:rustdesk"_s);
            desk.view.choose(u"openIn:rdp"_s);
            QCOMPARE(desk.opened.size(), 3);
            QCOMPARE(desk.opened.mid(0, 2), (QList<QUrl>{QUrl(u"https://mesh.example.org/?gotonode=abc"_s),
                                                         QUrl(u"rustdesk://connection/new/123456789"_s)}));
            // The file in a folder of its own under the folder for them, named as the machine is.
            const QFileInfo rdp(desk.opened[2].toLocalFile());
            QVERIFY(desk.opened[2].isLocalFile());
            QCOMPARE(rdp.fileName(), u"Rack-server.rdp"_s);
            QCOMPARE(QFileInfo(rdp.absolutePath()).absolutePath(),
                     QFileInfo(folder.filePath(u"rdp"_s)).absoluteFilePath());
            QFile file(rdp.absoluteFilePath());
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), "full address:s:pc-7.example.org:3390\r\n"_ba);
            file.close();
            // Opened again before the first Remote Desktop read its file: another file, and the first one still there
            // as it was (the outside review of 0.4.0's Open in, F1: two machines of one name shared one file).
            desk.view.choose(u"openIn:rdp"_s);
            QCOMPARE(desk.opened.size(), 4);
            QVERIFY2(desk.opened[3] != desk.opened[2], qPrintable(desk.opened[3].toString()));
            QCOMPARE(QFileInfo(desk.opened[3].toLocalFile()).fileName(), u"Rack-server.rdp"_s);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), "full address:s:pc-7.example.org:3390\r\n"_ba);
            file.close();
            QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"Rack server"_s);
            QVERIFY(desk.told.isEmpty());
            // Where nothing opens them, each says so.
            desk.opens = false;
            desk.view.choose(u"openIn:meshcentral"_s);
            desk.view.choose(u"openIn:rustdesk"_s);
            desk.view.choose(u"openIn:rdp"_s);
            QCOMPARE(desk.told,
                     (QStringList{u"error: Rack server: no browser could be opened for its MeshCentral page."_s,
                                  u"error: Rack server: RustDesk could not be opened. Is it installed on this PC?"_s,
                                  u"error: Rack server: Remote Desktop could not be opened."_s}));
            QTest::qWait(150);
            QVERIFY(pretended.acted.isEmpty());
        }
        {
            // Of what is not one: a page over plain HTTP, or with a sign-in in it; an ID too short; a host with more
            // than a host in it, which an .rdp file would take as a setting of its own.
            Pretended pretended;
            pretended.openIn = QJsonObject{{u"meshcentral"_s, u"http://mesh.example.org/"_s},
                                           {u"rustdesk"_s, u"12345"_s},
                                           {u"rdp"_s, u"pc-7\r\nusername:s:admin"_s}};
            Desk desk(pretended);
            QTRY_VERIFY(desk.isReady());
            desk.view.open(u"srv"_s);
            QVERIFY(!desk.offers(u"openIn:meshcentral"_s));
            QVERIFY(!desk.offers(u"openIn:rustdesk"_s));
            QVERIFY(!desk.offers(u"openIn:rdp"_s));
            desk.view.choose(u"openIn:rdp"_s);
            QVERIFY(desk.opened.isEmpty());
        }
    }

    // A Remote Desktop file is written in this program's own data folder, never in the account's temporary folder,
    // which another account may be let write in: each opening's folder only its user's (this user, SYSTEM and the
    // administrators, nothing taken from the folder above), and the file handed to Windows only where no other account
    // can change it or its folder, or put another folder in their place, up to the data folder; otherwise nothing is
    // opened, and that is said (the outside security review of 0.4.0, F2). The folders of openings a day old go.
    void aRemoteDesktopFileIsOnlyItsUsersToChange()
    {
        using core::testing::onlyYours;
        using core::testing::setList;
        const QTemporaryDir data;
        QVERIFY(data.isValid());
        Pretended pretended;
        pretended.openIn = QJsonObject{{u"rdp"_s, u"pc-7.example.org:3390"_s}};
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"srv"_s);
        QVERIFY(desk.offers(u"openIn:rdp"_s));
        // Told nothing else: in a folder for them in the program's own data folder.
        desk.view.choose(u"openIn:rdp"_s);
        QCOMPARE(desk.opened.size(), 1);
        const QFileInfo usual(desk.opened[0].toLocalFile());
        const QString ownData = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        QCOMPARE(QFileInfo(usual.absolutePath()).absolutePath(),
                 QFileInfo(QDir(ownData).filePath(u"remote-desktop"_s)).absoluteFilePath());
        QVERIFY(QDir(usual.absolutePath()).removeRecursively());
        // A folder for them that lets other accounts add to it, as a shared one may: what is made in it takes nothing
        // of that.
        const QString root = data.filePath(u"remote-desktop"_s);
        QVERIFY(QDir().mkpath(root));
        QVERIFY(setList(data.path(), onlyYours));
        QVERIFY(setList(root, onlyYours + u"(A;OICI;0x1200af;;;BU)"_s));
        desk.actions.saveRdpFilesIn(root);
        desk.view.choose(u"openIn:rdp"_s);
        QCOMPARE(desk.opened.size(), 2);
        const QFileInfo rdp(desk.opened[1].toLocalFile());
        QCOMPARE(QFileInfo(rdp.absolutePath()).absolutePath(), QFileInfo(root).absoluteFilePath());
        QCOMPARE(core::changedBy(rdp.absoluteFilePath()), core::ChangedBy::OnlyYou);
        QCOMPARE(core::changedBy(rdp.absolutePath()), core::ChangedBy::OnlyYou);
        QVERIFY2(desk.told.isEmpty(), qPrintable(desk.told.join(u" | "_s)));
        // One that lets another account take a thing in it away, and so put another folder in the place of an
        // opening's: nothing is opened, and that is said; nor where the data folder above it does.
        QVERIFY(setList(root, onlyYours + u"(A;;0x40;;;BU)"_s));
        desk.view.choose(u"openIn:rdp"_s);
        QVERIFY(setList(root, onlyYours));
        QVERIFY(setList(data.path(), onlyYours + u"(A;;0x40;;;BU)"_s));
        desk.view.choose(u"openIn:rdp"_s);
        QVERIFY(setList(data.path(), onlyYours));
        QCOMPARE(desk.opened.size(), 2);
        const QString notOpened =
            u"error: Rack server: Remote Desktop was not opened: other accounts of this PC can change where its file "
            "would be (%1)."_s;
        QCOMPARE(desk.told, (QStringList{notOpened.arg(QDir::toNativeSeparators(root)),
                                         notOpened.arg(QDir::toNativeSeparators(data.path()))}));
        // The folder of an opening a day old, with its one file, goes at the next opening; one of today stays. So does
        // what is no such folder: one of another name, one that holds another file, and a junction of an opening's
        // name (what it leads to is not gone into).
        const auto oldFolder = [](const QString& folder, const QStringList& names) {
            if (!QDir().mkpath(folder)) {
                return false;
            }
            for (const QString& name : names) {
                QFile one(QDir(folder).filePath(name));
                if (!one.open(QIODevice::WriteOnly) || one.write("full address:s:pc-7.example.org:3390\r\n") != 38 ||
                    !one.setFileTime(QDateTime::currentDateTimeUtc().addDays(-2), QFileDevice::FileModificationTime)) {
                    return false;
                }
            }
            return true;
        };
        const QString old = QDir(root).filePath(u"open-Ab12Cd"_s);
        const QString otherName = QDir(root).filePath(u"kept-Ab12Cd"_s);
        const QString otherFile = QDir(root).filePath(u"open-Ef34Gh"_s);
        const QString elsewhere = data.filePath(u"elsewhere"_s);
        const QString linked = QDir(root).filePath(u"open-Ij56Kl"_s);
        QVERIFY(oldFolder(old, {u"Rack-server.rdp"_s}));
        QVERIFY(oldFolder(otherName, {u"Rack-server.rdp"_s}));
        QVERIFY(oldFolder(otherFile, {u"Rack-server.rdp"_s, u"notes.txt"_s}));
        QVERIFY(oldFolder(elsewhere, {u"Rack-server.rdp"_s}));
        QVERIFY(core::testing::junction(linked, elsewhere));
        const auto unlinked = qScopeGuard([linked] { QDir().rmdir(linked); });
        desk.view.choose(u"openIn:rdp"_s);
        QCOMPARE(desk.opened.size(), 3);
        QVERIFY(!QFileInfo::exists(old));
        QVERIFY(QFileInfo::exists(rdp.absoluteFilePath()));
        QVERIFY(QFileInfo::exists(desk.opened[2].toLocalFile()));
        QVERIFY(QFileInfo::exists(otherName + u"/Rack-server.rdp"_s));
        QVERIFY(QFileInfo::exists(otherFile + u"/Rack-server.rdp"_s));
        QVERIFY(QFileInfo::exists(elsewhere + u"/Rack-server.rdp"_s));
        QVERIFY(QFileInfo(linked).isJunction());
    }

    // And every folder above the data folder, up to the drive's root, before anything is made in them, as a copy's are
    // judged (the outside review of 0.4.0, A4): a data folder only its user's, in a folder of the drive's root that
    // takes Authenticated Users' right to change it from the root (made as Explorer makes one there), is refused, with
    // that folder named, and nothing is made in it. (The data folders of aRemoteDesktopFileIsOnlyItsUsersToChange, the
    // program's own and one in the account's temporary folder, are under the user's own folder, as Windows gives it,
    // and are not refused.)
    void aRemoteDesktopFileIsNotWrittenBelowAFolderOthersCanChange()
    {
        const QString drive = QDir::fromNativeSeparators(qEnvironmentVariable("SystemDrive", u"C:"_s)) + u"/"_s;
        const QString shared =
            QDir(drive).filePath(u"qkvm-rdp-%1"_s.arg(QRandomGenerator::global()->generate(), 8, 16, u'0'));
        if (!QDir(drive).mkdir(QFileInfo(shared).fileName())) {
            QSKIP(qPrintable(u"no folder could be made in "_s + drive));
        }
        const auto removed = qScopeGuard([shared] { QDir(shared).removeRecursively(); });
        const QString data = shared + u"/data"_s;
        QVERIFY(QDir().mkpath(data));
        QVERIFY(core::testing::setList(data, core::testing::onlyYours));
        QCOMPARE(core::aboveChangedBy(data), core::ChangedBy::OnlyYou);
        QCOMPARE(core::aboveChangedBy(shared), core::ChangedBy::Others);
        Pretended pretended;
        pretended.openIn = QJsonObject{{u"rdp"_s, u"pc-7.example.org:3390"_s}};
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"srv"_s);
        const QString root = data + u"/remote-desktop"_s;
        desk.actions.saveRdpFilesIn(root);
        desk.view.choose(u"openIn:rdp"_s);
        QVERIFY(desk.opened.isEmpty());
        QCOMPARE(desk.told,
                 QStringList{u"error: Rack server: Remote Desktop was not opened: other accounts of this PC "
                             "can change where its file would be (%1)."_s.arg(QDir::toNativeSeparators(shared))});
        QVERIFY(!QFileInfo::exists(root));
    }

    void aServersConsoleIsEnteredSignedIn()
    {
        Pretended pretended;
        pretended.onConsole = [] {
            Answered pass = Pretended::json({{u"url"_s, u"https://192.168.1.60/console?pass=one-use"_s}});
            pass.afterMs = 200;
            return pass;
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.openConsole(u"srv"_s);
        // Its controller is making a pass out: said, and nothing is opened yet.
        QCOMPARE(desk.told, QStringList{u"working: Rack server: Open console…"_s});
        QVERIFY(desk.opened.isEmpty());
        // A second click meanwhile has no second pass made out.
        desk.view.openConsole(u"srv"_s);
        QTRY_COMPARE(desk.opened.size(), 1);
        // Straight in, with the pass the server named; and nothing more is said of it.
        QCOMPARE(desk.opened.constFirst(), QUrl(u"https://192.168.1.60/console?pass=one-use"_s));
        QCOMPARE(pretended.consoleAsked, 1);
        QCOMPARE(desk.told.size(), 1);
        QCOMPARE(desk.view.notices()->count(), 0);
        // The next time, a pass of its own.
        desk.view.openConsole(u"srv"_s);
        QTRY_COMPARE(desk.opened.size(), 2);
        QCOMPARE(pretended.consoleAsked, 2);
    }

    void whoMayOnlyLookIsSentToAConsolesDoor()
    {
        Pretended pretended;
        Desk desk(pretended, u"viewer"_s);
        QTRY_VERIFY(desk.isReady());
        // No pass is asked for: the server would refuse it, and writes down who asks.
        desk.view.openConsole(u"srv"_s);
        QCOMPARE(desk.opened, QList<QUrl>{QUrl(u"https://192.168.1.60/"_s)});
        QTest::qWait(150);
        QCOMPARE(pretended.consoleAsked, 0);
    }

    void aConsoleWithoutThePassCapabilityStillOpensAtItsDoor()
    {
        Pretended pretended;
        pretended.serverCapabilities = QStringList{};
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.openConsole(u"srv"_s);
        QCOMPARE(desk.opened, QList<QUrl>{QUrl(u"https://192.168.1.60/"_s)});
        QTest::qWait(150);
        QCOMPARE(pretended.consoleAsked, 0);
    }

    void aPassThatIsRefusedIsToldAndNothingIsOpened()
    {
        Pretended pretended;
        pretended.onConsole = [] {
            return Answered{502,
                            QByteArray("{\"code\": \"unreachable\", \"message\": \"The controller did not answer\"}")};
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.openConsole(u"srv"_s);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(), u"error: Rack server: The controller did not answer"_s);
        QVERIFY(desk.opened.isEmpty());
        // And it can be tried again.
        pretended.onConsole = nullptr;
        desk.view.openConsole(u"srv"_s);
        QTRY_COMPARE(desk.opened.size(), 1);
    }

    void aPassThatLeadsElsewhereIsNotFollowed_data()
    {
        QTest::addColumn<QString>("named");
        QTest::newRow("another host") << u"https://elsewhere.example/console?pass=x"_s;
        QTest::newRow("another port") << u"https://192.168.1.60:8443/console?pass=x"_s;
        QTest::newRow("not encrypted") << u"http://192.168.1.60/console?pass=x"_s;
        QTest::newRow("a host that only begins so") << u"https://192.168.1.60.elsewhere.example/console"_s;
    }

    void aPassThatLeadsElsewhereIsNotFollowed()
    {
        QFETCH(const QString, named);
        Pretended pretended;
        pretended.onConsole = [named] { return Pretended::json({{u"url"_s, named}}); };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.openConsole(u"srv"_s);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(),
                 u"error: Rack server: the server named a console that is not this machine's. Nothing was opened."_s);
        QVERIFY(desk.opened.isEmpty());
    }

    // Publicly known holes in the firmware of a server's machine (0.6.0), in its open menu: judged here while the
    // server says nothing of them, and as the server says from the look on at which it does, being updated under an
    // open menu; null is a word too, and nothing is judged here again. An admin alone is told, and one who is an admin
    // no longer not from then on, without a look at the machine between. The menu that is open keeps the note it was
    // opened with, and has none where it had none, whatever is learnt under it: all its rows stand under that note,
    // and a press meant for one of them would meet another (the merged review of 0.6.0, c-5). One opened anew has it.
    void theHolesOfAMachinesFirmwareFollowTheServerAndWhoSitsHere()
    {
        Pretended pretended;
        pretended.kvmAbout = {{u"model"_s, u"RM10"_s}, {u"version"_s, u"V1.9.0 release2"_s}};
        Desk desk(pretended);
        bool isAdmin = true;
        QStringList asked;
        desk.actions.useAdministers([&](const QString& source) {
            asked.append(source);
            return isAdmin;
        });
        QTRY_VERIFY(desk.isReady());
        const auto told = [&desk] {
            const QVariantMap firmware = desk.view.menu().value(u"firmware"_s).toMap();
            return firmware.value(u"update"_s).toString().section(u" or later"_s, 0, 0);
        };
        // (That the open menu has the look's answer is seen by the version it says under the machine's name.)
        const auto learnt = [&](const QString& version) {
            pretended.kvmAbout[u"version"_s] = version;
            desk.feed.askAnew();
            return QTest::qWaitFor(
                [&] { return desk.view.menu().value(u"about"_s).toString().endsWith(u" · "_s + version); });
        };
        const auto toldAnew = [&] {
            desk.view.close();
            desk.view.open(u"kvm"_s);
            return told();
        };
        desk.view.open(u"kvm"_s);
        QCOMPARE(told(), u"Update it to 1.10.3"_s);
        QCOMPARE(asked.value(0), desk.place.reach(u"kvm"_s).source);
        // The server is updated: it knows of another.
        pretended.kvmFirmware =
            QJsonObject{{u"update_to"_s, u"2.0"_s},
                        {u"how"_s, u"Ask."_s},
                        {u"holes"_s, QJsonArray{QJsonObject{{u"id"_s, u"new"_s},
                                                            {u"says"_s, u"A new one."_s},
                                                            {u"first"_s, QJsonValue()},
                                                            {u"known_as"_s, QJsonArray{}},
                                                            {u"source"_s, u"https://example.com/new"_s}}}}};
        QVERIFY(learnt(u"V1.9.1 release1"_s));
        QCOMPARE(told(), u"Update it to 1.10.3"_s);
        QCOMPARE(toldAnew(), u"Update it to 2.0"_s);
        // Of its firmware nothing is known: said by it, and so it is, whatever this program's list says.
        pretended.kvmFirmware = QJsonValue();
        QVERIFY(learnt(u"V1.9.0 release2"_s));
        QCOMPARE(told(), u"Update it to 2.0"_s);
        QCOMPARE(toldAnew(), QString());
        QVERIFY(!desk.view.menu().isEmpty());
        // And by an older one again.
        pretended.kvmFirmware.reset();
        QVERIFY(learnt(u"V1.9.1 release1"_s));
        QCOMPARE(told(), QString());
        QCOMPARE(toldAnew(), u"Update it to 1.10.3"_s);
        // Its version is one without a known hole under the open menu, and is not said at all.
        QVERIFY(learnt(u"V9.9.9 release1"_s));
        QCOMPARE(told(), u"Update it to 1.10.3"_s);
        QCOMPARE(toldAnew(), QString());
        QVERIFY(learnt(u"V1.9.1 release1"_s));
        QCOMPARE(toldAnew(), u"Update it to 1.10.3"_s);
        pretended.kvmAbout = QJsonObject{{u"model"_s, u"RM10"_s}};
        desk.feed.askAnew();
        QTRY_VERIFY(desk.view.menu().value(u"about"_s).toString().endsWith(u"RM10"_s));
        QCOMPARE(told(), u"Update it to 1.10.3"_s);
        QCOMPARE(toldAnew(), QString());
        QVERIFY(learnt(u"V1.9.1 release1"_s));
        QCOMPARE(told(), QString());
        QCOMPARE(toldAnew(), u"Update it to 1.10.3"_s);
        // Whoever sits here is made an operator: they may act on, and the menu stays, but that is an admin's.
        isAdmin = false;
        core::Account operating;
        operating.id = u"u1"_s;
        operating.role = u"operator"_s;
        desk.actions.enter(operating);
        QVERIFY(!desk.view.menu().isEmpty());
        QCOMPARE(told(), QString());
        isAdmin = true;
        desk.actions.enter(operating);
        QCOMPARE(told(), u"Update it to 1.10.3"_s);
        // Where nobody says who is an admin, nobody is.
        desk.actions.useAdministers({});
        desk.view.open(u"kvm"_s);
        QVERIFY(!desk.view.menu().isEmpty());
        QCOMPARE(told(), QString());
    }

    // Where a hole is public is opened by a press and by nothing else, of the hole pressed, and only over https and
    // with no name in the address, whatever the server says.
    void whereAHoleIsPublicIsOpenedByAPressAlone()
    {
        const auto hole = [](const QString& source) {
            return QJsonObject{{u"id"_s, source},
                               {u"says"_s, u"One."_s},
                               {u"first"_s, u"Look first."_s},
                               {u"known_as"_s, QJsonArray{}},
                               {u"source"_s, source}};
        };
        Pretended pretended;
        pretended.kvmFirmware = QJsonObject{
            {u"update_to"_s, u"2.0"_s},
            {u"how"_s, u"Ask."_s},
            {u"holes"_s, QJsonArray{hole(u"https://example.com/a?b=c%20d"_s), hole(u"https://example.org/"_s),
                                    hole(u"http://example.com/"_s), hole(u"https://me@example.com/"_s),
                                    hole(u"file:///C:/Windows/notepad.exe"_s)}}};
        Desk desk(pretended);
        desk.actions.useAdministers([](const QString&) { return true; });
        QTRY_VERIFY(desk.isReady());
        desk.view.openFirmwareSource(0); // (of no menu)
        desk.view.open(u"kvm"_s);
        QCOMPARE(desk.view.menu().value(u"firmware"_s).toMap().value(u"holes"_s).toList().size(), 5);
        QVERIFY(desk.opened.isEmpty());
        desk.view.openFirmwareSource(1);
        desk.view.openFirmwareSource(0);
        QCOMPARE(desk.opened, (QList<QUrl>{QUrl(u"https://example.org/"_s), QUrl(u"https://example.com/a?b=c%20d"_s)}));
        desk.view.openFirmwareSource(5);
        desk.view.openFirmwareSource(-1);
        QVERIFY(desk.told.isEmpty());
        const QString none = u"error: NAS: no browser could be opened for what is known of its firmware."_s;
        for (const int other : {2, 3, 4}) {
            desk.view.openFirmwareSource(other);
        }
        QCOMPARE(desk.told, (QStringList{none, none, none}));
        QCOMPARE(desk.opened.size(), 2);
        desk.opens = false;
        desk.view.openFirmwareSource(0);
        QCOMPARE(desk.told.size(), 4);
        desk.view.close();
        desk.view.openFirmwareSource(0);
        QCOMPARE(desk.opened.size(), 3);
        QVERIFY(pretended.acted.isEmpty());
    }

    void whereNoBrowserOpensThatIsSaid()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.opens = false;
        desk.view.openConsole(u"kvm"_s);
        QCOMPARE(desk.told, QStringList{u"error: NAS: no browser could be opened for its console."_s});
        // And where the program was given no way to open one at all.
        desk.actions.openPagesWith({});
        desk.view.openConsole(u"kvm"_s);
        QCOMPARE(desk.told.size(), 2);
        QCOMPARE(desk.opened.size(), 1);
    }

    void aPassThatComesAfterTheWallWasLeftIsNotUsed()
    {
        Pretended pretended;
        const auto held = std::make_shared<std::atomic<bool>>(true);
        pretended.onConsole = [held] {
            Answered pass = Pretended::json({{u"url"_s, u"https://192.168.1.60/console?pass=one-use"_s}});
            pass.held = held;
            return pass;
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.openConsole(u"srv"_s);
        desk.actions.leave();
        QTRY_COMPARE(pretended.consoleAsked, 1);
        held->store(false);
        QTest::qWait(300);
        QVERIFY(desk.opened.isEmpty());
        QCOMPARE(pretended.consoleAsked, 1);
        // Whoever comes to the wall next finds the way in free.
        core::Account account;
        account.id = u"u2"_s;
        account.role = u"admin"_s;
        desk.actions.enter(account);
        pretended.onConsole = nullptr;
        desk.view.openConsole(u"srv"_s);
        QTRY_COMPARE(desk.opened.size(), 1);
    }

    void theQkvmsOwnPageIsOpenedInTheBrowser()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.actions.openThePage(QUrl(u"http://192.168.1.10:8787/"_s));
        QCOMPARE(desk.opened, QList<QUrl>{QUrl(u"http://192.168.1.10:8787/"_s)});
        QVERIFY(desk.told.isEmpty());
        // What is no web address is not handed to Windows.
        desk.actions.openThePage(QUrl(u"file:///C:/Windows/System32/calc.exe"_s));
        desk.actions.openThePage(QUrl());
        QCOMPARE(desk.opened.size(), 1);
        QCOMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(), u"error: No browser could be opened for the qKVM page."_s);
        // Nor is there a page where no browser opens.
        desk.opens = false;
        desk.actions.openThePage(QUrl(u"http://192.168.1.10:8787/"_s));
        QCOMPARE(desk.told.size(), 3);
    }

    void enlargeLeadsToTheMachineShownLarge()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        ui::WallTile card;
        card.key = u"kvm"_s;
        card.name = u"NAS"_s;
        desk.wall.machines()->setTiles({card});
        desk.view.open(u"kvm"_s);
        QVERIFY(desk.offers(u"enlarge"_s));
        desk.view.choose(u"enlarge"_s);
        QCOMPARE(desk.wall.enlarged(), u"kvm"_s);
        QVERIFY(desk.view.menu().isEmpty());
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
        // Opened from there, the menu has no way there.
        desk.view.open(u"kvm"_s);
        QVERIFY(!desk.offers(u"enlarge"_s));
        QVERIFY(desk.offers(u"keys:ShiftLeft"_s));
    }

    void fromTheLargeViewTheServerIsToldTheMachineIsWatched()
    {
        // As the page sends it (app.js, perform): an action from the machine's large view says `watching`, and a PC
        // with Intel AMT then opens a session before it switches on, to show the start. From the wall it says nothing.
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        ui::WallTile card;
        card.key = u"kvm"_s;
        card.name = u"NAS"_s;
        desk.wall.machines()->setTiles({card});
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        QTRY_COMPARE(pretended.acted.size(), 1);
        QVERIFY(!pretended.acted[0].contains(u"watching"_s));
        QTRY_VERIFY(!desk.view.busy());
        desk.view.close();
        desk.wall.enlarge(u"kvm"_s);
        QCOMPARE(desk.wall.enlarged(), u"kvm"_s);
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        QTRY_COMPARE(pretended.acted.size(), 2);
        QCOMPARE(pretended.acted[1], (QJsonObject{{u"machine"_s, u"kvm"_s},
                                                  {u"action"_s, u"keys"_s},
                                                  {u"keys"_s, u"ShiftLeft"_s},
                                                  {u"watching"_s, true},
                                                  {u"target"_s, pretended.markOf(u"kvm"_s)},
                                                  {u"input"_s, 0}}));
        // Of another machine than the one shown large: not watched.
        QTRY_VERIFY(!desk.view.busy());
        desk.view.close();
        desk.view.open(u"srv"_s);
        desk.view.choose(u"light:on"_s);
        QTRY_COMPARE(pretended.acted.size(), 3);
        QCOMPARE(pretended.acted[2][u"machine"_s].toString(), u"srv"_s);
        QVERIFY(!pretended.acted[2].contains(u"watching"_s));
    }

    void theVirtualMediaOpenInTheirBoxForWhoeverMayHaveThemAndGoWithThat()
    {
        // The menu's "Media..." opens the machine's media box (the page's mediaDialog), for whoever may have them by
        // the word of the windows' wall (useMedia: an admin of the machine's qKVM, in person); and the box goes the
        // moment whoever sits here may have them no longer, or the machine leaves the wall.
        Pretended pretended;
        pretended.capabilities = QStringList{u"keys"_s, u"text"_s, u"power"_s, u"ports"_s, u"media"_s};
        Desk desk(pretended, u"admin"_s, 50);
        core::ServerClient* media = &desk.client;
        desk.actions.useMedia([&](const QString&) { return media; });
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        QVERIFY(desk.offers(u"media"_s));
        desk.view.choose(u"media"_s);
        QVERIFY(desk.view.menu().isEmpty());
        ui::MediaView& box = *desk.view.media();
        QVERIFY(box.opened());
        QCOMPARE(box.title(), u"Virtual media of NAS"_s);
        QCOMPARE(box.key(), u"kvm"_s);
        QTRY_COMPARE(pretended.mediaAsked, 1);
        // The server lets go of whoever sits here as an admin: the box goes, and the row with it.
        media = nullptr;
        core::Account operating;
        operating.id = u"u1"_s;
        operating.name = u"anna"_s;
        operating.role = u"operator"_s;
        desk.actions.enter(operating);
        QVERIFY(!box.opened());
        desk.view.open(u"kvm"_s);
        QVERIFY(!desk.offers(u"media"_s));
        desk.view.close();
        // An admin once more: the box opens again, and goes with its machine when that leaves the wall.
        media = &desk.client;
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"media"_s);
        QVERIFY(box.opened());
        pretended.kvmIsThere = false;
        QTRY_VERIFY(!box.opened());
    }

    // The outside re-check of 0.2.1, n4.4: a mount is out and the box is closed; whoever sits here signs out before its
    // answer comes. What comes back is told to nobody, in the corner or anywhere, and what it held of the machine is
    // let go of with the sign-out.
    void aMountOutFromAClosedBoxAnsweringAfterTheSignOutIsToldToNobody()
    {
        Pretended pretended;
        pretended.capabilities = QStringList{u"keys"_s, u"text"_s, u"power"_s, u"ports"_s, u"media"_s};
        pretended.mediaImages = QJsonArray{QJsonObject{{u"id"_s, u"debian-13.iso"_s},
                                                       {u"name"_s, u"debian-13.iso"_s},
                                                       {u"size"_s, 700'000'000},
                                                       {u"partial"_s, false},
                                                       {u"sha256"_s, QJsonValue()}}};
        const auto answerHeld = std::make_shared<std::atomic<bool>>(true);
        pretended.onMediaChange = [answerHeld] {
            Answered bad{502, "<html>Bad Gateway</html>"};
            bad.held = answerHeld;
            return bad;
        };
        Desk desk(pretended, u"admin"_s, 50);
        desk.actions.useMedia([&](const QString&) { return &desk.client; });
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"media"_s);
        ui::MediaView& box = *desk.view.media();
        QVERIFY(box.opened());
        QTRY_VERIFY(box.canMount() || !box.images().isEmpty());
        box.pick(u"debian-13.iso"_s);
        box.mount();
        box.answer(true);
        QTRY_COMPARE(pretended.mediaChanged, 1);
        QVERIFY(box.hasSomethingOut());
        box.close();
        desk.actions.leave();
        QVERIFY(!box.hasSomethingOut());
        QVERIFY(desk.underWay.isEmpty());
        // The answer comes now, after the sign-out, and is waited for until it was handed to what asked (t4.3).
        answerHeld->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(desk.client.mountsAnswered, 1, 20'000);
        for (const QString& one : std::as_const(desk.told)) {
            QVERIFY2(!one.contains(u"debian-13.iso"_s) && !one.contains(u"No answer"_s), qPrintable(one));
        }
    }

    void leavingOneSourceKeepsWhatAnotherSourcesBoxSentOut_data()
    {
        QTest::addColumn<bool>("sendersLeavesToo"); // else only the box's source is left, and the notice stays
        QTest::addColumn<QString>("reopenedFor");   // the machine the box is opened for at the first source
        QTest::newRow("the box's source alone") << false << u"kvm"_s;
        QTest::newRow("the box's source, and then the one that sent the mount") << true << u"kvm"_s;
        QTest::newRow("the box's source alone, the box opened for another machine") << false << u"n1"_s;
        QTest::newRow("both, the box opened for another machine") << true << u"n1"_s;
    }

    // The second re-check of the outside review of 0.2.1, r4.6: a mount is out at one source from a box that was closed
    // since, and the box is opened at another source; leaving that other source takes neither the notice nor the hold
    // of the mount that is out at the first (before: it did, and the mount went on unseen). The first's own leaving
    // takes them. The third re-check, t4.3: the mount's answer is held at the server and let come after each leaving,
    // and waited for until it was handed on; where the box's source alone was left it is told once, and where the
    // sender was left too, to nobody. The fourth re-check, u4.4: it is told under the name of the machine it was
    // asked for ("NAS"), also where the box was opened since for another machine ("Node 1"), and the test says so
    // (before: any notice that named the image passed).
    void leavingOneSourceKeepsWhatAnotherSourcesBoxSentOut()
    {
        QFETCH(bool, sendersLeavesToo);
        QFETCH(QString, reopenedFor);
        Pretended first;
        Pretended second;
        first.more = 1;
        first.nodeCapabilities = QStringList{u"keys"_s, u"text"_s, u"power"_s, u"ports"_s, u"media"_s};
        for (Pretended* one : {&first, &second}) {
            one->capabilities = QStringList{u"keys"_s, u"text"_s, u"power"_s, u"ports"_s, u"media"_s};
            one->mediaImages = QJsonArray{QJsonObject{{u"id"_s, u"debian-13.iso"_s},
                                                      {u"name"_s, u"debian-13.iso"_s},
                                                      {u"size"_s, 700'000'000},
                                                      {u"partial"_s, false},
                                                      {u"sha256"_s, QJsonValue()}}};
        }
        const auto answerHeld = std::make_shared<std::atomic<bool>>(true);
        second.onMediaChange = [answerHeld] {
            Answered bad{502, "<html>Bad Gateway</html>"};
            bad.held = answerHeld;
            return bad;
        };
        TwoDesk desk(first, second);
        // (The KVM is at the second source.)
        desk.routed.sources.insert(u"kvm"_s, u"two"_s);
        desk.actions.useMedia(
            [&desk](const QString& source) { return source == u"two"_s ? &desk.twoClient : &desk.oneClient; });
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        QTRY_VERIFY(desk.offers(u"media"_s));
        desk.view.choose(u"media"_s);
        ui::MediaView& box = *desk.view.media();
        QVERIFY(box.opened());
        QTRY_VERIFY(!box.images().isEmpty());
        box.pick(u"debian-13.iso"_s);
        box.mount();
        box.answer(true);
        QTRY_COMPARE(second.mediaChanged, 1);
        QVERIFY(box.hasSomethingOut());
        QCOMPARE(box.outOf(), u"two"_s);
        box.close();
        // The same machine's tile is at the first source now (the wall is merged anew), and its box is opened there.
        desk.routed.sources.insert(u"kvm"_s, u"one"_s);
        desk.view.open(reopenedFor);
        QTRY_VERIFY(desk.offers(u"media"_s));
        desk.view.choose(u"media"_s);
        QVERIFY(box.opened());
        QCOMPARE(box.source(), u"one"_s);
        // Leaving the first: its box goes, and what the second's sent stays out, with its hold.
        desk.actions.enter(u"one"_s, false);
        QVERIFY(!box.opened());
        QVERIFY(box.hasSomethingOut());
        QCOMPARE(box.outOf(), u"two"_s);
        QVERIFY(!desk.underWay.isEmpty());
        if (sendersLeavesToo) {
            // Leaving the second: what it sent is nobody's, and its hold is given back.
            desk.actions.enter(u"two"_s, false);
            QVERIFY(!box.hasSomethingOut());
            QVERIFY(desk.underWay.isEmpty());
        }
        // The answer comes, and what asked is handed it.
        answerHeld->store(false);
        QTRY_COMPARE_WITH_TIMEOUT(desk.twoClient.mountsAnswered, 1, 20'000);
        const auto aboutIt = [](const QString& one) { return one.contains(u"debian-13.iso"_s); };
        const auto noticesOfIt = [&desk, aboutIt] {
            return static_cast<int>(std::ranges::count_if(desk.told, aboutIt));
        };
        if (sendersLeavesToo) {
            QCOMPARE(noticesOfIt(), 0);
            QVERIFY(desk.underWay.isEmpty());
        } else {
            // (Told once, under the name it was asked for, and its hold given back with it.)
            QTRY_COMPARE_WITH_TIMEOUT(noticesOfIt(), 1, 10'000);
            const auto notice = std::ranges::find_if(desk.told, aboutIt);
            QVERIFY(notice != desk.told.end());
            QVERIFY2(notice->startsWith(u"error: NAS: "_s) && !notice->contains(u"Node 1"_s), qPrintable(*notice));
            QVERIFY(desk.underWay.isEmpty());
            QVERIFY(!box.hasSomethingOut());
        }
    }

    void theMediaBoxGoesWhereItsMachineIsSaidToBeElsewhereNow()
    {
        // The wave-1 review, finding 7, through a server: the box was opened for the machine where the wall said it
        // is; the server says it is elsewhere now (its address edited there). The box goes, and that is said, before
        // anything of it can go to whatever is there now (the server holds to the name alone).
        Pretended pretended;
        pretended.capabilities = QStringList{u"keys"_s, u"text"_s, u"power"_s, u"ports"_s, u"media"_s};
        Desk desk(pretended, u"admin"_s, 50);
        core::ServerClient* media = &desk.client;
        desk.actions.useMedia([&](const QString&) { return media; });
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"media"_s);
        ui::MediaView& box = *desk.view.media();
        QVERIFY(box.opened());
        // Its name or another field: the box stays.
        QTest::qWait(300);
        QVERIFY(box.opened());
        pretended.kvmHost = u"192.168.1.23"_s;
        // (As the server's live line tells a wall edited there: it is asked anew.)
        desk.feed.askAnew();
        QTRY_VERIFY(!box.opened());
        QVERIFY2(std::ranges::any_of(desk.told,
                                     [](const QString& one) {
                                         return one.contains(u"NAS: its media box was closed: it is at another "
                                                             u"address now. Open it again from its menu."_s);
                                     }),
                 qPrintable(desk.told.join(u" | "_s)));
        // Opened again, it is of the machine where it is now, and stays.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"media"_s);
        QVERIFY(box.opened());
        QTest::qWait(300);
        QVERIFY(box.opened());
    }

    void theBiosSetupIsAskedFirstOpensTheLargeViewAndMayBeSetWithoutAnAnswer()
    {
        Pretended pretended;
        pretended.serverCapabilities =
            QStringList{u"power"_s, u"reset"_s, u"power_state"_s, u"locator"_s, u"bios_setup"_s};
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        ui::WallTile kvm;
        kvm.key = u"kvm"_s;
        kvm.name = u"NAS"_s;
        ui::WallTile srv;
        srv.key = u"srv"_s;
        srv.name = u"Rack server"_s;
        desk.wall.machines()->setTiles({kvm, srv});
        desk.view.open(u"srv"_s);
        QVERIFY(desk.offers(u"power:bios_setup"_s));
        desk.view.choose(u"power:bios_setup"_s);
        // Asked first, in the page's words: it runs, so it restarts.
        const QVariantMap question = desk.view.question();
        QCOMPARE(question.value(u"title"_s).toString(), u"Start into BIOS setup"_s);
        QCOMPARE(question.value(u"text"_s).toString(),
                 u"Rack server will restart now and start straight into its BIOS setup screen, once. Any unsaved work "
                 "on it is lost. Its large view opens so you can watch the setup."_s);
        QCOMPARE(question.value(u"yes"_s).toString(), u"Restart into setup"_s);
        QVERIFY(question.value(u"danger"_s).toBool());
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
        QCOMPARE(desk.wall.enlarged(), QString());
        // Yes: once its power was read anew (the review of the 0.2.1 round, L1), its large view opens, the menu goes,
        // and the server is told it is watched.
        desk.view.answer(true);
        QTRY_COMPARE(desk.wall.enlarged(), u"srv"_s);
        QVERIFY(desk.view.menu().isEmpty());
        QTRY_COMPARE(pretended.acted.size(), 1);
        QCOMPARE(pretended.acted[0], (QJsonObject{{u"machine"_s, u"srv"_s},
                                                  {u"action"_s, u"bios_setup"_s},
                                                  {u"watching"_s, true},
                                                  {u"target"_s, pretended.markOf(u"srv"_s)}}));
        QTRY_COMPARE(desk.told.constLast(), u"ok: Rack server: starting into BIOS setup"_s);

        // No answer of the server's: it may have been done, and the setup boot may be set.
        pretended.onAction = [](const QJsonObject&) {
            Answered none;
            none.hangUp = true;
            return none;
        };
        desk.view.open(u"srv"_s);
        desk.view.choose(u"power:bios_setup"_s);
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 2);
        QTRY_COMPARE(desk.told.constLast(),
                     u"error: Rack server: no answer to \"Start into BIOS setup\". It may have been done, and its "
                     "setup boot may be set for the next boot: look at the machine before sending it again (an admin "
                     "finds how it ended in the activity log)."_s);
        // The server's `504 timeout`: its own words, which say whether the setup boot is left set.
        pretended.onAction = [](const QJsonObject&) {
            return Answered{504, QByteArray("{\"code\": \"timeout\", \"message\": \"Nothing was restarted, and the "
                                            "BIOS setup boot override may be set: the tile was changed meanwhile.\"}")};
        };
        desk.view.open(u"srv"_s);
        desk.view.choose(u"power:bios_setup"_s);
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 3);
        QTRY_COMPARE(desk.told.constLast(), u"error: Rack server: Nothing was restarted, and the BIOS setup boot "
                                            "override may be set: the tile was changed meanwhile."_s);
        QTest::qWait(300);
        QCOMPARE(pretended.acted.size(), 3);
    }

    // The outside review of 0.2.1, 4.1: "Switch on into setup" never restarts a machine that came on while its question
    // stood (another operator, a schedule), nor does "Restart into setup" switch on one that went off. What is sent is
    // held to the power the question was asked in: where the wall says another by the Yes, or none (not known: never
    // taken for off), nothing is sent, no large view opens, and the corner says why. Asked again, the question is of
    // the power now. Where the power is as it was asked, it goes as ever (the server is sent nothing of it: it takes no
    // such word).
    void aStartIntoSetupGoesOnlyWhereThePowerIsAsItWasAsked()
    {
        Pretended pretended;
        pretended.serverCapabilities =
            QStringList{u"power"_s, u"reset"_s, u"power_state"_s, u"locator"_s, u"bios_setup"_s};
        pretended.serverIsOn = false;
        Desk desk(pretended, u"operator"_s, 50);
        QTRY_VERIFY(desk.isReady());
        ui::WallTile srv;
        srv.key = u"srv"_s;
        srv.name = u"Rack server"_s;
        desk.wall.machines()->setTiles({srv});
        const auto power = [&desk] {
            const core::Status said = desk.feed.status().value(u"srv"_s);
            return said.powerIsKnown ? said.power : std::nullopt;
        };
        const auto ask = [&desk](const QString& yes) {
            desk.view.open(u"srv"_s);
            QVERIFY(desk.offers(u"power:bios_setup"_s));
            desk.view.choose(u"power:bios_setup"_s);
            QCOMPARE(desk.view.question().value(u"yes"_s).toString(), yes);
        };
        // Off as it is asked; on by the Yes.
        ask(u"Switch on into setup"_s);
        pretended.serverIsOn = true;
        QTRY_COMPARE(power(), std::optional<bool>(true));
        QVERIFY(!desk.view.question().isEmpty());
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.value(desk.told.size() - 1),
                     u"error: Rack server: it is on now, and it was off when you were asked to switch it on into its "
                     "BIOS setup. Nothing was sent: ask again."_s);
        QCOMPARE(desk.wall.enlarged(), QString());
        QVERIFY(!desk.view.busy());
        // On as it is asked again (a restart now); off by the Yes.
        ask(u"Restart into setup"_s);
        pretended.serverIsOn = false;
        QTRY_COMPARE(power(), std::optional<bool>(false));
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.constLast(),
                     u"error: Rack server: it is off now, and it was on when you were asked to restart it into its "
                     "BIOS setup. Nothing was sent: ask again."_s);
        // Off as it is asked; its power not known by the Yes.
        ask(u"Switch on into setup"_s);
        pretended.serverPowerSaid = false;
        QTRY_COMPARE(power(), std::optional<bool>());
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.constLast(),
                     u"error: Rack server: its power is not known now, and it was off when you were asked to switch "
                     "it on into its BIOS setup. Nothing was sent: ask again."_s);
        QTest::qWait(300);
        QVERIFY(pretended.acted.isEmpty());
        QCOMPARE(desk.wall.enlarged(), QString());
        // On as it is asked (a restart); its power not known by the Yes: not taken for on either (the outside review of
        // 0.2.1, 4.1: a question is only offered where the power is known, so none that is not known matches it).
        pretended.serverIsOn = true;
        pretended.serverPowerSaid = true;
        QTRY_COMPARE(power(), std::optional<bool>(true));
        ask(u"Restart into setup"_s);
        pretended.serverPowerSaid = false;
        QTRY_COMPARE(power(), std::optional<bool>());
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.constLast(),
                     u"error: Rack server: its power is not known now, and it was on when you were asked to restart "
                     "it into its BIOS setup. Nothing was sent: ask again."_s);
        QTest::qWait(300);
        QVERIFY(pretended.acted.isEmpty());
        QCOMPARE(desk.wall.enlarged(), QString());
        QVERIFY(!desk.view.busy());
        // As it was asked: it goes.
        pretended.serverIsOn = false;
        pretended.serverPowerSaid = true;
        QTRY_COMPARE(power(), std::optional<bool>(false));
        ask(u"Switch on into setup"_s);
        desk.view.answer(true);
        QTRY_COMPARE(pretended.acted.size(), 1);
        QCOMPARE(pretended.acted[0], (QJsonObject{{u"machine"_s, u"srv"_s},
                                                  {u"action"_s, u"bios_setup"_s},
                                                  {u"watching"_s, true},
                                                  {u"target"_s, pretended.markOf(u"srv"_s)}}));
        QCOMPARE(desk.wall.enlarged(), u"srv"_s);
    }

    // The outside re-check of 0.2.1, n4.3: a start into setup whose server's power is read anew on the Yes, while the
    // tile is pointed at another machine and the wall says so. The reply of that reading opens nothing: no large view
    // of whatever is at the tile, nothing sent, and the corner says it is not where it was.
    void aStartIntoSetupWhoseTileIsPointedElsewhereWhileItsPowerIsReadAnewOpensNoLargeView()
    {
        Pretended pretended;
        pretended.serverCapabilities =
            QStringList{u"power"_s, u"reset"_s, u"power_state"_s, u"locator"_s, u"bios_setup"_s};
        pretended.serverIsOn = false;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        ui::WallTile srv;
        srv.key = u"srv"_s;
        srv.name = u"Rack server"_s;
        desk.wall.machines()->setTiles({srv});
        desk.view.open(u"srv"_s);
        QVERIFY(desk.offers(u"power:bios_setup"_s));
        desk.view.choose(u"power:bios_setup"_s);
        QCOMPARE(desk.view.question().value(u"yes"_s).toString(), u"Switch on into setup"_s);
        const auto held = std::make_shared<std::atomic<bool>>(true);
        pretended.statusHeld = held;
        const int asked = pretended.statusAsked;
        desk.view.answer(true);
        QTRY_COMPARE(pretended.statusAsked, asked + 1);
        // Its tile is pointed at another machine, which the wall names once it is fetched again; the reading is still
        // on its way.
        pretended.marks.insert(u"srv"_s, u"fedcba9876543210fedcba9876543211"_s);
        desk.feed.askAnew();
        QTRY_COMPARE(desk.feed.machines().value(1).target, pretended.markOf(u"srv"_s));
        held->store(false);
        const QString said = u"error: Rack server: "_s + QString::fromLatin1(core::notWhereItWasSaid);
        QTRY_VERIFY2(desk.told.contains(said), qPrintable(desk.told.join(u" | "_s)));
        QCOMPARE(desk.wall.enlarged(), QString());
        QTest::qWait(300);
        QVERIFY(pretended.acted.isEmpty());
        QCOMPARE(desk.wall.enlarged(), QString());
        QVERIFY(!desk.view.busy());
    }

    // The review of the 0.2.1 round, L1: on a server's wall, what the wall last heard of the power may be seconds old
    // by the Yes, and the server decides by its own read. So on the Yes the machine's status is asked anew of the
    // server, and the start goes only where the power it says now is as the question was asked in: switched on in that
    // while, nothing is sent, as on this PC's own wall; that asking unanswered, nothing is sent either, and that is
    // said.
    void aStartIntoSetupOnAServersWallAsksItsPowerAnewOnTheYes()
    {
        Pretended pretended;
        pretended.serverCapabilities =
            QStringList{u"power"_s, u"reset"_s, u"power_state"_s, u"locator"_s, u"bios_setup"_s};
        pretended.serverIsOn = false;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        ui::WallTile srv;
        srv.key = u"srv"_s;
        srv.name = u"Rack server"_s;
        desk.wall.machines()->setTiles({srv});
        const auto ask = [&desk] {
            desk.view.open(u"srv"_s);
            QVERIFY(desk.offers(u"power:bios_setup"_s));
            desk.view.choose(u"power:bios_setup"_s);
            QCOMPARE(desk.view.question().value(u"yes"_s).toString(), u"Switch on into setup"_s);
        };
        // Switched on while the question stood; the wall's own next look is a minute away.
        ask();
        pretended.serverIsOn = true;
        const int asked = pretended.statusAsked;
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.value(desk.told.size() - 1),
                     u"error: Rack server: it is on now, and it was off when you were asked to switch it on into its "
                     "BIOS setup. Nothing was sent: ask again."_s);
        QCOMPARE(pretended.statusAsked, asked + 1);
        QCOMPARE(desk.wall.enlarged(), QString());
        QVERIFY(!desk.view.busy());
        // Off again as the wall last heard; its status asked anew in vain by the Yes.
        pretended.serverIsOn = false;
        ask();
        pretended.statusDrops = true;
        desk.view.answer(true);
        QTRY_VERIFY(desk.told.constLast().startsWith(
            u"error: Rack server: its power could not be read anew, and nothing was sent: ask again."_s));
        QTest::qWait(300);
        QVERIFY(pretended.acted.isEmpty());
        QCOMPARE(desk.wall.enlarged(), QString());
        QVERIFY(!desk.view.busy());
    }

    // The outside review of 0.2.1, 4.12: that something may still be down on a machine is kept for it once its view was
    // left; keys from its menu and in a run are not sent to it until keyboard and mouse were taken anew there.
    void keysWaitWhereSomethingMayStillBeDownOnAMachineLeftSince()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        HeldLive live;
        ui::ControlView view;
        ui::KeysByHand keys;
        ui::MachineControl control(view, keys);
        desk.actions.useControl(control);
        control.setAllowed(true);
        control.setInFront(true);
        control.have(&live, u"kvm"_s);
        emit live.leftDown();
        control.have(nullptr, {});
        QVERIFY(control.mayBeDownOn(u"kvm"_s));
        const QString said = u"Something that was pressed may still be down on this machine; nothing was sent. Take "
                             u"keyboard and mouse again, and press and let go of it."_s;
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        QTRY_COMPARE(desk.told.constLast(), u"error: NAS: "_s + said);
        QTRY_VERIFY(!desk.view.busy());
        desk.view.close();
        desk.pick({u"kvm"_s, u"srv"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, -1, false);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: bad: "_s + said, u"Rack server: ok: Shift sent"_s}));
        QCOMPARE(pretended.acted.size(), 1);
        QCOMPARE(pretended.acted[0][u"machine"_s].toString(), u"srv"_s);
        // Taken anew there: they go again.
        control.have(&live, u"kvm"_s);
        control.take();
        live.answer(true);
        QVERIFY(control.isOn());
        QVERIFY(!control.mayBeDownOn(u"kvm"_s));
    }

    void aRestartClosesTheMenu()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        const QSignalSpy restarted(&desk.actions, &ui::MachineActions::restarted);
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"reboot"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Reboot NAS?"_s);
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(), u"ok: NAS: rebooting"_s);
        QVERIFY(desk.view.menu().isEmpty());
        // And whoever draws the wall is told which machine will be away for a while.
        QCOMPARE(restarted.count(), 1);
        QCOMPARE(restarted[0][0].toString(), u"kvm"_s);
    }

    void afterSomethingWasDoneTheMachinesAreLookedAtAgain()
    {
        // (The desk looks at its machines once a minute by itself.)
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        const int before = pretended.statusAsked;
        desk.view.showPort(u"kvm"_s, 1);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(pretended.statusAsked, before);
        // About a second after.
        QTRY_COMPARE_WITH_TIMEOUT(pretended.statusAsked, before + 1, 3000);
    }

    void leavingTheWallDropsWhatWasOpenAndWhatIsStillOut()
    {
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) { return late(300); };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.showPort(u"srv"_s, 0);
        QCOMPARE(desk.view.notices()->count(), 1);
        desk.view.open(u"srv"_s);
        desk.view.choose(u"power:power_off"_s);
        QVERIFY(!desk.view.question().isEmpty());

        desk.actions.leave();
        QVERIFY(!desk.view.allowed());
        QVERIFY(desk.view.menu().isEmpty());
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        QCOMPARE(desk.view.notices()->count(), 0);
        // The answer to what was out comes, and is nobody's: nothing is told of it.
        QTest::qWait(600);
        QCOMPARE(desk.told, QStringList{u"working: NAS: Wake screen…"_s});
        // Nothing is opened or sent for nobody.
        desk.view.open(u"kvm"_s);
        desk.view.answer(true);
        QVERIFY(desk.view.menu().isEmpty());
        QCOMPARE(pretended.acted.size(), 1);

        // Somebody is at the wall again: the machine that was acted on is free.
        core::Account account;
        account.id = u"u2"_s;
        account.role = u"admin"_s;
        desk.actions.enter(account);
        desk.view.showPort(u"kvm"_s, 1);
        QTRY_COMPARE(pretended.acted.size(), 2);
    }

    // --- several machines ---------------------------------------------------------------------------

    void thePickedMachinesHaveOneMenuBetweenThem()
    {
        Pretended pretended;
        pretended.more = 1;
        Desk desk(pretended, u"operator"_s, 50);
        QTRY_VERIFY(desk.isReady());
        // None is picked: no menu.
        desk.pick({});
        desk.view.openPicked();
        QVERIFY(desk.view.menu().isEmpty());
        // One alone has its own menu, with all that is its own.
        desk.pick({u"kvm"_s});
        desk.view.openPicked();
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"NAS"_s);
        QVERIFY(desk.offers(u"port:1"_s));
        QTRY_COMPARE(pretended.wakeAsked, 1);
        // (Until the server's answer is here: what it has saved is known from then on.)
        QTRY_VERIFY(desk.offers(u"saved:a1"_s));
        QCOMPARE(pretended.savedAsked, 1);

        // Several: one menu, of what any of them can do, with the actions saved on the server.
        desk.pick({u"kvm"_s, u"srv"_s, u"n1"_s});
        desk.view.openPicked();
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"3 KVMs selected"_s);
        QVERIFY(desk.offers(u"keys:ShiftLeft"_s));
        QVERIFY(desk.offers(u"power:power_off"_s));
        QVERIFY(desk.offers(u"power:atx_power"_s));
        QVERIFY(desk.offers(u"light:on"_s));
        QVERIFY(desk.offers(u"saved:a1"_s));
        QVERIFY(!desk.offers(u"port:1"_s));
        QVERIFY(!desk.offers(u"enlarge"_s));
        QVERIFY(!desk.offers(u"console"_s));
        QTRY_COMPARE(pretended.savedAsked, 2);
        // Nobody is asked whom they can wake.
        QTest::qWait(150);
        QCOMPARE(pretended.wakeAsked, 1);
        QVERIFY(!desk.offers(u"wake:00:11:22:aa:bb:cc"_s));

        // It is the menu of those that are there. One leaves the wall: of two, and without the
        // button only that one had.
        pretended.kvmIsThere = false;
        QTRY_COMPARE(desk.view.menu().value(u"title"_s).toString(), u"2 KVMs selected"_s);
        QVERIFY(!desk.offers(u"power:atx_power"_s));
        QVERIFY(desk.offers(u"power:power_off"_s));
        // Another leaves: one is not several, and the menu goes.
        pretended.more = 0;
        QTRY_VERIFY(desk.view.menu().isEmpty());
        desk.view.choose(u"keys:ShiftLeft"_s);
        QVERIFY(desk.view.question().isEmpty());

        // Whoever may only look has no menu of several either, and asks the server nothing for one.
        Pretended other;
        Desk viewer(other, u"viewer"_s);
        QTRY_VERIFY(viewer.isReady());
        viewer.pick({u"kvm"_s, u"srv"_s});
        viewer.view.openPicked();
        QTest::qWait(150);
        QVERIFY(viewer.view.menu().isEmpty());
        QCOMPARE(other.savedAsked, 0);
    }

    // A question about several names each with the colour its card has: one that needs a two-factor code did not fail,
    // and has the colour of one that waits for a person, not the red of its state, which is a refused login's (the
    // merged review of 0.6.0, c-6).
    void aQuestionAboutSeveralColoursOneThatNeedsACodeAsItsCardIs()
    {
        Pretended pretended;
        pretended.kvmNeedsACode = true;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        QTRY_COMPARE(desk.feed.status().value(u"kvm"_s).errorCode, u"code_needed"_s);
        desk.pick({u"kvm"_s, u"srv"_s});
        desk.view.openPicked();
        desk.view.choose(u"power:jiggler_on"_s);
        const QVariantList listed = desk.view.question().value(u"targets"_s).toList();
        QCOMPARE(listed.size(), 2);
        QCOMPARE(listed[0].toMap().value(u"label"_s).toString(), u"Needs a code"_s);
        QCOMPARE(listed[0].toMap().value(u"tone"_s).toString(), u"busy"_s);
        QCOMPARE(listed[1].toMap().value(u"tone"_s).toString(), u"online"_s);
    }

    void whatIsDoneToSeveralIsAskedAboutFirstAndThenShownAsItGoes()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"srv"_s});
        desk.view.openPicked();
        // Even a key, which goes to one machine without a question.
        desk.view.choose(u"keys:ShiftLeft"_s);
        const QVariantMap question = desk.view.question();
        QCOMPARE(question.value(u"title"_s).toString(), u"Wake screen"_s);
        QCOMPARE(question.value(u"text"_s).toString(), u"Wake screen on 2 KVMs?"_s);
        QCOMPARE(question.value(u"yes"_s).toString(), u"Run on 2 KVMs"_s);
        QCOMPARE(question.value(u"danger"_s).toBool(), false);
        QCOMPARE(question.value(u"tick"_s).toString(), QString());
        QCOMPARE(question.value(u"paces"_s).toList().size(), 5);
        // The machines it is about, each with how it is, in the wall's order (and the port the key goes to).
        QCOMPARE(question.value(u"targets"_s).toList(), (QVariantList{QVariantMap{{u"name"_s, u"NAS, port 1"_s},
                                                                                  {u"host"_s, u"192.168.1.22"_s},
                                                                                  {u"tone"_s, u"online"_s},
                                                                                  {u"label"_s, u"Online"_s}},
                                                                      QVariantMap{{u"name"_s, u"Rack server"_s},
                                                                                  {u"host"_s, u"192.168.1.60"_s},
                                                                                  {u"tone"_s, u"online"_s},
                                                                                  {u"label"_s, u"Online"_s}}}));
        // Nothing is sent, and the menu holds still behind the question.
        QVERIFY(desk.view.busy());
        QVERIFY(desk.view.run().isEmpty());
        QVERIFY(pretended.acted.isEmpty());

        // No: nothing is sent, and the menu is there again.
        desk.view.answer(false);
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"2 KVMs selected"_s);
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
        QVERIFY(desk.view.run().isEmpty());

        // Yes: the menu goes, and how it goes is shown in its place.
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, -1, false);
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(desk.view.menu().isEmpty());
        QVERIFY(!desk.view.busy());
        QCOMPARE(desk.run(u"title"_s), u"Wake screen · 2 KVMs"_s);
        QCOMPARE(desk.view.run().value(u"running"_s).toBool(), true);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.run(u"summary"_s), u"Done on all 2 KVMs."_s);
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: ok: Shift sent"_s, u"Rack server: ok: Shift sent"_s}));
        QCOMPARE(desk.run(u"again"_s), QString());
        // To each of them what goes to one, and with it what ties the two together in the server's
        // log: letters, figures and a dash, as the server takes it.
        QCOMPARE(pretended.acted.size(), 2);
        QCOMPARE(machinesOf(pretended.acted), (QSet<QString>{u"kvm"_s, u"srv"_s}));
        const QString batch = pretended.acted[0][u"batch"_s].toString();
        QVERIFY2(QRegularExpression(u"^[0-9a-z]{6,12}-[0-9a-z]{1,5}$"_s).match(batch).hasMatch(), qPrintable(batch));
        for (const QJsonObject& action : std::as_const(pretended.acted)) {
            QCOMPARE(action[u"action"_s].toString(), u"keys"_s);
            QCOMPARE(action[u"keys"_s].toString(), u"ShiftLeft"_s);
            QCOMPARE(action[u"batch"_s].toString(), batch);
        }
        // What its own box shows is not told in the corner as well.
        QVERIFY(desk.told.isEmpty());

        // Closed, it is gone; and the next run is another one in the log.
        desk.view.closeRun();
        QVERIFY(desk.view.run().isEmpty());
        QVERIFY(desk.told.isEmpty());
        desk.view.openPicked();
        desk.view.choose(u"keys:Enter"_s);
        desk.view.answerWith(true, -1, false);
        QTRY_COMPARE(pretended.acted.size(), 4);
        QVERIFY(pretended.acted[3][u"batch"_s].toString() != batch);
        QCOMPARE(pretended.acted[3][u"batch"_s].toString(), pretended.acted[2][u"batch"_s].toString());
    }

    void whatCanLoseWorkOnSeveralTakesATickAsWellAsAYes()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"srv"_s});
        desk.view.openPicked();
        desk.view.choose(u"power:atx_power_long"_s);
        QCOMPARE(desk.view.question().value(u"tick"_s).toString(), u"Yes, do this on all 2 machines"_s);
        QCOMPARE(desk.view.question().value(u"danger"_s).toBool(), true);
        // A yes without the tick is no yes, whatever a screen lets through.
        desk.view.answerWith(true, -1, false);
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());
        QVERIFY(desk.view.run().isEmpty());
        // Neither is the yes a question about one machine is answered with.
        desk.view.choose(u"power:atx_power_long"_s);
        desk.view.answer(true);
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());

        // A short press is no danger, and shuts a running system down all the same: a tick.
        desk.view.choose(u"power:atx_power"_s);
        QCOMPARE(desk.view.question().value(u"tick"_s).toString(), u"Yes, do this on all 2 machines"_s);
        QCOMPARE(desk.view.question().value(u"danger"_s).toBool(), false);
        desk.view.answerWith(true, -1, false);
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());

        // What is marked as a danger takes one whatever it is: keys that close a window.
        desk.view.choose(u"keys:AltLeft,F4"_s);
        QCOMPARE(desk.view.question().value(u"tick"_s).toString(), u"Yes, do this on all 2 machines"_s);
        desk.view.answerWith(true, -1, false);
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());

        // With the tick it is done.
        desk.view.choose(u"power:atx_power_long"_s);
        desk.view.answerWith(true, -1, true);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.run(u"summary"_s), u"Done on all 2 KVMs."_s);
        QCOMPARE(pretended.acted.size(), 2);
        QCOMPARE(machinesOf(pretended.acted), (QSet<QString>{u"kvm"_s, u"srv"_s}));
        QCOMPARE(pretended.acted[0][u"action"_s].toString(), u"atx_power_long"_s);
        QCOMPARE(pretended.acted[1][u"action"_s].toString(), u"atx_power_long"_s);
    }

    void aRunGoesAFewAtATimeOrOneAfterTheOther()
    {
        Pretended pretended;
        pretended.more = 2;
        pretended.onAction = [](const QJsonObject&) { return late(600); };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"n1"_s, u"n2"_s});
        // A few at a time: all three are out together.
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, -1, false);
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: : Sending…"_s, u"Node 1: : Sending…"_s, u"Node 2: : Sending…"_s}));
        QTRY_COMPARE(pretended.acted.size(), 3);
        QVERIFY(!desk.runIsOver());
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.run(u"summary"_s), u"Done on all 3 KVMs."_s);
        desk.view.closeRun();

        // One after the other: the second goes when the first was answered, and not before.
        pretended.acted.clear();
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, 0, false);
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: : Sending…"_s, u"Node 1: : Waiting…"_s, u"Node 2: : Waiting…"_s}));
        QTRY_COMPARE(pretended.acted.size(), 1);
        QTest::qWait(300);
        QCOMPARE(pretended.acted.size(), 1);
        QTRY_COMPARE(pretended.acted.size(), 2);
        QCOMPARE(desk.run(u"summary"_s), u"1 of 3 done…"_s);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.run(u"summary"_s), u"Done on all 3 KVMs."_s);
        // In the order they were shown in.
        QCOMPARE(pretended.acted[0][u"machine"_s].toString(), u"kvm"_s);
        QCOMPARE(pretended.acted[1][u"machine"_s].toString(), u"n1"_s);
        QCOMPARE(pretended.acted[2][u"machine"_s].toString(), u"n2"_s);
        desk.view.closeRun();

        // With a pause between them: said, and kept.
        pretended.onAction = nullptr;
        pretended.acted.clear();
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, 30, false);
        QTRY_COMPARE(desk.run(u"summary"_s), u"1 of 3 done… Next in 30 s."_s);
        QTest::qWait(300);
        QCOMPARE(pretended.acted.size(), 1);
        // Stopped: what was not sent is not sent, and is offered again.
        desk.view.stopRun();
        QVERIFY(desk.runIsOver());
        QCOMPARE(desk.run(u"summary"_s), u"1 succeeded, 2 not sent."_s);
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: ok: Shift sent"_s, u"Node 1: skipped: Not sent"_s,
                                              u"Node 2: skipped: Not sent"_s}));
        QCOMPARE(desk.run(u"again"_s), u"Send the rest"_s);
        // Sent once more they go as the run went: one, and a pause. In the log they are of the same run.
        desk.view.retryRun();
        QTRY_COMPARE(desk.run(u"summary"_s), u"1 of 2 done… Next in 30 s."_s);
        QCOMPARE(pretended.acted.size(), 2);
        QCOMPARE(pretended.acted[1][u"machine"_s].toString(), u"n1"_s);
        QCOMPARE(pretended.acted[1][u"batch"_s].toString(), pretended.acted[0][u"batch"_s].toString());
        // Its box closed in the pause: that was all, and how it ended is said in the corner.
        QVERIFY(desk.told.isEmpty());
        desk.view.closeRun();
        QVERIFY(desk.view.run().isEmpty());
        QCOMPARE(desk.told, QStringList{u"error: Wake screen: 1 succeeded, 1 not sent."_s});
        QTest::qWait(200);
        QCOMPARE(pretended.acted.size(), 2);

        // A pause nobody would wait for is cut to an hour.
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, 1'000'000, false);
        QTRY_COMPARE(desk.run(u"summary"_s), u"1 of 3 done… Next in 3600 s."_s);
        desk.view.closeRun();
    }

    void aRunWhoseBoxIsClosedSendsNothingMoreAndSaysInTheCornerHowItEnded()
    {
        Pretended pretended;
        pretended.more = 1;
        pretended.onAction = [](const QJsonObject&) { return late(400); };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"srv"_s, u"n1"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, 0, false);
        QTRY_COMPARE(pretended.acted.size(), 1);
        // Closed while the first is on its way: the box is gone at once.
        desk.view.closeRun();
        QVERIFY(desk.view.run().isEmpty());
        QVERIFY(desk.told.isEmpty());

        // While that answer is out, nothing else is begun on several machines: said before anything
        // is asked about or put into a box, and nothing is sent.
        desk.view.openPicked();
        desk.view.choose(u"keys:Enter"_s);
        QCOMPARE(desk.told, QStringList{u"info: \"Wake screen\" is still being done to several machines. Wait for "
                                        "it to finish."_s});
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        desk.view.choose(u"typeText"_s);
        QCOMPARE(desk.told.size(), 2);
        QVERIFY(desk.view.form().isEmpty());
        desk.view.answerWith(true, -1, true);
        QVERIFY(desk.view.run().isEmpty());
        // (Their menu stays, for when it is over.)
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"3 KVMs selected"_s);

        // What was on its way is answered, and that was all: with its box, what the box offered
        // is gone too, and "once more" is said to nothing.
        QTRY_COMPARE(desk.told.size(), 3);
        QCOMPARE(desk.told.constLast(), u"error: Wake screen: 1 succeeded, 2 not sent."_s);
        QVERIFY(desk.view.run().isEmpty());
        desk.view.retryRun();
        QTest::qWait(500);
        QCOMPARE(pretended.acted.size(), 1);
        QVERIFY(desk.view.run().isEmpty());

        // All of them out when the box is closed: all are answered, and that is told as done.
        desk.view.choose(u"keys:Enter"_s);
        desk.view.answerWith(true, -1, false);
        QTRY_COMPARE(pretended.acted.size(), 4);
        desk.view.closeRun();
        QTRY_COMPARE(desk.told.size(), 4);
        QCOMPARE(desk.told.constLast(), u"ok: Enter: Done on all 3 KVMs."_s);
    }

    void aRunSendsNothingOnTopOfWhatIsOutToAMachineAndNeitherDoesItsCard()
    {
        Pretended pretended;
        // Showing another computer takes its time here; a key is quick.
        pretended.onAction = [](const QJsonObject& action) {
            return late(action[u"action"_s].toString() == u"port"_s ? 700 : 30);
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        // A number on the KVM's card was clicked, and its answer is out.
        desk.view.showPort(u"kvm"_s, 1);
        desk.pick({u"kvm"_s, u"srv"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, -1, false);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: bad: \"Show Build box\" is still under way here"_s,
                                              u"Rack server: ok: Shift sent"_s}));
        QCOMPARE(desk.run(u"summary"_s), u"1 succeeded, 1 failed."_s);
        QCOMPARE(desk.run(u"again"_s), u"Retry failed"_s);
        QCOMPARE(pretended.acted.size(), 2);
        // Once that is answered the machine takes it, and it alone is sent once more.
        QTRY_VERIFY(desk.told.contains(u"ok: NAS: showing Build box"_s));
        desk.view.retryRun();
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.run(u"summary"_s), u"Done on the KVM."_s);
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: ok: Shift sent"_s, u"Rack server: ok: Shift sent"_s}));
        QCOMPARE(desk.run(u"again"_s), QString());
        QCOMPARE(pretended.acted.size(), 3);
        QCOMPARE(pretended.acted[2][u"machine"_s].toString(), u"kvm"_s);
        desk.view.closeRun();

        // The other way round: what a run has out to a machine is not sent on top of from its card.
        pretended.onAction = [](const QJsonObject&) { return late(500); };
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, -1, false);
        desk.view.showPort(u"kvm"_s, 2);
        QCOMPARE(desk.told.constLast(), u"info: NAS: \"Wake screen\" is still under way. Wait for its answer."_s);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(pretended.acted.size(), 5);
        // And is free again when the run has its answer.
        desk.view.showPort(u"kvm"_s, 2);
        QTRY_COMPARE(pretended.acted.size(), 6);
        QCOMPARE(pretended.acted[5][u"action"_s].toString(), u"port"_s);
    }

    void inARunARefusalIsOfferedAgainAndNoAnswerIsNot()
    {
        Pretended pretended;
        pretended.more = 1;
        pretended.onAction = [](const QJsonObject& action) -> Answered {
            const QString machine = action[u"machine"_s].toString();
            if (machine == u"srv"_s) {
                return {400, QByteArray("{\"code\": \"unsupported\", \"message\": \"Rack server has no keyboard to "
                                        "press keys on.\"}")};
            }
            if (machine == u"n1"_s) {
                Answered none;
                none.hangUp = true;
                return none;
            }
            return {200, QByteArray("{\"ok\": true, \"note\": \"already awake\"}")};
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"srv"_s, u"n1"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        // One after the other, each answered before the next goes. (A line that falls takes the server for lost,
        // and a question to it that had not yet gone out is then told as no answer too: so it went in a gate, where
        // the three went at once and the last fell before the first had left.)
        desk.view.answerWith(true, 0, false);
        QTRY_VERIFY(desk.runIsOver());
        // What the server adds is said; a refusal in the server's words; and no answer as what it is.
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: ok: already awake"_s,
                                              u"Rack server: bad: Rack server has no keyboard to press keys on."_s,
                                              u"Node 1: unknown: No answer. It may have been done."_s}));
        QCOMPARE(desk.run(u"summary"_s), u"1 succeeded, 1 failed, 1 without an answer."_s);
        QCOMPARE(desk.run(u"again"_s), u"Retry failed"_s);
        QCOMPARE(pretended.acted.size(), 3);

        // Sent once more is what was refused, and that alone: what got no answer may have been done.
        pretended.onAction = nullptr;
        desk.view.retryRun();
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.run(u"summary"_s), u"Done on the KVM."_s);
        QCOMPARE(pretended.acted.size(), 4);
        QCOMPARE(pretended.acted[3][u"machine"_s].toString(), u"srv"_s);
        QCOMPARE(desk.runRows().value(2), u"Node 1: unknown: No answer. It may have been done."_s);
        // Nothing is left to send once more.
        QCOMPARE(desk.run(u"again"_s), QString());
        desk.view.retryRun();
        QTest::qWait(200);
        QCOMPARE(pretended.acted.size(), 4);
    }

    void inARunTheServersWordsForWhatWentOutAreNotOfferedAgain()
    {
        // `timeout` and `dropped` in the server's own shape: what it sent went out, and no answer
        // came, or a broken one. Neither is a refusal, and neither is pressed a second time.
        Pretended pretended;
        pretended.more = 1;
        pretended.onAction = [](const QJsonObject& action) -> Answered {
            const QString machine = action[u"machine"_s].toString();
            if (machine == u"kvm"_s) {
                return {502, QByteArray("{\"code\": \"dropped\", \"message\": \"The connection to the JetKVM "
                                        "ended\"}")};
            }
            if (machine == u"n1"_s) {
                return {504, QByteArray("{\"code\": \"timeout\", \"message\": \"Node 1 was being changed.\"}")};
            }
            return {400, QByteArray("{\"code\": \"unsupported\", \"message\": \"Rack server has no keyboard to "
                                    "press keys on.\"}")};
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"srv"_s, u"n1"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, -1, false);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: unknown: No answer. It may have been done."_s,
                                              u"Rack server: bad: Rack server has no keyboard to press keys on."_s,
                                              u"Node 1: unknown: No answer. It may have been done."_s}));
        QCOMPARE(desk.run(u"summary"_s), u"0 succeeded, 1 failed, 2 without an answer."_s);
        QCOMPARE(desk.run(u"again"_s), u"Retry failed"_s);
        QCOMPARE(pretended.acted.size(), 3);

        // Sent once more is what was refused, and that alone.
        pretended.onAction = nullptr;
        desk.view.retryRun();
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(pretended.acted.size(), 4);
        QCOMPARE(pretended.acted[3][u"machine"_s].toString(), u"srv"_s);
        QCOMPARE(desk.runRows().value(0), u"NAS: unknown: No answer. It may have been done."_s);
        QCOMPARE(desk.runRows().value(2), u"Node 1: unknown: No answer. It may have been done."_s);
        QCOMPARE(desk.run(u"again"_s), QString());
        desk.view.retryRun();
        QTest::qWait(200);
        QCOMPARE(pretended.acted.size(), 4);
    }

    void inARunTheServersOwnErrorIsNotOfferedAgain()
    {
        // The merged review's MEDIUM 5 (2026-11-06): a bulk power run. On one machine the press goes out and the
        // server then fails (writing its history, say): its middleware answers `500 internal` for any error in a
        // handler. That machine is not counted as failed, and "Retry failed" does not press it again.
        Pretended pretended;
        pretended.more = 1;
        pretended.onAction = [](const QJsonObject& action) -> Answered {
            if (action[u"machine"_s].toString() == u"kvm"_s) {
                return {500, QByteArray("{\"code\": \"internal\", \"message\": \"Something went wrong inside qKVM. "
                                        "The details are in its log.\"}")};
            }
            if (action[u"machine"_s].toString() == u"n1"_s) {
                return {409, QByteArray("{\"code\": \"busy\", \"message\": \"Something else is being done to Node 1 "
                                        "at this moment.\"}")};
            }
            return Pretended::json({{u"ok"_s, true}, {u"note"_s, QJsonValue()}});
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"n1"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, -1, false);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.runRows(),
                 (QStringList{u"NAS: unknown: No answer. It may have been done."_s,
                              u"Node 1: bad: Something else is being done to Node 1 at this moment."_s}));
        QCOMPARE(desk.run(u"summary"_s), u"0 succeeded, 1 failed, 1 without an answer."_s);
        QCOMPARE(pretended.acted.size(), 2);
        pretended.onAction = nullptr;
        desk.view.retryRun();
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(pretended.acted.size(), 3);
        QCOMPARE(pretended.acted[2][u"machine"_s].toString(), u"n1"_s);
        QCOMPARE(desk.runRows().value(0), u"NAS: unknown: No answer. It may have been done."_s);
        QCOMPARE(desk.run(u"again"_s), QString());

        // And one machine's: told as no answer, and not as the server's sentence, which would read like a refusal.
        pretended.onAction = [](const QJsonObject&) {
            return Answered{500, QByteArray("{\"code\": \"internal\", \"message\": \"Something went wrong inside "
                                            "qKVM. The details are in its log.\"}")};
        };
        const qsizetype toldBefore = desk.told.size();
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"power:atx_power"_s);
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.size(), toldBefore + 2);
        QCOMPARE(desk.told.constLast(), u"error: NAS: no answer to \"Press power button\". It may have been done all "
                                        "the same: look before sending it again."_s);
        QTest::qWait(300);
        QCOMPARE(pretended.acted.size(), 4);
    }

    void keysAndATextForSeveralGoThroughTheirBoxes()
    {
        Pretended pretended;
        Desk desk(pretended, u"operator"_s, 50);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"srv"_s});
        desk.view.openPicked();
        desk.view.choose(u"sendKeys"_s);
        // The box opens in the menu's place, for all of them.
        QVERIFY(desk.view.menu().isEmpty());
        QCOMPARE(desk.view.form(),
                 (QVariantMap{{u"kind"_s, u"keys"_s}, {u"machine"_s, u"2 KVMs"_s}, {u"problem"_s, QString()}}));
        desk.view.sendKeys(QString());
        QCOMPARE(desk.view.form(), (QVariantMap{{u"kind"_s, u"keys"_s},
                                                {u"machine"_s, u"2 KVMs"_s},
                                                {u"problem"_s, u"Choose at least one key."_s}}));
        desk.view.sendKeys(u"F5"_s);
        QVERIFY(desk.view.form().isEmpty());
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Send F5 on 2 KVMs?"_s);
        QCOMPARE(desk.view.question().value(u"targets"_s).toList().size(), 2);
        QCOMPARE(desk.view.question().value(u"tick"_s).toString(), QString());
        QVERIFY(pretended.acted.isEmpty());
        desk.view.answerWith(true, -1, false);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.run(u"title"_s), u"Send F5 · 2 KVMs"_s);
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: ok: F5 sent"_s, u"Rack server: ok: F5 sent"_s}));
        QCOMPARE(pretended.acted.size(), 2);
        QCOMPARE(pretended.acted[0][u"keys"_s].toString(), u"F5"_s);
        QCOMPARE(pretended.acted[1][u"keys"_s].toString(), u"F5"_s);
        QVERIFY(!pretended.acted[0][u"batch"_s].toString().isEmpty());
        desk.view.closeRun();

        // A text is shown once more, and takes a tick: it does whatever the window it lands in
        // makes of it.
        desk.view.openPicked();
        desk.view.choose(u"typeText"_s);
        QCOMPARE(desk.view.form(),
                 (QVariantMap{{u"kind"_s, u"text"_s}, {u"machine"_s, u"2 KVMs"_s}, {u"problem"_s, QString()}}));
        desk.view.typeText(u"dir"_s, true);
        QVERIFY(desk.view.form().isEmpty());
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Type this on 2 KVMs?"_s);
        QCOMPARE(desk.view.question().value(u"detail"_s).toString(), u"dir ⏎"_s);
        QCOMPARE(desk.view.question().value(u"tick"_s).toString(), u"Yes, do this on all 2 machines"_s);
        desk.view.answerWith(true, -1, false);
        QTest::qWait(150);
        QCOMPARE(pretended.acted.size(), 2);
        desk.view.openPicked();
        desk.view.choose(u"typeText"_s);
        desk.view.typeText(u"dir"_s, true);
        desk.view.answerWith(true, 0, true);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(pretended.acted.size(), 4);
        QCOMPARE(pretended.acted[2][u"machine"_s].toString(), u"kvm"_s);
        QCOMPARE(pretended.acted[2][u"action"_s].toString(), u"text"_s);
        QCOMPARE(pretended.acted[2][u"text"_s].toString(), u"dir"_s);
        QCOMPARE(pretended.acted[2][u"enter"_s].toBool(), true);
        QCOMPARE(pretended.acted[3][u"machine"_s].toString(), u"srv"_s);
        QCOMPARE(pretended.acted[3][u"text"_s].toString(), u"dir"_s);
        // What was typed is told nowhere: that it was, is.
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: ok: text typed"_s, u"Rack server: ok: text typed"_s}));
        desk.view.closeRun();

        // A box that is open for several goes when one of them leaves the wall: they are no longer
        // those it was opened for.
        desk.view.openPicked();
        desk.view.choose(u"sendKeys"_s);
        QVERIFY(!desk.view.form().isEmpty());
        pretended.kvmIsThere = false;
        QTRY_VERIFY(desk.view.form().isEmpty());
        desk.view.sendKeys(u"F5"_s);
        QVERIFY(desk.view.question().isEmpty());
        QTest::qWait(150);
        QCOMPARE(pretended.acted.size(), 4);
    }

    void aRestartOfSeveralIsARestartOfEach()
    {
        Pretended pretended;
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        const QSignalSpy restarted(&desk.actions, &ui::MachineActions::restarted);
        const int looked = pretended.statusAsked;
        desk.pick({u"kvm"_s, u"srv"_s});
        desk.view.openPicked();
        desk.view.choose(u"reboot"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Reboot 2 KVMs?"_s);
        // (Everybody at their consoles is cut off: a tick.)
        QCOMPARE(desk.view.question().value(u"tick"_s).toString(), u"Yes, do this on all 2 machines"_s);
        desk.view.answerWith(true, -1, true);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.runRows(), (QStringList{u"NAS: ok: rebooting"_s, u"Rack server: ok: rebooting"_s}));
        QCOMPARE(restarted.count(), 2);
        QCOMPARE((QSet<QString>{restarted[0][0].toString(), restarted[1][0].toString()}),
                 (QSet<QString>{u"kvm"_s, u"srv"_s}));
        // And how the machines are now is looked at before the wall's next look at them.
        QTRY_VERIFY_WITH_TIMEOUT(pretended.statusAsked > looked, 3000);

        // A machine that refused was not restarted, and is not shown as restarting.
        pretended.onAction = [](const QJsonObject& action) -> Answered {
            if (action[u"machine"_s].toString() == u"srv"_s) {
                return {409, QByteArray("{\"code\": \"busy\", \"message\": \"Not now.\"}")};
            }
            return {200, QByteArray("{\"ok\": true, \"note\": null}")};
        };
        desk.view.closeRun();
        desk.view.openPicked();
        desk.view.choose(u"reboot"_s);
        desk.view.answerWith(true, -1, true);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.run(u"summary"_s), u"1 succeeded, 1 failed."_s);
        QCOMPARE(restarted.count(), 3);
        QCOMPARE(restarted[2][0].toString(), u"kvm"_s);
    }

    void aMachineThatLeftWhileTheQuestionStoodIsNotSentTo()
    {
        Pretended pretended;
        pretended.more = 1;
        Desk desk(pretended, u"operator"_s, 50);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"srv"_s, u"n1"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        QCOMPARE(desk.view.question().value(u"targets"_s).toList().size(), 3);
        pretended.kvmIsThere = false;
        QTRY_COMPARE(desk.feed.machines().size(), 2);
        // (The question stands for those that are left.)
        QVERIFY(!desk.view.question().isEmpty());
        desk.view.answerWith(true, -1, false);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.runRows(), (QStringList{u"Rack server: ok: Shift sent"_s, u"Node 1: ok: Shift sent"_s}));
        QCOMPARE(machinesOf(pretended.acted), (QSet<QString>{u"srv"_s, u"n1"_s}));

        // Where what is left is one machine, that is not several: the question goes with the menu,
        // and a yes that comes after it is a yes to nothing.
        desk.view.closeRun();
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        QCOMPARE(desk.view.question().value(u"targets"_s).toList().size(), 2);
        pretended.more = 0;
        QTRY_VERIFY(desk.view.menu().isEmpty());
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        desk.view.answerWith(true, -1, false);
        QTest::qWait(150);
        QCOMPARE(pretended.acted.size(), 2);
        QVERIFY(desk.view.run().isEmpty());
    }

    void leavingTheWallForgetsWhatWasBeingDoneToSeveral()
    {
        Pretended pretended;
        pretended.more = 1;
        // (Showing another computer takes its time here: until it is let go of.)
        const auto held = std::make_shared<std::atomic<bool>>(true);
        pretended.onAction = [held](const QJsonObject& action) {
            Answered answer = late(300);
            if (action[u"action"_s].toString() == u"port"_s) {
                answer.held = held;
            }
            return answer;
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"srv"_s, u"n1"_s});
        core::Account account;
        account.id = u"u2"_s;
        account.role = u"admin"_s;

        // A question about several goes with the wall, and a yes to it afterwards is a yes to nothing.
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        QVERIFY(!desk.view.question().isEmpty());
        desk.actions.leave();
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(desk.view.menu().isEmpty());
        QVERIFY(!desk.view.busy());
        desk.view.answerWith(true, -1, true);
        desk.actions.enter(account);
        desk.view.answerWith(true, -1, true);
        QTest::qWait(150);
        QVERIFY(pretended.acted.isEmpty());

        // A run that is under way: its box goes, nothing more is sent, and nothing is told of the
        // answer that was out.
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, 0, false);
        QTRY_COMPARE(pretended.acted.size(), 1);
        QVERIFY(!desk.view.run().isEmpty());
        desk.actions.leave();
        QVERIFY(desk.view.run().isEmpty());
        QVERIFY(desk.told.isEmpty());

        // Somebody is at the wall again at once, and has the KVM show another computer. The answer
        // to what the run sent before comes meanwhile: it is nobody's, and does not make the KVM
        // free for a second thing while the first of whoever is there now is still out.
        desk.actions.enter(account);
        QVERIFY(desk.view.run().isEmpty());
        desk.view.showPort(u"kvm"_s, 1);
        QCOMPARE(desk.told, QStringList{u"working: NAS: Show Build box…"_s});
        core::testing::TurnsOfThisThread turns;
        turns.wait(600);
        QTRY_COMPARE(pretended.acted.size(), 2);
        desk.view.showPort(u"kvm"_s, 2);
        QCOMPARE(desk.told.constLast(), u"info: NAS: \"Show Build box\" is still under way. Wait for its answer."_s);
        QCOMPARE(pretended.acted.size(), 2);
        held->store(false);
        QTRY_VERIFY(desk.told.contains(u"ok: NAS: showing Build box"_s));
        // Nothing more was sent of the run, and nothing is shown or told of it.
        QCOMPARE(pretended.acted.size(), 2);
        QVERIFY(desk.view.run().isEmpty());
        QCOMPARE(desk.told.size(), 3);

        // The machines are free, and a run can be begun.
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, -1, false);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.run(u"summary"_s), u"Done on all 3 KVMs."_s);
        QCOMPARE(pretended.acted.size(), 5);
    }

    // --- this PC's own wall -------------------------------------------------------------------------

    void aKvmOfThisPcsOwnThatDidNotAnswerMayHaveDoneItAllTheSame()
    {
        // No server: the KVM is spoken to by the program itself.
        MadeUpKvm kvm;
        kvm.atx = true;
        OwnDesk desk;
        const QString nas = desk.add(kvm, u"NAS"_s);
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());

        // What the KVM says no to is a no, in the KVM's words.
        kvm.instead.insert("/api/atx/click"_ba, core::testing::refusal(409, u"IsBusyError"_s, u"Busy"_s));
        desk.view.open(nas);
        desk.view.choose(u"power:atx_reset"_s);
        QVERIFY(!desk.view.question().isEmpty());
        desk.view.answer(true);
        QTRY_COMPARE(desk.told.size(), 2);
        QCOMPARE(desk.told.constLast(), u"error: NAS: Busy"_s);

        // The KVM takes the press of its power button, and the line falls before it has answered.
        Answered gone;
        gone.hangUp = true;
        kvm.instead.insert("/api/atx/click"_ba, gone);
        desk.view.choose(u"power:atx_power"_s);
        QVERIFY(!desk.view.question().isEmpty());
        desk.view.answer(true);
        // Told as what it is, in the words a server's unanswered action is told in. (What the KVM's
        // driver says of it, "The device closed the connection", would read like a refusal; and a
        // QKVM server's rule for "no answer" knows nothing of a KVM's fallen line.)
        QTRY_COMPARE(desk.told.size(), 4);
        QCOMPARE(desk.told.constLast(), u"error: NAS: no answer to \"Press power button\". It may have been done all "
                                        "the same: look before sending it again."_s);
        QVERIFY(!desk.view.busy());
        QVERIFY(desk.underWay.isEmpty());
        // And it was asked that once, after the reset that was refused: a power button pressed
        // twice undoes the first press.
        QTest::qWait(300);
        QCOMPARE(kvm.asked("/api/atx/click"), 2);
    }

    // A reset whose screen could not be looked at says so, as a note: it is no failure and no warning, and no plain
    // "reset button pressed" either.
    void aResetNobodyLookedAtIsToldAsANote()
    {
        MadeUpKvm kvm;
        kvm.atx = true;
        kvm.picture = "no picture at all";
        OwnDesk desk;
        const QString nas = desk.add(kvm, u"NAS"_s);
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());
        desk.view.open(nas);
        desk.view.choose(u"power:atx_reset"_s);
        QVERIFY(!desk.view.question().isEmpty());
        desk.view.answer(true);
        const QString said =
            u"NAS: pressed; qKVM did not see what became of it: look at the machine before pressing again"_s;
        QTRY_VERIFY_WITH_TIMEOUT(!desk.told.isEmpty() && desk.told.constLast().endsWith(said), 10000);
        QCOMPARE(desk.told.constLast(), u"ok: "_s + said);
        QCOMPARE(kvm.asked("/api/atx/click"), 1);
    }

    void inARunOverThisPcsOwnKvmsOneThatDidNotAnswerIsNotOfferedAgain()
    {
        // Three KVMs of this PC's own. The first does what it is asked; the second says no; the
        // third takes the keys, and the line falls before it has answered.
        const MadeUpKvm does;
        MadeUpKvm refuses;
        refuses.instead.insert("/api/hid/events/send_shortcut"_ba,
                               core::testing::refusal(400, u"BadRequestError"_s, u"No keyboard is connected"_s));
        MadeUpKvm falls;
        Answered gone;
        gone.hangUp = true;
        falls.instead.insert("/api/hid/events/send_shortcut"_ba, gone);
        OwnDesk desk;
        const QString first = desk.add(does, u"Build server"_s);
        const QString second = desk.add(refuses, u"NAS"_s);
        const QString third = desk.add(falls, u"Backup box"_s);
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());
        desk.pick({first, second, third});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, -1, false);
        QTRY_VERIFY(desk.runIsOver());
        // Done, a refusal in the program's own words (never the KVM's, which may say back what was typed: the outside
        // review of 0.2.1, 2.9), and no answer as what it is.
        QCOMPARE(desk.runRows(),
                 (QStringList{u"Build server: ok: Shift sent"_s, u"NAS: bad: The device refused (HTTP 400)"_s,
                              u"Backup box: unknown: No answer. It may have been done."_s}));
        QCOMPARE(desk.run(u"summary"_s), u"1 succeeded, 1 failed, 1 without an answer."_s);
        QCOMPARE(desk.run(u"again"_s), u"Retry failed"_s);
        QCOMPARE(does.did, QList<QByteArray>{"keys ShiftLeft"_ba});

        // Sent once more is what was refused, and that alone: the KVM that did not answer may have
        // pressed the keys, and is not asked to press them a second time.
        refuses.instead.clear();
        desk.view.retryRun();
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.run(u"summary"_s), u"Done on the KVM."_s);
        QCOMPARE(desk.runRows().value(2), u"Backup box: unknown: No answer. It may have been done."_s);
        QCOMPARE(does.asked("/api/hid/events/send_shortcut"), 1);
        QCOMPARE(refuses.asked("/api/hid/events/send_shortcut"), 2);
        QCOMPARE(falls.asked("/api/hid/events/send_shortcut"), 1);
        // Nothing is left to send once more.
        QCOMPARE(desk.run(u"again"_s), QString());
        desk.view.retryRun();
        QTest::qWait(200);
        QCOMPARE(falls.asked("/api/hid/events/send_shortcut"), 1);
        QCOMPARE(refuses.asked("/api/hid/events/send_shortcut"), 2);
    }

    void whenTheMachinesComeFromAnotherPlaceWhatWasAskedOfTheOneBeforeIsLetGoOf()
    {
        // A QKVM server's wall, and this PC's own wall of one KVM.
        Pretended pretended;
        pretended.onAction = [](const QJsonObject&) { return late(300); };
        const MadeUpKvm kvm;
        const QTemporaryDir folder;
        core::Settings settings(folder.filePath(u"settings.json"_s));
        MemorySecrets secrets;
        core::LocalWall own(settings, secrets, quick());
        const QString mine = own.add(known(kvm, u"Build server"_s), u"secret"_s).value();
        // (A desk that looks at its machines often: a KVM of this PC's own is "connecting" at the
        // first look, and there at the next.)
        Desk desk(pretended, u"operator"_s, 50);
        QTRY_VERIFY(desk.isReady());
        // Something is on its way to the server's KVM, and a question stands over the menu of the
        // server's other machine.
        desk.view.showPort(u"kvm"_s, 1);
        desk.view.open(u"srv"_s);
        desk.view.choose(u"power:power_off"_s);
        QVERIFY(!desk.view.question().isEmpty());
        QVERIFY(desk.underWay.contains(u"kvm"_s));
        QCOMPARE(desk.told.size(), 1);

        // The machines come from this PC from now on. That is the server's wall left: what was
        // open is closed, nothing is under way that is anybody's, and nobody may act until
        // somebody is at the new wall.
        desk.feed.stop();
        desk.place.setPlace(own);
        desk.actions.leave();
        QVERIFY(!desk.view.allowed());
        QVERIFY(desk.view.menu().isEmpty());
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        QVERIFY(desk.underWay.isEmpty());
        QCOMPARE(desk.view.notices()->count(), 0);
        // A yes to the question that stood is a yes to nothing, and the server's answer to what
        // was on its way comes and is told to nobody.
        desk.view.answer(true);
        QTest::qWait(500);
        QCOMPARE(desk.told.size(), 1);
        QCOMPARE(pretended.acted.size(), 1);

        // Somebody is at the new wall. What is done there goes to the KVM itself, and whether it
        // may have been done is the KVM's driver's to say; the server hears nothing of it.
        desk.feed.start();
        core::Account account;
        account.role = u"admin"_s;
        desk.actions.enter(account);
        QTRY_COMPARE(desk.feed.status().value(mine).state, u"online"_s);
        const qsizetype ofTheServer = desk.server.asked.size();
        desk.view.open(mine);
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"Build server"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        QTRY_COMPARE(desk.told.size(), 3);
        QCOMPARE(desk.told.constLast(), u"ok: Build server: Shift sent"_s);
        QCOMPARE(kvm.did, QList<QByteArray>{"keys ShiftLeft"_ba});
        QCOMPARE(desk.server.asked.size(), ofTheServer);
        QCOMPARE(pretended.acted.size(), 1);
    }

    void aKvmOfThisPcsOwnWallIsOfferedTheBoxThatChangesIt()
    {
        const MadeUpKvm kvm;
        const MadeUpKvm other;
        OwnDesk desk;
        const QString nas = desk.add(kvm, u"NAS"_s);
        const QString build = desk.add(other, u"Build server"_s);
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());
        const QSignalSpy editAsked(&desk.view, &ui::ActionsView::editAsked);

        // Among the rows that lead elsewhere, after the way to the machine shown large.
        desk.view.open(nas);
        QCOMPARE(waysOf(desk.view), (QStringList{u"console"_s, u"enlarge"_s, u"edit"_s, u"openInSet"_s}));
        const QVariantMap row =
            desk.view.menu().value(u"sections"_s).toList().value(0).toMap().value(u"rows"_s).toList().value(2).toMap();
        QCOMPARE(row.value(u"label"_s).toString(), u"Edit…"_s);
        QVERIFY(row.value(u"enabled"_s).toBool());
        QVERIFY(!row.value(u"danger"_s).toBool());

        // Chosen, the menu goes and the box is asked for: for that machine, and not for its
        // certificate alone. Nothing is sent to the KVM, nothing is asked about, nothing is told.
        desk.view.choose(u"edit"_s);
        QVERIFY(desk.view.menu().isEmpty());
        QCOMPARE(editAsked.count(), 1);
        QCOMPARE(editAsked.at(0).at(0).toString(), nas);
        QCOMPARE(editAsked.at(0).at(1).toBool(), false);
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        QTest::qWait(150);
        QVERIFY(kvm.did.isEmpty());
        QVERIFY(desk.told.isEmpty());
        QVERIFY(desk.underWay.isEmpty());

        // A machine that is shown large has it too: the box opens over that.
        desk.pick({});
        desk.wall.setSelecting(false);
        desk.wall.enlarge(build);
        QCOMPARE(desk.wall.enlarged(), build);
        desk.view.open(build);
        QCOMPARE(waysOf(desk.view), (QStringList{u"console"_s, u"edit"_s, u"openInSet"_s}));
        desk.view.choose(u"edit"_s);
        QCOMPARE(editAsked.count(), 2);
        QCOMPARE(editAsked.at(1).at(0).toString(), build);
        QCOMPARE(desk.wall.enlarged(), build);

        // Several machines that are picked are changed one by one: their menu has no such row.
        desk.wall.closeEnlarged();
        desk.pick({nas, build});
        desk.view.openPicked();
        QVERIFY(!desk.view.menu().isEmpty());
        QVERIFY(!waysOf(desk.view).contains(u"edit"_s));
        desk.view.choose(u"edit"_s);
        QCOMPARE(editAsked.count(), 2);
    }

    // (0.5.0) Where else a KVM of this PC's own wall is opened is set in a box of its menu, "Open in...", as an admin
    // of a qKVM server sets a machine's on its page (app.js, openInDialog): it opens with the links the KVM has, says
    // what is wrong with one that is none and stays open then, and saved, the links are rows of the KVM's menu and lead
    // where a server's do. Nothing is sent to the KVM.
    void whereElseAKvmOfThisPcsOwnWallIsOpenedIsSetInItsBox()
    {
        const MadeUpKvm kvm;
        const MadeUpKvm other;
        OwnDesk desk;
        const QString nas = desk.add(kvm, u"NAS"_s);
        const QString build = desk.add(other, u"Build server"_s);
        desk.sitDown();
        QTRY_VERIFY(desk.isReady());
        QList<QUrl> opened;
        desk.actions.openPagesWith([&opened](const QUrl& address) {
            opened.append(address);
            return true;
        });
        // (As the program does, PcSource: a wall that changed is asked for anew at once.)
        QObject::connect(&desk.own, &core::LocalWall::changed, &desk.feed, &core::WallFeed::askAnew);
        const auto form = [&desk](const QString& what) { return desk.view.form().value(what).toString(); };
        const auto links = [&desk, &nas] { return std::ranges::find(desk.own.kvms(), nas, &core::OwnKvm::id)->openIn; };

        desk.view.open(nas);
        const QVariantMap row =
            desk.view.menu().value(u"sections"_s).toList().value(0).toMap().value(u"rows"_s).toList().value(3).toMap();
        QCOMPARE(row.value(u"id"_s).toString(), u"openInSet"_s);
        QCOMPARE(row.value(u"label"_s).toString(), u"Open in…"_s);
        QCOMPARE(row.value(u"icon"_s).toString(), u"external"_s);
        desk.view.choose(u"openInSet"_s);
        QVERIFY(desk.view.menu().isEmpty());
        QCOMPARE(form(u"kind"_s), u"openIn"_s);
        QCOMPARE(form(u"machine"_s), u"NAS"_s);
        QVERIFY(form(u"problem"_s).isEmpty() && form(u"meshCentral"_s).isEmpty() && form(u"rustDesk"_s).isEmpty() &&
                form(u"rdp"_s).isEmpty());

        // One that is none: said in the box, which stays, and nothing is kept.
        desk.view.saveOpenIn(QString(), u"12345"_s, u"pc-7"_s);
        QTRY_COMPARE(form(u"problem"_s), u"A RustDesk ID has 6 to 32 letters, digits, hyphens and underscores (the ID "
                                         "the RustDesk app shows), and no password."_s);
        QCOMPARE(form(u"kind"_s), u"openIn"_s);
        QVERIFY(links().isEmpty());
        QVERIFY(desk.told.isEmpty());

        // How the KVM is does not touch the box (nothing in it goes to the computer on its screen).
        QTest::qWait(150);
        QCOMPARE(form(u"kind"_s), u"openIn"_s);

        // Taken: the box goes, and it is told.
        desk.view.saveOpenIn(u"https://mesh.example.org/?gotonode=a"_s, u"123 456 789"_s, QString());
        QTRY_VERIFY(desk.view.form().isEmpty());
        QCOMPARE(desk.told, QStringList{u"ok: NAS: Open in links saved"_s});
        const core::OpenIn kept{u"https://mesh.example.org/?gotonode=a"_s, u"123456789"_s, QString()};
        QCOMPARE(links(), kept);

        // Rows of its menu, which open what they say; the other KVM has none.
        desk.view.open(nas);
        QTRY_COMPARE(waysOf(desk.view), (QStringList{u"console"_s, u"openIn:meshcentral"_s, u"openIn:rustdesk"_s,
                                                     u"enlarge"_s, u"edit"_s, u"openInSet"_s}));
        desk.view.choose(u"openIn:meshcentral"_s);
        desk.view.choose(u"openIn:rustdesk"_s);
        QCOMPARE(opened, (QList<QUrl>{QUrl(kept.meshCentral), QUrl(u"rustdesk://connection/new/123456789"_s)}));
        desk.view.open(build);
        QVERIFY(!waysOf(desk.view).contains(u"openIn:rustdesk"_s));

        // Opened again, the box has what is kept; closed, nothing is changed; and what comes once it is closed changes
        // nothing.
        desk.view.open(nas);
        desk.view.choose(u"openInSet"_s);
        QCOMPARE(form(u"meshCentral"_s), kept.meshCentral);
        QCOMPARE(form(u"rustDesk"_s), kept.rustDesk);
        desk.view.closeForm();
        QVERIFY(desk.view.form().isEmpty());
        desk.view.saveOpenIn(QString(), QString(), u"pc-7"_s);
        QTest::qWait(150);
        QCOMPARE(links(), kept);

        // The KVM is put at another address while its box is open: the box goes, as every other opened for it.
        desk.view.open(nas);
        desk.view.choose(u"openInSet"_s);
        QCOMPARE(form(u"kind"_s), u"openIn"_s);
        core::OwnKvm moved = *std::ranges::find(desk.own.kvms(), nas, &core::OwnKvm::id);
        moved.user = u"operator"_s;
        QVERIFY(desk.own.change(nas, moved, u"secret"_s).ok());
        QTRY_VERIFY(desk.view.form().isEmpty());
        QCOMPARE(links(), kept);
        QVERIFY(kvm.did.isEmpty() && other.did.isEmpty());
        QCOMPARE(desk.told.size(), 1);

        // Of several that are picked, none.
        desk.pick({nas, build});
        desk.view.openPicked();
        QVERIFY(!desk.view.menu().isEmpty());
        QVERIFY(!waysOf(desk.view).contains(u"openInSet"_s));
    }

    // The same box where its KVM is said to have several computers, or another on its screen, while it is open: it
    // stays (it names none, unlike the box for keys, which goes: keepTheForm); and where its place keeps nothing, that
    // is said in the box, with what was typed left in it.
    void theBoxForWhereElseAKvmIsOpenedHasNothingToDoWithItsScreen()
    {
        ToldSource source;
        source.add(u"nas"_s, true, u"online"_s);
        core::WallFeed feed(source, 50);
        ui::OnePlace place(source, feed);
        ui::WallView wall;
        ui::ActionsView view;
        ui::UnderWay underWay;
        ui::MachineActions actions(view, wall, place, underWay);
        feed.start();
        QTRY_COMPARE(feed.status().size(), 1);
        core::Account account;
        account.role = u"admin"_s;
        actions.enter(account);
        view.open(u"nas"_s);
        view.choose(u"openInSet"_s);
        QCOMPARE(view.form().value(u"kind"_s).toString(), u"openIn"_s);
        source.status[u"nas"_s].severalInputs = true;
        source.status[u"nas"_s].ports = {core::Port{}, core::Port{}};
        QTRY_VERIFY(feed.status().value(u"nas"_s).severalInputs);
        QTest::qWait(100);
        QCOMPARE(view.form().value(u"kind"_s).toString(), u"openIn"_s);
        view.saveOpenIn(QString(), QString(), u"pc-7"_s);
        QTRY_COMPARE(view.form().value(u"problem"_s).toString(),
                     u"The Open in links of a qKVM server's machine are set on its own page."_s);
        QCOMPARE(view.form().value(u"kind"_s).toString(), u"openIn"_s);
        QCOMPARE(view.notices()->count(), 0);
        // The wall is left (the app lock, a sign-out): the box goes with it.
        actions.leave();
        QVERIFY(view.form().isEmpty());
        QCOMPARE(source.acted, 0);
    }

    void noMachineOfAServersWallIsOfferedTheBoxThatChangesAKvm()
    {
        // What a QKVM server lists is changed on the server's page, by whoever may there.
        Pretended pretended;
        Desk desk(pretended, u"admin"_s);
        QTRY_VERIFY(desk.isReady());
        const QSignalSpy editAsked(&desk.view, &ui::ActionsView::editAsked);
        for (const QString& machine : {u"kvm"_s, u"srv"_s}) {
            desk.view.open(machine);
            QVERIFY(!desk.view.menu().isEmpty());
            QVERIFY2(!desk.offers(u"edit"_s), qPrintable(machine));
            QVERIFY2(!desk.offers(u"openInSet"_s), qPrintable(machine));
            // Nor is it to be had by naming the row all the same, or by a card's button.
            desk.view.choose(u"edit"_s);
            desk.view.choose(u"openInSet"_s);
            QVERIFY(desk.view.form().isEmpty());
            desk.view.cardAction(machine);
            QVERIFY(!desk.view.menu().isEmpty());
        }
        QCOMPARE(editAsked.count(), 0);
        QVERIFY(pretended.acted.isEmpty());
    }

    void theButtonOnACardOfThisPcsOwnWallLeadsToTheBoxThatChangesItsKvm()
    {
        // Four KVMs of this PC's own wall: one that refused the sign-in, one that shows another
        // certificate than it is known by, one with another trouble, one that is simply there.
        // And two of a server's wall, of which the server says the same two things.
        ToldSource source;
        source.add(u"refused"_s, true, u"auth"_s, u"auth_failed"_s);
        source.add(u"another"_s, true, u"error"_s, u"cert_mismatch"_s);
        source.add(u"amiss"_s, true, u"error"_s, u"bad_response"_s);
        source.add(u"there"_s, true, u"online"_s);
        source.add(u"server-refused"_s, false, u"auth"_s, u"auth_failed"_s);
        source.add(u"server-another"_s, false, u"error"_s, u"cert_mismatch"_s);
        core::WallFeed feed(source, 50);
        ui::OnePlace place(source, feed);
        ui::WallView wall;
        ui::ActionsView view;
        ui::UnderWay underWay;
        ui::MachineActions actions(view, wall, place, underWay);
        const QSignalSpy editAsked(&view, &ui::ActionsView::editAsked);
        feed.start();
        QTRY_COMPARE(feed.status().size(), 6);

        // Nobody is at the wall yet: a button leads nowhere.
        view.cardAction(u"refused"_s);
        QCOMPARE(editAsked.count(), 0);
        core::Account account;
        account.role = u"admin"_s;
        actions.enter(account);

        // "Update login" leads to the box; "Review certificate" to its look at the certificate.
        view.cardAction(u"refused"_s);
        QCOMPARE(editAsked.count(), 1);
        QCOMPARE(editAsked.at(0).at(0).toString(), u"refused"_s);
        QCOMPARE(editAsked.at(0).at(1).toBool(), false);
        view.cardAction(u"another"_s);
        QCOMPARE(editAsked.count(), 2);
        QCOMPARE(editAsked.at(1).at(0).toString(), u"another"_s);
        QCOMPARE(editAsked.at(1).at(1).toBool(), true);
        // A card that has no button leads nowhere, and neither does one of a server's machine,
        // or of a machine that is not on the wall.
        for (const QString& machine :
             {u"amiss"_s, u"there"_s, u"server-refused"_s, u"server-another"_s, u"nobody"_s, QString()}) {
            view.cardAction(machine);
        }
        QCOMPARE(editAsked.count(), 2);
        // A KVM that was mended meanwhile has no button any more, and one pressed late leads nowhere.
        source.status[u"refused"_s].state = u"online"_s;
        source.status[u"refused"_s].errorCode.clear();
        QTRY_COMPARE(feed.status().value(u"refused"_s).state, u"online"_s);
        view.cardAction(u"refused"_s);
        QCOMPARE(editAsked.count(), 2);
        // Nothing of it was sent to a machine, or told.
        QCOMPARE(source.acted, 0);
        QCOMPARE(view.notices()->count(), 0);
        // And the wall is left: nowhere.
        actions.leave();
        view.cardAction(u"another"_s);
        QCOMPARE(editAsked.count(), 2);
    }

    // (0.6.0) A KVM of this PC's own wall that asks for a two-factor code: the button on its card opens the box the
    // code is typed in, and nothing opens it by itself. What is no code goes nowhere; one the KVM does not take leaves
    // the box there, with why; one it takes closes it, and is told. No code is ever shown or told again.
    void theTwoFactorCodeOfAKvmOfThisPcsOwnWallIsTypedInItsBox()
    {
        MadeUpKvm kvm;
        kvm.asksForACode = true;
        kvm.codes = {u"481516"_s};
        kvm.signInAfterMs = 200;
        OwnDesk desk;
        core::OwnKvm asking = known(kvm, u"Rack KVM"_s);
        asking.twoFactor = true;
        const QString rack = desk.own.add(asking, u"secret"_s).value();
        desk.sitDown();
        QTRY_COMPARE(desk.feed.status().value(rack).errorCode, u"code_needed"_s);
        const auto form = [&desk](const QString& what) { return desk.view.form().value(what); };
        const QSignalSpy editAsked(&desk.view, &ui::ActionsView::editAsked);

        // Nobody gets the box by itself, and the KVM is sent nothing of a sign-in.
        QTest::qWait(150);
        QVERIFY(desk.view.form().isEmpty());
        QCOMPARE(kvm.signIns, 0);
        // (Nor by a code that comes with no box open.)
        desk.view.signInWithCode(u"481516"_s);
        QTest::qWait(100);
        QCOMPARE(kvm.signIns, 0);

        desk.view.cardAction(rack);
        QCOMPARE(form(u"kind"_s).toString(), u"code"_s);
        QCOMPARE(form(u"machine"_s).toString(), u"Rack KVM"_s);
        QVERIFY(form(u"problem"_s).toString().isEmpty());
        QVERIFY(form(u"own"_s).toBool());
        QVERIFY(!form(u"sending"_s).toBool());
        QCOMPARE(editAsked.count(), 0);
        QCOMPARE(kvm.signIns, 0);

        // Opened anew over itself: another opening, by which the box empties its line.
        const int opening = form(u"opening"_s).toInt();
        desk.view.cardAction(rack);
        QCOMPARE(form(u"opening"_s).toInt(), opening + 1);

        // Not six digits: said in the box, nothing sent.
        desk.view.signInWithCode(u"48151"_s);
        QCOMPARE(form(u"opening"_s).toInt(), opening + 1);
        QTRY_COMPARE(form(u"problem"_s).toString(), QString::fromStdString(core::KvmdCodes::notSixDigits().message));
        QVERIFY(!form(u"sending"_s).toBool());
        QCOMPARE(kvm.signIns, 0);

        // A wrong one: on its way, no second goes beside it; refused, the box stays, and says why.
        desk.view.signInWithCode(u"000000"_s);
        QVERIFY(form(u"sending"_s).toBool());
        QVERIFY(form(u"problem"_s).toString().isEmpty());
        desk.view.signInWithCode(u"481516"_s);
        QTRY_VERIFY(!form(u"sending"_s).toBool());
        QCOMPARE(kvm.signedInAs, QStringList{u"admin:secret000000"_s});
        QCOMPARE(form(u"kind"_s).toString(), u"code"_s);
        QVERIFY(!form(u"problem"_s).toString().isEmpty());
        QVERIFY2(!form(u"problem"_s).toString().contains(u"000000"_s), qPrintable(form(u"problem"_s).toString()));
        QVERIFY(desk.told.isEmpty());

        // The right one, as its app shows it: the box goes, it is told, and the card is soon the KVM's again.
        desk.view.signInWithCode(u"481 516"_s);
        QTRY_VERIFY(desk.view.form().isEmpty());
        QCOMPARE(desk.told, QStringList{u"ok: Rack KVM is signed in"_s});
        QTRY_COMPARE(desk.feed.status().value(rack).state, u"online"_s);
        QCOMPARE(kvm.signedInAs, (QStringList{u"admin:secret000000"_s, u"admin:secret481516"_s}));
        QTest::qWait(150);
        QCOMPARE(desk.told.size(), 1);
        // The card has no such button any more, and one pressed late opens nothing.
        desk.view.cardAction(rack);
        QVERIFY(desk.view.form().isEmpty());
        QVERIFY(kvm.did.isEmpty());
    }

    // The KVM's menu, with what is known of its firmware, and the box for its code (0.6.0): the box takes the menu's
    // place, by a press alone. A code that was on its way as its box was closed is told of in the corner, and the menu
    // opened since stays as it is. Its firmware is told of once the KVM is signed in to and says its version, in the
    // menu opened after that.
    void aCodeThatIsTakenLeavesTheMenuThatIsOpenAlone()
    {
        MadeUpKvm kvm;
        kvm.glinet = false;
        kvm.asksForACode = true;
        kvm.codes = {u"481516"_s};
        kvm.signInAfterMs = 300;
        OwnDesk desk;
        core::OwnKvm asking = known(kvm, u"Rack KVM"_s);
        asking.twoFactor = true;
        const QString rack = desk.own.add(asking, u"secret"_s).value();
        desk.sitDown();
        QTRY_COMPARE(desk.feed.status().value(rack).errorCode, u"code_needed"_s);
        const auto holes = [&desk] {
            return desk.view.menu().value(u"firmware"_s).toMap().value(u"holes"_s).toList().size();
        };

        desk.view.open(rack);
        QVERIFY(!desk.view.menu().isEmpty());
        QCOMPARE(holes(), 0);
        desk.view.cardAction(rack);
        QVERIFY(desk.view.menu().isEmpty());
        QCOMPARE(desk.view.form().value(u"kind"_s).toString(), u"code"_s);

        desk.view.signInWithCode(u"481516"_s);
        desk.view.closeForm();
        desk.view.open(rack);
        QTRY_COMPARE(desk.told, QStringList{u"ok: Rack KVM is signed in"_s});
        QVERIFY(desk.view.form().isEmpty());
        QVERIFY(!desk.view.menu().isEmpty());
        // (Not in the menu that was opened before its version was known: its rows stand under that note.)
        QTRY_VERIFY(!desk.feed.status().value(rack).version.isEmpty());
        QCOMPARE(holes(), 0);
        desk.view.close();
        desk.view.open(rack);
        QVERIFY(holes() > 0);

        // Its session is over: the menu stays, and no box comes by itself.
        kvm.forgetsEverySession();
        QTRY_COMPARE(desk.feed.status().value(rack).errorCode, u"code_needed"_s);
        QTest::qWait(150);
        QVERIFY(desk.view.form().isEmpty());
        QVERIFY(!desk.view.menu().isEmpty());
        QCOMPARE(desk.told.size(), 1);
    }

    // Somebody else types it first, in another window: whoever has the box open is told, and it closes. And a box that
    // is closed while its code is on its way is told in the corner what came of that.
    void aCodeTypedElsewhereClosesTheBoxAndOneOutAsItsBoxClosesIsTold()
    {
        MadeUpKvm kvm;
        kvm.asksForACode = true;
        kvm.codes = {u"481516"_s};
        OwnDesk desk;
        core::OwnKvm asking = known(kvm, u"Rack KVM"_s);
        asking.twoFactor = true;
        const QString rack = desk.own.add(asking, u"secret"_s).value();
        desk.sitDown();
        QTRY_COMPARE(desk.feed.status().value(rack).errorCode, u"code_needed"_s);

        desk.view.cardAction(rack);
        QVERIFY(!desk.view.form().isEmpty());
        std::optional<bool> taken;
        desk.own.typeCode(rack, u"481516"_s, QString(), QString(),
                          [&taken](const base::Result<void>& said) { taken = said.ok(); });
        QTRY_COMPARE(taken, std::optional<bool>(true));
        QTRY_VERIFY(desk.view.form().isEmpty());
        // (With no word of who: the one who typed it in another window or box is told the same.)
        QCOMPARE(desk.told, QStringList{u"ok: Rack KVM is signed in"_s});

        // Its session is over. The box closed with a code on its way: refused, and told; taken, and told.
        const auto closedWhileOneIsOut = [&](const QString& code) {
            desk.view.cardAction(rack);
            desk.view.signInWithCode(code);
            desk.view.closeForm();
        };
        kvm.forgetsEverySession();
        QTRY_COMPARE(desk.feed.status().value(rack).errorCode, u"code_needed"_s);
        kvm.signInAfterMs = 300;
        closedWhileOneIsOut(u"000000"_s);
        QVERIFY(desk.view.form().isEmpty());
        QCOMPARE(desk.told.size(), 1);
        QTRY_COMPARE(desk.told.size(), 2);
        QVERIFY2(desk.told.constLast().startsWith(u"error: Rack KVM: "_s), qPrintable(desk.told.constLast()));
        QVERIFY(!desk.told.constLast().contains(u"000000"_s));
        closedWhileOneIsOut(u"481516"_s);
        QTRY_COMPARE(desk.told.size(), 3);
        QCOMPARE(desk.told.constLast(), u"ok: Rack KVM is signed in"_s);
        QVERIFY(desk.view.form().isEmpty());

        // The box is for a KVM that was taken off the wall meanwhile: what is typed goes nowhere, it closes, and says
        // so.
        kvm.forgetsEverySession();
        QTRY_COMPARE(desk.feed.status().value(rack).errorCode, u"code_needed"_s);
        desk.view.cardAction(rack);
        QVERIFY(!desk.view.form().isEmpty());
        const int before = kvm.signIns;
        core::OwnKvm moved = *std::ranges::find(desk.own.kvms(), rack, &core::OwnKvm::id);
        moved.user = u"operator"_s;
        QVERIFY(desk.own.change(rack, moved, u"secret"_s).ok());
        desk.view.signInWithCode(u"481516"_s);
        QTRY_VERIFY(desk.view.form().isEmpty());
        QTRY_COMPARE(desk.told.size(), 4);
        QVERIFY2(desk.told.constLast().startsWith(u"error: Rack KVM: "_s), qPrintable(desk.told.constLast()));
        QCOMPARE(kvm.signIns, before);
    }

    // What is typed is the box's own text no longer than it takes to hand it on: the place is given a copy that is its
    // alone, and writes that over (SPEC.md section 8). Shared with the line it was typed in, it would be left as it is.
    void theCodeIsHandedOnAsTextOfItsOwn()
    {
        ToldSource source;
        source.add(u"nas"_s, true, u"auth"_s, u"code_needed"_s);
        core::WallFeed feed(source, 50);
        ui::OnePlace place(source, feed);
        ui::WallView wall;
        ui::ActionsView view;
        ui::UnderWay underWay;
        ui::MachineActions actions(view, wall, place, underWay);
        core::Account account;
        account.role = u"admin"_s;
        actions.enter(account);
        feed.start();
        QTRY_COMPARE(feed.status().size(), 1);
        view.cardAction(u"nas"_s);
        QCOMPARE(view.form().value(u"kind"_s).toString(), u"code"_s);
        const QString typed = u"481516"_s + QString();
        const QString line(typed.constData(), typed.size()); // (its own, as the line's in the box)
        view.signInWithCode(line);
        QCOMPARE(source.codes, QStringList{u"nas:its own"_s});
        QCOMPARE(line, u"481516"_s);
    }

    // One of a server's wall: the code goes to the server, once, for the machine the box was opened for, and what the
    // server says of it is said. It signs in the whole wall there, and the box says so. Whoever may only look has none.
    void theTwoFactorCodeOfAServersKvmGoesToTheServer()
    {
        Pretended pretended;
        pretended.kvmNeedsACode = true;
        {
            Desk viewer(pretended, u"viewer"_s);
            QTRY_VERIFY(viewer.isReady());
            viewer.view.cardAction(u"kvm"_s);
            QVERIFY(viewer.view.form().isEmpty());
            viewer.view.signInWithCode(u"481516"_s);
            QTest::qWait(100);
            QVERIFY(pretended.codesTyped.isEmpty());
        }
        Desk desk(pretended, u"operator"_s, 50);
        QTRY_VERIFY(desk.isReady());
        const auto form = [&desk](const QString& what) { return desk.view.form().value(what); };
        desk.view.cardAction(u"kvm"_s);
        QCOMPARE(form(u"kind"_s).toString(), u"code"_s);
        QCOMPARE(form(u"machine"_s).toString(), u"NAS"_s);
        QVERIFY(!form(u"own"_s).toBool());

        // Not taken: the server's own words, in the box.
        pretended.onCode = [] {
            return Answered{422, R"({"code": "code_refused", "message": "The KVM did not take it."})"};
        };
        desk.view.signInWithCode(u"000000"_s);
        QTRY_COMPARE(form(u"problem"_s).toString(), u"The KVM did not take it."_s);
        QCOMPARE(pretended.codesTyped,
                 (QList<QJsonObject>{{{u"code"_s, u"000000"_s}, {u"target"_s, pretended.markOf(u"kvm"_s)}}}));
        QVERIFY(desk.told.isEmpty());

        // Taken: the box goes, it is told, and the machine is asked after soon.
        pretended.onCode = {};
        desk.view.signInWithCode(u"481516"_s);
        QTRY_VERIFY(desk.view.form().isEmpty());
        QCOMPARE(desk.told, QStringList{u"ok: NAS is signed in"_s});
        QCOMPARE(pretended.codesTyped.size(), 2);
        QTRY_COMPARE(desk.feed.status().value(u"kvm"_s).state, u"online"_s);

        // Taken there, and the server's answer is lost on its way: the box says that it may have been used. The next
        // look says that the KVM is signed in to; the box goes, and does not tell whoever typed it that somebody else
        // did.
        pretended.kvmNeedsACode = true;
        QTRY_COMPARE(desk.feed.status().value(u"kvm"_s).errorCode, u"code_needed"_s);
        pretended.onCode = [] {
            Answered lost;
            lost.hangUp = true;
            return lost;
        };
        desk.view.cardAction(u"kvm"_s);
        desk.view.signInWithCode(u"481516"_s);
        QTRY_VERIFY(!form(u"problem"_s).toString().isEmpty());
        QVERIFY2(form(u"problem"_s).toString().endsWith(u"The code may have been used: type the next one."_s),
                 qPrintable(form(u"problem"_s).toString()));
        pretended.kvmNeedsACode = false;
        QTRY_VERIFY(desk.view.form().isEmpty());
        QCOMPARE(desk.told, (QStringList{u"ok: NAS is signed in"_s, u"ok: NAS is signed in"_s}));

        // Its switch was turned off there meanwhile, its tile points elsewhere, or the right to type it was lost: there
        // is nothing to type into the box any more, which goes, and why is told.
        for (const QString& code : {u"not_offered"_s, u"machine_changed"_s, u"stopped"_s}) {
            pretended.kvmNeedsACode = true;
            QTRY_COMPARE(desk.feed.status().value(u"kvm"_s).errorCode, u"code_needed"_s);
            pretended.onCode = [code] {
                const QJsonObject why{{u"code"_s, code}, {u"message"_s, u"Look at it again."_s}};
                return Answered{409, QJsonDocument(why).toJson()};
            };
            const qsizetype before = desk.told.size();
            desk.view.cardAction(u"kvm"_s);
            QCOMPARE(form(u"kind"_s).toString(), u"code"_s);
            desk.view.signInWithCode(u"481516"_s);
            QTRY_VERIFY(desk.view.form().isEmpty());
            QTRY_COMPARE(desk.told.size(), before + 1);
            QCOMPARE(desk.told.constLast(), u"error: NAS: Look at it again."_s);
            pretended.kvmNeedsACode = false;
            QTRY_COMPARE(desk.feed.status().value(u"kvm"_s).state, u"online"_s);
        }
        // The wall is left with the box open: it goes with it.
        pretended.kvmNeedsACode = true;
        QTRY_COMPARE(desk.feed.status().value(u"kvm"_s).errorCode, u"code_needed"_s);
        desk.view.cardAction(u"kvm"_s);
        QVERIFY(!desk.view.form().isEmpty());
        desk.actions.leave();
        QVERIFY(desk.view.form().isEmpty());
        QVERIFY(pretended.acted.isEmpty());
    }

    // M6 2h: "Show here" on the card of a machine in use elsewhere (a JetKVM whose one viewer somebody else has),
    // of this PC's wall or a server's, asks first, as the page does, and then takes its picture back (act
    // "resume"); done, it says so, and every window that shows it may ask for it again (resumed).
    void showHereAsksFirstThenResumes()
    {
        ToldSource source;
        source.add(u"jet"_s, true, u"busy"_s, u"in_use"_s);
        source.add(u"server-jet"_s, false, u"busy"_s, u"in_use"_s);
        core::WallFeed feed(source, 50);
        ui::OnePlace place(source, feed);
        ui::WallView wall;
        ui::ActionsView view;
        ui::UnderWay underWay;
        ui::MachineActions actions(view, wall, place, underWay);
        QSignalSpy resumed(&actions, &ui::MachineActions::resumed);
        QSignalSpy editAsked(&view, &ui::ActionsView::editAsked);
        feed.start();
        QTRY_COMPARE(feed.status().size(), 2);
        core::Account account;
        account.role = u"admin"_s;
        actions.enter(account);
        for (const QString& machine : {u"jet"_s, u"server-jet"_s}) {
            view.cardAction(machine);
            const QVariantMap question = view.question();
            QCOMPARE(question.value(u"text"_s).toString(), u"Show %1 here?"_s.arg(machine));
            QCOMPARE(question.value(u"warning"_s).toString(),
                     u"Whoever has its console open is disconnected from it."_s);
            QCOMPARE(question.value(u"yes"_s).toString(), u"Show here"_s);
            QTest::qWait(50);
            QVERIFY(!source.actions.contains(machine + u":resume"_s));
            view.answer(true);
            QTRY_VERIFY(source.actions.contains(machine + u":resume"_s));
            QTRY_VERIFY(!resumed.isEmpty() && resumed.last().at(0).toString() == machine);
        }
        QCOMPARE(resumed.size(), 2);
        QCOMPARE(editAsked.size(), 0);
        // A no to the question sends nothing.
        view.cardAction(u"jet"_s);
        view.answer(false);
        QTest::qWait(100);
        QCOMPARE(source.acted, 2);
    }

    // The owner's decision of 2026-11-22: a server's card of this PC's wall that asks whether the computer at its
    // place, which gives a number of its own now, is the server it was added for. Its button asks that once, Yes or No:
    // Yes sends its answer to the card's driver (act "its_server"), which takes that number for the card; No sends
    // nothing. Nothing else of the card's is offered while it asks, and no server's card asks this.
    void aCardThatAsksWhetherItIsItsServerAsksYesOrNo()
    {
        ToldSource source;
        source.add(u"srv"_s, true, u"error"_s, u"another_machine"_s);
        source.status[u"srv"_s].asksItsServer = true;
        source.status[u"srv"_s].askedAbout = u"server:0123456789abcdef0123456789abcdef"_s;
        source.status[u"srv"_s].errorMessage =
            u"The server at this address gives a number of its own now. It says it is: SRV-2200, named db-01.lan."_s;
        source.status[u"srv"_s].saysOfItself = u"It says it is: SRV-2200, named db-01.lan."_s;
        source.status[u"srv"_s].capabilities = QStringList{u"its_server"_s, u"not_its_server"_s};
        source.add(u"server-srv"_s, false, u"error"_s, u"another_machine"_s);
        source.status[u"server-srv"_s].asksItsServer = true;
        core::WallFeed feed(source, 50);
        ui::OnePlace place(source, feed);
        ui::WallView wall;
        ui::ActionsView view;
        ui::UnderWay underWay;
        ui::MachineActions actions(view, wall, place, underWay);
        QSignalSpy editAsked(&view, &ui::ActionsView::editAsked);
        feed.start();
        QTRY_COMPARE(feed.status().size(), 2);
        core::Account account;
        account.role = u"admin"_s;
        actions.enter(account);
        view.cardAction(u"srv"_s);
        const QVariantMap question = view.question();
        QCOMPARE(question.value(u"title"_s).toString(), u"Is it this server?"_s);
        QVERIFY2(question.value(u"text"_s).toString().contains(u"srv"_s),
                 qPrintable(question.value(u"text"_s).toString()));
        QCOMPARE(question.value(u"yes"_s).toString(), u"Yes, it is"_s);
        QCOMPARE(question.value(u"no"_s).toString(), u"No"_s);
        QVERIFY(!question.value(u"warning"_s).toString().isEmpty());
        // (What the computer says of itself, to go by, and nothing of the card's words beside it: review cx2-2, L1;
        // cx2-3, L-d.)
        QCOMPARE(question.value(u"detail"_s).toString(), u"It says it is: SRV-2200, named db-01.lan."_s);
        // The box put away (Esc, the cross, a click beside it): nothing is sent.
        view.answer(false);
        QTest::qWait(100);
        QCOMPARE(source.acted, 0);
        // No, by its button: said to the card's driver, which keeps the card refusing (review cx2-2, M2).
        view.cardAction(u"srv"_s);
        view.answerNo();
        QTRY_VERIFY(source.actions.contains(u"srv:not_its_server"_s));
        QCOMPARE(source.acted, 1);
        QCOMPARE(source.texts.value(u"srv:not_its_server"_s), u"server:0123456789abcdef0123456789abcdef"_s);
        QTest::qWait(200); // (its answer come back: the machine is free again for what is sent next)
        // Yes: its answer goes to the card's driver, of the number the card asked about.
        view.cardAction(u"srv"_s);
        view.answer(true);
        QTRY_VERIFY(source.actions.contains(u"srv:its_server"_s));
        QCOMPARE(source.acted, 2);
        QCOMPARE(source.texts.value(u"srv:its_server"_s), u"server:0123456789abcdef0123456789abcdef"_s);
        // A server's card asks nothing here: its page has its own way.
        view.cardAction(u"server-srv"_s);
        QVERIFY(view.question().isEmpty());
        QCOMPARE(editAsked.size(), 0);
    }

    // (Review cx2-3, M-a.) The box of a card that asks whether the computer at its place is its server stands open, and
    // meanwhile the card stops asking (the computer went off, or a look failed): its No is sent all the same, of the
    // number the box was shown, for the card's driver to judge (a No only ever refuses more). Where it cannot be sent
    // at all (its card cannot be reached, or left the wall), that is said in the corner: the box never closes in
    // silence.
    void aCardsNoIsSentWhateverItsStatusSaysByThen()
    {
        ToldSource source;
        source.add(u"srv"_s, true, u"error"_s, u"another_machine"_s);
        const QString number = u"server:0123456789abcdef0123456789abcdef"_s;
        const auto asks = [&source, number] {
            core::Status& asking = source.status[u"srv"_s];
            asking.state = u"error"_s;
            asking.errorCode = u"another_machine"_s;
            asking.asksItsServer = true;
            asking.askedAbout = number;
            asking.capabilities = QStringList{u"its_server"_s, u"not_its_server"_s};
        };
        asks();
        core::WallFeed feed(source, 50);
        ui::OnePlace place(source, feed);
        ReachesNothing cut(place);
        cut.reachesNothing = false;
        // (Declared before the actions: it ends after them, whose ending may tell a notice.)
        QStringList told;
        ui::WallView wall;
        ui::ActionsView view;
        ui::UnderWay underWay;
        ui::MachineActions actions(view, wall, cut, underWay);
        QObject::connect(view.notices(), &QAbstractItemModel::rowsInserted, &view,
                         [&told, &view](const QModelIndex&, int first, int) {
                             const QModelIndex notice = view.notices()->index(first, 0);
                             told.append(notice.data(ui::Notices::KindRole).toString() + u": "_s +
                                         notice.data(ui::Notices::TextRole).toString());
                         });
        feed.start();
        QTRY_VERIFY(feed.status().value(u"srv"_s).asksItsServer);
        core::Account account;
        account.role = u"admin"_s;
        actions.enter(account);
        view.cardAction(u"srv"_s);
        QCOMPARE(view.question().value(u"title"_s).toString(), u"Is it this server?"_s);
        // The card asks no more: Off, with Power on.
        core::Status off;
        off.state = u"online"_s;
        off.capabilities = QStringList{u"power_on"_s};
        source.status[u"srv"_s] = off;
        QTRY_VERIFY(!feed.status().value(u"srv"_s).asksItsServer);
        view.answerNo();
        QTRY_VERIFY(source.actions.contains(u"srv:not_its_server"_s));
        QCOMPARE(source.acted, 1);
        QCOMPARE(source.texts.value(u"srv:not_its_server"_s), number);
        QTest::qWait(200);
        // Asked again, and its card cannot be reached by the time its No is clicked: nothing is sent, and that is said.
        asks();
        QTRY_VERIFY(feed.status().value(u"srv"_s).asksItsServer);
        view.cardAction(u"srv"_s);
        QCOMPARE(view.question().value(u"title"_s).toString(), u"Is it this server?"_s);
        cut.reachesNothing = true;
        const qsizetype beforeCut = told.size();
        view.answerNo();
        QTRY_VERIFY(told.size() > beforeCut);
        QVERIFY2(told.constLast().startsWith(u"error: "_s) && told.constLast().contains(u"No"_s),
                 qPrintable(told.join(u'\n')));
        QTest::qWait(100);
        QCOMPARE(source.acted, 1);
        cut.reachesNothing = false;
        // ...and its wall does not hand it on (something else is under way on that card): that is said, with what to
        // do.
        view.cardAction(u"srv"_s);
        QCOMPARE(view.question().value(u"title"_s).toString(), u"Is it this server?"_s);
        source.refuses =
            base::Error{"busy", "Something else is being done to srv at this moment. Wait for it to finish."};
        const qsizetype beforeBusy = told.size();
        view.answerNo();
        QTRY_VERIFY(told.size() > beforeBusy && !told.constLast().startsWith(u"working: "_s));
        QVERIFY2(told.constLast().startsWith(u"error: "_s) && told.constLast().contains(u"did not reach its card"_s) &&
                     told.constLast().contains(u"Something else is being done"_s),
                 qPrintable(told.constLast()));
        QCOMPARE(source.acted, 2);
        source.refuses.reset();
        QTest::qWait(200);
        // ...and the card goes from the wall while its box stands open.
        view.cardAction(u"srv"_s);
        QCOMPARE(view.question().value(u"title"_s).toString(), u"Is it this server?"_s);
        source.wall.machines.clear();
        source.status.clear();
        QTRY_VERIFY(feed.machines().isEmpty());
        const qsizetype before = told.size();
        view.answerNo();
        QTRY_VERIFY(told.size() > before);
        QVERIFY2(told.constLast().startsWith(u"error: "_s) && told.constLast().contains(u"No"_s),
                 qPrintable(told.join(u'\n')));
        QTest::qWait(100);
        QCOMPARE(source.acted, 2);
        QVERIFY(view.question().isEmpty());
    }

    void aFailedResumeOpensNothing()
    {
        ToldSource source;
        source.add(u"jet"_s, true, u"busy"_s, u"in_use"_s);
        source.refuses = base::Error{"not_connected", "The JetKVM is taking too long to connect"};
        core::WallFeed feed(source, 50);
        ui::OnePlace place(source, feed);
        ui::WallView wall;
        ui::ActionsView view;
        ui::UnderWay underWay;
        ui::MachineActions actions(view, wall, place, underWay);
        QSignalSpy resumed(&actions, &ui::MachineActions::resumed);
        feed.start();
        QTRY_COMPARE(feed.status().size(), 1);
        core::Account account;
        account.role = u"admin"_s;
        actions.enter(account);
        view.cardAction(u"jet"_s);
        view.answer(true);
        QTRY_COMPARE(source.acted, 1);
        QTRY_VERIFY(view.notices()->count() > 0);
        QTest::qWait(100);
        QCOMPARE(resumed.size(), 0);
    }

    void aRunThatGoesOnKeepsItsMachinesWhereASecondIsRefused()
    {
        // The box for keys is open for two machines while a run of another thing goes on two
        // others, one after the other. (Over the wall, the screens' box keeps that from happening
        // today; nothing here does.)
        Pretended pretended;
        pretended.more = 2;
        pretended.onAction = [](const QJsonObject& action) {
            // The server lost sight of what went to the rack server: it may have been done.
            if (action[u"machine"_s].toString() == u"srv"_s) {
                Answered lost{504,
                              QByteArray("{\"code\": \"timeout\", \"message\": \"Rack server was being changed.\"}")};
                lost.afterMs = 300;
                return lost;
            }
            return late(300);
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"n1"_s});
        desk.view.openPicked();
        desk.view.choose(u"sendKeys"_s);
        QVERIFY(!desk.view.form().isEmpty());
        desk.pick({u"srv"_s, u"n2"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, 0, false);
        QTRY_COMPARE(pretended.acted.size(), 1);

        // The box is sent while that run goes on: not begun, and not asked about first.
        desk.view.sendKeys(u"F5"_s);
        QVERIFY(desk.view.question().isEmpty());

        // The run that goes on is the run it was: its second machine is sent to once the first was
        // answered, and what got no answer is said as what it is and is not offered again.
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.runRows(), (QStringList{u"Rack server: unknown: No answer. It may have been done."_s,
                                              u"Node 2: ok: Shift sent"_s}));
        QCOMPARE(desk.run(u"again"_s), QString());
        QCOMPARE(pretended.acted.size(), 2);
        QCOMPARE(machinesOf(pretended.acted), (QSet<QString>{u"srv"_s, u"n2"_s}));
        // And why the second was not begun was said, as where one is chosen from the menu.
        QCOMPARE(desk.told, QStringList{u"info: \"Wake screen\" is still being done to several machines. Wait for it "
                                        "to finish."_s});
    }

    void aKeyThatIsOnTheWallAndReachesNothingHasNothingAskedOrSent()
    {
        // Every machine is on the wall, and is told of as it is; no key reaches a place.
        Pretended pretended;
        pretended.more = 1;
        CutDesk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        // No menu: neither its saved actions nor whom it can wake are asked for.
        desk.view.open(u"kvm"_s);
        QVERIFY(desk.view.menu().isEmpty());
        // No console: not entered with a pass, and not opened at its door either.
        desk.view.openConsole(u"srv"_s);
        desk.view.openConsole(u"kvm"_s);
        // Nothing from the numbers on a card: nothing sent, nothing under way, nothing told.
        desk.view.showPort(u"kvm"_s, 1);
        QVERIFY(desk.underWay.isEmpty());
        QVERIFY(desk.told.isEmpty());
        // Several that are picked have their menu, and no place is asked for saved actions; a run
        // over them sends nothing, and each of them is refused as one that is not on the wall.
        desk.pick({u"kvm"_s, u"n1"_s});
        desk.view.openPicked();
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"2 KVMs selected"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, -1, false);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(desk.runRows(),
                 (QStringList{u"NAS: bad: Not on the wall any more."_s, u"Node 1: bad: Not on the wall any more."_s}));
        desk.view.closeRun();
        QTest::qWait(200);
        QCOMPARE(pretended.savedAsked, 0);
        QCOMPARE(pretended.wakeAsked, 0);
        QCOMPARE(pretended.consoleAsked, 0);
        QVERIFY(desk.opened.isEmpty());
        QVERIFY(pretended.acted.isEmpty());

        // A menu that was opened while its key reached the server: what is chosen in it once the
        // key reaches nothing goes nowhere, asked about first or not, and nothing holds still for it.
        desk.cut.reachesNothing = false;
        desk.view.open(u"kvm"_s);
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"NAS"_s);
        QTRY_COMPARE(pretended.savedAsked, 1);
        desk.cut.reachesNothing = true;
        desk.view.choose(u"keys:ShiftLeft"_s);
        QVERIFY(!desk.view.busy());
        desk.view.choose(u"power:atx_power"_s);
        QVERIFY(!desk.view.question().isEmpty());
        QVERIFY(desk.view.busy());
        desk.view.answer(true);
        QVERIFY(!desk.view.busy());
        QTest::qWait(200);
        QVERIFY(pretended.acted.isEmpty());
        QVERIFY(desk.underWay.isEmpty());
        QVERIFY(desk.told.isEmpty());
    }

    void aBoxForSeveralThatIsSentWhileARunGoesIsRefusedBeforeItIsAskedAbout()
    {
        // The box for keys is open for two machines while a run of another thing goes on two
        // others, slowly. (Over the wall, the screens' box keeps that from happening today.)
        Pretended pretended;
        pretended.more = 2;
        pretended.onAction = [](const QJsonObject&) { return late(300); };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"n1"_s});
        desk.view.openPicked();
        desk.view.choose(u"sendKeys"_s);
        const QVariantMap box{{u"kind"_s, u"keys"_s}, {u"machine"_s, u"2 KVMs"_s}, {u"problem"_s, QString()}};
        QCOMPARE(desk.view.form(), box);
        desk.pick({u"srv"_s, u"n2"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, 0, false);
        QTRY_COMPARE(pretended.acted.size(), 1);

        // The box is sent while that run goes on: refused there and then, as a row of the menu for
        // several is, and not asked about first. Nothing holds still for it, and what was typed
        // stays in its box.
        desk.view.sendKeys(u"F5"_s);
        QVERIFY(desk.view.question().isEmpty());
        QVERIFY(!desk.view.busy());
        QCOMPARE(desk.told, QStringList{u"info: \"Wake screen\" is still being done to several machines. Wait for it "
                                        "to finish."_s});
        QCOMPARE(desk.view.form(), box);

        // Once that run is over, the same box is asked about, and goes to its own two.
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(pretended.acted.size(), 2);
        desk.view.closeRun();
        desk.view.sendKeys(u"F5"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Send F5 on 2 KVMs?"_s);
        desk.view.answerWith(true, -1, false);
        QTRY_VERIFY(desk.runIsOver());
        QCOMPARE(pretended.acted.size(), 4);
        QCOMPARE(machinesOf(pretended.acted.mid(2)), (QSet<QString>{u"kvm"_s, u"n1"_s}));
    }

    void aQuestionForSeveralThatStoodWhileARunWasSentOnceMoreBeginsNothing()
    {
        // Two machines refuse what is sent to them the first time; and a box for keys is for two
        // others.
        Pretended pretended;
        pretended.more = 3;
        bool refusing = true;
        pretended.onAction = [&refusing](const QJsonObject& action) -> Answered {
            const QString machine = action[u"machine"_s].toString();
            if (refusing && (machine == u"srv"_s || machine == u"n1"_s)) {
                return {400, QByteArray("{\"code\": \"unsupported\", \"message\": \"Not now.\"}")};
            }
            return late(100);
        };
        Desk desk(pretended);
        QTRY_VERIFY(desk.isReady());
        // A run over the two, one after the other a second apart: both refuse.
        desk.pick({u"srv"_s, u"n1"_s});
        desk.view.openPicked();
        desk.view.choose(u"keys:ShiftLeft"_s);
        desk.view.answerWith(true, 1, false);
        QTRY_VERIFY_WITH_TIMEOUT(desk.runIsOver(), 4000);
        QCOMPARE(desk.run(u"again"_s), u"Retry failed"_s);
        QCOMPARE(pretended.acted.size(), 2);

        // The box for the two others is sent, and its question stands.
        desk.pick({u"n2"_s, u"n3"_s});
        desk.view.openPicked();
        desk.view.choose(u"sendKeys"_s);
        desk.view.sendKeys(u"F5"_s);
        QCOMPARE(desk.view.question().value(u"text"_s).toString(), u"Send F5 on 2 KVMs?"_s);

        // What was refused is sent once more meanwhile: the first now, the second a second later.
        refusing = false;
        desk.view.retryRun();
        QTRY_COMPARE(pretended.acted.size(), 3);
        // Yes to the question while that goes on: it begins nothing, and is said; and the run goes
        // on as it was, each of its machines sent where it was before and answered there.
        desk.view.answerWith(true, -1, false);
        QVERIFY(!desk.told.isEmpty());
        QCOMPARE(desk.told.constLast(), u"info: \"Wake screen\" is still being done to several machines. Wait for it "
                                        "to finish."_s);
        QTRY_VERIFY_WITH_TIMEOUT(desk.runIsOver(), 4000);
        QCOMPARE(desk.runRows(), (QStringList{u"Rack server: ok: Shift sent"_s, u"Node 1: ok: Shift sent"_s}));
        QCOMPARE(pretended.acted.size(), 4);
        QCOMPARE(machinesOf(pretended.acted.mid(2)), (QSet<QString>{u"srv"_s, u"n1"_s}));
    }

    // --- each source's word, held where it is sent ---

    void aSavedActionIsNotSentWhereItsMachineIsOfAnotherSourceByThen()
    {
        // Both servers have a saved action "a1", each its own. The menu of a machine is opened
        // while its key reaches the first, and lists the first's; by the time its row is chosen
        // the key reaches the second.
        Pretended first;
        Pretended second;
        second.saved = anotherSavedAction();
        TwoDesk desk(first, second);
        QTRY_VERIFY(desk.isReady());
        desk.view.open(u"kvm"_s);
        QTRY_VERIFY(desk.offers(u"saved:a1"_s));
        desk.routed.sources.insert(u"kvm"_s, u"two"_s);
        desk.view.choose(u"saved:a1"_s);
        QTest::qWait(300);
        // Not to the second, whose "a1" is another action, nor to the first: nothing.
        QVERIFY(second.acted.isEmpty());
        QVERIFY(first.acted.isEmpty());
        QVERIFY(!desk.view.busy());
        QVERIFY(desk.underWay.isEmpty());
        // A row that is no saved action goes where the key reaches now.
        desk.view.open(u"kvm"_s);
        desk.view.choose(u"keys:ShiftLeft"_s);
        QTRY_COMPARE(second.acted.size(), 1);
        QVERIFY(first.acted.isEmpty());
    }

    void aRunOfASavedActionSendsItToNoMachineOfAnotherSource()
    {
        // Two machines of the first are picked, and their saved action chosen; while the question
        // stands, their keys come to reach the second.
        Pretended first;
        first.more = 1;
        Pretended second;
        second.saved = anotherSavedAction();
        TwoDesk desk(first, second);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"n1"_s});
        desk.view.openPicked();
        QTRY_VERIFY(desk.offers(u"saved:a1"_s));
        desk.view.choose(u"saved:a1"_s);
        QVERIFY(!desk.view.question().isEmpty());
        desk.routed.sources.insert(u"kvm"_s, u"two"_s);
        desk.routed.sources.insert(u"n1"_s, u"two"_s);
        desk.view.answerWith(true, -1, false);
        QTRY_VERIFY(desk.runIsOver());
        QTest::qWait(200);
        QVERIFY(second.acted.isEmpty());
        QVERIFY(first.acted.isEmpty());
        const QStringList rows = desk.runRows();
        QCOMPARE(rows.size(), 2);
        for (const QString& row : rows) {
            QVERIFY2(row.contains(u"another place's"_s), qPrintable(row));
        }
    }

    void whatIsAskedOfOneMachineIsItsOwnSourcesWord()
    {
        // Whoever sits here may act at the first source, and not at the second. A machine's menu
        // is opened while its key reaches the first; by the time a row is chosen it reaches the
        // second.
        Pretended first;
        Pretended second;
        TwoDesk desk(first, second);
        desk.actions.enter(u"two"_s, false);
        QTRY_VERIFY(desk.isReady());
        QVERIFY(desk.view.allowed());
        desk.view.open(u"kvm"_s);
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"NAS"_s);
        desk.routed.sources.insert(u"kvm"_s, u"two"_s);
        // Neither asked about, nor sent.
        desk.view.choose(u"power:atx_power"_s);
        QVERIFY(desk.view.question().isEmpty());
        desk.view.choose(u"keys:ShiftLeft"_s);
        // Nor the numbers on its card.
        desk.view.showPort(u"kvm"_s, 1);
        QTest::qWait(300);
        QVERIFY(second.acted.isEmpty());
        QVERIFY(first.acted.isEmpty());
        QVERIFY(desk.underWay.isEmpty());
    }

    void aSignedInConsolePassIsItsOwnSourcesWord()
    {
        // The rack server's controller makes out passes into its console. Whoever sits here may
        // act at the first source only, and the server's key reaches the second.
        Pretended first;
        Pretended second;
        TwoDesk desk(first, second);
        desk.actions.enter(u"two"_s, false);
        desk.routed.sources.insert(u"srv"_s, u"two"_s);
        QTRY_VERIFY(desk.isReady());
        // To the console's door, as whoever may only look is sent: no pass is asked of either.
        desk.view.openConsole(u"srv"_s);
        QTRY_COMPARE(desk.opened.size(), 1);
        QCOMPARE(desk.opened.constFirst(), QUrl(u"https://192.168.1.60/"_s));
        QTest::qWait(200);
        QCOMPARE(first.consoleAsked, 0);
        QCOMPARE(second.consoleAsked, 0);
        // Of the first: entered signed in, by its pass.
        desk.routed.sources.remove(u"srv"_s);
        desk.view.openConsole(u"srv"_s);
        QTRY_COMPARE(first.consoleAsked, 1);
        QCOMPARE(second.consoleAsked, 0);
    }

    void theButtonOnACardIsItsOwnSourcesWord()
    {
        // A KVM of this PC's own wall that refused the sign-in; whoever sits here may act at
        // another source, and not at this PC's.
        ToldSource source;
        source.add(u"refused"_s, true, u"auth"_s, u"auth_failed"_s);
        core::WallFeed feed(source, 50);
        ui::OnePlace place(source, feed);
        Routed routed(place);
        routed.fallback = u"pc"_s;
        ui::WallView wall;
        ui::ActionsView view;
        ui::UnderWay underWay;
        ui::MachineActions actions(view, wall, routed, underWay);
        const QSignalSpy editAsked(&view, &ui::ActionsView::editAsked);
        feed.start();
        QTRY_COMPARE(feed.status().size(), 1);
        actions.enter(u"elsewhere"_s, true);
        actions.enter(u"pc"_s, false);
        QVERIFY(view.allowed());
        view.cardAction(u"refused"_s);
        QCOMPARE(editAsked.count(), 0);
        // This PC's word: it may.
        actions.enter(u"pc"_s, true);
        view.cardAction(u"refused"_s);
        QCOMPARE(editAsked.count(), 1);
        feed.stop();
    }

    void ofThePickedMachinesNoneOfASourceThatLetsNobodyActIsTaken()
    {
        // The wall says of both cards that they may be acted on; the second source's word is that
        // whoever sits here may not.
        Pretended first;
        Pretended second;
        TwoDesk desk(first, second);
        desk.actions.enter(u"two"_s, false);
        desk.routed.sources.insert(u"kvm"_s, u"two"_s);
        QTRY_VERIFY(desk.isReady());
        desk.pick({u"kvm"_s, u"srv"_s});
        QCOMPARE(desk.wall.picked(), 2);
        // The menu of what is picked is the first's machine's own: the second's is not taken.
        desk.view.openPicked();
        QCOMPARE(desk.view.menu().value(u"title"_s).toString(), u"Rack server"_s);
        QTest::qWait(200);
        QCOMPARE(second.savedAsked, 0);
    }
};

QTEST_GUILESS_MAIN(TestMachineActions)
#include "test_machine_actions.moc"
