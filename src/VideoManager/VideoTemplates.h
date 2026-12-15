#pragma once

#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QVariantMap>
#include <QtQmlIntegration/QtQmlIntegration>

class Fact;
class LinkConfiguration;

/// Video templates: named sets of the stream settings of the Video page (buffers, transport, catching up, picture
/// format), picked for each link (LinkConfiguration::videoTemplate). Connecting a link puts its template into the
/// video settings, and they stay after it closes, until a link with another template comes. What an operator
/// changes while connected lasts until the link closes, when the template is put back; only an admin edits
/// templates (on the Rover page, which operators of a room do not get).
///
/// Templates belong to a scope like links (see RoomScope). A room's links carry their template to the operators
/// and the other admins of the room. Settings that depend on the computer (decoder, recording) are not in them.
class VideoTemplates : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_MOC_INCLUDE("Fact.h")
    /// The templates of the current scope, in the order they were made
    Q_PROPERTY(QStringList names READ names NOTIFY changed)
    /// The video settings (VideoSettings fact names) a template holds, in the order of the Video page
    Q_PROPERTY(QStringList keys READ keys CONSTANT)

public:
    explicit VideoTemplates(QObject* parent = nullptr);
    ~VideoTemplates() override;

    QStringList names() const;
    static QStringList keys();

    /// The video setting of this computer for a key: its label, limits and choices describe a template's value
    Q_INVOKABLE Fact* fact(const QString& key) const;

    /// The links of the current scope that use a template
    Q_INVOKABLE QStringList linksUsing(const QString& name) const;

    /// The settings of a template of the current scope, by key
    Q_INVOKABLE QVariantMap settings(const QString& name) const;

    /// The video settings this computer uses now, by key: what a new template starts from
    Q_INVOKABLE QVariantMap currentVideoSettings() const;

    /// Stores a template of the current scope under @p name, replacing @p oldName (empty for a new one); links of
    /// the scope that use @p oldName follow the new name. @return an empty string, or a message for the user
    Q_INVOKABLE QString save(const QString& oldName, const QString& name, const QVariantMap& settings);

    /// Deletes a template of the current scope; the links that used it keep the video settings as they are
    Q_INVOKABLE void remove(const QString& name);

    /// Copies a template to another scope, for a link moving there; nothing when it has one of that name
    Q_INVOKABLE void copyToRoom(const QString& name, const QString& fromRoom, const QString& toRoom);

    /// A link's template ({ name, settings }), from its room or, by name, from another scope; empty for none
    static QVariantMap templateForLink(const QString& name, const QString& room);

    /// Takes a template a room vehicle came with ({ name, settings }) among the room's templates, replacing the
    /// one of that name. @return its name, empty for none
    static QString adoptRoomTemplate(const QVariantMap& roomTemplate, const QString& room);

    /// A link connected: its template goes into the video settings, once until the link closes, so what is
    /// changed meanwhile (and a reconnection after a drop) does not undo it
    static void linkConnected(const LinkConfiguration* config);

    /// A link closed for good: its template is put back, undoing what was changed while connected
    static void linkClosed(const LinkConfiguration* config);

signals:
    void changed();

private:
    static QVariantList& _templates();
    static int _indexOf(const QString& name, const QString& room);
    static QVariantMap _checked(const QVariantMap& settings, QString* error);
    static bool _save();
    static void _notify();
    /// The settings of the link's template, also of one from the room server; empty for none
    static QVariantMap _settingsFor(const LinkConfiguration* config);
    static int _apply(const QVariantMap& settings);
};
