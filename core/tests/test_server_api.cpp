#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>

#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QUrlQuery>

#include <qkvm/core/firmware_holes.h>
#include <qkvm/core/server_client.h>

#include "stand_in.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using core::testing::Answered;
using core::testing::Asked;
using core::testing::StandIn;

namespace {

// The web app's app/qkvm/api_v1.json, copied as tests/data/api_v1-from.txt says: what a client of
// a qKVM wall may rely on under /api/v1/.
QByteArray theFile()
{
    QFile file(QStringLiteral(QKVM_API_V1));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QJsonObject theApi()
{
    return QJsonDocument::fromJson(theFile()).object();
}

// A source file of this program's, as it is in the tree that was built.
QString sourceOf(const QString& path)
{
    QFile file(QStringLiteral(QKVM_SOURCES) + u'/' + path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

// Whether `value` is of `type` as the file writes a type: "str", "bool", "int", "num", "[str]", or either of two
// ("int|null"). A type the file has that this does not know fits nothing: a request should not carry one.
bool fits(const QJsonValue& value, const QString& type)
{
    if (const QStringList either = type.split(u'|'); either.size() > 1) {
        return std::ranges::any_of(either, [&value](const QString& one) { return fits(value, one); });
    }
    if (type == "null"_L1) {
        return value.isNull();
    }
    if (type == "str"_L1) {
        return value.isString();
    }
    if (type == "bool"_L1) {
        return value.isBool();
    }
    if (type == "num"_L1) {
        return value.isDouble();
    }
    if (type == "int"_L1) {
        return value.isDouble() && value.toDouble() == std::trunc(value.toDouble());
    }
    if (type.startsWith(u'[') && type.endsWith(u']')) {
        const QString each = type.sliced(1, type.size() - 2);
        return value.isArray() &&
               std::ranges::all_of(value.toArray(), [&each](const QJsonValue& one) { return fits(one, each); });
    }
    return false;
}

// A value of a type as the file writes it, for the field of this name: a line of text that says which field it is, a
// list of one, a record of the file's with all its fields. Of either of two types the first, or null (`none`).
QJsonValue madeOf(const QString& type, const QString& field, const QJsonObject& records, bool none)
{
    const QStringList either = type.split(u'|');
    if (none && either.contains(u"null"_s)) {
        return QJsonValue::Null;
    }
    const QString& one = either.constFirst();
    if (one.startsWith(u'[') && one.endsWith(u']')) {
        return QJsonArray{madeOf(one.sliced(1, one.size() - 2), field, records, none)};
    }
    if (records.contains(one)) {
        const QJsonObject fields = records[one].toObject()["fields"_L1].toObject();
        QJsonObject record;
        for (auto of = fields.constBegin(); of != fields.constEnd(); ++of) {
            record[of.key()] = madeOf(of.value().toString(), of.key(), records, none);
        }
        return record;
    }
    // (A type this does not know is said as undefined: a field that is there, and read by nobody.)
    return one != "str"_L1        ? QJsonValue(QJsonValue::Undefined)
           : field == "source"_L1 ? QJsonValue(u"https://example.com/source"_s)
                                  : QJsonValue(u"its "_s + field);
}

// The same of what stands in a query, where every value is written as text.
bool fitsAsWritten(const QString& value, const QString& type)
{
    bool number = false;
    // (An empty one is none: the released server refuses an empty `?target=` on a console, 422, a dead end. The outside
    // review of 0.2.1.)
    if (value.isEmpty()) {
        return false;
    }
    if (type == "int"_L1) {
        static_cast<void>(value.toLongLong(&number));
        return number;
    }
    if (type == "num"_L1) {
        static_cast<void>(value.toDouble(&number));
        return number;
    }
    return type == "str"_L1;
}

// The entry of the file a request is, by its method and its path (each `{id}`, `{stamp}` one part of it); nothing
// where there is none.
std::optional<QJsonObject> promisedFor(const QJsonObject& api, const QByteArray& method, const QString& route)
{
    static const QRegularExpression part(QStringLiteral("\\\\\\{[a-z]+\\\\\\}"));
    for (const auto& one : api["requests"_L1].toArray()) {
        QJsonObject entry = one.toObject();
        if (entry["method"_L1].toString().toLatin1() != method) {
            continue;
        }
        QString pattern = QRegularExpression::escape(entry["path"_L1].toString());
        pattern.replace(part, u"[^/]+"_s);
        if (QRegularExpression(u"\\A"_s + pattern + u"\\z"_s).match(route).hasMatch()) {
            return entry;
        }
    }
    return std::nullopt;
}

// What is amiss with the fields a request sent (`sent`: of its body, or of its query, written) against what the file
// says of them (`said`: its "sends" or "query", with the "fields" it needs and those that are "optional"): a field it
// does not name, one it needs that was left out, one of another type. Empty: nothing.
QStringList amiss(const QHash<QString, QJsonValue>& sent, const QJsonObject& said, bool written)
{
    QStringList found;
    const QJsonObject needed = said["fields"_L1].toObject();
    const QJsonObject optional = said["optional"_L1].toObject();
    for (auto field = needed.constBegin(); field != needed.constEnd(); ++field) {
        if (!sent.contains(field.key())) {
            found.append(u"%1 left out"_s.arg(field.key()));
        }
    }
    for (auto field = sent.constBegin(); field != sent.constEnd(); ++field) {
        const QJsonValue type = needed.contains(field.key()) ? needed[field.key()] : optional[field.key()];
        if (type.isUndefined()) {
            found.append(u"%1 not in the file"_s.arg(field.key()));
        } else if (written ? !fitsAsWritten(field.value().toString(), type.toString())
                           : !fits(field.value(), type.toString())) {
            found.append(u"%1 not of the type %2"_s.arg(field.key(), type.toString()));
        }
    }
    return found;
}

// What is amiss with one request as it came to the stand-in, against the file. Empty: it is in the file as it was sent.
QStringList amissWith(const QJsonObject& api, const Asked& asked)
{
    const qsizetype question = asked.path.indexOf('?');
    const QString route = QString::fromLatin1(question < 0 ? asked.path : asked.path.left(question));
    const std::optional<QJsonObject> promised = promisedFor(api, asked.method, route);
    if (!promised) {
        return {u"no such request in the file"_s};
    }
    QStringList found;
    QHash<QString, QJsonValue> query;
    if (question >= 0) {
        const QUrlQuery items(QString::fromLatin1(asked.path.mid(question + 1)));
        for (const auto& [key, value] : items.queryItems(QUrl::FullyDecoded)) {
            query.insert(key, value);
        }
    }
    if (!query.isEmpty() || promised->contains("query"_L1)) {
        found += amiss(query, (*promised)["query"_L1].toObject(), true);
    }
    // A body of JSON, by the file's "sends"; where it names none, an empty object at the most (`{}`). An image carried
    // to a machine is its bytes, which have no fields.
    if (asked.headers.value("content-type").startsWith("application/json")) {
        const QJsonDocument body = QJsonDocument::fromJson(asked.body);
        if (!body.isObject()) {
            found.append(u"a body that is no JSON object"_s);
        } else {
            QHash<QString, QJsonValue> fields;
            const QJsonObject object = body.object();
            for (auto field = object.constBegin(); field != object.constEnd(); ++field) {
                fields.insert(field.key(), field.value());
            }
            found += amiss(fields, (*promised)["sends"_L1].toObject(), false);
        }
    } else if (promised->contains("sends"_L1)) {
        found.append(u"no body of JSON, where the file names its fields"_s);
    }
    return found;
}

// Every code a server gives, for any request, for every request, or of a device, as the file lists them.
QSet<QString> codesOf(const QJsonObject& api)
{
    QSet<QString> all;
    const auto take = [&all](const QJsonObject& codes) {
        for (auto code = codes.constBegin(); code != codes.constEnd(); ++code) {
            all.insert(code.key());
        }
    };
    take(api["every_request_may"_L1].toObject());
    take(api["device_may"_L1].toObject());
    for (const auto& one : api["requests"_L1].toArray()) {
        take(one.toObject()["codes"_L1].toObject());
    }
    return all;
}

template <typename Answer>
base::Result<Answer> answerTo(const std::function<void(std::function<void(base::Result<Answer>)>)>& ask)
{
    std::optional<base::Result<Answer>> answer;
    ask([&answer](base::Result<Answer> result) { answer = std::move(result); });
    if (!QTest::qWaitFor([&answer] { return answer.has_value(); }, 20000)) {
        return base::Error{"test", "No answer came"};
    }
    return std::move(*answer);
}

} // namespace

// The released API as data (core/tests/data/api_v1.json): every request this program's client of a qKVM
// server can send is one the file promises, with its method, path, query and body fields as they are sent, against a
// server of 0.4.0 (that names its machines) and of an older shape (that names none); and every code of a server's
// that this program waits for, to do something else than say its words, is one the file lists.
class TestServerApi : public QObject {
    Q_OBJECT

private slots:
    void theFileIsTheReleasedOnesCopy()
    {
        const QByteArray file = theFile();
        QVERIFY(!file.isEmpty());
        // (As api_v1-from.txt names it: a copy changed by hand is no longer what the server promises.)
        QCOMPARE(QCryptographicHash::hash(file, QCryptographicHash::Sha256).toHex(),
                 QByteArray("bbffcb497b1fbe4cb01038182e58239d07c26196a8037fc68d36f9fbb13529b1"));
        QCOMPARE(theApi()["api"_L1].toString(), u"v1"_s);
        QVERIFY(theApi()["requests"_L1].toArray().size() > 30);
    }

    void everyRequestTheClientSendsIsInTheReleasedApi_data()
    {
        QTest::addColumn<bool>("named");         // whether the wall names its machines (`target`, 0.4.0)
        QTest::addColumn<bool>("listing");       // whether its media list has a mark (`listed`, 0.3.2)
        QTest::addColumn<QByteArray>("version"); // the version its health says
        // (Two capabilities of two releases, a row of each: the outside re-check of 0.2.1, n3.11. A server of 0.3.2 has
        // the list's mark and names no machine; one before it has neither.)
        QTest::newRow("a server of 0.4.0") << true << true << "0.4.0"_ba;
        QTest::newRow("a server of 0.3.2, before 0.4.0") << false << true << "0.3.2"_ba;
        QTest::newRow("a server before 0.3.2") << false << false << "0.3.1"_ba;
    }

    void everyRequestTheClientSendsIsInTheReleasedApi()
    {
        QFETCH(const bool, named);
        QFETCH(const bool, listing);
        QFETCH(const QByteArray, version);
        const QJsonObject api = theApi();
        QVERIFY(!api.isEmpty());
        const QString mark = named ? u"9f86d081884c7d659a2feaa0c55ad015"_s : QString();
        // Answered as a server answers when it does not have what is asked: in its own shape, so that contact is never
        // lost and every request goes as it is made. Its wall names the machine, where the case says so.
        // (Its version as the case's: a server that says 0.4.0 is sent nothing that names no machine, the outside
        // review of 0.2.1, 3.1.)
        StandIn server([&](const Asked& asked) {
            if (asked.path == "/healthz") {
                return Answered{200, R"({"status": "ok", "version": ")"_ba + version +
                                         R"(", "api": ["v1"], "page": "x", "locked": false})"};
            }
            if (asked.path == "/api/v1/wall") {
                QJsonObject machine{{u"id"_s, u"a b"_s}, {u"name"_s, u"NAS"_s}, {u"host"_s, u"192.168.1.22"_s}};
                if (named) {
                    machine[u"target"_s] = mark;
                }
                return Answered{
                    200, QJsonDocument(QJsonObject{{u"interval"_s, 1}, {u"devices"_s, QJsonArray{machine}}}).toJson()};
            }
            // (How the machines are: a start into BIOS setup has its power read right before it, the seventh re-check
            // of the outside review of 0.2.1, x3.5.)
            if (asked.path == "/api/v1/status") {
                QJsonObject row{{u"state"_s, u"online"_s},
                                {u"atx"_s, QJsonObject{{u"enabled"_s, true}, {u"power"_s, true}}}};
                if (named) {
                    row[u"target"_s] = mark;
                }
                return Answered{200, QJsonDocument(QJsonObject{{u"a b"_s, row}}).toJson()};
            }
            return Answered{404, R"({"code": "not_found", "message": "Unknown"})"};
        });
        core::ServerClient client;
        QVERIFY(client.setAddress(server.address()).ok());
        client.setSession("s1");
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QFile image(folder.filePath(u"tools.img"_s));
        QVERIFY(image.open(QIODevice::WriteOnly));
        image.write(QByteArray(4096, 'i'));
        image.close();

        // Every request the client has, each once and each answered before the next: one added to the client is added
        // here (the end of this case finds every address the client's source writes among those that came).
        int asked = 0;
        int answered = 0;
        const auto noted = [&asked, &answered] {
            ++asked;
            return [&answered](const auto&) { ++answered; };
        };
        const auto came = [&asked, &answered] {
            return QTest::qWaitFor([&asked, &answered] { return answered == asked; }, 20000);
        };
        const QString machine = u"a b"_s;
        client.askHealth(noted());
        QVERIFY(came());
        client.askSession(noted());
        QVERIFY(came());
        client.signIn(u"anna"_s, u"correct horse"_s, u"123456"_s, true, noted());
        QVERIFY(came());
        client.openDisplay("qkvm_" + QByteArray(43, 'k'), noted());
        QVERIFY(came());
        const core::HandoffVerifier verifier = std::move(core::HandoffVerifier::made()).value();
        client.beginHandoff(verifier.challenge(), noted());
        QVERIFY(came());
        core::Handoff begun;
        begun.id = QString(43, u'i');
        client.pollHandoff(begun, verifier, noted());
        QVERIFY(came());
        QVERIFY(answerTo<core::Wall>([&](const auto& told) { client.askWall(told); }).ok());
        client.askStatus(noted());
        QVERIFY(came());
        client.arrange({machine}, noted());
        QVERIFY(came());
        client.askHistory(machine, noted());
        QVERIFY(came());
        client.askHistorySamples(machine, noted());
        QVERIFY(came());
        client.askDeviceActivity(machine, noted());
        QVERIFY(came());
        client.askSnapshot(machine, 480, 0.5, mark, noted());
        QVERIFY(came());
        client.askAlertPicture(machine, u"1764000000"_s, noted());
        QVERIFY(came());
        client.exportWall(u"my own"_s, u"for the file"_s, core::wallFileParts(), noted());
        QVERIFY(came());
        client.exportWall(u"my own"_s, {}, {u"devices"_s}, noted());
        QVERIFY(came());
        client.readFile("{}", u"of the file"_s, noted());
        QVERIFY(came());
        client.takeFile("{}", {}, core::wallFileParts(), noted());
        QVERIFY(came());
        client.askLive(machine, mark, noted());
        QVERIFY(came());
        // Every kind of action, as the menus, the boxes, a run and the large view make them, aimed at the machine as
        // the wall named it: with the computer on screen, as for a KVM of one input, and with neither.
        core::Machine at;
        at.id = machine;
        at.target = mark;
        core::Status onePort;
        onePort.state = u"online"_s;
        core::Status ofThree = onePort;
        ofThree.ports = {core::Port{}, core::Port{}, core::Port{}};
        ofThree.shownPort = 1;
        core::SavedAction saved;
        saved.id = u"a1b2"_s;
        saved.changed = 3;
        core::Action inABatch = core::Action::plain(u"atx_power"_s);
        inABatch.batch = u"run-1"_s;
        core::Action watched = core::Action::plain(u"power_on"_s);
        watched.watching = true;
        // (Asked, as every question for it is, with the power it was asked in.)
        core::Action setup = core::Action::plain(u"bios_setup"_s);
        setup.askedOn = true;
        const QList<std::pair<core::Action, const core::Status*>> actions{
            {core::Action::plain(u"reboot"_s), nullptr},
            {setup, nullptr},
            {inABatch, nullptr},
            {watched, nullptr},
            {core::Action::press(u"ControlLeft,AltLeft,Delete"_s), &ofThree},
            {core::Action::press(u"ShiftLeft"_s), &onePort},
            {core::Action::type(u"shutdown -r now"_s, true), &ofThree},
            {core::Action::type(u"ls"_s, false), &onePort},
            {core::Action::show(2), &ofThree},
            {core::Action::wake(u"00:11:22:aa:bb:cc"_s), nullptr},
            {core::Action::run(saved), &onePort},
        };
        for (const auto& [action, seen] : actions) {
            const std::optional<core::Action> aimed = core::aimed(action, at, seen);
            QVERIFY2(aimed.has_value(), qPrintable(action.kind));
            client.act(machine, *aimed, noted());
            QVERIFY(came());
        }
        client.askSavedActions(noted());
        QVERIFY(came());
        client.askConsole(machine, mark, noted());
        QVERIFY(came());
        client.askWakeTargets(machine, mark, noted());
        QVERIFY(came());
        client.setView(machine, u"health"_s, mark, noted());
        QVERIFY(came());
        client.typeCode(machine, u"123456"_s, mark, QString(), noted());
        QVERIFY(came());
        client.askMedia(machine, mark, noted());
        QVERIFY(came());
        const QString listed = listing ? u"5d41402abc4b2a76b9719d911017c592"_s : QString();
        client.mountMedia(machine,
                          core::MediaMount{u"debian-13.iso"_s, u"NAS"_s, u"flash"_s, true, u"once"_s, true, listed},
                          noted());
        QVERIFY(came());
        client.unmountMedia(machine, u"debian-13.iso"_s, u"NAS"_s, listed, noted());
        QVERIFY(came());
        client.deleteMedia(machine, u"debian-13.iso"_s, u"NAS"_s, listed, noted());
        QVERIFY(came());
        auto file = std::make_unique<QFile>(image.fileName());
        QVERIFY(file->open(QIODevice::ReadOnly));
        const std::function<void()> stop =
            client.uploadMedia(machine, u"tools.img"_s, u"NAS"_s, listed, std::move(file), noted());
        QVERIFY(came());
        client.askUpload(machine, noted());
        QVERIFY(came());
        client.signOut(noted());
        QVERIFY(came());
        // And a machine's live line, which is no question like the others.
        const std::unique_ptr<core::LiveLink> line =
            client.openLive(machine, "p4ss-for-one-line_0123456789", {1280, 20});
        QTRY_COMPARE(server.live.lines, 1);

        // Each as it came, against the file; and the live line's address against its list of WebSockets.
        QStringList wrong;
        for (const Asked& one : std::as_const(server.asked)) {
            if (const QStringList found = amissWith(api, one); !found.isEmpty()) {
                wrong.append(QString::fromLatin1(one.method + ' ' + one.path) + u": "_s + found.join(u"; "_s));
            }
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u"\n"_s)));
        // A server before 0.4.0 is sent none of what 0.4.0 added (`target`, `input`, `one_input`), in a query or a
        // body, whatever the file allows (the outside review of 0.2.1): exactly what 0.2.0 sent it.
        if (!named) {
            QStringList newer;
            for (const Asked& one : std::as_const(server.asked)) {
                const QUrlQuery query(QString::fromLatin1(one.path).section(u'?', 1));
                const QJsonObject body = QJsonDocument::fromJson(one.body).object();
                for (const QString& field : {u"target"_s, u"input"_s, u"one_input"_s}) {
                    if (query.hasQueryItem(field) || body.contains(field)) {
                        newer.append(QString::fromLatin1(one.method + ' ' + one.path) + u": "_s + field);
                    }
                }
            }
            QVERIFY2(newer.isEmpty(), qPrintable(newer.join(u"\n"_s)));
        }
        const QStringList sockets = [&api] {
            QStringList paths;
            for (const auto& one : api["websockets"_L1].toArray()) {
                paths.append(one.toObject()["path"_L1].toString());
            }
            return paths;
        }();
        QCOMPARE(sockets, QStringList{u"/api/v1/devices/{id}/live"_s});
        QCOMPARE(server.live.path, QByteArray("/api/v1/devices/a%20b/live"));
        // (And against a wall that names its machine, what is read of it names it too: the file's 0.4.0 fields were
        // sent, not only allowed.)
        if (named) {
            const QByteArray target = "target=" + mark.toLatin1();
            for (const char* what : {"/snapshot?", "/live?", "/wol?", "/console?", "/media?"}) {
                QVERIFY2(std::ranges::any_of(
                             server.asked,
                             [&](const Asked& one) { return one.path.contains(what) && one.path.contains(target); }),
                         what);
            }
        }
        // Each action, the view and each change of media carry what their question was shown for, whole, as written
        // here (the file has them optional, for older clients: one left out would pass it): the machine (`target`), and
        // of keys, a text and a saved action the input on screen or that the KVM has one, never both; the list's mark
        // with a change picked from it (`listed`). A server before 0.4.0 is sent none of what acts on a machine, nor a
        // way into a console (the outside security review of 0.3.0, 8-F2). (Each written whole, its fields in one
        // order, as what came is: a body left out reads as {}.)
        const auto asWritten = [](const QList<QJsonObject>& bodies) {
            QStringList all;
            for (const QJsonObject& body : bodies) {
                all.append(QString::fromUtf8(QJsonDocument(body).toJson(QJsonDocument::Compact)));
            }
            return all;
        };
        const auto bodiesTo = [&server, &asWritten](const QByteArray& path) {
            QList<QJsonObject> bodies;
            // (Of what sends a body: a list of images is at the same address. Whatever its query: a way into a console
            // names its machine in it.)
            for (const Asked& one : std::as_const(server.asked)) {
                const qsizetype query = one.path.indexOf('?');
                if ((query < 0 ? one.path : one.path.first(query)) == path && one.method != "GET") {
                    bodies.append(QJsonDocument::fromJson(one.body).object());
                }
            }
            return asWritten(bodies);
        };
        const auto shown = [&](QJsonObject body, std::optional<int> input = std::nullopt, bool oneInput = false) {
            body[u"target"_s] = mark;
            if (input) {
                body[u"input"_s] = *input;
            } else if (oneInput) {
                body[u"one_input"_s] = true;
            }
            return body;
        };
        const auto onlyTo040 = [named](const QList<QJsonObject>& bodies) {
            return named ? bodies : QList<QJsonObject>{};
        };
        const QList<QJsonObject> sent{
            shown({{u"action"_s, u"reboot"_s}}),
            shown({{u"action"_s, u"bios_setup"_s}}),
            shown({{u"action"_s, u"atx_power"_s}, {u"batch"_s, u"run-1"_s}}),
            shown({{u"action"_s, u"power_on"_s}, {u"watching"_s, true}}),
            shown({{u"action"_s, u"keys"_s}, {u"keys"_s, u"ControlLeft,AltLeft,Delete"_s}}, 1),
            shown({{u"action"_s, u"keys"_s}, {u"keys"_s, u"ShiftLeft"_s}}, std::nullopt, true),
            shown({{u"action"_s, u"text"_s}, {u"text"_s, u"shutdown -r now"_s}, {u"enter"_s, true}}, 1),
            shown({{u"action"_s, u"text"_s}, {u"text"_s, u"ls"_s}, {u"enter"_s, false}}, std::nullopt, true),
            shown({{u"action"_s, u"port"_s}, {u"port"_s, 2}}),
            shown({{u"action"_s, u"wol"_s}, {u"mac"_s, u"00:11:22:aa:bb:cc"_s}}),
            shown({{u"action"_s, u"custom"_s}, {u"custom_id"_s, u"a1b2"_s}, {u"custom_changed"_s, 3}}, std::nullopt,
                  true),
        };
        QCOMPARE(bodiesTo("/api/v1/devices/a%20b/actions"), asWritten(onlyTo040(sent)));
        QCOMPARE(bodiesTo("/api/v1/devices/a%20b/view"), asWritten(onlyTo040({shown({{u"view"_s, u"health"_s}})})));
        QCOMPARE(bodiesTo("/api/v1/devices/a%20b/code"), asWritten(onlyTo040({shown({{u"code"_s, u"123456"_s}})})));
        QCOMPARE(bodiesTo("/api/v1/devices/a%20b/console"), asWritten(onlyTo040({QJsonObject{}})));
        QCOMPARE(bodiesTo("/api/v1/devices/a%20b/media"), asWritten(onlyTo040({{{u"image"_s, u"debian-13.iso"_s},
                                                                                {u"machine"_s, u"NAS"_s},
                                                                                {u"listed"_s, listed},
                                                                                {u"drive"_s, u"flash"_s},
                                                                                {u"writable"_s, true},
                                                                                {u"boot"_s, u"once"_s},
                                                                                {u"restart"_s, true}}})));
        const QJsonObject unmounted{{u"image"_s, u"debian-13.iso"_s}, {u"machine"_s, u"NAS"_s}, {u"listed"_s, listed}};
        QCOMPARE(bodiesTo("/api/v1/devices/a%20b/media/unmount"), asWritten(onlyTo040({unmounted})));
        QCOMPARE(bodiesTo("/api/v1/devices/a%20b/media/delete"), asWritten(onlyTo040({unmounted})));
        const auto upload = std::ranges::find_if(server.asked, [](const Asked& one) {
            return one.method == "POST" && one.path.startsWith("/api/v1/devices/a%20b/media/upload?");
        });
        QCOMPARE(upload != server.asked.end(), named);
        if (named) {
            const QUrlQuery uploadQuery(QString::fromLatin1(upload->path).section(u'?', 1));
            QCOMPARE(uploadQuery.queryItemValue(u"listed"_s), listed);
        }
        QVERIFY(static_cast<bool>(stop));
        // (Of a server before 0.4.0, what it is was asked before each of those, and nothing else went: the rest of
        // this case, every address of the client, is of one 0.4.0, which is sent each.)
        if (!named) {
            return;
        }

        // And this was every request: each address the client's source writes, of the server and of a machine there,
        // is one of those that came, so that a request added to the client and not to this case fails here.
        const QString source = sourceOf(u"core/src/server_client.cpp"_s);
        QVERIFY(source.contains("ServerClient::ServerClient"_L1));
        static const QRegularExpression ofTheServer(QStringLiteral("u\"((?:api/v1/|healthz)[a-z/_]*)"));
        static const QRegularExpression ofAMachine(QStringLiteral("ofMachine(?:At)?\\(machine, u\"([a-z/_-]+)"));
        QStringList written;
        for (const QRegularExpression& each : {ofTheServer, ofAMachine}) {
            for (const QRegularExpressionMatch& found : each.globalMatch(source)) {
                written.append(found.captured(1));
            }
        }
        written.removeDuplicates();
        // (The way to a machine's own addresses, which each of those below is made with.)
        written.removeAll(u"api/v1/devices/"_s);
        QVERIFY2(written.size() >= 25, qPrintable(written.join(u' ')));
        QSet<QString> routes;
        for (const Asked& one : std::as_const(server.asked)) {
            routes.insert(QString::fromLatin1(one.path).section(u'?', 0, 0));
        }
        QStringList missing;
        for (const QString& one : std::as_const(written)) {
            const QString route =
                one.startsWith("api/"_L1) || one == "healthz"_L1 ? u"/"_s + one : u"/api/v1/devices/a%20b/"_s + one;
            const bool went = routes.contains(route) ||
                              (route.endsWith(u'/') &&
                               std::ranges::any_of(routes, [&](const QString& r) { return r.startsWith(route); }));
            if (!went) {
                missing.append(one);
            }
        }
        QVERIFY2(missing.isEmpty(),
                 qPrintable(u"written in the client and not asked here: "_s + missing.join(u", "_s)));
    }

    // What an administrator is told of a machine's firmware (0.6.0): a row of the status made of the file's own
    // records, every field there and of the type the file says, is read whole, and so is one with null wherever that
    // may stand. A word the file is given another name for, or the program, would be told to nobody, with no sign of it
    // (the merged review of 0.6.0, c-7).
    void whatTheFileSaysOfAFirmwareIsReadWhole()
    {
        const QJsonObject records = theApi()["records"_L1].toObject();
        const QString type = records["status"_L1].toObject()["admin"_L1].toObject()["firmware"_L1].toString();
        QCOMPARE(type, u"known_holes|null"_s);
        const auto fieldsOf = [&records](const QString& record) {
            return records[record].toObject()["fields"_L1].toObject().keys();
        };
        QCOMPARE(fieldsOf(u"known_holes"_s), (QStringList{u"holes"_s, u"how"_s, u"update_to"_s}));
        QCOMPARE(fieldsOf(u"known_hole"_s), (QStringList{u"first"_s, u"id"_s, u"known_as"_s, u"says"_s, u"source"_s}));
        const auto told = [&](bool none) {
            const QJsonObject row{{u"state"_s, u"online"_s}, {u"firmware"_s, madeOf(type, {}, records, none)}};
            const auto all = core::statusFrom(QJsonDocument(QJsonObject{{u"m1"_s, row}}).toJson());
            return all.ok() ? all.value().value(u"m1"_s) : core::Status{};
        };
        const core::Status whole = told(false);
        QVERIFY(whole.saysFirmware && whole.firmware.has_value());
        const auto firmware = whole.firmware.value_or(decltype(whole.firmware)::value_type{});
        QCOMPARE(firmware.updateTo, u"its update_to"_s);
        QCOMPARE(firmware.how, u"its how"_s);
        QCOMPARE(firmware.holes, (QList<core::FirmwareHole>{{u"its id"_s,
                                                             u"its says"_s,
                                                             u"its first"_s,
                                                             {u"its known_as"_s},
                                                             QUrl(u"https://example.com/source"_s)}}));
        // (Null where a field may be it: no version is known without a hole, and nothing is to be done before.)
        const auto row = madeOf(u"known_holes"_s, {}, records, true).toObject();
        const auto said = core::firmwareSaid(row);
        QVERIFY(row["update_to"_L1].isNull() && said.has_value());
        const auto known = said.value_or(decltype(said)::value_type{});
        QCOMPARE(known.updateTo, QString());
        QCOMPARE(known.holes.size(), 1);
        QCOMPARE(known.holes[0].first, QString());
        QCOMPARE(known.holes[0].says, u"its says"_s);
        const core::Status none = told(true);
        QVERIFY(none.saysFirmware && !none.firmware.has_value());
    }

    // Every code of a server's that this program waits for, to do something else than say its words (ask for the wall
    // again, close a box, take it for something that may have been done, ask for something more at a sign-in), is one
    // the released file lists. Those it compares with in the files that read a server's answers are found there, and
    // each is either listed below with where it is used, or named as no code of the API's (the words of a live line's
    // goodbye, this program's own).
    void everyCodeTheProgramTreatsSpeciallyIsOneTheReleasedApiLists()
    {
        const QSet<QString> listed = codesOf(theApi());
        QVERIFY(listed.contains(u"machine_changed"_s) && listed.contains(u"input_changed"_s));
        // Each with where it is treated so.
        const QList<std::pair<QString, QString>> treated{
            {u"machine_changed"_s, u"ServerClient::heardOfAChange, core::notAsSeen, WallFeed, MediaView, MergedWall, "
                                   "LivePicture, MachineActions::told"_s},
            {u"input_changed"_s, u"ServerClient::heardOfAChange, core::notAsSeen, MachineActions::told"_s},
            {u"moved"_s, u"MediaPlace::moved, MediaView"_s},
            {u"changed"_s, u"MachineActions::told"_s},
            {u"timeout"_s, u"ServerClient::mayHaveBeenDone"_s},
            {u"dropped"_s, u"ServerClient::mayHaveBeenDone"_s},
            {u"internal"_s, u"ServerClient::mayHaveBeenDone and saidNothing, BrowserSignIn"_s},
            {u"busy"_s, u"BrowserSignIn"_s},
            {u"rate_limited"_s, u"ServerClient::beginHandoff and pollHandoff"_s},
            {u"no_stream"_s, u"WallFeed (a stream being woken)"_s},
            {u"no_live"_s, u"LivePicture (isANo), MergedWall"_s},
            {u"in_use"_s, u"LivePicture (isANo), MergedWall"_s},
            {u"not_found"_s, u"LivePicture (isANo), DetailsView, BrowserSignIn"_s},
            {u"not_allowed"_s, u"LivePicture (isANo), DetailsView"_s},
            {u"forbidden"_s, u"LivePicture (isANo), DetailsView"_s},
            {u"no_picture"_s, u"DetailsView (the picture of an alert)"_s},
            {u"unauthorized"_s, u"DetailsView"_s},
            {u"totp_required"_s, u"DetailsView"_s},
            {u"suspended"_s, u"DetailsView"_s},
            {u"name_required"_s, u"ServerSource (the sign-in)"_s},
            {u"code_required"_s, u"ServerSource (the sign-in)"_s},
            {u"passphrase_needed"_s, u"FilesView"_s},
            {u"invalid"_s, u"MachineActions::told"_s},
            {u"another_machine"_s, u"cardWayOf (a status row's code)"_s},
            {u"cert_mismatch"_s, u"cardWayOf (a status row's code)"_s},
            {u"code_needed"_s, u"cardWayOf and cardFor (a status row's code), AlertsView"_s},
            {u"not_offered"_s, u"MachineActions::toldOfTheCode"_s},
            {u"stopped"_s, u"MachineActions::toldOfTheCode"_s},
        };
        QStringList unlisted;
        QSet<QString> named;
        for (const auto& [code, where] : treated) {
            named.insert(code);
            if (!listed.contains(code)) {
                unlisted.append(code + u" (" + where + u')');
            }
        }
        QVERIFY2(unlisted.isEmpty(), qPrintable(u"not in the released file: "_s + unlisted.join(u", "_s)));
        // No code of the API's: a live line's goodbyes (said on the line, not as the answer of a request), and this
        // program's own words for what it finds itself.
        // (And "not_through": a JetKVM of this PC's own wall whose video does not come through to it, its driver's
        // word.)
        const QSet<QString> noCodeOfTheApi{u"gone"_s,        u"signed_out"_s, u"unconfirmed"_s, u"flooding"_s,
                                           u"bad_message"_s, u"live_form"_s,  u"not_through"_s};
        static const QRegularExpression compared(QStringLiteral("[cC]ode(?:\\(\\))?\\s*[!=]=\\s*u?\"([a-z_]+)\""));
        QStringList unaccounted;
        for (const QString& path :
             {u"core/src/server_client.cpp"_s, u"core/src/server_types.cpp"_s, u"core/src/wall_feed.cpp"_s,
              u"ui/media_view.cpp"_s, u"ui/machine_actions.cpp"_s, u"ui/bulk_run.cpp"_s, u"ui/merged_wall.cpp"_s,
              u"ui/live_picture.cpp"_s, u"ui/details_view.cpp"_s, u"ui/server_source.cpp"_s, u"ui/server_session.cpp"_s,
              u"ui/browser_sign_in.cpp"_s, u"ui/files_view.cpp"_s, u"ui/control.cpp"_s, u"ui/wall_cards.cpp"_s}) {
            const QString source = sourceOf(path);
            QVERIFY2(!source.isEmpty(), qPrintable(path));
            for (const QRegularExpressionMatch& found : compared.globalMatch(source)) {
                const QString code = found.captured(1);
                if (!named.contains(code) && !noCodeOfTheApi.contains(code)) {
                    unaccounted.append(code + u" (" + path + u')');
                }
            }
        }
        unaccounted.removeDuplicates();
        QVERIFY2(unaccounted.isEmpty(),
                 qPrintable(u"compared with, and neither listed here nor no code of the API: "_s +
                            unaccounted.join(u", "_s)));
    }
};

QTEST_GUILESS_MAIN(TestServerApi)
#include "test_server_api.moc"
