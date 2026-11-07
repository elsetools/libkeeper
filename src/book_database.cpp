#include "book_database.h"

#include "archive_scanner.h"

#include <QDir>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QUuid>

namespace {

const QString kSchemaVersionKey = QStringLiteral("schemaVersion");
const QString kFtsValidKey = QStringLiteral("ftsValid");
const QString kDuplicatesValidKey = QStringLiteral("dupsValid");
const QString kBrowseIndexLayoutKey = QStringLiteral("browseIndexLayout");
const int kBrowseIndexLayout = 2;
const int kIdChunkSize = 500;
const int kMinFtsNeedle = 3;  // trigram tokenizer needs >= 3 characters

const QStringList kBrowseIndexNames{
    QStringLiteral("idx_books_author"), QStringLiteral("idx_books_title"), QStringLiteral("idx_books_genre"),
    QStringLiteral("idx_books_language"), QStringLiteral("idx_books_series"),
    QStringLiteral("idx_books_year_publication"), QStringLiteral("idx_books_year_added"),
    QStringLiteral("idx_books_dup_key"), QStringLiteral("idx_books_duplicate_of"),
};

void setError(QString *errorMessage, const QString &value)
{
    if (errorMessage) {
        *errorMessage = value;
    }
}

QString escapeLike(const QString &key)
{
    QString escaped = key;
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

const char *kBookColumns =
    "id, title, author, genre, series, year_of_publication, year_added_to_library, "
    "language, archive_path, entry_path, series_number, annotation, book_size, doc_id, "
    "lib_id, lib_date, keywords";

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
    record.seriesNumber = query.value(10).toInt();
    record.annotation = query.value(11).toString();
    record.bookSize = query.value(12).toLongLong();
    record.docId = query.value(13).toString();
    record.libId = query.value(14).toString();
    record.libDate = query.value(15).toString();
    record.keywords = query.value(16).toString();
    record.authors = record.author.split(QStringLiteral(", "), Qt::SkipEmptyParts);
    record.genres = record.genre.split(QStringLiteral(", "), Qt::SkipEmptyParts);
    return record;
}

QString dupKey(const QString &titleKey, const QString &authorKey)
{
    return titleKey + QChar(0x1f) + authorKey;
}

QVariant nullString()
{
    return QVariant(QMetaType(QMetaType::QString));
}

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
    if (m_inBatch) {
        rollbackBatch();
    }
    if (m_database.isValid() && m_database.isOpen()) {
        m_database.close();
    }
    m_database = QSqlDatabase();
    if (QSqlDatabase::contains(m_connectionName)) {
        QSqlDatabase::removeDatabase(m_connectionName);
    }
    m_databasePath.clear();
    m_authorIds.clear();
}

bool BookDatabase::isOpen() const
{
    return m_database.isValid() && m_database.isOpen();
}

QString BookDatabase::searchKey(const QString &value)
{
    // Unicode-aware lower case (SQLite's LIKE/NOCASE only fold ASCII) and ё→е so
    // "елка" finds "Ёлка". Must match docs/schema.md and the web server.
    QString key = value.toLower();
    key.replace(QChar(0x0451), QChar(0x0435));
    return key;
}

bool BookDatabase::exec(const QString &sql, QString *errorMessage) const
{
    QSqlQuery query(m_database);
    if (!query.exec(sql)) {
        setError(errorMessage, QStringLiteral("%1: %2").arg(sql.left(120), query.lastError().text()));
        return false;
    }
    return true;
}

bool BookDatabase::open(const QString &databasePath, QString *errorMessage)
{
    close();

    m_database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);
    m_database.setDatabaseName(databasePath);
    m_database.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=10000"));

    if (!m_database.open()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }

    m_databasePath = databasePath;
    return ensureSchema(errorMessage);
}

bool BookDatabase::ensureSchema(QString *errorMessage)
{
    if (!isOpen()) {
        setError(errorMessage, QStringLiteral("Database is not open"));
        return false;
    }

    // WAL lets readers (the web server) work while the desktop app writes.
    QSqlQuery(m_database).exec(QStringLiteral("PRAGMA journal_mode=WAL"));
    QSqlQuery(m_database).exec(QStringLiteral("PRAGMA synchronous=NORMAL"));
    QSqlQuery(m_database).exec(QStringLiteral("PRAGMA cache_size=-65536"));  // 64 MiB page cache

    const auto hasColumn = [this](const QString &tableName, const QString &columnName) {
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
    const auto addColumn = [&](const QString &tableName, const QString &columnName, const QString &columnSql) {
        return hasColumn(tableName, columnName)
            || exec(QStringLiteral("ALTER TABLE %1 ADD COLUMN %2 %3").arg(tableName, columnName, columnSql), errorMessage);
    };

    const bool freshDatabase = [this]() {
        QSqlQuery query(m_database);
        return query.exec(QStringLiteral("SELECT 1 FROM sqlite_master WHERE type='table' AND name='books'")) && !query.next();
    }();

    if (!exec(QStringLiteral("CREATE TABLE IF NOT EXISTS books ("
                             "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                             "title TEXT NOT NULL, author TEXT, genre TEXT, series TEXT, "
                             "year_of_publication INTEGER, year_added_to_library INTEGER, language TEXT, "
                             "archive_path TEXT NOT NULL, entry_path TEXT, "
                             "UNIQUE(archive_path, entry_path))"),
              errorMessage)) {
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
        {QStringLiteral("series_number"), QStringLiteral("INTEGER")},
        {QStringLiteral("annotation"), QStringLiteral("TEXT")},
        {QStringLiteral("book_size"), QStringLiteral("INTEGER")},
        {QStringLiteral("doc_id"), QStringLiteral("TEXT")},
        {QStringLiteral("lib_id"), QStringLiteral("TEXT")},
        {QStringLiteral("lib_date"), QStringLiteral("TEXT")},
        {QStringLiteral("keywords"), QStringLiteral("TEXT")},
        {QStringLiteral("dup_key"), QStringLiteral("TEXT")},
        {QStringLiteral("duplicate_of"), QStringLiteral("INTEGER")},
    };
    for (const auto &column : bookColumns) {
        if (!addColumn(QStringLiteral("books"), column.first, column.second)) {
            return false;
        }
    }

    const QStringList tables{
        QStringLiteral("CREATE TABLE IF NOT EXISTS scanned_archives ("
                       "path_to_archive TEXT PRIMARY KEY, fully_scanned INTEGER NOT NULL DEFAULT 0, "
                       "books_count INTEGER NOT NULL DEFAULT 0, file_size INTEGER NOT NULL DEFAULT -1, "
                       "modified_time INTEGER NOT NULL DEFAULT -1)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS settings (key TEXT PRIMARY KEY, value TEXT)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS authors (id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, "
                       "name_lc TEXT NOT NULL)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS book_authors (book_id INTEGER NOT NULL, author_id INTEGER NOT NULL, "
                       "position INTEGER NOT NULL, PRIMARY KEY (book_id, author_id))"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS book_genres (book_id INTEGER NOT NULL, genre TEXT NOT NULL, "
                       "PRIMARY KEY (book_id, genre))"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_book_authors_author ON book_authors(author_id)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_book_genres_genre ON book_genres(genre)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_authors_name_lc ON authors(name_lc)"),
        QStringLiteral("CREATE VIRTUAL TABLE IF NOT EXISTS books_fts USING fts5("
                       "title_lc, author_lc, series_lc, content='books', content_rowid='id', tokenize='trigram')"),
        // Link rows must never outlive their book, whatever deletes it.
        QStringLiteral("CREATE TRIGGER IF NOT EXISTS books_links_ad AFTER DELETE ON books BEGIN "
                       "DELETE FROM book_authors WHERE book_id = old.id; "
                       "DELETE FROM book_genres WHERE book_id = old.id; END"),
    };
    for (const QString &sql : tables) {
        if (!exec(sql, errorMessage)) {
            return false;
        }
    }
    if (!addColumn(QStringLiteral("scanned_archives"), QStringLiteral("file_size"), QStringLiteral("INTEGER NOT NULL DEFAULT -1"))
        || !addColumn(QStringLiteral("scanned_archives"), QStringLiteral("modified_time"), QStringLiteral("INTEGER NOT NULL DEFAULT -1"))) {
        return false;
    }

    if (freshDatabase) {
        if (!setDatabaseSetting(kSchemaVersionKey, QString::number(kSchemaVersion), errorMessage)
            || !setDatabaseSetting(kFtsValidKey, QStringLiteral("1"), errorMessage)
            || !setDatabaseSetting(kDuplicatesValidKey, QStringLiteral("1"), errorMessage)
            || !createFtsTriggers(errorMessage) || !ensureBrowseIndexes(errorMessage)) {
            return false;
        }
    } else if (databaseSetting(kFtsValidKey) != QStringLiteral("1")) {
        // Never maintain an FTS index that is not in sync; migrate() rebuilds it.
        if (!dropFtsTriggers(errorMessage)) {
            return false;
        }
    }
    return true;
}

bool BookDatabase::createFtsTriggers(QString *errorMessage)
{
    const QStringList statements{
        QStringLiteral("CREATE TRIGGER IF NOT EXISTS books_ai AFTER INSERT ON books BEGIN "
                       "INSERT INTO books_fts(rowid, title_lc, author_lc, series_lc) "
                       "VALUES (new.id, new.title_lc, new.author_lc, new.series_lc); END"),
        QStringLiteral("CREATE TRIGGER IF NOT EXISTS books_ad AFTER DELETE ON books BEGIN "
                       "INSERT INTO books_fts(books_fts, rowid, title_lc, author_lc, series_lc) "
                       "VALUES ('delete', old.id, old.title_lc, old.author_lc, old.series_lc); END"),
        QStringLiteral("CREATE TRIGGER IF NOT EXISTS books_au AFTER UPDATE OF title_lc, author_lc, series_lc ON books BEGIN "
                       "INSERT INTO books_fts(books_fts, rowid, title_lc, author_lc, series_lc) "
                       "VALUES ('delete', old.id, old.title_lc, old.author_lc, old.series_lc); "
                       "INSERT INTO books_fts(rowid, title_lc, author_lc, series_lc) "
                       "VALUES (new.id, new.title_lc, new.author_lc, new.series_lc); END"),
    };
    for (const QString &sql : statements) {
        if (!exec(sql, errorMessage)) {
            return false;
        }
    }
    return true;
}

bool BookDatabase::dropFtsTriggers(QString *errorMessage)
{
    for (const char *name : {"books_ai", "books_ad", "books_au"}) {
        if (!exec(QStringLiteral("DROP TRIGGER IF EXISTS %1").arg(QLatin1String(name)), errorMessage)) {
            return false;
        }
    }
    return true;
}

bool BookDatabase::ensureBrowseIndexes(QString *errorMessage, bool *rebuilt)
{
    // Layout 2: every sort index ends with id (the ORDER BY tie-breaker) and the two year
    // columns, so a year filter is checked inside the index while it is scanned in sort
    // order. Without them an open range ("from 2015") made SQLite walk the author index
    // and look up ~470k table rows: 800 ms -> 60 ms on Librusec.
    if (databaseSetting(kBrowseIndexLayoutKey).toInt() < kBrowseIndexLayout) {
        for (const char *name : {"idx_books_author", "idx_books_title", "idx_books_genre", "idx_books_language",
                                 "idx_books_year_publication", "idx_books_year_added"}) {
            if (!exec(QStringLiteral("DROP INDEX IF EXISTS %1").arg(QLatin1String(name)), errorMessage)) {
                return false;
            }
        }
        if (rebuilt) {
            *rebuilt = true;
        }
    }
    const QStringList statements{
        // Replaced by the per-column indexes below (NOCASE only folds ASCII).
        QStringLiteral("DROP INDEX IF EXISTS idx_books_author_title_genre_years"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_author ON books"
                       "(author_lc, title_lc, id, year_of_publication, year_added_to_library)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_title ON books"
                       "(title_lc, author_lc, id, year_of_publication, year_added_to_library)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_genre ON books"
                       "(genre_lc, author_lc, title_lc, id, year_of_publication, year_added_to_library)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_language ON books"
                       "(language_lc, author_lc, title_lc, id, year_of_publication, year_added_to_library)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_series ON books(series_lc, series_number)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_year_publication ON books"
                       "(year_of_publication, author_lc, title_lc, id, year_added_to_library)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_year_added ON books"
                       "(year_added_to_library, author_lc, title_lc, id, year_of_publication)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_dup_key ON books(dup_key)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_duplicate_of ON books(duplicate_of)"),
    };
    for (const QString &sql : statements) {
        if (!exec(sql, errorMessage)) {
            return false;
        }
    }
    return setDatabaseSetting(kBrowseIndexLayoutKey, QString::number(kBrowseIndexLayout), errorMessage);
}

bool BookDatabase::dropBrowseIndexes(QString *errorMessage)
{
    for (const QString &name : kBrowseIndexNames) {
        if (!exec(QStringLiteral("DROP INDEX IF EXISTS %1").arg(name), errorMessage)) {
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
    if (databaseSetting(kSchemaVersionKey).toInt() < kSchemaVersion
        || databaseSetting(kFtsValidKey) != QStringLiteral("1")
        || databaseSetting(kDuplicatesValidKey) != QStringLiteral("1")
        || databaseSetting(kBrowseIndexLayoutKey).toInt() < kBrowseIndexLayout) {
        return true;
    }
    QSqlQuery query(m_database);
    if (query.exec(QStringLiteral("SELECT COUNT(*) FROM sqlite_master WHERE type='index' AND name IN ('%1')")
                       .arg(kBrowseIndexNames.join(QStringLiteral("','"))))
        && query.next()) {
        return query.value(0).toInt() < kBrowseIndexNames.size();
    }
    return false;
}

bool BookDatabase::migrate(QString *errorMessage, const StageCallback &progress)
{
    if (!isOpen()) {
        setError(errorMessage, QStringLiteral("Database is not open"));
        return false;
    }
    if (m_inBatch) {
        setError(errorMessage, QStringLiteral("migrate() called inside a batch"));
        return false;
    }

    const int version = databaseSetting(kSchemaVersionKey).toInt();
    bool changed = false;

    if (version < kSchemaVersion) {
        if (!dropFtsTriggers(errorMessage)
            || !setDatabaseSetting(kFtsValidKey, QStringLiteral("0"), errorMessage)
            || !migrateSearchColumns(errorMessage, progress)
            || !migrateLinks(errorMessage, progress)) {
            return false;
        }
        if (!setDatabaseSetting(kDuplicatesValidKey, QStringLiteral("0"), errorMessage)
            || !setDatabaseSetting(kSchemaVersionKey, QString::number(kSchemaVersion), errorMessage)) {
            return false;
        }
        changed = true;
    }

    if (progress) {
        progress(QStringLiteral("indexes"), 0, 0);
    }
    if (!ensureBrowseIndexes(errorMessage, &changed)) {
        return false;
    }

    if (databaseSetting(kFtsValidKey) != QStringLiteral("1")) {
        if (!rebuildFullText(errorMessage, progress)) {
            return false;
        }
        changed = true;
    }

    if (databaseSetting(kDuplicatesValidKey) != QStringLiteral("1")) {
        if (!recomputeDuplicates(errorMessage, progress)) {
            return false;
        }
        changed = true;
    }

    if (changed) {
        QSqlQuery(m_database).exec(QStringLiteral("ANALYZE"));
    }
    return true;
}

bool BookDatabase::migrateSearchColumns(QString *errorMessage, const StageCallback &progress)
{
    int total = 0;
    {
        QSqlQuery countQuery(m_database);
        if (countQuery.exec(QStringLiteral("SELECT COUNT(*) FROM books WHERE title_lc IS NULL")) && countQuery.next()) {
            total = countQuery.value(0).toInt();
        }
    }
    if (total == 0) {
        return true;
    }

    int processed = 0;
    int lastId = 0;
    const int batchSize = 5000;
    while (true) {
        if (progress) {
            progress(QStringLiteral("search"), processed, total);
        }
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
        while (select.next()) {
            rows.push_back({select.value(0).toInt(), select.value(1).toString(), select.value(2).toString(),
                            select.value(3).toString(), select.value(4).toString(), select.value(5).toString()});
        }
        select.finish();
        if (rows.isEmpty()) {
            break;
        }

        m_database.transaction();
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
        processed += int(rows.size());
    }
    return true;
}

bool BookDatabase::migrateLinks(QString *errorMessage, const StageCallback &progress)
{
    // Pre-v3 databases: split the joined author/genre strings into link tables and fill
    // lib_id / dup_key. Runs once (schemaVersion is bumped afterwards).
    int total = 0;
    {
        QSqlQuery countQuery(m_database);
        if (countQuery.exec(QStringLiteral("SELECT COUNT(*) FROM books")) && countQuery.next()) {
            total = countQuery.value(0).toInt();
        }
    }

    if (!exec(QStringLiteral("DELETE FROM book_authors"), errorMessage)
        || !exec(QStringLiteral("DELETE FROM book_genres"), errorMessage)
        // Older versions stored NULL instead of '' for plain .fb2 files.
        || !exec(QStringLiteral("UPDATE OR IGNORE books SET entry_path = '' WHERE entry_path IS NULL"), errorMessage)
        || !exec(QStringLiteral("DELETE FROM books WHERE entry_path IS NULL"), errorMessage)) {
        return false;
    }

    m_authorIds.clear();
    int processed = 0;
    int lastId = 0;
    const int batchSize = 5000;
    while (true) {
        if (progress) {
            progress(QStringLiteral("links"), processed, total);
        }
        QSqlQuery select(m_database);
        select.prepare(QStringLiteral("SELECT id, author, genre, entry_path, archive_path, title_lc, author_lc "
                                      "FROM books WHERE id > ? ORDER BY id LIMIT ?"));
        select.addBindValue(lastId);
        select.addBindValue(batchSize);
        if (!select.exec()) {
            setError(errorMessage, select.lastError().text());
            return false;
        }
        struct Row {
            int id;
            QString author, genre, entryPath, archivePath, titleKey, authorKey;
        };
        QVector<Row> rows;
        while (select.next()) {
            rows.push_back({select.value(0).toInt(), select.value(1).toString(), select.value(2).toString(),
                            select.value(3).toString(), select.value(4).toString(), select.value(5).toString(),
                            select.value(6).toString()});
        }
        select.finish();
        if (rows.isEmpty()) {
            break;
        }

        m_database.transaction();
        QSqlQuery linkAuthor(m_database);
        linkAuthor.prepare(QStringLiteral("INSERT OR IGNORE INTO book_authors (book_id, author_id, position) VALUES (?, ?, ?)"));
        QSqlQuery linkGenre(m_database);
        linkGenre.prepare(QStringLiteral("INSERT OR IGNORE INTO book_genres (book_id, genre) VALUES (?, ?)"));
        QSqlQuery update(m_database);
        update.prepare(QStringLiteral("UPDATE books SET lib_id = COALESCE(lib_id, ?), dup_key = ? WHERE id = ?"));

        for (const Row &row : rows) {
            int position = 0;
            for (const QString &name : row.author.split(QStringLiteral(", "), Qt::SkipEmptyParts)) {
                const int id = authorId(name.trimmed(), errorMessage);
                if (id < 0) {
                    m_database.rollback();
                    return false;
                }
                linkAuthor.addBindValue(row.id);
                linkAuthor.addBindValue(id);
                linkAuthor.addBindValue(position++);
                linkAuthor.exec();
            }
            for (const QString &genre : row.genre.split(QStringLiteral(", "), Qt::SkipEmptyParts)) {
                linkGenre.addBindValue(row.id);
                linkGenre.addBindValue(genre.trimmed());
                linkGenre.exec();
            }
            const QString leaf = QFileInfo(row.entryPath.isEmpty() ? row.archivePath
                                                                   : ArchiveScanner::leafEntryName(row.entryPath))
                                     .completeBaseName();
            bool numeric = false;
            leaf.toLongLong(&numeric);
            update.addBindValue(numeric ? QVariant(leaf) : nullString());
            update.addBindValue(dupKey(row.titleKey, row.authorKey));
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
        processed += int(rows.size());
    }
    m_authorIds.clear();
    return true;
}

bool BookDatabase::rebuildFullText(QString *errorMessage, const StageCallback &progress)
{
    if (progress) {
        progress(QStringLiteral("fulltext"), 0, 0);
    }
    if (!dropFtsTriggers(errorMessage)
        || !exec(QStringLiteral("INSERT INTO books_fts(books_fts) VALUES('rebuild')"), errorMessage)
        || !createFtsTriggers(errorMessage)) {
        return false;
    }
    return setDatabaseSetting(kFtsValidKey, QStringLiteral("1"), errorMessage);
}

bool BookDatabase::recomputeDuplicates(QString *errorMessage, const StageCallback &progress)
{
    if (progress) {
        progress(QStringLiteral("duplicates"), 0, 0);
    }
    // Preferred copy: largest file (most complete edition), then the most recently added row.
    const QStringList statements{
        QStringLiteral("DROP TABLE IF EXISTS temp.dup_rank"),
        QStringLiteral("CREATE TEMP TABLE dup_rank AS "
                       "SELECT id, FIRST_VALUE(id) OVER (PARTITION BY dup_key "
                       "ORDER BY COALESCE(book_size, 0) DESC, id DESC) AS keep "
                       "FROM books WHERE dup_key IN ("
                       "SELECT dup_key FROM books WHERE dup_key IS NOT NULL GROUP BY dup_key HAVING COUNT(*) > 1)"),
        QStringLiteral("CREATE INDEX temp.idx_dup_rank ON dup_rank(id)"),
        QStringLiteral("UPDATE books SET duplicate_of = NULL WHERE duplicate_of IS NOT NULL"),
        QStringLiteral("UPDATE books SET duplicate_of = (SELECT keep FROM dup_rank WHERE dup_rank.id = books.id) "
                       "WHERE id IN (SELECT id FROM dup_rank WHERE id <> keep)"),
        QStringLiteral("DROP TABLE temp.dup_rank"),
    };
    m_database.transaction();
    for (const QString &sql : statements) {
        if (!exec(sql, errorMessage)) {
            m_database.rollback();
            return false;
        }
    }
    if (!m_database.commit()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    return setDatabaseSetting(kDuplicatesValidKey, QStringLiteral("1"), errorMessage);
}

bool BookDatabase::vacuum(QString *errorMessage)
{
    if (!isOpen() || m_inBatch) {
        setError(errorMessage, QStringLiteral("Database is not open or busy"));
        return false;
    }
    return exec(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE)"), errorMessage)
        && exec(QStringLiteral("VACUUM"), errorMessage)
        && exec(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE)"), errorMessage);
}

// ---- batch writing --------------------------------------------------------------------

bool BookDatabase::beginBatch(bool fullRebuild, QString *errorMessage)
{
    if (!isOpen()) {
        setError(errorMessage, QStringLiteral("Database is not open"));
        return false;
    }
    if (m_inBatch) {
        setError(errorMessage, QStringLiteral("A batch is already open"));
        return false;
    }
    if (!m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    m_inBatch = true;
    m_batchFullRebuild = fullRebuild;
    m_batchChangedBooks = false;
    m_authorIds.clear();

    if (fullRebuild) {
        // Everything below is transactional: Cancel (rollback) restores the old database.
        const bool ok = dropFtsTriggers(errorMessage) && dropBrowseIndexes(errorMessage)
            && exec(QStringLiteral("DELETE FROM book_authors"), errorMessage)
            && exec(QStringLiteral("DELETE FROM book_genres"), errorMessage)
            && exec(QStringLiteral("DELETE FROM books"), errorMessage)
            && exec(QStringLiteral("DELETE FROM authors"), errorMessage)
            && exec(QStringLiteral("DELETE FROM scanned_archives"), errorMessage)
            && exec(QStringLiteral("INSERT INTO books_fts(books_fts) VALUES('delete-all')"), errorMessage)
            && setDatabaseSetting(kFtsValidKey, QStringLiteral("0"), errorMessage);
        if (!ok) {
            rollbackBatch();
            return false;
        }
        m_batchChangedBooks = true;
    }
    return true;
}

int BookDatabase::authorId(const QString &name, QString *errorMessage)
{
    const auto cached = m_authorIds.constFind(name);
    if (cached != m_authorIds.constEnd()) {
        return *cached;
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT id FROM authors WHERE name = ?"));
    query.addBindValue(name);
    if (query.exec() && query.next()) {
        const int id = query.value(0).toInt();
        m_authorIds.insert(name, id);
        return id;
    }
    QSqlQuery insert(m_database);
    insert.prepare(QStringLiteral("INSERT INTO authors (name, name_lc) VALUES (?, ?)"));
    insert.addBindValue(name);
    insert.addBindValue(searchKey(name));
    if (!insert.exec()) {
        setError(errorMessage, QStringLiteral("insert author: %1").arg(insert.lastError().text()));
        return -1;
    }
    const int id = insert.lastInsertId().toInt();
    m_authorIds.insert(name, id);
    return id;
}

bool BookDatabase::insertBook(const BookRecord &book, int yearAdded, QString *errorMessage)
{
    QSqlQuery insert(m_database);
    insert.prepare(QStringLiteral(
        "INSERT OR IGNORE INTO books (title, author, genre, series, year_of_publication, year_added_to_library, "
        "language, archive_path, entry_path, title_lc, author_lc, genre_lc, language_lc, series_lc, "
        "series_number, annotation, book_size, doc_id, lib_id, lib_date, keywords, dup_key) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"));

    const QStringList authors = book.authors.isEmpty()
        ? book.author.split(QStringLiteral(", "), Qt::SkipEmptyParts)
        : book.authors;
    const QStringList genres = book.genres.isEmpty()
        ? book.genre.split(QStringLiteral(", "), Qt::SkipEmptyParts)
        : book.genres;
    const QString author = book.author.isEmpty() ? authors.join(QStringLiteral(", ")) : book.author;
    const QString genre = book.genre.isEmpty() ? genres.join(QStringLiteral(", ")) : book.genre;
    const QString titleKey = searchKey(book.title);
    const QString authorKey = searchKey(author);
    const auto nullIfEmpty = [](const QString &value) { return value.isEmpty() ? nullString() : QVariant(value); };

    insert.addBindValue(book.title);
    insert.addBindValue(author);
    insert.addBindValue(genre);
    insert.addBindValue(book.series);
    insert.addBindValue(book.yearOfPublication);
    insert.addBindValue(yearAdded);
    insert.addBindValue(book.language);
    insert.addBindValue(book.archivePath);
    // '' (never NULL) for plain files: NULLs would defeat UNIQUE(archive_path, entry_path)
    // and the schema contract (docs/schema.md).
    insert.addBindValue(book.entryPath.isEmpty() ? QStringLiteral("") : book.entryPath);
    insert.addBindValue(titleKey);
    insert.addBindValue(authorKey);
    insert.addBindValue(searchKey(genre));
    insert.addBindValue(searchKey(book.language));
    insert.addBindValue(searchKey(book.series));
    insert.addBindValue(book.seriesNumber);
    insert.addBindValue(nullIfEmpty(book.annotation));
    insert.addBindValue(book.bookSize);
    insert.addBindValue(nullIfEmpty(book.docId));
    insert.addBindValue(nullIfEmpty(book.libId));
    insert.addBindValue(nullIfEmpty(book.libDate));
    insert.addBindValue(nullIfEmpty(book.keywords));
    insert.addBindValue(dupKey(titleKey, authorKey));
    if (!insert.exec()) {
        setError(errorMessage, QStringLiteral("insert book: %1").arg(insert.lastError().text()));
        return false;
    }
    if (insert.numRowsAffected() != 1) {
        return true;  // same archive/entry twice in one file
    }
    const qint64 bookId = insert.lastInsertId().toLongLong();

    QSqlQuery linkAuthor(m_database);
    linkAuthor.prepare(QStringLiteral("INSERT OR IGNORE INTO book_authors (book_id, author_id, position) VALUES (?, ?, ?)"));
    int position = 0;
    for (const QString &name : authors) {
        const int id = authorId(name.trimmed(), errorMessage);
        if (id < 0) {
            return false;
        }
        linkAuthor.addBindValue(bookId);
        linkAuthor.addBindValue(id);
        linkAuthor.addBindValue(position++);
        if (!linkAuthor.exec()) {
            setError(errorMessage, linkAuthor.lastError().text());
            return false;
        }
    }

    QSqlQuery linkGenre(m_database);
    linkGenre.prepare(QStringLiteral("INSERT OR IGNORE INTO book_genres (book_id, genre) VALUES (?, ?)"));
    for (const QString &code : genres) {
        linkGenre.addBindValue(bookId);
        linkGenre.addBindValue(code.trimmed());
        if (!linkGenre.exec()) {
            setError(errorMessage, linkGenre.lastError().text());
            return false;
        }
    }
    m_batchChangedBooks = true;
    return true;
}

bool BookDatabase::writeFile(const ScannedArchiveRecord &file, const QList<BookRecord> &books,
                             const QString &libraryPath, QString *errorMessage)
{
    if (!m_inBatch) {
        setError(errorMessage, QStringLiteral("writeFile() outside a batch"));
        return false;
    }

    // Year a book was first added survives a rescan of its (changed) archive.
    QHash<QString, int> previousYearAdded;
    if (!m_batchFullRebuild) {
        QStringList paths{file.absolutePath, resolveLibraryPath(libraryPath, file.pathToArchive)};
        paths.removeAll(QString());
        paths.removeDuplicates();

        QSqlQuery selectYears(m_database);
        selectYears.prepare(QStringLiteral("SELECT entry_path, year_added_to_library FROM books WHERE archive_path = ?"));
        QSqlQuery deleteBooks(m_database);
        deleteBooks.prepare(QStringLiteral("DELETE FROM books WHERE archive_path = ?"));
        for (const QString &path : paths) {
            selectYears.addBindValue(path);
            if (!selectYears.exec()) {
                setError(errorMessage, selectYears.lastError().text());
                return false;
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
                setError(errorMessage, deleteBooks.lastError().text());
                return false;
            }
            if (deleteBooks.numRowsAffected() > 0) {
                m_batchChangedBooks = true;
            }
        }
    }

    for (const BookRecord &book : books) {
        const int yearAdded = previousYearAdded.value(bookKey(book.archivePath, book.entryPath), book.yearAddedToLibrary);
        if (!insertBook(book, yearAdded, errorMessage)) {
            return false;
        }
    }

    if (!file.pathToArchive.isEmpty()) {
        QSqlQuery upsertFile(m_database);
        upsertFile.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO scanned_archives (path_to_archive, fully_scanned, books_count, file_size, modified_time) "
            "VALUES (?, ?, ?, ?, ?)"));
        upsertFile.addBindValue(file.pathToArchive);
        upsertFile.addBindValue(file.fullyScanned ? 1 : 0);
        upsertFile.addBindValue(file.booksCount);
        upsertFile.addBindValue(file.fileSize);
        upsertFile.addBindValue(file.modifiedTime);
        if (!upsertFile.exec()) {
            setError(errorMessage, upsertFile.lastError().text());
            return false;
        }
    }
    return true;
}

bool BookDatabase::removeFiles(const QStringList &relativePaths, const QString &libraryPath, QString *errorMessage)
{
    if (!m_inBatch) {
        setError(errorMessage, QStringLiteral("removeFiles() outside a batch"));
        return false;
    }
    QSqlQuery deleteBooks(m_database);
    deleteBooks.prepare(QStringLiteral("DELETE FROM books WHERE archive_path = ?"));
    QSqlQuery deleteArchive(m_database);
    deleteArchive.prepare(QStringLiteral("DELETE FROM scanned_archives WHERE path_to_archive = ?"));
    for (const QString &relativePath : relativePaths) {
        deleteBooks.addBindValue(resolveLibraryPath(libraryPath, relativePath));
        if (!deleteBooks.exec()) {
            setError(errorMessage, deleteBooks.lastError().text());
            return false;
        }
        deleteArchive.addBindValue(relativePath);
        if (!deleteArchive.exec()) {
            setError(errorMessage, deleteArchive.lastError().text());
            return false;
        }
        m_batchChangedBooks = true;
    }
    return true;
}

bool BookDatabase::commitBatch(QString *errorMessage)
{
    if (!m_inBatch) {
        setError(errorMessage, QStringLiteral("commitBatch() without a batch"));
        return false;
    }
    if (m_batchChangedBooks && !setDatabaseSetting(kDuplicatesValidKey, QStringLiteral("0"), errorMessage)) {
        rollbackBatch();
        return false;
    }
    if (!m_database.commit()) {
        setError(errorMessage, m_database.lastError().text());
        rollbackBatch();
        return false;
    }
    m_inBatch = false;
    m_authorIds.clear();
    return true;
}

void BookDatabase::rollbackBatch()
{
    if (m_inBatch) {
        m_database.rollback();
    }
    m_inBatch = false;
    m_authorIds.clear();
}

bool BookDatabase::applyScanResult(const QList<BookRecord> &books,
                                   const QList<ScannedArchiveRecord> &scannedFiles,
                                   bool fullRebuild,
                                   const QStringList &removedRelativePaths,
                                   const QString &libraryPath,
                                   QString *errorMessage)
{
    if (!beginBatch(fullRebuild, errorMessage)) {
        return false;
    }

    QHash<QString, QList<BookRecord>> booksByPath;
    for (const BookRecord &book : books) {
        booksByPath[book.archivePath] << book;
    }

    const auto failAndRollback = [this]() {
        rollbackBatch();
        return false;
    };

    if (!fullRebuild && !removeFiles(removedRelativePaths, libraryPath, errorMessage)) {
        return failAndRollback();
    }
    for (const ScannedArchiveRecord &file : scannedFiles) {
        if (!writeFile(file, booksByPath.take(file.absolutePath), libraryPath, errorMessage)) {
            return failAndRollback();
        }
    }
    for (auto it = booksByPath.cbegin(); it != booksByPath.cend(); ++it) {
        ScannedArchiveRecord orphan;  // books without a file record (tests, imports)
        orphan.absolutePath = it.key();
        if (!writeFile(orphan, it.value(), libraryPath, errorMessage)) {
            return failAndRollback();
        }
    }
    return commitBatch(errorMessage);
}

bool BookDatabase::backfillFileMetadata(const QList<ScannedArchiveRecord> &files, QString *errorMessage)
{
    if (files.isEmpty()) {
        return true;
    }
    if (!isOpen() || m_inBatch || !m_database.transaction()) {
        setError(errorMessage, QStringLiteral("cannot start transaction"));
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

bool BookDatabase::markFilesForRetry(const QStringList &relativePaths, QString *errorMessage)
{
    if (!isOpen() || m_inBatch || !m_database.transaction()) {
        setError(errorMessage, QStringLiteral("cannot start transaction"));
        return false;
    }
    QSqlQuery update(m_database);
    update.prepare(QStringLiteral("UPDATE scanned_archives SET fully_scanned = 0 WHERE path_to_archive = ?"));
    for (const QString &path : relativePaths) {
        update.addBindValue(path);
        if (!update.exec()) {
            setError(errorMessage, update.lastError().text());
            m_database.rollback();
            return false;
        }
    }
    return m_database.commit();
}

// ---- reading --------------------------------------------------------------------------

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

    const bool ftsUsable = databaseSetting(kFtsValidKey) == QStringLiteral("1");
    QStringList conditions;
    QVariantList values;

    const auto addContains = [&](const char *column, const QString &needle, bool ftsColumn) {
        const QString key = searchKey(needle.trimmed());
        if (key.isEmpty()) {
            return;
        }
        const bool hasWildcards = key.contains(QLatin1Char('%')) || key.contains(QLatin1Char('_'));
        if (ftsColumn && ftsUsable && key.size() >= kMinFtsNeedle && !hasWildcards) {
            // The trigram index answers LIKE '%..%' without scanning the table.
            conditions << QStringLiteral("id IN (SELECT rowid FROM books_fts WHERE %1 LIKE ?)").arg(QLatin1String(column));
            values << QStringLiteral("%") + key + QStringLiteral("%");
        } else {
            conditions << QStringLiteral("%1 LIKE ? ESCAPE '\\'").arg(QLatin1String(column));
            values << escapeLike(key);
        }
    };
    const auto addBound = [&](const char *column, const char *op, int value) {
        if (value <= 0) {
            return;
        }
        // A bound that excludes nothing ("added from 2026" when every book was added in
        // 2026) would still make SQLite pick the year index and sort every row in a temp
        // b-tree (~460 ms on Librusec) instead of walking the sort index (~150 ms).
        // MIN/MAX and the NULL probe are single index seeks.
        const bool lower = op[0] == '>';
        QSqlQuery range(m_database);
        if (range.exec(QStringLiteral("SELECT (SELECT %2(%1) FROM books), "
                                      "EXISTS(SELECT 1 FROM books WHERE %1 IS NULL)")
                           .arg(QLatin1String(column), lower ? QStringLiteral("MIN") : QStringLiteral("MAX")))
            && range.next() && !range.value(0).isNull() && !range.value(1).toBool()) {
            const int edge = range.value(0).toInt();
            if (lower ? value <= edge : value >= edge) {
                return;
            }
        }
        conditions << QStringLiteral("%1 %2 ?").arg(QLatin1String(column), QLatin1String(op));
        values << value;
    };
    const auto genreIn = [&](const QStringList &codes) {
        QStringList placeholders;
        for (const QString &code : codes) {
            placeholders << QStringLiteral("?");
            values << code;
        }
        return QStringLiteral("id IN (SELECT book_id FROM book_genres WHERE genre IN (%1))")
            .arg(placeholders.join(QLatin1Char(',')));
    };

    addContains("title_lc", filter.title, true);
    addContains("author_lc", filter.author, true);
    addContains("series_lc", filter.series, true);
    addContains("language_lc", filter.language, false);

    // Genre: exact codes from the drop-down, and/or free text matched against the codes
    // and (via genreTextCodes, filled by the UI from translated names) human names.
    if (!filter.genreCodes.isEmpty()) {
        conditions << genreIn(filter.genreCodes);
    }
    const QString genreText = searchKey(filter.genre.trimmed());
    if (!genreText.isEmpty()) {
        // Resolve the text to concrete genre values first (stored codes/free-text genres
        // containing it + codes whose translated name matches), then use the indexed link
        // table. An OR with LIKE on genre_lc would force a full table scan.
        QStringList matching = filter.genreTextCodes;
        QSqlQuery distinct(m_database);
        if (distinct.exec(QStringLiteral("SELECT DISTINCT genre FROM book_genres"))) {
            while (distinct.next()) {
                const QString value = distinct.value(0).toString();
                if (searchKey(value).contains(genreText) && !matching.contains(value)) {
                    matching << value;
                }
            }
        }
        conditions << (matching.isEmpty() ? QStringLiteral("0") : genreIn(matching));
    }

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
    // "Hide duplicates": the few non-preferred copies are removed here instead of in SQL.
    // A WHERE on duplicate_of would turn the covering sort-index scan into ~470k table
    // lookups (80 ms → 850 ms on Librusec); the duplicate set is small and indexed.
    QSet<int> hidden;
    if (filter.hideDuplicates) {
        QSqlQuery duplicates(m_database);
        duplicates.setForwardOnly(true);
        if (duplicates.exec(QStringLiteral("SELECT id FROM books WHERE duplicate_of IS NOT NULL"))) {
            while (duplicates.next()) {
                hidden.insert(duplicates.value(0).toInt());
            }
        }
    }
    while (query.next()) {
        const int id = query.value(0).toInt();
        if (hidden.isEmpty() || !hidden.contains(id)) {
            ids.push_back(id);
        }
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

    for (qsizetype start = 0; start < ids.size(); start += kIdChunkSize) {
        const qsizetype count = qMin<qsizetype>(kIdChunkSize, ids.size() - start);
        QStringList placeholders;
        for (qsizetype i = 0; i < count; ++i) {
            placeholders << QStringLiteral("?");
        }
        QSqlQuery query(m_database);
        query.setForwardOnly(true);
        query.prepare(QStringLiteral("SELECT %1 FROM books WHERE id IN (%2)")
                          .arg(QLatin1String(kBookColumns), placeholders.join(QLatin1Char(','))));
        for (qsizetype i = 0; i < count; ++i) {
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

QList<QPair<QString, int>> BookDatabase::genreCounts() const
{
    QList<QPair<QString, int>> result;
    if (!isOpen()) {
        return result;
    }
    QSqlQuery query(m_database);
    if (query.exec(QStringLiteral("SELECT genre, COUNT(*) AS n FROM book_genres GROUP BY genre ORDER BY n DESC"))) {
        while (query.next()) {
            result << qMakePair(query.value(0).toString(), query.value(1).toInt());
        }
    }
    return result;
}

QHash<QString, QSet<QString>> BookDatabase::libIdsByArchive() const
{
    QHash<QString, QSet<QString>> result;
    if (!isOpen()) {
        return result;
    }
    QSqlQuery query(m_database);
    query.setForwardOnly(true);
    if (query.exec(QStringLiteral("SELECT archive_path, lib_id FROM books WHERE lib_id IS NOT NULL"))) {
        while (query.next()) {
            result[query.value(0).toString()].insert(query.value(1).toString());
        }
    }
    return result;
}

QStringList BookDatabase::notFullyScannedArchives() const
{
    QStringList list;
    if (!isOpen()) {
        return list;
    }
    QSqlQuery query(m_database);
    if (query.exec(QStringLiteral("SELECT path_to_archive FROM scanned_archives WHERE fully_scanned = 0"))) {
        while (query.next()) {
            list << query.value(0).toString();
        }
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
    if (query.exec(QStringLiteral("SELECT path_to_archive FROM scanned_archives"))) {
        while (query.next()) {
            list << query.value(0).toString();
        }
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
