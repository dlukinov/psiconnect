#pragma once

#include <QWidget>
#include <QList>
#include <QByteArray>

class ConnectionManager;
class RFSV;

QT_BEGIN_NAMESPACE
class QTreeWidget;
class QTreeWidgetItem;
class QPushButton;
class QLabel;
class QProgressBar;
class QComboBox;
QT_END_NAMESPACE

/**
 * File Manager page: browse the Psion file system and transfer files.
 * Uses the RFSV handle from PlpConnection to enumerate drives and files.
 */
class FileManagerWidget : public QWidget
{
    Q_OBJECT

public:
    explicit FileManagerWidget(ConnectionManager *cm, QWidget *parent = nullptr);

    void onDeviceConnected();
    void onDeviceDisconnected();

private slots:
    void refreshDrives();
    void onItemExpanded(QTreeWidgetItem *item);
    void onGetFile();
    void onPutFile();
    void onDeleteFile();
    void onReclaimSsd();
    void onCodePageChanged(int index);

private:
    void setupUi();

    /** Decode a raw device filename using the active profile's code page. */
    QString decodeDeviceName(const char *raw) const;
    /** Load the active profile's filename code page into the toolbar picker. */
    void syncCodePageFromProfile();
    void populateDrive(QTreeWidgetItem *driveItem, const QString &driveLetter);
    void populateDirectory(QTreeWidgetItem *parent, const QString &path);

    /** Expand to and select a remote directory path (e.g. to restore the upload
        destination after a refresh). No-op if the path no longer exists. */
    void selectRemoteDir(QString destDir);

    /**
     * Return the Psion remote directory to use as upload destination.
     * Derived from the currently selected tree item:
     *   - file item   → parent directory (everything before last '\')
     *   - dir item    → the directory path itself
     *   - drive item  → X:\ root
     *   - nothing     → empty (caller must pick a default and warn)
     */
    QString currentRemoteDir() const;

    /**
     * Check whether the named drive (single letter, e.g. 'M') is writable.
     * Returns false for ROM drives, ROM media type, or write-protected media.
     */
    bool isDriveWritable(char driveLetter) const;

    ConnectionManager *m_connectionManager;

    QTreeWidget  *m_tree;
    QPushButton  *m_refreshBtn;
    QPushButton  *m_getBtn;
    QPushButton  *m_putBtn;
    QPushButton  *m_deleteBtn;
    QPushButton  *m_reclaimBtn;
    QLabel       *m_statusLabel;
    QProgressBar *m_progressBar;
    QComboBox    *m_codePageCombo;
    QByteArray    m_codePage;   // QTextCodec name; empty = UTF-8 (default)
    // Transfer dialog exists separately to run async transfers
    void launchTransferDialog(RFSV *fs, const QStringList &sources, const QString &destDir);
};
