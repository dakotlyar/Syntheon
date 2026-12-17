// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import Syntheon

// A 6 px bar. It never animates: progress only moves during a run, and a
// moving bar would draw while the test measures.
Rectangle {
    id: root

    property real value: 0  // 0-1
    property color fill: Theme.accent

    implicitHeight: 6
    radius: height / 2
    color: Theme.raised
    clip: true
    Accessible.role: Accessible.ProgressBar
    Accessible.name: qsTr("Progress")
    Accessible.description: Math.round(value * 100) + "%"

    Rectangle {
        width: parent.width * Math.max(0, Math.min(1, root.value))
        height: parent.height
        radius: height / 2
        color: root.fill
    }
}
