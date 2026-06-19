#pragma once

#include <QDateTime>
#include <QDialog>

QT_BEGIN_NAMESPACE
class QCalendarWidget;
class QTimeEdit;
QT_END_NAMESPACE

/**
 * A visual date (and optionally time) picker: a calendar plus a time spinner.
 * Used by the "calendar" buttons next to the editor's date/time fields, so the
 * user can pick a value visually while keeping direct keyboard entry in the field.
 */
class DateTimePickerDialog : public QDialog
{
    Q_OBJECT

public:
    DateTimePickerDialog(const QDateTime &initial, bool withTime, QWidget *parent = nullptr);

    QDateTime dateTime() const;

    /** Convenience: show the dialog, returning true and updating @p io if accepted. */
    static bool pick(QWidget *parent, bool withTime, QDateTime &io);

private:
    QCalendarWidget *m_cal{nullptr};
    QTimeEdit       *m_time{nullptr};
};
