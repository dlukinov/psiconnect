#pragma once

#include <QCalendarWidget>
#include <QDate>
#include <QMap>

/**
 * A QCalendarWidget that marks days carrying organizer entries. Each day's flags
 * say which kinds of entries fall on it; paintCell draws indicators:
 *  - tall cells (e.g. the single-month view): colored dots, one per kind, so
 *    appointments and to-dos are distinguishable;
 *  - short cells (multi-month / year views): a small colored underline — enough
 *    to show "something is here" at a glance.
 */
class EventCalendarWidget : public QCalendarWidget
{
    Q_OBJECT

public:
    enum Flag {
        Appointment = 0x1,
        Todo        = 0x2,
        Anniversary = 0x4,
    };

    explicit EventCalendarWidget(QWidget *parent = nullptr);

    void setEventFlags(const QMap<QDate, quint8> &flags);

protected:
    void paintCell(QPainter *painter, const QRect &rect, const QDate &date) const override;

private:
    QMap<QDate, quint8> m_flags;
};
