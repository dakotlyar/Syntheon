// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// What Linux needs before the NPU test can use the NPU, and that Syntheon can't do for you because it
// takes administrator rights: Intel's NPU driver ("driver"), access to the device ("access"), or on AMD's Linux path more locked memory
// ("memlock") and a system library ("syslib").
SbDialog {
    id: root

    readonly property string kind: NpuSetup.hostDialog
    readonly property bool shown: kind.length > 0

    width: Math.min(parent ? parent.width - 48 : 620, 620)
    closePolicy: Popup.CloseOnEscape
    title: kind === "access" ? qsTr("Your account can't use the NPU yet")
         : kind === "memlock" ? qsTr("Your account can't lock enough memory yet")
         : kind === "syslib" ? qsTr("The NPU test needs a system library")
         : qsTr("Intel's NPU driver isn't installed")
    subtitle: kind === "access"
              ? qsTr("The NPU's device file is only open to the render group.")
              : kind === "memlock"
                ? qsTr("The NPU keeps its working memory locked in RAM, and this account may only lock %1. Changing that takes administrator rights, so Syntheon can't do it for you.").arg(NpuSetup.hostDetail)
              : kind === "syslib"
                ? qsTr("%1 isn't on this PC. Installing it takes administrator rights, so Syntheon can't do it for you.").arg(NpuSetup.hostDetail)
              : qsTr("The NPU test needs Intel's driver for Linux. Installing it takes administrator rights, so Syntheon can't do it for you.")

    onShownChanged: {
        if (shown && !opened)
            open()
        else if (!shown && visible)
            close()
    }
    Component.onCompleted: if (shown) open()
    onClosed: if (NpuSetup.hostDialog.length > 0) NpuSetup.closeHostDialog()
    onOpened: closeButton.forceActiveFocus(Qt.TabFocusReason)

    contentItem: ColumnLayout {
        spacing: 12

        // --- the driver ---
        ColumnLayout {
            objectName: "driverSteps"
            visible: root.kind === "driver"
            Layout.fillWidth: true
            Layout.topMargin: 6
            spacing: 8
            SbText { Layout.fillWidth: true; wrapMode: Text.WordWrap; text: qsTr("1. Install the Level Zero loader.") }
            CommandBox { objectName: "driverCommand0"; Layout.fillWidth: true; label: qsTr("First command"); command: NpuSetup.driverCommands[0] }
            SbText {
                Layout.fillWidth: true
                Layout.topMargin: 4
                wrapMode: Text.WordWrap
                text: qsTr("2. Save Intel's three driver packages from the releases page into one folder, then install them from there.")
            }
            CommandBox { objectName: "driverCommand1"; Layout.fillWidth: true; label: qsTr("Second command"); command: NpuSetup.driverCommands[1] }
            SbText {
                id: link
                objectName: "driverLink"
                Layout.topMargin: 4
                text: qsTr("Open Intel's driver releases")
                color: Theme.brand
                font.weight: Font.DemiBold
                font.pixelSize: Theme.smallSize
                Accessible.role: Accessible.Link
                Accessible.name: text
                activeFocusOnTab: true
                Keys.onReturnPressed: Qt.openUrlExternally(NpuSetup.driverUrl)
                Keys.onSpacePressed: Qt.openUrlExternally(NpuSetup.driverUrl)
                FocusRing { active: link.activeFocus; controlRadius: 4 }
                MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: Qt.openUrlExternally(NpuSetup.driverUrl) }
            }
            SbText {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                kind: "small"
                text: qsTr("These commands are for Ubuntu and Debian. On another distribution, follow the instructions on Intel's page. Restart Syntheon afterwards.")
            }
        }

        // --- the device ---
        ColumnLayout {
            objectName: "accessSteps"
            visible: root.kind === "access"
            Layout.fillWidth: true
            Layout.topMargin: 6
            spacing: 8
            SbText { Layout.fillWidth: true; wrapMode: Text.WordWrap; text: qsTr("Add your account to the render group:") }
            CommandBox { objectName: "accessCommand"; Layout.fillWidth: true; label: qsTr("Command"); command: NpuSetup.accessCommand }
            SbText {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Then restart the PC, so the change applies to everything that is running (signing out isn't always enough), and start Syntheon again.")
            }
        }

        // --- locked memory (AMD, Linux) ---
        ColumnLayout {
            objectName: "memlockSteps"
            visible: root.kind === "memlock"
            Layout.fillWidth: true
            Layout.topMargin: 6
            spacing: 8
            SbText { Layout.fillWidth: true; wrapMode: Text.WordWrap; text: qsTr("Allow this account to lock 1 GB of memory:") }
            CommandBox { objectName: "memlockCommand"; Layout.fillWidth: true; label: qsTr("Command"); command: NpuSetup.memlockCommand }
            SbText {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Then restart the PC, so the change applies to everything that is running (signing out isn't always enough), and start Syntheon again.")
            }
        }

        // --- a system library (AMD, Linux) ---
        ColumnLayout {
            objectName: "syslibSteps"
            visible: root.kind === "syslib"
            Layout.fillWidth: true
            Layout.topMargin: 6
            spacing: 8
            SbText { Layout.fillWidth: true; wrapMode: Text.WordWrap; text: qsTr("Install it:"); visible: NpuSetup.hostDetail.indexOf("libncurses") === 0 }
            CommandBox { objectName: "syslibCommand"; Layout.fillWidth: true; visible: NpuSetup.hostDetail.indexOf("libncurses") === 0; label: qsTr("Command"); command: NpuSetup.syslibCommand }
            SbText {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                kind: "small"
                text: NpuSetup.hostDetail.indexOf("libncurses") === 0
                      ? qsTr("This command is for Ubuntu and Debian. On another distribution, install your distribution's package for libncurses.so.6. Restart Syntheon afterwards.")
                      : qsTr("AMD's NPU software for Linux is built for Ubuntu 24.04 or a distribution with the same or a newer system. Update this PC, then start Syntheon again.")
            }
        }

        RowLayout {
            Layout.topMargin: 14
            Item { Layout.fillWidth: true }
            SbButton { id: closeButton; objectName: "hostClose"; primary: true; text: qsTr("Close"); onClicked: NpuSetup.closeHostDialog() }
        }
    }
}
