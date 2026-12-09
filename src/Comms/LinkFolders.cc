#include "LinkFolders.h"

#include <QtCore/QSettings>
#include <QtCore/QVariantMap>

#include "LinkConfiguration.h"
#include "LinkManager.h"
#include "RoomScope.h"

namespace {

constexpr char kGroup[] = "LinkFolders";
constexpr char kOrderKey[] = "order";
constexpr char kCollapsedKey[] = "collapsed";

bool containsName(const QStringList& names, const QString& name)
{
    return names.contains(name, Qt::CaseInsensitive);
}

/// The saved links of the current scope
QList<LinkConfiguration*> scopeLinks()
{
    QList<LinkConfiguration*> links;
    LinkManager* const linkManager = LinkManager::instance();
    if (!linkManager) {
        return links;
    }
    const QString scope = RoomScope::current();
    for (const SharedLinkConfigurationPtr& shared : linkManager->linkConfigurationList()) {
        LinkConfiguration* const config = shared.get();
        if (config && !config->isDynamic() && (config->room() == scope)) {
            links.append(config);
        }
    }
    return links;
}

}  // namespace

LinkFolders::LinkFolders(QObject* parent) : QObject(parent)
{
    // Each room has its own folders
    RoomScope::notifyChanges(this, [this]() { emit changed(); });
}

QStringList LinkFolders::names() const
{
    return _list(kOrderKey);
}

QStringList LinkFolders::collapsed() const
{
    return _list(kCollapsedKey);
}

QStringList LinkFolders::arrangeNames(const QStringList& known, const QStringList& used)
{
    QStringList names;
    for (const QStringList* list : {&known, &used}) {
        for (const QString& name : *list) {
            if (!name.isEmpty() && !names.contains(name)) {
                names.append(name);
            }
        }
    }
    return names;
}

QStringList LinkFolders::arrange(const QStringList& used) const
{
    return arrangeNames(names(), used);
}

QString LinkFolders::add(const QString& name)
{
    const QString trimmed = name.trimmed();
    const QString refusal = _refusal(trimmed, QString());
    if (!refusal.isEmpty()) {
        return refusal;
    }
    _setList(kOrderKey, arrange(_usedNames()) << trimmed);
    return QString();
}

QString LinkFolders::rename(const QString& from, const QString& to)
{
    const QString trimmed = to.trimmed();
    if (trimmed == from) {
        return QString();
    }
    const QString refusal = _refusal(trimmed, from);
    if (!refusal.isEmpty()) {
        return refusal;
    }

    QStringList order = arrange(_usedNames());
    const qsizetype index = order.indexOf(from);
    if (index >= 0) {
        order[index] = trimmed;
    } else {
        order.append(trimmed);
    }
    // A change of letter case only leaves no second entry behind
    order.removeDuplicates();
    _setList(kOrderKey, order);

    QStringList folded = collapsed();
    if (folded.removeAll(from) > 0) {
        folded.append(trimmed);
        _setList(kCollapsedKey, folded);
    }

    bool linksChanged = false;
    for (LinkConfiguration* config : scopeLinks()) {
        if (config->folder() == from) {
            config->setFolder(trimmed);
            linksChanged = true;
        }
    }
    if (linksChanged) {
        LinkManager::instance()->saveLinkConfigurationList();
    }
    return QString();
}

void LinkFolders::remove(const QString& name)
{
    bool linksChanged = false;
    for (LinkConfiguration* config : scopeLinks()) {
        if (config->folder() == name) {
            config->setFolder(QString());
            linksChanged = true;
        }
    }
    if (linksChanged) {
        LinkManager::instance()->saveLinkConfigurationList();
    }

    QStringList order = arrange(_usedNames());
    (void) order.removeAll(name);
    _setList(kOrderKey, order);
    QStringList folded = collapsed();
    if (folded.removeAll(name) > 0) {
        _setList(kCollapsedKey, folded);
    }
}

void LinkFolders::setOrder(const QStringList& order)
{
    _setList(kOrderKey, arrangeNames(order, _usedNames()));
}

void LinkFolders::setCollapsed(const QString& name, bool collapsed)
{
    QStringList folded = this->collapsed();
    if (folded.contains(name) == collapsed) {
        return;
    }
    if (collapsed) {
        folded.append(name);
    } else {
        (void) folded.removeAll(name);
    }
    _setList(kCollapsedKey, folded);
}

void LinkFolders::setShownInMenu(const QString& name, bool show)
{
    bool linksChanged = false;
    for (LinkConfiguration* config : scopeLinks()) {
        if ((config->folder() == name) && (config->showInMenu() != show)) {
            config->setShowInMenu(show);
            linksChanged = true;
        }
    }
    if (linksChanged) {
        LinkManager::instance()->saveLinkConfigurationList();
    }
}

QStringList LinkFolders::_list(const char* key) const
{
    QSettings settings;
    settings.beginGroup(QLatin1String(kGroup));
    return settings.value(QLatin1String(key)).toMap().value(RoomScope::current()).toStringList();
}

void LinkFolders::_setList(const char* key, const QStringList& list)
{
    QSettings settings;
    settings.beginGroup(QLatin1String(kGroup));
    QVariantMap scopes = settings.value(QLatin1String(key)).toMap();
    const QString scope = RoomScope::current();
    if (list.isEmpty()) {
        (void) scopes.remove(scope);
    } else {
        scopes.insert(scope, list);
    }
    settings.setValue(QLatin1String(key), scopes);
    emit changed();
}

QStringList LinkFolders::_usedNames()
{
    QStringList used;
    for (const LinkConfiguration* config : scopeLinks()) {
        used.append(config->folder());
    }
    return used;
}

QString LinkFolders::_refusal(const QString& name, const QString& except) const
{
    if (name.isEmpty()) {
        return tr("Enter a folder name.");
    }
    QStringList existing = arrange(_usedNames());
    (void) existing.removeAll(except);
    if (containsName(existing, name)) {
        return tr("There is already a folder \"%1\".").arg(name);
    }
    return QString();
}
