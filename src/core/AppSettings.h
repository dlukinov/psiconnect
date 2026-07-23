#pragma once

#include <QList>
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

// ── Mail interception ──────────────────────────────────────────────────────
// The device's mail client has no usable TLS and holds several accounts on
// different providers, so a single configured relay is no use. Instead the
// share's iptables rules REDIRECT the device's mail connections into PsiConnect,
// which recovers each real destination and upgrades it to modern TLS. There is
// nothing to configure per account and no credentials are ever stored — the
// device sends USER/PASS through the transparent tunnel itself.

/** Intercept the device's mail connections and TLS-upgrade them. Default true. */
bool mailInterceptEnabled();
void setMailInterceptEnabled(bool on);

/**
 * TCP destination ports to intercept on the PPP link. The Psion's client allows
 * nonstandard ports, so this is editable. Default is the standard mail set
 * (25, 110, 143, 465, 587, 993, 995). Values out of range are dropped; empty
 * falls back to the default.
 */
QList<int> mailInterceptPorts();
void       setMailInterceptPorts(const QList<int> &ports);
/** The built-in default port set, also used when the stored list is empty. */
QList<int> mailDefaultInterceptPorts();

/**
 * Slim fetched POP3 messages so a memory-starved Psion can hold them: keep the
 * plain-text part, drop the HTML twin, and recode text to the device charset.
 */
bool mailSlimMessages();
void setMailSlimMessages(bool on);

/** When slimming, also convert an HTML-only body to plain text. Default true. */
bool mailStripHtml();
void setMailStripHtml(bool on);

/** When slimming, replace attachments larger than this many KB with a note.
 *  0 = keep every attachment. Default 50. */
int  mailStripAttachmentsOverKb();
void setMailStripAttachmentsOverKb(int kb);

/**
 * When slimming, the largest size (KB) to report for any one message in POP3
 * STAT/LIST. The device weighs those totals against its free RAM before
 * downloading, so capping them past its memory pre-check. Genuinely smaller
 * messages report their true size. 0 = report real sizes. Default 8. */
int  mailReportedSizeCeilingKb();
void setMailReportedSizeCeilingKb(int kb);

// ── Download window ─────────────────────────────────────────────────────────
// Limit which POP3 messages the device sees, so a large mailbox doesn't
// overwhelm it. The interceptor exposes only the newest slice; hidden messages
// stay on the server and reappear if the window is widened.

/** Only expose the newest N POP3 messages. 0 = no count limit. Default 0. */
int  mailLimitCount();
void setMailLimitCount(int count);

/** Only expose POP3 messages newer than this many days. 0 = no age limit.
 *  Default 30. */
int  mailLimitDays();
void setMailLimitDays(int days);

} // namespace AppSettings
