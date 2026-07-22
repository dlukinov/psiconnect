#pragma once

#include <QWidget>
#include <QElapsedTimer>

class ConnectionManager;
class InternetShareManager;
class TranscodingProxy;
class TlsRelay;
class PdaProfile;

QT_BEGIN_NAMESPACE
class QLabel;
class QPushButton;
class QPlainTextEdit;
class QTextBrowser;
class QFrame;
class QTimer;
class QLineEdit;
class QSpinBox;
class QCheckBox;
QT_END_NAMESPACE

/**
 * Sidebar page for "Share Internet with device".
 *
 * Shows the live status of an Internet share (started from the Dashboard): the
 * resolved connection parameters, uptime + traffic counters, the web-proxy control,
 * an activity log, and platform-specific on-device setup guidance.
 */
class InternetShareWidget : public QWidget
{
    Q_OBJECT

public:
    InternetShareWidget(ConnectionManager *conn,
                        InternetShareManager *share,
                        TranscodingProxy *proxy,
                        TlsRelay *pop3Relay,
                        TlsRelay *smtpRelay,
                        QWidget *parent = nullptr);

    /** Point the page at the profile to share (from the dashboard selection). */
    void setProfile(PdaProfile *profile);

    void onDeviceConnected(PdaProfile *profile);
    void onDeviceDisconnected();

private slots:
    void onRecoverClicked();
    void onShareStarting();
    void onShareActive(const QString &localIp, const QString &peerIp);
    void onShareStopped();
    void onStatus(const QString &message);
    void onError(const QString &message);
    void onProxyToggle();
    void onProxyStarted(quint16 port);
    void onProxyStopped();
    void onMailToggle();
    void onMailStateChanged();

private:
    void setupUi();
    void refreshSummary();
    void updateControls();
    void updateGuide();
    void updateTraffic();   // uptime + PPP byte counters (on a 1 s timer while active)
    void buildMailGroup(QWidget *parent, class QVBoxLayout *into);
    void saveMailSettings();       // fields -> AppSettings
    void applyMailSettings();      // AppSettings -> relay upstream config
    void updateMailControls();     // status pill, button text, device instructions
    void updateMailStats();
    void setStatus(const QString &color, const QString &text);
    void appendLog(const QString &line, bool error = false);

    ConnectionManager    *m_conn;
    InternetShareManager *m_share;
    TranscodingProxy     *m_proxy;
    TlsRelay             *m_pop3;
    TlsRelay             *m_smtp;
    PdaProfile           *m_profile{nullptr};

    QLabel      *m_statusLabel;
    QLabel      *m_ttyValue;
    QLabel      *m_baudValue;
    QLabel      *m_uplinkValue;
    QLabel      *m_localValue;
    QLabel      *m_peerValue;
    QLabel      *m_dnsValue;
    QLabel      *m_uptimeValue;
    QLabel      *m_txValue;    // bytes sent to the device
    QLabel      *m_rxValue;    // bytes received from the device
    QFrame      *m_recoverBanner;
    QPushButton *m_recoverBtn;
    QTextBrowser *m_guide;
    QPlainTextEdit *m_log;

    QLabel      *m_proxyStatus;
    QPushButton *m_proxyBtn;

    // Mail relay: settings, device instructions and live statistics.
    QLineEdit   *m_popHostEdit;
    QSpinBox    *m_popPortSpin;
    QCheckBox   *m_popStartTls;
    QLineEdit   *m_smtpHostEdit;
    QSpinBox    *m_smtpPortSpin;
    QCheckBox   *m_smtpStartTls;
    QSpinBox    *m_localPopSpin;
    QSpinBox    *m_localSmtpSpin;
    QLabel      *m_mailStatus;
    QPushButton *m_mailBtn;
    QLabel      *m_mailInstructions;
    QLabel      *m_mailStats;

    QTimer        *m_statsTimer{nullptr};
    QElapsedTimer  m_uptime;
};
