#include "PritunlFolderTunnel.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QJsonObject>

#include "LinkConfiguration.h"
#include "LinkManager.h"
#include "PritunlTunnel.h"
#include "QGCLoggingCategory.h"
#include "RoomManager.h"

QGC_LOGGING_CATEGORY(PritunlFolderTunnelLog, "Rooms.PritunlFolderTunnel")

namespace {

PritunlFolderTunnel *s_instance = nullptr;

/// The room frees a profile not heard of for two minutes; a folder without a free one is asked again as often
constexpr int kHeartbeatMs = 20000;
/// Reconnection attempts of a link do not ask the room again within this time
constexpr qint64 kRetryMs = 15000;

} // namespace

PritunlFolderTunnel::PritunlFolderTunnel(QObject *parent)
    : QObject(parent)
{
    s_instance = this;
    _timer.setInterval(kHeartbeatMs);
    (void) connect(&_timer, &QTimer::timeout, this, &PritunlFolderTunnel::_heartbeat);
}

PritunlFolderTunnel *PritunlFolderTunnel::instance()
{
    if (!s_instance) {
        (void) new PritunlFolderTunnel(QCoreApplication::instance());
    }
    return s_instance;
}

bool PritunlFolderTunnel::usedBy(const LinkConfiguration *config)
{
    return config && !config->viaHub() && config->hasPritunlFolder();
}

QString PritunlFolderTunnel::_key(const LinkConfiguration *config)
{
    // A link of no room uses the folders of the room open now
    const QString room = config->room().isEmpty() ? RoomManager::instance()->currentRoom() : config->room();
    const QString folder = config->pritunlFolder().isEmpty() ? (QStringLiteral("name:") + config->pritunlFolderName().toLower())
                                                             : config->pritunlFolder();
    return room + QLatin1Char('\n') + folder;
}

bool PritunlFolderTunnel::shared(const LinkConfiguration *one, const LinkConfiguration *other)
{
    return usedBy(one) && usedBy(other) && (_key(one) == _key(other));
}

void PritunlFolderTunnel::start(const LinkConfiguration *config, bool quiet)
{
    if (usedBy(config)) {
        instance()->_start(_key(config), config, quiet);
    }
}

void PritunlFolderTunnel::stop(const LinkConfiguration *config)
{
    if (!usedBy(config) || !s_instance) {
        return;
    }
    // By the folder: the room open may have changed since a link of no room connected
    QString key = _key(config);
    if (!s_instance->_uses.contains(key) && config->room().isEmpty()) {
        const QString folder = key.section(QLatin1Char('\n'), 1);
        const QStringList keys = s_instance->_uses.keys();
        for (const QString &other : keys) {
            if (other.section(QLatin1Char('\n'), 1) == folder) {
                key = other;
                break;
            }
        }
    }
    s_instance->_drop(key);
}

void PritunlFolderTunnel::stopAll()
{
    if (!s_instance) {
        return;
    }
    const QStringList keys = s_instance->_uses.keys();
    for (const QString &key : keys) {
        s_instance->_drop(key);
    }
}

void PritunlFolderTunnel::_start(const QString &key, const LinkConfiguration *config, bool quiet)
{
    Use &use = _uses[key];
    use.wanted = true;
    use.linkName = config->name();
    if (use.taking) {
        return;
    }
    if (!use.profileId.isEmpty()) {
        _connect(key, quiet);
        return;
    }
    if (quiet && ((QDateTime::currentMSecsSinceEpoch() - use.triedMs) < kRetryMs)) {
        return;
    }
    use.folder = config->pritunlFolder();
    use.folderName = config->pritunlFolderName();
    use.room = key.section(QLatin1Char('\n'), 0, 0);
    if (use.room.isEmpty()) {
        PritunlTunnel::report(use.linkName,
                              tr("The profiles of the Pritunl folder \"%1\" are kept in a room: choose the link's room.")
                                  .arg(use.folderName),
                              quiet);
        (void) _uses.remove(key);
        return;
    }
    if (!PritunlTunnel::available()) {
        // No use taking a profile others could connect with
        PritunlTunnel::report(use.linkName,
                              PritunlTunnel::tr("Pritunl Client is not installed on this computer: install it to drive this vehicle."),
                              quiet);
        (void) _uses.remove(key);
        return;
    }
    if (!_timer.isActive()) {
        _timer.start();
    }
    _take(key, quiet);
}

void PritunlFolderTunnel::_take(const QString &key, bool quiet)
{
    Use &use = _uses[key];
    use.taking = true;
    use.triedMs = QDateTime::currentMSecsSinceEpoch();
    RoomManager::instance()->takePritunl(use.room, use.folder, use.folderName,
                                         [this, key, quiet](int status, const QJsonObject &reply) {
        if (status == 200) {
            _taken(key, reply.value(QLatin1String("pritunl")).toObject(), quiet);
            return;
        }
        Use &use = _uses[key];
        use.taking = false;
        if (use.wanted) {
            PritunlTunnel::report(use.linkName, RoomManager::instance()->errorText(status, reply), quiet);
        }
        if (status != 0) {
            // The one held before (the connection to the room was lost for a while) may be another's now
            _disconnect(use);
        }
        if (!use.wanted) {
            _drop(key);
        }
    });
}

void PritunlFolderTunnel::_taken(const QString &key, const QJsonObject &profile, bool quiet)
{
    Use &use = _uses[key];
    use.profileId = profile.value(QLatin1String("id")).toString();
    const QString name = profile.value(QLatin1String("name")).toString();
    if (!use.wanted || (use.leasedName == name)) {
        // The link closed meanwhile, or it is the same profile again
        use.taking = false;
        if (use.wanted) {
            _connect(key, quiet);
        } else {
            _drop(key);
        }
        return;
    }

    _disconnect(use);
    PritunlTunnel::adoptLeased(name, profile.value(QLatin1String("filename")).toString(),
                               QByteArray::fromBase64(profile.value(QLatin1String("data")).toString().toLatin1()),
                               profile.value(QLatin1String("mode")).toString(),
                               [this, key, name, quiet](const QString &error, const QString &id, const QString &localName) {
        Use &use = _uses[key];
        use.taking = false;
        if (!error.isEmpty()) {
            PritunlTunnel::report(use.linkName, error, quiet);
            RoomManager::instance()->givePritunlBack(use.room, use.profileId);
            use.profileId.clear();
            if (!use.wanted) {
                _drop(key);
            }
            return;
        }
        use.leasedName = name;
        use.localId = id;
        use.localName = localName;
        qCInfo(PritunlFolderTunnelLog) << "Pritunl profile" << name << "of the room for" << use.linkName;
        if (use.wanted) {
            _connect(key, quiet);
        } else {
            _drop(key);
        }
    });
}

void PritunlFolderTunnel::_connect(const QString &key, bool quiet)
{
    const Use use = _uses.value(key);
    PritunlTunnel::start(use.localId, use.localName, use.linkName, quiet);
}

void PritunlFolderTunnel::_disconnect(Use &use)
{
    if (use.leasedName.isEmpty()) {
        return;
    }
    PritunlTunnel::stop(use.localId, use.localName);
    PritunlTunnel::releaseLeased(use.leasedName);
    use.leasedName.clear();
    use.localId.clear();
    use.localName.clear();
}

void PritunlFolderTunnel::_drop(const QString &key)
{
    const auto found = _uses.find(key);
    if (found == _uses.end()) {
        return;
    }
    found->wanted = false;
    if (found->taking) {
        // Given back once it is here
        return;
    }
    Use use = *found;
    (void) _uses.erase(found);
    if (_uses.isEmpty()) {
        _timer.stop();
    }
    _disconnect(use);
    if (!use.profileId.isEmpty()) {
        RoomManager::instance()->givePritunlBack(use.room, use.profileId);
    }
}

bool PritunlFolderTunnel::_linkOn(const QString &key)
{
    for (const SharedLinkConfigurationPtr &config : LinkManager::instance()->linkConfigurationList()) {
        if (config && config->linkActive() && usedBy(config.get()) && (_key(config.get()) == key)) {
            return true;
        }
    }
    return false;
}

void PritunlFolderTunnel::_heartbeat()
{
    const QStringList keys = _uses.keys();
    for (const QString &key : keys) {
        const Use use = _uses.value(key);
        if (use.taking || !use.wanted) {
            continue;
        }
        if (!_linkOn(key) && ((QDateTime::currentMSecsSinceEpoch() - use.triedMs) > kRetryMs)) {
            // Its link was given another folder or removed while connected
            _drop(key);
            continue;
        }
        if (use.profileId.isEmpty()) {
            // None was free, or the room could not be reached: asked again
            _take(key, true);
            continue;
        }
        RoomManager::instance()->keepPritunl(use.room, use.profileId, [this, key, use](int status, const QJsonObject &) {
            const auto found = _uses.find(key);
            if ((status != 410) || (found == _uses.end()) || found->taking || (found->profileId != use.profileId)) {
                return;
            }
            // Freed while the room could not be reached, or deleted there: another one, or the same if still free
            found->profileId.clear();
            _take(key, false);
        });
    }
}
