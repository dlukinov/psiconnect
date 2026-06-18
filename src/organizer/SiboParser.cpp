#include "SiboParser.h"
#include "OrganizerEntry.h"

#include <QDataStream>
#include <QDate>
#include <QFile>
#include <QDebug>
#include <QtEndian>
#include <QVector>

#include <utility>
#include <vector>

// ─────────────────────────────────────────────────────────────────────────────
// SIBO DBF binary format constants
// (Based on reverse-engineering documentation and plptools source)
// ─────────────────────────────────────────────────────────────────────────────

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

// SIBO agenda day numbers count days from 1970-01-01 (verified against a
// device-created entry: day 20621 == 2026-06-17). Using 1900 here shifted every
// agenda date by ~70 years.
static const QDate SIBO_DAY_EPOCH(1970, 1, 1);

static QDate siboDayToDate(quint16 dayNumber)
{
    return dayNumber == 0xFFFF ? QDate() : SIBO_DAY_EPOCH.addDays(dayNumber);
}

static quint16 dateToSiboDay(const QDate &date)
{
    const QDate &siboEpoch = SIBO_DAY_EPOCH;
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

// ─────────────────────────────────────────────────────────────────────────────
// SIBO Data (DBF) file helpers (see docs/Psionics/dbf.fmt)
//
// A Data file is a 22-byte header (16-byte "OPLDatabaseFile" signature, version
// words, header size) followed by records. The first record is a field
// information record (type 2) listing the type of each field; field labels live
// in a descriptive record (type 3, subrecord type 4); contact rows are type-1
// data records whose fields are stored back-to-back with no separators.
// ─────────────────────────────────────────────────────────────────────────────
namespace {

enum DbfFieldType : quint8 { DbfWord = 0, DbfLong = 1, DbfReal = 2, DbfQStr = 3 };

// Fixed on-disk size of a non-qstr field, or -1 for a (variable length) qstr.
int dbfFixedFieldSize(quint8 type)
{
    switch (type) {
    case DbfWord: return 2;
    case DbfLong: return 4;
    case DbfReal: return 8;
    default:      return -1;
    }
}

struct DbfContactSchema {
    QVector<quint8> fieldTypes;   // from the type-2 field information record
    QStringList     labels;       // from descriptive subrecord type 4
    int idxLast = -1, idxFirst = -1, idxPhone = -1, idxEmail = -1;
};

// Walk every record of a DBF file from headerSize onward, calling
// fn(recordType, dataStart, dataLen) for each. Stops on malformed framing.
template <typename Fn>
void walkDbfRecords(const QByteArray &data, int headerSize, Fn fn)
{
    for (int pos = headerSize; pos + 2 <= data.size();) {
        const quint16 h = readLe16(data, pos);
        const quint8 t = static_cast<quint8>((h >> 12) & 0x0F);
        const int len = h & 0x0FFF;
        const int dataStart = pos + 2;
        if (dataStart + len > data.size()) break;
        fn(t, dataStart, len);
        pos = dataStart + len;
    }
}

// Read field labels (descriptive subrecord type 4) from a type-3 record's data
// span and append them, in order, to labels.
void readDbfLabels(const QByteArray &data, int start, int len, QStringList &labels)
{
    const int end = qMin(start + len, data.size());
    for (int sp = start; sp + 2 <= end;) {
        const quint16 sh = readLe16(data, sp);
        const quint8 st = static_cast<quint8>((sh >> 12) & 0x0F);
        const int slen = sh & 0x0FFF;
        const int sdata = sp + 2;
        if (sdata + slen > end) break;
        if (st == 4) {
            for (int lp = sdata; lp < sdata + slen;) {
                int next = lp;
                const QString label = readQStr(data, lp, &next);
                if (next <= lp) break;
                labels << label;
                lp = next;
            }
        }
        sp = sdata + slen;
    }
}

// Map the file's fields onto the contact roles we model, by label. Falls back to
// positional mapping (last, first, phone, email) when no label is recognised.
void assignContactRoles(DbfContactSchema &s)
{
    for (int i = 0; i < s.labels.size(); ++i) {
        const QString l = s.labels.at(i).toLower();
        if (s.idxLast < 0 && (l.contains(QLatin1String("last")) || l.contains(QLatin1String("surname"))))
            s.idxLast = i;
        else if (s.idxFirst < 0 && (l.contains(QLatin1String("first")) || l.contains(QLatin1String("fore"))
                                    || l == QLatin1String("name")))
            s.idxFirst = i;
        if (s.idxPhone < 0 && (l.contains(QLatin1String("tel")) || l.contains(QLatin1String("phone"))
                               || l.contains(QLatin1String("mobile")) || l.contains(QLatin1String("work"))
                               || l.contains(QLatin1String("home")) || l.contains(QLatin1String("fax"))))
            s.idxPhone = i;
        if (s.idxEmail < 0 && l.contains(QLatin1String("mail")))
            s.idxEmail = i;
    }
    if (s.idxLast < 0 && s.idxFirst < 0 && s.idxPhone < 0 && s.idxEmail < 0) {
        const int n = s.fieldTypes.isEmpty() ? 4 : s.fieldTypes.size();
        if (n > 0) s.idxLast = 0;
        if (n > 1) s.idxFirst = 1;
        if (n > 2) s.idxPhone = 2;
        if (n > 3) s.idxEmail = 3;
    }
}

} // namespace

SiboParser::SiboParser(QObject *parent)
    : QObject(parent)
{}

QList<OrganizerEntry*> SiboParser::parse(const QString &filePath)
{
    m_entries.clear();
    m_errorString.clear();
    m_detectedAgendaVariant = AgendaVariant::Unknown;
    m_todoLists.clear();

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

    QList<OrganizerEntry*> result;
    if (ok) {
        for (const auto &e : m_entries)
            result.append(e.get());
    }
    qWarning().noquote() << "[SiboParser] ->" << (ok ? "ok" : "FAILED")
                         << "entries=" << result.size()
                         << "variant=" << static_cast<int>(m_detectedAgendaVariant)
                         << "err=" << m_errorString;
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

    const QByteArray data = f.readAll();
    if (data.size() < 22) {
        m_errorString = tr("Data file too small: %1").arg(filePath);
        return false;
    }

    const QByteArray sigDbf(SIG_DBF, static_cast<int>(sizeof(SIG_DBF) - 1));
    if (!data.left(16).startsWith(sigDbf)) {
        m_errorString = tr("Not a valid SIBO Data file (bad signature): %1").arg(filePath);
        return false;
    }

    const int headerSize = static_cast<int>(readLe16(data, 18));
    if (headerSize < 22 || headerSize > data.size()) {
        m_errorString = tr("Invalid Data file header size in %1").arg(filePath);
        return false;
    }

    // Pass 1: collect the field schema (field info + labels) and the positions
    // of the type-1 data records. The schema records may follow the data, so the
    // entries can only be decoded once the whole file has been scanned.
    DbfContactSchema schema;
    std::vector<std::pair<int, int>> dataRecords;
    walkDbfRecords(data, headerSize, [&](quint8 t, int dataStart, int len) {
        if (t == 2 && schema.fieldTypes.isEmpty()) {
            for (int i = 0; i < len; ++i)
                schema.fieldTypes.append(static_cast<quint8>(data.at(dataStart + i)));
        } else if (t == 3) {
            readDbfLabels(data, dataStart, len, schema.labels);
        } else if (t == 1) {
            dataRecords.emplace_back(dataStart, len);
        }
    });
    assignContactRoles(schema);

    {
        QStringList ftypes;
        for (quint8 t : schema.fieldTypes) ftypes << QString::number(t);
        qWarning().noquote() << "[SiboParser] contacts headerSize=" << headerSize
                             << "fieldTypes=[" << ftypes.join(',') << "]"
                             << "labels=[" << schema.labels.join(',') << "]"
                             << "dataRecords=" << static_cast<int>(dataRecords.size())
                             << "roles last/first/phone/email="
                             << schema.idxLast << schema.idxFirst << schema.idxPhone << schema.idxEmail;
    }

    // Pass 2: decode each data record into fields, mapping the recognised roles
    // onto the contact and keeping every raw field so a later writeback can
    // reconstruct the record without losing unmodelled columns.
    emit progressChanged(0, static_cast<int>(dataRecords.size()));
    int done = 0;
    for (const auto &dr : dataRecords) {
        const int dpos = dr.first;
        const int dend = dr.first + dr.second;
        const int declared = schema.fieldTypes.size();

        QVariantList rawFields;
        QStringList values;
        int fp = dpos;
        for (int fi = 0; fp < dend && (declared == 0 || fi < declared); ++fi) {
            const quint8 ft = (declared == 0) ? quint8(DbfQStr) : schema.fieldTypes.at(fi);
            const int fixed = dbfFixedFieldSize(ft);
            QByteArray raw;
            QString val;
            if (fixed < 0) { // qstr: length byte + Latin-1 chars
                const int l = static_cast<quint8>(data.at(fp));
                const int total = qMin(1 + l, dend - fp);
                raw = data.mid(fp, total);
                val = QString::fromLatin1(data.mid(fp + 1, qMax(0, total - 1)));
                fp += total;
            } else {
                raw = data.mid(fp, qMin(fixed, dend - fp));
                fp += fixed;
            }
            rawFields.append(raw);
            values.append(val);
        }

        auto roleValue = [&](int idx) {
            return (idx >= 0 && idx < values.size()) ? values.at(idx) : QString();
        };

        auto *contact = new ContactEntry();
        contact->setLastName(roleValue(schema.idxLast));
        contact->setFirstName(roleValue(schema.idxFirst));
        contact->setPhone(roleValue(schema.idxPhone));
        contact->setEmail(roleValue(schema.idxEmail));
        contact->setField(QStringLiteral("siboDbfRawFields"), rawFields);

        // The table view renders summary/description, not the individual contact
        // fields, so populate them for visibility. Writeback uses the role fields,
        // not these, so this stays display-only.
        const QString last = contact->lastName();
        const QString first = contact->firstName();
        QString display = last;
        if (!first.isEmpty())
            display = display.isEmpty() ? first : (last + QStringLiteral(", ") + first);
        if (display.isEmpty())
            display = contact->phone();
        contact->setSummary(display);
        QStringList desc;
        if (!contact->phone().isEmpty()) desc << contact->phone();
        if (!contact->email().isEmpty()) desc << contact->email();
        contact->setDescription(desc.join(QStringLiteral(" · ")));

        m_entries.push_back(std::unique_ptr<OrganizerEntry>(contact));
        emit progressChanged(++done, static_cast<int>(dataRecords.size()));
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
        } else if (recType == 9 && recData.size() >= 3
                   && static_cast<quint8>(recData.at(0)) == 0xFF) {
            // To-do list definition: offset 0 = 0xFF, offset 1 = internal code,
            // offset 2 = cstr list name.
            const quint8 code = static_cast<quint8>(recData.at(1));
            int nameEnd = 2;
            while (nameEnd < recData.size() && recData.at(nameEnd) != '\0') ++nameEnd;
            const QString name = QString::fromLatin1(recData.mid(2, nameEnd - 2)).trimmed();
            if (!name.isEmpty())
                m_todoLists.insert(code, name);
        }

        ++seen;
        emit progressChanged(seen, totalRecords);
    }

    // Resolve each to-do's list name now that all type-9 definitions are read
    // (they can appear after the to-do records in the file).
    for (const auto &e : m_entries) {
        if (!e || e->type() != OrganizerEntry::Type::Todo) continue;
        const quint8 code = static_cast<quint8>(
            e->field(QStringLiteral("siboTodoListCode")).toUInt() & 0xFF);
        const QString name = m_todoLists.value(code);
        if (!name.isEmpty())
            e->setField(QStringLiteral("todoListName"), name);
    }

    return true;
}

bool SiboParser::writeContacts(const QString &filePath,
                               const QList<OrganizerEntry*> &contacts,
                               const QString &templatePath)
{
    m_errorString.clear();

    // DATA.DBF is an ordinary Data-application database, not a bespoke contacts
    // format. As with the agenda, the file's header, field-information record and
    // descriptive records are preserved from the freshly-downloaded original and
    // only the type-1 data records are regenerated, so the database schema (field
    // count, types and labels) stays intact and the device still recognises it.
    QByteArray templateData;
    {
        const QString src = templatePath.isEmpty() ? filePath : templatePath;
        QFile tf(src);
        if (tf.open(QIODevice::ReadOnly))
            templateData = tf.readAll();
    }
    if (templateData.size() < 22) {
        m_errorString = tr("Cannot rewrite Data file without a valid template.");
        return false;
    }

    const QByteArray sigDbf(SIG_DBF, static_cast<int>(sizeof(SIG_DBF) - 1));
    if (!templateData.left(16).startsWith(sigDbf)) {
        m_errorString = tr("Template is not a valid SIBO Data file (bad signature).");
        return false;
    }

    const int headerSize = static_cast<int>(readLe16(templateData, 18));
    if (headerSize < 22 || headerSize > templateData.size()) {
        m_errorString = tr("Invalid Data file header size in template.");
        return false;
    }

    // Preserve the header and copy through every non-data record; capture the
    // field schema so contact fields can be placed in the correct columns.
    QByteArray out = templateData.left(headerSize);
    DbfContactSchema schema;
    walkDbfRecords(templateData, headerSize, [&](quint8 t, int dataStart, int len) {
        if (t == 2 && schema.fieldTypes.isEmpty()) {
            for (int i = 0; i < len; ++i)
                schema.fieldTypes.append(static_cast<quint8>(templateData.at(dataStart + i)));
        } else if (t == 3) {
            readDbfLabels(templateData, dataStart, len, schema.labels);
        }
        if (t != 0 && t != 1)
            out.append(templateData.mid(dataStart - 2, 2 + len));
    });

    if (schema.fieldTypes.isEmpty()) {
        m_errorString = tr("Template Data file has no field information record.");
        return false;
    }
    assignContactRoles(schema);

    const int fieldCount = schema.fieldTypes.size();
    auto isRole = [&](int fi) {
        return fi == schema.idxLast || fi == schema.idxFirst
               || fi == schema.idxPhone || fi == schema.idxEmail;
    };
    auto roleString = [&](OrganizerEntry *e, int fi) -> QString {
        if (fi == schema.idxLast)  return e->field(QStringLiteral("lastName")).toString();
        if (fi == schema.idxFirst) return e->field(QStringLiteral("firstName")).toString();
        if (fi == schema.idxPhone) return e->field(QStringLiteral("phone")).toString();
        if (fi == schema.idxEmail) return e->field(QStringLiteral("email")).toString();
        return QString();
    };

    for (OrganizerEntry *entry : contacts) {
        if (!entry || entry->type() != OrganizerEntry::Type::Contact) continue;

        const QVariantList raw = entry->field(QStringLiteral("siboDbfRawFields")).toList();

        QByteArray rec;
        for (int fi = 0; fi < fieldCount; ++fi) {
            const quint8 ft = schema.fieldTypes.at(fi);
            const int fixed = dbfFixedFieldSize(ft);
            if (ft == DbfQStr && isRole(fi)) {
                rec.append(writeQStr(roleString(entry, fi)));  // edited field
            } else if (fi < raw.size()) {
                rec.append(raw.at(fi).toByteArray());          // preserve original
            } else if (fixed < 0) {
                rec.append('\0');                              // empty qstr
            } else {
                rec.append(QByteArray(fixed, '\0'));           // zero numeric field
            }
        }
        if (rec.size() > 0x0FFF) rec.truncate(0x0FFF);
        appendRecord(out, 1, rec);
    }

    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        m_errorString = tr("Cannot write %1: %2").arg(filePath, file.errorString());
        return false;
    }
    if (file.write(out) != out.size()) {
        m_errorString = tr("Failed to write complete Data file %1").arg(filePath);
        return false;
    }

    return true;
}

bool SiboParser::writeAgenda(const QString &filePath,
                             const QList<OrganizerEntry*> &appointments,
                             const QList<OrganizerEntry*> &todos,
                             AgendaVariant variant,
                             const QString &templatePath)
{
    m_errorString.clear();

    if (variant == AgendaVariant::Unknown) {
        m_errorString = tr("Unknown SIBO agenda variant for %1").arg(filePath);
        return false;
    }

    // A valid SIBO Agenda file carries more than a header plus entries: the
    // Agenda app relies on the field-information record (Series 3t) and, on the
    // 3a/3c/Siena, mandatory descriptive records (types 10-13) plus to-do list
    // definitions (type 9). These cannot be reliably synthesised, so we use the
    // freshly-downloaded original as a template: keep its header and every
    // system record, and replace only the entry records.
    QByteArray templateData;
    {
        const QString src = templatePath.isEmpty() ? filePath : templatePath;
        QFile tf(src);
        if (tf.open(QIODevice::ReadOnly))
            templateData = tf.readAll();
    }
    if (templateData.size() < SIBO_AGENDA_HEADER_MIN) {
        m_errorString = tr("Cannot rewrite agenda without a valid template file.");
        return false;
    }

    const int headerSize = static_cast<int>(readLe16(templateData, 18));
    if (headerSize < SIBO_AGENDA_HEADER_MIN || headerSize > templateData.size()) {
        m_errorString = tr("Invalid agenda header in template file.");
        return false;
    }

    // Preserve the original header verbatim (signature + version numbers).
    QByteArray out = templateData.left(headerSize);

    // Record types we regenerate from the merged entries; everything else
    // (field info, to-do lists, descriptive records, anonymous data) is copied
    // through unchanged.
    auto isEntryType = [variant](quint8 t) {
        if (variant == AgendaVariant::Series3t)
            return t == 1;        // 3t entries are all type 1
        return t >= 1 && t <= 5;  // 3a entries (1-4) plus repeat info (5)
    };

    // Walk the template: copy system records through, and capture the first
    // to-do list's internal code so regenerated to-dos attach to a real list.
    quint8 todoListCode = 0;
    bool haveTodoList = false;
    for (int pos = headerSize; pos + 2 <= templateData.size();) {
        const quint16 recHeader = readLe16(templateData, pos);
        const quint8 recType = static_cast<quint8>((recHeader >> 12) & 0x0F);
        const int recLen = recHeader & 0x0FFF;
        if (pos + 2 + recLen > templateData.size()) break;

        if (variant != AgendaVariant::Series3t
            && recType == 9 && recLen >= 2 && !haveTodoList) {
            // Type 9 to-do list definition, offset 1: internal list code.
            todoListCode = static_cast<quint8>(templateData.at(pos + 2 + 1));
            haveTodoList = true;
        }

        if (recType != 0 && !isEntryType(recType))
            out.append(templateData.mid(pos, 2 + recLen));

        pos += 2 + recLen;
    }

    if (variant == AgendaVariant::Series3t) {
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
    } else {
        for (OrganizerEntry *entry : appointments) {
            if (!entry) continue;
            QByteArray rec;

            const bool isAnniv = entry->type() == OrganizerEntry::Type::Anniversary;
            const auto *appt = dynamic_cast<AppointmentEntry*>(entry);
            const bool isAllDay = isAnniv || (appt && appt->isAllDay());

            const quint16 day = dateToSiboDay(entry->startDateTime().date());
            // attrs bits: 0=single, 1=pending, 2=show in year view, 3=no alarm
            // part, 4=no memo part. 0x1F = a single, pending entry with neither
            // an alarm nor a memo part following.
            const quint8 attrs = 0x1F;
            const quint8 entryCode = static_cast<quint8>(entry->field(QStringLiteral("siboEntryCode")).toUInt() & 0xFF);
            const quint8 style = static_cast<quint8>(entry->field(QStringLiteral("siboStyle")).toUInt() & 0xFF);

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
            // Bit 1 (pending) must be SET for an active to-do; it is cleared
            // only when the item is crossed out (completed). The old code used
            // 0x1D, which left bit 1 clear and made every to-do read back as
            // completed.
            quint8 attrs = 0x1F;
            if (todo && todo->isCompleted())
                attrs &= static_cast<quint8>(~0x02);
            // Keep the to-do in its original list when we know it (preserved
            // from the device), so multiple to-do lists survive a round-trip;
            // fall back to the template's first list for new items.
            quint8 listCode = todoListCode;
            const QVariant lc = entry->field(QStringLiteral("siboTodoListCode"));
            if (lc.isValid() && !lc.isNull())
                listCode = static_cast<quint8>(lc.toUInt() & 0xFF);

            // Due date: the to-do's start datetime carries the due date (set on
            // parse from the "done by" day). Write it back so dated to-dos keep
            // their date instead of being reset to undated.
            const QDateTime due = todo ? todo->startDateTime() : QDateTime();
            const bool dated = due.isValid() && due.date().isValid();
            const quint16 dueDayNum = dated ? dateToSiboDay(due.date()) : quint16(0xFFFF);
            const quint16 dueMinute = (dated && due.time().isValid())
                                          ? timeToMinutes(due.time()) : quint16(0);
            const quint8 displayMode = dated ? 1 : 0; // 1 = show date (offset 9 bits 4-7)
            const int priority = qBound(1, todo ? todo->priority() : 5, 16);

            appendLe16(rec, dueDayNum);                    // offset 0: day to display from
            appendLe16(rec, dueMinute);                    // offset 2: time
            rec.append(static_cast<char>(attrs));          // offset 4
            rec.append('\0');                              // offset 5: entry code
            appendLe16(rec, dueDayNum);                    // offset 6: day to be done by
            rec.append(static_cast<char>(listCode));       // offset 8: internal to-do list code
            rec.append(static_cast<char>(((displayMode & 0x0F) << 4)
                                         | ((priority - 1) & 0x0F))); // offset 9
            appendLe32(rec, manualOrder);                  // offset 10: manual order
            manualOrder += 100;
            rec.append('\0');                              // offset 14: text style
            rec.append(writeQStr(entry->summary()));       // offset 15: text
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
