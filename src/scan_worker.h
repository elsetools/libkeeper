#pragma once

#include "archive_scanner.h"

#include <QObject>
#include <atomic>

class ScanWorker : public QObject {
    Q_OBJECT

public:
    explicit ScanWorker(int threadIndex,
                        const QString &archiveFolder,
                        const QStringList &filesToScan,
                        QObject *parent = nullptr);
    void requestStop();
    void requestCancel();

    int threadIndex() const;

public slots:
    void start();

signals:
    void progressUpdated(int threadIndex, int processedFiles, int totalFiles, const QString &currentFile);
    void finished(const ScanResult &scanResult);
    void canceled();
    void stopped(const ScanResult &scanResult);

private:
    enum class ScanMode { None, Stop, Cancel };

    int m_threadIndex;
    QString m_archiveFolder;
    QStringList m_filesToScan;
    std::atomic<ScanMode> m_mode;
};
