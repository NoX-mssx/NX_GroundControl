import QtQuick
import QtQuick.Controls

import QGroundControl
import QGroundControl.FlyView
import QGroundControl.FlightMap
import QGroundControl.Controls

Item {
    id:     root
    clip:   true

    property bool useSmallFont: true

    property double _ar:                (cameraLoader.visible && cameraLoader.status === Loader.Ready)
                                            ? cameraLoader.item.implicitWidth / cameraLoader.item.implicitHeight
                                            : QGroundControl.videoManager.aspectRatio
    property bool   _showGrid:          QGroundControl.settingsManager.videoSettings.gridLines.rawValue
    property var    _dynamicCameras:    globals.activeVehicle ? globals.activeVehicle.cameraManager : null
    property bool   _connected:         globals.activeVehicle ? !globals.activeVehicle.communicationLost : false
    property int    _curCameraIndex:    _dynamicCameras ? _dynamicCameras.currentCamera : 0
    property bool   _isCamera:          _dynamicCameras ? _dynamicCameras.cameras.count > 0 : false
    property var    _camera:            _isCamera ? _dynamicCameras.cameras.get(_curCameraIndex) : null
    property bool   _hasZoom:           _camera && _camera.hasZoom
    property int    _fitMode:           QGroundControl.settingsManager.videoSettings.videoFit.rawValue
    // While the stream is switched (HD/SD, another camera) the last picture stays on the screen
    // instead of the "waiting" background; the label below says that the new stream is starting.
    property bool   _switching:         VehicleModelManager.switchingStream
    // Once the main camera has shown a picture, losing its stream (the connection to the vehicle dropped) keeps the
    // last frame on the screen with a "no connection" notice instead of the waiting background. Another vehicle, or
    // a main camera that has not played yet, starts from the background again.
    property bool   _hadPicture:        false
    property bool   _lostPicture:       _hadPicture && !QGroundControl.videoManager.decoding && !_switching
    property bool   _showStreamLoader:  QGroundControl.videoManager.decoding || _switching || _lostPicture
    property bool   _showUvcLoader:     QGroundControl.videoManager.isUvc
    // Picture format: the stream's own shape, the whole window, or a fixed ratio the picture is stretched to and
    // fitted into the window whole (video settings, and the gear menu on this screen)
    property int    _pictureFormat:     QGroundControl.settingsManager.videoSettings.pictureFormat.rawValue
    property bool   _stretchToWindow:   _pictureFormat === 1
    readonly property var _formatRatios: [0, 0, 16 / 9, 16 / 10, 4 / 3, 5 / 4, 1]
    property double _forcedAr:          (_pictureFormat >= 0 && _pictureFormat < _formatRatios.length)
                                            ? _formatRatios[_pictureFormat] : 0

    property bool   _isMode_FIT_WIDTH:  _fitMode === 0
    property bool   _isMode_FIT_HEIGHT: _fitMode === 1
    property bool   _isMode_FILL:       _fitMode === 2
    property bool   _isMode_NO_CROP:    _fitMode === 3

    // NX: digital zoom. The picture is scaled around the point of it that is in the middle of the view (0..1), which
    // stays where the picture covers the view, or is its middle in a direction where it does not.
    readonly property real _zoom:       VehicleModelManager.pictureZoom
    readonly property bool zoomed:      _zoom > 1
    property real   _centreX:           0.5
    property real   _centreY:           0.5
    readonly property real _pictureX:   Math.round(width / 2 - _keptCentre(_centreX, width, videoContentArea.width) * videoContentArea.width * _zoom)
    readonly property real _pictureY:   Math.round(height / 2 - _keptCentre(_centreY, height, videoContentArea.height) * videoContentArea.height * _zoom)

    on_ZoomChanged: _lookAt(_centreX, _centreY)

    function _keptCentre(centre, view, picture) {
        const half = (zoomed && picture > 0) ? view / (2 * picture * _zoom) : 0.5
        return half >= 0.5 ? 0.5 : Math.max(half, Math.min(1 - half, centre))
    }

    function _lookAt(centreX, centreY) {
        _centreX = _keptCentre(centreX, width, videoContentArea.width)
        _centreY = _keptCentre(centreY, height, videoContentArea.height)
    }

    /// Zooms by a factor; what is under the point stays under it
    function zoomAt(factor, pointX, pointY) {
        const partX = (pointX - _pictureX) / (videoContentArea.width * _zoom)
        const partY = (pointY - _pictureY) / (videoContentArea.height * _zoom)
        VehicleModelManager.pictureZoom = _zoom * factor
        _lookAt(partX + (width / 2 - pointX) / (videoContentArea.width * _zoom),
                partY + (height / 2 - pointY) / (videoContentArea.height * _zoom))
    }

    /// Moves the zoomed picture along with the mouse
    function pan(deltaX, deltaY) {
        _lookAt(_centreX - deltaX / (videoContentArea.width * _zoom), _centreY - deltaY / (videoContentArea.height * _zoom))
    }

    /// Where a point of the view would be without the zoom
    function unzoomed(pointX, pointY) {
        return Qt.point(videoContentArea.x + (pointX - _pictureX) / _zoom, videoContentArea.y + (pointY - _pictureY) / _zoom)
    }

    // NX: each camera keeps playing on its own receiver while it is shown, large or small. The main view shows
    // the picture of the receiver playing the main camera, moved here from its small window, so a click on a small
    // window swaps the pictures at once instead of restarting the streams.
    readonly property string _mainStream: VehicleModelManager.mainStream

    function _claimMainPicture() {
        const item = QGroundControl.videoManager.videoItem(_mainStream)
        if (!item || item.parent === videoStreamLoader) {
            return
        }
        item.parent = videoStreamLoader
        item.stretchToContainer = true
    }

    // Later, once every binding has the new streams: the small windows move pictures too
    on_MainStreamChanged: {
        // The video manager already reports whether the new main camera is playing
        _hadPicture = QGroundControl.videoManager.decoding
        claimMainTimer.restart()
    }

    Component.onCompleted: _hadPicture = QGroundControl.videoManager.decoding

    Connections {
        target: VehicleModelManager
        function onCameraStreamsChanged() { claimMainTimer.restart() }
        // Another vehicle (or none): its picture has not come yet, the previous vehicle's frame is not kept
        function onActiveModelChanged() { root._hadPicture = false }
    }

    Connections {
        target: QGroundControl.videoManager
        function onDecodingChanged() {
            if (QGroundControl.videoManager.decoding) {
                root._hadPicture = true
            }
        }
    }

    Timer {
        id:             claimMainTimer
        interval:       0
        onTriggered:    root._claimMainPicture()
    }

    function getWidth() {
        return videoBackground.getWidth()
    }
    function getHeight() {
        return videoBackground.getHeight()
    }

    property double _thermalHeightFactor: 0.85 //-- TODO

        Image {
            id:             noVideo
            anchors.fill:   parent
            source:         "/res/NoVideoBackground.jpg"
            fillMode:       Image.PreserveAspectCrop
            visible:        !_showStreamLoader && !_showUvcLoader

            Rectangle {
                anchors.centerIn:   parent
                width:              noVideoLabel.contentWidth + ScreenTools.defaultFontPixelHeight
                height:             noVideoLabel.contentHeight + ScreenTools.defaultFontPixelHeight
                radius:             ScreenTools.defaultFontPixelWidth / 2
                color:              "black"
                opacity:            0.5
            }

            QGCLabel {
                id:                 noVideoLabel
                text:               QGroundControl.settingsManager.videoSettings.streamEnabled.rawValue ? qsTr("WAITING FOR VIDEO") : qsTr("VIDEO DISABLED")
                font.bold:          true
                color:              "white"
                font.pointSize:     useSmallFont ? ScreenTools.smallFontPointSize : ScreenTools.largeFontPointSize
                anchors.centerIn:   parent
            }
        }

    Rectangle {
        id:             videoBackground
        anchors.fill:   parent
        color:          "black"
        visible:        _showStreamLoader || _showUvcLoader
        function getWidth() {
            if(_stretchToWindow){
                return root.width
            }
            if(_forcedAr > 0){
                return (root.width / root.height > _forcedAr) ? root.height * _forcedAr : root.width
            }
            if(_ar != 0.0){
                if(_isMode_FIT_HEIGHT
                        || (_isMode_FILL && (root.width/root.height < _ar))
                        || (_isMode_NO_CROP && (root.width/root.height > _ar))){
                    // This return value has different implications depending on the mode
                    // For FIT_HEIGHT and FILL
                    //    makes so the video width will be larger than (or equal to) the screen width
                    // For NO_CROP Mode
                    //    makes so the video width will be smaller than (or equal to) the screen width
                    return root.height * _ar
                }
            }
            return root.width
        }
        function getHeight() {
            if(_stretchToWindow){
                return root.height
            }
            if(_forcedAr > 0){
                return (root.width / root.height < _forcedAr) ? root.width / _forcedAr : root.height
            }
            if(_ar != 0.0){
                if(_isMode_FIT_WIDTH
                        || (_isMode_FILL && (root.width/root.height > _ar))
                        || (_isMode_NO_CROP && (root.width/root.height < _ar))){
                    // This return value has different implications depending on the mode
                    // For FIT_WIDTH and FILL
                    //    makes so the video height will be larger than (or equal to) the screen height
                    // For NO_CROP Mode
                    //    makes so the video height will be smaller than (or equal to) the screen height
                    return root.width * (1 / _ar)
                }
            }
            return root.height
        }
        // NX: a plain item rather than a Loader, so the picture in it can be swapped (see _claimMainPicture)
        Item {
            id:                 videoStreamLoader
            x:                  root._pictureX
            y:                  root._pictureY
            width:              videoContentArea.width
            height:             videoContentArea.height
            transformOrigin:    Item.TopLeft
            scale:              root._zoom
            visible:            _showStreamLoader

            property bool videoDisabled: QGroundControl.settingsManager.videoSettings.videoSource.rawValue === QGroundControl.settingsManager.videoSettings.disabledVideoSource

            FlightDisplayViewVideoOutput {
                anchors.fill:       parent
                stretchToContainer: true
            }
        }
        //-- UVC Video (USB Camera or Video Device)
        Loader {
            id:             cameraLoader
            x:              root._pictureX
            y:              root._pictureY
            width:          videoContentArea.width
            height:         videoContentArea.height
            transformOrigin: Item.TopLeft
            scale:          root._zoom
            visible:        _showUvcLoader
            source:         _showUvcLoader ? "qrc:/qml/QGroundControl/FlyView/FlightDisplayViewUVC.qml" : "qrc:/qml/QGroundControl/FlyView/FlightDisplayViewDummy.qml"
        }

        Item {
            id:                 videoContentArea
            height:             parent.getHeight()
            width:              parent.getWidth()
            anchors.centerIn:   parent
            visible:           _showStreamLoader || _showUvcLoader

            // grid lines
            Item {
                anchors.fill:   parent
                visible:        _showGrid && !QGroundControl.videoManager.fullScreen

                Rectangle {
                    color:  Qt.rgba(1,1,1,0.5)
                    height: parent.height
                    width:  1
                    x:      parent.width * 0.33
                }
                Rectangle {
                    color:  Qt.rgba(1,1,1,0.5)
                    height: parent.height
                    width:  1
                    x:      parent.width * 0.66
                }
                Rectangle {
                    color:  Qt.rgba(1,1,1,0.5)
                    width:  parent.width
                    height: 1
                    y:      parent.height * 0.33
                }
                Rectangle {
                    color:  Qt.rgba(1,1,1,0.5)
                    width:  parent.width
                    height: 1
                    y:      parent.height * 0.66
                }
            }
        }

        Rectangle {
            anchors.horizontalCenter:   parent.horizontalCenter
            anchors.bottom:             parent.bottom
            anchors.bottomMargin:       ScreenTools.defaultFontPixelHeight * 4
            width:                      switchingLabel.implicitWidth + ScreenTools.defaultFontPixelWidth * 3
            height:                     switchingLabel.implicitHeight + ScreenTools.defaultFontPixelHeight * 0.6
            radius:                     height / 2
            color:                      Qt.rgba(0, 0, 0, 0.6)
            visible:                    _switching && !QGroundControl.videoManager.decoding

            QGCLabel {
                id:                 switchingLabel
                anchors.centerIn:   parent
                text:               VehicleModelManager.secondaryStream ? qsTr("Starting SD…") : qsTr("Starting HD…")
                color:              "white"
            }
        }

        // Over the last frame while the stream is lost; orange of the NX logo
        Rectangle {
            anchors.centerIn:   parent
            width:              lostLabel.implicitWidth + ScreenTools.defaultFontPixelWidth * 6
            height:             lostLabel.implicitHeight + ScreenTools.defaultFontPixelHeight * 1.6
            radius:             ScreenTools.defaultFontPixelWidth
            color:              Qt.rgba(0.16, 0.16, 0.16, 0.7)
            visible:            _lostPicture

            QGCLabel {
                id:                 lostLabel
                anchors.centerIn:   parent
                text:               qsTr("No connection")
                color:              "#EC8734"
                font.bold:          true
                font.pointSize:     useSmallFont ? ScreenTools.defaultFontPointSize : ScreenTools.largeFontPointSize * 1.5
            }
        }

        //-- Thermal Image
        Item {
            id:                 thermalItem
            width:              height * QGroundControl.videoManager.thermalAspectRatio
            height:             _camera ? (_camera.thermalMode === MavlinkCameraControlInterface.THERMAL_FULL ? parent.height : (_camera.thermalMode === MavlinkCameraControlInterface.THERMAL_PIP ? ScreenTools.defaultFontPixelHeight * 12 : parent.height * _thermalHeightFactor)) : 0
            anchors.centerIn:   parent
            visible:            QGroundControl.videoManager.hasThermal && _camera && _camera.thermalMode !== MavlinkCameraControlInterface.THERMAL_OFF
            function pipOrNot() {
                if(_camera) {
                    if(_camera.thermalMode === MavlinkCameraControlInterface.THERMAL_PIP) {
                        anchors.centerIn    = undefined
                        anchors.top         = parent.top
                        anchors.topMargin   = mainWindow.header.height + (ScreenTools.defaultFontPixelHeight * 0.5)
                        anchors.left        = parent.left
                        anchors.leftMargin  = ScreenTools.defaultFontPixelWidth * 12
                    } else {
                        anchors.top         = undefined
                        anchors.topMargin   = undefined
                        anchors.left        = undefined
                        anchors.leftMargin  = undefined
                        anchors.centerIn    = parent
                    }
                }
            }
            Connections {
                target:                 _camera
                function onThermalModeChanged() { thermalItem.pipOrNot() }
            }
            onVisibleChanged: {
                thermalItem.pipOrNot()
            }
            Loader {
                id:             thermalVideo
                anchors.fill:   parent
                opacity:        _camera ? (_camera.thermalMode === MavlinkCameraControlInterface.THERMAL_BLEND ? _camera.thermalOpacity / 100 : 1.0) : 0
                sourceComponent: thermalOutputComponent
                onLoaded: { if (item) item.objectName = "thermalVideo" }

                Component {
                    id: thermalOutputComponent
                    FlightDisplayViewVideoOutput {}
                }
            }
        }
        //-- Zoom
        PinchArea {
            id:             pinchZoom
            enabled:        _hasZoom
            anchors.fill:   parent
            onPinchStarted: pinchZoom.zoom = 0
            onPinchUpdated: {
                if(_hasZoom) {
                    var z = 0
                    if(pinch.scale < 1) {
                        z = Math.round(pinch.scale * -10)
                    } else {
                        z = Math.round(pinch.scale)
                    }
                    if(pinchZoom.zoom != z) {
                        _camera.stepZoom(z)
                    }
                }
            }
            property int zoom: 0
        }
    }
}
