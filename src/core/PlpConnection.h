#pragma once

#include <QObject>
#include <QString>
#include <memory>

// Forward declarations from plptools
class RFSV;
class RPCS;
class RFSVFactory;
class RPCSFactory;
class TCPSocket;

/**
 * Wraps a live connection to the ncpd daemon (plptools).
 *
 * ncpd is the daemon that manages the serial link to the Psion.
 * This class connects to ncpd via TCP (127.0.0.1:7501) and
 * instantiates RFSV (file system) and RPCS (process/system) handles.
 *
 * Supports both SIBO (rfsv16/rpcs16) and EPOC (rfsv32/rpcs32) — the
 * RFSVFactory/RPCSFactory classes auto-select the correct variant.
 */
class PlpConnection : public QObject
{
    Q_OBJECT

public:
    static constexpr int DEFAULT_PORT = 7501;

    explicit PlpConnection(QObject *parent = nullptr);
    ~PlpConnection() override;

    /** Connect to the ncpd daemon. Returns true on success. */
    bool connect(const QString &host = QStringLiteral("127.0.0.1"),
                 int port = DEFAULT_PORT);

    /** Disconnect from ncpd and release resources. */
    void disconnect();

    bool isConnected() const;

    /** Access to the RFSV (remote file system) handle. nullptr when not connected. */
    RFSV* rfsvHandle() const;

    /** Access to the RPCS (remote process/system) handle. nullptr when not connected. */
    RPCS* rpcsHandle() const;

    /**
     * Whether the RPCS (remote command) service actually responds. On SIBO the
     * handle can exist yet every command returns E_PSI_FILE_DISC because the
     * device has no SYS$RPCS server running, so this sends a real command.
     */
    bool rpcsAvailable() const;

    /**
     * Ensure the SIBO RPCS server is running. If RPCS isn't responding, upload
     * the bundled server image to M:\SYS$RPCS.IMG (via RFSV) and reconnect so the
     * device loads it. No-op (returns true) on EPOC or when RPCS already works.
     * Returns true if RPCS is available afterwards.
     */
    bool ensureRpcsServer();

    QString errorString() const;

signals:
    void connected();
    void disconnected();
    void errorOccurred(const QString &message);

    /** Progress messages while bootstrapping the RPCS server (uploading image). */
    void rpcsServerProgress(const QString &message);

private:
    bool m_connected{false};
    QString m_errorString;

    std::unique_ptr<RFSVFactory> m_rfsvFactory;
    std::unique_ptr<RPCSFactory> m_rpcsFactory;
    RFSV* m_rfsv{nullptr};
    RPCS* m_rpcs{nullptr};
};
