#include "EventCalendarWidget.h"

#include <QPainter>
#include <QVector>

namespace {
const QColor kApptColor(45, 125, 210);    // blue  — appointments
const QColor kAnnivColor(39, 174, 96);    // green — anniversaries
const QColor kTodoColor(230, 126, 34);    // orange — to-dos
}

EventCalendarWidget::EventCalendarWidget(QWidget *parent)
    : QCalendarWidget(parent)
{
}

void EventCalendarWidget::setEventFlags(const QMap<QDate, quint8> &flags)
{
    m_flags = flags;
    updateCells();
}

void EventCalendarWidget::paintCell(QPainter *painter, const QRect &rect, const QDate &date) const
{
    QCalendarWidget::paintCell(painter, rect, date);

    const quint8 f = m_flags.value(date, 0);
    if (!f)
        return;

    QVector<QColor> colors;
    if (f & Appointment) colors << kApptColor;
    if (f & Anniversary) colors << kAnnivColor;
    if (f & Todo)        colors << kTodoColor;
    if (colors.isEmpty())
        return;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setPen(Qt::NoPen);

    if (rect.height() >= 30) {
        // Tall cell: a row of colored dots near the bottom.
        const int d = 6, gap = 3;
        const int total = colors.size() * d + (colors.size() - 1) * gap;
        int x = rect.center().x() - total / 2;
        const int y = rect.bottom() - d - 2;
        for (const QColor &c : colors) {
            painter->setBrush(c);
            painter->drawEllipse(x, y, d, d);
            x += d + gap;
        }
    } else {
        // Short cell: a small underline, split between the present kinds.
        const int w = qMin(rect.width() - 6, 18);
        const int x0 = rect.center().x() - w / 2;
        const int y = rect.bottom() - 3;
        const int seg = w / colors.size();
        int x = x0;
        for (int i = 0; i < colors.size(); ++i) {
            painter->setBrush(colors.at(i));
            const int sw = (i == colors.size() - 1) ? (x0 + w - x) : seg;
            painter->drawRect(x, y, sw, 2);
            x += seg;
        }
    }

    painter->restore();
}
