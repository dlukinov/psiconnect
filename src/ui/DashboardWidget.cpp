#include "DashboardWidget.h"
#include "core/PdaProfile.h"
#include "core/ProfileManager.h"
#include "core/ConnectionManager.h"
#include "core/PlpConnection.h"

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
    m_editBtn       = new QPushButton(tr("Edit…"),      detailPanel);
    m_deleteBtn     = new QPushButton(tr("Delete"),     detailPanel);

    m_disconnectBtn->setEnabled(false);
    m_connectBtn->setEnabled(false);
    m_editBtn->setEnabled(false);
    m_deleteBtn->setEnabled(false);

    btnRow->addWidget(m_connectBtn);
    btnRow->addWidget(m_disconnectBtn);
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
    fetchDeviceInfo();
}

void DashboardWidget::onDeviceDisconnected()
{
    m_deviceInfoWidget->clear();
    m_statusLabel->setText(tr("<span style='color:gray'>&#9679; Not connected</span>"));
    m_connectBtn->setEnabled(selectedProfile() != nullptr);
    m_disconnectBtn->setEnabled(false);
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
    if (m_infoWatcher->isRunning()) return;

    RPCS *rpc = m_connectionManager->connection()->rpcsHandle();
    RFSV *fs  = m_connectionManager->connection()->rfsvHandle();
    if (!rpc || !fs) return;

    QFuture<DeviceInfoWidget::DeviceData> fut = QtConcurrent::run([rpc, fs]() {
        DeviceInfoWidget::DeviceData d;

        // ── Machine info (EPOC/RPCS32 only; SIBO returns E_PSI_NOT_SIBO) ─────
        RPCS::machineInfo mi{};
        const bool hasMachineInfo =
            (rpc->getMachineInfo(mi) == RFSV::E_PSI_GEN_NONE);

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
        }

        return d;
    });

    m_infoWatcher->setFuture(fut);
}

void DashboardWidget::onDeviceInfoReady()
{
    m_deviceInfoWidget->populate(m_infoWatcher->result());
}
