// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Shapes
import Syntheon

// The overall score as a 270 degree ring, one arc per test (its share of the
// total). The geometry comes from C++ (ResultsController::ring), so the rules are
// unit-tested; this only draws. It draws once and never animates. The ring has
// one spoken description; the rows beside it carry the same numbers.
//   ring: {kind: scored|nothing|battery, arcs: [{colorToken, start, sweep}], center, count, text}
Item {
    id: root

    property var ring: ({ kind: "nothing", arcs: [], center: "—", count: "", text: "" })
    property string overline: qsTr("Overall")
    readonly property real stroke: Math.max(12, Math.round(width * 0.055))
    readonly property real radius: width / 2 - stroke / 2
    readonly property real first: 135  // degrees, 3 o'clock = 0, clockwise: the track starts at the lower left

    implicitWidth: 320
    implicitHeight: Math.round(width * 0.92)
    Accessible.role: Accessible.Graphic
    Accessible.name: ring.text
    Accessible.description: ring.center

    function colorOf(token) {
        return token === "na" ? Theme.na : Theme.testColor(token)
    }

    Shape {
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        ShapePath {  // the track
            strokeColor: Theme.raised
            strokeWidth: root.stroke
            fillColor: "transparent"
            capStyle: ShapePath.FlatCap
            PathAngleArc {
                centerX: root.width / 2; centerY: root.width / 2
                radiusX: root.radius; radiusY: root.radius
                startAngle: root.first; sweepAngle: 270
            }
        }
    }
    Repeater {
        model: root.ring.arcs
        delegate: Shape {
            id: arcShape
            required property var modelData
            objectName: "arc-" + modelData.testId
            anchors.fill: parent
            preferredRendererType: Shape.CurveRenderer
            ShapePath {
                strokeColor: root.colorOf(arcShape.modelData.colorToken)
                strokeWidth: root.stroke
                fillColor: "transparent"
                capStyle: ShapePath.FlatCap
                PathAngleArc {
                    centerX: root.width / 2; centerY: root.width / 2
                    radiusX: root.radius; radiusY: root.radius
                    startAngle: root.first + arcShape.modelData.start
                    sweepAngle: arcShape.modelData.sweep
                }
            }
        }
    }

    ColumnLayout {
        anchors.horizontalCenter: parent.horizontalCenter
        y: root.width * 0.34
        spacing: 2
        SbText { Layout.alignment: Qt.AlignHCenter; text: root.overline; kind: "small"; Accessible.ignored: true }
        SbText {
            objectName: "ringCenter"
            Layout.alignment: Qt.AlignHCenter
            text: root.ring.center
            kind: "score"
            font.pixelSize: Math.round(root.width * (root.ring.kind === "battery" ? 0.15 : 0.19))
            Accessible.ignored: true
        }
        SbText {
            objectName: "ringCount"
            visible: text.length > 0
            Layout.alignment: Qt.AlignHCenter
            text: root.ring.count
            kind: "small"
            Accessible.ignored: true
        }
    }
}
