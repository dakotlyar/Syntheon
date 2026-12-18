// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// The options of the picked tests, in a panel from the right edge. One tab per
// picked test, each the existing generic OptionTab. Modal: focus moves in, Esc
// or Done closes it, and focus goes back to the control that opened it.
Popup {
    id: root

    // The control that opened the sheet; it gets the focus back.
    property Item opener
    readonly property real sheetWidth: 440

    function openFrom(item) {
        opener = item
        open()
    }

    parent: Overlay.overlay
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    x: parent ? parent.width - width : 0
    y: 0
    width: parent ? Math.min(sheetWidth, parent.width) : sheetWidth
    height: parent ? parent.height : 600
    padding: 0
    // A panel from the edge: no entrance animation (the rest of the window never animates either).
    enter: Transition {}
    exit: Transition {}

    Overlay.modal: Rectangle { color: Theme.pick("#0f131866", "#00000099") }
    background: Rectangle {
        color: Theme.panel
        border.color: Theme.line
        border.width: 1
    }

    onOpened: sheetTitle.forceActiveFocus()
    onClosed: if (opener) opener.forceActiveFocus()

    contentItem: ColumnLayout {
        objectName: "optionsSheet"
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 24
            Layout.bottomMargin: 12
            SbText {
                id: sheetTitle
                objectName: "sheetTitle"
                Layout.fillWidth: true
                text: qsTr("Options")
                kind: "hero"
                activeFocusOnTab: false
                Accessible.role: Accessible.Heading
            }
            SbButton {
                objectName: "sheetDone"
                text: qsTr("Done")
                primary: true
                onClicked: root.close()
            }
        }

        // One tab per picked test.
        Flow {
            objectName: "optionTabs"
            Layout.fillWidth: true
            Layout.leftMargin: 20
            Layout.rightMargin: 20
            Layout.bottomMargin: 8
            spacing: 6
            visible: RunController.tabs.length > 0
            Repeater {
                model: RunController.tabs
                delegate: AbstractButton {
                    id: tab
                    required property var modelData
                    readonly property bool active: modelData.id === RunController.activeTab
                    objectName: "tab-" + modelData.id
                    text: modelData.name
                    implicitHeight: 34
                    leftPadding: 12; rightPadding: 14
                    activeFocusOnTab: true
                    Accessible.role: Accessible.PageTab
                    Keys.onReturnPressed: event => { animateClick(); event.accepted = true }  // Enter presses it as Space does
                    Keys.onEnterPressed: event => { animateClick(); event.accepted = true }
                    Accessible.name: text
                    Accessible.selected: active
                    onClicked: RunController.activeTab = modelData.id
                    background: Rectangle {
                        radius: height / 2
                        color: tab.active ? Theme.raised : "transparent"
                        FocusRing { active: tab.visualFocus; controlRadius: height / 2 }
                    }
                    contentItem: RowLayout {
                        spacing: 8
                        TestTile {
                            testId: tab.modelData.id
                            colorToken: tab.modelData.colorToken
                            size: 20
                            color: "transparent"
                        }
                        SbText {
                            text: tab.text
                            kind: "small"
                            font.weight: tab.active ? Font.DemiBold : Font.Normal
                            color: tab.active ? Theme.ink : Theme.muted
                        }
                    }
                }
            }
        }

        SbText {
            visible: RunController.tabs.length === 0
            Layout.margins: 24
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            text: qsTr("Pick a test to see its options.")
            kind: "muted"
        }

        Flickable {
            id: scroller
            visible: RunController.tabs.length > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: width
            contentHeight: optionTab.implicitHeight + 32
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            OptionTab {
                id: optionTab
                x: 24
                y: 8
                width: scroller.width - 48 - 8
                optionsModel: RunController.options
                preconditions: RunController.preconditions
                onRefreshRequested: RunController.refreshProbes()
                // The sheet is modal: it closes, then the setup dialog opens over the page.
                onSetupRequested: { root.close(); NpuSetup.begin() }
            }
        }
    }
}
