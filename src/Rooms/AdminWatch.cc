#include "AdminWatch.h"

#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/QCoreApplication>
#include <QtQml/QJSEngine>

#include "LinkConfiguration.h"
#include "LinkInterface.h"
#include "LinkManager.h"
#include "MultiVehicleManager.h"
#include "QGCLoggingCategory.h"
#include "RoomManager.h"
#include "WireGuardTunnel.h"

QGC_LOGGING_CATEGORY(AdminWatchLog, "NX.AdminWatch")

namespace {

AdminWatch* s_instance = nullptr;

}  // namespace

AdminWatch* AdminWatch::instance()
{
    if (!s_instance) {
        (void) new AdminWatch(QCoreApplication::instance());
    }
    return s_instance;
}

AdminWatch* AdminWatch::create(QQmlEngine* qmlEngine, QJSEngine* jsEngine)
{
    Q_UNUSED(qmlEngine);
    Q_UNUSED(jsEngine);

    AdminWatch* const watch = instance();
    QJSEngine::setObjectOwnership(watch, QJSEngine::CppOwnership);
    return watch;
}

AdminWatch::AdminWatch(QObject* parent) : QObject(parent)
{
    s_instance = this;
    (void) connect(&_startWatcher, &QFutureWatcher<QString>::finished, this, &AdminWatch::_tunnelStarted);
    (void) connect(&_heartbeat, &QTimer::timeout, this, &AdminWatch::_sendHeartbeat);
    (void) connect(MultiVehicleManager::instance(), &MultiVehicleManager::activeVehicleChanged, this,
                   &AdminWatch::_activeVehicleChanged);
    if (QCoreApplication::instance()) {
        (void) connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, &AdminWatch::stop);
    }
}

AdminWatch::~AdminWatch()
{
    _startWatcher.waitForFinished();
    if (_cancelPending) {
        _releaseTunnel();
    }
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

LinkConfiguration* AdminWatch::watchedConfig()
{
    if (!s_instance || s_instance->_config.isNull() || MultiVehicleManager::instance()->activeVehicle()) {
        return nullptr;
    }
    return s_instance->_config.data();
}

LinkConfiguration* AdminWatch::_configForBoard(const QString& boardId) const
{
    const RoomManager* const rooms = RoomManager::instance();
    if (!rooms || boardId.isEmpty()) {
        return nullptr;
    }
    for (const SharedLinkConfigurationPtr& shared : LinkManager::instance()->linkConfigurationList()) {
        LinkConfiguration* const config = shared.get();
        if (config && !config->fromRoom() && (config->room() == rooms->currentRoom()) &&
            (config->roomBoardId() == boardId)) {
            return config;
        }
    }
    return nullptr;
}

QString AdminWatch::watchProblem(const QString& boardId) const
{
    const LinkConfiguration* const config = _configForBoard(boardId);
    if (!config) {
        return tr("This vehicle is not among your links of this room.");
    }
    // Known to the room server: watched through it with this computer's key
    if (!RoomManager::instance()->hubAdminTunnel(boardId)) {
        if (config->adminWireGuardProfile().isEmpty()) {
            return config->viaHub()
                       ? tr("Vehicle \"%1\" has no admin tunnel: the admin who keeps its tunnels has to choose one in "
                            "its link.")
                             .arg(config->name())
                       : tr("Link \"%1\" has no admin tunnel. Choose one in the link's settings (Rover → Links).")
                             .arg(config->name());
        }
        if (WireGuardTunnel::tunnelForProfile(config->adminWireGuardProfile(), config->room()).isEmpty()) {
            return tr("The admin tunnel \"%1\" of link \"%2\" was not found.")
                .arg(config->adminWireGuardProfile(), config->name());
        }
    }
    if (MultiVehicleManager::instance()->activeVehicle()) {
        return tr("Disconnect from your own vehicle first: the admin view shows one vehicle without its telemetry.");
    }
    return QString();
}

QString AdminWatch::start(const QString& boardId)
{
    if (_starting || _startWatcher.isRunning()) {
        return tr("The admin tunnel is still coming up or going down. Try again in a moment.");
    }
    const QString problem = watchProblem(boardId);
    if (!problem.isEmpty()) {
        return problem;
    }
    LinkConfiguration* const config = _configForBoard(boardId);
    if (_config == config) {
        return QString();
    }
    stop();

    _pending = config;
    _linkName = config->name();
    _boardId = boardId;
    _starting = true;
    if (RoomManager::instance()->hubAdminTunnel(boardId)) {
        _awaitingHub = true;
        const QString id = boardId;
        RoomManager::instance()->requestWatch(
            boardId, [this, id](int status, const QJsonObject& reply) { _watchAnswered(id, status, reply); });
    } else {
        _startOwnTunnel(config);
    }
    emit changed();
    return QString();
}

void AdminWatch::_startOwnTunnel(LinkConfiguration* config)
{
    _tunnel = WireGuardTunnel::tunnelForProfile(config->adminWireGuardProfile(), config->room());
    qCInfo(AdminWatchLog) << "Watching" << _linkName << "through" << config->adminWireGuardProfile();
    // Up to half a minute when the service has to start: not on the GUI thread
    const QString tunnel = _tunnel;
    _startWatcher.setFuture(QtConcurrent::run([tunnel]() { return WireGuardTunnel::start(tunnel); }));
}

void AdminWatch::_watchAnswered(const QString& boardId, int status, const QJsonObject& reply)
{
    RoomManager* const rooms = RoomManager::instance();
    const QString leaseId = reply.value(QLatin1String("lease_id")).toString();
    if (!_awaitingHub || (boardId != _boardId)) {
        // Stopped meanwhile: the address goes back
        if (status == 200) {
            rooms->releaseWatch(boardId, leaseId);
        }
        return;
    }
    _awaitingHub = false;

    if (status != 200) {
        // A room server without admin watching: the link's own admin tunnel, if it has one
        LinkConfiguration* const config = _pending.data();
        if ((status == 404) && (reply.value(QLatin1String("error")).toString() == QLatin1String("not_found")) &&
            config && !config->adminWireGuardProfile().isEmpty() &&
            !WireGuardTunnel::tunnelForProfile(config->adminWireGuardProfile(), config->room()).isEmpty()) {
            _startOwnTunnel(config);
            return;
        }
        _refuse(_refusalText(status, reply));
        return;
    }

    _leaseId = leaseId;
    QString tunnel;
    // Registering the tunnel with Windows asks for administrator rights once per vehicle
    const QString error = rooms->ensureAdminTunnel(boardId, &tunnel);
    if (!error.isEmpty() || tunnel.isEmpty()) {
        _endHubWatch();
        _refuse(error.isEmpty() ? tr("the vehicle has no admin tunnel") : error);
        return;
    }
    _tunnel = tunnel;
    _heartbeat.start(qBound(5, reply.value(QLatin1String("heartbeat_s")).toInt(20), 60) * 1000);
    qCInfo(AdminWatchLog) << "Watching" << _linkName << "through the room server";
    _startWatcher.setFuture(QtConcurrent::run([tunnel]() { return WireGuardTunnel::start(tunnel); }));
}

QString AdminWatch::_refusalText(int status, const QJsonObject& reply) const
{
    const QString code = reply.value(QLatin1String("error")).toString();
    if (code == QLatin1String("busy")) {
        const QString holder = reply.value(QLatin1String("holder")).toString();
        return holder.isEmpty()
                   ? tr("its admin address is in use by another connection (an admin tunnel switched on by hand in "
                        "WireGuard?). Try again in a few minutes.")
                   : tr("%1 is watching it now; one admin at a time.").arg(holder);
    }
    if (code == QLatin1String("connected")) {
        return tr("this computer is connected to it; disconnect first.");
    }
    if (code == QLatin1String("no_admin_tunnel")) {
        return tr("the vehicle has no admin tunnel");
    }
    if (code == QLatin1String("bad_key")) {
        return reply.value(QLatin1String("message")).toString();
    }
    return RoomManager::instance()->hubErrorText(status, reply);
}

void AdminWatch::_refuse(const QString& text)
{
    qCWarning(AdminWatchLog) << "Admin view of" << _linkName << "refused:" << text;
    emit problem(tr("Admin %1: %2").arg(_linkName, text), 1);
    _starting = false;
    _pending.clear();
    _linkName.clear();
    _boardId.clear();
    emit changed();
}

void AdminWatch::_sendHeartbeat()
{
    if (_leaseId.isEmpty()) {
        _heartbeat.stop();
        return;
    }
    const QString boardId = _boardId;
    const QString leaseId = _leaseId;
    RoomManager::instance()->watchHeartbeat(
        boardId, leaseId, [this, boardId, leaseId](int status, const QJsonObject& reply) {
            // Without internet the room server keeps the address for a while; the next heartbeat tries again
            if ((boardId != _boardId) || (leaseId != _leaseId) || (status == 200) || (status == 0)) {
                return;
            }
            const QString name = _linkName;
            // Already given back by the room server
            _leaseId.clear();
            emit problem(
                tr("Admin view of %1 closed: %2").arg(name, RoomManager::instance()->hubErrorText(status, reply)), 1);
            stop();
        });
}

void AdminWatch::_endHubWatch()
{
    _heartbeat.stop();
    if (!_leaseId.isEmpty() && !_boardId.isEmpty()) {
        RoomManager::instance()->releaseWatch(_boardId, _leaseId);
    }
    _leaseId.clear();
}

void AdminWatch::_tunnelStarted()
{
    if (_cancelPending) {
        _cancelPending = false;
        _releaseTunnel();
        return;
    }
    if (!_starting) {
        return;
    }
    _starting = false;
    const QString error = _startWatcher.result();
    if (!error.isEmpty() || _pending.isNull()) {
        qCWarning(AdminWatchLog) << "Admin tunnel of" << _linkName << "did not come up:" << error;
        emit problem(tr("Admin %1: %2").arg(_linkName, error.isEmpty() ? tr("the link was removed") : error), 2);
        _endHubWatch();
        _releaseTunnel();
        _pending.clear();
        _linkName.clear();
        _boardId.clear();
        emit changed();
        return;
    }
    _config = _pending;
    _pending.clear();
    emit changed();
    emit watchedConfigChanged();
}

void AdminWatch::stop()
{
    if (!_starting && _config.isNull()) {
        return;
    }
    qCInfo(AdminWatchLog) << "Admin view of" << _linkName << "ends";
    const bool hadConfig = !_config.isNull();
    if (_awaitingHub) {
        // No tunnel yet: the room server's answer gives the address back when it comes
        _awaitingHub = false;
    } else if (_starting) {
        // The start cannot be broken off: its tunnel is stopped once it returns
        _cancelPending = true;
    } else {
        _releaseTunnel();
    }
    _starting = false;
    _endHubWatch();
    _config.clear();
    _pending.clear();
    _linkName.clear();
    _boardId.clear();
    emit changed();
    if (hadConfig) {
        emit watchedConfigChanged();
    }
}

void AdminWatch::_releaseTunnel()
{
    if (_tunnel.isEmpty()) {
        return;
    }
    // A link of this computer on the same tunnel keeps it up
    for (const SharedLinkInterfacePtr& link : LinkManager::instance()->links()) {
        const SharedLinkConfigurationPtr config = link ? link->linkConfiguration() : nullptr;
        if (config && !config->wireGuardProfile().isEmpty() &&
            (WireGuardTunnel::tunnelForProfile(config->wireGuardProfile(), config->room()) == _tunnel)) {
            _tunnel.clear();
            return;
        }
    }
    WireGuardTunnel::stop(_tunnel);
    _tunnel.clear();
}

void AdminWatch::_activeVehicleChanged(Vehicle* vehicle)
{
    // One vehicle on the screen: a vehicle of this computer ends the admin view
    if (vehicle && (active() || _starting)) {
        emit problem(tr("Admin view of %1 closed: a vehicle connected").arg(_linkName), 1);
        stop();
    }
}
