#include "MailMessageFilter.h"

#include <QList>
#include <QString>
#include <QStringList>
#include <QTextCodec>
#include <QTextDocument>

#include <functional>

namespace {

const char *const kCRLF = "\r\n";

// One MIME entity: its header block (no trailing blank line) and its body.
struct Entity {
    QByteArray headers;
    QByteArray body;
};

// ── Header helpers ──────────────────────────────────────────────────────────

// Split a message/part into (headers, body) at the first blank line.
Entity splitEntity(const QByteArray &raw)
{
    int sep = raw.indexOf("\r\n\r\n");
    int skip = 4;
    if (sep < 0) { sep = raw.indexOf("\n\n"); skip = 2; }
    if (sep < 0)
        return { raw, QByteArray() };            // all headers, no body
    return { raw.left(sep), raw.mid(sep + skip) };
}

// Unfold a header block into individual "Name: value" logical lines (continuation
// lines that start with whitespace are joined onto the preceding line).
QList<QByteArray> logicalHeaderLines(const QByteArray &headers)
{
    QList<QByteArray> lines;
    const QList<QByteArray> raw = headers.split('\n');
    for (QByteArray line : raw) {
        if (line.endsWith('\r')) line.chop(1);
        if (line.isEmpty()) continue;
        if ((line.at(0) == ' ' || line.at(0) == '\t') && !lines.isEmpty())
            lines.last() += ' ' + line.trimmed();
        else
            lines.append(line);
    }
    return lines;
}

QByteArray headerValue(const QByteArray &headers, const char *name)
{
    const QByteArray want = QByteArray(name).toLower() + ':';
    for (const QByteArray &line : logicalHeaderLines(headers)) {
        if (line.left(want.size()).toLower() == want)
            return line.mid(want.size()).trimmed();
    }
    return {};
}

// The media type of a Content-Type value, lowercased ("text/html"); default when absent.
QByteArray mediaType(const QByteArray &contentType)
{
    QByteArray mt = contentType;
    const int semi = mt.indexOf(';');
    if (semi >= 0) mt = mt.left(semi);
    return mt.trimmed().toLower();
}

// A named parameter from a Content-Type / Content-Disposition value (unquoted).
QByteArray typeParam(const QByteArray &value, const char *param)
{
    const QByteArray key = QByteArray(param).toLower();
    const QList<QByteArray> bits = value.split(';');
    for (int i = 1; i < bits.size(); ++i) {
        QByteArray b = bits.at(i).trimmed();
        const int eq = b.indexOf('=');
        if (eq < 0) continue;
        if (b.left(eq).trimmed().toLower() != key) continue;
        QByteArray v = b.mid(eq + 1).trimmed();
        if (v.startsWith('"') && v.endsWith('"') && v.size() >= 2)
            v = v.mid(1, v.size() - 2);
        return v;
    }
    return {};
}

// Rebuild a header block, dropping every Content-* header, then appending ours.
QByteArray withContentHeaders(const QByteArray &headers,
                              const QByteArray &contentType,
                              const QByteArray &cte)
{
    QByteArray out;
    bool haveMime = false;
    for (const QByteArray &line : logicalHeaderLines(headers)) {
        const QByteArray lower = line.toLower();
        if (lower.startsWith("content-type:") || lower.startsWith("content-transfer-encoding:")
            || lower.startsWith("content-disposition:") || lower.startsWith("content-length:")
            || lower.startsWith("content-id:") || lower.startsWith("content-description:"))
            continue;
        if (lower.startsWith("mime-version:")) haveMime = true;
        out += line + kCRLF;
    }
    if (!haveMime) out += "MIME-Version: 1.0\r\n";
    out += "Content-Type: " + contentType + kCRLF;
    out += "Content-Transfer-Encoding: " + cte + kCRLF;
    if (out.endsWith(kCRLF)) out.chop(2);   // headers carry no trailing blank line
    return out;
}

// Just the Content-Type / Content-Transfer-Encoding lines of a part (for promoting
// a chosen alternative into its parent).
QByteArray contentHeadersOf(const QByteArray &headers)
{
    QByteArray out;
    for (const QByteArray &line : logicalHeaderLines(headers)) {
        const QByteArray lower = line.toLower();
        if (lower.startsWith("content-type:") || lower.startsWith("content-transfer-encoding:"))
            out += line + kCRLF;
    }
    return out;
}

QByteArray replaceContentHeaders(const QByteArray &outer, const QByteArray &inner)
{
    QByteArray out;
    bool haveMime = false;
    for (const QByteArray &line : logicalHeaderLines(outer)) {
        const QByteArray lower = line.toLower();
        if (lower.startsWith("content-type:") || lower.startsWith("content-transfer-encoding:")
            || lower.startsWith("content-disposition:") || lower.startsWith("content-length:")
            || lower.startsWith("content-id:") || lower.startsWith("content-description:"))
            continue;
        if (lower.startsWith("mime-version:")) haveMime = true;
        out += line + kCRLF;
    }
    if (!haveMime) out += "MIME-Version: 1.0\r\n";
    out += inner;
    if (out.endsWith(kCRLF)) out.chop(2);
    return out;
}

// ── Content-Transfer-Encoding ───────────────────────────────────────────────

QByteArray decodeQuotedPrintable(const QByteArray &in)
{
    QByteArray out;
    out.reserve(in.size());
    for (int i = 0; i < in.size(); ++i) {
        const char c = in.at(i);
        if (c != '=') { out += c; continue; }
        if (i + 1 < in.size() && (in.at(i + 1) == '\r' || in.at(i + 1) == '\n')) {
            // soft line break: skip the CR and/or LF
            if (in.at(i + 1) == '\r' && i + 2 < in.size() && in.at(i + 2) == '\n') i += 2;
            else i += 1;
            continue;
        }
        if (i + 2 < in.size()) {
            bool ok = false;
            const int v = in.mid(i + 1, 2).toInt(&ok, 16);
            if (ok) { out += char(v); i += 2; continue; }
        }
        out += c;   // stray '=' — keep it
    }
    return out;
}

QByteArray decodeCte(const QByteArray &body, const QByteArray &cte)
{
    const QByteArray c = cte.toLower();
    if (c == "base64")           return QByteArray::fromBase64(body);
    if (c == "quoted-printable") return decodeQuotedPrintable(body);
    return body;                 // 7bit / 8bit / binary / unknown
}

// ── Charset ─────────────────────────────────────────────────────────────────

QByteArray charsetOf(const QByteArray &contentType)
{
    const QByteArray cs = typeParam(contentType, "charset");
    return cs.isEmpty() ? QByteArray("UTF-8") : cs;
}

// Decode source bytes to text, then re-encode to the device charset. When no
// target is set (or its codec is missing) the text is emitted as UTF-8.
QByteArray recodeText(const QByteArray &bytes, const QByteArray &srcCharset,
                      const QByteArray &targetCharset, QByteArray *usedCharset)
{
    QTextCodec *src = QTextCodec::codecForName(srcCharset);
    if (!src) src = QTextCodec::codecForName("UTF-8");
    const QString text = src->toUnicode(bytes);

    QTextCodec *dst = targetCharset.isEmpty() ? nullptr
                                              : QTextCodec::codecForName(targetCharset);
    if (dst) {
        if (usedCharset) *usedCharset = targetCharset;
        return dst->fromUnicode(text);
    }
    if (usedCharset) *usedCharset = "UTF-8";
    return text.toUtf8();
}

// ── RFC 2047 encoded-word headers ───────────────────────────────────────────

// Decode a header value's =?charset?B/Q?…?= words to Unicode. Whitespace between
// two adjacent encoded words is dropped (per the spec); other text is kept.
QString decodeRfc2047(const QByteArray &value)
{
    QString out;
    int i = 0;
    bool prevWasWord = false;
    while (i < value.size()) {
        const int start = value.indexOf("=?", i);
        const QByteArray between = start < 0 ? value.mid(i) : value.mid(i, start - i);
        if (start < 0) { out += QString::fromLatin1(between); break; }

        const int q1  = value.indexOf('?', start + 2);
        const int q2  = q1 >= 0 ? value.indexOf('?', q1 + 1) : -1;
        const int end = q2 >= 0 ? value.indexOf("?=", q2 + 1) : -1;
        if (end < 0) { out += QString::fromLatin1(value.mid(i)); break; }

        // Text before this word: drop it if it's just the gap between two words.
        if (!(prevWasWord && between.trimmed().isEmpty()))
            out += QString::fromLatin1(between);

        const QByteArray cs   = value.mid(start + 2, q1 - (start + 2));
        const QByteArray enc  = value.mid(q1 + 1, q2 - (q1 + 1)).toUpper();
        QByteArray text = value.mid(q2 + 1, end - (q2 + 1));
        QByteArray raw;
        if (enc == "B")      raw = QByteArray::fromBase64(text);
        else if (enc == "Q") { text.replace('_', " "); raw = decodeQuotedPrintable(text); }
        else                 raw = text;
        QTextCodec *codec = QTextCodec::codecForName(cs);
        if (!codec) codec = QTextCodec::codecForName("UTF-8");
        out += codec->toUnicode(raw);

        i = end + 2;
        prevWasWord = true;
    }
    return out;
}

// Encode text as one or more =?charset?B?…?= words (folded so each stays short,
// and split on character boundaries so a multi-byte char is never cut), or return
// it as plain ASCII when it has no non-ASCII characters.
QByteArray encodeRfc2047(const QString &text, const QByteArray &charset)
{
    bool ascii = true;
    for (const QChar c : text) if (c.unicode() > 127) { ascii = false; break; }
    if (ascii) return text.toLatin1();

    QTextCodec *cs = QTextCodec::codecForName(charset);
    QByteArray cname = charset;
    if (!cs) { cs = QTextCodec::codecForName("UTF-8"); cname = "UTF-8"; }
    const QByteArray label = "=?" + cname + "?B?";

    QByteArray out;
    QString chunk;
    const int kMaxRaw = 36;   // encoded-charset bytes per word → word stays < 75 chars
    const auto flush = [&]() {
        if (chunk.isEmpty()) return;
        out += (out.isEmpty() ? QByteArray() : "\r\n ")
               + label + cs->fromUnicode(chunk).toBase64() + "?=";
        chunk.clear();
    };
    for (const QChar c : text) {
        chunk += c;
        if (cs->fromUnicode(chunk).size() >= kMaxRaw) flush();
    }
    flush();
    return out;
}

QByteArray encodeRfc2047Utf8(const QString &text) { return encodeRfc2047(text, "UTF-8"); }

// Romanise text to plain ASCII: Russian Cyrillic → Latin, ASCII kept, anything
// else → '?'. For a header-list preview on a device that can't show non-ASCII.
QByteArray transliterate(const QString &text)
{
    static const QHash<ushort, const char *> m = {
        {0x0410,"A"},{0x0411,"B"},{0x0412,"V"},{0x0413,"G"},{0x0414,"D"},{0x0415,"E"},
        {0x0416,"Zh"},{0x0417,"Z"},{0x0418,"I"},{0x0419,"J"},{0x041A,"K"},{0x041B,"L"},
        {0x041C,"M"},{0x041D,"N"},{0x041E,"O"},{0x041F,"P"},{0x0420,"R"},{0x0421,"S"},
        {0x0422,"T"},{0x0423,"U"},{0x0424,"F"},{0x0425,"H"},{0x0426,"Ts"},{0x0427,"Ch"},
        {0x0428,"Sh"},{0x0429,"Shch"},{0x042A,"\""},{0x042B,"Y"},{0x042C,"'"},{0x042D,"E"},
        {0x042E,"Yu"},{0x042F,"Ya"},{0x0401,"Yo"},
        {0x0430,"a"},{0x0431,"b"},{0x0432,"v"},{0x0433,"g"},{0x0434,"d"},{0x0435,"e"},
        {0x0436,"zh"},{0x0437,"z"},{0x0438,"i"},{0x0439,"j"},{0x043A,"k"},{0x043B,"l"},
        {0x043C,"m"},{0x043D,"n"},{0x043E,"o"},{0x043F,"p"},{0x0440,"r"},{0x0441,"s"},
        {0x0442,"t"},{0x0443,"u"},{0x0444,"f"},{0x0445,"h"},{0x0446,"ts"},{0x0447,"ch"},
        {0x0448,"sh"},{0x0449,"shch"},{0x044A,"\""},{0x044B,"y"},{0x044C,"'"},{0x044D,"e"},
        {0x044E,"yu"},{0x044F,"ya"},{0x0451,"yo"},
    };
    QByteArray out;
    for (const QChar c : text) {
        const ushort u = c.unicode();
        if (u < 0x80)                out += char(u);
        else if (const char *r = m.value(u, nullptr)) out += r;
        else                         out += '?';
    }
    return out;
}

bool isRewritableHeader(const QByteArray &nameLower)
{
    return nameLower == "subject" || nameLower == "from" || nameLower == "to"
        || nameLower == "cc" || nameLower == "reply-to" || nameLower == "sender";
}

// Rebuild a header block, transforming the value of each address/subject header
// through `xform`. Other headers are preserved (unfolded, which stays valid).
QByteArray rewriteHeaderFields(const QByteArray &headers,
                               const std::function<QByteArray(const QByteArray &)> &xform)
{
    QByteArray out;
    for (const QByteArray &line : logicalHeaderLines(headers)) {
        const int colon = line.indexOf(':');
        if (colon > 0) {
            const QByteArray name = line.left(colon).trimmed().toLower();
            if (isRewritableHeader(name)) {
                const QByteArray value = line.mid(colon + 1).trimmed();
                out += line.left(colon) + ": " + xform(value) + kCRLF;
                continue;
            }
        }
        out += line + kCRLF;
    }
    if (out.endsWith(kCRLF)) out.chop(2);
    return out;
}

// ── Attachment handling ─────────────────────────────────────────────────────

bool isAttachment(const QByteArray &headers, const QByteArray &mt)
{
    const QByteArray disp = headerValue(headers, "Content-Disposition").toLower();
    if (disp.startsWith("attachment")) return true;
    // Anything that isn't text or a container is a payload the device can't use
    // (images, PDFs, office docs, …) — treat inline images as attachments too.
    return !mt.startsWith("text/") && !mt.startsWith("multipart/") && !mt.startsWith("message/");
}

QByteArray humanSize(int bytes)
{
    if (bytes >= 1024 * 1024)
        return QByteArray::number(bytes / (1024.0 * 1024.0), 'f', 1) + " MB";
    if (bytes >= 1024)
        return QByteArray::number(bytes / 1024.0, 'f', 1) + " KB";
    return QByteArray::number(bytes) + " B";
}

Entity attachmentNote(const Entity &e)
{
    const QByteArray ct = headerValue(e.headers, "Content-Type");
    const QByteArray disp = headerValue(e.headers, "Content-Disposition");
    QByteArray name = typeParam(disp, "filename");
    if (name.isEmpty()) name = typeParam(ct, "name");
    if (name.isEmpty()) name = "unnamed";

    Entity note;
    note.headers = "Content-Type: text/plain; charset=us-ascii\r\n"
                   "Content-Transfer-Encoding: 7bit";
    note.body = "[attachment removed by PsiConnect: " + name + ", "
                + humanSize(e.body.size()) + "]\r\n";
    return note;
}

// ── Multipart split / join ──────────────────────────────────────────────────

// Find "--boundary" only at a line start (position 0 or right after a newline),
// so a boundary string appearing inside content can't be mistaken for a delimiter.
int findBoundary(const QByteArray &body, const QByteArray &dash, int from)
{
    int pos = body.indexOf(dash, from);
    while (pos > 0 && body.at(pos - 1) != '\n')
        pos = body.indexOf(dash, pos + 1);
    return pos;
}

QList<Entity> splitMultipart(const QByteArray &body, const QByteArray &boundary)
{
    QList<Entity> parts;
    const QByteArray dash = "--" + boundary;
    int pos = findBoundary(body, dash, 0);
    while (pos >= 0) {
        int after = pos + dash.size();
        if (body.mid(after, 2) == "--") break;                 // closing delimiter
        // Step past the CRLF that ends the boundary line.
        if (body.mid(after, 2) == "\r\n") after += 2;
        else if (after < body.size() && body.at(after) == '\n') after += 1;

        const int next = findBoundary(body, dash, after);
        if (next < 0) break;
        QByteArray raw = body.mid(after, next - after);
        // The CRLF immediately before the next boundary belongs to the framing.
        if (raw.endsWith("\r\n")) raw.chop(2);
        else if (raw.endsWith("\n")) raw.chop(1);
        parts.append(splitEntity(raw));
        pos = next;
    }
    return parts;
}

QByteArray joinMultipart(const QList<Entity> &parts, const QByteArray &boundary)
{
    QByteArray out;
    for (const Entity &p : parts) {
        out += "--" + boundary + kCRLF;
        out += p.headers + "\r\n\r\n" + p.body;
        if (!out.endsWith("\r\n")) out += kCRLF;
    }
    out += "--" + boundary + "--" + kCRLF;
    return out;
}

// ── The recursive slimmer ───────────────────────────────────────────────────

Entity process(const Entity &e, const MailMessageFilter::Options &opt)
{
    const QByteArray ct = headerValue(e.headers, "Content-Type");
    const QByteArray mt = mediaType(ct);
    const QByteArray cte = headerValue(e.headers, "Content-Transfer-Encoding");

    if (mt.startsWith("multipart/")) {
        const QByteArray boundary = typeParam(ct, "boundary");
        if (boundary.isEmpty()) return e;                      // unparseable — pass through
        QList<Entity> parts = splitMultipart(e.body, boundary);
        if (parts.isEmpty()) return e;

        if (mt == "multipart/alternative") {
            // Prefer the plain-text alternative; else fall back to (converted) HTML.
            int plain = -1, html = -1;
            for (int i = 0; i < parts.size(); ++i) {
                const QByteArray pmt = mediaType(headerValue(parts.at(i).headers, "Content-Type"));
                if (pmt == "text/plain" && plain < 0) plain = i;
                else if (pmt == "text/html" && html < 0) html = i;
            }
            const int pick = plain >= 0 ? plain : (html >= 0 ? html : parts.size() - 1);
            const Entity chosen = process(parts.at(pick), opt);
            // Collapse the alternative to the single chosen part.
            return { replaceContentHeaders(e.headers, contentHeadersOf(chosen.headers)),
                     chosen.body };
        }

        // multipart/mixed, /related, … — recurse, dropping oversized payloads.
        QList<Entity> out;
        const int cap = opt.stripAttachmentsOverKb * 1024;
        for (const Entity &p : parts) {
            const QByteArray pmt = mediaType(headerValue(p.headers, "Content-Type"));
            if (cap > 0 && isAttachment(p.headers, pmt) && p.body.size() > cap)
                out.append(attachmentNote(p));
            else
                out.append(process(p, opt));
        }
        return { e.headers, joinMultipart(out, boundary) };
    }

    if (mt == "text/html" && opt.stripHtml) {
        const QByteArray decoded = decodeCte(e.body, cte);
        QTextCodec *src = QTextCodec::codecForName(charsetOf(ct));
        if (!src) src = QTextCodec::codecForName("UTF-8");
        QTextDocument doc;
        doc.setHtml(src->toUnicode(decoded));
        const QString text = doc.toPlainText();

        QByteArray used = "UTF-8";
        QByteArray bytes;
        QTextCodec *dst = opt.targetCharset.isEmpty() ? nullptr
                                                      : QTextCodec::codecForName(opt.targetCharset);
        if (dst) { bytes = dst->fromUnicode(text); used = opt.targetCharset; }
        else       bytes = text.toUtf8();

        return { withContentHeaders(e.headers, "text/plain; charset=" + used, "8bit"), bytes };
    }

    if (mt == "text/plain" || (mt.isEmpty() && !e.body.isEmpty())) {
        const QByteArray decoded = decodeCte(e.body, cte);
        QByteArray used;
        const QByteArray bytes = recodeText(decoded, charsetOf(ct), opt.targetCharset, &used);
        return { withContentHeaders(e.headers, "text/plain; charset=" + used, "8bit"), bytes };
    }

    // A bare top-level attachment (rare) — strip if oversized.
    const int cap = opt.stripAttachmentsOverKb * 1024;
    if (cap > 0 && isAttachment(e.headers, mt) && e.body.size() > cap)
        return attachmentNote(e);

    return e;
}

} // namespace

QByteArray MailMessageFilter::slim(const QByteArray &message, const Options &opt,
                                   qint64 *bytesSaved)
{
    const Entity in = splitEntity(message);
    if (in.headers.isEmpty()) {                    // not a real message — leave it
        if (bytesSaved) *bytesSaved = 0;
        return message;
    }

    Entity out = process(in, opt);

    // Recode RFC 2047 words in Subject/From/… from whatever charset they used into
    // the device code page, so the vintage client shows readable headers instead of
    // "=?UTF-8?B?…?=" (which it can't render). Either as raw code-page bytes (the
    // message viewer applies the message charset) or, for a header-list preview, as
    // a self-describing =?device-charset?B?…?= word.
    if (!opt.targetCharset.isEmpty()) {
        QTextCodec *dst = QTextCodec::codecForName(opt.targetCharset);
        if (dst) {
            const QByteArray cs = opt.targetCharset;
            const bool asWords = opt.headersAsEncodedWords;
            const bool translit = opt.transliterateHeaders;
            out.headers = rewriteHeaderFields(out.headers, [=](const QByteArray &v) {
                const QString decoded = decodeRfc2047(v);
                if (translit) return transliterate(decoded);
                return asWords ? encodeRfc2047(decoded, cs) : dst->fromUnicode(decoded);
            });
        }
    }

    const QByteArray result = out.headers + "\r\n\r\n" + out.body;

    if (bytesSaved)
        *bytesSaved = message.size() > result.size() ? message.size() - result.size() : 0;

    // Always deliver the transformed message: recoding is a correctness fix (the
    // device can't read UTF-8), and slimming only ever shrinks. The transform is
    // conservative, so the result is never meaningfully larger.
    return result;
}

// ── Outgoing (device → server): recode to UTF-8 ─────────────────────────────

namespace {

// Recode one entity the device is sending: text parts from their charset (or the
// device code page if none is declared) to UTF-8; attachments pass through.
Entity processOutgoing(const Entity &e, const QByteArray &deviceCharset)
{
    const QByteArray ct  = headerValue(e.headers, "Content-Type");
    const QByteArray mt  = mediaType(ct);
    const QByteArray cte = headerValue(e.headers, "Content-Transfer-Encoding");

    if (mt.startsWith("multipart/")) {
        const QByteArray boundary = typeParam(ct, "boundary");
        if (boundary.isEmpty()) return e;
        QList<Entity> parts = splitMultipart(e.body, boundary);
        if (parts.isEmpty()) return e;
        QList<Entity> out;
        for (const Entity &p : parts)
            out.append(processOutgoing(p, deviceCharset));
        return { e.headers, joinMultipart(out, boundary) };
    }

    if (mt == "text/plain" || mt == "text/html" || (mt.isEmpty() && !e.body.isEmpty())) {
        const QByteArray decoded = decodeCte(e.body, cte);
        QByteArray srcCs = typeParam(ct, "charset");
        if (srcCs.isEmpty()) srcCs = deviceCharset;      // device sends its code page
        QTextCodec *src = QTextCodec::codecForName(srcCs);
        if (!src) src = QTextCodec::codecForName(deviceCharset);
        if (!src) return e;
        const QByteArray utf8 = src->toUnicode(decoded).toUtf8();
        const QByteArray type = (mt.isEmpty() ? QByteArray("text/plain") : mt)
                                + "; charset=utf-8";
        return { withContentHeaders(e.headers, type, "8bit"), utf8 };
    }

    return e;   // attachments / other parts unchanged
}

} // namespace

QString MailMessageFilter::decodeHeaderText(const QByteArray &value)
{
    return decodeRfc2047(value);
}

QByteArray MailMessageFilter::recodeOutgoing(const QByteArray &message,
                                             const QByteArray &deviceCharset)
{
    if (deviceCharset.isEmpty()) return message;
    const Entity in = splitEntity(message);
    if (in.headers.isEmpty()) return message;

    Entity out = processOutgoing(in, deviceCharset);

    // Encode non-ASCII Subject/From/… (raw device-charset bytes) as RFC 2047 UTF-8
    // so servers and recipients accept them.
    QTextCodec *src = QTextCodec::codecForName(deviceCharset);
    if (src) {
        out.headers = rewriteHeaderFields(out.headers, [src](const QByteArray &v) {
            return encodeRfc2047Utf8(src->toUnicode(v));
        });
    }

    return out.headers + "\r\n\r\n" + out.body;
}

QByteArray MailMessageFilter::dotStuff(const QByteArray &body)
{
    QByteArray out;
    out.reserve(body.size() + 16);
    int start = 0;
    while (start <= body.size()) {
        int nl = body.indexOf('\n', start);
        const bool last = (nl < 0);
        const int end = last ? body.size() : nl + 1;
        const QByteArray line = body.mid(start, end - start);
        if (line.startsWith('.')) out += '.';
        out += line;
        if (last) break;
        start = end;
    }
    return out;
}

QByteArray MailMessageFilter::dotUnstuff(const QByteArray &body)
{
    QByteArray out;
    out.reserve(body.size());
    int start = 0;
    while (start <= body.size()) {
        int nl = body.indexOf('\n', start);
        const bool last = (nl < 0);
        const int end = last ? body.size() : nl + 1;
        QByteArray line = body.mid(start, end - start);
        if (line.startsWith('.')) line = line.mid(1);
        out += line;
        if (last) break;
        start = end;
    }
    return out;
}
