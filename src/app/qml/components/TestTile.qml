// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import Syntheon

// A test's icon on a tint of its own color. Decoration: the test's name is
// always written beside it.
Rectangle {
    id: root

    property string testId
    property string colorToken
    property int size: 36
    property bool dim: false  // not started: a grey icon
    readonly property color testColor: Theme.testColor(colorToken)
    readonly property string iconPath: {
        switch (testId) {
        case "cpu": return "M4.5 4.5 L11.5 4.5 L11.5 11.5 L4.5 11.5 Z M6.5 2 L6.5 4.5 M9.5 2 L9.5 4.5 M6.5 11.5 L6.5 14 M9.5 11.5 L9.5 14 M2 6.5 L4.5 6.5 M2 9.5 L4.5 9.5 M11.5 6.5 L14 6.5 M11.5 9.5 L14 9.5"
        case "ram": return "M1.5 5 L14.5 5 L14.5 11 L1.5 11 Z M4.5 7 L4.5 9 M7 7 L7 9 M9.5 7 L9.5 9 M12 7 L12 9"
        case "storage": return "M3 2.5 L13 2.5 L13 13.5 L3 13.5 Z M5.5 10.5 L10.5 10.5 M5.5 5.5 L10.5 5.5"
        case "gpu": return "M1.5 4 L14.5 4 L14.5 11.5 L1.5 11.5 Z M4 11.5 L4 14 M5.5 7.75 A2.25 2.25 0 1 0 10 7.75 A2.25 2.25 0 1 0 5.5 7.75 Z"
        case "ai": return "M8 2 L9.5 6.5 L14 8 L9.5 9.5 L8 14 L6.5 9.5 L2 8 L6.5 6.5 Z"
        case "npu": return "M8 1.8 L13.5 5 L13.5 11 L8 14.2 L2.5 11 L2.5 5 Z M8 5.5 L8 10.5 M5.5 8 L10.5 8"
        case "battery": return "M2 5 L12.5 5 L12.5 11 L2 11 Z M14.5 7 L14.5 9 M4.5 7 L4.5 9 M7 7 L7 9"
        default: return ""
        }
    }

    implicitWidth: size
    implicitHeight: size
    radius: Theme.radiusInner
    color: dim ? Theme.raised : Theme.panel
    Accessible.ignored: true

    Rectangle {
        objectName: "tint"
        anchors.fill: parent
        radius: root.radius
        color: root.testColor
        opacity: Theme.tintOpacity
        visible: !root.dim
    }
    Icon {
        objectName: "tileIcon"
        anchors.centerIn: parent
        width: Math.round(root.size * 0.5)
        height: width
        path: root.iconPath
        color: root.dim ? Theme.na : root.testColor
    }
}
