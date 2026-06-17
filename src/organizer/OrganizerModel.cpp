#include "OrganizerModel.h"
#include "OrganizerEntry.h"
#include <QLocale>
#include <QDateTime>

OrganizerModel::OrganizerModel(QObject *parent)
    : QAbstractTableModel(parent)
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
    return ColCount;
}

QVariant OrganizerModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid()) return {};
    if (role != Qt::DisplayRole && role != Qt::UserRole) return {};

    const OrganizerEntry *e = m_entries.value(index.row());
    if (!e) return {};

    if (role == Qt::UserRole) return QVariant::fromValue(static_cast<quintptr>(reinterpret_cast<uintptr_t>(e)));

    switch (index.column()) {
    case ColType:        return OrganizerEntry::typeToString(e->type());
    case ColSummary:     return e->summary();
    case ColStartDate:   return e->startDateTime().isValid()
                              ? e->startDateTime().toString(QLocale().dateTimeFormat(QLocale::ShortFormat))
                             : QString{};
    case ColEndDate:     return e->endDateTime().isValid()
                              ? e->endDateTime().toString(QLocale().dateTimeFormat(QLocale::ShortFormat))
                             : QString{};
    case ColDescription: return e->description();
    default:             return {};
    }
}

bool OrganizerModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    if (!index.isValid() || role != Qt::EditRole) return false;

    OrganizerEntry *e = m_entries.value(index.row());
    if (!e) return false;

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
    if (index.column() == ColSummary || index.column() == ColStartDate
        || index.column() == ColEndDate || index.column() == ColDescription) {
        f |= Qt::ItemIsEditable;
    }
    return f;
}

QVariant OrganizerModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
    switch (section) {
    case ColType:        return tr("Type");
    case ColSummary:     return tr("Summary");
    case ColStartDate:   return tr("Start");
    case ColEndDate:     return tr("End");
    case ColDescription: return tr("Description");
    default:             return {};
    }
}
