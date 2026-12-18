// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// The live card's "download" kind: the NPU models arriving, before any test runs. A big
// number, a bar, the speed and time left, then a row for each model. It changes at most once
// a second (the controller's gate) and never animates.
Box {
    id: root

    implicitHeight: col.implicitHeight + 44

    ColumnLayout {
        id: col
        x: 22
        y: 22
        width: root.width - 44
        spacing: 14

        RowLayout {
            spacing: 14
            TestTile { testId: "npu"; colorToken: "t-npu"; size: 40; Layout.alignment: Qt.AlignTop }
            ColumnLayout {
                spacing: 1
                SbText { text: qsTr("Downloading the NPU models"); kind: "cardTitle" }
                SbText { objectName: "downloadSource"; text: NpuPack.sourceText; kind: "small" }
            }
        }
        RowLayout {
            spacing: 10
            Layout.alignment: Qt.AlignBaseline
            SbText { objectName: "downloadDone"; text: NpuPack.doneText; kind: "score"; font.pixelSize: 52 }
            SbText { objectName: "downloadTotal"; text: qsTr("of %1").arg(NpuPack.totalText); kind: "muted"; font.pixelSize: 18; Layout.alignment: Qt.AlignBottom; Layout.bottomMargin: 8 }
        }
        ProgressTrack {
            objectName: "downloadTrack"
            Layout.fillWidth: true
            value: NpuPack.fraction
            fill: Theme.testColor("t-npu")
            implicitHeight: 8
            Accessible.name: qsTr("Download progress")
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 14
            SbText { objectName: "downloadSpeed"; visible: text.length > 0; text: NpuPack.speedText; font.weight: Font.DemiBold; font.pixelSize: Theme.smallSize; font.features: Theme.tabularFigures }
            SbText { objectName: "downloadLeft"; visible: text.length > 0; text: NpuPack.timeLeftText; kind: "small" }
            Item { Layout.fillWidth: true }
            SbText { objectName: "downloadFile"; text: NpuPack.fileText; kind: "small"; font.features: Theme.tabularFigures }
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.line }
        Repeater {
            model: NpuPack.models
            delegate: RowLayout {
                id: row
                required property var modelData
                objectName: "downloadRow"
                Layout.fillWidth: true
                spacing: 12
                Accessible.role: Accessible.ListItem
                Accessible.name: modelData.name + ", " + modelData.detail
                Icon {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    strokeWidth: 1.8
                    visible: row.modelData.state === "done"
                    color: Theme.good
                    path: "M3 8.5 L6.5 12 L13 4.5"
                    Accessible.ignored: true
                }
                Rectangle {
                    visible: row.modelData.state !== "done"
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    radius: 7
                    color: "transparent"
                    border.width: row.modelData.state === "active" ? 0 : 1.5
                    border.color: Theme.na
                    Rectangle { visible: row.modelData.state === "active"; anchors.centerIn: parent; width: 9; height: 9; radius: 5; color: Theme.testColor("t-npu") }
                    Accessible.ignored: true
                }
                SbText {
                    Layout.fillWidth: true
                    text: row.modelData.name
                    elide: Text.ElideRight
                    font.weight: row.modelData.state === "active" ? Font.DemiBold : Font.Normal
                    color: row.modelData.state === "waiting" ? Theme.muted : Theme.ink
                    Accessible.ignored: true
                }
                SbText { text: row.modelData.detail; kind: "small"; font.features: Theme.tabularFigures; Accessible.ignored: true }
            }
        }
        Item { Layout.fillHeight: true; implicitHeight: 12 }
        SbText {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            kind: "small"
            text: qsTr("The tests start when this finishes, so the download can't slow them down.")
        }
    }
}
