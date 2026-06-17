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

static constexpr char SIG_AGENDA_3A[] = "AgendaFileType*";
static constexpr char SIG_DBF[] = "OPLDatabaseFile";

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

static quint16 dateToSiboDay(const QDate &date)
{
    static const QDate siboEpoch(1900, 1, 1);
    if (!date.isValid()) return 0xFFFF;
    const qint64 days = siboEpoch.daysTo(date);
    if (days < 0 || days > 0xFFFE) return 0xFFFF;
    return static_cast<quint16>(days);
}

static QTime minutesToTime(quint16 minutes)
{
    if (minutes >= 24 * 60) return QTime();
    return QTime(minutes / 60, minutes % 60);
}

static quint16 timeToMinutes(const QTime &time)
{
    if (!time.isValid()) return 0;
    return static_cast<quint16>(time.hour() * 60 + time.minute());
}

static QByteArray writeQStr(const QString &text)
{
    QByteArray latin = text.toLatin1();
    if (latin.size() > 254) latin = latin.left(254);
    QByteArray out;
    out.append(static_cast<char>(latin.size()));
    out.append(latin);
    return out;
}

static void appendLe16(QByteArray &out, quint16 value)
{
    char b[2];
    qToLittleEndian<quint16>(value, reinterpret_cast<uchar*>(b));
    out.append(b, 2);
}

static void appendLe32(QByteArray &out, quint32 value)
{
    char b[4];
    qToLittleEndian<quint32>(value, reinterpret_cast<uchar*>(b));
    out.append(b, 4);
}

static void appendRecord(QByteArray &out, quint8 type, const QByteArray &payload)
{
    const quint16 header = static_cast<quint16>((type & 0x0F) << 12)
                         | static_cast<quint16>(payload.size() & 0x0FFF);
    appendLe16(out, header);
    out.append(payload);
}

SiboParser::SiboParser(QObject *parent)
    : QObject(parent)
{}

QList<OrganizerEntry*> SiboParser::parse(const QString &filePath)
{
    m_entries.clear();
    m_errorString.clear();
    m_detectedAgendaVariant = AgendaVariant::Unknown;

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

SiboParser::AgendaVariant SiboParser::detectedAgendaVariant() const
{
    return m_detectedAgendaVariant;
}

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
    const QByteArray sig3a(SIG_AGENDA_3A, static_cast<int>(sizeof(SIG_AGENDA_3A) - 1));
    const QByteArray sigDbf(SIG_DBF, static_cast<int>(sizeof(SIG_DBF) - 1));

    if (signature.startsWith(sigDbf)) {
        m_detectedAgendaVariant = AgendaVariant::Series3t;

        const int headerSize = static_cast<int>(readLe16(fileData, 18));
        if (headerSize < 22 || headerSize > fileData.size()) {
            m_errorString = tr("Invalid Series 3t Agenda header size in %1").arg(filePath);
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

            if (recType != 1 || recData.size() < 9) {
                ++seen;
                emit progressChanged(seen, totalRecords);
                continue;
            }

            const quint16 f1 = readLe16(recData, 0);
            const quint16 f2 = readLe16(recData, 2);
            const quint16 f3 = readLe16(recData, 4);
            const quint16 f4 = readLe16(recData, 6);
            int next = 8;
            QString text = readQStr(recData, 8, &next);

            if (f1 == 0xFFFF) {
                auto *todo = new TodoEntry();
                todo->setSummary(text);
                todo->setPriority(qBound(1, static_cast<int>(f3), 9));
                todo->setCompleted(false);
                todo->setField(QStringLiteral("sibo3tPosition"), f2);
                m_entries.push_back(std::unique_ptr<OrganizerEntry>(todo));
            } else {
                const bool isRepeating = (f1 == 0xFFFE);
                const bool isDayNote = (f3 >= 0x8000);

                if (isDayNote) {
                    auto *appt = new AppointmentEntry();
                    appt->setAllDay(true);
                    if (!isRepeating) {
                        const QDate day = siboDayToDate(f1);
                        if (day.isValid()) {
                            appt->setStartDateTime(QDateTime(day, QTime(0, 0)));
                            appt->setEndDateTime(QDateTime(day.addDays(1), QTime(0, 0)));
                        }
                    }
                    appt->setSummary(text);
                    appt->setField(QStringLiteral("siboHasAlarm"), f2 == 0);
                    appt->setField(QStringLiteral("siboAlarmMinutesBeforeDayEnd"), f4);
                    appt->setField(QStringLiteral("sibo3tDayListPosition"), f3);
                    appt->setField(QStringLiteral("siboRepeating"), isRepeating);
                    if (isRepeating && text.size() >= 6) {
                        const QByteArray rawText = text.toLatin1();
                        if (rawText.size() >= 6) {
                            const QByteArray rpt = rawText.right(6);
                            appt->setField(QStringLiteral("siboRepeatType"), static_cast<quint8>(rpt.at(0)));
                            appt->setField(QStringLiteral("siboRepeatInterval"), static_cast<quint8>(rpt.at(1)));
                            appt->setField(QStringLiteral("siboRepeatFirstDay"), readLe16(rpt, 2));
                            appt->setField(QStringLiteral("siboRepeatLastDay"), readLe16(rpt, 4));
                        }
                    }
                    m_entries.push_back(std::unique_ptr<OrganizerEntry>(appt));
                } else {
                    auto *appt = new AppointmentEntry();
                    const bool noAlarm = (f2 & 0x0001) != 0;
                    const quint16 duration = static_cast<quint16>(f2 >> 1);
                    if (!isRepeating) {
                        const QDate day = siboDayToDate(f1);
                        const QTime start = minutesToTime(f3);
                        if (day.isValid() && start.isValid()) {
                            const QDateTime startDt(day, start);
                            appt->setStartDateTime(startDt);
                            appt->setEndDateTime(startDt.addSecs(static_cast<qint64>(duration) * 60));
                        }
                    }
                    appt->setSummary(text);
                    appt->setField(QStringLiteral("siboHasAlarm"), !noAlarm);
                    appt->setField(QStringLiteral("siboAlarmMinutesBeforeDayEnd"), f4);
                    appt->setField(QStringLiteral("siboDurationMinutes"), duration);
                    appt->setField(QStringLiteral("siboRepeating"), isRepeating);
                    m_entries.push_back(std::unique_ptr<OrganizerEntry>(appt));
                }
            }

            ++seen;
            emit progressChanged(seen, totalRecords);
        }
        return true;
    }

    if (!signature.startsWith(sig3a)) {
        m_errorString = tr("Invalid SIBO Agenda signature in %1").arg(filePath);
        return false;
    }

    m_detectedAgendaVariant = AgendaVariant::Series3aLike;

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

bool SiboParser::writeAgenda(const QString &filePath,
                             const QList<OrganizerEntry*> &appointments,
                             const QList<OrganizerEntry*> &todos,
                             AgendaVariant variant)
{
    m_errorString.clear();

    if (variant == AgendaVariant::Unknown) {
        m_errorString = tr("Unknown SIBO agenda variant for %1").arg(filePath);
        return false;
    }

    QByteArray out;

    if (variant == AgendaVariant::Series3t) {
        out.resize(22);
        out.fill('\0');
        const QByteArray sig(SIG_DBF, static_cast<int>(sizeof(SIG_DBF) - 1));
        out.replace(0, sig.size(), sig);
        out[15] = '\0';
        qToLittleEndian<quint16>(0x0300, reinterpret_cast<uchar*>(out.data() + 16));
        qToLittleEndian<quint16>(22, reinterpret_cast<uchar*>(out.data() + 18));
        qToLittleEndian<quint16>(0x0300, reinterpret_cast<uchar*>(out.data() + 20));

        QByteArray fieldInfo;
        fieldInfo.append('\0');
        fieldInfo.append('\0');
        fieldInfo.append('\0');
        fieldInfo.append('\0');
        fieldInfo.append('\3');
        appendRecord(out, 2, fieldInfo);

        int dayNotePosition = 0x8000;
        int todoPosition = 0;

        for (OrganizerEntry *entry : appointments) {
            if (!entry) continue;
            QByteArray rec;

            const bool isAllDay = (entry->type() == OrganizerEntry::Type::Anniversary)
                                  || (dynamic_cast<AppointmentEntry*>(entry)
                                      && static_cast<AppointmentEntry*>(entry)->isAllDay());
            if (isAllDay) {
                appendLe16(rec, dateToSiboDay(entry->startDateTime().date()));
                appendLe16(rec, 1);
                appendLe16(rec, static_cast<quint16>(dayNotePosition++));
                appendLe16(rec, 0xFFFF);
                rec.append(writeQStr(entry->summary()));
            } else {
                const QDateTime start = entry->startDateTime();
                const QDateTime end = entry->endDateTime().isValid()
                                     ? entry->endDateTime()
                                     : start.addSecs(60 * 30);
                int duration = qMax(1, static_cast<int>(start.secsTo(end) / 60));
                if (duration > 0x7FFF) duration = 0x7FFF;

                appendLe16(rec, dateToSiboDay(start.date()));
                appendLe16(rec, static_cast<quint16>(duration * 2 + 1));
                appendLe16(rec, timeToMinutes(start.time()));
                appendLe16(rec, 0xFFFF);
                rec.append(writeQStr(entry->summary()));
            }

            appendRecord(out, 1, rec);
        }

        for (OrganizerEntry *entry : todos) {
            if (!entry) continue;
            auto *todo = dynamic_cast<TodoEntry*>(entry);
            QByteArray rec;
            appendLe16(rec, 0xFFFF);
            appendLe16(rec, static_cast<quint16>(todoPosition));
            todoPosition += 2;
            appendLe16(rec, static_cast<quint16>(qBound(1, todo ? todo->priority() : 5, 9)));
            appendLe16(rec, 0x0000);
            rec.append(writeQStr(entry->summary()));
            appendRecord(out, 1, rec);
        }

        QByteArray settings;
        appendLe16(settings, 8 * 60);
        appendLe16(settings, 30);
        appendLe16(settings, 0);
        appendLe16(settings, 15);
        appendLe16(settings, 8 * 60);
        settings.append(':');
        settings.append('\0');
        appendRecord(out, 3, settings);
    } else {
        out.resize(22);
        out.fill('\0');
        const QByteArray sig(SIG_AGENDA_3A, static_cast<int>(sizeof(SIG_AGENDA_3A) - 1));
        out.replace(0, sig.size(), sig);
        qToLittleEndian<quint16>(0x0300, reinterpret_cast<uchar*>(out.data() + 16));
        qToLittleEndian<quint16>(22, reinterpret_cast<uchar*>(out.data() + 18));
        qToLittleEndian<quint16>(0x0000, reinterpret_cast<uchar*>(out.data() + 20));

        for (OrganizerEntry *entry : appointments) {
            if (!entry) continue;
            QByteArray rec;

            const bool isAnniv = entry->type() == OrganizerEntry::Type::Anniversary;
            const auto *appt = dynamic_cast<AppointmentEntry*>(entry);
            const bool isAllDay = isAnniv || (appt && appt->isAllDay());

            const quint16 day = dateToSiboDay(entry->startDateTime().date());
            quint8 attrs = 0x1F;
            quint8 entryCode = static_cast<quint8>(entry->field(QStringLiteral("siboEntryCode")).toUInt() & 0xFF);
            quint8 style = static_cast<quint8>(entry->field(QStringLiteral("siboStyle")).toUInt() & 0xFF);

            if (isAnniv) {
                appendLe16(rec, day);
                appendLe16(rec, 0xFFFF);
                rec.append(static_cast<char>(attrs));
                rec.append(static_cast<char>(entryCode));
                appendLe16(rec, static_cast<quint16>(entry->field(QStringLiteral("baseYear")).toInt() & 0xFFFF));
                rec.append('\0');
                rec.append(static_cast<char>(style));
                rec.append(writeQStr(entry->summary()));
                appendRecord(out, 3, rec);
                continue;
            }

            if (isAllDay) {
                appendLe16(rec, day);
                appendLe16(rec, 0xFFFF);
                rec.append(static_cast<char>(attrs));
                rec.append(static_cast<char>(entryCode));
                rec.append(static_cast<char>(style));
                rec.append(writeQStr(entry->summary()));
                appendRecord(out, 2, rec);
            } else {
                const QDateTime start = entry->startDateTime();
                const QDateTime end = entry->endDateTime().isValid()
                                     ? entry->endDateTime()
                                     : start.addSecs(60 * 30);
                int duration = qMax(1, static_cast<int>(start.secsTo(end) / 60));
                if (duration > 0xFFFF) duration = 0xFFFF;

                appendLe16(rec, day);
                appendLe16(rec, timeToMinutes(start.time()));
                rec.append(static_cast<char>(attrs));
                rec.append(static_cast<char>(entryCode));
                appendLe16(rec, static_cast<quint16>(duration));
                rec.append(static_cast<char>(style));
                rec.append(writeQStr(entry->summary()));
                appendRecord(out, 1, rec);
            }
        }

        quint32 manualOrder = 100;
        for (OrganizerEntry *entry : todos) {
            if (!entry) continue;
            auto *todo = dynamic_cast<TodoEntry*>(entry);
            QByteArray rec;
            quint8 attrs = 0x1D;
            if (todo && todo->isCompleted()) attrs &= static_cast<quint8>(~0x02);
            appendLe16(rec, 0xFFFF);
            appendLe16(rec, 0);
            rec.append(static_cast<char>(attrs));
            rec.append('\0');
            appendLe16(rec, 0xFFFF);
            rec.append('\0');
            const int priority = qBound(1, todo ? todo->priority() : 5, 16);
            rec.append(static_cast<char>((priority - 1) & 0x0F));
            appendLe32(rec, manualOrder);
            manualOrder += 100;
            rec.append('\0');
            rec.append(writeQStr(entry->summary()));
            appendRecord(out, 4, rec);
        }
    }

    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        m_errorString = tr("Cannot write %1: %2").arg(filePath, file.errorString());
        return false;
    }
    if (file.write(out) != out.size()) {
        m_errorString = tr("Failed to write complete agenda file %1").arg(filePath);
        return false;
    }

    return true;
}
