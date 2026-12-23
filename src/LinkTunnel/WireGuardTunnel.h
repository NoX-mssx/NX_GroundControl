#pragma once

#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QVariantList>
#include <QtCore/QVariantMap>
#include <QtQmlIntegration/QtQmlIntegration>

/// Runs a link's WireGuard tunnel through WireGuard for Windows.
///
/// A tunnel is registered once, with administrator rights (one UAC prompt), as the Windows service
/// "WireGuardTunnel$<name>": manual start, and startable/stoppable by the interactive user. From then on
/// connecting and disconnecting a link only starts and stops that service, which needs no elevation.
/// The configuration (with its private key) is copied to a directory only SYSTEM and administrators can
/// read; this application never stores the key itself.
class WireGuardTunnel : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    /// false when WireGuard for Windows is not installed (or on other platforms)
    Q_PROPERTY(bool         available       READ available      CONSTANT)
    /// Names of the saved tunnel profiles
    Q_PROPERTY(QStringList  profileNames    READ profileNames   NOTIFY profilesChanged)

public:
    explicit WireGuardTunnel(QObject *parent = nullptr);
    ~WireGuardTunnel() override;

    enum class State {
        NotInstalled,
        Stopped,
        Running,
    };
    Q_ENUM(State)

    static bool available();

    // Tunnel profiles: a named set of tunnel settings, each registered with Windows as its own tunnel.
    // A link refers to a profile by name. Profiles are stored in WireGuardTunnels.json in the app data
    // directory, with the keys encrypted (see SecretProtector). Each belongs to a room scope ("room", see
    // RoomScope): the list, the editor and the names are per scope; profileNames, profile, saveProfile,
    // deleteProfile and moveProfile work on the current one.

    QStringList profileNames() const;

    /// @return the settings of a profile plus its "name", or an empty map
    Q_INVOKABLE QVariantMap profile(const QString &name) const;

    /// Copies a profile into another room scope unless one of that name is there already (a link moved to that
    /// room keeps its tunnel; both use the same Windows tunnel). @return an empty string or a message for the user
    Q_INVOKABLE QString copyProfileToRoom(const QString &name, const QString &fromRoom, const QString &toRoom);

    /// Adds a profile, or replaces the one called originalName, and registers its tunnel with Windows
    /// (prompts for elevation). A renamed profile stays one profile, and the links that use it follow the new name.
    /// @return an empty string on success, otherwise a message for the user
    Q_INVOKABLE QString saveProfile(const QString &originalName, const QVariantMap &profile);

    /// Unregisters a profile's tunnel (prompts for elevation) and deletes the profile.
    /// @return an empty string on success, otherwise a message for the user
    Q_INVOKABLE QString deleteProfile(const QString &name);

    /// Moves a profile in the list; the order is stored with the profiles.
    Q_INVOKABLE void moveProfile(int from, int to);

    /// @return the Windows tunnel name of the profile a link in room uses, empty if there is no such profile
    static QString tunnelForProfile(const QString &profileName, const QString &room);
    /// The stored profile a link in room uses, with its keys, for packing it into a room vehicle; empty when unknown
    static QVariantMap profileSettings(const QString &name, const QString &room);

    // Tunnels shared among the admins of a room (see RoomManager): the room server carries a vehicle's tunnels,
    // keys included, to the other admins' computers, which keep them as profiles of the room like their own.
    // Such a profile remembers the vehicle it came for and is registered with Windows on its first connection.

    /// A profile as shared with the other admins of its room: { name, settings }. Empty when there is no such
    /// profile or its private key cannot be read here (saved on another computer).
    static QVariantMap sharedProfile(const QString &name, const QString &room);

    /// Takes a tunnel another admin of room shared for the vehicle boardId into the room's profiles: its driving
    /// tunnel, or with @p admin its admin tunnel. The profile @p currentName the vehicle's link uses for it now,
    /// or the one taken before for that vehicle in that role, is updated; otherwise one is added.
    /// @return the name of the profile, empty if the shared tunnel is not usable
    static QString adoptSharedProfile(const QString &room, const QString &boardId, bool admin, const QString &currentName,
                                      const QVariantMap &shared);

    /// @return whether room has a profile of that name (a link's tunnel found only in another room is missing)
    static bool hasProfile(const QString &name, const QString &room);

    /// @return whether the profile was taken from the room for the vehicle boardId
    static bool isSharedFor(const QString &name, const QString &room, const QString &boardId);

    /// Deletes the profiles taken from the room for a vehicle whose copy went. Their Windows tunnels stay registered.
    static void removeSharedProfiles(const QString &room, const QString &boardId);

    /// Registers the profile's tunnel with Windows when it is not, or when it was taken from the room or changed
    /// there since (prompts for elevation). With @p mayAsk false, only says that it is not registered yet.
    /// @return an empty string or a message for the user
    static QString ensureRegistered(const QString &profileName, const QString &room, bool mayAsk);

    /// Tunnel name derived from a link name: WireGuard only allows a limited character set and length.
    Q_INVOKABLE static QString tunnelNameForLink(const QString &linkName);

    /// Registers (or replaces) a tunnel from a .conf file. Prompts for elevation.
    /// @return an empty string on success, otherwise a message for the user
    Q_INVOKABLE static QString install(const QString &tunnelName, const QString &confFilePath);

    /// Tunnel settings as edited in the link dialog:
    ///     { privateKey, address, dns, mtu, peerPublicKey, presharedKey, endpoint, allowedIps, keepalive }
    /// All values are strings, in the same form as in a WireGuard .conf file.

    /// Registers (or replaces) a tunnel from settings. Prompts for elevation.
    /// @return an empty string on success, otherwise a message for the user
    Q_INVOKABLE static QString installFromSettings(const QString &tunnelName, const QVariantMap &settings);

    /// Reads the settings out of a WireGuard .conf file (first [Peer] only).
    /// @return the settings, or an empty map if the file has no [Interface] private key
    Q_INVOKABLE static QVariantMap settingsFromConfFile(const QString &confFilePath);

    /// The text editor of a tunnel, as in WireGuard for Windows: the settings as .conf text
    Q_INVOKABLE static QString confText(const QVariantMap &settings);
    /// Reads .conf text as typed or pasted:
    ///     { settings: {...as above}, missing: [keys it lacks, as in a .conf], ignored: [lines not kept] }
    /// Kept are the keys in the settings above, of [Interface] and the first [Peer]; the rest is listed in ignored.
    Q_INVOKABLE static QVariantMap parseConfText(const QString &text);
    /// The text of a .conf file for the editor, empty when it cannot be read or is not a small text file
    Q_INVOKABLE static QString readConfFile(const QString &confFilePath);

    /// @return a new private key, empty if WireGuard's wg tool could not be run
    Q_INVOKABLE static QString generatePrivateKey();
    /// @return the public key matching a private key, empty if it is not a valid key
    Q_INVOKABLE static QString publicKey(const QString &privateKey);

    /// Unregisters a tunnel and deletes its stored configuration. Prompts for elevation.
    /// @return an empty string on success, otherwise a message for the user
    Q_INVOKABLE static QString remove(const QString &tunnelName);

    Q_INVOKABLE static State state(const QString &tunnelName);

    /// Starts the tunnel and waits until it is running.
    /// @return an empty string on success, otherwise a message for the user
    static QString start(const QString &tunnelName);
    static void stop(const QString &tunnelName);

    /// Stops the tunnels this application registered that run in Windows while no connected link and no admin
    /// watch uses them: left by a crash or by a link that hung. A switched-on link starts its own again when it
    /// reconnects. Tunnels of other applications (WireGuard's own) are not touched: ours are the ones whose
    /// configuration lies in ProgramData\NX-Rover\tunnels and that the interactive user may stop.
    /// @return how many were stopped
    Q_INVOKABLE static int closeStuckTunnels();

signals:
    void profilesChanged();

private:
    static QVariantList &_profiles();
    static int _profileIndex(const QString &name, const QString &room);
    /// The profile of that name in the link's room, else any of that name
    static int _profileIndexForLink(const QString &name, const QString &room);
    /// Another profile than the one at exceptIndex is registered as this Windows tunnel
    static bool _tunnelUsedElsewhere(const QString &tunnel, int exceptIndex);
    static bool _saveProfiles();
    /// A profile of @p scope renamed: the links that use it by the old name, to drive or as admin, take the new one
    static void _renameInLinks(const QString &from, const QString &to, const QString &scope);
    /// Tells every instance (the QML singleton) that profiles changed outside of it
    static void _notifyProfilesChanged();
    static QList<WireGuardTunnel *> &_instances();

    QString _scope;     ///< Room scope the list was last given for
};
