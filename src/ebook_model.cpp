#include "ebook_model.h"

#include "book_content.h"

#include <QBuffer>
#include <QDir>
#include <QHash>
#include <QImage>
#include <QImageReader>
#include <QImageWriter>
#include <QRegularExpression>
#include <QUrl>
#include <QUuid>
#include <QXmlStreamReader>

namespace Ebook {

namespace {

bool isXmlChar(char16_t c)
{
    return c == 0x9 || c == 0xA || c == 0xD || (c >= 0x20 && c != 0xFFFE && c != 0xFFFF);
}

template <bool Attribute>
QString escapeImpl(QStringView text)
{
    QString out;
    out.reserve(text.size() + 16);
    for (const QChar ch : text) {
        const char16_t c = ch.unicode();
        switch (c) {
        case u'&': out += QLatin1String("&amp;"); break;
        case u'<': out += QLatin1String("&lt;"); break;
        case u'>': out += QLatin1String("&gt;"); break;
        case u'"':
            if (Attribute) {
                out += QLatin1String("&quot;");
            } else {
                out += ch;
            }
            break;
        case u'\r': break;
        case u'\n':
        case u'\t':
            if (Attribute) {
                out += QLatin1Char(' ');
            } else {
                out += ch;
            }
            break;
        default:
            if (isXmlChar(c)) {
                out += ch;
            }
        }
    }
    return out;
}

const QHash<QString, int> &htmlEntities()
{
    static const QHash<QString, int> entities = {
        {QStringLiteral("nbsp"), 160}, {QStringLiteral("iexcl"), 161}, {QStringLiteral("cent"), 162},
        {QStringLiteral("pound"), 163}, {QStringLiteral("curren"), 164}, {QStringLiteral("yen"), 165},
        {QStringLiteral("brvbar"), 166}, {QStringLiteral("sect"), 167}, {QStringLiteral("uml"), 168},
        {QStringLiteral("copy"), 169}, {QStringLiteral("ordf"), 170}, {QStringLiteral("laquo"), 171},
        {QStringLiteral("not"), 172}, {QStringLiteral("shy"), 173}, {QStringLiteral("reg"), 174},
        {QStringLiteral("macr"), 175}, {QStringLiteral("deg"), 176}, {QStringLiteral("plusmn"), 177},
        {QStringLiteral("sup2"), 178}, {QStringLiteral("sup3"), 179}, {QStringLiteral("acute"), 180},
        {QStringLiteral("micro"), 181}, {QStringLiteral("para"), 182}, {QStringLiteral("middot"), 183},
        {QStringLiteral("cedil"), 184}, {QStringLiteral("sup1"), 185}, {QStringLiteral("ordm"), 186},
        {QStringLiteral("raquo"), 187}, {QStringLiteral("frac14"), 188}, {QStringLiteral("frac12"), 189},
        {QStringLiteral("frac34"), 190}, {QStringLiteral("iquest"), 191}, {QStringLiteral("Agrave"), 192},
        {QStringLiteral("Aacute"), 193}, {QStringLiteral("Acirc"), 194}, {QStringLiteral("Atilde"), 195},
        {QStringLiteral("Auml"), 196}, {QStringLiteral("Aring"), 197}, {QStringLiteral("AElig"), 198},
        {QStringLiteral("Ccedil"), 199}, {QStringLiteral("Egrave"), 200}, {QStringLiteral("Eacute"), 201},
        {QStringLiteral("Ecirc"), 202}, {QStringLiteral("Euml"), 203}, {QStringLiteral("Igrave"), 204},
        {QStringLiteral("Iacute"), 205}, {QStringLiteral("Icirc"), 206}, {QStringLiteral("Iuml"), 207},
        {QStringLiteral("ETH"), 208}, {QStringLiteral("Ntilde"), 209}, {QStringLiteral("Ograve"), 210},
        {QStringLiteral("Oacute"), 211}, {QStringLiteral("Ocirc"), 212}, {QStringLiteral("Otilde"), 213},
        {QStringLiteral("Ouml"), 214}, {QStringLiteral("times"), 215}, {QStringLiteral("Oslash"), 216},
        {QStringLiteral("Ugrave"), 217}, {QStringLiteral("Uacute"), 218}, {QStringLiteral("Ucirc"), 219},
        {QStringLiteral("Uuml"), 220}, {QStringLiteral("Yacute"), 221}, {QStringLiteral("THORN"), 222},
        {QStringLiteral("szlig"), 223}, {QStringLiteral("agrave"), 224}, {QStringLiteral("aacute"), 225},
        {QStringLiteral("acirc"), 226}, {QStringLiteral("atilde"), 227}, {QStringLiteral("auml"), 228},
        {QStringLiteral("aring"), 229}, {QStringLiteral("aelig"), 230}, {QStringLiteral("ccedil"), 231},
        {QStringLiteral("egrave"), 232}, {QStringLiteral("eacute"), 233}, {QStringLiteral("ecirc"), 234},
        {QStringLiteral("euml"), 235}, {QStringLiteral("igrave"), 236}, {QStringLiteral("iacute"), 237},
        {QStringLiteral("icirc"), 238}, {QStringLiteral("iuml"), 239}, {QStringLiteral("eth"), 240},
        {QStringLiteral("ntilde"), 241}, {QStringLiteral("ograve"), 242}, {QStringLiteral("oacute"), 243},
        {QStringLiteral("ocirc"), 244}, {QStringLiteral("otilde"), 245}, {QStringLiteral("ouml"), 246},
        {QStringLiteral("divide"), 247}, {QStringLiteral("oslash"), 248}, {QStringLiteral("ugrave"), 249},
        {QStringLiteral("uacute"), 250}, {QStringLiteral("ucirc"), 251}, {QStringLiteral("uuml"), 252},
        {QStringLiteral("yacute"), 253}, {QStringLiteral("thorn"), 254}, {QStringLiteral("yuml"), 255},
        {QStringLiteral("OElig"), 338}, {QStringLiteral("oelig"), 339}, {QStringLiteral("Scaron"), 352},
        {QStringLiteral("scaron"), 353}, {QStringLiteral("Yuml"), 376}, {QStringLiteral("fnof"), 402},
        {QStringLiteral("circ"), 710}, {QStringLiteral("tilde"), 732}, {QStringLiteral("Alpha"), 913},
        {QStringLiteral("Beta"), 914}, {QStringLiteral("Gamma"), 915}, {QStringLiteral("Delta"), 916},
        {QStringLiteral("Omega"), 937}, {QStringLiteral("alpha"), 945}, {QStringLiteral("beta"), 946},
        {QStringLiteral("gamma"), 947}, {QStringLiteral("delta"), 948}, {QStringLiteral("epsilon"), 949},
        {QStringLiteral("lambda"), 955}, {QStringLiteral("mu"), 956}, {QStringLiteral("pi"), 960},
        {QStringLiteral("sigma"), 963}, {QStringLiteral("omega"), 969}, {QStringLiteral("ensp"), 8194},
        {QStringLiteral("emsp"), 8195}, {QStringLiteral("thinsp"), 8201}, {QStringLiteral("zwnj"), 8204},
        {QStringLiteral("zwj"), 8205}, {QStringLiteral("lrm"), 8206}, {QStringLiteral("rlm"), 8207},
        {QStringLiteral("ndash"), 8211}, {QStringLiteral("mdash"), 8212}, {QStringLiteral("lsquo"), 8216},
        {QStringLiteral("rsquo"), 8217}, {QStringLiteral("sbquo"), 8218}, {QStringLiteral("ldquo"), 8220},
        {QStringLiteral("rdquo"), 8221}, {QStringLiteral("bdquo"), 8222}, {QStringLiteral("dagger"), 8224},
        {QStringLiteral("Dagger"), 8225}, {QStringLiteral("bull"), 8226}, {QStringLiteral("hellip"), 8230},
        {QStringLiteral("permil"), 8240}, {QStringLiteral("prime"), 8242}, {QStringLiteral("Prime"), 8243},
        {QStringLiteral("lsaquo"), 8249}, {QStringLiteral("rsaquo"), 8250}, {QStringLiteral("oline"), 8254},
        {QStringLiteral("frasl"), 8260}, {QStringLiteral("euro"), 8364}, {QStringLiteral("trade"), 8482},
        {QStringLiteral("larr"), 8592}, {QStringLiteral("uarr"), 8593}, {QStringLiteral("rarr"), 8594},
        {QStringLiteral("darr"), 8595}, {QStringLiteral("harr"), 8596}, {QStringLiteral("minus"), 8722},
        {QStringLiteral("infin"), 8734}, {QStringLiteral("ne"), 8800}, {QStringLiteral("le"), 8804},
        {QStringLiteral("ge"), 8805}, {QStringLiteral("loz"), 9674}, {QStringLiteral("spades"), 9824},
        {QStringLiteral("clubs"), 9827}, {QStringLiteral("hearts"), 9829}, {QStringLiteral("diams"), 9830},
        {QStringLiteral("numero"), 8470},
    };
    return entities;
}

QString localPart(QStringView qualified)
{
    const qsizetype colon = qualified.lastIndexOf(QLatin1Char(':'));
    return (colon >= 0 ? qualified.mid(colon + 1) : qualified).toString();
}

QStringList pathSegments(const QString &path)
{
    QStringList segments;
    for (const QString &part : path.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (part == QLatin1String(".")) {
            continue;
        }
        if (part == QLatin1String("..") && !segments.isEmpty() && segments.last() != QLatin1String("..")) {
            segments.removeLast();
            continue;
        }
        segments << part;
    }
    return segments;
}

QString directoryOf(const QString &href)
{
    const qsizetype slash = href.lastIndexOf(QLatin1Char('/'));
    return slash >= 0 ? href.left(slash) : QString();
}

QImage readImage(const QByteArray &data)
{
    QBuffer buffer;
    buffer.setData(data);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setAutoTransform(true);
    return reader.read();
}

QImage onWhite(const QImage &source)
{
    if (!source.hasAlphaChannel()) {
        return source.convertToFormat(QImage::Format_RGB32);
    }
    QImage image = source.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < image.height(); ++y) {
        auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const QRgb pixel = line[x];
            const int alpha = qAlpha(pixel);
            if (alpha == 255) {
                continue;
            }
            const auto blend = [alpha](int c) { return (c * alpha + 255 * (255 - alpha)) / 255; };
            line[x] = qRgb(blend(qRed(pixel)), blend(qGreen(pixel)), blend(qBlue(pixel)));
        }
    }
    return image.convertToFormat(QImage::Format_RGB32);
}

QByteArray encodeJpeg(const QImage &image, int quality)
{
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    QImageWriter writer(&buffer, "jpeg");
    writer.setQuality(quality);
    if (!writer.write(image)) {
        return {};
    }
    return out;
}

} // namespace

QString Node::attribute(QStringView attributeName) const
{
    for (const auto &attribute : attributes) {
        if (attribute.first == attributeName) {
            return attribute.second;
        }
    }
    return {};
}

bool Node::hasAttribute(QStringView attributeName) const
{
    for (const auto &attribute : attributes) {
        if (attribute.first == attributeName) {
            return true;
        }
    }
    return false;
}

void Node::setAttribute(const QString &attributeName, const QString &value)
{
    for (auto &attribute : attributes) {
        if (attribute.first == attributeName) {
            attribute.second = value;
            return;
        }
    }
    attributes.append({attributeName, value});
}

bool Node::removeAttribute(QStringView attributeName)
{
    for (qsizetype i = 0; i < attributes.size(); ++i) {
        if (attributes.at(i).first == attributeName) {
            attributes.removeAt(i);
            return true;
        }
    }
    return false;
}

Node &Node::append(const QString &elementName)
{
    children.emplace_back(elementName);
    return children.back();
}

void Node::appendText(const QString &value)
{
    if (children.empty()) {
        text += value;
    } else {
        children.back().tail += value;
    }
}

QString Node::plainText() const
{
    QString out = text;
    for (const Node &child : children) {
        out += child.plainText();
        out += child.tail;
    }
    return out;
}

Node *Node::find(QStringView elementName)
{
    if (name == elementName) {
        return this;
    }
    for (Node &child : children) {
        if (Node *found = child.find(elementName)) {
            return found;
        }
    }
    return nullptr;
}

const Node *Node::find(QStringView elementName) const
{
    return const_cast<Node *>(this)->find(elementName);
}

QString escapeText(QStringView text)
{
    return escapeImpl<false>(text);
}

QString escapeAttribute(QStringView text)
{
    return escapeImpl<true>(text);
}

bool isVoidElement(QStringView name)
{
    static const QStringList voids{QStringLiteral("br"), QStringLiteral("img"), QStringLiteral("hr"),
                                   QStringLiteral("link"), QStringLiteral("meta"), QStringLiteral("col"),
                                   QStringLiteral("area"), QStringLiteral("base"), QStringLiteral("input"),
                                   QStringLiteral("param"), QStringLiteral("source"), QStringLiteral("wbr")};
    for (const QString &v : voids) {
        if (v == name) {
            return true;
        }
    }
    return false;
}

void serialize(const Node &node, QString &out, bool withTail)
{
    out += QLatin1Char('<');
    out += node.name;
    for (const auto &attribute : node.attributes) {
        out += QLatin1Char(' ');
        out += attribute.first;
        out += QLatin1String("=\"");
        out += escapeAttribute(attribute.second);
        out += QLatin1Char('"');
    }
    if (node.children.empty() && node.text.isEmpty() && isVoidElement(node.name)) {
        out += QLatin1String("/>");
    } else {
        out += QLatin1Char('>');
        out += escapeText(node.text);
        for (const Node &child : node.children) {
            serialize(child, out, true);
        }
        out += QLatin1String("</");
        out += node.name;
        out += QLatin1Char('>');
    }
    if (withTail) {
        out += escapeText(node.tail);
    }
}

QString serialized(const Node &node, bool withTail)
{
    QString out;
    serialize(node, out, withTail);
    return out;
}

QString repairXmlEntities(const QString &xml)
{
    QString out;
    out.reserve(xml.size() + 64);
    const qsizetype size = xml.size();
    const QChar *data = xml.constData();
    for (qsizetype i = 0; i < size; ++i) {
        const QChar ch = data[i];
        const char16_t c = ch.unicode();
        if (c != u'&') {
            if (isXmlChar(c) || ch.isSurrogate()) {
                out += ch;
            }
            continue;
        }
        // Find the reference end.
        qsizetype j = i + 1;
        while (j < size && j - i <= 32 && (data[j].isLetterOrNumber() || data[j] == QLatin1Char('#'))) {
            ++j;
        }
        if (j < size && data[j] == QLatin1Char(';') && j > i + 1) {
            const QString name = xml.mid(i + 1, j - i - 1);
            bool valid = false;
            if (name.startsWith(QLatin1Char('#'))) {
                bool ok = false;
                const uint code = name.startsWith(QLatin1String("#x"), Qt::CaseInsensitive)
                                      ? name.mid(2).toUInt(&ok, 16)
                                      : name.mid(1).toUInt(&ok, 10);
                valid = ok && (code == 0x9 || code == 0xA || code == 0xD || (code >= 0x20 && code <= 0xD7FF)
                               || (code >= 0xE000 && code <= 0xFFFD) || (code >= 0x10000 && code <= 0x10FFFF));
                if (valid) {
                    out += xml.mid(i, j - i + 1);
                } else {
                    out += QLatin1String("&#xFFFD;");
                }
                i = j;
                continue;
            }
            if (name == QLatin1String("amp") || name == QLatin1String("lt") || name == QLatin1String("gt")
                || name == QLatin1String("quot") || name == QLatin1String("apos")) {
                out += xml.mid(i, j - i + 1);
                i = j;
                continue;
            }
            const auto it = htmlEntities().constFind(name);
            if (it != htmlEntities().constEnd()) {
                out += QStringLiteral("&#%1;").arg(it.value());
                i = j;
                continue;
            }
        }
        out += QLatin1String("&amp;");
    }
    return out;
}

Node parseXml(const QString &xml, QString *error)
{
    Node root;
    bool haveRoot = false;
    std::vector<Node *> stack;
    QXmlStreamReader reader(xml);
    reader.setNamespaceProcessing(false);
    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType token = reader.readNext();
        switch (token) {
        case QXmlStreamReader::StartElement: {
            Node *node = nullptr;
            const QString name = localPart(reader.qualifiedName());
            if (stack.empty()) {
                if (haveRoot) {  // second root element: ignore it (and its content) gracefully
                    reader.skipCurrentElement();
                    break;
                }
                haveRoot = true;
                root.name = name;
                node = &root;
            } else {
                node = &stack.back()->append(name);
            }
            for (const QXmlStreamAttribute &attribute : reader.attributes()) {
                const QString qualified = attribute.qualifiedName().toString();
                if (qualified == QLatin1String("xmlns") || qualified.startsWith(QLatin1String("xmlns:"))) {
                    continue;
                }
                node->attributes.append({qualified, attribute.value().toString()});
            }
            stack.push_back(node);
            break;
        }
        case QXmlStreamReader::EndElement:
            if (!stack.empty()) {
                stack.pop_back();
            }
            break;
        case QXmlStreamReader::Characters:
            if (!stack.empty()) {
                stack.back()->appendText(reader.text().toString());
            }
            break;
        default:
            break;
        }
    }
    if (reader.hasError() && error) {
        *error = QStringLiteral("XML error at line %1: %2").arg(reader.lineNumber()).arg(reader.errorString());
    }
    return root;
}

const Image *Book::image(const QString &href) const
{
    for (const Image &img : images) {
        if (img.href == href) {
            return &img;
        }
    }
    return nullptr;
}

int Book::documentIndex(const QString &href) const
{
    for (int i = 0; i < documents.size(); ++i) {
        if (documents.at(i).href == href) {
            return i;
        }
    }
    return -1;
}

bool isExternalLink(const QString &link)
{
    static const QRegularExpression scheme(QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]*:"));
    return scheme.match(link).hasMatch();
}

QString resolveHref(const QString &baseHref, const QString &link, bool keepFragment)
{
    const QString trimmed = link.trimmed();
    if (isExternalLink(trimmed)) {
        return trimmed;
    }
    QString path = trimmed;
    QString fragment;
    const qsizetype hash = path.indexOf(QLatin1Char('#'));
    if (hash >= 0) {
        fragment = path.mid(hash + 1);
        path.truncate(hash);
    }
    const qsizetype query = path.indexOf(QLatin1Char('?'));
    if (query >= 0) {
        path.truncate(query);
    }
    path = QUrl::fromPercentEncoding(path.toUtf8());
    QString resolved;
    if (path.isEmpty()) {
        resolved = baseHref;
    } else if (path.startsWith(QLatin1Char('/'))) {
        resolved = pathSegments(path).join(QLatin1Char('/'));
    } else {
        const QString dir = directoryOf(baseHref);
        resolved = pathSegments(dir.isEmpty() ? path : dir + QLatin1Char('/') + path).join(QLatin1Char('/'));
    }
    if (keepFragment && !fragment.isEmpty()) {
        resolved += QLatin1Char('#') + QUrl::fromPercentEncoding(fragment.toUtf8());
    }
    return resolved;
}

QString relativeHref(const QString &fromHref, const QString &target)
{
    QString path = target;
    QString fragment;
    const qsizetype hash = path.indexOf(QLatin1Char('#'));
    if (hash >= 0) {
        fragment = path.mid(hash);
        path.truncate(hash);
    }
    const QStringList from = pathSegments(directoryOf(fromHref));
    const QStringList to = pathSegments(path);
    qsizetype common = 0;
    while (common < from.size() && common < to.size() - 1 && from.at(common) == to.at(common)) {
        ++common;
    }
    QStringList parts;
    for (qsizetype i = common; i < from.size(); ++i) {
        parts << QStringLiteral("..");
    }
    for (qsizetype i = common; i < to.size(); ++i) {
        parts << to.at(i);
    }
    return parts.join(QLatin1Char('/')) + fragment;
}

QString encodeHref(const QString &href)
{
    QString path = href;
    QString fragment;
    const qsizetype hash = path.indexOf(QLatin1Char('#'));
    if (hash >= 0) {
        fragment = path.mid(hash);
        path.truncate(hash);
    }
    return QString::fromLatin1(QUrl::toPercentEncoding(path, "/!$&'()*+,;=:@")) + fragment;
}

bool normalizeImage(QByteArray *data, QString *mimeType)
{
    const QString sniffed = BookContent::sniffImageMimeType(*data);
    if (sniffed == QLatin1String("image/jpeg") || sniffed == QLatin1String("image/png")
        || sniffed == QLatin1String("image/gif")) {
        *mimeType = sniffed;
        return true;
    }
    if (sniffed == QLatin1String("image/svg+xml")) {
        return false;
    }
    const QImage image = readImage(*data);
    if (image.isNull()) {
        return false;
    }
    const QByteArray jpeg = encodeJpeg(onWhite(image), 90);
    if (jpeg.isEmpty()) {
        return false;
    }
    *data = jpeg;
    *mimeType = QStringLiteral("image/jpeg");
    return true;
}

QByteArray jpegThumbnail(const QByteArray &data, int width, int height, int maxBytes)
{
    QImage image = readImage(data);
    if (image.isNull()) {
        return {};
    }
    if (image.width() > width || image.height() > height) {
        image = image.scaled(width, height, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    image = onWhite(image);
    QByteArray out;
    for (int quality = 90; quality >= 5; quality -= 5) {
        out = encodeJpeg(image, quality);
        if (maxBytes <= 0 || out.size() <= maxBytes) {
            break;
        }
    }
    return out;
}

QByteArray convertToJpeg(const QByteArray &data, int quality)
{
    const QImage image = readImage(data);
    return image.isNull() ? QByteArray() : encodeJpeg(onWhite(image), quality);
}

QSize imageSize(const QByteArray &data)
{
    QBuffer buffer;
    buffer.setData(data);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    return reader.size();
}

QString newUuidUrn()
{
    return QStringLiteral("urn:uuid:") + QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString collapseWhitespace(const QString &text)
{
    return text.simplified();
}

} // namespace Ebook
