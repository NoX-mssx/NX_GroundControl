#include "NetBirdTunnel.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QProcess>
#include <QtCore/QStandardPaths>
#include <QtCore/QTimer>
#include <QtCore/QUuid>
#include <QtQml/QJSEngine>

#include "QGCLoggingCategory.h"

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

qint64 nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

/// The tool's own message: the last line it wrote, without a leading "Error: "
QString toolMessage(const QByteArray& output)
{
    const QStringList lines = QString::fromUtf8(output).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QString line = lines.isEmpty() ? QString() : lines.constLast().trimmed();
    if (line.startsWith(QLatin1String("Error: "))) {
        line = line.mid(7);
    }
    return line;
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
    // A network NX connected goes down with NX (the profile in use before stays selected as it is now)
    (void) connect(qApp, &QCoreApplication::aboutToQuit, this, [this]() {
        bool ours = false;
        for (const Use& use : std::as_const(_uses)) {
            ours = ours || use.ours;
        }
        if (!ours || !available()) {
            return;
        }
        QProcess process;
        hideConsole(process);
        process.setProgram(_cliPath());
        process.setArguments({QStringLiteral("down")});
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

void NetBirdTunnel::_run(const QStringList& arguments, Done done)
{
    const QString program = _cliPath();
    if (program.isEmpty()) {
        done(false, QByteArray(), tr("The NetBird client is not installed on this computer (no netbird.exe)."));
        return;
    }

    QProcess* const process = new QProcess(this);
    hideConsole(*process);
    process->setProcessChannelMode(QProcess::SeparateChannels);
    QTimer* const timeout = new QTimer(process);
    timeout->setSingleShot(true);
    // Called once: the process ends, fails to start or runs too long
    auto finish = [process, timeout, done](bool ok, const QString& error) {
        if (process->property("nxDone").toBool()) {
            return;
        }
        process->setProperty("nxDone", true);
        timeout->stop();
        const QByteArray output = process->readAllStandardOutput();
        const QByteArray errors = process->readAllStandardError();
        done(ok, output, ok ? QString() : (error.isEmpty() ? toolMessage(errors.isEmpty() ? output : errors) : error));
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
    timeout->start(kToolTimeoutMs);
    process->start(program, arguments);
}

void NetBirdTunnel::start(const QString& network, const QString& managementUrl, const QString& setupKey,
                          const QString& linkName, bool quiet)
{
    if (network.trimmed().isEmpty()) {
        return;
    }
    instance()->_start(network.trimmed(), managementUrl.trimmed(), setupKey.trimmed(), linkName, quiet);
}

void NetBirdTunnel::stop(const QString& network)
{
    if (!network.trimmed().isEmpty()) {
        instance()->_stop(network.trimmed());
    }
}

void NetBirdTunnel::_start(const QString& network, const QString& managementUrl, const QString& setupKey,
                           const QString& linkName, bool quiet)
{
    Use& use = _uses[network];
    use.stopWanted = false;
    if (use.busy || ((use.ours || use.failed) && ((nowMs() - use.checkedMs) < kRecheckMs))) {
        return;
    }
    use.busy = true;
    use.checkedMs = nowMs();
    const QString profile = profileName(network);

    // Which profile is in use, and whether it is connected: a network connected already is left alone
    _run({QStringLiteral("status"), QStringLiteral("--json")},
         [this, network, managementUrl, setupKey, linkName, quiet, profile](bool listed, const QByteArray& output,
                                                                           const QString&) {
        const QJsonObject status = listed ? QJsonDocument::fromJson(output).object() : QJsonObject();
        const QString active = status.value(QLatin1String("profileName")).toString();
        // Up, or on its way: a network still connecting is left to finish
        const QString daemonStatus = status.value(QLatin1String("daemonStatus")).toString();
        const bool connected = (daemonStatus == QLatin1String("Connected")) || (daemonStatus == QLatin1String("Connecting"));
        Use& use = _uses[network];
        if ((active == profile) && connected) {
            use.busy = false;
            if (use.stopWanted) {
                _stop(network);
            }
            return;
        }
        if (!use.ours) {
            use.previousProfile = (active == profile) ? QString() : active;
            use.previousConnected = connected && (active != profile);
        }

        // The key goes in a file the tool reads, not on its command line
        QStringList arguments{QStringLiteral("up"), QStringLiteral("--profile"), profile, QStringLiteral("--no-browser")};
        if (!managementUrl.isEmpty()) {
            arguments << QStringLiteral("--management-url") << managementUrl;
        }
        QString keyFile;
        if (!setupKey.isEmpty()) {
            const QString folder = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
                                       .filePath(QStringLiteral("netbird"));
            (void) QDir().mkpath(folder);
            keyFile = QDir(folder).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
            QFile file(keyFile);
            if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                (void) file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
                (void) file.write(setupKey.toUtf8());
                file.close();
                arguments << QStringLiteral("--setup-key-file") << QDir::toNativeSeparators(keyFile);
            } else {
                keyFile.clear();
            }
        }

        qCInfo(NetBirdTunnelLog) << "Connecting NetBird network" << network << "for" << linkName;
        const bool withKey = !keyFile.isEmpty();
        _run(arguments, [this, network, linkName, quiet, keyFile, withKey](bool started, const QByteArray&, const QString& error) {
            if (!keyFile.isEmpty()) {
                (void) QFile::remove(keyFile);
            }
            Use& use = _uses[network];
            use.busy = false;
            use.failed = !started;
            if (started) {
                use.ours = true;
                if (use.stopWanted) {
                    _stop(network);
                }
                return;
            }
            QString message = tr("NetBird network \"%1\" did not connect: %2").arg(network, error);
            if (!withKey) {
                // A computer not registered yet waits for a sign-in in the browser, which NX does not open
                message += QLatin1Char(' ') + tr("Without a setup key in the link this computer must be registered in the network already.");
            }
            qCWarning(NetBirdTunnelLog) << linkName << message;
            if (!quiet) {
                emit problem(linkName, message);
            }
            // A failed attempt switched to the network's profile, and took down the one connected before
            if (!use.ours) {
                _restorePrevious(use);
            }
            if (use.stopWanted) {
                (void) _uses.remove(network);
            }
        });
    });
}

void NetBirdTunnel::_stop(const QString& network)
{
    const auto found = _uses.find(network);
    if (found == _uses.end()) {
        return;
    }
    if (found->busy) {
        found->stopWanted = true;
        return;
    }
    const Use use = *found;
    _uses.erase(found);
    if (!use.ours) {
        return;
    }

    qCInfo(NetBirdTunnelLog) << "Disconnecting NetBird network" << network;
    _run({QStringLiteral("down")}, [this, network, use](bool down, const QByteArray&, const QString& error) {
        if (!down) {
            qCWarning(NetBirdTunnelLog) << "NetBird network" << network << "did not disconnect:" << error;
        }
        _restorePrevious(use);
    });
}

void NetBirdTunnel::_restorePrevious(const Use& use)
{
    if (use.previousProfile.isEmpty()) {
        return;
    }
    // The profile in use before comes back, connected again if it was
    _run({QStringLiteral("profile"), QStringLiteral("select"), use.previousProfile},
         [this, use](bool selected, const QByteArray&, const QString& selectError) {
        if (!selected) {
            qCWarning(NetBirdTunnelLog) << "Could not select NetBird profile" << use.previousProfile << selectError;
            return;
        }
        if (use.previousConnected) {
            _run({QStringLiteral("up"), QStringLiteral("--no-browser")}, [](bool, const QByteArray&, const QString&) {});
        }
    });
}
