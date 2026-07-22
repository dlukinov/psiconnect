#include "InternetShareWidget.h"

#include "core/AppSettings.h"
#include "core/ConnectionManager.h"
#include "core/InternetShareManager.h"
#include "core/PdaProfile.h"
#include "core/TlsRelay.h"
#include "core/TranscodingProxy.h"

#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTextBrowser>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>

namespace {

QString humanBytes(quint64 n)
{
    static const char *unit[] = { "B", "KB", "MB", "GB", "TB" };
    double v = double(n);
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; ++i; }
    return QStringLiteral("%1 %2").arg(v, 0, 'f', i ? 1 : 0).arg(QLatin1String(unit[i]));
}

QString formatUptime(qint64 secs)
{
    return QStringLiteral("%1:%2:%3")
        .arg(secs / 3600,        2, 10, QLatin1Char('0'))
        .arg((secs % 3600) / 60, 2, 10, QLatin1Char('0'))
        .arg(secs % 60,          2, 10, QLatin1Char('0'));
}

// Read cumulative bytes on the PPP interface: rx = from device, tx = to device.
bool readPppStats(quint64 *rx, quint64 *tx)
{
    const QStringList ifaces = QDir(QStringLiteral("/sys/class/net"))
        .entryList(QStringList() << QStringLiteral("ppp*"), QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &iface : ifaces) {
        QFile frx(QStringLiteral("/sys/class/net/%1/statistics/rx_bytes").arg(iface));
        QFile ftx(QStringLiteral("/sys/class/net/%1/statistics/tx_bytes").arg(iface));
        if (frx.open(QIODevice::ReadOnly) && ftx.open(QIODevice::ReadOnly)) {
            *rx = frx.readAll().trimmed().toULongLong();
            *tx = ftx.readAll().trimmed().toULongLong();
            return true;
        }
    }
    return false;
}

} // namespace

InternetShareWidget::InternetShareWidget(ConnectionManager *conn,
                                         InternetShareManager *share,
                                         TranscodingProxy *proxy,
                                         TlsRelay *pop3Relay,
                                         TlsRelay *smtpRelay,
                                         QWidget *parent)
    : QWidget(parent)
    , m_conn(conn)
    , m_share(share)
    , m_proxy(proxy)
    , m_pop3(pop3Relay)
    , m_smtp(smtpRelay)
{
    setupUi();

    // Provide the manager a GUI password prompt (used when no askpass is set).
    m_share->setPasswordPrompt([this](const QString &prompt, bool *ok) -> QString {
        return QInputDialog::getText(this, tr("Internet Sharing — Authorize"),
                                     prompt, QLineEdit::Password, QString(), ok);
    });

    connect(m_share, &InternetShareManager::shareStarting,
            this, &InternetShareWidget::onShareStarting);
    connect(m_share, &InternetShareManager::shareActive,
            this, &InternetShareWidget::onShareActive);
    connect(m_share, &InternetShareManager::shareStopped,
            this, &InternetShareWidget::onShareStopped);
    connect(m_share, &InternetShareManager::statusMessage,
            this, &InternetShareWidget::onStatus);
    connect(m_share, &InternetShareManager::errorOccurred,
            this, &InternetShareWidget::onError);

    // Web proxy signals.
    connect(m_proxy, &TranscodingProxy::started, this, &InternetShareWidget::onProxyStarted);
    connect(m_proxy, &TranscodingProxy::stopped, this, &InternetShareWidget::onProxyStopped);
    connect(m_proxy, &TranscodingProxy::logLine, this,
            [this](const QString &l) { appendLog(l); });
    connect(m_proxy, &TranscodingProxy::errorOccurred, this,
            [this](const QString &l) { appendLog(l, true); });
    // Mail relay signals (both directions share one status/stats panel).
    for (TlsRelay *r : { m_pop3, m_smtp }) {
        connect(r, &TlsRelay::started, this, &InternetShareWidget::onMailStateChanged);
        connect(r, &TlsRelay::stopped, this, &InternetShareWidget::onMailStateChanged);
        connect(r, &TlsRelay::statsChanged, this, &InternetShareWidget::updateMailStats);
        connect(r, &TlsRelay::logLine, this, [this](const QString &l) { appendLog(l); });
        connect(r, &TlsRelay::errorOccurred, this,
                [this](const QString &l) { appendLog(l, true); });
    }

    // Auto-start the proxy and mail relay when a share comes up (if enabled).
    connect(m_share, &InternetShareManager::shareActive, this, [this]() {
        if (AppSettings::proxyAutoStart() && !m_proxy->isRunning())
            m_proxy->start(quint16(AppSettings::proxyPort()));
        const bool haveServers = !AppSettings::mailPop3Host().isEmpty()
                              || !AppSettings::mailSmtpHost().isEmpty();
        if (AppSettings::mailAutoStart() && haveServers && !m_pop3->isRunning()) {
            applyMailSettings();
            if (!AppSettings::mailPop3Host().isEmpty())
                m_pop3->start(quint16(AppSettings::mailLocalPop3Port()));
            if (!AppSettings::mailSmtpHost().isEmpty())
                m_smtp->start(quint16(AppSettings::mailLocalSmtpPort()));
        }
    });

    // Live uptime + traffic counters while a share is active.
    m_statsTimer = new QTimer(this);
    m_statsTimer->setInterval(1000);
    connect(m_statsTimer, &QTimer::timeout, this, [this]() { updateTraffic(); });

    // Offer to clean up if a previous session left sharing configuration behind.
    m_recoverBanner->setVisible(m_share->hasLeftovers());

    updateControls();
    refreshSummary();
    updateGuide();
    if (m_proxy->isRunning()) onProxyStarted(m_proxy->port());
    else                      onProxyStopped();
    updateMailControls();
    updateMailStats();
}

void InternetShareWidget::setupUi()
{
    // The page stacks several groups (status, connection, traffic, proxy, mail,
    // guide/log) — more than fits a small window, so make it scrollable.
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *page = new QWidget(scroll);
    scroll->setWidget(page);
    outer->addWidget(scroll);

    auto *root = new QVBoxLayout(page);
    root->setContentsMargins(16, 16, 16, 16);
    root->setSpacing(12);

    auto *title = new QLabel(tr("<h2>Share Internet with device</h2>"), this);
    root->addWidget(title);

    auto *intro = new QLabel(
        tr("Give the connected Psion Internet access by running a PPP link over the "
           "serial cable and NAT-ing its traffic through this computer. This uses the "
           "cable instead of the file/organizer link — the two can't run at once."), this);
    intro->setWordWrap(true);
    intro->setStyleSheet(QStringLiteral("color:#888;"));
    root->addWidget(intro);

    // ── Recovery banner (hidden unless leftovers were detected) ────────────────
    m_recoverBanner = new QFrame(this);
    m_recoverBanner->setStyleSheet(QStringLiteral(
        "QFrame { background:#5a3a1a; border:1px solid #c46b02; border-radius:4px; }"
        "QLabel { color:#f0d0a0; border:none; }"));
    auto *recoverRow = new QHBoxLayout(m_recoverBanner);
    auto *recoverText = new QLabel(
        tr("Leftover Internet-sharing configuration from a previous session was found."),
        m_recoverBanner);
    recoverText->setWordWrap(true);
    m_recoverBtn = new QPushButton(tr("Clean up"), m_recoverBanner);
    recoverRow->addWidget(recoverText, 1);
    recoverRow->addWidget(m_recoverBtn);
    connect(m_recoverBtn, &QPushButton::clicked, this, &InternetShareWidget::onRecoverClicked);
    root->addWidget(m_recoverBanner);

    // ── Status ─────────────────────────────────────────────────────────────────
    // Sharing is started/stopped from the Dashboard; this page shows live status.
    m_statusLabel = new QLabel(this);
    root->addWidget(m_statusLabel);

    // ── Connection summary ─────────────────────────────────────────────────────
    auto *summaryGroup = new QGroupBox(tr("Connection"), this);
    auto *form = new QFormLayout(summaryGroup);
    m_ttyValue    = new QLabel(summaryGroup);
    m_baudValue   = new QLabel(summaryGroup);
    m_uplinkValue = new QLabel(summaryGroup);
    m_localValue  = new QLabel(summaryGroup);
    m_peerValue   = new QLabel(summaryGroup);
    m_dnsValue    = new QLabel(summaryGroup);
    form->addRow(tr("Serial port:"), m_ttyValue);
    form->addRow(tr("Speed:"),       m_baudValue);
    form->addRow(tr("Uplink:"),      m_uplinkValue);
    form->addRow(tr("Host address:"), m_localValue);
    form->addRow(tr("Device address:"), m_peerValue);
    form->addRow(tr("DNS:"),         m_dnsValue);
    root->addWidget(summaryGroup);

    // ── Live traffic ───────────────────────────────────────────────────────────
    auto *trafficGroup = new QGroupBox(tr("Traffic"), this);
    auto *trafficForm = new QFormLayout(trafficGroup);
    m_uptimeValue = new QLabel(QStringLiteral("—"), trafficGroup);
    m_txValue     = new QLabel(QStringLiteral("—"), trafficGroup);
    m_rxValue     = new QLabel(QStringLiteral("—"), trafficGroup);
    trafficForm->addRow(tr("Uptime:"),        m_uptimeValue);
    trafficForm->addRow(tr("Sent to device:"),      m_txValue);
    trafficForm->addRow(tr("Received from device:"), m_rxValue);
    root->addWidget(trafficGroup);

    // ── Web proxy (reach modern HTTPS from the vintage browser) ────────────────
    auto *proxyGroup = new QGroupBox(tr("Web proxy (for HTTPS)"), this);
    auto *proxyLayout = new QVBoxLayout(proxyGroup);
    auto *proxyBlurb = new QLabel(
        tr("The device's old TLS can't reach modern HTTPS sites. Run this and PsiConnect "
           "does the TLS for it. In the device browser set <b>only the HTTP proxy</b> to "
           "the address below (leave the HTTPS proxy blank) and browse with "
           "<b>http://</b> addresses — the proxy upgrades them to real HTTPS."), proxyGroup);
    proxyBlurb->setWordWrap(true);
    proxyBlurb->setStyleSheet(QStringLiteral("color:#888;"));
    proxyLayout->addWidget(proxyBlurb);
    auto *proxyRow = new QHBoxLayout;
    m_proxyStatus = new QLabel(proxyGroup);
    m_proxyBtn = new QPushButton(proxyGroup);
    m_proxyBtn->setMinimumWidth(140);
    connect(m_proxyBtn, &QPushButton::clicked, this, &InternetShareWidget::onProxyToggle);
    proxyRow->addWidget(m_proxyStatus, 1);
    proxyRow->addWidget(m_proxyBtn);
    proxyLayout->addLayout(proxyRow);
    root->addWidget(proxyGroup);

    // ── Mail relay ─────────────────────────────────────────────────────────────
    buildMailGroup(page, root);

    // ── On-device guide + activity log side by side ────────────────────────────
    auto *bottomRow = new QHBoxLayout;

    auto *guideGroup = new QGroupBox(tr("On the Psion"), this);
    auto *guideLayout = new QVBoxLayout(guideGroup);
    m_guide = new QTextBrowser(guideGroup);
    m_guide->setOpenExternalLinks(true);
    guideLayout->addWidget(m_guide);
    bottomRow->addWidget(guideGroup, 1);

    auto *logGroup = new QGroupBox(tr("Activity"), this);
    auto *logLayout = new QVBoxLayout(logGroup);
    m_log = new QPlainTextEdit(logGroup);
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(2000);
    logLayout->addWidget(m_log);
    bottomRow->addWidget(logGroup, 1);

    root->addLayout(bottomRow, 1);
}

// ── Profile / lifecycle ─────────────────────────────────────────────────────

void InternetShareWidget::setProfile(PdaProfile *profile)
{
    m_profile = profile;
    refreshSummary();
    updateControls();
    updateGuide();
}

void InternetShareWidget::onDeviceConnected(PdaProfile *profile)
{
    setProfile(profile);
}

void InternetShareWidget::onDeviceDisconnected()
{
    refreshSummary();
    updateControls();
}

// ── Actions ─────────────────────────────────────────────────────────────────

void InternetShareWidget::onRecoverClicked()
{
    m_recoverBanner->setVisible(false);
    m_share->recover();
}

// ── Manager signals ─────────────────────────────────────────────────────────

void InternetShareWidget::onShareStarting()
{
    m_log->clear();
    setStatus(QStringLiteral("#3d6faf"), tr("Starting…"));
}

void InternetShareWidget::onShareActive(const QString &localIp, const QString &peerIp)
{
    setStatus(QStringLiteral("#2e7d32"), tr("Active — device online"));
    m_localValue->setText(localIp);
    m_peerValue->setText(peerIp);
    m_uptime.start();
    m_statsTimer->start();
    updateTraffic();
}

void InternetShareWidget::onShareStopped()
{
    // The proxy and mail relay are only reachable over the (now-gone) PPP link.
    if (m_proxy->isRunning())
        m_proxy->stop();
    m_pop3->stop();
    m_smtp->stop();
    m_statsTimer->stop();
    m_uptimeValue->setText(QStringLiteral("—"));
    m_txValue->setText(QStringLiteral("—"));
    m_rxValue->setText(QStringLiteral("—"));
    updateControls();
    refreshSummary();
}

void InternetShareWidget::onStatus(const QString &message)
{
    appendLog(message);
    // While starting/active, reflect the latest status next to the dot.
    if (m_share->isActive() && !message.isEmpty())
        m_statusLabel->setToolTip(message);
}

void InternetShareWidget::onError(const QString &message)
{
    appendLog(message, /*error=*/true);
    setStatus(QStringLiteral("#c0392b"), tr("Error"));
}

// ── Web proxy ────────────────────────────────────────────────────────────────

void InternetShareWidget::onProxyToggle()
{
    if (m_proxy->isRunning())
        m_proxy->stop();
    else
        m_proxy->start(quint16(AppSettings::proxyPort()));
}

void InternetShareWidget::onProxyStarted(quint16 port)
{
    const QString host = m_profile ? m_share->resolveParams(m_profile).localIp
                                   : AppSettings::shareLocalIp();
    m_proxyStatus->setText(tr("<span style='color:#2e7d32; font-size:16px;'>●</span>&nbsp;"
        "Serving on <b>%1:%2</b> — set as the browser's HTTP proxy (leave HTTPS blank)")
        .arg(host).arg(port));
    m_proxyBtn->setText(tr("Stop Proxy"));
}

void InternetShareWidget::onProxyStopped()
{
    m_proxyStatus->setText(QStringLiteral(
        "<span style='color:#888888; font-size:16px;'>●</span>&nbsp;<b>%1</b>")
        .arg(tr("Stopped")));
    m_proxyBtn->setText(tr("Start Proxy"));
}

// ── Mail relay ───────────────────────────────────────────────────────────────

void InternetShareWidget::buildMailGroup(QWidget *parent, QVBoxLayout *into)
{
    auto *group = new QGroupBox(tr("Mail relay (SMTP/POP3 over TLS)"), parent);
    auto *layout = new QVBoxLayout(group);

    auto *blurb = new QLabel(
        tr("The device's mail client has no usable TLS, so it can't reach a modern mail "
           "server on its own. PsiConnect does the TLS here and relays the session "
           "through. Your account name and password are entered on the Psion and pass "
           "straight through — PsiConnect never sees or stores them."), group);
    blurb->setWordWrap(true);
    blurb->setStyleSheet(QStringLiteral("color:#888;"));
    layout->addWidget(blurb);

    auto *form = new QFormLayout;

    m_popHostEdit = new QLineEdit(group);
    m_popHostEdit->setPlaceholderText(QStringLiteral("pop.example.net"));
    m_popPortSpin = new QSpinBox(group);
    m_popPortSpin->setRange(1, 65535);
    m_popStartTls = new QCheckBox(tr("STARTTLS"), group);
    m_popStartTls->setToolTip(tr("Off = implicit TLS (usually port 995).\n"
                                 "On = connect in the clear and upgrade (usually port 110)."));
    auto *popRow = new QHBoxLayout;
    popRow->addWidget(m_popHostEdit, 1);
    popRow->addWidget(new QLabel(tr("port"), group));
    popRow->addWidget(m_popPortSpin);
    popRow->addWidget(m_popStartTls);
    form->addRow(tr("Incoming (POP3):"), popRow);

    m_smtpHostEdit = new QLineEdit(group);
    m_smtpHostEdit->setPlaceholderText(QStringLiteral("smtp.example.net"));
    m_smtpPortSpin = new QSpinBox(group);
    m_smtpPortSpin->setRange(1, 65535);
    m_smtpStartTls = new QCheckBox(tr("STARTTLS"), group);
    m_smtpStartTls->setToolTip(tr("Off = implicit TLS (usually port 465).\n"
                                  "On = connect in the clear and upgrade (usually port 587)."));
    auto *smtpRow = new QHBoxLayout;
    smtpRow->addWidget(m_smtpHostEdit, 1);
    smtpRow->addWidget(new QLabel(tr("port"), group));
    smtpRow->addWidget(m_smtpPortSpin);
    smtpRow->addWidget(m_smtpStartTls);
    form->addRow(tr("Outgoing (SMTP):"), smtpRow);

    m_localPopSpin = new QSpinBox(group);
    m_localPopSpin->setRange(1025, 65535);   // stay above 1024 so we never need root
    m_localSmtpSpin = new QSpinBox(group);
    m_localSmtpSpin->setRange(1025, 65535);
    auto *localRow = new QHBoxLayout;
    localRow->addWidget(new QLabel(tr("POP3"), group));
    localRow->addWidget(m_localPopSpin);
    localRow->addSpacing(16);
    localRow->addWidget(new QLabel(tr("SMTP"), group));
    localRow->addWidget(m_localSmtpSpin);
    localRow->addStretch();
    form->addRow(tr("Listen on (for the device):"), localRow);
    layout->addLayout(form);

    auto *row = new QHBoxLayout;
    m_mailStatus = new QLabel(group);
    m_mailBtn = new QPushButton(group);
    m_mailBtn->setMinimumWidth(160);
    connect(m_mailBtn, &QPushButton::clicked, this, &InternetShareWidget::onMailToggle);
    row->addWidget(m_mailStatus, 1);
    row->addWidget(m_mailBtn);
    layout->addLayout(row);

    m_mailInstructions = new QLabel(group);
    m_mailInstructions->setWordWrap(true);
    m_mailInstructions->setTextFormat(Qt::RichText);
    layout->addWidget(m_mailInstructions);

    m_mailStats = new QLabel(group);
    m_mailStats->setStyleSheet(QStringLiteral("color:#888;"));
    layout->addWidget(m_mailStats);

    into->addWidget(group);

    // Load persisted values, then keep them saved as they're edited.
    m_popHostEdit->setText(AppSettings::mailPop3Host());
    m_popPortSpin->setValue(AppSettings::mailPop3Port());
    m_popStartTls->setChecked(AppSettings::mailPop3StartTls());
    m_smtpHostEdit->setText(AppSettings::mailSmtpHost());
    m_smtpPortSpin->setValue(AppSettings::mailSmtpPort());
    m_smtpStartTls->setChecked(AppSettings::mailSmtpStartTls());
    m_localPopSpin->setValue(AppSettings::mailLocalPop3Port());
    m_localSmtpSpin->setValue(AppSettings::mailLocalSmtpPort());

    const auto persist = [this]() { saveMailSettings(); updateMailControls(); };
    connect(m_popHostEdit,  &QLineEdit::editingFinished, this, persist);
    connect(m_smtpHostEdit, &QLineEdit::editingFinished, this, persist);
    connect(m_popStartTls,  &QCheckBox::toggled, this, persist);
    connect(m_smtpStartTls, &QCheckBox::toggled, this, persist);
    for (QSpinBox *s : { m_popPortSpin, m_smtpPortSpin, m_localPopSpin, m_localSmtpSpin })
        connect(s, QOverload<int>::of(&QSpinBox::valueChanged), this, persist);
}

void InternetShareWidget::saveMailSettings()
{
    AppSettings::setMailPop3Host(m_popHostEdit->text());
    AppSettings::setMailPop3Port(m_popPortSpin->value());
    AppSettings::setMailPop3StartTls(m_popStartTls->isChecked());
    AppSettings::setMailSmtpHost(m_smtpHostEdit->text());
    AppSettings::setMailSmtpPort(m_smtpPortSpin->value());
    AppSettings::setMailSmtpStartTls(m_smtpStartTls->isChecked());
    AppSettings::setMailLocalPop3Port(m_localPopSpin->value());
    AppSettings::setMailLocalSmtpPort(m_localSmtpSpin->value());
}

void InternetShareWidget::applyMailSettings()
{
    m_pop3->setLabel(tr("POP3"));
    m_pop3->setUpstream(AppSettings::mailPop3Host(),
                        quint16(AppSettings::mailPop3Port()),
                        AppSettings::mailPop3StartTls() ? TlsRelay::TlsMode::StartTls
                                                        : TlsRelay::TlsMode::Implicit,
                        TlsRelay::Protocol::Pop3);
    m_smtp->setLabel(tr("SMTP"));
    m_smtp->setUpstream(AppSettings::mailSmtpHost(),
                        quint16(AppSettings::mailSmtpPort()),
                        AppSettings::mailSmtpStartTls() ? TlsRelay::TlsMode::StartTls
                                                        : TlsRelay::TlsMode::Implicit,
                        TlsRelay::Protocol::Smtp);
}

void InternetShareWidget::onMailToggle()
{
    if (m_pop3->isRunning() || m_smtp->isRunning()) {
        m_pop3->stop();
        m_smtp->stop();
        return;
    }

    saveMailSettings();
    if (AppSettings::mailPop3Host().isEmpty() && AppSettings::mailSmtpHost().isEmpty()) {
        QMessageBox::information(this, tr("Mail relay"),
            tr("Enter at least one mail server (incoming or outgoing) first."));
        return;
    }
    applyMailSettings();
    if (!AppSettings::mailPop3Host().isEmpty())
        m_pop3->start(quint16(AppSettings::mailLocalPop3Port()));
    if (!AppSettings::mailSmtpHost().isEmpty())
        m_smtp->start(quint16(AppSettings::mailLocalSmtpPort()));
}

void InternetShareWidget::onMailStateChanged()
{
    updateMailControls();
    updateMailStats();
}

void InternetShareWidget::updateMailControls()
{
    const bool running = m_pop3->isRunning() || m_smtp->isRunning();
    m_mailBtn->setText(running ? tr("Stop Mail Relay") : tr("Start Mail Relay"));
    m_mailStatus->setText(QStringLiteral(
        "<span style='color:%1; font-size:16px;'>●</span>&nbsp;<b>%2</b>")
        .arg(running ? QStringLiteral("#2e7d32") : QStringLiteral("#888888"),
             running ? tr("Running") : tr("Stopped")));

    if (!running) {
        m_mailInstructions->setText(tr("<i style='color:#888'>Start the relay to see the "
                                       "settings to enter on the Psion.</i>"));
        return;
    }

    const QString host = m_profile ? m_share->resolveParams(m_profile).localIp
                                   : AppSettings::shareLocalIp();
    QStringList lines;
    if (m_pop3->isRunning())
        lines << tr("Incoming (POP3) server: <b>%1</b> &nbsp; port <b>%2</b>")
                     .arg(host).arg(m_pop3->port());
    if (m_smtp->isRunning())
        lines << tr("Outgoing (SMTP) server: <b>%1</b> &nbsp; port <b>%2</b>")
                     .arg(host).arg(m_smtp->port());
    lines << tr("Security / SSL on the device: <b>None</b> — PsiConnect adds the TLS.");
    lines << tr("Account name and password: as given by your mail provider.");
    m_mailInstructions->setText(tr("<p>Enter these in the Psion's mail account:</p><p>%1</p>")
                                    .arg(lines.join(QStringLiteral("<br>"))));
}

void InternetShareWidget::updateMailStats()
{
    const int conns = m_pop3->connectionsServed() + m_smtp->connectionsServed();
    const quint64 toDev   = quint64(m_pop3->bytesToDevice()   + m_smtp->bytesToDevice());
    const quint64 fromDev = quint64(m_pop3->bytesFromDevice() + m_smtp->bytesFromDevice());
    m_mailStats->setText(tr("Sessions: %1 · To device: %2 · From device: %3")
                             .arg(conns).arg(humanBytes(toDev), humanBytes(fromDev)));
}

// ── Rendering ────────────────────────────────────────────────────────────────

void InternetShareWidget::updateControls()
{
    if (m_share->isActive())
        setStatus(QStringLiteral("#2e7d32"), tr("Active"));
    else
        setStatus(QStringLiteral("#888888"), tr("Inactive"));
}

void InternetShareWidget::updateTraffic()
{
    if (!m_share->isActive()) return;
    m_uptimeValue->setText(formatUptime(m_uptime.elapsed() / 1000));
    quint64 rx = 0, tx = 0;
    if (readPppStats(&rx, &tx)) {
        m_txValue->setText(humanBytes(tx));
        m_rxValue->setText(humanBytes(rx));
    }
}

void InternetShareWidget::refreshSummary()
{
    if (!m_profile) {
        for (QLabel *l : { m_ttyValue, m_baudValue, m_uplinkValue,
                           m_localValue, m_peerValue, m_dnsValue })
            l->setText(QStringLiteral("—"));
        return;
    }
    const auto p = m_share->resolveParams(m_profile);
    m_ttyValue->setText(p.tty);
    m_baudValue->setText(tr("%1 baud").arg(p.baud));
    m_uplinkValue->setText(p.uplink.isEmpty() ? tr("(not detected)") : p.uplink);
    m_localValue->setText(p.localIp);
    m_peerValue->setText(p.peerIp);
    m_dnsValue->setText(p.dns);
}

void InternetShareWidget::setStatus(const QString &color, const QString &text)
{
    m_statusLabel->setText(QStringLiteral(
        "<span style='color:%1; font-size:16px;'>●</span>&nbsp;<b>%2</b>")
        .arg(color, text.toHtmlEscaped()));
}

void InternetShareWidget::appendLog(const QString &line, bool error)
{
    if (line.isEmpty()) return;
    const QString ts = QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
    const QString html = error
        ? QStringLiteral("<span style='color:#c0392b'>%1  %2</span>")
              .arg(ts, line.toHtmlEscaped())
        : QStringLiteral("%1  %2").arg(ts, line.toHtmlEscaped());
    m_log->appendHtml(html);
}

void InternetShareWidget::updateGuide()
{
    // resolveParams() handles a null profile: tty/baud fall back to defaults while
    // the addresses/DNS still resolve, so the guide always shows real values.
    const auto p = m_share->resolveParams(m_profile);
    const bool sibo = m_profile && m_profile->platform() == PsionPlatform::SIBO;

    QString html;
    html += tr(
        "<p><b>First, turn off Remote Link on the Psion</b> (Control Panel → "
        "Remote link → set the link to <b>Off</b>). While Remote Link is on, the "
        "device keeps the cable busy with the PsiWin/plptools connection, so the "
        "Internet connection can't use it — this is the device-side mirror of "
        "PsiConnect releasing the cable from the file link.</p>"
        "<p>Then set up an Internet connection on the Psion that uses the "
        "<b>serial cable</b> (not a modem):</p>");

    if (sibo) {
        html += tr(
            "<ol>"
            "<li>Install a TCP/IP stack such as <b>PsiMail Internet</b> or "
            "<b>PsiStack</b> (Series 3 has none built in).</li>"
            "<li>Configure it to connect over the <b>cable</b> at <b>%1 baud</b>, "
            "flow control <b>None</b>, <b>no dialling</b> and no login script.</li>"
            "<li>Set a <b>static IP</b> of <b>%2</b> and DNS <b>%3</b>.</li>"
            "<li>Connect — you should get a PPP link to this computer.</li>"
            "</ol>")
            .arg(QString::number(p.baud), p.peerIp, p.dns);
    } else {
        html += tr(
            "<p><b>Modem</b> (Control Panel → Modems) — create/select one:</p>"
            "<ul>"
            "<li>Connected via the <b>cable</b>, speed <b>%1 baud</b>.</li>"
            "<li>Flow control <b>None</b>; Carrier &amp; Terminal detect <b>Off</b>.</li>"
            "</ul>"
            "<p><b>Internet</b> (Control Panel → Internet) — new service:</p>"
            "<ul>"
            "<li>Connection type: <b>Direct</b> — <u>not</u> a dialled number.</li>"
            "<li><b>No</b> manual login and <b>no</b> login script.</li>"
            "<li>Authentication: <b>none</b> (blank username/password).</li>"
            "<li>Device IP: <b>%2</b>; DNS: <b>%3</b>.</li>"
            "</ul>"
            "<p>Then open Web/Email and connect.</p>")
            .arg(QString::number(p.baud), p.peerIp, p.dns);
    }

    html += tr(
        "<p style='color:#c46b02'><i>If the device says <b>“Network problem”</b>, it "
        "is still trying to dial as a modem — set the connection type to "
        "<b>Direct</b> so it starts PPP straight away.</i></p>"
        "<p style='color:#888'><i>At serial speeds and with the device's vintage "
        "browser, expect email, plain HTTP and telnet/ssh to work — the modern "
        "HTTPS web is largely out of reach.</i></p>");

    m_guide->setHtml(html);
}
