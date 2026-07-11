#pragma once

#include <QWidget>

class ConnectionManager;

QT_BEGIN_NAMESPACE
class QTreeWidget;
class QTreeWidgetItem;
class QComboBox;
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
    /** Load the installed-apps list if a fresh connection hasn't been listed yet.
     *  Called when the App Manager page is shown, so the scan stays off the
     *  connect path. */
    void refreshIfNeeded();

private slots:
    void onRefreshInstalled();
    void onInstallFromFile();
    void onRemoveApp();

private:
    void setupUi();
    /** Finish an async install: reset the UI, report the result, refresh on success. */
    void finishInstall(bool ok, const QString &message);
    /** Re-sort the installed-apps tree per the current "Sort by" selection. */
    void applyAppSort();

    ConnectionManager *m_connectionManager;

    QTreeWidget  *m_appTree;      // installed apps, grouped by drive
    QComboBox    *m_sortCombo;    // sort by name or size
    QPushButton  *m_refreshBtn;
    QPushButton  *m_installBtn;
    QPushButton  *m_removeBtn;
    QLabel       *m_statusLabel;
    QProgressBar *m_progress;

    QProcess     *m_installer{nullptr};   // async sisinstall run (nullptr when idle)
    bool          m_installTimedOut{false};

    bool          m_needsRefresh{false};  // fresh connection not yet listed
    bool          m_scanning{false};      // a device scan is in progress
};
