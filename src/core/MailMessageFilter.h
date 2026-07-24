#pragma once

#include <QByteArray>
#include <QString>

/**
 * Slims a fetched mail message down to what a memory-starved Psion can hold.
 *
 * Modern mail is mostly weight the device can't use: an HTML copy that duplicates
 * the plain text, attachments, inline images, and UTF-8 the vintage client can't
 * display. The Psion's POP3 client pulls each whole message into RAM before it can
 * do anything with it, so a single fat message exhausts it. This rewrites the
 * message on the desktop first:
 *
 *  - multipart/alternative → keep the text/plain part, drop the HTML twin (lossless);
 *  - an HTML-only body → rendered down to plain text;
 *  - attachments (and inline images) over a size cap → replaced with a short note;
 *  - text recoded to the device's 8-bit code page.
 *
 * It is a pure transform over one RFC-822 message with no sockets, so the tricky
 * bits — MIME structure and POP3 dot-stuffing — can be unit-tested directly.
 * Anything it can't confidently parse is passed through unchanged.
 *
 * The message handled here is the *un-dot-stuffed* body of a POP3 RETR/TOP reply;
 * the caller re-applies dot-stuffing (dotStuff) to the result before sending.
 */
class MailMessageFilter
{
public:
    struct Options {
        bool       stripHtml = true;             ///< HTML-only bodies → plain text
        int        stripAttachmentsOverKb = 50;  ///< 0 = keep every attachment
        QByteArray targetCharset;                ///< e.g. "windows-1251"; empty = don't recode
        /**
         * How to render decoded non-ASCII Subject/From headers. Default false emits
         * raw 8-bit code-page bytes (the full-message viewer applies the message's
         * charset to them). True re-encodes them as =?targetCharset?B?…?= words.
         */
        bool       headersAsEncodedWords = false;
        /**
         * Romanise non-ASCII Subject/From to plain ASCII (Cyrillic → Latin). For a
         * header-list preview on a device that can't render non-ASCII there at all,
         * this at least keeps the list legible; the full message keeps real Cyrillic.
         */
        bool       transliterateHeaders = false;
    };

    /**
     * Rewrite one message. @p bytesSaved (if given) receives how much smaller the
     * result is (0 if it grew or was left alone). Never throws; returns the input
     * unchanged if it cannot be parsed.
     */
    static QByteArray slim(const QByteArray &message, const Options &opt,
                           qint64 *bytesSaved = nullptr);

    /**
     * Recode a message the device is *sending* from its 8-bit code page to UTF-8:
     * text parts (using each part's declared charset, or @p deviceCharset when none
     * is declared) become UTF-8, and non-ASCII Subject/From/… headers are RFC 2047
     * encoded so modern servers accept them. Attachments are left untouched.
     *
     * Like slim(), operates on the *un-dot-stuffed* message; the caller re-applies
     * dotStuff(). Returns the input unchanged if @p deviceCharset is empty or the
     * message can't be parsed.
     */
    static QByteArray recodeOutgoing(const QByteArray &message,
                                     const QByteArray &deviceCharset);

    /** Decode a header value's RFC 2047 words to readable Unicode (for logging). */
    static QString decodeHeaderText(const QByteArray &value);

    // POP3 dot-stuffing (RFC 1939 §3, "byte-stuffing"). Pure and directly tested:
    // a line beginning with '.' is sent with an extra leading '.', and the reader
    // strips it back off. Getting this wrong silently corrupts mail.
    static QByteArray dotStuff(const QByteArray &body);
    static QByteArray dotUnstuff(const QByteArray &body);
};
