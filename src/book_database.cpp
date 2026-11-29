#include "book_database.h"
#include "language_codes.h"

#include "archive_scanner.h"
#include "book_content.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSqlDriver>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QUuid>

#ifdef LIBKEEPER_SQLITE_FUNCTIONS
#include <sqlite3.h>
#endif

namespace {

const QString kSchemaVersionKey = QStringLiteral("schemaVersion");
const QString kFtsValidKey = QStringLiteral("ftsValid");
const QString kDuplicatesValidKey = QStringLiteral("dupsValid");
const QString kBrowseIndexLayoutKey = QStringLiteral("browseIndexLayout");
const int kBrowseIndexLayout = 5;
const QChar kKeySeparator(0x1f);
const int kIdChunkSize = 500;
const int kMinFtsNeedle = 3;  // trigram tokenizer needs >= 3 characters

const QStringList kBrowseIndexNames{
    QStringLiteral("idx_books_series"),
    QStringLiteral("idx_books_book_key"),
    QStringLiteral("idx_books_duplicate_of"),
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
        return {QStringLiteral("added_date"), QStringLiteral("author_lc"), QStringLiteral("title_lc")};
    case BookDatabase::RatingColumn:
        return {QStringLiteral("COALESCE((SELECT rating FROM user_books u WHERE u.book_key = books.book_key), 0)"),
                QStringLiteral("COALESCE(lib_rate, 0)"), QStringLiteral("author_lc"), QStringLiteral("title_lc")};
    case BookDatabase::ReadColumn:
        return {QStringLiteral("COALESCE((SELECT read FROM user_books u WHERE u.book_key = books.book_key), 0)"),
                QStringLiteral("author_lc"), QStringLiteral("title_lc")};
    case BookDatabase::LanguageColumn:
        return {QStringLiteral("language_lc"), QStringLiteral("author_lc"), QStringLiteral("title_lc")};
    case BookDatabase::LocationColumn:
        return {QStringLiteral("archive_path"), QStringLiteral("entry_path")};
    case BookDatabase::FormatColumn:
        return {QStringLiteral("COALESCE(formats, format)"), QStringLiteral("author_lc"), QStringLiteral("title_lc")};
    case BookDatabase::OpenedColumn:
        return {QStringLiteral("COALESCE((SELECT opened_at FROM user_books u WHERE u.book_key = books.book_key), '')"),
                QStringLiteral("author_lc"), QStringLiteral("title_lc")};
    case BookDatabase::AuthorColumn:
    default:
        return {QStringLiteral("author_lc"), QStringLiteral("title_lc")};
    }
}

const char *kBookColumns =
    "b.id, b.title, b.author, b.genre, b.series, b.year_of_publication, b.year_added_to_library, "
    "b.language, b.archive_path, b.entry_path, b.series_number, b.annotation, b.book_size, b.doc_id, "
    "b.lib_id, b.lib_date, b.keywords, b.format, b.book_key, b.added_date, b.lib_rate, ub.rating, ub.read, "
    "b.formats, b.format_of, b.page_count, ub.opened_at";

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
    record.format = query.value(17).toString().isEmpty() ? QStringLiteral("fb2") : query.value(17).toString();
    record.bookKey = query.value(18).toString();
    record.addedDate = query.value(19).toString();
    record.libRate = query.value(20).toInt();
    record.userRating = query.value(21).toInt();
    record.userRead = query.value(22).toInt() != 0;
    record.formats = query.value(23).toString();
    record.formatOf = query.value(24).toInt();
    record.pageCount = query.value(25).toInt();
    record.openedAt = query.value(26).toString();
    record.authors = record.author.split(QStringLiteral(", "), Qt::SkipEmptyParts);
    record.genres = record.genre.split(QStringLiteral(", "), Qt::SkipEmptyParts);
    return record;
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
    m_hasFold = registerFunctions();
    if (!ensureSchema(errorMessage)) {
        return false;
    }
    m_libraryRoot = QDir::cleanPath(databaseSetting(QStringLiteral("absoluteLibraryPath")));
    if (m_libraryRoot == QStringLiteral(".")) {
        m_libraryRoot.clear();
    }
    return true;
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
        {QStringLiteral("duplicate_of"), QStringLiteral("INTEGER")},
        {QStringLiteral("format"), QStringLiteral("TEXT NOT NULL DEFAULT 'fb2'")},
        {QStringLiteral("book_key"), QStringLiteral("TEXT NOT NULL DEFAULT ''")},
        {QStringLiteral("added_date"), QStringLiteral("TEXT")},
        {QStringLiteral("lib_rate"), QStringLiteral("INTEGER")},
        {QStringLiteral("format_of"), QStringLiteral("INTEGER")},
        {QStringLiteral("formats"), QStringLiteral("TEXT")},
        {QStringLiteral("page_count"), QStringLiteral("INTEGER")},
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
        // User data (v4): keyed by book_key, so it survives rescans and full rebuilds.
        QStringLiteral("CREATE TABLE IF NOT EXISTS user_books (book_key TEXT PRIMARY KEY, "
                       "rating INTEGER NOT NULL DEFAULT 0, read INTEGER NOT NULL DEFAULT 0, read_date TEXT, "
                       "review TEXT, updated_at TEXT NOT NULL)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS user_groups (id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, "
                       "builtin INTEGER NOT NULL DEFAULT 0)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS user_group_books (group_id INTEGER NOT NULL, "
                       "book_key TEXT NOT NULL, added_at TEXT NOT NULL, PRIMARY KEY (group_id, book_key))"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_user_group_books_key ON user_group_books(book_key)"),
        QStringLiteral("INSERT OR IGNORE INTO user_groups (id, name, builtin) VALUES (1, 'Favorites', 1)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS user_edits (book_key TEXT PRIMARY KEY, title TEXT, authors TEXT, "
                       "genres TEXT, series TEXT, series_number INTEGER, language TEXT, year INTEGER, "
                       "updated_at TEXT NOT NULL)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS author_aliases (from_lc TEXT PRIMARY KEY, to_name TEXT NOT NULL)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS series_aliases (from_lc TEXT PRIMARY KEY, to_name TEXT NOT NULL)"),
        // v5: formats of one book. Files with the same name in one folder are grouped
        // automatically; these rows are the user's corrections: same group_key = one book,
        // group_key '' = never group this file with others.
        QStringLiteral("CREATE TABLE IF NOT EXISTS format_links (book_key TEXT PRIMARY KEY, group_key TEXT NOT NULL)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_format_of ON books(format_of) WHERE format_of IS NOT NULL"),
    };
    for (const QString &sql : tables) {
        if (!exec(sql, errorMessage)) {
            return false;
        }
    }
    // Reading history: the last time the book was opened from the app and how often.
    if (!addColumn(QStringLiteral("user_books"), QStringLiteral("opened_at"), QStringLiteral("TEXT"))
        || !addColumn(QStringLiteral("user_books"), QStringLiteral("open_count"), QStringLiteral("INTEGER NOT NULL DEFAULT 0"))) {
        return false;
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
                                 "idx_books_year_publication", "idx_books_year_added", "idx_books_added_date",
                                 "idx_books_dup_key"}) {
            if (!exec(QStringLiteral("DROP INDEX IF EXISTS %1").arg(QLatin1String(name)), errorMessage)) {
                return false;
            }
        }
        // Layout 5 (Libruks-style, size first): no sort indexes at all. Search goes through the
        // full-text index; sorting the whole library (471k rows) takes ~0.75 s on the query
        // thread instead of ~0.15 s, filtered result sets are small and stay fast. ~220 MB.
        // Layout 4 (size): no genre/language sort indexes (~120 MB on Librusec; those sorts
        // take ~0.8 s instead of 0.15 s) and no dup_key column + index (~87 MB; duplicates
        // are grouped by title_lc, author_lc through idx_books_title instead).
        QSqlQuery columns(m_database);
        bool hasDupKey = false;
        if (columns.exec(QStringLiteral("PRAGMA table_info(books)"))) {
            while (columns.next()) {
                hasDupKey = hasDupKey || columns.value(1).toString() == QStringLiteral("dup_key");
            }
        }
        columns.finish();
        if (hasDupKey && !exec(QStringLiteral("ALTER TABLE books DROP COLUMN dup_key"), errorMessage)) {
            return false;
        }
        if (rebuilt) {
            *rebuilt = true;
        }
    }
    const QStringList statements{
        QStringLiteral("DROP INDEX IF EXISTS idx_books_author_title_genre_years"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_series ON books(series_lc, series_number)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_books_book_key ON books(book_key)"),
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

    if (version < 3) {
        if (!dropFtsTriggers(errorMessage)
            || !setDatabaseSetting(kFtsValidKey, QStringLiteral("0"), errorMessage)
            || !migrateSearchColumns(errorMessage, progress)
            || !migrateLinks(errorMessage, progress)
            || !setDatabaseSetting(kDuplicatesValidKey, QStringLiteral("0"), errorMessage)) {
            return false;
        }
        changed = true;
    }
    if (version < 4) {
        if (!migrateToV4(errorMessage, progress)) {
            return false;
        }
        changed = true;
    }
    if (version < 5) {
        // v5: format grouping is computed with the duplicates.
        if (!setDatabaseSetting(kDuplicatesValidKey, QStringLiteral("0"), errorMessage)) {
            return false;
        }
        changed = true;
    }
    if (version < kSchemaVersion
        && !setDatabaseSetting(kSchemaVersionKey, QString::number(kSchemaVersion), errorMessage)) {
        return false;
    }

    if (progress) {
        progress(QStringLiteral("indexes"), 0, 0);
    }
    bool indexesRebuilt = false;
    if (!ensureBrowseIndexes(errorMessage, &indexesRebuilt)) {
        return false;
    }
    changed = changed || indexesRebuilt;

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
    if (indexesRebuilt && totalBookCount() > 10000) {
        // Dropped indexes/columns only become free pages; give the space back once.
        // Best effort: another connection reading the file makes VACUUM fail (SQLITE_BUSY).
        if (progress) {
            progress(QStringLiteral("compact"), 0, 0);
        }
        QString vacuumError;
        vacuum(&vacuumError);
    }
    return true;
}

bool BookDatabase::migrateToV4(QString *errorMessage, const StageCallback &progress)
{
    // v4: archive_path relative to the library root, stable book_key, added_date, format.
    // One pass over all rows; the sort indexes are dropped first and rebuilt afterwards
    // (ensureBrowseIndexes) because maintaining them during the rewrite is much slower.
    if (progress) {
        progress(QStringLiteral("paths"), 0, 0);
    }
    if (!dropBrowseIndexes(errorMessage)
        || !exec(QStringLiteral("DROP INDEX IF EXISTS idx_books_year_added"), errorMessage)) {
        return false;
    }
    QString root = QDir::cleanPath(databaseSetting(QStringLiteral("absoluteLibraryPath")));
    if (root == QStringLiteral(".")) {
        root.clear();
    }
    const QString prefix = root.isEmpty() ? QString() : (root.endsWith(QLatin1Char('/')) ? root : root + QLatin1Char('/'));
    // Same expression for both columns: SQLite evaluates SET expressions on the old row.
    const QString relative = QStringLiteral(
        "(CASE WHEN :prefix <> '' AND substr(archive_path, 1, length(:prefix)) = :prefix "
        "THEN substr(archive_path, length(:prefix) + 1) ELSE archive_path END)");
    QSqlQuery update(m_database);
    update.prepare(QStringLiteral(
        "UPDATE books SET archive_path = %1, "
        "book_key = CASE WHEN lib_id IS NOT NULL AND lib_id <> '' THEN 'lib:' || lib_id "
        "ELSE 'file:' || %1 || char(31) || COALESCE(entry_path, '') END, "
        "added_date = COALESCE(added_date, NULLIF(lib_date, ''), CASE WHEN year_added_to_library > 0 "
        "THEN year_added_to_library || '-01-01' ELSE date('now') END), "
        "format = CASE WHEN lower(CASE WHEN entry_path = '' THEN archive_path ELSE entry_path END) LIKE '%.epub' "
        "THEN 'epub' ELSE 'fb2' END")
                       .arg(relative));
    update.bindValue(QStringLiteral(":prefix"), prefix);
    m_database.transaction();
    if (!update.exec()) {
        setError(errorMessage, QStringLiteral("v4 migration: %1").arg(update.lastError().text()));
        m_database.rollback();
        return false;
    }
    if (!m_database.commit()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    m_libraryRoot = root;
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
        update.prepare(QStringLiteral("UPDATE books SET lib_id = COALESCE(lib_id, ?) WHERE id = ?"));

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

QStringList BookDatabase::formatPreference()
{
    // Which file of a multi-format book is the "main" row: reflowable e-book formats first
    // (they convert to Kindle and read well on phones), page images last.
    return {QStringLiteral("epub"), QStringLiteral("fb2"), QStringLiteral("azw3"), QStringLiteral("mobi"),
            QStringLiteral("docx"), QStringLiteral("pdf"), QStringLiteral("djvu"), QStringLiteral("rtf"),
            QStringLiteral("doc"), QStringLiteral("chm")};
}

bool BookDatabase::recomputeFormats(QString *errorMessage)
{
    // Candidates: plain files (zip members of a Librusec archive are never formats of one
    // another) plus every book the user linked by hand.
    struct Row {
        int id;
        QString key;
        QString format;
        qint64 size;
    };
    QVector<Row> rows;
    QHash<QString, QString> manual;  // book_key → group_key ('' = keep separate)
    {
        QSqlQuery links(m_database);
        if (links.exec(QStringLiteral("SELECT book_key, group_key FROM format_links"))) {
            while (links.next()) {
                manual.insert(links.value(0).toString(), links.value(1).toString());
            }
        }
    }
    // Union-find over row indexes.
    QVector<int> parent;
    const auto find = [&parent](int i) {
        while (parent[i] != i) {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        return i;
    };
    QVector<QSet<QString>> formatsOf;  // per root: formats in its group
    // Automatic grouping only joins different formats: two FB2 files with the same title in
    // one folder are two editions (duplicates), not formats of one book.
    const auto unite = [&](int a, int b, bool sameFormatAllowed) {
        a = find(a);
        b = find(b);
        if (a == b || (!sameFormatAllowed && formatsOf[a].intersects(formatsOf[b]))) {
            return;
        }
        const int root = qMin(a, b), child = qMax(a, b);
        parent[child] = root;
        formatsOf[root].unite(formatsOf[child]);
    };
    QHash<QString, int> firstByName;    // folder + file name without extension
    QHash<QString, int> firstByTitle;   // folder + title + author
    QHash<QString, int> firstByManual;  // group_key
    {
        QSqlQuery query(m_database);
        query.setForwardOnly(true);
        QString sql = QStringLiteral(
            "SELECT id, archive_path, title_lc, author_lc, format, COALESCE(book_size, 0), book_key FROM books "
            "WHERE entry_path = '' OR entry_path IS NULL");
        if (!manual.isEmpty()) {
            sql += QStringLiteral(" OR book_key IN (SELECT book_key FROM format_links)");
        }
        if (!query.exec(sql)) {
            setError(errorMessage, query.lastError().text());
            return false;
        }
        while (query.next()) {
            const int index = int(rows.size());
            const QString path = query.value(1).toString();
            rows.push_back({query.value(0).toInt(), query.value(6).toString(), query.value(4).toString(),
                            query.value(5).toLongLong()});
            parent.push_back(index);
            formatsOf.push_back({rows.last().format});
            const auto manualGroup = manual.constFind(rows.last().key);
            if (manualGroup != manual.constEnd()) {
                if (!manualGroup->isEmpty()) {
                    const auto first = firstByManual.constFind(*manualGroup);
                    if (first == firstByManual.constEnd()) {
                        firstByManual.insert(*manualGroup, index);
                    } else {
                        unite(*first, index, true);
                    }
                }
                continue;  // linked or separated by hand: no automatic grouping
            }
            const int slash = int(path.lastIndexOf(QLatin1Char('/')));
            const QString folder = slash >= 0 ? path.left(slash) : QString();
            QString name = path.mid(slash + 1);
            const int dot = int(name.lastIndexOf(QLatin1Char('.')));
            if (dot > 0) {
                name.truncate(dot);
            }
            const QString nameKey = folder + QChar(0x1f) + searchKey(name);
            const auto byName = firstByName.constFind(nameKey);
            if (byName == firstByName.constEnd()) {
                firstByName.insert(nameKey, index);
            } else {
                unite(*byName, index, false);
            }
            const QString title = query.value(2).toString();
            const QString author = query.value(3).toString();
            if (!title.isEmpty() && !author.isEmpty()) {
                const QString titleKey = folder + QChar(0x1f) + title + QChar(0x1f) + author;
                const auto byTitle = firstByTitle.constFind(titleKey);
                if (byTitle == firstByTitle.constEnd()) {
                    firstByTitle.insert(titleKey, index);
                } else {
                    unite(*byTitle, index, false);
                }
            }
        }
    }

    QHash<int, QVector<int>> groups;  // root → member row indexes
    for (int i = 0; i < rows.size(); ++i) {
        groups[find(i)].push_back(i);
    }
    const QStringList preference = formatPreference();
    const auto rank = [&preference](const QString &format) {
        const int index = int(preference.indexOf(format));
        return index < 0 ? int(preference.size()) : index;
    };

    if (!m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    QSqlQuery clear(m_database);
    if (!clear.exec(QStringLiteral("UPDATE books SET format_of = NULL, formats = NULL "
                                   "WHERE format_of IS NOT NULL OR formats IS NOT NULL"))) {
        setError(errorMessage, clear.lastError().text());
        m_database.rollback();
        return false;
    }
    QSqlQuery setPrimary(m_database);
    setPrimary.prepare(QStringLiteral("UPDATE books SET formats = ? WHERE id = ?"));
    QSqlQuery setOther(m_database);
    setOther.prepare(QStringLiteral("UPDATE books SET format_of = ? WHERE id = ?"));
    for (QVector<int> members : std::as_const(groups)) {
        if (members.size() < 2) {
            continue;
        }
        std::sort(members.begin(), members.end(), [&](int a, int b) {
            const int ra = rank(rows[a].format), rb = rank(rows[b].format);
            if (ra != rb) {
                return ra < rb;
            }
            return rows[a].size != rows[b].size ? rows[a].size > rows[b].size : rows[a].id < rows[b].id;
        });
        QStringList formats;
        for (int member : members) {
            if (!formats.contains(rows[member].format)) {
                formats << rows[member].format;
            }
        }
        const int primary = rows[members.first()].id;
        setPrimary.addBindValue(formats.join(QLatin1Char(',')));
        setPrimary.addBindValue(primary);
        bool ok = setPrimary.exec();
        for (int i = 1; ok && i < members.size(); ++i) {
            setOther.addBindValue(primary);
            setOther.addBindValue(rows[members[i]].id);
            ok = setOther.exec();
        }
        if (!ok) {
            setError(errorMessage, QStringLiteral("format groups: %1")
                                       .arg(setPrimary.lastError().text() + setOther.lastError().text()));
            m_database.rollback();
            return false;
        }
    }
    if (!m_database.commit()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    return true;
}

bool BookDatabase::recomputeDuplicates(QString *errorMessage, const StageCallback &progress)
{
    if (progress) {
        progress(QStringLiteral("duplicates"), 0, 0);
    }
    // Formats of one book first: they must not count as duplicates of each other.
    if (!recomputeFormats(errorMessage)) {
        return false;
    }
    // Preferred copy: largest file (most complete edition), then the most recently added row.
    const QStringList statements{
        QStringLiteral("DROP TABLE IF EXISTS temp.dup_rank"),
        QStringLiteral("CREATE TEMP TABLE dup_rank AS "
                       "SELECT id, FIRST_VALUE(id) OVER (PARTITION BY title_lc, author_lc "
                       "ORDER BY COALESCE(book_size, 0) DESC, id DESC) AS keep "
                       "FROM books WHERE format_of IS NULL AND (title_lc, author_lc) IN ("
                       "SELECT title_lc, author_lc FROM books WHERE format_of IS NULL "
                       "GROUP BY title_lc, author_lc HAVING COUNT(*) > 1)"),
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
    loadAliasesAndEdits();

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

bool BookDatabase::insertBook(BookRecord book, int yearAdded, const QString &previousAddedDate,
                              QString *errorMessage)
{
    const QString storedPath = storedArchivePath(book.archivePath);
    const QString entryPath = book.entryPath.isEmpty() ? QStringLiteral("") : book.entryPath;
    book.bookKey = makeBookKey(book.libId, storedPath, entryPath);
    applyAliasesAndEdits(book);

    QSqlQuery insert(m_database);
    insert.prepare(QStringLiteral(
        "INSERT OR IGNORE INTO books (title, author, genre, series, year_of_publication, year_added_to_library, "
        "language, archive_path, entry_path, title_lc, author_lc, genre_lc, language_lc, series_lc, "
        "series_number, annotation, book_size, doc_id, lib_id, lib_date, keywords, "
        "format, book_key, added_date, lib_rate, page_count) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"));

    const QStringList authors = book.authors.isEmpty()
        ? book.author.split(QStringLiteral(", "), Qt::SkipEmptyParts)
        : book.authors;
    const QStringList genres = book.genres.isEmpty()
        ? book.genre.split(QStringLiteral(", "), Qt::SkipEmptyParts)
        : book.genres;
    const QString author = book.authors.isEmpty() ? book.author : authors.join(QStringLiteral(", "));
    const QString genre = book.genres.isEmpty() ? book.genre : genres.join(QStringLiteral(", "));
    const QString titleKey = searchKey(book.title);
    const QString authorKey = searchKey(author);
    const auto nullIfEmpty = [](const QString &value) { return value.isEmpty() ? nullString() : QVariant(value); };
    // When the book appeared in the library: catalog date, else the first time this DB saw it.
    QString addedDate = book.libDate;
    if (addedDate.isEmpty()) {
        addedDate = !previousAddedDate.isEmpty() ? previousAddedDate
                    : !book.addedDate.isEmpty() ? book.addedDate
                                                : QDate::currentDate().toString(Qt::ISODate);
    }

    insert.addBindValue(book.title);
    insert.addBindValue(author);
    insert.addBindValue(genre);
    insert.addBindValue(book.series);
    insert.addBindValue(book.yearOfPublication);
    insert.addBindValue(yearAdded);
    insert.addBindValue(book.language);
    insert.addBindValue(storedPath);
    // '' (never NULL) for plain files: NULLs would defeat UNIQUE(archive_path, entry_path)
    // and the schema contract (docs/schema.md).
    insert.addBindValue(entryPath);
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
    insert.addBindValue(book.format.isEmpty() ? QStringLiteral("fb2") : book.format);
    insert.addBindValue(book.bookKey);
    insert.addBindValue(addedDate);
    insert.addBindValue(book.libRate > 0 ? QVariant(book.libRate) : QVariant(QMetaType(QMetaType::Int)));
    insert.addBindValue(book.pageCount > 0 ? QVariant(book.pageCount) : QVariant(QMetaType(QMetaType::Int)));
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

    setLibraryRootFromPath(libraryPath);

    // Year/date a book was first added survives a rescan of its (changed) archive.
    QHash<QString, int> previousYearAdded;
    QHash<QString, QString> previousAddedDate;
    if (!m_batchFullRebuild) {
        QStringList paths{file.absolutePath, resolveLibraryPath(libraryPath, file.pathToArchive)};
        paths.removeAll(QString());
        for (QString &path : paths) {
            path = storedArchivePath(path);
        }
        // Rows written before v4 (or outside the root) may still hold the absolute path.
        paths << file.absolutePath;
        paths.removeAll(QString());
        paths.removeDuplicates();

        QSqlQuery selectYears(m_database);
        selectYears.prepare(QStringLiteral("SELECT entry_path, year_added_to_library, added_date FROM books "
                                           "WHERE archive_path = ?"));
        QSqlQuery deleteBooks(m_database);
        deleteBooks.prepare(QStringLiteral("DELETE FROM books WHERE archive_path = ?"));
        for (const QString &path : paths) {
            selectYears.addBindValue(path);
            if (!selectYears.exec()) {
                setError(errorMessage, selectYears.lastError().text());
                return false;
            }
            while (selectYears.next()) {
                const QString key = bookKey(file.absolutePath, selectYears.value(0).toString());
                const int year = selectYears.value(1).toInt();
                if (year > 0) {
                    previousYearAdded.insert(key, year);
                }
                if (!selectYears.value(2).toString().isEmpty()) {
                    previousAddedDate.insert(key, selectYears.value(2).toString());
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
        const QString key = bookKey(book.archivePath, book.entryPath);
        const int yearAdded = previousYearAdded.value(key, book.yearAddedToLibrary);
        if (!insertBook(book, yearAdded, previousAddedDate.value(key), errorMessage)) {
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
    setLibraryRootFromPath(libraryPath);
    for (const QString &relativePath : relativePaths) {
        const QString absolute = resolveLibraryPath(libraryPath, relativePath);
        QStringList stored{storedArchivePath(absolute), absolute};
        stored.removeDuplicates();
        for (const QString &path : stored) {
            deleteBooks.addBindValue(path);
            if (!deleteBooks.exec()) {
                setError(errorMessage, deleteBooks.lastError().text());
                return false;
            }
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
    // The batch may have pointed the DB at another library folder; that rolled back too.
    m_libraryRoot = QDir::cleanPath(databaseSetting(QStringLiteral("absoluteLibraryPath")));
    if (m_libraryRoot == QStringLiteral(".")) {
        m_libraryRoot.clear();
    }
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
            const QString relativePath = libraryDir.relativeFilePath(absoluteArchivePath(query.value(0).toString()));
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
                                        QString *errorMessage,
                                        QVector<QVariantList> *sortKeys) const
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
    const auto addDateBound = [&](const char *op, const QString &date) {
        // Same no-op test as addBound: a bound that excludes nothing would make SQLite
        // choose the date index and sort every row.
        const bool lower = op[0] == '>';
        QSqlQuery range(m_database);
        if (range.exec(QStringLiteral("SELECT (SELECT %1(added_date) FROM books), "
                                      "EXISTS(SELECT 1 FROM books WHERE added_date IS NULL)")
                           .arg(lower ? QStringLiteral("MIN") : QStringLiteral("MAX")))
            && range.next() && !range.value(0).isNull() && !range.value(1).toBool()) {
            const QString edge = range.value(0).toString();
            if (lower ? date <= edge : date >= edge) {
                return;
            }
        }
        conditions << QStringLiteral("added_date %1 ?").arg(QLatin1String(op));
        values << date;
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
    // A language code also finds its other spellings ("es": sp, spa…; "sp" finds "es" books too).
    const QString languageKey = searchKey(filter.language.trimmed());
    const QString languageCode = LanguageCodes::canonical(languageKey);
    const QStringList languageAliases = LanguageCodes::aliases(languageCode);
    if (languageAliases.isEmpty()) {
        addContains("language_lc", filter.language, false);
    } else {
        QStringList placeholders;
        values << escapeLike(languageCode);
        for (const QString &alias : languageAliases) {
            placeholders << QStringLiteral("?");
            values << alias;
        }
        conditions << QStringLiteral("(language_lc LIKE ? ESCAPE '\\' OR language_lc IN (%1))").arg(placeholders.join(QLatin1Char(',')));
    }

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
    // "Added" years filter the date the book appeared in the library (added_date).
    if (filter.addedYearFrom > 0) {
        addDateBound(">=", QStringLiteral("%1-01-01").arg(filter.addedYearFrom, 4, 10, QLatin1Char('0')));
    }
    if (filter.addedYearTo > 0) {
        addDateBound("<=", QStringLiteral("%1-12-31").arg(filter.addedYearTo, 4, 10, QLatin1Char('0')));
    }
    if (!filter.addedSince.isEmpty()) {
        addDateBound(">=", filter.addedSince);
    }

    // "Search everything": every word must occur in title, author or series.
    {
        QStringList ftsWords;
        for (const QString &word : searchKey(filter.anyText).split(QRegularExpression(QStringLiteral("\\s+")),
                                                                   Qt::SkipEmptyParts)) {
            if (ftsUsable && word.size() >= kMinFtsNeedle) {
                QString quoted = word;
                quoted.replace(QLatin1Char('"'), QStringLiteral("\"\""));
                ftsWords << QLatin1Char('"') + quoted + QLatin1Char('"');
            } else {
                conditions << QStringLiteral("(title_lc LIKE ? ESCAPE '\\' OR author_lc LIKE ? ESCAPE '\\' "
                                             "OR series_lc LIKE ? ESCAPE '\\')");
                values << escapeLike(word) << escapeLike(word) << escapeLike(word);
            }
        }
        if (!ftsWords.isEmpty()) {
            conditions << QStringLiteral("id IN (SELECT rowid FROM books_fts WHERE books_fts MATCH ?)");
            values << ftsWords.join(QStringLiteral(" AND "));
        }
    }
    // Annotation / keywords: no index (rarely used, long text); fold() is Unicode-aware.
    // Without fold() (Qt's private SQLite) these two are checked in C++ on the result rows.
    const QString annotationKey = m_hasFold ? QString() : searchKey(filter.annotation.trimmed());
    const QString keywordsKey = m_hasFold ? QString() : searchKey(filter.keywords.trimmed());
    const auto addFolded = [&](const char *column, const QString &needle) {
        const QString key = searchKey(needle.trimmed());
        if (!key.isEmpty() && m_hasFold) {
            conditions << QStringLiteral("fold(%1) LIKE ? ESCAPE '\\'").arg(QLatin1String(column));
            values << escapeLike(key);
        }
    };
    addFolded("annotation", filter.annotation);
    addFolded("keywords", filter.keywords);
    if (!filter.format.isEmpty()) {
        // A multi-format book matches when any of its files has the format.
        conditions << QStringLiteral("(format = ? OR (formats IS NOT NULL AND ',' || formats || ',' LIKE ?))");
        values << filter.format << QStringLiteral("%,") + filter.format + QStringLiteral(",%");
    }
    if (!filter.folder.isEmpty()) {
        // archive_path is relative to the library root: a range on the UNIQUE(archive_path, …) index.
        QString prefix = QDir::cleanPath(filter.folder);
        if (!m_libraryRoot.isEmpty() && QDir::isAbsolutePath(prefix)) {
            prefix = storedArchivePath(prefix);
        }
        conditions << QStringLiteral("archive_path >= ? AND archive_path < ?");
        values << prefix + QLatin1Char('/') << prefix + QLatin1Char('0');  // '0' follows '/'
    }
    if (filter.libRateMin > 0) {
        conditions << QStringLiteral("lib_rate >= ?");
        values << filter.libRateMin;
    }
    if (filter.userRatingMin > 0) {
        conditions << QStringLiteral("book_key IN (SELECT book_key FROM user_books WHERE rating >= ?)");
        values << filter.userRatingMin;
    }
    if (filter.readState == 1) {
        conditions << QStringLiteral("book_key IN (SELECT book_key FROM user_books WHERE read = 1)");
    } else if (filter.readState == 2) {
        conditions << QStringLiteral("book_key NOT IN (SELECT book_key FROM user_books WHERE read = 1)");
    } else if (filter.readState == 3) {
        conditions << QStringLiteral("book_key IN (SELECT book_key FROM user_books WHERE opened_at IS NOT NULL)");
    }
    if (filter.groupId > 0) {
        conditions << QStringLiteral("book_key IN (SELECT book_key FROM user_group_books WHERE group_id = ?)");
        values << filter.groupId;
    }

    const QString direction = order == Qt::DescendingOrder ? QStringLiteral(" DESC") : QStringLiteral(" ASC");
    QStringList orderBy;
    for (const QString &term : orderByTerms(sortColumn)) {
        orderBy << term + direction;
    }
    orderBy << QStringLiteral("id") + direction;

    const bool postFilter = !annotationKey.isEmpty() || !keywordsKey.isEmpty();
    const QStringList keyTerms = sortKeys ? orderByTerms(sortColumn) : QStringList();
    QString sql = QStringLiteral("SELECT id, %1").arg(postFilter ? QStringLiteral("annotation, keywords")
                                                                 : QStringLiteral("NULL, NULL"));
    for (const QString &term : keyTerms) {
        sql += QStringLiteral(", ") + term;
    }
    sql += QStringLiteral(" FROM books");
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
    {
        // Other formats of a multi-format book are always hidden (the primary row lists them).
        QSqlQuery duplicates(m_database);
        duplicates.setForwardOnly(true);
        if (duplicates.exec(filter.hideDuplicates
                                ? QStringLiteral("SELECT id FROM books WHERE duplicate_of IS NOT NULL "
                                                 "UNION ALL SELECT id FROM books WHERE format_of IS NOT NULL")
                                : QStringLiteral("SELECT id FROM books WHERE format_of IS NOT NULL"))) {
            while (duplicates.next()) {
                hidden.insert(duplicates.value(0).toInt());
            }
        }
    }
    while (query.next()) {
        const int id = query.value(0).toInt();
        if (postFilter
            && ((!annotationKey.isEmpty() && !searchKey(query.value(1).toString()).contains(annotationKey))
                || (!keywordsKey.isEmpty() && !searchKey(query.value(2).toString()).contains(keywordsKey)))) {
            continue;
        }
        if ((filter.onlyIds && !filter.onlyIds->contains(id)) || (filter.excludeIds && filter.excludeIds->contains(id))) {
            continue;
        }
        if (hidden.isEmpty() || !hidden.contains(id)) {
            ids.push_back(id);
            if (sortKeys) {
                QVariantList key;
                key.reserve(keyTerms.size());
                for (int i = 0; i < keyTerms.size(); ++i) {
                    key << query.value(3 + i);
                }
                sortKeys->push_back(std::move(key));
            }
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
        query.prepare(QStringLiteral("SELECT %1 FROM books b LEFT JOIN user_books ub ON ub.book_key = b.book_key "
                                     "WHERE b.id IN (%2)")
                          .arg(QLatin1String(kBookColumns), placeholders.join(QLatin1Char(','))));
        for (qsizetype i = 0; i < count; ++i) {
            query.addBindValue(ids.at(start + i));
        }
        if (!query.exec()) {
            setError(errorMessage, query.lastError().text());
            return books;
        }
        while (query.next()) {
            BookRecord record = readBookRow(query);
            record.archivePath = absoluteArchivePath(record.archivePath);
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

QList<QPair<QString, int>> BookDatabase::languageCounts() const
{
    QList<QPair<QString, int>> result;
    if (!isOpen()) {
        return result;
    }
    QSqlQuery query(m_database);
    query.setForwardOnly(true);
    if (query.exec(QStringLiteral("SELECT language_lc, COUNT(*) AS n FROM books WHERE language_lc <> '' "
                                  "GROUP BY language_lc ORDER BY n DESC"))) {
        while (query.next()) {
            result << qMakePair(query.value(0).toString(), query.value(1).toInt());
        }
    }
    return result;
}

QHash<QString, int> BookDatabase::genreGroupCounts(const std::function<QString(const QString &)> &groupOf) const
{
    QHash<QString, int> counts;
    if (!isOpen()) {
        return counts;
    }
    QSqlQuery query(m_database);
    query.setForwardOnly(true);
    // The primary key (book_id, genre) delivers rows grouped by book without sorting.
    if (!query.exec(QStringLiteral("SELECT book_id, genre FROM book_genres ORDER BY book_id"))) {
        return counts;
    }
    QHash<QString, QString> groupCache;
    QSet<QString> groupsOfBook;
    int currentBook = -1;
    const auto flush = [&]() {
        for (const QString &group : std::as_const(groupsOfBook)) {
            ++counts[group];
        }
        groupsOfBook.clear();
    };
    while (query.next()) {
        const int book = query.value(0).toInt();
        if (book != currentBook) {
            flush();
            currentBook = book;
        }
        const QString genre = query.value(1).toString();
        auto cached = groupCache.constFind(genre);
        if (cached == groupCache.constEnd()) {
            cached = groupCache.insert(genre, groupOf(genre));
        }
        groupsOfBook.insert(*cached);
    }
    flush();
    return counts;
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
            result[absoluteArchivePath(query.value(0).toString())].insert(query.value(1).toString());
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

// ---- v4: functions, paths, user data, edits ----------------------------------------------

namespace {

#ifdef LIBKEEPER_SQLITE_FUNCTIONS
void sqliteFold(sqlite3_context *context, int argc, sqlite3_value **argv)
{
    if (argc != 1 || sqlite3_value_type(argv[0]) == SQLITE_NULL) {
        sqlite3_result_null(context);
        return;
    }
    const auto *text = reinterpret_cast<const char *>(sqlite3_value_text(argv[0]));
    const QByteArray folded = BookDatabase::searchKey(QString::fromUtf8(text, sqlite3_value_bytes(argv[0]))).toUtf8();
    sqlite3_result_text(context, folded.constData(), int(folded.size()), SQLITE_TRANSIENT);
}
#endif

QString nowIso()
{
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

QStringList splitList(const QString &value)
{
    return value.isEmpty() ? QStringList() : value.split(kKeySeparator, Qt::SkipEmptyParts);
}

QVariant optionalText(const std::optional<QString> &value)
{
    return value ? QVariant(*value) : QVariant(QMetaType(QMetaType::QString));
}

QVariant optionalList(const std::optional<QStringList> &value)
{
    return value ? QVariant(value->join(kKeySeparator)) : QVariant(QMetaType(QMetaType::QString));
}

QVariant optionalInt(const std::optional<int> &value)
{
    return value ? QVariant(*value) : QVariant(QMetaType(QMetaType::Int));
}

// Fields of `over` win; unset fields keep `base`.
BookEdit mergeEdits(const BookEdit &base, const BookEdit &over)
{
    BookEdit result = base;
    if (over.title) result.title = over.title;
    if (over.authors) result.authors = over.authors;
    if (over.genres) result.genres = over.genres;
    if (over.series) result.series = over.series;
    if (over.seriesNumber) result.seriesNumber = over.seriesNumber;
    if (over.language) result.language = over.language;
    if (over.year) result.year = over.year;
    return result;
}

void applyEdit(BookRecord &book, const BookEdit &edit)
{
    if (edit.title) book.title = *edit.title;
    if (edit.authors) {
        book.authors = *edit.authors;
        book.author = book.authors.join(QStringLiteral(", "));
    }
    if (edit.genres) {
        book.genres = *edit.genres;
        book.genre = book.genres.join(QStringLiteral(", "));
    }
    if (edit.series) book.series = *edit.series;
    if (edit.seriesNumber) book.seriesNumber = *edit.seriesNumber;
    if (edit.language) book.language = *edit.language;
    if (edit.year) book.yearOfPublication = *edit.year;
}

BookEdit readEditRow(const QSqlQuery &query, int firstColumn)
{
    BookEdit edit;
    const auto text = [&](int i) -> std::optional<QString> {
        return query.value(firstColumn + i).isNull() ? std::nullopt : std::optional<QString>(query.value(firstColumn + i).toString());
    };
    const auto list = [&](int i) -> std::optional<QStringList> {
        return query.value(firstColumn + i).isNull() ? std::nullopt
                                                     : std::optional<QStringList>(splitList(query.value(firstColumn + i).toString()));
    };
    const auto number = [&](int i) -> std::optional<int> {
        return query.value(firstColumn + i).isNull() ? std::nullopt : std::optional<int>(query.value(firstColumn + i).toInt());
    };
    edit.title = text(0);
    edit.authors = list(1);
    edit.genres = list(2);
    edit.series = text(3);
    edit.seriesNumber = number(4);
    edit.language = text(5);
    edit.year = number(6);
    return edit;
}

const char *kEditColumns = "title, authors, genres, series, series_number, language, year";

QJsonValue jsonOptional(const QVariant &value)
{
    if (value.isNull()) {
        return QJsonValue::Null;
    }
    return QJsonValue::fromVariant(value);
}

} // namespace

bool BookDatabase::registerFunctions()
{
#ifndef LIBKEEPER_SQLITE_FUNCTIONS
    return false;  // Qt's SQLite may be a private copy (Windows/macOS): never touch its handle
#else
    // The handle belongs to the SQLite inside Qt's QSQLITE plugin. Calling into it from our
    // libsqlite3 is only valid when both are the same library (Qt built with -system-sqlite,
    // as on Linux distributions); a different version means a different copy → don't.
    {
        QSqlQuery version(m_database);
        if (!version.exec(QStringLiteral("SELECT sqlite_source_id()")) || !version.next()
            || version.value(0).toString() != QString::fromLatin1(sqlite3_sourceid())) {
            return false;
        }
    }
    const QVariant handle = m_database.driver()->handle();
    if (!handle.isValid() || qstrcmp(handle.typeName(), "sqlite3*") != 0) {
        return false;
    }
    sqlite3 *db = *static_cast<sqlite3 *const *>(handle.data());
    return db && sqlite3_create_function_v2(db, "fold", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, nullptr,
                                            sqliteFold, nullptr, nullptr, nullptr) == SQLITE_OK;
#endif
}

QString BookDatabase::storedArchivePath(const QString &absolutePath) const
{
    if (m_libraryRoot.isEmpty() || absolutePath.isEmpty() || QDir::isRelativePath(absolutePath)) {
        return absolutePath;
    }
    const QString clean = QDir::cleanPath(absolutePath);
    const QString prefix = m_libraryRoot.endsWith(QLatin1Char('/')) ? m_libraryRoot : m_libraryRoot + QLatin1Char('/');
    return clean.startsWith(prefix) ? clean.mid(prefix.size()) : clean;
}

QString BookDatabase::absoluteArchivePath(const QString &storedPath) const
{
    if (m_libraryRoot.isEmpty() || storedPath.isEmpty() || !QDir::isRelativePath(storedPath)) {
        return storedPath;
    }
    return QDir::cleanPath(m_libraryRoot + QLatin1Char('/') + storedPath);
}

void BookDatabase::setLibraryRootFromPath(const QString &libraryPath)
{
    if (libraryPath.isEmpty()) {
        return;
    }
    const QString clean = QDir::cleanPath(libraryPath);
    if (clean != m_libraryRoot) {
        m_libraryRoot = clean;
        // Inside the batch transaction: a rollback restores the old root (rollbackBatch reloads it).
        setDatabaseSetting(QStringLiteral("absoluteLibraryPath"), clean, nullptr);
    }
}

QString BookDatabase::makeBookKey(const QString &libId, const QString &storedPath, const QString &entryPath) const
{
    if (!libId.isEmpty()) {
        return QStringLiteral("lib:") + libId;
    }
    return QStringLiteral("file:") + storedPath + kKeySeparator + entryPath;
}

bool BookDatabase::relocateLibrary(const QString &newRoot, QString *errorMessage, int sample)
{
    if (!isOpen() || m_inBatch) {
        setError(errorMessage, QStringLiteral("Database is not open or busy"));
        return false;
    }
    const QString root = QDir::cleanPath(newRoot);
    if (!QFileInfo(root).isDir()) {
        setError(errorMessage, QStringLiteral("%1 is not a folder").arg(root));
        return false;
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT DISTINCT archive_path FROM books ORDER BY random() LIMIT ?"));
    query.addBindValue(sample);
    int checked = 0;
    int found = 0;
    if (query.exec()) {
        while (query.next()) {
            const QString stored = query.value(0).toString();
            if (!QDir::isRelativePath(stored)) {
                continue;  // outside the old root: not affected by the move
            }
            ++checked;
            if (QFileInfo::exists(root + QLatin1Char('/') + stored)) {
                ++found;
            }
        }
    }
    if (checked > 0 && found * 10 < checked * 9) {
        setError(errorMessage, QStringLiteral("Only %1 of %2 sampled books exist under %3").arg(found).arg(checked).arg(root));
        return false;
    }
    if (!setDatabaseSetting(QStringLiteral("absoluteLibraryPath"), root, errorMessage)) {
        return false;
    }
    m_libraryRoot = root;
    return true;
}

void BookDatabase::loadAliasesAndEdits()
{
    m_authorAliases.clear();
    m_seriesAliases.clear();
    m_edits.clear();
    QSqlQuery query(m_database);
    if (query.exec(QStringLiteral("SELECT from_lc, to_name FROM author_aliases"))) {
        while (query.next()) {
            m_authorAliases.insert(query.value(0).toString(), query.value(1).toString());
        }
    }
    if (query.exec(QStringLiteral("SELECT from_lc, to_name FROM series_aliases"))) {
        while (query.next()) {
            m_seriesAliases.insert(query.value(0).toString(), query.value(1).toString());
        }
    }
    if (query.exec(QStringLiteral("SELECT book_key, %1 FROM user_edits").arg(QLatin1String(kEditColumns)))) {
        while (query.next()) {
            m_edits.insert(query.value(0).toString(), readEditRow(query, 1));
        }
    }
}

void BookDatabase::applyAliasesAndEdits(BookRecord &book) const
{
    if (!m_authorAliases.isEmpty()) {
        QStringList authors = book.authors.isEmpty() ? book.author.split(QStringLiteral(", "), Qt::SkipEmptyParts)
                                                     : book.authors;
        bool changed = false;
        QStringList result;
        for (const QString &name : authors) {
            const auto alias = m_authorAliases.constFind(searchKey(name.trimmed()));
            const QString mapped = alias != m_authorAliases.constEnd() ? *alias : name.trimmed();
            changed = changed || mapped != name;
            if (!result.contains(mapped)) {
                result << mapped;
            } else {
                changed = true;
            }
        }
        if (changed) {
            book.authors = result;
            book.author = result.join(QStringLiteral(", "));
        }
    }
    if (!book.series.isEmpty()) {
        const auto alias = m_seriesAliases.constFind(searchKey(book.series));
        if (alias != m_seriesAliases.constEnd()) {
            book.series = *alias;
        }
    }
    const auto edit = m_edits.constFind(book.bookKey);
    if (edit != m_edits.constEnd()) {
        applyEdit(book, *edit);
    }
}

bool BookDatabase::rewriteBookRow(int bookId, const BookRecord &values, QString *errorMessage)
{
    const QStringList authors = values.authors.isEmpty() ? values.author.split(QStringLiteral(", "), Qt::SkipEmptyParts)
                                                         : values.authors;
    const QStringList genres = values.genres.isEmpty() ? values.genre.split(QStringLiteral(", "), Qt::SkipEmptyParts)
                                                       : values.genres;
    const QString author = authors.join(QStringLiteral(", "));
    const QString genre = genres.join(QStringLiteral(", "));
    QSqlQuery update(m_database);
    update.prepare(QStringLiteral(
        "UPDATE books SET title = ?, author = ?, genre = ?, series = ?, series_number = ?, language = ?, "
        "year_of_publication = ?, title_lc = ?, author_lc = ?, genre_lc = ?, language_lc = ?, series_lc = ? "
        "WHERE id = ?"));
    update.addBindValue(values.title);
    update.addBindValue(author);
    update.addBindValue(genre);
    update.addBindValue(values.series);
    update.addBindValue(values.seriesNumber);
    update.addBindValue(values.language);
    update.addBindValue(values.yearOfPublication);
    update.addBindValue(searchKey(values.title));
    update.addBindValue(searchKey(author));
    update.addBindValue(searchKey(genre));
    update.addBindValue(searchKey(values.language));
    update.addBindValue(searchKey(values.series));
    update.addBindValue(bookId);
    if (!update.exec()) {
        setError(errorMessage, update.lastError().text());
        return false;
    }
    QSqlQuery remove(m_database);
    remove.prepare(QStringLiteral("DELETE FROM book_authors WHERE book_id = ?"));
    remove.addBindValue(bookId);
    remove.exec();
    remove.prepare(QStringLiteral("DELETE FROM book_genres WHERE book_id = ?"));
    remove.addBindValue(bookId);
    remove.exec();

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
        linkAuthor.exec();
    }
    QSqlQuery linkGenre(m_database);
    linkGenre.prepare(QStringLiteral("INSERT OR IGNORE INTO book_genres (book_id, genre) VALUES (?, ?)"));
    for (const QString &code : genres) {
        linkGenre.addBindValue(bookId);
        linkGenre.addBindValue(code.trimmed());
        linkGenre.exec();
    }
    return true;
}

// ---- user data ---------------------------------------------------------------------------

BookUserData BookDatabase::userData(const QString &bookKey) const
{
    BookUserData data;
    if (!isOpen() || bookKey.isEmpty()) {
        return data;
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT rating, read, read_date, review, opened_at, open_count "
                                 "FROM user_books WHERE book_key = ?"));
    query.addBindValue(bookKey);
    if (query.exec() && query.next()) {
        data.rating = query.value(0).toInt();
        data.read = query.value(1).toInt() != 0;
        data.readDate = query.value(2).toString();
        data.review = query.value(3).toString();
        data.openedAt = query.value(4).toString();
        data.openCount = query.value(5).toInt();
    }
    query.prepare(QStringLiteral("SELECT group_id FROM user_group_books WHERE book_key = ? ORDER BY group_id"));
    query.addBindValue(bookKey);
    if (query.exec()) {
        while (query.next()) {
            data.groupIds << query.value(0).toInt();
        }
    }
    return data;
}

namespace {
// Upserts one user_books column for many keys, then drops rows that became empty.
bool upsertUserColumn(QSqlDatabase &db, const QStringList &keys, const QString &assignments,
                      const QVariantList &values, QString *errorMessage)
{
    if (!db.transaction()) {
        setError(errorMessage, db.lastError().text());
        return false;
    }
    QSqlQuery query(db);
    query.prepare(QStringLiteral("INSERT INTO user_books (book_key, updated_at) VALUES (?, ?) "
                                 "ON CONFLICT(book_key) DO NOTHING"));
    QSqlQuery update(db);
    update.prepare(QStringLiteral("UPDATE user_books SET %1, updated_at = ? WHERE book_key = ?").arg(assignments));
    const QString now = nowIso();
    for (const QString &key : keys) {
        query.addBindValue(key);
        query.addBindValue(now);
        if (!query.exec()) {
            setError(errorMessage, query.lastError().text());
            db.rollback();
            return false;
        }
        for (const QVariant &value : values) {
            update.addBindValue(value);
        }
        update.addBindValue(now);
        update.addBindValue(key);
        if (!update.exec()) {
            setError(errorMessage, update.lastError().text());
            db.rollback();
            return false;
        }
    }
    QSqlQuery(db).exec(QStringLiteral("DELETE FROM user_books WHERE rating = 0 AND read = 0 "
                                      "AND (review IS NULL OR review = '') AND opened_at IS NULL"));
    return db.commit();
}
} // namespace

bool BookDatabase::setRating(const QStringList &bookKeys, int rating, QString *errorMessage)
{
    return upsertUserColumn(m_database, bookKeys, QStringLiteral("rating = ?"), {qBound(0, rating, 5)}, errorMessage);
}

bool BookDatabase::markOpened(const QStringList &bookKeys, QString *errorMessage)
{
    return upsertUserColumn(m_database, bookKeys, QStringLiteral("opened_at = ?, open_count = open_count + 1"),
                            {nowIso()}, errorMessage);
}

bool BookDatabase::clearOpened(const QStringList &bookKeys, QString *errorMessage)
{
    return upsertUserColumn(m_database, bookKeys, QStringLiteral("opened_at = ?, open_count = 0"),
                            {QVariant(QMetaType(QMetaType::QString))}, errorMessage);
}

bool BookDatabase::setRead(const QStringList &bookKeys, bool read, QString *errorMessage)
{
    return upsertUserColumn(m_database, bookKeys, QStringLiteral("read = ?, read_date = ?"),
                            {read ? 1 : 0, read ? QVariant(QDate::currentDate().toString(Qt::ISODate))
                                                : QVariant(QMetaType(QMetaType::QString))},
                            errorMessage);
}

bool BookDatabase::setReview(const QString &bookKey, const QString &review, QString *errorMessage)
{
    return upsertUserColumn(m_database, {bookKey}, QStringLiteral("review = ?"),
                            {review.trimmed().isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(review)},
                            errorMessage);
}

QList<UserGroup> BookDatabase::groups() const
{
    QList<UserGroup> result;
    if (!isOpen()) {
        return result;
    }
    QSqlQuery query(m_database);
    if (query.exec(QStringLiteral("SELECT g.id, g.name, g.builtin, "
                                  "(SELECT COUNT(*) FROM user_group_books m WHERE m.group_id = g.id) "
                                  "FROM user_groups g ORDER BY g.builtin DESC, g.name"))) {
        while (query.next()) {
            result << UserGroup{query.value(0).toInt(), query.value(1).toString(), query.value(2).toInt() != 0,
                                query.value(3).toInt()};
        }
    }
    return result;
}

int BookDatabase::createGroup(const QString &name, QString *errorMessage)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT INTO user_groups (name) VALUES (?)"));
    query.addBindValue(name.trimmed());
    if (name.trimmed().isEmpty() || !query.exec()) {
        setError(errorMessage, name.trimmed().isEmpty() ? QStringLiteral("Empty name") : query.lastError().text());
        return -1;
    }
    return query.lastInsertId().toInt();
}

bool BookDatabase::renameGroup(int groupId, const QString &name, QString *errorMessage)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("UPDATE user_groups SET name = ? WHERE id = ?"));
    query.addBindValue(name.trimmed());
    query.addBindValue(groupId);
    if (name.trimmed().isEmpty() || !query.exec()) {
        setError(errorMessage, name.trimmed().isEmpty() ? QStringLiteral("Empty name") : query.lastError().text());
        return false;
    }
    return true;
}

bool BookDatabase::deleteGroup(int groupId, QString *errorMessage)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM user_group_books WHERE group_id = ?"));
    query.addBindValue(groupId);
    if (!query.exec()) {
        setError(errorMessage, query.lastError().text());
        return false;
    }
    query.prepare(QStringLiteral("DELETE FROM user_groups WHERE id = ? AND builtin = 0"));
    query.addBindValue(groupId);
    if (!query.exec()) {
        setError(errorMessage, query.lastError().text());
        return false;
    }
    return true;
}

bool BookDatabase::addToGroup(int groupId, const QStringList &bookKeys, QString *errorMessage)
{
    if (!m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT OR IGNORE INTO user_group_books (group_id, book_key, added_at) VALUES (?, ?, ?)"));
    const QString now = nowIso();
    for (const QString &key : bookKeys) {
        query.addBindValue(groupId);
        query.addBindValue(key);
        query.addBindValue(now);
        if (!query.exec()) {
            setError(errorMessage, query.lastError().text());
            m_database.rollback();
            return false;
        }
    }
    return m_database.commit();
}

bool BookDatabase::removeFromGroup(int groupId, const QStringList &bookKeys, QString *errorMessage)
{
    if (!m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM user_group_books WHERE group_id = ? AND book_key = ?"));
    for (const QString &key : bookKeys) {
        query.addBindValue(groupId);
        query.addBindValue(key);
        if (!query.exec()) {
            setError(errorMessage, query.lastError().text());
            m_database.rollback();
            return false;
        }
    }
    return m_database.commit();
}

// ---- metadata corrections ------------------------------------------------------------------

bool BookDatabase::editBooks(const QVector<int> &bookIds, const BookEdit &edit, QString *errorMessage)
{
    if (!isOpen() || m_inBatch) {
        setError(errorMessage, QStringLiteral("Database is not open or busy"));
        return false;
    }
    if (edit.isEmpty() || bookIds.isEmpty()) {
        return true;
    }
    const QHash<int, BookRecord> books = loadBooksByIds(bookIds, errorMessage);
    if (!m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    loadAliasesAndEdits();
    QSqlQuery store(m_database);
    store.prepare(QStringLiteral("INSERT OR REPLACE INTO user_edits (book_key, %1, updated_at) "
                                 "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)").arg(QLatin1String(kEditColumns)));
    for (auto it = books.cbegin(); it != books.cend(); ++it) {
        BookRecord record = it.value();
        const BookEdit merged = mergeEdits(m_edits.value(record.bookKey), edit);
        store.addBindValue(record.bookKey);
        store.addBindValue(optionalText(merged.title));
        store.addBindValue(optionalList(merged.authors));
        store.addBindValue(optionalList(merged.genres));
        store.addBindValue(optionalText(merged.series));
        store.addBindValue(optionalInt(merged.seriesNumber));
        store.addBindValue(optionalText(merged.language));
        store.addBindValue(optionalInt(merged.year));
        store.addBindValue(nowIso());
        if (!store.exec()) {
            setError(errorMessage, store.lastError().text());
            m_database.rollback();
            return false;
        }
        applyEdit(record, edit);
        if (!rewriteBookRow(it.key(), record, errorMessage)) {
            m_database.rollback();
            return false;
        }
    }
    if (!m_database.commit()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    m_authorIds.clear();
    return recomputeDuplicates(errorMessage, nullptr);
}

bool BookDatabase::clearEdits(const QVector<int> &bookIds, QString *errorMessage)
{
    if (!isOpen() || m_inBatch) {
        setError(errorMessage, QStringLiteral("Database is not open or busy"));
        return false;
    }
    const QHash<int, BookRecord> books = loadBooksByIds(bookIds, errorMessage);
    if (!m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    QSqlQuery remove(m_database);
    remove.prepare(QStringLiteral("DELETE FROM user_edits WHERE book_key = ?"));
    loadAliasesAndEdits();
    for (auto it = books.cbegin(); it != books.cend(); ++it) {
        remove.addBindValue(it.value().bookKey);
        remove.exec();
        m_edits.remove(it.value().bookKey);
        // Restore the values from the file (aliases still apply).
        QString readError;
        const QByteArray data = ArchiveScanner::readBook(it.value(), &readError);
        if (data.isEmpty()) {
            continue;  // restored by the next rescan of that archive
        }
        BookRecord original;
        if (it.value().format == QStringLiteral("epub")) {
            original.archivePath = it.value().archivePath;
            original.entryPath = it.value().entryPath;
            QString parseError;
            BookContent::parseEpub(data, &original, &parseError);
        } else {
            original = ArchiveScanner::parseFb2(data, it.value().archivePath, it.value().entryPath);
        }
        original.bookKey = it.value().bookKey;
        if (original.title.isEmpty()) {
            continue;
        }
        applyAliasesAndEdits(original);
        if (!rewriteBookRow(it.key(), original, errorMessage)) {
            m_database.rollback();
            return false;
        }
    }
    if (!m_database.commit()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    m_authorIds.clear();
    return recomputeDuplicates(errorMessage, nullptr);
}

bool BookDatabase::renameAuthor(const QString &from, const QString &to, int *changedBooks, QString *errorMessage)
{
    const QString fromKey = searchKey(from.trimmed());
    const QString target = to.trimmed();
    if (!isOpen() || m_inBatch || fromKey.isEmpty() || target.isEmpty()) {
        setError(errorMessage, QStringLiteral("Invalid rename"));
        return false;
    }
    QVector<int> ids;
    {
        QSqlQuery query(m_database);
        query.prepare(QStringLiteral("SELECT DISTINCT ba.book_id FROM book_authors ba JOIN authors a ON a.id = ba.author_id "
                                     "WHERE a.name_lc = ?"));
        query.addBindValue(fromKey);
        if (query.exec()) {
            while (query.next()) {
                ids << query.value(0).toInt();
            }
        }
    }
    const QHash<int, BookRecord> books = loadBooksByIds(ids, errorMessage);
    if (!m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    QSqlQuery alias(m_database);
    // Keep chains flat: anything that pointed at `from` now points at `to`.
    alias.prepare(QStringLiteral("UPDATE author_aliases SET to_name = ? WHERE lower(to_name) = lower(?)"));
    alias.addBindValue(target);
    alias.addBindValue(from.trimmed());
    alias.exec();
    if (fromKey != searchKey(target)) {
        alias.prepare(QStringLiteral("INSERT OR REPLACE INTO author_aliases (from_lc, to_name) VALUES (?, ?)"));
        alias.addBindValue(fromKey);
        alias.addBindValue(target);
    } else {
        // Only the spelling changes ("иванов" → "Иванов"): still record it.
        alias.prepare(QStringLiteral("INSERT OR REPLACE INTO author_aliases (from_lc, to_name) VALUES (?, ?)"));
        alias.addBindValue(fromKey);
        alias.addBindValue(target);
    }
    if (!alias.exec()) {
        setError(errorMessage, alias.lastError().text());
        m_database.rollback();
        return false;
    }
    loadAliasesAndEdits();
    int changed = 0;
    for (auto it = books.cbegin(); it != books.cend(); ++it) {
        BookRecord record = it.value();
        applyAliasesAndEdits(record);
        if (!rewriteBookRow(it.key(), record, errorMessage)) {
            m_database.rollback();
            return false;
        }
        ++changed;
    }
    QSqlQuery(m_database).exec(QStringLiteral("DELETE FROM authors WHERE id NOT IN (SELECT author_id FROM book_authors)"));
    if (!m_database.commit()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    m_authorIds.clear();
    if (changedBooks) {
        *changedBooks = changed;
    }
    return recomputeDuplicates(errorMessage, nullptr);
}

bool BookDatabase::renameSeries(const QString &from, const QString &to, int *changedBooks, QString *errorMessage)
{
    const QString fromKey = searchKey(from.trimmed());
    const QString target = to.trimmed();
    if (!isOpen() || m_inBatch || fromKey.isEmpty() || target.isEmpty()) {
        setError(errorMessage, QStringLiteral("Invalid rename"));
        return false;
    }
    if (!m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("UPDATE series_aliases SET to_name = ? WHERE lower(to_name) = lower(?)"));
    query.addBindValue(target);
    query.addBindValue(from.trimmed());
    query.exec();
    query.prepare(QStringLiteral("INSERT OR REPLACE INTO series_aliases (from_lc, to_name) VALUES (?, ?)"));
    query.addBindValue(fromKey);
    query.addBindValue(target);
    if (!query.exec()) {
        setError(errorMessage, query.lastError().text());
        m_database.rollback();
        return false;
    }
    query.prepare(QStringLiteral("UPDATE books SET series = ?, series_lc = ? WHERE series_lc = ?"));
    query.addBindValue(target);
    query.addBindValue(searchKey(target));
    query.addBindValue(fromKey);
    if (!query.exec()) {
        setError(errorMessage, query.lastError().text());
        m_database.rollback();
        return false;
    }
    if (changedBooks) {
        *changedBooks = query.numRowsAffected();
    }
    return m_database.commit();
}

QStringList BookDatabase::authorNames(const QString &contains, int limit) const
{
    QStringList names;
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT name FROM authors WHERE name_lc LIKE ? ESCAPE '\\' "
                                 "AND id IN (SELECT author_id FROM book_authors) ORDER BY name_lc LIMIT ?"));
    query.addBindValue(escapeLike(searchKey(contains.trimmed())));
    query.addBindValue(limit);
    if (query.exec()) {
        while (query.next()) {
            names << query.value(0).toString();
        }
    }
    return names;
}

QStringList BookDatabase::seriesNames(const QString &contains, int limit) const
{
    QStringList names;
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT series FROM books WHERE series_lc LIKE ? ESCAPE '\\' AND series <> '' "
                                 "GROUP BY series_lc ORDER BY series_lc LIMIT ?"));
    query.addBindValue(escapeLike(searchKey(contains.trimmed())));
    query.addBindValue(limit);
    if (query.exec()) {
        while (query.next()) {
            names << query.value(0).toString();
        }
    }
    return names;
}

// ---- catalog enrichment ----------------------------------------------------------------------

bool BookDatabase::applyCatalogMetadata(const QHash<QString, CatalogMeta> &meta, int *updated, QString *errorMessage)
{
    if (!isOpen() || m_inBatch) {
        setError(errorMessage, QStringLiteral("Database is not open or busy"));
        return false;
    }
    struct Row {
        int id;
        QString libId, date, keywords;
        int rate;
    };
    QVector<Row> rows;
    {
        QSqlQuery query(m_database);
        query.setForwardOnly(true);
        if (!query.exec(QStringLiteral("SELECT id, lib_id, lib_date, COALESCE(lib_rate, 0), keywords FROM books "
                                       "WHERE lib_id IS NOT NULL AND lib_id <> ''"))) {
            setError(errorMessage, query.lastError().text());
            return false;
        }
        while (query.next()) {
            rows.push_back({query.value(0).toInt(), query.value(1).toString(), query.value(2).toString(),
                            query.value(4).toString(), query.value(3).toInt()});
        }
    }
    if (!m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    QSqlQuery update(m_database);
    update.prepare(QStringLiteral("UPDATE books SET lib_date = ?, added_date = COALESCE(?, added_date), lib_rate = ?, "
                                  "keywords = ? WHERE id = ?"));
    int changed = 0;
    for (const Row &row : rows) {
        const auto it = meta.constFind(row.libId);
        if (it == meta.constEnd()) {
            continue;
        }
        const QString date = it->date.isEmpty() ? row.date : it->date;
        const QString keywords = row.keywords.isEmpty() ? it->keywords : row.keywords;
        if (date == row.date && it->rate == row.rate && keywords == row.keywords) {
            continue;
        }
        update.addBindValue(date.isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(date));
        update.addBindValue(date.isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(date));
        update.addBindValue(it->rate > 0 ? QVariant(it->rate) : QVariant(QMetaType(QMetaType::Int)));
        update.addBindValue(keywords.isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(keywords));
        update.addBindValue(row.id);
        if (!update.exec()) {
            setError(errorMessage, update.lastError().text());
            m_database.rollback();
            return false;
        }
        ++changed;
    }
    if (!m_database.commit()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    if (updated) {
        *updated = changed;
    }
    return true;
}

// ---- statistics ----------------------------------------------------------------------------

BookDatabase::Statistics BookDatabase::statistics() const
{
    Statistics stats;
    if (!isOpen()) {
        return stats;
    }
    QSqlQuery query(m_database);
    const auto scalar = [&](const QString &sql) -> qint64 {
        return query.exec(sql) && query.next() ? query.value(0).toLongLong() : 0;
    };
    stats.books = int(scalar(QStringLiteral("SELECT COUNT(*) FROM books")));
    stats.authors = int(scalar(QStringLiteral("SELECT COUNT(DISTINCT author_id) FROM book_authors")));
    stats.series = int(scalar(QStringLiteral("SELECT COUNT(DISTINCT series_lc) FROM books WHERE series_lc <> ''")));
    stats.genres = int(scalar(QStringLiteral("SELECT COUNT(DISTINCT genre) FROM book_genres")));
    stats.archives = int(scalar(QStringLiteral("SELECT COUNT(*) FROM scanned_archives")));
    stats.duplicates = int(scalar(QStringLiteral("SELECT COUNT(*) FROM books WHERE duplicate_of IS NOT NULL")));
    stats.epub = int(scalar(QStringLiteral("SELECT COUNT(*) FROM books WHERE format = 'epub'")));
    stats.read = int(scalar(QStringLiteral("SELECT COUNT(*) FROM user_books WHERE read = 1")));
    stats.rated = int(scalar(QStringLiteral("SELECT COUNT(*) FROM user_books WHERE rating > 0")));
    stats.inGroups = int(scalar(QStringLiteral("SELECT COUNT(DISTINCT book_key) FROM user_group_books")));
    stats.edited = int(scalar(QStringLiteral("SELECT COUNT(*) FROM user_edits")));
    stats.totalSize = scalar(QStringLiteral("SELECT COALESCE(SUM(book_size), 0) FROM books"));
    if (query.exec(QStringLiteral("SELECT COALESCE(NULLIF(language, ''), '?'), COUNT(*) AS n FROM books "
                                  "GROUP BY language_lc ORDER BY n DESC LIMIT 15"))) {
        while (query.next()) {
            stats.languages << qMakePair(query.value(0).toString(), query.value(1).toInt());
        }
    }
    if (query.exec(QStringLiteral("SELECT substr(added_date, 1, 4) AS y, COUNT(*) FROM books "
                                  "WHERE added_date IS NOT NULL GROUP BY y ORDER BY y"))) {
        while (query.next()) {
            stats.addedByYear << qMakePair(query.value(0).toString(), query.value(1).toInt());
        }
    }
    stats.lastScan = databaseSetting(QStringLiteral("lastScan"));
    return stats;
}

// ---- backup ----------------------------------------------------------------------------------

QJsonObject BookDatabase::exportUserData() const
{
    QJsonObject root;
    root.insert(QStringLiteral("format"), QStringLiteral("libkeeper-userdata"));
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("exported_at"), nowIso());
    if (!isOpen()) {
        return root;
    }
    QSqlQuery query(m_database);
    // Title/author make the file readable and allow matching by hand; import uses the key.
    QJsonArray books;
    if (query.exec(QStringLiteral("SELECT u.book_key, u.rating, u.read, u.read_date, u.review, u.updated_at, "
                                  "(SELECT title FROM books b WHERE b.book_key = u.book_key LIMIT 1), "
                                  "(SELECT author FROM books b WHERE b.book_key = u.book_key LIMIT 1), "
                                  "u.opened_at, u.open_count "
                                  "FROM user_books u ORDER BY u.book_key"))) {
        while (query.next()) {
            QJsonObject book;
            book.insert(QStringLiteral("key"), query.value(0).toString());
            book.insert(QStringLiteral("rating"), query.value(1).toInt());
            book.insert(QStringLiteral("read"), query.value(2).toInt() != 0);
            book.insert(QStringLiteral("read_date"), jsonOptional(query.value(3)));
            book.insert(QStringLiteral("review"), jsonOptional(query.value(4)));
            book.insert(QStringLiteral("updated_at"), query.value(5).toString());
            book.insert(QStringLiteral("title"), jsonOptional(query.value(6)));
            book.insert(QStringLiteral("author"), jsonOptional(query.value(7)));
            if (!query.value(8).isNull()) {
                book.insert(QStringLiteral("opened_at"), query.value(8).toString());
                book.insert(QStringLiteral("open_count"), query.value(9).toInt());
            }
            books.append(book);
        }
    }
    root.insert(QStringLiteral("books"), books);

    QJsonArray groupsJson;
    for (const UserGroup &group : groups()) {
        QJsonObject item;
        item.insert(QStringLiteral("name"), group.name);
        item.insert(QStringLiteral("builtin"), group.builtin);
        QJsonArray members;
        QSqlQuery membersQuery(m_database);
        membersQuery.prepare(QStringLiteral("SELECT book_key, added_at FROM user_group_books WHERE group_id = ? "
                                            "ORDER BY added_at"));
        membersQuery.addBindValue(group.id);
        if (membersQuery.exec()) {
            while (membersQuery.next()) {
                members.append(QJsonObject{{QStringLiteral("key"), membersQuery.value(0).toString()},
                                           {QStringLiteral("added_at"), membersQuery.value(1).toString()}});
            }
        }
        item.insert(QStringLiteral("books"), members);
        groupsJson.append(item);
    }
    root.insert(QStringLiteral("groups"), groupsJson);

    QJsonArray edits;
    if (query.exec(QStringLiteral("SELECT book_key, %1, updated_at FROM user_edits ORDER BY book_key")
                       .arg(QLatin1String(kEditColumns)))) {
        while (query.next()) {
            const BookEdit edit = readEditRow(query, 1);
            QJsonObject item;
            item.insert(QStringLiteral("key"), query.value(0).toString());
            if (edit.title) item.insert(QStringLiteral("title"), *edit.title);
            if (edit.authors) item.insert(QStringLiteral("authors"), QJsonArray::fromStringList(*edit.authors));
            if (edit.genres) item.insert(QStringLiteral("genres"), QJsonArray::fromStringList(*edit.genres));
            if (edit.series) item.insert(QStringLiteral("series"), *edit.series);
            if (edit.seriesNumber) item.insert(QStringLiteral("series_number"), *edit.seriesNumber);
            if (edit.language) item.insert(QStringLiteral("language"), *edit.language);
            if (edit.year) item.insert(QStringLiteral("year"), *edit.year);
            item.insert(QStringLiteral("updated_at"), query.value(8).toString());
            edits.append(item);
        }
    }
    root.insert(QStringLiteral("edits"), edits);

    for (const char *table : {"author_aliases", "series_aliases"}) {
        QJsonArray aliases;
        if (query.exec(QStringLiteral("SELECT from_lc, to_name FROM %1 ORDER BY from_lc").arg(QLatin1String(table)))) {
            while (query.next()) {
                aliases.append(QJsonObject{{QStringLiteral("from"), query.value(0).toString()},
                                           {QStringLiteral("to"), query.value(1).toString()}});
            }
        }
        root.insert(QLatin1String(table), aliases);
    }
    QJsonArray formatLinks;  // v5: combined / separated formats
    if (query.exec(QStringLiteral("SELECT book_key, group_key FROM format_links ORDER BY book_key"))) {
        while (query.next()) {
            formatLinks.append(QJsonObject{{QStringLiteral("book_key"), query.value(0).toString()},
                                           {QStringLiteral("group_key"), query.value(1).toString()}});
        }
    }
    root.insert(QStringLiteral("format_links"), formatLinks);
    return root;
}

bool BookDatabase::importUserData(const QJsonObject &data, QString *errorMessage)
{
    if (!isOpen() || m_inBatch) {
        setError(errorMessage, QStringLiteral("Database is not open or busy"));
        return false;
    }
    // "fb2lib-userdata": backups made before the rename to LibKeeper.
    const QString format = data.value(QStringLiteral("format")).toString();
    if ((format != QStringLiteral("libkeeper-userdata") && format != QStringLiteral("fb2lib-userdata"))
        || data.value(QStringLiteral("version")).toInt() != 1) {
        setError(errorMessage, QStringLiteral("Not a LibKeeper user data file (format/version)"));
        return false;
    }
    if (!m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    const auto fail = [&](const QSqlQuery &query) {
        setError(errorMessage, query.lastError().text());
        m_database.rollback();
        return false;
    };
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT OR REPLACE INTO user_books (book_key, rating, read, read_date, review, updated_at, "
                                 "opened_at, open_count) VALUES (?, ?, ?, ?, ?, ?, ?, ?)"));
    for (const QJsonValue &value : data.value(QStringLiteral("books")).toArray()) {
        const QJsonObject book = value.toObject();
        query.addBindValue(book.value(QStringLiteral("key")).toString());
        query.addBindValue(book.value(QStringLiteral("rating")).toInt());
        query.addBindValue(book.value(QStringLiteral("read")).toBool() ? 1 : 0);
        query.addBindValue(book.value(QStringLiteral("read_date")).isString()
                               ? QVariant(book.value(QStringLiteral("read_date")).toString())
                               : QVariant(QMetaType(QMetaType::QString)));
        query.addBindValue(book.value(QStringLiteral("review")).isString()
                               ? QVariant(book.value(QStringLiteral("review")).toString())
                               : QVariant(QMetaType(QMetaType::QString)));
        query.addBindValue(book.value(QStringLiteral("updated_at")).toString(nowIso()));
        query.addBindValue(book.value(QStringLiteral("opened_at")).isString()
                               ? QVariant(book.value(QStringLiteral("opened_at")).toString())
                               : QVariant(QMetaType(QMetaType::QString)));
        query.addBindValue(book.value(QStringLiteral("open_count")).toInt());
        if (!query.exec()) {
            return fail(query);
        }
    }
    for (const QJsonValue &value : data.value(QStringLiteral("groups")).toArray()) {
        const QJsonObject group = value.toObject();
        int groupId = 1;
        if (!group.value(QStringLiteral("builtin")).toBool()) {
            query.prepare(QStringLiteral("INSERT OR IGNORE INTO user_groups (name) VALUES (?)"));
            query.addBindValue(group.value(QStringLiteral("name")).toString());
            if (!query.exec()) {
                return fail(query);
            }
            query.prepare(QStringLiteral("SELECT id FROM user_groups WHERE name = ?"));
            query.addBindValue(group.value(QStringLiteral("name")).toString());
            if (!query.exec() || !query.next()) {
                return fail(query);
            }
            groupId = query.value(0).toInt();
        }
        query.prepare(QStringLiteral("INSERT OR IGNORE INTO user_group_books (group_id, book_key, added_at) VALUES (?, ?, ?)"));
        for (const QJsonValue &member : group.value(QStringLiteral("books")).toArray()) {
            query.addBindValue(groupId);
            query.addBindValue(member.toObject().value(QStringLiteral("key")).toString());
            query.addBindValue(member.toObject().value(QStringLiteral("added_at")).toString(nowIso()));
            if (!query.exec()) {
                return fail(query);
            }
        }
    }
    query.prepare(QStringLiteral("INSERT OR REPLACE INTO user_edits (book_key, %1, updated_at) "
                                 "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)").arg(QLatin1String(kEditColumns)));
    for (const QJsonValue &value : data.value(QStringLiteral("edits")).toArray()) {
        const QJsonObject edit = value.toObject();
        const auto text = [&](const char *name) {
            return edit.contains(QLatin1String(name)) ? QVariant(edit.value(QLatin1String(name)).toString())
                                                      : QVariant(QMetaType(QMetaType::QString));
        };
        const auto list = [&](const char *name) {
            if (!edit.contains(QLatin1String(name))) {
                return QVariant(QMetaType(QMetaType::QString));
            }
            QStringList items;
            for (const QJsonValue &item : edit.value(QLatin1String(name)).toArray()) {
                items << item.toString();
            }
            return QVariant(items.join(kKeySeparator));
        };
        const auto number = [&](const char *name) {
            return edit.contains(QLatin1String(name)) ? QVariant(edit.value(QLatin1String(name)).toInt())
                                                      : QVariant(QMetaType(QMetaType::Int));
        };
        query.addBindValue(edit.value(QStringLiteral("key")).toString());
        query.addBindValue(text("title"));
        query.addBindValue(list("authors"));
        query.addBindValue(list("genres"));
        query.addBindValue(text("series"));
        query.addBindValue(number("series_number"));
        query.addBindValue(text("language"));
        query.addBindValue(number("year"));
        query.addBindValue(edit.value(QStringLiteral("updated_at")).toString(nowIso()));
        if (!query.exec()) {
            return fail(query);
        }
    }
    for (const char *table : {"author_aliases", "series_aliases"}) {
        query.prepare(QStringLiteral("INSERT OR REPLACE INTO %1 (from_lc, to_name) VALUES (?, ?)").arg(QLatin1String(table)));
        for (const QJsonValue &value : data.value(QLatin1String(table)).toArray()) {
            query.addBindValue(value.toObject().value(QStringLiteral("from")).toString());
            query.addBindValue(value.toObject().value(QStringLiteral("to")).toString());
            if (!query.exec()) {
                return fail(query);
            }
        }
    }
    const QJsonArray formatLinks = data.value(QStringLiteral("format_links")).toArray();
    query.prepare(QStringLiteral("INSERT OR REPLACE INTO format_links (book_key, group_key) VALUES (?, ?)"));
    for (const QJsonValue &value : formatLinks) {
        query.addBindValue(value.toObject().value(QStringLiteral("book_key")).toString());
        query.addBindValue(value.toObject().value(QStringLiteral("group_key")).toString());
        if (!query.exec()) {
            return fail(query);
        }
    }

    // Apply the imported corrections to the rows that exist now.
    loadAliasesAndEdits();
    QVector<int> affected;
    {
        QSqlQuery select(m_database);
        select.setForwardOnly(true);
        if (select.exec(QStringLiteral(
                "SELECT id FROM books WHERE book_key IN (SELECT book_key FROM user_edits) "
                "UNION SELECT ba.book_id FROM book_authors ba JOIN authors a ON a.id = ba.author_id "
                "WHERE a.name_lc IN (SELECT from_lc FROM author_aliases) "
                "UNION SELECT id FROM books WHERE series_lc IN (SELECT from_lc FROM series_aliases)"))) {
            while (select.next()) {
                affected << select.value(0).toInt();
            }
        }
    }
    const QHash<int, BookRecord> books = loadBooksByIds(affected, errorMessage);
    for (auto it = books.cbegin(); it != books.cend(); ++it) {
        BookRecord record = it.value();
        applyAliasesAndEdits(record);
        if (!rewriteBookRow(it.key(), record, errorMessage)) {
            m_database.rollback();
            return false;
        }
    }
    QSqlQuery(m_database).exec(QStringLiteral("DELETE FROM authors WHERE id NOT IN (SELECT author_id FROM book_authors)"));
    if (!m_database.commit()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    m_authorIds.clear();
    return (affected.isEmpty() && formatLinks.isEmpty()) || recomputeDuplicates(errorMessage, nullptr);
}

// ---- formats of one book (v5) ------------------------------------------------------------------

QString BookDatabase::readSettingFromFile(const QString &databasePath, const QString &key)
{
    if (databasePath.isEmpty() || !QFileInfo::exists(databasePath)) {
        return QString();
    }
    QString value;
    const QString connection = QUuid::createUuid().toString(QUuid::WithoutBraces);
    {
        QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
        database.setDatabaseName(databasePath);
        database.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        if (database.open()) {
            QSqlQuery query(database);
            query.prepare(QStringLiteral("SELECT value FROM settings WHERE key = ?"));
            query.addBindValue(key);
            if (query.exec() && query.next()) {
                value = query.value(0).toString();
            }
        }
    }
    QSqlDatabase::removeDatabase(connection);
    return value;
}

QStringList BookDatabase::formatsInUse() const
{
    QStringList formats;
    QSqlQuery query(m_database);
    if (query.exec(QStringLiteral("SELECT DISTINCT format FROM books"))) {
        while (query.next()) {
            formats << query.value(0).toString();
        }
    }
    return formats;
}

QList<BookRecord> BookDatabase::formatSiblings(int bookId) const
{
    QList<BookRecord> result;
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT COALESCE(format_of, id) FROM books WHERE id = ?"));
    query.addBindValue(bookId);
    if (!query.exec() || !query.next()) {
        return result;
    }
    const int primary = query.value(0).toInt();
    QSqlQuery members(m_database);
    members.prepare(QStringLiteral("SELECT id FROM books WHERE id = ? OR format_of = ?"));
    members.addBindValue(primary);
    members.addBindValue(primary);
    QVector<int> ids;
    if (members.exec()) {
        while (members.next()) {
            ids << members.value(0).toInt();
        }
    }
    const QHash<int, BookRecord> records = loadBooksByIds(ids, nullptr);
    const QStringList preference = formatPreference();
    for (int id : std::as_const(ids)) {
        if (records.contains(id)) {
            result << records.value(id);
        }
    }
    std::sort(result.begin(), result.end(), [&](const BookRecord &a, const BookRecord &b) {
        if ((a.formatOf == 0) != (b.formatOf == 0)) {
            return a.formatOf == 0;  // the primary row first
        }
        const qsizetype ra = preference.indexOf(a.format), rb = preference.indexOf(b.format);
        return (ra < 0 ? 99 : ra) < (rb < 0 ? 99 : rb);
    });
    return result;
}

bool BookDatabase::setFormatLinks(const QVector<int> &bookIds, bool combine, QString *errorMessage)
{
    if (!isOpen() || m_inBatch) {
        setError(errorMessage, QStringLiteral("Database is not open or busy"));
        return false;
    }
    // Every file of the touched books, so "separate" also splits automatically grouped siblings.
    QStringList keys;
    for (int id : bookIds) {
        for (const BookRecord &book : formatSiblings(id)) {
            if (!keys.contains(book.bookKey)) {
                keys << book.bookKey;
            }
        }
    }
    if (keys.size() < (combine ? 2 : 1)) {
        return true;
    }
    if (!m_database.transaction()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    QSqlQuery upsert(m_database);
    upsert.prepare(QStringLiteral("INSERT INTO format_links (book_key, group_key) VALUES (?, ?) "
                                  "ON CONFLICT(book_key) DO UPDATE SET group_key = excluded.group_key"));
    for (const QString &key : std::as_const(keys)) {
        upsert.addBindValue(key);
        upsert.addBindValue(combine ? keys.first() : QString(QLatin1String("")));
        if (!upsert.exec()) {
            setError(errorMessage, upsert.lastError().text());
            m_database.rollback();
            return false;
        }
    }
    if (!m_database.commit()) {
        setError(errorMessage, m_database.lastError().text());
        return false;
    }
    return recomputeDuplicates(errorMessage, nullptr);
}

QList<QPair<QString, int>> BookDatabase::folderCounts() const
{
    // Folders of the library that hold books (Librusec: none, every archive is in the root).
    QHash<QString, int> counts;
    QSqlQuery query(m_database);
    query.setForwardOnly(true);
    if (query.exec(QStringLiteral("SELECT archive_path, COUNT(*) FROM books WHERE format_of IS NULL "
                                  "GROUP BY archive_path"))) {
        while (query.next()) {
            QString path = query.value(0).toString();
            if (QDir::isAbsolutePath(path)) {
                continue;  // outside the library folder
            }
            const int count = query.value(1).toInt();
            for (int slash = int(path.lastIndexOf(QLatin1Char('/'))); slash > 0;
                 slash = int(path.lastIndexOf(QLatin1Char('/')))) {
                path.truncate(slash);
                counts[path] += count;
            }
        }
    }
    QList<QPair<QString, int>> result;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        result.append({it.key(), it.value()});
    }
    std::sort(result.begin(), result.end(), [](const auto &a, const auto &b) {
        return QString::localeAwareCompare(a.first, b.first) < 0;
    });
    return result;
}

// ---- saved filters ---------------------------------------------------------------------------

QVariantMap BookFilter::toVariantMap() const
{
    QVariantMap map;
    const auto put = [&](const char *key, const QVariant &value, bool isSet) {
        if (isSet) {
            map.insert(QLatin1String(key), value);
        }
    };
    put("title", title, !title.isEmpty());
    put("author", author, !author.isEmpty());
    put("genre", genre, !genre.isEmpty());
    put("language", language, !language.isEmpty());
    put("series", series, !series.isEmpty());
    put("pubFrom", publicationYearFrom, publicationYearFrom > 0);
    put("pubTo", publicationYearTo, publicationYearTo > 0);
    put("addedFrom", addedYearFrom, addedYearFrom > 0);
    put("addedTo", addedYearTo, addedYearTo > 0);
    put("genreCodes", genreCodes, !genreCodes.isEmpty());
    put("hideDuplicates", hideDuplicates, hideDuplicates);
    put("anyText", anyText, !anyText.isEmpty());
    put("annotation", annotation, !annotation.isEmpty());
    put("keywords", keywords, !keywords.isEmpty());
    put("format", format, !format.isEmpty());
    put("addedSince", addedSince, !addedSince.isEmpty());
    put("libRateMin", libRateMin, libRateMin > 0);
    put("userRatingMin", userRatingMin, userRatingMin > 0);
    put("readState", readState, readState > 0);
    put("groupId", groupId, groupId > 0);
    put("groupName", groupName, !groupName.isEmpty());
    put("folder", folder, !folder.isEmpty());
    put("alsoIn", alsoInState, alsoInState > 0);
    put("fullText", fullText, !fullText.isEmpty());
    return map;
}

BookFilter BookFilter::fromVariantMap(const QVariantMap &map)
{
    BookFilter filter;
    filter.title = map.value(QStringLiteral("title")).toString();
    filter.author = map.value(QStringLiteral("author")).toString();
    filter.genre = map.value(QStringLiteral("genre")).toString();
    filter.language = map.value(QStringLiteral("language")).toString();
    filter.series = map.value(QStringLiteral("series")).toString();
    filter.publicationYearFrom = map.value(QStringLiteral("pubFrom")).toInt();
    filter.publicationYearTo = map.value(QStringLiteral("pubTo")).toInt();
    filter.addedYearFrom = map.value(QStringLiteral("addedFrom")).toInt();
    filter.addedYearTo = map.value(QStringLiteral("addedTo")).toInt();
    filter.genreCodes = map.value(QStringLiteral("genreCodes")).toStringList();
    filter.hideDuplicates = map.value(QStringLiteral("hideDuplicates")).toBool();
    filter.anyText = map.value(QStringLiteral("anyText")).toString();
    filter.annotation = map.value(QStringLiteral("annotation")).toString();
    filter.keywords = map.value(QStringLiteral("keywords")).toString();
    filter.format = map.value(QStringLiteral("format")).toString();
    filter.addedSince = map.value(QStringLiteral("addedSince")).toString();
    filter.libRateMin = map.value(QStringLiteral("libRateMin")).toInt();
    filter.userRatingMin = map.value(QStringLiteral("userRatingMin")).toInt();
    filter.readState = map.value(QStringLiteral("readState")).toInt();
    filter.groupId = map.value(QStringLiteral("groupId")).toInt();
    filter.groupName = map.value(QStringLiteral("groupName")).toString();
    filter.folder = map.value(QStringLiteral("folder")).toString();
    filter.alsoInState = map.value(QStringLiteral("alsoIn")).toInt();
    filter.fullText = map.value(QStringLiteral("fullText")).toString();
    return filter;
}
