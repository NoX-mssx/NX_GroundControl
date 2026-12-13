import QtQuick
import QtQuick.Effects

import QGroundControl
import QGroundControl.Controls

/// NX: an animation around a panel's frame (see NxModelPanel): "glowWhite" and "glowRed" breathe a glow along the
/// frame, "fire" lets flames rise out of it. Fills its parent and draws only outside it, so the panel keeps its
/// look; put it below the panel's content. Nothing runs while kind is empty or the item is hidden.
Item {
    id: effect

    /// "", "glowWhite", "glowRed" or "fire"
    property string kind:   ""
    /// The frame's corner radius
    property real   radius: 0
    /// A flame tongue, foot at the bottom
    property url    flameSource: "/res/nx/Flame.svg"

    readonly property bool  _glow:      kind === "glowWhite" || kind === "glowRed"
    readonly property bool  _fire:      kind === "fire"
    readonly property bool  _running:   visible && (_glow || _fire)
    readonly property color _glowColor: kind === "glowRed" ? "#FF2626" : (_fire ? "#FF6A10" : "#FFFFFF")
    readonly property real  _glowSize:  ScreenTools.defaultFontPixelHeight * 1.1
    readonly property real  _flameSize: ScreenTools.defaultFontPixelHeight * 2.2
    /// Room around the frame for what is drawn outside it
    readonly property real  _pad:       _flameSize * 1.5

    /// Seconds since the fire started: the flames and their flicker follow it
    property real _t: 0
    /// 0..1, the breath of a glow
    property real _breath: 0

    anchors.fill: parent

    NumberAnimation on _t {
        running:    effect._running && effect._fire
        from:       0
        to:         3600
        duration:   3600 * 1000
        loops:      Animation.Infinite
    }

    SequentialAnimation on _breath {
        running:    effect._running && effect._glow
        loops:      Animation.Infinite

        NumberAnimation { to: 1; duration: effect.kind === "glowRed" ? 420 : 950; easing.type: Easing.InOutSine }
        NumberAnimation { to: 0; duration: effect.kind === "glowRed" ? 420 : 950; easing.type: Easing.InOutSine }
    }

    // The panel's shape, cut out of what is drawn so the inside stays as it is
    Item {
        id:         frameMask
        x:          -effect._pad
        y:          -effect._pad
        width:      effect.width + effect._pad * 2
        height:     effect.height + effect._pad * 2
        visible:    false
        layer.enabled: effect._running

        Rectangle {
            x:      effect._pad
            y:      effect._pad
            width:  effect.width
            height: effect.height
            radius: effect.radius
            color:  "white"
        }
    }

    Item {
        id:         drawn
        x:          -effect._pad
        y:          -effect._pad
        width:      effect.width + effect._pad * 2
        height:     effect.height + effect._pad * 2
        visible:    effect._running
        layer.enabled: visible
        layer.effect: MultiEffect {
            maskEnabled:        true
            maskInverted:       true
            maskSource:         frameMask
            maskThresholdMin:   0.5
            maskSpreadAtMin:    0.1
            // The mask fits the item only without the padding blur would add
            autoPaddingEnabled: false
            // Melts the flames into one fire; a glow is soft already
            blurEnabled:        effect._fire
            blur:               0.25
            blurMax:            10
        }

        // A glow along the frame: breathing, or flickering under the flames
        RectangularShadow {
            x:          effect._pad
            y:          effect._pad
            width:      effect.width
            height:     effect.height
            radius:     effect.radius
            color:      effect._glowColor
            blur:       effect._glowSize * (effect._fire ? 1.3 : (0.6 + 0.6 * effect._breath))
            spread:     effect._glowSize * (effect._fire ? 0.15 : 0.3 * effect._breath)
            opacity:    effect._fire ? 0.6 + 0.2 * Math.sin(effect._t * 8.3) * Math.sin(effect._t * 3.1)
                                     : 0.5 + 0.5 * effect._breath
        }

        // Flame tongues growing out of the frame. They lean up: tall on top, slanting up on the sides, short below.
        Repeater {
            model: effect._fire ? flames.tongues : []

            Item {
                id:         tongue
                x:          effect._pad + modelData.x
                y:          effect._pad + modelData.y
                rotation:   modelData.angle + 7 * Math.sin(effect._t * modelData.sway + modelData.p1)

                required property var modelData

                readonly property real _flicker: 0.6 + 0.25 * Math.sin(effect._t * modelData.f1 + modelData.p1)
                                                     + 0.15 * Math.sin(effect._t * modelData.f2 + modelData.p2)
                readonly property real _length:  effect._flameSize * modelData.scale * _flicker
                readonly property real _width:   ScreenTools.defaultFontPixelWidth * 2.4 * (0.85 + 0.25 * _flicker)

                // Its foot sits on the frame, hidden by the panel; it points up before the turn
                Image {
                    x:          -tongue._width / 2
                    y:          -tongue._length
                    width:      tongue._width
                    height:     tongue._length + tongue._width * 0.6
                    source:     effect.flameSource
                    sourceSize: Qt.size(48, 128)
                    smooth:     true
                }
            }
        }
    }

    // A bright line on the frame itself while it glows
    Rectangle {
        anchors.fill:   parent
        visible:        effect._running && effect._glow
        radius:         effect.radius
        color:          "transparent"
        border.width:   Math.max(1.5, ScreenTools.defaultFontPixelHeight * 0.12)
        border.color:   effect._glowColor
        opacity:        0.55 + 0.45 * effect._breath
    }

    QtObject {
        id: flames

        /// Points along the frame, the way their flame leans (degrees, 0 = up) and their own flicker
        readonly property var tongues: {
            const result = []
            const width = effect.width
            const height = effect.height
            if (!effect._fire || width <= 0 || height <= 0) {
                return result
            }
            const step = ScreenTools.defaultFontPixelWidth * 1.4
            const corner = Math.min(effect.radius, width / 2, height / 2)
            let seed = 11
            const random = () => {
                seed = (seed * 9301 + 49297) % 233280
                return seed / 233280
            }
            const add = (x, y, angle, scale) => result.push({
                x: x, y: y, angle: angle, scale: scale * (0.75 + random() * 0.5),
                f1: 7 + random() * 6, f2: 15 + random() * 9, sway: 1.5 + random() * 2,
                p1: random() * 6.28, p2: random() * 6.28
            })
            const edge = (x0, y0, x1, y1, angle, scale) => {
                const count = Math.max(1, Math.round(Math.hypot(x1 - x0, y1 - y0) / step))
                for (let i = 0; i < count; i++) {
                    const along = (i + 0.5) / count
                    add(x0 + (x1 - x0) * along, y0 + (y1 - y0) * along, angle, scale)
                }
            }
            const cornerAt = (cx, cy, towards, angle, scale) => {
                const radians = (towards - 90) * Math.PI / 180
                add(cx + Math.cos(radians) * corner, cy + Math.sin(radians) * corner, angle, scale)
            }
            edge(corner, 0, width - corner, 0, 0, 1.15)
            cornerAt(width - corner, corner, 45, 25, 1.0)
            edge(width, corner, width, height - corner, 55, 0.85)
            cornerAt(width - corner, height - corner, 135, 120, 0.6)
            edge(width - corner, height, corner, height, 180, 0.5)
            cornerAt(corner, height - corner, 225, 240, 0.6)
            edge(0, height - corner, 0, corner, 305, 0.85)
            cornerAt(corner, corner, 315, 335, 1.0)
            return result
        }
    }
}
