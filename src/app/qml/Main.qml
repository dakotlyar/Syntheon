// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

ApplicationWindow {
    id: window

    width: 1100
    height: 720
    minimumWidth: 760
    minimumHeight: 560
    visible: true
    title: qsTr("Syntheon")
    color: Theme.win

    // The theme is set only in Settings; "system" follows the OS live.
    Binding { target: Theme; property: "mode"; value: Settings.theme }

    // D18: native OS title bar, with the app's own top bar inside the window.
    AppShell {
        anchors.fill: parent
        section: AppController.section
        powerText: AppController.powerText
        testBusy: RunController.running || RunController.needsRestart
        onNavigate: id => AppController.section = id

        notices: [
            Notice {
                objectName: "emulationBanner"
                visible: text.length > 0
                Layout.fillWidth: true
                text: AppController.emulationText
            },
            // Quiet notices: a socket that couldn't be made, recovery that takes a while.
            Notice {
                objectName: "instanceBanner"
                visible: text.length > 0
                Layout.fillWidth: true
                text: Startup.instanceWarning
            },
            Notice {
                objectName: "recoveryBanner"
                visible: Startup.recoverySlow
                Layout.fillWidth: true
                tone: ""
                text: qsTr("Checking earlier runs…")
            }
        ]

        RunScreen {}
        ProgressScreen {}
        ResultsScreen {}
        HistoryScreen {}
        CompareScreen {}
        SystemInfoScreen {}
        SettingsScreen {}
    }

    // Launch gates, in order: the history must open, then administrator
    // access. Both block; neither has a limited mode.
    StorageProblemDialog {
        visible: StorageController.startupKind !== "none" && StorageController.startupKind !== "inuse"
        newerVersion: StorageController.startupKind === "newer"
        message: StorageController.startupMessage
        onUseDefault: error = StorageController.useDefaultLocation()
        onChooseFolder: path => error = StorageController.openHistoryIn(path)
        onQuitClicked: AppController.quit()
    }
    InUseDialog {
        visible: StorageController.startupKind === "inuse"
        onTakeOver: error = StorageController.takeOver()
        onQuitClicked: AppController.quitFailed(qsTr("Syntheon is already running with this history."))
    }
    AuthDialog {
        visible: StorageController.startupKind === "none" && AppController.authStateName !== "ready"
        authorising: AppController.authStateName === "authorising"
        message: AppController.authMessage
        onRetryClicked: AppController.retryAuth()
        onQuitClicked: AppController.quit()
    }
    // After the gates: the one-time recovery notice, then the first-run dialog.
    RecoveryNoticeDialog {
        visible: StorageController.startupKind === "none" && AppController.authStateName === "ready"
                 && Startup.recoveryPending
        message: Startup.recoveryNotice
        onDismissed: Startup.dismissRecoveryNotice()
    }
    // The NPU models: asked on Start, and what went wrong if the download failed (from any screen).
    NpuAskDialog {}
    NpuFailedDialog {}
    // Setting up the NPU's runtime, and what Linux needs first (Phase 4d §4).
    NpuSetupDialog {}
    NpuHostDialog {}
    FirstRunDialog {
        visible: StorageController.startupKind === "none" && AppController.authStateName === "ready"
                 && !Startup.recoveryPending && Startup.firstRunNeeded
        onFinished: Startup.finishFirstRun()
    }
}
