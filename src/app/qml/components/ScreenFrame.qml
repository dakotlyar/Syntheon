// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Syntheon

// The common screen layout: a pinned header (title, a muted subtitle, optional
// actions on the right), scrolling content, and an optional pinned footer.
Item {
    id: root

    property string title
    property string subtitle
    property alias actions: actionRow.data
    default property alias content: body.data
    property alias headerExtra: extra.data
    property alias footer: footerColumn.data
    property string titleKind: "title"
    readonly property real viewportHeight: flick.height

    // Anchors, not an outer layout: the scrolling area has its size at once.
    RowLayout {
        id: header
        objectName: "screenHeader"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.topMargin: 16
        anchors.leftMargin: 24
        anchors.rightMargin: 24
        spacing: 10
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            ColumnLayout { id: extra; spacing: 6; Layout.fillWidth: true }
            SbText {
                Layout.fillWidth: true
                text: root.title
                objectName: "screenTitle"
                kind: root.titleKind
                // The large headline wraps; an ordinary title is cut.
                wrapMode: root.titleKind === "title" ? Text.NoWrap : Text.WordWrap
                elide: root.titleKind === "title" ? Text.ElideRight : Text.ElideNone
                Accessible.role: Accessible.Heading
            }
            SbText {
                visible: root.subtitle.length > 0
                Layout.fillWidth: true
                text: root.subtitle
                kind: "small"
                wrapMode: Text.WordWrap
            }
        }
        RowLayout { id: actionRow; spacing: 6 }
    }

    Flickable {
        id: flick
        objectName: "screenScroll"
        anchors.top: header.bottom
        anchors.topMargin: 10
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: footerColumn.visible ? footerColumn.top : parent.bottom
        anchors.bottomMargin: footerColumn.visible ? 8 : 0
        contentWidth: width
        // 6 px above, so a focus ring on the first control isn't clipped.
        contentHeight: body.implicitHeight + 6 + (footerColumn.visible ? 8 : 24)
        clip: true
        // Shape icons ignore the scissor clip of a Flickable and drew over the footer; a layer clips them.
        layer.enabled: footerColumn.visible
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        ColumnLayout {
            id: body
            x: 24
            y: 6
            width: flick.width - 48
            spacing: 16
        }
    }

    ColumnLayout {
        id: footerColumn
        objectName: "screenFooter"
        visible: children.length > 0
        // Its height follows what is in it (a footer that grows, like the run bar's reasons, moves the scroll area up).
        height: implicitHeight
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 24
        anchors.rightMargin: 24
        anchors.bottomMargin: 16
        spacing: 8
    }
}
