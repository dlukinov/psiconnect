#pragma once

#include <QWidget>

class ConnectionManager;

QT_BEGIN_NAMESPACE
class QTabWidget;
class QTableView;
class QComboBox;
class QPushButton;
class QLabel;
class QProgressBar;
QT_END_NAMESPACE

class OrganizerModel;

/**
 * Organizer page: sync, view, and edit Psion organizer data.
 * Supports both SIBO (Series 3) and EPOC (Series 5) formats.
 * Exports to iCalendar (.ics) and vCard (.vcf).
 */
class OrganizerWidget : public QWidget
{
    Q_OBJECT

public:
    explicit OrganizerWidget(ConnectionManager *cm, QWidget *parent = nullptr);

    void onDeviceConnected();
    void onDeviceDisconnected();

private slots:
    void onSyncOrganizer();
    void onExportIcs();
    void onExportVcf();
    void onImportIcs();

private:
    void setupUi();

    ConnectionManager *m_connectionManager;
    OrganizerModel    *m_contactsModel;
    OrganizerModel    *m_appointmentsModel;
    OrganizerModel    *m_todosModel;

    QTabWidget   *m_tabs;
    QTableView   *m_contactsView;
    QTableView   *m_appointmentsView;
    QTableView   *m_todosView;
    QPushButton  *m_syncBtn;
    QPushButton  *m_exportIcsBtn;
    QPushButton  *m_exportVcfBtn;
    QPushButton  *m_importBtn;
    QLabel       *m_statusLabel;
    QProgressBar *m_progress;
};
