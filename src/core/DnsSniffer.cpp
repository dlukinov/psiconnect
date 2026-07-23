#include "DnsSniffer.h"

#include <QHostAddress>
#include <QNetworkDatagram>
#include <QTimer>
#include <QUdpSocket>

namespace {

constexpr int kMaxCached      = 256;
constexpr int kQueryTimeoutMs = 5000;
constexpr int kHeaderBytes    = 12;
constexpr quint16 kTypeA      = 1;
constexpr quint16 kTypeAAAA   = 28;

quint16 be16(const QByteArray &m, int at)
{
    return quint16((quint8(m.at(at)) << 8) | quint8(m.at(at + 1)));
}

/**
 * Advance past (and optionally decode) a DNS name at `offset`.
 *
 * Names are label sequences, but any label may be replaced by a pointer back to
 * an earlier offset — so decoding has to follow those while `offset` itself must
 * stop at the first pointer, which is where the *next* field begins.
 */
bool readName(const QByteArray &m, int &offset, QString *out = nullptr)
{
    QStringList labels;
    int at = offset;
    int hops = 0;
    bool jumped = false;

    forever {
        if (at < 0 || at >= m.size()) return false;
        const quint8 len = quint8(m.at(at));

        if ((len & 0xC0) == 0xC0) {                 // compression pointer
            if (at + 1 >= m.size()) return false;
            if (++hops > 16) return false;          // malformed / pointer loop
            const int target = ((len & 0x3F) << 8) | quint8(m.at(at + 1));
            if (!jumped) { offset = at + 2; jumped = true; }
            at = target;
            continue;
        }
        if (len & 0xC0) return false;               // reserved label type

        at += 1;
        if (len == 0) break;                        // root label ends the name
        if (at + len > m.size()) return false;
        labels << QString::fromLatin1(m.constData() + at, len);
        at += len;
    }

    if (!jumped) offset = at;
    if (out) *out = labels.join(QLatin1Char('.'));
    return true;
}

} // namespace

DnsSniffer::DnsSniffer(QObject *parent)
    : QObject(parent)
{
}

DnsSniffer::~DnsSniffer()
{
    stop();
}

bool DnsSniffer::isRunning() const
{
    return m_socket != nullptr;
}

bool DnsSniffer::start()
{
    if (m_socket) return true;

    m_socket = new QUdpSocket(this);
    if (!m_socket->bind(QHostAddress(QHostAddress::Any), quint16(0))) {
        const QString err = m_socket->errorString();
        m_socket->deleteLater();
        m_socket = nullptr;
        emit logLine(tr("DNS: could not bind a local port: %1").arg(err));
        return false;
    }
    connect(m_socket, &QUdpSocket::readyRead, this, &DnsSniffer::onDatagram);
    m_port = m_socket->localPort();
    return true;
}

void DnsSniffer::stop()
{
    if (!m_socket) return;
    m_socket->close();
    m_socket->deleteLater();
    m_socket = nullptr;
    m_port = 0;
}

QString DnsSniffer::hostFor(const QHostAddress &address) const
{
    return m_names.value(address.toString());
}

void DnsSniffer::remember(const QString &address, const QString &name)
{
    if (address.isEmpty() || name.isEmpty()) return;
    if (!m_names.contains(address))
        m_order.append(address);
    m_names.insert(address, name);

    while (m_order.size() > kMaxCached)
        m_names.remove(m_order.takeFirst());
}

void DnsSniffer::onDatagram()
{
    while (m_socket && m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram query = m_socket->receiveDatagram();
        if (query.data().isEmpty()) continue;

        // One short-lived socket per query: the transaction ID alone isn't unique
        // enough across concurrent clients to demultiplex replies safely.
        auto *up = new QUdpSocket(this);
        auto *timeout = new QTimer(up);
        timeout->setSingleShot(true);

        const QHostAddress client = query.senderAddress();
        const quint16 clientPort  = query.senderPort();

        connect(up, &QUdpSocket::readyRead, this, [this, up, client, clientPort]() {
            while (up->hasPendingDatagrams()) {
                const QByteArray reply = up->receiveDatagram().data();
                if (reply.isEmpty()) continue;

                QString name;
                QStringList addresses;
                if (parseReply(reply, &name, &addresses)) {
                    for (const QString &a : addresses)
                        remember(a, name);
                }
                if (m_socket)
                    m_socket->writeDatagram(reply, client, clientPort);
            }
            up->deleteLater();
        });
        connect(timeout, &QTimer::timeout, up, &QUdpSocket::deleteLater);

        up->writeDatagram(query.data(), QHostAddress(m_resolver), 53);
        timeout->start(kQueryTimeoutMs);
    }
}

bool DnsSniffer::parseReply(const QByteArray &m, QString *name, QStringList *addresses)
{
    if (name) name->clear();
    if (addresses) addresses->clear();
    if (m.size() < kHeaderBytes) return false;

    if ((quint8(m.at(2)) & 0x80) == 0) return false;      // not a response
    const quint16 qdCount = be16(m, 4);
    const quint16 anCount = be16(m, 6);
    if (qdCount == 0 || anCount == 0) return false;

    int at = kHeaderBytes;

    // The question name is what the device actually asked for. Answers may be a
    // CNAME chain whose final A record is owned by some provider-internal host, so
    // the question is the name the certificate must match — record that one.
    QString queried;
    for (int i = 0; i < qdCount; ++i) {
        QString qname;
        if (!readName(m, at, &qname)) return false;
        if (i == 0) queried = qname;
        at += 4;                                          // QTYPE + QCLASS
        if (at > m.size()) return false;
    }
    if (queried.isEmpty()) return false;

    QStringList found;
    for (int i = 0; i < anCount; ++i) {
        if (!readName(m, at)) return false;
        if (at + 10 > m.size()) return false;
        const quint16 type     = be16(m, at);
        const quint16 rdLength = be16(m, at + 8);
        at += 10;
        if (at + rdLength > m.size()) return false;

        if (type == kTypeA && rdLength == 4) {
            quint32 v4 = 0;
            for (int b = 0; b < 4; ++b)
                v4 = (v4 << 8) | quint8(m.at(at + b));
            found << QHostAddress(v4).toString();
        } else if (type == kTypeAAAA && rdLength == 16) {
            Q_IPV6ADDR v6;
            for (int b = 0; b < 16; ++b)
                v6[b] = quint8(m.at(at + b));
            found << QHostAddress(v6).toString();
        }
        at += rdLength;
    }

    if (name) *name = queried;
    if (addresses) *addresses = found;
    return !found.isEmpty();
}
