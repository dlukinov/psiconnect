#include "LogBridge.h"

#include <QDateTime>
#include <QSocketNotifier>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

LogBridge *LogBridge::instance()
{
    static LogBridge s;
    return &s;
}

LogBridge::LogBridge(QObject *parent)
    : QObject(parent)
{}

void LogBridge::install()
{
    if (m_installed) return;
#ifdef Q_OS_UNIX
    if (::pipe(m_stdoutPipe) != 0) return;
    if (::pipe(m_stderrPipe) != 0) return;

    ::dup2(m_stdoutPipe[1], STDOUT_FILENO);
    ::dup2(m_stderrPipe[1], STDERR_FILENO);

    m_stdoutNotifier = new QSocketNotifier(m_stdoutPipe[0], QSocketNotifier::Read, this);
    m_stderrNotifier = new QSocketNotifier(m_stderrPipe[0], QSocketNotifier::Read, this);
    connect(m_stdoutNotifier, &QSocketNotifier::activated, this, &LogBridge::onStdoutReady);
    connect(m_stderrNotifier, &QSocketNotifier::activated, this, &LogBridge::onStderrReady);

    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);

    m_installed = true;
#endif
}

void LogBridge::onStdoutReady()
{
#ifdef Q_OS_UNIX
    drainFd(m_stdoutPipe[0], m_stdoutPending, QStringLiteral("[stdout]"));
#endif
}

void LogBridge::onStderrReady()
{
#ifdef Q_OS_UNIX
    drainFd(m_stderrPipe[0], m_stderrPending, QStringLiteral("[stderr]"));
#endif
}

void LogBridge::drainFd(int fd, QByteArray &pending, const QString &prefix)
{
#ifdef Q_OS_UNIX
    char buffer[4096];
    const ssize_t n = ::read(fd, buffer, sizeof(buffer));
    if (n <= 0) return;

    pending.append(buffer, int(n));

    int newline = pending.indexOf('\n');
    while (newline >= 0) {
        const QByteArray line = pending.left(newline);
        pending.remove(0, newline + 1);

        const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
        emit lineReady(QStringLiteral("%1 %2 %3")
                           .arg(ts, prefix, QString::fromLocal8Bit(line)));

        newline = pending.indexOf('\n');
    }
#endif
}
