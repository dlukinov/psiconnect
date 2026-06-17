#pragma once

#include <QWidget>

class ConnectionManager;

QT_BEGIN_NAMESPACE
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QLabel;
class QProgressBar;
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

    ConnectionManager *m_connectionManager;

    QListWidget  *m_installedList;
    QPushButton  *m_refreshBtn;
    QPushButton  *m_installBtn;
    QPushButton  *m_removeBtn;
    QLabel       *m_statusLabel;
    QProgressBar *m_progress;
};
