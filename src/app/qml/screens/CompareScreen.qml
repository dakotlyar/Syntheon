// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// Two runs: two rings and a row per test; three or more: one column each. Changes are measured against a baseline the
// user picks (default: the oldest run) (D5, changed 2026-12-18), only between two results that both ended Ok. A "scoring changed" marker (and
// no difference) on a score or measurement made with another version of the test than the baseline's (D6, changed after the
// B7 review). A Stopped or Interrupted run's overall carries a "partial" marker and no change at all (N2).
ScreenFrame {
    id: root

    titleKind: "hero"
    title: qsTr("Compare")
    subtitle: Compare.subtitle

    actions: [
        SbButton {
            objectName: "changeSelection"
            text: qsTr("Change runs")
            onClicked: AppController.section = "history"
        }
    ]

    readonly property var runs: Compare.runs
    readonly property int n: runs.length

    function runLabel(r) { return r.date + (r.machine.length > 0 ? ", " + r.machine : "") }

    Box {
        objectName: "emptyState"
        visible: !Compare.valid
        Layout.fillWidth: true
        implicitHeight: emptyCol.implicitHeight + 36
        ColumnLayout {
            id: emptyCol
            anchors.fill: parent
            anchors.margins: 18
            spacing: 10
            SbText { text: qsTr("Nothing to compare yet"); font.weight: Font.DemiBold }
            SbText {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Tick two or more runs in History, then press Compare.")
                kind: "small"
            }
            SbButton { text: qsTr("Go to History"); onClicked: AppController.section = "history" }
        }
    }

    // --- baseline picker ---
    RowLayout {
        visible: Compare.valid
        Layout.fillWidth: true
        spacing: 10
        SbText { text: qsTr("Compare against"); kind: "label" }
        SbCombo {
            objectName: "baselinePicker"
            accessibleName: qsTr("Compare against")
            Layout.preferredWidth: Math.min(460, root.width - 180)
            popupMinimumWidth: 520
            items: root.runs.map(function(r, i) {
                return { value: r.uuid, label: root.runLabel(r) + (i === root.runs.length - 1 ? qsTr(" (oldest)") : ""), detail: "" }
            })
            current: Compare.baselineUuid
            onChosen: value => Compare.setBaseline(value)
        }
    }

    function dirColor(d) { return d === "good" ? Theme.good : d === "bad" ? Theme.bad : Theme.muted }
    readonly property int baseIndex: { for (let i = 0; i < n; ++i) if (runs[i].baseline) return i; return 0 }
    readonly property int thisIndex: n === 2 ? 1 - baseIndex : 0
    // The overall row goes first, then the tests (the controller lists it last).
    readonly property var orderedRows: {
        const rows = Compare.scoreRows, out = []
        for (const r of rows) if (r.overall) out.push(r)
        for (const r of rows) if (!r.overall) out.push(r)
        return out
    }

    // --- two runs: two rings, then a row per test with this run, the baseline and the difference ---
    GridLayout {
        objectName: "ringCards"
        visible: Compare.valid && root.n === 2
        Layout.fillWidth: true
        columns: root.width < 760 ? 1 : 2
        columnSpacing: 16
        rowSpacing: 16
        Repeater {
            model: root.n === 2 ? [root.thisIndex, root.baseIndex] : []
            delegate: Box {
                id: ringCard
                required property int modelData
                readonly property var run: root.runs[modelData]
                objectName: "ringCard-" + (run.baseline ? "baseline" : "this")
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                implicitHeight: 168
                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 22
                    spacing: 22
                    ScoreRing {
                        Layout.preferredWidth: 124
                        Layout.preferredHeight: 114
                        ring: ringCard.run.ring
                        overline: ""
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        SbText { text: ringCard.run.overline; kind: "small" }
                        SbText { objectName: "ringTitle"; text: ringCard.run.title; kind: "cardTitle"; elide: Text.ElideRight; Layout.fillWidth: true }
                        SbText { text: ringCard.run.date; kind: "small"; elide: Text.ElideRight; Layout.fillWidth: true }
                        Pill { visible: ringCard.run.status.length > 0; text: ringCard.run.status; tone: "warn" }
                    }
                }
            }
        }
    }

    Box {
        id: pairTable
        objectName: "pairTable"
        visible: Compare.valid && root.n === 2
        Layout.fillWidth: true
        implicitHeight: pairColumn.implicitHeight + 24
        ColumnLayout {
            id: pairColumn
            anchors.fill: parent
            anchors.margins: 20
            spacing: 0
            RowLayout {
                Layout.fillWidth: true
                Layout.bottomMargin: 8
                SbText { text: qsTr("Test"); kind: "caption"; Layout.fillWidth: true }
                SbText { text: qsTr("This run"); kind: "caption"; Layout.preferredWidth: 90; horizontalAlignment: Text.AlignRight }
                SbText { text: qsTr("Baseline"); kind: "caption"; Layout.preferredWidth: 90; horizontalAlignment: Text.AlignRight }
                SbText { text: qsTr("Difference"); kind: "caption"; Layout.preferredWidth: 110; horizontalAlignment: Text.AlignRight }
            }
            Repeater {
                model: root.n === 2 ? root.orderedRows : []
                delegate: Item {
                    id: pairRow
                    required property var modelData
                    readonly property var mine: modelData.cells[root.thisIndex]
                    readonly property var base: modelData.cells[root.baseIndex]
                    Layout.fillWidth: true
                    implicitHeight: 62
                    Rectangle { width: parent.width; height: 1; color: Theme.line }
                    RowLayout {
                        anchors.fill: parent
                        spacing: 16
                        RowLayout {
                            Layout.preferredWidth: 150
                            Layout.maximumWidth: 150
                            Layout.fillWidth: false
                            spacing: 12
                            TestTile { visible: !pairRow.modelData.overall; testId: pairRow.modelData.testId; colorToken: pairRow.modelData.colorToken; size: 36 }
                            SbText { objectName: "rowName"; text: pairRow.modelData.name; font.weight: Font.DemiBold; elide: Text.ElideRight; Layout.fillWidth: true }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            visible: !pairRow.modelData.overall
                            Rectangle {
                                Layout.fillWidth: true; implicitHeight: 6; radius: 3; color: Theme.raised
                                Rectangle { width: parent.width * pairRow.modelData.bars[root.thisIndex]; height: 6; radius: 3; color: Theme.testColor(pairRow.modelData.colorToken) }
                            }
                            Rectangle {
                                Layout.fillWidth: true; implicitHeight: 6; radius: 3; color: Theme.raised
                                Rectangle { width: parent.width * pairRow.modelData.bars[root.baseIndex]; height: 6; radius: 3; color: Theme.na }
                            }
                        }
                        Item { Layout.fillWidth: true; visible: pairRow.modelData.overall }
                        RowLayout {
                            Layout.preferredWidth: 90
                            Layout.maximumWidth: 90
                            Layout.fillWidth: false
                            Layout.alignment: Qt.AlignRight
                            spacing: 4
                            Item { Layout.fillWidth: true }
                            Pill { objectName: "partial"; visible: pairRow.mine.partial === true; text: qsTr("partial"); tone: "warn" }
                            SbText { objectName: "scoreText"; text: pairRow.mine.text; kind: "number"; font.pixelSize: 17; color: pairRow.mine.na ? Theme.muted : Theme.ink }
                        }
                        RowLayout {
                            Layout.preferredWidth: 90
                            Layout.maximumWidth: 90
                            Layout.fillWidth: false
                            spacing: 4
                            Item { Layout.fillWidth: true }
                            Pill { visible: pairRow.base.partial === true; text: qsTr("partial"); tone: "warn" }
                            SbText { text: pairRow.base.text; kind: "body"; color: Theme.muted }
                        }
                        ColumnLayout {
                            Layout.preferredWidth: 110
                            Layout.maximumWidth: 110
                            Layout.fillWidth: false
                            spacing: 2
                            SbText {
                                objectName: "changeText"
                                Layout.alignment: Qt.AlignRight
                                text: pairRow.mine.changeText.length > 0 ? pairRow.mine.changeText : "—"
                                kind: "cardTitle"
                                font.pixelSize: 15
                                color: pairRow.mine.changeText.length > 0 ? root.dirColor(pairRow.mine.direction) : Theme.muted
                            }
                            Pill {
                                objectName: "scoringChanged"
                                Layout.alignment: Qt.AlignRight
                                visible: pairRow.modelData.scoringChanged === true
                                text: qsTr("scoring changed")
                                tone: "warn"
                            }
                        }
                    }
                }
            }
        }
    }

    // --- three or more runs: one column each, the overall first ---
    Box {
        id: scoreTable
        objectName: "scoreTable"
        visible: Compare.valid && root.n >= 3
        Layout.fillWidth: true
        implicitHeight: scoreGrid.implicitHeight + 16

        readonly property var flat: {
            const out = [{ kind: "head" }]
            for (const r of root.runs)
                out.push({ kind: "runhead", run: r })
            for (const row of root.orderedRows) {
                out.push({ kind: "name", row: row })
                for (let i = 0; i < row.cells.length; ++i) out.push({ kind: "score", cell: row.cells[i], bar: row.bars[i], overall: row.overall, base: root.runs[i].baseline, color: row.colorToken })
            }
            return out
        }

        GridLayout {
            id: scoreGrid
            x: 20
            y: 8
            width: parent.width - 40
            columns: root.n + 1
            columnSpacing: 12
            rowSpacing: 0

            Repeater {
                model: scoreTable.flat
                delegate: Item {
                    id: cell
                    required property var modelData
                    readonly property string kind: modelData.kind
                    Layout.fillWidth: true
                    Layout.preferredWidth: kind === "name" || kind === "head" ? 1.2 : 2
                    implicitHeight: kind === "runhead" || kind === "head" ? 68 : cell.modelData.overall || (kind === "score" && cell.modelData.overall) ? 62 : 70
                    clip: true
                    Rectangle { visible: cell.kind !== "head" && cell.kind !== "runhead"; anchors.bottom: parent.bottom; width: parent.width + 12; height: 1; color: Theme.line }
                    Rectangle { visible: cell.kind === "runhead" || cell.kind === "head"; anchors.bottom: parent.bottom; width: parent.width + 12; height: 1; color: Theme.line }

                    ColumnLayout {
                        visible: cell.kind === "runhead"
                        anchors.fill: parent
                        anchors.bottomMargin: 10
                        spacing: 0
                        Item { Layout.fillHeight: true }
                        SbText { objectName: "runOverline"; text: cell.kind === "runhead" ? cell.modelData.run.overline : ""; kind: "caption"; Layout.fillWidth: true; elide: Text.ElideRight }
                        SbText { objectName: "runDay"; text: cell.kind === "runhead" ? cell.modelData.run.title : ""; font.weight: Font.DemiBold; Layout.fillWidth: true; elide: Text.ElideRight }
                        SbText { objectName: "runTime"; text: cell.kind === "runhead" ? cell.modelData.run.date : ""; kind: "caption"; Layout.fillWidth: true; elide: Text.ElideRight }
                    }
                    HoverHandler { id: headHover; enabled: cell.kind === "runhead" }
                    ToolTip.visible: headHover.hovered && cell.kind === "runhead"
                    ToolTip.text: cell.kind === "runhead" ? cell.modelData.run.date + "\n" + cell.modelData.run.machine : ""

                    RowLayout {
                        visible: cell.kind === "name"
                        anchors.fill: parent
                        spacing: 10
                        TestTile {
                            visible: cell.kind === "name" && !cell.modelData.row.overall
                            testId: cell.kind === "name" ? cell.modelData.row.testId : ""
                            colorToken: cell.kind === "name" ? cell.modelData.row.colorToken : ""
                            size: 34
                        }
                        SbText { objectName: "rowName"; text: cell.kind === "name" ? cell.modelData.row.name : ""; font.weight: Font.DemiBold; elide: Text.ElideRight; Layout.fillWidth: true }
                    }
                    ColumnLayout {
                        visible: cell.kind === "score"
                        anchors.fill: parent
                        spacing: 4
                        Item { Layout.fillHeight: true }
                        RowLayout {
                            spacing: 8
                            Pill { objectName: "partial"; visible: cell.kind === "score" && cell.modelData.cell.partial === true; text: qsTr("partial"); tone: "warn" }
                            SbText {
                                objectName: "scoreText"
                                text: cell.kind === "score" ? (cell.modelData.cell.na && cell.modelData.cell.text === "—" ? qsTr("Not run") : cell.modelData.cell.text) : ""
                                kind: cell.kind === "score" && cell.modelData.overall ? "number" : "cardTitle"
                                font.pixelSize: cell.kind === "score" && cell.modelData.overall ? 26 : 16
                                color: cell.kind === "score" && cell.modelData.cell.na ? Theme.muted : Theme.ink
                            }
                            // The score was made with another version of the test than the baseline's.
                            Pill {
                                objectName: "scoringChanged"
                                visible: cell.kind === "score" && cell.modelData.cell.scoringChanged === true
                                text: qsTr("scoring changed")
                                tone: "warn"
                            }
                            Item { Layout.fillWidth: true }
                            SbText {
                                objectName: "changeText"
                                visible: text.length > 0
                                text: cell.kind === "score" ? cell.modelData.cell.changeText : ""
                                kind: "caption"
                                font.weight: Font.DemiBold
                                color: cell.kind === "score" ? root.dirColor(cell.modelData.cell.direction) : Theme.muted
                            }
                        }
                        Rectangle {
                            visible: cell.kind === "score" && !cell.modelData.overall && cell.modelData.bar > 0
                            Layout.fillWidth: true
                            implicitHeight: 6; radius: 3; color: Theme.raised
                            Rectangle {
                                objectName: "bar"
                                width: parent.width * (cell.kind === "score" ? Math.max(0.02, cell.modelData.bar) : 0)
                                height: 6; radius: 3
                                color: cell.kind === "score" && cell.modelData.base ? Theme.na : Theme.testColor(cell.kind === "score" ? cell.modelData.color : "")
                            }
                        }
                        Item { Layout.fillHeight: true }
                    }
                }
            }
        }
    }

    // The scoring of some tests changed between these runs: those scores aren't compared, their measurements still are.
    Notice {
        objectName: "scoringNotice"
        visible: Compare.valid && Compare.scoringChangedTests.length > 0
        Layout.fillWidth: true
        tone: "warn"
        title: Compare.scoringChangedTests.length === 1 ? qsTr("%1 scoring changed between these runs").arg(Compare.scoringChangedTests[0])
                                                        : qsTr("Scoring changed between these runs: %1").arg(Compare.scoringChangedTests.join(", "))
        text: qsTr("Those scores, and the measurements behind them, can't be compared with the others.")
    }

    // --- raw metrics for one test ---
    Box {
        objectName: "rawTable"
        visible: Compare.valid && Compare.rawTests.length > 0
        Layout.fillWidth: true
        implicitHeight: rawColumn.implicitHeight

        ColumnLayout {
            id: rawColumn
            anchors.left: parent.left
            anchors.right: parent.right
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 12
                SbText { text: qsTr("Measurements, side by side"); font.weight: Font.DemiBold; Layout.fillWidth: true }
                SbText { text: qsTr("Showing"); kind: "small" }
                SbCombo {
                    objectName: "rawTestPicker"
                    accessibleName: qsTr("Show measurements of")
                    Layout.preferredWidth: 180
                    items: Compare.rawTests
                    current: Compare.rawTestId
                    onChosen: value => Compare.setRawTest(value)
                }
            }
            SbText {
                objectName: "rawComparisonNote"
                visible: text.length > 0
                text: Compare.rawComparisonNote
                kind: "small"
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
                Layout.leftMargin: 14
                Layout.rightMargin: 14
                Layout.bottomMargin: 12
            }
            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.line }

            GridLayout {
                id: rawGrid
                Layout.fillWidth: true
                columns: 1 + root.n
                columnSpacing: 0
                rowSpacing: 0
                Repeater {
                    model: {
                        const out = [{ kind: "head", text: qsTr("Metric") }]
                        for (const r of root.runs) out.push({ kind: "head", text: r.day + "\n" + r.timeAndHost, tip: r.date + "\n" + r.machine })
                        for (const row of Compare.rawRows) {
                            out.push({ kind: "label", text: row.label, technical: row.technical })
                            for (const c of row.cells) out.push({ kind: "value", cell: c })
                        }
                        return out
                    }
                    delegate: Item {
                        id: rcell
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.preferredWidth: rcell.modelData.kind === "label" || rcell.modelData.text === qsTr("Metric") ? 2 : 1
                        implicitHeight: rcell.modelData.kind === "head" ? 44 : 46
                        // A value too long for its column ends in "…" and shows
                        // whole in a tooltip ("CPU 9 (top-ranked c").
                        readonly property bool valueCut: rcell.modelData.kind === "value" && rawValueText.truncated
                        HoverHandler { id: rawHover; enabled: rcell.modelData.tip !== undefined || rcell.valueCut }
                        ToolTip.visible: rawHover.hovered && (rcell.modelData.tip !== undefined || rcell.valueCut)
                        ToolTip.text: rcell.modelData.tip || (rcell.valueCut ? rcell.modelData.cell.text : "")
                        clip: true
                        Rectangle { anchors.fill: parent; color: rcell.modelData.kind === "head" ? Theme.sunk : "transparent" }
                        Rectangle {
                            visible: rcell.modelData.kind !== "head"
                            anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.line
                        }
                        // The plain name first; the stored one small beside it.
                        RowLayout {
                            visible: rcell.modelData.kind === "label"
                            anchors.fill: parent
                            anchors.leftMargin: 14; anchors.rightMargin: 14
                            spacing: 8
                            SbText { objectName: "rawName"; text: rcell.modelData.text || ""; elide: Text.ElideRight; Layout.fillWidth: true; Layout.maximumWidth: implicitWidth }
                            SbText { objectName: "rawTechnical"; visible: text.length > 0; text: rcell.modelData.technical || ""; kind: "caption"; elide: Text.ElideRight; Layout.fillWidth: true }
                        }
                        SbText {
                            visible: rcell.modelData.kind === "head"
                            anchors.fill: parent
                            anchors.leftMargin: 14; anchors.rightMargin: 14
                            verticalAlignment: Text.AlignVCenter
                            horizontalAlignment: rcell.modelData.kind === "head" && rcell.modelData.text !== qsTr("Metric") ? Text.AlignRight : Text.AlignLeft
                            text: rcell.modelData.text || ""
                            kind: rcell.modelData.kind === "head" ? "label" : "body"
                            elide: Text.ElideRight
                        }
                        ColumnLayout {
                            visible: rcell.modelData.kind === "value"
                            anchors.fill: parent
                            anchors.rightMargin: 14
                            spacing: 0
                            Item { Layout.fillHeight: true }
                            SbText {
                                id: rawValueText
                                objectName: "rawValue"
                                Layout.alignment: Qt.AlignRight
                                Layout.maximumWidth: Math.max(0, rcell.width - 28)
                                text: rcell.modelData.kind === "value" ? rcell.modelData.cell.text : ""
                                kind: "data"; font.pixelSize: 13
                                elide: Text.ElideRight
                            }
                            RowLayout {
                                Layout.alignment: Qt.AlignRight
                                spacing: 6
                                SbText {
                                    objectName: "rawNotComparable"
                                    visible: rcell.modelData.kind === "value" && rcell.modelData.cell.notComparable
                                    text: qsTr("Not comparable")
                                    kind: "caption"
                                    Layout.maximumWidth: Math.max(0, rcell.width - 28)
                                    elide: Text.ElideRight
                                }
                                // Across another test or formula version (two scored results) the marker is shown and no difference is.
                                Pill {
                                    objectName: "rawScoringChanged"
                                    visible: rcell.modelData.kind === "value" && rcell.modelData.cell.scoringChanged === true
                                    text: qsTr("scoring changed")
                                    tone: "warn"
                                }
                                SbText {
                                    objectName: "rawChange"
                                    visible: text.length > 0
                                    text: rcell.modelData.kind === "value" ? rcell.modelData.cell.changeText : ""
                                    kind: "data"; font.pixelSize: 11
                                    color: rcell.modelData.kind === "value"
                                           ? (rcell.modelData.cell.direction === "good" ? Theme.good : rcell.modelData.cell.direction === "bad" ? Theme.bad : Theme.muted)
                                           : Theme.muted
                                }
                            }
                            Item { Layout.fillHeight: true }
                        }
                    }
                }
            }
        }
    }
}
