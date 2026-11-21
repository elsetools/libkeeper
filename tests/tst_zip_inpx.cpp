#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

#include <zlib.h>

#include "archive_scanner.h"
#include "book_content.h"
#include "book_database.h"
#include "inpx_catalog.h"
#include "zip_reader.h"

namespace {

QByteArray fb2(const QString &title, const QString &first, const QString &last, const QString &extra = {})
{
    return QStringLiteral(
               "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
               "<FictionBook><description><title-info>"
               "<genre>sf</genre><genre>sf_humor</genre>"
               "<author><first-name>%2</first-name><last-name>%3</last-name></author>"
               "<book-title>%1</book-title>"
               "<annotation><p>First paragraph.</p><p>Second <emphasis>one</emphasis>.</p></annotation>"
               "<date value=\"1971-01-01\">1971</date><lang>ru</lang>"
               "<sequence name=\"Полдень\" number=\"3\"/>%4"
               "</title-info><document-info><id>doc-%1</id></document-info>"
               "<publish-info><sequence name=\"Publisher series\"/></publish-info>"
               "</description><body><p>text</p></body></FictionBook>")
        .arg(title, first, last, extra)
        .toUtf8();
}

// Multi-member zip with STORED members (method 0), the way Librusec nests "<id>.zip".
QByteArray storedZip(const QList<QPair<QString, QByteArray>> &members, bool withCentralDirectory = true)
{
    QByteArray out;
    QByteArray central;
    auto put16 = [](QByteArray &b, quint16 v) { char c[2]; qToLittleEndian(v, c); b.append(c, 2); };
    auto put32 = [](QByteArray &b, quint32 v) { char c[4]; qToLittleEndian(v, c); b.append(c, 4); };
    for (const auto &[name, data] : members) {
        const QByteArray n = name.toUtf8();
        const quint32 crc = quint32(crc32(0, reinterpret_cast<const Bytef *>(data.constData()), uInt(data.size())));
        const quint32 offset = quint32(out.size());
        put32(out, 0x04034b50); put16(out, 10); put16(out, 0); put16(out, 0); put16(out, 0); put16(out, 0);
        put32(out, crc); put32(out, quint32(data.size())); put32(out, quint32(data.size()));
        put16(out, quint16(n.size())); put16(out, 0);
        out += n;
        out += data;
        put32(central, 0x02014b50); put16(central, 20); put16(central, 10); put16(central, 0); put16(central, 0);
        put16(central, 0); put16(central, 0); put32(central, crc); put32(central, quint32(data.size()));
        put32(central, quint32(data.size())); put16(central, quint16(n.size())); put16(central, 0); put16(central, 0);
        put16(central, 0); put16(central, 0); put32(central, 0); put32(central, offset);
        central += n;
    }
    if (!withCentralDirectory) {
        return out;
    }
    const quint32 cdOffset = quint32(out.size());
    out += central;
    put32(out, 0x06054b50); put16(out, 0); put16(out, 0); put16(out, quint16(members.size()));
    put16(out, quint16(members.size())); put32(out, quint32(central.size())); put32(out, cdOffset); put16(out, 0);
    return out;
}

QByteArray epubBook(const QString &title, const QString &author, bool withCover)
{
    const QString opf = QStringLiteral(
        "<?xml version=\"1.0\"?><package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\">"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:title>%1</dc:title>"
        "<dc:creator>%2</dc:creator><dc:language>en</dc:language><dc:subject>Fantasy</dc:subject></metadata>"
        "<manifest>%3</manifest></package>")
        .arg(title, author,
             withCover ? QStringLiteral("<item id=\"c\" href=\"img/c.png\" media-type=\"image/png\" "
                                        "properties=\"cover-image\"/>")
                       : QString());
    QList<ZipWriter::Entry> entries{
        {QStringLiteral("mimetype"), "application/epub+zip", true},
        {QStringLiteral("META-INF/container.xml"),
         "<container><rootfiles><rootfile full-path=\"OPS/book.opf\" "
         "media-type=\"application/oebps-package+xml\"/></rootfiles></container>",
         false},
        {QStringLiteral("OPS/book.opf"), opf.toUtf8(), false}};
    if (withCover) {
        entries << ZipWriter::Entry{QStringLiteral("OPS/img/c.png"), QByteArray("\x89PNG\r\n\x1A\nfake", 12), false};
    }
    QString error;
    return ZipWriter::archive(entries, &error);
}

bool writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QString inpLine(const QString &author, const QString &genre, const QString &title, const QString &file,
                bool deleted = false)
{
    const QChar sep(0x04);
    return QStringList{author, genre, title, QStringLiteral("Серия"), QStringLiteral("2"), file, QStringLiteral("1000"),
                       file, deleted ? QStringLiteral("1") : QStringLiteral("0"), QStringLiteral("fb2"),
                       QStringLiteral("2007-06-29"), QStringLiteral("ru"), QString(), QString(), QString()}
        .join(sep);
}

} // namespace

class TestZipInpx : public QObject {
    Q_OBJECT

private slots:
    void zip_deflateRoundTrip();
    void zip_nestedStoredArchive();
    void zip_salvagesMissingCentralDirectory();
    void zip_detectsCorruption();
    void scanner_readsNestedArchiveAndMetadata();
    void export_plainAndZip();
    void scanner_indexesEpub();
    void export_epub();
    void inpx_importAndVerify();
    void duplicates_hiddenKeepsLargest();
    void fulltext_followsIncrementalChanges();
    void batch_cancelRestoresDatabase();
    void searchKey_matchesSharedVectors();
};

void TestZipInpx::zip_deflateRoundTrip()
{
    const QByteArray content = fb2(QStringLiteral("Пикник на обочине"), QStringLiteral("Аркадий"), QStringLiteral("Стругацкий"));
    QString error;
    const QByteArray zip = ZipWriter::singleEntryZip(QStringLiteral("book.fb2"), content, &error);
    QVERIFY2(!zip.isEmpty(), qPrintable(error));
    QVERIFY(zip.size() < content.size() + 200);

    ZipReader reader;
    QVERIFY2(reader.openData(zip, &error), qPrintable(error));
    QCOMPARE(reader.entryNames(), QStringList{QStringLiteral("book.fb2")});
    QCOMPARE(reader.read(QStringLiteral("book.fb2"), &error), content);
    QVERIFY(!reader.salvaged());
}

void TestZipInpx::zip_nestedStoredArchive()
{
    const QByteArray book = fb2(QStringLiteral("Book"), QStringLiteral("A"), QStringLiteral("B"));
    const QByteArray inner = storedZip({{QStringLiteral("1006.fb2"), book}});
    QTemporaryDir tmp;
    const QString outer = tmp.filePath(QStringLiteral("fb2-001000-002000.zip"));
    QVERIFY(writeFile(outer, storedZip({{QStringLiteral("1006.zip"), inner}, {QStringLiteral("readme.txt"), "x"}})));

    QString error;
    const QByteArray read = ZipReader::readEntryChain(outer, {QStringLiteral("1006.zip"), QStringLiteral("1006.fb2")}, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(read, book);
}

void TestZipInpx::zip_salvagesMissingCentralDirectory()
{
    const QByteArray book = fb2(QStringLiteral("Потерянный профиль"), QStringLiteral("Франсуаза"), QStringLiteral("Саган"));
    const QByteArray truncated = storedZip({{QStringLiteral("81280.fb2"), book}}, false);

    ZipReader reader;
    QString error;
    QVERIFY2(reader.openData(truncated, &error), qPrintable(error));
    QVERIFY(reader.salvaged());
    QCOMPARE(reader.read(QStringLiteral("81280.fb2"), &error), book);

    // Data cut in the middle of the member: nothing complete to recover.
    ZipReader broken;
    QVERIFY(!broken.openData(truncated.left(truncated.size() - 10), &error));
}

void TestZipInpx::zip_detectsCorruption()
{
    QString error;
    QByteArray zip = storedZip({{QStringLiteral("a.fb2"), QByteArray(200, 'a')}});
    zip[60] = 'b';  // inside the member data
    ZipReader reader;
    QVERIFY(reader.openData(zip, &error));
    QVERIFY(reader.read(QStringLiteral("a.fb2"), &error).isNull());
    QVERIFY(error.contains(QStringLiteral("CRC")));
}

void TestZipInpx::scanner_readsNestedArchiveAndMetadata()
{
    QTemporaryDir tmp;
    const QString library = ArchiveScanner::canonicalDirectory(tmp.path());
    const QByteArray book = fb2(QStringLiteral("Полдень, XXII век"), QStringLiteral("Аркадий"), QStringLiteral("Стругацкий"));
    QVERIFY(writeFile(library + QStringLiteral("/fb2-001000-002000.zip"),
                      storedZip({{QStringLiteral("1006.zip"), storedZip({{QStringLiteral("1006.fb2"), book}})},
                                 {QStringLiteral("1007.zip"), QByteArray("not a zip at all")}})));

    const ScanResult result = ArchiveScanner::scanFiles(library, ArchiveScanner::listScannableFiles(library));
    QCOMPARE(result.books.size(), 1);
    const BookRecord &record = result.books.first();
    QCOMPARE(record.entryPath, QStringLiteral("1006.zip") + QChar(0x1f) + QStringLiteral("1006.fb2"));
    QCOMPARE(record.libId, QStringLiteral("1006"));
    QCOMPARE(record.title, QStringLiteral("Полдень, XXII век"));
    QCOMPARE(record.author, QStringLiteral("Аркадий Стругацкий"));
    QCOMPARE(record.genres, (QStringList{QStringLiteral("sf"), QStringLiteral("sf_humor")}));
    QCOMPARE(record.series, QStringLiteral("Полдень"));  // title-info sequence, not publish-info
    QCOMPARE(record.seriesNumber, 3);
    QCOMPARE(record.yearOfPublication, 1971);
    QCOMPARE(record.docId, QStringLiteral("doc-Полдень, XXII век"));
    QCOMPARE(record.annotation, QStringLiteral("First paragraph.\nSecond one."));
    QCOMPARE(record.bookSize, qint64(book.size()));

    QCOMPARE(result.scannedArchives.size(), 1);
    QVERIFY(!result.scannedArchives.first().fullyScanned);  // 1007.zip is broken
    QCOMPARE(result.warnings.size(), 1);
}

void TestZipInpx::export_plainAndZip()
{
    QTemporaryDir tmp;
    const QByteArray book = fb2(QStringLiteral("T"), QStringLiteral("A"), QStringLiteral("B"));
    const QString archive = tmp.filePath(QStringLiteral("lib/a.zip"));
    QVERIFY(writeFile(archive, storedZip({{QStringLiteral("5.zip"), storedZip({{QStringLiteral("5.fb2"), book}})}})));

    BookRecord record;
    record.archivePath = archive;
    record.entryPath = QStringLiteral("5.zip") + QChar(0x1f) + QStringLiteral("5.fb2");

    QString error;
    QString finalPath;
    QVERIFY2(ArchiveScanner::exportBook(record, tmp.filePath(QStringLiteral("out/A B/T.fb2")), &error, false, &finalPath),
             qPrintable(error));
    QFile plain(finalPath);
    QVERIFY(plain.open(QIODevice::ReadOnly));
    QCOMPARE(plain.readAll(), book);

    // Name collision → unique name; zip export contains the same bytes.
    QVERIFY(ArchiveScanner::exportBook(record, tmp.filePath(QStringLiteral("out/A B/T.fb2")), &error, true, &finalPath));
    QVERIFY(finalPath.endsWith(QStringLiteral("T.fb2.zip")));
    QVERIFY(ArchiveScanner::exportBook(record, tmp.filePath(QStringLiteral("out/A B/T.fb2")), &error, true, &finalPath));
    QVERIFY(finalPath.endsWith(QStringLiteral("T_1.fb2.zip")));
    ZipReader reader;
    QVERIFY(reader.openFile(finalPath, &error));
    QCOMPARE(reader.read(QStringLiteral("T.fb2"), &error), book);
}

void TestZipInpx::scanner_indexesEpub()
{
    QTemporaryDir tmp;
    const QString library = ArchiveScanner::canonicalDirectory(tmp.path());
    const QByteArray book = fb2(QStringLiteral("Fb2 Book"), QStringLiteral("A"), QStringLiteral("B"));
    const QByteArray zipped = epubBook(QStringLiteral("Zipped Epub"), QStringLiteral("Ann Author"), true);
    const QByteArray nested = epubBook(QStringLiteral("Nested Epub"), QStringLiteral("Nes Ted"), false);
    const QByteArray plain = epubBook(QStringLiteral("Plain Epub"), QStringLiteral("Pla In"), true);
    QVERIFY(writeFile(library + QStringLiteral("/mixed.zip"),
                      storedZip({{QStringLiteral("1.fb2"), book},
                                 {QStringLiteral("2.epub"), zipped},
                                 {QStringLiteral("3.zip"), storedZip({{QStringLiteral("3.epub"), nested}})},
                                 {QStringLiteral("4.epub"), QByteArray("broken epub")}})));
    QVERIFY(writeFile(library + QStringLiteral("/sub/plain.epub"), plain));
    QVERIFY(writeFile(library + QStringLiteral("/sub/ignored.txt"), "x"));

    const QStringList files = ArchiveScanner::listScannableFiles(library);
    QCOMPARE(files.size(), 2);
    const IncrementalScanPlan plan = ArchiveScanner::planIncrementalScan(library, {});
    QCOMPARE(plan.newFiles.size(), 2);

    const ScanResult result = ArchiveScanner::scanFiles(library, files);
    QCOMPARE(result.books.size(), 5);
    QHash<QString, BookRecord> byTitle;
    for (const BookRecord &record : result.books) {
        byTitle.insert(record.title, record);
    }
    QCOMPARE(byTitle.value(QStringLiteral("Fb2 Book")).format, QStringLiteral("fb2"));

    const BookRecord zippedRecord = byTitle.value(QStringLiteral("Zipped Epub"));
    QCOMPARE(zippedRecord.format, QStringLiteral("epub"));
    QCOMPARE(zippedRecord.entryPath, QStringLiteral("2.epub"));
    QCOMPARE(zippedRecord.author, QStringLiteral("Ann Author"));
    QCOMPARE(zippedRecord.genre, QStringLiteral("Fantasy"));
    QCOMPARE(zippedRecord.language, QStringLiteral("en"));
    QCOMPARE(zippedRecord.libId, QStringLiteral("2"));
    QCOMPARE(zippedRecord.bookSize, qint64(zipped.size()));

    const BookRecord nestedRecord = byTitle.value(QStringLiteral("Nested Epub"));
    QCOMPARE(nestedRecord.format, QStringLiteral("epub"));
    QCOMPARE(nestedRecord.entryPath, QStringLiteral("3.zip") + QChar(0x1f) + QStringLiteral("3.epub"));

    const BookRecord brokenRecord = byTitle.value(QStringLiteral("4"));  // title falls back to the file name
    QCOMPARE(brokenRecord.format, QStringLiteral("epub"));
    QCOMPARE(result.warnings.size(), 1);

    const BookRecord plainRecord = byTitle.value(QStringLiteral("Plain Epub"));
    QCOMPARE(plainRecord.format, QStringLiteral("epub"));
    QCOMPARE(plainRecord.entryPath, QString());
    QCOMPARE(plainRecord.archivePath, library + QStringLiteral("/sub/plain.epub"));

    QString error;
    QCOMPARE(ArchiveScanner::readBook(nestedRecord, &error), nested);
    QCOMPARE(ArchiveScanner::readBook(plainRecord, &error), plain);
    const BookContent::Cover cover =
        BookContent::bookCover(ArchiveScanner::readBook(zippedRecord, &error), zippedRecord.format);
    QVERIFY(cover.isValid());
    QCOMPARE(cover.mimeType, QStringLiteral("image/png"));
    QVERIFY(!BookContent::bookCover(ArchiveScanner::readBook(nestedRecord, &error), nestedRecord.format).isValid());
}

void TestZipInpx::export_epub()
{
    QTemporaryDir tmp;
    const QByteArray book = epubBook(QStringLiteral("E"), QStringLiteral("A B"), false);
    const QString archive = tmp.filePath(QStringLiteral("lib/a.zip"));
    QVERIFY(writeFile(archive, storedZip({{QStringLiteral("7.epub"), book}})));
    BookRecord record;
    record.archivePath = archive;
    record.entryPath = QStringLiteral("7.epub");
    record.format = QStringLiteral("epub");

    QString error;
    QString finalPath;
    // The caller's ".fb2" template extension follows the format; asZip is ignored for EPUB.
    QVERIFY2(ArchiveScanner::exportBook(record, tmp.filePath(QStringLiteral("out/A B/E.fb2")), &error, true, &finalPath),
             qPrintable(error));
    QCOMPARE(finalPath, tmp.filePath(QStringLiteral("out/A B/E.epub")));
    QFile file(finalPath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), book);
    QVERIFY(ArchiveScanner::exportBook(record, tmp.filePath(QStringLiteral("out/A B/E")), &error, false, &finalPath));
    QCOMPARE(finalPath, tmp.filePath(QStringLiteral("out/A B/E_1.epub")));
}

void TestZipInpx::inpx_importAndVerify()
{
    QTemporaryDir tmp;
    const QString library = ArchiveScanner::canonicalDirectory(tmp.path()) + QStringLiteral("/lib");
    const QByteArray b1 = fb2(QStringLiteral("One"), QStringLiteral("A"), QStringLiteral("B"));
    const QByteArray b2 = fb2(QStringLiteral("Two"), QStringLiteral("A"), QStringLiteral("B"));
    QVERIFY(writeFile(library + QStringLiteral("/fb2-000100-000200.zip"),
                      storedZip({{QStringLiteral("101.zip"), storedZip({{QStringLiteral("101.fb2"), b1}})},
                                 {QStringLiteral("102.zip"), storedZip({{QStringLiteral("102.fb2"), b2}})},
                                 {QStringLiteral("103.zip"), storedZip({{QStringLiteral("103.fb2"), b2}})}})));

    const QString online = QStringList{
        inpLine(QStringLiteral("Саган,Франсуаза,:"), QStringLiteral("prose_contemporary:"), QStringLiteral("Потерянный профиль"), QStringLiteral("101")),
        inpLine(QStringLiteral("Стругацкий,Аркадий,Натанович:Стругацкий,Борис,Натанович:"), QStringLiteral("sf:sf_social:"), QStringLiteral("Улитка на склоне"), QStringLiteral("102")),
        inpLine(QStringLiteral("X,Y,:"), QStringLiteral("sf:"), QStringLiteral("Deleted"), QStringLiteral("999"), true),
    }.join(QStringLiteral("\r\n"));
    QByteArray inpx = storedZip({{QStringLiteral("collection.info"), "Test collection\r\ntest\r\n"},
                                 {QStringLiteral("version.info"), "20261017\r\n"},
                                 {QStringLiteral("online.inp"), online.toUtf8()}});
    const QString inpxPath = tmp.filePath(QStringLiteral("test.inpx"));
    QVERIFY(writeFile(inpxPath, inpx));

    InpxCatalog catalog;
    QString error;
    QVERIFY2(catalog.load(inpxPath, &error), qPrintable(error));
    QCOMPARE(catalog.recordCount(), 3);
    QCOMPARE(catalog.deletedCount(), 1);
    QCOMPARE(catalog.collectionName(), QStringLiteral("Test collection"));
    QCOMPARE(catalog.find(QStringLiteral("102"))->authors,
             (QStringList{QStringLiteral("Аркадий Натанович Стругацкий"), QStringLiteral("Борис Натанович Стругацкий")}));

    BookDatabase db;
    QVERIFY(db.open(tmp.filePath(QStringLiteral("db.sqlite")), &error));
    int imported = 0;
    QVERIFY2(Inpx::importToDatabase(catalog, db, library, &imported, &error), qPrintable(error));
    QVERIFY2(db.migrate(&error), qPrintable(error));
    QCOMPARE(imported, 2);  // 103 is not in the catalog

    BookFilter filter;
    filter.genreCodes = {QStringLiteral("sf_social")};
    const QVector<int> ids = db.queryBookIds(filter, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    QCOMPARE(ids.size(), 1);
    const BookRecord record = db.loadBooksByIds(ids, &error).value(ids.first());
    QCOMPARE(record.entryPath, QStringLiteral("102.zip") + QChar(0x1f) + QStringLiteral("102.fb2"));
    QCOMPARE(record.libDate, QStringLiteral("2007-06-29"));
    QCOMPARE(record.seriesNumber, 2);
    QCOMPARE(ArchiveScanner::readBook(record, &error), b2);  // entry path really resolves

    // The archive is marked for rescan because 103 is unknown to the catalog.
    QCOMPARE(db.notFullyScannedArchives(), QStringList{QStringLiteral("fb2-000100-000200.zip")});

    InpxVerifyReport report = Inpx::verify(catalog, db, library);
    QCOMPARE(report.archivesChecked, 1);
    QCOMPARE(report.booksInArchives, 3);
    QCOMPARE(report.missingInDb, 1);
    QCOMPARE(report.unknownToInpx, 1);
    QCOMPARE(report.archivesToRescan(), QStringList{QStringLiteral("fb2-000100-000200.zip")});

    // A real scan of the flagged archive fills the gap.
    const ScanResult scan = ArchiveScanner::scanFiles(library, {library + QStringLiteral("/fb2-000100-000200.zip")});
    QVERIFY(db.applyScanResult(scan.books, scan.scannedArchives, false, {}, library, &error));
    QVERIFY(db.migrate(&error));
    report = Inpx::verify(catalog, db, library);
    QCOMPARE(report.missingInDb, 0);
    QCOMPARE(report.staleInDb, 0);
}

void TestZipInpx::duplicates_hiddenKeepsLargest()
{
    QTemporaryDir tmp;
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath(QStringLiteral("db.sqlite")), &error));
    QList<BookRecord> books;
    for (int i = 0; i < 3; ++i) {
        BookRecord book;
        book.title = QStringLiteral("Солярис");
        book.author = i == 2 ? QStringLiteral("СТАНИСЛАВ ЛЕМ") : QStringLiteral("Станислав Лем");
        book.archivePath = QStringLiteral("/lib/%1.fb2").arg(i);
        book.bookSize = i == 1 ? 5000 : 1000;
        books << book;
    }
    BookRecord other;
    other.title = QStringLiteral("Непобедимый");
    other.author = QStringLiteral("Станислав Лем");
    other.archivePath = QStringLiteral("/lib/x.fb2");
    books << other;
    QVERIFY(db.applyScanResult(books, {}, true, {}, QStringLiteral("/lib"), &error));
    QVERIFY(db.needsMigration());  // duplicates stale after a write
    QVERIFY(db.migrate(&error));

    BookFilter filter;
    filter.hideDuplicates = true;
    const QVector<int> ids = db.queryBookIds(filter, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    QCOMPARE(ids.size(), 2);
    const QHash<int, BookRecord> loaded = db.loadBooksByIds(ids, &error);
    bool keptLargest = false;
    for (const BookRecord &record : loaded) {
        keptLargest |= record.title == QStringLiteral("Солярис") && record.bookSize == 5000;
    }
    QVERIFY(keptLargest);
}

void TestZipInpx::fulltext_followsIncrementalChanges()
{
    QTemporaryDir tmp;
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath(QStringLiteral("db.sqlite")), &error));

    BookRecord a;
    a.title = QStringLiteral("Трудно быть богом");
    a.author = QStringLiteral("Стругацкие");
    a.archivePath = QStringLiteral("/lib/a.fb2");
    ScannedArchiveRecord fileA;
    fileA.pathToArchive = QStringLiteral("a.fb2");
    fileA.absolutePath = a.archivePath;
    QVERIFY(db.applyScanResult({a}, {fileA}, true, {}, QStringLiteral("/lib"), &error));
    QVERIFY(db.migrate(&error));

    BookFilter filter;
    filter.title = QStringLiteral("БОГОМ");
    QCOMPARE(db.queryBookIds(filter, 1, Qt::AscendingOrder, &error).size(), 1);

    // Incremental: replace the file's book (FTS triggers must follow) and add another.
    a.title = QStringLiteral("Обитаемый остров");
    BookRecord b;
    b.title = QStringLiteral("Жук в муравейнике");
    b.archivePath = QStringLiteral("/lib/b.fb2");
    ScannedArchiveRecord fileB;
    fileB.pathToArchive = QStringLiteral("b.fb2");
    fileB.absolutePath = b.archivePath;
    QVERIFY(db.applyScanResult({a, b}, {fileA, fileB}, false, {}, QStringLiteral("/lib"), &error));
    QVERIFY(db.migrate(&error));

    QCOMPARE(db.queryBookIds(filter, 1, Qt::AscendingOrder, &error).size(), 0);
    filter.title = QStringLiteral("остров");
    QCOMPARE(db.queryBookIds(filter, 1, Qt::AscendingOrder, &error).size(), 1);
    filter.title = QStringLiteral("муравей");
    QCOMPARE(db.queryBookIds(filter, 1, Qt::AscendingOrder, &error).size(), 1);
    filter.title = QStringLiteral("ос");  // < 3 chars: LIKE fallback
    QCOMPARE(db.queryBookIds(filter, 1, Qt::AscendingOrder, &error).size(), 1);

    // Removing the file removes its book from FTS too.
    QVERIFY(db.applyScanResult({}, {}, false, {QStringLiteral("b.fb2")}, QStringLiteral("/lib"), &error));
    filter.title = QStringLiteral("муравей");
    QCOMPARE(db.queryBookIds(filter, 1, Qt::AscendingOrder, &error).size(), 0);
    QVERIFY(db.genreCounts().isEmpty());
}

void TestZipInpx::batch_cancelRestoresDatabase()
{
    QTemporaryDir tmp;
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath(QStringLiteral("db.sqlite")), &error));
    BookRecord a;
    a.title = QStringLiteral("Keep me");
    a.genres = {QStringLiteral("sf")};
    a.archivePath = QStringLiteral("/lib/a.fb2");
    QVERIFY(db.applyScanResult({a}, {}, true, {}, QStringLiteral("/lib"), &error));
    QVERIFY(db.migrate(&error));

    QVERIFY(db.beginBatch(true, &error));  // full rebuild wipes everything ...
    QCOMPARE(db.totalBookCount(), 0);
    db.rollbackBatch();                    // ... Cancel restores it, indexes and FTS included
    QCOMPARE(db.totalBookCount(), 1);
    QVERIFY(!db.needsMigration());
    BookFilter filter;
    filter.title = QStringLiteral("keep");
    QCOMPARE(db.queryBookIds(filter, 1, Qt::AscendingOrder, &error).size(), 1);
    QCOMPARE(db.genreCounts().size(), 1);
}

void TestZipInpx::searchKey_matchesSharedVectors()
{
    QFile file(QStringLiteral(LIBKEEPER_SOURCE_DIR "/docs/search_key_vectors.json"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonArray vectors = QJsonDocument::fromJson(file.readAll()).array();
    QVERIFY(!vectors.isEmpty());
    for (const QJsonValue &value : vectors) {
        const QJsonObject vector = value.toObject();
        QCOMPARE(BookDatabase::searchKey(vector.value(QStringLiteral("input")).toString()),
                 vector.value(QStringLiteral("key")).toString());
    }
}

QTEST_GUILESS_MAIN(TestZipInpx)
#include "tst_zip_inpx.moc"
