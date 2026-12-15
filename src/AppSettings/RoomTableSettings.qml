import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

/// Table of the current room's vehicles, kept on the room server: date, drone name, number and callsign, Starlink
/// number and activation date, notes, and a tag (garage, working, broken, written off). The admin may always edit it and opens
/// it to operators in Access, for viewing or for editing. A cell is saved a second after typing stops, on Enter and
/// when it loses focus. Columns are resized by dragging the edge of their title; a double click gives the usual width.
/// Rows go by date, newest first. The filter shows one tag at a time; with none picked, the rows without a tag, where
/// new rows go.
/// The drone and Starlink numbers have a copy button. Notes have a button that opens them in a small editor window,
/// where Enter starts a new line and what is typed is saved by itself; a note of several lines is edited there only.
Item {
    id: root

    readonly property var   _table:     RoomManager.table
    readonly property bool  _canEdit:   _table.canEdit === true
    readonly property real  _cw:        ScreenTools.defaultFontPixelWidth
    readonly property real  _lh:        ScreenTools.defaultFontPixelHeight
    readonly property real  _rowHeight: _lh * 2.1
    readonly property real  _headerHeight: _lh * 2.6
    readonly property color _cardBorder: Qt.rgba(1, 1, 1, 0.10)

    readonly property var _tags: [
        { key: "garage",  label: qsTr("Garage"),      color: "#5B8DEF" },
        { key: "working", label: qsTr("Working"),     color: "#3CB371" },
        { key: "broken",  label: qsTr("Broken"),      color: "#DB6536" },
        { key: "retired", label: qsTr("Written off"), color: "#8A8F98" }
    ]

    // Columns before the tag, usual widths in character widths. Until its width is set, notes take the room left.
    readonly property var _allColumns: [
        { key: "date",              title: qsTr("Date"),               chars: 12, date: true,  copy: false, lines: false },
        { key: "droneName",         title: qsTr("Drone"),              chars: 18, date: false, copy: false, lines: false },
        { key: "droneNumber",       title: qsTr("Drone No."),          chars: 13, date: false, copy: true,  lines: false },
        { key: "callsign",          title: qsTr("Callsign"),           chars: 14, date: false, copy: false, lines: false },
        { key: "starlinkNumber",    title: qsTr("Starlink No."),       chars: 20, date: false, copy: true,  lines: false },
        { key: "starlinkActivated", title: qsTr("Starlink activated"), chars: 14, date: true,  copy: false, lines: false },
        { key: "notes",             title: qsTr("Notes"),              chars: 0,  date: false, copy: false, lines: true }
    ]
    // Only what the room server keeps: one from before the callsign would not save it
    readonly property var _columns: _allColumns.filter(column => !_table.fields || _table.fields.indexOf(column.key) >= 0)
    readonly property real _tagChars:       15
    readonly property real _deleteWidth:    _lh * 1.8
    readonly property real _notesMinWidth:  _cw * 24
    readonly property real _minColumnWidth: _cw * 5

    /// Widths set by dragging, in character widths so they follow the font size: { key: width }
    property var _customWidths: ({})

    readonly property real _tagWidth: _customWidth("tag", _tagChars * _cw)
    /// Every column but notes, with the tag and delete columns
    readonly property real _otherWidth: {
        let width = _tagWidth + _deleteWidth
        for (let i = 0; i < _columns.length; i++) {
            if (_columns[i].key !== "notes") {
                width += _customWidth(_columns[i].key, _columns[i].chars * _cw)
            }
        }
        return width
    }
    readonly property real _notesWidth: _customWidth("notes", Math.max(_notesMinWidth, tableFlick.width - _otherWidth))
    readonly property real _tableWidth: Math.max(tableFlick.width, _otherWidth + _notesWidth)

    /// Filter chips: rows without a tag (the view the table opens with, where new rows land), each tag, every row
    readonly property var _filterChips: [ { key: "",    label: qsTr("No tag"), color: "#C9CDD3" } ].concat(_tags).concat(
                                        [ { key: "all", label: qsTr("All"),    color: "#FFFFFF" } ])

    /// The tag shown, alone ([key]); empty: the rows without a tag
    property var    _filter:        []
    property bool   _showAll:       false
    /// Row whose cell has the keyboard: its "changed by" tooltip stays hidden, and it keeps its place in the
    /// date order (_editingDate) until the keyboard leaves it, so a date being typed does not move it away
    property string _editingRow:    ""
    property string _editingDate:   ""
    /// Bumped after each sync, for the counts (a changed tag does not change the number of rows)
    property int    _revision:      0
    /// Place of each shown row, so the stripes alternate over what is shown: { rowId: place }
    property var    _shownPlace:    ({})
    /// When "Add row" was pressed: the row that appears soon after is scrolled to and its drone name gets the keyboard
    property real   _addedAt:       0
    property var    _idsBeforeAdd:  []
    /// Period of the PDF being saved (yyyy-mm-dd), while the file dialog is open
    property string _exportFrom:    ""
    property string _exportTo:      ""

    function _customWidth(key, usual) {
        const chars = _customWidths[key]
        return chars !== undefined ? chars * _cw : usual
    }

    function _columnWidth(column) {
        return column.key === "notes" ? _notesWidth : _customWidth(column.key, column.chars * _cw)
    }

    function _setColumnWidth(key, width) {
        const widths = Object.assign({}, _customWidths)
        widths[key] = Math.round(Math.max(_minColumnWidth, width) / _cw * 10) / 10
        _customWidths = widths
    }

    function _resetColumnWidth(key) {
        const widths = Object.assign({}, _customWidths)
        delete widths[key]
        _customWidths = widths
        _saveColumnWidths()
    }

    function _saveColumnWidths() {
        tableState.columnWidths = JSON.stringify(_customWidths)
    }

    function _loadColumnWidths() {
        try {
            const widths = JSON.parse(tableState.columnWidths)
            _customWidths = (widths && typeof widths === "object") ? widths : {}
        } catch (error) {
            _customWidths = {}
        }
    }

    function _tag(key) {
        for (let i = 0; i < _tags.length; i++) {
            if (_tags[i].key === key) {
                return _tags[i]
            }
        }
        return null
    }

    function _shown(tag) {
        if (_showAll) {
            return true
        }
        return _filter.length === 0 ? tag === "" : _filter.indexOf(tag) >= 0
    }

    function _chipOn(key) {
        if (key === "all") {
            return _showAll
        }
        if (key === "") {
            return !_showAll && _filter.length === 0
        }
        return !_showAll && _filter.indexOf(key) >= 0
    }

    function _pickChip(key) {
        if (key === "all" || key === "") {
            _filter = []
            _showAll = key === "all"
            return
        }
        // One tag at a time: a picked tag replaces the one shown
        _filter = [ key ]
        _showAll = false
    }

    function _addRow() {
        // Out of a tag filter, so the new row is in view
        if (!_showAll) {
            _filter = []
        }
        _idsBeforeAdd = _rowIds()
        _addedAt = Date.now()
        RoomManager.addTableRow()
    }

    function _rowIds() {
        const ids = []
        for (let i = 0; i < rowModel.count; i++) {
            ids.push(rowModel.get(i).rowId)
        }
        return ids
    }

    /// Scrolls the row into view and starts typing its drone name
    function _reveal(rowId) {
        let y = 0
        let shown = 0
        let rowIndex = -1
        for (let i = 0; i < rowModel.count; i++) {
            const row = rowModel.get(i)
            if (row.rowId === rowId) {
                rowIndex = i
                y = shown * _rowHeight
            }
            if (_shown(row.tag)) {
                shown++
            }
        }
        if (rowIndex < 0) {
            return
        }
        // Computed here: the column may not have laid out the new row yet
        const maxY = Math.max(0, shown * _rowHeight - tableFlick.height)
        tableFlick.contentY = Math.min(maxY, Math.max(0, y - (tableFlick.height - _rowHeight) / 2))
        const item = rowRepeater.itemAt(rowIndex)
        if (item) {
            item.edit("droneName")
        }
    }

    function _placeRows() {
        const places = {}
        let place = 0
        for (let i = 0; i < rowModel.count; i++) {
            const row = rowModel.get(i)
            if (_shown(row.tag)) {
                places[row.rowId] = place++
            }
        }
        _shownPlace = places
    }

    function _shownCount() {
        let count = 0
        for (let i = 0; i < rowModel.count; i++) {
            if (_shown(rowModel.get(i).tag)) {
                count++
            }
        }
        return count
    }

    /// dd.mm.yyyy of a stored yyyy-mm-dd date; anything else as it is
    function _displayDate(text) {
        const parts = /^(\d{4})-(\d{2})-(\d{2})$/.exec(text)
        return parts ? parts[3] + "." + parts[2] + "." + parts[1] : text
    }

    /// yyyy-mm-dd of a typed date (d.m.yy, dd.mm.yyyy, with . / or -, or yyyy-mm-dd), "" for an empty text,
    /// null when it is not a date
    function _parseDate(text) {
        const trimmed = text.trim()
        if (trimmed === "") {
            return ""
        }
        let parts = /^(\d{1,2})[.\/-](\d{1,2})[.\/-](\d{2}|\d{4})$/.exec(trimmed)
        let day, month, year
        if (parts) {
            day = Number(parts[1]); month = Number(parts[2]); year = Number(parts[3])
            if (year < 100) {
                year += 2000
            }
        } else {
            parts = /^(\d{4})-(\d{1,2})-(\d{1,2})$/.exec(trimmed)
            if (!parts) {
                return null
            }
            year = Number(parts[1]); month = Number(parts[2]); day = Number(parts[3])
        }
        const date = new Date(year, month - 1, day)
        if (date.getFullYear() !== year || date.getMonth() !== month - 1 || date.getDate() !== day) {
            return null
        }
        return year + "-" + String(month).padStart(2, "0") + "-" + String(day).padStart(2, "0")
    }

    /// Rows dated from @p from to @p to (yyyy-mm-dd, both included), as the PDF will hold them
    function _countInPeriod(from, to) {
        const rows = _table.rows || []
        let count = 0
        for (let i = 0; i < rows.length; i++) {
            const date = rows[i].date || ""
            if (date !== "" && date >= from && date <= to) {
                count++
            }
        }
        return count
    }

    /// The table's first and last dates, today for a table without dates: what the export offers
    function _datedSpan() {
        const rows = _table.rows || []
        let first = ""
        let last = ""
        for (let i = 0; i < rows.length; i++) {
            const date = rows[i].date || ""
            if (date !== "") {
                first = (first === "" || date < first) ? date : first
                last = date > last ? date : last
            }
        }
        if (first === "") {
            first = last = Qt.formatDate(new Date(), "yyyy-MM-dd")
        }
        return { first: first, last: last }
    }

    function _openExport() {
        root.forceActiveFocus()
        const span = _datedSpan()
        exportFactory.open({ fromText: _displayDate(span.first), toText: _displayDate(span.last) })
    }

    function _exportPdf(from, to) {
        _exportFrom = from
        _exportTo = to
        pdfFileDialog.fileName = qsTr("Vehicle table %1 - %2.pdf").arg(_displayDate(from)).arg(_displayDate(to))
        pdfFileDialog.openForSave()
    }

    function _time(seconds) {
        return seconds > 0 ? new Date(seconds * 1000).toLocaleString(Qt.locale(), "dd.MM.yyyy HH:mm") : ""
    }

    /// Keeps the rows on screen in step with the server without rebuilding them, so a cell keeps its focus. A cell
    /// being typed in keeps its text: it stops following its value while it has the keyboard.
    function _sync() {
        const rows = _sortedRows()
        const ids = rows.map(row => row.rowId)
        for (let i = rowModel.count - 1; i >= 0; i--) {
            if (ids.indexOf(rowModel.get(i).rowId) < 0) {
                rowModel.remove(i)
            }
        }
        for (let i = 0; i < rows.length; i++) {
            let at = -1
            for (let j = i; j < rowModel.count; j++) {
                if (rowModel.get(j).rowId === rows[i].rowId) {
                    at = j
                    break
                }
            }
            if (at < 0) {
                rowModel.insert(i, rows[i])
                continue
            }
            if (at !== i) {
                rowModel.move(at, i, 1)
            }
            rowModel.set(i, rows[i])
        }
        _revision++
        _placeRows()

        if (_addedAt > 0) {
            if (Date.now() - _addedAt > 10000) {
                _addedAt = 0
            } else {
                const added = ids.find(id => _idsBeforeAdd.indexOf(id) < 0)
                if (added !== undefined) {
                    _addedAt = 0
                    Qt.callLater(_reveal, added)
                }
            }
        }
    }

    /// The hub's rows by date, newest first; among equal dates the one added later first (the hub keeps them in the
    /// order they were added), and rows without a date last
    function _sortedRows() {
        const rows = (_table.rows || []).slice()
        const dates = {}
        const order = {}
        for (let i = 0; i < rows.length; i++) {
            const row = rows[i]
            dates[row.rowId] = row.rowId === _editingRow ? _editingDate : (row.date || "")
            order[row.rowId] = i
        }
        rows.sort(function (a, b) {
            const dateA = dates[a.rowId]
            const dateB = dates[b.rowId]
            if ((dateA === "") !== (dateB === "")) {
                return dateA === "" ? 1 : -1
            }
            if (dateA !== dateB) {
                return dateA > dateB ? -1 : 1
            }
            return order[b.rowId] - order[a.rowId]
        })
        return rows
    }

    function _setEditing(rowId, editing) {
        if (editing) {
            _editingRow = rowId
            const at = _rowIds().indexOf(rowId)
            _editingDate = at >= 0 ? (rowModel.get(at).date || "") : ""
        } else {
            if (_editingRow === rowId) {
                _editingRow = ""
            }
            // A date typed in takes its row to its place
            Qt.callLater(_sync)
        }
    }

    on_FilterChanged:   _placeRows()
    on_ShowAllChanged:  _placeRows()

    Component.onCompleted: {
        _loadColumnWidths()
        _sync()
        RoomManager.refreshTable()
    }

    Connections {
        target:                 RoomManager
        function onTableChanged() { root._sync() }
    }

    QGCPalette { id: qgcPal; colorGroupEnabled: true }

    ListModel { id: rowModel }

    Settings {
        id:         tableState
        category:   "RoomTable"
        /// JSON of _customWidths
        property string columnWidths: ""
    }

    // A click beside the inputs ends the typing, so what was typed is saved and the cell shows it as stored
    MouseArea {
        anchors.fill:   parent
        onClicked:      root.forceActiveFocus()
    }

    // Edge of a column title: dragging it sets the column's width, a double click gives back the usual one
    component ColumnGrip: MouseArea {
        id: grip

        property string columnKey
        property real   columnWidth

        property real   _pressX:        0
        property real   _pressWidth:    0

        anchors.top:            parent.top
        anchors.bottom:         parent.bottom
        anchors.right:          parent.right
        anchors.rightMargin:    -width / 2
        width:                  root._cw * 1.4
        hoverEnabled:           true
        preventStealing:        true
        cursorShape:            Qt.SplitHCursor

        // Measured against the page: the grip itself moves with the edge it drags
        onPressed: (mouse) => {
            _pressX = mapToItem(root, mouse.x, 0).x
            _pressWidth = columnWidth
        }
        onPositionChanged: (mouse) => {
            if (pressed) {
                root._setColumnWidth(columnKey, _pressWidth + mapToItem(root, mouse.x, 0).x - _pressX)
            }
        }
        onReleased:         root._saveColumnWidths()
        onDoubleClicked:    root._resetColumnWidth(columnKey)

        Rectangle {
            anchors.horizontalCenter:   parent.horizontalCenter
            anchors.verticalCenter:     parent.verticalCenter
            width:                      grip.containsMouse || grip.pressed ? 2 : 1
            height:                     parent.height * 0.55
            color:                      grip.containsMouse || grip.pressed ? qgcPal.buttonHighlight : root._cardBorder
        }
    }

    // Column title with its grip
    component HeaderCell: Item {
        property alias  text:       headerLabel.text
        property string columnKey

        height: root._headerHeight

        QGCLabel {
            id:                 headerLabel
            anchors.fill:       parent
            leftPadding:        root._cw * 0.8
            rightPadding:       root._cw * 0.8
            verticalAlignment:  Text.AlignVCenter
            wrapMode:           Text.WordWrap
            maximumLineCount:   2
            elide:              Text.ElideRight
            color:              qgcPal.colorGrey
            font.weight:        Font.Bold
        }

        ColumnGrip {
            columnKey:      parent.columnKey
            columnWidth:    parent.width
        }
    }

    // A cell: text that turns into an input on click when the table may be edited. Dates are shown as dd.mm.yyyy
    // and kept as yyyy-mm-dd; a date that cannot be read puts the old value back. A copyable cell has a button at
    // its right that puts its value on the clipboard, and shows a tick for a moment. A cell of several lines
    // (notes) has a button that opens its editor window, the only place a text of more than one line is edited.
    component TableCell: Item {
        id: cell

        property string value
        property bool   editable
        property bool   isDate
        property bool   copyable
        property bool   multiline
        property color  textColor
        property color  focusColor
        property color  copiedColor

        readonly property real _copyWidth: (copyable || multiline) ? root._lh * 1.5 : 0
        /// Typed in the cell: not a text of several lines, whose line breaks the single-line input would lose
        readonly property bool _inline: editable && !(multiline && value.indexOf("\n") >= 0)
        signal committed(string newValue)
        signal editing(bool active)
        signal openRequested()

        function edit() {
            if (_inline) {
                field.forceActiveFocus()
                field.selectAll()
            } else if (multiline) {
                openRequested()
            }
        }

        /// Stores what is typed. @p finished: the typing is over, so a date that cannot be read is put back.
        function save(finished) {
            const parsed = parse(field.text)
            if (parsed === null) {
                if (finished) {
                    field.text = display(value)
                }
                return
            }
            if (parsed !== value) {
                committed(parsed)
            }
        }

        function display(text) {
            if (multiline) {
                // One line in the cell; the window shows the rest
                return text.replace(/\s*\n\s*/g, "  \u21B5  ")
            }
            return isDate ? root._displayDate(text) : text
        }

        // yyyy-mm-dd for a date, "" for an empty field, null when it is not a date
        function parse(text) {
            return isDate ? root._parseDate(text) : text.trim()
        }

        QGCLabel {
            anchors.fill:       parent
            anchors.rightMargin: cell._copyWidth
            leftPadding:        ScreenTools.defaultFontPixelWidth * 0.8
            rightPadding:       ScreenTools.defaultFontPixelWidth * 0.4
            verticalAlignment:  Text.AlignVCenter
            visible:            !cell._inline
            text:               cell.display(cell.value)
            elide:              Text.ElideRight
            color:              cell.textColor

            // A text of several lines opens in its window
            MouseArea {
                anchors.fill:   parent
                enabled:        cell.multiline
                cursorShape:    Qt.PointingHandCursor
                onClicked:      cell.openRequested()
            }
        }

        TextField {
            id:                 field
            anchors.fill:       parent
            anchors.margins:    2
            anchors.rightMargin: 2 + cell._copyWidth
            visible:            cell._inline
            text:               cell.display(cell.value)
            placeholderText:    cell.isDate && activeFocus ? qsTr("dd.mm.yyyy") : ""
            color:              cell.textColor
            placeholderTextColor: Qt.rgba(1, 1, 1, 0.25)
            font.pointSize:     ScreenTools.defaultFontPointSize
            font.family:        ScreenTools.normalFontFamily
            selectByMouse:      true
            leftPadding:        ScreenTools.defaultFontPixelWidth * 0.6
            rightPadding:       ScreenTools.defaultFontPixelWidth * 0.4
            verticalAlignment:  TextInput.AlignVCenter

            background: Rectangle {
                radius:         ScreenTools.defaultFontPixelHeight * 0.3
                color:          field.activeFocus ? Qt.rgba(1, 1, 1, 0.08) : (fieldHover.hovered ? Qt.rgba(1, 1, 1, 0.04) : "transparent")
                border.width:   field.activeFocus ? 1 : 0
                border.color:   cell.focusColor
            }

            HoverHandler { id: fieldHover }

            // While typing the text is the user's: a refresh of the table must not replace it. Losing the keyboard
            // saves it whichever comes first, this or editingFinished, then the cell follows the stored value again.
            onActiveFocusChanged: {
                if (activeFocus) {
                    text = cell.display(cell.value)
                } else {
                    saveTimer.stop()
                    cell.save(true)
                    text = Qt.binding(function () { return cell.display(cell.value) })
                }
                cell.editing(activeFocus)
            }
            onTextEdited: saveTimer.restart()
            onEditingFinished: {
                saveTimer.stop()
                cell.save(true)
                if (activeFocus) {
                    // Enter: the date is written out as stored
                    text = cell.display(cell.value)
                }
            }
            Keys.onEscapePressed: {
                saveTimer.stop()
                text = cell.display(cell.value)
                focus = false
            }
        }

        Item {
            anchors.right:  parent.right
            width:          cell._copyWidth
            height:         parent.height
            visible:        cell.copyable && cell.value !== ""

            QGCColoredImage {
                anchors.centerIn:   parent
                width:              root._lh * 0.9
                height:             width
                sourceSize.height:  height
                source:             copiedTimer.running ? "/qmlimages/checkbox-check.svg" : "/res/nx/Copy.svg"
                color:              copiedTimer.running ? cell.copiedColor : (copyMouse.containsMouse ? cell.textColor : qgcPal.colorGrey)
            }
            MouseArea {
                id:             copyMouse
                anchors.fill:   parent
                hoverEnabled:   true
                cursorShape:    Qt.PointingHandCursor
                onClicked: {
                    QGroundControl.copyToClipboard(cell.value)
                    copiedTimer.restart()
                }
            }
            Timer {
                id:         copiedTimer
                interval:   1500
            }
        }

        // Opens the text in its editor window
        Item {
            anchors.right:  parent.right
            width:          cell._copyWidth
            height:         parent.height
            visible:        cell.multiline

            QGCColoredImage {
                anchors.centerIn:   parent
                width:              root._lh * 0.9
                height:             width
                sourceSize.height:  height
                source:             "/res/nx/Notes.svg"
                color:              openMouse.containsMouse ? cell.focusColor : qgcPal.colorGrey
            }
            MouseArea {
                id:             openMouse
                anchors.fill:   parent
                hoverEnabled:   true
                cursorShape:    Qt.PointingHandCursor
                onClicked:      cell.openRequested()
            }
        }

        Timer {
            id:         saveTimer
            interval:   1000
            // A date only once its year is whole, so 1.12.20 on the way to 1.12.2026 is not stored
            onTriggered: {
                if (!cell.isDate || /\d{4}/.test(field.text)) {
                    cell.save(false)
                }
            }
        }
    }

    ColumnLayout {
        anchors.fill:   parent
        spacing:        _lh * 0.6

        // ---- Filter, count and new row ----
        RowLayout {
            Layout.fillWidth:   true
            spacing:            _cw

            QGCLabel {
                text:           qsTr("Tags")
                color:          qgcPal.colorGrey
            }

            Repeater {
                model: root._filterChips

                Rectangle {
                    id:                     chip
                    Layout.preferredHeight: _lh * 1.7
                    Layout.preferredWidth:  chipLabel.implicitWidth + _cw * 3
                    radius:                 height / 2
                    color:                  _on ? Qt.rgba(chipColor.r, chipColor.g, chipColor.b, 0.22) : (chipMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.08) : "transparent")
                    border.color:           _on ? chipColor : root._cardBorder

                    required property var modelData
                    readonly property color chipColor:  modelData.color
                    readonly property bool  _on:        root._chipOn(modelData.key)

                    QGCLabel {
                        id:                 chipLabel
                        anchors.centerIn:   parent
                        text:               chip.modelData.label
                        color:              chip._on ? qgcPal.text : qgcPal.colorGrey
                        font.weight:        chip._on ? Font.Bold : Font.Normal
                    }
                    MouseArea {
                        id:             chipMouse
                        anchors.fill:   parent
                        hoverEnabled:   true
                        onClicked: {
                            root.forceActiveFocus()
                            root._pickChip(chip.modelData.key)
                        }
                    }
                }
            }

            QGCLabel {
                Layout.fillWidth:   true
                horizontalAlignment: Text.AlignRight
                color:              qgcPal.colorGrey
                text: {
                    void root._revision
                    void root._filter
                    return root._showAll ? qsTr("%1 rows").arg(rowModel.count)
                                         : qsTr("%1 of %2 rows").arg(root._shownCount()).arg(rowModel.count)
                }
            }

            QGCButton {
                text:       qsTr("Export PDF")
                visible:    root._table.loaded === true && root._table.canView === true && root._table.supported === true
                onClicked:  root._openExport()
            }

            QGCButton {
                text:       qsTr("Add row")
                primary:    true
                visible:    root._canEdit
                onClicked:  root._addRow()
            }
        }

        QGCLabel {
            Layout.fillWidth:   true
            visible:            root._table.canView === true && !root._canEdit
            wrapMode:           Text.WordWrap
            color:              qgcPal.colorGrey
            font.pointSize:     ScreenTools.smallFontPointSize
            text:               qsTr("View only: the admin has not let you edit the table.")
        }

        // ---- The table ----
        Rectangle {
            Layout.fillWidth:   true
            Layout.fillHeight:  true
            radius:             _lh * 0.8
            color:              Qt.rgba(1, 1, 1, 0.03)
            border.color:       root._cardBorder
            clip:               true

            Item {
                id:                 tableArea
                anchors.fill:       parent
                anchors.margins:    _lh * 0.4
                visible:            root._table.loaded === true && root._table.supported === true && root._table.canView === true

                // Titles stay on top while the rows scroll down, and move sideways with them
                Item {
                    id:             tableHeader
                    anchors.left:   parent.left
                    anchors.right:  parent.right
                    anchors.top:    parent.top
                    height:         root._headerHeight
                    clip:           true

                    Row {
                        x:      -tableFlick.contentX
                        height: parent.height

                        Repeater {
                            model: root._columns

                            HeaderCell {
                                required property var modelData
                                width:      root._columnWidth(modelData)
                                text:       modelData.title
                                columnKey:  modelData.key
                            }
                        }
                        HeaderCell {
                            width:      root._tagWidth
                            text:       qsTr("Tag")
                            columnKey:  "tag"
                        }
                    }
                }

                Rectangle {
                    id:             headerLine
                    anchors.left:   parent.left
                    anchors.right:  parent.right
                    anchors.top:    tableHeader.bottom
                    height:         1
                    color:          root._cardBorder
                }

                QGCFlickable {
                    id:                 tableFlick
                    anchors.left:       parent.left
                    anchors.right:      parent.right
                    anchors.top:        headerLine.bottom
                    anchors.bottom:     parent.bottom
                    contentWidth:       root._tableWidth
                    contentHeight:      tableColumn.height
                    flickableDirection: Flickable.AutoFlickIfNeeded

                    // A click between or below the rows ends the typing, as beside the table
                    MouseArea {
                        width:      Math.max(tableFlick.width, tableFlick.contentWidth)
                        height:     Math.max(tableFlick.height, tableFlick.contentHeight)
                        onClicked:  tableFlick.forceActiveFocus()
                    }

                    Column {
                        id:     tableColumn
                        width:  root._tableWidth

                        Repeater {
                            id:     rowRepeater
                            model:  rowModel

                            Rectangle {
                                id:         rowItem
                                width:      tableColumn.width
                                height:     visible ? root._rowHeight : 0
                                visible:    root._shown(model.tag)
                                color:      rowHover.hovered ? Qt.rgba(1, 1, 1, 0.05) : (root._shownPlace[model.rowId] % 2 ? Qt.rgba(1, 1, 1, 0.025) : "transparent")

                                required property int index
                                required property var model

                                readonly property var _tagInfo: root._tag(model.tag)

                                function edit(key) {
                                    for (let i = 0; i < root._columns.length; i++) {
                                        if (root._columns[i].key === key && cellRepeater.itemAt(i)) {
                                            cellRepeater.itemAt(i).edit()
                                        }
                                    }
                                }

                                HoverHandler { id: rowHover }

                                ToolTip.visible:    rowHover.hovered && model.updatedBy !== "" && root._editingRow === ""
                                ToolTip.delay:      1200
                                ToolTip.text:       qsTr("Changed by %1, %2").arg(model.updatedBy).arg(root._time(model.updatedAt))

                                Row {
                                    anchors.fill: parent

                                    Repeater {
                                        id:     cellRepeater
                                        model:  root._columns

                                        TableCell {
                                            required property var modelData
                                            width:      root._columnWidth(modelData)
                                            height:     rowItem.height
                                            value:      rowItem.model[modelData.key] ?? ""
                                            editable:   root._canEdit
                                            isDate:     modelData.date
                                            copyable:   modelData.copy
                                            multiline:  modelData.lines
                                            textColor:  qgcPal.text
                                            focusColor: qgcPal.buttonHighlight
                                            copiedColor: qgcPal.colorGreen
                                            onEditing: (active) => root._setEditing(rowItem.model.rowId, active)
                                            onOpenRequested: root._openNotes(rowItem.model.rowId, modelData.key)
                                            onCommitted: (newValue) => {
                                                const values = {}
                                                values[modelData.key] = newValue
                                                RoomManager.updateTableRow(rowItem.model.rowId, values)
                                            }
                                        }
                                    }

                                    // Tag: a coloured pill; a click picks another one
                                    Item {
                                        width:  root._tagWidth
                                        height: rowItem.height

                                        Rectangle {
                                            anchors.left:           parent.left
                                            anchors.leftMargin:     _cw * 0.6
                                            anchors.verticalCenter: parent.verticalCenter
                                            height:                 _lh * 1.5
                                            width:                  Math.min(parent.width - _cw * 1.2, tagLabel.implicitWidth + _cw * 2.4)
                                            radius:                 height / 2
                                            color:                  rowItem._tagInfo ? Qt.rgba(tagColor.r, tagColor.g, tagColor.b, 0.22) : "transparent"
                                            border.color:           rowItem._tagInfo ? tagColor : (root._canEdit ? root._cardBorder : "transparent")

                                            readonly property color tagColor: rowItem._tagInfo ? rowItem._tagInfo.color : "transparent"

                                            QGCLabel {
                                                id:                 tagLabel
                                                anchors.centerIn:   parent
                                                text:               rowItem._tagInfo ? rowItem._tagInfo.label : (root._canEdit ? qsTr("Set tag") : "")
                                                color:              rowItem._tagInfo ? qgcPal.text : qgcPal.colorGrey
                                                font.pointSize:     ScreenTools.smallFontPointSize
                                                font.weight:        rowItem._tagInfo ? Font.Bold : Font.Normal
                                            }
                                            MouseArea {
                                                anchors.fill:   parent
                                                enabled:        root._canEdit
                                                cursorShape:    Qt.PointingHandCursor
                                                onClicked:      tagMenu.popup()
                                            }
                                        }

                                        QGCMenu {
                                            id: tagMenu

                                            function pick(key) {
                                                if (rowItem.model.tag !== key) {
                                                    RoomManager.updateTableRow(rowItem.model.rowId, { tag: key })
                                                }
                                            }

                                            QGCMenuItem { text: root._tags[0].label; onTriggered: tagMenu.pick(root._tags[0].key) }
                                            QGCMenuItem { text: root._tags[1].label; onTriggered: tagMenu.pick(root._tags[1].key) }
                                            QGCMenuItem { text: root._tags[2].label; onTriggered: tagMenu.pick(root._tags[2].key) }
                                            QGCMenuItem { text: root._tags[3].label; onTriggered: tagMenu.pick(root._tags[3].key) }
                                            QGCMenuSeparator { }
                                            QGCMenuItem {
                                                text:           qsTr("No tag")
                                                enabled:        rowItem.model.tag !== ""
                                                onTriggered:    RoomManager.updateTableRow(rowItem.model.rowId, { tag: "" })
                                            }
                                        }
                                    }

                                    // Delete, after a question
                                    Item {
                                        width:  root._deleteWidth
                                        height: rowItem.height

                                        QGCColoredImage {
                                            anchors.centerIn:   parent
                                            width:              _lh * 0.9
                                            height:             width
                                            sourceSize.height:  height
                                            source:             "/res/TrashDelete.svg"
                                            color:              deleteMouse.containsMouse ? qgcPal.colorRed : qgcPal.colorGrey
                                            visible:            root._canEdit && (rowHover.hovered || deleteMouse.containsMouse)
                                        }
                                        MouseArea {
                                            id:             deleteMouse
                                            anchors.fill:   parent
                                            enabled:        root._canEdit
                                            hoverEnabled:   true
                                            onClicked: {
                                                const rowId = rowItem.model.rowId
                                                const name = rowItem.model.droneName !== "" ? rowItem.model.droneName : qsTr("without a name")
                                                QGroundControl.showMessageDialog(
                                                    root,
                                                    qsTr("Delete Row"),
                                                    qsTr("Delete the row of drone \"%1\"? Everyone in the room loses it.").arg(name),
                                                    Dialog.Ok | Dialog.Cancel,
                                                    function () { RoomManager.deleteTableRow(rowId) })
                                            }
                                        }
                                    }
                                }

                                Rectangle {
                                    anchors.left:   parent.left
                                    anchors.right:  parent.right
                                    anchors.bottom: parent.bottom
                                    height:         1
                                    color:          Qt.rgba(1, 1, 1, 0.05)
                                }
                            }
                        }

                        QGCLabel {
                            width:                  tableFlick.width
                            topPadding:             _lh
                            horizontalAlignment:    Text.AlignHCenter
                            wrapMode:               Text.WordWrap
                            color:                  qgcPal.colorGrey
                            visible:                { void root._revision; return rowModel.count === 0 || root._shownCount() === 0 }
                            text: {
                                void root._revision
                                if (rowModel.count === 0) {
                                    return root._canEdit ? qsTr("No rows yet. \"Add row\" starts the table.") : qsTr("The table is empty.")
                                }
                                if (!root._showAll && root._filter.length === 0) {
                                    return qsTr("Every row has a tag. \"All\" shows them all.")
                                }
                                return qsTr("No rows with this tag.")
                            }
                        }
                    }
                }
            }

            // Not loaded, a server without tables, or no access
            QGCLabel {
                anchors.centerIn:       parent
                width:                  Math.min(parent.width - _lh * 4, _cw * 70)
                visible:                !tableArea.visible
                horizontalAlignment:    Text.AlignHCenter
                wrapMode:               Text.WordWrap
                color:                  qgcPal.colorGrey
                text: {
                    if (root._table.loaded !== true) {
                        return qsTr("Loading the table…")
                    }
                    if (root._table.supported !== true) {
                        return qsTr("The room server keeps no table yet: it has to be updated first.")
                    }
                    return qsTr("The admin has not opened the table to you.")
                }
            }
        }
    }

    // ---- Notes window: a few lines of room, Enter starts a new line, saved by itself while typing and on closing ----
    readonly property int _notesLimit: 4000

    function _openNotes(rowId, key) {
        const row = (_table.rows || []).find(entry => entry.rowId === rowId)
        if (!row) {
            return
        }
        notesWindow.rowId = rowId
        notesWindow.key = key
        notesWindow.heading = [ row.droneName, row.droneNumber ].filter(part => part).join(" \u00B7 ")
        notesArea.text = row[key] || ""
        notesWindow.open()
    }

    Popup {
        id:             notesWindow
        parent:         root
        width:          Math.min(root.width - _cw * 4, _cw * 64)
        height:         Math.min(root.height - _lh * 2, _lh * 18)
        x:              (root.width - width) / 2
        y:              Math.max(_lh, (root.height - height) / 3)
        modal:          true
        dim:            false
        padding:        _cw * 1.5
        closePolicy:    Popup.CloseOnEscape | Popup.CloseOnPressOutside

        property string rowId
        property string key
        property string heading

        /// Stores the text when it changed, as the cell would
        function save() {
            notesSaveTimer.stop()
            if (!root._canEdit || rowId === "") {
                return
            }
            const row = (root._table.rows || []).find(entry => entry.rowId === rowId)
            const text = notesArea.text.trim()
            if (row && text !== (row[key] || "")) {
                const values = {}
                values[key] = text
                RoomManager.updateTableRow(rowId, values)
            }
        }

        onOpened: {
            notesArea.forceActiveFocus()
            notesArea.cursorPosition = notesArea.length
        }
        onClosed: save()

        background: Rectangle {
            color:          qgcPal.window
            radius:         _lh * 0.5
            border.color:   qgcPal.buttonHighlight
            border.width:   1
        }

        ColumnLayout {
            anchors.fill:   parent
            spacing:        _lh * 0.5

            RowLayout {
                Layout.fillWidth:   true

                QGCLabel {
                    Layout.fillWidth:   true
                    text:               notesWindow.heading !== "" ? qsTr("Notes") + " \u2014 " + notesWindow.heading : qsTr("Notes")
                    font.weight:        Font.Bold
                    elide:              Text.ElideRight
                }

                // Closes the window; the text is saved already, or on closing
                Rectangle {
                    Layout.preferredWidth:  _lh * 1.6
                    Layout.preferredHeight: _lh * 1.6
                    radius:                 height / 2
                    color:                  closeMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.12) : "transparent"

                    QGCLabel {
                        anchors.centerIn:   parent
                        text:               "\u2715"
                        color:              closeMouse.containsMouse ? qgcPal.text : qgcPal.colorGrey
                    }
                    MouseArea {
                        id:             closeMouse
                        anchors.fill:   parent
                        hoverEnabled:   true
                        cursorShape:    Qt.PointingHandCursor
                        onClicked:      notesWindow.close()
                    }
                }
            }

            ScrollView {
                Layout.fillWidth:   true
                Layout.fillHeight:  true

                TextArea {
                    id:                 notesArea
                    readOnly:           !root._canEdit
                    wrapMode:           TextEdit.Wrap
                    selectByMouse:      true
                    color:              qgcPal.text
                    font.pointSize:     ScreenTools.defaultFontPointSize
                    font.family:        ScreenTools.normalFontFamily
                    placeholderText:    root._canEdit ? qsTr("Type here. Enter starts a new line.") : ""
                    placeholderTextColor: Qt.rgba(1, 1, 1, 0.25)

                    background: Rectangle {
                        radius:         _lh * 0.3
                        color:          Qt.rgba(1, 1, 1, 0.05)
                        border.width:   1
                        border.color:   notesArea.activeFocus ? qgcPal.buttonHighlight : root._cardBorder
                    }

                    onTextChanged: {
                        if (length > root._notesLimit) {
                            remove(root._notesLimit, length)
                        }
                        if (activeFocus) {
                            notesSaveTimer.restart()
                        }
                    }
                }
            }

            QGCLabel {
                Layout.fillWidth:       true
                horizontalAlignment:    Text.AlignRight
                text:                   root._canEdit ? qsTr("%1 of %2 characters, saved automatically").arg(notesArea.length).arg(root._notesLimit)
                                                      : qsTr("Read only")
                color:                  qgcPal.colorGrey
                font.pointSize:         ScreenTools.smallFontPointSize
            }
        }

        Timer {
            id:             notesSaveTimer
            interval:       800
            onTriggered:    notesWindow.save()
        }
    }

    QGCPopupDialogFactory {
        id:                 exportFactory
        dialogComponent:    exportComponent
    }

    // Period of the PDF: offered from the table's first to its last date
    Component {
        id: exportComponent

        QGCPopupDialog {
            id:         exportDialog
            title:      qsTr("Export to PDF")
            buttons:    Dialog.NoButton

            property string fromText
            property string toText

            readonly property var       _from:      root._parseDate(fromField.text)
            readonly property var       _to:        root._parseDate(toField.text)
            readonly property bool      _valid:     typeof _from === "string" && _from !== "" && typeof _to === "string" && _to !== ""
            readonly property int       _count:     _valid ? root._countInPeriod(_from, _to) : 0
            readonly property string    _problem: {
                if (!_valid) {
                    return qsTr("Enter both dates as dd.mm.yyyy.")
                }
                if (_from > _to) {
                    return qsTr("The start of the period is after its end.")
                }
                return _count === 0 ? qsTr("No rows in this period.") : ""
            }

            ColumnLayout {
                spacing: ScreenTools.defaultFontPixelHeight

                QGCLabel {
                    Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 50
                    wrapMode:               Text.WordWrap
                    text:                   qsTr("The rows dated in the period go into the file, oldest first, whatever their tag.")
                }

                GridLayout {
                    columns:        2
                    columnSpacing:  ScreenTools.defaultFontPixelWidth
                    rowSpacing:     ScreenTools.defaultFontPixelHeight / 2

                    QGCLabel { text: qsTr("From") }
                    QGCTextField {
                        id:                     fromField
                        Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 16
                        text:                   exportDialog.fromText
                        placeholderText:        qsTr("dd.mm.yyyy")
                    }

                    QGCLabel { text: qsTr("To") }
                    QGCTextField {
                        id:                     toField
                        Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 16
                        text:                   exportDialog.toText
                        placeholderText:        qsTr("dd.mm.yyyy")
                    }
                }

                QGCLabel {
                    Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 50
                    wrapMode:               Text.WordWrap
                    color:                  exportDialog._problem === "" ? qgcPal.text : qgcPal.colorOrange
                    text:                   exportDialog._problem === "" ? qsTr("%1 rows in the period").arg(exportDialog._count)
                                                                         : exportDialog._problem
                }

                RowLayout {
                    Layout.alignment:   Qt.AlignRight
                    spacing:            ScreenTools.defaultFontPixelWidth

                    QGCButton {
                        text:       qsTr("Cancel")
                        onClicked:  exportDialog.close()
                    }
                    QGCButton {
                        text:               qsTr("Save PDF")
                        enabled:            exportDialog._problem === ""
                        backgroundColor:    "#DB6536"
                        textColor:          "#0B1F1D"
                        fontWeight:         Font.DemiBold
                        onClicked: {
                            const from = exportDialog._from
                            const to = exportDialog._to
                            exportDialog.close()
                            root._exportPdf(from, to)
                        }
                    }
                }
            }
        }
    }

    QGCFileDialog {
        id:                 pdfFileDialog
        title:              qsTr("Export to PDF")
        folder:             QGroundControl.settingsManager.appSettings.settingsSavePath
        rememberFolderKey:  "NxRoomTablePdfFolder"
        nameFilters:        [ qsTr("PDF files (*.pdf)") ]
        defaultSuffix:      "pdf"

        onAcceptedForSave: (file) => {
            close()
            const error = RoomManager.exportTablePdf(root._exportFrom, root._exportTo, file)
            if (error !== "") {
                QGroundControl.showMessageDialog(root, qsTr("Export to PDF"), error)
                return
            }
            savedToast.show(qsTr("PDF saved: %1").arg(file))
            Qt.openUrlExternally(QGCFileDialogController.localFileToUrl(file))
        }
    }

    NxSavedToast { id: savedToast }
}
