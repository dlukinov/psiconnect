#pragma once

#include <QWidget>
#include <QList>

class ConnectionManager;
class RFSV;

QT_BEGIN_NAMESPACE
class QTreeWidget;
class QTreeWidgetItem;
class QPushButton;
class QLabel;
class QProgressBar;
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

private:
    void setupUi();
    void populateDrive(QTreeWidgetItem *driveItem, const QString &driveLetter);
    void populateDirectory(QTreeWidgetItem *parent, const QString &path);

    ConnectionManager *m_connectionManager;

    QTreeWidget  *m_tree;
    QPushButton  *m_refreshBtn;
    QPushButton  *m_getBtn;
    QPushButton  *m_putBtn;
    QPushButton  *m_deleteBtn;
    QLabel       *m_statusLabel;
    QProgressBar *m_progressBar;
};
