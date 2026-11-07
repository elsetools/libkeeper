#include "scan_distribution.h"

#include <QFileInfo>
#include <QSet>

namespace {

QString resolveCanonicalPath(const QString &path)
{
    const QFileInfo fileInfo(path);
    const QString canonical = fileInfo.canonicalFilePath();
    if (!canonical.isEmpty()) {
        return canonical;
    }
    return fileInfo.absoluteFilePath();
}

} // namespace

namespace ScanDistribution {

QStringList normalizeAndUniqueFiles(const QStringList &files)
{
    QStringList normalized;
    normalized.reserve(files.size());

    QSet<QString> seen;
    for (const QString &path : files) {
        const QString normalizedPath = resolveCanonicalPath(path);
        if (normalizedPath.isEmpty()) {
            continue;
        }
        if (seen.contains(normalizedPath)) {
            continue;
        }
        seen.insert(normalizedPath);
        normalized << normalizedPath;
    }

    return normalized;
}

QVector<QStringList> splitFilesByThread(const QStringList &files, int threadCount)
{
    const int normalizedThreads = qMax(1, threadCount);
    QVector<QStringList> filesByThread(normalizedThreads);
    for (int i = 0; i < files.size(); ++i) {
        filesByThread[i % normalizedThreads] << files.at(i);
    }
    return filesByThread;
}

} // namespace ScanDistribution

