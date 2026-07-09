#pragma once

#include <QDialog>
#include <QFutureWatcher>
#include <QByteArray>
#include <atomic>

class RFSV;
class QProgressBar;
class QLabel;
class QPushButton;

class GetTransferDialog : public QDialog
{
    Q_OBJECT

public:
    GetTransferDialog(RFSV *fs,
                      const QString &remoteSource,
                      const QString &localTarget,
                      bool isDirectory,
                      const QByteArray &codePage = QByteArray(),
                      QWidget *parent = nullptr);
    ~GetTransferDialog() override;

    bool isCancelled() const { return m_cancelFlag.load(); }

public slots:
    void onChunkProgress(qulonglong totalForCurrentFile);

private slots:
    void onCancelClicked();
    void onTransferFinished();

private:
    struct TransferItem {
        QString remote;
        QString local;
        qulonglong size{0};
        QString displayName;
    };

    static int cpCallbackBridge(void *ctx, uint32_t total);
    /** Decode a byte-exact (Latin-1) device name to Unicode via the code page. */
    QString displayNameOf(const QString &byteExactName) const;
    bool buildQueue(QList<TransferItem> &queue, QStringList &localDirs, QString &error);
    bool scanRemoteDir(const QString &remoteDir,
                       const QString &localDir,
                       const QString &displayPrefix,
                       QList<TransferItem> &queue,
                       QStringList &localDirs,
                       QString &error);
    void startTransfer();
    void transferWorker();

    RFSV *m_fs;
    QString m_remoteSource;
    QString m_localTarget;
    bool m_isDirectory;
    QByteArray m_codePage;   // QTextCodec name for decoding names (empty = Latin-1)

    QProgressBar *m_overallBar;
    QProgressBar *m_fileBar;
    QLabel *m_statusLabel;
    QPushButton *m_cancelBtn;
    QFutureWatcher<void> *m_watcher;

    std::atomic<bool> m_cancelFlag;
    qulonglong m_totalBytes;
    qulonglong m_transferredBytes;
    qulonglong m_currentFileTotal;
    qulonglong m_currentFileTransferred;
    int m_totalFiles;
    int m_filesCompleted;
};
