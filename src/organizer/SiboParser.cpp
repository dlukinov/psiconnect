#include "SiboParser.h"
#include "OrganizerEntry.h"

#include <QDataStream>
#include <QDate>
#include <QFile>
#include <QDebug>
#include <QtEndian>

// ─────────────────────────────────────────────────────────────────────────────
// SIBO DBF binary format constants
// (Based on reverse-engineering documentation and plptools source)
// ─────────────────────────────────────────────────────────────────────────────

static constexpr quint16 SIBO_DBF_MAGIC = 0x1000;

static constexpr quint16 SIBO_AGENDA_HEADER_MIN = 22;

static inline quint16 readLe16(const QByteArray &data, int offset)
{
    if (offset < 0 || offset + 2 > data.size()) return 0;
    return qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(data.constData() + offset));
}

static inline quint32 readLe32(const QByteArray &data, int offset)
{
    if (offset < 0 || offset + 4 > data.size()) return 0;
    return qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(data.constData() + offset));
}

static QString readQStr(const QByteArray &data, int offset, int *nextOffset = nullptr)
{
    if (offset < 0 || offset >= data.size()) {
        if (nextOffset) *nextOffset = offset;
        return {};
    }
    const int len = static_cast<unsigned char>(data.at(offset));
    const int start = offset + 1;
    const int end = qMin(start + len, data.size());
    if (nextOffset) *nextOffset = end;
    return QString::fromLatin1(data.mid(start, end - start));
}

static QDate siboDayToDate(quint16 dayNumber)
{
    static const QDate siboEpoch(1900, 1, 1);
    return dayNumber == 0xFFFF ? QDate() : siboEpoch.addDays(dayNumber);
}

static QTime minutesToTime(quint16 minutes)
{
    if (minutes >= 24 * 60) return QTime();
    return QTime(minutes / 60, minutes % 60);
}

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

    const QByteArray fileData = f.readAll();
    if (fileData.size() < SIBO_AGENDA_HEADER_MIN) {
        m_errorString = tr("Agenda file too small: %1").arg(filePath);
        return false;
    }

    const QByteArray signature = fileData.left(16);
    if (!signature.startsWith("AgendaFileType*")) {
        m_errorString = tr("Invalid SIBO Agenda signature in %1").arg(filePath);
        return false;
    }

    const int headerSize = static_cast<int>(readLe16(fileData, 18));
    if (headerSize < SIBO_AGENDA_HEADER_MIN || headerSize > fileData.size()) {
        m_errorString = tr("Invalid SIBO Agenda header size in %1").arg(filePath);
        return false;
    }

    int totalRecords = 0;
    for (int scanPos = headerSize; scanPos + 2 <= fileData.size();) {
        const quint16 recHeader = readLe16(fileData, scanPos);
        const int len = recHeader & 0x0FFF;
        scanPos += 2;
        if (scanPos + len > fileData.size()) break;
        ++totalRecords;
        scanPos += len;
    }

    emit progressChanged(0, totalRecords);

    int seen = 0;
    for (int pos = headerSize; pos + 2 <= fileData.size();) {
        const quint16 recHeader = readLe16(fileData, pos);
        const quint8 recType = static_cast<quint8>((recHeader >> 12) & 0x0F);
        const int recLen = recHeader & 0x0FFF;
        pos += 2;
        if (pos + recLen > fileData.size()) break;

        const QByteArray recData = fileData.mid(pos, recLen);
        pos += recLen;

        if (recType == 0 || recType == 15) {
            ++seen;
            emit progressChanged(seen, totalRecords);
            continue;
        }

        if (recType == 1 && recData.size() >= 10) {
            auto *appt = new AppointmentEntry();
            const quint16 day = readLe16(recData, 0);
            const quint16 startMin = readLe16(recData, 2);
            const quint8 attrs = static_cast<quint8>(recData.at(4));
            const quint8 entryCode = static_cast<quint8>(recData.at(5));
            const quint16 durationMin = readLe16(recData, 6);
            const quint8 style = static_cast<quint8>(recData.at(8));
            const QString text = readQStr(recData, 9);

            const QDate date = siboDayToDate(day);
            const QTime start = minutesToTime(startMin);
            if (date.isValid() && start.isValid()) {
                const QDateTime startDt(date, start);
                appt->setStartDateTime(startDt);
                appt->setEndDateTime(startDt.addSecs(static_cast<qint64>(durationMin) * 60));
            }

            appt->setSummary(text);
            appt->setField(QStringLiteral("siboEntryCode"), entryCode);
            appt->setField(QStringLiteral("siboStyle"), style);
            appt->setField(QStringLiteral("siboAttributes"), attrs);
            appt->setField(QStringLiteral("siboRepeating"), (attrs & 0x01) == 0);
            m_entries.push_back(std::unique_ptr<OrganizerEntry>(appt));
        } else if (recType == 2 && recData.size() >= 8) {
            auto *appt = new AppointmentEntry();
            const quint16 day = readLe16(recData, 0);
            const quint16 displayMin = readLe16(recData, 2);
            const quint8 attrs = static_cast<quint8>(recData.at(4));
            const quint8 entryCode = static_cast<quint8>(recData.at(5));
            const quint8 style = static_cast<quint8>(recData.at(6));
            const QString text = readQStr(recData, 7);

            const QDate date = siboDayToDate(day);
            if (date.isValid()) {
                appt->setStartDateTime(QDateTime(date, QTime(0, 0)));
                appt->setEndDateTime(QDateTime(date.addDays(1), QTime(0, 0)));
            }
            appt->setAllDay(true);
            appt->setSummary(text);
            appt->setField(QStringLiteral("siboDisplayMinutes"), displayMin);
            appt->setField(QStringLiteral("siboEntryCode"), entryCode);
            appt->setField(QStringLiteral("siboStyle"), style);
            appt->setField(QStringLiteral("siboAttributes"), attrs);
            appt->setField(QStringLiteral("siboRepeating"), (attrs & 0x01) == 0);
            m_entries.push_back(std::unique_ptr<OrganizerEntry>(appt));
        } else if (recType == 3 && recData.size() >= 11) {
            auto *ann = new AnniversaryEntry();
            const quint16 day = readLe16(recData, 0);
            const quint16 displayMin = readLe16(recData, 2);
            const quint8 attrs = static_cast<quint8>(recData.at(4));
            const quint8 entryCode = static_cast<quint8>(recData.at(5));
            const qint16 baseYear = static_cast<qint16>(readLe16(recData, 6));
            const quint8 yearFlags = static_cast<quint8>(recData.at(8));
            const quint8 style = static_cast<quint8>(recData.at(9));
            const QString text = readQStr(recData, 10);

            const QDate date = siboDayToDate(day);
            if (date.isValid()) {
                ann->setStartDateTime(QDateTime(date, QTime(0, 0)));
                ann->setEndDateTime(QDateTime(date.addDays(1), QTime(0, 0)));
            }

            ann->setSummary(text);
            ann->setBaseYear(baseYear);
            ann->setField(QStringLiteral("siboDisplayMinutes"), displayMin);
            ann->setField(QStringLiteral("siboEntryCode"), entryCode);
            ann->setField(QStringLiteral("siboStyle"), style);
            ann->setField(QStringLiteral("siboAttributes"), attrs);
            ann->setField(QStringLiteral("siboAnniversaryYearFlags"), yearFlags);
            ann->setField(QStringLiteral("siboRepeating"), (attrs & 0x01) == 0);
            m_entries.push_back(std::unique_ptr<OrganizerEntry>(ann));
        } else if (recType == 4 && recData.size() >= 16) {
            auto *todo = new TodoEntry();
            const quint16 displayDay = readLe16(recData, 0);
            const quint16 minuteOfDay = readLe16(recData, 2);
            const quint8 attrs = static_cast<quint8>(recData.at(4));
            const quint8 entryCode = static_cast<quint8>(recData.at(5));
            const quint16 dueDay = readLe16(recData, 6);
            const quint8 listCode = static_cast<quint8>(recData.at(8));
            const quint8 todoFlags = static_cast<quint8>(recData.at(9));
            const quint32 manualOrder = readLe32(recData, 10);
            const quint8 style = static_cast<quint8>(recData.at(14));
            const QString text = readQStr(recData, 15);

            todo->setSummary(text);
            todo->setPriority(static_cast<int>(todoFlags & 0x0F) + 1);
            todo->setCompleted((attrs & 0x02) == 0);

            const QDate dueDate = siboDayToDate(dueDay);
            const QTime dueTime = minutesToTime(minuteOfDay);
            if (dueDate.isValid()) {
                todo->setStartDateTime(QDateTime(dueDate, dueTime.isValid() ? dueTime : QTime(0, 0)));
            }

            todo->setField(QStringLiteral("siboDisplayDay"), displayDay);
            todo->setField(QStringLiteral("siboDueDay"), dueDay);
            todo->setField(QStringLiteral("siboMinuteOfDay"), minuteOfDay);
            todo->setField(QStringLiteral("siboEntryCode"), entryCode);
            todo->setField(QStringLiteral("siboTodoListCode"), listCode);
            todo->setField(QStringLiteral("siboTodoFlags"), todoFlags);
            todo->setField(QStringLiteral("siboManualOrder"), static_cast<qulonglong>(manualOrder));
            todo->setField(QStringLiteral("siboStyle"), style);
            todo->setField(QStringLiteral("siboAttributes"), attrs);
            todo->setField(QStringLiteral("siboRepeating"), (attrs & 0x01) == 0);
            m_entries.push_back(std::unique_ptr<OrganizerEntry>(todo));
        }

        ++seen;
        emit progressChanged(seen, totalRecords);
    }

    return true;
}
