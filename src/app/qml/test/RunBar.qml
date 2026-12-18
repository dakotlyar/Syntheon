// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// The bar pinned to the bottom of the Test page: what is picked and how long
// it takes, Options and Start. What blocks Start, or why the last Start was
// refused, is written above it in full sentences. That text sits in a box that
// never grows past `reasonsMaxHeight` (it scrolls inside), so a long list can't
// squeeze the cards above, even at the smallest window.
ColumnLayout {
    id: root

    property bool compact: false          // the smallest window: no test icons
    property real reasonsMaxHeight: 84
    signal optionsRequested()
    readonly property Item optionsButton: optionsBtn

    readonly property var reasons: {
        const list = []
        for (const e of RunController.startErrors)
            list.push({ text: e, tone: "bad" })
        if (RunController.selectedCount > 0)
            for (const p of RunController.problems)
                list.push({ text: p, tone: "warn" })
        return list
    }
    readonly property bool checking: RunController.busyState === "checking"

    objectName: "runBarColumn"
    spacing: 8

    // Why Start is off, or was refused.
    Flickable {
        id: reasonsView
        objectName: "reasons"
        visible: root.reasons.length > 0
        Layout.fillWidth: true
        Layout.preferredHeight: Math.min(reasonsColumn.implicitHeight, root.reasonsMaxHeight)
        contentWidth: width
        contentHeight: reasonsColumn.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: reasonsView.contentHeight > reasonsView.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }

        ColumnLayout {
            id: reasonsColumn
            objectName: "reasonsColumn"
            width: reasonsView.width - 14
            x: 4
            spacing: 4
            Repeater {
                model: root.reasons
                delegate: RowLayout {
                    id: reason
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 8
                    Icon {
                        Layout.alignment: Qt.AlignTop
                        Layout.topMargin: 2
                        strokeWidth: 1.6
                        color: Theme.toneColor(reason.modelData.tone)
                        path: "M8 2 L14.5 13.5 L1.5 13.5 Z M8 6.5 L8 9.5 M8 11.5 L8 11.6"
                    }
                    SbText {
                        objectName: reason.modelData.tone === "bad" ? "startError" : "problem"
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        text: reason.modelData.text
                        kind: "small"
                        color: Theme.ink
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.AlertMessage
                    }
                }
            }
        }
    }

    Box {
        objectName: "runBar"
        Layout.fillWidth: true
        implicitHeight: Math.max(72, bar.implicitHeight + 24)

        RowLayout {
            id: bar
            anchors.fill: parent
            anchors.leftMargin: 18
            anchors.rightMargin: 14
            anchors.topMargin: 12
            anchors.bottomMargin: 12
            spacing: 12

            // The picked tests, as their icons (hidden when the window is small).
            Row {
                objectName: "pickedTiles"
                visible: !root.compact && RunController.selectedCount > 0
                spacing: 6
                Repeater {
                    model: RunController.tabs
                    delegate: TestTile {
                        required property var modelData
                        testId: modelData.id
                        colorToken: modelData.colorToken
                        size: 32
                    }
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                spacing: 0
                SbText {
                    objectName: "selectedCount"
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                    font.weight: Font.DemiBold
                    text: {
                        const n = RunController.selectedCount
                        if (n === 0)
                            return qsTr("Pick a test to start")
                        if (RunController.runsAloneSelected)
                            return qsTr("Battery run")
                        return n === 1 ? qsTr("1 test, about %1").arg(RunController.estimateDuration)
                                       : qsTr("%1 tests, about %2").arg(n).arg(RunController.estimateDuration)
                    }
                }
                SbText {
                    id: estimate
                    objectName: "estimate"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    kind: "caption"
                    text: {
                        if (RunController.selectedCount === 0)
                            return qsTr("Or press Select all.")
                        if (RunController.runsAloneSelected)
                            return qsTr("It %1.").arg(RunController.estimateText)
                        return qsTr("Close other apps for the most accurate score.")
                    }
                }
            }
            SbButton {
                id: optionsBtn
                objectName: "optionsButton"
                text: qsTr("Options")
                enabled: RunController.selectedCount > 0
                onClicked: root.optionsRequested()
            }
            SbButton {
                objectName: "runButton"
                primary: true
                large: true
                text: root.checking ? qsTr("Checking…")
                      : RunController.runsAloneSelected ? qsTr("Start battery run") : qsTr("Start")
                enabled: RunController.canStart && !root.checking
                onClicked: RunController.requestStart()
            }
        }
    }
}
