#include "RoomTablePdfTest.h"

#include <QtCore/QFile>
#include <QtCore/QTemporaryDir>
#include <QtTest/QTest>

#include "RoomTablePdf.h"

namespace {

QVariantMap row(const QString& id, const QString& date, const QString& name = QString())
{
    return QVariantMap{
        {QStringLiteral("rowId"), id},
        {QStringLiteral("date"), date},
        {QStringLiteral("droneName"), name},
        {QStringLiteral("tag"), QStringLiteral("working")},
    };
}

QStringList ids(const QVariantList& rows)
{
    QStringList result;
    for (const QVariant& value : rows) {
        result.append(value.toMap().value(QStringLiteral("rowId")).toString());
    }
    return result;
}

const QVariantList kRows{
    row(QStringLiteral("a"), QStringLiteral("2026-11-30")),
    row(QStringLiteral("b"), QStringLiteral("2026-10-05")),
    row(QStringLiteral("c"), QString()),
    row(QStringLiteral("d"), QStringLiteral("2026-10-05")),
    row(QStringLiteral("e"), QStringLiteral("2026-12-01")),
    row(QStringLiteral("f"), QStringLiteral("2026-10-04")),
};

}  // namespace

void RoomTablePdfTest::_periodTest()
{
    // Both ends included, oldest first, equal dates in their order, no undated rows
    QCOMPARE(ids(RoomTablePdf::rowsInPeriod(kRows, QDate(2026, 10, 5), QDate(2026, 11, 30))),
             (QStringList{QStringLiteral("b"), QStringLiteral("d"), QStringLiteral("a")}));
    QCOMPARE(ids(RoomTablePdf::rowsInPeriod(kRows, QDate(2026, 10, 1), QDate(2026, 12, 31))),
             (QStringList{QStringLiteral("f"), QStringLiteral("b"), QStringLiteral("d"), QStringLiteral("a"),
                          QStringLiteral("e")}));
    QVERIFY(RoomTablePdf::rowsInPeriod(kRows, QDate(2025, 1, 1), QDate(2025, 12, 31)).isEmpty());
}

void RoomTablePdfTest::_htmlTest()
{
    QVariantMap withCallsign = row(QStringLiteral("a"), QStringLiteral("2026-11-30"), QStringLiteral("<b>NRK & 7</b>"));
    withCallsign.insert(QStringLiteral("callsign"), QStringLiteral("Fox-7"));
    const QVariantList rows{withCallsign};
    const QString html = RoomTablePdf::html(rows, QStringLiteral("Room 1"), QDate(2026, 11, 1), QDate(2026, 11, 30),
                                            QDateTime(QDate(2026, 12, 1), QTime(15, 0)));
    QVERIFY(html.contains(QStringLiteral("&lt;b&gt;NRK &amp; 7&lt;/b&gt;")));
    QVERIFY(html.contains(QStringLiteral("30.11.2026")));
    QVERIFY(html.contains(QStringLiteral("01.11.2026")));
    QVERIFY(html.contains(QStringLiteral("Room 1")));
    QVERIFY(html.contains(QStringLiteral("<thead>")));
    QVERIFY(html.contains(QStringLiteral(">Callsign</th>")));
    QVERIFY(html.contains(QStringLiteral("<td>Fox-7</td>")));
}

void RoomTablePdfTest::_writeTest()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("table.pdf"));
    QCOMPARE(RoomTablePdf::write(path, kRows, QStringLiteral("Room 1"), QDate(2026, 10, 1), QDate(2026, 12, 31)),
             QString());
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QVERIFY(file.read(5) == QByteArrayLiteral("%PDF-"));

    QVERIFY(!RoomTablePdf::write(dir.filePath(QStringLiteral("missing/table.pdf")), kRows, QString(),
                                 QDate(2026, 10, 1), QDate(2026, 12, 31))
                 .isEmpty());
}
