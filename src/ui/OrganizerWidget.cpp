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

    auto *toolbar = new QHBoxLayout;
    m_syncBtn      = new QPushButton(tr("Sync from PDA"), this);
    m_exportIcsBtn = new QPushButton(tr("Export .ics"), this);
    m_exportVcfBtn = new QPushButton(tr("Export .vcf"), this);
    m_importBtn    = new QPushButton(tr("Import .ics"), this);
    m_newEventBtn  = new QPushButton(tr("New event"), this);
    m_deleteBtn    = new QPushButton(tr("Delete selected"), this);

    toolbar->addWidget(m_syncBtn);
    toolbar->addWidget(m_exportIcsBtn);
    toolbar->addWidget(m_exportVcfBtn);
    toolbar->addWidget(m_importBtn);
    toolbar->addWidget(m_newEventBtn);
    toolbar->addWidget(m_deleteBtn);
    toolbar->addStretch();

    m_tabs = new QTabWidget(this);

    m_contactsView = new QTableView;
    m_contactsView->setModel(m_contactsModel);
    m_contactsView->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_contactsView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tabs->addTab(m_contactsView, tr("Contacts"));

    m_appointmentsView = new QTableView;
    m_appointmentsView->setModel(m_appointmentsModel);
    m_appointmentsView->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_appointmentsView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_appointmentsView->setEditTriggers(QAbstractItemView::DoubleClicked
                                        | QAbstractItemView::EditKeyPressed
                                        | QAbstractItemView::SelectedClicked);
    m_tabs->addTab(m_appointmentsView, tr("Appointments"));

    m_todosView = new QTableView;
    m_todosView->setModel(m_todosModel);
    m_todosView->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_todosView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_todosView->setEditTriggers(QAbstractItemView::DoubleClicked
                                 | QAbstractItemView::EditKeyPressed
                                 | QAbstractItemView::SelectedClicked);
    m_tabs->addTab(m_todosView, tr("To-Do"));

    auto *calendarPage = new QWidget(this);
    auto *calendarLayout = new QVBoxLayout(calendarPage);
    calendarLayout->setContentsMargins(0, 0, 0, 0);
    m_calendarWidget = new QCalendarWidget(calendarPage);
    m_calendarDayView = new QTableView(calendarPage);
    m_calendarDayView->setModel(m_calendarDayModel);
    m_calendarDayView->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_calendarDayView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_calendarDayView->setEditTriggers(QAbstractItemView::DoubleClicked
                                       | QAbstractItemView::EditKeyPressed
                                       | QAbstractItemView::SelectedClicked);
    calendarLayout->addWidget(m_calendarWidget);
    calendarLayout->addWidget(m_calendarDayView, 1);
    m_tabs->addTab(calendarPage, tr("Calendar"));

    m_statusLabel = new QLabel(this);
    m_progress    = new QProgressBar(this);
    m_progress->setVisible(false);
    m_progress->setRange(0, 100);

    root->addLayout(toolbar);
    root->addWidget(m_tabs, 1);
    root->addWidget(m_statusLabel);
    root->addWidget(m_progress);

    connect(m_syncBtn,      &QPushButton::clicked, this, &OrganizerWidget::onSyncOrganizer);
    connect(m_exportIcsBtn, &QPushButton::clicked, this, &OrganizerWidget::onExportIcs);
    connect(m_exportVcfBtn, &QPushButton::clicked, this, &OrganizerWidget::onExportVcf);
    connect(m_importBtn,    &QPushButton::clicked, this, &OrganizerWidget::onImportIcs);
    connect(m_newEventBtn,  &QPushButton::clicked, this, &OrganizerWidget::onNewEvent);
    connect(m_deleteBtn,    &QPushButton::clicked, this, &OrganizerWidget::onDeleteSelected);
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
        fs->copyFromPsion(remote.toStdString().c_str(),
                          local.toStdString().c_str(), nullptr, nullptr);
        m_progress->setValue(20 + i * 20);

        QList<OrganizerEntry*> entries;
        if (isSibo) {
            SiboParser parser;
            entries = parser.parse(local);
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
        } else {
            EpocParser parser;
            entries = parser.parse(local);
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

void OrganizerWidget::onNewEvent()
{
    auto *entry = new AppointmentEntry();
    const QDate day = m_calendarWidget->selectedDate().isValid()
                          ? m_calendarWidget->selectedDate()
                          : QDate::currentDate();
    const QDateTime start(day, QTime(9, 0));
    entry->setStartDateTime(start);
    entry->setEndDateTime(start.addSecs(60 * 60));
    entry->setSummary(tr("New event"));

    m_appointmentsModel->addEntry(entry);
    m_calendarEntries.append(entry);
    refreshCalendarDayView();
    m_calendarDirty = true;
    m_statusLabel->setText(tr("Added a new event. Double-click cells to edit."));
}

void OrganizerWidget::onDeleteSelected()
{
    QTableView *view = nullptr;
    OrganizerModel *model = nullptr;

    if (m_tabs->currentWidget() == m_contactsView) {
        view = m_contactsView;
        model = m_contactsModel;
    } else if (m_tabs->currentWidget() == m_appointmentsView) {
        view = m_appointmentsView;
        model = m_appointmentsModel;
    } else if (m_tabs->currentWidget() == m_todosView) {
        view = m_todosView;
        model = m_todosModel;
    } else {
        view = m_calendarDayView;
        model = m_calendarDayModel;
    }

    if (!view || !model) return;
    const QModelIndex idx = view->currentIndex();
    if (!idx.isValid()) return;

    OrganizerEntry *selected = model->entryAt(idx.row());
    if (!selected) return;

    if (model == m_calendarDayModel) {
        int srcRow = -1;
        for (int i = 0; i < m_appointmentsModel->entryCount(); ++i) {
            if (m_appointmentsModel->entryAt(i) == selected) {
                srcRow = i;
                m_appointmentsModel->removeEntryAt(i);
                break;
            }
        }
        if (srcRow < 0) {
            for (int i = 0; i < m_todosModel->entryCount(); ++i) {
                if (m_todosModel->entryAt(i) == selected) {
                    m_todosModel->removeEntryAt(i);
                    break;
                }
            }
        }
    } else {
        model->removeEntryAt(idx.row());
    }

    for (int i = 0; i < m_calendarEntries.size(); ++i) {
        if (m_calendarEntries.at(i) == selected) {
            m_calendarEntries.removeAt(i);
            break;
        }
    }
    refreshCalendarDayView();
    m_calendarDirty = true;
    m_statusLabel->setText(tr("Deleted selected entry."));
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

    auto err = conn->rfsvHandle()->copyToPsion(
        localAgenda.toStdString().c_str(),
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
