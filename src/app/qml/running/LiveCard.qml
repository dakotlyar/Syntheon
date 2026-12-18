// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// The test now running: a live chart, a list of readings, or (with neither)
// its stage and steps. While a test holds the interface, one static card.
// Nothing here animates.
Box {
    id: root

    readonly property var live: RunController.live
    readonly property bool held: RunController.interfaceHeld
    readonly property var chartData: live.chart
    readonly property bool charted: live.kind === "chart" && chartData.points !== undefined && chartData.points.length > 0
    readonly property var readings: live.readings
    readonly property bool listed: live.kind === "readings" && readings.length > 0
    readonly property string body: held ? "held" : charted ? "chart" : listed ? "readings" : "text"

    implicitHeight: held ? heldColumn.implicitHeight + 44 : col.implicitHeight + 44

    // --- held: the test draws in its own window ---
    ColumnLayout {
        id: heldColumn
        objectName: "heldCard"
        visible: root.held
        anchors.centerIn: parent
        width: parent.width - 44
        spacing: 16

        TestTile {
            testId: RunController.currentTestId
            colorToken: RunController.currentTestColor
            size: 64
            Layout.alignment: Qt.AlignHCenter
        }
        SbText {
            objectName: "heldTitle"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            kind: "number"
            text: RunController.heldTestName.length > 0 ? qsTr("%1 test running").arg(RunController.heldTestName) : qsTr("Test running")
        }
        SbText {
            objectName: "heldBody"
            Layout.fillWidth: true
            Layout.maximumWidth: 560
            Layout.alignment: Qt.AlignHCenter
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            kind: "muted"
            text: qsTr("This test draws in its own window. This window is paused so it doesn't use the GPU, and catches up when the test finishes. Keep the test window in front. Press Esc in it, or Stop here, to stop.")
        }
        Rectangle {
            visible: RunController.heldPart.length > 0
            Layout.alignment: Qt.AlignHCenter
            implicitWidth: partText.implicitWidth + 36
            implicitHeight: partText.implicitHeight + 18
            radius: height / 2
            color: Theme.raised
            SbText {
                id: partText
                objectName: "heldPart"
                visible: RunController.heldPart.length > 0
                anchors.centerIn: parent
                text: qsTr("Now: ") + RunController.heldPart
                font.weight: Font.DemiBold
            }
        }
    }

    ColumnLayout {
        id: col
        visible: !root.held
        x: 22
        y: 22
        width: root.width - 44
        height: root.height - 44
        spacing: 16

        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            TestTile {
                testId: RunController.currentTestId
                colorToken: RunController.currentTestColor
                size: 40
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 0
                SbText {
                    objectName: "liveName"
                    Layout.fillWidth: true
                    text: RunController.currentTestName
                    kind: "cardTitle"
                    elide: Text.ElideRight
                }
                SbText {
                    objectName: "liveCaption"
                    visible: text.length > 0
                    Layout.fillWidth: true
                    kind: "small"
                    wrapMode: Text.WordWrap
                    text: {
                        // A chart keeps the step it was measured in, and drops it once that step is over.
                        const step = root.body === "chart" ? RunController.chartStep : RunController.stepNumber
                        const count = RunController.stepCount
                        if (root.body === "chart")
                            return step > 0 ? qsTr("%1, step %2 of %3").arg(root.chartData.title).arg(step).arg(count) : root.chartData.title
                        return step > 0 ? qsTr("Step %1 of %2").arg(step).arg(count) : ""
                    }
                }
            }
            RowLayout {
                id: big
                visible: root.body === "chart"
                spacing: 6
                readonly property string full: root.live.valueText
                readonly property int cut: full.lastIndexOf(" ")
                SbText {
                    objectName: "liveValue"
                    text: big.cut > 0 ? big.full.slice(0, big.cut) : big.full
                    kind: "number"
                    font.pixelSize: Theme.liveNumberSize
                }
                SbText {
                    objectName: "liveUnit"
                    Layout.alignment: Qt.AlignBaseline
                    text: big.cut > 0 ? big.full.slice(big.cut + 1) : ""
                    kind: "muted"
                }
            }
        }

        // --- chart (never an empty one) ---
        Loader {
            objectName: "liveChartLoader"
            active: root.body === "chart"
            visible: active
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 180
            sourceComponent: LineChart {
                objectName: "liveChart"
                interactive: false
                activeFocusOnTab: false
                points: root.chartData.points ?? []
                logX: root.chartData.logX ?? false
                logY: root.chartData.logY ?? false
                xTicks: root.chartData.xTicks ?? []
                yTicks: root.chartData.yTicks ?? []
                yUnit: root.chartData.yUnit ?? ""
                markers: root.chartData.markers ?? []
                annotations: root.chartData.annotations ?? []
                color: Theme.testColor(RunController.currentTestColor)
                description: qsTr("%1: %2").arg(root.live.valueLabel).arg(root.live.valueText)
            }
        }
        // Values measured so far, under the chart.
        Flow {
            objectName: "levels"
            visible: root.body === "chart" && root.readings.length > 0
            Layout.fillWidth: true
            spacing: 24
            Repeater {
                model: root.body === "chart" ? root.readings : []
                delegate: Column {
                    id: level
                    required property var modelData
                    SbText { text: level.modelData.label; kind: "caption" }
                    SbText { text: level.modelData.valueText; kind: "cardTitle" }
                }
            }
        }

        // --- readings ---
        ColumnLayout {
            objectName: "readings"
            visible: root.body === "readings"
            Layout.fillWidth: true
            spacing: 0
            Repeater {
                model: root.body === "readings" ? root.readings : []
                delegate: ColumnLayout {
                    id: reading
                    required property var modelData
                    required property int index
                    readonly property int cut: modelData.valueText.lastIndexOf(" ")
                    objectName: "reading-" + modelData.key
                    Layout.fillWidth: true
                    spacing: 0
                    Accessible.role: Accessible.ListItem
                    Accessible.name: modelData.label + (modelData.technical.length > 0 ? " (" + modelData.technical + ")" : "") + ", " + modelData.valueText
                    Rectangle { visible: reading.index > 0; Layout.fillWidth: true; implicitHeight: 1; color: Theme.line }
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.minimumHeight: 36
                        spacing: 8
                        SbText {
                            Layout.fillWidth: true
                            text: reading.modelData.label
                            wrapMode: Text.WordWrap
                            Accessible.ignored: true
                        }
                        // The technical name, small, beside the plain one.
                        SbText {
                            objectName: "readingTechnical"
                            visible: text.length > 0
                            Layout.maximumWidth: 150
                            text: reading.modelData.technical
                            kind: "caption"
                            elide: Text.ElideRight
                            Accessible.ignored: true
                        }
                        SbText {
                            objectName: "readingValue"
                            text: reading.cut > 0 ? reading.modelData.valueText.slice(0, reading.cut) : reading.modelData.valueText
                            kind: "number"
                            font.pixelSize: 22
                            Accessible.ignored: true
                        }
                        SbText {
                            Layout.preferredWidth: 46
                            text: reading.cut > 0 ? reading.modelData.valueText.slice(reading.cut + 1) : ""
                            kind: "small"
                            Accessible.ignored: true
                        }
                    }
                }
            }
        }

        // --- nothing measured yet: the stage and the steps ---
        ColumnLayout {
            objectName: "stageSteps"
            visible: root.body === "text"
            Layout.fillWidth: true
            spacing: 10
            SbText {
                objectName: "liveStage"
                Layout.fillWidth: true
                text: RunController.stageText
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                kind: "cardTitle"
            }
            Repeater {
                model: root.body === "text" ? RunController.steps : []
                delegate: RowLayout {
                    id: stepRow
                    required property var modelData
                    readonly property string outcome: modelData.state
                    readonly property string word: {
                        switch (outcome) {
                        case "done": return qsTr("Done")
                        case "now": return qsTr("Running")
                        case "waiting": return qsTr("Waiting")
                        case "partial": return qsTr("Partial")
                        case "error": return qsTr("Error")
                        case "cancelled": return qsTr("Stopped")
                        case "timed_out": return qsTr("Timed out")
                        case "interrupted": return qsTr("Interrupted")
                        default: return qsTr("Skipped")
                        }
                    }
                    readonly property color tone: outcome === "error" || outcome === "timed_out" || outcome === "interrupted" ? Theme.bad
                                                  : outcome === "partial" || outcome === "cancelled" ? Theme.warn
                                                  : outcome === "waiting" || outcome === "skipped" ? Theme.muted : Theme.ink
                    // Done, running and waiting say it with the icon; the rest in words too.
                    readonly property bool spelled: outcome !== "done" && outcome !== "now" && outcome !== "waiting"
                    objectName: "step"
                    Layout.fillWidth: true
                    spacing: 10
                    Accessible.role: Accessible.ListItem
                    Accessible.name: modelData.name + (modelData.technical.length > 0 ? " (" + modelData.technical + ")" : "") + ", " + word
                    Icon {
                        objectName: "stepIcon"
                        Layout.preferredWidth: 12
                        Layout.preferredHeight: 12
                        strokeWidth: 1.8
                        color: stepRow.outcome === "waiting" ? Theme.na : stepRow.tone
                        path: {
                            switch (stepRow.outcome) {
                            case "done": return "M3 8.5 L6.5 12 L13 4.5"
                            case "now": return "M5.5 3.5 L12 8 L5.5 12.5 Z"
                            case "partial":
                            case "interrupted": return "M8 2 L14.5 13.5 L1.5 13.5 Z M8 6.5 L8 9.5 M8 11.5 L8 11.6"
                            case "error": return "M1.5 8 A6.5 6.5 0 1 0 14.5 8 A6.5 6.5 0 1 0 1.5 8 Z M5.7 5.7 L10.3 10.3 M10.3 5.7 L5.7 10.3"
                            case "cancelled": return "M4 4 L12 4 L12 12 L4 12 Z"
                            case "timed_out": return "M4 2.5 L12 2.5 M4 13.5 L12 13.5 M5 2.5 L5 4.5 L11 11.5 L11 13.5 M11 2.5 L11 4.5 L5 11.5 L5 13.5"
                            case "skipped": return "M3.5 8 L12.5 8"
                            default: return "M2 8 A6 6 0 1 0 14 8 A6 6 0 1 0 2 8 Z"
                            }
                        }
                    }
                    SbText {
                        objectName: "stepName"
                        Layout.fillWidth: true
                        text: stepRow.modelData.name
                        wrapMode: Text.WordWrap
                        font.weight: stepRow.modelData.state === "now" ? Font.DemiBold : Font.Normal
                        color: stepRow.outcome === "waiting" || stepRow.outcome === "skipped" ? Theme.muted : Theme.ink
                        Accessible.ignored: true
                    }
                    SbText {
                        objectName: "stepTechnical"
                        visible: text.length > 0
                        Layout.maximumWidth: 140
                        text: stepRow.modelData.technical
                        kind: "caption"
                        elide: Text.ElideRight
                        Accessible.ignored: true
                    }
                    SbText {
                        objectName: "stepWord"
                        visible: stepRow.spelled
                        text: stepRow.word
                        kind: "caption"
                        font.weight: Font.DemiBold
                        color: stepRow.tone
                        Accessible.ignored: true
                    }
                }
            }
        }
        Item { Layout.fillHeight: true; visible: root.body !== "chart" }
    }
}
