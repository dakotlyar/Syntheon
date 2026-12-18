// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import Syntheon

// Buttons: plain, primary (accent), warn and danger; `large` for Start and
// other main actions.
Button {
    id: root

    property bool primary: false
    property bool danger: false
    property bool warn: false
    property bool large: false

    implicitHeight: large ? 44 : 34
    leftPadding: large ? 20 : 14
    rightPadding: large ? 20 : 14
    hoverEnabled: true
    Accessible.name: text

    contentItem: Text {
        text: root.text
        font.family: Theme.bodyFamily
        font.pixelSize: root.large ? Theme.bodySize : Theme.smallSize
        font.weight: Font.DemiBold
        color: root.primary ? Theme.accentInk
               : root.warn ? Theme.pick("#ffffff", "#1a1204")
               : root.danger ? Theme.bad : Theme.ink
        // A disabled primary button dims its fill only, so its label stays readable.
        opacity: root.enabled || root.primary ? 1 : 0.5
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
    background: Rectangle {
        radius: height / 2
        color: root.primary ? Theme.accent : root.warn ? Theme.warn : Theme.raised
        opacity: root.enabled ? 1 : 0.5
        border.width: root.hovered && root.enabled ? 1 : 0
        border.color: Theme.outline
    }

    // Enter and the keypad's Enter press a focused button as Space does (Qt Quick's own buttons answer only to Space).
    Keys.onReturnPressed: event => { if (root.enabled) { root.animateClick(); event.accepted = true } }
    Keys.onEnterPressed: event => { if (root.enabled) { root.animateClick(); event.accepted = true } }

    FocusRing { active: root.visualFocus; controlRadius: root.height / 2 }
}
