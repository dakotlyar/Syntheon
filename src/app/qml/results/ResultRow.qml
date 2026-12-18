// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// One test on Results: its tile, name, the part measured and the headline
// numbers, a bar against the highest score of the run, the score, and the change
// since the previous run. A test without a score shows a word instead (and why
// below). The whole row opens the test's page.
Rectangle {
    id: root

    required property var modelData
    signal opened()

    readonly property var row: modelData
    readonly property color changeColor: row.changeKind === "good" ? Theme.good : row.changeKind === "bad" ? Theme.bad : Theme.muted
    readonly property color stateColor: row.stateTone === "bad" ? Theme.bad : row.stateTone === "warn" ? Theme.warn : Theme.muted

    objectName: "result-" + row.testId
    implicitHeight: Math.max(88, body.implicitHeight + 32)
    radius: Theme.radiusCard
    color: hover.hovered ? Theme.sunk : Theme.panel
    border.width: 1
    border.color: Theme.line
    activeFocusOnTab: true
    Accessible.role: Accessible.Button
    Accessible.name: qsTr("Open %1 details").arg(row.name)
    Accessible.description: (row.hasScore ? row.score : row.score) + (row.change.length > 0 ? ", " + row.change : "")
                            + (row.second.length > 0 ? ". " + row.second : "")
    Accessible.onPressAction: root.opened()
    Keys.onReturnPressed: root.opened()
    Keys.onSpacePressed: root.opened()
    HoverHandler { id: hover; cursorShape: Qt.PointingHandCursor }
    TapHandler { onTapped: root.opened() }
    FocusRing { active: root.activeFocus; controlRadius: Theme.radiusCard }

    RowLayout {
        id: body
        anchors.fill: parent
        anchors.leftMargin: 18
        anchors.rightMargin: 16
        spacing: 16

        TestTile {
            testId: root.row.testId
            colorToken: root.row.colorToken
            size: 44
            dim: !root.row.hasScore
        }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            spacing: 4
            RowLayout {
                spacing: 8
                SbText {
                    objectName: "rowName"
                    text: root.row.name
                    font.weight: Font.DemiBold
                    color: root.row.hasScore ? Theme.ink : Theme.muted
                }
                SbText {
                    objectName: "rowSecond"
                    Layout.fillWidth: true
                    visible: text.length > 0
                    text: root.row.second
                    kind: "small"
                    elide: Text.ElideRight
                    // A reason (no score) may need more room than a line of numbers: it wraps.
                    wrapMode: root.row.hasScore ? Text.NoWrap : Text.Wrap
                    maximumLineCount: root.row.hasScore ? 1 : 3
                    Accessible.ignored: true
                }
                Item { Layout.fillWidth: true; visible: root.row.second.length === 0 }
            }
            // The bar: this score against the highest of the run (no scale, no legend).
            Rectangle {
                objectName: "rowBar"
                visible: root.row.hasScore
                Layout.fillWidth: true
                implicitHeight: 6
                radius: 3
                color: Theme.raised
                Rectangle {
                    width: parent.width * Math.max(0.02, Math.min(1, root.row.bar))
                    height: parent.height
                    radius: 3
                    color: root.row.sample ? Theme.na : Theme.testColor(root.row.colorToken)
                }
            }
        }
        ColumnLayout {
            Layout.alignment: Qt.AlignVCenter
            Layout.preferredWidth: 110
            spacing: 0
            SbText {
                objectName: "score"
                Layout.alignment: Qt.AlignRight
                text: root.row.score
                kind: root.row.hasScore ? "number" : "cardTitle"
                color: root.row.hasScore ? Theme.ink : root.stateColor
            }
            SbText {
                objectName: "sampleWord"
                Layout.alignment: Qt.AlignRight
                visible: root.row.sample
                text: qsTr("Sample")
                kind: "caption"
            }
            SbText {
                objectName: "change"
                Layout.alignment: Qt.AlignRight
                visible: text.length > 0 && !root.row.sample
                text: root.row.change
                kind: "caption"
                color: root.changeColor
            }
        }
        SbText { text: "›"; kind: "small"; Accessible.ignored: true }
    }
}
