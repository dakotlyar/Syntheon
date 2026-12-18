// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Syntheon
import SyntheonTest

// The Run screen on the real controllers (stubs, probes, selection rules).
TestCase {
    id: test
    name: "RunScreen"
    width: 1000
    height: 900
    visible: true
    when: windowShown

    Component { id: screenComponent; RunScreen { width: 1000; height: 900 } }

    function init() {
        RunController.clearSelection()
        tryVerify(function() { return !RunController.probing }, 20000)
        tryVerify(function() { return AppController.authStateName === "ready" }, 10000)
    }

    function row(screen, id) { return findChild(screen, "pick-" + id) }

    // The options live in a sheet from the run bar: open it before using the tabs.
    function openSheet(screen) {
        mouseClick(findChild(screen, "optionsButton"))
        const sheet = findChild(screen, "optionsSheet")
        tryVerify(function() { return sheet !== null && sheet.visible && sheet.width > 0 })
        // The layout settles on a later frame: the Done button is at the right once it has.
        const done = findChild(sheet, "sheetDone")
        tryVerify(function() { return done.mapToItem(sheet, 0, 0).x > 100 })
        waitForRendering(sheet)
        return sheet
    }

    function test_pickerListsEverySeedTest() {
        const screen = createTemporaryObject(screenComponent, test)
        for (const id of ["cpu", "ram", "storage", "gpu", "ai", "npu", "battery"])
            verify(row(screen, id) !== null, id)
        compare(RunController.catalog.rowCount(), 7)
    }

    function test_tickingShowsOptionTabsAndEstimate() {
        const screen = createTemporaryObject(screenComponent, test)
        compare(findChild(screen, "selectedCount").text, "Pick a test to start")
        RunController.toggle("cpu")
        RunController.toggle("ram")
        waitForRendering(screen)  // layouts settle on the next frame
        verify(findChild(screen, "selectedCount").text.indexOf("2 tests, about ") === 0)
        verify(findChild(screen, "estimate").visible)
        verify(findChild(screen, "estimate").text.length > 0)
        const sheet = openSheet(screen)
        verify(findChild(sheet, "tab-cpu") !== null)
        verify(findChild(sheet, "tab-ram") !== null)
        compare(RunController.activeTab, "ram")  // the newest tick
        tryVerify(function() { return findChild(sheet, "tab-cpu").width > 0 })
        const tabCpu = findChild(sheet, "tab-cpu")
        tryVerify(function() { return tabCpu.mapToItem(sheet, 0, 0).y > 0 })
        mouseClick(tabCpu)
        compare(RunController.activeTab, "cpu")
        verify(RunController.options !== null)
        mouseClick(findChild(sheet, "sheetDone"))
        tryVerify(function() { return !sheet.visible })
        compare(findChild(screen, "runButton").text, "Start")
        verify(findChild(screen, "runButton").enabled)
    }

    // The button sits at the right edge of the pinned run bar, with or without an estimate.
    function test_runButtonAtTheRightEdge() {
        const screen = createTemporaryObject(screenComponent, test)
        const bar = findChild(screen, "runBar")
        const button = findChild(screen, "runButton")
        for (const id of ["", "cpu", "battery"]) {
            if (id !== "")
                RunController.toggle(id)
            waitForRendering(screen)
            tryVerify(function() { return Math.abs(button.mapToItem(bar, button.width, 0).x - (bar.width - 14)) < 1 },
                      2000, "button ends at " + button.mapToItem(bar, button.width, 0).x + " of " + bar.width)
        }
    }

    function test_selectAllSkipsBatteryAndUnavailable() {
        const screen = createTemporaryObject(screenComponent, test)
        mouseClick(findChild(screen, "selectAll"))
        compare(RunController.selectedCount, 5)  // not Battery, not the N/A NPU
        compare(findChild(screen, "runButton").text, "Start")
        mouseClick(findChild(screen, "clearSelection"))
        compare(RunController.selectedCount, 0)
        verify(!findChild(screen, "runButton").enabled)
    }

    function test_batteryRunsAlone() {
        const screen = createTemporaryObject(screenComponent, test)
        RunController.toggle("cpu")
        RunController.toggle("ram")
        mouseClick(row(screen, "battery"))
        compare(RunController.selectedCount, 1)
        verify(RunController.runsAloneSelected)
        compare(findChild(screen, "runButton").text, "Start battery run")
        verify(findChild(screen, "estimate").text.indexOf("battery is empty") >= 0)
        compare(findChild(screen, "selectedCount").text, "Battery run")
        mouseClick(row(screen, "gpu"))  // ticking anything else clears Battery
        compare(RunController.selectedCount, 1)
        verify(!RunController.runsAloneSelected)
    }

    function test_unavailableTestCantBeTicked() {
        const screen = createTemporaryObject(screenComponent, test)
        mouseClick(row(screen, "npu"))
        compare(RunController.selectedCount, 0)
    }

    // An unavailable card's reason (long, with a setup URL) wraps and is never cut off, and the card
    // grows to hold it.
    function test_unavailableReasonWrapsNotElides() {
        const screen = createTemporaryObject(screenComponent, test)
        waitForRendering(screen)
        const npu = row(screen, "npu")
        if (!npu.available) {
            const reason = findChild(npu, "cardStatus")
            verify(reason.text.length > 0)
            compare(reason.elide, Text.ElideNone)
            compare(reason.wrapMode, Text.Wrap)
            verify(reason.mapToItem(npu, 0, reason.height).y <= npu.height)  // inside its card
        }
    }

    // §8: every card says what it measures, or "Checking…" while that is being found out.
    function test_cardsNameTheHardwareOrSayChecking() {
        const screen = createTemporaryObject(screenComponent, test)
        for (const id of ["cpu", "ram", "storage", "gpu", "ai", "battery"])
            verify(findChild(row(screen, id), "cardHardware").text.length > 0, id)
        compare(findChild(row(screen, "ai"), "cardHardware").text, "LLM, vision, speech")
        compare(findChild(row(screen, "battery"), "cardHardware").text, "Runs alone, on battery")
    }

    // AI inference and Battery are placeholders: the cards say so. This is a developer build, so the tests
    // (and the CI smoke run) can still pick them; a released build can't.
    function test_placeholdersSayComingLater() {
        const screen = createTemporaryObject(screenComponent, test)
        compare(findChild(row(screen, "ai"), "cardStatus").text, "Coming later")
        compare(findChild(row(screen, "battery"), "cardStatus").text, "Coming later")
        verify(row(screen, "ai").comingLater)
        verify(!row(screen, "ai").locked)  // developer hooks are on in this build
        mouseClick(row(screen, "ai"))
        compare(RunController.selectedCount, 1)
    }

    // §3.4: a card is a check box with its name, its state and a description (hardware, time, the reason).
    function test_cardsAreCheckBoxesWithADescription() {
        const screen = createTemporaryObject(screenComponent, test)
        const cpu = row(screen, "cpu")
        compare(cpu.Accessible.role, Accessible.CheckBox)
        compare(cpu.Accessible.name, "CPU")
        verify(cpu.Accessible.checkable)
        verify(!cpu.Accessible.checked)
        verify(cpu.Accessible.description.indexOf("cores") >= 0)
        RunController.toggle("cpu")
        verify(cpu.Accessible.checked)
        const npu = row(screen, "npu")
        if (!npu.available)
            verify(npu.Accessible.description.indexOf(npu.unavailableReason) >= 0)
    }

    function test_keyboardTicksACard() {
        const screen = createTemporaryObject(screenComponent, test)
        const cpu = row(screen, "cpu")
        cpu.forceActiveFocus()
        keyClick(Qt.Key_Space)
        compare(RunController.selectedCount, 1)
        keyClick(Qt.Key_Return)
        compare(RunController.selectedCount, 0)
    }

    // The sheet is modal: Esc closes it and the focus goes back to Options.
    function test_optionsSheetIsModalAndReturnsFocus() {
        const screen = createTemporaryObject(screenComponent, test)
        RunController.toggle("cpu")
        const button = findChild(screen, "optionsButton")
        verify(button.enabled)
        button.forceActiveFocus()
        const sheet = openSheet(screen)
        verify(sheet.visible)
        keyClick(Qt.Key_Escape)
        tryVerify(function() { return !sheet.visible })
        tryVerify(function() { return button.activeFocus })
    }

    function test_optionsIsOffUntilATestIsPicked() {
        const screen = createTemporaryObject(screenComponent, test)
        verify(!findChild(screen, "optionsButton").enabled)
        compare(findChild(screen, "estimate").text, "Or press Select all.")
    }

    // The last-run card: the newest run, or a line for the first one.
    function test_lastRunCard() {
        const screen = createTemporaryObject(screenComponent, test)
        const card = findChild(screen, "lastRunCard")
        verify(card !== null)
        if (History.latest.uuid !== undefined) {
            verify(findChild(card, "lastRunWhen").text.length > 0)
            verify(findChild(card, "openLastResults").visible)
        } else {
            verify(findChild(card, "lastRunEmpty").visible)
        }
    }

    // Four across when there is room, three at the smallest window; the reasons never squeeze the grid.
    function test_gridColumnsAndReasonsDoNotSqueezeTheCards() {
        const small = createTemporaryObject(screenComponent, test, { width: 712, height: 560 })
        waitForRendering(small)
        compare(findChild(small, "cardGrid").columns, 3)
        const wide = createTemporaryObject(screenComponent, test, { width: 1000, height: 900 })
        compare(findChild(wide, "cardGrid").columns, 4)
        // Something that blocks Start, at the small size: the box that holds the sentences stays short.
        RunController.toggle("battery")
        Fixtures.setPower(true, true, 100)
        tryVerify(function() { return RunController.problems.length > 0 }, 5000)
        const reasons = findChild(small, "reasons")
        verify(reasons.visible)
        RunController.start()  // refused: its reasons join the list
        waitForRendering(small)
        const column = findChild(small, "reasonsColumn")
        verify(column.implicitHeight > 0)
        compare(reasons.height, Math.min(column.implicitHeight, 48))  // all of it, up to two lines
        // Nothing of the cards shows through under the reasons: the scroll area ends where the footer starts.
        const footer = findChild(small, "screenFooter")
        verify(findChild(small, "screenScroll").mapToItem(small, 0, findChild(small, "screenScroll").height).y <= footer.mapToItem(small, 0, 0).y)
        verify(reasons.height <= 48)
        verify(findChild(small, "screenScroll").height >= 200)
    }

    // The busy-PC check (design §11): the dialog's three states. Start asks only when the PC is busy.
    function test_busyDialogStatesButtonsAndFocus() {
        Fixtures.fakeBusy(31)
        const screen = createTemporaryObject(screenComponent, test)
        RunController.toggle("ai")
        Fixtures.busySeconds(10)
        mouseClick(findChild(screen, "runButton"))
        tryCompare(RunController, "busyState", "busy")
        const dialog = findChild(screen, "busyNumber")
        verify(dialog !== null)
        tryVerify(function() { return findChild(screen, "busyWait") !== null && findChild(screen, "busyWait").visible })
        compare(findChild(screen, "busyNumber").text, "31%")
        verify(findChild(screen, "busyText").text.indexOf("Scores may be lower") === 0)
        verify(findChild(screen, "busyCancel").visible)
        verify(findChild(screen, "busyRunAnyway").visible)
        tryVerify(function() { return findChild(screen, "busyWait").activeFocus })  // Wait is the default
        mouseClick(findChild(screen, "busyWait"))
        compare(RunController.busyState, "waiting")
        compare(findChild(screen, "busyText").text.indexOf("The run starts by itself"), 0)
        verify(!findChild(screen, "busyWait").visible)
        verify(findChild(screen, "busyRunAnyway").primary)
        // Five minutes of it: still busy, with Keep waiting as the default.
        Fixtures.busySeconds(300)
        compare(RunController.busyState, "gaveup")
        verify(findChild(screen, "busyText").text.indexOf("Nothing has started") === 0)
        tryVerify(function() { return findChild(screen, "busyKeepWaiting") !== null && findChild(screen, "busyKeepWaiting").visible })
        // Esc is Cancel: nothing starts, the dialog closes, the busy state is cleared.
        keyClick(Qt.Key_Escape)
        tryCompare(RunController, "busyState", "")
        verify(!RunController.running)
        Fixtures.realBusy()
    }

    // Esc cancels while it waits too: the focused Wait button is hidden then, so focus moves to Run anyway.
    function test_escapeCancelsWhileWaiting() {
        Fixtures.fakeBusy(31)
        const screen = createTemporaryObject(screenComponent, test)
        RunController.toggle("ai")
        Fixtures.busySeconds(10)
        mouseClick(findChild(screen, "runButton"))
        tryCompare(RunController, "busyState", "busy")
        tryVerify(function() { return findChild(screen, "busyWait") !== null && findChild(screen, "busyWait").activeFocus })
        mouseClick(findChild(screen, "busyWait"))
        compare(RunController.busyState, "waiting")
        tryVerify(function() { return findChild(screen, "busyRunAnyway").activeFocus })
        keyClick(Qt.Key_Escape)
        tryCompare(RunController, "busyState", "")
        verify(!RunController.running)
        Fixtures.realBusy()
    }

    function test_noDialogOnAQuietPc() {
        Fixtures.fakeBusy(4)
        const screen = createTemporaryObject(screenComponent, test)
        RunController.toggle("ai")
        Fixtures.busySeconds(10)
        compare(RunController.busyState, "")
        verify(findChild(screen, "busyNumber") === null || !findChild(screen, "busyNumber").visible)
        Fixtures.realBusy()
    }

    // With Storage picked, a busy drive is the reason the dialog gives.
    function test_busyDriveIsNamedInTheDialog() {
        Fixtures.fakeBusy(3, 140)
        const screen = createTemporaryObject(screenComponent, test)
        RunController.toggle("storage")
        Fixtures.busySeconds(10)
        mouseClick(findChild(screen, "runButton"))
        tryCompare(RunController, "busyState", "busy")
        tryVerify(function() { return findChild(screen, "busyNumber") !== null })
        compare(findChild(screen, "busyNumber").text, "140 MB/s")
        verify(findChild(screen, "busyWhat").text.indexOf("drive") >= 0)
        RunController.busyCancel()
        Fixtures.realBusy()
    }

    // The power state is faked (the input only, via Fixtures.setPower), so
    // this is the same on any host; the preconditions come from it as usual.
    function test_batteryPreconditionsBlockStartUntilOverridden_data() {
        return [
            { tag: "on AC", present: true, ac: true, charge: 100, notMet: ["unplugged"] },
            { tag: "on battery, full", present: true, ac: false, charge: 100, notMet: [] },
            { tag: "on battery, low", present: true, ac: false, charge: 40, notMet: ["charged"] },
            { tag: "no battery", present: false, ac: false, charge: -1, notMet: ["battery", "unplugged", "charged"] },
        ]
    }

    function test_batteryPreconditionsBlockStartUntilOverridden(data) {
        Fixtures.setPower(data.present, data.ac, data.charge)
        const screen = createTemporaryObject(screenComponent, test)
        mouseClick(row(screen, "battery"))
        const notMet = function() {
            return RunController.preconditions.filter(p => p.state === "notmet").map(p => p.id).sort()
        }
        tryVerify(function() { return RunController.preconditions.length > 0 }, 5000)
        tryVerify(function() { return notMet().length === data.notMet.length }, 5000)
        compare(notMet(), data.notMet.slice().sort())
        const button = findChild(screen, "runButton")
        if (data.notMet.length === 0) {
            // Nothing NotMet: Start is open without the override.
            tryVerify(function() { return RunController.canStart }, 5000)
            verify(button.enabled)
            verify(findChild(screen, "problem") === null)
        } else {
            // Something NotMet: Start stays blocked...
            verify(!RunController.canStart)
            verify(!button.enabled)
            verify(RunController.problems.length > 0)
            verify(findChild(screen, "problem") !== null)
            // ...until the Phase 1 override clears it.
            RunController.setOption("battery", "override_preconditions", true)
            tryVerify(function() { return RunController.canStart }, 5000)
            verify(button.enabled)
            compare(notMet(), [])
            RunController.setOption("battery", "override_preconditions", false)
        }
    }

    function cleanup() {
        Fixtures.clearPower()
    }

    // A stub's option (Phase 4b: the Storage stub's file size is gone; the AI
    // stub's sub-tests scale its estimate).
    function test_optionChangesTheEstimate() {
        const screen = createTemporaryObject(screenComponent, test)
        RunController.toggle("ai")
        const before = RunController.estimateText
        RunController.setOption("ai", "subtests", ["vision"])  // 1 of 4 sub-tests shortens it
        verify(RunController.estimateText !== before)
        RunController.setOption("ai", "subtests", ["llm", "vision", "imagegen", "speech"])
        compare(RunController.estimateText, before)
    }

    function test_nothingSelectedShowsAHint() {
        const screen = createTemporaryObject(screenComponent, test)
        verify(RunController.tabs.length === 0)
        verify(RunController.options === null)
    }
}
