#include "BackupSelectionDialog.h"

#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QTableWidget>
#include <QVBoxLayout>

BackupSelectionDialog::BackupSelectionDialog(const QList<BackupManager::BackupEntry> &entries,
                                             QWidget *parent)
    : QDialog(parent)
    , m_entries(entries)
    , m_table(new QTableWidget(this))
{
    setWindowTitle(tr("Select Backup to Restore"));
    resize(700, 420);

    auto *root = new QVBoxLayout(this);
    root->addWidget(new QLabel(tr("Choose a backup copy for restore. Toggle Sticky to protect backups from retention cleanup."), this));

    m_table->setColumnCount(4);
    m_table->setHorizontalHeaderLabels({tr("Backup"), tr("Created"), tr("Drives"), tr("Sticky")});
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    fillTable();
    if (m_table->rowCount() > 0) m_table->selectRow(0);
    root->addWidget(m_table, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}

void BackupSelectionDialog::fillTable()
{
    m_table->setRowCount(m_entries.size());
    for (int i = 0; i < m_entries.size(); ++i) {
        const auto &e = m_entries[i];
        auto *nameItem = new QTableWidgetItem(e.name);
        nameItem->setData(Qt::UserRole, e.path);
        m_table->setItem(i, 0, nameItem);
        m_table->setItem(i, 1, new QTableWidgetItem(e.createdAt.toString(Qt::DefaultLocaleShortDate)));
        m_table->setItem(i, 2, new QTableWidgetItem(e.drives.join(QStringLiteral(", "))));

        auto *stickyItem = new QTableWidgetItem;
        stickyItem->setFlags(stickyItem->flags() | Qt::ItemIsUserCheckable);
        stickyItem->setCheckState(e.sticky ? Qt::Checked : Qt::Unchecked);
        m_table->setItem(i, 3, stickyItem);
    }
}

QString BackupSelectionDialog::selectedBackupPath() const
{
    const int row = m_table->currentRow();
    if (row < 0) return {};
    auto *item = m_table->item(row, 0);
    if (!item) return {};
    return item->data(Qt::UserRole).toString();
}

QList<QPair<QString, bool>> BackupSelectionDialog::stickyUpdates() const
{
    QList<QPair<QString, bool>> updates;
    for (int i = 0; i < m_table->rowCount(); ++i) {
        const auto *nameItem = m_table->item(i, 0);
        const auto *stickyItem = m_table->item(i, 3);
        if (!nameItem || !stickyItem) continue;
        updates.append({nameItem->data(Qt::UserRole).toString(), stickyItem->checkState() == Qt::Checked});
    }
    return updates;
}
