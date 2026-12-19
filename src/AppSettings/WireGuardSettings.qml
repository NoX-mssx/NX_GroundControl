import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

/// Editor for WireGuard tunnel profiles. A profile is a named tunnel that links can select; saving one
/// registers it with Windows, which asks for administrator rights. As in WireGuard for Windows, a tunnel is edited
/// as its .conf text: pasted whole, or typed.
Rectangle {
    id:             root
    objectName:     "settingsPage_WireGuard"
    color:          "transparent"   // sits in the settings page card
    anchors.fill:   parent

    readonly property real _margins:    ScreenTools.defaultFontPixelHeight
    readonly property real _fieldWidth: ScreenTools.defaultFontPixelWidth * 60
    /// Room whose tunnels are listed, as in WireGuardTunnel (see RoomScope)
    readonly property string _scope:    RoomManager.currentRole === "admin" ? RoomManager.currentRoom : ""
    readonly property string _newProfileText: qsTr("New tunnel...")

    // Name of the stored profile being edited, empty while creating a new one
    property string _originalName:  ""
    property var    _edit:          ({})
    property string _publicKey:     ""
    property string _message:       ""
    /// The text as read: { settings, missing, ignored } (WireGuardTunnel.parseConfText)
    property var    _parsed:        ({ settings: {}, missing: [], ignored: [] })
    property string _keyOfPublicKey: ""

    property string _search: ""

    readonly property var _linkManager: QGroundControl.linkManager

    function _listedLink(config) {
        return config && !config.dynamic && config.room === _scope
    }

    function _matches(entry) {
        if (_search === "") {
            return true
        }
        const profile = WireGuardTunnel.profile(entry.name)
        return [ entry.name, entry.link, profile.address ?? "", profile.endpoint ?? "" ]
            .some(text => String(text).toLowerCase().indexOf(_search) >= 0)
    }

    /// The tunnels grouped as the links are on the Links tab: by the folder of the link that uses them, a link's
    /// admin tunnel right after its driving tunnel; then the tunnels no link uses, in their own order.
    /// Each group: { key, title, framed, free, entries: [{ name, admin, link }] }
    readonly property var _groups: {
        LinkFolders.names   // arranged again when the folder order changes
        const names = WireGuardTunnel.profileNames
        const links = _linkManager.linkConfigurations
        const used = []
        const byFolder = {}
        const placed = {}
        for (let i = 0; i < links.count; i++) {
            const config = links.get(i)
            if (!_listedLink(config)) {
                continue
            }
            used.push(config.folder)
            const tunnels = [ [ config.wireGuardProfile, false ], [ config.adminWireGuardProfile, true ] ]
            for (const [ name, admin ] of tunnels) {
                if (name !== "" && names.indexOf(name) >= 0 && !placed[name]) {
                    placed[name] = true
                    byFolder[config.folder] = (byFolder[config.folder] || []).concat([ { name: name, admin: admin, link: config.name } ])
                }
            }
        }
        const folders = LinkFolders.arrange(used)
        const groups = folders.concat([ "" ]).map(folder => ({
            key:        folder,
            title:      folder !== "" ? folder : qsTr("No folder"),
            framed:     folders.length > 0,
            free:       false,
            entries:    byFolder[folder] || []
        }))
        groups.push({
            key:        "",
            title:      qsTr("Not used by a link"),
            framed:     true,
            free:       true,
            entries:    names.filter(name => !placed[name]).map(name => ({ name: name, admin: false, link: "" }))
        })
        return groups.filter(group => group.entries.length > 0)
    }

    /// Moves a tunnel no link uses up or down among those tunnels
    function _moveFreeTunnel(entries, position, steps) {
        const target = Math.max(0, Math.min(entries.length - 1, position + steps))
        if (target === position) {
            return
        }
        const names = WireGuardTunnel.profileNames
        WireGuardTunnel.moveProfile(names.indexOf(entries[position].name), names.indexOf(entries[target].name))
    }

    function _setValue(key, value) {
        let updated = Object.assign({}, _edit)
        updated[key] = value
        _edit = updated
    }

    function _load(profile) {
        _edit = Object.assign({}, profile)
        confArea.text = WireGuardTunnel.confText(profile)
    }

    function _textEdited(text) {
        _parsed = WireGuardTunnel.parseConfText(text)
        // The public key comes from the wg tool: only for a new private key, not on every key press
        const privateKey = _parsed.settings.privateKey ?? ""
        if (privateKey !== _keyOfPublicKey) {
            _keyOfPublicKey = privateKey
            _publicKey = privateKey === "" ? "" : WireGuardTunnel.publicKey(privateKey)
        }
    }

    function _selectProfile(name) {
        _message = ""
        let stored = name === "" ? null : WireGuardTunnel.profile(name)
        if (stored && stored.name !== undefined) {
            _originalName = name
            _load(stored)
        } else {
            // A new tunnel starts with its own key pair, so the public key can be given to the server at once.
            _originalName = ""
            _load({ name: "", privateKey: WireGuardTunnel.generatePrivateKey() })
        }
    }

    function _save() {
        if (_parsed.missing.length > 0) {
            _message = qsTr("The text lacks: %1.").arg(_parsed.missing.join(", "))
            return
        }
        const profile = Object.assign({}, _parsed.settings, { name: _edit.name ?? "" })
        _message = WireGuardTunnel.saveProfile(_originalName, profile)
        if (_message === "") {
            const savedName = profile.name.trim()
            _selectProfile(savedName)
            savedToast.show(ScreenTools.isAndroid ? qsTr("Tunnel \"%1\" saved").arg(savedName)
                                                  : qsTr("Tunnel \"%1\" saved and registered with Windows").arg(savedName))
            // Room vehicles using the tunnel get the change
            RoomManager.publishRoomLinks()
        }
    }

    function _delete() {
        _message = WireGuardTunnel.deleteProfile(_originalName)
        if (_message === "") {
            _selectProfile("")
        }
    }

    Component.onCompleted: _selectProfile(WireGuardTunnel.profileNames.length > 0 ? WireGuardTunnel.profileNames[0] : "")

    QGCPalette { id: qgcPal; colorGroupEnabled: true }

    // Each room has its own tunnels: another room opens its first one
    on_ScopeChanged: _selectProfile(WireGuardTunnel.profileNames.length > 0 ? WireGuardTunnel.profileNames[0] : "")

    // Deleting asks first
    QGCPopupDialogFactory {
        id:                 confirmFactory
        dialogComponent:    confirmComponent
    }

    Component {
        id: confirmComponent

        NxConfirmDialog { }
    }

    QGCFileDialog {
        id:                 confFileDialog
        title:              qsTr("WireGuard Configuration")
        folder:             QGroundControl.settingsManager.appSettings.settingsSavePath
        rememberFolderKey:  "NxWireGuardFilesFolder"
        nameFilters:        [ qsTr("WireGuard Configuration (*.conf)"), qsTr("All Files (*)") ]

        // Puts the file's text in the editor, keeping the name typed so far
        onAcceptedForLoad: (file) => {
            close()
            const text = WireGuardTunnel.readConfFile(file)
            if (WireGuardTunnel.parseConfText(text).settings.privateKey === undefined) {
                root._message = qsTr("The file is not a WireGuard configuration.")
                return
            }
            confArea.text = text
            root._message = qsTr("Imported. Press Save to register the tunnel.")
        }
    }

    // ---- Left: the stored tunnels ----
    ColumnLayout {
        id:                 listColumn
        anchors.left:       parent.left
        anchors.top:        parent.top
        anchors.bottom:     parent.bottom
        anchors.margins:    _margins
        width:              ScreenTools.defaultFontPixelWidth * 38
        spacing:            _margins * 0.6

        RowLayout {
            Layout.fillWidth:   true

            QGCLabel {
                Layout.fillWidth:   true
                text:               qsTr("Tunnels")
                font.weight:        Font.ExtraBold
                font.pointSize:     ScreenTools.largeFontPointSize
            }
            QGCButton {
                text:       qsTr("+ New")
                primary:    true
                onClicked:  root._selectProfile("")
            }
        }

        QGCLabel {
            Layout.fillWidth:   true
            wrapMode:           Text.WordWrap
            color:              qgcPal.colorOrange
            text:               qsTr("WireGuard for Windows is not installed, so tunnels cannot be created.")
            visible:            !WireGuardTunnel.available
        }

        QGCTextField {
            Layout.fillWidth:   true
            placeholderText:    qsTr("Search: tunnel, link, address")
            onTextChanged:      root._search = text.trim().toLowerCase()
        }

        QGCFlickable {
            Layout.fillWidth:   true
            Layout.fillHeight:  true
            contentHeight:      tunnelListColumn.height
            clip:               true

            Column {
                id:         tunnelListColumn
                width:      parent.width
                spacing:    _margins * 0.5

                Repeater {
                    model: root._groups

                    // The tunnels of a folder's links, or the ones no link uses
                    Rectangle {
                        id:             group
                        width:          tunnelListColumn.width
                        height:         groupColumn.height + _pad * 2
                        radius:         ScreenTools.defaultFontPixelHeight
                        color:          modelData.framed ? Qt.rgba(1, 1, 1, 0.025) : "transparent"
                        border.color:   modelData.framed ? Qt.rgba(1, 1, 1, 0.08) : "transparent"
                        visible:        _found > 0

                        required property var modelData

                        readonly property real _pad:        modelData.framed ? ScreenTools.defaultFontPixelHeight * 0.3 : 0
                        readonly property bool _expanded:   root._search !== "" || modelData.free || LinkFolders.collapsed.indexOf(modelData.key) < 0
                        readonly property int  _found:      modelData.entries.filter(entry => root._matches(entry)).length

                        Column {
                            id:                 groupColumn
                            anchors.left:       parent.left
                            anchors.right:      parent.right
                            anchors.top:        parent.top
                            anchors.margins:    group._pad
                            spacing:            _margins * 0.4

                            // The arrow and the name fold and unfold the folder, as on the Links tab
                            Item {
                                width:      parent.width
                                height:     ScreenTools.defaultFontPixelHeight * 2
                                visible:    group.modelData.framed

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
                                        rotation:               group._expanded ? 0 : -90
                                        visible:                !group.modelData.free
                                    }
                                    QGCColoredImage {
                                        Layout.preferredWidth:  ScreenTools.defaultFontPixelHeight
                                        Layout.preferredHeight: Layout.preferredWidth
                                        sourceSize.height:      Layout.preferredHeight
                                        source:                 "/res/nx/Folder.svg"
                                        color:                  qgcPal.buttonHighlight
                                        visible:                group.modelData.key !== "" && !group.modelData.free
                                    }
                                    QGCLabel {
                                        Layout.fillWidth:   true
                                        text:               group.modelData.title
                                        font.weight:        Font.ExtraBold
                                        elide:              Text.ElideRight
                                    }
                                    QGCLabel {
                                        text:           group.modelData.entries.length
                                        color:          qgcPal.colorGrey
                                        font.pointSize: ScreenTools.smallFontPointSize
                                    }
                                }

                                MouseArea {
                                    anchors.fill:   parent
                                    enabled:        root._search === "" && !group.modelData.free
                                    cursorShape:    Qt.PointingHandCursor
                                    onClicked:      LinkFolders.setCollapsed(group.modelData.key, group._expanded)
                                }
                            }

                            Column {
                                id:         cardColumn
                                width:      parent.width
                                visible:    group._expanded
                                spacing:    _margins * 0.5

                                Repeater {
                                    model: group.modelData.entries

                                    Rectangle {
                                        id:             tunnelCard
                                        // An admin tunnel sits under its link's driving tunnel, indented
                                        x:              _indent
                                        width:          cardColumn.width - _indent
                                        height:         tunnelCardColumn.implicitHeight + ScreenTools.defaultFontPixelHeight * 1.2
                                        radius:         ScreenTools.defaultFontPixelHeight
                                        visible:        root._matches(modelData)
                                        color:          _selected ? Qt.rgba(79 / 255, 209 / 255, 197 / 255, 0.08) : (tunnelMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.07) : Qt.rgba(1, 1, 1, 0.04))
                                        border.color:   _selected ? qgcPal.buttonHighlight : Qt.rgba(1, 1, 1, 0.10)

                                        required property var modelData
                                        required property int index

                                        readonly property real _indent:     modelData.admin ? ScreenTools.defaultFontPixelWidth * 2.5 : 0
                                        readonly property bool _selected:   modelData.name === root._originalName
                                        readonly property var  _profile:    WireGuardTunnel.profile(modelData.name)

                                        z:          tunnelDrag.active ? 10 : 0
                                        opacity:    tunnelDrag.active ? 0.85 : 1
                                        transform:  Translate { y: tunnelDrag.active ? tunnelDrag.activeTranslation.y : 0 }

                                        // The tunnels of links follow the order of their links; the ones no link uses
                                        // are put in order by holding the card and dragging it up or down.
                                        // target is null: the card is moved visually only, the list order decides
                                        // where it ends up
                                        DragHandler {
                                            id:                 tunnelDrag
                                            target:             null
                                            enabled:            group.modelData.free && root._search === ""
                                            xAxis.enabled:      false
                                            grabPermissions:    PointerHandler.CanTakeOverFromAnything

                                            property real lastY: 0

                                            onActiveTranslationChanged: if (active) lastY = activeTranslation.y
                                            onActiveChanged: {
                                                if (!active) {
                                                    const steps = Math.round(lastY / (tunnelCard.height + cardColumn.spacing))
                                                    lastY = 0
                                                    root._moveFreeTunnel(group.modelData.entries, tunnelCard.index, steps)
                                                }
                                            }
                                        }

                                        Column {
                                            id:                     tunnelCardColumn
                                            anchors.left:           parent.left
                                            anchors.right:          parent.right
                                            anchors.leftMargin:     ScreenTools.defaultFontPixelWidth * 1.6
                                            anchors.rightMargin:    anchors.leftMargin
                                            anchors.verticalCenter: parent.verticalCenter

                                            RowLayout {
                                                width:      parent.width
                                                spacing:    ScreenTools.defaultFontPixelWidth * 0.8

                                                QGCLabel {
                                                    Layout.fillWidth:   true
                                                    text:               tunnelCard.modelData.name
                                                    font.weight:        Font.ExtraBold
                                                    font.pointSize:     ScreenTools.mediumFontPointSize
                                                    elide:              Text.ElideRight
                                                }
                                                QGCLabel {
                                                    visible:            tunnelCard.modelData.admin
                                                    text:               qsTr("admin")
                                                    color:              qgcPal.buttonHighlight
                                                    font.weight:        Font.ExtraBold
                                                    font.pointSize:     ScreenTools.smallFontPointSize
                                                }
                                            }
                                            QGCLabel {
                                                width:          parent.width
                                                text:           [ tunnelCard.modelData.link, tunnelCard._profile.address ?? "", tunnelCard._profile.endpoint ?? "" ].filter(function(part) { return part !== "" }).join(" · ")
                                                color:          qgcPal.colorGrey
                                                font.pointSize: ScreenTools.smallFontPointSize
                                                elide:          Text.ElideRight
                                                visible:        text !== ""
                                            }
                                        }

                                        MouseArea {
                                            id:             tunnelMouse
                                            anchors.fill:   parent
                                            hoverEnabled:   true
                                            onClicked:      root._selectProfile(tunnelCard.modelData.name)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                QGCLabel {
                    width:      parent.width
                    visible:    root._search !== "" && root._groups.every(group => group.entries.every(entry => !root._matches(entry)))
                    color:      qgcPal.colorGrey
                    text:       qsTr("Nothing found.")
                }
            }
        }

        QGCButton {
            Layout.fillWidth:   true
            text:               qsTr("Import .conf...")
            onClicked:          confFileDialog.openForLoad()
        }
    }

    // ---- Right: the tunnel being edited ----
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

        QGCFlickable {
            id:                 editorFlickable
            anchors.left:       parent.left
            anchors.right:      parent.right
            anchors.top:        parent.top
            anchors.bottom:     editorFooter.top
            anchors.margins:    _margins
            contentHeight:      mainColumn.height
            clip:               true

            ColumnLayout {
                id:         mainColumn
                width:      Math.min(editorFlickable.width, ScreenTools.defaultFontPixelWidth * 90)
                spacing:    _margins

                ColumnLayout {
                    Layout.fillWidth:   true
                    spacing:            ScreenTools.defaultFontPixelHeight * 0.3

                    QGCLabel {
                        text:           qsTr("Tunnel name")
                        color:          qgcPal.colorGrey
                        font.weight:    Font.DemiBold
                    }
                    QGCTextField {
                        Layout.fillWidth:   true
                        text:               root._edit.name ?? ""
                        placeholderText:    qsTr("Tunnel name")
                        font.weight:        Font.ExtraBold
                        onTextEdited:       root._setValue("name", text)
                    }
                }

                SettingsGroupLayout {
                    Layout.fillWidth:       true
                    heading:                qsTr("This PC")
                    headingDescription:     qsTr("Add this public key as a peer on the server. It comes from the PrivateKey line below.")

                    RowLayout {
                        Layout.fillWidth:   true
                        spacing:            ScreenTools.defaultFontPixelWidth

                        QGCTextField {
                            Layout.fillWidth:   true
                            text:               root._publicKey
                            placeholderText:    (root._parsed.settings.privateKey ?? "") === "" ? qsTr("no PrivateKey in the text")
                                                                                                 : qsTr("not a valid PrivateKey")
                            readOnly:           true
                        }

                        QGCButton {
                            text:       qsTr("Copy")
                            enabled:    root._publicKey !== ""
                            onClicked:  QGroundControl.copyToClipboard(root._publicKey)
                        }
                    }
                }

                ColumnLayout {
                    Layout.fillWidth:   true
                    spacing:            ScreenTools.defaultFontPixelHeight * 0.3

                    QGCLabel {
                        text:           qsTr("Configuration")
                        color:          qgcPal.colorGrey
                        font.weight:    Font.DemiBold
                    }
                    QGCLabel {
                        Layout.fillWidth:   true
                        wrapMode:           Text.WordWrap
                        color:              qgcPal.colorGrey
                        font.pointSize:     ScreenTools.smallFontPointSize
                        text:               qsTr("As in WireGuard: paste the whole tunnel text, or edit it here. [Interface]: PrivateKey, Address, DNS, MTU. [Peer]: PublicKey, PresharedKey, AllowedIPs, Endpoint, PersistentKeepalive.")
                    }

                    // The whole tunnel as .conf text, as the WireGuard for Windows editor shows it
                    TextArea {
                        id:                     confArea
                        Layout.fillWidth:       true
                        Layout.preferredHeight: Math.max(ScreenTools.defaultFontPixelHeight * 16, contentHeight + topPadding + bottomPadding)
                        wrapMode:               TextEdit.WrapAtWordBoundaryOrAnywhere
                        selectByMouse:          true
                        font.family:            ScreenTools.fixedFontFamily
                        font.pointSize:         ScreenTools.defaultFontPointSize
                        color:                  qgcPal.textFieldText
                        placeholderText:        "[Interface]\nPrivateKey = …\nAddress = 10.30.1.252/24\n\n[Peer]\nPublicKey = …\nAllowedIPs = 10.30.1.0/24\nEndpoint = 203.0.113.5:51821\nPersistentKeepalive = 25"
                        background: Rectangle {
                            color:          qgcPal.textField
                            radius:         ScreenTools.defaultFontPixelHeight * 0.3
                            border.color:   root._parsed.missing.length > 0 ? qgcPal.colorOrange : Qt.rgba(1, 1, 1, 0.10)
                        }
                        onTextChanged: root._textEdited(text)
                    }

                    QGCLabel {
                        Layout.fillWidth:   true
                        wrapMode:           Text.WordWrap
                        color:              qgcPal.colorOrange
                        text:               qsTr("Missing: %1").arg(root._parsed.missing.join(", "))
                        visible:            root._parsed.missing.length > 0 && confArea.text.trim() !== ""
                    }
                    QGCLabel {
                        Layout.fillWidth:   true
                        wrapMode:           Text.WordWrap
                        color:              qgcPal.colorGrey
                        text:               qsTr("Not kept: %1").arg(root._parsed.ignored.join("; "))
                        visible:            root._parsed.ignored.length > 0
                    }
                }
            }
        }

        // Message and buttons stay at the bottom while the settings above scroll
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
                Layout.fillWidth:   true

                QGCButton {
                    text:               qsTr("Delete tunnel")
                    enabled:            root._originalName !== ""
                    textColor:          qgcPal.warningText
                    onClicked: confirmFactory.open({
                        title:      qsTr("Delete Tunnel"),
                        message:    qsTr("Delete the WireGuard tunnel \"%1\"? Windows asks for administrator rights to remove it, and links that use it can no longer connect through it.").arg(root._originalName),
                        action:     function () { root._delete() }
                    })
                }
                Item { Layout.fillWidth: true }
                QGCButton {
                    text:               qsTr("Cancel")
                    onClicked:          root._selectProfile(root._originalName)
                }
                QGCButton {
                    text:               qsTr("Save")
                    primary:            true
                    fontWeight:         Font.ExtraBold
                    enabled:            WireGuardTunnel.available
                    onClicked:          root._save()
                }
            }
        }
    }

    // "Saved" after a save, over the page's bottom
    NxSavedToast { id: savedToast }
}
