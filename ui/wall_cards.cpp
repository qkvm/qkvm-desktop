#include "wall_cards.h"

#include <algorithm>
#include <cmath>

#include <QCoreApplication>
#include <QStringList>

using namespace Qt::StringLiterals;

namespace qkvm::ui {

namespace {

// The words of a card are the page's, and are translated where the page's are: under one heading.
QString words(const char* text)
{
    return QCoreApplication::translate("Wall", text);
}

QString titleOf(const QString& state)
{
    if (state == "connecting"_L1) {
        return words("Connecting…");
    }
    if (state == "no_signal"_L1) {
        return words("No signal");
    }
    if (state == "offline"_L1) {
        return words("Offline");
    }
    if (state == "auth"_L1) {
        return words("Login failed");
    }
    if (state == "busy"_L1) {
        return words("In use elsewhere");
    }
    return state == "online"_L1 ? QString() : words("Problem");
}

// It is signed out, and signs in with a code somebody types: a trouble with a label of its own (words.json,
// code_states), since nothing was rejected.
bool needsACode(const core::Status& status)
{
    return status.state == "auth"_L1 && status.errorCode == "code_needed"_L1;
}

// A state in a word, as the page says it beside a machine's name.
QString labelOf(const QString& state, const core::Status* status)
{
    if (status != nullptr && needsACode(*status)) {
        return words("Needs a code");
    }
    if (state == "online"_L1) {
        return words("Online");
    }
    // A server that is switched off is not a computer without a picture: it is called what it is.
    if (state == "no_signal"_L1 && status != nullptr && !status->hasPicture) {
        return words("Powered off");
    }
    return titleOf(state);
}

QString sentenceOf(const core::Status& status)
{
    if (status.state == "no_signal"_L1) {
        return words("The computer is off, asleep or not plugged into the KVM.");
    }
    if (status.state == "offline"_L1 && status.lastSeenSecondsAgo) {
        const QString why = status.errorMessage.isEmpty() ? words("Device is unreachable") : status.errorMessage;
        return words("%1 · last seen %2").arg(why, ago(*status.lastSeenSecondsAgo));
    }
    if (status.state == "busy"_L1) {
        return words("Someone has this JetKVM's own console open. It shows its picture to one viewer at a time.");
    }
    return status.errorMessage;
}

// What else is known at the right end of the line under a machine's picture, by its three parts (LineWords): whose
// picture it is, how large, whether the computer is on, how warm the KVM is; and what is wrong. `screenShown`: a
// server's screen is on its card in place of its panel. (As app.js, machineParts and metaParts.)
LineWords lineOf(const core::Status& status, bool screenShown)
{
    QString model;
    QStringList numbers;
    QStringList stays;
    // (A server's screen on its card in place of its panel: its line says what the panel would, whatever its status
    // says of a picture: the outside review of 0.4.0, F1, and its security review, F3.)
    if (!status.hasPicture || (status.server && screenShown)) {
        // A server's panel already says whether it is on and how warm: its line says which machine
        // it is. With its screen on the card, the line says what the panel would have, whether or not its status says
        // how large the screen is (its power word was in none of them where it did not: the outside review of 0.4.0's
        // AMT tile, F2).
        if (status.width <= 0 && !screenShown) {
            model = status.model;
        } else {
            if (status.width > 0) {
                numbers.append(u"%1×%2"_s.arg(status.width).arg(status.height));
            }
            if (status.temperature) {
                numbers.append(u"%1°C"_s.arg(std::lround(*status.temperature)));
            }
            // ("Off" is said by the panel alone, as app.js machineParts leaves it out.)
            if (status.server && status.server->powerWord != "Off"_L1) {
                stays.append(status.server->powerWord);
            }
            if (status.server && status.server->health != "OK"_L1) {
                stays.append(status.server->health);
            }
        }
    } else {
        if (status.shownPort >= 0) {
            numbers.append(portName(status.ports[status.shownPort], status.shownPort));
        }
        if (status.width > 0 && status.height > 0) {
            numbers.append(u"%1×%2"_s.arg(status.width).arg(status.height));
        }
        if (status.powerIsKnown) {
            // A computer that sends a picture is on. A power light that says otherwise is not wired up,
            // and "Power off" under a running machine is worse than saying nothing.
            if (status.power == std::optional<bool>(true)) {
                numbers.append(words("Power on"));
            } else if (status.power == std::optional<bool>(false) && status.signal != std::optional<bool>(true) &&
                       !status.videoUnsure) {
                // (Not while another computer has come onto the KVM's screen and no look has said its video: unknown is
                // never "off". The third re-check of the outside review of 0.2.1, t2.1.)
                stays.append(words("Power off"));
            } else if (status.power == std::optional<bool>(false) &&
                       (!status.powerNote.isEmpty() || !status.ports.isEmpty())) {
                // Off beside a picture: no witness (app.js, machineParts, web 0.3.2). Why, where the wall can say (its
                // Details say the note); on a KVM with several inputs it cannot, its board perhaps another computer's.
                stays.append(words("Power unknown"));
            }
        }
        // A Fingerbot paired with the KVM, and its battery where that is low.
        if (status.fingerbot) {
            const std::optional<int>& battery = status.fingerbot->battery;
            if (status.fingerbot->low && battery) {
                stays.append(words("Fingerbot battery low (%1%)").arg(*battery));
            } else {
                numbers.append(words("Fingerbot"));
            }
        }
        if (status.keyboard == std::optional<bool>(false)) {
            stays.append(words("USB not connected"));
        }
        if (status.temperature) {
            numbers.append(u"%1°C"_s.arg(std::lround(*status.temperature)));
        }
    }
    // And after it what is in the machine's virtual drive, said to everybody who sees the card, a server's too:
    // "CD: debian-13.iso".
    if (status.media) {
        const QString& drive = status.media->drive;
        const QString kind = drive == "cd"_L1      ? words("CD")
                             : drive == "flash"_L1 ? words("Flash")
                             : drive == "disk"_L1  ? words("Disk")
                                                   : words("Media");
        numbers.append(words("%1: %2").arg(kind, status.media->name));
    }
    // A PC with Intel AMT reached over its plain port: said on its card, every time (app.js, machineParts), whatever
    // else its status says (a status of one with no `picture`, read as a picture's, hid it: the outside security
    // review of 0.4.0's AMT tile, F2).
    if (status.server && status.server->overPlainHttp) {
        stays.append(words("over plain HTTP"));
    }
    return {model, LineWords::joined(numbers), LineWords::joined(stays)};
}

QVariantList portsOf(const core::Machine& machine, const core::Status& status)
{
    QVariantList ports;
    for (qsizetype index = 0; index < status.ports.size(); ++index) {
        const core::Port& port = status.ports[index];
        const bool shown = index == status.shownPort;
        const QString note = shown        ? words("on screen now")
                             : port.empty ? words("nothing connected")
                                          : words("not on screen");
        ports.append(QVariantMap{
            {u"label"_s, QString::number(index + 1)},
            {u"hint"_s, words("%1 of %2: %3").arg(portName(port, index), machine.name, note)},
            {u"shown"_s, shown},
            {u"empty"_s, port.empty},
        });
    }
    return ports;
}

QVariantMap reading(const QString& label, const QString& value, const QString& tone = {})
{
    return {{u"label"_s, label}, {u"value"_s, value}, {u"tone"_s, tone}};
}

// What a server's card shows where a KVM's shows the screen. (Also of a PC with Intel AMT, or a guest of Proxmox,
// which are said as a server is and are no server: its kind, for its tag to say what it is, as the page's does.)
QVariantMap panelOf(const core::Machine& machine, const core::Status& status)
{
    const core::ServerReadings& server = *status.server;
    const QString tone = server.health == "OK"_L1         ? u"ok"_s
                         : server.health == "Warning"_L1  ? u"warn"_s
                         : server.health == "Critical"_L1 ? u"bad"_s
                                                          : QString();
    QVariantList readings;
    readings.append(reading(words("Health"), server.health.isEmpty() ? words("Not reported") : server.health, tone));
    if (status.temperature) {
        readings.append(reading(words("Temp"), u"%1 °C"_s.arg(std::lround(*status.temperature))));
    }
    if (server.fans > 0) {
        readings.append(
            reading(server.fansNotWell > 0 ? words("Fans · %1 not well").arg(server.fansNotWell) : words("Fans"),
                    words("%1 running").arg(server.fansRunning), server.fansNotWell > 0 ? u"warn"_s : QString()));
    }
    QStringList hardware;
    if (!server.processor.isEmpty()) {
        hardware.append(server.processors > 1 ? u"%1 × %2"_s.arg(server.processors).arg(server.processor)
                                              : server.processor);
    }
    if (server.memoryGib) {
        hardware.append(u"%1 GiB"_s.arg(*server.memoryGib));
    }
    return {
        // Only a controller that says the server is off makes it "Off".
        {u"power"_s, status.power == std::optional<bool>(false) ? u"off"_s : u"on"_s},
        {u"kind"_s, machine.kind},
        {u"tone"_s, tone},
        {u"locating"_s, server.locator.value_or(false)},
        {u"readings"_s, readings},
        {u"hardware"_s, hardware.join(u" · "_s)},
        // Why there is no picture where there could be one, as the page's panel says it.
        {u"why"_s, server.noScreen.isEmpty() ? QString() : words("Its screen is not shown: %1").arg(server.noScreen)},
        // A start into BIOS setup that did not end may have left its boot override set (review 4's MEDIUM 1).
        {u"setupLeft"_s, server.setupLeft},
        // A PC with Intel AMT of this PC's own wall: its power where "On" or "Off" is not all of it ("Shutting down",
        // "Resetting"), and what to make of a shutdown that is late, as the web's tile says them.
        {u"powerWord"_s, server.powerWord},
        {u"powerLate"_s, server.powerLate},
    };
}

// What a card says of a still it shows, as the page's stillNote: "still, 12 s ago", "Stills, 2 min
// ago"; the word alone where its age is not said; nothing where it shows none.
QString stillNote(const std::optional<StillCame>& still, const QString& word)
{
    if (!still) {
        return {};
    }
    if (!still->ageSeconds) {
        return word;
    }
    const int age = std::max(0, *still->ageSeconds);
    return words("%1, %2 ago")
        .arg(word, age < 60 ? words("%1 s").arg(age) : words("%1 min").arg(std::lround(age / 60.0)));
}

QString actionOf(CardWay way)
{
    switch (way) {
    case CardWay::UpdateLogin:
        return words("Update login");
    case CardWay::ReviewCertificate:
        return words("Review certificate");
    case CardWay::ShowHere:
        return words("Show here");
    case CardWay::ConfirmServer:
        return words("Is it this server?");
    case CardWay::TypeCode:
        return words("Type the code");
    case CardWay::None:
        break;
    }
    return {};
}

} // namespace

engine::Codec cardCodecOf(const core::Machine& machine)
{
    return machine.own && machine.kind == "jetkvm"_L1 ? engine::Codec::KeyFrameStill : engine::Codec::Still;
}

CardWay cardWayOf(const core::Machine& machine, const core::Status* status)
{
    if (status == nullptr) {
        return CardWay::None;
    }
    // In use elsewhere: its picture taken back, on this PC's wall and a server's alike (the page's
    // veilContent: state "busy", "Show here").
    if (status->state == "busy"_L1) {
        return CardWay::ShowHere;
    }
    // (On a server's wall the session is the server's: the code is typed for it, through it.)
    if (needsACode(*status)) {
        return CardWay::TypeCode;
    }
    if (!machine.own) {
        return CardWay::None;
    }
    // A server's card that asks whether the computer at its place, which gives a number of its own now, is its server:
    // to that question (the owner's decision of 2026-11-22).
    if (status->asksItsServer) {
        return CardWay::ConfirmServer;
    }
    // (And where another JetKVM answers at its address: its password typed in the box that changes it takes the one
    // that answers now, as the card's words say. J5.)
    if (status->state == "auth"_L1 || status->errorCode == "another_machine"_L1) {
        return CardWay::UpdateLogin;
    }
    // A JetKVM of this PC's wall that answers, after an offer of this program's came to nothing (its video does not
    // come through to this PC): its cards make no other, and "Show here" tries again (from the second reading of
    // c7ec58c, B).
    if (status->errorCode == "not_through"_L1) {
        return CardWay::ShowHere;
    }
    return status->errorCode == "cert_mismatch"_L1 ? CardWay::ReviewCertificate : CardWay::None;
}

QString portName(const core::Port& port, qsizetype index)
{
    return port.name.isEmpty() ? words("Port %1").arg(index + 1) : port.name;
}

bool whileRestarting(WallTile& card, Restart& restart, qint64 nowMs, bool isServer)
{
    if (nowMs > restart.untilMs) {
        return false;
    }
    if (card.state == "online"_L1) {
        // Back, after having been away: over. Still there, because it has not gone down yet: waited for.
        return !restart.wentDown;
    }
    restart.wentDown = true;
    // However it is away (unreachable, refusing the login while it starts), it is restarting.
    card.state = u"connecting"_s;
    card.tone.clear();
    card.label = words("Rebooting…");
    card.title = words("Rebooting…");
    card.text = isServer ? words("Back in a minute or two.") : words("Back in about a minute.");
    card.action.clear();
    // Neither its last picture nor how a server was doing: what it says is in their place.
    card.stream = 0;
    card.server.clear();
    card.ports.clear();
    return true;
}

QString ago(int seconds)
{
    if (seconds < 10) {
        return words("just now");
    }
    if (seconds < 90) {
        return words("%1 s ago").arg(seconds);
    }
    if (seconds < 5400) {
        return words("%1 min ago").arg(std::lround(seconds / 60.0));
    }
    if (seconds < 129600) {
        return words("%1 h ago").arg(std::lround(seconds / 3600.0));
    }
    return words("%1 d ago").arg(std::lround(seconds / 86400.0));
}

namespace {

// A still from before, of a server whose status says why there is no newer one: it is not shown, and what its card says
// in its place is the reason. (Its picture may be asked for again meanwhile, and the next that comes is shown as it
// comes, once its status has nothing against it: the page's `pictured`.)
bool keptFromBefore(const core::Status* status, const std::optional<StillCame>& still)
{
    return still && status != nullptr && status->server && !status->server->noScreen.isEmpty();
}

} // namespace

QString viewNoteOf(const core::Machine& machine, const core::Status* status, const std::optional<StillCame>& still,
                   bool large)
{
    const bool screen = core::hasAScreenToShow(machine, status) && !keptFromBefore(status, still);
    const QString which = core::amtViewOf(machine, status);
    if (which.isEmpty()) {
        return screen ? stillNote(still, words("still")) : QString();
    }
    const QString view = amtViewWord(which);
    if (which == "stills"_L1 && screen && still) {
        return stillNote(still, view); // "Stills, 2 min ago"
    }
    if (which == "stills"_L1 && large && screen) {
        return words("Stills on the wall, live here");
    }
    const QString age = screen ? stillNote(still, words("still")) : QString();
    return age.isEmpty() ? view : view + u" · "_s + age;
}

QString amtViewWord(const QString& view)
{
    return view == "health"_L1 ? words("Health only") : view == "live"_L1 ? words("Live KVM") : words("Stills");
}

WallTile cardFor(const core::Machine& machine, const core::Status* status, quint32 stream, bool hasFrame,
                 const std::optional<StillCame>& still)
{
    // The end of its line: what it says otherwise, and what it says of what it shows.
    const auto withNote = [&](LineWords line, bool large) {
        line.stays = LineWords::joined({line.stays, viewNoteOf(machine, status, still, large)});
        return line;
    };
    WallTile tile;
    tile.key = machine.id;
    tile.name = machine.name;
    // Where a machine is, and before it the way it is spoken to where that is the plain one: the
    // one thing about an address that whoever looks at the wall has to know.
    // (A VNC server's way in the clear is vnc://, and no web address to open: outside review c9a-2, L4.)
    tile.host = machine.plain ? (machine.kind == u"vnc"_s ? u"vnc://"_s : u"http://"_s) + machine.host : machine.host;
    tile.group = machine.group;
    tile.note = machine.note;
    tile.openable = !machine.page.isEmpty();
    tile.stream = machine.hasPicture ? stream : 0;
    tile.amtView = core::amtViewOf(machine, status);
    // (How large its screen is, as its status says: its large view is drawn by that at a scale.)
    if (status != nullptr && status->width > 0 && status->height > 0) {
        tile.pictureSize = QSize(status->width, status->height);
    }
    // (Its keys would name no computer on its screen, and would not be sent: its large view offers none.)
    tile.keysUnnamed = !core::aimed(core::Action::plain(u"keys"_s), machine, status).has_value();
    if (status == nullptr) {
        // The server has not said yet how this machine is.
        tile.state = u"connecting"_s;
        tile.label = labelOf(tile.state, nullptr);
        tile.title = titleOf(tile.state);
        // (A PC with Intel AMT says its view by the wall's word until then.)
        tile.line = withNote({}, false);
        tile.largeMeta = withNote({}, true).whole();
        return tile;
    }
    tile.state = status->state;
    tile.tone = needsACode(*status) ? u"busy"_s : QString();
    tile.label = labelOf(status->state, status);
    // (Whether a server's screen is on its card in place of its panel, below: its line says what the panel would.)
    const bool runs = status->state == "online"_L1 || status->state == "error"_L1;
    // (Never the picture of a PC with Intel AMT in health only, whatever was handed over.)
    const bool screenShown = status->server && stream != 0 && hasFrame && runs &&
                             core::hasAScreenToShow(machine, status) && !keptFromBefore(status, still);
    const LineWords line = lineOf(*status, screenShown);
    tile.line = withNote(line, false);
    tile.largeMeta = withNote(line, true).whole();
    // Why its power is unknown, in the wall's words, for its Details (app.js, powerNote): of a machine with a picture.
    // And a shutdown that is late (a PC with Intel AMT), which the line under its screen has no room for: whether or
    // not its status says it has a picture (the outside review of 0.4.0, F1, and its security review, F3).
    QStringList notes{status->hasPicture ? status->powerNote : QString(),
                      status->server ? status->server->powerLate : QString()};
    notes.removeAll(QString());
    tile.powerNote = notes.join(u' ');
    if (status->server) {
        // (What a start into BIOS setup may have left, for its line: whatever the card shows, its panel or a picture.)
        tile.setupLeft = status->server->setupLeft;
        if (screenShown) {
            tile.stream = stream;
        } else {
            tile.server = panelOf(machine, *status);
        }
        return tile;
    }
    tile.title = needsACode(*status) ? tile.label : titleOf(status->state);
    tile.text = status->state == "online"_L1 ? QString() : sentenceOf(*status);
    if (machine.own && status->errorCode == "not_through"_L1) {
        // It answers (its state and its alerts say so), and its picture does not come: said plainly over it.
        tile.title = words("No video from here");
        tile.text = words("The JetKVM answers, but its video does not come through to this PC. Show here tries again.");
    }
    tile.action = actionOf(cardWayOf(machine, status));
    tile.ports = portsOf(machine, *status);
    return tile;
}

} // namespace qkvm::ui
