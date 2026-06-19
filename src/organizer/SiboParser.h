#pragma once

#include "OrganizerEntry.h"

#include <QList>
#include <QMap>
#include <QObject>
#include <QStringList>
#include <QVector>
#include <memory>
#include <vector>

/**
 * Parser for Psion SIBO (Series 3 / SIBO OS) organizer database files.
 *
 * SIBO devices store organizer data in proprietary binary .DBF (database)
 * and agenda files.  This parser reads the binary structures and converts
 * them to OrganizerEntry objects.
 *
 * File types handled:
 *  - DATA.DBF  (contacts)
 *  - AGENDA.DBF (appointments, todos, anniversaries)
 *  - MEMO files
 *
 * Reference: plptools source, lib/rfsv16.h and historical reverse-engineering
 * documentation for the SIBO database format.
 */
class SiboParser : public QObject
{
    Q_OBJECT

public:
    enum class AgendaVariant {
        Unknown,
        Series3t,
        Series3aLike
    };

    // Schema of a Data-app (.DBF) file: the per-field on-disk types (0=word,
    // 1=long, 2=real, 3=qstr; see dbf.fmt) and the user-defined column labels.
    // Exposed so the UI can render the file's actual columns and build an editor
    // that adapts to its structure. labels may be shorter than fieldTypes.
    struct DataSchema {
        QVector<quint8> fieldTypes;
        QStringList     labels;
        bool isEmpty() const { return fieldTypes.isEmpty(); }
        int fieldCount() const { return fieldTypes.size(); }
        QString labelAt(int i) const {
            return (i >= 0 && i < labels.size() && !labels.at(i).isEmpty())
                       ? labels.at(i) : QString();
        }
    };

    explicit SiboParser(QObject *parent = nullptr);

    /**
     * Parse a SIBO database file.
     * @param filePath  Path to the local (already-downloaded) .DBF file.
     * @return List of parsed entries (caller does not own pointers).
     */
    QList<OrganizerEntry*> parse(const QString &filePath);
    /**
     * Rewrite a Data (contacts) DBF file, preserving the original's header,
     * field-information record and descriptive records and replacing only the
     * data records. @p templatePath is the freshly-downloaded original used as
     * the schema template (if empty, @p filePath is read before being
     * overwritten). A valid template is required: the field layout cannot be
     * synthesised from scratch.
     */
    bool writeContacts(const QString &filePath,
                       const QList<OrganizerEntry*> &contacts,
                       const QString &templatePath);
    /**
     * Rewrite an Agenda file, preserving the original's header and all system /
     * descriptive records and replacing only the entry records.
     * @param filePath     Destination path (overwritten).
     * @param templatePath The freshly-downloaded original agenda file used as a
     *                     structural template. Must be a valid agenda file; if
     *                     empty, @p filePath is read as the template before it is
     *                     overwritten. A valid template is required because the
     *                     mandatory descriptive records (types 9-13) cannot be
     *                     reliably synthesised from scratch.
     */
    bool writeAgenda(const QString &filePath,
                     const QList<OrganizerEntry*> &appointments,
                     const QList<OrganizerEntry*> &todos,
                     AgendaVariant variant,
                     const QString &templatePath,
                     const QMap<quint8, QString> &todoLists = {});

    QString errorString() const;
    AgendaVariant detectedAgendaVariant() const;

    /** To-do list definitions (internal code -> name) found in the last agenda parsed. */
    QMap<quint8, QString> todoLists() const { return m_todoLists; }

    /** Field schema of the last Data (.DBF) file parsed (empty for agenda files). */
    DataSchema dataSchema() const { return m_dataSchema; }

    // Build the raw Series-3a sub-records used by the editor. The repeat record's
    // associated-entry position is patched in at write time (left 0 here).
    //   repeatType: 0=daily, 1=weekly, 2=monthly-by-date, 4=annually
    //   assocType:  the entry's record type (1=timed, 2=all-day, 3=anniv, 4=todo)
    static QByteArray buildRepeatRecord(int repeatType, int interval,
                                        const QDate &endDate, int weekdayMask,
                                        const QDate &start, int assocType);
    /** 11-byte alarm part: minutes before 23:59 + sound-name qstr. */
    static QByteArray buildAlarmPart(int minutesBefore, const QString &soundName);

    /**
     * Decode an Agenda memo part (the raw bytes captured as `siboMemoRaw`,
     * starting at the length word) to plain text. The text lives in an embedded
     * Word type-8 record; this locates it and decodes it via WordReader.
     * @param encrypted  set true if the memo is password-protected (text empty).
     */
    static QString memoToText(const QByteArray &memoRaw, bool *encrypted = nullptr);

    /**
     * Rebuild an Agenda memo part from edited @p text, preserving the structural
     * components (type-1 view settings and type-9 style runs) of @p originalMemoRaw
     * where present and only replacing the type-8 text. Returns an empty array for
     * empty text (i.e. "no memo"). For an entry that had no memo, a minimal
     * default structure is synthesised. Encrypted memos cannot be rebuilt and are
     * returned unchanged.
     */
    static QByteArray buildMemo(const QString &text, const QByteArray &originalMemoRaw);

signals:
    void progressChanged(int current, int total);

private:
    std::vector<std::unique_ptr<OrganizerEntry>> m_entries;
    QString m_errorString;
    AgendaVariant m_detectedAgendaVariant{AgendaVariant::Unknown};
    QMap<quint8, QString> m_todoLists;
    DataSchema m_dataSchema;

    bool parseContacts(const QString &filePath);
    bool parseAgenda(const QString &filePath);
};
