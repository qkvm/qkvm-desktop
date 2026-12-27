pragma ComponentBehavior: Bound

import QtQuick
import Qkvm

// What is publicly known of the firmware of the machine whose menu is open: each hole in a sentence, the names it is
// known by, and the way to where it is public. A box of its own over the menu, as the page has it, so that nothing in the
// menu moves for it. It goes with the menu, and where nothing is told of the machine any more. Where it is longer than
// the window lets it be, it scrolls. What it shows may be a server's word: text, never markup.
Dialog {
    id: box

    required property ActionsView actions

    readonly property var holes: actions.menu.firmware?.holes ?? []

    function reveal(link: Item) {
        const top = link.mapToItem(all, 0, 0).y;
        if (top < scroller.contentY)
            scroller.contentY = Math.max(0, top - 8);
        else if (top + link.height > scroller.contentY + scroller.height)
            scroller.contentY = Math.min(scroller.contentHeight - scroller.height, top + link.height + 8 - scroller.height);
    }

    title: Words.whatIsKnownOfTheFirmware
    width: Math.min(560, parent ? parent.width - 24 : 560)
    height: Math.min(implicitHeight, parent ? parent.height - 24 : implicitHeight)

    onHolesChanged: {
        if (holes.length === 0)
            close();
    }
    onAboutToShow: scroller.contentY = 0

    contentItem: Flickable {
        id: scroller

        objectName: "firmwareHoles"
        implicitHeight: all.implicitHeight
        contentHeight: all.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        onContentHeightChanged: returnToBounds()

        ScrollMark {
            flickable: scroller
        }

        Column {
            id: all

            width: scroller.width - 10
            spacing: 14

            Repeater {
                model: box.holes

                delegate: Column {
                    id: hole

                    required property var modelData
                    required property int index

                    width: all.width
                    spacing: 6

                    Rectangle {
                        width: parent.width
                        height: 1
                        visible: hole.index > 0
                        color: Theme.line
                    }
                    Text {
                        textFormat: Text.PlainText
                        width: parent.width
                        topPadding: hole.index > 0 ? 8 : 0
                        text: hole.modelData.says
                        color: Theme.text
                        font.pixelSize: Theme.textSize
                        wrapMode: Text.Wrap
                    }
                    Text {
                        textFormat: Text.PlainText
                        width: parent.width
                        visible: text !== ""
                        text: hole.modelData.knownAs
                        color: Theme.muted
                        font.pixelSize: Theme.smallSize
                        wrapMode: Text.Wrap
                    }
                    Button {
                        id: link

                        objectName: "firmwareSource:" + hole.modelData.hole
                        visible: text !== ""
                        ghost: true
                        symbol: "external"
                        text: hole.modelData.link
                        onClicked: box.actions.openFirmwareSource(hole.modelData.hole)
                        onActiveFocusChanged: {
                            if (activeFocus)
                                box.reveal(link);
                        }
                    }
                }
            }
        }
    }
}
