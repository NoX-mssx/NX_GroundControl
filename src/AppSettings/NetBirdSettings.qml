import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

/// VPN -> NetBird: the NetBird networks links can choose, each with its server and the setup key that registers a
/// computer in it. NX drives the NetBird client installed on the computer (see NetBirdTunnel).
Rectangle {
    id:             root
    objectName:     "settingsPage_NetBird"
    color:          "transparent"   // sits in the settings page card
    anchors.fill:   parent

    readonly property real _margins:    ScreenTools.defaultFontPixelHeight
    readonly property real _fieldWidth: ScreenTools.defaultFontPixelWidth * 60
    readonly property var  _networks:   NetBirdTunnel.networks

    // Name of the network being edited, empty while adding one
    property string _originalName:  ""
    property string _message:       ""
    property bool   _showKey:       false

    readonly property var _links: (_networks.find(network => network.name === _originalName) ?? {}).links ?? []

    function _select(name) {
        const network = name !== "" ? NetBirdTunnel.network(name) : {}
        _originalName = network.name ?? ""
        nameField.text = network.name ?? ""
        urlField.text = network.managementUrl ?? ""
        keyField.text = network.setupKey ?? ""
        _showKey = false
        _message = ""
    }

    function _save() {
        const name = nameField.text.trim()
        _message = NetBirdTunnel.saveNetwork(_originalName, name, urlField.text, keyField.text)
        if (_message === "") {
            _select(name)
            savedToast.show(qsTr("Network \"%1\" saved").arg(name))
            // Room vehicles through the network get the change
            RoomManager.publishRoomLinks()
        }
    }

    onVisibleChanged:       if (visible) NetBirdTunnel.refreshNetworks()
    Component.onCompleted:  _select(_networks.length > 0 ? _networks[0].name : "")

    QGCPalette { id: qgcPal; colorGroupEnabled: true }

    QGCPopupDialogFactory {
        id:                 confirmFactory
        dialogComponent:    confirmComponent
    }

    Component {
        id: confirmComponent

        NxConfirmDialog { }
    }

    // ---- Networks ----
    ColumnLayout {
        id:                 networkList
        anchors.left:       parent.left
        anchors.top:        parent.top
        anchors.bottom:     parent.bottom
        anchors.margins:    _margins
        width:              ScreenTools.defaultFontPixelWidth * 38
        spacing:            _margins * 0.6

        RowLayout {
            Layout.fillWidth: true

            QGCLabel {
                Layout.fillWidth:   true
                text:               "NetBird"
                font.weight:        Font.ExtraBold
                font.pointSize:     ScreenTools.largeFontPointSize
            }
            QGCButton {
                text:       qsTr("+ New")
                primary:    true
                onClicked:  root._select("")
            }
        }

        QGCLabel {
            Layout.fillWidth:   true
            wrapMode:           Text.WordWrap
            color:              qgcPal.colorOrange
            visible:            !NetBirdTunnel.available
            text:               qsTr("The NetBird client is not installed on this computer: vehicles behind NetBird cannot be reached from here.")
        }
        QGCLabel {
            Layout.fillWidth:   true
            wrapMode:           Text.WordWrap
            color:              qgcPal.colorGrey
            visible:            root._networks.length === 0
            text:               qsTr("No networks yet. Add one and choose it in the link of a vehicle.")
        }

        QGCFlickable {
            Layout.fillWidth:   true
            Layout.fillHeight:  true
            contentHeight:      networkColumn.height
            clip:               true

            Column {
                id:         networkColumn
                width:      parent.width
                spacing:    _margins * 0.5

                Repeater {
                    model: root._networks

                    Rectangle {
                        id:             networkCard
                        width:          networkColumn.width
                        height:         networkCardColumn.implicitHeight + ScreenTools.defaultFontPixelHeight * 1.2
                        radius:         ScreenTools.defaultFontPixelHeight
                        color:          _selected ? Qt.rgba(79 / 255, 209 / 255, 197 / 255, 0.08) : (networkMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.07) : Qt.rgba(1, 1, 1, 0.04))
                        border.color:   _selected ? qgcPal.buttonHighlight : Qt.rgba(1, 1, 1, 0.10)

                        required property var modelData

                        readonly property bool _selected: modelData.name === root._originalName

                        Column {
                            id:                     networkCardColumn
                            anchors.left:           parent.left
                            anchors.right:          parent.right
                            anchors.leftMargin:     ScreenTools.defaultFontPixelWidth * 1.6
                            anchors.rightMargin:    anchors.leftMargin
                            anchors.verticalCenter: parent.verticalCenter

                            QGCLabel {
                                width:          parent.width
                                text:           networkCard.modelData.name
                                font.weight:    Font.ExtraBold
                                font.pointSize: ScreenTools.mediumFontPointSize
                                elide:          Text.ElideRight
                            }
                            QGCLabel {
                                width:          parent.width
                                color:          qgcPal.colorGrey
                                font.pointSize: ScreenTools.smallFontPointSize
                                elide:          Text.ElideRight
                                text: [ networkCard.modelData.managementUrl !== "" ? networkCard.modelData.managementUrl : qsTr("NetBird cloud"),
                                        networkCard.modelData.hasKey ? "" : qsTr("no setup key"),
                                        networkCard.modelData.links.join(", ") ].filter(part => part !== "").join(" · ")
                            }
                        }

                        MouseArea {
                            id:             networkMouse
                            anchors.fill:   parent
                            hoverEnabled:   true
                            onClicked:      root._select(networkCard.modelData.name)
                        }
                    }
                }
            }
        }
    }

    // ---- The chosen network ----
    Item {
        anchors.left:       networkList.right
        anchors.right:      parent.right
        anchors.top:        parent.top
        anchors.bottom:     parent.bottom
        anchors.leftMargin: _margins

        QGCFlickable {
            anchors.left:       parent.left
            anchors.right:      parent.right
            anchors.top:        parent.top
            anchors.bottom:     editorFooter.top
            anchors.margins:    _margins
            contentHeight:      editorColumn.height
            clip:               true

            ColumnLayout {
                id:         editorColumn
                width:      Math.min(parent.width, root._fieldWidth)
                spacing:    _margins

                ColumnLayout {
                    Layout.fillWidth:   true
                    spacing:            ScreenTools.defaultFontPixelHeight * 0.3

                    QGCLabel {
                        text:           qsTr("Network name")
                        color:          qgcPal.colorGrey
                        font.weight:    Font.DemiBold
                    }
                    QGCTextField {
                        id:                 nameField
                        Layout.fillWidth:   true
                        placeholderText:    qsTr("Any name, e.g. Volia")
                        font.weight:        Font.ExtraBold
                    }
                }

                ColumnLayout {
                    Layout.fillWidth:   true
                    spacing:            ScreenTools.defaultFontPixelHeight * 0.3

                    QGCLabel {
                        text:           qsTr("Management Server")
                        color:          qgcPal.colorGrey
                        font.weight:    Font.DemiBold
                    }
                    QGCTextField {
                        id:                 urlField
                        Layout.fillWidth:   true
                        placeholderText:    qsTr("NetBird cloud, or https://your-server:443")
                    }
                }

                ColumnLayout {
                    Layout.fillWidth:   true
                    spacing:            ScreenTools.defaultFontPixelHeight * 0.3

                    QGCLabel {
                        text:           qsTr("Setup Key")
                        color:          qgcPal.colorGrey
                        font.weight:    Font.DemiBold
                    }
                    RowLayout {
                        Layout.fillWidth:   true
                        spacing:            ScreenTools.defaultFontPixelWidth

                        QGCTextField {
                            id:                 keyField
                            Layout.fillWidth:   true
                            echoMode:           root._showKey ? TextInput.Normal : TextInput.Password
                            placeholderText:    qsTr("Reusable key from the NetBird dashboard")
                        }
                        QGCButton {
                            text:       root._showKey ? qsTr("Hide") : qsTr("Show")
                            onClicked:  root._showKey = !root._showKey
                        }
                    }
                }

                QGCLabel {
                    Layout.fillWidth:   true
                    wrapMode:           Text.WordWrap
                    color:              qgcPal.colorGrey
                    font.pointSize:     ScreenTools.smallFontPointSize
                    text:               qsTr("NX Rover connects the network with the link, in its own profile of the NetBird client, and brings the profile used before back afterwards. The key registers each computer the first time; operators of the room get it with the vehicle. Use a reusable key with a limit or an end date, and remove a computer in the NetBird dashboard to shut it out. A renamed network registers the computers again.")
                }
                QGCLabel {
                    Layout.fillWidth:   true
                    wrapMode:           Text.WordWrap
                    visible:            root._links.length > 0
                    text:               qsTr("Links: %1").arg(root._links.join(", "))
                }
            }
        }

        ColumnLayout {
            id:                 editorFooter
            anchors.left:       parent.left
            anchors.right:      parent.right
            anchors.bottom:     parent.bottom
            anchors.margins:    _margins
            spacing:            _margins * 0.5

            QGCLabel {
                Layout.fillWidth:   true
                wrapMode:           Text.WordWrap
                color:              qgcPal.colorOrange
                text:               root._message
                visible:            root._message !== ""
            }

            RowLayout {
                Layout.fillWidth: true

                QGCButton {
                    text:       qsTr("Delete network")
                    enabled:    root._originalName !== ""
                    textColor:  qgcPal.warningText
                    onClicked: confirmFactory.open({
                        title:      qsTr("Delete Network"),
                        message:    qsTr("Delete the NetBird network \"%1\"?").arg(root._originalName)
                                    + (root._links.length > 0 ? " " + qsTr("These links will connect without it: %1.").arg(root._links.join(", ")) : ""),
                        action:     function () {
                            NetBirdTunnel.deleteNetwork(root._originalName)
                            root._select(root._networks.length > 0 ? root._networks[0].name : "")
                            RoomManager.publishRoomLinks()
                        }
                    })
                }
                Item { Layout.fillWidth: true }
                QGCButton {
                    text:       qsTr("Cancel")
                    onClicked:  root._select(root._originalName)
                }
                QGCButton {
                    text:       qsTr("Save")
                    primary:    true
                    fontWeight: Font.ExtraBold
                    onClicked:  root._save()
                }
            }
        }
    }

    // "Saved" after a save, over the page's bottom
    NxSavedToast { id: savedToast }
}
