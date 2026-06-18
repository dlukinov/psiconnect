#include "OrganizerModel.h"
#include "OrganizerEntry.h"
#include <QLocale>
#include <QDateTime>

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

int OrganizerModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid()) return 0;
    return m_entries.size();
}

int OrganizerModel::columnCount(const QModelIndex &parent) const
{
    if (parent.isValid()) return 0;
    switch (m_kind) {
    case Contacts: return static_cast<int>(CcCount);
    case Todos:    return static_cast<int>(TdCount);
    default:       return static_cast<int>(ColCount);
    }
}

QVariant OrganizerModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid()) return {};

    const OrganizerEntry *e = m_entries.value(index.row());
    if (!e) return {};

    // "Done" checkbox for the to-do view.
    if (role == Qt::CheckStateRole && m_kind == Todos && index.column() == TdDone)
        return e->field(QStringLiteral("completed")).toBool() ? Qt::Checked : Qt::Unchecked;

    if (role != Qt::DisplayRole && role != Qt::UserRole && role != Qt::EditRole) return {};

    if (role == Qt::UserRole) return QVariant::fromValue(static_cast<quintptr>(reinterpret_cast<uintptr_t>(e)));

    if (m_kind == Contacts) {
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
    default:             return {};
    }
}
