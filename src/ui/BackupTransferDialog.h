#pragma once

#include <QDialog>
#include <QFutureWatcher>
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

    BackupTransferDialog(RFSV *fs,
                         Mode mode,
                         const QStringList &drives,
                         const QStringList &excludePatterns,
                         const QString &basePath,
                         QWidget *parent = nullptr);
    ~BackupTransferDialog() override;

    bool isCancelled() const { return m_cancelFlag.load(); }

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
    QString m_basePath;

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
