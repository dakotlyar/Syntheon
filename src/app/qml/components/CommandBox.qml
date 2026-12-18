// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import Syntheon

// A command to copy: the text in the data font, which wraps anywhere so a long path is never cut, and a
// Copy button. The text can also be selected by hand.
Rectangle {
    id: root

    property string command
    property string label: qsTr("Command")   // what a screen reader calls it

    implicitHeight: Math.max(row.implicitHeight, 36) + 20
    implicitWidth: 360
    radius: Theme.radiusInner
    color: Theme.sunk
    border.width: 1
    border.color: Theme.line
    Accessible.role: Accessible.Grouping
    Accessible.name: label

    // Copies without showing anything: a text edit holds the text and copies its selection.
    TextEdit { id: copier; visible: false; text: root.command }
    Timer { id: reset; interval: 2000; onTriggered: copyButton.text = qsTr("Copy") }

    RowLayout {
        id: row
        anchors.fill: parent
        anchors.margins: 10
        anchors.leftMargin: 14
        spacing: 12
        TextEdit {
            objectName: "commandText"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            Layout.alignment: Qt.AlignVCenter
            text: root.command
            readOnly: true
            selectByMouse: true
            wrapMode: TextEdit.WrapAnywhere
            textFormat: TextEdit.PlainText
            font.family: Theme.dataFamily
            font.pixelSize: 12
            color: Theme.ink
            Accessible.role: Accessible.StaticText
            Accessible.name: root.label + ": " + root.command
        }
        SbButton {
            id: copyButton
            objectName: "commandCopy"
            Layout.alignment: Qt.AlignTop
            text: qsTr("Copy")
            Accessible.name: qsTr("Copy %1").arg(root.label)
            onClicked: {
                copier.selectAll()
                copier.copy()
                text = qsTr("Copied")
                reset.restart()
            }
        }
    }
}
