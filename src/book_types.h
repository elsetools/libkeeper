#pragma once

#include <QString>
#include <QList>
#include <QStringList>
#include <QMetaType>
#include <QVariantMap>

#include <QSet>

#include <memory>
#include <optional>

struct BookRecord {
    int id = -1;
    QString title;
    QString author;
    QString genre;
    QString series;
    int yearOfPublication = 0;
    int yearAddedToLibrary = 0;
    QString language;
    QString archivePath;
    QString entryPath;

    // Extended metadata (schema v3)
    QStringList authors;      // individual authors; `author` is these joined with ", "
    QStringList genres;       // individual genre codes; `genre` is these joined with ", "
    int seriesNumber = 0;
    QString annotation;       // plain text, <= 4000 chars
    qint64 bookSize = 0;      // uncompressed .fb2 bytes
    QString docId;            // <document-info><id>
    QString libId;            // Librusec id (numeric file name / INPX LIBID)
    QString libDate;          // YYYY-MM-DD (INPX)
    QString keywords;

    // schema v4
    QString format = QStringLiteral("fb2");  // "fb2" | "epub" | "pdf" | "djvu" | "mobi" | "azw3" | "rtf" | "doc" | "docx" | "chm"
    QString bookKey;          // stable identity (docs/schema.md "Book identity"); set by BookDatabase
    QString addedDate;        // YYYY-MM-DD the book appeared in the library
    int libRate = 0;          // Librusec rating 1..5 (INPX), 0 = none
    int userRating = 0;       // user_books.rating (0 = none)
    bool userRead = false;    // user_books.read
    QString openedAt;         // user_books.opened_at: last opened from the app (ISO date-time), "" = never

    // schema v5
    QString formats;          // primary of a multi-format book: all formats "epub,pdf"; "" = single file
    int formatOf = 0;         // > 0: another format of book `formatOf` (hidden in lists)
    int pageCount = 0;        // pdf/djvu

    // Not stored: which open collection the row came from (BookTableModel slot, 0 = active one).
    int collection = 0;
};

// A user group ("Favorites" is builtin, id 1).
struct UserGroup {
    int id = 0;
    QString name;
    bool builtin = false;
    int bookCount = 0;
};

// Per-book user data (user_books + group membership).
struct BookUserData {
    int rating = 0;
    bool read = false;
    QString readDate;
    QString review;
    QString openedAt;
    int openCount = 0;
    QList<int> groupIds;
};

// Metadata correction for one or more books. Unset fields are left as they are.
struct BookEdit {
    std::optional<QString> title;
    std::optional<QStringList> authors;
    std::optional<QStringList> genres;
    std::optional<QString> series;
    std::optional<int> seriesNumber;
    std::optional<QString> language;
    std::optional<int> year;

    bool isEmpty() const
    {
        return !title && !authors && !genres && !series && !seriesNumber && !language && !year;
    }
};

// One scanned source file (a .zip archive or a plain .fb2 file).
struct ScannedArchiveRecord {
    QString pathToArchive;      // relative to the library folder (stored in DB)
    QString absolutePath;       // path used in books.archive_path (not stored separately)
    bool fullyScanned = false;
    int booksCount = 0;
    qint64 fileSize = -1;       // -1 = unknown (legacy rows)
    qint64 modifiedTime = -1;   // seconds since epoch, -1 = unknown
};

// State of a file as remembered by the database.
struct KnownFileState {
    bool fullyScanned = false;
    qint64 fileSize = -1;
    qint64 modifiedTime = -1;
};

// Result of comparing the library folder with what the database already has.
struct IncrementalScanPlan {
    QStringList newFiles;         // absolute paths not present in DB
    QStringList changedFiles;     // absolute paths whose size/mtime changed
    QStringList retryFiles;       // absolute paths previously scanned with errors
    QStringList missingFiles;     // relative paths in DB that no longer exist on disk
    int unchangedCount = 0;

    QStringList filesToScan() const { return newFiles + changedFiles + retryFiles; }
};

// Filter state for the books table. All text filters are case-insensitive "contains".
struct BookFilter {
    QString title;
    QString author;
    QString genre;
    QString language;
    QString series;
    int publicationYearFrom = 0;  // 0 = no bound
    int publicationYearTo = 0;
    int addedYearFrom = 0;
    int addedYearTo = 0;
    QStringList genreCodes;      // exact FB2 codes from the drop-down (OR between codes)
    QStringList genreTextCodes;  // codes whose translated name matches `genre` text (UI fills it)
    bool hideDuplicates = false;

    // v4
    QString anyText;             // "search everything": every word in title/author/series
    QString annotation;          // contains (Unicode-folded)
    QString keywords;            // contains (Unicode-folded)
    QString format;              // "" = any, "fb2", "epub"
    QString addedSince;          // YYYY-MM-DD, "" = no bound ("new arrivals")
    int libRateMin = 0;          // Librusec rating >= (0 = any)
    int userRatingMin = 0;       // own rating >= (0 = any)
    int readState = 0;           // 0 = any, 1 = read, 2 = unread, 3 = opened from the app (history)
    int groupId = 0;             // 0 = any, otherwise user_groups.id
    // v5
    QString folder;              // "" = any; otherwise files under this folder of the library ("history/war")
    QString groupName;           // set with groupId: the same group in other collections is found by name
    int alsoInState = 0;         // 0 = any, 1 = also in another collection, 2 = only in this one
    QString fullText;            // words in the books' text (full-text index), "" = any

    // Set per collection by the UI from alsoInState/fullText (not saved in presets):
    std::shared_ptr<const QSet<int>> onlyIds;     // non-null: only these book ids
    std::shared_ptr<const QSet<int>> excludeIds;  // non-null: never these book ids

    bool operator==(const BookFilter &other) const = default;

    // Saved search presets.
    QVariantMap toVariantMap() const;
    static BookFilter fromVariantMap(const QVariantMap &map);
};

Q_DECLARE_METATYPE(BookRecord)
Q_DECLARE_METATYPE(QList<BookRecord>)
Q_DECLARE_METATYPE(ScannedArchiveRecord)
Q_DECLARE_METATYPE(BookFilter)
