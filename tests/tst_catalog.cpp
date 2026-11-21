// Tests for LibraryCatalog: the library catalog as an FB2 e-book (and EPUB / AZW3 through
// EbookConverter).

#include "ebook_converter.h"
#include "ebook_model.h"
#include "epub_reader.h"
#include "genre_catalog.h"
#include "library_catalog.h"

#include <QBuffer>
#include <QElapsedTimer>
#include <QImage>
#include <QXmlStreamReader>
#include <QtTest>

namespace {

BookRecord book(int id, const QStringList &authors, const QString &title, const QString &series = {},
                int number = 0, const QStringList &genres = {QStringLiteral("sf")})
{
    BookRecord r;
    r.id = id;
    r.authors = authors;
    r.author = authors.join(QStringLiteral(", "));
    r.title = title;
    r.series = series;
    r.seriesNumber = number;
    r.genres = genres;
    r.genre = genres.join(QStringLiteral(", "));
    r.yearOfPublication = 1900 + id;
    r.language = id % 2 ? QStringLiteral("ru") : QStringLiteral("en");
    r.bookSize = 1000 * id + 300000;
    r.annotation = QStringLiteral("Annotation of %1.\nSecond paragraph.").arg(title);
    return r;
}

QList<BookRecord> sampleBooks()
{
    const QString pushkin = QStringLiteral("Пушкин Александр");
    const QString tolstoy = QStringLiteral("Толстой Лев");
    const QString asimov = QStringLiteral("Asimov Isaac");
    QList<BookRecord> books;
    books << book(1, {tolstoy}, QStringLiteral("Война и мир"), {}, 0, {QStringLiteral("prose_classic")});
    books << book(2, {pushkin}, QStringLiteral("Капитанская дочка"), {}, 0, {QStringLiteral("prose_classic")});
    books << book(3, {tolstoy}, QStringLiteral("Анна Каренина"), {}, 0, {QStringLiteral("prose_classic")});
    books << book(4, {asimov}, QStringLiteral("I, Robot"));
    books << book(5, {asimov}, QStringLiteral("Foundation and Empire"), QStringLiteral("Foundation"), 2);
    books << book(6, {asimov}, QStringLiteral("Foundation"), QStringLiteral("Foundation"), 1);
    books << book(7, {QStringLiteral("Bradbury Ray")}, QStringLiteral("Fahrenheit 451"));
    books << book(8, {QStringLiteral("Austen Jane")}, QStringLiteral("Pride & <Prejudice>"), {}, 0,
                  {QStringLiteral("love_history")});
    books << book(9, {QStringLiteral("Ёлкин Иван")}, QStringLiteral("Ёлка"), {}, 0, {});
    books << book(10, {}, QStringLiteral("Anonymous tales"), {}, 0, {QStringLiteral("folklore")});
    books << book(11, {QStringLiteral("Стругацкий Аркадий"), QStringLiteral("Стругацкий Борис")},
                  QStringLiteral("Пикник на обочине"));
    BookRecord other = book(12, {asimov}, QStringLiteral("Foundation"), QStringLiteral("Foundation"), 1);
    other.formatOf = 6;  // another format of book 6: not listed
    books << other;
    return books;
}

// One section as read back from the FB2.
struct Section {
    QString title;
    QStringList books;  // <subtitle>s
    QList<Section> children;
};

struct ParsedFb2 {
    bool wellFormed = false;
    QString error;
    QString bookTitle;
    QString genre;
    QString lang;
    QList<Section> sections;
    QStringList binaryIds;
    QStringList imageRefs;
    QList<QByteArray> binaries;
};

QString readTitle(QXmlStreamReader &xml)
{
    QStringList parts;
    while (xml.readNextStartElement()) {
        parts << xml.readElementText(QXmlStreamReader::IncludeChildElements).simplified();
    }
    return parts.join(QLatin1Char(' '));
}

void readSection(QXmlStreamReader &xml, Section *section, ParsedFb2 *out)
{
    while (xml.readNextStartElement()) {
        const auto name = xml.name();
        if (name == QLatin1String("title")) {
            section->title = readTitle(xml);
        } else if (name == QLatin1String("section")) {
            Section child;
            readSection(xml, &child, out);
            section->children << child;
        } else if (name == QLatin1String("subtitle")) {
            section->books << xml.readElementText(QXmlStreamReader::IncludeChildElements);
        } else if (name == QLatin1String("image")) {
            out->imageRefs << xml.attributes().value(QStringLiteral("http://www.w3.org/1999/xlink"), QStringLiteral("href")).toString();
            xml.skipCurrentElement();
        } else {
            xml.skipCurrentElement();
        }
    }
}

ParsedFb2 parse(const QByteArray &fb2)
{
    ParsedFb2 out;
    QXmlStreamReader xml(fb2);
    if (!xml.readNextStartElement() || xml.name() != QLatin1String("FictionBook")) {
        out.error = QStringLiteral("no FictionBook root");
        return out;
    }
    while (xml.readNextStartElement()) {
        if (xml.name() == QLatin1String("description")) {
            while (xml.readNextStartElement()) {
                if (xml.name() == QLatin1String("title-info")) {
                    while (xml.readNextStartElement()) {
                        if (xml.name() == QLatin1String("book-title")) {
                            out.bookTitle = xml.readElementText();
                        } else if (xml.name() == QLatin1String("genre")) {
                            out.genre = xml.readElementText();
                        } else if (xml.name() == QLatin1String("lang")) {
                            out.lang = xml.readElementText();
                        } else {
                            xml.skipCurrentElement();
                        }
                    }
                } else {
                    xml.skipCurrentElement();
                }
            }
        } else if (xml.name() == QLatin1String("body")) {
            Section body;
            readSection(xml, &body, &out);
            out.sections = body.children;
        } else if (xml.name() == QLatin1String("binary")) {
            out.binaryIds << xml.attributes().value(QStringLiteral("id")).toString();
            out.binaries << QByteArray::fromBase64(xml.readElementText().toLatin1());
        } else {
            xml.skipCurrentElement();
        }
    }
    while (!xml.atEnd()) {
        xml.readNext();
    }
    out.wellFormed = !xml.hasError();
    if (xml.hasError()) {
        out.error = xml.errorString();
    }
    return out;
}

const Section *findSection(const QList<Section> &sections, const QString &title)
{
    for (const Section &s : sections) {
        if (s.title == title) {
            return &s;
        }
        if (const Section *found = findSection(s.children, title)) {
            return found;
        }
    }
    return nullptr;
}

int indexOf(const QList<Section> &sections, const QString &title)
{
    for (int i = 0; i < sections.size(); ++i) {
        if (sections.at(i).title == title) {
            return i;
        }
    }
    return -1;
}

QByteArray pngImage(int width, int height)
{
    QImage image(width, height, QImage::Format_ARGB32);
    image.fill(qRgba(200, 30, 30, 128));
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return out;
}

} // namespace

class TestCatalog : public QObject {
    Q_OBJECT

private slots:
    void groupingNames();
    void byAuthor();
    void bySeries();
    void byGenre();
    void russianHeadings();
    void covers();
    void annotationCallbackAndCancel();
    void convertToEpubAndAzw3();
    void unsupportedFormat();
    void largeCatalogTiming();
};

void TestCatalog::groupingNames()
{
    using LibraryCatalog::Grouping;
    QCOMPARE(LibraryCatalog::groupingFromString(QStringLiteral("Series")), Grouping::Series);
    QCOMPARE(LibraryCatalog::groupingFromString(QStringLiteral("genre")), Grouping::Genre);
    QCOMPARE(LibraryCatalog::groupingFromString(QStringLiteral("author")), Grouping::Author);
    QCOMPARE(LibraryCatalog::groupingFromString(QStringLiteral("???")), Grouping::Author);
    QCOMPARE(LibraryCatalog::groupingName(Grouping::Genre), QStringLiteral("genre"));
}

void TestCatalog::byAuthor()
{
    LibraryCatalog::Options options;
    options.title = QStringLiteral("My <library> & co");
    options.date = QDate(2026, 11, 21);
    QString error;
    const QByteArray fb2 = LibraryCatalog::buildFb2(sampleBooks(), options, {}, &error);
    QVERIFY2(!fb2.isEmpty(), qPrintable(error));

    const ParsedFb2 doc = parse(fb2);
    QVERIFY2(doc.wellFormed, qPrintable(doc.error));
    QCOMPARE(doc.bookTitle, options.title);
    QCOMPARE(doc.genre, QStringLiteral("reference"));
    QCOMPARE(doc.lang, QStringLiteral("en"));
    QVERIFY(fb2.contains("Pride &amp; &lt;Prejudice&gt;"));
    QVERIFY(fb2.contains("My &lt;library&gt; &amp; co"));
    QVERIFY(fb2.contains("2026-11-21"));

    // Summary first, then letters; "Unknown author" last.
    QVERIFY(doc.sections.size() > 3);
    QCOMPARE(doc.sections.first().title, QStringLiteral("Summary"));
    QVERIFY(fb2.contains("Books: 11"));    // the formatOf record is not counted
    QVERIFY(fb2.contains("Authors: 8"));
    QCOMPARE(doc.sections.last().title, QStringLiteral("Unknown author"));
    QCOMPARE(doc.sections.last().books, QStringList{QStringLiteral("Anonymous tales")});

    QStringList letters;
    for (int i = 1; i < doc.sections.size() - 1; ++i) {
        letters << doc.sections.at(i).title;
    }
    // Latin and Cyrillic letters each in alphabetical order; Ё is filed under Е.
    QVERIFY2(letters.indexOf(QStringLiteral("A")) < letters.indexOf(QStringLiteral("B")), qPrintable(letters.join(' ')));
    QVERIFY(letters.indexOf(QStringLiteral("A")) >= 0);
    QVERIFY(letters.indexOf(QStringLiteral("Е")) >= 0);
    QVERIFY(letters.indexOf(QStringLiteral("Е")) < letters.indexOf(QStringLiteral("П")));
    QVERIFY(letters.indexOf(QStringLiteral("П")) < letters.indexOf(QStringLiteral("С")));
    QVERIFY(letters.indexOf(QStringLiteral("С")) < letters.indexOf(QStringLiteral("Т")));
    QVERIFY(!letters.contains(QStringLiteral("Ё")));
    QCOMPARE(letters.size(), QSet<QString>(letters.begin(), letters.end()).size());  // no duplicates

    // Authors within "A": Asimov before Austen.
    const Section *a = findSection(doc.sections, QStringLiteral("A"));
    QVERIFY(a);
    QCOMPARE(a->children.size(), 2);
    QCOMPARE(a->children.at(0).title, QStringLiteral("Asimov Isaac"));
    QCOMPARE(a->children.at(1).title, QStringLiteral("Austen Jane"));
    // Series books first (by number), then the rest by title; the duplicate format is skipped.
    QCOMPARE(a->children.at(0).books, (QStringList{QStringLiteral("Foundation"), QStringLiteral("Foundation and Empire"),
                                                   QStringLiteral("I, Robot")}));
    QCOMPARE(a->children.at(1).books, QStringList{QStringLiteral("Pride & <Prejudice>")});

    const Section *tolstoy = findSection(doc.sections, QStringLiteral("Толстой Лев"));
    QVERIFY(tolstoy);
    QCOMPARE(tolstoy->books, (QStringList{QStringLiteral("Анна Каренина"), QStringLiteral("Война и мир")}));
    QVERIFY(findSection(findSection(doc.sections, QStringLiteral("Е"))->children, QStringLiteral("Ёлкин Иван")));

    // A book with two authors is under both.
    const Section *s = findSection(doc.sections, QStringLiteral("С"));
    QVERIFY(s);
    QCOMPARE(s->children.size(), 2);
    QCOMPARE(s->children.at(0).books, QStringList{QStringLiteral("Пикник на обочине")});
    QCOMPARE(s->children.at(1).books, QStringList{QStringLiteral("Пикник на обочине")});

    // Details and annotation.
    QVERIFY(fb2.contains("<p>Series: Foundation #2</p>"));
    QVERIFY(fb2.contains("Annotation of Foundation.</p><p>Second paragraph.</p>"));
    QVERIFY(fb2.contains(GenreCatalog::displayName(QStringLiteral("love_history"), AppLanguage::English).toUtf8()));
    QVERIFY(fb2.contains("Year: 1907; Language: ru; Format: fb2; Size: 300 KB"));

    // Without annotations.
    options.includeAnnotations = false;
    const QByteArray plain = LibraryCatalog::buildFb2(sampleBooks(), options);
    QVERIFY(!plain.contains("Annotation of"));
    QVERIFY(parse(plain).wellFormed);
}

void TestCatalog::bySeries()
{
    LibraryCatalog::Options options;
    options.grouping = LibraryCatalog::Grouping::Series;
    const QByteArray fb2 = LibraryCatalog::buildFb2(sampleBooks(), options);
    const ParsedFb2 doc = parse(fb2);
    QVERIFY2(doc.wellFormed, qPrintable(doc.error));
    QCOMPARE(doc.sections.size(), 3);  // Summary, F, Not in a series
    QCOMPARE(doc.sections.at(1).title, QStringLiteral("F"));
    QCOMPARE(doc.sections.at(1).children.size(), 1);
    QCOMPARE(doc.sections.at(1).children.at(0).title, QStringLiteral("Foundation"));
    QCOMPARE(doc.sections.at(1).children.at(0).books,
             (QStringList{QStringLiteral("Foundation"), QStringLiteral("Foundation and Empire")}));
    QCOMPARE(doc.sections.at(2).title, QStringLiteral("Not in a series"));
    QCOMPARE(doc.sections.at(2).books.size(), 9);
    QVERIFY(fb2.contains("Authors: Asimov Isaac"));
}

void TestCatalog::byGenre()
{
    LibraryCatalog::Options options;
    options.grouping = LibraryCatalog::Grouping::Genre;
    const QByteArray fb2 = LibraryCatalog::buildFb2(sampleBooks(), options);
    const ParsedFb2 doc = parse(fb2);
    QVERIFY2(doc.wellFormed, qPrintable(doc.error));
    const QString sf = GenreCatalog::displayName(QStringLiteral("sf"), AppLanguage::English);
    const Section *sfSection = findSection(doc.sections, sf);
    QVERIFY(sfSection);
    QCOMPARE(sfSection->books.size(), 5);
    const QString sfCategory = GenreCatalog::categoryName(QStringLiteral("sf"), AppLanguage::English);
    QVERIFY(indexOf(doc.sections, sfCategory) > 0);
    QCOMPARE(doc.sections.last().title, QStringLiteral("No genre"));
    QCOMPARE(doc.sections.last().books, QStringList{QStringLiteral("Ёлка")});
}

void TestCatalog::russianHeadings()
{
    LibraryCatalog::Options options;
    options.language = AppLanguage::Russian;
    const QByteArray fb2 = LibraryCatalog::buildFb2(sampleBooks(), options);
    const ParsedFb2 doc = parse(fb2);
    QVERIFY2(doc.wellFormed, qPrintable(doc.error));
    QCOMPARE(doc.bookTitle, QStringLiteral("Каталог библиотеки"));
    QCOMPARE(doc.lang, QStringLiteral("ru"));
    QCOMPARE(doc.sections.first().title, QStringLiteral("Сводка"));
    QCOMPARE(doc.sections.last().title, QStringLiteral("Автор не указан"));
    QVERIFY(fb2.contains(QStringLiteral("Серия: Foundation #1").toUtf8()));
}

void TestCatalog::covers()
{
    const QByteArray png = pngImage(600, 900);
    int calls = 0;
    LibraryCatalog::Callbacks callbacks;
    callbacks.coverImage = [&](const BookRecord &record) {
        ++calls;
        return record.id == 3 ? QByteArray("not an image") : png;
    };
    LibraryCatalog::Options options;
    options.includeCovers = true;
    QByteArray fb2 = LibraryCatalog::buildFb2(sampleBooks(), options, callbacks);
    ParsedFb2 doc = parse(fb2);
    QVERIFY2(doc.wellFormed, qPrintable(doc.error));
    QCOMPARE(calls, 11);                 // once per book, even for the book with two authors
    QCOMPARE(doc.binaryIds.size(), 10);  // one unreadable image
    QCOMPARE(doc.imageRefs.size(), 11);  // the two-author book shows its cover twice
    for (const QString &ref : std::as_const(doc.imageRefs)) {
        QVERIFY(ref.startsWith(QLatin1Char('#')));
        QVERIFY(doc.binaryIds.contains(ref.mid(1)));
    }
    const QImage thumb = QImage::fromData(doc.binaries.first());
    QCOMPARE(thumb.height(), 200);
    QCOMPARE(thumb.width(), 133);
    QVERIFY(doc.binaries.first().startsWith("\xFF\xD8"));  // JPEG
    QVERIFY(fb2.contains("content-type=\"image/jpeg\""));

    // Capped.
    calls = 0;
    options.maxCovers = 2;
    fb2 = LibraryCatalog::buildFb2(sampleBooks(), options, callbacks);
    doc = parse(fb2);
    QVERIFY(doc.wellFormed);
    QCOMPARE(calls, 2);
    QCOMPARE(doc.binaryIds.size(), 2);

    // Off.
    calls = 0;
    options.includeCovers = false;
    fb2 = LibraryCatalog::buildFb2(sampleBooks(), options, callbacks);
    QCOMPARE(calls, 0);
    QVERIFY(!fb2.contains("<binary"));
}

void TestCatalog::annotationCallbackAndCancel()
{
    LibraryCatalog::Callbacks callbacks;
    callbacks.annotation = [](const BookRecord &record) {
        return QStringLiteral("From callback %1 \x01 <b>").arg(record.id);
    };
    QByteArray fb2 = LibraryCatalog::buildFb2(sampleBooks(), {}, callbacks);
    QVERIFY(parse(fb2).wellFormed);
    QVERIFY(fb2.contains("From callback 6  &lt;b&gt;"));  // control character dropped
    QVERIFY(!fb2.contains("Annotation of"));

    callbacks.progress = [](int done, int total) {
        Q_UNUSED(done);
        Q_UNUSED(total);
        return false;
    };
    QString error;
    fb2 = LibraryCatalog::buildFb2(sampleBooks(), {}, callbacks, &error);
    QVERIFY(fb2.isEmpty());
    QVERIFY(!error.isEmpty());
}

void TestCatalog::convertToEpubAndAzw3()
{
    LibraryCatalog::Options options;
    options.title = QStringLiteral("Catalog & more");
    options.includeCovers = true;
    LibraryCatalog::Callbacks callbacks;
    const QByteArray png = pngImage(300, 450);
    callbacks.coverImage = [&](const BookRecord &) { return png; };

    QString error;
    const QByteArray fb2 = LibraryCatalog::build(sampleBooks(), options, callbacks, QStringLiteral("fb2"), &error);
    QVERIFY2(parse(fb2).wellFormed, qPrintable(error));

    const QByteArray epub = LibraryCatalog::build(sampleBooks(), options, callbacks, QStringLiteral("epub"), &error);
    QVERIFY2(!epub.isEmpty(), qPrintable(error));
    QVERIFY(epub.startsWith("PK"));
    Ebook::Book book;
    QVERIFY2(EpubReader::read(epub, &book, &error), qPrintable(error));
    QCOMPARE(book.metadata.title, options.title);
    QStringList top;
    for (const Ebook::TocEntry &entry : std::as_const(book.toc)) {
        top << entry.title;
    }
    QVERIFY2(top.contains(QStringLiteral("Summary")), qPrintable(top.join(QLatin1Char('|'))));
    QVERIFY2(top.contains(QStringLiteral("A")), qPrintable(top.join(QLatin1Char('|'))));
    QVERIFY(top.contains(QStringLiteral("Т")));
    for (const Ebook::TocEntry &entry : std::as_const(book.toc)) {
        if (entry.title == QLatin1String("A")) {
            QCOMPARE(entry.children.size(), 2);
            QCOMPARE(entry.children.at(0).title, QStringLiteral("Asimov Isaac"));
            QVERIFY(entry.children.at(0).children.isEmpty());  // books are not TOC entries
        }
    }
    QVERIFY(book.images.size() >= 11);

    const QByteArray azw3 = LibraryCatalog::build(sampleBooks(), options, callbacks, QStringLiteral("azw3"), &error);
    QVERIFY2(!azw3.isEmpty(), qPrintable(error));
    QCOMPARE(azw3.mid(60, 8), QByteArray("BOOKMOBI"));

    // LIBKEEPER_CATALOG_DUMP=<dir>: keep the outputs for a look in a reader / Calibre.
    if (!qEnvironmentVariableIsEmpty("LIBKEEPER_CATALOG_DUMP")) {
        const QString dir = qEnvironmentVariable("LIBKEEPER_CATALOG_DUMP");
        for (const auto &[name, bytes] : {std::pair{"catalog.fb2", fb2}, std::pair{"catalog.epub", epub},
                                          std::pair{"catalog.azw3", azw3}}) {
            QFile file(dir + QLatin1Char('/') + QLatin1String(name));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(bytes);
        }
    }
}

void TestCatalog::unsupportedFormat()
{
    QString error;
    QVERIFY(LibraryCatalog::build(sampleBooks(), {}, {}, QStringLiteral("pdf"), &error).isEmpty());
    QVERIFY(!error.isEmpty());
}

void TestCatalog::largeCatalogTiming()
{
    const QStringList first{QStringLiteral("Ivan"), QStringLiteral("John"), QStringLiteral("Мария"),
                            QStringLiteral("Пётр"), QStringLiteral("Anna")};
    const QStringList last{QStringLiteral("Smith"), QStringLiteral("Иванов"), QStringLiteral("Brown"),
                           QStringLiteral("Ёжиков"), QStringLiteral("Zhukov"), QStringLiteral("Яковлев"),
                           QStringLiteral("O'Neil"), QStringLiteral("Кузнецов")};
    QList<BookRecord> books;
    books.reserve(50000);
    for (int i = 0; i < 50000; ++i) {
        BookRecord r;
        r.id = i + 1;
        const int authorNo = i % 9000;
        r.authors = {QStringLiteral("%1%2 %3").arg(last.at(authorNo % last.size())).arg(authorNo).arg(first.at(authorNo % first.size()))};
        if (i % 7 == 0) {
            r.authors << QStringLiteral("Co %1").arg(i % 300);
        }
        r.author = r.authors.join(QStringLiteral(", "));
        r.title = QStringLiteral("Книга номер %1 <%2>").arg(i).arg(i % 13);
        if (i % 3 == 0) {
            r.series = QStringLiteral("Series %1").arg(i % 2000);
            r.seriesNumber = i % 20;
        }
        r.genres = {i % 2 ? QStringLiteral("sf") : QStringLiteral("detective")};
        r.genre = r.genres.join(QString());
        r.yearOfPublication = 1950 + i % 70;
        r.language = QStringLiteral("ru");
        r.bookSize = 100000 + i;
        r.annotation = QStringLiteral("Annotation %1 with some text to make it longer & real.").arg(i);
        books << r;
    }

    for (const auto grouping : {LibraryCatalog::Grouping::Author, LibraryCatalog::Grouping::Series,
                                LibraryCatalog::Grouping::Genre}) {
        LibraryCatalog::Options options;
        options.grouping = grouping;
        QElapsedTimer timer;
        timer.start();
        QString error;
        const QByteArray fb2 = LibraryCatalog::buildFb2(books, options, {}, &error);
        const qint64 ms = timer.elapsed();
        qInfo("50k books, grouping %s: %lld ms, %lld KB", qPrintable(LibraryCatalog::groupingName(grouping)), ms,
              qint64(fb2.size() / 1024));
        QVERIFY2(!fb2.isEmpty(), qPrintable(error));
        QVERIFY(ms < 30000);
        if (grouping == LibraryCatalog::Grouping::Author) {
            QVERIFY(parse(fb2).wellFormed);
            timer.restart();
            const QByteArray epub = EbookConverter::convert(fb2, QStringLiteral("fb2"), QStringLiteral("epub"), nullptr, &error);
            qInfo("  → epub: %lld ms, %lld KB", timer.elapsed(), qint64(epub.size() / 1024));
            QVERIFY2(!epub.isEmpty(), qPrintable(error));
        }
    }
}

QTEST_GUILESS_MAIN(TestCatalog)
#include "tst_catalog.moc"
