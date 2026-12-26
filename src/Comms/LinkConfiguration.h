#pragma once

#include <QtCore/QDeadlineTimer>
#include <QtCore/QElapsedTimer>
#include <QtCore/QSettings>
#include <QtCore/QString>
#include <QtCore/QHash>
#include <QtCore/QVariantMap>
#include <QtQmlIntegration/QtQmlIntegration>

#include <atomic>

#include "ReverseDrive.h"

class LinkInterface;

/// \brief Interface holding link specific settings.
///
class LinkConfiguration : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("")
    Q_MOC_INCLUDE("LinkInterface.h")

    Q_PROPERTY(QString          name            READ name           WRITE setName           NOTIFY nameChanged)
    Q_PROPERTY(LinkInterface    *link           READ link                                   NOTIFY linkChanged)
    Q_PROPERTY(bool             linkActive      READ linkActive                             NOTIFY linkActiveChanged)
    Q_PROPERTY(LinkType         linkType        READ type                                   CONSTANT)
    Q_PROPERTY(bool             dynamic         READ isDynamic      WRITE setDynamic        NOTIFY dynamicChanged)
    Q_PROPERTY(bool             autoConnect     READ isAutoConnect  WRITE setAutoConnect    NOTIFY autoConnectChanged)
    Q_PROPERTY(QString          settingsURL     READ settingsURL                            CONSTANT)
    Q_PROPERTY(QString          settingsTitle   READ settingsTitle                          CONSTANT)
    Q_PROPERTY(bool             highLatency     READ isHighLatency  WRITE setHighLatency    NOTIFY highLatencyChanged)
    Q_PROPERTY(QString          vehicleModel    READ vehicleModel   WRITE setVehicleModel   NOTIFY vehicleModelChanged)
    /// Video template (see VideoTemplates) put into the video settings when this link connects, empty for none
    Q_PROPERTY(QString          videoTemplate   READ videoTemplate  WRITE setVideoTemplate  NOTIFY videoTemplateChanged)
    /// Name of the WireGuard tunnel profile (see WireGuardTunnel) started before this link connects and
    /// stopped when it disconnects, empty for none
    Q_PROPERTY(QString          wireGuardProfile    MEMBER _wireGuardProfile    NOTIFY tunnelSettingsChanged)
    /// Admin side: the admin's own WireGuard tunnel to this vehicle, for watching it (AdminWatch) while an operator
    /// drives it. Never published to the room.
    Q_PROPERTY(QString          adminWireGuardProfile   MEMBER _adminWireGuardProfile   NOTIFY tunnelSettingsChanged)
    /// Pritunl Client profile connected with this link (see PritunlTunnel): its id, and its name to find it by
    /// when added again under a new id; empty for none
    Q_PROPERTY(QString          pritunlProfile          MEMBER _pritunlProfile          NOTIFY tunnelSettingsChanged)
    Q_PROPERTY(QString          pritunlProfileName      MEMBER _pritunlProfileName      NOTIFY tunnelSettingsChanged)
    /// Or a folder of the room's Pritunl profiles, of which a free one is taken for each connection (see
    /// PritunlFolderTunnel): its id on the room server, and its name; empty for none
    Q_PROPERTY(QString          pritunlFolder           MEMBER _pritunlFolder           NOTIFY tunnelSettingsChanged)
    Q_PROPERTY(QString          pritunlFolderName       MEMBER _pritunlFolderName       NOTIFY tunnelSettingsChanged)
    /// NetBird network connected with this link (see NetBirdTunnel): its name (the NetBird profile "nx-<name>" on
    /// every computer), its management server (empty: NetBird's cloud) and the setup key that registers a computer
    /// in it; empty name for none. The key is stored encrypted, and reaches operators only with the vehicle's lease.
    Q_PROPERTY(QString          netbirdNetwork          MEMBER _netbirdNetwork          NOTIFY tunnelSettingsChanged)
    Q_PROPERTY(QString          netbirdManagementUrl    MEMBER _netbirdManagementUrl    NOTIFY tunnelSettingsChanged)
    Q_PROPERTY(QString          netbirdSetupKey         MEMBER _netbirdSetupKey         NOTIFY tunnelSettingsChanged)
    /// Operator-facing board number of the vehicle behind this link (free text), shown next to the link name
    Q_PROPERTY(QString          boardId             MEMBER _boardId             NOTIFY tunnelSettingsChanged)
    /// Whether the link is offered in the connect menu of the fly view
    Q_PROPERTY(bool             showInMenu          MEMBER _showInMenu          NOTIFY tunnelSettingsChanged)
    /// Folder the link is filed under on the Rover page and in the connect menu (see LinkFolders), empty for none
    Q_PROPERTY(QString          folder              MEMBER _folder              NOTIFY tunnelSettingsChanged)
    /// Admin side: key of the NX Hub room this link is published to as a vehicle, empty for a local link
    Q_PROPERTY(QString          room                MEMBER _room                NOTIFY tunnelSettingsChanged)
    /// Admin side: id of the vehicle on the hub, given on the first publish
    Q_PROPERTY(QString          roomBoardId         MEMBER _roomBoardId         NOTIFY tunnelSettingsChanged)
    /// Operator side: the link was received from a room; it is not saved and its settings are not shown
    Q_PROPERTY(bool             fromRoom            READ fromRoom               CONSTANT)
    /// Connected through the room server with this computer's key: an operator's vehicle, or an admin's copy of a
    /// room vehicle made from the hub (tunnel "room:<vehicle id>")
    Q_PROPERTY(bool             viaHub              READ viaHub                 NOTIFY tunnelSettingsChanged)
    /// Address pinged to measure the link round trip time (the vehicle's router inside the tunnel), empty for none
    Q_PROPERTY(QString          pingAddress         MEMBER _pingAddress         NOTIFY tunnelSettingsChanged)
    /// Starlink dish API (gRPC, host:port) as reached through the tunnel; empty: the ping address, port 9200
    Q_PROPERTY(QString          starlinkAddress     MEMBER _starlinkAddress     NOTIFY tunnelSettingsChanged)
    /// Scale joystick throttle down while the ping is above the thresholds below
    Q_PROPERTY(bool             throttleLimitEnabled    MEMBER _throttleLimitEnabled    NOTIFY tunnelSettingsChanged)
    Q_PROPERTY(int              pingThreshold1Ms        MEMBER _pingThreshold1Ms        NOTIFY tunnelSettingsChanged)
    Q_PROPERTY(int              throttlePercent1        MEMBER _throttlePercent1        NOTIFY tunnelSettingsChanged)
    Q_PROPERTY(int              pingThreshold2Ms        MEMBER _pingThreshold2Ms        NOTIFY tunnelSettingsChanged)
    Q_PROPERTY(int              throttlePercent2        MEMBER _throttlePercent2        NOTIFY tunnelSettingsChanged)

public:
    LinkConfiguration(const QString &name, QObject *parent = nullptr);
    LinkConfiguration(const LinkConfiguration *copy, QObject *parent = nullptr);
    virtual ~LinkConfiguration();

    QString name() const { return _name; }
    void setName(const QString &name);

    LinkInterface *link() const { return _link.lock().get(); }
    void setLink(const std::shared_ptr<LinkInterface> link);

    /// True while the link is connected or being kept connected by auto-reconnect.
    /// Stays true across reconnect attempts so UI doesn't flicker between retries.
    /// NX: every link the user switched on is kept until switched off, not only auto-connect ones: a vehicle
    /// that is switched off or still booting is waited for (see LinkManager::_reconnectAutoConnectLinks).
    bool linkActive() const { return (link() != nullptr) || (_autoConnectStarted && !_suppressAutoReconnect); }

    /// Is this a dynamic configuration?
    ///     @return True if not persisted
    bool isDynamic() const { return _dynamic; }

    /// Set if this is this a dynamic configuration. (decided at runtime)
    void setDynamic(bool dynamic = true);

    /// Is this a forwarding link configuration?
    ///     @return True if forwarding
    bool isForwarding() const { return _forwarding; }

    /// Set if this is this a forwarding link configuration. (decided at runtime)
    void setForwarding(bool forwarding = true) { _forwarding = forwarding; };

    /// Name of the vehicle model (see VehicleModelManager) describing the vehicle behind this link, empty for none.
    QString vehicleModel() const { return _vehicleModel; }
    void setVehicleModel(const QString &vehicleModel);

    /// Name of the video template (see VideoTemplates) of this link, empty for none
    QString videoTemplate() const { return _videoTemplate; }
    void setVideoTemplate(const QString &videoTemplate);

    QString wireGuardProfile() const { return _wireGuardProfile; }
    QString adminWireGuardProfile() const { return _adminWireGuardProfile; }
    QString pritunlProfile() const { return _pritunlProfile; }
    QString pritunlProfileName() const { return _pritunlProfileName; }
    void setPritunlProfile(const QString &id, const QString &name)
    {
        if ((_pritunlProfile != id) || (_pritunlProfileName != name)) {
            _pritunlProfile = id;
            _pritunlProfileName = name;
            emit tunnelSettingsChanged();
        }
    }
    QString pritunlFolder() const { return _pritunlFolder; }
    QString pritunlFolderName() const { return _pritunlFolderName; }
    bool hasPritunlFolder() const { return !_pritunlFolder.isEmpty() || !_pritunlFolderName.isEmpty(); }
    void setPritunlFolder(const QString &id, const QString &name)
    {
        if ((_pritunlFolder != id) || (_pritunlFolderName != name)) {
            _pritunlFolder = id;
            _pritunlFolderName = name;
            emit tunnelSettingsChanged();
        }
    }
    QString netbirdNetwork() const { return _netbirdNetwork; }
    QString netbirdManagementUrl() const { return _netbirdManagementUrl; }
    QString netbirdSetupKey() const { return _netbirdSetupKey; }
    void setNetbird(const QString &network, const QString &managementUrl, const QString &setupKey)
    {
        if ((_netbirdNetwork != network) || (_netbirdManagementUrl != managementUrl) || (_netbirdSetupKey != setupKey)) {
            _netbirdNetwork = network;
            _netbirdManagementUrl = managementUrl;
            _netbirdSetupKey = setupKey;
            emit tunnelSettingsChanged();
        }
    }
    QString pingAddress() const { return _pingAddress; }
    QString starlinkAddress() const { return _starlinkAddress; }
    void setStarlinkAddress(const QString &address)
    {
        if (_starlinkAddress != address) {
            _starlinkAddress = address;
            emit tunnelSettingsChanged();
        }
    }
    QString boardId() const { return _boardId; }
    bool showInMenu() const { return _showInMenu; }
    QString folder() const { return _folder; }
    void setFolder(const QString &folder) { if (_folder != folder) { _folder = folder; emit tunnelSettingsChanged(); } }
    QString room() const { return _room; }
    void setRoom(const QString &room) { if (_room != room) { _room = room; emit tunnelSettingsChanged(); } }
    QString roomBoardId() const { return _roomBoardId; }
    void setRoomBoardId(const QString &id) { if (_roomBoardId != id) { _roomBoardId = id; emit tunnelSettingsChanged(); } }
    bool fromRoom() const { return _fromRoom; }
    bool viaHub() const { return _fromRoom || _wireGuardProfile.startsWith(QLatin1String("room:")); }
    /// Marks a link built from a room vehicle; such links are dynamic, so they are never saved
    void setFromRoom(const QString &boardId) { _fromRoom = true; _roomBoardId = boardId; setDynamic(true); }
    /// Fills the tunnel, ping and throttle fields shared by all link types
    void setTunnelSettings(const QString &wireGuardProfile, const QString &pingAddress, const QString &boardId,
                           bool throttleLimitEnabled, int pingThreshold1Ms, int throttlePercent1,
                           int pingThreshold2Ms, int throttlePercent2);
    void setShowInMenu(bool show) { if (_showInMenu != show) { _showInMenu = show; emit tunnelSettingsChanged(); } }
    bool throttleLimitEnabled() const { return _throttleLimitEnabled; }
    int pingThreshold1Ms() const { return _pingThreshold1Ms; }
    int throttlePercent1() const { return _throttlePercent1; }
    int pingThreshold2Ms() const { return _pingThreshold2Ms; }
    int throttlePercent2() const { return _throttlePercent2; }

    /// Loads/saves the tunnel, ping and throttle limit settings shared by all link types.
    void loadTunnelSettings(const QSettings &settings, const QString &root);
    void saveTunnelSettings(QSettings &settings, const QString &root) const;

    bool isAutoConnect() const { return _autoConnect; }

    /// Set if this is this an Auto Connect configuration.
    virtual void setAutoConnect(bool autoc = true);

    bool suppressAutoReconnect() const { return _suppressAutoReconnect; }
    void setSuppressAutoReconnect(bool suppress) {
        if (!suppress && _suppressAutoReconnect) {
            // Not already when it is switched off: the last sticks on their way would drive the vehicle the other way
            _reverseDrive = ReverseDrive::Off;
            _rcSpeeds.clear();
        }
        if (_suppressAutoReconnect != suppress) { _suppressAutoReconnect = suppress; emit linkActiveChanged(); }
    }

    /// NX: the vehicle is driven rear end first (a ReverseDrive::Mode). Off again once the link has been switched
    /// off, and never saved; a dropout and the reconnect after it keep it. Read by the joystick thread.
    int reverseDrive() const { return _reverseDrive.load(); }
    void setReverseDrive(int mode) { _reverseDrive = mode; }

    /// NX: the speed chosen on each "speed by RC channel" button of the vehicle model (see RcSpeedButton), kept and
    /// dropped like reverseDrive()
    const QHash<QString, int> &rcSpeeds() const { return _rcSpeeds; }
    void setRcSpeed(const QString &button, int speed) { _rcSpeeds.insert(button, speed); }

    bool autoConnectStarted() const { return _autoConnectStarted; }
    void setAutoConnectStarted(bool started) {
        if (_autoConnectStarted != started) { _autoConnectStarted = started; emit linkActiveChanged(); }
    }

    bool reconnectReady() const { return _nextReconnect.hasExpired(); }
    void noteReconnectAttempt() {
        const int exp = qMin(_reconnectAttempts, 16);
        _reconnectAttempts = qMin(_reconnectAttempts + 1, 17);
        _nextReconnect = QDeadlineTimer(qMin(_reconnectBaseMs << exp, _reconnectMaxMs));
    }
    void resetReconnectBackoff() { _reconnectAttempts = 0; _nextReconnect = QDeadlineTimer(); }
    void noteConnected() { _connectedTimer.start(); }
    /// Reset backoff only if the link stayed up long enough to count as working.
    void noteDisconnected() {
        if (_connectedTimer.isValid() && (_connectedTimer.elapsed() >= _reconnectStableMs)) {
            resetReconnectBackoff();
        }
        _connectedTimer.invalidate();
    }

    /// Is this a High Latency configuration?
    ///     @return True if this is an High Latency configuration (link with large delays).
    bool isHighLatency() const { return _highLatency; }

    /// Set if this is this an High Latency configuration.
    void setHighLatency(bool hl = false);

    /// Copy instance data, When manipulating data, you create a copy of the configuration using the copy constructor,
    /// edit it and then transfer its content to the original using this method.
    ///     @param[in] source The source instance (the edited copy)
    virtual void copyFrom(const LinkConfiguration *source);

    /// The link types supported by QGC
    /// Any changes here MUST be reflected in LinkManager::linkTypeStrings()
    enum LinkType {
#ifndef QGC_NO_SERIAL_LINK
        TypeSerial,     ///< Serial Link
#endif
        TypeUdp,        ///< UDP Link
        TypeTcp,        ///< TCP Link
        TypeBluetooth,  ///< Bluetooth Link
#ifdef QT_DEBUG
        TypeMock,       ///< Mock Link for Unitesting
#endif
        TypeLogReplay,
        TypeLast        // Last type value (type >= TypeLast == invalid)
    };
    Q_ENUM(LinkType)

    /// Connection type, pure virtual method returning one of the -TypeXxx types above.
    ///     @return The type of links these settings belong to.
    virtual LinkType type() const = 0;

    /// Load settings, Pure virtual method telling the instance to load its configuration.
    ///     @param[in] settings The QSettings instance to use
    ///     @param[in] root The root path of the setting.
    virtual void loadSettings(QSettings &settings, const QString &root) = 0;

    /// Save settings, Pure virtual method telling the instance to save its configuration.
    ///     @param[in] settings The QSettings instance to use
    ///     @param[in] root The root path of the setting.
    virtual void saveSettings(QSettings &settings, const QString &root) const = 0;

    /// Settings URL, Pure virtual method providing the URL for the (QML) settings dialog
    virtual QString settingsURL() const = 0;

    /// Settings Title, Pure virtual method providing the Title for the (QML) settings dialog
    virtual QString settingsTitle() const = 0;

    /// Configuration Factory to create new link configuration instance based on the given type.
    ///     @return A new instance of the given type
    static LinkConfiguration *createSettings(int type, const QString &name);

    /// Duplicate configuration instance. Helper method to create a new instance copy for editing.
    ///     @return A new copy of the given settings instance
    static LinkConfiguration *duplicateSettings(const LinkConfiguration *source);

    /// Root path for QSettings
    ///     @return The root path of the settings.
    static QString settingsRoot() { return QStringLiteral("LinkConfigurations"); }

signals:
    void nameChanged(const QString &name);
    void linkChanged();
    void linkActiveChanged();
    void dynamicChanged();
    void autoConnectChanged();
    void highLatencyChanged();
    void vehicleModelChanged();
    void videoTemplateChanged();
    void tunnelSettingsChanged();

protected:
    std::weak_ptr<LinkInterface> _link; ///< Link currently using this configuration (if any)

private:
    QString _name;
    bool _dynamic = false;     ///< A connection added automatically and not persistent (unless it's edited).
    bool _forwarding = false;  ///< Automatically added Mavlink forwarding connection
    bool _autoConnect = false; ///< This connection is started automatically at boot
    bool _highLatency = false;
    QString _vehicleModel;
    QString _videoTemplate;
    QString _wireGuardProfile;
    QString _adminWireGuardProfile;
    QString _pritunlProfile;
    QString _pritunlProfileName;
    QString _pritunlFolder;
    QString _pritunlFolderName;
    QString _netbirdNetwork;
    QString _netbirdManagementUrl;
    QString _netbirdSetupKey;
    QString _pingAddress;
    QString _starlinkAddress;
    QString _boardId;
    bool _showInMenu = true;
    QString _folder;
    QString _room;
    QString _roomBoardId;
    bool _fromRoom = false;
    bool _throttleLimitEnabled = false;
    int _pingThreshold1Ms = 300;
    int _throttlePercent1 = 50;
    int _pingThreshold2Ms = 600;
    int _throttlePercent2 = 25;
    bool _suppressAutoReconnect = false; ///< User disconnected; skip auto-reconnect until manually reconnected (runtime only)
    bool _autoConnectStarted = false;    ///< Link was started at boot or manually connected; gates timer reconnect (runtime only)
    std::atomic<int> _reverseDrive = ReverseDrive::Off; ///< See reverseDrive() (runtime only)
    QHash<QString, int> _rcSpeeds;       ///< See rcSpeeds() (runtime only)
    int _reconnectAttempts = 0;          ///< Consecutive failed auto-reconnect attempts (runtime only)
    QDeadlineTimer _nextReconnect;       ///< Earliest time the next auto-reconnect may run; default-expired = ready now
    QElapsedTimer _connectedTimer;       ///< Measures how long the current link has stayed connected (runtime only)

    static constexpr int _reconnectBaseMs = 1000;
    static constexpr int _reconnectMaxMs = 5000;
    static constexpr int _reconnectStableMs = 2000; ///< Min connected duration to count as a working link
};

typedef std::shared_ptr<LinkConfiguration> SharedLinkConfigurationPtr;
typedef std::weak_ptr<LinkConfiguration> WeakLinkConfigurationPtr;
