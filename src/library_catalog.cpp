#include "library_catalog.h"

#include "ebook_converter.h"
#include "genre_catalog.h"

#include <QBuffer>
#include <QCollator>
#include <QHash>
#include <QImage>
#include <QLocale>
#include <QPainter>
#include <QSet>
#include <QUuid>
#include <QXmlStreamWriter>

#include <algorithm>
#include <climits>
#include <optional>
#include <vector>

namespace LibraryCatalog {

namespace {

constexpr char kXlink[] = "http://www.w3.org/1999/xlink";

// ---------------------------------------------------------------------------------------------
// Localized strings (en / ru / be)

enum class Text {
    DefaultTitle,
    Summary,
    Books,
    Authors,
    Series,
    Genres,
    Grouping,
    ByAuthor,
    BySeries,
    ByGenre,
    Generated,
    UnknownAuthor,
    NoSeries,
    NoGenre,
    LabelSeries,
    LabelAuthors,
    LabelGenres,
    LabelYear,
    LabelLanguage,
    LabelFormat,
    LabelSize,
    KB,
    MB,
    Count,
};

QString text(Text key, AppLanguage language)
{
    struct Entry {
        const char *en;
        const char *ru;
        const char *be;
    };
    static const Entry entries[] = {
        {"Library catalog", "Каталог библиотеки", "Каталог бібліятэкі"},
        {"Summary", "Сводка", "Зводка"},
        {"Books", "Книг", "Кніг"},
        {"Authors", "Авторов", "Аўтараў"},
        {"Series", "Серий", "Серый"},
        {"Genres", "Жанров", "Жанраў"},
        {"Grouped", "Группировка", "Групоўка"},
        {"by author", "по авторам", "па аўтарах"},
        {"by series", "по сериям", "па серыях"},
        {"by genre", "по жанрам", "па жанрах"},
        {"Generated", "Создан", "Створаны"},
        {"Unknown author", "Автор не указан", "Аўтар не пазначаны"},
        {"Not in a series", "Вне серий", "Па-за серыямі"},
        {"No genre", "Жанр не указан", "Жанр не пазначаны"},
        {"Series", "Серия", "Серыя"},
        {"Authors", "Авторы", "Аўтары"},
        {"Genres", "Жанры", "Жанры"},
        {"Year", "Год", "Год"},
        {"Language", "Язык", "Мова"},
        {"Format", "Формат", "Фармат"},
        {"Size", "Размер", "Памер"},
        {"KB", "КБ", "КБ"},
        {"MB", "МБ", "МБ"},
    };
    static_assert(sizeof(entries) / sizeof(entries[0]) == int(Text::Count));
    const Entry &e = entries[int(key)];
    switch (language) {
    case AppLanguage::Russian:
        return QString::fromUtf8(e.ru);
    case AppLanguage::Belarusian:
        return QString::fromUtf8(e.be);
    case AppLanguage::English:
    default:
        return QString::fromUtf8(e.en);
    }
}

QLocale localeFor(AppLanguage language)
{
    switch (language) {
    case AppLanguage::Russian:
        return QLocale(QLocale::Russian, QLocale::Russia);
    case AppLanguage::Belarusian:
        return QLocale(QLocale::Belarusian, QLocale::Belarus);
    case AppLanguage::English:
    default:
        return QLocale(QLocale::English, QLocale::UnitedStates);
    }
}

// ---------------------------------------------------------------------------------------------
// Helpers

// Drops characters XML 1.0 does not allow (control characters, unpaired surrogates, U+FFFE/F).
QString xmlSafe(const QString &s)
{
    bool clean = true;
    for (qsizetype i = 0; i < s.size() && clean; ++i) {
        const char16_t c = s.at(i).unicode();
        if ((c < 0x20 && c != u'\t' && c != u'\n' && c != u'\r') || c == 0xFFFE || c == 0xFFFF
            || QChar::isSurrogate(c)) {
            clean = false;
        }
    }
    if (clean) {
        return s;
    }
    QString out;
    out.reserve(s.size());
    for (qsizetype i = 0; i < s.size(); ++i) {
        const char16_t c = s.at(i).unicode();
        if (QChar::isHighSurrogate(c) && i + 1 < s.size() && QChar::isLowSurrogate(s.at(i + 1).unicode())) {
            out += s.at(i);
            out += s.at(++i);
            continue;
        }
        if ((c < 0x20 && c != u'\t' && c != u'\n' && c != u'\r') || c == 0xFFFE || c == 0xFFFF
            || QChar::isSurrogate(c)) {
            continue;
        }
        out += s.at(i);
    }
    return out;
}

QStringList splitList(const QStringList &list, const QString &joined)
{
    QStringList out;
    if (!list.isEmpty()) {
        for (const QString &item : list) {
            const QString t = item.simplified();
            if (!t.isEmpty() && !out.contains(t)) {
                out << t;
            }
        }
        return out;
    }
    for (const QString &item : joined.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const QString t = item.simplified();
        if (!t.isEmpty() && !out.contains(t)) {
            out << t;
        }
    }
    return out;
}

// Index letter of a group name: the first letter or digit, upper-cased; digits and names
// without letters → "#". Latin letters lose their accents (É → E), Ё goes with Е.
QString indexLetter(const QString &name)
{
    for (qsizetype i = 0; i < name.size(); ++i) {
        QChar c = name.at(i);
        if (c.isHighSurrogate() || c.isLowSurrogate()) {
            continue;
        }
        if (c.isDigit()) {
            return QStringLiteral("#");
        }
        if (!c.isLetter()) {
            continue;
        }
        c = c.toUpper();
        if (c == QChar(0x0401)) {  // Ё
            return QString(QChar(0x0415));
        }
        if (c.script() == QChar::Script_Latin && c.decompositionTag() != QChar::NoDecomposition) {
            const QString d = c.decomposition();
            if (!d.isEmpty() && d.at(0).isLetter()) {
                return QString(d.at(0).toUpper());
            }
        }
        return QString(c);
    }
    return QStringLiteral("#");
}

QString formatSize(qint64 bytes, AppLanguage language, const QLocale &locale)
{
    if (bytes <= 0) {
        return {};
    }
    if (bytes < 1024 * 1024) {
        return QStringLiteral("%1 %2").arg(qMax<qint64>(1, (bytes + 512) / 1024)).arg(text(Text::KB, language));
    }
    return QStringLiteral("%1 %2").arg(locale.toString(double(bytes) / (1024.0 * 1024.0), 'f', 1),
                                       text(Text::MB, language));
}

// Cover → small JPEG (scaled down to `height`, alpha flattened on white). Empty on failure.
QByteArray thumbnail(const QByteArray &data, int height, int quality)
{
    QImage image = QImage::fromData(data);
    if (image.isNull()) {
        return {};
    }
    if (height > 0 && image.height() > height) {
        image = image.scaledToHeight(height, Qt::SmoothTransformation);
    }
    if (image.hasAlphaChannel()) {
        QImage flat(image.size(), QImage::Format_RGB32);
        flat.fill(Qt::white);
        QPainter painter(&flat);
        painter.drawImage(0, 0, image);
        painter.end();
        image = flat;
    } else if (image.format() != QImage::Format_RGB32 && image.format() != QImage::Format_Grayscale8) {
        image = image.convertToFormat(QImage::Format_RGB32);
    }
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "JPEG", quality)) {
        return {};
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// The catalog structure

struct Group {
    QString name;        // section title
    int top = 0;         // index into tops
    bool special = false;  // "Unknown author" etc.: books go right into the top-level section
    std::optional<QCollatorSortKey> key;
    int rank = 0;        // position in the sorted group list
};

struct Top {
    QString name;
    int order = 0;       // primary order (genre categories; "#" first; special groups last)
    std::optional<QCollatorSortKey> key;
    int rank = 0;
};

struct BookInfo {
    const BookRecord *record = nullptr;
    QStringList authors;
    QStringList genres;
    QString series;
    std::optional<QCollatorSortKey> titleKey;
    std::optional<QCollatorSortKey> seriesKey;
};

struct Placement {
    int book = 0;
    int group = 0;
};

class Builder {
public:
    Builder(const QList<BookRecord> &books, const Options &options, const Callbacks &callbacks)
        : m_books(books), m_options(options), m_callbacks(callbacks), m_language(options.language),
          m_locale(localeFor(options.language)), m_collator(m_locale)
    {
        m_collator.setCaseSensitivity(Qt::CaseInsensitive);
        m_collator.setNumericMode(true);
        m_collator.setIgnorePunctuation(false);
    }

    QByteArray run(QString *error);

private:
    int topFor(const QString &name, int order, bool sortByName);
    int groupFor(const QString &name, int top, bool special);
    void collect();
    void sortAll();
    bool report(int done);
    void writeDescription(QXmlStreamWriter &w);
    void writeSummary(QXmlStreamWriter &w);
    void writeBook(QXmlStreamWriter &w, int book, const Group &group);
    void paragraph(QXmlStreamWriter &w, const QString &s) { w.writeTextElement(QStringLiteral("p"), xmlSafe(s)); }
    QString coverId(int book);

    const QList<BookRecord> &m_books;
    const Options &m_options;
    const Callbacks &m_callbacks;
    AppLanguage m_language;
    QLocale m_locale;
    QCollator m_collator;

    std::vector<BookInfo> m_info;
    std::vector<Group> m_groups;
    std::vector<Top> m_tops;
    QHash<QString, int> m_groupIndex;  // top + '\n' + name → group
    QHash<QString, int> m_topIndex;
    std::vector<Placement> m_placements;

    QSet<QString> m_authorSet;
    QSet<QString> m_seriesSet;
    QSet<QString> m_genreSet;

    QHash<int, QString> m_coverIds;    // book → binary id ("" = none)
    QList<QPair<QString, QByteArray>> m_binaries;
    int m_coverAttempts = 0;
};

int Builder::topFor(const QString &name, int order, bool sortByName)
{
    const QString lookup = QString::number(order) + QLatin1Char('\n') + name;
    const auto it = m_topIndex.constFind(lookup);
    if (it != m_topIndex.constEnd()) {
        return it.value();
    }
    Top top;
    top.name = name;
    top.order = order;
    if (sortByName) {
        top.key = m_collator.sortKey(name);
    }
    m_tops.push_back(std::move(top));
    const int index = int(m_tops.size()) - 1;
    m_topIndex.insert(lookup, index);
    return index;
}

int Builder::groupFor(const QString &name, int top, bool special)
{
    const QString lookup = QString::number(top) + QLatin1Char('\n') + name;
    const auto it = m_groupIndex.constFind(lookup);
    if (it != m_groupIndex.constEnd()) {
        return it.value();
    }
    Group group;
    group.name = name;
    group.top = top;
    group.special = special;
    group.key = m_collator.sortKey(name);
    m_groups.push_back(std::move(group));
    const int index = int(m_groups.size()) - 1;
    m_groupIndex.insert(lookup, index);
    return index;
}

void Builder::collect()
{
    const QStringList categoryOrder = GenreCatalog::categoryKeys();
    m_info.reserve(m_books.size());
    m_placements.reserve(m_books.size() + m_books.size() / 4);

    // Top-level ordering: "#" first (order 0), letters by collator (order 1), special last (order 9);
    // genre categories in the catalog's own order.
    QHash<QString, QString> genreNames;  // code → display name (cache)

    for (const BookRecord &record : m_books) {
        if (record.formatOf > 0) {
            continue;
        }
        BookInfo info;
        info.record = &record;
        info.authors = splitList(record.authors, record.author);
        info.genres = splitList(record.genres, record.genre);
        info.series = record.series.simplified();
        info.titleKey = m_collator.sortKey(record.title.simplified());
        if (!info.series.isEmpty()) {
            info.seriesKey = m_collator.sortKey(info.series);
            m_seriesSet.insert(info.series);
        }
        for (const QString &a : std::as_const(info.authors)) {
            m_authorSet.insert(a);
        }
        for (const QString &g : std::as_const(info.genres)) {
            m_genreSet.insert(g);
        }
        const int book = int(m_info.size());

        switch (m_options.grouping) {
        case Grouping::Author:
            if (info.authors.isEmpty()) {
                const QString name = text(Text::UnknownAuthor, m_language);
                m_placements.push_back({book, groupFor(name, topFor(name, 9, false), true)});
            }
            for (const QString &a : std::as_const(info.authors)) {
                const QString letter = indexLetter(a);
                const bool hash = letter == QLatin1String("#");
                m_placements.push_back({book, groupFor(a, topFor(letter, hash ? 0 : 1, !hash), false)});
            }
            break;
        case Grouping::Series:
            if (info.series.isEmpty()) {
                const QString name = text(Text::NoSeries, m_language);
                m_placements.push_back({book, groupFor(name, topFor(name, 9, false), true)});
            } else {
                const QString letter = indexLetter(info.series);
                const bool hash = letter == QLatin1String("#");
                m_placements.push_back({book, groupFor(info.series, topFor(letter, hash ? 0 : 1, !hash), false)});
            }
            break;
        case Grouping::Genre:
            if (info.genres.isEmpty()) {
                const QString name = text(Text::NoGenre, m_language);
                m_placements.push_back({book, groupFor(name, topFor(name, 1 << 20, false), true)});
            }
            for (const QString &code : std::as_const(info.genres)) {
                auto cached = genreNames.constFind(code);
                if (cached == genreNames.constEnd()) {
                    cached = genreNames.insert(code, GenreCatalog::displayName(code, m_language));
                }
                const QString category = GenreCatalog::categoryKey(code);
                const int order = int(categoryOrder.indexOf(category));
                const int top = topFor(GenreCatalog::categoryNameForKey(category, m_language),
                                       order < 0 ? int(categoryOrder.size()) : order, false);
                m_placements.push_back({book, groupFor(cached.value(), top, false)});
            }
            break;
        }
        m_info.push_back(std::move(info));
    }
}

void Builder::sortAll()
{
    // Tops
    std::vector<int> tops(m_tops.size());
    for (size_t i = 0; i < tops.size(); ++i) {
        tops[i] = int(i);
    }
    std::sort(tops.begin(), tops.end(), [this](int a, int b) {
        const Top &x = m_tops[a];
        const Top &y = m_tops[b];
        if (x.order != y.order) {
            return x.order < y.order;
        }
        if (x.key && y.key) {
            const int c = x.key->compare(*y.key);
            if (c != 0) {
                return c < 0;
            }
        }
        return x.name < y.name;
    });
    for (size_t i = 0; i < tops.size(); ++i) {
        m_tops[tops[i]].rank = int(i);
    }

    // Groups
    std::vector<int> groups(m_groups.size());
    for (size_t i = 0; i < groups.size(); ++i) {
        groups[i] = int(i);
    }
    std::sort(groups.begin(), groups.end(), [this](int a, int b) {
        const Group &x = m_groups[a];
        const Group &y = m_groups[b];
        const int tx = m_tops[x.top].rank;
        const int ty = m_tops[y.top].rank;
        if (tx != ty) {
            return tx < ty;
        }
        const int c = x.key->compare(*y.key);
        if (c != 0) {
            return c < 0;
        }
        return x.name < y.name;
    });
    for (size_t i = 0; i < groups.size(); ++i) {
        m_groups[groups[i]].rank = int(i);
    }

    // Books within a group: series (books in a series first), series number, title.
    const bool bySeries = m_options.grouping == Grouping::Series;
    std::stable_sort(m_placements.begin(), m_placements.end(), [this, bySeries](const Placement &a, const Placement &b) {
        const int ga = m_groups[a.group].rank;
        const int gb = m_groups[b.group].rank;
        if (ga != gb) {
            return ga < gb;
        }
        const BookInfo &x = m_info[a.book];
        const BookInfo &y = m_info[b.book];
        if (!bySeries) {
            if (x.seriesKey.has_value() != y.seriesKey.has_value()) {
                return x.seriesKey.has_value();
            }
            if (x.seriesKey) {
                const int c = x.seriesKey->compare(*y.seriesKey);
                if (c != 0) {
                    return c < 0;
                }
            }
        }
        if (x.series == y.series && x.record->seriesNumber != y.record->seriesNumber) {
            // unnumbered books after the numbered ones
            const int nx = x.record->seriesNumber > 0 ? x.record->seriesNumber : INT_MAX;
            const int ny = y.record->seriesNumber > 0 ? y.record->seriesNumber : INT_MAX;
            if (nx != ny) {
                return nx < ny;
            }
        }
        const int c = x.titleKey->compare(*y.titleKey);
        if (c != 0) {
            return c < 0;
        }
        return a.book < b.book;
    });
}

bool Builder::report(int done)
{
    if (!m_callbacks.progress) {
        return true;
    }
    return m_callbacks.progress(done, int(m_placements.size()));
}

void Builder::writeDescription(QXmlStreamWriter &w)
{
    const QDate date = m_options.date.isValid() ? m_options.date : QDate::currentDate();
    const QString title = m_options.title.simplified().isEmpty() ? text(Text::DefaultTitle, m_language)
                                                                 : m_options.title.simplified();
    const QString iso = date.toString(Qt::ISODate);

    w.writeStartElement(QStringLiteral("description"));

    w.writeStartElement(QStringLiteral("title-info"));
    w.writeTextElement(QStringLiteral("genre"), QStringLiteral("reference"));
    w.writeStartElement(QStringLiteral("author"));
    w.writeTextElement(QStringLiteral("nickname"), QStringLiteral("libkeeper"));
    w.writeEndElement();
    w.writeTextElement(QStringLiteral("book-title"), xmlSafe(title));
    w.writeStartElement(QStringLiteral("annotation"));
    paragraph(w, QStringLiteral("%1: %2. %3: %4.")
                     .arg(text(Text::Books, m_language), m_locale.toString(qsizetype(m_info.size())),
                          text(Text::Authors, m_language), m_locale.toString(m_authorSet.size())));
    w.writeEndElement();
    w.writeStartElement(QStringLiteral("date"));
    w.writeAttribute(QStringLiteral("value"), iso);
    w.writeCharacters(iso);
    w.writeEndElement();
    w.writeTextElement(QStringLiteral("lang"), Strings::languageCode(m_language));
    w.writeEndElement();  // title-info

    w.writeStartElement(QStringLiteral("document-info"));
    w.writeStartElement(QStringLiteral("author"));
    w.writeTextElement(QStringLiteral("nickname"), QStringLiteral("libkeeper"));
    w.writeEndElement();
    w.writeTextElement(QStringLiteral("program-used"), QStringLiteral("libkeeper"));
    w.writeStartElement(QStringLiteral("date"));
    w.writeAttribute(QStringLiteral("value"), iso);
    w.writeCharacters(iso);
    w.writeEndElement();
    w.writeTextElement(QStringLiteral("id"), QUuid::createUuid().toString(QUuid::WithoutBraces));
    w.writeTextElement(QStringLiteral("version"), QStringLiteral("1.0"));
    w.writeEndElement();  // document-info

    w.writeEndElement();  // description
}

void Builder::writeSummary(QXmlStreamWriter &w)
{
    const QDate date = m_options.date.isValid() ? m_options.date : QDate::currentDate();
    w.writeStartElement(QStringLiteral("section"));
    w.writeStartElement(QStringLiteral("title"));
    paragraph(w, text(Text::Summary, m_language));
    w.writeEndElement();
    const auto line = [&](Text label, qsizetype n) {
        paragraph(w, QStringLiteral("%1: %2").arg(text(label, m_language), m_locale.toString(n)));
    };
    line(Text::Books, qsizetype(m_info.size()));
    line(Text::Authors, m_authorSet.size());
    line(Text::Series, m_seriesSet.size());
    line(Text::Genres, m_genreSet.size());
    const Text grouping = m_options.grouping == Grouping::Series ? Text::BySeries
                          : m_options.grouping == Grouping::Genre ? Text::ByGenre
                                                                  : Text::ByAuthor;
    paragraph(w, QStringLiteral("%1: %2").arg(text(Text::Grouping, m_language), text(grouping, m_language)));
    paragraph(w, QStringLiteral("%1: %2").arg(text(Text::Generated, m_language),
                                              m_locale.toString(date, QLocale::LongFormat)));
    w.writeEndElement();  // section
}

QString Builder::coverId(int book)
{
    const auto it = m_coverIds.constFind(book);
    if (it != m_coverIds.constEnd()) {
        return it.value();
    }
    QString id;
    if (m_coverAttempts < m_options.maxCovers) {
        ++m_coverAttempts;
        const QByteArray jpeg = thumbnail(m_callbacks.coverImage(*m_info[book].record), m_options.coverHeight,
                                          m_options.coverQuality);
        if (!jpeg.isEmpty()) {
            id = QStringLiteral("cover_%1").arg(m_binaries.size() + 1);
            m_binaries.append({id, jpeg.toBase64()});
        }
    }
    m_coverIds.insert(book, id);
    return id;
}

void Builder::writeBook(QXmlStreamWriter &w, int book, const Group &group)
{
    const BookInfo &info = m_info[book];
    const BookRecord &r = *info.record;

    const QString title = r.title.simplified();
    w.writeTextElement(QStringLiteral("subtitle"), xmlSafe(title.isEmpty() ? QStringLiteral("—") : title));

    if (m_options.includeCovers && m_callbacks.coverImage) {
        const QString id = coverId(book);
        if (!id.isEmpty()) {
            w.writeEmptyElement(QStringLiteral("image"));
            w.writeAttribute(QString::fromLatin1(kXlink), QStringLiteral("href"), QLatin1Char('#') + id);
        }
    }

    const QString sep = QStringLiteral(": ");
    if (!info.series.isEmpty() && !(m_options.grouping == Grouping::Series && r.seriesNumber <= 0)) {
        QString s = info.series;
        if (r.seriesNumber > 0) {
            s += QStringLiteral(" #") + QString::number(r.seriesNumber);
        }
        paragraph(w, text(Text::LabelSeries, m_language) + sep + s);
    }
    if (m_options.grouping != Grouping::Author || info.authors.size() > 1 || group.special) {
        if (!info.authors.isEmpty()) {
            paragraph(w, text(Text::LabelAuthors, m_language) + sep + info.authors.join(QStringLiteral(", ")));
        }
    }
    if (!info.genres.isEmpty()) {
        QStringList names;
        names.reserve(info.genres.size());
        for (const QString &code : info.genres) {
            names << GenreCatalog::displayName(code, m_language);
        }
        paragraph(w, text(Text::LabelGenres, m_language) + sep + names.join(QStringLiteral(", ")));
    }

    QStringList details;
    if (r.yearOfPublication > 0) {
        details << text(Text::LabelYear, m_language) + sep + QString::number(r.yearOfPublication);
    }
    if (!r.language.trimmed().isEmpty()) {
        details << text(Text::LabelLanguage, m_language) + sep + r.language.trimmed();
    }
    QString formats = r.formats.trimmed().isEmpty() ? r.format.trimmed() : r.formats.trimmed();
    formats.replace(QLatin1Char(','), QStringLiteral(", "));
    if (!formats.isEmpty()) {
        details << text(Text::LabelFormat, m_language) + sep + formats;
    }
    const QString size = formatSize(r.bookSize, m_language, m_locale);
    if (!size.isEmpty()) {
        details << text(Text::LabelSize, m_language) + sep + size;
    }
    if (!details.isEmpty()) {
        paragraph(w, details.join(QStringLiteral("; ")));
    }

    if (m_options.includeAnnotations) {
        const QString annotation = m_callbacks.annotation ? m_callbacks.annotation(r) : r.annotation;
        if (!annotation.trimmed().isEmpty()) {
            w.writeStartElement(QStringLiteral("cite"));
            bool any = false;
            for (const QString &line : annotation.split(QLatin1Char('\n'))) {
                const QString t = line.simplified();
                if (!t.isEmpty()) {
                    paragraph(w, t);
                    any = true;
                }
            }
            if (!any) {
                paragraph(w, annotation.simplified());
            }
            w.writeEndElement();
        }
    }
    w.writeEmptyElement(QStringLiteral("empty-line"));
    w.writeCharacters(QStringLiteral("\n"));  // a line per book keeps the file readable
}

QByteArray Builder::run(QString *error)
{
    collect();
    sortAll();

    QByteArray out;
    out.reserve(qsizetype(m_placements.size()) * 400 + 4096);
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    QXmlStreamWriter w(&buffer);
    w.setAutoFormatting(false);
    w.writeStartDocument();
    w.writeCharacters(QStringLiteral("\n"));
    w.writeStartElement(QStringLiteral("FictionBook"));
    w.writeDefaultNamespace(QStringLiteral("http://www.gribuser.ru/xml/fictionbook/2.0"));
    w.writeNamespace(QString::fromLatin1(kXlink), QStringLiteral("l"));

    writeDescription(w);

    w.writeStartElement(QStringLiteral("body"));
    w.writeStartElement(QStringLiteral("title"));
    paragraph(w, m_options.title.simplified().isEmpty() ? text(Text::DefaultTitle, m_language)
                                                        : m_options.title.simplified());
    w.writeEndElement();

    writeSummary(w);

    int currentTop = -1;
    int currentGroup = -1;
    for (size_t i = 0; i < m_placements.size(); ++i) {
        if (i % 500 == 0 && !report(int(i))) {
            if (error) {
                *error = QStringLiteral("Cancelled");
            }
            return {};
        }
        const Placement &p = m_placements[i];
        const Group &group = m_groups[p.group];
        if (p.group != currentGroup) {
            if (currentGroup >= 0 && !m_groups[currentGroup].special) {
                w.writeEndElement();  // group section
            }
            if (group.top != currentTop) {
                if (currentTop >= 0) {
                    w.writeEndElement();  // top section
                }
                w.writeStartElement(QStringLiteral("section"));
                w.writeStartElement(QStringLiteral("title"));
                paragraph(w, m_tops[group.top].name);
                w.writeEndElement();
                currentTop = group.top;
            }
            if (!group.special) {
                w.writeStartElement(QStringLiteral("section"));
                w.writeStartElement(QStringLiteral("title"));
                paragraph(w, group.name);
                w.writeEndElement();
            }
            currentGroup = p.group;
        }
        writeBook(w, p.book, group);
    }
    if (currentGroup >= 0 && !m_groups[currentGroup].special) {
        w.writeEndElement();
    }
    if (currentTop >= 0) {
        w.writeEndElement();
    }
    w.writeEndElement();  // body

    for (const auto &[id, base64] : std::as_const(m_binaries)) {
        w.writeStartElement(QStringLiteral("binary"));
        w.writeAttribute(QStringLiteral("id"), id);
        w.writeAttribute(QStringLiteral("content-type"), QStringLiteral("image/jpeg"));
        w.writeCharacters(QString::fromLatin1(base64));
        w.writeEndElement();
    }

    w.writeEndElement();  // FictionBook
    w.writeEndDocument();
    report(int(m_placements.size()));
    if (w.hasError()) {
        if (error) {
            *error = QStringLiteral("Could not write the catalog");
        }
        return {};
    }
    buffer.close();
    return out;
}

} // namespace

Grouping groupingFromString(const QString &name)
{
    const QString n = name.trimmed().toLower();
    if (n == QLatin1String("series")) {
        return Grouping::Series;
    }
    if (n == QLatin1String("genre")) {
        return Grouping::Genre;
    }
    return Grouping::Author;
}

QString groupingName(Grouping grouping)
{
    switch (grouping) {
    case Grouping::Series:
        return QStringLiteral("series");
    case Grouping::Genre:
        return QStringLiteral("genre");
    case Grouping::Author:
    default:
        return QStringLiteral("author");
    }
}

QByteArray buildFb2(const QList<BookRecord> &books, const Options &options, const Callbacks &callbacks, QString *error)
{
    Builder builder(books, options, callbacks);
    return builder.run(error);
}

QByteArray build(const QList<BookRecord> &books, const Options &options, const Callbacks &callbacks,
                 const QString &outputFormat, QString *error)
{
    const QString format = outputFormat.trimmed().toLower();
    if (!format.isEmpty() && format != QLatin1String("fb2") && !EbookConverter::supportsFormat(format)) {
        if (error) {
            *error = QStringLiteral("Unsupported catalog format: %1").arg(outputFormat);
        }
        return {};
    }
    const QByteArray fb2 = buildFb2(books, options, callbacks, error);
    if (fb2.isEmpty() || format.isEmpty() || format == QLatin1String("fb2")) {
        return fb2;
    }
    QString convertError;
    const QByteArray result = EbookConverter::convert(fb2, QStringLiteral("fb2"), format, nullptr, &convertError);
    if (result.isEmpty() && error) {
        *error = convertError.isEmpty() ? QStringLiteral("Conversion failed") : convertError;
    }
    return result;
}

} // namespace LibraryCatalog
