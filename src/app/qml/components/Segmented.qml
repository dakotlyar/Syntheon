// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// A segmented button: a round track, the chosen segment raised out of it. `items` = [{value, label, enabled?}].
Rectangle {
    id: root

    property var items: []
    property string current
    property string accessibleName
    signal activated(string value)

    implicitWidth: row.implicitWidth + 6
    implicitHeight: 36
    radius: height / 2
    color: Theme.raised
    Accessible.role: Accessible.Grouping  // the choices are the radio buttons inside
    Accessible.name: accessibleName

    RowLayout {
        id: row
        anchors.fill: parent
        anchors.margins: 3
        spacing: 2

        Repeater {
            model: root.items
            delegate: AbstractButton {
                id: seg
                required property var modelData
                readonly property bool on: modelData.value === root.current
                Layout.fillHeight: true
                implicitWidth: label.implicitWidth + 24
                enabled: modelData.enabled !== false
                text: modelData.label
                checkable: false
                activeFocusOnTab: true
                Accessible.role: Accessible.RadioButton
                Accessible.name: text
                Accessible.checked: on
                onClicked: root.activated(modelData.value)
                Keys.onReturnPressed: root.activated(modelData.value)
                Keys.onSpacePressed: root.activated(modelData.value)

                // Above its neighbors, so none of them paints over the ring.
                z: visualFocus ? 1 : 0

                background: Rectangle {
                    radius: height / 2
                    color: seg.on ? Theme.panel : "transparent"
                    opacity: seg.enabled ? 1 : 0.5

                    FocusRing { active: seg.visualFocus; controlRadius: parent.height / 2 }
                }
                contentItem: Text {
                    id: label
                    text: seg.text
                    font.family: Theme.bodyFamily
                    font.pixelSize: Theme.smallSize
                    font.weight: seg.on ? Font.DemiBold : Font.Medium
                    color: seg.on ? Theme.ink : Theme.muted
                    opacity: seg.enabled ? 1 : 0.5
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
            }
        }
    }
}
