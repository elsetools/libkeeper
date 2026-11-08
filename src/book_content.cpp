#include "book_content.h"

#include "archive_scanner.h"
#include "zip_reader.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QUrl>
#include <QXmlStreamReader>

namespace {

const int kMaxAnnotationLength = 4000;

QString normalizeWhitespace(const QString &value)
{
    QString normalized = value;
    normalized.replace(QChar::Tabulation, QChar::Space);
    return normalized.simplified();
}

// "l:href" → "href"
QStringView localName(QStringView qualified)
{
    const qsizetype colon = qualified.lastIndexOf(QLatin1Char(':'));
    return colon >= 0 ? qualified.mid(colon + 1) : qualified;
}

QString attribute(const QXmlStreamAttributes &attributes, QStringView name)
{
    for (const QXmlStreamAttribute &attribute : attributes) {
        if (localName(attribute.qualifiedName()) == name) {
            return attribute.value().toString();
        }
    }
    return {};
}

bool isUtf8Name(const QByteArray &encoding)
{
    const QByteArray lower = encoding.toLower();
    return lower == "utf-8" || lower == "utf8";
}

int firstYear(const QString &text)
{
    static const QRegularExpression yearRegexp(QStringLiteral("(\\d{4})"));
    const QRegularExpressionMatch match = yearRegexp.match(text);
    if (match.hasMatch()) {
        const int year = match.captured(1).toInt();
        if (year >= 1 && year <= 2200) {
            return year;
        }
    }
    return 0;
}

void setError(QString *error, const QString &value)
{
    if (error) {
        *error = value;
    }
}

// ---------------------------------------------------------------- EPUB package

struct ManifestItem {
    QString id;
    QString href;  // resolved: path inside the zip
    QString mediaType;
    QString properties;
};

struct Creator {
    QString id;
    QString name;
    QString role;
};

struct Meta3 {
    QString id;
    QString refines;  // without '#'
    QString property;
    QString text;
};

struct OpfPackage {
    QString uniqueIdentifier;
    QString title;
    QList<Creator> creators;
    QStringList subjects;
    QString language;
    QList<QPair<QString, QString>> dates;  // (event, value)
    QString description;
    QList<QPair<QString, QString>> identifiers;  // (id, value)
    QHash<QString, QString> namedMeta;  // OPF2 <meta name content>, first wins
    QList<Meta3> metas;
    QList<ManifestItem> items;
};

QByteArray readMember(ZipReader &zip, const QString &path, QString *error)
{
    if (zip.findEntry(path)) {
        return zip.read(path, error);
    }
    for (const ZipEntry &entry : zip.entries()) {
        if (entry.name.compare(path, Qt::CaseInsensitive) == 0) {
            return zip.read(entry, error);
        }
    }
    setError(error, QStringLiteral("%1: not found in the EPUB").arg(path));
    return {};
}

QString resolveHref(const QString &baseDirectory, const QString &href)
{
    QString path = href;
    const qsizetype hash = path.indexOf(QLatin1Char('#'));
    if (hash >= 0) {
        path.truncate(hash);
    }
    path = QUrl::fromPercentEncoding(path.toUtf8());
    if (!baseDirectory.isEmpty() && !path.startsWith(QLatin1Char('/'))) {
        path = baseDirectory + QLatin1Char('/') + path;
    }
    path = QDir::cleanPath(path);
    while (path.startsWith(QLatin1Char('/'))) {
        path.remove(0, 1);
    }
    return path;
}

QString findOpfPath(ZipReader &zip)
{
    QString ignored;
    const QByteArray container = readMember(zip, QStringLiteral("META-INF/container.xml"), &ignored);
    if (!container.isEmpty()) {
        QXmlStreamReader xml(container);
        xml.setNamespaceProcessing(false);
        QString fallback;
        while (!xml.atEnd()) {
            xml.readNext();
            if (xml.isStartElement() && localName(xml.qualifiedName()) == u"rootfile") {
                const QString path = attribute(xml.attributes(), u"full-path");
                const QString type = attribute(xml.attributes(), u"media-type");
                if (path.isEmpty()) {
                    continue;
                }
                if (type.isEmpty() || type == u"application/oebps-package+xml") {
                    return resolveHref(QString(), path);
                }
                if (fallback.isEmpty()) {
                    fallback = path;
                }
            }
        }
        if (!fallback.isEmpty()) {
            return resolveHref(QString(), fallback);
        }
    }
    for (const ZipEntry &entry : zip.entries()) {
        if (entry.name.endsWith(QStringLiteral(".opf"), Qt::CaseInsensitive)) {
            return entry.name;
        }
    }
    return {};
}

bool readPackage(ZipReader &zip, OpfPackage *package, QString *error)
{
    const QString opfPath = findOpfPath(zip);
    if (opfPath.isEmpty()) {
        setError(error, QStringLiteral("EPUB: no OPF package document"));
        return false;
    }
    const QByteArray opf = readMember(zip, opfPath, error);
    if (opf.isEmpty()) {
        return false;
    }
    const qsizetype slash = opfPath.lastIndexOf(QLatin1Char('/'));
    const QString opfDirectory = slash >= 0 ? opfPath.left(slash) : QString();

    QXmlStreamReader xml(opf);
    xml.setNamespaceProcessing(false);
    bool inMetadata = false;
    bool inManifest = false;
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isEndElement()) {
            const QStringView name = localName(xml.qualifiedName());
            if (name == u"metadata") {
                inMetadata = false;
            } else if (name == u"manifest") {
                inManifest = false;
            }
            continue;
        }
        if (!xml.isStartElement()) {
            continue;
        }
        const QStringView name = localName(xml.qualifiedName());
        const QXmlStreamAttributes attributes = xml.attributes();
        if (name == u"package") {
            package->uniqueIdentifier = attribute(attributes, u"unique-identifier");
        } else if (name == u"metadata") {
            inMetadata = true;
        } else if (name == u"manifest") {
            inManifest = true;
        } else if (inManifest && name == u"item") {
            ManifestItem item;
            item.id = attribute(attributes, u"id");
            item.href = resolveHref(opfDirectory, attribute(attributes, u"href"));
            item.mediaType = attribute(attributes, u"media-type");
            item.properties = attribute(attributes, u"properties");
            package->items << item;
        } else if (inMetadata) {
            if (name == u"meta") {
                const QString metaName = attribute(attributes, u"name");
                const QString property = attribute(attributes, u"property");
                if (!metaName.isEmpty()) {
                    if (!package->namedMeta.contains(metaName)) {
                        package->namedMeta.insert(metaName, attribute(attributes, u"content"));
                    }
                } else if (!property.isEmpty()) {
                    Meta3 meta;
                    meta.id = attribute(attributes, u"id");
                    meta.refines = attribute(attributes, u"refines");
                    if (meta.refines.startsWith(QLatin1Char('#'))) {
                        meta.refines.remove(0, 1);
                    }
                    meta.property = property;
                    meta.text = normalizeWhitespace(xml.readElementText(QXmlStreamReader::IncludeChildElements));
                    package->metas << meta;
                }
                continue;
            }
            if (name == u"description") {
                const QString text = xml.readElementText(QXmlStreamReader::IncludeChildElements);
                if (package->description.isEmpty()) {
                    package->description = text;
                }
                continue;
            }
            const QString id = attribute(attributes, u"id");
            const QString text = normalizeWhitespace(xml.readElementText(QXmlStreamReader::IncludeChildElements));
            if (name == u"title") {
                if (package->title.isEmpty()) {
                    package->title = text;
                }
            } else if (name == u"creator") {
                package->creators << Creator{id, text, attribute(attributes, u"role")};
            } else if (name == u"subject") {
                if (!text.isEmpty()) {
                    package->subjects << text;
                }
            } else if (name == u"language") {
                if (package->language.isEmpty()) {
                    package->language = text;
                }
            } else if (name == u"date") {
                package->dates << qMakePair(attribute(attributes, u"event"), text);
            } else if (name == u"identifier") {
                if (!text.isEmpty()) {
                    package->identifiers << qMakePair(id, text);
                }
            }
        }
    }
    if (xml.hasError() && package->items.isEmpty() && package->title.isEmpty()) {
        setError(error, QStringLiteral("EPUB: %1: %2").arg(opfPath, xml.errorString()));
        return false;
    }
    return true;
}

QString refinedValue(const OpfPackage &package, const QString &id, QStringView property)
{
    if (id.isEmpty()) {
        return {};
    }
    for (const Meta3 &meta : package.metas) {
        if (meta.refines == id && meta.property == property) {
            return meta.text;
        }
    }
    return {};
}

const ManifestItem *coverItem(const OpfPackage &package)
{
    for (const ManifestItem &item : package.items) {
        if (item.properties.split(QLatin1Char(' '), Qt::SkipEmptyParts).contains(QStringLiteral("cover-image"))) {
            return &item;
        }
    }
    const QString coverId = package.namedMeta.value(QStringLiteral("cover"));
    if (!coverId.isEmpty()) {
        for (const ManifestItem &item : package.items) {
            if (item.id == coverId) {
                return &item;
            }
        }
        // Some generators put the href instead of the id there.
        for (const ManifestItem &item : package.items) {
            if (item.href.endsWith(coverId) && item.mediaType.startsWith(QStringLiteral("image/"))) {
                return &item;
            }
        }
    }
    for (const ManifestItem &item : package.items) {
        if (item.mediaType.startsWith(QStringLiteral("image/"))
            && (item.id.contains(QStringLiteral("cover"), Qt::CaseInsensitive)
                || QFileInfo(item.href).fileName().contains(QStringLiteral("cover"), Qt::CaseInsensitive))) {
            return &item;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------- FB2 rewriting

// Index of the '>' closing the tag that starts at `start` ('<'), quote aware; -1 if none.
qsizetype tagEnd(const QByteArray &data, qsizetype start)
{
    char quote = 0;
    for (qsizetype i = start + 1; i < data.size(); ++i) {
        const char c = data.at(i);
        if (quote) {
            if (c == quote) {
                quote = 0;
            }
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            return i;
        }
    }
    return -1;
}

QByteArray tagName(const QByteArray &data, qsizetype start)
{
    qsizetype i = start + 1;
    while (i < data.size()) {
        const char c = data.at(i);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '/' || c == '>') {
            break;
        }
        ++i;
    }
    return data.mid(start + 1, i - start - 1);
}

QByteArray localTagName(const QByteArray &qualified)
{
    const qsizetype colon = qualified.lastIndexOf(':');
    return colon >= 0 ? qualified.mid(colon + 1) : qualified;
}

// Position of "<title-info" / "<prefix:title-info" start tag, -1 if none.
qsizetype findTitleInfo(const QByteArray &data)
{
    const QByteArray needle("title-info");
    qsizetype from = 0;
    while (true) {
        const qsizetype pos = data.indexOf(needle, from);
        if (pos < 1) {
            return -1;
        }
        from = pos + needle.size();
        const char after = from < data.size() ? data.at(from) : '\0';
        if (!(after == '>' || after == '/' || after == ' ' || after == '\t' || after == '\r' || after == '\n')) {
            continue;
        }
        const char before = data.at(pos - 1);
        if (before == '<') {
            return pos - 1;
        }
        if (before == ':') {
            qsizetype i = pos - 2;
            while (i >= 0 && (QChar::isLetterOrNumber(uchar(data.at(i))) || data.at(i) == '_' || data.at(i) == '-'
                              || data.at(i) == '.')) {
                --i;
            }
            if (i >= 0 && data.at(i) == '<' && i < pos - 2) {
                return i;
            }
        }
    }
}

struct ChildElement {
    QByteArray name;  // local name
    qsizetype start = 0;
    qsizetype end = 0;  // one past the element
};

QString escaped(const QString &text)
{
    return text.toHtmlEscaped();
}

QString authorElement(const QString &prefix, const QString &fullName)
{
    const QStringList words = fullName.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    auto part = [&prefix](const char *tag, const QString &value) {
        return QStringLiteral("<%1%2>%3</%1%2>").arg(prefix, QLatin1String(tag), escaped(value));
    };
    QString inner;
    if (words.size() == 1) {
        inner = part("last-name", words.first());
    } else if (words.size() == 2) {
        inner = part("first-name", words.first()) + part("last-name", words.last());
    } else if (words.size() >= 3) {
        inner = part("first-name", words.first()) + part("middle-name", words.mid(1, words.size() - 2).join(QLatin1Char(' ')))
            + part("last-name", words.last());
    }
    return QStringLiteral("<%1author>%2</%1author>").arg(prefix, inner);
}

bool wellFormedFragment(const QByteArray &fragment)
{
    QXmlStreamReader xml(fragment);
    xml.setNamespaceProcessing(false);
    while (!xml.atEnd()) {
        xml.readNext();
    }
    return !xml.hasError();
}

int groupRank(const QByteArray &name)
{
    static const QHash<QByteArray, int> ranks{
        {"genre", 0},    {"author", 1},     {"book-title", 2}, {"annotation", 3}, {"keywords", 4},  {"date", 5},
        {"coverpage", 6}, {"lang", 7},      {"src-lang", 8},   {"translator", 9}, {"sequence", 10},
    };
    return ranks.value(name, -1);
}

} // namespace

namespace BookContent {

QByteArray xmlEncoding(const QByteArray &xml)
{
    if (xml.startsWith("\xEF\xBB\xBF")) {
        return "UTF-8";
    }
    if (xml.startsWith("\xFF\xFE")) {
        return "UTF-16LE";
    }
    if (xml.startsWith("\xFE\xFF")) {
        return "UTF-16BE";
    }
    if (xml.size() >= 4 && xml.at(0) == '<' && xml.at(1) == '\0' && xml.at(2) != '\0') {
        return "UTF-16LE";
    }
    if (xml.size() >= 4 && xml.at(0) == '\0' && xml.at(1) == '<') {
        return "UTF-16BE";
    }
    const QByteArray head = xml.left(1024);
    const qsizetype declEnd = head.indexOf("?>");
    if (head.trimmed().startsWith("<?xml") && declEnd > 0) {
        static const QRegularExpression encodingRegexp(QStringLiteral("encoding\\s*=\\s*[\"']([A-Za-z0-9._:-]+)[\"']"));
        const QRegularExpressionMatch match = encodingRegexp.match(QString::fromLatin1(head.left(declEnd)));
        if (match.hasMatch()) {
            return match.captured(1).toLatin1();
        }
    }
    return "UTF-8";
}

QString decodeXml(const QByteArray &xml)
{
    const QByteArray encoding = xmlEncoding(xml);
    if (isUtf8Name(encoding)) {
        QByteArray data = xml;
        if (data.startsWith("\xEF\xBB\xBF")) {
            data.remove(0, 3);
        }
        return QString::fromUtf8(data);
    }
    QStringDecoder decoder(encoding.constData());
    if (!decoder.isValid()) {
        return {};
    }
    QString text = decoder.decode(xml);
    if (text.startsWith(QChar(0xFEFF))) {
        text.remove(0, 1);
    }
    return text;
}

QString sniffImageMimeType(const QByteArray &data)
{
    if (data.startsWith("\xFF\xD8\xFF")) {
        return QStringLiteral("image/jpeg");
    }
    if (data.startsWith("\x89PNG\r\n\x1A\n")) {
        return QStringLiteral("image/png");
    }
    if (data.startsWith("GIF87a") || data.startsWith("GIF89a")) {
        return QStringLiteral("image/gif");
    }
    if (data.size() >= 12 && data.startsWith("RIFF") && data.mid(8, 4) == "WEBP") {
        return QStringLiteral("image/webp");
    }
    if (data.startsWith("BM")) {
        return QStringLiteral("image/bmp");
    }
    const QByteArray head = data.left(512).trimmed();
    if (head.startsWith("<svg") || ((head.startsWith("<?xml") || head.startsWith("<!DOCTYPE")) && head.contains("<svg"))) {
        return QStringLiteral("image/svg+xml");
    }
    return {};
}

QString htmlToPlainText(const QString &html, int maxLength)
{
    QString text = html;
    static const QRegularExpression comments(QStringLiteral("<!--.*?-->"), QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression scripts(QStringLiteral("<(script|style)\\b[^>]*>.*?</\\1\\s*>"),
                                            QRegularExpression::DotMatchesEverythingOption
                                                | QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression blocks(
        QStringLiteral("<\\s*/?\\s*(br|p|div|li|h[1-6]|tr|blockquote|section|ul|ol|dd|dt)\\b[^>]*>"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tags(QStringLiteral("<[^>]*>"));
    text.remove(comments);
    text.remove(scripts);
    text.replace(blocks, QStringLiteral("\n"));
    text.remove(tags);

    static const QHash<QString, QString> named{
        {QStringLiteral("amp"), QStringLiteral("&")},      {QStringLiteral("lt"), QStringLiteral("<")},
        {QStringLiteral("gt"), QStringLiteral(">")},       {QStringLiteral("quot"), QStringLiteral("\"")},
        {QStringLiteral("apos"), QStringLiteral("'")},     {QStringLiteral("nbsp"), QStringLiteral(" ")},
        {QStringLiteral("mdash"), QString(QChar(0x2014))}, {QStringLiteral("ndash"), QString(QChar(0x2013))},
        {QStringLiteral("hellip"), QString(QChar(0x2026))}, {QStringLiteral("laquo"), QString(QChar(0x00AB))},
        {QStringLiteral("raquo"), QString(QChar(0x00BB))}, {QStringLiteral("ldquo"), QString(QChar(0x201C))},
        {QStringLiteral("rdquo"), QString(QChar(0x201D))}, {QStringLiteral("lsquo"), QString(QChar(0x2018))},
        {QStringLiteral("rsquo"), QString(QChar(0x2019))}, {QStringLiteral("bdquo"), QString(QChar(0x201E))},
        {QStringLiteral("copy"), QString(QChar(0x00A9))},  {QStringLiteral("shy"), QString()},
    };
    static const QRegularExpression entity(QStringLiteral("&(#[xX][0-9a-fA-F]+|#[0-9]+|[A-Za-z]+);"));
    QString decoded;
    decoded.reserve(text.size());
    qsizetype last = 0;
    auto it = entity.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        decoded += QStringView(text).mid(last, match.capturedStart() - last);
        const QString body = match.captured(1);
        QString replacement = match.captured(0);
        if (body.startsWith(QLatin1Char('#'))) {
            bool ok = false;
            const uint code = (body.size() > 1 && (body.at(1) == u'x' || body.at(1) == u'X'))
                ? body.mid(2).toUInt(&ok, 16)
                : body.mid(1).toUInt(&ok, 10);
            if (ok && code > 0 && code <= 0x10FFFF) {
                const char32_t c = char32_t(code);
                replacement = QString::fromUcs4(&c, 1);
            }
        } else if (named.contains(body)) {
            replacement = named.value(body);
        }
        decoded += replacement;
        last = match.capturedEnd();
    }
    decoded += QStringView(text).mid(last);

    QStringList lines;
    for (const QString &line : decoded.split(QLatin1Char('\n'))) {
        const QString normalized = normalizeWhitespace(line);
        if (!normalized.isEmpty()) {
            lines << normalized;
        }
    }
    return lines.join(QLatin1Char('\n')).left(maxLength);
}

Cover fb2Cover(const QByteArray &fb2)
{
    QXmlStreamReader xml(fb2);
    xml.setNamespaceProcessing(false);
    QString coverId;
    bool inTitleInfo = false;
    bool inCoverpage = false;
    while (!xml.atEnd() && coverId.isEmpty()) {
        xml.readNext();
        if (xml.isStartElement()) {
            const QStringView name = localName(xml.qualifiedName());
            if (name == u"title-info") {
                inTitleInfo = true;
            } else if (name == u"coverpage" && inTitleInfo) {
                inCoverpage = true;
            } else if (name == u"image" && inCoverpage) {
                const QString href = attribute(xml.attributes(), u"href").trimmed();
                if (href.startsWith(QLatin1Char('#')) && href.size() > 1) {
                    coverId = href.mid(1);
                }
            } else if (name == u"body" || name == u"binary") {
                break;
            }
        } else if (xml.isEndElement()) {
            const QStringView name = localName(xml.qualifiedName());
            if (name == u"title-info") {
                inTitleInfo = false;
            } else if (name == u"coverpage") {
                inCoverpage = false;
            } else if (name == u"description") {
                break;
            }
        }
    }
    if (coverId.isEmpty()) {
        return {};
    }

    auto makeCover = [](const QByteArray &base64, const QString &contentType) {
        Cover cover;
        cover.data = QByteArray::fromBase64(base64);
        const QString sniffed = sniffImageMimeType(cover.data);
        cover.mimeType = !sniffed.isEmpty() ? sniffed : contentType;
        return cover;
    };

    // Fast path: find <binary id="ID"> in the raw bytes (binaries live after the body).
    const QByteArray encoding = xmlEncoding(fb2);
    const bool utf16 = encoding.toUpper().startsWith("UTF-16") || encoding.toUpper().startsWith("UTF-32");
    const QByteArray data = utf16 ? decodeXml(fb2).toUtf8() : fb2;
    QStringDecoder attributeDecoder(utf16 ? "UTF-8" : encoding.constData());
    if (attributeDecoder.isValid()) {
        static const QRegularExpression attributeRegexp(
            QStringLiteral("([A-Za-z_][\\w.:-]*)\\s*=\\s*(?:\"([^\"]*)\"|'([^']*)')"));
        qsizetype from = qMax<qsizetype>(0, data.indexOf("</description>"));
        while (true) {
            const qsizetype pos = data.indexOf("binary", from);
            if (pos < 1) {
                break;
            }
            from = pos + 6;
            const char before = data.at(pos - 1);
            const char after = from < data.size() ? data.at(from) : '\0';
            if ((before != '<' && before != ':') || !(after == ' ' || after == '\t' || after == '\r' || after == '\n')) {
                continue;
            }
            const qsizetype start = data.lastIndexOf('<', pos - 1);
            const qsizetype end = tagEnd(data, start);
            if (start < 0 || end < 0 || data.at(end - 1) == '/') {
                continue;
            }
            const QString tag = attributeDecoder.decode(data.mid(start, end - start));
            QString id, contentType;
            auto it = attributeRegexp.globalMatch(tag);
            while (it.hasNext()) {
                const QRegularExpressionMatch match = it.next();
                const QStringView attributeName = localName(match.capturedView(1));
                const QString value = match.capturedLength(2) > 0 || match.capturedStart(3) < 0
                    ? match.captured(2) : match.captured(3);
                if (attributeName == u"id") {
                    id = value;
                } else if (attributeName == u"content-type") {
                    contentType = value;
                }
            }
            if (id != coverId) {
                continue;
            }
            const qsizetype close = data.indexOf("</", end + 1);
            if (close < 0) {
                break;
            }
            const Cover cover = makeCover(data.mid(end + 1, close - end - 1), contentType);
            if (cover.isValid()) {
                return cover;
            }
            break;
        }
    }

    // Slow path: stream through the whole document.
    QXmlStreamReader full(fb2);
    full.setNamespaceProcessing(false);
    while (!full.atEnd()) {
        full.readNext();
        if (full.isStartElement() && localName(full.qualifiedName()) == u"binary"
            && attribute(full.attributes(), u"id") == coverId) {
            const QString contentType = attribute(full.attributes(), u"content-type");
            return makeCover(full.readElementText().toLatin1(), contentType);
        }
    }
    return {};
}

Cover epubCover(const QByteArray &epub)
{
    ZipReader zip;
    QString error;
    if (!zip.openData(epub, &error)) {
        return {};
    }
    OpfPackage package;
    if (!readPackage(zip, &package, &error)) {
        return {};
    }
    const ManifestItem *item = coverItem(package);
    if (!item) {
        return {};
    }
    Cover cover;
    cover.data = readMember(zip, item->href, &error);
    if (cover.data.isEmpty()) {
        return {};
    }
    const QString sniffed = sniffImageMimeType(cover.data);
    cover.mimeType = item->mediaType.startsWith(QStringLiteral("image/")) ? item->mediaType : sniffed;
    if (cover.mimeType.isEmpty()) {
        cover.mimeType = sniffed;
    }
    return cover;
}

Cover bookCover(const QByteArray &bytes, const QString &format)
{
    if (format.compare(QStringLiteral("epub"), Qt::CaseInsensitive) == 0) {
        return epubCover(bytes);
    }
    if (format.isEmpty() || format.compare(QStringLiteral("fb2"), Qt::CaseInsensitive) == 0) {
        return fb2Cover(bytes);
    }
    return {};
}

bool parseEpub(const QByteArray &epub, BookRecord *record, QString *error)
{
    record->format = QStringLiteral("epub");
    record->bookSize = epub.size();
    auto applyTitleFallback = [record]() {
        if (record->title.isEmpty()) {
            const QString leaf = record->entryPath.isEmpty() ? record->archivePath
                                                             : ArchiveScanner::leafEntryName(record->entryPath);
            record->title = QFileInfo(leaf).completeBaseName();
        }
    };

    ZipReader zip;
    OpfPackage package;
    if (!zip.openData(epub, error) || !readPackage(zip, &package, error)) {
        applyTitleFallback();
        return false;
    }

    record->title = package.title;

    record->authors.clear();
    for (const Creator &creator : package.creators) {
        QString role = creator.role;
        if (role.isEmpty()) {
            role = refinedValue(package, creator.id, u"role");
        }
        if (!role.isEmpty() && role.compare(QStringLiteral("aut"), Qt::CaseInsensitive) != 0) {
            continue;
        }
        if (!creator.name.isEmpty() && !record->authors.contains(creator.name)) {
            record->authors << creator.name;
        }
    }
    record->author = record->authors.join(QStringLiteral(", "));

    record->genres.clear();
    for (const QString &subject : package.subjects) {
        if (!record->genres.contains(subject)) {
            record->genres << subject;
        }
    }
    record->genre = record->genres.join(QStringLiteral(", "));
    record->language = package.language;

    record->yearOfPublication = 0;
    for (const auto &[event, value] : package.dates) {
        if (event.isEmpty() || event.contains(QStringLiteral("publication"), Qt::CaseInsensitive)) {
            record->yearOfPublication = firstYear(value);
            if (record->yearOfPublication > 0) {
                break;
            }
        }
    }
    for (qsizetype i = 0; i < package.dates.size() && record->yearOfPublication == 0; ++i) {
        record->yearOfPublication = firstYear(package.dates.at(i).second);
    }

    record->annotation = htmlToPlainText(package.description, kMaxAnnotationLength);

    record->series.clear();
    record->seriesNumber = 0;
    const QString calibreSeries = normalizeWhitespace(package.namedMeta.value(QStringLiteral("calibre:series")));
    if (!calibreSeries.isEmpty()) {
        record->series = calibreSeries;
        record->seriesNumber =
            int(package.namedMeta.value(QStringLiteral("calibre:series_index")).trimmed().toDouble());
    } else {
        for (const Meta3 &meta : package.metas) {
            if (meta.property != u"belongs-to-collection" || !meta.refines.isEmpty() || meta.text.isEmpty()) {
                continue;
            }
            const QString type = refinedValue(package, meta.id, u"collection-type");
            if (!type.isEmpty() && type != u"series") {
                continue;
            }
            record->series = meta.text;
            record->seriesNumber = int(refinedValue(package, meta.id, u"group-position").trimmed().toDouble());
            break;
        }
    }
    if (record->seriesNumber < 0) {
        record->seriesNumber = 0;
    }

    record->docId.clear();
    for (const auto &[id, value] : package.identifiers) {
        if (!package.uniqueIdentifier.isEmpty() && id == package.uniqueIdentifier) {
            record->docId = value;
            break;
        }
    }
    if (record->docId.isEmpty() && !package.identifiers.isEmpty()) {
        record->docId = package.identifiers.first().second;
    }

    applyTitleFallback();
    return true;
}

QByteArray applyFb2Metadata(const QByteArray &fb2, const BookRecord &record, QString *error)
{
    // 1. Work on UTF-8 bytes; transcode other encodings and fix the declaration.
    QByteArray doc;
    const QByteArray encoding = xmlEncoding(fb2);
    if (isUtf8Name(encoding)) {
        doc = fb2;
    } else {
        QString text = decodeXml(fb2);
        if (text.isNull()) {
            setError(error, QStringLiteral("unsupported encoding: %1").arg(QString::fromLatin1(encoding)));
            return {};
        }
        static const QRegularExpression declaration(
            QStringLiteral("^(\\s*<\\?xml\\b[^>]*?\\bencoding\\s*=\\s*)([\"'])[^\"']*\\2"));
        text.replace(declaration, QStringLiteral("\\1\"utf-8\""));
        doc = text.toUtf8();
    }

    // 2. Locate <title-info> and its direct children.
    const qsizetype openStart = findTitleInfo(doc);
    if (openStart < 0) {
        setError(error, QStringLiteral("FB2: no <title-info>"));
        return {};
    }
    const qsizetype openEnd = tagEnd(doc, openStart);
    if (openEnd < 0) {
        setError(error, QStringLiteral("FB2: malformed <title-info>"));
        return {};
    }
    const QByteArray qualified = tagName(doc, openStart);
    const QString prefix = QString::fromUtf8(qualified.left(qualified.size() - qsizetype(qstrlen("title-info"))));
    const bool selfClosing = doc.at(openEnd - 1) == '/';

    qsizetype contentStart = openEnd + 1;
    qsizetype contentEnd = contentStart;
    qsizetype closeEnd = contentStart;  // one past "</title-info>"
    QList<ChildElement> children;
    if (!selfClosing) {
        int depth = 0;
        qsizetype i = contentStart;
        bool closed = false;
        while (!closed) {
            const qsizetype lt = doc.indexOf('<', i);
            if (lt < 0) {
                break;
            }
            auto skipPast = [&](const char *terminator) {
                const qsizetype pos = doc.indexOf(terminator, lt);
                return pos < 0 ? qsizetype(-1) : pos + qsizetype(qstrlen(terminator));
            };
            qsizetype next = -1;
            if (doc.mid(lt, 4) == "<!--") {
                next = skipPast("-->");
            } else if (doc.mid(lt, 9) == "<![CDATA[") {
                next = skipPast("]]>");
            } else if (doc.mid(lt, 2) == "<?") {
                next = skipPast("?>");
            } else if (doc.mid(lt, 2) == "<!") {
                next = skipPast(">");
            } else {
                const qsizetype end = tagEnd(doc, lt);
                if (end < 0) {
                    break;
                }
                next = end + 1;
                if (doc.at(lt + 1) == '/') {
                    if (depth == 0) {
                        contentEnd = lt;
                        closeEnd = next;
                        closed = true;
                    } else if (--depth == 0) {
                        children.last().end = next;
                    }
                } else {
                    const bool empty = doc.at(end - 1) == '/';
                    if (depth == 0) {
                        children << ChildElement{localTagName(tagName(doc, lt)), lt, next};
                    }
                    if (!empty) {
                        ++depth;
                    }
                }
            }
            if (next < 0) {
                break;
            }
            i = next;
        }
        if (!closed) {
            setError(error, QStringLiteral("FB2: unterminated <title-info>"));
            return {};
        }
    }
    const QByteArray oldContent = doc.mid(contentStart, contentEnd - contentStart);

    // 3. Decide which groups change (unchanged values keep their original markup).
    const BookRecord current = ArchiveScanner::parseFb2(doc, record.archivePath, record.entryPath);
    struct Group {
        QByteArray name;
        bool touch = false;
        QStringList elements;  // replacement; empty = remove
        bool present = false;
        bool emitted = false;
    };
    QList<Group> groups;
    auto addGroup = [&](const char *name, bool touch, const QStringList &elements) {
        Group group;
        group.name = name;
        group.touch = touch;
        group.elements = elements;
        for (const ChildElement &child : std::as_const(children)) {
            group.present = group.present || child.name == group.name;
        }
        groups << group;
    };

    QStringList genreElements;
    for (const QString &genre : record.genres) {
        genreElements << QStringLiteral("<%1genre>%2</%1genre>").arg(prefix, escaped(genre));
    }
    addGroup("genre", !record.genres.isEmpty() && record.genres != current.genres, genreElements);

    QStringList authorElements;
    for (const QString &author : record.authors) {
        if (!normalizeWhitespace(author).isEmpty()) {
            authorElements << authorElement(prefix, author);
        }
    }
    addGroup("author", !authorElements.isEmpty() && record.authors != current.authors, authorElements);

    const QString title = normalizeWhitespace(record.title);
    addGroup("book-title", !title.isEmpty() && title != current.title,
             {QStringLiteral("<%1book-title>%2</%1book-title>").arg(prefix, escaped(title))});

    addGroup("date", record.yearOfPublication > 0 && record.yearOfPublication != current.yearOfPublication,
             {QStringLiteral("<%1date>%2</%1date>").arg(prefix).arg(record.yearOfPublication)});

    const QString language = record.language.trimmed();
    addGroup("lang", !language.isEmpty() && language != current.language,
             {QStringLiteral("<%1lang>%2</%1lang>").arg(prefix, escaped(language))});

    const QString series = normalizeWhitespace(record.series);
    const int seriesNumber = series.isEmpty() ? 0 : qMax(0, record.seriesNumber);
    QStringList sequenceElements;
    if (!series.isEmpty()) {
        sequenceElements << (seriesNumber > 0
                                 ? QStringLiteral("<%1sequence name=\"%2\" number=\"%3\"/>").arg(prefix, escaped(series)).arg(seriesNumber)
                                 : QStringLiteral("<%1sequence name=\"%2\"/>").arg(prefix, escaped(series)));
    }
    addGroup("sequence", series != current.series || seriesNumber != current.seriesNumber, sequenceElements);

    auto groupFor = [&groups](const QByteArray &name) -> Group * {
        for (Group &group : groups) {
            if (group.name == name) {
                return &group;
            }
        }
        return nullptr;
    };

    // 4. Rebuild the content of <title-info>.
    QString indent;
    if (!children.isEmpty()) {
        const QByteArray firstGap = doc.mid(contentStart, children.first().start - contentStart);
        if (firstGap.trimmed().isEmpty()) {
            indent = QString::fromUtf8(firstGap);
        }
    }
    QByteArray content;
    auto emitMissingBefore = [&](int rank, bool beforeChild) {
        for (Group &group : groups) {
            if (group.touch && !group.present && !group.emitted && groupRank(group.name) < rank) {
                group.emitted = true;
                for (const QString &element : std::as_const(group.elements)) {
                    content += beforeChild ? (element + indent).toUtf8() : (indent + element).toUtf8();
                }
            }
        }
    };

    qsizetype previousEnd = contentStart;
    for (const ChildElement &child : std::as_const(children)) {
        const QByteArray gap = doc.mid(previousEnd, child.start - previousEnd);
        previousEnd = child.end;
        Group *group = groupFor(child.name);
        const int rank = groupRank(child.name);

        if (group && group->touch) {
            if (group->emitted || group->elements.isEmpty()) {
                if (!gap.trimmed().isEmpty()) {
                    content += gap;
                }
                continue;  // drop the original element
            }
            content += gap;
            emitMissingBefore(rank, true);
            group->emitted = true;
            content += group->elements.join(indent).toUtf8();
            continue;
        }
        content += gap;
        if (rank >= 0) {
            emitMissingBefore(rank, true);
        }
        content += doc.mid(child.start, child.end - child.start);
    }
    if (children.isEmpty()) {
        QStringList all;
        for (Group &group : groups) {
            if (group.touch) {
                all << group.elements;
            }
        }
        content += all.join(QString()).toUtf8();
        content += oldContent;
    } else {
        emitMissingBefore(1000, false);
        content += doc.mid(previousEnd, contentEnd - previousEnd);
    }

    const QByteArray openTag = selfClosing
        ? doc.mid(openStart, openEnd - openStart).chopped(1).trimmed() + ">"  // drop the '/'
        : doc.mid(openStart, contentStart - openStart);
    const QByteArray closeTag = selfClosing ? "</" + qualified + ">" : doc.mid(contentEnd, closeEnd - contentEnd);
    const QByteArray newTitleInfo = openTag + content + closeTag;
    const QByteArray oldTitleInfo = doc.mid(openStart, (selfClosing ? openEnd + 1 : closeEnd) - openStart);
    if (!wellFormedFragment(newTitleInfo) && wellFormedFragment(oldTitleInfo)) {
        setError(error, QStringLiteral("FB2: rewritten <title-info> is not well-formed"));
        return {};
    }

    QByteArray output;
    output.reserve(doc.size() + newTitleInfo.size() - oldTitleInfo.size());
    output += doc.left(openStart);
    output += newTitleInfo;
    output += doc.mid(openStart + oldTitleInfo.size());
    return output;
}

} // namespace BookContent
