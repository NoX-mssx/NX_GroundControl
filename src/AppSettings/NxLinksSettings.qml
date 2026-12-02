import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls
import QGroundControl.FactControls

/// Links page: the configured links as cards on the left, the selected one edited on the right.
Rectangle {
    id:             root
    objectName:     "settingsPage_CommLinks"
    color:          "transparent"   // sits in the settings page card
    anchors.fill:   parent

    readonly property real _margins:    ScreenTools.defaultFontPixelHeight
    property var _linkManager:          QGroundControl.linkManager

    /// Room whose links are listed: the current room when this computer is its admin, otherwise the computer's own links
    readonly property string _room:     RoomManager.currentRole === "admin" ? RoomManager.currentRoom : ""

    /// Rooms this computer administers: a link can be moved into one of them, or back to this computer
    readonly property var _adminRooms: RoomManager.rooms.filter(room => room.role === "admin" && room.status === "active")
    /// Room of the link being edited
    property string _editRoom: ""

    function _listed(config) {
        return config && !config.dynamic && config.room === _room
    }

    /// The room vehicle published from a link, or null
    function _board(config) {
        if (!config || config.room === "" || config.roomBoardId === "") {
            return null
        }
        const boards = RoomManager.boards
        for (let i = 0; i < boards.length; i++) {
            if (boards[i].boardId === config.roomBoardId) {
                return boards[i]
            }
        }
        return null
    }

    // Stored configuration selected in the list (null while adding a new link)
    property var originalConfig:    null
    // Working copy being edited (null when nothing is open)
    property var editingConfig:     null

    function _closeEditor() {
        if (editingConfig) {
            _linkManager.cancelConfigurationEditing(editingConfig)
        }
        editingConfig = null
        originalConfig = null
        editorLoader.active = false
    }

    function _openEditor(config) {
        _closeEditor()
        originalConfig = config
        _editRoom = config ? config.room : _room
        if (config && config.link) {
            // A connected link is shown but not edited; disconnect it first.
            editorLoader.active = true
            return
        }
        editingConfig = config ? _linkManager.startConfigurationEditing(config)
                               : _linkManager.createConfiguration(LinkConfiguration.TypeUdp, "")
        editorLoader.active = true
    }

    function _save() {
        if (!editingConfig || !editorLoader.item) {
            return
        }
        let editor = editorLoader.item
        if (editor.linkSettings) {
            editor.linkSettings.saveSettings()
        }
        editingConfig.name = editor.nameText
        // A link moved to another room leaves the old one first and becomes a new vehicle there
        if (originalConfig && originalConfig.room !== _editRoom && originalConfig.roomBoardId !== "") {
            RoomManager.unpublishLink(originalConfig)
            editingConfig.roomBoardId = ""
        }
        editingConfig.room = _editRoom
        // Each room has its own models and tunnels: a link going to another room takes copies of its own along
        if (_editRoom !== _room) {
            if (editingConfig.vehicleModel !== "") {
                VehicleModelManager.copyModelToRoom(editingConfig.vehicleModel, _room, _editRoom)
            }
            if (editingConfig.wireGuardProfile !== "") {
                WireGuardTunnel.copyProfileToRoom(editingConfig.wireGuardProfile, _room, _editRoom)
            }
            if (editingConfig.adminWireGuardProfile !== "") {
                WireGuardTunnel.copyProfileToRoom(editingConfig.adminWireGuardProfile, _room, _editRoom)
            }
        }
        // Read before the link manager takes the edited copy: saving an existing link deletes it
        const savedName = editingConfig.name
        if (originalConfig) {
            _linkManager.endConfigurationEditing(originalConfig, editingConfig)
        } else {
            editingConfig.dynamic = false
            _linkManager.endCreateConfiguration(editingConfig)
        }
        // The edited copy now belongs to the link manager.
        editingConfig = null
        originalConfig = null
        editorLoader.active = false
        RoomManager.publishRoomLinks()
        savedToast.show(qsTr("Link \"%1\" saved").arg(savedName))
    }

    /// Moves a link up or down by a number of listed cards
    function _moveLink(config, steps) {
        if (steps === 0) {
            return
        }
        const links = _linkManager.linkConfigurations
        const listed = []
        for (let i = 0; i < links.count; i++) {
            if (_listed(links.get(i))) {
                listed.push(i)
            }
        }
        const position = listed.findIndex(i => links.get(i) === config)
        if (position < 0) {
            return
        }
        const target = Math.max(0, Math.min(listed.length - 1, position + steps))
        _linkManager.moveConfiguration(listed[position], listed[target])
    }

    function _subtitle(config) {
        let parts = [ _linkManager.linkTypeStrings[config.linkType] ]
        if (config.vehicleModel !== "") parts.push(config.vehicleModel)
        if (config.viaHub) {
            parts.push(qsTr("tunnel through the room server"))
        } else if (config.wireGuardProfile !== "") {
            parts.push(config.wireGuardProfile)
        }
        if (config.boardId !== "") parts.push(qsTr("ID %1").arg(config.boardId))
        const board = _board(config)
        if (board && board.occupiedBy !== "") parts.push(qsTr("Driven by %1").arg(board.occupiedBy))
        return parts.join(" · ")
    }

    // Another room shows other links: an open editor belongs to the previous one
    on_RoomChanged: _closeEditor()

    Component.onDestruction: {
        if (editingConfig) {
            _linkManager.cancelConfigurationEditing(editingConfig)
        }
    }

    QGCPalette { id: qgcPal; colorGroupEnabled: true }

    // Deleting asks first
    QGCPopupDialogFactory {
        id:                 confirmFactory
        dialogComponent:    confirmComponent
    }

    Component {
        id: confirmComponent

        NxConfirmDialog { }
    }

    // ---- Left: the configured links ----
    ColumnLayout {
        id:                 listColumn
        anchors.left:       parent.left
        anchors.top:        parent.top
        anchors.bottom:     parent.bottom
        anchors.margins:    _margins
        width:              ScreenTools.defaultFontPixelWidth * 40
        spacing:            _margins * 0.6

        RowLayout {
            Layout.fillWidth:   true

            QGCLabel {
                Layout.fillWidth:   true
                text:               qsTr("Links")
                font.weight:        Font.ExtraBold
                font.pointSize:     ScreenTools.largeFontPointSize
            }
            QGCButton {
                text:       qsTr("+ Add")
                primary:    true
                onClicked:  root._openEditor(null)
            }
        }

        QGCFlickable {
            Layout.fillWidth:   true
            Layout.fillHeight:  true
            contentHeight:      linkListColumn.height
            clip:               true

            Column {
                id:         linkListColumn
                width:      parent.width
                spacing:    _margins * 0.5

                Repeater {
                    model: _linkManager.linkConfigurations

                    Rectangle {
                        id:         linkCard
                        width:      linkListColumn.width
                        height:     linkCardRow.implicitHeight + ScreenTools.defaultFontPixelHeight * 1.2
                        radius:     ScreenTools.defaultFontPixelHeight
                        visible:    root._listed(object)
                        color:      _selected ? Qt.rgba(79 / 255, 209 / 255, 197 / 255, 0.08) : (linkCardMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.07) : Qt.rgba(1, 1, 1, 0.04))
                        border.color: _selected ? qgcPal.buttonHighlight : Qt.rgba(1, 1, 1, 0.10)

                        readonly property bool _selected: root.originalConfig === object

                        z:          linkDrag.active ? 10 : 0
                        opacity:    linkDrag.active ? 0.85 : 1
                        transform:  Translate { y: linkDrag.active ? linkDrag.activeTranslation.y : 0 }

                        // Hold the card and drag it up or down to change the order. The step is counted in
                        // visible cards, since links made by the app itself are not listed.
                        // target is null: the card is moved visually only, the list order decides where it ends up
                        DragHandler {
                            id:                 linkDrag
                            target:             null
                            xAxis.enabled:      false
                            grabPermissions:    PointerHandler.CanTakeOverFromAnything

                            property real lastY: 0

                            onActiveTranslationChanged: if (active) lastY = activeTranslation.y
                            onActiveChanged: {
                                if (!active) {
                                    const steps = Math.round(lastY / (linkCard.height + linkListColumn.spacing))
                                    lastY = 0
                                    root._moveLink(object, steps)
                                }
                            }
                        }

                        MouseArea {
                            id:             linkCardMouse
                            anchors.fill:   parent
                            hoverEnabled:   true
                            onClicked:      root._openEditor(object)
                        }

                        RowLayout {
                            id:                     linkCardRow
                            anchors.left:           parent.left
                            anchors.right:          parent.right
                            anchors.leftMargin:     ScreenTools.defaultFontPixelWidth * 1.6
                            anchors.rightMargin:    ScreenTools.defaultFontPixelWidth
                            anchors.verticalCenter: parent.verticalCenter
                            spacing:                ScreenTools.defaultFontPixelWidth * 1.2

                            Rectangle {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelHeight * 0.55
                                Layout.preferredHeight: Layout.preferredWidth
                                radius:                 width / 2
                                color:                  object.link ? qgcPal.buttonHighlight : Qt.rgba(1, 1, 1, 0.3)
                            }

                            Column {
                                Layout.fillWidth: true

                                QGCLabel {
                                    width:          parent.width
                                    text:           object.name
                                    font.weight:    Font.ExtraBold
                                    font.pointSize: ScreenTools.mediumFontPointSize
                                    elide:          Text.ElideRight
                                }
                                QGCLabel {
                                    width:          parent.width
                                    text:           root._subtitle(object)
                                    color:          qgcPal.colorGrey
                                    font.pointSize: ScreenTools.smallFontPointSize
                                    elide:          Text.ElideRight
                                }
                            }

                            // On: the link is offered in the connect menu of the main screen
                            QGCCheckBox {
                                checked:            object.showInMenu
                                onClicked:          root._linkManager.setConfigurationShownInMenu(object, checked)

                                ToolTip.visible:    hovered
                                ToolTip.delay:      400
                                ToolTip.text:       qsTr("Show this link in the connect menu of the main screen")
                            }

                            QGCButton {
                                text:       object.linkActive ? qsTr("Disconnect") : qsTr("Connect")
                                onClicked: {
                                    if (object.linkActive) {
                                        root._linkManager.disconnectLinkConfiguration(object)
                                    } else {
                                        if (root.originalConfig === object) {
                                            root._closeEditor()
                                        }
                                        root._linkManager.createConnectedLink(object)
                                    }
                                }
                            }
                        }
                    }
                }

                QGCLabel {
                    width:      parent.width
                    wrapMode:   Text.WordWrap
                    text:       root._room !== "" ? qsTr("No vehicles in this room yet. Add a link: it becomes a vehicle of the room that you can give to operators in Access.")
                                                  : qsTr("No links yet. Add one to connect to a vehicle.")
                    color:      qgcPal.colorGrey
                    visible: {
                        const links = _linkManager.linkConfigurations
                        for (let i = 0; i < links.count; i++) {
                            if (root._listed(links.get(i))) {
                                return false
                            }
                        }
                        return true
                    }
                }
            }
        }
    }

    // ---- Right: editor ----
    Rectangle {
        id:                 editorCard
        anchors.left:       listColumn.right
        anchors.right:      parent.right
        anchors.top:        parent.top
        anchors.bottom:     parent.bottom
        anchors.margins:    _margins
        radius:             ScreenTools.defaultFontPixelHeight
        color:              Qt.rgba(1, 1, 1, 0.04)
        border.color:       Qt.rgba(1, 1, 1, 0.10)

        QGCLabel {
            anchors.centerIn:   parent
            text:               qsTr("Select a link on the left, or add a new one.")
            color:              qgcPal.colorGrey
            visible:            !editorLoader.active
        }

        Loader {
            id:                 editorLoader
            anchors.fill:       parent
            anchors.margins:    _margins
            active:             false
            sourceComponent:    root.editingConfig ? editorComponent : connectedComponent
        }
    }

    // Shown for a connected link
    Component {
        id: connectedComponent

        ColumnLayout {
            spacing: _margins

            QGCLabel {
                text:           root.originalConfig ? root.originalConfig.name : ""
                font.weight:    Font.ExtraBold
                font.pointSize: ScreenTools.largeFontPointSize
            }
            QGCLabel {
                Layout.fillWidth:   true
                wrapMode:           Text.WordWrap
                text:               qsTr("This link is connected. Disconnect it to change its settings.")
                color:              qgcPal.colorGrey
            }
            Item { Layout.fillHeight: true }
        }
    }

    Component {
        id: editorComponent

        Item {
            property alias nameText:    nameField.text
            property alias linkSettings: linkSettingsLoader.item

            QGCFlickable {
                id:                 editorFlickable
                anchors.left:       parent.left
                anchors.right:      parent.right
                anchors.top:        parent.top
                anchors.bottom:     footerRow.top
                anchors.bottomMargin: _margins
                contentHeight:      editorColumn.height
                clip:               true

                ColumnLayout {
                    id:         editorColumn
                    width:      Math.min(editorFlickable.width, ScreenTools.defaultFontPixelWidth * 90)
                    spacing:    ScreenTools.defaultFontPixelHeight / 2

                    QGCLabel {
                        text:           root.originalConfig ? root.originalConfig.name : qsTr("New link")
                        font.weight:    Font.ExtraBold
                        font.pointSize: ScreenTools.largeFontPointSize
                    }

                    RowLayout {
                        Layout.fillWidth:   true
                        spacing:            ScreenTools.defaultFontPixelWidth

                        QGCLabel { text: qsTr("Name") }
                        QGCTextField {
                            id:                 nameField
                            Layout.fillWidth:   true
                            text:               root.editingConfig.name
                            placeholderText:    qsTr("Enter name")
                        }
                    }

                    RowLayout {
                        Layout.fillWidth:   true
                        spacing:            ScreenTools.defaultFontPixelWidth

                        QGCLabel { text: qsTr("Board ID") }
                        QGCTextField {
                            Layout.fillWidth:   true
                            text:               root.editingConfig.boardId
                            placeholderText:    qsTr("Board number, e.g. 104")
                            onTextEdited:       root.editingConfig.boardId = text.trim()
                        }
                    }

                    // Links of a room are its vehicles, given to the room's operators. A copy of a room vehicle made
                    // from the room server stays in its room: its tunnel is the server's.
                    LabelledComboBox {
                        label:      qsTr("Room")
                        visible:    root._adminRooms.length > 0 && !root.editingConfig.viaHub
                        model:      [ qsTr("This computer") ].concat(root._adminRooms.map(room => room.name))
                        Component.onCompleted: currentIndex = root._adminRooms.findIndex(room => room.key === root._editRoom) + 1
                        onActivated: (index) => root._editRoom = index > 0 ? root._adminRooms[index - 1].key : ""
                    }

                    LabelledComboBox {
                        id:         vehicleModelCombo
                        label:      qsTr("Vehicle Model")
                        model:      [ qsTr("None") ].concat(VehicleModelManager.modelNames)
                        // Index 0 is "None"; a model deleted since the link was saved also falls back to it.
                        Component.onCompleted: currentIndex = VehicleModelManager.modelNames.indexOf(root.editingConfig.vehicleModel) + 1
                        onActivated: (index) => root.editingConfig.vehicleModel = index > 0 ? VehicleModelManager.modelNames[index - 1] : ""
                    }

                    QGCLabel {
                        Layout.fillWidth:   true
                        wrapMode:           Text.WordWrap
                        visible:            root.editingConfig.viaHub
                        text:               qsTr("Tunnels: through the room server, with this computer's key. The driving tunnel is taken like an operator's; the admin tunnel for \"Admin view\" serves one admin at a time.")
                    }

                    LabelledComboBox {
                        label:      qsTr("WireGuard Tunnel")
                        model:      [ qsTr("None") ].concat(WireGuardTunnel.profileNames)
                        visible:    WireGuardTunnel.available && !root.editingConfig.viaHub
                        // Index 0 is "None"; a tunnel deleted since the link was saved also falls back to it.
                        Component.onCompleted: currentIndex = WireGuardTunnel.profileNames.indexOf(root.editingConfig.wireGuardProfile) + 1
                        onActivated: (index) => root.editingConfig.wireGuardProfile = index > 0 ? WireGuardTunnel.profileNames[index - 1] : ""
                    }

                    // The admin's own tunnel to this vehicle: Access → an operator driving it → "Admin" watches its
                    // cameras, Starlink position and ping through it, without taking the vehicle. Never sent to operators.
                    LabelledComboBox {
                        label:      qsTr("Admin Tunnel")
                        model:      [ qsTr("None") ].concat(WireGuardTunnel.profileNames)
                        visible:    WireGuardTunnel.available && root._editRoom !== "" && !root.editingConfig.viaHub
                        Component.onCompleted: currentIndex = WireGuardTunnel.profileNames.indexOf(root.editingConfig.adminWireGuardProfile) + 1
                        onActivated: (index) => root.editingConfig.adminWireGuardProfile = index > 0 ? WireGuardTunnel.profileNames[index - 1] : ""
                    }

                    // A vehicle connected through the room server is taken there first: never on its own at start
                    QGCCheckBoxSlider {
                        Layout.fillWidth:   true
                        visible:            !root.editingConfig.viaHub
                        text:               qsTr("Automatically Connect on Start")
                        checked:            root.editingConfig.autoConnect
                        onCheckedChanged:   root.editingConfig.autoConnect = checked
                    }

                    // Stock option for very slow links: it stops joystick control altogether, which is never
                    // wanted here, so it is not offered.
                    QGCCheckBoxSlider {
                        Layout.fillWidth:   true
                        text:               qsTr("High Latency")
                        checked:            root.editingConfig.highLatency
                        onCheckedChanged:   root.editingConfig.highLatency = checked
                        visible:            false
                    }

                    SettingsGroupLayout {
                        Layout.fillWidth:   true
                        heading:            qsTr("Link Quality")

                        RowLayout {
                            Layout.fillWidth:   true
                            spacing:            ScreenTools.defaultFontPixelWidth

                            QGCLabel { text: qsTr("Ping address") }
                            QGCTextField {
                                Layout.fillWidth:   true
                                text:               root.editingConfig.pingAddress
                                placeholderText:    qsTr("Vehicle router, e.g. 10.30.1.101")
                                onTextEdited:       root.editingConfig.pingAddress = text.trim()
                            }
                        }

                        // Where the GPS menu of the drive screen gets the Starlink dish's position from
                        RowLayout {
                            Layout.fillWidth:   true
                            spacing:            ScreenTools.defaultFontPixelWidth

                            QGCLabel { text: qsTr("Starlink address") }
                            QGCTextField {
                                Layout.fillWidth:   true
                                text:               root.editingConfig.starlinkAddress
                                placeholderText:    qsTr("Dish API through the tunnel; empty: ping address, port 9200")
                                onTextEdited:       root.editingConfig.starlinkAddress = text.trim()
                            }
                        }

                        QGCCheckBoxSlider {
                            Layout.fillWidth:   true
                            text:               qsTr("Limit throttle on high ping")
                            checked:            root.editingConfig.throttleLimitEnabled
                            onCheckedChanged:   root.editingConfig.throttleLimitEnabled = checked
                        }

                        RowLayout {
                            Layout.fillWidth:   true
                            spacing:            ScreenTools.defaultFontPixelWidth
                            enabled:            root.editingConfig.throttleLimitEnabled

                            QGCLabel { text: qsTr("Above") }
                            QGCTextField {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                                text:                   root.editingConfig.pingThreshold1Ms
                                numericValuesOnly:      true
                                validator:              IntValidator { bottom: 1; top: 10000 }
                                onTextEdited:           root.editingConfig.pingThreshold1Ms = parseInt(text) || 0
                            }
                            QGCLabel { text: qsTr("ms throttle") }
                            QGCTextField {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 6
                                text:                   root.editingConfig.throttlePercent1
                                numericValuesOnly:      true
                                validator:              IntValidator { bottom: 0; top: 100 }
                                onTextEdited:           root.editingConfig.throttlePercent1 = parseInt(text) || 0
                            }
                            QGCLabel { text: qsTr("%") }
                        }

                        RowLayout {
                            Layout.fillWidth:   true
                            spacing:            ScreenTools.defaultFontPixelWidth
                            enabled:            root.editingConfig.throttleLimitEnabled

                            QGCLabel { text: qsTr("Above") }
                            QGCTextField {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                                text:                   root.editingConfig.pingThreshold2Ms
                                numericValuesOnly:      true
                                validator:              IntValidator { bottom: 1; top: 10000 }
                                onTextEdited:           root.editingConfig.pingThreshold2Ms = parseInt(text) || 0
                            }
                            QGCLabel { text: qsTr("ms throttle") }
                            QGCTextField {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 6
                                text:                   root.editingConfig.throttlePercent2
                                numericValuesOnly:      true
                                validator:              IntValidator { bottom: 0; top: 100 }
                                onTextEdited:           root.editingConfig.throttlePercent2 = parseInt(text) || 0
                            }
                            QGCLabel { text: qsTr("%") }
                        }
                    }

                    LabelledComboBox {
                        label:                  qsTr("Type")
                        enabled:                root.originalConfig == null
                        model:                  _linkManager.linkTypeStrings
                        Component.onCompleted:  comboBox.currentIndex = root.editingConfig.linkType

                        onActivated: (index) => {
                            if (index !== root.editingConfig.linkType) {
                                var name = nameField.text
                                root.editingConfig = root._linkManager.createConfiguration(index, name)
                            }
                        }
                    }

                    Loader {
                        id:     linkSettingsLoader
                        source: root.editingConfig && root.editingConfig.settingsURL ? root.editingConfig.settingsURL : ""
                        asynchronous: true

                        property var subEditConfig:         root.editingConfig
                        property int _firstColumnWidth:     ScreenTools.defaultFontPixelWidth * 12
                        property int _secondColumnWidth:    ScreenTools.defaultFontPixelWidth * 30
                        property int _rowSpacing:           ScreenTools.defaultFontPixelHeight / 2
                        property int _colSpacing:           ScreenTools.defaultFontPixelWidth / 2

                        onStatusChanged: {
                            if (status === Loader.Error) {
                                console.warn("Failed to load link settings page:", source)
                            }
                        }
                    }
                }
            }

            RowLayout {
                id:             footerRow
                anchors.left:   parent.left
                anchors.right:  parent.right
                anchors.bottom: parent.bottom

                QGCButton {
                    text:       qsTr("Delete link")
                    visible:    root.originalConfig !== null
                    textColor:  qgcPal.warningText
                    onClicked: {
                        let config = root.originalConfig
                        confirmFactory.open({
                            title:      qsTr("Delete Link"),
                            message:    config.room !== "" ? qsTr("Delete the link \"%1\"? The operators of the room lose this vehicle.").arg(config.name)
                                                           : qsTr("Delete the link \"%1\"?").arg(config.name),
                            action:     function () {
                                root._closeEditor()
                                // Operators lose the vehicle with the link
                                RoomManager.unpublishLink(config)
                                root._linkManager.removeConfiguration(config)
                            }
                        })
                    }
                }
                Item { Layout.fillWidth: true }
                QGCButton {
                    text:       qsTr("Cancel")
                    onClicked:  root._closeEditor()
                }
                QGCButton {
                    text:       qsTr("Save")
                    primary:    true
                    fontWeight: Font.ExtraBold
                    enabled:    nameField.text !== ""
                    onClicked:  root._save()
                }
            }
        }
    }

    // "Saved" after a save, over the page's bottom
    NxSavedToast { id: savedToast }
}
