pragma ComponentBehavior: Bound

import QtQuick
import Qkvm

// Discovery only supplies an address. Signing in and deciding what certificate to remember remain
// the existing Add KVM workflow's job.
Dialog {
    id: box

    required property DiscoveryView discovery

    title: Words.discoverKvms
    width: Math.min(640, parent ? parent.width - 24 : 640)
    onAboutToShow: discovery.prepare()
    onAboutToHide: discovery.stop()
    onClosed: discovery.closed()

    Column {
        width: box.availableWidth
        spacing: 14

        Flickable {
            id: scrolled

            objectName: "discoveryContents"
            width: parent.width
            height: Math.min(contents.height, Math.max(100, (box.parent ? box.parent.height : 800) - 56 - 36 - 24 - 28 - status.height - Theme.controlHeight))
            contentHeight: contents.height
            clip: true
            boundsBehavior: Flickable.StopAtBounds

            Column {
                id: contents

                width: scrolled.width
                spacing: 12

                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    text: Words.discoveryHint
                    color: Theme.muted
                    font.pixelSize: Theme.textSize
                    wrapMode: Text.WordWrap
                }
                Repeater {
                    model: box.discovery.networks

                    delegate: Check {
                        id: network

                        required property var modelData
                        required property int index

                        objectName: "discoveryNetwork"
                        width: contents.width
                        enabled: !box.discovery.busy
                        checked: modelData.selected
                        text: modelData.tailnet ? Words.discoveryTailnet.arg(modelData.label).arg(modelData.hostCount) : Words.discoveryNetwork.arg(modelData.label).arg(modelData.cidr).arg(modelData.hostCount)
                        onToggled: box.discovery.selectNetwork(index, checked)
                    }
                }
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: box.discovery.networks.length === 0
                    text: Words.discoveryNoNetworks
                    color: Theme.muted
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }
                Field {
                    id: scope

                    objectName: "discoveryScope"
                    width: parent.width
                    enabled: !box.discovery.busy
                    label: Words.discoveryScope
                    placeholder: "192.168.1.0/24"
                    text: box.discovery.manualScope
                    onEdited: box.discovery.manualScope = text
                    onAccepted: box.discovery.start(false)
                }
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    text: Words.discoveryScopeHint
                    color: Theme.muted
                    font.pixelSize: Theme.smallSize
                    wrapMode: Text.WordWrap
                }
                Text {
                    textFormat: Text.PlainText
                    objectName: "discoveryProblem"
                    width: parent.width
                    visible: text !== ""
                    text: box.discovery.problem
                    color: Theme.bad
                    font.pixelSize: Theme.textSize
                    wrapMode: Text.WordWrap
                }
                Text {
                    textFormat: Text.PlainText
                    objectName: "discoveryConfirmation"
                    width: parent.width
                    visible: box.discovery.confirmationNeeded
                    text: Words.discoveryConfirm.arg(box.discovery.planned)
                    color: Theme.text
                    font.pixelSize: Theme.textSize
                    wrapMode: Text.WordWrap
                }
                Repeater {
                    model: box.discovery.notes

                    delegate: Text {
                        required property string modelData

                        textFormat: Text.PlainText
                        objectName: "discoveryNote"
                        width: contents.width
                        text: modelData
                        color: Theme.muted
                        font.pixelSize: Theme.textSize
                        wrapMode: Text.WordWrap
                    }
                }
                Text {
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: box.discovery.count > 0
                    text: Words.discoveryFound.arg(box.discovery.count)
                    color: Theme.text
                    font.pixelSize: Theme.headingSize
                    font.weight: Font.DemiBold
                }
                ListView {
                    id: results

                    objectName: "discoveryResults"
                    width: parent.width
                    height: Math.min(contentHeight, 220)
                    visible: box.discovery.count > 0
                    model: box.discovery
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    spacing: 8

                    delegate: Rectangle {
                        id: result

                        required property int index
                        required property string address
                        required property string family
                        required property bool supported
                        required property bool encrypted
                        required property string name
                        required property list<string> also

                        width: results.width
                        // (As high as its lines, where what is said of it takes more than one: a PC's Intel AMT
                        // engine over plain HTTP, 3-C1.)
                        height: Math.max(76, lines.implicitHeight + 20)
                        // How high it is without the other addresses of its KVM, which come later: its button stands
                        // in the middle of that, and stays there as they come.
                        readonly property real ownHeight: Math.max(76, lines.implicitHeight + 20 - (others.visible ? others.height + lines.spacing : 0))

                        radius: Theme.radius
                        color: Theme.inset
                        border.color: Theme.line

                        Column {
                            id: lines

                            x: 10
                            y: 10
                            width: parent.width - choose.width - 30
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
                            // The other addresses its KVM answered at, each with the way to use that one, as the
                            // web has a choice of them: under all there was, which stays where it is.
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
                            }
                        }
                        Button {
                            id: choose

                            objectName: "discoveryChoose"
                            anchors.right: parent.right
                            anchors.rightMargin: 10
                            y: (result.ownHeight - height) / 2
                            visible: result.supported
                            enabled: box.discovery.active
                            text: Words.discoveryUseAddress
                            onClicked: box.discovery.choose(result.index)
                        }
                    }
                }
            }
        }
        Text {
            id: status

            textFormat: Text.PlainText
            objectName: "discoveryStatus"
            width: parent.width
            text: box.discovery.busy ? (box.discovery.total === 0 ? Words.discoveryAskingTailnet : box.discovery.count === 1 ? Words.discoveryProgressOne.arg(box.discovery.completed).arg(box.discovery.total) : Words.discoveryProgress.arg(box.discovery.completed).arg(box.discovery.total).arg(box.discovery.count)) : box.discovery.state === "complete" ? (box.discovery.count === 1 ? Words.discoveryCompleteOne : Words.discoveryComplete.arg(box.discovery.count)) : box.discovery.state === "failed" ? Words.discoveryFailed : box.discovery.state === "stopped" ? Words.discoveryStopped.arg(box.discovery.completed).arg(box.discovery.total) : Words.discoveryReady
            color: Theme.muted
            font.pixelSize: Theme.smallSize
            wrapMode: Text.WordWrap
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }
        Row {
            anchors.right: parent.right
            spacing: 8

            Button {
                objectName: "discoveryClose"
                text: Words.close
                onClicked: box.close()
            }
            Button {
                objectName: "discoveryStop"
                visible: box.discovery.busy
                text: Words.stop
                onClicked: box.discovery.stop()
            }
            Button {
                objectName: "discoveryStart"
                visible: !box.discovery.busy
                primary: true
                enabled: box.discovery.active
                text: box.discovery.confirmationNeeded ? Words.discoverySearchConfirmed.arg(box.discovery.planned) : Words.discoverySearch
                onClicked: box.discovery.start(box.discovery.confirmationNeeded)
            }
        }
    }
}
