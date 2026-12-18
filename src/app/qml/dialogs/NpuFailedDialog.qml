// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// The NPU model download failed (NpuPack phase "failed"). The reason is the first line; the
// details (URL, Qt's error text) are folded away and are in the log. Try again resumes where
// it stopped; it isn't offered when a retry can't help (disk full, a bad address).
SbDialog {
    id: root

    readonly property bool shown: NpuPack.phase === "failed"
    property bool detailsOpen: false

    width: Math.min(parent ? parent.width - 48 : 560, 560)
    closePolicy: Popup.CloseOnEscape
    title: NpuPack.failureTitle

    onShownChanged: {
        if (shown) {
            detailsOpen = false
            if (!opened)
                open()
        } else if (visible) {
            close()
        }
    }
    Component.onCompleted: if (shown) open()
    onClosed: if (NpuPack.phase === "failed") NpuPack.answerCancel()
    onOpened: (retry.visible ? retry : without).forceActiveFocus(Qt.TabFocusReason)

    contentItem: ColumnLayout {
        spacing: 10

        SbText { objectName: "failLine"; textFormat: Text.PlainText; Layout.fillWidth: true; Layout.topMargin: 6; wrapMode: Text.WordWrap; text: NpuPack.failureLine }
        SbText { objectName: "failHint"; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WordWrap; kind: "small"; text: NpuPack.failureHint }

        // Details: folded away.
        Item {
            id: toggle
            objectName: "failDetailsToggle"
            implicitWidth: toggleRow.implicitWidth + 8
            implicitHeight: 26
            activeFocusOnTab: true
            Accessible.role: Accessible.Button
            Accessible.name: qsTr("Details")
            Accessible.checked: root.detailsOpen
            Keys.onReturnPressed: root.detailsOpen = !root.detailsOpen
            Keys.onSpacePressed: root.detailsOpen = !root.detailsOpen
            RowLayout {
                id: toggleRow
                anchors.verticalCenter: parent.verticalCenter
                spacing: 8
                Icon {
                    Layout.preferredWidth: 12
                    Layout.preferredHeight: 12
                    strokeWidth: 1.8
                    color: Theme.muted
                    path: root.detailsOpen ? "M3 5.5 L8 10.5 L13 5.5" : "M5.5 3 L10.5 8 L5.5 13"
                }
                SbText { text: qsTr("Details"); kind: "small"; font.weight: Font.Medium; Accessible.ignored: true }
            }
            FocusRing { active: toggle.activeFocus; controlRadius: 4 }
            TapHandler { onTapped: root.detailsOpen = !root.detailsOpen }
        }
        Rectangle {
            objectName: "failDetails"
            visible: root.detailsOpen
            Layout.fillWidth: true
            implicitHeight: detailText.implicitHeight + 22
            radius: Theme.radiusInner
            color: Theme.sunk
            SbText {
                id: detailText
                x: 12
                y: 11
                width: parent.width - 24
                text: NpuPack.failureDetails
                textFormat: Text.PlainText
                kind: "data"
                font.pixelSize: 12
                color: Theme.muted
                wrapMode: Text.WrapAnywhere
            }
        }

        RowLayout {
            Layout.topMargin: 14
            spacing: 8
            Item { Layout.fillWidth: true }
            SbButton { objectName: "failCancel"; text: qsTr("Cancel"); onClicked: NpuPack.answerCancel() }
            SbButton { id: without; objectName: "failWithout"; text: qsTr("Run without NPU"); onClicked: NpuPack.answerWithout() }
            SbButton {
                id: retry
                objectName: "failRetry"
                visible: NpuPack.failureCanRetry
                primary: true
                text: qsTr("Try again")
                onClicked: NpuPack.answerDownload()
            }
        }
    }
}
