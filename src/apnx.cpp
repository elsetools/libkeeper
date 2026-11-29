#include "apnx.h"

#include "mobi_utils.h"

#include <QCryptographicHash>
#include <QFileInfo>
#include <QRegularExpression>
#include <QtEndian>

#include <cctype>

namespace Apnx {

namespace {

constexpr int kLineChars = 68;
constexpr int kPageLines = 29;

quint32 u32(const QByteArray &data, qsizetype at)
{
    return at >= 0 && at + 4 <= data.size() ? qFromBigEndian<quint32>(data.constData() + at) : 0;
}

quint16 u16(const QByteArray &data, qsizetype at)
{
    return at >= 0 && at + 2 <= data.size() ? qFromBigEndian<quint16>(data.constData() + at) : 0;
}

QByteArray exth(const QByteArray &record0, quint32 wanted)
{
    if (record0.size() < 132 || !(u32(record0, 128) & 0x40)) {
        return {};
    }
    qsizetype at = 16 + qsizetype(u32(record0, 20));
    if (record0.mid(at, 4) != "EXTH") {
        return {};
    }
    const quint32 count = u32(record0, at + 8);
    at += 12;
    for (quint32 i = 0; i < count && at + 8 <= record0.size(); ++i) {
        const quint32 type = u32(record0, at);
        const quint32 length = u32(record0, at + 4);
        if (length < 8) {
            break;
        }
        if (type == wanted) {
            return record0.mid(at + 8, length - 8);
        }
        at += length;
    }
    return {};
}

// Size of one trailing entry (its length is a backward varint at the end of the record).
qsizetype trailingEntrySize(const QByteArray &data, qsizetype size)
{
    quint32 value = 0;
    for (qsizetype i = qMax<qsizetype>(0, size - 4); i < size; ++i) {
        const quint8 byte = quint8(data.at(i));
        if (byte & 0x80) {
            value = 0;
        }
        value = (value << 7) | (byte & 0x7F);
    }
    return qsizetype(value);
}

qsizetype trailingSize(const QByteArray &record, quint16 flags)
{
    qsizetype size = record.size();
    for (quint16 f = flags >> 1; f != 0; f >>= 1) {
        if (f & 1) {
            size -= qMin(size, trailingEntrySize(record, size));
        }
    }
    if ((flags & 1) && size > 0) {
        size -= qMin(size, qsizetype((quint8(record.at(size - 1)) & 0x3) + 1));
    }
    return record.size() - size;
}

bool isBlockTag(const QByteArray &tag)
{
    static const QRegularExpression block(
        QStringLiteral("^</?(?:p|h[1-6]|li|div|blockquote|tr|br|dt|dd|pre|aside|section|figcaption|hr)(?:[\\s/>])"),
        QRegularExpression::CaseInsensitiveOption);
    return block.match(QString::fromLatin1(tag.left(16))).hasMatch();
}

// The element name of a start / end tag ("" for comments and other markup), and whether it closes.
QByteArray tagName(const QByteArray &html, qsizetype start, qsizetype end, bool *closing)
{
    qsizetype i = start + 1;
    *closing = i < end && html.at(i) == '/';
    if (*closing) {
        ++i;
    }
    const qsizetype from = i;
    while (i < end && (std::isalnum(quint8(html.at(i))) || html.at(i) == ':' || html.at(i) == '-')) {
        ++i;
    }
    QByteArray name = html.mid(from, i - from).toLower();
    const qsizetype colon = name.lastIndexOf(':');
    return colon >= 0 ? name.mid(colon + 1) : name;
}

} // namespace

QList<quint32> pagePositions(const QByteArray &html)
{
    QList<quint32> pages{0};
    int lines = 0;
    int chars = 0;
    int nextPage = kPageLines;
    bool pending = false;
    bool afterSpace = true;
    bool inSpace = false;
    int nav = 0;
    QByteArray skip;  // script / style / svg being skipped
    int skipDepth = 0;
    bool seenBody = false;
    const auto boundary = [&]() {
        afterSpace = true;
        if (chars > 0) {
            lines += (chars + kLineChars - 1) / kLineChars;
            chars = 0;
            if (lines >= nextPage) {
                pending = true;
                nextPage += kPageLines;
            }
        }
    };
    const qsizetype n = html.size();
    qsizetype i = 0;
    while (i < n) {
        const char ch = html.at(i);
        if (ch == '<') {
            qsizetype end;
            if (html.mid(i, 4) == "<!--") {
                end = html.indexOf("-->", i + 4);
                end = end < 0 ? n : end + 3;
            } else {
                end = i + 1;
                char quote = 0;
                while (end < n && (quote || html.at(end) != '>')) {
                    if (quote && html.at(end) == quote) {
                        quote = 0;
                    } else if (!quote && (html.at(end) == '"' || html.at(end) == '\'')) {
                        quote = html.at(end);
                    }
                    ++end;
                }
                end = qMin(n, end + 1);
            }
            bool closing = false;
            const QByteArray name = tagName(html, i, end, &closing);
            const bool selfClosing = end >= 2 && html.at(end - 2) == '/';
            if (!skip.isEmpty()) {
                if (name == skip && !selfClosing) {
                    skipDepth += closing ? -1 : 1;
                    if (skipDepth == 0) {
                        skip.clear();
                    }
                }
            } else if ((name == "script" || name == "style" || name == "svg" || name == "math") && !closing && !selfClosing) {
                skip = name;
                skipDepth = 1;
            } else if (name == "nav" && !selfClosing) {
                nav = qMax(0, nav + (closing ? -1 : 1));
            } else if (name == "body" && !closing) {
                if (seenBody) {
                    // Every document of the book starts a page.
                    lines = 0;
                    chars = 0;
                    nextPage = kPageLines;
                    pending = false;
                    if (pages.last() < quint32(i)) {
                        pages << quint32(i);
                    }
                }
                seenBody = true;
                afterSpace = true;
            } else if (isBlockTag(html.mid(i, qMin<qsizetype>(16, end - i)))) {
                boundary();
            }
            inSpace = false;
            i = end;
            continue;
        }
        if (!skip.isEmpty()) {
            ++i;
            continue;
        }
        qsizetype length = 1;
        bool softHyphen = false;
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            if (!inSpace && chars > 0) {
                ++chars;
            }
            inSpace = true;
            afterSpace = true;
            ++i;
            continue;
        }
        if (ch == '&') {
            const qsizetype semicolon = html.indexOf(';', i);
            if (semicolon > i && semicolon - i <= 10) {
                length = semicolon - i + 1;
                const QByteArray entity = html.mid(i, length).toLower();
                softHyphen = entity == "&shy;" || entity == "&#173;" || entity == "&#xad;";
            }
        } else if (quint8(ch) >= 0xC0) {
            while (i + length < n && (quint8(html.at(i + length)) & 0xC0) == 0x80) {
                ++length;
            }
            softHyphen = quint8(ch) == 0xC2 && length == 2 && quint8(html.at(i + 1)) == 0xAD;
        }
        inSpace = false;
        if (!softHyphen) {
            if (lines + chars / kLineChars >= nextPage) {
                pending = true;
                nextPage += kPageLines;
            }
            if (pending && afterSpace && nav == 0) {
                if (pages.last() < quint32(i)) {
                    pages << quint32(i);
                }
                pending = false;
            }
            ++chars;
            afterSpace = false;
        }
        i += length;
    }
    return pages;
}

QByteArray build(const QByteArray &file, QString *error)
{
    const auto fail = [&](const QString &message) {
        if (error) {
            *error = message;
        }
        return QByteArray();
    };
    if (file.size() < 86 || file.mid(60, 8) != "BOOKMOBI") {
        return fail(QStringLiteral("not a MOBI / AZW3 file"));
    }
    const quint16 recordCount = u16(file, 76);
    const auto recordRange = [&](int index, qsizetype *start, qsizetype *end) {
        if (index >= recordCount) {
            return false;
        }
        *start = u32(file, 78 + 8 * index);
        *end = index + 1 < recordCount ? qsizetype(u32(file, 78 + 8 * (index + 1))) : file.size();
        return *start <= *end && *end <= file.size();
    };
    qsizetype start = 0;
    qsizetype end = 0;
    if (!recordRange(0, &start, &end)) {
        return fail(QStringLiteral("broken MOBI file"));
    }
    const QByteArray record0 = file.mid(start, end - start);
    if (record0.size() < 24 || record0.mid(16, 4) != "MOBI") {
        return fail(QStringLiteral("no MOBI header"));
    }
    const quint16 compression = u16(record0, 0);
    const quint32 textLength = u32(record0, 4);
    const quint16 textRecords = u16(record0, 8);
    const quint32 headerLength = u32(record0, 20);
    const quint32 version = u32(record0, 36);
    const quint16 extraFlags = headerLength >= 0xE4 ? u16(record0, 16 + 0xE2) : 0;

    QList<quint32> pages;
    if (compression == 1 || compression == 2) {
        QByteArray text;
        text.reserve(textLength);
        for (int r = 1; r <= textRecords; ++r) {
            if (!recordRange(r, &start, &end)) {
                return fail(QStringLiteral("broken MOBI file"));
            }
            QByteArray record = file.mid(start, end - start);
            record.chop(trailingSize(record, extraFlags));
            text += compression == 2 ? Mobi::palmdocDecompress(record) : record;
        }
        // KF8: only the first flow is the book's text (CSS and SVG flows follow it).
        const quint32 fdstIndex = version >= 8 && headerLength >= 0xC8 ? u32(record0, 0xC0) : 0xFFFFFFFF;
        const quint32 fdstCount = version >= 8 && headerLength >= 0xC8 ? u32(record0, 0xC4) : 0;
        if (fdstCount > 1 && fdstIndex < recordCount && recordRange(int(fdstIndex), &start, &end)) {
            const QByteArray fdst = file.mid(start, end - start);
            if (fdst.startsWith("FDST") && fdst.size() >= 20) {
                const quint32 flowEnd = u32(fdst, 16);
                if (flowEnd > 0 && flowEnd < quint32(text.size())) {
                    text.truncate(flowEnd);
                }
            }
        }
        pages = pagePositions(text);
    } else {
        // HUFF/CDIC: calibre's "fast" pages of 2300 bytes.
        for (quint32 at = 0; at < textLength; at += 2300) {
            pages << at;
        }
    }
    if (pages.isEmpty()) {
        return fail(QStringLiteral("the book has no text"));
    }
    pages = pages.mid(0, 0xFFFF);

    QByteArray asin = exth(record0, 113);
    if (asin.isEmpty()) {
        asin = exth(record0, 504);
    }
    QByteArray cdeType = exth(record0, 501);
    if (cdeType.isEmpty()) {
        cdeType = "EBOK";
    }
    const QByteArray acr = file.left(32).split('\0').first();
    const QByteArray guid =
        QCryptographicHash::hash(asin + acr + QByteArray::number(textLength), QCryptographicHash::Sha1).toHex().left(8);
    const auto json = [](const QByteArray &value) {
        QByteArray out;
        for (const char c : value) {
            if (c == '"' || c == '\\') {
                out += '\\';
            }
            if (quint8(c) >= 0x20) {
                out += c;
            }
        }
        return out;
    };
    QByteArray contentHeader;
    if (version == 8) {
        contentHeader = "{\"contentGuid\":\"" + guid + "\",\"asin\":\"" + json(asin) + "\",\"cdeType\":\"" + json(cdeType)
                        + "\",\"format\":\"MOBI_8\",\"fileRevisionId\":\"1\",\"acr\":\"" + json(acr) + "\"}";
    } else {
        contentHeader = "{\"contentGuid\":\"" + guid + "\",\"asin\":\"" + json(asin) + "\",\"cdeType\":\"" + json(cdeType)
                        + "\",\"fileRevisionId\":\"1\"}";
    }
    const QByteArray pageHeader = "{\"asin\":\"" + json(asin) + "\",\"pageMap\":\"(1,a,1)\"}";

    QByteArray out;
    out += Mobi::be32(65537);
    out += Mobi::be32(quint32(12 + contentHeader.size()));
    out += Mobi::be32(quint32(contentHeader.size()));
    out += contentHeader;
    out += Mobi::be16(1);
    out += Mobi::be16(quint32(pageHeader.size()));
    out += Mobi::be16(quint32(pages.size()));
    out += Mobi::be16(32);
    out += pageHeader;
    for (const quint32 position : std::as_const(pages)) {
        out += Mobi::be32(position);
    }
    return out;
}

QString sidecarPath(const QString &bookPath, bool sidecar)
{
    const QFileInfo info(bookPath);
    const QString name = info.completeBaseName();
    return sidecar ? info.path() + QLatin1Char('/') + name + QStringLiteral(".sdr/") + name + QStringLiteral(".apnx")
                   : info.path() + QLatin1Char('/') + name + QStringLiteral(".apnx");
}

} // namespace Apnx
