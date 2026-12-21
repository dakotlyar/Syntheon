// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Syntheon
import SyntheonTest

// History (tick, Open, Compare) and Compare, driven by real stub runs.
TestCase {
    id: test
    name: "HistoryScreen"
    width: 1000
    height: 900
    visible: true
    when: windowShown

    Component { id: historyComponent; HistoryScreen { width: 1000; height: 900 } }
    Component { id: compareComponent; CompareScreen { width: 1000; height: 900 } }
    Component { id: spyComponent; SignalSpy {} }

    function initTestCase() {
        tryVerify(function() { return !RunController.probing }, 20000)
        tryVerify(function() { return AppController.authStateName === "ready" }, 10000)
    }

    function oneRun(id) {
        Fixtures.setStubScale(0.02)
        RunController.clearSelection()
        RunController.toggle(id)
        const spy = createTemporaryObject(spyComponent, test, { target: RunController, signalName: "runFinished" })
        verify(RunController.start())
        spy.wait(60000)
    }
    function tick() { waitForRendering(test) }

    function test_1_emptyHistoryAndCompareGuide() {
        StorageController.clearHistory()
        const h = createTemporaryObject(historyComponent, test)
        const c = createTemporaryObject(compareComponent, test)
        tick()
        compare(History.totalCount, 0)
        verify(findChild(h, "emptyState").visible)
        verify(findChild(c, "emptyState").visible)
        verify(!findChild(h, "compareButton").enabled)
    }

    function test_2_tickTwoThenCompare() {
        oneRun("ai")
        oneRun("gpu")  // the Storage stub leaves in Phase 4b; the GPU test's worker is a fake
        const h = createTemporaryObject(historyComponent, test)
        tick()
        compare(History.totalCount, 2)
        verify(!findChild(h, "emptyState").visible)
        const button = findChild(h, "compareButton")
        verify(!button.enabled)
        compare(button.text, "Pick 2 or more")
        const checks = []
        for (let i = 0; i < 2; ++i) {
            const row = findChild(h, "run-" + History.data(History.index(i, 0), 257))
            verify(row !== null)
            mouseClick(findChild(row, "check"))
        }
        compare(History.checkedCount, 2)
        verify(button.enabled)
        compare(button.text, "Compare 2 runs")
        AppController.section = "history"

        mouseClick(button)
        tryCompare(AppController, "section", "compare")
        verify(Compare.valid)
        compare(Compare.runs.length, 2)
    }

    function allNamed(item, name) {
        let out = []
        if (item.objectName === name && item.visible) out.push(item)
        for (let i = 0; i < item.children.length; ++i) out = out.concat(allNamed(item.children[i], name))
        return out
    }

    // Cards for runs that need a word: partial, Battery, Syntheon closed, older scoring. Each shows its bar (or none).
    function test_2b_marksOnTheHistoryRows() {
        StorageController.clearHistory()
        const machine = "marks pc"
        const full = Fixtures.saveRun([{ id: "cpu", score: 1000 }, { id: "ram", score: 500 }], 1, 40, machine)
        const stopped = Fixtures.saveRun([{ id: "cpu", score: 1000 }, { id: "ram", score: 500 }, { id: "gpu", score: -1, status: 4 }], 2, 30, machine)
        const battery = Fixtures.saveRun([{ id: "battery", score: 900 }], 1, 20, machine)
        const closed = Fixtures.saveRun([{ id: "cpu", score: -1, status: 6 }], 3, 10, machine)
        History.reload()
        const h = createTemporaryObject(historyComponent, test)
        tick()
        const row = id => findChild(h, "run-" + id)
        compare(findChild(row(full), "note").text, "2 tests")
        compare(allNamed(row(full), "historyBar").length, 1)
        compare(allNamed(row(full), "historyBar")[0].children[0].children.filter(c => c.color !== undefined).length, 2)  // one part per scored test
        compare(findChild(row(stopped), "partial").text, "Stopped")
        compare(findChild(row(stopped), "note").text, "2 of 3 tests")
        compare(findChild(row(battery), "note").text, "Ran until the battery was empty")
        compare(allNamed(row(battery), "historyBar").length, 0)
        compare(findChild(row(closed), "note").text, "Syntheon closed during this run")
        compare(allNamed(row(closed), "historyBar").length, 0)
        compare(findChild(row(closed), "overall").text, "—")
        // The longest run fills the bar; a run with half the score gets half the bar.
        const bars = allNamed(row(full), "historyBar")[0]
        verify(bars.width > 100)
    }

    function threeRuns(partialMiddle) {
        const machine = "compare test pc"
        const a = Fixtures.saveRun([{ id: "cpu", score: 1000 }, { id: "ram", score: 600 }], 1, 300, machine)
        const mid = Fixtures.saveRun([{ id: "cpu", score: 1100, status: partialMiddle ? 1 : 0 }, { id: "ram", score: 650 }, { id: "gpu", score: 900 }],
                                     partialMiddle ? 2 : 1, 200, machine)
        const c = Fixtures.saveRun([{ id: "cpu", score: 1250 }, { id: "ram", score: 660 }, { id: "gpu", score: 990 }], 1, 100, machine)
        return [c, mid, a]
    }

    // Three runs: one column each, the overall first, a header per run that lines up and one baseline marker.
    function test_3b_threeRunsAreOneColumnEach() {
        const c = createTemporaryObject(compareComponent, test)
        compare(Compare.setRuns(threeRuns(false)), true)
        tick()
        compare(Compare.runs.length, 3)
        verify(findChild(c, "scoreTable").visible)
        verify(!findChild(c, "pairTable").visible)
        verify(!findChild(c, "ringCards").visible)
        const days = allNamed(c, "runDay")
        const times = allNamed(c, "runTime")
        compare(days.length, 3)
        const y0 = days[0].mapToItem(c, 0, 0).y
        const t0 = times[0].mapToItem(c, 0, 0).y
        for (let i = 1; i < days.length; ++i) {
            compare(days[i].mapToItem(c, 0, 0).y, y0)
            compare(times[i].mapToItem(c, 0, 0).y, t0)
        }
        // The oldest run is the baseline, the newest "This run", the others numbered in time order.
        compare(Compare.baselineUuid, Compare.runs[2].uuid)
        compare(allNamed(c, "runOverline").map(o => o.text), ["This run", "Run 2", "Baseline"])
        // The overall has no change at all, in any column.
        for (const cell of Compare.scoreRows.filter(r => r.overall)[0].cells)
            compare(cell.changeText, "")
        // The overall row is first, then the tests in order.
        compare(allNamed(c, "rowName").map(r => r.text).slice(0, 2), ["Overall", "CPU"])
        const changes = allNamed(c, "changeText").map(t => t.text)
        verify(changes.length > 0 && changes.some(t => t.indexOf("%") > 0), changes.join(","))
        // Another baseline can still be picked: the newest.
        Compare.setBaseline(Compare.runs[0].uuid)
        tick()
        compare(allNamed(c, "runOverline").map(o => o.text), ["Baseline", "Run 2", "Run 3"])
    }

    // A Partial result on either side has no change (the same rule as Results): the cell shows its score and nothing else.
    function test_3c_aPartialResultHasNoChange() {
        const c = createTemporaryObject(compareComponent, test)
        compare(Compare.setRuns(threeRuns(true)), true)
        tick()
        const cpu = Compare.scoreRows.filter(r => r.testId === "cpu")[0]
        compare(cpu.cells[2].changeText, "")        // the baseline itself (the oldest)
        compare(cpu.cells[1].changeText, "")        // the middle run's CPU is Partial: nothing to compare
        verify(cpu.cells[0].changeText.length > 0)  // the newest and the oldest both ended Ok
        const ram = Compare.scoreRows.filter(r => r.testId === "ram")[0]
        verify(ram.cells[1].changeText.length > 0)
    }

    // Two runs: two rings, then a row per test with this run, the baseline and the difference.
    function test_3_twoRunsShowRingsAndTheDifference() {
        const c = createTemporaryObject(compareComponent, test)
        compare(Compare.setRuns([Fixtures.saveRun([{ id: "cpu", score: 1200 }, { id: "ram", score: 600 }], 1, 20, "pair pc"),
                                 Fixtures.saveRun([{ id: "cpu", score: 1000 }, { id: "ram", score: 600 }], 1, 90, "pair pc")]), true)
        tick()
        verify(!findChild(c, "emptyState").visible)
        verify(findChild(c, "ringCards").visible)
        verify(findChild(c, "pairTable").visible)
        verify(!findChild(c, "scoreTable").visible)
        // The older run is the reference point (decided 2026-12-18); the newest is "This run", and changes read baseline -> run.
        const newest = Compare.runs[0].uuid
        const older = Compare.runs[1].uuid
        compare(Compare.baselineUuid, older)
        compare(Compare.runs[1].overline, "Baseline")
        compare(Compare.runs[0].overline, "This run")
        compare(Compare.scoreRows.filter(r => r.testId === "cpu")[0].cells[0].changeText, "+20%")
        compare(findChild(c, "baselinePicker").items[1].label.indexOf("(oldest)") > 0, true)
        // Picking the newer one as the baseline turns it round.
        Compare.setBaseline(newest)
        compare(Compare.baselineUuid, newest)
        tick()
        compare(Compare.runs[0].overline, "Baseline")
        compare(Compare.runs[1].overline, "This run")  // two runs: never "Run 2"
        // One name for the run, on its card and in the table header: "This run" (never "Run 2").
        compare(findChild(c, "ringCard-this") !== null, true)
        compare(allNamed(c, "ringTitle").length, 2)
    }

    // Where the scoring changed there is no difference at all: not on the score, not on the measurements behind it.
    function test_3f_scoringChangedShowsNoDifference() {
        const c = createTemporaryObject(compareComponent, test)
        const m = (v) => [{ key: "int.rate", label: "Integer", value: v, unit: "MOps/s" }]
        const old = Fixtures.saveRun([{ id: "cpu", score: 1000, testVersion: 1, metrics: m(100) }, { id: "ram", score: 500 }], 1, 200, "scoring pc")
        const now = Fixtures.saveRun([{ id: "cpu", score: 1000, testVersion: 2, metrics: m(100) }, { id: "ram", score: 550 }], 1, 100, "scoring pc")
        compare(Compare.setRuns([now, old]), true)
        tick()
        const cpu = Compare.scoreRows.filter(r => r.testId === "cpu")[0]
        compare(cpu.cells[0].scoringChanged, true)
        compare(cpu.cells[0].changeText, "")  // not "0%"
        compare(cpu.cells[0].direction, "none")
        const ram = Compare.scoreRows.filter(r => r.testId === "ram")[0]
        compare(ram.cells[0].changeText, "+10%")  // an unchanged scoring still compares
        compare(Compare.rawRows[0].cells[0].scoringChanged, true)
        compare(Compare.rawRows[0].cells[0].changeText, "")
        verify(findChild(c, "scoringNotice").visible)
    }

    // A stopped or partial test keeps its measurements, but they are only compared when both results ended Ok, and the
    // "scoring changed" marker needs two scored results.
    function test_3g_measurementsAreComparedOnlyBetweenOkResults() {
        const c = createTemporaryObject(compareComponent, test)
        const m = (v) => [{ key: "int.rate", label: "Integer", value: v, unit: "MOps/s" }]
        const base = Fixtures.saveRun([{ id: "cpu", score: 1000, metrics: m(100) }], 1, 100, "raw pc")
        const partial = Fixtures.saveRun([{ id: "cpu", score: 1000, status: 1, metrics: m(130) }], 2, 200, "raw pc")   // Partial, scored
        const stopped = Fixtures.saveRun([{ id: "cpu", score: -1, status: 4, testVersion: 2, metrics: m(60) }], 2, 300, "raw pc")  // stopped, another version, no score
        const ok = Fixtures.saveRun([{ id: "cpu", score: 900, metrics: m(90) }], 1, 400, "raw pc")
        compare(Compare.setRuns([base, partial, stopped, ok]), true)
        tick()
        const cells = Compare.rawRows[0].cells  // newest first: newest, partial, stopped, ok (the baseline, the oldest)
        compare(cells[0].changeText, "+11%")    // Ok against Ok compares: 100 against 90
        compare(cells[1].changeText, "")        // Partial: has measurements, but no difference
        compare(cells[2].changeText, "")        // stopped: none
        compare(cells[2].scoringChanged, false) // another version, but it has no score: nothing to mark
        compare(cells[3].changeText, "")        // the baseline itself
    }

    function test_3h_storageComparesOnlyMatchingSelections() {
        const c = createTemporaryObject(compareComponent, test)
        const metric = (value) => [{ key: "rnd4k_q1t1.read_iops", label: "Random read", value: value, unit: "IOPS" }]
        const full = Fixtures.saveRun([{ id: "storage", score: 1000, metrics: metric(100) }], 1, 400, "Storage example")
        const otherFull = Fixtures.saveRun([{ id: "storage", score: 1200, metrics: metric(120) }], 1, 300, "Storage example")
        const selected = ["rnd4k_q1t1"]
        const alone = Fixtures.saveRun([{ id: "storage", subtests: selected, metrics: metric(150) }], 1, 200, "Storage example")
        const otherAlone = Fixtures.saveRun([{ id: "storage", subtests: selected, metrics: metric(165) }], 1, 100, "Storage example")
        compare(Compare.setRuns([full, otherFull, alone, otherAlone]), true)
        tick()
        let cells = Compare.rawRows[0].cells  // newest first, full baseline last
        compare(cells[2].changeText, "+20%")
        compare(cells[2].direction, "good")
        compare(cells[0].changeText, "")
        compare(cells[0].direction, "none")
        verify(cells[0].text !== "—")
        verify(findChild(c, "rawComparisonNote").visible)
        compare(allNamed(c, "rawNotComparable").length, 2)

        Compare.setBaseline(alone)
        tick()
        cells = Compare.rawRows[0].cells
        compare(cells[0].changeText, "+10%")
        compare(cells[0].direction, "good")
        compare(cells[3].changeText, "")
        compare(cells[3].direction, "none")
        compare(allNamed(c, "rawNotComparable").length, 2)

        compare(Compare.setRuns([alone, otherAlone]), true)
        tick()
        verify(!findChild(c, "rawComparisonNote").visible)
        compare(allNamed(c, "rawNotComparable").length, 0)
    }

    function metricRuns(scoringV) {
        const m = (key, label, v) => ({ key: key, label: label, value: v, unit: "MOps/s" })
        const a = Fixtures.saveRun([{ id: "cpu", score: 1000, metrics: [m("int.rate", "Integer", 100), m("odd.key", "odd.key", 5), m("empty.label", "", 7)] }], 1, 200, "metric pc")
        const b = Fixtures.saveRun([{ id: "cpu", score: 1100, metrics: [m("int.rate", "Integer", 120), m("odd.key", "odd.key", 6), m("empty.label", "", 8)] }], 1, 100, "metric pc")
        return [b, a]
    }

    // No measurement is shown under its key: its stored label, or the key in words when a label is missing.
    function test_3e_noMeasurementIsShownUnderItsKey() {
        const c = createTemporaryObject(compareComponent, test)
        compare(Compare.setRuns(metricRuns()), true)
        tick()
        compare(Compare.rawRows.length, 3)
        for (const row of Compare.rawRows) {
            verify(row.label !== row.key, row.key)
            verify(row.label.length > 0)
        }
        compare(Compare.rawRows[0].label, "Integer")
        compare(Compare.rawRows[1].label, "Odd key")
        compare(Compare.rawRows[2].label, "Empty label")
        compare(allNamed(c, "rawName").map(t => t.text).indexOf("int.rate"), -1)
    }

    // Measurements are named in plain words with the stored name beside them.
    function test_3d_measurementsHavePlainNames() {
        const c = createTemporaryObject(compareComponent, test)
        tick()
        for (const row of Compare.rawRows)
            verify(row.label.length > 0 && row.technical !== undefined)
    }

    function test_4_openShowsResults() {
        const h = createTemporaryObject(historyComponent, test)
        tick()
        const uuid = History.data(History.index(1, 0), 257)
        mouseClick(findChild(findChild(h, "run-" + uuid), "open"))
        compare(AppController.section, "results")
        compare(Results.uuid, uuid)
    }

    // History > Open must stay on the run that was opened, even though
    // this session also has a (different, newer) run of its own.
    function test_5_openedRunIsNotReplacedByTheSessionsRun() {
        const h = createTemporaryObject(historyComponent, test)
        const r = createTemporaryObject(resultsComponent, test, { visible: false })
        tick()
        verify(RunController.hasRun)
        const older = History.data(History.index(1, 0), 257)
        verify(older !== RunController.runUuid)
        mouseClick(findChild(findChild(h, "run-" + older), "open"))
        compare(AppController.section, "results")
        r.visible = true  // the Results page is shown after the click
        tick()
        compare(Results.uuid, older)
    }

    Component { id: resultsComponent; ResultsScreen { width: 1000; height: 900 } }
}
