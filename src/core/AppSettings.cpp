#include "AppSettings.h"

#include <QSettings>

namespace {
const QString kKeyPort   = QStringLiteral("ncpd/port");
const QString kKeyExe    = QStringLiteral("ncpd/executable");
const QString kKeyRecent = QStringLiteral("upload/recentPaths");
constexpr int kMaxRecent = 16;

const QString kKeySudoExe   = QStringLiteral("share/sudoExecutable");
const QString kKeyPppdExe   = QStringLiteral("share/pppdExecutable");
const QString kKeyAskpass   = QStringLiteral("share/sudoAskpass");
const QString kKeyLocalIp   = QStringLiteral("share/localIp");
const QString kKeyPeerIp    = QStringLiteral("share/peerIp");
const QString kKeyDns       = QStringLiteral("share/dns");
const QString kKeyUplink    = QStringLiteral("share/uplink");

const QString kKeyProxyPort      = QStringLiteral("proxy/port");
const QString kKeyProxyAutoStart = QStringLiteral("proxy/autoStart");
const QString kKeyProxyCharset   = QStringLiteral("proxy/charset");
constexpr int kDefaultProxyPort  = 8080;

const QString kKeyMailIntercept      = QStringLiteral("mail/interceptEnabled");
const QString kKeyMailInterceptPorts = QStringLiteral("mail/interceptPorts");
const QString kKeyMailSlim           = QStringLiteral("mail/slimMessages");
const QString kKeyMailStripHtml      = QStringLiteral("mail/stripHtml");
const QString kKeyMailStripAttachKb  = QStringLiteral("mail/stripAttachmentsOverKb");
const QString kKeyMailSizeCeilingKb  = QStringLiteral("mail/reportedSizeCeilingKb");
const QString kKeyMailLimitCount     = QStringLiteral("mail/limitCount");
const QString kKeyMailLimitDays      = QStringLiteral("mail/limitDays");

// Return a trimmed string setting, substituting a fallback when unset/blank.
QString stringSetting(const QString &key, const QString &fallback)
{
    QSettings s;
    const QString v = s.value(key, fallback).toString().trimmed();
    return v.isEmpty() ? fallback : v;
}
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

// ── Internet Sharing ──────────────────────────────────────────────────────

QString AppSettings::sudoExecutable()
{
    return stringSetting(kKeySudoExe, QStringLiteral("sudo"));
}

void AppSettings::setSudoExecutable(const QString &exe)
{
    QSettings s;
    s.setValue(kKeySudoExe, exe.trimmed());
}

QString AppSettings::pppdExecutable()
{
    return stringSetting(kKeyPppdExe, QStringLiteral("pppd"));
}

void AppSettings::setPppdExecutable(const QString &exe)
{
    QSettings s;
    s.setValue(kKeyPppdExe, exe.trimmed());
}

QString AppSettings::sudoAskpass()
{
    QSettings s;
    return s.value(kKeyAskpass).toString().trimmed();   // empty = auto-detect
}

void AppSettings::setSudoAskpass(const QString &path)
{
    QSettings s;
    s.setValue(kKeyAskpass, path.trimmed());
}

QString AppSettings::shareLocalIp()
{
    return stringSetting(kKeyLocalIp, QStringLiteral("10.0.0.1"));
}

void AppSettings::setShareLocalIp(const QString &ip)
{
    QSettings s;
    s.setValue(kKeyLocalIp, ip.trimmed());
}

QString AppSettings::sharePeerIp()
{
    return stringSetting(kKeyPeerIp, QStringLiteral("10.0.0.2"));
}

void AppSettings::setSharePeerIp(const QString &ip)
{
    QSettings s;
    s.setValue(kKeyPeerIp, ip.trimmed());
}

QString AppSettings::shareDns()
{
    QSettings s;
    return s.value(kKeyDns).toString().trimmed();       // empty = auto
}

void AppSettings::setShareDns(const QString &ip)
{
    QSettings s;
    s.setValue(kKeyDns, ip.trimmed());
}

QString AppSettings::shareUplink()
{
    QSettings s;
    return s.value(kKeyUplink).toString().trimmed();    // empty = auto
}

void AppSettings::setShareUplink(const QString &iface)
{
    QSettings s;
    s.setValue(kKeyUplink, iface.trimmed());
}

int AppSettings::proxyPort()
{
    QSettings s;
    const int port = s.value(kKeyProxyPort, kDefaultProxyPort).toInt();
    if (port < 1 || port > 65535)
        return kDefaultProxyPort;
    return port;
}

void AppSettings::setProxyPort(int port)
{
    if (port < 1 || port > 65535)
        port = kDefaultProxyPort;
    QSettings s;
    s.setValue(kKeyProxyPort, port);
}

bool AppSettings::proxyAutoStart()
{
    QSettings s;
    return s.value(kKeyProxyAutoStart, true).toBool();
}

void AppSettings::setProxyAutoStart(bool on)
{
    QSettings s;
    s.setValue(kKeyProxyAutoStart, on);
}

QString AppSettings::proxyCharset()
{
    QSettings s;
    return s.value(kKeyProxyCharset, QStringLiteral("windows-1251")).toString().trimmed();
}

void AppSettings::setProxyCharset(const QString &charset)
{
    QSettings s;
    s.setValue(kKeyProxyCharset, charset.trimmed());
}

// ── Mail interception ──────────────────────────────────────────────────────

bool AppSettings::mailInterceptEnabled()
{
    QSettings s;
    return s.value(kKeyMailIntercept, true).toBool();
}

void AppSettings::setMailInterceptEnabled(bool on)
{
    QSettings s;
    s.setValue(kKeyMailIntercept, on);
}

QList<int> AppSettings::mailDefaultInterceptPorts()
{
    return { 25, 110, 143, 465, 587, 993, 995 };
}

QList<int> AppSettings::mailInterceptPorts()
{
    QSettings s;
    const QVariant v = s.value(kKeyMailInterceptPorts);
    if (!v.isValid())
        return mailDefaultInterceptPorts();

    QList<int> ports;
    const QStringList parts = v.toString().split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &p : parts) {
        bool ok = false;
        const int n = p.trimmed().toInt(&ok);
        if (ok && n >= 1 && n <= 65535 && !ports.contains(n))
            ports.append(n);
    }
    return ports.isEmpty() ? mailDefaultInterceptPorts() : ports;
}

void AppSettings::setMailInterceptPorts(const QList<int> &ports)
{
    QStringList parts;
    for (int n : ports) {
        if (n >= 1 && n <= 65535)
            parts << QString::number(n);
    }
    QSettings s;
    s.setValue(kKeyMailInterceptPorts, parts.join(QLatin1Char(',')));
}

bool AppSettings::mailSlimMessages()
{
    QSettings s;
    return s.value(kKeyMailSlim, true).toBool();
}

void AppSettings::setMailSlimMessages(bool on)
{
    QSettings s;
    s.setValue(kKeyMailSlim, on);
}

bool AppSettings::mailStripHtml()
{
    QSettings s;
    return s.value(kKeyMailStripHtml, true).toBool();
}

void AppSettings::setMailStripHtml(bool on)
{
    QSettings s;
    s.setValue(kKeyMailStripHtml, on);
}

int AppSettings::mailStripAttachmentsOverKb()
{
    QSettings s;
    const int kb = s.value(kKeyMailStripAttachKb, 50).toInt();
    return kb < 0 ? 0 : kb;
}

void AppSettings::setMailStripAttachmentsOverKb(int kb)
{
    QSettings s;
    s.setValue(kKeyMailStripAttachKb, kb < 0 ? 0 : kb);
}

int AppSettings::mailReportedSizeCeilingKb()
{
    QSettings s;
    const int kb = s.value(kKeyMailSizeCeilingKb, 8).toInt();
    return kb < 0 ? 0 : kb;
}

void AppSettings::setMailReportedSizeCeilingKb(int kb)
{
    QSettings s;
    s.setValue(kKeyMailSizeCeilingKb, kb < 0 ? 0 : kb);
}

int AppSettings::mailLimitCount()
{
    QSettings s;
    const int n = s.value(kKeyMailLimitCount, 0).toInt();
    return n < 0 ? 0 : n;
}

void AppSettings::setMailLimitCount(int count)
{
    QSettings s;
    s.setValue(kKeyMailLimitCount, count < 0 ? 0 : count);
}

int AppSettings::mailLimitDays()
{
    QSettings s;
    const int d = s.value(kKeyMailLimitDays, 30).toInt();
    return d < 0 ? 0 : d;
}

void AppSettings::setMailLimitDays(int days)
{
    QSettings s;
    s.setValue(kKeyMailLimitDays, days < 0 ? 0 : days);
}
