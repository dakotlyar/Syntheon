// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// A list of steps with a right-hand value for each: waiting, doing, done or failed.
//   model: [{ id, label, value, state: "waiting" | "doing" | "done" | "failed" }]
// The icon and the label's weight carry the state; the color only repeats it, and a screen reader is
// told the state in words.
ColumnLayout {
    id: root

    property var model: []
    // Row names for the spoken state.
    function stateWord(state) {
        return state === "doing" ? qsTr("in progress")
             : state === "done" ? qsTr("done")
             : state === "failed" ? qsTr("failed")
             : qsTr("waiting")
    }

    spacing: 0
    Accessible.role: Accessible.List
    Accessible.name: qsTr("Setup steps")

    Repeater {
        model: root.model
        delegate: RowLayout {
            id: row
            required property var modelData
            required property int index
            readonly property string stepState: row.modelData.state
            objectName: "step-" + row.modelData.id
            Layout.fillWidth: true
            Layout.preferredHeight: 36
            spacing: 14
            Accessible.role: Accessible.ListItem
            Accessible.name: row.modelData.label + ", " + root.stateWord(row.stepState)
                             + (row.modelData.value.length > 0 ? ", " + row.modelData.value : "")

            // The mark: a tick, a dot, a ring or a crossed circle.
            Item {
                objectName: "stepMark"
                Layout.preferredWidth: 18
                Layout.preferredHeight: 18
                Accessible.ignored: true
                Icon {
                    anchors.centerIn: parent
                    width: 16; height: 16
                    visible: row.stepState === "done"
                    path: "M3 8.5l3 3 7-7"
                    color: Theme.good
                    strokeWidth: 2
                }
                Rectangle {
                    anchors.centerIn: parent
                    width: 10; height: 10; radius: 5
                    visible: row.stepState === "doing"
                    color: Theme.tNpu
                }
                Rectangle {
                    anchors.centerIn: parent
                    width: 9; height: 9; radius: 4.5
                    visible: row.stepState === "waiting"
                    color: "transparent"
                    border.width: 1.5
                    border.color: Theme.outline
                }
                Icon {
                    anchors.centerIn: parent
                    width: 17; height: 17
                    visible: row.stepState === "failed"
                    strokeWidth: 1.6
                    color: Theme.bad
                    path: "M1.5 8 A6.5 6.5 0 1 0 14.5 8 A6.5 6.5 0 1 0 1.5 8 Z M5.7 5.7 L10.3 10.3 M10.3 5.7 L5.7 10.3"
                }
            }
            SbText {
                objectName: "stepLabel"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                text: row.modelData.label
                elide: Text.ElideRight
                font.weight: row.stepState === "doing" || row.stepState === "failed" ? Font.DemiBold : Font.Normal
                color: row.stepState === "waiting" ? Theme.muted : Theme.ink
                Accessible.ignored: true
            }
            SbText {
                objectName: "stepValue"
                visible: text.length > 0
                text: row.modelData.value
                kind: "small"
                font.features: Theme.tabularFigures
                color: row.stepState === "failed" ? Theme.bad : Theme.muted
                Accessible.ignored: true
            }
        }
    }
}
