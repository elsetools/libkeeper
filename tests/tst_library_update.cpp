#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QStandardPaths>
#include <QSqlQuery>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include "archive_scanner.h"
#include "book_database.h"
#include "book_files.h"
#include "genre_catalog.h"
#include "book_table_model.h"
#include "book_matching.h"
#include "collection_insights.h"
#include "reader_devices.h"
#include <QImage>
#include <QBuffer>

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
    void filter_languageSpellings();
    void v4_relativePathsAndRelocate();
    void v4_userDataSurvivesRebuild();
    void v4_editsAndAliasesSurviveRescan();
    void v4_searchEverythingAndFolding();
    void v4_userDataBackupRoundTrip();
    void export_kindleFormats();
    void genres_categories();
    void legacyDatabase_isMigrated();
    void v5_formatsOfOneBook();
    void v5_folderFilter();
    void v5_modelMergesCollections();
    void matching_keys();
    void insights_alsoInAndGenreSuggestions();
    void history_openedFilter();
    void devices_identifyAndSendToKindle();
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

namespace {
BookRecord makeBook(const QString &root, const QString &file, const QString &title, const QString &author,
                    const QString &libId = QString())
{
    BookRecord book;
    book.title = title;
    book.author = author;
    book.authors = {author};
    book.series = QStringLiteral("Серия");
    book.archivePath = root + QLatin1Char('/') + file;
    book.libId = libId;
    book.annotation = QStringLiteral("Роман о ЛЮБВИ и войне");
    return book;
}

int countIds(BookDatabase &db, const BookFilter &filter)
{
    QString error;
    return int(db.queryBookIds(filter, BookDatabase::AuthorColumn, Qt::AscendingOrder, &error).size());
}
} // namespace

void TestLibraryUpdate::v4_relativePathsAndRelocate()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString lib = tmp.filePath("lib");
    QVERIFY(writeFile(lib + "/a/one.fb2", fb2("One", "First")));
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("test.sqlite"), &error));
    QCOMPARE(scanAndApply(db, lib, {lib + "/a/one.fb2"}, true), 1);
    QCOMPARE(db.libraryRoot(), QDir::cleanPath(lib));

    {
        QSqlDatabase raw = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("raw"));
        raw.setDatabaseName(tmp.filePath("test.sqlite"));
        QVERIFY(raw.open());
        QSqlQuery q(raw);
        QVERIFY(q.exec("SELECT archive_path, book_key, added_date, format FROM books") && q.next());
        QCOMPARE(q.value(0).toString(), QStringLiteral("a/one.fb2"));
        QCOMPARE(q.value(1).toString(), QStringLiteral("file:a/one.fb2") + QChar(0x1f));
        QCOMPARE(q.value(2).toString(), QDate::currentDate().toString(Qt::ISODate));
        QCOMPARE(q.value(3).toString(), QStringLiteral("fb2"));
    }
    QSqlDatabase::removeDatabase(QStringLiteral("raw"));

    // Move the library: paths stay valid after pointing the DB at the new folder.
    const QString moved = tmp.filePath("moved");
    QVERIFY(QDir().rename(lib, moved));
    QVERIFY(!db.relocateLibrary(tmp.filePath("nowhere"), &error));
    QVERIFY2(db.relocateLibrary(moved, &error), qPrintable(error));
    const QVector<int> ids = db.queryBookIds({}, BookDatabase::AuthorColumn, Qt::AscendingOrder, &error);
    const BookRecord book = db.loadBooksByIds(ids, &error).value(ids.first());
    QCOMPARE(book.archivePath, QDir::cleanPath(moved + "/a/one.fb2"));
    QVERIFY(!ArchiveScanner::readBook(book, &error).isEmpty());

    // Incremental update after the move finds nothing new.
    const IncrementalScanPlan plan = ArchiveScanner::planIncrementalScan(moved, db.knownFiles(moved));
    QCOMPARE(plan.filesToScan().size(), 0);
    QCOMPARE(plan.missingFiles.size(), 0);
}

void TestLibraryUpdate::v4_userDataSurvivesRebuild()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("test.sqlite"), &error));
    const QString root = QStringLiteral("/lib");
    QVERIFY(db.applyScanResult({makeBook(root, "1.fb2", "Alpha", "Ann", "100"), makeBook(root, "2.fb2", "Beta", "Bob")},
                               {}, true, {}, root, &error));
    QVERIFY(db.migrate(&error));
    QVector<int> ids = db.queryBookIds({}, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    QHash<int, BookRecord> books = db.loadBooksByIds(ids, &error);
    const QString alphaKey = books.value(ids[0]).bookKey;
    const QString betaKey = books.value(ids[1]).bookKey;
    QCOMPARE(alphaKey, QStringLiteral("lib:100"));

    QVERIFY(db.setRating({alphaKey}, 4, &error));
    QVERIFY(db.setRead({alphaKey, betaKey}, true, &error));
    QVERIFY(db.setReview(betaKey, QStringLiteral("Хорошая"), &error));
    const int group = db.createGroup(QStringLiteral("To read"), &error);
    QVERIFY(group > 1);
    QVERIFY(db.addToGroup(group, {betaKey}, &error));
    QVERIFY(db.addToGroup(1, {alphaKey}, &error));

    // Full rebuild deletes and re-inserts every row (new ids); user data is keyed by book_key.
    QVERIFY(db.applyScanResult({makeBook(root, "1.fb2", "Alpha", "Ann", "100"), makeBook(root, "2.fb2", "Beta", "Bob")},
                               {}, true, {}, root, &error));
    QVERIFY(db.migrate(&error));
    ids = db.queryBookIds({}, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    books = db.loadBooksByIds(ids, &error);
    QCOMPARE(books.value(ids[0]).userRating, 4);
    QVERIFY(books.value(ids[0]).userRead);
    QCOMPARE(db.userData(betaKey).review, QStringLiteral("Хорошая"));
    QCOMPARE(db.userData(betaKey).groupIds, QList<int>{group});

    BookFilter filter;
    filter.userRatingMin = 3;
    QCOMPARE(countIds(db, filter), 1);
    filter = {};
    filter.groupId = 1;
    QCOMPARE(countIds(db, filter), 1);
    filter = {};
    filter.readState = 2;
    QCOMPARE(countIds(db, filter), 0);
    QVERIFY(db.setRead({betaKey}, false, &error));
    QCOMPARE(countIds(db, filter), 1);

    // Sorting by rating works (and puts the rated book last in ascending order).
    const QVector<int> byRating = db.queryBookIds({}, BookDatabase::RatingColumn, Qt::AscendingOrder, &error);
    QCOMPARE(db.loadBooksByIds({byRating.last()}, &error).value(byRating.last()).bookKey, alphaKey);

    QVERIFY(db.deleteGroup(1, &error));  // builtin: emptied, not removed
    QCOMPARE(db.groups().first().id, 1);
    QCOMPARE(db.groups().first().bookCount, 0);
}

void TestLibraryUpdate::v4_editsAndAliasesSurviveRescan()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString lib = tmp.filePath("lib");
    QVERIFY(writeFile(lib + "/1.fb2", fb2("Original", "Tolstoy")));
    QVERIFY(writeFile(lib + "/2.fb2", fb2("Second", "Tolstoy")));
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("test.sqlite"), &error));
    QCOMPARE(scanAndApply(db, lib, {lib + "/1.fb2", lib + "/2.fb2"}, true), 2);

    BookFilter filter;
    filter.title = QStringLiteral("Original");
    const QVector<int> ids = db.queryBookIds(filter, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    QCOMPARE(ids.size(), 1);
    BookEdit edit;
    edit.title = QStringLiteral("Исправленное");
    edit.series = QStringLiteral("Цикл");
    edit.seriesNumber = 2;
    QVERIFY2(db.editBooks(ids, edit, &error), qPrintable(error));

    int changed = 0;
    QVERIFY2(db.renameAuthor(QStringLiteral("A Tolstoy"), QStringLiteral("Лев Толстой"), &changed, &error), qPrintable(error));
    QCOMPARE(changed, 2);

    // Rescan both files: the corrections are re-applied to the new rows.
    QCOMPARE(scanAndApply(db, lib, {lib + "/1.fb2", lib + "/2.fb2"}, false), 2);
    filter = {};
    filter.title = QStringLiteral("исправл");
    QVector<int> found = db.queryBookIds(filter, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    QCOMPARE(found.size(), 1);
    const BookRecord book = db.loadBooksByIds(found, &error).value(found.first());
    QCOMPARE(book.series, QStringLiteral("Цикл"));
    QCOMPARE(book.seriesNumber, 2);
    QCOMPARE(book.author, QStringLiteral("Лев Толстой"));
    filter = {};
    filter.author = QStringLiteral("толстой");
    QCOMPARE(countIds(db, filter), 2);
    QVERIFY(db.authorNames(QStringLiteral("tolstoy"), 10).isEmpty());  // merged away

    // Clearing the edit restores the file's title (the author alias still applies).
    QVERIFY2(db.clearEdits(found, &error), qPrintable(error));
    filter = {};
    filter.title = QStringLiteral("original");
    found = db.queryBookIds(filter, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    QCOMPARE(found.size(), 1);
    QCOMPARE(db.loadBooksByIds(found, &error).value(found.first()).author, QStringLiteral("Лев Толстой"));

    QVERIFY(db.renameSeries(QStringLiteral("серия-нет"), QStringLiteral("x"), &changed, &error));
    QCOMPARE(changed, 0);
}

void TestLibraryUpdate::v4_searchEverythingAndFolding()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("test.sqlite"), &error));
    const QString root = QStringLiteral("/lib");
    BookRecord onegin = makeBook(root, "1.fb2", QStringLiteral("Евгений Онегин"), QStringLiteral("Александр Пушкин"));
    BookRecord other = makeBook(root, "2.fb2", QStringLiteral("Мёртвые души"), QStringLiteral("Николай Гоголь"));
    other.annotation = QStringLiteral("Поэма");
    other.keywords = QStringLiteral("ПОЭМА, классика");
    QVERIFY(db.applyScanResult({onegin, other}, {}, true, {}, root, &error));
    QVERIFY(db.migrate(&error));

    BookFilter filter;
    filter.anyText = QStringLiteral("пуш евг");
    QCOMPARE(countIds(db, filter), 1);
    filter.anyText = QStringLiteral("ПУШ гоголь");
    QCOMPARE(countIds(db, filter), 0);
    filter.anyText = QStringLiteral("ни мерт");  // 2-letter word goes through LIKE, ё folded
    QCOMPARE(countIds(db, filter), 1);
    filter.anyText = QStringLiteral("серия");    // series column
    QCOMPARE(countIds(db, filter), 2);

    filter = {};
    filter.annotation = QStringLiteral("любв");  // Cyrillic case folding via fold()
    QCOMPARE(countIds(db, filter), 1);
    filter = {};
    filter.keywords = QStringLiteral("поэма");
    QCOMPARE(countIds(db, filter), 1);

    // Presets round-trip.
    BookFilter preset;
    preset.anyText = QStringLiteral("x");
    preset.readState = 2;
    preset.genreCodes = {QStringLiteral("sf")};
    QCOMPARE(BookFilter::fromVariantMap(preset.toVariantMap()), preset);
}

void TestLibraryUpdate::v4_userDataBackupRoundTrip()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString root = QStringLiteral("/lib");
    QJsonObject backup;
    {
        BookDatabase db;
        QString error;
        QVERIFY(db.open(tmp.filePath("a.sqlite"), &error));
        QVERIFY(db.applyScanResult({makeBook(root, "1.fb2", "Alpha", "Ann", "100")}, {}, true, {}, root, &error));
        QVERIFY(db.migrate(&error));
        QVERIFY(db.setRating({QStringLiteral("lib:100")}, 5, &error));
        QVERIFY(db.addToGroup(db.createGroup(QStringLiteral("Shelf"), &error), {QStringLiteral("lib:100")}, &error));
        const QVector<int> ids = db.queryBookIds({}, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
        BookEdit edit;
        edit.title = QStringLiteral("Alpha (fixed)");
        QVERIFY(db.editBooks(ids, edit, &error));
        int changed = 0;
        QVERIFY(db.renameSeries(QStringLiteral("Серия"), QStringLiteral("Series"), &changed, &error));
        backup = db.exportUserData();
    }
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("b.sqlite"), &error));
    QVERIFY(db.applyScanResult({makeBook(root, "1.fb2", "Alpha", "Ann", "100")}, {}, true, {}, root, &error));
    QVERIFY(db.migrate(&error));
    QVERIFY2(db.importUserData(backup, &error), qPrintable(error));
    const QVector<int> ids = db.queryBookIds({}, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    const BookRecord book = db.loadBooksByIds(ids, &error).value(ids.first());
    QCOMPARE(book.title, QStringLiteral("Alpha (fixed)"));
    QCOMPARE(book.series, QStringLiteral("Series"));
    QCOMPARE(book.userRating, 5);
    QCOMPARE(db.groups().size(), 2);
    QVERIFY(!db.importUserData(QJsonObject{{QStringLiteral("format"), QStringLiteral("other")}}, &error));
}

void TestLibraryUpdate::export_kindleFormats()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString lib = tmp.filePath("lib");
    QVERIFY(writeFile(lib + "/1.fb2", fb2("Kindle Book", "Author")));
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("test.sqlite"), &error));
    QCOMPARE(scanAndApply(db, lib, {lib + "/1.fb2"}, true), 1);
    const QVector<int> ids = db.queryBookIds({}, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    const BookRecord book = db.loadBooksByIds(ids, &error).value(ids.first());

    QVERIFY(BookFiles::needsConverter(QStringLiteral("azw3")));
    QVERIFY(BookFiles::needsConverter(QStringLiteral("mobi")));
    QVERIFY(!BookFiles::needsConverter(QStringLiteral("fb2.zip")));
    QVERIFY(!BookFiles::converterAvailable(QStringLiteral("no-such-converter-xyz %in %out")));

    // A stand-in converter (cp) checks the plumbing: input/output paths, extension, unique names.
    if (!QStandardPaths::findExecutable(QStringLiteral("cp")).isEmpty()) {
        BookFiles::ExportOptions options;
        options.format = QStringLiteral("azw3");
        options.converterCommand = QStringLiteral("cp %in %out");
        QString finalPath;
        QVERIFY2(BookFiles::exportBook(book, tmp.filePath("out/Author/Kindle Book.fb2"), options, &error, &finalPath),
                 qPrintable(error));
        QCOMPARE(finalPath, tmp.filePath("out/Author/Kindle Book.azw3"));
        QVERIFY2(BookFiles::exportBook(book, tmp.filePath("out/Author/Kindle Book.fb2"), options, &error, &finalPath),
                 qPrintable(error));
        QCOMPARE(finalPath, tmp.filePath("out/Author/Kindle Book_1.azw3"));
        options.format = QStringLiteral("mobi");
        QVERIFY(BookFiles::exportBook(book, tmp.filePath("out/x.fb2"), options, &error, &finalPath));
        QCOMPARE(finalPath, tmp.filePath("out/x.mobi"));

        // EPUB books are converted too (input keeps the .epub extension for the converter).
        BookRecord epub = book;
        epub.format = QStringLiteral("epub");
        epub.archivePath = tmp.filePath("book.epub");
        QVERIFY(writeFile(epub.archivePath, QByteArray("PK fake epub")));
        epub.entryPath.clear();
        options.format = QStringLiteral("azw3");
        options.converterCommand = QStringLiteral("sh -c \"case '%in' in *.epub) cp '%in' '%out';; *) exit 3;; esac\"");
        QVERIFY2(BookFiles::exportBook(epub, tmp.filePath("out/e.epub"), options, &error, &finalPath), qPrintable(error));
        QCOMPARE(finalPath, tmp.filePath("out/e.azw3"));

        // A failing converter reports its output.
        options.converterCommand = QStringLiteral("sh -c \"echo boom; exit 2\"");
        QVERIFY(!BookFiles::exportBook(book, tmp.filePath("out/y.fb2"), options, &error));
        QVERIFY2(error.contains(QStringLiteral("boom")), qPrintable(error));
    }

    // Real conversion when Calibre is installed: AZW3 = MOBI container, KF8 (version 8).
    if (BookFiles::converterAvailable(QStringLiteral("ebook-convert"))) {
        BookFiles::ExportOptions options;
        options.format = QStringLiteral("azw3");
        options.converterCommand = QStringLiteral("ebook-convert %in %out");
        QString finalPath;
        QVERIFY2(BookFiles::exportBook(book, tmp.filePath("real/book.fb2"), options, &error, &finalPath), qPrintable(error));
        QFile file(finalPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray header = file.read(68);
        QCOMPARE(header.mid(60, 8), QByteArray("BOOKMOBI"));
    }
}

void TestLibraryUpdate::genres_categories()
{
    // Typing a category word finds all its codes (det_action is "Боевик", thriller has no "детектив").
    const QStringList codes = GenreCatalog::codesMatching(QStringLiteral("детектив"));
    QVERIFY(codes.contains(QStringLiteral("det_action")));
    QVERIFY(codes.contains(QStringLiteral("thriller")));
    QVERIFY(codes.contains(QStringLiteral("detective")));
    // English names say "mystery"; the English word people type still finds them.
    const QStringList english = GenreCatalog::codesMatching(QStringLiteral("dete"));
    QVERIFY(english.contains(QStringLiteral("det_classic")));
    QVERIFY(english.contains(QStringLiteral("thriller")));
    QVERIFY(GenreCatalog::searchText(QStringLiteral("det_police")).contains(QStringLiteral("полицейский")));
    QVERIFY(GenreCatalog::categorySearchText(GenreCatalog::categoryKey(QStringLiteral("detective")))
                .contains(QStringLiteral("detective")));
    QCOMPARE(GenreCatalog::categoryKey(QStringLiteral("det_crime")), GenreCatalog::categoryKey(QStringLiteral("thriller")));
    QCOMPARE(GenreCatalog::categoryKey(QStringLiteral("no_such_code")), QStringLiteral("Other"));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("test.sqlite"), &error));
    const auto book = [](const QString &file, const QStringList &genres) {
        BookRecord record;
        record.title = file;
        record.author = QStringLiteral("A");
        record.genres = genres;
        record.archivePath = QStringLiteral("/lib/") + file;
        return record;
    };
    QVERIFY(db.applyScanResult({book("1.fb2", {"detective", "det_crime"}), book("2.fb2", {"det_classic"}),
                                book("3.fb2", {"thriller"}), book("4.fb2", {"sf"})},
                               {}, true, {}, QStringLiteral("/lib"), &error));
    QVERIFY(db.migrate(&error));
    const QHash<QString, int> counts = db.genreGroupCounts([](const QString &code) { return GenreCatalog::categoryKey(code); });
    const QString detectives = GenreCatalog::categoryKey(QStringLiteral("detective"));
    QCOMPARE(counts.value(detectives), 3);  // book 1 has two detective codes: counted once
    QCOMPARE(counts.value(GenreCatalog::categoryKey(QStringLiteral("sf"))), 1);

    BookFilter filter;
    filter.genreCodes = {QStringLiteral("detective")};
    QCOMPARE(countIds(db, filter), 1);  // the old drop-down behaviour: only the plain code
    filter.genreCodes = {QStringLiteral("detective"), QStringLiteral("det_crime"), QStringLiteral("det_classic"),
                         QStringLiteral("thriller")};
    QCOMPARE(countIds(db, filter), 3);  // the category item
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


namespace {
BookRecord plainFile(const QString &root, const QString &relative, const QString &format, const QString &title,
                     const QString &author, qint64 size = 100)
{
    BookRecord book;
    book.title = title;
    book.author = author;
    book.authors = {author};
    book.archivePath = root + QLatin1Char('/') + relative;
    book.format = format;
    book.bookSize = size;
    return book;
}

QStringList titlesOf(BookDatabase &db, const BookFilter &filter)
{
    QString error;
    const QVector<int> ids = db.queryBookIds(filter, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    const QHash<int, BookRecord> records = db.loadBooksByIds(ids, &error);
    QStringList titles;
    for (int id : ids) {
        titles << records.value(id).title + QLatin1Char('/') + records.value(id).format;
    }
    return titles;
}

QList<BookRecord> v5Library(const QString &lib)
{
    return {
        // Same name in one folder: one book, EPUB preferred.
        plainFile(lib, "devops/Krief - Learning DevOps - 2022.epub", "epub", "Learning DevOps", "Krief"),
        plainFile(lib, "devops/Krief - Learning DevOps - 2022.pdf", "pdf", "Learning DevOps", "Krief", 900),
        plainFile(lib, "devops/Other.pdf", "pdf", "Other", "Someone"),
        // Different names, same title + author in one folder: one book, PDF before DjVu.
        plainFile(lib, "history/scan.djvu", "djvu", "Hist", "Author"),
        plainFile(lib, "history/hist_ocr.pdf", "pdf", "Hist", "Author"),
        // Same title + author in another folder: a duplicate, not a format.
        plainFile(lib, "misc/hist.pdf", "pdf", "Hist", "Author"),
        // Two editions in one format: duplicates, never formats of one book.
        plainFile(lib, "prose/War and Peace.fb2", "fb2", "War and Peace", "Tolstoy"),
        plainFile(lib, "prose/War and Peace (2nd ed).fb2", "fb2", "War and Peace", "Tolstoy"),
    };
}
} // namespace

void TestLibraryUpdate::v5_formatsOfOneBook()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString lib = tmp.filePath("lib");
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("v5.sqlite"), &error));
    QVERIFY2(db.applyScanResult(v5Library(lib), {}, true, {}, lib, &error), qPrintable(error));
    QVERIFY2(db.migrate(&error), qPrintable(error));

    QCOMPARE(titlesOf(db, {}), (QStringList{"Hist/pdf", "Hist/pdf", "Learning DevOps/epub", "Other/pdf",
                                             "War and Peace/fb2", "War and Peace/fb2"}));
    QString sqlError;
    const QVector<int> ids = db.queryBookIds({}, BookDatabase::TitleColumn, Qt::AscendingOrder, &sqlError);
    const QHash<int, BookRecord> records = db.loadBooksByIds(ids, &sqlError);
    BookRecord learning, hist;
    for (const BookRecord &record : records) {
        if (record.title == QStringLiteral("Learning DevOps")) {
            learning = record;
        } else if (record.archivePath.contains(QStringLiteral("history"))) {
            hist = record;
        }
    }
    QCOMPARE(learning.formats, QStringLiteral("epub,pdf"));
    QCOMPARE(hist.formats, QStringLiteral("pdf,djvu"));
    const QList<BookRecord> siblings = db.formatSiblings(learning.id);
    QCOMPARE(siblings.size(), 2);
    QCOMPARE(siblings.first().format, QStringLiteral("epub"));
    QCOMPARE(siblings.last().formatOf, learning.id);
    QCOMPARE(db.formatSiblings(siblings.last().id).size(), 2);  // from the other file too

    // The format filter sees every file of a book.
    BookFilter pdf;
    pdf.format = QStringLiteral("pdf");
    QCOMPARE(countIds(db, pdf), 4);
    BookFilter djvu;
    djvu.format = QStringLiteral("djvu");
    QCOMPARE(titlesOf(db, djvu), QStringList{"Hist/pdf"});

    // Formats are not duplicates; the copy in another folder is.
    BookFilter noDuplicates;
    noDuplicates.hideDuplicates = true;
    QCOMPARE(countIds(db, noDuplicates), 4);

    // Hand corrections: split one book, combine two others; they survive a full rebuild.
    QVERIFY2(db.setFormatLinks({learning.id}, false, &error), qPrintable(error));
    QCOMPARE(countIds(db, {}), 7);
    int other = 0, misc = 0;
    for (const BookRecord &record : db.loadBooksByIds(db.queryBookIds({}, 0, Qt::AscendingOrder, &sqlError), &sqlError)) {
        other = record.title == QStringLiteral("Other") ? record.id : other;
        misc = record.archivePath.contains(QStringLiteral("misc")) ? record.id : misc;
    }
    QVERIFY2(db.setFormatLinks({other, misc}, true, &error), qPrintable(error));
    QCOMPARE(countIds(db, {}), 6);
    QVERIFY2(db.applyScanResult(v5Library(lib), {}, true, {}, lib, &error), qPrintable(error));
    QVERIFY2(db.migrate(&error), qPrintable(error));
    QCOMPARE(countIds(db, {}), 6);
    QStringList titles = titlesOf(db, {}).mid(0, 4);
    titles.sort();
    // The combined pair shows one of its two PDFs (same size and format: either may lead).
    QVERIFY2(titles == (QStringList{"Hist/pdf", "Hist/pdf", "Learning DevOps/epub", "Learning DevOps/pdf"})
                 || titles == (QStringList{"Hist/pdf", "Learning DevOps/epub", "Learning DevOps/pdf", "Other/pdf"}),
             qPrintable(titles.join(QStringLiteral(", "))));
}

void TestLibraryUpdate::v5_folderFilter()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString lib = tmp.filePath("lib");
    QList<BookRecord> books = v5Library(lib);
    books << plainFile(lib, "devops/nginx/Nginx Cookbook.epub", "epub", "Nginx Cookbook", "DeJonghe")
          << plainFile(lib, "devops2/x.fb2", "fb2", "Not devops", "Nobody");  // "devops2" ≠ "devops/…"
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("v5.sqlite"), &error));
    QVERIFY2(db.applyScanResult(books, {}, true, {}, lib, &error), qPrintable(error));
    QVERIFY2(db.migrate(&error), qPrintable(error));

    BookFilter devops;
    devops.folder = QStringLiteral("devops");
    QCOMPARE(titlesOf(db, devops), (QStringList{"Learning DevOps/epub", "Nginx Cookbook/epub", "Other/pdf"}));
    devops.folder = QStringLiteral("devops/nginx");
    QCOMPARE(countIds(db, devops), 1);
    const QList<QPair<QString, int>> folders = db.folderCounts();
    QCOMPARE(folders, (QList<QPair<QString, int>>{{"devops", 3}, {"devops/nginx", 1}, {"devops2", 1},
                                                   {"history", 1}, {"misc", 1}, {"prose", 2}}));
}

void TestLibraryUpdate::v5_modelMergesCollections()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    BookDatabase first, second;
    QString error;
    QVERIFY(first.open(tmp.filePath("first.sqlite"), &error));
    QVERIFY(second.open(tmp.filePath("second.sqlite"), &error));
    const QString lib1 = tmp.filePath("lib1"), lib2 = tmp.filePath("lib2");
    QVERIFY(first.applyScanResult({plainFile(lib1, "a.fb2", "fb2", "Beta", "Zed"), plainFile(lib1, "b.fb2", "fb2", "Delta", "Ann")},
                                  {}, true, {}, lib1, &error));
    QVERIFY(second.applyScanResult({plainFile(lib2, "c.pdf", "pdf", "Alpha", "Mid"), plainFile(lib2, "d.pdf", "pdf", "Gamma", "Bob")},
                                   {}, true, {}, lib2, &error));
    QVERIFY(first.migrate(&error) && second.migrate(&error));

    BookTableModel model;
    model.setDatabase(&first);
    model.setSourceName(QStringLiteral("One"));
    model.setExtraSources({BookTableModel::Source{&second, second.databasePath(), QStringLiteral("Two")}});
    QCOMPARE(model.rowCount(), 4);
    const auto column = [&model](int column) {
        QStringList values;
        for (int row = 0; row < model.rowCount(); ++row) {
            values << model.data(model.index(row, column)).toString();
        }
        return values;
    };
    model.sort(BookDatabase::TitleColumn, Qt::AscendingOrder);
    QCOMPARE(column(BookDatabase::TitleColumn), (QStringList{"Alpha", "Beta", "Delta", "Gamma"}));
    QCOMPARE(column(BookDatabase::CollectionColumn), (QStringList{"Two", "One", "One", "Two"}));
    QCOMPARE(column(BookDatabase::FormatColumn), (QStringList{"pdf", "fb2", "fb2", "pdf"}));
    QCOMPARE(model.bookAt(0).collection, 1);
    QCOMPARE(BookTableModel::slotOf(model.bookIdAt(0)), 1);
    QCOMPARE(model.bookAt(0).id, BookTableModel::localId(model.bookIdAt(0)));
    model.sort(BookDatabase::AuthorColumn, Qt::DescendingOrder);
    QCOMPARE(column(BookDatabase::AuthorColumn), (QStringList{"Zed", "Mid", "Bob", "Ann"}));
    model.sort(BookDatabase::CollectionColumn, Qt::AscendingOrder);
    QCOMPARE(column(BookDatabase::CollectionColumn), (QStringList{"One", "One", "Two", "Two"}));

    // A filter per collection (the GUI maps groups by name this way).
    model.setFilterAdjuster([](int slot, const BookFilter &filter) {
        BookFilter adjusted = filter;
        if (slot == 1) {
            adjusted.title = QStringLiteral("nothing matches");
        }
        return adjusted;
    });
    model.refresh();
    QCOMPARE(model.rowCount(), 2);
    model.setExtraSources({});
    QCOMPARE(model.rowCount(), 2);
    QCOMPARE(column(BookDatabase::CollectionColumn), (QStringList{"One", "One"}));
}

void TestLibraryUpdate::matching_keys()
{
    using namespace BookMatching;
    QCOMPARE(normalizedTitle(QStringLiteral("Брюс Ли. Я никогда не сдамся [litres]")), QStringLiteral("брюс ли я никогда не сдамся"));
    QCOMPARE(normalizedTitle(QStringLiteral("Ёжик в тумане (сборник) 1999")), QStringLiteral("ежик в тумане"));
    QCOMPARE(authorKeys(QStringLiteral("Иван Иванов")), authorKeys(QStringLiteral("Иванов Иван Иванович")));
    QCOMPARE(authorKeys(QStringLiteral("Merridale, Catherine")), authorKeys(QStringLiteral("Catherine Merridale")));
    QCOMPARE(authorKeys(QStringLiteral("Кевин Андерсон, Брайан Херберт")).size(), 2);
    QVERIFY(!titleStems(QStringLiteral("Квантовая механика")).isEmpty());
}

void TestLibraryUpdate::insights_alsoInAndGenreSuggestions()
{
    QTemporaryDir tmp;
    const QString lib1 = ArchiveScanner::canonicalDirectory(QDir(tmp.path()).filePath(QStringLiteral("one")));
    const QString lib2 = ArchiveScanner::canonicalDirectory(QDir(tmp.path()).filePath(QStringLiteral("two")));
    QVERIFY(writeFile(lib1 + "/a/dune.fb2", fb2("Дюна", "Херберт", "sf")));
    QVERIFY(writeFile(lib1 + "/a/messiah.fb2", fb2("Мессия Дюны", "Херберт", "sf")));
    QVERIFY(writeFile(lib1 + "/p/qm.fb2", fb2("Квантовая механика", "Ландау", "sci_phys")));
    QVERIFY(writeFile(lib2 + "/x/dune.fb2", fb2("Дюна [litres]", "Херберт", "sf")));
    QVERIFY(writeFile(lib2 + "/x/field.fb2", fb2("Теория поля", "Ландау", "")));
    QVERIFY(writeFile(lib2 + "/x/other.fb2", fb2("Совсем другая книга", "Никто", "prose")));
    const QString lib1c = ArchiveScanner::canonicalDirectory(lib1);
    const QString lib2c = ArchiveScanner::canonicalDirectory(lib2);
    BookDatabase db1, db2;
    QString error;
    QVERIFY(db1.open(tmp.filePath("one.sqlite"), &error));
    QVERIFY(db2.open(tmp.filePath("two.sqlite"), &error));
    QCOMPARE(scanAndApply(db1, lib1c, ArchiveScanner::listScannableFiles(lib1c), true), 3);
    QCOMPARE(scanAndApply(db2, lib2c, ArchiveScanner::listScannableFiles(lib2c), true), 3);

    const auto insights = CollectionInsights::build({{QStringLiteral("c1"), QStringLiteral("One"), tmp.filePath("one.sqlite")},
                                                     {QStringLiteral("c2"), QStringLiteral("Two"), tmp.filePath("two.sqlite")}});
    QVERIFY(insights);
    QCOMPARE(insights->idsAlsoElsewhere(QStringLiteral("c1")).size(), 1);
    QCOMPARE(insights->idsAlsoElsewhere(QStringLiteral("c2")).size(), 1);

    const QVector<int> ids = db2.queryBookIds({}, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    const QHash<int, BookRecord> books = db2.loadBooksByIds(ids, &error);
    bool checkedDune = false, checkedField = false;
    for (const BookRecord &book : books) {
        if (book.title.startsWith(QStringLiteral("Дюна"))) {
            const auto also = insights->alsoIn(QStringLiteral("c2"), book);
            QCOMPARE(also.size(), 1);
            QCOMPARE(also.first().first, QStringLiteral("c1"));
            QVERIFY(insights->isAlsoElsewhere(QStringLiteral("c2"), book.id));
            checkedDune = true;
        } else if (book.title == QStringLiteral("Теория поля")) {
            QVERIFY(book.genre.isEmpty());
            const auto suggestions = insights->suggestGenres(QStringLiteral("c2"), book);
            QVERIFY(!suggestions.isEmpty());
            QCOMPARE(suggestions.first().code, QStringLiteral("sci_phys"));  // same author in the other collection
            QVERIFY(suggestions.first().reasons.contains(QStringLiteral("author")));
            checkedField = true;
        } else {
            QVERIFY(!insights->isAlsoElsewhere(QStringLiteral("c2"), book.id));
        }
    }
    QVERIFY(checkedDune && checkedField);

    // The filter's id restriction (also-in / full-text) is applied by queryBookIds.
    BookFilter filter;
    filter.onlyIds = std::make_shared<const QSet<int>>(insights->idsAlsoElsewhere(QStringLiteral("c2")));
    QCOMPARE(db2.queryBookIds(filter, BookDatabase::TitleColumn, Qt::AscendingOrder, &error).size(), 1);
    filter.onlyIds.reset();
    filter.excludeIds = std::make_shared<const QSet<int>>(insights->idsAlsoElsewhere(QStringLiteral("c2")));
    QCOMPARE(db2.queryBookIds(filter, BookDatabase::TitleColumn, Qt::AscendingOrder, &error).size(), 2);
}

void TestLibraryUpdate::history_openedFilter()
{
    QTemporaryDir tmp;
    const QString library = ArchiveScanner::canonicalDirectory(QDir(tmp.path()).filePath(QStringLiteral("lib")));
    QVERIFY(writeFile(library + "/one.fb2", fb2("One", "Alpha")));
    QVERIFY(writeFile(library + "/two.fb2", fb2("Two", "Beta")));
    const QString lib = ArchiveScanner::canonicalDirectory(library);
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("h.sqlite"), &error));
    QCOMPARE(scanAndApply(db, lib, ArchiveScanner::listScannableFiles(lib), true), 2);
    BookFilter filter;
    filter.readState = 3;
    QVERIFY(db.queryBookIds(filter, BookDatabase::OpenedColumn, Qt::DescendingOrder, &error).isEmpty());
    const QVector<int> all = db.queryBookIds({}, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    const BookRecord one = db.loadBooksByIds(all, &error).value(all.first());
    QVERIFY(db.markOpened({one.bookKey}, &error));
    QVERIFY(db.markOpened({one.bookKey}, &error));
    const QVector<int> opened = db.queryBookIds(filter, BookDatabase::OpenedColumn, Qt::DescendingOrder, &error);
    QCOMPARE(opened, QVector<int>{one.id});
    QCOMPARE(db.userData(one.bookKey).openCount, 2);
    QVERIFY(!db.loadBooksByIds(opened, &error).value(one.id).openedAt.isEmpty());
    // History survives export/import of user data.
    const QJsonObject exported = db.exportUserData();
    QVERIFY(db.clearOpened({one.bookKey}, &error));
    QVERIFY(db.queryBookIds(filter, BookDatabase::OpenedColumn, Qt::DescendingOrder, &error).isEmpty());
    QVERIFY2(db.importUserData(exported, &error), qPrintable(error));
    QCOMPARE(db.userData(one.bookKey).openCount, 2);
}

void TestLibraryUpdate::devices_identifyAndSendToKindle()
{
    QTemporaryDir tmp;
    const QString kindle = tmp.filePath("KINDLE");
    QVERIFY(QDir().mkpath(kindle + "/documents") && QDir().mkpath(kindle + "/system"));
    const QString pocket = tmp.filePath("PB");
    QVERIFY(QDir().mkpath(pocket + "/system/config") && QDir().mkpath(pocket + "/Books"));
    const QString kobo = tmp.filePath("KOBOeReader");
    QVERIFY(QDir().mkpath(kobo + "/.kobo"));
    const QString phone = tmp.filePath("phone");
    QVERIFY(QDir().mkpath(phone + "/Android") && QDir().mkpath(phone + "/Download"));

    ReaderDevice device = ReaderDevices::identify(kindle);
    QCOMPARE(device.kind, QStringLiteral("kindle"));
    QCOMPARE(device.booksPath, QDir(kindle).filePath("documents"));
    QCOMPARE(device.convertTo, QStringLiteral("azw3"));
    QCOMPARE(ReaderDevices::identify(pocket).kind, QStringLiteral("pocketbook"));
    QCOMPARE(ReaderDevices::identify(pocket).formats.first(), QStringLiteral("fb2"));
    QCOMPARE(ReaderDevices::identify(pocket).booksPath, QDir(pocket).filePath("Books"));
    QCOMPARE(ReaderDevices::identify(kobo).kind, QStringLiteral("kobo"));
    QCOMPARE(ReaderDevices::identify(phone).kind, QStringLiteral("android"));
    QCOMPARE(ReaderDevices::identify(tmp.filePath("PB/Books")).kind, QStringLiteral("generic"));

    BookRecord book;
    book.title = QStringLiteral("Дюна: «Мессия»?");
    book.authors = {QStringLiteral("Фрэнк Херберт")};
    QCOMPARE(ReaderDevices::deviceFileName(book, "azw3"), QStringLiteral("Фрэнк Херберт - Дюна_ «Мессия»_.azw3"));
    QCOMPARE(ReaderDevices::deviceFileName(book, "epub", true), QStringLiteral("Фрэнк Херберт/Дюна_ «Мессия»_.epub"));

    // FB2 → AZW3 with the built-in converter, then the home-screen thumbnail from its ASIN.
    const QString library = ArchiveScanner::canonicalDirectory(tmp.filePath("lib"));
    QVERIFY(writeFile(library + "/dune.fb2", fb2("Дюна", "Херберт", "sf")));
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("d.sqlite"), &error));
    QCOMPARE(scanAndApply(db, ArchiveScanner::canonicalDirectory(library),
                          ArchiveScanner::listScannableFiles(ArchiveScanner::canonicalDirectory(library)), true), 1);
    const QVector<int> ids = db.queryBookIds({}, BookDatabase::TitleColumn, Qt::AscendingOrder, &error);
    const BookRecord record = db.loadBooksByIds(ids, &error).value(ids.first());
    BookFiles::ExportOptions options;
    options.format = QStringLiteral("azw3");
    QString finalPath;
    const QString destination = QDir(device.booksPath).filePath(ReaderDevices::deviceFileName(record, "azw3"));
    QVERIFY2(BookFiles::exportBook(record, destination, options, &error, &finalPath), qPrintable(error));
    QVERIFY(QFileInfo::exists(finalPath));
    QImage cover(300, 450, QImage::Format_RGB32);
    cover.fill(Qt::darkBlue);
    QByteArray jpeg;
    QBuffer buffer(&jpeg);
    buffer.open(QIODevice::WriteOnly);
    cover.save(&buffer, "JPEG");
    QVERIFY(ReaderDevices::writeKindleThumbnail(device, finalPath, jpeg, &error));
    const QStringList thumbnails = QDir(kindle + "/system/thumbnails").entryList(QDir::Files);
    QCOMPARE(thumbnails.size(), 1);
    QVERIFY(thumbnails.first().startsWith("thumbnail_") && thumbnails.first().endsWith("_EBOK_portrait.jpg"));
    QCOMPARE(QImage(kindle + "/system/thumbnails/" + thumbnails.first()).height(), 500);

    // Books on the device skip the Kindle's side files.
    QVERIFY(QDir().mkpath(QFileInfo(finalPath).path() + "/" + QFileInfo(finalPath).completeBaseName() + ".sdr"));
    QVERIFY(writeFile(QFileInfo(finalPath).path() + "/" + QFileInfo(finalPath).completeBaseName() + ".sdr/x.azw3f", "x"));
    QCOMPARE(ReaderDevices::filesOnDevice(device).size(), 1);
    QCOMPARE(ReaderDevices::sideFiles(finalPath).size(), 1);
}


void TestLibraryUpdate::filter_languageSpellings()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    BookDatabase db;
    QString error;
    QVERIFY(db.open(tmp.filePath("test.sqlite"), &error));
    QList<BookRecord> books;
    const QStringList languages{QStringLiteral("es"), QStringLiteral("sp"), QStringLiteral("SPA"), QStringLiteral("ru"),
                                QStringLiteral("ру"), QStringLiteral("ua"), QStringLiteral("uk"), QStringLiteral("български")};
    for (int i = 0; i < languages.size(); ++i) {
        BookRecord book;
        book.title = QStringLiteral("Book %1").arg(i);
        book.language = languages.at(i);
        book.archivePath = QStringLiteral("/lib/%1.fb2").arg(i);
        books << book;
    }
    QVERIFY(db.applyScanResult(books, {}, true, {}, QStringLiteral("/lib"), &error));
    QVERIFY(db.migrate(&error));
    const auto count = [&](const QString &language) {
        BookFilter filter;
        filter.language = language;
        return db.queryBookIds(filter, 1, Qt::AscendingOrder, &error).size();
    };
    QCOMPARE(count(QStringLiteral("es")), 3);
    QCOMPARE(count(QStringLiteral("sp")), 3);
    QCOMPARE(count(QStringLiteral("ru")), 2);
    QCOMPARE(count(QStringLiteral("uk")), 2);
    QCOMPARE(count(QStringLiteral("bg")), 1);
    QCOMPARE(count(QStringLiteral("p")), 2);  // plain text: part of the language as before (sp, spa)
}

QTEST_GUILESS_MAIN(TestLibraryUpdate)
#include "tst_library_update.moc"
