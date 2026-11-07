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
    static ScanResult scanDirectory(const QString &directoryPath, const QStringList &archivesToScan = {});
    static ScanResult scanDirectoryWithProgress(const QString &directoryPath,
                                               const QStringList &archivesToScan,
                                               const std::function<bool(int, int, const QString &)> &progressCallback = {});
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
                               const std::function<bool(int, int, const QString &)> &progressCallback = {});
    static bool exportBook(const BookRecord &record, const QString &destinationPath, QString *errorMessage);
    static QString displayEntryPath(const QString &entryPath);
    static QString leafEntryName(const QString &entryPath);

public:
    static bool isArchiveFile(const QString &filePath);
    static bool isFb2File(const QString &filePath);
    static bool unzipAvailable();
    static QStringList listArchiveEntries(const QString &archivePath, QString *errorMessage);
    static QByteArray readBookBytes(const QString &archivePath, const QString &entryPath, QString *errorMessage);
    static BookRecord parseFb2(const QByteArray &data, const QString &archivePath, const QString &entryPath);
};
