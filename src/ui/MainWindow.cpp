#include "MainWindow.h"
#include "ProfileDialog.h"
#include "SettingsDialog.h"
#include "DashboardWidget.h"
#include "FileManagerWidget.h"
#include "OrganizerWidget.h"
#include "AppManagerWidget.h"
#include "AppStoreWidget.h"
#include "LogsWidget.h"
#include "InternetShareWidget.h"

#include "core/ProfileManager.h"
#include "core/ConnectionManager.h"
#include "core/InternetShareManager.h"
#include "core/TranscodingProxy.h"
#include "core/MailInterceptor.h"
#include "core/DnsSniffer.h"
#include "core/DeviceDetector.h"
#include "core/AppLibrary.h"
#include "core/AppSettings.h"
#include "core/PdaProfile.h"
#include "core/LogBridge.h"

#include <QAction>
#include <QApplication>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , m_profileManager(new ProfileManager(this))
    , m_connectionManager(new ConnectionManager(this))
    , m_shareManager(new InternetShareManager(m_connectionManager, this))
    , m_proxy(new TranscodingProxy(this))
    , m_mailInterceptor(new MailInterceptor(this))
    , m_dnsSniffer(new DnsSniffer(this))
    , m_deviceDetector(new DeviceDetector(this))
    , m_appLibrary(new AppLibrary(this))
{
    setWindowTitle(tr("PsiConnect"));
    setWindowIcon(QIcon(QStringLiteral(":/icons/psiconnect.svg")));
    setMinimumSize(900, 600);
    resize(1100, 700);

    m_mailInterceptor->setDnsSniffer(m_dnsSniffer);

    m_profileManager->load();
    m_appLibrary->load();

    setupUi();
    setupActions();
    setupStatusBar();
    connectBackend();

    // Reflect the initially-selected profile's platform (Organizer off on EPOC).
    updateOrganizerAvailability(m_dashboardWidget->selectedProfile());
    updateInternetAvailability(m_shareManager->isActive() || m_shareManager->hasLeftovers());
    m_shareWidget->setProfile(m_dashboardWidget->selectedProfile());

    m_deviceDetector->start();
}

MainWindow::~MainWindow() = default;

void MainWindow::forceDisconnect()
{
    m_mailInterceptor->stop();
    m_dnsSniffer->stop();
    m_shareManager->shutdownCleanup();
    m_connectionManager->disconnectDevice();
}

void MainWindow::setupUi()
{
    m_centralWidget = new QWidget(this);
    setCentralWidget(m_centralWidget);

    auto *rootLayout = new QHBoxLayout(m_centralWidget);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // ── Sidebar ───────────────────────────────────────────────────────────────
    m_sidebar = new QListWidget(m_centralWidget);
    m_sidebar->setFixedWidth(160);
    m_sidebar->setFrameShape(QFrame::NoFrame);
    // Note: list rules are order-sensitive (equal specificity → last wins), and
    // ":hover:!selected" made hovered rows shift right — so use a plain ":hover"
    // and let ":selected" (listed after) win when a row is both. ":disabled" greys
    // the Organizer tab when it's unavailable (EPOC); "border: none" on the base
    // item keeps the box model identical across states so text never shifts.
    m_sidebar->setStyleSheet(QStringLiteral(
        "QListWidget { background: #2b2b2b; color: #cccccc; border: none; font-size: 13px; outline: 0; }"
        "QListWidget::item { padding: 10px 14px; border: none; }"
        "QListWidget::item:hover { background: #3a3a3a; }"
        "QListWidget::item:selected { background: #3d6faf; color: white; }"
        "QListWidget::item:disabled { color: #666666; }"));

    struct SidebarPage { QString label; QString icon; };
    const QList<SidebarPage> pages {
        { tr("Dashboard"),    QStringLiteral(":/icons/dashboard.svg") },
        { tr("Internet"),     QStringLiteral(":/icons/internet.svg")  },
        { tr("File Manager"), QStringLiteral(":/icons/files.svg")     },
        { tr("Organizer"),    QStringLiteral(":/icons/organizer.svg") },
        { tr("App Manager"),  QStringLiteral(":/icons/apps.svg")      },
        { tr("App Store"),    QStringLiteral(":/icons/store.svg")     },
        { tr("Logs"),         QStringLiteral(":/icons/logs.svg")      },
    };
    m_sidebar->setIconSize(QSize(20, 20));
    for (const auto &pg : pages)
        new QListWidgetItem(QIcon(pg.icon), pg.label, m_sidebar);
    m_sidebar->setCurrentRow(0);

    // ── Content stack ─────────────────────────────────────────────────────────
    m_stack = new QStackedWidget(m_centralWidget);

    m_dashboardWidget   = new DashboardWidget(m_profileManager,
                                               m_connectionManager, m_shareManager, m_stack);
    m_fileManagerWidget = new FileManagerWidget(m_connectionManager, m_stack);
    m_organizerWidget   = new OrganizerWidget(m_connectionManager, m_stack);
    m_appManagerWidget  = new AppManagerWidget(m_connectionManager, m_stack);
    m_appStoreWidget    = new AppStoreWidget(m_appLibrary,
                                             m_connectionManager, m_stack);
    m_logsWidget        = new LogsWidget(m_stack);
    m_shareWidget       = new InternetShareWidget(m_connectionManager,
                                                  m_shareManager, m_proxy,
                                                  m_mailInterceptor, m_stack);

    m_stack->addWidget(m_dashboardWidget);
    m_stack->addWidget(m_shareWidget);
    m_stack->addWidget(m_fileManagerWidget);
    m_stack->addWidget(m_organizerWidget);
    m_stack->addWidget(m_appManagerWidget);
    m_stack->addWidget(m_appStoreWidget);
    m_stack->addWidget(m_logsWidget);

    rootLayout->addWidget(m_sidebar);
    rootLayout->addWidget(m_stack, 1);

    connect(m_sidebar, &QListWidget::currentRowChanged,
            this, &MainWindow::onSidebarSelectionChanged);

    // Forward connection requests from the dashboard
    connect(m_dashboardWidget, &DashboardWidget::connectRequested,
            this, &MainWindow::onConnectRequested);
    connect(m_dashboardWidget, &DashboardWidget::disconnectRequested,
            this, &MainWindow::onDisconnectRequested);
    connect(m_dashboardWidget, &DashboardWidget::newProfileRequested,
            this, &MainWindow::onNewProfile);
    connect(m_dashboardWidget, &DashboardWidget::editProfileRequested,
            this, &MainWindow::onEditProfile);
    // When not connected, browsing a profile in the dashboard shows its stored
    // organizer data offline.
    connect(m_dashboardWidget, &DashboardWidget::profileSelected, this,
            [this](PdaProfile *p) {
                m_shareWidget->setProfile(p);
                if (!m_connectionManager->isConnected()) {
                    updateOrganizerAvailability(p);
                    m_organizerWidget->showProfile(p);
                }
            });

        connect(LogBridge::instance(), &LogBridge::lineReady,
            m_logsWidget, &LogsWidget::appendLog);
}

void MainWindow::setupActions()
{
    // ── File menu ─────────────────────────────────────────────────────────────
    auto *fileMenu = menuBar()->addMenu(tr("&File"));

    m_actNewProfile = new QAction(tr("&New PDA Profile…"), this);
    m_actNewProfile->setShortcut(QKeySequence::New);
    connect(m_actNewProfile, &QAction::triggered, this, &MainWindow::onNewProfile);
    fileMenu->addAction(m_actNewProfile);

    fileMenu->addSeparator();
    QAction *actQuit = fileMenu->addAction(tr("&Quit"), qApp, &QApplication::quit,
                                            QKeySequence::Quit);
    Q_UNUSED(actQuit)

    // ── Connection menu ───────────────────────────────────────────────────────
    auto *connMenu = menuBar()->addMenu(tr("&Connection"));

    m_actConnect = new QAction(tr("&Connect…"), this);
    connect(m_actConnect, &QAction::triggered, this, [this]() {
        const auto profiles = m_profileManager->profiles();
        if (profiles.isEmpty()) {
            QMessageBox::information(this, tr("No Profiles"),
                tr("Create a PDA profile first (File → New PDA Profile)."));
            return;
        }
        onConnectRequested(profiles.first(),
                           profiles.first()->lastPort().isEmpty()
                               ? QStringLiteral("/dev/ttyS0")
                               : profiles.first()->lastPort());
    });
    connMenu->addAction(m_actConnect);

    m_actDisconnect = new QAction(tr("&Disconnect"), this);
    m_actDisconnect->setEnabled(false);
    connect(m_actDisconnect, &QAction::triggered, this, &MainWindow::onDisconnectRequested);
    connMenu->addAction(m_actDisconnect);

    connMenu->addSeparator();
    m_actSettings = new QAction(tr("ncpd &Settings…"), this);
    m_actSettings->setShortcut(QKeySequence::Preferences);
    connect(m_actSettings, &QAction::triggered, this, &MainWindow::onOpenSettings);
    connMenu->addAction(m_actSettings);

    // ── Help menu ─────────────────────────────────────────────────────────────
    auto *helpMenu = menuBar()->addMenu(tr("&Help"));
    m_actAbout = helpMenu->addAction(tr("&About PsiConnect"), this, [this]() {
        QMessageBox::about(this, tr("About PsiConnect"),
            tr("<b>PsiConnect 0.5.0</b><br>"
               "Qt GUI frontend for the plptools Psion PDA connectivity library.<br><br>"
               "Files, organizer sync, backup, app install, and Internet access for "
               "SIBO (Series 3) and EPOC (Series 5) devices."));
    });
}

void MainWindow::setupStatusBar()
{
    m_statusLabel = new QLabel(tr("Not connected"), this);
    statusBar()->addPermanentWidget(m_statusLabel);

    auto *sep = new QFrame(this);
    sep->setFrameShape(QFrame::VLine);
    sep->setFrameShadow(QFrame::Sunken);
    statusBar()->addPermanentWidget(sep);

    // Live ncpd indicator: which TCP port is active, and whose ncpd owns it.
    m_ncpdLabel = new QLabel(this);
    statusBar()->addPermanentWidget(m_ncpdLabel);

    // Refresh periodically so an external ncpd appearing/leaving on the port is
    // reflected without user action. The loopback probe is effectively instant.
    auto *ncpdTimer = new QTimer(this);
    ncpdTimer->setInterval(4000);
    connect(ncpdTimer, &QTimer::timeout, this, &MainWindow::updateNcpdIndicator);
    ncpdTimer->start();

    updateNcpdIndicator();
}

void MainWindow::updateNcpdIndicator()
{
    const int port = AppSettings::ncpdPort();
    QString text, color, tip;

    if (m_connectionManager->isConnected()) {
        text  = tr("ncpd :%1 ●").arg(port);
        color = QStringLiteral("#2e7d32");           // green
        tip   = tr("Connected through PsiConnect's ncpd on 127.0.0.1:%1").arg(port);
    } else if (m_connectionManager->isOwnNcpdRunning()) {
        text  = tr("ncpd :%1 …").arg(port);
        color = QStringLiteral("#3d6faf");           // blue
        tip   = tr("PsiConnect's ncpd is running on 127.0.0.1:%1, waiting for the Psion").arg(port);
    } else if (ConnectionManager::isNcpdPortInUse(port)) {
        text  = tr("ncpd :%1 ⚠ external").arg(port);
        color = QStringLiteral("#c46b02");           // amber
        tip   = tr("Port %1 is held by another ncpd (e.g. the system plptools service). "
                   "PsiConnect can't start its own here — pick a free port in ncpd Settings.").arg(port);
    } else {
        text  = tr("ncpd :%1").arg(port);
        color = QStringLiteral("#888888");           // grey / idle
        tip   = tr("ncpd port %1 — idle. Change it in Connection → ncpd Settings.").arg(port);
    }

    m_ncpdLabel->setText(text);
    m_ncpdLabel->setStyleSheet(QStringLiteral("color:%1; padding:0 8px;").arg(color));
    m_ncpdLabel->setToolTip(tip);
}

void MainWindow::updateOrganizerAvailability(PdaProfile *profile)
{
    // Organizer sync/browse only supports SIBO (Series 3). Disable the tab for
    // EPOC (Series 5/5mx) devices so users aren't offered a feature that can't
    // read their data. Row index matches the "Organizer" entry in setupUi().
    constexpr int kOrganizerPage = 3;
    QListWidgetItem *item = m_sidebar->item(kOrganizerPage);
    if (!item) return;

    const bool epoc = profile && profile->platform() == PsionPlatform::EPOC;

    Qt::ItemFlags f = item->flags();
    if (epoc) f &= ~(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    else      f |=  (Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    item->setFlags(f);
    item->setToolTip(epoc
        ? tr("Organizer is not available for EPOC (Series 5) devices.")
        : QString());

    // If the Organizer page is showing when it gets disabled, fall back to the
    // Dashboard so the user isn't left on a now-unreachable page.
    if (epoc && m_stack->currentIndex() == kOrganizerPage)
        m_sidebar->setCurrentRow(0);
}

void MainWindow::updateInternetAvailability(bool available)
{
    // The Internet page is only useful while a share is running (or there are
    // leftovers to clean up); it's started/stopped from the Dashboard.
    constexpr int kInternetPage = 1;
    QListWidgetItem *item = m_sidebar->item(kInternetPage);
    if (!item) return;

    Qt::ItemFlags f = item->flags();
    if (available) f |=  (Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    else           f &= ~(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    item->setFlags(f);
    item->setToolTip(available
        ? QString()
        : tr("Start Internet sharing from the Dashboard to open this page."));

    if (!available && m_stack->currentIndex() == kInternetPage)
        m_sidebar->setCurrentRow(0);
}

void MainWindow::connectBackend()
{
    connect(m_deviceDetector, &DeviceDetector::deviceArrived,
            this, &MainWindow::onDeviceArrived);

    connect(m_connectionManager, &ConnectionManager::deviceConnected,
            this, &MainWindow::onDeviceConnected);
    connect(m_connectionManager, &ConnectionManager::deviceDisconnected,
            this, &MainWindow::onDeviceDisconnected);
    connect(m_connectionManager, &ConnectionManager::statusMessage,
            this, &MainWindow::onStatusMessage);
    connect(m_connectionManager, &ConnectionManager::errorOccurred,
            this, [this](const QString &msg) {
        statusBar()->showMessage(tr("Error: %1").arg(msg), 5000);
    });

    // Mail interception: bring up the local listeners and register the redirect
    // ports *before* the share adds its iptables rules. shareStarting() is emitted
    // at the very start of startShare(), synchronously, so this runs first.
    connect(m_shareManager, &InternetShareManager::shareStarting, this, [this]() {
        if (!AppSettings::mailInterceptEnabled()) {
            m_shareManager->setMailRedirect(0, 0, {});
            return;
        }
        const QString dns = m_shareManager->resolveParams(
            m_dashboardWidget->selectedProfile()).dns;
        m_dnsSniffer->setResolver(dns);

        MailMessageFilter::Options fo;
        fo.stripHtml = AppSettings::mailStripHtml();
        fo.stripAttachmentsOverKb = AppSettings::mailStripAttachmentsOverKb();
        fo.targetCharset = AppSettings::proxyCharset().toLatin1();   // the device code page
        m_mailInterceptor->setSlimming(AppSettings::mailSlimMessages(), fo);
        m_mailInterceptor->setReportedSizeCeiling(
            AppSettings::mailReportedSizeCeilingKb() * 1024);
        m_mailInterceptor->setDownloadWindow(AppSettings::mailLimitCount(),
                                             AppSettings::mailLimitDays());
        // Recode to/from the device's code page (the same one the web proxy uses).
        const QByteArray codePage = AppSettings::proxyCharset().toLatin1();
        m_mailInterceptor->setRecoding(!codePage.isEmpty(), codePage);

        const bool mailUp = m_mailInterceptor->start();
        const bool dnsUp  = m_dnsSniffer->start();
        if (mailUp && dnsUp) {
            m_shareManager->setMailRedirect(m_mailInterceptor->port(),
                                            m_dnsSniffer->port(),
                                            AppSettings::mailInterceptPorts());
        } else {
            m_shareManager->setMailRedirect(0, 0, {});   // don't redirect into nothing
        }
    });

    // The Internet page is available only while a share is running (or starting).
    connect(m_shareManager, &InternetShareManager::shareStarting, this,
            [this]() { updateInternetAvailability(true); });
    connect(m_shareManager, &InternetShareManager::shareActive, this,
            [this]() { updateInternetAvailability(true); });
    connect(m_shareManager, &InternetShareManager::shareStopped, this, [this]() {
        // The listeners are only reachable over the now-gone PPP link.
        m_mailInterceptor->stop();
        m_dnsSniffer->stop();
        updateInternetAvailability(m_shareManager->hasLeftovers());
    });
    connect(m_shareManager, &InternetShareManager::errorOccurred, this,
            [this](const QString &msg) {
        statusBar()->showMessage(tr("Internet sharing: %1").arg(msg), 6000);
    });
}

void MainWindow::onDeviceArrived(const QString &port)
{
    statusBar()->showMessage(tr("Psion device detected on %1").arg(port), 4000);
    // Don't auto-connect ncpd while an Internet share owns the serial port — pppd
    // is using it, and starting ncpd would collide.
    if (m_shareManager->isActive())
        return;
    // Check if we have a profile with this port; auto-connect if so
    const auto profiles = m_profileManager->profiles();
    for (auto *p : profiles) {
        if (p->lastPort() == port && !m_connectionManager->isConnected()) {
            onConnectRequested(p, port);
            return;
        }
    }
}

void MainWindow::onDeviceConnected(PdaProfile *profile)
{
    m_statusLabel->setText(tr("Connected: %1").arg(profile->name()));
    m_actConnect->setEnabled(false);
    m_actDisconnect->setEnabled(true);
    updateNcpdIndicator();
    updateOrganizerAvailability(profile);
    m_dashboardWidget->onDeviceConnected(profile);
    m_fileManagerWidget->onDeviceConnected();
    m_organizerWidget->onDeviceConnected();
    m_appManagerWidget->onDeviceConnected();
    m_shareWidget->onDeviceConnected(profile);
}

void MainWindow::onDeviceDisconnected()
{
    m_statusLabel->setText(tr("Not connected"));
    m_actConnect->setEnabled(true);
    m_actDisconnect->setEnabled(false);
    updateNcpdIndicator();
    updateOrganizerAvailability(m_dashboardWidget->selectedProfile());
    m_dashboardWidget->onDeviceDisconnected();
    m_fileManagerWidget->onDeviceDisconnected();
    m_organizerWidget->onDeviceDisconnected();
    m_appManagerWidget->onDeviceDisconnected();
    m_shareWidget->onDeviceDisconnected();
}

void MainWindow::onConnectRequested(PdaProfile *profile, const QString &port)
{
    if (m_connectionManager->isConnected()) return;

    // Guard against a foreign ncpd (usually the system plptools service) already
    // holding our TCP port: PsiConnect's own ncpd can't bind it, so we'd end up
    // talking to the stranger — which is bound to some other serial device and
    // never sees this Psion. Warn before we start rather than silently misbehave.
    const int ncpdPort = AppSettings::ncpdPort();
    if (ConnectionManager::isNcpdPortInUse(ncpdPort)) {
        QMessageBox box(this);
        box.setIcon(QMessageBox::Warning);
        box.setWindowTitle(tr("ncpd already running"));
        box.setText(tr("Another process is already listening on 127.0.0.1:%1 — "
                       "usually the system plptools <b>ncpd</b> service.").arg(ncpdPort));
        box.setInformativeText(tr(
            "PsiConnect can't start its own ncpd on that port, so it may connect to the "
            "wrong serial device — the usual cause of a Psion that never connects.\n\n"
            "Stop the system service:\n    sudo service plptools stop\n\n"
            "…or choose a different port in ncpd Settings."));
        QPushButton *settingsBtn = box.addButton(tr("Open ncpd Settings…"), QMessageBox::ActionRole);
        QPushButton *anywayBtn   = box.addButton(tr("Connect Anyway"), QMessageBox::AcceptRole);
        box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(settingsBtn);
        box.exec();

        if (box.clickedButton() == settingsBtn) {
            onOpenSettings();
            return;
        }
        if (box.clickedButton() != anywayBtn)
            return; // Cancel
        // else: user chose to connect anyway — fall through.
    }

    m_connectionManager->connectDevice(profile, port);
}

void MainWindow::onOpenSettings()
{
    SettingsDialog dlg(this);
    dlg.exec();
    // The port may have changed — reflect it in the indicator immediately.
    updateNcpdIndicator();
}

void MainWindow::onDisconnectRequested()
{
    m_connectionManager->disconnectDevice();
}

void MainWindow::onNewProfile()
{
    ProfileDialog dlg(nullptr, this);
    if (dlg.exec() == QDialog::Accepted) {
        PdaProfile *p = m_profileManager->createProfile(dlg.profileName());
        dlg.applyToProfile(p);
        m_profileManager->save();
        m_dashboardWidget->refreshProfiles();
    }
}

void MainWindow::onEditProfile(PdaProfile *profile)
{
    ProfileDialog dlg(profile, this);
    if (dlg.exec() == QDialog::Accepted) {
        dlg.applyToProfile(profile);
        m_profileManager->save();
        m_dashboardWidget->refreshProfiles();
    }
}

void MainWindow::onSidebarSelectionChanged(int row)
{
    m_stack->setCurrentIndex(row);
    // Load the App Manager's installed-apps list lazily, the first time its page
    // is opened — the device scan is slow, so keeping it off the connect path
    // stops connecting from hanging.
    constexpr int kAppManagerPage = 4;
    if (row == kAppManagerPage)
        m_appManagerWidget->refreshIfNeeded();
}

void MainWindow::onStatusMessage(const QString &msg)
{
    statusBar()->showMessage(msg, 3000);
}
