#pragma once

#include <QMainWindow>
#include <QStackedWidget>

class ProfileManager;
class ConnectionManager;
class InternetShareManager;
class TranscodingProxy;
class MailInterceptor;
class DnsSniffer;
class DeviceDetector;
class AppLibrary;
class PdaProfile;
class DashboardWidget;
class FileManagerWidget;
class OrganizerWidget;
class AppManagerWidget;
class AppStoreWidget;
class LogsWidget;
class InternetShareWidget;
class ProfileDialog;

QT_BEGIN_NAMESPACE
class QLabel;
class QListWidget;
class QStatusBar;
class QToolBar;
class QAction;
QT_END_NAMESPACE

/**
 * Main application window.
 *
 * Layout: sidebar navigation (QListWidget) + content area (QStackedWidget).
 * The sidebar shows pages: Dashboard | File Manager | Organizer |
 *                          App Manager | App Store
 */
class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    /** Called from aboutToQuit / signal handler — stops ncpd immediately. */
    void forceDisconnect();

private slots:
    void onDeviceArrived(const QString &port);
    void onDeviceConnected(PdaProfile *profile);
    void onDeviceDisconnected();
    void onConnectRequested(PdaProfile *profile, const QString &port);
    void onDisconnectRequested();
    void onNewProfile();
    void onEditProfile(PdaProfile *profile);
    void onOpenSettings();
    void onSidebarSelectionChanged(int row);
    void onStatusMessage(const QString &msg);

private:
    void setupUi();
    void setupActions();
    void setupSidebar();
    void setupStatusBar();
    void updateProfileMenu();
    void updateNcpdIndicator();
    /** Enable/disable the Organizer tab for the given profile (disabled on EPOC). */
    void updateOrganizerAvailability(PdaProfile *profile);
    /** Enable/disable the Internet tab (available only while sharing / has leftovers). */
    void updateInternetAvailability(bool available);
    void connectBackend();

    // Backend
    ProfileManager    *m_profileManager;
    ConnectionManager *m_connectionManager;
    InternetShareManager *m_shareManager;
    TranscodingProxy  *m_proxy;
    MailInterceptor   *m_mailInterceptor;
    DnsSniffer        *m_dnsSniffer;
    DeviceDetector    *m_deviceDetector;
    AppLibrary        *m_appLibrary;

    // UI
    QWidget       *m_centralWidget;
    QListWidget   *m_sidebar;
    QStackedWidget *m_stack;

    DashboardWidget  *m_dashboardWidget;
    FileManagerWidget *m_fileManagerWidget;
    OrganizerWidget  *m_organizerWidget;
    AppManagerWidget *m_appManagerWidget;
    AppStoreWidget   *m_appStoreWidget;
    LogsWidget       *m_logsWidget;
    InternetShareWidget *m_shareWidget;

    QLabel  *m_statusLabel;
    QLabel  *m_ncpdLabel;

    // Actions
    QAction *m_actNewProfile;
    QAction *m_actConnect;
    QAction *m_actDisconnect;
    QAction *m_actSettings;
    QAction *m_actAbout;
};
