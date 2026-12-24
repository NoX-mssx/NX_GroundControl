#include "WebRtcTrust.h"

#include <QtCore/QMutex>
#include <QtCore/QSet>
#include <QtCore/QUrl>

namespace {

QMutex s_mutex;
QSet<QString> s_trusted;

/// One form for all addresses of a stream; empty when it is not one over https
QString streamKey(const QString& address)
{
    const QUrl url(address.trimmed());
    const QString scheme = url.scheme().toLower();
    if (((scheme != QLatin1String("https")) && (scheme != QLatin1String("wheps"))) || url.host().isEmpty()) {
        return QString();
    }
    QString path = url.path();
    while (path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }
    if (path.endsWith(QLatin1String("/whep"), Qt::CaseInsensitive)) {
        path.chop(5);
    }
    return QStringLiteral("%1:%2%3").arg(url.host().toLower()).arg(url.port(443)).arg(path);
}

}  // namespace

void WebRtcTrust::setAddresses(const QStringList& addresses)
{
    QSet<QString> trusted;
    for (const QString& address : addresses) {
        const QString key = streamKey(address);
        if (!key.isEmpty()) {
            trusted.insert(key);
        }
    }
    QMutexLocker locker(&s_mutex);
    s_trusted = trusted;
}

bool WebRtcTrust::trusts(const QString& address)
{
    const QString key = streamKey(address);
    QMutexLocker locker(&s_mutex);
    return !key.isEmpty() && s_trusted.contains(key);
}
