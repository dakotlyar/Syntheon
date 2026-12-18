// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Syntheon

// The first-run dialog (hardware check + data location) and the one-time
// recovery notice.
TestCase {
    id: test
    name: "StartupDialogs"
    width: 900
    height: 700
    visible: true
    when: windowShown

    Component { id: firstRun; FirstRunDialog { parent: test } }
    Component { id: notice; RecoveryNoticeDialog { parent: test } }
    Component { id: inUse; InUseDialog { parent: test } }
    Component { id: spyComponent; SignalSpy {} }
    Component { id: authC; AuthDialog { parent: test } }
    Component { id: storageC; StorageProblemDialog { parent: test; message: "m" } }
    Component { id: logC; LogDialog { parent: test } }

    function initTestCase() {
        tryVerify(function() { return !RunController.probing }, 20000)
    }

    function test_firstRunListsEveryTestAndTheDataLocation() {
        const d = createTemporaryObject(firstRun, test)
        d.open()
        waitForRendering(test)
        for (const id of ["cpu", "ram", "storage", "gpu", "ai", "npu", "battery"])
            verify(findChild(d.contentItem, "check-" + id) !== null, id)
        compare(findChild(d.contentItem, "dataLocation").text, StorageController.dataLocation)
        const spy = createTemporaryObject(spyComponent, test, { target: d, signalName: "finished" })
        mouseClick(findChild(d.footer, "getStarted"))
        compare(spy.count, 1)
    }

    // The Welcome window has two columns; the right one says where runs are kept (it is the slot of the NPU setup in 4d).
    function test_welcomeHasTwoColumnsAndTheRightOneSaysWhereRunsAreKept() {
        const d = createTemporaryObject(firstRun, test)
        d.open()
        waitForRendering(test)
        const left = findChild(d.contentItem, "hardwareCheck")
        const right = findChild(d.contentItem, "rightColumn")
        verify(left.mapToItem(d.contentItem, 0, 0).x < right.mapToItem(d.contentItem, 0, 0).x)
        verify(Math.abs(left.mapToItem(d.contentItem, 0, 0).y - right.mapToItem(d.contentItem, 0, 0).y) < 2)
        verify(findChild(right, "dataLocation").visible)
        // A narrow window stacks them.
        d.width = 560
        waitForRendering(test)
        verify(right.mapToItem(d.contentItem, 0, 0).y > left.mapToItem(d.contentItem, 0, 0).y)
        d.close()
    }

    // A placeholder is "Coming later" here too, and an unavailable reason starts with a capital.
    function test_welcomeSaysComingLaterAndCapitalizesReasons() {
        const d = createTemporaryObject(firstRun, test)
        d.open()
        waitForRendering(test)
        const words = function(id) {
            const row = findChild(d.contentItem, "check-" + id)
            const out = []
            const walk = function(item) { if (item.text !== undefined && item.visible) out.push(String(item.text)); for (const c of item.children) walk(c) }
            walk(row)
            return out
        }
        verify(words("ai").indexOf("Coming later") >= 0, words("ai").join("|"))
        verify(words("battery").indexOf("Coming later") >= 0)
        verify(words("ai").indexOf("Ready") < 0 && words("battery").indexOf("Ready") < 0)
        for (const r of Startup.hardwareCheck)
            if (r.detail.length > 0) verify(r.detail.charAt(0) === r.detail.charAt(0).toUpperCase(), r.detail)
        for (let i = 0; i < RunController.catalog.rowCount(); ++i) {
            const reason = RunController.catalog.data(RunController.catalog.index(i, 0), 263)  // UnavailableReasonRole
            if (reason !== undefined && String(reason).length > 0)
                verify(String(reason).charAt(0) === String(reason).charAt(0).toUpperCase(), String(reason))
        }
        d.close()
    }

    // Every dialog's buttons are at the bottom right with the main one last.
    function test_dialogButtonsSitAtTheRightWithTheMainOneLast() {
        const d = createTemporaryObject(authC, test, { message: "m" })
        d.open()
        waitForRendering(test)
        const retry = findChild(d.footer, "authRetry"), quit = findChild(d.footer, "authQuit")
        verify(retry.primary && !quit.primary)
        verify(quit.mapToItem(d.footer, 0, 0).x < retry.mapToItem(d.footer, 0, 0).x)
        verify(retry.mapToItem(d.footer, retry.width, 0).x > d.footer.width - 30)
        const s = createTemporaryObject(storageC, test)
        s.open()
        waitForRendering(test)
        verify(findChild(s.footer, "storageChoose").primary)
        compare(s.closePolicy, 0)  // still blocking: Popup.NoAutoClose
        compare(d.closePolicy, 0)
        d.close(); s.close()
    }

    function test_recoveryNoticeShowsItsMessageAndDismisses() {
        const d = createTemporaryObject(notice, test, { message: "Battery run recovered: 6 h 42 m" })
        d.open()
        waitForRendering(test)
        compare(findChild(d.contentItem, "noticeText").text, "Battery run recovered: 6 h 42 m")
        const spy = createTemporaryObject(spyComponent, test, { target: d, signalName: "dismissed" })
        mouseClick(findChild(d.footer, "dismiss"))
        compare(spy.count, 1)
    }

    function test_inUseDialogOffersTakeOverAndQuit() {
        const d = createTemporaryObject(inUse, test, { error: "" })
        d.open()
        waitForRendering(test)
        verify(!findChild(d.contentItem, "inUseError").visible)
        const take = createTemporaryObject(spyComponent, test, { target: d, signalName: "takeOver" })
        const quit = createTemporaryObject(spyComponent, test, { target: d, signalName: "quitClicked" })
        mouseClick(findChild(d.footer, "takeOver"))
        compare(take.count, 1)
        d.error = "No luck"
        verify(findChild(d.contentItem, "inUseError").visible)
        mouseClick(findChild(d.footer, "quit"))
        compare(quit.count, 1)
    }

    // Every dialog uses the one themed style (SbDialog): its own title
    // bar in the app's title font on the theme's panel colour, in light and dark.
    function test_everyDialogUsesTheSharedStyle() {
        for (const c of [authC, storageC, logC, firstRun, notice, inUse]) {
            const d = createTemporaryObject(c, test)
            verify(d !== null)
            const title = findChild(d.header, "dialogTitle")
            verify(title !== null, "no shared title in " + d)
            verify(title.text.length > 0, "empty title in " + d)
            compare(title.font.pixelSize, 20)  // SbText kind "title"
            compare(String(d.background.color), String(Theme.panel))
        }
    }
}
