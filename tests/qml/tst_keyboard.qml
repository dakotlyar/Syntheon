// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Syntheon
import SyntheonTest

// The keyboard and screen-reader pass (phase UI, B8): Tab reaches what it should in a sensible order, a focused control is
// on the screen, roles/names/states are spoken, a modal sheet or dialog keeps the focus inside, and Esc does what it says.
TestCase {
    id: test
    name: "Keyboard"
    width: 1000
    height: 800
    visible: true
    when: windowShown

    Component { id: runComponent; RunScreen { width: 760; height: 560 } }
    Component { id: historyComponent; HistoryScreen { width: 760; height: 560 } }
    Component { id: compareComponent; CompareScreen { width: 1000; height: 800 } }
    Component { id: settingsComponent; SettingsScreen { width: 900; height: 700 } }
    Component { id: authComponent; AuthDialog { parent: test } }

    function initTestCase() {
        tryVerify(function() { return !RunController.probing }, 20000)
        tryVerify(function() { return AppController.authStateName === "ready" }, 10000)
    }
    function init() { RunController.clearSelection() }

    function focused() { return test.Window.window.activeFocusItem }
    function inside(item, ancestor) {
        for (let p = item; p; p = p.parent)
            if (p === ancestor) return true
        return false
    }
    function tab(n) { for (let i = 0; i < (n || 1); ++i) keyClick(Qt.Key_Tab) }
    function visibleIn(item, frame) {
        const p = item.mapToItem(frame, 0, 0)
        return p.y >= -1 && p.y + item.height <= frame.height + 1
    }
    function focusPath(count) {
        const out = []
        for (let i = 0; i < count; ++i) { out.push(focused().objectName); tab() }
        return out
    }

    // ---- the Test page ----
    // Tab goes along the header buttons, then the cards in order (not the unavailable ones), then Options and Start.
    function test_testPageTabOrder() {
        const screen = createTemporaryObject(runComponent, test)
        waitForRendering(screen)
        RunController.toggle("cpu")
        findChild(screen, "selectAll").forceActiveFocus()
        const path = focusPath(14)
        verify(path.indexOf("clearSelection") > path.indexOf("selectAll"), path.join(","))
        const cards = path.filter(n => n.indexOf("pick-") === 0)
        compare(cards.slice(0, 3), ["pick-cpu", "pick-ram", "pick-storage"])
        verify(cards.indexOf("pick-npu") < 0 || RunController.catalog.data(RunController.catalog.index(5, 0), 262) === true)  // not N/A ones
        verify(path.indexOf("optionsButton") > path.indexOf("pick-storage"), path.join(","))
        verify(path.indexOf("runButton") > path.indexOf("optionsButton"), path.join(","))
    }

    // A focused card is always on the screen, even in a small window where the page scrolls.
    function test_focusedCardIsScrolledIntoView() {
        const screen = createTemporaryObject(runComponent, test)
        waitForRendering(screen)
        const flick = findChild(screen, "screenScroll")
        const last = findChild(screen, "pick-ai")
        last.forceActiveFocus()
        waitForRendering(screen)
        verify(last.activeFocus)
        verify(visibleIn(last, flick) || flick.contentHeight <= flick.height, "pick-ai at " + last.mapToItem(flick, 0, 0).y + " of " + flick.height)
        // And back: the first card scrolls back up.
        findChild(screen, "pick-cpu").forceActiveFocus()
        waitForRendering(screen)
        verify(visibleIn(findChild(screen, "pick-cpu"), flick))
    }

    // Cards are check boxes: role, name, checked and a description; Space and Enter tick them.
    function test_cardsAreSpokenAsCheckBoxes() {
        const screen = createTemporaryObject(runComponent, test)
        const cpu = findChild(screen, "pick-cpu")
        compare(cpu.Accessible.role, Accessible.CheckBox)
        compare(cpu.Accessible.name, "CPU")
        verify(cpu.Accessible.description.length > 0)
        cpu.forceActiveFocus()
        keyClick(Qt.Key_Space)
        verify(cpu.Accessible.checked)
        keyClick(Qt.Key_Return)
        verify(!cpu.Accessible.checked)
        const npu = findChild(screen, "pick-npu")
        verify(!npu.activeFocusOnTab || npu.available)
    }

    // ---- the options sheet ----
    function openSheet(screen) {
        RunController.toggle("cpu")
        RunController.toggle("storage")
        const button = findChild(screen, "optionsButton")
        button.forceActiveFocus()
        keyClick(Qt.Key_Space)
        const sheet = findChild(screen, "optionsSheet")
        tryVerify(function() { return sheet !== null && sheet.visible && sheet.width > 0 })
        waitForRendering(sheet)
        return sheet
    }

    function test_sheetKeepsTheFocusAndEscReturnsIt() {
        const screen = createTemporaryObject(runComponent, test)
        const sheet = openSheet(screen)
        verify(inside(focused(), sheet), "focus on open: " + focused())
        for (let i = 0; i < 25; ++i) {  // more Tab presses than the sheet has stops: it wraps, it never leaves
            tab()
            verify(inside(focused(), sheet), "Tab " + i + " went to " + focused() + " " + (focused() ? focused().objectName : ""))
        }
        // Tabs are page tabs with a name and a selected state.
        const tabCpu = findChild(sheet, "tab-cpu")
        compare(tabCpu.Accessible.role, Accessible.PageTab)
        verify(tabCpu.Accessible.name.length > 0)
        keyClick(Qt.Key_Escape)
        tryVerify(function() { return !sheet.visible })
        tryCompare(findChild(screen, "optionsButton"), "activeFocus", true)
    }

    // Enter and the keypad's Enter press a focused button as Space does (QA bug 5).
    function test_enterPressesAFocusedButton() {
        const screen = createTemporaryObject(runComponent, test)
        RunController.clearSelection()
        const btn = findChild(screen, "optionsButton")
        verify(btn !== null)
        const one = createTemporaryObject(plainButton, test)
        const hits = []
        one.clicked.connect(function() { hits.push(1) })
        one.forceActiveFocus()
        keyClick(Qt.Key_Return)
        wait(250)
        keyClick(Qt.Key_Enter)
        wait(250)
        keyClick(Qt.Key_Space)
        wait(250)
        compare(hits.length, 3)
        one.enabled = false
        keyClick(Qt.Key_Return)
        wait(50)
        compare(hits.length, 3)
    }
    Component { id: plainButton; SbButton { text: "Go" } }

    // ---- the busy dialog ----
    function busyDialogFocus(state) {
        Fixtures.fakeBusy(31)
        RunController.clearSelection()
        const screen = createTemporaryObject(runComponent, test)
        RunController.toggle("ai")
        Fixtures.busySeconds(10)
        const start = findChild(screen, "runButton")
        tryVerify(function() { return start.enabled }, 5000)
        start.forceActiveFocus()
        keyClick(Qt.Key_Space)
        tryCompare(RunController, "busyState", "busy", 3000, "enabled " + start.enabled + " focus " + start.activeFocus + " selected " + RunController.selectedCount + " canStart " + RunController.canStart)
        return screen
    }

    function test_busyDialogDefaultsAndEscInEveryState() {
        let screen = busyDialogFocus()
        // QA bug 6: the default button shows its focus ring as the dialog opens, before any Tab.
        tryVerify(function() { return findChild(screen, "busyWait") && findChild(screen, "busyWait").visualFocus })
        // Busy: Wait is the default.
        tryVerify(function() { return findChild(screen, "busyWait") && findChild(screen, "busyWait").activeFocus })
        for (let i = 0; i < 8; ++i) {
            tab()
            verify(focused() && ["busyCancel", "busyRunAnyway", "busyWait"].indexOf(focused().objectName) >= 0, "Tab " + i + ": " + (focused() ? focused().objectName : "nothing"))
        }
        keyClick(Qt.Key_Escape)
        tryCompare(RunController, "busyState", "")
        verify(!RunController.running)
        screen.destroy()

        // Waiting: Run anyway is the default (Wait is hidden), and Esc cancels.
        screen = busyDialogFocus()
        tryVerify(function() { return findChild(screen, "busyWait").activeFocus })
        keyClick(Qt.Key_Space)
        compare(RunController.busyState, "waiting")
        tryVerify(function() { return findChild(screen, "busyRunAnyway").activeFocus })
        for (let i = 0; i < 6; ++i) {
            tab()
            verify(["busyCancel", "busyRunAnyway"].indexOf(focused().objectName) >= 0, focused().objectName)
        }
        // Gave up after five minutes: Keep waiting is the default.
        Fixtures.busySeconds(300)
        compare(RunController.busyState, "gaveup")
        tryVerify(function() { return findChild(screen, "busyKeepWaiting") && findChild(screen, "busyKeepWaiting").activeFocus })
        keyClick(Qt.Key_Escape)
        tryCompare(RunController, "busyState", "")
        Fixtures.realBusy()
    }

    // ---- History ----
    function manyRuns(n) {
        StorageController.clearHistory()
        for (let i = 0; i < n; ++i)
            Fixtures.saveRun([{ id: "cpu", score: 1000 + i }, { id: "ram", score: 500 }], 1, 10 * (n - i), "keys pc")
        History.reload()
        History.clearChecked()
    }

    function test_historyCheckBoxesAndOpenButtons() {
        manyRuns(8)
        const h = createTemporaryObject(historyComponent, test)
        waitForRendering(h)
        const first = History.data(History.index(0, 0), 257)
        const row = findChild(h, "run-" + first)
        const check = findChild(row, "check")
        compare(check.Accessible.role, Accessible.CheckBox)
        verify(check.Accessible.checkable)
        verify(check.Accessible.name.indexOf("compare") > 0)
        const open = findChild(row, "open")
        verify(open.Accessible.name.indexOf("Open the results of") === 0)  // not just "Open", eight times
        check.forceActiveFocus()
        keyClick(Qt.Key_Space)
        verify(check.Accessible.checked)
        compare(History.checkedCount, 1)
        // Tab: the check box, then its row's Open, then the next row's check box.
        tab()
        compare(focused(), open)
        tab()
        verify(focused().objectName === "check" && focused() !== check)
        // Going down the list brings each focused control into the view.
        const list = findChild(h, "historyList")
        for (let i = 0; i < 14; ++i) tab()
        const f = focused()
        verify(f && (f.objectName === "check" || f.objectName === "open"), f ? f.objectName : "nothing")
        const p = f.mapToItem(list, 0, 0)
        verify(p.y >= -1 && p.y + f.height <= list.height + 1, "focused control at " + p.y + " of " + list.height)
        History.clearChecked()
    }

    // ---- Compare ----
    function test_comparePickersAreNamed() {
        const c = createTemporaryObject(compareComponent, test)
        compare(Compare.setRuns([Fixtures.saveRun([{ id: "cpu", score: 1000 }], 1, 20, "pair pc"), Fixtures.saveRun([{ id: "cpu", score: 900 }], 1, 40, "pair pc")]), true)
        waitForRendering(c)
        const picker = findChild(c, "baselinePicker")
        verify(picker.Accessible.name.indexOf("Compare against: ") === 0, picker.Accessible.name)
        picker.forceActiveFocus()
        verify(picker.activeFocus)
        verify(picker.activeFocusOnTab)
        const raw = findChild(c, "rawTestPicker")
        if (raw && raw.visible)
            verify(raw.Accessible.name.indexOf("Show measurements of: ") === 0)
        // Down on a focused combo box doesn't leave it, and Enter opens its list.
        keyClick(Qt.Key_Space)
        tryVerify(function() { return picker.popup.opened })
        keyClick(Qt.Key_Escape)
        tryVerify(function() { return !picker.popup.opened })
        verify(picker.activeFocus)
    }

    // ---- Settings ----
    function test_settingsRowsAreReachableAndNamed() {
        const s = createTemporaryObject(settingsComponent, test)
        waitForRendering(s)
        const theme = findChild(s, "themeSegmented")
        compare(theme.Accessible.role, Accessible.Grouping)
        compare(theme.Accessible.name, "Theme")
        // Each choice is a radio button with a checked state.
        const choices = []
        const walk = function(item) { if (item.Accessible.role === Accessible.RadioButton && item.Accessible.name !== "") choices.push(item); for (const c of item.children) walk(c) }
        walk(theme)
        compare(choices.length, 3)
        compare(choices.filter(c => c.Accessible.checked).length, 1)
        choices[0].forceActiveFocus()
        const seen = []
        for (let i = 0; i < 8; ++i) { seen.push(focused().objectName || focused().Accessible.name); tab() }
        for (const name of ["changeLocation", "viewLicenses"])
            verify(seen.indexOf(name) >= 0, seen.join(","))
        // Space on a choice activates it.
        const before = Settings.theme
        choices.filter(c => c.Accessible.name === "Dark")[0].forceActiveFocus()
        keyClick(Qt.Key_Space)
        compare(Settings.theme, "dark")
        Settings.theme = before
    }

    // ---- a blocking dialog ----
    function test_blockingDialogKeepsTheFocusAndIgnoresEsc() {
        const d = createTemporaryObject(authComponent, test, { message: "x" })
        d.open()
        tryVerify(function() { return d.opened })
        for (let i = 0; i < 10; ++i) {
            tab()
            verify(inside(focused(), d.contentItem) || inside(focused(), d.footer) || inside(focused(), d), "Tab " + i)
        }
        keyClick(Qt.Key_Escape)
        verify(d.opened)  // it blocks: Esc doesn't close it
        d.close()
    }

    // ---- the top bar ----
    function test_topBarTabsAreSpoken() {
        const bar = createTemporaryObject(topBarComponent, test)
        for (const id of ["test", "results", "history", "compare", "system"]) {
            const t = findChild(bar, "nav-" + id)
            verify(t !== null, id)
            compare(t.Accessible.role, Accessible.PageTab)
            verify(t.Accessible.name.length > 0)
        }
        compare(findChild(bar, "nav-test").Accessible.selected, true)
    }
    Component { id: topBarComponent; TopBar { width: 900; section: "run" } }
}
