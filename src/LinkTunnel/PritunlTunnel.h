#pragma once

#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QVariantList>
#include <QtQmlIntegration/QtQmlIntegration>
#include <functional>

class QJSEngine;
class QQmlEngine;

/// A Pritunl Client profile as the tunnel of a link. Pritunl's WireGuard mode makes a new key for every connection
/// and keeps it alive with requests of its own, so there is no fixed configuration to import; NX drives the Pritunl
/// Client installed on the computer through its command line tool (pritunl-client.exe, 1.4.4744 or later, which
/// also handles the profiles of the Pritunl window). The profile connects when a link using it connects, in the
/// profile's own mode, and stops when the last such link closes, unless it was connected before.
class PritunlTunnel : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    /// The command line tool of Pritunl Client is installed
    Q_PROPERTY(bool available READ available CONSTANT)
    /// The profiles on this computer as last listed: { id, name, active, connected, clientAddress }
    Q_PROPERTY(QVariantList profiles READ profiles NOTIFY profilesChanged)
    /// Why the last listing failed, empty when it worked
    Q_PROPERTY(QString listError READ listError NOTIFY profilesChanged)

public:
    static PritunlTunnel* instance();
    static PritunlTunnel* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static bool available();

    QVariantList profiles() const { return _profiles; }

    QString listError() const { return _listError; }

    /// Lists the profiles again (profilesChanged when done)
    Q_INVOKABLE void refresh();

    /// A link using the profile connects: connects it unless it is active. @p id is matched first, then @p name
    /// (a profile added again gets a new id). @p quiet: a failure goes to the log only (a reconnection attempt)
    static void start(const QString& id, const QString& name, const QString& linkName, bool quiet);
    /// The last link using the profile closed: stops it if NX connected it
    static void stop(const QString& id, const QString& name);

signals:
    void profilesChanged();
    /// A profile a link needs could not be connected (for the "!" of the drive screen)
    void problem(const QString& linkName, const QString& message);

private:
    explicit PritunlTunnel(QObject* parent = nullptr);

    using Done = std::function<void(bool ok, const QByteArray& output, const QString& error)>;

    /// One profile as links use it
    struct Use
    {
        QString resolvedId;          ///< The id of the matching profile on this computer
        bool busy = false;           ///< Listing or starting now
        bool ours = false;           ///< NX connected it, so NX stops it
        bool stopRequested = false;  ///< The link closed while busy
        qint64 checkedMs = 0;        ///< When it was last found active or started
    };

    static QString _cliPath();
    static QString _key(const QString& id, const QString& name);
    void _run(const QStringList& arguments, Done done);
    void _setProfiles(const QByteArray& output);
    QVariantMap _find(const QString& id, const QString& name) const;
    void _start(const QString& key, const QString& id, const QString& name, const QString& linkName, bool quiet);
    void _stopNow(const QString& key);
    static void _report(const QString& linkName, const QString& message, bool quiet);

    QVariantList _profiles;
    QString _listError;
    bool _listing = false;
    QHash<QString, Use> _uses;
};
