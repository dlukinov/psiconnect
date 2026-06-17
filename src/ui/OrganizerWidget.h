#pragma once

#include <QWidget>
#include <QList>

class ConnectionManager;
class OrganizerEntry;

QT_BEGIN_NAMESPACE
class QTabWidget;
class QTableView;
class QComboBox;
class QPushButton;
class QLabel;
class QProgressBar;
class QCalendarWidget;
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
    void onCalendarDateChanged();
    void onNewEvent();
    void onDeleteSelected();

private:
    enum class SiboAgendaKind {
        Unknown,
        Series3t,
        Series3aLike
    };

    void setupUi();
    void refreshCalendarDayView();
    bool pushLocalAgendaToDevice();
    SiboAgendaKind expectedSiboAgendaKind() const;

    ConnectionManager *m_connectionManager;
    OrganizerModel    *m_contactsModel;
    OrganizerModel    *m_appointmentsModel;
    OrganizerModel    *m_todosModel;
    OrganizerModel    *m_calendarDayModel;

    QTabWidget   *m_tabs;
    QTableView   *m_contactsView;
    QTableView   *m_appointmentsView;
    QTableView   *m_todosView;
    QCalendarWidget *m_calendarWidget;
    QTableView   *m_calendarDayView;
    QPushButton  *m_syncBtn;
    QPushButton  *m_exportIcsBtn;
    QPushButton  *m_exportVcfBtn;
    QPushButton  *m_importBtn;
    QPushButton  *m_newEventBtn;
    QPushButton  *m_deleteBtn;
    QLabel       *m_statusLabel;
    QProgressBar *m_progress;

    QList<OrganizerEntry*> m_calendarEntries;
    bool m_calendarDirty{false};
    SiboAgendaKind m_lastSiboAgendaKind{SiboAgendaKind::Unknown};
};
