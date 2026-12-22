#include "BackupTransferDialog.h"

#include "../../third_party/plptools/rfsv.h"
#include "../../third_party/plptools/plpdirent.h"

#include <QBoxLayout>
#include <QDir>
#include <QDebug>
#include <QDirIterator>
#include <QFileInfo>
#include <QFuture>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QtConcurrent>

#include <algorithm>

BackupTransferDialog::BackupTransferDialog(RFSV *fs,
                                           Mode mode,
                                           const QStringList &drives,
                                           const QStringList &excludePatterns,
                                           const QString &basePath,
                                           const QStringList &skipFiles,
                                           const QByteArray &codePage,
                                           QWidget *parent)
    : QDialog(parent)
    , m_fs(fs)
    , m_mode(mode)
    , m_drives(drives)
    , m_excludePatterns(excludePatterns)
    , m_basePath(basePath)
    , m_codePage(codePage)
    , m_statusLabel(new QLabel(this))
    , m_overallBar(new QProgressBar(this))
    , m_fileBar(new QProgressBar(this))
    , m_cancelBtn(new QPushButton(tr("Cancel"), this))
    , m_watcher(new QFutureWatcher<void>(this))
    , m_cancelFlag(false)
    , m_totalBytes(0)
    , m_doneBytes(0)
    , m_currentFileBytes(0)
    , m_currentFileTotal(0)
    , m_totalFiles(0)
    , m_doneFiles(0)
{
    // Device paths are case-insensitive; normalise so the scan can match exactly.
    for (const QString &f : skipFiles)
        m_skipFiles.insert(f.toUpper());

    setModal(true);
    setWindowTitle(mode == Mode::Backup ? tr("Backup in Progress") : tr("Restore in Progress"));
    resize(520, 180);

    auto *root = new QVBoxLayout(this);
    m_overallBar->setRange(0, 100);
    m_fileBar->setRange(0, 100);
    root->addWidget(m_statusLabel);
    root->addWidget(m_overallBar);
    root->addWidget(m_fileBar);
    root->addStretch();
    root->addWidget(m_cancelBtn, 0, Qt::AlignRight);

    connect(m_cancelBtn, &QPushButton::clicked, this, &BackupTransferDialog::onCancelClicked);
    connect(m_watcher, &QFutureWatcher<void>::finished, this, &BackupTransferDialog::onFinished);

    QFuture<void> f = QtConcurrent::run([this]() { runWorker(); });
    m_watcher->setFuture(f);
}

BackupTransferDialog::~BackupTransferDialog()
{
    m_cancelFlag.store(true);
    if (m_watcher->isRunning()) m_watcher->waitForFinished();
}

int BackupTransferDialog::progressCallback(void *ctx, uint32_t total)
{
    if (!ctx) return 1;
    auto *dlg = static_cast<BackupTransferDialog *>(ctx);
    dlg->onChunkProgress(total);
    return dlg->isCancelled() ? 0 : 1;
}

bool BackupTransferDialog::matchesExclude(const QString &path) const
{
    for (const QString &pattern : m_excludePatterns) {
        QRegularExpression rx(QRegularExpression::wildcardToRegularExpression(pattern),
                              QRegularExpression::CaseInsensitiveOption);
        if (rx.match(path).hasMatch()) return true;
    }
    return false;
}

bool BackupTransferDialog::scanRemoteDir(const QString &remoteDir,
                                         const QString &localDriveRoot,
                                         const QString &relativePosixPath,
                                         QList<TransferItem> &queue,
                                         QStringList &localDirs,
                                         QString &error)
{
    PlpDir entries;
    const QString pattern = remoteDir + QLatin1String("*");
    const Enum<RFSV::errs> err = m_fs->dir(pattern.toLatin1().constData(), entries);
    if (err != RFSV::E_PSI_GEN_NONE) {
        error = tr("Failed to list %1: %2").arg(remoteDir, QString::fromStdString(err.toString()));
        return false;
    }

    for (auto &entry : entries) {
        if (m_cancelFlag.load()) return false;

        // Device paths stay byte-exact (Latin-1); only the PC name is decoded.
        const QString name = QString::fromLatin1(entry.getName());
        if (name == QLatin1String(".") || name == QLatin1String("..")) continue;

        const QString localName = DeviceManifest::localName(entry.getName(), m_codePage);
        const bool isDir = (entry.getAttr() & RFSV::PSI_A_DIR) != 0;
        const QString childRemote = isDir ? (remoteDir + name + QLatin1Char('\\')) : (remoteDir + name);
        const QString childRelPosix = relativePosixPath.isEmpty()
            ? localName
            : (relativePosixPath + QLatin1Char('/') + localName);

        if (matchesExclude(childRemote) || matchesExclude(childRelPosix)) {
            continue;
        }
        // Files the user chose to skip because they're open on the device.
        if (!isDir && m_skipFiles.contains(childRemote.toUpper())) {
            continue;
        }

        DeviceEntry known;
        known.remote = remoteDir + name;
        known.local = QFileInfo(localDriveRoot).fileName() + QLatin1Char('/') + childRelPosix;
        known.isDir = isDir;
        known.size = isDir ? 0 : entry.getSize();
        known.siboTime = entry.getPsiTime().getSiboTime();
        known.attr = entry.getAttr();

        if (isDir) {
            m_dirEntries.append(known);
            const QString localDir = QDir::cleanPath(localDriveRoot + QLatin1Char('/') + childRelPosix);
            localDirs.append(localDir);
            if (!scanRemoteDir(childRemote, localDriveRoot, childRelPosix, queue, localDirs, error)) {
                if (error.isEmpty() && m_cancelFlag.load()) {
                    error = tr("Backup canceled.");
                }
                return false;
            }
        } else {
            TransferItem item;
            item.source = childRemote;
            item.destination = QDir::cleanPath(localDriveRoot + QLatin1Char('/') + childRelPosix);
            item.size = entry.getSize();
            item.displayName = childRelPosix;
            item.entry = known;
            queue.append(item);
        }
    }

    return true;
}

bool BackupTransferDialog::buildBackupQueue(QList<TransferItem> &queue, QStringList &localDirsToCreate, QString &error)
{
    const QString baseLocal = QDir::cleanPath(QDir(m_basePath).absolutePath());
    for (const QString &drive : m_drives) {
        if (drive.isEmpty()) continue;
        const QString letter = drive.left(1).toUpper();
        const QString remoteRoot = letter + QStringLiteral(":\\");
        const QString localDriveRoot = QDir::cleanPath(baseLocal + QLatin1Char('/') + letter);
        localDirsToCreate.append(localDriveRoot);

        if (!scanRemoteDir(remoteRoot, localDriveRoot, QString(), queue, localDirsToCreate, error)) {
            return false;
        }
    }
    return true;
}

bool BackupTransferDialog::buildRestoreQueue(QList<TransferItem> &queue, QStringList &remoteDirsToCreate, QString &error)
{
    QDir backupRoot(m_basePath);
    const QFileInfoList drives = backupRoot.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &driveInfo : drives) {
        const QString driveLetter = driveInfo.fileName().left(1).toUpper();
        if (driveLetter.isEmpty()) continue;

        const QString localDrivePath = driveInfo.absoluteFilePath();
        const QString remoteDriveRoot = driveLetter + QStringLiteral(":\\");
        remoteDirsToCreate.append(remoteDriveRoot);

        QDirIterator it(localDrivePath, QDir::AllEntries | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            if (m_cancelFlag.load()) {
                error = tr("Restore canceled.");
                return false;
            }
            it.next();
            const QFileInfo fi = it.fileInfo();
            const QString relPosix = QDir(localDrivePath)
                .relativeFilePath(fi.absoluteFilePath())
                .replace(QLatin1Char('\\'), QLatin1Char('/'));
            // Older backups have no manifest: work out the device name instead.
            const DeviceEntry known =
                m_manifest.value(driveInfo.fileName() + QLatin1Char('/') + relPosix);
            QString remotePath = known.remote;
            if (remotePath.isEmpty()) {
                const QString remoteRel = QString(relPosix).replace(QLatin1Char('/'), QLatin1Char('\\'));
                remotePath = remoteDriveRoot
                    + QString::fromLatin1(DeviceManifest::deviceName(remoteRel, m_codePage));
            }

            if (fi.isDir()) {
                remoteDirsToCreate.append(remotePath + QLatin1Char('\\'));
            } else if (fi.isFile()) {
                TransferItem item;
                item.source = QDir::cleanPath(fi.absoluteFilePath());
                item.destination = remotePath;
                item.size = fi.size();
                item.displayName = driveLetter + QLatin1String("/") + relPosix;
                item.entry = known;
                queue.append(item);
            }
        }
    }
    Q_UNUSED(error);
    return true;
}

void BackupTransferDialog::onChunkProgress(qulonglong totalForCurrentFile)
{
    m_currentFileBytes = totalForCurrentFile;
    if (m_currentFileTotal > 0) {
        const int fv = int((m_currentFileBytes * 100) / m_currentFileTotal);
        QMetaObject::invokeMethod(m_fileBar, "setValue", Qt::QueuedConnection, Q_ARG(int, fv));
    }
    if (m_totalBytes > 0) {
        const qulonglong overall = m_doneBytes + m_currentFileBytes;
        const int ov = int((overall * 100) / m_totalBytes);
        QMetaObject::invokeMethod(m_overallBar, "setValue", Qt::QueuedConnection, Q_ARG(int, ov));
    }
}

void BackupTransferDialog::runWorker()
{
    QList<TransferItem> queue;
    QStringList dirs;
    QString error;

    // Dates and attributes are only carried over on SIBO.
    const bool sibo = m_fs->getProtocolVersion() == 3;
    if (m_mode == Mode::Restore) {
        QList<DeviceEntry> known;
        DeviceManifest::load(m_basePath, known);
        for (const DeviceEntry &e : known) m_manifest.insert(e.local, e);
    }
    QList<DeviceEntry> saved;

    const bool queueOk = (m_mode == Mode::Backup)
        ? buildBackupQueue(queue, dirs, error)
        : buildRestoreQueue(queue, dirs, error);

    if (!queueOk && !m_cancelFlag.load()) {
        QMetaObject::invokeMethod(this, [this, error]() {
            QMessageBox::warning(this, tr("Transfer Error"), error);
        }, Qt::QueuedConnection);
        return;
    }

    m_totalFiles = queue.size();
    m_doneFiles = 0;
    m_totalBytes = 0;
    for (const auto &i : queue) m_totalBytes += i.size;

    std::sort(dirs.begin(), dirs.end(), [](const QString &a, const QString &b) {
        return a.size() < b.size();
    });
    dirs.removeDuplicates();

    for (const QString &d : dirs) {
        if (m_cancelFlag.load()) return;
        if (m_mode == Mode::Backup) {
            QDir().mkpath(d);
        } else {
            const Enum<RFSV::errs> e = m_fs->mkdir(d.toLatin1().constData());
            Q_UNUSED(e);
        }
    }

    int idx = 1;
    for (const auto &item : queue) {
        if (m_cancelFlag.load()) break;

        QMetaObject::invokeMethod(this, [this, item, idx]() {
            const QString action = (m_mode == Mode::Backup) ? tr("Backing up") : tr("Restoring");
            m_statusLabel->setText(tr("%1 %2 (%3/%4)").arg(action, item.displayName).arg(idx).arg(m_totalFiles));
            m_fileBar->setValue(0);
        }, Qt::QueuedConnection);

        m_currentFileTotal = item.size;
        m_currentFileBytes = 0;

        Enum<RFSV::errs> e = RFSV::E_PSI_GEN_NONE;
        if (m_mode == Mode::Backup) {
            const QFileInfo outFi(item.destination);
            QDir().mkpath(outFi.absolutePath());
            e = m_fs->copyFromPsion(item.source.toLatin1().constData(), QFile::encodeName(item.destination).constData(), this, &BackupTransferDialog::progressCallback);
        } else {
            e = m_fs->copyToPsion(QFile::encodeName(item.source).constData(), item.destination.toLatin1().constData(), this, &BackupTransferDialog::progressCallback);
        }

        if (e != RFSV::E_PSI_GEN_NONE) {
            // Don't abandon the whole run for one file. A file can be locked by an
            // app the pre-flight couldn't close — or opened on the device *during*
            // a long transfer — so record it, keep going, and report at the end.
            m_failedFiles.append(tr("%1 (%2)").arg(item.displayName,
                                                   QString::fromStdString(e.toString())));
        } else {
            m_doneFiles++;
            if (m_mode == Mode::Backup)
                saved.append(item.entry);
            else if (sibo && !item.entry.remote.isEmpty()
                     && !DeviceManifest::restoreMetadata(m_fs, item.entry))
                qWarning() << "Restore: date or attributes not set on" << item.displayName;
        }

        m_doneBytes += item.size;   // keep overall progress honest either way
        if (m_totalBytes > 0) {
            const int ov = int((m_doneBytes * 100) / m_totalBytes);
            QMetaObject::invokeMethod(m_overallBar, "setValue", Qt::QueuedConnection, Q_ARG(int, ov));
        }
        idx++;
    }

    if (m_mode == Mode::Backup && sibo && !DeviceManifest::save(m_basePath, m_dirEntries + saved))
        qWarning() << "Backup: couldn't save dates and attributes in" << m_basePath;

    if (!m_cancelFlag.load()) {
        m_doneBytes = m_totalBytes;
        QMetaObject::invokeMethod(m_overallBar, "setValue", Qt::QueuedConnection, Q_ARG(int, 100));
        QMetaObject::invokeMethod(m_fileBar, "setValue", Qt::QueuedConnection, Q_ARG(int, 100));
    }
}

void BackupTransferDialog::onCancelClicked()
{
    m_cancelFlag.store(true);
    m_statusLabel->setText(tr("Cancelling..."));
    m_cancelBtn->setEnabled(false);
}

void BackupTransferDialog::onFinished()
{
    if (isCancelled()) {
        m_statusLabel->setText(tr("Operation cancelled."));
    } else if (!m_failedFiles.isEmpty()) {
        m_statusLabel->setText(tr("Operation complete — %n file(s) could not be transferred.",
                                  "", m_failedFiles.size()));
    } else {
        m_statusLabel->setText(tr("Operation complete."));
    }
    // The button now means "Close", not "Cancel": drop the cancel handler first,
    // otherwise clicking it would set the cancel flag and a *completed* backup
    // would be treated as cancelled (skipping metadata/retention).
    disconnect(m_cancelBtn, &QPushButton::clicked, this, &BackupTransferDialog::onCancelClicked);
    m_cancelBtn->setText(tr("Close"));
    m_cancelBtn->setEnabled(true);
    connect(m_cancelBtn, &QPushButton::clicked, this, &QDialog::accept);
}
