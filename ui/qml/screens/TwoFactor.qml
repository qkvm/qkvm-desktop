import QtQuick
import Qkvm

// That a KVM asks for a two-factor code to be signed in to, and the code, in the boxes that add a KVM and change one. In
// one place of one height: what the switch means, until it is on, and then the line the code is typed in. So nothing
// under it moves as the switch is ticked.
Column {
    id: place

    property alias asked: asks.checked
    property alias code: line.text
    // What is said under the code's line, and what its controls are called in the box ("kvm", "edit").
    property string hint
    property string called
    // It can be said of what the box is for, a KVM kvmd may run on; and nothing is being asked just now.
    property bool offered: true
    property bool free: true
    // The box's address line, and what stood in it when this code was last asked with: a code that stands after that
    // (nothing was sent the KVM yet) was typed for the KVM there, and is gone once another's address is typed.
    property string at
    property string askedAt: ""
    // The code as it goes, and none where no switch is on.
    readonly property bool wanted: asked && offered
    readonly property string typed: wanted ? code : ""
    // The keyboard is in the code's line, or on the switch.
    readonly property bool hasKeyboard: line.hasKeyboard || asks.activeFocus

    signal accepted

    onAtChanged: {
        if (askedAt !== "" && at !== askedAt)
            letGo();
    }

    // It is not there to be sent again.
    function letGo() {
        code = "";
        askedAt = "";
    }
    function takeFocus() {
        if (wanted)
            line.takeFocus();
        else
            asks.forceActiveFocus();
    }

    spacing: 8

    Check {
        id: asks

        objectName: place.called + "TwoFactor"
        width: parent.width
        enabled: place.free && place.offered
        opacity: place.offered ? 1 : 0.5
        text: Words.asksForACode
        // (What is typed next, once it is ticked.)
        onToggled: {
            if (checked)
                line.takeFocus();
        }
    }
    Item {
        objectName: place.called + "TwoFactorPlace"
        width: parent.width
        height: Math.max(what.implicitHeight, line.implicitHeight + 6 + about.implicitHeight)

        Text {
            id: what

            textFormat: Text.PlainText
            width: parent.width
            visible: !place.wanted
            opacity: place.offered ? 1 : 0.5
            text: Words.asksForACodeHint
            color: Theme.muted
            font.pixelSize: Theme.smallSize
            wrapMode: Text.WordWrap
        }
        Field {
            id: line

            objectName: place.called + "Code"
            width: parent.width
            visible: place.wanted
            enabled: place.free
            label: Words.twoFactorCode
            onAccepted: place.accepted()
        }
        Text {
            id: about

            textFormat: Text.PlainText
            y: line.implicitHeight + 6
            width: parent.width
            visible: place.wanted
            text: place.hint
            color: Theme.muted
            font.pixelSize: Theme.smallSize
            wrapMode: Text.WordWrap
        }
    }
}
