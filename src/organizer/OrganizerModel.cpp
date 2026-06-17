#include "OrganizerModel.h"
#include "OrganizerEntry.h"
#include <QLocale>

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
