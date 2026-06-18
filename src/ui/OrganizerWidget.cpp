#include "OrganizerWidget.h"
#include "core/ConnectionManager.h"
#include "core/PlpConnection.h"
#include "core/OpenFileGuard.h"
#include "core/PdaProfile.h"
#include "organizer/OrganizerModel.h"
#include "organizer/OrganizerEntry.h"
#include "organizer/SiboParser.h"
#include "organizer/EpocParser.h"
#include "organizer/VCalExporter.h"

#include "rfsv.h"
#include "rpcs.h"
#include "Enum.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QCalendarWidget>
#include <QComboBox>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableView>
#include <QVBoxLayout>
#include <QHeaderView>
#include <QMap>
#include <QSet>

static OrganizerEntry *cloneOrganizerEntry(const OrganizerEntry *src)
{
    if (!src) return nullptr;

    OrganizerEntry *dst = nullptr;
    switch (src->type()) {
    case OrganizerEntry::Type::Contact:
        dst = new ContactEntry();
        break;
    case OrganizerEntry::Type::Appointment:
        dst = new AppointmentEntry();
        break;
    case OrganizerEntry::Type::Anniversary:
        dst = new AnniversaryEntry();
        break;
    case OrganizerEntry::Type::Todo:
        dst = new TodoEntry();
        break;
    default:
        return nullptr;
    }

    dst->setSummary(src->summary());
    dst->setDescription(src->description());
    dst->setStartDateTime(src->startDateTime());
    dst->setEndDateTime(src->endDateTime());

    const QVariantMap fields = src->fields();
    for (auto it = fields.constBegin(); it != fields.constEnd(); ++it)
        dst->setField(it.key(), it.value());

    return dst;
}

static QString canonicalDateTime(const QDateTime &dt)
{
    if (!dt.isValid()) return QStringLiteral("-");
    // Minute precision only: the SIBO agenda format stores minutes, so anything
    // finer would flag phantom conflicts after a download/upload round-trip.
    return dt.toUTC().toString(QStringLiteral("yyyy-MM-ddThh:mm"));
}

static QString normalizedText(const QString &s)
{
    return s.simplified().toLower();
}

static QString entryIdentityKey(const OrganizerEntry *e)
{
    if (!e) return QStringLiteral("null");

    switch (e->type()) {
    case OrganizerEntry::Type::Contact: {
        const QString first = normalizedText(e->field(QStringLiteral("firstName")).toString());
        const QString last = normalizedText(e->field(QStringLiteral("lastName")).toString());
        const QString phone = normalizedText(e->field(QStringLiteral("phone")).toString());
        const QString email = normalizedText(e->field(QStringLiteral("email")).toString());
        return QStringLiteral("contact|%1|%2|%3|%4")
            .arg(last, first, phone, email);
    }
    case OrganizerEntry::Type::Todo:
        return QStringLiteral("todo|%1|%2")
            .arg(normalizedText(e->summary()), e->startDateTime().date().toString(Qt::ISODate));
    case OrganizerEntry::Type::Appointment:
    case OrganizerEntry::Type::Anniversary:
        return QStringLiteral("event|%1|%2")
            .arg(normalizedText(e->summary()), e->startDateTime().date().toString(Qt::ISODate));
    default:
        return QStringLiteral("%1|%2")
            .arg(OrganizerEntry::typeToString(e->type()), normalizedText(e->summary()));
    }
}

static QString entryPayloadFingerprint(const OrganizerEntry *e)
{
    if (!e) return QStringLiteral("null");

    QStringList parts;
    parts << OrganizerEntry::typeToString(e->type())
          << normalizedText(e->summary())
          << normalizedText(e->description())
          << canonicalDateTime(e->startDateTime())
          << canonicalDateTime(e->endDateTime());

    const QVariantMap fields = e->fields();
    for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
        // Skip internal SIBO/DBF format metadata (entry codes, styles, attribute
        // bytes, raw record bytes, etc.). These are regenerated on every
        // round-trip and would otherwise make an unchanged entry look modified.
        if (it.key().startsWith(QLatin1String("sibo"), Qt::CaseInsensitive))
            continue;

        QString value;
        const QVariant v = it.value();
        if (v.type() == QVariant::DateTime) {
            value = canonicalDateTime(v.toDateTime());
        } else {
            value = v.toString();
        }
        parts << (it.key() + QLatin1Char('=') + value);
    }

    return parts.join(QStringLiteral("|"));
}

static QString entryToText(const OrganizerEntry *e)
{
    if (!e) return QStringLiteral("(null)");

    QString t;
    t += QObject::tr("Type: %1\n").arg(OrganizerEntry::typeToString(e->type()));
    t += QObject::tr("Summary: %1\n").arg(e->summary());
    t += QObject::tr("Start: %1\n").arg(e->startDateTime().isValid()
                                          ? e->startDateTime().toString(Qt::ISODate)
                                          : QObject::tr("(none)"));
    t += QObject::tr("End: %1\n").arg(e->endDateTime().isValid()
                                        ? e->endDateTime().toString(Qt::ISODate)
                                        : QObject::tr("(none)"));
    t += QObject::tr("Description: %1\n").arg(e->description());

    const QVariantMap fields = e->fields();
    if (!fields.isEmpty()) {
        t += QObject::tr("Fields:\n");
        for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
            t += QStringLiteral("  %1 = %2\n").arg(it.key(), it.value().toString());
        }
    }

    return t;
}

enum class ConflictChoice {
    Local,
    Device,
    Cancel
};

static ConflictChoice askConflictChoice(QWidget *parent,
                                        const QString &groupName,
                                        const OrganizerEntry *local,
                                        const OrganizerEntry *device)
{
    QMessageBox box(parent);
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle(QObject::tr("Sync Conflict"));
    box.setText(QObject::tr("A conflicting %1 record was found.").arg(groupName));
    box.setInformativeText(QObject::tr("Choose which version to keep on both app and device."));
    box.setDetailedText(QObject::tr("Local:\n%1\n\nDevice:\n%2")
                            .arg(entryToText(local), entryToText(device)));

    QPushButton *useLocal = box.addButton(QObject::tr("Use App Version"), QMessageBox::AcceptRole);
    QPushButton *useDevice = box.addButton(QObject::tr("Use Device Version"), QMessageBox::ActionRole);
    QPushButton *cancel = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(useLocal);
    box.exec();

    if (box.clickedButton() == useLocal) return ConflictChoice::Local;
    if (box.clickedButton() == useDevice) return ConflictChoice::Device;
    Q_UNUSED(cancel);
    return ConflictChoice::Cancel;
}

struct MergeStats {
    int conflictCount{0};
    int chosenLocal{0};
    int chosenDevice{0};
};

static QList<OrganizerEntry*> cloneEntries(const QList<OrganizerEntry*> &src)
{
    QList<OrganizerEntry*> out;
    out.reserve(src.size());
    for (const OrganizerEntry *e : src) {
        OrganizerEntry *c = cloneOrganizerEntry(e);
        if (c) out.append(c);
    }
    return out;
}

static bool mergeEntryLists(QWidget *parent,
                            const QString &groupName,
                            const QList<OrganizerEntry*> &localEntries,
                            const QList<OrganizerEntry*> &deviceEntries,
                            const QSet<QString> &lastPushedKeys,
                            QList<OrganizerEntry*> *mergedOut,
                            MergeStats *statsOut)
{
    if (!mergedOut || !statsOut) return false;

    mergedOut->clear();
    *statsOut = MergeStats{};

    QMap<QString, QList<OrganizerEntry*>> localByKey;
    QMap<QString, QList<OrganizerEntry*>> deviceByKey;

    for (OrganizerEntry *e : localEntries) {
        localByKey[entryIdentityKey(e)].append(e);
    }
    for (OrganizerEntry *e : deviceEntries) {
        deviceByKey[entryIdentityKey(e)].append(e);
    }

    QSet<QString> allKeys;
    for (auto it = localByKey.constBegin(); it != localByKey.constEnd(); ++it) allKeys.insert(it.key());
    for (auto it = deviceByKey.constBegin(); it != deviceByKey.constEnd(); ++it) allKeys.insert(it.key());

    for (const QString &key : allKeys) {
        QList<OrganizerEntry*> localGroup = localByKey.value(key);
        QList<OrganizerEntry*> deviceGroup = deviceByKey.value(key);

        const int pairCount = qMin(localGroup.size(), deviceGroup.size());
        for (int i = 0; i < pairCount; ++i) {
            OrganizerEntry *local = localGroup.at(i);
            OrganizerEntry *device = deviceGroup.at(i);

            if (entryPayloadFingerprint(local) == entryPayloadFingerprint(device)) {
                mergedOut->append(local);
                continue;
            }

            // Same identity, different content. If we pushed this entry last
            // sync, the device copy is our old version and the local copy carries
            // the user's edit — the app wins silently, no conflict prompt. Only a
            // genuinely independent same-key entry (never pushed) is a conflict.
            if (lastPushedKeys.contains(key)) {
                statsOut->chosenLocal++;
                mergedOut->append(local);
                continue;
            }

            statsOut->conflictCount++;
            const ConflictChoice choice = askConflictChoice(parent, groupName, local, device);
            if (choice == ConflictChoice::Cancel) {
                return false;
            }
            if (choice == ConflictChoice::Local) {
                statsOut->chosenLocal++;
                mergedOut->append(local);
            } else {
                statsOut->chosenDevice++;
                mergedOut->append(device);
            }
        }

        for (int i = pairCount; i < localGroup.size(); ++i)
            mergedOut->append(localGroup.at(i));
        for (int i = pairCount; i < deviceGroup.size(); ++i) {
            OrganizerEntry *device = deviceGroup.at(i);
            // A device-only entry whose identity we already pushed last sync is
            // the stale original of an app entry that was since edited (editing
            // its date/summary changes the identity key, so it no longer pairs
            // with the device copy). Drop it so the edit updates in place instead
            // of re-importing the old record as a duplicate.
            if (lastPushedKeys.contains(key))
                continue;
            mergedOut->append(device);
        }
    }

    return true;
}

OrganizerWidget::OrganizerWidget(ConnectionManager *cm, QWidget *parent)
    : QWidget(parent)
    , m_connectionManager(cm)
    , m_contactsModel(new OrganizerModel(OrganizerModel::Contacts, this))
    , m_appointmentsModel(new OrganizerModel(this))
    , m_todosModel(new OrganizerModel(OrganizerModel::Todos, this))
    , m_calendarDayModel(new OrganizerModel(this))
{
    setupUi();
    onDeviceDisconnected();
}

void OrganizerWidget::setupUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);

    auto *globalToolbar = new QHBoxLayout;
    m_syncBtn      = new QPushButton(tr("Sync"), this);
    m_exportIcsBtn = new QPushButton(tr("Export .ics"), this);
    m_exportVcfBtn = new QPushButton(tr("Export .vcf"), this);
    m_importBtn    = new QPushButton(tr("Import .ics"), this);

    globalToolbar->addWidget(m_syncBtn);
    globalToolbar->addWidget(m_exportIcsBtn);
    globalToolbar->addWidget(m_exportVcfBtn);
    globalToolbar->addWidget(m_importBtn);
    globalToolbar->addStretch();

    m_tabs = new QTabWidget(this);

    auto *contactsPage = new QWidget(this);
    auto *contactsLayout = new QVBoxLayout(contactsPage);
    contactsLayout->setContentsMargins(0, 0, 0, 0);
    auto *contactsToolbar = new QHBoxLayout;
    auto *contactsAddBtn = new QPushButton(tr("Add"), contactsPage);
    auto *contactsDeleteBtn = new QPushButton(tr("Delete"), contactsPage);
    auto *contactsDuplicateBtn = new QPushButton(tr("Duplicate"), contactsPage);
    contactsToolbar->addWidget(contactsAddBtn);
    contactsToolbar->addWidget(contactsDeleteBtn);
    contactsToolbar->addWidget(contactsDuplicateBtn);
    contactsToolbar->addStretch();

    m_contactsView = new QTableView(contactsPage);
    m_contactsView->setModel(m_contactsModel);
    m_contactsView->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_contactsView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_contactsView->setEditTriggers(QAbstractItemView::DoubleClicked
                                    | QAbstractItemView::EditKeyPressed
                                    | QAbstractItemView::SelectedClicked);
    contactsLayout->addLayout(contactsToolbar);
    contactsLayout->addWidget(m_contactsView, 1);
    m_tabs->addTab(contactsPage, tr("Contacts"));

    auto *appointmentsPage = new QWidget(this);
    auto *appointmentsLayout = new QVBoxLayout(appointmentsPage);
    appointmentsLayout->setContentsMargins(0, 0, 0, 0);
    auto *appointmentsToolbar = new QHBoxLayout;
    auto *appointmentsAddBtn = new QPushButton(tr("Add"), appointmentsPage);
    auto *appointmentsDeleteBtn = new QPushButton(tr("Delete"), appointmentsPage);
    auto *appointmentsDuplicateBtn = new QPushButton(tr("Duplicate"), appointmentsPage);
    appointmentsToolbar->addWidget(appointmentsAddBtn);
    appointmentsToolbar->addWidget(appointmentsDeleteBtn);
    appointmentsToolbar->addWidget(appointmentsDuplicateBtn);
    appointmentsToolbar->addStretch();

    m_appointmentsView = new QTableView(appointmentsPage);
    m_appointmentsView->setModel(m_appointmentsModel);
    m_appointmentsView->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_appointmentsView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_appointmentsView->setEditTriggers(QAbstractItemView::DoubleClicked
                                        | QAbstractItemView::EditKeyPressed
                                        | QAbstractItemView::SelectedClicked);
    appointmentsLayout->addLayout(appointmentsToolbar);
    appointmentsLayout->addWidget(m_appointmentsView, 1);
    m_tabs->addTab(appointmentsPage, tr("Appointments"));

    auto *todosPage = new QWidget(this);
    auto *todosLayout = new QVBoxLayout(todosPage);
    todosLayout->setContentsMargins(0, 0, 0, 0);
    auto *todosToolbar = new QHBoxLayout;
    auto *todosAddBtn = new QPushButton(tr("Add"), todosPage);
    auto *todosDeleteBtn = new QPushButton(tr("Delete"), todosPage);
    auto *todosDuplicateBtn = new QPushButton(tr("Duplicate"), todosPage);
    todosToolbar->addWidget(todosAddBtn);
    todosToolbar->addWidget(todosDeleteBtn);
    todosToolbar->addWidget(todosDuplicateBtn);
    todosToolbar->addStretch();

    m_todosView = new QTableView(todosPage);
    m_todosView->setModel(m_todosModel);
    m_todosView->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_todosView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_todosView->setEditTriggers(QAbstractItemView::DoubleClicked
                                 | QAbstractItemView::EditKeyPressed
                                 | QAbstractItemView::SelectedClicked);
    todosLayout->addLayout(todosToolbar);
    todosLayout->addWidget(m_todosView, 1);
    m_tabs->addTab(todosPage, tr("To-Do"));

    auto *calendarPage = new QWidget(this);
    auto *calendarLayout = new QVBoxLayout(calendarPage);
    calendarLayout->setContentsMargins(0, 0, 0, 0);

    auto *calendarToolbar = new QHBoxLayout;
    auto *calendarAddBtn = new QPushButton(tr("Add"), calendarPage);
    auto *calendarDeleteBtn = new QPushButton(tr("Delete"), calendarPage);
    auto *calendarDuplicateBtn = new QPushButton(tr("Duplicate"), calendarPage);
    m_calendarAddTypeCombo = new QComboBox(calendarPage);
    m_calendarAddTypeCombo->addItem(tr("Appointment"), static_cast<int>(OrganizerEntry::Type::Appointment));
    m_calendarAddTypeCombo->addItem(tr("Todo"), static_cast<int>(OrganizerEntry::Type::Todo));
    m_calendarAddTypeCombo->addItem(tr("Anniversary"), static_cast<int>(OrganizerEntry::Type::Anniversary));
    calendarToolbar->addWidget(new QLabel(tr("New entry type:"), calendarPage));
    calendarToolbar->addWidget(m_calendarAddTypeCombo);
    calendarToolbar->addWidget(calendarAddBtn);
    calendarToolbar->addWidget(calendarDeleteBtn);
    calendarToolbar->addWidget(calendarDuplicateBtn);
    calendarToolbar->addStretch();

    m_calendarWidget = new QCalendarWidget(calendarPage);
    m_calendarDayView = new QTableView(calendarPage);
    m_calendarDayView->setModel(m_calendarDayModel);
    m_calendarDayView->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_calendarDayView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_calendarDayView->setEditTriggers(QAbstractItemView::DoubleClicked
                                       | QAbstractItemView::EditKeyPressed
                                       | QAbstractItemView::SelectedClicked);
    calendarLayout->addLayout(calendarToolbar);
    calendarLayout->addWidget(m_calendarWidget);
    calendarLayout->addWidget(m_calendarDayView, 1);
    m_tabs->addTab(calendarPage, tr("Calendar"));

    m_statusLabel = new QLabel(this);
    m_progress    = new QProgressBar(this);
    m_progress->setVisible(false);
    m_progress->setRange(0, 100);

    root->addLayout(globalToolbar);
    root->addWidget(m_tabs, 1);
    root->addWidget(m_statusLabel);
    root->addWidget(m_progress);

    connect(m_syncBtn,      &QPushButton::clicked, this, &OrganizerWidget::onSyncOrganizer);
    connect(m_exportIcsBtn, &QPushButton::clicked, this, &OrganizerWidget::onExportIcs);
    connect(m_exportVcfBtn, &QPushButton::clicked, this, &OrganizerWidget::onExportVcf);
    connect(m_importBtn,    &QPushButton::clicked, this, &OrganizerWidget::onImportIcs);

    connect(contactsAddBtn, &QPushButton::clicked, this, [this]() {
        addEntryToModel(m_contactsModel, OrganizerEntry::Type::Contact, false);
    });
    connect(contactsDeleteBtn, &QPushButton::clicked, this, [this]() {
        deleteFromModelSelection(m_contactsView, m_contactsModel);
    });
    connect(contactsDuplicateBtn, &QPushButton::clicked, this, [this]() {
        duplicateFromModelSelection(m_contactsView, m_contactsModel);
    });

    connect(appointmentsAddBtn, &QPushButton::clicked, this, [this]() {
        addEntryToModel(m_appointmentsModel, OrganizerEntry::Type::Appointment, true);
    });
    connect(appointmentsDeleteBtn, &QPushButton::clicked, this, [this]() {
        deleteFromModelSelection(m_appointmentsView, m_appointmentsModel);
    });
    connect(appointmentsDuplicateBtn, &QPushButton::clicked, this, [this]() {
        duplicateFromModelSelection(m_appointmentsView, m_appointmentsModel);
    });

    connect(todosAddBtn, &QPushButton::clicked, this, [this]() {
        addEntryToModel(m_todosModel, OrganizerEntry::Type::Todo, false);
    });
    connect(todosDeleteBtn, &QPushButton::clicked, this, [this]() {
        deleteFromModelSelection(m_todosView, m_todosModel);
    });
    connect(todosDuplicateBtn, &QPushButton::clicked, this, [this]() {
        duplicateFromModelSelection(m_todosView, m_todosModel);
    });

    connect(calendarAddBtn, &QPushButton::clicked, this, [this]() {
        const OrganizerEntry::Type type = static_cast<OrganizerEntry::Type>(
            m_calendarAddTypeCombo->currentData().toInt());
        if (type == OrganizerEntry::Type::Todo) {
            addEntryToModel(m_todosModel, OrganizerEntry::Type::Todo, false);
        } else {
            addEntryToModel(m_appointmentsModel, type, true);
        }
    });
    connect(calendarDeleteBtn, &QPushButton::clicked, this, [this]() {
        deleteFromCalendarSelection();
    });
    connect(calendarDuplicateBtn, &QPushButton::clicked, this, [this]() {
        duplicateFromCalendarSelection();
    });

    connect(m_calendarWidget, &QCalendarWidget::selectionChanged,
            this, &OrganizerWidget::onCalendarDateChanged);

    // Any local change marks the calendar dirty and persists to the profile's db.
    auto onChange = [this]() {
        m_calendarDirty = true;
        saveToStore();
    };
    for (OrganizerModel *m : { m_contactsModel, m_appointmentsModel, m_todosModel }) {
        connect(m, &QAbstractItemModel::dataChanged, this,
                [onChange](const QModelIndex &, const QModelIndex &, const QVector<int> &) { onChange(); });
        connect(m, &QAbstractItemModel::rowsInserted, this,
                [onChange](const QModelIndex &, int, int) { onChange(); });
        connect(m, &QAbstractItemModel::rowsRemoved, this,
                [onChange](const QModelIndex &, int, int) { onChange(); });
    }
}

void OrganizerWidget::loadFromStore()
{
    auto *profile = m_connectionManager ? m_connectionManager->activeProfile() : nullptr;
    if (!profile || profile->vaultPath().isEmpty()) return;

    const QString dbPath = QDir(profile->vaultPath()).filePath(QStringLiteral("organizer.db"));
    if (!m_store.open(dbPath)) {
        qWarning() << "OrganizerWidget: could not open store" << dbPath << ":" << m_store.errorString();
        return;
    }

    QList<OrganizerEntry*> contacts, appointments, todos;
    for (OrganizerEntry *e : m_store.loadEntries()) {
        if (!e) continue;
        switch (e->type()) {
        case OrganizerEntry::Type::Contact:     contacts.append(e);     break;
        case OrganizerEntry::Type::Appointment:
        case OrganizerEntry::Type::Anniversary: appointments.append(e); break;
        case OrganizerEntry::Type::Todo:        todos.append(e);        break;
        default: break;
        }
    }

    m_contactsModel->setEntries(contacts);
    m_appointmentsModel->setEntries(appointments);
    m_todosModel->setEntries(todos);
    m_calendarEntries = appointments;
    for (OrganizerEntry *t : todos) m_calendarEntries.append(t);
    refreshCalendarDayView();

    m_lastPushedKeys = m_store.loadSyncKeys();
}

void OrganizerWidget::saveToStore()
{
    if (!m_store.isOpen()) return;
    QList<OrganizerEntry*> all = m_contactsModel->entries();
    all += m_appointmentsModel->entries();
    all += m_todosModel->entries();
    if (!m_store.saveEntries(all))
        qWarning() << "OrganizerWidget: save failed:" << m_store.errorString();
    m_store.saveSyncKeys(m_lastPushedKeys);
}

void OrganizerWidget::onDeviceConnected()
{
    m_syncBtn->setEnabled(true);
    loadFromStore();   // show this device's locally-stored data immediately
    auto *profile = m_connectionManager ? m_connectionManager->activeProfile() : nullptr;
    m_statusLabel->setText(profile
        ? tr("Connected to %1. Press 'Sync' to synchronize organizer data.").arg(profile->name())
        : tr("Connected. Press 'Sync' to synchronize organizer data."));
}

void OrganizerWidget::onDeviceDisconnected()
{
    saveToStore();     // persist before tearing down
    m_store.close();
    m_syncBtn->setEnabled(false);
    m_contactsModel->clear();
    m_appointmentsModel->clear();
    m_todosModel->clear();
    m_calendarDayModel->clear();
    m_calendarEntries.clear();
    m_calendarDirty = false;
    m_lastSiboAgendaKind = SiboAgendaKind::Unknown;
    m_lastPushedKeys.clear();
    m_statusLabel->setText(tr("Not connected."));
}

void OrganizerWidget::onSyncOrganizer()
{
    auto *conn = m_connectionManager ? m_connectionManager->connection() : nullptr;
    RFSV *fs = conn ? conn->rfsvHandle() : nullptr;
    if (!fs) return;

    auto *profile = m_connectionManager->activeProfile();
    if (!profile) return;

    const bool isSibo = (profile->platform() == PsionPlatform::SIBO);

    // SIBO Agenda documents live in the \AGN directory with a .AGN extension and
    // are user-named, so the file must be discovered rather than assumed. (The
    // \DAT\*.DBF convention is for the Data app's contacts database, not Agenda.)
    QString siboAgendaRemote;
    if (isSibo) {
        siboAgendaRemote = discoverSiboAgendaPath();
        if (siboAgendaRemote.isEmpty()) {
            QMessageBox::warning(this,
                                 tr("Organizer Sync"),
                                 tr("No Agenda (.AGN) file was found in \\AGN on the device.\n"
                                    "Open the Agenda app on the Psion at least once to create one, "
                                    "then try again."));
            m_statusLabel->setText(tr("No Agenda file found on device."));
            return;
        }
    }

    QStringList relevantFiles;
    if (isSibo) {
        relevantFiles << siboAgendaRemote
                      << QStringLiteral("M:\\DAT\\DATA.DBF");
    } else {
        relevantFiles << QStringLiteral("C:\\System\\Data\\Calendar")
                      << QStringLiteral("C:\\System\\Data\\Contacts.cdb");
    }

    QString preflightError;
    if (!OpenFileGuard::promptAndClose(this,
                                       conn,
                                       tr("Organizer Sync"),
                                       relevantFiles,
                                       &preflightError)) {
        if (!preflightError.isEmpty()) m_statusLabel->setText(preflightError);
        return;
    }

    const QString tmpDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation)
                           + QLatin1String("/psiconnect-sync");
    QDir().mkpath(tmpDir);

    m_progress->setVisible(true);
    m_progress->setValue(5);
    m_statusLabel->setText(tr("Downloading organizer files…"));

    QList<QPair<QString, QString>> filesToSync;
    if (isSibo) {
        // The local temp file keeps the AGENDA.DBF name so SiboParser's
        // filename-based dispatch routes it to the agenda parser; only the
        // remote source path differs per device.
        filesToSync = {
            { QStringLiteral("M:\\DAT\\DATA.DBF"), tmpDir + QLatin1String("/DATA.DBF")   },
            { siboAgendaRemote,                    tmpDir + QLatin1String("/AGENDA.DBF") },
        };
    } else {
        filesToSync = {
            { QStringLiteral("C:\\System\\Data\\Contacts.cdb"), tmpDir + QLatin1String("/Contacts.cdb") },
            { QStringLiteral("C:\\System\\Data\\Calendar"),     tmpDir + QLatin1String("/Calendar") },
        };
    }

    QList<OrganizerEntry*> deviceContacts;
    QList<OrganizerEntry*> deviceAppointments;
    QList<OrganizerEntry*> deviceTodos;

    for (int i = 0; i < filesToSync.size(); ++i) {
        const QString remote = filesToSync.at(i).first;
        const QString local = filesToSync.at(i).second;
        const QByteArray remotePath = remote.toLocal8Bit();
        const QByteArray localPath = local.toLocal8Bit();

        auto copyErr = fs->copyFromPsion(remotePath.constData(),
                                         localPath.constData(),
                                         nullptr,
                                         nullptr);

        // E_PSI_FILE_LOCKED (-40) means the file is still open on the device —
        // the preflight guard missed it. Run the close flow for this file and
        // retry once instead of surfacing a raw error code.
        if (copyErr == RFSV::E_PSI_FILE_LOCKED) {
            // Best effort: ask the device to close the owning app for us. This
            // only works when the SIBO RPCS service is available; on devices
            // without it every RPCS call returns E_PSI_FILE_DISC and this is a
            // no-op, so we fall through to the manual retry below.
            QString lockError;
            if (!OpenFileGuard::promptAndClose(this, conn, tr("Organizer Sync"),
                                               QStringList{remote}, &lockError)) {
                m_progress->setVisible(false);
                m_statusLabel->setText(lockError.isEmpty()
                                       ? tr("Sync canceled: %1 is open on the device.").arg(remote)
                                       : lockError);
                return;
            }
            copyErr = fs->copyFromPsion(remotePath.constData(),
                                        localPath.constData(),
                                        nullptr,
                                        nullptr);

            // Still locked — the device can't close it for us. Ask the user to
            // close the app on the Psion itself and retry, rather than aborting.
            while (copyErr == RFSV::E_PSI_FILE_LOCKED) {
                m_statusLabel->setText(tr("%1 is open on the device.").arg(remote));
                const int ans = QMessageBox::warning(this, tr("Organizer Sync"),
                    tr("%1 is open on the device and could not be closed automatically.\n\n"
                       "Close the app using it on the Psion (its data file is shown in the "
                       "app's title), then choose Retry.").arg(remote),
                    QMessageBox::Retry | QMessageBox::Cancel, QMessageBox::Retry);
                if (ans != QMessageBox::Retry) {
                    m_progress->setVisible(false);
                    m_statusLabel->setText(tr("Sync canceled: %1 is open on the device.").arg(remote));
                    return;
                }
                copyErr = fs->copyFromPsion(remotePath.constData(),
                                            localPath.constData(),
                                            nullptr,
                                            nullptr);
            }
        }

        // E_PSI_FILE_NXIST (-33): the file simply doesn't exist on the device
        // (never created, or deleted by the user). That's not a sync failure —
        // treat it as "no data of this kind on the device" and carry on. Drop any
        // stale local copy so it can't be reused as a writeback template.
        if (copyErr == RFSV::E_PSI_FILE_NXIST) {
            QFile::remove(local);
            m_progress->setValue(25 + i * 20);
            continue;
        }

        if (static_cast<int>(copyErr) != 0) {
            m_progress->setVisible(false);
            const QString detail = (copyErr == RFSV::E_PSI_FILE_LOCKED)
                ? tr("%1 is still open on the device. Close the app holding it and try again.").arg(remote)
                : tr("Failed to download %1 (error %2)").arg(remote).arg(static_cast<int>(copyErr));
            m_statusLabel->setText(detail);
            QMessageBox::warning(this, tr("Sync Failed"), detail);
            return;
        }

        if (isSibo) {
            SiboParser parser;
            const QList<OrganizerEntry*> entries = parser.parse(local);
            if (local.endsWith(QLatin1String("AGENDA.DBF"))) {
                switch (parser.detectedAgendaVariant()) {
                case SiboParser::AgendaVariant::Series3t:
                    m_lastSiboAgendaKind = SiboAgendaKind::Series3t;
                    break;
                case SiboParser::AgendaVariant::Series3aLike:
                    m_lastSiboAgendaKind = SiboAgendaKind::Series3aLike;
                    break;
                default:
                    break;
                }
            }

            for (OrganizerEntry *parsed : entries) {
                OrganizerEntry *e = cloneOrganizerEntry(parsed);
                if (!e) continue;
                switch (e->type()) {
                case OrganizerEntry::Type::Contact:     deviceContacts.append(e);      break;
                case OrganizerEntry::Type::Appointment:
                case OrganizerEntry::Type::Anniversary: deviceAppointments.append(e);  break;
                case OrganizerEntry::Type::Todo:        deviceTodos.append(e);         break;
                default: break;
                }
            }
        } else {
            EpocParser parser;
            const QList<OrganizerEntry*> entries = parser.parse(local);
            for (OrganizerEntry *parsed : entries) {
                OrganizerEntry *e = cloneOrganizerEntry(parsed);
                if (!e) continue;
                switch (e->type()) {
                case OrganizerEntry::Type::Contact:     deviceContacts.append(e);      break;
                case OrganizerEntry::Type::Appointment:
                case OrganizerEntry::Type::Anniversary: deviceAppointments.append(e);  break;
                case OrganizerEntry::Type::Todo:        deviceTodos.append(e);         break;
                default: break;
                }
            }
        }

        m_progress->setValue(25 + i * 20);
    }

    const QList<OrganizerEntry*> localContacts = cloneEntries(m_contactsModel->entries());
    const QList<OrganizerEntry*> localAppointments = cloneEntries(m_appointmentsModel->entries());
    const QList<OrganizerEntry*> localTodos = cloneEntries(m_todosModel->entries());

    qWarning().noquote() << "[OrganizerSync] device: contacts=" << deviceContacts.size()
                         << "appts=" << deviceAppointments.size()
                         << "todos=" << deviceTodos.size()
                         << "| local: contacts=" << localContacts.size()
                         << "appts=" << localAppointments.size()
                         << "todos=" << localTodos.size();

    MergeStats contactStats;
    MergeStats appointmentStats;
    MergeStats todoStats;

    QList<OrganizerEntry*> mergedContacts;
    QList<OrganizerEntry*> mergedAppointments;
    QList<OrganizerEntry*> mergedTodos;

    m_statusLabel->setText(tr("Merging organizer data…"));
    if (!mergeEntryLists(this,
                         tr("contact"),
                         localContacts,
                         deviceContacts,
                         m_lastPushedKeys,
                         &mergedContacts,
                         &contactStats)
        || !mergeEntryLists(this,
                            tr("appointment"),
                            localAppointments,
                            deviceAppointments,
                            m_lastPushedKeys,
                            &mergedAppointments,
                            &appointmentStats)
        || !mergeEntryLists(this,
                            tr("todo"),
                            localTodos,
                            deviceTodos,
                            m_lastPushedKeys,
                            &mergedTodos,
                            &todoStats)) {
        m_progress->setVisible(false);
        m_statusLabel->setText(tr("Sync canceled during conflict resolution."));
        return;
    }

    qWarning().noquote() << "[OrganizerSync] merged: contacts=" << mergedContacts.size()
                         << "appts=" << mergedAppointments.size()
                         << "todos=" << mergedTodos.size();

    m_progress->setValue(75);

    if (isSibo) {
        m_statusLabel->setText(tr("Uploading merged organizer data to device…"));
        if (!pushMergedSiboToDevice(siboAgendaRemote, mergedContacts, mergedAppointments, mergedTodos)) {
            m_progress->setVisible(false);
            return;
        }
    } else {
        m_statusLabel->setText(tr("Uploading merged organizer data to device…"));
        if (!pushMergedEpocToDevice(mergedContacts, mergedAppointments, mergedTodos)) {
            m_progress->setVisible(false);
            return;
        }
    }

    // Remember what we just pushed so the next sync can tell a genuinely-new
    // device entry from the stale copy of an entry that was edited here.
    m_lastPushedKeys.clear();
    for (OrganizerEntry *e : mergedContacts)     m_lastPushedKeys.insert(entryIdentityKey(e));
    for (OrganizerEntry *e : mergedAppointments) m_lastPushedKeys.insert(entryIdentityKey(e));
    for (OrganizerEntry *e : mergedTodos)        m_lastPushedKeys.insert(entryIdentityKey(e));

    m_contactsModel->setEntries(mergedContacts);
    m_appointmentsModel->setEntries(mergedAppointments);
    m_todosModel->setEntries(mergedTodos);

    m_calendarEntries = mergedAppointments;
    for (OrganizerEntry *todo : mergedTodos)
        m_calendarEntries.append(todo);

    refreshCalendarDayView();
    m_calendarDirty = false;

    saveToStore();   // persist the merged result + new sync snapshot locally

    const int totalConflicts = contactStats.conflictCount
                               + appointmentStats.conflictCount
                               + todoStats.conflictCount;

    m_progress->setValue(100);
    m_progress->setVisible(false);

    QString status = tr("Synced (merged): %1 contacts, %2 appointments, %3 todos.")
                         .arg(mergedContacts.size())
                         .arg(mergedAppointments.size())
                         .arg(mergedTodos.size());
    if (totalConflicts > 0) {
        status += tr(" Resolved conflicts: %1.").arg(totalConflicts);
    }
    m_statusLabel->setText(status);
}

void OrganizerWidget::onExportIcs()
{
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Export iCalendar"), {}, tr("iCalendar (*.ics)"));
    if (path.isEmpty()) return;

    QList<OrganizerEntry*> entries = m_appointmentsModel->entries();
    for (auto *e : m_todosModel->entries())
        entries.append(e);

    VCalExporter exp;
    if (!exp.exportToIcs(entries, path))
        QMessageBox::warning(this, tr("Export Failed"), exp.errorString());
    else
        m_statusLabel->setText(tr("Exported to %1").arg(path));
}

void OrganizerWidget::onExportVcf()
{
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Export vCard"), {}, tr("vCard (*.vcf)"));
    if (path.isEmpty()) return;

    VCalExporter exp;
    if (!exp.exportToVcf(m_contactsModel->entries(), path))
        QMessageBox::warning(this, tr("Export Failed"), exp.errorString());
    else
        m_statusLabel->setText(tr("Exported to %1").arg(path));
}

void OrganizerWidget::onImportIcs()
{
    QMessageBox::information(this, tr("Import"),
        tr("iCalendar import: select an .ics file to import events into the Psion.\n"
           "(Full two-way sync coming in a future release.)"));
}

void OrganizerWidget::onCalendarDateChanged()
{
    refreshCalendarDayView();
}

OrganizerEntry *OrganizerWidget::createDefaultEntry(OrganizerEntry::Type type, const QDate &day) const
{
    const QDate selectedDay = day.isValid() ? day : QDate::currentDate();
    switch (type) {
    case OrganizerEntry::Type::Contact: {
        auto *entry = new ContactEntry();
        entry->setSummary(tr("New contact"));
        return entry;
    }
    case OrganizerEntry::Type::Todo: {
        auto *entry = new TodoEntry();
        entry->setSummary(tr("New todo"));
        entry->setPriority(5);
        return entry;
    }
    case OrganizerEntry::Type::Anniversary: {
        auto *entry = new AnniversaryEntry();
        entry->setSummary(tr("New anniversary"));
        entry->setStartDateTime(QDateTime(selectedDay, QTime(0, 0)));
        entry->setEndDateTime(QDateTime(selectedDay.addDays(1), QTime(0, 0)));
        entry->setBaseYear(selectedDay.year());
        return entry;
    }
    case OrganizerEntry::Type::Appointment:
    default: {
        auto *entry = new AppointmentEntry();
        const QDateTime start(selectedDay, QTime(9, 0));
        entry->setStartDateTime(start);
        entry->setEndDateTime(start.addSecs(60 * 60));
        entry->setSummary(tr("New appointment"));
        return entry;
    }
    }
}

void OrganizerWidget::addEntryToModel(OrganizerModel *model, OrganizerEntry::Type type, bool useCalendarDate)
{
    if (!model) return;
    const QDate day = (useCalendarDate && m_calendarWidget)
                          ? m_calendarWidget->selectedDate()
                          : QDate();
    OrganizerEntry *entry = createDefaultEntry(type, day);
    if (!entry) return;

    model->addEntry(entry);

    if (model == m_appointmentsModel || model == m_todosModel) {
        m_calendarEntries.append(entry);
        refreshCalendarDayView();
    }

    m_statusLabel->setText(tr("Entry added. Double-click cells to edit."));
}

void OrganizerWidget::duplicateFromModelSelection(QTableView *view, OrganizerModel *model)
{
    if (!view || !model) return;
    const QModelIndex idx = view->currentIndex();
    if (!idx.isValid()) return;

    OrganizerEntry *selected = model->entryAt(idx.row());
    OrganizerEntry *dup = cloneOrganizerEntry(selected);
    if (!dup) return;

    model->addEntry(dup);
    if (model == m_appointmentsModel || model == m_todosModel) {
        m_calendarEntries.append(dup);
        refreshCalendarDayView();
    }

    m_statusLabel->setText(tr("Entry duplicated."));
}

void OrganizerWidget::deleteFromModelSelection(QTableView *view, OrganizerModel *model)
{
    if (!view || !model) return;
    const QModelIndex idx = view->currentIndex();
    if (!idx.isValid()) return;

    OrganizerEntry *selected = model->entryAt(idx.row());
    if (!selected) return;

    if (!model->removeEntryAt(idx.row())) return;

    removeFromSourceModels(selected);
    refreshCalendarDayView();
    m_statusLabel->setText(tr("Selected entry deleted."));
}

void OrganizerWidget::duplicateFromCalendarSelection()
{
    const QModelIndex idx = m_calendarDayView->currentIndex();
    if (!idx.isValid()) return;

    OrganizerEntry *selected = m_calendarDayModel->entryAt(idx.row());
    OrganizerEntry *dup = cloneOrganizerEntry(selected);
    if (!dup) return;

    if (dup->type() == OrganizerEntry::Type::Todo) {
        m_todosModel->addEntry(dup);
    } else {
        m_appointmentsModel->addEntry(dup);
    }
    m_calendarEntries.append(dup);
    refreshCalendarDayView();
    m_statusLabel->setText(tr("Calendar entry duplicated."));
}

void OrganizerWidget::deleteFromCalendarSelection()
{
    const QModelIndex idx = m_calendarDayView->currentIndex();
    if (!idx.isValid()) return;

    OrganizerEntry *selected = m_calendarDayModel->entryAt(idx.row());
    if (!selected) return;

    removeFromSourceModels(selected);
    refreshCalendarDayView();
    m_statusLabel->setText(tr("Calendar entry deleted."));
}

bool OrganizerWidget::removeFromSourceModels(OrganizerEntry *entry)
{
    if (!entry) return false;

    for (int i = 0; i < m_appointmentsModel->entryCount(); ++i) {
        if (m_appointmentsModel->entryAt(i) == entry) {
            m_appointmentsModel->removeEntryAt(i);
            break;
        }
    }
    for (int i = 0; i < m_todosModel->entryCount(); ++i) {
        if (m_todosModel->entryAt(i) == entry) {
            m_todosModel->removeEntryAt(i);
            break;
        }
    }
    for (int i = 0; i < m_contactsModel->entryCount(); ++i) {
        if (m_contactsModel->entryAt(i) == entry) {
            m_contactsModel->removeEntryAt(i);
            break;
        }
    }

    for (int i = 0; i < m_calendarEntries.size(); ++i) {
        if (m_calendarEntries.at(i) == entry) {
            m_calendarEntries.removeAt(i);
            break;
        }
    }
    return true;
}

void OrganizerWidget::refreshCalendarDayView()
{
    const QDate selectedDate = m_calendarWidget->selectedDate();
    QList<OrganizerEntry*> dayEntries;
    for (auto *entry : m_calendarEntries) {
        if (!entry) continue;
        if (!entry->startDateTime().isValid()) continue;
        if (entry->startDateTime().date() == selectedDate)
            dayEntries.append(entry);
    }
    m_calendarDayModel->setEntries(dayEntries);
}

QString OrganizerWidget::discoverSiboAgendaPath() const
{
    auto *conn = m_connectionManager ? m_connectionManager->connection() : nullptr;
    RFSV *fs = conn ? conn->rfsvHandle() : nullptr;
    if (!fs) return {};

    // Series 3/3a/3c/Siena Agenda documents live in the standard \AGN directory
    // with a .AGN extension (docs/Psionics/agenda3a.fmt; "Directory names,
    // standard" in ProgrammingPsionComputers.pdf). The filename is chosen by the
    // user, so scan instead of assuming one. Check the internal drive first, then
    // SSD slots.
    static const char *agnDirs[] = {
        "M:\\AGN\\", "C:\\AGN\\", "A:\\AGN\\", "B:\\AGN\\"
    };

    QStringList found;
    for (const char *dirPath : agnDirs) {
        PlpDir entries;
        if (fs->dir(dirPath, entries) != RFSV::E_PSI_GEN_NONE) continue;
        for (PlpDirent &entry : entries) {
            if ((entry.getAttr() & RFSV::PSI_A_DIR) != 0) continue;
            const QString name = QString::fromStdString(entry.getName()).trimmed();
            if (name.toUpper().endsWith(QLatin1String(".AGN")))
                found << (QLatin1String(dirPath) + name);
        }
    }

    if (found.isEmpty()) return {};
    if (found.size() == 1) return found.first();

    // Multiple agenda files exist: prefer the one the Agenda app currently has
    // open (that is the document the user is actually editing).
    if (RPCS *rpcs = conn->rpcsHandle()) {
        for (const QString &path : found) {
            char owner[256] = {0};
            const QByteArray bytes = path.toLocal8Bit();
            if (rpcs->fuser(bytes.constData(), owner, sizeof(owner)) == RFSV::E_PSI_GEN_NONE
                && owner[0] != '\0') {
                return path;
            }
        }
    }
    return found.first();
}

bool OrganizerWidget::pushMergedSiboToDevice(const QString &remoteAgendaPath,
                                             const QList<OrganizerEntry*> &contacts,
                                             const QList<OrganizerEntry*> &appointments,
                                             const QList<OrganizerEntry*> &todos)
{
    auto *profile = m_connectionManager->activeProfile();
    auto *conn = m_connectionManager->connection();
    if (!profile || !conn || !conn->rfsvHandle()) return false;

    const QString tmpDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation)
                           + QLatin1String("/psiconnect-sync");
    QDir().mkpath(tmpDir);
    const QString localAgenda = tmpDir + QLatin1String("/AGENDA.DBF");
    const QString localContacts = tmpDir + QLatin1String("/DATA.DBF");

    SiboParser parser;
    SiboParser::AgendaVariant variant = SiboParser::AgendaVariant::Unknown;
    switch (expectedSiboAgendaKind()) {
    case SiboAgendaKind::Series3t:
        variant = SiboParser::AgendaVariant::Series3t;
        break;
    case SiboAgendaKind::Series3aLike:
        variant = SiboParser::AgendaVariant::Series3aLike;
        break;
    default:
        variant = SiboParser::AgendaVariant::Series3aLike;
        break;
    }

    qWarning().noquote() << "[OrganizerSync] push SIBO: contacts=" << contacts.size()
                         << "appts=" << appointments.size() << "todos=" << todos.size()
                         << "variant=" << static_cast<int>(variant)
                         << "agendaTemplate=" << (QFile::exists(localAgenda) ? "yes" : "no")
                         << "-> remote" << remoteAgendaPath;

    QStringList skipped;

    // Writeback preserves each file's structure from the freshly-downloaded
    // original (the local temp copy). If that template is absent — the device
    // file didn't exist and the download was skipped — we can't build a valid
    // file from scratch, so skip that one rather than failing the whole sync.
    if (QFile::exists(localContacts)) {
        if (!parser.writeContacts(localContacts, contacts, localContacts)) {
            QMessageBox::warning(this, tr("Contacts Upload Failed"), parser.errorString());
            return false;
        }
        const QByteArray localContactsPath = localContacts.toLocal8Bit();
        auto contactsErr = conn->rfsvHandle()->copyToPsion(
            localContactsPath.constData(), "M:\\DAT\\DATA.DBF", nullptr, nullptr);
        if (static_cast<int>(contactsErr) != 0) {
            QMessageBox::warning(this,
                                 tr("Contacts Upload Failed"),
                                 tr("Failed to upload DATA.DBF to device (error %1)").arg(static_cast<int>(contactsErr)));
            return false;
        }
    } else {
        skipped << QStringLiteral("M:\\DAT\\DATA.DBF");
    }

    if (QFile::exists(localAgenda)) {
        // localAgenda doubles as the structural template: writeAgenda reads it
        // fully before overwriting it.
        if (!parser.writeAgenda(localAgenda, appointments, todos, variant, localAgenda)) {
            QMessageBox::warning(this, tr("Agenda Upload Failed"), parser.errorString());
            return false;
        }
        const QByteArray localAgendaPath = localAgenda.toLocal8Bit();
        const QByteArray remoteAgendaBytes = remoteAgendaPath.toLocal8Bit();
        auto err = conn->rfsvHandle()->copyToPsion(
            localAgendaPath.constData(), remoteAgendaBytes.constData(), nullptr, nullptr);
        qWarning().noquote() << "[OrganizerSync] wrote agenda" << QFileInfo(localAgenda).size()
                             << "bytes -> upload err=" << static_cast<int>(err);
        if (static_cast<int>(err) != 0) {
            QMessageBox::warning(this,
                                 tr("Agenda Upload Failed"),
                                 tr("Failed to upload agenda to device (error %1)").arg(static_cast<int>(err)));
            return false;
        }
    } else {
        skipped << remoteAgendaPath;
    }

    if (!skipped.isEmpty()) {
        QMessageBox::information(this, tr("Organizer Sync"),
            tr("These files don't exist on the device and were not written "
               "(create them in the matching app first):\n%1").arg(skipped.join(QLatin1Char('\n'))));
    }

    return true;
}

bool OrganizerWidget::pushMergedEpocToDevice(const QList<OrganizerEntry*> &contacts,
                                             const QList<OrganizerEntry*> &appointments,
                                             const QList<OrganizerEntry*> &todos)
{
    auto *conn = m_connectionManager->connection();
    if (!conn || !conn->rfsvHandle()) return false;

    const QString tmpDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation)
                           + QLatin1String("/psiconnect-sync");
    QDir().mkpath(tmpDir);
    const QString localContacts = tmpDir + QLatin1String("/Contacts.cdb");
    const QString localCalendar = tmpDir + QLatin1String("/Calendar");

    EpocParser parser;
    if (!parser.writeContactsDb(localContacts, contacts)) {
        QMessageBox::warning(this, tr("Contacts Upload Failed"), parser.errorString());
        return false;
    }
    if (!parser.writeAgenda(localCalendar, appointments, todos)) {
        QMessageBox::warning(this, tr("Calendar Upload Failed"), parser.errorString());
        return false;
    }

    const QByteArray localContactsPath = localContacts.toLocal8Bit();
    const QByteArray localCalendarPath = localCalendar.toLocal8Bit();

    auto contactsErr = conn->rfsvHandle()->copyToPsion(
        localContactsPath.constData(),
        "C:\\System\\Data\\Contacts.cdb",
        nullptr,
        nullptr);
    if (static_cast<int>(contactsErr) != 0) {
        QMessageBox::warning(this,
                             tr("Contacts Upload Failed"),
                             tr("Failed to upload Contacts.cdb to device (error %1)").arg(static_cast<int>(contactsErr)));
        return false;
    }

    auto calendarErr = conn->rfsvHandle()->copyToPsion(
        localCalendarPath.constData(),
        "C:\\System\\Data\\Calendar",
        nullptr,
        nullptr);
    if (static_cast<int>(calendarErr) != 0) {
        QMessageBox::warning(this,
                             tr("Calendar Upload Failed"),
                             tr("Failed to upload Calendar to device (error %1)").arg(static_cast<int>(calendarErr)));
        return false;
    }

    return true;
}

OrganizerWidget::SiboAgendaKind OrganizerWidget::expectedSiboAgendaKind() const
{
    if (m_lastSiboAgendaKind != SiboAgendaKind::Unknown) {
        return m_lastSiboAgendaKind;
    }

    const auto *profile = m_connectionManager ? m_connectionManager->activeProfile() : nullptr;
    if (!profile) return SiboAgendaKind::Series3aLike;

    switch (profile->model()) {
    case PsionModel::Series3:
        return SiboAgendaKind::Series3t;
    case PsionModel::Series3a:
    case PsionModel::Series3c:
    case PsionModel::Series3mx:
    case PsionModel::Siena:
    case PsionModel::Workabout:
        return SiboAgendaKind::Series3aLike;
    default:
        return SiboAgendaKind::Series3aLike;
    }
}
