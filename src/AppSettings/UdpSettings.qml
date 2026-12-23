import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

ColumnLayout {
    spacing: _rowSpacing

    function saveSettings() {
        // No need
    }

    QGCLabel {
        Layout.preferredWidth: _secondColumnWidth
        Layout.fillWidth:       true
        font.pointSize:         ScreenTools.smallFontPointSize
        wrapMode:               Text.WordWrap
        text:                   qsTr("Note: For best perfomance, please disable AutoConnect to UDP devices on the General page.")
    }

    RowLayout {
        spacing: _colSpacing

        QGCLabel { text: qsTr("Port") }
        QGCTextField {
            id:                     portField
            text:                   subEditConfig ? subEditConfig.localPort.toString() : ""
            focus:                  true
            Layout.preferredWidth:  _secondColumnWidth
            inputMethodHints:       Qt.ImhFormattedNumbersOnly
            // An emptied field (while typing) is no port: 0 to 65535 only, 0 being any free port
            onTextChanged: {
                const port = parseInt(portField.text)
                if (subEditConfig && !isNaN(port) && port >= 0 && port <= 65535) {
                    subEditConfig.localPort = port
                }
            }
        }
    }

    QGCLabel { text: qsTr("Server Addresses (optional)") }

    Repeater {
        model: subEditConfig ? subEditConfig.hostList : []

        delegate: RowLayout {
            Layout.fillWidth:   true
            spacing:            _colSpacing

            // A long address wraps instead of running under the button; hovered, it shows whole
            QGCLabel {
                id:                     hostLabel
                Layout.fillWidth:       true
                Layout.minimumWidth:    _secondColumnWidth
                text:                   modelData
                wrapMode:               Text.WrapAnywhere

                HoverHandler { id: hostHover }
                ToolTip.visible:        hostHover.hovered
                ToolTip.delay:          400
                ToolTip.text:           modelData
            }

            QGCButton {
                text:       qsTr("Remove")
                onClicked:  subEditConfig.removeHost(modelData)
            }
        }
    }

    RowLayout {
        Layout.fillWidth:   true
        spacing:            _colSpacing

        QGCTextField {
            id:                     hostField
            Layout.fillWidth:       true
            Layout.minimumWidth:    _secondColumnWidth
            placeholderText:        qsTr("IP or hostname, e.g. 127.0.0.1:14550 or my-drone.local:14550")
        }
        QGCButton {
            text:       qsTr("Add Server")
            enabled:    hostField.text !== ""
            onClicked: {
                subEditConfig.addHost(hostField.text)
                hostField.text = ""
            }
        }
    }
}
