#pragma once

#include <QWidget>

class ConnectionManager;

QT_BEGIN_NAMESPACE
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QLabel;
class QProgressBar;
class QProcess;
QT_END_NAMESPACE

/**
 * App Manager page: install and remove applications on the connected Psion.
 * Uses sisinstall (plptools) for EPOC SIS packages, and the RFSV+RPCS
 * interface for raw file-based installation on SIBO devices.
 */
class AppManagerWidget : public QWidget
{
    Q_OBJECT

public:
    explicit AppManagerWidget(ConnectionManager *cm, QWidget *parent = nullptr);

    void onDeviceConnected();
    void onDeviceDisconnected();

private slots:
    void onRefreshInstalled();
    void onInstallFromFile();
    void onRemoveApp();

private:
    void setupUi();
    /** Finish an async install: reset the UI, report the result, refresh on success. */
    void finishInstall(bool ok, const QString &message);

    ConnectionManager *m_connectionManager;

    QListWidget  *m_installedList;
    QPushButton  *m_refreshBtn;
    QPushButton  *m_installBtn;
    QPushButton  *m_removeBtn;
    QLabel       *m_statusLabel;
    QProgressBar *m_progress;

    QProcess     *m_installer{nullptr};   // async sisinstall run (nullptr when idle)
    bool          m_installTimedOut{false};
};
