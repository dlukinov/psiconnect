#include "MailInterceptor.h"
#include "DnsSniffer.h"

#include <QSslError>
#include <QSslSocket>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <linux/netfilter_ipv4.h>

namespace {

// SMTP replies may span several lines: continuation lines put '-' in the 4th
// column ("250-STARTTLS"), the final one a space ("250 OK").
bool isFinalSmtpLine(const QByteArray &line)
{
    return line.size() >= 4 && line.at(3) == ' ';
}

bool isImplicitPort(quint16 port)
{
    return port == 465 || port == 993 || port == 995;
}

QString humanBytes(qint64 n)
{
    if (n >= 1024 * 1024)
        return QString::number(n / (1024.0 * 1024.0), 'f', 1) + QStringLiteral(" MB");
    if (n >= 1024)
        return QString::number(n / 1024.0, 'f', 1) + QStringLiteral(" KB");
    return QString::number(n) + QStringLiteral(" B");
}

// Number of message lines in a POP3 LIST/UIDL body (the dot terminator excluded).
int countListLines(const QByteArray &body)
{
    int n = 0;
    for (const QByteArray &line : body.split('\n'))
        if (!line.trimmed().isEmpty()) ++n;
    return n;
}

// Sum the octet counts a LIST body reports (each line is "<num> <octets>").
qint64 sumListSizes(const QByteArray &body)
{
    qint64 total = 0;
    for (const QByteArray &line : body.split('\n')) {
        const QList<QByteArray> f = line.trimmed().split(' ');
        if (f.size() >= 2) total += f.at(1).toLongLong();
    }
    return total;
}

// Split a wire line into its content and its EOL, so rewrites preserve framing.
void splitEol(const QByteArray &line, QByteArray *core, QByteArray *eol)
{
    *core = line;
    if (core->endsWith("\r\n"))    { *eol = "\r\n"; core->chop(2); }
    else if (core->endsWith("\n")) { *eol = "\n";  core->chop(1); }
    else                             *eol = QByteArray();
}

// Replace the first numeric token of a "+OK <n> …" line (STAT total / RETR octets).
QByteArray rewriteFirstCount(const QByteArray &okLine, qint64 newVal)
{
    QByteArray core, eol;
    splitEol(okLine, &core, &eol);
    QList<QByteArray> t = core.split(' ');
    for (int i = 1; i < t.size(); ++i) {
        if (t.at(i).isEmpty()) continue;
        bool ok = false;
        t.at(i).toLongLong(&ok);
        if (ok) { t[i] = QByteArray::number(newVal); break; }
        break;   // first non-empty token after +OK wasn't a number — leave alone
    }
    return t.join(' ') + eol;
}

// Cap the octet field of every "<num> <octets>" line in a LIST body.
QByteArray capListBody(const QByteArray &body, int ceiling)
{
    if (ceiling <= 0) return body;
    QByteArray out;
    int pos = 0;
    while (pos <= body.size()) {
        const int nl = body.indexOf('\n', pos);
        const bool last = (nl < 0);
        const int end = last ? body.size() : nl + 1;
        QByteArray core, eol;
        splitEol(body.mid(pos, end - pos), &core, &eol);
        QList<QByteArray> f = core.split(' ');
        if (f.size() >= 2) {
            bool a = false, b = false;
            const qint64 num = f.at(0).toLongLong(&a);
            const qint64 oct = f.at(1).toLongLong(&b);
            if (a && b && oct > ceiling)
                core = QByteArray::number(num) + ' ' + QByteArray::number(qint64(ceiling));
        }
        out += core + eol;
        if (last) break;
        pos = end;
    }
    return out;
}

// The already-encrypted twin of a plaintext mail port, to retry on when the
// server turns out not to offer STARTTLS.
quint16 siblingSecurePort(quint16 port)
{
    switch (port) {
    case 110: return 995;
    case 143: return 993;
    case 25:
    case 587: return 465;
    default:  return 0;
    }
}

} // namespace

// Standard mail ports name a protocol; a nonstandard port stays Unknown and the
// greeting decides (STARTTLS sessions only).
MailInterceptor::Protocol MailInterceptor::protocolForPort(quint16 port)
{
    switch (port) {
    case 110: case 995: return Protocol::Pop3;
    case 143: case 993: return Protocol::Imap;
    case 25:  case 465: case 587: return Protocol::Smtp;
    default:  return Protocol::Unknown;
    }
}

/**
 * Accepts redirected connections, recovering where each was really headed.
 *
 * REDIRECT rewrites the destination before we ever see the socket, so the
 * original address survives only in the conntrack entry — which is exactly what
 * SO_ORIGINAL_DST reads back.
 */
class InterceptServer : public QTcpServer
{
public:
    explicit InterceptServer(MailInterceptor *owner)
        : QTcpServer(owner), m_owner(owner) {}

protected:
    void incomingConnection(qintptr descriptor) override
    {
        sockaddr_in orig{};
        socklen_t len = sizeof(orig);
        QHostAddress dest;
        quint16 port = 0;

        if (::getsockopt(int(descriptor), SOL_IP, SO_ORIGINAL_DST, &orig, &len) == 0
            && len >= socklen_t(sizeof(orig))) {
            dest = QHostAddress(ntohl(orig.sin_addr.s_addr));
            port = ntohs(orig.sin_port);
        }
        m_owner->adopt(descriptor, dest, port);
    }

private:
    MailInterceptor *m_owner;
};

MailInterceptor::MailInterceptor(QObject *parent)
    : QObject(parent)
{
}

MailInterceptor::~MailInterceptor()
{
    stop();
}

bool MailInterceptor::isRunning() const
{
    return m_server != nullptr;
}

void MailInterceptor::resetStats()
{
    m_bytesToDevice = 0;
    m_bytesFromDevice = 0;
    m_bytesSaved = 0;
    m_messages = 0;
    m_sessionCount = 0;
    emit statsChanged();
}

void MailInterceptor::setSlimming(bool on, const MailMessageFilter::Options &opt)
{
    m_slim = on;
    m_filterOpts = opt;
}

bool MailInterceptor::start()
{
    if (m_server) return true;

    m_server = new InterceptServer(this);
    if (!m_server->listen(QHostAddress::Any, 0)) {
        const QString err = m_server->errorString();
        m_server->deleteLater();
        m_server = nullptr;
        emit errorOccurred(tr("Mail: could not bind a local port: %1").arg(err));
        return false;
    }

    m_localPort = m_server->serverPort();
    emit started(m_localPort);
    return true;
}

void MailInterceptor::stop()
{
    if (!m_server) return;

    const auto sessions = m_byClient.values();
    for (Session *s : sessions)
        closeSession(s);

    m_server->close();
    m_server->deleteLater();
    m_server = nullptr;
    m_localPort = 0;
    emit stopped();
}

QString MailInterceptor::target(const Session *s) const
{
    const QString who = s->host.isEmpty() ? s->dest.toString() : s->host;
    return QStringLiteral("%1:%2").arg(who).arg(s->destPort);
}

void MailInterceptor::publish(const Session *s, bool active)
{
    QString proto;
    switch (s->protocol) {
    case Protocol::Pop3:    proto = QStringLiteral("POP3"); break;
    case Protocol::Imap:    proto = QStringLiteral("IMAP"); break;
    case Protocol::Smtp:    proto = QStringLiteral("SMTP"); break;
    case Protocol::Unknown: proto = tr("mail"); break;
    }

    QString security;
    switch (s->security) {
    case Security::Pending:   security = tr("connecting…"); break;
    case Security::Implicit:  security = tr("TLS"); break;
    case Security::StartTls:  security = tr("STARTTLS"); break;
    case Security::Plaintext: security = tr("none"); break;
    }

    emit sessionChanged(s->id, target(s), proto, security, s->bytes, active);
}

void MailInterceptor::adopt(qintptr descriptor, const QHostAddress &dest, quint16 destPort)
{
    auto *client = new QTcpSocket(this);
    if (!client->setSocketDescriptor(descriptor, QAbstractSocket::ConnectedState)) {
        client->deleteLater();
        return;
    }

    if (dest.isNull() || destPort == 0) {
        // Nothing was redirected here — most likely the nat rule is missing, so
        // we have no idea which server the device wanted.
        emit errorOccurred(tr("Mail: a connection arrived with no original "
                              "destination; is Internet sharing running?"));
        client->abort();
        client->deleteLater();
        return;
    }

    auto *s = new Session;
    s->id       = m_nextId++;
    s->client   = client;
    s->dest     = dest;
    s->destPort = destPort;
    s->protocol = protocolForPort(destPort);
    s->host     = m_dns ? m_dns->hostFor(dest) : QString();
    m_byClient.insert(client, s);
    ++m_sessionCount;

    connect(client, &QTcpSocket::readyRead, this, [this, s]() { onClientReadyRead(s); });
    connect(client, &QTcpSocket::disconnected, this, [this, s]() { closeSession(s); });

    emit logLine(tr("Mail: device is connecting to %1").arg(target(s)));
    if (s->host.isEmpty()) {
        emit logLine(tr("Mail: no name was looked up for %1, so its certificate "
                        "name cannot be checked.").arg(s->dest.toString()));
    }

    connectUpstream(s, destPort,
                    isImplicitPort(destPort) ? Security::Implicit : Security::StartTls);
    emit statsChanged();
}

void MailInterceptor::connectUpstream(Session *s, quint16 upPort, Security mode)
{
    if (s->up) {
        m_byUpstream.remove(s->up);
        s->up->disconnect(this);
        s->up->abort();
        s->up->deleteLater();
        s->up = nullptr;
    }

    auto *up = new QSslSocket(this);
    s->up        = up;
    s->upPort    = upPort;
    s->security  = mode;
    s->handshake = (mode == Security::StartTls) ? Handshake::AwaitGreeting
                                                : Handshake::None;
    s->greeting.clear();
    s->lineBuf.clear();
    m_byUpstream.insert(up, s);

    connect(up, &QSslSocket::readyRead, this, [this, s]() { onUpstreamReadyRead(s); });
    connect(up, &QSslSocket::encrypted, this, [this, s]() { onUpstreamEncrypted(s); });
    connect(up, &QSslSocket::disconnected, this, [this, s]() { closeSession(s); });

    connect(up, QOverload<const QList<QSslError> &>::of(&QSslSocket::sslErrors), this,
            [this, s, up](const QList<QSslError> &errs) {
        QList<QSslError> nameOnly;
        QStringList fatal;
        for (const QSslError &e : errs) {
            // Reached by address because the device never looked the name up:
            // no mail certificate names an address, so verify the chain and let
            // the name mismatch go rather than failing every such session.
            if (s->host.isEmpty() && e.error() == QSslError::HostNameMismatch)
                nameOnly << e;
            else
                fatal << e.errorString();
        }
        if (fatal.isEmpty() && !nameOnly.isEmpty()) {
            up->ignoreSslErrors(nameOnly);
            return;
        }
        // Otherwise fail loudly: a bad certificate must not silently downgrade
        // someone's mail session.
        emit errorOccurred(tr("Mail: TLS error talking to %1: %2")
                               .arg(target(s), fatal.join(QStringLiteral("; "))));
        closeSession(s);
    });

    connect(up, &QAbstractSocket::errorOccurred, this,
            [this, s, up](QAbstractSocket::SocketError) {
        if (s->up != up) return;                   // stale socket from a downgrade
        if (s->security == Security::Plaintext || up->isEncrypted()) {
            emit errorOccurred(tr("Mail: %1: %2").arg(target(s), up->errorString()));
            closeSession(s);
            return;
        }
        downgrade(s, up->errorString());
    });

    const QString hostOrIp = s->host.isEmpty() ? s->dest.toString() : s->host;
    if (mode == Security::Implicit)
        up->connectToHostEncrypted(hostOrIp, upPort);
    else
        up->connectToHost(hostOrIp, upPort);

    if (mode == Security::Plaintext) {
        connect(up, &QAbstractSocket::connected, this, [this, s, up]() {
            if (s->up != up || s->pending.isEmpty()) return;
            up->write(s->pending);
            s->pending.clear();
        });
    }
    publish(s);
}

void MailInterceptor::downgrade(Session *s, const QString &reason)
{
    const quint16 sibling = siblingSecurePort(s->destPort);
    if (!s->downgraded && sibling && sibling != s->upPort) {
        s->downgraded = true;
        emit logLine(tr("Mail: %1 did not offer STARTTLS (%2) — retrying with TLS "
                        "on port %3.").arg(target(s), reason).arg(sibling));
        connectUpstream(s, sibling, Security::Implicit);
        return;
    }

    if (isImplicitPort(s->destPort)) {
        // The device asked for an encrypted port; relaying it in the clear would
        // not work anyway, so there is nothing sensible left to try.
        emit errorOccurred(tr("Mail: could not establish TLS with %1: %2")
                               .arg(target(s), reason));
        closeSession(s);
        return;
    }

    emit logLine(tr("Mail: %1 offers no TLS (%2) — relaying in the clear.")
                     .arg(target(s), reason));
    connectUpstream(s, s->destPort, Security::Plaintext);
}

void MailInterceptor::onClientReadyRead(Session *s)
{
    const QByteArray data = s->client->readAll();
    if (data.isEmpty()) return;

    m_bytesFromDevice += data.size();
    s->bytes += data.size();

    // When slimming, watch the device's POP3 commands so the downstream parser
    // knows how to frame each reply and which one is a RETR to slim.
    if (m_slim && s->protocol == Protocol::Pop3)
        trackPopCommands(s, data);

    // Until the upstream leg is usable, hold the device's bytes back so nothing
    // of the session can leak in the clear mid-negotiation.
    const bool ready = s->up
        && (s->security == Security::Plaintext ? s->up->state() == QAbstractSocket::ConnectedState
                                               : s->up->isEncrypted())
        && s->handshake == Handshake::None;

    if (ready)
        s->up->write(data);
    else
        s->pending += data;

    publish(s);
    emit statsChanged();
}

void MailInterceptor::toDevice(Session *s, const QByteArray &bytes)
{
    if (bytes.isEmpty()) return;
    s->client->write(bytes);
    m_bytesToDevice += bytes.size();
    s->bytes += bytes.size();
    publish(s);
    emit statsChanged();
}

void MailInterceptor::trackPopCommands(Session *s, const QByteArray &data)
{
    s->cmdBuf += data;
    int pos = 0;
    forever {
        const int nl = s->cmdBuf.indexOf('\n', pos);
        if (nl < 0) break;
        const QByteArray line = s->cmdBuf.mid(pos, nl + 1 - pos);
        pos = nl + 1;

        const QByteArray t = line.trimmed();
        if (t.isEmpty()) continue;
        const int sp = t.indexOf(' ');
        const QByteArray verb = (sp < 0 ? t : t.left(sp)).toUpper();
        const QByteArray arg  = sp < 0 ? QByteArray() : t.mid(sp + 1).trimmed();
        const bool hasArg = !arg.isEmpty();

        PopReply kind = PopReply::Single;
        if (verb == "RETR")      kind = PopReply::Retr;
        else if (verb == "TOP")  kind = PopReply::Multi;   // truncated body — don't slim
        else if (verb == "CAPA") kind = PopReply::Multi;
        else if (verb == "LIST" || verb == "UIDL")
            kind = hasArg ? PopReply::Single : PopReply::Multi;
        s->cmdQueue.append({ kind, verb });

        // PASS carries the password, so never log its argument.
        emit logLine(tr("Mail ← device: %1")
                         .arg(QString::fromLatin1(verb == "PASS" ? verb : t)));
    }
    s->cmdBuf.remove(0, pos);   // keep only the trailing partial line
}

void MailInterceptor::pumpPop3Downstream(Session *s, const QByteArray &data)
{
    // Cap per-message sizes reported to the device only while slimming — that's
    // when the delivered message really is smaller than the server's size.
    const int ceiling = (m_slim && m_sizeCeiling > 0) ? m_sizeCeiling : 0;

    s->downBuf += data;
    // Scan with an index and compact once at the end: front-removal per line would
    // be O(n²) on a large message.
    int pos = 0;
    forever {
        if (s->inMultiline) {
            const int nl = s->downBuf.indexOf('\n', pos);
            if (nl < 0) break;
            const QByteArray line = s->downBuf.mid(pos, nl + 1 - pos);
            pos = nl + 1;

            if (line.trimmed() != ".") {          // still inside the body
                s->multiBody += line;
                continue;
            }

            // Terminator reached — emit the (possibly slimmed) reply.
            QByteArray out;
            if (s->filterThis) {
                const int original = s->multiBody.size();
                qint64 saved = 0;
                const QByteArray raw = MailMessageFilter::dotUnstuff(s->multiBody);
                const QByteArray slim = MailMessageFilter::slim(raw, m_filterOpts, &saved);
                const QByteArray stuffed = MailMessageFilter::dotStuff(slim);
                // Report the real slimmed size in the RETR "+OK <octets>" line so the
                // device's per-message expectation matches what it actually receives.
                out = rewriteFirstCount(s->statusLine, slim.size()) + stuffed + ".\r\n";
                s->messages++;
                m_messages++;
                if (saved > 0) m_bytesSaved += saved;
                emit logLine(tr("Mail → device: message %1 — %2 delivered (was %3, saved %4)")
                                 .arg(QString::number(s->messages),
                                      humanBytes(stuffed.size()),
                                      humanBytes(original),
                                      humanBytes(saved)));
            } else {
                QByteArray body = s->multiBody;
                if (ceiling > 0 && s->currentVerb == "LIST")
                    body = capListBody(body, ceiling);   // cap each listed message
                out = s->statusLine + body + ".\r\n";
                // LIST/UIDL without an argument enumerate the whole mailbox — this is
                // the total the device weighs against its free memory, so surface it.
                if (s->currentVerb == "LIST" || s->currentVerb == "UIDL")
                    emit logLine(tr("Mail → device: %1 lists %2 message(s), %3 total%4")
                                     .arg(QString::fromLatin1(s->currentVerb),
                                          QString::number(countListLines(body)),
                                          humanBytes(sumListSizes(body)),
                                          s->currentVerb == "UIDL" ? tr(" (sizes n/a)")
                                                                   : QString()));
            }
            s->inMultiline = false;
            s->filterThis = false;
            s->currentVerb.clear();
            s->statusLine.clear();
            s->multiBody.clear();
            toDevice(s, out);
            continue;
        }

        const int nl = s->downBuf.indexOf('\n', pos);
        if (nl < 0) break;
        const QByteArray line = s->downBuf.mid(pos, nl + 1 - pos);
        pos = nl + 1;

        // Match this reply to the command that produced it. A multiline reply only
        // follows a "+OK"; an "-ERR" (or a single-line command) is one line.
        const PopCmd cmd = s->cmdQueue.isEmpty() ? PopCmd{ PopReply::Single, QByteArray() }
                                                 : s->cmdQueue.takeFirst();
        if (line.startsWith("+OK") && (cmd.kind == PopReply::Multi || cmd.kind == PopReply::Retr)) {
            s->inMultiline = true;
            s->filterThis = (cmd.kind == PopReply::Retr);
            s->currentVerb = cmd.verb;
            s->statusLine = line;
            s->multiBody.clear();
            continue;
        }

        QByteArray outLine = line;

        // STAT answers "+OK <count> <total-octets>" — the mailbox size the device
        // pre-checks against its RAM, which is where "not enough memory" is usually
        // decided. Cap the reported total at count×ceiling so a mailbox of slimmed
        // messages fits (we don't have per-message sizes here, so this is a bound).
        if (cmd.verb == "STAT" && line.startsWith("+OK")) {
            QByteArray core, eol;
            splitEol(line, &core, &eol);
            const QList<QByteArray> f = core.mid(3).trimmed().split(' ');
            if (f.size() >= 2) {
                const qint64 count = f.at(0).toLongLong();
                const qint64 total = f.at(1).toLongLong();
                qint64 reported = total;
                if (ceiling > 0)
                    reported = qMin(total, count * qint64(ceiling));
                if (reported != total)
                    outLine = "+OK " + QByteArray::number(count) + ' '
                              + QByteArray::number(reported) + eol;
                emit logLine(tr("Mail → device: STAT says %1 message(s), %2 total"
                                " (real %3; the device weighs this against free RAM)")
                                 .arg(QString::number(count),
                                      humanBytes(reported), humanBytes(total)));
            }
        } else if (cmd.verb == "LIST" && ceiling > 0 && line.startsWith("+OK")) {
            // Single-message form: "+OK <n> <octets>".
            QByteArray core, eol;
            splitEol(line, &core, &eol);
            QList<QByteArray> t = core.split(' ');
            if (t.size() >= 3) {
                bool ok = false;
                const qint64 oct = t.at(2).toLongLong(&ok);
                if (ok && oct > ceiling) {
                    t[2] = QByteArray::number(qint64(ceiling));
                    outLine = t.join(' ') + eol;
                }
            }
        }
        toDevice(s, outLine);
    }
    s->downBuf.remove(0, pos);
}

void MailInterceptor::onUpstreamEncrypted(Session *s)
{
    s->handshake = Handshake::None;

    // After a STARTTLS upgrade the device is still waiting for a banner, and
    // neither POP3, IMAP nor SMTP re-issues one — so replay what we consumed.
    if (!s->greeting.isEmpty()) {
        s->client->write(s->greeting);
        m_bytesToDevice += s->greeting.size();
        s->bytes += s->greeting.size();
        s->greeting.clear();
    }
    if (!s->pending.isEmpty()) {
        s->up->write(s->pending);
        s->pending.clear();
    }

    emit logLine(tr("Mail: secure channel to %1 established").arg(target(s)));
    publish(s);
    emit statsChanged();
}

void MailInterceptor::onUpstreamReadyRead(Session *s)
{
    QSslSocket *up = s->up;
    if (!up) return;

    // Plaintext STARTTLS negotiation: consume line by line, don't forward.
    if (s->handshake != Handshake::None) {
        s->lineBuf += up->readAll();
        forever {
            const int nl = s->lineBuf.indexOf('\n');
            if (nl < 0) break;
            const QByteArray line = s->lineBuf.left(nl + 1);
            s->lineBuf.remove(0, nl + 1);
            if (!advanceStartTls(s, line)) return;   // session closed
            if (s->up != up) return;                 // re-dialled on a new socket
            if (s->handshake == Handshake::None) break;
        }
        return;
    }

    const QByteArray data = up->readAll();
    if (data.isEmpty()) return;

    // POP3 with slimming on: frame the replies and shrink RETR bodies. Everything
    // else (other protocols, or slimming off) is a straight byte relay.
    if (m_slim && s->protocol == Protocol::Pop3)
        pumpPop3Downstream(s, data);
    else
        toDevice(s, data);
}

bool MailInterceptor::advanceStartTls(Session *s, const QByteArray &line)
{
    const QByteArray trimmed = line.trimmed();

    switch (s->handshake) {
    case Handshake::AwaitGreeting:
        s->greeting += line;    // replayed to the device once encrypted

        // The port list is user-editable, so a session may arrive on a port that
        // names no protocol. The greeting does: each of the three is distinctive.
        if (s->protocol == Protocol::Unknown) {
            if (trimmed.startsWith("+OK"))              s->protocol = Protocol::Pop3;
            else if (trimmed.startsWith("* OK")
                  || trimmed.startsWith("* PREAUTH"))    s->protocol = Protocol::Imap;
            else if (trimmed.startsWith("220"))          s->protocol = Protocol::Smtp;
            else {
                downgrade(s, tr("unrecognised greeting"));
                return true;
            }
            publish(s);
        }

        switch (s->protocol) {
        case Protocol::Pop3:
            if (!trimmed.startsWith("+OK")) {
                downgrade(s, QString::fromLatin1(trimmed));
                return true;
            }
            s->up->write("STLS\r\n");
            s->handshake = Handshake::AwaitStartTls;
            return true;

        case Protocol::Imap:
            if (!trimmed.startsWith("* OK") && !trimmed.startsWith("* PREAUTH")) {
                downgrade(s, QString::fromLatin1(trimmed));
                return true;
            }
            s->up->write("a001 STARTTLS\r\n");
            s->handshake = Handshake::AwaitStartTls;
            return true;

        default:
            if (!trimmed.startsWith("220")) {
                downgrade(s, QString::fromLatin1(trimmed));
                return true;
            }
            if (!isFinalSmtpLine(trimmed)) return true;   // multi-line banner
            // A server generally wants EHLO before it will accept STARTTLS.
            s->up->write("EHLO psiconnect\r\n");
            s->handshake = Handshake::AwaitEhlo;
            return true;
        }

    case Handshake::AwaitEhlo:
        if (!trimmed.startsWith("250")) {
            downgrade(s, QString::fromLatin1(trimmed));
            return true;
        }
        if (!isFinalSmtpLine(trimmed)) return true;       // more capabilities
        s->up->write("STARTTLS\r\n");
        s->handshake = Handshake::AwaitStartTls;
        return true;

    case Handshake::AwaitStartTls: {
        bool ok = false;
        switch (s->protocol) {
        case Protocol::Pop3: ok = trimmed.startsWith("+OK");     break;
        case Protocol::Imap: ok = trimmed.startsWith("a001 OK"); break;
        default:             ok = trimmed.startsWith("220");     break;
        }
        if (!ok) {
            downgrade(s, QString::fromLatin1(trimmed));
            return true;
        }
        s->handshake = Handshake::None;   // onUpstreamEncrypted() finishes up
        s->lineBuf.clear();               // anything past the go-ahead is TLS
        s->up->startClientEncryption();
        return true;
    }

    case Handshake::None:
        return true;
    }
    return true;
}

void MailInterceptor::closeSession(Session *s)
{
    if (!s || !m_byClient.contains(s->client)) return;   // already torn down

    m_byClient.remove(s->client);
    if (s->up) {
        m_byUpstream.remove(s->up);
        s->up->disconnect(this);
        s->up->abort();
        s->up->deleteLater();
    }
    s->client->disconnect(this);
    s->client->abort();
    s->client->deleteLater();

    if (s->protocol == Protocol::Pop3 && m_slim)
        emit logLine(tr("Mail: session with %1 closed — delivered %2 message(s)")
                         .arg(target(s), QString::number(s->messages)));

    publish(s, false);
    delete s;
}
