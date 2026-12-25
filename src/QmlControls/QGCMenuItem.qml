import QtQuick
import QtQuick.Controls

import QGroundControl
import QGroundControl.Controls

MenuItem {
    id: control
    // MenuItem doesn't support !visible so we have to hack it in
    height:             visible ? implicitHeight : 0
    leftPadding:        ScreenTools.defaultFontPixelWidth * 1.2
    rightPadding:       leftPadding
    font.pointSize:     ScreenTools.defaultFontPointSize
    font.family:        ScreenTools.normalFontFamily
    palette.windowText: qgcPal.buttonText

    QGCPalette { id: qgcPal; colorGroupEnabled: control.enabled }

    // The item under the mouse is lit in the accent colour, paler than a chosen button
    background: Rectangle {
        implicitWidth:  ScreenTools.defaultFontPixelWidth * 24
        implicitHeight: ScreenTools.defaultFontPixelHeight * 2
        radius:         ScreenTools.defaultFontPixelHeight * 0.35
        color:          qgcPal.buttonHighlight
        opacity:        !control.enabled ? 0 : (control.down ? 0.75 : (control.highlighted ? 0.5 : 0))
    }
}
