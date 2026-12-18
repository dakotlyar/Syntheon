// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// One test on the Test page: its icon, name, the part of this PC it will
// measure, and how long it takes. A ticked card has a border in the test's
// color and a filled tick; the border is never the only sign (the tick is
// drawn and the checked state is spoken). "Needs setup" and "not here" are
// words, not a colored border (design §2.2).
Rectangle {
    id: root

    // The catalog's roles (a Repeater hands them over by name).
    required property string testId
    required property string name
    required property string colorToken
    required property string summary
    required property bool selected
    required property bool available
    required property string unavailableReason
    required property bool runsAlone
    required property bool comingLater
    // A released build can't pick a placeholder; a developer build can.
    required property bool locked
    property bool compact: false  // the smallest window: 3 across, shorter cards

    readonly property bool selectable: available && !locked
    readonly property color testColor: Theme.testColor(colorToken)
    // The hardware line: this PC's part for the test; "Checking…" until it is known.
    // (The revision is read in a condition: a bare read could be optimized away and the card would never refresh.)
    readonly property string hardware: RunController.hardwareRevision >= 0 ? RunController.hardwareOf(testId) : ""
    readonly property bool checking: hardware.length === 0 && (RunController.probing || !AppController.systemInfoReady)
    readonly property string hardwareLine: {
        if (!available)
            return qsTr("Not available on this PC")
        if (checking)
            return qsTr("Checking…")
        return hardware.length > 0 ? hardware : summary
    }
    // The NPU card: the runtime comes first ("Set up first"), then the models ("Models download on Start").
    // Words and an icon, never a colored border.
    readonly property bool setupFirst: testId === "npu" && available && !comingLater && NpuSetup.needsSetup
    readonly property bool modelsOnStart: testId === "npu" && available && !comingLater && !setupFirst
                                          && NpuSetup.available && NpuPack.available && NpuPack.modelsState === "missing"
    readonly property string statusLine: {
        if (!available)
            return unavailableReason
        if (comingLater)
            return qsTr("Coming later")
        if (setupFirst)
            return qsTr("Set up first")
        if (modelsOnStart)
            return qsTr("Models download on Start")
        if (runsAlone)
            return qsTr("Runs alone")
        return RunController.estimateText !== undefined ? RunController.estimateOf(testId).replace(/^~/, "") : ""
    }

    objectName: "pick-" + testId
    implicitHeight: Math.max(compact ? 120 : 168, content.implicitHeight + 32)
    radius: Theme.radiusCard
    color: Theme.panel
    opacity: selectable ? 1 : 0.6
    border.width: selected ? 2 : 1
    border.color: selected ? testColor : Theme.line

    Accessible.role: Accessible.CheckBox
    Accessible.name: name
    Accessible.checkable: true
    Accessible.checked: selected
    Accessible.description: {
        const parts = [hardwareLine]
        if (available && !comingLater && statusLine.length > 0)
            parts.push(runsAlone || setupFirst || modelsOnStart ? statusLine : qsTr("about %1").arg(statusLine))
        else if (statusLine.length > 0)
            parts.push(statusLine)
        return parts.join(", ")
    }

    activeFocusOnTab: selectable
    Keys.onSpacePressed: if (selectable) RunController.toggle(testId)
    Keys.onReturnPressed: if (selectable) RunController.toggle(testId)
    HoverHandler { id: hover; enabled: root.selectable; cursorShape: Qt.PointingHandCursor }
    TapHandler {
        enabled: root.selectable
        onTapped: RunController.toggle(root.testId)  // a tap doesn't take the focus, so no ring after a click
    }
    FocusRing { active: root.activeFocus; controlRadius: Theme.radiusCard }

    // The hover tint sits under the content.
    Rectangle {
        anchors.fill: parent
        anchors.margins: root.border.width
        radius: Theme.radiusCard - root.border.width
        color: Theme.sunk
        visible: hover.hovered && !root.selected
    }

    // The tick: a ring, filled with the test's color when ticked.
    Rectangle {
        objectName: "check"
        x: root.width - width - 14
        y: 14
        width: 22; height: 22; radius: 11
        visible: root.selectable
        color: root.selected ? root.testColor : "transparent"
        border.width: root.selected ? 0 : 1.5
        border.color: Theme.outline
        Icon {
            anchors.centerIn: parent
            width: 12; height: 12
            visible: root.selected
            path: "M3 8.5l3 3 7-7"
            color: "#ffffff"
            strokeWidth: 2.2
        }
    }

    ColumnLayout {
        id: content
        x: 16
        y: 16
        width: root.width - 32
        height: root.height - 32
        spacing: 0

        TestTile {
            testId: root.testId
            colorToken: root.colorToken
            size: root.compact ? 32 : 40
            dim: !root.selectable
        }
        SbText {
            objectName: "cardName"
            Layout.fillWidth: true
            Layout.topMargin: root.compact ? 6 : 12
            text: root.name
            kind: "cardTitle"
            elide: Text.ElideRight
            color: root.selectable ? Theme.ink : Theme.muted
            Accessible.ignored: true
        }
        SbText {
            objectName: "cardHardware"
            Layout.fillWidth: true
            text: root.hardwareLine
            kind: "small"
            wrapMode: Text.WordWrap
            elide: Text.ElideNone
            Accessible.ignored: true
        }
        Item { Layout.fillHeight: true; Layout.minimumHeight: root.compact ? 6 : 14 }
        // The time, "Coming later", why the test can't run here, or what the NPU needs first (it wraps, so a web
        // address is never cut). The warning icon sits inside the text (a nested layout would lose the wrapped height).
        SbText {
            objectName: "cardStatus"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            text: root.statusLine
            kind: "caption"
            wrapMode: Text.Wrap
            leftPadding: root.setupFirst ? 20 : 0
            color: root.setupFirst ? Theme.warn : Theme.muted
            font.weight: root.setupFirst ? Font.DemiBold : Font.Normal
            Accessible.ignored: true
            Icon {
                objectName: "cardStatusIcon"
                visible: root.setupFirst
                x: 0
                y: 0
                width: 14
                height: 14
                strokeWidth: 1.6
                color: Theme.warn
                path: "M8 2 L14.5 13.5 L1.5 13.5 Z M8 6.5 L8 9.5 M8 11.5 L8 11.6"
            }
        }
    }
}
