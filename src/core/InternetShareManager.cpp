#include "InternetShareManager.h"

#include "AppSettings.h"
#include "ConnectionManager.h"
#include "PdaProfile.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>

#include <utility>

namespace {
const QString kRuleTag     = QStringLiteral("psiconnect-share");
const QString kLinkName    = QStringLiteral("psiconnect");
const QString kPidPrimary  = QStringLiteral("/run/ppp-psiconnect.pid");
const QString kPidFallback = QStringLiteral("/var/run/ppp-psiconnect.pid");
constexpr int kKeepaliveMs = 60 * 1000;
} // namespace

InternetShareManager::InternetShareManager(ConnectionManager *conn, QObject *parent)
    : QObject(parent)
    , m_conn(conn)
{
}

InternetShareManager::~InternetShareManager()
{
    // Best-effort, non-interactive teardown. A hard crash can't run this, which is
    // why applied changes are also persisted for recover() on the next launch.
    shutdownCleanup();
}

void InternetShareManager::setPasswordPrompt(std::function<QString(const QString &, bool *)> fn)
{
    m_passwordPrompt = std::move(fn);
}

void InternetShareManager::setMailRedirect(quint16 tcpPort, quint16 udpPort,
                                           const QList<int> &dports)
{
    m_mailTcpPort = tcpPort;
    m_mailUdpPort = udpPort;
    m_mailDports  = dports;
}

// ── Parameter resolution ────────────────────────────────────────────────────

InternetShareManager::Params InternetShareManager::resolveParams(PdaProfile *profile) const
{
    Params p;
    if (profile) {
        p.tty  = profile->lastPort().isEmpty() ? QStringLiteral("/dev/ttyUSB0")
                                                : profile->lastPort();
        if (profile->baudRate() > 0)
            p.baud = profile->baudRate();
        else
            p.baud = (profile->platform() == PsionPlatform::SIBO) ? 19200 : 115200;
    }
    p.localIp = AppSettings::shareLocalIp();
    p.peerIp  = AppSettings::sharePeerIp();

    p.uplink = AppSettings::shareUplink();
    if (p.uplink.isEmpty())
        p.uplink = detectUplink();

    p.dns = AppSettings::shareDns();
    if (p.dns.isEmpty())
        p.dns = detectDns();
    if (p.dns.isEmpty())
        p.dns = QStringLiteral("1.1.1.1");   // last-resort public resolver

    return p;
}

// ── Start ───────────────────────────────────────────────────────────────────

void InternetShareManager::startShare(PdaProfile *profile)
{
    if (m_active) return;
    if (!profile) {
        emit errorOccurred(tr("No PDA profile selected."));
        return;
    }

    emit shareStarting();

    // 1. Authorize once (GUI askpass), then keep the credential warm.
    emit statusMessage(tr("Authorizing…"));
    const Elevation e = ensureElevated();
    if (e != Elevation::Ok) {
        // ensureElevated() already reported the reason.
        emit shareStopped();
        return;
    }
    startKeepalive();

    // 2. Free the serial port: the file/organizer link (ncpd) can't share it.
    if (m_conn && (m_conn->isConnected() || m_conn->isOwnNcpdRunning())) {
        emit statusMessage(tr("Disconnecting the file link to free the serial port…"));
        m_conn->disconnectDevice();
    }

    // 3. Resolve what we'll use.
    m_params = resolveParams(profile);
    if (m_params.tty.isEmpty()) {
        fail(tr("No serial port is configured for this profile."));
        return;
    }
    if (m_params.uplink.isEmpty()) {
        fail(tr("Could not determine the uplink network interface. "
                "Set it in Settings → Internet Sharing."));
        return;
    }

    // Fresh state for this session.
    m_state = ShareState{};

    // 4. Enable IPv4 forwarding (saving the prior value to restore later).
    m_state.prevIpForward = readIpForward();
    QString out;
    if (sudo({QStringLiteral("sysctl"), QStringLiteral("-w"),
              QStringLiteral("net.ipv4.ip_forward=1")}, &out) != 0) {
        fail(tr("Could not enable IP forwarding: %1").arg(out.trimmed()));
        return;
    }

    // 5. Add the NAT / forwarding rules (each recorded for exact teardown).
    if (!applyNatRules()) {
        teardownPrivileged();
        fail(tr("Could not set up the NAT firewall rules."));
        return;
    }

    // 6. Persist state before launching pppd, so a crash from here on is recoverable.
    saveState();

    // 7. Launch pppd on the serial port.
    if (!startPppd()) {
        teardownPrivileged();
        clearState();
        fail(tr("Could not start pppd on %1.").arg(m_params.tty));
        return;
    }

    m_active = true;
    emit statusMessage(tr("Sharing active on %1 — waiting for the device to dial in.")
                           .arg(m_params.tty));
}

// ── Stop ──────────────────────────────────────────────────────────────────

void InternetShareManager::stopShare()
{
    if (!m_active && !m_pppd && m_state.rules.isEmpty())
        return;

    m_stopping = true;
    emit statusMessage(tr("Stopping Internet sharing…"));

    // We may need root again if the credential expired since start.
    ensureElevated();

    // Stop pppd via its pid file (we can't signal a root process directly).
    killPppd(false);
    if (m_pppd && m_pppd->state() != QProcess::NotRunning) {
        if (!m_pppd->waitForFinished(4000)) {
            killPppd(true);
            m_pppd->waitForFinished(2000);
        }
    }
    cleanupPppd();

    // Undo forwarding + firewall rules.
    teardownPrivileged();
    clearState();
    stopKeepalive();

    m_active = false;
    m_stopping = false;
    emit shareStopped();
    emit statusMessage(tr("Internet sharing stopped."));
}

void InternetShareManager::fail(const QString &message)
{
    // Every startShare() failure path has already undone any privileged change, so
    // no sharing state should survive — drop the recovery file too.
    clearState();
    emit errorOccurred(message);
    stopKeepalive();
    m_active = false;
    emit shareStopped();
}

void InternetShareManager::shutdownCleanup()
{
    if (!m_active && !m_pppd && m_state.rules.isEmpty())
        return;

    // Non-interactive only: rely on the warm credential; never prompt at exit.
    m_stopping = true;
    killPppd(false);
    if (m_pppd && m_pppd->state() != QProcess::NotRunning)
        m_pppd->waitForFinished(2000);
    cleanupPppd();
    teardownPrivileged();   // all sudo -n; silent
    clearState();
    stopKeepalive();
    m_active = false;
    m_stopping = false;
}

// ── Crash recovery ──────────────────────────────────────────────────────────

bool InternetShareManager::hasLeftovers() const
{
    return QFileInfo::exists(stateFilePath());
}

void InternetShareManager::recover()
{
    if (!loadState()) {
        clearState();
        return;
    }

    m_stopping = true;
    if (ensureElevated() != Elevation::Ok) {
        emit errorOccurred(tr("Authorization is required to clean up leftover "
                              "Internet-sharing configuration."));
        m_stopping = false;
        return;
    }

    killPppd(false);
    killPppd(true);           // belt-and-suspenders; ignores an already-dead pid
    teardownPrivileged();
    clearState();

    m_stopping = false;
    emit shareStopped();
    emit statusMessage(tr("Cleaned up leftover Internet-sharing configuration."));
}

// ── Elevation ─────────────────────────────────────────────────────────────

InternetShareManager::Elevation InternetShareManager::ensureElevated()
{
    // Already cached, or passwordless sudo (NOPASSWD)? A silent -v settles it.
    if (sudo({QStringLiteral("-v")}) == 0)
        return Elevation::Ok;

    // If the user explicitly configured an askpass helper, try it first. (Auto-
    // detection is deliberately avoided: distro ssh-askpass helpers are made for
    // SSH keys and often just return a silent cancel when used for sudo.)
    const QString askpass = AppSettings::sudoAskpass();
    if (!askpass.isEmpty()) {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("SUDO_ASKPASS"), askpass);
        QString out;
        if (runProcess(AppSettings::sudoExecutable(),
                       {QStringLiteral("-A"), QStringLiteral("-v")},
                       &out, &env, 120000) == 0)
            return Elevation::Ok;
        // Fall through to the built-in prompt if the askpass didn't authorize.
    }

    // Built-in password prompt — reliable, no external askpass dependency.
    if (!m_passwordPrompt) {
        emit errorOccurred(tr("No way to request a password."));
        return Elevation::Failed;
    }

    for (int attempt = 0; attempt < 3; ++attempt) {
        bool ok = false;
        const QString prompt = (attempt == 0)
            ? tr("Enter your password to allow Internet sharing.\n"
                 "(Needed to set up NAT and IP forwarding.)")
            : tr("Sorry, that didn't work — try again:");
        QString password = m_passwordPrompt(prompt, &ok);
        if (!ok) {
            password.clear();
            emit statusMessage(tr("Authorization was cancelled."));
            return Elevation::Cancelled;
        }
        QString err;
        const int rc = sudoWithPassword({QStringLiteral("-v")}, password, &err);
        password.clear();
        if (rc == 0)
            return Elevation::Ok;

        // A hard failure (not merely a wrong password) shouldn't be retried — show
        // sudo's actual reason instead.
        const QString e = err.trimmed();
        if (e.contains(QStringLiteral("no new privileges"), Qt::CaseInsensitive)) {
            // sudo can never elevate under PR_SET_NO_NEW_PRIVS; the process tree
            // that launched us is sandboxed. Point the user at the real fix.
            emit errorOccurred(tr(
                "Can't gain root: PsiConnect was started in a restricted "
                "(\"no new privileges\") sandbox, so sudo is blocked. Launch "
                "PsiConnect from a normal desktop terminal or its launcher — not "
                "from an IDE-integrated, snap, or container shell — then try again."));
            return Elevation::Failed;
        }
        const bool hardFail =
               e.contains(QStringLiteral("sudoers"),     Qt::CaseInsensitive)
            || e.contains(QStringLiteral("not allowed"), Qt::CaseInsensitive);
        if (hardFail) {
            emit errorOccurred(e);
            return Elevation::Failed;
        }
        // else: assume a wrong password and loop to re-prompt.
    }
    emit errorOccurred(tr("Authentication failed after several attempts."));
    return Elevation::Failed;
}

// ── NAT rules ─────────────────────────────────────────────────────────────

bool InternetShareManager::applyNatRules()
{
    const QString up = m_params.uplink;
    const QStringList tagged{ QStringLiteral("-m"), QStringLiteral("comment"),
                              QStringLiteral("--comment"), kRuleTag };

    const QVector<IptRule> rules {
        // Masquerade the device's traffic out through the uplink.
        { { QStringLiteral("-t"), QStringLiteral("nat") }, QStringLiteral("POSTROUTING"),
          QStringList{ QStringLiteral("-o"), up } + tagged
              + QStringList{ QStringLiteral("-j"), QStringLiteral("MASQUERADE") } },
        // Allow device → uplink.
        { {}, QStringLiteral("FORWARD"),
          QStringList{ QStringLiteral("-i"), QStringLiteral("ppp+"),
                       QStringLiteral("-o"), up } + tagged
              + QStringList{ QStringLiteral("-j"), QStringLiteral("ACCEPT") } },
        // Allow return traffic uplink → device (established connections only).
        { {}, QStringLiteral("FORWARD"),
          QStringList{ QStringLiteral("-i"), up, QStringLiteral("-o"), QStringLiteral("ppp+"),
                       QStringLiteral("-m"), QStringLiteral("state"),
                       QStringLiteral("--state"), QStringLiteral("RELATED,ESTABLISHED") } + tagged
              + QStringList{ QStringLiteral("-j"), QStringLiteral("ACCEPT") } },
    };

    QVector<IptRule> allRules = rules;
    allRules += mailRedirectRules();

    for (const IptRule &r : allRules) {
        // Insert (-I) rather than append so our ACCEPT rules take precedence over a
        // restrictive FORWARD policy or an earlier REJECT (common with ufw/Docker).
        QStringList args{ QStringLiteral("iptables") };
        args += r.table;
        args << QStringLiteral("-I") << r.chain;
        args += r.spec;

        QString out;
        if (sudo(args, &out) != 0) {
            emit errorOccurred(out.trimmed());
            return false;
        }
        m_state.rules.prepend(r);   // newest first → reverse-delete on teardown
        saveState();
    }
    return true;
}

QVector<InternetShareManager::IptRule> InternetShareManager::mailRedirectRules() const
{
    QVector<IptRule> rules;
    if (m_mailTcpPort == 0 || m_mailDports.isEmpty())
        return rules;

    const QStringList tagged{ QStringLiteral("-m"), QStringLiteral("comment"),
                              QStringLiteral("--comment"), kRuleTag };
    const QString tcp = QString::number(m_mailTcpPort);

    QStringList dports;
    for (int p : m_mailDports)
        dports << QString::number(p);

    // Redirect the device's mail connections to the local interceptor. multiport
    // lets one rule cover the whole standard mail set (and any custom ports).
    rules.append({ { QStringLiteral("-t"), QStringLiteral("nat") }, QStringLiteral("PREROUTING"),
        QStringList{ QStringLiteral("-i"), QStringLiteral("ppp+"),
                     QStringLiteral("-p"), QStringLiteral("tcp"),
                     QStringLiteral("-m"), QStringLiteral("multiport"),
                     QStringLiteral("--dports"), dports.join(QLatin1Char(',')) } + tagged
            + QStringList{ QStringLiteral("-j"), QStringLiteral("REDIRECT"),
                           QStringLiteral("--to-ports"), tcp } });

    // A REDIRECT lands in INPUT on the local host, which a restrictive policy
    // (ufw/Docker) may drop — explicitly accept the interceptor's port.
    rules.append({ {}, QStringLiteral("INPUT"),
        QStringList{ QStringLiteral("-i"), QStringLiteral("ppp+"),
                     QStringLiteral("-p"), QStringLiteral("tcp"),
                     QStringLiteral("--dport"), tcp } + tagged
            + QStringList{ QStringLiteral("-j"), QStringLiteral("ACCEPT") } });

    // Same treatment for DNS, redirected so names can be learned for TLS/SNI.
    if (m_mailUdpPort != 0) {
        const QString udp = QString::number(m_mailUdpPort);
        rules.append({ { QStringLiteral("-t"), QStringLiteral("nat") }, QStringLiteral("PREROUTING"),
            QStringList{ QStringLiteral("-i"), QStringLiteral("ppp+"),
                         QStringLiteral("-p"), QStringLiteral("udp"),
                         QStringLiteral("--dport"), QStringLiteral("53") } + tagged
                + QStringList{ QStringLiteral("-j"), QStringLiteral("REDIRECT"),
                               QStringLiteral("--to-ports"), udp } });
        rules.append({ {}, QStringLiteral("INPUT"),
            QStringList{ QStringLiteral("-i"), QStringLiteral("ppp+"),
                         QStringLiteral("-p"), QStringLiteral("udp"),
                         QStringLiteral("--dport"), udp } + tagged
                + QStringList{ QStringLiteral("-j"), QStringLiteral("ACCEPT") } });
    }

    return rules;
}

void InternetShareManager::teardownPrivileged()
{
    for (const IptRule &r : m_state.rules) {
        QStringList args{ QStringLiteral("iptables") };
        args += r.table;
        args << QStringLiteral("-D") << r.chain;
        args += r.spec;
        sudo(args);   // ignore failures — the rule may already be gone
    }
    m_state.rules.clear();

    if (m_state.prevIpForward >= 0) {
        sudo({ QStringLiteral("sysctl"), QStringLiteral("-w"),
               QStringLiteral("net.ipv4.ip_forward=%1").arg(m_state.prevIpForward) });
    }
}

// ── pppd ──────────────────────────────────────────────────────────────────

bool InternetShareManager::startPppd()
{
    m_pppd = new QProcess(this);
    m_pppd->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_pppd, &QProcess::readyRead, this, &InternetShareManager::onPppdOutput);
    connect(m_pppd,
            QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &InternetShareManager::onPppdFinished);

    QStringList args{
        QStringLiteral("-n"), AppSettings::pppdExecutable(),
        m_params.tty,
        QString::number(m_params.baud),
        QStringLiteral("%1:%2").arg(m_params.localIp, m_params.peerIp),
        QStringLiteral("noauth"), QStringLiteral("local"), QStringLiteral("nodetach"),
        QStringLiteral("nocrtscts"), QStringLiteral("lock"), QStringLiteral("nodefaultroute"),
        QStringLiteral("passive"), QStringLiteral("persist"),
        QStringLiteral("maxfail"), QStringLiteral("0"),
        QStringLiteral("holdoff"), QStringLiteral("3"),
    };
    if (!m_params.dns.isEmpty())
        args << QStringLiteral("ms-dns") << m_params.dns;
    args << QStringLiteral("linkname") << kLinkName;

    logCommand(AppSettings::sudoExecutable(), args);
    m_pppd->start(AppSettings::sudoExecutable(), args);
    if (!m_pppd->waitForStarted(5000)) {
        emit errorOccurred(tr("pppd failed to start (is the ppp package installed?)."));
        cleanupPppd();
        return false;
    }

    m_state.pidfile = kPidPrimary;
    saveState();
    return true;
}

void InternetShareManager::onPppdOutput()
{
    if (!m_pppd) return;
    const QString text = QString::fromLocal8Bit(m_pppd->readAll());
    const QStringList lines = text.split(QRegularExpression(QStringLiteral("[\\r\\n]+")),
                                         Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        qInfo().noquote() << QStringLiteral("[pppd] %1").arg(line);

        // "remote IP address 10.0.0.2" — IPCP is up, the device is online.
        if (line.contains(QStringLiteral("remote IP address"))) {
            const QString peer = line.section(QLatin1Char(' '), -1).trimmed();
            emit shareActive(m_params.localIp, peer.isEmpty() ? m_params.peerIp : peer);
            emit statusMessage(tr("Device online — %1 ↔ %2.")
                                   .arg(m_params.localIp, m_params.peerIp));
        }
    }
}

void InternetShareManager::onPppdFinished()
{
    if (m_stopping)
        return;   // stopShare()/recover() is driving teardown

    // pppd exited on its own (link lost, fatal error). Tear the rest down.
    cleanupPppd();
    teardownPrivileged();
    clearState();
    stopKeepalive();
    m_active = false;
    emit statusMessage(tr("The PPP link ended; Internet sharing stopped."));
    emit shareStopped();
}

void InternetShareManager::killPppd(bool force)
{
    int pid = -1;
    QStringList candidates;
    if (!m_state.pidfile.isEmpty())
        candidates << m_state.pidfile;
    candidates << kPidPrimary << kPidFallback;
    for (const QString &path : candidates) {
        QFile f(path);
        if (f.open(QIODevice::ReadOnly)) {
            pid = f.readAll().trimmed().toInt();
            if (pid > 0) break;
        }
    }
    const QString sig = force ? QStringLiteral("-9") : QStringLiteral("-15");
    if (pid > 0) {
        sudo({ QStringLiteral("kill"), sig, QString::number(pid) });
    } else {
        // No pid file (path differs by distro): fall back to matching our unique
        // linkname, which is specific enough not to hit any other pppd.
        sudo({ QStringLiteral("pkill"), sig, QStringLiteral("-f"),
               QStringLiteral("pppd .*linkname %1").arg(kLinkName) });
    }
}

void InternetShareManager::cleanupPppd()
{
    if (!m_pppd) return;
    m_pppd->disconnect(this);
    m_pppd->deleteLater();
    m_pppd = nullptr;
}

// ── Command execution ─────────────────────────────────────────────────────

int InternetShareManager::sudo(const QStringList &args, QString *output, int timeoutMs)
{
    QStringList full{ QStringLiteral("-n") };   // never prompt here; auth is done up front
    full += args;
    return runProcess(AppSettings::sudoExecutable(), full, output, nullptr, timeoutMs);
}

int InternetShareManager::runProcess(const QString &program, const QStringList &args,
                                     QString *output, const QProcessEnvironment *env,
                                     int timeoutMs)
{
    QProcess p;
    if (env)
        p.setProcessEnvironment(*env);
    p.setProcessChannelMode(QProcess::MergedChannels);

    logCommand(program, args);
    p.start(program, args);
    if (!p.waitForStarted(5000)) {
        if (output) *output = tr("failed to start %1").arg(program);
        return -1;
    }
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(1000);
        if (output) *output = tr("%1 timed out").arg(program);
        return -1;
    }
    if (output)
        *output = QString::fromLocal8Bit(p.readAll());
    return (p.exitStatus() == QProcess::NormalExit) ? p.exitCode() : -1;
}

int InternetShareManager::sudoWithPassword(const QStringList &args, const QString &password,
                                           QString *errOut)
{
    QProcess p;
    p.setProcessChannelMode(QProcess::SeparateChannels);
    // -S reads the password from stdin; -p "" suppresses the prompt text. The
    // password goes over the pipe, never into argv.
    QStringList full{ QStringLiteral("-S"), QStringLiteral("-p"), QString() };
    full += args;
    logCommand(AppSettings::sudoExecutable(), full);

    p.start(AppSettings::sudoExecutable(), full);
    if (!p.waitForStarted(5000)) {
        if (errOut) *errOut = tr("failed to start sudo");
        return -1;
    }
    p.write(password.toLocal8Bit());
    p.write("\n");
    p.closeWriteChannel();
    if (!p.waitForFinished(120000)) {
        p.kill();
        p.waitForFinished(1000);
        if (errOut) *errOut = tr("sudo timed out");
        return -1;
    }
    if (errOut)
        *errOut = QString::fromLocal8Bit(p.readAllStandardError());
    return (p.exitStatus() == QProcess::NormalExit) ? p.exitCode() : -1;
}

void InternetShareManager::logCommand(const QString &program, const QStringList &args)
{
    // argv-only; no secrets are ever placed in argv, so this is safe to log.
    qInfo().noquote() << QStringLiteral("[share] $ %1 %2").arg(program, args.join(QLatin1Char(' ')));
}

// ── Detection helpers (unprivileged) ────────────────────────────────────────

QString InternetShareManager::detectUplink()
{
    // Parse the default route (destination 00000000) from /proc/net/route.
    QFile f(QStringLiteral("/proc/net/route"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    QTextStream ts(&f);
    ts.readLine();   // header
    QString line;
    while (!(line = ts.readLine()).isNull()) {
        const QStringList c = line.split(QRegularExpression(QStringLiteral("\\s+")),
                                         Qt::SkipEmptyParts);
        // Iface Destination Gateway Flags RefCnt Use Metric Mask ...
        if (c.size() >= 2 && c.at(1) == QLatin1String("00000000"))
            return c.at(0);
    }
    return {};
}

QString InternetShareManager::detectDns()
{
    QFile f(QStringLiteral("/etc/resolv.conf"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    QTextStream ts(&f);
    QString line;
    while (!(line = ts.readLine()).isNull()) {
        line = line.trimmed();
        if (!line.startsWith(QLatin1String("nameserver")))
            continue;
        const QStringList c = line.split(QRegularExpression(QStringLiteral("\\s+")),
                                         Qt::SkipEmptyParts);
        if (c.size() < 2)
            continue;
        const QString ip = c.at(1);
        // Skip loopback resolvers (systemd-resolved's 127.0.0.53): not reachable by
        // the NAT'd device. Fall through so the caller uses a public resolver.
        if (ip.startsWith(QLatin1String("127.")))
            continue;
        return ip;
    }
    return {};
}

int InternetShareManager::readIpForward()
{
    QFile f(QStringLiteral("/proc/sys/net/ipv4/ip_forward"));
    if (!f.open(QIODevice::ReadOnly))
        return -1;
    bool ok = false;
    const int v = QString::fromLatin1(f.readAll()).trimmed().toInt(&ok);
    return ok ? v : -1;
}

// ── Keepalive ─────────────────────────────────────────────────────────────

void InternetShareManager::startKeepalive()
{
    if (!m_keepalive) {
        m_keepalive = new QTimer(this);
        m_keepalive->setInterval(kKeepaliveMs);
        connect(m_keepalive, &QTimer::timeout, this, [this]() {
            // Refresh the cached credential silently. Failure isn't fatal — pppd is
            // already root; stopShare() will simply re-authorize if needed.
            sudo({QStringLiteral("-v")});
        });
    }
    m_keepalive->start();
}

void InternetShareManager::stopKeepalive()
{
    if (m_keepalive)
        m_keepalive->stop();
}

// ── State file (crash recovery) ─────────────────────────────────────────────

QString InternetShareManager::stateFilePath()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
           + QStringLiteral("/internet-share.json");
}

void InternetShareManager::saveState() const
{
    const QString path = stateFilePath();
    QDir().mkpath(QFileInfo(path).absolutePath());

    QJsonArray rules;
    for (const IptRule &r : m_state.rules) {
        QJsonObject o;
        o.insert(QStringLiteral("table"), QJsonArray::fromStringList(r.table));
        o.insert(QStringLiteral("chain"), r.chain);
        o.insert(QStringLiteral("spec"),  QJsonArray::fromStringList(r.spec));
        rules.append(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("rules"), rules);
    root.insert(QStringLiteral("pidfile"), m_state.pidfile);
    root.insert(QStringLiteral("prevIpForward"), m_state.prevIpForward);

    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
}

bool InternetShareManager::loadState()
{
    QFile f(stateFilePath());
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();

    m_state = ShareState{};
    m_state.pidfile = root.value(QStringLiteral("pidfile")).toString();
    m_state.prevIpForward = root.value(QStringLiteral("prevIpForward")).toInt(-1);
    const QJsonArray rules = root.value(QStringLiteral("rules")).toArray();
    for (const QJsonValue &v : rules) {
        const QJsonObject o = v.toObject();
        IptRule r;
        for (const QJsonValue &t : o.value(QStringLiteral("table")).toArray())
            r.table << t.toString();
        r.chain = o.value(QStringLiteral("chain")).toString();
        for (const QJsonValue &s : o.value(QStringLiteral("spec")).toArray())
            r.spec << s.toString();
        m_state.rules.append(r);
    }
    return true;
}

void InternetShareManager::clearState()
{
    QFile::remove(stateFilePath());
}
