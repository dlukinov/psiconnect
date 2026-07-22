#pragma once

#include <QString>
#include <QStringList>

/**
 * Thin wrapper over QSettings for app-wide preferences that are not tied to a
 * particular PDA profile. Uses the organisation/application names configured in
 * main() so the backing store lives alongside the platform's other Qt settings.
 *
 * Currently holds the ncpd connection settings: which TCP port PsiConnect's
 * ncpd listens on (and the client connects to), and which ncpd executable to
 * launch. Exposing the port lets the user sidestep a system-wide ncpd that is
 * already squatting on the default port 7501.
 */
namespace AppSettings {

constexpr int kDefaultNcpdPort = 7501;

/** TCP port for ncpd (client + daemon). Falls back to 7501 if unset/invalid. */
int  ncpdPort();
void setNcpdPort(int port);

/** ncpd executable to launch (name resolved via PATH, or an absolute path). */
QString ncpdExecutable();
void    setNcpdExecutable(const QString &exe);

/** Most-recently uploaded local file paths (newest first), for quick re-selection. */
QStringList recentUploadPaths();
/** Record a path as most-recent (de-duplicated, capped at 16). */
void        addRecentUploadPath(const QString &path);
/** Forget all recent upload paths. */
void        clearRecentUploadPaths();

// ── Internet Sharing ──────────────────────────────────────────────────────
// Settings for the "Share Internet with device" feature, which runs pppd on
// the serial port and NATs the Psion's traffic out through the host's uplink.
// Privileged steps go through `sudo`; the tty/pppd themselves may not need root
// if the user is in dialout/dip. Empty auto-detect values are resolved at run
// time (uplink from the default route, DNS from /etc/resolv.conf).

/** `sudo` executable used to run privileged share steps (name via PATH or path). */
QString sudoExecutable();
void    setSudoExecutable(const QString &exe);

/** `pppd` executable to run on the serial port (name via PATH or absolute path). */
QString pppdExecutable();
void    setPppdExecutable(const QString &exe);

/** askpass helper for sudo's GUI password prompt. Empty = auto-detect a system one. */
QString sudoAskpass();
void    setSudoAskpass(const QString &path);

/** Local (host) PPP address. Defaults to 10.0.0.1. */
QString shareLocalIp();
void    setShareLocalIp(const QString &ip);

/** Peer (Psion) PPP address. Defaults to 10.0.0.2. */
QString sharePeerIp();
void    setSharePeerIp(const QString &ip);

/** DNS server advertised to the device. Empty = auto (first resolv.conf entry). */
QString shareDns();
void    setShareDns(const QString &ip);

/** Host uplink interface to NAT out of. Empty = auto (default-route interface). */
QString shareUplink();
void    setShareUplink(const QString &iface);

// ── Web proxy ──────────────────────────────────────────────────────────────
// The in-app transcoding proxy that lets a vintage device reach modern HTTPS
// sites (the desktop terminates TLS). Unprivileged — just binds a TCP port.

/** TCP port the web proxy listens on. Default 8080. */
int  proxyPort();
void setProxyPort(int port);

/** Auto-start the web proxy when Internet sharing goes active. Default true. */
bool proxyAutoStart();
void setProxyAutoStart(bool on);

/**
 * Charset to transcode text pages into for the device (vintage browsers render
 * 8-bit code pages far better than multi-byte UTF-8). Default "windows-1251"
 * (Cyrillic + ASCII). Empty = pass content through unchanged.
 */
QString proxyCharset();
void    setProxyCharset(const QString &charset);

// ── Mail relay ─────────────────────────────────────────────────────────────
// TLS-terminating SMTP/POP3 relay, so the device's mail client (which has no
// usable TLS) can reach a modern mail server. Deliberately stores no account
// credentials: the relay is transparent, so the device sends USER/PASS itself.
// Unprivileged — the local ports are high by default.

/** Upstream POP3 server to fetch mail from. */
QString mailPop3Host();
void    setMailPop3Host(const QString &host);
int     mailPop3Port();            ///< default 995 (POP3S)
void    setMailPop3Port(int port);
bool    mailPop3StartTls();        ///< false = implicit TLS, true = STARTTLS
void    setMailPop3StartTls(bool on);

/** Upstream SMTP server to send mail through. */
QString mailSmtpHost();
void    setMailSmtpHost(const QString &host);
int     mailSmtpPort();            ///< default 465 (SMTPS)
void    setMailSmtpPort(int port);
bool    mailSmtpStartTls();        ///< false = implicit TLS, true = STARTTLS
void    setMailSmtpStartTls(bool on);

/** Ports PsiConnect listens on for the device (kept >1024 to avoid needing root). */
int  mailLocalPop3Port();          ///< default 1110
void setMailLocalPop3Port(int port);
int  mailLocalSmtpPort();          ///< default 1025
void setMailLocalSmtpPort(int port);

/** Start the mail relay automatically when Internet sharing goes active. */
bool mailAutoStart();
void setMailAutoStart(bool on);

} // namespace AppSettings
