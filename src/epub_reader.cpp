#include "epub_reader.h"

#include "book_content.h"
#include "zip_reader.h"

#include <QCryptographicHash>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>

#include <functional>

using Ebook::Node;

namespace {

struct Item {
    QString id;
    QString href;       // relative to the OPF directory (= model href)
    QString zipPath;
    QString mediaType;
    QStringList properties;
};

Node parseMember(ZipReader &zip, const QString &path, QString *error)
{
    QString readError;
    const QByteArray data = zip.read(path, &readError);
    if (data.isEmpty()) {
        if (error) {
            *error = readError;
        }
        return Node();
    }
    QString text = BookContent::decodeXml(data);
    if (text.isNull()) {
        text = QString::fromUtf8(data);
    }
    if (text.startsWith(QLatin1String("<?xml"))) {
        const qsizetype end = text.indexOf(QLatin1String("?>"));
        if (end > 0) {
            text.remove(0, end + 2);
        }
    }
    return Ebook::parseXml(Ebook::repairXmlEntities(text), error);
}

const Node *childNamed(const Node &node, QStringView name)
{
    for (const Node &c : node.children) {
        if (c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

void collectNavList(const Node &ol, const QString &navHref, QList<Ebook::TocEntry> *out)
{
    for (const Node &li : ol.children) {
        if (li.name != QLatin1String("li")) {
            continue;
        }
        Ebook::TocEntry entry;
        for (const Node &c : li.children) {
            if ((c.name == QLatin1String("a") || c.name == QLatin1String("span")) && entry.title.isEmpty()) {
                entry.title = c.plainText().simplified();
                const QString href = c.attribute(u"href");
                if (!href.isEmpty()) {
                    entry.href = Ebook::resolveHref(navHref, href, true);
                }
            } else if (c.name == QLatin1String("ol")) {
                collectNavList(c, navHref, &entry.children);
            }
        }
        if (entry.href.isEmpty() && !entry.children.isEmpty()) {
            entry.href = entry.children.first().href;
        }
        if (!entry.href.isEmpty()) {
            out->append(entry);
        }
    }
}

void collectNcxPoints(const Node &parent, const QString &ncxHref, QList<Ebook::TocEntry> *out)
{
    for (const Node &point : parent.children) {
        if (point.name != QLatin1String("navPoint")) {
            continue;
        }
        Ebook::TocEntry entry;
        if (const Node *label = childNamed(point, u"navLabel")) {
            entry.title = label->plainText().simplified();
        }
        if (const Node *content = childNamed(point, u"content")) {
            entry.href = Ebook::resolveHref(ncxHref, content->attribute(u"src"), true);
        }
        collectNcxPoints(point, ncxHref, &entry.children);
        if (!entry.href.isEmpty()) {
            out->append(entry);
        }
    }
}

QString firstImageSource(const Node &node, const QString &documentHref)
{
    if (node.name == QLatin1String("img")) {
        return Ebook::resolveHref(documentHref, node.attribute(u"src"));
    }
    if (node.name == QLatin1String("image")) {
        for (const auto &attribute : node.attributes) {
            if (attribute.first.endsWith(QLatin1String("href"))) {
                return Ebook::resolveHref(documentHref, attribute.second);
            }
        }
    }
    for (const Node &c : node.children) {
        const QString found = firstImageSource(c, documentHref);
        if (!found.isEmpty()) {
            return found;
        }
    }
    return {};
}

// --- Font obfuscation (META-INF/encryption.xml). Shops scramble embedded fonts so they cannot be
// reused outside the book; readers unscramble them with a key from the book's identifier:
//  * IDPF (http://www.idpf.org/2008/embedding): XOR of the first 1040 bytes with the SHA-1 of
//    the unique identifier (whitespace removed);
//  * Adobe (http://ns.adobe.com/pdf/enc#RC): XOR of the first 1024 bytes with the 16 bytes of
//    the urn:uuid identifier.
// The converted book carries no encryption.xml, so its fonts must be plain.

const QString kIdpfObfuscation = QStringLiteral("http://www.idpf.org/2008/embedding");
const QString kAdobeObfuscation = QStringLiteral("http://ns.adobe.com/pdf/enc#RC");

// Zip path → algorithm of every resource listed in encryption.xml.
QHash<QString, QString> encryptedResources(ZipReader &zip)
{
    QHash<QString, QString> result;
    if (!zip.findEntry(QStringLiteral("META-INF/encryption.xml"))) {
        return result;
    }
    const Node root = parseMember(zip, QStringLiteral("META-INF/encryption.xml"), nullptr);
    std::function<void(const Node &)> walk = [&](const Node &n) {
        if (n.name == QLatin1String("EncryptedData")) {
            const Node *method = n.find(u"EncryptionMethod");
            const Node *reference = n.find(u"CipherReference");
            if (method && reference) {
                const QString uri = QUrl::fromPercentEncoding(reference->attribute(u"URI").toUtf8());
                result.insert(uri.startsWith(QLatin1Char('/')) ? uri.mid(1) : uri, method->attribute(u"Algorithm"));
            }
            return;
        }
        for (const Node &c : n.children) {
            walk(c);
        }
    };
    walk(root);
    return result;
}

bool looksLikeFont(const QByteArray &data)
{
    for (const char *magic : {"\x00\x01\x00\x00", "OTTO", "true", "typ1", "ttcf", "wOFF", "wOF2"}) {
        if (data.startsWith(QByteArray(magic, 4))) {
            return true;
        }
    }
    return false;
}

QByteArray xorPrefix(QByteArray data, const QByteArray &key, qsizetype length)
{
    const qsizetype n = qMin(length, data.size());
    for (qsizetype i = 0; i < n; ++i) {
        data[i] = char(data[i] ^ key[i % key.size()]);
    }
    return data;
}

QByteArray idpfKey(const QString &identifier)
{
    QString id = identifier;
    id.remove(QRegularExpression(QStringLiteral("[ \\t\\r\\n]")));
    return QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha1);
}

QByteArray adobeKey(const QString &identifier)
{
    QString hex = identifier.trimmed().toLower();
    if (hex.startsWith(QLatin1String("urn:uuid:"))) {
        hex = hex.mid(9);
    }
    hex.remove(QLatin1Char('-'));
    if (hex.size() != 32 || hex.contains(QRegularExpression(QStringLiteral("[^0-9a-f]")))) {
        return {};
    }
    return QByteArray::fromHex(hex.toLatin1());
}

// The plain font, or the data unchanged when no identifier gives a font (not a font, or real DRM).
QByteArray deobfuscateFont(const QByteArray &data, const QString &algorithm, const QString &uniqueIdentifier,
                           const QStringList &identifiers)
{
    if (algorithm != kIdpfObfuscation && algorithm != kAdobeObfuscation) {
        return data;  // a cipher (DRM), not obfuscation
    }
    QStringList candidates{uniqueIdentifier};
    candidates += identifiers;
    // The declared algorithm first, then the other one: books get them mixed up.
    const bool idpfFirst = algorithm == kIdpfObfuscation;
    for (int pass = 0; pass < 2; ++pass) {
        const bool idpf = (pass == 0) == idpfFirst;
        for (const QString &identifier : std::as_const(candidates)) {
            if (identifier.trimmed().isEmpty()) {
                continue;
            }
            const QByteArray key = idpf ? idpfKey(identifier) : adobeKey(identifier);
            if (key.isEmpty()) {
                continue;
            }
            const QByteArray plain = xorPrefix(data, key, idpf ? 1040 : 1024);
            if (looksLikeFont(plain)) {
                return plain;
            }
        }
    }
    return data;
}

} // namespace

namespace EpubReader {

bool read(const QByteArray &epub, Ebook::Book *book, QString *error)
{
    *book = Ebook::Book();
    ZipReader zip;
    if (!zip.openData(epub, error)) {
        return false;
    }
    // container.xml → OPF
    QString opfPath;
    {
        const Node container = parseMember(zip, QStringLiteral("META-INF/container.xml"), nullptr);
        std::function<void(const Node &)> find = [&](const Node &n) {
            if (n.name == QLatin1String("rootfile") && opfPath.isEmpty()) {
                opfPath = n.attribute(u"full-path");
            }
            for (const Node &c : n.children) {
                find(c);
            }
        };
        find(container);
        if (opfPath.isEmpty() || !zip.findEntry(opfPath)) {
            opfPath.clear();
            for (const QString &name : zip.entryNames()) {
                if (name.endsWith(QLatin1String(".opf"), Qt::CaseInsensitive)) {
                    opfPath = name;
                    break;
                }
            }
        }
    }
    if (opfPath.isEmpty()) {
        if (error) {
            *error = QStringLiteral("No OPF package document in the EPUB");
        }
        return false;
    }
    const qsizetype slash = opfPath.lastIndexOf(QLatin1Char('/'));
    const QString opfDir = slash >= 0 ? opfPath.left(slash + 1) : QString();
    const QString opfName = opfPath.mid(slash + 1);
    QString opfError;
    const Node package = parseMember(zip, opfPath, &opfError);
    if (package.name != QLatin1String("package")) {
        if (error) {
            *error = QStringLiteral("Cannot read %1 %2").arg(opfPath, opfError);
        }
        return false;
    }

    // --- metadata
    Ebook::Metadata &meta = book->metadata;
    const QString uniqueId = package.attribute(u"unique-identifier");
    QString coverId;
    QString collectionId;
    QString uniqueIdentifier;
    QStringList identifiers;
    QHash<QString, QHash<QString, QString>> refines;  // id → property → value
    QStringList creatorIds;
    if (const Node *metadata = childNamed(package, u"metadata")) {
        std::function<void(const Node &)> walk = [&](const Node &parent) {
            for (const Node &c : parent.children) {
                const QString value = c.plainText().simplified();
                if (c.name == QLatin1String("dc-metadata") || c.name == QLatin1String("x-metadata")) {
                    walk(c);  // OPF 2.0 legacy grouping
                } else if (c.name == QLatin1String("title") && meta.title.isEmpty()) {
                    meta.title = value;
                } else if (c.name == QLatin1String("creator") && !value.isEmpty()) {
                    const QString role = c.attribute(u"opf:role");
                    if (role.isEmpty() || role == QLatin1String("aut")) {
                        meta.authors << value;
                        meta.authorSorts << c.attribute(u"opf:file-as").simplified();
                        creatorIds << c.attribute(u"id");
                    }
                } else if (c.name == QLatin1String("language") && meta.language.isEmpty()) {
                    meta.language = value;
                } else if (c.name == QLatin1String("identifier")) {
                    identifiers << value;
                    if (!uniqueId.isEmpty() && c.attribute(u"id") == uniqueId) {
                        uniqueIdentifier = value;
                    }
                    const QString scheme = c.attribute(u"opf:scheme").toLower();
                    if (scheme == QLatin1String("isbn") || value.startsWith(QLatin1String("urn:isbn:"))) {
                        meta.isbn = value.startsWith(QLatin1String("urn:isbn:")) ? value.mid(9) : value;
                    }
                    if (meta.identifier.isEmpty() || (!uniqueId.isEmpty() && c.attribute(u"id") == uniqueId)) {
                        meta.identifier = value;
                    }
                } else if (c.name == QLatin1String("date") && meta.date.isEmpty()) {
                    meta.date = value.left(10);
                } else if (c.name == QLatin1String("description") && meta.annotation.isEmpty()) {
                    meta.annotation = BookContent::htmlToPlainText(c.plainText(), 20000);
                } else if (c.name == QLatin1String("subject") && !value.isEmpty()) {
                    meta.subjects << value;
                } else if (c.name == QLatin1String("publisher") && meta.publisher.isEmpty()) {
                    meta.publisher = value;
                } else if (c.name == QLatin1String("meta")) {
                    const QString name = c.attribute(u"name");
                    const QString content = c.attribute(u"content").simplified();
                    const QString property = c.attribute(u"property");
                    if (name == QLatin1String("cover")) {
                        coverId = content;
                    } else if (name == QLatin1String("calibre:series")) {
                        meta.series = content;
                    } else if (name == QLatin1String("calibre:series_index")) {
                        meta.seriesIndex = content;
                    } else if (property == QLatin1String("belongs-to-collection") && collectionId.isEmpty()) {
                        collectionId = c.attribute(u"id");
                        if (meta.series.isEmpty()) {
                            meta.series = value;
                        }
                    } else if (!c.attribute(u"refines").isEmpty()) {
                        refines[c.attribute(u"refines").mid(1)].insert(property, value);
                    }
                }
            }
        };
        walk(*metadata);
    }
    for (qsizetype i = 0; i < meta.authorSorts.size(); ++i) {
        if (meta.authorSorts[i].isEmpty() && !creatorIds[i].isEmpty()) {
            meta.authorSorts[i] = refines.value(creatorIds[i]).value(QStringLiteral("file-as")).simplified();
        }
    }
    if (!collectionId.isEmpty() && meta.seriesIndex.isEmpty()) {
        meta.seriesIndex = refines.value(collectionId).value(QStringLiteral("group-position"));
    }
    if (meta.seriesIndex.endsWith(QLatin1String(".0"))) {
        meta.seriesIndex.chop(2);
    }
    if (meta.title.isEmpty()) {
        meta.title = QStringLiteral("Untitled");
    }

    // --- manifest
    QHash<QString, Item> items;
    QList<Item> itemOrder;
    if (const Node *manifest = childNamed(package, u"manifest")) {
        for (const Node &c : manifest->children) {
            if (c.name != QLatin1String("item")) {
                continue;
            }
            Item item;
            item.id = c.attribute(u"id");
            item.href = Ebook::resolveHref(opfName, c.attribute(u"href"));
            item.zipPath = opfDir + item.href;
            item.mediaType = c.attribute(u"media-type").toLower();
            item.properties = c.attribute(u"properties").split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (item.href.isEmpty()) {
                continue;
            }
            items.insert(item.id, item);
            itemOrder.append(item);
        }
    }

    // --- resources
    const QHash<QString, QString> encrypted = encryptedResources(zip);
    for (const Item &item : itemOrder) {
        if (item.mediaType == QLatin1String("text/css")) {
            QString readError;
            const QByteArray data = zip.read(item.zipPath, &readError);
            book->stylesheets.append({item.href, QString::fromUtf8(data)});
        } else if (item.mediaType.startsWith(QLatin1String("image/"))) {
            QString readError;
            QByteArray data = zip.read(item.zipPath, &readError);
            QString mimeType;
            if (!data.isEmpty() && Ebook::normalizeImage(&data, &mimeType)) {
                book->images.append({item.href, mimeType, data});
            }
            if (item.properties.contains(QStringLiteral("cover-image")) && book->coverImageHref.isEmpty()) {
                book->coverImageHref = item.href;
            }
        } else if (item.mediaType.contains(QLatin1String("font")) || item.mediaType.contains(QLatin1String("opentype"))
                   || item.href.endsWith(QLatin1String(".ttf"), Qt::CaseInsensitive)
                   || item.href.endsWith(QLatin1String(".otf"), Qt::CaseInsensitive)) {
            QString readError;
            QByteArray data = zip.read(item.zipPath, &readError);
            if (encrypted.contains(item.zipPath) && !looksLikeFont(data)) {
                data = deobfuscateFont(data, encrypted.value(item.zipPath), uniqueIdentifier, identifiers);
            }
            if (!data.isEmpty()) {
                book->resources.append({item.href, item.mediaType, data});
            }
        }
    }
    if (!coverId.isEmpty() && items.contains(coverId) && book->image(items.value(coverId).href)) {
        book->coverImageHref = items.value(coverId).href;
    } else if (!coverId.isEmpty() && book->coverImageHref.isEmpty()) {
        // Some books put the href in <meta name="cover">.
        const QString href = Ebook::resolveHref(opfName, coverId);
        if (book->image(href)) {
            book->coverImageHref = href;
        }
    }

    // --- spine
    QString tocId;
    if (const Node *spine = childNamed(package, u"spine")) {
        tocId = spine->attribute(u"toc");
        for (const Node &c : spine->children) {
            if (c.name != QLatin1String("itemref")) {
                continue;
            }
            const auto it = items.constFind(c.attribute(u"idref"));
            if (it == items.constEnd()) {
                continue;
            }
            const Item &item = it.value();
            if (item.mediaType != QLatin1String("application/xhtml+xml") && item.mediaType != QLatin1String("text/html")) {
                continue;
            }
            if (book->documentIndex(item.href) >= 0) {
                continue;
            }
            QString parseError;
            Node root = parseMember(zip, item.zipPath, &parseError);
            if (root.name.isEmpty()) {
                continue;
            }
            Ebook::Document document;
            document.href = item.href;
            document.linear = c.attribute(u"linear") != QLatin1String("no");
            if (root.name != QLatin1String("html")) {
                Node html(QStringLiteral("html"));
                Node body(QStringLiteral("body"));
                body.children.push_back(std::move(root));
                html.children.push_back(Node(QStringLiteral("head")));
                html.children.push_back(std::move(body));
                root = std::move(html);
            }
            if (const Node *title = root.find(u"title")) {
                document.title = title->plainText().simplified();
            }
            if (!root.find(u"body")) {
                root.children.push_back(Node(QStringLiteral("body")));
            }
            document.html = std::move(root);
            book->documents.append(std::move(document));
        }
    }

    // --- guide: cover page / cover image, HTML table of contents
    QString guideCoverHref;
    QString guideTocHref;
    if (const Node *guide = childNamed(package, u"guide")) {
        for (const Node &c : guide->children) {
            const QString type = c.attribute(u"type").toLower();
            if (c.name != QLatin1String("reference")) {
                continue;
            }
            if (type == QLatin1String("cover") && guideCoverHref.isEmpty()) {
                guideCoverHref = Ebook::resolveHref(opfName, c.attribute(u"href"));
            } else if (type == QLatin1String("toc") && guideTocHref.isEmpty()) {
                guideTocHref = Ebook::resolveHref(opfName, c.attribute(u"href"));
            }
        }
    }
    if (book->coverImageHref.isEmpty() && !guideCoverHref.isEmpty()) {
        const int index = book->documentIndex(guideCoverHref);
        if (index >= 0) {
            const QString image = firstImageSource(book->documents.at(index).html, guideCoverHref);
            if (book->image(image)) {
                book->coverImageHref = image;
            }
        }
    }
    // A leading document that only shows the cover image is the cover page.
    if (!book->coverImageHref.isEmpty()) {
        for (int i = 0; i < qMin(2, int(book->documents.size())); ++i) {
            Ebook::Document &document = book->documents[i];
            const Node *body = document.html.find(u"body");
            const QString image = body ? firstImageSource(*body, document.href) : QString();
            if ((image == book->coverImageHref && body->plainText().simplified().size() < 80)
                || document.href == guideCoverHref) {
                document.isCoverPage = true;
                break;
            }
        }
    }

    // --- TOC: EPUB 3 nav, else NCX; the page list and the "toc" landmark from the nav too
    QString landmarkTocHref;
    for (const Item &item : itemOrder) {
        if (!item.properties.contains(QStringLiteral("nav"))) {
            continue;
        }
        const Node nav = parseMember(zip, item.zipPath, nullptr);
        std::function<const Node *(const Node &, const QString &)> findNav = [&](const Node &n, const QString &type) -> const Node * {
            if (n.name == QLatin1String("nav") && n.attribute(u"epub:type").split(QLatin1Char(' ')).contains(type)) {
                return &n;
            }
            for (const Node &c : n.children) {
                if (const Node *found = findNav(c, type)) {
                    return found;
                }
            }
            return nullptr;
        };
        if (const Node *tocNav = findNav(nav, QStringLiteral("toc"))) {
            if (const Node *ol = tocNav->find(u"ol")) {
                collectNavList(*ol, item.href, &book->toc);
            }
        }
        if (const Node *pageNav = findNav(nav, QStringLiteral("page-list"))) {
            if (const Node *ol = pageNav->find(u"ol")) {
                collectNavList(*ol, item.href, &book->pages);
            }
        }
        if (const Node *landmarks = findNav(nav, QStringLiteral("landmarks"))) {
            std::function<void(const Node &)> findTocLink = [&](const Node &n) {
                if (n.name == QLatin1String("a") && landmarkTocHref.isEmpty()
                    && n.attribute(u"epub:type").split(QLatin1Char(' ')).contains(QStringLiteral("toc"))) {
                    landmarkTocHref = Ebook::resolveHref(item.href, n.attribute(u"href"));
                }
                for (const Node &c : n.children) {
                    findTocLink(c);
                }
            };
            findTocLink(*landmarks);
        }
        break;
    }
    if (book->toc.isEmpty()) {
        Item ncx = items.value(tocId);
        if (ncx.href.isEmpty()) {
            for (const Item &item : itemOrder) {
                if (item.mediaType == QLatin1String("application/x-dtbncx+xml")) {
                    ncx = item;
                    break;
                }
            }
        }
        if (!ncx.href.isEmpty()) {
            const Node root = parseMember(zip, ncx.zipPath, nullptr);
            if (const Node *navMap = root.find(u"navMap")) {
                collectNcxPoints(*navMap, ncx.href, &book->toc);
            }
            if (const Node *pageList = book->pages.isEmpty() ? root.find(u"pageList") : nullptr) {
                for (const Node &target : pageList->children) {
                    const Node *label = childNamed(target, u"navLabel");
                    const Node *content = childNamed(target, u"content");
                    if (target.name == QLatin1String("pageTarget") && label && content) {
                        book->pages.append({label->plainText().simplified(),
                                            Ebook::resolveHref(ncx.href, content->attribute(u"src"), true), {}});
                    }
                }
            }
        }
    }
    for (const QString &href : {landmarkTocHref, guideTocHref}) {
        if (book->tocPageHref.isEmpty() && book->documentIndex(href) >= 0) {
            book->tocPageHref = href;
        }
    }
    // Drop TOC entries that point outside the spine documents, and entries without a title (and
    // without subentries).
    std::function<void(QList<Ebook::TocEntry> &)> prune = [&](QList<Ebook::TocEntry> &entries) {
        for (qsizetype i = entries.size() - 1; i >= 0; --i) {
            Ebook::TocEntry &entry = entries[i];
            prune(entry.children);
            if (entry.title.isEmpty() && entry.children.isEmpty()) {
                entries.removeAt(i);
                continue;
            }
            const QString path = entry.href.section(QLatin1Char('#'), 0, 0);
            if (book->documentIndex(path) < 0) {
                if (entry.children.isEmpty()) {
                    entries.removeAt(i);
                } else {
                    entry.href = entry.children.first().href;
                }
            }
        }
    };
    prune(book->toc);
    // Pages: in the spine; entries without a page number are dropped.
    for (qsizetype i = book->pages.size() - 1; i >= 0; --i) {
        const Ebook::TocEntry &page = book->pages.at(i);
        if (page.title.isEmpty() || book->documentIndex(page.href.section(QLatin1Char('#'), 0, 0)) < 0) {
            book->pages.removeAt(i);
        }
    }

    if (book->documents.isEmpty()) {
        if (error) {
            *error = QStringLiteral("The EPUB has no readable documents");
        }
        return false;
    }
    if (meta.identifier.isEmpty()) {
        meta.identifier = Ebook::newUuidUrn();
    }
    return true;
}

} // namespace EpubReader
