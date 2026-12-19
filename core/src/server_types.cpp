#include <qkvm/core/server_types.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <utility>

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QUrlQuery>

#include <qkvm/core/kvmd_answers.h>
#include <qkvm/core/wiped.h>

using namespace Qt::StringLiterals;

namespace qkvm::core {

namespace {

base::Error notUnderstood()
{
    return {"bad_answer", "The server answered in a way this program does not understand."};
}

// A text of the server's, never longer than a card or a sentence can be.
QString text(const QJsonValue& value)
{
    return value.isString() ? value.toString().left(longestText) : QString();
}

std::optional<bool> flag(const QJsonValue& value)
{
    return value.isBool() ? std::optional<bool>(value.toBool()) : std::nullopt;
}

std::optional<double> number(const QJsonValue& value)
{
    return value.isDouble() ? std::optional<double>(value.toDouble()) : std::nullopt;
}

// A whole number within what the program can use, or nothing.
int whole(const QJsonValue& value, int least, int most)
{
    if (!value.isDouble()) {
        return 0;
    }
    const double is = value.toDouble();
    return is >= least && is <= most ? static_cast<int>(is) : 0;
}

base::Result<QJsonObject> objectFrom(const QByteArray& answer, qsizetype largest = largestAnswerBytes)
{
    if (answer.size() > largest) {
        return base::Error{"too_large", "The server's answer is larger than this program takes."};
    }
    const QJsonDocument document = QJsonDocument::fromJson(answer);
    if (!document.isObject()) {
        return notUnderstood();
    }
    return document.object();
}

std::optional<Account> accountFrom(const QJsonValue& value)
{
    if (!value.isObject()) {
        return std::nullopt;
    }
    const QJsonObject said = value.toObject();
    Account account;
    account.id = text(said["id"_L1]);
    account.name = text(said["name"_L1]);
    account.role = text(said["role"_L1]);
    account.isDisplay = said["token"_L1].toBool();
    account.mustEnroll = said["must_enroll"_L1].toBool();
    // A role the program does not know is the least of them: it may look.
    if (account.role != "admin"_L1 && account.role != "operator"_L1) {
        account.role = u"viewer"_s;
    }
    return account.id.isEmpty() ? std::nullopt : std::optional<Account>(account);
}

// A text of the device's, of what it says of an image, as one plain line: what does not print is a blank.
QString line(const QJsonValue& value, qsizetype longest = 200)
{
    return value.isString() ? kvmd::plain(value, longest) : QString();
}

// A plain yes, and only that.
bool yes(const QJsonValue& value)
{
    return value.isBool() && value.toBool();
}

ServerReadings readingsFrom(const QJsonObject& said)
{
    ServerReadings readings;
    readings.health = text(said["health"_L1]);
    readings.locator = flag(said["locator"_L1]);
    const QJsonArray fans = said["fans"_L1].toArray();
    for (const auto& value : fans) {
        const QJsonObject fan = value.toObject();
        ++readings.fans;
        readings.fansRunning += fan["reading"_L1].toDouble() > 0 ? 1 : 0;
        readings.fansNotWell += fan["ok"_L1].toBool(true) ? 0 : 1;
    }
    readings.processor = text(said["processor"_L1]);
    readings.processors = whole(said["processors"_L1], 0, 1024);
    readings.memoryGib = number(said["memory_gib"_L1]);
    readings.noScreen = text(said["no_screen"_L1]);
    // A PC with Intel AMT: its tile's view, only where it is one of the three.
    const QJsonObject amt = said["amt"_L1].toObject();
    if (const QString view = text(amt["view"_L1]); isAmtView(view)) {
        readings.amtView = view;
    }
    // (0.4.0) And its power in its own word, where "On" or "Off" is not all of it, as the page's tile says it (app.js,
    // powerWord: of a PC with Intel AMT alone, which alone has `amt`); what to make of a shutdown that is late; and
    // that it is reached over plain HTTP. statusOf takes the word and the late shutdown back where the machine is off.
    if (said["amt"_L1].isObject()) {
        // ("Off" kept: its panel says it where its power board says nothing, as the page's does; the outside review of
        // 0.4.0's AMT tile, F3.)
        if (const QString word = line(said["power"_L1], 64); word != "On"_L1) {
            readings.powerWord = word;
        }
        readings.powerLate = line(amt["shutdown"_L1], 400);
        readings.overPlainHttp = yes(amt["plain"_L1]);
    }
    return readings;
}

std::optional<QStringList> capabilitiesFrom(const QJsonObject& said)
{
    if (!said.contains("can"_L1)) {
        return std::nullopt;
    }
    const QJsonValue value = said["can"_L1];
    QStringList result;
    if (!value.isArray() || value.toArray().size() > 64) {
        return result;
    }
    for (const auto& item : value.toArray()) {
        if (!item.isString() || item.toString().isEmpty() || item.toString().size() > 64) {
            return QStringList{};
        }
        if (!result.contains(item.toString())) {
            result.append(item.toString());
        }
    }
    return result;
}

// A count of bytes, where it is one.
std::optional<qint64> bytes(const QJsonValue& value)
{
    const std::optional<double> is = number(value);
    return is && *is >= 0 && *is < 9e15 ? std::optional<qint64>(static_cast<qint64>(*is)) : std::nullopt;
}

// Of a list of the server's words, those it may say there, each once, in its order.
QStringList wordsOf(const QJsonValue& value, std::initializer_list<QLatin1StringView> known)
{
    QStringList kept;
    const QJsonArray said = value.toArray();
    for (qsizetype index = 0; index < said.size() && index < 16; ++index) {
        const QString word = said.at(index).toString();
        if (std::ranges::find(known, word) != known.end() && !kept.contains(word)) {
            kept.append(word);
        }
    }
    return kept;
}

// Sentences of the server's, as many as a box can say.
QStringList sentencesOf(const QJsonValue& value)
{
    QStringList kept;
    const QJsonArray said = value.toArray();
    for (qsizetype index = 0; index < said.size() && index < 20; ++index) {
        if (const QString sentence = line(said.at(index), 600); !sentence.isEmpty()) {
            kept.append(sentence);
        }
    }
    return kept;
}

// An image's id as the server listed it, to be sent back as it came: none where it is no text, or is longer than the
// server takes one (300, its UnmountIn and DeleteIn), which cut short could be the beginning of another image's.
QString imageIdOf(const QJsonValue& value)
{
    const QString id = value.isString() ? value.toString() : QString();
    return id.size() <= 300 ? id : QString();
}

// What is in a machine's virtual drive: nothing where it is null or not said; what an object says, whatever its name
// says (the web's page takes any object as mounted: app.js, mountedText); and anything else is there and cannot be
// read, which is never taken for nothing (the outside security review of 0.3.0, 8-F4: a word or a number there, or an
// object of no name, was nothing mounted).
base::Result<std::optional<MountedMedia>> mountedFrom(const QJsonValue& value)
{
    if (value.isUndefined() || value.isNull()) {
        return std::optional<MountedMedia>();
    }
    if (!value.isObject()) {
        return notUnderstood();
    }
    const QJsonObject said = value.toObject();
    MountedMedia media;
    media.name = line(said["name"_L1]);
    media.drive = line(said["drive"_L1], 16);
    // (Its id goes back to the server as it came: an unmount names it. One longer than the server takes is none
    // of its, and is never cut short: that could name another image.)
    media.image = imageIdOf(said["image"_L1]);
    media.where = line(said["where"_L1]);
    media.readOnly = said["read_only"_L1].isBool() && said["read_only"_L1].toBool();
    media.first = flag(said["first"_L1]);
    media.by = line(said["by"_L1], 80);
    if (const std::optional<double> at = number(said["at"_L1]); at && *at >= 0 && *at < 1e11) {
        media.at = static_cast<qint64>(*at);
    }
    media.sha256 = line(said["sha256"_L1], 64);
    return std::optional(media);
}

// The upload under way to a machine, by the same rule: none where null or not said, an object whatever its name says,
// and anything else cannot be read (8-F4).
base::Result<std::optional<MediaUploading>> uploadingOf(const QJsonValue& value)
{
    if (value.isUndefined() || value.isNull()) {
        return std::optional<MediaUploading>();
    }
    if (!value.isObject()) {
        return notUnderstood();
    }
    const QJsonObject said = value.toObject();
    MediaUploading up;
    up.name = line(said["name"_L1]);
    up.size = bytes(said["size"_L1]).value_or(0);
    up.sent = std::clamp<qint64>(bytes(said["sent"_L1]).value_or(0), 0, up.size);
    up.by = line(said["by"_L1], 80);
    return std::optional(up);
}

// One machine's status; none where a part of it is there and cannot be read (what is in its drive: 8-F4).
std::optional<Status> statusOf(const QJsonObject& said)
{
    Status status;
    status.capabilities = capabilitiesFrom(said);
    if (const QString state = text(said["state"_L1]); !state.isEmpty()) {
        status.state = state;
    }
    if (const QJsonObject error = said["error"_L1].toObject(); !error.isEmpty()) {
        status.errorCode = text(error["code"_L1]);
        status.errorMessage = text(error["message"_L1]);
    }
    // (Up to 4e9 said, past what an int holds: no more than its most is read, some 68 years. Cast as it was, it was out
    // of range: the outside security review of 0.3.0, 8-F5.)
    if (const std::optional<double> ago = number(said["last_seen_ago"_L1]); ago && *ago >= 0 && *ago < 4e9) {
        status.lastSeenSecondsAgo = static_cast<int>(std::min(*ago, double{std::numeric_limits<int>::max()}));
    }
    // Only a server's status says "picture", and says false.
    status.hasPicture = said["picture"_L1].toBool(true);
    status.hasScreen = said["screen"_L1].toBool(false);

    const QJsonObject video = said["video"_L1].toObject();
    status.signal = flag(video["signal"_L1]);
    status.width = whole(video["width"_L1], 1, 100000);
    status.height = whole(video["height"_L1], 1, 100000);

    const QJsonObject atx = said["atx"_L1].toObject();
    status.powerIsKnown = atx["enabled"_L1].toBool();
    status.power = flag(atx["power"_L1]);
    // (0.3.2: why the board is no witness of the power, only where there is something to say. Both, or neither.)
    if (const QJsonObject note = atx["note"_L1].toObject(); status.powerIsKnown && !note.isEmpty()) {
        const QString code = line(note["code"_L1], 64);
        const QString message = line(note["message"_L1], 400);
        if (!code.isEmpty() && !message.isEmpty()) {
            status.powerNoteCode = code;
            status.powerNote = message;
        }
    }
    status.keyboard = flag(said["usb"_L1].toObject()["keyboard"_L1]);
    status.temperature = number(said["health"_L1].toObject()["temp"_L1]);
    status.model = text(said["about"_L1].toObject()["model"_L1]);
    status.version = text(said["about"_L1].toObject()["version"_L1]);
    status.opensSignedIn = said["console"_L1].toBool(false);

    const QJsonValue portsSaid = said["ports"_L1];
    const QJsonObject ports = portsSaid.toObject();
    const QJsonArray list = ports["list"_L1].toArray();
    // (Of objects, each: an entry that is none says an input this program cannot read, and is no input made up of
    // defaults; the outside re-check of 0.2.1, 3.10.)
    if (list.size() >= 2 && list.size() <= 64 &&
        std::ranges::all_of(list, [](const QJsonValue& value) { return value.isObject(); })) {
        for (const auto& value : list) {
            const QJsonObject port = value.toObject();
            status.ports.append(Port{text(port["name"_L1]), flag(port["signal"_L1]) == std::optional<bool>(false)});
        }
        const int shown = ports["active"_L1].isDouble() ? ports["active"_L1].toInt(-1) : -1;
        status.shownPort = shown >= 0 && shown < status.ports.size() ? shown : -1;
    }
    // (Not said, null or false: no switch. Anything else that is no list read above says a switch this program cannot
    // read, never one input: the outside review of 0.2.1, 3.10.)
    status.portsUnreadable =
        status.ports.isEmpty() && !portsSaid.isUndefined() && !portsSaid.isNull() && portsSaid != QJsonValue(false);
    // (0.4.0, only a plain yes.)
    status.severalInputs = said["several_inputs"_L1].toBool();
    // (0.4.0) The machine the row was found at, read as the wall's `target` is (wallFrom): not said, or null, none; in
    // any other shape than the server makes it in, unknownMark, which is no machine's.
    if (const QJsonValue target = said["target"_L1]; !target.isUndefined() && !target.isNull()) {
        status.target =
            target.isString() && isListedMark(target.toString()) ? target.toString() : QString::fromLatin1(unknownMark);
    }

    if (const QJsonValue server = said["server"_L1]; server.isObject()) {
        status.server = readingsFrom(server.toObject());
        // (Off is "Off", whatever the word: a PC hibernating is off, app.js powerWord. And a shutdown is late no more:
        // a sentence that says it is still on, left in a status that says it is off, is not said beside it; the
        // outside review of 0.4.0's AMT tile, F3. So too where the board says nothing of its power and the server's
        // own word for it is Off: the outside review of 0.4.0, F2.)
        if (status.power == std::optional<bool>(false)) {
            status.server->powerWord.clear();
            status.server->powerLate.clear();
        } else if (!status.power && status.server->powerWord == "Off"_L1) {
            status.server->powerLate.clear();
        }
    }
    // A Fingerbot paired with the KVM: its battery as a percentage, and low only where that is known (the server's
    // `low` is null without one).
    if (const QJsonValue bot = said["fingerbot"_L1]; bot.isObject()) {
        Fingerbot fingerbot;
        if (const QJsonValue battery = bot["battery"_L1];
            battery.isDouble() && battery.toDouble() >= 0 && battery.toDouble() <= 100) {
            fingerbot.battery = static_cast<int>(std::lround(battery.toDouble()));
        }
        fingerbot.low = fingerbot.battery.has_value() && bot["low"_L1].isBool() && bot["low"_L1].toBool();
        status.fingerbot = fingerbot;
    }
    const base::Result<std::optional<MountedMedia>> media = mountedFrom(said["media"_L1]);
    if (!media) {
        return std::nullopt;
    }
    status.media = media.value();
    return status;
}

} // namespace

base::Result<Health> healthFrom(const QByteArray& answer)
{
    // Longer than a QKVM's word of itself, or no object at all: what answered is no QKVM.
    const QJsonObject said =
        answer.size() > largestHealthBytes ? QJsonObject() : QJsonDocument::fromJson(answer).object();
    if (said["status"_L1].toString() != "ok"_L1 || !said["api"_L1].isArray()) {
        return notUnderstood();
    }
    Health health;
    // (A text, and shown as one line: a number where the version belongs is not read as one. Nor a text that has to be
    // cut or cleaned to be one: what is read is what was said, the seventh re-check of the outside review of 0.2.1,
    // w3.1, where "0.4.0" with a space before it, or a damaged one cut back to numbers that read, read as 0.4.0.)
    health.versionSaid = said.contains("version"_L1);
    if (const QJsonValue version = said["version"_L1];
        version.isString() && kvmd::plain(version, longestVersion) == version.toString()) {
        health.version = version.toString();
    }
    // What it lists is compared and may be shown in a sentence: only what is written as a version.
    static const QRegularExpression isVersion(u"\\Av[0-9]{1,4}\\z"_s);
    const QJsonArray apis = said["api"_L1].toArray();
    for (qsizetype index = 0; index < apis.size() && index < mostApis; ++index) {
        const QString api = apis.at(index).toString();
        if (isVersion.match(api).hasMatch() && !health.apis.contains(api)) {
            health.apis.append(api);
        }
    }
    // (Only a plain yes is one.)
    health.locked = said["locked"_L1].toBool();
    return health;
}

base::Result<Session> sessionFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    const QJsonObject& is = said.value();
    if (!is["initialized"_L1].isBool() || !is["authenticated"_L1].isBool()) {
        return notUnderstood();
    }
    Session session;
    session.setUp = is["initialized"_L1].toBool();
    session.asksName = is["ask_name"_L1].toBool();
    if (is["authenticated"_L1].toBool()) {
        session.account = accountFrom(is["user"_L1]);
        if (!session.account) {
            return notUnderstood();
        }
    }
    return session;
}

base::Result<Account> accountFromSignIn(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    const std::optional<Account> account = accountFrom(said.value()["user"_L1]);
    if (!account) {
        return notUnderstood();
    }
    return *account;
}

base::Result<Wall> wallFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    const QJsonObject& is = said.value();
    if (!is["devices"_L1].isArray()) {
        return notUnderstood();
    }
    const QJsonArray devices = is["devices"_L1].toArray();
    if (devices.size() > mostMachines) {
        return base::Error{"too_large", "The server lists more machines than this program shows."};
    }
    Wall wall;
    // A pace the server names is kept within what makes sense on a wall: never faster than four a
    // second, never slower than one a minute.
    wall.everySeconds = std::clamp(is["interval"_L1].toDouble(1), 0.25, 60.0);
    wall.liveForm = is["live"_L1].toInt();
    // Each tile's id is what everything asked of its machine goes by: a wall that names two alike (or one longer than
    // any this program keeps, which cut short would be another's) is not understood, rather than one card taking
    // what is the other's (the outside review of 0.2.1, 3.5).
    QSet<QString> ids;
    for (const auto& value : devices) {
        const QJsonObject device = value.toObject();
        Machine machine;
        machine.capabilities = capabilitiesFrom(device);
        machine.id = device["id"_L1].toString();
        if (machine.id.size() > longestText || ids.contains(machine.id)) {
            return notUnderstood();
        }
        ids.insert(machine.id);
        machine.name = text(device["name"_L1]);
        machine.host = text(device["host"_L1]);
        machine.kind = text(device["kind"_L1]);
        machine.group = text(device["group"_L1]);
        machine.hasPicture = device["picture"_L1].toBool(true);
        machine.page = webAddress(device["open_url"_L1].toString());
        // (0.4.0) Where else it is opened, held to what each link may be (openInFrom); none where it lists none.
        machine.openIn = openInFrom(device["open_in"_L1]);
        // A PC with Intel AMT: its view, where the server says one, and a word of a view this program does not have
        // is its first. Said with none (an older server: 0.2.2 has no views), it has none.
        if (const QJsonValue view = device["amt_view"_L1]; machine.kind == "amt"_L1 && view.isString()) {
            machine.amtView = isAmtView(text(view)) ? text(view) : u"stills"_s;
        }
        // No id, or "." or "..": in the address of what is asked of it (ServerClient::ofMachine) those are no machine's
        // but a step to another of the server's own addresses (the outside security review of 0.3.0, 8-F3).
        if (machine.id.isEmpty() || machine.id == "."_L1 || machine.id == ".."_L1) {
            return notUnderstood();
        }
        // (0.4.0) The machine the tile is at, which goes back with what is asked of it. Not said, or null: none, as a
        // server before 0.4.0. In any other shape than the server makes it in (a later server's, say): unknownMark,
        // which refuses what is asked of that machine, and of no other (the fresh review of the 0.4.0 manners, L5).
        if (const QJsonValue target = device["target"_L1]; !target.isUndefined() && !target.isNull()) {
            machine.target = target.isString() && isListedMark(target.toString()) ? target.toString()
                                                                                  : QString::fromLatin1(unknownMark);
        }
        wall.machines.append(machine);
    }
    return wall;
}

base::Result<QHash<QString, Status>> statusFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    if (said.value().size() > mostMachines) {
        return base::Error{"too_large", "The server lists more machines than this program shows."};
    }
    QHash<QString, Status> all;
    for (auto entry = said.value().begin(); entry != said.value().end(); ++entry) {
        if (!entry.value().isObject()) {
            return notUnderstood();
        }
        // (By the same rule as the wall's ids: one longer is no tile's, and is not cut short into another's: the
        // outside review of 0.2.1, 3.5.)
        if (entry.key().size() > longestText) {
            continue;
        }
        const std::optional<Status> status = statusOf(entry.value().toObject());
        if (!status) {
            return notUnderstood();
        }
        all.insert(entry.key(), *status);
    }
    return all;
}

base::Result<Snapshot> snapshotFrom(QByteArray answer, const QByteArray& kind, const QByteArray& signal)
{
    // How a JPEG and a PNG begin, as the engine tells its two kinds of still apart. (Which of
    // the two it says and which it is need not be the same one: the engine goes by how it
    // begins.)
    static constexpr QByteArrayView jpegBegins("\xFF\xD8");
    static constexpr QByteArrayView pngBegins("\x89PNG\r\n\x1A\n");
    const qsizetype more = kind.indexOf(';');
    const QByteArray said = (more < 0 ? kind : kind.first(more)).trimmed().toLower();
    const bool saysSo = said == "image/jpeg" || said == "image/png";
    if (!saysSo || (!answer.startsWith(jpegBegins) && !answer.startsWith(pngBegins))) {
        return notUnderstood();
    }
    Snapshot snapshot;
    snapshot.picture = std::move(answer);
    snapshot.signal = signal != "0";
    return snapshot;
}

base::Result<QList<SavedAction>> savedActionsFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    if (!said.value()["actions"_L1].isArray()) {
        return notUnderstood();
    }
    const QJsonArray actions = said.value()["actions"_L1].toArray();
    if (actions.size() > mostSavedActions) {
        return base::Error{"too_large", "The server lists more saved actions than this program shows."};
    }
    // What an action is known by goes back to the server in a question: only what the server makes.
    static const QRegularExpression isId(u"^[A-Za-z0-9_-]{1,32}$"_s);
    QList<SavedAction> all;
    for (const auto& value : actions) {
        const QJsonObject action = value.toObject();
        SavedAction saved;
        saved.id = text(action["id"_L1]);
        saved.name = text(action["name"_L1]);
        const QString kind = text(action["kind"_L1]);
        if (!isId.match(saved.id).hasMatch() || saved.name.isEmpty() || (kind != "keys"_L1 && kind != "text"_L1)) {
            return notUnderstood();
        }
        saved.types = kind == "text"_L1;
        saved.keys = saved.types ? QString() : text(action["keys"_L1]);
        saved.enter = saved.types && action["enter"_L1].toBool();
        saved.danger = action["danger"_L1].toBool();
        saved.changed = whole(action["changed"_L1], 0, std::numeric_limits<int>::max());
        all.append(saved);
    }
    return all;
}

base::Result<QList<WakeTarget>> wakeTargetsFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    if (!said.value()["targets"_L1].isArray()) {
        return notUnderstood();
    }
    const QJsonArray targets = said.value()["targets"_L1].toArray();
    if (targets.size() > mostWakeTargets) {
        return base::Error{"too_large", "The server lists more computers to wake than this program shows."};
    }
    // An address goes back to the server in a question, as it came: only what is one.
    static const QRegularExpression isMac(u"^[0-9A-Fa-f]{2}([:-][0-9A-Fa-f]{2}){5}$"_s);
    QList<WakeTarget> all;
    for (const auto& value : targets) {
        const QJsonObject target = value.toObject();
        WakeTarget one{text(target["name"_L1]), text(target["mac"_L1])};
        if (!isMac.match(one.mac).hasMatch()) {
            return notUnderstood();
        }
        all.append(one);
    }
    return all;
}

bool supports(const Machine& machine, const Status* status, const QString& ability)
{
    const auto& capabilities = status != nullptr && status->capabilities ? status->capabilities : machine.capabilities;
    return !capabilities || capabilities->contains(ability);
}

bool isAmtView(const QString& word)
{
    return word == "health"_L1 || word == "stills"_L1 || word == "live"_L1;
}

QString amtViewOf(const Machine& machine, const Status* status)
{
    if (machine.kind != "amt"_L1) {
        return {};
    }
    // (The status's is the fresher: another window or browser may have changed it.)
    if (status != nullptr && status->server && isAmtView(status->server->amtView)) {
        return status->server->amtView;
    }
    // (Where the server said none, it has no views: none is offered or said, b11.)
    return isAmtView(machine.amtView) ? machine.amtView : QString();
}

QString pictureOf(const Machine& machine)
{
    return machine.target + u'\n' + machine.ownMark + u'\n' + machine.host;
}

bool hasAScreenToShow(const Machine& machine, const Status* status)
{
    const bool hasOne = machine.hasPicture || (status != nullptr && status->hasScreen);
    return hasOne && amtViewOf(machine, status) != "health"_L1;
}

void readStill(Snapshot& snapshot, const QByteArray& still, const QByteArray& age)
{
    snapshot.still = still.trimmed() == "1";
    snapshot.ageSeconds.reset();
    if (!snapshot.still) {
        return;
    }
    // In whole seconds, as the server writes it; anything else says no age.
    static const QRegularExpression whole(u"\\A[0-9]{1,9}\\z"_s);
    const QString written = QString::fromLatin1(age.trimmed());
    if (whole.match(written).hasMatch()) {
        snapshot.ageSeconds = written.toInt();
    }
}

base::Result<QString> amtViewFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    const QString view = text(said.value()["amt_view"_L1]);
    if (!said.value()["ok"_L1].toBool() || !isAmtView(view)) {
        return notUnderstood();
    }
    return view;
}

QUrl webAddress(const QString& written)
{
    if (written.isEmpty() || written.size() > longestAddress) {
        return {};
    }
    const QUrl address(written, QUrl::StrictMode);
    const QString scheme = address.scheme();
    const bool isOne = address.isValid() && (scheme == "http"_L1 || scheme == "https"_L1) &&
                       !address.host().isEmpty() && address.userInfo().isEmpty();
    return isOne ? address : QUrl();
}

namespace {

// A host as the web's open_in._host takes it: a host name of labels of letters, digits, hyphens and the underscore a
// home network's names have (not all digits at its end: 127.1 is no address as written), an IPv4 address as four
// numbers without leading zeros, or an IPv6 address in brackets, with no zone. In small letters; empty: none of those.
// (Nor a name whose last label is a number in hexadecimal, 0x and its digits: a browser reads every host that ends in
// a number as an IPv4 address, in decimal, octal or hexadecimal parts, so that 0xc0a8010a is 192.168.1.10 there, and
// would be another host here than there; the outside security review of 0.4.0's Open in, F1.)
QString openInHost(const QString& said)
{
    if (said.contains(u'%')) {
        return {};
    }
    QString name = said.toLower();
    while (name.endsWith(u'.')) {
        name.chop(1);
    }
    if (name.startsWith(u'[') && name.endsWith(u']')) {
        QHostAddress address;
        return address.setAddress(name.mid(1, name.size() - 2)) && address.protocol() == QAbstractSocket::IPv6Protocol
                   ? u"[%1]"_s.arg(address.toString())
                   : QString();
    }
    static const QRegularExpression ipv4(u"\\A(0|[1-9][0-9]{0,2})(\\.(0|[1-9][0-9]{0,2})){3}\\z"_s);
    if (ipv4.match(name).hasMatch()) {
        const QStringList parts = name.split(u'.');
        return std::ranges::all_of(parts, [](const QString& part) { return part.toInt() <= 255; }) ? name : QString();
    }
    static const QRegularExpression label(u"\\A[a-z0-9_](?:[a-z0-9_-]{0,61}[a-z0-9_])?\\z"_s);
    const QStringList labels = name.split(u'.');
    const bool named = !name.isEmpty() && name.size() <= 253 &&
                       std::ranges::all_of(labels, [](const QString& one) { return label.match(one).hasMatch(); });
    const QString& last = labels.last();
    static const QRegularExpression hexadecimal(u"\\A0x[0-9a-f]*\\z"_s);
    const bool aNumber =
        std::ranges::all_of(last, [](QChar sign) { return sign.isDigit(); }) || hexadecimal.match(last).hasMatch();
    return named && !aNumber ? name : QString();
}

// What an https:// address names its host by, as it is written in it: between its "//" and the first "/", "?" or "#",
// which begins its path, query or fragment.
QString writtenAuthority(const QString& said)
{
    constexpr qsizetype afterScheme = 8; // "https://"
    static const QRegularExpression pathOrQuery(u"[/?#]"_s);
    QString authority = said.mid(afterScheme);
    if (const qsizetype at = authority.indexOf(pathOrQuery); at >= 0) {
        authority.truncate(at);
    }
    return authority;
}

// The host of an https:// address as it is written in it, without its port; empty where it has none to be read so.
QString writtenHost(const QString& said)
{
    const QString authority = writtenAuthority(said);
    if (authority.startsWith(u'[')) {
        const qsizetype closed = authority.indexOf(u']');
        return closed < 0 ? QString() : authority.left(closed + 1);
    }
    return authority.count(u':') > 1 ? QString() : authority.section(u':', 0, 0);
}

// One line of printable ASCII and no blank, of `most` characters at the most, as the web's _PRINTABLE.
bool printableLine(const QString& said, qsizetype most)
{
    return !said.isEmpty() && said.size() <= most &&
           std::ranges::all_of(said, [](QChar sign) { return sign.unicode() >= u'!' && sign.unicode() <= u'~'; });
}

// A MeshCentral page as the web's _meshcentral keeps it: https, a host, no user or password, a port that is one, and
// no parameter of those a sign-in or its secret goes in.
QString meshCentralFrom(const QString& said)
{
    if (!printableLine(said, 512)) {
        return {};
    }
    const QUrl address(said, QUrl::StrictMode);
    // (A user is looked for where one is written, before the host, and nowhere else: an "@" in a query or a fragment
    // with no "/" before it is none; the outside review of 0.4.0, F13.)
    if (!address.isValid() || address.scheme() != "https"_L1 || !address.userInfo().isEmpty() ||
        writtenAuthority(said).contains(u'@') || address.port() == 0) {
        return {};
    }
    // (Its host read once, the one way: as written, and as Qt reads it, which must be the same host. Where they are
    // not, a browser may read a third: refused; the outside security review of 0.4.0's Open in, F1.)
    const QString qtHost = address.host(QUrl::FullyEncoded);
    const QString host = openInHost(writtenHost(said));
    if (host.isEmpty() || host != openInHost(qtHost.contains(u':') ? u"[%1]"_s.arg(qtHost) : qtHost)) {
        return {};
    }
    static const QSet<QString> signingIn{u"login"_s,  u"token"_s, u"key"_s,  u"auth"_s,     u"pass"_s,   u"password"_s,
                                         u"passwd"_s, u"pwd"_s,   u"user"_s, u"username"_s, u"secret"_s, u"session"_s};
    const QList<std::pair<QString, QString>> items = QUrlQuery(address).queryItems(QUrl::FullyDecoded);
    if (std::ranges::any_of(items, [](const auto& item) { return signingIn.contains(item.first.toLower()); })) {
        return {};
    }
    return said;
}

// A Remote Desktop host as the web's _rdp keeps it: a host, or [an IPv6 address], with a port from 1 to 65535.
QString rdpFrom(const QString& said)
{
    if (!printableLine(said, 260)) {
        return {};
    }
    QString host = said;
    QString port;
    if (said.startsWith(u'[')) {
        const qsizetype end = said.indexOf(u']');
        if (end < 0) {
            return {};
        }
        host = said.left(end + 1);
        const QString rest = said.mid(end + 1);
        if (!rest.isEmpty() && !rest.startsWith(u':')) {
            return {};
        }
        port = rest.mid(1);
        if (!rest.isEmpty() && port.isEmpty()) {
            return {};
        }
    } else if (said.count(u':') == 1) {
        host = said.section(u':', 0, 0);
        port = said.section(u':', 1);
        // (A colon is followed by a port: pc-7: is not pc-7, as [fd00::7]: is not [fd00::7]; the outside review of
        // 0.4.0's Open in, F12.)
        if (port.isEmpty()) {
            return {};
        }
    } else if (said.contains(u':')) {
        return {};
    }
    static const QRegularExpression digits(u"\\A[0-9]{1,5}\\z"_s);
    if (!port.isEmpty() && (!digits.match(port).hasMatch() || port.toInt() < 1 || port.toInt() > 65535)) {
        return {};
    }
    const QString found = openInHost(host);
    if (found.isEmpty()) {
        return {};
    }
    return port.isEmpty() || port.toInt() == 3389 ? found : u"%1:%2"_s.arg(found).arg(port.toInt());
}

} // namespace

OpenIn openInFrom(const QJsonValue& said)
{
    OpenIn links;
    if (!said.isObject()) {
        return links;
    }
    const QJsonObject is = said.toObject();
    const auto textOf = [&](QLatin1StringView kind) {
        const QJsonValue value = is[kind];
        return value.isString() ? value.toString().trimmed() : QString();
    };
    links.meshCentral = meshCentralFrom(textOf("meshcentral"_L1));
    static const QRegularExpression rustDesk(u"\\A[A-Za-z0-9][A-Za-z0-9_-]{5,31}\\z"_s);
    // (An ID as the RustDesk app shows it, 123 456 789: its blanks are no part of it.)
    QString id = textOf("rustdesk"_L1);
    id.remove(QRegularExpression(u"\\s"_s));
    links.rustDesk = rustDesk.match(id).hasMatch() ? id : QString();
    links.rdp = rdpFrom(textOf("rdp"_L1));
    return links;
}

QUrl rustDeskLink(const QString& id)
{
    static const QRegularExpression rustDesk(u"\\A[A-Za-z0-9][A-Za-z0-9_-]{5,31}\\z"_s);
    return rustDesk.match(id).hasMatch() ? QUrl(u"rustdesk://connection/new/"_s + id, QUrl::StrictMode) : QUrl();
}

QByteArray rdpFileOf(const QString& host)
{
    return !host.isEmpty() && rdpFrom(host) == host ? "full address:s:" + host.toLatin1() + "\r\n" : QByteArray();
}

bool sharesHostName(const QUrl& link, const QUrl& address)
{
    const auto bare = [](const QUrl& url) {
        QString host = url.host(QUrl::FullyDecoded).toLower();
        while (host.endsWith(u'.')) {
            host.chop(1);
        }
        const QHostAddress number(host);
        return number.isNull() ? host : number.toString();
    };
    const QString host = bare(link);
    return !host.isEmpty() && host == bare(address);
}

QString rdpFileName(const QString& machineName)
{
    QString name = machineName;
    name.replace(QRegularExpression(u"[^A-Za-z0-9._-]+"_s), u"-"_s);
    name.remove(QRegularExpression(u"\\A[-.]+|[-.]+\\z"_s));
    name = name.left(60);
    name.remove(QRegularExpression(u"[-.]+\\z"_s));
    // (Not a name Windows keeps for a device, whatever follows it: CON.rdp is no file.)
    static const QRegularExpression device(u"\\A(con|prn|aux|nul|com[0-9]|lpt[0-9])(\\.|\\z)"_s,
                                           QRegularExpression::CaseInsensitiveOption);
    if (name.isEmpty() || device.match(name).hasMatch()) {
        name = u"machine"_s;
    }
    return name + u".rdp"_s;
}

bool sameSite(const QUrl& one, const QUrl& other)
{
    const auto portOf = [](const QUrl& address) { return address.port(address.scheme() == "https"_L1 ? 443 : 80); };
    return !one.isEmpty() && one.scheme() == other.scheme() &&
           one.host().compare(other.host(), Qt::CaseInsensitive) == 0 && portOf(one) == portOf(other);
}

base::Result<QUrl> consoleFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    const QUrl address = webAddress(said.value()["url"_L1].toString());
    if (address.isEmpty()) {
        return notUnderstood();
    }
    return address;
}

base::Result<Done> doneFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    if (!said.value()["ok"_L1].toBool()) {
        return notUnderstood();
    }
    return Done{text(said.value()["note"_L1])};
}

base::Result<QByteArray> livePassFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    if (said.value()["v"_L1].toInt() != spokenLiveForm) {
        return base::Error{"live_form", "This qKVM sends live pictures in a way this program does not know."};
    }
    // Letters, digits and the two signs a pass is written with, and not longer than any is.
    static const QRegularExpression shape(u"\\A[A-Za-z0-9_-]{16,200}\\z"_s);
    const QString pass = said.value()["ticket"_L1].toString();
    if (!shape.match(pass).hasMatch()) {
        return notUnderstood();
    }
    return pass.toLatin1();
}

QStringList wallFileParts()
{
    return {u"devices"_s, u"actions"_s, u"alerts"_s, u"wall"_s};
}

base::Result<WallFile> wallFileFrom(const QByteArray& answer, const QByteArray& notOpened)
{
    // The file is the server's to make and to read. What is looked at here is that it is one: of a
    // size a file has, and saying what every file the server writes says of itself.
    const QJsonObject said =
        answer.size() > largestFileBytes ? QJsonObject() : QJsonDocument::fromJson(answer).object();
    if (said["format"_L1].toString() != "qkvm-export"_L1) {
        return notUnderstood();
    }
    WallFile file;
    file.text = answer;
    file.sealed = said.contains("sealed"_L1);
    bool isNumber = false;
    const int left = notOpened.left(12).trimmed().toInt(&isNumber);
    file.notOpened = isNumber && left > 0 ? left : 0;
    return file;
}

bool isSealedFile(const QByteArray& file)
{
    return file.size() <= largestFileBytes && QJsonDocument::fromJson(file).object().contains("sealed"_L1);
}

base::Result<FileContents> fileContentsFrom(const QByteArray& answer)
{
    // (What is said of a file is as long as the file: every device and every text is in it.)
    const base::Result<QJsonObject> said = objectFrom(answer, largestFileBytes);
    if (!said) {
        return said.error();
    }
    const QJsonObject& is = said.value();
    // A part the file does not have is null; what is there has to be of its kind.
    const auto isListOrNothing = [](const QJsonValue& value) { return value.isArray() || value.isNull(); };
    const auto isObjectOrNothing = [](const QJsonValue& value) { return value.isObject() || value.isNull(); };
    if (!is["encrypted"_L1].isBool() || !isListOrNothing(is["devices"_L1]) || !isListOrNothing(is["actions"_L1]) ||
        !isObjectOrNothing(is["alerts"_L1]) || !isObjectOrNothing(is["wall"_L1]) || !is["left_out"_L1].isArray()) {
        return notUnderstood();
    }
    FileContents contents;
    contents.encrypted = is["encrypted"_L1].toBool();
    contents.hasSecrets = is["secrets"_L1].toBool();
    if (const std::optional<double> made = number(is["made"_L1]); made && *made > 0 && *made < 4e12) {
        contents.madeAt = static_cast<qint64>(*made);
    }
    contents.program = text(is["program"_L1]);

    if (is["devices"_L1].isArray()) {
        const QJsonArray devices = is["devices"_L1].toArray();
        if (devices.size() > mostMachines) {
            return base::Error{"too_large", "The file lists more machines than this program shows."};
        }
        QList<FileDevice> all;
        for (const auto& value : devices) {
            const QJsonObject device = value.toObject();
            FileDevice one;
            one.name = text(device["name"_L1]);
            one.host = text(device["host"_L1]);
            if (one.name.isEmpty() || one.host.isEmpty()) {
                return notUnderstood();
            }
            one.group = text(device["group"_L1]);
            one.hasPassword = device["password"_L1].toBool();
            one.tls = text(device["tls"_L1]);
            one.openUrl = device["open_url"_L1].toString().left(longestAddress);
            one.isNew = device["new"_L1].toBool();
            one.sameAs = text(device["same_as"_L1]);
            all.append(one);
        }
        contents.devices = all;
    }
    if (is["actions"_L1].isArray()) {
        const QJsonArray actions = is["actions"_L1].toArray();
        if (actions.size() > mostSavedActions) {
            return base::Error{"too_large", "The file lists more saved actions than this program shows."};
        }
        QList<FileAction> all;
        for (const auto& value : actions) {
            const QJsonObject action = value.toObject();
            FileAction one;
            one.name = text(action["name"_L1]);
            const QString kind = text(action["kind"_L1]);
            if (one.name.isEmpty() || (kind != "keys"_L1 && kind != "text"_L1)) {
                return notUnderstood();
            }
            // What an action types is shown whole to whoever takes it in, or the reading is none:
            // a text that was cut would hide its end. (The server counts characters.)
            const QString typed = action["text"_L1].toString();
            if (typed.size() > 2 * longestTypedText) {
                return notUnderstood();
            }
            one.types = kind == "text"_L1;
            one.keys = one.types ? QString() : text(action["keys"_L1]);
            one.text = one.types ? typed : QString();
            one.enter = one.types && action["enter"_L1].toBool();
            one.danger = action["danger"_L1].toBool();
            one.isNew = action["new"_L1].toBool();
            all.append(one);
        }
        contents.actions = all;
    }
    if (is["alerts"_L1].isObject()) {
        const QJsonObject alerts = is["alerts"_L1].toObject();
        FileAlerts told;
        told.enabled = alerts["enabled"_L1].toBool();
        told.hasAddress = alerts["address"_L1].toBool();
        told.host = text(alerts["host"_L1]);
        // (There are four kinds of alert; a list of thousands is not one of them.)
        const QJsonArray kinds = alerts["kinds"_L1].toArray();
        for (qsizetype index = 0; index < kinds.size() && index < 8; ++index) {
            if (const QString word = text(kinds.at(index)); !word.isEmpty()) {
                told.kinds.append(word);
            }
        }
        contents.alerts = told;
    }
    // (A file that has the part and nothing in it that is understood has nothing to set: as if it
    // had none.)
    const QJsonObject wall = is["wall"_L1].toObject();
    FileWallSettings settings;
    if (const std::optional<double> every = number(wall["interval"_L1]); every && *every > 0 && *every <= 3600) {
        settings.pictureEverySeconds = *every;
    }
    if (wall["update_check"_L1].isBool()) {
        settings.asksForNewerVersions = wall["update_check"_L1].toBool();
    }
    if (settings.pictureEverySeconds || settings.asksForNewerVersions) {
        contents.wall = settings;
    }
    const QJsonArray leftOut = is["left_out"_L1].toArray();
    for (qsizetype index = 0; index < leftOut.size() && index < mostLeftOut; ++index) {
        if (const QString why = text(leftOut.at(index)); !why.isEmpty()) {
            contents.leftOut.append(why);
        }
    }
    return contents;
}

base::Result<Taken> takenFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    const QJsonObject& is = said.value();
    if (!is["devices"_L1].isDouble() || !is["actions"_L1].isDouble() || !is["alerts"_L1].isBool() ||
        !is["wall"_L1].isBool()) {
        return notUnderstood();
    }
    Taken taken;
    taken.devices = whole(is["devices"_L1], 0, mostMachines);
    taken.actions = whole(is["actions"_L1], 0, mostSavedActions);
    taken.alerts = is["alerts"_L1].toBool();
    taken.wall = is["wall"_L1].toBool();
    return taken;
}

QByteArray exportBody(const QString& password, const QString& passphrase, const QStringList& parts)
{
    // Made once, of the password and the passphrase as they are, with nothing of them made beside it (secretJson): a
    // JSON document made of them on the way was given back as it was (the second security review of 0.3.0, 1-C4).
    return secretJson({{"password", password}, {"passphrase", passphrase}},
                      QJsonObject{{u"parts"_s, QJsonArray::fromStringList(parts)}});
}

QByteArray importBody(const QByteArray& file, const QString& passphrase, const QStringList* take)
{
    // (The file is sealed, and no secret: its passphrase is, made in as an export's is.)
    QJsonObject plain{{u"file"_s, QString::fromUtf8(file)}};
    if (take != nullptr) {
        plain.insert(u"take"_s, QJsonArray::fromStringList(*take));
    }
    return secretJson({{"passphrase", passphrase}}, plain);
}

base::Result<QStringList> orderFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    if (!said.value()["ok"_L1].toBool() || !said.value()["ids"_L1].isArray()) {
        return notUnderstood();
    }
    const QJsonArray ids = said.value()["ids"_L1].toArray();
    if (ids.size() > mostMachines) {
        return base::Error{"too_large", "The server lists more machines than this program shows."};
    }
    QStringList order;
    for (const auto& id : ids) {
        if (text(id).isEmpty()) {
            return notUnderstood();
        }
        order.append(text(id));
    }
    return order;
}

Action Action::plain(const QString& kind)
{
    Action action;
    action.kind = kind;
    return action;
}

Action Action::press(const QString& keys)
{
    Action action = plain(u"keys"_s);
    action.keys = keys;
    return action;
}

Action Action::type(const QString& text, bool enter)
{
    Action action = plain(u"text"_s);
    action.text = text;
    action.enter = enter;
    return action;
}

Action Action::show(int port)
{
    Action action = plain(u"port"_s);
    action.port = port;
    return action;
}

Action Action::wake(const QString& mac)
{
    Action action = plain(u"wol"_s);
    action.mac = mac;
    return action;
}

Action Action::run(const SavedAction& saved)
{
    Action action = plain(u"custom"_s);
    action.savedId = saved.id;
    action.savedChanged = saved.changed;
    action.savedTypes = saved.types;
    return action;
}

QByteArray bodyOf(const Action& action)
{
    QJsonObject body{{u"action"_s, action.kind}};
    if (action.kind == "keys"_L1) {
        body[u"keys"_s] = action.keys;
    } else if (action.kind == "text"_L1) {
        body[u"enter"_s] = action.enter;
    } else if (action.kind == "port"_L1) {
        body[u"port"_s] = action.port;
    } else if (action.kind == "wol"_L1) {
        body[u"mac"_s] = action.mac;
    } else if (action.kind == "custom"_L1) {
        body[u"custom_id"_s] = action.savedId;
        body[u"custom_changed"_s] = action.savedChanged;
    }
    if (!action.batch.isEmpty()) {
        body[u"batch"_s] = action.batch;
    }
    if (action.watching) {
        body[u"watching"_s] = true;
    }
    // (0.4.0) What the question was shown for, the machine at its tile (aimed); a body without one is written, and
    // goes to no server: ServerClient refuses what names no machine. Of keys and text the input, or that the KVM has
    // one, never both.
    if (!action.target.isEmpty()) {
        body[u"target"_s] = action.target;
    }
    if (sendsKeys(action) && action.input) {
        body[u"input"_s] = *action.input;
    } else if (sendsKeys(action) && action.oneInput) {
        body[u"one_input"_s] = true;
    }
    // What is typed may be a password: made once, of the text as it is, with nothing of it made beside it, for the
    // caller to write over (secretJson; the second security review of 0.3.0, follow-up of 1-C4).
    if (action.kind == "text"_L1) {
        return secretJson({{"text", action.text}}, body);
    }
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

bool sendsKeys(const Action& action)
{
    return action.kind == "keys"_L1 || action.kind == "text"_L1 || action.kind == "custom"_L1 ||
           action.kind == "ctrl_alt_del"_L1;
}

std::optional<Action> aimed(Action action, const Machine& machine, const Status* status)
{
    // (Nothing of another question's goes along.)
    action.target = machine.target;
    action.ownMark = machine.ownMark;
    action.input.reset();
    action.inputName.clear();
    action.oneInput = false;
    // A KVM of this PC's own wall with several inputs (its driver's status lists them, or says it has shown them): its
    // keys and text name the one on screen, which its driver asks the KVM about right before they go (KvmdDevice::act),
    // and none goes where that is not known. One with no inputs to choose from is handed the action as before, naming
    // no input, and its driver holds it to kvmd's word, asked right before it goes, that it has no switch (a kvmd's;
    // KvmdDevice::keysFor).
    if (machine.own && sendsKeys(action) && status != nullptr && (status->severalInputs || !status->ports.isEmpty())) {
        if (status->shownPort < 0 || status->shownPort >= status->ports.size()) {
            return std::nullopt;
        }
        action.input = status->shownPort;
        action.inputName = status->ports.at(status->shownPort).name;
        return action;
    }
    // A wall that gives no target knows neither of the other two (a server before 0.4.0 has no `several_inputs`, and
    // its `ports` say nothing of whether keys are held to them): sent as before.
    if (machine.target.isEmpty() || !sendsKeys(action)) {
        return action;
    }
    // As the page's inputLit: the input on screen where the status says which; none to be named where it says several,
    // or ports without which, or nothing has been heard of the machine (no status, or "connecting" to one never seen);
    // else a KVM of one input, as a JetKVM, a server or a PC is.
    if (status != nullptr && status->shownPort >= 0) {
        action.input = status->shownPort;
        return action;
    }
    const bool heardOf = status != nullptr && !(status->state == "connecting"_L1 && !status->lastSeenSecondsAgo);
    if (!heardOf || status->severalInputs || status->portsUnreadable || !status->ports.isEmpty()) {
        return std::nullopt;
    }
    action.oneInput = true;
    return action;
}

bool aimedAmiss(const Action& action, const Machine& now, const Status* status)
{
    // (Of this PC's own wall, the same of keys taken for a KVM with no inputs to choose from, named for none, that is
    // said since to have several: they would name none of them.)
    if (now.own && sendsKeys(action) && action.target.isEmpty() && now.target.isEmpty()) {
        if (action.input) {
            return false;
        }
        const std::optional<Action> again = aimed(action, now, status);
        return !again || again->input.has_value();
    }
    // (As the page's learnedSeveral: only of keys taken for a KVM of one input, its tile at that machine still; at
    // another, the server refuses them.)
    if (!action.oneInput || !sendsKeys(action) || now.target != action.target) {
        return false;
    }
    const std::optional<Action> again = aimed(action, now, status);
    return !again || !again->oneInput;
}

bool notAsSeen(const base::Error& error)
{
    // (Of the wall as this program has it: elsewhere since it was asked, for a wall that names no machine as well.)
    if (error.code == notWhereItWas) {
        return true;
    }
    return error.code == "machine_changed" || error.code == "input_changed" || error.code == inputUnknown;
}

bool isRefusalOfAServers(const QByteArray& answer)
{
    if (answer.size() > largestAnswerBytes) {
        return false;
    }
    const QJsonObject said = QJsonDocument::fromJson(answer).object();
    return !text(said["code"_L1]).isEmpty() && !text(said["message"_L1]).isEmpty();
}

base::Error refusalFrom(int httpStatus, const QByteArray& answer)
{
    if (isRefusalOfAServers(answer)) {
        const QJsonObject said = QJsonDocument::fromJson(answer).object();
        const QString code = text(said["code"_L1]);
        // The server's word for why, as it is. One with a colon in it is no word of a server's:
        // so this program writes what it finds itself (ServerClient::unreachable and the
        // others), and no answer is taken for one of those. The sentence is told all the same.
        return {code.contains(u':') ? "refused" : code.toStdString(), text(said["message"_L1]).toStdString()};
    }
    return {"refused", "The server refused (" + std::to_string(httpStatus) + ") and did not say why."};
}

base::Result<MediaList> mediaListFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    const QJsonObject& is = said.value();
    if (!is["images"_L1].isArray() || !is["offers"_L1].isObject()) {
        return notUnderstood();
    }
    const QJsonArray images = is["images"_L1].toArray();
    if (images.size() > mostMediaImages) {
        return base::Error{"too_large", "The server lists more images than this program shows."};
    }
    MediaList list;
    for (const auto& value : images) {
        const QJsonObject image = value.toObject();
        MediaImage one;
        one.id = imageIdOf(image["id"_L1]);
        one.name = line(image["name"_L1]);
        if (one.id.isEmpty() || one.name.isEmpty()) {
            ++list.leftOut;
            continue;
        }
        one.where = line(image["where"_L1]);
        one.size = bytes(image["size"_L1]);
        one.partial = yes(image["partial"_L1]);
        one.sha256 = line(image["sha256"_L1], 64);
        list.images.append(one);
    }
    list.unseen = sentencesOf(is["unseen"_L1]);
    list.notes = sentencesOf(is["notes"_L1]);
    list.leftOut += whole(is["left_out"_L1], 0, 1'000'000);
    const QJsonObject space = is["space"_L1].toObject();
    list.free = bytes(space["free"_L1]);
    list.size = bytes(space["size"_L1]);
    // (What is in its drive, and what is being carried to it, there and not to be read: the list is not understood, and
    // never taken for nothing mounted and nothing on its way, 8-F4.)
    const base::Result<std::optional<MountedMedia>> mounted = mountedFrom(is["mounted"_L1]);
    const base::Result<std::optional<MediaUploading>> uploading = uploadingOf(is["uploading"_L1]);
    if (!mounted || !uploading) {
        return notUnderstood();
    }
    list.mounted = mounted.value();
    const QJsonObject offers = is["offers"_L1].toObject();
    list.offers.drives = wordsOf(offers["drives"_L1], {"cd"_L1, "flash"_L1, "disk"_L1});
    list.offers.boot = wordsOf(offers["boot"_L1], {"once"_L1, "until_unmounted"_L1});
    list.offers.restart = yes(offers["restart"_L1]);
    list.offers.upload = yes(offers["upload"_L1]);
    list.offers.where = line(offers["where"_L1], 16);
    for (const QString& drive : wordsOf(offers["writable"_L1], {"cd"_L1, "flash"_L1, "disk"_L1})) {
        if (list.offers.drives.contains(drive)) {
            list.offers.writable.append(drive);
        }
    }
    list.offers.canDelete = yes(offers["delete"_L1]);
    list.offers.dropsInput = yes(offers["drops_input"_L1]);
    list.uploading = uploading.value();
    list.servedFrom = line(is["served_from"_L1], 300);
    // (0.3.2) The mark of the machine the list was made of, which goes back with a change picked from it: in the one
    // shape the server makes it, or the list is not understood (nothing picked from it can be held to its machine). A
    // server before 0.3.2 says none.
    if (const QJsonValue mark = is["listed"_L1]; !mark.isUndefined() && !mark.isNull()) {
        if (!mark.isString() || !isListedMark(mark.toString())) {
            return notUnderstood();
        }
        list.listed = mark.toString();
    }
    return list;
}

base::Result<std::optional<MediaUploading>> uploadingFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    if (!said.value().contains("uploading"_L1)) {
        return notUnderstood();
    }
    return uploadingOf(said.value()["uploading"_L1]);
}

base::Result<MediaDone> mediaDoneFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    if (!yes(said.value()["ok"_L1])) {
        return notUnderstood();
    }
    const base::Result<std::optional<MountedMedia>> mounted = mountedFrom(said.value()["mounted"_L1]);
    if (!mounted) {
        return mounted.error();
    }
    return MediaDone{line(said.value()["note"_L1], 600), mounted.value()};
}

base::Result<MediaUploaded> uploadedFrom(const QByteArray& answer)
{
    const base::Result<QJsonObject> said = objectFrom(answer);
    if (!said) {
        return said.error();
    }
    if (!yes(said.value()["ok"_L1])) {
        return notUnderstood();
    }
    return MediaUploaded{line(said.value()["sha256"_L1], 64)};
}

QByteArray mountBody(const MediaMount& mount)
{
    // (With the mark of the list it was picked from, always: a change without one goes to no server, ServerClient.)
    const QJsonObject body{{u"image"_s, mount.image},    {u"machine"_s, mount.machine},   {u"listed"_s, mount.listed},
                           {u"drive"_s, mount.drive},    {u"writable"_s, mount.writable}, {u"boot"_s, mount.boot},
                           {u"restart"_s, mount.restart}};
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

QByteArray imageBody(const QString& image, const QString& machine, const QString& listed)
{
    const QJsonObject body{{u"image"_s, image}, {u"machine"_s, machine}, {u"listed"_s, listed}};
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

bool isListedMark(const QString& said)
{
    return said.size() == 32 && std::ranges::all_of(said, [](QChar letter) {
               return (letter >= u'0' && letter <= u'9') || (letter >= u'a' && letter <= u'f');
           });
}

bool isImageName(const QString& name)
{
    static const QRegularExpression rule(
        uR"(\A[A-Za-z0-9_+()\[\]~-](?:[A-Za-z0-9 _.,+()\[\]~-]{0,198}[A-Za-z0-9_+()\[\]~-])?\z)"_s);
    return rule.match(name).hasMatch() && !name.endsWith(".incomplete"_L1);
}
} // namespace qkvm::core
