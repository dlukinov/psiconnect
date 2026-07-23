#pragma once

#include <QObject>
#include <QHash>
#include <QStringList>

class QUdpSocket;
class QHostAddress;

/**
 * A forwarding DNS resolver that remembers which name each address came from.
 *
 * Mail interception recovers the device's original destination from the socket
 * (SO_ORIGINAL_DST), which yields an *address* — but TLS needs the server's *name*,
 * both for SNI and for certificate verification. The device tells us that name
 * itself, in the DNS lookup it makes just before connecting: with the share's
 * iptables rules redirecting the device's UDP/53 traffic here, every answer we
 * relay back also teaches us an address→name mapping.
 *
 * Queries are forwarded verbatim to the host's real resolver and the replies are
 * passed straight back, so this is a pure pass-through — it only *watches*. It
 * binds an unprivileged high port; the redirect does the rest.
 */
class DnsSniffer : public QObject
{
    Q_OBJECT

public:
    explicit DnsSniffer(QObject *parent = nullptr);
    ~DnsSniffer() override;

    /** The real resolver to forward to (e.g. the one pppd hands the device). */
    void setResolver(const QString &address) { m_resolver = address; }

    bool start();
    void stop();
    bool isRunning() const;
    /** Port to point the iptables REDIRECT at; 0 when not running. */
    quint16 port() const { return m_port; }

    /** The name the device looked up to get this address, or empty if unseen. */
    QString hostFor(const QHostAddress &address) const;

    /**
     * Extract the queried name and the A/AAAA addresses it resolved to.
     * Exposed (and static) so the wire-format parsing can be unit-tested without
     * sockets. Returns false if the message is malformed or is not a reply.
     */
    static bool parseReply(const QByteArray &message, QString *name, QStringList *addresses);

signals:
    void logLine(const QString &line);

private:
    void onDatagram();
    void remember(const QString &address, const QString &name);

    QUdpSocket *m_socket{nullptr};
    QString     m_resolver;
    quint16     m_port{0};

    // Bounded address→name cache; oldest entries are evicted first.
    QHash<QString, QString> m_names;
    QStringList             m_order;
};
