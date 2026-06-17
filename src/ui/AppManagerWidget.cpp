#include "AppManagerWidget.h"
#include "core/ConnectionManager.h"
#include "core/PlpConnection.h"
#include "core/PdaProfile.h"

#include "rpcs.h"
#include "rfsv.h"
#include "Enum.h"
#include "psiprocess.h"

#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

AppManagerWidget::AppManagerWidget(ConnectionManager *cm, QWidget *parent)
    : QWidget(parent)
    , m_connectionManager(cm)
{
    setupUi();
    onDeviceDisconnected();
}

void AppManagerWidget::setupUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);

    auto *toolbar = new QHBoxLayout;
    m_refreshBtn = new QPushButton(tr("Refresh"), this);
    m_installBtn = new QPushButton(tr("Install .sis / .app…"), this);
    m_removeBtn  = new QPushButton(tr("Remove"), this);
    toolbar->addWidget(m_refreshBtn);
    toolbar->addWidget(m_installBtn);
    toolbar->addWidget(m_removeBtn);
    toolbar->addStretch();

    m_installedList = new QListWidget(this);

    m_statusLabel = new QLabel(this);
    m_progress    = new QProgressBar(this);
    m_progress->setVisible(false);
    m_progress->setRange(0, 100);

    root->addLayout(toolbar);
    root->addWidget(new QLabel(tr("<b>Installed Applications</b>"), this));
    root->addWidget(m_installedList, 1);
    root->addWidget(m_statusLabel);
    root->addWidget(m_progress);

    connect(m_refreshBtn, &QPushButton::clicked, this, &AppManagerWidget::onRefreshInstalled);
    connect(m_installBtn, &QPushButton::clicked, this, &AppManagerWidget::onInstallFromFile);
    connect(m_removeBtn,  &QPushButton::clicked, this, &AppManagerWidget::onRemoveApp);
}

void AppManagerWidget::onDeviceConnected()
{
    m_refreshBtn->setEnabled(true);
    m_installBtn->setEnabled(true);
    onRefreshInstalled();
}

void AppManagerWidget::onDeviceDisconnected()
{
    m_installedList->clear();
    m_refreshBtn->setEnabled(false);
    m_installBtn->setEnabled(false);
    m_removeBtn->setEnabled(false);
    m_statusLabel->setText(tr("Not connected."));
}

void AppManagerWidget::onRefreshInstalled()
{
    m_installedList->clear();
    RPCS *rpc = m_connectionManager->connection()->rpcsHandle();
    if (!rpc) {
        m_statusLabel->setText(tr("No connection"));
        return;
    }

    // Enumerate running processes / installed apps via RPCS
    processList procs;
    if (rpc->queryPrograms(procs) != RFSV::E_PSI_GEN_NONE) {
        m_statusLabel->setText(tr("Failed to list applications"));
        return;
    }

    for (auto &proc : procs) {
        const QString name = QString::fromLatin1(proc.getName());
        auto *item = new QListWidgetItem(name, m_installedList);
        item->setData(Qt::UserRole, name);
    }

    m_statusLabel->setText(tr("%1 application(s) found").arg(m_installedList->count()));
    connect(m_installedList, &QListWidget::currentRowChanged,
            this, [this](int row) { m_removeBtn->setEnabled(row >= 0); });
}

void AppManagerWidget::onInstallFromFile()
{
    const QString filePath = QFileDialog::getOpenFileName(
        this, tr("Select Application Package"),
        {},
        tr("Psion Applications (*.sis *.app);;SIS packages (*.sis);;SIBO apps (*.app);;All files (*)"));
    if (filePath.isEmpty()) return;

    auto *profile = m_connectionManager->activeProfile();
    const bool isEpoc = !profile || (profile->platform() == PsionPlatform::EPOC);

    m_progress->setVisible(true);
    m_progress->setValue(10);
    m_statusLabel->setText(tr("Installing %1…").arg(QFileInfo(filePath).fileName()));

    if (isEpoc) {
        // Use plptools sisinstall for EPOC .sis packages
        QProcess installer;
        installer.start(QStringLiteral("sisinstall"),
                        { QStringLiteral("127.0.0.1"),
                          QString::number(PlpConnection::DEFAULT_PORT),
                          filePath });
        installer.waitForFinished(30000);
        const int code = installer.exitCode();
        m_progress->setVisible(false);
        if (code == 0) {
            m_statusLabel->setText(tr("Installation successful."));
            onRefreshInstalled();
        } else {
            QMessageBox::warning(this, tr("Installation Failed"),
                tr("sisinstall exited with code %1.\n%2")
                .arg(code)
                .arg(QString::fromLocal8Bit(installer.readAllStandardError())));
            m_statusLabel->clear();
        }
    } else {
        // SIBO: copy the .app file to the device via RFSV
        RFSV *fs = m_connectionManager->connection()->rfsvHandle();
        if (!fs) { m_progress->setVisible(false); return; }
        const QFileInfo fi(filePath);
        const std::string dest = std::string("M:\\APP\\") + fi.fileName().toStdString();
        const Enum<RFSV::errs> err = fs->copyToPsion(
            filePath.toStdString().c_str(), dest.c_str(), nullptr, nullptr);
        m_progress->setVisible(false);
        if (err == RFSV::E_PSI_GEN_NONE) {
            m_statusLabel->setText(tr("Copied %1 to %2")
                .arg(fi.fileName(), QString::fromStdString(dest)));
            onRefreshInstalled();
        } else {
            QMessageBox::warning(this, tr("Installation Failed"),
                tr("Copy failed (error %1)").arg(
                    QString::fromStdString(err.toString())));
            m_statusLabel->clear();
        }
    }
}

void AppManagerWidget::onRemoveApp()
{
    auto *item = m_installedList->currentItem();
    if (!item) return;
    QMessageBox::information(this, tr("Remove Application"),
        tr("Removing '%1' requires manually deleting the application files "
           "from the Psion using the File Manager.\n\n"
           "EPOC SIS uninstall support is planned for a future release.")
        .arg(item->text()));
}
