#pragma once

#include "OrganizerEntry.h"

#include <QList>
#include <QObject>
#include <memory>
#include <vector>

/**
 * Parser for Psion EPOC (Series 5 / EPOC OS) organizer database files.
 *
 * EPOC devices store organizer data in CDB (Contacts DataBase) and
 * Agenda files with a more structured binary format than SIBO.
 *
 * File types handled:
 *  - Contacts.cdb   (contact database)
 *  - Agenda         (calendar entries, todos)
 */
class EpocParser : public QObject
{
    Q_OBJECT

public:
    explicit EpocParser(QObject *parent = nullptr);

    /**
     * Parse an EPOC organizer database file.
     * @param filePath  Path to the local (already-downloaded) file.
     */
    QList<OrganizerEntry*> parse(const QString &filePath);
    bool writeContactsDb(const QString &filePath,
                         const QList<OrganizerEntry*> &contacts);
    bool writeAgenda(const QString &filePath,
                     const QList<OrganizerEntry*> &appointments,
                     const QList<OrganizerEntry*> &todos);

    QString errorString() const;

signals:
    void progressChanged(int current, int total);

private:
    std::vector<std::unique_ptr<OrganizerEntry>> m_entries;
    QString m_errorString;

    bool parseContactsDb(const QString &filePath);
    bool parseAgenda(const QString &filePath);
};
