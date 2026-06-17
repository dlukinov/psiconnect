#include "SiboParser.h"
#include "OrganizerEntry.h"

#include <QDataStream>
#include <QFile>
#include <QDebug>

// ─────────────────────────────────────────────────────────────────────────────
// SIBO DBF binary format constants
// (Based on reverse-engineering documentation and plptools source)
// ─────────────────────────────────────────────────────────────────────────────

static constexpr quint16 SIBO_DBF_MAGIC = 0x1000;

SiboParser::SiboParser(QObject *parent)
    : QObject(parent)
{}

QList<OrganizerEntry*> SiboParser::parse(const QString &filePath)
{
    m_entries.clear();
    m_errorString.clear();

    const QString lower = filePath.toLower();
    bool ok = false;

    if (lower.endsWith(QLatin1String("data.dbf")))
        ok = parseContacts(filePath);
    else if (lower.endsWith(QLatin1String("agenda.dbf")))
        ok = parseAgenda(filePath);
    else {
        m_errorString = tr("Unknown SIBO file type: %1").arg(filePath);
        return {};
    }

    if (!ok) return {};

    QList<OrganizerEntry*> result;
    for (const auto &e : m_entries)
        result.append(e.get());
    return result;
}

QString SiboParser::errorString() const { return m_errorString; }

bool SiboParser::parseContacts(const QString &filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        m_errorString = tr("Cannot open %1: %2").arg(filePath, f.errorString());
        return false;
    }

    QDataStream ds(&f);
    ds.setByteOrder(QDataStream::LittleEndian);

    // Read DBF header
    quint16 magic = 0;
    ds >> magic;
    if (magic != SIBO_DBF_MAGIC) {
        m_errorString = tr("Invalid SIBO DBF magic in %1").arg(filePath);
        return false;
    }

    quint16 recordCount = 0;
    ds >> recordCount;

    emit progressChanged(0, recordCount);

    // Each contact record in SIBO DATA.DBF is a sequence of
    // length-prefixed strings: Last, First, Phone, ...
    for (quint16 i = 0; i < recordCount; ++i) {
        quint16 recLen = 0;
        ds >> recLen;
        if (ds.status() != QDataStream::Ok) break;

        const QByteArray recData = f.read(recLen);
        if (recData.size() < recLen) break;

        auto *contact = new ContactEntry();
        // Parse null-delimited fields within the record
        const QList<QByteArray> fields = recData.split('\0');
        if (fields.size() > 0) contact->setLastName(QString::fromLatin1(fields[0]));
        if (fields.size() > 1) contact->setFirstName(QString::fromLatin1(fields[1]));
        if (fields.size() > 2) contact->setPhone(QString::fromLatin1(fields[2]));
        if (fields.size() > 3) contact->setEmail(QString::fromLatin1(fields[3]));

        m_entries.push_back(std::unique_ptr<OrganizerEntry>(contact));
        emit progressChanged(i + 1, recordCount);
    }

    return true;
}

bool SiboParser::parseAgenda(const QString &filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        m_errorString = tr("Cannot open %1: %2").arg(filePath, f.errorString());
        return false;
    }

    QDataStream ds(&f);
    ds.setByteOrder(QDataStream::LittleEndian);

    quint16 magic = 0;
    ds >> magic;

    quint16 recordCount = 0;
    ds >> recordCount;

    emit progressChanged(0, recordCount);

    for (quint16 i = 0; i < recordCount; ++i) {
        quint8  entryType = 0;
        quint16 recLen    = 0;
        ds >> entryType >> recLen;
        if (ds.status() != QDataStream::Ok) break;

        const QByteArray recData = f.read(recLen);
        if (recData.size() < recLen) break;

        QDataStream recStream(recData);
        recStream.setByteOrder(QDataStream::LittleEndian);

        // SIBO agenda entry types: 1=appointment, 2=anniversary, 3=todo
        if (entryType == 1) {
            auto *appt = new AppointmentEntry();
            // Date as days since 1980-01-01, time as minutes since midnight
            quint16 days = 0, startMin = 0, endMin = 0;
            recStream >> days >> startMin >> endMin;
            const QDate base(1980, 1, 1);
            appt->setStartDateTime(QDateTime(base.addDays(days),
                                             QTime(startMin / 60, startMin % 60)));
            appt->setEndDateTime(QDateTime(base.addDays(days),
                                           QTime(endMin / 60, endMin % 60)));
            const QByteArray desc = recData.mid(static_cast<int>(recStream.device()->pos()));
            appt->setSummary(QString::fromLatin1(desc.split('\0').first()));
            m_entries.push_back(std::unique_ptr<OrganizerEntry>(appt));
        } else if (entryType == 3) {
            auto *todo = new TodoEntry();
            quint8 priority = 0, done = 0;
            recStream >> priority >> done;
            todo->setPriority(priority);
            todo->setCompleted(done != 0);
            const QByteArray desc = recData.mid(static_cast<int>(recStream.device()->pos()));
            todo->setSummary(QString::fromLatin1(desc.split('\0').first()));
            m_entries.push_back(std::unique_ptr<OrganizerEntry>(todo));
        }

        emit progressChanged(i + 1, recordCount);
    }

    return true;
}
