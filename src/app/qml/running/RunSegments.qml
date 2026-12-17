// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// One bar per planned test, under the headline. The queue beside it says the
// same in words.
RowLayout {
    id: root

    spacing: 13

    Repeater {
        model: RunController.queue
        delegate: ProgressTrack {
            required property string colorToken
            required property string runState
            required property real fraction

            objectName: "segment"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            value: runState === "done" ? 1 : runState === "na" ? 0 : fraction
            fill: Theme.testColor(colorToken)
            Accessible.ignored: true
        }
    }
}
