#pragma once

#include <QWidget>
#include <QList>
#include <QMap>
#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include "organizer/OrganizerEntry.h"
#include "organizer/OrganizerStore.h"

class ConnectionManager;
class PdaProfile;
class QDate;

QT_BEGIN_NAMESPACE
class QTabWidget;
class QTableView;
class QComboBox;
class QPushButton;
class QLabel;
class QProgressBar;
class QCalendarWidget;
class QFormLayout;
QT_END_NAMESPACE

class OrganizerModel;
class CalendarPanel;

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
    /** Show a profile's locally-stored organizer data without a connection. */
    void showProfile(PdaProfile *profile);

private slots:
    void onSyncOrganizer();
    void onExportIcs();
    void onExportVcf();
    void onImportIcs();
    void onImportVcf();
    void onManageTodoLists();   // create/rename to-do lists
    void onCalendarDateChanged();
    void onDataFileChanged();   // user picked a different \DAT\*.DBF as the contacts store

private:
    enum class SiboAgendaKind {
        Unknown,
        Series3t,
        Series3aLike
    };

    void setupUi();
    void refreshCalendarDayView();
    void recomputeCalendarFlags();   // mark which days carry which kinds of entries
    void loadFromStore();   // open the active profile's db and populate the models
    void saveToStore();     // persist the models + sync snapshot to the active profile's db
    void editEntry(OrganizerEntry *entry);   // open the full editor dialog
    bool editContactRecord(OrganizerEntry *entry);   // modal schema-adaptive contact editor
    QStringList discoverSiboDataFiles() const;  // \DAT\*.DBF across all device drives
    void populateDataFileCombo();               // fill the picker from the device + restore selection
    void populateDataFileComboOffline();        // fill the picker from stored data files (no device)
    void clearOrganizer(const QString &status); // empty all views + set a status message
    // Pull the selected Data file's current schema (and any device-only records)
    // from the device, so the table shows the file's real structure even if it
    // was never synced by this build. Read-only: never uploads. No-op offline.
    void refreshSelectedDataFileFromDevice();
    void updateContactDetail(int row);          // rebuild the stacked field/value panel
    QStringList currentContactColumnLabels() const;   // header labels of the contacts table
    void applyDeviceCodePage(const QByteArray &codecName);   // set + persist the SIBO code page
    void populateEncodingCombo();   // fill the toolbar device-encoding picker

    // Resizable, persisted table column layouts (per profile; per-DBF for contacts).
    void setupResizableColumns(QTableView *view);
    QString columnStateKey(QTableView *view) const;
    void saveColumnState(QTableView *view);
    void restoreColumnState(QTableView *view);
    void restoreAllColumnStates();
    // Apply (and optionally persist) the selected Data file's field schema to the
    // contacts table so it shows the file's actual columns.
    void applyContactsSchema(const QStringList &labels, const QVector<quint8> &types, bool persist);
    void loadContactsSchema();                  // restore the persisted schema for the selected file
    OrganizerEntry *createDefaultEntry(OrganizerEntry::Type type, const QDate &day) const;
    void addEntryToModel(OrganizerModel *model, OrganizerEntry::Type type, bool useCalendarDate);
    void duplicateFromModelSelection(QTableView *view, OrganizerModel *model);
    void duplicateFromCalendarSelection();
    void deleteFromModelSelection(QTableView *view, OrganizerModel *model);
    void deleteFromCalendarSelection();
    bool confirmDeletion(int count);   // confirm a (possibly multi-record) delete
    bool removeFromSourceModels(OrganizerEntry *entry);
    QString discoverSiboAgendaPath() const;
    bool pushMergedSiboToDevice(const QString &remoteAgendaPath,
                                const QString &remoteContactsPath,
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
    QComboBox    *m_dataFileCombo;   // chooses which \DAT\*.DBF backs the Contacts view
    QTableView   *m_contactsView;
    QFormLayout  *m_contactDetailForm{nullptr};   // stacked per-field editor for the selected record
    bool          m_suppressDetailRebuild{false}; // guard: don't rebuild while committing an edit

    // Debounced persistence of table column widths.
    class QTimer *m_columnSaveTimer{nullptr};
    QTableView   *m_columnSavePending{nullptr};
    bool          m_restoringColumns{false};      // guard: don't persist while restoring
    QTableView   *m_appointmentsView;
    QTableView   *m_todosView;
    CalendarPanel *m_calendarPanel;
    QTableView   *m_calendarDayView;
    QPushButton  *m_syncBtn;
    QPushButton  *m_exportIcsBtn;
    QPushButton  *m_exportVcfBtn;
    QPushButton  *m_importBtn;
    QPushButton  *m_importVcfBtn;
    QComboBox    *m_encodingCombo;   // device (SIBO) text code page
    QComboBox    *m_calendarAddTypeCombo;
    QLabel       *m_statusLabel;
    QProgressBar *m_progress;

    QList<OrganizerEntry*> m_calendarEntries;
    bool m_calendarDirty{false};

    // Device path of the \DAT\*.DBF currently used as the contacts store. Empty
    // until a device is connected and a file is discovered/selected. Contacts and
    // their sync tie are persisted per this path.
    QString m_selectedDataFile;

    // The profile whose stored data is currently shown (the connected profile, or
    // a profile being browsed offline). nullptr when nothing is selected.
    PdaProfile *m_currentProfile{nullptr};
    bool m_connected{false};   // a device is connected (enables sync/discovery)
    bool m_syncing{false};     // a sync is in progress (guards re-entrancy)
    bool m_bulkOp{false};      // a bulk op is running (suppresses per-change saves)
    SiboAgendaKind m_lastSiboAgendaKind{SiboAgendaKind::Unknown};

    // Identity key -> content fingerprint of each entry pushed at the last
    // successful sync. Acts as the base for the 3-way merge: it tells whether the
    // app side or the device side actually changed an entry, and distinguishes a
    // genuinely-new device entry from the stale copy of one edited locally.
    QHash<QString, QString> m_lastPushed;

    // Per-profile local persistence (SQLite in the active profile's vault).
    OrganizerStore m_store;

    // To-do list definitions (code -> name) from the last agenda sync, for the editor.
    QMap<quint8, QString> m_todoListNames;
};
