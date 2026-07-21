#include "TranscodingProxy.h"

#include "AppSettings.h"

#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTextCodec>
#include <QUrl>

namespace {

// Request headers we pass through to the upstream fetch. Everything else (Host,
// Connection, Proxy-*, Accept-Encoding, Content-Length) is set by QNAM or dropped.
bool isForwardableHeader(const QByteArray &name)
{
    static const QList<QByteArray> ok = {
        "accept", "accept-language", "user-agent", "cookie", "referer",
        "content-type", "cache-control", "authorization"
    };
    return ok.contains(name.toLower());
}

QByteArray guessContentType(QNetworkReply *reply)
{
    const QByteArray ct = reply->rawHeader("Content-Type");
    return ct.isEmpty() ? QByteArrayLiteral("text/html; charset=utf-8") : ct;
}

// The media type without parameters, e.g. "text/html; charset=utf-8" -> "text/html".
QByteArray mediaTypeOf(const QByteArray &contentType)
{
    const int semi = contentType.indexOf(';');
    return (semi < 0 ? contentType : contentType.left(semi)).trimmed();
}

// The charset parameter of a Content-Type, lowercased ("" if none).
QByteArray charsetOf(const QByteArray &contentType)
{
    const QByteArray l = contentType.toLower();
    int i = l.indexOf("charset=");
    if (i < 0) return {};
    i += 8;
    QByteArray v;
    while (i < l.size() && l.at(i) != ';' && l.at(i) != ' '
           && l.at(i) != '"' && l.at(i) != '\'') { v += l.at(i); ++i; }
    return v.trimmed();
}

// Is this a text-ish body worth transcoding?
bool isTextual(const QByteArray &contentType)
{
    const QByteArray l = contentType.toLower();
    return l.contains("text/") || l.contains("html") || l.contains("javascript")
        || l.contains("json")  || l.contains("xml");
}

// Rewrite any charset declaration in the markup to the target, so the browser
// doesn't override our HTTP header with a stale <meta charset>.
void rewriteMetaCharset(QString &html, const QString &target)
{
    const QRegularExpression quoted(QStringLiteral("charset\\s*=\\s*([\"'])[A-Za-z0-9_\\-]+\\1"),
                                    QRegularExpression::CaseInsensitiveOption);
    const QRegularExpression bare(QStringLiteral("charset\\s*=\\s*[A-Za-z0-9_\\-]+"),
                                  QRegularExpression::CaseInsensitiveOption);
    html.replace(quoted, QStringLiteral("charset=\"%1\"").arg(target));
    html.replace(bare,   QStringLiteral("charset=%1").arg(target));
}

} // namespace

TranscodingProxy::TranscodingProxy(QObject *parent)
    : QObject(parent)
    , m_nam(new QNetworkAccessManager(this))
{
    // Fetch upstream directly, ignoring any system/env proxy.
    m_nam->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
}

TranscodingProxy::~TranscodingProxy()
{
    stop();
}

bool TranscodingProxy::isRunning() const
{
    return m_server != nullptr;
}

bool TranscodingProxy::start(quint16 port)
{
    if (m_server)
        return true;

    m_server = new QTcpServer(this);
    connect(m_server, &QTcpServer::newConnection, this, &TranscodingProxy::onNewConnection);

    if (!m_server->listen(QHostAddress::Any, port)) {
        const QString err = m_server->errorString();
        m_server->deleteLater();
        m_server = nullptr;
        emit errorOccurred(tr("Could not start the web proxy on port %1: %2")
                               .arg(port).arg(err));
        return false;
    }
    m_port = m_server->serverPort();
    emit started(m_port);
    emit logLine(tr("Web proxy listening on port %1").arg(m_port));
    return true;
}

void TranscodingProxy::stop()
{
    if (!m_server)
        return;

    // Abort in-flight fetches and drop their client mappings.
    for (auto it = m_replyClient.begin(); it != m_replyClient.end(); ++it) {
        it.value() = nullptr;
        it.key()->abort();
    }
    const auto clients = m_buffers.keys();
    for (QTcpSocket *c : clients)
        c->abort();
    m_buffers.clear();
    m_dispatched.clear();

    m_server->close();
    m_server->deleteLater();
    m_server = nullptr;
    m_port = 0;
    emit stopped();
}

void TranscodingProxy::onNewConnection()
{
    while (m_server && m_server->hasPendingConnections()) {
        QTcpSocket *client = m_server->nextPendingConnection();
        m_buffers.insert(client, QByteArray());
        connect(client, &QTcpSocket::readyRead, this,
                [this, client]() { onClientReadyRead(client); });
        connect(client, &QTcpSocket::disconnected, this,
                [this, client]() { onClientDisconnected(client); });
    }
}

void TranscodingProxy::onClientReadyRead(QTcpSocket *client)
{
    if (m_dispatched.contains(client)) {
        client->readAll();   // discard anything after the first request
        return;
    }
    if (!m_buffers.contains(client))
        return;

    QByteArray &buf = m_buffers[client];
    buf += client->readAll();

    const int headerEnd = buf.indexOf("\r\n\r\n");
    if (headerEnd < 0) {
        if (buf.size() > kMaxHeaderBytes) {
            sendStatus(client, 431, QStringLiteral("Request Header Fields Too Large"),
                       tr("The request header was too large."));
        }
        return;   // wait for more
    }

    const QByteArray head = buf.left(headerEnd);

    // If there's a body (POST), make sure we have all of it before dispatching.
    int contentLength = 0;
    for (const QByteArray &line : head.split('\n')) {
        const QByteArray l = line.trimmed();
        if (l.toLower().startsWith("content-length:")) {
            contentLength = l.mid(l.indexOf(':') + 1).trimmed().toInt();
            break;
        }
    }
    const int bodyStart = headerEnd + 4;
    if (buf.size() - bodyStart < contentLength)
        return;   // wait for the rest of the body

    const QByteArray body = buf.mid(bodyStart, contentLength);
    m_dispatched.insert(client);
    dispatch(client, head, body);
}

void TranscodingProxy::dispatch(QTcpSocket *client, const QByteArray &head,
                                const QByteArray &body)
{
    const QList<QByteArray> lines = head.split('\n');
    if (lines.isEmpty()) {
        sendStatus(client, 400, QStringLiteral("Bad Request"), tr("Empty request."));
        return;
    }

    const QList<QByteArray> requestLine =
        lines.first().trimmed().split(' ');
    if (requestLine.size() < 2) {
        sendStatus(client, 400, QStringLiteral("Bad Request"), tr("Malformed request line."));
        return;
    }
    const QByteArray method = requestLine.at(0).toUpper();
    const QByteArray target = requestLine.at(1);

    // Proxy liveness/capability probe (e.g. "OPTIONS * HTTP/1.0"). Answer OK so the
    // browser is happy the proxy exists.
    if (target == "*") {
        sendStatus(client, 200, QStringLiteral("OK"),
                   tr("PsiConnect web proxy is running."));
        return;
    }

    if (method == "CONNECT") {
        emit logLine(tr("CONNECT %1 refused — clear the browser's HTTPS proxy and "
                        "browse http:// (the proxy still fetches over real HTTPS)")
                         .arg(QString::fromLatin1(target)));
        sendStatus(client, 501, QStringLiteral("Not Implemented"),
                   tr("Don't set an HTTPS proxy — leave only the HTTP proxy set to this "
                      "address and use http:// URLs. PsiConnect upgrades the request to "
                      "real HTTPS on your PC, so the device never needs to do TLS."));
        return;
    }

    // Collect forwardable request headers (skip the request line).
    QList<QByteArray> headerLines;
    QByteArray hostHeader;
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray l = lines.at(i).trimmed();
        if (l.isEmpty()) continue;
        const int colon = l.indexOf(':');
        if (colon <= 0) continue;
        const QByteArray name = l.left(colon).trimmed();
        if (name.toLower() == "host") hostHeader = l.mid(colon + 1).trimmed();
        headerLines << l;
    }

    QUrl url = QUrl::fromEncoded(target, QUrl::StrictMode);
    if (url.scheme().isEmpty() && target.startsWith('/') && !hostHeader.isEmpty()) {
        // Origin-form (non-proxy) request: reconstruct from the Host header.
        url = QUrl::fromEncoded("http://" + hostHeader + target, QUrl::StrictMode);
    }

    const QString scheme = url.scheme().toLower();
    if (scheme != "http" && scheme != "https") {
        emit logLine(tr("Unsupported scheme in %1").arg(QString::fromLatin1(target)));
        sendStatus(client, 501, QStringLiteral("Not Implemented"),
                   tr("Only http:// and https:// are supported (FTP/Gopher come later)."));
        return;
    }
    if (method != "GET" && method != "HEAD" && method != "POST") {
        sendStatus(client, 501, QStringLiteral("Not Implemented"),
                   tr("Only GET, HEAD and POST are supported."));
        return;
    }

    fetch(client, method, url, headerLines, body);
}

void TranscodingProxy::fetch(QTcpSocket *client, const QByteArray &method, const QUrl &url,
                             const QList<QByteArray> &reqHeaderLines, const QByteArray &body)
{
    QNetworkRequest req(url);
    // Follow redirects (incl. http→https upgrades) upstream so the device gets the
    // final content; verify TLS normally — this is where OpenSSL does the modern
    // handshake the device can't.
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setMaximumRedirectsAllowed(10);

    for (const QByteArray &l : reqHeaderLines) {
        const int colon = l.indexOf(':');
        if (colon <= 0) continue;
        const QByteArray name = l.left(colon).trimmed();
        const QByteArray value = l.mid(colon + 1).trimmed();
        if (isForwardableHeader(name))
            req.setRawHeader(name, value);
    }

    QNetworkReply *reply = nullptr;
    if (method == "GET")
        reply = m_nam->get(req);
    else if (method == "HEAD")
        reply = m_nam->head(req);
    else /* POST */
        reply = m_nam->post(req, body);

    m_replyClient.insert(reply, client);
    m_replyUrl.insert(reply, url.toString());
    m_replyMethod.insert(reply, method);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onReplyFinished(reply); });
}

void TranscodingProxy::onReplyFinished(QNetworkReply *reply)
{
    QTcpSocket *client = m_replyClient.take(reply);
    const QString url = m_replyUrl.take(reply);
    const QByteArray method = m_replyMethod.take(reply);
    reply->deleteLater();

    if (!client) {
        emit requestServed(QString::fromLatin1(method), url, -1, 0);
        return;   // client went away mid-fetch
    }

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QString reason = reply->attribute(QNetworkRequest::HttpReasonPhraseAttribute).toString();

    if (status == 0) {
        // Transport-level failure (DNS, TLS, connection) — no HTTP response at all.
        emit logLine(tr("✗ %1 %2 — %3").arg(QString::fromLatin1(method), url, reply->errorString()));
        sendStatus(client, 502, QStringLiteral("Bad Gateway"), reply->errorString());
        emit requestServed(QString::fromLatin1(method), url, -1, 0);
        return;
    }

    QByteArray payload = reply->readAll();   // already decompressed by QNAM
    QByteArray contentType = guessContentType(reply);

    // For text: (1) transcode to an 8-bit charset the vintage browser can render
    // (multi-byte UTF-8 breaks Cyrillic/etc. on it), and (2) rewrite https:// →
    // http:// so links/redirects keep coming back through this (HTTP) proxy, which
    // upgrades them to real HTTPS upstream.
    if (isTextual(contentType)) {
        const QByteArray targetCs = AppSettings::proxyCharset().toLatin1();
        QTextCodec *dst = targetCs.isEmpty() ? nullptr : QTextCodec::codecForName(targetCs);
        if (dst) {
            QByteArray srcName = charsetOf(contentType);
            QTextCodec *src = srcName.isEmpty() ? nullptr : QTextCodec::codecForName(srcName);
            if (!src) src = QTextCodec::codecForName("UTF-8");
            QString text = src->toUnicode(payload);
            text.replace(QLatin1String("https://"), QLatin1String("http://"));
            rewriteMetaCharset(text, QString::fromLatin1(targetCs));
            payload = dst->fromUnicode(text);
            contentType = mediaTypeOf(contentType) + "; charset=" + targetCs;
        } else {
            payload.replace("https://", "http://");   // conversion off: still rewrite links
        }
    }

    QByteArray location = reply->rawHeader("Location");
    if (location.startsWith("https://"))
        location.replace(0, 8, "http://");

    QByteArray resp;
    resp += "HTTP/1.0 " + QByteArray::number(status) + ' ' + reason.toLatin1() + "\r\n";
    resp += "Content-Type: " + contentType + "\r\n";
    if (!location.isEmpty())
        resp += "Location: " + location + "\r\n";
    resp += "Content-Length: " + QByteArray::number(payload.size()) + "\r\n";
    resp += "Connection: close\r\n";
    resp += "\r\n";
    if (method != "HEAD")
        resp += payload;

    client->write(resp);
    closeClient(client);

    emit logLine(tr("✓ %1 %2 → %3 (%4 bytes)")
                     .arg(QString::fromLatin1(method), url)
                     .arg(status).arg(payload.size()));
    emit requestServed(QString::fromLatin1(method), url, status, payload.size());
}

void TranscodingProxy::sendStatus(QTcpSocket *client, int code, const QString &reason,
                                  const QString &message)
{
    const QByteArray html =
        ("<html><head><title>" + reason + "</title></head><body><h1>" + reason
         + "</h1><p>" + message.toHtmlEscaped() + "</p><hr><i>PsiConnect web proxy</i>"
           "</body></html>").toUtf8();
    QByteArray resp;
    resp += "HTTP/1.0 " + QByteArray::number(code) + ' ' + reason.toLatin1() + "\r\n";
    resp += "Content-Type: text/html; charset=utf-8\r\n";
    resp += "Content-Length: " + QByteArray::number(html.size()) + "\r\n";
    resp += "Connection: close\r\n\r\n";
    resp += html;
    client->write(resp);
    closeClient(client);
}

void TranscodingProxy::closeClient(QTcpSocket *client)
{
    client->flush();
    client->disconnectFromHost();   // completes pending writes, then emits disconnected
}

void TranscodingProxy::onClientDisconnected(QTcpSocket *client)
{
    m_buffers.remove(client);
    m_dispatched.remove(client);
    // Detach any still-pending reply so onReplyFinished won't touch a dead socket.
    for (auto it = m_replyClient.begin(); it != m_replyClient.end(); ++it) {
        if (it.value() == client) {
            it.value() = nullptr;
            it.key()->abort();
        }
    }
    client->deleteLater();
}
