#include "scan_worker.h"

ScanWorker::ScanWorker(int threadIndex, const QString &archiveFolder, const QStringList &filesToScan, QObject *parent)
    : QObject(parent)
    , m_threadIndex(threadIndex)
    , m_archiveFolder(archiveFolder)
    , m_filesToScan(filesToScan)
    , m_mode(ScanMode::None)
{
}

int ScanWorker::threadIndex() const
{
    return m_threadIndex;
}

void ScanWorker::requestStop()
{
    m_mode.store(ScanMode::Stop);
}

void ScanWorker::requestCancel()
{
    m_mode.store(ScanMode::Cancel);
}

void ScanWorker::start()
{
    auto onProgress = [this](int processedFiles, int totalFiles, const QString &currentFile) -> bool {
        const ScanMode mode = m_mode.load();
        emit progressUpdated(m_threadIndex, processedFiles, totalFiles, currentFile);
        if (mode == ScanMode::Cancel) {
            return false;
        }
        if (mode == ScanMode::Stop) {
            return false;
        }
        return true;
    };

    const ScanResult result = ArchiveScanner::scanFiles(m_archiveFolder, m_filesToScan, onProgress);
    const ScanMode mode = m_mode.load();

    if (mode == ScanMode::Cancel) {
        emit canceled();
        return;
    }

    if (mode == ScanMode::Stop) {
        emit stopped(result);
        return;
    }

    emit finished(result);
}
