#include "FileTransferDialog.h"
#include "../core/PlpConnection.h"
#include "../../third_party/plptools/rfsv.h"
#include "../../third_party/plptools/drive.h"
#include "../../third_party/plptools/plpdirent.h"
#include "../../third_party/plptools/psitime.h"
#include <QSet>

#include <QBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QFuture>
#include <QtConcurrent>
#include <QFutureWatcher>
#include <QFileInfo>
#include <QDateTime>
#include <QLocale>
#include <QTextCodec>
#include <QDirIterator>
#include <QMessageBox>

#include <atomic>
#include <algorithm>

static int cpCallbackBridge(void *ctx, uint32_t total)
{
    if (!ctx) return 1;
    auto *dlg = static_cast<FileTransferDialog *>(ctx);
    dlg->onChunkProgress(total);
    return dlg->isCancelled() ? 0 : 1;
}

QString FileTransferDialog::encodeDeviceName(const QString &hostName) const
{
    const QByteArray cp = m_codePage.isEmpty() ? QByteArrayLiteral("ISO-8859-1") : m_codePage;
    QTextCodec *codec = QTextCodec::codecForName(cp);
    const QByteArray bytes = codec ? codec->fromUnicode(hostName) : hostName.toLatin1();
    return QString::fromLatin1(bytes);   // byte-exact device path component
}

QString FileTransferDialog::decodeDeviceName(const QString &byteExactName) const
{
    const QByteArray cp = m_codePage.isEmpty() ? QByteArrayLiteral("ISO-8859-1") : m_codePage;
    if (QTextCodec *codec = QTextCodec::codecForName(cp))
        return codec->toUnicode(byteExactName.toLatin1());
    return byteExactName;
}

FileTransferDialog::FileTransferDialog(RFSV *fs, const QStringList &sources, const QString &destDir,
                                       const QByteArray &codePage, QWidget *parent)
    : QDialog(parent)
    , m_fs(fs)
    , m_sources(sources)
    , m_destDir(destDir)
    , m_codePage(codePage)
    , m_watcher(new QFutureWatcher<void>(this))
    , m_cancelFlag(false)
    , m_totalBytes(0)
    , m_transferredBytes(0)
    , m_currentFileTransferred(0)
    , m_currentFileTotal(0)
    , m_totalFiles(0)
    , m_filesCompleted(0)
    , m_fileActionOverride(Skip)
{
    setWindowTitle(tr("Transferring files"));
    setModal(true);
    resize(540, 190);

    auto *root = new QVBoxLayout(this);
    m_statusLabel = new QLabel(this);
    m_overallBar = new QProgressBar(this);
    m_fileBar = new QProgressBar(this);
    m_overallBytesLabel = new QLabel(this);
    m_fileBytesLabel = new QLabel(this);
    m_cancelBtn = new QPushButton(tr("Cancel"), this);

    m_overallBar->setRange(0, 100);
    m_fileBar->setRange(0, 100);
    for (QLabel *l : { m_overallBytesLabel, m_fileBytesLabel }) {
        l->setMinimumWidth(150);
        l->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    }

    root->addWidget(m_statusLabel);

    // Section labels go ABOVE their bars so both progress bars are the same width.
    root->addWidget(new QLabel(tr("Overall"), this));
    auto *overallRow = new QHBoxLayout;
    overallRow->addWidget(m_overallBar, 1);
    overallRow->addWidget(m_overallBytesLabel);
    root->addLayout(overallRow);

    root->addWidget(new QLabel(tr("File"), this));
    auto *fileRow = new QHBoxLayout;
    fileRow->addWidget(m_fileBar, 1);
    fileRow->addWidget(m_fileBytesLabel);
    root->addLayout(fileRow);

    root->addStretch();
    root->addWidget(m_cancelBtn, 0, Qt::AlignRight);

    connect(m_cancelBtn, &QPushButton::clicked, this, &FileTransferDialog::onCancelClicked);
    connect(m_watcher, &QFutureWatcher<void>::finished, this, &FileTransferDialog::onTransferFinished);

    startTransfer();
}

FileTransferDialog::~FileTransferDialog()
{
    m_cancelFlag.store(true);
    if (m_watcher->isRunning()) {
        m_watcher->waitForFinished();
    }
}

void FileTransferDialog::onCancelClicked()
{
    m_cancelFlag.store(true);
    m_statusLabel->setText(tr("Cancelling…"));
    m_cancelBtn->setEnabled(false);
}

static QString bytesText(qulonglong done, qulonglong total)
{
    const QLocale loc;
    return loc.formattedDataSize(static_cast<qint64>(done))
         + QStringLiteral(" / ")
         + loc.formattedDataSize(static_cast<qint64>(total));
}

void FileTransferDialog::updateProgressUi()
{
    // Runs on the worker thread. All accounting lives here (single thread), and
    // every UI touch is posted queued — so nothing races and no stale value can
    // land after onTransferFinished sets the final 100%.
    const qulonglong overallDone = m_transferredBytes + m_currentFileTransferred;
    const int filePct    = (m_currentFileTotal > 0)
                           ? int((m_currentFileTransferred * 100) / m_currentFileTotal) : 0;
    const int overallPct = (m_totalBytes > 0)
                           ? int((overallDone * 100) / m_totalBytes) : 0;

    QMetaObject::invokeMethod(m_fileBar, "setValue", Qt::QueuedConnection, Q_ARG(int, filePct));
    QMetaObject::invokeMethod(m_overallBar, "setValue", Qt::QueuedConnection, Q_ARG(int, overallPct));
    QMetaObject::invokeMethod(m_fileBytesLabel, "setText", Qt::QueuedConnection,
                              Q_ARG(QString, bytesText(m_currentFileTransferred, m_currentFileTotal)));
    QMetaObject::invokeMethod(m_overallBytesLabel, "setText", Qt::QueuedConnection,
                              Q_ARG(QString, bytesText(overallDone, m_totalBytes)));
}

void FileTransferDialog::onChunkProgress(qulonglong cumulativeForCurrentFile)
{
    // The plptools callback provides cumulative bytes for the current file.
    m_currentFileTransferred = cumulativeForCurrentFile;
    updateProgressUi();
}

void FileTransferDialog::showError(const QString &msg)
{
    QMessageBox::critical(this, tr("Error"), msg);
}

int FileTransferDialog::promptUploadError(const QString &localFile, const QString &errStr)
{
    // Called on the worker thread; block until the user answers on the main thread.
    int result = QMessageBox::Abort;
    QMetaObject::invokeMethod(this, [&]() {
        QMessageBox box(this);
        box.setIcon(QMessageBox::Warning);
        box.setWindowTitle(tr("Upload Failed"));
        box.setText(tr("Failed to upload:\n%1\n\n%2").arg(localFile, errStr));
        box.setStandardButtons(QMessageBox::Retry | QMessageBox::Ignore | QMessageBox::Abort);
        box.button(QMessageBox::Ignore)->setText(tr("Skip"));
        box.button(QMessageBox::Abort)->setText(tr("Cancel"));
        box.setDefaultButton(QMessageBox::Retry);
        result = box.exec();
    }, Qt::BlockingQueuedConnection);
    return result;
}

void FileTransferDialog::onTransferFinished()
{
    // If the user chose Cancel at an overwrite prompt, don't make them dismiss a
    // progress dialog — just close it.
    if (m_abortedInDialog) {
        reject();
        return;
    }

    if (isCancelled()) {
        m_statusLabel->setText(tr("Transfer cancelled."));
    } else {
        m_overallBar->setValue(100);
        m_fileBar->setValue(100);
        m_overallBytesLabel->setText(bytesText(m_totalBytes, m_totalBytes));
        m_fileBytesLabel->clear();
        m_statusLabel->setText(tr("Transfer complete."));
    }
    m_cancelBtn->setText(tr("Close"));
    m_cancelBtn->setEnabled(true);
    connect(m_cancelBtn, &QPushButton::clicked, this, &QDialog::accept);
}

void FileTransferDialog::startTransfer()
{
    // Launch the worker in a QtConcurrent thread
    QFuture<void> f = QtConcurrent::run([this]() { transferWorker(); });
    m_watcher->setFuture(f);
}

static qulonglong computeLocalSize(const QStringList &sources)
{
    qulonglong total = 0;
    for (const QString &s : sources) {
        QFileInfo fi(s);
        if (fi.isDir()) {
            QDirIterator it(s, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                it.next();
                total += QFileInfo(it.filePath()).size();
            }
        } else if (fi.isFile()) {
            total += fi.size();
        }
    }
    return total;
}

void FileTransferDialog::transferWorker()
{
    // 1) Compute total bytes
    m_totalBytes = computeLocalSize(m_sources);
    if (m_totalBytes == 0) {
        QMetaObject::invokeMethod(this, [this]() { showError(tr("No files selected for transfer.")); }, Qt::QueuedConnection);
        return;
    }

    // 2) Check remote free space on destination drive
    // destDir like "M:\path\". extract drive letter
    if (m_destDir.isEmpty()) {
        QMetaObject::invokeMethod(this, [this]() { showError(tr("Destination directory is empty.")); }, Qt::QueuedConnection);
        return;
    }

    const char driveLetter = m_destDir.at(0).toLatin1();
    Drive dinfo;
    if (m_fs->devinfo(driveLetter, dinfo) != RFSV::E_PSI_GEN_NONE) {
        QMetaObject::invokeMethod(this, [this]() { showError(tr("Failed to query destination drive information.")); }, Qt::QueuedConnection);
        return;
    }
    const qulonglong freeBytes = dinfo.getSpace();
    if (freeBytes < m_totalBytes) {
        QMetaObject::invokeMethod(this, [this]() { showError(tr("Not enough space on destination drive.")); }, Qt::QueuedConnection);
        return;
    }

    // 3) Flatten list of (localPath, remotePath) preserving directory structure
    struct FilePair { QString local; QString remote; qulonglong size; };
    QList<FilePair> queue;
    for (const QString &src : m_sources) {
        QFileInfo sfi(src);
        if (sfi.isDir()) {
            // For a directory, preserve its name in the remote path
            // e.g., /home/user/docs -> M:\Documents\docs\<files inside>
            const QString dirName = sfi.fileName();
            const QString destWithDirName = m_destDir + encodeDeviceName(dirName) + QLatin1Char('\\');

            QDirIterator it(src, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                it.next();
                const QString lp = it.filePath();
                // Get path relative to the selected directory, then encode each host
                // name to device code-page bytes (backslashes/ASCII pass through).
                const QString relative = QDir(src).relativeFilePath(lp).replace(QLatin1Char('/'), QLatin1Char('\\'));
                QString remote = destWithDirName + encodeDeviceName(relative);
                FilePair f;
                f.local = lp;
                f.remote = remote;
                f.size = QFileInfo(lp).size();
                queue.append(f);
            }
        } else if (sfi.isFile()) {
            QString remote = m_destDir + encodeDeviceName(sfi.fileName());
            FilePair f;
            f.local = src;
            f.remote = remote;
            f.size = (qulonglong)sfi.size();
            queue.append(f);
        }
    }

    m_totalFiles = queue.size();
    m_filesCompleted = 0;

    if (m_cancelFlag.load()) return;

    // 4) Create all remote directories BEFORE copying any files
    // Extract all unique directories from the queue
    QSet<QString> dirsSet;
    for (const auto &fp : queue) {
        int idx = fp.remote.lastIndexOf(QLatin1Char('\\'));
        while (idx > 0) {
            const QString d = fp.remote.left(idx + 1);
            dirsSet.insert(d);
            idx = d.lastIndexOf(QLatin1Char('\\'), idx - 1);
        }
    }
    
    // Sort directories by length (parents before children)
    QList<QString> dirs = dirsSet.values();
    std::sort(dirs.begin(), dirs.end(), [](const QString &a, const QString &b){
        return a.size() < b.size();
    });
    
    // Create all directories before starting file copies
    for (const QString &d : dirs) {
        if (m_cancelFlag.load()) return;
        const Enum<RFSV::errs> r = m_fs->mkdir(d.toLatin1().constData());
        Q_UNUSED(r);  // mkdir succeeds even if dir already exists
    }

    // 5) Perform uploads sequentially with callback
    int index = 1;
    for (const auto &fp : queue) {
        if (m_cancelFlag.load()) break;

        // Check if file already exists on destination
        FileAction action = Skip;
        if (m_fileActionOverride == SkipAll) {
            action = SkipAll;
        } else if (m_fileActionOverride == ReplaceAll) {
            action = ReplaceAll;
        } else {
            action = checkFileExists(fp.remote, fp.local);
        }
        
        if (action == Skip || action == SkipAll) {
            // Skipped files still count toward overall operation progress.
            m_filesCompleted++;
            m_transferredBytes += fp.size;
            m_currentFileTotal = 0;
            m_currentFileTransferred = 0;
            updateProgressUi();
            index++;
            if (action == SkipAll) m_fileActionOverride = SkipAll;
            continue;
        }
        if (action == Cancel) {
            m_abortedInDialog = true;    // user cancelled at the overwrite prompt
            m_cancelFlag.store(true);
            break;
        }
        if (action == ReplaceAll) {
            m_fileActionOverride = ReplaceAll;
        }

        // Status line (the local host name is human-readable). Posted queued.
        const QString label = tr("Uploading %1 (%2/%3)")
                                  .arg(QFileInfo(fp.local).fileName()).arg(index).arg(m_totalFiles);
        QMetaObject::invokeMethod(m_statusLabel, "setText", Qt::QueuedConnection, Q_ARG(QString, label));

        m_currentFileTotal = fp.size;
        m_currentFileTransferred = 0;
        updateProgressUi();          // reset the file bar / show 0 of size

        // Source is a host path; destination is a device path (byte-exact Latin-1).
        // On failure, let the user Retry, Skip, or Cancel the whole transfer.
        bool skipFile = false;
        while (true) {
            const Enum<RFSV::errs> err = m_fs->copyToPsion(fp.local.toLocal8Bit().constData(),
                                                          fp.remote.toLatin1().constData(),
                                                          this, &cpCallbackBridge);
            if (err == RFSV::E_PSI_GEN_NONE) break;
            if (m_cancelFlag.load()) { skipFile = true; break; }   // cancelled mid-copy

            const int choice = promptUploadError(fp.local, QString::fromStdString(err.toString()));
            if (choice == QMessageBox::Retry) {
                m_currentFileTransferred = 0;
                updateProgressUi();
                continue;
            }
            skipFile = true;
            if (choice != QMessageBox::Ignore)   // Cancel/Abort (not Skip)
                m_cancelFlag.store(true);
            break;
        }

        if (skipFile) {
            if (m_cancelFlag.load()) break;   // aborted -> stop the whole transfer
            // Skipped: still count toward overall progress and move on.
            m_filesCompleted++;
            m_transferredBytes += fp.size;
            m_currentFileTotal = 0;
            m_currentFileTransferred = 0;
            updateProgressUi();
            index++;
            continue;
        }

        // Commit the completed file's bytes (worker-thread accounting only).
        m_filesCompleted++;
        m_transferredBytes += fp.size;
        m_currentFileTotal = 0;
        m_currentFileTransferred = 0;
        updateProgressUi();
        index++;
    }
}

FileTransferDialog::FileAction FileTransferDialog::checkFileExists(const QString &remotePath,
                                                                   const QString &localPath)
{
    // fgeteattr gives us existence *and* the size/mtime in one round-trip, so we
    // can show the user a side-by-side comparison of the two files.
    PlpDirent entry;
    const Enum<RFSV::errs> err = m_fs->fgeteattr(remotePath.toLatin1().constData(), entry);
    if (err != RFSV::E_PSI_GEN_NONE) {
        // Doesn't exist (or can't be stat'd) — nothing to overwrite, just upload.
        return Replace;
    }

    // Gather both files' size/modification time while we're on the worker thread.
    const qulonglong remoteSize = entry.getSize();
    const QDateTime  remoteMTime = QDateTime::fromSecsSinceEpoch(entry.getPsiTime().getTime());

    const QFileInfo  lfi(localPath);
    const qulonglong localSize  = static_cast<qulonglong>(lfi.size());
    const QDateTime  localMTime = lfi.lastModified();

    FileAction result = Skip;
    QMetaObject::invokeMethod(this, [&]() {
        auto fmtSize = [](qulonglong n) {
            return tr("%1 bytes (%2)")
                .arg(QLocale().toString(static_cast<qulonglong>(n)),
                     QLocale().formattedDataSize(static_cast<qint64>(n)));
        };
        auto fmtTime = [](const QDateTime &dt, bool newer) {
            const QString s = dt.isValid()
                ? dt.toString(QStringLiteral("yyyy-MM-dd hh:mm:ss"))
                : tr("unknown");
            return newer ? s + tr(" <i>(newer)</i>") : s;
        };
        const bool localNewer  = localMTime.isValid() && remoteMTime.isValid() && localMTime  > remoteMTime;
        const bool remoteNewer = localMTime.isValid() && remoteMTime.isValid() && remoteMTime > localMTime;

        const QString body = tr(
            "<b>File already exists on device:</b><br>%1<br><br>"
            "<table cellpadding='4' cellspacing='0'>"
            "<tr><td></td><th align='left'>On device</th><th align='left'>New (local)</th></tr>"
            "<tr><td><b>Size</b></td><td>%2</td><td>%3</td></tr>"
            "<tr><td><b>Modified</b></td><td>%4</td><td>%5</td></tr>"
            "</table><br>Replace the file on the device?")
            .arg(decodeDeviceName(remotePath).toHtmlEscaped(),
                 fmtSize(remoteSize), fmtSize(localSize),
                 fmtTime(remoteMTime, remoteNewer), fmtTime(localMTime, localNewer));

        QMessageBox box(this);
        box.setIcon(QMessageBox::Question);
        box.setWindowTitle(tr("File Exists"));
        box.setTextFormat(Qt::RichText);
        box.setText(body);
        box.setStandardButtons(QMessageBox::Yes | QMessageBox::YesAll
                               | QMessageBox::No | QMessageBox::NoAll | QMessageBox::Cancel);
        box.setDefaultButton(QMessageBox::No);
        box.button(QMessageBox::Yes)->setText(tr("Replace"));
        box.button(QMessageBox::YesAll)->setText(tr("Replace All"));
        box.button(QMessageBox::No)->setText(tr("Skip"));
        box.button(QMessageBox::NoAll)->setText(tr("Skip All"));

        switch (box.exec()) {
        case QMessageBox::Yes:    result = Replace;    break;
        case QMessageBox::YesAll: result = ReplaceAll; break;
        case QMessageBox::No:     result = Skip;       break;
        case QMessageBox::NoAll:  result = SkipAll;    break;
        default:                  result = Cancel;     break;
        }
    }, Qt::BlockingQueuedConnection);

    return result;
}

