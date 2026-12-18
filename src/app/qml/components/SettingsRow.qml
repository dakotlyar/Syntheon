// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import Syntheon

// One row of Settings: its name and a line of help on the left, the controls on the right (below on a
// narrow window), a line under it. Every Settings row is one of these, so a new one (the NPU setup in
// phase 4d) is one more row and nothing else changes.
ColumnLayout {
    id: root

    property string label
    property string hint
    property bool last: false
    property bool narrow: false
    default property alias controls: right.data

    Layout.fillWidth: true
    spacing: 0

    GridLayout {
        Layout.fillWidth: true
        Layout.margins: 16
        columns: root.narrow ? 1 : 2
        columnSpacing: 24
        rowSpacing: 8
        ColumnLayout {
            Layout.preferredWidth: 280
            Layout.alignment: Qt.AlignTop
            spacing: 2
            SbText { text: root.label; font.weight: Font.DemiBold }
            SbText {
                visible: root.hint.length > 0
                text: root.hint
                kind: "small"
                wrapMode: Text.WordWrap
                Layout.preferredWidth: 260
            }
        }
        ColumnLayout {
            id: right
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignTop
            spacing: 10
        }
    }
    Rectangle { visible: !root.last; Layout.fillWidth: true; implicitHeight: 1; color: Theme.line }
}
