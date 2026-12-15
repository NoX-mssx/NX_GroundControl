#include "RoomTablePdf.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QMarginsF>
#include <QtCore/QRectF>
#include <QtCore/QSaveFile>
#include <QtCore/QSizeF>
#include <QtGui/QAbstractTextDocumentLayout>
#include <QtGui/QColor>
#include <QtGui/QFont>
#include <QtGui/QGuiApplication>
#include <QtGui/QPageLayout>
#include <QtGui/QPageSize>
#include <QtGui/QPainter>
#include <QtGui/QPdfWriter>
#include <QtGui/QTextDocument>
#include <algorithm>

namespace {

constexpr const char* kContext = "RoomTableSettings";

struct Column
{
    const char* key;
    const char* title;
    int percent;
    bool date;
};

// As on the page, with the tag last; widths share the page width
constexpr Column kColumns[] = {
    {"date", QT_TRANSLATE_NOOP("RoomTableSettings", "Date"), 9, true},
    {"droneName", QT_TRANSLATE_NOOP("RoomTableSettings", "Drone"), 13, false},
    {"droneNumber", QT_TRANSLATE_NOOP("RoomTableSettings", "Drone No."), 8, false},
    {"callsign", QT_TRANSLATE_NOOP("RoomTableSettings", "Callsign"), 10, false},
    {"starlinkNumber", QT_TRANSLATE_NOOP("RoomTableSettings", "Starlink No."), 14, false},
    {"starlinkActivated", QT_TRANSLATE_NOOP("RoomTableSettings", "Starlink activated"), 10, true},
    {"notes", QT_TRANSLATE_NOOP("RoomTableSettings", "Notes"), 24, false},
    {"tag", QT_TRANSLATE_NOOP("RoomTableSettings", "Tag"), 12, false},
};

struct Tag
{
    const char* key;
    const char* label;
    const char* color;
};

constexpr Tag kTags[] = {
    {"garage", QT_TRANSLATE_NOOP("RoomTableSettings", "Garage"), "#3F6FD8"},
    {"working", QT_TRANSLATE_NOOP("RoomTableSettings", "Working"), "#2E8B57"},
    {"broken", QT_TRANSLATE_NOOP("RoomTableSettings", "Broken"), "#DB6536"},
    {"retired", QT_TRANSLATE_NOOP("RoomTableSettings", "Written off"), "#6E737B"},
};

QString text(const char* source)
{
    return QCoreApplication::translate(kContext, source);
}

QDate dateOf(const QVariant& row)
{
    return QDate::fromString(row.toMap().value(QStringLiteral("date")).toString(), Qt::ISODate);
}

QString shownDate(QDate date)
{
    return date.toString(QStringLiteral("dd.MM.yyyy"));
}

QString cell(const QVariantMap& row, const Column& column)
{
    const QString value = row.value(QLatin1String(column.key)).toString();
    if (qstrcmp(column.key, "tag") == 0) {
        for (const Tag& tag : kTags) {
            if (value == QLatin1String(tag.key)) {
                return QStringLiteral("<b><font color=\"%1\">%2</font></b>")
                    .arg(QLatin1String(tag.color), text(tag.label).toHtmlEscaped());
            }
        }
        return value.toHtmlEscaped();
    }
    if (column.date) {
        const QDate date = QDate::fromString(value, Qt::ISODate);
        return date.isValid() ? shownDate(date) : value.toHtmlEscaped();
    }
    // Notes keep their lines
    return value.toHtmlEscaped().replace(QLatin1Char('\n'), QLatin1String("<br>"));
}

}  // namespace

QVariantList RoomTablePdf::rowsInPeriod(const QVariantList& rows, QDate from, QDate to)
{
    QVariantList inPeriod;
    for (const QVariant& row : rows) {
        const QDate date = dateOf(row);
        if (date.isValid() && (date >= from) && (date <= to)) {
            inPeriod.append(row);
        }
    }
    std::stable_sort(inPeriod.begin(), inPeriod.end(),
                     [](const QVariant& a, const QVariant& b) { return dateOf(a) < dateOf(b); });
    return inPeriod;
}

QString RoomTablePdf::html(const QVariantList& rows, const QString& roomName, QDate from, QDate to,
                           const QDateTime& exportedAt)
{
    const QVariantList inPeriod = rowsInPeriod(rows, from, to);

    QString html = QStringLiteral("<html><body>");
    html += QStringLiteral("<h2>%1</h2>")
                .arg(text(QT_TRANSLATE_NOOP("RoomTableSettings", "Vehicle table")).toHtmlEscaped());
    html += QStringLiteral("<p>");
    if (!roomName.isEmpty()) {
        html += text(QT_TRANSLATE_NOOP("RoomTableSettings", "Room: %1")).arg(roomName).toHtmlEscaped() +
                QStringLiteral("<br>");
    }
    html += QStringLiteral("<b>%1</b><br>")
                .arg(text(QT_TRANSLATE_NOOP("RoomTableSettings", "Period: %1 to %2"))
                         .arg(shownDate(from), shownDate(to))
                         .toHtmlEscaped());
    html += text(QT_TRANSLATE_NOOP("RoomTableSettings", "Rows: %1")).arg(inPeriod.size()).toHtmlEscaped();
    html += QStringLiteral(" &nbsp;&middot;&nbsp; ");
    html += text(QT_TRANSLATE_NOOP("RoomTableSettings", "Exported: %1"))
                .arg(exportedAt.toString(QStringLiteral("dd.MM.yyyy HH:mm")))
                .toHtmlEscaped();
    html += QStringLiteral("</p>");

    if (inPeriod.isEmpty()) {
        html += QStringLiteral("<p>%1</p>")
                    .arg(text(QT_TRANSLATE_NOOP("RoomTableSettings", "No rows in this period.")).toHtmlEscaped());
        return html + QStringLiteral("</body></html>");
    }

    // thead repeats the titles on every page
    html += QStringLiteral(
        "<table width=\"100%\" border=\"1\" cellspacing=\"0\" cellpadding=\"4\" "
        "style=\"border-collapse: collapse; border-color: #9A9A9A;\"><thead><tr bgcolor=\"#E6E6E6\">");
    for (const Column& column : kColumns) {
        html += QStringLiteral("<th width=\"%1%\" align=\"left\">%2</th>")
                    .arg(column.percent)
                    .arg(text(column.title).toHtmlEscaped());
    }
    html += QStringLiteral("</tr></thead>");
    for (qsizetype i = 0; i < inPeriod.size(); ++i) {
        const QVariantMap row = inPeriod.at(i).toMap();
        html += (i % 2) ? QStringLiteral("<tr bgcolor=\"#F5F5F5\">") : QStringLiteral("<tr>");
        for (const Column& column : kColumns) {
            html += QStringLiteral("<td>%1</td>").arg(cell(row, column));
        }
        html += QStringLiteral("</tr>");
    }
    return html + QStringLiteral("</table></body></html>");
}

QString RoomTablePdf::write(const QString& filePath, const QVariantList& rows, const QString& roomName, QDate from,
                            QDate to)
{
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        return text(QT_TRANSLATE_NOOP("RoomTableSettings", "Could not write the file: %1")).arg(file.errorString());
    }
    {
        QPdfWriter writer(&file);
        writer.setPageSize(QPageSize(QPageSize::A4));
        writer.setPageOrientation(QPageLayout::Landscape);
        writer.setPageMargins(QMarginsF(12, 12, 12, 10), QPageLayout::Millimeter);
        writer.setTitle(text(QT_TRANSLATE_NOOP("RoomTableSettings", "Vehicle table")));
        writer.setCreator(QCoreApplication::applicationName());

        QFont font = QGuiApplication::font();
        font.setPointSizeF(9);

        // Laid out in the writer's own units, so the page is exactly the area inside the margins. Pages are drawn
        // here rather than with QTextDocument::print, which adds 2 cm margins of its own.
        QTextDocument document;
        document.documentLayout()->setPaintDevice(&writer);
        document.setDefaultFont(font);
        document.setDocumentMargin(0);
        const qreal footerHeight = writer.resolution() * 7 / 25.4;
        const QSizeF pageSize(writer.width(), writer.height() - footerHeight);
        document.setPageSize(pageSize);
        document.setHtml(html(rows, roomName, from, to, QDateTime::currentDateTime()));

        const QString footer =
            text(QT_TRANSLATE_NOOP("RoomTableSettings", "Period: %1 to %2")).arg(shownDate(from), shownDate(to));
        const QRectF footerRect(0, writer.height() - footerHeight * 0.6, writer.width(), footerHeight * 0.6);
        const int pages = document.pageCount();
        QPainter painter(&writer);
        painter.setFont(font);
        for (int page = 0; page < pages; ++page) {
            if (page > 0) {
                (void) writer.newPage();
            }
            painter.save();
            painter.translate(0, -page * pageSize.height());
            document.drawContents(&painter, QRectF(QPointF(0, page * pageSize.height()), pageSize));
            painter.restore();
            painter.setPen(QColor(0x6E, 0x73, 0x7B));
            painter.drawText(footerRect, Qt::AlignLeft | Qt::AlignVCenter, footer);
            painter.drawText(footerRect, Qt::AlignRight | Qt::AlignVCenter,
                             QStringLiteral("%1 / %2").arg(page + 1).arg(pages));
        }
    }  // the painter ends the PDF before the file is committed
    if (!file.commit()) {
        return text(QT_TRANSLATE_NOOP("RoomTableSettings", "Could not write the file: %1")).arg(file.errorString());
    }
    return QString();
}
