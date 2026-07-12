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
#include "psion.h"
#include "sisfile.h"
#include "sisfilerecord.h"
#include "sisinstaller.h"

#include <QCoreApplication>
#include <QFile>
#include <QInputDialog>
#include <QStringList>
#include <QTemporaryFile>

#include <functional>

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

// Adapts plptools' Psion install proxy onto our already-open RFSV connection,
// instead of letting it dial ncpd itself (a second session). Every device
// method delegates to our RFSV handle; connect()/disconnect() are no-ops so the
// installer never touches the underlying connection lifetime. copyToPsion routes
// its progress/abort callback through onProgress so the GUI can show progress
// and cancel a running install.
class AppInstallPsion : public Psion
{
public:
    explicit AppInstallPsion(RFSV *fs) : m_fs(fs) { s_active = this; }
    ~AppInstallPsion() override { if (s_active == this) s_active = nullptr; }

    // Return false from here to abort the running copy. Cumulative bytes copied
    // for the current file are passed in.
    std::function<bool(quint64)> onProgress;

    // Device path of the file currently being transferred (for the progress UI).
    QString currentTarget() const { return QString::fromLatin1(m_currentTarget); }

    bool connect() override { return m_fs != nullptr; }
    void disconnect() override {}   // we do not own the connection

    Enum<RFSV::errs> copyFromPsion(const char *const from, int fd, cpCallback_t) override
        { m_currentTarget = from; return m_fs->copyFromPsion(from, fd, &AppInstallPsion::progressThunk); }

    Enum<RFSV::errs> copyToPsion(const char *const from, const char *const to,
                                 void *, cpCallback_t) override
        { m_currentTarget = to; return m_fs->copyToPsion(from, to, this, &AppInstallPsion::progressThunk); }

    Enum<RFSV::errs> devinfo(const char drive, Drive &d) override
        { return m_fs->devinfo(drive, d); }
    Enum<RFSV::errs> devlist(uint32_t &devbits) override
        { return m_fs->devlist(devbits); }
    Enum<RFSV::errs> dir(const char *dir, PlpDir &files) override
        { return m_fs->dir(dir, files); }
    Enum<RFSV::errs> mkdir(const char *dir) override
        { return m_fs->mkdir(dir); }
    void remove(const char *name) override { m_fs->remove(name); }

    bool dirExists(const char *name) override
    {
        RFSVDirHandle h;
        const bool ok = (m_fs->opendir(RFSV::PSI_A_ARCHIVE, name, h) == RFSV::E_PSI_GEN_NONE);
        if (ok) m_fs->closedir(h);
        return ok;
    }

private:
    // copyToPsion passes `this` as the cookie; copyFromPsion(fd) passes null, so
    // fall back to the single active installer (only one install runs at a time).
    static int progressThunk(void *cookie, uint32_t bytes)
    {
        auto *self = cookie ? static_cast<AppInstallPsion *>(cookie) : s_active;
        if (self && self->onProgress)
            return self->onProgress(bytes) ? 1 : 0;   // 0 aborts the transfer
        return 1;
    }

    RFSV *m_fs;
    QByteArray m_currentTarget;
    static AppInstallPsion *s_active;
};

AppInstallPsion *AppInstallPsion::s_active = nullptr;

// Ask which writable drive to install to (ROM excluded). Returns the chosen
// drive letter, or 0 if the user cancels.
char chooseInstallDrive(QWidget *parent, RFSV *fs, char suggested)
{
    uint32_t bits = 0;
    QStringList labels;
    QList<char> letters;
    if (fs->devlist(bits) == RFSV::E_PSI_GEN_NONE) {
        for (int i = 0; i < 26; ++i) {
            if (!(bits & (1u << i))) continue;
            Drive info;
            if (fs->devinfo(static_cast<char>('A' + i), info) != RFSV::E_PSI_GEN_NONE) continue;
            if (info.getMediaType() == MediaType::kROM) continue;   // can't install to ROM
            const char letter = static_cast<char>('A' + i);
            labels  << QObject::tr("%1:  (%2 free)").arg(QChar::fromLatin1(letter),
                        humanSize(static_cast<qlonglong>(info.getSpace())));
            letters << letter;
        }
    }
    if (letters.isEmpty())  return 'C';              // no info; default internal disk
    if (letters.size() == 1) return letters.first();

    int def = letters.indexOf(suggested);
    if (def < 0) def = letters.indexOf('C');
    if (def < 0) def = 0;
    bool ok = false;
    const QString choice = QInputDialog::getItem(parent, QObject::tr("Install Location"),
        QObject::tr("Install to which drive?"), labels, def, false, &ok);
    if (!ok) return 0;
    const int idx = labels.indexOf(choice);
    return (idx >= 0) ? letters[idx] : 'C';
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
    if (m_scanning) return;   // a device operation is already running

    const QString filePath = QFileDialog::getOpenFileName(
        this, tr("Select Application Package"),
        {},
        tr("Psion Applications (*.sis *.app);;SIS packages (*.sis);;SIBO apps (*.app);;All files (*)"));
    if (filePath.isEmpty()) return;

    auto *profile = m_connectionManager->activeProfile();
    const bool isEpoc = !profile || (profile->platform() == PsionPlatform::EPOC);

    if (isEpoc) {
        installEpocSis(filePath);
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

void AppManagerWidget::installEpocSis(const QString &filePath)
{
    if (!m_connectionManager->isConnected() || m_scanning) return;
    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) { QMessageBox::warning(this, tr("Install"), tr("Not connected.")); return; }

    // Load the package into memory.
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, tr("Install"), tr("Could not open %1.").arg(filePath));
        return;
    }
    QByteArray data = file.readAll();
    file.close();
    if (data.isEmpty()) {
        QMessageBox::warning(this, tr("Install"), tr("The package file is empty."));
        return;
    }

    // Parse the SIS package in-process (no external sisinstall — the packaged tool
    // stack-smashes on every file). createCRCTable() fills a static table the
    // parser needs; calling it again is harmless.
    createCRCTable();
    uint8_t *buf = reinterpret_cast<uint8_t *>(data.data());
    SISFile sisFile;
    if (sisFile.fillFrom(buf, data.size()) != SIS_OK) {
        QMessageBox::warning(this, tr("Install"),
            tr("This is not a valid EPOC .sis package, or it is corrupted."));
        return;
    }
    const QString appName =
        QString::fromLatin1(reinterpret_cast<const char *>(sisFile.getName()));

    // Choose the target drive (ROM excluded); default to the package's suggestion.
    const char drive = chooseInstallDrive(this, fs,
                          static_cast<char>(sisFile.m_header.m_installationDrive));
    if (drive == 0) return;   // user canceled

    bool canceled = false;
    bool declined = false;
    SisRC rc = SIS_OK;
    {
        // Claim the connection for the install; the modal dialog also blocks the
        // user from reaching Disconnect and tearing the connection down mid-install.
        // RAII releases the busy flags at the end of this block, before we report
        // the result and refresh the list.
        m_scanning = true;
        m_connectionManager->setDeviceBusy(true);
        struct Scope {
            bool *flag; ConnectionManager *cm;
            ~Scope() { *flag = false; cm->setDeviceBusy(false); }
        } scope{&m_scanning, m_connectionManager};

        QProgressDialog dlg(tr("Checking existing installation…"), tr("Cancel"), 0, 0, this);
        dlg.setWindowTitle(tr("App Manager"));
        dlg.setWindowModality(Qt::ApplicationModal);
        dlg.setMinimumDuration(0);
        dlg.setValue(0);

        // Route the installer's copy progress/abort through the dialog so the UI
        // stays responsive during large copies and the user can cancel.
        AppInstallPsion psion(fs);
        QString phase = tr("Checking existing installation…");
        psion.onProgress = [&](quint64 bytes) -> bool {
            // Show the file (basename of the device path) currently being copied,
            // so the byte counter resetting per file isn't confusing.
            const QString file = psion.currentTarget().section(QLatin1Char('\\'), -1);
            dlg.setLabelText(file.isEmpty() ? phase
                : tr("%1\n\nCopying %2  (%3)")
                    .arg(phase, file, humanSize(static_cast<qlonglong>(bytes))));
            QCoreApplication::processEvents();
            if (dlg.wasCanceled()) { canceled = true; return false; }
            return true;
        };

        SISInstaller installer;
        installer.setPsion(&psion);
        installer.setDrive(drive);

        // Already-installed check by application UID (the identity EPOC uses),
        // not by name — same-UID packages conflict regardless of their names.
        SISFile *existing = installer.findInstalled(&sisFile);
        if (!canceled && existing) {
            const auto btn = QMessageBox::question(&dlg, tr("Already Installed"),
                tr("An application with the same ID is already installed "
                   "(installed version %1.%2; this package is version %3.%4).\n\n"
                   "Install anyway? The installed version will be replaced.")
                    .arg(existing->m_header.m_major).arg(existing->m_header.m_minor)
                    .arg(sisFile.m_header.m_major).arg(sisFile.m_header.m_minor),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (btn != QMessageBox::Yes) declined = true;
        }

        if (!canceled && !declined) {
            phase = tr("Installing %1…").arg(appName);
            dlg.setLabelText(phase);
            rc = installer.run(&sisFile, buf, data.size());
        }
        dlg.close();
    }   // busy flags released here

    if (declined) {
        m_statusLabel->setText(tr("Installation of %1 canceled.").arg(appName));
    } else if (canceled) {
        m_statusLabel->setText(tr("Installation of %1 canceled — it may be partially "
                                  "installed; remove it and try again if needed.").arg(appName));
    } else if (rc == SIS_OK) {
        m_statusLabel->setText(tr("Installed %1 to drive %2:.")
                               .arg(appName, QChar::fromLatin1(drive)));
        QMessageBox::information(this, tr("Installation Complete"),
            tr("%1 was installed to drive %2:.").arg(appName, QChar::fromLatin1(drive)));
        m_needsRefresh = true;
        onRefreshInstalled();   // flags cleared above, so this runs now
    } else if (rc == SIS_ABORTED) {
        m_statusLabel->setText(tr("Installation of %1 was aborted.").arg(appName));
    } else {
        m_statusLabel->clear();
        QMessageBox::warning(this, tr("Installation Failed"),
            tr("Could not install %1 (SIS error %2).").arg(appName).arg(static_cast<int>(rc)));
    }
}

void AppManagerWidget::onRemoveApp()
{
    auto *item = m_appTree->currentItem();
    if (!item || item->data(0, Qt::UserRole).toString().isEmpty()) return;   // drive group
    if (item->data(0, Qt::UserRole + 1).toBool()) return;   // ROM app — not removable
    if (!m_connectionManager->isConnected() || m_scanning) return;

    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    const QString appName = item->text(0);
    const QString path    = item->data(0, Qt::UserRole).toString();

    auto *profile = m_connectionManager->activeProfile();
    if (profile && profile->platform() == PsionPlatform::SIBO) {
        // SIBO: the item is the .app/.opa file itself — just delete it.
        if (QMessageBox::question(this, tr("Remove Application"),
                tr("Remove %1 from the device?").arg(appName),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        m_connectionManager->setDeviceBusy(true);
        const Enum<RFSV::errs> err = fs->remove(path.toLatin1().constData());
        m_connectionManager->setDeviceBusy(false);
        if (err == RFSV::E_PSI_GEN_NONE) {
            m_statusLabel->setText(tr("Removed %1.").arg(appName));
            QMessageBox::information(this, tr("Application Removed"),
                tr("%1 was removed from the device.").arg(appName));
            m_needsRefresh = true;
            onRefreshInstalled();
        } else {
            QMessageBox::warning(this, tr("Remove Failed"),
                tr("Could not remove %1 (error %2).")
                    .arg(appName, QString::fromStdString(err.toString())));
        }
        return;
    }

    uninstallEpocApp(fs, path, appName);
}

void AppManagerWidget::uninstallEpocApp(RFSV *fs, const QString &appFolder,
                                        const QString &appName)
{
    // Match residual paths that may be drive-substituted ('!' or a letter) by
    // comparing the drive-less remainder of the path.
    auto stripDrive = [](const QString &p) -> QString {
        return (p.size() >= 2 && p[1] == QLatin1Char(':')) ? p.mid(2) : p;
    };
    const QString folderKey = stripDrive(appFolder);   // e.g. \System\Apps\Foo\

    // fillFrom() validates a header CRC against this static table; without it
    // every parse fails ("bad crc"). installEpocSis() sets it up too — but a
    // fresh session (install, restart, uninstall) would not have run that yet.
    createCRCTable();

    bool canceled = false, declined = false, removed = false;
    QString matchedResidual;      // device path of the residual .sis that owns this app
    QByteArray matchedBytes;      // its bytes (kept alive for the uninstall)
    {
        m_scanning = true;
        m_connectionManager->setDeviceBusy(true);
        struct Scope {
            bool *flag; ConnectionManager *cm;
            ~Scope() { *flag = false; cm->setDeviceBusy(false); }
        } scope{&m_scanning, m_connectionManager};

        QProgressDialog dlg(tr("Removing %1…").arg(appName), tr("Cancel"), 0, 0, this);
        dlg.setWindowTitle(tr("App Manager"));
        dlg.setWindowModality(Qt::ApplicationModal);
        dlg.setMinimumDuration(0);
        dlg.setValue(0);

        // Find the installed package that put files under this app's folder, by
        // scanning the residual .sis files in C:\System\Install\.
        const QString installDir = QStringLiteral("C:\\System\\Install\\");
        PlpDir residuals;
        // List with a trailing "*" — the form the App Manager scan already uses
        // successfully; a bare "…\Install\" path lists nothing on EPOC.
        const QByteArray dirPattern = (installDir + QLatin1Char('*')).toLatin1();
        if (fs->dir(dirPattern.constData(), residuals) == RFSV::E_PSI_GEN_NONE) {
            for (auto &e : residuals) {
                if (dlg.wasCanceled()) { canceled = true; break; }
                if (!m_connectionManager->isConnected()) break;
                const QString name = QString::fromLatin1(e.getName());
                if (!name.endsWith(QLatin1String(".sis"), Qt::CaseInsensitive)) continue;
                dlg.setLabelText(tr("Removing %1…\n\nChecking %2").arg(appName, name));
                QCoreApplication::processEvents();

                const QString devicePath = installDir + name;
                QTemporaryFile tmp;
                if (!tmp.open()) continue;
                const QString local = tmp.fileName();
                tmp.close();
                if (fs->copyFromPsion(devicePath.toLatin1().constData(),
                                      local.toLatin1().constData(), nullptr, nullptr)
                        != RFSV::E_PSI_GEN_NONE)
                    continue;
                QFile lf(local);
                if (!lf.open(QIODevice::ReadOnly)) continue;
                const QByteArray bytes = lf.readAll();
                lf.close();
                if (bytes.isEmpty()) continue;

                SISFile pkg;
                if (pkg.fillFrom(reinterpret_cast<uint8_t *>(const_cast<char *>(bytes.constData())),
                                 bytes.size()) != SIS_OK)
                    continue;
                bool hit = false;
                for (int i = 0; i < pkg.m_header.m_nfiles && !hit; ++i) {
                    uint8_t *dp = pkg.m_fileRecords[i].getDestPtr();
                    if (!dp) continue;
                    const QString dest = QString::fromLatin1(
                        reinterpret_cast<const char *>(dp), pkg.m_fileRecords[i].m_destLength);
                    if (stripDrive(dest).startsWith(folderKey, Qt::CaseInsensitive))
                        hit = true;
                }
                if (hit) { matchedResidual = devicePath; matchedBytes = bytes; break; }
            }
        }

        if (!canceled && !matchedResidual.isEmpty()) {
            SISFile pkg;
            pkg.fillFrom(reinterpret_cast<uint8_t *>(matchedBytes.data()), matchedBytes.size());
            const auto btn = QMessageBox::question(&dlg, tr("Remove Application"),
                tr("Remove %1?\n\nThis deletes the %2 file(s) it installed and its "
                   "uninstall record. Files you created are not affected.")
                    .arg(appName).arg(pkg.m_header.m_installationFiles),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (btn == QMessageBox::Yes) {
                dlg.setLabelText(tr("Removing %1…").arg(appName));
                QCoreApplication::processEvents();
                AppInstallPsion psion(fs);
                SISInstaller inst;
                inst.setPsion(&psion);
                inst.uninstall(&pkg);                              // delete installed files
                fs->remove(matchedResidual.toLatin1().constData()); // delete the residual .sis
                removed = true;
            } else {
                declined = true;
            }
        }
        dlg.close();
    }   // busy flags released here

    if (canceled) {
        m_statusLabel->setText(tr("Removal of %1 canceled.").arg(appName));
    } else if (declined) {
        m_statusLabel->setText(tr("Removal of %1 canceled.").arg(appName));
    } else if (removed) {
        m_statusLabel->setText(tr("Removed %1.").arg(appName));
        QMessageBox::information(this, tr("Application Removed"),
            tr("%1 was removed from the device.").arg(appName));
        m_needsRefresh = true;
        onRefreshInstalled();
    } else {
        QMessageBox::information(this, tr("Remove Application"),
            tr("%1 has no .sis uninstall record on the device — it may have been "
               "copied there manually rather than installed from a package.\n\n"
               "You can delete its files in the File Manager.").arg(appName));
    }
}
