#pragma once

#include <QStringList>
#include <QVector>

namespace ScanDistribution {

QStringList normalizeAndUniqueFiles(const QStringList &files);
QVector<QStringList> splitFilesByThread(const QStringList &files, int threadCount);

} // namespace ScanDistribution

