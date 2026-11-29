#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QSize>
#include <QString>
#include <QStringList>

#include <vector>

// Intermediate e-book model used by the native converters:
//   FB2 (fb2_to_ebook) / EPUB (epub_reader)  →  Ebook::Book  →  EPUB (epub_writer) / AZW3 (kf8_writer) / MOBI (mobi6_writer)
// Documents are small element trees in the lxml style (text before the first child, tail after
// the element), which is what the KF8 chunker (ported from calibre) works on.
namespace Ebook {

struct Node {
    QString name;  // element name; namespaced attributes keep their prefix ("xml:lang", "epub:type")
    QList<QPair<QString, QString>> attributes;
    QString text;  // text before the first child
    QString tail;  // text after the end tag (inside the parent)
    std::vector<Node> children;

    Node() = default;
    explicit Node(const QString &elementName) : name(elementName) {}

    QString attribute(QStringView attributeName) const;
    bool hasAttribute(QStringView attributeName) const;
    void setAttribute(const QString &attributeName, const QString &value);  // replaces or appends
    bool removeAttribute(QStringView attributeName);
    // Appends a child element and returns it (invalidated by the next append to this node).
    Node &append(const QString &elementName);
    // Appends text after the last child (or to text when there are no children).
    void appendText(const QString &value);
    // All text of the subtree (without this node's tail).
    QString plainText() const;
    // First descendant (or self) with that element name, nullptr when none.
    Node *find(QStringView elementName);
    const Node *find(QStringView elementName) const;
};

// Escaping for XML text / attribute values (also drops characters not allowed in XML 1.0).
QString escapeText(QStringView text);
QString escapeAttribute(QStringView text);
// Serializes a subtree as XHTML: void elements (br, img, hr, ...) self-closed, every other
// element with an end tag. withTail adds the node's tail.
void serialize(const Node &node, QString &out, bool withTail = true);
QString serialized(const Node &node, bool withTail = true);
bool isVoidElement(QStringView name);
// Parses an XML/XHTML document into a tree (local element names; prefixed attributes keep the
// prefix; xmlns declarations dropped). HTML named entities (&nbsp; ...) are understood. On a
// parse error the tree built so far is returned and *error is set. Returns an "html" root
// element only when the document has one; the root may have any name otherwise.
Node parseXml(const QString &xml, QString *error = nullptr);
// Replaces HTML named entities that XML does not know by numeric references and escapes
// stray '&' characters, so that sloppy (X)HTML / FB2 parses as XML.
QString repairXmlEntities(const QString &xml);

struct Document {
    QString href;    // path inside the book, relative to the package root ("ch0001.xhtml")
    QString title;   // <title>
    Node html;       // <html> root with <head> and <body>
    bool isCoverPage = false;  // generated / detected cover page (dropped for Kindle output)
    bool linear = true;
};

struct Image {
    QString href;      // "images/cover.jpg"
    QString mimeType;  // image/jpeg | image/png | image/gif
    QByteArray data;
};

struct Resource {      // other files (fonts, ...) copied as they are
    QString href;
    QString mimeType;
    QByteArray data;
};

struct Stylesheet {
    QString href;  // "style.css"
    QString text;
};

struct TocEntry {
    QString title;
    QString href;  // "ch0002.xhtml#section_3"
    QList<TocEntry> children;
};

struct Metadata {
    QString title;
    QStringList authors;
    // Sort names of `authors`, same order: "Толстой, Лев Николаевич" ("" = unknown). Written as
    // file-as, so readers sort by surname.
    QStringList authorSorts;
    QString language;    // "ru", "en-US", ...
    QString series;
    QString seriesIndex; // "3", "2.5" (empty = none)
    QString annotation;  // plain text; paragraphs separated by '\n'
    QStringList subjects;
    QString identifier;  // unique id (FB2 document id / EPUB dc:identifier); generated when empty
    QString date;        // "2004", "2004-05-01"
    QString publisher;
    QString isbn;
};

struct Book {
    Metadata metadata;
    QList<Document> documents;  // spine order
    QList<Stylesheet> stylesheets;
    QList<Image> images;
    QList<Resource> resources;
    QList<TocEntry> toc;
    QString coverImageHref;  // href of the cover in images (empty = no cover)
    // The book's own HTML table of contents (a document), "" when none: the "toc" landmark /
    // guide reference ("Go to → Contents" on a Kindle).
    QString tocPageHref;
    // Page list: entry title = page number ("12"), href = where the page starts
    // ("ch3.xhtml#lk-page-12"). Written as the EPUB page-list / NCX pageList.
    QList<TocEntry> pages;

    const Image *image(const QString &href) const;
    int documentIndex(const QString &href) const;  // -1 when not a document
};

// Resolves a link found in a document at baseHref ("text/ch1.xhtml") against the package root:
// "../images/a.jpg" → "images/a.jpg". Percent-encoding is decoded. Fragment / query dropped
// unless keepFragment. External links (scheme://, mailto:) are returned unchanged.
QString resolveHref(const QString &baseHref, const QString &link, bool keepFragment = false);
// Relative link from a document at fromHref to target ("ch2.xhtml#x", "../images/a.jpg").
QString relativeHref(const QString &fromHref, const QString &target);
bool isExternalLink(const QString &link);
// Percent-encodes a package path for use in OPF/NCX/XHTML attributes (keeps '/' and '#').
QString encodeHref(const QString &href);

// Image helpers (QImage based). Keeps JPEG/PNG/GIF; anything QImage can read is re-encoded
// as JPEG (transparent pixels on white). Returns false for unreadable data.
bool normalizeImage(QByteArray *data, QString *mimeType);
// Scales the image down to fit width x height (aspect kept) and re-encodes it as JPEG, lowering
// the quality until it fits maxBytes (0 = no limit). Empty on failure.
QByteArray jpegThumbnail(const QByteArray &data, int width, int height, int maxBytes);
// Re-encodes any readable image as JPEG (transparent pixels on white). Empty on failure.
QByteArray convertToJpeg(const QByteArray &data, int quality = 90);
// Image size in pixels without decoding the whole image (invalid size when unknown).
QSize imageSize(const QByteArray &data);

// A new random "urn:uuid:..." identifier.
QString newUuidUrn();
// Text of a TOC entry / heading: whitespace collapsed.
QString collapseWhitespace(const QString &text);

} // namespace Ebook
