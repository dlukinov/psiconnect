#include "AppSettings.h"

#include <QSettings>

namespace {
const QString kKeyPort   = QStringLiteral("ncpd/port");
const QString kKeyExe    = QStringLiteral("ncpd/executable");
const QString kKeyRecent = QStringLiteral("upload/recentPaths");
constexpr int kMaxRecent = 16;
} // namespace

int AppSettings::ncpdPort()
{
    QSettings s;
    const int port = s.value(kKeyPort, kDefaultNcpdPort).toInt();
    if (port < 1 || port > 65535)
        return kDefaultNcpdPort;
    return port;
}

void AppSettings::setNcpdPort(int port)
{
    if (port < 1 || port > 65535)
        port = kDefaultNcpdPort;
    QSettings s;
    s.setValue(kKeyPort, port);
}

QString AppSettings::ncpdExecutable()
{
    QSettings s;
    const QString exe = s.value(kKeyExe, QStringLiteral("ncpd")).toString().trimmed();
    return exe.isEmpty() ? QStringLiteral("ncpd") : exe;
}

void AppSettings::setNcpdExecutable(const QString &exe)
{
    QSettings s;
    s.setValue(kKeyExe, exe.trimmed());
}

QStringList AppSettings::recentUploadPaths()
{
    QSettings s;
    return s.value(kKeyRecent).toStringList();
}

void AppSettings::addRecentUploadPath(const QString &path)
{
    const QString p = path.trimmed();
    if (p.isEmpty()) return;

    QStringList list = recentUploadPaths();
    list.removeAll(p);          // move to front if already present
    list.prepend(p);
    while (list.size() > kMaxRecent) list.removeLast();

    QSettings s;
    s.setValue(kKeyRecent, list);
}

void AppSettings::clearRecentUploadPaths()
{
    QSettings s;
    s.remove(kKeyRecent);
}
