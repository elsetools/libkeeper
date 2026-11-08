#include <QStringEncoder>
#include <QTest>

#include "archive_scanner.h"
#include "book_content.h"
#include "zip_reader.h"

namespace {

const QByteArray kPng = QByteArray::fromHex("89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c489");
const QByteArray kJpeg = QByteArray::fromHex("ffd8ffe000104a46494600010100000100010000ffd9");

QByteArray epub(const QString &opfPath, const QString &opf, const QList<QPair<QString, QByteArray>> &extra = {})
{
    QList<ZipWriter::Entry> entries;
    entries << ZipWriter::Entry{QStringLiteral("mimetype"), "application/epub+zip", true};
    entries << ZipWriter::Entry{
        QStringLiteral("META-INF/container.xml"),
        QStringLiteral("<?xml version=\"1.0\"?><container version=\"1.0\" "
                       "xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\"><rootfiles>"
                       "<rootfile full-path=\"%1\" media-type=\"application/oebps-package+xml\"/>"
                       "</rootfiles></container>")
            .arg(opfPath)
            .toUtf8(),
        false};
    entries << ZipWriter::Entry{opfPath, opf.toUtf8(), false};
    for (const auto &[name, data] : extra) {
        entries << ZipWriter::Entry{name, data, false};
    }
    QString error;
    const QByteArray zip = ZipWriter::archive(entries, &error);
    Q_ASSERT(!zip.isEmpty());
    return zip;
}

// EPUB 2 / calibre style.
QByteArray epub2()
{
    const QString opf = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"2.0\" unique-identifier=\"uuid_id\">"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:opf=\"http://www.idpf.org/2007/opf\">"
        "<dc:title>Пикник на обочине</dc:title>"
        "<dc:creator opf:role=\"aut\" opf:file-as=\"Стругацкий, Аркадий\">Аркадий Стругацкий</dc:creator>"
        "<dc:creator>Борис Стругацкий</dc:creator>"
        "<dc:creator opf:role=\"ill\">Some Illustrator</dc:creator>"
        "<dc:subject>Science Fiction</dc:subject><dc:subject>Classics</dc:subject>"
        "<dc:language>ru</dc:language>"
        "<dc:date opf:event=\"modification\">2015-01-01</dc:date>"
        "<dc:date opf:event=\"publication\">1972-05-01</dc:date>"
        "<dc:description>&lt;div&gt;&lt;p&gt;First  &amp;amp; paragraph.&lt;/p&gt;&lt;p&gt;Second&amp;nbsp;one &amp;#8212; "
        "end.&lt;/p&gt;&lt;/div&gt;</dc:description>"
        "<dc:identifier opf:scheme=\"ISBN\">978-5-17-000000-0</dc:identifier>"
        "<dc:identifier id=\"uuid_id\" opf:scheme=\"uuid\">urn:uuid:1234</dc:identifier>"
        "<meta name=\"calibre:series\" content=\"Мир Полудня\"/>"
        "<meta name=\"calibre:series_index\" content=\"7.0\"/>"
        "<meta name=\"cover\" content=\"cover-img\"/>"
        "</metadata><manifest>"
        "<item id=\"cover-img\" href=\"images/my%20cover.jpg\" media-type=\"image/jpeg\"/>"
        "<item id=\"text\" href=\"text/ch1.xhtml\" media-type=\"application/xhtml+xml\"/>"
        "</manifest><spine><itemref idref=\"text\"/></spine></package>");
    return epub(QStringLiteral("OEBPS/content.opf"), opf,
                {{QStringLiteral("OEBPS/images/my cover.jpg"), kJpeg},
                 {QStringLiteral("OEBPS/text/ch1.xhtml"), "<html/>"}});
}

// EPUB 3 with refines.
QByteArray epub3()
{
    const QString opf = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"pub-id\">"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
        "<dc:identifier id=\"pub-id\">urn:isbn:123</dc:identifier>"
        "<dc:title id=\"t1\">Dune</dc:title>"
        "<dc:creator id=\"c1\">Frank Herbert</dc:creator>"
        "<meta refines=\"#c1\" property=\"role\" scheme=\"marc:relators\">aut</meta>"
        "<dc:creator id=\"c2\">John Editor</dc:creator>"
        "<meta refines=\"#c2\" property=\"role\" scheme=\"marc:relators\">edt</meta>"
        "<dc:language>en</dc:language>"
        "<dc:date>1965</dc:date>"
        "<meta property=\"belongs-to-collection\" id=\"coll\">Dune Chronicles</meta>"
        "<meta refines=\"#coll\" property=\"collection-type\">series</meta>"
        "<meta refines=\"#coll\" property=\"group-position\">1</meta>"
        "<meta property=\"dcterms:modified\">2020-01-01T00:00:00Z</meta>"
        "</metadata><manifest>"
        "<item id=\"img\" href=\"../cov.png\" media-type=\"image/png\" properties=\"cover-image\"/>"
        "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>"
        "</manifest></package>");
    return epub(QStringLiteral("EPUB/package.opf"), opf, {{QStringLiteral("cov.png"), kPng}});
}

QString fb2Text(const QString &encoding, const QString &extraTitleInfo = {}, bool withDate = true)
{
    return QStringLiteral(
               "<?xml version=\"1.0\" encoding=\"%1\"?>\n"
               "<FictionBook xmlns=\"http://www.gribuser.ru/xml/fictionbook/2.0\" "
               "xmlns:l=\"http://www.w3.org/1999/xlink\">\n"
               "<description>\n"
               "  <title-info>\n"
               "    <genre>sf</genre>\n"
               "    <author><first-name>Аркадий</first-name><last-name>Стругацкий</last-name>"
               "<home-page>http://x</home-page></author>\n"
               "    <book-title>Полдень &amp; XXII век</book-title>\n"
               "    <annotation><p>Аннотация.</p></annotation>\n"
               "%2"
               "    <coverpage><image l:href=\"#cover.jpg\"/></coverpage>\n"
               "    <lang>ru</lang>\n"
               "    <translator><last-name>Перевод</last-name></translator>\n"
               "    <sequence name=\"Полдень\" number=\"3\"/>\n"
               "  </title-info>\n"
               "  <document-info><id>doc-1</id></document-info>\n"
               "</description>\n"
               "<body><p>Текст книги &lt;тут&gt;.</p></body>\n"
               "<binary id=\"cover.jpg\" content-type=\"image/jpeg\">%3</binary>\n"
               "</FictionBook>\n")
        .arg(encoding,
             withDate ? QStringLiteral("    <date value=\"1962-01-01\">1962</date>\n") + extraTitleInfo : extraTitleInfo,
             QString::fromLatin1(kJpeg.toBase64()));
}

QByteArray encode(const QString &text, const char *encoding)
{
    QStringEncoder encoder(encoding);
    return encoder.encode(text);
}

QByteArray between(const QByteArray &data, const QByteArray &from, const QByteArray &to)
{
    const qsizetype start = data.indexOf(from);
    const qsizetype end = data.indexOf(to, start);
    return start < 0 || end < 0 ? QByteArray() : data.mid(start, end + to.size() - start);
}

} // namespace

class TestBookContent : public QObject {
    Q_OBJECT

private slots:
    void zipWriter_multiEntry();
    void fb2Cover_utf8();
    void fb2Cover_encodings_data();
    void fb2Cover_encodings();
    void fb2Cover_sniffsAndMissing();
    void epubCover_metaNameCover();
    void epubCover_properties();
    void epubCover_fallbackByName();
    void parseEpub_epub2();
    void parseEpub_epub3();
    void parseEpub_broken();
    void htmlToPlainText_basic();
    void applyFb2Metadata_roundTrip();
    void applyFb2Metadata_unchangedIsIdentity();
    void applyFb2Metadata_insertsMissingAndRemovesSeries();
    void applyFb2Metadata_transcodes1251();
};

void TestBookContent::zipWriter_multiEntry()
{
    QString error;
    const QByteArray zip = ZipWriter::archive({{QStringLiteral("mimetype"), "application/epub+zip", true},
                                               {QStringLiteral("a/b.txt"), QByteArray(5000, 'x'), false}},
                                              &error);
    ZipReader reader;
    QVERIFY2(reader.openData(zip, &error), qPrintable(error));
    QCOMPARE(reader.entries().size(), 2);
    QCOMPARE(reader.entries().first().method, quint16(0));
    QCOMPARE(reader.entries().last().method, quint16(8));
    QCOMPARE(reader.read(QStringLiteral("mimetype"), &error), QByteArray("application/epub+zip"));
    QCOMPARE(reader.read(QStringLiteral("a/b.txt"), &error), QByteArray(5000, 'x'));
    // "mimetype" stored uncompressed right after the first local header, as EPUB requires.
    QCOMPARE(zip.mid(38, 20), QByteArray("application/epub+zip"));
}

void TestBookContent::fb2Cover_utf8()
{
    const BookContent::Cover cover = BookContent::fb2Cover(fb2Text(QStringLiteral("utf-8")).toUtf8());
    QVERIFY(cover.isValid());
    QCOMPARE(cover.data, kJpeg);
    QCOMPARE(cover.mimeType, QStringLiteral("image/jpeg"));
    QCOMPARE(BookContent::bookCover(fb2Text(QStringLiteral("utf-8")).toUtf8(), QStringLiteral("fb2")).data, kJpeg);
}

void TestBookContent::fb2Cover_encodings_data()
{
    QTest::addColumn<QByteArray>("data");
    QTest::newRow("windows-1251") << encode(fb2Text(QStringLiteral("windows-1251")), "windows-1251");
    QTest::newRow("koi8-r") << encode(fb2Text(QStringLiteral("koi8-r")), "koi8-r");
    QTest::newRow("utf-16") << (QByteArray("\xFF\xFE") + encode(fb2Text(QStringLiteral("utf-16")), "UTF-16LE"));
    // Prefix other than "l:" and a non-ASCII id.
    QString text = fb2Text(QStringLiteral("windows-1251"));
    text.replace(QStringLiteral("xmlns:l="), QStringLiteral("xmlns:xlink="));
    text.replace(QStringLiteral("l:href=\"#cover.jpg\""), QStringLiteral("xlink:href=\"#обложка\""));
    text.replace(QStringLiteral("id=\"cover.jpg\""), QStringLiteral("id=\"обложка\""));
    QTest::newRow("xlink-cyrillic-id") << encode(text, "windows-1251");
}

void TestBookContent::fb2Cover_encodings()
{
    QFETCH(QByteArray, data);
    const BookContent::Cover cover = BookContent::fb2Cover(data);
    QCOMPARE(cover.data, kJpeg);
    QCOMPARE(cover.mimeType, QStringLiteral("image/jpeg"));
}

void TestBookContent::fb2Cover_sniffsAndMissing()
{
    QString text = fb2Text(QStringLiteral("utf-8"));
    text.replace(QStringLiteral(" content-type=\"image/jpeg\""), QString());
    text.replace(QString::fromLatin1(kJpeg.toBase64()),
                 QString::fromLatin1(kPng.toBase64()).insert(10, QStringLiteral("\n  ")));
    BookContent::Cover cover = BookContent::fb2Cover(text.toUtf8());
    QCOMPARE(cover.data, kPng);
    QCOMPARE(cover.mimeType, QStringLiteral("image/png"));

    QString noCover = fb2Text(QStringLiteral("utf-8"));
    noCover.remove(QStringLiteral("    <coverpage><image l:href=\"#cover.jpg\"/></coverpage>\n"));
    QVERIFY(!BookContent::fb2Cover(noCover.toUtf8()).isValid());
    QVERIFY(!BookContent::fb2Cover(QByteArray("not xml")).isValid());

    // Binary referenced but missing.
    QString missing = fb2Text(QStringLiteral("utf-8"));
    missing.replace(QStringLiteral("id=\"cover.jpg\""), QStringLiteral("id=\"other.jpg\""));
    QVERIFY(!BookContent::fb2Cover(missing.toUtf8()).isValid());
}

void TestBookContent::epubCover_metaNameCover()
{
    const BookContent::Cover cover = BookContent::bookCover(epub2(), QStringLiteral("epub"));
    QCOMPARE(cover.data, kJpeg);
    QCOMPARE(cover.mimeType, QStringLiteral("image/jpeg"));
}

void TestBookContent::epubCover_properties()
{
    const BookContent::Cover cover = BookContent::epubCover(epub3());
    QCOMPARE(cover.data, kPng);
    QCOMPARE(cover.mimeType, QStringLiteral("image/png"));
}

void TestBookContent::epubCover_fallbackByName()
{
    const QString opf = QStringLiteral(
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"2.0\"><metadata/><manifest>"
        "<item id=\"i1\" href=\"pic.png\" media-type=\"image/png\"/>"
        "<item id=\"i2\" href=\"Cover.JPG\" media-type=\"image/jpeg\"/>"
        "</manifest></package>");
    const QByteArray book = epub(QStringLiteral("content.opf"), opf,
                                 {{QStringLiteral("pic.png"), kPng}, {QStringLiteral("Cover.JPG"), kJpeg}});
    QCOMPARE(BookContent::epubCover(book).data, kJpeg);

    const QString noImages = QStringLiteral("<package><metadata/><manifest/></package>");
    QVERIFY(!BookContent::epubCover(epub(QStringLiteral("content.opf"), noImages)).isValid());
    QVERIFY(!BookContent::epubCover(QByteArray("garbage")).isValid());
}

void TestBookContent::parseEpub_epub2()
{
    BookRecord record;
    record.archivePath = QStringLiteral("/lib/books.zip");
    record.entryPath = QStringLiteral("x.epub");
    QString error;
    const QByteArray book = epub2();
    QVERIFY2(BookContent::parseEpub(book, &record, &error), qPrintable(error));
    QCOMPARE(record.format, QStringLiteral("epub"));
    QCOMPARE(record.title, QStringLiteral("Пикник на обочине"));
    QCOMPARE(record.authors, (QStringList{QStringLiteral("Аркадий Стругацкий"), QStringLiteral("Борис Стругацкий")}));
    QCOMPARE(record.author, QStringLiteral("Аркадий Стругацкий, Борис Стругацкий"));
    QCOMPARE(record.genres, (QStringList{QStringLiteral("Science Fiction"), QStringLiteral("Classics")}));
    QCOMPARE(record.genre, QStringLiteral("Science Fiction, Classics"));
    QCOMPARE(record.language, QStringLiteral("ru"));
    QCOMPARE(record.yearOfPublication, 1972);
    QCOMPARE(record.annotation, QStringLiteral("First & paragraph.\nSecond one ") + QChar(0x2014) + QStringLiteral(" end."));
    QCOMPARE(record.series, QStringLiteral("Мир Полудня"));
    QCOMPARE(record.seriesNumber, 7);
    QCOMPARE(record.docId, QStringLiteral("urn:uuid:1234"));
    QCOMPARE(record.bookSize, qint64(book.size()));
    QCOMPARE(record.archivePath, QStringLiteral("/lib/books.zip"));
    QCOMPARE(record.entryPath, QStringLiteral("x.epub"));
}

void TestBookContent::parseEpub_epub3()
{
    BookRecord record;
    QString error;
    QVERIFY2(BookContent::parseEpub(epub3(), &record, &error), qPrintable(error));
    QCOMPARE(record.title, QStringLiteral("Dune"));
    QCOMPARE(record.authors, QStringList{QStringLiteral("Frank Herbert")});
    QCOMPARE(record.series, QStringLiteral("Dune Chronicles"));
    QCOMPARE(record.seriesNumber, 1);
    QCOMPARE(record.yearOfPublication, 1965);
    QCOMPARE(record.language, QStringLiteral("en"));
    QCOMPARE(record.docId, QStringLiteral("urn:isbn:123"));
    QVERIFY(record.genres.isEmpty());
}

void TestBookContent::parseEpub_broken()
{
    BookRecord record;
    record.archivePath = QStringLiteral("/lib/Some Book.epub");
    QString error;
    QVERIFY(!BookContent::parseEpub(QByteArray("not a zip"), &record, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(record.title, QStringLiteral("Some Book"));
    QCOMPARE(record.format, QStringLiteral("epub"));

    // No title in the OPF → file name.
    BookRecord untitled;
    untitled.archivePath = QStringLiteral("/lib/a.zip");
    untitled.entryPath = QStringLiteral("inner.zip") + QChar(0x1f) + QStringLiteral("Nameless.epub");
    QVERIFY(BookContent::parseEpub(epub(QStringLiteral("p.opf"), QStringLiteral("<package><metadata/></package>")),
                                   &untitled, &error));
    QCOMPARE(untitled.title, QStringLiteral("Nameless"));
}

void TestBookContent::htmlToPlainText_basic()
{
    QCOMPARE(BookContent::htmlToPlainText(QStringLiteral("<p>a  <b>b</b></p>\n<p></p><br/>c&lt;d&#x41;&unknown;")),
             QStringLiteral("a b\nc<dA&unknown;"));
    QCOMPARE(BookContent::htmlToPlainText(QString(5000, QLatin1Char('x'))).size(), 4000);
}

void TestBookContent::applyFb2Metadata_roundTrip()
{
    const QByteArray source = fb2Text(QStringLiteral("utf-8")).toUtf8();
    BookRecord record;
    record.title = QStringLiteral("Новое <название> & \"кавычки\"");
    record.authors = QStringList{QStringLiteral("Толстой"), QStringLiteral("Лев Толстой"),
                                 QStringLiteral("Лев Николаевич Граф Толстой")};
    record.genres = QStringList{QStringLiteral("prose_classic"), QStringLiteral("love")};
    record.series = QStringLiteral("Новая серия");
    record.seriesNumber = 5;
    record.language = QStringLiteral("be");
    record.yearOfPublication = 1869;

    QString error;
    const QByteArray output = BookContent::applyFb2Metadata(source, record, &error);
    QVERIFY2(!output.isEmpty(), qPrintable(error));

    const BookRecord parsed = ArchiveScanner::parseFb2(output, QStringLiteral("x.fb2"), QString());
    QCOMPARE(parsed.title, record.title);
    QCOMPARE(parsed.authors, record.authors);
    QCOMPARE(parsed.genres, record.genres);
    QCOMPARE(parsed.series, record.series);
    QCOMPARE(parsed.seriesNumber, 5);
    QCOMPARE(parsed.language, QStringLiteral("be"));
    QCOMPARE(parsed.yearOfPublication, 1869);
    QCOMPARE(parsed.annotation, QStringLiteral("Аннотация."));
    QCOMPARE(parsed.docId, QStringLiteral("doc-1"));

    QVERIFY(output.contains("<author><last-name>Толстой</last-name></author>"));
    QVERIFY(output.contains("<author><first-name>Лев</first-name><last-name>Толстой</last-name></author>"));
    QVERIFY(output.contains("<first-name>Лев</first-name><middle-name>Николаевич Граф</middle-name>"
                            "<last-name>Толстой</last-name>"));
    QVERIFY(output.contains("<translator><last-name>Перевод</last-name></translator>"));
    QVERIFY(output.contains("<coverpage><image l:href=\"#cover.jpg\"/></coverpage>"));
    QCOMPARE(output.count("<sequence"), 1);
    // Untouched parts byte-for-byte.
    QCOMPARE(output.left(output.indexOf("<title-info>")), source.left(source.indexOf("<title-info>")));
    QCOMPARE(output.mid(output.indexOf("</title-info>")), source.mid(source.indexOf("</title-info>")));
    QCOMPARE(BookContent::fb2Cover(output).data, kJpeg);

    // Order of title-info children follows the FB2 schema.
    const QList<QByteArray> order{"<genre>", "<author>", "<book-title>", "<annotation>", "<date>", "<coverpage>",
                                  "<lang>", "<translator>", "<sequence"};
    qsizetype last = -1;
    for (const QByteArray &tag : order) {
        const qsizetype pos = output.indexOf(tag);
        QVERIFY2(pos > last, tag.constData());
        last = pos;
    }
}

void TestBookContent::applyFb2Metadata_unchangedIsIdentity()
{
    const QByteArray source = fb2Text(QStringLiteral("utf-8")).toUtf8();
    const BookRecord record = ArchiveScanner::parseFb2(source, QStringLiteral("x.fb2"), QString());
    QString error;
    QCOMPARE(BookContent::applyFb2Metadata(source, record, &error), source);
}

void TestBookContent::applyFb2Metadata_insertsMissingAndRemovesSeries()
{
    QString text = fb2Text(QStringLiteral("utf-8"), {}, false);
    text.remove(QStringLiteral("    <lang>ru</lang>\n"));
    const QByteArray source = text.toUtf8();
    BookRecord record = ArchiveScanner::parseFb2(source, QStringLiteral("x.fb2"), QString());
    record.series.clear();
    record.seriesNumber = 0;
    record.yearOfPublication = 2001;
    record.language = QStringLiteral("en");

    QString error;
    const QByteArray output = BookContent::applyFb2Metadata(source, record, &error);
    QVERIFY2(!output.isEmpty(), qPrintable(error));
    QVERIFY(!output.contains("<sequence"));
    const BookRecord parsed = ArchiveScanner::parseFb2(output, QStringLiteral("x.fb2"), QString());
    QCOMPARE(parsed.series, QString());
    QCOMPARE(parsed.yearOfPublication, 2001);
    QCOMPARE(parsed.language, QStringLiteral("en"));
    QCOMPARE(parsed.authors, record.authors);
    QVERIFY(output.contains("<home-page>http://x</home-page>"));  // unchanged author kept as is
    QVERIFY(output.indexOf("<date>2001</date>") > output.indexOf("</annotation>"));
    QVERIFY(output.indexOf("<date>2001</date>") < output.indexOf("<coverpage>"));
    QVERIFY(output.indexOf("<lang>en</lang>") > output.indexOf("</coverpage>"));
    QVERIFY(output.indexOf("<lang>en</lang>") < output.indexOf("<translator>"));
}

void TestBookContent::applyFb2Metadata_transcodes1251()
{
    const QString text = fb2Text(QStringLiteral("windows-1251"));
    const QByteArray source = encode(text, "windows-1251");
    BookRecord record = ArchiveScanner::parseFb2(source, QStringLiteral("x.fb2"), QString());
    QCOMPARE(record.title, QStringLiteral("Полдень & XXII век"));  // sanity: scanner decodes 1251
    record.title = QStringLiteral("Жук в муравейнике");

    QString error;
    const QByteArray output = BookContent::applyFb2Metadata(source, record, &error);
    QVERIFY2(!output.isEmpty(), qPrintable(error));
    QVERIFY(output.startsWith("<?xml version=\"1.0\" encoding=\"utf-8\"?>"));
    QCOMPARE(BookContent::xmlEncoding(output), QByteArray("utf-8"));
    const BookRecord parsed = ArchiveScanner::parseFb2(output, QStringLiteral("x.fb2"), QString());
    QCOMPARE(parsed.title, QStringLiteral("Жук в муравейнике"));
    QCOMPARE(parsed.authors, QStringList{QStringLiteral("Аркадий Стругацкий")});
    QCOMPARE(parsed.series, QStringLiteral("Полдень"));
    QCOMPARE(between(output, "<body>", "</FictionBook>"), between(text.toUtf8(), "<body>", "</FictionBook>"));
    QCOMPARE(BookContent::fb2Cover(output).data, kJpeg);

    // UTF-16 input is transcoded as well.
    const QByteArray utf16 = QByteArray("\xFF\xFE") + encode(fb2Text(QStringLiteral("utf-16")), "UTF-16LE");
    const QByteArray fromUtf16 = BookContent::applyFb2Metadata(utf16, record, &error);
    QVERIFY2(!fromUtf16.isEmpty(), qPrintable(error));
    QCOMPARE(ArchiveScanner::parseFb2(fromUtf16, QStringLiteral("x.fb2"), QString()).title,
             QStringLiteral("Жук в муравейнике"));

    QVERIFY(BookContent::applyFb2Metadata(QByteArray("<FictionBook/>"), record, &error).isEmpty());
    QVERIFY(!error.isEmpty());
}

QTEST_GUILESS_MAIN(TestBookContent)
#include "tst_book_content.moc"
