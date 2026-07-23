#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

class QProcess;
class QTimer;
class ConnectionManager;
class PdaProfile;

/**
 * Shares the desktop's Internet connection with a connected Psion.
 *
 * The Psion's IP traffic cannot ride the plptools (PLP/NCP) stack — instead the
 * device runs its own PPP stack over the serial cable into a `pppd` peer on this
 * host, whose traffic is NAT'd out through the host's uplink. That makes the cable
 * mutually exclusive: the file/organizer link (ncpd) OR Internet sharing (pppd).
 *
 * This manager orchestrates the pppd side:
 *   1. Elevates once via `sudo` (GUI askpass), keeping the credential warm.
 *   2. Frees the serial port by disconnecting any active ncpd link.
 *   3. Enables IPv4 forwarding + adds tagged iptables MASQUERADE/FORWARD rules.
 *   4. Runs `pppd` on the serial port and streams its output to the log.
 *   5. On stop (or crash-recovery) tears all of that back down.
 *
 * Only the forwarding/NAT steps truly need root; `pppd` and the tty do not if the
 * user is in dialout/dip. Because a hard crash can't run teardown, the exact set
 * of applied changes is persisted to a small state file so leftovers can be found
 * and removed on the next launch (see hasLeftovers()/recover()).
 */
class InternetShareManager : public QObject
{
    Q_OBJECT

public:
    explicit InternetShareManager(ConnectionManager *conn, QObject *parent = nullptr);
    ~InternetShareManager() override;

    /** Whether a share is currently running (pppd up or coming up). */
    bool isActive() const { return m_active; }

    /** Resolved parameters a share for this profile would use (for the UI summary). */
    struct Params {
        QString tty;
        int     baud{115200};
        QString localIp;
        QString peerIp;
        QString dns;
        QString uplink;
    };
    Params resolveParams(PdaProfile *profile) const;

    /** True if a previous session left sharing state behind (e.g. after a crash). */
    bool hasLeftovers() const;

    /**
     * Redirect the device's mail (and DNS, for name learning) traffic on the PPP
     * link into locally-listening ports, so the mail interceptor can TLS-upgrade
     * each connection. Set before startShare(); pass tcpPort 0 to disable.
     *
     * @param tcpPort  local port the mail interceptor listens on
     * @param udpPort  local port the DNS sniffer listens on
     * @param dports   original destination TCP ports to intercept (e.g. 110, 587)
     */
    void setMailRedirect(quint16 tcpPort, quint16 udpPort, const QList<int> &dports);

    /**
     * Supply a GUI password prompt used when sudo needs a password and no askpass
     * is configured. The callback receives a prompt string and an ok-flag to set
     * false on cancel, and returns the entered password. Set by the UI layer to
     * keep this class free of widget dependencies.
     */
    void setPasswordPrompt(std::function<QString(const QString &prompt, bool *ok)> fn);

    /**
     * Tear a running share down at app-quit time, using only non-interactive sudo
     * (relies on the still-warm credential). Never prompts; if the credential has
     * lapsed the state file is left behind for recover() on the next launch.
     */
    void shutdownCleanup();

public slots:
    /** Preflight, elevate, set up NAT, and launch pppd for the given profile. */
    void startShare(PdaProfile *profile);
    /** Stop pppd and undo the NAT/forwarding changes. */
    void stopShare();
    /** Clean up leftovers from a previous session (needs authorization). */
    void recover();

signals:
    void shareStarting();
    void shareActive(const QString &localIp, const QString &peerIp);
    void shareStopped();
    void statusMessage(const QString &message);
    void errorOccurred(const QString &message);

private:
    // A single iptables rule, recorded so teardown can delete exactly what was added.
    struct IptRule {
        QStringList table;   // e.g. {"-t","nat"} or empty for the filter table
        QString     chain;   // e.g. "POSTROUTING", "FORWARD"
        QStringList spec;    // everything after the chain (matches + target)
    };
    struct ShareState {
        QVector<IptRule> rules;         // applied rules, newest first (reverse-delete order)
        QString          pidfile;       // pppd pid file to kill on teardown
        int              prevIpForward{-1};  // value to restore; -1 = leave alone
    };

    enum class Elevation { Ok, Cancelled, Failed };

    // Orchestration steps.
    Elevation ensureElevated();
    bool      applyNatRules();
    /** The extra REDIRECT/ACCEPT rules for mail interception (empty if disabled). */
    QVector<IptRule> mailRedirectRules() const;
    bool      startPppd();
    void      killPppd(bool force);
    void      cleanupPppd();
    void      teardownPrivileged();
    void      fail(const QString &message);

    // Command execution (all argv-only; no shell, no secrets in argv).
    int  sudo(const QStringList &args, QString *output = nullptr, int timeoutMs = 15000);
    // Interactive sudo: feeds `password` on stdin (sudo -S). Password never touches
    // argv. Captures stderr into `errOut` so real failures can be shown.
    int  sudoWithPassword(const QStringList &args, const QString &password,
                          QString *errOut);
    int  runProcess(const QString &program, const QStringList &args,
                    QString *output, const class QProcessEnvironment *env, int timeoutMs);
    void logCommand(const QString &program, const QStringList &args);

    // Detection / probing (all unprivileged).
    static QString detectUplink();
    static QString detectDns();
    static int     readIpForward();

    // Keepalive for the sudo credential.
    void startKeepalive();
    void stopKeepalive();

    // Crash-recovery state file.
    static QString stateFilePath();
    void saveState() const;
    bool loadState();
    void clearState();

    // pppd output handling.
    void onPppdOutput();
    void onPppdFinished();

    ConnectionManager *m_conn{nullptr};
    QProcess          *m_pppd{nullptr};
    QTimer            *m_keepalive{nullptr};
    std::function<QString(const QString &, bool *)> m_passwordPrompt;
    Params             m_params;
    ShareState         m_state;
    bool               m_active{false};
    bool               m_stopping{false};

    // Mail interception redirect (0 tcp port = disabled). Set via setMailRedirect().
    quint16            m_mailTcpPort{0};
    quint16            m_mailUdpPort{0};
    QList<int>         m_mailDports;
};
