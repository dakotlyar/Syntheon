// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// "This run": one row per planned test, with its score or its state as an
// icon, a word and a color. A failed or skipped test says why.
Box {
    id: root

    property var model: RunController.queue

    implicitHeight: col.implicitHeight + 44

    function icon(state) {
        switch (state) {
        case "done": return "M3 8.5 L6.5 12 L13 4.5"
        case "running": return "M5.5 3.5 L12 8 L5.5 12.5 Z"
        case "queued": return "M1.5 8 A6.5 6.5 0 1 0 14.5 8 A6.5 6.5 0 1 0 1.5 8 Z M8 4.5 L8 8 L10.5 9.5"
        case "na": return "M3.5 8 L12.5 8"
        case "error": return "M1.5 8 A6.5 6.5 0 1 0 14.5 8 A6.5 6.5 0 1 0 1.5 8 Z M5.7 5.7 L10.3 10.3 M10.3 5.7 L5.7 10.3"
        case "cancelled": return "M4 4 L12 4 L12 12 L4 12 Z"
        case "timed_out": return "M4 2.5 L12 2.5 M4 13.5 L12 13.5 M5 2.5 L5 4.5 L11 11.5 L11 13.5 M11 2.5 L11 4.5 L5 11.5 L5 13.5"
        case "interrupted": return "M8 2 L14.5 13.5 L1.5 13.5 Z M8 6.5 L8 9.5 M8 11.5 L8 11.6"
        default: return "M2 8 A6 6 0 1 0 14 8 A6 6 0 1 0 2 8 Z"  // not run
        }
    }
    function word(state) {
        switch (state) {
        case "done": return qsTr("Done")
        case "running": return qsTr("Running")
        case "queued": return qsTr("Waiting")
        case "na": return qsTr("N/A")
        case "error": return qsTr("Error")
        case "cancelled": return qsTr("Stopped")
        case "timed_out": return qsTr("Timed out")
        case "interrupted": return qsTr("Interrupted")
        default: return qsTr("Not run")
        }
    }
    function failed(state) { return state === "error" || state === "timed_out" || state === "interrupted" }

    ColumnLayout {
        id: col
        x: 22
        y: 22
        width: root.width - 44
        spacing: 20

        SbText { text: qsTr("This run"); kind: "small"; font.weight: Font.Medium }

        Repeater {
            model: root.model
            delegate: RowLayout {
                id: row
                required property string testId
                required property string name
                required property string colorToken
                required property string runState
                required property real fraction
                required property string stage
                required property string score

                readonly property bool idle: runState === "queued" || runState === "not_run" || runState === "na"
                readonly property color tone: runState === "done" ? Theme.good
                                              : root.failed(runState) ? Theme.bad
                                              : runState === "cancelled" ? Theme.warn
                                              : runState === "running" ? Theme.ink : Theme.muted
                readonly property string stateWord: runState === "done" && score.length > 0 ? score
                                                    : runState === "running" ? qsTr("Running · %1%").arg(Math.round(fraction * 100))
                                                    : root.word(runState)
                // Why it didn't finish. The others say it all in the state word.
                readonly property string reason: runState === "na" || root.failed(runState) ? stage : ""

                objectName: "queue-" + testId
                Layout.fillWidth: true
                spacing: 12
                Accessible.role: Accessible.ListItem
                Accessible.name: name + ", " + (runState === "done" && score.length > 0 ? qsTr("Done, %1 points").arg(score) : stateWord)
                                 + (reason.length > 0 ? ", " + reason : "")

                TestTile {
                    testId: row.testId
                    colorToken: row.colorToken
                    size: 34
                    dim: row.idle
                    Layout.alignment: Qt.AlignTop
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 5
                        SbText {
                            Layout.fillWidth: true
                            text: row.name
                            elide: Text.ElideRight
                            font.weight: Font.DemiBold
                            color: row.idle ? Theme.muted : Theme.ink
                            Accessible.ignored: true
                        }
                        Icon {
                            objectName: "stateIcon"
                            Layout.preferredWidth: 12
                            Layout.preferredHeight: 12
                            strokeWidth: 1.8
                            path: root.icon(row.runState)
                            color: row.tone
                        }
                        SbText {
                            objectName: "state"
                            text: row.stateWord
                            kind: "caption"
                            font.weight: Font.DemiBold
                            font.features: Theme.tabularFigures
                            color: row.tone
                            Accessible.ignored: true
                        }
                    }
                    ProgressTrack {
                        Layout.fillWidth: true
                        value: row.runState === "done" ? 1 : row.fraction
                        fill: root.failed(row.runState) ? Theme.bad
                              : row.runState === "cancelled" || row.idle ? Theme.na : Theme.testColor(row.colorToken)
                        Accessible.ignored: true
                    }
                    SbText {
                        objectName: "reason"
                        visible: row.reason.length > 0
                        Layout.fillWidth: true
                        text: row.reason
                        textFormat: Text.PlainText
                        kind: "caption"
                        wrapMode: Text.Wrap
                        Accessible.ignored: true
                    }
                }
            }
        }
    }
}
