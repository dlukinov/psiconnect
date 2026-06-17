#pragma once

#include <QWidget>

QT_BEGIN_NAMESPACE
class QLabel;
class QProgressBar;
class QGridLayout;
QT_END_NAMESPACE

/**
 * Compact panel displayed on the Dashboard after a successful connection.
 * Shows machine name, ROM version, RAM usage, battery status, and drive info.
 * All data is passed in via populate(); the widget never calls plptools itself.
 */
class DeviceInfoWidget : public QWidget
{
    Q_OBJECT

public:
    explicit DeviceInfoWidget(QWidget *parent = nullptr);

    struct BatteryInfo {
        QString statusText;   ///< "Good", "Low", "Very Low", "Dead"
        int     percent{-1};  ///< 0-100, or -1 if unknown
        double  voltage{0};   ///< millivolts
        bool    externalPower{false};
    };

    struct DriveInfo {
        QString letter;
        QString name;
        QString typeText;
        quint64 totalBytes{0};
        quint64 freeBytes{0};
        bool    isRam{false};
        int     batteryStatus{-1};
        QString batteryStatusText;
    };

    struct DeviceData {
        bool    isSibo{false};
        QString machineName;
        QString machineType;
        QString romVersion;
        quint64 ramTotal{0};
        quint64 ramFree{0};
        quint64 ramDisk{0};
        BatteryInfo mainBattery;
        BatteryInfo backupBattery;
        QList<DriveInfo> drives;
    };

    void populate(const DeviceData &data);
    void clear();

private:
    void setupUi();
    void addRow(QGridLayout *grid, int row, const QString &label, QWidget *valueWidget);

    QLabel       *m_machineLabel;
    QLabel       *m_romLabel;
    QLabel       *m_ramLabel;
    QProgressBar *m_ramBar;
    QLabel       *m_mainBattLabel;
    QProgressBar *m_mainBattBar;
    QLabel       *m_backupBattLabel;
    QLabel       *m_powerLabel;
    QLabel       *m_drivesLabel;
};
