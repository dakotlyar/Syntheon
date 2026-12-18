// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// "Download the NPU models?": asked when Start is pressed with the NPU picked and its models
// not on this PC (NpuPack phase "asking"). Cancel backs out, Run without NPU leaves the NPU
// out of this run only, Download and run downloads first. Esc is Cancel.
SbDialog {
    id: root

    readonly property bool shown: NpuPack.phase === "asking"

    width: Math.min(parent ? parent.width - 48 : 560, 560)
    closePolicy: Popup.CloseOnEscape
    title: qsTr("Download the NPU models?")
    subtitle: qsTr("The NPU test needs three AI models that don't come with Syntheon. You only download them once.")

    onShownChanged: {
        if (shown && !opened)
            open()
        else if (!shown && visible)
            close()
    }
    Component.onCompleted: if (shown) open()
    // Esc, or any other way out, is Cancel (the three buttons clear the phase first).
    onClosed: if (NpuPack.phase === "asking") NpuPack.answerCancel()
    onOpened: download.forceActiveFocus(Qt.TabFocusReason)

    contentItem: ColumnLayout {
        spacing: 14

        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: 6
            implicitHeight: facts.implicitHeight + 32
            radius: Theme.radiusInner
            color: Theme.sunk
            GridLayout {
                id: facts
                x: 18
                y: 16
                width: parent.width - 36
                columns: 2
                columnSpacing: 20
                rowSpacing: 9
                SbText { text: qsTr("Size"); kind: "small"; Layout.preferredWidth: 80 }
                SbText { objectName: "askSize"; text: NpuPack.sizeText; font.weight: Font.DemiBold; Layout.fillWidth: true }
                SbText { text: qsTr("From"); kind: "small" }
                SbText { objectName: "askHost"; text: NpuPack.hostText; font.weight: Font.DemiBold; Layout.fillWidth: true; elide: Text.ElideRight }
                SbText { text: qsTr("Saved in"); kind: "small" }
                SbText { text: qsTr("Syntheon's data folder"); font.weight: Font.DemiBold; Layout.fillWidth: true }
            }
        }
        SbText {
            objectName: "askLicenses"
            text: qsTr("Model licenses")
            color: Theme.brand
            font.weight: Font.DemiBold
            font.pixelSize: Theme.smallSize
            Accessible.role: Accessible.Link
            Accessible.name: text
            activeFocusOnTab: true
            Keys.onReturnPressed: Qt.openUrlExternally(NpuPack.licensesUrl)
            Keys.onSpacePressed: Qt.openUrlExternally(NpuPack.licensesUrl)
            FocusRing { active: parent.activeFocus; controlRadius: 4 }
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: Qt.openUrlExternally(NpuPack.licensesUrl)
            }
        }
        RowLayout {
            Layout.topMargin: 14
            spacing: 8
            Item { Layout.fillWidth: true }
            SbButton { objectName: "askCancel"; text: qsTr("Cancel"); onClicked: NpuPack.answerCancel() }
            SbButton { objectName: "askWithout"; text: qsTr("Run without NPU"); onClicked: NpuPack.answerWithout() }
            SbButton {
                id: download
                objectName: "askDownload"
                primary: true
                text: qsTr("Download and run")
                onClicked: NpuPack.answerDownload()
            }
        }
    }
}
