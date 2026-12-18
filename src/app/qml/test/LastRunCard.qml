// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import Syntheon

// The newest run from History: its score, when and how many tests, and a way
// to its Results. No run yet: a line saying where the first score will show.
Rectangle {
    id: root

    property bool compact: false
    readonly property var run: History.latest
    readonly property bool hasRun: run.uuid !== undefined

    objectName: "lastRunCard"
    implicitHeight: Math.max(compact ? 120 : 168, column.implicitHeight + 32)
    radius: Theme.radiusCard
    color: Theme.sunk
    border.width: 1
    border.color: Theme.line

    ColumnLayout {
        id: column
        x: 16
        y: 16
        width: root.width - 32
        height: root.height - 32
        spacing: 2

        SbText { text: qsTr("Last run"); kind: "small" }
        SbText {
            objectName: "lastRunScore"
            visible: root.hasRun
            Layout.fillWidth: true
            text: root.hasRun ? root.run.overall : ""
            kind: "number"
            elide: Text.ElideRight
        }
        SbText {
            objectName: "lastRunWhen"
            visible: root.hasRun
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            kind: "caption"
            text: {
                if (!root.hasRun)
                    return ""
                const n = root.run.testCount
                const tests = n === 1 ? qsTr("1 test") : qsTr("%1 tests").arg(n)
                return root.run.partial ? qsTr("%1 · %2 · partial").arg(root.run.date).arg(tests)
                                        : qsTr("%1 · %2").arg(root.run.date).arg(tests)
            }
        }
        SbText {
            objectName: "lastRunEmpty"
            visible: !root.hasRun
            Layout.fillWidth: true
            text: qsTr("Your first score will show here")
            wrapMode: Text.WordWrap
        }
        Item { Layout.fillHeight: true; Layout.minimumHeight: 8 }
        SbText {
            id: link
            objectName: "openLastResults"
            visible: root.hasRun
            text: qsTr("Open results")
            kind: "caption"
            font.weight: Font.DemiBold
            color: Theme.brand
            activeFocusOnTab: true
            Accessible.role: Accessible.Button
            Accessible.name: qsTr("Open results of the last run")
            Accessible.onPressAction: root.open()
            Keys.onSpacePressed: root.open()
            Keys.onReturnPressed: root.open()
            TapHandler { onTapped: root.open() }
            HoverHandler { cursorShape: Qt.PointingHandCursor }
            FocusRing { active: link.activeFocus; controlRadius: 4 }
        }
    }

    function open() {
        if (hasRun && Results.openFromHistory(run.uuid))
            AppController.section = "results"
    }
}
