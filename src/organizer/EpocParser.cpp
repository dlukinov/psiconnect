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
    else if (lower.contains(QLatin1String("agenda")))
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
