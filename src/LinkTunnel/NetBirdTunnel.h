#pragma once

#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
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
class NetBirdTunnel : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    /// The command line tool of the NetBird client is installed
    Q_PROPERTY(bool available READ available CONSTANT)

public:
    static NetBirdTunnel* instance();
    static NetBirdTunnel* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static bool available();
    /// The NetBird profile of a network on this computer
    Q_INVOKABLE static QString profileName(const QString& network);

    /// A link through the network connects: its profile is connected unless it is already. @p managementUrl empty:
    /// NetBird's cloud. @p setupKey registers this computer the first time (ignored by NetBird once registered).
    /// @p quiet: a failure goes to the log only (a reconnection attempt)
    static void start(const QString& network, const QString& managementUrl, const QString& setupKey,
                      const QString& linkName, bool quiet);
    /// The last link through the network closed: disconnected if NX connected it
    static void stop(const QString& network);

signals:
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
