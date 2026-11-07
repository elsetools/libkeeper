#pragma once

#include "book_types.h"

#include <QHash>
#include <QList>
#include <QSqlDatabase>
#include <QString>
#include <QVector>
#include <functional>

class BookDatabase {
public:
    // Table columns as shown in the UI; used for sorting.
    enum Column {
        SelectColumn = 0,
        TitleColumn,
        AuthorColumn,
        GenreColumn,
        YearPublicationColumn,
        YearAddedColumn,
        LanguageColumn,
        LocationColumn,
        ColumnCount
    };

    BookDatabase();
    ~BookDatabase();

    bool open(const QString &databasePath, QString *errorMessage);
    void close();
    bool isOpen() const;

    // Fills search columns (title_lc, ...) for rows created by older versions and
    // builds the browse indexes. Safe to call repeatedly; cheap when nothing to do.
    bool needsMigration() const;
    bool migrate(QString *errorMessage, const std::function<void(int, int)> &progressCallback = nullptr);

    // Writes scan results. With fullRebuild all books are replaced; otherwise only books
    // from the scanned files are replaced and books from removedRelativePaths are deleted.
    bool applyScanResult(const QList<BookRecord> &books,
                         const QList<ScannedArchiveRecord> &scannedFiles,
                         bool fullRebuild,
                         const QStringList &removedRelativePaths,
                         const QString &libraryPath,
                         QString *errorMessage);

    // Records size/mtime for files the DB knew about without that metadata (legacy DBs),
    // so later updates can detect changes.
    bool backfillFileMetadata(const QList<ScannedArchiveRecord> &files, QString *errorMessage);

    // Files known to the DB, keyed by path relative to libraryPath.
    QHash<QString, KnownFileState> knownFiles(const QString &libraryPath) const;

    // Windowed access for the table model.
    QVector<int> queryBookIds(const BookFilter &filter,
                              int sortColumn,
                              Qt::SortOrder order,
                              QString *errorMessage) const;
    QHash<int, BookRecord> loadBooksByIds(const QVector<int> &ids, QString *errorMessage) const;
    int totalBookCount() const;

    QStringList notFullyScannedArchives() const;
    QString databasePath() const;
    QStringList archivePathOptions() const;
    bool setDatabaseSetting(const QString &key, const QString &value, QString *errorMessage) const;
    QString databaseSetting(const QString &key, const QString &defaultValue = QString()) const;

    static QString searchKey(const QString &value);

private:
    bool ensureSchema(QString *errorMessage);
    bool ensureBrowseIndexes(QString *errorMessage);

    QString m_connectionName;
    QSqlDatabase m_database;
    QString m_databasePath;
};
