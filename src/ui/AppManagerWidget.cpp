#include "AppManagerWidget.h"
#include "core/ConnectionManager.h"
#include "core/PlpConnection.h"
#include "core/PdaProfile.h"
#include "core/AppSettings.h"

#include "rpcs.h"
#include "rfsv.h"
#include "plpdirent.h"
#include "drive.h"
#include "Enum.h"
#include "psiprocess.h"

#include <QFileInfo>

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
    connect(m_installedList, &QListWidget::currentRowChanged,
            this, [this](int row) { m_removeBtn->setEnabled(row >= 0); });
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
    m_removeBtn->setEnabled(false);

    // Installed applications are files on the device — NOT running processes (the
    // old code used RPCS queryPrograms, which lists open programs). On EPOC each
    // installed app is a folder under <drive>:\System\Apps\; on SIBO the app
    // files live in \APP\. ROM drives hold built-in apps, so we skip them.
    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) {
        m_statusLabel->setText(tr("No connection"));
        return;
    }

    auto *profile = m_connectionManager->activeProfile();
    const bool isSibo = profile && profile->platform() == PsionPlatform::SIBO;

    uint32_t driveBits = 0;
    if (fs->devlist(driveBits) != RFSV::E_PSI_GEN_NONE) {
        m_statusLabel->setText(tr("Failed to list drives"));
        return;
    }

    auto listDir = [fs](const QString &dirPath, PlpDir &out) -> bool {
        const QString pattern = dirPath + QLatin1String("*");
        return fs->dir(pattern.toStdString().c_str(), out) == RFSV::E_PSI_GEN_NONE;
    };

    int count = 0;
    for (int i = 0; i < 26; ++i) {
        if (!(driveBits & (1u << i))) continue;
        const QString letter = QString(QChar('A' + i));

        Drive info;
        if (fs->devinfo(letter.at(0).toLatin1(), info) != RFSV::E_PSI_GEN_NONE) continue;
        if (info.getMediaType() == MediaType::kROM) continue;   // built-in apps

        PlpDir entries;
        if (isSibo) {
            // SIBO: application files in \APP\ (where this tool installs them too).
            const QString appDir = letter + QStringLiteral(":\\APP\\");
            if (!listDir(appDir, entries)) continue;
            for (auto &e : entries) {
                if (e.isDirectory()) continue;
                const QString name = QString::fromStdString(e.getName());
                if (!name.endsWith(QLatin1String(".app"), Qt::CaseInsensitive) &&
                    !name.endsWith(QLatin1String(".opa"), Qt::CaseInsensitive)) continue;
                auto *item = new QListWidgetItem(tr("%1  (%2:)").arg(name, letter), m_installedList);
                item->setData(Qt::UserRole, appDir + name);
                ++count;
            }
        } else {
            // EPOC: one folder per installed app under \System\Apps\.
            const QString appsDir = letter + QStringLiteral(":\\System\\Apps\\");
            if (!listDir(appsDir, entries)) continue;
            for (auto &e : entries) {
                if (!e.isDirectory()) continue;
                const QString name = QString::fromStdString(e.getName());
                if (name == QLatin1String(".") || name == QLatin1String("..")) continue;
                auto *item = new QListWidgetItem(tr("%1  (%2:)").arg(name, letter), m_installedList);
                item->setData(Qt::UserRole, appsDir + name + QLatin1Char('\\'));
                ++count;
            }
        }
    }

    m_installedList->sortItems();
    m_statusLabel->setText(count == 0
        ? tr("No installed applications found.")
        : tr("%1 installed application(s)").arg(count));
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
        // sisinstall takes just the .sis file — it opens its own connection to
        // ncpd on the default plptools port. (The previous code passed
        // "127.0.0.1 <port> <file>", so sisinstall treated the host as the SIS
        // filename and reported "no such file".) Since it can't be told a port,
        // it only works when our ncpd is on the default port.
        if (AppSettings::ncpdPort() != PlpConnection::DEFAULT_PORT) {
            m_progress->setVisible(false);
            m_statusLabel->clear();
            QMessageBox::warning(this, tr("Installation"),
                tr("Installing .sis packages uses the external <b>sisinstall</b> tool, "
                   "which only connects to the default ncpd port %1. Your ncpd port is "
                   "set to %2.\n\nSet the port back to %1 in Connection → ncpd Settings "
                   "to install .sis packages.")
                   .arg(PlpConnection::DEFAULT_PORT).arg(AppSettings::ncpdPort()));
            return;
        }

        // Use plptools sisinstall for EPOC .sis packages.
        QProcess installer;
        installer.start(QStringLiteral("sisinstall"), { filePath });

        if (!installer.waitForStarted(5000)) {
            m_progress->setVisible(false);
            m_statusLabel->clear();
            QMessageBox::warning(this, tr("Installation Failed"),
                tr("Could not launch 'sisinstall' — is plptools installed and on PATH?"));
            return;
        }
        if (!installer.waitForFinished(120000)) {
            installer.kill();
            m_progress->setVisible(false);
            m_statusLabel->clear();
            QMessageBox::warning(this, tr("Installation Failed"),
                tr("sisinstall did not finish in time and was terminated."));
            return;
        }

        m_progress->setVisible(false);

        // sisinstall (v0.1) writes everything — including errors — to stdout, and
        // returns 0 even when it fails to connect or parse. So combine the streams
        // and treat known failure phrases as failures regardless of the exit code.
        const QString errOut = QString::fromLocal8Bit(installer.readAllStandardError()).trimmed();
        const QString outOut = QString::fromLocal8Bit(installer.readAllStandardOutput()).trimmed();
        const QString output = (errOut + QLatin1Char('\n') + outOut).trimmed();

        static const QStringList kFailureMarkers = {
            QStringLiteral("Could not"), QStringLiteral("Couldn't"),
            QStringLiteral("No such file"), QStringLiteral("bad uid"),
            QStringLiteral("Error "),
        };
        bool looksFailed = false;
        for (const QString &m : kFailureMarkers) {
            if (output.contains(m, Qt::CaseInsensitive)) { looksFailed = true; break; }
        }
        const bool ok = (installer.exitStatus() == QProcess::NormalExit
                         && installer.exitCode() == 0 && !looksFailed);

        if (ok) {
            m_statusLabel->setText(tr("Installation successful."));
            onRefreshInstalled();
        } else {
            QMessageBox::warning(this, tr("Installation Failed"),
                tr("sisinstall could not install the package.\n\n%1")
                .arg(output.isEmpty() ? tr("(no output)") : output));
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
