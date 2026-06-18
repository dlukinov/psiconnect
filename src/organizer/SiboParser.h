#pragma once

#include "OrganizerEntry.h"

#include <QList>
#include <QMap>
#include <QObject>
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
                     const QString &templatePath);

    QString errorString() const;
    AgendaVariant detectedAgendaVariant() const;

    /** To-do list definitions (internal code -> name) found in the last agenda parsed. */
    QMap<quint8, QString> todoLists() const { return m_todoLists; }

signals:
    void progressChanged(int current, int total);

private:
    std::vector<std::unique_ptr<OrganizerEntry>> m_entries;
    QString m_errorString;
    AgendaVariant m_detectedAgendaVariant{AgendaVariant::Unknown};
    QMap<quint8, QString> m_todoLists;

    bool parseContacts(const QString &filePath);
    bool parseAgenda(const QString &filePath);
};
