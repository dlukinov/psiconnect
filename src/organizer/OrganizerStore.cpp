#include "OrganizerStore.h"
#include "OrganizerEntry.h"

#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QVariant>
#include <QtSql/QSqlError>
#include <QtSql/QSqlQuery>

#include <atomic>

namespace {

QByteArray serializeFields(const QVariantMap &fields)
{
    QByteArray blob;
    QDataStream s(&blob, QIODevice::WriteOnly);
    s.setVersion(QDataStream::Qt_5_12);
    s << fields;
    return blob;
}

QVariantMap deserializeFields(const QByteArray &blob)
{
    QVariantMap fields;
    QDataStream s(blob);
    s.setVersion(QDataStream::Qt_5_12);
    s >> fields;
    return fields;
}

OrganizerEntry *makeEntry(OrganizerEntry::Type type)
{
    switch (type) {
    case OrganizerEntry::Type::Contact:     return new ContactEntry();
    case OrganizerEntry::Type::Appointment: return new AppointmentEntry();
    case OrganizerEntry::Type::Anniversary: return new AnniversaryEntry();
    case OrganizerEntry::Type::Todo:        return new TodoEntry();
    default:                                return nullptr;
    }
}

QString isoOrEmpty(const QDateTime &dt)
{
    return dt.isValid() ? dt.toString(Qt::ISODate) : QString();
}

} // namespace

OrganizerStore::OrganizerStore()
{
    static std::atomic<unsigned> counter{0};
    m_connName = QStringLiteral("organizer-store-%1").arg(counter.fetch_add(1));
}

OrganizerStore::~OrganizerStore()
{
    close();
}

bool OrganizerStore::open(const QString &dbPath)
{
    close();

    QFileInfo(dbPath).absoluteDir().mkpath(QStringLiteral("."));

    m_db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connName);
    m_db.setDatabaseName(dbPath);
    if (!m_db.open()) {
        m_error = m_db.lastError().text();
        QSqlDatabase::removeDatabase(m_connName);
        return false;
    }
    if (!ensureSchema()) {
        close();
        return false;
    }
    return true;
}

void OrganizerStore::close()
{
    if (m_db.isOpen())
        m_db.close();
    m_db = QSqlDatabase();
    if (QSqlDatabase::contains(m_connName))
        QSqlDatabase::removeDatabase(m_connName);
}

bool OrganizerStore::isOpen() const
{
    return m_db.isOpen();
}

QString OrganizerStore::databasePath() const
{
    return m_db.isOpen() ? m_db.databaseName() : QString();
}

bool OrganizerStore::ensureSchema()
{
    QSqlQuery q(m_db);
    const char *ddl[] = {
        "CREATE TABLE IF NOT EXISTS entries ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  type TEXT NOT NULL,"
        "  summary TEXT,"
        "  description TEXT,"
        "  start_dt TEXT,"
        "  end_dt TEXT,"
        "  fields BLOB)",
        "CREATE TABLE IF NOT EXISTS sync_keys (key TEXT, fingerprint TEXT)",
        "CREATE TABLE IF NOT EXISTS settings (key TEXT PRIMARY KEY, value TEXT)",
    };
    for (const char *stmt : ddl) {
        if (!q.exec(QString::fromLatin1(stmt))) {
            m_error = q.lastError().text();
            return false;
        }
    }
    // Migrate databases created before the 3-way merge, whose sync_keys table has
    // no fingerprint column. Best-effort: the sync base is a regenerable cache, so
    // a failure here (e.g. column already present) is harmless.
    q.exec(QStringLiteral("ALTER TABLE sync_keys ADD COLUMN fingerprint TEXT"));
    // Migrate to per-Data-file scoping: contacts and their sync base carry the
    // owning Data file's path (empty for agenda entries). Best-effort ALTERs.
    q.exec(QStringLiteral("ALTER TABLE entries ADD COLUMN data_file TEXT DEFAULT ''"));
    q.exec(QStringLiteral("ALTER TABLE sync_keys ADD COLUMN data_file TEXT DEFAULT ''"));
    return true;
}

QList<OrganizerEntry*> OrganizerStore::loadEntries(const QString &dataFile) const
{
    QList<OrganizerEntry*> out;
    if (!m_db.isOpen()) return out;

    // Agenda entries are unscoped (data_file ''); contacts belong to one Data
    // file. Return the agenda plus only the selected Data file's contacts.
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
            "SELECT type, summary, description, start_dt, end_dt, fields "
            "FROM entries WHERE data_file IS NULL OR data_file = '' OR data_file = ? "
            "ORDER BY id"));
    q.addBindValue(dataFile);
    if (!q.exec()) {
        m_error = q.lastError().text();
        return out;
    }

    while (q.next()) {
        const OrganizerEntry::Type type = OrganizerEntry::typeFromString(q.value(0).toString());
        OrganizerEntry *e = makeEntry(type);
        if (!e) continue;

        e->setSummary(q.value(1).toString());
        e->setDescription(q.value(2).toString());
        const QDateTime start = QDateTime::fromString(q.value(3).toString(), Qt::ISODate);
        const QDateTime end   = QDateTime::fromString(q.value(4).toString(), Qt::ISODate);
        if (start.isValid()) e->setStartDateTime(start);
        if (end.isValid())   e->setEndDateTime(end);

        const QVariantMap fields = deserializeFields(q.value(5).toByteArray());
        for (auto it = fields.constBegin(); it != fields.constEnd(); ++it)
            e->setField(it.key(), it.value());

        out.append(e);
    }
    return out;
}

bool OrganizerStore::saveEntries(const QList<OrganizerEntry*> &entries, const QString &dataFile)
{
    if (!m_db.isOpen()) return false;

    if (!m_db.transaction()) {
        m_error = m_db.lastError().text();
        return false;
    }

    // Replace the agenda entries and only this Data file's contacts; contacts
    // belonging to other Data files stay untouched.
    QSqlQuery del(m_db);
    del.prepare(QStringLiteral(
        "DELETE FROM entries WHERE data_file IS NULL OR data_file = '' OR data_file = ?"));
    del.addBindValue(dataFile);
    if (!del.exec()) {
        m_error = del.lastError().text();
        m_db.rollback();
        return false;
    }

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO entries (type, summary, description, start_dt, end_dt, fields, data_file) "
        "VALUES (?, ?, ?, ?, ?, ?, ?)"));
    for (const OrganizerEntry *e : entries) {
        if (!e) continue;
        const bool isContact = e->type() == OrganizerEntry::Type::Contact;
        q.addBindValue(OrganizerEntry::typeToString(e->type()));
        q.addBindValue(e->summary());
        q.addBindValue(e->description());
        q.addBindValue(isoOrEmpty(e->startDateTime()));
        q.addBindValue(isoOrEmpty(e->endDateTime()));
        q.addBindValue(serializeFields(e->fields()));
        // Use a non-null empty string for unscoped (agenda) entries — QString()
        // would bind as SQL NULL, which the '' filters above would never match.
        q.addBindValue(isContact ? dataFile : QStringLiteral(""));
        if (!q.exec()) {
            m_error = q.lastError().text();
            m_db.rollback();
            return false;
        }
    }

    if (!m_db.commit()) {
        m_error = m_db.lastError().text();
        m_db.rollback();
        return false;
    }
    return true;
}

// Contact identity keys begin with "contact|" (see entryIdentityKey); every
// other key is an agenda entry. Contacts are scoped to their Data file, agenda
// keys are unscoped.
static bool isContactKey(const QString &key)
{
    return key.startsWith(QLatin1String("contact|"));
}

QHash<QString, QString> OrganizerStore::loadSyncBase(const QString &dataFile) const
{
    QHash<QString, QString> base;
    if (!m_db.isOpen()) return base;
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "SELECT key, fingerprint FROM sync_keys "
        "WHERE data_file IS NULL OR data_file = '' OR data_file = ?"));
    q.addBindValue(dataFile);
    if (q.exec()) {
        while (q.next())
            base.insert(q.value(0).toString(), q.value(1).toString());
    }
    return base;
}

bool OrganizerStore::saveSyncBase(const QHash<QString, QString> &base, const QString &dataFile)
{
    if (!m_db.isOpen()) return false;
    if (!m_db.transaction()) {
        m_error = m_db.lastError().text();
        return false;
    }
    QSqlQuery del(m_db);
    del.prepare(QStringLiteral(
        "DELETE FROM sync_keys WHERE data_file IS NULL OR data_file = '' OR data_file = ?"));
    del.addBindValue(dataFile);
    if (!del.exec()) {
        m_error = del.lastError().text();
        m_db.rollback();
        return false;
    }
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("INSERT INTO sync_keys (key, fingerprint, data_file) VALUES (?, ?, ?)"));
    for (auto it = base.constBegin(); it != base.constEnd(); ++it) {
        q.addBindValue(it.key());
        q.addBindValue(it.value());
        // Non-null empty for agenda keys (see saveEntries) so the '' filter matches.
        q.addBindValue(isContactKey(it.key()) ? dataFile : QStringLiteral(""));
        if (!q.exec()) {
            m_error = q.lastError().text();
            m_db.rollback();
            return false;
        }
    }
    if (!m_db.commit()) {
        m_error = m_db.lastError().text();
        m_db.rollback();
        return false;
    }
    return true;
}

QString OrganizerStore::setting(const QString &key, const QString &defaultValue) const
{
    if (!m_db.isOpen()) return defaultValue;
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT value FROM settings WHERE key = ?"));
    q.addBindValue(key);
    if (q.exec() && q.next())
        return q.value(0).toString();
    return defaultValue;
}

bool OrganizerStore::setSetting(const QString &key, const QString &value)
{
    if (!m_db.isOpen()) return false;
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("INSERT OR REPLACE INTO settings (key, value) VALUES (?, ?)"));
    q.addBindValue(key);
    q.addBindValue(value);
    if (!q.exec()) {
        m_error = q.lastError().text();
        return false;
    }
    return true;
}

QStringList OrganizerStore::knownDataFiles() const
{
    QStringList files;
    if (!m_db.isOpen()) return files;
    QSqlQuery q(m_db);
    if (q.exec(QStringLiteral("SELECT DISTINCT data_file FROM entries "
                              "WHERE data_file IS NOT NULL AND data_file != '' "
                              "ORDER BY data_file"))) {
        while (q.next())
            files << q.value(0).toString();
    }
    return files;
}
