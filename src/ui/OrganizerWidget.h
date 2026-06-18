#pragma once

#include <QWidget>
#include <QList>
#include <QSet>
#include <QString>
#include "organizer/OrganizerEntry.h"
#include "organizer/OrganizerStore.h"

class ConnectionManager;
class QDate;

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

private:
    enum class SiboAgendaKind {
        Unknown,
        Series3t,
        Series3aLike
    };

    void setupUi();
    void refreshCalendarDayView();
    void loadFromStore();   // open the active profile's db and populate the models
    void saveToStore();     // persist the models + sync snapshot to the active profile's db
    OrganizerEntry *createDefaultEntry(OrganizerEntry::Type type, const QDate &day) const;
    void addEntryToModel(OrganizerModel *model, OrganizerEntry::Type type, bool useCalendarDate);
    void duplicateFromModelSelection(QTableView *view, OrganizerModel *model);
    void duplicateFromCalendarSelection();
    void deleteFromModelSelection(QTableView *view, OrganizerModel *model);
    void deleteFromCalendarSelection();
    bool removeFromSourceModels(OrganizerEntry *entry);
    QString discoverSiboAgendaPath() const;
    bool pushMergedSiboToDevice(const QString &remoteAgendaPath,
                                const QList<OrganizerEntry*> &contacts,
                                const QList<OrganizerEntry*> &appointments,
                                const QList<OrganizerEntry*> &todos);
    bool pushMergedEpocToDevice(const QList<OrganizerEntry*> &contacts,
                                const QList<OrganizerEntry*> &appointments,
                                const QList<OrganizerEntry*> &todos);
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
    QComboBox    *m_calendarAddTypeCombo;
    QLabel       *m_statusLabel;
    QProgressBar *m_progress;

    QList<OrganizerEntry*> m_calendarEntries;
    bool m_calendarDirty{false};
    SiboAgendaKind m_lastSiboAgendaKind{SiboAgendaKind::Unknown};

    // Identity keys of the entries pushed at the last successful sync, used to
    // distinguish a genuinely-new device entry from the stale copy of an entry
    // edited locally (whose identity key changed).
    QSet<QString> m_lastPushedKeys;

    // Per-profile local persistence (SQLite in the active profile's vault).
    OrganizerStore m_store;
};
