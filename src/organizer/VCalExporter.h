#pragma once

#include <QObject>
#include <QList>

class OrganizerEntry;

/**
 * Exports a list of OrganizerEntry objects to vCalendar 1.0 / iCalendar 2.0 format.
 *
 * - Appointments and Anniversaries → VEVENT
 * - Todos                          → VTODO
 * - Contacts are exported via VCard (separate method)
 */
class VCalExporter : public QObject
{
    Q_OBJECT

public:
    explicit VCalExporter(QObject *parent = nullptr);

    /**
     * Export entries to an iCalendar (.ics) file.
     * @return true on success.
     */
    bool exportToIcs(const QList<OrganizerEntry*> &entries, const QString &filePath);

    /**
     * Export contact entries to a vCard 3.0 (.vcf) file.
     * @return true on success.
     */
    bool exportToVcf(const QList<OrganizerEntry*> &entries, const QString &filePath);

    /**
     * Parse the VEVENT / VTODO blocks of an iCalendar (.ics) file into new
     * OrganizerEntry objects (appointments / anniversaries / to-dos). The caller
     * owns the returned pointers. Returns an empty list on error.
     */
    QList<OrganizerEntry*> importFromIcs(const QString &filePath,
                                         const QByteArray &sourceCodec = "UTF-8");

    QString errorString() const;

private:
    QString m_errorString;

    QString entryToVEvent(const OrganizerEntry *entry) const;
    QString entryToVTodo(const OrganizerEntry *entry)  const;
    QString entryToVCard(const OrganizerEntry *entry)  const;

    static QString foldLine(const QString &line);
    static QString icsDateTime(const QDateTime &dt);
};
