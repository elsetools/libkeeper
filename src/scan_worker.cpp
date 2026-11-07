#include "scan_worker.h"

ScanWorker::ScanWorker(int threadIndex, const QString &archiveFolder, const QStringList &filesToScan, QObject *parent)
    : QObject(parent)
    , m_threadIndex(threadIndex)
    , m_archiveFolder(archiveFolder)
    , m_filesToScan(filesToScan)
{
}

int ScanWorker::threadIndex() const
{
    return m_threadIndex;
}

void ScanWorker::requestStop()
{
    m_interrupt.store(true);
}

void ScanWorker::requestCancel()
{
    m_interrupt.store(true);
}

void ScanWorker::start()
{
    const auto onProgress = [this](int processedFiles, int totalFiles, const QString &currentFile) {
        emit progressUpdated(m_threadIndex, processedFiles, totalFiles, currentFile);
        return !m_interrupt.load();
    };
    const auto onFile = [this](const ScannedArchiveRecord &file, const QList<BookRecord> &books,
                               const QStringList &warnings) {
        emit fileScanned(m_threadIndex, file, books, warnings);
    };
    ArchiveScanner::scanFiles(m_archiveFolder, m_filesToScan, onProgress, onFile);
    emit done(m_threadIndex, m_interrupt.load());
}
