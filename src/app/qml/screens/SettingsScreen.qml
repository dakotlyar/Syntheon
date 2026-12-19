// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import Syntheon

// Theme, licenses (D11), data location (move or open an existing
// history, D7) and Clear history. Changes apply right away.
ScreenFrame {
    id: root

    titleKind: "hero"
    title: qsTr("Settings")
    subtitle: qsTr("Changes apply right away")
    // The version, where it can be read at a glance (it is on System too).
    actions: [
        SbText { objectName: "settingsVersion"; text: qsTr("Syntheon %1").arg(AppController.version); kind: "small" }
    ]

    property string pendingFolder     // a folder that already holds a history (D7)
    property string message           // result of the last location change
    property bool messageIsError: false
    property bool confirmingClear: false
    property string addressError

    function showMessage(text, error) {
        message = text
        messageIsError = error
    }

    // Called with the folder the user picked.
    function folderChosen(path) {
        pendingFolder = ""
        const kind = StorageController.inspectFolder(path)
        if (kind === "database") {
            pendingFolder = path
        } else if (kind === "empty") {
            const result = StorageController.moveHistoryTo(path)
            if (result === "")
                showMessage(qsTr("The history was moved."), false)
            else if (result.indexOf("warning:") === 0)
                showMessage(qsTr("The history was moved. %1").arg(result.substring(8)), false)
            else
                showMessage(result, true)
        } else {
            showMessage(qsTr("That folder can't be used: it doesn't exist or isn't writable."), true)
        }
    }

    LicensesDialog { id: licensesDialog; objectName: "licensesDialog" }

    // The NPU rows read what is on disk when the page opens.
    onVisibleChanged: if (visible) { NpuPack.refresh(); NpuSetup.refresh() }
    Component.onCompleted: { NpuPack.refresh(); NpuSetup.refresh() }

    // "Remove" on the NPU rows asks first (it takes a download to bring the runtime or the models back).
    NpuRemoveDialog { id: removeConfirm; objectName: "npuRemoveConfirm"; parent: Overlay.overlay ? Overlay.overlay : root }

    // Locked while a test runs or the models download (the files are in use).
    Notice {
        objectName: "npuLockedNotice"
        visible: (NpuPack.available || NpuSetup.available) && NpuPack.locked
        Layout.fillWidth: true
        tone: ""
        title: NpuPack.lockedReason
        text: qsTr("The NPU settings are locked until it finishes.")
    }

    FolderDialog {
        id: picker
        title: qsTr("Choose where to keep your history")
        onAccepted: root.folderChosen(StorageController.urlToPath(selectedFolder))
    }

    Box {
        Layout.fillWidth: true
        implicitHeight: settingsColumn.implicitHeight

        ColumnLayout {
            id: settingsColumn
            anchors.left: parent.left
            anchors.right: parent.right
            spacing: 0

            // --- Theme ---
            SettingsRow {
                narrow: root.width < 640
                label: qsTr("Theme")
                hint: qsTr("System follows your OS setting")
                Segmented {
                    objectName: "themeSegmented"
                    accessibleName: qsTr("Theme")
                    items: [{ value: "system", label: qsTr("System") }, { value: "light", label: qsTr("Light") },
                            { value: "dark", label: qsTr("Dark") }]
                    current: Settings.theme
                    onActivated: value => Settings.theme = value
                }
            }

            // --- Where the runs are kept ---
            SettingsRow {
                narrow: root.width < 640
                label: qsTr("Data location")
                hint: qsTr("Where your history is kept on this PC")

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: 34
                    radius: Theme.radiusInner
                    color: Theme.sunk
                    border.color: Theme.line
                    SbText {
                        objectName: "dataPath"
                        anchors.fill: parent
                        anchors.leftMargin: 9
                        anchors.rightMargin: 9
                        verticalAlignment: Text.AlignVCenter
                        text: StorageController.dbPath
                        kind: "data"
                        font.pixelSize: 13
                        elide: Text.ElideMiddle
                    }
                }
                SbButton {
                    objectName: "changeLocation"
                    text: qsTr("Change…")
                    enabled: !StorageController.locked
                    onClicked: picker.open()
                }
            }
            SbText {
                visible: StorageController.locked
                text: StorageController.lockedReason
                kind: "small"
                color: Theme.warn
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }
            SbText {
                objectName: "historyHint"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                kind: "small"
                text: (StorageController.runCount === 1 ? qsTr("1 saved run")
                       : qsTr("%1 saved runs").arg(StorageController.runCount))
                      + " · " + StorageController.sizeText + qsTr(" · kept until you clear them")
            }

            // D7: the folder already has a history.
            Rectangle {
                objectName: "openExistingBox"
                visible: root.pendingFolder.length > 0
                Layout.fillWidth: true
                implicitHeight: openCol.implicitHeight + 20
                radius: Theme.radiusInner
                color: "transparent"
                border.color: Theme.accent
                ColumnLayout {
                    id: openCol
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 8
                    SbText {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        text: qsTr("That folder already has a Syntheon history. Open it? Your current history "
                                   + "stays where it is, and the two are never merged.")
                    }
                    RowLayout {
                        spacing: 6
                        SbButton {
                            objectName: "openExisting"
                            text: qsTr("Open it")
                            primary: true
                            onClicked: {
                                const result = StorageController.openHistoryIn(root.pendingFolder)
                                root.pendingFolder = ""
                                root.showMessage(result === "" ? qsTr("Switched to that history.") : result, result !== "")
                            }
                        }
                        SbButton { text: qsTr("Cancel"); onClicked: root.pendingFolder = "" }
                    }
                }
            }
            SbText {
                objectName: "locationMessage"
                visible: root.message.length > 0
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                kind: "small"
                color: root.messageIsError ? Theme.bad : Theme.good
                text: root.message
            }

            RowLayout {
                spacing: 8
                SbButton {
                    objectName: "clearHistory"
                    text: qsTr("Clear history…")
                    danger: true
                    enabled: !StorageController.locked && StorageController.runCount > 0
                    onClicked: root.confirmingClear = true
                }
            }
            Rectangle {
                objectName: "clearConfirm"
                visible: root.confirmingClear
                Layout.fillWidth: true
                implicitHeight: clearCol.implicitHeight + 20
                radius: Theme.radiusInner
                color: "transparent"
                border.color: Theme.bad
                ColumnLayout {
                    id: clearCol
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 8
                    SbText {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        text: (StorageController.runCount === 1 ? qsTr("Delete the saved run from this machine?")
                               : qsTr("Delete all %1 saved runs from this machine?").arg(StorageController.runCount))
                              + " " + qsTr("This can't be undone.")
                    }
                    RowLayout {
                        spacing: 6
                        SbButton {
                            objectName: "clearYes"
                            text: StorageController.runCount === 1 ? qsTr("Delete 1 run")
                                  : qsTr("Delete %1 runs").arg(StorageController.runCount)
                            danger: true
                            onClicked: {
                                const result = StorageController.clearHistory()
                                root.confirmingClear = false
                                root.showMessage(result === "" ? qsTr("History cleared.") : result, result !== "")
                            }
                        }
                        SbButton { text: qsTr("Cancel"); onClicked: root.confirmingClear = false }
                    }
                }
            }
            }

            // --- the NPU's runtime, its models, and where the models come from ---
            SettingsRow {
                objectName: "npuRuntimeRow"
                visible: NpuSetup.available
                narrow: root.width < 640
                label: qsTr("NPU runtime")
                hint: qsTr("What runs the NPU test on this PC")
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    SbText { objectName: "npuRuntimeName"; text: NpuSetup.runtimeName }
                    SbText {
                        objectName: "npuRuntimeState"
                        text: NpuSetup.runtimeStateText
                        color: NpuSetup.runtimeState === "ready" ? Theme.good
                               : NpuSetup.runtimeState === "missing" || NpuSetup.runtimeState === "other" ? Theme.muted : Theme.warn
                        kind: "caption"
                        font.weight: Font.DemiBold
                    }
                    SbText { objectName: "npuRuntimeInfo"; text: NpuSetup.runtimeInfo; kind: "caption"; font.features: Theme.tabularFigures; elide: Text.ElideRight; Layout.fillWidth: true }
                }
                // "unsafe": the whole reason, with the folder named, and what to do about it.
                SbText {
                    objectName: "npuRuntimeProblem"
                    textFormat: Text.PlainText
                    visible: text.length > 0
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    kind: "small"
                    color: Theme.warn
                    text: NpuSetup.runtimeProblem
                }
                RowLayout {
                    spacing: 8
                    SbButton {
                        objectName: "npuRuntimeInstall"
                        text: NpuSetup.installLabel
                        enabled: NpuSetup.canInstall
                        onClicked: NpuSetup.runtimeState === "ready" || NpuSetup.runtimeState === "damaged" ? NpuSetup.reinstall() : NpuSetup.begin()
                    }
                    SbButton {
                        objectName: "npuRuntimeRemove"
                        visible: NpuSetup.runtimeState !== "unsafe"   // Syntheon doesn't delete a folder it can't trust: the person does
                        text: qsTr("Remove")
                        danger: true
                        enabled: NpuSetup.canRemove
                        onClicked: removeConfirm.ask("runtime")
                    }
                }
            }
            SettingsRow {
                objectName: "npuModelsRow"
                visible: NpuPack.available
                narrow: root.width < 640
                label: qsTr("NPU models")
                hint: qsTr("Downloaded once, the first time you run the NPU test")
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    SbText { objectName: "npuModelsName"; text: NpuPack.modelsName }
                    SbText {
                        objectName: "npuModelsState"
                        text: NpuPack.modelsState === "ready" ? qsTr("Ready") : NpuPack.modelsState === "checking" ? qsTr("Checking…") : qsTr("Not downloaded")
                        color: NpuPack.modelsState === "ready" ? Theme.good : Theme.muted
                        kind: "caption"
                        font.weight: Font.DemiBold
                    }
                    SbText { objectName: "npuModelsInfo"; text: NpuPack.modelsInfo; kind: "caption"; font.features: Theme.tabularFigures }
                }
                RowLayout {
                    spacing: 8
                    SbButton {
                        objectName: "npuCheckFiles"
                        text: qsTr("Check files")
                        enabled: !NpuPack.locked && NpuPack.modelsState === "ready"
                        onClicked: NpuPack.checkFiles()
                    }
                    SbButton {
                        objectName: "npuRemoveModels"
                        text: qsTr("Remove")
                        danger: true
                        enabled: !NpuPack.locked && NpuPack.canRemove
                        onClicked: removeConfirm.ask("models")
                    }
                }
                SbText {
                    objectName: "npuModelsMessage"
                    textFormat: Text.PlainText
                    visible: text.length > 0
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    kind: "small"
                    text: NpuPack.modelsMessage
                }
            }
            SettingsRow {
                objectName: "npuAddressRow"
                visible: NpuPack.available
                narrow: root.width < 640
                label: qsTr("Download address")
                hint: qsTr("Where the models come from")
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    SbField {
                        id: addressField
                        objectName: "npuAddress"
                        Layout.fillWidth: true
                        enabled: !NpuPack.locked
                        opacity: enabled ? 1 : 0.5
                        text: NpuPack.address
                        placeholderText: NpuPack.addressShown
                        Accessible.name: qsTr("Download address")
                        onEditingFinished: root.addressError = NpuPack.setAddress(text)
                        Connections {
                            target: NpuPack
                            function onAddressChanged() { addressField.text = NpuPack.address }
                        }
                    }
                    SbButton {
                        objectName: "npuAddressReset"
                        text: qsTr("Reset")
                        enabled: !NpuPack.locked && NpuPack.address.length > 0
                        onClicked: { root.addressError = ""; NpuPack.resetAddress() }
                    }
                }
                SbText {
                    objectName: "npuAddressError"
                    textFormat: Text.PlainText   // it can quote what was typed
                    visible: root.addressError.length > 0
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    kind: "small"
                    color: Theme.bad
                    text: root.addressError
                }
                SbText {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    kind: "small"
                    text: qsTr("Empty means Syntheon on GitHub. Use another address if you keep your own copy, for example on a network without internet.")
                }
            }

            // --- Licenses (D11) ---
            SettingsRow {
                last: true
                narrow: root.width < 640
                label: qsTr("Licenses")
                hint: qsTr("The open-source software Syntheon includes")
                SbButton {
                    objectName: "viewLicenses"
                    text: qsTr("View licenses…")
                    onClicked: licensesDialog.open()
                }
            }
        }
    }
}
