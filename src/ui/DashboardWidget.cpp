#include "DashboardWidget.h"
#include "core/PdaProfile.h"
#include "core/ProfileManager.h"
#include "core/ConnectionManager.h"
#include "core/PlpConnection.h"
#include "core/BackupManager.h"
#include "BackupConfigDialog.h"
#include "BackupSelectionDialog.h"
#include "BackupTransferDialog.h"

#include "rpcs.h"
#include "rfsv.h"
#include "drive.h"
#include "Enum.h"

#include <QtConcurrent/QtConcurrentRun>
#include <QLocale>

#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QDir>
#include <QTimer>

DashboardWidget::DashboardWidget(ProfileManager *pm,
                                  ConnectionManager *cm,
                                  QWidget *parent)
    : QWidget(parent)
    , m_profileManager(pm)
    , m_connectionManager(cm)
    , m_infoWatcher(new QFutureWatcher<DeviceInfoWidget::DeviceData>(this))
{
    setupUi();
    refreshProfiles();
    connect(m_infoWatcher, &QFutureWatcher<DeviceInfoWidget::DeviceData>::finished,
            this, &DashboardWidget::onDeviceInfoReady);
}

void DashboardWidget::setupUi()
{
    auto *root = new QHBoxLayout(this);
    root->setContentsMargins(16, 16, 16, 16);

    // ── Profile list panel ────────────────────────────────────────────────────
    auto *listPanel = new QWidget(this);
    auto *listLayout = new QVBoxLayout(listPanel);
    listLayout->setContentsMargins(0, 0, 0, 0);

    auto *listLabel = new QLabel(tr("<b>PDA Profiles</b>"), listPanel);
    m_profileList = new QListWidget(listPanel);

    auto *newBtn = new QPushButton(tr("+ New Profile"), listPanel);
    connect(newBtn, &QPushButton::clicked, this, &DashboardWidget::newProfileRequested);

    listLayout->addWidget(listLabel);
    listLayout->addWidget(m_profileList, 1);
    listLayout->addWidget(newBtn);

    // ── Detail panel ──────────────────────────────────────────────────────────
    auto *detailPanel = new QWidget(this);
    auto *detailLayout = new QVBoxLayout(detailPanel);

    m_statusLabel = new QLabel(tr("<span style='color:gray'>Not connected</span>"), detailPanel);
    m_statusLabel->setTextFormat(Qt::RichText);
    m_statusLabel->setStyleSheet(QStringLiteral("font-size: 15px; padding: 8px 0;"));

    m_detailGroup = new QGroupBox(tr("Profile Details"), detailPanel);
    auto *detailForm = new QVBoxLayout(m_detailGroup);
    m_deviceInfoLabel = new QLabel(tr("Select a profile to see details."), m_detailGroup);
    m_deviceInfoLabel->setWordWrap(true);
    detailForm->addWidget(m_deviceInfoLabel);

    auto *btnRow = new QHBoxLayout;
    m_connectBtn    = new QPushButton(tr("Connect"),    detailPanel);
    m_disconnectBtn = new QPushButton(tr("Disconnect"), detailPanel);
    m_refreshInfoBtn = new QPushButton(tr("Refresh Info"), detailPanel);
    m_backupSettingsBtn = new QPushButton(tr("Backup Settings"), detailPanel);
    m_backupBtn     = new QPushButton(tr("Backup"), detailPanel);
    m_restoreBtn    = new QPushButton(tr("Restore"), detailPanel);
    m_editBtn       = new QPushButton(tr("Edit…"),      detailPanel);
    m_deleteBtn     = new QPushButton(tr("Delete"),     detailPanel);

    m_disconnectBtn->setEnabled(false);
    m_refreshInfoBtn->setEnabled(false);
    m_backupSettingsBtn->setEnabled(false);
    m_backupBtn->setEnabled(false);
    m_restoreBtn->setEnabled(false);
    m_connectBtn->setEnabled(false);
    m_editBtn->setEnabled(false);
    m_deleteBtn->setEnabled(false);

    btnRow->addWidget(m_connectBtn);
    btnRow->addWidget(m_disconnectBtn);
    btnRow->addWidget(m_refreshInfoBtn);
    btnRow->addWidget(m_backupSettingsBtn);
    btnRow->addWidget(m_backupBtn);
    btnRow->addWidget(m_restoreBtn);
    btnRow->addStretch();
    btnRow->addWidget(m_editBtn);
    btnRow->addWidget(m_deleteBtn);

    detailLayout->addWidget(m_statusLabel);
    detailLayout->addWidget(m_detailGroup);
    detailLayout->addLayout(btnRow);

    // Scrollable device-info panel, shown after connect
    auto *infoScroll = new QScrollArea(detailPanel);
    infoScroll->setWidgetResizable(true);
    infoScroll->setFrameShape(QFrame::NoFrame);
    m_deviceInfoWidget = new DeviceInfoWidget;
    infoScroll->setWidget(m_deviceInfoWidget);
    detailLayout->addWidget(infoScroll, 1);

    root->addWidget(listPanel, 1);
    root->addWidget(detailPanel, 2);

    connect(m_profileList, &QListWidget::currentRowChanged,
            this, &DashboardWidget::onProfileSelectionChanged);
    connect(m_connectBtn,    &QPushButton::clicked, this, &DashboardWidget::onConnectClicked);
    connect(m_disconnectBtn, &QPushButton::clicked, this, &DashboardWidget::disconnectRequested);
    connect(m_refreshInfoBtn, &QPushButton::clicked, this, &DashboardWidget::onRefreshDeviceInfoClicked);
    connect(m_backupSettingsBtn, &QPushButton::clicked, this, &DashboardWidget::onBackupSettingsClicked);
    connect(m_backupBtn,     &QPushButton::clicked, this, &DashboardWidget::onBackupClicked);
    connect(m_restoreBtn,    &QPushButton::clicked, this, &DashboardWidget::onRestoreClicked);
    connect(m_editBtn,       &QPushButton::clicked, this, &DashboardWidget::onEditClicked);
    connect(m_deleteBtn,     &QPushButton::clicked, this, &DashboardWidget::onDeleteClicked);
}

void DashboardWidget::refreshProfiles()
{
    m_profileList->clear();
    for (auto *p : m_profileManager->profiles()) {
        auto *item = new QListWidgetItem(p->name(), m_profileList);
        item->setData(Qt::UserRole, p->uid());
    }
}

PdaProfile* DashboardWidget::selectedProfile() const
{
    const auto *item = m_profileList->currentItem();
    if (!item) return nullptr;
    return m_profileManager->findByUid(item->data(Qt::UserRole).toString());
}

void DashboardWidget::onProfileSelectionChanged()
{
    PdaProfile *p = selectedProfile();
    if (!p) {
        m_deviceInfoLabel->setText(tr("Select a profile to see details."));
        m_connectBtn->setEnabled(false);
        m_editBtn->setEnabled(false);
        m_deleteBtn->setEnabled(false);
        return;
    }

    m_deviceInfoLabel->setText(
        tr("<b>%1</b><br>"
           "Platform: %2 &nbsp; Model: %3<br>"
           "Serial: %4<br>"
           "Last port: %5<br>"
           "Vault: %6<br>"
           "Last connected: %7<br>"
           "Last synced: %8")
        .arg(p->name(),
             platformToString(p->platform()),
             modelToString(p->model()),
             p->serialNumber().isEmpty() ? tr("—") : p->serialNumber(),
             p->lastPort().isEmpty()     ? tr("—") : p->lastPort(),
             p->vaultPath().isEmpty()    ? tr("—") : p->vaultPath(),
             p->lastConnected().isValid()
                 ? p->lastConnected().toString(QLocale().dateTimeFormat()) : tr("Never"),
             p->lastSynced().isValid()
                 ? p->lastSynced().toString(QLocale().dateTimeFormat()) : tr("Never")));

    m_connectBtn->setEnabled(!m_connectionManager->isConnected());
    m_editBtn->setEnabled(true);
    m_deleteBtn->setEnabled(true);
}

void DashboardWidget::onConnectClicked()
{
    PdaProfile *p = selectedProfile();
    if (!p) return;
    const QString port = p->lastPort().isEmpty()
                         ? QStringLiteral("/dev/ttyS0")
                         : p->lastPort();
    emit connectRequested(p, port);
}

void DashboardWidget::onEditClicked()
{
    if (auto *p = selectedProfile())
        emit editProfileRequested(p);
}

void DashboardWidget::onDeleteClicked()
{
    PdaProfile *p = selectedProfile();
    if (!p) return;
    const auto btn = QMessageBox::question(this, tr("Delete Profile"),
        tr("Delete profile \"%1\"? This cannot be undone.").arg(p->name()));
    if (btn != QMessageBox::Yes) return;
    m_profileManager->removeProfile(p->uid());
    refreshProfiles();
}

void DashboardWidget::onDeviceConnected(PdaProfile *profile)
{
    m_statusLabel->setText(tr("<span style='color:#27ae60'>&#9679; Connected: <b>%1</b></span>")
                           .arg(profile->name()));
    m_connectBtn->setEnabled(false);
    m_disconnectBtn->setEnabled(true);
    m_refreshInfoBtn->setEnabled(true);
    m_backupSettingsBtn->setEnabled(true);
    m_backupBtn->setEnabled(true);
    m_restoreBtn->setEnabled(true);
    m_infoRetryCount = 0;
    // Delay first fetch slightly to avoid racing late-initializing handles.
    QTimer::singleShot(400, this, &DashboardWidget::fetchDeviceInfo);
}

void DashboardWidget::onDeviceDisconnected()
{
    m_deviceInfoWidget->clear();
    m_statusLabel->setText(tr("<span style='color:gray'>&#9679; Not connected</span>"));
    m_connectBtn->setEnabled(selectedProfile() != nullptr);
    m_disconnectBtn->setEnabled(false);
    m_refreshInfoBtn->setEnabled(false);
    m_backupSettingsBtn->setEnabled(false);
    m_backupBtn->setEnabled(false);
    m_restoreBtn->setEnabled(false);
    m_infoRetryCount = 0;
}

void DashboardWidget::onRefreshDeviceInfoClicked()
{
    m_infoRetryCount = 0;
    fetchDeviceInfo();
}

void DashboardWidget::onBackupSettingsClicked()
{
    if (!m_connectionManager->isConnected()) return;
    auto *profile = m_connectionManager->activeProfile();
    if (!profile) profile = selectedProfile();
    if (!profile) return;

    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    QStringList availableDrives;
    uint32_t drivesBitset = 0;
    if (fs->devlist(drivesBitset) == RFSV::E_PSI_GEN_NONE) {
        for (int d = 0; d < 26; ++d) {
            if (drivesBitset & (1u << d)) {
                availableDrives.append(QString(QChar('A' + d)));
            }
        }
    }

    if (availableDrives.isEmpty()) {
        QMessageBox::warning(this, tr("Backup Settings"), tr("No drives found on device."));
        return;
    }

    QStringList selected = profile->backupDrives();
    if (selected.isEmpty()) {
        selected = availableDrives;
    }

    BackupConfigDialog cfg(availableDrives,
                           selected,
                           profile->backupExcludePatterns(),
                           profile->backupLimit(),
                           this);
    if (cfg.exec() != QDialog::Accepted) return;

    if (cfg.selectedDrives().isEmpty()) {
        QMessageBox::warning(this, tr("Backup Settings"), tr("Select at least one drive for backup."));
        return;
    }

    profile->setBackupDrives(cfg.selectedDrives());
    profile->setBackupExcludePatterns(cfg.excludePatterns());
    profile->setBackupLimit(cfg.backupLimit());
    m_profileManager->save();
    QMessageBox::information(this, tr("Backup Settings"), tr("Backup settings saved for this device."));
}

void DashboardWidget::onBackupClicked()
{
    if (!m_connectionManager->isConnected()) return;
    auto *profile = m_connectionManager->activeProfile();
    if (!profile) profile = selectedProfile();
    if (!profile) return;

    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    QStringList availableDrives;
    uint32_t drivesBitset = 0;
    if (fs->devlist(drivesBitset) == RFSV::E_PSI_GEN_NONE) {
        for (int d = 0; d < 26; ++d) {
            if (drivesBitset & (1u << d)) {
                availableDrives.append(QString(QChar('A' + d)));
            }
        }
    }
    if (availableDrives.isEmpty()) {
        QMessageBox::warning(this, tr("Backup"), tr("No drives found on device."));
        return;
    }

    // First backup requires configuration.
    if (profile->backupDrives().isEmpty()) {
        BackupConfigDialog cfg(availableDrives,
                               availableDrives,
                               profile->backupExcludePatterns(),
                               profile->backupLimit(),
                               this);
        if (cfg.exec() != QDialog::Accepted) return;
        if (cfg.selectedDrives().isEmpty()) {
            QMessageBox::warning(this, tr("Backup"), tr("Select at least one drive for backup."));
            return;
        }
        profile->setBackupDrives(cfg.selectedDrives());
        profile->setBackupExcludePatterns(cfg.excludePatterns());
        profile->setBackupLimit(cfg.backupLimit());
        m_profileManager->save();
    }

    const QDateTime now = QDateTime::currentDateTime();
    const QString backupRoot = BackupManager::backupRootPath(profile);
    const QString dirName = BackupManager::backupDirectoryName(profile->name(), now);
    const QString backupDir = backupRoot + QLatin1Char('/') + dirName;
    QDir().mkpath(backupDir);

    BackupTransferDialog dlg(fs,
                             BackupTransferDialog::Mode::Backup,
                             profile->backupDrives(),
                             profile->backupExcludePatterns(),
                             backupDir,
                             this);
    dlg.exec();

    if (!dlg.isCancelled()) {
        BackupManager::writeMetadata(backupDir, profile->name(), now, profile->backupDrives(), false);
        BackupManager::applyRetention(profile, profile->backupLimit());
        QMessageBox::information(this, tr("Backup"), tr("Backup completed:\n%1").arg(backupDir));
    }
}

void DashboardWidget::onRestoreClicked()
{
    if (!m_connectionManager->isConnected()) return;
    auto *profile = m_connectionManager->activeProfile();
    if (!profile) profile = selectedProfile();
    if (!profile) return;

    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    const auto backups = BackupManager::listBackups(profile);
    if (backups.isEmpty()) {
        QMessageBox::information(this, tr("Restore"), tr("No backups found for this device."));
        return;
    }

    BackupSelectionDialog pick(backups, this);
    if (pick.exec() != QDialog::Accepted) return;

    const auto updates = pick.stickyUpdates();
    for (const auto &u : updates) {
        BackupManager::updateSticky(u.first, u.second);
    }

    const QString selectedBackup = pick.selectedBackupPath();
    if (selectedBackup.isEmpty()) {
        QMessageBox::warning(this, tr("Restore"), tr("Select a backup to restore."));
        return;
    }

    if (QMessageBox::question(this,
                              tr("Confirm Restore"),
                              tr("This will copy backed-up files to the device and replace existing files. Continue?"),
                              QMessageBox::Yes | QMessageBox::No,
                              QMessageBox::No) != QMessageBox::Yes) {
        return;
    }

    BackupTransferDialog dlg(fs,
                             BackupTransferDialog::Mode::Restore,
                             {},
                             {},
                             selectedBackup,
                             this);
    dlg.exec();
}

// ── Device info fetcher ───────────────────────────────────────────────────────

static QString battStateStr(int s)
{
    switch (s) {
    case RPCS::PSI_BATT_GOOD:    return QObject::tr("Good");
    case RPCS::PSI_BATT_LOW:     return QObject::tr("Low");
    case RPCS::PSI_BATT_VERYLOW: return QObject::tr("Very Low");
    case RPCS::PSI_BATT_DEAD:    return QObject::tr("Dead");
    default:                     return QObject::tr("Unknown");
    }
}

static int battPercent(unsigned long voltage, unsigned long maxVoltage)
{
    if (maxVoltage == 0) return -1;
    return qBound(0, static_cast<int>(voltage * 100 / maxVoltage), 100);
}

void DashboardWidget::fetchDeviceInfo()
{
    if (!m_connectionManager->isConnected()) return;
    if (m_infoWatcher->isRunning()) return;

    auto *conn = m_connectionManager->connection();
    if (!conn) return;

    RPCS *rpc = conn->rpcsHandle();
    RFSV *fs  = conn->rfsvHandle();
    if (!fs) return;

    QFuture<DeviceInfoWidget::DeviceData> fut = QtConcurrent::run([rpc, fs]() {
        DeviceInfoWidget::DeviceData d;

        // ── Machine info (EPOC/RPCS32 only; SIBO returns E_PSI_NOT_SIBO) ─────
        RPCS::machineInfo mi{};
        const bool hasMachineInfo = rpc
            && (rpc->getMachineInfo(mi) == RFSV::E_PSI_GEN_NONE);

        if (hasMachineInfo) {
            d.machineName = QString::fromLatin1(mi.machineName);
            d.machineType = QString::fromStdString(mi.machineType.toString());
            d.romVersion  = QStringLiteral("%1.%2 (build %3)")
                            .arg(mi.romMajor).arg(mi.romMinor).arg(mi.romBuild);
            d.ramTotal    = mi.ramSize;
            d.ramFree     = mi.ramFree;
            d.ramDisk     = mi.ramDiskSize;

            d.mainBattery.statusText    = battStateStr(mi.mainBatteryStatus);
            d.mainBattery.percent       = battPercent(mi.mainBatteryVoltage,
                                                      mi.mainBatteryMaxVoltage);
            d.mainBattery.voltage       = mi.mainBatteryVoltage;
            d.mainBattery.externalPower = mi.externalPower;

            d.backupBattery.statusText  = battStateStr(mi.backupBatteryStatus);
            d.backupBattery.percent     = battPercent(mi.backupBatteryVoltage,
                                                      mi.backupBatteryMaxVoltage);
        } else {
            // SIBO/Series 3 — basic identification only
            d.machineType = QObject::tr("SIBO device");
            d.machineName = QObject::tr("(detailed info not available on SIBO)");
            d.romVersion  = QObject::tr("Unavailable");
            d.mainBattery.statusText = QObject::tr("Unknown");
            d.backupBattery.statusText = QObject::tr("Unknown");
        }

        // ── Drive list (works on both SIBO and EPOC) ─────────────────────────
        std::vector<Drive> drives;
        if (fs->drives(drives) == RFSV::E_PSI_GEN_NONE) {
            for (auto &drv : drives) {
                DeviceInfoWidget::DriveInfo di;
                di.letter     = QString(QLatin1Char(drv.getDriveLetter()));
                di.name       = QString::fromStdString(drv.getName());
                di.totalBytes = drv.getSize();
                di.freeBytes  = drv.getSpace();
                di.isRam      = (drv.getMediaType() == MediaType::kRAM);
                d.drives.append(di);
            }
        } else {
            uint32_t drivesBitset = 0;
            if (fs->devlist(drivesBitset) == RFSV::E_PSI_GEN_NONE) {
                for (int i = 0; i < 26; ++i) {
                    if (!(drivesBitset & (1u << i))) continue;
                    const char letter = static_cast<char>('A' + i);
                    Drive drv;
                    if (fs->devinfo(letter, drv) != RFSV::E_PSI_GEN_NONE) continue;

                    DeviceInfoWidget::DriveInfo di;
                    di.letter     = QString(QLatin1Char(letter));
                    di.name       = QString::fromStdString(drv.getName());
                    di.totalBytes = drv.getSize();
                    di.freeBytes  = drv.getSpace();
                    di.isRam      = (drv.getMediaType() == MediaType::kRAM);
                    d.drives.append(di);
                }
            }
        }

        // Psion devices use shared RAM and RAM-drive semantics; drive M:
        // is the best practical source for "RAM" usage in the dashboard.
        // Prefer M:, otherwise fall back to any drive reported as RAM media.
        DeviceInfoWidget::DriveInfo ramDrive;
        bool haveRamDrive = false;
        for (const auto &drv : d.drives) {
            if (drv.letter.compare(QStringLiteral("M"), Qt::CaseInsensitive) == 0) {
                ramDrive = drv;
                haveRamDrive = true;
                break;
            }
        }
        if (!haveRamDrive) {
            for (const auto &drv : d.drives) {
                if (drv.isRam) {
                    ramDrive = drv;
                    haveRamDrive = true;
                    break;
                }
            }
        }
        if (haveRamDrive && ramDrive.totalBytes > 0) {
            d.ramTotal = ramDrive.totalBytes;
            d.ramFree = ramDrive.freeBytes;
            d.ramDisk = ramDrive.totalBytes;
        }

        return d;
    });

    m_infoWatcher->setFuture(fut);
}

void DashboardWidget::onDeviceInfoReady()
{
    if (!m_connectionManager->isConnected()) return;

    const auto data = m_infoWatcher->result();
    m_deviceInfoWidget->populate(data);

    // Retry a few times if data appears incomplete right after connect.
    if (data.drives.isEmpty() && m_infoRetryCount < 3) {
        ++m_infoRetryCount;
        QTimer::singleShot(800, this, &DashboardWidget::fetchDeviceInfo);
    }
}
