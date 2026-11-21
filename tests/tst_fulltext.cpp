#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPainter>
#include <QPdfWriter>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include "archive_scanner.h"
#include "book_database.h"
#include "document_formats.h"
#include "fulltext_index.h"
#include "zip_reader.h"

namespace {

bool writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

// A PDF with one paragraph of real (extractable) text per page.
QByteArray textPdf(const QStringList &pages)
{
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    QPdfWriter writer(&buffer);
    writer.setPageSize(QPageSize(QPageSize::A5));
    writer.setResolution(150);
    QPainter painter(&writer);
    QFont font(QStringLiteral("DejaVu Sans"));
    font.setPointSize(11);
    painter.setFont(font);
    for (qsizetype i = 0; i < pages.size(); ++i) {
        if (i > 0) {
            writer.newPage();
        }
        painter.drawText(QRect(40, 40, writer.width() - 80, writer.height() - 80), Qt::TextWordWrap, pages.at(i));
    }
    painter.end();
    return out;
}

// A "scanned" PDF: pages with pictures only.
QByteArray imagePdf(int pages)
{
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    QPdfWriter writer(&buffer);
    writer.setPageSize(QPageSize(QPageSize::A6));
    QPainter painter(&writer);
    for (int i = 0; i < pages; ++i) {
        if (i > 0) {
            writer.newPage();
        }
        QImage image(64, 64, QImage::Format_RGB32);
        image.fill(i % 2 ? Qt::gray : Qt::darkGray);
        painter.drawImage(QRect(0, 0, writer.width(), writer.height()), image);
    }
    painter.end();
    return out;
}

QByteArray fb2WithText(const QString &title, const QString &text)
{
    return QStringLiteral(
               "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
               "<FictionBook><description><title-info><genre>prose</genre>"
               "<author><first-name>A</first-name><last-name>Writer</last-name></author>"
               "<book-title>%1</book-title><lang>ru</lang></title-info></description>"
               "<body><section><p>%2</p></section></body>"
               "<binary id=\"x.jpg\" content-type=\"image/jpeg\">bm90IGluZGV4ZWQgYmluYXJ5</binary></FictionBook>")
        .arg(title, text)
        .toUtf8();
}

bool hasTools(const QStringList &tools)
{
    for (const QString &tool : tools) {
        if (QStandardPaths::findExecutable(tool).isEmpty()) {
            return false;
        }
    }
    return true;
}

bool run(const QString &program, const QStringList &arguments, const QString &workDir)
{
    QProcess process;
    process.setWorkingDirectory(workDir);
    process.start(QStandardPaths::findExecutable(program), arguments);
    return process.waitForFinished(30000) && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

// Two-page bundled DjVu with a hidden text layer, built with djvulibre tools. Empty if missing.
QByteArray makeDjvu(const QString &workDir, const QStringList &pageTexts, bool indirectCopy = false,
                    QString *indirectIndex = nullptr)
{
    if (!hasTools({QStringLiteral("cjb2"), QStringLiteral("djvm"), QStringLiteral("djvused")})) {
        return {};
    }
    QDir().mkpath(workDir);
    QByteArray pbm("P1\n16 16\n");
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            pbm += (x + y) % 3 ? "0 " : "1 ";
        }
        pbm += '\n';
    }
    if (!writeFile(workDir + "/page.pbm", pbm)) {
        return {};
    }
    QStringList pageFiles;
    QString script;
    for (qsizetype i = 0; i < pageTexts.size(); ++i) {
        const QString page = QStringLiteral("p%1.djvu").arg(i + 1);
        if (!run(QStringLiteral("cjb2"), {QStringLiteral("page.pbm"), page}, workDir)) {
            return {};
        }
        pageFiles << page;
        const QString txt = QStringLiteral("t%1.txt").arg(i + 1);
        QString escaped = pageTexts.at(i);
        escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
        writeFile(workDir + '/' + txt,
                  QStringLiteral("(page 0 0 16 16 (line 0 0 16 16 (word 0 0 16 16 \"%1\")))\n").arg(escaped).toUtf8());
        script += QStringLiteral("select %1; set-txt %2; ").arg(i + 1).arg(txt);
    }
    if (!run(QStringLiteral("djvm"), QStringList{QStringLiteral("-c"), QStringLiteral("book.djvu")} + pageFiles, workDir)
        || !run(QStringLiteral("djvused"), {QStringLiteral("book.djvu"), QStringLiteral("-e"), script, QStringLiteral("-s")}, workDir)) {
        return {};
    }
    if (indirectCopy && indirectIndex && hasTools({QStringLiteral("djvmcvt")})) {
        QDir().mkpath(workDir + "/indirect");
        if (run(QStringLiteral("djvmcvt"), {QStringLiteral("-i"), QStringLiteral("book.djvu"), QStringLiteral("indirect"),
                                            QStringLiteral("index.djvu")}, workDir)) {
            *indirectIndex = workDir + "/indirect/index.djvu";
        }
    }
    QFile file(workDir + "/book.djvu");
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

int scanAndApply(BookDatabase &db, const QString &library, bool fullRebuild, const QStringList &removed = {})
{
    const ScanResult result = ArchiveScanner::scanFiles(library, ArchiveScanner::listScannableFiles(library));
    QString error;
    if (!db.applyScanResult(result.books, result.scannedArchives, fullRebuild, removed, library, &error)) {
        qWarning() << error;
        return -1;
    }
    if (!db.migrate(&error)) {
        qWarning() << error;
        return -1;
    }
    return int(result.books.size());
}

int bookIdByFile(BookDatabase &db, const QString &fileSuffix)
{
    QString error;
    const QVector<int> ids = db.queryBookIds({}, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    const QHash<int, BookRecord> books = db.loadBooksByIds(ids, &error);
    for (const BookRecord &book : books) {
        if ((book.entryPath.isEmpty() ? book.archivePath : book.entryPath).endsWith(fileSuffix)) {
            return book.id;
        }
    }
    return 0;
}

const QStringList kPdfPages{
    QStringLiteral("Квантавая фізіка вывучае паводзіны часціц. Quantum mechanics describes particles."),
    QStringLiteral("Ёлка стоит в лесу. The gravitational constant appears here."),
    QStringLiteral("Final page mentions the zebrafish and a semi-colon; done."),
};

} // namespace

class TestFullText : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void queryBuilder();
    void indexPath();
    void pdfText();
    void djvuText();
    void endToEnd();
    void optInFormats();
    void multiFormatBook();
    void plainTextFormats();

private:
    bool m_pdfText = false;
};

void TestFullText::initTestCase()
{
    QString why;
    QVERIFY2(FullTextIndex::isAvailable(&why), qPrintable(why));
    m_pdfText = DocumentFormats::hasPdfRenderer() || !QStandardPaths::findExecutable(QStringLiteral("pdftotext")).isEmpty();
}

void TestFullText::queryBuilder()
{
    QCOMPARE(FullTextIndex::ftsQuery(QStringLiteral("квант физ")), QStringLiteral("\"квант\"* \"физ\"*"));
    QCOMPARE(FullTextIndex::ftsQuery(QStringLiteral("  \"квантовая механика\"  ")), QStringLiteral("\"квантовая механика\""));
    QCOMPARE(FullTextIndex::ftsQuery(QStringLiteral("ёлка")), QStringLiteral("\"елка\"*"));
    QCOMPARE(FullTextIndex::ftsQuery(QStringLiteral("a\"b")), QStringLiteral("\"a\"\"b\"*"));  // quote doubled
    QCOMPARE(FullTextIndex::ftsQuery(QStringLiteral("cats -dogs")), QStringLiteral("(\"cats\"*) NOT \"dogs\"*"));
    QCOMPARE(FullTextIndex::ftsQuery(QStringLiteral("cats OR dogs")), QStringLiteral("\"cats\"* OR \"dogs\"*"));
    QCOMPARE(FullTextIndex::ftsQuery(QStringLiteral("NEAR( x* ^ :")), QStringLiteral("\"NEAR(\"* \"x*\""));
    QCOMPARE(FullTextIndex::ftsQuery(QStringLiteral("- * ()")), QString());
    QCOMPARE(FullTextIndex::ftsQuery(QStringLiteral("-only")), QString());
    QCOMPARE(FullTextIndex::snippetToHtml(QStringLiteral("a<b ") + FullTextIndex::kMatchStart + QStringLiteral("x")
                                          + FullTextIndex::kMatchEnd),
             QStringLiteral("a&lt;b <b>x</b>"));
}

void TestFullText::indexPath()
{
    QCOMPARE(FullTextIndex::indexPathFor(QStringLiteral("/x/books.sqlite")), QStringLiteral("/x/books.fulltext.sqlite"));
    QCOMPARE(FullTextIndex::indexPathFor(QStringLiteral("/x/lib.db")), QStringLiteral("/x/lib.db.fulltext.sqlite"));
}

void TestFullText::pdfText()
{
    if (!DocumentFormats::hasPdfRenderer()) {
        QSKIP("no QtPdf in this build");
    }
    QByteArray pdf = textPdf(kPdfPages);
    QBuffer buffer(&pdf);
    buffer.open(QIODevice::ReadOnly);
    int pages = 0;
    bool ok = false;
    const QStringList texts = DocumentFormats::readPdfPageTexts(&buffer, &pages, &ok);
    QVERIFY(ok);
    QCOMPARE(pages, 3);
    QCOMPARE(texts.size(), 3);
    QVERIFY2(texts.at(0).contains(QStringLiteral("Квантавая")), qPrintable(texts.at(0)));
    QVERIFY(texts.at(2).contains(QStringLiteral("zebrafish")));

    QByteArray scan = imagePdf(20);
    QBuffer scanBuffer(&scan);
    scanBuffer.open(QIODevice::ReadOnly);
    const QStringList none = DocumentFormats::readPdfPageTexts(&scanBuffer, &pages, &ok);
    QVERIFY(ok);
    QCOMPARE(pages, 20);
    QVERIFY(none.isEmpty());
}

void TestFullText::djvuText()
{
    QTemporaryDir tmp;
    QString indirect;
    QByteArray djvu = makeDjvu(tmp.filePath(QStringLiteral("dj")), {QStringLiteral("Першая старонка"), QStringLiteral("second page ёж")},
                               true, &indirect);
    if (djvu.isEmpty()) {
        QSKIP("djvulibre tools (cjb2, djvm, djvused) not installed");
    }
    QBuffer buffer(&djvu);
    buffer.open(QIODevice::ReadOnly);
    bool ok = false;
    const QStringList pages = DocumentFormats::readDjvuPageTexts(&buffer, &ok);
    QVERIFY(ok);
    QCOMPARE(pages.size(), 2);
    QCOMPARE(pages.at(0).trimmed(), QStringLiteral("Першая старонка"));
    QCOMPARE(pages.at(1).trimmed(), QStringLiteral("second page ёж"));
    if (!indirect.isEmpty()) {
        QFile file(indirect);
        QVERIFY(file.open(QIODevice::ReadOnly));
        DocumentFormats::readDjvuPageTexts(&file, &ok);
        QVERIFY(!ok);  // indirect: handled by djvutxt in FullTextIndex
    }
}

void TestFullText::endToEnd()
{
    if (!m_pdfText) {
        QSKIP("neither QtPdf nor pdftotext available");
    }
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString library = ArchiveScanner::canonicalDirectory(tmp.filePath(QStringLiteral("lib")));
    QVERIFY(QDir().mkpath(library));
    QVERIFY(writeFile(library + "/science/physics.pdf", textPdf(kPdfPages)));
    QVERIFY(writeFile(library + "/scans/scan.pdf", imagePdf(12)));
    // A PDF inside a zip archive.
    QString zipError;
    const QByteArray zip = ZipWriter::singleEntryZip(QStringLiteral("inner.pdf"),
                                                     textPdf({QStringLiteral("Archive member about platypus anatomy.")}), &zipError);
    QVERIFY(writeFile(library + "/packed/archive.zip", zip));
    const QByteArray djvu = makeDjvu(tmp.filePath(QStringLiteral("dj")), {QStringLiteral("Першая старонка кнігі"),
                                                                          QStringLiteral("Другая старонка пра мамантаў")});
    const bool withDjvu = !djvu.isEmpty();
    if (withDjvu) {
        QVERIFY(writeFile(library + "/djvu/mammoths.djvu", djvu));
    }
    QVERIFY(writeFile(library + "/novels/novel.fb2", fb2WithText(QStringLiteral("Novel"), QStringLiteral("Story of the platypus"))));

    const QString dbPath = tmp.filePath(QStringLiteral("books.sqlite"));
    BookDatabase db;
    QString error;
    QVERIFY2(db.open(dbPath, &error), qPrintable(error));
    QCOMPARE(scanAndApply(db, library, true), withDjvu ? 5 : 4);
    const int physicsId = bookIdByFile(db, QStringLiteral("physics.pdf"));
    const int innerId = bookIdByFile(db, QStringLiteral("inner.pdf"));
    QVERIFY(physicsId > 0 && innerId > 0);

    FullTextIndex index;
    QVERIFY2(index.open(dbPath, &error), qPrintable(error));
    QCOMPARE(index.indexPath(), tmp.filePath(QStringLiteral("books.fulltext.sqlite")));
    QVERIFY(QFileInfo::exists(index.indexPath()));

    int lastDone = -1;
    int lastTotal = -1;
    FullTextStats stats = index.indexBooks(FullTextIndex::Options(), [&](int done, int total, const QString &) {
        lastDone = done;
        lastTotal = total;
    });
    QVERIFY2(stats.error.isEmpty(), qPrintable(stats.error));
    QCOMPARE(stats.candidates, withDjvu ? 4 : 3);  // fb2 is not in the default set
    QCOMPARE(stats.indexed, withDjvu ? 3 : 2);
    QCOMPARE(stats.noText, 1);  // the scan
    QCOMPARE(stats.failed, 0);
    QCOMPARE(lastDone, lastTotal);

    FullTextCounts counts = index.counts();
    QCOMPARE(counts.documents, withDjvu ? 4 : 3);
    QCOMPARE(counts.withText, withDjvu ? 3 : 2);
    QCOMPARE(counts.noText, 1);

    // Case-insensitive prefix search in Belarusian / Russian / English, page numbers, snippets.
    QList<FullTextHit> hits = index.search(QStringLiteral("КВАНТАВ фіз"));
    QCOMPARE(hits.size(), 1);
    QCOMPARE(hits.first().bookId, physicsId);
    QCOMPARE(hits.first().fileBookId, physicsId);
    QCOMPARE(hits.first().page, 1);
    QCOMPARE(hits.first().format, QStringLiteral("pdf"));
    QVERIFY2(hits.first().snippet.contains(FullTextIndex::kMatchStart + QStringLiteral("Квантавая") + FullTextIndex::kMatchEnd),
             qPrintable(hits.first().snippet));

    hits = index.search(QStringLiteral("елка"));  // the text has "Ёлка"
    QCOMPARE(hits.size(), 1);
    QCOMPARE(hits.first().page, 2);
    hits = index.search(QStringLiteral("ЁЛКА стоит"));
    QCOMPARE(hits.size(), 1);
    hits = index.search(QStringLiteral("\"gravitational constant\""));
    QCOMPARE(hits.size(), 1);
    QCOMPARE(hits.first().page, 2);
    QVERIFY(index.search(QStringLiteral("\"constant gravitational\"")).isEmpty());
    hits = index.search(QStringLiteral("zebra"));
    QCOMPARE(hits.size(), 1);
    QCOMPARE(hits.first().page, 3);
    QVERIFY(index.search(QStringLiteral("zebra -semi")).isEmpty());
    QCOMPARE(index.search(QStringLiteral("zebra OR gravitational")).size(), 2);
    QCOMPARE(index.search(QStringLiteral("particles OR gravitational"), 100, 1).size(), 1);  // max hits per book
    QVERIFY(index.search(QStringLiteral("semi-colon")).size() == 1);  // '-' inside a word is no operator
    QString searchError;
    index.search(QStringLiteral("NEAR( AND\" * ^col:"), 100, 3, 24, &searchError);
    QVERIFY2(searchError.isEmpty(), qPrintable(searchError));  // user input never breaks FTS5 syntax

    const QString physicsKey = index.search(QStringLiteral("zebra")).value(0).bookKey;
    QVERIFY(physicsKey.startsWith(QStringLiteral("file:")));
    hits = index.searchInBook(physicsKey, QStringLiteral("page OR particles OR gravitational"));
    QCOMPARE(hits.size(), 3);
    QCOMPARE(hits.at(0).page, 1);
    QCOMPARE(hits.at(1).page, 2);
    QCOMPARE(hits.at(2).page, 3);

    // A zip member.
    QCOMPARE(index.matchingBookIds(QStringLiteral("platypus")), QSet<int>{innerId});
    QCOMPARE(index.matchingBookIds(QStringLiteral("particles")), QSet<int>{physicsId});
    QVERIFY(index.matchingBookIds(QStringLiteral("nonexistentword")).isEmpty());

    if (withDjvu) {
        hits = index.search(QStringLiteral("мамант"));
        QCOMPARE(hits.size(), 1);
        QCOMPARE(hits.first().format, QStringLiteral("djvu"));
        QCOMPARE(hits.first().page, 2);
        QVERIFY(hits.first().snippet.contains(QStringLiteral("мамантаў")));
    }

    // Re-index: nothing changed → nothing read.
    stats = index.indexBooks(FullTextIndex::Options());
    QVERIFY2(stats.error.isEmpty(), qPrintable(stats.error));
    QCOMPARE(stats.indexed + stats.noText + stats.failed, 0);
    QCOMPARE(stats.unchanged, withDjvu ? 4 : 3);

    // Changed file → re-indexed (old pages replaced); the book keeps its identity.
    QTest::qWait(1100);  // mtime has 1 s resolution
    QVERIFY(writeFile(library + "/science/physics.pdf",
                      textPdf({QStringLiteral("Second edition: thermodynamics only."), QStringLiteral("Entropy grows.")})));
    QCOMPARE(scanAndApply(db, library, false), withDjvu ? 5 : 4);
    stats = index.indexBooks(FullTextIndex::Options());
    QCOMPARE(stats.indexed, 1);
    QCOMPARE(stats.unchanged, withDjvu ? 3 : 2);
    QVERIFY(index.search(QStringLiteral("zebrafish")).isEmpty());
    hits = index.search(QStringLiteral("entropy"));
    QCOMPARE(hits.size(), 1);
    QCOMPARE(hits.first().page, 2);

    // Removed book → dropped from the index.
    QVERIFY(QFile::remove(library + "/science/physics.pdf"));
    const IncrementalScanPlan plan = ArchiveScanner::planIncrementalScan(library, db.knownFiles(library));
    QCOMPARE(plan.missingFiles, QStringList{QStringLiteral("science/physics.pdf")});
    QString applyError;
    QVERIFY(db.applyScanResult({}, {}, false, plan.missingFiles, library, &applyError));
    QVERIFY(db.migrate(&applyError));
    stats = index.indexBooks(FullTextIndex::Options());
    QVERIFY2(stats.error.isEmpty(), qPrintable(stats.error));
    QCOMPARE(stats.removed, 1);
    QVERIFY(index.search(QStringLiteral("entropy")).isEmpty());
    QCOMPARE(index.counts().documents, withDjvu ? 3 : 2);

    // A second instance (e.g. the GUI thread) sees the committed index. Rescans renumber
    // books.id; the index is keyed by book_key, so ids are resolved against the current DB.
    FullTextIndex reader;
    QVERIFY(reader.open(dbPath, &error));
    QCOMPARE(reader.matchingBookIds(QStringLiteral("platypus")), QSet<int>{bookIdByFile(db, QStringLiteral("inner.pdf"))});
}

void TestFullText::optInFormats()
{
    QTemporaryDir tmp;
    const QString library = ArchiveScanner::canonicalDirectory(tmp.filePath(QStringLiteral("lib")));
    QVERIFY(QDir().mkpath(library));
    QVERIFY(writeFile(library + "/novel.fb2",
                      fb2WithText(QStringLiteral("Novel"), QStringLiteral("Гісторыя пра бабра і выдру. Ёжик в тумане."))));
    const QString dbPath = tmp.filePath(QStringLiteral("lib.sqlite"));
    BookDatabase db;
    QString error;
    QVERIFY(db.open(dbPath, &error));
    QCOMPARE(scanAndApply(db, library, true), 1);
    const int id = bookIdByFile(db, QStringLiteral("novel.fb2"));

    FullTextIndex index;
    QVERIFY(index.open(dbPath, &error));
    FullTextStats stats = index.indexBooks(FullTextIndex::Options());
    QCOMPARE(stats.candidates, 0);
    QVERIFY(index.search(QStringLiteral("бабр")).isEmpty());

    FullTextIndex::Options options;
    options.formats = QStringList{QStringLiteral("fb2")};
    stats = index.indexBooks(options);
    QCOMPARE(stats.indexed, 1);
    const QList<FullTextHit> hits = index.search(QStringLiteral("выдр"));
    QCOMPARE(hits.size(), 1);
    QCOMPARE(hits.first().bookId, id);
    QCOMPARE(hits.first().page, 0);  // no pages in FB2
    QCOMPARE(index.search(QStringLiteral("ежик туман")).size(), 1);
    QVERIFY(index.search(QStringLiteral("bm90")).isEmpty());  // <binary> is not text
    // Switching the format off again keeps what is indexed.
    stats = index.indexBooks(FullTextIndex::Options());
    QCOMPARE(stats.removed, 0);
    QCOMPARE(index.search(QStringLiteral("выдр")).size(), 1);
}

void TestFullText::plainTextFormats()
{
    QByteArray rtf("{\\rtf1\\ansi\\ansicpg1251{\\fonttbl{\\f0 Arial;}}{\\*\\generator Test;}"
                   "\\f0 \\'cf\\'f0\\'e8\\'e2\\'e5\\'f2 world\\par Second \\u1041?{\\info{\\title Hidden}}}");
    QBuffer rtfBuffer(&rtf);
    rtfBuffer.open(QIODevice::ReadOnly);
    QCOMPARE(DocumentFormats::readPlainText(QStringLiteral("rtf"), &rtfBuffer), QStringLiteral("Привет world\nSecond Б"));

    QString error;
    QByteArray docx = ZipWriter::archive(
        {{QStringLiteral("[Content_Types].xml"), QByteArray("<Types/>")},
         {QStringLiteral("word/document.xml"),
          QByteArray("<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body>"
                     "<w:p><w:r><w:t>Першы</w:t></w:r><w:r><w:t xml:space=\"preserve\"> абзац</w:t></w:r></w:p>"
                     "<w:p><w:r><w:t>Second</w:t></w:r></w:p></w:body></w:document>")}},
        &error);
    QBuffer docxBuffer(&docx);
    docxBuffer.open(QIODevice::ReadOnly);
    QCOMPARE(DocumentFormats::readPlainText(QStringLiteral("docx"), &docxBuffer), QStringLiteral("Першы абзац\nSecond\n"));
}

void TestFullText::multiFormatBook()
{
    if (!m_pdfText) {
        QSKIP("neither QtPdf nor pdftotext available");
    }
    // book.fb2 + book.pdf in one folder = one book shown as the fb2 row; a hit in the PDF
    // reports the fb2 row's id (what the table lists) and the PDF row as fileBookId.
    QTemporaryDir tmp;
    const QString library = ArchiveScanner::canonicalDirectory(tmp.filePath(QStringLiteral("lib")));
    QVERIFY(QDir().mkpath(library));
    QVERIFY(writeFile(library + "/x/book.fb2", fb2WithText(QStringLiteral("Book"), QStringLiteral("Short text"))));
    QVERIFY(writeFile(library + "/x/book.pdf", textPdf({QStringLiteral("Only the PDF mentions the axolotl salamander.")})));
    const QString dbPath = tmp.filePath(QStringLiteral("lib.sqlite"));
    BookDatabase db;
    QString error;
    QVERIFY(db.open(dbPath, &error));
    QCOMPARE(scanAndApply(db, library, true), 2);
    const int fb2Id = bookIdByFile(db, QStringLiteral("book.fb2"));
    const QList<BookRecord> siblings = db.formatSiblings(fb2Id);
    QCOMPARE(siblings.size(), 2);
    const int pdfId = siblings.at(1).id;
    QCOMPARE(siblings.at(1).format, QStringLiteral("pdf"));

    FullTextIndex index;
    QVERIFY(index.open(dbPath, &error));
    QCOMPARE(index.indexBooks(FullTextIndex::Options()).indexed, 1);
    const QList<FullTextHit> hits = index.search(QStringLiteral("axolotl"));
    QCOMPARE(hits.size(), 1);
    QCOMPARE(hits.first().bookId, fb2Id);
    QCOMPARE(hits.first().fileBookId, pdfId);
    QCOMPARE(index.matchingBookIds(QStringLiteral("axolotl")), QSet<int>{fb2Id});
}

int main(int argc, char *argv[])
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QGuiApplication app(argc, argv);
    TestFullText test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_fulltext.moc"
