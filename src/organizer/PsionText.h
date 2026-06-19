#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>

/**
 * 8-bit text codec for Psion SIBO device strings.
 *
 * SIBO machines (Series 3 family) are pre-Unicode: agenda/Data text is stored as
 * single-byte characters in one code page. Western devices use a Latin-1-like
 * page; a Russian device uses a Cyrillic page (CP1251). This converts between
 * those device bytes and the app's Unicode QStrings, using a configurable code
 * page (default Latin-1, so behaviour is unchanged until one is selected).
 *
 * EPOC (Series 5+) is handled separately — its text is UTF-16 and needs no code
 * page.
 */
namespace PsionText {

/** Select the device code page (e.g. "Windows-1251"); unknown names fall back to Latin-1. */
void setCodePage(const QByteArray &codecName);
/** The currently selected code page name. */
QByteArray codePage();

/** Device bytes -> Unicode. */
QString decode(const QByteArray &bytes);
/** Unicode -> device bytes (characters absent from the page become '?'). */
QByteArray encode(const QString &text);

/** Major code pages for the UI: { display name, QTextCodec name }. */
QList<QPair<QString, QByteArray>> availableCodePages();

} // namespace PsionText
