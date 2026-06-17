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

OrganizerWidget::OrganizerWidget(ConnectionManager *cm, QWidget *parent)
    : QWidget(parent)
    , m_connectionManager(cm)
    , m_contactsModel(new OrganizerModel(this))
    , m_appointmentsModel(new OrganizerModel(this))
    , m_todosModel(new OrganizerModel(this))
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

    toolbar->addWidget(m_syncBtn);
    toolbar->addWidget(m_exportIcsBtn);
    toolbar->addWidget(m_exportVcfBtn);
    toolbar->addWidget(m_importBtn);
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
    m_tabs->addTab(m_appointmentsView, tr("Appointments"));

    m_todosView = new QTableView;
    m_todosView->setModel(m_todosModel);
    m_todosView->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_todosView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tabs->addTab(m_todosView, tr("To-Do"));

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
        } else {
            EpocParser parser;
            entries = parser.parse(local);
        }

        for (auto *e : entries) {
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
    // Note: OrganizerModel doesn't expose entries() yet - add accessor below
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
