#include "VehicleModelManager.h"
#include "AdminWatch.h"
#include "Fact.h"
#include "Joystick.h"
#include "JoystickManager.h"
#include "LinkConfiguration.h"
#include "LinkInterface.h"
#include "LinkManager.h"
#include "MultiVehicleManager.h"
#include "ParameterManager.h"
#include "QGCLoggingCategory.h"
#include "RcSpeedButton.h"
#include "RoomScope.h"
#include "SecretProtector.h"
#include "SettingsManager.h"
#include "UdpRcStream.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"
#include "VideoManager.h"
#include "VideoSettings.h"
#include "WebRtcTrust.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QSaveFile>
#include <QtCore/QStandardPaths>
#include <QtCore/QUrl>

#include <algorithm>
#include <utility>

QGC_LOGGING_CATEGORY(VehicleModelManagerLog, "VehicleModels.VehicleModelManager")

namespace {

constexpr const char *kFileName = "VehicleModels.json";
constexpr const char *kModelsKey = "models";
constexpr const char *kNameKey = "name";
constexpr const char *kCamerasKey = "cameras";
constexpr const char *kPasswordKey = "password";
constexpr const char *kProtectedSuffix = "Protected";
/// In memory: the stored value of a secret camera field that cannot be read on this computer
constexpr const char *kUnreadableSuffix = "Unreadable";

struct CameraType {
    const char *name;
    const char *exchangeId;     ///< modelName in the exchange format
    const char *mainPath;
    const char *secondaryPath;
};

// Stream paths are the vendors' documented defaults; a camera with a changed channel layout needs the
// URLs edited by hand, which the settings page allows.
constexpr CameraType kCameraTypes[] = {
    {"Generic", "generic", "", ""},
    {"Dahua (DH-IPC-HFW2449T)", "dahua_hfw2449t", "/cam/realmonitor?channel=1&subtype=0", "/cam/realmonitor?channel=1&subtype=1"},
    {"Dahua (DH-IPC-HDW5541TM)", "dahua_hdw5541tm", "/cam/realmonitor?channel=1&subtype=0", "/cam/realmonitor?channel=1&subtype=1"},
    {"UNV (Ultra 265)", "unv_ultra_265", "/cam/realmonitor?channel=1&subtype=0", "/cam/realmonitor?channel=1&subtype=1"},
    {"Hikvision (DS-2CD)", "hikvision_ds2cd", "/Streaming/Channels/101", "/Streaming/Channels/102"},
    // Controlled through the board's own HTTPS API (CameraControl::_runTrgn); its RTSP addresses are entered by hand
    {"TRGN-Video", "trgn_video", "", ""},
};

/// Camera field: the certificate of its WebRTC server over https is not checked. Without it the boards that are known
/// to make their own certificate are trusted, and no other camera is.
constexpr const char *kTrustSelfSignedKey = "trustSelfSigned";

bool trustsSelfSigned(const QVariantMap &camera)
{
    const QVariant trust = camera.value(QLatin1String(kTrustSelfSignedKey));
    return trust.isValid() ? trust.toBool() : (camera.value(QStringLiteral("type")).toString() == QLatin1String("TRGN-Video"));
}

/// Only "unv_ultra_265" is a known identifier of the exchange format; the others are matched loosely so
/// files using a different spelling still land on the right camera type.
QString cameraTypeFromExchangeId(const QString &exchangeId)
{
    for (const CameraType &type : kCameraTypes) {
        if (exchangeId.compare(QLatin1String(type.exchangeId), Qt::CaseInsensitive) == 0) {
            return QString::fromLatin1(type.name);
        }
    }

    const QString id = exchangeId.toLower();
    if (id.contains(QLatin1String("5541"))) {
        return QString::fromLatin1(kCameraTypes[2].name);
    }
    if (id.contains(QLatin1String("dahua")) || id.contains(QLatin1String("2449"))) {
        return QString::fromLatin1(kCameraTypes[1].name);
    }
    if (id.contains(QLatin1String("unv"))) {
        return QString::fromLatin1(kCameraTypes[3].name);
    }
    if (id.contains(QLatin1String("hik"))) {
        return QString::fromLatin1(kCameraTypes[4].name);
    }
    if (id.contains(QLatin1String("trgn"))) {
        return QString::fromLatin1(kCameraTypes[5].name);
    }
    return QString::fromLatin1(kCameraTypes[0].name);
}

QString exchangeIdFromCameraType(const QString &typeName)
{
    for (const CameraType &type : kCameraTypes) {
        if (typeName == QLatin1String(type.name)) {
            return QString::fromLatin1(type.exchangeId);
        }
    }
    return QString::fromLatin1(kCameraTypes[0].exchangeId);
}

/// Value sent when a button is switched off and none is configured: the other end of the range.
int defaultOffValue(bool gpio, int onValue)
{
    if (gpio) {
        return (onValue == 0) ? 1 : 0;
    }
    return (onValue >= 1500) ? 1000 : 2000;
}

int functionOffValue(const QVariantMap &function)
{
    if (function.contains(QStringLiteral("offValue"))) {
        return function.value(QStringLiteral("offValue")).toInt();
    }
    return defaultOffValue(function.value(QStringLiteral("kind")).toString() == QLatin1String("gpio"),
                           function.value(QStringLiteral("value")).toInt());
}

/// A function writes its off value only when the model asks for it (a button may just ignore the release).
bool functionSendsOff(const QVariantMap &function)
{
    return function.value(QStringLiteral("sendOff"), true).toBool();
}

/// Values of a "steps" button (for example 1000, 1500, 2000 for three speeds): one segment each on screen; a
/// joystick button walks through them.
QList<int> functionSteps(const QVariantMap &function)
{
    QList<int> steps;
    const QVariantList values = function.value(QStringLiteral("steps")).toList();
    for (const QVariant &value : values) {
        steps.append(value.toInt());
    }
    return steps;
}

QString buttonMode(const QVariantMap &button)
{
    const QString mode = button.value(QStringLiteral("mode")).toString();
    if ((mode == QLatin1String("momentary")) || (mode == QLatin1String("steps")) || (mode == QLatin1String(RcSpeedButton::kMode))) {
        return mode;
    }
    return QStringLiteral("toggle");
}

/// Several segments on screen, one of them chosen
bool buttonHasSteps(const QVariantMap &button)
{
    return (buttonMode(button) == QLatin1String("steps")) || RcSpeedButton::isRcSpeed(button);
}

/// The keys only a speed button has, in the model and in the exchange file alike
const QStringList &rcSpeedKeys()
{
    static const QStringList keys = {QStringLiteral("moveChannel"), QStringLiteral("turnChannel"), QStringLiteral("turnLimited"),
                                     QStringLiteral("turnPercent"), QStringLiteral("speeds")};
    return keys;
}

int buttonStepCount(const QVariantMap &button)
{
    if (RcSpeedButton::isRcSpeed(button)) {
        return RcSpeedButton::speedCount(button);
    }
    int count = 0;
    const QVariantList functions = button.value(QStringLiteral("functions")).toList();
    for (const QVariant &functionVar : functions) {
        count = qMax(count, static_cast<int>(functionSteps(functionVar.toMap()).count()));
    }
    return count;
}

QVariantMap modelFromExchange(const QJsonObject &exchange)
{
    QVariantList cameras;
    const QJsonArray exchangeCameras = exchange.value(QLatin1String("camerasArray")).toArray();
    for (const QJsonValue &cameraValue : exchangeCameras) {
        const QJsonObject camera = cameraValue.toObject();
        QVariantMap modelCamera{
            {QStringLiteral("type"), cameraTypeFromExchangeId(camera.value(QLatin1String("modelName")).toString())},
            {QStringLiteral("name"), camera.value(QLatin1String("name")).toString()},
            {QStringLiteral("ip"), camera.value(QLatin1String("ip")).toString()},
            {QStringLiteral("user"), camera.value(QLatin1String("login")).toString()},
            {QStringLiteral("password"), camera.value(QLatin1String("password")).toString()},
            {QStringLiteral("mainUrl"), camera.value(QLatin1String("url")).toString()},
            {QStringLiteral("secondaryUrl"), camera.value(QLatin1String("secondaryUrl")).toString()},
            {QStringLiteral("audio"), camera.value(QLatin1String("audioEnabled")).toBool()},
            // NX only: files from Nova have no microphone
            {QStringLiteral("microphone"), camera.value(QLatin1String("microphoneEnabled")).toBool()},
            {QStringLiteral("talkUrl"), camera.value(QLatin1String("talkUrl")).toString()},
        };
        // NX only: the board API camera of a TRGN-Video camera, and the picture settings sent with day/night
        if (camera.contains(QLatin1String("trgnCameraId"))) {
            modelCamera.insert(QStringLiteral("trgnCameraId"), camera.value(QLatin1String("trgnCameraId")).toString());
        }
        // NX only: WebRTC over https with a certificate of the server's own making
        if (camera.contains(QLatin1String(kTrustSelfSignedKey))) {
            modelCamera.insert(QLatin1String(kTrustSelfSignedKey), camera.value(QLatin1String(kTrustSelfSignedKey)).toBool());
        }
        if (camera.contains(QLatin1String("imageFields"))) {
            modelCamera.insert(QStringLiteral("imageFields"),
                               camera.value(QLatin1String("imageFields")).toObject().toVariantMap());
        }
        cameras.append(modelCamera);
    }

    QVariantList buttons;
    const QJsonArray exchangeButtons = exchange.value(QLatin1String("buttonsArray")).toArray();
    for (const QJsonValue &buttonValue : exchangeButtons) {
        const QJsonObject button = buttonValue.toObject();
        QVariantList functions;
        const QJsonArray exchangeFunctions = button.value(QLatin1String("functionsArray")).toArray();
        for (const QJsonValue &functionValue : exchangeFunctions) {
            const QJsonObject function = functionValue.toObject();
            const QString signal = function.value(QLatin1String("signal")).toString();
            const bool gpio = signal.compare(QLatin1String("GPIO"), Qt::CaseInsensitive) == 0;
            // NX only: an RC channel instead of a servo output
            const bool rc = signal.compare(QLatin1String("RC"), Qt::CaseInsensitive) == 0;
            const int value = function.value(QLatin1String("value")).toInt();
            // Nova files have no off value; pick the opposite end of the range.
            const int offValue = function.contains(QLatin1String("offValue")) ? function.value(QLatin1String("offValue")).toInt()
                                                                              : defaultOffValue(gpio, value);
            QVariantList steps;
            const QJsonArray exchangeSteps = function.value(QLatin1String("steps")).toArray();
            for (const QJsonValue &step : exchangeSteps) {
                steps.append(step.toInt());
            }
            functions.append(QVariantMap{
                {QStringLiteral("channel"), function.value(QLatin1String("channel")).toInt()},
                {QStringLiteral("kind"), gpio ? QStringLiteral("gpio") : (rc ? QStringLiteral("rc") : QStringLiteral("pwm"))},
                {QStringLiteral("value"), value},
                {QStringLiteral("offValue"), offValue},
                {QStringLiteral("sendOff"), function.value(QLatin1String("sendOff")).toBool(true)},
                {QStringLiteral("steps"), steps},
            });
        }
        QVariantMap modelButton{
            {QStringLiteral("name"), button.value(QLatin1String("name")).toString()},
            // NX only
            {QStringLiteral("onName"), button.value(QLatin1String("onName")).toString()},
            {QStringLiteral("mode"), buttonMode(button.toVariantMap())},
            {QStringLiteral("resetOnDisarm"), button.value(QLatin1String("resetOnDisarm")).toBool()},
            {QStringLiteral("restoreOnArm"), button.value(QLatin1String("restoreOnArm")).toBool()},
            {QStringLiteral("functions"), functions},
        };
        if (RcSpeedButton::isRcSpeed(modelButton)) {
            for (const QString &key : rcSpeedKeys()) {
                modelButton.insert(key, button.value(key).toVariant());
            }
        }
        buttons.append(modelButton);
    }

    QVariantMap model{
        {QString::fromLatin1(kNameKey), exchange.value(QLatin1String("text")).toString().trimmed()},
        {QString::fromLatin1(kCamerasKey), cameras},
        {QStringLiteral("buttons"), buttons},
    };
    // NX only: files from Nova have no motor telemetry, battery, control, panel or speed block
    for (const QString &key :
         {QStringLiteral("motorTelemetry"), QStringLiteral("battery"), QStringLiteral("rcControl"), QStringLiteral("panel"),
          QStringLiteral("speed")}) {
        if (exchange.contains(key)) {
            model.insert(key, exchange.value(key).toObject().toVariantMap());
        }
    }
    return model;
}

QJsonObject modelToExchange(const QVariantMap &model)
{
    QJsonArray cameras;
    const QVariantList modelCameras = model.value(QLatin1String(kCamerasKey)).toList();
    for (const QVariant &cameraVar : modelCameras) {
        const QVariantMap camera = cameraVar.toMap();
        QJsonObject exchangeCamera{
            {QStringLiteral("modelName"), exchangeIdFromCameraType(camera.value(QStringLiteral("type")).toString())},
            {QStringLiteral("name"), camera.value(QStringLiteral("name")).toString()},
            {QStringLiteral("url"), camera.value(QStringLiteral("mainUrl")).toString()},
            {QStringLiteral("secondaryUrl"), camera.value(QStringLiteral("secondaryUrl")).toString()},
            {QStringLiteral("login"), camera.value(QStringLiteral("user")).toString()},
            {QStringLiteral("password"), camera.value(QLatin1String(kPasswordKey)).toString()},
            {QStringLiteral("ip"), camera.value(QStringLiteral("ip")).toString()},
            {QStringLiteral("audioEnabled"), camera.value(QStringLiteral("audio")).toBool()},
            {QStringLiteral("microphoneEnabled"), camera.value(QStringLiteral("microphone")).toBool()},
            {QStringLiteral("talkUrl"), camera.value(QStringLiteral("talkUrl")).toString()},
        };
        if (camera.contains(QStringLiteral("trgnCameraId"))) {
            exchangeCamera.insert(QStringLiteral("trgnCameraId"),
                                  camera.value(QStringLiteral("trgnCameraId")).toString());
        }
        if (camera.contains(QLatin1String(kTrustSelfSignedKey))) {
            exchangeCamera.insert(QLatin1String(kTrustSelfSignedKey), camera.value(QLatin1String(kTrustSelfSignedKey)).toBool());
        }
        if (camera.contains(QStringLiteral("imageFields"))) {
            exchangeCamera.insert(QStringLiteral("imageFields"),
                                  QJsonObject::fromVariantMap(camera.value(QStringLiteral("imageFields")).toMap()));
        }
        cameras.append(exchangeCamera);
    }

    QJsonArray buttons;
    const QVariantList modelButtons = model.value(QStringLiteral("buttons")).toList();
    for (const QVariant &buttonVar : modelButtons) {
        const QVariantMap button = buttonVar.toMap();
        QJsonArray functions;
        const QVariantList buttonFunctions = button.value(QStringLiteral("functions")).toList();
        for (const QVariant &functionVar : buttonFunctions) {
            const QVariantMap function = functionVar.toMap();
            const QString kind = function.value(QStringLiteral("kind")).toString();
            QJsonArray steps;
            for (const int step : functionSteps(function)) {
                steps.append(step);
            }
            functions.append(QJsonObject{
                {QStringLiteral("channel"), function.value(QStringLiteral("channel")).toInt()},
                {QStringLiteral("signal"), (kind == QLatin1String("gpio")) ? QStringLiteral("GPIO")
                                           : ((kind == QLatin1String("rc")) ? QStringLiteral("RC") : QStringLiteral("PWM"))},
                {QStringLiteral("value"), function.value(QStringLiteral("value")).toInt()},
                {QStringLiteral("offValue"), functionOffValue(function)},
                {QStringLiteral("sendOff"), functionSendsOff(function)},
                {QStringLiteral("steps"), steps},
            });
        }
        QJsonObject exchangeButton{
            {QStringLiteral("name"), button.value(QStringLiteral("name")).toString()},
            {QStringLiteral("onName"), button.value(QStringLiteral("onName")).toString()},
            {QStringLiteral("mode"), buttonMode(button)},
            {QStringLiteral("resetOnDisarm"), button.value(QStringLiteral("resetOnDisarm")).toBool()},
            {QStringLiteral("restoreOnArm"), button.value(QStringLiteral("restoreOnArm")).toBool()},
            {QStringLiteral("functionsArray"), functions},
        };
        if (RcSpeedButton::isRcSpeed(button)) {
            for (const QString &key : rcSpeedKeys()) {
                exchangeButton.insert(key, QJsonValue::fromVariant(button.value(key)));
            }
        }
        buttons.append(exchangeButton);
    }

    QJsonObject exchange{
        {QStringLiteral("text"), model.value(QLatin1String(kNameKey)).toString()},
        {QStringLiteral("camerasArray"), cameras},
        {QStringLiteral("buttonsArray"), buttons},
    };
    for (const QString &key :
         {QStringLiteral("motorTelemetry"), QStringLiteral("battery"), QStringLiteral("rcControl"), QStringLiteral("panel"),
          QStringLiteral("speed")}) {
        if (model.contains(key)) {
            exchange.insert(key, QJsonObject::fromVariantMap(model.value(key).toMap()));
        }
    }
    return exchange;
}

/// The secret camera fields. The stream and talk URLs count as secret because they embed the camera credentials.
const QStringList &cameraSecretKeys()
{
    static const QStringList keys = {
        QString::fromLatin1(kPasswordKey),
        QStringLiteral("mainUrl"),
        QStringLiteral("secondaryUrl"),
        QStringLiteral("talkUrl"),
    };
    return keys;
}

/// Swaps the secret camera fields between their in-memory and on-disk form. A field saved on another computer
/// (a copied settings folder) cannot be read here: it is empty in memory, with the stored value kept beside it
/// under the field name plus kUnreadableSuffix, and written back unchanged until it is entered again here.
QVariantList convertCameraSecrets(const QVariantList &cameras, bool forDisk)
{
    QVariantList converted;
    for (const QVariant &cameraVar : cameras) {
        QVariantMap camera = cameraVar.toMap();
        for (const QString &key : cameraSecretKeys()) {
            const QString protectedKey = key + QLatin1String(kProtectedSuffix);
            const QString unreadableKey = key + QLatin1String(kUnreadableSuffix);
            if (forDisk) {
                const QString value = camera.value(key).toString();
                const QString unreadable = camera.value(unreadableKey).toString();
                camera[protectedKey] = (value.isEmpty() && !unreadable.isEmpty()) ? unreadable : SecretProtector::protect(value);
                camera.remove(key);
                camera.remove(unreadableKey);
            } else {
                // An empty secret is stored empty, so a stored value that gives nothing was protected elsewhere
                const QString stored = camera.value(protectedKey).toString();
                const QString value = SecretProtector::unprotect(stored);
                camera[key] = value;
                if (value.isEmpty() && !stored.isEmpty()) {
                    camera[unreadableKey] = stored;
                }
                camera.remove(protectedKey);
            }
        }
        converted.append(camera);
    }
    return converted;
}

/// A secret entered again here replaces the one that could not be read
QVariantMap withoutResolvedSecrets(const QVariantMap &model)
{
    QVariantMap cleaned = model;
    QVariantList cameras;
    for (const QVariant &cameraVar : model.value(QLatin1String(kCamerasKey)).toList()) {
        QVariantMap camera = cameraVar.toMap();
        for (const QString &key : cameraSecretKeys()) {
            if (!camera.value(key).toString().isEmpty()) {
                camera.remove(key + QLatin1String(kUnreadableSuffix));
            }
        }
        cameras.append(camera);
    }
    if (model.contains(QLatin1String(kCamerasKey))) {
        cleaned[QLatin1String(kCamerasKey)] = cameras;
    }
    return cleaned;
}

} // namespace

VehicleModelManager *VehicleModelManager::_instance = nullptr;

VehicleModelManager::VehicleModelManager(QObject *parent)
    : QObject(parent)
{
    _instance = this;
    _load();

    (void) connect(MultiVehicleManager::instance(), &MultiVehicleManager::activeVehicleChanged,
                   this, &VehicleModelManager::_activeVehicleChanged);
    // The admin view shows the cameras of the watched vehicle's model
    (void) connect(AdminWatch::instance(), &AdminWatch::watchedConfigChanged, this,
                   &VehicleModelManager::_updateActiveModel);
    // Joystick buttons can be assigned to the model buttons and to the HD / SD switch
    (void) connect(JoystickManager::instance(), &JoystickManager::activeJoystickChanged,
                   this, &VehicleModelManager::_activeJoystickChanged);
    _activeJoystickChanged(JoystickManager::instance()->activeJoystick());
    (void) connect(this, &VehicleModelManager::modelsChanged, this, &VehicleModelManager::_updateActiveModel);
    // Each room has its own models: the lists change with the room the settings show
    _scope = RoomScope::current();
    RoomScope::notifyChanges(this, [this]() {
        const QString scope = RoomScope::current();
        if (scope != _scope) {
            _scope = scope;
            emit modelsChanged();
        }
    });
    // A high-definition stream can take a long time to start; after that the old picture is let go anyway.
    _switchTimer.setSingleShot(true);
    _switchTimer.setInterval(25000);
    (void) connect(&_switchTimer, &QTimer::timeout, this, &VehicleModelManager::_endStreamSwitch);
    _activeVehicleChanged(MultiVehicleManager::instance()->activeVehicle());
}

void VehicleModelManager::_activeVehicleChanged(Vehicle *vehicle)
{
    if (_activeVehicle) {
        (void) disconnect(_activeVehicle->vehicleLinkManager(), nullptr, this, nullptr);
        (void) disconnect(_activeVehicle->parameterManager(), nullptr, this, nullptr);
        (void) disconnect(_activeVehicle, &Vehicle::servoOutputsChanged, this, &VehicleModelManager::_servoOutputsChanged);
        (void) disconnect(_activeVehicle, &Vehicle::armedChanged, this, &VehicleModelManager::_armedChanged);
        (void) disconnect(_activeVehicle, &Vehicle::mavlinkMessageReceived, this, &VehicleModelManager::_mavlinkMessageReceived);
    }

    if (vehicle != _activeVehicle) {
        _resetPictureZoom();
    }
    _activeVehicle = vehicle;
    _disarmedButtons.clear();
    if (_activeVehicle) {
        (void) connect(_activeVehicle->vehicleLinkManager(), &VehicleLinkManager::primaryLinkChanged,
                       this, &VehicleModelManager::_updateActiveModel);
        // A button with several values shows the one the vehicle has on its output (e.g. 1500 after start)
        (void) connect(_activeVehicle, &Vehicle::servoOutputsChanged, this, &VehicleModelManager::_servoOutputsChanged);
        (void) connect(_activeVehicle, &Vehicle::armedChanged, this, &VehicleModelManager::_armedChanged);
        // A switch button with a relay shows the relay as the vehicle reports it
        (void) connect(_activeVehicle, &Vehicle::mavlinkMessageReceived, this, &VehicleModelManager::_mavlinkMessageReceived);
        // The parameters say which channels the sticks drive
        (void) connect(_activeVehicle->parameterManager(), &ParameterManager::parametersReadyChanged,
                       this, &VehicleModelManager::_applyRcSpeeds);
    }

    _undrivenChannels.clear();
    _updateActiveModel();
    // Also with the model of the vehicle before, for which the above does nothing
    _applyRcSpeeds();
}

LinkConfiguration *VehicleModelManager::_activeLinkConfig() const
{
    const SharedLinkInterfacePtr link = _activeVehicle ? _activeVehicle->vehicleLinkManager()->primaryLink().lock() : nullptr;
    return link ? link->linkConfiguration().get() : nullptr;
}

void VehicleModelManager::_applyRcSpeeds()
{
    const LinkConfiguration *const config = _activeLinkConfig();
    if (!config) {
        return;
    }
    const QVariantList buttons = _activeModel.value(QStringLiteral("buttons")).toList();
    for (int i = 0; i < buttons.count(); i++) {
        const QVariantMap button = buttons.at(i).toMap();
        if (!RcSpeedButton::isRcSpeed(button) || (RcSpeedButton::speedCount(button) < 1)) {
            continue;
        }
        const int speed = RcSpeedButton::chosenSpeed(i, button, config->rcSpeeds());
        if ((i >= _buttonSteps.count()) || (_buttonSteps.at(i).toInt() != speed)) {
            _setButtonState(i, speed != 0, speed);
        }
    }

    RcSpeedButton::Channels channels;
    const UdpRcSettings rc = UdpRcSettings::fromModel(_activeModel.value(QStringLiteral("rcControl")).toMap());
    if (rc.enabled) {
        // The UDP RC stream limits the sticks itself, by the channels of the model
        channels.throttle = rc.throttleChannel;
        channels.roll = rc.steerChannel;
    } else {
        ParameterManager *const parameters = _activeVehicle->parameterManager();
        const auto channel = [parameters](const QString &name) {
            return parameters->parameterExists(ParameterManager::defaultComponentId, name)
                       ? parameters->getParameter(ParameterManager::defaultComponentId, name)->rawValue().toInt() : 0;
        };
        channels.roll = channel(QStringLiteral("RCMAP_ROLL"));
        channels.pitch = channel(QStringLiteral("RCMAP_PITCH"));
        channels.throttle = channel(QStringLiteral("RCMAP_THROTTLE"));
        channels.yaw = channel(QStringLiteral("RCMAP_YAW"));
        // Some of them are still loading: as good as none
        if ((channels.roll < 1) || (channels.pitch < 1) || (channels.throttle < 1) || (channels.yaw < 1)) {
            channels = RcSpeedButton::Channels();
        }
    }
    const RcSpeedButton::Scales scales = RcSpeedButton::scales(buttons, config->rcSpeeds(), channels);
    _activeVehicle->setStickScales(scales.roll, scales.pitch, scales.yaw, scales.throttle);

    for (const int channel : scales.undriven) {
        if (!_undrivenChannels.contains(channel)) {
            _undrivenChannels.append(channel);
            emit problem(tr("Speed button: the sticks do not drive RC channel %1 of this vehicle, so nothing is limited there. "
                            "Check the channel numbers in the vehicle model.").arg(channel));
        }
    }
}

void VehicleModelManager::_updateActiveModel()
{
    QVariantMap activeModel;
    if (_activeVehicle) {
        const SharedLinkInterfacePtr link = _activeVehicle->vehicleLinkManager()->primaryLink().lock();
        if (link && link->linkConfiguration()) {
            activeModel = modelForLink(link->linkConfiguration()->vehicleModel(), link->linkConfiguration()->room());
        }
    } else if (const LinkConfiguration *const watched = AdminWatch::watchedConfig()) {
        activeModel = modelForLink(watched->vehicleModel(), watched->room());
    }

    if (activeModel == _activeModel) {
        return;
    }
    _activeModel = activeModel;
    // RC channels the previous model's buttons held go back to the RC receiver
    if (_activeVehicle) {
        _activeVehicle->releaseButtonRcChannels();
    }
    // A different vehicle starts with all its buttons shown as off, and no value of a several-value button chosen
    _buttonStates.clear();
    _buttonSteps.clear();
    _stepChosenAt.clear();
    _toggledAt.clear();
    _disarmedButtons.clear();
    emit activeModelChanged();
    emit buttonStatesChanged();
    _undrivenChannels.clear();
    _applyRcSpeeds();
    // A radio switch picking a several-value button's value applies its position to the new vehicle
    if (_joystick && _activeVehicle && !_activeModel.isEmpty()) {
        _joystick->resyncModelSteps();
    }

    _resetPictureZoom();
    _mainCameraIndex = 0;
    _cameraEnabled.clear();
    for (qsizetype i = 0; i < _activeCameras().count(); i++) {
        _cameraEnabled.append(true);
    }
    // Another model's cameras: every receiver gets its camera anew
    _streamCameras.fill(-1);
    emit cameraStatesChanged();
    _applyCameraStreams();
}

QVariantList VehicleModelManager::_activeCameras() const
{
    return _activeModel.value(QLatin1String(kCamerasKey)).toList();
}

QVariantList VehicleModelManager::cameraStates() const
{
    QVariantList states;
    const QVariantList cameras = _activeCameras();
    for (qsizetype i = 0; i < cameras.count(); i++) {
        states.append(QVariantMap{
            {QStringLiteral("name"), cameras.at(i).toMap().value(QLatin1String(kNameKey)).toString()},
            {QStringLiteral("enabled"), _cameraEnabled.value(i, true)},
            {QStringLiteral("main"), i == _mainCameraIndex},
        });
    }
    return states;
}

QList<int> VehicleModelManager::auxiliaryCameras() const
{
    QList<int> auxiliary;
    for (qsizetype i = 0; (i < _activeCameras().count()) && (auxiliary.count() < kAuxiliaryCameraCount); i++) {
        if ((i != _mainCameraIndex) && _cameraEnabled.value(i, true)) {
            auxiliary.append(static_cast<int>(i));
        }
    }
    while (auxiliary.count() < kAuxiliaryCameraCount) {
        auxiliary.append(-1);
    }
    return auxiliary;
}

void VehicleModelManager::setSecondaryStream(bool secondaryStream)
{
    if (secondaryStream == _secondaryStream) {
        return;
    }
    _secondaryStream = secondaryStream;
    emit secondaryStreamChanged();
    _applyCameraStreams();
}

void VehicleModelManager::setPictureZoom(double zoom)
{
    // Also takes care of a value that is not a number
    zoom = (zoom > 1.0) ? std::min(zoom, maxPictureZoom()) : 1.0;
    if (zoom == _pictureZoom) {
        return;
    }
    _pictureZoom = zoom;
    emit pictureZoomChanged();
}

void VehicleModelManager::_resetPictureZoom()
{
    // By way of 1, which also centres the picture again
    setPictureZoom(1.0);
    if (_pictureZoomKnob >= 0.0) {
        setPictureZoom(1.0 + (_pictureZoomKnob * (maxPictureZoom() - 1.0)));
    }
}

void VehicleModelManager::setCameraEnabled(int cameraIndex, bool enabled)
{
    if ((cameraIndex < 0) || (cameraIndex >= _cameraEnabled.count()) || (cameraIndex == _mainCameraIndex) ||
        (_cameraEnabled.at(cameraIndex) == enabled)) {
        return;
    }
    _cameraEnabled[cameraIndex] = enabled;
    emit cameraStatesChanged();
    _applyCameraStreams();
}

void VehicleModelManager::setMainCamera(int cameraIndex)
{
    if ((cameraIndex < 0) || (cameraIndex >= _cameraEnabled.count()) || (cameraIndex == _mainCameraIndex)) {
        return;
    }
    _resetPictureZoom();
    _mainCameraIndex = cameraIndex;
    _cameraEnabled[cameraIndex] = true;
    emit cameraStatesChanged();
    _applyCameraStreams();
}

QVariantMap VehicleModelManager::microphoneCamera() const
{
    const QVariantList cameras = _activeCameras();
    const auto hasMicrophone = [&cameras](int cameraIndex) {
        return cameras.value(cameraIndex).toMap().value(QStringLiteral("microphone")).toBool();
    };
    if (hasMicrophone(_mainCameraIndex)) {
        return cameras.value(_mainCameraIndex).toMap();
    }
    for (qsizetype i = 0; i < cameras.count(); i++) {
        if (hasMicrophone(static_cast<int>(i))) {
            return cameras.at(i).toMap();
        }
    }
    return QVariantMap();
}

QString VehicleModelManager::_cameraUri(int cameraIndex) const
{
    const QVariantMap camera = _activeCameras().value(cameraIndex).toMap();
    const QString mainUrl = camera.value(QStringLiteral("mainUrl")).toString();
    const QString secondaryUrl = camera.value(QStringLiteral("secondaryUrl")).toString();
    // A camera with only one stream configured keeps playing it in either mode.
    if (_secondaryStream) {
        return secondaryUrl.isEmpty() ? mainUrl : secondaryUrl;
    }
    return mainUrl.isEmpty() ? secondaryUrl : mainUrl;
}

QString VehicleModelManager::_streamName(int receiverIndex)
{
    return (receiverIndex == 0) ? QStringLiteral("videoContent") : QStringLiteral("auxVideo%1").arg(receiverIndex);
}

QStringList VehicleModelManager::cameraStreams() const
{
    QStringList streams;
    for (qsizetype i = 0; i < _activeCameras().count(); i++) {
        const int receiverIndex = static_cast<int>(_streamCameras.indexOf(static_cast<int>(i)));
        streams.append((receiverIndex < 0) ? QString() : _streamName(receiverIndex));
    }
    return streams;
}

QString VehicleModelManager::mainStream() const
{
    const int receiverIndex = static_cast<int>(_streamCameras.indexOf(_mainCameraIndex));
    return _streamName(qMax(0, receiverIndex));
}

void VehicleModelManager::_assignStreams()
{
    const int cameraCount = static_cast<int>(_activeCameras().count());

    // The main camera first, then the ones in the small windows
    QList<int> shown;
    if ((_mainCameraIndex >= 0) && (_mainCameraIndex < cameraCount)) {
        shown.append(_mainCameraIndex);
    }
    for (const int cameraIndex : auxiliaryCameras()) {
        if (cameraIndex >= 0) {
            shown.append(cameraIndex);
        }
    }

    // A camera no longer shown frees its receiver; the others keep theirs
    for (int &cameraIndex : _streamCameras) {
        if (!shown.contains(cameraIndex)) {
            cameraIndex = -1;
        }
    }
    for (const int cameraIndex : shown) {
        if (!_streamCameras.contains(cameraIndex)) {
            const int freeIndex = static_cast<int>(_streamCameras.indexOf(-1));
            if (freeIndex >= 0) {
                _streamCameras[freeIndex] = cameraIndex;
            }
        }
    }

    // The main receiver plays the stream of the video settings, which must not go empty while a camera is shown:
    // a camera from a small window moves there, the main camera only if it is the only one
    if ((_streamCameras.at(0) < 0) && !shown.isEmpty()) {
        int from = -1;
        for (int receiverIndex = 1; receiverIndex < _streamCameras.count(); receiverIndex++) {
            if ((_streamCameras.at(receiverIndex) >= 0) && ((from < 0) || (_streamCameras.at(receiverIndex) != _mainCameraIndex))) {
                from = receiverIndex;
            }
        }
        if (from > 0) {
            _streamCameras[0] = _streamCameras.at(from);
            _streamCameras[from] = -1;
        }
    }
}

QStringList VehicleModelManager::_trustStreams()
{
    QStringList trusted;
    const QVariantList cameras = _activeCameras();
    for (const QVariant &cameraVar : cameras) {
        const QVariantMap camera = cameraVar.toMap();
        if (trustsSelfSigned(camera)) {
            trusted << camera.value(QStringLiteral("mainUrl")).toString() << camera.value(QStringLiteral("secondaryUrl")).toString();
        }
    }

    QStringList changed;
    QList<bool> before;
    for (const QString &uri : std::as_const(_streamUris)) {
        before.append(WebRtcTrust::trusts(uri));
    }
    WebRtcTrust::setAddresses(trusted);
    for (qsizetype i = 0; i < _streamUris.count(); i++) {
        if (WebRtcTrust::trusts(_streamUris.at(i)) != before.at(i)) {
            changed.append(_streamUris.at(i));
        }
    }
    return changed;
}

void VehicleModelManager::_applyCameraStreams()
{
    // Before the streams start, which look it up as they connect
    const QStringList trustChanged = _trustStreams();

    // Without cameras in the model the user's own video settings are left alone.
    if (_activeCameras().isEmpty()) {
        for (int i = 0; i < kAuxiliaryCameraCount; i++) {
            VideoManager::instance()->setAuxiliaryVideo(i, QString(), false);
        }
        _streamCameras.fill(-1);
        _streamUris.fill(QString());
        VideoManager::instance()->setPrimaryStream(_streamName(0));
        emit cameraStreamsChanged();
        return;
    }

    const auto cameraHasAudio = [this](int cameraIndex) {
        return (cameraIndex >= 0) && _activeCameras().value(cameraIndex).toMap().value(QStringLiteral("audio")).toBool();
    };

    _assignStreams();
    const int mainReceiver = static_cast<int>(qMax<qsizetype>(0, _streamCameras.indexOf(_mainCameraIndex)));

    QStringList uris;
    for (const int cameraIndex : std::as_const(_streamCameras)) {
        uris.append((cameraIndex < 0) ? QString() : _cameraUri(cameraIndex));
    }
    // A new stream for the main camera: the last picture stays up until the new one starts
    if (!uris.at(mainReceiver).isEmpty() && (uris.at(mainReceiver) != _streamUris.at(mainReceiver)) &&
        VideoManager::instance()->decoding()) {
        _beginStreamSwitch();
    }

    // The main receiver plays the stream of the video settings. Changing the URL below restarts it, which then
    // picks the audio setting up by itself.
    VideoSettings *const videoSettings = SettingsManager::instance()->videoSettings();
    const QString mainUri = uris.at(0);
    const bool mainUrlChanges = !mainUri.isEmpty() && (videoSettings->rtspUrl()->rawValue().toString() != mainUri);
    VideoManager::instance()->setMainStreamAudio(cameraHasAudio(_streamCameras.at(0)), !mainUrlChanges);
    if (!mainUri.isEmpty()) {
        videoSettings->rtspUrl()->setRawValue(mainUri);
        videoSettings->videoSource()->setRawValue(VideoSettings::videoSourceRTSP);
    }
    for (int i = 0; i < kAuxiliaryCameraCount; i++) {
        const int cameraIndex = _streamCameras.at(i + 1);
        VideoManager::instance()->setAuxiliaryVideo(i, uris.at(i + 1), cameraHasAudio(cameraIndex));
    }
    // The same address with its certificate trusted now, or not any more
    for (qsizetype i = 0; i < uris.count(); i++) {
        if ((uris.at(i) == _streamUris.at(i)) && trustChanged.contains(uris.at(i))) {
            VideoManager::instance()->restartStream(uris.at(i));
        }
    }
    _streamUris = uris;

    VideoManager::instance()->setPrimaryStream(mainStream());
    // Also when only the main camera changed: QML moves the pictures by mainStream
    emit cameraStreamsChanged();
}

void VehicleModelManager::_beginStreamSwitch()
{
    // The old picture stops first and the new one starts afterwards; the switch ends at that start.
    _switchSawStop = false;
    (void) connect(VideoManager::instance(), &VideoManager::decodingChanged, this, &VehicleModelManager::_decodingChanged,
                   Qt::UniqueConnection);
    _switchTimer.start();
    if (!_switchingStream) {
        _switchingStream = true;
        emit switchingStreamChanged();
    }
}

void VehicleModelManager::_decodingChanged()
{
    if (!_switchingStream) {
        return;
    }
    if (!VideoManager::instance()->decoding()) {
        _switchSawStop = true;
    } else if (_switchSawStop) {
        _endStreamSwitch();
    }
}

void VehicleModelManager::_endStreamSwitch()
{
    _switchTimer.stop();
    _switchSawStop = false;
    if (_switchingStream) {
        _switchingStream = false;
        emit switchingStreamChanged();
    }
}

void VehicleModelManager::_sendFunction(const QVariantMap &function, int value)
{
    const QString kind = function.value(QStringLiteral("kind")).toString();
    if (kind == QLatin1String("rc")) {
        // An RC channel, as if from the TX12: held and repeated by the vehicle until another value or a new model
        _activeVehicle->setButtonRcChannel(function.value(QStringLiteral("channel")).toInt(), value);
        return;
    }
    const bool gpio = kind == QLatin1String("gpio");
    _activeVehicle->sendMavCommand(_activeVehicle->defaultComponentId(),
                                   gpio ? MAV_CMD_DO_SET_RELAY : MAV_CMD_DO_SET_SERVO,
                                   true,
                                   function.value(QStringLiteral("channel")).toFloat(),
                                   static_cast<float>(value));
}

void VehicleModelManager::_setButtonState(int buttonIndex, bool on, int step)
{
    while (_buttonStates.count() < (buttonIndex + 1)) {
        _buttonStates.append(false);
    }
    while (_buttonSteps.count() < (buttonIndex + 1)) {
        _buttonSteps.append(-1);
    }
    _buttonStates[buttonIndex] = on;
    _buttonSteps[buttonIndex] = step;
    emit buttonStatesChanged();
}

void VehicleModelManager::_activeJoystickChanged(Joystick *joystick)
{
    if (_joystick) {
        (void) disconnect(_joystick, nullptr, this, nullptr);
    }
    // Unplugged or changed with the talk button held
    emit talkButton(false);
    _pictureZoomKnob = -1.0;
    _joystick = joystick;
    if (!_joystick) {
        return;
    }
    (void) connect(_joystick, &Joystick::modelButton, this, &VehicleModelManager::_joystickModelButton);
    (void) connect(_joystick, &Joystick::modelButtonStep, this, &VehicleModelManager::selectStep);
    (void) connect(_joystick, &Joystick::toggleVideoQuality, this, [this]() { setSecondaryStream(!_secondaryStream); });
    (void) connect(_joystick, &Joystick::talk, this, &VehicleModelManager::talkButton);
    (void) connect(_joystick, &Joystick::stepPictureZoom, this, [this](int direction) {
        setPictureZoom(_pictureZoom + (direction * kPictureZoomStep));
    });
    (void) connect(_joystick, &Joystick::resetPictureZoom, this, [this]() { setPictureZoom(1.0); });
    // The knob, the mouse and the buttons: whichever was used last
    (void) connect(_joystick, &Joystick::pictureZoomKnob, this, [this](double position) {
        _pictureZoomKnob = position;
        setPictureZoom(1.0 + (std::max(position, 0.0) * (maxPictureZoom() - 1.0)));
    });
}

void VehicleModelManager::_joystickModelButton(int buttonIndex, bool down)
{
    // Each call only acts on the button mode it belongs to: a press-and-hold button follows the joystick
    // button, the others switch on the press.
    if (down) {
        pressButton(buttonIndex);
        toggleButton(buttonIndex);
    } else {
        releaseButton(buttonIndex);
    }
}

void VehicleModelManager::toggleButton(int buttonIndex)
{
    const QVariantList buttons = _activeModel.value(QStringLiteral("buttons")).toList();
    if (!_activeVehicle || (buttonIndex < 0) || (buttonIndex >= buttons.count())) {
        return;
    }

    const QVariantMap button = buttons.at(buttonIndex).toMap();
    const QString mode = buttonMode(button);
    if (mode == QLatin1String("momentary")) {
        return;     // driven by pressButton()/releaseButton()
    }
    // Used while disarmed: the arm keeps this choice
    _disarmedButtons.remove(buttonIndex);

    const QVariantList functions = button.value(QStringLiteral("functions")).toList();

    if (buttonHasSteps(button)) {
        // A joystick button walks to the next value; on screen each value has its own segment (selectStep)
        const int stepCount = buttonStepCount(button);
        if (stepCount < 1) {
            return;
        }
        const int current = (buttonIndex < _buttonSteps.count()) ? _buttonSteps.at(buttonIndex).toInt() : -1;
        selectStep(buttonIndex, (current + 1) % stepCount);
        return;
    }

    const bool on = !((buttonIndex < _buttonStates.count()) && _buttonStates.at(buttonIndex).toBool());
    // The vehicle's next relay report may still be from before this command
    _toggledAt[buttonIndex] = QDateTime::currentMSecsSinceEpoch();
    for (const QVariant &functionVar : functions) {
        const QVariantMap function = functionVar.toMap();
        if (on) {
            _sendFunction(function, function.value(QStringLiteral("value")).toInt());
        } else if (functionSendsOff(function)) {
            _sendFunction(function, functionOffValue(function));
        }
    }
    _setButtonState(buttonIndex, on, 0);
}

void VehicleModelManager::selectStep(int buttonIndex, int step)
{
    const QVariantList buttons = _activeModel.value(QStringLiteral("buttons")).toList();
    if (!_activeVehicle || (buttonIndex < 0) || (buttonIndex >= buttons.count())) {
        return;
    }
    const QVariantMap button = buttons.at(buttonIndex).toMap();
    if (!buttonHasSteps(button) || (step < 0) || (step >= buttonStepCount(button))) {
        return;
    }
    if (RcSpeedButton::isRcSpeed(button)) {
        if (LinkConfiguration *const config = _activeLinkConfig()) {
            config->setRcSpeed(RcSpeedButton::key(buttonIndex, button), step);
            _applyRcSpeeds();
        }
        return;
    }
    _disarmedButtons.remove(buttonIndex);
    const QVariantList functions = button.value(QStringLiteral("functions")).toList();
    for (const QVariant &functionVar : functions) {
        const QVariantMap function = functionVar.toMap();
        const QList<int> steps = functionSteps(function);
        if (!steps.isEmpty()) {
            _sendFunction(function, steps.at(qMin(step, static_cast<int>(steps.count()) - 1)));
        }
    }
    _stepChosenAt[buttonIndex] = QDateTime::currentMSecsSinceEpoch();
    _setButtonState(buttonIndex, step != 0, step);
}

void VehicleModelManager::_mavlinkMessageReceived(const mavlink_message_t &message)
{
    if (message.msgid != MAVLINK_MSG_ID_RELAY_STATUS) {
        return;
    }
    mavlink_relay_status_t status{};
    mavlink_msg_relay_status_decode(&message, &status);
    _relayStatus(status.on, status.present);
}

void VehicleModelManager::_relayStatus(quint16 on, quint16 present)
{
    const QVariantList buttons = _activeModel.value(QStringLiteral("buttons")).toList();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (int buttonIndex = 0; buttonIndex < buttons.count(); buttonIndex++) {
        const QVariantMap button = buttons.at(buttonIndex).toMap();
        if ((buttonMode(button) != QLatin1String("toggle")) || ((now - _toggledAt.value(buttonIndex, 0)) < kStepReportDelayMs)) {
            continue;
        }
        // The first relay of the button that the vehicle reports decides: on when it is at the button's on value
        const QVariantList functions = button.value(QStringLiteral("functions")).toList();
        for (const QVariant &functionVar : functions) {
            const QVariantMap function = functionVar.toMap();
            const int relay = function.value(QStringLiteral("channel")).toInt();
            if ((function.value(QStringLiteral("kind")).toString() != QLatin1String("gpio")) || (relay < 0) || (relay > 15) ||
                !(present & (1u << relay))) {
                continue;
            }
            const bool relayOn = (on & (1u << relay)) != 0;
            const bool buttonOn = relayOn == (function.value(QStringLiteral("value")).toInt() != 0);
            const bool shownOn = (buttonIndex < _buttonStates.count()) && _buttonStates.at(buttonIndex).toBool();
            if (buttonOn != shownOn) {
                _setButtonState(buttonIndex, buttonOn, 0);
            }
            break;
        }
    }
}

void VehicleModelManager::_servoOutputsChanged(const QVector<int> &values)
{
    // Each several-value button follows the first of its PWM outputs that the vehicle reports: the value
    // within kStepTolerance of a step lights that step, a value between steps lights none
    const QVariantList buttons = _activeModel.value(QStringLiteral("buttons")).toList();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    bool changed = false;
    for (int buttonIndex = 0; buttonIndex < buttons.count(); buttonIndex++) {
        const QVariantMap button = buttons.at(buttonIndex).toMap();
        if (buttonMode(button) != QLatin1String("steps")) {
            continue;
        }
        if ((now - _stepChosenAt.value(buttonIndex, 0)) < kStepReportDelayMs) {
            continue;
        }
        const QVariantList functions = button.value(QStringLiteral("functions")).toList();
        for (const QVariant &functionVar : functions) {
            const QVariantMap function = functionVar.toMap();
            const int channel = function.value(QStringLiteral("channel")).toInt();
            const QList<int> steps = functionSteps(function);
            // Only servo outputs are reported back; an RC channel keeps the value chosen here
            const QString kind = function.value(QStringLiteral("kind")).toString();
            if ((kind == QLatin1String("gpio")) || (kind == QLatin1String("rc")) || steps.isEmpty() ||
                (channel < 1) || (channel > values.count()) || (values.at(channel - 1) < 0)) {
                continue;
            }
            const int output = values.at(channel - 1);
            int step = -1;
            int distance = kStepTolerance + 1;
            for (int i = 0; i < steps.count(); i++) {
                if (qAbs(steps.at(i) - output) < distance) {
                    distance = qAbs(steps.at(i) - output);
                    step = i;
                }
            }
            while (_buttonSteps.count() < (buttonIndex + 1)) {
                _buttonSteps.append(-1);
            }
            while (_buttonStates.count() < (buttonIndex + 1)) {
                _buttonStates.append(false);
            }
            if (_buttonSteps.at(buttonIndex).toInt() != step) {
                _buttonSteps[buttonIndex] = step;
                _buttonStates[buttonIndex] = step > 0;
                changed = true;
            }
            break;
        }
    }
    if (changed) {
        emit buttonStatesChanged();
    }
}

void VehicleModelManager::_armedChanged(bool armed)
{
    if (!_activeVehicle) {
        return;
    }
    if (armed) {
        _restoreButtonsOnArm();
        return;
    }
    const QVariantList buttons = _activeModel.value(QStringLiteral("buttons")).toList();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (int buttonIndex = 0; buttonIndex < buttons.count(); buttonIndex++) {
        const QVariantMap button = buttons.at(buttonIndex).toMap();
        if (!button.value(QStringLiteral("resetOnDisarm")).toBool() || RcSpeedButton::isRcSpeed(button)) {
            continue;
        }
        if (button.value(QStringLiteral("restoreOnArm")).toBool() && (buttonMode(button) != QLatin1String("momentary"))) {
            DisarmedButton before;
            before.on = (buttonIndex < _buttonStates.count()) && _buttonStates.at(buttonIndex).toBool();
            before.step = (buttonIndex < _buttonSteps.count()) ? _buttonSteps.at(buttonIndex).toInt() : -1;
            _disarmedButtons.insert(buttonIndex, before);
        }
        // A several-value button lights its value of 1000, if it has one
        int step = -1;
        const QVariantList functions = button.value(QStringLiteral("functions")).toList();
        for (const QVariant &functionVar : functions) {
            const QVariantMap function = functionVar.toMap();
            const bool gpio = function.value(QStringLiteral("kind")).toString() == QLatin1String("gpio");
            _sendFunction(function, gpio ? kDisarmRelayValue : kDisarmPwmValue);
            if (!gpio && (step < 0)) {
                step = static_cast<int>(functionSteps(function).indexOf(kDisarmPwmValue));
            }
        }
        if (buttonMode(button) == QLatin1String("steps")) {
            // The output report that follows shows the new value; until then the vehicle may still report the old one
            _stepChosenAt[buttonIndex] = now;
            _setButtonState(buttonIndex, step > 0, step);
        } else {
            _setButtonState(buttonIndex, false, 0);
        }
    }
}

void VehicleModelManager::_restoreButtonsOnArm()
{
    const QHash<int, DisarmedButton> disarmed = std::exchange(_disarmedButtons, {});
    const QVariantList buttons = _activeModel.value(QStringLiteral("buttons")).toList();
    for (auto it = disarmed.cbegin(); it != disarmed.cend(); ++it) {
        const int buttonIndex = it.key();
        if (buttonIndex >= buttons.count()) {
            continue;
        }
        const QVariantMap button = buttons.at(buttonIndex).toMap();
        if (buttonMode(button) == QLatin1String("steps")) {
            // A value the vehicle never reported is not known, so nothing is sent
            if (it->step >= 0) {
                selectStep(buttonIndex, it->step);
            }
            continue;
        }
        const QVariantList functions = button.value(QStringLiteral("functions")).toList();
        for (const QVariant &functionVar : functions) {
            const QVariantMap function = functionVar.toMap();
            if (it->on) {
                _sendFunction(function, function.value(QStringLiteral("value")).toInt());
            } else if (functionSendsOff(function)) {
                _sendFunction(function, functionOffValue(function));
            }
        }
        _setButtonState(buttonIndex, it->on, 0);
    }
}

void VehicleModelManager::pressButton(int buttonIndex)
{
    const QVariantList buttons = _activeModel.value(QStringLiteral("buttons")).toList();
    if (!_activeVehicle || (buttonIndex < 0) || (buttonIndex >= buttons.count())) {
        return;
    }
    const QVariantMap button = buttons.at(buttonIndex).toMap();
    if (buttonMode(button) != QLatin1String("momentary")) {
        return;
    }
    const QVariantList functions = button.value(QStringLiteral("functions")).toList();
    for (const QVariant &functionVar : functions) {
        const QVariantMap function = functionVar.toMap();
        _sendFunction(function, function.value(QStringLiteral("value")).toInt());
    }
    _setButtonState(buttonIndex, true, 0);
}

void VehicleModelManager::releaseButton(int buttonIndex)
{
    const QVariantList buttons = _activeModel.value(QStringLiteral("buttons")).toList();
    if (!_activeVehicle || (buttonIndex < 0) || (buttonIndex >= buttons.count())) {
        return;
    }
    const QVariantMap button = buttons.at(buttonIndex).toMap();
    if ((buttonMode(button) != QLatin1String("momentary"))
        || !((buttonIndex < _buttonStates.count()) && _buttonStates.at(buttonIndex).toBool())) {
        return;
    }
    const QVariantList functions = button.value(QStringLiteral("functions")).toList();
    for (const QVariant &functionVar : functions) {
        const QVariantMap function = functionVar.toMap();
        if (functionSendsOff(function)) {
            _sendFunction(function, functionOffValue(function));
        }
    }
    _setButtonState(buttonIndex, false, 0);
}

QStringList VehicleModelManager::modelNames() const
{
    QStringList names;
    const QString scope = RoomScope::current();
    for (const QVariant &modelVar : _models) {
        const QVariantMap model = modelVar.toMap();
        if (model.value(QLatin1String(RoomScope::kRoomKey)).toString() == scope) {
            names.append(model.value(kNameKey).toString());
        }
    }
    return names;
}

QStringList VehicleModelManager::cameraTypes() const
{
    QStringList types;
    for (const CameraType &type : kCameraTypes) {
        types.append(QString::fromLatin1(type.name));
    }
    return types;
}

QVariantMap VehicleModelManager::model(const QString &name) const
{
    const int index = _indexOf(name, RoomScope::current());
    if (index < 0) {
        return _roomModels.value(name).toMap();
    }
    return _models.at(index).toMap();
}

bool VehicleModelManager::hasUnreadableSecrets(const QVariantMap &model)
{
    for (const QVariant &cameraVar : model.value(QLatin1String(kCamerasKey)).toList()) {
        const QVariantMap camera = cameraVar.toMap();
        for (const QString &key : cameraSecretKeys()) {
            if (camera.contains(key + QLatin1String(kUnreadableSuffix))) {
                return true;
            }
        }
    }
    return false;
}

QVariantMap VehicleModelManager::modelForLink(const QString &name, const QString &room) const
{
    if (name.startsWith(QLatin1String("room:"))) {
        return _roomModels.value(name).toMap();
    }
    int index = _indexOf(name, room);
    // A link whose room has no model of that name (e.g. moved by an older version) still finds one
    for (int i = 0; (index < 0) && (i < _models.count()); i++) {
        if (!name.isEmpty() && (_models.at(i).toMap().value(kNameKey).toString() == name)) {
            index = i;
        }
    }
    return (index < 0) ? QVariantMap() : _models.at(index).toMap();
}

QString VehicleModelManager::copyModelToRoom(const QString &name, const QString &fromRoom, const QString &toRoom)
{
    if ((fromRoom == toRoom) || (_indexOf(name, toRoom) >= 0)) {
        return QString();
    }
    const int index = _indexOf(name, fromRoom);
    if (index < 0) {
        return QString();
    }
    QVariantMap copy = _models.at(index).toMap();
    copy[QLatin1String(RoomScope::kRoomKey)] = toRoom;
    _models.append(copy);
    if (!_save()) {
        _models.removeLast();
        return tr("Could not write the vehicle models file.");
    }
    emit modelsChanged();
    return QString();
}

void VehicleModelManager::setRoomModels(const QVariantMap &models)
{
    if (models == _roomModels) {
        return;
    }
    _roomModels = models;
    _updateActiveModel();
}

QString VehicleModelManager::adoptRoomModel(const QVariantMap &model, const QString &room, const QString &previous)
{
    const QString name = model.value(kNameKey).toString().trimmed();
    if (name.isEmpty()) {
        return QString();
    }
    QVariantMap stored = model;
    stored[kNameKey] = name;
    stored[QLatin1String(RoomScope::kRoomKey)] = room;

    int index = _indexOf(name, room);
    // Renamed where it was published: the vehicle's model takes the new name, unless another link of the room uses it
    if ((index < 0) && !previous.isEmpty() && (previous != name) && LinkManager::instance()) {
        int users = 0;
        for (const SharedLinkConfigurationPtr &config : LinkManager::instance()->linkConfigurationList()) {
            if (config && (config->room() == room) && (config->vehicleModel() == previous)) {
                users++;
            }
        }
        if (users <= 1) {
            index = _indexOf(previous, room);
        }
    }
    // Compared as JSON: numbers read from the hub are doubles, the stored ones may be integers
    if ((index >= 0) && (QJsonObject::fromVariantMap(_models.at(index).toMap()) == QJsonObject::fromVariantMap(stored))) {
        return name;
    }
    const QVariantList before = _models;
    const QString storedName = (index >= 0) ? _models.at(index).toMap().value(kNameKey).toString() : QString();
    if (index >= 0) {
        _models[index] = stored;
    } else {
        _models.append(stored);
    }
    if (!_save()) {
        _models = before;
        qCWarning(VehicleModelManagerLog) << "Could not store model" << name << "of a room vehicle";
        return storedName;
    }
    emit modelsChanged();
    return name;
}

QString VehicleModelManager::saveModel(const QString &originalName, const QVariantMap &model)
{
    const QString name = model.value(kNameKey).toString().trimmed();
    if (name.isEmpty()) {
        return tr("Enter a model name.");
    }

    // A UDP RC model drives a vehicle: settings that cannot be used (or that would send arm + Auto) are not stored
    const UdpRcSettings rc = UdpRcSettings::fromModel(model.value(QStringLiteral("rcControl")).toMap());
    if (rc.enabled && !rc.problem().isEmpty()) {
        return tr("Control: %1.").arg(rc.problem());
    }

    const QString scope = RoomScope::current();
    const int originalIndex = _indexOf(originalName, scope);
    const int nameIndex = _indexOf(name, scope);
    if ((nameIndex >= 0) && (nameIndex != originalIndex)) {
        return tr("A model named \"%1\" already exists.").arg(name);
    }

    QVariantMap stored = withoutResolvedSecrets(model);
    stored[kNameKey] = name;
    stored[QLatin1String(RoomScope::kRoomKey)] = scope;

    const QVariantList previous = _models;
    if (originalIndex >= 0) {
        _models[originalIndex] = stored;
    } else {
        _models.append(stored);
    }

    if (!_save()) {
        _models = previous;
        return tr("Could not write the vehicle models file.");
    }
    // Before the change is announced: the active vehicle's model is looked up by its link's model name
    if ((originalIndex >= 0) && (name != originalName)) {
        _renameInLinks(originalName, name, scope);
    }

    emit modelsChanged();
    return QString();
}

void VehicleModelManager::_renameInLinks(const QString &from, const QString &to, const QString &scope)
{
    if (!LinkManager::instance()) {
        return;
    }
    bool changed = false;
    for (const SharedLinkConfigurationPtr &config : LinkManager::instance()->linkConfigurationList()) {
        if (!config || (config->vehicleModel() != from)) {
            continue;
        }
        // The scope's links, and a link elsewhere that found the model by its name only (none of it is left)
        if ((config->room() == scope) || modelForLink(from, config->room()).isEmpty()) {
            config->setVehicleModel(to);
            changed = true;
        }
    }
    if (changed) {
        LinkManager::instance()->saveLinkConfigurationList();
    }
}

void VehicleModelManager::deleteModel(const QString &name)
{
    const int index = _indexOf(name, RoomScope::current());
    if (index < 0) {
        return;
    }

    const QVariantList previous = _models;
    _models.removeAt(index);
    if (!_save()) {
        _models = previous;
        return;
    }

    emit modelsChanged();
}

void VehicleModelManager::moveModel(int from, int to)
{
    // from and to count the models of the current scope, as listed
    QList<int> listed;
    const QString scope = RoomScope::current();
    for (int i = 0; i < _models.count(); i++) {
        if (_models.at(i).toMap().value(QLatin1String(RoomScope::kRoomKey)).toString() == scope) {
            listed.append(i);
        }
    }
    if ((from == to) || (from < 0) || (to < 0) || (from >= listed.count()) || (to >= listed.count())) {
        return;
    }

    const QVariantList previous = _models;
    _models.move(listed.at(from), listed.at(to));
    if (!_save()) {
        _models = previous;
        return;
    }

    emit modelsChanged();
}

QVariantMap VehicleModelManager::cameraUrls(const QString &type, const QString &ip, const QString &user,
                                            const QString &password) const
{
    QVariantMap urls = {{QStringLiteral("mainUrl"), QString()}, {QStringLiteral("secondaryUrl"), QString()}};

    for (const CameraType &cameraType : kCameraTypes) {
        if ((type != QString::fromLatin1(cameraType.name)) || (cameraType.mainPath[0] == '\0') || ip.isEmpty()) {
            continue;
        }

        QString credentials;
        if (!user.isEmpty()) {
            // Credentials are percent-encoded so characters like '@' or ':' in a password keep the URL valid.
            credentials = QString::fromLatin1(QUrl::toPercentEncoding(user));
            if (!password.isEmpty()) {
                credentials += QLatin1Char(':') + QString::fromLatin1(QUrl::toPercentEncoding(password));
            }
            credentials += QLatin1Char('@');
        }

        // RTSP is on 554 of the camera's host: a port entered with it is the control port (ONVIF, web)
        QString host = ip.trimmed();
        if (host.contains(QLatin1String("://"))) {
            host = QUrl(host).host();
        } else if (host.count(QLatin1Char(':')) == 1) {
            host = host.section(QLatin1Char(':'), 0, 0);
        }
        const QString base = QStringLiteral("rtsp://%1%2:554").arg(credentials, host);
        urls[QStringLiteral("mainUrl")] = base + QString::fromLatin1(cameraType.mainPath);
        urls[QStringLiteral("secondaryUrl")] = base + QString::fromLatin1(cameraType.secondaryPath);
        break;
    }

    return urls;
}

bool VehicleModelManager::isCustomCameraUrl(const QString &url) const
{
    if (url.trimmed().isEmpty()) {
        return false;
    }

    const QUrl parsed(url.trimmed());
    if ((parsed.scheme().compare(QLatin1String("rtsp"), Qt::CaseInsensitive) != 0) ||
        ((parsed.port() != -1) && (parsed.port() != 554))) {
        return true;
    }

    const QString path = parsed.path() + (parsed.hasQuery() ? (QLatin1Char('?') + parsed.query()) : QString());
    for (const CameraType &cameraType : kCameraTypes) {
        if ((cameraType.mainPath[0] != '\0') &&
            ((path == QLatin1String(cameraType.mainPath)) || (path == QLatin1String(cameraType.secondaryPath)))) {
            return false;
        }
    }
    return true;
}

QString VehicleModelManager::importModels(const QString &filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return tr("Could not open the file: %1").arg(file.errorString());
    }

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        return tr("The file is not valid JSON: %1").arg(parseError.errorString());
    }

    // A file holds either a list of models or a single model object.
    const QJsonArray exchangeModels = document.isArray() ? document.array() : QJsonArray{document.object()};

    const QVariantList previous = _models;
    const QString scope = RoomScope::current();
    QStringList importedNames;
    for (const QJsonValue &exchangeValue : exchangeModels) {
        QVariantMap model = modelFromExchange(exchangeValue.toObject());
        const QString name = model.value(QLatin1String(kNameKey)).toString();
        if (name.isEmpty()) {
            continue;
        }
        model[QString::fromLatin1(kNameKey)] = _uniqueName(name, scope);
        model[QLatin1String(RoomScope::kRoomKey)] = scope;
        _models.append(model);
        importedNames.append(model.value(QLatin1String(kNameKey)).toString());
    }

    if (importedNames.isEmpty()) {
        return tr("No vehicle models found in the file.");
    }
    if (!_save()) {
        _models = previous;
        return tr("Could not write the vehicle models file.");
    }

    emit modelsChanged();
    return tr("Imported: %1").arg(importedNames.join(QStringLiteral(", ")));
}

QString VehicleModelManager::exportModel(const QString &name, const QString &filePath) const
{
    const int index = _indexOf(name, RoomScope::current());
    if (index < 0) {
        return tr("Save the model before exporting it.");
    }

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        return tr("Could not write the file: %1").arg(file.errorString());
    }
    (void) file.write(QJsonDocument(QJsonArray{modelToExchange(_models.at(index).toMap())}).toJson());
    if (!file.commit()) {
        return tr("Could not write the file: %1").arg(file.errorString());
    }
    return QString();
}

QString VehicleModelManager::_uniqueName(const QString &name, const QString &room) const
{
    QString candidate = name;
    for (int suffix = 2; _indexOf(candidate, room) >= 0; suffix++) {
        candidate = QStringLiteral("%1 (%2)").arg(name).arg(suffix);
    }
    return candidate;
}

int VehicleModelManager::_indexOf(const QString &name, const QString &room) const
{
    if (name.isEmpty()) {
        return -1;
    }

    for (int i = 0; i < _models.count(); i++) {
        const QVariantMap model = _models.at(i).toMap();
        if ((model.value(kNameKey).toString() == name) && (model.value(QLatin1String(RoomScope::kRoomKey)).toString() == room)) {
            return i;
        }
    }
    return -1;
}

QString VehicleModelManager::_filePath() const
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QString::fromLatin1(kFileName));
}

void VehicleModelManager::_load()
{
    QFile file(_filePath());
    if (!file.exists()) {
        return;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(VehicleModelManagerLog) << "Unable to open" << file.fileName() << file.errorString();
        return;
    }

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        qCWarning(VehicleModelManagerLog) << "Unable to parse" << file.fileName() << parseError.errorString();
        return;
    }

    _models.clear();
    const QVariantList stored = document.object().value(QLatin1String(kModelsKey)).toArray().toVariantList();
    for (const QVariant &modelVar : stored) {
        QVariantMap model = modelVar.toMap();
        model[kCamerasKey] = convertCameraSecrets(model.value(kCamerasKey).toList(), false);
        _models.append(model);
    }
    // Models saved before rooms had their own go to the rooms of the links using them
    if (RoomScope::tagUntagged(_models, QStringLiteral("vehicle_model"))) {
        (void) _save();
    }
}

bool VehicleModelManager::_save() const
{
    QVariantList stored;
    for (const QVariant &modelVar : _models) {
        QVariantMap model = modelVar.toMap();
        model[kCamerasKey] = convertCameraSecrets(model.value(kCamerasKey).toList(), true);
        stored.append(model);
    }

    const QString path = _filePath();
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        qCWarning(VehicleModelManagerLog) << "Unable to create directory for" << path;
        return false;
    }

    QJsonObject root;
    root[QLatin1String(kModelsKey)] = QJsonArray::fromVariantList(stored);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        qCWarning(VehicleModelManagerLog) << "Unable to open" << path << file.errorString();
        return false;
    }
    (void) file.write(QJsonDocument(root).toJson());
    if (!file.commit()) {
        qCWarning(VehicleModelManagerLog) << "Unable to write" << path << file.errorString();
        return false;
    }
    return true;
}
