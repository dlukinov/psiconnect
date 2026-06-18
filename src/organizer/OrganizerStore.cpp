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
        "CREATE TABLE IF NOT EXISTS sync_keys (key TEXT)",
    };
    for (const char *stmt : ddl) {
        if (!q.exec(QString::fromLatin1(stmt))) {
            m_error = q.lastError().text();
            return false;
        }
    }
    return true;
}

QList<OrganizerEntry*> OrganizerStore::loadEntries() const
{
    QList<OrganizerEntry*> out;
    if (!m_db.isOpen()) return out;

    QSqlQuery q(m_db);
    if (!q.exec(QStringLiteral(
            "SELECT type, summary, description, start_dt, end_dt, fields "
            "FROM entries ORDER BY id"))) {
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

bool OrganizerStore::saveEntries(const QList<OrganizerEntry*> &entries)
{
    if (!m_db.isOpen()) return false;

    if (!m_db.transaction()) {
        m_error = m_db.lastError().text();
        return false;
    }

    QSqlQuery q(m_db);
    if (!q.exec(QStringLiteral("DELETE FROM entries"))) {
        m_error = q.lastError().text();
        m_db.rollback();
        return false;
    }

    q.prepare(QStringLiteral(
        "INSERT INTO entries (type, summary, description, start_dt, end_dt, fields) "
        "VALUES (?, ?, ?, ?, ?, ?)"));
    for (const OrganizerEntry *e : entries) {
        if (!e) continue;
        q.addBindValue(OrganizerEntry::typeToString(e->type()));
        q.addBindValue(e->summary());
        q.addBindValue(e->description());
        q.addBindValue(isoOrEmpty(e->startDateTime()));
        q.addBindValue(isoOrEmpty(e->endDateTime()));
        q.addBindValue(serializeFields(e->fields()));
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

QSet<QString> OrganizerStore::loadSyncKeys() const
{
    QSet<QString> keys;
    if (!m_db.isOpen()) return keys;
    QSqlQuery q(m_db);
    if (q.exec(QStringLiteral("SELECT key FROM sync_keys"))) {
        while (q.next())
            keys.insert(q.value(0).toString());
    }
    return keys;
}

bool OrganizerStore::saveSyncKeys(const QSet<QString> &keys)
{
    if (!m_db.isOpen()) return false;
    if (!m_db.transaction()) {
        m_error = m_db.lastError().text();
        return false;
    }
    QSqlQuery q(m_db);
    if (!q.exec(QStringLiteral("DELETE FROM sync_keys"))) {
        m_error = q.lastError().text();
        m_db.rollback();
        return false;
    }
    q.prepare(QStringLiteral("INSERT INTO sync_keys (key) VALUES (?)"));
    for (const QString &k : keys) {
        q.addBindValue(k);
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
