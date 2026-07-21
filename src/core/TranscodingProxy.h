#pragma once

#include <QObject>
#include <QByteArray>
#include <QHash>
#include <QList>
#include <QSet>

class QTcpServer;
class QTcpSocket;
class QNetworkAccessManager;
class QNetworkReply;
class QUrl;

/**
 * A small in-process HTTP proxy that lets a vintage device (e.g. a Psion running
 * Opera) reach the modern web.
 *
 * The device browser is pointed at this proxy (its HTTP and HTTPS proxy slots).
 * It sends old-style absolute-URI proxy requests in plaintext:
 *
 *     GET https://example.com/ HTTP/1.0
 *
 * The proxy fetches the URL with QNetworkAccessManager — so the desktop's Qt +
 * OpenSSL performs the modern TLS 1.2/1.3 handshake — and returns the decrypted
 * body to the device as a simple HTTP/1.0 response. That sidesteps the device's
 * obsolete TLS/cert stack, which is why modern HTTPS sites otherwise fail on it.
 *
 * Needs no elevated privileges: it just binds a high TCP port. Content transcoding
 * (image downscaling, charset conversion, script stripping) is layered on later;
 * this class is the pass-through TLS-terminating core.
 */
class TranscodingProxy : public QObject
{
    Q_OBJECT

public:
    explicit TranscodingProxy(QObject *parent = nullptr);
    ~TranscodingProxy() override;

    /** Start listening on 0.0.0.0:<port>. Returns false if the bind fails. */
    bool start(quint16 port);
    void stop();
    bool isRunning() const;
    quint16 port() const { return m_port; }

signals:
    void started(quint16 port);
    void stopped();
    /** One request completed (or failed, status <= 0 for a transport error). */
    void requestServed(const QString &method, const QString &url, int status, qint64 bytes);
    void logLine(const QString &line);
    void errorOccurred(const QString &message);

private:
    void onNewConnection();
    void onClientReadyRead(QTcpSocket *client);
    void onClientDisconnected(QTcpSocket *client);
    void dispatch(QTcpSocket *client, const QByteArray &head, const QByteArray &body);
    void fetch(QTcpSocket *client, const QByteArray &method, const QUrl &url,
               const QList<QByteArray> &reqHeaderLines, const QByteArray &body);
    void onReplyFinished(QNetworkReply *reply);
    void sendStatus(QTcpSocket *client, int code, const QString &reason,
                    const QString &message);
    void closeClient(QTcpSocket *client);

    QTcpServer            *m_server{nullptr};
    QNetworkAccessManager *m_nam{nullptr};
    quint16                m_port{0};

    QHash<QTcpSocket *, QByteArray>   m_buffers;      // per-connection request bytes
    QSet<QTcpSocket *>                m_dispatched;   // request already handled (Connection: close)
    QHash<QNetworkReply *, QTcpSocket *> m_replyClient;
    QHash<QNetworkReply *, QString>   m_replyUrl;     // for logging
    QHash<QNetworkReply *, QByteArray> m_replyMethod;

    static constexpr int kMaxHeaderBytes = 64 * 1024;
};
