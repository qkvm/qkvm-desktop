#include <optional>

#include <QTest>

#include <qkvm/core/server_types.h>

#include "machine_menu.h"

using namespace Qt::StringLiterals;
using namespace qkvm;
using ui::Menu;
using ui::MenuOf;
using ui::MenuRow;
using ui::MenuSection;

// The machine menu of this PC's own wall, where no server says what a machine can be asked (`can`): what its own
// driver says instead. A Fingerbot paired with a Comet (rule 29), by the driver's word that one is paired.
class TestOwnMachineMenu : public QObject {
    Q_OBJECT

private:
    // A Comet of this PC's own wall: no `can`, as its driver says none.
    static core::Machine comet()
    {
        core::Machine machine;
        machine.id = u"own-1"_s;
        machine.name = u"NAS"_s;
        machine.host = u"192.168.1.22"_s;
        machine.kind = u"kvmd"_s;
        return machine;
    }
    static core::Status online()
    {
        core::Status status;
        status.state = u"online"_s;
        return status;
    }
    static QStringList rows(const Menu& menu, const QString& title)
    {
        QStringList all;
        for (const MenuSection& section : menu.sections) {
            for (const MenuRow& row : section.rows) {
                if (section.title == title) {
                    all.append(row.id);
                }
            }
        }
        return all;
    }
    static const MenuSection* section(const Menu& menu, const QString& title)
    {
        for (const MenuSection& one : menu.sections) {
            if (one.title == title) {
                return &one;
            }
        }
        return nullptr;
    }

private slots:
    void aCometsFingerbotHasItsRowsWhereItsDriverSaysOneIsPaired()
    {
        // The remote level's rows and words (b3), for a Fingerbot this PC's own driver heard of.
        MenuOf of;
        of.machine = comet();
        of.status = online();
        Menu menu = ui::menuFor(of);
        QCOMPARE(rows(menu, u"Power"_s), (QStringList{u"power:jiggler_on"_s, u"power:jiggler_off"_s}));
        QCOMPARE(section(menu, u"Power"_s)->note,
                 u"Power and reset buttons appear here when the KVM has an ATX power board, or a Fingerbot paired with "
                 "it."_s);
        of.status->fingerbot = core::Fingerbot{};
        menu = ui::menuFor(of);
        QCOMPARE(rows(menu, u"Power"_s), (QStringList{u"power:jiggler_on"_s, u"power:jiggler_off"_s,
                                                      u"power:fingerbot_power"_s, u"power:fingerbot_power_long"_s}));
        QCOMPARE(section(menu, u"Power"_s)->note, QString());
        QCOMPARE(menu.row(u"power:fingerbot_power"_s)->label, u"Press with Fingerbot"_s);
        QVERIFY(menu.row(u"power:fingerbot_power_long"_s)->danger);
        QCOMPARE(menu.battery, QString());
        // Its battery low: said at the top.
        of.status->fingerbot = core::Fingerbot{12, true};
        QCOMPARE(ui::menuFor(of).battery,
                 u"The battery of its Fingerbot is low (12 %). A press may fail: charge it."_s);
        // Several machines: where any has one.
        MenuOf other;
        other.machine = comet();
        other.machine.id = u"own-2"_s;
        other.status = online();
        const Menu several = ui::menuForSeveral({other, of});
        QVERIFY(several.row(u"power:fingerbot_power"_s) != nullptr);
        QVERIFY(ui::menuForSeveral({other, other}).row(u"power:fingerbot_power"_s) == nullptr);
        // Where a server says what the machine can be asked, its word stands: none listed, none offered.
        of.status->capabilities = QStringList{u"screen"_s, u"keys"_s, u"text"_s, u"jiggler"_s};
        menu = ui::menuFor(of);
        QVERIFY(menu.row(u"power:fingerbot_power"_s) == nullptr);
        QCOMPARE(menu.battery, QString());
    }

    void anOwnServerStartsIntoItsSetupForOneMachineAskedFirst()
    {
        // This PC's own server, whose controller offers it (its driver lists `bios_setup`, c5): the remote level's row
        // and question (b4), for one machine, naming it; never in a menu for several.
        MenuOf of;
        of.machine.id = u"own-s"_s;
        of.machine.name = u"Rack server"_s;
        of.machine.kind = u"redfish"_s;
        of.machine.hasPicture = false;
        of.machine.own = true;
        of.status = online();
        of.status->hasPicture = false;
        of.status->powerIsKnown = true;
        of.status->power = true;
        of.status->capabilities = QStringList{u"power"_s, u"reset"_s, u"power_state"_s, u"reboot"_s, u"bios_setup"_s};
        const Menu menu = ui::menuFor(of);
        const MenuRow* setup = menu.row(u"power:bios_setup"_s);
        QVERIFY(setup != nullptr);
        const ui::Ask asked = setup->ask.value_or(ui::Ask{});
        QVERIFY(asked.confirm);
        QVERIFY(asked.question.startsWith(u"Rack server will restart now"_s));
        QCOMPARE(asked.yes, u"Restart into setup"_s);
        // With the power it was asked in, which its driver holds the press to (the outside review of 0.2.1, 4.1).
        QCOMPARE(asked.action.askedOn, std::optional<bool>(true));
        of.status->power = false;
        const ui::Ask off = ui::menuFor(of).row(u"power:bios_setup"_s)->ask.value_or(ui::Ask{});
        QCOMPARE(off.yes, u"Switch on into setup"_s);
        QCOMPARE(off.action.askedOn, std::optional<bool>(false));
        of.status->power = true;
        QVERIFY(ui::menuForSeveral({of, of}).row(u"power:bios_setup"_s) == nullptr);
        // Not offered by its controller: no row.
        of.status->capabilities->removeAll(u"bios_setup"_s);
        QVERIFY(ui::menuFor(of).row(u"power:bios_setup"_s) == nullptr);
    }

    // This PC's own PC with Intel AMT, as its driver says it (AmtDevice: no picture, its power known, `power`,
    // `reset` and `power_state`): the power buttons of a server, each asked about first in a question that names the
    // PC; neither keys, nor BIOS setup, nor views, nor a restart of its engine, which its driver does not list.
    void anOwnAmtPcHasAServersPowerButtonsAskedFirst()
    {
        MenuOf of;
        of.machine.id = u"own-a"_s;
        of.machine.name = u"Front desk"_s;
        of.machine.kind = u"amt"_s;
        of.machine.hasPicture = false;
        of.machine.own = true;
        of.status = online();
        of.status->hasPicture = false;
        of.status->powerIsKnown = true;
        of.status->power = true;
        of.status->capabilities = QStringList{u"power"_s, u"reset"_s, u"power_state"_s};
        Menu menu = ui::menuFor(of);
        QCOMPARE(rows(menu, u"Power"_s),
                 (QStringList{u"power:power_off"_s, u"power:atx_power_long"_s, u"power:atx_reset"_s}));
        for (const QString& id : rows(menu, u"Power"_s)) {
            const ui::Ask asked = menu.row(id)->ask.value_or(ui::Ask{});
            QVERIFY2(asked.confirm, qPrintable(id));
            QVERIFY2(asked.question.endsWith(u" on Front desk?"_s), qPrintable(asked.question));
        }
        QCOMPARE(menu.row(u"power:power_off"_s)->ask.value_or(ui::Ask{}).question, u"Shut down on Front desk?"_s);
        QCOMPARE(menu.row(u"power:atx_reset"_s)->ask.value_or(ui::Ask{}).action.kind, u"atx_reset"_s);
        QVERIFY(menu.row(u"power:atx_reset"_s)->danger);
        for (const MenuSection& one : menu.sections) {
            QVERIFY2(one.title != u"Keyboard"_s && one.title != u"View"_s, qPrintable(one.title));
            for (const MenuRow& row : one.rows) {
                QVERIFY2(row.id != u"power:bios_setup"_s && row.id != u"reboot"_s && !row.id.startsWith(u"keys:"_s),
                         qPrintable(row.id));
            }
        }
        // Off: switched on, and no shutdown offered.
        of.status->power = false;
        menu = ui::menuFor(of);
        QCOMPARE(rows(menu, u"Power"_s),
                 (QStringList{u"power:power_on"_s, u"power:atx_power_long"_s, u"power:atx_reset"_s}));
        QCOMPARE(menu.row(u"power:power_on"_s)->ask.value_or(ui::Ask{}).question, u"Power on on Front desk?"_s);
        // Between two states (resetting, say): both, as for a server whose power is not said.
        of.status->power.reset();
        QCOMPARE(rows(ui::menuFor(of), u"Power"_s), (QStringList{u"power:power_on"_s, u"power:power_off"_s,
                                                                 u"power:atx_power_long"_s, u"power:atx_reset"_s}));
    }

    // ...and where its driver says its screen and its view (AmtDevice, step 5): its three views as a server's AMT PC
    // has them, with its KVM switch where its driver lists it (on, or off), asked about first in a question that
    // names the PC. Neither where the driver lists neither.
    void anOwnAmtPcHasItsViewsAndItsKvmSwitch()
    {
        MenuOf of;
        of.machine.id = u"own-a"_s;
        of.machine.name = u"Front desk"_s;
        of.machine.kind = u"amt"_s;
        of.machine.amtView = u"stills"_s;
        of.machine.own = true;
        of.status = online();
        of.status->hasScreen = true;
        of.status->powerIsKnown = true;
        of.status->power = true;
        of.status->server = core::ServerReadings{};
        of.status->server->amtView = u"stills"_s;
        of.status->capabilities = QStringList{u"power"_s, u"reset"_s, u"power_state"_s, u"screen"_s, u"keys"_s,
                                              u"text"_s,  u"live"_s,  u"control"_s,     u"kvm_off"_s};
        Menu menu = ui::menuFor(of);
        QCOMPARE(rows(menu, u"View"_s), (QStringList{u"view:health"_s, u"view:stills"_s, u"view:live"_s}));
        QVERIFY(!menu.row(u"view:stills"_s)->enabled);
        // Its KVM switch with the rows at the top, after Edit... and Open in..., as the page's Actions box has it
        // (app.js, the action grid), and in the page's words: its button, its question (switchKvmOff), its yes, and
        // what it says once done.
        QCOMPARE(rows(menu, QString()), (QStringList{u"enlarge"_s, u"edit"_s, u"openInSet"_s, u"kvm:off"_s}));
        QCOMPARE(menu.row(u"kvm:off"_s)->label, u"Switch off its KVM"_s);
        const ui::Ask off = menu.row(u"kvm:off"_s)->ask.value_or(ui::Ask{});
        QCOMPARE(off.action.kind, u"kvm_off"_s);
        QVERIFY(off.confirm);
        QCOMPARE(off.title, u"Switch off its KVM"_s);
        QCOMPARE(off.question,
                 u"This changes a setting of the PC: its management engine will no longer show its screen or take keys "
                 "and the mouse from the network, from qKVM or anybody else, until its KVM is switched on again. Front "
                 "desk stays on the wall with its power buttons and how it is."_s);
        QCOMPARE(off.warning, QString());
        QCOMPARE(off.yes, u"Switch off"_s);
        QCOMPARE(off.done, u"its KVM is off"_s);
        of.status->capabilities = QStringList{u"power"_s, u"reset"_s, u"power_state"_s, u"kvm_on"_s};
        menu = ui::menuFor(of);
        QCOMPARE(rows(menu, u"View"_s), (QStringList{u"view:health"_s, u"view:stills"_s, u"view:live"_s}));
        QCOMPARE(rows(menu, QString()), (QStringList{u"enlarge"_s, u"edit"_s, u"openInSet"_s, u"kvm:on"_s}));
        QCOMPARE(menu.row(u"kvm:on"_s)->label, u"Switch on its KVM"_s);
        const ui::Ask on = menu.row(u"kvm:on"_s)->ask.value_or(ui::Ask{});
        QCOMPARE(on.action.kind, u"kvm_on"_s);
        QVERIFY(on.confirm);
        QCOMPARE(on.title, u"Switch on its KVM"_s);
        QCOMPARE(
            on.question,
            u"This changes a setting of the PC: its management engine will let whoever has its password see its "
            "screen and use its keyboard and mouse, from the network. Its redirection listener is switched on with "
            "it, which the engine's serial console and remote storage use as well. The KVM stays on until it is "
            "switched off again: under Actions here (the listener is then left on), or in the PC's MEBx. Intel AMT "
            "draws a red and yellow border on the PC's own screen while somebody looks."_s);
        QCOMPARE(on.warning, QString());
        QCOMPARE(on.yes, u"Switch on"_s);
        // (Not "its screen comes with the next look": where a session needs the code shown on the PC (User Consent, or
        // client control mode), none opens, and the menu does not know that; its card says why: L4.)
        QCOMPARE(on.done, u"its KVM is on. Its card shows its screen when it comes, or says why it does not."_s);
        // In Health only the next look opens no session: said so (030c-2-F13), by the view its status says before the
        // one saved with it, in words that promise no screen where a session needs that code (L4).
        of.status->server->amtView = u"health"_s;
        QCOMPARE(ui::menuFor(of).row(u"kvm:on"_s)->ask.value_or(ui::Ask{}).done,
                 u"its KVM is on. Health only opens no KVM session: choose Stills or Live KVM, under View, for its "
                 "screen."_s);
        of.status->server->amtView = u"stills"_s;
        of.status->capabilities = QStringList{u"power"_s, u"reset"_s, u"power_state"_s};
        menu = ui::menuFor(of);
        QCOMPARE(rows(menu, u"View"_s), (QStringList{u"view:health"_s, u"view:stills"_s, u"view:live"_s}));
        QCOMPARE(rows(menu, QString()), (QStringList{u"enlarge"_s, u"edit"_s, u"openInSet"_s}));
    }

    void aCometHasItsMediaWhereItsDriverSaysItsDriveIsOn()
    {
        // GAPS A2: "Media..." for a KVM of this PC's own wall, which says no `can`, where its driver says its drive is
        // switched on (Status::offersMedia, as the web's `media` in `can`); for whoever may have them here (not while
        // the program only shows: MenuOf::media), among the rows that lead elsewhere.
        MenuOf of;
        of.machine = comet();
        of.machine.own = true;
        of.status = online();
        of.media = true;
        QVERIFY(ui::menuFor(of).row(u"media"_s) == nullptr);
        of.status->offersMedia = true;
        const Menu menu = ui::menuFor(of);
        const MenuRow* media = menu.row(u"media"_s);
        QVERIFY(media != nullptr);
        QVERIFY(!media->ask.has_value());
        of.media = false;
        QVERIFY(ui::menuFor(of).row(u"media"_s) == nullptr);
        // Nothing heard of its drive yet (its status not said): none.
        of.media = true;
        of.status.reset();
        QVERIFY(ui::menuFor(of).row(u"media"_s) == nullptr);
    }
};

QTEST_MAIN(TestOwnMachineMenu)
#include "test_own_machine_menu.moc"
