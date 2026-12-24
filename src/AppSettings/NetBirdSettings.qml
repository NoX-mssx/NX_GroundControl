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

    /// The network being tried, while it is the one shown
    readonly property var  _checked:    NetBirdTunnel.checked.network !== undefined && NetBirdTunnel.checked.network === _originalName ? NetBirdTunnel.checked : {}
    readonly property bool _checking:   _checked.network !== undefined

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

    function _changed() {
        const stored = NetBirdTunnel.network(_originalName)
        return nameField.text.trim() !== (stored.name ?? "") || urlField.text.trim() !== (stored.managementUrl ?? "")
                || keyField.text.trim() !== (stored.setupKey ?? "")
    }

    // A network tried here goes down with the page
    onVisibleChanged: {
        if (visible) {
            NetBirdTunnel.refreshNetworks()
        } else {
            NetBirdTunnel.endCheck()
        }
    }
    Component.onDestruction: NetBirdTunnel.endCheck()
    on_OriginalNameChanged: {
        if (NetBirdTunnel.checked.network !== undefined && NetBirdTunnel.checked.network !== _originalName) {
            NetBirdTunnel.endCheck()
        }
    }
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
                    text:               qsTr("With a reusable setup key every computer joins the network by itself the first time it connects to a vehicle: operators need no NetBird accounts, and get the key from the room with the vehicle. The computers are named NX-<name in the room> in the NetBird dashboard.")
                                        + "\n\n" + qsTr("Without a key everyone signs in to a NetBird account of his own in the browser, and again when the sign-in expires, which can happen while driving.")
                                        + "\n\n" + qsTr("To shut an operator out, remove him from the room first, then delete his computer in the NetBird dashboard. A renamed network registers the computers again.")
                }
                QGCLabel {
                    Layout.fillWidth:   true
                    wrapMode:           Text.WordWrap
                    visible:            root._links.length > 0
                    text:               qsTr("Links: %1").arg(root._links.join(", "))
                }

                // ---- Does it work, and what is in it ----
                RowLayout {
                    Layout.fillWidth:   true
                    spacing:            ScreenTools.defaultFontPixelWidth
                    visible:            NetBirdTunnel.available

                    QGCButton {
                        text:       root._checking && root._checked.error === undefined ? qsTr("Disconnect") : qsTr("Try the connection")
                        enabled:    nameField.text.trim() !== ""
                        onClicked: {
                            if (root._checking && root._checked.error === undefined) {
                                NetBirdTunnel.endCheck()
                                return
                            }
                            if (root._changed()) {
                                root._save()
                            }
                            if (root._message === "") {
                                NetBirdTunnel.check(root._originalName)
                            }
                        }
                    }
                    QGCLabel {
                        Layout.fillWidth:   true
                        wrapMode:           Text.WordWrap
                        color:              root._checked.error !== undefined ? qgcPal.colorOrange
                                                : (root._checked.connected === true ? qgcPal.colorGreen : qgcPal.colorGrey)
                        text: {
                            const checked = root._checked
                            if (!root._checking) return qsTr("Connects this computer to the network now and lists what is in it.")
                            if (checked.error !== undefined) return checked.error
                            if (checked.note !== undefined) return checked.note
                            if (checked.busy) return qsTr("Connecting...")
                            if (!checked.connected) return qsTr("Waiting for the NetBird server...")
                            return qsTr("Connected. This computer: %1, %2").arg(checked.address).arg(checked.name)
                        }
                    }
                }

                ColumnLayout {
                    Layout.fillWidth:   true
                    spacing:            ScreenTools.defaultFontPixelHeight * 0.3
                    visible:            root._checked.connected === true

                    QGCLabel {
                        text:           root._checked.devices && root._checked.devices.length > 0
                                        ? qsTr("Devices this computer can reach. The address of a vehicle goes into its link.")
                                        : qsTr("This computer reaches no devices yet. Check the access rules (Policies) in the NetBird dashboard.")
                        color:          qgcPal.colorGrey
                        font.pointSize: ScreenTools.smallFontPointSize
                    }

                    Repeater {
                        model: root._checked.devices || []

                        Rectangle {
                            Layout.fillWidth:   true
                            implicitHeight:     deviceRow.implicitHeight + ScreenTools.defaultFontPixelHeight * 0.4
                            radius:             ScreenTools.defaultFontPixelHeight * 0.5
                            color:              Qt.rgba(1, 1, 1, 0.03)

                            required property var modelData

                            RowLayout {
                                id:                     deviceRow
                                anchors.left:           parent.left
                                anchors.right:          parent.right
                                anchors.leftMargin:     ScreenTools.defaultFontPixelWidth
                                anchors.rightMargin:    ScreenTools.defaultFontPixelWidth * 0.6
                                anchors.verticalCenter: parent.verticalCenter
                                spacing:                ScreenTools.defaultFontPixelWidth

                                Rectangle {
                                    Layout.preferredWidth:  ScreenTools.defaultFontPixelHeight * 0.6
                                    Layout.preferredHeight: Layout.preferredWidth
                                    radius:                 width / 2
                                    color:                  modelData.connected ? qgcPal.colorGreen : qgcPal.colorGrey
                                }
                                QGCLabel {
                                    Layout.fillWidth:   true
                                    text:               modelData.name !== "" ? modelData.name : modelData.address
                                    elide:              Text.ElideRight
                                }
                                QGCLabel {
                                    text:   modelData.address
                                    color:  qgcPal.colorGrey
                                }
                                QGCButton {
                                    text:       qsTr("Copy")
                                    onClicked:  QGroundControl.copyToClipboard(modelData.address)
                                }
                            }
                        }
                    }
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
