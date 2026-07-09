#pragma once

#include <QDialog>
#include <QFutureWatcher>
#include <atomic>

class RFSV;
class QProgressBar;
class QLabel;
class QPushButton;

class FileTransferDialog : public QDialog
{
    Q_OBJECT

public:
    FileTransferDialog(RFSV *fs, const QStringList &sources, const QString &destDir, QWidget *parent = nullptr);
    ~FileTransferDialog() override;

    bool isCancelled() const { return m_cancelFlag.load(); }

public slots:
    void onChunkProgress(qulonglong delta);
    void onStartFile(const QString &remoteName, qulonglong fileSize, int index);
    void onFileCompleted(const QString &remoteName);
    void showError(const QString &msg);

private slots:
    void onCancelClicked();
    void onTransferFinished();

private:
    enum FileAction { Skip, Replace, SkipAll, ReplaceAll, Cancel };
    
    void startTransfer();
    void transferWorker();
    FileAction checkFileExists(const QString &remotePath, const QString &localPath);

    RFSV *m_fs;
    QStringList m_sources;
    QString m_destDir;

    QProgressBar *m_overallBar;
    QProgressBar *m_fileBar;
    QLabel *m_statusLabel;
    QPushButton *m_cancelBtn;
    QFutureWatcher<void> *m_watcher;

    std::atomic<bool> m_cancelFlag;
    qulonglong m_totalBytes;
    qulonglong m_transferredBytes;
    qulonglong m_currentFileTransferred;
    qulonglong m_currentFileTotal;
    int m_totalFiles;
    int m_filesCompleted;
    FileAction m_fileActionOverride;  // For "Replace All" / "Skip All"
};
