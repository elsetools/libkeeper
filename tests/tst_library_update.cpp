#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

#include "archive_scanner.h"
#include "book_database.h"
#include "book_table_model.h"

namespace {

QByteArray fb2(const QString &title, const QString &lastName, const QString &genre = QStringLiteral("prose"))
{
    return QStringLiteral(
               "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
               "<FictionBook><description><title-info>"
               "<genre>%3</genre><author><first-name>A</first-name><last-name>%2</last-name></author>"
               "<book-title>%1</book-title><lang>ru</lang><date>1999</date>"
               "</title-info></description><body/></FictionBook>")
        .arg(title, lastName, genre)
        .toUtf8();
}

bool writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

int scanAndApply(BookDatabase &db, const QString &library, const QStringList &files, bool fullRebuild,
                 const QStringList &removed = {})
{
    const ScanResult result = ArchiveScanner::scanFiles(library, files);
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

} // namespace

class TestLibraryUpdate : public QObject {
    Q_OBJECT

private slots:
    void incrementalUpdate_addsOnlyNewChangedAndRemovesMissing();
    void incrementalUpdate_retryOnlyForFailedFiles();
    void model_keepsOnlyAFewPagesInMemory();
    void filter_isUnicodeCaseInsensitive();
    void filter_yearBounds();
    void legacyDatabase_isMigrated();
};

void TestLibraryUpdate::incrementalUpdate_addsOnlyNewChangedAndRemovesMissing()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString library = ArchiveScanner::canonicalDirectory(QDir(tmp.path()).filePath(QStringLiteral("lib")));
    QVERIFY(writeFile(library + "/a/one.fb2", fb2("One", "Alpha")));
    QVERIFY(writeFile(library + "/b/two.fb2", fb2("Two", "Beta")));
    const QString library2 = ArchiveScanner::canonicalDirectory(library);

    BookDatabase db;
    QString error;
    QVERIFY2(db.open(tmp.filePath("test.sqlite"), &error), qPrintable(error));
    QCOMPARE(scanAndApply(db, library2, ArchiveScanner::listScannableFiles(library2), true), 2);
    QCOMPARE(db.totalBookCount(), 2);

    // Nothing changed → nothing to do.
    IncrementalScanPlan plan = ArchiveScanner::planIncrementalScan(library2, db.knownFiles(library2));
    QVERIFY(plan.filesToScan().isEmpty());
    QVERIFY(plan.missingFiles.isEmpty());
    QCOMPARE(plan.unchangedCount, 2);

    // Add one file, change one, delete one.
    QVERIFY(writeFile(library2 + "/c/three.fb2", fb2("Three", "Gamma")));
    QVERIFY(writeFile(library2 + "/a/one.fb2", fb2("One (2nd edition)", "Alpha")));
    QVERIFY(QFile::remove(library2 + "/b/two.fb2"));

    plan = ArchiveScanner::planIncrementalScan(library2, db.knownFiles(library2));
    QCOMPARE(plan.newFiles.size(), 1);
    QVERIFY(plan.newFiles.first().endsWith("three.fb2"));
    QCOMPARE(plan.changedFiles.size(), 1);
    QVERIFY(plan.changedFiles.first().endsWith("one.fb2"));
    QCOMPARE(plan.missingFiles, QStringList{QStringLiteral("b/two.fb2")});

    QCOMPARE(scanAndApply(db, library2, plan.filesToScan(), false, plan.missingFiles), 2);
    QCOMPARE(db.totalBookCount(), 2);

    QString queryError;
    const QVector<int> ids = db.queryBookIds({}, BookDatabase::TitleColumn, Qt::AscendingOrder, &queryError);
    QVERIFY2(queryError.isEmpty(), qPrintable(queryError));
    const QHash<int, BookRecord> books = db.loadBooksByIds(ids, &queryError);
    QStringList titles;
    for (int id : ids) {
        titles << books.value(id).title;
    }
    QCOMPARE(titles, (QStringList{QStringLiteral("One (2nd edition)"), QStringLiteral("Three")}));

    plan = ArchiveScanner::planIncrementalScan(library2, db.knownFiles(library2));
    QVERIFY(plan.filesToScan().isEmpty());
    QVERIFY(plan.missingFiles.isEmpty());

    // Plain files are stored with entry_path '' (schema contract), never NULL.
    QSqlDatabase raw = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("raw-check"));
    raw.setDatabaseName(tmp.filePath("test.sqlite"));
    QVERIFY(raw.open());
    QSqlQuery check(raw);
    QVERIFY(check.exec(QStringLiteral("SELECT COUNT(*) FROM books WHERE entry_path IS NULL")) && check.next());
    QCOMPARE(check.value(0).toInt(), 0);
    QVERIFY(check.exec(QStringLiteral("SELECT COUNT(*) FROM books WHERE entry_path = ''")) && check.next());
    QCOMPARE(check.value(0).toInt(), 2);
    check.finish();
    raw.close();
    raw = QSqlDatabase();
    QSqlDatabase::removeDatabase(QStringLiteral("raw-check"));
}

void TestLibraryUpdate::incrementalUpdate_retryOnlyForFailedFiles()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString library = ArchiveScanner::canonicalDirectory(tmp.path());
    QVERIFY(writeFile(library + "/ok.fb2", fb2("Ok", "Alpha")));

    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("test.sqlite"), &error));
    QCOMPARE(scanAndApply(db, library, ArchiveScanner::listScannableFiles(library), true), 1);

    // Simulate an archive that previously had read errors.
    ScannedArchiveRecord broken;
    broken.pathToArchive = QStringLiteral("broken.zip");
    broken.absolutePath = library + "/broken.zip";
    QVERIFY(writeFile(broken.absolutePath, "not a zip"));
    const QFileInfo info(broken.absolutePath);
    broken.fileSize = info.size();
    broken.modifiedTime = info.lastModified().toSecsSinceEpoch();
    broken.fullyScanned = false;
    QVERIFY(db.applyScanResult({}, {broken}, false, {}, library, &error));

    const IncrementalScanPlan plan = ArchiveScanner::planIncrementalScan(library, db.knownFiles(library));
    QVERIFY(plan.newFiles.isEmpty());
    QVERIFY(plan.changedFiles.isEmpty());
    QCOMPARE(plan.retryFiles.size(), 1);
}

void TestLibraryUpdate::model_keepsOnlyAFewPagesInMemory()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("test.sqlite"), &error));

    QList<BookRecord> books;
    const int total = 5000;
    for (int i = 0; i < total; ++i) {
        BookRecord book;
        book.title = QStringLiteral("Title %1").arg(i, 5, 10, QLatin1Char('0'));
        book.author = QStringLiteral("Author %1").arg(i % 50);
        book.archivePath = QStringLiteral("/lib/a.zip");
        book.entryPath = QStringLiteral("%1.fb2").arg(i);
        book.yearOfPublication = 1900 + i % 100;
        books << book;
    }
    QVERIFY2(db.applyScanResult(books, {}, true, {}, QStringLiteral("/lib"), &error), qPrintable(error));
    QVERIFY(db.migrate(&error));

    BookTableModel model;
    model.setDatabase(&db);
    QCOMPARE(model.rowCount(), total);
    QCOMPARE(model.cachedRowCount(), 0);

    // Touch rows across the whole table, like scrolling.
    for (int row = 0; row < total; row += 37) {
        QVERIFY(!model.data(model.index(row, BookDatabase::TitleColumn)).toString().isEmpty());
        QVERIFY(model.cachedRowCount() <= BookTableModel::kPageSize * BookTableModel::kMaxCachedPages);
    }

    model.sort(BookDatabase::TitleColumn, Qt::DescendingOrder);
    QCOMPARE(model.data(model.index(0, BookDatabase::TitleColumn)).toString(), QStringLiteral("Title 04999"));

    // Check marks follow the book, not the row.
    model.setChecked({0}, true);
    const int checkedId = model.bookIdAt(0);
    model.sort(BookDatabase::TitleColumn, Qt::AscendingOrder);
    QCOMPARE(model.checkedIds(), QSet<int>{checkedId});
    QCOMPARE(model.data(model.index(total - 1, 0), Qt::CheckStateRole).toInt(), int(Qt::Checked));

    BookFilter filter;
    filter.publicationYearFrom = 1990;
    model.setFilter(filter);
    QCOMPARE(model.rowCount(), 500);
}

void TestLibraryUpdate::filter_isUnicodeCaseInsensitive()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("test.sqlite"), &error));

    BookRecord war;
    war.title = QStringLiteral("Война и мир");
    war.author = QStringLiteral("Лев Толстой");
    war.genre = QStringLiteral("prose_rus_classic");
    war.archivePath = QStringLiteral("/lib/1.fb2");
    BookRecord tree;
    tree.title = QStringLiteral("Ёлка у Христа");
    tree.author = QStringLiteral("Фёдор Достоевский");
    tree.archivePath = QStringLiteral("/lib/2.fb2");
    QVERIFY(db.applyScanResult({war, tree}, {}, true, {}, QStringLiteral("/lib"), &error));
    QVERIFY(db.migrate(&error));

    BookFilter filter;
    filter.title = QStringLiteral("ВОЙНА");
    QCOMPARE(db.queryBookIds(filter, 1, Qt::AscendingOrder, &error).size(), 1);

    filter = {};
    filter.title = QStringLiteral("елка");  // ё/е folding
    QCOMPARE(db.queryBookIds(filter, 1, Qt::AscendingOrder, &error).size(), 1);

    filter = {};
    filter.author = QStringLiteral("федор");
    QCOMPARE(db.queryBookIds(filter, 1, Qt::AscendingOrder, &error).size(), 1);

    filter = {};
    filter.title = QStringLiteral("100%");  // LIKE wildcards are escaped
    QCOMPARE(db.queryBookIds(filter, 1, Qt::AscendingOrder, &error).size(), 0);
}

void TestLibraryUpdate::filter_yearBounds()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("test.sqlite"), &error));

    QVector<BookRecord> books;
    const int years[] = {0, 1990, 2010};  // 0 = unknown publication year
    for (int i = 0; i < 3; ++i) {
        BookRecord book;
        book.title = QStringLiteral("Book %1").arg(i);
        book.author = QStringLiteral("Author");
        book.yearOfPublication = years[i];
        book.yearAddedToLibrary = 2026;
        book.archivePath = QStringLiteral("/lib/%1.fb2").arg(i);
        books << book;
    }
    QVERIFY(db.applyScanResult(books, {}, true, {}, QStringLiteral("/lib"), &error));
    QVERIFY(db.migrate(&error));

    const auto count = [&](const BookFilter &filter) {
        return db.queryBookIds(filter, BookDatabase::AuthorColumn, Qt::AscendingOrder, &error).size();
    };
    BookFilter filter;
    // Bounds that exclude nothing are dropped from the SQL; the result must not change.
    filter.addedYearFrom = 2026;
    filter.addedYearTo = 2026;
    QCOMPARE(count(filter), 3);
    filter.addedYearFrom = 2027;
    QCOMPARE(count(filter), 0);

    filter = {};
    filter.publicationYearFrom = 1;  // excludes the unknown year, so it is not a no-op
    QCOMPARE(count(filter), 2);
    filter.publicationYearFrom = 2000;
    QCOMPARE(count(filter), 1);
    filter = {};
    filter.publicationYearTo = 2010;
    QCOMPARE(count(filter), 3);
    filter.publicationYearTo = 2000;
    QCOMPARE(count(filter), 2);
}

void TestLibraryUpdate::legacyDatabase_isMigrated()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString path = tmp.filePath("legacy.sqlite");
    {
        QSqlDatabase legacy = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("legacy"));
        legacy.setDatabaseName(path);
        QVERIFY(legacy.open());
        QSqlQuery q(legacy);
        QVERIFY(q.exec("CREATE TABLE books (id INTEGER PRIMARY KEY AUTOINCREMENT, title TEXT NOT NULL, author TEXT, "
                       "genre TEXT, series TEXT, year_of_publication INTEGER, year_added_to_library INTEGER, "
                       "language TEXT, archive_path TEXT NOT NULL, entry_path TEXT, UNIQUE(archive_path, entry_path))"));
        QVERIFY(q.exec("CREATE TABLE scanned_archives (path_to_archive TEXT PRIMARY KEY, "
                       "fully_scanned INTEGER NOT NULL DEFAULT 0, books_count INTEGER NOT NULL DEFAULT 0)"));
        QVERIFY(q.exec("INSERT INTO books (title, author, archive_path, entry_path) "
                       "VALUES ('Мастер и Маргарита', 'Михаил Булгаков', '/lib/x.zip', 'a.fb2')"));
        QVERIFY(q.exec("INSERT INTO scanned_archives VALUES ('x.zip', 1, 1)"));
        legacy.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("legacy"));

    BookDatabase db;
    QString error;
    QVERIFY2(db.open(path, &error), qPrintable(error));
    QVERIFY(db.needsMigration());
    QVERIFY2(db.migrate(&error), qPrintable(error));
    QVERIFY(!db.needsMigration());

    BookFilter filter;
    filter.author = QStringLiteral("БУЛГАКОВ");
    QCOMPARE(db.queryBookIds(filter, 2, Qt::AscendingOrder, &error).size(), 1);

    const QHash<QString, KnownFileState> known = db.knownFiles(QStringLiteral("/lib"));
    QVERIFY(known.contains(QStringLiteral("x.zip")));
    QCOMPARE(known.value(QStringLiteral("x.zip")).fileSize, qint64(-1));
}

QTEST_GUILESS_MAIN(TestLibraryUpdate)
#include "tst_library_update.moc"
