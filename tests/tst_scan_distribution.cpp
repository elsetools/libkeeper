#include <QSet>
#include <QTemporaryDir>
#include <QTest>

#include <QTemporaryFile>
#include <QFile>
#include <QDir>

#include "scan_distribution.h"

class TestScanDistribution : public QObject {
    Q_OBJECT

private slots:
    void normalizeAndUniqueFiles_usesCanonicalPath();
    void splitFilesByThread_distributesWithoutOverlap();

private:
    static QString writeTempFile(const QString &path)
    {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly)) {
            return {};
        }
        file.write("sample");
        return path;
    }
};

void TestScanDistribution::normalizeAndUniqueFiles_usesCanonicalPath()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QDir dir(tempDir.path());
    QVERIFY(dir.mkpath(QStringLiteral("books")));
    const QString physicalPath = dir.filePath(QStringLiteral("books/story.fb2"));
    QCOMPARE(writeTempFile(physicalPath), physicalPath);
    const QString alternatePath = dir.filePath(QStringLiteral("books/../books/story.fb2"));
    const QString duplicatePath = dir.filePath(QStringLiteral("books/./story.fb2"));

    QStringList input;
    input << physicalPath;
    input << alternatePath;
    input << duplicatePath;

    const QStringList normalized = ScanDistribution::normalizeAndUniqueFiles(input);
    QCOMPARE(normalized.size(), 1);
    QCOMPARE(normalized.first(), QFileInfo(physicalPath).canonicalFilePath());
}

void TestScanDistribution::splitFilesByThread_distributesWithoutOverlap()
{
    QStringList input;
    input << QStringLiteral("a.fb2")
          << QStringLiteral("b.fb2")
          << QStringLiteral("a.fb2")
          << QStringLiteral("c.fb2")
          << QStringLiteral("d.fb2")
          << QStringLiteral("e.fb2")
          << QStringLiteral("b.fb2");
    const QStringList unique = ScanDistribution::normalizeAndUniqueFiles(input);

    const auto assigned = ScanDistribution::splitFilesByThread(unique, 3);

    int totalAssigned = 0;
    QSet<QString> assignedSet;
    for (const auto &batch : assigned) {
        totalAssigned += batch.size();
        for (const QString &path : batch) {
            QVERIFY(!assignedSet.contains(path));
            assignedSet.insert(path);
            QVERIFY(unique.contains(path));
        }
    }

    QCOMPARE(totalAssigned, unique.size());
    QCOMPARE(assignedSet.size(), unique.size());
    QCOMPARE(assigned.size(), 3);
}

QTEST_APPLESS_MAIN(TestScanDistribution)

#include "tst_scan_distribution.moc"
