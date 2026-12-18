// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// The running screen (inside Test): time left, a bar per test, the live card
// or the log, this run's queue, Stop. After the run it stays as a summary
// until the next one. During a run it changes once a second and never
// animates, so it can't get in the way of a measurement.
ScreenFrame {
    id: root

    property bool logOpen: false
    readonly property bool running: RunController.running
    // The NPU models are downloading before the tests start (Phase 4d §8.1): "Getting ready".
    readonly property bool preparing: NpuPack.phase === "downloading"
    readonly property bool held: RunController.interfaceHeld
    // The held card takes the left side over the log: the log can't change then.
    readonly property bool showLog: logOpen && !held && RunController.hasRun && !preparing
    readonly property bool wide: width >= 900
    readonly property real cardHeight: Math.max(320, Math.min(440, viewportHeight - 116))

    titleKind: RunController.hasRun || preparing ? "hero" : "title"
    title: {
        if (preparing)
            return qsTr("Getting ready")
        if (!RunController.hasRun)
            return qsTr("Progress")
        if (running)
            return RunController.timeLeftText
        if (RunController.runStatus === "stopped")
            return qsTr("Stopped")
        if (RunController.runStatus === "interrupted")
            return qsTr("Interrupted")
        return RunController.testsDone === RunController.testCount ? qsTr("All done") : qsTr("Finished")
    }
    subtitle: {
        if (preparing)
            return RunController.selectedCount === 1 ? qsTr("1 test · it starts after the download")
                                                     : qsTr("%1 tests · they start after the download").arg(RunController.selectedCount)
        if (!RunController.hasRun)
            return qsTr("Nothing is running.")
        const count = RunController.testCount
        if (running) {
            const keep = qsTr("leave the PC alone for the best score")
            return RunController.testNumber > 0
                    ? qsTr("Test %1 of %2 · %3").arg(RunController.testNumber).arg(count).arg(keep) : keep
        }
        const done = RunController.testsDone
        if (RunController.runStatus === "completed" && done === count)
            return count === 1 ? qsTr("1 test in %1").arg(RunController.runTimeText)
                               : qsTr("%1 tests in %2").arg(count).arg(RunController.runTimeText)
        if (done === 0)
            return qsTr("No test finished")
        return qsTr("%1 of %2 tests finished · their results are saved").arg(done).arg(count)
    }

    actions: [
        SbButton {
            objectName: "toggleLog"
            visible: RunController.hasRun && !root.preparing
            enabled: !root.held
            text: root.showLog ? qsTr("Hide log") : qsTr("Show log")
            onClicked: root.logOpen = !root.logOpen
        },
        SbButton {
            objectName: "backToTests"
            visible: RunController.hasRun && !root.preparing && !root.running && !RunController.needsRestart
            text: qsTr("Back to tests")
            onClicked: AppController.section = "run"
        },
        SbButton {
            objectName: "viewResults"
            visible: RunController.hasRun && !root.preparing
            primary: !root.running
            text: root.running ? qsTr("View results so far") : qsTr("See results")
            onClicked: { Results.openCurrent(); AppController.section = "results" }
        },
        SbButton {
            objectName: "cancelDownload"
            visible: root.preparing
            text: qsTr("Cancel download")
            danger: true
            onClicked: NpuPack.cancelDownload()
        },
        SbButton {
            objectName: "stopRun"
            visible: root.running
            text: RunController.stopping ? qsTr("Stopping…") : qsTr("Stop run")
            danger: true
            enabled: !RunController.stopping
            onClicked: RunController.stop()
        }
    ]

    // A hung test can't be killed (R7): say so plainly.
    Notice {
        objectName: "restartBanner"
        visible: text.length > 0
        Layout.fillWidth: true
        tone: "bad"
        text: RunController.needsRestart
              ? qsTr("A test stopped responding, so the run was saved as interrupted. Restart Syntheon to run tests again.")
              : ""
    }

    // The ring of the run that just ended: Results holds it (a run finishing opens it there).
    readonly property bool ringReady: !running && RunController.hasRun && Results.valid && Results.uuid === RunController.runUuid
    Connections {
        target: RunController
        function onRunFinished() { Results.openCurrent() }
    }

    // Dev hook SYNTHEON_GPU_MINIMIZE_MAIN=1: minimize the main window while held.
    Connections {
        target: RunController
        function onRunStarted() { root.logOpen = false }
        function onInterfaceHeldChanged() {
            if (!RunController.minimizeOnHold())
                return
            const w = root.Window.window
            if (!w)
                return
            if (RunController.interfaceHeld)
                w.showMinimized()
            else
                w.showNormal()
        }
    }

    // Nothing has run yet.
    Box {
        objectName: "emptyState"
        visible: !RunController.hasRun && !root.preparing
        Layout.fillWidth: true
        implicitHeight: emptyColumn.implicitHeight + 36
        ColumnLayout {
            id: emptyColumn
            anchors.fill: parent
            anchors.margins: 18
            spacing: 10
            SbText { text: qsTr("No run in progress"); font.weight: Font.DemiBold }
            SbText {
                objectName: "emptyText"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Pick tests on the Test page and start them. Progress, a live log and the Stop button appear here.")
                kind: "small"
            }
            SbButton {
                objectName: "goToTest"
                text: qsTr("Go to the Test page")
                onClicked: AppController.section = "run"
            }
        }
    }

    RunSegments {
        objectName: "segments"
        visible: RunController.hasRun && !root.preparing
        Layout.fillWidth: true
    }

    GridLayout {
        visible: RunController.hasRun || root.preparing
        Layout.fillWidth: true
        columns: root.wide ? 2 : 1
        columnSpacing: 16
        rowSpacing: 16

        Loader {
            id: liveLoader
            objectName: "liveLoader"
            active: (root.running && !root.showLog) || root.preparing
            visible: active
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignTop
            Layout.preferredHeight: Math.max(root.cardHeight, item ? (item as Item).implicitHeight : 0)
            sourceComponent: root.preparing ? downloadCard : liveCard
        }
        // After the run: the ring of what was measured, beside the list of tests.
        Box {
            objectName: "finishedRing"
            visible: root.ringReady && !root.showLog && !root.preparing
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignTop
            Layout.preferredHeight: root.cardHeight
            ScoreRing {
                anchors.centerIn: parent
                width: Math.min(parent.width - 48, parent.height - 40, 340)
                ring: Results.ring
            }
        }
        Loader {
            objectName: "logLoader"
            active: root.showLog
            visible: active
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignTop
            Layout.preferredHeight: root.cardHeight
            sourceComponent: RunLog {}
        }
        RunQueue {
            objectName: "queueBox"
            model: root.preparing ? RunController.prepQueue : RunController.queue
            readonly property bool beside: root.wide && (root.running || root.showLog || root.preparing)
            Layout.fillWidth: !beside
            Layout.preferredWidth: beside ? Math.round(Math.max(300, Math.min(472, (root.width - 48) * 0.38))) : -1
            Layout.alignment: Qt.AlignTop
            Layout.preferredHeight: beside ? Math.max(root.cardHeight, implicitHeight, liveLoader.height) : implicitHeight
        }
    }

    Component { id: liveCard; LiveCard { objectName: "liveCard" } }
    Component { id: downloadCard; DownloadCard { objectName: "downloadCard" } }

    // The test's own stage text.
    Rectangle {
        objectName: "nowLine"
        visible: root.running && !root.held && RunController.stageText.length > 0
        Layout.fillWidth: true
        implicitHeight: nowRow.implicitHeight + 24
        radius: 14
        color: Theme.sunk
        border.color: Theme.line
        RowLayout {
            id: nowRow
            x: 18
            y: 12
            width: parent.width - 36
            spacing: 12
            SbText { text: qsTr("Now"); kind: "small"; font.weight: Font.DemiBold; Layout.alignment: Qt.AlignTop }
            SbText {
                objectName: "nowText"
                Layout.fillWidth: true
                text: RunController.stageText
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                kind: "small"
                color: Theme.ink
            }
        }
    }
}
