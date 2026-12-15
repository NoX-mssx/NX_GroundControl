#include "VideoTemplates.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QSaveFile>
#include <QtCore/QStandardPaths>

#include "Fact.h"
#include "FactMetaData.h"
#include "LinkConfiguration.h"
#include "LinkManager.h"
#include "QGCLoggingCategory.h"
#include "RoomManager.h"
#include "RoomScope.h"
#include "RoomVideoSettings.h"

QGC_LOGGING_CATEGORY(VideoTemplatesLog, "Video.VideoTemplates")

namespace {

constexpr const char* kFileName = "VideoTemplates.json";
constexpr const char* kTemplatesKey = "templates";
constexpr const char* kNameKey = "name";
constexpr const char* kSettingsKey = "settings";
/// A link's template that came from the room server with the vehicle (operators): "room:" + vehicle id
constexpr const char* kRoomRefPrefix = "room:";

QList<VideoTemplates*>& instances()
{
    static QList<VideoTemplates*> list;
    return list;
}

QString filePath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
        .filePath(QString::fromLatin1(kFileName));
}

/// The link whose template is in the video settings for its connection: name and scope, empty when none is
QString& sessionLink()
{
    static QString link;
    return link;
}

QString linkIdentity(const LinkConfiguration* config)
{
    return config->room() + QLatin1Char('\n') + config->name();
}

}  // namespace

VideoTemplates::VideoTemplates(QObject* parent) : QObject(parent)
{
    instances().append(this);
    RoomScope::notifyChanges(this, [this]() { emit changed(); });
}

VideoTemplates::~VideoTemplates()
{
    (void) instances().removeAll(this);
}

QStringList VideoTemplates::keys()
{
    // The stream handling of the Video page; decoder and recording depend on the computer and stay its own
    static const QStringList list = {
        QStringLiteral("lowLatencyMode"), QStringLiteral("rtpJitterLatencyMs"),
        QStringLiteral("srtLatencyMs"),   QStringLiteral("webrtcLatencyMs"),
        QStringLiteral("rtspUseUdp"),     QStringLiteral("showFramesImmediately"),
        QStringLiteral("smoothingMs"),    QStringLiteral("catchUpMs"),
        QStringLiteral("dropLateVideo"),  QStringLiteral("showDamagedFrames"),
        QStringLiteral("rtspTimeout"),    QStringLiteral("rtspAutoReconnect"),
        QStringLiteral("pictureFormat"),
    };
    return list;
}

QVariantList& VideoTemplates::_templates()
{
    static QVariantList list;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        QFile file(filePath());
        if (file.exists() && file.open(QIODevice::ReadOnly)) {
            list = QJsonDocument::fromJson(file.readAll())
                       .object()
                       .value(QLatin1String(kTemplatesKey))
                       .toArray()
                       .toVariantList();
        }
    }
    return list;
}

int VideoTemplates::_indexOf(const QString& name, const QString& room)
{
    const QVariantList& list = _templates();
    for (int i = 0; i < list.count(); i++) {
        const QVariantMap entry = list.at(i).toMap();
        if ((entry.value(QLatin1String(kNameKey)).toString() == name) &&
            (entry.value(QLatin1String(RoomScope::kRoomKey)).toString() == room)) {
            return i;
        }
    }
    return -1;
}

bool VideoTemplates::_save()
{
    const QString path = filePath();
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        qCWarning(VideoTemplatesLog) << "Unable to open" << path << file.errorString();
        return false;
    }
    QJsonObject root;
    root[QLatin1String(kTemplatesKey)] = QJsonArray::fromVariantList(_templates());
    (void) file.write(QJsonDocument(root).toJson());
    if (!file.commit()) {
        qCWarning(VideoTemplatesLog) << "Unable to write" << path << file.errorString();
        return false;
    }
    return true;
}

void VideoTemplates::_notify()
{
    for (VideoTemplates* const instance : std::as_const(instances())) {
        emit instance->changed();
    }
}

QVariantMap VideoTemplates::_checked(const QVariantMap& settings, QString* error)
{
    QVariantMap checked;
    for (const QString& key : keys()) {
        if (!settings.contains(key)) {
            continue;
        }
        Fact* const setting = RoomVideoSettings::fact(key);
        if (!setting) {
            continue;
        }
        QVariant typed;
        QString problem;
        if (!setting->metaData()->convertAndValidateRaw(settings.value(key), false /* convertOnly */, typed, problem)) {
            if (error) {
                *error = QStringLiteral("%1: %2").arg(
                    setting->label().isEmpty() ? setting->shortDescription() : setting->label(), problem);
            }
            return QVariantMap();
        }
        // Stored as JSON numbers and booleans
        checked.insert(key, QJsonValue::fromVariant(typed).toVariant());
    }
    return checked;
}

QStringList VideoTemplates::names() const
{
    QStringList result;
    const QString scope = RoomScope::current();
    for (const QVariant& entry : std::as_const(_templates())) {
        const QVariantMap map = entry.toMap();
        if (map.value(QLatin1String(RoomScope::kRoomKey)).toString() == scope) {
            result.append(map.value(QLatin1String(kNameKey)).toString());
        }
    }
    return result;
}

Fact* VideoTemplates::fact(const QString& key) const
{
    return keys().contains(key) ? RoomVideoSettings::fact(key) : nullptr;
}

QStringList VideoTemplates::linksUsing(const QString& name) const
{
    QStringList links;
    const QString scope = RoomScope::current();
    for (const SharedLinkConfigurationPtr& config : LinkManager::instance()->linkConfigurationList()) {
        if (config && !config->isDynamic() && (config->room() == scope) && (config->videoTemplate() == name)) {
            links.append(config->name());
        }
    }
    return links;
}

QVariantMap VideoTemplates::settings(const QString& name) const
{
    const int index = _indexOf(name, RoomScope::current());
    return (index >= 0) ? _templates().at(index).toMap().value(QLatin1String(kSettingsKey)).toMap() : QVariantMap();
}

QVariantMap VideoTemplates::currentVideoSettings() const
{
    QVariantMap values;
    for (const QString& key : keys()) {
        if (Fact* const setting = RoomVideoSettings::fact(key)) {
            values.insert(key, setting->rawValue());
        }
    }
    return values;
}

QString VideoTemplates::save(const QString& oldName, const QString& name, const QVariantMap& settings)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        return tr("Enter a template name.");
    }
    const QString scope = RoomScope::current();
    const int existing = _indexOf(trimmed, scope);
    const int index = oldName.isEmpty() ? -1 : _indexOf(oldName, scope);
    if ((existing >= 0) && (existing != index)) {
        return tr("A template named \"%1\" already exists.").arg(trimmed);
    }
    QString error;
    const QVariantMap checked = _checked(settings, &error);
    if (!error.isEmpty()) {
        return error;
    }

    QVariantMap entry;
    entry[QLatin1String(kNameKey)] = trimmed;
    entry[QLatin1String(RoomScope::kRoomKey)] = scope;
    entry[QLatin1String(kSettingsKey)] = checked;
    QVariantList& list = _templates();
    const QVariantList previous = list;
    if (index >= 0) {
        list[index] = entry;
    } else {
        list.append(entry);
    }
    if (!_save()) {
        list = previous;
        return tr("Could not write the video templates file.");
    }

    // The links of the scope that use it follow a new name
    if ((index >= 0) && (oldName != trimmed)) {
        bool renamed = false;
        for (const SharedLinkConfigurationPtr& config : LinkManager::instance()->linkConfigurationList()) {
            if (config && (config->room() == scope) && (config->videoTemplate() == oldName)) {
                config->setVideoTemplate(trimmed);
                renamed = true;
            }
        }
        if (renamed) {
            LinkManager::instance()->saveLinkConfigurationList();
        }
    }
    _notify();
    return QString();
}

void VideoTemplates::remove(const QString& name)
{
    const QString scope = RoomScope::current();
    const int index = _indexOf(name, scope);
    if (index < 0) {
        return;
    }
    (void) _templates().removeAt(index);
    (void) _save();

    bool cleared = false;
    for (const SharedLinkConfigurationPtr& config : LinkManager::instance()->linkConfigurationList()) {
        if (config && (config->room() == scope) && (config->videoTemplate() == name)) {
            config->setVideoTemplate(QString());
            cleared = true;
        }
    }
    if (cleared) {
        LinkManager::instance()->saveLinkConfigurationList();
    }
    _notify();
}

void VideoTemplates::copyToRoom(const QString& name, const QString& fromRoom, const QString& toRoom)
{
    if ((fromRoom == toRoom) || (_indexOf(name, toRoom) >= 0)) {
        return;
    }
    const int index = _indexOf(name, fromRoom);
    if (index < 0) {
        return;
    }
    QVariantMap copy = _templates().at(index).toMap();
    copy[QLatin1String(RoomScope::kRoomKey)] = toRoom;
    _templates().append(copy);
    (void) _save();
    _notify();
}

QVariantMap VideoTemplates::templateForLink(const QString& name, const QString& room)
{
    if (name.isEmpty()) {
        return QVariantMap();
    }
    int index = _indexOf(name, room);
    // A link moved by a version without templates in rooms keeps finding its template by name
    for (int i = 0; (i < _templates().count()) && (index < 0); i++) {
        if (_templates().at(i).toMap().value(QLatin1String(kNameKey)).toString() == name) {
            index = i;
        }
    }
    if (index < 0) {
        return QVariantMap();
    }
    const QVariantMap entry = _templates().at(index).toMap();
    return {{QStringLiteral("name"), name}, {QStringLiteral("settings"), entry.value(QLatin1String(kSettingsKey))}};
}

QString VideoTemplates::adoptRoomTemplate(const QVariantMap& roomTemplate, const QString& room)
{
    const QString name = roomTemplate.value(QStringLiteral("name")).toString().trimmed();
    if (name.isEmpty()) {
        return QString();
    }
    const QVariantMap checked = _checked(roomTemplate.value(QStringLiteral("settings")).toMap(), nullptr);
    QVariantMap entry;
    entry[QLatin1String(kNameKey)] = name;
    entry[QLatin1String(RoomScope::kRoomKey)] = room;
    entry[QLatin1String(kSettingsKey)] = checked;

    const int index = _indexOf(name, room);
    // Compared as JSON: numbers read from the hub are doubles
    if ((index >= 0) &&
        (QJsonObject::fromVariantMap(_templates().at(index).toMap()) == QJsonObject::fromVariantMap(entry))) {
        return name;
    }
    if (index >= 0) {
        _templates()[index] = entry;
    } else {
        _templates().append(entry);
    }
    if (!_save()) {
        qCWarning(VideoTemplatesLog) << "Could not store video template" << name << "of a room vehicle";
    }
    _notify();
    return name;
}

QVariantMap VideoTemplates::_settingsFor(const LinkConfiguration* config)
{
    const QString name = config ? config->videoTemplate() : QString();
    if (name.isEmpty()) {
        return QVariantMap();
    }
    if (name.startsWith(QLatin1String(kRoomRefPrefix))) {
        return RoomManager::videoTemplateForBoard(name.mid(int(qstrlen(kRoomRefPrefix))));
    }
    return templateForLink(name, config->room()).value(QStringLiteral("settings")).toMap();
}

int VideoTemplates::_apply(const QVariantMap& settings)
{
    QJsonObject values;
    for (const QString& key : keys()) {
        if (settings.contains(key)) {
            values.insert(key, QJsonValue::fromVariant(settings.value(key)));
        }
    }
    return RoomVideoSettings::apply(values);
}

void VideoTemplates::linkConnected(const LinkConfiguration* config)
{
    if (!config || (sessionLink() == linkIdentity(config))) {
        return;
    }
    const QVariantMap settings = _settingsFor(config);
    if (settings.isEmpty()) {
        return;
    }
    sessionLink() = linkIdentity(config);
    const int changed = _apply(settings);
    qCInfo(VideoTemplatesLog) << "Video template" << config->videoTemplate() << "of link" << config->name()
                              << "applied:" << changed << "settings changed";
}

void VideoTemplates::linkClosed(const LinkConfiguration* config)
{
    if (!config || (sessionLink() != linkIdentity(config))) {
        return;
    }
    sessionLink().clear();
    const int changed = _apply(_settingsFor(config));
    if (changed > 0) {
        qCInfo(VideoTemplatesLog) << "Video template of link" << config->name() << "put back:" << changed
                                  << "settings changed while connected";
    }
}
