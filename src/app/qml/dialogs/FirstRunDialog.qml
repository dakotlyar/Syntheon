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
                              : check.modelData.state === "na" ? qsTr("Not available") : check.modelData.state === "partial" ? qsTr("Partly") : qsTr("Ready")
                        kind: "small"
                        font.weight: Font.DemiBold
                        color: check.modelData.comingLater || check.modelData.state === "na" ? Theme.muted : check.modelData.state === "partial" ? Theme.warn : Theme.good
                    }
                }
            }
        }

        // This column is a slot: the NPU setup (4d) takes it over when the runtime isn't installed.
        Rectangle {
            objectName: "rightColumn"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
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
