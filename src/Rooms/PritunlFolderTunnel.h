#pragma once

#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QTimer>

class LinkConfiguration;
class QJsonObject;

/// The Pritunl profile of a link that names a folder of its room instead of a profile. The room keeps the folder's
/// profiles and hands out a free one. A vehicle taken through the room server brings it with the lease (see
/// RoomManager::connectBoard); this class does it for the links an admin connects himself: it takes a profile when the
/// first such link of a folder connects, connects it through PritunlTunnel, keeps it with heartbeats, and gives it
/// back when the last of them closes. While no profile is free it goes on asking.
class PritunlFolderTunnel : public QObject
{
    Q_OBJECT

public:
    static PritunlFolderTunnel *instance();

    /// The link names a folder and connects without taking its vehicle on the room server
    static bool usedBy(const LinkConfiguration *config);
    /// Both links go through the same folder, and so through one profile
    static bool shared(const LinkConfiguration *one, const LinkConfiguration *other);

    /// The link connects. @p quiet: a failure goes to the log only (a reconnection attempt)
    static void start(const LinkConfiguration *config, bool quiet);
    /// The last link through the folder closed
    static void stop(const LinkConfiguration *config);
    /// The program is closing: everything held goes back to the rooms
    static void stopAll();

private:
    explicit PritunlFolderTunnel(QObject *parent = nullptr);

    /// One folder as links use it
    struct Use
    {
        QString room;
        QString folder;
        QString folderName;
        QString linkName;
        bool wanted = false;    ///< A link through the folder is on
        bool taking = false;    ///< Asking the room, or adding the profile to Pritunl Client
        qint64 triedMs = 0;     ///< When the room was last asked
        QString profileId;      ///< The profile held in the room, empty for none
        QString leasedName;     ///< Its name there, while it is in Pritunl Client
        QString localId;        ///< Its id and name in Pritunl Client
        QString localName;
    };

    static QString _key(const LinkConfiguration *config);
    /// A link through the folder is still switched on
    static bool _linkOn(const QString &key);
    void _start(const QString &key, const LinkConfiguration *config, bool quiet);
    void _take(const QString &key, bool quiet);
    void _taken(const QString &key, const QJsonObject &profile, bool quiet);
    void _connect(const QString &key, bool quiet);
    void _drop(const QString &key);
    /// Off in Pritunl Client; the room is told apart
    static void _disconnect(Use &use);
    void _heartbeat();

    QHash<QString, Use> _uses;
    QTimer _timer;
};
