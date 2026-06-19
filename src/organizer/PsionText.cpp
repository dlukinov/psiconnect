#include "PsionText.h"

#include <QTextCodec>

namespace {
QByteArray g_name = QByteArrayLiteral("ISO-8859-1");
QTextCodec *g_codec = nullptr;

QTextCodec *codec()
{
    if (!g_codec)
        g_codec = QTextCodec::codecForName("ISO-8859-1");
    return g_codec;
}
} // namespace

void PsionText::setCodePage(const QByteArray &codecName)
{
    if (QTextCodec *c = QTextCodec::codecForName(codecName)) {
        g_codec = c;
        g_name = codecName;
    } else {
        g_codec = QTextCodec::codecForName("ISO-8859-1");
        g_name = QByteArrayLiteral("ISO-8859-1");
    }
}

QByteArray PsionText::codePage()
{
    return g_name;
}

QString PsionText::decode(const QByteArray &bytes)
{
    return codec()->toUnicode(bytes);
}

QByteArray PsionText::encode(const QString &text)
{
    return codec()->fromUnicode(text);
}

QList<QPair<QString, QByteArray>> PsionText::availableCodePages()
{
    return {
        { QStringLiteral("Cyrillic (Windows-1251)"),        QByteArrayLiteral("Windows-1251") },
        { QStringLiteral("Cyrillic (KOI8-R)"),              QByteArrayLiteral("KOI8-R") },
        { QStringLiteral("Cyrillic (ISO-8859-5)"),          QByteArrayLiteral("ISO-8859-5") },
        { QStringLiteral("Western European (Windows-1252)"),QByteArrayLiteral("Windows-1252") },
        { QStringLiteral("Western European (Latin-1)"),     QByteArrayLiteral("ISO-8859-1") },
        { QStringLiteral("Central European (Windows-1250)"),QByteArrayLiteral("Windows-1250") },
        { QStringLiteral("Greek (Windows-1253)"),           QByteArrayLiteral("Windows-1253") },
        { QStringLiteral("Turkish (Windows-1254)"),         QByteArrayLiteral("Windows-1254") },
        { QStringLiteral("Baltic (Windows-1257)"),          QByteArrayLiteral("Windows-1257") },
        { QStringLiteral("Hebrew (Windows-1255)"),          QByteArrayLiteral("Windows-1255") },
        { QStringLiteral("Arabic (Windows-1256)"),          QByteArrayLiteral("Windows-1256") },
    };
}
