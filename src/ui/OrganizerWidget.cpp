#include "OrganizerWidget.h"
#include "core/ConnectionManager.h"
#include "core/PlpConnection.h"
#include "core/OpenFileGuard.h"
#include "core/PdaProfile.h"
#include "EventEditorDialog.h"
#include "organizer/OrganizerModel.h"
#include "organizer/OrganizerEntry.h"
#include "organizer/SiboParser.h"
#include "organizer/EpocParser.h"
#include "organizer/VCalExporter.h"
#include "organizer/VCardMapper.h"
#include "organizer/PsionText.h"
#include "VCardFieldMapDialog.h"
#include "TodoListsDialog.h"
#include "ImportEncodingDialog.h"
#include "CalendarPanel.h"
#include "EventCalendarWidget.h"

#include "rfsv.h"
#include "rpcs.h"
#include "Enum.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QCalendarWidget>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QTimer>
#include <QCoreApplication>
#include <QEventLoop>
#include <functional>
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
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

// Pump the Qt event loop during a (synchronous, blocking) RFSV transfer so the
// window keeps repainting and the OS doesn't flag the app as unresponsive. RFSV
// calls this per block; returning non-zero continues the transfer (0 aborts it).
// User input is excluded so a click can't re-enter the sync mid-transfer.
static int organizerTransferTick(void *, uint32_t)
{
    // Repaint/timer events only: exclude user input (no re-entrant clicks) and
    // socket notifiers (don't process a mid-sync disconnect under our own stack;
    // the transfer drives its socket directly, so this doesn't stall it).
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents
                                    | QEventLoop::ExcludeSocketNotifiers);
    return 1;
}

// Base file name of a Psion (backslash-separated) remote path, e.g.
// "M:\\DAT\\ADDRESS.DBF" -> "ADDRESS.DBF". Used to name the local sync copy.
static QString siboRemoteBaseName(const QString &remotePath)
{
    const int slash = remotePath.lastIndexOf(QLatin1Char('\\'));
    return slash >= 0 ? remotePath.mid(slash + 1) : remotePath;
}

// Serialize a Data-file field schema (column labels + DBF types) to JSON so it
// can be remembered per file and the contacts table rendered offline.
static QString serializeSchema(const QStringList &labels, const QVector<quint8> &types)
{
    QJsonArray la, ta;
    for (const QString &l : labels) la.append(l);
    for (quint8 t : types) ta.append(static_cast<int>(t));
    return QString::fromUtf8(
        QJsonDocument(QJsonObject{{QStringLiteral("l"), la}, {QStringLiteral("t"), ta}})
            .toJson(QJsonDocument::Compact));
}

static void deserializeSchema(const QString &json, QStringList &labels, QVector<quint8> &types)
{
    const QJsonObject o = QJsonDocument::fromJson(json.toUtf8()).object();
    for (const QJsonValue &v : o.value(QStringLiteral("l")).toArray()) labels << v.toString();
    for (const QJsonValue &v : o.value(QStringLiteral("t")).toArray())
        types << static_cast<quint8>(v.toInt());
}

// The agenda's to-do lists (internal code -> name) are only discovered during a
// sync, so persist them to make the list control available immediately on the
// next connect (before syncing) and offline.
static QString serializeTodoLists(const QMap<quint8, QString> &lists)
{
    QJsonObject o;
    for (auto it = lists.constBegin(); it != lists.constEnd(); ++it)
        o.insert(QString::number(it.key()), it.value());
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

static QMap<quint8, QString> deserializeTodoLists(const QString &json)
{
    QMap<quint8, QString> lists;
    const QJsonObject o = QJsonDocument::fromJson(json.toUtf8()).object();
    for (auto it = o.constBegin(); it != o.constEnd(); ++it)
        lists.insert(static_cast<quint8>(it.key().toUInt()), it.value().toString());
    return lists;
}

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

// Normalised name used to match contacts on import (last + first, falling back
// to the display summary). Case/space-insensitive.
static QString contactNameKey(const OrganizerEntry *e)
{
    if (!e) return QString();
    const QString last = e->field(QStringLiteral("lastName")).toString();
    const QString first = e->field(QStringLiteral("firstName")).toString();
    QString name = (last + QLatin1Char(' ') + first).trimmed();
    if (name.isEmpty()) name = e->summary();
    return normalizedText(name);
}

static QString entryIdentityKey(const OrganizerEntry *e)
{
    if (!e) return QStringLiteral("null");

    switch (e->type()) {
    case OrganizerEntry::Type::Contact: {
        // Combine the name (last + first) into one token so a contact identifies
        // the same way regardless of which slot the name landed in. The parser's
        // role heuristic and the vCard importer can disagree about whether a bare
        // "Name" column is the first or last name; keeping them in separate key
        // fields made the same person look like two contacts and duplicated them
        // on sync.
        const QString name = contactNameKey(e);
        const QString phone = normalizedText(e->field(QStringLiteral("phone")).toString());
        const QString email = normalizedText(e->field(QStringLiteral("email")).toString());
        return QStringLiteral("contact|%1|%2|%3").arg(name, phone, email);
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

// Fingerprint of the *user-meaningful* content of an entry — what the user can
// change in either the app or on the device. It deliberately lists explicit
// fields (style, recurrence, alarm, memo, contact fields, …) rather than hashing
// the whole field map: that keeps it stable across a round-trip (ignoring derived
// metadata like entry codes / manual order / raw record bytes / repeat position)
// while still detecting real edits — including style-only changes made on the
// device. Used as the base/compare key for the 3-way sync merge.
static QString entryPayloadFingerprint(const OrganizerEntry *e)
{
    if (!e) return QStringLiteral("null");
    auto f = [&](const char *k) { return e->field(QLatin1String(k)); };
    // Treat a present-but-empty field the same as an absent one: an in-app entry
    // carries empty-string repeat fields while the same entry parsed back from the
    // device simply lacks them. Without this they'd fingerprint differently and a
    // clean round-trip would look like an edit.
    auto repType = [&]() {
        const QString s = f("repeatType").toString();
        return s.isEmpty() ? -1 : s.toInt();
    };

    QStringList p;
    p << OrganizerEntry::typeToString(e->type())
      << normalizedText(e->summary())
      << normalizedText(e->description())
      << canonicalDateTime(e->startDateTime())
      << canonicalDateTime(e->endDateTime())
      << QStringLiteral("allday=%1").arg(f("allDay").toBool())
      << QStringLiteral("style=%1").arg(f("siboStyle").toInt())
      << QStringLiteral("crossed=%1").arg(f("crossedOut").toBool())
      << QStringLiteral("done=%1").arg(f("completed").toBool())
      << QStringLiteral("prio=%1").arg(f("priority").toInt())
      << QStringLiteral("list=%1").arg(f("siboTodoListCode").toInt())
      << QStringLiteral("year=%1").arg(f("baseYear").toInt())
      << QStringLiteral("rep=%1/%2/%3/%4")
             .arg(repType())
             .arg(f("repeatInterval").toInt())
             .arg(f("repeatEndDate").toDate().toString(Qt::ISODate))
             .arg(f("repeatWeekdays").toInt())
      << QStringLiteral("alarm=") + QString::fromLatin1(f("siboAlarmRaw").toByteArray().toHex())
      << QStringLiteral("memo=") + QString::fromLatin1(f("siboMemoRaw").toByteArray().toHex())
      // contact fields
      << normalizedText(f("lastName").toString())
      << normalizedText(f("firstName").toString())
      << normalizedText(f("phone").toString())
      << normalizedText(f("email").toString());

    // Schema-adaptive Data-file fields: fold every decoded column value in, so an
    // edit to any field (not just the recognised contact roles) is detected by the
    // 3-way merge.
    const QVariantList dataValues = f("siboDataValues").toList();
    for (const QVariant &v : dataValues)
        p << (v.type() == QVariant::Double ? QString::number(v.toDouble(), 'g', 15)
                                           : v.toString());
    return p.join(QStringLiteral("|"));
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

// 3-way merge. `lastPushed` maps identity key -> content fingerprint of the
// entry we pushed at the previous sync (the common base). By comparing each
// side's current fingerprint against that base we can tell which side actually
// changed and let it win automatically — including a style-only edit made on the
// device, which the old app-authoritative merge silently discarded. Only when
// *both* sides changed an entry since the base do we ask the user.
static bool mergeEntryLists(QWidget *parent,
                            const QString &groupName,
                            const QList<OrganizerEntry*> &localEntries,
                            const QList<OrganizerEntry*> &deviceEntries,
                            const QHash<QString, QString> &lastPushed,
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
        const bool pushedBefore = lastPushed.contains(key);
        const QString base = lastPushed.value(key);
        // A real base lets us tell which side changed. An empty base means we
        // pushed this entry before the fingerprint mechanism existed (migrated
        // db) — we have no recorded content to diff against. In that case the
        // app's stored copy *is* our last-known state, so treat the app as
        // unchanged and let any device difference apply, rather than forcing a
        // spurious conflict on the first sync after upgrading.
        const bool haveBase = pushedBefore && !base.isEmpty();

        const int pairCount = qMin(localGroup.size(), deviceGroup.size());
        for (int i = 0; i < pairCount; ++i) {
            OrganizerEntry *local = localGroup.at(i);
            OrganizerEntry *device = deviceGroup.at(i);
            const QString localFp = entryPayloadFingerprint(local);
            const QString deviceFp = entryPayloadFingerprint(device);

            if (localFp == deviceFp) {       // both sides agree, nothing to do
                mergedOut->append(local);
                continue;
            }

            // Did each side diverge from the base we last pushed? With no usable
            // base, take the app's stored copy as the base: the app is "unchanged"
            // and the device side carries the edit.
            const bool appChanged = haveBase ? (localFp != base) : false;
            const bool devChanged = haveBase ? (deviceFp != base) : true;

            if (devChanged && !appChanged) {     // only the device edited -> device wins
                statsOut->chosenDevice++;
                mergedOut->append(device);
                continue;
            }
            if (appChanged && !devChanged) {     // only the app edited -> app wins
                statsOut->chosenLocal++;
                mergedOut->append(local);
                continue;
            }

            // Both sides changed the same entry since the base -> ask the user.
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
            if (pushedBefore)
                continue;
            mergedOut->append(device);
        }
    }

    // Safety net for contacts: collapse leftover same-identity duplicates to one.
    // Same name+phone+email means the same person, so this also cleans up
    // duplicates a previous bad sync may have pushed. (Not applied to events/
    // to-dos, where two entries can legitimately share a summary+date key.)
    {
        QList<OrganizerEntry*> deduped;
        QSet<QString> seenContacts;
        for (OrganizerEntry *e : qAsConst(*mergedOut)) {
            if (e->type() == OrganizerEntry::Type::Contact) {
                const QString k = entryIdentityKey(e);
                if (seenContacts.contains(k)) continue;
                seenContacts.insert(k);
            }
            deduped.append(e);
        }
        *mergedOut = deduped;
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
    // Debounce column-width persistence so dragging doesn't write SQLite per pixel.
    m_columnSaveTimer = new QTimer(this);
    m_columnSaveTimer->setSingleShot(true);
    m_columnSaveTimer->setInterval(500);
    connect(m_columnSaveTimer, &QTimer::timeout, this, [this]() {
        if (m_columnSavePending) saveColumnState(m_columnSavePending);
    });

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);

    auto *globalToolbar = new QHBoxLayout;
    m_syncBtn      = new QPushButton(tr("Sync"), this);
    m_exportIcsBtn = new QPushButton(tr("Export .ics"), this);
    m_exportVcfBtn = new QPushButton(tr("Export .vcf"), this);
    m_importBtn    = new QPushButton(tr("Import .ics"), this);
    m_importVcfBtn = new QPushButton(tr("Import .vcf"), this);

    globalToolbar->addWidget(m_syncBtn);
    globalToolbar->addWidget(m_exportIcsBtn);
    globalToolbar->addWidget(m_exportVcfBtn);
    globalToolbar->addWidget(m_importBtn);
    globalToolbar->addWidget(m_importVcfBtn);
    globalToolbar->addStretch();
    // Device (SIBO) text code page — read/switch without importing. Defaults to
    // the profile's saved page; changing it persists and re-reads on the next sync.
    globalToolbar->addWidget(new QLabel(tr("Encoding:"), this));
    m_encodingCombo = new QComboBox(this);
    m_encodingCombo->setToolTip(tr("Code page used for SIBO device text (the Psion is not Unicode)"));
    globalToolbar->addWidget(m_encodingCombo);
    connect(m_encodingCombo, QOverload<int>::of(&QComboBox::activated), this, [this](int) {
        applyDeviceCodePage(m_encodingCombo->currentData().toByteArray());
        m_statusLabel->setText(tr("Text encoding set to %1. Sync to re-read device text.")
                                   .arg(m_encodingCombo->currentText()));
    });
    populateEncodingCombo();

    m_tabs = new QTabWidget(this);

    auto *contactsPage = new QWidget(this);
    auto *contactsLayout = new QVBoxLayout(contactsPage);
    contactsLayout->setContentsMargins(0, 0, 0, 0);

    // Picker for which Data-app database (\DAT\*.DBF) backs the Contacts view —
    // there is no dedicated Contacts app on the Series 3, so any Data file can
    // serve. Populated from the device on connect; the choice is remembered.
    auto *dataFileRow = new QHBoxLayout;
    dataFileRow->addWidget(new QLabel(tr("Data file:"), contactsPage));
    m_dataFileCombo = new QComboBox(contactsPage);
    m_dataFileCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_dataFileCombo->setEnabled(false);
    dataFileRow->addWidget(m_dataFileCombo, 1);
    dataFileRow->addStretch();
    contactsLayout->addLayout(dataFileRow);
    connect(m_dataFileCombo, QOverload<int>::of(&QComboBox::activated),
            this, &OrganizerWidget::onDataFileChanged);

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
    setupResizableColumns(m_contactsView);
    // The list is for selection only; editing happens in the detail panel below.
    m_contactsView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    contactsLayout->addLayout(contactsToolbar);

    // Split master/detail like the Psion Data app: the record list on top, the
    // selected record's fields stacked (label : value) below.
    auto *contactsSplit = new QSplitter(Qt::Vertical, contactsPage);
    contactsSplit->addWidget(m_contactsView);

    auto *detailScroll = new QScrollArea(contactsPage);
    detailScroll->setWidgetResizable(true);
    auto *detailContent = new QWidget(detailScroll);
    // Keep the field rows packed at the top with constant spacing: the form holds
    // the fields and a trailing stretch absorbs any extra height (otherwise the
    // form would distribute the rows evenly as the panel grows).
    auto *detailOuter = new QVBoxLayout(detailContent);
    m_contactDetailForm = new QFormLayout;
    m_contactDetailForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    detailOuter->addLayout(m_contactDetailForm);
    detailOuter->addStretch(1);
    detailScroll->setWidget(detailContent);
    contactsSplit->addWidget(detailScroll);
    contactsSplit->setStretchFactor(0, 3);   // list gets most of the space
    contactsSplit->setStretchFactor(1, 2);
    contactsLayout->addWidget(contactsSplit, 1);
    m_tabs->addTab(contactsPage, tr("Contacts"));

    // Keep the detail panel in sync with the selected record and with edits.
    connect(m_contactsView->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &cur, const QModelIndex &) {
                updateContactDetail(cur.row());
            });
    connect(m_contactsModel, &QAbstractItemModel::dataChanged, this,
            [this](const QModelIndex &tl, const QModelIndex &, const QVector<int> &) {
                // Skip while a detail editor is committing — it already holds the
                // value, and rebuilding would steal focus mid-edit.
                if (!m_suppressDetailRebuild && tl.row() == m_contactsView->currentIndex().row())
                    updateContactDetail(tl.row());
            });
    connect(m_contactsModel, &QAbstractItemModel::modelReset, this, [this]() {
        // After a reload, show the first record so the detail panel isn't blank.
        if (m_contactsModel->rowCount() > 0 && !m_contactsView->currentIndex().isValid())
            m_contactsView->selectRow(0);
        updateContactDetail(m_contactsView->currentIndex().row());
    });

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
    setupResizableColumns(m_appointmentsView);
    m_appointmentsView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_appointmentsView->setEditTriggers(QAbstractItemView::NoEditTriggers); // double-click opens the editor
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
    auto *todosListsBtn = new QPushButton(tr("Lists…"), todosPage);
    todosToolbar->addWidget(todosAddBtn);
    todosToolbar->addWidget(todosDeleteBtn);
    todosToolbar->addWidget(todosDuplicateBtn);
    todosToolbar->addWidget(todosListsBtn);
    todosToolbar->addStretch();
    connect(todosListsBtn, &QPushButton::clicked, this, &OrganizerWidget::onManageTodoLists);

    m_todosView = new QTableView(todosPage);
    m_todosView->setModel(m_todosModel);
    setupResizableColumns(m_todosView);
    m_todosView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_todosView->setEditTriggers(QAbstractItemView::NoEditTriggers); // double-click opens the editor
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

    m_calendarPanel = new CalendarPanel(calendarPage);
    m_calendarDayView = new QTableView(calendarPage);
    m_calendarDayView->setModel(m_calendarDayModel);
    setupResizableColumns(m_calendarDayView);
    m_calendarDayView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_calendarDayView->setEditTriggers(QAbstractItemView::NoEditTriggers); // double-click opens the editor
    auto *calSplit = new QSplitter(Qt::Vertical, calendarPage);
    calSplit->addWidget(m_calendarPanel);
    calSplit->addWidget(m_calendarDayView);
    calSplit->setStretchFactor(0, 3);
    calSplit->setStretchFactor(1, 1);
    calendarLayout->addLayout(calendarToolbar);
    calendarLayout->addWidget(calSplit, 1);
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
    connect(m_importVcfBtn, &QPushButton::clicked, this, &OrganizerWidget::onImportVcf);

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

    connect(m_calendarPanel, &CalendarPanel::dateClicked,
            this, &OrganizerWidget::onCalendarDateChanged);
    connect(m_calendarPanel, &CalendarPanel::rangeChanged,
            this, &OrganizerWidget::recomputeCalendarFlags);
    // Double-clicking a day adds a new entry (of the selected type) on that date.
    connect(m_calendarPanel, &CalendarPanel::dateActivated, this, [this](const QDate &) {
        const OrganizerEntry::Type type = static_cast<OrganizerEntry::Type>(
            m_calendarAddTypeCombo->currentData().toInt());
        if (type == OrganizerEntry::Type::Todo)
            addEntryToModel(m_todosModel, OrganizerEntry::Type::Todo, false);
        else
            addEntryToModel(m_appointmentsModel, type, true);
    });

    // Double-clicking an event/to-do opens the full editor dialog.
    connect(m_appointmentsView, &QTableView::doubleClicked, this,
            [this](const QModelIndex &i) { editEntry(m_appointmentsModel->entryAt(i.row())); });
    connect(m_todosView, &QTableView::doubleClicked, this,
            [this](const QModelIndex &i) { editEntry(m_todosModel->entryAt(i.row())); });
    connect(m_calendarDayView, &QTableView::doubleClicked, this,
            [this](const QModelIndex &i) { editEntry(m_calendarDayModel->entryAt(i.row())); });

    // Any local change marks the calendar dirty and persists to the profile's db.
    auto onChange = [this]() {
        if (m_bulkOp) return;   // a bulk op persists once when it finishes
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
    PdaProfile *profile = m_currentProfile;
    if (!profile || profile->vaultPath().isEmpty()) return;

    const QString dbPath = QDir(profile->vaultPath()).filePath(QStringLiteral("organizer.db"));
    // Open once and reuse; reopening on every reload (e.g. on a Data-file switch)
    // is wasteful and risks a failed reopen aborting the reload before the schema
    // is refreshed. Only (re)open when closed or pointed at a different profile db.
    if (m_store.databasePath() != dbPath && !m_store.open(dbPath)) {
        qWarning() << "OrganizerWidget: could not open store" << dbPath << ":" << m_store.errorString();
        return;
    }

    // Apply this profile's SIBO device code page so all device text is decoded/
    // encoded correctly. Defaults to CP1251 (Cyrillic) — the primary target; a
    // Western device should be switched to Windows-1252 via an import. ASCII is
    // identical across these pages, so English data is unaffected.
    PsionText::setCodePage(
        m_store.setting(QStringLiteral("device_codepage"), QStringLiteral("Windows-1251")).toLatin1());
    populateEncodingCombo();   // reflect this profile's page in the toolbar picker

    // Contacts are scoped to the selected Data file. Restore the saved choice if
    // we don't already have one (the device combo refines this on connect).
    if (m_selectedDataFile.isEmpty())
        m_selectedDataFile = m_store.setting(QStringLiteral("selected_data_file"));

    // Restore the agenda's to-do lists so the editor's List control is available
    // before the first sync of this session.
    if (m_todoListNames.isEmpty()) {
        const QString lists = m_store.setting(QStringLiteral("todo_lists"));
        if (!lists.isEmpty())
            m_todoListNames = deserializeTodoLists(lists);
    }

    QList<OrganizerEntry*> contacts, appointments, todos;
    for (OrganizerEntry *e : m_store.loadEntries(m_selectedDataFile)) {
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

    m_lastPushed = m_store.loadSyncBase(m_selectedDataFile);
    loadContactsSchema();   // render the contacts table with this file's columns
    restoreAllColumnStates();
}

void OrganizerWidget::editEntry(OrganizerEntry *entry)
{
    if (!entry || entry->type() == OrganizerEntry::Type::Contact) return;

    EventEditorDialog dlg(entry, m_todoListNames, this);
    if (dlg.exec() != QDialog::Accepted) return;

    // The entry was edited in place; refresh the views, recompute the calendar
    // (dates/recurrence may have changed) and persist.
    m_appointmentsModel->refresh();
    m_todosModel->refresh();
    refreshCalendarDayView();
    saveToStore();
}

void OrganizerWidget::saveToStore()
{
    if (!m_store.isOpen()) return;
    // Flush any pending column-width save first, while the current key (selected
    // Data file / profile) is still in effect.
    if (m_columnSaveTimer && m_columnSaveTimer->isActive()) {
        m_columnSaveTimer->stop();
        saveColumnState(m_columnSavePending);
    }
    QList<OrganizerEntry*> all = m_contactsModel->entries();
    all += m_appointmentsModel->entries();
    all += m_todosModel->entries();
    if (!m_store.saveEntries(all, m_selectedDataFile))
        qWarning() << "OrganizerWidget: save failed:" << m_store.errorString();
    m_store.saveSyncBase(m_lastPushed, m_selectedDataFile);
}

void OrganizerWidget::clearOrganizer(const QString &status)
{
    m_contactsModel->clear();
    m_appointmentsModel->clear();
    m_todosModel->clear();
    m_calendarDayModel->clear();
    m_calendarEntries.clear();
    m_calendarDirty = false;
    m_lastSiboAgendaKind = SiboAgendaKind::Unknown;
    m_lastPushed.clear();
    m_todoListNames.clear();
    m_dataFileCombo->clear();
    m_dataFileCombo->setEnabled(false);
    m_selectedDataFile.clear();
    m_statusLabel->setText(status);
}

void OrganizerWidget::showProfile(PdaProfile *profile)
{
    if (m_connected) return;               // the connected profile is authoritative
    if (profile == m_currentProfile) return;

    saveToStore();                         // persist whatever we were viewing
    m_currentProfile = profile;
    // Per-profile state is reloaded from this profile's store below.
    m_selectedDataFile.clear();
    m_todoListNames.clear();
    m_lastPushed.clear();

    if (!profile || profile->vaultPath().isEmpty()) {
        clearOrganizer(tr("Select a profile to view its organizer data."));
        return;
    }

    loadFromStore();                       // open this profile's store + load offline
    populateDataFileComboOffline();
    m_syncBtn->setEnabled(false);
    m_statusLabel->setText(
        tr("Viewing stored data for %1 (offline). Connect to sync.").arg(profile->name()));
}

void OrganizerWidget::onDeviceConnected()
{
    saveToStore();             // persist anything we were browsing offline first
    m_connected = true;
    m_currentProfile = m_connectionManager ? m_connectionManager->activeProfile() : nullptr;
    // Starting fresh for this profile; the store reloads its scoped state.
    m_selectedDataFile.clear();
    m_todoListNames.clear();
    m_lastPushed.clear();

    m_syncBtn->setEnabled(true);
    loadFromStore();           // show this device's locally-stored data immediately
    populateDataFileCombo();   // list \DAT\*.DBF on the device and restore the choice
    refreshSelectedDataFileFromDevice();   // ensure the selected file's columns are current
    m_statusLabel->setText(m_currentProfile
        ? tr("Connected to %1. Press 'Sync' to synchronize organizer data.").arg(m_currentProfile->name())
        : tr("Connected. Press 'Sync' to synchronize organizer data."));
}

void OrganizerWidget::onDeviceDisconnected()
{
    saveToStore();     // persist before going offline
    m_connected = false;
    m_syncBtn->setEnabled(false);

    if (m_currentProfile) {
        // Keep showing this profile's data offline; only the device-backed bits
        // (discovery, sync) go away. Repopulate the picker from the store.
        populateDataFileComboOffline();
        m_statusLabel->setText(
            tr("Disconnected — viewing stored data for %1 (offline).").arg(m_currentProfile->name()));
    } else {
        clearOrganizer(tr("Not connected."));
    }
}

void OrganizerWidget::populateDataFileComboOffline()
{
    QStringList files = m_store.isOpen() ? m_store.knownDataFiles() : QStringList{};
    if (!m_selectedDataFile.isEmpty() && !files.contains(m_selectedDataFile))
        files.prepend(m_selectedDataFile);

    QSignalBlocker block(m_dataFileCombo);
    m_dataFileCombo->clear();
    m_dataFileCombo->addItems(files);
    // Offline we can still switch between Data files we already hold data for.
    m_dataFileCombo->setEnabled(files.size() > 1);
    if (!m_selectedDataFile.isEmpty())
        m_dataFileCombo->setCurrentText(m_selectedDataFile);
}

void OrganizerWidget::onSyncOrganizer()
{
    auto *conn = m_connectionManager ? m_connectionManager->connection() : nullptr;
    RFSV *fs = conn ? conn->rfsvHandle() : nullptr;
    if (!fs) return;

    auto *profile = m_connectionManager->activeProfile();
    if (!profile) return;

    if (m_syncing) return;   // ignore re-entrant Sync requests during a sync
    m_syncing = true;
    m_syncBtn->setEnabled(false);
    m_connectionManager->setDeviceBusy(true);   // other device access defers while we transfer
    // Re-enable on every exit path; the event loop is pumped during transfers, so
    // a queued click must land on a disabled button and other device polling must
    // not run concurrently on the non-reentrant connection.
    struct SyncScope {
        bool *flag; QPushButton *btn; ConnectionManager *cm;
        ~SyncScope() { *flag = false; btn->setEnabled(true); cm->setDeviceBusy(false); }
    } syncScope{&m_syncing, m_syncBtn, m_connectionManager};

    const bool isSibo = (profile->platform() == PsionPlatform::SIBO);

    // EPOC (Series 5/5mx) organizer sync is NOT implemented and is disabled to
    // protect device data. The EpocParser reads/writes a fabricated format that
    // does not match real EPOC files (Contacts.cdb is a DBMS/permanent file
    // store; Agenda lives at C:\Documents\Agenda in its own format), and the
    // push step would upload empty fabricated files over the real Contacts.cdb.
    // Refuse the whole operation rather than risk overwriting the user's data.
    if (!isSibo) {
        QMessageBox::warning(this, tr("Organizer Sync"),
            tr("Organizer sync is not yet supported for EPOC (Series 5/5mx) devices, "
               "so it has been disabled to protect your device data.\n\n"
               "The current build cannot read the real Contacts/Agenda files, and "
               "syncing would have overwritten them with empty files. SIBO (Series 3) "
               "sync is unaffected."));
        m_statusLabel->setText(tr("Organizer sync is not available for EPOC devices yet."));
        return;
    }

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
        relevantFiles << siboAgendaRemote;
        if (!m_selectedDataFile.isEmpty())
            relevantFiles << m_selectedDataFile;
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
        // filename-based dispatch routes it to the agenda parser; the contacts
        // copy keeps the selected Data file's own name (any .DBF parses as Data).
        // The contacts entry is omitted when no Data file is selected/available.
        if (!m_selectedDataFile.isEmpty())
            filesToSync.append({ m_selectedDataFile,
                                 tmpDir + QLatin1Char('/') + siboRemoteBaseName(m_selectedDataFile) });
        filesToSync.append({ siboAgendaRemote, tmpDir + QLatin1String("/AGENDA.DBF") });
    } else {
        filesToSync = {
            { QStringLiteral("C:\\System\\Data\\Contacts.cdb"), tmpDir + QLatin1String("/Contacts.cdb") },
            { QStringLiteral("C:\\System\\Data\\Calendar"),     tmpDir + QLatin1String("/Calendar") },
        };
    }

    QList<OrganizerEntry*> deviceContacts;
    QList<OrganizerEntry*> deviceAppointments;
    QList<OrganizerEntry*> deviceTodos;
    SiboParser::DataSchema deviceDataSchema;   // schema of the contacts Data file

    for (int i = 0; i < filesToSync.size(); ++i) {
        const QString remote = filesToSync.at(i).first;
        const QString local = filesToSync.at(i).second;
        const QByteArray remotePath = remote.toLocal8Bit();
        const QByteArray localPath = local.toLocal8Bit();

        auto copyErr = fs->copyFromPsion(remotePath.constData(),
                                         localPath.constData(),
                                         nullptr,
                                         &organizerTransferTick);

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
                                        &organizerTransferTick);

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
                                            &organizerTransferTick);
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
                // Merge the device's lists in: keep app-side names (so renames and
                // newly-created lists survive) and add any list new on the device.
                const QMap<quint8, QString> deviceLists = parser.todoLists();
                bool listsChanged = false;
                for (auto it = deviceLists.constBegin(); it != deviceLists.constEnd(); ++it) {
                    if (!m_todoListNames.contains(it.key())) {
                        m_todoListNames.insert(it.key(), it.value());
                        listsChanged = true;
                    }
                }
                if (listsChanged)
                    m_store.setSetting(QStringLiteral("todo_lists"),
                                       serializeTodoLists(m_todoListNames));
            } else if (!parser.dataSchema().isEmpty()) {
                deviceDataSchema = parser.dataSchema();   // the contacts Data file's columns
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
                         m_lastPushed,
                         &mergedContacts,
                         &contactStats)
        || !mergeEntryLists(this,
                            tr("appointment"),
                            localAppointments,
                            deviceAppointments,
                            m_lastPushed,
                            &mergedAppointments,
                            &appointmentStats)
        || !mergeEntryLists(this,
                            tr("todo"),
                            localTodos,
                            deviceTodos,
                            m_lastPushed,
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
        if (!pushMergedSiboToDevice(siboAgendaRemote, m_selectedDataFile,
                                    mergedContacts, mergedAppointments, mergedTodos)) {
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

    // Remember the *content* we just pushed (identity key -> fingerprint) as the
    // base for the next sync's 3-way merge: it lets us tell which side changed an
    // entry, and distinguishes a genuinely-new device entry from the stale copy
    // of an entry that was edited here.
    m_lastPushed.clear();
    auto recordBase = [this](OrganizerEntry *e) {
        m_lastPushed.insert(entryIdentityKey(e), entryPayloadFingerprint(e));
    };
    for (OrganizerEntry *e : mergedContacts)     recordBase(e);
    for (OrganizerEntry *e : mergedAppointments) recordBase(e);
    for (OrganizerEntry *e : mergedTodos)        recordBase(e);

    // Render the contacts table with the device file's actual columns (and
    // remember the schema so it persists for offline viewing).
    if (!deviceDataSchema.isEmpty())
        applyContactsSchema(deviceDataSchema.labels, deviceDataSchema.fieldTypes, true);

    m_contactsModel->setEntries(mergedContacts);
    m_appointmentsModel->setEntries(mergedAppointments);
    m_todosModel->setEntries(mergedTodos);

    m_calendarEntries = mergedAppointments;
    for (OrganizerEntry *todo : mergedTodos)
        m_calendarEntries.append(todo);

    refreshCalendarDayView();
    m_calendarDirty = false;

    saveToStore();   // persist the merged result + new sync snapshot locally

    // Record the successful sync on the profile (shown on the dashboard).
    if (auto *profile = m_connectionManager->activeProfile())
        profile->setLastSynced(QDateTime::currentDateTime());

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

QStringList OrganizerWidget::currentContactColumnLabels() const
{
    QStringList labels;
    for (int c = 0; c < m_contactsModel->columnCount(); ++c)
        labels << m_contactsModel->headerData(c, Qt::Horizontal).toString();
    return labels;
}

void OrganizerWidget::applyDeviceCodePage(const QByteArray &codecName)
{
    PsionText::setCodePage(codecName);
    if (m_store.isOpen())
        m_store.setSetting(QStringLiteral("device_codepage"), QString::fromLatin1(codecName));
    populateEncodingCombo();   // keep the toolbar picker in sync (e.g. set via import)
}

void OrganizerWidget::populateEncodingCombo()
{
    if (!m_encodingCombo) return;
    QSignalBlocker block(m_encodingCombo);
    m_encodingCombo->clear();
    for (const auto &p : PsionText::availableCodePages())
        m_encodingCombo->addItem(p.first, p.second);
    const int idx = m_encodingCombo->findData(PsionText::codePage());
    m_encodingCombo->setCurrentIndex(idx >= 0 ? idx : 0);
}

void OrganizerWidget::setupResizableColumns(QTableView *view)
{
    // Multi-row selection so the Delete action can remove several records at once.
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);

    QHeaderView *h = view->horizontalHeader();
    h->setSectionResizeMode(QHeaderView::Interactive);   // user-adjustable widths
    h->setStretchLastSection(false);
    connect(h, &QHeaderView::sectionResized, this, [this, view](int, int, int) {
        if (m_restoringColumns) return;
        m_columnSavePending = view;
        m_columnSaveTimer->start();
    });
}

QString OrganizerWidget::columnStateKey(QTableView *view) const
{
    // Contacts are per Data file (each DBF has its own columns); the agenda views
    // are per profile.
    if (view == m_contactsView)     return QStringLiteral("colstate:contacts:") + m_selectedDataFile;
    if (view == m_appointmentsView) return QStringLiteral("colstate:appointments");
    if (view == m_todosView)        return QStringLiteral("colstate:todos");
    if (view == m_calendarDayView)  return QStringLiteral("colstate:calendar");
    return QString();
}

void OrganizerWidget::saveColumnState(QTableView *view)
{
    if (!view || m_restoringColumns || !m_store.isOpen()) return;
    const QString key = columnStateKey(view);
    if (key.isEmpty()) return;
    m_store.setSetting(key,
        QString::fromLatin1(view->horizontalHeader()->saveState().toBase64()));
}

void OrganizerWidget::restoreColumnState(QTableView *view)
{
    if (!view || !m_store.isOpen()) return;
    const QString key = columnStateKey(view);
    if (key.isEmpty()) return;
    const QByteArray state = QByteArray::fromBase64(m_store.setting(key).toLatin1());

    m_restoringColumns = true;   // don't re-persist the widths we're applying
    if (!state.isEmpty())
        view->horizontalHeader()->restoreState(state);
    else
        view->resizeColumnsToContents();   // sensible first-time layout
    m_restoringColumns = false;
}

void OrganizerWidget::restoreAllColumnStates()
{
    restoreColumnState(m_contactsView);
    restoreColumnState(m_appointmentsView);
    restoreColumnState(m_todosView);
    restoreColumnState(m_calendarDayView);
}

void OrganizerWidget::onExportVcf()
{
    // Without a Data-file schema there are no columns to map (e.g. EPOC contacts);
    // fall back to the legacy role-field export.
    if (!m_contactsModel->hasDataColumns()) {
        const QString path = QFileDialog::getSaveFileName(
            this, tr("Export vCard"), {}, tr("vCard (*.vcf)"));
        if (path.isEmpty()) return;
        VCalExporter exp;
        if (!exp.exportToVcf(m_contactsModel->entries(), path))
            QMessageBox::warning(this, tr("Export Failed"), exp.errorString());
        else
            m_statusLabel->setText(tr("Exported to %1").arg(path));
        return;
    }

    const QStringList labels = currentContactColumnLabels();
    const QString key = QStringLiteral("vcard_map:") + m_selectedDataFile;
    VCardMapper::Mapping map = m_store.isOpen()
        ? VCardMapper::deserialize(m_store.setting(key)) : VCardMapper::Mapping{};
    if (map.isEmpty()) map = VCardMapper::autoMap(labels);

    VCardFieldMapDialog dlg(labels, map, /*importing=*/false, this);
    if (dlg.exec() != QDialog::Accepted) return;
    map = dlg.mapping();
    if (m_store.isOpen()) m_store.setSetting(key, VCardMapper::serialize(map));

    const QString path = QFileDialog::getSaveFileName(
        this, tr("Export vCard"), {}, tr("vCard (*.vcf)"));
    if (path.isEmpty()) return;

    QString err;
    if (!VCardMapper::exportVcf(m_contactsModel->entries(), map, path, &err))
        QMessageBox::warning(this, tr("Export Failed"), err);
    else
        m_statusLabel->setText(tr("Exported contacts to %1").arg(path));
}

void OrganizerWidget::onImportVcf()
{
    if (!m_contactsModel->hasDataColumns()) {
        QMessageBox::information(this, tr("Import vCard"),
            tr("Select a Data file and sync once first, so the contact fields are "
               "known and imported records can be mapped to them."));
        return;
    }

    const QString path = QFileDialog::getOpenFileName(
        this, tr("Import vCard"), {}, tr("vCard (*.vcf)"));
    if (path.isEmpty()) return;

    ImportEncodingDialog enc(PsionText::codePage(), this);
    if (enc.exec() != QDialog::Accepted) return;
    applyDeviceCodePage(enc.targetCodec());
    const QByteArray sourceCodec = enc.sourceCodec();

    const QStringList labels = currentContactColumnLabels();
    const QString key = QStringLiteral("vcard_map:") + m_selectedDataFile;
    VCardMapper::Mapping map = m_store.isOpen()
        ? VCardMapper::deserialize(m_store.setting(key)) : VCardMapper::Mapping{};
    if (map.isEmpty()) map = VCardMapper::autoMap(labels);

    VCardFieldMapDialog dlg(labels, map, /*importing=*/true, this);
    if (dlg.exec() != QDialog::Accepted) return;
    map = dlg.mapping();
    if (m_store.isOpen()) m_store.setSetting(key, VCardMapper::serialize(map));

    QString err;
    const QList<OrganizerEntry*> imported =
        VCardMapper::importVcf(path, map, m_contactsModel->columnCount(), &err, sourceCodec);
    if (imported.isEmpty()) {
        m_statusLabel->setText(err.isEmpty() ? tr("No contacts found in %1").arg(path) : err);
        if (!err.isEmpty()) QMessageBox::warning(this, tr("Import Failed"), err);
        return;
    }

    // Detect duplicates by name and ask the user which copy to keep. A
    // per-conflict prompt offers "Apply to all remaining" so they need only
    // decide once if every conflict resolves the same way.
    QList<OrganizerEntry*> current = m_contactsModel->entries();
    QHash<QString, int> indexByName;
    for (int i = 0; i < current.size(); ++i)
        indexByName.insert(contactNameKey(current.at(i)), i);

    auto contactDesc = [](const OrganizerEntry *e) {
        QStringList p;
        if (!e->summary().isEmpty()) p << e->summary();
        const QString phone = e->field(QStringLiteral("phone")).toString();
        const QString email = e->field(QStringLiteral("email")).toString();
        if (!phone.isEmpty()) p << phone;
        if (!email.isEmpty()) p << email;
        return p.join(QStringLiteral(" · "));
    };

    int globalUseImported = -1;   // -1 ask, 0 keep existing, 1 use imported
    bool cancelled = false;
    struct Resolution { OrganizerEntry *imp; int existingIdx; bool useImported; };
    QList<Resolution> resolutions;

    for (OrganizerEntry *imp : imported) {
        const int existingIdx = indexByName.value(contactNameKey(imp), -1);
        if (existingIdx < 0) {                       // no clash: a new contact
            resolutions.append({imp, -1, true});
            continue;
        }
        bool useImported;
        if (globalUseImported >= 0) {
            useImported = (globalUseImported == 1);
        } else {
            QMessageBox box(this);
            box.setIcon(QMessageBox::Question);
            box.setWindowTitle(tr("Contact already exists"));
            box.setText(tr("A contact named \"%1\" already exists.").arg(imp->summary()));
            box.setInformativeText(tr("Existing: %1\nImported: %2\n\nWhich do you want to keep?")
                                       .arg(contactDesc(current.at(existingIdx)), contactDesc(imp)));
            auto *keepBtn = box.addButton(tr("Keep Existing"), QMessageBox::NoRole);
            auto *useBtn = box.addButton(tr("Use Imported"), QMessageBox::YesRole);
            box.addButton(QMessageBox::Cancel);
            auto *applyAll = new QCheckBox(tr("Apply to all remaining conflicts"), &box);
            box.setCheckBox(applyAll);
            box.exec();
            if (box.clickedButton() == box.button(QMessageBox::Cancel)) { cancelled = true; break; }
            useImported = (box.clickedButton() == useBtn);
            Q_UNUSED(keepBtn);
            if (applyAll->isChecked()) globalUseImported = useImported ? 1 : 0;
        }
        resolutions.append({imp, existingIdx, useImported});
    }

    if (cancelled) {
        qDeleteAll(imported);   // none were placed into the model yet
        m_statusLabel->setText(tr("vCard import cancelled."));
        return;
    }

    int added = 0, replaced = 0, kept = 0;
    QList<OrganizerEntry*> toDelete;
    for (const Resolution &r : resolutions) {
        if (r.existingIdx < 0) {
            current.append(r.imp);
            ++added;
        } else if (r.useImported) {
            toDelete << current.at(r.existingIdx);   // discard the replaced original
            current[r.existingIdx] = r.imp;
            ++replaced;
        } else {
            toDelete << r.imp;                       // discard the imported copy
            ++kept;
        }
    }

    m_contactsModel->setEntries(current);
    qDeleteAll(toDelete);   // safe: contacts are referenced only by this model
    saveToStore();
    m_statusLabel->setText(tr("Imported: %1 new, %2 replaced, %3 kept existing. Press Sync.")
                               .arg(added).arg(replaced).arg(kept));
}

void OrganizerWidget::onImportIcs()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Import iCalendar"), {}, tr("iCalendar (*.ics)"));
    if (path.isEmpty()) return;

    ImportEncodingDialog enc(PsionText::codePage(), this);
    if (enc.exec() != QDialog::Accepted) return;
    applyDeviceCodePage(enc.targetCodec());

    VCalExporter imp;
    const QList<OrganizerEntry*> entries = imp.importFromIcs(path, enc.sourceCodec());
    if (entries.isEmpty()) {
        const QString err = imp.errorString();
        m_statusLabel->setText(err.isEmpty() ? tr("No events found in %1").arg(path) : err);
        if (!err.isEmpty()) QMessageBox::warning(this, tr("Import Failed"), err);
        return;
    }

    QList<OrganizerEntry*> appts = m_appointmentsModel->entries();
    QList<OrganizerEntry*> todos = m_todosModel->entries();
    // Skip events that already exist (same summary + date) so re-importing the
    // same file is idempotent rather than duplicating everything.
    QSet<QString> seen;
    for (OrganizerEntry *e : appts) seen.insert(entryIdentityKey(e));
    for (OrganizerEntry *e : todos) seen.insert(entryIdentityKey(e));

    int nAppts = 0, nTodos = 0, nSkipped = 0;
    for (OrganizerEntry *e : entries) {
        const QString key = entryIdentityKey(e);
        if (seen.contains(key)) { delete e; ++nSkipped; continue; }
        seen.insert(key);
        if (e->type() == OrganizerEntry::Type::Todo) { todos << e; ++nTodos; }
        else                                         { appts << e; ++nAppts; }
    }
    m_appointmentsModel->setEntries(appts);
    m_todosModel->setEntries(todos);
    m_calendarEntries = appts;
    for (OrganizerEntry *t : todos) m_calendarEntries.append(t);
    refreshCalendarDayView();
    saveToStore();
    QString status = tr("Imported %1 events, %2 to-dos. Press Sync to push them to the device.")
                         .arg(nAppts).arg(nTodos);
    if (nSkipped > 0)
        status += tr(" (%1 already present, skipped.)").arg(nSkipped);
    m_statusLabel->setText(status);
}

void OrganizerWidget::onManageTodoLists()
{
    TodoListsDialog dlg(m_todoListNames, this);
    if (dlg.exec() != QDialog::Accepted) return;

    m_todoListNames = dlg.lists();
    if (m_store.isOpen())
        m_store.setSetting(QStringLiteral("todo_lists"), serializeTodoLists(m_todoListNames));

    // Refresh each to-do's display name so renames show immediately; the agenda
    // type-9 records are reconciled on the next sync.
    for (OrganizerEntry *e : m_todosModel->entries()) {
        const int code = e->field(QStringLiteral("siboTodoListCode")).toInt();
        if (m_todoListNames.contains(static_cast<quint8>(code)))
            e->setField(QStringLiteral("todoListName"),
                        m_todoListNames.value(static_cast<quint8>(code)));
    }
    m_todosModel->refresh();
    saveToStore();
    m_statusLabel->setText(tr("To-do lists updated. Sync to write them to the device."));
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
        entry->setPriority(1);   // highest priority, so it isn't hidden by the Psion's priority filter
        // Attach to the first known to-do list so it appears on the device (an
        // unassigned to-do isn't shown in any list on the Psion). Set both the
        // internal code (for writeback) and the display name (for the List column).
        if (!m_todoListNames.isEmpty()) {
            const quint8 code = m_todoListNames.firstKey();
            entry->setField(QStringLiteral("siboTodoListCode"), static_cast<int>(code));
            entry->setField(QStringLiteral("todoListName"), m_todoListNames.value(code));
        }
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
    const QDate day = (useCalendarDate && m_calendarPanel)
                          ? m_calendarPanel->selectedDate()
                          : QDate();
    OrganizerEntry *entry = createDefaultEntry(type, day);
    if (!entry) return;

    // Edit the new entry first; only keep it if the user confirms (Cancel
    // discards it rather than leaving a blank record in the table).
    bool accepted = false;
    if (type == OrganizerEntry::Type::Contact) {
        accepted = editContactRecord(entry);
    } else {
        EventEditorDialog dlg(entry, m_todoListNames, this);
        accepted = (dlg.exec() == QDialog::Accepted);
    }
    if (!accepted) {
        delete entry;
        return;
    }

    model->addEntry(entry);

    if (model == m_appointmentsModel || model == m_todosModel) {
        m_calendarEntries.append(entry);
        refreshCalendarDayView();
    }
    saveToStore();
    m_statusLabel->setText(tr("Entry added."));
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

bool OrganizerWidget::confirmDeletion(int count)
{
    return QMessageBox::question(this, tr("Delete Records"),
        tr("Delete %1 selected record%2? This cannot be undone.")
            .arg(count).arg(count == 1 ? QString() : QStringLiteral("s")),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
}

// Collect the distinct entries for a view's selected rows (falling back to the
// current row), removing each pointer only once.
static QList<OrganizerEntry*> selectedEntries(QTableView *view, OrganizerModel *model)
{
    QList<OrganizerEntry*> out;
    QSet<OrganizerEntry*> seen;
    QModelIndexList rows = view->selectionModel() ? view->selectionModel()->selectedRows()
                                                  : QModelIndexList{};
    if (rows.isEmpty() && view->currentIndex().isValid())
        rows << view->currentIndex();
    for (const QModelIndex &idx : rows) {
        OrganizerEntry *e = model->entryAt(idx.row());
        if (e && !seen.contains(e)) { seen.insert(e); out << e; }
    }
    return out;
}

void OrganizerWidget::deleteFromModelSelection(QTableView *view, OrganizerModel *model)
{
    if (!view || !model) return;
    const QList<OrganizerEntry*> selected = selectedEntries(view, model);
    if (selected.isEmpty()) return;
    if (!confirmDeletion(selected.size())) return;

    m_bulkOp = true;                 // one save at the end, not one per record
    for (OrganizerEntry *e : selected)
        removeFromSourceModels(e);   // by pointer, so row shifts don't matter
    m_bulkOp = false;
    refreshCalendarDayView();        // rebuilds the day view from m_calendarEntries
    saveToStore();
    m_statusLabel->setText(tr("Deleted %1 record(s).").arg(selected.size()));
    qDeleteAll(selected);            // safe: all references cleared above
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
    const QList<OrganizerEntry*> selected = selectedEntries(m_calendarDayView, m_calendarDayModel);
    if (selected.isEmpty()) return;
    if (!confirmDeletion(selected.size())) return;

    m_bulkOp = true;
    for (OrganizerEntry *e : selected)
        removeFromSourceModels(e);
    m_bulkOp = false;
    refreshCalendarDayView();
    saveToStore();
    m_statusLabel->setText(tr("Deleted %1 record(s).").arg(selected.size()));
    qDeleteAll(selected);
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

// Whether an entry falls on `date`, expanding recurrence (repeatType/interval/
// end + weekly weekday mask, decoded from the agenda type-5 record on parse).
static bool entryOccursOn(const OrganizerEntry *e, const QDate &date)
{
    if (!e) return false;
    const QDate start = e->startDateTime().date();
    if (!start.isValid() || !date.isValid()) return false;
    if (date == start) return true;

    const QVariant rt = e->field(QStringLiteral("repeatType"));
    if (!rt.isValid()) return false;            // not recurring → only its start date
    if (date < start) return false;
    const QDate end = e->field(QStringLiteral("repeatEndDate")).toDate();
    if (end.isValid() && date > end) return false;

    const int interval = qMax(1, e->field(QStringLiteral("repeatInterval")).toInt());
    switch (rt.toInt()) {
    case 0: {   // daily
        const qint64 days = start.daysTo(date);
        return days >= 0 && (days % interval) == 0;
    }
    case 1: {   // weekly (on the weekday mask, every `interval` weeks)
        int mask = e->field(QStringLiteral("repeatWeekdays")).toInt();
        if (mask == 0) mask = 1 << (start.dayOfWeek() - 1);   // default: start's weekday
        if (!((mask >> (date.dayOfWeek() - 1)) & 1)) return false;
        const QDate startWeek = start.addDays(-(start.dayOfWeek() - 1));
        const QDate dateWeek  = date.addDays(-(date.dayOfWeek() - 1));
        const qint64 weeks = startWeek.daysTo(dateWeek) / 7;
        return weeks >= 0 && (weeks % interval) == 0;
    }
    case 2: {   // monthly by date
        if (date.day() != start.day()) return false;
        const int months = (date.year() - start.year()) * 12 + (date.month() - start.month());
        return months >= 0 && (months % interval) == 0;
    }
    case 3: {   // monthly by day (e.g. "2nd Tuesday", "last Friday")
        const QByteArray masks = e->field(QStringLiteral("repeatMonthlyMasks")).toByteArray();
        if (masks.size() < 5) return false;
        const int months = (date.year() - start.year()) * 12 + (date.month() - start.month());
        if (months < 0 || (months % interval) != 0) return false;
        const int weekday = date.dayOfWeek() - 1;          // 0 = Mon … 6 = Sun
        const int nth = (date.day() - 1) / 7;              // 0 = 1st … 3 = 4th, 4 = 5th
        const bool isLast = (date.day() + 7 > date.daysInMonth());
        auto weekdaySet = [&](int weekIdx) {
            return (static_cast<quint8>(masks.at(weekIdx)) >> weekday) & 1;
        };
        // masks index: 0=1st, 1=2nd, 2=3rd, 3=4th, 4=last.
        if (nth <= 3 && weekdaySet(nth)) return true;
        if (isLast && weekdaySet(4)) return true;
        return false;
    }
    case 4: {   // annually
        if (date.day() != start.day() || date.month() != start.month()) return false;
        const int years = date.year() - start.year();
        return years >= 0 && (years % interval) == 0;
    }
    default:
        return false;
    }
}

void OrganizerWidget::refreshCalendarDayView()
{
    const QDate selectedDate = m_calendarPanel->selectedDate();
    QList<OrganizerEntry*> dayEntries;
    for (auto *entry : m_calendarEntries) {
        if (entryOccursOn(entry, selectedDate))
            dayEntries.append(entry);
    }
    m_calendarDayModel->setEntries(dayEntries);
    recomputeCalendarFlags();
}

void OrganizerWidget::recomputeCalendarFlags()
{
    if (!m_calendarPanel) return;
    const QDate from = m_calendarPanel->rangeStart();
    const QDate to   = m_calendarPanel->rangeEnd();
    const quint8 all = EventCalendarWidget::Appointment
                     | EventCalendarWidget::Todo
                     | EventCalendarWidget::Anniversary;
    QMap<QDate, quint8> flags;
    for (QDate d = from; d <= to; d = d.addDays(1)) {
        quint8 f = 0;
        for (auto *e : m_calendarEntries) {
            if (!entryOccursOn(e, d)) continue;
            switch (e->type()) {
            case OrganizerEntry::Type::Todo:        f |= EventCalendarWidget::Todo; break;
            case OrganizerEntry::Type::Anniversary: f |= EventCalendarWidget::Anniversary; break;
            default:                                f |= EventCalendarWidget::Appointment; break;
            }
            if (f == all) break;
        }
        if (f) flags.insert(d, f);
    }
    m_calendarPanel->setEventFlags(flags);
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

QStringList OrganizerWidget::discoverSiboDataFiles() const
{
    auto *conn = m_connectionManager ? m_connectionManager->connection() : nullptr;
    RFSV *fs = conn ? conn->rfsvHandle() : nullptr;
    if (!fs) return {};

    // Data-app databases live in the \DAT directory on any drive (docs/Psionics/
    // dbf.fmt). Enumerate the present drives and list each drive's \DAT for .DBF
    // files, so the user can pick whichever database holds their contacts.
    uint32_t drives = 0;
    if (fs->devlist(drives) != RFSV::E_PSI_GEN_NONE)
        return {};

    QStringList found;
    for (int d = 0; d < 26; ++d) {
        if (!(drives & (1u << d))) continue;
        const QString dir = QStringLiteral("%1:\\DAT\\").arg(QChar(QLatin1Char('A' + d)));
        PlpDir entries;
        if (fs->dir(dir.toLocal8Bit().constData(), entries) != RFSV::E_PSI_GEN_NONE)
            continue;
        for (PlpDirent &entry : entries) {
            if ((entry.getAttr() & RFSV::PSI_A_DIR) != 0) continue;
            const QString name = QString::fromStdString(entry.getName()).trimmed();
            if (name.toUpper().endsWith(QLatin1String(".DBF")))
                found << (dir + name);
        }
    }
    found.sort(Qt::CaseInsensitive);
    return found;
}

void OrganizerWidget::populateDataFileCombo()
{
    const QStringList files = discoverSiboDataFiles();

    // activated() (not currentIndexChanged) drives onDataFileChanged, so filling
    // the combo and setting its index here does not trigger a reload.
    m_dataFileCombo->clear();
    m_dataFileCombo->addItems(files);
    m_dataFileCombo->setEnabled(!files.isEmpty());

    if (files.isEmpty()) {
        m_selectedDataFile.clear();
        return;
    }

    // Restore the saved choice if it still exists; otherwise prefer the default
    // DATA.DBF, falling back to the first discovered file.
    QString chosen = m_selectedDataFile.isEmpty()
                         ? m_store.setting(QStringLiteral("selected_data_file"))
                         : m_selectedDataFile;
    if (!files.contains(chosen)) {
        chosen.clear();
        for (const QString &f : files) {
            if (f.endsWith(QLatin1String("DATA.DBF"), Qt::CaseInsensitive)) { chosen = f; break; }
        }
        if (chosen.isEmpty()) chosen = files.first();
    }
    m_dataFileCombo->setCurrentText(chosen);

    if (chosen != m_selectedDataFile) {
        m_selectedDataFile = chosen;
        m_store.setSetting(QStringLiteral("selected_data_file"), chosen);
        loadFromStore();   // reload contacts + sync tie scoped to the chosen file
    }
}

void OrganizerWidget::onDataFileChanged()
{
    const QString newFile = m_dataFileCombo->currentText();
    if (newFile.isEmpty() || newFile == m_selectedDataFile) return;

    // Persist the current file's contacts + tie, switch, then reload the new
    // file's data so each Data file keeps its own contacts and sync base.
    saveToStore();
    m_selectedDataFile = newFile;
    m_store.setSetting(QStringLiteral("selected_data_file"), newFile);
    loadFromStore();
    refreshSelectedDataFileFromDevice();   // pick up this file's real columns from the device
    m_statusLabel->setText(tr("Contacts now using %1.").arg(newFile));
}

void OrganizerWidget::refreshSelectedDataFileFromDevice()
{
    auto *conn = m_connectionManager ? m_connectionManager->connection() : nullptr;
    RFSV *fs = conn ? conn->rfsvHandle() : nullptr;
    auto *profile = m_connectionManager ? m_connectionManager->activeProfile() : nullptr;
    if (!fs || !profile || profile->platform() != PsionPlatform::SIBO
        || m_selectedDataFile.isEmpty())
        return;

    // If this file's schema is already cached, the contacts table renders correctly
    // from the store — skip the (potentially large) device download so connecting
    // stays fast. A full Sync merges any device-side changes. Only the first
    // encounter with a file needs the on-connect download (to learn its columns).
    if (m_store.isOpen()
        && !m_store.setting(QStringLiteral("schema:") + m_selectedDataFile).isEmpty())
        return;

    const QString tmpDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation)
                           + QLatin1String("/psiconnect-sync");
    QDir().mkpath(tmpDir);
    const QString local = tmpDir + QLatin1Char('/') + siboRemoteBaseName(m_selectedDataFile);

    const QByteArray remoteB = m_selectedDataFile.toLocal8Bit();
    const QByteArray localB = local.toLocal8Bit();
    // First-time download: pump the event loop for responsiveness, and mark the
    // device busy so the dashboard's device-info worker defers (the connection is
    // not reentrant) rather than colliding mid-transfer.
    m_connectionManager->setDeviceBusy(true);
    const auto err = fs->copyFromPsion(remoteB.constData(), localB.constData(),
                                       nullptr, &organizerTransferTick);
    m_connectionManager->setDeviceBusy(false);
    if (static_cast<int>(err) != 0) {
        // Locked/absent: leave the locally-cached view untouched. A full Sync will
        // surface and resolve any access problem.
        qWarning().noquote() << "[DataFile] refresh skipped (download err="
                             << static_cast<int>(err) << ") for" << m_selectedDataFile;
        return;
    }

    SiboParser parser;
    const QList<OrganizerEntry*> entries = parser.parse(local);
    const SiboParser::DataSchema schema = parser.dataSchema();
    if (!schema.isEmpty())
        applyContactsSchema(schema.labels, schema.fieldTypes, true);

    // Merge device contacts into the current (store-loaded) view: keep the local
    // copy for matching records (preserving unsynced edits) and import any record
    // present only on the device. This never uploads — Sync does the authoritative
    // two-way merge and writeback.
    QList<OrganizerEntry*> merged = m_contactsModel->entries();
    QSet<QString> haveKeys;
    for (OrganizerEntry *e : merged) haveKeys.insert(entryIdentityKey(e));
    for (OrganizerEntry *parsed : entries) {
        if (!parsed || parsed->type() != OrganizerEntry::Type::Contact) continue;
        const QString key = entryIdentityKey(parsed);
        if (haveKeys.contains(key)) continue;
        if (OrganizerEntry *e = cloneOrganizerEntry(parsed)) {
            merged.append(e);
            haveKeys.insert(key);
        }
    }
    m_contactsModel->setEntries(merged);
    saveToStore();
}

namespace {
// Calls a callback when its watched widget loses focus. Used to commit a
// QPlainTextEdit (which has no editingFinished signal) when editing ends. It only
// overrides the virtual eventFilter, so it needs no Q_OBJECT / moc.
class FocusOutCommitter : public QObject
{
public:
    FocusOutCommitter(std::function<void()> cb, QObject *parent)
        : QObject(parent), m_cb(std::move(cb)) {}
protected:
    bool eventFilter(QObject *obj, QEvent *e) override
    {
        if (e->type() == QEvent::FocusOut) m_cb();
        return QObject::eventFilter(obj, e);
    }
    std::function<void()> m_cb;
};

// Build the stacked per-field editor for `model` row `row` into `form`, adapting
// each control to the field's DBF type (text / integer / decimal) and grouping
// unlabelled qstr runs into one multi-line box. Edits commit via `commit`.
// Shared by the contacts detail panel and the add-contact dialog.
void populateContactForm(QFormLayout *form, OrganizerModel *model, int row,
                         std::function<void(int, int, const QVariant&)> commit)
{
    while (form->rowCount() > 0)
        form->removeRow(0);
    if (!model || row < 0 || row >= model->rowCount())
        return;

    const int cols = model->columnCount();
    for (int c = 0; c < cols; ) {
        const QString caption = model->headerData(c, Qt::Horizontal).toString();
        const QModelIndex idx = model->index(row, c);

        // Psion Data "multi-line field": a labelled qstr field followed by one or
        // more *unlabelled* qstr fields is shown as a single multi-line box.
        if (model->hasDataColumns() && model->columnType(c) == 3) {
            QVector<int> group{ c };
            int n = c + 1;
            while (n < cols && model->columnType(n) == 3 && model->dataLabel(n).isEmpty()) {
                group.append(n);
                ++n;
            }
            if (group.size() > 1) {
                QStringList lines;
                for (int g : group)
                    lines << model->data(model->index(row, g), Qt::EditRole).toString();
                auto *edit = new QPlainTextEdit(lines.join(QLatin1Char('\n')));
                edit->setTabChangesFocus(true);
                const int rows = qBound(2, group.size(), 6);
                edit->setFixedHeight(edit->fontMetrics().lineSpacing() * rows + 12);
                auto *committer = new FocusOutCommitter([commit, edit, group, row]() {
                    const QStringList ls = edit->toPlainText().split(QLatin1Char('\n'));
                    for (int i = 0; i < group.size(); ++i) {
                        QString v = (i < ls.size()) ? ls.at(i) : QString();
                        if (i == group.size() - 1 && ls.size() > group.size())
                            v = QStringList(ls.mid(i)).join(QLatin1Char(' '));
                        commit(row, group.at(i), v.left(254));
                    }
                }, edit);
                edit->installEventFilter(committer);
                form->addRow(caption + QLatin1Char(':'), edit);
                c = n;
                continue;
            }
        }

        const QVariant value = model->data(idx, Qt::EditRole);
        QWidget *editor = nullptr;
        switch (model->columnType(c)) {
        case 0:     // word (unsigned 16-bit)
        case 1: {   // long (signed 32-bit)
            auto *spin = new QSpinBox;
            spin->setRange(model->columnType(c) == 0 ? 0 : -2147483647,
                           model->columnType(c) == 0 ? 65535 : 2147483647);
            spin->setValue(value.toInt());
            const int col = c;
            QObject::connect(spin, &QSpinBox::editingFinished,
                             [commit, row, col, spin]() { commit(row, col, spin->value()); });
            editor = spin;
            break;
        }
        case 2: {   // real (double)
            auto *spin = new QDoubleSpinBox;
            spin->setDecimals(4);
            spin->setRange(-1e12, 1e12);
            spin->setValue(value.toDouble());
            const int col = c;
            QObject::connect(spin, &QDoubleSpinBox::editingFinished,
                             [commit, row, col, spin]() { commit(row, col, spin->value()); });
            editor = spin;
            break;
        }
        default: {  // qstr (text)
            auto *line = new QLineEdit(value.toString());
            line->setMaxLength(254);   // DBF qstr field limit (1-byte length prefix)
            const int col = c;
            QObject::connect(line, &QLineEdit::editingFinished,
                             [commit, row, col, line]() { commit(row, col, line->text()); });
            editor = line;
            break;
        }
        }
        form->addRow(caption + QLatin1Char(':'), editor);
        ++c;
    }
}
} // namespace

void OrganizerWidget::updateContactDetail(int row)
{
    if (!m_contactDetailForm) return;
    // Commit edits back through the model without rebuilding the very panel
    // being edited.
    populateContactForm(m_contactDetailForm, m_contactsModel, row,
        [this](int r, int col, const QVariant &v) {
            m_suppressDetailRebuild = true;
            m_contactsModel->setData(m_contactsModel->index(r, col), v, Qt::EditRole);
            m_suppressDetailRebuild = false;
        });
}

bool OrganizerWidget::editContactRecord(OrganizerEntry *entry)
{
    // Edit a contact in a modal dialog that reuses the schema-adaptive per-field
    // editor. A throwaway single-row model carries the current Data file's schema
    // and the entry being edited; edits write straight into the entry.
    OrganizerModel temp(OrganizerModel::Contacts, nullptr);
    if (m_contactsModel->hasDataColumns()) {
        QStringList labels;
        QVector<quint8> types;
        for (int c = 0; c < m_contactsModel->columnCount(); ++c) {
            labels << m_contactsModel->dataLabel(c);
            types << m_contactsModel->columnType(c);
        }
        temp.setDataColumns(labels, types);
    }
    temp.setEntries({ entry });

    QDialog dlg(this);
    dlg.setWindowTitle(tr("Contact"));
    dlg.resize(360, 320);
    auto *root = new QVBoxLayout(&dlg);
    auto *scroll = new QScrollArea(&dlg);
    scroll->setWidgetResizable(true);
    auto *content = new QWidget(scroll);
    auto *form = new QFormLayout(content);
    scroll->setWidget(content);
    root->addWidget(scroll, 1);

    populateContactForm(form, &temp, 0, [&temp](int r, int col, const QVariant &v) {
        temp.setData(temp.index(r, col), v, Qt::EditRole);
    });

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    root->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted)
        return false;

    // Give the record a display summary derived from its data so it identifies
    // distinctly (the merge keys contacts by name); fall back to the role fields.
    QString summary;
    for (const QVariant &v : entry->field(QStringLiteral("siboDataValues")).toList()) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty()) { summary = s; break; }
    }
    if (summary.isEmpty()) {
        const QString last = entry->field(QStringLiteral("lastName")).toString();
        const QString first = entry->field(QStringLiteral("firstName")).toString();
        summary = (last + QLatin1Char(' ') + first).trimmed();
    }
    if (!summary.isEmpty())
        entry->setSummary(summary);
    return true;
}

void OrganizerWidget::applyContactsSchema(const QStringList &labels,
                                          const QVector<quint8> &types, bool persist)
{
    m_contactsModel->setDataColumns(labels, types);
    if (persist && m_store.isOpen() && !m_selectedDataFile.isEmpty())
        m_store.setSetting(QStringLiteral("schema:") + m_selectedDataFile,
                           serializeSchema(labels, types));
    restoreColumnState(m_contactsView);   // re-apply this file's saved column widths
}

void OrganizerWidget::loadContactsSchema()
{
    QStringList labels;
    QVector<quint8> types;
    if (m_store.isOpen() && !m_selectedDataFile.isEmpty()) {
        const QString json = m_store.setting(QStringLiteral("schema:") + m_selectedDataFile);
        if (!json.isEmpty())
            deserializeSchema(json, labels, types);
    }
    m_contactsModel->setDataColumns(labels, types);   // empty -> fixed Last/First/… columns
}

bool OrganizerWidget::pushMergedSiboToDevice(const QString &remoteAgendaPath,
                                             const QString &remoteContactsPath,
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
    // The contacts temp copy (downloaded earlier as the writeback template) is
    // named after the selected Data file; empty path means no Data file selected.
    const QString localContacts = remoteContactsPath.isEmpty()
                                      ? QString()
                                      : tmpDir + QLatin1Char('/') + siboRemoteBaseName(remoteContactsPath);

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
    QStringList failures;

    // Contacts and agenda are independent files: a problem with one must NOT
    // prevent the other from syncing (a contacts upload failure used to abort
    // before the agenda — and the to-dos — were ever written).

    // ── Contacts (Data file) ──────────────────────────────────────────────────
    // Writeback preserves the file's structure from the freshly-downloaded
    // original (the local temp copy). If that template is absent — the device
    // file didn't exist and its download was skipped — skip it rather than fail.
    if (!localContacts.isEmpty() && QFile::exists(localContacts)) {
        if (!parser.writeContacts(localContacts, contacts, localContacts)) {
            failures << tr("Contacts: %1").arg(parser.errorString());
        } else {
            const QByteArray localContactsPath = localContacts.toLocal8Bit();
            const QByteArray remoteContactsBytes = remoteContactsPath.toLocal8Bit();
            auto contactsErr = conn->rfsvHandle()->copyToPsion(
                localContactsPath.constData(), remoteContactsBytes.constData(), nullptr, &organizerTransferTick);
            if (static_cast<int>(contactsErr) != 0)
                failures << tr("Contacts upload failed (error %1)").arg(static_cast<int>(contactsErr));
        }
    } else if (!remoteContactsPath.isEmpty()) {
        skipped << remoteContactsPath;
    }

    // ── Agenda (appointments + to-dos) ────────────────────────────────────────
    if (QFile::exists(localAgenda)) {
        // localAgenda doubles as the structural template: writeAgenda reads it
        // fully before overwriting it.
        if (!parser.writeAgenda(localAgenda, appointments, todos, variant, localAgenda, m_todoListNames)) {
            failures << tr("Agenda: %1").arg(parser.errorString());
        } else {
            const QByteArray localAgendaPath = localAgenda.toLocal8Bit();
            const QByteArray remoteAgendaBytes = remoteAgendaPath.toLocal8Bit();
            auto err = conn->rfsvHandle()->copyToPsion(
                localAgendaPath.constData(), remoteAgendaBytes.constData(), nullptr, &organizerTransferTick);
            qWarning().noquote() << "[OrganizerSync] wrote agenda" << QFileInfo(localAgenda).size()
                                 << "bytes (appts=" << appointments.size()
                                 << "todos=" << todos.size() << ") -> upload err=" << static_cast<int>(err);
            if (static_cast<int>(err) != 0)
                failures << tr("Agenda upload failed (error %1)").arg(static_cast<int>(err));
        }
    } else {
        skipped << remoteAgendaPath;
    }

    if (!failures.isEmpty()) {
        QMessageBox::warning(this, tr("Organizer Sync"),
            tr("Some data could not be written to the device:\n%1").arg(failures.join(QLatin1Char('\n'))));
    }
    if (!skipped.isEmpty()) {
        QMessageBox::information(this, tr("Organizer Sync"),
            tr("These files don't exist on the device and were not written "
               "(create them in the matching app first):\n%1").arg(skipped.join(QLatin1Char('\n'))));
    }

    return failures.isEmpty();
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
        &organizerTransferTick);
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
        &organizerTransferTick);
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
