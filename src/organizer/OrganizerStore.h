#pragma once

#include <QList>
#include <QSet>
#include <QString>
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

    QString errorString() const { return m_error; }

    /** All stored entries (any kind), newly allocated. */
    QList<OrganizerEntry*> loadEntries() const;

    /** Replace all stored entries with the given set (in one transaction). */
    bool saveEntries(const QList<OrganizerEntry*> &entries);

    /** Last-pushed identity keys used by the sync merge. */
    QSet<QString> loadSyncKeys() const;
    bool saveSyncKeys(const QSet<QString> &keys);

private:
    bool ensureSchema();

    QSqlDatabase m_db;
    QString m_connName;
    mutable QString m_error;
};
