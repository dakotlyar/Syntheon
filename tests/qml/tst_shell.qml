// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtTest
import Syntheon

// The top bar and the one Test section: which page each tab opens, keyboard
// and screen-reader state, the sizes, and the pinned header and footer.
TestCase {
    id: test
    name: "AppShell"
    width: 1280
    height: 800
    visible: true
    when: windowShown

    Component {
        id: shellComponent
        AppShell {
            id: made
            width: 1100
            height: 720
            powerText: "On AC power"
            onNavigate: id => made.section = id  // as AppController does
            // One child per section, in order; each remembers something the user typed.
            Item { objectName: "page-run"; property string typed: "" }
            Item { objectName: "page-progress" }
            Item { objectName: "page-results" }
            Item { objectName: "page-history"; property string typed: "" }
            Item { objectName: "page-compare" }
            Item { objectName: "page-system" }
            Item { objectName: "page-settings" }
        }
    }
    Component {
        id: frameComponent
        ScreenFrame {
            width: 760
            height: 504  // the minimum window, under the 56 px bar
            title: "A title"
            actions: SbButton { objectName: "stop"; text: "Stop" }
            footer: Box { objectName: "bar"; implicitHeight: 60; Layout.fillWidth: true }
            Item { implicitHeight: 2000; Layout.fillWidth: true }
        }
    }
    Component { id: spyComponent; SignalSpy {} }

    function make(props) {
        const shell = createTemporaryObject(shellComponent, test, props || {})
        waitForRendering(shell)
        return shell
    }
    function nav(shell, id) { return findChild(shell, "nav-" + id) }

    function test_tabsOpenTheirPages() {
        const shell = make()
        const pages = { results: 2, history: 3, compare: 4, system: 5, settings: 6, test: 0 }
        for (const id in pages) {
            mouseClick(nav(shell, id))
            compare(shell.currentIndex, pages[id], id)
        }
        compare(nav(shell, "progress"), null)  // no tab of its own
        compare(nav(shell, "run"), null)
    }

    // With no notice showing, the page starts right under the top bar.
    function test_pageFillsTheWindowUnderTheBar() {
        const shell = make()
        const bar = findChild(shell, "topBar")
        const stack = findChild(shell, "pageStack")
        tryCompare(stack, "y", bar.height)
        compare(stack.height, shell.height - bar.height)
    }

    function test_testOpensTheRunningScreenWhileBusy() {
        const shell = make()
        shell.testBusy = true
        shell.section = "progress"  // a run started
        mouseClick(nav(shell, "history"))
        mouseClick(nav(shell, "test"))
        compare(shell.section, "progress")
        // Even if the picker was the last page shown.
        shell.section = "run"
        mouseClick(nav(shell, "history"))
        mouseClick(nav(shell, "test"))
        compare(shell.section, "progress")
    }

    function test_testOpensWhatWasShownLast() {
        const shell = make()
        shell.section = "progress"  // the finished screen
        mouseClick(nav(shell, "results"))
        mouseClick(nav(shell, "test"))
        compare(shell.section, "progress")
        shell.section = "run"       // "Back to tests"
        mouseClick(nav(shell, "results"))
        mouseClick(nav(shell, "test"))
        compare(shell.section, "run")
    }

    function test_switchingKeepsScreenState() {
        const shell = make()
        findChild(shell, "page-run").typed = "half-typed option"
        mouseClick(nav(shell, "history"))
        mouseClick(nav(shell, "test"))
        compare(findChild(shell, "page-run").typed, "half-typed option")
    }

    function test_selectedStateAndNames() {
        const shell = make()
        const names = { test: "Test", results: "Results", history: "History", compare: "Compare",
                        system: "System", settings: "Settings" }
        for (const section of ["run", "progress", "results", "history", "compare", "system", "settings"]) {
            shell.section = section
            const selected = section === "run" || section === "progress" ? "test" : section
            for (const id in names) {
                compare(nav(shell, id).Accessible.role, Accessible.PageTab)
                compare(nav(shell, id).Accessible.name, names[id])
                compare(nav(shell, id).Accessible.selected, id === selected, id + " on " + section)
            }
        }
    }

    function test_keyboard() {
        const shell = make()
        const spy = createTemporaryObject(spyComponent, test, { target: shell, signalName: "navigate" })
        const order = ["test", "results", "history", "compare", "system", "settings"]
        nav(shell, "test").forceActiveFocus(Qt.TabFocusReason)
        for (let i = 0; i < order.length; ++i) {
            const item = nav(shell, order[i])
            verify(item.activeFocus, order[i])
            verify(findChild(item, "focusRing").visible, order[i])
            keyClick(Qt.Key_Tab)
        }
        nav(shell, "history").forceActiveFocus(Qt.TabFocusReason)
        keyClick(Qt.Key_Return)
        compare(shell.section, "history")
        nav(shell, "compare").forceActiveFocus(Qt.TabFocusReason)
        keyClick(Qt.Key_Space)
        compare(shell.section, "compare")
        nav(shell, "settings").forceActiveFocus(Qt.TabFocusReason)
        keyClick(Qt.Key_Enter)
        compare(shell.section, "settings")
        compare(spy.count, 3)  // once each
    }

    function test_sizes_data() {
        return [{ tag: "1280", w: 1280, power: true }, { tag: "1100", w: 1100, power: true },
                { tag: "760", w: 760, power: false }]
    }
    function test_sizes(data) {
        const shell = make({ width: data.w, powerText: "On battery \u00b7 100%" })
        const bar = findChild(shell, "topBar")
        const power = findChild(shell, "powerText")
        const tabs = findChild(shell, "tabBar")
        const gear = nav(shell, "settings")
        compare(power.visible, data.power)
        const tabsRight = tabs.mapToItem(bar, tabs.width, 0).x
        const rightEdge = data.power ? power.mapToItem(bar, 0, 0).x : gear.mapToItem(bar, 0, 0).x
        verify(tabsRight < rightEdge, "tabs end at " + tabsRight + ", then " + rightEdge)
        verify(gear.mapToItem(bar, gear.width + 4, 0).x <= bar.width)
        // The focus ring of a tab stays inside the bar.
        const first = nav(shell, "test")
        verify(first.mapToItem(bar, 0, -4).y >= 0)
    }

    function test_headerAndFooterStayPut() {
        const frame = createTemporaryObject(frameComponent, test)
        waitForRendering(frame)
        const stop = findChild(frame, "stop")
        const bar = findChild(frame, "bar")
        const flick = findChild(frame, "screenScroll")
        const stopY = stop.mapToItem(frame, 0, 0).y
        const barY = bar.mapToItem(frame, 0, 0).y
        verify(flick.contentHeight > flick.height)
        flick.contentY = flick.contentHeight - flick.height
        compare(stop.mapToItem(frame, 0, 0).y, stopY)
        compare(bar.mapToItem(frame, 0, 0).y, barY)
        verify(stopY >= 0 && barY + bar.height <= frame.height)
        verify(flick.mapToItem(frame, 0, flick.height).y <= barY)
    }
}
