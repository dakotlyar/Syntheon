// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Syntheon

// FocusRing (and the controls that carry it), Notice and TestTile.
TestCase {
    id: test
    name: "Components"
    width: 700
    height: 500
    visible: true
    when: windowShown

    Component { id: primaryButton; SbButton { x: 20; y: 20; text: "Start"; primary: true } }
    Component { id: checkBox; SbCheck { x: 20; y: 80; text: "Option" } }
    Component { id: comboBox; SbCombo { x: 20; y: 120; width: 200; items: [{ value: "a", label: "A" }]; current: "a" } }
    Component { id: field; SbField { x: 20; y: 170; placeholderText: "Folder" } }
    Component { id: spinBox; SbSpin { x: 20; y: 220; unit: "s" } }
    Component { id: segmented; Segmented { x: 20; y: 270; items: [{ value: "a", label: "A" }, { value: "b", label: "B" }]; current: "a" } }
    Component { id: noticeComponent; Notice { width: 600 } }
    Component { id: tileComponent; TestTile { } }
    Component { id: spyComponent; SignalSpy {} }

    function cleanup() { Theme.mode = "system" }

    // The ring sits 2 px outside, 2 px wide, in the brand color: visible even on
    // the primary button, whose fill is the accent.
    function test_primaryButtonShowsTheRingFromTheKeyboardOnly() {
        const button = createTemporaryObject(primaryButton, test)
        const ring = findChild(button, "focusRing")
        verify(!ring.visible)
        button.forceActiveFocus(Qt.TabFocusReason)
        verify(ring.visible)
        compare(ring.border.width, 2)
        compare(String(ring.border.color), String(Theme.brand))
        verify(String(ring.border.color) !== String(button.background.color))
        compare(ring.x, -4)
        compare(ring.width, button.width + 8)
        button.focus = false
        verify(!ring.visible)
    }

    function test_everyControlShowsTheRing() {
        for (const c of [checkBox, comboBox, field, spinBox]) {
            const control = createTemporaryObject(c, test)
            const ring = findChild(control, "focusRing")
            verify(ring !== null, "no ring in " + control)
            verify(!ring.visible, String(control))
            // SbSpin is a layout around the spin box that takes the focus.
            const target = c === spinBox ? ring.parent.parent : control
            target.forceActiveFocus(Qt.TabFocusReason)
            verify(ring.visible, String(control))
        }
    }

    function test_segmentShowsItsOwnRingAndKeepsItsRole() {
        const control = createTemporaryObject(segmented, test)
        const second = control.children[0].children[1]
        const ring = findChild(second, "focusRing")
        verify(!ring.visible)
        second.forceActiveFocus(Qt.TabFocusReason)
        verify(ring.visible)
        compare(second.z, 1)
        compare(second.Accessible.name, "B")
        const spy = createTemporaryObject(spyComponent, test, { target: control, signalName: "activated" })
        keyClick(Qt.Key_Space)
        compare(spy.count, 1)
        compare(spy.signalArguments[0][0], "b")
    }

    function test_noticeShowsOnlyTheButtonsItHas() {
        const notice = createTemporaryObject(noticeComponent, test, { title: "Set up your NPU", text: "923 MB." })
        compare(notice.Accessible.role, Accessible.AlertMessage)
        compare(notice.Accessible.name, "Set up your NPU. 923 MB.")
        verify(!findChild(notice, "noticePrimary").visible)
        verify(!findChild(notice, "noticeSecondary").visible)
        notice.primaryText = "Install"
        notice.secondaryText = "Not now"
        waitForRendering(notice)
        const first = createTemporaryObject(spyComponent, test, { target: notice, signalName: "primaryClicked" })
        const second = createTemporaryObject(spyComponent, test, { target: notice, signalName: "secondaryClicked" })
        mouseClick(findChild(notice, "noticePrimary"))
        mouseClick(findChild(notice, "noticeSecondary"))
        compare(first.count, 1)
        compare(second.count, 1)
    }

    function test_noticeTonesAndLongText() {
        const notice = createTemporaryObject(noticeComponent, test, { title: "T", text: "short", tone: "warn" })
        compare(String(notice.color), String(Theme.warnSoft))
        compare(String(notice.border.color), String(Theme.warn))
        notice.tone = "bad"
        compare(String(notice.color), String(Theme.panel))
        compare(String(notice.border.color), String(Theme.bad))
        notice.tone = ""
        compare(String(notice.border.color), String(Theme.line))
        const short = notice.implicitHeight
        notice.primaryText = "Download and install"
        notice.text = "A long line that has to wrap because it cannot fit beside the button. ".repeat(4)
        tryVerify(function() { return notice.implicitHeight > short })
        const body = findChild(notice, "noticeBody")
        verify(body.lineCount > 1)
        const button = findChild(notice, "noticePrimary")
        verify(button.mapToItem(notice, button.width, 0).x <= notice.width)
    }

    function test_tileHasAnIconForEveryTest() {
        for (const id of ["cpu", "ram", "storage", "gpu", "ai", "npu", "battery"]) {
            const tile = createTemporaryObject(tileComponent, test, { testId: id, colorToken: "t-cpu" })
            verify(tile.iconPath.length > 0, id)
            compare(tile.width, 36)
            compare(String(findChild(tile, "tileIcon").color), String(Theme.tCpu))
            fuzzyCompare(findChild(tile, "tint").opacity, 0.13, 0.001)
            verify(tile.Accessible.ignored)
        }
    }
}
