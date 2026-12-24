#include "PritunlTunnel.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QProcess>
#include <QtCore/QSettings>
#include <QtCore/QStandardPaths>
#include <QtCore/QTimer>
#include <QtCore/QUuid>
#include <QtQml/QJSEngine>

#include "QGCLoggingCategory.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

QGC_LOGGING_CATEGORY(PritunlTunnelLog, "LinkTunnel.PritunlTunnel")

namespace {

PritunlTunnel* s_instance = nullptr;

/// A connecting profile is not asked again within this time: each reconnection attempt of the link calls start()
constexpr qint64 kRecheckMs = 20000;
/// The tool syncs the profile with its server before connecting, which can take a while on a slow uplink
constexpr int kToolTimeoutMs = 60000;
/// A room's profile stays in Pritunl Client this long after its vehicle is given back: moving to the next vehicle
/// keeps it connected
constexpr int kLeasedRemoveDelayMs = 30000;
/// Ids of the room's profiles NX added to Pritunl Client and has not removed yet
constexpr const char* kAddedKey = "PritunlTunnel/addedProfiles";

qint64 nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

/// The tool's own message: the last line it wrote, without its "cmd:"/"sprofile:" prefix
QString toolMessage(const QByteArray& output)
{
    const QStringList lines = QString::fromUtf8(output).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QString line = lines.isEmpty() ? QString() : lines.constLast().trimmed();
    const qsizetype colon = line.indexOf(QLatin1String(": "));
    if ((colon > 0) && (colon < 12) && !line.left(colon).contains(QLatin1Char(' '))) {
        line = line.mid(colon + 2);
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

PritunlTunnel::PritunlTunnel(QObject* parent) : QObject(parent)
{
    s_instance = this;
    // The room's profiles still in Pritunl Client go with NX (a leftover is removed at the next start too)
    (void) connect(qApp, &QCoreApplication::aboutToQuit, this, [this]() {
        for (const Leased& leased : std::as_const(_leased)) {
            if (!leased.ours || leased.id.isEmpty() || !available()) {
                continue;
            }
            QProcess process;
            hideConsole(process);
            process.setProgram(_cliPath());
            process.setArguments({QStringLiteral("remove"), leased.id});
            (void) process.startDetached();
        }
    });
}

PritunlTunnel* PritunlTunnel::instance()
{
    if (!s_instance) {
        (void) new PritunlTunnel(QCoreApplication::instance());
    }
    return s_instance;
}

PritunlTunnel* PritunlTunnel::create(QQmlEngine* qmlEngine, QJSEngine* jsEngine)
{
    Q_UNUSED(qmlEngine);
    Q_UNUSED(jsEngine);

    PritunlTunnel* const tunnel = instance();
    QJSEngine::setObjectOwnership(tunnel, QJSEngine::CppOwnership);
    return tunnel;
}

QString PritunlTunnel::_cliPath()
{
#ifdef Q_OS_WIN
    for (const char* const variable : {"ProgramFiles(x86)", "ProgramFiles"}) {
        const QString base = qEnvironmentVariable(variable);
        if (!base.isEmpty()) {
            const QString path = QDir(base).filePath(QStringLiteral("Pritunl/pritunl-client.exe"));
            if (QFileInfo::exists(path)) {
                return path;
            }
        }
    }
    return QString();
#else
    return QStandardPaths::findExecutable(QStringLiteral("pritunl-client"));
#endif
}

bool PritunlTunnel::available()
{
    return !_cliPath().isEmpty();
}

QString PritunlTunnel::_key(const QString& id, const QString& name)
{
    return id.isEmpty() ? (QStringLiteral("name:") + name) : id;
}

void PritunlTunnel::_run(const QStringList& arguments, Done done)
{
    const QString program = _cliPath();
    if (program.isEmpty()) {
        done(false, QByteArray(), tr("Pritunl Client is not installed on this computer (no pritunl-client.exe)."));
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
    (void) connect(process, &QProcess::finished, this, [process, finish](int exitCode, QProcess::ExitStatus status) {
        finish((status == QProcess::NormalExit) && (exitCode == 0), QString());
    });
    (void) connect(process, &QProcess::errorOccurred, this, [process, finish](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            finish(false, tr("Pritunl Client could not be run: %1").arg(process->errorString()));
        }
    });
    (void) connect(timeout, &QTimer::timeout, this, [process, finish]() {
        process->kill();
        finish(false, tr("Pritunl Client did not answer."));
    });
    timeout->start(kToolTimeoutMs);
    process->start(program, arguments);
}

void PritunlTunnel::_setProfiles(const QByteArray& output)
{
    QVariantList profiles;
    const QJsonArray list = QJsonDocument::fromJson(output.trimmed()).array();
    for (const QJsonValue& value : list) {
        const QJsonObject profile = value.toObject();
        const QString id = profile.value(QStringLiteral("id")).toString();
        if (id.isEmpty()) {
            continue;
        }
        const bool connected = profile.value(QStringLiteral("connected")).toBool();
        profiles.append(QVariantMap{
            {QStringLiteral("id"), id},
            {QStringLiteral("name"), profile.value(QStringLiteral("name")).toString()},
            // Connecting or connected
            {QStringLiteral("active"),
             connected || (profile.value(QStringLiteral("run_state")).toString() == QLatin1String("Active"))},
            {QStringLiteral("connected"), connected},
            {QStringLiteral("clientAddress"), profile.value(QStringLiteral("client_address")).toString()},
        });
    }
    _profiles = profiles;
    _listError.clear();
    emit profilesChanged();
}

QVariantMap PritunlTunnel::_find(const QString& id, const QString& name) const
{
    for (const QVariant& profile : _profiles) {
        if (!id.isEmpty() && (profile.toMap().value(QStringLiteral("id")).toString() == id)) {
            return profile.toMap();
        }
    }
    for (const QVariant& profile : _profiles) {
        if (!name.isEmpty() && (profile.toMap().value(QStringLiteral("name")).toString() == name)) {
            return profile.toMap();
        }
    }
    return QVariantMap();
}

void PritunlTunnel::refresh()
{
    if (_listing) {
        return;
    }
    _listing = true;
    _run({QStringLiteral("list"), QStringLiteral("-j")},
         [this](bool ok, const QByteArray& output, const QString& error) {
             _listing = false;
             if (ok) {
                 _setProfiles(output);
             } else {
                 _listError = error;
                 emit profilesChanged();
             }
         });
}

void PritunlTunnel::report(const QString& linkName, const QString& message, bool quiet)
{
    qCWarning(PritunlTunnelLog) << linkName << message;
    // Under the "!", no window to close; a reconnection attempt only logs
    if (!quiet) {
        emit instance() -> problem(linkName, message);
    }
}

void PritunlTunnel::start(const QString& id, const QString& name, const QString& linkName, bool quiet)
{
    if (id.isEmpty() && name.isEmpty()) {
        return;
    }
    instance()->_start(_key(id, name), id, name, linkName, quiet);
}

void PritunlTunnel::_start(const QString& key, const QString& id, const QString& name, const QString& linkName,
                           bool quiet)
{
    Use& use = _uses[key];
    if (use.busy) {
        use.stopRequested = false;
        return;
    }
    if ((use.checkedMs > 0) && ((nowMs() - use.checkedMs) < kRecheckMs)) {
        return;
    }
    use.busy = true;
    use.stopRequested = false;

    // Listed first: an active profile is left as it is, and a profile added again is found by its name
    _run({QStringLiteral("list"), QStringLiteral("-j")},
         [this, key, id, name, linkName, quiet](bool ok, const QByteArray& output, const QString& error) {
             if (!_uses.contains(key)) {
                 return;
             }
             if (!ok) {
                 _uses[key].busy = false;
                 _uses[key].checkedMs = nowMs();
                 report(linkName, tr("Pritunl could not list its profiles: %1").arg(error), quiet);
                 return;
             }
             _setProfiles(output);
             const QVariantMap profile = _find(id, name);
             Use& use = _uses[key];
             use.checkedMs = nowMs();
             if (profile.isEmpty()) {
                 use.busy = false;
                 report(linkName,
                         tr("The Pritunl profile \"%1\" is not on this computer: add it in Pritunl Client.")
                             .arg(name.isEmpty() ? id : name),
                         quiet);
                 return;
             }
             use.resolvedId = profile.value(QStringLiteral("id")).toString();
             if (profile.value(QStringLiteral("active")).toBool()) {
                 use.busy = false;
                 if (use.stopRequested) {
                     _stopNow(key);
                 }
                 return;
             }

             qCInfo(PritunlTunnelLog) << "Connecting Pritunl profile"
                                      << profile.value(QStringLiteral("name")).toString() << "for link" << linkName;
             // In the profile's own mode (the one last used in the Pritunl window); a room's profile of a server with
             // WireGuard in that mode, as Pritunl Client would take OpenVPN for a profile never connected
             QStringList arguments{QStringLiteral("start"), use.resolvedId};
             const QString mode = _modes.value(profile.value(QStringLiteral("name")).toString());
             if (!mode.isEmpty()) {
                 arguments.append(QStringLiteral("--mode=") + mode);
             }
             _run(arguments,
                  [this, key, linkName, quiet, profile](bool started, const QByteArray&, const QString& startError) {
                      if (!_uses.contains(key)) {
                          return;
                      }
                      Use& use = _uses[key];
                      use.busy = false;
                      use.checkedMs = nowMs();
                      if (!started) {
                          report(linkName,
                                  tr("Pritunl could not connect the profile \"%1\": %2")
                                      .arg(profile.value(QStringLiteral("name")).toString(), startError),
                                  quiet);
                      } else {
                          use.ours = true;
                      }
                      if (use.stopRequested) {
                          _stopNow(key);
                      }
                      refresh();
                  });
         });
}

void PritunlTunnel::stop(const QString& id, const QString& name)
{
    if (id.isEmpty() && name.isEmpty()) {
        return;
    }
    PritunlTunnel* const tunnel = instance();
    const QString key = _key(id, name);
    if (!tunnel->_uses.contains(key)) {
        return;
    }
    if (tunnel->_uses[key].busy) {
        tunnel->_uses[key].stopRequested = true;
        return;
    }
    tunnel->_stopNow(key);
}

void PritunlTunnel::_stopNow(const QString& key)
{
    const Use use = _uses.take(key);
    if (!use.ours || use.resolvedId.isEmpty()) {
        return;
    }
    const QString program = _cliPath();
    if (program.isEmpty()) {
        return;
    }
    // Detached: it also has to finish when NX is closing
    QProcess process;
    hideConsole(process);
    process.setProgram(program);
    process.setArguments({QStringLiteral("stop"), use.resolvedId});
    if (process.startDetached()) {
        qCInfo(PritunlTunnelLog) << "Stopping Pritunl profile" << use.resolvedId;
    } else {
        qCWarning(PritunlTunnelLog) << "Could not stop Pritunl profile" << use.resolvedId << process.errorString();
    }
}

// ---- the room's operator profiles -----------------------------------------------------------------------------

QStringList PritunlTunnel::_addedIds()
{
    return QSettings().value(QLatin1String(kAddedKey)).toStringList();
}

void PritunlTunnel::_setAddedIds(const QStringList& ids)
{
    QSettings settings;
    if (ids.isEmpty()) {
        settings.remove(QLatin1String(kAddedKey));
    } else {
        settings.setValue(QLatin1String(kAddedKey), ids);
    }
}

QByteArray PritunlTunnel::readProfileFile(QString& path, QString& error)
{
    // A profile is a few kilobytes; the room server takes up to 128 KB
    constexpr qint64 kMaxBytes = 128 * 1024;
    const auto read = [](const QString& file) {
        QFile source(file);
        return ((source.size() <= kMaxBytes) && source.open(QIODevice::ReadOnly)) ? source.readAll() : QByteArray();
    };
    const QFileInfo info(path);
    const auto beside = [&info](const char* suffix) {
        return info.dir().filePath(info.completeBaseName() + QLatin1String(suffix));
    };

    QByteArray data = read(path);
    const QString suffix = info.suffix().toLower();
    if ((suffix == QLatin1String("ovpn")) && !data.isEmpty() && !data.contains("#{") && QFileInfo::exists(beside(".conf"))) {
        // The half with the keys says nothing about whose they are
        path = beside(".conf");
        data = read(path);
    } else if (suffix != QLatin1String("conf")) {
        if (data.isEmpty()) {
            error = tr("%1 could not be read as a Pritunl profile.").arg(info.fileName());
        }
        return data;
    }

    QJsonObject profile = QJsonDocument::fromJson(data).object();
    if (profile.isEmpty()) {
        error = tr("%1 could not be read as a Pritunl profile.").arg(info.fileName());
        return QByteArray();
    }
    const QString dataKey = QStringLiteral("ovpn_data");
    if (profile.value(dataKey).toString().isEmpty()) {
        profile[dataKey] = QString::fromUtf8(read(beside(".ovpn")));
    }
    if (!profile.value(dataKey).toString().contains(QLatin1String("<key>"))) {
        error = tr("%1 has no keys in it. In Pritunl Client turn on \"System Profile\" in the settings of the profile, then "
                   "add its file from C:\\ProgramData\\Pritunl\\Profiles.").arg(info.fileName());
        return QByteArray();
    }
    return QJsonDocument(profile).toJson(QJsonDocument::Compact);
}

void PritunlTunnel::adoptLeased(const QString& name, const QString& filename, const QByteArray& data,
                                const QString& mode, AdoptDone done)
{
    instance()->_adopt(name, filename, data, mode, std::move(done));
}

void PritunlTunnel::_adopt(const QString& name, const QString& filename, const QByteArray& data, const QString& mode,
                           AdoptDone done)
{
    if (!available()) {
        done(tr("Pritunl Client is not installed on this computer: install it to drive this vehicle."), QString(),
             QString());
        return;
    }
    // Another of the room's profiles from the last vehicle, not in use any more
    const QStringList names = _leased.keys();
    for (const QString& other : names) {
        if ((other != name) && (_leased.value(other).holds == 0)) {
            _removeLeased(other);
        }
    }
    if (_leased.contains(name)) {
        // Kept while it is looked up
        _leased[name].release = 0;
    }
    if (mode.isEmpty()) {
        (void) _modes.remove(name);
    } else {
        _modes.insert(name, mode);
    }

    // Listed first: the profile may be there already, kept from the last vehicle or one of the user's own
    _run({QStringLiteral("list"), QStringLiteral("-j")},
         [this, name, filename, data, done](bool ok, const QByteArray& output, const QString& error) {
        if (!ok) {
            done(tr("Pritunl could not list its profiles: %1").arg(error), QString(), QString());
            return;
        }
        _setProfiles(output);
        const QVariantMap existing = _find(QString(), name);
        if (!existing.isEmpty()) {
            const QString id = existing.value(QStringLiteral("id")).toString();
            _keepLeased(name, id, _leased.value(name).ours);
            done(QString(), id, name);
            return;
        }

        QStringList before;
        for (const QVariant& profile : std::as_const(_profiles)) {
            before.append(profile.toMap().value(QStringLiteral("id")).toString());
        }
        // The tool takes a file; it is deleted once Pritunl Client has its own copy
        const QString folder =
            QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("pritunl"));
        (void) QDir().mkpath(folder);
        // One file each: two folders' profiles can be added at the same time
        const QString path = QDir(folder).filePath(
            QStringLiteral("room-profile-") + QUuid::createUuid().toString(QUuid::WithoutBraces) +
            (filename.endsWith(QLatin1String(".tar"), Qt::CaseInsensitive) ? QStringLiteral(".tar") : QStringLiteral(".ovpn")));
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || (file.write(data) != data.size())) {
            done(tr("The room's Pritunl profile could not be written to %1.").arg(QDir::toNativeSeparators(folder)),
                 QString(), QString());
            return;
        }
        file.close();

        qCInfo(PritunlTunnelLog) << "Adding the room's Pritunl profile" << name;
        _run({QStringLiteral("add"), QDir::toNativeSeparators(path)},
             [this, name, path, before, done](bool added, const QByteArray&, const QString& addError) {
            (void) QFile::remove(path);
            if (!added) {
                done(tr("Pritunl Client did not take the room's profile \"%1\": %2").arg(name, addError), QString(),
                     QString());
                return;
            }
            _run({QStringLiteral("list"), QStringLiteral("-j")},
                 [this, name, before, done](bool listed, const QByteArray& output, const QString& listError) {
                if (!listed) {
                    done(tr("Pritunl could not list its profiles: %1").arg(listError), QString(), QString());
                    return;
                }
                _setProfiles(output);
                QVariantMap profile = _find(QString(), name);
                if (profile.isEmpty()) {
                    // Named otherwise in Pritunl Client: the one that was not there before
                    for (const QVariant& value : std::as_const(_profiles)) {
                        if (!before.contains(value.toMap().value(QStringLiteral("id")).toString())) {
                            profile = value.toMap();
                            break;
                        }
                    }
                }
                if (profile.isEmpty()) {
                    done(tr("Pritunl Client does not show the room's profile \"%1\" after adding it.").arg(name),
                         QString(), QString());
                    return;
                }
                const QString id = profile.value(QStringLiteral("id")).toString();
                const QString shownName = profile.value(QStringLiteral("name")).toString();
                if ((shownName != name) && _modes.contains(name)) {
                    _modes.insert(shownName, _modes.value(name));
                }
                // Pritunl Client updates a profile of the same user it has already, under any name: one of the user's
                // own is not NX's to remove
                QStringList ids = _addedIds();
                const bool ours = !before.contains(id) || ids.contains(id);
                _keepLeased(name, id, ours);
                if (ours && !ids.contains(id)) {
                    ids.append(id);
                    _setAddedIds(ids);
                }
                done(QString(), id, shownName);
            });
        });
    });
}

void PritunlTunnel::_keepLeased(const QString& name, const QString& id, bool ours)
{
    Leased& leased = _leased[name];
    leased.id = id;
    leased.ours = ours;
    leased.holds++;
    leased.release = 0;
}

void PritunlTunnel::releaseLeased(const QString& name)
{
    PritunlTunnel* const tunnel = instance();
    const auto found = tunnel->_leased.find(name);
    if (found == tunnel->_leased.end()) {
        return;
    }
    found->holds = qMax(0, found->holds - 1);
    if (found->holds > 0) {
        return;
    }
    const int release = ++tunnel->_releases;
    found->release = release;
    QTimer::singleShot(kLeasedRemoveDelayMs, tunnel, [tunnel, name, release]() {
        // Adopted again meanwhile: a later release removes it
        if (tunnel->_leased.value(name).release == release) {
            tunnel->_removeLeased(name);
        }
    });
}

void PritunlTunnel::_removeLeased(const QString& name)
{
    const Leased leased = _leased.take(name);
    (void) _modes.remove(name);
    if (leased.ours && !leased.id.isEmpty()) {
        _removeAdded(leased.id);
    }
}

void PritunlTunnel::_removeAdded(const QString& id)
{
    qCInfo(PritunlTunnelLog) << "Removing the room's Pritunl profile" << id;
    // Stopped first, then removed; the list says whether it went
    _run({QStringLiteral("stop"), id}, [this, id](bool, const QByteArray&, const QString&) {
        _run({QStringLiteral("remove"), id}, [this, id](bool removed, const QByteArray&, const QString& error) {
            if (!removed) {
                qCWarning(PritunlTunnelLog) << "Could not remove the room's Pritunl profile" << id << error;
            }
            _run({QStringLiteral("list"), QStringLiteral("-j")},
                 [this, id](bool listed, const QByteArray& output, const QString&) {
                if (!listed) {
                    return;
                }
                _setProfiles(output);
                if (_find(id, QString()).isEmpty()) {
                    QStringList ids = _addedIds();
                    (void) ids.removeAll(id);
                    _setAddedIds(ids);
                }
            });
        });
    });
}

void PritunlTunnel::removeLeftovers()
{
    PritunlTunnel* const tunnel = instance();
    const QStringList ids = _addedIds();
    if (ids.isEmpty() || !available()) {
        return;
    }
    QStringList kept;
    for (const Leased& leased : std::as_const(tunnel->_leased)) {
        kept.append(leased.id);
    }
    for (const QString& id : ids) {
        if (!kept.contains(id)) {
            tunnel->_removeAdded(id);
        }
    }
}
