#pragma once

#include "book_types.h"

#include <QObject>
#include <QStringList>
#include <QVector>

class BookDatabase;
class QThread;
class ScanWorker;

// Runs a full rebuild or an incremental update of a database with N worker threads.
// Results are written per source file into one open transaction (memory stays bounded):
//   Stop   → workers finish their current file, everything scanned so far is committed
//   Cancel → workers finish their current file, the transaction is rolled back
// After commit the database is post-processed (indexes, full-text, duplicates).
// Used by the GUI and by the headless CLI.
class LibraryUpdater : public QObject {
    Q_OBJECT

public:
    struct Job {
        QString libraryPath;
        QStringList files;                 // absolute paths to scan
        QStringList removedRelativePaths;  // files to drop from the DB
        int threadCount = 1;
        bool fullRebuild = false;
    };
    struct Summary {
        int books = 0;
        int files = 0;
        int removed = 0;
        QStringList warnings;
        bool canceled = false;
        bool stopped = false;
        QString error;
        QString catalogPath;     // INPX used for enrichment ("" = none found)
        int catalogUpdated = -1; // books enriched from it; -1 = catalog unchanged / not run
    };

    explicit LibraryUpdater(BookDatabase *database, QObject *parent = nullptr);
    ~LibraryUpdater() override;

    bool start(const Job &job, QString *errorMessage);
    void requestStop();
    void requestCancel();
    bool isRunning() const { return m_running; }
    int totalFiles() const { return int(m_job.files.size()); }

    // Compares the library with the DB; also backfills size/mtime of legacy rows.
    static IncrementalScanPlan plan(BookDatabase &database, const QString &libraryPath);

signals:
    void progress(int processedFiles, int totalFiles);
    void threadProgress(int threadIndex, int processedFiles, int totalFiles, const QString &currentFile);
    // "saving", then BookDatabase::migrate stages ("search", "links", "indexes", "fulltext", "duplicates")
    void stage(const QString &stage, int processed, int total);
    void finished(const LibraryUpdater::Summary &summary);

private:
    void onFileScanned(int threadIndex, const ScannedArchiveRecord &file, const QList<BookRecord> &books,
                       const QStringList &warnings);
    void onWorkerDone(int threadIndex, bool interrupted);
    void finish();
    void abortWithError(const QString &error);

    BookDatabase *m_database;
    Job m_job;
    Summary m_summary;
    QVector<QThread *> m_threads;
    QVector<ScanWorker *> m_workers;
    QVector<int> m_processedByThread;
    int m_doneWorkers = 0;
    bool m_running = false;
    bool m_cancelRequested = false;
    bool m_stopRequested = false;
};

Q_DECLARE_METATYPE(LibraryUpdater::Summary)
