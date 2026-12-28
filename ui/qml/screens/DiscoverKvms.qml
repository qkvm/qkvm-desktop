pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Templates as T
import Qkvm

// Which networks to look through, how far the search has come, and what it found, as the page's box has it (app.js,
// findDialog). Discovery only supplies an address: signing in and deciding what certificate to remember remain the
// existing Add KVM workflow's job.
//
// One box that holds still: one size and place whatever it shows, and only its list scrolls. Its first line says what
// will be searched as it is ticked now, with Stop and Search at its right; under it the list (the networks, and from
// Search on what is found), the line for what is not in the list, and at its foot the way back to the networks and what
// is said. A control that cannot be used is shown disabled, never taken away, so that nothing comes to stand where
// another one stood.
Dialog {
    id: box

    required property DiscoveryView discovery
    // One height, whatever it shows: as high as the window lets it be, up to this.
    readonly property real high: Math.min(620, (parent ? parent.height : 640) - 24)

    title: Words.discoverKvms
    width: Math.min(640, parent ? parent.width - 24 : 640)
    height: high
    // A click beside it is a slip of the hand while it searches, and as long as it shows what was found: that is gone
    // with the box. (Esc and the way out are meant.)
    closePolicy: discovery.showsFound ? T.Popup.CloseOnEscape : T.Popup.CloseOnEscape | T.Popup.CloseOnPressOutside
    onAboutToShow: discovery.prepare()
    onOpened: {
        if (start.enabled)
            start.forceActiveFocus(Qt.OtherFocusReason);
        else
            scope.takeFocus();
    }
    onAboutToHide: discovery.stop()
    onClosed: discovery.closed()

    Item {
        id: inside

        width: box.availableWidth
        // (Under the title's line, which the box's height counts and its available height does not.)
        height: box.high - box.implicitHeaderHeight - box.topPadding - box.bottomPadding

        // The first line: what will be searched and about how long that takes, or why it cannot be. (Room for three.)
        Item {
            id: head

            width: parent.width
            height: Math.max(Theme.controlHeight, 3 * Math.ceil(lineOfAim.height))

            Text {
                id: aim

                textFormat: Text.PlainText
                objectName: "discoveryAim"
                anchors.left: parent.left
                anchors.right: does.left
                anchors.rightMargin: 14
                height: parent.height
                text: box.discovery.aim
                color: Theme.text
                font.pixelSize: Theme.smallSize
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
                Accessible.role: Accessible.StaticText
                Accessible.name: text

                FontMetrics {
                    id: lineOfAim

                    font: aim.font
                }
            }
            Row {
                id: does

                anchors.right: parent.right
                spacing: 8

                Button {
                    objectName: "discoveryStop"
                    enabled: box.discovery.busy
                    text: Words.stop
                    // (What had the keyboard, Search or the line, is off while it searches.)
                    onEnabledChanged: {
                        if (enabled)
                            forceActiveFocus(Qt.OtherFocusReason);
                    }
                    onClicked: box.discovery.stop()
                }
                Button {
                    id: start

                    objectName: "discoveryStart"
                    primary: true
                    enabled: box.discovery.canSearch
                    symbol: "search"
                    text: Words.discoverySearch
                    onClicked: box.discovery.start(false)
                }
            }
        }
        // The networks, or what was found: all that is left of the box between what is above and under it, and the
        // one part that scrolls.
        Rectangle {
            id: frame

            objectName: "discoveryContents"
            y: head.height + 10
            width: parent.width
            height: Math.max(60, another.y - 10 - y)
            radius: Theme.radius
            color: Theme.inset
            border.width: 1
            border.color: Theme.line

            ListView {
                id: choosing

                objectName: "discoveryChoice"
                x: 1
                y: 1
                width: parent.width - 2
                height: parent.height - 2
                visible: !box.discovery.showsFound
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: box.discovery.networks
                // (Every row is there, seen or not: Tab goes through them all.)
                cacheBuffer: 34 * 60
                Accessible.role: Accessible.List
                Accessible.name: Words.discoveryNetworks

                // Why none of them is ticked, where none is: above them all, so that it is seen in the smallest window.
                header: Item {
                    property real before: 0

                    width: choosing.width
                    height: noneTicked.visible ? noneTicked.height + 20 : 0
                    // (It grows upwards, and the list alone would stay where it was, with this out of sight.)
                    onHeightChanged: {
                        choosing.contentY -= height - before;
                        before = height;
                    }

                    Text {
                        id: noneTicked

                        textFormat: Text.PlainText
                        objectName: "discoveryNoneTicked"
                        x: 14
                        y: 10
                        width: parent.width - 28
                        visible: text !== ""
                        text: box.discovery.leftOut
                        color: Theme.text
                        font.pixelSize: Theme.smallSize
                        wrapMode: Text.WordWrap
                    }
                }
                delegate: Item {
                    id: row

                    required property var modelData
                    required property int index

                    width: choosing.width
                    // (What Windows calls a virtual switch, and the part of it that is listed, takes two lines.)
                    height: Math.max(44, called.implicitHeight + 12)

                    Rectangle {
                        width: parent.width
                        height: 1
                        visible: row.index > 0 || box.discovery.leftOut !== ""
                        color: Theme.line
                    }
                    Check {
                        id: network

                        objectName: "discoveryNetwork"
                        x: 14
                        width: parent.width - 28
                        height: parent.height
                        checked: box.discovery.ticks[row.index] ?? false
                        text: row.modelData.network
                        Accessible.description: row.modelData.hint
                        onToggled: box.discovery.selectNetwork(row.index, checked)
                        // (By the keyboard alone: a list that moved under a press would take the click away.)
                        onVisualFocusChanged: {
                            if (visualFocus)
                                choosing.positionViewAtIndex(row.index, ListView.Contain);
                        }

                        contentItem: Item {
                            Column {
                                id: called

                                x: 16 + network.spacing
                                anchors.verticalCenter: parent.verticalCenter
                                width: parent.width - x
                                spacing: 1

                                Text {
                                    textFormat: Text.PlainText
                                    width: parent.width
                                    text: network.text
                                    color: Theme.text
                                    font: network.font
                                    elide: Text.ElideRight
                                }
                                Text {
                                    textFormat: Text.PlainText
                                    objectName: "discoveryNetworkHint"
                                    width: parent.width
                                    visible: text !== ""
                                    text: row.modelData.hint
                                    color: Theme.muted
                                    font.pixelSize: Theme.smallSize
                                    wrapMode: Text.WordWrap
                                    maximumLineCount: 3
                                    elide: Text.ElideRight
                                }
                            }
                        }
                    }
                }
                footer: Column {
                    width: choosing.width
                    topPadding: 10
                    bottomPadding: 10

                    Text {
                        textFormat: Text.PlainText
                        objectName: "discoveryHint"
                        x: 14
                        width: parent.width - 28
                        text: Words.discoveryHint
                        color: Theme.muted
                        font.pixelSize: Theme.smallSize
                        wrapMode: Text.WordWrap
                    }
                }
            }
            ListView {
                id: results

                objectName: "discoveryResults"
                x: 1
                y: 1
                width: parent.width - 2
                height: parent.height - 2
                visible: box.discovery.showsFound
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: box.discovery
                Accessible.role: Accessible.List
                Accessible.name: Words.discoverKvms

                delegate: Item {
                    id: result

                    required property int index
                    required property string address
                    required property string family
                    required property bool supported
                    required property bool encrypted
                    required property string name
                    required property list<string> also
                    required property int more

                    width: results.width
                    // (As high as its lines, where what is said of it takes more than one: a PC's Intel AMT engine
                    // over plain HTTP, 3-C1.)
                    height: Math.max(76, lines.implicitHeight + 20)
                    // How high it is without the other addresses of its KVM, which come later: its button stands in the
                    // middle of that, and stays there as they come.
                    readonly property real ownHeight: Math.max(76, lines.implicitHeight + 20 - (others.visible ? others.height + lines.spacing : 0))

                    Rectangle {
                        width: parent.width
                        height: 1
                        visible: result.index > 0
                        color: Theme.line
                    }
                    Column {
                        id: lines

                        x: 14
                        y: 10
                        width: parent.width - choose.width - 40
                        spacing: 4

                        Text {
                            textFormat: Text.PlainText
                            objectName: "discoveryAddress"
                            width: parent.width
                            // (A machine of a tailnet with what it is called there, as the page writes it.)
                            text: result.name === "" ? result.address : result.address + " · " + result.name
                            color: Theme.text
                            font.pixelSize: Theme.textSize
                            elide: Text.ElideRight
                        }
                        Text {
                            textFormat: Text.PlainText
                            objectName: "discoveryFamily"
                            width: parent.width
                            text: result.family === "kvmd" ? Words.discoveryKvmd : result.family === "jetkvm" ? Words.discoveryJetKvm : result.family === "amt" ? Words.discoveryAmt : Words.discoveryRedfish
                            color: Theme.muted
                            font.pixelSize: Theme.smallSize
                            elide: Text.ElideRight
                        }
                        // (Of a PC's Intel AMT engine over plain HTTP, what that gives away: 3-C1.)
                        Text {
                            textFormat: Text.PlainText
                            objectName: "discoverySaid"
                            width: parent.width
                            text: result.supported ? (result.encrypted ? Words.discoveryCheckAgain : result.family === "amt" ? Words.discoveryAmtPlainHttp : Words.discoveryPlainHttp) : Words.discoveryServerNeeded
                            color: Theme.muted
                            font.pixelSize: Theme.smallSize
                            wrapMode: Text.WordWrap
                            // (Four: a PC's Intel AMT engine over plain HTTP is said whole, 3-C1.)
                            maximumLineCount: 4
                            elide: Text.ElideRight
                        }
                        // The other addresses its KVM answered at, each with the way to use that one, as the web has a
                        // choice of them: under all there was, which stays where it is.
                        Column {
                            id: others

                            width: parent.width
                            spacing: 4
                            visible: result.also.length > 0

                            Repeater {
                                model: result.also

                                delegate: Item {
                                    id: other

                                    required property int index
                                    required property string modelData

                                    width: others.width
                                    height: useOther.height

                                    Text {
                                        id: where

                                        textFormat: Text.PlainText
                                        objectName: "discoveryAlso"
                                        anchors.verticalCenter: parent.verticalCenter
                                        width: Math.min(implicitWidth, parent.width - useOther.width - 8)
                                        text: Words.discoveryAlso.arg(other.modelData)
                                        color: Theme.muted
                                        font.pixelSize: Theme.smallSize
                                        elide: Text.ElideRight
                                    }
                                    Button {
                                        id: useOther

                                        objectName: "discoveryUseOther"
                                        anchors.left: where.right
                                        anchors.leftMargin: 8
                                        implicitHeight: 24
                                        enabled: box.discovery.active
                                        text: Words.discoveryUseThisAddress
                                        hint: where.text
                                        onClicked: box.discovery.chooseOther(result.index, other.index)
                                    }
                                }
                            }
                            Text {
                                textFormat: Text.PlainText
                                objectName: "discoveryMore"
                                width: parent.width
                                visible: result.more > 0
                                text: result.more === 1 ? Words.discoveryOneMore : Words.discoveryMore.arg(result.more)
                                color: Theme.muted
                                font.pixelSize: Theme.smallSize
                                elide: Text.ElideRight
                            }
                        }
                    }
                    Button {
                        id: choose

                        objectName: "discoveryChoose"
                        anchors.right: parent.right
                        anchors.rightMargin: 14
                        y: (result.ownHeight - height) / 2
                        visible: result.supported
                        enabled: box.discovery.active
                        text: Words.discoveryUseAddress
                        onClicked: box.discovery.choose(result.index)
                    }
                }
                // What is to be known of the tailnets of this search: under what was found, and scrolled with it.
                footer: Column {
                    width: results.width
                    topPadding: box.discovery.notes.length > 0 ? 10 : 0
                    bottomPadding: topPadding
                    spacing: 6

                    Repeater {
                        model: box.discovery.notes

                        delegate: Text {
                            required property string modelData

                            textFormat: Text.PlainText
                            objectName: "discoveryNote"
                            x: 14
                            width: results.width - 28
                            text: modelData
                            color: Theme.muted
                            font.pixelSize: Theme.smallSize
                            wrapMode: Text.WordWrap
                        }
                    }
                }
            }
            Text {
                textFormat: Text.PlainText
                objectName: "discoveryNothing"
                anchors.centerIn: parent
                width: parent.width - 36
                visible: box.discovery.showsFound && box.discovery.state === "complete" && results.count === 0 && box.discovery.notes.length === 0
                text: Words.discoveryNothing
                color: Theme.muted
                font.pixelSize: Theme.textSize
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
            }
            ScrollMark {
                flickable: choosing
            }
            ScrollMark {
                flickable: results
            }
        }
        // What is not in the list: Enter searches, as Search does.
        Column {
            id: another

            y: foot.y - 10 - height
            width: parent.width
            spacing: 4

            Field {
                id: scope

                objectName: "discoveryScope"
                width: parent.width
                enabled: !box.discovery.busy
                label: Words.discoveryScope
                placeholder: "10.0.5.0/24   10.0.5.10-10.0.5.40   https://10.0.5.20:8443"
                text: box.discovery.manualScope
                onEdited: box.discovery.manualScope = text
                onAccepted: box.discovery.start(false)
            }
            Text {
                textFormat: Text.PlainText
                objectName: "discoveryScopeHint"
                width: parent.width
                text: Words.discoveryScopeHint
                color: Theme.muted
                font.pixelSize: Theme.smallSize
                wrapMode: Text.WordWrap
            }
        }
        // The way back to the networks, and what is said: how far the search has come, what came of it, what went
        // wrong.
        Item {
            id: foot

            y: parent.height - height
            width: parent.width
            height: 36

            Button {
                id: back

                objectName: "discoveryBack"
                anchors.verticalCenter: parent.verticalCenter
                enabled: box.discovery.showsFound && !box.discovery.busy
                symbol: "chevronLeft"
                text: Words.discoveryNetworks
                onClicked: box.discovery.backToNetworks()
            }
            Text {
                textFormat: Text.PlainText
                objectName: "discoveryStatus"
                anchors.left: back.right
                anchors.leftMargin: 14
                anchors.right: turning.left
                anchors.rightMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                text: box.discovery.said
                color: box.discovery.saidBad ? Theme.bad : Theme.text
                font.pixelSize: Theme.textSize
                wrapMode: Text.WordWrap
                maximumLineCount: 2
                elide: Text.ElideRight
                Accessible.role: Accessible.StaticText
                Accessible.name: text
            }
            Spinner {
                id: turning

                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                visible: box.discovery.busy
            }
        }
    }
    // The question before a search of very many addresses: over the box, with how many and about how long.
    Dialog {
        id: question

        objectName: "discoveryQuestion"
        readonly property bool there: box.discovery.confirmationNeeded

        title: Words.discoveryMany
        width: Math.min(460, box.width - 24)
        onThereChanged: {
            if (there)
                open();
            else
                close();
        }
        onOpened: no.forceActiveFocus()
        onClosed: box.discovery.answer(false)

        Column {
            width: question.availableWidth
            spacing: 14

            Text {
                textFormat: Text.PlainText
                objectName: "discoveryConfirmation"
                width: parent.width
                text: box.discovery.confirmation
                color: Theme.text
                font.pixelSize: Theme.textSize
                wrapMode: Text.WordWrap
            }
            Item {
                width: parent.width
                height: Theme.controlHeight

                Row {
                    anchors.right: parent.right
                    spacing: 8

                    Button {
                        id: no

                        objectName: "discoveryNo"
                        text: Words.cancel
                        onClicked: box.discovery.answer(false)
                    }
                    Button {
                        objectName: "discoveryYes"
                        primary: true
                        text: Words.discoverySearch
                        onClicked: box.discovery.answer(true)
                    }
                }
            }
        }
    }
}
