#pragma once

#include <QWidget>
#include <QString>
#include <QVector>

class ConnectionManager;

QT_BEGIN_NAMESPACE
class QTreeWidget;
class QTreeWidgetItem;
class QComboBox;
class QCheckBox;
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
    // One installed app discovered by a scan. size < 0 means "not measured"
    // (either a ROM app, which we don't size, or one skipped by Cancel).
    struct ScannedApp {
        QString   drive;   // drive letter, e.g. "C"
        QString   name;
        QString   path;    // remote path kept for Remove
        qlonglong size;
        bool      isRom;   // built-in / read-only, cannot be removed
        bool      isApp;   // a real application (has an .app/.aif), not a data folder
    };

    void setupUi();
    /** Finish an async install: reset the UI, report the result, refresh on success. */
    void finishInstall(bool ok, const QString &message);
    /** Re-sort the installed-apps tree per the current "Sort by" selection. */
    void applyAppSort();
    /** Rebuild the tree from m_apps, honouring the "Show ROM apps" filter. No I/O. */
    void rebuildAppTree();

    ConnectionManager *m_connectionManager;

    QTreeWidget  *m_appTree;      // installed apps, grouped by drive
    QComboBox    *m_sortCombo;    // sort by name or size
    QCheckBox    *m_showRomCheck; // include read-only ROM apps
    QPushButton  *m_refreshBtn;
    QPushButton  *m_installBtn;
    QPushButton  *m_removeBtn;
    QLabel       *m_statusLabel;
    QProgressBar *m_progress;

    QProcess     *m_installer{nullptr};   // async sisinstall run (nullptr when idle)
    bool          m_installTimedOut{false};

    QVector<ScannedApp> m_apps;           // last scan result (cached for filtering)
    bool          m_needsRefresh{false};  // fresh connection not yet listed
    bool          m_scanning{false};      // a device scan is in progress
};
