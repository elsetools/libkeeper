#pragma once

#include "archive_scanner.h"

#include <QObject>
#include <atomic>

// Scans its share of files in a worker thread and emits one fileScanned() per finished
// source file, so the GUI thread can write results to SQLite incrementally.
class ScanWorker : public QObject {
    Q_OBJECT

public:
    explicit ScanWorker(int threadIndex,
                        const QString &archiveFolder,
                        const QStringList &filesToScan,
                        QObject *parent = nullptr);
    void requestStop();    // finish the current file, keep results
    void requestCancel();  // finish the current file, results will be discarded

    int threadIndex() const;

public slots:
    void start();

signals:
    void progressUpdated(int threadIndex, int processedFiles, int totalFiles, const QString &currentFile);
    void fileScanned(int threadIndex, const ScannedArchiveRecord &file, const QList<BookRecord> &books,
                     const QStringList &warnings);
    void done(int threadIndex, bool interrupted);

private:
    int m_threadIndex;
    QString m_archiveFolder;
    QStringList m_filesToScan;
    std::atomic<bool> m_interrupt{false};
};
