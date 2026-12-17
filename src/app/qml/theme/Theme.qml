// SPDX-License-Identifier: GPL-3.0-or-later
pragma Singleton
import QtQuick

// Design tokens: colors, shape and type. Light and dark; "system" follows the
// OS and updates live. Where the platform reports Unknown, light is used (R6).
QtObject {
    id: theme

    // "system" | "light" | "dark"; bound to Settings.theme by Main.qml.
    property string mode: "system"

    readonly property bool dark: mode === "dark"
        || (mode === "system" && Application.styleHints.colorScheme === Qt.Dark)

    function pick(light, darkValue) { return dark ? darkValue : light }

    readonly property color win: pick("#f3f4f6", "#0a0c10")
    readonly property color panel: pick("#ffffff", "#12161c")
    readonly property color sunk: pick("#f0f2f5", "#0e1116")
    readonly property color raised: pick("#e8ebef", "#1b2029")  // buttons, tracks, active tab
    readonly property color ink: pick("#0f1318", "#f3f6f9")
    readonly property color muted: pick("#5d6875", "#8b96a5")
    readonly property color line: pick("#e1e5ea", "#232a34")     // decoration only
    readonly property color outline: pick("#7f8994", "#66717d")  // edge of an unticked check or a field
    readonly property color accent: ink                          // Start button, ticked checks
    readonly property color accentInk: pick("#ffffff", "#0a0c10")
    readonly property color accentSoft: raised
    readonly property color brand: pick("#0b7480", "#3fc1cc")    // links, focus ring
    readonly property color good: pick("#12804a", "#4ade9b")     // as text: on panel, win or warnSoft
    readonly property color warn: pick("#a55b00", "#ffb547")     // as text: on panel, win or warnSoft
    readonly property color bad: pick("#c0322a", "#ff7a70")
    readonly property color warnSoft: pick("#fff3dc", "#2a1f0c") // notice background
    readonly property color na: pick("#7f8994", "#66717d")       // shapes only, never text

    // Test colors are for shapes (icons, dots, bars), never for text.
    readonly property color tCpu: pick("#2f6fd6", "#5b9dff")
    readonly property color tRam: pick("#8a4fd0", "#c07bff")
    readonly property color tSto: pick("#c96a0c", "#ff9d45")
    readonly property color tGpu: pick("#12935c", "#3ddc97")
    readonly property color tAi: pick("#c8386f", "#ff6fa5")
    readonly property color tNpu: pick("#4f5fdc", "#7f8cff")
    readonly property color tBat: pick("#9a850f", "#f0d04c")

    // A test's tinted tile is its color at this opacity over panel.
    readonly property real tintOpacity: 0.13

    // Corners. Buttons, pills and tabs are fully round (half their height);
    // checks use 5.
    readonly property int radiusCard: 16
    readonly property int radiusInner: 10
    readonly property int radiusDialog: 22

    // Test color tokens ("t-cpu") come from the tests' metadata.
    function testColor(token) {
        switch (token) {
        case "t-cpu": return tCpu
        case "t-ram": return tRam
        case "t-sto": return tSto
        case "t-gpu": return tGpu
        case "t-ai": return tAi
        case "t-npu": return tNpu
        case "t-bat": return tBat
        default: return muted
        }
    }

    // Pill/tone names from the C++ side: neutral|good|warn|bad|na (and "acc").
    // For shapes and borders: "na" is not a text color.
    function toneColor(tone) {
        switch (tone) {
        case "good": return good
        case "warn": return warn
        case "bad": return bad
        case "na": return na
        case "acc": return accent
        default: return muted
        }
    }

    // Fonts: display = Archivo (87 % width, 700); body = IBM Plex Sans; data =
    // IBM Plex Mono (Regular and Medium only). The files are bundled and loaded
    // in C++ (loadBundledFonts); the generic fallbacks keep tests readable.
    readonly property string displayFamily: "Archivo"
    readonly property string bodyFamily: "IBM Plex Sans"
    readonly property string dataFamily: "IBM Plex Mono"
    readonly property var displayAxes: ({ "wdth": 87 })
    // For numbers that change on screen, so they don't jitter.
    readonly property var tabularFigures: ({ "tnum": 1 })

    // Type roles, pixel sizes.
    readonly property int heroSize: 30
    readonly property int scoreSize: 60       // the ring's center
    readonly property int numberSize: 26
    readonly property int liveNumberSize: 34
    readonly property int titleSize: 20       // dialogs
    readonly property int cardTitleSize: 17
    readonly property int bodySize: 14
    readonly property int smallSize: 13
    readonly property int captionSize: 12
    readonly property int labelSize: 12
    readonly property int dataSize: 13
}
