#include "NetBirdTunnel.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QSettings>
#include <QtCore/QStandardPaths>
#include <QtCore/QTimer>
#include <QtCore/QUuid>
#include <QtQml/QJSEngine>
#include <algorithm>
#include <memory>

#include "LinkConfiguration.h"
#include "LinkManager.h"
#include "QGCLoggingCategory.h"
#include "RoomManager.h"
#include "SecretProtector.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

QGC_LOGGING_CATEGORY(NetBirdTunnelLog, "LinkTunnel.NetBirdTunnel")

namespace {

NetBirdTunnel* s_instance = nullptr;

/// A connecting network is not asked again within this time: each reconnection attempt of the link calls start()
constexpr qint64 kRecheckMs = 20000;
/// Registering and connecting goes through the management server, which can take a while on a slow uplink
constexpr int kToolTimeoutMs = 60000;
/// Signing in to a NetBird account in the browser
constexpr int kSignInTimeoutMs = 300000;
/// The devices of a network tried from its settings page are listed again this often
constexpr int kCheckMs = 4000;
/// A network that did not connect for want of internet and the like is tried again after this
constexpr int kRetryMs = 30000;

qint64 nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

constexpr const char* kNetworksArray = "NetBirdNetworks";

bool sameNetwork(const QString& one, const QString& other)
{
    return one.trimmed().compare(other.trimmed(), Qt::CaseInsensitive) == 0;
}

/// A link whose network is this computer's to manage: not a vehicle given to an operator
bool ownLink(const SharedLinkConfigurationPtr& config)
{
    return config && !config->isDynamic() && !config->fromRoom() && !config->netbirdNetwork().trimmed().isEmpty();
}

/// The tool's own message: from its last "Error: " on, on one line, else the last line it wrote
QString toolMessage(const QByteArray& output)
{
    const QString text = QString::fromUtf8(output).trimmed();
    const qsizetype error = text.lastIndexOf(QLatin1String("Error: "));
    if (error >= 0) {
        return text.mid(error + 7).simplified();
    }
    return text.section(QLatin1Char('\n'), -1).trimmed();
}

#ifdef Q_OS_WIN
void hideConsole(QProcess& process)
{
    // A console tool started by a window program would flash a console window
    process.setCreateProcessArgumentsModifier(
        [](QProcess::CreateProcessArguments* arguments) { arguments->flags |= CREATE_NO_WINDOW; });
}
#else
void hideConsole(QProcess&) {}
#endif

}  // namespace

NetBirdTunnel::NetBirdTunnel(QObject* parent) : QObject(parent)
{
    s_instance = this;
    _checkTimer.setInterval(kCheckMs);
    (void) connect(&_checkTimer, &QTimer::timeout, this, &NetBirdTunnel::_readChecked);
    _retryTimer.setSingleShot(true);
    _retryTimer.setInterval(kRetryMs);
    (void) connect(&_retryTimer, &QTimer::timeout, this, [this]() {
        if (_linkWants) {
            // Said once; from now on only in the log
            _want.quiet = true;
            _failedNetwork.clear();
            _reconcile();
        }
    });
    // A network NX connected goes down with NX, and the one in use before comes back
    (void) connect(qApp, &QCoreApplication::aboutToQuit, this, [this]() {
        if ((!_ours && !_switched) || !available()) {
            return;
        }
        QProcess process;
        hideConsole(process);
        process.setProgram(_cliPath());
        // One command each: nothing waits for the first to end here
        process.setArguments((_previousConnected && !_previousProfile.isEmpty())
                                 ? QStringList{QStringLiteral("up"), QStringLiteral("--profile"), _previousProfile,
                                               QStringLiteral("--no-browser")}
                                 : QStringList{QStringLiteral("down")});
        (void) process.startDetached();
    });
}

NetBirdTunnel* NetBirdTunnel::instance()
{
    if (!s_instance) {
        (void) new NetBirdTunnel(QCoreApplication::instance());
    }
    return s_instance;
}

NetBirdTunnel* NetBirdTunnel::create(QQmlEngine* qmlEngine, QJSEngine* jsEngine)
{
    Q_UNUSED(qmlEngine);
    Q_UNUSED(jsEngine);

    NetBirdTunnel* const tunnel = instance();
    QJSEngine::setObjectOwnership(tunnel, QJSEngine::CppOwnership);
    return tunnel;
}

QString NetBirdTunnel::_cliPath()
{
#ifdef Q_OS_WIN
    for (const char* const variable : {"ProgramFiles", "ProgramFiles(x86)"}) {
        const QString base = qEnvironmentVariable(variable);
        if (!base.isEmpty()) {
            const QString path = QDir(base).filePath(QStringLiteral("NetBird/netbird.exe"));
            if (QFileInfo::exists(path)) {
                return path;
            }
        }
    }
    return QString();
#else
    return QStandardPaths::findExecutable(QStringLiteral("netbird"));
#endif
}

bool NetBirdTunnel::available()
{
    return !_cliPath().isEmpty();
}

QString NetBirdTunnel::profileName(const QString& network)
{
    // Clients before profile display names keep only letters, digits, '_' and '-' of a profile's name: the name
    // asked for is the name the client reports back
    QString name = QStringLiteral("nx-");
    for (const QChar character : network.trimmed()) {
        name += (character.isLetterOrNumber() || (character == QLatin1Char('_')) || (character == QLatin1Char('-')))
                    ? character
                    : QLatin1Char('-');
    }
    return name;
}

QVariantList NetBirdTunnel::_stored()
{
    QVariantList networks;
    QSettings settings;
    const int count = settings.beginReadArray(QLatin1String(kNetworksArray));
    for (int i = 0; i < count; i++) {
        settings.setArrayIndex(i);
        networks.append(QVariantMap{
            {QStringLiteral("name"), settings.value(QStringLiteral("name")).toString()},
            {QStringLiteral("managementUrl"), settings.value(QStringLiteral("managementUrl")).toString()},
            {QStringLiteral("setupKey"), SecretProtector::unprotect(settings.value(QStringLiteral("setupKey")).toString())},
        });
    }
    settings.endArray();
    return networks;
}

void NetBirdTunnel::_store(const QVariantList& networks)
{
    QSettings settings;
    settings.remove(QLatin1String(kNetworksArray));
    settings.beginWriteArray(QLatin1String(kNetworksArray), static_cast<int>(networks.size()));
    for (int i = 0; i < networks.size(); i++) {
        const QVariantMap network = networks.at(i).toMap();
        settings.setArrayIndex(i);
        settings.setValue(QStringLiteral("name"), network.value(QStringLiteral("name")));
        settings.setValue(QStringLiteral("managementUrl"), network.value(QStringLiteral("managementUrl")));
        settings.setValue(QStringLiteral("setupKey"),
                          SecretProtector::protect(network.value(QStringLiteral("setupKey")).toString()));
    }
    settings.endArray();
}

QVariantList NetBirdTunnel::networks() const
{
    QVariantList networks;
    const auto append = [&networks](const QString& name, const QString& managementUrl, const QString& setupKey) {
        networks.append(QVariantMap{
            {QStringLiteral("name"), name},
            {QStringLiteral("managementUrl"), managementUrl},
            {QStringLiteral("hasKey"), !setupKey.isEmpty()},
            {QStringLiteral("links"), QStringList()},
        });
    };
    for (const QVariant& value : _stored()) {
        const QVariantMap network = value.toMap();
        append(network.value(QStringLiteral("name")).toString(), network.value(QStringLiteral("managementUrl")).toString(),
               network.value(QStringLiteral("setupKey")).toString());
    }
    if (!LinkManager::instance()) {
        return networks;
    }
    for (const SharedLinkConfigurationPtr& config : LinkManager::instance()->linkConfigurationList()) {
        if (!ownLink(config)) {
            continue;
        }
        qsizetype index = 0;
        while ((index < networks.size()) &&
               !sameNetwork(networks.at(index).toMap().value(QStringLiteral("name")).toString(), config->netbirdNetwork())) {
            index++;
        }
        if (index == networks.size()) {
            // Typed into the link before there was a list, or come with a vehicle of a room
            append(config->netbirdNetwork().trimmed(), config->netbirdManagementUrl(), config->netbirdSetupKey());
        }
        QVariantMap network = networks.at(index).toMap();
        network[QStringLiteral("links")] = network.value(QStringLiteral("links")).toStringList() << config->name();
        networks[index] = network;
    }
    return networks;
}

QVariantMap NetBirdTunnel::network(const QString& name) const
{
    for (const QVariant& value : _stored()) {
        if (sameNetwork(value.toMap().value(QStringLiteral("name")).toString(), name)) {
            return value.toMap();
        }
    }
    if (LinkManager::instance()) {
        for (const SharedLinkConfigurationPtr& config : LinkManager::instance()->linkConfigurationList()) {
            if (ownLink(config) && sameNetwork(config->netbirdNetwork(), name)) {
                return QVariantMap{
                    {QStringLiteral("name"), config->netbirdNetwork().trimmed()},
                    {QStringLiteral("managementUrl"), config->netbirdManagementUrl()},
                    {QStringLiteral("setupKey"), config->netbirdSetupKey()},
                };
            }
        }
    }
    return QVariantMap();
}

QString NetBirdTunnel::saveNetwork(const QString& originalName, const QString& name, const QString& managementUrl,
                                   const QString& setupKey)
{
    if (name.trimmed().isEmpty()) {
        return tr("Enter the name of the network.");
    }
    if (!sameNetwork(originalName, name) && !network(name).isEmpty()) {
        return tr("There is a network of this name already.");
    }
    const QVariantMap saved{
        {QStringLiteral("name"), name.trimmed()},
        {QStringLiteral("managementUrl"), managementUrl.trimmed()},
        {QStringLiteral("setupKey"), setupKey.trimmed()},
    };
    QVariantList networks = _stored();
    qsizetype index = 0;
    while ((index < networks.size()) &&
           !sameNetwork(networks.at(index).toMap().value(QStringLiteral("name")).toString(), originalName)) {
        index++;
    }
    if (index < networks.size()) {
        networks[index] = saved;
    } else {
        networks.append(saved);
    }
    _store(networks);
    if (!originalName.trimmed().isEmpty()) {
        _updateLinks(originalName, saved);
    }
    emit networksChanged();
    return QString();
}

void NetBirdTunnel::deleteNetwork(const QString& name)
{
    QVariantList networks = _stored();
    networks.removeIf([&name](const QVariant& value) {
        return sameNetwork(value.toMap().value(QStringLiteral("name")).toString(), name);
    });
    _store(networks);
    _updateLinks(name, QVariantMap());
    emit networksChanged();
}

void NetBirdTunnel::_updateLinks(const QString& name, const QVariantMap& network)
{
    if (!LinkManager::instance()) {
        return;
    }
    bool changed = false;
    for (const SharedLinkConfigurationPtr& config : LinkManager::instance()->linkConfigurationList()) {
        if (ownLink(config) && sameNetwork(config->netbirdNetwork(), name)) {
            config->setNetbird(network.value(QStringLiteral("name")).toString(),
                               network.value(QStringLiteral("managementUrl")).toString(),
                               network.value(QStringLiteral("setupKey")).toString());
            changed = true;
        }
    }
    if (changed) {
        LinkManager::instance()->saveLinkConfigurationList();
    }
}

QProcess* NetBirdTunnel::_run(const QStringList& arguments, Done done, int timeoutMs, Progress progress)
{
    const QString program = _cliPath();
    if (program.isEmpty()) {
        done(false, QByteArray(), tr("The NetBird client is not installed on this computer (no netbird.exe)."));
        return nullptr;
    }

    QProcess* const process = new QProcess(this);
    hideConsole(*process);
    process->setProcessChannelMode(QProcess::SeparateChannels);
    QTimer* const timeout = new QTimer(process);
    timeout->setSingleShot(true);
    // Read as it comes: what it says while it runs (the sign-in) may be on either output
    const auto output = std::make_shared<QByteArray>();
    const auto errors = std::make_shared<QByteArray>();
    const auto read = [process, output, errors, progress]() {
        const qsizetype before = output->size() + errors->size();
        output->append(process->readAllStandardOutput());
        errors->append(process->readAllStandardError());
        if (progress && ((output->size() + errors->size()) > before)) {
            progress(*output + *errors);
        }
    };
    (void) connect(process, &QProcess::readyReadStandardOutput, this, read);
    (void) connect(process, &QProcess::readyReadStandardError, this, read);
    // Called once: the process ends, fails to start or runs too long
    const auto finish = [process, timeout, output, errors, read, done](bool ok, const QString& error) {
        if (process->property("nxDone").toBool()) {
            return;
        }
        process->setProperty("nxDone", true);
        timeout->stop();
        read();
        done(ok, *output, ok ? QString() : (error.isEmpty() ? toolMessage(errors->isEmpty() ? *output : *errors) : error));
        process->deleteLater();
    };
    (void) connect(process, &QProcess::finished, this, [finish](int exitCode, QProcess::ExitStatus status) {
        finish((status == QProcess::NormalExit) && (exitCode == 0), QString());
    });
    (void) connect(process, &QProcess::errorOccurred, this, [process, finish](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            finish(false, tr("The NetBird client could not be run: %1").arg(process->errorString()));
        }
    });
    (void) connect(timeout, &QTimer::timeout, this, [process, finish]() {
        process->kill();
        finish(false, tr("The NetBird client did not answer."));
    });
    timeout->start((timeoutMs > 0) ? timeoutMs : kToolTimeoutMs);
    process->start(program, arguments);
    return process;
}

// ---- what links and the settings page ask for --------------------------------------------------------------------

void NetBirdTunnel::start(const QString& network, const QString& managementUrl, const QString& setupKey,
                          const QString& linkName, bool quiet)
{
    if (!network.trimmed().isEmpty()) {
        instance()->_start(Want{network.trimmed(), managementUrl.trimmed(), setupKey.trimmed(), linkName, quiet});
    }
}

void NetBirdTunnel::stop(const QString& network)
{
    if (!network.trimmed().isEmpty()) {
        instance()->_stop(network.trimmed());
    }
}

QString NetBirdTunnel::_networkInUse(const QString& network, const QString& other)
{
    return tr("NetBird network \"%1\" cannot connect while links use \"%2\": the NetBird client is on one network at a "
              "time.").arg(network, other);
}

void NetBirdTunnel::_start(const Want& want)
{
    if (_linkWants && !sameNetwork(_want.network, want.network)) {
        const QString message = _networkInUse(want.network, _want.network);
        qCWarning(NetBirdTunnelLog) << want.linkName << message;
        if (!want.quiet) {
            emit problem(want.linkName, message);
        }
        return;
    }
    if (_checkWants && !sameNetwork(_want.network, want.network)) {
        // A vehicle goes before a try from the settings
        _checkWants = false;
        _checkTimer.stop();
        _setChecked(QVariantMap());
    }
    _linkWants = true;
    _want = want;
    const bool known = sameNetwork(_connectedNetwork, want.network) || sameNetwork(_failedNetwork, want.network);
    if (known && ((nowMs() - _askedMs) < kRecheckMs)) {
        return;
    }
    _connectedNetwork.clear();
    _failedNetwork.clear();
    _reconcile();
}

void NetBirdTunnel::_letGo()
{
    _want = Want();
    _retryTimer.stop();
    if (_signIn) {
        // Nobody waits for the sign-in any more; the step ends with it
        _signIn->kill();
    }
    _reconcile();
}

void NetBirdTunnel::_stop(const QString& network)
{
    if (!_linkWants || !sameNetwork(_want.network, network)) {
        return;
    }
    _linkWants = false;
    if (!_checkWants) {
        _letGo();
    }
}

void NetBirdTunnel::check(const QString& name)
{
    const QVariantMap network = this->network(name);
    if (network.isEmpty()) {
        return;
    }
    const Want want{network.value(QStringLiteral("name")).toString(), network.value(QStringLiteral("managementUrl")).toString(),
                    network.value(QStringLiteral("setupKey")).toString(), QString(), true};
    if (_linkWants && !sameNetwork(_want.network, want.network)) {
        _setChecked({{QStringLiteral("network"), want.network},
                     {QStringLiteral("error"), _networkInUse(want.network, _want.network)}});
        return;
    }
    _checkWants = true;
    if (!_linkWants) {
        _want = want;
    }
    _failedNetwork.clear();
    _connectedNetwork.clear();
    _setChecked({{QStringLiteral("network"), want.network}, {QStringLiteral("busy"), true}});
    _reconcile();
}

void NetBirdTunnel::endCheck()
{
    _checkTimer.stop();
    _setChecked(QVariantMap());
    if (!_checkWants) {
        return;
    }
    _checkWants = false;
    if (!_linkWants) {
        _letGo();
    }
}

void NetBirdTunnel::_setChecked(const QVariantMap& checked)
{
    if (checked != _checked) {
        _checked = checked;
        emit checkedChanged();
    }
}

void NetBirdTunnel::_readChecked()
{
    if (!_checkWants || _busy) {
        return;
    }
    const QString network = _want.network;
    _run({QStringLiteral("status"), QStringLiteral("--json")}, [this, network](bool ok, const QByteArray& output, const QString&) {
        if (!ok || !_checkWants || !sameNetwork(_want.network, network)) {
            return;
        }
        const QJsonObject status = QJsonDocument::fromJson(output).object();
        QVariantList devices;
        for (const QJsonValue& value : status.value(QLatin1String("peers")).toObject().value(QLatin1String("details")).toArray()) {
            const QJsonObject peer = value.toObject();
            devices.append(QVariantMap{
                {QStringLiteral("name"), peer.value(QLatin1String("fqdn")).toString()},
                {QStringLiteral("address"), peer.value(QLatin1String("netbirdIp")).toString()},
                {QStringLiteral("connected"), peer.value(QLatin1String("status")).toString() == QLatin1String("Connected")},
            });
        }
        std::sort(devices.begin(), devices.end(), [](const QVariant& one, const QVariant& other) {
            return one.toMap().value(QStringLiteral("name")).toString() < other.toMap().value(QStringLiteral("name")).toString();
        });
        _setChecked({
            {QStringLiteral("network"), network},
            {QStringLiteral("busy"), false},
            {QStringLiteral("connected"), status.value(QLatin1String("daemonStatus")).toString() == QLatin1String("Connected")},
            {QStringLiteral("address"), status.value(QLatin1String("netbirdIp")).toString().section(QLatin1Char('/'), 0, 0)},
            {QStringLiteral("name"), status.value(QLatin1String("fqdn")).toString()},
            {QStringLiteral("devices"), devices},
        });
    });
}

// ---- bringing the client there -----------------------------------------------------------------------------------

void NetBirdTunnel::_stepDone()
{
    _busy = false;
    _switched = false;
    _reconcile();
}

void NetBirdTunnel::_reconcile()
{
    if (_busy) {
        return;
    }
    if (_want.network.isEmpty()) {
        _connectedNetwork.clear();
        _failedNetwork.clear();
        if (_ours) {
            _busy = true;
            qCInfo(NetBirdTunnelLog) << "Disconnecting the NetBird network";
            _restorePrevious(true);
        }
        return;
    }
    if (!sameNetwork(_connectedNetwork, _want.network) && !sameNetwork(_failedNetwork, _want.network)) {
        _busy = true;
        _connect(_want);
    }
}

void NetBirdTunnel::_connect(const Want& want)
{
    _askedMs = nowMs();
    if (!available()) {
        _failed(want, tr("The NetBird client is not installed on this computer (no netbird.exe)."), true);
        return;
    }
    // Which profile is in use, and whether it is connected: a network connected already is left alone
    _run({QStringLiteral("status"), QStringLiteral("--json")}, [this, want](bool listed, const QByteArray& output, const QString&) {
        const QJsonObject status = listed ? QJsonDocument::fromJson(output).object() : QJsonObject();
        const QString active = status.value(QLatin1String("profileName")).toString();
        // Up, or on its way: a network still connecting is left to finish
        const QString daemonStatus = status.value(QLatin1String("daemonStatus")).toString();
        const bool connected = (daemonStatus == QLatin1String("Connected")) || (daemonStatus == QLatin1String("Connecting"));
        const bool same = (active == profileName(want.network));
        if (same && connected) {
            _connected(want, _ours);
            return;
        }
        if (!_ours) {
            _previousProfile = same ? QString() : active;
            _previousConnected = connected && !same;
        }
        qCInfo(NetBirdTunnelLog) << "Connecting NetBird network" << want.network << "for" << want.linkName;
        _up(want, false);
    });
}

QString NetBirdTunnel::_computerName()
{
    // Dots would cut the name short, and spaces are not kept
    QString name = RoomManager::instance() ? RoomManager::instance()->deviceName().simplified() : QString();
    for (QChar& character : name) {
        if (!character.isLetterOrNumber() && (character != QLatin1Char('_'))) {
            character = QLatin1Char('-');
        }
    }
    return name.isEmpty() ? QString() : (QStringLiteral("NX-") + name.left(40));
}

void NetBirdTunnel::_up(const Want& want, bool profileAdded)
{
    _switched = true;
    const QString profile = profileName(want.network);
    QStringList arguments{QStringLiteral("up"), QStringLiteral("--profile"), profile};
    if (!want.managementUrl.isEmpty()) {
        arguments << QStringLiteral("--management-url") << want.managementUrl;
    }
    // Who it is, in the list of computers of the NetBird dashboard
    const QString computer = _computerName();
    if (!computer.isEmpty()) {
        arguments << QStringLiteral("--hostname") << computer;
    }
    // The key goes in a file the tool reads, not on its command line
    QString keyFile;
    if (!want.setupKey.isEmpty()) {
        const QString folder =
            QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("netbird"));
        (void) QDir().mkpath(folder);
        keyFile = QDir(folder).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
        QFile file(keyFile);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            (void) file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            (void) file.write(want.setupKey.toUtf8());
            file.close();
            arguments << QStringLiteral("--setup-key-file") << QDir::toNativeSeparators(keyFile);
        } else {
            keyFile.clear();
        }
    }
    // Without a key a computer not in the network yet signs in to a NetBird account in the browser: only when someone
    // has just asked for the network, not on reconnection attempts
    const bool signIn = keyFile.isEmpty() && (!want.quiet || want.linkName.isEmpty());
    if (!signIn) {
        arguments << QStringLiteral("--no-browser");
    }
    const auto told = std::make_shared<bool>(false);
    const Progress progress = !signIn ? Progress() : [this, want, told](const QByteArray& output) {
        if (*told || !output.contains("SSO login")) {
            return;
        }
        *told = true;
        const QString message = tr("Sign in to NetBird in the browser window that opened, to join the network \"%1\".").arg(want.network);
        if (!want.linkName.isEmpty()) {
            emit problem(want.linkName, message);
        }
        if (_checkWants) {
            _setChecked({{QStringLiteral("network"), want.network}, {QStringLiteral("busy"), true}, {QStringLiteral("note"), message}});
        }
    };

    QProcess* const process = _run(arguments, [this, want, profile, keyFile, profileAdded](bool started, const QByteArray&, const QString& error) {
        if (!keyFile.isEmpty()) {
            (void) QFile::remove(keyFile);
        }
        if (started) {
            _connected(want, true);
            return;
        }
        // Clients before late 2026 do not make a profile by themselves
        const bool noProfile = error.contains(QLatin1String("profile"), Qt::CaseInsensitive) &&
                               (error.contains(QLatin1String("not exist")) || error.contains(QLatin1String("not found"), Qt::CaseInsensitive));
        if (noProfile && !profileAdded) {
            _run({QStringLiteral("profile"), QStringLiteral("add"), profile}, [this, want](bool, const QByteArray&, const QString&) {
                _up(want, true);
            });
            return;
        }
        bool lasting = false;
        const QString explained = _explained(error, !want.setupKey.isEmpty(), lasting);
        _failed(want, explained, lasting);
    }, signIn ? kSignInTimeoutMs : kToolTimeoutMs, progress);
    _signIn = signIn ? process : nullptr;
}

QString NetBirdTunnel::_explained(const QString& error, bool withKey, bool& lasting)
{
    if (error.contains(QLatin1String("connect to daemon")) || error.contains(QLatin1String("connect to service CLI"))) {
        return tr("the NetBird service is not running. Start the NetBird app, or install it again.");
    }
    lasting = true;
    if (error.contains(QLatin1String("unknown flag")) || error.contains(QLatin1String("unknown command"))) {
        return tr("the NetBird client is too old. Install the current version from netbird.io.");
    }
    if (error.contains(QLatin1String("setup key"), Qt::CaseInsensitive) || error.contains(QLatin1String("setup-key"), Qt::CaseInsensitive)) {
        return withKey ? tr("the setup key was not accepted. It may be wrong, used up, expired or revoked.")
                       : tr("this computer is not in the network yet: a setup key or a sign-in is needed.");
    }
    // Without a key only a new connection asks to sign in again
    lasting = !withKey;
    return error;
}

void NetBirdTunnel::_connected(const Want& want, bool ours)
{
    _ours = ours;
    _connectedNetwork = want.network;
    _failedNetwork.clear();
    _askedMs = nowMs();
    _retryTimer.stop();
    _stepDone();
    if (_checkWants && sameNetwork(_want.network, want.network)) {
        _checkTimer.start();
        _readChecked();
    }
}

void NetBirdTunnel::_failed(const Want& want, const QString& error, bool lasting)
{
    _failedNetwork = want.network;
    _connectedNetwork.clear();
    _askedMs = nowMs();
    const QString message = tr("NetBird network \"%1\" did not connect: %2").arg(want.network, error);
    qCWarning(NetBirdTunnelLog) << want.linkName << message;
    // Closed meanwhile: nobody waits for it
    if (sameNetwork(_want.network, want.network)) {
        if (_linkWants && !_want.quiet) {
            emit problem(_want.linkName, message);
        }
        if (_checkWants) {
            _setChecked({{QStringLiteral("network"), want.network}, {QStringLiteral("error"), message}});
        }
        if (_linkWants && !lasting) {
            _retryTimer.start();
        }
    }
    // The attempt switched to the network's profile, and took down the one connected before
    _restorePrevious(false);
}

void NetBirdTunnel::_restorePrevious(bool down)
{
    const QString previous = _previousProfile;
    const auto finished = [this]() {
        _ours = false;
        _previousProfile.clear();
        _previousConnected = false;
        _stepDone();
    };
    if (_previousConnected && !previous.isEmpty()) {
        // Takes the network of the profile in use down first
        _run({QStringLiteral("up"), QStringLiteral("--profile"), previous, QStringLiteral("--no-browser")},
             [finished, previous](bool ok, const QByteArray&, const QString& error) {
            if (!ok) {
                qCWarning(NetBirdTunnelLog) << "Could not connect NetBird profile" << previous << "again:" << error;
            }
            finished();
        });
        return;
    }
    const auto select = [this, previous, finished]() {
        if (previous.isEmpty()) {
            finished();
            return;
        }
        _run({QStringLiteral("profile"), QStringLiteral("select"), previous},
             [finished, previous](bool ok, const QByteArray&, const QString& error) {
            if (!ok) {
                qCWarning(NetBirdTunnelLog) << "Could not select NetBird profile" << previous << error;
            }
            finished();
        });
    };
    if (!down) {
        select();
        return;
    }
    _run({QStringLiteral("down")}, [select](bool ok, const QByteArray&, const QString& error) {
        if (!ok) {
            qCWarning(NetBirdTunnelLog) << "The NetBird network did not disconnect:" << error;
        }
        select();
    });
}
