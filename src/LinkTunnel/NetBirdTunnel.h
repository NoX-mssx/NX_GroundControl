#pragma once

#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QTimer>
#include <QtCore/QVariantList>
#include <QtCore/QVariantMap>
#include <QtQmlIntegration/QtQmlIntegration>
#include <functional>

class QJSEngine;
class QQmlEngine;

/// A NetBird network as the tunnel of a link. NX drives the NetBird client installed on the computer (netbird.exe
/// and its service) through its command line tool. Each network gets a NetBird profile of its own here, "nx-<network>".
/// A computer joins the network the first time a link through it connects: with the network's setup key (a reusable
/// one registers every computer as a peer of its own, so all operators can be on the network at once), or without a
/// key by signing in to a NetBird account in the browser. It is named "NX-<name in the room>" there.
///
/// The client is on one network at a time. The profile connects when a link using the network connects and, when the
/// last such link closes, the profile in use before comes back (connected, if it was). A network already connected is
/// left alone, and while links use one network a link through another is refused.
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
    /// The network being tried from its settings page (check), empty when none: { network, busy, connected, error,
    /// address and name of this computer in it, devices: [{ name, address, connected }] }
    Q_PROPERTY(QVariantMap checked READ checked NOTIFY checkedChanged)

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

    QVariantMap checked() const { return _checked; }
    /// Connects a network to see that its server and key work and what is in it, until endCheck()
    Q_INVOKABLE void check(const QString& name);
    /// Disconnects it again, unless a link uses it by now
    Q_INVOKABLE void endCheck();

    /// A link through the network connects: its profile is connected unless it is already. @p managementUrl empty:
    /// NetBird's cloud. @p setupKey registers this computer the first time (ignored by NetBird once registered);
    /// empty: the browser opens to sign in then.
    /// @p quiet: a failure goes to the log only (a reconnection attempt)
    static void start(const QString& network, const QString& managementUrl, const QString& setupKey,
                      const QString& linkName, bool quiet);
    /// The last link through the network closed: disconnected if NX connected it
    static void stop(const QString& network);

signals:
    void networksChanged();
    void checkedChanged();
    /// A network a link needs could not be connected (for the "!" of the drive screen)
    void problem(const QString& linkName, const QString& message);

private:
    explicit NetBirdTunnel(QObject* parent = nullptr);

    using Done = std::function<void(bool ok, const QByteArray& output, const QString& error)>;
    using Progress = std::function<void(const QByteArray& output)>;

    /// The network links or the check want connected
    struct Want
    {
        QString network;
        QString managementUrl;
        QString setupKey;
        QString linkName;
        bool quiet = false;
    };

    /// Null when the client is not installed (@p done was called then)
    QProcess* _run(const QStringList& arguments, Done done, int timeoutMs = 0, Progress progress = nullptr);
    void _start(const Want& want);
    void _stop(const QString& network);
    /// Neither links nor the settings page want a network any more
    void _letGo();
    /// Brings the client to what is wanted, one step at a time: the steps never run into each other
    void _reconcile();
    void _connect(const Want& want);
    void _up(const Want& want, bool profileAdded);
    void _connected(const Want& want, bool ours);
    /// @p lasting: trying again would not help
    void _failed(const Want& want, const QString& error, bool lasting);
    void _stepDone();
    /// The profile in use before NX's, connected if it was. @p down: NX's is connected
    void _restorePrevious(bool down);
    void _setChecked(const QVariantMap& checked);
    void _readChecked();
    static QString _networkInUse(const QString& network, const QString& other);
    static QString _computerName();
    /// The client's error in plain words, where it is a known one
    static QString _explained(const QString& error, bool withKey, bool& lasting);
    static QString _cliPath();

    /// The networks added on this computer: { name, managementUrl, setupKey }
    static QVariantList _stored();
    static void _store(const QVariantList& networks);
    /// Puts @p network ({ name, managementUrl, setupKey }, empty for none) into the links through @p name
    static void _updateLinks(const QString& name, const QVariantMap& network);

    Want _want;                     ///< Empty network: none
    bool _linkWants = false;        ///< Links use it
    bool _checkWants = false;       ///< The settings page tries it
    bool _busy = false;             ///< A step is running
    bool _switched = false;         ///< The step running has taken the client off the profile in use before
    QPointer<QProcess> _signIn;     ///< Waiting for a sign-in in the browser, unless null
    QString _connectedNetwork;      ///< Found or made connected last
    QString _failedNetwork;         ///< Did not connect last
    qint64 _askedMs = 0;            ///< When either was found out (reconnection attempts do not ask again right away)
    bool _ours = false;             ///< NX connected it, so NX disconnects it
    QString _previousProfile;       ///< The profile in use before NX's
    bool _previousConnected = false;
    QVariantMap _checked;
    QTimer _checkTimer;
    QTimer _retryTimer;
};
