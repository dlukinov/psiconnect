#include "OrganizerWidget.h"
#include "core/ConnectionManager.h"
#include "core/PlpConnection.h"
#include "core/PdaProfile.h"
#include "organizer/OrganizerModel.h"
#include "organizer/OrganizerEntry.h"
#include "organizer/SiboParser.h"
#include "organizer/EpocParser.h"
#include "organizer/VCalExporter.h"

#include "rfsv.h"
#include "Enum.h"

#include <QDir>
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

OrganizerWidget::OrganizerWidget(ConnectionManager *cm, QWidget *parent)
    : QWidget(parent)
    , m_connectionManager(cm)
    , m_contactsModel(new OrganizerModel(this))
    , m_appointmentsModel(new OrganizerModel(this))
    , m_todosModel(new OrganizerModel(this))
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
    m_syncBtn      = new QPushButton(tr("Sync from PDA"), this);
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

    auto markDirty = [this]() {
        m_calendarDirty = true;
    };
    connect(m_appointmentsModel, &QAbstractItemModel::dataChanged, this,
            [markDirty](const QModelIndex &, const QModelIndex &, const QVector<int> &) { markDirty(); });
    connect(m_todosModel, &QAbstractItemModel::dataChanged, this,
            [markDirty](const QModelIndex &, const QModelIndex &, const QVector<int> &) { markDirty(); });
    connect(m_appointmentsModel, &QAbstractItemModel::rowsInserted, this,
            [markDirty](const QModelIndex &, int, int) { markDirty(); });
    connect(m_todosModel, &QAbstractItemModel::rowsInserted, this,
            [markDirty](const QModelIndex &, int, int) { markDirty(); });
    connect(m_appointmentsModel, &QAbstractItemModel::rowsRemoved, this,
            [markDirty](const QModelIndex &, int, int) { markDirty(); });
    connect(m_todosModel, &QAbstractItemModel::rowsRemoved, this,
            [markDirty](const QModelIndex &, int, int) { markDirty(); });
}

void OrganizerWidget::onDeviceConnected()
{
    m_syncBtn->setEnabled(true);
    m_statusLabel->setText(tr("Connected. Press 'Sync from PDA' to load organizer data."));
}

void OrganizerWidget::onDeviceDisconnected()
{
    m_syncBtn->setEnabled(false);
    m_contactsModel->clear();
    m_appointmentsModel->clear();
    m_todosModel->clear();
    m_calendarDayModel->clear();
    m_calendarEntries.clear();
    m_calendarDirty = false;
    m_lastSiboAgendaKind = SiboAgendaKind::Unknown;
    m_statusLabel->setText(tr("Not connected."));
}

void OrganizerWidget::onSyncOrganizer()
{
    RFSV *fs = m_connectionManager->connection()->rfsvHandle();
    if (!fs) return;

    auto *profile = m_connectionManager->activeProfile();
    if (!profile) return;

    const bool isSibo = (profile->platform() == PsionPlatform::SIBO);
    const QString tmpDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation)
                           + QLatin1String("/psiconnect-sync");
    QDir().mkpath(tmpDir);

    m_progress->setVisible(true);
    m_progress->setValue(10);
    if (isSibo && m_calendarDirty) {
        m_statusLabel->setText(tr("Uploading local agenda edits to device…"));
        if (!pushLocalAgendaToDevice()) {
            m_progress->setVisible(false);
            return;
        }
    }

    m_statusLabel->setText(tr("Downloading organizer files…"));

    // Download the organizer DB files
    QList<QPair<QString, QString>> filesToSync;
    if (isSibo) {
        filesToSync = {
            { QStringLiteral("M:\\DAT\\DATA.DBF"),   tmpDir + QLatin1String("/DATA.DBF")   },
            { QStringLiteral("M:\\DAT\\AGENDA.DBF"), tmpDir + QLatin1String("/AGENDA.DBF") },
        };
    } else {
        filesToSync = {
            { QStringLiteral("C:\\System\\Data\\Contacts.cdb"),
              tmpDir + QLatin1String("/Contacts.cdb") },
            { QStringLiteral("C:\\System\\Data\\Calendar"),
              tmpDir + QLatin1String("/Calendar") },
        };
    }

    QList<OrganizerEntry*> allContacts, allAppointments, allTodos;

    for (int i = 0; i < filesToSync.size(); ++i) {
        const auto &[remote, local] = filesToSync[i];
        const QByteArray remotePath = remote.toLocal8Bit();
        const QByteArray localPath = local.toLocal8Bit();
        const auto copyErr = fs->copyFromPsion(remotePath.constData(),
                                               localPath.constData(),
                                               nullptr,
                                               nullptr);
        if (static_cast<int>(copyErr) != 0) {
            m_statusLabel->setText(tr("Failed to download %1 (error %2)")
                                       .arg(remote)
                                       .arg(static_cast<int>(copyErr)));
            continue;
        }
        m_progress->setValue(20 + i * 20);

        if (isSibo) {
            SiboParser parser;
            const QList<OrganizerEntry*> entries = parser.parse(local);
            if (remote.endsWith(QLatin1String("AGENDA.DBF"))) {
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

            for (auto *parsed : entries) {
                OrganizerEntry *e = cloneOrganizerEntry(parsed);
                if (!e) continue;

                switch (e->type()) {
                case OrganizerEntry::Type::Contact:     allContacts.append(e);      break;
                case OrganizerEntry::Type::Appointment:
                case OrganizerEntry::Type::Anniversary: allAppointments.append(e);  break;
                case OrganizerEntry::Type::Todo:        allTodos.append(e);         break;
                default: break;
                }
            }
        } else {
            EpocParser parser;
            const QList<OrganizerEntry*> entries = parser.parse(local);
            for (auto *parsed : entries) {
                OrganizerEntry *e = cloneOrganizerEntry(parsed);
                if (!e) continue;

                switch (e->type()) {
                case OrganizerEntry::Type::Contact:     allContacts.append(e);      break;
                case OrganizerEntry::Type::Appointment:
                case OrganizerEntry::Type::Anniversary: allAppointments.append(e);  break;
                case OrganizerEntry::Type::Todo:        allTodos.append(e);         break;
                default: break;
                }
            }
        }
    }

    m_contactsModel->setEntries(allContacts);
    m_appointmentsModel->setEntries(allAppointments);
    m_todosModel->setEntries(allTodos);
    m_calendarEntries = allAppointments;
    for (auto *todo : allTodos)
        m_calendarEntries.append(todo);
    refreshCalendarDayView();
    m_calendarDirty = false;

    m_progress->setValue(100);
    m_progress->setVisible(false);
    m_statusLabel->setText(tr("Synced: %1 contacts, %2 appointments, %3 todos.")
        .arg(allContacts.size()).arg(allAppointments.size()).arg(allTodos.size()));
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

bool OrganizerWidget::pushLocalAgendaToDevice()
{
    auto *profile = m_connectionManager->activeProfile();
    auto *conn = m_connectionManager->connection();
    if (!profile || !conn || !conn->rfsvHandle()) return false;

    const QString tmpDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation)
                           + QLatin1String("/psiconnect-sync");
    QDir().mkpath(tmpDir);
    const QString localAgenda = tmpDir + QLatin1String("/AGENDA.DBF");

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

    if (!parser.writeAgenda(localAgenda,
                            m_appointmentsModel->entries(),
                            m_todosModel->entries(),
                            variant)) {
        QMessageBox::warning(this, tr("Agenda Upload Failed"), parser.errorString());
        return false;
    }

    const QByteArray localAgendaPath = localAgenda.toLocal8Bit();
    auto err = conn->rfsvHandle()->copyToPsion(
        localAgendaPath.constData(),
        "M:\\DAT\\AGENDA.DBF",
        nullptr,
        nullptr);
    if (static_cast<int>(err) != 0) {
        QMessageBox::warning(this,
                             tr("Agenda Upload Failed"),
                             tr("Failed to upload AGENDA.DBF to device (error %1)").arg(static_cast<int>(err)));
        return false;
    }

    m_calendarDirty = false;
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
