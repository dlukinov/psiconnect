#pragma once

#include <QAbstractTableModel>
#include <QList>
#include <memory>

class OrganizerEntry;

/**
 * Qt table model wrapping a list of OrganizerEntry objects.
 * Used to display organizer data in QTableView widgets.
 */
class OrganizerModel : public QAbstractTableModel
{
    Q_OBJECT

public:
    // Which column set to present. Contacts and to-dos have their own fields and
    // would look wrong in the generic event columns (Start/End/…).
    enum Kind { Events, Contacts, Todos };

    enum Column {
        ColType = 0,
        ColSummary,
        ColStartDate,
        ColEndDate,
        ColDescription,
        ColCount
    };

    enum ContactColumn {
        CcLast = 0,
        CcFirst,
        CcPhone,
        CcEmail,
        CcCount
    };

    enum TodoColumn {
        TdTask = 0,
        TdDue,
        TdPriority,
        TdDone,
        TdList,
        TdCount
    };

    explicit OrganizerModel(QObject *parent = nullptr);
    OrganizerModel(Kind kind, QObject *parent);

    void setEntries(const QList<OrganizerEntry*> &entries);
    void clear();
    OrganizerEntry* entryAt(int row) const;
    int entryCount() const;
    QList<OrganizerEntry*> entries() const;
    void addEntry(OrganizerEntry *entry);
    bool removeEntryAt(int row);

    // QAbstractTableModel interface
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value,
                 int role = Qt::EditRole) override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;

private:
    Kind m_kind{Events};
    QList<OrganizerEntry*> m_entries;
};
