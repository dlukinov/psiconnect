#pragma once

#include "OrganizerEntry.h"

#include <QList>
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
    bool writeAgenda(const QString &filePath,
                     const QList<OrganizerEntry*> &appointments,
                     const QList<OrganizerEntry*> &todos,
                     AgendaVariant variant);

    QString errorString() const;
    AgendaVariant detectedAgendaVariant() const;

signals:
    void progressChanged(int current, int total);

private:
    std::vector<std::unique_ptr<OrganizerEntry>> m_entries;
    QString m_errorString;
    AgendaVariant m_detectedAgendaVariant{AgendaVariant::Unknown};

    bool parseContacts(const QString &filePath);
    bool parseAgenda(const QString &filePath);
};
