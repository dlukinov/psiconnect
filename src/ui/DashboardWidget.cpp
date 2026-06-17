#include "DashboardWidget.h"
#include "core/PdaProfile.h"
#include "core/ProfileManager.h"
#include "core/ConnectionManager.h"

#include <QLocale>

#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

DashboardWidget::DashboardWidget(ProfileManager *pm,
                                  ConnectionManager *cm,
                                  QWidget *parent)
    : QWidget(parent)
    , m_profileManager(pm)
    , m_connectionManager(cm)
{
    setupUi();
    refreshProfiles();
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
    detailLayout->addStretch();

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
}

void DashboardWidget::onDeviceDisconnected()
{
    m_statusLabel->setText(tr("<span style='color:gray'>&#9679; Not connected</span>"));
    m_connectBtn->setEnabled(selectedProfile() != nullptr);
    m_disconnectBtn->setEnabled(false);
}
