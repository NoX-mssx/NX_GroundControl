import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

/// VPN -> Pritunl: the room's Pritunl profiles in folders. The link of a vehicle names a folder, and whoever connects
/// to the vehicle, an operator or an admin, gets a free profile of it for as long as he is connected.
Rectangle {
    id:             root
    objectName:     "settingsPage_Pritunl"
    color:          "transparent"   // sits in the settings page card
    anchors.fill:   parent

    readonly property real  _margins:   ScreenTools.defaultFontPixelHeight
    readonly property var   _pool:      RoomManager.pritunlPool
    readonly property var   _folders:   _pool.folders || []
    readonly property bool  _inRoom:    RoomManager.currentRole === "admin"
    readonly property bool  _loaded:    _inRoom && _pool.loaded === true

    /// Names of the room's links through each folder, read again when the page shows
    property var _linksOf: ({})

    function _time(seconds) {
        return seconds > 0 ? new Date(seconds * 1000).toLocaleString(Qt.locale(), Locale.ShortFormat) : ""
    }

    function _readLinks() {
        const links = QGroundControl.linkManager.linkConfigurations
        const byFolder = {}
        for (let i = 0; i < links.count; i++) {
            const config = links.get(i)
            if (config && !config.dynamic && config.pritunlFolder !== "") {
                (byFolder[config.pritunlFolder] = byFolder[config.pritunlFolder] || []).push(config.name)
            }
        }
        _linksOf = byFolder
    }

    function _profileState(profile) {
        const parts = []
        if (!profile.held) {
            parts.push(qsTr("Free"))
        } else if (profile.heldOn !== "") {
            parts.push(qsTr("In use: %1 on %2 since %3").arg(profile.heldBy).arg(profile.heldOn).arg(_time(profile.since)))
        } else {
            parts.push(qsTr("In use: %1 since %2").arg(profile.heldBy).arg(_time(profile.since)))
        }
        parts.push(profile.wireGuard ? "WireGuard" : "OpenVPN")
        return parts.join(" · ")
    }

    /// The folded folders are kept with those of the links page, per room
    function _foldKey(folderId) {
        return "pritunl:" + folderId
    }

    function _askName(title, name, action) {
        nameDialogFactory.open({ title: title, name: name, confirmText: name === "" ? qsTr("Create") : qsTr("Rename"), action: action })
    }

    onVisibleChanged: if (visible) _readLinks()

    QGCPalette { id: qgcPal; colorGroupEnabled: true }

    // Who holds which profile changes as people come and go
    Timer {
        interval:           5000
        repeat:             true
        running:            root.visible && root._inRoom
        triggeredOnStart:   true
        onTriggered: {
            RoomManager.refreshPritunlPool()
            root._readLinks()
        }
    }

    FileDialog {
        id:             profileDialog
        title:          qsTr("Add Pritunl Profiles")
        fileMode:       FileDialog.OpenFiles
        nameFilters:    [ qsTr("Pritunl profiles (*.tar *.ovpn *.conf)"), qsTr("All files (*)") ]
        onAccepted: {
            LinkFolders.setCollapsed(root._foldKey(folderId), false)
            RoomManager.addPritunlProfiles(folderId, selectedFiles)
        }

        property string folderId
    }

    QGCPopupDialogFactory {
        id:                 confirmFactory
        dialogComponent:    confirmComponent
    }

    Component {
        id: confirmComponent

        NxConfirmDialog { }
    }

    QGCPopupDialogFactory {
        id:                 nameDialogFactory
        dialogComponent:    nameDialogComponent
    }

    Component {
        id: nameDialogComponent

        QGCPopupDialog {
            id:         nameDialog
            buttons:    Dialog.NoButton

            property string name
            property string confirmText
            property var    action: null

            function _confirm() {
                const entered = nameField.text.trim()
                if (entered !== "") {
                    close()
                    action(entered)
                }
            }

            ColumnLayout {
                spacing: ScreenTools.defaultFontPixelHeight

                QGCTextField {
                    id:                     nameField
                    Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 45
                    text:                   nameDialog.name
                    maximumLength:          64
                    placeholderText:        qsTr("Folder name, e.g. Volia")
                    onAccepted:             nameDialog._confirm()
                    // Once the dialog is open
                    Component.onCompleted: Qt.callLater(function () {
                        nameField.forceActiveFocus()
                        nameField.selectAll()
                    })
                }

                RowLayout {
                    Layout.alignment:   Qt.AlignRight
                    spacing:            ScreenTools.defaultFontPixelWidth

                    QGCButton {
                        text:       qsTr("Cancel")
                        onClicked:  nameDialog.close()
                    }
                    QGCButton {
                        text:       nameDialog.confirmText
                        primary:    true
                        enabled:    nameField.text.trim() !== ""
                        onClicked:  nameDialog._confirm()
                    }
                }
            }
        }
    }

    // Why there is nothing to show
    QGCLabel {
        anchors.centerIn:       parent
        width:                  Math.min(parent.width - _margins * 2, ScreenTools.defaultFontPixelWidth * 70)
        horizontalAlignment:    Text.AlignHCenter
        wrapMode:               Text.WordWrap
        color:                  qgcPal.colorGrey
        visible:                !root._loaded
        text: !root._inRoom
              ? qsTr("Folders of Pritunl profiles are kept in a room, so that two people never get the same profile. Choose above a room you are the admin of.")
              : (root._pool.supported === false
                 ? qsTr("The room server does not know Pritunl folders yet. Install the new version of NX Hub on the VPS.")
                 : qsTr("Reading the profiles from the room server..."))
    }

    ColumnLayout {
        anchors.fill:       parent
        anchors.margins:    _margins
        spacing:            _margins * 0.6
        visible:            root._loaded

        RowLayout {
            Layout.fillWidth:   true
            spacing:            ScreenTools.defaultFontPixelWidth

            QGCLabel {
                Layout.fillWidth:   true
                text:               "Pritunl"
                font.weight:        Font.ExtraBold
                font.pointSize:     ScreenTools.largeFontPointSize
            }
            QGCButton {
                text:       qsTr("+ New folder")
                primary:    true
                onClicked:  root._askName(qsTr("New Folder"), "", function (name) { RoomManager.addPritunlFolder(name) })
            }
        }

        QGCLabel {
            Layout.fillWidth:   true
            wrapMode:           Text.WordWrap
            color:              qgcPal.colorGrey
            font.pointSize:     ScreenTools.smallFontPointSize
            text:               qsTr("Choose a folder in the link of a vehicle. Whoever connects, you or an operator, gets a free profile of it: NX Rover adds it to Pritunl Client, connects it, and removes it afterwards. One profile serves one computer at a time, so a folder needs as many as connect at once. Do not use these profiles in Pritunl Client by hand.")
        }
        QGCLabel {
            Layout.fillWidth:   true
            wrapMode:           Text.WordWrap
            color:              qgcPal.colorOrange
            visible:            !PritunlTunnel.available
            text:               qsTr("Pritunl Client is not installed on this computer: vehicles behind Pritunl cannot be reached from here.")
        }
        QGCLabel {
            Layout.fillWidth:   true
            wrapMode:           Text.WordWrap
            color:              qgcPal.colorRed
            visible:            text !== ""
            text:               RoomManager.lastError
        }

        QGCFlickable {
            Layout.fillWidth:   true
            Layout.fillHeight:  true
            contentHeight:      folderColumn.height
            clip:               true

            Column {
                id:         folderColumn
                width:      Math.min(parent.width, ScreenTools.defaultFontPixelWidth * 120)
                spacing:    _margins * 0.6

                QGCLabel {
                    width:      parent.width
                    wrapMode:   Text.WordWrap
                    color:      qgcPal.colorGrey
                    visible:    root._folders.length === 0
                    text:       qsTr("No folders yet. Create one for each developer's Pritunl server and add the operator profiles they gave you.")
                }

                Repeater {
                    model: root._folders

                    Rectangle {
                        id:             folderCard
                        width:          folderColumn.width
                        height:         cardColumn.height + ScreenTools.defaultFontPixelHeight * 1.2
                        radius:         ScreenTools.defaultFontPixelHeight
                        color:          Qt.rgba(1, 1, 1, 0.04)
                        border.color:   Qt.rgba(1, 1, 1, 0.10)

                        required property var modelData

                        readonly property var   _links:     root._linksOf[modelData.folderId] || []
                        readonly property bool  _expanded:  LinkFolders.collapsed.indexOf(root._foldKey(modelData.folderId)) < 0

                        Column {
                            id:                     cardColumn
                            anchors.left:           parent.left
                            anchors.right:          parent.right
                            anchors.leftMargin:     ScreenTools.defaultFontPixelWidth * 1.6
                            anchors.rightMargin:    ScreenTools.defaultFontPixelWidth
                            anchors.verticalCenter: parent.verticalCenter
                            spacing:                _margins * 0.4

                            RowLayout {
                                width:      parent.width
                                spacing:    ScreenTools.defaultFontPixelWidth

                                // The arrow and the name fold and unfold the folder
                                Item {
                                    Layout.fillWidth:       true
                                    Layout.preferredHeight: headerLayout.implicitHeight

                                    RowLayout {
                                        id:             headerLayout
                                        anchors.fill:   parent
                                        spacing:        ScreenTools.defaultFontPixelWidth

                                        QGCColoredImage {
                                            Layout.preferredWidth:  ScreenTools.defaultFontPixelHeight * 0.9
                                            Layout.preferredHeight: Layout.preferredWidth
                                            sourceSize.height:      Layout.preferredHeight
                                            source:                 "/res/nx/ChevronDown.svg"
                                            color:                  qgcPal.colorGrey
                                            rotation:               folderCard._expanded ? 0 : -90
                                        }
                                        QGCColoredImage {
                                            Layout.preferredWidth:  ScreenTools.defaultFontPixelHeight * 1.2
                                            Layout.preferredHeight: Layout.preferredWidth
                                            sourceSize.height:      Layout.preferredHeight
                                            source:                 "/res/nx/Folder.svg"
                                            color:                  qgcPal.buttonHighlight
                                        }
                                        Column {
                                            Layout.fillWidth: true

                                            QGCLabel {
                                                width:          parent.width
                                                text:           folderCard.modelData.name
                                                font.weight:    Font.ExtraBold
                                                font.pointSize: ScreenTools.mediumFontPointSize
                                                elide:          Text.ElideRight
                                            }
                                            QGCLabel {
                                                width:          parent.width
                                                font.pointSize: ScreenTools.smallFontPointSize
                                                elide:          Text.ElideRight
                                                color:          folderCard.modelData.profiles.length > 0 && folderCard.modelData.free === 0
                                                                ? qgcPal.colorOrange : qgcPal.colorGrey
                                                text: {
                                                    const count = folderCard.modelData.profiles.length
                                                    const parts = [ count > 0 ? qsTr("Free: %1 of %2").arg(folderCard.modelData.free).arg(count)
                                                                              : qsTr("No profiles") ]
                                                    if (folderCard._links.length > 0) parts.push(qsTr("Links: %1").arg(folderCard._links.join(", ")))
                                                    return parts.join(" · ")
                                                }
                                            }
                                        }
                                    }

                                    MouseArea {
                                        anchors.fill:   parent
                                        cursorShape:    Qt.PointingHandCursor
                                        onClicked:      LinkFolders.setCollapsed(root._foldKey(folderCard.modelData.folderId), folderCard._expanded)
                                    }
                                }
                                QGCButton {
                                    text: qsTr("Add profiles")
                                    onClicked: {
                                        profileDialog.folderId = folderCard.modelData.folderId
                                        profileDialog.open()
                                    }
                                }
                                QGCButton {
                                    text:       "⋮"
                                    onClicked:  folderMenu.popup()

                                    QGCMenu {
                                        id: folderMenu

                                        QGCMenuItem {
                                            text: qsTr("Rename")
                                            onTriggered: {
                                                const folder = folderCard.modelData
                                                root._askName(qsTr("Rename Folder"), folder.name, function (name) {
                                                    RoomManager.renamePritunlFolder(folder.folderId, name)
                                                })
                                            }
                                        }
                                        QGCMenuSeparator { }
                                        QGCMenuItem {
                                            text: qsTr("Delete folder")
                                            onTriggered: {
                                                const folder = folderCard.modelData
                                                const links = folderCard._links
                                                confirmFactory.open({
                                                    title:      qsTr("Delete Folder"),
                                                    message:    qsTr("Delete the folder \"%1\" with its profiles (%2)?").arg(folder.name).arg(folder.profiles.length)
                                                                + (links.length > 0 ? " " + qsTr("Links that use it can no longer connect through Pritunl: %1.").arg(links.join(", ")) : ""),
                                                    action: function () {
                                                        LinkFolders.setCollapsed(root._foldKey(folder.folderId), false)
                                                        RoomManager.deletePritunlFolder(folder.folderId)
                                                    }
                                                })
                                            }
                                        }
                                    }
                                }
                            }

                            Repeater {
                                model: folderCard._expanded ? folderCard.modelData.profiles : []

                                Rectangle {
                                    id:         profileRow
                                    width:      cardColumn.width
                                    height:     profileLayout.implicitHeight + ScreenTools.defaultFontPixelHeight * 0.6
                                    radius:     ScreenTools.defaultFontPixelHeight * 0.5
                                    color:      Qt.rgba(1, 1, 1, 0.03)

                                    required property var modelData

                                    RowLayout {
                                        id:                     profileLayout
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
                                            color:                  profileRow.modelData.held ? qgcPal.colorOrange : qgcPal.colorGreen
                                        }
                                        Column {
                                            Layout.fillWidth: true

                                            QGCLabel {
                                                width:  parent.width
                                                text:   profileRow.modelData.name
                                                elide:  Text.ElideRight
                                            }
                                            QGCLabel {
                                                width:          parent.width
                                                text:           root._profileState(profileRow.modelData)
                                                color:          profileRow.modelData.held ? qgcPal.text : qgcPal.colorGrey
                                                font.pointSize: ScreenTools.smallFontPointSize
                                                elide:          Text.ElideRight
                                            }
                                        }
                                        QGCButton {
                                            text:       qsTr("Delete")
                                            textColor:  qgcPal.warningText
                                            onClicked: {
                                                const profile = profileRow.modelData
                                                confirmFactory.open({
                                                    title:      qsTr("Delete Pritunl Profile"),
                                                    message:    profile.held
                                                                ? qsTr("\"%1\" is in use by %2. Delete it from the room? The connection goes on until it is closed.").arg(profile.name).arg(profile.heldBy)
                                                                : qsTr("Delete \"%1\" from the room?").arg(profile.name),
                                                    action:     function () { RoomManager.deletePritunlProfile(profile.profileId) }
                                                })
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
    }
}
