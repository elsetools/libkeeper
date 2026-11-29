#pragma once

#include "book_types.h"

#include <QDate>
#include <QHash>
#include <QJsonObject>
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
    static constexpr int kSchemaVersion = 5;

    // Table columns as shown in the UI; used for sorting.
    enum Column {
        SelectColumn = 0,
        TitleColumn,
        AuthorColumn,
        GenreColumn,
        YearPublicationColumn,
        YearAddedColumn,
        LanguageColumn,
        RatingColumn,
        ReadColumn,
        LocationColumn,
        FormatColumn,      // v5: "epub, pdf"
        CollectionColumn,  // which collection a row comes from (several collections shown)
        OpenedColumn,      // when the user last opened the book from the app
        AlsoInColumn,      // other collections that have the same book (not sortable)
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
    // Runs all pending post-processing steps. Stage names: "search", "links", "paths",
    // "indexes", "fulltext", "duplicates". Safe to call any time; cheap when nothing is pending.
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
    // sortKeys (optional): the ORDER BY values of every returned row, used to merge the
    // results of several collections (BookTableModel).
    QVector<int> queryBookIds(const BookFilter &filter, int sortColumn, Qt::SortOrder order,
                              QString *errorMessage, QVector<QVariantList> *sortKeys = nullptr) const;
    QHash<int, BookRecord> loadBooksByIds(const QVector<int> &ids, QString *errorMessage) const;
    int totalBookCount() const;
    QList<QPair<QString, int>> genreCounts() const;          // code, books; most common first
    QList<QPair<QString, int>> languageCounts() const;       // language (lowercase), books; most common first
    // Distinct books per genre group (a book with det_crime + detective counts once).
    QHash<QString, int> genreGroupCounts(const std::function<QString(const QString &)> &groupOf) const;
    QHash<QString, QSet<QString>> libIdsByArchive() const;    // absolute archive path → lib ids

    // Books whose stored metadata came from the library catalog (INPX): lib id → values.
    struct CatalogMeta {
        QString date;      // YYYY-MM-DD
        int rate = 0;
        QString keywords;
    };
    // Fills lib_date / added_date / lib_rate / keywords from a catalog. *updated = rows changed.
    bool applyCatalogMetadata(const QHash<QString, CatalogMeta> &meta, int *updated, QString *errorMessage);

    // ---- library location --------------------------------------------------------------
    // archive_path is stored relative to this folder (absoluteLibraryPath setting).
    QString libraryRoot() const { return m_libraryRoot; }
    // Points the database at a moved library. Fails unless `sample` books exist there.
    bool relocateLibrary(const QString &newRoot, QString *errorMessage, int sample = 20);
    QString absoluteArchivePath(const QString &storedPath) const;
    QString storedArchivePath(const QString &absolutePath) const;

    // ---- user data (survives rescans; keyed by book_key) -------------------------------
    BookUserData userData(const QString &bookKey) const;
    bool setRating(const QStringList &bookKeys, int rating, QString *errorMessage);
    bool setRead(const QStringList &bookKeys, bool read, QString *errorMessage);
    // Reading history: opened_at = now, open_count + 1 / forget the history of these books.
    bool markOpened(const QStringList &bookKeys, QString *errorMessage);
    bool clearOpened(const QStringList &bookKeys, QString *errorMessage);
    bool setReview(const QString &bookKey, const QString &review, QString *errorMessage);
    QList<UserGroup> groups() const;
    int createGroup(const QString &name, QString *errorMessage);   // -1 on error
    bool renameGroup(int groupId, const QString &name, QString *errorMessage);
    bool deleteGroup(int groupId, QString *errorMessage);          // builtin groups: cleared only
    bool addToGroup(int groupId, const QStringList &bookKeys, QString *errorMessage);
    bool removeFromGroup(int groupId, const QStringList &bookKeys, QString *errorMessage);
    // JSON backup of user data, edits and aliases (format "libkeeper-userdata", version 1).
    QJsonObject exportUserData() const;
    bool importUserData(const QJsonObject &data, QString *errorMessage);

    // ---- metadata corrections ----------------------------------------------------------
    // Stored in user_edits (re-applied on rescans) and applied to the rows immediately.
    bool editBooks(const QVector<int> &bookIds, const BookEdit &edit, QString *errorMessage);
    bool clearEdits(const QVector<int> &bookIds, QString *errorMessage);
    // Rename/merge: every book by `from` gets `to` instead (stored in author_aliases).
    bool renameAuthor(const QString &from, const QString &to, int *changedBooks, QString *errorMessage);
    bool renameSeries(const QString &from, const QString &to, int *changedBooks, QString *errorMessage);
    QStringList authorNames(const QString &contains, int limit) const;
    QStringList seriesNames(const QString &contains, int limit) const;

    // ---- formats of one book (v5) --------------------------------------------------------
    // Files with the same name (or title + author) in one folder are one book: the row of
    // the preferred format is shown, the others get format_of = its id.
    static QStringList formatPreference();
    // All files of the book (primary first, then by preference). Empty when the id is unknown.
    QList<BookRecord> formatSiblings(int bookId) const;
    // combine = make the books one book with several formats; otherwise split them
    // (also automatically grouped ones). Stored in format_links, survives rescans.
    bool setFormatLinks(const QVector<int> &bookIds, bool combine, QString *errorMessage);
    // Library sub-folders holding books (relative, every level: "devops", "devops/nginx") → books.
    QList<QPair<QString, int>> folderCounts() const;

    // ---- statistics --------------------------------------------------------------------
    struct Statistics {
        int books = 0, authors = 0, series = 0, genres = 0, archives = 0, duplicates = 0;
        int epub = 0, read = 0, rated = 0, inGroups = 0, edited = 0;
        qint64 totalSize = 0;
        QList<QPair<QString, int>> languages;   // top 15
        QList<QPair<QString, int>> addedByYear; // year of added_date
        QString lastScan;
    };
    Statistics statistics() const;

    QStringList notFullyScannedArchives() const;
    QString databasePath() const;
    QStringList archivePathOptions() const;
    bool setDatabaseSetting(const QString &key, const QString &value, QString *errorMessage) const;
    QString databaseSetting(const QString &key, const QString &defaultValue = QString()) const;

    static QString searchKey(const QString &value);
    // One value of the settings table of a database file that is not open (read-only, "" if none).
    static QString readSettingFromFile(const QString &databasePath, const QString &key);
    // Distinct values of books.format (e.g. {"fb2"} for Librusec).
    QStringList formatsInUse() const;

private:
    bool ensureSchema(QString *errorMessage);
    bool ensureBrowseIndexes(QString *errorMessage, bool *rebuilt = nullptr);
    bool dropBrowseIndexes(QString *errorMessage);
    bool createFtsTriggers(QString *errorMessage);
    bool dropFtsTriggers(QString *errorMessage);
    bool insertBook(BookRecord book, int yearAdded, const QString &previousAddedDate, QString *errorMessage);
    int authorId(const QString &name, QString *errorMessage);
    bool migrateSearchColumns(QString *errorMessage, const StageCallback &progress);
    bool migrateLinks(QString *errorMessage, const StageCallback &progress);
    bool rebuildFullText(QString *errorMessage, const StageCallback &progress);
    bool recomputeDuplicates(QString *errorMessage, const StageCallback &progress);
    bool recomputeFormats(QString *errorMessage);
    bool exec(const QString &sql, QString *errorMessage) const;
    bool migrateToV4(QString *errorMessage, const StageCallback &progress);
    bool registerFunctions();
    void loadAliasesAndEdits();
    void applyAliasesAndEdits(BookRecord &book) const;
    bool rewriteBookRow(int bookId, const BookRecord &values, QString *errorMessage);
    QString makeBookKey(const QString &libId, const QString &storedPath, const QString &entryPath) const;
    void setLibraryRootFromPath(const QString &libraryPath);

    QString m_connectionName;
    QSqlDatabase m_database;
    QString m_databasePath;
    bool m_inBatch = false;
    bool m_batchFullRebuild = false;
    bool m_batchChangedBooks = false;
    QHash<QString, int> m_authorIds;  // cache during a batch
    bool m_hasFold = false;           // fold() SQL function registered (see registerFunctions)
    mutable QString m_libraryRoot;    // cleaned absoluteLibraryPath, "" = paths stay absolute
    // Loaded at beginBatch; applied to every inserted book.
    QHash<QString, QString> m_authorAliases;  // searchKey(from) → to
    QHash<QString, QString> m_seriesAliases;
    QHash<QString, BookEdit> m_edits;         // book_key → edit
};
