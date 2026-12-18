// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Syntheon
import SyntheonTest

// The Settings screen on real controllers: the theme applies right away and
// persists; Licenses shows the notices; Clear history asks first and then
// really clears.
TestCase {
    id: test
    name: "SettingsScreen"
    width: 900
    height: 700
    visible: true
    when: windowShown

    Binding { target: Theme; property: "mode"; value: Settings.theme }

    Component { id: screenComponent; SettingsScreen { width: 900; height: 700 } }
    Component { id: spyComponent; SignalSpy {} }

    function test_theme() {
        const screen = createTemporaryObject(screenComponent, test)
        const theme = findChild(screen, "themeSegmented")
        compare(theme.current, "system")  // the default
        theme.activated("dark")
        compare(Settings.theme, "dark")
        compare(theme.current, "dark")
        verify(Theme.dark)  // live
        theme.activated("light")
        verify(!Theme.dark)
        Settings.theme = "system"
    }

    function test_segmentedClickActivates() {
        const screen = createTemporaryObject(screenComponent, test)
        const theme = findChild(screen, "themeSegmented")
        const spy = createTemporaryObject(spyComponent, test, { target: theme, signalName: "activated" })
        mouseClick(theme, theme.width - 5, theme.height / 2)  // the last segment
        compare(spy.count, 1)
        compare(spy.signalArguments[0][0], "dark")
        Settings.theme = "system"
    }
    // D11: Settings > Licenses shows THIRD-PARTY-NOTICES.txt.
    function test_licensesShowTheNotices() {
        const screen = createTemporaryObject(screenComponent, test)
        mouseClick(findChild(screen, "viewLicenses"))
        const dialog = findChild(screen, "licensesDialog")
        tryVerify(function() { return dialog.opened }, 5000)
        // Sized on the window (it was 296 px tall inside Settings' column).
        const win = dialog.parent
        compare(win.width, test.width)
        compare(dialog.height, Math.min(win.height - 48, 560))
        verify(dialog.height > 400)
        const text = findChild(dialog.contentItem, "noticesText").text
        for (const name of ["zlib", "Zstandard", "LZ4", "liblzma", "OpenSSL", "Qt", "Third-party code inside Qt", "Archivo", "IBM Plex"])
            verify(text.indexOf(name) >= 0, name)
        mouseClick(findChild(dialog.footer, "closeLicenses"))
        tryVerify(function() { return !dialog.visible }, 5000)
    }

    // The version is in the page's corner; the rows are SettingsRows (the NPU setup is one more, later); no navigation row.
    function test_versionAndRows() {
        const screen = createTemporaryObject(screenComponent, test)
        compare(findChild(screen, "settingsVersion").text, "Syntheon " + AppController.version)
        verify(findChild(screen, "themeSegmented") !== null)
        verify(findChild(screen, "dataPath") !== null)
        verify(findChild(screen, "viewLicenses") !== null)
        verify(findChild(screen, "layoutSegmented") === null)  // the "Navigation layout" row is gone
        // At the narrowest width a row's controls go under its name and stay inside the page.
        screen.width = 700
        waitForRendering(screen)
        verify(findChild(screen, "themeSegmented").mapToItem(screen, 0, 0).x + findChild(screen, "themeSegmented").width <= screen.width)
    }

    function test_showsTheHistoryLocation() {
        const screen = createTemporaryObject(screenComponent, test)
        verify(findChild(screen, "dataPath").text.endsWith("syntheon.db"))
        verify(findChild(screen, "historyHint").text.indexOf("saved run") >= 0)
    }

    function test_clearHistoryAsksFirst() {
        if (StorageController.runCount === 0) {
            // Earlier tests may have cleared the history: make a run to clear.
            Fixtures.setStubScale(0.02)
            RunController.clearSelection()
            RunController.toggle("ai")
            const spy = createTemporaryObject(spyComponent, test, { target: RunController, signalName: "runFinished" })
            verify(RunController.start())
            spy.wait(60000)
        }
        const screen = createTemporaryObject(screenComponent, test)
        const count = StorageController.runCount
        verify(count > 0)
        verify(!findChild(screen, "clearConfirm").visible)
        mouseClick(findChild(screen, "clearHistory"))
        verify(findChild(screen, "clearConfirm").visible)
        compare(StorageController.runCount, count)  // nothing deleted yet
        // Cancel
        screen.confirmingClear = false
        verify(!findChild(screen, "clearConfirm").visible)
        compare(StorageController.runCount, count)

        mouseClick(findChild(screen, "clearHistory"))
        mouseClick(findChild(screen, "clearYes"))
        compare(StorageController.runCount, 0)
        verify(!findChild(screen, "clearConfirm").visible)
        verify(!findChild(screen, "clearHistory").enabled)  // nothing left to clear
    }
}
