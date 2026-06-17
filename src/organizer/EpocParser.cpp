#include "EpocParser.h"
#include "OrganizerEntry.h"

#include <QDataStream>
#include <QFile>
#include <QDebug>

// ─────────────────────────────────────────────────────────────────────────────
// EPOC CDB / Agenda binary format constants
// ─────────────────────────────────────────────────────────────────────────────
// EPOC uses a 64-bit time base: microseconds since 1 Jan AD 0 (Gregorian)
// Offset from Unix epoch (seconds since 1 Jan 1970):
static constexpr qint64 EPOC_EPOCH_OFFSET_S = 62167219200LL; // seconds

static QDateTime epocTimeToDateTime(quint64 epocMicroseconds)
{
    // Convert to seconds from EPOC epoch, then subtract offset from Unix epoch
    const qint64 seconds = static_cast<qint64>(epocMicroseconds / 1000000ULL);
    const qint64 unixSec = seconds - EPOC_EPOCH_OFFSET_S;
    return QDateTime::fromSecsSinceEpoch(unixSec, Qt::UTC);
}

static quint64 dateTimeToEpocMicros(const QDateTime &dt)
{
    const QDateTime utc = dt.isValid() ? dt.toUTC() : QDateTime::currentDateTimeUtc();
    const qint64 unixSec = utc.toSecsSinceEpoch();
    const qint64 epocSec = unixSec + EPOC_EPOCH_OFFSET_S;
    if (epocSec < 0) return 0;
    return static_cast<quint64>(epocSec) * 1000000ULL
           + static_cast<quint64>(qMax(0, utc.time().msec())) * 1000ULL;
}

static void appendUtf16Le(QByteArray &out, const QString &value)
{
    QByteArray raw(reinterpret_cast<const char*>(value.utf16()), value.size() * 2);
    out.append(raw);
}

static constexpr quint32 EPOC_CDB_MAGIC = 0x10000037U;

EpocParser::EpocParser(QObject *parent)
    : QObject(parent)
{}

QList<OrganizerEntry*> EpocParser::parse(const QString &filePath)
{
    m_entries.clear();
    m_errorString.clear();

    const QString lower = filePath.toLower();
    bool ok = false;

    if (lower.contains(QLatin1String("contacts")))
        ok = parseContactsDb(filePath);
    else if (lower.contains(QLatin1String("agenda")) || lower.contains(QLatin1String("calendar")))
        ok = parseAgenda(filePath);
    else {
        m_errorString = tr("Unknown EPOC file type: %1").arg(filePath);
        return {};
    }

    if (!ok) return {};

    QList<OrganizerEntry*> result;
    for (const auto &e : m_entries)
        result.append(e.get());
    return result;
}

QString EpocParser::errorString() const { return m_errorString; }

bool EpocParser::writeContactsDb(const QString &filePath,
                                 const QList<OrganizerEntry*> &contacts)
{
    m_errorString.clear();

    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        m_errorString = tr("Cannot write %1: %2").arg(filePath, f.errorString());
        return false;
    }

    QDataStream ds(&f);
    ds.setByteOrder(QDataStream::LittleEndian);

    QByteArray records;
    quint32 recordCount = 0;

    for (OrganizerEntry *entry : contacts) {
        if (!entry || entry->type() != OrganizerEntry::Type::Contact) continue;

        QByteArray rec;
        auto appendField = [&rec](quint8 tag, const QString &value) {
            if (value.isEmpty()) return;
            QByteArray payload;
            appendUtf16Le(payload, value);
            rec.append(static_cast<char>(tag));
            const quint16 len = static_cast<quint16>(qMin(payload.size(), 0xFFFF));
            rec.append(static_cast<char>(len & 0xFF));
            rec.append(static_cast<char>((len >> 8) & 0xFF));
            rec.append(payload.left(len));
        };

        appendField(0x01, entry->field(QStringLiteral("lastName")).toString());
        appendField(0x02, entry->field(QStringLiteral("firstName")).toString());
        appendField(0x06, entry->field(QStringLiteral("phone")).toString());
        appendField(0x0E, entry->field(QStringLiteral("email")).toString());

        ds.device()->seek(ds.device()->size());
        if (rec.isEmpty()) {
            continue;
        }

        const quint32 recLen = static_cast<quint32>(rec.size());
        records.append(reinterpret_cast<const char*>(&recLen), sizeof(recLen));
        records.append(rec);
        ++recordCount;
    }

    ds << static_cast<quint32>(EPOC_CDB_MAGIC);
    ds << recordCount;
    if (f.write(records) != records.size()) {
        m_errorString = tr("Failed to write complete contacts DB %1").arg(filePath);
        return false;
    }

    return true;
}

bool EpocParser::writeAgenda(const QString &filePath,
                             const QList<OrganizerEntry*> &appointments,
                             const QList<OrganizerEntry*> &todos)
{
    m_errorString.clear();

    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        m_errorString = tr("Cannot write %1: %2").arg(filePath, f.errorString());
        return false;
    }

    QDataStream ds(&f);
    ds.setByteOrder(QDataStream::LittleEndian);

    QByteArray records;
    quint32 recordCount = 0;

    for (OrganizerEntry *entry : appointments) {
        if (!entry) continue;
        if (entry->type() != OrganizerEntry::Type::Appointment
            && entry->type() != OrganizerEntry::Type::Anniversary) {
            continue;
        }

        QByteArray rec;
        QDataStream rs(&rec, QIODevice::WriteOnly);
        rs.setByteOrder(QDataStream::LittleEndian);

        const QDateTime start = entry->startDateTime().isValid()
                                ? entry->startDateTime()
                                : QDateTime::currentDateTimeUtc();
        const QDateTime end = entry->endDateTime().isValid()
                              ? entry->endDateTime()
                              : start.addSecs(1800);

        rs << static_cast<quint64>(dateTimeToEpocMicros(start));
        rs << static_cast<quint64>(dateTimeToEpocMicros(end));

        const QString summary = entry->summary();
        const quint16 sumLen = static_cast<quint16>(qMin(summary.size(), 0xFFFF));
        rs << sumLen;
        appendUtf16Le(rec, summary.left(sumLen));

        const quint8 entryType = 0x01;
        const quint32 recLen = static_cast<quint32>(rec.size());
        records.append(static_cast<char>(entryType));
        records.append(reinterpret_cast<const char*>(&recLen), sizeof(recLen));
        records.append(rec);
        ++recordCount;
    }

    for (OrganizerEntry *entry : todos) {
        if (!entry || entry->type() != OrganizerEntry::Type::Todo) continue;

        QByteArray rec;
        QDataStream rs(&rec, QIODevice::WriteOnly);
        rs.setByteOrder(QDataStream::LittleEndian);

        const int prio = entry->field(QStringLiteral("priority")).toInt();
        const bool done = entry->field(QStringLiteral("completed")).toBool();
        rs << static_cast<quint8>(qBound(0, prio, 9));
        rs << static_cast<quint8>(done ? 1 : 0);

        const QString summary = entry->summary();
        const quint16 sumLen = static_cast<quint16>(qMin(summary.size(), 0xFFFF));
        rs << sumLen;
        appendUtf16Le(rec, summary.left(sumLen));

        const quint8 entryType = 0x04;
        const quint32 recLen = static_cast<quint32>(rec.size());
        records.append(static_cast<char>(entryType));
        records.append(reinterpret_cast<const char*>(&recLen), sizeof(recLen));
        records.append(rec);
        ++recordCount;
    }

    QByteArray header(32, '\0');
    if (f.write(header) != header.size()) {
        m_errorString = tr("Failed to write agenda header to %1").arg(filePath);
        return false;
    }

    ds << recordCount;
    if (f.write(records) != records.size()) {
        m_errorString = tr("Failed to write complete agenda file %1").arg(filePath);
        return false;
    }

    return true;
}

bool EpocParser::parseContactsDb(const QString &filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        m_errorString = tr("Cannot open %1: %2").arg(filePath, f.errorString());
        return false;
    }

    QDataStream ds(&f);
    ds.setByteOrder(QDataStream::LittleEndian);

    quint32 magic = 0;
    ds >> magic;
    if (magic != EPOC_CDB_MAGIC) {
        qDebug() << "EpocParser: unexpected magic" << Qt::hex << magic
                 << "(expected" << EPOC_CDB_MAGIC << ") - continuing anyway";
    }

    quint32 recordCount = 0;
    ds >> recordCount;

    emit progressChanged(0, static_cast<int>(recordCount));

    for (quint32 i = 0; i < recordCount; ++i) {
        quint32 recLen = 0;
        ds >> recLen;
        if (ds.status() != QDataStream::Ok || recLen == 0) break;

        const QByteArray recData = f.read(recLen);
        if (static_cast<quint32>(recData.size()) < recLen) break;

        auto *contact = new ContactEntry();

        // EPOC CDB stores fields as type-tag + length-prefixed UTF-16LE strings
        QDataStream rs(recData);
        rs.setByteOrder(QDataStream::LittleEndian);
        while (!rs.atEnd()) {
            quint8  tag     = 0;
            quint16 fieldLen = 0;
            rs >> tag >> fieldLen;
            if (rs.status() != QDataStream::Ok) break;
            const QByteArray raw = recData.mid(static_cast<int>(rs.device()->pos()), fieldLen);
            rs.device()->seek(rs.device()->pos() + fieldLen);
            const QString val = QString::fromUtf16(
                reinterpret_cast<const char16_t*>(raw.constData()), fieldLen / 2);
            switch (tag) {
            case 0x01: contact->setLastName(val);  break;
            case 0x02: contact->setFirstName(val); break;
            case 0x06: contact->setPhone(val);     break;
            case 0x0E: contact->setEmail(val);     break;
            default: break;
            }
        }

        m_entries.push_back(std::unique_ptr<OrganizerEntry>(contact));
        emit progressChanged(static_cast<int>(i + 1), static_cast<int>(recordCount));
    }

    return true;
}

bool EpocParser::parseAgenda(const QString &filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        m_errorString = tr("Cannot open %1: %2").arg(filePath, f.errorString());
        return false;
    }

    QDataStream ds(&f);
    ds.setByteOrder(QDataStream::LittleEndian);

    // Skip EPOC agenda file header (32 bytes)
    f.seek(32);

    quint32 recordCount = 0;
    ds >> recordCount;
    emit progressChanged(0, static_cast<int>(recordCount));

    for (quint32 i = 0; i < recordCount; ++i) {
        quint8  entryType = 0;
        quint32 recLen    = 0;
        ds >> entryType >> recLen;
        if (ds.status() != QDataStream::Ok) break;

        const QByteArray recData = f.read(recLen);
        if (static_cast<quint32>(recData.size()) < recLen) break;

        QDataStream rs(recData);
        rs.setByteOrder(QDataStream::LittleEndian);

        if (entryType == 0x01 || entryType == 0x02) {
            // Appointment / event
            auto *appt = new AppointmentEntry();
            quint64 startMicros = 0, endMicros = 0;
            rs >> startMicros >> endMicros;
            appt->setStartDateTime(epocTimeToDateTime(startMicros));
            appt->setEndDateTime(epocTimeToDateTime(endMicros));

            quint16 sumLen = 0;
            rs >> sumLen;
            const QByteArray sumRaw = recData.mid(static_cast<int>(rs.device()->pos()), sumLen * 2);
            appt->setSummary(QString::fromUtf16(
                reinterpret_cast<const char16_t*>(sumRaw.constData()), sumLen));
            m_entries.push_back(std::unique_ptr<OrganizerEntry>(appt));
        } else if (entryType == 0x04) {
            // Todo
            auto *todo = new TodoEntry();
            quint8 priority = 0, done = 0;
            rs >> priority >> done;
            todo->setPriority(priority);
            todo->setCompleted(done != 0);
            quint16 sumLen = 0;
            rs >> sumLen;
            const QByteArray sumRaw = recData.mid(static_cast<int>(rs.device()->pos()), sumLen * 2);
            todo->setSummary(QString::fromUtf16(
                reinterpret_cast<const char16_t*>(sumRaw.constData()), sumLen));
            m_entries.push_back(std::unique_ptr<OrganizerEntry>(todo));
        }

        emit progressChanged(static_cast<int>(i + 1), static_cast<int>(recordCount));
    }

    return true;
}
