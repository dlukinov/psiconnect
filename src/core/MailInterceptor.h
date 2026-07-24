#pragma once

#include <QObject>
#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QHostAddress>
#include <QString>
#include <QList>

#include "MailMessageFilter.h"

class QTcpServer;
class QTcpSocket;
class QSslSocket;
class DnsSniffer;

/**
 * Gives the device's mail client modern TLS, for any number of accounts, with
 * nothing to configure in PsiConnect.
 *
 * The Psion's mail client has no usable TLS, and it holds several accounts on
 * different providers — so relaying to one fixed server is no use. Instead the
 * share's iptables rules REDIRECT the device's mail connections here, and each
 * one still carries where it was going: SO_ORIGINAL_DST on the accepted socket
 * gives the original address and port. The address is turned back into a *name*
 * by DnsSniffer (the device looked it up moments earlier), so the upstream can be
 * dialled by hostname with SNI and certificate verification working normally.
 *
 * The original port picks the strategy: 995/993/465 are already-encrypted ports,
 * so those are relayed straight into an implicit-TLS connection; anything else is
 * connected in the clear and upgraded with STLS/STARTTLS. If the server offers no
 * TLS at all, the session falls back to the matching implicit port and finally to
 * a plain relay, which keeps legacy and LAN servers usable.
 *
 * Sessions are byte-transparent, so the device's USER/PASS/AUTH exchange simply
 * flows through and PsiConnect never sees or stores mail credentials.
 */
class MailInterceptor : public QObject
{
    Q_OBJECT

public:
    explicit MailInterceptor(QObject *parent = nullptr);
    ~MailInterceptor() override;

    /** Supplies the address→name mapping learned from the device's own lookups. */
    void setDnsSniffer(DnsSniffer *sniffer) { m_dns = sniffer; }

    /**
     * Enable slimming of fetched POP3 messages (HTML→text, drop the HTML twin,
     * strip oversized attachments, recode to the device charset). Off by default;
     * set before/while running. Only POP3 RETR replies are filtered.
     */
    void setSlimming(bool on, const MailMessageFilter::Options &opt);

    /**
     * Cap the per-message size reported in POP3 STAT/LIST at this many bytes
     * (0 = report real sizes). Only takes effect while slimming is on. The device
     * weighs those totals against its RAM before downloading, so a large mailbox
     * of slimmed messages otherwise fails the pre-check.
     */
    void setReportedSizeCeiling(int bytes) { m_sizeCeiling = bytes; }

    /**
     * Limit which POP3 messages the device sees to the newest slice: only the
     * newest @p count messages (0 = no count limit) and/or only those newer than
     * @p days days (0 = no age limit). Hidden messages stay on the server. The
     * interceptor probes the mailbox once per session (on the device's own
     * authenticated connection) to place the window.
     */
    void setDownloadWindow(int count, int days) { m_limitCount = count; m_limitDays = days; }

    /**
     * Recode mail to/from the device's 8-bit code page (the Psion has no Unicode):
     * incoming POP3 messages are recoded to @p deviceCharset (bodies + RFC 2047
     * headers), outgoing SMTP messages are recoded from it to UTF-8. Independent of
     * slimming. Pass an empty charset (or on=false) to leave mail byte-for-byte.
     */
    void setRecoding(bool on, const QByteArray &deviceCharset)
    { m_recode = on && !deviceCharset.isEmpty(); m_deviceCharset = deviceCharset; }

    bool start();
    void stop();
    bool isRunning() const;
    /** Port to point the iptables REDIRECT at; 0 when not running. */
    quint16 port() const { return m_localPort; }

    qint64 bytesToDevice() const { return m_bytesToDevice; }
    qint64 bytesFromDevice() const { return m_bytesFromDevice; }
    qint64 bytesSaved() const { return m_bytesSaved; }
    int    messagesDelivered() const { return m_messages; }
    int    sessionsServed() const { return m_sessionCount; }
    void   resetStats();

    /** Internal: hand over a redirected connection and its original destination. */
    void adopt(qintptr descriptor, const QHostAddress &dest, quint16 destPort);

signals:
    void started(quint16 port);
    void stopped();
    void statsChanged();
    void logLine(const QString &line);
    void errorOccurred(const QString &message);

    /**
     * One row of the live session table; the UI upserts by `id`. Emitted on start,
     * whenever the security or byte count changes, and once more when it closes.
     */
    void sessionChanged(int id, const QString &server, const QString &protocol,
                        const QString &security, qint64 bytes, bool active);

private:
    /** Which mail protocol a session speaks; decided by port, or by the greeting. */
    enum class Protocol { Unknown, Pop3, Imap, Smtp };
    /** How the upstream leg ended up being protected. */
    enum class Security { Pending, Implicit, StartTls, Plaintext };
    /** Where a STARTTLS negotiation has got to. */
    enum class Handshake {
        None,          ///< encrypted (or given up on) — just relay
        AwaitGreeting, ///< waiting for the server's opening banner
        AwaitEhlo,     ///< SMTP: waiting for the EHLO capability block
        AwaitStartTls, ///< waiting for the go-ahead reply to STLS/STARTTLS
    };

    // What kind of POP3 reply a sent command produces, so the downstream parser
    // knows where a reply ends and which one to slim.
    enum class PopReply { Single, Multi, Retr };
    // One outstanding device command, kept so its reply can be framed and logged.
    struct PopCmd { PopReply kind; QByteArray verb; };

    // Download-window state: the interceptor probes the mailbox once (STAT, then
    // TOP down the tail to place the age cut-off) before exposing a renumbered,
    // smaller mailbox to the device.
    enum class WinPhase {
        Off,          ///< no limit for this session — full mailbox passes through
        NeedProbe,    ///< limit active, offset not yet placed
        ProbingStat,  ///< waiting for our injected STAT reply
        ProbingTop,   ///< walking TOP replies to find the age boundary
        Ready,        ///< offset placed; windowed relay
    };

    struct Session {
        int          id{0};
        QTcpSocket  *client{nullptr};
        QSslSocket  *up{nullptr};
        QHostAddress dest;             ///< original destination address
        quint16      destPort{0};      ///< original destination port
        QString      host;             ///< learned name, empty if never looked up
        quint16      upPort{0};        ///< port we are actually dialling
        Protocol     protocol{Protocol::Unknown};
        Security     security{Security::Pending};
        Handshake    handshake{Handshake::None};
        QByteArray   pending;          ///< device bytes held until the tunnel is up
        QByteArray   greeting;         ///< consumed banner, replayed after STARTTLS
        QByteArray   lineBuf;          ///< partial line during negotiation
        qint64       bytes{0};
        bool         downgraded{false};///< already retried on the implicit port

        // POP3 message-slimming state (only used when slimming is active).
        QByteArray        cmdBuf;      ///< partial device command line
        QList<PopCmd>     cmdQueue;    ///< outstanding commands awaiting replies
        QByteArray        downBuf;     ///< server bytes awaiting POP3 framing
        bool              inMultiline{false};
        bool              filterThis{false};
        QByteArray        currentVerb; ///< verb of the reply being framed (for logging)
        int               messages{0}; ///< RETR replies delivered on this session
        QByteArray        statusLine;  ///< the "+OK" line of the current multiline reply
        QByteArray        multiBody;   ///< accumulated dot-stuffed body of a RETR reply

        // Download window.
        WinPhase   winPhase{WinPhase::Off};
        int        offset{0};          ///< device #i ↔ server #(i+offset)
        QByteArray heldCmds;           ///< device command(s) held during the probe
        int        serverCount{0};     ///< N, the real mailbox size
        int        offsetCount{0};     ///< offset from the count limit
        int        probeK{0};          ///< message currently being TOP-probed
        int        probeLo{0};         ///< binary-search bounds for the age boundary
        int        probeHi{0};
        int        probeCand{0};       ///< leftmost message found within the window
        bool       inProbeMulti{false};///< inside a TOP reply body
        QByteArray probeBody;          ///< accumulated TOP headers
        QDateTime  cutoff;             ///< messages older than this are hidden

        // Outgoing SMTP recoding.
        bool       smtpInData{false};  ///< collecting the DATA payload
        QByteArray smtpBody;           ///< accumulated (dot-stuffed) DATA payload
    };

    void onClientReadyRead(Session *s);
    void onUpstreamReadyRead(Session *s);
    void onUpstreamEncrypted(Session *s);
    /** True when the POP3 stream is mediated (slimming, a window, and/or recoding). */
    bool mediatePop3(const Session *s) const;
    /** True when the SMTP stream is mediated (recoding the outgoing message). */
    bool mediateSmtp(const Session *s) const;
    /** Parse the device's SMTP commands, recoding the DATA payload to UTF-8. */
    void feedSmtpCommands(Session *s, const QByteArray &data);
    /** Parse device commands: place the window, translate numbers, forward upstream. */
    void feedDeviceCommands(Session *s, const QByteArray &data);
    /** Forward pending device bytes upstream once the tunnel is usable. */
    void flushToUpstream(Session *s);
    /** Begin the once-per-session mailbox probe (inject STAT). */
    void startProbe(Session *s);
    /** Consume our injected STAT/TOP replies and place the window offset. */
    void pumpProbe(Session *s, const QByteArray &data);
    /** Fix the offset, log the window, and release the held device command. */
    void finalizeWindow(Session *s, int offset);
    /** Frame POP3 replies, slimming RETR bodies and applying the window. */
    void pumpPop3Downstream(Session *s, const QByteArray &data);
    /** Send server→device bytes, updating counters. */
    void toDevice(Session *s, const QByteArray &bytes);
    /** Drive the plaintext STARTTLS dance; false if the session was closed. */
    bool advanceStartTls(Session *s, const QByteArray &line);
    /** Dial (or re-dial) the upstream for this session with the given security. */
    void connectUpstream(Session *s, quint16 upPort, Security mode);
    /** STARTTLS unavailable: retry on the implicit port, else relay in the clear. */
    void downgrade(Session *s, const QString &reason);
    void closeSession(Session *s);
    void publish(const Session *s, bool active = true);
    QString target(const Session *s) const;
    static Protocol protocolForPort(quint16 port);

    QTcpServer *m_server{nullptr};
    DnsSniffer *m_dns{nullptr};
    quint16     m_localPort{0};

    bool                       m_slim{false};
    int                        m_sizeCeiling{0};   ///< bytes; 0 = report real sizes
    int                        m_limitCount{0};    ///< newest-N window; 0 = no limit
    int                        m_limitDays{0};     ///< age window in days; 0 = no limit
    bool                       m_recode{false};    ///< recode to/from the device code page
    QByteArray                 m_deviceCharset;    ///< e.g. "windows-1251"
    MailMessageFilter::Options m_filterOpts;

    QHash<QTcpSocket *, Session *> m_byClient;
    QHash<QSslSocket *, Session *> m_byUpstream;

    qint64 m_bytesToDevice{0};
    qint64 m_bytesFromDevice{0};
    qint64 m_bytesSaved{0};
    int    m_messages{0};      ///< total RETR messages delivered to the device
    int    m_sessionCount{0};
    int    m_nextId{1};
};
