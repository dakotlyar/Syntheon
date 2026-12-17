// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtTest
import Syntheon

// The design tokens, light and dark, the explicit modes, and the WCAG contrast
// table the tokens are chosen against (text 4.5:1, shapes 3:1).
TestCase {
    name: "Theme"

    function cleanup() { Theme.mode = "system" }

    // WCAG 2.x relative luminance and contrast ratio of two opaque colors.
    function luminance(c) {
        const f = v => v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4)
        return 0.2126 * f(c.r) + 0.7152 * f(c.g) + 0.0722 * f(c.b)
    }
    function contrast(a, b) {
        const x = luminance(a), y = luminance(b)
        return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05)
    }
    // `over` at `alpha` on top of `under`.
    function blend(over, under, alpha) {
        return Qt.rgba(over.r * alpha + under.r * (1 - alpha), over.g * alpha + under.g * (1 - alpha),
                       over.b * alpha + under.b * (1 - alpha), 1)
    }

    function test_lightTokens() {
        Theme.mode = "light"
        verify(!Theme.dark)
        const expected = {
            win: "#f3f4f6", panel: "#ffffff", sunk: "#f0f2f5", raised: "#e8ebef", ink: "#0f1318", muted: "#5d6875",
            line: "#e1e5ea", outline: "#7f8994", accent: "#0f1318", accentInk: "#ffffff", accentSoft: "#e8ebef",
            brand: "#0b7480", good: "#12804a", warn: "#a55b00", bad: "#c0322a", warnSoft: "#fff3dc", na: "#7f8994",
            tCpu: "#2f6fd6", tRam: "#8a4fd0", tSto: "#c96a0c", tGpu: "#12935c", tAi: "#c8386f", tNpu: "#4f5fdc",
            tBat: "#9a850f"
        }
        for (const name in expected)
            compare(String(Theme[name]), expected[name], name)
    }

    function test_darkTokens() {
        Theme.mode = "dark"
        verify(Theme.dark)
        const expected = {
            win: "#0a0c10", panel: "#12161c", sunk: "#0e1116", raised: "#1b2029", ink: "#f3f6f9", muted: "#8b96a5",
            line: "#232a34", outline: "#66717d", accent: "#f3f6f9", accentInk: "#0a0c10", accentSoft: "#1b2029",
            brand: "#3fc1cc", good: "#4ade9b", warn: "#ffb547", bad: "#ff7a70", warnSoft: "#2a1f0c", na: "#66717d",
            tCpu: "#5b9dff", tRam: "#c07bff", tSto: "#ff9d45", tGpu: "#3ddc97", tAi: "#ff6fa5", tNpu: "#7f8cff",
            tBat: "#f0d04c"
        }
        for (const name in expected)
            compare(String(Theme[name]), expected[name], name)
    }

    // The design's contrast table: the listed ratios, on panel / win / raised.
    function test_contrastTable_data() {
        return [
            { tag: "light ink", mode: "light", color: "ink", ratios: [18.6, 16.9, 15.6] },
            { tag: "light muted", mode: "light", color: "muted", ratios: [5.7, 5.2, 4.7] },
            { tag: "light good", mode: "light", color: "good", ratios: [5.0, 4.5, 4.2] },
            { tag: "light warn", mode: "light", color: "warn", ratios: [5.1, 4.7, 4.3] },
            { tag: "light bad", mode: "light", color: "bad", ratios: [5.6, 5.1, 4.7] },
            { tag: "light brand", mode: "light", color: "brand", ratios: [5.5, 5.0, 4.6] },
            { tag: "dark ink", mode: "dark", color: "ink", ratios: [16.7, 18.0, 15.1] },
            { tag: "dark muted", mode: "dark", color: "muted", ratios: [6.1, 6.5, 5.5] },
            { tag: "dark good", mode: "dark", color: "good", ratios: [10.6, 11.4, 9.5] },
            { tag: "dark warn", mode: "dark", color: "warn", ratios: [10.3, 11.1, 9.3] },
            { tag: "dark bad", mode: "dark", color: "bad", ratios: [7.2, 7.7, 6.4] },
            { tag: "dark brand", mode: "dark", color: "brand", ratios: [8.4, 9.1, 7.6] }
        ]
    }
    function test_contrastTable(row) {
        Theme.mode = row.mode
        const grounds = [Theme.panel, Theme.win, Theme.raised]
        for (let i = 0; i < grounds.length; ++i) {
            const got = contrast(Theme[row.color], grounds[i])
            fuzzyCompare(got, row.ratios[i], 0.1)
        }
    }

    // What the rules that follow from the table rely on.
    Component { id: warnButton; SbButton { text: "Install"; warn: true } }

    function test_contrastRules_data() { return [{ tag: "light" }, { tag: "dark" }] }
    function test_contrastRules(row) {
        Theme.mode = row.tag
        for (const ground of [Theme.panel, Theme.win, Theme.raised, Theme.sunk])
            verify(contrast(Theme.muted, ground) >= 4.5, "muted text on " + ground)
        for (const text of [Theme.ink, Theme.muted, Theme.warn])
            verify(contrast(text, Theme.warnSoft) >= 4.5, "notice text " + text)
        verify(contrast(Theme.accentInk, Theme.accent) >= 4.5)
        const button = createTemporaryObject(warnButton, this)
        verify(contrast(button.contentItem.color, button.background.color) >= 4.5, "warn button")
        for (const ground of [Theme.panel, Theme.win]) {
            verify(contrast(Theme.outline, ground) >= 3, "outline")
            verify(contrast(Theme.na, ground) >= 3, "na as a shape")
            verify(contrast(Theme.brand, ground) >= 3, "focus ring")
        }
        verify(contrast(Theme.brand, Theme.raised) >= 3, "focus ring on raised")
        // Test colors are shapes: on the card and on their own tinted tile.
        for (const c of [Theme.tCpu, Theme.tRam, Theme.tSto, Theme.tGpu, Theme.tAi, Theme.tNpu, Theme.tBat]) {
            verify(contrast(c, Theme.panel) >= 3, "test color " + c)
            verify(contrast(c, blend(c, Theme.panel, Theme.tintOpacity)) >= 3, "test color on its tile " + c)
        }
    }

    function test_shapeAndType() {
        compare(Theme.radiusCard, 16)
        compare(Theme.radiusInner, 10)
        compare(Theme.radiusDialog, 22)
        compare(Theme.displayFamily, "Archivo")
        compare(Theme.bodyFamily, "IBM Plex Sans")
        compare(Theme.dataFamily, "IBM Plex Mono")
        compare([Theme.heroSize, Theme.scoreSize, Theme.numberSize, Theme.liveNumberSize], [30, 60, 26, 34])
        compare([Theme.titleSize, Theme.cardTitleSize, Theme.bodySize], [20, 17, 14])
        compare([Theme.smallSize, Theme.captionSize, Theme.labelSize], [13, 12, 12])
    }

    Component { id: textComponent; SbText { text: "Overall score" } }

    function test_textRoles() {
        const label = createTemporaryObject(textComponent, this, { kind: "label" })
        compare(label.font.capitalization, Font.MixedCase)  // sentence case
        compare(label.font.pixelSize, 12)
        compare(label.font.weight, Font.Medium)
        const number = createTemporaryObject(textComponent, this, { kind: "number" })
        compare(number.font.family, "Archivo")
        compare(number.font.features.tnum, 1)  // tabular figures
    }

    function test_switchingUpdatesLive() {
        Theme.mode = "light"
        const before = String(Theme.ink)
        Theme.mode = "dark"
        verify(String(Theme.ink) !== before)
        Theme.mode = "light"
        compare(String(Theme.ink), before)
    }

    function test_testColorsFollowTheTheme() {
        Theme.mode = "light"
        compare(Theme.testColor("t-gpu"), Theme.tGpu)
        compare(Theme.testColor("t-npu"), Theme.tNpu)
        compare(Theme.testColor("unknown"), Theme.muted)
        compare(Theme.toneColor("warn"), Theme.warn)
        compare(Theme.toneColor("acc"), Theme.accent)
    }
}
