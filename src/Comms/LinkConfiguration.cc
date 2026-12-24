#include "LinkConfiguration.h"
#include "QGCLoggingCategory.h"
#include "SecretProtector.h"
#ifndef QGC_NO_SERIAL_LINK
#include "SerialLink.h"
#endif
#include "UDPLink.h"
#include "TCPLink.h"
#include "LogReplayLink.h"
#include "BluetoothLink.h"
#ifdef QT_DEBUG
#include "MockLink.h"
#endif

QGC_LOGGING_CATEGORY(LinkConfigurationLog, "Comms.LinkConfiguration")

LinkConfiguration::LinkConfiguration(const QString &name, QObject *parent)
    : QObject(parent)
    , _name(name)
{
    qCDebug(LinkConfigurationLog) << this;
}

LinkConfiguration::LinkConfiguration(const LinkConfiguration *copy, QObject *parent)
    : QObject(parent)
    , _link(copy->_link)
    , _name(copy->name())
    , _dynamic(copy->isDynamic())
    , _autoConnect(copy->isAutoConnect())
    , _highLatency(copy->isHighLatency())
    , _vehicleModel(copy->vehicleModel())
    , _videoTemplate(copy->videoTemplate())
    , _wireGuardProfile(copy->_wireGuardProfile)
    , _adminWireGuardProfile(copy->_adminWireGuardProfile)
    , _pritunlProfile(copy->_pritunlProfile)
    , _pritunlProfileName(copy->_pritunlProfileName)
    , _pritunlFolder(copy->_pritunlFolder)
    , _pritunlFolderName(copy->_pritunlFolderName)
    , _netbirdNetwork(copy->_netbirdNetwork)
    , _netbirdManagementUrl(copy->_netbirdManagementUrl)
    , _netbirdSetupKey(copy->_netbirdSetupKey)
    , _pingAddress(copy->_pingAddress)
    , _starlinkAddress(copy->_starlinkAddress)
    , _boardId(copy->_boardId)
    , _showInMenu(copy->_showInMenu)
    , _folder(copy->_folder)
    , _room(copy->_room)
    , _roomBoardId(copy->_roomBoardId)
    , _fromRoom(copy->_fromRoom)
    , _throttleLimitEnabled(copy->_throttleLimitEnabled)
    , _pingThreshold1Ms(copy->_pingThreshold1Ms)
    , _throttlePercent1(copy->_throttlePercent1)
    , _pingThreshold2Ms(copy->_pingThreshold2Ms)
    , _throttlePercent2(copy->_throttlePercent2)
{
    qCDebug(LinkConfigurationLog) << this;

    Q_ASSERT(!_name.isEmpty());
}

LinkConfiguration::~LinkConfiguration()
{
    qCDebug(LinkConfigurationLog) << this;
}

void LinkConfiguration::copyFrom(const LinkConfiguration *source)
{
    Q_ASSERT(source);

    setLink(source->_link.lock());
    setName(source->name());
    setDynamic(source->isDynamic());
    setAutoConnect(source->isAutoConnect());
    setHighLatency(source->isHighLatency());
    setVehicleModel(source->vehicleModel());
    setVideoTemplate(source->videoTemplate());

    _wireGuardProfile = source->_wireGuardProfile;
    _adminWireGuardProfile = source->_adminWireGuardProfile;
    _pritunlProfile = source->_pritunlProfile;
    _pritunlProfileName = source->_pritunlProfileName;
    _pritunlFolder = source->_pritunlFolder;
    _pritunlFolderName = source->_pritunlFolderName;
    _netbirdNetwork = source->_netbirdNetwork;
    _netbirdManagementUrl = source->_netbirdManagementUrl;
    _netbirdSetupKey = source->_netbirdSetupKey;
    _pingAddress = source->_pingAddress;
    _starlinkAddress = source->_starlinkAddress;
    _boardId = source->_boardId;
    _showInMenu = source->_showInMenu;
    _folder = source->_folder;
    _room = source->_room;
    _roomBoardId = source->_roomBoardId;
    _fromRoom = source->_fromRoom;
    _throttleLimitEnabled = source->_throttleLimitEnabled;
    _pingThreshold1Ms = source->_pingThreshold1Ms;
    _throttlePercent1 = source->_throttlePercent1;
    _pingThreshold2Ms = source->_pingThreshold2Ms;
    _throttlePercent2 = source->_throttlePercent2;
    emit tunnelSettingsChanged();
}

void LinkConfiguration::loadTunnelSettings(const QSettings &settings, const QString &root)
{
    _wireGuardProfile = settings.value(root + QStringLiteral("/wireguard_profile")).toString();
    _adminWireGuardProfile = settings.value(root + QStringLiteral("/admin_wireguard_profile")).toString();
    _pritunlProfile = settings.value(root + QStringLiteral("/pritunl_profile")).toString();
    _pritunlProfileName = settings.value(root + QStringLiteral("/pritunl_profile_name")).toString();
    _pritunlFolder = settings.value(root + QStringLiteral("/pritunl_folder")).toString();
    _pritunlFolderName = settings.value(root + QStringLiteral("/pritunl_folder_name")).toString();
    _netbirdNetwork = settings.value(root + QStringLiteral("/netbird_network")).toString();
    _netbirdManagementUrl = settings.value(root + QStringLiteral("/netbird_management_url")).toString();
    _netbirdSetupKey = SecretProtector::unprotect(settings.value(root + QStringLiteral("/netbird_setup_key")).toString());
    _pingAddress = settings.value(root + QStringLiteral("/ping_address")).toString();
    _starlinkAddress = settings.value(root + QStringLiteral("/starlink_address")).toString();
    _boardId = settings.value(root + QStringLiteral("/board_id")).toString();
    _showInMenu = settings.value(root + QStringLiteral("/show_in_menu"), true).toBool();
    _folder = settings.value(root + QStringLiteral("/folder")).toString();
    _room = settings.value(root + QStringLiteral("/room")).toString();
    _roomBoardId = settings.value(root + QStringLiteral("/room_board_id")).toString();
    _throttleLimitEnabled = settings.value(root + QStringLiteral("/throttle_limit")).toBool();
    _pingThreshold1Ms = settings.value(root + QStringLiteral("/ping_threshold_1"), _pingThreshold1Ms).toInt();
    _throttlePercent1 = settings.value(root + QStringLiteral("/throttle_percent_1"), _throttlePercent1).toInt();
    _pingThreshold2Ms = settings.value(root + QStringLiteral("/ping_threshold_2"), _pingThreshold2Ms).toInt();
    _throttlePercent2 = settings.value(root + QStringLiteral("/throttle_percent_2"), _throttlePercent2).toInt();
    emit tunnelSettingsChanged();
}

void LinkConfiguration::setTunnelSettings(const QString &wireGuardProfile, const QString &pingAddress, const QString &boardId,
                                          bool throttleLimitEnabled, int pingThreshold1Ms, int throttlePercent1,
                                          int pingThreshold2Ms, int throttlePercent2)
{
    _wireGuardProfile = wireGuardProfile;
    _pingAddress = pingAddress;
    _boardId = boardId;
    _throttleLimitEnabled = throttleLimitEnabled;
    _pingThreshold1Ms = pingThreshold1Ms;
    _throttlePercent1 = throttlePercent1;
    _pingThreshold2Ms = pingThreshold2Ms;
    _throttlePercent2 = throttlePercent2;
    emit tunnelSettingsChanged();
}

void LinkConfiguration::saveTunnelSettings(QSettings &settings, const QString &root) const
{
    settings.setValue(root + QStringLiteral("/wireguard_profile"), _wireGuardProfile);
    settings.setValue(root + QStringLiteral("/admin_wireguard_profile"), _adminWireGuardProfile);
    settings.setValue(root + QStringLiteral("/pritunl_profile"), _pritunlProfile);
    settings.setValue(root + QStringLiteral("/pritunl_profile_name"), _pritunlProfileName);
    settings.setValue(root + QStringLiteral("/pritunl_folder"), _pritunlFolder);
    settings.setValue(root + QStringLiteral("/pritunl_folder_name"), _pritunlFolderName);
    settings.setValue(root + QStringLiteral("/netbird_network"), _netbirdNetwork);
    settings.setValue(root + QStringLiteral("/netbird_management_url"), _netbirdManagementUrl);
    settings.setValue(root + QStringLiteral("/netbird_setup_key"), SecretProtector::protect(_netbirdSetupKey));
    settings.setValue(root + QStringLiteral("/ping_address"), _pingAddress);
    settings.setValue(root + QStringLiteral("/starlink_address"), _starlinkAddress);
    settings.setValue(root + QStringLiteral("/board_id"), _boardId);
    settings.setValue(root + QStringLiteral("/show_in_menu"), _showInMenu);
    settings.setValue(root + QStringLiteral("/folder"), _folder);
    settings.setValue(root + QStringLiteral("/room"), _room);
    settings.setValue(root + QStringLiteral("/room_board_id"), _roomBoardId);
    settings.setValue(root + QStringLiteral("/throttle_limit"), _throttleLimitEnabled);
    settings.setValue(root + QStringLiteral("/ping_threshold_1"), _pingThreshold1Ms);
    settings.setValue(root + QStringLiteral("/throttle_percent_1"), _throttlePercent1);
    settings.setValue(root + QStringLiteral("/ping_threshold_2"), _pingThreshold2Ms);
    settings.setValue(root + QStringLiteral("/throttle_percent_2"), _throttlePercent2);
}

LinkConfiguration *LinkConfiguration::createSettings(int type, const QString &name)
{
    LinkConfiguration *config = nullptr;

    switch (static_cast<LinkType>(type)) {
#ifndef QGC_NO_SERIAL_LINK
    case TypeSerial:
        config = new SerialConfiguration(name);
        break;
#endif
    case TypeUdp:
        config = new UDPConfiguration(name);
        break;
    case TypeTcp:
        config = new TCPConfiguration(name);
        break;
    case TypeBluetooth:
        config = new BluetoothConfiguration(name);
        break;
    case TypeLogReplay:
        config = new LogReplayConfiguration(name);
        break;
#ifdef QT_DEBUG
    case TypeMock:
        config = new MockConfiguration(name);
        break;
#endif
    case TypeLast:
    default:
        break;
    }

    return config;
}

LinkConfiguration *LinkConfiguration::duplicateSettings(const LinkConfiguration *source)
{
    LinkConfiguration *dupe = nullptr;

    switch(source->type()) {
#ifndef QGC_NO_SERIAL_LINK
    case TypeSerial:
        dupe = new SerialConfiguration(qobject_cast<const SerialConfiguration*>(source));
        break;
#endif
    case TypeUdp:
        dupe = new UDPConfiguration(qobject_cast<const UDPConfiguration*>(source));
        break;
    case TypeTcp:
        dupe = new TCPConfiguration(qobject_cast<const TCPConfiguration*>(source));
        break;
    case TypeBluetooth:
        dupe = new BluetoothConfiguration(qobject_cast<const BluetoothConfiguration*>(source));
        break;
    case TypeLogReplay:
        dupe = new LogReplayConfiguration(qobject_cast<const LogReplayConfiguration*>(source));
        break;
#ifdef QT_DEBUG
    case TypeMock:
        dupe = new MockConfiguration(qobject_cast<const MockConfiguration*>(source));
        break;
#endif
    case TypeLast:
    default:
        break;
    }

    return dupe;
}

void LinkConfiguration::setName(const QString &name)
{
    if (name != _name) {
        _name = name;
        emit nameChanged(name);
    }
}

void LinkConfiguration::setLink(const SharedLinkInterfacePtr link)
{
    if (link.get() != this->link()) {
        _link = link;
        emit linkChanged();
        emit linkActiveChanged();

        if (link.get()) {
            (void) connect(link.get(), &LinkInterface::disconnected, this, &LinkConfiguration::linkChanged, Qt::QueuedConnection);
        }
    }
}

void LinkConfiguration::setDynamic(bool dynamic)
{
    if (dynamic != _dynamic) {
        _dynamic = dynamic;
        emit dynamicChanged();
    }
}

void LinkConfiguration::setAutoConnect(bool autoc)
{
    if (autoc != _autoConnect) {
        _autoConnect = autoc;
        emit autoConnectChanged();
        emit linkActiveChanged();
    }
}

void LinkConfiguration::setVehicleModel(const QString &vehicleModel)
{
    if (vehicleModel != _vehicleModel) {
        _vehicleModel = vehicleModel;
        emit vehicleModelChanged();
    }
}

void LinkConfiguration::setVideoTemplate(const QString &videoTemplate)
{
    if (videoTemplate != _videoTemplate) {
        _videoTemplate = videoTemplate;
        emit videoTemplateChanged();
    }
}

void LinkConfiguration::setHighLatency(bool hl)
{
    if (hl != _highLatency) {
        _highLatency = hl;
        emit highLatencyChanged();
    }
}
