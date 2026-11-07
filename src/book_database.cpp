#include "book_database.h"

#include <QDir>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QUuid>

namespace {

// Bump when the schema needs a data migration (see BookDatabase::migrate).
const int kSchemaVersion = 2;
const QString kSchemaVersionKey = QStringLiteral("schemaVersion");
const int kIdChunkSize = 500;

void setError(QString *errorMessage, const QString &value)
{
    if (errorMessage) {
        *errorMessage = value;
    }
}

QString likePattern(const QString &needle)
{
    QString escaped = BookDatabase::searchKey(needle);
    escaped.replace(QStringLiteral("\\"), QStringLiteral("\\\\"));
    escaped.replace(QStringLiteral("%"), QStringLiteral("\\%"));
    escaped.replace(QStringLiteral("_"), QStringLiteral("\\_"));
    return QStringLiteral("%") + escaped + QStringLiteral("%");
}

QString bookKey(const QString &archivePath, const QString &entryPath)
{
    return archivePath + QChar(0x1e) + entryPath;
}

QString resolveLibraryPath(const QString &libraryPath, const QString &relativePath)
{
    if (QFileInfo(relativePath).isAbsolute() || libraryPath.isEmpty()) {
        return relativePath;
    }
    return QDir::cleanPath(QDir(libraryPath).filePath(relativePath));
}

QStringList orderByTerms(int sortColumn)
{
    switch (sortColumn) {
    case BookDatabase::TitleColumn:
        return {QStringLiteral("title_lc"), QStringLiteral("author_lc")};
    case BookDatabase::GenreColumn:
        return {QStringLiteral("genre_lc"), QStringLiteral("author_lc"), QStringLiteral("title_lc")};
    case BookDatabase::YearPublicationColumn:
        return {QStringLiteral("year_of_publication"), QStringLiteral("author_lc"), QStringLiteral("title_lc")};
    case BookDatabase::YearAddedColumn:
        return {QStringLiteral("year_added_to_library"), QStringLiteral("author_lc"), QStringLiteral("title_lc")};
    case BookDatabase::LanguageColumn:
        return {QStringLiteral("language_lc"), QStringLiteral("author_lc"), QStringLiteral("title_lc")};
    case BookDatabase::LocationColumn:
        return {QStringLiteral("archive_path"), QStringLiteral("entry_path")};
    case BookDatabase::AuthorColumn:
    default:
        return {QStringLiteral("author_lc"), QStringLiteral("title_lc")};
    }
}

BookRecord readBookRow(const QSqlQuery &query)
{
    BookRecord record;
    record.id = query.value(0).toInt();
    record.title = query.value(1).toString();
    record.author = query.value(2).toString();
    record.genre = query.value(3).toString();
    record.series = query.value(4).toString();
    record.yearOfPublication = query.value(5).toInt();
    record.yearAddedToLibrary = query.value(6).toInt();
    record.language = query.value(7).toString();
    record.archivePath = query.value(8).toString();
    record.entryPath = query.value(9).toString();
    return record;
}

const char *kBookColumns =
    "id, title, author, genre, series, year_of_publication, year_added_to_library, "
    "language, archive_path, entry_path";

} // namespace

BookDatabase::BookDatabase()
    : m_connectionName(QUuid::createUuid().toString(QUuid::WithoutBraces))
{
}

BookDatabase::~BookDatabase()
{
    close();
}

void BookDatabase::close()
{
    if (m_database.isValid() && m_database.isOpen()) {
        m_database.close();
    }
    m_database = QSqlDatabase();
    if (QSqlDatabase::contains(m_connectionName)) {
        QSqlDatabase::removeDatabase(m_connectionName);
    }
    m_databasePath.clear();
}

bool BookDatabase::isOpen() const
{
    return m_database.isValid() && m_database.isOpen();
}

QString BookDatabase::searchKey(const QString &value)
{
    // Unicode-aware lower case (SQLite's LIKE/NOCASE only fold ASCII) and ё→е so
    // "елка" finds "Ёлка".
    QString key = value.toLower();
    key.replace(QChar(0x0451), QChar(0x0435));
    return key;
}

bool BookDatabase::open(const QString &databasePath, QString *errorMessage)
{
    close();

    m_database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);
    m_database.setDatabaseName(databasePath);

    if (!m_database.open()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }

    m_databasePath = databasePath;
    return ensureSchema(errorMessage);
}

bool BookDatabase::ensureSchema(QString *errorMessage)
{
    if (!m_database.isOpen()) {
        setError(errorMessage, QStringLiteral("Database is not open"));
        return false;
    }

    QSqlQuery query(m_database);

    // WAL lets readers (e.g. a future web UI) work while the desktop app writes.
    query.exec(QStringLiteral("PRAGMA journal_mode=WAL"));
    query.exec(QStringLiteral("PRAGMA synchronous=NORMAL"));

    auto exec = [&query, errorMessage](const QString &sql) {
        if (!query.exec(sql)) {
            setError(errorMessage, QStringLiteral("%1: %2").arg(sql, query.lastError().text()));
            return false;
        }
        return true;
    };

    auto hasColumn = [this](const QString &tableName, const QString &columnName) {
        QSqlQuery columnsQuery(m_database);
        if (!columnsQuery.exec(QStringLiteral("PRAGMA table_info(%1)").arg(tableName))) {
            return false;
        }
        while (columnsQuery.next()) {
            if (columnsQuery.value(1).toString() == columnName) {
                return true;
            }
        }
        return false;
    };

    auto addColumn = [&](const QString &tableName, const QString &columnName, const QString &columnSql) {
        if (hasColumn(tableName, columnName)) {
            return true;
        }
        return exec(QStringLiteral("ALTER TABLE %1 ADD COLUMN %2 %3").arg(tableName, columnName, columnSql));
    };

    if (!exec(QStringLiteral("CREATE TABLE IF NOT EXISTS books ("
                             "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                             "title TEXT NOT NULL, "
                             "author TEXT, "
                             "genre TEXT, "
                             "series TEXT, "
                             "year_of_publication INTEGER, "
                             "year_added_to_library INTEGER, "
                             "language TEXT, "
                             "archive_path TEXT NOT NULL, "
                             "entry_path TEXT, "
                             "title_lc TEXT, "
                             "author_lc TEXT, "
                             "genre_lc TEXT, "
                             "language_lc TEXT, "
                             "series_lc TEXT, "
                             "UNIQUE(archive_path, entry_path)"
                             ")"))) {
        return false;
    }

    const QList<QPair<QString, QString>> bookColumns{
        {QStringLiteral("series"), QStringLiteral("TEXT")},
        {QStringLiteral("year_of_publication"), QStringLiteral("INTEGER")},
        {QStringLiteral("year_added_to_library"), QStringLiteral("INTEGER")},
        {QStringLiteral("language"), QStringLiteral("TEXT")},
        {QStringLiteral("entry_path"), QStringLiteral("TEXT")},
        {QStringLiteral("title_lc"), QStringLiteral("TEXT")},
        {QStringLiteral("author_lc"), QStringLiteral("TEXT")},
        {QStringLiteral("genre_lc"), QStringLiteral("TEXT")},
        {QStringLiteral("language_lc"), QStringLiteral("TEXT")},
        {QStringLiteral("series_lc"), QStringLiteral("TEXT")},
    };
    for (const auto &column : bookColumns) {
        if (!addColumn(QStringLiteral("books"), column.first, column.second)) {
            return false;
        }
    }

    if (!exec(QStringLiteral("CREATE TABLE IF NOT EXISTS scanned_archives ("
                             "path_to_archive TEXT PRIMARY KEY, "
                             "fully_scanned INTEGER NOT NULL DEFAULT 0, "
                             "books_count INTEGER NOT NULL DEFAULT 0, "
                             "file_size INTEGER NOT NULL DEFAULT -1, "
                             "modified_time INTEGER NOT NULL DEFAULT -1)"))) {
        return false;
    }
    if (!addColumn(QStringLiteral("scanned_archives"), QStringLiteral("file_size"), QStringLiteral("INTEGER NOT NULL DEFAULT -1"))
        || !addColumn(QStringLiteral("scanned_archives"), QStringLiteral("modified_time"), QStringLiteral("INTEGER NOT NULL DEFAULT -1"))) {
        return false;
    }

    if (!exec(QStringLiteral("CREATE TABLE IF NOT EXISTS settings (key TEXT PRIMARY KEY, value TEXT)"))) {
        return false;
    }

    if (needsMigration()) {
        // Indexes are built by migrate() once the search columns are filled; building
        // them first would make every UPDATE in the migration maintain them.
        return true;
    }

    if (databaseSetting(kSchemaVersionKey).toInt() < kSchemaVersion
        && !setDatabaseSetting(kSchemaVersionKey, QString::number(kSchemaVersion), errorMessage)) {
        return false;
    }
    return ensureBrowseIndexes(errorMessage);
}

bool BookDatabase::ensureBrowseIndexes(QString *errorMessage)
{
    const QStringList statements{
        // Replaced by the per-column indexes below (NOCASE only folds ASCII).
        QStringLiteral("DROP INDEX IF EXISTS idx_books_author_title_genre_years"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_author ON books(author_lc, title_lc)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_title ON books(title_lc, author_lc)"),
        // Sort indexes include the tie-breaker columns so ORDER BY needs no temp b-tree.
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_genre ON books(genre_lc, author_lc, title_lc)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_language ON books(language_lc, author_lc, title_lc)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_series ON books(series_lc)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_year_publication ON books(year_of_publication, author_lc, title_lc)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_year_added ON books(year_added_to_library, author_lc, title_lc)"),
    };

    QSqlQuery query(m_database);
    for (const QString &sql : statements) {
        if (!query.exec(sql)) {
            setError(errorMessage, QStringLiteral("%1: %2").arg(sql, query.lastError().text()));
            return false;
        }
    }
    return true;
}

bool BookDatabase::needsMigration() const
{
    if (!isOpen()) {
        return false;
    }
    if (databaseSetting(kSchemaVersionKey).toInt() >= kSchemaVersion) {
        return false;
    }
    QSqlQuery query(m_database);
    return query.exec(QStringLiteral("SELECT 1 FROM books WHERE title_lc IS NULL LIMIT 1")) && query.next();
}

bool BookDatabase::migrate(QString *errorMessage, const std::function<void(int, int)> &progressCallback)
{
    if (!isOpen()) {
        setError(errorMessage, QStringLiteral("Database is not open"));
        return false;
    }

    if (needsMigration()) {
        int total = 0;
        {
            QSqlQuery countQuery(m_database);
            if (countQuery.exec(QStringLiteral("SELECT COUNT(*) FROM books WHERE title_lc IS NULL")) && countQuery.next()) {
                total = countQuery.value(0).toInt();
            }
        }

        int processed = 0;
        int lastId = 0;
        const int batchSize = 5000;
        if (progressCallback) {
            progressCallback(0, total);
        }

        while (true) {
            QSqlQuery select(m_database);
            select.prepare(QStringLiteral("SELECT id, title, author, genre, language, series FROM books "
                                          "WHERE id > ? AND title_lc IS NULL ORDER BY id LIMIT ?"));
            select.addBindValue(lastId);
            select.addBindValue(batchSize);
            if (!select.exec()) {
                setError(errorMessage, select.lastError().text());
                return false;
            }

            struct Row {
                int id;
                QString title, author, genre, language, series;
            };
            QVector<Row> rows;
            rows.reserve(batchSize);
            while (select.next()) {
                rows.push_back({select.value(0).toInt(), select.value(1).toString(), select.value(2).toString(),
                                select.value(3).toString(), select.value(4).toString(), select.value(5).toString()});
            }
            select.finish();
            if (rows.isEmpty()) {
                break;
            }

            if (!m_database.transaction()) {
                setError(errorMessage, m_database.lastError().text());
                return false;
            }
            QSqlQuery update(m_database);
            update.prepare(QStringLiteral("UPDATE books SET title_lc = ?, author_lc = ?, genre_lc = ?, "
                                          "language_lc = ?, series_lc = ? WHERE id = ?"));
            for (const Row &row : rows) {
                update.addBindValue(searchKey(row.title));
                update.addBindValue(searchKey(row.author));
                update.addBindValue(searchKey(row.genre));
                update.addBindValue(searchKey(row.language));
                update.addBindValue(searchKey(row.series));
                update.addBindValue(row.id);
                if (!update.exec()) {
                    setError(errorMessage, update.lastError().text());
                    m_database.rollback();
                    return false;
                }
            }
            if (!m_database.commit()) {
                setError(errorMessage, m_database.lastError().text());
                return false;
            }

            lastId = rows.constLast().id;
            processed += rows.size();
            if (progressCallback) {
                progressCallback(processed, total);
            }
        }
    }

    if (!setDatabaseSetting(kSchemaVersionKey, QString::number(kSchemaVersion), errorMessage)) {
        return false;
    }
    if (!ensureBrowseIndexes(errorMessage)) {
        return false;
    }
    QSqlQuery(m_database).exec(QStringLiteral("ANALYZE"));
    return true;
}

bool BookDatabase::applyScanResult(const QList<BookRecord> &books,
                                   const QList<ScannedArchiveRecord> &scannedFiles,
                                   bool fullRebuild,
                                   const QStringList &removedRelativePaths,
                                   const QString &libraryPath,
                                   QString *errorMessage)
{
    if (!isOpen()) {
        setError(errorMessage, QStringLiteral("Database is not open"));
        return false;
    }

    if (!m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }

    auto fail = [this, errorMessage](const QString &context, const QSqlQuery &query) {
        setError(errorMessage, QStringLiteral("%1: %2").arg(context, query.lastError().text()));
        m_database.rollback();
        return false;
    };

    // Year a book was first added survives a rescan of its (changed) archive.
    QHash<QString, int> previousYearAdded;

    if (fullRebuild) {
        QSqlQuery clear(m_database);
        if (!clear.exec(QStringLiteral("DELETE FROM books"))) {
            return fail(QStringLiteral("clear books"), clear);
        }
        if (!clear.exec(QStringLiteral("DELETE FROM scanned_archives"))) {
            return fail(QStringLiteral("clear scanned_archives"), clear);
        }
        // Bulk insert is much faster without secondary indexes; migrate() rebuilds them.
        for (const char *index : {"idx_books_author", "idx_books_title", "idx_books_genre", "idx_books_language",
                                  "idx_books_series", "idx_books_year_publication", "idx_books_year_added"}) {
            if (!clear.exec(QStringLiteral("DROP INDEX IF EXISTS %1").arg(QLatin1String(index)))) {
                return fail(QStringLiteral("drop index"), clear);
            }
        }
    } else {
        QSqlQuery selectYears(m_database);
        selectYears.prepare(QStringLiteral("SELECT entry_path, year_added_to_library FROM books WHERE archive_path = ?"));
        QSqlQuery deleteBooks(m_database);
        deleteBooks.prepare(QStringLiteral("DELETE FROM books WHERE archive_path = ?"));

        for (const ScannedArchiveRecord &file : scannedFiles) {
            QStringList paths{file.absolutePath, resolveLibraryPath(libraryPath, file.pathToArchive)};
            paths.removeAll(QString());
            paths.removeDuplicates();
            for (const QString &path : paths) {
                selectYears.addBindValue(path);
                if (!selectYears.exec()) {
                    return fail(QStringLiteral("read previous books"), selectYears);
                }
                while (selectYears.next()) {
                    const int year = selectYears.value(1).toInt();
                    if (year > 0) {
                        previousYearAdded.insert(bookKey(file.absolutePath, selectYears.value(0).toString()), year);
                    }
                }
                selectYears.finish();

                deleteBooks.addBindValue(path);
                if (!deleteBooks.exec()) {
                    return fail(QStringLiteral("delete rescanned books"), deleteBooks);
                }
            }
        }

        QSqlQuery deleteArchive(m_database);
        deleteArchive.prepare(QStringLiteral("DELETE FROM scanned_archives WHERE path_to_archive = ?"));
        for (const QString &relativePath : removedRelativePaths) {
            deleteBooks.addBindValue(resolveLibraryPath(libraryPath, relativePath));
            if (!deleteBooks.exec()) {
                return fail(QStringLiteral("delete removed books"), deleteBooks);
            }
            deleteArchive.addBindValue(relativePath);
            if (!deleteArchive.exec()) {
                return fail(QStringLiteral("delete removed archive"), deleteArchive);
            }
        }
    }

    QSqlQuery upsertFile(m_database);
    upsertFile.prepare(QStringLiteral(
        "INSERT OR REPLACE INTO scanned_archives (path_to_archive, fully_scanned, books_count, file_size, modified_time) "
        "VALUES (?, ?, ?, ?, ?)"));
    for (const ScannedArchiveRecord &file : scannedFiles) {
        upsertFile.addBindValue(file.pathToArchive);
        upsertFile.addBindValue(file.fullyScanned ? 1 : 0);
        upsertFile.addBindValue(file.booksCount);
        upsertFile.addBindValue(file.fileSize);
        upsertFile.addBindValue(file.modifiedTime);
        if (!upsertFile.exec()) {
            return fail(QStringLiteral("update scanned_archives"), upsertFile);
        }
    }

    QSqlQuery insert(m_database);
    insert.prepare(QStringLiteral(
        "INSERT OR REPLACE INTO books (title, author, genre, series, year_of_publication, year_added_to_library, "
        "language, archive_path, entry_path, title_lc, author_lc, genre_lc, language_lc, series_lc) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"));
    for (const BookRecord &book : books) {
        const int yearAdded = previousYearAdded.value(bookKey(book.archivePath, book.entryPath), book.yearAddedToLibrary);
        insert.addBindValue(book.title);
        insert.addBindValue(book.author);
        insert.addBindValue(book.genre);
        insert.addBindValue(book.series);
        insert.addBindValue(book.yearOfPublication);
        insert.addBindValue(yearAdded);
        insert.addBindValue(book.language);
        insert.addBindValue(book.archivePath);
        insert.addBindValue(book.entryPath);
        insert.addBindValue(searchKey(book.title));
        insert.addBindValue(searchKey(book.author));
        insert.addBindValue(searchKey(book.genre));
        insert.addBindValue(searchKey(book.language));
        insert.addBindValue(searchKey(book.series));
        if (!insert.exec()) {
            return fail(QStringLiteral("insert book"), insert);
        }
    }

    if (!m_database.commit()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }

    if (fullRebuild) {
        QSqlQuery(m_database).exec(QStringLiteral("ANALYZE"));
    }
    return true;
}

bool BookDatabase::backfillFileMetadata(const QList<ScannedArchiveRecord> &files, QString *errorMessage)
{
    if (files.isEmpty()) {
        return true;
    }
    if (!isOpen() || !m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }

    QSqlQuery upsert(m_database);
    upsert.prepare(QStringLiteral(
        "INSERT INTO scanned_archives (path_to_archive, fully_scanned, books_count, file_size, modified_time) "
        "VALUES (?, ?, ?, ?, ?) "
        "ON CONFLICT(path_to_archive) DO UPDATE SET file_size = excluded.file_size, "
        "modified_time = excluded.modified_time"));
    for (const ScannedArchiveRecord &file : files) {
        upsert.addBindValue(file.pathToArchive);
        upsert.addBindValue(file.fullyScanned ? 1 : 0);
        upsert.addBindValue(file.booksCount);
        upsert.addBindValue(file.fileSize);
        upsert.addBindValue(file.modifiedTime);
        if (!upsert.exec()) {
            setError(errorMessage, upsert.lastError().text());
            m_database.rollback();
            return false;
        }
    }
    return m_database.commit();
}

QHash<QString, KnownFileState> BookDatabase::knownFiles(const QString &libraryPath) const
{
    QHash<QString, KnownFileState> known;
    if (!isOpen()) {
        return known;
    }

    QSqlQuery query(m_database);
    if (query.exec(QStringLiteral("SELECT path_to_archive, fully_scanned, file_size, modified_time FROM scanned_archives"))) {
        while (query.next()) {
            KnownFileState state;
            state.fullyScanned = query.value(1).toInt() != 0;
            state.fileSize = query.value(2).isNull() ? -1 : query.value(2).toLongLong();
            state.modifiedTime = query.value(3).isNull() ? -1 : query.value(3).toLongLong();
            known.insert(query.value(0).toString(), state);
        }
    }

    // Older databases did not record plain .fb2 files in scanned_archives.
    const QDir libraryDir(libraryPath);
    if (query.exec(QStringLiteral("SELECT DISTINCT archive_path FROM books WHERE entry_path IS NULL OR entry_path = ''"))) {
        while (query.next()) {
            const QString relativePath = libraryDir.relativeFilePath(query.value(0).toString());
            if (!known.contains(relativePath)) {
                KnownFileState state;
                state.fullyScanned = true;
                known.insert(relativePath, state);
            }
        }
    }

    return known;
}

QVector<int> BookDatabase::queryBookIds(const BookFilter &filter,
                                        int sortColumn,
                                        Qt::SortOrder order,
                                        QString *errorMessage) const
{
    QVector<int> ids;
    if (!isOpen()) {
        setError(errorMessage, QStringLiteral("Database is not open"));
        return ids;
    }

    QStringList conditions;
    QVariantList values;
    const auto addContains = [&](const char *column, const QString &needle) {
        if (needle.trimmed().isEmpty()) {
            return;
        }
        conditions << QStringLiteral("%1 LIKE ? ESCAPE '\\'").arg(QLatin1String(column));
        values << likePattern(needle.trimmed());
    };
    const auto addBound = [&](const char *column, const char *op, int value) {
        if (value <= 0) {
            return;
        }
        conditions << QStringLiteral("%1 %2 ?").arg(QLatin1String(column), QLatin1String(op));
        values << value;
    };

    addContains("title_lc", filter.title);
    addContains("author_lc", filter.author);
    addContains("genre_lc", filter.genre);
    addContains("language_lc", filter.language);
    addContains("series_lc", filter.series);
    addBound("year_of_publication", ">=", filter.publicationYearFrom);
    addBound("year_of_publication", "<=", filter.publicationYearTo);
    addBound("year_added_to_library", ">=", filter.addedYearFrom);
    addBound("year_added_to_library", "<=", filter.addedYearTo);

    const QString direction = order == Qt::DescendingOrder ? QStringLiteral(" DESC") : QStringLiteral(" ASC");
    QStringList orderBy;
    for (const QString &term : orderByTerms(sortColumn)) {
        orderBy << term + direction;
    }
    orderBy << QStringLiteral("id") + direction;

    QString sql = QStringLiteral("SELECT id FROM books");
    if (!conditions.isEmpty()) {
        sql += QStringLiteral(" WHERE ") + conditions.join(QStringLiteral(" AND "));
    }
    sql += QStringLiteral(" ORDER BY ") + orderBy.join(QStringLiteral(", "));

    QSqlQuery query(m_database);
    query.setForwardOnly(true);
    query.prepare(sql);
    for (const QVariant &value : values) {
        query.addBindValue(value);
    }
    if (!query.exec()) {
        setError(errorMessage, query.lastError().text());
        return ids;
    }
    while (query.next()) {
        ids.push_back(query.value(0).toInt());
    }
    return ids;
}

QHash<int, BookRecord> BookDatabase::loadBooksByIds(const QVector<int> &ids, QString *errorMessage) const
{
    QHash<int, BookRecord> books;
    if (!isOpen()) {
        setError(errorMessage, QStringLiteral("Database is not open"));
        return books;
    }
    books.reserve(ids.size());

    for (int start = 0; start < ids.size(); start += kIdChunkSize) {
        const int count = qMin(kIdChunkSize, int(ids.size()) - start);
        QStringList placeholders;
        placeholders.reserve(count);
        for (int i = 0; i < count; ++i) {
            placeholders << QStringLiteral("?");
        }

        QSqlQuery query(m_database);
        query.setForwardOnly(true);
        query.prepare(QStringLiteral("SELECT %1 FROM books WHERE id IN (%2)")
                          .arg(QLatin1String(kBookColumns), placeholders.join(QLatin1Char(','))));
        for (int i = 0; i < count; ++i) {
            query.addBindValue(ids.at(start + i));
        }
        if (!query.exec()) {
            setError(errorMessage, query.lastError().text());
            return books;
        }
        while (query.next()) {
            const BookRecord record = readBookRow(query);
            books.insert(record.id, record);
        }
    }
    return books;
}

int BookDatabase::totalBookCount() const
{
    if (!isOpen()) {
        return 0;
    }
    QSqlQuery query(m_database);
    if (query.exec(QStringLiteral("SELECT COUNT(*) FROM books")) && query.next()) {
        return query.value(0).toInt();
    }
    return 0;
}

QStringList BookDatabase::notFullyScannedArchives() const
{
    QStringList list;
    if (!isOpen()) {
        return list;
    }

    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral("SELECT path_to_archive FROM scanned_archives WHERE fully_scanned = 0"))) {
        return list;
    }
    while (query.next()) {
        list << query.value(0).toString();
    }
    return list;
}

QStringList BookDatabase::archivePathOptions() const
{
    QStringList list;
    if (!isOpen()) {
        return list;
    }

    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral("SELECT path_to_archive FROM scanned_archives"))) {
        return list;
    }
    while (query.next()) {
        list << query.value(0).toString();
    }
    return list;
}

bool BookDatabase::setDatabaseSetting(const QString &key, const QString &value, QString *errorMessage) const
{
    if (!isOpen()) {
        setError(errorMessage, QStringLiteral("Database is not open"));
        return false;
    }

    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT OR REPLACE INTO settings (key, value) VALUES (?, ?)"));
    query.addBindValue(key);
    query.addBindValue(value);
    if (!query.exec()) {
        setError(errorMessage, query.lastError().text());
        return false;
    }
    return true;
}

QString BookDatabase::databaseSetting(const QString &key, const QString &defaultValue) const
{
    if (!isOpen()) {
        return defaultValue;
    }

    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT value FROM settings WHERE key = ?"));
    query.addBindValue(key);
    if (query.exec() && query.next()) {
        return query.value(0).toString();
    }
    return defaultValue;
}

QString BookDatabase::databasePath() const
{
    return m_databasePath;
}
