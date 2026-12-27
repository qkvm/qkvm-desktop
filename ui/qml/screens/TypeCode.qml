pragma ComponentBehavior: Bound

import QtQuick
import Qkvm

// The two-factor code of a KVM that asks for one to be signed in to, of this PC's own wall or a server's: six digits
// from its authenticator app, sent once. Where the KVM does not take it the box stays, with the line empty, and says why
// in a place kept for that; its buttons hold still. Opened by the button on the KVM's card or in its large view, never by
// itself; and the program closes it where the KVM is signed in to meanwhile, by whomever.
Dialog {
    id: box

    required property ActionsView actions

    readonly property var form: actions.form
    readonly property bool there: form.kind === "code"
    readonly property bool sending: there && (form.sending ?? false)
    // Which opening this is: the program may open it for another KVM without closing it in between, and what was typed
    // for the first is not there to be sent to the second.
    readonly property int opening: form.opening ?? 0
    // One is typed, or on its way: an update that would close the program waits for it.
    readonly property bool unsaved: opened && there && (code.text !== "" || sending)

    function submit() {
        if (!sending)
            actions.signInWithCode(code.text);
    }

    title: Words.signInTo.arg(form.machine ?? "")
    width: Math.min(460, parent ? parent.width - 24 : 460)

    onThereChanged: {
        if (there) {
            code.text = "";
            open();
        } else {
            close();
        }
    }
    onOpeningChanged: code.text = ""
    // (It has gone out, and was not taken: it is not there to be sent a second time.)
    onSendingChanged: {
        if (!sending && there) {
            code.text = "";
            code.takeFocus();
        }
    }
    onOpened: code.takeFocus()
    onClosed: {
        code.text = "";
        if (there)
            actions.closeForm();
    }

    Column {
        width: box.availableWidth
        spacing: 14

        Text {
            objectName: "codeWhat"
            width: parent.width
            textFormat: Text.PlainText
            text: box.form.own ?? true ? Words.typeItsCodeHere : Words.typeItsCodeForAServer
            color: Theme.muted
            font.pixelSize: Theme.textSize
            wrapMode: Text.WordWrap
        }
        Field {
            id: code

            objectName: "codeLine"
            width: parent.width
            enabled: !box.sending
            label: Words.twoFactorCode
            onAccepted: box.submit()
        }
        // In a place of one height, whatever is said: five lines, which the longest of the sentences for it needs.
        Text {
            objectName: "codeProblem"
            width: parent.width
            height: 5 * saying.height
            textFormat: Text.PlainText
            text: box.sending ? Words.checking : box.form.problem ?? ""
            color: box.sending ? Theme.muted : Theme.bad
            font.pixelSize: Theme.textSize
            wrapMode: Text.WordWrap
            maximumLineCount: 5
            elide: Text.ElideRight

            FontMetrics {
                id: saying

                font.pixelSize: Theme.textSize
            }
        }
        Item {
            width: parent.width
            height: Theme.controlHeight

            Row {
                anchors.right: parent.right
                spacing: 8

                Button {
                    objectName: "codeCancel"
                    text: Words.cancel
                    onClicked: box.actions.closeForm()
                }
                Button {
                    objectName: "codeSignIn"
                    primary: true
                    enabled: !box.sending
                    text: Words.signIn
                    onClicked: box.submit()
                }
            }
        }
    }
}
