#include "TlsRelay.h"

#include <QHostAddress>
#include <QSslError>
#include <QSslSocket>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>

namespace {

// SMTP replies may span several lines: continuation lines put '-' in the 4th
// column ("250-STARTTLS"), the final one a space ("250 OK").
bool isFinalSmtpLine(const QByteArray &line)
{
    return line.size() >= 4 && line.at(3) == ' ';
}

bool smtpCodeIs(const QByteArray &line, const char *code)
{
    return line.startsWith(code);
}

} // namespace

TlsRelay::TlsRelay(QObject *parent)
    : QObject(parent)
{
}

TlsRelay::~TlsRelay()
{
    stop();
}

bool TlsRelay::isRunning() const
{
    return m_server != nullptr;
}

void TlsRelay::setUpstream(const QString &host, quint16 port, TlsMode mode, Protocol protocol)
{
    m_upstreamHost = host;
    m_upstreamPort = port;
    m_mode = mode;
    m_protocol = protocol;
}

void TlsRelay::resetStats()
{
    m_bytesToDevice = 0;
    m_bytesFromDevice = 0;
    m_connections = 0;
    emit statsChanged();
}

bool TlsRelay::start(quint16 localPort)
{
    if (m_server) return true;

    if (m_upstreamHost.isEmpty() || m_upstreamPort == 0) {
        emit errorOccurred(tr("%1 relay: no server configured.").arg(m_label));
        return false;
    }

    m_server = new QTcpServer(this);
    connect(m_server, &QTcpServer::newConnection, this, &TlsRelay::onNewConnection);
    if (!m_server->listen(QHostAddress::Any, localPort)) {
        const QString err = m_server->errorString();
        m_server->deleteLater();
        m_server = nullptr;
        emit errorOccurred(tr("%1 relay: could not listen on port %2: %3")
                               .arg(m_label).arg(localPort).arg(err));
        return false;
    }

    m_localPort = m_server->serverPort();
    emit started(m_localPort);
    emit logLine(tr("%1 relay listening on port %2 → %3:%4 (%5)")
                     .arg(m_label).arg(m_localPort).arg(m_upstreamHost).arg(m_upstreamPort)
                     .arg(m_mode == TlsMode::Implicit ? tr("TLS") : tr("STARTTLS")));
    return true;
}

void TlsRelay::stop()
{
    if (!m_server) return;

    const auto clients = m_clientToUpstream.keys();
    for (QTcpSocket *c : clients)
        closePair(c);

    m_server->close();
    m_server->deleteLater();
    m_server = nullptr;
    m_localPort = 0;
    emit stopped();
}

void TlsRelay::onNewConnection()
{
    while (m_server && m_server->hasPendingConnections()) {
        QTcpSocket *client = m_server->nextPendingConnection();
        auto *up = new QSslSocket(this);

        m_clientToUpstream.insert(client, up);
        m_upstreamToClient.insert(up, client);
        m_pendingToUpstream.insert(client, QByteArray());
        m_handshake.insert(up, m_mode == TlsMode::Implicit ? Handshake::None
                                                           : Handshake::AwaitGreeting);
        ++m_connections;
        emit statsChanged();

        connect(client, &QTcpSocket::readyRead, this,
                [this, client]() { onClientReadyRead(client); });
        connect(client, &QTcpSocket::disconnected, this,
                [this, client]() { closePair(client); });

        connect(up, &QSslSocket::readyRead, this, [this, up]() { onUpstreamReadyRead(up); });
        connect(up, &QSslSocket::encrypted, this, [this, up]() { onUpstreamEncrypted(up); });
        connect(up, &QSslSocket::disconnected, this,
                [this, up]() { closePair(m_upstreamToClient.value(up)); });
        connect(up, QOverload<const QList<QSslError> &>::of(&QSslSocket::sslErrors), this,
                [this, up](const QList<QSslError> &errs) {
            QStringList msgs;
            for (const QSslError &e : errs) msgs << e.errorString();
            // Deliberately not ignored: a bad certificate should fail loudly
            // rather than silently downgrade the user's mail session.
            emit errorOccurred(tr("%1 relay: TLS error talking to %2: %3")
                                   .arg(m_label, m_upstreamHost, msgs.join(QStringLiteral("; "))));
            closePair(m_upstreamToClient.value(up));
        });
        connect(up, &QAbstractSocket::errorOccurred, this,
                [this, up](QAbstractSocket::SocketError) {
            emit errorOccurred(tr("%1 relay: %2").arg(m_label, up->errorString()));
            closePair(m_upstreamToClient.value(up));
        });

        if (m_mode == TlsMode::Implicit)
            up->connectToHostEncrypted(m_upstreamHost, m_upstreamPort);
        else
            up->connectToHost(m_upstreamHost, m_upstreamPort);
    }
}

void TlsRelay::onClientReadyRead(QTcpSocket *client)
{
    QSslSocket *up = m_clientToUpstream.value(client);
    if (!up) return;

    const QByteArray data = client->readAll();
    if (data.isEmpty()) return;
    m_bytesFromDevice += data.size();
    emit statsChanged();

    // Until the tunnel is encrypted (and any STARTTLS dance is done) hold the
    // device's bytes back, so nothing of the session leaks in the clear.
    if (up->isEncrypted() && m_handshake.value(up) == Handshake::None)
        up->write(data);
    else
        m_pendingToUpstream[client] += data;
}

void TlsRelay::onUpstreamEncrypted(QSslSocket *up)
{
    QTcpSocket *client = m_upstreamToClient.value(up);
    if (!client) return;

    m_handshake[up] = Handshake::None;

    // In STARTTLS mode we consumed the server's banner during negotiation, but the
    // device is still waiting for one and neither POP3 nor SMTP re-issues it after
    // the upgrade — so replay what we saw.
    const QByteArray greeting = m_greeting.take(up);
    if (!greeting.isEmpty()) {
        client->write(greeting);
        m_bytesToDevice += greeting.size();
    }

    const QByteArray pending = m_pendingToUpstream.value(client);
    if (!pending.isEmpty()) {
        up->write(pending);
        m_pendingToUpstream[client].clear();
    }

    emit logLine(tr("%1 relay: secure channel to %2 established")
                     .arg(m_label, m_upstreamHost));
    emit statsChanged();
}

void TlsRelay::onUpstreamReadyRead(QSslSocket *up)
{
    QTcpSocket *client = m_upstreamToClient.value(up);
    if (!client) return;

    // Plaintext STARTTLS negotiation: consume line by line, don't forward.
    if (m_handshake.value(up) != Handshake::None) {
        m_lineBuf[up] += up->readAll();
        forever {
            const int nl = m_lineBuf[up].indexOf('\n');
            if (nl < 0) break;
            QByteArray line = m_lineBuf[up].left(nl + 1);
            m_lineBuf[up].remove(0, nl + 1);
            if (!advanceStartTls(up, line)) return;
            if (m_handshake.value(up) == Handshake::None) break;   // handshake started
        }
        return;
    }

    const QByteArray data = up->readAll();
    if (data.isEmpty()) return;
    m_bytesToDevice += data.size();
    client->write(data);
    emit statsChanged();
}

bool TlsRelay::advanceStartTls(QSslSocket *up, const QByteArray &line)
{
    const QByteArray trimmed = line.trimmed();

    switch (m_handshake.value(up)) {
    case Handshake::AwaitGreeting:
        m_greeting[up] += line;    // replayed to the device once encrypted
        if (m_protocol == Protocol::Pop3) {
            if (!trimmed.startsWith("+OK")) {
                emit errorOccurred(tr("%1 relay: unexpected greeting: %2")
                                       .arg(m_label, QString::fromLatin1(trimmed)));
                closePair(m_upstreamToClient.value(up));
                return false;
            }
            up->write("STLS\r\n");
            m_handshake[up] = Handshake::AwaitStartTls;
        } else {
            if (!smtpCodeIs(trimmed, "220")) {
                emit errorOccurred(tr("%1 relay: unexpected greeting: %2")
                                       .arg(m_label, QString::fromLatin1(trimmed)));
                closePair(m_upstreamToClient.value(up));
                return false;
            }
            if (!isFinalSmtpLine(trimmed)) return true;   // multi-line banner
            // A server generally wants EHLO before it will accept STARTTLS.
            up->write("EHLO psiconnect\r\n");
            m_handshake[up] = Handshake::AwaitEhlo;
        }
        return true;

    case Handshake::AwaitEhlo:
        if (!smtpCodeIs(trimmed, "250")) {
            emit errorOccurred(tr("%1 relay: EHLO refused: %2")
                                   .arg(m_label, QString::fromLatin1(trimmed)));
            closePair(m_upstreamToClient.value(up));
            return false;
        }
        if (!isFinalSmtpLine(trimmed)) return true;       // more capabilities
        up->write("STARTTLS\r\n");
        m_handshake[up] = Handshake::AwaitStartTls;
        return true;

    case Handshake::AwaitStartTls: {
        const bool ok = (m_protocol == Protocol::Pop3) ? trimmed.startsWith("+OK")
                                                       : smtpCodeIs(trimmed, "220");
        if (!ok) {
            emit errorOccurred(tr("%1 relay: server declined STARTTLS: %2")
                                   .arg(m_label, QString::fromLatin1(trimmed)));
            closePair(m_upstreamToClient.value(up));
            return false;
        }
        m_handshake[up] = Handshake::None;   // onUpstreamEncrypted() finishes up
        up->startClientEncryption();
        return true;
    }

    case Handshake::None:
        return true;
    }
    return true;
}

void TlsRelay::closePair(QTcpSocket *client)
{
    if (!client) return;
    if (!m_clientToUpstream.contains(client)) return;   // already torn down

    QSslSocket *up = m_clientToUpstream.take(client);
    m_pendingToUpstream.remove(client);
    if (up) {
        m_upstreamToClient.remove(up);
        m_handshake.remove(up);
        m_greeting.remove(up);
        m_lineBuf.remove(up);
        up->disconnect(this);
        up->abort();
        up->deleteLater();
    }
    client->disconnect(this);
    client->abort();
    client->deleteLater();
}
