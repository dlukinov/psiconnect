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

    const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    emit lineReady(QStringLiteral("%1 [system] Log capture installed").arg(ts));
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

    while (true) {
        const int nl = pending.indexOf('\n');
        const int cr = pending.indexOf('\r');
        int eol = -1;
        if (nl >= 0 && cr >= 0) {
            eol = qMin(nl, cr);
        } else if (nl >= 0) {
            eol = nl;
        } else if (cr >= 0) {
            eol = cr;
        }
        if (eol < 0) break;

        const QByteArray line = pending.left(eol);
        pending.remove(0, eol + 1);

        const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
        emit lineReady(QStringLiteral("%1 %2 %3")
                           .arg(ts, prefix, QString::fromLocal8Bit(line)));
    }

    // Some libraries flush without newline; show what we have instead of hiding it.
    if (!pending.isEmpty() && n < static_cast<ssize_t>(sizeof(buffer))) {
        const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
        emit lineReady(QStringLiteral("%1 %2 %3")
                           .arg(ts, prefix, QString::fromLocal8Bit(pending)));
        pending.clear();
    }
#endif
}
