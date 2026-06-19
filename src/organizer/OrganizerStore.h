#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QtSql/QSqlDatabase>

class OrganizerEntry;

/**
 * Per-profile local persistence for organizer data, backed by SQLite.
 *
 * Each PdaProfile owns its own database file (organizer.db in the profile's
 * vault), so organizer data is scoped to a single device — exactly matching the
 * sync model. The store holds the three entry kinds (contacts, appointments /
 * anniversaries, to-dos) plus the "last pushed" sync snapshot.
 *
 * Entries are returned as newly-allocated OrganizerEntry objects; ownership
 * follows the same convention as the rest of the organizer code (the models hold
 * raw pointers).
 */
class OrganizerStore
{
public:
    OrganizerStore();
    ~OrganizerStore();

    OrganizerStore(const OrganizerStore &) = delete;
    OrganizerStore &operator=(const OrganizerStore &) = delete;

    /** Open (creating if needed) the database at dbPath. Returns false on error. */
    bool open(const QString &dbPath);
    void close();
    bool isOpen() const;
    /** Path of the currently-open database (empty if closed). */
    QString databasePath() const;

    QString errorString() const { return m_error; }

    // Contacts are stored per Data file (a device may hold several \DAT\*.DBF
    // databases, each with its own schema and sync tie), so the contact-related
    // operations are scoped by the selected Data file's device path. Agenda
    // entries (appointments / to-dos) are device-wide and stored unscoped (an
    // empty data-file key). @p dataFile is the selected Data file's remote path.

    /** Agenda entries (unscoped) plus the contacts belonging to @p dataFile. */
    QList<OrganizerEntry*> loadEntries(const QString &dataFile) const;

    /**
     * Replace the agenda entries and the contacts of @p dataFile with @p entries
     * (in one transaction). Contacts tied to *other* Data files are left intact.
     */
    bool saveEntries(const QList<OrganizerEntry*> &entries, const QString &dataFile);

    /**
     * Last-pushed sync base: identity key -> content fingerprint of each entry
     * pushed at the previous sync. Used by the 3-way merge to detect which side
     * (app or device) actually changed an entry. Scoped like the entries: agenda
     * keys are unscoped, contact keys belong to @p dataFile.
     */
    QHash<QString, QString> loadSyncBase(const QString &dataFile) const;
    bool saveSyncBase(const QHash<QString, QString> &base, const QString &dataFile);

    /** Small key/value settings (e.g. the selected Data file path). */
    QString setting(const QString &key, const QString &defaultValue = QString()) const;
    bool setSetting(const QString &key, const QString &value);

    /** Device paths of the Data files we hold stored contacts for (offline picker). */
    QStringList knownDataFiles() const;

private:
    bool ensureSchema();

    QSqlDatabase m_db;
    QString m_connName;
    mutable QString m_error;
};
