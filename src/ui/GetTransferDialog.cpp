#include "GetTransferDialog.h"

#include "../../third_party/plptools/rfsv.h"
#include "../../third_party/plptools/plpdirent.h"

#include <QBoxLayout>
#include <QDir>
#include <QFileInfo>
#include <QFuture>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QTextCodec>
#include <QtConcurrent>

static QString fileNameFromRemotePath(const QString &remotePath)
{
    QString p = remotePath;
    while (p.endsWith(QLatin1Char('\\'))) p.chop(1);
    const int idx = p.lastIndexOf(QLatin1Char('\\'));
    return (idx >= 0) ? p.mid(idx + 1) : p;
}

QString GetTransferDialog::displayNameOf(const QString &byteExactName) const
{
    // byteExactName holds the device bytes 1:1 (Latin-1). Recover the bytes and
    // decode them with the profile's code page for a human-readable name.
    const QByteArray bytes = byteExactName.toLatin1();
    const QByteArray cp = m_codePage.isEmpty() ? QByteArrayLiteral("ISO-8859-1") : m_codePage;
    if (QTextCodec *codec = QTextCodec::codecForName(cp))
        return codec->toUnicode(bytes);
    return byteExactName;
}

int GetTransferDialog::cpCallbackBridge(void *ctx, uint32_t total)
{
    if (!ctx) return 1;
    auto *dlg = static_cast<GetTransferDialog *>(ctx);
    dlg->onChunkProgress(total);
    return dlg->isCancelled() ? 0 : 1;
}

GetTransferDialog::GetTransferDialog(RFSV *fs,
                                     const QString &remoteSource,
                                     const QString &localTarget,
                                     bool isDirectory,
                                     const QByteArray &codePage,
                                     QWidget *parent)
    : QDialog(parent)
    , m_fs(fs)
    , m_remoteSource(remoteSource)
    , m_localTarget(localTarget)
    , m_isDirectory(isDirectory)
    , m_codePage(codePage)
    , m_overallBar(new QProgressBar(this))
    , m_fileBar(new QProgressBar(this))
    , m_statusLabel(new QLabel(this))
    , m_cancelBtn(new QPushButton(tr("Cancel"), this))
    , m_watcher(new QFutureWatcher<void>(this))
    , m_cancelFlag(false)
    , m_totalBytes(0)
    , m_transferredBytes(0)
    , m_currentFileTotal(0)
    , m_currentFileTransferred(0)
    , m_totalFiles(0)
    , m_filesCompleted(0)
{
    setWindowTitle(tr("Copying from device"));
    setModal(true);
    resize(500, 170);

    auto *root = new QVBoxLayout(this);
    m_overallBar->setRange(0, 100);
    m_fileBar->setRange(0, 100);

    root->addWidget(m_statusLabel);
    root->addWidget(m_overallBar);
    root->addWidget(m_fileBar);
    root->addStretch();
    root->addWidget(m_cancelBtn, 0, Qt::AlignRight);

    connect(m_cancelBtn, &QPushButton::clicked, this, &GetTransferDialog::onCancelClicked);
    connect(m_watcher, &QFutureWatcher<void>::finished, this, &GetTransferDialog::onTransferFinished);

    startTransfer();
}

GetTransferDialog::~GetTransferDialog()
{
    m_cancelFlag.store(true);
    if (m_watcher->isRunning()) {
        m_watcher->waitForFinished();
    }
}

void GetTransferDialog::onCancelClicked()
{
    m_cancelFlag.store(true);
    m_statusLabel->setText(tr("Cancelling..."));
    m_cancelBtn->setEnabled(false);
}

void GetTransferDialog::onChunkProgress(qulonglong totalForCurrentFile)
{
    m_currentFileTransferred = totalForCurrentFile;
    if (m_currentFileTotal > 0) {
        const int v = int((m_currentFileTransferred * 100) / m_currentFileTotal);
        QMetaObject::invokeMethod(m_fileBar, "setValue", Qt::QueuedConnection, Q_ARG(int, v));
    }

    if (m_totalBytes > 0) {
        const qulonglong overall = m_transferredBytes + m_currentFileTransferred;
        const int ov = int((overall * 100) / m_totalBytes);
        QMetaObject::invokeMethod(m_overallBar, "setValue", Qt::QueuedConnection, Q_ARG(int, ov));
    }
}

void GetTransferDialog::onTransferFinished()
{
    if (isCancelled()) {
        m_statusLabel->setText(tr("Copy cancelled."));
    } else {
        m_overallBar->setValue(100);
        m_fileBar->setValue(100);
        m_statusLabel->setText(tr("Copy complete."));
    }
    m_cancelBtn->setText(tr("Close"));
    m_cancelBtn->setEnabled(true);
    connect(m_cancelBtn, &QPushButton::clicked, this, &QDialog::accept);
}

void GetTransferDialog::startTransfer()
{
    QFuture<void> f = QtConcurrent::run([this]() { transferWorker(); });
    m_watcher->setFuture(f);
}

bool GetTransferDialog::scanRemoteDir(const QString &remoteDir,
                                      const QString &localDir,
                                      const QString &displayPrefix,
                                      QList<TransferItem> &queue,
                                      QStringList &localDirs,
                                      QString &error)
{
    PlpDir entries;
    const QString pattern = remoteDir + QLatin1String("*");
    // Device paths are byte-exact (Latin-1 round-trips each device byte 1:1).
    const Enum<RFSV::errs> err = m_fs->dir(pattern.toLatin1().constData(), entries);
    if (err != RFSV::E_PSI_GEN_NONE) {
        error = tr("Failed to list %1: %2").arg(remoteDir, QString::fromStdString(err.toString()));
        return false;
    }

    localDirs.append(localDir);

    for (const auto &entry : entries) {
        if (m_cancelFlag.load()) return false;

        const QString name = QString::fromLatin1(entry.getName());   // device (byte-exact)
        if (name == QLatin1String(".") || name == QLatin1String("..")) continue;
        const QString disp = displayNameOf(name);                    // host + display

        const bool isDir = (entry.getAttr() & RFSV::PSI_A_DIR) != 0;
        if (isDir) {
            const QString childRemote = remoteDir + name + QLatin1Char('\\');
            const QString childLocal = QDir::cleanPath(localDir + QLatin1Char('/') + disp);
            const QString childDisplay = displayPrefix + disp + QLatin1Char('/');
            if (!scanRemoteDir(childRemote, childLocal, childDisplay, queue, localDirs, error)) {
                return false;
            }
        } else {
            TransferItem item;
            item.remote = remoteDir + name;
            item.local = QDir::cleanPath(localDir + QLatin1Char('/') + disp);
            item.size = entry.getSize();
            item.displayName = displayPrefix + disp;
            queue.append(item);
        }
    }

    return true;
}

bool GetTransferDialog::buildQueue(QList<TransferItem> &queue, QStringList &localDirs, QString &error)
{
    if (!m_isDirectory) {
        PlpDirent e;
        const Enum<RFSV::errs> attrErr = m_fs->fgeteattr(m_remoteSource.toLatin1().constData(), e);
        if (attrErr != RFSV::E_PSI_GEN_NONE) {
            error = tr("Failed to inspect %1: %2").arg(m_remoteSource, QString::fromStdString(attrErr.toString()));
            return false;
        }
        TransferItem item;
        item.remote = m_remoteSource;
        item.local = m_localTarget;
        item.size = e.getSize();
        item.displayName = displayNameOf(fileNameFromRemotePath(m_remoteSource));
        queue.append(item);
        localDirs.append(QFileInfo(m_localTarget).absolutePath());
        return true;
    }

    const QString displayRoot = displayNameOf(fileNameFromRemotePath(m_remoteSource)) + QLatin1Char('/');
    return scanRemoteDir(m_remoteSource, m_localTarget, displayRoot, queue, localDirs, error);
}

void GetTransferDialog::transferWorker()
{
    QList<TransferItem> queue;
    QStringList localDirs;
    QString error;

    if (!buildQueue(queue, localDirs, error)) {
        if (!error.isEmpty()) {
            QMetaObject::invokeMethod(this, [this, error]() { QMessageBox::warning(this, tr("Error"), error); }, Qt::QueuedConnection);
        }
        return;
    }

    localDirs.removeDuplicates();
    for (const QString &d : localDirs) {
        if (m_cancelFlag.load()) return;
        QDir().mkpath(d);
    }

    m_totalFiles = queue.size();
    m_filesCompleted = 0;
    m_totalBytes = 0;
    for (const auto &q : queue) m_totalBytes += q.size;

    if (m_totalFiles == 0) {
        // Empty directory copy.
        return;
    }

    int index = 1;
    for (const auto &item : queue) {
        if (m_cancelFlag.load()) return;

        QMetaObject::invokeMethod(this, [this, item, index]() {
            m_statusLabel->setText(tr("Downloading %1 (%2/%3)")
                                   .arg(item.displayName)
                                   .arg(index)
                                   .arg(m_totalFiles));
            m_fileBar->setValue(0);
        }, Qt::QueuedConnection);

        m_currentFileTotal = item.size;
        m_currentFileTransferred = 0;

        // Source is a device path (byte-exact Latin-1); destination is a host path.
        const Enum<RFSV::errs> err = m_fs->copyFromPsion(item.remote.toLatin1().constData(),
                                                          item.local.toLocal8Bit().constData(),
                                                          this,
                                                          &GetTransferDialog::cpCallbackBridge);
        if (err != RFSV::E_PSI_GEN_NONE) {
            const QString msg = tr("Failed to download %1: %2")
                                .arg(item.remote)
                                .arg(QString::fromStdString(err.toString()));
            QMetaObject::invokeMethod(this, [this, msg]() { QMessageBox::warning(this, tr("Error"), msg); }, Qt::QueuedConnection);
            return;
        }

        m_filesCompleted++;
        m_transferredBytes += item.size;
        if (m_totalBytes > 0) {
            const int ov = int((m_transferredBytes * 100) / m_totalBytes);
            QMetaObject::invokeMethod(m_overallBar, "setValue", Qt::QueuedConnection, Q_ARG(int, ov));
        }
        index++;
    }
}
