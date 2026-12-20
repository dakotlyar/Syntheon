// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Syntheon
import SyntheonTest

// The NPU runtime setup (Phase 4d §4, §8): the Notice above the cards, the Welcome card, the card's status
// line, the options check row, StepList in every state, the setup dialog and its failures, the Settings
// row and its lock, and the Linux driver dialogs. The controller is put in each state by the fixture
// (no installer, no network).
TestCase {
    id: test
    name: "NpuSetup"
    width: 1000
    height: 780
    visible: true
    when: windowShown

    Component { id: runScreen; RunScreen { width: 1000; height: 780 } }
    Component { id: settingsScreen; SettingsScreen { width: 1000; height: 780 } }
    Component { id: setupDialog; NpuSetupDialog { parent: test } }
    Component { id: hostDialog; NpuHostDialog { parent: test } }
    Component { id: firstRun; FirstRunDialog { parent: test } }
    Component { id: stepList; StepList { width: 560 } }
    Component { id: commandBox; CommandBox { width: 560 } }
    Component { id: optionTab; OptionTab { width: 640 } }
    Component { id: spyComponent; SignalSpy {} }

    function cleanup() {
        Fixtures.offerNpu(false)
        Fixtures.setupClear()
        RunController.clearSelection()
    }

    // --- StepList: every state ---
    function test_stepListShowsEveryState() {
        const list = createTemporaryObject(stepList, test, { model: [
            { id: "a", label: "Download Intel's runtime", value: "254 MB", state: "done" },
            { id: "b", label: "Verify and install it", value: "Done", state: "done" },
            { id: "c", label: "Download the test models", value: "158 of 669 MB", state: "doing" },
            { id: "d", label: "Check that the NPU responds", value: "", state: "waiting" },
            { id: "e", label: "Download GenieX", value: "Wrong file", state: "failed" } ] })
        const rowOf = function(id) { return findChild(list, "step-" + id) }
        // Each row names its state in words for a screen reader, whatever its color.
        compare(rowOf("a").Accessible.name, "Download Intel's runtime, done, 254 MB")
        compare(rowOf("c").Accessible.name, "Download the test models, in progress, 158 of 669 MB")
        compare(rowOf("d").Accessible.name, "Check that the NPU responds, waiting")
        compare(rowOf("e").Accessible.name, "Download GenieX, failed, Wrong file")
        // The right-hand value is shown when there is one; a failed one is in the bad color.
        compare(findChild(rowOf("a"), "stepValue").text, "254 MB")
        verify(!findChild(rowOf("d"), "stepValue").visible)
        compare(findChild(rowOf("e"), "stepValue").color, Theme.bad)
        compare(findChild(rowOf("c"), "stepLabel").font.weight, Font.DemiBold)   // the one in progress is bold
        compare(findChild(rowOf("d"), "stepLabel").color, Theme.muted)           // a waiting one is quiet
        // The mark is different for each state (a tick, a dot, a ring, a cross).
        const marks = ["a", "c", "d", "e"].map(function(id) {
            const mark = findChild(rowOf(id), "stepMark")
            let shown = 0
            for (let i = 0; i < mark.children.length; ++i)
                if (mark.children[i].visible) shown += 1
            return shown
        })
        compare(marks, [1, 1, 1, 1])
        compare(list.Accessible.role, Accessible.List)
    }

    // --- CommandBox ---
    function test_commandBoxShowsTheCommandAndCopies() {
        const box = createTemporaryObject(commandBox, test, { command: "sudo usermod -aG render $USER", label: "Command" })
        const text = findChild(box, "commandText")
        compare(text.text, "sudo usermod -aG render $USER")
        compare(text.textFormat, TextEdit.PlainText)
        verify(text.readOnly)
        const copy = findChild(box, "commandCopy")
        compare(copy.text, "Copy")
        mouseClick(copy)
        compare(copy.text, "Copied")
    }

    // --- the Notice above the cards ---
    function test_noticeOffersSetupAndNotNowLastsUntilRestart() {
        Fixtures.setupScenario("missing")
        const screen = createTemporaryObject(runScreen, test)
        const notice = findChild(screen, "npuSetupNotice")
        verify(notice.visible)
        compare(notice.title, "Set up your NPU to test it")
        compare(notice.text, "Intel's runtime isn't installed. 923 MB, including the test models.")
        compare(notice.primaryText, "Download and install")
        compare(notice.secondaryText, "Not now")
        verify(notice.tone === "warn")
        // Not now hides it, and it stays hidden when the page is read again.
        mouseClick(findChild(notice, "noticeSecondary"))
        verify(!notice.visible)
        NpuSetup.refresh()
        verify(!notice.visible)
        verify(!NpuSetup.noticeShown)
        // The card still says "Set up first" (the Notice is not the only way back).
        verify(NpuSetup.needsSetup)
    }

    function test_noticeUnticksTheModelsInItsSize() {
        Fixtures.setupScenario("missing")
        const screen = createTemporaryObject(runScreen, test)
        const notice = findChild(screen, "npuSetupNotice")
        verify(Fixtures.setupModelsTicked(false) === false)
        compare(notice.text, "Intel's runtime isn't installed. 254 MB.")
        Fixtures.setupModelsTicked(true)
        compare(notice.text, "Intel's runtime isn't installed. 923 MB, including the test models.")
    }

    function test_noticeCarriesTheProgressInTheBackground() {
        Fixtures.setupScenario("background")
        const screen = createTemporaryObject(runScreen, test)
        const notice = findChild(screen, "npuSetupNotice")
        verify(notice.visible)
        compare(notice.title, "Setting up your NPU")
        verify(notice.text.indexOf("About 45% done") === 0)
        compare(notice.primaryText, "Show")
        compare(notice.secondaryText, "")   // nothing to dismiss while it runs
        mouseClick(findChild(notice, "noticePrimary"))
        compare(NpuSetup.dialogOpen, true)
        verify(!notice.visible)   // the dialog has the steps now
    }

    function test_noNoticeWhenTheRuntimeIsReady() {
        Fixtures.setupScenario("ready")
        const screen = createTemporaryObject(runScreen, test)
        verify(!findChild(screen, "npuSetupNotice").visible)
        verify(!NpuSetup.needsSetup)
    }

    function test_damagedRuntimeOffersReinstall() {
        Fixtures.setupScenario("damaged")
        const screen = createTemporaryObject(runScreen, test)
        const notice = findChild(screen, "npuSetupNotice")
        verify(notice.visible)
        compare(notice.primaryText, "Reinstall")
        verify(notice.text.indexOf("missing or changed") > 0)
    }

    // A Windows PC without the NPU's driver: Windows' words and no button, never the Linux notice or its commands.
    function test_windowsDriverMissingHasNoButtonAndNoLinuxText() {
        Fixtures.setupScenario("windriver")
        const screen = createTemporaryObject(runScreen, test)
        const notice = findChild(screen, "npuSetupNotice")
        verify(notice.visible)
        compare(notice.title, "Your NPU needs a driver")
        verify(notice.text.indexOf("Windows Update") >= 0 && notice.text.indexOf("PC maker") >= 0)
        verify(notice.text.indexOf("Linux") < 0)
        compare(notice.primaryText, "")
        verify(!findChild(notice, "noticePrimary").visible)
        verify(!NpuSetup.canInstall)
        NpuSetup.showHostHelp()
        compare(NpuSetup.hostDialog, "")   // no commands to show
    }

    // The files are installed and Microsoft's Visual C++ runtime isn't: one step, said as one step.
    function test_missingVcRuntimeOffersOnlyThatStep() {
        Fixtures.setupScenario("vcmissing")
        const screen = createTemporaryObject(runScreen, test)
        const notice = findChild(screen, "npuSetupNotice")
        verify(notice.visible)
        compare(notice.title, "One more part to install")
        verify(notice.text.indexOf("Visual C++") >= 0)
        compare(notice.primaryText, "Install")
        compare(NpuSetup.installLabel, "Install")
        verify(NpuSetup.needsSetup)
    }

    // --- the card ---
    function test_cardStatusLines() {
        Fixtures.offerNpu(true)
        Fixtures.setupScenario("missing")
        const screen = createTemporaryObject(runScreen, test)
        const card = findChild(screen, "pick-npu")
        verify(card.available)
        compare(findChild(card, "cardStatus").text, "Set up first")
        verify(findChild(card, "cardStatusIcon").visible)   // the warning icon: the words and the icon, not a border
        compare(card.border.width, card.selected ? 2 : 1)
        compare(card.border.color, card.selected ? card.testColor : Theme.line)
        Fixtures.setupScenario("ready")
        Fixtures.npuState("idle", 0, 16)
        compare(findChild(card, "cardStatus").text, "Models download on Start")
        verify(!findChild(card, "cardStatusIcon").visible)
        Fixtures.npuState("idle", 0, 0)
        verify(findChild(card, "cardStatus").text !== "Set up first")
        verify(findChild(card, "cardStatus").text !== "Models download on Start")
        Fixtures.npuClear()
    }

    // --- Welcome ---
    function test_welcomeCardHasTheTickAndTheSizeForEachVendor() {
        Fixtures.setupScenario("missing", "intel")
        let dialog = createTemporaryObject(firstRun, test)
        dialog.open()
        tryVerify(function() { return dialog.opened }, 5000)
        verify(findChild(dialog.contentItem, "npuCard").visible)
        verify(!findChild(dialog.contentItem, "rightColumn").visible)
        const tick = findChild(dialog.contentItem, "includeModels")
        verify(tick.checked)
        compare(tick.text, "Include the test models (669 MB)")
        compare(findChild(dialog.contentItem, "npuCardTotal").text, "Download size: 923 MB")
        mouseClick(tick)
        compare(NpuSetup.includeModels, false)
        compare(findChild(dialog.contentItem, "npuCardTotal").text, "Download size: 254 MB")
        mouseClick(tick)

        Fixtures.setupScenario("missing", "qualcomm")
        dialog.close()
        dialog = createTemporaryObject(firstRun, test)
        dialog.open()
        tryVerify(function() { return dialog.opened }, 5000)
        compare(findChild(dialog.contentItem, "includeModels").text, "Include the test models (670 MB)")
        verify(findChild(dialog.contentItem, "npuCardText").text.indexOf("dministrator") < 0)
        verify(findChild(dialog.contentItem, "npuCardText").text.indexOf("for everyone on this PC") > 0)
        compare(findChild(dialog.contentItem, "npuCardTotal").text, "Download size: 918 MB")
    }

    function test_amdWelcomeSaysTheSizesAndTheLicenseBeforeInstall() {
        Fixtures.setupScenario("missing", "amd")
        const dialog = createTemporaryObject(firstRun, test)
        dialog.open()
        tryVerify(function() { return dialog.opened }, 5000)
        compare(findChild(dialog.contentItem, "npuCardLicense").text, "AMD's Ryzen AI runtime is under AMD's license. Installing it means you accept it.")
        verify(findChild(dialog.contentItem, "npuCardLicenseLink").visible)
        compare(findChild(dialog.contentItem, "includeModels").text, "Include the test models (2000 MB)")
        compare(findChild(dialog.contentItem, "npuCardTotal").text, "Download size: 2289 MB")
        verify(findChild(dialog.contentItem, "npuCardText").text.indexOf("289 MB") > 0)
        // Intel has no such line.
        Fixtures.setupScenario("missing", "intel")
        verify(!findChild(dialog.contentItem, "npuCardLicense").visible)
    }

    function test_amdCheckStepSaysItIsPreparingTheNpu() {
        Fixtures.setupScenario("checking", "amd")
        const dialog = createTemporaryObject(setupDialog, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(findChild(findChild(dialog.contentItem, "step-check"), "stepValue").text, "Preparing the NPU, up to a minute")
    }

    function test_amdSettingsRowNamesRyzenAi() {
        Fixtures.setupScenario("ready", "amd")
        const screen = createTemporaryObject(settingsScreen, test)
        compare(findChild(screen, "npuRuntimeName").text, "AMD Ryzen AI 1.9.0")
    }

    function test_welcomeKeepsTheRunsFolderWhenNothingNeedsSetup() {
        Fixtures.setupScenario("ready")
        const dialog = createTemporaryObject(firstRun, test)
        dialog.open()
        tryVerify(function() { return dialog.opened }, 5000)
        verify(!findChild(dialog.contentItem, "npuCard").visible)
        verify(findChild(dialog.contentItem, "rightColumn").visible)
    }

    // --- the options sheet's check row ---
    function test_checkRowHasTheInstallButton() {
        Fixtures.setupScenario("missing")
        const tab = createTemporaryObject(optionTab, test, { preconditions: [
            { id: "runtime", label: "Intel's runtime isn't installed.", state: "notmet", detail: "Not installed" },
            { id: "models", label: "Model pack", state: "met", detail: "Downloads on first run" }] })
        const row = findChild(tab, "precondition-runtime")
        const button = findChild(row, "preconditionAction")
        verify(button.visible)
        compare(button.text, "Download and install")
        verify(!findChild(findChild(tab, "precondition-models"), "preconditionAction").visible)
        const asked = createTemporaryObject(spyComponent, test, { target: tab, signalName: "setupRequested" })
        mouseClick(button)
        compare(asked.count, 1)
        // A damaged runtime says Reinstall.
        Fixtures.setupScenario("damaged")
        compare(button.text, "Reinstall")
    }

    // --- the setup dialog ---
    function test_dialogInProgressMatchesTheMockup() {
        Fixtures.setupScenario("running")
        const dialog = createTemporaryObject(setupDialog, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(dialog.title, "Setting up your NPU")
        compare(dialog.subtitle, "You can keep using Syntheon while this runs.")
        compare(findChild(dialog.contentItem, "setupProgress").text, "412 of 923 MB")
        compare(findChild(dialog.contentItem, "setupRate").text, "18 MB/s · about 30 s left")
        verify(Math.abs(findChild(dialog.contentItem, "setupTrack").value - 412 / 923) < 0.01)
        compare(findChild(findChild(dialog.contentItem, "step-dl0"), "stepLabel").text, "Download Intel's runtime")
        compare(findChild(findChild(dialog.contentItem, "step-dl0"), "stepValue").text, "254 MB")
        compare(findChild(dialog.contentItem, "step-install").stepState, "done")
        compare(findChild(findChild(dialog.contentItem, "step-models"), "stepValue").text, "158 of 669 MB")
        compare(findChild(findChild(dialog.contentItem, "step-check"), "stepLabel").text, "Check that the NPU responds")
        verify(findChild(dialog.contentItem, "setupCancel").visible)
        verify(findChild(dialog.contentItem, "setupCancel").danger)
        verify(findChild(dialog.contentItem, "setupBackground").primary)
        verify(!findChild(dialog.contentItem, "setupRetry").visible)
        verify(!findChild(dialog.contentItem, "setupFailure").visible)
        // Continue in the background closes it and the Notice takes over.
        mouseClick(findChild(dialog.contentItem, "setupBackground"))
        verify(!NpuSetup.dialogOpen)
        tryVerify(function() { return !dialog.visible }, 5000)
        verify(NpuSetup.noticeShown)
    }

    function test_escapeSendsASetupToTheBackground() {
        Fixtures.setupScenario("running")
        const dialog = createTemporaryObject(setupDialog, test)
        tryVerify(function() { return dialog.opened }, 5000)
        keyClick(Qt.Key_Escape)
        verify(!NpuSetup.dialogOpen)
        compare(NpuSetup.phase, "running")   // it carries on
    }

    function test_dialogWhenDone() {
        Fixtures.setupScenario("done")
        const dialog = createTemporaryObject(setupDialog, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(dialog.title, "Your NPU is ready")
        const steps = NpuSetup.steps
        for (let i = 0; i < steps.length; ++i)
            compare(steps[i].state, "done")
        verify(!findChild(dialog.contentItem, "setupCancel").visible)
        verify(findChild(dialog.contentItem, "setupDone").visible)
        mouseClick(findChild(dialog.contentItem, "setupDone"))
        compare(NpuSetup.phase, "idle")
    }

    function test_qualcommHasADownloadStepForEachArchive() {
        Fixtures.setupScenario("running", "qualcomm", 300)
        const dialog = createTemporaryObject(setupDialog, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(findChild(findChild(dialog.contentItem, "step-dl0"), "stepLabel").text, "Download ONNX Runtime")
        compare(findChild(findChild(dialog.contentItem, "step-dl1"), "stepLabel").text, "Download ONNX Runtime's Qualcomm provider")
        compare(findChild(findChild(dialog.contentItem, "step-dl2"), "stepLabel").text, "Download GenieX")
        verify(findChild(dialog.contentItem, "step-vc") !== null)   // Microsoft's Visual C++ runtime, when Windows lacks it
        compare(findChild(dialog.contentItem, "setupProgress").text.indexOf(" of 918 MB") > 0, true)
    }

    function test_vcRefusedSaysTheRuntimeIsInstalledAndOnlyThatStepIsRetried() {
        Fixtures.setupScenario("vc-refused", "qualcomm")
        const dialog = createTemporaryObject(setupDialog, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(dialog.title, "Setup stopped")
        compare(dialog.subtitle, "Qualcomm NPU · the runtime is installed")
        compare(findChild(dialog.contentItem, "setupFailLine").text,
                "The NPU runtime needs Microsoft's Visual C++ runtime. Syntheon couldn't install it.")
        verify(findChild(dialog.contentItem, "setupFailHint").text.indexOf("itself is installed") > 0)
        verify(findChild(dialog.contentItem, "setupFailHint").text.indexOf("repeats only this step") > 0)
        compare(findChild(dialog.contentItem, "step-vc").stepState, "failed")
        compare(findChild(findChild(dialog.contentItem, "step-vc"), "stepValue").text, "Refused")
        compare(findChild(dialog.contentItem, "step-dl0").stepState, "done")   // the downloads and the install stay done
        compare(findChild(dialog.contentItem, "step-install").stepState, "done")
        // No new prompt, and no "no administrator" line anywhere: the app runs elevated already.
        compare(findChild(findChild(dialog.contentItem, "step-vc"), "stepLabel").text, "Install Microsoft's Visual C++ runtime")
        verify(findChild(dialog.contentItem, "setupFailHint").text.indexOf("permission") < 0)
        verify(findChild(dialog.contentItem, "setupFailLink").visible)
        compare(findChild(dialog.contentItem, "setupFailLink").text, "Get Microsoft's Visual C++ runtime")
        verify(findChild(dialog.contentItem, "setupRetry").visible)
        verify(findChild(dialog.contentItem, "setupRetry").primary)
        verify(findChild(dialog.contentItem, "setupClose").visible)
        verify(!findChild(dialog.contentItem, "setupDetails").visible)   // folded away
        mouseClick(findChild(dialog.contentItem, "setupDetailsToggle"))
        verify(findChild(dialog.contentItem, "setupDetails").visible)
        compare(findChild(dialog.contentItem, "setupFailLine").textFormat, Text.PlainText)
    }

    function test_shaMismatchNamesTheFailedStep() {
        Fixtures.setupScenario("sha-mismatch", "qualcomm")
        const dialog = createTemporaryObject(setupDialog, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(dialog.subtitle, "Qualcomm NPU · nothing was changed outside Syntheon's folder")
        compare(findChild(dialog.contentItem, "step-dl2").stepState, "failed")
        compare(findChild(findChild(dialog.contentItem, "step-dl2"), "stepValue").text, "Wrong file")
        compare(findChild(dialog.contentItem, "step-install").stepState, "waiting")
        compare(findChild(dialog.contentItem, "setupFailLine").text,
                "The download from Qualcomm didn't match the tested version, so nothing was installed.")
        const closed = createTemporaryObject(spyComponent, test, { target: NpuSetup, signalName: "phaseChanged" })
        mouseClick(findChild(dialog.contentItem, "setupClose"))
        compare(NpuSetup.phase, "idle")
        verify(closed.count > 0)
    }

    function test_checkFailureSaysTheNpuDidntRespond() {
        Fixtures.setupScenario("check-failed")
        const dialog = createTemporaryObject(setupDialog, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(findChild(dialog.contentItem, "setupFailLine").text, "The runtime is installed, but the NPU didn't respond.")
        compare(findChild(dialog.contentItem, "step-check").stepState, "failed")
        compare(findChild(dialog.contentItem, "step-install").stepState, "done")
    }

    // --- Start is refused, the folder and Settings are locked, while it runs ---
    function test_startIsRefusedWhileItInstalls() {
        RunController.clearSelection()
        RunController.toggle("cpu")
        verify(RunController.canStart)
        Fixtures.setupScenario("running")
        verify(!RunController.canStart)
        compare(RunController.problems.indexOf("The NPU is being set up. Start is off until it's done.") >= 0, true)
        compare(RunController.start(), false)
        compare(RunController.startErrors[0], "The NPU is being set up. Start is off until it's done.")
        Fixtures.setupClear()
        verify(RunController.canStart)
    }

    function test_dataFolderIsLockedWhileItInstalls() {
        Fixtures.setupScenario("running")
        verify(NpuSetup.locked)
        compare(NpuSetup.lockedReason, "The NPU is being set up")
        verify(NpuPack.locked)   // the model rows lock with it
    }

    function test_settingsRuntimeRowAndItsLock() {
        Fixtures.setupScenario("ready")
        const screen = createTemporaryObject(settingsScreen, test)
        const row = findChild(screen, "npuRuntimeRow")
        verify(row.visible)
        compare(findChild(screen, "npuRuntimeName").text, "Intel OpenVINO 2026.4.1")
        compare(findChild(screen, "npuRuntimeState").text, "Ready")
        compare(findChild(screen, "npuRuntimeInfo").text, "254 MB · installed for everyone on this PC")
        compare(findChild(screen, "npuRuntimeInstall").text, "Reinstall")
        verify(findChild(screen, "npuRuntimeInstall").enabled)
        verify(findChild(screen, "npuRuntimeRemove").enabled)
        verify(!findChild(screen, "npuLockedNotice").visible)
        // During an install: both buttons off, and the page says why.
        Fixtures.setupScenario("running")
        verify(!findChild(screen, "npuRuntimeInstall").enabled)
        verify(!findChild(screen, "npuRuntimeRemove").enabled)
        verify(findChild(screen, "npuLockedNotice").visible)
        compare(findChild(screen, "npuLockedNotice").title, "The NPU is being set up")
        verify(!findChild(screen, "npuCheckFiles").enabled)
        verify(!findChild(screen, "npuAddress").enabled)
    }

    function test_settingsRuntimeRowWhenMissing() {
        Fixtures.setupScenario("missing")
        const screen = createTemporaryObject(settingsScreen, test)
        compare(findChild(screen, "npuRuntimeState").text, "Not installed")
        compare(findChild(screen, "npuRuntimeInfo").text, "254 MB to download")
        compare(findChild(screen, "npuRuntimeInstall").text, "Download and install")
        verify(!findChild(screen, "npuRuntimeRemove").enabled)   // nothing to remove
    }

    // --- Remove asks first (Settings, the runtime row) ---
    function test_removeTheRuntimeAsksAndCancelKeepsIt() {
        Fixtures.setupScenario("ready")
        const screen = createTemporaryObject(settingsScreen, test)
        const dialog = findChild(screen, "npuRemoveConfirm")
        verify(!dialog.opened)
        mouseClick(findChild(screen, "npuRuntimeRemove"))
        tryVerify(function() { return dialog.opened }, 5000)
        compare(dialog.title, "Remove Intel's NPU runtime?")
        compare(findChild(dialog.contentItem, "removeBody").text, "You'll need to download it again (254 MB) to run the NPU test.")
        const cancel = findChild(dialog.contentItem, "removeCancel")
        const remove = findChild(dialog.contentItem, "removeConfirm")
        verify(cancel.activeFocus)                      // the safe button has the focus
        compare(remove.text, "Remove")
        compare(cancel.Accessible.name, "Cancel, keep the NPU runtime")
        compare(remove.Accessible.name, "Remove the NPU runtime")
        compare(NpuSetup.runtimeState, "ready")         // asking removed nothing
        mouseClick(cancel)
        tryVerify(function() { return !dialog.visible }, 5000)
        compare(NpuSetup.runtimeState, "ready")
        // Esc cancels too.
        mouseClick(findChild(screen, "npuRuntimeRemove"))
        tryVerify(function() { return dialog.opened }, 5000)
        keyClick(Qt.Key_Escape)
        tryVerify(function() { return !dialog.visible }, 5000)
        compare(NpuSetup.runtimeState, "ready")
    }

    function test_removeTheRuntimeOnlyAfterConfirming() {
        Fixtures.setupScenario("ready")
        const screen = createTemporaryObject(settingsScreen, test)
        const dialog = findChild(screen, "npuRemoveConfirm")
        mouseClick(findChild(screen, "npuRuntimeRemove"))
        tryVerify(function() { return dialog.opened }, 5000)
        mouseClick(findChild(dialog.contentItem, "removeConfirm"))
        tryVerify(function() { return !dialog.visible }, 5000)   // confirming closes it and asks the controller (a scenario has nothing to delete)
    }

    function test_settingsRuntimeRowIsLockedDuringARun() {
        Fixtures.setupScenario("ready")
        const screen = createTemporaryObject(settingsScreen, test)
        Fixtures.npuRunning(true)
        verify(!findChild(screen, "npuRuntimeInstall").enabled)
        verify(!findChild(screen, "npuRuntimeRemove").enabled)
        Fixtures.npuRunning(false)
        verify(findChild(screen, "npuRuntimeInstall").enabled)
    }

    // --- a runtime folder non-administrators can change (Windows): its own state, never "damaged" ---
    function test_unsafeFolderIsItsOwnStateInSettings() {
        Fixtures.setupScenario("unsafe")
        compare(NpuSetup.runtimeState, "unsafe")
        verify(!NpuSetup.needsSetup)        // not the "Set up first" of a missing runtime
        verify(!NpuSetup.noticeShown)        // the card and Settings say it; no Reinstall nudge
        const screen = createTemporaryObject(settingsScreen, test)
        compare(findChild(screen, "npuRuntimeState").text, "Folder not safe")
        compare(findChild(screen, "npuRuntimeProblem").text,
                "The folder C:\\ProgramData\\Syntheon\\runtimes\\intel\\openvino-genai-2026.4.1 can be changed by accounts that aren't "
                + "administrators, so Syntheon won't load the Intel runtime from it. Delete that folder as an administrator (in File Explorer), "
                + "then use Download and install.")
        compare(findChild(screen, "npuRuntimeProblem").textFormat, Text.PlainText)
        compare(findChild(screen, "npuRuntimeInstall").text, "Download and install")   // never Reinstall
        verify(findChild(screen, "npuRuntimeInstall").enabled)
        verify(!findChild(screen, "npuRuntimeRemove").visible)                          // the app doesn't delete it
        verify(!NpuSetup.canRemove)
        compare(findChild(screen, "npuRuntimeInfo").text, "")
    }

    // --- Linux: what the OS needs first ---
    function test_linuxDriverDialogHasTheTwoCommandsAndALink() {
        Fixtures.setupScenario("driver")
        verify(NpuSetup.noticeShown)
        compare(NpuSetup.noticeTitle, "Your NPU needs a driver")
        compare(NpuSetup.noticePrimary, "Show how")
        NpuSetup.showHostHelp()
        const dialog = createTemporaryObject(hostDialog, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(dialog.title, "Intel's NPU driver isn't installed")
        verify(findChild(dialog.contentItem, "driverSteps").visible)
        verify(!findChild(dialog.contentItem, "accessSteps").visible)
        compare(findChild(findChild(dialog.contentItem, "driverCommand0"), "commandText").text, "sudo apt install libze1")
        compare(findChild(findChild(dialog.contentItem, "driverCommand1"), "commandText").text,
                "sudo dpkg -i intel-fw-npu_*.deb intel-level-zero-npu_*.deb intel-driver-compiler-npu_*.deb")
        verify(findChild(dialog.contentItem, "driverLink").visible)
        compare(findChild(dialog.contentItem, "driverLink").text, "Open Intel's driver releases")
        compare(NpuSetup.driverUrl, "https://github.com/intel/linux-npu-driver/releases")
        mouseClick(findChild(dialog.contentItem, "hostClose"))
        compare(NpuSetup.hostDialog, "")
    }

    function test_linuxAmdMemlockDialog() {
        Fixtures.setupScenario("memlock")
        compare(NpuSetup.noticeTitle, "Your account can't lock enough memory for the NPU yet")
        verify(NpuSetup.noticeText.indexOf("8 MB") >= 0)
        NpuSetup.showHostHelp()
        const dialog = createTemporaryObject(hostDialog, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(dialog.title, "Your account can't lock enough memory yet")
        verify(findChild(dialog.contentItem, "memlockSteps").visible)
        verify(!findChild(dialog.contentItem, "accessSteps").visible)
        verify(findChild(findChild(dialog.contentItem, "memlockCommand"), "commandText").text.indexOf("/etc/security/limits.d/90-syntheon-npu.conf") > 0)
        verify(findChild(dialog.contentItem, "memlockSteps").children[2].text.indexOf("restart the PC") >= 0)
        keyClick(Qt.Key_Escape)
        compare(NpuSetup.hostDialog, "")
    }

    function test_linuxAmdSystemLibraryDialog() {
        Fixtures.setupScenario("syslib")
        compare(NpuSetup.noticeTitle, "The NPU test needs a system library")
        NpuSetup.showHostHelp()
        const dialog = createTemporaryObject(hostDialog, test)
        tryVerify(function() { return dialog.opened }, 5000)
        verify(findChild(dialog.contentItem, "syslibSteps").visible)
        compare(findChild(findChild(dialog.contentItem, "syslibCommand"), "commandText").text, "sudo apt install libncurses6")
        keyClick(Qt.Key_Escape)
        compare(NpuSetup.hostDialog, "")
    }

    function test_linuxNoDeviceAccessDialog() {
        Fixtures.setupScenario("access")
        compare(NpuSetup.noticeTitle, "Your account can't use the NPU yet")
        NpuSetup.showHostHelp()
        const dialog = createTemporaryObject(hostDialog, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(dialog.title, "Your account can't use the NPU yet")
        verify(findChild(dialog.contentItem, "accessSteps").visible)
        verify(!findChild(dialog.contentItem, "driverSteps").visible)
        compare(findChild(findChild(dialog.contentItem, "accessCommand"), "commandText").text, "sudo usermod -aG render $USER")
        verify(findChild(dialog.contentItem, "accessSteps").children[2].text.indexOf("sign out and sign back in") > 0)
        keyClick(Qt.Key_Escape)
        compare(NpuSetup.hostDialog, "")
    }
}
