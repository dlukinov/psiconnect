#pragma once

#include <QDate>
#include <QMap>
#include <QVector>
#include <QWidget>

class EventCalendarWidget;

QT_BEGIN_NAMESPACE
class QComboBox;
class QGridLayout;
class QLabel;
QT_END_NAMESPACE

/**
 * Calendar surface that shows 1, 3, 6, or 12 consecutive months at once, with
 * per-day event indicators. The host computes which days carry which kinds of
 * entries (it owns the recurrence logic) and pushes them via setEventFlags over
 * the currently-visible range; this widget only lays out the months, navigates,
 * and renders.
 */
class CalendarPanel : public QWidget
{
    Q_OBJECT

public:
    explicit CalendarPanel(QWidget *parent = nullptr);

    QDate rangeStart() const;   // first visible day (a little before the first month)
    QDate rangeEnd() const;     // last visible day (a little after the last month)
    QDate selectedDate() const { return m_selected; }

    void setSelectedDate(const QDate &date);
    void setEventFlags(const QMap<QDate, quint8> &flags);

signals:
    void dateClicked(const QDate &date);    // a day was single-clicked
    void dateActivated(const QDate &date);  // a day was double-clicked
    void rangeChanged();                    // visible months changed; recompute flags

private:
    int  monthCount() const;
    void shift(int months);
    void rebuild();
    void updateHeader();

    QDate m_anchor;     // first month shown (day == 1)
    QDate m_selected;
    QMap<QDate, quint8> m_flags;

    QComboBox   *m_modeCombo{nullptr};
    QLabel      *m_rangeLabel{nullptr};
    QGridLayout *m_grid{nullptr};
    QWidget     *m_gridHost{nullptr};
    QVector<EventCalendarWidget*> m_cals;
};
