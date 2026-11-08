#include "library_updater.h"

#include "archive_scanner.h"
#include "book_database.h"
#include "inpx_catalog.h"
#include "scan_distribution.h"
#include "scan_worker.h"

#include <QDateTime>
#include <QThread>
#include <QTimer>

LibraryUpdater::LibraryUpdater(BookDatabase *database, QObject *parent)
    : QObject(parent)
    , m_database(database)
{
    qRegisterMetaType<ScannedArchiveRecord>();
    qRegisterMetaType<QList<BookRecord>>();
    qRegisterMetaType<LibraryUpdater::Summary>();
}

LibraryUpdater::~LibraryUpdater()
{
    for (ScanWorker *worker : std::as_const(m_workers)) {
        worker->requestCancel();
    }
    for (QThread *thread : std::as_const(m_threads)) {
        thread->quit();
        thread->wait();
    }
    if (m_database && m_database->inBatch()) {
        m_database->rollbackBatch();
    }
}

IncrementalScanPlan LibraryUpdater::plan(BookDatabase &database, const QString &libraryPath)
{
    const QString canonicalLibrary = ArchiveScanner::canonicalDirectory(libraryPath);
    QList<ScannedArchiveRecord> backfill;
    const IncrementalScanPlan result =
        ArchiveScanner::planIncrementalScan(canonicalLibrary, database.knownFiles(canonicalLibrary), &backfill);
    QString ignored;
    database.backfillFileMetadata(backfill, &ignored);
    return result;
}

bool LibraryUpdater::start(const Job &job, QString *errorMessage)
{
    if (m_running) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("An update is already running");
        }
        return false;
    }
    m_job = job;
    m_job.files = ScanDistribution::normalizeAndUniqueFiles(job.files);
    m_summary = {};
    m_doneWorkers = 0;
    m_cancelRequested = false;
    m_stopRequested = false;

    if (!m_database->beginBatch(m_job.fullRebuild, errorMessage)) {
        return false;
    }
    if (!m_job.fullRebuild && !m_job.removedRelativePaths.isEmpty()) {
        if (!m_database->removeFiles(m_job.removedRelativePaths, m_job.libraryPath, errorMessage)) {
            m_database->rollbackBatch();
            return false;
        }
        m_summary.removed = int(m_job.removedRelativePaths.size());
    }

    m_running = true;
    const int fileCount = int(m_job.files.size());
    const int threadCount = fileCount > 0 ? qBound(1, m_job.threadCount, fileCount) : 0;
    const QVector<QStringList> filesByThread = threadCount > 0
        ? ScanDistribution::splitFilesByThread(m_job.files, threadCount)
        : QVector<QStringList>{};

    m_processedByThread = QVector<int>(threadCount, 0);
    m_threads.clear();
    m_workers.clear();
    for (int index = 0; index < threadCount; ++index) {
        auto *thread = new QThread(this);
        auto *worker = new ScanWorker(index, m_job.libraryPath, filesByThread[index]);
        worker->moveToThread(thread);
        connect(thread, &QThread::started, worker, &ScanWorker::start);
        connect(thread, &QThread::finished, worker, &QObject::deleteLater);
        connect(worker, &ScanWorker::progressUpdated, this,
                [this](int threadIndex, int processed, int total, const QString &file) {
                    m_processedByThread[threadIndex] = processed;
                    int sum = 0;
                    for (int value : std::as_const(m_processedByThread)) {
                        sum += value;
                    }
                    emit threadProgress(threadIndex, processed, total, file);
                    emit progress(sum, int(m_job.files.size()));
                });
        connect(worker, &ScanWorker::fileScanned, this, &LibraryUpdater::onFileScanned);
        connect(worker, &ScanWorker::done, this, &LibraryUpdater::onWorkerDone);
        m_threads << thread;
        m_workers << worker;
    }

    if (threadCount == 0) {
        QTimer::singleShot(0, this, &LibraryUpdater::finish);  // only removals
    } else {
        for (QThread *thread : std::as_const(m_threads)) {
            thread->start();
        }
    }
    return true;
}

void LibraryUpdater::requestStop()
{
    m_stopRequested = true;
    for (ScanWorker *worker : std::as_const(m_workers)) {
        worker->requestStop();
    }
}

void LibraryUpdater::requestCancel()
{
    m_cancelRequested = true;
    for (ScanWorker *worker : std::as_const(m_workers)) {
        worker->requestCancel();
    }
}

void LibraryUpdater::onFileScanned(int, const ScannedArchiveRecord &file, const QList<BookRecord> &books,
                                   const QStringList &warnings)
{
    if (m_cancelRequested || !m_summary.error.isEmpty()) {
        return;
    }
    QString errorMessage;
    if (!m_database->writeFile(file, books, m_job.libraryPath, &errorMessage)) {
        abortWithError(errorMessage);
        return;
    }
    m_summary.books += int(books.size());
    m_summary.files += 1;
    m_summary.warnings << warnings;
}

void LibraryUpdater::abortWithError(const QString &error)
{
    m_summary.error = error;
    requestCancel();
}

void LibraryUpdater::onWorkerDone(int threadIndex, bool)
{
    m_threads[threadIndex]->quit();
    ++m_doneWorkers;
    if (m_doneWorkers >= m_threads.size()) {
        // Queued fileScanned signals were delivered before done() (same sender, FIFO).
        finish();
    }
}

void LibraryUpdater::finish()
{
    for (QThread *thread : std::as_const(m_threads)) {
        thread->wait();
    }
    m_threads.clear();
    m_workers.clear();

    if (m_cancelRequested) {
        m_database->rollbackBatch();
        m_summary.canceled = true;
        m_running = false;
        emit finished(m_summary);
        return;
    }

    emit stage(QStringLiteral("saving"), 0, 0);
    QString errorMessage;
    if (!m_database->commitBatch(&errorMessage)) {
        m_summary.error = errorMessage;
        m_running = false;
        emit finished(m_summary);
        return;
    }
    m_summary.stopped = m_stopRequested;

    m_database->setDatabaseSetting(QStringLiteral("absoluteLibraryPath"), m_job.libraryPath, &errorMessage);
    m_database->setDatabaseSetting(QStringLiteral("lastScan"), QDateTime::currentDateTime().toString(Qt::ISODate),
                                   &errorMessage);

    if (!m_database->migrate(&errorMessage, [this](const QString &name, int processed, int total) {
            emit stage(name, processed, total);
        })) {
        m_summary.error = errorMessage;
    }
    if (!m_summary.error.isEmpty()) {
        m_running = false;
        emit finished(m_summary);
        return;
    }
    // Auto-update from INPX: newest catalog next to the library, applied once per version.
    // Loading a full Librusec catalog takes ~25 s, so it runs on its own thread/connection.
    emit stage(QStringLiteral("catalog"), 0, 0);
    const QString databasePath = m_database->databasePath();
    const QString libraryPath = m_job.libraryPath;
    auto *result = new Inpx::SyncResult;
    auto *error = new QString;
    auto *ok = new bool(false);
    QThread *thread = QThread::create([=]() {
        BookDatabase connection;
        *ok = connection.open(databasePath, error)
            && Inpx::syncCatalog(connection, libraryPath, false, result, error);
    });
    connect(thread, &QThread::finished, this, [this, thread, result, error, ok]() {
        if (*ok) {
            m_summary.catalogPath = result->inpxPath;
            m_summary.catalogUpdated = result->skipped ? -1 : result->updatedBooks;
        } else {
            m_summary.warnings << QStringLiteral("INPX: %1").arg(*error);
        }
        delete result;
        delete error;
        delete ok;
        thread->deleteLater();
        m_running = false;
        emit finished(m_summary);
    });
    thread->start();
}
