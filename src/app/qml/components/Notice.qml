// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import Syntheon

// A notice: an icon, a title, a line of text and up to two buttons.
//   tone: "warn" | "bad" | "" (information)
// The icon and the words carry the meaning; the color only repeats it.
Rectangle {
    id: root

    property string title
    property string text
    property string tone: "warn"
    property string primaryText    // the main action; no button when empty
    property string secondaryText
    signal primaryClicked()
    signal secondaryClicked()

    readonly property bool informational: tone !== "warn" && tone !== "bad"

    implicitHeight: row.implicitHeight + 24
    implicitWidth: 480
    radius: Theme.radiusCard
    color: tone === "warn" ? Theme.warnSoft : Theme.panel
    border.width: 1
    border.color: informational ? Theme.line : Theme.toneColor(tone)
    Accessible.role: Accessible.AlertMessage
    Accessible.name: title.length > 0 && text.length > 0 ? title + ". " + text : title + text

    RowLayout {
        id: row
        x: 16
        y: 12
        width: root.width - 30
        spacing: 14

        Icon {
            objectName: "noticeIcon"
            Layout.preferredWidth: 18
            Layout.preferredHeight: 18
            strokeWidth: 1.6
            color: root.informational ? Theme.muted : Theme.toneColor(root.tone)
            path: root.informational
                  ? "M1.5 8 A6.5 6.5 0 1 0 14.5 8 A6.5 6.5 0 1 0 1.5 8 Z M8 7.5 L8 11.5 M8 4.8 L8 4.9"
                  : "M8 2 L14.5 13.5 L1.5 13.5 Z M8 6.5 L8 9.5 M8 11.5 L8 11.6"
        }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            SbText {
                objectName: "noticeTitle"
                Layout.fillWidth: true
                visible: text.length > 0
                text: root.title
                wrapMode: Text.WordWrap
                font.weight: Font.DemiBold
                Accessible.ignored: true  // the notice reads it
            }
            SbText {
                objectName: "noticeBody"
                Layout.fillWidth: true
                visible: text.length > 0
                text: root.text
                kind: "small"
                wrapMode: Text.WordWrap
                Accessible.ignored: true
            }
        }
        SbButton {
            objectName: "noticeSecondary"
            visible: root.secondaryText.length > 0
            text: root.secondaryText
            onClicked: root.secondaryClicked()
        }
        SbButton {
            objectName: "noticePrimary"
            visible: root.primaryText.length > 0
            text: root.primaryText
            warn: root.tone === "warn"
            onClicked: root.primaryClicked()
        }
    }
}
