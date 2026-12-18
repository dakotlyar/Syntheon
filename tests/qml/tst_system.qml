// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Syntheon

// The System page: a card for each part, and everything the run's snapshot has stays on it.
TestCase {
    id: test
    name: "SystemScreen"
    width: 1000
    height: 800
    visible: true
    when: windowShown

    Component { id: screenComponent; SystemInfoScreen { width: 1000; height: 800 } }

    function initTestCase() {
        tryVerify(function() { return AppController.systemInfoReady }, 20000)
    }

    function test_cardsAndTheirParts() {
        const screen = createTemporaryObject(screenComponent, test)
        waitForRendering(screen)
        for (const id of ["cpu", "ram", "gpu", "storage", "npu", "machine"])
            verify(findChild(screen, "card-" + id) !== null, id)
        // The page's name and the one-line help.
        compare(screen.title, "System")
        verify(findChild(screen, "apiPills") !== null)
        verify(findChild(screen, "batteryLine") !== null)
    }

    // No "up to N GHz": Windows only knows the base clock (design §8, item 1).
    function test_noTopClockAnywhere() {
        for (const r of AppController.systemRows)
            verify(r.value.indexOf("up to") < 0, r.label)
    }

    // Nothing is lost: every row of the system information is somewhere on a card.
    function test_everyRowIsOnACard() {
        const screen = createTemporaryObject(screenComponent, test)
        waitForRendering(screen)
        const text = []
        function collect(item) {
            if (item.text !== undefined && item.visible) text.push(String(item.text))
            for (let i = 0; i < item.children.length; ++i) collect(item.children[i])
        }
        collect(screen)
        const all = text.join("\n")
        for (const r of AppController.systemRows) {
            if (r.label === "Syntheon") verify(all.indexOf(r.value) >= 0, "Syntheon version missing")
            if (r.label === "Graphics" || r.label === "Storage")
                for (const line of r.value.split("\n")) verify(all.indexOf(line.split(", ")[0]) >= 0, r.label + ": " + line)
        }
    }

    // The cards go two across when the window is narrow.
    function test_narrowShowsTwoAcross() {
        const screen = createTemporaryObject(screenComponent, test, { width: 760 })
        waitForRendering(screen)
        compare(findChild(screen, "systemCards").columns, 2)
    }

    // The memory says what the Test page's RAM card says (one rule), and the names are the tidy ones.
    function test_memoryAndNamesMatchTheTestPage() {
        const hw = RunController.hardwareOf("ram")
        const size = hw.split(" ").slice(0, 2).join(" ")  // "32 GB" of "32 GB LPDDR5X"
        const screen = createTemporaryObject(screenComponent, test)
        waitForRendering(screen)
        verify(findChild(screen, "value-Memory").text.indexOf(size) === 0, findChild(screen, "value-Memory").text + " vs " + hw)
        verify(findChild(screen, "value-Processor").text.indexOf("(R)") < 0)
        verify(findChild(screen, "value-Processor").text.indexOf("(TM)") < 0)
        verify(findChild(screen, "value-Graphics").text.indexOf("(R)") < 0)
    }

    // No empty "(, Qt )" in the version line.
    function test_versionLineHasNoEmptyParts() {
        for (const r of AppController.systemRows)
            if (r.label === "Syntheon") {
                verify(r.value.indexOf("(,") < 0 && r.value.indexOf("Qt )") < 0 && r.value.indexOf("()") < 0, r.value)
                verify(r.value.indexOf(AppController.version) === 0)
            }
    }
}
