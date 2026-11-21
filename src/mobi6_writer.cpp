// MOBI 6 writer — C++ port of calibre's writer2 (calibre/ebooks/mobi/writer2/main.py, serializer.py,
// indexer.py (flat books), resources.py). calibre: Copyright (C) 2011-2012 Kovid Goyal
// <kovid@kovidgoyal.net>, GNU GPL v3. This port is distributed under the GPL as part of libkeeper.

#include "mobi6_writer.h"

#include "mobi_utils.h"

#include <QHash>
#include <QSet>

#include <algorithm>
#include <functional>
#include <optional>

using Ebook::Node;
using namespace Mobi;

namespace {

QString lowerLocal(const QString &name)
{
    const qsizetype colon = name.lastIndexOf(QLatin1Char(':'));
    return (colon >= 0 ? name.mid(colon + 1) : name).toLower();
}

bool isBlockName(const QString &name)
{
    static const QSet<QString> blocks{
        QStringLiteral("p"),       QStringLiteral("div"),     QStringLiteral("h1"),         QStringLiteral("h2"),
        QStringLiteral("h3"),      QStringLiteral("h4"),      QStringLiteral("h5"),         QStringLiteral("h6"),
        QStringLiteral("blockquote"), QStringLiteral("table"), QStringLiteral("ul"),        QStringLiteral("ol"),
        QStringLiteral("li"),      QStringLiteral("dl"),      QStringLiteral("dt"),         QStringLiteral("dd"),
        QStringLiteral("pre"),     QStringLiteral("hr"),      QStringLiteral("section"),    QStringLiteral("article"),
        QStringLiteral("aside"),   QStringLiteral("header"),  QStringLiteral("footer"),     QStringLiteral("nav"),
        QStringLiteral("figure"),  QStringLiteral("figcaption"), QStringLiteral("center"),  QStringLiteral("address"),
        QStringLiteral("body"),    QStringLiteral("main"),    QStringLiteral("tr"),         QStringLiteral("td"),
        QStringLiteral("th"),      QStringLiteral("tbody"),   QStringLiteral("thead"),      QStringLiteral("tfoot"),
        QStringLiteral("caption")};
    return blocks.contains(name);
}

// Inline elements kept as they are (supported by the Mobipocket renderer).
QString inlineTag(const QString &name)
{
    static const QHash<QString, QString> map{
        {QStringLiteral("em"), QStringLiteral("em")},         {QStringLiteral("i"), QStringLiteral("i")},
        {QStringLiteral("cite"), QStringLiteral("i")},        {QStringLiteral("var"), QStringLiteral("i")},
        {QStringLiteral("dfn"), QStringLiteral("i")},         {QStringLiteral("strong"), QStringLiteral("strong")},
        {QStringLiteral("b"), QStringLiteral("b")},           {QStringLiteral("u"), QStringLiteral("u")},
        {QStringLiteral("ins"), QStringLiteral("u")},         {QStringLiteral("del"), QStringLiteral("del")},
        {QStringLiteral("s"), QStringLiteral("s")},           {QStringLiteral("strike"), QStringLiteral("strike")},
        {QStringLiteral("sub"), QStringLiteral("sub")},       {QStringLiteral("sup"), QStringLiteral("sup")},
        {QStringLiteral("code"), QStringLiteral("code")},     {QStringLiteral("tt"), QStringLiteral("tt")},
        {QStringLiteral("kbd"), QStringLiteral("kbd")},       {QStringLiteral("samp"), QStringLiteral("samp")},
        {QStringLiteral("small"), QStringLiteral("small")},   {QStringLiteral("big"), QStringLiteral("big")},
        {QStringLiteral("q"), QStringLiteral("q")}};
    return map.value(name);
}

struct Style {
    QString align;  // "", "center", "right", "left"
    bool italic = false;
    bool bold = false;
    bool noIndent = false;
};

class Mobi6Builder {
public:
    explicit Mobi6Builder(const Ebook::Book &book) : m_book(book) {}
    QByteArray build(QString *error);

private:
    struct SpineItem {
        QString href;
        const Node *root;
    };
    struct IndexEntry {
        qint64 offset;
        qint64 length;
        quint32 label;
        int index;
    };

    void addResources();
    void buildSpine();
    // serializer.py
    void serialize();
    void writeText(const QString &text, bool quote = false);
    bool writeHref(const QString &link, const QString &baseHref);
    void recordId(const Node &node, const QString &href);
    void blocks(const Node &container, const QString &href, const Style &style);
    void block(const Node &node, const QString &href, const Style &style);
    void openParagraph(const Style &style, const QString &tag = QStringLiteral("p"));
    void closeParagraph();
    void inlineContent(const Node &node, const QString &href);
    void inlineElement(const Node &node, const QString &href);
    // indexer.py
    void createIndex();

    const Ebook::Book &m_book;
    QList<QByteArray> m_imageRecords;
    QHash<QString, int> m_imageMap;  // href → 1-based record index (recindex)
    QSet<int> m_imageIndices;
    QSet<int> m_usedImageIndices;
    std::optional<int> m_coverOffset;
    std::optional<int> m_thumbnailOffset;

    QList<SpineItem> m_spine;
    Node m_tocDocument;
    QList<QPair<QString, QString>> m_guide;  // type → href ("text", "toc")

    QByteArray m_buffer;
    QHash<QString, qint64> m_idOffsets;
    QHash<QString, QList<qint64>> m_hrefOffsets;
    QSet<QString> m_spineHrefs;
    qint64 m_bodyStart = 0;
    qint64 m_bodyEnd = 0;
    std::optional<qint64> m_startOffset;
    QString m_startHref;
    bool m_paragraphOpen = false;
    QStringList m_paragraphClose;

    QList<QByteArray> m_indexRecords;
    QList<IndexEntry> m_index;
};

void Mobi6Builder::addResources()
{
    // Resources(process_images=True): images become JPEG (rescale_image) with JFIF headers.
    int index = 1;
    for (const Ebook::Image &image : m_book.images) {
        QByteArray data = image.mimeType == QLatin1String("image/jpeg") ? processJpegForAmazon(image.data)
                                                                         : Ebook::convertToJpeg(image.data, 90);
        if (data.isEmpty()) {
            continue;
        }
        m_imageIndices.insert(int(m_imageRecords.size()));
        m_imageRecords.append(data);
        m_imageMap.insert(image.href, index);
        ++index;
        if (!m_book.coverImageHref.isEmpty() && image.href == m_book.coverImageHref) {
            m_coverOffset = m_imageMap.value(image.href) - 1;
            m_usedImageIndices.insert(*m_coverOffset);
            const QByteArray thumbnail = Ebook::jpegThumbnail(data, 180, 240, 16 * 1024);
            if (!thumbnail.isEmpty()) {
                m_imageIndices.insert(int(m_imageRecords.size()));
                m_imageRecords.append(thumbnail);
                m_thumbnailOffset = index - 1;
                m_usedImageIndices.insert(*m_thumbnailOffset);
                ++index;
            }
        }
    }
}

void tocList(const QList<Ebook::TocEntry> &entries, Node &ul)
{
    for (const Ebook::TocEntry &entry : entries) {
        Node li(QStringLiteral("li"));
        Node a(QStringLiteral("a"));
        a.setAttribute(QStringLiteral("href"), entry.href);
        a.text = entry.title;
        li.children.push_back(std::move(a));
        if (!entry.children.isEmpty()) {
            Node sub(QStringLiteral("ul"));
            tocList(entry.children, sub);
            li.children.push_back(std::move(sub));
        }
        ul.children.push_back(std::move(li));
    }
}

void Mobi6Builder::buildSpine()
{
    for (const Ebook::Document &document : m_book.documents) {
        if (document.isCoverPage && m_coverOffset) {
            continue;  // remove_html_cover()
        }
        m_spine.append({document.href, &document.html});
    }
    if (m_spine.isEmpty() && !m_book.documents.isEmpty()) {
        m_spine.append({m_book.documents.first().href, &m_book.documents.first().html});
    }
    if (!m_spine.isEmpty()) {
        m_guide.append({QStringLiteral("text"), m_spine.first().href});
    }
    int count = 0;
    std::function<void(const QList<Ebook::TocEntry> &)> countEntries = [&](const QList<Ebook::TocEntry> &entries) {
        for (const Ebook::TocEntry &entry : entries) {
            ++count;
            countEntries(entry.children);
        }
    };
    countEntries(m_book.toc);
    if (count > 1) {
        // HTMLTOCAdder (position end). Links in the model are relative to the package root,
        // and so is this document.
        QString href = QStringLiteral("contents.xhtml");
        for (int n = 2; m_book.documentIndex(href) >= 0; ++n) {
            href = QStringLiteral("contents%1.xhtml").arg(n);
        }
        const QString language = iso639_1(m_book.metadata.language);
        const QString title = language == QLatin1String("ru")   ? QStringLiteral("Содержание")
                              : language == QLatin1String("uk") ? QStringLiteral("Зміст")
                              : language == QLatin1String("be") ? QStringLiteral("Змест")
                                                                : QStringLiteral("Table of Contents");
        m_tocDocument = Node(QStringLiteral("html"));
        Node body(QStringLiteral("body"));
        Node h2(QStringLiteral("h2"));
        h2.text = title;
        body.children.push_back(std::move(h2));
        Node ul(QStringLiteral("ul"));
        tocList(m_book.toc, ul);
        body.children.push_back(std::move(ul));
        m_tocDocument.children.push_back(std::move(body));
        m_spine.append({href, &m_tocDocument});
        m_guide.append({QStringLiteral("toc"), href});
    }
    for (const SpineItem &item : m_spine) {
        m_spineHrefs.insert(item.href);
    }
}

void Mobi6Builder::writeText(const QString &text, bool quote)
{
    QString out;
    out.reserve(text.size());
    for (const QChar ch : text) {
        switch (ch.unicode()) {
        case u'&': out += QLatin1String("&amp;"); break;
        case u'<': out += QLatin1String("&lt;"); break;
        case u'>': out += QLatin1String("&gt;"); break;
        case u'"':
            if (quote) {
                out += QLatin1String("&quot;");
            } else {
                out += ch;
            }
            break;
        case 0x00AD: break;  // soft hyphen
        case u'\r': break;
        default: out += ch;
        }
    }
    m_buffer += out.normalized(QString::NormalizationForm_C).toUtf8();
}

bool Mobi6Builder::writeHref(const QString &link, const QString &baseHref)
{
    if (Ebook::isExternalLink(link)) {
        return false;
    }
    const QString target = Ebook::resolveHref(baseHref, link, true);
    if (!m_spineHrefs.contains(target.section(QLatin1Char('#'), 0, 0))) {
        return false;
    }
    m_buffer += "filepos=";
    m_hrefOffsets[target].append(m_buffer.size());
    m_buffer += "0000000000";
    return true;
}

void Mobi6Builder::recordId(const Node &node, const QString &href)
{
    QString id = node.attribute(u"id");
    if (id.isEmpty() && lowerLocal(node.name) == QLatin1String("a")) {
        id = node.attribute(u"name");
    }
    if (!id.isEmpty()) {
        const QString key = href + QLatin1Char('#') + id;
        if (!m_idOffsets.contains(key)) {
            m_idOffsets.insert(key, m_buffer.size());
        }
    }
}

void Mobi6Builder::openParagraph(const Style &style, const QString &tag)
{
    if (m_paragraphOpen) {
        return;
    }
    m_buffer += '<' + tag.toLatin1();
    if (!style.align.isEmpty()) {
        m_buffer += " align=\"" + style.align.toLatin1() + '"';
    }
    if (style.noIndent && tag == QLatin1String("p")) {
        m_buffer += " width=\"0pt\"";
    }
    m_buffer += '>';
    m_paragraphClose.clear();
    if (style.bold) {
        m_buffer += "<b>";
        m_paragraphClose.prepend(QStringLiteral("</b>"));
    }
    if (style.italic) {
        m_buffer += "<i>";
        m_paragraphClose.prepend(QStringLiteral("</i>"));
    }
    m_paragraphClose.append(QStringLiteral("</%1>").arg(tag));
    m_paragraphOpen = true;
}

void Mobi6Builder::closeParagraph()
{
    if (!m_paragraphOpen) {
        return;
    }
    for (const QString &close : std::as_const(m_paragraphClose)) {
        m_buffer += close.toLatin1();
    }
    m_paragraphOpen = false;
}

void Mobi6Builder::inlineElement(const Node &node, const QString &href)
{
    const QString name = lowerLocal(node.name);
    recordId(node, href);
    if (name == QLatin1String("br")) {
        m_buffer += "<br/>";
    } else if (name == QLatin1String("img") || name == QLatin1String("image")) {
        QString source = node.attribute(u"src");
        if (source.isEmpty()) {
            for (const auto &attribute : node.attributes) {
                if (lowerLocal(attribute.first) == QLatin1String("href")) {
                    source = attribute.second;
                }
            }
        }
        const QString resolved = Ebook::resolveHref(href, source);
        const auto it = m_imageMap.constFind(resolved);
        if (it != m_imageMap.constEnd()) {
            m_usedImageIndices.insert(it.value() - 1);
            m_buffer += QStringLiteral("<img recindex=\"%1\"/>").arg(it.value(), 5, 10, QLatin1Char('0')).toLatin1();
        }
    } else if (name == QLatin1String("a")) {
        m_buffer += "<a";
        const QString link = node.attribute(u"href");
        if (!link.isEmpty()) {
            m_buffer += ' ';
            if (!writeHref(link, href)) {
                if (Ebook::isExternalLink(link)) {
                    m_buffer += "href=\"";
                    writeText(link, true);
                    m_buffer += '"';
                } else {
                    m_buffer.chop(1);
                }
            }
        }
        m_buffer += '>';
        inlineContent(node, href);
        m_buffer += "</a>";
    } else if (name == QLatin1String("svg") || name == QLatin1String("script") || name == QLatin1String("style")
               || name == QLatin1String("head")) {
        // not rendered
    } else {
        const QString tag = inlineTag(name);
        if (!tag.isEmpty()) {
            m_buffer += '<' + tag.toLatin1() + '>';
        }
        inlineContent(node, href);
        if (!tag.isEmpty()) {
            m_buffer += "</" + tag.toLatin1() + '>';
        }
    }
}

void Mobi6Builder::inlineContent(const Node &node, const QString &href)
{
    writeText(node.text);
    for (const Node &child : node.children) {
        if (isBlockName(lowerLocal(child.name))) {
            // A block inside inline content: keep its text on a new line.
            m_buffer += "<br/>";
            inlineContent(child, href);
        } else {
            inlineElement(child, href);
        }
        writeText(child.tail);
    }
}

Style styleFor(const Node &node, const Style &inherited)
{
    Style style = inherited;
    const QString name = lowerLocal(node.name);
    const QStringList classes = node.attribute(u"class").split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const auto has = [&](const char *c) { return classes.contains(QLatin1String(c)); };
    if (name.size() == 2 && name.at(0) == QLatin1Char('h') && name.at(1).isDigit()) {
        style.align = QStringLiteral("center");
    }
    if (has("subtitle")) {
        style.align = QStringLiteral("center");
        style.bold = true;
    } else if (has("text-author")) {
        style.align = QStringLiteral("right");
        style.italic = true;
        style.bold = true;
    } else if (has("date")) {
        style.align = QStringLiteral("right");
        style.italic = true;
    } else if (has("v")) {
        style.noIndent = true;
        style.align = QStringLiteral("left");
    } else if (has("inner-title") || has("note-title")) {
        style.bold = true;
        style.noIndent = true;
    } else if (has("book-author")) {
        style.align = QStringLiteral("center");
    } else if (has("book-series") || has("image-title")) {
        style.align = QStringLiteral("center");
        style.italic = true;
    } else if (has("epigraph") || has("annotation")) {
        style.italic = true;
    } else if (has("image") || has("cover")) {
        style.align = QStringLiteral("center");
    }
    const QString align = node.attribute(u"align").toLower();
    if (align == QLatin1String("center") || align == QLatin1String("right") || align == QLatin1String("left")) {
        style.align = align;
    }
    if (name == QLatin1String("center")) {
        style.align = QStringLiteral("center");
    }
    return style;
}

void Mobi6Builder::block(const Node &node, const QString &href, const Style &inherited)
{
    const QString name = lowerLocal(node.name);
    const Style style = styleFor(node, inherited);
    const QStringList classes = node.attribute(u"class").split(QLatin1Char(' '), Qt::SkipEmptyParts);
    closeParagraph();
    recordId(node, href);
    if (name == QLatin1String("p") || name == QLatin1String("dt") || name == QLatin1String("dd")
        || name == QLatin1String("figcaption") || name == QLatin1String("caption") || name == QLatin1String("address")) {
        bool hasBlocks = false;
        for (const Node &child : node.children) {
            hasBlocks = hasBlocks || isBlockName(lowerLocal(child.name));
        }
        if (hasBlocks) {
            blocks(node, href, style);
            return;
        }
        openParagraph(style);
        if (classes.contains(QStringLiteral("empty-line")) || (node.children.empty() && node.text.trimmed().isEmpty())) {
            writeText(QString(QChar(0x00A0)));
        } else {
            inlineContent(node, href);
        }
        closeParagraph();
    } else if (name.size() == 2 && name.at(0) == QLatin1Char('h') && name.at(1).isDigit()) {
        const QByteArray tag = name.toLatin1();
        m_buffer += '<' + tag;
        if (!style.align.isEmpty()) {
            m_buffer += " align=\"" + style.align.toLatin1() + '"';
        }
        m_buffer += '>';
        inlineContent(node, href);
        m_buffer += "</" + tag + '>';
    } else if (name == QLatin1String("blockquote") || classes.contains(QStringLiteral("epigraph"))
               || classes.contains(QStringLiteral("annotation")) || classes.contains(QStringLiteral("poem"))
               || classes.contains(QStringLiteral("cite"))) {
        m_buffer += "<blockquote>";
        blocks(node, href, style);
        closeParagraph();
        m_buffer += "</blockquote>";
    } else if (name == QLatin1String("table")) {
        m_buffer += "<table>";
        std::function<void(const Node &)> rows = [&](const Node &parent) {
            for (const Node &row : parent.children) {
                const QString rowName = lowerLocal(row.name);
                if (rowName == QLatin1String("thead") || rowName == QLatin1String("tbody") || rowName == QLatin1String("tfoot")) {
                    rows(row);
                    continue;
                }
                if (rowName != QLatin1String("tr")) {
                    continue;
                }
                recordId(row, href);
                m_buffer += "<tr>";
                for (const Node &cell : row.children) {
                    const QString cellName = lowerLocal(cell.name);
                    if (cellName != QLatin1String("td") && cellName != QLatin1String("th")) {
                        continue;
                    }
                    recordId(cell, href);
                    m_buffer += '<' + cellName.toLatin1();
                    for (const char *attribute : {"colspan", "rowspan"}) {
                        const int value = cell.attribute(QString::fromLatin1(attribute)).toInt();
                        if (value > 1) {
                            m_buffer += QStringLiteral(" %1=\"%2\"").arg(QLatin1String(attribute)).arg(value).toLatin1();
                        }
                    }
                    m_buffer += '>';
                    inlineContent(cell, href);
                    m_buffer += "</" + cellName.toLatin1() + '>';
                }
                m_buffer += "</tr>";
            }
        };
        rows(node);
        m_buffer += "</table>";
    } else if (name == QLatin1String("ul") || name == QLatin1String("ol")) {
        m_buffer += '<' + name.toLatin1() + '>';
        for (const Node &item : node.children) {
            if (lowerLocal(item.name) != QLatin1String("li")) {
                continue;
            }
            recordId(item, href);
            m_buffer += "<li>";
            // Text and inline content first, nested lists after.
            writeText(item.text);
            for (const Node &c : item.children) {
                const QString childName = lowerLocal(c.name);
                if (childName == QLatin1String("ul") || childName == QLatin1String("ol")) {
                    block(c, href, style);
                } else if (isBlockName(childName)) {
                    inlineContent(c, href);
                } else {
                    inlineElement(c, href);
                }
                writeText(c.tail);
            }
            m_buffer += "</li>";
        }
        m_buffer += "</" + name.toLatin1() + '>';
    } else if (name == QLatin1String("pre")) {
        m_buffer += "<pre>";
        inlineContent(node, href);
        m_buffer += "</pre>";
    } else if (name == QLatin1String("hr")) {
        m_buffer += "<hr/>";
    } else {
        // div, section, ... : a container.
        blocks(node, href, style);
        closeParagraph();
        if (classes.contains(QStringLiteral("stanza"))) {
            m_buffer += "<br/>";
        }
    }
}

void Mobi6Builder::blocks(const Node &container, const QString &href, const Style &style)
{
    const auto text = [&](const QString &value) {
        if (value.trimmed().isEmpty()) {
            if (m_paragraphOpen) {
                writeText(value);
            }
            return;
        }
        openParagraph(style);
        writeText(value);
    };
    text(container.text);
    for (const Node &child : container.children) {
        const QString name = lowerLocal(child.name);
        if (isBlockName(name) && name != QLatin1String("td") && name != QLatin1String("th") && name != QLatin1String("tr")) {
            block(child, href, style);
        } else if (name == QLatin1String("img") || name == QLatin1String("image") || name == QLatin1String("svg")) {
            // A picture between blocks gets its own centered paragraph; an inline SVG shows its
            // first <image> (SVG covers).
            const Node *picture = &child;
            if (name == QLatin1String("svg")) {
                std::function<const Node *(const Node &)> findImage = [&](const Node &n) -> const Node * {
                    for (const Node &c : n.children) {
                        if (lowerLocal(c.name) == QLatin1String("image")) {
                            return &c;
                        }
                        if (const Node *found = findImage(c)) {
                            return found;
                        }
                    }
                    return nullptr;
                };
                picture = findImage(child);
            }
            if (picture && !m_paragraphOpen) {
                Style centered = style;
                centered.align = QStringLiteral("center");
                openParagraph(centered);
                inlineElement(*picture, href);
                closeParagraph();
            } else if (picture) {
                inlineElement(*picture, href);
            }
        } else if (name == QLatin1String("br") && !m_paragraphOpen) {
            m_buffer += "<br/>";
        } else if (name == QLatin1String("script") || name == QLatin1String("style")) {
            // skip
        } else {
            openParagraph(style);
            inlineElement(child, href);
        }
        text(child.tail);
    }
}

void Mobi6Builder::serialize()
{
    m_buffer += "<html><head>";
    if (!m_guide.isEmpty()) {
        m_buffer += "<guide>";
        for (const auto &ref : m_guide) {
            const QString title = ref.first == QLatin1String("toc") ? QStringLiteral("Table of Contents") : QStringLiteral("Start");
            m_buffer += "<reference type=\"" + ref.first.toLatin1() + "\" title=\"" + title.toLatin1() + "\" ";
            if (ref.first == QLatin1String("text")) {
                m_startHref = ref.second;
            }
            m_buffer += "filepos=";
            m_hrefOffsets[ref.second].append(m_buffer.size());
            m_buffer += "0000000000";
            m_buffer += " />";  // the space is required
        }
        m_buffer += "</guide>";
    }
    m_buffer += "</head><body>";
    m_bodyStart = m_buffer.size();
    for (const SpineItem &item : m_spine) {
        if (!m_idOffsets.contains(item.href)) {
            m_idOffsets.insert(item.href, m_buffer.size());
        }
        const Node *body = item.root->find(u"body");
        if (body) {
            recordId(*body, item.href);
            blocks(*body, item.href, Style());
            closeParagraph();
        }
        m_buffer += "<mbp:pagebreak/>";
    }
    m_bodyEnd = m_buffer.size();
    m_buffer += "</body></html>";

    // fixup_links()
    for (auto it = m_hrefOffsets.constBegin(); it != m_hrefOffsets.constEnd(); ++it) {
        QString target = it.key();
        if (!m_idOffsets.contains(target)) {
            target = target.section(QLatin1Char('#'), 0, 0);  // link to the top of the document
        }
        if (!m_idOffsets.contains(target)) {
            continue;
        }
        const qint64 offset = m_idOffsets.value(target);
        if (!m_startHref.isEmpty() && it.key() == m_startHref) {
            m_startOffset = offset;
        }
        const QByteArray digits = QStringLiteral("%1").arg(offset, 10, 10, QLatin1Char('0')).toLatin1();
        for (const qint64 position : it.value()) {
            m_buffer.replace(position, 10, digits);
        }
    }
    if (!m_startOffset) {
        m_startOffset = m_bodyStart;
    }
}

QByteArray encodeNumberAsHex(int number)
{
    QByteArray hex = QByteArray::number(number, 16).toUpper();
    if (hex.size() % 2) {
        hex.prepend('0');
    }
    return char(hex.size()) + hex;
}

void Mobi6Builder::createIndex()
{
    // CNCX of the titles, breadth first
    QStringList titles;
    QList<const QList<Ebook::TocEntry> *> level{&m_book.toc};
    while (!level.isEmpty()) {
        QList<const QList<Ebook::TocEntry> *> next;
        for (const auto *entries : level) {
            for (const Ebook::TocEntry &entry : *entries) {
                titles << entry.title;
                next << &entry.children;
            }
        }
        level = next;
    }
    const Cncx cncx(titles);

    // create_book_index(): all levels flattened, in document order
    QSet<qint64> seen;
    std::function<void(const QList<Ebook::TocEntry> &)> walk = [&](const QList<Ebook::TocEntry> &entries) {
        for (const Ebook::TocEntry &entry : entries) {
            const auto it = m_idOffsets.constFind(entry.href);
            if (it != m_idOffsets.constEnd() && !seen.contains(it.value())) {
                seen.insert(it.value());
                m_index.append({it.value(), 0, cncx.offset(entry.title), 0});
            }
            walk(entry.children);
        }
    };
    walk(m_book.toc);
    std::stable_sort(m_index.begin(), m_index.end(), [](const IndexEntry &a, const IndexEntry &b) { return a.offset < b.offset; });
    const auto setLengths = [&] {
        for (int i = 0; i < m_index.size(); ++i) {
            const qint64 next = i + 1 < m_index.size() ? m_index.at(i + 1).offset : m_bodyEnd;
            m_index[i].length = next - m_index.at(i).offset;
        }
    };
    setLengths();
    m_index.erase(std::remove_if(m_index.begin(), m_index.end(), [](const IndexEntry &e) { return e.length <= 0; }), m_index.end());
    setLengths();
    for (int i = 0; i < m_index.size(); ++i) {
        m_index[i].index = i;
    }
    if (m_index.isEmpty()) {
        return;
    }

    // Index record (create_index_record)
    constexpr int kHeaderLength = 192;
    QByteArray entries;
    QByteArray idxt;
    int count = 0;
    for (const IndexEntry &entry : std::as_const(m_index)) {
        QByteArray raw = encodeNumberAsHex(entry.index);
        raw += char(0b1111);  // entry type: tags 1-4 present
        raw += encint(quint64(entry.offset)) + encint(quint64(entry.length)) + encint(entry.label) + encint(0);
        if (kHeaderLength + entries.size() + raw.size() + 4 + 2 * (count + 1) + 8 > 0x10000) {
            break;  // too many TOC entries for one index record: keep the first ones
        }
        idxt += be16(quint32(kHeaderLength + entries.size()));
        entries += raw;
        ++count;
    }
    m_index = m_index.mid(0, count);
    const QByteArray indexBlock = alignBlock(entries);
    const QByteArray idxtBlock = alignBlock(QByteArray("IDXT") + idxt);
    QByteArray record("INDX");
    record += be32(kHeaderLength) + QByteArray(4, '\0') + be32(1) + QByteArray(4, '\0');
    record += be32(quint32(kHeaderLength + indexBlock.size()));
    record += be32(quint32(count));
    record += QByteArray(8, '\xff') + QByteArray(156, '\0');
    record += indexBlock + idxtBlock;

    // Index header (create_header) with the flat-book TAGX
    QByteArray tagx("TAGX");
    QByteArray tags;
    for (const int tag : {1, 2, 3, 4, 0}) {
        tags += char(tag);
        tags += char(tag ? 1 : 0);
        tags += char(tag == 1 ? 1 : tag == 2 ? 2 : tag == 3 ? 4 : tag == 4 ? 8 : 0);
        tags += char(tag ? 0 : 1);
    }
    tagx += be32(quint32(12 + tags.size())) + be32(1) + tags;
    QByteArray header("INDX");
    header += be32(kHeaderLength) + QByteArray(8, '\0') + be32(2);
    const qsizetype idxtOffsetPos = header.size();
    header += be32(0);  // IDXT offset, patched below
    header += be32(1);  // number of index records
    header += be32(65001);
    header += QByteArray(4, '\xff');
    header += be32(quint32(count));
    header += be32(0) + be32(0) + be32(0);
    header += be32(quint32(cncx.records().size()));
    header += QByteArray(124, '\0');
    header += be32(kHeaderLength);
    header += QByteArray(8, '\0');
    header += tagx;
    header += encodeNumberAsHex(m_index.last().index);
    header += be16(quint32(count));
    while (header.size() % 4) {
        header += '\0';
    }
    const qsizetype idxtOffset = header.size();
    header += "IDXT";
    header += be16(quint32(kHeaderLength + tagx.size()));
    header += '\0';
    header.replace(idxtOffsetPos, 4, be32(quint32(idxtOffset)));
    m_indexRecords = {alignBlock(header), record};
    m_indexRecords += cncx.records();
}

QByteArray Mobi6Builder::build(QString *error)
{
    if (m_book.documents.isEmpty()) {
        if (error) {
            *error = QStringLiteral("The book has no documents");
        }
        return {};
    }
    addResources();
    buildSpine();
    serialize();
    const QByteArray &text = m_buffer;

    // generate_text()
    QList<QByteArray> records{QByteArray()};
    qint64 recordsSize = 0;
    const QList<TextRecord> textRecords = splitTextRecords(text);
    for (const TextRecord &record : textRecords) {
        QByteArray data = palmdocCompress(record.data);
        data += record.overlap;
        data.append(char(record.overlap.size()));
        records.append(data);
        recordsSize += data.size();
    }
    const int lastTextRecord = int(textRecords.size());
    int firstNonTextRecord = lastTextRecord + 1;
    if (recordsSize % 4 != 0) {
        records.append(QByteArray(int(recordsSize % 4), '\0'));
        ++firstNonTextRecord;
    }

    // generate_index() + trailing byte sequences (TBS.book_tbs)
    createIndex();
    std::optional<quint32> primaryIndex;
    if (!m_indexRecords.isEmpty()) {
        primaryIndex = quint32(records.size());
        for (int i = 0; i < lastTextRecord; ++i) {
            const qint64 offset = qint64(i) * kRecordSize;
            const qint64 nextOffset = offset + kRecordSize;
            QList<IndexEntry> starts;
            QList<IndexEntry> completes;
            QList<IndexEntry> ends;
            std::optional<IndexEntry> spans;
            for (const IndexEntry &entry : std::as_const(m_index)) {
                const qint64 entryEnd = entry.offset + entry.length;
                if (entry.offset >= nextOffset) {
                    break;
                }
                if (entryEnd <= offset) {
                    continue;
                }
                if (entry.offset >= offset) {
                    (entryEnd <= nextOffset ? completes : starts).append(entry);
                } else if (entryEnd <= nextOffset) {
                    ends.append(entry);
                } else {
                    spans = entry;
                }
            }
            QByteArray tbs;
            if (spans) {
                tbs = encodeTbs(quint64(spans->index), {{0b010, 0}, {0b001, 0}}, 3);
            } else if (!starts.isEmpty() || !completes.isEmpty() || !ends.isEmpty()) {
                if (completes.isEmpty() && ((starts.size() == 1 && ends.isEmpty()) || (ends.size() == 1 && starts.isEmpty()))) {
                    const IndexEntry &node = starts.isEmpty() ? ends.first() : starts.first();
                    tbs = encodeTbs(quint64(node.index), {{0b010, 0}}, 3);
                } else {
                    QList<IndexEntry> nodes = starts + completes + ends;
                    std::stable_sort(nodes.begin(), nodes.end(), [](const IndexEntry &a, const IndexEntry &b) { return a.index < b.index; });
                    tbs = encodeTbs(quint64(nodes.first().index), {{0b010, 0}, {0b100, quint64(nodes.size())}}, 3);
                }
            }
            records[i + 1] += encodeTrailingData(tbs);
        }
        records += m_indexRecords;
    }

    // generate_record0(): resources, FLIS, FCIS, EOF
    ExthOptions exthOptions;
    exthOptions.coverOffset = m_coverOffset;
    exthOptions.thumbnailOffset = m_thumbnailOffset;
    exthOptions.startOffset = m_startOffset;
    exthOptions.kf8UnknownCount = 0;
    exthOptions.kindlegen2 = false;
    const QByteArray exth = buildExth(m_book.metadata, exthOptions);
    std::optional<quint32> firstImageRecord;
    if (!m_imageRecords.isEmpty()) {
        firstImageRecord = quint32(records.size());
        QList<QByteArray> images = m_imageRecords;
        for (const int index : std::as_const(m_imageIndices)) {
            if (!m_usedImageIndices.contains(index)) {
                images[index] = kPlaceholderGif;
            }
        }
        records += images;
    }
    const quint32 lastContentRecord = quint32(records.size() - 1);
    const quint32 flisRecord = quint32(records.size());
    records.append(QByteArray("FLIS\0\0\0\x08\0\x41\0\0\0\0\0\0\xff\xff\xff\xff\0\x01\0\x03\0\0\0\x03\0\0\0\x01", 32)
                   + QByteArray(4, '\xff'));
    const quint32 fcisRecord = quint32(records.size());
    records.append(QByteArray("FCIS\x00\x00\x00\x14\x00\x00\x00\x10\x00\x00\x00\x01\x00\x00\x00\x00", 20) + be32(quint32(text.size()))
                   + QByteArray("\x00\x00\x00\x00\x00\x00\x00\x20\x00\x00\x00\x08\x00\x01\x00\x01\x00\x00\x00\x00", 20));
    records.append(QByteArray("\xe9\x8e\r\n", 4));

    const QByteArray title = m_book.metadata.title.trimmed().normalized(QString::NormalizationForm_C).toUtf8();
    QByteArray r;
    r += be16(2) + be16(0) + be32(quint32(text.size())) + be16(quint32(lastTextRecord)) + be16(kRecordSize) + be16(0) + be16(0);
    r += "MOBI";
    r += be32(0xe8) + be32(2) + be32(65001) + be32(bookUid(m_book.metadata.identifier)) + be32(6);
    r += QByteArray(8, '\xff');
    r += be32(kNull);  // secondary index record
    r += QByteArray(28, '\xff');
    r += be32(quint32(firstNonTextRecord));
    r += be32(quint32(0xe8 + 16 + exth.size())) + be32(quint32(title.size()));
    r += be32(mobiLanguageCode(m_book.metadata.language));
    r += QByteArray(8, '\0');
    r += be32(6) + be32(firstImageRecord.value_or(quint32(records.size())));
    r += QByteArray(16, '\0');
    r += be32(0b1010000);  // EXTH flags
    r += QByteArray(32, '\0');
    r += be32(kNull) + be32(kNull) + be32(0) + be32(0);  // DRM
    r += QByteArray(12, '\0');
    r += be16(1) + be16(lastContentRecord);
    r += QByteArray("\0\0\0\x01", 4);
    r += be32(fcisRecord) + be32(1) + be32(flisRecord) + be32(1);
    r += QByteArray(8, '\0');
    r += be32(kNull) + be32(0) + be32(kNull) + be32(kNull);
    r += be32(primaryIndex ? 0b11 : 0b1);  // extra data: multibyte (+ TBS)
    r += be32(primaryIndex.value_or(kNull));
    r += exth;
    r += title;
    r += QByteArray(8192, '\0');
    records[0] = alignBlock(r);
    return palmDatabase(palmDatabaseName(m_book.metadata.title), QByteArrayLiteral("BOOKMOBI"), records);
}

} // namespace

namespace Mobi6Writer {

QByteArray write(const Ebook::Book &book, QString *error)
{
    Mobi6Builder builder(book);
    return builder.build(error);
}

} // namespace Mobi6Writer
