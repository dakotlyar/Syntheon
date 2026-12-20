// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// Shown once, after the storage and administrator gates: what Syntheon found
// (one line per test, from its probe) and where your history is kept.
SbDialog {
    id: dialog

    signal finished()

    width: Math.min(parent ? parent.width - 48 : 780, 780)

    Component.onCompleted: NpuSetup.refresh()
    title: qsTr("Welcome to Syntheon")
    subtitle: qsTr("Find out how fast your PC really is.")

    // Two columns: what Syntheon found on this PC, and (until the NPU setup arrives in 4d) where the runs are kept.
    contentItem: GridLayout {
        columns: dialog.width < 640 ? 1 : 2
        columnSpacing: 28
        rowSpacing: 16

        ColumnLayout {
            objectName: "hardwareCheck"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            Layout.alignment: Qt.AlignTop
            spacing: 10
            SbText { text: qsTr("This PC"); kind: "small" }
            SbText {
                visible: !Startup.hardwareReady
                text: qsTr("Checking your hardware…")
                kind: "muted"
            }
            Repeater {
                model: Startup.hardwareCheck
                delegate: RowLayout {
                    id: check
                    required property var modelData
                    objectName: "check-" + check.modelData.id
                    Layout.fillWidth: true
                    spacing: 12
                    TestTile {
                        testId: check.modelData.id
                        colorToken: check.modelData.colorToken
                        size: 34
                        dim: check.modelData.state === "na" || check.modelData.comingLater
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        spacing: 0
                        SbText { text: check.modelData.name; font.weight: Font.DemiBold }
                        SbText {
                            id: detail
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            kind: "small"
                            text: check.modelData.detail.length > 0 ? check.modelData.detail : (check.modelData.state === "na" ? qsTr("Not available") : "")
                            visible: text.length > 0
                        }
                    }
                    SbText {
                        // A placeholder says so, as on the Test page, whatever its (made-up) probe said.
                        text: check.modelData.comingLater ? qsTr("Coming later")
                              : check.modelData.word
                        kind: "small"
                        font.weight: Font.DemiBold
                        color: check.modelData.comingLater || check.modelData.state === "na" ? Theme.muted : check.modelData.state === "partial" ? Theme.warn : Theme.good
                    }
                }
            }
        }

        // This column is a slot: the NPU setup takes it over when the NPU's runtime isn't installed.
        Rectangle {
            objectName: "npuCard"
            visible: NpuSetup.needsSetup
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            Layout.alignment: Qt.AlignTop
            implicitHeight: npuCol.implicitHeight + 40
            radius: Theme.radiusCard
            color: Theme.sunk
            border.color: Theme.line
            ColumnLayout {
                id: npuCol
                anchors.fill: parent
                anchors.margins: 20
                spacing: 10
                SbText { objectName: "npuCardTitle"; text: qsTr("Set up your NPU"); kind: "cardTitle" }
                SbText {
                    objectName: "npuCardText"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    kind: "small"
                    text: NpuSetup.runtimeState === "vcmissing"
                          ? qsTr("%1's runtime is installed, but Microsoft's Visual C++ runtime isn't. Syntheon downloads it from Microsoft (%2), checks it, and installs it.")
                                .arg(NpuSetup.vendorName).arg(NpuSetup.runtimeSizeText)
                          : qsTr("To test the NPU, Syntheon needs %1's runtime. It downloads it from %1's own site (%2), checks it, and installs it %3.")
                                .arg(NpuSetup.vendorName).arg(NpuSetup.runtimeSizeText).arg(NpuSetup.whereText)
                }
                // AMD's license for its runtime, before the install button (empty for the other vendors).
                SbText {
                    objectName: "npuCardLicense"
                    visible: NpuSetup.licenseText.length > 0 && NpuSetup.runtimeState !== "vcmissing"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    kind: "small"
                    text: NpuSetup.licenseText
                }
                SbText {
                    objectName: "npuCardLicenseLink"
                    visible: NpuSetup.licenseUrl.length > 0 && NpuSetup.runtimeState !== "vcmissing"
                    text: qsTr("Read AMD's license")
                    color: Theme.brand
                    font.weight: Font.DemiBold
                    font.pixelSize: Theme.smallSize
                    Accessible.role: Accessible.Link
                    Accessible.name: text
                    activeFocusOnTab: true
                    Keys.onReturnPressed: Qt.openUrlExternally(NpuSetup.licenseUrl)
                    Keys.onSpacePressed: Qt.openUrlExternally(NpuSetup.licenseUrl)
                    FocusRing { active: parent.activeFocus; controlRadius: 4 }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: Qt.openUrlExternally(NpuSetup.licenseUrl) }
                }
                SbCheck {
                    objectName: "includeModels"
                    visible: NpuSetup.modelsNeeded
                    Layout.fillWidth: true
                    text: qsTr("Include the test models (%1)").arg(NpuSetup.modelsSizeText)
                    checked: NpuSetup.includeModels
                    onToggled: NpuSetup.includeModels = checked
                }
                SbText {
                    objectName: "npuCardTotal"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: qsTr("Download size: %1").arg(NpuSetup.totalSizeText)
                    font.weight: Font.DemiBold
                    font.features: Theme.tabularFigures
                }
                SbButton {
                    objectName: "npuCardInstall"
                    text: qsTr("Download and install")
                    onClicked: { NpuSetup.begin(); dialog.finished() }
                }
                SbText {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    kind: "small"
                    text: qsTr("You can do this later from the Test page or Settings. Your runs are saved on this PC, and you can move them in Settings.")
                }
            }
        }
        Rectangle {
            objectName: "rightColumn"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            visible: !NpuSetup.needsSetup
            Layout.alignment: Qt.AlignTop
            implicitHeight: rightCol.implicitHeight + 40
            radius: Theme.radiusCard
            color: Theme.sunk
            border.color: Theme.line
            ColumnLayout {
                id: rightCol
                anchors.fill: parent
                anchors.margins: 20
                spacing: 10
                SbText { text: qsTr("Where your runs are kept"); kind: "cardTitle" }
                SbText {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    kind: "small"
                    text: qsTr("Every run is saved on this PC, so you can compare later. Nothing is uploaded.")
                }
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: pathText.implicitHeight + 16
                    radius: Theme.radiusInner
                    color: Theme.raised
                    SbText {
                        id: pathText
                        objectName: "dataLocation"
                        anchors.fill: parent
                        anchors.margins: 8
                        wrapMode: Text.WrapAnywhere
                        text: StorageController.dataLocation
                        kind: "data"
                        font.pixelSize: 12
                    }
                }
                SbText { Layout.fillWidth: true; wrapMode: Text.WordWrap; kind: "small"; text: qsTr("You can move it in Settings.") }
            }
        }
    }

    footer: DialogButtons {
        SbButton { objectName: "getStarted"; primary: true; large: true; text: qsTr("Get started"); onClicked: dialog.finished() }
    }
}
