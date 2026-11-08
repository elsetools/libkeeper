#pragma once

#include <QString>
#include <QList>
#include <QStringList>
#include <QMetaType>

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
    QString format = QStringLiteral("fb2");  // "fb2" | "epub"
    QString bookKey;          // stable identity (docs/schema.md "Book identity"); set by BookDatabase
    QString addedDate;        // YYYY-MM-DD the book appeared in the library
    int libRate = 0;          // Librusec rating 1..5 (INPX), 0 = none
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

    bool operator==(const BookFilter &other) const = default;
};

Q_DECLARE_METATYPE(BookRecord)
Q_DECLARE_METATYPE(QList<BookRecord>)
Q_DECLARE_METATYPE(ScannedArchiveRecord)
Q_DECLARE_METATYPE(BookFilter)
