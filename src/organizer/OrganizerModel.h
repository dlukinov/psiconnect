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
    enum Column {
        ColType = 0,
        ColSummary,
        ColStartDate,
        ColEndDate,
        ColDescription,
        ColCount
    };

    explicit OrganizerModel(QObject *parent = nullptr);

    void setEntries(const QList<OrganizerEntry*> &entries);
    void clear();
    OrganizerEntry* entryAt(int row) const;
    int entryCount() const;
    QList<OrganizerEntry*> entries() const;

    // QAbstractTableModel interface
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;

private:
    QList<OrganizerEntry*> m_entries;
};
