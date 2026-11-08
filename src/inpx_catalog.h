#pragma once

#include "book_types.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <functional>

class BookDatabase;

// One book record of an INPX catalog (the index format used by Librusec/Flibusta dumps).
struct InpxRecord {
    QStringList authors;  // "First Middle Last"
    QStringList genres;
    QString title;
    QString series;
    int seriesNumber = 0;
    QString file;         // file name without extension, usually the numeric lib id
    QString ext;          // "fb2"
    QString libId;
    QString date;         // YYYY-MM-DD
    QString language;
    QString keywords;
    int libRate = 0;      // LIBRATE 1..5, 0 = none
    qint64 size = 0;
    bool deleted = false;
    QString inpName;      // per-archive .inp the record came from ("" for online.inp)
};

class InpxCatalog {
public:
    bool load(const QString &inpxPath, QString *errorMessage);

    QString collectionName() const { return m_collectionName; }
    QString version() const { return m_version; }
    QString sourcePath() const { return m_sourcePath; }
    int recordCount() const { return int(m_records.size()); }
    int deletedCount() const { return m_deletedCount; }
    // Lookup by file name without extension (e.g. "81280").
    const InpxRecord *find(const QString &file) const;
    const QHash<QString, InpxRecord> &records() const { return m_records; }

    static InpxRecord parseLine(const QString &line, const QStringList &fieldOrder);
    static QStringList defaultFieldOrder();

private:
    QHash<QString, InpxRecord> m_records;
    QString m_collectionName;
    QString m_version;
    QString m_sourcePath;
    int m_deletedCount = 0;
};

struct InpxArchiveProblem {
    QString archive;            // relative path
    QStringList missingInDb;    // book ids in the archive (and known to INPX) but not in the DB
    QStringList staleInDb;      // ids in the DB that the archive no longer contains
    QStringList unknownToInpx;  // ids in the archive that the catalog does not list
};

struct InpxVerifyReport {
    int archivesChecked = 0;
    int booksInArchives = 0;
    int booksInDb = 0;
    int missingInDb = 0;
    int staleInDb = 0;
    int unknownToInpx = 0;
    int catalogOnly = 0;  // non-deleted catalog books found in no archive
    QStringList unreadableArchives;
    QList<InpxArchiveProblem> problems;

    QStringList archivesToRescan() const;
    QString toText(int maxIdsPerArchive = 20) const;
};

namespace Inpx {
using Progress = std::function<void(int processed, int total)>;

// Book ids an archive contains: "81280.zip" / "81280.fb2" → "81280".
QStringList bookIdsInArchive(const QString &archivePath, QString *errorMessage, QStringList *entryNames = nullptr);

InpxVerifyReport verify(const InpxCatalog &catalog, const BookDatabase &database, const QString &libraryPath,
                        const Progress &progress = nullptr);

// Full rebuild of `database` from the catalog + archive directories (no book is decompressed).
// Books that the catalog does not know are left for a later "Update DB" (archive marked as
// not fully scanned).
bool importToDatabase(const InpxCatalog &catalog, BookDatabase &database, const QString &libraryPath,
                      int *importedBooks, QString *errorMessage, const Progress &progress = nullptr);

// Newest *.inpx (by modification time) in the library folder or its parent ("" if none).
// Torrent updates of Librusec/Libruks ship a new dated .inpx next to the archive folder.
QString latestCatalog(const QString &libraryPath);
// "<size>:<mtime>:<file name>" — changes when a catalog is replaced or updated.
QString catalogSignature(const QString &inpxPath);

struct SyncResult {
    QString inpxPath;     // catalog used ("" = none found)
    bool skipped = false; // unchanged since the last sync
    int updatedBooks = 0;
};
// Auto-update from INPX: fills lib_date/added_date, lib_rate and keywords of known books from
// the newest catalog (or settings.inpxPath), unless that catalog was already applied.
bool syncCatalog(BookDatabase &database, const QString &libraryPath, bool force, SyncResult *result,
                 QString *errorMessage);
}
