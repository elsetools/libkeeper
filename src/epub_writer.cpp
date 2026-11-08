#include "epub_writer.h"

#include "zip_reader.h"

#include <QDateTime>
#include <QSet>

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

} // namespace

namespace EpubWriter {

QByteArray documentXhtml(const Ebook::Document &document, const QString &language)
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
    attributes.append({QStringLiteral("lang"), lang});
    attributes.append({QStringLiteral("xml:lang"), lang});
    for (const auto &attribute : html.attributes) {
        if (!attribute.first.startsWith(QLatin1String("xmlns")) && attribute.first != QLatin1String("lang")
            && attribute.first != QLatin1String("xml:lang")) {
            attributes.append(attribute);
        }
    }
    html.attributes = attributes;
    // <head> must exist and contain a <title>.
    if (html.children.empty() || html.children.front().name != QLatin1String("head")) {
        html.children.insert(html.children.begin(), Ebook::Node(QStringLiteral("head")));
    }
    Ebook::Node &head = html.children.front();
    if (!head.find(u"title")) {
        Ebook::Node title(QStringLiteral("title"));
        title.text = document.title;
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
    QString out = QStringLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<!DOCTYPE html>\n");
    Ebook::serialize(html, out, false);
    out += QLatin1Char('\n');
    return out.toUtf8();
}

QByteArray write(const Ebook::Book &book, QString *error)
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
        entries.append({QStringLiteral("OEBPS/") + document.href, documentXhtml(document, language), false});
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
    if (!coverPageHref.isEmpty() || !firstTextHref.isEmpty()) {
        opf += QStringLiteral("  <guide>\n");
        if (!coverPageHref.isEmpty()) {
            opf += QStringLiteral("    <reference type=\"cover\" title=\"Cover\" href=\"%1\"/>\n")
                       .arg(escapeAttribute(Ebook::encodeHref(coverPageHref)));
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
    if (!coverPageHref.isEmpty() || !firstTextHref.isEmpty()) {
        nav += QStringLiteral("<nav epub:type=\"landmarks\" id=\"landmarks\" hidden=\"hidden\">\n<ol>\n");
        if (!coverPageHref.isEmpty()) {
            nav += QStringLiteral("  <li><a epub:type=\"cover\" href=\"%1\">Cover</a></li>\n")
                       .arg(escapeAttribute(Ebook::encodeHref(Ebook::relativeHref(navHref, coverPageHref))));
        }
        if (!firstTextHref.isEmpty()) {
            nav += QStringLiteral("  <li><a epub:type=\"bodymatter\" href=\"%1\">Start</a></li>\n")
                       .arg(escapeAttribute(Ebook::encodeHref(Ebook::relativeHref(navHref, firstTextHref))));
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
                                 "    <meta name=\"dtb:totalPageCount\" content=\"0\"/>\n"
                                 "    <meta name=\"dtb:maxPageNumber\" content=\"0\"/>\n"
                                 "  </head>\n"
                                 "  <docTitle><text>%4</text></docTitle>\n")
                      .arg(escapeAttribute(language), escapeAttribute(identifier))
                      .arg(qMax(1, tocDepth(toc)))
                      .arg(escapeText(title));
    for (const QString &author : meta.authors) {
        ncx += QStringLiteral("  <docAuthor><text>%1</text></docAuthor>\n").arg(escapeText(author.simplified()));
    }
    ncx += QStringLiteral("  <navMap>\n");
    int playOrder = 0;
    ncxPoints(toc, ncxHref, ncx, playOrder, 2);
    ncx += QStringLiteral("  </navMap>\n</ncx>\n");
    entries.append({QStringLiteral("OEBPS/") + ncxHref, ncx.toUtf8(), false});

    QString zipError;
    const QByteArray archive = ZipWriter::archive(entries, &zipError);
    if (archive.isEmpty() && error) {
        *error = zipError.isEmpty() ? QStringLiteral("Cannot write the EPUB archive") : zipError;
    }
    return archive;
}

} // namespace EpubWriter
