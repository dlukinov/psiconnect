#include "DateTimePickerDialog.h"

#include <QCalendarWidget>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QTimeEdit>
#include <QVBoxLayout>

DateTimePickerDialog::DateTimePickerDialog(const QDateTime &initial, bool withTime, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(withTime ? tr("Select date and time") : tr("Select date"));

    auto *root = new QVBoxLayout(this);

    m_cal = new QCalendarWidget(this);
    m_cal->setGridVisible(true);
    m_cal->setSelectedDate(initial.date().isValid() ? initial.date() : QDate::currentDate());
    root->addWidget(m_cal);

    if (withTime) {
        auto *row = new QHBoxLayout;
        row->addWidget(new QLabel(tr("Time:"), this));
        m_time = new QTimeEdit(this);
        m_time->setDisplayFormat(QStringLiteral("HH:mm"));
        m_time->setTime(initial.time().isValid() ? initial.time() : QTime(0, 0));
        row->addWidget(m_time);
        row->addStretch();
        root->addLayout(row);
    } else {
        // Date-only: double-clicking a day is a quick "pick and close".
        connect(m_cal, &QCalendarWidget::activated, this, &QDialog::accept);
    }

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}

QDateTime DateTimePickerDialog::dateTime() const
{
    return QDateTime(m_cal->selectedDate(), m_time ? m_time->time() : QTime(0, 0));
}

bool DateTimePickerDialog::pick(QWidget *parent, bool withTime, QDateTime &io)
{
    DateTimePickerDialog dlg(io, withTime, parent);
    if (dlg.exec() != QDialog::Accepted)
        return false;
    io = dlg.dateTime();
    return true;
}
