#include "DashboardWidget.h"
#include "core/PdaProfile.h"
#include "core/ProfileManager.h"
#include "core/ConnectionManager.h"
#include "core/InternetShareManager.h"
#include "core/PlpConnection.h"
#include "core/BackupManager.h"
#include "core/DeviceManifest.h"
#include "core/OpenFileGuard.h"
#include "BackupConfigDialog.h"
#include "BackupSelectionDialog.h"
#include "BackupTransferDialog.h"
#include "FileListMessage.h"

#include "rpcs.h"
#include "rfsv.h"
#include "drive.h"
#include "Enum.h"

#include <QtConcurrent/QtConcurrentRun>
#include <QLocale>

#include <QApplication>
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

namespace {

// RAII guard that marks the connection busy for a whole device operation, so the
// dashboard's device-info poll (a QtConcurrent task) defers instead of touching
// the non-reentrant RFSV/RPCS handles on another thread. Clears on every exit path.
struct DeviceBusyGuard {
    ConnectionManager *cm;
    explicit DeviceBusyGuard(ConnectionManager *c) : cm(c) { cm->setDeviceBusy(true); }
    ~DeviceBusyGuard() { cm->setDeviceBusy(false); }
    DeviceBusyGuard(const DeviceBusyGuard &) = delete;
    DeviceBusyGuard &operator=(const DeviceBusyGuard &) = delete;
};

}

// Give a toggle button its "established" look: a green fill + checkmark when the
// connection/share is up, plain otherwise. The label is always the next action.
static void setToggleState(QPushButton *b, bool established, const QString &text)
{
    b->setText(established ? QStringLiteral("✓  ") + text : text);
    b->setStyleSheet(established
        ? QStringLiteral("QPushButton{background:#27ae60;color:white;font-weight:bold;}")
        : QString());
}

DashboardWidget::DashboardWidget(ProfileManager *pm,
                                  ConnectionManager *cm,
                                  InternetShareManager *sm,
                                  QWidget *parent)
    : QWidget(parent)
    , m_profileManager(pm)
    , m_connectionManager(cm)
    , m_shareManager(sm)
    , m_infoWatcher(new QFutureWatcher<DeviceInfoWidget::DeviceData>(this))
{
    setupUi();
    refreshProfiles();
    connect(m_infoWatcher, &QFutureWatcher<DeviceInfoWidget::DeviceData>::finished,
            this, &DashboardWidget::onDeviceInfoReady);
    // Drives can change size, free space or usability under any page (a restore,
    // an SSD reclaim, uploads in the File Manager): the drive list must follow.
    connect(m_connectionManager, &ConnectionManager::deviceContentsChanged,
            this, &DashboardWidget::markInfoStale);

    // Reflect Internet-share state on the Share button.
    connect(m_shareManager, &InternetShareManager::shareStarting, this,
            [this]() { m_shareOnline = false; updateButtons(); });
    connect(m_shareManager, &InternetShareManager::shareActive, this,
            [this]() { m_shareOnline = true;  updateButtons(); });
    connect(m_shareManager, &InternetShareManager::shareStopped, this,
            [this]() { m_shareOnline = false; updateButtons(); });

    // Refresh the detail panel live when the shown profile changes (e.g. its
    // last-synced timestamp is updated after a sync).
    connect(m_profileManager, &ProfileManager::profileModified, this,
            [this](PdaProfile *p) {
                if (p == selectedProfile())
                    onProfileSelectionChanged();
            });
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
    m_connectBtn    = new QPushButton(tr("Connect"),        detailPanel);
    m_shareBtn      = new QPushButton(tr("Share Internet"), detailPanel);
    m_refreshInfoBtn = new QPushButton(tr("Refresh Info"), detailPanel);
    m_backupSettingsBtn = new QPushButton(tr("Backup Settings"), detailPanel);
    m_backupBtn     = new QPushButton(tr("Backup"), detailPanel);
    m_restoreBtn    = new QPushButton(tr("Restore"), detailPanel);
    m_editBtn       = new QPushButton(tr("Edit…"),      detailPanel);
    m_deleteBtn     = new QPushButton(tr("Delete"),     detailPanel);

    m_shareBtn->setEnabled(false);
    m_refreshInfoBtn->setEnabled(false);
    m_backupSettingsBtn->setEnabled(false);
    m_backupBtn->setEnabled(false);
    m_restoreBtn->setEnabled(false);
    m_connectBtn->setEnabled(false);
    m_editBtn->setEnabled(false);
    m_deleteBtn->setEnabled(false);

    btnRow->addWidget(m_connectBtn);
    btnRow->addWidget(m_shareBtn);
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
    connect(m_shareBtn,      &QPushButton::clicked, this, &DashboardWidget::onShareClicked);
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
    emit profileSelected(p);
    if (!p) {
        m_deviceInfoLabel->setText(tr("Select a profile to see details."));
        m_editBtn->setEnabled(false);
        m_deleteBtn->setEnabled(false);
        updateButtons();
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

    m_editBtn->setEnabled(true);
    m_deleteBtn->setEnabled(true);
    updateButtons();
}

void DashboardWidget::onConnectClicked()
{
    if (m_connectionManager->isConnected()) {   // button acts as Disconnect
        emit disconnectRequested();
        return;
    }
    PdaProfile *p = selectedProfile();
    if (!p) return;
    const QString port = p->lastPort().isEmpty()
                         ? QStringLiteral("/dev/ttyS0")
                         : p->lastPort();
    emit connectRequested(p, port);
}

void DashboardWidget::onShareClicked()
{
    if (m_shareManager->isActive()) {            // button acts as Stop Internet
        m_shareManager->stopShare();
        return;
    }
    PdaProfile *p = selectedProfile();
    if (!p) {
        QMessageBox::information(this, tr("Share Internet"),
                                 tr("Select a PDA profile first."));
        return;
    }
    // Sharing needs the serial port; drop an active file link first.
    if (m_connectionManager->isConnected() || m_connectionManager->isOwnNcpdRunning()) {
        const auto ret = QMessageBox::question(this, tr("Disconnect file link?"),
            tr("Internet sharing needs the serial port, so the current "
               "file/organizer link will be disconnected.\n\nContinue?"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (ret != QMessageBox::Yes) return;
    }
    m_shareManager->startShare(p);
}

void DashboardWidget::updateButtons()
{
    const bool connected = m_connectionManager->isConnected();
    const bool sharing   = m_shareManager && m_shareManager->isActive();
    PdaProfile *p = selectedProfile();

    m_connectBtn->setEnabled(connected || p != nullptr);
    setToggleState(m_connectBtn, connected, connected ? tr("Disconnect") : tr("Connect"));

    m_shareBtn->setEnabled(sharing || p != nullptr);
    setToggleState(m_shareBtn, m_shareOnline,
                   sharing ? tr("Stop Internet") : tr("Share Internet"));

    m_refreshInfoBtn->setEnabled(connected);
    m_backupSettingsBtn->setEnabled(connected);
    m_backupBtn->setEnabled(connected);
    m_restoreBtn->setEnabled(connected);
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
    updateButtons();
    m_infoRetryCount = 0;
    // Delay first fetch slightly to avoid racing late-initializing handles.
    QTimer::singleShot(400, this, &DashboardWidget::fetchDeviceInfo);
}

void DashboardWidget::markInfoStale()
{
    if (!m_connectionManager->isConnected()) return;
    m_infoStale = true;
    // Not straight away: whoever signalled may still be finishing on the device,
    // and the connection takes one user at a time.
    QTimer::singleShot(0, this, &DashboardWidget::refreshIfStale);
}

void DashboardWidget::refreshIfStale()
{
    // Only while on screen: a fetch behind another page could run into what
    // that page is doing on the device.
    if (!m_infoStale || !isVisible() || !m_connectionManager->isConnected()) return;
    if (m_infoWatcher->isRunning()) return;   // onDeviceInfoReady() comes back here
    m_infoStale = false;
    m_infoRetryCount = 0;
    fetchDeviceInfo();
}

void DashboardWidget::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    refreshIfStale();
}

void DashboardWidget::onDeviceDisconnected()
{
    m_infoStale = false;
    m_deviceInfoWidget->clear();
    m_statusLabel->setText(tr("<span style='color:gray'>&#9679; Not connected</span>"));
    updateButtons();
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

    // Hold the connection for the rest of the backup (device walk, pre-flight and
    // copy) so the device-info poll can't run concurrently on the non-reentrant
    // RFSV/RPCS handles from another thread — that race can corrupt the link and
    // crash. Cleared automatically when this function returns.
    DeviceBusyGuard busyGuard(m_connectionManager);

    const QDateTime now = QDateTime::currentDateTime();
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const QStringList remoteFiles = DeviceManifest::filesToBackUp(
        fs, profile->backupDrives(), profile->backupExcludePatterns(),
        profile->filenameCodePage().toLatin1());
    QApplication::restoreOverrideCursor();
    QString preflightError;
    QStringList skippedFiles;   // files the user chose to leave open (and skip)
    if (!OpenFileGuard::promptAndClose(this, m_connectionManager->connection(), tr("Backup"),
                                       remoteFiles, &preflightError, &skippedFiles)) {
        return;
    }
    const QString backupRoot = BackupManager::backupRootPath(profile);
    const QString dirName = BackupManager::backupDirectoryName(profile->name(), now);
    const QString backupDir = backupRoot + QLatin1Char('/') + dirName;
    QDir().mkpath(backupDir);

    BackupTransferDialog dlg(fs,
                             BackupTransferDialog::Mode::Backup,
                             profile->backupDrives(),
                             profile->backupExcludePatterns(),
                             backupDir,
                             skippedFiles,
                             profile->filenameCodePage().toLatin1(),
                             this);
    dlg.exec();

    if (!dlg.isCancelled()) {
        BackupManager::writeMetadata(backupDir, profile->name(), now, profile->backupDrives(), false);
        BackupManager::applyRetention(profile, profile->backupLimit());
        const QStringList failed = dlg.failedFiles();
        if (skippedFiles.isEmpty() && failed.isEmpty()) {
            QMessageBox::information(this, tr("Backup"), tr("Backup completed:\n%1").arg(backupDir));
        } else {
            QList<QStringList> rows;
            for (const QString &f : qAsConst(skippedFiles))
                rows.append({ f, tr("Skipped: open on the Psion") });
            for (const QString &f : failed)
                rows.append({ f, tr("Couldn't be copied (in use on the Psion?)") });
            FileListMessage::inform(this, failed.isEmpty() ? QMessageBox::Information
                                                           : QMessageBox::Warning,
                tr("Backup"),
                tr("Backup completed, but %n file(s) are not in it.", "", rows.size()),
                tr("The backup is in:\n%1").arg(backupDir), { tr("File"), tr("Reason") }, rows);
        }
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

    // Same guard as backup: keep the device-info poll off the connection while the
    // restore transfer runs on its worker thread.
    DeviceBusyGuard busyGuard(m_connectionManager);

    BackupTransferDialog dlg(fs,
                             BackupTransferDialog::Mode::Restore,
                             {},
                             {},
                             selectedBackup,
                             {},          // nothing to skip on restore
                             profile->filenameCodePage().toLatin1(),
                             this);
    dlg.exec();

    const QStringList failed = dlg.failedFiles();
    if (!dlg.isCancelled() && !failed.isEmpty()) {
        QList<QStringList> rows;
        for (const QString &f : failed) rows.append({ f });
        FileListMessage::inform(this, QMessageBox::Warning, tr("Restore"),
            tr("%n file(s) could not be restored.", "", failed.size()),
            tr("They may be in use on the Psion. Everything else was restored."),
            { tr("File") }, rows);
    }
}

// ── Device info fetcher ───────────────────────────────────────────────────────

static QString battStateStr(int s)
{
    switch (s) {
    case RPCS::PSI_BATT_GOOD:    return QObject::tr("Good");
    case RPCS::PSI_BATT_LOW:     return QObject::tr("Low");
    case RPCS::PSI_BATT_VERYLOW: return QObject::tr("Very Low");
    case RPCS::PSI_BATT_DEAD:    return QObject::tr("Dead");
    case RFSV::E_PSI_GEN_NSUP:   return QObject::tr("Not supported");
    case RFSV::E_PSI_FILE_DEVICE:return QObject::tr("Device error");
    case RFSV::E_PSI_FILE_NOTREADY: return QObject::tr("Not ready");
    default:                     return QObject::tr("Unknown");
    }
}

// The bar level to display, derived from the device's own battery status.
// voltage/maxVoltage is NOT a charge percentage — a 2xAA pack is "dead" well
// above 0V (so 2.6V of ~3.0V read as a bogus 87%). The device's Good/Low/Very
// Low/Dead assessment is the reliable signal; the real voltage is shown too.
static int battLevelFromStatus(int status)
{
    switch (status) {
    case RPCS::PSI_BATT_GOOD:    return 100;
    case RPCS::PSI_BATT_LOW:     return 33;
    case RPCS::PSI_BATT_VERYLOW: return 12;
    case RPCS::PSI_BATT_DEAD:    return 0;
    default:                     return -1;   // unknown / not reported
    }
}

static bool isRealBatteryState(int s)
{
    return s >= RPCS::PSI_BATT_DEAD && s <= RPCS::PSI_BATT_GOOD;
}

static QString mediaTypeStr(MediaType t)
{
    switch (t) {
    case MediaType::kNotPresent: return QObject::tr("Not present");
    case MediaType::kUnknown: return QObject::tr("Unknown");
    case MediaType::kFloppy: return QObject::tr("Floppy");
    case MediaType::kDisk: return QObject::tr("Disk");
    case MediaType::kCompactDisc: return QObject::tr("CD-ROM");
    case MediaType::kRAM: return QObject::tr("RAM");
    case MediaType::kFlashDisk: return QObject::tr("Flash");
    case MediaType::kROM: return QObject::tr("ROM");
    case MediaType::kRemote: return QObject::tr("Remote");
    default: return QObject::tr("Unknown");
    }
}

void DashboardWidget::fetchDeviceInfo()
{
    if (!m_connectionManager->isConnected()) return;
    // The plptools connection is not reentrant: if a foreground device operation
    // (e.g. an organizer sync) is running, defer rather than query concurrently.
    if (m_connectionManager->isDeviceBusy()) {
        QTimer::singleShot(800, this, &DashboardWidget::fetchDeviceInfo);
        return;
    }
    if (m_infoWatcher->isRunning()) return;

    auto *conn = m_connectionManager->connection();
    if (!conn) return;

    RPCS *rpc = conn->rpcsHandle();
    RFSV *fs  = conn->rfsvHandle();
    if (!fs) return;

    PsionPlatform expectedPlatform = PsionPlatform::Unknown;
    if (auto *profile = m_connectionManager->activeProfile()) {
        expectedPlatform = profile->platform();
    } else if (auto *profile = selectedProfile()) {
        expectedPlatform = profile->platform();
    }

    QFuture<DeviceInfoWidget::DeviceData> fut = QtConcurrent::run([rpc, fs, expectedPlatform]() {
        DeviceInfoWidget::DeviceData d;

        // ── Machine info (EPOC only; SIBO does not support NCP_GET_MACHINE_INFO) ──
        RPCS::machineInfo mi{};
        Enum<RFSV::errs> machineInfoResult = RFSV::E_PSI_GEN_FAIL;
        if (rpc && expectedPlatform != PsionPlatform::SIBO) {
            machineInfoResult = rpc->getMachineInfo(mi);
        }
        const bool hasMachineInfo = (machineInfoResult == RFSV::E_PSI_GEN_NONE);
        d.isSibo = (expectedPlatform == PsionPlatform::SIBO)
                   || (machineInfoResult == RFSV::E_PSI_NOT_SIBO)
                   || (!hasMachineInfo && expectedPlatform == PsionPlatform::Unknown);

        if (hasMachineInfo) {
            d.isSibo = false;
            d.machineName = QString::fromLatin1(mi.machineName);
            d.machineType = QString::fromStdString(mi.machineType.toString());
            d.romVersion  = QStringLiteral("%1.%2 (build %3)")
                            .arg(mi.romMajor).arg(mi.romMinor).arg(mi.romBuild);
            d.ramTotal    = mi.ramSize;
            d.ramFree     = mi.ramFree;
            d.ramDisk     = mi.ramDiskSize;

            d.mainBattery.statusText    = battStateStr(mi.mainBatteryStatus);
            d.mainBattery.percent       = battLevelFromStatus(mi.mainBatteryStatus);
            d.mainBattery.voltage       = mi.mainBatteryVoltage;
            d.mainBattery.externalPower = mi.externalPower;

            d.backupBattery.statusText  = battStateStr(mi.backupBatteryStatus);
            d.backupBattery.percent     = battLevelFromStatus(mi.backupBatteryStatus);
            d.backupBattery.voltage     = mi.backupBatteryVoltage;
        } else {
            // SIBO/Series 3 and unknown targets.
            d.machineType = d.isSibo ? QObject::tr("SIBO device") : QObject::tr("Unknown device");
            d.machineName = d.isSibo
                ? QObject::tr("(machine-wide info unavailable on SIBO)")
                : QObject::tr("(machine info unavailable)");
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
                di.typeText   = mediaTypeStr(drv.getMediaType());
                di.totalBytes = drv.getSize();
                di.freeBytes  = drv.getSpace();
                di.isRam      = (drv.getMediaType() == MediaType::kRAM);
                di.batteryStatus = drv.getBatteryStatus();
                if (drv.getBatteryStatus() != Drive::kBatteryUnknown) {
                    di.batteryStatusText = battStateStr(drv.getBatteryStatus());
                }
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
                    di.typeText   = mediaTypeStr(drv.getMediaType());
                    di.totalBytes = drv.getSize();
                    di.freeBytes  = drv.getSpace();
                    di.isRam      = (drv.getMediaType() == MediaType::kRAM);
                    di.batteryStatus = drv.getBatteryStatus();
                    if (drv.getBatteryStatus() != Drive::kBatteryUnknown) {
                        di.batteryStatusText = battStateStr(drv.getBatteryStatus());
                    }
                    d.drives.append(di);
                }
            }
        }

        // On SIBO, RAM may be split across multiple RAM-backed drives.
        // Aggregate all RAM drives to represent effective RAM-disk capacity.
        if (d.isSibo) {
            quint64 ramTotalSum = 0;
            quint64 ramFreeSum = 0;
            bool haveRamDrives = false;
            for (const auto &drv : d.drives) {
                if (!drv.isRam) continue;
                haveRamDrives = true;
                ramTotalSum += drv.totalBytes;
                ramFreeSum += drv.freeBytes;
            }
            if (haveRamDrives && ramTotalSum > 0) {
                d.ramTotal = ramTotalSum;
                d.ramFree = ramFreeSum;
                d.ramDisk = ramTotalSum;
            }
        }

        // SIBO battery is per-drive (RFSV16_FDEVICEREAD). For the dashboard,
        // use M: battery as machine battery proxy, then fall back to any RAM drive.
        if (d.isSibo) {
            DeviceInfoWidget::DriveInfo battDrive;
            bool haveBattDrive = false;
            auto preferDrive = [&](const DeviceInfoWidget::DriveInfo &drv) {
                if (!isRealBatteryState(drv.batteryStatus)) return;
                battDrive = drv;
                haveBattDrive = true;
            };

            // 1) Real battery state on M:
            for (const auto &drv : d.drives) {
                if (drv.letter.compare(QStringLiteral("M"), Qt::CaseInsensitive) == 0) {
                    preferDrive(drv);
                    if (haveBattDrive) break;
                }
            }

            // 2) Real battery state on any RAM drive
            if (!haveBattDrive) {
                for (const auto &drv : d.drives) {
                    if (drv.isRam) {
                        preferDrive(drv);
                        if (haveBattDrive) break;
                    }
                }
            }

            // 3) Real battery state on any drive
            if (!haveBattDrive) {
                for (const auto &drv : d.drives) {
                    preferDrive(drv);
                    if (haveBattDrive) break;
                }
            }

            // 4) Fall back to M: even if status is Not supported/unknown
            for (const auto &drv : d.drives) {
                if (haveBattDrive) break;
                if (drv.letter.compare(QStringLiteral("M"), Qt::CaseInsensitive) == 0
                    && !drv.batteryStatusText.isEmpty()) {
                    battDrive = drv;
                    haveBattDrive = true;
                    break;
                }
            }

            // 5) Fall back to any non-empty status
            if (!haveBattDrive) {
                for (const auto &drv : d.drives) {
                    if (!drv.batteryStatusText.isEmpty()) {
                        battDrive = drv;
                        haveBattDrive = true;
                        break;
                    }
                }
            }

            if (haveBattDrive) {
                d.mainBattery.statusText = QObject::tr("%1 (from %2:)")
                    .arg(battDrive.batteryStatusText, battDrive.letter);
            } else {
                d.mainBattery.statusText = QObject::tr("Unknown (not reported by drives)");
            }
            d.mainBattery.percent = -1;
            d.mainBattery.externalPower = false;
            d.backupBattery.statusText = QObject::tr("Not available on SIBO");
            d.backupBattery.percent = -1;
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
        return;
    }
    refreshIfStale();   // something changed while this fetch was running
}
