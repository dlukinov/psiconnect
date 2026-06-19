#include "OrganizerModel.h"
#include "OrganizerEntry.h"
#include <QLocale>
#include <QDate>
#include <QDateTime>
#include <QFont>

namespace {

// Render a Psion Agenda entry's style in the list: the style byte carries
// bold/underline/italic, and a crossed-out entry (or a completed to-do) is shown
// struck through. Returns an invalid QVariant when the entry has no styling, so
// the view keeps its default font.
QVariant entryFont(const OrganizerEntry *e, const QFont &base)
{
    const int style = e->field(QStringLiteral("siboStyle")).toInt();
    const bool bold      = (style & 0x01) != 0;
    const bool underline = (style & 0x02) != 0;
    const bool italic    = (style & 0x20) != 0;
    const bool crossed   = (e->type() == OrganizerEntry::Type::Todo)
                               ? e->field(QStringLiteral("completed")).toBool()
                               : e->field(QStringLiteral("crossedOut")).toBool();
    if (!bold && !underline && !italic && !crossed) return {};

    QFont f = base;
    if (bold)      f.setBold(true);
    if (underline) f.setUnderline(true);
    if (italic)    f.setItalic(true);
    if (crossed)   f.setStrikeOut(true);
    return f;
}

// Human-readable recurrence summary for the Repeat column, from the fields
// decoded by SiboParser (repeatType/interval/end + weekly weekday mask).
QString repeatDescription(const OrganizerEntry *e)
{
    const QVariant rt = e->field(QStringLiteral("repeatType"));
    if (!rt.isValid()) return {};
    const int interval = qMax(1, e->field(QStringLiteral("repeatInterval")).toInt());

    QString base;
    auto every = [&](const QString &unit, const QString &one) {
        return interval == 1 ? one : OrganizerModel::tr("Every %1 %2").arg(interval).arg(unit);
    };
    switch (rt.toInt()) {
    case 0: base = every(OrganizerModel::tr("days"),   OrganizerModel::tr("Daily"));   break;
    case 1: base = every(OrganizerModel::tr("weeks"),  OrganizerModel::tr("Weekly"));  break;
    case 2:
    case 3: base = every(OrganizerModel::tr("months"), OrganizerModel::tr("Monthly")); break;
    case 4: base = every(OrganizerModel::tr("years"),  OrganizerModel::tr("Yearly"));  break;
    default: return {};
    }

    const QDate end = e->field(QStringLiteral("repeatEndDate")).toDate();
    if (end.isValid())
        base += OrganizerModel::tr(" until %1").arg(end.toString(QLocale().dateFormat(QLocale::ShortFormat)));
    return base;
}

// DBF "real" fields are doubles; everything else displays as given. A qstr is a
// string, word/long are integers.
QString dataValueToString(const QVariant &v)
{
    if (v.type() == QVariant::Double)
        return QLocale().toString(v.toDouble());
    return v.toString();
}

} // namespace

OrganizerModel::OrganizerModel(QObject *parent)
    : QAbstractTableModel(parent)
{}

OrganizerModel::OrganizerModel(Kind kind, QObject *parent)
    : QAbstractTableModel(parent)
    , m_kind(kind)
{}

void OrganizerModel::setEntries(const QList<OrganizerEntry*> &entries)
{
    beginResetModel();
    m_entries = entries;
    endResetModel();
}

void OrganizerModel::clear()
{
    beginResetModel();
    m_entries.clear();
    endResetModel();
}

void OrganizerModel::setDataColumns(const QStringList &labels, const QVector<quint8> &types)
{
    beginResetModel();
    m_dataLabels = labels;
    m_dataTypes = types;
    endResetModel();
}

quint8 OrganizerModel::columnType(int column) const
{
    if (m_kind == Contacts && hasDataColumns()
        && column >= 0 && column < m_dataTypes.size())
        return m_dataTypes.at(column);
    return 3;   // qstr (fixed contact columns are all text)
}

QString OrganizerModel::dataLabel(int column) const
{
    if (m_kind == Contacts && hasDataColumns()
        && column >= 0 && column < m_dataLabels.size())
        return m_dataLabels.at(column);
    return QString();
}

OrganizerEntry* OrganizerModel::entryAt(int row) const
{
    if (row < 0 || row >= m_entries.size()) return nullptr;
    return m_entries.at(row);
}

int OrganizerModel::entryCount() const { return m_entries.size(); }
QList<OrganizerEntry*> OrganizerModel::entries() const { return m_entries; }

void OrganizerModel::addEntry(OrganizerEntry *entry)
{
    if (!entry) return;
    const int row = m_entries.size();
    beginInsertRows(QModelIndex(), row, row);
    m_entries.append(entry);
    endInsertRows();
}

bool OrganizerModel::removeEntryAt(int row)
{
    if (row < 0 || row >= m_entries.size()) return false;
    beginRemoveRows(QModelIndex(), row, row);
    m_entries.removeAt(row);
    endRemoveRows();
    return true;
}

void OrganizerModel::refresh()
{
    if (m_entries.isEmpty()) return;
    emit dataChanged(index(0, 0), index(m_entries.size() - 1, columnCount() - 1),
                     { Qt::DisplayRole, Qt::FontRole, Qt::CheckStateRole });
}

int OrganizerModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid()) return 0;
    return m_entries.size();
}

int OrganizerModel::columnCount(const QModelIndex &parent) const
{
    if (parent.isValid()) return 0;
    switch (m_kind) {
    case Contacts: return hasDataColumns() ? m_dataLabels.size() : static_cast<int>(CcCount);
    case Todos:    return static_cast<int>(TdCount);
    default:       return static_cast<int>(ColCount);
    }
}

QVariant OrganizerModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid()) return {};

    const OrganizerEntry *e = m_entries.value(index.row());
    if (!e) return {};

    // Reflect the entry's Agenda style (bold/italic/underline) and crossed-out
    // state as the cell font.
    if (role == Qt::FontRole)
        return entryFont(e, QFont());

    // "Done" checkbox for the to-do view.
    if (role == Qt::CheckStateRole && m_kind == Todos && index.column() == TdDone)
        return e->field(QStringLiteral("completed")).toBool() ? Qt::Checked : Qt::Unchecked;

    if (role != Qt::DisplayRole && role != Qt::UserRole && role != Qt::EditRole) return {};

    if (role == Qt::UserRole) return QVariant::fromValue(static_cast<quintptr>(reinterpret_cast<uintptr_t>(e)));

    if (m_kind == Contacts) {
        // Schema-adaptive columns: one column per Data-file field, read from the
        // entry's decoded per-field values.
        if (hasDataColumns()) {
            const QVariantList vals = e->field(QStringLiteral("siboDataValues")).toList();
            const int col = index.column();
            if (col < 0 || col >= vals.size()) return {};
            if (role == Qt::EditRole) return vals.at(col);
            return dataValueToString(vals.at(col));
        }
        switch (index.column()) {
        case CcLast:  return e->field(QStringLiteral("lastName")).toString();
        case CcFirst: return e->field(QStringLiteral("firstName")).toString();
        case CcPhone: return e->field(QStringLiteral("phone")).toString();
        case CcEmail: return e->field(QStringLiteral("email")).toString();
        default:      return {};
        }
    }

    const bool edit = (role == Qt::EditRole);

    if (m_kind == Todos) {
        switch (index.column()) {
        case TdTask: return e->summary();
        case TdDue:
            if (edit)   // real date editor: round-trips through setData
                return e->startDateTime().isValid() ? e->startDateTime().date()
                                                    : QDate::currentDate();
            return e->startDateTime().isValid()
                       ? e->startDateTime().date().toString(QLocale().dateFormat(QLocale::ShortFormat))
                       : QString{};
        case TdPriority: return e->field(QStringLiteral("priority")).toInt();
        case TdDone: return {};   // shown via the checkbox
        case TdList: return e->field(QStringLiteral("todoListName")).toString();
        default:     return {};
        }
    }

    switch (index.column()) {
    case ColType:        return OrganizerEntry::typeToString(e->type());
    case ColSummary:     return e->summary();
    case ColStartDate:
        if (edit)
            return e->startDateTime().isValid() ? e->startDateTime() : QDateTime::currentDateTime();
        return e->startDateTime().isValid()
                   ? e->startDateTime().toString(QLocale().dateTimeFormat(QLocale::ShortFormat))
                   : QString{};
    case ColEndDate:
        if (edit)
            return e->endDateTime().isValid() ? e->endDateTime() : QDateTime::currentDateTime();
        return e->endDateTime().isValid()
                   ? e->endDateTime().toString(QLocale().dateTimeFormat(QLocale::ShortFormat))
                   : QString{};
    case ColDescription: return e->description();
    case ColRepeat:      return repeatDescription(e);
    default:             return {};
    }
}

bool OrganizerModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    if (!index.isValid()) return false;

    OrganizerEntry *e = m_entries.value(index.row());
    if (!e) return false;

    // "Done" checkbox toggling.
    if (role == Qt::CheckStateRole && m_kind == Todos && index.column() == TdDone) {
        e->setField(QStringLiteral("completed"), value.toInt() == Qt::Checked);
        emit dataChanged(index, index, {Qt::CheckStateRole, Qt::DisplayRole});
        return true;
    }

    if (role != Qt::EditRole) return false;

    if (m_kind == Todos) {
        switch (index.column()) {
        case TdTask:
            e->setSummary(value.toString());
            break;
        case TdDue: {
            const QString s = value.toString();
            if (s.isEmpty()) {
                e->setStartDateTime(QDateTime());      // clear -> undated
            } else {
                QDate d = value.toDate();
                if (!d.isValid()) d = QDate::fromString(s, Qt::ISODate);
                if (!d.isValid()) d = QLocale().toDate(s, QLocale::ShortFormat);
                if (!d.isValid()) return false;
                const QTime t = e->startDateTime().time();
                e->setStartDateTime(QDateTime(d, t.isValid() ? t : QTime(0, 0)));
            }
            break;
        }
        case TdPriority:
            e->setField(QStringLiteral("priority"), value.toInt());
            break;
        default:
            return false;   // Done via checkbox; List is read-only
        }
        emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
        return true;
    }

    if (m_kind == Contacts) {
        // Schema-adaptive columns: write the value back into the entry's per-field
        // list, coercing to the field's DBF type so writeback encodes it correctly.
        if (hasDataColumns()) {
            const int col = index.column();
            if (col < 0 || col >= m_dataTypes.size()) return false;
            QVariantList vals = e->field(QStringLiteral("siboDataValues")).toList();
            while (vals.size() <= col) vals.append(QVariant());
            switch (m_dataTypes.at(col)) {
            case 0: case 1: vals[col] = value.toInt();    break;   // word / long
            case 2:         vals[col] = value.toDouble(); break;   // real
            default:        vals[col] = value.toString(); break;   // qstr
            }
            e->setField(QStringLiteral("siboDataValues"), vals);
            emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
            return true;
        }
        switch (index.column()) {
        case CcLast:  e->setField(QStringLiteral("lastName"), value.toString());  break;
        case CcFirst: e->setField(QStringLiteral("firstName"), value.toString()); break;
        case CcPhone: e->setField(QStringLiteral("phone"), value.toString());     break;
        case CcEmail: e->setField(QStringLiteral("email"), value.toString());     break;
        default: return false;
        }
        emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
        return true;
    }

    switch (index.column()) {
    case ColSummary:
        e->setSummary(value.toString());
        break;
    case ColStartDate: {
        QDateTime dt = value.toDateTime();
        if (!dt.isValid()) {
            dt = QDateTime::fromString(value.toString(), Qt::ISODate);
        }
        if (!dt.isValid()) return false;
        e->setStartDateTime(dt);
        break;
    }
    case ColEndDate: {
        QDateTime dt = value.toDateTime();
        if (!dt.isValid()) {
            dt = QDateTime::fromString(value.toString(), Qt::ISODate);
        }
        if (!dt.isValid()) return false;
        e->setEndDateTime(dt);
        break;
    }
    case ColDescription:
        e->setDescription(value.toString());
        break;
    default:
        return false;
    }

    emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
    return true;
}

Qt::ItemFlags OrganizerModel::flags(const QModelIndex &index) const
{
    if (!index.isValid()) return Qt::NoItemFlags;
    Qt::ItemFlags f = QAbstractTableModel::flags(index);
    if (m_kind == Contacts) {
        f |= Qt::ItemIsEditable;   // every contact column is editable
        return f;
    }
    if (m_kind == Todos) {
        switch (index.column()) {
        case TdTask: case TdDue: case TdPriority: f |= Qt::ItemIsEditable; break;
        case TdDone: f |= Qt::ItemIsUserCheckable; break;
        default: break;            // List is read-only
        }
        return f;
    }
    if (index.column() == ColSummary || index.column() == ColStartDate
        || index.column() == ColEndDate || index.column() == ColDescription) {
        f |= Qt::ItemIsEditable;
    }
    return f;
}

QVariant OrganizerModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
    if (m_kind == Contacts) {
        if (hasDataColumns()) {
            if (section < 0 || section >= m_dataLabels.size()) return {};
            const QString label = m_dataLabels.at(section);
            return label.isEmpty() ? tr("Field %1").arg(section + 1) : label;
        }
        switch (section) {
        case CcLast:  return tr("Last name");
        case CcFirst: return tr("First name");
        case CcPhone: return tr("Phone");
        case CcEmail: return tr("Email");
        default:      return {};
        }
    }
    if (m_kind == Todos) {
        switch (section) {
        case TdTask:     return tr("Task");
        case TdDue:      return tr("Due");
        case TdPriority: return tr("Priority");
        case TdDone:     return tr("Done");
        case TdList:     return tr("List");
        default:         return {};
        }
    }
    switch (section) {
    case ColType:        return tr("Type");
    case ColSummary:     return tr("Summary");
    case ColStartDate:   return tr("Start");
    case ColEndDate:     return tr("End");
    case ColDescription: return tr("Description");
    case ColRepeat:      return tr("Repeat");
    default:             return {};
    }
}
