#pragma once

#include <QObject>

QT_BEGIN_NAMESPACE
class QSocketNotifier;
QT_END_NAMESPACE

class LogBridge : public QObject
{
    Q_OBJECT

public:
    static LogBridge *instance();

    void install();

signals:
    void lineReady(const QString &line);

private slots:
    void onStdoutReady();
    void onStderrReady();

private:
    explicit LogBridge(QObject *parent = nullptr);
    void drainFd(int fd, QByteArray &pending, const QString &prefix);

    bool m_installed{false};
    int m_stdoutPipe[2]{-1, -1};
    int m_stderrPipe[2]{-1, -1};
    QSocketNotifier *m_stdoutNotifier{nullptr};
    QSocketNotifier *m_stderrNotifier{nullptr};
    QByteArray m_stdoutPending;
    QByteArray m_stderrPending;
};
