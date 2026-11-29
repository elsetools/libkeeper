#include "epub_writer.h"

#include "zip_reader.h"

#include <QDateTime>
#include <QSet>

#include <utility>

using Ebook::escapeAttribute;
using Ebook::escapeText;

namespace {

QString languageOrDefault(const QString &language)
{
    const QString trimmed = language.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("und") : trimmed;
}

int tocDepth(const QList<Ebook::TocEntry> &entries)
{
    int depth = 0;
    for (const Ebook::TocEntry &entry : entries) {
        depth = qMax(depth, 1 + tocDepth(entry.children));
    }
    return depth;
}

void navList(const QList<Ebook::TocEntry> &entries, const QString &navHref, QString &out, int level)
{
    const QString indent(level * 2, QLatin1Char(' '));
    out += indent + QStringLiteral("<ol>\n");
    for (const Ebook::TocEntry &entry : entries) {
        const QString title = entry.title.simplified().isEmpty() ? QStringLiteral("-") : entry.title.simplified();
        out += indent + QStringLiteral("  <li><a href=\"%1\">%2</a>")
                            .arg(escapeAttribute(Ebook::encodeHref(Ebook::relativeHref(navHref, entry.href))),
                                 escapeText(title));
        if (!entry.children.isEmpty()) {
            out += QLatin1Char('\n');
            navList(entry.children, navHref, out, level + 2);
            out += indent + QStringLiteral("  ");
        }
        out += QStringLiteral("</li>\n");
    }
    out += indent + QStringLiteral("</ol>\n");
}

void ncxPoints(const QList<Ebook::TocEntry> &entries, const QString &ncxHref, QString &out, int &playOrder, int level)
{
    const QString indent(level * 2, QLatin1Char(' '));
    for (const Ebook::TocEntry &entry : entries) {
        ++playOrder;
        const QString title = entry.title.simplified().isEmpty() ? QStringLiteral("-") : entry.title.simplified();
        out += indent + QStringLiteral("<navPoint id=\"np%1\" playOrder=\"%1\">\n").arg(playOrder);
        out += indent + QStringLiteral("  <navLabel><text>%1</text></navLabel>\n").arg(escapeText(title));
        out += indent + QStringLiteral("  <content src=\"%1\"/>\n")
                            .arg(escapeAttribute(Ebook::encodeHref(Ebook::relativeHref(ncxHref, entry.href))));
        ncxPoints(entry.children, ncxHref, out, playOrder, level + 1);
        out += indent + QStringLiteral("</navPoint>\n");
    }
}

QString uniqueName(const QString &wanted, const QSet<QString> &taken)
{
    QString name = wanted;
    for (int n = 2; taken.contains(name); ++n) {
        const qsizetype dot = wanted.lastIndexOf(QLatin1Char('.'));
        name = wanted.left(dot) + QString::number(n) + wanted.mid(dot);
    }
    return name;
}

QString mediaTypeFor(const QString &href)
{
    const QString lower = href.toLower();
    if (lower.endsWith(QLatin1String(".ttf"))) {
        return QStringLiteral("font/ttf");
    }
    if (lower.endsWith(QLatin1String(".otf"))) {
        return QStringLiteral("font/otf");
    }
    if (lower.endsWith(QLatin1String(".woff"))) {
        return QStringLiteral("font/woff");
    }
    return QStringLiteral("application/octet-stream");
}

// --- Kobo KEPUB markup

struct KoboState {
    int paragraph = 0;
    int segment = 0;
    bool newParagraph = true;  // the next span starts a new paragraph
};

bool isKoboBlock(const QString &name)
{
    static const QSet<QString> blocks{
        QStringLiteral("p"),       QStringLiteral("div"),        QStringLiteral("h1"),      QStringLiteral("h2"),
        QStringLiteral("h3"),      QStringLiteral("h4"),         QStringLiteral("h5"),      QStringLiteral("h6"),
        QStringLiteral("li"),      QStringLiteral("td"),         QStringLiteral("th"),      QStringLiteral("dt"),
        QStringLiteral("dd"),      QStringLiteral("dl"),         QStringLiteral("ol"),      QStringLiteral("ul"),
        QStringLiteral("table"),   QStringLiteral("tr"),         QStringLiteral("thead"),   QStringLiteral("tbody"),
        QStringLiteral("tfoot"),   QStringLiteral("caption"),    QStringLiteral("blockquote"), QStringLiteral("pre"),
        QStringLiteral("figure"),  QStringLiteral("figcaption"), QStringLiteral("section"), QStringLiteral("article"),
        QStringLiteral("aside"),   QStringLiteral("header"),     QStringLiteral("footer"),  QStringLiteral("nav"),
        QStringLiteral("address"), QStringLiteral("center"),     QStringLiteral("main"),    QStringLiteral("hr")};
    return blocks.contains(name);
}

// Subtrees left alone: no text to read there, or spans would break them.
bool isKoboSkipped(const QString &name)
{
    static const QSet<QString> skipped{QStringLiteral("svg"),      QStringLiteral("math"),   QStringLiteral("script"),
                                       QStringLiteral("style"),    QStringLiteral("head"),   QStringLiteral("title"),
                                       QStringLiteral("textarea"), QStringLiteral("object"), QStringLiteral("video"),
                                       QStringLiteral("audio"),    QStringLiteral("iframe")};
    return skipped.contains(name);
}

bool hasKoboSpans(const Ebook::Node &node)
{
    if (node.name == QLatin1String("span")
        && node.attribute(u"class").split(QLatin1Char(' ')).contains(QLatin1String("koboSpan"))) {
        return true;
    }
    for (const Ebook::Node &child : node.children) {
        if (hasKoboSpans(child)) {
            return true;
        }
    }
    return false;
}

bool isSentenceEnd(QChar c)
{
    return c == QLatin1Char('.') || c == QLatin1Char('!') || c == QLatin1Char('?') || c == QChar(0x2026);
}

bool isClosingMark(QChar c)
{
    return c == QLatin1Char('"') || c == QLatin1Char('\'') || c == QLatin1Char(')') || c == QLatin1Char(']')
           || c == QChar(0x201D) || c == QChar(0x2019) || c == QChar(0x00BB);
}

// Splits text into sentences; each piece keeps its trailing whitespace and the pieces concatenate
// back to the text. A sentence ends with . ! ? … (then closing quotes / brackets) followed by
// whitespace or the end of the text, so "3.14" or "e.g.x" stay whole.
QStringList sentences(const QString &text)
{
    QStringList pieces;
    const qsizetype size = text.size();
    qsizetype start = 0;
    qsizetype i = 0;
    while (i < size) {
        if (!isSentenceEnd(text.at(i))) {
            ++i;
            continue;
        }
        while (i < size && isSentenceEnd(text.at(i))) {
            ++i;
        }
        while (i < size && isClosingMark(text.at(i))) {
            ++i;
        }
        if (i < size && !text.at(i).isSpace()) {
            continue;
        }
        while (i < size && text.at(i).isSpace()) {
            ++i;
        }
        pieces << text.mid(start, i - start);
        start = i;
    }
    if (start < size) {
        pieces << text.mid(start);
    }
    return pieces;
}

Ebook::Node koboSpan(KoboState &state)
{
    if (state.newParagraph) {
        ++state.paragraph;
        state.segment = 0;
        state.newParagraph = false;
    }
    ++state.segment;
    Ebook::Node span(QStringLiteral("span"));
    span.attributes = {{QStringLiteral("class"), QStringLiteral("koboSpan")},
                       {QStringLiteral("id"), QStringLiteral("kobo.%1.%2").arg(state.paragraph).arg(state.segment)}};
    return span;
}

// Appends text at the end of the element, sentences wrapped in koboSpans (whitespace left outside).
void appendKoboText(Ebook::Node &element, const QString &text, KoboState &state)
{
    for (const QString &piece : sentences(text)) {
        qsizetype lead = 0;
        while (lead < piece.size() && piece.at(lead).isSpace()) {
            ++lead;
        }
        if (lead > 0) {
            element.appendText(piece.left(lead));
        }
        if (lead == piece.size()) {
            continue;
        }
        Ebook::Node span = koboSpan(state);
        span.text = piece.mid(lead);
        element.children.push_back(std::move(span));
    }
}

// Rebuilds the element's content with koboSpans; inline children keep their place and get the
// spans inside them, so the markup stays properly nested.
void kepubifyElement(Ebook::Node &element, KoboState &state)
{
    const QString text = std::exchange(element.text, QString());
    std::vector<Ebook::Node> children = std::exchange(element.children, {});
    appendKoboText(element, text, state);
    for (Ebook::Node &child : children) {
        const QString tail = std::exchange(child.tail, QString());
        if (child.name == QLatin1String("img")) {
            Ebook::Node span = koboSpan(state);
            span.children.push_back(std::move(child));
            element.children.push_back(std::move(span));
        } else {
            if (!isKoboSkipped(child.name)) {
                const bool block = isKoboBlock(child.name);
                state.newParagraph = state.newParagraph || block;
                kepubifyElement(child, state);
                state.newParagraph = state.newParagraph || block;
            }
            element.children.push_back(std::move(child));
        }
        appendKoboText(element, tail, state);
    }
}

} // namespace

namespace EpubWriter {

void kepubify(Ebook::Node *html)
{
    Ebook::Node *head = nullptr;
    Ebook::Node *body = nullptr;
    for (Ebook::Node &child : html->children) {
        if (child.name == QLatin1String("head") && !head) {
            head = &child;
        } else if (child.name == QLatin1String("body") && !body) {
            body = &child;
        }
    }
    if (!body || hasKoboSpans(*html)) {
        return;  // nothing to do / already a KEPUB
    }
    KoboState state;
    kepubifyElement(*body, state);

    Ebook::Node inner(QStringLiteral("div"));
    inner.setAttribute(QStringLiteral("id"), QStringLiteral("book-inner"));
    inner.text = std::exchange(body->text, QString());
    inner.children = std::exchange(body->children, {});
    Ebook::Node columns(QStringLiteral("div"));
    columns.setAttribute(QStringLiteral("id"), QStringLiteral("book-columns"));
    columns.children.push_back(std::move(inner));
    body->children.push_back(std::move(columns));

    if (head) {
        Ebook::Node &style = head->append(QStringLiteral("style"));
        style.setAttribute(QStringLiteral("type"), QStringLiteral("text/css"));
        style.setAttribute(QStringLiteral("id"), QStringLiteral("kobostylehacks"));
        style.text = QStringLiteral("div#book-inner { margin-top: 0; margin-bottom: 0; }");
    }
}

QByteArray documentXhtml(const Ebook::Document &document, const QString &language, const QString &bookTitle,
                         const Options &options)
{
    Ebook::Node html = document.html;
    html.name = QStringLiteral("html");
    QList<QPair<QString, QString>> attributes{
        {QStringLiteral("xmlns"), QStringLiteral("http://www.w3.org/1999/xhtml")},
        {QStringLiteral("xmlns:epub"), QStringLiteral("http://www.idpf.org/2007/ops")},
        {QStringLiteral("xmlns:xlink"), QStringLiteral("http://www.w3.org/1999/xlink")}};
    QString lang = html.attribute(u"lang");
    if (lang.isEmpty()) {
        lang = html.attribute(u"xml:lang");
    }
    if (lang.isEmpty()) {
        lang = languageOrDefault(language);
    }
    if (!options.noLanguageAttributes) {
        attributes.append({QStringLiteral("lang"), lang});
        attributes.append({QStringLiteral("xml:lang"), lang});
    }
    for (const auto &attribute : html.attributes) {
        if (!attribute.first.startsWith(QLatin1String("xmlns")) && attribute.first != QLatin1String("lang")
            && attribute.first != QLatin1String("xml:lang")) {
            attributes.append(attribute);
        }
    }
    html.attributes = attributes;
    if (options.noLanguageAttributes) {
        for (Ebook::Node &child : html.children) {
            if (child.name == QLatin1String("body")) {
                child.attributes.removeIf([](const QPair<QString, QString> &attribute) {
                    return attribute.first == QLatin1String("lang") || attribute.first == QLatin1String("xml:lang");
                });
            }
        }
    }
    // <head> must exist and contain a <title>.
    if (html.children.empty() || html.children.front().name != QLatin1String("head")) {
        html.children.insert(html.children.begin(), Ebook::Node(QStringLiteral("head")));
    }
    Ebook::Node &head = html.children.front();
    // An empty <title> is invalid: the document's title, else the book's.
    const QString titleText = document.title.simplified().isEmpty() ? bookTitle : document.title;
    if (Ebook::Node *existing = head.find(u"title")) {
        if (existing->plainText().trimmed().isEmpty()) {
            existing->children.clear();
            existing->text = titleText;
        }
    } else {
        Ebook::Node title(QStringLiteral("title"));
        title.text = titleText;
        head.children.insert(head.children.begin(), title);
    }
    bool hasBody = false;
    for (const Ebook::Node &child : html.children) {
        hasBody = hasBody || child.name == QLatin1String("body");
    }
    if (!hasBody) {
        html.children.push_back(Ebook::Node(QStringLiteral("body")));
    }
    html.tail.clear();
    if (options.kobo) {
        kepubify(&html);
    }
    QString out = QStringLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<!DOCTYPE html>\n");
    Ebook::serialize(html, out, false);
    out += QLatin1Char('\n');
    return out.toUtf8();
}

QByteArray write(const Ebook::Book &book, QString *error, const Options &options)
{
    const Ebook::Metadata &meta = book.metadata;
    const QString language = languageOrDefault(meta.language);
    const QString identifier = meta.identifier.trimmed().isEmpty() ? Ebook::newUuidUrn() : meta.identifier.trimmed();
    const QString title = meta.title.trimmed().isEmpty() ? QStringLiteral("Untitled") : meta.title.simplified();

    QSet<QString> taken;
    for (const Ebook::Document &document : book.documents) {
        taken.insert(document.href);
    }
    for (const Ebook::Image &image : book.images) {
        taken.insert(image.href);
    }
    for (const Ebook::Stylesheet &sheet : book.stylesheets) {
        taken.insert(sheet.href);
    }
    for (const Ebook::Resource &resource : book.resources) {
        taken.insert(resource.href);
    }
    const QString navHref = uniqueName(QStringLiteral("nav.xhtml"), taken);
    const QString ncxHref = uniqueName(QStringLiteral("toc.ncx"), taken);

    QList<Ebook::TocEntry> toc = book.toc;
    if (toc.isEmpty() && !book.documents.isEmpty()) {
        const int first = book.documents.size() > 1 && book.documents.first().isCoverPage ? 1 : 0;
        toc.append({title, book.documents.at(first).href, {}});
    }

    QList<ZipWriter::Entry> entries;
    entries.append({QStringLiteral("mimetype"), QByteArray("application/epub+zip"), true});
    entries.append({QStringLiteral("META-INF/container.xml"),
                    QByteArray("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                               "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
                               "  <rootfiles>\n"
                               "    <rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>\n"
                               "  </rootfiles>\n"
                               "</container>\n"),
                    false});

    // --- OPF
    QString opf = QStringLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                                 "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"bookid\" "
                                 "xml:lang=\"%1\">\n"
                                 "  <metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:opf=\"http://www.idpf.org/2007/opf\">\n")
                      .arg(escapeAttribute(language));
    opf += QStringLiteral("    <dc:identifier id=\"bookid\">%1</dc:identifier>\n").arg(escapeText(identifier));
    opf += QStringLiteral("    <dc:title id=\"title\">%1</dc:title>\n").arg(escapeText(title));
    int creator = 0;
    for (const QString &author : meta.authors) {
        if (author.trimmed().isEmpty()) {
            continue;
        }
        ++creator;
        opf += QStringLiteral("    <dc:creator id=\"creator%1\">%2</dc:creator>\n").arg(creator).arg(escapeText(author.simplified()));
        opf += QStringLiteral("    <meta refines=\"#creator%1\" property=\"role\" scheme=\"marc:relators\">aut</meta>\n").arg(creator);
        const qsizetype index = meta.authors.indexOf(author);
        const QString sort = index < meta.authorSorts.size() ? meta.authorSorts.at(index).simplified() : QString();
        if (!sort.isEmpty()) {
            opf += QStringLiteral("    <meta refines=\"#creator%1\" property=\"file-as\">%2</meta>\n").arg(creator).arg(escapeText(sort));
        }
    }
    opf += QStringLiteral("    <dc:language>%1</dc:language>\n").arg(escapeText(language));
    if (!meta.date.isEmpty()) {
        opf += QStringLiteral("    <dc:date>%1</dc:date>\n").arg(escapeText(meta.date));
    }
    if (!meta.annotation.isEmpty()) {
        opf += QStringLiteral("    <dc:description>%1</dc:description>\n").arg(escapeText(meta.annotation));
    }
    for (const QString &subject : meta.subjects) {
        if (!subject.trimmed().isEmpty()) {
            opf += QStringLiteral("    <dc:subject>%1</dc:subject>\n").arg(escapeText(subject.simplified()));
        }
    }
    if (!meta.publisher.isEmpty()) {
        opf += QStringLiteral("    <dc:publisher>%1</dc:publisher>\n").arg(escapeText(meta.publisher));
    }
    if (!meta.isbn.isEmpty()) {
        opf += QStringLiteral("    <dc:identifier id=\"isbn\">urn:isbn:%1</dc:identifier>\n").arg(escapeText(meta.isbn.simplified()));
    }
    opf += QStringLiteral("    <meta property=\"dcterms:modified\">%1</meta>\n")
               .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-ddTHH:mm:ssZ")));
    if (!meta.series.isEmpty()) {
        opf += QStringLiteral("    <meta property=\"belongs-to-collection\" id=\"series\">%1</meta>\n").arg(escapeText(meta.series));
        opf += QStringLiteral("    <meta refines=\"#series\" property=\"collection-type\">series</meta>\n");
        if (!meta.seriesIndex.isEmpty()) {
            opf += QStringLiteral("    <meta refines=\"#series\" property=\"group-position\">%1</meta>\n").arg(escapeText(meta.seriesIndex));
        }
        opf += QStringLiteral("    <meta name=\"calibre:series\" content=\"%1\"/>\n").arg(escapeAttribute(meta.series));
        opf += QStringLiteral("    <meta name=\"calibre:series_index\" content=\"%1\"/>\n")
                   .arg(escapeAttribute(meta.seriesIndex.isEmpty() ? QStringLiteral("1") : meta.seriesIndex));
    }
    const bool hasCover = !book.coverImageHref.isEmpty() && book.image(book.coverImageHref);
    if (hasCover) {
        opf += QStringLiteral("    <meta name=\"cover\" content=\"cover-image\"/>\n");
    }
    opf += QStringLiteral("  </metadata>\n  <manifest>\n");
    opf += QStringLiteral("    <item id=\"nav\" href=\"%1\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>\n")
               .arg(escapeAttribute(Ebook::encodeHref(navHref)));
    opf += QStringLiteral("    <item id=\"ncx\" href=\"%1\" media-type=\"application/x-dtbncx+xml\"/>\n")
               .arg(escapeAttribute(Ebook::encodeHref(ncxHref)));
    QString spine;
    QString coverPageHref;
    QString firstTextHref;
    for (int i = 0; i < book.documents.size(); ++i) {
        const Ebook::Document &document = book.documents.at(i);
        const QString id = QStringLiteral("doc%1").arg(i + 1);
        const bool svg = document.html.find(u"svg") != nullptr;
        opf += QStringLiteral("    <item id=\"%1\" href=\"%2\" media-type=\"application/xhtml+xml\"%3/>\n")
                   .arg(id, escapeAttribute(Ebook::encodeHref(document.href)),
                        svg ? QStringLiteral(" properties=\"svg\"") : QString());
        spine += QStringLiteral("    <itemref idref=\"%1\"%2/>\n").arg(id, document.linear ? QString() : QStringLiteral(" linear=\"no\""));
        if (document.isCoverPage && coverPageHref.isEmpty()) {
            coverPageHref = document.href;
        } else if (firstTextHref.isEmpty()) {
            firstTextHref = document.href;
        }
        entries.append({QStringLiteral("OEBPS/") + document.href, documentXhtml(document, language, title, options), false});
    }
    for (int i = 0; i < book.stylesheets.size(); ++i) {
        const Ebook::Stylesheet &sheet = book.stylesheets.at(i);
        opf += QStringLiteral("    <item id=\"css%1\" href=\"%2\" media-type=\"text/css\"/>\n")
                   .arg(i + 1)
                   .arg(escapeAttribute(Ebook::encodeHref(sheet.href)));
        entries.append({QStringLiteral("OEBPS/") + sheet.href, sheet.text.toUtf8(), false});
    }
    for (int i = 0; i < book.images.size(); ++i) {
        const Ebook::Image &image = book.images.at(i);
        const bool isCover = hasCover && image.href == book.coverImageHref;
        opf += QStringLiteral("    <item id=\"%1\" href=\"%2\" media-type=\"%3\"%4/>\n")
                   .arg(isCover ? QStringLiteral("cover-image") : QStringLiteral("img%1").arg(i + 1),
                        escapeAttribute(Ebook::encodeHref(image.href)), escapeAttribute(image.mimeType),
                        isCover ? QStringLiteral(" properties=\"cover-image\"") : QString());
        // JPEG/PNG/GIF are already compressed: storing them is as small and much faster.
        entries.append({QStringLiteral("OEBPS/") + image.href, image.data, true});
    }
    for (int i = 0; i < book.resources.size(); ++i) {
        const Ebook::Resource &resource = book.resources.at(i);
        opf += QStringLiteral("    <item id=\"res%1\" href=\"%2\" media-type=\"%3\"/>\n")
                   .arg(i + 1)
                   .arg(escapeAttribute(Ebook::encodeHref(resource.href)),
                        escapeAttribute(resource.mimeType.isEmpty() ? mediaTypeFor(resource.href) : resource.mimeType));
        entries.append({QStringLiteral("OEBPS/") + resource.href, resource.data, false});
    }
    opf += QStringLiteral("  </manifest>\n  <spine toc=\"ncx\">\n") + spine + QStringLiteral("  </spine>\n");
    const QString tocPageHref = book.documentIndex(book.tocPageHref) >= 0 ? book.tocPageHref : QString();
    if (!coverPageHref.isEmpty() || !firstTextHref.isEmpty() || !tocPageHref.isEmpty()) {
        opf += QStringLiteral("  <guide>\n");
        if (!coverPageHref.isEmpty()) {
            opf += QStringLiteral("    <reference type=\"cover\" title=\"Cover\" href=\"%1\"/>\n")
                       .arg(escapeAttribute(Ebook::encodeHref(coverPageHref)));
        }
        if (!tocPageHref.isEmpty()) {
            opf += QStringLiteral("    <reference type=\"toc\" title=\"Contents\" href=\"%1\"/>\n")
                       .arg(escapeAttribute(Ebook::encodeHref(tocPageHref)));
        }
        if (!firstTextHref.isEmpty()) {
            opf += QStringLiteral("    <reference type=\"text\" title=\"Start\" href=\"%1\"/>\n")
                       .arg(escapeAttribute(Ebook::encodeHref(firstTextHref)));
        }
        opf += QStringLiteral("  </guide>\n");
    }
    opf += QStringLiteral("</package>\n");
    // The package document goes right after container.xml.
    entries.insert(2, {QStringLiteral("OEBPS/content.opf"), opf.toUtf8(), false});

    // --- nav.xhtml
    QString nav = QStringLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<!DOCTYPE html>\n"
                                 "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\" "
                                 "lang=\"%1\" xml:lang=\"%1\">\n<head>\n<title>%2</title>\n</head>\n<body>\n"
                                 "<nav epub:type=\"toc\" id=\"toc\">\n<h1>%2</h1>\n")
                      .arg(escapeAttribute(language), escapeText(title));
    navList(toc, navHref, nav, 0);
    nav += QStringLiteral("</nav>\n");
    if (!coverPageHref.isEmpty() || !firstTextHref.isEmpty() || !tocPageHref.isEmpty()) {
        nav += QStringLiteral("<nav epub:type=\"landmarks\" id=\"landmarks\" hidden=\"hidden\">\n<ol>\n");
        if (!coverPageHref.isEmpty()) {
            nav += QStringLiteral("  <li><a epub:type=\"cover\" href=\"%1\">Cover</a></li>\n")
                       .arg(escapeAttribute(Ebook::encodeHref(Ebook::relativeHref(navHref, coverPageHref))));
        }
        if (!tocPageHref.isEmpty()) {
            // Kindle's "Go to → Contents" of an EPUB 3 book.
            nav += QStringLiteral("  <li><a epub:type=\"toc\" href=\"%1\">Contents</a></li>\n")
                       .arg(escapeAttribute(Ebook::encodeHref(Ebook::relativeHref(navHref, tocPageHref))));
        }
        if (!firstTextHref.isEmpty()) {
            nav += QStringLiteral("  <li><a epub:type=\"bodymatter\" href=\"%1\">Start</a></li>\n")
                       .arg(escapeAttribute(Ebook::encodeHref(Ebook::relativeHref(navHref, firstTextHref))));
        }
        nav += QStringLiteral("</ol>\n</nav>\n");
    }
    if (!book.pages.isEmpty()) {
        // Kindle ignores `hidden`: display: none too.
        nav += QStringLiteral("<nav epub:type=\"page-list\" id=\"page-list\" hidden=\"hidden\" style=\"display: none\">\n<ol>\n");
        for (const Ebook::TocEntry &page : book.pages) {
            nav += QStringLiteral("  <li><a href=\"%1\">%2</a></li>\n")
                       .arg(escapeAttribute(Ebook::encodeHref(Ebook::relativeHref(navHref, page.href))), escapeText(page.title));
        }
        nav += QStringLiteral("</ol>\n</nav>\n");
    }
    nav += QStringLiteral("</body>\n</html>\n");
    entries.append({QStringLiteral("OEBPS/") + navHref, nav.toUtf8(), false});

    // --- toc.ncx
    QString ncx = QStringLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                                 "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\" xml:lang=\"%1\">\n"
                                 "  <head>\n"
                                 "    <meta name=\"dtb:uid\" content=\"%2\"/>\n"
                                 "    <meta name=\"dtb:depth\" content=\"%3\"/>\n"
                                 "    <meta name=\"dtb:totalPageCount\" content=\"%4\"/>\n"
                                 "    <meta name=\"dtb:maxPageNumber\" content=\"%4\"/>\n"
                                 "  </head>\n"
                                 "  <docTitle><text>%5</text></docTitle>\n")
                      .arg(escapeAttribute(language), escapeAttribute(identifier))
                      .arg(qMax(1, tocDepth(toc)))
                      .arg(book.pages.size())
                      .arg(escapeText(title));
    for (const QString &author : meta.authors) {
        ncx += QStringLiteral("  <docAuthor><text>%1</text></docAuthor>\n").arg(escapeText(author.simplified()));
    }
    ncx += QStringLiteral("  <navMap>\n");
    int playOrder = 0;
    ncxPoints(toc, ncxHref, ncx, playOrder, 2);
    ncx += QStringLiteral("  </navMap>\n");
    if (!book.pages.isEmpty()) {
        ncx += QStringLiteral("  <pageList>\n    <navLabel><text>Pages</text></navLabel>\n");
        for (int i = 0; i < book.pages.size(); ++i) {
            const Ebook::TocEntry &page = book.pages.at(i);
            ncx += QStringLiteral("    <pageTarget id=\"page%1\" type=\"normal\" value=\"%2\" playOrder=\"%3\">"
                                  "<navLabel><text>%4</text></navLabel><content src=\"%5\"/></pageTarget>\n")
                       .arg(i + 1)
                       .arg(page.title.toInt() > 0 ? QString::number(page.title.toInt()) : QString::number(i + 1))
                       .arg(++playOrder)
                       .arg(escapeText(page.title), escapeAttribute(Ebook::encodeHref(Ebook::relativeHref(ncxHref, page.href))));
        }
        ncx += QStringLiteral("  </pageList>\n");
    }
    ncx += QStringLiteral("</ncx>\n");
    entries.append({QStringLiteral("OEBPS/") + ncxHref, ncx.toUtf8(), false});

    QString zipError;
    const QByteArray archive = ZipWriter::archive(entries, &zipError);
    if (archive.isEmpty() && error) {
        *error = zipError.isEmpty() ? QStringLiteral("Cannot write the EPUB archive") : zipError;
    }
    return archive;
}

} // namespace EpubWriter
