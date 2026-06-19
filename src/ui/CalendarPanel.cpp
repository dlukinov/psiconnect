#include "CalendarPanel.h"
#include "EventCalendarWidget.h"

#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

CalendarPanel::CalendarPanel(QWidget *parent)
    : QWidget(parent)
{
    const QDate today = QDate::currentDate();
    m_anchor = QDate(today.year(), today.month(), 1);
    m_selected = today;

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);

    auto *bar = new QHBoxLayout;
    m_modeCombo = new QComboBox(this);
    m_modeCombo->addItem(tr("1 Month"), 1);
    m_modeCombo->addItem(tr("3 Months"), 3);
    m_modeCombo->addItem(tr("6 Months"), 6);
    m_modeCombo->addItem(tr("1 Year"), 12);

    auto *prev = new QToolButton(this);
    prev->setArrowType(Qt::LeftArrow);
    prev->setToolTip(tr("Previous"));
    auto *next = new QToolButton(this);
    next->setArrowType(Qt::RightArrow);
    next->setToolTip(tr("Next"));
    auto *today_btn = new QPushButton(tr("Today"), this);

    m_rangeLabel = new QLabel(this);
    QFont lf = m_rangeLabel->font();
    lf.setBold(true);
    m_rangeLabel->setFont(lf);

    bar->addWidget(m_modeCombo);
    bar->addSpacing(8);
    bar->addWidget(prev);
    bar->addWidget(m_rangeLabel);
    bar->addWidget(next);
    bar->addWidget(today_btn);
    bar->addStretch();
    root->addLayout(bar);

    m_gridHost = new QWidget(this);
    m_grid = new QGridLayout(m_gridHost);
    m_grid->setContentsMargins(0, 0, 0, 0);
    root->addWidget(m_gridHost, 1);

    connect(m_modeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { rebuild(); });
    connect(prev, &QToolButton::clicked, this, [this] { shift(-monthCount()); });
    connect(next, &QToolButton::clicked, this, [this] { shift(monthCount()); });
    connect(today_btn, &QPushButton::clicked, this, [this] {
        const QDate t = QDate::currentDate();
        m_anchor = QDate(t.year(), t.month(), 1);
        m_selected = t;
        rebuild();
    });

    rebuild();
}

int CalendarPanel::monthCount() const
{
    return m_modeCombo->currentData().toInt();
}

void CalendarPanel::shift(int months)
{
    m_anchor = m_anchor.addMonths(months);
    rebuild();
}

QDate CalendarPanel::rangeStart() const
{
    return QDate(m_anchor.year(), m_anchor.month(), 1).addDays(-7);
}

QDate CalendarPanel::rangeEnd() const
{
    const QDate last = m_anchor.addMonths(monthCount() - 1);
    return QDate(last.year(), last.month(), last.daysInMonth()).addDays(7);
}

void CalendarPanel::setEventFlags(const QMap<QDate, quint8> &flags)
{
    m_flags = flags;
    for (auto *c : m_cals)
        c->setEventFlags(flags);
}

void CalendarPanel::setSelectedDate(const QDate &date)
{
    m_selected = date;
    for (int i = 0; i < m_cals.size(); ++i) {
        const QDate month = m_anchor.addMonths(i);
        m_cals[i]->setSelectedDate(date);                  // highlights only if in this month
        m_cals[i]->setCurrentPage(month.year(), month.month());   // keep the page put
    }
}

void CalendarPanel::rebuild()
{
    // Tear down the previous calendars.
    QLayoutItem *item = nullptr;
    while ((item = m_grid->takeAt(0)) != nullptr) {
        if (item->widget())
            item->widget()->deleteLater();
        delete item;
    }
    m_cals.clear();

    const int n = monthCount();
    const int cols = (n == 1) ? 1 : (n == 3) ? 3 : (n <= 6) ? 3 : 4;

    for (int i = 0; i < n; ++i) {
        const QDate month = m_anchor.addMonths(i);

        auto *container = new QWidget(m_gridHost);
        auto *v = new QVBoxLayout(container);
        v->setContentsMargins(2, 2, 2, 2);
        v->setSpacing(2);

        if (n > 1) {
            auto *title = new QLabel(month.toString(QStringLiteral("MMMM yyyy")), container);
            title->setAlignment(Qt::AlignCenter);
            QFont tf = title->font();
            tf.setBold(true);
            title->setFont(tf);
            v->addWidget(title);
        }

        auto *cal = new EventCalendarWidget(container);
        cal->setNavigationBarVisible(false);   // we provide unified navigation
        if (n >= 6)
            cal->setHorizontalHeaderFormat(QCalendarWidget::SingleLetterDayNames);
        // Set selection before the page so the page stays on `month` even when the
        // selected date lives in a different month.
        cal->setSelectedDate(m_selected);
        cal->setCurrentPage(month.year(), month.month());
        cal->setEventFlags(m_flags);

        connect(cal, &QCalendarWidget::clicked, this, [this](const QDate &d) {
            setSelectedDate(d);
            emit dateClicked(d);
        });
        connect(cal, &QCalendarWidget::activated, this, [this](const QDate &d) {
            emit dateActivated(d);
        });

        v->addWidget(cal);
        m_cals.append(cal);
        m_grid->addWidget(container, i / cols, i % cols);
    }

    updateHeader();
    emit rangeChanged();
}

void CalendarPanel::updateHeader()
{
    const int n = monthCount();
    const QDate last = m_anchor.addMonths(n - 1);
    QString text;
    if (n == 1)
        text = m_anchor.toString(QStringLiteral("MMMM yyyy"));
    else if (m_anchor.year() == last.year())
        text = QStringLiteral("%1 – %2 %3")
                   .arg(m_anchor.toString(QStringLiteral("MMM")),
                        last.toString(QStringLiteral("MMM")))
                   .arg(last.year());
    else
        text = QStringLiteral("%1 – %2")
                   .arg(m_anchor.toString(QStringLiteral("MMM yyyy")),
                        last.toString(QStringLiteral("MMM yyyy")));
    m_rangeLabel->setText(text);
}
