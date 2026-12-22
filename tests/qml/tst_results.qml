// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Syntheon
import SyntheonTest

// Results, Detail (every block type from real stub runs), the Battery tab
// (D4, N4), the Stopped "partial" marker (N2) and View log (D16).
TestCase {
    id: test
    name: "ResultsScreen"
    width: 1000
    height: 1000
    visible: true
    when: windowShown

    Component { id: screenComponent; ResultsScreen { width: 1000; height: 1000 } }
    Component { id: spyComponent; SignalSpy {} }

    function initTestCase() {
        tryVerify(function() { return !RunController.probing }, 20000)
        tryVerify(function() { return AppController.authStateName === "ready" }, 10000)
    }

    function runAndWait(ids, options) {
        RunController.clearSelection()
        for (const id of ids) RunController.toggle(id)
        for (const o of (options || [])) RunController.setOption(o[0], o[1], o[2])
        const spy = createTemporaryObject(spyComponent, test, { target: RunController, signalName: "runFinished" })
        verify(RunController.start())
        spy.wait(60000)
        return spy.signalArguments[0]
    }

    function rowFor(screen, id) { return findChild(screen, "result-" + id) }
    function tick() { waitForRendering(test) }

    // Stubs only (Phase 3 N6): the RAM test is real now. The chart and the
    // KPIs come from Battery's page (test_2). Storage's grid moves to
    // tst_storage_detail (Phase 4b task 12).
    function test_1_summaryRowsAndDetail() {
        Fixtures.setStubScale(0.02)
        runAndWait(["ai", "gpu"])
        const screen = createTemporaryObject(screenComponent, test)
        Results.openRun("")
        tick()
        verify(Results.valid)
        compare(findChild(screen, "overallScore").text, Results.overallText)
        verify(!findChild(screen, "partialMarker").visible)
        verify(!findChild(screen, "statusBadge").visible)
        for (const id of ["ai", "gpu"])
            verify(rowFor(screen, id) !== null, id)
        verify(findChild(rowFor(screen, "ai"), "score").text.length > 0)

        // A row opens that test's detail page; the rail's Results stays selected.
        verify(!Results.detailOpen)
        mouseClick(rowFor(screen, "ai"))
        verify(Results.detailOpen)
        tick()
        compare(Results.detailTitle, "AI inference")
        verify(findChild(screen, "detailPage") !== null)
        compare(Results.detailTabs.length, 2)  // the tests of this run, no Battery yet
        verify(findChild(screen, "dtab-ai") !== null)
        // A chip that takes the keyboard focus draws a ring; the others don't.
        const chip = findChild(screen, "dtab-ai")
        chip.forceActiveFocus(Qt.TabFocusReason)
        verify(chip.visualFocus)
        verify(findChild(chip, "focusRing").visible)
        verify(!findChild(findChild(screen, "dtab-gpu"), "focusRing").visible)
        findChild(screen, "dtab-gpu").forceActiveFocus(Qt.TabFocusReason)
        verify(!findChild(chip, "focusRing").visible)

        // Another tab: the GPU test's detail page.
        mouseClick(findChild(screen, "dtab-gpu"))
        tick()
        compare(Results.detailTestId, "gpu")
        verify(findChild(screen, "kpiValue") !== null)

        mouseClick(findChild(screen, "backToResults"))
        verify(!Results.detailOpen)
    }

    function test_2_batteryTabFromASeparateRun() {
        // A Battery run, then a later standard run: the later run's Detail
        // gets a "Battery" tab labelled as coming from a separate run.
        runAndWait(["battery"], [["battery", "override_preconditions", true], ["battery", "profile", "light"]])
        runAndWait(["ai"])
        const screen = createTemporaryObject(screenComponent, test)
        Results.openRun("")
        tick()
        compare(Results.rows.length, 1)
        const tabs = Results.detailTabs.map(function(t) { return t.id })
        compare(tabs, ["ai", "battery"])
        Results.showDetail("ai")
        tick()
        verify(!findChild(screen, "separateRunNote").visible)
        mouseClick(findChild(screen, "dtab-battery"))
        tick()
        compare(Results.detailTestId, "battery")
        verify(findChild(screen, "separateRunNote").visible)
        verify(findChild(screen, "separateRunNote").text.indexOf("From a separate run") === 0)
        verify(findChild(screen, "separateRunNote").text.indexOf("Light profile") > 0)
        verify(findChild(screen, "chart") !== null)  // the drain curve
        verify(findChild(screen, "chart").points.length > 5)
        verify(findChild(screen, "kpiValue") !== null)
        Results.closeDetail()
        RunController.setOption("battery", "override_preconditions", false)
        RunController.setOption("battery", "profile", "mixed")
    }

    function test_3_viewLogDialog() {
        const screen = createTemporaryObject(screenComponent, test)
        Results.openRun("")
        tick()
        mouseClick(findChild(screen, "viewLog"))
        const copy = findChild(screen, "copyLog")
        tryVerify(function() { return copy !== null && copy.visible }, 5000)
        const view = findChild(screen, "storedLogView")
        tryVerify(function() { return view.count > 0 }, 5000)
        const all = view.count
        const filter = findChild(screen, "logTestFilter")
        filter.chosen("ai")
        verify(view.count > 0 && view.count <= all)
        filter.chosen("ram")  // not in this run's log
        compare(view.count, 0)
        filter.chosen("")
        compare(view.count, all)
        mouseClick(copy)  // copying must not blow up
        keyClick(Qt.Key_Escape)
    }

    // A log dialog open on a live run ("View results so far", then
    // "View log") keeps its lines, and its line count, when the next test
    // finishes and Results updates the run underneath it.
    function test_3b_liveLogSurvivesATestFinishing() {
        Fixtures.setStubScale(0.03)  // gpu (fake) first, ai (stub) second; gpu scales so it must be fast
        RunController.clearSelection()
        for (const id of ["ai", "gpu"]) RunController.toggle(id)
        const finished = createTemporaryObject(spyComponent, test, { target: RunController, signalName: "runFinished" })
        const updated = createTemporaryObject(spyComponent, test, { target: RunController, signalName: "runUpdated" })
        verify(RunController.start())
        tryVerify(function() { return RunController.log.rowCount() > 2 }, 20000)
        Results.openCurrent()
        const screen = createTemporaryObject(screenComponent, test)
        tick()
        mouseClick(findChild(screen, "viewLog"))
        const view = findChild(screen, "storedLogView")
        const lines = findChild(screen, "lineCount")
        tryVerify(function() { return view.count > 0 }, 5000)
        compare(lines.text, view.count + " lines")
        const shown = view.count
        updated.clear()
        updated.wait(30000)  // the next test finished: Results re-set the live run
        tick()
        compare(view.count, shown)
        compare(lines.text, view.count + " lines")
        finished.wait(60000)  // and the stored copy at the end
        tick()
        compare(view.count, shown)
        compare(lines.text, view.count + " lines")
        keyClick(Qt.Key_Escape)
        Fixtures.setStubScale(0.02)
    }

    // Decided 2026-10-17 (Z4): an N/A test's Detail page is the N/A block with
    // the reason, not its normal layout full of dashes; any test, not just NPU.
    function test_3c_notAvailableDetailShowsTheReason() {
        Fixtures.setStubScale(0.02)
        runAndWait(["ai", "gpu"], [["ai", "simulate", "na"]])
        const screen = createTemporaryObject(screenComponent, test)
        Results.openRun("")
        tick()
        Results.showDetail("ai")
        tick()
        const na = findChild(screen, "naStateBlock")
        verify(na !== null && na.visible)
        compare(na.block.title, "AI inference isn't available here")
        verify(na.block.body.indexOf("not available") >= 0, na.block.body)
        compare(Results.detailSubtitle, "Not available on this machine")
        compare(findChild(screen, "kpiValue"), null)  // no empty KPI cards
        // A test that ran keeps its own page.
        Results.showDetail("gpu")
        tick()
        compare(findChild(screen, "naStateBlock"), null)
        RunController.setOption("ai", "simulate", "normal")
    }

    function test_4_stoppedRunShowsPartialMarker() {
        Fixtures.setStubScale(0.03)  // gpu (fake) first, ai (stub) second; gpu scales so it must be fast
        RunController.clearSelection()
        RunController.toggle("ai")
        RunController.toggle("gpu")
        const spy = createTemporaryObject(spyComponent, test, { target: RunController, signalName: "runFinished" })
        verify(RunController.start())
        // Stop once the first test has a score.
        // (StateRole is Qt::UserRole + 4)
        tryVerify(function() { return RunController.queue.rowCount() === 2 && RunController.queue.data(RunController.queue.index(0, 0), 0x0100 + 4) === "done" }, 30000)
        RunController.stop()
        spy.wait(30000)
        compare(spy.signalArguments[0][1], "stopped")
        const screen = createTemporaryObject(screenComponent, test)
        Results.openRun("")
        tick()
        compare(Results.statusLabel, "Stopped")
        verify(findChild(screen, "statusBadge").visible)
        compare(findChild(screen, "statusBadge").text, "Stopped")
        verify(findChild(screen, "partialMarker").visible)  // N2
        verify(findChild(screen, "overallNote").text.indexOf("Partial") === 0)
        // GPU runs first (catalog order, its worker is a fake); AI was either
        // mid-run (Stopped) or never started (Not run).
        verify(["Stopped", "Not run"].indexOf(findChild(rowFor(screen, "ai"), "score").text) >= 0)
        Fixtures.setStubScale(0.02)
    }

    function test_5_noResultsAfterClearHistory() {
        StorageController.clearHistory()
        const screen = createTemporaryObject(screenComponent, test)
        verify(!Results.valid)
        verify(findChild(screen, "emptyState").visible)
        verify(!findChild(screen, "viewLog").visible)
    }

    // The busy-PC line (design §11): the start, and later tests; never "quiet"; older runs show nothing.
    function test_busyLineForTheStartAndLaterTests() {
        const screen = createTemporaryObject(screenComponent, test)
        compare(Results.openRun(Fixtures.saveBusyRun(31, 22)), true)
        tick()
        const note = findChild(screen, "busyNote")
        verify(note.visible)
        compare(findChild(note, "noticeTitle").text, "This PC was busy when the run started (31%)")
        verify(findChild(note, "noticeBody").text.indexOf("Scores may be lower than usual.") === 0)
        verify(findChild(note, "noticeBody").text.indexOf("It was also busy when the GPU test started.") > 0)
        verify(note.text.toLowerCase().indexOf("quiet") < 0)

        // Only the later test was busy.
        compare(Results.openRun(Fixtures.saveBusyRun(4, 40)), true)
        tick()
        compare(findChild(note, "noticeTitle").text, "The PC was busy when GPU started")

        // A run with a record and no busy test, and an older run with neither: no line.
        compare(Results.openRun(Fixtures.saveBusyRun(-1, 3)), true)
        tick()
        verify(!note.visible)
    }

    // ---- the ring and the rows (design §5) ----
    function ids(arcs) { return arcs.map(a => a.testId) }

    function test_ringAllScoredAndItsDescription() {
        const screen = createTemporaryObject(screenComponent, test)
        compare(Results.openRun(Fixtures.saveRun([{ id: "cpu", score: 3000 }, { id: "ram", score: 1000 }], 1, 0, "example pc", true)), true)
        tick()
        compare(Results.ring.kind, "scored")
        compare(ids(Results.ring.arcs), ["cpu", "ram"])
        compare(Results.ring.count, "2 of 2 tests")
        compare(Results.ring.center, "4,000")
        verify(Results.ring.text.indexOf("Overall score 4,000, from 2 of 2 tests.") === 0)
        const ring = findChild(screen, "scoreRing")
        compare(ring.Accessible.name, Results.ring.text)
        compare(findChild(ring, "ringCenter").text, "4,000")
        verify(findChild(ring, "arc-cpu") !== null)
        compare(Results.heading, "Made-up Core 9 9999X")  // the stored snapshot's CPU, tidied
        verify(Results.meta.indexOf("Today") === 0 && Results.meta.indexOf("20 minutes") > 0)
    }

    function test_ringPartialStoppedRun() {
        const screen = createTemporaryObject(screenComponent, test)
        compare(Results.openRun(Fixtures.saveRun([{ id: "cpu", score: 1000 }, { id: "ram", score: 500 },
            { id: "storage", score: -1, status: 3, reason: "The drive stopped responding." },
            { id: "gpu", score: -1, status: 4 }], 2)), true)  // 2 = Stopped
        tick()
        compare(Results.ring.expected, 4)
        compare(Results.ring.scored, 2)
        compare(Results.ring.filled, 135)
        verify(findChild(screen, "partialMarker").visible)
        verify(Results.meta.indexOf("stopped by you") > 0)
        // A row with no score says a word, and why.
        const row = rowFor(screen, "storage")
        compare(findChild(row, "score").text, "Error")
        verify(findChild(row, "rowSecond").text.indexOf("drive stopped responding") >= 0)
        verify(!findChild(row, "rowBar").visible)
    }

    function test_ringNothingScoredAndEmpty() {
        const screen = createTemporaryObject(screenComponent, test)
        compare(Results.openRun(Fixtures.saveRun([{ id: "cpu", score: -1, status: 3 }])), true)
        tick()
        compare(Results.ring.kind, "nothing")
        compare(Results.ring.center, "—")
        compare(Results.ring.caption, "No test gave a score")
        compare(Results.ring.arcs.length, 0)
    }

    function test_ringBatteryRun() {
        const screen = createTemporaryObject(screenComponent, test)
        compare(Results.openRun(Fixtures.saveRun([{ id: "battery", score: 900 }])), true)
        tick()
        compare(Results.ring.kind, "battery")
        compare(Results.ring.arcs.length, 0)
        compare(Results.ring.caption, "Battery life isn't part of the overall score")
    }

    function test_ringGuardWhenTheTotalDisagrees() {
        const screen = createTemporaryObject(screenComponent, test)
        Fixtures.overrideOverall(5000)
        const uuid = Fixtures.saveRun([{ id: "cpu", score: 1000 }, { id: "ram", score: 500 }])
        Fixtures.overrideOverall(-1)
        compare(Results.openRun(uuid), true)
        tick()
        compare(Results.ring.neutral, true)
        compare(Results.ring.arcs.length, 1)
        compare(Results.ring.arcs[0].colorToken, "na")
        verify(Results.ring.text.indexOf("%") < 0)  // no shares are claimed
    }

    function test_tinyShareKeepsItsTrueNumberInTheRow() {
        const screen = createTemporaryObject(screenComponent, test)
        compare(Results.openRun(Fixtures.saveRun([{ id: "cpu", score: 5000 }, { id: "storage", score: 4 }])), true)
        tick()
        verify(Results.ring.arcs[1].sweep >= 3)
        compare(findChild(rowFor(screen, "storage"), "score").text, "4.0")
    }

    // The placeholder's made-up points in an old run: a gray arc and the word "Sample".
    function test_placeholderIsASampleWithAGrayArc() {
        const screen = createTemporaryObject(screenComponent, test)
        compare(Results.openRun(Fixtures.saveRun([{ id: "cpu", score: 1000 }, { id: "ai", score: 772 }])), true)
        tick()
        const row = rowFor(screen, "ai")
        verify(findChild(row, "sampleWord").visible)
        compare(Results.ring.arcs[1].colorToken, "na")
    }

    // The change since the previous run: first result, then a sign, never for the overall.
    function test_changeSincePreviousRun() {
        const screen = createTemporaryObject(screenComponent, test)
        const machine = "change test pc"
        Fixtures.saveRun([{ id: "cpu", score: 1000 }, { id: "ram", score: 1000 }], 2, 90, machine)
        compare(Results.openRun(Fixtures.saveRun([{ id: "cpu", score: 1020 }, { id: "ram", score: 900 }], 2, 30, machine)), true)
        tick()
        compare(findChild(rowFor(screen, "cpu"), "change").text, "+2% vs last")
        compare(findChild(rowFor(screen, "ram"), "change").text, "\u221210% vs last")
        compare(Results.rows[0].changeKind, "muted")
        compare(Results.rows[1].changeKind, "bad")
        // The newest on another machine has nothing to compare with.
        compare(Results.openRun(Fixtures.saveRun([{ id: "cpu", score: 5000 }], 2, 0, "some other pc")), true)
        tick()
        compare(findChild(rowFor(screen, "cpu"), "change").text, "First result")
        verify(findChild(screen, "overallNote").text.indexOf("vs last") < 0)
    }

    // The test page: the score, "weight N%" and the plain names first.
    function test_testPageBreakdownSaysWeight() {
        Fixtures.setStubScale(0.02)
        runAndWait(["gpu"])
        const screen = createTemporaryObject(screenComponent, test)
        Results.openRun("")
        Results.showDetail("gpu")
        tick()
        const card = findChild(screen, "scoreCard")
        verify(card.visible)
        verify(findChild(screen, "detailScore").text.length > 0)
        compare(Results.detailBreakdown.length, 3)
        verify(Results.detailBreakdown[0].weight.indexOf("weight ") === 0)
        verify(findChild(screen, "breakdownCard").visible)
        Results.closeDetail()
    }

    // Bug 1: a long measured value is cut at the end or wrapped, never at the front.
    function test_longBreakdownValueIsNeverCutAtTheFront() {
        Fixtures.setStubScale(0.02)
        runAndWait(["gpu"])
        const screen = createTemporaryObject(screenComponent, test, { width: 760, height: 700 })
        Results.openRun("")
        Results.showDetail("gpu")
        tick()
        const values = []
        const walk = function(item) {
            if (item.objectName === "partValue") values.push(item)
            for (const c of item.children) walk(c)
            if (item.contentItem) walk(item.contentItem)
        }
        walk(screen)
        verify(values.length > 0)
        for (const v of values) {
            compare(v.elide, Text.ElideRight)
            verify(v.width > 0)
            verify(v.text.indexOf("…") !== 0, v.text)
        }
        Results.closeDetail()
    }

    // From Results: the run the person came from is "This run", the older one they tick is the baseline.
    function test_compareFromResultsReadsFromTheOlderRun() {
        const screen = createTemporaryObject(screenComponent, test)
        const older = Fixtures.saveRun([{ id: "cpu", score: 1000 }, { id: "ram", score: 500 }], 1, 300, "path pc")
        const newer = Fixtures.saveRun([{ id: "cpu", score: 1100 }, { id: "ram", score: 450 }], 1, 100, "path pc")
        History.reload()
        compare(Results.openRun(newer), true)
        tick()
        AppController.section = "results"
        mouseClick(findChild(screen, "compareWithAnother"))
        compare(AppController.section, "history")
        History.toggleChecked(older)  // the person ticks an older run
        compare(Compare.setRuns(History.checkedUuids()), true)
        compare(Compare.runs[0].uuid, newer)
        compare(Compare.runs[0].overline, "This run")
        compare(Compare.runs[1].overline, "Baseline")
        compare(Compare.baselineUuid, older)
        const cpu = Compare.scoreRows.filter(r => r.testId === "cpu")[0]
        compare(cpu.cells[0].changeText, "+10%")  // from the older run to this one
        const ram = Compare.scoreRows.filter(r => r.testId === "ram")[0]
        compare(ram.cells[0].changeText, "-10%")
        History.clearChecked()
        AppController.section = "results"
    }

    // "Compare with another run" only opens History with this run ticked.
    function test_compareWithAnotherRunOpensHistoryWithThisRunTicked() {
        const screen = createTemporaryObject(screenComponent, test)
        const uuid = Fixtures.saveRun([{ id: "cpu", score: 1000 }])
        History.reload()
        compare(Results.openRun(uuid), true)
        tick()
        AppController.section = "results"
        mouseClick(findChild(screen, "compareWithAnother"))
        compare(AppController.section, "history")
        compare(History.checkedCount, 1)
        compare(History.checkedUuids(), [uuid])
        History.clearChecked()
        AppController.section = "results"
    }
}
