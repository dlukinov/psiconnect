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

// Drop LIST/UIDL lines for messages at or below `offset` and renumber the rest by
// subtracting it, so the device sees a contiguous mailbox 1..(N−offset). The rest
// of each line (the size for LIST, the UID for UIDL) is preserved verbatim.
QByteArray filterRenumberList(const QByteArray &body, int offset)
{
    if (offset <= 0) return body;
    QByteArray out;
    int pos = 0;
    while (pos <= body.size()) {
        const int nl = body.indexOf('\n', pos);
        const bool last = (nl < 0);
        const int end = last ? body.size() : nl + 1;
        QByteArray core, eol;
        splitEol(body.mid(pos, end - pos), &core, &eol);
        if (!core.isEmpty()) {
            const int sp = core.indexOf(' ');
            const QByteArray numTok = sp < 0 ? core : core.left(sp);
            const QByteArray rest   = sp < 0 ? QByteArray() : core.mid(sp);
            bool ok = false;
            const int num = numTok.toInt(&ok);
            if (ok) {
                if (num > offset)
                    out += QByteArray::number(num - offset) + rest + eol;
                // else: drop this (hidden) message.
            } else {
                out += core + eol;   // not a numbered line — leave it
            }
        } else if (!eol.isEmpty()) {
            out += eol;
        }
        if (last) break;
        pos = end;
    }
    return out;
}

// The Date: header of a message, parsed from a TOP header block. Invalid if absent
// or unparseable (the caller treats that as "recent" — safer to show than hide).
QDateTime parseMailDate(const QByteArray &headers)
{
    for (const QByteArray &raw : headers.split('\n')) {
        QByteArray line = raw;
        if (line.endsWith('\r')) line.chop(1);
        if (line.left(5).toLower() != "date:") continue;
        QString v = QString::fromLatin1(line.mid(5).trimmed());
        // Some senders append " (UTC)" or a zone name in parentheses — drop it.
        const int paren = v.indexOf('(');
        if (paren > 0) v = v.left(paren).trimmed();
        QDateTime dt = QDateTime::fromString(v, Qt::RFC2822Date);
        return dt;   // invalid if the format wasn't recognised
    }
    return QDateTime();
}

// The octet count a RETR "+OK <n> octets" status line reports (the real message
// size), or 0 with *ok=false when it isn't there.
qint64 statusOctets(const QByteArray &statusLine, bool *ok)
{
    QByteArray core, eol;
    splitEol(statusLine, &core, &eol);
    const QList<QByteArray> t = core.split(' ');
    if (t.size() >= 2) return t.at(1).toLongLong(ok);
    if (ok) *ok = false;
    return 0;
}

// Pad (or trim) a message to exactly `target` un-dot-stuffed bytes, ending on a
// CRLF so the POP3 terminator stays on its own line. The Psion reads the number of
// bytes it was told in LIST/RETR before looking for the end marker, so a slimmed
// message that is smaller than announced would otherwise leave it waiting forever.
QByteArray padMessageTo(QByteArray msg, int target)
{
    if (!msg.endsWith("\r\n")) msg += "\r\n";
    if (msg.size() == target) return msg;
    if (msg.size() < target) {
        const int pad = target - msg.size();
        if (pad >= 2) msg += QByteArray(pad - 2, ' ') + "\r\n";  // a line of spaces
        else          msg += QByteArray(pad, ' ');
        return msg;
    }
    // Larger than the cap (rare — a long text message): trim, keeping a clean line end.
    msg = msg.left(target);
    if (msg.size() >= 2) { msg[msg.size() - 2] = '\r'; msg[msg.size() - 1] = '\n'; }
    return msg;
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

bool MailInterceptor::mediatePop3(const Session *s) const
{
    return (m_slim || m_recode || m_limitCount > 0 || m_limitDays > 0)
           && s->protocol == Protocol::Pop3;
}

bool MailInterceptor::mediateSmtp(const Session *s) const
{
    return m_recode && s->protocol == Protocol::Smtp;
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
    if (s->protocol == Protocol::Pop3 && (m_limitCount > 0 || m_limitDays > 0))
        s->winPhase = WinPhase::NeedProbe;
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
            if (s->up != up) return;
            flushToUpstream(s);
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

    // Until the upstream leg is usable, hold the device's bytes back so nothing
    // of the session can leak in the clear mid-negotiation.
    const bool ready = s->up
        && (s->security == Security::Plaintext ? s->up->state() == QAbstractSocket::ConnectedState
                                               : s->up->isEncrypted())
        && s->handshake == Handshake::None;

    if (!ready) {
        s->pending += data;   // flushed by flushToUpstream() once ready
    } else if (mediatePop3(s)) {
        // Parse and forward the device's POP3 commands (framing, number windowing).
        feedDeviceCommands(s, data);
    } else if (mediateSmtp(s)) {
        // Parse SMTP; recode the DATA payload from the device code page to UTF-8.
        feedSmtpCommands(s, data);
    } else {
        s->up->write(data);   // other protocols / no mediation: straight relay
    }

    publish(s);
    emit statsChanged();
}

void MailInterceptor::flushToUpstream(Session *s)
{
    if (s->pending.isEmpty()) return;
    const QByteArray held = s->pending;
    s->pending.clear();
    if (mediatePop3(s))
        feedDeviceCommands(s, held);
    else if (mediateSmtp(s))
        feedSmtpCommands(s, held);
    else
        s->up->write(held);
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

void MailInterceptor::feedDeviceCommands(Session *s, const QByteArray &data)
{
    s->cmdBuf += data;
    int pos = 0;
    forever {
        const int nl = s->cmdBuf.indexOf('\n', pos);
        if (nl < 0) break;
        const QByteArray line = s->cmdBuf.mid(pos, nl + 1 - pos);

        const QByteArray t = line.trimmed();
        if (t.isEmpty()) { pos = nl + 1; continue; }
        const int sp = t.indexOf(' ');
        const QByteArray verb = (sp < 0 ? t : t.left(sp)).toUpper();
        const QByteArray arg  = sp < 0 ? QByteArray() : t.mid(sp + 1).trimmed();
        const bool hasArg = !arg.isEmpty();

        // The window must be placed before the first command that names a message
        // number or enumerates. Hold that command (and anything after it), probe the
        // mailbox, then re-feed. POP3 is lockstep, so nothing else is in flight.
        const bool numbered = (verb == "RETR" || verb == "TOP" || verb == "DELE"
                               || verb == "LIST" || verb == "UIDL" || verb == "STAT");
        if (s->winPhase == WinPhase::NeedProbe && numbered) {
            s->heldCmds = s->cmdBuf.mid(pos);   // this command and any trailing bytes
            s->cmdBuf.clear();
            startProbe(s);
            return;
        }
        pos = nl + 1;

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

        // Translate a message number to the server's numbering for the windowed view.
        QByteArray outLine = line;
        if (s->offset > 0 && hasArg
            && (verb == "RETR" || verb == "TOP" || verb == "DELE"
                || verb == "LIST" || verb == "UIDL")) {
            const int argSp = arg.indexOf(' ');
            const QByteArray numTok = argSp < 0 ? arg : arg.left(argSp);
            bool ok = false;
            const int n = numTok.toInt(&ok);
            if (ok) {
                const QByteArray rest = argSp < 0 ? QByteArray() : arg.mid(argSp);
                QByteArray eol;
                if (line.endsWith("\r\n"))    eol = "\r\n";
                else if (line.endsWith("\n")) eol = "\n";
                outLine = verb + ' ' + QByteArray::number(n + s->offset) + rest + eol;
            }
        }
        s->up->write(outLine);
    }
    s->cmdBuf.remove(0, pos);   // keep only the trailing partial line
}

void MailInterceptor::feedSmtpCommands(Session *s, const QByteArray &data)
{
    // Collecting the DATA payload: buffer until the dot terminator, then recode the
    // whole message from the device code page to UTF-8 and forward it.
    if (s->smtpInData) {
        s->smtpBody += data;
        int term = s->smtpBody.indexOf("\r\n.\r\n");
        int msgLen, after;
        if (s->smtpBody.startsWith(".\r\n")) { msgLen = 0; after = 3; }  // empty message
        else if (term >= 0)                 { msgLen = term + 2; after = term + 5; }
        else return;                                                    // need more bytes

        const QByteArray message = s->smtpBody.left(msgLen);
        const QByteArray rest    = s->smtpBody.mid(after);
        s->smtpBody.clear();
        s->smtpInData = false;

        const QByteArray raw     = MailMessageFilter::dotUnstuff(message);
        const QByteArray recoded = MailMessageFilter::recodeOutgoing(raw, m_deviceCharset);
        s->up->write(MailMessageFilter::dotStuff(recoded) + ".\r\n");
        emit logLine(tr("Mail → server: recoded an outgoing message (%1 → UTF-8)")
                         .arg(QString::fromLatin1(m_deviceCharset)));

        if (!rest.isEmpty()) feedSmtpCommands(s, rest);   // pipelined next command
        return;
    }

    s->cmdBuf += data;
    int pos = 0;
    forever {
        const int nl = s->cmdBuf.indexOf('\n', pos);
        if (nl < 0) break;
        const QByteArray line = s->cmdBuf.mid(pos, nl + 1 - pos);
        pos = nl + 1;

        const QByteArray verb = line.trimmed().left(4).toUpper();
        s->up->write(line);   // forward the command verbatim

        if (verb == "DATA") {
            // The device waits for the server's 354 before sending the body, so the
            // rest of the buffer (usually empty) belongs to the body.
            s->smtpInData = true;
            const QByteArray rest = s->cmdBuf.mid(pos);
            s->cmdBuf.clear();
            if (!rest.isEmpty()) { pos = 0; feedSmtpCommands(s, rest); }
            return;
        }
    }
    s->cmdBuf.remove(0, pos);
}

void MailInterceptor::startProbe(Session *s)
{
    if (m_limitDays > 0)
        s->cutoff = QDateTime::currentDateTime().addDays(-m_limitDays);
    s->winPhase = WinPhase::ProbingStat;
    s->downBuf.clear();
    emit logLine(tr("Mail: placing the download window for %1…").arg(target(s)));
    s->up->write("STAT\r\n");
}

void MailInterceptor::pumpProbe(Session *s, const QByteArray &data)
{
    s->downBuf += data;
    int pos = 0;
    forever {
        if (s->winPhase != WinPhase::ProbingStat && s->winPhase != WinPhase::ProbingTop)
            break;

        if (s->winPhase == WinPhase::ProbingTop && s->inProbeMulti) {
            const int nl = s->downBuf.indexOf('\n', pos);
            if (nl < 0) break;
            const QByteArray line = s->downBuf.mid(pos, nl + 1 - pos);
            pos = nl + 1;
            if (line.trimmed() != ".") { s->probeBody += line; continue; }

            // End of this TOP reply — is this message within the age window? Binary
            // search for the leftmost message that is, so a large mailbox costs
            // ~log2(N) probes instead of one per recent message.
            const QDateTime date = parseMailDate(s->probeBody);
            const bool recent = !date.isValid() || !s->cutoff.isValid()
                                || date >= s->cutoff;
            s->inProbeMulti = false;
            s->probeBody.clear();
            if (recent) { s->probeCand = s->probeK; s->probeHi = s->probeK - 1; }
            else        { s->probeLo = s->probeK + 1; }

            if (s->probeLo > s->probeHi) {
                // probeCand is the leftmost in-window message (serverCount+1 if none).
                finalizeWindow(s, qMax(s->offsetCount, s->probeCand - 1));
            } else {
                s->probeK = (s->probeLo + s->probeHi) / 2;
                s->up->write("TOP " + QByteArray::number(s->probeK) + " 0\r\n");
            }
            continue;
        }

        const int nl = s->downBuf.indexOf('\n', pos);
        if (nl < 0) break;
        const QByteArray line = s->downBuf.mid(pos, nl + 1 - pos);
        pos = nl + 1;

        if (s->winPhase == WinPhase::ProbingStat) {
            const QByteArray t = line.trimmed();
            if (t.startsWith("+OK")) {
                const QList<QByteArray> f = t.mid(3).trimmed().split(' ');
                s->serverCount = f.size() >= 1 ? f.at(0).toInt() : 0;
                s->offsetCount = m_limitCount > 0
                                     ? qMax(0, s->serverCount - m_limitCount) : 0;
                if (m_limitDays > 0 && s->serverCount > s->offsetCount) {
                    // Binary-search the age boundary in (offsetCount, serverCount], so
                    // the count limit also bounds how deep we look.
                    s->probeLo = s->offsetCount + 1;
                    s->probeHi = s->serverCount;
                    s->probeCand = s->serverCount + 1;   // sentinel: none within window
                    s->probeK = (s->probeLo + s->probeHi) / 2;
                    s->winPhase = WinPhase::ProbingTop;
                    s->inProbeMulti = false;
                    s->probeBody.clear();
                    s->up->write("TOP " + QByteArray::number(s->probeK) + " 0\r\n");
                } else {
                    finalizeWindow(s, s->offsetCount);
                }
            } else {
                emit logLine(tr("Mail: STAT failed while placing the window — "
                                "showing the whole mailbox."));
                finalizeWindow(s, 0);
            }
            continue;
        }

        // ProbingTop, first line of a reply.
        if (line.trimmed().startsWith("+OK")) {
            s->inProbeMulti = true;
            s->probeBody.clear();
        } else {
            // TOP not supported — can't date-filter; fall back to the count limit.
            emit logLine(tr("Mail: the server does not support TOP; applying the "
                            "message-count limit only."));
            finalizeWindow(s, s->offsetCount);
        }
    }
    s->downBuf.remove(0, pos);
}

void MailInterceptor::finalizeWindow(Session *s, int offset)
{
    s->offset = qMax(0, offset);
    s->winPhase = WinPhase::Ready;
    s->downBuf.clear();

    const int shown = qMax(0, s->serverCount - s->offset);
    QStringList how;
    if (m_limitCount > 0) how << tr("newest %1").arg(m_limitCount);
    if (m_limitDays > 0)  how << tr("last %1 days").arg(m_limitDays);
    emit logLine(tr("Mail: download window — showing the newest %1 of %2 message(s) (%3)")
                     .arg(QString::number(shown), QString::number(s->serverCount),
                          how.join(QStringLiteral(", "))));

    // Release the device command that triggered the probe.
    const QByteArray held = s->heldCmds;
    s->heldCmds.clear();
    if (!held.isEmpty())
        feedDeviceCommands(s, held);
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

            // Terminator reached — emit the (possibly transformed) reply.
            QByteArray out;
            const bool isTop  = (s->currentVerb == "TOP");
            const bool isRetr = (s->currentVerb == "RETR");
            if (s->filterThis && isTop) {
                // Header preview: the device's list can't render non-ASCII there in
                // any form (raw bytes → "?", encoded-words → mangled), so romanise
                // Subject/From to Latin to keep the list legible; the opened message
                // still shows real Cyrillic. Don't slim a truncated body, don't resize.
                MailMessageFilter::Options fo;
                fo.transliterateHeaders = true;
                fo.stripHtml = false;
                fo.stripAttachmentsOverKb = 0;
                fo.targetCharset = m_deviceCharset;
                const QByteArray raw = MailMessageFilter::dotUnstuff(s->multiBody);
                const QByteArray rec = MailMessageFilter::slim(raw, fo, nullptr);
                out = s->statusLine + MailMessageFilter::dotStuff(rec) + ".\r\n";

                // Diagnostic: show the decoded preview headers, so what PsiConnect
                // sends can be compared against what the device's list displays.
                const int he = raw.indexOf("\r\n\r\n");
                const QByteArray hdrs = he < 0 ? raw : raw.left(he);
                QString from, subject;
                for (const QByteArray &ln : hdrs.split('\n')) {
                    const QByteArray l = ln.trimmed();
                    if (l.left(5).toLower() == "from:")
                        from = MailMessageFilter::decodeHeaderText(l.mid(5).trimmed());
                    else if (l.left(8).toLower() == "subject:")
                        subject = MailMessageFilter::decodeHeaderText(l.mid(8).trimmed());
                }
                emit logLine(tr("Mail → device: preview — From: %1 · Subject: %2")
                                 .arg(from, subject));
            } else if (s->filterThis && isRetr) {
                const int original = s->multiBody.size();
                MailMessageFilter::Options fo = m_filterOpts;
                fo.targetCharset = m_recode ? m_deviceCharset : QByteArray();
                if (!m_slim) { fo.stripHtml = false; fo.stripAttachmentsOverKb = 0; }
                const QByteArray raw = MailMessageFilter::dotUnstuff(s->multiBody);
                QByteArray slim = MailMessageFilter::slim(raw, fo, nullptr);

                // The device reads the exact byte count it was told in LIST before
                // looking for the end marker. That announced size is min(real, cap),
                // so pad the (smaller, slimmed) message to it — otherwise the client
                // stalls waiting for bytes that never arrive.
                bool ok = false;
                const qint64 real = statusOctets(s->statusLine, &ok);
                const qint64 target = (ceiling > 0 && ok) ? qMin(real, qint64(ceiling))
                                                          : (ok ? real : slim.size());
                slim = padMessageTo(slim, int(target));

                out = rewriteFirstCount(s->statusLine, slim.size())
                      + MailMessageFilter::dotStuff(slim) + ".\r\n";
                s->messages++;
                m_messages++;
                if (original > slim.size()) m_bytesSaved += original - slim.size();
                emit logLine(tr("Mail → device: message %1 — %2 delivered (was %3)")
                                 .arg(QString::number(s->messages),
                                      humanBytes(slim.size()), humanBytes(original)));
            } else {
                QByteArray body = s->multiBody;
                // Hide messages outside the window and renumber the rest to 1…
                if (s->offset > 0 && (s->currentVerb == "LIST" || s->currentVerb == "UIDL"))
                    body = filterRenumberList(body, s->offset);
                if (ceiling > 0 && s->currentVerb == "LIST")
                    body = capListBody(body, ceiling);   // cap each listed message
                out = s->statusLine + body + ".\r\n";
                // LIST/UIDL without an argument enumerate the whole mailbox.
                if (s->currentVerb == "LIST")
                    emit logLine(tr("Mail → device: LIST lists %1 message(s), %2 total")
                                     .arg(QString::number(countListLines(body)),
                                          humanBytes(sumListSizes(body))));
                else if (s->currentVerb == "UIDL")
                    emit logLine(tr("Mail → device: UIDL lists %1 message(s)")
                                     .arg(QString::number(countListLines(body))));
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
            // Transform RETR bodies (slim and/or recode) and TOP header previews
            // (recode only — the message list shows their Subject/From).
            s->filterThis = (cmd.verb == "RETR" && (m_slim || m_recode))
                         || (cmd.verb == "TOP"  && m_recode);
            s->currentVerb = cmd.verb;
            s->statusLine = line;
            s->multiBody.clear();
            continue;
        }

        QByteArray outLine = line;

        // STAT answers "+OK <count> <total-octets>" — the mailbox size the device
        // pre-checks against its RAM, which is where "not enough memory" is usually
        // decided. Drop hidden messages from the count and cap the reported total so a
        // large / slimmed mailbox fits (we have no per-message sizes here — a bound).
        if (cmd.verb == "STAT" && line.startsWith("+OK")) {
            QByteArray core, eol;
            splitEol(line, &core, &eol);
            const QList<QByteArray> f = core.mid(3).trimmed().split(' ');
            if (f.size() >= 2) {
                const qint64 count = f.at(0).toLongLong();
                const qint64 total = f.at(1).toLongLong();
                const qint64 rptCount = s->offset > 0 ? qMax<qint64>(0, count - s->offset)
                                                      : count;
                qint64 rptTotal = total;
                if (ceiling > 0)
                    rptTotal = qMin(total, rptCount * qint64(ceiling));
                else if (s->offset > 0 && count > 0)
                    rptTotal = total * rptCount / count;   // rough windowed estimate
                if (rptCount != count || rptTotal != total)
                    outLine = "+OK " + QByteArray::number(rptCount) + ' '
                              + QByteArray::number(rptTotal) + eol;
                emit logLine(tr("Mail → device: STAT says %1 message(s), %2 total"
                                " (mailbox has %3, %4)")
                                 .arg(QString::number(rptCount), humanBytes(rptTotal),
                                      QString::number(count), humanBytes(total)));
            }
        } else if (cmd.verb == "LIST" && line.startsWith("+OK")) {
            // Single-message form: "+OK <n> <octets>" — renumber and cap.
            QByteArray core, eol;
            splitEol(line, &core, &eol);
            QList<QByteArray> t = core.split(' ');
            if (t.size() >= 3) {
                bool okn = false, oko = false;
                const qint64 num = t.at(1).toLongLong(&okn);
                const qint64 oct = t.at(2).toLongLong(&oko);
                bool changed = false;
                if (okn && s->offset > 0) { t[1] = QByteArray::number(num - s->offset); changed = true; }
                if (oko && ceiling > 0 && oct > ceiling) { t[2] = QByteArray::number(qint64(ceiling)); changed = true; }
                if (changed) outLine = t.join(' ') + eol;
            }
        } else if (cmd.verb == "UIDL" && s->offset > 0 && line.startsWith("+OK")) {
            // Single-message form: "+OK <n> <uid>" — renumber, keep the real UID.
            QByteArray core, eol;
            splitEol(line, &core, &eol);
            QList<QByteArray> t = core.split(' ');
            if (t.size() >= 3) {
                bool okn = false;
                const qint64 num = t.at(1).toLongLong(&okn);
                if (okn) { t[1] = QByteArray::number(num - s->offset); outLine = t.join(' ') + eol; }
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
    flushToUpstream(s);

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

    // While placing the download window, the server is answering our own injected
    // STAT/TOP probe — consume it, don't relay it to the device.
    if (s->winPhase == WinPhase::ProbingStat || s->winPhase == WinPhase::ProbingTop) {
        pumpProbe(s, data);
        return;
    }

    // Mediated POP3: frame the replies, shrink RETR bodies, apply the window.
    // Everything else (other protocols, no mediation) is a straight byte relay.
    if (mediatePop3(s))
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
    // Close the device leg gracefully: push out anything still buffered (e.g. the
    // tail of a message being read slowly over the serial link) and send a FIN
    // rather than a RST, so the client isn't cut off mid-download.
    s->client->disconnect(this);
    s->client->flush();
    s->client->disconnectFromHost();
    s->client->deleteLater();

    if (s->protocol == Protocol::Pop3 && m_slim)
        emit logLine(tr("Mail: session with %1 closed — delivered %2 message(s)")
                         .arg(target(s), QString::number(s->messages)));

    publish(s, false);
    delete s;
}
