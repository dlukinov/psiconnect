#pragma once

#include <QWidget>
#include <QElapsedTimer>
#include <QHash>

class ConnectionManager;
class InternetShareManager;
class TranscodingProxy;
class MailInterceptor;
class PdaProfile;

QT_BEGIN_NAMESPACE
class QLabel;
class QPushButton;
class QPlainTextEdit;
class QTextBrowser;
class QFrame;
class QTimer;
class QLineEdit;
class QCheckBox;
class QSpinBox;
class QTableWidget;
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
                        MailInterceptor *mail,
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
    void onMailSession(int id, const QString &server, const QString &protocol,
                       const QString &security, qint64 bytes, bool active);

private:
    void setupUi();
    void refreshSummary();
    void updateControls();
    void updateGuide();
    void updateTraffic();   // uptime + PPP byte counters (on a 1 s timer while active)
    void buildMailGroup(QWidget *parent, class QVBoxLayout *into);
    void saveMailPorts();          // port field -> AppSettings
    void updateMailControls();     // status pill, button text, device instructions
    void updateMailStats();
    void setStatus(const QString &color, const QString &text);
    void appendLog(const QString &line, bool error = false);

    ConnectionManager    *m_conn;
    InternetShareManager *m_share;
    TranscodingProxy     *m_proxy;
    MailInterceptor      *m_mail;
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

    // Mail interception: zero-config, with a live table of intercepted sessions.
    QCheckBox   *m_mailEnable;
    QLineEdit   *m_mailPortsEdit;
    QCheckBox   *m_mailSlim;         // slim fetched messages for the small device
    QCheckBox   *m_mailStripHtml;    // convert HTML-only bodies to plain text
    QSpinBox    *m_mailAttachCap;    // strip attachments over N KB (0 = keep all)
    QSpinBox    *m_mailSizeCeiling;  // cap the size reported in STAT/LIST (0 = real)
    QSpinBox    *m_mailLimitCount;   // only expose newest N messages (0 = all)
    QSpinBox    *m_mailLimitDays;    // only expose messages newer than N days (0 = all)
    QLabel      *m_mailStatus;
    QLabel      *m_mailInstructions;
    QTableWidget *m_mailTable;
    QLabel      *m_mailStats;
    QHash<int, int> m_mailRows;   // session id -> table row

    QTimer        *m_statsTimer{nullptr};
    QElapsedTimer  m_uptime;
};
