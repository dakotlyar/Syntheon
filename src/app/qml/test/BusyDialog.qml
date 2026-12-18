// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// "This PC is busy right now": one dialog, three states, from RunController's
// busyState. It only warns. It never says what is using the PC (a name could
// mislead) and never says the PC is quiet. Wait is the default; Esc is Cancel.
SbDialog {
    id: root

    readonly property string phase: RunController.busyState
    readonly property bool shown: phase === "busy" || phase === "waiting" || phase === "gaveup"
    // The drive rule tripped (Storage is picked), not the processor.
    readonly property bool disk: RunController.busyDisk

    width: Math.min(parent ? parent.width - 48 : 520, 520)
    closePolicy: Popup.CloseOnEscape
    title: phase === "waiting" ? qsTr("Waiting for a quiet moment")
           : phase === "gaveup" ? qsTr("Still busy after 5 minutes")
           : qsTr("This PC is busy right now")

    // The title sits in the content beside its icon (and is the dialog's accessible name).
    header: Item { implicitHeight: 0 }

    onShownChanged: {
        if (shown && !opened)
            open()
        else if (!shown && visible)
            close()
    }
    Component.onCompleted: if (shown) open()
    // Esc, or any other way out: Cancel. (Run anyway and the automatic start close it by clearing the state.)
    onClosed: if (RunController.busyState !== "") RunController.busyCancel()
    // Focus goes to the default button for each state. After Wait the focused button is hidden, so focus moves on at once:
    // without it Esc would have nothing to go through.
    // (With the Tab reason, so the focus ring is drawn at once: the default button isn't just filled.)
    function focusDefault() { (phase === "waiting" ? runAnyway : primaryAction).forceActiveFocus(Qt.TabFocusReason) }
    onOpened: focusDefault()
    onPhaseChanged: if (opened) Qt.callLater(focusDefault)
    Keys.onEscapePressed: close()

    contentItem: ColumnLayout {
        spacing: 14

        RowLayout {
            spacing: 14
            Rectangle {
                objectName: "busyIcon"
                implicitWidth: 40; implicitHeight: 40
                radius: Theme.radiusInner
                color: root.phase === "waiting" ? Theme.raised : Theme.warnSoft
                Accessible.ignored: true
                Icon {
                    anchors.centerIn: parent
                    width: 20; height: 20
                    strokeWidth: 1.6
                    color: root.phase === "waiting" ? Theme.brand : Theme.warn
                    path: root.phase === "waiting" ? "M1.5 8 A6.5 6.5 0 1 0 14.5 8 A6.5 6.5 0 1 0 1.5 8 Z M8 4.5 L8 8 L10.5 9.5"
                                                   : "M8 2 L14.5 13.5 L1.5 13.5 Z M8 6.5 L8 9.5 M8 11.5 L8 11.6"
                }
            }
            SbText {
                Layout.fillWidth: true
                text: root.title
                kind: "title"
                wrapMode: Text.WordWrap
                Accessible.ignored: true  // the dialog's own title
            }
        }
        RowLayout {
            spacing: 14
            SbText {
                objectName: "busyNumber"
                text: root.disk ? qsTr("%1 MB/s").arg(RunController.busyDiskMBps) : qsTr("%1%").arg(RunController.busyPercent)
                kind: "score"
                font.pixelSize: 52
            }
            SbText {
                objectName: "busyWhat"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                wrapMode: Text.WordWrap
                kind: "small"
                text: root.disk ? qsTr("is moving on the drive you picked for Storage, from other programs")
                                : qsTr("of the processor is in use by other programs")
            }
        }
        SbText {
            objectName: "busyText"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            text: root.phase === "waiting" ? qsTr("The run starts by itself when things settle. You can leave this open.")
                  : root.phase === "gaveup" ? qsTr("Nothing has started. You can keep waiting, or run the tests now.")
                  : qsTr("Scores may be lower and vary more. It's often an update, a virus scan or a game launcher.")
        }
        RowLayout {
            Layout.topMargin: 8
            spacing: 8
            Item { Layout.fillWidth: true }
            SbButton {
                objectName: "busyCancel"
                text: qsTr("Cancel")
                onClicked: root.close()
            }
            SbButton {
                id: runAnyway
                objectName: "busyRunAnyway"
                text: qsTr("Run anyway")
                primary: root.phase === "waiting"
                onClicked: RunController.busyRunAnyway()
            }
            SbButton {
                id: primaryAction
                objectName: root.phase === "gaveup" ? "busyKeepWaiting" : "busyWait"
                visible: root.phase !== "waiting"
                primary: true
                text: root.phase === "gaveup" ? qsTr("Keep waiting") : qsTr("Wait")
                onClicked: root.phase === "gaveup" ? RunController.busyKeepWaiting() : RunController.busyWait()
            }
        }
    }
}
