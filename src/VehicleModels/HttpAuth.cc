#include "HttpAuth.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QHash>
#include <QtCore/QRegularExpression>

namespace {

/// The parameters of a challenge, names in lower case
QHash<QByteArray, QByteArray> parameters(const QByteArray& challenge)
{
    static const QRegularExpression parameter(QStringLiteral(R"re((\w+)\s*=\s*(?:"((?:[^"\\]|\\.)*)"|([^,\s]*)))re"));
    QHash<QByteArray, QByteArray> values;
    const QString text = QString::fromUtf8(challenge.mid(challenge.indexOf(' ') + 1));
    QRegularExpressionMatchIterator it = parameter.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        const QString value = (match.capturedStart(2) >= 0) ? match.captured(2) : match.captured(3);
        values.insert(match.captured(1).toLower().toLatin1(), value.toUtf8());
    }
    return values;
}

QByteArray quoted(const QByteArray& value)
{
    QByteArray escaped = value;
    escaped.replace('\\', "\\\\").replace('"', "\\\"");
    return '"' + escaped + '"';
}

bool isScheme(const QByteArray& challenge, const char* scheme)
{
    const QByteArray name = challenge.left(challenge.indexOf(' ')).toLower();
    return (name == scheme) || (challenge.toLower() == scheme);
}

QByteArray digestAuthorization(const QHash<QByteArray, QByteArray>& challenge, QCryptographicHash::Algorithm hash,
                               bool session, const QString& user, const QString& password, const QByteArray& method,
                               const QByteArray& uri, const QByteArray& cnonce)
{
    const auto hex = [hash](const QByteArray& data) { return QCryptographicHash::hash(data, hash).toHex(); };
    const QByteArray realm = challenge.value("realm");
    const QByteArray nonce = challenge.value("nonce");
    // Every request answers a fresh challenge, so the nonce is used once
    const QByteArray nc = "00000001";

    QByteArray ha1 = hex(user.toUtf8() + ':' + realm + ':' + password.toUtf8());
    if (session) {
        ha1 = hex(ha1 + ':' + nonce + ':' + cnonce);
    }
    const QByteArray ha2 = hex(method + ':' + uri);
    // qop "auth" when offered; without qop the older form of RFC 2069
    bool qopAuth = false;
    for (const QByteArray& option : challenge.value("qop").split(',')) {
        qopAuth = qopAuth || (option.trimmed().toLower() == "auth");
    }
    const QByteArray response = qopAuth ? hex(ha1 + ':' + nonce + ':' + nc + ':' + cnonce + ":auth:" + ha2)
                                        : hex(ha1 + ':' + nonce + ':' + ha2);

    QByteArray header = "Digest username=" + quoted(user.toUtf8()) + ", realm=" + quoted(realm) +
                        ", nonce=" + quoted(nonce) + ", uri=" + quoted(uri);
    if (challenge.contains("algorithm")) {
        header += ", algorithm=" + challenge.value("algorithm");
    }
    header += ", response=" + quoted(response);
    // Returned as given, also when empty
    if (challenge.contains("opaque")) {
        header += ", opaque=" + quoted(challenge.value("opaque"));
    }
    if (qopAuth) {
        header += ", qop=auth, nc=" + nc + ", cnonce=" + quoted(cnonce);
    }
    return header;
}

}  // namespace

QList<QByteArray> HttpAuth::challenges(const QList<QByteArray>& headerValues)
{
    // A comma before the next scheme name starts the next challenge
    static const QRegularExpression nextChallenge(
        QStringLiteral(R"(,\s*(?=(?:Digest|Basic|Bearer|Negotiate|NTLM)(?:\s|$)))"),
        QRegularExpression::CaseInsensitiveOption);
    QList<QByteArray> found;
    for (const QByteArray& value : headerValues) {
        const QStringList parts = QString::fromUtf8(value).split(nextChallenge);
        for (const QString& part : parts) {
            if (!part.trimmed().isEmpty()) {
                found.append(part.trimmed().toUtf8());
            }
        }
    }
    return found;
}

QByteArray HttpAuth::authorization(const QList<QByteArray>& challenges, const QString& user, const QString& password,
                                   const QByteArray& method, const QByteArray& uri, const QByteArray& cnonce)
{
    // In the camera's order of preference, as RFC 7616 asks
    for (const QByteArray& challenge : challenges) {
        if (!isScheme(challenge, "digest")) {
            continue;
        }
        const QHash<QByteArray, QByteArray> values = parameters(challenge);
        if (!values.contains("nonce")) {
            continue;
        }
        const QByteArray algorithm = values.value("algorithm", "MD5").toUpper();
        if ((algorithm == "MD5") || (algorithm == "MD5-SESS")) {
            return digestAuthorization(values, QCryptographicHash::Md5, algorithm.endsWith("-SESS"), user, password,
                                       method, uri, cnonce);
        }
        if ((algorithm == "SHA-256") || (algorithm == "SHA-256-SESS")) {
            return digestAuthorization(values, QCryptographicHash::Sha256, algorithm.endsWith("-SESS"), user, password,
                                       method, uri, cnonce);
        }
    }
    for (const QByteArray& challenge : challenges) {
        if (isScheme(challenge, "basic")) {
            return "Basic " + (user.toUtf8() + ':' + password.toUtf8()).toBase64();
        }
    }
    return QByteArray();
}
