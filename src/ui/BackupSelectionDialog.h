#pragma once

#include <QDialog>
#include <QList>

#include "../core/BackupManager.h"

QT_BEGIN_NAMESPACE
class QTableWidget;
class QTableWidgetItem;
QT_END_NAMESPACE

class BackupSelectionDialog : public QDialog
{
    Q_OBJECT

public:
    explicit BackupSelectionDialog(const QList<BackupManager::BackupEntry> &entries,
                                   QWidget *parent = nullptr);

    QString selectedBackupPath() const;
    QList<QPair<QString, bool>> stickyUpdates() const;

private:
    void fillTable();

    QList<BackupManager::BackupEntry> m_entries;
    QTableWidget *m_table;
};
