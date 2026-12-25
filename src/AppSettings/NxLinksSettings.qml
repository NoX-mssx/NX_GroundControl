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

    /// Search text in lower case; empty shows every link
    property string _search:        ""
    /// Folder whose name is being edited on its header, or null
    property var    _renaming:      null
    property bool   _addingFolder:  false
    property string _folderError:   ""

    /// The folders in order: the ones LinkFolders keeps, then any only links name (made by another admin of the room)
    readonly property var _folders: {
        LinkFolders.names   // arranged again when the stored order changes
        const links = _linkManager.linkConfigurations
        const used = []
        for (let i = 0; i < links.count; i++) {
            const config = links.get(i)
            if (_listed(config)) {
                used.push(config.folder)
            }
        }
        return LinkFolders.arrange(used)
    }
    /// The groups of the list: each folder, then the links without one. Without folders, one plain list.
    readonly property var _sections: _folders.length > 0 ? _folders.concat([ "" ]) : [ "" ]

    function _matches(config) {
        if (_search === "") {
            return true
        }
        return [ config.name, config.boardId, config.vehicleModel, config.wireGuardProfile, config.adminWireGuardProfile, config.pritunlProfileName ]
            .some(text => String(text).toLowerCase().indexOf(_search) >= 0)
    }

    function _inSection(config, folder) {
        return _listed(config) && config.folder === folder && _matches(config)
    }

    /// A group's links: all, found by the search, offered in the connect menu, connected
    function _stats(folder) {
        const links = _linkManager.linkConfigurations
        let stats = { count: 0, found: 0, shown: 0, connected: 0 }
        for (let i = 0; i < links.count; i++) {
            const config = links.get(i)
            if (!_listed(config) || config.folder !== folder) {
                continue
            }
            stats.count++
            if (_matches(config)) {
                stats.found++
            }
            if (config.showInMenu) {
                stats.shown++
            }
            if (config.linkActive) {
                stats.connected++
            }
        }
        return stats
    }

    function _moveFolder(folder, steps) {
        const order = _folders.slice()
        const from = order.indexOf(folder)
        const to = from + steps
        if (from < 0 || to < 0 || to >= order.length) {
            return
        }
        order.splice(to, 0, order.splice(from, 1)[0])
        LinkFolders.setOrder(order)
    }

    function _addFolder(name) {
        _folderError = LinkFolders.add(name)
        if (_folderError === "") {
            _addingFolder = false
        }
    }

    function _renameFolder(from, to) {
        _folderError = LinkFolders.rename(from, to)
        if (_folderError === "") {
            _renaming = null
            // Room vehicles carry their folder to the other admins
            RoomManager.publishRoomLinks()
        }
    }

    // Stored configuration selected in the list (null while adding a new link)
    property var originalConfig:    null
    // Working copy being edited (null when nothing is open)
    property var editingConfig:     null
    /// The edited link names a Pritunl folder or profile
    readonly property bool _pritunlSet: !!editingConfig && (editingConfig.pritunlFolder !== "" || editingConfig.pritunlFolderName !== ""
                                                            || editingConfig.pritunlProfile !== "" || editingConfig.pritunlProfileName !== "")
    /// The Pritunl folders of the room the edited link belongs to
    readonly property var _pritunlFolders: _editRoom !== "" && _editRoom === RoomManager.currentRoom ? (RoomManager.pritunlPool.folders || []) : []
    /// The edited link goes through a NetBird network
    readonly property bool _netbirdSet: !!editingConfig && editingConfig.netbirdNetwork !== ""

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
            if (editingConfig.videoTemplate !== "") {
                VideoTemplates.copyToRoom(editingConfig.videoTemplate, _room, _editRoom)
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

    /// Moves a link up or down by a number of cards shown in its folder
    function _moveLink(config, steps) {
        if (steps === 0) {
            return
        }
        const links = _linkManager.linkConfigurations
        const listed = []
        for (let i = 0; i < links.count; i++) {
            if (_inSection(links.get(i), config.folder)) {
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
        const pritunl = config.pritunlProfileName !== "" ? config.pritunlProfileName : config.pritunlProfile
        let parts = [ _linkManager.linkTypeStrings[config.linkType] ]
        if (config.vehicleModel !== "") parts.push(config.vehicleModel)
        if (config.viaHub) {
            parts.push(qsTr("tunnel through the room server"))
        } else if (config.wireGuardProfile !== "") {
            parts.push(config.wireGuardProfile)
        }
        if (config.pritunlFolderName !== "") {
            parts.push(qsTr("Pritunl folder: %1").arg(config.pritunlFolderName))
        } else if (pritunl !== "") {
            parts.push(qsTr("Pritunl: %1").arg(pritunl))
        }
        if (config.netbirdNetwork !== "") parts.push(qsTr("NetBird: %1").arg(config.netbirdNetwork))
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

    // ---- Left: the configured links, by folder ----
    ColumnLayout {
        id:                 listColumn
        anchors.left:       parent.left
        anchors.top:        parent.top
        anchors.bottom:     parent.bottom
        anchors.margins:    _margins
        width:              ScreenTools.defaultFontPixelWidth * 46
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
                text:       qsTr("+ Folder")
                onClicked: {
                    root._folderError = ""
                    root._renaming = null
                    root._addingFolder = true
                }
            }
            QGCButton {
                text:       qsTr("+ Add")
                primary:    true
                onClicked:  root._openEditor(null)
            }
        }

        // A new folder: its name, then Enter
        RowLayout {
            Layout.fillWidth:   true
            visible:            root._addingFolder
            spacing:            ScreenTools.defaultFontPixelWidth

            QGCTextField {
                id:                 newFolderField
                Layout.fillWidth:   true
                placeholderText:    qsTr("Folder name, e.g. NRK")
                onVisibleChanged: {
                    if (visible) {
                        text = ""
                        forceActiveFocus()
                    }
                }
                onAccepted:             root._addFolder(text)
                Keys.onEscapePressed:   root._addingFolder = false
            }
            QGCButton {
                text:       qsTr("Add")
                primary:    true
                enabled:    newFolderField.text.trim() !== ""
                onClicked:  root._addFolder(newFolderField.text)
            }
            QGCButton {
                text:       qsTr("Cancel")
                onClicked: {
                    root._folderError = ""
                    root._addingFolder = false
                }
            }
        }

        QGCLabel {
            Layout.fillWidth:   true
            visible:            root._folderError !== ""
            wrapMode:           Text.WordWrap
            color:              qgcPal.colorOrange
            text:               root._folderError
        }

        QGCTextField {
            Layout.fillWidth:   true
            placeholderText:    qsTr("Search: name, board ID, model, tunnel")
            onTextChanged:      root._search = text.trim().toLowerCase()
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
                    model: root._sections

                    // A folder: its header, then its links. Without folders, the links alone.
                    Rectangle {
                        id:             section
                        width:          linkListColumn.width
                        height:         sectionColumn.height + _pad * 2
                        radius:         ScreenTools.defaultFontPixelHeight
                        color:          _framed ? Qt.rgba(1, 1, 1, 0.025) : "transparent"
                        border.color:   _framed ? Qt.rgba(1, 1, 1, 0.08) : "transparent"
                        visible:        root._search !== "" ? _stats.found > 0 : (_folder !== "" || _stats.count > 0 || !_framed)

                        required property string modelData

                        readonly property string _folder:       modelData
                        readonly property bool   _framed:       root._folders.length > 0
                        readonly property real   _pad:          _framed ? ScreenTools.defaultFontPixelHeight * 0.3 : 0
                        readonly property var    _stats:        root._stats(_folder)
                        readonly property bool   _expanded:     root._search !== "" || LinkFolders.collapsed.indexOf(_folder) < 0
                        readonly property bool   _renamingThis: root._renaming === _folder

                        Column {
                            id:                 sectionColumn
                            anchors.left:       parent.left
                            anchors.right:      parent.right
                            anchors.top:        parent.top
                            anchors.margins:    section._pad
                            spacing:            _margins * 0.4

                            RowLayout {
                                width:      parent.width
                                visible:    section._framed
                                spacing:    ScreenTools.defaultFontPixelWidth * 0.8

                                // The arrow and the name fold and unfold the folder
                                Item {
                                    Layout.fillWidth:       true
                                    Layout.preferredHeight: ScreenTools.defaultFontPixelHeight * 2
                                    visible:                !section._renamingThis

                                    RowLayout {
                                        anchors.fill:       parent
                                        anchors.leftMargin: ScreenTools.defaultFontPixelWidth * 0.6
                                        spacing:            ScreenTools.defaultFontPixelWidth * 0.8

                                        QGCColoredImage {
                                            Layout.preferredWidth:  ScreenTools.defaultFontPixelHeight * 0.9
                                            Layout.preferredHeight: Layout.preferredWidth
                                            sourceSize.height:      Layout.preferredHeight
                                            source:                 "/res/nx/ChevronDown.svg"
                                            color:                  qgcPal.colorGrey
                                            rotation:               section._expanded ? 0 : -90
                                        }
                                        QGCColoredImage {
                                            Layout.preferredWidth:  ScreenTools.defaultFontPixelHeight
                                            Layout.preferredHeight: Layout.preferredWidth
                                            sourceSize.height:      Layout.preferredHeight
                                            source:                 "/res/nx/Folder.svg"
                                            color:                  qgcPal.buttonHighlight
                                            visible:                section._folder !== ""
                                        }
                                        QGCLabel {
                                            Layout.fillWidth:   true
                                            text:               section._folder !== "" ? section._folder : qsTr("No folder")
                                            font.weight:        Font.ExtraBold
                                            elide:              Text.ElideRight
                                        }
                                        QGCLabel {
                                            text:           section._stats.count
                                            color:          qgcPal.colorGrey
                                            font.pointSize: ScreenTools.smallFontPointSize
                                        }
                                        // Connected links of the folder, in the colour of a connected card's dot
                                        QGCLabel {
                                            visible:        section._stats.connected > 0
                                            text:           "● " + section._stats.connected
                                            color:          qgcPal.buttonHighlight
                                            font.pointSize: ScreenTools.smallFontPointSize
                                        }
                                    }

                                    MouseArea {
                                        anchors.fill:   parent
                                        enabled:        root._search === ""
                                        cursorShape:    Qt.PointingHandCursor
                                        onClicked:      LinkFolders.setCollapsed(section._folder, section._expanded)
                                    }
                                }

                                QGCTextField {
                                    id:                     renameField
                                    Layout.fillWidth:       true
                                    visible:                section._renamingThis
                                    onVisibleChanged: {
                                        if (visible) {
                                            text = section._folder
                                            selectAll()
                                            forceActiveFocus()
                                        }
                                    }
                                    onAccepted:             root._renameFolder(section._folder, text)
                                    Keys.onEscapePressed:   root._renaming = null
                                }
                                QGCButton {
                                    visible:    section._renamingThis
                                    text:       qsTr("OK")
                                    primary:    true
                                    onClicked:  root._renameFolder(section._folder, renameField.text)
                                }

                                // All the folder's links in the connect menu, or none of them. Dimmed when only some are.
                                QGCCheckBox {
                                    visible:            !section._renamingThis && section._stats.count > 0
                                    checkable:          false
                                    checked:            section._stats.shown > 0
                                    opacity:            (section._stats.shown > 0 && section._stats.shown < section._stats.count) ? 0.5 : 1
                                    onClicked:          LinkFolders.setShownInMenu(section._folder, section._stats.shown < section._stats.count)

                                    ToolTip.visible:    hovered
                                    ToolTip.delay:      400
                                    ToolTip.text:       qsTr("Show all links of the folder in the connect menu of the main screen, or none")
                                }

                                QGCButton {
                                    visible:    section._folder !== "" && !section._renamingThis
                                    text:       "⋮"
                                    onClicked:  folderMenu.popup()
                                }

                                QGCMenu {
                                    id: folderMenu

                                    QGCMenuItem {
                                        text:           qsTr("Rename")
                                        onTriggered: {
                                            root._folderError = ""
                                            root._addingFolder = false
                                            root._renaming = section._folder
                                        }
                                    }
                                    QGCMenuItem {
                                        text:           qsTr("Move up")
                                        enabled:        root._folders.indexOf(section._folder) > 0
                                        onTriggered:    root._moveFolder(section._folder, -1)
                                    }
                                    QGCMenuItem {
                                        text:           qsTr("Move down")
                                        enabled:        root._folders.indexOf(section._folder) < root._folders.length - 1
                                        onTriggered:    root._moveFolder(section._folder, 1)
                                    }
                                    QGCMenuSeparator { }
                                    QGCMenuItem {
                                        text:           qsTr("Delete folder")
                                        onTriggered: {
                                            const folder = section._folder
                                            confirmFactory.open({
                                                title:      qsTr("Delete Folder"),
                                                message:    qsTr("Delete the folder \"%1\"? Its links stay, without a folder.").arg(folder),
                                                action:     function () {
                                                    LinkFolders.remove(folder)
                                                    RoomManager.publishRoomLinks()
                                                }
                                            })
                                        }
                                    }
                                }
                            }

                            QGCLabel {
                                width:          parent.width
                                visible:        section._framed && section._expanded && section._folder !== "" && section._stats.count === 0
                                leftPadding:    ScreenTools.defaultFontPixelWidth * 1.6
                                wrapMode:       Text.WordWrap
                                color:          qgcPal.colorGrey
                                font.pointSize: ScreenTools.smallFontPointSize
                                text:           qsTr("Empty. Choose this folder in a link's settings.")
                            }

                            Column {
                                id:         cardColumn
                                width:      parent.width
                                visible:    section._expanded
                                spacing:    _margins * 0.5

                                Repeater {
                                    model: _linkManager.linkConfigurations

                                    Rectangle {
                                        id:         linkCard
                                        width:      cardColumn.width
                                        height:     linkCardRow.implicitHeight + ScreenTools.defaultFontPixelHeight * 1.2
                                        radius:     ScreenTools.defaultFontPixelHeight
                                        visible:    root._inSection(object, section._folder)
                                        color:      _selected ? Qt.rgba(79 / 255, 209 / 255, 197 / 255, 0.08) : (linkCardMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.07) : Qt.rgba(1, 1, 1, 0.04))
                                        border.color: _selected ? qgcPal.buttonHighlight : Qt.rgba(1, 1, 1, 0.10)

                                        readonly property bool _selected: root.originalConfig === object

                                        z:          linkDrag.active ? 10 : 0
                                        opacity:    linkDrag.active ? 0.85 : 1
                                        transform:  Translate { y: linkDrag.active ? linkDrag.activeTranslation.y : 0 }

                                        // Hold the card and drag it up or down to change the order within its folder. The
                                        // step is counted in cards shown there, since links made by the app itself are
                                        // not listed. target is null: the card is moved visually only, the list order
                                        // decides where it ends up.
                                        DragHandler {
                                            id:                 linkDrag
                                            target:             null
                                            xAxis.enabled:      false
                                            grabPermissions:    PointerHandler.CanTakeOverFromAnything

                                            property real lastY: 0

                                            onActiveTranslationChanged: if (active) lastY = activeTranslation.y
                                            onActiveChanged: {
                                                if (!active) {
                                                    const steps = Math.round(lastY / (linkCard.height + cardColumn.spacing))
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

                QGCLabel {
                    width:      parent.width
                    visible:    root._search !== "" && root._sections.every(folder => root._stats(folder).found === 0)
                    color:      qgcPal.colorGrey
                    text:       qsTr("Nothing found.")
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

                    // The folder the link is listed under here and in the connect menu
                    LabelledComboBox {
                        label:      qsTr("Folder")
                        visible:    root._folders.length > 0
                        model:      [ qsTr("No folder") ].concat(root._folders)
                        // Index 0 is "No folder"
                        Component.onCompleted: currentIndex = root._folders.indexOf(root.editingConfig.folder) + 1
                        onActivated: (index) => root.editingConfig.folder = index > 0 ? root._folders[index - 1] : ""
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

                    // Put into the video settings when the link connects (Video templates tab)
                    LabelledComboBox {
                        label:      qsTr("Video template")
                        model:      [ qsTr("None") ].concat(VideoTemplates.names)
                        // Index 0 is "None"; a template deleted since the link was saved also falls back to it.
                        Component.onCompleted: currentIndex = VideoTemplates.names.indexOf(root.editingConfig.videoTemplate) + 1
                        onActivated: (index) => root.editingConfig.videoTemplate = index > 0 ? VideoTemplates.names[index - 1] : ""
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

                    // A vehicle whose developer made its network with Pritunl: a folder of the room's profiles, of
                    // which a free one is taken for each connection (VPN -> Pritunl), or a profile of this computer
                    LabelledComboBox {
                        id:         pritunlCombo
                        label:      qsTr("Pritunl")
                        visible:    !root.editingConfig.viaHub && (PritunlTunnel.available || root._pritunlSet || root._pritunlFolders.length > 0)
                        model:      [ qsTr("None") ].concat(_choices.map(choice => choice.label))
                        currentIndex: _choices.findIndex(choice => choice.chosen) + 1

                        /// The folders of the room, then the profiles of this computer; the link's own choice even when
                        /// it is among neither
                        readonly property var _choices: {
                            const config = root.editingConfig
                            const byFolder = config.pritunlFolder !== "" || config.pritunlFolderName !== ""
                            const choices = root._pritunlFolders.map(folder => ({
                                folder: folder.folderId, folderName: folder.name, id: "", name: "", chosen: false,
                                label:  qsTr("Folder: %1 (free: %2 of %3)").arg(folder.name).arg(folder.free).arg(folder.profiles.length)
                            }))
                            let chosen = -1
                            if (byFolder) {
                                chosen = choices.findIndex(choice => choice.folder === config.pritunlFolder)
                                if (chosen < 0) {
                                    chosen = choices.findIndex(choice => choice.folderName.toLowerCase() === config.pritunlFolderName.toLowerCase())
                                }
                                if (chosen < 0) {
                                    chosen = choices.length
                                    choices.push({ folder: config.pritunlFolder, folderName: config.pritunlFolderName, id: "", name: "", chosen: false,
                                                   label: (RoomManager.pritunlPool.loaded === true ? qsTr("Folder: %1 (not in this room)") : qsTr("Folder: %1"))
                                                              .arg(config.pritunlFolderName) })
                                }
                            }
                            const folders = choices.length
                            for (const profile of PritunlTunnel.profiles) {
                                choices.push({ folder: "", folderName: "", id: profile.id, name: profile.name, chosen: false,
                                               label: folders > 0 ? qsTr("Own profile: %1").arg(profile.name) : profile.name })
                            }
                            if (!byFolder) {
                                chosen = choices.findIndex(choice => config.pritunlProfile !== "" && choice.id === config.pritunlProfile)
                                if (chosen < 0) {
                                    chosen = choices.findIndex(choice => config.pritunlProfileName !== "" && choice.name === config.pritunlProfileName)
                                }
                                if (chosen < 0 && root._pritunlSet) {
                                    const name = config.pritunlProfileName !== "" ? config.pritunlProfileName : config.pritunlProfile
                                    chosen = choices.length
                                    choices.push({ folder: "", folderName: "", id: config.pritunlProfile, name: config.pritunlProfileName, chosen: false,
                                                   label: qsTr("%1 (not on this computer)").arg(name) })
                                }
                            }
                            if (chosen >= 0) {
                                choices[chosen].chosen = true
                            }
                            return choices
                        }

                        Component.onCompleted: {
                            PritunlTunnel.refresh()
                            RoomManager.refreshPritunlPool()
                        }
                        onActivated: (index) => {
                            const choice = index > 0 ? _choices[index - 1] : { folder: "", folderName: "", id: "", name: "" }
                            const config = root.editingConfig
                            config.pritunlFolder = choice.folder
                            config.pritunlFolderName = choice.folderName
                            config.pritunlProfile = choice.id
                            config.pritunlProfileName = choice.name
                        }
                    }

                    QGCLabel {
                        Layout.fillWidth:   true
                        wrapMode:           Text.WordWrap
                        visible:            pritunlCombo.visible
                        color:              qgcPal.colorGrey
                        font.pointSize:     ScreenTools.smallFontPointSize
                        text: {
                            if (root.editingConfig.pritunlFolder !== "" || root.editingConfig.pritunlFolderName !== "") {
                                return qsTr("A free profile of the folder is taken from the room when the link connects, for you and for the operators alike, and given back when it closes.")
                                        + (PritunlTunnel.available ? "" : " " + qsTr("Pritunl Client is not installed on this computer: this link cannot connect its tunnel here."))
                            }
                            if (!PritunlTunnel.available) {
                                return qsTr("Pritunl Client is not installed on this computer: this link cannot connect its tunnel here.")
                            }
                            if (PritunlTunnel.listError !== "") {
                                return PritunlTunnel.listError
                            }
                            return qsTr("Choose a folder of the room's profiles (VPN -> Pritunl): a free one is taken for each connection. Your own profile of Pritunl Client connects with the link too and stops when it closes, unless it was connected already.")
                        }
                    }

                    // A vehicle whose developer made its network with NetBird (VPN -> NetBird): the link carries the
                    // network's server and setup key, so that the room gets them with the vehicle
                    LabelledComboBox {
                        id:             netbirdCombo
                        label:          qsTr("NetBird")
                        visible:        !root.editingConfig.viaHub && (NetBirdTunnel.available || root._netbirdSet || _names.length > 0)
                        model:          [ qsTr("None") ].concat(_names)
                        currentIndex:   root._netbirdSet ? _names.findIndex(name => name.toLowerCase() === root.editingConfig.netbirdNetwork.trim().toLowerCase()) + 1 : 0

                        /// The networks of this computer, and the link's own when it is not among them
                        readonly property var _names: {
                            const names = NetBirdTunnel.networks.map(network => network.name)
                            const own = root.editingConfig.netbirdNetwork.trim()
                            return own === "" || names.some(name => name.toLowerCase() === own.toLowerCase()) ? names : names.concat([ own ])
                        }

                        Component.onCompleted: NetBirdTunnel.refreshNetworks()
                        onActivated: (index) => {
                            const network = index > 0 ? NetBirdTunnel.network(_names[index - 1]) : {}
                            root.editingConfig.netbirdNetwork = network.name ?? (index > 0 ? _names[index - 1] : "")
                            root.editingConfig.netbirdManagementUrl = network.managementUrl ?? ""
                            root.editingConfig.netbirdSetupKey = network.setupKey ?? ""
                        }
                    }

                    QGCLabel {
                        Layout.fillWidth:   true
                        wrapMode:           Text.WordWrap
                        visible:            netbirdCombo.visible
                        color:              qgcPal.colorGrey
                        font.pointSize:     ScreenTools.smallFontPointSize
                        text: root._netbirdSet && !NetBirdTunnel.available
                              ? qsTr("The NetBird client is not installed on this computer: this link cannot connect its network here.")
                              : qsTr("The network connects with the link and disconnects when it closes. Networks are added in VPN -> NetBird.")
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
                                placeholderText:    qsTr("Vehicle router (10.30.1.101) or its name in the VPN")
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
                        // The editor's width: long server addresses get the room
                        Layout.fillWidth:   true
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
