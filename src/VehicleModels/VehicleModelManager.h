#pragma once

#include "MAVLinkLib.h"

#include <QtCore/QHash>
#include <QtCore/QJsonArray>
#include <QtCore/QLoggingCategory>
#include <QtCore/QObject>
#include <QtCore/QTimer>
#include <QtCore/QPointer>
#include <QtCore/QStringList>
#include <QtCore/QVariantList>
#include <QtCore/QVariantMap>
#include <QtQmlIntegration/QtQmlIntegration>

#include "Vehicle.h"

class LinkConfiguration;

class Joystick;

Q_DECLARE_LOGGING_CATEGORY(VehicleModelManagerLog)


/// Stores per-vehicle profiles ("models"): the cameras on board and the on-screen buttons that drive servo
/// or relay outputs. Models are plain maps so the settings page can edit a copy and save it back whole:
///
///     { name, room, cameras: [{ type, name, ip, user, password, mainUrl, secondaryUrl, audio, trustSelfSigned }],
///             buttons: [{ name, onName, mode, resetOnDisarm, restoreOnArm, functions: [{ channel, kind: "pwm"|"gpio", value }] }
///                       or the speed button of RcSpeedButton],
///             motorTelemetry: { enabled, leftEsc, rightEsc, showTemperature, tempWarn, tempCrit, currentWarn, currentCrit },
///             battery: { enabled, emptyVoltage, fullVoltage },
///             speed: { source: "gps"|"motors"|"rc", kmhPer1000Rpm, throttleChannel, maxKmh } }
///
/// resetOnDisarm: when the vehicle disarms, the button's PWM outputs go to 1000 and its relays to 0, and the button
/// shows that (off, or the value of 1000 of a several-value button). restoreOnArm: when it arms again, a switch or
/// several-value button goes back to what it had before the disarm, unless it was used meanwhile.
///
/// onName, when set, is what a switch button shows while on (name: while off), e.g. "Day" / "Thermal". A switch
/// button with a relay (gpio) function shows what the vehicle reports for that relay (RELAY_STATUS), so it stays
/// right after a reconnection or a command that did not arrive.
///
/// battery, when enabled, sets the charge shown on the main screen from the voltage (empty = 0 %, full = 100 %) in
/// place of the values entered in the battery menu.
///
/// speed is where the speed on the main screen comes from: with source "motors" it is worked out from the motor
/// revolutions of the ESC telemetry (kmhPer1000Rpm km/h at 1000 rpm) instead of taken from GPS, which can be jammed
/// or spoofed. With source "rc" it is estimated from the RC channel throttleChannel: maxKmh at its full stroke, in
/// proportion below, for a vehicle that reports neither.
///
/// room is the room scope the model belongs to (see RoomScope): the lists and the editor show the models of the
/// current scope only, and names are unique within a scope.
///
/// Camera passwords and stream URLs (which embed the credentials) are encrypted on disk, see SecretProtector.
class VehicleModelManager : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QVariantList models      READ models         NOTIFY modelsChanged)
    Q_PROPERTY(QStringList  modelNames  READ modelNames     NOTIFY modelsChanged)
    Q_PROPERTY(QStringList  cameraTypes READ cameraTypes    CONSTANT)
    Q_PROPERTY(QVariantMap  activeModel READ activeModel    NOTIFY activeModelChanged)
    /// Cameras of the active model with their display state: [{ name, enabled, main }]
    Q_PROPERTY(QVariantList cameraStates        READ cameraStates       NOTIFY cameraStatesChanged)
    /// Camera index shown by each auxiliary video item, -1 for an unused item
    Q_PROPERTY(QList<int>   auxiliaryCameras    READ auxiliaryCameras   NOTIFY cameraStatesChanged)
    /// Per camera of the active model, the video receiver playing it ("videoContent", "auxVideo1", "auxVideo2"),
    /// empty if none. A camera keeps its receiver while it is shown, large or small, so moving it to the main
    /// video only moves its picture (VideoManager::videoItem) and is instant.
    Q_PROPERTY(QStringList  cameraStreams       READ cameraStreams      NOTIFY cameraStreamsChanged)
    /// The receiver playing the main camera, whose picture the main video shows
    Q_PROPERTY(QString      mainStream          READ mainStream         NOTIFY cameraStreamsChanged)
    /// true: every camera plays its secondary (SD) stream instead of the main (HD) one
    /// On/off state of each button of the active model, by index
    Q_PROPERTY(QVariantList buttonStates        READ buttonStates       NOTIFY buttonStatesChanged)
    /// Value chosen on each button of the active model that has several values ("steps" mode), by index: the
    /// position of the value the vehicle reports on its output, else the one last chosen here; -1 while unknown
    Q_PROPERTY(QVariantList buttonSteps         READ buttonSteps        NOTIFY buttonStatesChanged)
    Q_PROPERTY(bool         secondaryStream     READ secondaryStream    WRITE setSecondaryStream NOTIFY secondaryStreamChanged)
    /// true from a change of the main picture (HD/SD, another camera) until the new stream shows its
    /// first frame; the screen keeps the previous picture meanwhile instead of going black
    Q_PROPERTY(bool         switchingStream     READ switchingStream    NOTIFY switchingStreamChanged)
    /// Digital zoom of the main picture on the screen, 1 to maxPictureZoom; neither the camera nor a recording knows
    /// of it. Back to 1, or to where the joystick's zoom knob is, with another main camera or vehicle.
    Q_PROPERTY(double       pictureZoom         READ pictureZoom        WRITE setPictureZoom NOTIFY pictureZoomChanged)
    Q_PROPERTY(double       maxPictureZoom      READ maxPictureZoom     CONSTANT)

public:
    explicit VehicleModelManager(QObject *parent = nullptr);

    QVariantList models() const { return _models; }
    QVariantList buttonStates() const { return _buttonStates; }
    QVariantList buttonSteps() const { return _buttonSteps; }
    QStringList modelNames() const;
    QStringList cameraTypes() const;

    /// Model selected in the link configuration of the active vehicle's primary link, empty if none.
    QVariantMap activeModel() const { return _activeModel; }

    QVariantList cameraStates() const;
    QList<int> auxiliaryCameras() const;
    QStringList cameraStreams() const;
    QString mainStream() const;
    bool secondaryStream() const { return _secondaryStream; }
    bool switchingStream() const { return _switchingStream; }
    double pictureZoom() const { return _pictureZoom; }
    void setPictureZoom(double zoom);
    static constexpr double maxPictureZoom() { return 3.0; }
    void setSecondaryStream(bool secondaryStream);

    /// Shows or hides a camera. The main camera cannot be hidden.
    Q_INVOKABLE void setCameraEnabled(int cameraIndex, bool enabled);
    /// Moves a camera to the main video; the previous main camera takes an auxiliary item.
    Q_INVOKABLE void setMainCamera(int cameraIndex);
    /// The camera the operator's microphone goes to: the main camera if it has a speaker enabled, else the first
    /// camera that has one; an empty map if none does
    Q_INVOKABLE QVariantMap microphoneCamera() const;

    /// Number of auxiliary video items in the fly view
    static constexpr int kAuxiliaryCameraCount = 2;

    /// Sends every output of a model button to the active vehicle: a servo PWM value or a relay state.
    /// Switches the active model's button on or off, sending its on or off values.
    Q_INVOKABLE void toggleButton(int buttonIndex);
    /// "steps" buttons: sends the value at the given position (0-based) of every function of the button.
    /// "rcSpeed" buttons: from now on the sticks are sent with the speed at that position (see RcSpeedButton).
    Q_INVOKABLE void selectStep(int buttonIndex, int step);
    /// "momentary" buttons: the on value goes out while the button is held, the off value when it is released
    Q_INVOKABLE void pressButton(int buttonIndex);
    Q_INVOKABLE void releaseButton(int buttonIndex);

    /// @return the named model of the current room scope (see RoomScope), or a room vehicle's model ("room:<id>"),
    /// or an empty map
    Q_INVOKABLE QVariantMap model(const QString &name) const;
    /// The model a link refers to: the one of that name in the link's room, else any of that name
    QVariantMap modelForLink(const QString &name, const QString &room) const;
    /// Whether camera passwords or addresses of the model were saved on another computer and cannot be read here
    static bool hasUnreadableSecrets(const QVariantMap &model);
    /// Copies a model into another room scope unless one of that name is there already (a link moved to that room
    /// keeps its model). @return an empty string on success, otherwise a message for the user
    Q_INVOKABLE QString copyModelToRoom(const QString &name, const QString &fromRoom, const QString &toRoom);

    ~VehicleModelManager() override { if (_instance == this) { _instance = nullptr; } }

    /// The instance QML created, nullptr before that
    static VehicleModelManager *instance() { return _instance; }

    /// Models of the vehicles received from a room, keyed by the name their links use ("room:<id>").
    /// They are looked up like the user's own models but never saved or listed.
    void setRoomModels(const QVariantMap &models);
    /// NX: a model received with a room vehicle from the hub, kept among the models of @p room under its own name:
    /// added, or replacing that room's model of that name when it differs. @p previous: the model the vehicle's link
    /// had; renamed by the admin who published it, it takes the new name instead of staying beside a copy (unless
    /// another link uses it). Returns its name, empty when it has none.
    QString adoptRoomModel(const QVariantMap &model, const QString &room, const QString &previous = QString());

    /// Adds a model, or replaces the one called originalName (which may differ from the new name): a renamed model
    /// stays one model, and the links that use it follow the new name.
    /// @return an empty string on success, otherwise a message for the user
    Q_INVOKABLE QString saveModel(const QString &originalName, const QVariantMap &model);

    Q_INVOKABLE void deleteModel(const QString &name);

    /// Moves a model in the list; the order is stored with the models.
    Q_INVOKABLE void moveModel(int from, int to);

    /// RTSP URLs for a known camera type.
    /// @return { mainUrl, secondaryUrl }, both empty for the generic type
    Q_INVOKABLE QVariantMap cameraUrls(const QString &type, const QString &ip, const QString &user,
                                       const QString &password) const;

    /// True for a stream address entered by hand (SRT, a MediaMTX path, another port), which the
    /// settings page keeps instead of regenerating it from the camera type, IP and login.
    Q_INVOKABLE bool isCustomCameraUrl(const QString &url) const;

    /// Imports every model from a file in the exchange format (see exportModel). A model whose name is
    /// already taken is imported under a numbered name rather than replacing the existing one.
    /// @return a message for the user describing the outcome
    Q_INVOKABLE QString importModels(const QString &filePath);

    /// Writes one model to a JSON file in the exchange format, which keeps the field names of the files
    /// QGC Nova writes so models can move between the two. Camera passwords are written as plain text.
    /// @return an empty string on success, otherwise a message for the user
    Q_INVOKABLE QString exportModel(const QString &name, const QString &filePath) const;

signals:
    void modelsChanged();
    void activeModelChanged();
    void cameraStatesChanged();
    void cameraStreamsChanged();
    void secondaryStreamChanged();
    void switchingStreamChanged();
    void pictureZoomChanged();
    void buttonStatesChanged();
    /// Something about the model does not work on this vehicle; for the user
    void problem(const QString &text);
    /// The joystick button assigned to talking through the camera went down or up
    void talkButton(bool down);

private slots:
    void _activeVehicleChanged(Vehicle *vehicle);
    void _updateActiveModel();
    void _decodingChanged();
    void _activeJoystickChanged(Joystick *joystick);
    void _joystickModelButton(int buttonIndex, bool down);
    void _servoOutputsChanged(const QVector<int> &values);
    void _mavlinkMessageReceived(const mavlink_message_t &message);
    /// Switch buttons with a relay follow the relays the vehicle reports (bit n: relay n, as DO_SET_RELAY param1)
    void _relayStatus(quint16 on, quint16 present);
    void _armedChanged(bool armed);

private:
    int _indexOf(const QString &name, const QString &room) const;
    QString _uniqueName(const QString &name, const QString &room) const;
    /// A model of @p scope renamed: the links that used it by the old name take the new one
    void _renameInLinks(const QString &from, const QString &to, const QString &scope);
    QVariantList _activeCameras() const;
    QString _cameraUri(int cameraIndex) const;
    /// Says which WebRTC servers of the active cameras are trusted without a check of their certificate. Returns the
    /// addresses of running streams for which that changed.
    QStringList _trustStreams();
    void _applyCameraStreams();
    /// Gives each shown camera a receiver, keeping the ones cameras already have
    void _assignStreams();
    static QString _streamName(int receiverIndex);
    void _beginStreamSwitch();
    void _endStreamSwitch();
    void _sendFunction(const QVariantMap &function, int value);
    void _restoreButtonsOnArm();
    LinkConfiguration *_activeLinkConfig() const;
    /// Shows the speed chosen on each "rcSpeed" button and limits the sticks of the active vehicle by it
    void _applyRcSpeeds();
    void _setButtonState(int buttonIndex, bool on, int step);
    void _load();
    bool _save() const;
    QString _filePath() const;

    QVariantList _models;
    QString _scope;                     ///< Room scope the lists were last given for
    QVariantMap _roomModels;
    static VehicleModelManager *_instance;
    QVariantMap _activeModel;
    QPointer<Vehicle> _activeVehicle;
    QPointer<Joystick> _joystick;
    QList<bool> _cameraEnabled;         ///< Per camera of the active model
    int _mainCameraIndex = 0;
    /// Camera played by each video receiver: [videoContent, auxVideo1, auxVideo2]; -1 for none
    QList<int> _streamCameras = QList<int>(1 + kAuxiliaryCameraCount, -1);
    /// URI last given to each receiver, in the same order
    QStringList _streamUris = QStringList(1 + kAuxiliaryCameraCount, QString());
    bool _secondaryStream = false;
    bool _switchingStream = false;
    void _resetPictureZoom();
    double _pictureZoom = 1.0;
    double _pictureZoomKnob = -1.0;     ///< Position of the joystick's zoom knob, 0 to 1; -1 without one
    static constexpr double kPictureZoomStep = 0.5; ///< One press of a joystick button
    bool _switchSawStop = false;        ///< The old picture has stopped; the next start ends the switch
    QTimer _switchTimer;                ///< Gives up waiting for the new stream
    QVariantList _buttonSteps;          ///< Per button of the active model: position in "steps" mode, -1 unknown
    QVariantList _buttonStates;         ///< Per button of the active model: switched on
    struct DisarmedButton {
        bool on = false;
        int step = -1;
    };
    /// Per restoreOnArm button: what it had when the vehicle disarmed; dropped when the button is used before the arm
    QHash<int, DisarmedButton> _disarmedButtons;
    QHash<int, qint64> _stepChosenAt;   ///< Per "steps" button: when a value was chosen here (ms since epoch)
    QList<int> _undrivenChannels;       ///< Channels of "rcSpeed" buttons the user was told have no stick
    QHash<int, qint64> _toggledAt;      ///< Per switch button: when it was switched here (ms since epoch)

    /// A reported output this close to a step value counts as that step (microseconds)
    static constexpr int kStepTolerance = 40;
    /// After a value is chosen here the vehicle needs a moment to report it; older reports are ignored meanwhile
    static constexpr int kStepReportDelayMs = 1500;
    /// What the outputs of a resetOnDisarm button go to when the vehicle disarms
    static constexpr int kDisarmPwmValue = 1000;
    static constexpr int kDisarmRelayValue = 0;
};
