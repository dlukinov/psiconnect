#include "WordReader.h"
#include "PsionText.h"

namespace {

// Special byte values inside a Word type-8 text record (see word.fmt).
enum : char {
    WpParagraph     = 0,    // paragraph separator
    WpHardHyphen    = 7,    // unbreakable hyphen
    WpSoftHyphen    = 14,   // soft hyphen (shown only when it breaks a line)
    WpHardSpace     = 15,   // unbreakable space
};

quint16 readU16(const QByteArray &b, int off)
{
    return static_cast<quint16>(static_cast<quint8>(b.at(off)))
         | static_cast<quint16>(static_cast<quint8>(b.at(off + 1))) << 8;
}

} // namespace

QList<WordReader::Record> WordReader::splitRecords(const QByteArray &bytes, int offset)
{
    QList<Record> records;
    int p = offset;
    while (p + 4 <= bytes.size()) {
        Record rec;
        rec.type = readU16(bytes, p);
        const int len = readU16(bytes, p + 2);
        const int dataStart = p + 4;
        if (dataStart + len > bytes.size())
            break;   // truncated record: stop rather than read past the end
        rec.data = bytes.mid(dataStart, len);
        records.append(rec);
        p = dataStart + len;
    }
    return records;
}

QString WordReader::decodeType8(const QByteArray &type8Data)
{
    // Decode the whole run through the device code page, then translate the
    // special control characters (all < 32, which every single-byte page maps to
    // the same control code point).
    const QString decoded = PsionText::decode(type8Data);
    QString out;
    out.reserve(decoded.size());
    for (QChar ch : decoded) {
        switch (ch.unicode()) {
        case WpParagraph:  out.append(QLatin1Char('\n')); break;
        case WpHardHyphen: out.append(QLatin1Char('-'));  break;
        case WpSoftHyphen: /* dropped */                  break;
        case WpHardSpace:  out.append(QLatin1Char(' '));  break;
        default:           out.append(ch);                break;
        }
    }
    return out;
}

QByteArray WordReader::encodeType8(const QString &text)
{
    QByteArray out;
    out.reserve(text.size());
    // Normalise line endings, then map newlines to paragraph separators. Plain
    // text carries no soft hyphens / hard spaces, so a simple mapping round-trips.
    QString normalized = text;
    normalized.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    for (QChar ch : normalized) {
        if (ch == QLatin1Char('\n'))
            out.append(WpParagraph);
        else
            out.append(PsionText::encode(QString(ch)));   // device code page
    }
    return out;
}

WordReader::Document WordReader::parseFile(const QByteArray &bytes)
{
    Document doc;
    static const QByteArray kSignature = QByteArrayLiteral("PSIONWPDATAFILE");
    if (!bytes.startsWith(kSignature)) {
        doc.error = QStringLiteral("Not a Psion Word file (bad signature)");
        return doc;
    }
    if (bytes.size() < 40) {
        doc.error = QStringLiteral("Truncated Word header");
        return doc;
    }

    // Header: format version word at offset 16 (1 unencrypted, 256 encrypted);
    // encryption algorithm version word at offset 18 (0 / 1).
    const quint16 encAlg = readU16(bytes, 18);
    doc.encrypted = (encAlg != 0);

    const QList<Record> records = splitRecords(bytes, 40);
    for (const Record &rec : records) {
        if (rec.type == 8) {                       // the text record
            if (!doc.encrypted)
                doc.text = decodeType8(rec.data);
            doc.valid = true;
            break;
        }
    }
    if (!doc.valid && records.isEmpty())
        doc.error = QStringLiteral("No Word records found");
    else
        doc.valid = true;
    return doc;
}
