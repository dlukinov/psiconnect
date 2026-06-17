#include "LogsWidget.h"

#include <QHBoxLayout>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

LogsWidget::LogsWidget(QWidget *parent)
    : QWidget(parent)
    , m_logEdit(new QPlainTextEdit(this))
    , m_clearBtn(new QPushButton(tr("Clear"), this))
{
    auto *root = new QVBoxLayout(this);
    auto *toolbar = new QHBoxLayout;
    toolbar->addStretch();
    toolbar->addWidget(m_clearBtn);

    m_logEdit->setReadOnly(true);
    m_logEdit->setMaximumBlockCount(5000);

    root->addLayout(toolbar);
    root->addWidget(m_logEdit, 1);

    connect(m_clearBtn, &QPushButton::clicked, m_logEdit, &QPlainTextEdit::clear);
}

void LogsWidget::appendLog(const QString &line)
{
    if (line.isEmpty()) return;
    m_logEdit->appendPlainText(line);
}
