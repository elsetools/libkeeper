#include "book_database.h"

#include <QDir>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QUuid>

BookDatabase::BookDatabase()
    : m_connectionName(QUuid::createUuid().toString(QUuid::WithoutBraces))
{
}

BookDatabase::~BookDatabase()
{
    if (m_database.isOpen()) {
        m_database.close();
    }
    m_database = QSqlDatabase();
    QSqlDatabase::removeDatabase(m_connectionName);
}

bool BookDatabase::open(const QString &databasePath, QString *errorMessage)
{
    if (m_database.isValid()) {
        if (m_database.isOpen()) {
            m_database.close();
        }
        m_database = QSqlDatabase();
    }

    if (QSqlDatabase::contains(m_connectionName)) {
        QSqlDatabase existing = QSqlDatabase::database(m_connectionName, false);
        if (existing.isValid() && existing.isOpen()) {
            existing.close();
        }
        QSqlDatabase::removeDatabase(m_connectionName);
    }

    m_database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);
    m_database.setDatabaseName(databasePath);

    if (!m_database.open()) {
        if (errorMessage) {
            *errorMessage = m_database.lastError().text();
        }
        return false;
    }

    m_databasePath = databasePath;
    if (!ensureSchema(errorMessage)) {
        return false;
    }

    return true;
}

bool BookDatabase::ensureSchema(QString *errorMessage)
{
    if (!m_database.isOpen()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Database is not open");
        }
        return false;
    }

    QSqlQuery query(m_database);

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

    auto addColumn = [this, errorMessage, &hasColumn](const QString &tableName, const QString &columnSql, const QString &columnName) {
        QSqlQuery addColumnQuery(m_database);
        if (hasColumn(tableName, columnName)) {
            return true;
        }

        if (!addColumnQuery.exec(QStringLiteral("ALTER TABLE %1 ADD COLUMN %2").arg(tableName, columnSql))) {
            if (errorMessage) {
                *errorMessage = addColumnQuery.lastError().text();
            }
            return false;
        }
        return true;
    };

    const QString createBooksSql =
        QStringLiteral("CREATE TABLE IF NOT EXISTS books ("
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
                       "UNIQUE(archive_path, entry_path)"
                       ")");
    if (!query.exec(createBooksSql)) {
        if (errorMessage) {
            *errorMessage = query.lastError().text();
        }
        return false;
    }

    if (!addColumn(QStringLiteral("books"), QStringLiteral("series TEXT"), QStringLiteral("series"))) {
        return false;
    }
    if (!addColumn(QStringLiteral("books"), QStringLiteral("year_of_publication INTEGER"), QStringLiteral("year_of_publication"))) {
        return false;
    }
    if (!addColumn(QStringLiteral("books"), QStringLiteral("year_added_to_library INTEGER"), QStringLiteral("year_added_to_library"))) {
        return false;
    }
    if (!addColumn(QStringLiteral("books"), QStringLiteral("language TEXT"), QStringLiteral("language"))) {
        return false;
    }
    if (!addColumn(QStringLiteral("books"), QStringLiteral("entry_path TEXT"), QStringLiteral("entry_path"))) {
        return false;
    }

    const QString createArchiveSql =
        QStringLiteral("CREATE TABLE IF NOT EXISTS scanned_archives ("
                       "path_to_archive TEXT PRIMARY KEY, "
                       "fully_scanned INTEGER NOT NULL DEFAULT 0, "
                       "books_count INTEGER NOT NULL DEFAULT 0)");
    if (!query.exec(createArchiveSql)) {
        if (errorMessage) {
            *errorMessage = query.lastError().text();
        }
        return false;
    }

    const QString createSettingsSql =
        QStringLiteral("CREATE TABLE IF NOT EXISTS settings ("
                       "key TEXT PRIMARY KEY, "
                       "value TEXT)");
    if (!query.exec(createSettingsSql)) {
        if (errorMessage) {
            *errorMessage = query.lastError().text();
        }
        return false;
    }

    const QString createIdx = QStringLiteral(
        "CREATE INDEX IF NOT EXISTS idx_books_author_title_genre_years "
        "ON books(author COLLATE NOCASE, title COLLATE NOCASE, genre COLLATE NOCASE, year_of_publication, year_added_to_library)");
    if (!query.exec(createIdx)) {
        if (errorMessage) {
            *errorMessage = query.lastError().text();
        }
        return false;
    }

    return true;
}

bool BookDatabase::syncScannedArchives(const QList<ScannedArchiveRecord> &scannedArchives,
                                      bool fullRebuild,
                                      const QString &libraryPath,
                                      QString *errorMessage)
{
    if (!m_database.isOpen()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Database is not open");
        }
        return false;
    }

    QSqlQuery upsertQuery(m_database);
    upsertQuery.prepare(QStringLiteral(
        "INSERT OR REPLACE INTO scanned_archives (path_to_archive, fully_scanned, books_count) "
        "VALUES (:path_to_archive, :fully_scanned, :books_count)"
    ));

    if (fullRebuild) {
        QSqlQuery clearQuery(m_database);
        if (!clearQuery.exec(QStringLiteral("DELETE FROM scanned_archives"))) {
            if (errorMessage) {
                *errorMessage = m_database.lastError().text();
            }
            return false;
        }
    }

    for (const ScannedArchiveRecord &record : scannedArchives) {
        upsertQuery.bindValue(QStringLiteral(":path_to_archive"), record.pathToArchive);
        upsertQuery.bindValue(QStringLiteral(":fully_scanned"), record.fullyScanned ? 1 : 0);
        upsertQuery.bindValue(QStringLiteral(":books_count"), record.booksCount);
        if (!upsertQuery.exec()) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("syncScannedArchives failed: %1").arg(upsertQuery.lastError().text());
            }
            return false;
        }
        upsertQuery.finish();
    }

    if (!fullRebuild && !scannedArchives.isEmpty()) {
        const auto resolveArchivePath = [libraryPath](const QString &relativePath) {
            if (QFileInfo(relativePath).isAbsolute() || libraryPath.isEmpty()) {
                return relativePath;
            }
            return QDir(libraryPath).filePath(relativePath);
        };

        QString deleteBooksSql = QStringLiteral("DELETE FROM books WHERE archive_path IN (");
        QStringList placeholders;
        for (int i = 0; i < scannedArchives.size(); ++i) {
            placeholders << QStringLiteral("?");
        }
        deleteBooksSql += placeholders.join(QStringLiteral(","));
        deleteBooksSql += QStringLiteral(")");
        QSqlQuery deleteQuery(m_database);
        deleteQuery.prepare(deleteBooksSql);
        for (const ScannedArchiveRecord &record : scannedArchives) {
            deleteQuery.addBindValue(resolveArchivePath(record.pathToArchive));
        }
        if (!deleteQuery.exec()) {
            if (errorMessage) {
                *errorMessage = deleteQuery.lastError().text();
            }
            return false;
        }
    }

    return true;
}

bool BookDatabase::replaceBooks(const QList<BookRecord> &books,
                               const QList<ScannedArchiveRecord> &scannedArchives,
                               bool fullRebuild,
                               const QString &libraryPath,
                               QString *errorMessage)
{
    if (!m_database.isOpen()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Database is not open");
        }
        return false;
    }

    if (!m_database.transaction()) {
        if (errorMessage) {
            *errorMessage = m_database.lastError().text();
        }
        return false;
    }

    if (fullRebuild) {
        QSqlQuery clearQuery(m_database);
        if (!clearQuery.exec(QStringLiteral("DELETE FROM books"))) {
            if (errorMessage) {
                *errorMessage = clearQuery.lastError().text();
            }
            m_database.rollback();
            return false;
        }
    }

    if (!syncScannedArchives(scannedArchives, fullRebuild, libraryPath, errorMessage)) {
        m_database.rollback();
        return false;
    }

    QSqlQuery insertQuery(m_database);
    insertQuery.prepare(QStringLiteral(
        "INSERT INTO books (title, author, genre, series, year_of_publication, year_added_to_library, language, archive_path, entry_path) "
        "VALUES (:title, :author, :genre, :series, :year_of_publication, :year_added_to_library, :language, :archive_path, :entry_path)"
    ));

    for (const BookRecord &book : books) {
        insertQuery.bindValue(QStringLiteral(":title"), book.title);
        insertQuery.bindValue(QStringLiteral(":author"), book.author);
        insertQuery.bindValue(QStringLiteral(":genre"), book.genre);
        insertQuery.bindValue(QStringLiteral(":series"), book.series);
        insertQuery.bindValue(QStringLiteral(":year_of_publication"), book.yearOfPublication);
        insertQuery.bindValue(QStringLiteral(":year_added_to_library"), book.yearAddedToLibrary);
        insertQuery.bindValue(QStringLiteral(":language"), book.language);
        insertQuery.bindValue(QStringLiteral(":archive_path"), book.archivePath);
        insertQuery.bindValue(QStringLiteral(":entry_path"), book.entryPath);
        if (!insertQuery.exec()) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("replaceBooks insert failed: %1").arg(insertQuery.lastError().text());
            }
            m_database.rollback();
            return false;
        }
        insertQuery.finish();
    }

    if (!m_database.commit()) {
        if (errorMessage) {
            *errorMessage = m_database.lastError().text();
        }
        return false;
    }

    return true;
}

QList<BookRecord> BookDatabase::loadBooks(QString *errorMessage, const std::function<void(int, int)> &progressCallback) const
{
    QList<BookRecord> books;
    if (!m_database.isOpen()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Database is not open");
        }
        return books;
    }

    int totalRows = 0;
    if (progressCallback) {
        QSqlQuery countQuery(m_database);
        if (countQuery.exec(QStringLiteral("SELECT COUNT(*) FROM books"))
            && countQuery.next()) {
            totalRows = countQuery.value(0).toInt();
        }
        progressCallback(0, totalRows);
    }

    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral(
            "SELECT id, title, author, genre, series, year_of_publication, year_added_to_library, "
            "language, archive_path, entry_path "
            "FROM books ORDER BY author COLLATE NOCASE, title COLLATE NOCASE"))) {
        if (errorMessage) {
            *errorMessage = query.lastError().text();
        }
        return books;
    }

    int loadedCount = 0;
    while (query.next()) {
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
        books << record;
        ++loadedCount;
        if (progressCallback) {
            progressCallback(loadedCount, totalRows);
        }
    }

    if (progressCallback) {
        progressCallback(loadedCount, totalRows);
    }

    return books;
}

QStringList BookDatabase::notFullyScannedArchives() const
{
    QStringList list;
    if (!m_database.isOpen()) {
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
    if (!m_database.isOpen()) {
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
    if (!m_database.isOpen()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Database is not open");
        }
        return false;
    }

    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT OR REPLACE INTO settings (key, value) VALUES (?, ?)"));
    query.addBindValue(key);
    query.addBindValue(value);
    if (!query.exec()) {
        if (errorMessage) {
            *errorMessage = query.lastError().text();
        }
        return false;
    }

    return true;
}

QString BookDatabase::databaseSetting(const QString &key, const QString &defaultValue) const
{
    if (!m_database.isOpen()) {
        return defaultValue;
    }

    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT value FROM settings WHERE key = ?"));
    query.addBindValue(key);
    if (!query.exec()) {
        return defaultValue;
    }

    if (query.next()) {
        return query.value(0).toString();
    }

    return defaultValue;
}

QString BookDatabase::databasePath() const
{
    return m_databasePath;
}
