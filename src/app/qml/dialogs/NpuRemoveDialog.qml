// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// Remove, in Settings > NPU, asks first: it deletes something that takes a download to bring back. Plain words, the real size, Cancel
// first and with the focus, Esc cancels. `kind` is "runtime" (the vendor's runtime) or "models" (the model pack); open it with ask().
SbDialog {
    id: root

    property string kind: "runtime"
    readonly property bool forRuntime: kind === "runtime"

    function ask(what) {
        kind = what
        open()
    }

    width: Math.min(parent ? parent.width - 48 : 520, 520)
    closePolicy: Popup.CloseOnEscape
    title: forRuntime ? qsTr("Remove %1's NPU runtime?").arg(NpuSetup.vendorName) : qsTr("Remove the NPU models?")
    onOpened: cancelButton.forceActiveFocus(Qt.TabFocusReason)

    contentItem: ColumnLayout {
        spacing: 10
        SbText {
            objectName: "removeBody"
            Layout.fillWidth: true
            Layout.topMargin: 6
            wrapMode: Text.WordWrap
            textFormat: Text.PlainText
            text: root.forRuntime
                  ? qsTr("You'll need to download it again (%1) to run the NPU test.").arg(NpuSetup.runtimeSizeText)
                  : qsTr("You'll need to download them again (%1) the next time you run the NPU test.").arg(NpuPack.sizeText)
        }
        RowLayout {
            Layout.topMargin: 14
            spacing: 8
            Item { Layout.fillWidth: true }
            SbButton {
                id: cancelButton
                objectName: "removeCancel"
                text: qsTr("Cancel")
                Accessible.name: qsTr("Cancel, keep the %1").arg(root.forRuntime ? qsTr("NPU runtime") : qsTr("NPU models"))
                onClicked: root.close()
            }
            SbButton {
                objectName: "removeConfirm"
                text: qsTr("Remove")
                danger: true
                Accessible.name: root.forRuntime ? qsTr("Remove the NPU runtime") : qsTr("Remove the NPU models")
                onClicked: {
                    root.close()
                    if (root.forRuntime)
                        NpuSetup.removeRuntime()
                    else
                        NpuPack.removeModels()
                }
            }
        }
    }
}
