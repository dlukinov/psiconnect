#pragma once

#include <QWidget>

QT_BEGIN_NAMESPACE
class QPlainTextEdit;
class QPushButton;
QT_END_NAMESPACE

class LogsWidget : public QWidget
{
    Q_OBJECT

public:
    explicit LogsWidget(QWidget *parent = nullptr);

public slots:
    void appendLog(const QString &line);

private:
    QPlainTextEdit *m_logEdit;
    QPushButton *m_clearBtn;
};
