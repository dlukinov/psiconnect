#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

class OrganizerEntry;

/**
 * Maps a Data-app (.DBF) file's columns to/from vCard fields so contacts can be
 * exchanged with external apps regardless of the file's (user-defined) schema.
 *
 * A Psion Data file has no fixed contact layout, so there is no single right way
 * to turn a record into a vCard. Instead we keep a mapping from each supported
 * vCard field to a column index (-1 = unmapped), auto-guessed from the column
 * labels and adjustable by the user. Export reads each record's decoded field
 * values ("siboDataValues"); import builds new records writing those same values.
 */
class VCardMapper
{
public:
    // Supported vCard fields (the column each maps to is configurable).
    enum Field {
        FullName = 0,   // FN / N (single "Name" column)
        LastName,       // N family
        FirstName,      // N given
        Phone,          // TEL
        Email,          // EMAIL
        Company,        // ORG
        Address,        // ADR
        Notes,          // NOTE
        FieldCount
    };

    /** Human-readable label for a field (e.g. "Last name"). */
    static QString fieldLabel(Field f);

    // Field index -> Data column index (-1 = not mapped).
    using Mapping = QHash<int, int>;

    /** Best-effort mapping guessed from the column labels (case-insensitive). */
    static Mapping autoMap(const QStringList &labels);

    static QString serialize(const Mapping &m);
    static Mapping deserialize(const QString &json);

    /**
     * Write the given contact entries to a vCard 3.0 file using @p map, reading
     * each entry's "siboDataValues". Returns false (and sets *error) on failure.
     */
    static bool exportVcf(const QList<OrganizerEntry*> &contacts, const Mapping &map,
                          const QString &filePath, QString *error);

    /**
     * Parse a vCard file into newly-allocated ContactEntry objects, filling each
     * one's "siboDataValues" (sized to @p columnCount) per @p map. Caller owns the
     * returned entries. Returns an empty list (and sets *error) on failure.
     */
    static QList<OrganizerEntry*> importVcf(const QString &filePath, const Mapping &map,
                                            int columnCount, QString *error,
                                            const QByteArray &sourceCodec = "UTF-8");
};
