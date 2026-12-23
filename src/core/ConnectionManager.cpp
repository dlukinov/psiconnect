#include "ConnectionManager.h"
#include "NcpdProcess.h"
#include "PlpConnection.h"
#include "PdaProfile.h"
#include "AppSettings.h"

#include <QDebug>
#include <QHostAddress>
#include <QTcpSocket>
#include <QtConcurrent/QtConcurrentRun>

ConnectionManager::ConnectionManager(QObject *parent)
    : QObject(parent)
    , m_connection(new PlpConnection(this))
    , m_retryTimer(new QTimer(this))
    , m_connectWatcher(new QFutureWatcher<bool>(this))
{
    m_retryTimer->setSingleShot(true);
    m_retryTimer->setInterval(CONNECT_RETRY_MS);
    connect(m_retryTimer, &QTimer::timeout, this, &ConnectionManager::launchConnectWorker);

    connect(m_connectWatcher, &QFutureWatcher<bool>::finished,
            this, &ConnectionManager::onConnectFinished);

    connect(m_connection, &PlpConnection::disconnected, this, [this]() {
        emit deviceDisconnected();
    });

    // Surface RPCS-server bootstrap progress (uploaded from a worker thread) in
    // the UI status area.
    connect(m_connection, &PlpConnection::rpcsServerProgress,
            this, &ConnectionManager::statusMessage);
}

ConnectionManager::~ConnectionManager()
{
    disconnectDevice();
}

void ConnectionManager::connectDevice(PdaProfile *profile, const QString &serialPort)
{
    if (isConnected()) disconnectDevice();

    m_activeProfile = profile;
    m_pendingPort   = serialPort;
    m_connectInProgress = false;

    // Capture the configured port for the whole session so the spawned ncpd and
    // the client (launchConnectWorker) always agree, even if the user edits the
    // setting mid-session.
    m_ncpdPort = AppSettings::ncpdPort();

    emit statusMessage(tr("Starting ncpd on %1…").arg(serialPort));
    startNcpd(serialPort);
}

void ConnectionManager::startNcpd(const QString &serialPort)
{
    m_ncpdProcess = new NcpdProcess(this);
    connect(m_ncpdProcess, &QProcess::started,
            this, &ConnectionManager::onNcpdStarted);
    connect(m_ncpdProcess,
            QOverload<int, QProcess::ExitStatus>::of(&NcpdProcess::finished),
            this, &ConnectionManager::onNcpdFinished);
    connect(m_ncpdProcess, &QProcess::errorOccurred,
            this, &ConnectionManager::onNcpdError);

    connect(m_ncpdProcess, &QProcess::readyReadStandardOutput, this, [this]() {
        if (!m_ncpdProcess) return;
        const QString out = QString::fromLocal8Bit(m_ncpdProcess->readAllStandardOutput()).trimmed();
        if (!out.isEmpty()) {
            qInfo().noquote() << QStringLiteral("[ncpd] %1").arg(out);
        }
    });
    connect(m_ncpdProcess, &QProcess::readyReadStandardError, this, [this]() {
        if (!m_ncpdProcess) return;
        const QString err = QString::fromLocal8Bit(m_ncpdProcess->readAllStandardError()).trimmed();
        if (!err.isEmpty()) {
            qWarning().noquote() << QStringLiteral("[ncpd] %1").arg(err);
        }
    });

    // ncpd options:
    //  -d  --dontfork     Stay in foreground (required so we own the process)
    //  -s  --serial=DEV   Serial device
    //  -b  --baudrate=N   Baud rate (required for SIBO/Series 3; omit for EPOC default)
    //  -e  --autoexit     Exit when Psion disconnects
    //  -p  --port=H:P     TCP endpoint ncpd listens on. Pinning this to our
    //                     configured port (default 7501) keeps us off any
    //                     system-wide ncpd and lets the user pick a free port.
    QStringList args {
        QStringLiteral("-d"),
        QStringLiteral("-s"), serialPort,
        QStringLiteral("-e"),
        QStringLiteral("-p"), QStringLiteral("127.0.0.1:%1").arg(m_ncpdPort),
    };
    const int baud = m_activeProfile ? m_activeProfile->baudRate() : 0;
    if (baud > 0) {
        args << QStringLiteral("-b") << QString::number(baud);
    }
    m_ncpdProcess->setProcessChannelMode(QProcess::SeparateChannels);
    m_ncpdProcess->start(AppSettings::ncpdExecutable(), args);
}

void ConnectionManager::onNcpdStarted()
{
    // Give ncpd a moment to open its TCP socket, then start polling
    emit statusMessage(tr("ncpd started, waiting for Psion on %1…").arg(m_pendingPort));
    m_retryTimer->start(1000); // first attempt after 1 s
}

void ConnectionManager::launchConnectWorker()
{
    if (m_connectInProgress || m_connection->isConnected()) return;
    if (!m_ncpdProcess) return;  // ncpd already gone

    m_connectInProgress = true;

    // Run the blocking TCP+NCP$INFO exchange in a thread pool thread
    // so the Qt event loop (and therefore the GUI) stays responsive.
    QFuture<bool> future = QtConcurrent::run([this]() {
        if (!m_connection->connect(QStringLiteral("127.0.0.1"), m_ncpdPort))
            return false;

        // Bring the SIBO remote command service online right after connecting
        // (uploads M:\SYS$RPCS.IMG when the device has no RPCS server). Doing it
        // here — on the worker thread, before deviceConnected fires — means every
        // feature that needs RPCS (process list, owner/extended device info, open
        // file detection) has it ready. Best-effort: a failure doesn't abort the
        // connection, since RFSV-only features still work.
        if (!m_connection->ensureRpcsServer())
            qWarning() << "ConnectionManager: RPCS service unavailable —"
                       << m_connection->errorString();
        return true;
    });
    m_connectWatcher->setFuture(future);
}

void ConnectionManager::onConnectFinished()
{
    m_connectInProgress = false;
    const bool ok = m_connectWatcher->result();

    if (ok) {
        // Success – PlpConnection already emitted connected(); update profile
        if (m_activeProfile) {
            m_activeProfile->setLastConnected(QDateTime::currentDateTime());
            m_activeProfile->setLastPort(m_pendingPort);
            emit statusMessage(tr("Connected to %1").arg(m_activeProfile->name()));
            emit deviceConnected(m_activeProfile);
        }
        return;
    }

    // Failed this attempt – report the specific reason and schedule retry
    const QString err = m_connection->errorString();
    if (err.contains(QLatin1String("NOPSION"), Qt::CaseInsensitive)
        || err.contains(QLatin1String("AGAIN"),  Qt::CaseInsensitive)
        || err.isEmpty())
    {
        emit statusMessage(tr("Waiting for Psion on %1…").arg(m_pendingPort));
    } else {
        emit statusMessage(tr("Connect attempt failed: %1 — retrying…").arg(err));
    }

    // Retry as long as ncpd is still running
    if (m_ncpdProcess && m_ncpdProcess->state() == QProcess::Running) {
        m_retryTimer->start();
    }
}

void ConnectionManager::scheduleRetry()
{
    // kept for moc compatibility (slot declared in header)
}

void ConnectionManager::onNcpdFinished(int exitCode, QProcess::ExitStatus /*status*/)
{
    m_retryTimer->stop();

    // Cancel any in-flight worker (result will be discarded)
    if (m_connectWatcher->isRunning()) {
        m_connectWatcher->waitForFinished();
    }
    m_connectInProgress = false;

    // Capture output for diagnostics
    const QString ncpdOutput = m_ncpdProcess
        ? QString::fromLocal8Bit(m_ncpdProcess->readAll()).trimmed()
        : QString{};

    m_ncpdProcess->deleteLater();
    m_ncpdProcess = nullptr;

    if (m_connection->isConnected()) {
        m_connection->disconnect();
    }

    if (exitCode != 0) {
        QString msg = tr("ncpd exited with code %1").arg(exitCode);
        if (!ncpdOutput.isEmpty())
            msg += QStringLiteral(": ") + ncpdOutput;
        emit errorOccurred(msg);
    } else {
        // Clean exit (Psion disconnected via -e autoexit)
        emit deviceDisconnected();
    }
}

void ConnectionManager::onNcpdError(QProcess::ProcessError error)
{
    m_retryTimer->stop();
    const QString msg = [error]() -> QString {
        switch (error) {
        case QProcess::FailedToStart: return tr("ncpd failed to start — is plptools installed?");
        case QProcess::Crashed:       return tr("ncpd crashed");
        default:                      return tr("ncpd process error");
        }
    }();
    emit errorOccurred(msg);
}

void ConnectionManager::disconnectDevice()
{
    m_retryTimer->stop();

    if (m_connectWatcher->isRunning()) {
        m_connectWatcher->waitForFinished();
    }
    m_connectInProgress = false;

    m_connection->disconnect();

    if (m_ncpdProcess) {
        m_ncpdProcess->terminate();
        if (!m_ncpdProcess->waitForFinished(2000))
            m_ncpdProcess->kill();
        m_ncpdProcess->deleteLater();
        m_ncpdProcess = nullptr;
    }
    m_activeProfile = nullptr;
}

bool ConnectionManager::isConnected() const
{
    return m_connection->isConnected();
}

PlpConnection* ConnectionManager::connection() const { return m_connection; }
PdaProfile*    ConnectionManager::activeProfile() const { return m_activeProfile; }

bool ConnectionManager::isNcpdPortInUse(int port)
{
    // If we can open a TCP connection to the loopback port, something is already
    // listening there — almost certainly a stray/system ncpd. A short timeout
    // keeps this snappy; loopback connects succeed near-instantly when a
    // listener is present and fail fast (connection refused) when it isn't.
    QTcpSocket sock;
    sock.connectToHost(QHostAddress::LocalHost, static_cast<quint16>(port));
    const bool inUse = sock.waitForConnected(300);
    sock.abort();
    return inUse;
}

void ConnectionManager::setDeviceBusy(bool busy)
{
    const bool finished = m_deviceBusy && !busy;
    m_deviceBusy = busy;
    if (finished) emit deviceContentsChanged();
}
