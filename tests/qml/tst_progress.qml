// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Syntheon
import SyntheonTest

// The Progress screen on a real (fast) stub run.
TestCase {
    id: test
    name: "ProgressScreen"
    width: 1000
    height: 900
    visible: true
    when: windowShown

    Component { id: screenComponent; ProgressScreen { width: 1000; height: 900 } }
    Component { id: spyComponent; SignalSpy {} }

    function initTestCase() {
        tryVerify(function() { return !RunController.probing }, 20000)
        tryVerify(function() { return AppController.authStateName === "ready" }, 10000)
    }

    // The first test in the process: nothing has run yet.
    function test_1_emptyStateBeforeAnyRun() {
        const screen = createTemporaryObject(screenComponent, test)
        verify(!RunController.hasRun)
        verify(findChild(screen, "emptyState").visible)
        verify(!findChild(screen, "queueBox").visible)
        verify(!findChild(screen, "segments").visible)
        verify(!findChild(screen, "toggleLog").visible)
        verify(!findChild(screen, "nowLine").visible)
        verify(!findChild(screen, "stopRun").visible)
        verify(!findChild(screen, "viewResults").visible)
        compare(screen.title, "Progress")
        // The words of the Test page (B5): the old "Run tests" screen is gone.
        compare(findChild(screen, "emptyText").text, "Pick tests on the Test page and start them. Progress, a live log and the Stop button appear here.")
        compare(findChild(screen, "goToTest").text, "Go to the Test page")
    }

    function test_2_aRunShowsQueueLogAndStop() {
        RunController.clearSelection()
        RunController.toggle("gpu")
        RunController.toggle("ai")  // the Storage stub leaves in Phase 4b; the GPU test's worker is a fake
        const screen = createTemporaryObject(screenComponent, test)
        const finished = createTemporaryObject(spyComponent, test, { target: RunController, signalName: "runFinished" })
        verify(RunController.start())
        waitForRendering(screen)

        verify(RunController.running)
        verify(!findChild(screen, "emptyState").visible)
        verify(findChild(screen, "queueBox").visible)
        verify(findChild(screen, "segments").visible)
        verify(findChild(screen, "stopRun").visible)
        compare(findChild(screen, "viewResults").text, "View results so far")
        verify(!findChild(screen, "backToTests").visible)
        compare(screen.title, RunController.timeLeftText)
        verify(screen.title.length > 0)
        verify(screen.subtitle.indexOf("leave the PC alone") >= 0, screen.subtitle)
        verify(findChild(screen, "queue-gpu") !== null)
        verify(findChild(screen, "queue-ai") !== null)
        compare(AppController.section, "progress")

        // The log is made only when asked for.
        compare(findChild(screen, "logView"), null)

        finished.wait(60000)
        compare(finished.count, 1)
        verify(!RunController.running)
        verify(!findChild(screen, "stopRun").visible)
        verify(!findChild(screen, "nowLine").visible)
        compare(findChild(screen, "viewResults").text, "See results")
        verify(findChild(screen, "backToTests").visible)
        compare(screen.title, "All done")
        verify(screen.subtitle.indexOf("2 tests in ") === 0, screen.subtitle)
        for (const id of ["gpu", "ai"]) {
            const row = findChild(screen, "queue-" + id)
            compare(row.runState, "done")
            compare(findChild(row, "state").text, row.score.length > 0 ? row.score : "Done")
            verify(!findChild(row, "reason").visible)
        }
        verify(!findChild(screen, "restartBanner").visible)

        // The log, opened after the run: every line is there.
        waitForRendering(screen)  // the header's buttons have just changed
        mouseClick(findChild(screen, "toggleLog"))
        const view = findChild(screen, "logView")
        verify(view !== null)
        verify(RunController.log.rowCount() > 2)
        tryVerify(function() { return view.count > 0 }, 5000)

        // The test name has its own column and isn't repeated in the message.
        waitForRendering(screen)
        let checked = 0
        for (let i = 0; i < view.contentItem.children.length; ++i) {
            const row = view.contentItem.children[i]
            const name = findChild(row, "logTest")
            const body = findChild(row, "logBody")
            if (!name || !body || name.text.length === 0)
                continue
            verify(body.x >= name.x + name.width, "message overlaps the name column")
            verify(body.text.indexOf(name.text + ":") !== 0, "the message repeats the test name: " + body.text)
            ++checked
        }
        verify(checked > 0, "no log line with a test name was rendered")
    }

    function test_3_viewResultsNavigates() {
        const screen = createTemporaryObject(screenComponent, test)
        AppController.section = "progress"
        mouseClick(findChild(screen, "viewResults"))
        compare(AppController.section, "results")
        AppController.section = "progress"
        mouseClick(findChild(screen, "backToTests"))
        compare(AppController.section, "run")
    }

    function test_4_stopRun() {
        // Stop mid-run: the run is saved as Stopped (D3) and the row says so.
        RunController.clearSelection()
        RunController.toggle("gpu")
        RunController.toggle("ai")
        const screen = createTemporaryObject(screenComponent, test)
        const finished = createTemporaryObject(spyComponent, test, { target: RunController, signalName: "runFinished" })
        RunController.setOption("ai", "simulate", "normal")
        verify(RunController.start())
        waitForRendering(screen)
        tryVerify(function() { return findChild(screen, "stopRun").visible }, 5000)
        mouseClick(findChild(screen, "stopRun"))
        finished.wait(30000)
        compare(finished.signalArguments[0][1], "stopped")
        compare(screen.title, "Stopped")
        verify(findChild(screen, "queue-gpu") !== null)
        const st = findChild(screen, "queue-gpu").runState; verify(["cancelled", "done", "not_run"].indexOf(st) >= 0, "state was " + st)
    }

    // Phase 4a P10, M8: while a test holds the interface (the GPU test) the
    // live card is one static card with the live part; Stop stays visible,
    // enabled and works. Held during a real (slow) stub run.
    function test_5_heldInterfaceShowsTheCard() {
        Fixtures.setStubScale(0.3)
        RunController.clearSelection()
        RunController.toggle("ai")
        const screen = createTemporaryObject(screenComponent, test)
        const finished = createTemporaryObject(spyComponent, test, { target: RunController, signalName: "runFinished" })
        verify(RunController.start())
        tryVerify(function() { return RunController.running && RunController.queue.rowCount() === 1 }, 5000)
        tryVerify(function() { return findChild(screen, "queue-ai").runState === "running" }, 5000)
        const card = findChild(screen, "heldCard")
        verify(card !== null)
        verify(!card.visible)
        Fixtures.holdInterface(true)
        verify(RunController.interfaceHeld)
        verify(card.visible)
        compare(findChild(screen, "heldTitle").text, "AI inference test running")
        verify(!findChild(screen, "nowLine").visible)
        verify(!findChild(screen, "toggleLog").enabled)
        const stop = findChild(screen, "stopRun")
        verify(stop.visible && stop.enabled)
        verify(!findChild(screen, "heldPart").visible)  // no part yet
        Fixtures.heldProgress("Geometry · DirectX 12")
        compare(findChild(screen, "heldPart").text, "Now: Geometry · DirectX 12")
        // DEF-4: the row's percentage moves with the part (once per part), and only then: a repeat of the
        // same part, with a new fraction, changes nothing on the card.
        const row = findChild(screen, "queue-ai")
        compare(findChild(row, "state").text, "Running · 10%")
        Fixtures.heldProgress("Geometry · DirectX 12", 0.4)
        compare(findChild(row, "state").text, "Running · 10%")
        Fixtures.heldProgress("Shading · DirectX 12", 0.6)
        compare(findChild(row, "state").text, "Running · 60%")
        compare(findChild(screen, "heldPart").text, "Now: Shading · DirectX 12")
        // Held still: log lines that arrive are kept for later, and not one frame is drawn.
        Fixtures.logLines(20)
        Fixtures.muteRun(true)
        const frames = createTemporaryObject(spyComponent, test, { target: screen.Window.window, signalName: "frameSwapped" })
        verify(frames.valid)
        wait(1000)  // the spy is an item too: making it draws one frame
        frames.clear()
        wait(2500)
        const drawn = frames.count
        Fixtures.muteRun(false)
        compare(drawn, 0)
        mouseClick(stop)
        finished.wait(30000)
        compare(finished.signalArguments[0][1], "stopped")
        verify(!RunController.interfaceHeld)  // the test finishing lets go
        verify(!card || !card.visible)
        Fixtures.setStubScale(0.02)
    }

    function startSlowRun(screen) {
        Fixtures.setStubScale(1)
        RunController.clearSelection()
        RunController.toggle("ai")
        verify(RunController.start())
        tryVerify(function() { return findChild(screen, "queue-ai") !== null
                                      && findChild(screen, "queue-ai").runState === "running" }, 5000)
    }

    function stopSlowRun() {
        const finished = createTemporaryObject(spyComponent, test, { target: RunController, signalName: "runFinished" })
        RunController.stop()
        finished.wait(30000)
        Fixtures.setStubScale(0.02)
    }

    function test_6_noChartWithoutData() {
        const screen = createTemporaryObject(screenComponent, test)
        startSlowRun(screen)
        waitForRendering(screen)
        // Nothing measured: the stage and the steps, no chart and no values.
        compare(findChild(screen, "liveChart"), null)
        verify(findChild(screen, "stageSteps").visible)
        verify(!findChild(screen, "readings").visible)
        verify(!findChild(screen, "liveValue").visible)
        compare(findChild(screen, "liveName").text, "AI inference")

        Fixtures.liveValue("telemetry.clock", "Clock", 4700, "MHz", 1)
        const chart = findChild(screen, "liveChart")
        verify(chart !== null)
        compare(chart.points.length, 1)
        verify(!chart.activeFocusOnTab)
        verify(!chart.interactive)
        compare(findChild(screen, "liveValue").text, "4.7")
        compare(findChild(screen, "liveUnit").text, "GHz")
        verify(!findChild(screen, "stageSteps").visible)

        Fixtures.liveValue("seq.read", "Sequential read", 7012, "MB/s")
        tryVerify(function() { return findChild(screen, "liveChart") === null })
        verify(findChild(screen, "readings").visible)
        verify(findChild(screen, "reading-seq.read") !== null)
        stopSlowRun()
    }

    // Plain names first, the technical name small beside them (display only; the stored label is unchanged).
    function test_6a_plainNamesWithTheTechnicalOneBeside() {
        const screen = createTemporaryObject(screenComponent, test)
        startSlowRun(screen)
        Fixtures.liveValue("seq1m_q8t1.read", "Seq 1M Q8T1 read", 3200, "MB/s")
        tryVerify(function() { return findChild(screen, "reading-seq1m_q8t1.read") !== null })
        const reading = findChild(screen, "reading-seq1m_q8t1.read")
        compare(findChild(reading, "readingTechnical").text, "Seq 1M Q8T1 read")
        compare(reading.Accessible.name, "Sequential, 8 at once · read speed (Seq 1M Q8T1 read), 3,200 MB/s")
        // A name that is already plain has no technical part beside it.
        Fixtures.liveValue("seq.read", "Sequential read", 7012, "MB/s")
        verify(!findChild(findChild(screen, "reading-seq.read"), "readingTechnical").visible)
        stopSlowRun()
    }

    function test_6b_stepOutcomesAndTheChartsStep() {
        const screen = createTemporaryObject(screenComponent, test)
        startSlowRun(screen)
        tryVerify(function() { return RunController.stepNumber === 1 && findChild(screen, "step") !== null }, 5000)
        const row = findChild(screen, "step")
        Fixtures.endStep("ai", 0, 3)  // Error
        tryVerify(function() { return findChild(screen, "stepWord").visible })
        compare(findChild(screen, "stepWord").text, "Error")
        verify(findChild(screen, "stepIcon").path.indexOf("M3 8.5") !== 0, "a failed step has a check mark")

        // A chart measured after that step ended carries no step.
        Fixtures.liveValue("telemetry.clock", "Clock", 4700, "MHz", 1)
        verify(findChild(screen, "liveCaption").text.indexOf("step") < 0, findChild(screen, "liveCaption").text)
        stopSlowRun()
    }

    function test_7_logToggle() {
        const screen = createTemporaryObject(screenComponent, test)
        startSlowRun(screen)
        const button = findChild(screen, "toggleLog")
        compare(button.text, "Show log")
        mouseClick(button)
        compare(button.text, "Hide log")
        tryVerify(function() { return findChild(screen, "liveCard") === null })
        const view = findChild(screen, "logView")
        // Thousands of lines, but rows only for the ones in view.
        Fixtures.logLines(4000)
        tryVerify(function() { return view.count >= 4000 }, 5000)
        waitForRendering(screen)
        verify(view.contentItem.children.length < 100, "rows: " + view.contentItem.children.length)
        mouseClick(button)
        tryVerify(function() { return findChild(screen, "logView") === null })
        verify(findChild(screen, "liveCard") !== null)
        stopSlowRun()
    }

    ListModel {
        id: queueStates
        ListElement { testId: "s0"; name: "A"; colorToken: "t-cpu"; runState: "queued"; fraction: 0; stage: "Queued"; score: "" }
        ListElement { testId: "s1"; name: "B"; colorToken: "t-ram"; runState: "running"; fraction: 0.62; stage: "x"; score: "" }
        ListElement { testId: "s2"; name: "C"; colorToken: "t-sto"; runState: "done"; fraction: 1; stage: "Done · 3:02"; score: "1,284" }
        ListElement { testId: "s3"; name: "D"; colorToken: "t-gpu"; runState: "na"; fraction: 0; stage: "No supported GPU was found."; score: "" }
        ListElement { testId: "s4"; name: "E"; colorToken: "t-ai"; runState: "error"; fraction: 0.3; stage: "The drive stopped responding."; score: "" }
        ListElement { testId: "s5"; name: "F"; colorToken: "t-npu"; runState: "cancelled"; fraction: 0.3; stage: "Stopped · 1:38"; score: "" }
        ListElement { testId: "s6"; name: "G"; colorToken: "t-bat"; runState: "timed_out"; fraction: 0.3; stage: "Exceeded its time limit of 60 s"; score: "" }
        ListElement { testId: "s7"; name: "H"; colorToken: "t-cpu"; runState: "interrupted"; fraction: 0.3; stage: "Interrupted"; score: "" }
        ListElement { testId: "s8"; name: "I"; colorToken: "t-ram"; runState: "not_run"; fraction: 0; stage: "Not run"; score: "" }
    }
    Component { id: queueComponent; RunQueue { width: 400; model: queueStates } }

    function test_8_queueHasNineStates() {
        const queue = createTemporaryObject(queueComponent, test)
        waitForRendering(queue)
        const words = ["Waiting", "Running · 62%", "1,284", "N/A", "Error", "Stopped", "Timed out", "Interrupted", "Not run"]
        const reasons = ["", "", "", "No supported GPU was found.", "The drive stopped responding.", "",
                         "Exceeded its time limit of 60 s", "Interrupted", ""]
        const icons = []
        for (let i = 0; i < words.length; ++i) {
            const row = findChild(queue, "queue-s" + i)
            compare(findChild(row, "state").text, words[i])
            const reason = findChild(row, "reason")
            compare(reason.visible, reasons[i].length > 0)
            if (reason.visible)
                compare(reason.text, reasons[i])
            const path = findChild(row, "stateIcon").path
            verify(icons.indexOf(path) < 0, "two states share an icon: " + i)
            icons.push(path)
            verify(row.Accessible.name.indexOf(row.name + ", ") === 0)
        }
    }

    Component {
        id: shellComponent
        AppShell {
            width: 760
            height: 560
            section: "progress"
            Item {}
            ProgressScreen {}
        }
    }

    function test_9_stopReachableAtTheSmallestSize() {
        const shell = createTemporaryObject(shellComponent, test)
        startSlowRun(shell)
        Fixtures.liveValue("telemetry.clock", "Clock", 4700, "MHz", 1)
        waitForRendering(shell)
        const stop = findChild(shell, "stopRun")
        const flick = findChild(findChild(shell, "pageStack"), "screenScroll")
        verify(flick.contentHeight > flick.height, "the page scrolls")
        for (const y of [0, flick.contentHeight - flick.height]) {
            flick.contentY = y
            const at = stop.mapToItem(shell, 0, 0)
            verify(at.x >= 0 && at.x + stop.width <= 760, "x " + at.x)
            verify(at.y >= 0 && at.y + stop.height <= 560, "y " + at.y)
        }
        const finished = createTemporaryObject(spyComponent, test, { target: RunController, signalName: "runFinished" })
        mouseClick(stop)
        finished.wait(30000)
        compare(finished.signalArguments[0][1], "stopped")
        Fixtures.setStubScale(0.02)
    }
}
