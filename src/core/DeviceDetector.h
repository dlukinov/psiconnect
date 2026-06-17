#pragma once

#include <QObject>
#include <QStringList>

/**
 * Monitors the system for newly attached serial devices that might
 * be a Psion PDA, and tries to identify them.
 *
 * Uses QSerialPortInfo for port enumeration and a udev-based
 * QFileSystemWatcher on /dev to detect hot-plug events.
 */
class DeviceDetector : public QObject
{
    Q_OBJECT

public:
    explicit DeviceDetector(QObject *parent = nullptr);

    /** Start monitoring for device arrivals/removals. */
    void start();

    /** Stop monitoring. */
    void stop();

    /** Return currently available serial port names. */
    static QStringList availableSerialPorts();

signals:
    /** Emitted when a new serial port appears that might be a Psion. */
    void deviceArrived(const QString &portName);

    /** Emitted when a previously seen serial port disappears. */
    void deviceRemoved(const QString &portName);

private slots:
    void scanPorts();

private:
    QStringList m_knownPorts;
    bool m_running{false};
};
