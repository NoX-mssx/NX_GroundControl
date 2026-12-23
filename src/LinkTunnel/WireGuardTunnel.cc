#include "WireGuardTunnel.h"
#include "AdminWatch.h"
#include "LinkConfiguration.h"
#include "LinkInterface.h"
#include "LinkManager.h"
#include "QGCLoggingCategory.h"
#include "RoomManager.h"
#include "RoomScope.h"
#include "SecretProtector.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QHash>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QProcess>
#include <QtCore/QRegularExpression>
#include <QtCore/QSaveFile>
#include <QtCore/QStandardPaths>
#include <QtCore/QTemporaryFile>
#include <QtCore/QThread>

#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#endif

QGC_LOGGING_CATEGORY(WireGuardTunnelLog, "LinkTunnel.WireGuardTunnel")

namespace {

#ifdef Q_OS_WIN

QString wireGuardExePath()
{
    return QDir(qEnvironmentVariable("ProgramFiles")).filePath(QStringLiteral("WireGuard/wireguard.exe"));
}

QString serviceName(const QString &tunnelName)
{
    return QStringLiteral("WireGuardTunnel$") + tunnelName;
}

/// Single-quoted PowerShell literal
QString psQuote(const QString &text)
{
    QString escaped = text;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

/// Runs a PowerShell script elevated and waits for it.
/// @return the script's exit code, or -1 if it could not be started (e.g. the UAC prompt was declined)
int runElevated(const QString &script)
{
    const QString parameters = QStringLiteral("-NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand %1")
        .arg(QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(script.utf16()),
                                            script.size() * static_cast<qsizetype>(sizeof(char16_t))).toBase64()));

    SHELLEXECUTEINFOW info = {};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NO_CONSOLE;
    info.lpVerb = L"runas";
    info.lpFile = L"powershell.exe";
    const std::wstring wideParameters = parameters.toStdWString();
    info.lpParameters = wideParameters.c_str();
    info.nShow = SW_HIDE;

    if (!ShellExecuteExW(&info) || !info.hProcess) {
        return -1;
    }

    (void) WaitForSingleObject(info.hProcess, 60000);
    DWORD exitCode = 1;
    (void) GetExitCodeProcess(info.hProcess, &exitCode);
    (void) CloseHandle(info.hProcess);
    return static_cast<int>(exitCode);
}

/// Opens the tunnel service with the given access, or returns nullptr.
SC_HANDLE openService(const QString &tunnelName, DWORD access)
{
    const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) {
        return nullptr;
    }
    const SC_HANDLE service = OpenServiceW(manager, serviceName(tunnelName).toStdWString().c_str(), access);
    (void) CloseServiceHandle(manager);
    return service;
}

DWORD serviceState(SC_HANDLE service)
{
    SERVICE_STATUS status = {};
    return QueryServiceStatus(service, &status) ? status.dwCurrentState : SERVICE_STOPPED;
}

#endif // Q_OS_WIN

/// Runs WireGuard's wg tool, feeding it @p input, and returns its trimmed output (empty on failure).
QString runWg(const QStringList &arguments, const QByteArray &input = QByteArray())
{
#ifdef Q_OS_WIN
    const QString wgPath = QDir(qEnvironmentVariable("ProgramFiles")).filePath(QStringLiteral("WireGuard/wg.exe"));
    if (!QFileInfo::exists(wgPath)) {
        return QString();
    }

    constexpr int kTimeoutMs = 5000;
    QProcess process;
    process.start(wgPath, arguments);
    if (!process.waitForStarted(kTimeoutMs)) {
        return QString();
    }
    if (!input.isEmpty()) {
        (void) process.write(input);
    }
    process.closeWriteChannel();
    if (!process.waitForFinished(kTimeoutMs) || (process.exitStatus() != QProcess::NormalExit) || (process.exitCode() != 0)) {
        process.kill();
        return QString();
    }
    return QString::fromLatin1(process.readAllStandardOutput()).trimmed();
#else
    Q_UNUSED(arguments);
    Q_UNUSED(input);
    return QString();
#endif
}

QString settingValue(const QVariantMap &settings, const char *key)
{
    return settings.value(QLatin1String(key)).toString().trimmed();
}

// WireGuard for Windows accepts [a-zA-Z0-9_=+.-]{1,32} as a tunnel name.
constexpr int kMaxTunnelNameLength = 32;

} // namespace

WireGuardTunnel::WireGuardTunnel(QObject *parent)
    : QObject(parent)
    , _scope(RoomScope::current())
{
    _instances().append(this);
    // Each room has its own tunnels: the list changes with the room the settings show
    RoomScope::notifyChanges(this, [this]() {
        const QString scope = RoomScope::current();
        if (scope != _scope) {
            _scope = scope;
            emit profilesChanged();
        }
    });
}

WireGuardTunnel::~WireGuardTunnel()
{
    (void) _instances().removeAll(this);
}

QList<WireGuardTunnel *> &WireGuardTunnel::_instances()
{
    static QList<WireGuardTunnel *> instances;
    return instances;
}

void WireGuardTunnel::_notifyProfilesChanged()
{
    for (WireGuardTunnel *const instance : std::as_const(_instances())) {
        emit instance->profilesChanged();
    }
}

namespace {

constexpr const char *kProfileNameKey = "name";
constexpr const char *kProfileTunnelKey = "tunnel";
/// Vehicle (room board id) a profile was taken from the room for
constexpr const char *kSharedForKey = "sharedFor";
/// "admin" for the vehicle's admin tunnel; none for its driving tunnel
constexpr const char *kSharedRoleKey = "sharedRole";
/// Name the profile has among the admins of the room, when it got another one here
constexpr const char *kSharedNameKey = "sharedName";
/// Changed since it was registered with Windows: registered again on the next connection
constexpr const char *kRegisterPendingKey = "registerPending";

/// The tunnel settings the admins of a room share
const QStringList &sharedSettingKeys()
{
    static const QStringList keys = {
        QStringLiteral("privateKey"), QStringLiteral("address"), QStringLiteral("dns"), QStringLiteral("mtu"),
        QStringLiteral("peerPublicKey"), QStringLiteral("presharedKey"), QStringLiteral("endpoint"),
        QStringLiteral("allowedIps"), QStringLiteral("keepalive"),
    };
    return keys;
}

const QStringList &profileSecretKeys()
{
    static const QStringList keys = {QStringLiteral("privateKey"), QStringLiteral("presharedKey")};
    return keys;
}

QString profilesFilePath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("WireGuardTunnels.json"));
}

} // namespace

QVariantList &WireGuardTunnel::_profiles()
{
    // Loaded on first use; shared by the QML singleton and the static lookups LinkManager makes.
    static QVariantList profiles = []() {
        QVariantList loaded;
        QFile file(profilesFilePath());
        if (!file.open(QIODevice::ReadOnly)) {
            return loaded;
        }
        const QJsonArray stored = QJsonDocument::fromJson(file.readAll()).object().value(QLatin1String("tunnels")).toArray();
        for (const QJsonValue &value : stored) {
            QVariantMap profile = value.toObject().toVariantMap();
            for (const QString &secretKey : profileSecretKeys()) {
                const QString secret = SecretProtector::unprotect(profile.take(secretKey + QStringLiteral("Protected")).toString());
                if (!secret.isEmpty()) {
                    profile[secretKey] = secret;
                }
            }
            loaded.append(profile);
        }
        return loaded;
    }();
    // Tunnels saved before rooms had their own go to the rooms of the links using them (a copy shares the
    // registered Windows tunnel). Saving calls back here, so the flag is set first.
    static bool tagged = false;
    if (!tagged) {
        tagged = true;
        if (RoomScope::tagUntagged(profiles, QStringLiteral("wireguard_profile"))) {
            (void) _saveProfiles();
        }
    }
    return profiles;
}

int WireGuardTunnel::_profileIndex(const QString &name, const QString &room)
{
    if (name.isEmpty()) {
        return -1;
    }
    const QVariantList &profiles = _profiles();
    for (int i = 0; i < profiles.count(); i++) {
        const QVariantMap profile = profiles.at(i).toMap();
        if ((profile.value(QLatin1String(kProfileNameKey)).toString() == name) &&
            (profile.value(QLatin1String(RoomScope::kRoomKey)).toString() == room)) {
            return i;
        }
    }
    return -1;
}

int WireGuardTunnel::_profileIndexForLink(const QString &name, const QString &room)
{
    const int index = _profileIndex(name, room);
    if ((index >= 0) || name.isEmpty()) {
        return index;
    }
    // A link whose room has no tunnel of that name (e.g. moved by an older version) still finds one
    const QVariantList &profiles = _profiles();
    for (int i = 0; i < profiles.count(); i++) {
        if (profiles.at(i).toMap().value(QLatin1String(kProfileNameKey)).toString() == name) {
            return i;
        }
    }
    return -1;
}

bool WireGuardTunnel::_tunnelUsedElsewhere(const QString &tunnel, int exceptIndex)
{
    const QVariantList &profiles = _profiles();
    for (int i = 0; i < profiles.count(); i++) {
        if ((i != exceptIndex) && (profiles.at(i).toMap().value(QLatin1String(kProfileTunnelKey)).toString() == tunnel)) {
            return true;
        }
    }
    return false;
}

bool WireGuardTunnel::_saveProfiles()
{
    QJsonArray stored;
    for (const QVariant &profileVar : std::as_const(_profiles())) {
        QVariantMap profile = profileVar.toMap();
        for (const QString &secretKey : profileSecretKeys()) {
            const QString secret = profile.take(secretKey).toString();
            if (!secret.isEmpty()) {
                profile[secretKey + QStringLiteral("Protected")] = SecretProtector::protect(secret);
            }
        }
        stored.append(QJsonObject::fromVariantMap(profile));
    }

    const QString path = profilesFilePath();
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    (void) file.write(QJsonDocument(QJsonObject{{QStringLiteral("tunnels"), stored}}).toJson());
    return file.commit();
}

QStringList WireGuardTunnel::profileNames() const
{
    QStringList names;
    const QString scope = RoomScope::current();
    for (const QVariant &profileVar : std::as_const(_profiles())) {
        const QVariantMap profile = profileVar.toMap();
        if (profile.value(QLatin1String(RoomScope::kRoomKey)).toString() == scope) {
            names.append(profile.value(QLatin1String(kProfileNameKey)).toString());
        }
    }
    return names;
}

QVariantMap WireGuardTunnel::profile(const QString &name) const
{
    const int index = _profileIndex(name, RoomScope::current());
    return (index < 0) ? QVariantMap() : _profiles().at(index).toMap();
}

QVariantMap WireGuardTunnel::profileSettings(const QString &name, const QString &room)
{
    const int index = _profileIndexForLink(name, room);
    return (index < 0) ? QVariantMap() : _profiles().at(index).toMap();
}

QString WireGuardTunnel::tunnelForProfile(const QString &profileName, const QString &room)
{
    // Vehicles received from a room bring their own tunnel, installed by the room manager
    if (profileName.startsWith(QLatin1String("room:"))) {
        return RoomManager::tunnelForBoard(profileName.mid(5));
    }

    const int index = _profileIndexForLink(profileName, room);
    return (index < 0) ? QString() : _profiles().at(index).toMap().value(QLatin1String(kProfileTunnelKey)).toString();
}

QVariantMap WireGuardTunnel::sharedProfile(const QString &name, const QString &room)
{
    const int index = _profileIndexForLink(name, room);
    if (index < 0) {
        return QVariantMap();
    }
    const QVariantMap profile = _profiles().at(index).toMap();
    if (settingValue(profile, "privateKey").isEmpty()) {
        // Saved on another computer: its key cannot be read here, and an empty one must not reach the others
        return QVariantMap();
    }
    QVariantMap settings;
    for (const QString &key : sharedSettingKeys()) {
        const QString value = profile.value(key).toString().trimmed();
        if (!value.isEmpty()) {
            settings.insert(key, value);
        }
    }
    // The name the others know it by, so a tunnel renamed here only for a clash is not renamed for everyone
    const QString sharedName = profile.value(QLatin1String(kSharedNameKey)).toString();
    return QVariantMap{
        {QStringLiteral("name"),
         sharedName.isEmpty() ? profile.value(QLatin1String(kProfileNameKey)).toString() : sharedName},
        {QStringLiteral("settings"), settings},
    };
}

bool WireGuardTunnel::hasProfile(const QString &name, const QString &room)
{
    return _profileIndex(name, room) >= 0;
}

QString WireGuardTunnel::adoptSharedProfile(const QString &room, const QString &boardId, bool admin, const QString &currentName,
                                            const QVariantMap &shared)
{
    const QString name = shared.value(QStringLiteral("name")).toString().trimmed();
    const QVariantMap settings = shared.value(QStringLiteral("settings")).toMap();
    if (name.isEmpty() || boardId.isEmpty() || settingValue(settings, "privateKey").isEmpty()) {
        return QString();
    }

    QVariantList &profiles = _profiles();
    // The vehicle's own profile: the one its link uses, or the one taken for it before in the same role. Without
    // the role a vehicle's admin tunnel took the place of its driving tunnel, taken just before for the same vehicle.
    const QString role = admin ? QStringLiteral("admin") : QString();
    int index = -1;
    for (int i = 0; (i < profiles.count()) && (index < 0); i++) {
        const QVariantMap profile = profiles.at(i).toMap();
        if ((profile.value(QLatin1String(RoomScope::kRoomKey)).toString() == room) &&
            ((profile.value(QLatin1String(kProfileNameKey)).toString() == currentName) ||
             ((profile.value(QLatin1String(kSharedForKey)).toString() == boardId) &&
              (profile.value(QLatin1String(kSharedRoleKey)).toString() == role)))) {
            index = i;
        }
    }
    // This computer's own tunnel keeps its name. One taken from the room follows the shared name unless another
    // tunnel here has it.
    const QVariantMap existing = (index >= 0) ? profiles.at(index).toMap() : QVariantMap();
    const QString existingName = existing.value(QLatin1String(kProfileNameKey)).toString();
    QString localName = name;
    if ((index >= 0) && existing.value(QLatin1String(kSharedForKey)).toString().isEmpty()) {
        localName = existingName;
    } else {
        for (int suffix = 2; (localName != existingName) && (_profileIndex(localName, room) >= 0); suffix++) {
            localName = QStringLiteral("%1 (%2)").arg(name).arg(suffix);
        }
    }

    QVariantMap stored = existing;
    const QVariantMap before = stored;
    for (const QString &key : sharedSettingKeys()) {
        const QString value = settings.value(key).toString().trimmed();
        if (value.isEmpty()) {
            (void) stored.remove(key);
        } else {
            stored.insert(key, value);
        }
    }
    stored[QLatin1String(kProfileNameKey)] = localName;
    stored[QLatin1String(RoomScope::kRoomKey)] = room;
    if (localName != name) {
        stored[QLatin1String(kSharedNameKey)] = name;
    } else {
        (void) stored.remove(QLatin1String(kSharedNameKey));
    }
    if (stored.contains(QLatin1String(kSharedForKey)) || (index < 0)) {
        if (admin) {
            stored[QLatin1String(kSharedRoleKey)] = role;
        } else {
            (void) stored.remove(QLatin1String(kSharedRoleKey));
        }
    }
    if (index < 0) {
        stored[QLatin1String(kSharedForKey)] = boardId;
        QString tunnel = tunnelNameForLink(localName);
        for (int suffix = 2; _tunnelUsedElsewhere(tunnel, -1); suffix++) {
            tunnel = tunnelNameForLink(QStringLiteral("%1 %2").arg(localName).arg(suffix));
        }
        stored[QLatin1String(kProfileTunnelKey)] = tunnel;
    }
    if (stored == before) {
        return localName;
    }

    stored[QLatin1String(kRegisterPendingKey)] = true;
    if (index >= 0) {
        profiles[index] = stored;
    } else {
        profiles.append(stored);
    }
    (void) _saveProfiles();
    qCInfo(WireGuardTunnelLog) << "Tunnel" << localName << "taken from the room for vehicle" << boardId;
    _notifyProfilesChanged();
    return localName;
}

bool WireGuardTunnel::isSharedFor(const QString &name, const QString &room, const QString &boardId)
{
    const int index = _profileIndex(name, room);
    return (index >= 0) && !boardId.isEmpty() &&
           (_profiles().at(index).toMap().value(QLatin1String(kSharedForKey)).toString() == boardId);
}

void WireGuardTunnel::removeSharedProfiles(const QString &room, const QString &boardId)
{
    QVariantList &profiles = _profiles();
    bool removed = false;
    for (int i = profiles.count() - 1; i >= 0; i--) {
        const QVariantMap profile = profiles.at(i).toMap();
        if ((profile.value(QLatin1String(RoomScope::kRoomKey)).toString() == room) && !boardId.isEmpty() &&
            (profile.value(QLatin1String(kSharedForKey)).toString() == boardId)) {
            profiles.removeAt(i);
            removed = true;
        }
    }
    if (removed) {
        (void) _saveProfiles();
        _notifyProfilesChanged();
    }
}

QString WireGuardTunnel::ensureRegistered(const QString &profileName, const QString &room, bool mayAsk)
{
    const int index = _profileIndexForLink(profileName, room);
    if (index < 0) {
        return QString();
    }
    const QVariantMap profile = _profiles().at(index).toMap();
    const QString tunnel = profile.value(QLatin1String(kProfileTunnelKey)).toString();
    const bool pending = profile.value(QLatin1String(kRegisterPendingKey)).toBool();
    const bool registered = (state(tunnel) != State::NotInstalled);
    if ((registered && !pending) || settingValue(profile, "privateKey").isEmpty()) {
        // Starting it reports a tunnel that cannot be registered here
        return QString();
    }
    if (!mayAsk) {
        // Reconnecting on its own does not ask for administrator rights: a registered tunnel runs as it is
        return registered ? QString()
                          : tr("The WireGuard tunnel \"%1\" is not registered with Windows yet. Connect the link once "
                               "to register it.").arg(profileName);
    }

    const QString installError = installFromSettings(tunnel, profile);
    if (!installError.isEmpty()) {
        return installError;
    }
    QVariantMap stored = profile;
    (void) stored.remove(QLatin1String(kRegisterPendingKey));
    _profiles()[index] = stored;
    (void) _saveProfiles();
    return QString();
}

QString WireGuardTunnel::copyProfileToRoom(const QString &name, const QString &fromRoom, const QString &toRoom)
{
    if ((fromRoom == toRoom) || (_profileIndex(name, toRoom) >= 0)) {
        return QString();
    }
    const int index = _profileIndex(name, fromRoom);
    if (index < 0) {
        return QString();
    }
    // The copy uses the same registered Windows tunnel
    QVariantMap copy = _profiles().at(index).toMap();
    copy[QLatin1String(RoomScope::kRoomKey)] = toRoom;
    _profiles().append(copy);
    if (!_saveProfiles()) {
        _profiles().removeLast();
        return tr("Could not write the tunnel settings file.");
    }
    emit profilesChanged();
    return QString();
}

QString WireGuardTunnel::saveProfile(const QString &originalName, const QVariantMap &profile)
{
    const QString name = profile.value(QLatin1String(kProfileNameKey)).toString().trimmed();
    if (name.isEmpty()) {
        return tr("Enter a tunnel name.");
    }

    const QString scope = RoomScope::current();
    const int originalIndex = _profileIndex(originalName, scope);
    const int nameIndex = _profileIndex(name, scope);
    if ((nameIndex >= 0) && (nameIndex != originalIndex)) {
        return tr("A tunnel named \"%1\" already exists.").arg(name);
    }

    QVariantMap stored = profile;
    stored[QLatin1String(kProfileNameKey)] = name;
    stored[QLatin1String(RoomScope::kRoomKey)] = scope;
    // A tunnel taken from the room stays the vehicle's after an edit here; it is registered below. Renamed here,
    // it goes to the other admins under the new name.
    if (originalIndex >= 0) {
        const QVariantMap original = _profiles().at(originalIndex).toMap();
        if (original.contains(QLatin1String(kSharedForKey))) {
            stored[QLatin1String(kSharedForKey)] = original.value(QLatin1String(kSharedForKey));
        }
        if (original.contains(QLatin1String(kSharedRoleKey))) {
            stored[QLatin1String(kSharedRoleKey)] = original.value(QLatin1String(kSharedRoleKey));
        }
        if ((name == originalName) && original.contains(QLatin1String(kSharedNameKey))) {
            stored[QLatin1String(kSharedNameKey)] = original.value(QLatin1String(kSharedNameKey));
        }
    }
    (void) stored.remove(QLatin1String(kRegisterPendingKey));
    // A profile keeps its Windows tunnel name through renames, so the registered tunnel is replaced, not duplicated.
    QString tunnel = (originalIndex >= 0) ? _profiles().at(originalIndex).toMap().value(QLatin1String(kProfileTunnelKey)).toString() : QString();
    // A copy in another room keeps the registered tunnel as it is: this one gets its own
    if (!tunnel.isEmpty() && _tunnelUsedElsewhere(tunnel, originalIndex)) {
        tunnel.clear();
    }
    if (tunnel.isEmpty()) {
        // Another room may have a tunnel of the same name: its Windows tunnel must stay apart
        tunnel = tunnelNameForLink(name);
        for (int suffix = 2; _tunnelUsedElsewhere(tunnel, -1); suffix++) {
            tunnel = tunnelNameForLink(QStringLiteral("%1 %2").arg(name).arg(suffix));
        }
    }
    stored[QLatin1String(kProfileTunnelKey)] = tunnel;

    const QString installError = installFromSettings(tunnel, stored);
    if (!installError.isEmpty()) {
        return installError;
    }

    const QVariantList previous = _profiles();
    if (originalIndex >= 0) {
        _profiles()[originalIndex] = stored;
    } else {
        _profiles().append(stored);
    }
    if (!_saveProfiles()) {
        _profiles() = previous;
        return tr("Could not write the tunnel settings file.");
    }
    if ((originalIndex >= 0) && (name != originalName)) {
        _renameInLinks(originalName, name, scope);
    }

    emit profilesChanged();
    return QString();
}

void WireGuardTunnel::_renameInLinks(const QString &from, const QString &to, const QString &scope)
{
    if (!LinkManager::instance()) {
        return;
    }
    bool changed = false;
    for (const SharedLinkConfigurationPtr &config : LinkManager::instance()->linkConfigurationList()) {
        if (!config) {
            continue;
        }
        // The scope's links, and a link elsewhere that found the tunnel by its name only (none of it is left)
        const bool follows = (config->room() == scope) || (_profileIndexForLink(from, config->room()) < 0);
        if (!follows) {
            continue;
        }
        if (config->wireGuardProfile() == from) {
            (void) config->setProperty("wireGuardProfile", to);
            changed = true;
        }
        if (config->adminWireGuardProfile() == from) {
            (void) config->setProperty("adminWireGuardProfile", to);
            changed = true;
        }
    }
    if (changed) {
        LinkManager::instance()->saveLinkConfigurationList();
    }
}

QString WireGuardTunnel::deleteProfile(const QString &name)
{
    const int index = _profileIndex(name, RoomScope::current());
    if (index < 0) {
        return QString();
    }

    // The Windows tunnel stays registered while a copy in another room still uses it
    const QString tunnel = _profiles().at(index).toMap().value(QLatin1String(kProfileTunnelKey)).toString();
    if (!_tunnelUsedElsewhere(tunnel, index)) {
        const QString removeError = remove(tunnel);
        if (!removeError.isEmpty()) {
            return removeError;
        }
    }

    _profiles().removeAt(index);
    (void) _saveProfiles();
    emit profilesChanged();
    return QString();
}

void WireGuardTunnel::moveProfile(int from, int to)
{
    // from and to count the tunnels of the current scope, as listed
    QVariantList &profiles = _profiles();
    QList<int> listed;
    const QString scope = RoomScope::current();
    for (int i = 0; i < profiles.count(); i++) {
        if (profiles.at(i).toMap().value(QLatin1String(RoomScope::kRoomKey)).toString() == scope) {
            listed.append(i);
        }
    }
    if ((from == to) || (from < 0) || (to < 0) || (from >= listed.count()) || (to >= listed.count())) {
        return;
    }

    profiles.move(listed.at(from), listed.at(to));
    (void) _saveProfiles();
    emit profilesChanged();
}

bool WireGuardTunnel::available()
{
#ifdef Q_OS_WIN
    return QFileInfo::exists(wireGuardExePath());
#else
    return false;
#endif
}

QString WireGuardTunnel::tunnelNameForLink(const QString &linkName)
{
    static const QRegularExpression disallowed(QStringLiteral("[^a-zA-Z0-9_=+.-]"));

    // Non-ASCII link names (e.g. Cyrillic) reduce to underscores, so a hash of the full name keeps
    // tunnels of different links apart.
    QString name = linkName;
    name.replace(disallowed, QStringLiteral("_"));
    const QString suffix = QStringLiteral("-%1").arg(qHash(linkName) & 0xFFFF, 4, 16, QLatin1Char('0'));
    // NXR- keeps NX Rover's tunnel services apart from the NX- ones of the earlier NX-GroundControl build
    const QString prefix = QStringLiteral("NXR-");
    name.truncate(kMaxTunnelNameLength - prefix.size() - suffix.size());
    return prefix + name + suffix;
}

QString WireGuardTunnel::install(const QString &tunnelName, const QString &confFilePath)
{
#ifdef Q_OS_WIN
    if (!available()) {
        return tr("WireGuard for Windows is not installed.");
    }
    if (tunnelName.isEmpty() || !QFileInfo::exists(confFilePath)) {
        return tr("The WireGuard configuration file was not found.");
    }

    // S-1-5-18 = SYSTEM, S-1-5-32-544 = Administrators: SIDs because the group names are localized.
    // The service DACL is the Windows default plus start/stop (RP/WP) for interactive users (IU).
    const QString script = QStringLiteral(
        "$ErrorActionPreference = 'Stop'\n"
        "$name = %1\n"
        "$service = 'WireGuardTunnel$' + $name\n"
        "$wireguard = %2\n"
        "$dir = Join-Path $env:ProgramData 'NX-Rover\\tunnels'\n"
        "New-Item -ItemType Directory -Force -Path $dir | Out-Null\n"
        "& icacls.exe $dir /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' | Out-Null\n"
        "if (Get-Service -Name $service -ErrorAction SilentlyContinue) {\n"
        "    & $wireguard /uninstalltunnelservice $name\n"
        "    for ($i = 0; $i -lt 50 -and (Get-Service -Name $service -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Milliseconds 200 }\n"
        "}\n"
        "$conf = Join-Path $dir ($name + '.conf')\n"
        "Copy-Item -LiteralPath %3 -Destination $conf -Force\n"
        "& $wireguard /installtunnelservice $conf\n"
        "for ($i = 0; $i -lt 50 -and -not (Get-Service -Name $service -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Milliseconds 200 }\n"
        "if (-not (Get-Service -Name $service -ErrorAction SilentlyContinue)) { exit 2 }\n"
        "& sc.exe config $service start= demand | Out-Null\n"
        "& sc.exe sdset $service 'D:(A;;CCLCSWRPWPDTLOCRRC;;;SY)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;CCLCSWRPWPLOCRRC;;;IU)(A;;CCLCSWLOCRRC;;;SU)' | Out-Null\n"
        "if ($LASTEXITCODE -ne 0) { exit 3 }\n"
        "Stop-Service -Name $service -Force -ErrorAction SilentlyContinue\n"
        "exit 0\n")
        .arg(psQuote(tunnelName), psQuote(QDir::toNativeSeparators(wireGuardExePath())),
             psQuote(QDir::toNativeSeparators(confFilePath)));

    const int exitCode = runElevated(script);
    if (exitCode == -1) {
        return tr("Administrator rights are required to register the tunnel.");
    }
    if (exitCode != 0) {
        qCWarning(WireGuardTunnelLog) << "Tunnel install script failed" << tunnelName << exitCode;
        return tr("Registering the WireGuard tunnel failed (code %1). Check that the file is a valid WireGuard configuration.").arg(exitCode);
    }
    return QString();
#else
    Q_UNUSED(tunnelName);
    Q_UNUSED(confFilePath);
    return tr("WireGuard tunnels are only supported on Windows.");
#endif
}

QString WireGuardTunnel::installFromSettings(const QString &tunnelName, const QVariantMap &settings)
{
    const QString privateKey = settingValue(settings, "privateKey");
    const QString address = settingValue(settings, "address");
    const QString peerPublicKey = settingValue(settings, "peerPublicKey");
    const QString endpoint = settingValue(settings, "endpoint");
    const QString allowedIps = settingValue(settings, "allowedIps");
    if (privateKey.isEmpty() || address.isEmpty() || peerPublicKey.isEmpty() || endpoint.isEmpty() || allowedIps.isEmpty()) {
        return tr("Fill in the address, the peer public key, the endpoint and the allowed IPs.");
    }

    // The elevated installer copies this into the protected tunnel directory; the temporary copy, which
    // holds the private key, is removed again when this function returns.
    QTemporaryFile confFile(QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath(QStringLiteral("nx-tunnel-XXXXXX.conf")));
    if (!confFile.open()) {
        return tr("Could not write the tunnel configuration.");
    }
    (void) confFile.write(confText(settings).toUtf8());
    confFile.close();

    return install(tunnelName, confFile.fileName());
}

QVariantMap WireGuardTunnel::settingsFromConfFile(const QString &confFilePath)
{
    const QString text = readConfFile(confFilePath);
    const QVariantMap settings = parseConfText(text).value(QStringLiteral("settings")).toMap();
    return settings.contains(QStringLiteral("privateKey")) ? settings : QVariantMap();
}

QString WireGuardTunnel::readConfFile(const QString &confFilePath)
{
    // A tunnel file is a few hundred bytes: anything large is not one
    constexpr qint64 kMaxConfBytes = 64 * 1024;
    QFile file(confFilePath);
    if ((file.size() > kMaxConfBytes) || !file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QString();
    }
    return QString::fromUtf8(file.read(kMaxConfBytes));
}

QString WireGuardTunnel::confText(const QVariantMap &settings)
{
    // The order and spelling of WireGuard for Windows; empty optional keys are left out
    QStringList lines = {QStringLiteral("[Interface]")};
    const auto add = [&lines, &settings](const char *key, const QString &confKey) {
        const QString value = settingValue(settings, key);
        if (!value.isEmpty()) {
            lines.append(confKey + QStringLiteral(" = ") + value);
        }
    };
    add("privateKey", QStringLiteral("PrivateKey"));
    add("address", QStringLiteral("Address"));
    add("dns", QStringLiteral("DNS"));
    add("mtu", QStringLiteral("MTU"));
    lines.append(QString());
    lines.append(QStringLiteral("[Peer]"));
    add("peerPublicKey", QStringLiteral("PublicKey"));
    add("presharedKey", QStringLiteral("PresharedKey"));
    add("allowedIps", QStringLiteral("AllowedIPs"));
    add("endpoint", QStringLiteral("Endpoint"));
    add("keepalive", QStringLiteral("PersistentKeepalive"));
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QVariantMap WireGuardTunnel::parseConfText(const QString &text)
{
    static const QHash<QString, QString> interfaceKeys = {
        {QStringLiteral("privatekey"), QStringLiteral("privateKey")},
        {QStringLiteral("address"), QStringLiteral("address")},
        {QStringLiteral("dns"), QStringLiteral("dns")},
        {QStringLiteral("mtu"), QStringLiteral("mtu")},
    };
    static const QHash<QString, QString> peerKeys = {
        {QStringLiteral("publickey"), QStringLiteral("peerPublicKey")},
        {QStringLiteral("presharedkey"), QStringLiteral("presharedKey")},
        {QStringLiteral("endpoint"), QStringLiteral("endpoint")},
        {QStringLiteral("allowedips"), QStringLiteral("allowedIps")},
        {QStringLiteral("persistentkeepalive"), QStringLiteral("keepalive")},
    };

    QVariantMap settings;
    QStringList ignored;
    const QHash<QString, QString> *sectionKeys = nullptr;
    bool inSection = false;
    int peerCount = 0;

    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        const QString line = rawLine.section(QLatin1Char('#'), 0, 0).trimmed();
        if (line.isEmpty()) {
            continue;
        }
        if (line.startsWith(QLatin1Char('['))) {
            const QString section = line.toLower();
            inSection = true;
            if (section == QLatin1String("[interface]")) {
                sectionKeys = &interfaceKeys;
            } else if (section == QLatin1String("[peer]")) {
                // Only the first peer is kept
                sectionKeys = (peerCount++ == 0) ? &peerKeys : nullptr;
                if (!sectionKeys) {
                    ignored.append(line);
                }
            } else {
                sectionKeys = nullptr;
                ignored.append(line);
            }
            continue;
        }

        // Split on the first '=' only: base64 keys end in '='
        const qsizetype separator = line.indexOf(QLatin1Char('='));
        const auto it = (sectionKeys && (separator > 0))
                            ? sectionKeys->constFind(line.left(separator).trimmed().toLower())
                            : interfaceKeys.constEnd();
        if (!sectionKeys || (separator <= 0) || (it == sectionKeys->constEnd())) {
            // A line of a section not kept goes with its section header, listed once
            if (!inSection || sectionKeys) {
                ignored.append(line);
            }
            continue;
        }
        const QString value = line.mid(separator + 1).trimmed();
        // Address/AllowedIPs/DNS may be repeated across lines; a .conf treats that as one list
        const QString existing = settings.value(*it).toString();
        settings[*it] = existing.isEmpty() ? value : (existing + QStringLiteral(", ") + value);
    }

    // What installFromSettings needs, named as in the text
    QStringList missing;
    static const QList<QPair<QString, QString>> required = {
        {QStringLiteral("privateKey"), QStringLiteral("PrivateKey")},
        {QStringLiteral("address"), QStringLiteral("Address")},
        {QStringLiteral("peerPublicKey"), QStringLiteral("PublicKey")},
        {QStringLiteral("allowedIps"), QStringLiteral("AllowedIPs")},
        {QStringLiteral("endpoint"), QStringLiteral("Endpoint")},
    };
    for (const auto &[key, confKey] : required) {
        if (settings.value(key).toString().trimmed().isEmpty()) {
            missing.append(confKey);
        }
    }

    return QVariantMap{
        {QStringLiteral("settings"), settings},
        {QStringLiteral("missing"), missing},
        {QStringLiteral("ignored"), ignored},
    };
}

QString WireGuardTunnel::generatePrivateKey()
{
    return runWg({QStringLiteral("genkey")});
}

QString WireGuardTunnel::publicKey(const QString &privateKey)
{
    if (privateKey.trimmed().isEmpty()) {
        return QString();
    }
    return runWg({QStringLiteral("pubkey")}, privateKey.trimmed().toLatin1() + '\n');
}

QString WireGuardTunnel::remove(const QString &tunnelName)
{
#ifdef Q_OS_WIN
    if (tunnelName.isEmpty() || (state(tunnelName) == State::NotInstalled)) {
        return QString();
    }

    const QString script = QStringLiteral(
        "$name = %1\n"
        "& %2 /uninstalltunnelservice $name\n"
        "$conf = Join-Path $env:ProgramData ('NX-Rover\\tunnels\\' + $name + '.conf')\n"
        "Remove-Item -LiteralPath $conf -Force -ErrorAction SilentlyContinue\n"
        "exit 0\n")
        .arg(psQuote(tunnelName), psQuote(QDir::toNativeSeparators(wireGuardExePath())));

    if (runElevated(script) != 0) {
        return tr("Administrator rights are required to remove the tunnel.");
    }
    return QString();
#else
    Q_UNUSED(tunnelName);
    return QString();
#endif
}

WireGuardTunnel::State WireGuardTunnel::state(const QString &tunnelName)
{
#ifdef Q_OS_WIN
    if (tunnelName.isEmpty()) {
        return State::NotInstalled;
    }
    const SC_HANDLE service = openService(tunnelName, SERVICE_QUERY_STATUS);
    if (!service) {
        return State::NotInstalled;
    }
    const DWORD current = serviceState(service);
    (void) CloseServiceHandle(service);
    return (current == SERVICE_STOPPED) ? State::Stopped : State::Running;
#else
    Q_UNUSED(tunnelName);
    return State::NotInstalled;
#endif
}

QString WireGuardTunnel::start(const QString &tunnelName)
{
#ifdef Q_OS_WIN
    const SC_HANDLE service = openService(tunnelName, SERVICE_START | SERVICE_QUERY_STATUS);
    if (!service) {
        return tr("The WireGuard tunnel of this link is not registered. Open the link settings and import its configuration again.");
    }

    static constexpr int kPollMs = 100;
    static constexpr int kMaxPolls = 150;
    const auto waitWhile = [service](DWORD pendingState) {
        int polls = 0;
        while ((serviceState(service) == pendingState) && (polls++ < kMaxPolls)) {
            QThread::msleep(kPollMs);
        }
    };

    // Reconnecting right after a disconnect finds the service still stopping; StartService then
    // reports it as running, so wait for the stop to finish first.
    waitWhile(SERVICE_STOP_PENDING);

    QString error;
    if (!StartServiceW(service, 0, nullptr) && (GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)) {
        error = tr("The WireGuard tunnel could not be started (error %1).").arg(GetLastError());
    } else {
        // The tunnel has to be up before the link opens its socket.
        waitWhile(SERVICE_START_PENDING);
        SERVICE_STATUS status = {};
        (void) QueryServiceStatus(service, &status);
        if (status.dwCurrentState != SERVICE_RUNNING) {
            const DWORD exitCode = (status.dwWin32ExitCode == ERROR_SERVICE_SPECIFIC_ERROR)
                ? status.dwServiceSpecificExitCode : status.dwWin32ExitCode;
            error = tr("The WireGuard tunnel did not come up (state %1, code %2).")
                        .arg(status.dwCurrentState).arg(exitCode);
        }
    }

    (void) CloseServiceHandle(service);
    return error;
#else
    Q_UNUSED(tunnelName);
    return tr("WireGuard tunnels are only supported on Windows.");
#endif
}

int WireGuardTunnel::closeStuckTunnels()
{
#ifdef Q_OS_WIN
    QStringList inUse;
    for (const SharedLinkInterfacePtr &link : LinkManager::instance()->links()) {
        const SharedLinkConfigurationPtr config = link ? link->linkConfiguration() : nullptr;
        if (config && !config->wireGuardProfile().isEmpty()) {
            inUse.append(tunnelForProfile(config->wireGuardProfile(), config->room()));
        }
    }
    inUse.append(AdminWatch::instance()->tunnel());

    const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE);
    if (!manager) {
        qCWarning(WireGuardTunnelLog) << "Cannot list the services" << GetLastError();
        return 0;
    }
    const QString prefix = serviceName(QString());
    QStringList running;
    DWORD resume = 0;
    for (;;) {
        DWORD needed = 0;
        DWORD count = 0;
        if (EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE, nullptr, 0, &needed, &count,
                                  &resume, nullptr) ||
            (GetLastError() != ERROR_MORE_DATA)) {
            break;
        }
        // From operator new, so aligned for the structures with pointers it receives
        std::vector<BYTE> buffer(needed);
        const BOOL complete = EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE,
                                                    buffer.data(), needed, &needed, &count, &resume, nullptr);
        const DWORD error = GetLastError();
        const auto *services = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW *>(buffer.data());
        for (DWORD i = 0; i < count; ++i) {
            const QString name = QString::fromWCharArray(services[i].lpServiceName);
            if (name.startsWith(prefix, Qt::CaseInsensitive)) {
                running.append(name.mid(prefix.size()));
            }
        }
        if (complete || (error != ERROR_MORE_DATA)) {
            break;
        }
    }
    (void) CloseServiceHandle(manager);

    int stopped = 0;
    for (const QString &tunnel : std::as_const(running)) {
        if (inUse.contains(tunnel, Qt::CaseInsensitive)) {
            continue;
        }
        // Opening for stop already fails for a tunnel the interactive user may not stop: not ours
        const SC_HANDLE service = openService(tunnel, SERVICE_QUERY_CONFIG | SERVICE_STOP);
        if (!service) {
            continue;
        }
        DWORD size = 0;
        (void) QueryServiceConfigW(service, nullptr, 0, &size);
        std::vector<BYTE> config(size);
        auto *settings = reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(config.data());
        const bool ours = (size > 0) && QueryServiceConfigW(service, settings, size, &size) &&
                          QString::fromWCharArray(settings->lpBinaryPathName)
                              .contains(QLatin1String("\\NX-Rover\\tunnels\\"), Qt::CaseInsensitive);
        SERVICE_STATUS status = {};
        if (ours && ControlService(service, SERVICE_CONTROL_STOP, &status)) {
            qCInfo(WireGuardTunnelLog) << "Closed the stuck tunnel" << tunnel;
            stopped++;
        }
        (void) CloseServiceHandle(service);
    }
    return stopped;
#else
    return 0;
#endif
}

void WireGuardTunnel::stop(const QString &tunnelName)
{
#ifdef Q_OS_WIN
    const SC_HANDLE service = openService(tunnelName, SERVICE_STOP);
    if (!service) {
        return;
    }
    SERVICE_STATUS status = {};
    (void) ControlService(service, SERVICE_CONTROL_STOP, &status);
    (void) CloseServiceHandle(service);
#else
    Q_UNUSED(tunnelName);
#endif
}
