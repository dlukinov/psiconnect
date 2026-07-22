#pragma once

#include <QObject>
#include <QByteArray>
#include <QHash>
#include <QString>

class QTcpServer;
class QTcpSocket;
class QSslSocket;

/**
 * A TLS-terminating TCP relay, so a vintage device can use modern mail servers.
 *
 * The Psion's mail client speaks plain SMTP/POP3 with no usable TLS. This listens
 * in plaintext on the PPP side, opens a TLS connection to the real server (Qt +
 * OpenSSL do the modern handshake on the desktop), and then relays bytes verbatim
 * in both directions.
 *
 * It is deliberately a *transparent* pipe: the device's USER/PASS/AUTH exchange
 * simply flows through, so PsiConnect never sees or stores mail credentials — only
 * where to forward. Whatever authentication the provider allows just works.
 *
 * Needs no elevated privileges (binds a high port). One instance per protocol;
 * the class itself is protocol-agnostic apart from the STARTTLS handshake.
 */
class TlsRelay : public QObject
{
    Q_OBJECT

public:
    /** How to get an encrypted channel to the upstream server. */
    enum class TlsMode {
        Implicit,   ///< TLS from the first byte (POP3S 995 / SMTPS 465)
        StartTls,   ///< connect plaintext, negotiate up (POP3 110 / SMTP 587)
    };
    /** Only affects the STARTTLS handshake; Implicit mode is protocol-agnostic. */
    enum class Protocol { Pop3, Smtp };

    explicit TlsRelay(QObject *parent = nullptr);
    ~TlsRelay() override;

    void setUpstream(const QString &host, quint16 port, TlsMode mode, Protocol protocol);
    /** Short label used in log lines, e.g. "POP3". */
    void setLabel(const QString &label) { m_label = label; }

    bool start(quint16 localPort);
    void stop();
    bool isRunning() const;
    quint16 port() const { return m_localPort; }

    // Live statistics for the UI.
    qint64 bytesToDevice() const { return m_bytesToDevice; }
    qint64 bytesFromDevice() const { return m_bytesFromDevice; }
    int    connectionsServed() const { return m_connections; }
    void   resetStats();

signals:
    void started(quint16 port);
    void stopped();
    void statsChanged();
    void logLine(const QString &line);
    void errorOccurred(const QString &message);

private:
    // Where a STARTTLS negotiation has got to, per upstream socket.
    enum class Handshake {
        None,          ///< implicit TLS, or negotiation finished — just relay
        AwaitGreeting, ///< waiting for the server's opening banner
        AwaitEhlo,     ///< SMTP: waiting for the EHLO capability block
        AwaitStartTls, ///< waiting for the go-ahead reply to STLS/STARTTLS
    };

    void onNewConnection();
    void onClientReadyRead(QTcpSocket *client);
    void onUpstreamReadyRead(QSslSocket *up);
    void onUpstreamEncrypted(QSslSocket *up);
    /** Drive the plaintext STARTTLS dance; returns false if the pair was closed. */
    bool advanceStartTls(QSslSocket *up, const QByteArray &line);
    void closePair(QTcpSocket *client);

    QTcpServer *m_server{nullptr};
    QString     m_label;
    QString     m_upstreamHost;
    quint16     m_upstreamPort{0};
    TlsMode     m_mode{TlsMode::Implicit};
    Protocol    m_protocol{Protocol::Pop3};
    quint16     m_localPort{0};

    QHash<QTcpSocket *, QSslSocket *> m_clientToUpstream;
    QHash<QSslSocket *, QTcpSocket *> m_upstreamToClient;
    QHash<QTcpSocket *, QByteArray>   m_pendingToUpstream;  ///< buffered until TLS is up
    QHash<QSslSocket *, Handshake>    m_handshake;
    QHash<QSslSocket *, QByteArray>   m_greeting;           ///< replayed to the device
    QHash<QSslSocket *, QByteArray>   m_lineBuf;            ///< partial line during STARTTLS

    qint64 m_bytesToDevice{0};
    qint64 m_bytesFromDevice{0};
    int    m_connections{0};
};
