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

const QString kKeyMailPop3Host  = QStringLiteral("mail/pop3Host");
const QString kKeyMailPop3Port  = QStringLiteral("mail/pop3Port");
const QString kKeyMailPop3Stls  = QStringLiteral("mail/pop3StartTls");
const QString kKeyMailSmtpHost  = QStringLiteral("mail/smtpHost");
const QString kKeyMailSmtpPort  = QStringLiteral("mail/smtpPort");
const QString kKeyMailSmtpStls  = QStringLiteral("mail/smtpStartTls");
const QString kKeyMailLocalPop3 = QStringLiteral("mail/localPop3Port");
const QString kKeyMailLocalSmtp = QStringLiteral("mail/localSmtpPort");
const QString kKeyMailAutoStart = QStringLiteral("mail/autoStart");

// Read a port setting, falling back when unset or out of range.
int portSetting(const QString &key, int fallback)
{
    QSettings s;
    const int p = s.value(key, fallback).toInt();
    return (p < 1 || p > 65535) ? fallback : p;
}

void setPortSetting(const QString &key, int port, int fallback)
{
    QSettings s;
    s.setValue(key, (port < 1 || port > 65535) ? fallback : port);
}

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

// ── Mail relay ─────────────────────────────────────────────────────────────

QString AppSettings::mailPop3Host()
{
    QSettings s;
    return s.value(kKeyMailPop3Host).toString().trimmed();
}

void AppSettings::setMailPop3Host(const QString &host)
{
    QSettings s;
    s.setValue(kKeyMailPop3Host, host.trimmed());
}

int  AppSettings::mailPop3Port()          { return portSetting(kKeyMailPop3Port, 995); }
void AppSettings::setMailPop3Port(int p)  { setPortSetting(kKeyMailPop3Port, p, 995); }

bool AppSettings::mailPop3StartTls()
{
    QSettings s;
    return s.value(kKeyMailPop3Stls, false).toBool();
}

void AppSettings::setMailPop3StartTls(bool on)
{
    QSettings s;
    s.setValue(kKeyMailPop3Stls, on);
}

QString AppSettings::mailSmtpHost()
{
    QSettings s;
    return s.value(kKeyMailSmtpHost).toString().trimmed();
}

void AppSettings::setMailSmtpHost(const QString &host)
{
    QSettings s;
    s.setValue(kKeyMailSmtpHost, host.trimmed());
}

int  AppSettings::mailSmtpPort()          { return portSetting(kKeyMailSmtpPort, 465); }
void AppSettings::setMailSmtpPort(int p)  { setPortSetting(kKeyMailSmtpPort, p, 465); }

bool AppSettings::mailSmtpStartTls()
{
    QSettings s;
    return s.value(kKeyMailSmtpStls, false).toBool();
}

void AppSettings::setMailSmtpStartTls(bool on)
{
    QSettings s;
    s.setValue(kKeyMailSmtpStls, on);
}

int  AppSettings::mailLocalPop3Port()         { return portSetting(kKeyMailLocalPop3, 1110); }
void AppSettings::setMailLocalPop3Port(int p) { setPortSetting(kKeyMailLocalPop3, p, 1110); }
int  AppSettings::mailLocalSmtpPort()         { return portSetting(kKeyMailLocalSmtp, 1025); }
void AppSettings::setMailLocalSmtpPort(int p) { setPortSetting(kKeyMailLocalSmtp, p, 1025); }

bool AppSettings::mailAutoStart()
{
    QSettings s;
    return s.value(kKeyMailAutoStart, true).toBool();
}

void AppSettings::setMailAutoStart(bool on)
{
    QSettings s;
    s.setValue(kKeyMailAutoStart, on);
}
