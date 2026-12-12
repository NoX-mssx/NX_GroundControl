#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QList>
#include <QtCore/QString>

/// HTTP logins to cameras, answered here rather than by Qt. Qt keeps a camera's digest nonce and reuses it on
/// the next request, which Dahua cameras refuse and count as a failed login; it also sends the password as
/// Latin-1 and answers MD5 digests only. Each request here answers the fresh challenge of its own 401.
namespace HttpAuth {

/// The challenges in WWW-Authenticate header values, one entry per challenge, also when a value holds several
QList<QByteArray> challenges(const QList<QByteArray>& headerValues);

/// The Authorization header for the first Digest challenge with a known algorithm (MD5, SHA-256 and their
/// -sess forms, RFC 7616), or else for Basic; empty when no challenge can be answered.
/// User name and password are sent as UTF-8.
/// @param uri the request target exactly as sent (path and query)
QByteArray authorization(const QList<QByteArray>& challenges, const QString& user, const QString& password,
                         const QByteArray& method, const QByteArray& uri, const QByteArray& cnonce);

}  // namespace HttpAuth
