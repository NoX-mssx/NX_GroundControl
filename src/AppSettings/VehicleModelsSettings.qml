import QtQuick
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

/// Editor for vehicle models: the cameras on board a vehicle and the buttons driving its servo/relay outputs.
/// Edits are made on a copy (_edit) and only reach VehicleModelManager through Save.
Rectangle {
    id:             root
    objectName:     "settingsPage_VehicleModels"
    color:          "transparent"   // sits in the settings page card
    anchors.fill:   parent

    readonly property real _margins:    ScreenTools.defaultFontPixelHeight
    readonly property real _fieldWidth: ScreenTools.defaultFontPixelWidth * 45
    readonly property string _newModelText: qsTr("New model...")
    /// Room whose models are listed, as in VehicleModelManager (see RoomScope)
    readonly property string _scope:    RoomManager.currentRole === "admin" ? RoomManager.currentRoom : ""

    // Name of the stored model being edited, empty while creating a new one
    property string _originalName:  ""
    property var    _edit:          _blankModel()
    property string _errorText:     ""

    function _blankModel() {
        return { name: "", cameras: [], buttons: [], motorTelemetry: _blankMotorTelemetry(), battery: _blankBattery(),
                 rcControl: _blankRcControl(), panel: { rows: [], effects: [] }, speed: _blankSpeed() }
    }

    // A row of the panel on the main screen: a timer counting down from seconds, a stopwatch or a text, started
    // and stopped by a model button (index into buttons, -1: none)
    function _blankPanelRow() {
        return { title: "", type: "timer", seconds: 60, text: "", button: -1 }
    }

    // An animation around the panel's frame while a model button is on
    readonly property var _effectKinds: [ "glowWhite", "glowRed", "fire" ]
    function _blankPanelEffect() {
        return { kind: "glowWhite", button: _edit.buttons.length > 0 ? 0 : -1 }
    }

    /// Seconds as m:ss, or h:mm:ss from an hour
    function _formatDuration(seconds) {
        const total = Math.max(0, Math.round(seconds))
        const hours = Math.floor(total / 3600)
        const minutes = Math.floor((total % 3600) / 60)
        const rest = String(total % 60).padStart(2, "0")
        return hours > 0 ? hours + ":" + String(minutes).padStart(2, "0") + ":" + rest : minutes + ":" + rest
    }

    /// "90", "1:30" or "1:02:03" in seconds; -1 when it is none of these
    function _parseDuration(text) {
        const parts = text.trim().split(":")
        if (parts.length > 3 || parts.some(part => !/^[0-9]+$/.test(part))) {
            return -1
        }
        return parts.reduce((total, part) => total * 60 + parseInt(part), 0)
    }

    // A deleted button: rows and animations bound to it lose the binding, those bound to later buttons follow theirs
    function _buttonRemoved(index) {
        for (const row of (_edit.panel ? _edit.panel.rows.concat(_edit.panel.effects || []) : [])) {
            if (row.button === index) {
                row.button = -1
            } else if (row.button > index) {
                row.button--
            }
        }
    }

    // MAVLink joystick, with the UDP RC settings at the values of zmiy_rc_emulator.py ready for a switch
    function _blankRcControl() {
        return JSON.parse(JSON.stringify(UdpRcManager.rcDefaults()))
    }

    // Starts from the range entered in the battery menu of the main screen
    function _blankBattery() {
        const settings = QGroundControl.settingsManager.batteryIndicatorSettings
        return { enabled: false, emptyVoltage: settings.percentVoltageMin.rawValue, fullVoltage: settings.percentVoltageMax.rawValue }
    }

    function _batteryRangeValid(battery) {
        return battery.emptyVoltage > 0 && battery.fullVoltage > battery.emptyVoltage
    }

    // ESC numbers start at 1; a threshold of 0 means it is not set
    function _blankMotorTelemetry() {
        return { enabled: false, leftEsc: 1, rightEsc: 2, showTemperature: true, tempWarn: 0, tempCrit: 0, currentWarn: 0, currentCrit: 0 }
    }

    // Speed on the main screen from GPS, from the motor revolutions, or from the throttle channel
    function _blankSpeed() {
        return { source: "gps", kmhPer1000Rpm: 0, throttleChannel: 3, maxKmh: 0 }
    }

    // A button with a segment per speed, each a share of the full stroke of the channels the vehicle drives and turns on
    function _blankRcSpeed() {
        return { moveChannel: 3, turnChannel: 1, turnLimited: false, turnPercent: 70,
                 speeds: [ { name: "1", percent: 30 }, { name: "2", percent: 60 }, { name: "3", percent: 100 } ] }
    }

    /// What is wrong with a speed button, empty when nothing is
    function _rcSpeedProblem(button) {
        const isChannel = channel => channel >= 1 && channel <= 18
        const isPercent = percent => percent >= 1 && percent <= 100
        if (!isChannel(button.moveChannel) || !isChannel(button.turnChannel) || button.moveChannel === button.turnChannel) {
            return qsTr("Button %1: enter two different channels from 1 to 18 for movement and turning.").arg(button.name)
        }
        if (button.turnLimited && !isPercent(button.turnPercent)) {
            return qsTr("Button %1: the limit of the turn is a number from 1 to 100 %.").arg(button.name)
        }
        if (button.speeds.length === 0 || !button.speeds.every(speed => isPercent(speed.percent))) {
            return qsTr("Button %1: add at least one speed, each from 1 to 100 %.").arg(button.name)
        }
        return ""
    }

    function _blankCamera() {
        return { type: VehicleModelManager.cameraTypes[0], name: "", ip: "", user: "", password: "",
                 mainUrl: "", secondaryUrl: "", audio: false, microphone: false, talkUrl: "" }
    }

    function _blankFunction() {
        return { channel: 1, kind: "pwm", value: 2000, offValue: 1000, sendOff: true, steps: [1000, 1500, 2000] }
    }

    // Repeaters only notice a new object, so structural edits (add/remove/reorder) reassign a copy.
    // Plain field edits write into _edit directly and need no refresh.
    function _refresh() {
        _edit = JSON.parse(JSON.stringify(_edit))
    }

    function _selectModel(name) {
        _errorText = ""
        let stored = name === "" ? null : VehicleModelManager.model(name)
        if (stored && stored.name !== undefined) {
            _originalName = name
            let copy = JSON.parse(JSON.stringify(stored))
            copy.cameras = copy.cameras || []
            copy.buttons = copy.buttons || []
            copy.motorTelemetry = Object.assign(_blankMotorTelemetry(), copy.motorTelemetry || {})
            copy.battery = Object.assign(_blankBattery(), copy.battery || {})
            copy.rcControl = Object.assign(_blankRcControl(), copy.rcControl || {})
            copy.speed = Object.assign(_blankSpeed(), copy.speed || {})
            delete copy.speed.profileName   // was only a name of the choice
            copy.panel = { rows: (copy.panel && copy.panel.rows) || [], effects: (copy.panel && copy.panel.effects) || [] }
            _edit = copy
        } else {
            _originalName = ""
            _edit = _blankModel()
        }
    }

    function _save() {
        if (_edit.battery && _edit.battery.enabled && !_batteryRangeValid(_edit.battery)) {
            _errorText = qsTr("Battery: the full voltage must be higher than the empty voltage.")
            return
        }
        if (_edit.speed && _edit.speed.source === "motors" && !(_edit.speed.kmhPer1000Rpm > 0)) {
            _errorText = qsTr("Speed: enter the km/h at 1000 motor rpm, or choose GPS.")
            return
        }
        if (_edit.speed && _edit.speed.source === "rc" && !(_edit.speed.maxKmh > 0 && _edit.speed.throttleChannel >= 1 && _edit.speed.throttleChannel <= 18)) {
            _errorText = qsTr("Speed: enter the throttle channel (1 to 18) and the top speed of the vehicle in km/h, or choose GPS.")
            return
        }
        for (const button of _edit.buttons) {
            const problem = button.mode === "rcSpeed" ? _rcSpeedProblem(button) : ""
            if (problem !== "") {
                _errorText = problem
                return
            }
        }
        _errorText = VehicleModelManager.saveModel(_originalName, _edit)
        if (_errorText === "") {
            _originalName = _edit.name.trim()
            _selectModel(_originalName)
            // Room vehicles using the model get the change
            RoomManager.publishRoomLinks()
            savedToast.show(qsTr("Model \"%1\" saved").arg(_originalName))
        }
    }

    function _delete() {
        if (_originalName !== "") {
            VehicleModelManager.deleteModel(_originalName)
        }
        _selectModel("")
    }

    function _fillCameraUrls(camera) {
        // Only empty addresses and the camera's own default RTSP addresses follow type, IP and login
        // changes; an address entered by hand (SRT, MediaMTX) stays as it is.
        if (VehicleModelManager.isCustomCameraUrl(camera.mainUrl) || VehicleModelManager.isCustomCameraUrl(camera.secondaryUrl)) {
            return
        }
        let urls = VehicleModelManager.cameraUrls(camera.type, camera.ip, camera.user, camera.password)
        if (urls.mainUrl !== "") {
            camera.mainUrl = urls.mainUrl
            camera.secondaryUrl = urls.secondaryUrl
            _refresh()
        }
    }

    readonly property var _streamTypes: ["RTSP", "SRT", "WebRTC"]

    /// Kind of a stream address: 0 RTSP, 1 SRT, 2 WebRTC (WHEP over http), -1 another kind
    function _streamType(url) {
        const scheme = url.trim().toLowerCase().split(":")[0]
        if (scheme.startsWith("rtsp")) {
            return 0
        }
        if (scheme === "srt") {
            return 1
        }
        if (["http", "https", "whep", "wheps"].indexOf(scheme) >= 0) {
            return 2
        }
        return -1
    }

    function _streamPlaceholder(type) {
        switch (type) {
        case 1:
            return qsTr("SRT address: srt://server:8890?streamid=read:path")
        case 2:
            return qsTr("WebRTC (WHEP) address: http://server:8889/path/whep")
        default:
            return qsTr("RTSP address: rtsp://server:8554/path")
        }
    }

    /// MediaMTX gives every path over RTSP (port 8554), SRT (8890) and WebRTC (8889), so its address of one kind
    /// becomes the same stream of another. A camera's own address (another port) has no such twin: it empties.
    /// @p https: the server of a WebRTC address made here takes https only
    function _convertStreamUrl(url, type, https) {
        const text = url.trim()
        const kind = _streamType(text)
        if (text === "" || kind === type) {
            return url
        }
        const parts = /^([a-z0-9+]+):\/\/(?:([^@\/]*)@)?([^:\/?#]+)(?::(\d+))?([^?#]*)(?:\?([^#]*))?/i.exec(text)
        if (!parts) {
            return ""
        }
        const host = parts[3]
        const port = parts[4] || ""
        let login = parts[2] || ""
        let path = ""
        if (kind === 0 && port === "8554") {
            path = parts[5]
        } else if (kind === 2) {
            path = parts[5].replace(/\/whep\/?$/i, "")
        } else if (kind === 1 && port === "8890") {
            const streamId = /(?:^|&)streamid=([^&]*)/.exec(parts[6] || "")
            const fields = streamId ? decodeURIComponent(streamId[1]).split(":") : []
            if (fields.length >= 2 && fields[0] === "read") {
                path = fields[1]
                if (fields.length >= 4) {
                    login = fields[2] + ":" + fields[3]
                }
            }
        }
        path = path.replace(/^\/+|\/+$/g, "")
        if (path === "") {
            return ""
        }
        switch (type) {
        case 0:
            return "rtsp://" + (login !== "" ? login + "@" : "") + host + ":8554/" + path
        case 1:
            return "srt://" + host + ":8890?streamid=read:" + path + (login !== "" ? ":" + login : "")
        default:
            return (https ? "https://" : "http://") + (login !== "" ? login + "@" : "") + host + ":8889/" + path + "/whep"
        }
    }

    // TRGN-Video picture settings, sent with every day/night switch; CameraControl has their defaults
    readonly property var _trgnImageFields: [
        { key: "image.luminance",   label: qsTr("Brightness") },
        { key: "image.contrast",    label: qsTr("Contrast") },
        { key: "image.saturation",  label: qsTr("Saturation") },
        { key: "image.hue",         label: qsTr("Hue") },
        { key: "isp.exposure",      label: qsTr("Exposure") },
        { key: "isp.wdr",           label: qsTr("WDR") },
        { key: "isp.aGain",         label: qsTr("Gain") }
    ]

    function _setCameraType(camera, index, type) {
        // The stream server on the TRGN-Video boards makes its own certificate; the servers of other cameras are
        // checked unless told not to
        if (camera.type !== type) {
            camera.trustSelfSigned = type === "TRGN-Video"
        }
        camera.type = type
        if (type === "TRGN-Video") {
            // The board's API names its cameras cam1, cam2, ...: by default the next one after the TRGN-Video
            // cameras above, as CameraControl assumes for a camera without an ID
            if (!camera.trgnCameraId) {
                const above = _edit.cameras.slice(0, index).filter(other => other.type === "TRGN-Video").length
                camera.trgnCameraId = "cam" + (above + 1)
            }
            camera.imageFields = Object.assign(CameraControl.trgnImageDefaults(), camera.imageFields || {})
        }
        _fillCameraUrls(camera)
        // The editor shows other fields for this type
        _refresh()
    }

    function _setTrgnImageField(camera, key, value) {
        if (!camera.imageFields) {
            camera.imageFields = CameraControl.trgnImageDefaults()
        }
        camera.imageFields[key] = value
    }

    function _moveCamera(index, offset) {
        let target = index + offset
        if (target < 0 || target >= _edit.cameras.length) {
            return
        }
        let camera = _edit.cameras[index]
        _edit.cameras[index] = _edit.cameras[target]
        _edit.cameras[target] = camera
        _refresh()
    }

    QGCPalette { id: qgcPal; colorGroupEnabled: true }

    // Each room has its own models: in another room the editor starts empty
    on_ScopeChanged: _selectModel("")

    property string _search: ""

    readonly property var _linkManager: QGroundControl.linkManager

    function _matches(entry) {
        return _search === "" || [ entry.name ].concat(entry.links).some(text => String(text).toLowerCase().indexOf(_search) >= 0)
    }

    /// The models grouped as the links are on the Links tab: by the folder of the first link that uses them; then
    /// the models no link uses, in their own order.
    /// Each group: { key, title, framed, free, entries: [{ name, links: [link names] }] }
    readonly property var _groups: {
        LinkFolders.names   // arranged again when the folder order changes
        const names = VehicleModelManager.modelNames
        const links = _linkManager.linkConfigurations
        const used = []
        const byFolder = {}
        const entries = {}
        for (let i = 0; i < links.count; i++) {
            const config = links.get(i)
            if (!config || config.dynamic || config.room !== _scope) {
                continue
            }
            used.push(config.folder)
            const name = config.vehicleModel
            if (name === "" || names.indexOf(name) < 0) {
                continue
            }
            if (entries[name]) {
                entries[name].links.push(config.name)
            } else {
                entries[name] = { name: name, links: [ config.name ] }
                byFolder[config.folder] = (byFolder[config.folder] || []).concat([ entries[name] ])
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
            entries:    names.filter(name => !entries[name]).map(name => ({ name: name, links: [] }))
        })
        return groups.filter(group => group.entries.length > 0)
    }

    /// Moves a model no link uses up or down among those models
    function _moveFreeModel(entries, position, steps) {
        const target = Math.max(0, Math.min(entries.length - 1, position + steps))
        if (target === position) {
            return
        }
        const names = VehicleModelManager.modelNames
        VehicleModelManager.moveModel(names.indexOf(entries[position].name), names.indexOf(entries[target].name))
    }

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
        id:                 fileDialog
        title:              qsTr("Vehicle Model")
        folder:             QGroundControl.settingsManager.appSettings.settingsSavePath
        rememberFolderKey:  "NxVehicleModelFilesFolder"
        nameFilters:        [ qsTr("Vehicle Models (*.json)"), qsTr("All Files (*)") ]
        defaultSuffix:      "json"

        onAcceptedForLoad: (file) => {
            close()
            root._errorText = VehicleModelManager.importModels(file)
            RoomManager.publishRoomLinks()
        }

        // Exports the stored model, so unsaved edits are not part of the file.
        onAcceptedForSave: (file) => {
            close()
            let error = VehicleModelManager.exportModel(root._originalName, file)
            root._errorText = error === "" ? qsTr("Exported to %1").arg(file) : error
        }
    }


    /// Model in the list on the left: name and what it holds; the selected one is tinted.
    component ListCard: Rectangle {
        id:                 listCard
        width:              parent ? parent.width : 0
        height:             listCardColumn.implicitHeight + ScreenTools.defaultFontPixelHeight * 1.2
        radius:             ScreenTools.defaultFontPixelHeight
        color:              selected ? Qt.rgba(79 / 255, 209 / 255, 197 / 255, 0.08) : (listCardMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.07) : Qt.rgba(1, 1, 1, 0.04))
        border.color:       selected ? qgcPal.buttonHighlight : Qt.rgba(1, 1, 1, 0.10)

        property string title
        property string subtitle
        property bool   selected:   false
        /// Models used by links follow the order of their links
        property bool   draggable:  true

        signal clicked()
        signal dropped(int steps)

        readonly property bool dragging: reorderDrag.active

        z:          dragging ? 10 : 0
        opacity:    dragging ? 0.85 : 1
        transform:  Translate { y: reorderDrag.active ? reorderDrag.activeTranslation.y : 0 }

        // Hold the card and drag it up or down to change the order
        // target is null: the card is moved visually only, the list order decides where it ends up
        DragHandler {
            id:                 reorderDrag
            target:             null
            enabled:            listCard.draggable
            xAxis.enabled:      false
            grabPermissions:    PointerHandler.CanTakeOverFromAnything

            property real lastY: 0

            onActiveTranslationChanged: if (active) lastY = activeTranslation.y
            onActiveChanged: {
                if (!active) {
                    listCard.dropped(Math.round(lastY / (listCard.height + listCard.parent.spacing)))
                    lastY = 0
                }
            }
        }

        Column {
            id:                     listCardColumn
            anchors.left:           parent.left
            anchors.right:          parent.right
            anchors.leftMargin:     ScreenTools.defaultFontPixelWidth * 1.6
            anchors.rightMargin:    anchors.leftMargin
            anchors.verticalCenter: parent.verticalCenter

            QGCLabel {
                width:          parent.width
                text:           listCard.title
                font.weight:    Font.ExtraBold
                font.pointSize: ScreenTools.mediumFontPointSize
                elide:          Text.ElideRight
            }
            QGCLabel {
                width:          parent.width
                text:           listCard.subtitle
                color:          qgcPal.colorGrey
                font.pointSize: ScreenTools.smallFontPointSize
                elide:          Text.ElideRight
                visible:        text !== ""
            }
        }

        MouseArea {
            id:             listCardMouse
            anchors.fill:   parent
            hoverEnabled:   true
            onClicked:      listCard.clicked()
        }
    }

    // ---- Left: the stored models ----
    ColumnLayout {
        id:                     listColumn
        anchors.left:           parent.left
        anchors.top:            parent.top
        anchors.bottom:         parent.bottom
        anchors.margins:        _margins
        width:                  ScreenTools.defaultFontPixelWidth * 38
        spacing:                _margins * 0.6

        RowLayout {
            Layout.fillWidth:   true

            QGCLabel {
                Layout.fillWidth:   true
                text:               qsTr("Models")
                font.weight:        Font.ExtraBold
                font.pointSize:     ScreenTools.largeFontPointSize
            }
            QGCButton {
                text:       qsTr("+ New")
                primary:    true
                onClicked:  root._selectModel("")
            }
        }

        QGCTextField {
            Layout.fillWidth:   true
            placeholderText:    qsTr("Search: model, link")
            onTextChanged:      root._search = text.trim().toLowerCase()
        }

        QGCFlickable {
            Layout.fillWidth:   true
            Layout.fillHeight:  true
            contentHeight:      modelListColumn.height
            clip:               true

            Column {
                id:         modelListColumn
                width:      parent.width
                spacing:    _margins * 0.5

                Repeater {
                    model: root._groups

                    // The models of a folder's links, or the ones no link uses
                    Rectangle {
                        id:             group
                        width:          modelListColumn.width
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

                                    ListCard {
                                        required property var modelData
                                        required property int index

                                        readonly property var _stored: VehicleModelManager.model(modelData.name)

                                        width:      cardColumn.width
                                        visible:    root._matches(modelData)
                                        title:      modelData.name
                                        subtitle:   [ qsTr("%1 cameras · %2 buttons").arg((_stored.cameras || []).length).arg((_stored.buttons || []).length) ]
                                                        .concat(modelData.links).join(" · ")
                                        selected:   modelData.name === root._originalName
                                        draggable:  group.modelData.free && root._search === ""
                                        onClicked:  root._selectModel(modelData.name)
                                        onDropped:  (steps) => root._moveFreeModel(group.modelData.entries, index, steps)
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

                QGCLabel {
                    width:      parent.width
                    wrapMode:   Text.WordWrap
                    text:       qsTr("No models yet. Create one or import a JSON file.")
                    color:      qgcPal.colorGrey
                    visible:    VehicleModelManager.modelNames.length === 0
                }
            }
        }

        QGCButton {
            Layout.fillWidth:   true
            text:               qsTr("Import from JSON...")
            onClicked:          fileDialog.openForLoad()
        }
    }

    // ---- Right: the model being edited ----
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
            contentHeight:      editorColumn.height
            clip:               true

            ColumnLayout {
                id:         editorColumn
                width:      editorFlickable.width
                spacing:    _margins

                RowLayout {
                    Layout.fillWidth:   true
                    spacing:            ScreenTools.defaultFontPixelWidth

                    ColumnLayout {
                        Layout.fillWidth:   true
                        spacing:            ScreenTools.defaultFontPixelHeight * 0.3

                        QGCLabel {
                            text:           qsTr("Model name")
                            color:          qgcPal.colorGrey
                            font.weight:    Font.DemiBold
                        }
                        QGCTextField {
                            Layout.fillWidth:   true
                            text:               root._edit.name
                            placeholderText:    qsTr("Model name")
                            font.weight:        Font.ExtraBold
                            onTextEdited:       root._edit.name = text
                        }
                    }

                    QGCButton {
                        Layout.alignment:   Qt.AlignBottom
                        text:               qsTr("Export JSON...")
                        enabled:            root._originalName !== ""
                        onClicked:          fileDialog.openForSave()
                    }
                }

                // Cameras
                RowLayout {
                    Layout.fillWidth:   true

                    QGCLabel {
                        Layout.fillWidth:   true
                        text:               qsTr("Cameras")
                        font.weight:        Font.ExtraBold
                        font.pointSize:     ScreenTools.mediumFontPointSize
                    }
                    QGCButton {
                        text: qsTr("+ Camera")
                        onClicked: {
                            root._edit.cameras.push(root._blankCamera())
                            root._refresh()
                        }
                    }
                }

                // Passwords and stream addresses saved on another computer (a copied settings folder) cannot be read
                // here: they stay stored as they were, but the model does not go to the room until they are entered
                QGCLabel {
                    Layout.fillWidth:   true
                    visible:            _unreadable.length > 0
                    wrapMode:           Text.WordWrap
                    color:              qgcPal.colorOrange
                    text:               qsTr("Saved on another computer and unreadable here: %1. Enter them again and save, otherwise the room's vehicles with this model are not sent to the room.").arg(_unreadable.join(", "))

                    readonly property var _unreadable: (root._edit.cameras || []).map(function(camera, index) {
                        const unreadable = [ "password", "mainUrl", "secondaryUrl", "talkUrl" ].some(function(key) {
                            return camera[key + "Unreadable"] !== undefined && (camera[key] || "") === ""
                        })
                        return unreadable ? (camera.name || qsTr("camera %1").arg(index + 1)) : ""
                    }).filter(function(name) { return name !== "" })
                }

                GridLayout {
                    Layout.fillWidth:   true
                    columns:            editorFlickable.width > ScreenTools.defaultFontPixelWidth * 110 ? 2 : 1
                    columnSpacing:      _margins
                    rowSpacing:         _margins

                    Repeater {
                        model: root._edit.cameras

                            SettingsGroupLayout {
                                id:                     cameraGroup
                                Layout.fillWidth:       true
                                Layout.alignment:       Qt.AlignTop
                                heading:                qsTr("Camera: %1").arg(modelData.name)

                                required property var modelData
                                required property int index

                                property var camera: root._edit.cameras[index]
                                // Controlled through the board's API: the address and login below are the API's
                                readonly property bool boardApi: modelData.type === "TRGN-Video"

                                QGCComboBox {
                                    Layout.fillWidth:   true
                                    model:              VehicleModelManager.cameraTypes
                                    currentIndex:       Math.max(0, VehicleModelManager.cameraTypes.indexOf(cameraGroup.modelData.type))
                                    onActivated: (typeIndex) => root._setCameraType(cameraGroup.camera, cameraGroup.index, VehicleModelManager.cameraTypes[typeIndex])
                                }

                                QGCTextField {
                                    Layout.fillWidth:   true
                                    text:               cameraGroup.modelData.name
                                    placeholderText:    qsTr("Camera Name")
                                    onTextEdited:       cameraGroup.camera.name = text
                                }

                                QGCTextField {
                                    Layout.fillWidth:   true
                                    text:               cameraGroup.modelData.ip
                                    placeholderText:    cameraGroup.boardApi ? qsTr("Board API address (https://192.168.3.1:3000)") : qsTr("IP address, or host:port when the camera's web/ONVIF port is forwarded")
                                    onTextEdited:       cameraGroup.camera.ip = text
                                    onEditingFinished:  root._fillCameraUrls(cameraGroup.camera)
                                }

                                QGCTextField {
                                    Layout.fillWidth:   true
                                    text:               cameraGroup.modelData.user
                                    placeholderText:    cameraGroup.boardApi ? qsTr("API user name") : qsTr("User name")
                                    onTextEdited:       cameraGroup.camera.user = text
                                    onEditingFinished:  root._fillCameraUrls(cameraGroup.camera)
                                }

                                QGCTextField {
                                    Layout.fillWidth:   true
                                    text:               cameraGroup.modelData.password
                                    placeholderText:    cameraGroup.boardApi ? qsTr("API password") : qsTr("Password")
                                    echoMode:           TextInput.Password
                                    onTextEdited:       cameraGroup.camera.password = text
                                    onEditingFinished:  root._fillCameraUrls(cameraGroup.camera)
                                }

                                RowLayout {
                                    Layout.fillWidth:   true
                                    spacing:            ScreenTools.defaultFontPixelWidth
                                    visible:            cameraGroup.boardApi

                                    QGCLabel { text: qsTr("Camera ID in the board API") }
                                    QGCTextField {
                                        Layout.fillWidth:   true
                                        text:               cameraGroup.modelData.trgnCameraId || ""
                                        placeholderText:    "cam1, cam2, cam3"
                                        onTextEdited:       cameraGroup.camera.trgnCameraId = text.trim()
                                    }
                                }

                                QGCLabel {
                                    Layout.fillWidth:   true
                                    visible:            cameraGroup.boardApi
                                    wrapMode:           Text.WordWrap
                                    text:               qsTr("Picture settings, sent to the camera with every day/night switch")
                                }

                                GridLayout {
                                    Layout.fillWidth:   true
                                    visible:            cameraGroup.boardApi
                                    columns:            4
                                    columnSpacing:      ScreenTools.defaultFontPixelWidth
                                    rowSpacing:         ScreenTools.defaultFontPixelHeight / 4

                                    Repeater {
                                        model: cameraGroup.boardApi ? root._trgnImageFields : []

                                        RowLayout {
                                            id:                     imageField
                                            Layout.fillWidth:       true
                                            Layout.columnSpan:      2
                                            spacing:                ScreenTools.defaultFontPixelWidth

                                            required property var modelData
                                            readonly property var stored: cameraGroup.modelData.imageFields || {}

                                            QGCLabel {
                                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 12
                                                text:                   imageField.modelData.label
                                            }
                                            QGCTextField {
                                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                                                text:                   imageField.stored[imageField.modelData.key] !== undefined
                                                                        ? String(imageField.stored[imageField.modelData.key])
                                                                        : CameraControl.trgnImageDefaults()[imageField.modelData.key]
                                                inputMethodHints:       Qt.ImhFormattedNumbersOnly
                                                validator:              IntValidator { }
                                                onTextEdited:           root._setTrgnImageField(cameraGroup.camera, imageField.modelData.key, text)
                                            }
                                        }
                                    }
                                }

                                // HD and SD streams, each RTSP, SRT or WebRTC; the kind follows the address
                                Repeater {
                                    model: [ { key: "mainUrl", label: "HD" }, { key: "secondaryUrl", label: "SD" } ]

                                    RowLayout {
                                        id:                 streamRow
                                        Layout.fillWidth:   true
                                        spacing:            ScreenTools.defaultFontPixelWidth

                                        required property var modelData
                                        property string url:        cameraGroup.modelData[modelData.key] || ""
                                        // Kind picked while the address is empty
                                        property int    chosenType: 0
                                        readonly property int shownType: url.trim() === "" ? chosenType : root._streamType(url)

                                        QGCLabel {
                                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 3
                                            text:                   streamRow.modelData.label
                                        }

                                        QGCComboBox {
                                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 12
                                            model:                  root._streamTypes
                                            currentIndex:           streamRow.shownType
                                            onActivated: (typeIndex) => {
                                                streamRow.chosenType = typeIndex
                                                const converted = root._convertStreamUrl(streamRow.url, typeIndex, cameraGroup.boardApi)
                                                cameraGroup.camera[streamRow.modelData.key] = converted
                                                streamRow.url = converted
                                            }
                                        }

                                        QGCTextField {
                                            Layout.fillWidth:   true
                                            text:               streamRow.url
                                            placeholderText:    root._streamPlaceholder(streamRow.shownType)
                                            onTextEdited: {
                                                cameraGroup.camera[streamRow.modelData.key] = text
                                                streamRow.url = text
                                            }
                                        }
                                    }
                                }

                                QGCCheckBox {
                                    Layout.fillWidth:   true
                                    text:               qsTr("Trust a self-signed certificate (WebRTC over https)")
                                    checked:            cameraGroup.modelData.trustSelfSigned ?? cameraGroup.boardApi
                                    onClicked:          cameraGroup.camera.trustSelfSigned = checked
                                }

                                QGCCheckBox {
                                    text:       qsTr("Audio Enabled")
                                    checked:    cameraGroup.modelData.audio === true
                                    onClicked:  cameraGroup.camera.audio = checked
                                }

                                QGCCheckBox {
                                    id:         microphoneCheck
                                    text:       qsTr("Microphone Enabled")
                                    checked:    cameraGroup.modelData.microphone === true
                                    onClicked:  cameraGroup.camera.microphone = checked
                                }

                                QGCTextField {
                                    Layout.fillWidth:   true
                                    visible:            microphoneCheck.checked
                                    text:               cameraGroup.modelData.talkUrl || ""
                                    placeholderText:    qsTr("Camera's own RTSP address for the microphone, not MediaMTX (empty: the RTSP URL above)")
                                    onTextEdited:       cameraGroup.camera.talkUrl = text
                                }

                                RowLayout {
                                    spacing: ScreenTools.defaultFontPixelWidth

                                    QGCButton {
                                        text:       "↑"
                                        visible:    cameraGroup.index > 0
                                        onClicked:  root._moveCamera(cameraGroup.index, -1)
                                    }

                                    QGCButton {
                                        text:       "↓"
                                        visible:    cameraGroup.index < root._edit.cameras.length - 1
                                        onClicked:  root._moveCamera(cameraGroup.index, 1)
                                    }

                                    QGCButton {
                                        text: qsTr("Delete Camera")
                                        onClicked: {
                                            root._edit.cameras.splice(cameraGroup.index, 1)
                                            root._refresh()
                                        }
                                    }
                                }
                            }
                    }
                }

                // Buttons
                RowLayout {
                    Layout.fillWidth:   true
                    Layout.topMargin:   _margins * 0.5

                    QGCLabel {
                        Layout.fillWidth:   true
                        text:               qsTr("Buttons on screen")
                        font.weight:        Font.ExtraBold
                        font.pointSize:     ScreenTools.mediumFontPointSize
                    }
                    QGCButton {
                        text: qsTr("+ Button")
                        onClicked: {
                            root._edit.buttons.push({ name: "", functions: [ root._blankFunction() ] })
                            root._refresh()
                        }
                    }
                }

                Repeater {
                    model: root._edit.buttons

                    SettingsGroupLayout {
                        id:                     buttonGroup
                        Layout.fillWidth:       true
                        heading:                qsTr("Button: %1").arg(modelData.name)

                        required property var modelData
                        required property int index

                        property var button: root._edit.buttons[index]
                        readonly property bool rcSpeed: modelData.mode === "rcSpeed"

                        QGCTextField {
                            Layout.fillWidth:   true
                            text:               buttonGroup.modelData.name
                            placeholderText:    qsTr("Button name")
                            onTextEdited:       buttonGroup.button.name = text
                        }

                        // How a tap on the button behaves
                        RowLayout {
                            spacing: ScreenTools.defaultFontPixelWidth

                            QGCLabel { text: qsTr("Mode:") }

                            QGCComboBox {
                                id:                     modeCombo
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 28
                                model:                  [ qsTr("Switch (on / off)"), qsTr("Hold (on while pressed)"), qsTr("Several values (a segment for each)"), qsTr("Speed by RC channel") ]
                                readonly property var modes: [ "toggle", "momentary", "steps", "rcSpeed" ]
                                currentIndex:           Math.max(0, modes.indexOf(buttonGroup.modelData.mode))
                                onActivated: (modeIndex) => {
                                    const button = buttonGroup.button
                                    button.mode = modes[modeIndex]
                                    if (button.mode === "rcSpeed") {
                                        // It sends nothing of its own, also not on a version that does not know it
                                        root._edit.buttons[buttonGroup.index] = Object.assign(root._blankRcSpeed(), button,
                                                                                              { functions: [], resetOnDisarm: false, restoreOnArm: false })
                                    } else if (button.functions.length === 0) {
                                        button.functions.push(root._blankFunction())
                                    }
                                    root._refresh()
                                }
                            }
                        }

                        // Speed by RC channel: the channels, then a text and a share of the full stroke for each speed
                        GridLayout {
                            columns:        3
                            columnSpacing:  ScreenTools.defaultFontPixelWidth * 2
                            rowSpacing:     ScreenTools.defaultFontPixelHeight * 0.3
                            visible:        buttonGroup.rcSpeed

                            QGCLabel { text: qsTr("Movement, channel number") }
                            QGCTextField {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                                Layout.columnSpan:      2
                                text:                   buttonGroup.modelData.moveChannel > 0 ? String(buttonGroup.modelData.moveChannel) : ""
                                numericValuesOnly:      true
                                validator:              IntValidator { bottom: 1; top: 18 }
                                onTextEdited:           buttonGroup.button.moveChannel = parseInt(text) || 0
                            }

                            QGCLabel { text: qsTr("Turn, channel number") }
                            QGCTextField {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                                text:                   buttonGroup.modelData.turnChannel > 0 ? String(buttonGroup.modelData.turnChannel) : ""
                                numericValuesOnly:      true
                                validator:              IntValidator { bottom: 1; top: 18 }
                                onTextEdited:           buttonGroup.button.turnChannel = parseInt(text) || 0
                            }
                            RowLayout {
                                spacing: ScreenTools.defaultFontPixelWidth

                                QGCCheckBoxSlider {
                                    text:       qsTr("Limit")
                                    checked:    buttonGroup.modelData.turnLimited === true
                                    onClicked: {
                                        buttonGroup.button.turnLimited = checked
                                        root._refresh()
                                    }
                                }
                                QGCTextField {
                                    Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                                    visible:                buttonGroup.modelData.turnLimited === true
                                    text:                   buttonGroup.modelData.turnPercent > 0 ? String(buttonGroup.modelData.turnPercent) : ""
                                    numericValuesOnly:      true
                                    validator:              IntValidator { bottom: 1; top: 100 }
                                    onTextEdited:           buttonGroup.button.turnPercent = parseInt(text) || 0
                                }
                                QGCLabel {
                                    text:       "%"
                                    visible:    buttonGroup.modelData.turnLimited === true
                                }
                            }
                        }

                        QGCLabel {
                            Layout.fillWidth:   true
                            wrapMode:           Text.WordWrap
                            visible:            buttonGroup.rcSpeed
                            text:               qsTr("Speeds (text on the button, share of the full stroke of both channels):")
                        }

                        Repeater {
                            model: buttonGroup.rcSpeed ? buttonGroup.modelData.speeds : []

                            RowLayout {
                                id:         speedRow
                                spacing:    ScreenTools.defaultFontPixelWidth

                                required property var modelData
                                required property int index

                                property var speed: buttonGroup.button.speeds[index]

                                QGCTextField {
                                    Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 24
                                    text:                   speedRow.modelData.name
                                    placeholderText:        String(speedRow.index + 1)
                                    onTextEdited:           speedRow.speed.name = text
                                }
                                QGCTextField {
                                    Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                                    text:                   speedRow.modelData.percent > 0 ? String(speedRow.modelData.percent) : ""
                                    numericValuesOnly:      true
                                    validator:              IntValidator { bottom: 1; top: 100 }
                                    onTextEdited:           speedRow.speed.percent = parseInt(text) || 0
                                }
                                QGCLabel { text: "%" }
                                QGCButton {
                                    text: qsTr("Remove")
                                    onClicked: {
                                        buttonGroup.button.speeds.splice(speedRow.index, 1)
                                        root._refresh()
                                    }
                                }
                            }
                        }

                        QGCLabel {
                            Layout.fillWidth:   true
                            visible:            buttonGroup.rcSpeed
                            wrapMode:           Text.WordWrap
                            color:              qgcPal.colorGrey
                            font.pointSize:     ScreenTools.smallFontPointSize
                            text:               qsTr("A speed limits movement and turning alike. The limit slows the turn further: at a speed of 70 % and a limit of 70 % the turn gets 49 %. After connecting, the first speed is chosen. The local HotRC remote is not limited.")
                        }

                        // A switch can name both states, e.g. "Day" / "Thermal"; with a GPIO (relay) function it
                        // shows the state the vehicle reports for that relay
                        ColumnLayout {
                            Layout.fillWidth:   true
                            spacing:            0
                            visible:            !["momentary", "steps", "rcSpeed"].includes(buttonGroup.modelData.mode)

                            QGCTextField {
                                Layout.fillWidth:   true
                                text:               buttonGroup.modelData.onName ?? ""
                                placeholderText:    qsTr("Name when on (optional)")
                                onTextEdited:       buttonGroup.button.onName = text
                            }
                            QGCLabel {
                                Layout.fillWidth:   true
                                wrapMode:           Text.WordWrap
                                color:              qgcPal.colorGrey
                                font.pointSize:     ScreenTools.smallFontPointSize
                                text:               qsTr("Shown instead of the name while the button is on. A GPIO function follows the relay as the vehicle reports it (RELAY_STATUS): the GPIO channel is the relay number of DO_SET_RELAY, from 0.")
                            }
                        }

                        QGCCheckBox {
                            text:       qsTr("On disarm: PWM to 1000, GPIO to 0")
                            visible:    !buttonGroup.rcSpeed
                            checked:    buttonGroup.modelData.resetOnDisarm === true
                            onClicked: {
                                buttonGroup.button.resetOnDisarm = checked
                                root._refresh()
                            }
                        }

                        // Not for a hold button: nothing is held after the arm
                        QGCCheckBox {
                            Layout.leftMargin:  ScreenTools.defaultFontPixelWidth * 3
                            text:               qsTr("On arm: back to the value before the disarm")
                            visible:            buttonGroup.modelData.resetOnDisarm === true && buttonGroup.modelData.mode !== "momentary"
                            checked:            buttonGroup.modelData.restoreOnArm === true
                            onClicked:          buttonGroup.button.restoreOnArm = checked
                        }

                        QGCLabel {
                            Layout.fillWidth:   true
                            wrapMode:           Text.WordWrap
                            visible:            !buttonGroup.rcSpeed
                            text:               buttonGroup.modelData.mode === "steps"
                                                    ? qsTr("Functions (output, type, values one after another, for example 1000,1500,2000):")
                                                    : qsTr("Functions (output, type, value when on, value when off; leave Off empty to send nothing):")
                        }

                        Repeater {
                            model: buttonGroup.modelData.functions

                            RowLayout {
                                id:                 functionRow
                                Layout.fillWidth:   true
                                spacing:            ScreenTools.defaultFontPixelWidth

                                required property var modelData
                                required property int index

                                property var fn: buttonGroup.button.functions[index]

                                // Servo output number for PWM, relay number for GPIO, transmitter channel (5-18) for RC
                                QGCTextField {
                                    Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                                    text:                   functionRow.modelData.channel
                                    numericValuesOnly:      true
                                    validator:              IntValidator {
                                        bottom: functionRow.modelData.kind === "rc" ? 5 : 0
                                        top:    functionRow.modelData.kind === "rc" ? 18 : 32
                                    }
                                    onTextEdited:           functionRow.fn.channel = parseInt(text) || 0
                                }

                                QGCComboBox {
                                    Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 14
                                    model:                  [ qsTr("PWM"), qsTr("GPIO"), qsTr("RC channel") ]
                                    currentIndex:           functionRow.modelData.kind === "gpio" ? 1 : (functionRow.modelData.kind === "rc" ? 2 : 0)
                                    onActivated: (kindIndex) => {
                                        functionRow.fn.kind = kindIndex === 1 ? "gpio" : (kindIndex === 2 ? "rc" : "pwm")
                                        functionRow.fn.value = kindIndex === 1 ? 1 : 2000
                                        functionRow.fn.offValue = kindIndex === 1 ? 0 : 1000
                                        // Channels 1-4 are the sticks'
                                        if (kindIndex === 2) {
                                            functionRow.fn.channel = Math.min(18, Math.max(5, functionRow.fn.channel || 0))
                                        }
                                        root._refresh()
                                    }
                                }

                                // Steps mode: the values the button walks through, one per tap
                                QGCTextField {
                                    Layout.fillWidth:   true
                                    visible:            buttonGroup.modelData.mode === "steps"
                                    text:               (functionRow.modelData.steps || []).join(",")
                                    placeholderText:    "1000,1500,2000"
                                    onTextEdited: {
                                        functionRow.fn.steps = text.split(",")
                                            .map(function(part) { return parseInt(part.trim()) })
                                            .filter(function(value) { return !isNaN(value) })
                                    }
                                }

                                // PWM: pulse width in microseconds. GPIO: 0 or 1. Sent when the button is switched on.
                                QGCTextField {
                                    Layout.fillWidth:   true
                                    visible:            buttonGroup.modelData.mode !== "steps"
                                    text:               functionRow.modelData.value
                                    placeholderText:    qsTr("On")
                                    numericValuesOnly:  true
                                    validator:          IntValidator {
                                        bottom: functionRow.modelData.kind === "gpio" ? 0 : 500
                                        top:    functionRow.modelData.kind === "gpio" ? 1 : 2500
                                    }
                                    onTextEdited:       functionRow.fn.value = parseInt(text) || 0
                                }

                                // Sent when the button is switched off again (or released). Empty: nothing is sent.
                                QGCTextField {
                                    Layout.fillWidth:   true
                                    visible:            buttonGroup.modelData.mode !== "steps"
                                    text:               (functionRow.modelData.sendOff !== false && functionRow.modelData.offValue !== undefined) ? functionRow.modelData.offValue : ""
                                    placeholderText:    qsTr("Off")
                                    numericValuesOnly:  true
                                    validator:          IntValidator {
                                        bottom: functionRow.modelData.kind === "gpio" ? 0 : 500
                                        top:    functionRow.modelData.kind === "gpio" ? 1 : 2500
                                    }
                                    onTextEdited: {
                                        if (text === "") {
                                            functionRow.fn.sendOff = false
                                        } else {
                                            functionRow.fn.sendOff = true
                                            functionRow.fn.offValue = parseInt(text) || 0
                                        }
                                    }
                                }

                                QGCButton {
                                    text: qsTr("Remove")
                                    onClicked: {
                                        buttonGroup.button.functions.splice(functionRow.index, 1)
                                        root._refresh()
                                    }
                                }
                            }
                        }

                        // An RC channel is not an output: say what the vehicle does with it
                        QGCLabel {
                            Layout.fillWidth:   true
                            visible:            (buttonGroup.modelData.functions || []).some(function(fn) { return fn.kind === "rc" })
                            wrapMode:           Text.WordWrap
                            color:              qgcPal.colorGrey
                            font.pointSize:     ScreenTools.smallFontPointSize
                            text:               qsTr("RC channel: a transmitter channel from 5 to 18, sent as if from the TX12 (RC override) and held while NX Rover is connected. The vehicle does what its RCx_OPTION for that channel says. Not sent while the local HotRC remote has the vehicle; RC_OVERRIDE_TIME must not be 0.")
                        }

                        RowLayout {
                            spacing: ScreenTools.defaultFontPixelWidth

                            QGCButton {
                                text: qsTr("Delete Button")
                                onClicked: {
                                    root._edit.buttons.splice(buttonGroup.index, 1)
                                    root._buttonRemoved(buttonGroup.index)
                                    root._refresh()
                                }
                            }

                            QGCButton {
                                text:       qsTr("Add Speed")
                                visible:    buttonGroup.rcSpeed
                                onClicked: {
                                    const speeds = buttonGroup.button.speeds
                                    speeds.push({ name: String(speeds.length + 1), percent: 100 })
                                    root._refresh()
                                }
                            }

                            QGCButton {
                                text:       qsTr("Add Function")
                                visible:    !buttonGroup.rcSpeed
                                onClicked: {
                                    buttonGroup.button.functions.push(root._blankFunction())
                                    root._refresh()
                                }
                            }
                        }
                    }
                }

                // Panel on the main screen: timers, stopwatches and texts, started by the model's buttons
                SettingsGroupLayout {
                    id:                 panelGroup
                    Layout.fillWidth:   true
                    Layout.topMargin:   _margins * 0.5
                    heading:            qsTr("Panel on the main screen")
                    headingDescription: qsTr("Rows shown in a panel at the top left of the main screen (on/off in the gear menu). A timer counts down from its time, a stopwatch counts up; a row with a button starts when the button is switched on and stops and resets when it is switched off. A timer at zero blinks red. A text row lights up while its button is on.")

                    readonly property var _rows: root._edit.panel ? root._edit.panel.rows : []
                    readonly property var _buttonNames: [ qsTr("No button") ].concat(root._edit.buttons.map(function(button, index) {
                        return button.name !== "" ? button.name : qsTr("Button %1").arg(index + 1)
                    }))

                    Repeater {
                        model: panelGroup._rows

                        RowLayout {
                            id:                 panelRow
                            Layout.fillWidth:   true
                            spacing:            ScreenTools.defaultFontPixelWidth

                            required property var modelData
                            required property int index

                            property var row: root._edit.panel.rows[index]

                            QGCTextField {
                                Layout.fillWidth:   true
                                text:               panelRow.modelData.title
                                placeholderText:    qsTr("Name")
                                onTextEdited:       panelRow.row.title = text
                            }

                            QGCComboBox {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 16
                                model:                  [ qsTr("Timer"), qsTr("Stopwatch"), qsTr("Text") ]
                                currentIndex:           [ "timer", "stopwatch", "text" ].indexOf(panelRow.modelData.type)
                                onActivated: (typeIndex) => {
                                    panelRow.row.type = [ "timer", "stopwatch", "text" ][typeIndex]
                                    root._refresh()
                                }
                            }

                            // Timer: its time. Text: what the row says.
                            QGCTextField {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 14
                                visible:                panelRow.modelData.type === "timer"
                                text:                   root._formatDuration(panelRow.modelData.seconds || 0)
                                placeholderText:        "1:30"
                                onEditingFinished: {
                                    const seconds = root._parseDuration(text)
                                    if (seconds > 0) {
                                        panelRow.row.seconds = seconds
                                    }
                                    text = root._formatDuration(panelRow.row.seconds || 0)
                                }
                            }
                            QGCTextField {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 14
                                visible:                panelRow.modelData.type === "text"
                                text:                   panelRow.modelData.text || ""
                                placeholderText:        qsTr("Text")
                                onTextEdited:           panelRow.row.text = text
                            }
                            Item {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 14
                                visible:                panelRow.modelData.type === "stopwatch"
                            }

                            QGCComboBox {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 18
                                model:                  panelGroup._buttonNames
                                currentIndex:           (panelRow.modelData.button ?? -1) + 1
                                onActivated:            (buttonIndex) => panelRow.row.button = buttonIndex - 1
                            }

                            QGCButton {
                                text:       "✕"
                                onClicked: {
                                    root._edit.panel.rows.splice(panelRow.index, 1)
                                    root._refresh()
                                }
                            }
                        }
                    }

                    QGCButton {
                        text: qsTr("+ Row")
                        onClicked: {
                            if (!root._edit.panel) {
                                root._edit.panel = { rows: [], effects: [] }
                            }
                            root._edit.panel.rows.push(root._blankPanelRow())
                            root._refresh()
                        }
                    }

                    // Animations around the panel's frame, each while its button is on
                    QGCLabel {
                        Layout.fillWidth:   true
                        Layout.topMargin:   _margins * 0.5
                        text:               qsTr("Frame animations")
                        font.weight:        Font.Bold
                    }
                    QGCLabel {
                        Layout.fillWidth:   true
                        text:               qsTr("Play around the panel while their button is on; with several on, the one switched on last.")
                        wrapMode:           Text.WordWrap
                        color:              qgcPal.colorGrey
                        font.pointSize:     ScreenTools.smallFontPointSize
                    }

                    Repeater {
                        model: root._edit.panel ? (root._edit.panel.effects || []) : []

                        RowLayout {
                            id:                 effectRow
                            Layout.fillWidth:   true
                            spacing:            ScreenTools.defaultFontPixelWidth

                            required property var modelData
                            required property int index

                            property var effect: root._edit.panel.effects[index]

                            QGCComboBox {
                                Layout.fillWidth:   true
                                model:              [ qsTr("White glow"), qsTr("Red glow"), qsTr("Flame") ]
                                currentIndex:       Math.max(0, root._effectKinds.indexOf(effectRow.modelData.kind))
                                onActivated:        (kindIndex) => effectRow.effect.kind = root._effectKinds[kindIndex]
                            }

                            QGCComboBox {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 18
                                model:                  panelGroup._buttonNames
                                currentIndex:           (effectRow.modelData.button ?? -1) + 1
                                onActivated:            (buttonIndex) => effectRow.effect.button = buttonIndex - 1
                            }

                            QGCButton {
                                text:       "✕"
                                onClicked: {
                                    root._edit.panel.effects.splice(effectRow.index, 1)
                                    root._refresh()
                                }
                            }
                        }
                    }

                    QGCButton {
                        text: qsTr("+ Animation")
                        onClicked: {
                            if (!root._edit.panel) {
                                root._edit.panel = { rows: [], effects: [] }
                            }
                            if (!root._edit.panel.effects) {
                                root._edit.panel.effects = []
                            }
                            root._edit.panel.effects.push(root._blankPanelEffect())
                            root._refresh()
                        }
                    }
                }

                // Motor telemetry: temperature and current of the motor controllers from the autopilot
                SettingsGroupLayout {
                    id:                 motorGroup
                    Layout.fillWidth:   true
                    Layout.topMargin:   _margins * 0.5
                    heading:            qsTr("Motor telemetry")
                    headingDescription: qsTr("Temperature and current of the left and right motor controllers (ESC telemetry from the autopilot, DroneCAN controllers). Leave off for controllers that do not report it.")

                    property var telemetry: root._edit.motorTelemetry || root._blankMotorTelemetry()

                    function numberText(value) {
                        return value > 0 ? String(value) : ""
                    }

                    QGCCheckBox {
                        text:       qsTr("Enabled")
                        checked:    motorGroup.telemetry.enabled === true
                        onClicked: {
                            root._edit.motorTelemetry = motorGroup.telemetry
                            root._edit.motorTelemetry.enabled = checked
                            root._refresh()
                        }
                    }

                    GridLayout {
                        columns:        3
                        columnSpacing:  ScreenTools.defaultFontPixelWidth * 2
                        rowSpacing:     ScreenTools.defaultFontPixelHeight * 0.3
                        enabled:        motorGroup.telemetry.enabled === true

                        QGCLabel { text: "" }
                        QGCLabel { text: qsTr("Left");  font.weight: Font.DemiBold }
                        QGCLabel { text: qsTr("Right"); font.weight: Font.DemiBold }

                        QGCLabel { text: qsTr("ESC number") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            text:                   String(motorGroup.telemetry.leftEsc)
                            validator:              IntValidator { bottom: 1; top: 8 }
                            onTextEdited:           motorGroup.telemetry.leftEsc = parseInt(text) || 1
                        }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            text:                   String(motorGroup.telemetry.rightEsc)
                            validator:              IntValidator { bottom: 1; top: 8 }
                            onTextEdited:           motorGroup.telemetry.rightEsc = parseInt(text) || 2
                        }

                        // For a vehicle whose controllers report left and right the other way round
                        QGCLabel { text: "" }
                        QGCButton {
                            Layout.columnSpan:  2
                            text:               qsTr("Swap left and right")
                            onClicked: {
                                root._edit.motorTelemetry = motorGroup.telemetry
                                const left = root._edit.motorTelemetry.leftEsc
                                root._edit.motorTelemetry.leftEsc = root._edit.motorTelemetry.rightEsc
                                root._edit.motorTelemetry.rightEsc = left
                                root._refresh()
                            }
                        }

                        QGCLabel { text: "" }
                        QGCLabel { text: qsTr("Warning");  font.weight: Font.DemiBold; color: qgcPal.colorOrange }
                        QGCLabel { text: qsTr("Critical"); font.weight: Font.DemiBold; color: qgcPal.colorRed }

                        // Off for controllers that report no real temperature: no readout on the main screen, no alarms
                        QGCCheckBox {
                            text:       qsTr("Temperature, °C")
                            checked:    motorGroup.telemetry.showTemperature !== false
                            onClicked: {
                                root._edit.motorTelemetry = motorGroup.telemetry
                                root._edit.motorTelemetry.showTemperature = checked
                                root._refresh()
                            }
                        }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            enabled:                motorGroup.telemetry.showTemperature !== false
                            text:                   motorGroup.numberText(motorGroup.telemetry.tempWarn)
                            placeholderText:        qsTr("off")
                            validator:              IntValidator { bottom: 0; top: 250 }
                            onTextEdited:           motorGroup.telemetry.tempWarn = parseInt(text) || 0
                        }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            enabled:                motorGroup.telemetry.showTemperature !== false
                            text:                   motorGroup.numberText(motorGroup.telemetry.tempCrit)
                            placeholderText:        qsTr("off")
                            validator:              IntValidator { bottom: 0; top: 250 }
                            onTextEdited:           motorGroup.telemetry.tempCrit = parseInt(text) || 0
                        }

                        QGCLabel { text: qsTr("Current, A") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            text:                   motorGroup.numberText(motorGroup.telemetry.currentWarn)
                            placeholderText:        qsTr("off")
                            validator:              IntValidator { bottom: 0; top: 650 }
                            onTextEdited:           motorGroup.telemetry.currentWarn = parseInt(text) || 0
                        }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            text:                   motorGroup.numberText(motorGroup.telemetry.currentCrit)
                            placeholderText:        qsTr("off")
                            validator:              IntValidator { bottom: 0; top: 650 }
                            onTextEdited:           motorGroup.telemetry.currentCrit = parseInt(text) || 0
                        }
                    }
                }

                // Speed: from GPS, from the motor revolutions (ESC telemetry), or from the throttle channel
                SettingsGroupLayout {
                    id:                 speedGroup
                    Layout.fillWidth:   true
                    Layout.topMargin:   _margins * 0.5
                    heading:            qsTr("Speed")
                    headingDescription: qsTr("Where the speed on the main screen comes from. GPS can be jammed or spoofed and then shows a wrong speed (a standing vehicle at 200 km/h). Set here, it is used for this vehicle on every computer.")

                    property var speed: root._edit.speed || root._blankSpeed()
                    readonly property var  sources:     [ "gps", "motors", "rc" ]
                    readonly property int  sourceIndex: Math.max(0, sources.indexOf(speed.source))
                    readonly property bool fromMotors:  sources[sourceIndex] === "motors"
                    readonly property bool fromRc:      sources[sourceIndex] === "rc"

                    function number(text) {
                        const value = parseFloat(text.replace(",", "."))
                        return isNaN(value) || value < 0 ? 0 : value
                    }

                    GridLayout {
                        columns:        2
                        columnSpacing:  ScreenTools.defaultFontPixelWidth * 2
                        rowSpacing:     ScreenTools.defaultFontPixelHeight * 0.3

                        QGCLabel { text: qsTr("Speed source") }
                        QGCComboBox {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 28
                            model:                  [ qsTr("GPS"), qsTr("Motor revolutions"), qsTr("RC channel") ]
                            currentIndex:           speedGroup.sourceIndex
                            onActivated: (sourceIndex) => {
                                root._edit.speed = speedGroup.speed
                                root._edit.speed.source = speedGroup.sources[sourceIndex]
                                root._refresh()
                            }
                        }

                        QGCLabel {
                            text:       qsTr("km/h at 1000 motor rpm")
                            visible:    speedGroup.fromMotors
                        }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            visible:                speedGroup.fromMotors
                            text:                   speedGroup.speed.kmhPer1000Rpm > 0 ? String(speedGroup.speed.kmhPer1000Rpm) : ""
                            placeholderText:        qsTr("not set")
                            validator:              RegularExpressionValidator { regularExpression: /^[0-9]{0,4}([.,][0-9]{0,3})?$/ }
                            onTextEdited:           speedGroup.speed.kmhPer1000Rpm = speedGroup.number(text)
                        }

                        QGCLabel {
                            text:       qsTr("Throttle channel number")
                            visible:    speedGroup.fromRc
                        }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            visible:                speedGroup.fromRc
                            text:                   speedGroup.speed.throttleChannel > 0 ? String(speedGroup.speed.throttleChannel) : ""
                            placeholderText:        qsTr("not set")
                            numericValuesOnly:      true
                            validator:              IntValidator { bottom: 1; top: 18 }
                            onTextEdited:           speedGroup.speed.throttleChannel = parseInt(text) || 0
                        }

                        QGCLabel {
                            text:       qsTr("Top speed, km/h")
                            visible:    speedGroup.fromRc
                        }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            visible:                speedGroup.fromRc
                            text:                   speedGroup.speed.maxKmh > 0 ? String(speedGroup.speed.maxKmh) : ""
                            placeholderText:        qsTr("not set")
                            validator:              RegularExpressionValidator { regularExpression: /^[0-9]{0,3}([.,][0-9]?)?$/ }
                            onTextEdited:           speedGroup.speed.maxKmh = speedGroup.number(text)
                        }
                    }

                    QGCLabel {
                        Layout.fillWidth:   true
                        visible:            speedGroup.fromMotors || speedGroup.fromRc
                        wrapMode:           Text.WordWrap
                        font.pointSize:     ScreenTools.smallFontPointSize
                        color:              qgcPal.colorGrey
                        text:               speedGroup.fromRc
                                                ? qsTr("An estimate from the throttle channel: the top speed at full throttle, half of it at half throttle, 0 while disarmed or in Hold. It does not see slopes, mud or spinning wheels.")
                                                : qsTr("The speed is the average of the motors that report revolutions. To find the number: on a trip with good GPS, the GPS speed in km/h x 1000 / the motor rpm.")
                    }
                }

                // Battery: charge from the voltage, for this vehicle in place of the battery menu of the main screen
                SettingsGroupLayout {
                    id:                 batteryGroup
                    Layout.fillWidth:   true
                    Layout.topMargin:   _margins * 0.5
                    heading:            qsTr("Battery")
                    headingDescription: qsTr("Charge on the main screen from the battery voltage: the voltage of an empty (0%) and of a full (100%) battery. Set here, it is used for this vehicle on every computer, in place of the values in the battery menu of the main screen.")

                    property var battery: root._edit.battery || root._blankBattery()
                    // Field edits change the object in place, which bindings do not see; counting them re-checks
                    property int  edits:        0
                    readonly property bool rangeValid: { edits; return root._batteryRangeValid(battery) }

                    function voltageText(value) {
                        return value > 0 ? String(value) : ""
                    }

                    function parseVoltage(text) {
                        const value = parseFloat(text.replace(",", "."))
                        return isNaN(value) ? 0 : value
                    }

                    QGCCheckBox {
                        text:       qsTr("Percentage from voltage")
                        checked:    batteryGroup.battery.enabled === true
                        onClicked: {
                            root._edit.battery = batteryGroup.battery
                            root._edit.battery.enabled = checked
                            root._refresh()
                        }
                    }

                    GridLayout {
                        columns:        2
                        columnSpacing:  ScreenTools.defaultFontPixelWidth * 2
                        rowSpacing:     ScreenTools.defaultFontPixelHeight * 0.3
                        enabled:        batteryGroup.battery.enabled === true

                        QGCLabel { text: qsTr("Empty (0%), V") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            text:                   batteryGroup.voltageText(batteryGroup.battery.emptyVoltage)
                            validator:              RegularExpressionValidator { regularExpression: /^\d{0,3}([.,]\d{0,2})?$/ }
                            onTextEdited: {
                                batteryGroup.battery.emptyVoltage = batteryGroup.parseVoltage(text)
                                batteryGroup.edits++
                            }
                        }

                        QGCLabel { text: qsTr("Full (100%), V") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            text:                   batteryGroup.voltageText(batteryGroup.battery.fullVoltage)
                            validator:              RegularExpressionValidator { regularExpression: /^\d{0,3}([.,]\d{0,2})?$/ }
                            onTextEdited: {
                                batteryGroup.battery.fullVoltage = batteryGroup.parseVoltage(text)
                                batteryGroup.edits++
                            }
                        }
                    }

                    QGCLabel {
                        Layout.fillWidth:   true
                        wrapMode:           Text.WordWrap
                        color:              qgcPal.colorOrange
                        text:               qsTr("Full voltage must be higher than empty voltage")
                        visible:            batteryGroup.battery.enabled === true && !batteryGroup.rangeValid
                    }
                }

                // Control: the joystick over MAVLink, or the UDP RC frames of the TX12 Ethernet module for vehicles that
                // take no control over MAVLink
                SettingsGroupLayout {
                    id:                 rcGroup
                    Layout.fillWidth:   true
                    Layout.topMargin:   _margins * 0.5
                    heading:            qsTr("Control")
                    headingDescription: qsTr("UDP RC: 16 channels in CRSF units (172–992–1811) over UDP, as the Ethernet module of the TX12 sends them, for vehicles that take no joystick, arm or mode commands over MAVLink. The stream runs while the link is on and ends with a second of neutral and disarm. Arm comes only from the arm switch of the transmitter.")

                    property var rc: root._edit.rcControl || root._blankRcControl()
                    // Field edits change the object in place, which bindings do not see; counting them re-checks
                    property int  edits:    0
                    readonly property bool udp: rc.type === "udp"
                    readonly property string problem: { edits; return udp ? UdpRcManager.rcProblem(rc) : "" }

                    function set(key, value) {
                        root._edit.rcControl = rc
                        root._edit.rcControl[key] = value
                        edits++
                    }

                    function number(text, fallback) {
                        const value = parseFloat(String(text).replace(",", "."))
                        return isNaN(value) ? fallback : value
                    }

                    function integer(text, fallback) {
                        const value = parseInt(text)
                        return isNaN(value) ? fallback : value
                    }

                    // Throttle, steering and arm replace the rest value of their channel
                    function sticksChannel(channel) {
                        edits
                        return channel === rc.throttleChannel || channel === rc.steerChannel ||
                               (channel === rc.armChannel && rc.armAxis >= 0)
                    }

                    QGCComboBox {
                        Layout.fillWidth:   true
                        model:              [ qsTr("MAVLink (joystick)"), qsTr("UDP RC (TX12 Ethernet module)") ]
                        currentIndex:       rcGroup.udp ? 1 : 0
                        onActivated: (typeIndex) => {
                            root._edit.rcControl = rcGroup.rc
                            root._edit.rcControl.type = typeIndex === 1 ? "udp" : "mavlink"
                            root._refresh()
                        }
                    }

                    QGCCheckBox {
                        visible:    !rcGroup.udp
                        text:       qsTr("Local HotRC remote (SBUS into the flight controller)")
                        checked:    rcGroup.rc.localRc === true
                        onClicked:  rcGroup.set("localRc", checked)
                    }

                    QGCLabel {
                        Layout.fillWidth:   true
                        wrapMode:           Text.WordWrap
                        visible:            !rcGroup.udp && rcGroup.rc.localRc === true
                        text:               qsTr("The top bar gets a TX12 / HotRC switch. HotRC: the TX12 sticks are no longer sent and the flight controller is told to take its SBUS input again. Back to TX12: it takes over once its steering and throttle are centred.")
                    }

                    GridLayout {
                        columns:        4
                        columnSpacing:  ScreenTools.defaultFontPixelWidth * 2
                        rowSpacing:     ScreenTools.defaultFontPixelHeight * 0.3
                        visible:        rcGroup.udp

                        QGCLabel { text: qsTr("Vehicle address") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 18
                            text:                   rcGroup.rc.host || ""
                            placeholderText:        qsTr("IP of the link")
                            onTextEdited:           rcGroup.set("host", text.trim())
                        }
                        QGCLabel { text: qsTr("Port") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            text:                   String(rcGroup.rc.port)
                            validator:              IntValidator { bottom: 1; top: 65535 }
                            onTextEdited:           rcGroup.set("port", rcGroup.integer(text, 14300))
                        }

                        QGCLabel { text: qsTr("Rate, Hz") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            text:                   String(rcGroup.rc.rateHz)
                            validator:              IntValidator { bottom: 50; top: 500 }
                            onTextEdited:           rcGroup.set("rateHz", rcGroup.integer(text, 100))
                        }
                        QGCLabel { text: qsTr("Source port") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 10
                            text:                   String(rcGroup.rc.sourcePort)
                            placeholderText:        qsTr("any")
                            validator:              IntValidator { bottom: 0; top: 65535 }
                            onTextEdited:           rcGroup.set("sourcePort", rcGroup.integer(text, 0))
                        }
                    }

                    QGCLabel {
                        Layout.fillWidth:   true
                        wrapMode:           Text.WordWrap
                        visible:            rcGroup.udp
                        text:               qsTr("Channel values at rest (172–1811). Throttle, steering and arm take the place of theirs.")
                    }

                    GridLayout {
                        columns:        8
                        columnSpacing:  ScreenTools.defaultFontPixelWidth
                        rowSpacing:     ScreenTools.defaultFontPixelHeight * 0.3
                        visible:        rcGroup.udp

                        Repeater {
                            model: 16

                            delegate: RowLayout {
                                required property int index
                                Layout.columnSpan:  2
                                spacing:            ScreenTools.defaultFontPixelWidth * 0.5

                                QGCLabel {
                                    Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 4
                                    horizontalAlignment:    Text.AlignRight
                                    text:                   qsTr("ch%1").arg(index + 1)
                                }
                                QGCTextField {
                                    Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                                    enabled:                !rcGroup.sticksChannel(index + 1)
                                    text:                   String(rcGroup.rc.rest[index] !== undefined ? rcGroup.rc.rest[index] : 992)
                                    validator:              IntValidator { bottom: 0; top: 2000 }
                                    onTextEdited: {
                                        root._edit.rcControl = rcGroup.rc
                                        root._edit.rcControl.rest[index] = rcGroup.integer(text, 992)
                                        rcGroup.edits++
                                    }
                                }
                            }
                        }
                    }

                    GridLayout {
                        columns:        5
                        columnSpacing:  ScreenTools.defaultFontPixelWidth * 2
                        rowSpacing:     ScreenTools.defaultFontPixelHeight * 0.3
                        visible:        rcGroup.udp

                        QGCLabel { text: "" }
                        QGCLabel { text: qsTr("Channel");     font.weight: Font.DemiBold }
                        QGCLabel { text: qsTr("Axis");        font.weight: Font.DemiBold }
                        QGCLabel { text: qsTr("Limit, %");    font.weight: Font.DemiBold }
                        QGCLabel { text: "" }

                        QGCLabel { text: qsTr("Throttle") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.throttleChannel)
                            validator:              IntValidator { bottom: 1; top: 16 }
                            onTextEdited:           rcGroup.set("throttleChannel", rcGroup.integer(text, 1))
                        }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.throttleAxis)
                            validator:              IntValidator { bottom: 0; top: 31 }
                            onTextEdited:           rcGroup.set("throttleAxis", rcGroup.integer(text, 0))
                        }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.throttleLimitPct)
                            validator:              IntValidator { bottom: 0; top: 100 }
                            onTextEdited:           rcGroup.set("throttleLimitPct", rcGroup.integer(text, 30))
                        }
                        QGCCheckBox {
                            text:       qsTr("Invert")
                            checked:    rcGroup.rc.invertThrottle === true
                            onClicked:  rcGroup.set("invertThrottle", checked)
                        }

                        QGCLabel { text: qsTr("Steering") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.steerChannel)
                            validator:              IntValidator { bottom: 1; top: 16 }
                            onTextEdited:           rcGroup.set("steerChannel", rcGroup.integer(text, 2))
                        }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.steerAxis)
                            validator:              IntValidator { bottom: 0; top: 31 }
                            onTextEdited:           rcGroup.set("steerAxis", rcGroup.integer(text, 1))
                        }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.steerLimitPct)
                            validator:              IntValidator { bottom: 0; top: 100 }
                            onTextEdited:           rcGroup.set("steerLimitPct", rcGroup.integer(text, 50))
                        }
                        QGCCheckBox {
                            text:       qsTr("Invert")
                            checked:    rcGroup.rc.invertSteer === true
                            onClicked:  rcGroup.set("invertSteer", checked)
                        }
                    }

                    GridLayout {
                        columns:        4
                        columnSpacing:  ScreenTools.defaultFontPixelWidth * 2
                        rowSpacing:     ScreenTools.defaultFontPixelHeight * 0.3
                        visible:        rcGroup.udp

                        QGCLabel { text: qsTr("Dead zone") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.deadzone)
                            validator:              RegularExpressionValidator { regularExpression: /^0?([.,]\d{0,3})?$/ }
                            onTextEdited:           rcGroup.set("deadzone", rcGroup.number(text, 0.08))
                        }
                        // Full strokes per second; a release towards the centre is at once
                        QGCLabel { text: qsTr("Slew, strokes/s") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.slew)
                            validator:              RegularExpressionValidator { regularExpression: /^\d{0,2}([.,]\d{0,2})?$/ }
                            onTextEdited:           rcGroup.set("slew", rcGroup.number(text, 4))
                        }

                        // A switch on a joystick axis: above the threshold is arm. -1: no switch, always disarm.
                        QGCLabel { text: qsTr("Arm switch axis") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.armAxis)
                            validator:              IntValidator { bottom: -1; top: 31 }
                            onTextEdited:           rcGroup.set("armAxis", rcGroup.integer(text, 6))
                        }
                        QGCLabel { text: qsTr("Arm above") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.armThreshold)
                            validator:              RegularExpressionValidator { regularExpression: /^-?0?([.,]\d{0,2})?$/ }
                            onTextEdited:           rcGroup.set("armThreshold", rcGroup.number(text, 0.5))
                        }

                        QGCLabel { text: qsTr("Arm channel") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.armChannel)
                            validator:              IntValidator { bottom: 1; top: 16 }
                            onTextEdited:           rcGroup.set("armChannel", rcGroup.integer(text, 8))
                        }
                        QGCLabel { text: "" }
                        QGCLabel { text: "" }

                        QGCLabel { text: qsTr("Arm value") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.armValue)
                            validator:              IntValidator { bottom: 0; top: 2000 }
                            onTextEdited:           rcGroup.set("armValue", rcGroup.integer(text, 992))
                        }
                        QGCLabel { text: qsTr("Disarm value") }
                        QGCTextField {
                            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 8
                            text:                   String(rcGroup.rc.disarmValue)
                            validator:              IntValidator { bottom: 0; top: 2000 }
                            onTextEdited:           rcGroup.set("disarmValue", rcGroup.integer(text, 173))
                        }
                    }

                    QGCLabel {
                        Layout.fillWidth:   true
                        wrapMode:           Text.WordWrap
                        visible:            rcGroup.udp
                        text:               qsTr("Arm and disarm values are at most 1500: 1811 on the arm channel is arm + Auto and is never sent.")
                    }

                    QGCLabel {
                        Layout.fillWidth:   true
                        wrapMode:           Text.WordWrap
                        color:              qgcPal.colorOrange
                        text:               rcGroup.problem
                        visible:            rcGroup.problem !== ""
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
                text:               root._errorText
                visible:            root._errorText !== ""
            }

            RowLayout {
                Layout.fillWidth:   true

                QGCButton {
                    text:               qsTr("Delete model")
                    enabled:            root._originalName !== ""
                    textColor:          qgcPal.warningText
                    onClicked: confirmFactory.open({
                        title:      qsTr("Delete Model"),
                        message:    qsTr("Delete the vehicle model \"%1\"? Links that use it are left without a model.").arg(root._originalName),
                        action:     function () { root._delete() }
                    })
                }
                Item { Layout.fillWidth: true }
                QGCButton {
                    text:               qsTr("Cancel")
                    onClicked:          root._selectModel(root._originalName)
                }
                QGCButton {
                    text:               qsTr("Save")
                    primary:            true
                    fontWeight:         Font.ExtraBold
                    onClicked:          root._save()
                }
            }
        }
    }

    // "Saved" after a save, over the page's bottom
    NxSavedToast { id: savedToast }
}
