// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import Syntheon

// The keyboard focus ring: 2 px of the brand color, 2 px outside the control
// it is declared in. `controlRadius` is that control's own corner radius. It
// isn't clipped only if neither the control nor a near parent clips.
Rectangle {
    id: root

    property bool active: false
    property real controlRadius: 0
    readonly property int gap: 2

    objectName: "focusRing"
    anchors.fill: parent
    anchors.margins: -(gap + border.width)
    radius: controlRadius + gap + border.width
    visible: active
    color: "transparent"
    border.width: 2
    border.color: Theme.brand
}
