// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// The live log. Created only when opened; the list makes rows for the lines in
// view, not for all of them.
Box {
    id: root

    // A var: toText() is the log model's own, not the list model type's.
    readonly property var log: RunController.log

    implicitHeight: 440

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 18
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            SbText { text: qsTr("Log"); font.weight: Font.DemiBold; Layout.fillWidth: true }
            SbButton {
                objectName: "copyLiveLog"
                text: qsTr("Copy")
                onClicked: {
                    const log = root.log
                    clipboardText.text = log.toText()
                    clipboardText.selectAll()
                    clipboardText.copy()
                }
            }
        }
        TextEdit { id: clipboardText; visible: false }

        ListView {
            id: logView
            objectName: "logView"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: RunController.log
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            // Follow the newest line unless the user scrolled up.
            property bool atEnd: true
            onMovementEnded: atEnd = atYEnd
            onCountChanged: if (atEnd) Qt.callLater(positionViewAtEnd)
            Component.onCompleted: Qt.callLater(positionViewAtEnd)
            // Three columns: time, the test (color dot + name, elided to a fixed
            // width), then the message without the test name it would otherwise
            // repeat.
            delegate: Item {
                id: logLine
                required property string time
                required property string testName
                required property string testColor
                required property string body
                required property string level
                readonly property color tint: level === "error" ? Theme.bad : level === "warning" ? Theme.warn : Theme.ink
                width: logView.width - 12
                height: Math.max(lineBody.implicitHeight, lineTime.implicitHeight) + 3
                SbText {
                    id: lineTime
                    objectName: "logTime"
                    width: 62
                    text: logLine.time
                    kind: "data"; font.pixelSize: 12
                    color: Theme.muted
                }
                Rectangle {
                    x: 66; y: 5
                    width: 6; height: 6; radius: 3
                    visible: logLine.testName.length > 0
                    color: Theme.testColor(logLine.testColor)
                }
                SbText {
                    objectName: "logTest"
                    x: 76; width: 104
                    text: logLine.testName
                    elide: Text.ElideRight
                    kind: "data"; font.pixelSize: 12
                    color: logLine.tint
                }
                SbText {
                    id: lineBody
                    objectName: "logBody"
                    x: 184; width: parent.width - x
                    text: logLine.body
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    kind: "data"; font.pixelSize: 12
                    lineHeight: 1.3
                    color: logLine.tint
                }
            }
        }
    }
}
