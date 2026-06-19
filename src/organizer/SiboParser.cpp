#include "SiboParser.h"
#include "OrganizerEntry.h"
#include "WordReader.h"
#include "PsionText.h"

#include <QDataStream>
#include <QDate>
#include <QFile>
#include <QDebug>
#include <QtEndian>
#include <QVector>

#include <cstring>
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

// Decode an 8-byte little-endian IEEE-754 double (DBF "real" field).
static inline double readLeDouble(const QByteArray &data, int offset)
{
    if (offset < 0 || offset + 8 > data.size()) return 0.0;
    const quint64 bits = qFromLittleEndian<quint64>(
        reinterpret_cast<const uchar*>(data.constData() + offset));
    double value;
    static_assert(sizeof(value) == sizeof(bits), "double must be 8 bytes");
    std::memcpy(&value, &bits, sizeof(value));
    return value;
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
    return PsionText::decode(data.mid(start, end - start));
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
    QByteArray bytes = PsionText::encode(text);
    if (bytes.size() > 254) bytes = bytes.left(254);
    QByteArray out;
    out.append(static_cast<char>(bytes.size()));
    out.append(bytes);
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

// In a Series-3a type-5 (repeat info) record, the "position of associated entry"
// long lives at a type-dependent offset (agenda3a.fmt). The repeat kind is in
// bits 0-2 of byte 0: 0=daily, 1=weekly, 2=monthly-by-date, 3=monthly-by-day,
// 4=annually. Returns -1 for an unknown kind.
static int repeatPosFieldOffset(quint8 repeatByte)
{
    switch (repeatByte & 0x07) {
    case 0: case 4: return 5;   // daily, annual
    case 1:         return 7;   // weekly  (offset 5 weekdays, 6 first-DOW)
    case 2:         return 9;   // monthly by date (offset 5 dates long)
    case 3:         return 10;  // monthly by day  (offsets 5-9 week masks)
    default:        return -1;
    }
}

// A Series-3a entry record is: required part + text, then an optional alarm part
// (present when attrs bit 3 is clear; fixed 11 bytes: word alarm-time + 9-byte
// sound qstr) and an optional memo part (present when bit 4 is clear; the rest).
// We keep both as raw bytes on the entry so they survive a writeback unchanged.
static void captureAlarmMemo(OrganizerEntry *e, quint8 attrs,
                             const QByteArray &recData, int textEnd)
{
    if (textEnd < 0 || textEnd > recData.size()) return;
    const QByteArray trailing = recData.mid(textEnd);
    int pos = 0;
    if ((attrs & 0x08) == 0 && trailing.size() >= 11) {     // alarm part present
        e->setField(QStringLiteral("siboAlarmRaw"), trailing.mid(0, 11));
        pos = 11;
    }
    if ((attrs & 0x10) == 0 && trailing.size() > pos)       // memo part present
        e->setField(QStringLiteral("siboMemoRaw"), trailing.mid(pos));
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
    m_dataSchema = DataSchema{};

    const QString lower = filePath.toLower();
    bool ok = false;

    // Agenda documents are .AGN (the local sync copy keeps the AGENDA.DBF name);
    // every other Data-application database is an ordinary .DBF and is parsed
    // generically, whatever its (user-chosen) name.
    if (lower.endsWith(QLatin1String(".agn")) || lower.endsWith(QLatin1String("agenda.dbf")))
        ok = parseAgenda(filePath);
    else if (lower.endsWith(QLatin1String(".dbf")))
        ok = parseContacts(filePath);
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

QByteArray SiboParser::buildRepeatRecord(int repeatType, int interval,
                                         const QDate &endDate, int weekdayMask,
                                         const QDate &start, int assocType)
{
    repeatType &= 0x07;
    QByteArray r;
    r.append(static_cast<char>(repeatType));                                  // offset 0
    r.append(static_cast<char>((qBound(1, interval, 255) - 1) & 0xFF));       // offset 1: interval-1
    appendLe16(r, endDate.isValid() ? dateToSiboDay(endDate) : quint16(0xFFFF)); // offset 2: end day
    r.append(static_cast<char>(assocType & 0xFF));                            // offset 4: assoc entry type
    switch (repeatType) {
    case 1: {   // weekly
        int mask = weekdayMask & 0x7F;
        if (mask == 0 && start.isValid()) mask = 1 << (start.dayOfWeek() - 1);
        r.append(static_cast<char>(mask));                                    // offset 5: weekdays
        r.append('\0');                                                       // offset 6: first day of week
        appendLe32(r, 0);                                                     // offset 7: position (patched)
        break;
    }
    case 2: {   // monthly by date
        const quint32 dates = start.isValid() ? (1u << (start.day() - 1)) : 0u;
        appendLe32(r, dates);                                                 // offset 5: dates mask
        appendLe32(r, 0);                                                     // offset 9: position
        break;
    }
    default:    // daily (0) / annual (4)
        appendLe32(r, 0);                                                     // offset 5: position
        break;
    }
    return r;
}

QByteArray SiboParser::buildAlarmPart(int minutesBefore, const QString &soundName)
{
    QByteArray a;
    appendLe16(a, static_cast<quint16>(qBound(0, minutesBefore, 46079)));     // offset 0
    QByteArray s = soundName.toLatin1();
    if (s.size() > 8) s = s.left(8);
    QByteArray q;
    q.append(static_cast<char>(s.size()));
    q.append(s);
    while (q.size() < 9) q.append('\0');                                      // offset 2..10: 9-byte qstr
    a.append(q);
    return a;   // 11 bytes
}

// Agenda memo part layout (see agenda3a.fmt, "memo part"):
//   off 0 (word): L = length of memo information (everything from off 2 on)
//   off 2 (word): bits 0-11 = size of components A-C; bits 12-15 = 4 (plain)/12 (enc)
//   off 4 (word): size of component D (type-9 style runs)
//   off 6      : component A (Word type-1 data, 10 bytes)
//   then       : component B (0 bytes unencrypted, 18 if encrypted)
//   then       : component C (Word type-8 text)   — starts at off 16 (plain)
//   then       : component D (Word type-9 style runs)
namespace {
constexpr int kMemoCompAOffset = 6;     // component A (and unencrypted C base)
constexpr int kMemoCompASize   = 10;    // component A is always 10 bytes
constexpr int kMemoTextOffset  = kMemoCompAOffset + kMemoCompASize;   // 16: plain C

// A minimal Word type-1 record (component A): cursor 0, status window = 2 (wide),
// everything else zero. Matches what Agenda writes for a fresh memo.
QByteArray defaultMemoComponentA()
{
    QByteArray a(kMemoCompASize, '\0');
    a[3] = 2;   // offset 3: status window = wide
    return a;
}
} // namespace

QString SiboParser::memoToText(const QByteArray &memoRaw, bool *encrypted)
{
    if (encrypted) *encrypted = false;
    if (memoRaw.size() < kMemoTextOffset) return QString();

    const quint16 word2 = readLe16(memoRaw, 2);
    const int sizeABC = word2 & 0x0FFF;
    const bool isEncrypted = ((word2 >> 12) & 0x0F) == 12;
    if (isEncrypted) {
        if (encrypted) *encrypted = true;
        return QString();
    }

    // Component C (text) runs from offset 16 for (sizeABC - sizeof A) bytes.
    const int textLen = sizeABC - kMemoCompASize;
    if (textLen <= 0 || kMemoTextOffset + textLen > memoRaw.size())
        return QString();
    return WordReader::decodeType8(memoRaw.mid(kMemoTextOffset, textLen));
}

QByteArray SiboParser::buildMemo(const QString &text, const QByteArray &originalMemoRaw)
{
    if (text.isEmpty())
        return QByteArray();   // "no memo"

    // Preserve an encrypted original verbatim — we can't decode or re-encode it.
    if (originalMemoRaw.size() >= 4 && (((readLe16(originalMemoRaw, 2) >> 12) & 0x0F) == 12))
        return originalMemoRaw;

    const QByteArray newC = WordReader::encodeType8(text);

    // Component A: reuse the original's view settings if present, else defaults.
    QByteArray compA = defaultMemoComponentA();
    if (originalMemoRaw.size() >= kMemoTextOffset)
        compA = originalMemoRaw.mid(kMemoCompAOffset, kMemoCompASize);

    // Component D: a sequence of 6-byte style blocks. Reuse the style/emphasis
    // shortcodes of the original's first block (so the memo keeps its look),
    // collapsed to a single block resized to cover the new text. The blocks must
    // cover textlen + 1 bytes (an imaginary trailing paragraph separator).
    QByteArray firstBlockCodes(4, '\0');   // 2-byte style code + 2-byte emphasis code
    if (originalMemoRaw.size() >= 4) {
        const int sizeABCorig = readLe16(originalMemoRaw, 2) & 0x0FFF;
        const int sizeDorig   = readLe16(originalMemoRaw, 4);
        const int compDStart  = kMemoCompAOffset + sizeABCorig;
        if (sizeDorig >= 6 && compDStart + 6 <= originalMemoRaw.size())
            firstBlockCodes = originalMemoRaw.mid(compDStart + 2, 4);
    }
    QByteArray compD;
    appendLe16(compD, static_cast<quint16>(newC.size() + 1));   // bytes covered
    compD.append(firstBlockCodes);                              // style + emphasis shortcodes

    const int sizeABC = kMemoCompASize + newC.size();           // A + (B=0) + C
    QByteArray memo;
    // off 0: L = (off2 word) + (off4 word) + components A..D
    const int infoLen = 4 + sizeABC + compD.size();
    appendLe16(memo, static_cast<quint16>(infoLen));
    appendLe16(memo, static_cast<quint16>((4 << 12) | (sizeABC & 0x0FFF)));   // plain memo
    appendLe16(memo, static_cast<quint16>(compD.size()));
    memo.append(compA);
    memo.append(newC);
    memo.append(compD);
    return memo;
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
        QVariantList typedValues;   // per-field decoded value, by field type
        QStringList values;         // string view of each field (for role mapping)
        int fp = dpos;
        for (int fi = 0; fp < dend && (declared == 0 || fi < declared); ++fi) {
            const quint8 ft = (declared == 0) ? quint8(DbfQStr) : schema.fieldTypes.at(fi);
            const int fixed = dbfFixedFieldSize(ft);
            QByteArray raw;
            QString val;
            QVariant typed;
            if (fixed < 0) { // qstr: length byte + code-page chars
                const int l = static_cast<quint8>(data.at(fp));
                const int total = qMin(1 + l, dend - fp);
                raw = data.mid(fp, total);
                val = PsionText::decode(data.mid(fp + 1, qMax(0, total - 1)));
                typed = val;
                fp += total;
            } else {
                raw = data.mid(fp, qMin(fixed, dend - fp));
                switch (ft) {
                case DbfWord: typed = static_cast<int>(readLe16(data, fp)); break;
                case DbfLong: typed = static_cast<int>(readLe32(data, fp)); break;
                case DbfReal: typed = readLeDouble(data, fp);               break;
                default:      typed = 0;                                    break;
                }
                val = typed.toString();
                fp += fixed;
            }
            rawFields.append(raw);
            typedValues.append(typed);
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
        contact->setField(QStringLiteral("siboDataValues"), typedValues);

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

    // Expose the file's schema so the UI can render its actual columns and build
    // a structure-adaptive editor.
    m_dataSchema.fieldTypes = schema.fieldTypes;
    m_dataSchema.labels = schema.labels;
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
                    // The Series 3t repeat descriptor is 6 *binary* bytes at the end
                    // of the text qstr — read them from the raw record, not the
                    // code-page-decoded string, so a non-Latin1 page can't corrupt them.
                    if (isRepeating && (next - 9) >= 6) {
                        const QByteArray rpt = recData.mid(next - 6, 6);
                        appt->setField(QStringLiteral("siboRepeatType"), static_cast<quint8>(rpt.at(0)));
                        appt->setField(QStringLiteral("siboRepeatInterval"), static_cast<quint8>(rpt.at(1)));
                        appt->setField(QStringLiteral("siboRepeatFirstDay"), readLe16(rpt, 2));
                        appt->setField(QStringLiteral("siboRepeatLastDay"), readLe16(rpt, 4));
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

    // Repeat info (type 5) references its entry by the entry record's file offset;
    // collect both and link them after the walk (either can come first).
    QMap<int, OrganizerEntry*> entryByOffset;
    QList<QByteArray> repeatRecords;

    int seen = 0;
    for (int pos = headerSize; pos + 2 <= fileData.size();) {
        const int recordOffset = pos;                 // offset of the type/length word
        const std::size_t beforeCount = m_entries.size();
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

        if (recType == 5 && recData.size() >= 5) {
            repeatRecords.append(recData);            // linked to its entry below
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
            int textEnd = 9;
            const QString text = readQStr(recData, 9, &textEnd);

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
            appt->setField(QStringLiteral("crossedOut"), (attrs & 0x02) == 0);
            captureAlarmMemo(appt, attrs, recData, textEnd);
            m_entries.push_back(std::unique_ptr<OrganizerEntry>(appt));
        } else if (recType == 2 && recData.size() >= 8) {
            auto *appt = new AppointmentEntry();
            const quint16 day = readLe16(recData, 0);
            const quint16 displayMin = readLe16(recData, 2);
            const quint8 attrs = static_cast<quint8>(recData.at(4));
            const quint8 entryCode = static_cast<quint8>(recData.at(5));
            const quint8 style = static_cast<quint8>(recData.at(6));
            int textEnd = 7;
            const QString text = readQStr(recData, 7, &textEnd);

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
            appt->setField(QStringLiteral("crossedOut"), (attrs & 0x02) == 0);
            captureAlarmMemo(appt, attrs, recData, textEnd);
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
            int textEnd = 10;
            const QString text = readQStr(recData, 10, &textEnd);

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
            ann->setField(QStringLiteral("crossedOut"), (attrs & 0x02) == 0);
            captureAlarmMemo(ann, attrs, recData, textEnd);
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
            int textEnd = 15;
            const QString text = readQStr(recData, 15, &textEnd);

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
            captureAlarmMemo(todo, attrs, recData, textEnd);
            m_entries.push_back(std::unique_ptr<OrganizerEntry>(todo));
        } else if (recType == 9 && recData.size() >= 3
                   && static_cast<quint8>(recData.at(0)) == 0xFF) {
            // To-do list definition: offset 0 = 0xFF, offset 1 = internal code,
            // offset 2 = cstr list name. The default list often has an empty name,
            // so keep it with a fallback label rather than dropping it (otherwise
            // there would be no list to assign to-dos to).
            const quint8 code = static_cast<quint8>(recData.at(1));
            int nameEnd = 2;
            while (nameEnd < recData.size() && recData.at(nameEnd) != '\0') ++nameEnd;
            QString name = PsionText::decode(recData.mid(2, nameEnd - 2)).trimmed();
            if (name.isEmpty())
                name = tr("To-do list %1").arg(code);
            m_todoLists.insert(code, name);
        }

        // If this record created an entry (types 1-4), remember its file offset so
        // a type-5 repeat record can be linked to it.
        if (m_entries.size() > beforeCount)
            entryByOffset.insert(recordOffset, m_entries.back().get());

        ++seen;
        emit progressChanged(seen, totalRecords);
    }

    // Link repeat (type 5) records to their entries and decode the rule. The raw
    // record is kept on the entry so it round-trips losslessly on writeback.
    int linkedRepeats = 0;
    for (const QByteArray &raw : repeatRecords) {
        const quint8 repeatByte = static_cast<quint8>(raw.at(0));
        const int posOff = repeatPosFieldOffset(repeatByte);
        if (posOff < 0 || posOff + 4 > raw.size()) continue;
        const int assocOffset = static_cast<int>(readLe32(raw, posOff));
        OrganizerEntry *entry = entryByOffset.value(assocOffset, nullptr);
        if (!entry) continue;

        entry->setField(QStringLiteral("siboRepeatRaw"), raw);
        entry->setField(QStringLiteral("repeatType"), static_cast<int>(repeatByte & 0x07));
        entry->setField(QStringLiteral("repeatNextOnly"), (repeatByte & 0x08) != 0);
        entry->setField(QStringLiteral("repeatInterval"),
                        static_cast<int>(static_cast<quint8>(raw.at(1))) + 1);
        const quint16 endDay = readLe16(raw, 2);
        if (endDay != 0xFFFF) {
            const QDate endDate = siboDayToDate(endDay);
            if (endDate.isValid())
                entry->setField(QStringLiteral("repeatEndDate"), endDate);
        }
        if ((repeatByte & 0x07) == 1 && raw.size() >= 7)     // weekly: weekday mask
            entry->setField(QStringLiteral("repeatWeekdays"),
                            static_cast<int>(static_cast<quint8>(raw.at(5))));
        if ((repeatByte & 0x07) == 3 && raw.size() >= 10)    // monthly-by-day: 5 week masks
            entry->setField(QStringLiteral("repeatMonthlyMasks"),  // 1st,2nd,3rd,4th,last
                            raw.mid(5, 5));
        ++linkedRepeats;
    }
    if (!repeatRecords.isEmpty())
        qWarning().noquote() << "[SiboParser] repeat records:" << repeatRecords.size()
                             << "linked to entries:" << linkedRepeats;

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

    // Encode one field's value by its DBF type into the record bytes.
    auto appendField = [](QByteArray &rec, quint8 ft, const QVariant &v) {
        switch (ft) {
        case DbfWord: appendLe16(rec, static_cast<quint16>(v.toInt())); break;
        case DbfLong: appendLe32(rec, static_cast<quint32>(v.toInt())); break;
        case DbfReal: {
            const double d = v.toDouble();
            quint64 bits;
            std::memcpy(&bits, &d, sizeof(bits));
            appendLe16(rec, static_cast<quint16>(bits & 0xFFFF));
            appendLe16(rec, static_cast<quint16>((bits >> 16) & 0xFFFF));
            appendLe16(rec, static_cast<quint16>((bits >> 32) & 0xFFFF));
            appendLe16(rec, static_cast<quint16>((bits >> 48) & 0xFFFF));
            break;
        }
        default:      rec.append(writeQStr(v.toString())); break;   // qstr
        }
    };

    for (OrganizerEntry *entry : contacts) {
        if (!entry || entry->type() != OrganizerEntry::Type::Contact) continue;

        const QVariantList raw = entry->field(QStringLiteral("siboDbfRawFields")).toList();
        // Per-field edited values (schema-adaptive editing). When present these
        // are authoritative; otherwise we fall back to the legacy role fields for
        // entries persisted before per-field editing existed, then to the raw
        // original bytes so unmodelled columns survive untouched.
        const QVariantList vals = entry->field(QStringLiteral("siboDataValues")).toList();

        QByteArray rec;
        for (int fi = 0; fi < fieldCount; ++fi) {
            const quint8 ft = schema.fieldTypes.at(fi);
            const int fixed = dbfFixedFieldSize(ft);
            if (fi < vals.size() && vals.at(fi).isValid()) {
                appendField(rec, ft, vals.at(fi));             // edited / decoded value
            } else if (ft == DbfQStr && isRole(fi)) {
                rec.append(writeQStr(roleString(entry, fi)));  // legacy role override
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

// Overwrite the name (cstr at data offset 2) of a 42-byte type-9 to-do list
// record in place. The name shares the 2..18 region with the code repeat at
// offset 19, so it is capped at 16 characters.
static void patchTodoListName(QByteArray &data, const QString &name)
{
    if (data.size() < 19) return;
    for (int i = 2; i <= 18; ++i) data[i] = '\0';
    const QByteArray n = PsionText::encode(name).left(16);
    for (int i = 0; i < n.size(); ++i) data[2 + i] = n[i];
}

// 42-byte type-9 to-do list definition for @p code/@p name, based on an existing
// list's bytes when available (preserving its default settings) or sane defaults.
static QByteArray buildTodoListRecord(const QByteArray &templateData, quint8 code,
                                      const QString &name)
{
    QByteArray d = templateData;
    if (d.size() != 42) { d = QByteArray(42, '\0'); d[21] = 0x0A; }  // display in views
    d[0] = static_cast<char>(0xFF);
    d[1] = static_cast<char>(code);
    d[19] = static_cast<char>(code);
    patchTodoListName(d, name);
    return d;
}

// Type-11 descriptive record: marker $6C, count, then the list codes in order.
static QByteArray buildTodoListOrderRecord(const QList<quint8> &codes)
{
    QByteArray d;
    d.append(static_cast<char>(0x6C));
    d.append(static_cast<char>(codes.size()));
    for (quint8 c : codes) d.append(static_cast<char>(c));
    return d;
}

bool SiboParser::writeAgenda(const QString &filePath,
                             const QList<OrganizerEntry*> &appointments,
                             const QList<OrganizerEntry*> &todos,
                             AgendaVariant variant,
                             const QString &templatePath,
                             const QMap<quint8, QString> &todoLists)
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
    // When the caller supplies a desired to-do list set, reconcile the type-9
    // list definitions (rename existing, drop removed) and rewrite the type-11
    // display-order record; new lists are appended afterwards.
    quint8 todoListCode = 0;
    bool haveTodoList = false;
    const bool manageLists = (variant != AgendaVariant::Series3t && !todoLists.isEmpty());
    QByteArray listTemplate;        // an existing type-9 record's bytes (for new lists)
    QList<quint8> emittedListCodes; // in template order
    for (int pos = headerSize; pos + 2 <= templateData.size();) {
        const quint16 recHeader = readLe16(templateData, pos);
        const quint8 recType = static_cast<quint8>((recHeader >> 12) & 0x0F);
        const int recLen = recHeader & 0x0FFF;
        if (pos + 2 + recLen > templateData.size()) break;
        const int dataStart = pos + 2;

        if (variant != AgendaVariant::Series3t && recType == 9 && recLen >= 2
            && static_cast<quint8>(templateData.at(dataStart)) == 0xFF) {
            const quint8 code = static_cast<quint8>(templateData.at(dataStart + 1));
            if (listTemplate.isEmpty()) listTemplate = templateData.mid(dataStart, recLen);
            if (!haveTodoList) { todoListCode = code; haveTodoList = true; }
            if (manageLists) {
                // Keep every existing list (renaming the ones we know) so to-dos
                // referencing a list are never orphaned; deletion isn't supported.
                QByteArray d = templateData.mid(dataStart, recLen);
                if (todoLists.contains(code))
                    patchTodoListName(d, todoLists.value(code));
                appendRecord(out, 9, d);
                emittedListCodes.append(code);
                pos += 2 + recLen;
                continue;
            }
        }

        // The type-11 display-order record is rewritten when managing lists.
        if (manageLists && recType == 11 && recLen >= 1
            && static_cast<quint8>(templateData.at(dataStart)) == 0x6C) {
            pos += 2 + recLen;
            continue;
        }

        if (recType != 0 && !isEntryType(recType))
            out.append(templateData.mid(pos, 2 + recLen));

        pos += 2 + recLen;
    }

    if (manageLists) {
        // Append any newly-created lists, then the rewritten display order.
        for (auto it = todoLists.constBegin(); it != todoLists.constEnd(); ++it) {
            if (emittedListCodes.contains(it.key())) continue;
            appendRecord(out, 9, buildTodoListRecord(listTemplate, it.key(), it.value()));
            emittedListCodes.append(it.key());
        }
        appendRecord(out, 11, buildTodoListOrderRecord(emittedListCodes));
        if (!emittedListCodes.isEmpty()) { todoListCode = emittedListCodes.first(); haveTodoList = true; }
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
        // (offset-in-output, raw type-5 data) for repeating entries, emitted after
        // all entries so the positions reference stable offsets.
        QList<QPair<int, QByteArray>> repeatToEmit;
        auto registerRepeat = [&](int off, const QByteArray &raw) {
            if (!raw.isEmpty()) repeatToEmit.append(qMakePair(off, raw));
        };

        for (OrganizerEntry *entry : appointments) {
            if (!entry) continue;
            QByteArray rec;

            const bool isAnniv = entry->type() == OrganizerEntry::Type::Anniversary;
            const auto *appt = dynamic_cast<AppointmentEntry*>(entry);
            const bool isAllDay = isAnniv || (appt && appt->isAllDay());

            const quint16 day = dateToSiboDay(entry->startDateTime().date());
            // attrs bits: 0=single, 1=pending, 2=show in year view, 3=no alarm
            // part, 4=no memo part. 0x1F = a single, pending entry with neither an
            // alarm nor a memo part following. Bit 0 is cleared for a repeating
            // entry (a separate type-5 record carries the recurrence).
            const QByteArray repeatRaw = entry->field(QStringLiteral("siboRepeatRaw")).toByteArray();
            const QByteArray alarmRaw  = entry->field(QStringLiteral("siboAlarmRaw")).toByteArray();
            const QByteArray memoRaw   = entry->field(QStringLiteral("siboMemoRaw")).toByteArray();
            quint8 attrs = 0x1F;
            if (!repeatRaw.isEmpty()) attrs &= static_cast<quint8>(~0x01); // repeating
            if (entry->field(QStringLiteral("crossedOut")).toBool())
                attrs &= static_cast<quint8>(~0x02);                       // crossed out
            if (!alarmRaw.isEmpty())  attrs &= static_cast<quint8>(~0x08); // alarm part follows
            if (!memoRaw.isEmpty())   attrs &= static_cast<quint8>(~0x10); // memo part follows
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
                rec.append(alarmRaw);
                rec.append(memoRaw);
                const int off = out.size();
                appendRecord(out, 3, rec);
                registerRepeat(off, repeatRaw);
                continue;
            }

            if (isAllDay) {
                appendLe16(rec, day);
                appendLe16(rec, 0xFFFF);
                rec.append(static_cast<char>(attrs));
                rec.append(static_cast<char>(entryCode));
                rec.append(static_cast<char>(style));
                rec.append(writeQStr(entry->summary()));
                rec.append(alarmRaw);
                rec.append(memoRaw);
                const int off = out.size();
                appendRecord(out, 2, rec);
                registerRepeat(off, repeatRaw);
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
                rec.append(alarmRaw);
                rec.append(memoRaw);
                const int off = out.size();
                appendRecord(out, 1, rec);
                registerRepeat(off, repeatRaw);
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
            const QByteArray repeatRaw = entry->field(QStringLiteral("siboRepeatRaw")).toByteArray();
            const QByteArray alarmRaw  = entry->field(QStringLiteral("siboAlarmRaw")).toByteArray();
            const QByteArray memoRaw   = entry->field(QStringLiteral("siboMemoRaw")).toByteArray();
            quint8 attrs = 0x1F;
            if (todo && todo->isCompleted())
                attrs &= static_cast<quint8>(~0x02);
            if (!repeatRaw.isEmpty()) attrs &= static_cast<quint8>(~0x01); // repeating
            if (!alarmRaw.isEmpty())  attrs &= static_cast<quint8>(~0x08); // alarm part follows
            if (!memoRaw.isEmpty())   attrs &= static_cast<quint8>(~0x10); // memo part follows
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
            const quint8 todoStyle = static_cast<quint8>(
                entry->field(QStringLiteral("siboStyle")).toUInt() & 0xFF);
            rec.append(static_cast<char>(todoStyle));      // offset 14: text style
            rec.append(writeQStr(entry->summary()));       // offset 15: text
            rec.append(alarmRaw);
            rec.append(memoRaw);
            const int off = out.size();
            appendRecord(out, 4, rec);
            registerRepeat(off, repeatRaw);
        }

        // Emit the repeat (type-5) records, patching each "position of associated
        // entry" to the offset where we wrote that entry.
        for (const auto &pr : repeatToEmit) {
            QByteArray raw = pr.second;
            const int posOff = repeatPosFieldOffset(static_cast<quint8>(raw.at(0)));
            if (posOff >= 0 && posOff + 4 <= raw.size())
                qToLittleEndian<quint32>(static_cast<quint32>(pr.first),
                                         reinterpret_cast<uchar*>(raw.data() + posOff));
            appendRecord(out, 5, raw);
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
