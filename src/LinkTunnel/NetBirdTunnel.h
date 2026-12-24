#pragma once

#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QVariantList>
#include <QtCore/QVariantMap>
#include <QtQmlIntegration/QtQmlIntegration>
#include <functional>

class QJSEngine;
class QQmlEngine;

/// A NetBird network as the tunnel of a link. NX drives the NetBird client installed on the computer (netbird.exe
/// and its service) through its command line tool. Each network gets a NetBird profile of its own here, "nx-<network>",
/// registered with the network's setup key the first time a link through it connects: a reusable key registers every
/// computer as a peer of its own, so all operators can be on the network at once. The profile connects when a link
/// using the network connects and, when the last such link closes, is disconnected again and the profile in use
/// before is selected (and connected, if it was). A network already connected is left alone.
///
/// The networks are kept here by name with their server and setup key; a link chooses one and carries a copy, so that
/// a room can publish it with the vehicle.
class NetBirdTunnel : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    /// The command line tool of the NetBird client is installed
    Q_PROPERTY(bool available READ available CONSTANT)
    /// The networks added on this computer, then the ones only its links name: { name, managementUrl, hasKey, links
    /// (names of the links through it) }
    Q_PROPERTY(QVariantList networks READ networks NOTIFY networksChanged)

public:
    static NetBirdTunnel* instance();
    static NetBirdTunnel* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static bool available();
    /// The NetBird profile of a network on this computer
    Q_INVOKABLE static QString profileName(const QString& network);

    QVariantList networks() const;
    /// { name, managementUrl, setupKey } of a network, empty when unknown
    Q_INVOKABLE QVariantMap network(const QString& name) const;
    /// Adds a network (@p originalName empty) or changes one, in the links through it too. Returns why not, or empty.
    Q_INVOKABLE QString saveNetwork(const QString& originalName, const QString& name, const QString& managementUrl,
                                    const QString& setupKey);
    /// The links through it lose it
    Q_INVOKABLE void deleteNetwork(const QString& name);
    /// The links may have changed since the networks were listed
    Q_INVOKABLE void refreshNetworks() { emit networksChanged(); }

    /// A link through the network connects: its profile is connected unless it is already. @p managementUrl empty:
    /// NetBird's cloud. @p setupKey registers this computer the first time (ignored by NetBird once registered).
    /// @p quiet: a failure goes to the log only (a reconnection attempt)
    static void start(const QString& network, const QString& managementUrl, const QString& setupKey,
                      const QString& linkName, bool quiet);
    /// The last link through the network closed: disconnected if NX connected it
    static void stop(const QString& network);

signals:
    void networksChanged();
    /// A network a link needs could not be connected (for the "!" of the drive screen)
    void problem(const QString& linkName, const QString& message);

private:
    explicit NetBirdTunnel(QObject* parent = nullptr);

    using Done = std::function<void(bool ok, const QByteArray& output, const QString& error)>;
    void _run(const QStringList& arguments, Done done);
    void _start(const QString& network, const QString& managementUrl, const QString& setupKey, const QString& linkName,
                bool quiet);
    void _stop(const QString& network);
    struct Use;
    void _restorePrevious(const Use& use);
    static QString _cliPath();

    /// The networks added on this computer: { name, managementUrl, setupKey }
    static QVariantList _stored();
    static void _store(const QVariantList& networks);
    /// Puts @p network ({ name, managementUrl, setupKey }, empty for none) into the links through @p name
    static void _updateLinks(const QString& name, const QVariantMap& network);

    struct Use
    {
        bool ours = false;          ///< NX connected it, so NX disconnects it
        bool busy = false;          ///< Being connected now
        bool stopWanted = false;    ///< The link closed while it was being connected
        bool failed = false;        ///< The last attempt failed (not tried again right away either)
        qint64 checkedMs = 0;       ///< Asked last (reconnection attempts do not ask again right away)
        QString previousProfile;    ///< The profile in use before, selected again afterwards
        bool previousConnected = false;
    };
    QHash<QString, Use> _uses;      ///< By network
};
