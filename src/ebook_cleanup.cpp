#include "ebook_cleanup.h"

#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <functional>

namespace EbookCleanup {

namespace {

using Ebook::Node;

constexpr QChar kSoftHyphen(0x00AD);

QString localName(const QString &name)
{
    const qsizetype colon = name.lastIndexOf(QLatin1Char(':'));
    return (colon >= 0 ? name.mid(colon + 1) : name).toLower();
}

bool hasText(const QString &text)
{
    for (const QChar ch : text) {
        if (!ch.isSpace() && ch != kSoftHyphen) {
            return true;
        }
    }
    return false;
}

QString visibleText(const Node &node)
{
    QString text = node.plainText();
    text.remove(kSoftHyphen);
    return text.simplified();
}

Node *bodyOf(Ebook::Document &document)
{
    return document.html.find(u"body");
}

const Node *bodyOf(const Ebook::Document &document)
{
    return document.html.find(u"body");
}

QStringList classesOf(const Node &node)
{
    return node.attribute(u"class").split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
}

// Text anywhere in the subtree outside the elements `inside` accepts.
bool textOutside(const Node &node, const std::function<bool(const Node &)> &inside)
{
    if (inside(node)) {
        return false;
    }
    if (hasText(node.text)) {
        return true;
    }
    for (const Node &child : node.children) {
        if (textOutside(child, inside) || hasText(child.tail)) {
            return true;
        }
    }
    return false;
}

void forEachNode(Node &node, const std::function<void(Node &)> &visit)
{
    visit(node);
    for (Node &child : node.children) {
        forEachNode(child, visit);
    }
}

void forEachNode(const Node &node, const std::function<void(const Node &)> &visit)
{
    visit(node);
    for (const Node &child : node.children) {
        forEachNode(child, visit);
    }
}

// Images (package paths) a document shows.
QSet<QString> imagesOf(const Ebook::Document &document)
{
    QSet<QString> images;
    forEachNode(document.html, [&](const Node &n) {
        const QString name = localName(n.name);
        if (name == QLatin1String("img")) {
            images.insert(Ebook::resolveHref(document.href, n.attribute(u"src")));
        } else if (name == QLatin1String("image")) {
            for (const auto &attribute : n.attributes) {
                if (attribute.first.endsWith(QLatin1String("href"))) {
                    images.insert(Ebook::resolveHref(document.href, attribute.second));
                }
            }
        }
    });
    return images;
}

// Documents (package paths, no fragment) a document links to.
QStringList linkedDocuments(const Ebook::Book &book, const Ebook::Document &document)
{
    QStringList links;
    forEachNode(document.html, [&](const Node &n) {
        if (localName(n.name) != QLatin1String("a")) {
            return;
        }
        const QString href = n.attribute(u"href");
        if (href.isEmpty() || href.startsWith(QLatin1Char('#')) || Ebook::isExternalLink(href)) {
            return;
        }
        const QString target = Ebook::resolveHref(document.href, href);
        if (target != document.href && book.documentIndex(target) >= 0) {
            links << target;
        }
    });
    return links;
}

// A table of contents is mostly link text (a preface that links to every chapter is not).
bool mostlyLinks(const Ebook::Document &document)
{
    qsizetype all = 0;
    qsizetype linked = 0;
    std::function<void(const Node &, bool)> walk = [&](const Node &n, bool inLink) {
        const bool link = inLink || (localName(n.name) == QLatin1String("a") && n.hasAttribute(u"href"));
        const qsizetype text = n.text.simplified().size();
        all += text;
        linked += link ? text : 0;
        for (const Node &child : n.children) {
            walk(child, link);
            const qsizetype tail = child.tail.simplified().size();
            all += tail;
            linked += link ? tail : 0;
        }
    };
    if (const Node *body = bodyOf(document)) {
        walk(*body, false);
    }
    return all > 0 && linked * 2 >= all;
}

// --- junk pages

bool isJacket(const QString &fileName)
{
    static const QRegularExpression jacket(QStringLiteral("^jacket\\d*\\.x?html?$"));
    return jacket.match(fileName).hasMatch();
}

bool isInfoPage(const QString &fileName, const Ebook::Document &document)
{
    static const QStringList names{QStringLiteral("watermark."), QStringLiteral("default-info."),
                                   QStringLiteral("generated."), QStringLiteral("platon_wm."),
                                   QStringLiteral("cover-special."), QStringLiteral("default-info-epub3.")};
    bool named = false;
    for (const QString &name : names) {
        named = named || fileName.contains(name);
    }
    if (!named) {
        return false;
    }
    const Node *body = bodyOf(document);
    if (!body) {
        return true;
    }
    const QString text = visibleText(*body);
    if (text.contains(QLatin1String("znakiem wodnym"), Qt::CaseInsensitive)) {
        return true;  // "Plik jest zabezpieczony znakiem wodnym", "Ten ebook jest chroniony znakiem wodnym"
    }
    return text.isEmpty() && imagesOf(document).isEmpty();
}

bool isPurchaseInfoPage(const Node &body)
{
    static const QStringList labels{QStringLiteral("zakupiono w sklepie:"), QStringLiteral("identyfikator transakcji:"),
                                    QStringLiteral("znak wodny:")};
    QSet<QString> cells;
    forEachNode(body, [&](const Node &n) {
        if (localName(n.name) == QLatin1String("td")) {
            cells.insert(visibleText(n).toLower());
        }
    });
    for (const QString &label : labels) {
        if (!cells.contains(label)) {
            return false;
        }
    }
    return !textOutside(body, [](const Node &n) { return localName(n.name) == QLatin1String("table"); });
}

bool isFundraisingPage(const Node &body)
{
    bool found = false;
    forEachNode(body, [&](const Node &n) {
        found = found || (localName(n.name) == QLatin1String("div") && classesOf(n).contains(QStringLiteral("fundraising")));
    });
    return found && !textOutside(body, [](const Node &n) {
        return localName(n.name) == QLatin1String("div") && classesOf(n).contains(QStringLiteral("fundraising"));
    });
}

bool isSupportPage(const Ebook::Document &document)
{
    for (const QString &image : imagesOf(document)) {
        if (QFileInfo(image).fileName().toLower() == QLatin1String("jedenprocent.png")) {
            return true;  // Wolne Lektury: "Wesprzyj Wolne Lektury!" with the 1% tax logo
        }
    }
    return false;
}

bool isJunk(const Ebook::Document &document)
{
    if (document.isCoverPage) {
        return false;
    }
    const QString fileName = QFileInfo(document.href).fileName().toLower();
    if (isJacket(fileName) || isInfoPage(fileName, document)) {
        return true;
    }
    const Node *body = bodyOf(document);
    return body && (isPurchaseInfoPage(*body) || isFundraisingPage(*body) || isSupportPage(document));
}

// Entries pointing to removed documents go; their subentries take their place.
void pruneEntries(QList<Ebook::TocEntry> &entries, const QSet<QString> &removed)
{
    for (qsizetype i = entries.size() - 1; i >= 0; --i) {
        pruneEntries(entries[i].children, removed);
        if (removed.contains(entries.at(i).href.section(QLatin1Char('#'), 0, 0))) {
            const QList<Ebook::TocEntry> children = entries.at(i).children;
            entries.removeAt(i);
            for (qsizetype c = children.size() - 1; c >= 0; --c) {
                entries.insert(i, children.at(c));
            }
        }
    }
}

// --- hidden watermarks

bool isHidingStyle(const QString &style)
{
    static const QRegularExpression tiny(
        QStringLiteral("^(?:0+(?:\\.0*)?(?:[a-z]+|%)?|(?:0*\\.\\d+|0*1(?:\\.0*)?)(?:px|pt))$"));
    static const QRegularExpression important(QStringLiteral("\\s*!\\s*important\\s*$"), QRegularExpression::CaseInsensitiveOption);
    for (const QString &declaration : style.split(QLatin1Char(';'))) {
        const QString property = declaration.section(QLatin1Char(':'), 0, 0).trimmed().toLower();
        QString value = declaration.section(QLatin1Char(':'), 1).trimmed().toLower();
        value.remove(important);
        if ((property == QLatin1String("font-size") && tiny.match(value).hasMatch())
            || (property == QLatin1String("display") && value == QLatin1String("none"))
            || (property == QLatin1String("visibility") && value == QLatin1String("hidden"))) {
            return true;
        }
    }
    return false;
}

bool classHides(const Ebook::Book &book, const QStringList &classes)
{
    for (const QString &name : classes) {
        const QRegularExpression rule(QStringLiteral("(?:^|[\\s,}])(?:[A-Za-z]+)?\\.%1\\s*\\{([^}]*)\\}")
                                          .arg(QRegularExpression::escape(name)));
        for (const Ebook::Stylesheet &sheet : book.stylesheets) {
            auto it = rule.globalMatch(sheet.text);
            while (it.hasNext()) {
                if (isHidingStyle(it.next().captured(1))) {
                    return true;
                }
            }
        }
    }
    return false;
}

// --- CSS

const QStringList &knownProperties()
{
    static const QStringList properties{
        QStringLiteral("background"), QStringLiteral("background-color"), QStringLiteral("background-image"),
        QStringLiteral("background-position"), QStringLiteral("background-repeat"), QStringLiteral("background-size"),
        QStringLiteral("border"), QStringLiteral("border-bottom"), QStringLiteral("border-collapse"),
        QStringLiteral("border-color"), QStringLiteral("border-left"), QStringLiteral("border-radius"),
        QStringLiteral("border-right"), QStringLiteral("border-spacing"), QStringLiteral("border-style"),
        QStringLiteral("border-top"), QStringLiteral("border-width"), QStringLiteral("bottom"),
        QStringLiteral("caption-side"), QStringLiteral("clear"), QStringLiteral("color"), QStringLiteral("columns"),
        QStringLiteral("content"), QStringLiteral("counter-increment"), QStringLiteral("counter-reset"),
        QStringLiteral("cursor"), QStringLiteral("direction"), QStringLiteral("display"), QStringLiteral("float"),
        QStringLiteral("font"), QStringLiteral("font-family"), QStringLiteral("font-size"), QStringLiteral("font-style"),
        QStringLiteral("font-variant"), QStringLiteral("font-weight"), QStringLiteral("height"),
        QStringLiteral("hyphens"), QStringLiteral("left"), QStringLiteral("letter-spacing"),
        QStringLiteral("line-height"), QStringLiteral("list-style"), QStringLiteral("list-style-image"),
        QStringLiteral("list-style-position"), QStringLiteral("list-style-type"), QStringLiteral("margin"),
        QStringLiteral("margin-bottom"), QStringLiteral("margin-left"), QStringLiteral("margin-right"),
        QStringLiteral("margin-top"), QStringLiteral("max-height"), QStringLiteral("max-width"),
        QStringLiteral("min-height"), QStringLiteral("min-width"), QStringLiteral("opacity"), QStringLiteral("orphans"),
        QStringLiteral("outline"), QStringLiteral("overflow"), QStringLiteral("padding"),
        QStringLiteral("padding-bottom"), QStringLiteral("padding-left"), QStringLiteral("padding-right"),
        QStringLiteral("padding-top"), QStringLiteral("page-break-after"), QStringLiteral("page-break-before"),
        QStringLiteral("page-break-inside"), QStringLiteral("position"), QStringLiteral("quotes"),
        QStringLiteral("right"), QStringLiteral("src"), QStringLiteral("table-layout"), QStringLiteral("text-align"),
        QStringLiteral("text-decoration"), QStringLiteral("text-indent"), QStringLiteral("text-transform"),
        QStringLiteral("top"), QStringLiteral("unicode-range"), QStringLiteral("vertical-align"),
        QStringLiteral("visibility"), QStringLiteral("white-space"), QStringLiteral("widows"), QStringLiteral("width"),
        QStringLiteral("word-spacing"), QStringLiteral("word-wrap"), QStringLiteral("z-index")};
    return properties;
}

// One substitution, insertion, deletion or swap of neighbours apart.
bool oneEditApart(const QString &a, const QString &b)
{
    const qsizetype la = a.size();
    const qsizetype lb = b.size();
    if (la == lb) {
        QList<qsizetype> diff;
        for (qsizetype i = 0; i < la && diff.size() < 3; ++i) {
            if (a.at(i) != b.at(i)) {
                diff << i;
            }
        }
        return diff.size() == 1
               || (diff.size() == 2 && diff.at(1) == diff.at(0) + 1 && a.at(diff.at(0)) == b.at(diff.at(1))
                   && a.at(diff.at(1)) == b.at(diff.at(0)));
    }
    if (qAbs(la - lb) != 1) {
        return false;
    }
    const QString &longer = la > lb ? a : b;
    const QString &shorter = la > lb ? b : a;
    qsizetype i = 0;
    while (i < shorter.size() && shorter.at(i) == longer.at(i)) {
        ++i;
    }
    return QStringView(shorter).mid(i) == QStringView(longer).mid(i + 1);
}

QString typoFix(const QString &property)
{
    const QString name = property.toLower();
    if (name.startsWith(QLatin1Char('-')) || name.size() < 5 || knownProperties().contains(name)) {
        return {};
    }
    QString fix;
    for (const QString &known : knownProperties()) {
        if (oneEditApart(name, known)) {
            if (!fix.isEmpty()) {
                return {};  // not one property
            }
            fix = known;
        }
    }
    return fix;
}

// The declarations of one rule (text between its braces).
QString repairedDeclarations(QString body, const QString &prelude, int *repairs)
{
    // A missing semicolon between declarations on separate lines.
    static const QRegularExpression declarationStart(QStringLiteral("^\\s*-?[A-Za-z][-A-Za-z]*\\s*:"));
    QStringList lines = body.split(QLatin1Char('\n'));
    for (qsizetype i = 0; i + 1 < lines.size(); ++i) {
        QString line = lines.at(i);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || !trimmed.contains(QLatin1Char(':')) || trimmed.endsWith(QLatin1Char(';'))
            || trimmed.endsWith(QLatin1Char(',')) || trimmed.endsWith(QLatin1String("*/"))) {
            continue;
        }
        qsizetype next = i + 1;
        while (next < lines.size() && lines.at(next).trimmed().isEmpty()) {
            ++next;
        }
        if (next < lines.size() && declarationStart.match(lines.at(next)).hasMatch()) {
            qsizetype end = line.size();
            while (end > 0 && line.at(end - 1).isSpace()) {
                --end;
            }
            line.insert(end, QLatin1Char(';'));
            lines[i] = line;
            ++*repairs;
        }
    }
    body = lines.join(QLatin1Char('\n'));

    const QString at = prelude.trimmed().toLower();
    const auto removeAll = [&](const QRegularExpression &re) {
        int count = 0;
        for (auto it = re.globalMatch(body); it.hasNext(); it.next()) {
            ++count;
        }
        if (count > 0) {
            body.remove(re);
            *repairs += count;
        }
    };
    if (!at.startsWith(QLatin1String("@page"))) {
        static const QRegularExpression pageDescriptor(QStringLiteral("(?<![-\\w])(?:size|marks)\\s*:[^;]*(?:;\\s*|$)"),
                                                       QRegularExpression::CaseInsensitiveOption);
        removeAll(pageDescriptor);
    }
    if (!at.startsWith(QLatin1String("@font-face"))) {
        static const QRegularExpression source(QStringLiteral("(?<![-\\w])src\\s*:[^;]*(?:;\\s*|$)"),
                                               QRegularExpression::CaseInsensitiveOption);
        removeAll(source);
    }

    // Typos in property names.
    static const QRegularExpression property(QStringLiteral("(^|;)(\\s*)(-?[A-Za-z][-A-Za-z0-9]*)(\\s*:)"));
    QString out;
    qsizetype last = 0;
    auto it = property.globalMatch(body);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const QString fix = typoFix(m.captured(3));
        if (fix.isEmpty()) {
            continue;
        }
        out += QStringView(body).mid(last, m.capturedStart(3) - last);
        out += fix;
        last = m.capturedEnd(3);
        ++*repairs;
    }
    out += QStringView(body).mid(last);
    return out;
}

// --- page list

constexpr int kLineChars = 68;
constexpr int kPageLines = 29;

struct PageCounter {
    QList<Ebook::TocEntry> *pages = nullptr;
    QString href;
    int lines = 0;
    int chars = 0;
    int nextPage = kPageLines;
    bool pending = false;
    bool afterSpace = true;
    int nav = 0;

    void start(const QString &documentHref)
    {
        href = documentHref;
        lines = 0;
        chars = 0;
        nextPage = kPageLines;
        pending = false;
        afterSpace = true;
        nav = 0;
        pages->append({QString::number(pages->size() + 1), href, {}});
    }

    void blockBoundary()
    {
        afterSpace = true;
        if (chars > 0) {
            lines += (chars + kLineChars - 1) / kLineChars;
            chars = 0;
            if (lines >= nextPage) {
                pending = true;
                nextPage += kPageLines;
            }
        }
    }

    // Offsets in `text` where pages start.
    QList<qsizetype> scan(const QString &text)
    {
        QList<qsizetype> starts;
        bool inSpace = false;
        for (qsizetype i = 0; i < text.size(); ++i) {
            const QChar ch = text.at(i);
            if (ch.isSpace()) {
                if (!inSpace && chars > 0) {
                    ++chars;
                }
                inSpace = true;
                afterSpace = true;
                continue;
            }
            inSpace = false;
            if (ch == kSoftHyphen) {
                continue;
            }
            if (lines + chars / kLineChars >= nextPage) {
                pending = true;
                nextPage += kPageLines;
            }
            if (pending && afterSpace && nav == 0) {
                starts << i;
                pending = false;
            }
            ++chars;
            afterSpace = false;
        }
        return starts;
    }

    Node marker()
    {
        const QString number = QString::number(pages->size() + 1);
        const QString id = QStringLiteral("lk-page-") + number;
        pages->append({number, href + QLatin1Char('#') + id, {}});
        Node span(QStringLiteral("span"));
        span.setAttribute(QStringLiteral("id"), id);
        return span;
    }

    // Markers for the page starts in `text`: `text` keeps what comes before the first one, each
    // marker gets the text up to the next as its tail.
    std::vector<Node> split(QString &text)
    {
        std::vector<Node> markers;
        const QList<qsizetype> starts = scan(text);
        if (starts.isEmpty()) {
            return markers;
        }
        const QString all = text;
        text = all.left(starts.first());
        for (qsizetype k = 0; k < starts.size(); ++k) {
            Node span = marker();
            const qsizetype end = k + 1 < starts.size() ? starts.at(k + 1) : all.size();
            span.tail = all.mid(starts.at(k), end - starts.at(k));
            markers.push_back(std::move(span));
        }
        return markers;
    }

    void walk(Node &node)
    {
        static const QSet<QString> blocks{
            QStringLiteral("p"),     QStringLiteral("h1"),     QStringLiteral("h2"),         QStringLiteral("h3"),
            QStringLiteral("h4"),    QStringLiteral("h5"),     QStringLiteral("h6"),         QStringLiteral("li"),
            QStringLiteral("div"),   QStringLiteral("blockquote"), QStringLiteral("tr"),     QStringLiteral("br"),
            QStringLiteral("dt"),    QStringLiteral("dd"),     QStringLiteral("pre"),        QStringLiteral("aside"),
            QStringLiteral("section"), QStringLiteral("figcaption"), QStringLiteral("hr")};
        static const QSet<QString> skipped{QStringLiteral("script"), QStringLiteral("style"), QStringLiteral("svg"),
                                           QStringLiteral("math"), QStringLiteral("head")};
        const QString name = localName(node.name);
        const bool block = blocks.contains(name);
        const bool isNav = name == QLatin1String("nav");
        nav += isNav ? 1 : 0;
        if (block) {
            blockBoundary();
        }
        std::vector<Node> children = std::move(node.children);
        node.children.clear();
        for (Node &marker : split(node.text)) {
            node.children.push_back(std::move(marker));
        }
        for (Node &child : children) {
            if (!skipped.contains(localName(child.name))) {
                walk(child);
            }
            std::vector<Node> markers = split(child.tail);
            node.children.push_back(std::move(child));
            for (Node &marker : markers) {
                node.children.push_back(std::move(marker));
            }
        }
        if (block) {
            blockBoundary();
        }
        nav -= isNav ? 1 : 0;
    }
};

int countEntries(const QList<Ebook::TocEntry> &entries)
{
    int count = int(entries.size());
    for (const Ebook::TocEntry &entry : entries) {
        count += countEntries(entry.children);
    }
    return count;
}

void collectDocuments(const QList<Ebook::TocEntry> &entries, QSet<QString> *out)
{
    for (const Ebook::TocEntry &entry : entries) {
        out->insert(entry.href.section(QLatin1Char('#'), 0, 0));
        collectDocuments(entry.children, out);
    }
}

QString contentsTitle(const QString &language)
{
    const QString code = language.trimmed().toLower().left(2);
    if (code == QLatin1String("ru")) {
        return QStringLiteral("Содержание");
    }
    if (code == QLatin1String("be")) {
        return QStringLiteral("Змест");
    }
    if (code == QLatin1String("uk")) {
        return QStringLiteral("Зміст");
    }
    if (code == QLatin1String("pl")) {
        return QStringLiteral("Spis treści");
    }
    if (code == QLatin1String("de")) {
        return QStringLiteral("Inhalt");
    }
    return QStringLiteral("Contents");
}

void contentsList(const QList<Ebook::TocEntry> &entries, const QString &from, Node &parent, int depth)
{
    Node &ul = parent.append(QStringLiteral("ul"));
    ul.setAttribute(QStringLiteral("style"), depth == 0 ? QStringLiteral("list-style-type: none; padding-left: 0; margin-left: 0")
                                                        : QStringLiteral("list-style-type: none; padding-left: 1.5em; margin-left: 0"));
    for (const Ebook::TocEntry &entry : entries) {
        Node &li = ul.append(QStringLiteral("li"));
        Node &a = li.append(QStringLiteral("a"));
        a.setAttribute(QStringLiteral("href"), Ebook::relativeHref(from, entry.href));
        a.text = entry.title.simplified().isEmpty() ? QStringLiteral("-") : entry.title.simplified();
        if (!entry.children.isEmpty()) {
            contentsList(entry.children, from, li, depth + 1);
        }
    }
}

} // namespace

int removeJunkPages(Ebook::Book *book)
{
    QSet<QString> removed;
    QSet<QString> images;
    for (const Ebook::Document &document : std::as_const(book->documents)) {
        if (removed.size() + 1 < book->documents.size() && isJunk(document)) {
            removed.insert(document.href);
            images.unite(imagesOf(document));
        }
    }
    if (removed.isEmpty()) {
        return 0;
    }
    book->documents.removeIf([&](const Ebook::Document &d) { return removed.contains(d.href); });
    pruneEntries(book->toc, removed);
    book->pages.removeIf([&](const Ebook::TocEntry &p) { return removed.contains(p.href.section(QLatin1Char('#'), 0, 0)); });
    if (removed.contains(book->tocPageHref)) {
        book->tocPageHref.clear();
    }
    // Links to the removed pages lose their target; images only they showed go.
    for (Ebook::Document &document : book->documents) {
        forEachNode(document.html, [&](Node &n) {
            if (localName(n.name) == QLatin1String("a") && n.hasAttribute(u"href")
                && removed.contains(Ebook::resolveHref(document.href, n.attribute(u"href")))) {
                n.removeAttribute(u"href");
            }
        });
        images.subtract(imagesOf(document));
    }
    images.remove(book->coverImageHref);
    for (const Ebook::Stylesheet &sheet : std::as_const(book->stylesheets)) {
        for (auto it = images.begin(); it != images.end();) {
            it = sheet.text.contains(QFileInfo(*it).fileName()) ? images.erase(it) : std::next(it);
        }
    }
    book->images.removeIf([&](const Ebook::Image &i) { return images.contains(i.href); });
    return int(removed.size());
}

int removeHiddenWatermarks(Ebook::Book *book)
{
    static const QRegularExpression code(QStringLiteral("^[A-Za-z0-9_-]+$"));
    int removed = 0;
    for (Ebook::Document &document : book->documents) {
        Node *body = bodyOf(document);
        if (!body || body->children.empty()) {
            continue;
        }
        const Node &last = body->children.back();
        const QString name = localName(last.name);
        if (hasText(last.tail)) {
            continue;
        }
        QString style = last.attribute(u"style").toLower();
        style.remove(QRegularExpression(QStringLiteral("\\s+")));
        while (style.endsWith(QLatin1Char(';'))) {
            style.chop(1);
        }
        const bool minimal = name == QLatin1String("div") && style == QLatin1String("font-size:1px!important");
        const QString text = visibleText(last);
        const bool looksLikeCode = text.size() >= 8 && code.match(text).hasMatch();
        const bool hidden = (name == QLatin1String("div") || name == QLatin1String("p") || name == QLatin1String("span"))
                            && last.children.empty() && looksLikeCode
                            && (isHidingStyle(last.attribute(u"style")) || classHides(*book, classesOf(last)));
        if (minimal || hidden) {
            const QString tail = last.tail;
            body->children.pop_back();
            if (body->children.empty()) {
                body->text += tail;
            } else {
                body->children.back().tail += tail;
            }
            ++removed;
        }
    }
    return removed;
}

int repairMarkup(Ebook::Book *book)
{
    static const QRegularExpression thinAfterSpace(QStringLiteral(" \\x{2009}+"));
    static const QRegularExpression fullWidth(QStringLiteral("(?<![-\\w])width\\s*:\\s*100%\\s*;?"),
                                              QRegularExpression::CaseInsensitiveOption);
    int repairs = 0;
    const auto fixText = [&](QString &text) {
        if (text.contains(QChar(0x2009))) {
            const qsizetype before = text.size();
            text.replace(thinAfterSpace, QStringLiteral(" "));
            repairs += text.size() != before ? 1 : 0;
        }
    };
    for (Ebook::Document &document : book->documents) {
        forEachNode(document.html, [&](Node &n) {
            for (qsizetype i = n.attributes.size() - 1; i >= 0; --i) {
                if (n.attributes.at(i).first.startsWith(QLatin1String("amzn-"))) {
                    n.attributes.removeAt(i);
                    ++repairs;
                }
            }
            if (localName(n.name) == QLatin1String("img")) {
                QString style = n.attribute(u"style");
                if (style.contains(QLatin1String("max-width"), Qt::CaseInsensitive) && fullWidth.match(style).hasMatch()) {
                    style.remove(fullWidth);
                    n.setAttribute(QStringLiteral("style"), style.trimmed());
                    ++repairs;
                }
            }
            fixText(n.text);
            fixText(n.tail);
        });
    }
    return repairs;
}

QString repairedCss(const QString &css, int *repairsOut)
{
    int repairs = 0;
    // Unusual spaces outside strings and comments.
    QString text;
    text.reserve(css.size());
    QChar quote;
    bool comment = false;
    for (qsizetype i = 0; i < css.size(); ++i) {
        const QChar ch = css.at(i);
        if (comment) {
            if (ch == QLatin1Char('*') && i + 1 < css.size() && css.at(i + 1) == QLatin1Char('/')) {
                comment = false;
            }
        } else if (!quote.isNull()) {
            if (ch == QLatin1Char('\\') && i + 1 < css.size()) {
                text += ch;
                text += css.at(++i);
                continue;
            }
            if (ch == quote) {
                quote = QChar();
            }
        } else if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
            quote = ch;
        } else if (ch == QLatin1Char('/') && i + 1 < css.size() && css.at(i + 1) == QLatin1Char('*')) {
            comment = true;
        } else if (ch == QChar(0x00A0) || (ch.unicode() >= 0x2000 && ch.unicode() <= 0x200A) || ch == QChar(0x202F)
                   || ch == QChar(0x205F) || ch == QChar(0x3000)) {
            text += QLatin1Char(' ');
            ++repairs;
            continue;
        }
        text += ch;
    }

    // Rules: the innermost {...} blocks, with the prelude before them.
    static const QRegularExpression block(QStringLiteral("\\{([^{}]*)\\}"));
    QString out;
    qsizetype last = 0;
    auto it = block.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        qsizetype preludeStart = m.capturedStart(0);
        while (preludeStart > 0 && text.at(preludeStart - 1) != QLatin1Char('}') && text.at(preludeStart - 1) != QLatin1Char('{')
               && text.at(preludeStart - 1) != QLatin1Char(';')) {
            --preludeStart;
        }
        QString prelude = text.mid(preludeStart, m.capturedStart(0) - preludeStart);
        prelude.remove(QRegularExpression(QStringLiteral("/\\*.*?\\*/"), QRegularExpression::DotMatchesEverythingOption));
        out += QStringView(text).mid(last, m.capturedStart(1) - last);
        out += repairedDeclarations(m.captured(1), prelude, &repairs);
        last = m.capturedEnd(1);
    }
    out += QStringView(text).mid(last);
    if (repairsOut) {
        *repairsOut = repairs;
    }
    return out;
}

int repairStylesheets(Ebook::Book *book)
{
    int total = 0;
    for (Ebook::Stylesheet &sheet : book->stylesheets) {
        int repairs = 0;
        const QString fixed = repairedCss(sheet.text, &repairs);
        if (repairs > 0) {
            sheet.text = fixed;
            total += repairs;
        }
    }
    return total;
}

void cleanEpubBook(Ebook::Book *book)
{
    removeJunkPages(book);
    removeHiddenWatermarks(book);
    repairMarkup(book);
    repairStylesheets(book);
}

QString findContentsPage(const Ebook::Book &book)
{
    if (!book.tocPageHref.isEmpty() && book.documentIndex(book.tocPageHref) >= 0) {
        return book.tocPageHref;
    }
    QSet<QString> tocDocuments;
    collectDocuments(book.toc, &tocDocuments);
    const int chapters = countEntries(book.toc);
    for (const Ebook::Document &document : book.documents) {
        if (document.isCoverPage || !document.linear) {
            continue;
        }
        QSet<QString> others = tocDocuments;
        others.remove(document.href);
        if (others.size() < 3) {
            continue;
        }
        const QStringList links = linkedDocuments(book, document);
        if (links.isEmpty() || links.size() > 2 * chapters + 3 || !mostlyLinks(document)) {
            continue;
        }
        const QSet<QString> linked(links.cbegin(), links.cend());
        qsizetype covered = 0;
        for (const QString &other : std::as_const(others)) {
            covered += linked.contains(other) ? 1 : 0;
        }
        if (covered >= 0.8 * others.size()) {
            return document.href;
        }
    }
    return {};
}

bool addContentsPage(Ebook::Book *book)
{
    const QString found = findContentsPage(*book);
    if (!found.isEmpty()) {
        book->tocPageHref = found;
        return true;
    }
    if (countEntries(book->toc) < 2) {
        return false;
    }
    QSet<QString> taken;
    for (const Ebook::Document &d : std::as_const(book->documents)) {
        taken.insert(d.href.toLower());
    }
    for (const Ebook::Image &i : std::as_const(book->images)) {
        taken.insert(i.href.toLower());
    }
    for (const Ebook::Stylesheet &s : std::as_const(book->stylesheets)) {
        taken.insert(s.href.toLower());
    }
    for (const Ebook::Resource &r : std::as_const(book->resources)) {
        taken.insert(r.href.toLower());
    }
    // Next to the other documents (relative links stay simple).
    const QString folder = book->documents.isEmpty() ? QString() : book->documents.last().href.section(QLatin1Char('/'), 0, -2);
    QString href;
    for (int n = 0; href.isEmpty() || taken.contains(href.toLower()); ++n) {
        const QString name = n == 0 ? QStringLiteral("contents.xhtml") : QStringLiteral("contents%1.xhtml").arg(n);
        href = folder.isEmpty() ? name : folder + QLatin1Char('/') + name;
    }

    const QString title = contentsTitle(book->metadata.language);
    Ebook::Document document;
    document.href = href;
    document.title = title;
    document.html = Node(QStringLiteral("html"));
    Node &head = document.html.append(QStringLiteral("head"));
    head.append(QStringLiteral("title")).text = title;
    for (const Ebook::Stylesheet &sheet : std::as_const(book->stylesheets)) {
        Node &link = head.append(QStringLiteral("link"));
        link.setAttribute(QStringLiteral("rel"), QStringLiteral("stylesheet"));
        link.setAttribute(QStringLiteral("type"), QStringLiteral("text/css"));
        link.setAttribute(QStringLiteral("href"), Ebook::relativeHref(href, sheet.href));
    }
    Node &body = document.html.append(QStringLiteral("body"));
    Node &heading = body.append(QStringLiteral("h1"));
    heading.text = title;
    contentsList(book->toc, href, body, 0);
    book->documents.append(std::move(document));
    book->tocPageHref = href;
    return true;
}

int addPageList(Ebook::Book *book)
{
    if (!book->pages.isEmpty()) {
        return 0;
    }
    PageCounter counter;
    counter.pages = &book->pages;
    for (Ebook::Document &document : book->documents) {
        Node *body = bodyOf(document);
        if (!body) {
            continue;
        }
        counter.start(document.href);
        counter.walk(*body);
    }
    return int(book->pages.size());
}

} // namespace EbookCleanup
