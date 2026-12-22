#pragma once

#include "core/DeviceManifest.h"

#include <QDialog>
#include <QFutureWatcher>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <atomic>

class RFSV;
class QProgressBar;
class QLabel;
class QPushButton;

class BackupTransferDialog : public QDialog
{
    Q_OBJECT

public:
    enum class Mode {
        Backup,
        Restore
    };

    /**
     * @param skipFiles device paths to leave out of the transfer entirely — used
     *        for files the user chose to skip because they're open on the Psion.
     * @param codePage code page of the device's file names (empty = Latin-1).
     */
    BackupTransferDialog(RFSV *fs,
                         Mode mode,
                         const QStringList &drives,
                         const QStringList &excludePatterns,
                         const QString &basePath,
                         const QStringList &skipFiles,
                         const QByteArray &codePage,
                         QWidget *parent = nullptr);
    ~BackupTransferDialog() override;

    bool isCancelled() const { return m_cancelFlag.load(); }

    /**
     * Files that could not be transferred (e.g. still open on the device). The
     * run continues past them rather than aborting, so this may be non-empty even
     * on an otherwise successful transfer.
     */
    QStringList failedFiles() const { return m_failedFiles; }

public slots:
    void onChunkProgress(qulonglong totalForCurrentFile);

private slots:
    void onCancelClicked();
    void onFinished();

private:
    struct TransferItem {
        QString source;
        QString destination;
        qulonglong size{0};
        QString displayName;
        DeviceEntry entry;   // remote is empty when nothing is known about it
    };

    static int progressCallback(void *ctx, uint32_t total);
    bool matchesExclude(const QString &path) const;

    bool buildBackupQueue(QList<TransferItem> &queue, QStringList &localDirsToCreate, QString &error);
    bool buildRestoreQueue(QList<TransferItem> &queue, QStringList &remoteDirsToCreate, QString &error);
    bool scanRemoteDir(const QString &remoteDir,
                       const QString &localDriveRoot,
                       const QString &relativePosixPath,
                       QList<TransferItem> &queue,
                       QStringList &localDirs,
                       QString &error);

    void runWorker();

    RFSV *m_fs;
    Mode m_mode;
    QStringList m_drives;
    QStringList m_excludePatterns;
    QSet<QString> m_skipFiles;   // upper-cased device paths to leave out
    QStringList m_failedFiles;   // files that errored; the run continues past them
    QString m_basePath;
    QByteArray m_codePage;
    QList<DeviceEntry> m_dirEntries;          // folders seen by a backup
    QHash<QString, DeviceEntry> m_manifest;   // by local path, for a restore

    QLabel *m_statusLabel;
    QProgressBar *m_overallBar;
    QProgressBar *m_fileBar;
    QPushButton *m_cancelBtn;
    QFutureWatcher<void> *m_watcher;

    std::atomic<bool> m_cancelFlag;
    qulonglong m_totalBytes;
    qulonglong m_doneBytes;
    qulonglong m_currentFileBytes;
    qulonglong m_currentFileTotal;
    int m_totalFiles;
    int m_doneFiles;
};
