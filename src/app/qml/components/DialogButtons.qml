// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import Syntheon

// The buttons at the bottom of a dialog, at the right: the lesser ones first, the main one last (primary).
// Every dialog's footer is one of these.
Item {
    id: root

    default property alias buttons: row.data

    implicitHeight: 64
    implicitWidth: row.implicitWidth + 44

    RowLayout {
        id: row
        anchors.right: parent.right
        anchors.rightMargin: 22
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 20
        spacing: 8
    }
}
