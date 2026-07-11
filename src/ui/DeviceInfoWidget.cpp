#include "DeviceInfoWidget.h"

#include <QGridLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLocale>
#include <QProgressBar>
#include <QVBoxLayout>

DeviceInfoWidget::DeviceInfoWidget(QWidget *parent)
    : QWidget(parent)
{
    setupUi();
    clear();
    setVisible(false);
}

void DeviceInfoWidget::setupUi()
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 8, 0, 0);
    outer->setSpacing(6);

    // ── Machine ───────────────────────────────────────────────────────────────
    auto *machGroup = new QGroupBox(tr("Device"), this);
    auto *machGrid  = new QGridLayout(machGroup);
    machGrid->setColumnStretch(1, 1);

    m_machineLabel = new QLabel(machGroup);
    m_machineLabel->setWordWrap(true);
    addRow(machGrid, 0, tr("Machine:"), m_machineLabel);

    m_romLabel = new QLabel(machGroup);
    addRow(machGrid, 1, tr("ROM:"), m_romLabel);

    // ── Memory ────────────────────────────────────────────────────────────────
    auto *memGroup = new QGroupBox(tr("Memory"), this);
    auto *memGrid  = new QGridLayout(memGroup);
    memGrid->setColumnStretch(1, 1);

    m_ramLabel = new QLabel(memGroup);
    addRow(memGrid, 0, tr("RAM:"), m_ramLabel);

    m_ramBar = new QProgressBar(memGroup);
    m_ramBar->setRange(0, 100);
    m_ramBar->setTextVisible(true);
    m_ramBar->setFixedHeight(22);
    m_ramBar->setStyleSheet(
        QStringLiteral("QProgressBar { border: 1px solid #888; border-radius: 3px; }"
                       "QProgressBar::chunk { background: #3d6faf; border-radius: 2px; }"));
    memGrid->addWidget(m_ramBar, 1, 0, 1, 2);

    // ── Battery ───────────────────────────────────────────────────────────────
    auto *battGroup = new QGroupBox(tr("Power"), this);
    auto *battGrid  = new QGridLayout(battGroup);
    battGrid->setColumnStretch(1, 1);

    m_mainBattLabel = new QLabel(battGroup);
    addRow(battGrid, 0, tr("Main battery:"), m_mainBattLabel);

    m_mainBattBar = new QProgressBar(battGroup);
    m_mainBattBar->setRange(0, 100);
    m_mainBattBar->setTextVisible(false);
    m_mainBattBar->setFixedHeight(10);
    m_mainBattBar->setStyleSheet(
        QStringLiteral("QProgressBar { border: 1px solid #888; border-radius: 3px; }"
                       "QProgressBar::chunk { background: #27ae60; border-radius: 2px; }"));
    battGrid->addWidget(m_mainBattBar, 1, 0, 1, 2);

    m_backupBattLabel = new QLabel(battGroup);
    addRow(battGrid, 2, tr("Backup battery:"), m_backupBattLabel);

    m_powerLabel = new QLabel(battGroup);
    addRow(battGrid, 3, tr("External power:"), m_powerLabel);

    // ── Drives ────────────────────────────────────────────────────────────────
    auto *driveGroup = new QGroupBox(tr("Storage"), this);
    auto *driveLayout = new QVBoxLayout(driveGroup);
    m_drivesLabel = new QLabel(driveGroup);
    m_drivesLabel->setWordWrap(true);
    m_drivesLabel->setTextFormat(Qt::RichText);
    driveLayout->addWidget(m_drivesLabel);

    outer->addWidget(machGroup);
    outer->addWidget(memGroup);
    outer->addWidget(battGroup);
    outer->addWidget(driveGroup);
    outer->addStretch();
}

void DeviceInfoWidget::addRow(QGridLayout *grid, int row,
                               const QString &label, QWidget *valueWidget)
{
    auto *lbl = new QLabel(label, grid->parentWidget());
    lbl->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
    // Left-align so every label (and the full-width bars) share the same left
    // edge; right-alignment pushed shorter labels like "Main battery:" inward.
    grid->addWidget(lbl,         row, 0, Qt::AlignLeft | Qt::AlignVCenter);
    grid->addWidget(valueWidget, row, 1);
}

// ── Helpers ───────────────────────────────────────────────────────────────────

static QString batteryStateText(const QString &status, double voltageMv)
{
    QString s = status.isEmpty() ? QObject::tr("Unknown") : status;
    if (voltageMv > 0)
        s += QStringLiteral(" — %1 V").arg(QLocale().toString(voltageMv / 1000.0, 'f', 2));
    return s;
}

static QString fmtBytes(quint64 bytes)
{
    return QLocale::system().formattedDataSize(static_cast<qint64>(bytes));
}

// ── Public API ────────────────────────────────────────────────────────────────

void DeviceInfoWidget::populate(const DeviceData &d)
{
    // Machine
    const QString machText = d.machineName.isEmpty()
        ? d.machineType
        : QStringLiteral("%1 (%2)").arg(d.machineName, d.machineType);
    m_machineLabel->setText(machText.isEmpty() ? tr("Unknown") : machText);
    m_romLabel->setText(d.romVersion.isEmpty() ? tr("Unknown") : d.romVersion);

    // RAM
    if (d.ramTotal > 0) {
        const quint64 ramUsed = d.ramTotal > d.ramFree ? d.ramTotal - d.ramFree : 0;
        QString ramText = QStringLiteral("%1 free / %2 total")
                          .arg(fmtBytes(d.ramFree), fmtBytes(d.ramTotal));
        if (d.ramDisk > 0)
            ramText += QStringLiteral("  (RAM disk: %1)").arg(fmtBytes(d.ramDisk));
        m_ramLabel->setText(ramText);

        const int pct = static_cast<int>(ramUsed * 100 / d.ramTotal);
        m_ramBar->setValue(pct);
        m_ramBar->setFormat(QStringLiteral("%1 used (%p%)").arg(fmtBytes(ramUsed)));
        // Red when > 80% used
        const QString chunk = pct > 80
            ? QStringLiteral("#c0392b") : QStringLiteral("#3d6faf");
        m_ramBar->setStyleSheet(
            QStringLiteral("QProgressBar{border:1px solid #888;border-radius:3px;}"
                           "QProgressBar::chunk{background:%1;border-radius:2px;}").arg(chunk));
        m_ramBar->setVisible(true);
    } else {
        m_ramLabel->setText(tr("Unavailable"));
        m_ramBar->setValue(0);
        m_ramBar->setFormat(tr("Unavailable"));
        m_ramBar->setVisible(true);
    }

    // Main battery
    const QString mainStatus = d.mainBattery.statusText.isEmpty() ? tr("Unknown") : d.mainBattery.statusText;
    m_mainBattLabel->setText(batteryStateText(mainStatus, d.mainBattery.voltage));
    if (d.mainBattery.percent >= 0) {
        m_mainBattBar->setValue(d.mainBattery.percent);
        // The level is a coarse status indicator, not a measured %, so don't show
        // a misleading number on the bar — it's a colour gauge.
        m_mainBattBar->setTextVisible(false);
        const QString chunk = d.mainBattery.percent < 20
            ? QStringLiteral("#c0392b")
            : d.mainBattery.percent < 40
              ? QStringLiteral("#e67e22")
              : QStringLiteral("#27ae60");
        m_mainBattBar->setStyleSheet(
            QStringLiteral("QProgressBar{border:1px solid #888;border-radius:3px;}"
                           "QProgressBar::chunk{background:%1;border-radius:2px;}").arg(chunk));
        m_mainBattBar->setVisible(true);
    } else {
        m_mainBattBar->setVisible(false);
    }

    // Backup battery / external power are not reported on SIBO.
    if (d.isSibo) {
        m_backupBattLabel->setText(tr("Not available on SIBO"));
        m_powerLabel->setText(tr("Not reported"));
    } else {
        m_backupBattLabel->setText(batteryStateText(d.backupBattery.statusText, d.backupBattery.voltage));
        m_powerLabel->setText(d.mainBattery.externalPower ? tr("Yes") : tr("No"));
    }

    // Drives
    if (d.drives.isEmpty()) {
        m_drivesLabel->setText(tr("<i>No drives found</i>"));
    } else {
        QString html;
        for (const auto &drv : d.drives) {
            const quint64 used = drv.totalBytes > drv.freeBytes
                                 ? drv.totalBytes - drv.freeBytes : 0;
            const int pct = drv.totalBytes > 0
                            ? static_cast<int>(used * 100 / drv.totalBytes) : 0;
            const bool showDriveBattery = d.isSibo ? drv.isRam : !drv.batteryStatusText.isEmpty();
              const QString typeText = drv.typeText.isEmpty() ? tr("Unknown") : drv.typeText;

            html += QStringLiteral(
                 "<b>%1:</b> %2 &nbsp; <small>[%6]</small> &nbsp; %3 free / %4 total &nbsp; <small>(%5%)</small><br>")
                .arg(drv.letter,
                     drv.name.isEmpty() ? (drv.isRam ? tr("RAM disk") : tr("Storage")) : drv.name,
                     fmtBytes(drv.freeBytes),
                     fmtBytes(drv.totalBytes),
                     typeText)
                .arg(pct);

            if (showDriveBattery) {
                const QString status = drv.batteryStatusText.isEmpty()
                    ? tr("Unknown")
                    : drv.batteryStatusText;
                html += QStringLiteral("<small>&nbsp;&nbsp;Battery: %1</small><br>")
                        .arg(status);
            }
        }
        m_drivesLabel->setText(html);
    }

    setVisible(true);
}

void DeviceInfoWidget::clear()
{
    m_machineLabel->clear();
    m_romLabel->clear();
    m_ramLabel->clear();
    m_ramBar->setValue(0);
    m_mainBattLabel->clear();
    m_mainBattBar->setValue(0);
    m_backupBattLabel->clear();
    m_powerLabel->clear();
    m_drivesLabel->clear();
    setVisible(false);
}
