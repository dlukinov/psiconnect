#pragma once

#include <QAbstractTableModel>
#include <QList>
#include <QStringList>
#include <QVector>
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
        ColRepeat,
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

    /**
     * Drive the Contacts view from a SIBO Data file's actual schema: @p labels
     * are the column headers and @p types the per-field DBF types (0=word,
     * 1=long, 2=real, 3=qstr). When set, the Contacts view shows one column per
     * field (reading/writing each entry's "siboDataValues") instead of the fixed
     * Last/First/Phone/Email columns. Pass empty lists to restore the fixed view
     * (e.g. for EPOC contacts). Only meaningful for Kind == Contacts.
     */
    void setDataColumns(const QStringList &labels, const QVector<quint8> &types);
    bool hasDataColumns() const { return !m_dataLabels.isEmpty(); }
    /** DBF type of a Contacts column (0=word,1=long,2=real,3=qstr); qstr otherwise. */
    quint8 columnType(int column) const;
    /** Raw schema label of a Contacts column ("" if unlabeled / not schema-driven). */
    QString dataLabel(int column) const;
    OrganizerEntry* entryAt(int row) const;
    int entryCount() const;
    QList<OrganizerEntry*> entries() const;
    void addEntry(OrganizerEntry *entry);
    bool removeEntryAt(int row);
    /** Re-emit dataChanged for all rows (after an entry was edited in place). */
    void refresh();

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

    // Active SIBO Data-file schema for the Contacts view (empty = fixed columns).
    QStringList     m_dataLabels;
    QVector<quint8> m_dataTypes;
};
