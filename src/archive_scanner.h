#pragma once

#include "book_types.h"

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

struct ScanResult {
    QList<BookRecord> books;
    QList<ScannedArchiveRecord> scannedArchives;
    QStringList warnings;
};

class ArchiveScanner {
public:
    // progress(processedFiles, totalFiles, currentFile) → return false to stop.
    using ProgressCallback = std::function<bool(int, int, const QString &)>;
    // Called once per finished source file. When set, books/files are NOT accumulated in the
    // returned ScanResult (only warnings are), so memory stays bounded during huge scans.
    using FileCallback = std::function<void(const ScannedArchiveRecord &, const QList<BookRecord> &, const QStringList &)>;

    static ScanResult scanDirectory(const QString &directoryPath, const QStringList &archivesToScan = {});
    static ScanResult scanDirectoryWithProgress(const QString &directoryPath,
                                               const QStringList &archivesToScan,
                                               const ProgressCallback &progressCallback = {});
    static QStringList listScannableFiles(const QString &directoryPath,
                                         const QStringList &archivesToScan = {});
    // Compares the folder with the files the database knows (keyed by relative path)
    // and returns what has to be scanned for an incremental update.
    static IncrementalScanPlan planIncrementalScan(const QString &directoryPath,
                                                   const QHash<QString, KnownFileState> &knownFiles,
                                                   QList<ScannedArchiveRecord> *metadataBackfill = nullptr);
    static QString canonicalDirectory(const QString &directoryPath);
    static ScanResult scanFiles(const QString &directoryPath,
                               const QStringList &filesToScan,
                               const ProgressCallback &progressCallback = {},
                               const FileCallback &fileCallback = {});

    // Raw bytes of a book (.fb2 or .epub; plain file or zip member chain).
    static QByteArray readBook(const BookRecord &record, QString *errorMessage);
    // Writes the book to destinationPath (unique name if taken). asZip → destination gets
    // ".zip" appended and contains the .fb2 deflated. Returns the final path in *finalPath.
    // EPUB (record.format == "epub"): never zipped; a ".fb2" / ".fb2.zip" / ".zip" extension of
    // destinationPath is replaced by ".epub" (and ".epub" is appended when missing).
    static bool exportBook(const BookRecord &record, const QString &destinationPath, QString *errorMessage,
                           bool asZip = false, QString *finalPath = nullptr);

    // destinationPath, or name_1.ext, name_2.ext … when it is taken.
    static QString uniqueFilePath(const QString &destinationPath);
    static QString displayEntryPath(const QString &entryPath);
    static QString leafEntryName(const QString &entryPath);
    static QStringList splitEntryPath(const QString &entryPath);
    static QString joinEntryPath(const QStringList &segments);

    static bool isArchiveFile(const QString &filePath);
    static bool isFb2File(const QString &filePath);
    static bool isEpubFile(const QString &filePath);
    // .fb2, .epub or a DocumentFormats format (.pdf, .djvu, .mobi, .azw3, .rtf, .doc, .docx, .chm)
    static bool isBookFile(const QString &filePath);
    static BookRecord parseFb2(const QByteArray &data, const QString &archivePath, const QString &entryPath);
};
