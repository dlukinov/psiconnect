#include "EventEditorDialog.h"
#include "organizer/OrganizerEntry.h"
#include "organizer/SiboParser.h"
#include "DateTimePickerDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateEdit>
#include <QDateTimeEdit>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

namespace {
// Recurrence combo index <-> SIBO repeat type (0=daily,1=weekly,2=monthly,4=annual).
enum { RepNone = 0, RepDaily, RepWeekly, RepMonthly, RepYearly };

// A small "open calendar picker" button bound to a date/time edit. Keeps direct
// keyboard entry in the field while offering a visual picker. `withTime` adds a
// time spinner (for QDateTimeEdit fields); date-only fields pass false.
QToolButton *makePickerButton(QDateTimeEdit *edit, bool withTime)
{
    auto *btn = new QToolButton(edit->parentWidget());
    btn->setText(QStringLiteral("\xF0\x9F\x93\x85"));   // 📅
    btn->setToolTip(QObject::tr("Pick from calendar…"));
    QObject::connect(btn, &QToolButton::clicked, btn, [edit, withTime]() {
        QDateTime dt = edit->dateTime();
        if (DateTimePickerDialog::pick(edit->window(), withTime, dt))
            edit->setDateTime(dt);
    });
    return btn;
}

int comboToRepeatType(int idx)
{
    switch (idx) {
    case RepDaily:   return 0;
    case RepWeekly:  return 1;
    case RepMonthly: return 2;
    case RepYearly:  return 4;
    default:         return -1;
    }
}

int repeatTypeToCombo(int type)
{
    switch (type) {
    case 0: return RepDaily;
    case 1: return RepWeekly;
    case 2: case 3: return RepMonthly;   // monthly-by-day shown as Monthly
    case 4: return RepYearly;
    default: return RepNone;
    }
}
} // namespace

EventEditorDialog::EventEditorDialog(OrganizerEntry *entry,
                                     const QMap<quint8, QString> &todoLists,
                                     QWidget *parent)
    : QDialog(parent)
    , m_entry(entry)
    , m_todoLists(todoLists)
{
    m_isTodo = entry && entry->type() == OrganizerEntry::Type::Todo;
    m_isAnniversary = entry && entry->type() == OrganizerEntry::Type::Anniversary;
    setWindowTitle(tr("Edit Entry"));
    buildUi();
    loadFromEntry();
}

void EventEditorDialog::buildUi()
{
    auto *root = new QVBoxLayout(this);

    auto *form = new QFormLayout;
    m_summary = new QLineEdit(this);
    form->addRow(tr("Summary:"), m_summary);

    if (m_isTodo) {
        auto *dueRow = new QHBoxLayout;
        m_dueEnabled = new QCheckBox(tr("Due"), this);
        m_due = new QDateEdit(this);
        m_due->setCalendarPopup(true);
        auto *duePick = makePickerButton(m_due, /*withTime=*/false);
        dueRow->addWidget(m_dueEnabled);
        dueRow->addWidget(m_due, 1);
        dueRow->addWidget(duePick);
        form->addRow(tr("Due date:"), dueRow);
        connect(m_dueEnabled, &QCheckBox::toggled, m_due, &QWidget::setEnabled);
        connect(m_dueEnabled, &QCheckBox::toggled, duePick, &QWidget::setEnabled);

        m_priority = new QSpinBox(this);
        m_priority->setRange(1, 9);
        form->addRow(tr("Priority:"), m_priority);

        m_completed = new QCheckBox(tr("Completed"), this);
        form->addRow(QString(), m_completed);

        // Only build the List control when lists are known; creating the combo
        // unconditionally (but adding it to the form only when populated) leaves a
        // stray, inactive combobox floating at the dialog's top-left corner.
        if (!m_todoLists.isEmpty()) {
            m_list = new QComboBox(this);
            for (auto it = m_todoLists.constBegin(); it != m_todoLists.constEnd(); ++it)
                m_list->addItem(it.value(), static_cast<int>(it.key()));
            form->addRow(tr("List:"), m_list);
        }
    } else {
        if (!m_isAnniversary) {
            m_allDay = new QCheckBox(tr("All day"), this);
            form->addRow(QString(), m_allDay);
        }
        m_start = new QDateTimeEdit(this);
        m_start->setCalendarPopup(true);
        m_start->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm"));
        auto *startRow = new QHBoxLayout;
        startRow->addWidget(m_start, 1);
        startRow->addWidget(makePickerButton(m_start, /*withTime=*/true));
        form->addRow(m_isAnniversary ? tr("Date:") : tr("Start:"), startRow);

        if (!m_isAnniversary) {
            m_end = new QDateTimeEdit(this);
            m_end->setCalendarPopup(true);
            m_end->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm"));
            auto *endRow = new QHBoxLayout;
            endRow->addWidget(m_end, 1);
            auto *endPick = makePickerButton(m_end, /*withTime=*/true);
            endRow->addWidget(endPick);
            form->addRow(tr("End:"), endRow);
            connect(m_allDay, &QCheckBox::toggled, endPick,
                    [endPick](bool on) { endPick->setEnabled(!on); });
            connect(m_allDay, &QCheckBox::toggled, this, [this](bool on) {
                m_end->setEnabled(!on);
                m_start->setDisplayFormat(on ? QStringLiteral("yyyy-MM-dd")
                                             : QStringLiteral("yyyy-MM-dd HH:mm"));
            });
        }
    }

    // Note: a SIBO Agenda entry has no separate "description" — its only free-text
    // is the single text line (the Summary) plus the optional Memo below. The
    // generic description field is left for the iCalendar/EPOC paths and is not
    // shown here, so the Memo is the one free-text field for a Psion entry.
    root->addLayout(form);

    // ── Style ────────────────────────────────────────────────────────────────
    auto *styleBox = new QGroupBox(tr("Style"), this);
    auto *styleRow = new QHBoxLayout(styleBox);
    m_bold = new QCheckBox(tr("Bold"), styleBox);
    m_italic = new QCheckBox(tr("Italic"), styleBox);
    m_underline = new QCheckBox(tr("Underline"), styleBox);
    m_crossedOut = new QCheckBox(m_isTodo ? tr("Done") : tr("Crossed out"), styleBox);
    styleRow->addWidget(m_bold);
    styleRow->addWidget(m_italic);
    styleRow->addWidget(m_underline);
    styleRow->addStretch();
    styleRow->addWidget(m_crossedOut);
    root->addWidget(styleBox);

    // ── Recurrence ──────────────────────────────────────────────────────────
    auto *repBox = new QGroupBox(tr("Repeat"), this);
    auto *repLayout = new QVBoxLayout(repBox);
    auto *repTop = new QHBoxLayout;
    m_repeatType = new QComboBox(repBox);
    m_repeatType->addItems({ tr("Does not repeat"), tr("Daily"), tr("Weekly"),
                             tr("Monthly"), tr("Yearly") });
    repTop->addWidget(m_repeatType);
    repTop->addWidget(new QLabel(tr("every"), repBox));
    m_interval = new QSpinBox(repBox);
    m_interval->setRange(1, 255);
    repTop->addWidget(m_interval);
    m_untilEnabled = new QCheckBox(tr("until"), repBox);
    m_until = new QDateEdit(repBox);
    m_until->setCalendarPopup(true);
    auto *untilPick = makePickerButton(m_until, /*withTime=*/false);
    repTop->addWidget(m_untilEnabled);
    repTop->addWidget(m_until, 1);
    repTop->addWidget(untilPick);
    repLayout->addLayout(repTop);

    auto *weekRow = new QHBoxLayout;
    const QStringList dayNames = { tr("Mon"), tr("Tue"), tr("Wed"), tr("Thu"),
                                   tr("Fri"), tr("Sat"), tr("Sun") };
    for (const QString &d : dayNames) {
        auto *cb = new QCheckBox(d, repBox);
        m_weekdays.append(cb);
        weekRow->addWidget(cb);
    }
    weekRow->addStretch();
    repLayout->addLayout(weekRow);
    root->addWidget(repBox);

    auto updateRepeatEnabled = [this, untilPick]() {
        const int type = comboToRepeatType(m_repeatType->currentIndex());
        const bool on = type >= 0;
        m_interval->setEnabled(on);
        m_untilEnabled->setEnabled(on);
        m_until->setEnabled(on && m_untilEnabled->isChecked());
        untilPick->setEnabled(on && m_untilEnabled->isChecked());
        for (QCheckBox *cb : m_weekdays) cb->setEnabled(on && type == 1);
    };
    connect(m_repeatType, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [updateRepeatEnabled](int) { updateRepeatEnabled(); });
    connect(m_untilEnabled, &QCheckBox::toggled, this, [this, untilPick](bool on) {
        const bool active = on && comboToRepeatType(m_repeatType->currentIndex()) >= 0;
        m_until->setEnabled(active);
        untilPick->setEnabled(active);
    });

    // ── Alarm ───────────────────────────────────────────────────────────────
    auto *alarmBox = new QGroupBox(tr("Alarm"), this);
    auto *alarmRow = new QHBoxLayout(alarmBox);
    m_alarmEnabled = new QCheckBox(tr("Alarm"), alarmBox);
    m_alarmMinutes = new QSpinBox(alarmBox);
    m_alarmMinutes->setRange(0, 46079);
    m_alarmMinutes->setSuffix(tr(" min before"));
    m_alarmSound = new QLineEdit(alarmBox);
    m_alarmSound->setPlaceholderText(tr("Sound name"));
    alarmRow->addWidget(m_alarmEnabled);
    alarmRow->addWidget(m_alarmMinutes);
    alarmRow->addWidget(m_alarmSound, 1);
    root->addWidget(alarmBox);
    connect(m_alarmEnabled, &QCheckBox::toggled, this, [this](bool on) {
        m_alarmMinutes->setEnabled(on);
        m_alarmSound->setEnabled(on);
    });

    // ── Memo ──────────────────────────────────────────────────────────────────
    // The memo is an embedded Word document; decode its text for viewing/editing
    // and rebuild it on accept (preserving the original styling components).
    {
        const QByteArray memoRaw = m_entry->field(QStringLiteral("siboMemoRaw")).toByteArray();
        m_memoOriginalText = SiboParser::memoToText(memoRaw, &m_memoEncrypted);

        auto *memoBox = new QGroupBox(tr("Memo"), this);
        auto *memoLayout = new QVBoxLayout(memoBox);
        m_memo = new QPlainTextEdit(memoBox);
        m_memo->setPlainText(m_memoOriginalText);
        if (m_memoEncrypted) {
            m_memo->setReadOnly(true);
            m_memo->setPlaceholderText(tr("Encrypted memo — cannot be displayed or edited."));
            auto *note = new QLabel(tr("This memo is password-protected; it is preserved unchanged on sync."), memoBox);
            note->setStyleSheet(QStringLiteral("color: gray;"));
            note->setWordWrap(true);
            memoLayout->addWidget(note);
        } else {
            m_memo->setPlaceholderText(tr("Memo text"));
        }
        m_memo->setMaximumHeight(100);
        memoLayout->addWidget(m_memo);
        root->addWidget(memoBox);
    }

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, [this]() { applyToEntry(); accept(); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void EventEditorDialog::loadFromEntry()
{
    const OrganizerEntry *e = m_entry;
    m_summary->setText(e->summary());

    if (m_isTodo) {
        const bool hasDue = e->startDateTime().isValid();
        m_dueEnabled->setChecked(hasDue);
        m_due->setDate(hasDue ? e->startDateTime().date() : QDate::currentDate());
        m_due->setEnabled(hasDue);
        m_priority->setValue(qBound(1, e->field(QStringLiteral("priority")).toInt(), 9));
        m_completed->setChecked(e->field(QStringLiteral("completed")).toBool());
        if (m_list) {
            const int code = e->field(QStringLiteral("siboTodoListCode")).toInt();
            const int idx = m_list->findData(code);
            if (idx >= 0) m_list->setCurrentIndex(idx);
        }
    } else {
        const QDateTime start = e->startDateTime().isValid() ? e->startDateTime()
                                                             : QDateTime::currentDateTime();
        m_start->setDateTime(start);
        if (m_allDay) {
            const auto *appt = dynamic_cast<const AppointmentEntry*>(e);
            const bool allDay = appt && appt->isAllDay();
            m_allDay->setChecked(allDay);
            if (m_end) {
                m_end->setDateTime(e->endDateTime().isValid() ? e->endDateTime()
                                                             : start.addSecs(3600));
                m_end->setEnabled(!allDay);
            }
        }
    }

    // Style + crossed out
    const int style = e->field(QStringLiteral("siboStyle")).toInt();
    m_bold->setChecked(style & 0x01);
    m_underline->setChecked(style & 0x02);
    m_italic->setChecked(style & 0x20);
    m_crossedOut->setChecked(m_isTodo ? e->field(QStringLiteral("completed")).toBool()
                                      : e->field(QStringLiteral("crossedOut")).toBool());

    // Recurrence
    const QVariant rt = e->field(QStringLiteral("repeatType"));
    m_repeatType->setCurrentIndex(rt.isValid() ? repeatTypeToCombo(rt.toInt()) : RepNone);
    m_interval->setValue(qBound(1, e->field(QStringLiteral("repeatInterval")).toInt(), 255));
    const QDate until = e->field(QStringLiteral("repeatEndDate")).toDate();
    m_untilEnabled->setChecked(until.isValid());
    m_until->setDate(until.isValid() ? until : QDate::currentDate().addYears(1));
    const int mask = e->field(QStringLiteral("repeatWeekdays")).toInt();
    for (int i = 0; i < m_weekdays.size(); ++i)
        m_weekdays[i]->setChecked((mask >> i) & 1);

    // Alarm
    const QByteArray alarm = e->field(QStringLiteral("siboAlarmRaw")).toByteArray();
    if (alarm.size() >= 11) {
        m_alarmEnabled->setChecked(true);
        const int minutes = static_cast<quint8>(alarm.at(0)) | (static_cast<quint8>(alarm.at(1)) << 8);
        m_alarmMinutes->setValue(minutes);
        const int len = static_cast<quint8>(alarm.at(2));
        m_alarmSound->setText(QString::fromLatin1(alarm.mid(3, qMin(len, 8))));
    } else {
        m_alarmMinutes->setEnabled(false);
        m_alarmSound->setEnabled(false);
    }

    // Trigger dependent-enable states.
    if (m_repeatType->currentIndex() == RepNone) {
        m_interval->setEnabled(false);
        m_untilEnabled->setEnabled(false);
        m_until->setEnabled(false);
    }
    for (int i = 0; i < m_weekdays.size(); ++i)
        m_weekdays[i]->setEnabled(comboToRepeatType(m_repeatType->currentIndex()) == 1);
}

void EventEditorDialog::applyToEntry()
{
    OrganizerEntry *e = m_entry;
    e->setSummary(m_summary->text());

    int assocType = 1;   // record type of the associated entry, for the repeat record
    if (m_isTodo) {
        if (m_dueEnabled->isChecked()) {
            const QTime t = e->startDateTime().time();
            e->setStartDateTime(QDateTime(m_due->date(), t.isValid() ? t : QTime(0, 0)));
        } else {
            e->setStartDateTime(QDateTime());
        }
        e->setField(QStringLiteral("priority"), m_priority->value());
        e->setField(QStringLiteral("completed"), m_completed->isChecked());
        if (m_list && m_list->count() > 0) {
            e->setField(QStringLiteral("siboTodoListCode"), m_list->currentData().toInt());
            e->setField(QStringLiteral("todoListName"), m_list->currentText());  // for the List column
        }
        assocType = 4;
    } else {
        const bool allDay = m_allDay && m_allDay->isChecked();
        if (auto *appt = dynamic_cast<AppointmentEntry*>(e))
            appt->setAllDay(allDay);
        if (m_isAnniversary) {
            e->setStartDateTime(QDateTime(m_start->date(), QTime(0, 0)));
            e->setEndDateTime(QDateTime(m_start->date().addDays(1), QTime(0, 0)));
            assocType = 3;
        } else if (allDay) {
            e->setStartDateTime(QDateTime(m_start->date(), QTime(0, 0)));
            e->setEndDateTime(QDateTime(m_start->date().addDays(1), QTime(0, 0)));
            assocType = 2;
        } else {
            e->setStartDateTime(m_start->dateTime());
            if (m_end) e->setEndDateTime(m_end->dateTime());
            assocType = 1;
        }
    }

    // Style byte + crossed-out / completed (the latter already set for to-dos).
    quint8 style = 0;
    if (m_bold->isChecked())      style |= 0x01;
    if (m_underline->isChecked()) style |= 0x02;
    if (m_italic->isChecked())    style |= 0x20;
    e->setField(QStringLiteral("siboStyle"), static_cast<int>(style));
    if (m_isTodo)
        e->setField(QStringLiteral("completed"), m_crossedOut->isChecked());
    else
        e->setField(QStringLiteral("crossedOut"), m_crossedOut->isChecked());

    // Recurrence: rebuild the type-5 record (or clear it).
    const int repeatType = comboToRepeatType(m_repeatType->currentIndex());
    if (repeatType < 0) {
        e->setField(QStringLiteral("repeatType"), QVariant());
        e->setField(QStringLiteral("repeatInterval"), QVariant());
        e->setField(QStringLiteral("repeatEndDate"), QVariant());
        e->setField(QStringLiteral("repeatWeekdays"), QVariant());
        e->setField(QStringLiteral("siboRepeatRaw"), QByteArray());
    } else {
        int mask = 0;
        for (int i = 0; i < m_weekdays.size(); ++i)
            if (m_weekdays[i]->isChecked()) mask |= (1 << i);
        const QDate until = m_untilEnabled->isChecked() ? m_until->date() : QDate();
        e->setField(QStringLiteral("repeatType"), repeatType);
        e->setField(QStringLiteral("repeatInterval"), m_interval->value());
        e->setField(QStringLiteral("repeatEndDate"), until);
        e->setField(QStringLiteral("repeatWeekdays"), mask);
        e->setField(QStringLiteral("siboRepeatRaw"),
                    SiboParser::buildRepeatRecord(repeatType, m_interval->value(), until, mask,
                                                  e->startDateTime().date(), assocType));
    }

    // Alarm.
    if (m_alarmEnabled->isChecked())
        e->setField(QStringLiteral("siboAlarmRaw"),
                    SiboParser::buildAlarmPart(m_alarmMinutes->value(), m_alarmSound->text()));
    else
        e->setField(QStringLiteral("siboAlarmRaw"), QByteArray());

    // Memo. Encrypted memos are left untouched (kept verbatim). Otherwise rebuild
    // only when the text actually changed, so an unedited memo round-trips with
    // its original bytes (and styling) intact.
    if (m_memo && !m_memoEncrypted) {
        const QString memoText = m_memo->toPlainText();
        if (memoText != m_memoOriginalText) {
            const QByteArray original = e->field(QStringLiteral("siboMemoRaw")).toByteArray();
            e->setField(QStringLiteral("siboMemoRaw"),
                        SiboParser::buildMemo(memoText, original));
        }
    }
}
