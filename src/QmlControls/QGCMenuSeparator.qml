import QtQuick
import QtQuick.Controls

import QGroundControl
import QGroundControl.Controls

MenuSeparator {
    id: control

    QGCPalette { id: qgcPal; colorGroupEnabled: true }

    contentItem: Rectangle {
        implicitHeight: 1
        color:          qgcPal.buttonBorder
    }
}
