// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import Syntheon

// The run summary: the overall dial, one score row per test, the run's status
// (Stopped / Interrupted / Recovered, with a "partial" marker on the overall,
// N2), "View log" (D16). A row opens that test's Detail page, which lives under
// Results (the top bar keeps Results highlighted).
Item {
    id: root

    readonly property bool showingDetail: Results.detailOpen

    function openDetail(testId) { Results.showDetail(testId) }

    // Showing the page follows this session's run, unless a run was opened on
    // purpose from History (pinned); a new run un-pins.
    onVisibleChanged: if (visible && AppController.section === "results" && !showingDetail && RunController.hasRun
                          && !Results.pinned && (!Results.valid || Results.uuid !== RunController.runUuid))
        Results.openCurrent()

    StackLayout {
        anchors.fill: parent
        currentIndex: root.showingDetail ? 1 : 0

        ScreenFrame {
            id: summary
            // The CPU's name from the run's own snapshot, and when, how long and on what power.
            titleKind: Results.valid ? "hero" : "title"
            title: Results.heading
            subtitle: Results.meta

            actions: [
                Pill {
                    objectName: "statusBadge"
                    visible: Results.statusLabel.length > 0
                    text: Results.statusLabel
                    tone: Results.statusKey === "recovered" ? "good" : "warn"
                },
                SbButton {
                    objectName: "exportJson"
                    visible: Results.valid && !Results.live
                    text: qsTr("Export JSON…")
                    onClicked: {
                        exportNote.text = ""
                        exportDialog.open()
                    }
                },
                SbButton {
                    objectName: "viewLog"
                    visible: Results.valid
                    text: qsTr("View log")
                    onClicked: logDialog.openLog()
                }
            ]

            // Nothing yet: an empty ring, and the way to the Test page.
            Item {
                objectName: "emptyState"
                visible: !Results.valid
                Layout.fillWidth: true
                Layout.topMargin: 40
                implicitHeight: emptyColumn.implicitHeight
            ColumnLayout {
                id: emptyColumn
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 10
                ScoreRing {
                    Layout.alignment: Qt.AlignHCenter
                    Layout.preferredWidth: 240
                    ring: ({ kind: "nothing", arcs: [], center: "—", count: "", text: qsTr("No results yet") })
                    overline: ""
                }
                SbText { Layout.alignment: Qt.AlignHCenter; text: qsTr("No results yet"); kind: "hero" }
                SbText {
                    Layout.alignment: Qt.AlignHCenter
                    text: qsTr("Run a few tests and your score will show here. Every run is saved in History.")
                    kind: "small"
                }
                SbButton {
                    Layout.alignment: Qt.AlignHCenter
                    primary: true
                    large: true
                    text: qsTr("Go to Test")
                    onClicked: AppController.section = "run"
                }
            }
            }

            // The busy-PC line (design §11): the PC was busy when the run started, or when a later test did.
            // It never says the PC was quiet; a run with nothing to say shows no line.
            Notice {
                objectName: "busyNote"
                visible: Results.valid && text.length > 0
                Layout.fillWidth: true
                tone: "warn"
                title: Results.valid && Results.busyNote.title ? Results.busyNote.title : ""
                text: Results.valid && Results.busyNote.text ? Results.busyNote.text : ""
            }

            SbText {
                objectName: "exportNote"
                id: exportNote
                visible: text.length > 0
                Layout.fillWidth: true
                kind: "small"
                wrapMode: Text.WordWrap
                property bool failed: false
                color: failed ? Theme.bad : Theme.muted
            }

            GridLayout {
                visible: Results.valid
                Layout.fillWidth: true
                columns: summary.width < 860 ? 1 : 2
                columnSpacing: 16
                rowSpacing: 16

                // --- the ring ---
                Box {
                    objectName: "overallBox"
                    Layout.preferredWidth: Math.max(300, Math.min(420, Math.round(summary.width * 0.36)))
                    Layout.alignment: Qt.AlignTop
                    Layout.fillWidth: summary.width < 860
                    implicitHeight: overallCol.implicitHeight + 48

                    ColumnLayout {
                        id: overallCol
                        anchors.fill: parent
                        anchors.margins: 24
                        spacing: 8
                        ScoreRing {
                            id: ring
                            objectName: "scoreRing"
                            Layout.alignment: Qt.AlignHCenter
                            Layout.preferredWidth: Math.min(320, overallCol.width)
                            ring: Results.ring
                        }
                        // The score as text (the ring's centre is decoration to a screen reader).
                        SbText {
                            objectName: "overallScore"
                            visible: false
                            text: Results.overallText
                        }
                        RowLayout {
                            Layout.alignment: Qt.AlignHCenter
                            spacing: 6
                            Pill {
                                objectName: "partialMarker"
                                visible: Results.overallPartial
                                text: qsTr("Partial")
                                tone: "warn"
                            }
                        }
                        SbText {
                            objectName: "overallNote"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            text: Results.overallPartial ? Results.overallNote : (Results.ring.caption !== undefined ? Results.ring.caption : "")
                            kind: "small"
                            wrapMode: Text.WordWrap
                        }
                        SbButton {
                            objectName: "compareWithAnother"
                            Layout.alignment: Qt.AlignHCenter
                            Layout.topMargin: 8
                            visible: !Results.live
                            text: qsTr("Compare with another run")
                            // Only opens History with this run ticked: the other one is the user's pick.
                            onClicked: {
                                History.clearChecked()
                                History.toggleChecked(Results.uuid)
                                AppController.section = "history"
                            }
                        }
                    }
                }

                // --- one row per test ---
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    spacing: 12
                    Repeater {
                        model: Results.rows
                        delegate: ResultRow {
                            Layout.fillWidth: true
                            onOpened: root.openDetail(modelData.testId)
                        }
                    }
                }
            }
        }

        DetailScreen {
            onBack: Results.closeDetail()
        }
    }

    Connections {
        target: Results
        function onRunChanged() { exportNote.text = "" }
    }

    FileDialog {
        id: exportDialog
        objectName: "exportDialog"
        title: qsTr("Export JSON")
        fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("JSON files (*.json)")]
        defaultSuffix: "json"
        onAccepted: {
            const r = Results.exportJson(selectedFile)
            exportNote.failed = !r.ok
            exportNote.text = r.text
        }
    }

    LogDialog { id: logDialog; objectName: "logDialog" }
}
