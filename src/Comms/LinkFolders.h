#pragma once

#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtQmlIntegration/QtQmlIntegration>

/// Folders that group the links on the Rover page, the WireGuard page of its VPN tab and the connect menu.
///
/// A link names its folder itself (LinkConfiguration::folder), so the folder travels with the link, also to the
/// other admins of a room. What is kept here is per scope (see RoomScope): the order of the folders, folders that
/// no link is in yet, and which folders are folded on the Rover page (also "pritunl:<id>", those of Pritunl
/// profiles). Folders named by links but unknown here (made by another admin of the room) come after the known ones.
class LinkFolders : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    /// The known folders of the current scope, in order
    Q_PROPERTY(QStringList names READ names NOTIFY changed)
    /// Folders of the current scope folded on the Rover page
    Q_PROPERTY(QStringList collapsed READ collapsed NOTIFY changed)

public:
    explicit LinkFolders(QObject* parent = nullptr);

    QStringList names() const;
    QStringList collapsed() const;

    /// The folders to show: @p known in their order, then the ones only @p used names, in the order they come
    /// there. Empty names and repeats are dropped.
    static QStringList arrangeNames(const QStringList& known, const QStringList& used);

    /// @return arrangeNames(names, used)
    Q_INVOKABLE QStringList arrange(const QStringList& used) const;

    /// Adds an empty folder at the end. @return an empty string, or a message for the user
    Q_INVOKABLE QString add(const QString& name);

    /// Renames a folder and moves its links into the new name. @return an empty string, or a message for the user
    Q_INVOKABLE QString rename(const QString& from, const QString& to);

    /// Deletes a folder; its links stay, without a folder
    Q_INVOKABLE void remove(const QString& name);

    /// Stores the order of the folders, as arranged on the page
    Q_INVOKABLE void setOrder(const QStringList& order);

    Q_INVOKABLE void setCollapsed(const QString& name, bool collapsed);

    /// Shows or hides all the folder's links in the connect menu; an empty @p name is the links without a folder
    Q_INVOKABLE void setShownInMenu(const QString& name, bool show);

signals:
    void changed();

private:
    QStringList _list(const char* key) const;
    void _setList(const char* key, const QStringList& list);
    /// The folders the saved links of the current scope are in
    static QStringList _usedNames();
    /// @return a message for the user when name cannot become a folder (other than @p except), otherwise empty
    QString _refusal(const QString& name, const QString& except) const;
};
