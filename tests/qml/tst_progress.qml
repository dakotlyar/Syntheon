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
        verify(!findChild(screen, "stopRun").visible)
        verify(!findChild(screen, "viewResults").visible)
        compare(screen.title, "Progress")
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
        verify(findChild(screen, "stopRun").visible)
        compare(findChild(screen, "viewResults").text, "View results so far")
        verify(!findChild(screen, "backToTests").visible)
        compare(screen.title, "Running 2 tests")
        verify(findChild(screen, "queue-gpu") !== null)
        verify(findChild(screen, "queue-ai") !== null)
        compare(AppController.section, "progress")

        // The log fills while it runs.
        tryVerify(function() { return RunController.log.rowCount() > 2 }, 20000)
        verify(findChild(screen, "logView").count > 0)

        // The test name has its own column and isn't repeated in the message.
        const view = findChild(screen, "logView")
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

        finished.wait(60000)
        compare(finished.count, 1)
        verify(!RunController.running)
        verify(!findChild(screen, "stopRun").visible)
        compare(findChild(screen, "viewResults").text, "See results")
        verify(findChild(screen, "backToTests").visible)
        compare(screen.title, "Run of 2 tests")
        compare(findChild(findChild(screen, "queue-gpu"), "state").text, "✓ done")
        compare(findChild(findChild(screen, "queue-ai"), "state").text, "✓ done")
        verify(findChild(findChild(screen, "queue-gpu"), "stage").text.indexOf("Done") === 0)
        verify(!findChild(screen, "restartBanner").visible)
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
        verify(findChild(screen, "queue-gpu") !== null)
        const st = findChild(screen, "queue-gpu").runState; verify(["cancelled", "done", "not_run"].indexOf(st) >= 0, "state was " + st)
    }

    // Phase 4a P10, M8: while a test holds the interface (the GPU test) the
    // screen shows one static card under the queue with the live part; Stop
    // stays visible, enabled and works. Held during a real (slow) stub run.
    function test_5_heldInterfaceShowsTheCard() {
        Fixtures.setStubScale(0.3)
        RunController.clearSelection()
        RunController.toggle("ai")
        const screen = createTemporaryObject(screenComponent, test)
        const finished = createTemporaryObject(spyComponent, test, { target: RunController, signalName: "runFinished" })
        const card = findChild(screen, "heldCard")
        verify(card !== null)
        verify(!card.visible)
        verify(RunController.start())
        tryVerify(function() { return RunController.running && RunController.queue.rowCount() === 1 }, 5000)
        tryVerify(function() { return findChild(screen, "queue-ai").runState === "running" }, 5000)
        Fixtures.holdInterface(true)
        verify(RunController.interfaceHeld)
        verify(card.visible)
        compare(findChild(screen, "heldTitle").text, "AI inference test running")
        compare(findChild(screen, "currentStage").text, "AI inference")  // the log's pill: the test alone while held (the mockup's "GPU")
        const stop = findChild(screen, "stopRun")
        verify(stop.visible && stop.enabled)
        verify(!findChild(screen, "heldPart").visible)  // no part yet
        Fixtures.heldProgress("Geometry · DirectX 12")
        compare(findChild(screen, "heldPart").text, "Now: Geometry · DirectX 12")
        // DEF-4: the row's percentage moves with the part (once per part), and only then: a repeat of the
        // same part, with a new fraction, changes nothing on the card.
        const row = findChild(screen, "queue-ai")
        compare(findChild(row, "state").text, "10%")
        Fixtures.heldProgress("Geometry · DirectX 12", 0.4)
        compare(findChild(row, "state").text, "10%")
        Fixtures.heldProgress("Shading · DirectX 12", 0.6)
        compare(findChild(row, "state").text, "60%")
        compare(findChild(screen, "heldPart").text, "Now: Shading · DirectX 12")
        verify(findChild(row, "stage").text.indexOf("Running in its own window") === 0)
        // The card sits under the queue row, not above it.
        waitForRendering(screen)
        tryVerify(function() { return card.y > findChild(screen, "queueBox").y }, 3000)
        mouseClick(stop)
        finished.wait(30000)
        compare(finished.signalArguments[0][1], "stopped")
        verify(!RunController.interfaceHeld)  // the test finishing lets go
        verify(!card.visible)
        verify(!findChild(screen, "heldPart").visible)
        Fixtures.setStubScale(0.02)
    }
}
