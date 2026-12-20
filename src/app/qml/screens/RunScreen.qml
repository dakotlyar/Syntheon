// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// The Test page: this PC's name, a card for each test (pick one, several or
// all), the last run, and the run bar pinned under the page. The options of
// the picked tests open in a sheet from the run bar. The Battery-runs-alone
// rule lives in C++ (SelectionModel); Start goes through the busy-PC check.
ScreenFrame {
    id: root

    // 4 cards across; 3 and shorter cards at the smallest window.
    readonly property bool compact: width < 880

    // The busy-PC check reads the machine once a second while this page is showing and no run is on.
    readonly property bool watching: visible && !RunController.running && !RunController.needsRestart
    onWatchingChanged: RunController.setBusyWatching(watching)
    Component.onCompleted: { RunController.setBusyWatching(watching); NpuSetup.refresh() }
    // What is installed is read again whenever this page comes up and once the hardware is known.
    onVisibleChanged: if (visible) NpuSetup.refresh()
    Connections {
        target: AppController
        function onSystemInfoReadyChanged() { NpuSetup.refresh() }
    }

    titleKind: "hero"
    title: AppController.machineTitle.length > 0 ? AppController.machineTitle : qsTr("Test")
    subtitle: AppController.machineSubtitle

    actions: [
        SbButton {
            objectName: "selectAll"
            text: qsTr("Select all")
            onClicked: RunController.selectAll()
        },
        SbButton {
            objectName: "clearSelection"
            text: qsTr("Clear")
            onClicked: RunController.clearSelection()
        }
    ]

    // The NPU's runtime isn't installed (or the OS needs something first): set it up here. "Not now" hides this
    // until the next launch; the card keeps saying "Set up first". While the setup runs in the background it
    // carries the progress, and its button brings the steps back.
    Notice {
        objectName: "npuSetupNotice"
        Layout.fillWidth: true
        visible: NpuSetup.noticeShown
        tone: NpuSetup.phase === "running" ? "info" : "warn"
        title: NpuSetup.noticeTitle
        text: NpuSetup.noticeText
        primaryText: NpuSetup.noticePrimary
        secondaryText: NpuSetup.noticeSecondary
        onPrimaryClicked: {
            if (NpuSetup.phase === "running")
                NpuSetup.showProgress()
            else if (NpuSetup.runtimeState === "driver" || NpuSetup.runtimeState === "access" || NpuSetup.runtimeState === "memlock" || NpuSetup.runtimeState === "syslib")
                NpuSetup.showHostHelp()
            else
                NpuSetup.begin()
        }
        onSecondaryClicked: NpuSetup.notNow()
    }

    GridLayout {
        objectName: "cardGrid"
        Layout.fillWidth: true
        columns: root.compact ? 3 : 4
        columnSpacing: 14
        rowSpacing: 14
        uniformCellWidths: true

        Repeater {
            model: RunController.catalog
            delegate: TestCard {
                Layout.fillWidth: true
                Layout.fillHeight: true
                compact: root.compact
            }
        }
        LastRunCard {
            Layout.fillWidth: true
            Layout.fillHeight: true
            compact: root.compact
        }
    }

    // --- the run bar, pinned under the page ---
    footer: RunBar {
        id: runBar
        Layout.fillWidth: true
        compact: root.compact
        reasonsMaxHeight: root.height < 640 ? 48 : 92  // two lines, or four, whole
        onOptionsRequested: sheet.openFrom(runBar.optionsButton)
    }

    OptionsSheet { id: sheet }
    BusyDialog {}
}
