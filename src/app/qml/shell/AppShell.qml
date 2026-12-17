// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import Syntheon

// The top bar, the notices under it, and the pages. Every page stays loaded,
// so switching sections keeps its state.
//
// Children go in `content`, one per section, in the order of `pages`.
Item {
    id: root

    property string section: "run"
    property string powerText
    property bool testBusy: false  // a run is on, or a restart is needed
    default property alias content: stack.data
    property alias notices: noticeColumn.data
    signal navigate(string id)

    readonly property var pages: ["run", "progress", "results", "history", "compare", "system", "settings"]
    readonly property int currentIndex: Math.max(0, pages.indexOf(section))

    // Which of the two Test pages was shown last.
    property string lastTestSection: "run"
    function rememberTestSection() {
        if (section === "run" || section === "progress")
            lastTestSection = section
    }
    onSectionChanged: rememberTestSection()
    Component.onCompleted: rememberTestSection()

    // Test opens the running screen while there is one to watch.
    function open(tab) {
        navigate(tab !== "test" ? tab : testBusy ? "progress" : lastTestSection)
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        TopBar {
            objectName: "topBar"
            Layout.fillWidth: true
            section: root.section
            powerText: root.powerText
            onActivated: id => root.open(id)
        }
        ColumnLayout {
            id: noticeColumn
            Layout.fillWidth: true
            Layout.fillHeight: false  // empty, it would otherwise take half the window
            Layout.leftMargin: 24
            Layout.rightMargin: 24
            spacing: 8
        }
        StackLayout {
            id: stack
            objectName: "pageStack"
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: root.currentIndex
        }
    }
}
