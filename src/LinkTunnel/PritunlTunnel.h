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
///
/// A room can also hand out profiles of its own (adoptLeased), to its operators with the vehicles and to its admins
/// for their links (see PritunlFolderTunnel): NX adds the one it got to Pritunl Client, connects it, and removes it
/// after it is given back.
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

    using AdoptDone = std::function<void(const QString& error, const QString& id, const QString& name)>;
    /// A profile the room handed out: added to Pritunl Client unless a profile of that name is there already (one of
    /// the user's own, then never removed by NX). @p mode "wg" connects it with WireGuard. @p done gets its id and
    /// name in Pritunl Client, or why it could not be added. Each one that worked needs its releaseLeased().
    static void adoptLeased(const QString& name, const QString& filename, const QByteArray& data, const QString& mode,
                            AdoptDone done);
    /// The profile was given back to the room (@p name as handed out): if NX added it, it is removed from Pritunl
    /// Client a little later, unless it is handed out here again
    static void releaseLeased(const QString& name);
    /// Reads a profile file picked by the user. Pritunl Client keeps a profile of the Windows user in two files side by
    /// side, <id>.conf with the settings and <id>.ovpn with the rest: either one gives the whole profile, as the .conf
    /// of a system profile has it. @p path is set to the file it is known by. Empty with an @p error when unusable.
    static QByteArray readProfileFile(QString& path, QString& error);
    /// Shows a link's trouble with Pritunl under the "!" of the drive screen; @p quiet: only in the log
    static void report(const QString& linkName, const QString& message, bool quiet);
    /// At start: profiles NX added and had not removed (the program was closed meanwhile) are removed
    static void removeLeftovers();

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

    /// A profile of the room in Pritunl Client
    struct Leased
    {
        QString id;
        bool ours = false;  ///< NX added it, so NX removes it
        int holds = 0;      ///< Adopted and not released yet
        int release = 0;    ///< The release that removes it, unless adopted again meanwhile
    };

    void _adopt(const QString& name, const QString& filename, const QByteArray& data, const QString& mode,
                AdoptDone done);
    void _keepLeased(const QString& name, const QString& id, bool ours);
    void _removeLeased(const QString& name);
    void _removeAdded(const QString& id);
    static QStringList _addedIds();
    static void _setAddedIds(const QStringList& ids);

    QVariantList _profiles;
    QString _listError;
    bool _listing = false;
    QHash<QString, Use> _uses;
    /// Connect mode of a profile, by name: the room's profiles of a server with WireGuard
    QHash<QString, QString> _modes;
    QHash<QString, Leased> _leased;  ///< By the name the room gave
    int _releases = 0;
};
