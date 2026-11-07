#pragma once

#include <QString>
#include <QList>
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

    bool operator==(const BookFilter &other) const = default;
};

Q_DECLARE_METATYPE(BookRecord)
Q_DECLARE_METATYPE(QList<BookRecord>)
