#pragma once

#include "book_types.h"

#include <QHash>
#include <QList>
#include <QPair>
#include <QSet>
#include <QSqlDatabase>
#include <QString>
#include <QVector>
#include <functional>

// SQLite access layer. Schema and folding rules are documented in docs/schema.md
// (the contract shared with the web server).
class BookDatabase {
public:
    static constexpr int kSchemaVersion = 3;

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

    // stage, processed, total (total 0 = indeterminate)
    using StageCallback = std::function<void(const QString &, int, int)>;

    BookDatabase();
    ~BookDatabase();
    BookDatabase(const BookDatabase &) = delete;
    BookDatabase &operator=(const BookDatabase &) = delete;

    bool open(const QString &databasePath, QString *errorMessage);
    void close();
    bool isOpen() const;

    // ---- maintenance -------------------------------------------------------------------
    // True when post-processing is pending: legacy data to migrate, missing indexes,
    // full-text index out of date or duplicate marks stale.
    bool needsMigration() const;
    // Runs all pending post-processing steps. Stage names: "search", "links", "indexes",
    // "fulltext", "duplicates". Safe to call any time; cheap when nothing is pending.
    bool migrate(QString *errorMessage, const StageCallback &progress = nullptr);
    bool vacuum(QString *errorMessage);

    // ---- writing scan results (single open transaction) --------------------------------
    bool beginBatch(bool fullRebuild, QString *errorMessage);
    bool writeFile(const ScannedArchiveRecord &file, const QList<BookRecord> &books,
                   const QString &libraryPath, QString *errorMessage);
    bool removeFiles(const QStringList &relativePaths, const QString &libraryPath, QString *errorMessage);
    bool commitBatch(QString *errorMessage);
    void rollbackBatch();
    bool inBatch() const { return m_inBatch; }

    // Convenience: begin + write all + commit (books are grouped by archive_path).
    bool applyScanResult(const QList<BookRecord> &books,
                         const QList<ScannedArchiveRecord> &scannedFiles,
                         bool fullRebuild,
                         const QStringList &removedRelativePaths,
                         const QString &libraryPath,
                         QString *errorMessage);

    // Records size/mtime for files the DB knew about without that metadata (legacy DBs).
    bool backfillFileMetadata(const QList<ScannedArchiveRecord> &files, QString *errorMessage);
    bool markFilesForRetry(const QStringList &relativePaths, QString *errorMessage);

    // ---- reading -----------------------------------------------------------------------
    QHash<QString, KnownFileState> knownFiles(const QString &libraryPath) const;
    QVector<int> queryBookIds(const BookFilter &filter, int sortColumn, Qt::SortOrder order,
                              QString *errorMessage) const;
    QHash<int, BookRecord> loadBooksByIds(const QVector<int> &ids, QString *errorMessage) const;
    int totalBookCount() const;
    QList<QPair<QString, int>> genreCounts() const;          // code, books; most common first
    QHash<QString, QSet<QString>> libIdsByArchive() const;    // absolute archive path → lib ids

    QStringList notFullyScannedArchives() const;
    QString databasePath() const;
    QStringList archivePathOptions() const;
    bool setDatabaseSetting(const QString &key, const QString &value, QString *errorMessage) const;
    QString databaseSetting(const QString &key, const QString &defaultValue = QString()) const;

    static QString searchKey(const QString &value);

private:
    bool ensureSchema(QString *errorMessage);
    bool ensureBrowseIndexes(QString *errorMessage, bool *rebuilt = nullptr);
    bool dropBrowseIndexes(QString *errorMessage);
    bool createFtsTriggers(QString *errorMessage);
    bool dropFtsTriggers(QString *errorMessage);
    bool insertBook(const BookRecord &book, int yearAdded, QString *errorMessage);
    int authorId(const QString &name, QString *errorMessage);
    bool migrateSearchColumns(QString *errorMessage, const StageCallback &progress);
    bool migrateLinks(QString *errorMessage, const StageCallback &progress);
    bool rebuildFullText(QString *errorMessage, const StageCallback &progress);
    bool recomputeDuplicates(QString *errorMessage, const StageCallback &progress);
    bool exec(const QString &sql, QString *errorMessage) const;

    QString m_connectionName;
    QSqlDatabase m_database;
    QString m_databasePath;
    bool m_inBatch = false;
    bool m_batchFullRebuild = false;
    bool m_batchChangedBooks = false;
    QHash<QString, int> m_authorIds;  // cache during a batch
};
