// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// What Syntheon found on this PC; the same snapshot is saved with every run. No serial numbers, UUIDs or MAC
// addresses are ever collected. One card per part, then the graphics APIs and the battery. Every row of the
// system information is on a card, so nothing a run saves is missing here (driver versions, every drive,
// Syntheon's version). The AI runtimes panel arrives with the AI test in Phase 6.
ScreenFrame {
    id: root

    titleKind: "hero"
    title: qsTr("System")
    subtitle: qsTr("What Syntheon found on this PC. It's saved with every run.")

    // The rows of AppController.systemRows by their label: {head, lines} for a card. The first comma ends a
    // card's big line ("Intel Core Ultra 7 268V" / "8 cores / 8 threads, …"); drives and graphics cards list one per line.
    function rowText(label) {
        for (const r of AppController.systemRows)
            if (r.label === label) return r.value
        return ""
    }
    function splitHead(text) {
        const i = text.indexOf(", ")
        return i < 0 ? { head: text.replace(/,\s*$/, ""), rest: [] } : { head: text.slice(0, i), rest: text.slice(i + 2).split(", ") }
    }
    function cardOf(label) {
        const text = rowText(label)
        const lines = text.split("\n")
        if (lines.length > 1)
            return { head: lines[0].split(", ")[0], rest: [lines[0].split(", ").slice(1).join(", ")].concat(lines.slice(1)).filter(l => l.length > 0) }
        return splitHead(text)
    }
    readonly property var cards: {
        void AppController.systemRows
        const machine = { head: rowText("Operating system").replace(/,\s*$/, ""), rest: [rowText("Machine"), rowText("Firmware"), qsTr("Syntheon %1").arg(rowText("Syntheon"))].filter(l => l.length > 0) }
        return [
            { id: "cpu", label: qsTr("Processor"), card: cardOf("Processor") },
            { id: "ram", label: qsTr("Memory"), card: cardOf("Memory") },
            { id: "gpu", label: qsTr("Graphics"), card: cardOf("Graphics") },
            { id: "storage", label: qsTr("Storage"), card: cardOf("Storage") },
            { id: "npu", label: qsTr("NPU"), card: cardOf("NPU") },
            { id: "machine", label: qsTr("Machine"), card: machine }
        ]
    }

    SbText {
        objectName: "loading"
        visible: !AppController.systemInfoReady
        text: qsTr("Reading system information…")
    }

    GridLayout {
        objectName: "systemCards"
        visible: AppController.systemInfoReady
        Layout.fillWidth: true
        columns: root.width >= 900 ? 3 : 2
        columnSpacing: 16
        rowSpacing: 16
        uniformCellWidths: true

        Repeater {
            model: root.cards
            delegate: Box {
                id: card
                required property var modelData
                objectName: "card-" + modelData.id
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignTop
                implicitHeight: Math.max(188, cardColumn.implicitHeight + 40)
                ColumnLayout {
                    id: cardColumn
                    anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
                    anchors.margins: 20
                    spacing: 10
                    RowLayout {
                        spacing: 12
                        TestTile {
                            visible: card.modelData.id !== "machine"
                            testId: card.modelData.id
                            colorToken: ({ cpu: "t-cpu", ram: "t-ram", gpu: "t-gpu", storage: "t-sto", npu: "t-npu" })[card.modelData.id] || ""
                            size: 40
                        }
                        Rectangle {
                            visible: card.modelData.id === "machine"
                            implicitWidth: 40; implicitHeight: 40; radius: Theme.radiusInner; color: Theme.raised
                            Icon { anchors.centerIn: parent; width: 20; height: 20; color: Theme.muted; path: "M2 3 L14 3 L14 11 L2 11 Z M6 14 L10 14 M8 11 L8 14" }
                        }
                        SbText { text: card.modelData.label; kind: "small" }
                    }
                    SbText {
                        objectName: "value-" + card.modelData.label
                        Layout.fillWidth: true
                        text: card.modelData.card.head
                        kind: "cardTitle"
                        wrapMode: Text.WordWrap
                    }
                    Repeater {
                        model: card.modelData.card.rest
                        delegate: SbText {
                            required property string modelData
                            Layout.fillWidth: true
                            text: modelData
                            kind: "small"
                            wrapMode: Text.WordWrap
                        }
                    }
                }
            }
        }
    }

    GridLayout {
        visible: AppController.systemInfoReady
        Layout.fillWidth: true
        columns: root.width >= 760 ? 2 : 1
        columnSpacing: 16
        rowSpacing: 16

        Box {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            Layout.alignment: Qt.AlignTop
            implicitHeight: apiCol.implicitHeight + 40
            ColumnLayout {
                id: apiCol
                anchors.fill: parent; anchors.margins: 20
                spacing: 12
                SbText { text: qsTr("Graphics APIs found"); font.weight: Font.DemiBold }
                Flow {
                    objectName: "apiPills"
                    Layout.fillWidth: true
                    spacing: 8
                    Repeater {
                        model: AppController.apiPills
                        delegate: Pill { required property var modelData; text: modelData.text; tone: modelData.tone }
                    }
                }
            }
        }
        Box {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            Layout.alignment: Qt.AlignTop
            implicitHeight: batCol.implicitHeight + 40
            ColumnLayout {
                id: batCol
                anchors.fill: parent; anchors.margins: 20
                spacing: 6
                SbText { text: qsTr("Battery"); font.weight: Font.DemiBold }
                Repeater {
                    model: AppController.batteryLines
                    delegate: SbText {
                        required property string modelData
                        required property int index
                        objectName: "batteryLine"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        text: modelData
                        kind: index === 0 ? "data" : "small"
                    }
                }
            }
        }
    }
}
