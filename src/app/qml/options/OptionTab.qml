// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// The generic option tab of one test: every option row from its schema, then
// (Battery) the pre-start checks.
ColumnLayout {
    id: root

    property var optionsModel          // an OptionsModel, or null while probing
    signal setupRequested()   // the NPU runtime's button on its check row
    property var preconditions: []     // [{id, label, state: met|notmet|apply, detail}]
    signal refreshRequested()

    spacing: 12

    SbText {
        visible: root.optionsModel === null
        text: qsTr("Detecting what this machine supports…")
        kind: "muted"
    }

    Repeater {
        model: root.optionsModel
        delegate: OptionEditor {
            Layout.fillWidth: true
            optionsModel: root.optionsModel
            onRefreshRequested: root.refreshRequested()
        }
    }

    // Live pre-start checks ("On AC: unplug", "100%", "Will lock at start").
    ColumnLayout {
        objectName: "preconditions"
        visible: root.preconditions.length > 0
        Layout.fillWidth: true
        spacing: 5
        SbText { text: qsTr("Before it can start"); kind: "label" }
        Repeater {
            model: root.preconditions
            delegate: Rectangle {
                id: precondition
                required property var modelData
                objectName: "precondition-" + precondition.modelData.id
                Layout.fillWidth: true
                implicitHeight: row.implicitHeight + 12
                radius: Theme.radiusInner
                color: Theme.win  // a pill's good text needs more contrast than sunk gives
                RowLayout {
                    id: row
                    anchors.fill: parent
                    anchors.margins: 6
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    SbText {
                        objectName: "preconditionLabel"
                        text: precondition.modelData.label
                        Layout.fillWidth: true
                        // The label can now carry a long guided-setup sentence + URL; wrap it
                        // (and let the layout squeeze it) so it never overflows the pane
                        // (SbText defaults to NoWrap + ElideNone). Text.Wrap also breaks a
                        // spaceless URL on a narrow width, matching OptionEditor's info value.
                        wrapMode: Text.Wrap
                        Layout.preferredWidth: 1
                    }
                    // The NPU's runtime check: the install button sits beside it (Phase 4d §8.2).
                    SbButton {
                        objectName: "preconditionAction"
                        visible: precondition.modelData.id === "runtime" && precondition.modelData.state === "notmet"
                                 && NpuSetup.available
                        enabled: NpuSetup.canInstall
                        text: NpuSetup.runtimeState === "damaged" ? qsTr("Reinstall") : qsTr("Download and install")
                        onClicked: root.setupRequested()
                    }
                    Pill {
                        objectName: "preconditionPill"
                        text: precondition.modelData.detail
                        tone: precondition.modelData.state === "met" ? "good" : precondition.modelData.state === "notmet" ? "bad" : "good"
                    }
                }
            }
        }
    }
}
