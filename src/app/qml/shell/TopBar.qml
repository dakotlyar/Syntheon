// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// The bar across the top: brand, the section tabs, the power state and the
// Settings gear. Under 900 px the power text goes and the tabs tighten.
Item {
    id: root

    property string section     // AppController's section
    property string powerText
    signal activated(string id) // "test" | "results" | "history" | "compare" | "system" | "settings"

    readonly property bool compact: width < 900
    // Progress lives inside Test, so both of its sections light that tab.
    readonly property string current: section === "run" || section === "progress" ? "test" : section
    readonly property var tabs: [
        { id: "test", label: qsTr("Test") },
        { id: "results", label: qsTr("Results") },
        { id: "history", label: qsTr("History") },
        { id: "compare", label: qsTr("Compare") },
        { id: "system", label: qsTr("System") }
    ]

    implicitHeight: compact ? 56 : 64

    // The speedometer mark from assets/syntheon.svg.
    Row {
        anchors.left: parent.left
        anchors.leftMargin: 24
        anchors.verticalCenter: parent.verticalCenter
        spacing: 9
        Item {
            width: 20
            height: 20
            anchors.verticalCenter: parent.verticalCenter
            Icon {
                anchors.fill: parent
                box: 24
                strokeWidth: 2
                color: Theme.ink
                path: "M3.5 16a8.5 8.5 0 1 1 17 0"
            }
            Icon {
                anchors.fill: parent
                box: 24
                strokeWidth: 2.2
                color: Theme.brand
                path: "M12 16l4.5-5"
            }
            Rectangle {
                x: parent.width * 12 / 24 - 2
                y: parent.height * 16 / 24 - 2
                width: 4; height: 4; radius: 2
                color: Theme.brand
            }
        }
        SbText { text: qsTr("Syntheon"); kind: "display"; font.pixelSize: 16 }
    }

    Rectangle {
        objectName: "tabBar"
        anchors.centerIn: parent
        width: tabRow.implicitWidth + 8
        height: 40
        radius: height / 2
        color: Theme.panel
        border.color: Theme.line
        Accessible.role: Accessible.PageTabList

        Row {
            id: tabRow
            anchors.centerIn: parent
            spacing: 2

            Repeater {
                model: root.tabs
                delegate: AbstractButton {
                    id: tab
                    required property var modelData
                    readonly property bool selected: modelData.id === root.current
                    objectName: "nav-" + modelData.id
                    text: modelData.label
                    height: 32
                    leftPadding: root.compact ? 11 : 14
                    rightPadding: leftPadding
                    // Above its neighbors, so none of them paints over the ring.
                    z: visualFocus ? 1 : 0
                    activeFocusOnTab: true
                    hoverEnabled: true
                    Accessible.role: Accessible.PageTab
                    Accessible.name: text
                    Accessible.selected: selected
                    Accessible.onPressAction: clicked()
                    onClicked: root.activated(modelData.id)
                    Keys.onReturnPressed: root.activated(modelData.id)
                    Keys.onEnterPressed: root.activated(modelData.id)
                    background: Rectangle {
                        radius: height / 2
                        color: tab.selected ? Theme.raised : tab.hovered ? Theme.sunk : "transparent"
                        FocusRing { active: tab.visualFocus; controlRadius: parent.height / 2 }
                    }
                    contentItem: Text {
                        text: tab.text
                        font.family: Theme.bodyFamily
                        font.pixelSize: Theme.smallSize
                        font.weight: tab.selected ? Font.DemiBold : Font.Medium
                        color: tab.selected ? Theme.ink : Theme.muted
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
        }
    }

    RowLayout {
        anchors.right: parent.right
        anchors.rightMargin: 18
        anchors.verticalCenter: parent.verticalCenter
        spacing: 8

        SbText {
            objectName: "powerText"
            visible: !root.compact
            text: root.powerText
            kind: "caption"
        }
        AbstractButton {
            id: gear
            readonly property bool selected: root.current === "settings"
            objectName: "nav-settings"
            text: qsTr("Settings")
            implicitWidth: 34
            implicitHeight: 34
            padding: 9
            activeFocusOnTab: true
            hoverEnabled: true
            Accessible.role: Accessible.PageTab
            Accessible.name: text
            Accessible.selected: selected
            Accessible.onPressAction: clicked()
            onClicked: root.activated("settings")
            Keys.onReturnPressed: root.activated("settings")
            Keys.onEnterPressed: root.activated("settings")
            background: Rectangle {
                radius: height / 2
                color: gear.selected ? Theme.raised : gear.hovered ? Theme.sunk : "transparent"
                FocusRing { active: gear.visualFocus; controlRadius: parent.height / 2 }
            }
            contentItem: Icon {
                color: gear.selected ? Theme.ink : Theme.muted
                path: "M6 8a2 2 0 1 0 4 0a2 2 0 1 0-4 0zM8 1.5v2M8 12.5v2M1.5 8h2M12.5 8h2M3.4 3.4l1.4 1.4M11.2 11.2l1.4 1.4M3.4 12.6l1.4-1.4M11.2 4.8l1.4-1.4"
            }
        }
    }
}
