#include "AppManagerWidget.h"
#include "core/ConnectionManager.h"
#include "core/PlpConnection.h"
#include "core/PdaProfile.h"
#include "core/AppSettings.h"

#include "rpcs.h"
#include "rfsv.h"
#include "plpdirent.h"
#include "drive.h"
#include "Enum.h"
#include "psiprocess.h"

#include <QFileInfo>

#include <QBrush>
#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFont>
#include <QPalette>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QProgressDialog>
#include <QTimer>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QVector>

namespace {

// Tree item whose Size column sorts by real byte count, not display text.
class AppTreeItem : public QTreeWidgetItem
{
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    enum { SortKeyRole = Qt::UserRole + 10 };

    bool operator<(const QTreeWidgetItem &other) const override
    {
        const QTreeWidget *tw = treeWidget();
        const int col = tw ? tw->sortColumn() : 0;
        if (col == 1)
            return data(1, SortKeyRole).toLongLong() < other.data(1, SortKeyRole).toLongLong();
        return text(col).compare(other.text(col), Qt::CaseInsensitive) < 0;
    }
};

QString humanSize(qlonglong bytes)
{
    return QLocale::system().formattedDataSize(bytes);
}

// Read an EPOC app folder once: sum the sizes of the files directly in it, and
// report whether it actually holds an application (a *.app or *.aif file). A
// single dir call keeps the scan bounded (≈ one round-trip per app). Folders
// under \System\Apps\ without an application file are settings/data folders that
// ROM apps write to C: (e.g. C:\System\Apps\Agenda\Agenda.ini) — not real apps.
qlonglong appFolderSize(RFSV *fs, const QString &dirPath, bool *hasApp)
{
    if (hasApp) *hasApp = false;
    PlpDir entries;
    const QString pattern = dirPath + QLatin1String("*");
    if (fs->dir(pattern.toLatin1().constData(), entries) != RFSV::E_PSI_GEN_NONE)
        return 0;
    qlonglong total = 0;
    for (auto &e : entries) {
        if (e.isDirectory()) continue;
        const QString name = QString::fromLatin1(e.getName());
        if (hasApp && (name.endsWith(QLatin1String(".app"), Qt::CaseInsensitive) ||
                       name.endsWith(QLatin1String(".aif"), Qt::CaseInsensitive)))
            *hasApp = true;
        total += static_cast<qlonglong>(e.getSize());
    }
    return total;
}

}  // namespace

AppManagerWidget::AppManagerWidget(ConnectionManager *cm, QWidget *parent)
    : QWidget(parent)
    , m_connectionManager(cm)
{
    setupUi();
    onDeviceDisconnected();
}

void AppManagerWidget::setupUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);

    auto *toolbar = new QHBoxLayout;
    m_refreshBtn = new QPushButton(tr("Refresh"), this);
    m_installBtn = new QPushButton(tr("Install .sis / .app…"), this);
    m_removeBtn  = new QPushButton(tr("Remove"), this);
    toolbar->addWidget(m_refreshBtn);
    toolbar->addWidget(m_installBtn);
    toolbar->addWidget(m_removeBtn);
    toolbar->addStretch();
    toolbar->addWidget(new QLabel(tr("Sort by:"), this));
    m_sortCombo = new QComboBox(this);
    m_sortCombo->addItem(tr("Name"));
    m_sortCombo->addItem(tr("Size"));
    toolbar->addWidget(m_sortCombo);
    m_showRomCheck = new QCheckBox(tr("Show ROM apps"), this);
    m_showRomCheck->setToolTip(tr("Also list built-in (read-only) applications in ROM, "
                                  "which cannot be removed."));
    toolbar->addWidget(m_showRomCheck);

    // Installed apps as a tree grouped by the drive they live on, like the File
    // Manager's per-drive listing.
    m_appTree = new QTreeWidget(this);
    m_appTree->setHeaderLabels({ tr("Application"), tr("Size") });
    m_appTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_appTree->header()->setStretchLastSection(false);
    m_appTree->setRootIsDecorated(true);

    m_statusLabel = new QLabel(this);
    m_progress    = new QProgressBar(this);
    m_progress->setVisible(false);
    m_progress->setRange(0, 100);

    root->addLayout(toolbar);
    root->addWidget(new QLabel(tr("<b>Installed Applications</b>"), this));
    root->addWidget(m_appTree, 1);
    root->addWidget(m_statusLabel);
    root->addWidget(m_progress);

    connect(m_refreshBtn, &QPushButton::clicked, this, &AppManagerWidget::onRefreshInstalled);
    connect(m_installBtn, &QPushButton::clicked, this, &AppManagerWidget::onInstallFromFile);
    connect(m_removeBtn,  &QPushButton::clicked, this, &AppManagerWidget::onRemoveApp);
    connect(m_sortCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyAppSort(); });
    connect(m_showRomCheck, &QCheckBox::toggled, this, [this](bool) { rebuildAppTree(); });
    connect(m_appTree, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *item) {
        // Enable Remove only for a leaf app row (carries a path in UserRole) that
        // is not a read-only ROM app (flagged in UserRole+1).
        const bool isApp = item && !item->data(0, Qt::UserRole).toString().isEmpty();
        const bool isRom = item && item->data(0, Qt::UserRole + 1).toBool();
        m_removeBtn->setEnabled(isApp && !isRom);
    });
}

void AppManagerWidget::onDeviceConnected()
{
    m_refreshBtn->setEnabled(true);
    m_installBtn->setEnabled(true);
    // Do NOT scan the device here: listing apps (and sizing each one) is slow
    // serial I/O and would block the connect sequence — the UI froze and the OS
    // reported the app unresponsive. Load lazily the first time the App Manager
    // page is shown (see refreshIfNeeded), so connecting stays fast.
    m_needsRefresh = true;
    m_apps.clear();
    m_appTree->clear();
    m_statusLabel->setText(tr("Connected — open this page to list installed apps."));
    // If this page happens to be the visible one at connect, load it just after
    // the connect handler returns (still off the connect path).
    if (isVisible())
        QTimer::singleShot(0, this, &AppManagerWidget::refreshIfNeeded);
}

void AppManagerWidget::refreshIfNeeded()
{
    if (m_needsRefresh && m_connectionManager->isConnected())
        onRefreshInstalled();
}

void AppManagerWidget::onDeviceDisconnected()
{
    m_needsRefresh = false;
    m_apps.clear();
    m_appTree->clear();
    m_refreshBtn->setEnabled(false);
    m_installBtn->setEnabled(false);
    m_removeBtn->setEnabled(false);
    m_statusLabel->setText(tr("Not connected."));
}

void AppManagerWidget::onRefreshInstalled()
{
    if (!m_connectionManager->isConnected()) return;
    if (m_scanning) return;   // ignore re-entrant refreshes while one is running

    // The plptools connection is not reentrant; if a foreground device op (or the
    // dashboard's info poll) is using it, defer rather than scan concurrently.
    if (m_connectionManager->isDeviceBusy()) {
        QTimer::singleShot(600, this, &AppManagerWidget::onRefreshInstalled);
        return;
    }

    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) {
        m_statusLabel->setText(tr("No connection"));
        return;
    }

    auto *profile = m_connectionManager->activeProfile();
    const bool isSibo = profile && profile->platform() == PsionPlatform::SIBO;

    // Claim the connection and block re-entry for the whole scan; RAII clears the
    // flags on every exit path. The sizing pass pumps the event loop through the
    // progress dialog so Cancel stays live — and the dialog is modal, so the user
    // can't reach Disconnect and tear the connection down under us mid-scan.
    m_scanning = true;
    m_needsRefresh = false;
    m_connectionManager->setDeviceBusy(true);
    struct ScanScope {
        bool *flag; ConnectionManager *cm;
        ~ScanScope() { *flag = false; cm->setDeviceBusy(false); }
    } scanScope{&m_scanning, m_connectionManager};

    m_appTree->clear();
    m_removeBtn->setEnabled(false);
    m_statusLabel->setText(tr("Scanning installed applications…"));
    m_statusLabel->repaint();

    // Installed applications are files on the device — NOT running processes (the
    // old code used RPCS queryPrograms, which lists open programs). On EPOC each
    // installed app is a folder under <drive>:\System\Apps\; on SIBO the app
    // files live in \APP\. Apps on a ROM drive are built-in and read-only.
    uint32_t driveBits = 0;
    if (fs->devlist(driveBits) != RFSV::E_PSI_GEN_NONE) {
        m_statusLabel->setText(tr("Failed to list drives"));
        return;
    }

    auto listDir = [fs](const QString &dirPath, PlpDir &out) -> bool {
        const QString pattern = dirPath + QLatin1String("*");
        return fs->dir(pattern.toStdString().c_str(), out) == RFSV::E_PSI_GEN_NONE;
    };

    // Pass 1 — enumerate apps (one dir per drive; cheap). SIBO app files already
    // carry their size; EPOC apps are folders whose size is measured in pass 2.
    // ROM drives hold built-in read-only apps: list them (flagged isRom) so they
    // can optionally be shown, but they are never sized (their space isn't
    // reclaimable) and never removable.
    m_apps.clear();
    for (int i = 0; i < 26; ++i) {
        if (!(driveBits & (1u << i))) continue;
        const QString letter = QString(QChar('A' + i));

        Drive info;
        if (fs->devinfo(letter.at(0).toLatin1(), info) != RFSV::E_PSI_GEN_NONE) continue;
        const bool isRom = (info.getMediaType() == MediaType::kROM);

        PlpDir entries;
        if (isSibo) {
            const QString appDir = letter + QStringLiteral(":\\APP\\");
            if (!listDir(appDir, entries)) continue;
            for (auto &e : entries) {
                if (e.isDirectory()) continue;
                const QString name = QString::fromStdString(e.getName());
                if (!name.endsWith(QLatin1String(".app"), Qt::CaseInsensitive) &&
                    !name.endsWith(QLatin1String(".opa"), Qt::CaseInsensitive)) continue;
                // The extension already identifies a real app.
                m_apps.push_back({ letter, name, appDir + name,
                                   static_cast<qlonglong>(e.getSize()), isRom, true });
            }
        } else {
            const QString appsDir = letter + QStringLiteral(":\\System\\Apps\\");
            if (!listDir(appsDir, entries)) continue;
            for (auto &e : entries) {
                if (!e.isDirectory()) continue;
                const QString name = QString::fromStdString(e.getName());
                if (name == QLatin1String(".") || name == QLatin1String("..")) continue;
                // Whether this folder is really an app is confirmed in pass 2 (it
                // must hold an .app/.aif). ROM folders are all real; default true
                // so a canceled scan keeps as-yet-unverified folders.
                m_apps.push_back({ letter, name, appsDir + name + QLatin1Char('\\'),
                                   static_cast<qlonglong>(-1), isRom, true });
            }
        }
    }

    // Pass 2 — read each removable EPOC app folder (one dir per app; the slow
    // part): confirm it holds an application and measure its size. A modal,
    // cancellable progress dialog keeps the UI responsive and lets a big device
    // be aborted; bail if the device drops out while we pump events. ROM apps
    // are skipped here (real by construction, and not sized).
    int toSize = 0;
    for (const auto &a : m_apps) if (a.size < 0 && !a.isRom) ++toSize;
    bool canceled = false;
    if (toSize > 0) {
        QProgressDialog dlg(tr("Scanning installed applications…"),
                            tr("Cancel"), 0, toSize, this);
        dlg.setWindowTitle(tr("App Manager"));
        dlg.setWindowModality(Qt::ApplicationModal);
        dlg.setMinimumDuration(300);   // don't flash for a quick scan
        int done = 0;
        for (auto &a : m_apps) {
            if (a.size >= 0 || a.isRom) continue;
            if (dlg.wasCanceled()) { canceled = true; break; }
            if (!m_connectionManager->isConnected()) break;   // device dropped out
            bool hasApp = false;
            a.size = appFolderSize(fs, a.path, &hasApp);
            a.isApp = hasApp;   // folders without an .app/.aif are not real apps
            dlg.setValue(++done);   // modal setValue pumps the event loop
        }
        dlg.setValue(toSize);
    }

    // Drop the settings/data folders that masquerade as apps (see appFolderSize).
    QVector<ScannedApp> realApps;
    realApps.reserve(m_apps.size());
    for (const auto &a : m_apps) if (a.isApp) realApps.push_back(a);
    m_apps = realApps;

    if (!m_connectionManager->isConnected()) {
        m_apps.clear();
        m_appTree->clear();
        m_statusLabel->setText(tr("Disconnected during scan."));
        return;
    }

    rebuildAppTree();
    if (canceled)
        m_statusLabel->setText(m_statusLabel->text()
            + tr("  (sizing canceled — some sizes unknown)"));
}

void AppManagerWidget::rebuildAppTree()
{
    // Rebuild the tree from the cached scan (no device I/O), honouring the
    // "Show ROM apps" filter. Grouped by drive, like the File Manager.
    const bool showRom = m_showRomCheck->isChecked();
    const QBrush muted  = m_appTree->palette().brush(QPalette::Disabled, QPalette::Text);

    m_appTree->clear();
    m_removeBtn->setEnabled(false);   // clearing drops the selection

    QHash<QString, QTreeWidgetItem *> driveItems;
    int shown = 0, romHidden = 0;
    for (const auto &a : m_apps) {
        if (a.isRom && !showRom) { ++romHidden; continue; }

        QTreeWidgetItem *drive = driveItems.value(a.drive, nullptr);
        if (!drive) {
            drive = new QTreeWidgetItem(m_appTree);
            drive->setText(0, tr("Drive %1:").arg(a.drive));
            drive->setFlags(Qt::ItemIsEnabled);   // group header, not selectable
            QFont f = drive->font(0);
            f.setBold(true);
            drive->setFont(0, f);
            driveItems.insert(a.drive, drive);
        }

        auto *item = new AppTreeItem(drive);
        item->setText(0, a.name);
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        if (a.size >= 0) {
            item->setText(1, humanSize(a.size));
            item->setData(1, AppTreeItem::SortKeyRole, a.size);
        } else {
            item->setText(1, a.isRom ? tr("ROM") : QStringLiteral("—"));
            item->setData(1, AppTreeItem::SortKeyRole, static_cast<qlonglong>(-1));
        }
        item->setData(0, Qt::UserRole, a.path);
        item->setData(0, Qt::UserRole + 1, a.isRom);   // Remove-enable checks this
        if (a.isRom) {
            item->setForeground(0, muted);
            item->setForeground(1, muted);
            item->setToolTip(0, tr("Built-in ROM application — cannot be removed."));
        }
        ++shown;
    }

    m_appTree->expandAll();
    applyAppSort();

    if (m_apps.isEmpty())
        m_statusLabel->setText(tr("No installed applications found."));
    else if (romHidden > 0)
        m_statusLabel->setText(tr("%1 application(s) — %2 ROM app(s) hidden")
                               .arg(shown).arg(romHidden));
    else
        m_statusLabel->setText(tr("%1 application(s)").arg(shown));
}

void AppManagerWidget::applyAppSort()
{
    // Name → A→Z; Size → largest first (more useful for reclaiming space).
    if (m_sortCombo->currentIndex() == 1)
        m_appTree->sortItems(1, Qt::DescendingOrder);
    else
        m_appTree->sortItems(0, Qt::AscendingOrder);
}

void AppManagerWidget::onInstallFromFile()
{
    if (m_installer) return;   // an install is already running

    const QString filePath = QFileDialog::getOpenFileName(
        this, tr("Select Application Package"),
        {},
        tr("Psion Applications (*.sis *.app);;SIS packages (*.sis);;SIBO apps (*.app);;All files (*)"));
    if (filePath.isEmpty()) return;

    auto *profile = m_connectionManager->activeProfile();
    const bool isEpoc = !profile || (profile->platform() == PsionPlatform::EPOC);

    if (isEpoc) {
        // sisinstall connects to ncpd on the default plptools port and can't be
        // told another, so it only works when our ncpd is on the default port.
        if (AppSettings::ncpdPort() != PlpConnection::DEFAULT_PORT) {
            QMessageBox::warning(this, tr("Installation"),
                tr("Installing .sis packages uses the external <b>sisinstall</b> tool, "
                   "which only connects to the default ncpd port %1. Your ncpd port is "
                   "set to %2.\n\nSet the port back to %1 in Connection → ncpd Settings "
                   "to install .sis packages.")
                   .arg(PlpConnection::DEFAULT_PORT).arg(AppSettings::ncpdPort()));
            return;
        }

        // Run sisinstall ASYNCHRONOUSLY. A synchronous waitForFinished() blocked
        // the event loop for up to 2 minutes — freezing the whole app and leaving
        // the file dialog hanging — and a crash in sisinstall was indistinguishable
        // from a hang. Drive it via signals instead so the UI stays responsive.
        m_installTimedOut = false;
        m_installer = new QProcess(this);
        m_installer->setProcessChannelMode(QProcess::MergedChannels);   // errors go to stdout

        connect(m_installer, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, [this](int exitCode, QProcess::ExitStatus status) {
            const QString output = QString::fromLocal8Bit(m_installer->readAll()).trimmed();
            if (m_installTimedOut) {
                finishInstall(false, tr("sisinstall did not finish in time and was terminated."));
            } else if (status == QProcess::CrashExit) {
                finishInstall(false, tr("sisinstall crashed while processing this package — the "
                    "file may be incompatible or trigger a bug in the installer. PsiConnect is "
                    "unaffected.%1").arg(output.isEmpty() ? QString()
                                                          : QStringLiteral("\n\n") + output));
            } else {
                // sisinstall returns 0 even on failure and prints errors to stdout,
                // so also treat known failure phrases as failures.
                static const QStringList kFail = {
                    QStringLiteral("Could not"), QStringLiteral("Couldn't"),
                    QStringLiteral("No such file"), QStringLiteral("bad uid"),
                    QStringLiteral("Error ") };
                bool failed = exitCode != 0;
                for (const QString &m : kFail)
                    if (output.contains(m, Qt::CaseInsensitive)) { failed = true; break; }
                if (!failed)
                    finishInstall(true, tr("Installation successful."));
                else
                    finishInstall(false, tr("sisinstall could not install the package.\n\n%1")
                                         .arg(output.isEmpty() ? tr("(no output)") : output));
            }
        });
        connect(m_installer, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
            if (e == QProcess::FailedToStart)   // finished() does not fire in this case
                finishInstall(false, tr("Could not launch 'sisinstall' — is plptools installed and on PATH?"));
        });

        // Watchdog: kill a hung install after 2 minutes (without blocking the UI).
        QProcess *proc = m_installer;
        QTimer::singleShot(120000, this, [this, proc]() {
            if (m_installer == proc && proc->state() == QProcess::Running) {
                m_installTimedOut = true;
                proc->kill();
            }
        });

        m_progress->setRange(0, 0);   // indeterminate (busy) while it runs
        m_progress->setVisible(true);
        m_installBtn->setEnabled(false);
        m_statusLabel->setText(tr("Installing %1…").arg(QFileInfo(filePath).fileName()));
        m_installer->start(QStringLiteral("sisinstall"), { filePath });
    } else {
        // SIBO: copy the .app file to the device via RFSV (small; runs inline).
        m_progress->setVisible(true);
        m_progress->setValue(10);
        m_statusLabel->setText(tr("Installing %1…").arg(QFileInfo(filePath).fileName()));
        RFSV *fs = m_connectionManager->connection()->rfsvHandle();
        if (!fs) { m_progress->setVisible(false); return; }
        const QFileInfo fi(filePath);
        const std::string dest = std::string("M:\\APP\\") + fi.fileName().toStdString();
        const Enum<RFSV::errs> err = fs->copyToPsion(
            filePath.toStdString().c_str(), dest.c_str(), nullptr, nullptr);
        m_progress->setVisible(false);
        if (err == RFSV::E_PSI_GEN_NONE) {
            m_statusLabel->setText(tr("Copied %1 to %2")
                .arg(fi.fileName(), QString::fromStdString(dest)));
            onRefreshInstalled();
        } else {
            QMessageBox::warning(this, tr("Installation Failed"),
                tr("Copy failed (error %1)").arg(
                    QString::fromStdString(err.toString())));
            m_statusLabel->clear();
        }
    }
}

void AppManagerWidget::finishInstall(bool ok, const QString &message)
{
    m_progress->setVisible(false);
    m_progress->setRange(0, 100);   // restore determinate range
    m_installBtn->setEnabled(true);
    if (m_installer) {
        m_installer->deleteLater();
        m_installer = nullptr;
    }
    m_installTimedOut = false;

    if (ok) {
        m_statusLabel->setText(message);
        onRefreshInstalled();
    } else {
        m_statusLabel->clear();
        QMessageBox::warning(this, tr("Installation Failed"), message);
    }
}

void AppManagerWidget::onRemoveApp()
{
    auto *item = m_appTree->currentItem();
    if (!item || item->data(0, Qt::UserRole).toString().isEmpty()) return;   // drive group
    if (item->data(0, Qt::UserRole + 1).toBool()) return;   // ROM app — not removable
    QMessageBox::information(this, tr("Remove Application"),
        tr("Removing '%1' requires manually deleting the application files "
           "from the Psion using the File Manager.\n\n"
           "EPOC SIS uninstall support is planned for a future release.")
        .arg(item->text(0)));
}
