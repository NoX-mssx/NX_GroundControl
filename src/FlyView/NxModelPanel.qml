import QtCore
import QtQuick
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

/// NX: the vehicle model's panel on the main screen, with the rows set in the model: a timer counting down, a
/// stopwatch or a text. A row bound to a model button starts when the button is switched on and stops when it is
/// switched off (a timer goes back to its time, a stopwatch keeps showing how long it ran until the next start);
/// a row without a button has its own start/stop. A timer at zero blinks red; a text row lights up while its
/// button is on. The model's frame animations (NxFrameEffect) play around the panel while their button is on, the
/// one switched on last when several are. Like the camera windows it is dragged by its title while unlocked;
/// place, lock and collapse are remembered.
Rectangle {
    id: root

    property color glassColor:  Qt.rgba(14 / 255, 18 / 255, 22 / 255, 0.72)
    property color glassBorder: Qt.rgba(1, 1, 1, 0.12)
    /// Where it stands until it is dragged somewhere
    property real  defaultX:    0
    property real  defaultY:    0

    readonly property var  _model:      VehicleModelManager.activeModel
    readonly property var  _rows:       (_model.panel && _model.panel.rows) ? _model.panel.rows : []
    /// [{ kind: "glowWhite" | "glowRed" | "fire", button }]
    readonly property var  _effects:    (_model.panel && _model.panel.effects) ? _model.panel.effects : []
    readonly property var  _buttons:    _model.buttons || []
    readonly property real _titleHeight: ScreenTools.defaultFontPixelHeight * 1.6
    readonly property real _rowHeight:  ScreenTools.defaultFontPixelHeight * 1.8
    readonly property real _padding:    ScreenTools.defaultFontPixelWidth * 0.8

    /// Per row: { running, startMs, shownMs }. shownMs: what a stopped stopwatch keeps showing.
    property var  _states:  []
    property real _now:     Date.now()
    property bool _blinkOn: false
    /// Per frame animation: when its button was switched on, 0 while it is off
    property var    _effectSince:   []
    /// The frame animation playing, "" for none
    property string _effectKind:    ""

    width:          ScreenTools.defaultFontPixelWidth * 30
    height:         panelState.collapsed ? _titleHeight : _titleHeight + rowsColumn.height + _padding
    radius:         ScreenTools.defaultFontPixelHeight * 0.6
    color:          glassColor
    border.color:   glassBorder
    visible:        (_rows.length > 0 || _effects.length > 0) && QGroundControl.settingsManager.videoSettings.showModelPanel.rawValue

    QGCPalette { id: qgcPal; colorGroupEnabled: true }

    Settings {
        id:         panelState
        category:   "NxModelPanel"

        property bool placed:       false
        property real x:            0
        property real y:            0
        property bool locked:       true
        property bool collapsed:    false
    }

    function _buttonOn(index) {
        if (index < 0 || index >= _buttons.length) {
            return false
        }
        if (_buttons[index].mode === "steps" || _buttons[index].mode === "rcSpeed") {
            // A several-value button counts as on away from its first value
            return (VehicleModelManager.buttonSteps[index] ?? -1) > 0
        }
        return VehicleModelManager.buttonStates[index] === true
    }

    function _bound(row) {
        return row.type !== "text" && (row.button ?? -1) >= 0
    }

    function _state(index) {
        return _states[index] || { running: false, startMs: 0, shownMs: 0 }
    }

    function _setRunning(states, index, running) {
        const row = _rows[index]
        const state = states[index] || { running: false, startMs: 0, shownMs: 0 }
        if (state.running === running) {
            return false
        }
        _now = Date.now()
        states[index] = running ? { running: true, startMs: _now, shownMs: 0 }
                                : { running: false, startMs: 0, shownMs: row.type === "stopwatch" ? _now - state.startMs : 0 }
        return true
    }

    /// Rows with a button follow it, and so do the frame animations
    function _sync() {
        const states = _states.slice()
        let changed = false
        for (let i = 0; i < _rows.length; i++) {
            if (_bound(_rows[i])) {
                changed = _setRunning(states, i, _buttonOn(_rows[i].button)) || changed
            }
        }
        if (changed) {
            _states = states
        }

        const since = []
        let latest = -1
        for (let i = 0; i < _effects.length; i++) {
            const on = (_effects[i].button ?? -1) >= 0 && _buttonOn(_effects[i].button)
            since.push(on ? (_effectSince[i] || Date.now()) : 0)
            if (on && (latest < 0 || since[i] >= since[latest])) {
                latest = i
            }
        }
        _effectSince = since
        _effectKind = latest >= 0 ? (_effects[latest].kind || "") : ""
    }

    /// Start/stop of a row without a button
    function _toggle(index) {
        const states = _states.slice()
        if (_setRunning(states, index, !_state(index).running)) {
            _states = states
        }
    }

    function _format(seconds) {
        const total = Math.max(0, Math.floor(seconds))
        const hours = Math.floor(total / 3600)
        const minutes = Math.floor((total % 3600) / 60)
        const rest = String(total % 60).padStart(2, "0")
        return hours > 0 ? hours + ":" + String(minutes).padStart(2, "0") + ":" + rest : minutes + ":" + rest
    }

    function _keepInside() {
        if (!parent || parent.width <= 0 || parent.height <= 0) {
            return
        }
        x = Math.max(0, Math.min(x, parent.width - width))
        y = Math.max(0, Math.min(y, parent.height - _titleHeight))
    }

    Connections {
        target: VehicleModelManager
        function onButtonStatesChanged() { root._sync() }
        // Another model, or the same one edited: everything starts again from the buttons
        function onActiveModelChanged() {
            root._states = []
            root._effectSince = []
            root._sync()
        }
    }

    Component.onCompleted: {
        if (panelState.placed) {
            x = panelState.x
            y = panelState.y
        } else {
            x = defaultX
            y = defaultY
        }
        _sync()
    }
    onDefaultXChanged: if (!panelState.placed) x = defaultX
    onDefaultYChanged: if (!panelState.placed) y = defaultY
    onVisibleChanged: if (visible) _keepInside()

    // A smaller window keeps the panel on the screen
    Connections {
        target: root.parent
        function onWidthChanged() { root._keepInside() }
        function onHeightChanged() { root._keepInside() }
    }

    // The clock runs only while something counts
    Timer {
        interval:       200
        repeat:         true
        running:        root.visible && root._states.some(function(state) { return state && state.running })
        onTriggered:    root._now = Date.now()
    }

    Timer {
        interval:       500
        repeat:         true
        running:        root.visible && !panelState.collapsed && root._states.some(function(state, index) {
                            const row = root._rows[index]
                            return state && state.running && row && row.type === "timer" && (root._now - state.startMs) >= (row.seconds || 0) * 1000
                        })
        onTriggered:    root._blinkOn = !root._blinkOn
        onRunningChanged: root._blinkOn = running
    }

    // Around the frame, under the panel's content
    NxFrameEffect {
        z:      -1
        kind:   root._effectKind
        radius: root.radius
    }

    // Lock and collapse appear while the pointer is over the panel
    HoverHandler { id: panelHover }

    // Title: lock, collapse, the model's name. Dragging it moves an unlocked panel.
    Item {
        id:     titleBar
        width:  parent.width
        height: root._titleHeight

        MouseArea {
            anchors.fill:   parent
            enabled:        !panelState.locked
            cursorShape:    panelState.locked ? Qt.ArrowCursor : Qt.SizeAllCursor
            drag.target:    root
            drag.axis:      Drag.XAndYAxis
            drag.minimumX:  0
            drag.minimumY:  0
            drag.maximumX:  root.parent ? Math.max(0, root.parent.width - root.width) : 0
            drag.maximumY:  root.parent ? Math.max(0, root.parent.height - root._titleHeight) : 0
            onReleased: {
                panelState.placed = true
                panelState.x = root.x
                panelState.y = root.y
            }
        }

        RowLayout {
            anchors.fill:           parent
            anchors.leftMargin:     root._padding
            anchors.rightMargin:    root._padding
            spacing:                ScreenTools.defaultFontPixelWidth * 0.8

            QGCColoredImage {
                Layout.preferredHeight: root._titleHeight * 0.55
                Layout.preferredWidth:  Layout.preferredHeight
                sourceSize.height:      Layout.preferredHeight
                visible:                panelHover.hovered || !panelState.locked
                source:                 panelState.locked ? "/InstrumentValueIcons/lock-closed.svg" : "/InstrumentValueIcons/lock-open.svg"
                color:                  panelState.locked ? qgcPal.text : qgcPal.colorOrange
                fillMode:               Image.PreserveAspectFit

                MouseArea {
                    anchors.fill:       parent
                    anchors.margins:    -ScreenTools.defaultFontPixelHeight * 0.3
                    onClicked:          panelState.locked = !panelState.locked
                }
            }

            QGCColoredImage {
                Layout.preferredHeight: root._titleHeight * 0.55
                Layout.preferredWidth:  Layout.preferredHeight
                sourceSize.height:      Layout.preferredHeight
                visible:                panelHover.hovered || panelState.collapsed
                source:                 panelState.collapsed ? "/InstrumentValueIcons/view-show.svg" : "/InstrumentValueIcons/view-hide.svg"
                color:                  qgcPal.text
                fillMode:               Image.PreserveAspectFit

                MouseArea {
                    anchors.fill:       parent
                    anchors.margins:    -ScreenTools.defaultFontPixelHeight * 0.3
                    onClicked:          panelState.collapsed = !panelState.collapsed
                }
            }

            QGCLabel {
                Layout.fillWidth:   true
                text:               root._model.name ?? ""
                color:              qgcPal.colorGrey
                font.pointSize:     ScreenTools.smallFontPointSize
                elide:              Text.ElideRight
            }
        }
    }

    Column {
        id:         rowsColumn
        x:          root._padding
        y:          root._titleHeight
        width:      root.width - (root._padding * 2)
        spacing:    ScreenTools.defaultFontPixelHeight * 0.15
        visible:    !panelState.collapsed

        Repeater {
            model: root._rows

            Rectangle {
                id:         panelRow
                width:      rowsColumn.width
                height:     root._rowHeight
                radius:     ScreenTools.defaultFontPixelHeight * 0.4
                color:      _expired ? (root._blinkOn ? qgcPal.colorRed : Qt.rgba(1, 0.2, 0.2, 0.18))
                                     : (_lit ? Qt.rgba(219 / 255, 101 / 255, 54 / 255, 0.35) : Qt.rgba(1, 1, 1, 0.05))

                required property var modelData
                required property int index

                readonly property var  _state:      root._state(index)
                readonly property real _elapsedMs:  _state.running ? Math.max(0, root._now - _state.startMs) : _state.shownMs
                readonly property real _timerMs:    (modelData.seconds || 0) * 1000
                readonly property bool _expired:    modelData.type === "timer" && _state.running && _elapsedMs >= _timerMs
                readonly property bool _lit:        modelData.type === "text" && (modelData.button ?? -1) >= 0 && root._buttonOn(modelData.button)

                RowLayout {
                    anchors.fill:           parent
                    anchors.leftMargin:     root._padding
                    anchors.rightMargin:    root._padding * 0.5
                    spacing:                ScreenTools.defaultFontPixelWidth

                    QGCLabel {
                        Layout.fillWidth:   true
                        text:               panelRow.modelData.title || ""
                        elide:              Text.ElideRight
                    }

                    QGCLabel {
                        text: {
                            if (panelRow.modelData.type === "text") {
                                return panelRow.modelData.text || ""
                            }
                            if (panelRow.modelData.type === "timer") {
                                return root._format(Math.ceil(Math.max(0, panelRow._timerMs - panelRow._elapsedMs) / 1000))
                            }
                            return root._format(panelRow._elapsedMs / 1000)
                        }
                        font.family:        panelRow.modelData.type === "text" ? ScreenTools.normalFontFamily : ScreenTools.fixedFontFamily
                        font.weight:        Font.Bold
                        font.pointSize:     ScreenTools.mediumFontPointSize
                        color:              panelRow._state.running || panelRow._lit ? "white" : qgcPal.text
                    }

                    // Start/stop of a row no button drives
                    Rectangle {
                        Layout.preferredWidth:  root._rowHeight * 0.8
                        Layout.preferredHeight: Layout.preferredWidth
                        radius:                 width / 2
                        visible:                panelRow.modelData.type !== "text" && !root._bound(panelRow.modelData)
                        color:                  startStopMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.18) : Qt.rgba(1, 1, 1, 0.08)

                        QGCColoredImage {
                            anchors.centerIn:   parent
                            width:              parent.width * 0.5
                            height:             width
                            sourceSize.height:  height
                            source:             "/InstrumentValueIcons/play.svg"
                            color:              qgcPal.text
                            visible:            !panelRow._state.running
                        }
                        Rectangle {
                            anchors.centerIn:   parent
                            width:              parent.width * 0.36
                            height:             width
                            color:              qgcPal.text
                            visible:            panelRow._state.running
                        }

                        MouseArea {
                            id:             startStopMouse
                            anchors.fill:   parent
                            hoverEnabled:   true
                            onClicked:      root._toggle(panelRow.index)
                        }
                    }
                }
            }
        }
    }
}
