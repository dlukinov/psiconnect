#include "FileManagerWidget.h"
#include "ViewUtils.h"
#include "core/ConnectionManager.h"
#include "core/PlpConnection.h"
#include "core/PdaProfile.h"
#include "organizer/PsionText.h"
#include "FileTransferDialog.h"
#include "GetTransferDialog.h"
#include "MultiSelectFileDialog.h"
#include "SsdReclaimDialog.h"
#include "core/BackupManager.h"

#include "rfsv.h"
#include "plpdirent.h"
#include "drive.h"
#include "Enum.h"

#include <QComboBox>
#include <QTextCodec>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QTreeWidget>
#include <QAbstractItemView>
#include <QVBoxLayout>
#include <QStandardPaths>
#include <QDir>
#include <QDateTime>

#include <algorithm>

namespace {

// Compact, fixed-position flags à la Linux "rwx": one column per attribute,
// a letter when set and '-' when not, so they line up down the column.
//   d = directory   r = read-only   h = hidden   s = system   a = archive
QString formatAttributes(uint32_t attr)
{
    auto f = [attr](uint32_t bit, char c) -> QChar {
        return (attr & bit) ? QLatin1Char(c) : QLatin1Char('-');
    };
    QString s;
    s += f(RFSV::PSI_A_DIR,     'd');
    s += f(RFSV::PSI_A_RDONLY,  'r');
    s += f(RFSV::PSI_A_HIDDEN,  'h');
    s += f(RFSV::PSI_A_SYSTEM,  's');
    s += f(RFSV::PSI_A_ARCHIVE, 'a');
    return s;
}

QDateTime modifiedTime(PlpDirent &entry)
{
    const time_t t = entry.getPsiTime().getTime();
    if (t <= 0) return QDateTime();
    return QDateTime::fromSecsSinceEpoch(static_cast<qint64>(t));
}

// Tree item that sorts columns by their real value, not their display text:
// Size numerically (so "9" < "10") and Modified by timestamp. Name/Attributes
// fall back to a case-insensitive text compare. The typed value for the Size
// and Modified columns is stashed under SortKeyRole.
class FileTreeItem : public QTreeWidgetItem
{
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    enum { SortKeyRole = Qt::UserRole + 10 };

    bool operator<(const QTreeWidgetItem &other) const override
    {
        const QTreeWidget *tw = treeWidget();
        const int col = tw ? tw->sortColumn() : 0;
        if (col == 1)   // Size
            return data(1, SortKeyRole).toLongLong() < other.data(1, SortKeyRole).toLongLong();
        if (col == 2)   // Modified
            return data(2, SortKeyRole).toDateTime() < other.data(2, SortKeyRole).toDateTime();
        return text(col).compare(other.text(col), Qt::CaseInsensitive) < 0;
    }
};

}

FileManagerWidget::FileManagerWidget(ConnectionManager *cm, QWidget *parent)
    : QWidget(parent)
    , m_connectionManager(cm)
{
    setupUi();
    onDeviceDisconnected();
}

void FileManagerWidget::setupUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);

    auto *toolbar = new QHBoxLayout;
    m_refreshBtn = new QPushButton(tr("Refresh"), this);
    m_getBtn     = new QPushButton(tr("Download"), this);
    m_putBtn     = new QPushButton(tr("Upload"), this);
    m_deleteBtn  = new QPushButton(tr("Delete"), this);
    m_reclaimBtn = new QPushButton(tr("Reclaim SSD Space…"), this);
    m_reclaimBtn->setToolTip(tr("See how much space deleted files still take up on a Flash SSD, "
                                "and recover it (SIBO devices)."));

    toolbar->addWidget(m_refreshBtn);
    toolbar->addWidget(m_getBtn);
    toolbar->addWidget(m_putBtn);
    toolbar->addWidget(m_deleteBtn);
    toolbar->addWidget(m_reclaimBtn);
    toolbar->addStretch();

    // Filename code page: device filenames are single-byte on SIBO (and 8-bit on
    // some EPOC locales), so non-ASCII names need the right code page to decode.
    toolbar->addWidget(new QLabel(tr("Filename encoding:"), this));
    m_codePageCombo = new QComboBox(this);
    for (const auto &cp : PsionText::availableCodePages())
        m_codePageCombo->addItem(cp.first, QString::fromLatin1(cp.second));
    m_codePageCombo->setToolTip(tr("How to decode non-ASCII filenames from the device "
                                   "(saved per profile)."));
    toolbar->addWidget(m_codePageCombo);

    m_tree = new QTreeWidget(this);
    m_tree->setHeaderLabels({ tr("Name"), tr("Size"), tr("Modified"), tr("Attributes") });
    makeHeaderResizable(m_tree->header(), { 320, 90, 150, 110 });
    m_tree->setRootIsDecorated(true);
    m_tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    // Click a column header to sort; each expanded level sorts independently.
    m_tree->setSortingEnabled(true);
    m_tree->sortByColumn(0, Qt::AscendingOrder);

    m_statusLabel = new QLabel(this);
    m_progressBar = new QProgressBar(this);
    m_progressBar->setVisible(false);
    m_progressBar->setRange(0, 100);

    root->addLayout(toolbar);
    root->addWidget(m_tree, 1);
    root->addWidget(m_statusLabel);
    root->addWidget(m_progressBar);

    connect(m_refreshBtn, &QPushButton::clicked, this, &FileManagerWidget::refreshDrives);
    connect(m_tree, &QTreeWidget::itemExpanded, this, &FileManagerWidget::onItemExpanded);
    connect(m_tree, &QTreeWidget::currentItemChanged,
            this, [this](QTreeWidgetItem *item) {
        // Enable Get for files or directories, Delete uses multi-selection logic.
        const bool hasRemotePath = item
            && !item->data(0, Qt::UserRole + 1).toString().isEmpty()
            && item->data(0, Qt::UserRole).toString().isEmpty();
        m_getBtn->setEnabled(hasRemotePath && m_connectionManager->isConnected());
    });
    connect(m_tree, &QTreeWidget::itemSelectionChanged, this, [this]() {
        if (!m_connectionManager->isConnected()) {
            m_deleteBtn->setEnabled(false);
            return;
        }
        const auto selected = m_tree->selectedItems();
        bool hasDeletable = false;
        for (const auto *it : selected) {
            if (!it->data(0, Qt::UserRole + 1).toString().isEmpty()) {
                hasDeletable = true;
                break;
            }
        }
        m_deleteBtn->setEnabled(hasDeletable);
    });
    connect(m_getBtn,    &QPushButton::clicked, this, &FileManagerWidget::onGetFile);
    connect(m_putBtn,    &QPushButton::clicked, this, &FileManagerWidget::onPutFile);
    connect(m_deleteBtn, &QPushButton::clicked, this, &FileManagerWidget::onDeleteFile);
    connect(m_reclaimBtn, &QPushButton::clicked, this, &FileManagerWidget::onReclaimSsd);
    connect(m_codePageCombo, QOverload<int>::of(&QComboBox::activated),
            this, &FileManagerWidget::onCodePageChanged);
}

void FileManagerWidget::onCodePageChanged(int index)
{
    m_codePage = m_codePageCombo->itemData(index).toString().toLatin1();
    // Persist on the active device profile (saved via its modified() signal).
    if (auto *profile = m_connectionManager->activeProfile())
        profile->setFilenameCodePage(QString::fromLatin1(m_codePage));
    refreshDrives();   // re-list with the new decoding
}

void FileManagerWidget::syncCodePageFromProfile()
{
    QString cp;
    if (auto *profile = m_connectionManager->activeProfile())
        cp = profile->filenameCodePage();
    m_codePage = cp.toLatin1();
    const QByteArray effective = m_codePage.isEmpty() ? QByteArrayLiteral("ISO-8859-1") : m_codePage;
    const int idx = m_codePageCombo->findData(QString::fromLatin1(effective));
    m_codePageCombo->setCurrentIndex(idx >= 0 ? idx : 0);
}

QString FileManagerWidget::decodeDeviceName(const char *raw) const
{
    if (!raw) return QString();
    // SIBO and EPOC filenames come over the link as 8-bit code-page bytes (never
    // UTF-8), so default to Latin-1 (shows Western text correctly and is byte-
    // preserving); the user selects the real page (e.g. Windows-1251) if needed.
    const QByteArray cp = m_codePage.isEmpty() ? QByteArrayLiteral("ISO-8859-1") : m_codePage;
    if (QTextCodec *codec = QTextCodec::codecForName(cp))
        return codec->toUnicode(QByteArray(raw));
    return QString::fromLatin1(raw);
}

void FileManagerWidget::onDeviceConnected()
{
    m_refreshBtn->setEnabled(true);
    m_putBtn->setEnabled(true);
    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    m_reclaimBtn->setEnabled(fs && fs->getProtocolVersion() == 3);   // SIBO only
    m_codePageCombo->setEnabled(true);
    syncCodePageFromProfile();
    refreshDrives();
}

void FileManagerWidget::onDeviceDisconnected()
{
    m_tree->clear();
    m_refreshBtn->setEnabled(false);
    m_getBtn->setEnabled(false);
    m_putBtn->setEnabled(false);
    m_deleteBtn->setEnabled(false);
    m_reclaimBtn->setEnabled(false);
    m_statusLabel->setText(tr("Not connected."));
}

void FileManagerWidget::refreshDrives()
{
    m_tree->clear();
    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) {
        m_statusLabel->setText(tr("No connection"));
        return;
    }

    // Query drive list using plptools RFSV API
    Drive drive;
    uint32_t drivesBitset = 0;
    if (fs->devlist(drivesBitset) != RFSV::E_PSI_GEN_NONE) {
        m_statusLabel->setText(tr("Failed to list drives"));
        return;
    }

    m_statusLabel->clear();
    for (int d = 0; d < 26; ++d) {
        if (!(drivesBitset & (1u << d))) continue;
        const char letter = 'A' + d;
        Drive driveInfo;
        if (fs->devinfo(letter, driveInfo) != RFSV::E_PSI_GEN_NONE) continue;

        auto *driveItem = new FileTreeItem(m_tree);
        driveItem->setText(0, QString(QLatin1Char(letter)) + QLatin1String(":"));
        driveItem->setText(1, QString::number(driveInfo.getSize() / 1024) + QLatin1String(" KB total"));
        driveItem->setData(1, FileTreeItem::SortKeyRole, static_cast<qlonglong>(driveInfo.getSize()));
        driveItem->setData(0, Qt::UserRole, QString(QLatin1Char(letter)));
        // Placeholder child to show expand arrow
        driveItem->addChild(new QTreeWidgetItem({ tr("Loading…") }));
    }
    // Expand all drives automatically so the user sees content immediately
    m_tree->expandAll();
    m_statusLabel->setText(tr("%1 drive(s) found.").arg(m_tree->topLevelItemCount()));
}

void FileManagerWidget::onItemExpanded(QTreeWidgetItem *item)
{
    if (item->childCount() == 1
        && item->child(0)->text(0) == tr("Loading…")) {
        item->takeChildren();
        const QString driveLetter = item->data(0, Qt::UserRole).toString();
        if (!driveLetter.isEmpty())
            populateDrive(item, driveLetter);
        else {
            const QString path = item->data(0, Qt::UserRole + 1).toString();
            populateDirectory(item, path);
        }
    }
}

void FileManagerWidget::populateDrive(QTreeWidgetItem *driveItem, const QString &driveLetter)
{
    populateDirectory(driveItem, driveLetter + QLatin1String(":\\"));
}

void FileManagerWidget::populateDirectory(QTreeWidgetItem *parent, const QString &path)
{
    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    PlpDir entries;
    const QString pattern = path + QLatin1String("*");
    if (fs->dir(pattern.toLatin1().constData(), entries) != RFSV::E_PSI_GEN_NONE)
        return;

    for (auto entry : entries) {
        auto *item = new FileTreeItem(parent);
        // Decode for the visible name; keep the device's raw bytes (byte-exact via
        // Latin-1) for the stored path so Get/Delete address the right file.
        const QString displayName = decodeDeviceName(entry.getName());
        const QString rawName     = QString::fromLatin1(entry.getName());
        const bool isDir = entry.isDirectory();
        item->setText(0, displayName);
        item->setText(1, isDir ? QStringLiteral("<DIR>") : QString::number(entry.getSize()));
        // Sort keys: directories get size -1 so they group ahead of files by size.
        item->setData(1, FileTreeItem::SortKeyRole,
                      isDir ? static_cast<qlonglong>(-1) : static_cast<qlonglong>(entry.getSize()));
        const QDateTime mtime = modifiedTime(entry);
        item->setText(2, mtime.isValid() ? mtime.toString(Qt::ISODate) : QString());
        item->setData(2, FileTreeItem::SortKeyRole, mtime);
        item->setText(3, formatAttributes(entry.getAttr()));
        if (isDir) {
            item->setData(0, Qt::UserRole + 1, path + rawName + QLatin1Char('\\'));
            item->addChild(new QTreeWidgetItem({ tr("Loading…") }));
        } else {
            item->setData(0, Qt::UserRole + 1, path + rawName);
        }
    }
}

void FileManagerWidget::onGetFile()
{
    auto *item = m_tree->currentItem();
    if (!item) return;
    const QString remotePath = item->data(0, Qt::UserRole + 1).toString();
    if (remotePath.isEmpty()) return;

    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    const bool isDir = remotePath.endsWith(QLatin1Char('\\'));
    if (!isDir) {
        const QString localPath = QFileDialog::getSaveFileName(
            this, tr("Save File As"), item->text(0));
        if (localPath.isEmpty()) return;

        auto *dlg = new GetTransferDialog(fs, remotePath, localPath, false, m_codePage, this);
        dlg->exec();
        delete dlg;
        return;
    }

    // Directory download: copy recursively while preserving structure.
    const QString localRoot = QFileDialog::getExistingDirectory(
        this, tr("Select Destination Folder"), QStandardPaths::writableLocation(QStandardPaths::HomeLocation));
    if (localRoot.isEmpty()) return;

    // Local destination folder = the selected item's decoded display name.
    const QString localBaseDir = QDir::cleanPath(localRoot + QLatin1Char('/') + item->text(0));

    auto *dlg = new GetTransferDialog(fs, remotePath, localBaseDir, true, m_codePage, this);
    dlg->exec();
    delete dlg;
}

void FileManagerWidget::onPutFile()
{
    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    // ── 1. Determine destination directory ───────────────────────────────────
    QString destDir = currentRemoteDir();

    if (destDir.isEmpty()) {
        // Nothing selected in tree — pick the first writable drive as root,
        // preferring M: (SIBO internal) then C: (EPOC internal).
        // Collect available drive letters from the top-level tree items.
        QStringList driveLetters;
        for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
            const QString dl = m_tree->topLevelItem(i)->data(0, Qt::UserRole).toString();
            if (!dl.isEmpty()) driveLetters.append(dl);
        }

        // Preferred order: M (SIBO), C (EPOC), then alphabetical
        auto pickWritable = [&](const QString &preferred) -> QString {
            if (driveLetters.contains(preferred)
                && isDriveWritable(preferred.at(0).toLatin1()))
                return preferred + QStringLiteral(":\\");
            return {};
        };

        destDir = pickWritable(QStringLiteral("M"));
        if (destDir.isEmpty()) destDir = pickWritable(QStringLiteral("C"));
        if (destDir.isEmpty()) {
            for (const QString &dl : driveLetters) {
                if (isDriveWritable(dl.at(0).toLatin1())) {
                    destDir = dl + QStringLiteral(":\\");
                    break;
                }
            }
        }

        if (destDir.isEmpty()) {
            QMessageBox::warning(this, tr("No Writable Drive"),
                tr("No writable drive was found on the connected device.\n"
                   "All drives appear to be read-only."));
            return;
        }

        const auto btn = QMessageBox::warning(this,
            tr("No Directory Selected"),
            tr("No directory is selected in the file browser.\n\n"
               "The file will be uploaded to the root of drive %1\n"
               "(%2)\n\n"
               "Continue?")
               .arg(destDir.left(2), destDir),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (btn != QMessageBox::Yes) return;
    }

    // ── 2. Check destination drive is writable ────────────────────────────────
    // Extract drive letter from destDir (first character, e.g. 'M' from "M:\")
    const char driveLetter = destDir.at(0).toUpper().toLatin1();
    if (!isDriveWritable(driveLetter)) {
        QMessageBox::warning(this, tr("Read-Only Drive"),
            tr("Drive %1: is read-only (ROM or write-protected).\n"
               "Please select a directory on a writable drive.")
               .arg(QLatin1Char(driveLetter)));
        return;
    }

    // ── 3. Choose local files/directories (allow multiple) ───────────────────
    // Use custom file browser for proper multi-select of files AND directories
    MultiSelectFileDialog fileDialog(this);
    fileDialog.setDirectory(QStandardPaths::writableLocation(QStandardPaths::HomeLocation));
    
    if (fileDialog.exec() != QDialog::Accepted) return;
    
    QStringList files = fileDialog.selectedFiles();
    if (files.isEmpty()) return;

    // Launch async transfer dialog which will perform recursive traversal,
    // pre-calc total size, check remote free space and transfer.
    launchTransferDialog(fs, files, destDir);
}

void FileManagerWidget::launchTransferDialog(RFSV *fs, const QStringList &sources, const QString &destDir)
{
    auto *dlg = new FileTransferDialog(fs, sources, destDir, m_codePage, this);
    dlg->exec();
    delete dlg;
    m_connectionManager->notifyDeviceContentsChanged();
    // Refresh drives to show the uploaded files, then restore the selection to the
    // upload destination (a full refresh otherwise clears it).
    refreshDrives();
    selectRemoteDir(destDir);
}

void FileManagerWidget::selectRemoteDir(QString destDir)
{
    if (destDir.isEmpty()) return;
    if (!destDir.endsWith(QLatin1Char('\\'))) destDir += QLatin1Char('\\');
    const QString driveLetter = destDir.left(1).toUpper();

    // Find the drive's top-level item.
    QTreeWidgetItem *node = nullptr;
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *it = m_tree->topLevelItem(i);
        if (it->data(0, Qt::UserRole).toString().compare(driveLetter, Qt::CaseInsensitive) == 0) {
            node = it;
            break;
        }
    }
    if (!node) return;
    node->setExpanded(true);   // populates lazily (synchronous)

    // Drive root ("X:\") — select the drive item itself.
    if (destDir.size() <= 3) {
        m_tree->setCurrentItem(node);
        m_tree->scrollToItem(node);
        return;
    }

    // Walk down, matching each level's stored (byte-exact) path as a prefix.
    while (true) {
        QTreeWidgetItem *next = nullptr;
        for (int i = 0; i < node->childCount(); ++i) {
            QTreeWidgetItem *c = node->child(i);
            const QString cp = c->data(0, Qt::UserRole + 1).toString();
            if (cp.isEmpty() || !cp.endsWith(QLatin1Char('\\'))) continue;   // directories only
            if (cp.compare(destDir, Qt::CaseInsensitive) == 0) {
                m_tree->setCurrentItem(c);
                m_tree->scrollToItem(c, QAbstractItemView::PositionAtCenter);
                return;
            }
            if (destDir.startsWith(cp, Qt::CaseInsensitive)) { next = c; break; }
        }
        if (!next) return;
        next->setExpanded(true);
        node = next;
    }
}

// ── Helpers ───────────────────────────────────────────────────────────────────

QString FileManagerWidget::currentRemoteDir() const
{
    const auto *item = m_tree->currentItem();
    if (!item) return {};

    // Drive root item: has Qt::UserRole = drive letter, no Qt::UserRole+1
    const QString driveLetter = item->data(0, Qt::UserRole).toString();
    if (!driveLetter.isEmpty())
        return driveLetter.toUpper() + QStringLiteral(":\\");

    // File or directory item: Qt::UserRole+1 = full path
    const QString fullPath = item->data(0, Qt::UserRole + 1).toString();
    if (fullPath.isEmpty()) return {};

    // Directory items already end with '\'
    if (fullPath.endsWith(QLatin1Char('\\')))
        return fullPath;

    // File item: strip filename to get directory
    const int lastSep = fullPath.lastIndexOf(QLatin1Char('\\'));
    if (lastSep >= 0)
        return fullPath.left(lastSep + 1); // include the trailing '\'

    return {};
}

bool FileManagerWidget::isDriveWritable(char driveLetter) const
{
    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return false;

    Drive info;
    if (fs->devinfo(driveLetter, info) != RFSV::E_PSI_GEN_NONE)
        return false;  // can't query → assume not writable

    // ROM media type
    if (info.getMediaType() == MediaType::kROM)
        return false;

    // Drive attribute bit 1 = ROM
    if (info.getDriveAttributes() & 0x2u)
        return false;

    // Media attribute bit 3 = write-protected
    if (info.getMediaAttributes() & 0x8u)
        return false;

    return true;
}

void FileManagerWidget::onDeleteFile()
{
    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    struct DeleteTarget {
        QString path;
        bool isDir;
    };

    QList<DeleteTarget> targets;
    const auto selected = m_tree->selectedItems();
    for (auto *item : selected) {
        const QString remotePath = item->data(0, Qt::UserRole + 1).toString();
        if (remotePath.isEmpty()) continue;
        targets.push_back({remotePath, remotePath.endsWith(QLatin1Char('\\'))});
    }

    if (targets.isEmpty()) return;

    std::sort(targets.begin(), targets.end(), [](const DeleteTarget &a, const DeleteTarget &b) {
        return a.path.size() < b.path.size();
    });

    QList<DeleteTarget> deduped;
    for (const auto &t : targets) {
        bool covered = false;
        for (const auto &p : deduped) {
            if (p.isDir && t.path.startsWith(p.path, Qt::CaseInsensitive)) {
                covered = true;
                break;
            }
        }
        if (!covered) deduped.push_back(t);
    }

    const QString title = (deduped.size() == 1) ? tr("Delete Item") : tr("Delete Items");
    const QString msg = (deduped.size() == 1)
        ? tr("Delete %1 on the PDA?").arg(deduped.first().path)
        : tr("Delete %1 selected items on the PDA?").arg(deduped.size());

    if (QMessageBox::question(this, title, msg, QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes) {
        return;
    }

    std::function<Enum<RFSV::errs>(const QString &)> deleteRemoteDir;
    deleteRemoteDir = [fs, &deleteRemoteDir](const QString &dirPath) -> Enum<RFSV::errs> {
        PlpDir entries;
        const QString pattern = dirPath + QLatin1String("*");
        Enum<RFSV::errs> err = fs->dir(pattern.toLatin1().constData(), entries);
        if (err != RFSV::E_PSI_GEN_NONE) {
            return err;
        }

        for (const auto &entry : entries) {
            // Byte-exact (Latin-1) names so remove()/rmdir() paths match the
            // device's own bytes; display decoding must not apply here.
            const QString name = QString::fromLatin1(entry.getName());
            if (name == QLatin1String(".") || name == QLatin1String("..")) {
                continue;
            }
            const bool isDir = (entry.getAttr() & RFSV::PSI_A_DIR) != 0;
            if (isDir) {
                const QString childDir = dirPath + name + QLatin1Char('\\');
                err = deleteRemoteDir(childDir);
                if (err != RFSV::E_PSI_GEN_NONE) return err;
            } else {
                const QString childFile = dirPath + name;
                err = fs->remove(childFile.toLatin1().constData());
                if (err != RFSV::E_PSI_GEN_NONE) return err;
            }
        }

        return fs->rmdir(dirPath.toLatin1().constData());
    };

    int deletedCount = 0;
    for (const auto &t : deduped) {
        Enum<RFSV::errs> err = RFSV::E_PSI_GEN_NONE;
        if (t.isDir) {
            err = deleteRemoteDir(t.path);
        } else {
            err = fs->remove(t.path.toLatin1().constData());
        }

        if (err != RFSV::E_PSI_GEN_NONE) {
            QMessageBox::warning(this, tr("Error"),
                tr("Delete failed for %1 (error %2)")
                    .arg(t.path)
                    .arg(QString::fromStdString(err.toString())));
            break;
        }
        deletedCount++;
    }

    if (deletedCount > 0) {
        m_connectionManager->notifyDeviceContentsChanged();
        refreshDrives();
        m_statusLabel->setText(tr("Deleted %1 item(s).").arg(deletedCount));
    }
}

void FileManagerWidget::onReclaimSsd()
{
    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    auto *profile = m_connectionManager->activeProfile();
    if (!fs || !profile) return;
    if (m_connectionManager->isDeviceBusy()) {
        QMessageBox::information(this, tr("Reclaim SSD Space"),
            tr("The device is busy. Wait for the current operation to finish."));
        return;
    }

    // An SSD left half-done comes first. It may not even show up as a drive.
    const auto unfinished =
        SsdReclaimer::unfinishedJobs(BackupManager::backupRootPath(profile));
    for (SsdReclaimer::Job job : unfinished) {
        QMessageBox box(this);
        box.setIcon(QMessageBox::Warning);
        box.setWindowTitle(tr("Reclaim SSD Space"));
        box.setText(tr("An SSD in drive %1: was not completely restored.")
                        .arg(QLatin1Char(job.drive)));
        box.setInformativeText(tr("Its files are on this PC in:\n%1\n\nFinish restoring it now? "
                                  "Choose Forget if you have already dealt with it; "
                                  "the files on the PC are kept.").arg(job.dir));
        QPushButton *finish = box.addButton(tr("Finish…"), QMessageBox::AcceptRole);
        QPushButton *forget = box.addButton(tr("Forget"), QMessageBox::DestructiveRole);
        QPushButton *later = box.addButton(tr("Another SSD"), QMessageBox::ActionRole);
        box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(finish);
        box.exec();
        if (box.clickedButton() == finish) {
            bool touched = false;
            {
                SsdReclaimDialog dlg(m_connectionManager, profile, job, this);
                dlg.exec();
                touched = dlg.touchedSsd();
            }
            if (touched && m_connectionManager->isConnected()) refreshDrives();
            return;
        }
        if (box.clickedButton() == forget) {
            job.phase = SsdReclaimer::Phase::Done;
            SsdReclaimer::saveJob(job);
        } else if (box.clickedButton() != later) {
            return;
        }
    }

    QStringList flash;
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        const QString letter = m_tree->topLevelItem(i)->data(0, Qt::UserRole).toString();
        Drive info;
        if (letter.isEmpty()
            || fs->devinfo(letter.at(0).toLatin1(), info) != RFSV::E_PSI_GEN_NONE) continue;
        if (info.getMediaType() == MediaType::kFlashDisk) flash.append(letter + QLatin1Char(':'));
    }
    if (flash.isEmpty()) {
        QMessageBox::information(this, tr("Reclaim SSD Space"),
            tr("No Flash SSD was found. If you have just inserted one, press Refresh first.\n\n"
               "Other drives reuse the space of deleted files by themselves."));
        return;
    }

    QString drive = currentRemoteDir().left(2);
    if (!flash.contains(drive)) {
        drive = flash.first();
        if (flash.size() > 1) {
            bool ok = false;
            drive = QInputDialog::getItem(this, tr("Reclaim SSD Space"), tr("Flash SSD:"),
                                          flash, 0, false, &ok);
            if (!ok) return;
        }
    }

    bool touched = false;
    {
        SsdReclaimDialog dlg(m_connectionManager, profile, drive.at(0).toLatin1(), this);
        dlg.exec();
        touched = dlg.touchedSsd();
    }
    if (touched && m_connectionManager->isConnected()) refreshDrives();
}
