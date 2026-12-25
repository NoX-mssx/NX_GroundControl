import QtQuick
import QtQuick.Controls

import QGroundControl
import QGroundControl.Controls

/// Menu in the colours of the app: those of a button and its drop-down list
Menu {
    id:         control
    padding:    ScreenTools.defaultFontPixelHeight * 0.25

    readonly property QGCPalette _palette: QGCPalette { colorGroupEnabled: true }

    background: Rectangle {
        implicitWidth:  ScreenTools.defaultFontPixelWidth * 24
        implicitHeight: ScreenTools.defaultFontPixelHeight * 2
        radius:         ScreenTools.defaultFontPixelHeight * 0.5
        color:          control._palette.button
        border.color:   control._palette.buttonBorder
    }
}
