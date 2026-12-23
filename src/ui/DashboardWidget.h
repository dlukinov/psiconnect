#pragma once

#include <QWidget>
#include <QFutureWatcher>
#include "DeviceInfoWidget.h"

class ProfileManager;
class ConnectionManager;
class InternetShareManager;
class PdaProfile;

QT_BEGIN_NAMESPACE
class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QGroupBox;
class QStackedWidget;
QT_END_NAMESPACE

/**
 * Dashboard page: shows all profiles and the connection status.
 * Allows creating/editing profiles, and connecting/disconnecting.
 */
class DashboardWidget : public QWidget
{
    Q_OBJECT

public:
    explicit DashboardWidget(ProfileManager *profileManager,
                              ConnectionManager *connectionManager,
                              InternetShareManager *shareManager,
                              QWidget *parent = nullptr);

    void refreshProfiles();
    void onDeviceConnected(PdaProfile *profile);
    void onDeviceDisconnected();

    /** The profile currently highlighted in the dashboard list (nullptr if none). */
    PdaProfile* selectedProfile() const;

protected:
    void showEvent(QShowEvent *event) override;

signals:
    void connectRequested(PdaProfile *profile, const QString &port);
    void disconnectRequested();
    void newProfileRequested();
    void editProfileRequested(PdaProfile *profile);
    /** Emitted when the highlighted profile changes (nullptr if none). */
    void profileSelected(PdaProfile *profile);

private slots:
    void onProfileSelectionChanged();
    void onConnectClicked();
    void onShareClicked();
    void onRefreshDeviceInfoClicked();
    void onBackupSettingsClicked();
    void onEditClicked();
    void onDeleteClicked();
    void onBackupClicked();
    void onRestoreClicked();
    void onDeviceInfoReady();

private:
    void setupUi();
    void fetchDeviceInfo();
    void markInfoStale();      // the device changed: re-read it when next on screen
    void refreshIfStale();
    void updateButtons();   // reflect connection + share state on the toggle buttons

    ProfileManager    *m_profileManager;
    ConnectionManager *m_connectionManager;
    InternetShareManager *m_shareManager;
    bool m_shareOnline{false};   // device has actually dialed in (green-check state)

    QListWidget *m_profileList;
    QLabel      *m_statusLabel;
    QLabel      *m_deviceInfoLabel;
    QPushButton *m_connectBtn;    // Connect ↔ Disconnect toggle
    QPushButton *m_shareBtn;      // Share Internet ↔ Stop Internet toggle
    QPushButton *m_refreshInfoBtn;
    QPushButton *m_backupSettingsBtn;
    QPushButton *m_backupBtn;
    QPushButton *m_restoreBtn;
    QPushButton *m_editBtn;
    QPushButton *m_deleteBtn;
    QGroupBox   *m_detailGroup;
    DeviceInfoWidget *m_deviceInfoWidget;
    QFutureWatcher<DeviceInfoWidget::DeviceData> *m_infoWatcher;
    int m_infoRetryCount{0};
    bool m_infoStale{false};
};
