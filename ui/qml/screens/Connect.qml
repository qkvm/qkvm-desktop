import QtQuick
import QtQuick.Templates as T
import Qkvm

// Before there is a wall: which QKVM, whether it is the right one, and then who. The address first.
// Then, where the server shows a certificate Windows does not know, that certificate, to be compared
// with what QKVM printed when it started. Then what the server asks for, with the page's words: the
// name where it has more than one account, the password, and the code where the account has a
// second step. Or, where the server takes it, the browser: its own page is opened there, and the
// code to type on it stands here until somebody has.
Item {
    id: screen

    required property SessionView session
    // What is kept free under the card, for what stands at the foot of the window: the card is never over it. It stands in
    // the middle all the same wherever there is the room.
    property real roomBelow: 16

    readonly property bool trusting: session.stage === "trust"
    readonly property bool signingIn: session.stage === "signIn"
    readonly property bool inBrowser: session.stage === "browser"
    readonly property bool naming: !trusting && !signingIn && !inBrowser
    // Of the browser: whether another account than before is asked about, or another address; or its code stands here.
    readonly property bool askingWho: inBrowser && session.browserAccount !== ""
    readonly property bool askingWhere: inBrowser && !askingWho && session.browserElsewhere && !session.browserOpened
    readonly property bool showingCode: inBrowser && !askingWho && !askingWhere
    // Which of all these it asks: each is shown from its top.
    readonly property string asked: session.stage + (askingWho ? " who" : askingWhere ? " where" : "")

    // The keyboard is where the next thing is typed. A certificate is not said yes to with a key
    // that was meant for something else: while one is shown, the keyboard is nowhere.
    function takeFocus() {
        if (!visible)
            return;
        // (To the screen itself while a certificate is shown, and not to the button that says yes:
        // a key pressed for something else would press it. So too beside the browser.)
        if (trusting || inBrowser)
            screen.forceActiveFocus();
        else if (naming)
            address.takeFocus();
        else if (session.asksName && name.text === "")
            name.takeFocus();
        else if (session.asksCode)
            code.takeFocus();
        else
            password.takeFocus();
    }

    // What Enter and the button do: ask the server, unless it is being asked or nothing was typed.
    function submit() {
        // (What is sent is on show no longer, as on the page.)
        password.conceal();
        if (session.busy || trusting || inBrowser)
            return;
        if (naming) {
            if (address.text.trim() !== "") {
                // A display link's key does not stay on show for whoever walks past the screen.
                const typed = address.text;
                address.text = typed.split("#")[0];
                session.connectTo(typed);
            }
        } else if (password.text !== "") {
            session.signIn(name.text, password.text, code.text, keep.checked);
        } else {
            password.takeFocus();
        }
    }

    // The server that was used last stands in the address's line until something else is typed there.
    function suggest() {
        if (address.text === "" && session.suggested !== "")
            address.text = session.suggested;
    }

    // In a window lower than the card, what is above its buttons scrolls: the line this is in, or is, comes into sight.
    function bringIntoSight(item: Item) {
        let line = item;
        while (line !== null && line.parent !== form)
            line = line.parent;
        if (line === null)
            return;
        const top = form.y + line.y - 12;
        const bottom = form.y + line.y + line.height + 12;
        if (top < lines.contentY)
            lines.contentY = Math.max(0, top);
        else if (bottom > lines.contentY + lines.height)
            lines.contentY = Math.min(Math.max(0, lines.contentHeight - lines.height), bottom - lines.height);
    }
    // After the card or the window has changed: what went wrong, where something did, and what has the keyboard.
    function settle() {
        lines.contentY = Math.max(0, Math.min(lines.contentY, lines.contentHeight - lines.height));
        if (problem.visible)
            bringIntoSight(problem);
        bringIntoSight(Window.activeFocusItem);
    }

    onAskedChanged: {
        lines.contentY = 0;
        Qt.callLater(settle);
    }
    onVisibleChanged: takeFocus()
    Component.onCompleted: {
        suggest();
        takeFocus();
    }

    Connections {
        // (Not where a click did it: what was clicked is in sight, and is not to move away from under the pointer.)
        function onActiveFocusItemChanged() {
            const item = screen.Window.activeFocusItem;
            const reason = (item as T.Control)?.focusReason ?? (item as T.TextField)?.focusReason;
            if (reason !== Qt.MouseFocusReason)
                screen.bringIntoSight(item);
        }

        target: screen.Window
    }

    Rectangle {
        objectName: "startCard"
        anchors.centerIn: parent
        anchors.verticalCenterOffset: Math.min(0, Math.floor((parent.height - height) / 2 - screen.roomBelow))
        width: Math.min(380, parent.width - 32)
        height: Math.min(22 + form.implicitHeight + 14 + foot.height + 22, parent.height - 16 - screen.roomBelow)
        radius: 6
        color: Theme.panel
        border.width: 1
        border.color: Theme.lineStrong

        Flickable {
            id: lines

            objectName: "startLines"
            x: 1
            y: 1
            width: parent.width - 2
            height: foot.y - 10 - y
            contentWidth: width
            contentHeight: form.y + form.implicitHeight + 4
            clip: true
            interactive: contentHeight > height + 1
            boundsBehavior: Flickable.StopAtBounds
            onHeightChanged: Qt.callLater(screen.settle)
            onContentHeightChanged: Qt.callLater(screen.settle)

            Column {
                id: form

                x: 21
                y: 21
                width: lines.width - 42
                spacing: 14

                Row {
                    spacing: 10

                    Mark {
                        anchors.verticalCenter: parent.verticalCenter
                        size: 26
                    }
                    Text {
                        textFormat: Text.PlainText
                        anchors.verticalCenter: parent.verticalCenter
                        text: Words.appName
                        color: Theme.text
                        font.pixelSize: 17
                        font.weight: Font.DemiBold
                    }
                }

                // Which QKVM.
                Field {
                    id: address

                    width: parent.width
                    visible: screen.naming
                    label: Words.addressOfYourQkvm
                    placeholder: "192.168.1.10:8787"
                    onAccepted: screen.submit()
                    // Somebody is here and types: a server that was being asked again by itself is
                    // asked no more, and no wall comes up under what is being typed.
                    onEdited: {
                        if (screen.session.tryingAgain)
                            screen.session.stopTrying();
                    }
                }
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.naming
                    text: Words.orADisplayLink
                    color: Theme.muted
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }

                // Whether it is the right one.
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.trusting
                    text: screen.session.certificateBefore === "" ? Words.isThisYourQkvm : Words.anotherCertificate
                    color: Theme.text
                    font.pixelSize: Theme.titleSize
                    font.weight: Font.DemiBold
                    wrapMode: Text.WordWrap
                }
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.trusting
                    text: (screen.session.certificateBefore !== "" ? Words.certificateNotTheSame : screen.session.chainNotSent ? Words.certificateChainNotSent : Words.certificateNotKnown).arg(screen.session.address)
                    color: screen.session.certificateBefore === "" ? Theme.text : Theme.warn
                    font.pixelSize: Theme.textSize
                    wrapMode: Text.WordWrap
                }
                Fingerprint {
                    objectName: "certificate"
                    visible: screen.trusting
                    label: screen.session.certificateBefore === "" ? Words.itsCertificate : Words.itShowsNow
                    written: screen.session.certificate
                }
                Fingerprint {
                    objectName: "certificateBefore"
                    visible: screen.trusting && screen.session.certificateBefore !== ""
                    label: Words.itWasKnownBy
                    written: screen.session.certificateBefore
                }
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.trusting
                    text: Words.compareWithQkvm
                    color: Theme.muted
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }

                // Who.
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.signingIn || screen.inBrowser
                    text: Words.signInTo.arg(screen.session.address)
                    color: Theme.text
                    font.pixelSize: Theme.titleSize
                    font.weight: Font.DemiBold
                    wrapMode: Text.WrapAnywhere
                }
                Text {
                    textFormat: Text.PlainText
                    objectName: "notEncrypted"
                    width: parent.width
                    visible: (screen.signingIn || screen.inBrowser) && !screen.session.encrypted
                    text: Words.notEncrypted
                    color: Theme.warn
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }
                // Before a password goes there: whoever answers may not be that qKVM.
                Text {
                    textFormat: Text.PlainText
                    objectName: "certificateRevoked"
                    width: parent.width
                    visible: (screen.signingIn || screen.inBrowser) && screen.session.certificateRevoked
                    text: Words.certificateRevokedHint
                    color: Theme.bad
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }
                // What the QKVM said of itself before anybody was asked for a password.
                Text {
                    textFormat: Text.PlainText
                    objectName: "locked"
                    width: parent.width
                    visible: screen.signingIn && screen.session.locked
                    text: Words.restartedLocked
                    color: Theme.muted
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }
                // In the browser, above the password, as the page has its identity provider's; or why not at this address.
                Text {
                    objectName: "browserNotHere"
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.signingIn && screen.session.browserNotHere
                    text: Words.signInInBrowserNotHere
                    color: Theme.muted
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }
                Button {
                    objectName: "signInInBrowser"
                    width: parent.width
                    visible: screen.signingIn && screen.session.browserOffered
                    text: Words.signInInBrowser
                    hint: Words.signInInBrowserHint
                    enabled: !screen.session.busy
                    onClicked: screen.session.signInInBrowser(keep.checked)
                }
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.signingIn && screen.session.browserOffered
                    text: Words.signInInBrowserHint
                    color: Theme.muted
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }
                Item {
                    width: parent.width
                    height: or.implicitHeight
                    visible: screen.signingIn && screen.session.browserOffered

                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: or.left
                        anchors.rightMargin: 10
                        anchors.verticalCenter: parent.verticalCenter
                        height: 1
                        color: Theme.line
                    }
                    Text {
                        id: or

                        textFormat: Text.PlainText
                        anchors.centerIn: parent
                        text: Words.orWithAPassword
                        color: Theme.muted
                        font.pixelSize: Theme.smallSize
                    }
                    Rectangle {
                        anchors.left: or.right
                        anchors.leftMargin: 10
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        height: 1
                        color: Theme.line
                    }
                }
                Field {
                    id: name

                    width: parent.width
                    visible: screen.signingIn && screen.session.asksName
                    label: Words.userName
                    onAccepted: password.takeFocus()
                }
                Field {
                    id: password

                    objectName: "password"
                    width: parent.width
                    visible: screen.signingIn
                    label: Words.password
                    secret: true
                    onAccepted: screen.submit()
                }
                Field {
                    id: code

                    width: parent.width
                    visible: screen.signingIn && screen.session.asksCode
                    label: Words.codeFromYourApp
                    onAccepted: screen.submit()
                }
                Check {
                    id: keep

                    objectName: "keep"
                    width: parent.width
                    visible: screen.signingIn
                    // A program on one's own PC stays signed in unless it is told not to.
                    checked: true
                    text: Words.keepSignedIn
                }
                // Who signs in through the qKVM's identity provider has no password there, and the wall answers such a name
                // as it does a wrong password, counting the try: said before anybody tries, where the browser is not offered,
                // with what can be done.
                Text {
                    textFormat: Text.PlainText
                    objectName: "providerAccounts"
                    width: parent.width
                    visible: screen.signingIn && !screen.session.browserOffered && !screen.session.browserNotHere
                    text: screen.session.browserUnknown ? Words.providerAccountsOlder : Words.providerAccountsLocked
                    color: Theme.muted
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }

                // In the browser: another address than this qKVM's first, before any browser opens there.
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.askingWhere
                    text: Words.signInElsewhere.arg(screen.session.address)
                    color: Theme.warn
                    font.pixelSize: Theme.textSize
                    wrapMode: Text.WordWrap
                }
                Text {
                    objectName: "browserPlace"
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.askingWhere
                    text: screen.session.browserPlace
                    color: Theme.text
                    font.pixelSize: Theme.textSize
                    font.weight: Font.DemiBold
                    wrapMode: Text.WrapAnywhere
                }
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.askingWhere
                    text: Words.signInElsewhereOnlyIfKnown
                    color: Theme.muted
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }
                // Then the code. It is read here and typed there, or copied by a press here and put in there: that is what
                // a link sent by somebody else cannot do. Nothing copies it without that press.
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.showingCode
                    text: Words.typeTheCode
                    color: Theme.text
                    font.pixelSize: Theme.textSize
                    wrapMode: Text.WordWrap
                }
                Rectangle {
                    width: parent.width
                    height: browserCode.implicitHeight + 24
                    visible: screen.showingCode
                    radius: Theme.radius
                    color: Theme.inset
                    border.width: 1
                    border.color: Theme.lineStrong

                    Text {
                        id: browserCode

                        objectName: "browserCode"
                        textFormat: Text.PlainText
                        anchors.centerIn: parent
                        text: screen.session.browserCode
                        color: Theme.text
                        font.family: "Consolas"
                        font.pixelSize: 28
                        font.letterSpacing: 2
                        Accessible.name: Words.signInCode + ": " + text
                        onTextChanged: copies.said = ""
                    }
                    // It says for a moment how that went, in the same size and place.
                    Button {
                        id: copies

                        property string said

                        objectName: "copyBrowserCode"
                        anchors.right: parent.right
                        anchors.rightMargin: 10
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.ceil(Math.max(copyWidth.advanceWidth, copiedWidth.advanceWidth, notCopiedWidth.advanceWidth)) + leftPadding + rightPadding
                        text: said !== "" ? said : Words.copyTheCode
                        hint: Words.copyTheCodeHint
                        onClicked: {
                            said = screen.session.copyBrowserCode() ? Words.codeCopied : Words.codeNotCopied;
                            saidLongEnough.restart();
                        }

                        Timer {
                            id: saidLongEnough

                            interval: 2500
                            onTriggered: copies.said = ""
                        }
                        TextMetrics {
                            id: copyWidth

                            font: copies.font
                            text: Words.copyTheCode
                        }
                        TextMetrics {
                            id: copiedWidth

                            font: copies.font
                            text: Words.codeCopied
                        }
                        TextMetrics {
                            id: notCopiedWidth

                            font: copies.font
                            text: Words.codeNotCopied
                        }
                    }
                }
                // Where this program is connected to, to be compared with what the page says of it: a machine that plays the
                // qKVM is another address there.
                Text {
                    objectName: "browserConnectedTo"
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.showingCode
                    text: Words.programConnectedTo.arg(screen.session.browserConnectedTo)
                    color: Theme.text
                    font.pixelSize: Theme.textSize
                    font.weight: Font.DemiBold
                    wrapMode: Text.WrapAnywhere
                }
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.showingCode
                    text: Words.typeItOnlyWhereAlike
                    color: Theme.text
                    font.pixelSize: Theme.textSize
                    wrapMode: Text.WordWrap
                }
                Text {
                    objectName: "browserUntil"
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.showingCode
                    text: Words.codeWorksUntil.arg(screen.session.browserUntil)
                    color: Theme.muted
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }
                Text {
                    objectName: "browserFailed"
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.showingCode && screen.session.browserFailed
                    text: Words.noBrowserForSignIn
                    color: Theme.bad
                    font.pixelSize: Theme.textSize
                    wrapMode: Text.WordWrap
                }
                // And whoever said yes there, where this PC used the qKVM as somebody else before.
                Text {
                    objectName: "browserAccount"
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.askingWho
                    // (The name last: it is the server's, and what is in it is not filled in again.)
                    text: Words.signedInAsAnother.arg(({
                            "admin": Words.admin,
                            "operator": Words.operator
                        })[screen.session.browserRole] ?? Words.viewer).arg(screen.session.browserAccount)
                    color: Theme.text
                    font.pixelSize: Theme.textSize
                    wrapMode: Text.Wrap
                }
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: screen.askingWho
                    text: Words.signedInAsAnotherOnlyIfMeant
                    color: Theme.muted
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }

                Text {
                    id: problem

                    objectName: "startProblem"
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: text !== ""
                    text: screen.session.problem
                    onTextChanged: Qt.callLater(screen.settle)
                    color: Theme.bad
                    font.pixelSize: Theme.textSize
                    wrapMode: Text.WordWrap
                }
                // A screen nobody sits at, whose QKVM does not answer yet: it goes on asking.
                Text {
                    textFormat: Text.PlainText
                    objectName: "tryingAgain"
                    width: parent.width
                    visible: screen.naming && screen.session.tryingAgain
                    text: Words.tryingAgainByItsLink
                    color: Theme.muted
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }
            }
        }
        // (That there is more of it than is seen.)
        ScrollMark {
            objectName: "startScrollMark"
            flickable: lines
        }
        Rectangle {
            y: lines.y + lines.height
            width: parent.width
            height: 1
            visible: lines.interactive
            color: Theme.line
        }
        // (Its buttons hold their place, whatever scrolls above them.)
        Item {
            id: foot

            x: 22
            y: parent.height - 22 - height
            width: parent.width - 44
            height: Theme.controlHeight

            Button {
                objectName: "ownWall"
                anchors.left: parent.left
                visible: screen.naming
                ghost: true
                text: Words.thisPcsOwnKvms
                enabled: !screen.session.busy
                onClicked: screen.session.goToOwnWall()
            }
            Button {
                anchors.left: parent.left
                visible: screen.trusting || screen.signingIn
                ghost: true
                text: Words.anotherQkvm
                enabled: !screen.session.busy
                onClicked: screen.session.anotherServer()
            }
            Button {
                anchors.right: parent.right
                visible: screen.naming
                primary: true
                text: Words.connect
                enabled: !screen.session.busy
                onClicked: screen.submit()
            }
            Button {
                id: trustButton

                objectName: "trust"
                anchors.right: parent.right
                visible: screen.trusting
                // The first time it is the thing to do. Later it is the exception, and looks it.
                primary: screen.session.certificateBefore === ""
                text: screen.session.certificateBefore === "" ? Words.trustThisCertificate : Words.trustTheNewCertificate
                onClicked: screen.session.trustCertificate()
            }
            Button {
                objectName: "cancelBrowser"
                anchors.left: parent.left
                visible: screen.inBrowser
                ghost: true
                text: Words.cancel
                onClicked: screen.askingWho ? screen.session.answerBrowserAccount(false) : screen.session.cancelBrowserSignIn()
            }
            Button {
                objectName: "openBrowserPage"
                anchors.right: parent.right
                visible: screen.inBrowser && !screen.askingWho
                text: screen.askingWhere ? Words.openThatPage : Words.openThePageAgain
                onClicked: screen.session.openBrowserPage()
            }
            Button {
                objectName: "browserAccountMeant"
                anchors.right: parent.right
                visible: screen.askingWho
                text: Words.goOn
                onClicked: screen.session.answerBrowserAccount(true)
            }
            Button {
                anchors.right: parent.right
                visible: screen.signingIn
                primary: true
                text: Words.signIn
                enabled: !screen.session.busy
                onClicked: screen.submit()
            }
        }
    }

    // A password is not kept once it was used, nor for another server.
    Connections {
        function onChanged() {
            if (screen.session.stage !== "signIn") {
                password.text = "";
                code.text = "";
            }
            screen.suggest();
            if (!screen.session.busy)
                screen.takeFocus();
        }

        target: screen.session
    }

    // A certificate's SHA-256 under what it is, in letters that are all of one width.
    component Fingerprint: Column {
        id: fingerprint

        property string label
        property string written

        // In four lines of eight, as it is easiest to compare by eye.
        readonly property string inLines: {
            const pairs = written.split(":");
            const lines = [];
            for (let at = 0; at < pairs.length; at += 8)
                lines.push(pairs.slice(at, at + 8).join(":"));
            return lines.join("\n");
        }

        width: parent.width
        spacing: 5

        Text {
            textFormat: Text.PlainText
            text: fingerprint.label
            color: Theme.muted
            font.pixelSize: Theme.headingSize
            font.weight: Font.DemiBold
            font.capitalization: Font.AllUppercase
            font.letterSpacing: 0.9
        }
        Rectangle {
            width: parent.width
            height: letters.implicitHeight + 16
            radius: Theme.radius
            color: Theme.inset
            border.width: 1
            border.color: Theme.lineStrong

            Text {
                id: letters

                textFormat: Text.PlainText
                anchors.centerIn: parent
                text: fingerprint.inLines
                color: Theme.text
                font.family: "Consolas"
                font.pixelSize: Theme.textSize
                lineHeight: 1.25
                Accessible.name: fingerprint.label + ": " + fingerprint.written
            }
        }
    }
}
