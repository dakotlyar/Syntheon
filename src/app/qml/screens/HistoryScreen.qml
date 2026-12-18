// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// Every saved run, newest first (pages of 200). Tick two or more to compare;
// Open shows a run's results.
ScreenFrame {
    id: root

    titleKind: "hero"
    title: qsTr("History")
    subtitle: qsTr("Every run is saved on this PC. Tick two or more to compare.")

    actions: [
        SbButton {
            objectName: "compareButton"
            primary: true
            text: History.compareText
            enabled: History.canCompare
            onClicked: {
                if (Compare.setRuns(History.checkedUuids()))
                    AppController.section = "compare"
            }
        }
    ]

    Box {
        objectName: "emptyState"
        visible: History.totalCount === 0
        Layout.fillWidth: true
        implicitHeight: emptyCol.implicitHeight + 36
        ColumnLayout {
            id: emptyCol
            anchors.fill: parent
            anchors.margins: 18
            spacing: 10
            SbText { text: qsTr("No saved runs yet"); font.weight: Font.DemiBold }
            SbText {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Every run is kept here until you clear them in Settings.")
                kind: "small"
            }
            SbButton { text: qsTr("Go to Test"); onClicked: AppController.section = "run" }
        }
    }

    // One card per run: the date and machine, a bar of what each test added (width follows the score, against the
    // highest run listed), a line under it saying anything unusual, and the overall score.
    ListView {
        id: list
        objectName: "historyList"
        visible: History.totalCount > 0
        Layout.fillWidth: true
        Layout.preferredHeight: Math.min(contentHeight, Math.max(220, root.viewportHeight - 90))
        implicitHeight: Math.min(contentHeight, 520)
        clip: true
        spacing: 10
        model: History
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}
        readonly property bool narrow: root.width < 880

        delegate: Rectangle {
            id: hrow
            required property int index
            required property string uuid
            required property string date
            required property string machine
            required property string tests
            required property string overall
            required property bool partial
            required property string status
            required property bool checked
            required property var bars
            required property string note
            required property string noteTone
            required property string flag
            required property bool isBattery

            objectName: "run-" + uuid
            width: list.width - (list.contentHeight > list.height ? 12 : 0)
            height: list.narrow ? 112 : 86
            radius: Theme.radiusCard
            color: Theme.panel
            border.width: hrow.checked ? 2 : 1
            border.color: hrow.checked ? Theme.ink : Theme.line

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 18; anchors.rightMargin: 14
                spacing: 16

                Rectangle {
                    objectName: "check"
                    Layout.preferredWidth: 22; Layout.preferredHeight: 22
                    radius: 6
                    color: hrow.checked ? Theme.accent : Theme.panel
                    border.color: hrow.checked ? Theme.accent : Theme.outline
                    border.width: 1.5
                    activeFocusOnTab: true
                    onActiveFocusChanged: if (activeFocus) list.positionViewAtIndex(hrow.index, ListView.Contain)
                    Accessible.role: Accessible.CheckBox
                    Accessible.name: qsTr("Pick %1 for compare").arg(hrow.date)
                    Accessible.checkable: true
                    Accessible.checked: hrow.checked
                    Keys.onSpacePressed: History.toggleChecked(hrow.uuid)
                    Icon {
                        anchors.centerIn: parent; width: 13; height: 13
                        visible: hrow.checked
                        path: "M3 8.5l3 3 7-7"; color: Theme.accentInk; strokeWidth: 2
                    }
                    TapHandler { onTapped: History.toggleChecked(hrow.uuid) }
                    FocusRing { active: parent.activeFocus; controlRadius: 6 }
                }
                // The date and the machine. Narrow: the bar goes under them.
                GridLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    columns: list.narrow ? 1 : 2
                    rowSpacing: 4
                    columnSpacing: 24
                    ColumnLayout {
                        Layout.preferredWidth: list.narrow ? -1 : 200
                        Layout.fillWidth: list.narrow
                        spacing: 0
                        SbText { text: hrow.date; font.weight: Font.DemiBold; elide: Text.ElideRight; Layout.fillWidth: true }
                        SbText { objectName: "machine"; text: hrow.machine; kind: "small"; elide: Text.ElideRight; Layout.fillWidth: true }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 5
                        // The bar: one colored part per test; none for a Battery run or one with no score.
                        Item {
                            id: barBox
                            objectName: "historyBar"
                            Layout.fillWidth: true
                            implicitHeight: 10
                            visible: hrow.bars.length > 0
                            Row {
                                spacing: 3
                                Repeater {
                                    model: hrow.bars
                                    delegate: Rectangle {
                                        required property var modelData
                                        height: 10
                                        radius: 5
                                        width: Math.max(6, (barBox.width - 3 * hrow.bars.length) * modelData.fraction)
                                        color: Theme.testColor(modelData.colorToken)
                                        Accessible.ignored: true
                                    }
                                }
                            }
                        }
                        RowLayout {
                            spacing: 8
                            Pill {
                                objectName: "partial"
                                visible: hrow.partial
                                text: hrow.flag.length > 0 ? hrow.flag : qsTr("partial")
                                tone: "warn"
                            }
                            SbText {
                                objectName: "flagWord"
                                visible: !hrow.partial && hrow.flag.length > 0
                                text: hrow.flag
                                kind: "caption"
                                font.weight: Font.DemiBold
                                color: hrow.noteTone === "warn" ? Theme.warn : Theme.muted
                            }
                            Pill {
                                visible: hrow.status.length > 0 && !hrow.partial && hrow.flag !== hrow.status && hrow.noteTone !== "bad"
                                text: hrow.status
                                tone: hrow.status === "Recovered" ? "good" : "warn"
                            }
                            SbText {
                                objectName: "note"
                                visible: text.length > 0
                                Layout.fillWidth: true
                                text: hrow.note
                                kind: "caption"
                                elide: Text.ElideRight
                                color: hrow.noteTone === "bad" ? Theme.bad : Theme.muted
                            }
                        }
                    }
                }
                SbText {
                    objectName: "overall"
                    text: hrow.overall
                    kind: "number"
                    Layout.alignment: Qt.AlignVCenter
                }
                SbButton {
                    objectName: "open"
                    text: qsTr("Open")
                    Accessible.name: qsTr("Open the results of %1").arg(hrow.date)
                    onActiveFocusChanged: if (activeFocus) list.positionViewAtIndex(hrow.index, ListView.Contain)
                    onClicked: {
                        if (Results.openFromHistory(hrow.uuid))
                            AppController.section = "results"
                    }
                }
            }
        }
    }

    // Which color is which test.
    Row {
        objectName: "legend"
        visible: History.totalCount > 0
        Layout.leftMargin: 6
        spacing: 18
        Repeater {
            model: [["t-cpu", qsTr("CPU")], ["t-ram", qsTr("RAM")], ["t-sto", qsTr("Storage")], ["t-gpu", qsTr("GPU")], ["t-npu", qsTr("NPU")]]
            delegate: Row {
                required property var modelData
                spacing: 6
                Rectangle { width: 10; height: 10; radius: 5; color: Theme.testColor(parent.modelData[0]); anchors.verticalCenter: parent.verticalCenter }
                SbText { text: parent.modelData[1]; kind: "caption" }
            }
        }
    }
}
