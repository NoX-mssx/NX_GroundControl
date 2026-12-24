#include "RoomManager.h"
#include "Fact.h"
#include "LinkConfiguration.h"
#include "LinkInterface.h"
#include "LinkManager.h"
#include "PritunlFolderTunnel.h"
#include "PritunlTunnel.h"
#include "QGCApplication.h"
#include "QGCLoggingCategory.h"
#include "SecretProtector.h"
#include "TCPLink.h"
#include "UDPLink.h"
#include "RoomTablePdf.h"
#include "RoomVideoSettings.h"
#include "VehicleModelManager.h"
#include "VideoTemplates.h"
#include "WireGuardTunnel.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDate>
#include <QtCore/QDateTime>
#include <QtCore/QDirIterator>
#include <QtCore/QEventLoop>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QPointer>
#include <QtCore/QRandomGenerator>
#include <QtCore/QRegularExpression>
#include <QtCore/QSet>
#include <QtCore/QSettings>
#include <QtCore/QSysInfo>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkProxy>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtNetwork/QSslCertificate>
#include <QtNetwork/QSslConfiguration>
#include <QtNetwork/QSslSocket>
#include <QtQml/QJSEngine>

QGC_LOGGING_CATEGORY(RoomManagerLog, "Rooms.RoomManager")

namespace {

constexpr const char *kGroup = "NxRooms";
constexpr const char *kDeviceNameKey = "deviceName";
constexpr const char *kDeviceKeyKey = "deviceKey";
constexpr const char *kDevicePublicKeyKey = "devicePublicKey";
constexpr const char *kServersKey = "servers";
constexpr const char *kRoomsKey = "rooms";
constexpr const char *kCurrentRoomKey = "currentRoom";
constexpr const char *kTunnelsKey = "tunnels";
constexpr const char *kCopiesKey = "copies";
/// Key of a vehicle's admin tunnel in _tunnels
constexpr const char *kAdminTunnelPrefix = "admin:";

constexpr const char *kServerTokenPrefix = "nxs1.";
constexpr const char *kRoomTokenPrefix = "nxr1.";
/// Links and models of room vehicles refer to them as "room:<vehicle id>"
constexpr const char *kRoomRefPrefix = "room:";

/// Last byte of the address an operator has in a vehicle's tunnel
constexpr quint32 kOperatorHost = 252;

RoomManager *s_instance = nullptr;

QString hashOf(const QJsonObject &object)
{
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(object).toJson(QJsonDocument::Compact),
                                                        QCryptographicHash::Sha256).toHex());
}

QString jsonText(const QJsonValue &value)
{
    if (value.isArray()) {
        return QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
    }
    return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
}

QJsonDocument parseJsonText(const QString &text)
{
    return QJsonDocument::fromJson(text.toUtf8());
}

/// The admin's tunnel address moved to the operator host of the same network: 10.30.1.2/24 -> 10.30.1.252/24
QString operatorAddress(const QString &address)
{
    const QString first = address.split(QLatin1Char(',')).constFirst().trimmed();
    const QStringList parts = first.split(QLatin1Char('/'));
    const QHostAddress ip(parts.constFirst());
    if (ip.protocol() != QAbstractSocket::IPv4Protocol) {
        return QString();
    }
    const QHostAddress host((ip.toIPv4Address() & 0xFFFFFF00u) | kOperatorHost);
    return host.toString() + QLatin1Char('/') + ((parts.size() > 1) ? parts.at(1) : QStringLiteral("32"));
}

/// First IPv4 address of a tunnel's Address ("10.20.7.253/32"), empty when it has none
QString firstIPv4(const QString &addresses)
{
    for (const QString &entry : addresses.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const QStringList parts = entry.trimmed().split(QLatin1Char('/'));
        const QHostAddress ip(parts.constFirst());
        if (ip.protocol() == QAbstractSocket::IPv4Protocol) {
            return ip.toString() + QLatin1Char('/') + ((parts.size() > 1) ? parts.at(1) : QStringLiteral("32"));
        }
    }
    return QString();
}

QString newBoardId()
{
    return QStringLiteral("b%1").arg(QRandomGenerator::system()->generate64(), 16, 16, QLatin1Char('0'));
}

SharedLinkConfigurationPtr sharedConfig(const LinkConfiguration *config)
{
    for (const SharedLinkConfigurationPtr &shared : LinkManager::instance()->linkConfigurationList()) {
        if (shared.get() == config) {
            return shared;
        }
    }
    return SharedLinkConfigurationPtr();
}

} // namespace

RoomManager::RoomManager(QObject *parent)
    : QObject(parent)
    , _network(new QNetworkAccessManager(this))
{
    s_instance = this;
    // The hub is always reached directly: a proxy would see the device tokens
    _network->setProxy(QNetworkProxy::NoProxy);

    _load();
    // Operators' profiles of a room this computer did not get to remove (NX was closed while driving)
    QTimer::singleShot(5000, this, []() { PritunlTunnel::removeLeftovers(); });

    _refreshTimer.setInterval(kRefreshMs);
    (void) connect(&_refreshTimer, &QTimer::timeout, this, &RoomManager::refresh);
    _refreshTimer.start();

    (void) connect(&_heartbeatTimer, &QTimer::timeout, this, &RoomManager::_heartbeat);

    _roomRefreshTimer.setSingleShot(true);
    _roomRefreshTimer.setInterval(300);
    (void) connect(&_roomRefreshTimer, &QTimer::timeout, this, &RoomManager::_refreshCurrentRoom);

    _videoSyncTimer.setSingleShot(true);
    _videoSyncTimer.setInterval(2000);
    (void) connect(&_videoSyncTimer, &QTimer::timeout, this, &RoomManager::_syncVideoSettings);

    if (QCoreApplication::instance()) {
        (void) connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, &RoomManager::_releaseBlocking);
    }

    QTimer::singleShot(0, this, &RoomManager::refresh);
}

RoomManager::~RoomManager()
{
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

RoomManager *RoomManager::instance()
{
    if (!s_instance) {
        (void) new RoomManager(QCoreApplication::instance());
    }
    return s_instance;
}

RoomManager *RoomManager::create(QQmlEngine *qmlEngine, QJSEngine *jsEngine)
{
    Q_UNUSED(qmlEngine);
    Q_UNUSED(jsEngine);

    RoomManager *const manager = instance();
    QJSEngine::setObjectOwnership(manager, QJSEngine::CppOwnership);
    return manager;
}

// ---- storage -------------------------------------------------------------------------------------------------

void RoomManager::_load()
{
    QSettings settings;
    settings.beginGroup(QLatin1String(kGroup));

    _deviceName = settings.value(QLatin1String(kDeviceNameKey)).toString().trimmed();
    if (_deviceName.isEmpty()) {
        _deviceName = QSysInfo::machineHostName();
    }
    _deviceCode = settings.value(QLatin1String(kDevicePublicKeyKey)).toString().left(8);

    const QJsonArray servers = parseJsonText(settings.value(QLatin1String(kServersKey)).toString()).array();
    for (const QJsonValue &value : servers) {
        const QJsonObject object = value.toObject();
        Server server;
        server.host = object.value(QLatin1String("host")).toString();
        server.port = object.value(QLatin1String("port")).toInt();
        server.fingerprint = object.value(QLatin1String("fingerprint")).toString();
        server.token = SecretProtector::unprotect(object.value(QLatin1String("token")).toString());
        server.deviceId = object.value(QLatin1String("deviceId")).toString();
        server.serverAdmin = object.value(QLatin1String("serverAdmin")).toBool();
        if (!server.host.isEmpty() && (server.port > 0)) {
            _servers.insert(server.key(), server);
        }
    }

    _rooms = parseJsonText(settings.value(QLatin1String(kRoomsKey)).toString()).array().toVariantList();
    _currentRoom = settings.value(QLatin1String(kCurrentRoomKey)).toString();
    if (_roomEntry(_currentRoom).isEmpty()) {
        _currentRoom.clear();
    }
    _tunnels = parseJsonText(settings.value(QLatin1String(kTunnelsKey)).toString()).object().toVariantMap();
    _copies = parseJsonText(settings.value(QLatin1String(kCopiesKey)).toString()).object().toVariantMap();
}

void RoomManager::_saveServers() const
{
    QJsonArray servers;
    for (const Server &server : _servers) {
        servers.append(QJsonObject{
            {QStringLiteral("host"), server.host},
            {QStringLiteral("port"), server.port},
            {QStringLiteral("fingerprint"), server.fingerprint},
            {QStringLiteral("token"), SecretProtector::protect(server.token)},
            {QStringLiteral("deviceId"), server.deviceId},
            {QStringLiteral("serverAdmin"), server.serverAdmin},
        });
    }
    QSettings settings;
    settings.beginGroup(QLatin1String(kGroup));
    settings.setValue(QLatin1String(kServersKey), jsonText(servers));
}

void RoomManager::_saveRooms() const
{
    // The invite tokens are only kept in memory: they come back with every refresh
    QJsonArray rooms;
    for (const QVariant &roomVar : _rooms) {
        QVariantMap room = roomVar.toMap();
        (void) room.remove(QStringLiteral("inviteToken"));
        rooms.append(QJsonObject::fromVariantMap(room));
    }
    QSettings settings;
    settings.beginGroup(QLatin1String(kGroup));
    settings.setValue(QLatin1String(kRoomsKey), jsonText(rooms));
    settings.setValue(QLatin1String(kCurrentRoomKey), _currentRoom);
}

void RoomManager::_saveCopies() const
{
    QSettings settings;
    settings.beginGroup(QLatin1String(kGroup));
    settings.setValue(QLatin1String(kCopiesKey), jsonText(QJsonObject::fromVariantMap(_copies)));
}

void RoomManager::_saveTunnels() const
{
    QSettings settings;
    settings.beginGroup(QLatin1String(kGroup));
    settings.setValue(QLatin1String(kTunnelsKey), jsonText(QJsonObject::fromVariantMap(_tunnels)));
}

QVariantMap RoomManager::videoTemplateForBoard(const QString &boardId)
{
    if (!s_instance) {
        return QVariantMap();
    }
    return s_instance->_boardBundles.value(boardId).value(QStringLiteral("videoTemplate")).toMap().value(QStringLiteral("settings")).toMap();
}

QString RoomManager::tunnelForBoard(const QString &boardId)
{
    QVariantMap tunnels;
    if (s_instance) {
        tunnels = s_instance->_tunnels;
    } else {
        QSettings settings;
        settings.beginGroup(QLatin1String(kGroup));
        tunnels = parseJsonText(settings.value(QLatin1String(kTunnelsKey)).toString()).object().toVariantMap();
    }
    return tunnels.value(boardId).toMap().value(QStringLiteral("tunnel")).toString();
}

// ---- simple state --------------------------------------------------------------------------------------------

void RoomManager::_setError(const QString &error)
{
    if (error != _lastError) {
        _lastError = error;
        emit lastErrorChanged();
    }
    if (!error.isEmpty()) {
        qCWarning(RoomManagerLog) << error;
    }
}

void RoomManager::clearError()
{
    _setError(QString());
}

void RoomManager::_setPending(int delta)
{
    const bool wasBusy = busy();
    _pending = qMax(0, _pending + delta);
    if (wasBusy != busy()) {
        emit busyChanged();
    }
}

void RoomManager::setDeviceName(const QString &name)
{
    const QString trimmed = name.trimmed().left(64);
    if (trimmed.isEmpty() || (trimmed == _deviceName)) {
        return;
    }
    _deviceName = trimmed;
    QSettings settings;
    settings.beginGroup(QLatin1String(kGroup));
    settings.setValue(QLatin1String(kDeviceNameKey), _deviceName);
    emit deviceChanged();

    for (const Server &server : std::as_const(_servers)) {
        if (!server.token.isEmpty()) {
            _request(server.key(), QStringLiteral("PATCH"), QStringLiteral("/v1/me"), QJsonObject{{QStringLiteral("name"), _deviceName}},
                     [](int, const QJsonObject &) {});
        }
    }
}

bool RoomManager::serverAdmin() const
{
    for (const Server &server : _servers) {
        if (server.serverAdmin && !server.token.isEmpty()) {
            return true;
        }
    }
    return false;
}

QVariantList RoomManager::servers() const
{
    QVariantList servers;
    for (const Server &server : _servers) {
        if (!server.token.isEmpty()) {
            servers.append(QVariantMap{{QStringLiteral("key"), server.key()}, {QStringLiteral("serverAdmin"), server.serverAdmin}});
        }
    }
    return servers;
}

QString RoomManager::currentRole() const
{
    const QVariantMap room = _roomEntry(_currentRoom);
    if ((room.value(QStringLiteral("status")).toString() != QLatin1String("active")) || !room.value(QStringLiteral("enabled")).toBool()) {
        return QString();
    }
    return room.value(QStringLiteral("role")).toString();
}

void RoomManager::setCurrentRoom(const QString &roomKey)
{
    if (roomKey == _currentRoom) {
        return;
    }
    if (!_activeBoard.isEmpty() || !_connectingBoard.isEmpty()) {
        _setError(tr("Disconnect from the vehicle before switching rooms."));
        // Puts a room selector that already moved back on the current room
        emit currentRoomChanged();
        return;
    }
    if (!roomKey.isEmpty() && _roomEntry(roomKey).isEmpty()) {
        return;
    }

    _currentRoom = roomKey;
    _saveRooms();
    _boardBundles.clear();
    _boardNames.clear();
    _boardVersions.clear();
    _boards.clear();
    _members.clear();
    _requests.clear();
    _removeRoomLinks();
    _setRadio(0, QJsonObject());
    _setTable(0, QJsonObject());
    emit currentRoomChanged();
    emit boardsChanged();
    emit membersChanged();
    _refreshCurrentRoom();
}

// ---- rooms list ----------------------------------------------------------------------------------------------

QString RoomManager::_roomKey(const QString &serverKey, const QString &roomId)
{
    return serverKey + QLatin1Char('/') + roomId;
}

QString RoomManager::_serverKeyOf(const QString &roomKey)
{
    return roomKey.section(QLatin1Char('/'), 0, 0);
}

QString RoomManager::_roomIdOf(const QString &roomKey)
{
    return roomKey.section(QLatin1Char('/'), 1);
}

QVariantMap RoomManager::_roomEntry(const QString &roomKey) const
{
    if (roomKey.isEmpty()) {
        return QVariantMap();
    }
    for (const QVariant &roomVar : _rooms) {
        const QVariantMap room = roomVar.toMap();
        if (room.value(QStringLiteral("key")).toString() == roomKey) {
            return room;
        }
    }
    return QVariantMap();
}

void RoomManager::_setServerRooms(const QString &serverKey, const QJsonArray &rooms)
{
    QVariantList updated;
    for (const QVariant &roomVar : std::as_const(_rooms)) {
        if (roomVar.toMap().value(QStringLiteral("server")).toString() != serverKey) {
            updated.append(roomVar);
        }
    }
    for (const QJsonValue &value : rooms) {
        const QJsonObject room = value.toObject();
        updated.append(QVariantMap{
            {QStringLiteral("key"), _roomKey(serverKey, room.value(QLatin1String("room_id")).toString())},
            {QStringLiteral("server"), serverKey},
            {QStringLiteral("name"), room.value(QLatin1String("name")).toString()},
            {QStringLiteral("role"), room.value(QLatin1String("role")).toString()},
            {QStringLiteral("status"), room.value(QLatin1String("status")).toString()},
            {QStringLiteral("enabled"), room.value(QLatin1String("enabled")).toBool()},
            {QStringLiteral("inviteToken"), room.value(QLatin1String("invite_token")).toString()},
        });
    }
    if (updated == _rooms) {
        return;
    }

    const QString previousRole = currentRole();
    _rooms = updated;
    _saveRooms();
    emit roomsChanged();

    if (!_currentRoom.isEmpty() && _roomEntry(_currentRoom).isEmpty()) {
        // This computer was removed from the room; its vehicles go with it
        if (!_activeBoard.isEmpty()) {
            _endLease(false);
        }
        _currentRoom.clear();
        _saveRooms();
        _boardBundles.clear();
        _boards.clear();
        _members.clear();
        _requests.clear();
        _removeRoomLinks();
        emit boardsChanged();
        emit membersChanged();
    }
    emit currentRoomChanged();
    if (currentRole() != previousRole) {
        qCInfo(RoomManagerLog) << "Role in the current room" << currentRoomInfo().value(QStringLiteral("name")).toString() << "changed from"
                               << previousRole << "to" << currentRole();
        _scheduleRoomRefresh();
    }
}

void RoomManager::_updateRoomEntry(const QString &roomKey, const QVariantMap &values)
{
    bool found = false;
    for (QVariant &roomVar : _rooms) {
        QVariantMap room = roomVar.toMap();
        if (room.value(QStringLiteral("key")).toString() == roomKey) {
            for (auto it = values.cbegin(); it != values.cend(); ++it) {
                room[it.key()] = it.value();
            }
            roomVar = room;
            found = true;
            break;
        }
    }
    if (!found) {
        QVariantMap room = values;
        room[QStringLiteral("key")] = roomKey;
        room[QStringLiteral("server")] = _serverKeyOf(roomKey);
        _rooms.append(room);
    }
    _saveRooms();
    emit roomsChanged();
    emit currentRoomChanged();
}

void RoomManager::_removeRoomEntry(const QString &roomKey)
{
    for (qsizetype i = 0; i < _rooms.count(); i++) {
        if (_rooms.at(i).toMap().value(QStringLiteral("key")).toString() == roomKey) {
            _rooms.removeAt(i);
            break;
        }
    }
    _saveRooms();
    emit roomsChanged();
}

// ---- tokens and servers --------------------------------------------------------------------------------------

QJsonObject RoomManager::_parseToken(const QString &token, const QString &prefix)
{
    // Tokens may be pasted with spaces or line breaks from a chat window
    QString compact = token;
    compact.remove(QRegularExpression(QStringLiteral("\\s")));
    if (!compact.startsWith(prefix)) {
        return QJsonObject();
    }
    const QByteArray payload = QByteArray::fromBase64(compact.mid(prefix.size()).toLatin1(),
                                                      QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    const QJsonObject object = QJsonDocument::fromJson(payload).object();
    static const QRegularExpression fingerprintRe(QStringLiteral("^[0-9a-fA-F]{64}$"));
    if (object.value(QLatin1String("h")).toString().isEmpty() || (object.value(QLatin1String("p")).toInt() <= 0) ||
        !fingerprintRe.match(object.value(QLatin1String("f")).toString()).hasMatch()) {
        return QJsonObject();
    }
    return object;
}

QString RoomManager::_serverFromToken(const QJsonObject &token)
{
    Server server;
    server.host = token.value(QLatin1String("h")).toString();
    server.port = token.value(QLatin1String("p")).toInt();
    const QString key = server.key();
    if (Server *existing = _server(key)) {
        // A token is handed over by someone the user trusts; the newest one names the hub's certificate
        existing->fingerprint = token.value(QLatin1String("f")).toString().toLower();
        return key;
    }
    server.fingerprint = token.value(QLatin1String("f")).toString().toLower();
    _servers.insert(key, server);
    return key;
}

RoomManager::Server *RoomManager::_server(const QString &serverKey)
{
    const auto it = _servers.find(serverKey);
    return (it == _servers.end()) ? nullptr : &it.value();
}

// ---- HTTPS ---------------------------------------------------------------------------------------------------

QNetworkReply *RoomManager::_send(const QString &serverKey, const QByteArray &method, const QString &path,
                                  const QByteArray &contentType, const QByteArray &data, QIODevice *device, int timeoutMs,
                                  const QList<QPair<QByteArray, QByteArray>> &headers)
{
    const Server *const server = _server(serverKey);
    if (!server) {
        return nullptr;
    }

    QUrl url;
    url.setScheme(QStringLiteral("https"));
    url.setHost(server->host);
    url.setPort(server->port);
    url.setPath(path);

    QNetworkRequest request(url);
    request.setTransferTimeout(timeoutMs);
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    if (!contentType.isEmpty()) {
        request.setHeader(QNetworkRequest::ContentTypeHeader, QString::fromLatin1(contentType));
    }
    if (!server->token.isEmpty()) {
        request.setRawHeader("Authorization", "Bearer " + server->token.toUtf8());
    }
    for (const auto &header : headers) {
        request.setRawHeader(header.first, header.second);
    }
    // The hub's certificate is self-signed: it is checked against the fingerprint from the token instead
    QSslConfiguration ssl = QSslConfiguration::defaultConfiguration();
    ssl.setPeerVerifyMode(QSslSocket::VerifyNone);
    request.setSslConfiguration(ssl);

    QNetworkReply *reply = nullptr;
    if (device) {
        request.setHeader(QNetworkRequest::ContentLengthHeader, device->size());
        reply = _network->sendCustomRequest(request, method, device);
    } else {
        reply = _network->sendCustomRequest(request, method, data);
    }

    const QString fingerprint = server->fingerprint;
    // Emitted after the TLS handshake and before any data (the token) is sent
    (void) connect(reply, &QNetworkReply::encrypted, reply, [reply, fingerprint]() {
        const QString actual = QString::fromLatin1(reply->sslConfiguration().peerCertificate().digest(QCryptographicHash::Sha256).toHex());
        if (actual.compare(fingerprint, Qt::CaseInsensitive) != 0) {
            qCWarning(RoomManagerLog) << "Certificate fingerprint mismatch for" << reply->url().host();
            reply->setProperty("nxPinFailed", true);
            reply->abort();
        }
    });
    return reply;
}

void RoomManager::_whenFinished(QNetworkReply *reply, const Done &done)
{
    _setPending(1);
    (void) connect(reply, &QNetworkReply::finished, this, [this, reply, done]() {
        reply->deleteLater();
        _setPending(-1);

        int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QJsonObject json;
        if (reply->property("nxPinFailed").toBool()) {
            status = 0;
            json = QJsonObject{{QStringLiteral("error"), QStringLiteral("pin_failed")}};
        } else if (status == 0) {
            json = QJsonObject{{QStringLiteral("error"), QStringLiteral("network")}, {QStringLiteral("message"), reply->errorString()}};
        } else {
            json = QJsonDocument::fromJson(reply->readAll()).object();
            // The hub's clock, so times it gives can be compared with it rather than with this computer's clock.
            // HTTP writes the zone as "GMT", which Qt's RFC 2822 reading does not take everywhere: "+0000" it does.
            QString date = QString::fromLatin1(reply->rawHeader(QByteArrayLiteral("Date"))).trimmed();
            if (date.endsWith(QLatin1String(" GMT"))) {
                date.chop(3);
                date.append(QLatin1String("+0000"));
            }
            const QDateTime serverTime = QDateTime::fromString(date, Qt::RFC2822Date);
            if (serverTime.isValid()) {
                json.insert(QLatin1String(kServerTimeKey), static_cast<double>(serverTime.toSecsSinceEpoch()));
            }
        }
        qCDebug(RoomManagerLog) << reply->operation() << reply->url().path() << status << json.value(QLatin1String("error")).toString();
        done(status, json);
    });
}

void RoomManager::_request(const QString &serverKey, const QString &method, const QString &path, const QJsonObject &body,
                           const Done &done)
{
    const QByteArray data = (method == QLatin1String("GET")) ? QByteArray() : QJsonDocument(body).toJson(QJsonDocument::Compact);
    QNetworkReply *const reply = _send(serverKey, method.toLatin1(), path, QByteArrayLiteral("application/json"), data, nullptr,
                                       kRequestTimeoutMs);
    if (!reply) {
        done(0, QJsonObject{{QStringLiteral("error"), QStringLiteral("no_server")}});
        return;
    }
    _whenFinished(reply, done);
}

QString RoomManager::_errorText(int status, const QJsonObject &reply) const
{
    const QString code = reply.value(QLatin1String("error")).toString();
    if (code == QLatin1String("pin_failed")) {
        return tr("The server's certificate does not match the token. The connection was refused for safety.");
    }
    if ((code == QLatin1String("network")) || (status == 0)) {
        return tr("The room server is not reachable (%1).").arg(reply.value(QLatin1String("message")).toString());
    }
    if (code == QLatin1String("no_pritunl")) {
        QStringList holders;
        for (const QJsonValue &holder : reply.value(QLatin1String("holders")).toArray()) {
            holders.append(holder.toString());
        }
        return holders.isEmpty()
            ? tr("All the room's Pritunl profiles are in use. Ask the admin to add one more.")
            : tr("All the room's Pritunl profiles are in use (by %1). Ask the admin to add one more.")
                  .arg(holders.join(QStringLiteral(", ")));
    }
    if (code == QLatin1String("busy")) {
        const QString holder = reply.value(QLatin1String("holder")).toString();
        return holder.isEmpty()
            ? tr("Cannot connect to the vehicle. It is in use by another connection.")
            : tr("Cannot connect to the vehicle. It is occupied by another operator: %1.").arg(holder);
    }
    static const QHash<QString, const char *> messages = {
        {QStringLiteral("bad_invite"), QT_TR_NOOP("The room token is not valid. Ask the admin for a new one.")},
        {QStringLiteral("bad_secret"), QT_TR_NOOP("Wrong server key.")},
        {QStringLiteral("rate_limited"), QT_TR_NOOP("Too many attempts. Try again in a minute.")},
        {QStringLiteral("no_access"), QT_TR_NOOP("No access: the admin has not given you this vehicle or has turned your access off.")},
        {QStringLiteral("not_admin"), QT_TR_NOOP("Only the room admin can do this.")},
        {QStringLiteral("not_server_admin"), QT_TR_NOOP("Only a server admin can create rooms. Add the server key first.")},
        {QStringLiteral("no_tunnel"), QT_TR_NOOP("The vehicle's tunnel was not found on the server. Ask the admin to check the vehicle's WireGuard settings.")},
        {QStringLiteral("no_lease"), QT_TR_NOOP("The vehicle is no longer reserved for you.")},
        {QStringLiteral("unauthorized"), QT_TR_NOOP("The server does not know this computer. Enter the room token again.")},
        {QStringLiteral("no_board"), QT_TR_NOOP("The vehicle was removed from the room.")},
        {QStringLiteral("no_room"), QT_TR_NOOP("The room was not found.")},
        {QStringLiteral("bad_key"), QT_TR_NOOP("The server did not accept this computer's WireGuard key.")},
        {QStringLiteral("other_room"), QT_TR_NOOP("This vehicle already belongs to another room.")},
        {QStringLiteral("self"), QT_TR_NOOP("You cannot take away your own admin rights.")},
        {QStringLiteral("bad_address"), QT_TR_NOOP("The tunnel address of the vehicle is not valid.")},
        {QStringLiteral("bad_audio"), QT_TR_NOOP("The file could not be read as audio.")},
        {QStringLiteral("mp3_only"), QT_TR_NOOP("Only MP3 files can be added: ffmpeg is not installed on the server.")},
        {QStringLiteral("no_ffmpeg"), QT_TR_NOOP("ffmpeg is not installed on the server, so it cannot level the loudness.")},
        {QStringLiteral("bad_name"), QT_TR_NOOP("Enter a name for the track.")},
        {QStringLiteral("too_large"), QT_TR_NOOP("The file is too large.")},
        {QStringLiteral("quota"), QT_TR_NOOP("The room's playlist is full. Delete some tracks first.")},
        {QStringLiteral("radio_off"), QT_TR_NOOP("The radio of this room is off.")},
        {QStringLiteral("no_track"), QT_TR_NOOP("The track was not found.")},
        {QStringLiteral("no_member"), QT_TR_NOOP("The operator is no longer in the room.")},
        {QStringLiteral("bad_settings"), QT_TR_NOOP("The server did not accept these video settings.")},
        {QStringLiteral("no_table_access"), QT_TR_NOOP("The admin has not let you edit the table.")},
        {QStringLiteral("no_row"), QT_TR_NOOP("The row was deleted by someone else.")},
        {QStringLiteral("bad_row"), QT_TR_NOOP("The server did not accept this row.")},
        {QStringLiteral("table_full"), QT_TR_NOOP("The table is full. Delete some rows first.")},
        {QStringLiteral("bad_profile"), QT_TR_NOOP("This is not a Pritunl profile: add the .tar or .ovpn file the Pritunl server gives, or the .conf Pritunl Client keeps.")},
        {QStringLiteral("no_profile"), QT_TR_NOOP("The Pritunl profile was already deleted.")},
        {QStringLiteral("no_pritunl_folder"), QT_TR_NOOP("The folder of Pritunl profiles this vehicle uses was deleted. Choose another in its link.")},
        {QStringLiteral("empty_pritunl_folder"), QT_TR_NOOP("There are no Pritunl profiles in the folder of this vehicle. The admin adds them in VPN -> Pritunl.")},
        {QStringLiteral("pritunl_folder_exists"), QT_TR_NOOP("There is a folder of this name already.")},
        {QStringLiteral("old_hub"), QT_TR_NOOP("The room server does not know Pritunl folders yet. Install the new version of NX Hub on the VPS.")},
    };
    if (const auto it = messages.constFind(code); it != messages.cend()) {
        return tr(it.value());
    }
    const QString message = reply.value(QLatin1String("message")).toString();
    return message.isEmpty() ? tr("Server error (%1).").arg(status) : message;
}

// ---- this computer's WireGuard key ---------------------------------------------------------------------------

QString RoomManager::_devicePrivateKey(QString *error)
{
    QSettings settings;
    settings.beginGroup(QLatin1String(kGroup));
    QString key = SecretProtector::unprotect(settings.value(QLatin1String(kDeviceKeyKey)).toString());
    if (!key.isEmpty()) {
        return key;
    }

    key = WireGuardTunnel::generatePrivateKey();
    const QString publicKey = WireGuardTunnel::publicKey(key);
    if (key.isEmpty() || publicKey.isEmpty()) {
        if (error) {
            *error = tr("WireGuard for Windows is not installed. It is needed to connect to the vehicles of a room.");
        }
        return QString();
    }
    settings.setValue(QLatin1String(kDeviceKeyKey), SecretProtector::protect(key));
    settings.setValue(QLatin1String(kDevicePublicKeyKey), publicKey);
    _deviceCode = publicKey.left(8);
    emit deviceChanged();

    // A new key (e.g. the stored one could not be decrypted any more) has to reach the hubs before the next connection
    for (const Server &server : std::as_const(_servers)) {
        if (!server.token.isEmpty()) {
            _request(server.key(), QStringLiteral("PATCH"), QStringLiteral("/v1/me"),
                     QJsonObject{{QStringLiteral("wg_public_key"), publicKey}}, [](int, const QJsonObject &) {});
        }
    }
    return key;
}

QString RoomManager::_devicePublicKey(QString *error)
{
    if (_devicePrivateKey(error).isEmpty()) {
        return QString();
    }
    QSettings settings;
    settings.beginGroup(QLatin1String(kGroup));
    return settings.value(QLatin1String(kDevicePublicKeyKey)).toString();
}

// ---- joining and rooms ---------------------------------------------------------------------------------------

void RoomManager::addServerKey(const QString &token)
{
    const QJsonObject parsed = _parseToken(token, QLatin1String(kServerTokenPrefix));
    if (parsed.isEmpty() || parsed.value(QLatin1String("s")).toString().isEmpty()) {
        _setError(tr("This is not a server key. A server key starts with %1").arg(QLatin1String(kServerTokenPrefix)));
        return;
    }
    QString error;
    const QString publicKey = _devicePublicKey(&error);
    if (publicKey.isEmpty()) {
        _setError(error);
        return;
    }

    const QString key = _serverFromToken(parsed);
    const bool known = !_server(key)->token.isEmpty();
    const QJsonObject body{
        {QStringLiteral("server_secret"), parsed.value(QLatin1String("s")).toString()},
        {QStringLiteral("name"), _deviceName},
        {QStringLiteral("wg_public_key"), publicKey},
    };
    _request(key, QStringLiteral("POST"), QStringLiteral("/v1/server/register"), body, [this, key, known](int status, const QJsonObject &reply) {
        Server *const server = _server(key);
        if (!server) {
            return;
        }
        if (status != 200) {
            if (!known) {
                (void) _servers.remove(key);
            }
            _setError(_errorText(status, reply));
            return;
        }
        const QString newToken = reply.value(QLatin1String("device_token")).toString();
        if (!newToken.isEmpty()) {
            server->token = newToken;
        }
        server->deviceId = reply.value(QLatin1String("device_id")).toString();
        server->serverAdmin = true;
        _saveServers();
        _setError(QString());
        emit roomsChanged();
        emit info(tr("The server %1 was added. You can create rooms on it now.").arg(key));
        refresh();
    });
}

void RoomManager::createRoom(const QString &serverKey, const QString &name)
{
    QString key = serverKey;
    if (key.isEmpty()) {
        for (const Server &server : std::as_const(_servers)) {
            if (server.serverAdmin && !server.token.isEmpty()) {
                key = server.key();
                break;
            }
        }
    }
    if (key.isEmpty()) {
        _setError(tr("Add the server key first: rooms are created on your server."));
        return;
    }
    if (name.trimmed().isEmpty()) {
        _setError(tr("Enter a room name."));
        return;
    }

    _request(key, QStringLiteral("POST"), QStringLiteral("/v1/rooms"), QJsonObject{{QStringLiteral("name"), name.trimmed()}},
             [this, key](int status, const QJsonObject &reply) {
        if (status != 200) {
            _setError(_errorText(status, reply));
            return;
        }
        const QString roomKey = _roomKey(key, reply.value(QLatin1String("room_id")).toString());
        _updateRoomEntry(roomKey, QVariantMap{
            {QStringLiteral("name"), reply.value(QLatin1String("name")).toString()},
            {QStringLiteral("role"), QStringLiteral("admin")},
            {QStringLiteral("status"), QStringLiteral("active")},
            {QStringLiteral("enabled"), true},
            {QStringLiteral("inviteToken"), reply.value(QLatin1String("invite_token")).toString()},
        });
        _setError(QString());
        setCurrentRoom(roomKey);
        emit info(tr("Room %1 was created. Give its token to the operators.").arg(reply.value(QLatin1String("name")).toString()));
    });
}

void RoomManager::joinRoom(const QString &token)
{
    const QJsonObject parsed = _parseToken(token, QLatin1String(kRoomTokenPrefix));
    if (parsed.isEmpty() || parsed.value(QLatin1String("r")).toString().isEmpty() || parsed.value(QLatin1String("k")).toString().isEmpty()) {
        _setError(tr("This is not a room token. A room token starts with %1").arg(QLatin1String(kRoomTokenPrefix)));
        return;
    }
    QString error;
    const QString publicKey = _devicePublicKey(&error);
    if (publicKey.isEmpty()) {
        _setError(error);
        return;
    }

    const QString key = _serverFromToken(parsed);
    const bool known = !_server(key)->token.isEmpty();
    const QJsonObject body{
        {QStringLiteral("room_id"), parsed.value(QLatin1String("r")).toString()},
        {QStringLiteral("invite_secret"), parsed.value(QLatin1String("k")).toString()},
        {QStringLiteral("name"), _deviceName},
        {QStringLiteral("wg_public_key"), publicKey},
    };
    _request(key, QStringLiteral("POST"), QStringLiteral("/v1/join"), body, [this, key, known](int status, const QJsonObject &reply) {
        Server *const server = _server(key);
        if (!server) {
            return;
        }
        if (status != 200) {
            if (!known) {
                (void) _servers.remove(key);
            }
            _setError(_errorText(status, reply));
            return;
        }
        const QString newToken = reply.value(QLatin1String("device_token")).toString();
        if (!newToken.isEmpty()) {
            server->token = newToken;
        }
        server->deviceId = reply.value(QLatin1String("device_id")).toString();
        _saveServers();

        const QString roomKey = _roomKey(key, reply.value(QLatin1String("room_id")).toString());
        const QString roomName = reply.value(QLatin1String("room_name")).toString();
        const QString roomStatus = reply.value(QLatin1String("status")).toString();
        _updateRoomEntry(roomKey, QVariantMap{
            {QStringLiteral("name"), roomName},
            {QStringLiteral("role"), reply.value(QLatin1String("role")).toString()},
            {QStringLiteral("status"), roomStatus},
            {QStringLiteral("enabled"), true},
        });
        _setError(QString());
        if (_activeBoard.isEmpty()) {
            setCurrentRoom(roomKey);
        }
        emit info((roomStatus == QLatin1String("active"))
                      ? tr("You are in room %1.").arg(roomName)
                      : tr("The request to join %1 was sent. The admin has to let you in.").arg(roomName));
    });
}

void RoomManager::leaveRoom(const QString &roomKey)
{
    if (_roomEntry(roomKey).isEmpty()) {
        return;
    }
    if ((roomKey == _currentRoom) && (!_activeBoard.isEmpty() || !_connectingBoard.isEmpty())) {
        _setError(tr("Disconnect from the vehicle before leaving the room."));
        return;
    }

    _request(_serverKeyOf(roomKey), QStringLiteral("POST"), QStringLiteral("/v1/rooms/%1/leave").arg(_roomIdOf(roomKey)), QJsonObject(),
             [](int, const QJsonObject &) {});
    if (roomKey == _currentRoom) {
        setCurrentRoom(QString());
    }
    _removeRoomEntry(roomKey);
}

void RoomManager::refresh()
{
    for (const Server &server : std::as_const(_servers)) {
        if (server.token.isEmpty()) {
            continue;
        }
        const QString key = server.key();
        _request(key, QStringLiteral("GET"), QStringLiteral("/v1/me"), QJsonObject(), [this, key](int status, const QJsonObject &reply) {
            Server *const server = _server(key);
            if (!server) {
                return;
            }
            if (status == 200) {
                const bool wasAdmin = server->serverAdmin;
                server->deviceId = reply.value(QLatin1String("device_id")).toString();
                server->serverAdmin = reply.value(QLatin1String("server_admin")).toBool();
                if (wasAdmin != server->serverAdmin) {
                    _saveServers();
                }
                _setServerRooms(key, reply.value(QLatin1String("rooms")).toArray());
                if (_serverKeyOf(_currentRoom) == key) {
                    _scheduleRoomRefresh();
                }
            } else if (status == 401) {
                // The hub no longer knows this computer (e.g. its database was set up again)
                server->token.clear();
                server->serverAdmin = false;
                _saveServers();
                _setServerRooms(key, QJsonArray());
                _setError(_errorText(status, reply));
            }
            // Other failures (no internet) keep the rooms as they were
        });
    }
    if (_currentRoom.isEmpty()) {
        _refreshCurrentRoom();
    }
}

QStringList RoomManager::videoSettingKeys()
{
    return RoomVideoSettings::keys();
}

QVariantMap RoomManager::localVideoSettings() const
{
    return RoomVideoSettings::current().toVariantMap();
}

void RoomManager::_watchVideoSettings()
{
    if (_videoWatched) {
        return;
    }
    _videoWatched = true;
    for (const QString &key : RoomVideoSettings::keys()) {
        if (Fact *const fact = RoomVideoSettings::fact(key)) {
            (void) connect(fact, &Fact::rawValueChanged, &_videoSyncTimer, qOverload<>(&QTimer::start));
        }
    }
}

void RoomManager::_syncVideoSettings()
{
    const QString roomKey = _currentRoom;
    if (roomKey.isEmpty() || currentRole().isEmpty() || _shuttingDown) {
        return;
    }
    _watchVideoSettings();

    // The push applied last, per room, so it is applied once even across restarts
    QSettings settings;
    settings.beginGroup(QLatin1String(kGroup));
    const QString applied = settings.value(QStringLiteral("videoApplied")).toMap().value(roomKey).toString();

    QJsonObject body{{QStringLiteral("settings"), RoomVideoSettings::current()}};
    if (!applied.isEmpty()) {
        body.insert(QStringLiteral("applied"), applied);
    }
    const QString path = QStringLiteral("/v1/rooms/%1/me/video").arg(_roomIdOf(roomKey));
    _request(_serverKeyOf(roomKey), QStringLiteral("POST"), path, body, [this, roomKey, applied](int status, const QJsonObject &reply) {
        // A member still waiting or switched off, or a hub without this, has nothing to apply
        if ((status != 200) || (roomKey != _currentRoom)) {
            return;
        }
        const QJsonObject pending = reply.value(QLatin1String("pending")).toObject();
        const QString id = pending.value(QLatin1String("id")).toString();
        if (id.isEmpty() || (id == applied)) {
            return;
        }
        // Remembered before applying, so it can never be applied twice
        QSettings settings;
        settings.beginGroup(QLatin1String(kGroup));
        QVariantMap appliedIds = settings.value(QStringLiteral("videoApplied")).toMap();
        appliedIds.insert(roomKey, id);
        settings.setValue(QStringLiteral("videoApplied"), appliedIds);
        settings.sync();

        const int changed = RoomVideoSettings::apply(pending.value(QLatin1String("settings")).toObject());
        qCInfo(RoomManagerLog) << "Applied the video settings sent by the room admin;" << changed << "changed";
        // Tells the hub at once that they are applied, with the values now in use
        QTimer::singleShot(0, this, &RoomManager::_syncVideoSettings);
        qgcApp()->showAppMessage(tr("The admin of the room sent you video settings, and they are applied now. "
                                    "You can still change them in Settings, Video."));
    });
}

void RoomManager::_setMemberVideo(const QString &deviceId, const QJsonObject &reply)
{
    const auto mapOrNull = [&reply](const char *key) {
        const QJsonValue value = reply.value(QLatin1String(key));
        return value.isObject() ? QVariant(value.toObject().toVariantMap()) : QVariant();
    };
    _memberVideo = QVariantMap{
        {QStringLiteral("deviceId"), deviceId},
        {QStringLiteral("loading"), false},
        {QStringLiteral("error"), QString()},
        {QStringLiteral("reported"), mapOrNull("reported")},
        {QStringLiteral("pending"), mapOrNull("pending")},
        {QStringLiteral("applied"), reply.value(QLatin1String("applied")).toBool()},
        {QStringLiteral("reportedAt"), reply.value(QLatin1String("reported_at")).toDouble()},
        {QStringLiteral("pendingAt"), reply.value(QLatin1String("pending_at")).toDouble()},
        {QStringLiteral("appliedAt"), reply.value(QLatin1String("applied_at")).toDouble()},
    };
    emit memberVideoChanged();
}

void RoomManager::loadMemberVideo(const QString &deviceId)
{
    if ((currentRole() != QLatin1String("admin")) || deviceId.isEmpty()) {
        return;
    }
    // Shown as loading only for another operator; the same one is refreshed quietly
    if (_memberVideo.value(QStringLiteral("deviceId")).toString() != deviceId) {
        _memberVideo = QVariantMap{{QStringLiteral("deviceId"), deviceId}, {QStringLiteral("loading"), true}};
        emit memberVideoChanged();
    }

    const QString roomKey = _currentRoom;
    const QString path = QStringLiteral("/v1/rooms/%1/members/%2/video").arg(_roomIdOf(roomKey), deviceId);
    _request(_serverKeyOf(roomKey), QStringLiteral("GET"), path, QJsonObject(), [this, roomKey, deviceId](int status, const QJsonObject &reply) {
        if ((roomKey != _currentRoom) || (_memberVideo.value(QStringLiteral("deviceId")).toString() != deviceId)) {
            return;
        }
        if (status == 200) {
            _setMemberVideo(deviceId, reply);
            return;
        }
        _memberVideo = QVariantMap{
            {QStringLiteral("deviceId"), deviceId},
            {QStringLiteral("loading"), false},
            // A hub without this answers "Unknown path"
            {QStringLiteral("error"), (status == 404) && (reply.value(QLatin1String("error")).toString() == QLatin1String("not_found"))
                                          ? tr("The room server needs an update to send video settings.")
                                          : _errorText(status, reply)},
        };
        emit memberVideoChanged();
    });
}

void RoomManager::sendMemberVideo(const QString &deviceId, const QVariantMap &settings)
{
    if ((currentRole() != QLatin1String("admin")) || deviceId.isEmpty() || settings.isEmpty()) {
        return;
    }
    const QString roomKey = _currentRoom;
    const QString path = QStringLiteral("/v1/rooms/%1/members/%2/video").arg(_roomIdOf(roomKey), deviceId);
    const QJsonObject body{{QStringLiteral("settings"), QJsonObject::fromVariantMap(settings)}};
    _request(_serverKeyOf(roomKey), QStringLiteral("PUT"), path, body, [this, roomKey, deviceId](int status, const QJsonObject &reply) {
        if (roomKey != _currentRoom) {
            return;
        }
        if (status != 200) {
            _setError(_errorText(status, reply));
            return;
        }
        if (_memberVideo.value(QStringLiteral("deviceId")).toString() == deviceId) {
            _setMemberVideo(deviceId, reply);
        }
        emit info(tr("Video settings sent. The operator's NX Rover applies them within 15 seconds once it is online."));
    });
}

void RoomManager::_scheduleRoomRefresh()
{
    if (!_shuttingDown) {
        _roomRefreshTimer.start();
    }
}

void RoomManager::_refreshCurrentRoom()
{
    const QString role = currentRole();
    if (_currentRoom.isEmpty() || role.isEmpty()) {
        _setBoards(QJsonArray());
        _setMembers(QJsonObject());
        _setRequests(QJsonArray());
        _setRadio(0, QJsonObject());
        _setTable(0, QJsonObject());
        return;
    }
    refreshRadio();
    refreshTable();
    _syncVideoSettings();

    const QString roomKey = _currentRoom;
    const QString serverKey = _serverKeyOf(roomKey);
    const QString roomPath = QStringLiteral("/v1/rooms/") + _roomIdOf(roomKey);
    _request(serverKey, QStringLiteral("GET"), roomPath + QStringLiteral("/boards"), QJsonObject(), [this, roomKey, serverKey](int status, const QJsonObject &reply) {
        if (roomKey != _currentRoom) {
            return;
        }
        if (status == 200) {
            // A server that keeps the shared tunnels from the operators says so; an older one gets none
            const QJsonArray features = reply.value(QLatin1String("features")).toArray();
            const bool sharing = features.contains(QJsonValue(QStringLiteral("admin_tunnels")));
            if (sharing && !_tunnelSharingServers.contains(serverKey)) {
                _tunnelSharingServers.append(serverKey);
            } else if (!sharing) {
                (void) _tunnelSharingServers.removeAll(serverKey);
            }
            const bool pritunlPool = features.contains(QJsonValue(QStringLiteral("pritunl_folders")));
            if (pritunlPool && !_pritunlPoolServers.contains(serverKey)) {
                _pritunlPoolServers.append(serverKey);
            } else if (!pritunlPool) {
                (void) _pritunlPoolServers.removeAll(serverKey);
            }
            _setBoards(reply.value(QLatin1String("boards")).toArray(), reply.value(QLatin1String("deleted")).toArray());
        } else if ((status == 403) || (status == 404)) {
            _setBoards(QJsonArray());
            _removeAdminCopies();
        }
    });
    if (role != QLatin1String("admin")) {
        return;
    }
    _request(serverKey, QStringLiteral("GET"), roomPath + QStringLiteral("/requests"), QJsonObject(), [this, roomKey](int status, const QJsonObject &reply) {
        if ((roomKey == _currentRoom) && (status == 200)) {
            _setRequests(reply.value(QLatin1String("requests")).toArray());
        }
    });
    _request(serverKey, QStringLiteral("GET"), roomPath + QStringLiteral("/members"), QJsonObject(), [this, roomKey](int status, const QJsonObject &reply) {
        if ((roomKey == _currentRoom) && (status == 200)) {
            _setMembers(reply);
        }
    });
}

void RoomManager::_setBoards(const QJsonArray &boards, const QJsonArray &deleted)
{
    const bool admin = (currentRole() == QLatin1String("admin"));
    if (admin) {
        _syncAdminCopies(boards, deleted);
    } else if (currentRole() == QLatin1String("operator")) {
        _removeAdminCopies();
    }

    QSet<QString> linkedIds;
    // The board ID and folder of the admin's link, as they are now even before the link is published again
    QHash<QString, QString> linkVehicleIds;
    QHash<QString, QString> linkFolders;
    if (admin) {
        for (const SharedLinkConfigurationPtr &config : LinkManager::instance()->linkConfigurationList()) {
            if (config && !config->isDynamic() && (config->room() == _currentRoom) && !config->roomBoardId().isEmpty()) {
                linkedIds.insert(config->roomBoardId());
                linkVehicleIds.insert(config->roomBoardId(), config->boardId());
                linkFolders.insert(config->roomBoardId(), config->folder());
            }
        }
    }

    QVariantList list;
    QHash<QString, QVariantMap> bundles;
    QHash<QString, QString> names;
    QHash<QString, int> versions;
    for (const QJsonValue &value : boards) {
        const QJsonObject board = value.toObject();
        const QString id = board.value(QLatin1String("board_id")).toString();
        const QString name = board.value(QLatin1String("name")).toString();
        const QJsonObject publishedLink = board.value(QLatin1String("bundle")).toObject().value(QLatin1String("link")).toObject();
        const QString publishedVehicleId = publishedLink.value(QLatin1String("boardId")).toString();
        list.append(QVariantMap{
            {QStringLiteral("boardId"), id},
            {QStringLiteral("name"), name},
            {QStringLiteral("vehicleId"), linkVehicleIds.value(id, publishedVehicleId)},
            // The folder of its link, so the vehicles can be grouped as on the links page
            {QStringLiteral("folder"), linkFolders.value(id, publishedLink.value(QLatin1String("folder")).toString())},
            {QStringLiteral("occupiedBy"), board.value(QLatin1String("occupied_by")).toString()},
            {QStringLiteral("occupiedByMe"), board.value(QLatin1String("occupied_by_me")).toBool()},
            {QStringLiteral("grantedTo"), board.value(QLatin1String("granted_to")).toArray().toVariantList()},
            {QStringLiteral("hasLink"), linkedIds.contains(id)},
            // Only the admin is told the server tunnel; an empty one means the hub found no tunnel for the vehicle
            {QStringLiteral("tunnelFound"), !admin || !board.value(QLatin1String("iface")).toString().isEmpty()},
            // Admin: who watches the vehicle through its admin tunnel
            {QStringLiteral("watchedBy"), board.value(QLatin1String("watched_by")).toString()},
        });
        bundles.insert(id, board.value(QLatin1String("bundle")).toObject().toVariantMap());
        names.insert(id, name);
        versions.insert(id, board.value(QLatin1String("version")).toInt());
    }

    if (list != _boards) {
        _boards = list;
        emit boardsChanged();
    }
    _boardBundles = bundles;
    _boardNames = names;
    _boardVersions = versions;

    if (operatorMode()) {
        _rebuildRoomLinks();
    } else {
        _removeRoomLinks();
    }

    // A room link missing from the room's vehicles (never sent, refused, or the server lost it) is sent again: the
    // vehicles are only published on a save otherwise, and a vehicle missing there cannot be given to an operator
    if (admin) {
        QSet<QString> onServer;
        for (const QVariant &board : std::as_const(_boards)) {
            onServer.insert(board.toMap().value(QStringLiteral("boardId")).toString());
        }
        bool missing = false;
        for (const SharedLinkConfigurationPtr &config : LinkManager::instance()->linkConfigurationList()) {
            if (config && !config->isDynamic() && (config->room() == _currentRoom) &&
                (config->roomBoardId().isEmpty() || !onServer.contains(config->roomBoardId()))) {
                (void) _published.remove(config->roomBoardId());
                missing = true;
            }
        }
        // Vehicles on the server without the tunnels this computer can share (saved before the server kept them):
        // sent again, so the other admins get the tunnels without a save here
        bool unshared = false;
        if (_tunnelSharingServers.contains(_serverKeyOf(_currentRoom))) {
            for (const SharedLinkConfigurationPtr &config : LinkManager::instance()->linkConfigurationList()) {
                if (config && !config->isDynamic() && (config->room() == _currentRoom) &&
                    onServer.contains(config->roomBoardId()) &&
                    !bundles.value(config->roomBoardId()).contains(QStringLiteral("tunnels")) &&
                    !WireGuardTunnel::sharedProfile(config->wireGuardProfile(), config->room()).isEmpty()) {
                    (void) _published.remove(config->roomBoardId());
                    unshared = true;
                }
            }
        }
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if ((missing || unshared) && ((nowMs - _lastRepublishMs) >= 60000)) {
            _lastRepublishMs = nowMs;
            qCInfo(RoomManagerLog) << "Room links missing from the room's vehicles, or without their tunnels:"
                                   << "sending them again";
            QTimer::singleShot(0, this, &RoomManager::publishRoomLinks);
        }
    }
}

void RoomManager::_setMembers(const QJsonObject &reply)
{
    const QJsonArray members = reply.value(QLatin1String("members")).toArray();
    const double serverNow = reply.contains(QLatin1String(kServerTimeKey))
                                 ? reply.value(QLatin1String(kServerTimeKey)).toDouble()
                                 : static_cast<double>(QDateTime::currentSecsSinceEpoch());
    QVariantList list;
    for (const QJsonValue &value : members) {
        const QJsonObject member = value.toObject();
        const double lastSeen = member.value(QLatin1String("last_seen")).toDouble();
        list.append(QVariantMap{
            {QStringLiteral("deviceId"), member.value(QLatin1String("device_id")).toString()},
            {QStringLiteral("name"), member.value(QLatin1String("name")).toString()},
            {QStringLiteral("role"), member.value(QLatin1String("role")).toString()},
            {QStringLiteral("enabled"), member.value(QLatin1String("enabled")).toBool()},
            {QStringLiteral("lastSeen"), lastSeen},
            {QStringLiteral("online"), (lastSeen > 0) && ((serverNow - lastSeen) <= kOnlineSeconds)},
            {QStringLiteral("deviceCode"), member.value(QLatin1String("device_code")).toString()},
            {QStringLiteral("boards"), member.value(QLatin1String("boards")).toArray().toVariantList()},
            {QStringLiteral("activeBoard"), member.value(QLatin1String("active_board")).toString()},
            {QStringLiteral("isMe"), member.value(QLatin1String("is_me")).toBool()},
            {QStringLiteral("tableView"), member.value(QLatin1String("table_view")).toBool()},
            {QStringLiteral("tableEdit"), member.value(QLatin1String("table_edit")).toBool()},
        });
    }
    if (list != _members) {
        _members = list;
        emit membersChanged();
    }
}

void RoomManager::_setRequests(const QJsonArray &requests)
{
    QVariantList list;
    for (const QJsonValue &value : requests) {
        const QJsonObject request = value.toObject();
        list.append(QVariantMap{
            {QStringLiteral("deviceId"), request.value(QLatin1String("device_id")).toString()},
            {QStringLiteral("name"), request.value(QLatin1String("name")).toString()},
            {QStringLiteral("requested"), request.value(QLatin1String("requested")).toDouble()},
            {QStringLiteral("deviceCode"), request.value(QLatin1String("device_code")).toString()},
        });
    }
    if (list != _requests) {
        _requests = list;
        emit membersChanged();
    }
}

// ---- admin actions on the current room -----------------------------------------------------------------------

void RoomManager::_roomRequest(const QString &method, const QString &subPath, const QJsonObject &body, const std::function<void()> &after)
{
    if (_currentRoom.isEmpty()) {
        return;
    }
    const QString roomKey = _currentRoom;
    _request(_serverKeyOf(roomKey), method, QStringLiteral("/v1/rooms/") + _roomIdOf(roomKey) + subPath, body,
             [this, roomKey, after](int status, const QJsonObject &reply) {
        if (status != 200) {
            _setError(_errorText(status, reply));
            return;
        }
        if (roomKey != _currentRoom) {
            return;
        }
        if (reply.contains(QLatin1String("members"))) {
            _setMembers(reply);
        }
        if (reply.contains(QLatin1String("requests"))) {
            _setRequests(reply.value(QLatin1String("requests")).toArray());
        }
        if (reply.contains(QLatin1String("invite_token"))) {
            _updateRoomEntry(roomKey, QVariantMap{
                {QStringLiteral("name"), reply.value(QLatin1String("name")).toString()},
                {QStringLiteral("inviteToken"), reply.value(QLatin1String("invite_token")).toString()},
            });
        }
        if (after) {
            after();
        }
        _scheduleRoomRefresh();
    });
}

void RoomManager::renameRoom(const QString &name)
{
    if (!name.trimmed().isEmpty()) {
        _roomRequest(QStringLiteral("PATCH"), QString(), QJsonObject{{QStringLiteral("name"), name.trimmed()}});
    }
}

void RoomManager::approveRequest(const QString &deviceId, bool asAdmin)
{
    _roomRequest(QStringLiteral("POST"), QStringLiteral("/requests/") + deviceId,
                 QJsonObject{{QStringLiteral("action"), QStringLiteral("approve")},
                             {QStringLiteral("role"), asAdmin ? QStringLiteral("admin") : QStringLiteral("operator")}});
}

void RoomManager::rejectRequest(const QString &deviceId)
{
    _roomRequest(QStringLiteral("POST"), QStringLiteral("/requests/") + deviceId,
                 QJsonObject{{QStringLiteral("action"), QStringLiteral("reject")}});
}

void RoomManager::setMemberEnabled(const QString &deviceId, bool enabled)
{
    _roomRequest(QStringLiteral("PATCH"), QStringLiteral("/members/") + deviceId, QJsonObject{{QStringLiteral("enabled"), enabled}});
}

void RoomManager::removeMember(const QString &deviceId)
{
    _roomRequest(QStringLiteral("DELETE"), QStringLiteral("/members/") + deviceId, QJsonObject());
}

void RoomManager::setBoardGranted(const QString &deviceId, const QString &boardId, bool granted)
{
    _roomRequest(granted ? QStringLiteral("PUT") : QStringLiteral("DELETE"),
                 QStringLiteral("/members/%1/boards/%2").arg(deviceId, boardId), QJsonObject());
}

void RoomManager::freeBoard(const QString &boardId)
{
    _roomRequest(QStringLiteral("POST"), QStringLiteral("/boards/%1/free").arg(boardId), QJsonObject());
}

void RoomManager::deleteBoard(const QString &boardId)
{
    _roomRequest(QStringLiteral("DELETE"), QStringLiteral("/boards/") + boardId, QJsonObject(), [this, boardId]() {
        (void) _published.remove(boardId);
    });
}

void RoomManager::rotateInvite()
{
    _roomRequest(QStringLiteral("POST"), QStringLiteral("/invite"), QJsonObject(),
                 [this]() { emit info(tr("The room has a new token. The old one no longer works.")); });
}

// ---- radio -----------------------------------------------------------------------------------------------------

void RoomManager::_setRadio(int status, const QJsonObject &reply)
{
    QVariantMap radio;
    if (status == 200) {
        radio[QStringLiteral("supported")] = true;
        radio[QStringLiteral("onAir")] = reply.value(QLatin1String("on_air")).toBool();
        radio[QStringLiteral("shuffle")] = reply.value(QLatin1String("shuffle")).toBool();
        // Shuffle, the queue, renaming and leveling came with a newer hub; an older one would take a shuffle
        // request for "off air"
        radio[QStringLiteral("playlistTools")] = reply.contains(QLatin1String("shuffle"));
        radio[QStringLiteral("convert")] = reply.value(QLatin1String("convert")).toBool();
        const QJsonObject next = reply.value(QLatin1String("next")).toObject();
        if (!next.isEmpty()) {
            radio[QStringLiteral("next")] = QVariantMap{
                {QStringLiteral("trackId"), next.value(QLatin1String("track_id")).toString()},
                {QStringLiteral("name"), next.value(QLatin1String("name")).toString()},
            };
        }
        const QJsonObject now = reply.value(QLatin1String("now")).toObject();
        if (!now.isEmpty()) {
            radio[QStringLiteral("now")] = QVariantMap{
                {QStringLiteral("trackId"), now.value(QLatin1String("track_id")).toString()},
                {QStringLiteral("name"), now.value(QLatin1String("name")).toString()},
                {QStringLiteral("duration"), now.value(QLatin1String("duration")).toDouble()},
                {QStringLiteral("elapsed"), now.value(QLatin1String("elapsed")).toDouble()},
            };
        }
        if (reply.contains(QLatin1String("tracks"))) {
            QVariantList tracks;
            for (const QJsonValue &value : reply.value(QLatin1String("tracks")).toArray()) {
                const QJsonObject track = value.toObject();
                tracks.append(QVariantMap{
                    {QStringLiteral("trackId"), track.value(QLatin1String("track_id")).toString()},
                    {QStringLiteral("name"), track.value(QLatin1String("name")).toString()},
                    {QStringLiteral("duration"), track.value(QLatin1String("duration")).toDouble()},
                    {QStringLiteral("size"), track.value(QLatin1String("size")).toDouble()},
                    // A hub from before leveling does not say: nothing to offer then
                    {QStringLiteral("leveled"), track.value(QLatin1String("leveled")).toBool(true)},
                });
            }
            radio[QStringLiteral("tracks")] = tracks;
            radio[QStringLiteral("queue")] = reply.value(QLatin1String("queue")).toArray().toVariantList();
            const QJsonObject leveling = reply.value(QLatin1String("leveling")).toObject();
            if (!leveling.isEmpty()) {
                radio[QStringLiteral("leveling")] = QVariantMap{
                    {QStringLiteral("done"), leveling.value(QLatin1String("done")).toInt()},
                    {QStringLiteral("total"), leveling.value(QLatin1String("total")).toInt()},
                };
            }
            radio[QStringLiteral("listeners")] = reply.value(QLatin1String("listeners")).toInt();
            radio[QStringLiteral("bytes")] = reply.value(QLatin1String("bytes")).toDouble();
            radio[QStringLiteral("maxBytes")] = reply.value(QLatin1String("max_bytes")).toDouble();
            radio[QStringLiteral("maxUpload")] = reply.value(QLatin1String("max_upload")).toDouble();
        }
    } else if (status != 0) {
        // A hub without radio answers 404; any other answer leaves the radio unknown
        radio[QStringLiteral("supported")] = false;
    } else if (!_currentRoom.isEmpty() && !reply.isEmpty()) {
        // No connection to the hub: keep what was known
        return;
    }
    if (radio != _radio) {
        _radio = radio;
        emit radioChanged();
    }
}

// ---- table of the current room ------------------------------------------------------------------------------

namespace {

// Field names of a table row: here (QML) and on the hub
const QList<QPair<QString, QString>> &tableFields()
{
    static const QList<QPair<QString, QString>> fields = {
        {QStringLiteral("date"), QStringLiteral("date")},
        {QStringLiteral("droneName"), QStringLiteral("drone_name")},
        {QStringLiteral("droneNumber"), QStringLiteral("drone_number")},
        {QStringLiteral("callsign"), QStringLiteral("callsign")},
        {QStringLiteral("starlinkNumber"), QStringLiteral("starlink_number")},
        {QStringLiteral("starlinkActivated"), QStringLiteral("starlink_activated")},
        {QStringLiteral("notes"), QStringLiteral("notes")},
        {QStringLiteral("tag"), QStringLiteral("tag")},
    };
    return fields;
}

}  // namespace

void RoomManager::_setTable(int status, const QJsonObject &reply)
{
    QVariantMap table;
    const QString error = reply.value(QLatin1String("error")).toString();
    if (status == 200) {
        table[QStringLiteral("supported")] = true;
        table[QStringLiteral("loaded")] = true;
        table[QStringLiteral("canView")] = reply.value(QLatin1String("can_view")).toBool(true);
        table[QStringLiteral("canEdit")] = reply.value(QLatin1String("can_edit")).toBool();
        // The fields the hub keeps; a hub from before the callsign does not list them
        const QJsonArray hubFields = reply.value(QLatin1String("fields")).toArray();
        QStringList fields;
        for (const auto &[name, hubName] : tableFields()) {
            if (hubFields.isEmpty() ? (name != QLatin1String("callsign")) : hubFields.contains(hubName)) {
                fields.append(name);
            }
        }
        table[QStringLiteral("fields")] = fields;
        QVariantList rows;
        for (const QJsonValue &value : reply.value(QLatin1String("rows")).toArray()) {
            const QJsonObject row = value.toObject();
            QVariantMap entry{
                {QStringLiteral("rowId"), row.value(QLatin1String("id")).toString()},
                {QStringLiteral("updatedAt"), row.value(QLatin1String("updated_at")).toDouble()},
                {QStringLiteral("updatedBy"), row.value(QLatin1String("updated_by")).toString()},
            };
            for (const auto &[name, hubName] : tableFields()) {
                entry[name] = row.value(hubName).toString();
            }
            rows.append(entry);
        }
        table[QStringLiteral("rows")] = rows;
    } else if ((status == 403) && (error == QLatin1String("no_table_access"))) {
        // The admin has not opened the table to this operator
        table[QStringLiteral("supported")] = true;
        table[QStringLiteral("loaded")] = true;
        table[QStringLiteral("canView")] = false;
        table[QStringLiteral("canEdit")] = false;
        table[QStringLiteral("rows")] = QVariantList();
    } else if ((status == 404) && (error != QLatin1String("no_room"))) {
        // A hub from before the tables
        table[QStringLiteral("supported")] = false;
        table[QStringLiteral("loaded")] = true;
    } else if ((status != 0) || !reply.isEmpty()) {
        // Not reachable for a moment, or another error: the rows shown stay
        return;
    }
    if (table != _table) {
        _table = table;
        emit tableChanged();
    }
}

void RoomManager::refreshTable()
{
    if (_currentRoom.isEmpty() || currentRole().isEmpty()) {
        _setTable(0, QJsonObject());
        return;
    }
    const QString roomKey = _currentRoom;
    const quint64 changes = _tableChanges;
    _request(_serverKeyOf(roomKey), QStringLiteral("GET"), QStringLiteral("/v1/rooms/%1/table").arg(_roomIdOf(roomKey)), QJsonObject(),
             [this, roomKey, changes](int status, const QJsonObject &reply) {
        // A read sent before a change may hold the old values; the change's own answer brings the table
        if ((roomKey == _currentRoom) && (changes == _tableChanges) && _tableWrites.isEmpty()) {
            _setTable(status, reply);
        }
    });
}

void RoomManager::_tableRequest(const QString &method, const QString &subPath, const QJsonObject &body)
{
    if (_currentRoom.isEmpty()) {
        return;
    }
    ++_tableChanges;
    // Typing saves a cell every second or so: fields of a row still waiting go out with it
    if (method == QLatin1String("PATCH")) {
        for (qsizetype i = _tableWriteSent ? 1 : 0; i < _tableWrites.size(); ++i) {
            TableWrite &write = _tableWrites[i];
            if ((write.roomKey == _currentRoom) && (write.method == method) && (write.subPath == subPath)) {
                for (auto it = body.constBegin(); it != body.constEnd(); ++it) {
                    write.body.insert(it.key(), it.value());
                }
                return;
            }
        }
    }
    _tableWrites.append(TableWrite{_currentRoom, method, subPath, body});
    _sendTableWrite();
}

void RoomManager::_sendTableWrite()
{
    while (!_tableWriteSent && !_tableWrites.isEmpty()) {
        const TableWrite write = _tableWrites.constFirst();
        if (write.roomKey != _currentRoom) {
            _tableWrites.removeFirst();
            continue;
        }
        _tableWriteSent = true;
        const QString roomKey = write.roomKey;
        _request(_serverKeyOf(roomKey), write.method,
                 QStringLiteral("/v1/rooms/%1/table%2").arg(_roomIdOf(roomKey), write.subPath), write.body,
                 [this, roomKey](int status, const QJsonObject &reply) {
            _tableWriteSent = false;
            if (!_tableWrites.isEmpty()) {
                _tableWrites.removeFirst();
            }
            if (roomKey == _currentRoom) {
                if (status != 200) {
                    _setError(_errorText(status, reply));
                    if (_tableWrites.isEmpty()) {
                        // Back to what the hub has: an edit it refused does not stay on screen
                        refreshTable();
                    }
                } else if (_tableWrites.isEmpty()) {
                    // With more changes waiting this table is already out of date: the last answer is shown
                    _setTable(status, reply);
                }
            }
            _sendTableWrite();
        });
    }
}

void RoomManager::addTableRow()
{
    _tableRequest(QStringLiteral("POST"), QStringLiteral("/rows"),
                  QJsonObject{{QStringLiteral("date"), QDate::currentDate().toString(Qt::ISODate)}});
}

void RoomManager::updateTableRow(const QString &rowId, const QVariantMap &values)
{
    QJsonObject body;
    for (const auto &[name, hubName] : tableFields()) {
        if (values.contains(name)) {
            body.insert(hubName, values.value(name).toString().trimmed());
        }
    }
    if (rowId.isEmpty() || body.isEmpty()) {
        return;
    }
    // Shown at once; the hub's answer replaces it
    QVariantList rows = _table.value(QStringLiteral("rows")).toList();
    for (QVariant &row : rows) {
        QVariantMap entry = row.toMap();
        if (entry.value(QStringLiteral("rowId")).toString() == rowId) {
            for (auto it = values.cbegin(); it != values.cend(); ++it) {
                entry[it.key()] = it.value().toString().trimmed();
            }
            row = entry;
        }
    }
    _table[QStringLiteral("rows")] = rows;
    emit tableChanged();
    _tableRequest(QStringLiteral("PATCH"), QStringLiteral("/rows/%1").arg(rowId), body);
}

void RoomManager::deleteTableRow(const QString &rowId)
{
    if (!rowId.isEmpty()) {
        _tableRequest(QStringLiteral("DELETE"), QStringLiteral("/rows/%1").arg(rowId), QJsonObject());
    }
}

void RoomManager::setMemberTableAccess(const QString &deviceId, bool view, bool edit)
{
    _roomRequest(QStringLiteral("PUT"), QStringLiteral("/members/%1/table").arg(deviceId),
                 QJsonObject{{QStringLiteral("view"), view || edit}, {QStringLiteral("edit"), edit}});
}

QString RoomManager::exportTablePdf(const QString &from, const QString &to, const QString &filePath) const
{
    const QDate fromDate = QDate::fromString(from, Qt::ISODate);
    const QDate toDate = QDate::fromString(to, Qt::ISODate);
    if (!fromDate.isValid() || !toDate.isValid() || (fromDate > toDate) || filePath.isEmpty()) {
        return tr("The period of the table is not valid.");
    }
    return RoomTablePdf::write(filePath, _table.value(QStringLiteral("rows")).toList(),
                               currentRoomInfo().value(QStringLiteral("name")).toString(), fromDate, toDate);
}

void RoomManager::refreshRadio()
{
    if (_currentRoom.isEmpty() || currentRole().isEmpty()) {
        _setRadio(0, QJsonObject());
        return;
    }
    const QString roomKey = _currentRoom;
    _request(_serverKeyOf(roomKey), QStringLiteral("GET"), QStringLiteral("/v1/rooms/%1/radio").arg(_roomIdOf(roomKey)), QJsonObject(),
             [this, roomKey](int status, const QJsonObject &reply) {
        if (roomKey == _currentRoom) {
            _setRadio(status, reply);
        }
    });
}

void RoomManager::_radioRequest(const QString &method, const QString &subPath, const QJsonObject &body)
{
    if (_currentRoom.isEmpty()) {
        return;
    }
    const QString roomKey = _currentRoom;
    _request(_serverKeyOf(roomKey), method, QStringLiteral("/v1/rooms/%1/radio%2").arg(_roomIdOf(roomKey), subPath), body,
             [this, roomKey](int status, const QJsonObject &reply) {
        if (status != 200) {
            _setError(_errorText(status, reply));
            return;
        }
        if (roomKey == _currentRoom) {
            _setRadio(status, reply);
        }
    });
}

void RoomManager::setRadioOnAir(bool onAir)
{
    _radioRequest(QStringLiteral("PATCH"), QString(), QJsonObject{{QStringLiteral("on_air"), onAir}});
}

void RoomManager::nextRadioTrack()
{
    _radioRequest(QStringLiteral("POST"), QStringLiteral("/next"), QJsonObject());
}

void RoomManager::deleteRadioTrack(const QString &trackId)
{
    _radioRequest(QStringLiteral("DELETE"), QStringLiteral("/tracks/") + trackId, QJsonObject());
}

void RoomManager::moveRadioTrack(const QString &trackId, int position)
{
    _radioRequest(QStringLiteral("POST"), QStringLiteral("/tracks/%1/move").arg(trackId), QJsonObject{{QStringLiteral("position"), position}});
}

bool RoomManager::_radioHasPlaylistTools()
{
    if (_radio.value(QStringLiteral("playlistTools")).toBool()) {
        return true;
    }
    _setError(tr("Install the new version of NX Hub on the VPS to use this."));
    return false;
}

void RoomManager::setRadioShuffle(bool shuffle)
{
    if (!_radioHasPlaylistTools()) {
        return;
    }
    _radioRequest(QStringLiteral("PATCH"), QString(), QJsonObject{{QStringLiteral("shuffle"), shuffle}});
}

void RoomManager::queueRadioTrack(const QString &trackId, bool now)
{
    if (!_radioHasPlaylistTools()) {
        return;
    }
    _radioRequest(QStringLiteral("POST"), QStringLiteral("/tracks/%1/queue").arg(trackId), QJsonObject{{QStringLiteral("now"), now}});
}

void RoomManager::unqueueRadioTrack(const QString &trackId)
{
    if (!_radioHasPlaylistTools()) {
        return;
    }
    _radioRequest(QStringLiteral("POST"), QStringLiteral("/tracks/%1/queue").arg(trackId), QJsonObject{{QStringLiteral("remove"), true}});
}

void RoomManager::renameRadioTrack(const QString &trackId, const QString &name)
{
    const QString trimmed = name.simplified();
    if (trimmed.isEmpty()) {
        _setError(tr("Enter a name for the track."));
        return;
    }
    if (!_radioHasPlaylistTools()) {
        return;
    }
    _radioRequest(QStringLiteral("PATCH"), QStringLiteral("/tracks/") + trackId, QJsonObject{{QStringLiteral("name"), trimmed}});
}

void RoomManager::levelRadioTracks()
{
    if (!_radioHasPlaylistTools()) {
        return;
    }
    _radioRequest(QStringLiteral("POST"), QStringLiteral("/level"), QJsonObject());
}

void RoomManager::_setRadioUpload(const QVariantMap &upload)
{
    if (upload != _radioUpload) {
        _radioUpload = upload;
        emit radioUploadChanged();
    }
}

void RoomManager::uploadRadioTracks(const QVariantList &files)
{
    if (currentRole() != QLatin1String("admin")) {
        return;
    }
    if (!_uploadQueue.isEmpty() || _uploadReply) {
        if (_uploadRoom != _currentRoom) {
            _setError(tr("Wait until the tracks of the other room are uploaded."));
            return;
        }
    } else {
        _uploadRoom = _currentRoom;
        _uploadCount = 0;
    }
    // Audio the server can take; a folder gives these files, in name order
    static const QStringList audioPatterns{
        QStringLiteral("*.mp3"), QStringLiteral("*.m4a"), QStringLiteral("*.aac"), QStringLiteral("*.ogg"), QStringLiteral("*.opus"),
        QStringLiteral("*.flac"), QStringLiteral("*.wav"), QStringLiteral("*.wma"),
    };
    const bool convert = _radio.value(QStringLiteral("convert")).toBool();
    const QStringList patterns = convert ? audioPatterns : QStringList{QStringLiteral("*.mp3")};
    for (const QVariant &file : files) {
        const QUrl url(file.toString());
        const QString path = url.isLocalFile() ? url.toLocalFile() : file.toString();
        if (path.isEmpty()) {
            continue;
        }
        QStringList paths;
        if (QFileInfo(path).isDir()) {
            QDirIterator it(path, patterns, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                paths.append(it.next());
            }
            paths.sort(Qt::CaseInsensitive);
            if (paths.isEmpty()) {
                _setError(tr("No audio files in %1.").arg(QFileInfo(path).fileName()));
            }
        } else {
            paths.append(path);
        }
        _uploadQueue.append(paths);
        _uploadCount += static_cast<int>(paths.size());
    }
    if (!_uploadReply) {
        _startNextUpload();
    }
}

void RoomManager::cancelRadioUpload()
{
    _uploadQueue.clear();
    _uploadRoom.clear();
    if (_uploadReply) {
        _uploadReply->abort();
    }
    _setRadioUpload(QVariantMap());
}

void RoomManager::_startNextUpload()
{
    if (_uploadQueue.isEmpty() || _roomEntry(_uploadRoom).isEmpty()) {
        _uploadQueue.clear();
        _setRadioUpload(QVariantMap());
        return;
    }

    const QString path = _uploadQueue.takeFirst();
    const int index = _uploadCount - static_cast<int>(_uploadQueue.size());
    const QFileInfo info(path);
    const double maxUpload = _radio.value(QStringLiteral("maxUpload")).toDouble();
    if ((maxUpload > 0) && (info.size() > maxUpload)) {
        _setError(tr("%1 is larger than %2 MB and was not uploaded.").arg(info.fileName()).arg(qRound(maxUpload / (1024 * 1024))));
        _startNextUpload();
        return;
    }
    QFile *const file = new QFile(path);
    if (!file->open(QIODevice::ReadOnly)) {
        delete file;
        _setError(tr("Could not open %1.").arg(info.fileName()));
        _startNextUpload();
        return;
    }

    const QString roomKey = _uploadRoom;
    QNetworkReply *const reply = _send(_serverKeyOf(roomKey), "PUT", QStringLiteral("/v1/rooms/%1/radio/tracks").arg(_roomIdOf(roomKey)),
                                       QByteArrayLiteral("application/octet-stream"), QByteArray(), file, kUploadTimeoutMs,
                                       {{QByteArrayLiteral("X-Name"), QUrl::toPercentEncoding(info.fileName())}});
    if (!reply) {
        delete file;
        _uploadQueue.clear();
        _setRadioUpload(QVariantMap());
        return;
    }
    file->setParent(reply);
    _uploadReply = reply;

    const QVariantMap progress{
        {QStringLiteral("active"), true},
        {QStringLiteral("index"), index},
        {QStringLiteral("count"), _uploadCount},
        {QStringLiteral("name"), info.completeBaseName()},
        {QStringLiteral("progress"), 0.0},
    };
    _setRadioUpload(progress);
    (void) connect(reply, &QNetworkReply::uploadProgress, this, [this, progress](qint64 sent, qint64 total) {
        QVariantMap updated = progress;
        // The last part of the bar stands for the conversion on the server
        updated[QStringLiteral("progress")] = (total > 0) ? (0.9 * static_cast<double>(sent) / static_cast<double>(total)) : 0.0;
        _setRadioUpload(updated);
    });
    _whenFinished(reply, [this, roomKey, name = info.fileName()](int status, const QJsonObject &reply) {
        _uploadReply.clear();
        if (status == 200) {
            if (roomKey == _currentRoom) {
                _setRadio(status, reply);
            }
        } else if (!_uploadRoom.isEmpty()) {
            _setError(tr("%1: %2").arg(name, _errorText(status, reply)));
        }
        _startNextUpload();
    });
}

QNetworkReply *RoomManager::openRadioStream()
{
    if (_currentRoom.isEmpty() || currentRole().isEmpty()) {
        return nullptr;
    }
    // A live stream has no end: no inactivity timeout here, the player watches for stalls itself
    return _send(_serverKeyOf(_currentRoom), "GET", QStringLiteral("/v1/rooms/%1/radio/stream").arg(_roomIdOf(_currentRoom)),
                 QByteArray(), QByteArray(), nullptr, 0);
}

// ---- publishing the admin's links ----------------------------------------------------------------------------

QJsonObject RoomManager::_packBundle(LinkConfiguration *config, QString *error) const
{
    QJsonObject link;
    if (const UDPConfiguration *const udp = qobject_cast<const UDPConfiguration *>(config)) {
        link[QStringLiteral("type")] = QStringLiteral("udp");
        link[QStringLiteral("localPort")] = udp->localPort();
        link[QStringLiteral("hosts")] = QJsonArray::fromStringList(udp->hostList());
    } else if (const TCPConfiguration *const tcp = qobject_cast<const TCPConfiguration *>(config)) {
        link[QStringLiteral("type")] = QStringLiteral("tcp");
        link[QStringLiteral("host")] = tcp->host();
        link[QStringLiteral("port")] = tcp->port();
    } else {
        *error = tr("Link \"%1\": only UDP and TCP links can be given to operators.").arg(config->name());
        return QJsonObject();
    }
    link[QStringLiteral("highLatency")] = config->isHighLatency();
    link[QStringLiteral("pingAddress")] = config->pingAddress();
    link[QStringLiteral("starlinkAddress")] = config->starlinkAddress();
    // A Pritunl profile chosen on this computer: the other computers need one of that name, or get one of its server
    link[QStringLiteral("pritunlProfile")] = config->pritunlProfile();
    link[QStringLiteral("pritunlProfileName")] = config->pritunlProfileName();
    // A folder of the room's Pritunl profiles: whoever connects gets a free one of it
    link[QStringLiteral("pritunlFolder")] = config->pritunlFolder();
    link[QStringLiteral("pritunlFolderName")] = config->pritunlFolderName();
    // A NetBird network: its name and server for everyone; its setup key apart, kept from operators until they
    // take the vehicle (the hub hands it out with the lease)
    link[QStringLiteral("netbirdNetwork")] = config->netbirdNetwork();
    link[QStringLiteral("netbirdManagementUrl")] = config->netbirdManagementUrl();
    link[QStringLiteral("boardId")] = config->boardId();
    // The other admins of the room file it under the same folder; operators group their vehicles by it too
    link[QStringLiteral("folder")] = config->folder();
    link[QStringLiteral("throttleLimitEnabled")] = config->throttleLimitEnabled();
    link[QStringLiteral("pingThreshold1Ms")] = config->pingThreshold1Ms();
    link[QStringLiteral("throttlePercent1")] = config->throttlePercent1();
    link[QStringLiteral("pingThreshold2Ms")] = config->pingThreshold2Ms();
    link[QStringLiteral("throttlePercent2")] = config->throttlePercent2();

    QJsonObject bundle{{QStringLiteral("link"), link}};
    if (!config->netbirdNetwork().trimmed().isEmpty() && !config->netbirdSetupKey().isEmpty()) {
        bundle[QStringLiteral("netbird")] = QJsonObject{{QStringLiteral("setupKey"), config->netbirdSetupKey()}};
    }

    if (!config->vehicleModel().isEmpty() && VehicleModelManager::instance()) {
        QVariantMap model = VehicleModelManager::instance()->modelForLink(config->vehicleModel(), config->room());
        // Camera passwords and addresses saved on another computer (a copied settings folder) are empty here:
        // sent, they would wipe the cameras of everyone in the room
        if (VehicleModelManager::hasUnreadableSecrets(model)) {
            *error = tr("Vehicle \"%1\" was not sent to the room: the camera passwords and addresses of its model \"%2\" "
                        "were saved on another computer and cannot be read here. Enter them again in Vehicle Models.")
                         .arg(config->name(), config->vehicleModel());
            return QJsonObject();
        }
        if (!model.isEmpty()) {
            // Which room the admin keeps it in is no business of the operators
            (void) model.remove(QStringLiteral("room"));
            bundle[QStringLiteral("model")] = QJsonObject::fromVariantMap(model);
        }
    }

    // Its video template, for the operators and the other admins: { name, settings }
    const QVariantMap videoTemplate = VideoTemplates::templateForLink(config->videoTemplate(), config->room());
    if (!videoTemplate.isEmpty()) {
        bundle[QStringLiteral("videoTemplate")] = QJsonObject::fromVariantMap(videoTemplate);
    }

    const QVariantMap copy = _copies.value(config->roomBoardId()).toMap();
    const bool fromHub = config->wireGuardProfile().startsWith(QLatin1String(kRoomRefPrefix));

    // A link without a tunnel goes to the operators as it is: they reach the vehicle directly
    if (fromHub) {
        // A copy made from the hub has no tunnel of this computer: the server side goes back as it came
        const QVariantMap wireguard = copy.value(QStringLiteral("wireguard")).toMap();
        if (!wireguard.isEmpty()) {
            bundle[QStringLiteral("wireguard")] = QJsonObject::fromVariantMap(wireguard);
        }
    } else if (!config->wireGuardProfile().isEmpty()) {
        const QVariantMap profile = WireGuardTunnel::profileSettings(config->wireGuardProfile(), config->room());
        if (profile.isEmpty()) {
            *error = tr("The WireGuard tunnel \"%1\" of link \"%2\" was not found.").arg(config->wireGuardProfile(), config->name());
            return QJsonObject();
        }
        const QString address = operatorAddress(profile.value(QStringLiteral("address")).toString());
        if (address.isEmpty()) {
            *error = tr("The WireGuard tunnel \"%1\" has no IPv4 address.").arg(config->wireGuardProfile());
            return QJsonObject();
        }
        // Only the server side of the tunnel: the operator brings his own key, and the hub sets no preshared key
        QJsonObject wireguard{{QStringLiteral("address"), address}};
        for (const char *key : {"dns", "mtu", "peerPublicKey", "endpoint", "allowedIps", "keepalive"}) {
            const QString value = profile.value(QLatin1String(key)).toString().trimmed();
            if (!value.isEmpty()) {
                wireguard[QLatin1String(key)] = value;
            }
        }
        bundle[QStringLiteral("wireguard")] = wireguard;
    }

    // The admin tunnel, for the admins of the room (the hub keeps it from the operators): its own address, used by
    // one admin at a time with his computer's key. One that cannot be used only leaves the admin view out.
    const QVariantMap adminProfile = config->adminWireGuardProfile().isEmpty()
                                         ? QVariantMap()
                                         : WireGuardTunnel::profileSettings(config->adminWireGuardProfile(), config->room());
    const QString adminAddress = firstIPv4(adminProfile.value(QStringLiteral("address")).toString());
    if (!adminAddress.isEmpty()) {
        const QVariantMap &profile = adminProfile;
        QJsonObject admin{{QStringLiteral("address"), adminAddress}};
        for (const char *key : {"dns", "mtu", "peerPublicKey", "endpoint", "allowedIps", "keepalive"}) {
            const QString value = profile.value(QLatin1String(key)).toString().trimmed();
            if (!value.isEmpty()) {
                admin[QLatin1String(key)] = value;
            }
        }
        bundle[QStringLiteral("admin")] = admin;
    } else if (fromHub && !copy.value(QStringLiteral("admin")).toMap().isEmpty()) {
        bundle[QStringLiteral("admin")] = QJsonObject::fromVariantMap(copy.value(QStringLiteral("admin")).toMap());
    }

    // The tunnels themselves, keys included, for the other admins of the room: they get the same tunnels. Only to
    // a room server that keeps them from the operators, and only tunnels whose key this computer can read.
    if (_tunnelSharingServers.contains(_serverKeyOf(config->room()))) {
        QJsonObject tunnels;
        const QVariantMap driving = fromHub ? QVariantMap()
                                            : WireGuardTunnel::sharedProfile(config->wireGuardProfile(), config->room());
        if (!driving.isEmpty()) {
            tunnels[QStringLiteral("wireguard")] = QJsonObject::fromVariantMap(driving);
        }
        const QVariantMap admin = config->adminWireGuardProfile().isEmpty()
                                      ? QVariantMap()
                                      : WireGuardTunnel::sharedProfile(config->adminWireGuardProfile(), config->room());
        if (!admin.isEmpty()) {
            tunnels[QStringLiteral("admin")] = QJsonObject::fromVariantMap(admin);
        }
        if (!tunnels.isEmpty()) {
            bundle[QStringLiteral("tunnels")] = tunnels;
        }
    }
    return bundle;
}

QJsonObject RoomManager::_publishBody(LinkConfiguration *config, QString *hash, QString *error) const
{
    const QJsonObject bundle = _packBundle(config, error);
    if (!error->isEmpty()) {
        return QJsonObject();
    }
    const QJsonObject body{{QStringLiteral("name"), config->name()}, {QStringLiteral("bundle"), bundle}};
    *hash = hashOf(QJsonObject{{QStringLiteral("room"), config->room()}, {QStringLiteral("body"), body}});
    return body;
}

void RoomManager::publishRoomLinks()
{
    bool idsChanged = false;
    QSet<QString> seenIds;
    QStringList errors;

    for (const SharedLinkConfigurationPtr &shared : LinkManager::instance()->linkConfigurationList()) {
        LinkConfiguration *const config = shared.get();
        if (!config || config->isDynamic() || config->room().isEmpty()) {
            continue;
        }
        const QVariantMap room = _roomEntry(config->room());
        if ((room.value(QStringLiteral("role")).toString() != QLatin1String("admin")) ||
            (room.value(QStringLiteral("status")).toString() != QLatin1String("active"))) {
            continue;
        }

        // A USB (serial) or Bluetooth link only works on this computer: it stays out of the room without a word
        if (!qobject_cast<UDPConfiguration *>(config) && !qobject_cast<TCPConfiguration *>(config)) {
            continue;
        }

        // A copied link carries the id of its original; it becomes a vehicle of its own
        if (config->roomBoardId().isEmpty() || seenIds.contains(config->roomBoardId())) {
            config->setRoomBoardId(newBoardId());
            idsChanged = true;
        }
        QString error;
        QString hash;
        const QJsonObject body = _publishBody(config, &hash, &error);
        if (!error.isEmpty()) {
            errors.append(error);
            continue;
        }
        const QString boardId = config->roomBoardId();
        seenIds.insert(boardId);

        const QString roomKey = config->room();
        if (_published.value(boardId) == hash) {
            continue;
        }
        const QPointer<LinkConfiguration> guard(config);
        _request(_serverKeyOf(roomKey), QStringLiteral("PUT"), QStringLiteral("/v1/rooms/%1/boards/%2").arg(_roomIdOf(roomKey), boardId), body,
                 [this, boardId, hash, roomKey, guard](int status, const QJsonObject &reply) {
            // The link came from another room, whose vehicle on the server still has its id: in this room it is a
            // vehicle of its own, with a new id
            // Deleted in this room meanwhile (by another admin, or moved out and back): it comes back as a new
            // vehicle rather than losing the link
            const QString refusal = reply.value(QLatin1String("error")).toString();
            if (((refusal == QLatin1String("other_room")) || (refusal == QLatin1String("deleted"))) && guard &&
                (guard->room() == roomKey) && (guard->roomBoardId() == boardId)) {
                qCInfo(RoomManagerLog) << "Link" << guard->name() << "is" << refusal << "on the server: new vehicle id";
                (void) _copies.remove(boardId);
                guard->setRoomBoardId(newBoardId());
                LinkManager::instance()->saveLinkConfigurationList();
                QTimer::singleShot(0, this, &RoomManager::publishRoomLinks);
                return;
            }
            if (status != 200) {
                _setError(_errorText(status, reply));
                return;
            }
            _published.insert(boardId, hash);
            // The version this computer's copy now matches: not taken from the hub again as someone else's change
            const int version = reply.value(QLatin1String("version")).toInt();
            if (version > 0) {
                QVariantMap copy = _copies.value(boardId).toMap();
                copy[QStringLiteral("version")] = version;
                _copies.insert(boardId, copy);
                _saveCopies();
            }
            if (roomKey == _currentRoom) {
                _scheduleRoomRefresh();
            }
        });
    }

    if (idsChanged) {
        LinkManager::instance()->saveLinkConfigurationList();
    }
    if (!errors.isEmpty()) {
        _setError(errors.join(QLatin1Char('\n')));
    }
}

void RoomManager::unpublishLink(LinkConfiguration *config)
{
    if (!config || config->room().isEmpty() || config->roomBoardId().isEmpty()) {
        return;
    }
    if (_roomEntry(config->room()).value(QStringLiteral("role")).toString() != QLatin1String("admin")) {
        return;
    }
    const QString roomKey = config->room();
    const QString boardId = config->roomBoardId();
    (void) _published.remove(boardId);
    _request(_serverKeyOf(roomKey), QStringLiteral("DELETE"), QStringLiteral("/v1/rooms/%1/boards/%2").arg(_roomIdOf(roomKey), boardId),
             QJsonObject(), [this, roomKey](int status, const QJsonObject &reply) {
        if ((status != 200) && (reply.value(QLatin1String("error")).toString() != QLatin1String("no_board"))) {
            _setError(_errorText(status, reply));
        }
        if (roomKey == _currentRoom) {
            _scheduleRoomRefresh();
        }
    });
}

// ---- an admin's copies of the room vehicles -------------------------------------------------------------------

LinkConfiguration *RoomManager::_adminCopy(const QString &boardId) const
{
    if (boardId.isEmpty()) {
        return nullptr;
    }
    for (const SharedLinkConfigurationPtr &config : LinkManager::instance()->linkConfigurationList()) {
        if (config && !config->fromRoom() && !config->isDynamic() && (config->room() == _currentRoom) &&
            (config->roomBoardId() == boardId)) {
            return config.get();
        }
    }
    return nullptr;
}

LinkConfiguration *RoomManager::_hubLink(const QString &boardId) const
{
    if (operatorMode()) {
        return _roomLink(boardId);
    }
    LinkConfiguration *const config = _adminCopy(boardId);
    return (config && config->wireGuardProfile().startsWith(QLatin1String(kRoomRefPrefix))) ? config : nullptr;
}

namespace {

/// The link's settings from a vehicle sent by the hub; @p wireGuardProfile is kept as given
void fillLink(LinkConfiguration *config, const QVariantMap &bundle, const QString &wireGuardProfile, const QString &room)
{
    const QVariantMap link = bundle.value(QStringLiteral("link")).toMap();
    if (TCPConfiguration *const tcp = qobject_cast<TCPConfiguration *>(config)) {
        tcp->setHost(link.value(QStringLiteral("host")).toString());
        tcp->setPort(static_cast<quint16>(link.value(QStringLiteral("port")).toUInt()));
    } else if (UDPConfiguration *const udp = qobject_cast<UDPConfiguration *>(config)) {
        udp->setLocalPort(static_cast<quint16>(link.value(QStringLiteral("localPort")).toUInt()));
        QStringList hosts;
        for (const QVariant &host : link.value(QStringLiteral("hosts")).toList()) {
            hosts.append(host.toString());
        }
        if (udp->hostList() != hosts) {
            for (const QString &host : udp->hostList()) {
                udp->removeHost(host);
            }
            for (const QString &host : std::as_const(hosts)) {
                udp->addHost(host);
            }
        }
    }
    config->setHighLatency(link.value(QStringLiteral("highLatency")).toBool());
    config->setTunnelSettings(wireGuardProfile,
                              link.value(QStringLiteral("pingAddress")).toString(),
                              link.value(QStringLiteral("boardId")).toString(),
                              link.value(QStringLiteral("throttleLimitEnabled")).toBool(),
                              link.value(QStringLiteral("pingThreshold1Ms"), 300).toInt(),
                              link.value(QStringLiteral("throttlePercent1"), 50).toInt(),
                              link.value(QStringLiteral("pingThreshold2Ms"), 600).toInt(),
                              link.value(QStringLiteral("throttlePercent2"), 25).toInt());
    config->setStarlinkAddress(link.value(QStringLiteral("starlinkAddress")).toString());
    config->setPritunlProfile(link.value(QStringLiteral("pritunlProfile")).toString(),
                              link.value(QStringLiteral("pritunlProfileName")).toString());
    config->setPritunlFolder(link.value(QStringLiteral("pritunlFolder")).toString(),
                             link.value(QStringLiteral("pritunlFolderName")).toString());
    // The other admins get the setup key with the vehicle; an operator only when he takes it
    config->setNetbird(link.value(QStringLiteral("netbirdNetwork")).toString(),
                       link.value(QStringLiteral("netbirdManagementUrl")).toString(),
                       bundle.value(QStringLiteral("netbird")).toMap().value(QStringLiteral("setupKey")).toString());
    // A vehicle changed by an admin on a version without folders keeps the folder it has here
    if (link.contains(QStringLiteral("folder"))) {
        config->setFolder(link.value(QStringLiteral("folder")).toString());
    }

    // The model goes among the room's models under its own name, replacing an older one of that name
    QString model;
    if (VehicleModelManager::instance()) {
        model = VehicleModelManager::instance()->adoptRoomModel(bundle.value(QStringLiteral("model")).toMap(), room,
                                                                config->vehicleModel());
    }
    config->setVehicleModel(model);
    // And its video template among the room's templates, the same way
    config->setVideoTemplate(VideoTemplates::adoptRoomTemplate(bundle.value(QStringLiteral("videoTemplate")).toMap(), room));
}

}  // namespace

LinkConfiguration *RoomManager::_createAdminCopy(const QString &boardId, const QString &name, const QVariantMap &bundle) const
{
    LinkConfiguration *config = nullptr;
    if (bundle.value(QStringLiteral("link")).toMap().value(QStringLiteral("type")).toString() == QLatin1String("tcp")) {
        config = new TCPConfiguration(name);
    } else {
        config = new UDPConfiguration(name);
    }
    config->setRoom(_currentRoom);
    config->setRoomBoardId(boardId);
    // No tunnel of this computer: connected through the hub with this computer's key, never on its own at start
    const bool tunnel = !bundle.value(QStringLiteral("wireguard")).toMap().isEmpty();
    fillLink(config, bundle, tunnel ? (QLatin1String(kRoomRefPrefix) + boardId) : QString(), _currentRoom);
    config->setAutoConnect(false);
    return config;
}

LinkConfiguration *RoomManager::_applyBundle(LinkConfiguration *config, const QString &name, const QVariantMap &bundle) const
{
    const QString boardId = config->roomBoardId();
    const bool tunnel = !bundle.value(QStringLiteral("wireguard")).toMap().isEmpty();
    // This computer's own tunnel stays; a copy made from the hub follows the hub
    const QString profile = (config->wireGuardProfile().isEmpty() || config->wireGuardProfile().startsWith(QLatin1String(kRoomRefPrefix)))
                                ? (tunnel ? (QLatin1String(kRoomRefPrefix) + boardId) : QString())
                                : config->wireGuardProfile();

    const bool tcp = (bundle.value(QStringLiteral("link")).toMap().value(QStringLiteral("type")).toString() == QLatin1String("tcp"));
    if (tcp != (qobject_cast<TCPConfiguration *>(config) != nullptr)) {
        // Another kind of link: a new one takes its place
        LinkConfiguration *const replacement = _createAdminCopy(boardId, name, bundle);
        fillLink(replacement, bundle, profile, config->room());
        replacement->setProperty("adminWireGuardProfile", config->adminWireGuardProfile());
        replacement->setAutoConnect(config->isAutoConnect());
        LinkManager::instance()->removeConfiguration(config);
        (void) LinkManager::instance()->addConfiguration(replacement);
        return replacement;
    }
    config->setName(name);
    fillLink(config, bundle, profile, config->room());
    return config;
}

bool RoomManager::_adoptTunnels(LinkConfiguration *config, const QVariantMap &bundle) const
{
    const QVariantMap tunnels = bundle.value(QStringLiteral("tunnels")).toMap();
    // Connected through the hub right now: taken at a later refresh, once the link closed
    if (!config || tunnels.isEmpty() || (config->viaHub() && config->link())) {
        return false;
    }
    const QString boardId = config->roomBoardId();
    bool changed = false;
    const QVariantMap driving = tunnels.value(QStringLiteral("wireguard")).toMap();
    if (!driving.isEmpty()) {
        const QString name =
            WireGuardTunnel::adoptSharedProfile(config->room(), boardId, false, config->wireGuardProfile(), driving);
        if (!name.isEmpty() && (name != config->wireGuardProfile())) {
            config->setProperty("wireGuardProfile", name);
            changed = true;
        }
    }
    const QVariantMap admin = tunnels.value(QStringLiteral("admin")).toMap();
    if (!admin.isEmpty()) {
        const QString name =
            WireGuardTunnel::adoptSharedProfile(config->room(), boardId, true, config->adminWireGuardProfile(), admin);
        if (!name.isEmpty() && (name != config->adminWireGuardProfile())) {
            config->setProperty("adminWireGuardProfile", name);
            changed = true;
        }
    }
    if (changed) {
        qCInfo(RoomManagerLog) << "Room vehicle" << config->name() << "uses the tunnels shared by the admins:"
                               << config->wireGuardProfile() << config->adminWireGuardProfile();
    }
    return changed;
}

void RoomManager::_syncAdminCopies(const QJsonArray &boards, const QJsonArray &deleted)
{
    LinkManager *const linkManager = LinkManager::instance();
    if (!linkManager) {
        return;
    }
    bool linksChanged = false;
    bool copiesChanged = false;
    QStringList added;
    QStringList updated;
    QStringList removed;

    // Deleted by an admin of the room: the copy here goes too
    for (const QJsonValue &value : deleted) {
        const QString id = value.toString();
        if (LinkConfiguration *const config = _adminCopy(id)) {
            if (id == _activeBoard) {
                _endLease(false);
            }
            removed.append(config->name());
            linkManager->removeConfiguration(config);
        }
        (void) _published.remove(id);
        copiesChanged |= (_copies.remove(id) > 0);
        WireGuardTunnel::removeSharedProfiles(_currentRoom, id);
    }

    QStringList taken;
    for (const QJsonValue &value : boards) {
        const QJsonObject board = value.toObject();
        const QString id = board.value(QLatin1String("board_id")).toString();
        const QString name = board.value(QLatin1String("name")).toString();
        const int version = board.value(QLatin1String("version")).toInt();
        const QVariantMap bundle = board.value(QLatin1String("bundle")).toObject().toVariantMap();
        if (id.isEmpty() || bundle.isEmpty()) {
            continue;
        }

        const QVariantMap before = _copies.value(id).toMap();
        QVariantMap copy = before;
        LinkConfiguration *const config = _adminCopy(id);
        if (!config) {
            // Only from a room server that tells who saved each vehicle; one this computer saved last but has no
            // link of any more is an old vehicle it left behind (Access lists it, to delete)
            if (!board.contains(QLatin1String("updated_by_me")) || board.value(QLatin1String("updated_by_me")).toBool()) {
                continue;
            }
            (void) linkManager->addConfiguration(_createAdminCopy(id, name, bundle));
            added.append(name);
            taken.append(id);
        } else if (!before.contains(QStringLiteral("version"))) {
            // This computer's own link, met for the first time: it stays as it is, and a difference goes to the hub
            // with its next save
        } else if (version > before.value(QStringLiteral("version")).toInt()) {
            (void) _applyBundle(config, name, bundle);
            updated.append(name);
            taken.append(id);
        }
        // The tunnels the admins share: with each new version, once for a copy still connected through the hub
        // (made before they were shared), and for a tunnel the link names but this room does not have (lost to an
        // older version, which let a vehicle's admin tunnel replace its driving one). Not otherwise, so an edit
        // here waiting to be sent is not undone.
        LinkConfiguration *const current = _adminCopy(id);
        const QVariantMap shared = bundle.value(QStringLiteral("tunnels")).toMap();
        const auto missing = [current](const QString &profile) {
            return profile.isEmpty() ||
                   (!profile.startsWith(QLatin1String(kRoomRefPrefix)) && !WireGuardTunnel::hasProfile(profile, current->room()));
        };
        if (current && (taken.contains(id) || current->wireGuardProfile().startsWith(QLatin1String(kRoomRefPrefix)) ||
                        (missing(current->wireGuardProfile()) && shared.contains(QStringLiteral("wireguard"))) ||
                        (missing(current->adminWireGuardProfile()) && shared.contains(QStringLiteral("admin"))))) {
            linksChanged |= _adoptTunnels(current, bundle);
        }
        copy[QStringLiteral("version")] = qMax(version, before.value(QStringLiteral("version")).toInt());
        copy[QStringLiteral("wireguard")] = bundle.value(QStringLiteral("wireguard")).toMap();
        copy[QStringLiteral("admin")] = bundle.value(QStringLiteral("admin")).toMap();
        if (copy != before) {
            _copies.insert(id, copy);
            copiesChanged = true;
        }
    }
    linksChanged |= !added.isEmpty() || !updated.isEmpty();

    if (linksChanged) {
        linkManager->saveLinkConfigurationList();
    }
    if (copiesChanged) {
        _saveCopies();
    }
    // What was just taken from the hub is not sent back to it
    for (const QString &id : std::as_const(taken)) {
        LinkConfiguration *const config = _adminCopy(id);
        QString hash;
        QString error;
        if (config && !_publishBody(config, &hash, &error).isEmpty()) {
            _published.insert(id, hash);
        }
    }
    if (!added.isEmpty() || !updated.isEmpty() || !removed.isEmpty()) {
        qCInfo(RoomManagerLog) << "Room vehicles from the hub, added:" << added << "changed:" << updated
                               << "deleted:" << removed;
    }
}

void RoomManager::_removeAdminCopies()
{
    LinkManager *const linkManager = LinkManager::instance();
    if (!linkManager || _currentRoom.isEmpty()) {
        return;
    }
    QList<LinkConfiguration *> copies;
    for (const SharedLinkConfigurationPtr &config : linkManager->linkConfigurationList()) {
        // A copy made from the hub: connected through it, or through the tunnels the admins shared
        if (config && !config->fromRoom() && !config->isDynamic() && (config->room() == _currentRoom) &&
            (config->wireGuardProfile().startsWith(QLatin1String(kRoomRefPrefix)) ||
             WireGuardTunnel::isSharedFor(config->wireGuardProfile(), config->room(), config->roomBoardId()))) {
            copies.append(config.get());
        }
    }
    for (LinkConfiguration *const config : std::as_const(copies)) {
        const QString id = config->roomBoardId();
        // The shared tunnels, with their keys, are the room's admins' only
        WireGuardTunnel::removeSharedProfiles(_currentRoom, id);
        qCInfo(RoomManagerLog) << "Copy of room vehicle" << config->name() << "removed: no admin rights in the room";
        if (id == _activeBoard) {
            _endLease(false);
        }
        (void) _copies.remove(id);
        (void) _published.remove(id);
        linkManager->removeConfiguration(config);
    }
    if (!copies.isEmpty()) {
        _saveCopies();
    }
}

// ---- the operator's room links -------------------------------------------------------------------------------

LinkConfiguration *RoomManager::_roomLink(const QString &boardId) const
{
    for (const SharedLinkConfigurationPtr &config : LinkManager::instance()->linkConfigurationList()) {
        if (config && config->fromRoom() && (config->roomBoardId() == boardId)) {
            return config.get();
        }
    }
    return nullptr;
}

LinkConfiguration *RoomManager::_createRoomLink(const QString &boardId, const QString &name, const QVariantMap &bundle) const
{
    const QVariantMap link = bundle.value(QStringLiteral("link")).toMap();
    LinkConfiguration *config = nullptr;
    if (link.value(QStringLiteral("type")).toString() == QLatin1String("tcp")) {
        TCPConfiguration *const tcp = new TCPConfiguration(name);
        tcp->setHost(link.value(QStringLiteral("host")).toString());
        tcp->setPort(static_cast<quint16>(link.value(QStringLiteral("port")).toUInt()));
        config = tcp;
    } else {
        UDPConfiguration *const udp = new UDPConfiguration(name);
        udp->setLocalPort(static_cast<quint16>(link.value(QStringLiteral("localPort")).toUInt()));
        for (const QVariant &host : link.value(QStringLiteral("hosts")).toList()) {
            udp->addHost(host.toString());
        }
        config = udp;
    }

    const QString ref = QLatin1String(kRoomRefPrefix) + boardId;
    config->setHighLatency(link.value(QStringLiteral("highLatency")).toBool());
    config->setVehicleModel(bundle.value(QStringLiteral("model")).toMap().isEmpty() ? QString() : ref);
    // Its video template stays with the vehicle as it came (videoTemplateForBoard)
    config->setVideoTemplate(bundle.value(QStringLiteral("videoTemplate")).toMap().isEmpty() ? QString() : ref);
    config->setTunnelSettings(bundle.value(QStringLiteral("wireguard")).toMap().isEmpty() ? QString() : ref,
                              link.value(QStringLiteral("pingAddress")).toString(),
                              link.value(QStringLiteral("boardId")).toString(),
                              link.value(QStringLiteral("throttleLimitEnabled")).toBool(),
                              link.value(QStringLiteral("pingThreshold1Ms"), 300).toInt(),
                              link.value(QStringLiteral("throttlePercent1"), 50).toInt(),
                              link.value(QStringLiteral("pingThreshold2Ms"), 600).toInt(),
                              link.value(QStringLiteral("throttlePercent2"), 25).toInt());
    config->setStarlinkAddress(link.value(QStringLiteral("starlinkAddress")).toString());
    config->setPritunlProfile(link.value(QStringLiteral("pritunlProfile")).toString(),
                              link.value(QStringLiteral("pritunlProfileName")).toString());
    config->setNetbird(link.value(QStringLiteral("netbirdNetwork")).toString(),
                       link.value(QStringLiteral("netbirdManagementUrl")).toString(),
                       bundle.value(QStringLiteral("netbird")).toMap().value(QStringLiteral("setupKey")).toString());
    config->setFolder(link.value(QStringLiteral("folder")).toString());
    config->setFromRoom(boardId);
    // The room it came from: the connect menu shows the vehicles of the current room only
    config->setRoom(_currentRoom);
    return config;
}

void RoomManager::_rebuildRoomLinks()
{
    LinkManager *const linkManager = LinkManager::instance();
    QSet<QString> present;
    QStringList removed;
    QStringList added;

    for (const SharedLinkConfigurationPtr &shared : linkManager->linkConfigurationList()) {
        LinkConfiguration *const config = shared.get();
        if (!config || !config->fromRoom()) {
            continue;
        }
        const QString id = config->roomBoardId();
        // A vehicle of another room never stays, whatever brought it here
        const bool available = (config->room() == _currentRoom) && _boardBundles.contains(id);
        if (available && (_linkVersions.value(id) == _boardVersions.value(id))) {
            present.insert(id);
            continue;
        }
        if (config->link() && available) {
            // Changed by the admin while connected: rebuilt once the link closes
            present.insert(id);
            continue;
        }
        if (id == _activeBoard) {
            // The vehicle was taken away from this operator while connected
            _endLease(false);
            emit connectFailed(tr("The admin took vehicle %1 away from you.").arg(config->name()));
        }
        (void) _linkVersions.remove(id);
        removed.append(config->name() + ((config->room() == _currentRoom) ? QString() : QStringLiteral(" (other room)")));
        linkManager->removeConfiguration(config);
    }

    QVariantMap models;
    for (auto it = _boardBundles.cbegin(); it != _boardBundles.cend(); ++it) {
        const QVariantMap model = it.value().value(QStringLiteral("model")).toMap();
        if (!model.isEmpty()) {
            models.insert(QLatin1String(kRoomRefPrefix) + it.key(), model);
        }
        if (present.contains(it.key())) {
            continue;
        }
        LinkConfiguration *const config = _createRoomLink(it.key(), _boardNames.value(it.key()), it.value());
        (void) linkManager->addConfiguration(config);
        _linkVersions.insert(it.key(), _boardVersions.value(it.key()));
        added.append(config->name());
    }
    if (!removed.isEmpty() || !added.isEmpty()) {
        qCInfo(RoomManagerLog) << "Room vehicles of" << _roomEntry(_currentRoom).value(QStringLiteral("name")).toString()
                               << "added:" << added << "removed:" << removed;
    }

    _roomModels = models;
    _applyRoomModels();
}

void RoomManager::_applyRoomModels()
{
    if (VehicleModelManager::instance()) {
        VehicleModelManager::instance()->setRoomModels(_roomModels);
    }
}

void RoomManager::_removeRoomLinks()
{
    LinkManager *const linkManager = LinkManager::instance();
    if (!linkManager) {
        return;
    }
    for (const SharedLinkConfigurationPtr &shared : linkManager->linkConfigurationList()) {
        if (shared && shared->fromRoom()) {
            if (shared->roomBoardId() == _activeBoard) {
                _endLease(true);
            }
            linkManager->removeConfiguration(shared.get());
        }
    }
    _linkVersions.clear();
    _roomModels.clear();
    _applyRoomModels();
}

// ---- connecting as an operator -------------------------------------------------------------------------------

QString RoomManager::_ensureTunnel(const QString &boardId, const QVariantMap &bundle)
{
    QString tunnel;
    return _installDeviceTunnel(boardId, bundle.value(QStringLiteral("wireguard")).toMap(), &tunnel);
}

QString RoomManager::ensureAdminTunnel(const QString &boardId, QString *tunnel)
{
    const QVariantMap admin = _boardBundles.value(boardId).value(QStringLiteral("admin")).toMap();
    if (admin.isEmpty()) {
        return tr("The vehicle has no admin tunnel.");
    }
    return _installDeviceTunnel(QLatin1String(kAdminTunnelPrefix) + boardId, admin, tunnel);
}

QString RoomManager::_installDeviceTunnel(const QString &key, const QVariantMap &serverSide, QString *tunnelOut)
{
    QVariantMap settings = serverSide;
    tunnelOut->clear();
    if (settings.isEmpty()) {
        return QString();
    }
    QString error;
    const QString privateKey = _devicePrivateKey(&error);
    if (privateKey.isEmpty()) {
        return error;
    }

    QJsonObject hashed = QJsonObject::fromVariantMap(settings);
    hashed[QStringLiteral("devicePublicKey")] = _devicePublicKey(nullptr);
    const QString hash = hashOf(hashed);

    const QVariantMap stored = _tunnels.value(key).toMap();
    QString tunnel = stored.value(QStringLiteral("tunnel")).toString();
    if (tunnel.isEmpty()) {
        tunnel = WireGuardTunnel::tunnelNameForLink(QStringLiteral("room-") + key);
    }
    *tunnelOut = tunnel;
    if ((stored.value(QStringLiteral("hash")).toString() == hash) && (WireGuardTunnel::state(tunnel) != WireGuardTunnel::State::NotInstalled)) {
        return QString();
    }

    // Registering the tunnel with Windows asks for administrator rights once per vehicle (and again when the
    // admin changes its tunnel)
    settings[QStringLiteral("privateKey")] = privateKey;
    (void) settings.remove(QStringLiteral("presharedKey"));
    const QString installError = WireGuardTunnel::installFromSettings(tunnel, settings);
    if (!installError.isEmpty()) {
        return installError;
    }
    _tunnels.insert(key, QVariantMap{{QStringLiteral("tunnel"), tunnel}, {QStringLiteral("hash"), hash}});
    _saveTunnels();
    return QString();
}

// ---- Pritunl profiles of the room -----------------------------------------------------------------------------

void RoomManager::_setPritunlPool(int status, const QJsonObject &reply)
{
    QVariantMap pool;
    pool[QStringLiteral("supported")] = _pritunlPoolServers.contains(_serverKeyOf(_currentRoom)) ||
                                        reply.contains(QLatin1String("folders"));
    pool[QStringLiteral("loaded")] = (status == 200) && reply.contains(QLatin1String("folders"));

    QHash<QString, QVariantList> profiles;
    QHash<QString, int> free;
    for (const QJsonValue &value : reply.value(QLatin1String("profiles")).toArray()) {
        const QJsonObject profile = value.toObject();
        const QString folderId = profile.value(QLatin1String("folder")).toString();
        const QString heldBy = profile.value(QLatin1String("held_by")).toString();
        // Held by a device the server has forgotten the name of: in use all the same
        const bool held = !heldBy.isEmpty() || (profile.value(QLatin1String("since")).toDouble() > 0);
        profiles[folderId].append(QVariantMap{
            {QStringLiteral("profileId"), profile.value(QLatin1String("id")).toString()},
            {QStringLiteral("name"), profile.value(QLatin1String("name")).toString()},
            {QStringLiteral("filename"), profile.value(QLatin1String("filename")).toString()},
            {QStringLiteral("wireGuard"), profile.value(QLatin1String("mode")).toString() == QLatin1String("wg")},
            {QStringLiteral("held"), held},
            {QStringLiteral("heldBy"), heldBy},
            {QStringLiteral("heldOn"), profile.value(QLatin1String("held_on")).toString()},
            {QStringLiteral("since"), profile.value(QLatin1String("since")).toDouble()},
        });
        free[folderId] += held ? 0 : 1;
    }
    QVariantList folders;
    for (const QJsonValue &value : reply.value(QLatin1String("folders")).toArray()) {
        const QString folderId = value.toObject().value(QLatin1String("id")).toString();
        folders.append(QVariantMap{
            {QStringLiteral("folderId"), folderId},
            {QStringLiteral("name"), value.toObject().value(QLatin1String("name")).toString()},
            {QStringLiteral("free"), free.value(folderId)},
            {QStringLiteral("profiles"), profiles.value(folderId)},
        });
    }
    pool[QStringLiteral("folders")] = folders;
    if (pool != _pritunlPool) {
        _pritunlPool = pool;
        emit pritunlPoolChanged();
    }
}

void RoomManager::refreshPritunlPool()
{
    if (_currentRoom.isEmpty() || (currentRole() != QLatin1String("admin"))) {
        _setPritunlPool(0, QJsonObject());
        return;
    }
    const QString roomKey = _currentRoom;
    _request(_serverKeyOf(roomKey), QStringLiteral("GET"), QStringLiteral("/v1/rooms/%1/pritunl").arg(_roomIdOf(roomKey)),
             QJsonObject(), [this, roomKey](int status, const QJsonObject &reply) {
        // Without internet the last list stays
        if ((roomKey == _currentRoom) && ((status != 0) || !_pritunlPool.value(QStringLiteral("loaded")).toBool())) {
            _setPritunlPool(status, reply);
        }
    });
}

void RoomManager::_changePritunl(const QString &method, const QString &path, const QJsonObject &body, const QString &what,
                                 const std::function<void()> &done)
{
    if (_currentRoom.isEmpty() || (currentRole() != QLatin1String("admin"))) {
        return;
    }
    const QString roomKey = _currentRoom;
    _request(_serverKeyOf(roomKey), method, QStringLiteral("/v1/rooms/%1/%2").arg(_roomIdOf(roomKey), path), body,
             [this, roomKey, what, done](int status, const QJsonObject &reply) {
        // Deleted by another admin already is as good as deleted
        if ((status != 200) && (status != 404)) {
            const QString error = _errorText(status, reply);
            _setError(what.isEmpty() ? error : QStringLiteral("%1: %2").arg(what, error));
        } else if ((status == 200) && done) {
            done();
        }
        if (roomKey == _currentRoom) {
            refreshPritunlPool();
        }
    });
}

void RoomManager::addPritunlFolder(const QString &name)
{
    _setError(QString());
    _changePritunl(QStringLiteral("POST"), QStringLiteral("pritunl-folders"),
                   QJsonObject{{QStringLiteral("name"), name.trimmed()}});
}

void RoomManager::renamePritunlFolder(const QString &folderId, const QString &name)
{
    _setError(QString());
    _changePritunl(QStringLiteral("PATCH"), QStringLiteral("pritunl-folders/") + folderId,
                   QJsonObject{{QStringLiteral("name"), name.trimmed()}}, QString(), [this, folderId, name]() {
        // The links find the folder by its id; the name in them is what they show
        bool changed = false;
        for (const SharedLinkConfigurationPtr &config : LinkManager::instance()->linkConfigurationList()) {
            if (config && !config->isDynamic() && (config->pritunlFolder() == folderId)) {
                config->setPritunlFolder(folderId, name.trimmed());
                changed = true;
            }
        }
        if (changed) {
            LinkManager::instance()->saveLinkConfigurationList();
            publishRoomLinks();
        }
    });
}

void RoomManager::deletePritunlFolder(const QString &folderId)
{
    _setError(QString());
    _changePritunl(QStringLiteral("DELETE"), QStringLiteral("pritunl-folders/") + folderId, QJsonObject());
}

void RoomManager::addPritunlProfiles(const QString &folderId, const QVariantList &files)
{
    _setError(QString());
    QStringList sent;
    for (const QVariant &file : files) {
        const QUrl url(file.toString());
        QString path = url.isLocalFile() ? url.toLocalFile() : file.toString();
        QString error;
        const QByteArray data = PritunlTunnel::readProfileFile(path, error);
        if (!error.isEmpty()) {
            _setError(error);
            continue;
        }
        // Both files of one profile picked
        if (sent.contains(path)) {
            continue;
        }
        sent.append(path);
        const QString filename = QFileInfo(path).fileName();
        _changePritunl(QStringLiteral("POST"), QStringLiteral("pritunl"),
                       QJsonObject{
                           {QStringLiteral("folder"), folderId},
                           {QStringLiteral("filename"), filename},
                           {QStringLiteral("data"), QString::fromLatin1(data.toBase64())},
                       },
                       filename);
    }
}

void RoomManager::deletePritunlProfile(const QString &profileId)
{
    if (!profileId.isEmpty()) {
        _setError(QString());
        _changePritunl(QStringLiteral("DELETE"), QStringLiteral("pritunl/") + profileId, QJsonObject());
    }
}

void RoomManager::takePritunl(const QString &roomKey, const QString &folderId, const QString &folderName, const Done &done)
{
    _request(_serverKeyOf(roomKey), QStringLiteral("POST"), QStringLiteral("/v1/rooms/%1/pritunl/take").arg(_roomIdOf(roomKey)),
             QJsonObject{{QStringLiteral("folder"), folderId}, {QStringLiteral("folder_name"), folderName}},
             [done](int status, const QJsonObject &reply) {
        if ((status == 404) && (reply.value(QLatin1String("error")).toString() == QLatin1String("not_found"))) {
            done(status, QJsonObject{{QStringLiteral("error"), QStringLiteral("old_hub")}});
            return;
        }
        done(status, reply);
    });
}

void RoomManager::keepPritunl(const QString &roomKey, const QString &profileId, const Done &done)
{
    _request(_serverKeyOf(roomKey), QStringLiteral("POST"),
             QStringLiteral("/v1/rooms/%1/pritunl/%2/heartbeat").arg(_roomIdOf(roomKey), profileId), QJsonObject(), done);
}

void RoomManager::givePritunlBack(const QString &roomKey, const QString &profileId)
{
    _request(_serverKeyOf(roomKey), QStringLiteral("POST"),
             QStringLiteral("/v1/rooms/%1/pritunl/%2/release").arg(_roomIdOf(roomKey), profileId), QJsonObject(),
             [](int, const QJsonObject &) {});
}

void RoomManager::connectBoard(const QString &boardId)
{
    const bool allowed = operatorMode() || (currentRole() == QLatin1String("admin"));
    if (!allowed || !_connectingBoard.isEmpty() || (boardId == _activeBoard)) {
        return;
    }
    if (!_hubLink(boardId) || !_boardBundles.contains(boardId)) {
        emit connectFailed(tr("This vehicle is no longer available."));
        return;
    }
    QString error;
    if (_devicePublicKey(&error).isEmpty()) {
        emit connectFailed(error);
        return;
    }
    // One vehicle at a time: the hub gives back any other vehicle this computer holds
    if (!_activeBoard.isEmpty()) {
        disconnectBoard();
    }

    _connectingBoard = boardId;
    emit activeBoardChanged();

    const QString serverKey = _serverKeyOf(_currentRoom);
    _request(serverKey, QStringLiteral("POST"), QStringLiteral("/v1/boards/%1/occupy").arg(boardId), QJsonObject(),
             [this, boardId, serverKey](int status, const QJsonObject &reply) {
        const QString leaseId = reply.value(QLatin1String("lease_id")).toString();
        const auto giveBack = [this, serverKey, boardId, leaseId]() {
            _request(serverKey, QStringLiteral("POST"), QStringLiteral("/v1/boards/%1/release").arg(boardId),
                     QJsonObject{{QStringLiteral("lease_id"), leaseId}}, [](int, const QJsonObject &) {});
        };

        if (_connectingBoard != boardId) {
            // Cancelled while waiting
            if (status == 200) {
                giveBack();
            }
            return;
        }
        if (status != 200) {
            _failConnect(_errorText(status, reply));
            return;
        }

        if (!_hubLink(boardId)) {
            giveBack();
            _failConnect(tr("This vehicle is no longer available."));
            return;
        }
        const int heartbeatSeconds = reply.value(QLatin1String("heartbeat_s")).toInt(20);
        // A vehicle on a NetBird network: its setup key comes with the lease, to register this computer once
        const QString netbirdKey = reply.value(QLatin1String("netbird")).toObject().value(QLatin1String("setupKey")).toString();
        if (!netbirdKey.isEmpty()) {
            LinkConfiguration *const linkConfig = _hubLink(boardId);
            linkConfig->setNetbird(linkConfig->netbirdNetwork(), linkConfig->netbirdManagementUrl(), netbirdKey);
        }
        // A vehicle reached through Pritunl came with one of the room's operator profiles: it goes into Pritunl
        // Client first, and the vehicle's link connects it
        const QJsonObject pritunl = reply.value(QLatin1String("pritunl")).toObject();
        if (pritunl.isEmpty()) {
            _connectOccupied(boardId, serverKey, leaseId, heartbeatSeconds, QString());
            return;
        }
        const QString leasedName = pritunl.value(QLatin1String("name")).toString();
        PritunlTunnel::adoptLeased(leasedName,
                                   pritunl.value(QLatin1String("filename")).toString(),
                                   QByteArray::fromBase64(pritunl.value(QLatin1String("data")).toString().toLatin1()),
                                   pritunl.value(QLatin1String("mode")).toString(),
                                   [this, boardId, serverKey, leaseId, heartbeatSeconds, leasedName, giveBack](
                                       const QString &error, const QString &id, const QString &name) {
            LinkConfiguration *const config = _hubLink(boardId);
            if (!error.isEmpty() || !config || (_connectingBoard != boardId)) {
                giveBack();
                if (error.isEmpty()) {
                    PritunlTunnel::releaseLeased(leasedName);
                }
                if (_connectingBoard == boardId) {
                    _failConnect(error.isEmpty() ? tr("This vehicle is no longer available.") : error);
                }
                return;
            }
            config->setPritunlProfile(id, name);
            _connectOccupied(boardId, serverKey, leaseId, heartbeatSeconds, leasedName);
        });
    });
}

void RoomManager::_connectOccupied(const QString &boardId, const QString &serverKey, const QString &leaseId,
                                   int heartbeatSeconds, const QString &pritunl)
{
    const auto giveBack = [this, serverKey, boardId, leaseId, pritunl]() {
        _request(serverKey, QStringLiteral("POST"), QStringLiteral("/v1/boards/%1/release").arg(boardId),
                 QJsonObject{{QStringLiteral("lease_id"), leaseId}}, [](int, const QJsonObject &) {});
        PritunlTunnel::releaseLeased(pritunl);
    };
    LinkConfiguration *const config = _hubLink(boardId);
    if (!config) {
        giveBack();
        _failConnect(tr("This vehicle is no longer available."));
        return;
    }
    if (pritunl.isEmpty()) {
        // Without one of the room's profiles: the profile the vehicle's admin chose, by its name on this computer
        const QVariantMap link = _boardBundles.value(boardId).value(QStringLiteral("link")).toMap();
        config->setPritunlProfile(link.value(QStringLiteral("pritunlProfile")).toString(),
                                  link.value(QStringLiteral("pritunlProfileName")).toString());
    }
    const QString tunnelError = _ensureTunnel(boardId, _boardBundles.value(boardId));
    if (!tunnelError.isEmpty()) {
        giveBack();
        _failConnect(tunnelError);
        return;
    }
    _applyRoomModels();
    SharedLinkConfigurationPtr shared = sharedConfig(config);
    if (shared) {
        // Switched on by the operator: kept until switched off, waiting for a vehicle that is off or booting
        shared->setSuppressAutoReconnect(false);
        shared->resetReconnectBackoff();
        shared->setAutoConnectStarted(true);
    }
    if (!shared || !LinkManager::instance()->createConnectedLink(shared)) {
        if (shared) {
            shared->setAutoConnectStarted(false);
        }
        // LinkManager has told the user what went wrong
        giveBack();
        _failConnect(QString());
        return;
    }
    _connectingBoard.clear();
    _startLease(boardId, serverKey, leaseId, heartbeatSeconds, config);
    _leasePritunl = pritunl;
}

bool RoomManager::hubAdminTunnel(const QString &boardId) const
{
    return !_boardBundles.value(boardId).value(QStringLiteral("admin")).toMap().isEmpty();
}

void RoomManager::requestWatch(const QString &boardId, const Done &done)
{
    QString error;
    if (_devicePublicKey(&error).isEmpty()) {
        done(400, QJsonObject{{QStringLiteral("error"), QStringLiteral("bad_key")}, {QStringLiteral("message"), error}});
        return;
    }
    _request(_serverKeyOf(_currentRoom), QStringLiteral("POST"), QStringLiteral("/v1/boards/%1/watch").arg(boardId),
             QJsonObject(), done);
}

void RoomManager::watchHeartbeat(const QString &boardId, const QString &leaseId, const Done &done)
{
    _request(_serverKeyOf(_currentRoom), QStringLiteral("POST"), QStringLiteral("/v1/boards/%1/watch/heartbeat").arg(boardId),
             QJsonObject{{QStringLiteral("lease_id"), leaseId}}, done);
}

void RoomManager::releaseWatch(const QString &boardId, const QString &leaseId)
{
    _request(_serverKeyOf(_currentRoom), QStringLiteral("POST"), QStringLiteral("/v1/boards/%1/watch/release").arg(boardId),
             QJsonObject{{QStringLiteral("lease_id"), leaseId}}, [](int, const QJsonObject &) {});
}

void RoomManager::_failConnect(const QString &message)
{
    _connectingBoard.clear();
    emit activeBoardChanged();
    if (!message.isEmpty()) {
        emit connectFailed(message);
    }
}

void RoomManager::disconnectBoard()
{
    if (!_connectingBoard.isEmpty()) {
        _connectingBoard.clear();
        emit activeBoardChanged();
    }
    if (_activeBoard.isEmpty()) {
        return;
    }
    LinkConfiguration *const config = _activeConfig;
    _endLease(true);
    if (config) {
        LinkManager::instance()->disconnectLinkConfiguration(config);
    }
}

void RoomManager::_startLease(const QString &boardId, const QString &serverKey, const QString &leaseId, int heartbeatSeconds,
                              LinkConfiguration *config)
{
    _activeBoard = boardId;
    _leaseServer = serverKey;
    _leaseId = leaseId;
    _activeConfig = config;
    _activeLinkSeen = (config->link() != nullptr);
    (void) connect(config, &LinkConfiguration::linkChanged, this, &RoomManager::_roomLinkChanged, Qt::UniqueConnection);
    (void) connect(config, &LinkConfiguration::linkActiveChanged, this, &RoomManager::_roomLinkChanged, Qt::UniqueConnection);
    _heartbeatTimer.start(qBound(5, heartbeatSeconds, 60) * 1000);
    emit activeBoardChanged();
    _scheduleRoomRefresh();
}

void RoomManager::_endLease(bool releaseOnHub)
{
    _heartbeatTimer.stop();
    if (_activeConfig) {
        (void) disconnect(_activeConfig, &LinkConfiguration::linkChanged, this, &RoomManager::_roomLinkChanged);
        (void) disconnect(_activeConfig, &LinkConfiguration::linkActiveChanged, this, &RoomManager::_roomLinkChanged);
    }
    if (releaseOnHub && !_leaseId.isEmpty()) {
        _request(_leaseServer, QStringLiteral("POST"), QStringLiteral("/v1/boards/%1/release").arg(_activeBoard),
                 QJsonObject{{QStringLiteral("lease_id"), _leaseId}}, [](int, const QJsonObject &) {});
    }
    const bool wasActive = !_activeBoard.isEmpty();
    // Removed from Pritunl Client shortly, unless the next vehicle brings it again
    PritunlTunnel::releaseLeased(std::exchange(_leasePritunl, QString()));
    _activeBoard.clear();
    _leaseId.clear();
    _leaseServer.clear();
    _activeConfig.clear();
    _activeLinkSeen = false;
    if (!wasActive) {
        return;
    }
    emit activeBoardChanged();
    _scheduleRoomRefresh();
    // Links of vehicles the admin changed during the connection are rebuilt now, outside the link's signals
    QTimer::singleShot(0, this, [this]() {
        if (operatorMode() && !_shuttingDown) {
            _rebuildRoomLinks();
        }
    });
}

void RoomManager::_roomLinkChanged()
{
    if (!_activeConfig) {
        _endLease(true);
        return;
    }
    if (_activeConfig->link()) {
        _activeLinkSeen = true;
        return;
    }
    // A link waiting for its vehicle (switched off or booting) keeps the vehicle reserved for this operator
    if (_activeConfig->linkActive()) {
        return;
    }
    if (_activeLinkSeen || _activeConfig->suppressAutoReconnect()) {
        _endLease(true);
    }
}

void RoomManager::_heartbeat()
{
    if (_leaseId.isEmpty()) {
        _heartbeatTimer.stop();
        return;
    }
    const QString leaseId = _leaseId;
    _request(_leaseServer, QStringLiteral("POST"), QStringLiteral("/v1/boards/%1/heartbeat").arg(_activeBoard),
             QJsonObject{{QStringLiteral("lease_id"), leaseId}}, [this, leaseId](int status, const QJsonObject &) {
        if ((leaseId != _leaseId) || (status == 200) || (status == 0)) {
            // Without internet the hub keeps the vehicle for a while; the next heartbeat tries again
            return;
        }
        _reoccupy();
    });
}

void RoomManager::_reoccupy()
{
    const QString boardId = _activeBoard;
    const QString leaseId = _leaseId;
    _request(_leaseServer, QStringLiteral("POST"), QStringLiteral("/v1/boards/%1/occupy").arg(boardId), QJsonObject(),
             [this, boardId, leaseId](int status, const QJsonObject &reply) {
        if ((boardId != _activeBoard) || (leaseId != _leaseId)) {
            return;
        }
        if (status == 200) {
            qCInfo(RoomManagerLog) << "Vehicle" << boardId << "taken again after the occupation lapsed";
            _leaseId = reply.value(QLatin1String("lease_id")).toString();
            _switchPritunl(reply.value(QLatin1String("pritunl")).toObject());
            return;
        }
        if (status == 0) {
            return;
        }
        LinkConfiguration *const config = _activeConfig;
        const QString name = config ? config->name() : boardId;
        _endLease(false);
        if (config) {
            LinkManager::instance()->disconnectLinkConfiguration(config);
        }
        emit connectFailed(tr("The connection to %1 was closed. %2").arg(name, _errorText(status, reply)));
    });
}

void RoomManager::_switchPritunl(const QJsonObject &pritunl)
{
    const QString leasedName = pritunl.value(QLatin1String("name")).toString();
    if (leasedName.isEmpty() || (leasedName == _leasePritunl)) {
        return;
    }
    // The profile used until now is another operator's
    const QString leaseId = _leaseId;
    PritunlTunnel::adoptLeased(leasedName, pritunl.value(QLatin1String("filename")).toString(),
                               QByteArray::fromBase64(pritunl.value(QLatin1String("data")).toString().toLatin1()),
                               pritunl.value(QLatin1String("mode")).toString(),
                               [this, leaseId, leasedName](const QString &error, const QString &id, const QString &name) {
        LinkConfiguration *const config = _activeConfig;
        if (!error.isEmpty()) {
            PritunlTunnel::report(config ? config->name() : QString(), error, false);
            return;
        }
        if (!config || (leaseId != _leaseId)) {
            PritunlTunnel::releaseLeased(leasedName);
            return;
        }
        PritunlTunnel::stop(config->pritunlProfile(), config->pritunlProfileName());
        PritunlTunnel::releaseLeased(_leasePritunl);
        _leasePritunl = leasedName;
        config->setPritunlProfile(id, name);
        PritunlTunnel::start(id, name, config->name(), false);
    });
}

void RoomManager::_releaseBlocking()
{
    _shuttingDown = true;
    _refreshTimer.stop();
    _roomRefreshTimer.stop();
    if (!_leaseId.isEmpty()) {
        _endLease(true);
    }
    PritunlFolderTunnel::stopAll();
    if (!busy()) {
        return;
    }
    // On exit the vehicle is given back right away (the closing window has usually sent that already), so the
    // next operator does not have to wait for the occupation to lapse
    QEventLoop loop;
    (void) connect(this, &RoomManager::busyChanged, &loop, [this, &loop]() {
        if (!busy()) {
            loop.quit();
        }
    });
    QTimer::singleShot(2000, &loop, &QEventLoop::quit);
    (void) loop.exec();
}
