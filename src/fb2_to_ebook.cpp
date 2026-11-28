#include "fb2_to_ebook.h"

#include "book_content.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <functional>

using Ebook::Node;

namespace {

// Document size limits (characters of text): a top-level section always starts a new document;
// a nested section starts one when the current document is past the soft limit; any block
// starts one when the document would exceed the hard limit.
constexpr qsizetype kSoftLimit = 40000;
constexpr qsizetype kHardLimit = 100000;

// Attribute by local name ("l:href", "xlink:href" → "href").
QString attr(const Node &node, QStringView name)
{
    for (const auto &attribute : node.attributes) {
        const QString &key = attribute.first;
        if (key == name || (key.endsWith(name) && key.size() > name.size() && key.at(key.size() - name.size() - 1) == QLatin1Char(':'))) {
            return attribute.second;
        }
    }
    return {};
}

const Node *child(const Node &node, QStringView name)
{
    for (const Node &c : node.children) {
        if (c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

QString childText(const Node &node, QStringView name)
{
    const Node *c = child(node, name);
    return c ? c->plainText().simplified() : QString();
}

bool isBlank(const QString &text)
{
    for (const QChar ch : text) {
        if (!ch.isSpace()) {
            return false;
        }
    }
    return true;
}

QString authorName(const Node &author)
{
    QStringList parts;
    for (const char *field : {"first-name", "middle-name", "last-name"}) {
        const QString value = childText(author, QString::fromLatin1(field));
        if (!value.isEmpty()) {
            parts << value;
        }
    }
    if (parts.isEmpty()) {
        const QString nick = childText(author, u"nickname");
        if (!nick.isEmpty()) {
            parts << nick;
        }
    }
    return parts.join(QLatin1Char(' '));
}

// "Surname, First Middle" ("" without a last name).
QString authorSortName(const Node &author)
{
    const QString last = childText(author, u"last-name");
    if (last.isEmpty()) {
        return {};
    }
    QStringList given;
    for (const char *field : {"first-name", "middle-name"}) {
        const QString value = childText(author, QString::fromLatin1(field));
        if (!value.isEmpty()) {
            given << value;
        }
    }
    return given.isEmpty() ? last : last + QStringLiteral(", ") + given.join(QLatin1Char(' '));
}

QString paragraphsText(const Node &node)
{
    QStringList lines;
    std::function<void(const Node &)> walk = [&](const Node &n) {
        static const QSet<QString> blocks{QStringLiteral("p"), QStringLiteral("v"), QStringLiteral("subtitle"),
                                          QStringLiteral("text-author"), QStringLiteral("empty-line")};
        if (blocks.contains(n.name)) {
            const QString line = n.plainText().simplified();
            if (!line.isEmpty()) {
                lines << line;
            }
            return;
        }
        if (!isBlank(n.text)) {
            lines << n.text.simplified();
        }
        for (const Node &c : n.children) {
            walk(c);
            if (!isBlank(c.tail)) {
                lines << c.tail.simplified();
            }
        }
    };
    walk(node);
    return lines.join(QLatin1Char('\n'));
}

int headingLevel(int depth)
{
    return qBound(2, depth + 1, 6);
}

qsizetype estimateSize(const Node &node)
{
    qsizetype size = node.text.size() + node.tail.size() + 24;
    for (const Node &c : node.children) {
        size += estimateSize(c);
    }
    return size;
}

void addTail(Node &node, const QString &tail = QStringLiteral("\n"))
{
    node.tail = tail;
}

class Converter {
public:
    Converter(Ebook::Book *book) : m_book(book) {}

    bool run(const Node &root, QString *error);

private:
    struct Binary {
        QString contentType;
        const Node *node = nullptr;
    };

    // ids / links
    QString htmlId(const QString &fb2Id);
    void setElementId(Node &node, const QString &fb2Id);
    QString newId(const QString &prefix);

    // images
    QString imageHref(const QString &link);

    // output documents
    void startDocument(const QString &kind);
    void flushDocument();
    QString addBlock(Node block, bool forceNewDocument = false, bool softBreak = false);
    void finishLinks();

    // conversion
    void readMetadata(const Node &description);
    void convertMainBody(const Node &body);
    void convertNotesBody(const Node &body, int index);
    void convertSection(const Node &section, int depth, QList<Ebook::TocEntry> *toc);
    void blockContent(const Node &source, Node &out);  // fb2 block children of source → out children
    bool convertBlock(const Node &source, Node &out);   // one fb2 block → appended to out
    void inlineContent(const Node &source, Node &out);  // source.text + inline children → out
    void inlineElement(const Node &source, Node &out);
    Node titleNode(const Node &title, const QString &element, const QString &className);
    Node imageNode(const Node &image, bool block);

    Ebook::Book *m_book;
    QHash<QString, Binary> m_binaries;
    QHash<QString, QString> m_imageHrefs;  // fb2 binary id → image href ("" = unusable)
    QHash<QString, QString> m_idMap;       // fb2 id → html id
    QSet<QString> m_usedHtmlIds;           // html ids reserved by the mapping or generated
    QSet<QString> m_placedHtmlIds;         // html ids set on an element
    QHash<QString, QString> m_noteBackRefs;  // html id of a note → html id of its first reference
    QStringList m_pendingIds;              // section ids waiting for the section's first block
    int m_idCounter = 0;

    QList<Node> m_blocks;  // blocks of the document being built
    qsizetype m_blocksSize = 0;
    QString m_documentKind;
    int m_documentCounter = 0;
    QString m_currentHref;
    bool m_inNotes = false;
};

QString Converter::newId(const QString &prefix)
{
    QString id;
    do {
        id = QStringLiteral("%1%2").arg(prefix).arg(++m_idCounter);
    } while (m_usedHtmlIds.contains(id));
    m_usedHtmlIds.insert(id);
    return id;
}

QString Converter::htmlId(const QString &fb2Id)
{
    const auto it = m_idMap.constFind(fb2Id);
    if (it != m_idMap.constEnd()) {
        return it.value();
    }
    QString id;
    for (const QChar ch : fb2Id) {
        const char16_t c = ch.unicode();
        id += (c < 128 && (ch.isLetterOrNumber() || c == u'_' || c == u'-' || c == u'.')) ? ch : QLatin1Char('_');
    }
    if (id.isEmpty() || !(id.at(0).isLetter() || id.at(0) == QLatin1Char('_')) || id.startsWith(QLatin1String("toc"))
        || id.startsWith(QLatin1String("nref"))) {
        id.prepend(QLatin1String("id_"));
    }
    const QString base = id;
    int n = 1;
    while (m_usedHtmlIds.contains(id)) {
        id = base + QLatin1Char('_') + QString::number(++n);
    }
    m_usedHtmlIds.insert(id);
    m_idMap.insert(fb2Id, id);
    return id;
}

void Converter::setElementId(Node &node, const QString &fb2Id)
{
    const QString trimmed = fb2Id.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    const QString id = htmlId(trimmed);
    if (m_placedHtmlIds.contains(id) || node.hasAttribute(u"id")) {
        return;  // duplicate id in the source: the first element keeps it
    }
    m_placedHtmlIds.insert(id);
    node.setAttribute(QStringLiteral("id"), id);
}

QString Converter::imageHref(const QString &link)
{
    QString id = link.trimmed();
    if (id.startsWith(QLatin1Char('#'))) {
        id.remove(0, 1);
    }
    if (id.isEmpty()) {
        return {};
    }
    const auto known = m_imageHrefs.constFind(id);
    if (known != m_imageHrefs.constEnd()) {
        return known.value();
    }
    QString href;
    const auto binary = m_binaries.constFind(id);
    if (binary != m_binaries.constEnd()) {
        QByteArray data = QByteArray::fromBase64(binary->node->plainText().toLatin1());
        QString mimeType;
        if (!data.isEmpty() && Ebook::normalizeImage(&data, &mimeType)) {
            const QString extension = mimeType == QLatin1String("image/png")   ? QStringLiteral("png")
                                      : mimeType == QLatin1String("image/gif") ? QStringLiteral("gif")
                                                                                 : QStringLiteral("jpg");
            QString base;
            for (const QChar ch : id) {
                base += (ch.unicode() < 128 && (ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('-')))
                            ? ch
                            : QLatin1Char('_');
            }
            const qsizetype dot = id.lastIndexOf(QLatin1Char('.'));
            if (dot > 0) {
                base = base.left(dot);  // "cover.jpg" → "cover"
            }
            if (base.isEmpty()) {
                base = QStringLiteral("image");
            }
            href = QStringLiteral("images/%1.%2").arg(base, extension);
            for (int n = 2; m_book->image(href); ++n) {
                href = QStringLiteral("images/%1_%2.%3").arg(base).arg(n).arg(extension);
            }
            m_book->images.append({href, mimeType, data});
        }
    }
    m_imageHrefs.insert(id, href);
    return href;
}

void Converter::startDocument(const QString &kind)
{
    flushDocument();
    m_documentKind = kind;
    m_currentHref = QStringLiteral("%1%2.xhtml").arg(kind).arg(++m_documentCounter, 4, 10, QLatin1Char('0'));
}

void Converter::flushDocument()
{
    if (m_blocks.isEmpty()) {
        return;
    }
    Ebook::Document document;
    document.href = m_currentHref;
    QString title;
    for (const Node &block : m_blocks) {
        if (block.name.size() == 2 && block.name.at(0) == QLatin1Char('h')) {
            title = block.plainText().simplified();
            break;
        }
    }
    document.title = title.isEmpty() ? m_book->metadata.title : title;
    Node &html = document.html;
    html.name = QStringLiteral("html");
    html.text = QStringLiteral("\n");
    Node head(QStringLiteral("head"));
    head.text = QStringLiteral("\n");
    Node titleElement(QStringLiteral("title"));
    titleElement.text = document.title;
    addTail(titleElement);
    head.children.push_back(titleElement);
    for (const Ebook::Stylesheet &sheet : m_book->stylesheets) {
        Node link(QStringLiteral("link"));
        link.setAttribute(QStringLiteral("rel"), QStringLiteral("stylesheet"));
        link.setAttribute(QStringLiteral("type"), QStringLiteral("text/css"));
        link.setAttribute(QStringLiteral("href"), Ebook::relativeHref(document.href, sheet.href));
        addTail(link);
        head.children.push_back(link);
    }
    addTail(head);
    html.children.push_back(std::move(head));
    Node body(QStringLiteral("body"));
    body.text = QStringLiteral("\n");
    if (m_inNotes) {
        body.setAttribute(QStringLiteral("class"), QStringLiteral("notes"));
    }
    for (Node &block : m_blocks) {
        body.children.push_back(std::move(block));
    }
    addTail(body);
    html.children.push_back(std::move(body));
    m_book->documents.append(std::move(document));
    m_blocks.clear();
    m_blocksSize = 0;
}

QString Converter::addBlock(Node block, bool forceNewDocument, bool softBreak)
{
    const qsizetype size = estimateSize(block);
    if (!m_blocks.isEmpty()
        && (forceNewDocument || (softBreak && m_blocksSize > kSoftLimit) || m_blocksSize + size > kHardLimit)) {
        startDocument(m_documentKind);
    }
    // Ids of sections without a title go on their first block.
    while (!m_pendingIds.isEmpty()) {
        const QString id = m_pendingIds.takeFirst();
        if (!block.hasAttribute(u"id")) {
            block.setAttribute(QStringLiteral("id"), id);
        } else {
            Node anchor(QStringLiteral("div"));
            anchor.setAttribute(QStringLiteral("id"), id);
            addTail(anchor);
            m_blocks.append(std::move(anchor));
        }
    }
    addTail(block);
    m_blocks.append(std::move(block));
    m_blocksSize += size;
    return m_currentHref;
}

void Converter::readMetadata(const Node &description)
{
    Ebook::Metadata &meta = m_book->metadata;
    if (const Node *titleInfo = child(description, u"title-info")) {
        meta.title = childText(*titleInfo, u"book-title");
        for (const Node &c : titleInfo->children) {
            if (c.name == QLatin1String("author")) {
                const QString name = authorName(c);
                if (!name.isEmpty()) {
                    meta.authors << name;
                    meta.authorSorts << authorSortName(c);
                }
            } else if (c.name == QLatin1String("genre")) {
                const QString genre = c.plainText().simplified();
                if (!genre.isEmpty()) {
                    meta.subjects << genre;
                }
            } else if (c.name == QLatin1String("sequence") && meta.series.isEmpty()) {
                meta.series = attr(c, u"name").simplified();
                const QString number = attr(c, u"number").trimmed();
                bool ok = false;
                if (number.toDouble(&ok) > 0 && ok) {
                    meta.seriesIndex = number;
                }
            } else if (c.name == QLatin1String("annotation")) {
                meta.annotation = paragraphsText(c);
            } else if (c.name == QLatin1String("date")) {
                const QString value = attr(c, u"value").trimmed();
                meta.date = value.isEmpty() ? c.plainText().simplified() : value;
            } else if (c.name == QLatin1String("lang")) {
                meta.language = c.plainText().simplified();
            } else if (c.name == QLatin1String("coverpage")) {
                if (const Node *image = child(c, u"image")) {
                    m_book->coverImageHref = imageHref(attr(*image, u"href"));
                }
            }
        }
    }
    if (const Node *documentInfo = child(description, u"document-info")) {
        meta.identifier = childText(*documentInfo, u"id");
    }
    if (const Node *publishInfo = child(description, u"publish-info")) {
        meta.publisher = childText(*publishInfo, u"publisher");
        meta.isbn = childText(*publishInfo, u"isbn");
        if (meta.date.isEmpty()) {
            meta.date = childText(*publishInfo, u"year");
        }
    }
    // Keep only a plausible date ("2004", "2004-05", "2004-05-01").
    static const QRegularExpression dateRe(QStringLiteral("^\\d{4}(-\\d{2}(-\\d{2})?)?$"));
    if (!dateRe.match(meta.date).hasMatch()) {
        static const QRegularExpression yearRe(QStringLiteral("\\b(1\\d{3}|20\\d{2})\\b"));
        const QRegularExpressionMatch match = yearRe.match(meta.date);
        meta.date = match.hasMatch() ? match.captured(1) : QString();
    }
}

Node Converter::imageNode(const Node &image, bool block)
{
    const QString href = imageHref(attr(image, u"href"));
    if (href.isEmpty()) {
        return Node();
    }
    Node img(QStringLiteral("img"));
    img.setAttribute(QStringLiteral("src"), Ebook::relativeHref(m_currentHref, href));
    img.setAttribute(QStringLiteral("alt"), attr(image, u"alt"));
    if (!block) {
        setElementId(img, attr(image, u"id"));
        return img;
    }
    Node div(QStringLiteral("div"));
    div.setAttribute(QStringLiteral("class"), QStringLiteral("image"));
    setElementId(div, attr(image, u"id"));
    div.children.push_back(std::move(img));
    const QString title = attr(image, u"title").simplified();
    if (!title.isEmpty()) {
        Node caption(QStringLiteral("p"));
        caption.setAttribute(QStringLiteral("class"), QStringLiteral("image-title"));
        caption.text = title;
        div.children.push_back(std::move(caption));
    }
    return div;
}

void Converter::inlineElement(const Node &source, Node &out)
{
    static const QHash<QString, QString> simple{
        {QStringLiteral("emphasis"), QStringLiteral("em")}, {QStringLiteral("strong"), QStringLiteral("strong")},
        {QStringLiteral("strikethrough"), QStringLiteral("del")}, {QStringLiteral("sub"), QStringLiteral("sub")},
        {QStringLiteral("sup"), QStringLiteral("sup")}, {QStringLiteral("code"), QStringLiteral("code")},
        {QStringLiteral("u"), QStringLiteral("u")}};
    const QString &name = source.name;
    const auto simpleIt = simple.constFind(name);
    if (simpleIt != simple.constEnd()) {
        Node element(simpleIt.value());
        setElementId(element, attr(source, u"id"));
        inlineContent(source, element);
        out.children.push_back(std::move(element));
    } else if (name == QLatin1String("style")) {
        Node span(QStringLiteral("span"));
        const QString style = attr(source, u"name").simplified();
        if (!style.isEmpty()) {
            span.setAttribute(QStringLiteral("class"), QStringLiteral("style-") + QString(style).replace(QLatin1Char(' '), QLatin1Char('-')));
        }
        inlineContent(source, span);
        out.children.push_back(std::move(span));
    } else if (name == QLatin1String("a")) {
        Node a(QStringLiteral("a"));
        const QString href = attr(source, u"href").trimmed();
        setElementId(a, attr(source, u"id"));
        const bool note = attr(source, u"type") == QLatin1String("note");
        if (href.startsWith(QLatin1Char('#')) && href.size() > 1) {
            a.setAttribute(QStringLiteral("fb2-target"), href.mid(1));
            if (note) {
                a.setAttribute(QStringLiteral("class"), QStringLiteral("noteref"));
                // Pop-up notes (Kindle, Kobo, KOReader, Apple Books): the link is a noteref and
                // the note an <aside> marked as a note.
                a.setAttribute(QStringLiteral("epub:type"), QStringLiteral("noteref"));
                if (!a.hasAttribute(u"id")) {
                    a.setAttribute(QStringLiteral("id"), newId(QStringLiteral("nref")));
                }
                const QString target = htmlId(href.mid(1));
                if (!m_noteBackRefs.contains(target)) {
                    m_noteBackRefs.insert(target, a.attribute(u"id"));
                }
            }
        } else if (Ebook::isExternalLink(href)) {
            a.setAttribute(QStringLiteral("href"), href);
        }
        if (note) {
            Node sup(QStringLiteral("sup"));
            inlineContent(source, sup);
            a.children.push_back(std::move(sup));
        } else {
            inlineContent(source, a);
        }
        out.children.push_back(std::move(a));
    } else if (name == QLatin1String("image")) {
        Node img = imageNode(source, false);
        if (!img.name.isEmpty()) {
            out.children.push_back(std::move(img));
        }
    } else if (name == QLatin1String("empty-line")) {
        out.children.push_back(Node(QStringLiteral("br")));
    } else if (name == QLatin1String("binary")) {
        // never inline
    } else {
        // Unknown or misplaced block element inside a paragraph: keep its text.
        Node span(QStringLiteral("span"));
        setElementId(span, attr(source, u"id"));
        inlineContent(source, span);
        static const QSet<QString> blockLike{QStringLiteral("p"), QStringLiteral("v"), QStringLiteral("subtitle"),
                                             QStringLiteral("text-author"), QStringLiteral("title")};
        if (blockLike.contains(name)) {
            span.tail = QStringLiteral(" ");
            out.appendText(QStringLiteral(" "));
        }
        if (span.attributes.isEmpty()) {
            // unwrap
            out.appendText(span.text);
            for (Node &c : span.children) {
                out.children.push_back(std::move(c));
            }
            out.appendText(span.tail);
        } else {
            out.children.push_back(std::move(span));
        }
    }
    out.appendText(source.tail);
}

void Converter::inlineContent(const Node &source, Node &out)
{
    out.appendText(source.text);
    for (const Node &c : source.children) {
        inlineElement(c, out);
    }
}

Node Converter::titleNode(const Node &title, const QString &element, const QString &className)
{
    Node heading(element);
    if (!className.isEmpty()) {
        heading.setAttribute(QStringLiteral("class"), className);
    }
    bool first = true;
    if (!isBlank(title.text)) {
        heading.appendText(title.text.simplified());
        first = false;
    }
    for (const Node &c : title.children) {
        if (c.name == QLatin1String("empty-line")) {
            continue;
        }
        if (!first) {
            heading.children.push_back(Node(QStringLiteral("br")));
        }
        first = false;
        if (c.name == QLatin1String("p")) {
            Node line(QStringLiteral("span"));
            setElementId(line, attr(c, u"id"));
            inlineContent(c, line);
            line.tail.clear();
            if (line.attributes.isEmpty()) {
                heading.appendText(line.text);
                for (Node &lc : line.children) {
                    heading.children.push_back(std::move(lc));
                }
            } else {
                heading.children.push_back(std::move(line));
            }
        } else {
            Node copy = c;
            copy.tail.clear();
            inlineElement(copy, heading);
        }
        if (!isBlank(c.tail)) {
            heading.appendText(c.tail.simplified());
        }
    }
    // Trim whitespace at both ends of the visible text.
    if (heading.children.empty()) {
        heading.text = heading.text.trimmed();
    }
    return heading;
}

bool Converter::convertBlock(const Node &source, Node &out)
{
    const QString &name = source.name;
    const auto paragraph = [&](const QString &element, const QString &className) {
        Node p(element);
        if (!className.isEmpty()) {
            p.setAttribute(QStringLiteral("class"), className);
        }
        setElementId(p, attr(source, u"id"));
        inlineContent(source, p);
        addTail(p);
        out.children.push_back(std::move(p));
    };
    const auto container = [&](const QString &element, const QString &className) {
        Node div(element);
        div.setAttribute(QStringLiteral("class"), className);
        setElementId(div, attr(source, u"id"));
        div.text = QStringLiteral("\n");
        blockContent(source, div);
        addTail(div);
        out.children.push_back(std::move(div));
    };

    if (name == QLatin1String("p")) {
        paragraph(QStringLiteral("p"), QString());
    } else if (name == QLatin1String("subtitle")) {
        paragraph(QStringLiteral("p"), QStringLiteral("subtitle"));
    } else if (name == QLatin1String("text-author")) {
        paragraph(QStringLiteral("p"), QStringLiteral("text-author"));
    } else if (name == QLatin1String("date")) {
        paragraph(QStringLiteral("p"), QStringLiteral("date"));
    } else if (name == QLatin1String("v")) {
        paragraph(QStringLiteral("p"), QStringLiteral("v"));
    } else if (name == QLatin1String("empty-line")) {
        Node p(QStringLiteral("p"));
        p.setAttribute(QStringLiteral("class"), QStringLiteral("empty-line"));
        p.text = QString(QChar(0x00A0));
        addTail(p);
        out.children.push_back(std::move(p));
    } else if (name == QLatin1String("image")) {
        Node image = imageNode(source, true);
        if (image.name.isEmpty()) {
            return false;
        }
        addTail(image);
        out.children.push_back(std::move(image));
    } else if (name == QLatin1String("epigraph")) {
        container(QStringLiteral("div"), QStringLiteral("epigraph"));
    } else if (name == QLatin1String("cite")) {
        container(QStringLiteral("blockquote"), QStringLiteral("cite"));
    } else if (name == QLatin1String("annotation")) {
        container(QStringLiteral("div"), QStringLiteral("annotation"));
    } else if (name == QLatin1String("poem")) {
        container(QStringLiteral("div"), QStringLiteral("poem"));
    } else if (name == QLatin1String("stanza")) {
        container(QStringLiteral("div"), QStringLiteral("stanza"));
    } else if (name == QLatin1String("title")) {
        // A title inside a poem / stanza / epigraph (section titles are headings).
        Node title = titleNode(source, QStringLiteral("p"), QStringLiteral("inner-title"));
        setElementId(title, attr(source, u"id"));
        addTail(title);
        out.children.push_back(std::move(title));
    } else if (name == QLatin1String("table")) {
        Node table(QStringLiteral("table"));
        setElementId(table, attr(source, u"id"));
        table.text = QStringLiteral("\n");
        for (const Node &row : source.children) {
            if (row.name != QLatin1String("tr")) {
                continue;
            }
            Node tr(QStringLiteral("tr"));
            setElementId(tr, attr(row, u"id"));
            for (const Node &cell : row.children) {
                if (cell.name != QLatin1String("td") && cell.name != QLatin1String("th")) {
                    continue;
                }
                Node td(cell.name);
                setElementId(td, attr(cell, u"id"));
                for (const char *a : {"colspan", "rowspan"}) {
                    const QString value = attr(cell, QString::fromLatin1(a)).trimmed();
                    if (value.toInt() > 1) {
                        td.setAttribute(QLatin1String(a), QString::number(value.toInt()));
                    }
                }
                const QString align = attr(cell, u"align").trimmed().toLower();
                if (align == QLatin1String("left") || align == QLatin1String("right") || align == QLatin1String("center")) {
                    td.setAttribute(QStringLiteral("style"), QStringLiteral("text-align: ") + align);
                }
                inlineContent(cell, td);
                td.tail.clear();
                tr.children.push_back(std::move(td));
            }
            if (!tr.children.empty()) {
                addTail(tr);
                table.children.push_back(std::move(tr));
            }
        }
        if (table.children.empty()) {
            return false;
        }
        addTail(table);
        out.children.push_back(std::move(table));
    } else if (name == QLatin1String("section")) {
        // A section where blocks are expected (e.g. inside a note): flatten it.
        if (const Node *title = child(source, u"title")) {
            Node heading = titleNode(*title, QStringLiteral("p"), QStringLiteral("inner-title"));
            setElementId(heading, attr(source, u"id"));
            addTail(heading);
            out.children.push_back(std::move(heading));
        } else if (!attr(source, u"id").isEmpty()) {
            Node anchor(QStringLiteral("div"));
            setElementId(anchor, attr(source, u"id"));
            addTail(anchor);
            out.children.push_back(std::move(anchor));
        }
        for (const Node &c : source.children) {
            if (c.name != QLatin1String("title")) {
                convertBlock(c, out);
            }
        }
    } else if (name == QLatin1String("binary") || name == QLatin1String("description")) {
        return false;
    } else {
        // Unknown element or inline element where a block is expected.
        static const QSet<QString> inlineNames{QStringLiteral("emphasis"), QStringLiteral("strong"),
                                               QStringLiteral("strikethrough"), QStringLiteral("sub"),
                                               QStringLiteral("sup"), QStringLiteral("code"), QStringLiteral("a"),
                                               QStringLiteral("style")};
        bool hasElements = false;
        for (const Node &c : source.children) {
            hasElements = hasElements || !inlineNames.contains(c.name);
        }
        if (inlineNames.contains(name) || !hasElements) {
            Node p(QStringLiteral("p"));
            Node copy = source;
            copy.tail.clear();
            if (inlineNames.contains(name)) {
                inlineElement(copy, p);
            } else {
                setElementId(p, attr(source, u"id"));
                inlineContent(copy, p);
            }
            if (isBlank(p.plainText()) && p.find(u"img") == nullptr) {
                return false;
            }
            addTail(p);
            out.children.push_back(std::move(p));
        } else {
            blockContent(source, out);
        }
    }
    return true;
}

void Converter::blockContent(const Node &source, Node &out)
{
    const auto looseText = [&](const QString &text) {
        if (!isBlank(text)) {
            Node p(QStringLiteral("p"));
            p.text = text.trimmed();
            addTail(p);
            out.children.push_back(std::move(p));
        }
    };
    looseText(source.text);
    for (const Node &c : source.children) {
        Node copy;  // tails are handled here, not by the block itself
        if (!c.tail.isEmpty()) {
            copy = c;
            copy.tail.clear();
        }
        convertBlock(c.tail.isEmpty() ? c : copy, out);
        looseText(c.tail);
    }
}

void Converter::convertSection(const Node &section, int depth, QList<Ebook::TocEntry> *toc)
{
    const QString sectionId = attr(section, u"id").trimmed();
    const Node *title = child(section, u"title");
    QList<Ebook::TocEntry> *childToc = toc;
    bool first = true;
    if (title && !isBlank(title->plainText())) {
        Node heading = titleNode(*title, QStringLiteral("h%1").arg(headingLevel(depth)), QString());
        if (!sectionId.isEmpty()) {
            setElementId(heading, sectionId);
        }
        if (!heading.hasAttribute(u"id")) {
            heading.setAttribute(QStringLiteral("id"), newId(QStringLiteral("toc")));
        }
        const QString id = heading.attribute(u"id");
        const QString label = heading.plainText().simplified();
        const QString href = addBlock(std::move(heading), depth == 1, depth > 1);
        toc->append({label, href + QLatin1Char('#') + id, {}});
        childToc = &toc->last().children;
        first = false;
    } else if (!sectionId.isEmpty()) {
        const QString id = htmlId(sectionId);
        if (!m_placedHtmlIds.contains(id)) {
            m_placedHtmlIds.insert(id);
            m_pendingIds << id;
        }
    }
    for (const Node &c : section.children) {
        if (&c == title) {
            continue;
        }
        if (c.name == QLatin1String("section")) {
            if (first && depth == 1 && !m_blocks.isEmpty()) {
                startDocument(m_documentKind);
            }
            convertSection(c, depth + 1, childToc);
            first = false;
            continue;
        }
        Node holder;
        Node copy = c;
        copy.tail.clear();
        convertBlock(copy, holder);
        if (!isBlank(c.tail)) {
            Node p(QStringLiteral("p"));
            p.text = c.tail.trimmed();
            holder.children.push_back(std::move(p));
        }
        for (Node &block : holder.children) {
            addBlock(std::move(block), first && depth == 1);
            first = false;
        }
    }
    if (first && depth == 1 && !m_pendingIds.isEmpty()) {
        // An empty untitled section: keep its anchor.
        Node anchor(QStringLiteral("div"));
        addBlock(std::move(anchor), true);
    }
}

void Converter::convertMainBody(const Node &body)
{
    startDocument(QStringLiteral("text"));
    // Title page: the body's own title (or the book title and authors), then everything before
    // the first section (epigraphs, images, loose paragraphs).
    const Ebook::Metadata &meta = m_book->metadata;
    const Node *bodyTitle = child(body, u"title");
    if (bodyTitle && !isBlank(bodyTitle->plainText())) {
        addBlock(titleNode(*bodyTitle, QStringLiteral("h1"), QStringLiteral("book-title")));
    } else {
        if (!meta.authors.isEmpty()) {
            Node authors(QStringLiteral("p"));
            authors.setAttribute(QStringLiteral("class"), QStringLiteral("book-author"));
            authors.text = meta.authors.join(QStringLiteral(", "));
            addBlock(std::move(authors));
        }
        Node title(QStringLiteral("h1"));
        title.setAttribute(QStringLiteral("class"), QStringLiteral("book-title"));
        title.text = meta.title.isEmpty() ? QStringLiteral("Untitled") : meta.title;
        addBlock(std::move(title));
    }
    if (!meta.series.isEmpty()) {
        Node series(QStringLiteral("p"));
        series.setAttribute(QStringLiteral("class"), QStringLiteral("book-series"));
        series.text = meta.seriesIndex.isEmpty() ? meta.series : QStringLiteral("%1 — %2").arg(meta.series, meta.seriesIndex);
        addBlock(std::move(series));
    }
    if (!meta.annotation.isEmpty()) {
        Node annotation(QStringLiteral("div"));
        annotation.setAttribute(QStringLiteral("class"), QStringLiteral("annotation"));
        annotation.text = QStringLiteral("\n");
        for (const QString &line : meta.annotation.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            Node p(QStringLiteral("p"));
            p.text = line;
            addTail(p);
            annotation.children.push_back(std::move(p));
        }
        addBlock(std::move(annotation));
    }
    QList<Ebook::TocEntry> &toc = m_book->toc;
    for (const Node &c : body.children) {
        if (&c == bodyTitle) {
            continue;
        }
        if (c.name == QLatin1String("section")) {
            convertSection(c, 1, &toc);
            continue;
        }
        Node holder;
        Node copy = c;
        copy.tail.clear();
        convertBlock(copy, holder);
        if (!isBlank(c.tail)) {
            Node p(QStringLiteral("p"));
            p.text = c.tail.trimmed();
            holder.children.push_back(std::move(p));
        }
        for (Node &block : holder.children) {
            addBlock(std::move(block));
        }
    }
    flushDocument();
}

void Converter::convertNotesBody(const Node &body, int index)
{
    m_inNotes = true;
    startDocument(index == 0 ? QStringLiteral("notes") : QStringLiteral("notes%1_").arg(index + 1));
    QString heading;
    const Node *bodyTitle = child(body, u"title");
    if (bodyTitle && !isBlank(bodyTitle->plainText())) {
        heading = bodyTitle->plainText().simplified();
    }
    if (heading.isEmpty()) {
        const QString name = attr(body, u"name");
        heading = name == QLatin1String("comments") ? QStringLiteral("Comments")
                                                    : (name.isEmpty() || name == QLatin1String("notes") ? QStringLiteral("Notes") : name);
    }
    Node h1 = bodyTitle && !isBlank(bodyTitle->plainText()) ? titleNode(*bodyTitle, QStringLiteral("h1"), QString())
                                                           : Node(QStringLiteral("h1"));
    if (h1.children.empty() && h1.text.isEmpty()) {
        h1.text = heading;
    }
    h1.setAttribute(QStringLiteral("id"), newId(QStringLiteral("toc")));
    const QString h1Id = h1.attribute(u"id");
    const QString href = addBlock(std::move(h1));
    m_book->toc.append({heading, href + QLatin1Char('#') + h1Id, {}});

    for (const Node &c : body.children) {
        if (&c == bodyTitle) {
            continue;
        }
        if (c.name != QLatin1String("section")) {
            Node holder;
            Node copy = c;
            copy.tail.clear();
            convertBlock(copy, holder);
            for (Node &block : holder.children) {
                addBlock(std::move(block));
            }
            continue;
        }
        // An <aside> that starts with its back link (on the note number) and has none at the end:
        // Send to Kindle shows such notes in pop-ups. "endnote", not "footnote": the notes keep
        // their place at the end of the book (Apple Books hides footnote asides).
        Node note(QStringLiteral("aside"));
        note.setAttribute(QStringLiteral("class"), QStringLiteral("note"));
        note.setAttribute(QStringLiteral("epub:type"), QStringLiteral("endnote"));
        setElementId(note, attr(c, u"id"));
        note.text = QStringLiteral("\n");
        const QString noteId = note.attribute(u"id");
        const Node *title = child(c, u"title");
        if (title && !isBlank(title->plainText())) {
            Node noteTitle = titleNode(*title, QStringLiteral("p"), QStringLiteral("note-title"));
            const QString backRef = m_noteBackRefs.value(noteId);
            if (!backRef.isEmpty()) {
                // The note number links back to the (first) place that references it.
                Node a(QStringLiteral("a"));
                a.setAttribute(QStringLiteral("html-target"), backRef);
                a.text = noteTitle.text;
                for (Node &tc : noteTitle.children) {
                    a.children.push_back(std::move(tc));
                }
                noteTitle.text.clear();
                noteTitle.children.clear();
                noteTitle.children.push_back(std::move(a));
            }
            addTail(noteTitle);
            note.children.push_back(std::move(noteTitle));
        }
        for (const Node &nc : c.children) {
            if (&nc == title) {
                continue;
            }
            Node copy = nc;
            copy.tail.clear();
            convertBlock(copy, note);
        }
        addTail(note);
        addBlock(std::move(note));
    }
    flushDocument();
    m_inNotes = false;
}

void Converter::finishLinks()
{
    // html id → document href
    QHash<QString, QString> location;
    std::function<void(const Node &, const QString &)> collect = [&](const Node &node, const QString &href) {
        const QString id = node.attribute(u"id");
        if (!id.isEmpty() && !location.contains(id)) {
            location.insert(id, href);
        }
        for (const Node &c : node.children) {
            collect(c, href);
        }
    };
    for (const Ebook::Document &document : m_book->documents) {
        collect(document.html, document.href);
    }
    std::function<void(Node &, const QString &)> fix = [&](Node &node, const QString &href) {
        if (node.name == QLatin1String("a")) {
            QString target;
            if (node.hasAttribute(u"fb2-target")) {
                target = m_idMap.value(node.attribute(u"fb2-target"));
                node.removeAttribute(u"fb2-target");
            } else if (node.hasAttribute(u"html-target")) {
                target = node.attribute(u"html-target");
                node.removeAttribute(u"html-target");
            }
            const auto it = location.constFind(target);
            if (!target.isEmpty() && it != location.constEnd()) {
                node.setAttribute(QStringLiteral("href"), (it.value() == href ? QString() : it.value()) + QLatin1Char('#') + target);
            }
        }
        for (Node &c : node.children) {
            fix(c, href);
        }
    };
    for (Ebook::Document &document : m_book->documents) {
        fix(document.html, document.href);
    }
}

bool Converter::run(const Node &root, QString *error)
{
    const Node *description = nullptr;
    QList<const Node *> bodies;
    for (const Node &c : root.children) {
        if (c.name == QLatin1String("description") && !description) {
            description = &c;
        } else if (c.name == QLatin1String("body")) {
            bodies << &c;
        } else if (c.name == QLatin1String("binary")) {
            const QString id = attr(c, u"id").trimmed();
            if (!id.isEmpty() && !m_binaries.contains(id)) {
                m_binaries.insert(id, {attr(c, u"content-type"), &c});
            }
        }
    }
    if (bodies.isEmpty()) {
        if (const Node *body = const_cast<Node &>(root).find(u"body")) {
            bodies << body;
        }
    }
    if (bodies.isEmpty()) {
        if (error) {
            *error = QStringLiteral("Not an FB2 book (no <body>)");
        }
        return false;
    }
    if (description) {
        readMetadata(*description);
    }
    Ebook::Metadata &meta = m_book->metadata;
    if (meta.title.isEmpty()) {
        meta.title = QStringLiteral("Untitled");
    }
    if (meta.identifier.isEmpty()) {
        meta.identifier = Ebook::newUuidUrn();
    }
    m_book->stylesheets.append({QStringLiteral("style.css"), Fb2ToEbook::defaultStylesheet()});

    // Ids are reserved in document order so that links to later elements map consistently.
    convertMainBody(*bodies.first());
    for (int i = 1; i < bodies.size(); ++i) {
        convertNotesBody(*bodies.at(i), i - 1);
    }
    finishLinks();

    if (m_book->toc.isEmpty() && !m_book->documents.isEmpty()) {
        m_book->toc.append({meta.title, m_book->documents.first().href, {}});
    }
    // Cover page first (Kindle writers drop it: the cover is in the EXTH header).
    if (!m_book->coverImageHref.isEmpty()) {
        Ebook::Document cover;
        cover.href = QStringLiteral("cover.xhtml");
        cover.title = QStringLiteral("Cover");
        cover.isCoverPage = true;
        Node &html = cover.html;
        html.name = QStringLiteral("html");
        Node head(QStringLiteral("head"));
        Node title(QStringLiteral("title"));
        title.text = cover.title;
        head.children.push_back(title);
        for (const Ebook::Stylesheet &sheet : m_book->stylesheets) {
            Node link(QStringLiteral("link"));
            link.setAttribute(QStringLiteral("rel"), QStringLiteral("stylesheet"));
            link.setAttribute(QStringLiteral("type"), QStringLiteral("text/css"));
            link.setAttribute(QStringLiteral("href"), sheet.href);
            head.children.push_back(link);
        }
        html.children.push_back(std::move(head));
        Node body(QStringLiteral("body"));
        body.setAttribute(QStringLiteral("class"), QStringLiteral("cover"));
        Node div(QStringLiteral("div"));
        div.setAttribute(QStringLiteral("class"), QStringLiteral("cover"));
        Node img(QStringLiteral("img"));
        img.setAttribute(QStringLiteral("src"), m_book->coverImageHref);
        img.setAttribute(QStringLiteral("alt"), meta.title);
        div.children.push_back(std::move(img));
        body.children.push_back(std::move(div));
        html.children.push_back(std::move(body));
        m_book->documents.prepend(std::move(cover));
    }
    return true;
}

} // namespace

namespace Fb2ToEbook {

QString defaultStylesheet()
{
    return QStringLiteral(
        "body { margin: 0; padding: 0 1%; text-align: justify; }\n"
        "p { margin: 0; text-indent: 1.5em; }\n"
        "h1, h2, h3, h4, h5, h6 { text-align: center; text-indent: 0; font-weight: bold; hyphens: none;"
        " page-break-after: avoid; margin: 1em 0 0.6em 0; }\n"
        "h1 { font-size: 1.6em; } h2 { font-size: 1.4em; } h3 { font-size: 1.25em; }\n"
        "h4 { font-size: 1.15em; } h5 { font-size: 1.05em; } h6 { font-size: 1em; }\n"
        "h1.book-title { margin-top: 2em; }\n"
        "p.book-author { text-align: center; text-indent: 0; font-size: 1.2em; margin-top: 2em; }\n"
        "p.book-series { text-align: center; text-indent: 0; font-style: italic; margin-bottom: 1em; }\n"
        "p.subtitle { text-align: center; text-indent: 0; font-weight: bold; margin: 0.8em 0 0.4em 0;"
        " page-break-after: avoid; }\n"
        "p.inner-title { text-indent: 0; font-weight: bold; margin: 0.5em 0; }\n"
        "p.empty-line { text-indent: 0; margin: 0; }\n"
        "div.epigraph { margin: 0.8em 0 0.8em 30%; font-style: italic; }\n"
        "div.epigraph p { text-indent: 0; }\n"
        "div.annotation { margin: 1em 5%; font-style: italic; }\n"
        "blockquote.cite { margin: 0.6em 5%; }\n"
        "p.text-author { text-align: right; text-indent: 0; font-style: italic; font-weight: bold; margin-bottom: 0.5em; }\n"
        "p.date { text-align: right; text-indent: 0; font-style: italic; }\n"
        "div.poem { margin: 0.8em 0 0.8em 10%; }\n"
        "div.stanza { margin: 0.6em 0; }\n"
        "p.v { text-indent: -1em; margin-left: 1em; text-align: left; }\n"
        "div.image, div.cover { text-align: center; text-indent: 0; margin: 0.5em 0; page-break-inside: avoid; }\n"
        "div.cover { margin: 0; }\n"
        "div.cover img { max-height: 100%; }\n"
        "img { max-width: 100%; }\n"
        "p.image-title { text-align: center; text-indent: 0; font-style: italic; }\n"
        "table { border-collapse: collapse; margin: 0.6em auto; }\n"
        "td, th { border: 1px solid #888; padding: 0.15em 0.4em; text-indent: 0; vertical-align: top; }\n"
        "th { font-weight: bold; }\n"
        "code { font-family: monospace; }\n"
        "a.noteref { text-decoration: none; }\n"
        "a.noteref sup { font-size: 0.75em; line-height: 0; }\n"
        "aside.note { display: block; margin: 0.6em 0; border: none; page-break-inside: auto; }\n"
        "p.note-title { text-indent: 0; font-weight: bold; }\n");
}

bool convert(const QByteArray &fb2, Ebook::Book *book, QString *error)
{
    *book = Ebook::Book();
    QString text = BookContent::decodeXml(fb2);
    if (text.isNull()) {
        text = QString::fromUtf8(fb2);  // unknown encoding name: try UTF-8
    }
    // Drop the XML declaration (the text is already decoded) and repair sloppy entities.
    if (text.startsWith(QLatin1String("<?xml"))) {
        const qsizetype end = text.indexOf(QLatin1String("?>"));
        if (end > 0) {
            text.remove(0, end + 2);
        }
    }
    text = Ebook::repairXmlEntities(text);
    QString parseError;
    const Node root = Ebook::parseXml(text, &parseError);
    Converter converter(book);
    if (!converter.run(root, error)) {
        if (error && !parseError.isEmpty()) {
            *error += QStringLiteral(" (%1)").arg(parseError);
        }
        return false;
    }
    if (error) {
        *error = parseError;  // non-fatal: converted what could be read
    }
    return true;
}

} // namespace Fb2ToEbook
