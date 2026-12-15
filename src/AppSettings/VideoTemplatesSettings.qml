import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

/// Editor for video templates (see VideoTemplates): named sets of the stream settings of the Video page that a link
/// puts into the video settings when it connects. Changes an operator makes while connected last until the link
/// closes; only here, on the admin's Rover page, is a template changed.
Rectangle {
    id:             root
    objectName:     "settingsPage_VideoTemplates"
    color:          "transparent"   // sits in the settings page card
    anchors.fill:   parent

    readonly property real _margins:    ScreenTools.defaultFontPixelHeight
    /// Room whose templates are listed, as in VideoTemplates (see RoomScope)
    readonly property string _scope:    RoomManager.currentRole === "admin" ? RoomManager.currentRoom : ""

    // Name of the stored template being edited, empty while creating a new one
    property string _originalName:  ""
    property string _name:          ""
    /// The values being edited, by key: booleans and enum values as they are, numbers as typed text
    property var    _values:        ({})
    property string _message:       ""

    function _setValue(key, value) {
        let updated = Object.assign({}, _values)
        updated[key] = value
        _values = updated
    }

    function _select(name) {
        _message = ""
        const stored = name === "" ? ({}) : VideoTemplates.settings(name)
        if (name !== "" && VideoTemplates.names.indexOf(name) >= 0) {
            _originalName = name
            _name = name
            // A setting added later starts from what this computer uses now
            _values = Object.assign({}, VideoTemplates.currentVideoSettings(), stored)
        } else {
            // A new template starts from the video settings of this computer
            _originalName = ""
            _name = ""
            _values = VideoTemplates.currentVideoSettings()
        }
    }

    function _save() {
        _message = VideoTemplates.save(_originalName, _name, _values)
        if (_message === "") {
            const savedName = _name.trim()
            _select(savedName)
            savedToast.show(qsTr("Video template \"%1\" saved").arg(savedName))
            // Room vehicles using the template get the change
            RoomManager.publishRoomLinks()
        }
    }

    function _delete() {
        VideoTemplates.remove(_originalName)
        RoomManager.publishRoomLinks()
        _select(VideoTemplates.names.length > 0 ? VideoTemplates.names[0] : "")
    }

    Component.onCompleted: _select(VideoTemplates.names.length > 0 ? VideoTemplates.names[0] : "")

    QGCPalette { id: qgcPal; colorGroupEnabled: true }

    // Each room has its own templates: another room opens its first one
    on_ScopeChanged: _select(VideoTemplates.names.length > 0 ? VideoTemplates.names[0] : "")

    // Deleting asks first
    QGCPopupDialogFactory {
        id:                 confirmFactory
        dialogComponent:    confirmComponent
    }

    Component {
        id: confirmComponent

        NxConfirmDialog { }
    }

    // ---- Left: the stored templates ----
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
                text:               qsTr("Video templates")
                font.weight:        Font.ExtraBold
                font.pointSize:     ScreenTools.largeFontPointSize
                elide:              Text.ElideRight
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
            color:              qgcPal.colorGrey
            font.pointSize:     ScreenTools.smallFontPointSize
            text:               qsTr("Pick a template for a link on the Links tab. Connecting the link puts the template into the video settings. What is changed while connected lasts until the link closes, then the template comes back.")
        }

        QGCFlickable {
            Layout.fillWidth:   true
            Layout.fillHeight:  true
            contentHeight:      templateListColumn.height
            clip:               true

            Column {
                id:         templateListColumn
                width:      parent.width
                spacing:    _margins * 0.5

                Repeater {
                    model: VideoTemplates.names

                    Rectangle {
                        id:             templateCard
                        width:          templateListColumn.width
                        height:         templateCardColumn.implicitHeight + ScreenTools.defaultFontPixelHeight * 1.2
                        radius:         ScreenTools.defaultFontPixelHeight
                        color:          _selected ? Qt.rgba(79 / 255, 209 / 255, 197 / 255, 0.08) : (templateMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.07) : Qt.rgba(1, 1, 1, 0.04))
                        border.color:   _selected ? qgcPal.buttonHighlight : Qt.rgba(1, 1, 1, 0.10)

                        required property string modelData

                        readonly property bool _selected:   modelData === root._originalName
                        // Read again when the page shows, after links were changed on the Links tab
                        readonly property var  _links:      root.visible ? VideoTemplates.linksUsing(modelData) : []

                        Column {
                            id:                     templateCardColumn
                            anchors.left:           parent.left
                            anchors.right:          parent.right
                            anchors.leftMargin:     ScreenTools.defaultFontPixelWidth * 1.6
                            anchors.rightMargin:    anchors.leftMargin
                            anchors.verticalCenter: parent.verticalCenter

                            QGCLabel {
                                width:          parent.width
                                text:           templateCard.modelData
                                font.weight:    Font.ExtraBold
                                font.pointSize: ScreenTools.mediumFontPointSize
                                elide:          Text.ElideRight
                            }
                            QGCLabel {
                                width:          parent.width
                                text:           templateCard._links.length > 0 ? templateCard._links.join(" · ") : qsTr("No link uses it")
                                color:          qgcPal.colorGrey
                                font.pointSize: ScreenTools.smallFontPointSize
                                elide:          Text.ElideRight
                            }
                        }

                        MouseArea {
                            id:             templateMouse
                            anchors.fill:   parent
                            hoverEnabled:   true
                            onClicked:      root._select(templateCard.modelData)
                        }
                    }
                }

                QGCLabel {
                    width:      parent.width
                    visible:    VideoTemplates.names.length === 0
                    wrapMode:   Text.WordWrap
                    color:      qgcPal.colorGrey
                    text:       qsTr("No templates yet. Set up the video on the Video page, then press + New: a template starts from it.")
                }
            }
        }
    }

    // ---- Right: the template being edited ----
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
                        text:           qsTr("Template name")
                        color:          qgcPal.colorGrey
                        font.weight:    Font.DemiBold
                    }
                    QGCTextField {
                        Layout.fillWidth:   true
                        text:               root._name
                        placeholderText:    qsTr("For example: Starlink, LTE, slow channel")
                        font.weight:        Font.ExtraBold
                        onTextEdited:       root._name = text
                    }
                }

                SettingsGroupLayout {
                    Layout.fillWidth:       true
                    heading:                qsTr("Video")
                    headingDescription:     qsTr("The same settings as on the Video page. The decoder and recording stay as each computer has them.")

                    Repeater {
                        model: VideoTemplates.keys

                        // One setting: its label and description from the Video page, a switch, a choice or a number
                        RowLayout {
                            id:                 settingRow
                            Layout.fillWidth:   true
                            spacing:            ScreenTools.defaultFontPixelWidth * 2

                            required property string modelData

                            readonly property var   _fact:      VideoTemplates.fact(modelData)
                            readonly property var   _value:     root._values[modelData]
                            readonly property bool  _isBool:    _fact ? _fact.typeIsBool : false
                            readonly property bool  _isEnum:    _fact ? _fact.enumStrings.length > 0 : false
                            readonly property bool  _bad:       _fact && !_isBool && !_isEnum && _fact.validate(String(_value ?? ""), false) !== ""

                            ColumnLayout {
                                Layout.fillWidth:   true
                                spacing:            0

                                QGCLabel {
                                    Layout.fillWidth:   true
                                    text:               settingRow._fact ? (settingRow._fact.label !== "" ? settingRow._fact.label : settingRow._fact.shortDescription) : settingRow.modelData
                                    wrapMode:           Text.WordWrap
                                }
                                QGCLabel {
                                    Layout.fillWidth:   true
                                    text:               settingRow._fact ? settingRow._fact.shortDescription : ""
                                    visible:            text !== "" && settingRow._fact && text !== settingRow._fact.label
                                    wrapMode:           Text.WordWrap
                                    color:              qgcPal.colorGrey
                                    font.pointSize:     ScreenTools.smallFontPointSize
                                }
                            }

                            QGCCheckBoxSlider {
                                visible:    settingRow._isBool
                                checked:    settingRow._value === true || settingRow._value === 1
                                onClicked:  root._setValue(settingRow.modelData, checked)
                            }

                            QGCComboBox {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 24
                                visible:                settingRow._isEnum
                                model:                  settingRow._isEnum ? settingRow._fact.enumStrings : []
                                currentIndex:           settingRow._isEnum ? settingRow._fact.enumValues.findIndex(value => Number(value) === Number(settingRow._value)) : -1
                                onActivated: (index) => root._setValue(settingRow.modelData, settingRow._fact.enumValues[index])
                            }

                            QGCTextField {
                                Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 14
                                visible:                !settingRow._isBool && !settingRow._isEnum
                                text:                   String(settingRow._value ?? "")
                                numericValuesOnly:      true
                                showUnits:              true
                                unitsLabel:             settingRow._fact ? settingRow._fact.units : ""
                                validationError:        settingRow._bad
                                onTextEdited:           root._setValue(settingRow.modelData, text)
                            }
                        }
                    }
                }

                QGCButton {
                    text:       qsTr("Take from the Video page")
                    onClicked: {
                        root._values = VideoTemplates.currentVideoSettings()
                        root._message = qsTr("Taken from the video settings of this computer. Press Save to keep them in the template.")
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
                    text:               qsTr("Delete template")
                    enabled:            root._originalName !== ""
                    textColor:          qgcPal.warningText
                    onClicked: confirmFactory.open({
                        title:      qsTr("Delete Video Template"),
                        message:    qsTr("Delete the video template \"%1\"? Links that use it keep the video settings as they are.").arg(root._originalName),
                        action:     function () { root._delete() }
                    })
                }
                Item { Layout.fillWidth: true }
                QGCButton {
                    text:               qsTr("Cancel")
                    onClicked:          root._select(root._originalName)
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
