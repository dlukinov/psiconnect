#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

/**
 * Reader for the Psion SIBO Word file format (see docs/Psionics/word.fmt).
 *
 * A Word file begins with a "PSIONWPDATAFILE" header followed by a sequence of
 * type/length records (types 1-9). The actual text lives in the single type-8
 * record; type-9 carries its style runs. This class understands the container
 * and, crucially, the type-8 text encoding, where a handful of byte values have
 * special meaning (paragraph break, hard/soft hyphen, hard space).
 *
 * It is deliberately standalone: besides standalone Word documents, the same
 * type-8 text encoding is embedded inside Agenda memo parts, and the planned
 * Microsoft Word converter will reuse the document parsing here.
 */
class WordReader
{
public:
    // A raw container record: a type word, a length word, and the data portion.
    struct Record {
        quint16 type = 0;
        QByteArray data;
    };

    struct Document {
        bool valid = false;       // header recognised and records well-formed
        bool encrypted = false;   // password-protected (text not decoded)
        QString text;             // decoded plain text of the type-8 record
        QString error;
    };

    /** Parse a complete Psion Word file (must start with "PSIONWPDATAFILE"). */
    static Document parseFile(const QByteArray &bytes);

    /**
     * Split a record stream (type/length/data, repeated) starting at @p offset
     * into raw records. Used for both standalone files and embedded streams.
     */
    static QList<Record> splitRecords(const QByteArray &bytes, int offset);

    /**
     * Decode a type-8 record's data portion (no type/length header) into plain
     * text. The special control bytes are translated:
     *    0  -> paragraph separator  (newline)
     *    7  -> unbreakable hyphen   ('-')
     *    14 -> soft hyphen          (dropped; only shown when breaking a line)
     *    15 -> unbreakable space    (space)
     */
    static QString decodeType8(const QByteArray &type8Data);

    /** Inverse of decodeType8: plain text -> type-8 record data portion. */
    static QByteArray encodeType8(const QString &text);
};
