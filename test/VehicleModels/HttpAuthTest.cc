#include "HttpAuthTest.h"

#include <QtCore/QCryptographicHash>
#include <QtTest/QTest>

#include "HttpAuth.h"

namespace {

QByteArray md5Hex(const QByteArray& data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Md5).toHex();
}

QByteArray sha256Hex(const QByteArray& data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
}

QByteArray rfcChallenge(const QByteArray& algorithm)
{
    return "Digest realm=\"http-auth@example.org\", qop=\"auth, auth-int\", algorithm=" + algorithm +
           ", nonce=\"7ypf/xlj9XXwfDPEoM4URrv/xwf94BcCAzFZH4GiTo0v\", "
           "opaque=\"FQhe/qaU925kfnzjCev0ciny7QMkPqMAFRtzCUYo5tdS\"";
}

}  // namespace

void HttpAuthTest::_rfcExampleTest()
{
    // RFC 7616, section 3.9.1
    const QByteArray cnonce = "f2/wE4q74E6zIJEtWaHKaf5wv/H5QzzpXusqGemxURZJ";
    const QByteArray sha256 =
        HttpAuth::authorization({rfcChallenge("SHA-256")}, QStringLiteral("Mufasa"), QStringLiteral("Circle of Life"),
                                "GET", "/dir/index.html", cnonce);
    QVERIFY(sha256.startsWith("Digest username=\"Mufasa\", realm=\"http-auth@example.org\""));
    QVERIFY(sha256.contains("uri=\"/dir/index.html\", algorithm=SHA-256"));
    QVERIFY(sha256.contains("response=\"753927fa0e85d155564e2e272a28d1802ca10daf4496794697cf8db5856cb6c1\""));
    QVERIFY(sha256.contains("opaque=\"FQhe/qaU925kfnzjCev0ciny7QMkPqMAFRtzCUYo5tdS\""));
    QVERIFY(sha256.contains("qop=auth, nc=00000001, cnonce=\"" + cnonce + '"'));

    const QByteArray md5 = HttpAuth::authorization({rfcChallenge("MD5")}, QStringLiteral("Mufasa"),
                                                   QStringLiteral("Circle of Life"), "GET", "/dir/index.html", cnonce);
    QVERIFY(md5.contains("response=\"8ca523f5e9506fed4657c9700eebdbec\""));
}

void HttpAuthTest::_dahuaChallengeTest()
{
    // As a DH-IPC-HFW2449T-AS-IL sends it: no algorithm (MD5) and an empty opaque, which is returned
    const QByteArray uri =
        "/cgi-bin/configManager.cgi?action=setConfig&VideoInMode[0].Mode=0&VideoInMode[0].Config[0]=1";
    const QByteArray header =
        HttpAuth::authorization(HttpAuth::challenges({"Digest realm=\"Login to 0123456789ABCDEF\", qop=\"auth\", "
                                                      "nonce=\"1b4e28ba-2fa1-11d2-883f-0016d3cca427\", opaque=\"\""}),
                                QStringLiteral("admin"), QStringLiteral("Secret12"), "GET", uri, "0a1b2c3d");
    const QByteArray ha1 = md5Hex("admin:Login to 0123456789ABCDEF:Secret12");
    const QByteArray response =
        md5Hex(ha1 + ":1b4e28ba-2fa1-11d2-883f-0016d3cca427:00000001:0a1b2c3d:auth:" + md5Hex("GET:" + uri));
    QVERIFY(header.contains("response=\"" + response + '"'));
    QVERIFY(header.contains("uri=\"" + uri + '"'));
    QVERIFY(header.contains("opaque=\"\""));
    QVERIFY(!header.contains("algorithm="));
}

void HttpAuthTest::_utf8PasswordTest()
{
    // Cyrillic letters and the euro sign, as UTF-8 sends them and Latin-1 cannot
    const QString password = QStringLiteral(u"\u041f\u0430\u0440\u043e\u043b\u044c\u20ac1");
    const QByteArray header = HttpAuth::authorization({"Digest realm=\"r\", qop=\"auth\", nonce=\"n\""},
                                                      QStringLiteral("admin"), password, "GET", "/", "c");
    const QByteArray ha1 = md5Hex("admin:r:" + password.toUtf8());
    QVERIFY(header.contains("response=\"" + md5Hex(ha1 + ":n:00000001:c:auth:" + md5Hex("GET:/")) + '"'));

    const QByteArray basic =
        HttpAuth::authorization({"Basic realm=\"r\""}, QStringLiteral("admin"), password, "GET", "/", "c");
    QCOMPARE(basic, "Basic " + ("admin:" + password.toUtf8()).toBase64());
}

void HttpAuthTest::_sessionAndNoQopTest()
{
    const QByteArray session =
        HttpAuth::authorization({"Digest realm=\"cam\", qop=\"auth\", algorithm=SHA-256-sess, nonce=\"abc\""},
                                QStringLiteral("admin"), QStringLiteral("pass"), "PUT", "/ISAPI/x", "cn");
    const QByteArray ha1 = sha256Hex(sha256Hex("admin:cam:pass") + ":abc:cn");
    QVERIFY(
        session.contains("response=\"" + sha256Hex(ha1 + ":abc:00000001:cn:auth:" + sha256Hex("PUT:/ISAPI/x")) + '"'));

    const QByteArray noQop = HttpAuth::authorization({"Digest realm=\"r\", nonce=\"n\""}, QStringLiteral("admin"),
                                                     QStringLiteral("pass"), "GET", "/", "cn");
    QVERIFY(noQop.contains("response=\"" + md5Hex(md5Hex("admin:r:pass") + ":n:" + md5Hex("GET:/")) + '"'));
    QVERIFY(!noQop.contains("qop="));
    QVERIFY(!noQop.contains("opaque="));
}

void HttpAuthTest::_schemeChoiceTest()
{
    const QString user = QStringLiteral("u");
    const QString password = QStringLiteral("p");
    // Digest before Basic, whatever the order
    QVERIFY(HttpAuth::authorization({"Basic realm=\"r\"", "Digest realm=\"r\", nonce=\"n\""}, user, password, "GET",
                                    "/", "c")
                .startsWith("Digest "));
    // The camera's first algorithm that is known
    QVERIFY(HttpAuth::authorization({"Digest realm=\"r\", nonce=\"n\", algorithm=SHA-512-256",
                                     "Digest realm=\"r\", nonce=\"n\", algorithm=SHA-256",
                                     "Digest realm=\"r\", nonce=\"n\", algorithm=MD5"},
                                    user, password, "GET", "/", "c")
                .contains("algorithm=SHA-256,"));
    QVERIFY(HttpAuth::authorization({"Digest realm=\"r\", nonce=\"n\", algorithm=SHA-512-256"}, user, password, "GET",
                                    "/", "c")
                .isEmpty());
    QVERIFY(HttpAuth::authorization({"Bearer realm=\"r\""}, user, password, "GET", "/", "c").isEmpty());
    QVERIFY(HttpAuth::authorization({}, user, password, "GET", "/", "c").isEmpty());
}

void HttpAuthTest::_challengeSplitTest()
{
    const QList<QByteArray> split =
        HttpAuth::challenges({"Digest realm=\"a, b\", qop=\"auth\", algorithm=SHA-256, nonce=\"n\", Basic realm=\"r\"",
                              "Digest realm=\"x\", nonce=\"m\""});
    QCOMPARE(split.size(), 3);
    QCOMPARE(split.at(0), QByteArray("Digest realm=\"a, b\", qop=\"auth\", algorithm=SHA-256, nonce=\"n\""));
    QCOMPARE(split.at(1), QByteArray("Basic realm=\"r\""));
    QCOMPARE(split.at(2), QByteArray("Digest realm=\"x\", nonce=\"m\""));
    QVERIFY(HttpAuth::authorization(split, QStringLiteral("u"), QStringLiteral("p"), "GET", "/", "c")
                .contains("realm=\"a, b\""));
}

UT_REGISTER_TEST_LIGHTWEIGHT(HttpAuthTest, TestLabel::Unit)
