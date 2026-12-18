// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// Setting up the NPU (NpuSetup): the runtime's download, its check and install, Microsoft's Visual C++ runtime
// when Windows lacks it, the test models if they were ticked, and a check that the NPU answers. While it runs the
// dialog can go to the background (Esc does the same) and the Notice above the Test page carries on. A failure
// names the step it stopped on and says what is still installed.
SbDialog {
    id: root

    readonly property bool shown: NpuSetup.dialogOpen && NpuSetup.phase !== "idle"
    readonly property bool running: NpuSetup.phase === "running"
    readonly property bool failed: NpuSetup.phase === "failed"
    property bool detailsOpen: false

    width: Math.min(parent ? parent.width - 48 : 620, 620)
    closePolicy: Popup.CloseOnEscape
    title: NpuSetup.dialogTitle
    subtitle: NpuSetup.dialogSubtitle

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
    // Esc, or any other way out: a running setup carries on in the background; a finished or failed one closes.
    onClosed: {
        if (!NpuSetup.dialogOpen)
            return
        if (running)
            NpuSetup.continueInBackground()
        else
            NpuSetup.closeDialog()
    }
    onOpened: (running ? backgroundButton : failed ? retry : done).forceActiveFocus(Qt.TabFocusReason)

    contentItem: ColumnLayout {
        spacing: 14

        // The overall progress, while there is any to show.
        ColumnLayout {
            Layout.topMargin: 6
            Layout.fillWidth: true
            spacing: 8
            visible: root.running
            RowLayout {
                Layout.fillWidth: true
                SbText {
                    objectName: "setupProgress"
                    text: NpuSetup.progressText
                    font.weight: Font.DemiBold
                    font.features: Theme.tabularFigures
                    Layout.fillWidth: true
                }
                SbText { objectName: "setupRate"; text: NpuSetup.rateText; kind: "small"; font.features: Theme.tabularFigures }
            }
            ProgressTrack {
                objectName: "setupTrack"
                Layout.fillWidth: true
                value: NpuSetup.fraction
                fill: Theme.tNpu
                Accessible.name: qsTr("Setting up your NPU")
            }
        }

        StepList {
            objectName: "setupSteps"
            Layout.fillWidth: true
            Layout.topMargin: root.running ? 4 : 8
            model: NpuSetup.steps
        }

        // What went wrong, and what is still installed.
        ColumnLayout {
            objectName: "setupFailure"
            visible: root.failed
            Layout.fillWidth: true
            spacing: 8
            SbText { objectName: "setupFailLine"; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WordWrap; text: NpuSetup.failureLine }
            SbText {
                objectName: "setupFailHint"
                textFormat: Text.PlainText
                visible: text.length > 0
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                kind: "small"
                text: NpuSetup.failureHint
            }
            SbText {
                id: link
                objectName: "setupFailLink"
                visible: NpuSetup.failureLink.length > 0
                text: NpuSetup.failureLinkText
                color: Theme.brand
                font.weight: Font.DemiBold
                font.pixelSize: Theme.smallSize
                Accessible.role: Accessible.Link
                Accessible.name: text
                activeFocusOnTab: true
                Keys.onReturnPressed: Qt.openUrlExternally(NpuSetup.failureLink)
                Keys.onSpacePressed: Qt.openUrlExternally(NpuSetup.failureLink)
                FocusRing { active: link.activeFocus; controlRadius: 4 }
                MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: Qt.openUrlExternally(NpuSetup.failureLink) }
            }
            // Details, folded away; the log has them too.
            Item {
                id: toggle
                objectName: "setupDetailsToggle"
                visible: NpuSetup.failureDetails.length > 0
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
                objectName: "setupDetails"
                visible: root.detailsOpen && toggle.visible
                Layout.fillWidth: true
                implicitHeight: detailText.implicitHeight + 22
                radius: Theme.radiusInner
                color: Theme.sunk
                SbText {
                    id: detailText
                    x: 12
                    y: 11
                    width: parent.width - 24
                    text: NpuSetup.failureDetails
                    textFormat: Text.PlainText
                    kind: "data"
                    font.pixelSize: 12
                    color: Theme.muted
                    wrapMode: Text.WrapAnywhere
                }
            }
        }

        RowLayout {
            Layout.topMargin: 14
            spacing: 8
            Item { Layout.fillWidth: true }
            // Running
            SbButton {
                objectName: "setupCancel"
                visible: root.running
                text: NpuSetup.cancelling ? qsTr("Stopping…") : qsTr("Cancel setup")
                danger: true
                enabled: !NpuSetup.cancelling
                onClicked: NpuSetup.cancelSetup()
            }
            SbButton {
                id: backgroundButton
                objectName: "setupBackground"
                visible: root.running
                primary: true
                text: qsTr("Continue in the background")
                onClicked: NpuSetup.continueInBackground()
            }
            // Failed
            SbButton { objectName: "setupClose"; visible: root.failed; text: qsTr("Close"); onClicked: NpuSetup.closeDialog() }
            SbButton { id: retry; objectName: "setupRetry"; visible: root.failed; primary: true; text: qsTr("Try again"); onClicked: NpuSetup.tryAgain() }
            // Done
            SbButton { id: done; objectName: "setupDone"; visible: NpuSetup.phase === "done"; primary: true; text: qsTr("Done"); onClicked: NpuSetup.closeDialog() }
        }
    }
}
