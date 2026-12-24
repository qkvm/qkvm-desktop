pragma ComponentBehavior: Bound

import QtQuick
import Qkvm

// Where else a KVM of this PC's own wall is opened ("Open in"), as the page's box for it has it (app.js, openInDialog):
// the three links, each with what it is, kept at once; an empty one is none of that kind. What is not one is said by the
// program, under them, in a place kept for it, and what was typed stays as it is.
Dialog {
    id: box

    required property ActionsView actions

    readonly property var form: actions.form
    readonly property bool there: form.kind === "openIn"
    // Changed and not saved: an update that would close the program waits for it.
    readonly property bool unsaved: opened && there && (mesh.text !== form.meshCentral || rustDesk.text !== form.rustDesk || rdp.text !== form.rdp)

    function save() {
        actions.saveOpenIn(mesh.text, rustDesk.text, rdp.text);
    }

    title: Words.openInFor.arg(form.machine ?? "")
    width: Math.min(520, parent ? parent.width - 24 : 520)

    onThereChanged: {
        if (there) {
            mesh.text = form.meshCentral;
            rustDesk.text = form.rustDesk;
            rdp.text = form.rdp;
            lines.contentY = 0;
            open();
        } else {
            close();
        }
    }
    onOpened: mesh.takeFocus()
    onClosed: {
        if (there)
            actions.closeForm();
    }

    // One of the links: its line, and what goes into it. The line the keyboard goes to is brought into sight.
    component Link: Column {
        id: link

        property alias name: line.objectName
        property alias label: line.label
        property alias placeholder: line.placeholder
        property alias text: line.text
        property alias hint: about.text

        signal accepted

        function takeFocus() {
            line.takeFocus();
        }

        width: parent.width
        spacing: 6

        Field {
            id: line

            width: parent.width
            onAccepted: link.accepted()
            onHasKeyboardChanged: {
                if (hasKeyboard)
                    lines.contentY = Math.max(0, Math.min(link.y, Math.max(lines.contentY, link.y + link.height - lines.height)));
            }
        }
        Hint {
            id: about
        }
    }
    component Hint: Text {
        width: parent.width
        textFormat: Text.PlainText
        color: Theme.muted
        font.pixelSize: Theme.smallSize
        wrapMode: Text.WordWrap
    }

    Column {
        width: box.availableWidth
        spacing: 14

        Flickable {
            id: lines

            objectName: "openInLines"
            width: parent.width
            // (All of them, or what a small window has room for, the rest of the box always in it.)
            height: Math.max(96, Math.min(typed.height, (box.parent ? box.parent.height : 700) - box.implicitHeaderHeight - box.topPadding - box.bottomPadding - 2 * parent.spacing - problem.height - Theme.controlHeight - 24))
            contentHeight: typed.height
            clip: true
            boundsBehavior: Flickable.StopAtBounds

            Column {
                id: typed

                width: lines.width
                spacing: 14

                Hint {
                    text: Words.openInWhat
                }
                Link {
                    id: mesh

                    name: "openInMeshCentral"
                    label: Words.openInMeshCentral
                    placeholder: "https://mesh.example.org/?gotonode=..."
                    hint: Words.openInMeshCentralHint
                    onAccepted: box.save()
                }
                Link {
                    id: rustDesk

                    name: "openInRustDesk"
                    label: Words.openInRustDesk
                    placeholder: "123 456 789"
                    hint: Words.openInRustDeskHint
                    onAccepted: box.save()
                }
                Link {
                    id: rdp

                    name: "openInRdp"
                    label: Words.openInRdp
                    placeholder: "pc-7.example.org"
                    hint: Words.openInRdpHint
                    onAccepted: box.save()
                }
            }
        }
        // (That there is more below than is seen.)
        ScrollMark {
            flickable: lines
        }
        // In a place of one height, whatever is said: two lines.
        Text {
            id: problem

            objectName: "openInProblem"
            width: parent.width
            height: 2 * saying.height
            textFormat: Text.PlainText
            text: box.form.problem ?? ""
            color: Theme.bad
            font.pixelSize: Theme.textSize
            wrapMode: Text.WordWrap
            maximumLineCount: 2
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
                    objectName: "openInCancel"
                    text: Words.cancel
                    onClicked: box.actions.closeForm()
                }
                Button {
                    objectName: "openInSave"
                    primary: true
                    text: Words.save
                    onClicked: box.save()
                }
            }
        }
    }
}
