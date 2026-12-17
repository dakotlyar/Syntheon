// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import Syntheon

// The one text item: theme colors and fonts, in the app's type roles.
//   kind: "body" | "muted" | "small" | "caption" | "label" | "data"
//         | "display" | "title" | "cardTitle" | "hero" | "score" | "number"
Text {
    id: root

    property string kind: "body"
    readonly property bool displayKind: kind === "display" || kind === "title" || kind === "cardTitle"
                                        || kind === "hero" || kind === "score" || kind === "number"

    color: kind === "muted" || kind === "small" || kind === "caption" || kind === "label" ? Theme.muted : Theme.ink
    wrapMode: Text.NoWrap
    font.family: kind === "data" ? Theme.dataFamily : displayKind ? Theme.displayFamily : Theme.bodyFamily
    font.pixelSize: {
        switch (kind) {
        case "title": return Theme.titleSize
        case "cardTitle": return Theme.cardTitleSize
        case "display": return 40
        case "hero": return Theme.heroSize
        case "score": return Theme.scoreSize
        case "number": return Theme.numberSize
        case "small": return Theme.smallSize
        case "caption": return Theme.captionSize
        case "label": return Theme.labelSize
        default: return Theme.bodySize
        }
    }
    font.weight: displayKind ? Font.Bold : kind === "label" ? Font.Medium : Font.Normal
    font.variableAxes: displayKind ? Theme.displayAxes : ({})
    font.features: displayKind ? Theme.tabularFigures : ({})
    Accessible.role: Accessible.StaticText
    Accessible.name: text
}
