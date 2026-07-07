#include "AppSettings.h"

#include <QSettings>

namespace {
const QString kKeyPort = QStringLiteral("ncpd/port");
const QString kKeyExe  = QStringLiteral("ncpd/executable");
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
