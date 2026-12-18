// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// One test's detail page inside Results (the top bar keeps Results highlighted).
// Tabs: the tests of this run plus, if the run had no Battery, a "Battery" tab
// with the newest Battery run on or before this one (D4, N4).
ScreenFrame {
    id: root

    signal back()

    title: Results.detailTitle
    // The part this run measured (from its own snapshot), then the page's own facts.
    subtitle: Results.detailHardware.length > 0 ? Results.detailHardware + " · " + Results.detailSubtitle : Results.detailSubtitle

    headerExtra: [
        SbButton {
            objectName: "backToResults"
            text: qsTr("← Results")
            onClicked: root.back()
        }
    ]

    // Detail tabs.
    Flow {
        objectName: "detailTabs"
        Layout.fillWidth: true
        spacing: 6
        Repeater {
            model: Results.detailTabs
            delegate: AbstractButton {
                id: tab
                required property var modelData
                readonly property bool active: modelData.id === Results.detailTestId
                objectName: "dtab-" + modelData.id
                text: modelData.name
                implicitHeight: 30
                leftPadding: 11; rightPadding: 11
                activeFocusOnTab: true
                Accessible.role: Accessible.PageTab
                Keys.onReturnPressed: event => { animateClick(); event.accepted = true }  // Enter presses it as Space does
                Keys.onEnterPressed: event => { animateClick(); event.accepted = true }
                Accessible.name: text + (modelData.separate ? qsTr(", from a separate run") : "")
                Accessible.selected: active
                onClicked: Results.selectDetail(modelData.id)
                background: Rectangle {
                    radius: height / 2
                    color: tab.active ? Theme.accentSoft : "transparent"
                    border.color: tab.active ? Theme.accent : Theme.line
                    FocusRing { active: tab.visualFocus; controlRadius: parent.height / 2 }
                }
                contentItem: RowLayout {
                    spacing: 7
                    Rectangle {
                        implicitWidth: 8; implicitHeight: 8; radius: 4
                        color: tab.modelData.na ? Theme.na : Theme.testColor(tab.modelData.colorToken)
                    }
                    SbText {
                        text: tab.text
                        kind: "small"
                        font.weight: Font.DemiBold
                        color: tab.active ? Theme.ink : Theme.muted
                    }
                    SbText {
                        visible: text.length > 0
                        text: tab.modelData.score ? tab.modelData.score : ""
                        kind: "small"
                    }
                }
            }
        }
    }

    // "From a separate run · Mixed profile · Oct 13, 2026" (the Battery tab).
    Pill {
        objectName: "separateRunNote"
        visible: Results.detailNote.length > 0
        text: Results.detailNote
        tone: "warn"
    }

    // The score, and what makes it up.
    GridLayout {
        objectName: "scoreAndBreakdown"
        Layout.fillWidth: true
        visible: Results.detailTestId.length > 0
        columns: root.width < 860 ? 1 : 2
        columnSpacing: 16
        rowSpacing: 16

        Box {
            objectName: "scoreCard"
            Layout.fillWidth: root.width < 860
            Layout.preferredWidth: 300
            Layout.alignment: Qt.AlignTop
            implicitHeight: 148
            RowLayout {
                anchors.fill: parent
                anchors.margins: 20
                spacing: 14
                TestTile {
                    Layout.alignment: Qt.AlignTop
                    testId: Results.detailTestId
                    colorToken: Results.detailColorToken
                    size: 48
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 0
                    SbText { text: Results.detailTitle; kind: "cardTitle"; Accessible.ignored: true }
                    SbText {
                        objectName: "detailScore"
                        text: Results.detailScore
                        kind: "hero"
                        font.pixelSize: 56
                        Accessible.name: qsTr("%1 score %2").arg(Results.detailTitle).arg(text)
                    }
                    SbText { visible: /\d/.test(Results.detailScore); text: qsTr("points"); kind: "small" }
                }
            }
        }

        Box {
            objectName: "breakdownCard"
            visible: Results.detailBreakdown.length > 0
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignTop
            implicitHeight: breakdownColumn.implicitHeight + 40
            ColumnLayout {
                id: breakdownColumn
                anchors.fill: parent
                anchors.margins: 20
                spacing: 10
                RowLayout {
                    Layout.fillWidth: true
                    SbText { text: qsTr("What makes up the score"); font.weight: Font.DemiBold; Layout.fillWidth: true }
                    SbText { text: qsTr("A weighted average of these parts"); kind: "caption"; elide: Text.ElideRight }
                }
                Repeater {
                    model: Results.detailBreakdown
                    delegate: ColumnLayout {
                        id: part
                        required property var modelData
                        objectName: "part"
                        Layout.fillWidth: true
                        spacing: 3
                        Accessible.role: Accessible.ListItem
                        Accessible.name: modelData.name + (modelData.technical.length > 0 ? " (" + modelData.technical + ")" : "") + ", "
                                         + modelData.weight + ", " + modelData.value + ", " + modelData.score
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            SbText { text: part.modelData.name; font.weight: Font.DemiBold; Accessible.ignored: true }
                            SbText {
                                visible: text.length > 0
                                text: part.modelData.technical
                                kind: "caption"
                                Accessible.ignored: true
                            }
                            SbText { objectName: "partWeight"; text: part.modelData.weight; kind: "caption"; Accessible.ignored: true }
                            // What was measured: it takes the room that is left, wraps to a second line and, if that's still too
                            // little, is cut at the end ("…"), never at the start.
                            SbText {
                                objectName: "partValue"
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                text: part.modelData.value
                                kind: "caption"
                                wrapMode: Text.Wrap
                                maximumLineCount: 2
                                elide: Text.ElideRight
                                horizontalAlignment: Text.AlignRight
                                Accessible.ignored: true
                            }
                            SbText {
                                objectName: "partScore"
                                Layout.preferredWidth: 56
                                horizontalAlignment: Text.AlignRight
                                text: part.modelData.score
                                kind: "cardTitle"
                                Accessible.ignored: true
                            }
                        }
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.rightMargin: 64
                            implicitHeight: 6
                            radius: 3
                            color: Theme.raised
                            Rectangle {
                                width: parent.width * Math.max(0.02, Math.min(1, part.modelData.bar))
                                visible: part.modelData.bar > 0
                                height: parent.height
                                radius: 3
                                color: Theme.testColor(Results.detailColorToken)
                            }
                        }
                    }
                }
            }
        }
    }

    DetailPage {
        objectName: "detailPage"
        Layout.fillWidth: true
        testId: Results.detailTestId
        blocks: Results.detailBlocks
        colorToken: Results.detailColorToken
    }
}
