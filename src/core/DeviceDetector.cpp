#include "DeviceDetector.h"

#include <QFileSystemWatcher>
#include <QSerialPortInfo>
#include <QTimer>
#include <QDebug>

DeviceDetector::DeviceDetector(QObject *parent)
    : QObject(parent)
{}

void DeviceDetector::start()
{
    if (m_running) return;
    m_running = true;

    // Snapshot current ports
    m_knownPorts = availableSerialPorts();

    // Watch /dev for new device nodes (works on Linux without udev library)
    auto *watcher = new QFileSystemWatcher(this);
    watcher->addPath(QStringLiteral("/dev"));
    connect(watcher, &QFileSystemWatcher::directoryChanged,
            this, &DeviceDetector::scanPorts);

    // Also poll every 2 seconds as a fallback
    auto *timer = new QTimer(this);
    timer->setInterval(2000);
    connect(timer, &QTimer::timeout, this, &DeviceDetector::scanPorts);
    timer->start();
}

void DeviceDetector::stop()
{
    m_running = false;
}

QStringList DeviceDetector::availableSerialPorts()
{
    QStringList ports;
    for (const auto &info : QSerialPortInfo::availablePorts())
        ports.append(info.portName());   // e.g. "ttyS0", "ttyUSB0"
    return ports;
}

void DeviceDetector::scanPorts()
{
    if (!m_running) return;

    const QStringList current = availableSerialPorts();

    // Detect arrivals
    for (const auto &port : current) {
        if (!m_knownPorts.contains(port)) {
            qDebug() << "DeviceDetector: new serial port appeared:" << port;
            emit deviceArrived(port);
        }
    }

    // Detect removals
    for (const auto &port : m_knownPorts) {
        if (!current.contains(port)) {
            qDebug() << "DeviceDetector: serial port removed:" << port;
            emit deviceRemoved(port);
        }
    }

    m_knownPorts = current;
}
