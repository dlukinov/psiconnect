#pragma once

#include <QDialog>
#include <QStringList>

QT_BEGIN_NAMESPACE
class QListWidget;
class QPlainTextEdit;
class QSpinBox;
QT_END_NAMESPACE

class BackupConfigDialog : public QDialog
{
    Q_OBJECT

public:
    explicit BackupConfigDialog(const QStringList &availableDrives,
                                const QStringList &selectedDrives,
                                const QStringList &excludePatterns,
                                int backupLimit,
                                QWidget *parent = nullptr);

    QStringList selectedDrives() const;
    QStringList excludePatterns() const;
    int backupLimit() const;

private:
    QListWidget *m_driveList;
    QPlainTextEdit *m_excludeEdit;
    QSpinBox *m_limitSpin;
};
