// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Syntheon
import SyntheonTest

// The NPU model download (Phase 4d §8): the ask, the getting-ready screen, the failure dialog and the
// Settings rows, on the real controllers with the controller put in each state (no network here).
TestCase {
    id: test
    name: "NpuDownload"
    width: 1000
    height: 760
    visible: true
    when: windowShown

    Component { id: askComponent; NpuAskDialog {} }
    Component { id: failedComponent; NpuFailedDialog {} }
    Component { id: progressComponent; ProgressScreen { width: 1000; height: 760 } }
    Component { id: settingsComponent; SettingsScreen { width: 1000; height: 760 } }
    Component { id: spyComponent; SignalSpy {} }

    function cleanup() {
        Fixtures.npuRunning(false)
        Fixtures.npuClear()
    }

    // --- the ask (ZB) ---
    function test_askShowsSizeAndHostAndAnswers() {
        Fixtures.npuState("asking")
        const dialog = createTemporaryObject(askComponent, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(findChild(dialog.contentItem, "askSize").text, "669 MB")
        compare(findChild(dialog.contentItem, "askHost").text, "github.com")
        verify(findChild(dialog.contentItem, "askDownload").primary)
        const without = createTemporaryObject(spyComponent, test, { target: NpuPack, signalName: "withoutNpu" })
        mouseClick(findChild(dialog.contentItem, "askWithout"))
        compare(without.count, 1)
        compare(NpuPack.phase, "idle")
        tryVerify(function() { return !dialog.visible }, 5000)
    }

    function test_askEscapeIsCancel() {
        Fixtures.npuState("asking")
        const dialog = createTemporaryObject(askComponent, test)
        tryVerify(function() { return dialog.opened }, 5000)
        const dismissed = createTemporaryObject(spyComponent, test, { target: NpuPack, signalName: "dismissed" })
        keyClick(Qt.Key_Escape)
        compare(dismissed.count, 1)
        compare(NpuPack.phase, "idle")
    }

    // --- the failure (M-D4) ---
    function test_failureDialogShowsTheReasonAndFoldsTheDetails() {
        Fixtures.npuFail(2, "HostNotFoundError · release-assets.githubusercontent.com")
        const dialog = createTemporaryObject(failedComponent, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(dialog.title, "The NPU models couldn't be downloaded")
        compare(findChild(dialog.contentItem, "failLine").text, "Can't reach github.com. Check your connection.")
        compare(findChild(dialog.contentItem, "failLine").textFormat, Text.PlainText)
        verify(findChild(dialog.contentItem, "failHint").text.indexOf("Try again picks up where it stopped") >= 0)
        const details = findChild(dialog.contentItem, "failDetails")
        verify(!details.visible)   // collapsed
        mouseClick(findChild(dialog.contentItem, "failDetailsToggle"))
        verify(details.visible)
        verify(findChild(dialog.contentItem, "failRetry").visible)
        verify(findChild(dialog.contentItem, "failRetry").primary)
        const dismissed = createTemporaryObject(spyComponent, test, { target: NpuPack, signalName: "dismissed" })
        mouseClick(findChild(dialog.contentItem, "failCancel"))
        compare(dismissed.count, 1)
    }

    function test_certificateFailureHasItsOwnTitle() {
        Fixtures.npuFail(6, "SslHandshakeFailedError · github.com")
        const dialog = createTemporaryObject(failedComponent, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(dialog.title, "The server's certificate isn't trusted")
        compare(findChild(dialog.contentItem, "failLine").text, "Nothing was downloaded.")
    }

    function test_diskFullOffersNoTryAgain() {
        Fixtures.npuFail(7, "needs 690 MB")
        const dialog = createTemporaryObject(failedComponent, test)
        tryVerify(function() { return dialog.opened }, 5000)
        compare(findChild(dialog.contentItem, "failLine").text, "Not enough space: needs 690 MB, 210 MB free")
        verify(!findChild(dialog.contentItem, "failRetry").visible)
        verify(findChild(dialog.contentItem, "failWithout").visible)
    }

    // --- the getting-ready screen (M-D3) ---
    function test_gettingReadyScreen() {
        RunController.clearSelection()
        RunController.toggle("cpu")
        RunController.toggle("ram")
        Fixtures.npuState("downloading", 214000000, 16, 18)
        const screen = createTemporaryObject(progressComponent, test)
        compare(findChild(screen, "screenHeader") !== null, true)
        tryVerify(function() { return findChild(screen, "downloadCard") !== null }, 5000)
        const card = findChild(screen, "downloadCard")
        compare(findChild(card, "downloadDone").text, "214")
        compare(findChild(card, "downloadTotal").text, "of 669 MB")
        compare(findChild(card, "downloadSpeed").text, "18 MB/s")
        compare(findChild(card, "downloadFile").text, "File 15 of 16")
        verify(findChild(card, "downloadTrack").value > 0.3 && findChild(card, "downloadTrack").value < 0.34)
        const cancel = findChild(screen, "cancelDownload")
        verify(cancel.visible)
        verify(!findChild(screen, "stopRun").visible)
        verify(!findChild(screen, "emptyState").visible)
        verify(!findChild(screen, "viewResults").visible)
        // Cancel download asks the controller (no worker in this state, so nothing changes).
        mouseClick(cancel)
        RunController.clearSelection()
    }

    // --- Remove asks first (Settings, the models row) ---
    function test_removeTheModelsAsksAndOnlyConfirmingRemovesThem() {
        Fixtures.npuState("idle", 0, 0)
        const screen = createTemporaryObject(settingsComponent, test)
        const dialog = findChild(screen, "npuRemoveConfirm")
        mouseClick(findChild(screen, "npuRemoveModels"))
        tryVerify(function() { return dialog.opened }, 5000)
        compare(dialog.title, "Remove the NPU models?")
        compare(findChild(dialog.contentItem, "removeBody").text, "You'll need to download them again (669 MB) the next time you run the NPU test.")
        const cancel = findChild(dialog.contentItem, "removeCancel")
        verify(cancel.activeFocus)
        compare(cancel.Accessible.name, "Cancel, keep the NPU models")
        compare(findChild(dialog.contentItem, "removeConfirm").Accessible.name, "Remove the NPU models")
        mouseClick(cancel)
        tryVerify(function() { return !dialog.visible }, 5000)
        compare(findChild(screen, "npuModelsMessage").text, "")           // nothing was removed
        mouseClick(findChild(screen, "npuRemoveModels"))
        tryVerify(function() { return dialog.opened }, 5000)
        keyClick(Qt.Key_Escape)                                           // Esc cancels
        tryVerify(function() { return !dialog.visible }, 5000)
        compare(findChild(screen, "npuModelsMessage").text, "")
        mouseClick(findChild(screen, "npuRemoveModels"))
        tryVerify(function() { return dialog.opened }, 5000)
        mouseClick(findChild(dialog.contentItem, "removeConfirm"))
        tryVerify(function() { return !dialog.visible }, 5000)
        verify(findChild(screen, "npuModelsMessage").text.indexOf("removed") >= 0)
    }

    // --- Settings (M-D5) ---
    function test_settingsRowsAndTheirLock() {
        Fixtures.npuState("idle", 0, 0)
        const screen = createTemporaryObject(settingsComponent, test)
        verify(findChild(screen, "npuModelsRow").visible)
        compare(findChild(screen, "npuModelsName").text, "Intel pack 2")
        compare(findChild(screen, "npuModelsState").text, "Ready")
        compare(findChild(screen, "npuModelsInfo").text, "669 MB · 16 files")
        verify(findChild(screen, "npuCheckFiles").enabled)
        verify(findChild(screen, "npuRemoveModels").enabled)
        compare(findChild(screen, "npuModelsMessage").textFormat, Text.PlainText)
        verify(!findChild(screen, "npuLockedNotice").visible)
        verify(!findChild(screen, "npuAddressReset").enabled)   // nothing to reset

        Fixtures.npuRunning(true)
        verify(findChild(screen, "npuLockedNotice").visible)
        compare(findChild(screen, "npuLockedNotice").title, "A test is running")
        verify(!findChild(screen, "npuCheckFiles").enabled)
        verify(!findChild(screen, "npuRemoveModels").enabled)
        verify(!findChild(screen, "npuAddress").enabled)
        verify(!findChild(screen, "npuAddressReset").enabled)
        Fixtures.npuRunning(false)
        verify(findChild(screen, "npuCheckFiles").enabled)
    }

    function test_missingModelsShowNotDownloaded() {
        Fixtures.npuState("idle", 0, 16)
        const screen = createTemporaryObject(settingsComponent, test)
        compare(findChild(screen, "npuModelsState").text, "Not downloaded")
        verify(!findChild(screen, "npuCheckFiles").enabled)   // nothing to check
    }

    function test_addressIsValidatedAndResets() {
        Fixtures.npuState("idle", 0, 0)
        const screen = createTemporaryObject(settingsComponent, test)
        const field = findChild(screen, "npuAddress")
        compare(field.text, "")
        compare(field.placeholderText, "https://github.com/…/syntheon-packs (default)")
        field.text = "http://mirror.example.com/p"
        field.editingFinished()
        verify(findChild(screen, "npuAddressError").visible)
        compare(findChild(screen, "npuAddressError").textFormat, Text.PlainText)   // it can quote what was typed
        compare(NpuPack.address, "")
        field.text = "https://mirror.example.com/packs"
        field.editingFinished()
        verify(!findChild(screen, "npuAddressError").visible)
        compare(NpuPack.address, "https://mirror.example.com/packs")
        verify(findChild(screen, "npuAddressReset").enabled)
        mouseClick(findChild(screen, "npuAddressReset"))
        compare(NpuPack.address, "")
        compare(field.text, "")
    }
}
