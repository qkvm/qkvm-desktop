#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

#include "wall_cards.h"
#include "wall_model.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using ui::WallTile;

// A machine's card from what the server says of it, in the page's words.
class TestWallCards : public QObject {
    Q_OBJECT

private:
    static core::Machine kvm()
    {
        core::Machine machine;
        machine.id = u"a"_s;
        machine.name = u"Build server"_s;
        machine.host = u"192.168.1.21"_s;
        machine.kind = u"kvmd"_s;
        return machine;
    }

    static core::Status live()
    {
        core::Status status;
        status.state = u"online"_s;
        status.signal = true;
        status.width = 1920;
        status.height = 1080;
        return status;
    }

private slots:
    // M6 2g (design 4): a JetKVM of this PC's own wall sends its card the newest key frame of its H.264, which
    // the card's stream decodes as a still; a QKVM server's JetKVM, a kvmd and a server send JPEGs and PNGs.
    void aJetKvmOfThisPcsOwnWallIsDrawnFromItsKeyFrames()
    {
        core::Machine jet = kvm();
        jet.kind = u"jetkvm"_s;
        jet.own = true;
        QCOMPARE(ui::cardCodecOf(jet), engine::Codec::KeyFrameStill);
        jet.own = false;
        QCOMPARE(ui::cardCodecOf(jet), engine::Codec::Still);
        core::Machine own = kvm();
        own.own = true;
        QCOMPARE(ui::cardCodecOf(own), engine::Codec::Still);
        QCOMPARE(ui::cardCodecOf(kvm()), engine::Codec::Still);
    }

    // M6 2h: a machine in use elsewhere (a JetKVM whose one viewer somebody else has) has "Show here" on its card,
    // of this PC's wall and of a server's alike, as the page has it; nothing else of a server's has a button.
    void aMachineInUseElsewhereOffersShowHere()
    {
        core::Status busy;
        busy.state = u"busy"_s;
        busy.errorCode = u"in_use"_s;
        core::Machine jet = kvm();
        jet.kind = u"jetkvm"_s;
        for (const bool own : {true, false}) {
            jet.own = own;
            const WallTile card = ui::cardFor(jet, &busy, 7, false);
            QCOMPARE(card.title, u"In use elsewhere"_s);
            QCOMPARE(card.action, u"Show here"_s);
            QCOMPARE(ui::cardWayOf(jet, &busy), ui::CardWay::ShowHere);
        }
        core::Status online = live();
        QCOMPARE(ui::cardWayOf(jet, &online), ui::CardWay::None);
        QCOMPARE(ui::cardWayOf(jet, nullptr), ui::CardWay::None);
    }

    // From the second reading of c7ec58c, B: a JetKVM of this PC's wall that answers, after an offer of this
    // program's came to nothing (its video does not come through to this PC), says so plainly over its card, with
    // "Show here" to try again; it is online (its dot and its alerts). A server's machine has no such word.
    void aJetKvmWhoseVideoDoesNotComeThroughSaysSoWithShowHere()
    {
        core::Status through = live();
        through.errorCode = u"not_through"_s;
        through.errorMessage = u"The JetKVM answers, but its video does not come through to this PC."_s;
        core::Machine jet = kvm();
        jet.kind = u"jetkvm"_s;
        jet.own = true;
        const WallTile card = ui::cardFor(jet, &through, 7, false);
        QCOMPARE(card.state, u"online"_s);
        QCOMPARE(card.title, u"No video from here"_s);
        QCOMPARE(card.text,
                 u"The JetKVM answers, but its video does not come through to this PC. Show here tries again."_s);
        QCOMPARE(card.action, u"Show here"_s);
        QCOMPARE(ui::cardWayOf(jet, &through), ui::CardWay::ShowHere);
        jet.own = false;
        QCOMPARE(ui::cardWayOf(jet, &through), ui::CardWay::None);
        QCOMPARE(ui::cardFor(jet, &through, 7, false).title, QString());
    }

    void aMachineSpokenToOverPlainHttpSaysSoBeforeItsAddress()
    {
        qkvm::core::Machine machine;
        machine.id = u"k1"_s;
        machine.name = u"NAS"_s;
        machine.host = u"192.168.1.22"_s;
        QCOMPARE(qkvm::ui::cardFor(machine, nullptr, 0, false).host, u"192.168.1.22"_s);
        // What this PC's own wall says of it in its details goes with its card.
        machine.note = u"Over HTTPS now"_s;
        QCOMPARE(qkvm::ui::cardFor(machine, nullptr, 0, false).note, u"Over HTTPS now"_s);
        machine.note.clear();
        machine.plain = true;
        QCOMPARE(qkvm::ui::cardFor(machine, nullptr, 0, false).host, u"http://192.168.1.22"_s);
        // One that is called by where it is keeps its name, and says the way beside it.
        machine.name = machine.host;
        const qkvm::ui::WallTile card = qkvm::ui::cardFor(machine, nullptr, 0, false);
        QCOMPARE(card.name, u"192.168.1.22"_s);
        QCOMPARE(card.host, u"http://192.168.1.22"_s);
        // A VNC server spoken to in the clear says vnc:// before where it is, and not http://, which would read as a
        // web address to open (outside review c9a-2, L4).
        machine.kind = u"vnc"_s;
        machine.host = u"192.168.1.22:5901"_s;
        machine.name = u"Guest"_s;
        QCOMPARE(qkvm::ui::cardFor(machine, nullptr, 0, false).host, u"vnc://192.168.1.22:5901"_s);
    }

    void aMachineThatWasToldToRestartSaysSoWhileItIsAway()
    {
        using qkvm::ui::Restart;
        using qkvm::ui::WallTile;
        const auto card = [](const QString& state) {
            WallTile tile;
            tile.key = u"k1"_s;
            tile.name = u"NAS"_s;
            tile.state = state;
            tile.label = state == u"online"_s ? u"Online"_s : u"Offline"_s;
            tile.title = state == u"online"_s ? QString() : u"Offline"_s;
            tile.text = state == u"online"_s ? QString() : u"Device is unreachable"_s;
            tile.action = state == u"auth"_s ? u"Update login"_s : QString();
            tile.stream = 3;
            tile.line.numbers = u"1920×1080"_s;
            tile.openable = true;
            return tile;
        };
        Restart restart{180'000, false};

        // Told a moment ago, and still there: it has not gone down yet. Its card is as it was.
        WallTile tile = card(u"online"_s);
        QVERIFY(qkvm::ui::whileRestarting(tile, restart, 1'000, false));
        QCOMPARE(tile, card(u"online"_s));
        QVERIFY(!restart.wentDown);

        // Away: that is called what it is, and not an outage. Neither its last picture nor a way
        // to mend a login that is only refused because the KVM is starting.
        for (const QString& state : {u"offline"_s, u"auth"_s, u"error"_s, u"no_signal"_s}) {
            tile = card(state);
            QVERIFY2(qkvm::ui::whileRestarting(tile, restart, 20'000, false), qPrintable(state));
            QCOMPARE(tile.state, u"connecting"_s);
            QCOMPARE(tile.label, u"Rebooting…"_s);
            QCOMPARE(tile.title, u"Rebooting…"_s);
            QCOMPARE(tile.text, u"Back in about a minute."_s);
            QCOMPARE(tile.action, QString());
            QCOMPARE(tile.stream, 0U);
            // What it is, and where, stays.
            QCOMPARE(tile.name, u"NAS"_s);
            QCOMPARE(tile.meta(), u"1920×1080"_s);
            QVERIFY(tile.openable);
        }
        QVERIFY(restart.wentDown);

        // Back, after having been away: over, and its card is its own again.
        tile = card(u"online"_s);
        QVERIFY(!qkvm::ui::whileRestarting(tile, restart, 60'000, false));
        QCOMPARE(tile, card(u"online"_s));
    }

    void aRestartIsWaitedForNoLongerThanItTakes()
    {
        using qkvm::ui::Restart;
        using qkvm::ui::WallTile;
        WallTile away;
        away.state = u"offline"_s;
        away.title = u"Offline"_s;
        // A server's controller takes longer, and says so; and its card shows no readings meanwhile.
        away.server = {{u"power"_s, u"on"_s}};
        Restart restart{qkvm::ui::restartWithinMs, false};
        WallTile tile = away;
        QVERIFY(qkvm::ui::whileRestarting(tile, restart, qkvm::ui::restartWithinMs, true));
        QCOMPARE(tile.text, u"Back in a minute or two."_s);
        QVERIFY(tile.server.isEmpty());
        // Not back when the time is up: it is not coming, and its card says how it is.
        tile = away;
        QVERIFY(!qkvm::ui::whileRestarting(tile, restart, qkvm::ui::restartWithinMs + 1, true));
        QCOMPARE(tile, away);

        // And one that never went down at all is no longer waited for either.
        Restart never{qkvm::ui::restartWithinMs, false};
        WallTile there;
        there.state = u"online"_s;
        QVERIFY(qkvm::ui::whileRestarting(there, never, 170'000, false));
        QVERIFY(!qkvm::ui::whileRestarting(there, never, 180'001, false));
    }

    void aMachineWithAConsoleOfItsOwnSaysSoOnItsCard()
    {
        qkvm::core::Machine machine;
        machine.id = u"k1"_s;
        machine.name = u"NAS"_s;
        QVERIFY(!qkvm::ui::cardFor(machine, nullptr, 0, false).openable);
        machine.page = QUrl(u"http://192.168.1.22/"_s);
        QVERIFY(qkvm::ui::cardFor(machine, nullptr, 0, false).openable);
        // Whether or not the server has said how the machine is.
        qkvm::core::Status status;
        status.state = u"offline"_s;
        QVERIFY(qkvm::ui::cardFor(machine, &status, 0, false).openable);
    }

    void aMachineTheServerHasNotSpokenOfIsConnecting()
    {
        const WallTile card = ui::cardFor(kvm(), nullptr, 7, false);
        QCOMPARE(card.key, u"a"_s);
        QCOMPARE(card.name, u"Build server"_s);
        QCOMPARE(card.host, u"192.168.1.21"_s);
        QCOMPARE(card.stream, 7U);
        QCOMPARE(card.state, u"connecting"_s);
        QCOMPARE(card.title, u"Connecting…"_s);
    }

    void aLiveMachineSaysNothingOverItsPicture()
    {
        core::Status status = live();
        status.powerIsKnown = true;
        status.power = true;
        status.temperature = 41.4;
        const WallTile card = ui::cardFor(kvm(), &status, 7, false);
        QCOMPARE(card.state, u"online"_s);
        QCOMPARE(card.title, QString());
        QCOMPARE(card.text, QString());
        QCOMPARE(card.meta(), u"1920×1080 · Power on · 41°C"_s);
        QVERIFY(card.server.isEmpty());
    }

    void noSignalSaysWhatThatUsuallyMeans()
    {
        core::Status status;
        status.state = u"no_signal"_s;
        status.signal = false;
        const WallTile card = ui::cardFor(kvm(), &status, 7, false);
        QCOMPARE(card.title, u"No signal"_s);
        QCOMPARE(card.text, u"The computer is off, asleep or not plugged into the KVM."_s);
    }

    void anOfflineMachineSaysWhyAndSinceWhen()
    {
        core::Status status;
        status.state = u"offline"_s;
        status.lastSeenSecondsAgo = 240;
        WallTile card = ui::cardFor(kvm(), &status, 7, false);
        QCOMPARE(card.title, u"Offline"_s);
        QCOMPARE(card.text, u"Device is unreachable · last seen 4 min ago"_s);

        status.errorMessage = u"Timed out"_s;
        card = ui::cardFor(kvm(), &status, 7, false);
        QCOMPARE(card.text, u"Timed out · last seen 4 min ago"_s);
    }

    void aRefusedLoginShowsTheServersSentence()
    {
        core::Status status;
        status.state = u"auth"_s;
        status.errorCode = u"auth"_s;
        status.errorMessage = u"The KVM refused the user name or password"_s;
        const WallTile card = ui::cardFor(kvm(), &status, 7, false);
        QCOMPARE(card.title, u"Login failed"_s);
        QCOMPARE(card.text, u"The KVM refused the user name or password"_s);
    }

    void aKvmOfThisPcsOwnWallHasTheWayToMendItOnItsCard()
    {
        // A KVM that the program speaks to itself: this PC's own wall says so, and nobody else.
        core::Machine own = kvm();
        own.own = true;

        // It refused the sign-in: the way to the box that changes it, in the page's words.
        core::Status refused;
        refused.state = u"auth"_s;
        refused.errorCode = u"auth_failed"_s;
        refused.errorMessage = u"Login rejected - check the username and password"_s;
        WallTile card = ui::cardFor(own, &refused, 7, false);
        QCOMPARE(card.title, u"Login failed"_s);
        QCOMPARE(card.text, u"Login rejected - check the username and password"_s);
        QCOMPARE(card.action, u"Update login"_s);
        QCOMPARE(ui::cardWayOf(own, &refused), ui::CardWay::UpdateLogin);
        // So where no password is kept for it: that is mended in the same box.
        refused.errorCode = u"no_password"_s;
        QCOMPARE(ui::cardFor(own, &refused, 7, false).action, u"Update login"_s);

        // It shows another certificate than it is known by: the way to the look at the two.
        core::Status another;
        another.state = u"error"_s;
        another.errorCode = u"cert_mismatch"_s;
        another.errorMessage = u"Certificate does not match the one saved for this device"_s;
        card = ui::cardFor(own, &another, 7, false);
        QCOMPARE(card.title, u"Problem"_s);
        QCOMPARE(card.text, u"Certificate does not match the one saved for this device"_s);
        QCOMPARE(card.action, u"Review certificate"_s);
        QCOMPARE(ui::cardWayOf(own, &another), ui::CardWay::ReviewCertificate);

        // Another JetKVM (or server) answers at its address (J5): the way to the box that changes it, where its
        // password is typed to take the one that answers now.
        core::Status otherOne;
        otherOne.state = u"error"_s;
        otherOne.errorCode = u"another_machine"_s;
        otherOne.errorMessage = u"Another JetKVM answers at this address"_s;
        QCOMPARE(ui::cardFor(own, &otherOne, 7, false).action, u"Update login"_s);
        QCOMPARE(ui::cardWayOf(own, &otherOne), ui::CardWay::UpdateLogin);
        QCOMPARE(ui::cardWayOf(kvm(), &otherOne), ui::CardWay::None); // (a server's own card: its page offers it)
        // A server's card that asks whether the computer at its place, which gives a number of its own now, is its
        // server (the owner's decision of 2026-11-22): the way to that question, Yes or No.
        core::Status asking = otherOne;
        asking.errorMessage = u"The server at this address gives a number of its own now"_s;
        asking.asksItsServer = true;
        QCOMPARE(ui::cardFor(own, &asking, 7, false).action, u"Is it this server?"_s);
        QCOMPARE(ui::cardFor(own, &asking, 7, false).text, asking.errorMessage);
        QCOMPARE(ui::cardWayOf(own, &asking), ui::CardWay::ConfirmServer);
        QCOMPARE(ui::cardWayOf(kvm(), &asking), ui::CardWay::None);

        // Any other trouble has no button, and neither has a KVM that is simply there, or one
        // that was not spoken of yet.
        another.errorCode = u"bad_response"_s;
        QCOMPARE(ui::cardFor(own, &another, 7, false).action, QString());
        QCOMPARE(ui::cardWayOf(own, &another), ui::CardWay::None);
        for (const QString& state : {u"online"_s, u"no_signal"_s, u"offline"_s, u"connecting"_s}) {
            core::Status status = live();
            status.state = state;
            QVERIFY2(ui::cardFor(own, &status, 7, false).action.isEmpty(), qPrintable(state));
            QCOMPARE(ui::cardWayOf(own, &status), ui::CardWay::None);
        }
        QCOMPARE(ui::cardFor(own, nullptr, 7, false).action, QString());
        QCOMPARE(ui::cardWayOf(own, nullptr), ui::CardWay::None);
    }

    // (0.6.0) A KVM that needs a two-factor code did not fail, and is not said to have: its label is "Needs a code",
    // its colour that of a KVM in use elsewhere, never the red of a trouble, though its state is a refused login's
    // (which is what an app before 0.6.0 shows). Its button leads to the box the code is typed in: of this PC's own
    // wall, and of a server's, whose session it is there (API-CHANGES-0.6.0, pikvm2fa).
    void aKvmThatNeedsATwoFactorCodeSaysSoAndIsNoFailure()
    {
        core::Status needing;
        needing.state = u"auth"_s;
        needing.errorCode = u"code_needed"_s;
        needing.errorMessage = u"This KVM asks for a two-factor code to sign in, and qKVM has no session on it yet: it "
                               "keeps none over a restart of its own."_s;
        for (const bool ofThisPc : {true, false}) {
            core::Machine machine = kvm();
            machine.own = ofThisPc;
            const WallTile card = ui::cardFor(machine, &needing, 7, false);
            QCOMPARE(card.state, u"auth"_s);
            QCOMPARE(card.tone, u"busy"_s);
            QCOMPARE(card.label, u"Needs a code"_s);
            QCOMPARE(card.title, u"Needs a code"_s);
            QCOMPARE(card.text, needing.errorMessage);
            QCOMPARE(card.action, u"Type the code"_s);
            QCOMPARE(ui::cardWayOf(machine, &needing), ui::CardWay::TypeCode);
        }
        // What the card is painted by: the colour it is given, and its own state's where it is given none.
        core::Status refused = needing;
        refused.errorCode = u"auth_failed"_s;
        const auto toneOf = [](const core::Status& status) {
            ui::WallModel model;
            model.setTiles({ui::cardFor(kvm(), &status, 7, false)});
            return model.index(0, 0).data(ui::WallModel::ToneRole).toString();
        };
        QCOMPARE(toneOf(needing), u"busy"_s);
        QCOMPARE(toneOf(refused), u"auth"_s);
        QCOMPARE(toneOf(live()), u"online"_s);
        // A login that was refused is one still, on this PC's own wall and on a server's; and a KVM that is away while
        // it needs a code is away.
        core::Machine own = kvm();
        own.own = true;
        const WallTile failed = ui::cardFor(own, &refused, 7, false);
        QCOMPARE(failed.label, u"Login failed"_s);
        QCOMPARE(failed.title, u"Login failed"_s);
        QVERIFY(failed.tone.isEmpty());
        QCOMPARE(failed.action, u"Update login"_s);
        core::Status away = needing;
        away.state = u"offline"_s;
        away.errorCode = u"unreachable"_s;
        const WallTile gone = ui::cardFor(own, &away, 7, false);
        QCOMPARE(gone.label, u"Offline"_s);
        QVERIFY(gone.tone.isEmpty());
        QCOMPARE(gone.action, QString());
        // One that restarts, and needs a code as it comes up, is restarting for as long as that takes.
        WallTile restarting = ui::cardFor(own, &needing, 7, false);
        ui::Restart restart{180'000, false};
        QVERIFY(ui::whileRestarting(restarting, restart, 20'000, false));
        QVERIFY(restarting.tone.isEmpty());
        QCOMPARE(restarting.state, u"connecting"_s);
    }

    void noOtherMachineHasAButtonOnItsCard()
    {
        // What a QKVM server lists is mended on the server's page: whatever it says of a machine,
        // the card has no button, and leads nowhere.
        core::Status refused;
        refused.state = u"auth"_s;
        refused.errorCode = u"auth_failed"_s;
        core::Status another;
        another.state = u"error"_s;
        another.errorCode = u"cert_mismatch"_s;
        for (const core::Status& status : {refused, another}) {
            const WallTile card = ui::cardFor(kvm(), &status, 7, false);
            QVERIFY(!card.title.isEmpty());
            QCOMPARE(card.action, QString());
            QCOMPARE(ui::cardWayOf(kvm(), &status), ui::CardWay::None);
        }
        // Nor a server seen through its controller.
        core::Machine server = kvm();
        server.hasPicture = false;
        refused.hasPicture = false;
        refused.server = core::ServerReadings{};
        QCOMPARE(ui::cardFor(server, &refused, 0, false).action, QString());
    }

    void aStateTheProgramDoesNotKnowIsAProblem()
    {
        core::Status status;
        status.state = u"something_new"_s;
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).title, u"Problem"_s);
    }

    void aPowerLightThatSaysOffUnderAPictureIsNotBelieved()
    {
        core::Status status = live();
        status.powerIsKnown = true;
        status.power = false;
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).meta(), u"1920×1080"_s);
        // Without a picture it is believed.
        status.signal = false;
        status.width = 0;
        status.height = 0;
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).meta(), u"Power off"_s);
    }

    void aPowerThatIsNoWitnessIsSaidToBeUnknownAndWhyInItsDetails()
    {
        // (Web 0.3.2, app.js machineText and powerNote.) Off beside a picture where the wall can say why (its board's
        // note), or on a KVM with several inputs, whose board may be another computer's: "Power unknown", the why
        // whole in its Details. Without either, nothing, as before.
        const QString unwired = u"The KVM's board says the power light is off while the screen shows a picture: its "
                                "power-LED wires are probably not connected."_s;
        core::Status status = live();
        status.powerIsKnown = true;
        status.power = false;
        status.powerNoteCode = u"power_led_unwired"_s;
        status.powerNote = unwired;
        WallTile card = ui::cardFor(kvm(), &status, 7, false);
        QCOMPARE(card.meta(), u"1920×1080 · Power unknown"_s);
        QCOMPARE(card.powerNote, unwired);
        // Several inputs: unknown, with no why.
        status.powerNoteCode.clear();
        status.powerNote.clear();
        status.ports = {core::Port{u"PC"_s, false}, core::Port{u"Server"_s, false}};
        status.shownPort = 0;
        card = ui::cardFor(kvm(), &status, 7, false);
        QVERIFY2(card.meta().endsWith(u" · Power unknown"_s), qPrintable(card.meta()));
        QVERIFY(card.powerNote.isEmpty());
        // Its picture gone, the board is believed: off, and nothing more.
        status.ports.clear();
        status.shownPort = -1;
        status.powerNote = unwired;
        status.signal = false;
        status.width = 0;
        status.height = 0;
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).meta(), u"Power off"_s);
        // A server's panel says its own power: no note of a KVM's wires there.
        core::Machine server = kvm();
        server.hasPicture = false;
        status.hasPicture = false;
        QVERIFY(ui::cardFor(server, &status, 0, false).powerNote.isEmpty());
    }

    void aBoardThatSaysOffBesideAVideoNoLookHasSeenIsNotSaidToBeOff()
    {
        // The third re-check of the outside review of 0.2.1, t2.1: another computer came onto the KVM's screen, and no
        // look since has said its video (its signal and size were let go of): its board's "off" may be of a running
        // machine, and the card says "Power unknown", never "Power off". Once a look has said that there is no picture,
        // the board is believed. (Planted: no look at videoUnsure: "Power off" is said.)
        core::Status status = live();
        status.powerIsKnown = true;
        status.power = false;
        status.signal.reset();
        status.width = 0;
        status.height = 0;
        status.ports = {core::Port{u"PC"_s, false}, core::Port{u"Server"_s, false}};
        status.shownPort = 1;
        status.videoUnsure = true;
        const WallTile unsure = ui::cardFor(kvm(), &status, 7, false);
        QVERIFY2(unsure.meta().endsWith(u" · Power unknown"_s), qPrintable(unsure.meta()));
        QVERIFY2(!unsure.meta().contains(u"Power off"_s), qPrintable(unsure.meta()));
        // Where its switch was not read it says nothing of the power, and still not that it is off.
        status.ports.clear();
        status.shownPort = -1;
        QVERIFY2(!ui::cardFor(kvm(), &status, 7, false).meta().contains(u"Power off"_s), "off, with no input read");
        // A look that has said no picture since: believed.
        status.videoUnsure = false;
        status.signal = false;
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).meta(), u"Power off"_s);
    }

    void aFingerbotIsSaidAndItsBatteryWhereThatIsLow()
    {
        // As the page's footer says it (app.js, machineParts), a low battery among what its line does not leave out: on
        // the card, and with it in the machine's details.
        core::Status status = live();
        status.fingerbot = core::Fingerbot{80, false};
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).meta(), u"1920×1080 · Fingerbot"_s);
        status.fingerbot = core::Fingerbot{12, true};
        status.powerIsKnown = true;
        status.power = true;
        status.keyboard = false;
        status.temperature = 43.4;
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).meta(),
                 u"1920×1080 · Power on · 43°C · Fingerbot battery low (12%) · USB not connected"_s);
        // Its battery not asked yet: that it has one.
        status.fingerbot = core::Fingerbot{};
        QVERIFY(ui::cardFor(kvm(), &status, 7, false).meta().contains(u" · Fingerbot · "_s));
    }

    void whatIsInItsDriveIsSaidToEverybodyWhoSeesTheCard()
    {
        // As the page's footer says it (app.js, metaText): after what it says of the machine, "CD: debian-13.iso",
        // "Flash: ...", "Disk: ...", and "Media: ..." for a drive it has no word for. On every card, a server's too.
        core::Status status = live();
        status.media = core::MountedMedia{};
        status.media->drive = u"cd"_s;
        status.media->name = u"debian-13.iso"_s;
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).meta(), u"1920×1080 · CD: debian-13.iso"_s);
        status.media->drive = u"flash"_s;
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).meta(), u"1920×1080 · Flash: debian-13.iso"_s);
        status.media->drive = u"disk"_s;
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).meta(), u"1920×1080 · Disk: debian-13.iso"_s);
        status.media->drive = u"tape"_s;
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).meta(), u"1920×1080 · Media: debian-13.iso"_s);
        // Where nothing else is said of the machine, that alone.
        status.media->drive = u"cd"_s;
        status.width = 0;
        status.height = 0;
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).meta(), u"CD: debian-13.iso"_s);
        // A server whose controller shows its panel: its model, and what is in its drive.
        core::Machine server = kvm();
        server.hasPicture = false;
        status.hasPicture = false;
        status.model = u"SRV-2200"_s;
        status.server = core::ServerReadings{};
        QCOMPARE(ui::cardFor(server, &status, 0, false).meta(), u"SRV-2200 · CD: debian-13.iso"_s);
        // Nothing in it: nothing more is said.
        status.media.reset();
        QCOMPARE(ui::cardFor(server, &status, 0, false).meta(), u"SRV-2200"_s);
    }

    void aKeyboardThatIsNotPluggedInIsSaid()
    {
        core::Status status = live();
        status.keyboard = false;
        QCOMPARE(ui::cardFor(kvm(), &status, 7, false).meta(), u"1920×1080 · USB not connected"_s);
    }

    void aKvmWithSeveralComputersShowsItsPorts()
    {
        core::Status status = live();
        status.ports = {{u"Router"_s, false}, {QString(), false}, {QString(), true}};
        status.shownPort = 1;
        const WallTile card = ui::cardFor(kvm(), &status, 7, false);
        QCOMPARE(card.meta(), u"Port 2 · 1920×1080"_s);
        QCOMPARE(card.ports.size(), 3);
        const QVariantMap first = card.ports[0].toMap();
        QCOMPARE(first[u"label"_s].toString(), u"1"_s);
        QCOMPARE(first[u"hint"_s].toString(), u"Router of Build server: not on screen"_s);
        QCOMPARE(first[u"shown"_s].toBool(), false);
        const QVariantMap second = card.ports[1].toMap();
        QCOMPARE(second[u"hint"_s].toString(), u"Port 2 of Build server: on screen now"_s);
        QCOMPARE(second[u"shown"_s].toBool(), true);
        const QVariantMap third = card.ports[2].toMap();
        QCOMPARE(third[u"hint"_s].toString(), u"Port 3 of Build server: nothing connected"_s);
        QCOMPARE(third[u"empty"_s].toBool(), true);
    }

    // Where its keys and text would name no computer on its screen (core::aimed gives none), its card says so, and its
    // large view offers no Ctrl+Alt+Del, Alt+F4 or Type text then, as the page's renderControl offers none while no
    // input is lit: several inputs and which is on screen not known, or a server 0.4.0's machine not heard of yet.
    void aMachineWhoseKeysWouldNameNoComputerOnScreenSaysSo()
    {
        core::Status shown = live();
        shown.ports = {{QString(), false}, {QString(), false}};
        shown.shownPort = 0;
        core::Status unknown = live();
        unknown.severalInputs = true;
        core::Machine own = kvm();
        own.own = true;
        QVERIFY(!ui::cardFor(own, &shown, 7, false).keysUnnamed);
        QVERIFY(ui::cardFor(own, &unknown, 7, false).keysUnnamed);
        QVERIFY(!ui::cardFor(own, nullptr, 7, false).keysUnnamed);
        const core::Status single = live();
        QVERIFY(!ui::cardFor(own, &single, 7, false).keysUnnamed);
        core::Machine named = kvm();
        named.target = u"9f86d081884c7d659a2feaa0c55ad015"_s;
        QVERIFY(!ui::cardFor(named, &shown, 7, false).keysUnnamed);
        QVERIFY(ui::cardFor(named, &unknown, 7, false).keysUnnamed);
        QVERIFY(ui::cardFor(named, nullptr, 7, false).keysUnnamed);
        // (A server before 0.4.0 names none, and is sent its keys as before.)
        QVERIFY(!ui::cardFor(kvm(), &unknown, 7, false).keysUnnamed);
        QVERIFY(!ui::cardFor(kvm(), nullptr, 7, false).keysUnnamed);
    }

    void aServerShowsHowItIsDoingInPlaceOfAPicture()
    {
        core::Machine machine = kvm();
        machine.kind = u"redfish"_s;
        machine.hasPicture = false;
        core::Status status;
        status.state = u"online"_s;
        status.hasPicture = false;
        status.power = true;
        status.temperature = 38.0;
        status.model = u"Example board"_s;
        core::ServerReadings readings;
        readings.health = u"Warning"_s;
        readings.locator = true;
        readings.fans = 6;
        readings.fansRunning = 5;
        readings.fansNotWell = 1;
        readings.processor = u"Example processor"_s;
        readings.processors = 2;
        readings.memoryGib = 256.0;
        status.server = readings;

        // No picture of it has come: it names no stream, whatever stream is kept ready for it.
        const WallTile card = ui::cardFor(machine, &status, 7, false);
        QCOMPARE(card.stream, 0U);
        QCOMPARE(card.meta(), u"Example board"_s);
        QCOMPARE(card.server[u"power"_s].toString(), u"on"_s);
        QCOMPARE(card.server[u"tone"_s].toString(), u"warn"_s);
        QCOMPARE(card.server[u"locating"_s].toBool(), true);
        QCOMPARE(card.server[u"hardware"_s].toString(), u"2 × Example processor · 256 GiB"_s);
        const QVariantList shown = card.server[u"readings"_s].toList();
        QCOMPARE(shown.size(), 3);
        QCOMPARE(shown[0].toMap()[u"label"_s].toString(), u"Health"_s);
        QCOMPARE(shown[0].toMap()[u"value"_s].toString(), u"Warning"_s);
        QCOMPARE(shown[0].toMap()[u"tone"_s].toString(), u"warn"_s);
        QCOMPARE(shown[1].toMap()[u"value"_s].toString(), u"38 °C"_s);
        QCOMPARE(shown[2].toMap()[u"label"_s].toString(), u"Fans · 1 not well"_s);
        QCOMPARE(shown[2].toMap()[u"value"_s].toString(), u"5 running"_s);

        // Only a controller that says the server is off makes it "Off".
        status.power = false;
        QCOMPARE(ui::cardFor(machine, &status, 0, false).server[u"power"_s].toString(), u"off"_s);
        status.power.reset();
        QCOMPARE(ui::cardFor(machine, &status, 0, false).server[u"power"_s].toString(), u"on"_s);
    }

    void aServersCardSaysWhyItsScreenIsNotShown()
    {
        // As the page's panel says it (app.js, panel-why): where its screen could be had and is not, why, for as long
        // as that stands; and nothing of it where nothing stands in the way.
        core::Machine machine = kvm();
        machine.kind = u"redfish"_s;
        machine.hasPicture = false;
        core::Status status;
        status.state = u"online"_s;
        status.hasPicture = false;
        status.power = true;
        core::ServerReadings readings;
        readings.health = u"OK"_s;
        status.server = readings;
        QCOMPARE(ui::cardFor(machine, &status, 0, false).server[u"why"_s].toString(), QString());
        status.server->noScreen = u"Someone else is using the server's console"_s;
        QCOMPARE(ui::cardFor(machine, &status, 0, false).server[u"why"_s].toString(),
                 u"Its screen is not shown: Someone else is using the server's console"_s);
    }

    void aServersCardSaysThatItsSetupOverrideMayBeSet()
    {
        // (Review 4's MEDIUM 1.) A start into BIOS setup that did not end: the card says it, as its driver words it,
        // for as long as that stands; nothing of it where nothing stands.
        core::Machine machine = kvm();
        machine.kind = u"redfish"_s;
        machine.hasPicture = false;
        core::Status status;
        status.state = u"online"_s;
        status.hasPicture = false;
        status.power = true;
        status.server = core::ServerReadings{};
        QCOMPARE(ui::cardFor(machine, &status, 0, false).server[u"setupLeft"_s].toString(), QString());
        status.server->setupLeft = u"Its BIOS setup boot override may be set."_s;
        QCOMPARE(ui::cardFor(machine, &status, 0, false).server[u"setupLeft"_s].toString(),
                 u"Its BIOS setup boot override may be set."_s);
    }

    void anAmtPcsCardSaysItsPowerInItsOwnWord()
    {
        // This PC's own PC with Intel AMT (AmtDevice): where "On" or "Off" is not all of it ("Shutting down",
        // "Resetting"), the word its driver says; and a shutdown that is late, what to make of it. Nothing of either
        // where there is nothing to say.
        core::Machine machine = kvm();
        machine.kind = u"amt"_s;
        machine.hasPicture = false;
        core::Status status;
        status.state = u"online"_s;
        status.hasPicture = false;
        status.powerIsKnown = true;
        status.power = true;
        status.server = core::ServerReadings{};
        WallTile card = ui::cardFor(machine, &status, 0, false);
        QCOMPARE(card.server[u"power"_s].toString(), u"on"_s);
        QCOMPARE(card.server[u"powerWord"_s].toString(), QString());
        QCOMPARE(card.server[u"powerLate"_s].toString(), QString());
        status.server->powerWord = u"Shutting down"_s;
        status.server->powerLate = u"It was asked to shut down more than 3 minutes ago and is still on."_s;
        card = ui::cardFor(machine, &status, 0, false);
        QCOMPARE(card.server[u"power"_s].toString(), u"on"_s);
        QCOMPARE(card.server[u"powerWord"_s].toString(), u"Shutting down"_s);
        QCOMPARE(card.server[u"powerLate"_s].toString(),
                 u"It was asked to shut down more than 3 minutes ago and is still on."_s);
    }

    void anAmtPcOverPlainHttpSaysSoAndItsPowerWordUnderItsScreen()
    {
        // (0.4.0, C2r and C4r) As the page's tile says it (app.js, machineText and powerNote): a PC with Intel AMT
        // reached over plain HTTP says so on its line, every time, after what it is; with its screen on the card, the
        // line has its power word where "On" or "Off" is not all of it; and a shutdown that is late is in its Details.
        core::Machine machine = kvm();
        machine.kind = u"amt"_s;
        machine.hasPicture = false;
        core::Status status;
        status.state = u"online"_s;
        status.hasPicture = false;
        status.powerIsKnown = true;
        status.power = true;
        status.model = u"Example Mini"_s;
        status.server = core::ServerReadings{};
        WallTile card = ui::cardFor(machine, &status, 0, false);
        QCOMPARE(card.meta(), u"Example Mini"_s);
        QCOMPARE(card.powerNote, QString());
        status.server->overPlainHttp = true;
        status.server->powerWord = u"Shutting down"_s;
        status.server->powerLate = u"It was asked to shut down more than 3 minutes ago and is still on."_s;
        card = ui::cardFor(machine, &status, 0, false);
        QCOMPARE(card.meta(), u"Example Mini · over plain HTTP"_s);
        QCOMPARE(card.powerNote, u"It was asked to shut down more than 3 minutes ago and is still on."_s);
        status.model.clear();
        QCOMPARE(ui::cardFor(machine, &status, 0, false).meta(), u"over plain HTTP"_s);
        // Its screen on the card: what the panel would have said, then how it is reached.
        status.width = 1280;
        status.height = 1024;
        status.temperature = 41.4;
        QCOMPARE(ui::cardFor(machine, &status, 0, false).meta(),
                 u"1280×1024 · 41°C · Shutting down · over plain HTTP"_s);
        status.server->overPlainHttp = false;
        status.server->powerWord.clear();
        QCOMPARE(ui::cardFor(machine, &status, 0, false).meta(), u"1280×1024 · 41°C"_s);
    }

    // The outside reviews of 0.4.0's AMT tile: the power word of a PC with Intel AMT whose screen is on its card is on
    // its line whether or not its status says how large the screen is (F2 of the code review: it was in neither line
    // nor panel); "over plain HTTP" is on its line whatever its status says of a picture (F2 of the security review:
    // a status with no `picture` hid it); "Off" is its panel's word where the board says nothing (F3).
    void anAmtPcSaysItsPowerAndPlainHttpWhateverItsStatusLeavesOut()
    {
        core::Machine machine = kvm();
        machine.kind = u"amt"_s;
        machine.hasPicture = false;
        core::Status status;
        status.state = u"online"_s;
        status.hasPicture = false;
        status.hasScreen = true;
        status.powerIsKnown = true;
        status.power = true;
        status.model = u"Example Mini"_s;
        status.server = core::ServerReadings{};
        status.server->powerWord = u"Shutting down"_s;
        // Its screen on the card, no size said: the word on its line, as the panel is not shown.
        WallTile card = ui::cardFor(machine, &status, 7, true);
        QCOMPARE(card.stream, quint32{7});
        QVERIFY(card.server.isEmpty());
        QCOMPARE(card.meta(), u"Shutting down"_s);
        // Its panel shown: the panel says it, the line says which machine it is.
        card = ui::cardFor(machine, &status, 0, false);
        QVERIFY(!card.server.isEmpty());
        QCOMPARE(card.server.value(u"powerWord"_s).toString(), u"Shutting down"_s);
        QCOMPARE(card.meta(), u"Example Mini"_s);
        // A status that says nothing of a picture (read as one that has a picture): over plain HTTP all the same.
        status.server->overPlainHttp = true;
        status.hasPicture = true;
        QVERIFY2(ui::cardFor(machine, &status, 0, false).meta().endsWith(u"over plain HTTP"_s),
                 qPrintable(ui::cardFor(machine, &status, 0, false).meta()));
        QVERIFY2(ui::cardFor(machine, &status, 7, true).meta().endsWith(u"over plain HTTP"_s),
                 qPrintable(ui::cardFor(machine, &status, 7, true).meta()));
        // "Off" said where the board says nothing: the panel's word, not left to "on"; never on the line.
        status.hasPicture = false;
        status.power.reset();
        status.server->powerWord = u"Off"_s;
        card = ui::cardFor(machine, &status, 7, true);
        QCOMPARE(card.meta(), u"over plain HTTP"_s);
        card = ui::cardFor(machine, &status, 0, false);
        QCOMPARE(card.server.value(u"powerWord"_s).toString(), u"Off"_s);
    }

    // A PC with Intel AMT whose status says nothing of a picture (read as one that has one), with its screen on its
    // card: its power word on its line and its late shutdown in its Details, as its panel, not on the card, would have
    // said them, and over plain HTTP; read from a server's status as it comes (the outside security review of 0.4.0,
    // F3; the outside review of 0.4.0, F1). And one whose board says nothing, whose server says "Off": no sentence that
    // it is still on beside that (F2).
    void anAmtPcsScreenCarriesWhatItsPanelWouldSay()
    {
        const QString late = u"It was asked to shut down more than 3 minutes ago and is still on."_s;
        const auto read = [&late](const QJsonValue& power, const QString& word) {
            const QJsonObject row{
                {u"state"_s, u"online"_s},
                {u"screen"_s, true},
                {u"model"_s, u"Example Mini"_s},
                {u"atx"_s, QJsonObject{{u"enabled"_s, true}, {u"power"_s, power}}},
                {u"server"_s,
                 QJsonObject{{u"power"_s, word}, {u"amt"_s, QJsonObject{{u"shutdown"_s, late}, {u"plain"_s, true}}}}}};
            const auto all = core::statusFrom(QJsonDocument(QJsonObject{{u"pc"_s, row}}).toJson());
            return all ? all.value().value(u"pc"_s) : core::Status{};
        };
        core::Machine machine = kvm();
        machine.kind = u"amt"_s;
        machine.hasPicture = false;
        core::Status status = read(true, u"Shutting down"_s);
        QVERIFY(status.hasPicture);
        if (!status.server) {
            QFAIL("read with no server part");
        }
        QCOMPARE(status.server->powerWord, u"Shutting down"_s);
        QCOMPARE(status.server->powerLate, late);
        // Its screen on the card, in place of its panel.
        WallTile card = ui::cardFor(machine, &status, 7, true);
        QCOMPARE(card.stream, quint32{7});
        QVERIFY(card.server.isEmpty());
        QCOMPARE(card.meta(), u"Shutting down · over plain HTTP"_s);
        QCOMPARE(card.powerNote, late);
        // Its panel on the card: the panel says both.
        card = ui::cardFor(machine, &status, 0, false);
        QVERIFY(!card.server.isEmpty());
        QCOMPARE(card.server.value(u"powerWord"_s).toString(), u"Shutting down"_s);
        QCOMPARE(card.server.value(u"powerLate"_s).toString(), late);
        // Its board says nothing, its server "Off": Off, and no sentence that it is still on, on the card or in its
        // Details, whichever the card shows.
        status = read(QJsonValue(), u"Off"_s);
        QVERIFY(!status.power.has_value());
        if (!status.server) {
            QFAIL("read with no server part");
        }
        QCOMPARE(status.server->powerWord, u"Off"_s);
        QCOMPARE(status.server->powerLate, QString());
        card = ui::cardFor(machine, &status, 7, true);
        QCOMPARE(card.meta(), u"over plain HTTP"_s);
        QCOMPARE(card.powerNote, QString());
        card = ui::cardFor(machine, &status, 0, false);
        QCOMPARE(card.server.value(u"powerWord"_s).toString(), u"Off"_s);
        QCOMPARE(card.server.value(u"powerLate"_s).toString(), QString());
        QCOMPARE(card.powerNote, QString());
    }

    void anAmtPcsPanelSaysWhatItIs()
    {
        // As the page's panel says it (app.js, the panel's tag): a PC with Intel AMT is said as a server is, and is no
        // server: its panel says its kind, which a server's controller's does not.
        core::Machine machine = kvm();
        machine.kind = u"amt"_s;
        machine.hasPicture = false;
        core::Status status;
        status.state = u"online"_s;
        status.hasPicture = false;
        status.power = true;
        status.server = core::ServerReadings{};
        QCOMPARE(ui::cardFor(machine, &status, 0, false).server[u"kind"_s].toString(), u"amt"_s);
        machine.kind = u"redfish"_s;
        QCOMPARE(ui::cardFor(machine, &status, 0, false).server[u"kind"_s].toString(), u"redfish"_s);
    }

    // What a start into BIOS setup that did not end may have left is carried on the card whatever it shows: its panel
    // says it, and where a picture stands in its stead, its line does (WallTile::setupLeft).
    void aCardCarriesWhatAStartIntoSetupMayHaveLeftWhateverItShows()
    {
        core::Machine machine = kvm();
        machine.kind = u"redfish"_s;
        machine.hasPicture = false;
        core::Status status;
        status.state = u"online"_s;
        status.hasPicture = false;
        status.hasScreen = true;
        status.power = true;
        status.width = 1024;
        status.height = 768;
        core::ServerReadings readings;
        readings.setupLeft = u"Its next boot may land in the BIOS setup."_s;
        status.server = readings;
        WallTile card = ui::cardFor(machine, &status, 0, false);
        QVERIFY(!card.server.isEmpty());
        QCOMPARE(card.server.value(u"setupLeft"_s).toString(), u"Its next boot may land in the BIOS setup."_s);
        QCOMPARE(card.setupLeft, u"Its next boot may land in the BIOS setup."_s);
        // Its screen shown: no panel, and the note still carried, for its line.
        card = ui::cardFor(machine, &status, 7, true);
        QCOMPARE(card.stream, 7U);
        QVERIFY(card.server.isEmpty());
        QCOMPARE(card.setupLeft, u"Its next boot may land in the BIOS setup."_s);
        // And the model gives it to the card.
        ui::WallModel model;
        model.setTiles({card});
        QCOMPARE(model.index(0, 0).data(ui::WallModel::SetupLeftRole).toString(),
                 u"Its next boot may land in the BIOS setup."_s);
        QCOMPARE(model.roleNames().value(ui::WallModel::SetupLeftRole), QByteArray("setupLeft"));
        // Read off: nothing.
        status.server->setupLeft.clear();
        QCOMPARE(ui::cardFor(machine, &status, 7, true).setupLeft, QString());
    }

    void aServerThatRunsShowsItsOwnScreenOnceAPictureOfItHasCome()
    {
        core::Machine machine = kvm();
        machine.kind = u"redfish"_s;
        machine.hasPicture = false;
        core::Status status;
        status.state = u"online"_s;
        status.hasPicture = false;
        status.hasScreen = true;
        status.power = true;
        status.temperature = 38.0;
        status.model = u"Example board"_s;
        core::ServerReadings readings;
        readings.health = u"OK"_s;
        status.server = readings;

        // Before the first picture: how it is doing, and which machine it is.
        WallTile card = ui::cardFor(machine, &status, 7, false);
        QCOMPARE(card.stream, 0U);
        QVERIFY(!card.server.isEmpty());
        QCOMPARE(card.meta(), u"Example board"_s);

        // With one: its screen, as a KVM's card shows a screen, and nothing said over it.
        status.width = 1024;
        status.height = 768;
        card = ui::cardFor(machine, &status, 7, true);
        QCOMPARE(card.stream, 7U);
        QVERIFY(card.server.isEmpty());
        QCOMPARE(card.title, QString());
        QCOMPARE(card.text, QString());
        QCOMPARE(card.state, u"online"_s);
        // The line under it says what the panel would have. Good health is not news.
        QCOMPARE(card.meta(), u"1024×768 · 38°C"_s);

        // A fault does not cover the screen of a server that runs: the card's edge says the rest,
        // and the line names the fault.
        status.state = u"error"_s;
        status.server->health = u"Critical"_s;
        card = ui::cardFor(machine, &status, 7, true);
        QCOMPARE(card.stream, 7U);
        QVERIFY(card.server.isEmpty());
        QCOMPARE(card.title, QString());
        QCOMPARE(card.state, u"error"_s);
        QCOMPARE(card.meta(), u"1024×768 · 38°C · Critical"_s);

        // Switched off, what its controller says of it is what there is to see: not a last picture.
        status.state = u"no_signal"_s;
        status.power = false;
        card = ui::cardFor(machine, &status, 7, true);
        QCOMPARE(card.stream, 0U);
        QCOMPARE(card.server[u"power"_s].toString(), u"off"_s);

        // And a server without a stream is never shown as one with a screen.
        status.state = u"online"_s;
        status.power = true;
        card = ui::cardFor(machine, &status, 0, true);
        QCOMPARE(card.stream, 0U);
        QVERIFY(!card.server.isEmpty());
    }

    // What a card's line says besides its name and address, in the three parts that give way one after the other where
    // the line is too short (app.js, metaParts): which machine it is, its numbers, and what stays whatever happens.
    void whatALineSaysIsInThePartsThatGiveWay()
    {
        using qkvm::ui::LineWords;
        // A PC with Intel AMT, reached over its plain port, by a still of three minutes ago.
        core::Machine pc = kvm();
        pc.kind = u"amt"_s;
        pc.hasPicture = false;
        core::Status status;
        status.state = u"online"_s;
        status.hasPicture = false;
        status.hasScreen = true;
        status.model = u"Example Mini"_s;
        status.server = core::ServerReadings{};
        status.server->overPlainHttp = true;
        status.server->amtView = u"stills"_s;
        QCOMPARE(ui::cardFor(pc, &status, 0, false, ui::StillCame{180}).line,
                 (LineWords{u"Example Mini"_s, {}, u"over plain HTTP · Stills, 3 min ago"_s}));
        // Its screen on its card, and something wrong with it.
        status.width = 1280;
        status.height = 1024;
        status.temperature = 41.4;
        status.server->powerWord = u"Shutting down"_s;
        status.server->health = u"Warning"_s;
        QCOMPARE(
            ui::cardFor(pc, &status, 7, true, ui::StillCame{180}).line,
            (LineWords{{}, u"1280×1024 · 41°C"_s, u"Shutting down · Warning · over plain HTTP · Stills, 3 min ago"_s}));
        // A KVM: well, with everything it can say of itself in its numbers;
        core::Status kvmStatus = live();
        kvmStatus.powerIsKnown = true;
        kvmStatus.power = true;
        kvmStatus.fingerbot = core::Fingerbot{80, false};
        kvmStatus.temperature = 41.2;
        kvmStatus.media = core::MountedMedia{};
        kvmStatus.media->drive = u"cd"_s;
        kvmStatus.media->name = u"debian-13.iso"_s;
        QCOMPARE(ui::cardFor(kvm(), &kvmStatus, 7, true).line,
                 (LineWords{{}, u"1920×1080 · Power on · Fingerbot · 41°C · CD: debian-13.iso"_s, {}}));
        // and with everything wrong that it can say.
        kvmStatus.power = false;
        kvmStatus.powerNote = u"Its power light is probably not wired."_s;
        kvmStatus.fingerbot = core::Fingerbot{12, true};
        kvmStatus.keyboard = false;
        QCOMPARE(ui::cardFor(kvm(), &kvmStatus, 7, true).line,
                 (LineWords{{},
                            u"1920×1080 · 41°C · CD: debian-13.iso"_s,
                            u"Power unknown · Fingerbot battery low (12%) · USB not connected"_s}));
        // The card is handed the three as they are, and the whole for its note.
        ui::WallModel model;
        model.setTiles({ui::cardFor(kvm(), &kvmStatus, 7, true)});
        QCOMPARE(model.index(0, 0).data(ui::WallModel::LinePartsRole).toStringList(),
                 (QStringList{{},
                              u"1920×1080 · 41°C · CD: debian-13.iso"_s,
                              u"Power unknown · Fingerbot battery low (12%) · USB not connected"_s}));
        QCOMPARE(model.roleNames().value(ui::WallModel::LinePartsRole), QByteArray("lineParts"));
    }

    // b5: a PC with Intel AMT says on its card which of its three views it is in, with the age of
    // the still it shows (the page's viewNote, after what its line says otherwise); its large view
    // says that it is live there; in health only it shows no picture and its panel says why. Any
    // other machine says a still's age where it shows one, and nothing more.
    void aPcWithIntelAmtSaysWhichViewItIsIn()
    {
        core::Machine pc;
        pc.id = u"p"_s;
        pc.name = u"Front desk"_s;
        pc.kind = u"amt"_s;
        pc.hasPicture = false;
        pc.amtView = u"health"_s;
        core::Status status = live();
        status.hasPicture = false;
        status.hasScreen = true;
        status.server = core::ServerReadings{};
        status.server->amtView = u"stills"_s;
        WallTile card = ui::cardFor(pc, &status, 7, true, ui::StillCame{137});
        QCOMPARE(card.stream, 7u);
        QCOMPARE(card.meta(), u"1920×1080 · Stills, 2 min ago"_s);
        QCOMPARE(card.largeMeta, u"1920×1080 · Stills, 2 min ago"_s);
        card = ui::cardFor(pc, &status, 7, true);
        QCOMPARE(card.meta(), u"1920×1080 · Stills"_s);
        QCOMPARE(card.largeMeta, u"1920×1080 · Stills on the wall, live here"_s);
        QCOMPARE(ui::viewNoteOf(pc, &status, ui::StillCame{42}, false), u"Stills, 42 s ago"_s);
        QCOMPARE(ui::viewNoteOf(pc, &status, ui::StillCame{}, false), u"Stills"_s);
        // Its status says why there is no newer one, also where a picture may be asked for again: the still from before
        // is not shown as if all were well (until 0.6.0 it was, with its age, and the reason nowhere). A picture that
        // is live is shown as it comes.
        const QString reason = u"Its redirection port: certificate does not match the one saved for this device"_s;
        status.server->noScreen = reason;
        for (const bool mayBeAsked : {false, true}) {
            status.hasScreen = mayBeAsked;
            card = ui::cardFor(pc, &status, 7, true, ui::StillCame{137});
            QCOMPARE(card.stream, 0u);
            QCOMPARE(card.server.value(u"why"_s).toString(), u"Its screen is not shown: "_s + reason);
            QCOMPARE(card.meta(), u"1920×1080 · Stills"_s);
        }
        card = ui::cardFor(pc, &status, 7, true);
        QCOMPARE(card.stream, 7u);
        status.server->noScreen.clear();
        status.server->amtView = u"live"_s;
        QCOMPARE(ui::viewNoteOf(pc, &status, ui::StillCame{4}, false), u"Live KVM · still, 4 s ago"_s);
        QCOMPARE(ui::viewNoteOf(pc, &status, std::nullopt, true), u"Live KVM"_s);
        // Health only: no picture, whatever it was handed; its panel says why.
        status.server->amtView = u"health"_s;
        status.server->noScreen = u"This PC is set to health only: qKVM opens no KVM session to it."_s;
        status.width = 0;
        card = ui::cardFor(pc, &status, 7, true);
        QCOMPARE(card.stream, 0u);
        QCOMPARE(card.meta(), u"Health only"_s);
        QCOMPARE(card.server.value(u"why"_s).toString(),
                 u"Its screen is not shown: This PC is set to health only: qKVM opens no KVM session to it."_s);
        // Before its status: the wall's word.
        QCOMPARE(ui::cardFor(pc, nullptr, 0, false).meta(), u"Health only"_s);
        // A server that says no view of it (0.2.2): no view is said, only the age of a still it shows (b11).
        core::Machine older = pc;
        older.amtView.clear();
        core::Status olderStatus = live();
        olderStatus.hasPicture = false;
        olderStatus.hasScreen = true;
        olderStatus.server = core::ServerReadings{};
        QCOMPARE(ui::viewNoteOf(older, &olderStatus, ui::StillCame{42}, false), u"still, 42 s ago"_s);
        QCOMPARE(ui::viewNoteOf(older, &olderStatus, std::nullopt, true), QString());
        card = ui::cardFor(older, &olderStatus, 7, true);
        QCOMPARE(card.meta(), u"1920×1080"_s);
        QVERIFY(card.amtView.isEmpty());
        // Any other machine.
        core::Status kvmStatus = live();
        QCOMPARE(ui::viewNoteOf(kvm(), &kvmStatus, ui::StillCame{12}, false), u"still, 12 s ago"_s);
        QCOMPARE(ui::viewNoteOf(kvm(), &kvmStatus, std::nullopt, true), QString());
        QCOMPARE(ui::cardFor(kvm(), &kvmStatus, 7, true).meta(), u"1920×1080"_s);
        QVERIFY(ui::cardFor(kvm(), &kvmStatus, 7, true).server.value(u"why"_s).toString().isEmpty());
    }

    // b10: a card says how large the machine's screen is in its own pixels, as its status says it: its
    // large view is drawn by that at a scale.
    void aCardSaysHowLargeItsScreenIs()
    {
        core::Status status = live();
        QCOMPARE(ui::cardFor(kvm(), &status, 7, true).pictureSize, QSize(1920, 1080));
        status.width = 0;
        QVERIFY(!ui::cardFor(kvm(), &status, 7, true).pictureSize.isValid());
        QVERIFY(!ui::cardFor(kvm(), nullptr, 7, true).pictureSize.isValid());
    }

    void howLongAgoIsWrittenAsThePageWritesIt_data()
    {
        QTest::addColumn<int>("seconds");
        QTest::addColumn<QString>("written");
        QTest::newRow("a moment") << 3 << u"just now"_s;
        QTest::newRow("seconds") << 45 << u"45 s ago"_s;
        QTest::newRow("still seconds") << 89 << u"89 s ago"_s;
        QTest::newRow("minutes") << 90 << u"2 min ago"_s;
        QTest::newRow("many minutes") << 5399 << u"90 min ago"_s;
        QTest::newRow("hours") << 5400 << u"2 h ago"_s;
        QTest::newRow("a day and a half") << 129600 << u"2 d ago"_s;
    }

    void howLongAgoIsWrittenAsThePageWritesIt()
    {
        QFETCH(int, seconds);
        QFETCH(QString, written);
        QCOMPARE(ui::ago(seconds), written);
    }
};

QTEST_GUILESS_MAIN(TestWallCards)

#include "test_wall_cards.moc"
