#pragma once

#include <QObject>
#include <QString>
#include <QProcess>
#include <QTimer>
#include <QFutureWatcher>

class NcpdProcess;

class PdaProfile;
class PlpConnection;

/**
 * High-level manager that owns the ncpd process and the PlpConnection.
 *
 * Workflow:
 *  1. User selects a profile (or DeviceDetector fires autodetect).
 *  2. ConnectionManager starts ncpd on the selected serial port.
 *  3. ConnectionManager calls PlpConnection::connect() to reach ncpd.
 *  4. On success, emits deviceConnected().
 *  5. Monitors ncpd process; on exit emits deviceDisconnected().
 */
class ConnectionManager : public QObject
{
    Q_OBJECT

public:
    explicit ConnectionManager(QObject *parent = nullptr);
    ~ConnectionManager() override;

    /** Start ncpd and connect to the Psion on the given serial port. */
    void connectDevice(PdaProfile *profile, const QString &serialPort);

    /** Disconnect and stop ncpd. */
    void disconnectDevice();

    bool isConnected() const;

    /** Whether PsiConnect currently owns a running ncpd process (starting or up). */
    bool isOwnNcpdRunning() const { return m_ncpdProcess != nullptr; }

    PlpConnection* connection() const;

    PdaProfile* activeProfile() const;

    /**
     * Best-effort check whether something is already listening on the ncpd TCP
     * port (127.0.0.1:port). If true, a foreign ncpd — typically the system
     * plptools service — is squatting on the port: PsiConnect's own ncpd will
     * fail to bind and the client would silently talk to the stranger, which is
     * usually bound to a different serial device. Used to warn before connecting.
     */
    static bool isNcpdPortInUse(int port);

    /**
     * Whether a foreground device operation (e.g. an organizer sync) is in
     * progress. The plptools connection is not reentrant, so other device access
     * (device-info polling, etc.) must defer while this is true.
     */
    bool isDeviceBusy() const { return m_deviceBusy; }
    /** Ending a busy spell emits deviceContentsChanged(): the operation may have written. */
    void setDeviceBusy(bool busy);

    /** For changes made without setDeviceBusy (e.g. File Manager uploads and deletes). */
    void notifyDeviceContentsChanged() { emit deviceContentsChanged(); }

signals:
    void deviceConnected(PdaProfile *profile);
    void deviceDisconnected();
    void statusMessage(const QString &message);
    void errorOccurred(const QString &message);
    /**
     * A device operation finished or files on the device changed, so drive
     * sizes, free space or even whether a drive is usable may be different.
     */
    void deviceContentsChanged();

private slots:
    void onNcpdStarted();
    void onNcpdFinished(int exitCode, QProcess::ExitStatus status);
    void onNcpdError(QProcess::ProcessError error);
    void scheduleRetry();
    void onConnectFinished();

private:
    void startNcpd(const QString &serialPort);
    void launchConnectWorker();

    NcpdProcess *m_ncpdProcess{nullptr};
    PlpConnection *m_connection{nullptr};
    PdaProfile *m_activeProfile{nullptr};
    QTimer *m_retryTimer{nullptr};
    QFutureWatcher<bool> *m_connectWatcher{nullptr};
    bool m_connectInProgress{false};
    bool m_deviceBusy{false};
    QString m_pendingPort;
    int m_ncpdPort{7501};   // TCP port for this session's ncpd (from AppSettings)

    static constexpr int CONNECT_RETRY_MS = 2000;
};
