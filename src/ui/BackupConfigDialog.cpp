#include "BackupConfigDialog.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QVBoxLayout>

BackupConfigDialog::BackupConfigDialog(const QStringList &availableDrives,
                                       const QStringList &selectedDrives,
                                       const QStringList &excludePatterns,
                                       int backupLimit,
                                       QWidget *parent)
    : QDialog(parent)
    , m_driveList(new QListWidget(this))
    , m_excludeEdit(new QPlainTextEdit(this))
    , m_limitSpin(new QSpinBox(this))
{
    setWindowTitle(tr("Backup Configuration"));
    resize(520, 420);

    auto *root = new QVBoxLayout(this);
    root->addWidget(new QLabel(tr("Select drives to include in backup:"), this));

    for (const QString &d : availableDrives) {
        auto *item = new QListWidgetItem(d, m_driveList);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(selectedDrives.contains(d) ? Qt::Checked : Qt::Unchecked);
    }
    root->addWidget(m_driveList, 1);

    auto *form = new QFormLayout;
    m_limitSpin->setRange(1, 100);
    m_limitSpin->setValue(backupLimit > 0 ? backupLimit : 3);
    form->addRow(tr("Maximum non-sticky backups:"), m_limitSpin);
    root->addLayout(form);

    root->addWidget(new QLabel(tr("Exclude files/patterns (one wildcard pattern per line, e.g. *.tmp or M:\\PRIVATE\\*):"), this));
    m_excludeEdit->setPlainText(excludePatterns.join(QLatin1Char('\n')));
    m_excludeEdit->setPlaceholderText(tr("*.tmp\n*.bak\nM:\\PRIVATE\\*"));
    root->addWidget(m_excludeEdit, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}

QStringList BackupConfigDialog::selectedDrives() const
{
    QStringList out;
    for (int i = 0; i < m_driveList->count(); ++i) {
        auto *item = m_driveList->item(i);
        if (item->checkState() == Qt::Checked) {
            out.append(item->text());
        }
    }
    return out;
}

QStringList BackupConfigDialog::excludePatterns() const
{
    QStringList out;
    const QStringList lines = m_excludeEdit->toPlainText().split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString t = line.trimmed();
        if (!t.isEmpty()) out.append(t);
    }
    return out;
}

int BackupConfigDialog::backupLimit() const
{
    return m_limitSpin->value();
}
