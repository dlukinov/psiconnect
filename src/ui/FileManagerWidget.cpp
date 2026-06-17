#include "FileManagerWidget.h"
#include "core/ConnectionManager.h"
#include "core/PlpConnection.h"

#include "rfsv.h"
#include "plpdirent.h"
#include "drive.h"
#include "Enum.h"

#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

FileManagerWidget::FileManagerWidget(ConnectionManager *cm, QWidget *parent)
    : QWidget(parent)
    , m_connectionManager(cm)
{
    setupUi();
    onDeviceDisconnected();
}

void FileManagerWidget::setupUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);

    auto *toolbar = new QHBoxLayout;
    m_refreshBtn = new QPushButton(tr("Refresh"), this);
    m_getBtn     = new QPushButton(tr("Get (copy to PC)"), this);
    m_putBtn     = new QPushButton(tr("Put (copy to PDA)"), this);
    m_deleteBtn  = new QPushButton(tr("Delete"), this);

    toolbar->addWidget(m_refreshBtn);
    toolbar->addWidget(m_getBtn);
    toolbar->addWidget(m_putBtn);
    toolbar->addWidget(m_deleteBtn);
    toolbar->addStretch();

    m_tree = new QTreeWidget(this);
    m_tree->setHeaderLabels({ tr("Name"), tr("Size"), tr("Modified"), tr("Attributes") });
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_tree->setRootIsDecorated(true);

    m_statusLabel = new QLabel(this);
    m_progressBar = new QProgressBar(this);
    m_progressBar->setVisible(false);
    m_progressBar->setRange(0, 100);

    root->addLayout(toolbar);
    root->addWidget(m_tree, 1);
    root->addWidget(m_statusLabel);
    root->addWidget(m_progressBar);

    connect(m_refreshBtn, &QPushButton::clicked, this, &FileManagerWidget::refreshDrives);
    connect(m_tree, &QTreeWidget::itemExpanded, this, &FileManagerWidget::onItemExpanded);
    connect(m_tree, &QTreeWidget::currentItemChanged,
            this, [this](QTreeWidgetItem *item) {
        // Enable Get/Delete only when a file (not a drive root or directory) is selected
        const bool isFile = item
            && !item->data(0, Qt::UserRole + 1).toString().isEmpty()
            && item->childCount() == 0;  // directories have a placeholder child
        m_getBtn->setEnabled(isFile && m_connectionManager->isConnected());
        m_deleteBtn->setEnabled(isFile && m_connectionManager->isConnected());
    });
    connect(m_getBtn,    &QPushButton::clicked, this, &FileManagerWidget::onGetFile);
    connect(m_putBtn,    &QPushButton::clicked, this, &FileManagerWidget::onPutFile);
    connect(m_deleteBtn, &QPushButton::clicked, this, &FileManagerWidget::onDeleteFile);
}

void FileManagerWidget::onDeviceConnected()
{
    m_refreshBtn->setEnabled(true);
    m_putBtn->setEnabled(true);
    refreshDrives();
}

void FileManagerWidget::onDeviceDisconnected()
{
    m_tree->clear();
    m_refreshBtn->setEnabled(false);
    m_getBtn->setEnabled(false);
    m_putBtn->setEnabled(false);
    m_deleteBtn->setEnabled(false);
    m_statusLabel->setText(tr("Not connected."));
}

void FileManagerWidget::refreshDrives()
{
    m_tree->clear();
    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) {
        m_statusLabel->setText(tr("No connection"));
        return;
    }

    // Query drive list using plptools RFSV API
    Drive drive;
    uint32_t drivesBitset = 0;
    if (fs->devlist(drivesBitset) != RFSV::E_PSI_GEN_NONE) {
        m_statusLabel->setText(tr("Failed to list drives"));
        return;
    }

    m_statusLabel->clear();
    for (int d = 0; d < 26; ++d) {
        if (!(drivesBitset & (1u << d))) continue;
        const char letter = 'A' + d;
        Drive driveInfo;
        if (fs->devinfo(letter, driveInfo) != RFSV::E_PSI_GEN_NONE) continue;

        auto *driveItem = new QTreeWidgetItem(m_tree);
        driveItem->setText(0, QString(QLatin1Char(letter)) + QLatin1String(":"));
        driveItem->setText(1, QString::number(driveInfo.getSize() / 1024) + QLatin1String(" KB total"));
        driveItem->setData(0, Qt::UserRole, QString(QLatin1Char(letter)));
        // Placeholder child to show expand arrow
        driveItem->addChild(new QTreeWidgetItem({ tr("Loading…") }));
    }
    // Expand all drives automatically so the user sees content immediately
    m_tree->expandAll();
    m_statusLabel->setText(tr("%1 drive(s) found.").arg(m_tree->topLevelItemCount()));}

void FileManagerWidget::onItemExpanded(QTreeWidgetItem *item)
{
    if (item->childCount() == 1
        && item->child(0)->text(0) == tr("Loading…")) {
        item->takeChildren();
        const QString driveLetter = item->data(0, Qt::UserRole).toString();
        if (!driveLetter.isEmpty())
            populateDrive(item, driveLetter);
        else {
            const QString path = item->data(0, Qt::UserRole + 1).toString();
            populateDirectory(item, path);
        }
    }
}

void FileManagerWidget::populateDrive(QTreeWidgetItem *driveItem, const QString &driveLetter)
{
    populateDirectory(driveItem, driveLetter + QLatin1String(":\\"));
}

void FileManagerWidget::populateDirectory(QTreeWidgetItem *parent, const QString &path)
{
    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    PlpDir entries;
    const QString pattern = path + QLatin1String("*");
    if (fs->dir(pattern.toStdString().c_str(), entries) != RFSV::E_PSI_GEN_NONE)
        return;

    for (const auto &entry : entries) {
        auto *item = new QTreeWidgetItem(parent);
        const QString name = QString::fromStdString(entry.getName());
        item->setText(0, name);
        item->setText(1, QString::number(entry.getSize()));
        // Date/time from PsiTime
        item->setText(2, QString());
        const bool isDir = (entry.getAttr() & RFSV::PSI_A_DIR) != 0;
        if (isDir) {
            item->setData(0, Qt::UserRole + 1, path + name + QLatin1Char('\\'));
            item->addChild(new QTreeWidgetItem({ tr("Loading…") }));
        } else {
            item->setData(0, Qt::UserRole + 1, path + name);
        }
    }
}

void FileManagerWidget::onGetFile()
{
    auto *item = m_tree->currentItem();
    if (!item) return;
    const QString remotePath = item->data(0, Qt::UserRole + 1).toString();
    if (remotePath.isEmpty()) return;

    const QString localPath = QFileDialog::getSaveFileName(
        this, tr("Save File As"), item->text(0));
    if (localPath.isEmpty()) return;

    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    m_progressBar->setVisible(true);
    m_progressBar->setValue(0);
    m_statusLabel->setText(tr("Copying %1\u2026").arg(item->text(0)));

    const Enum<RFSV::errs> err = fs->copyFromPsion(remotePath.toStdString().c_str(),
                                                    localPath.toStdString().c_str(),
                                                    nullptr, nullptr);
    m_progressBar->setVisible(false);
    if (err == RFSV::E_PSI_GEN_NONE) {
        m_statusLabel->setText(tr("File saved to %1").arg(localPath));
    } else {
        QMessageBox::warning(this, tr("Error"),
            tr("Failed to copy %1 (error %2)").arg(remotePath)
               .arg(QString::fromStdString(err.toString())));
        m_statusLabel->clear();
    }
}

void FileManagerWidget::onPutFile()
{
    const QString localPath = QFileDialog::getOpenFileName(this, tr("Select File to Copy"));
    if (localPath.isEmpty()) return;

    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    // Copy to C:\Documents\ on PDA
    const QFileInfo fi(localPath);
    const std::string remotePath =
        std::string("C:\\Documents\\") + fi.fileName().toStdString();

    m_progressBar->setVisible(true);
    m_progressBar->setValue(0);
    m_statusLabel->setText(tr("Copying %1 to PDA\u2026").arg(fi.fileName()));

    const Enum<RFSV::errs> err = fs->copyToPsion(localPath.toStdString().c_str(),
                                                  remotePath.c_str(), nullptr, nullptr);
    m_progressBar->setVisible(false);
    if (err == RFSV::E_PSI_GEN_NONE) {
        m_statusLabel->setText(tr("Copied to %1").arg(
            QString::fromStdString(remotePath)));
        refreshDrives();
    } else {
        QMessageBox::warning(this, tr("Error"),
            tr("Failed to copy file (error %1)").arg(
                QString::fromStdString(err.toString())));
        m_statusLabel->clear();
    }
}

void FileManagerWidget::onDeleteFile()
{
    auto *item = m_tree->currentItem();
    if (!item) return;
    const QString remotePath = item->data(0, Qt::UserRole + 1).toString();
    if (remotePath.isEmpty()) return;

    if (QMessageBox::question(this, tr("Delete File"),
            tr("Delete %1 on the PDA?").arg(item->text(0))) != QMessageBox::Yes)
        return;

    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    const Enum<RFSV::errs> err = fs->remove(remotePath.toStdString().c_str());
    if (err == RFSV::E_PSI_GEN_NONE) {
        delete item;
    } else {
        QMessageBox::warning(this, tr("Error"),
            tr("Delete failed (error %1)").arg(
                QString::fromStdString(err.toString())));
    }
}
