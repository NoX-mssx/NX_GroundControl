#pragma once

#include <QtCore/QDate>
#include <QtCore/QDateTime>
#include <QtCore/QString>
#include <QtCore/QVariantList>

/// The room's vehicle table as a PDF for a period: a heading with the room and the period, then the rows dated in
/// it, oldest first. Titles and tag names are the table page's own translations, so the file reads like the page.
namespace RoomTablePdf {

/// Rows of the table (as RoomManager::table()["rows"]) dated from @p from to @p to, both included, oldest first;
/// equal dates keep their order, and rows without a date are left out
QVariantList rowsInPeriod(const QVariantList& rows, QDate from, QDate to);

/// The document as rich text for QTextDocument
QString html(const QVariantList& rows, const QString& roomName, QDate from, QDate to, const QDateTime& exportedAt);

/// Writes the rows of the period to @p filePath, A4 landscape; empty on success, otherwise why it failed
QString write(const QString& filePath, const QVariantList& rows, const QString& roomName, QDate from, QDate to);

}  // namespace RoomTablePdf
