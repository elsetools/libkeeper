#include "archive_scanner.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryFile>
#include <QXmlStreamReader>

namespace {

const QChar kNestedArchiveSeparator(0x1f);

QString normalizeWhitespace(const QString &value)
{
    QString normalized = value;
    normalized.replace(QChar::Tabulation, QChar::Space);
    return normalized.simplified();
}

int parseYear(const QString &text)
{
    const QRegularExpression yearRegexp(QStringLiteral("\\d{4}"));
    const QRegularExpressionMatch match = yearRegexp.match(text);
    if (match.hasMatch()) {
        return match.captured(0).toInt();
    }
    return 0;
}

QString uniqueDestination(const QString &destinationPath)
{
    if (!QFileInfo::exists(destinationPath)) {
        return destinationPath;
    }

    const QFileInfo info(destinationPath);
    const QString directory = info.absolutePath();
    const QString baseName = info.completeBaseName();
    const QString suffix = info.completeSuffix();

    for (int index = 1; index < 10000; ++index) {
        const QString candidateName = suffix.isEmpty()
            ? QStringLiteral("%1_%2").arg(baseName).arg(index)
            : QStringLiteral("%1_%2.%3").arg(baseName).arg(index).arg(suffix);
        const QString candidatePath = QDir(directory).filePath(candidateName);
        if (!QFileInfo::exists(candidatePath)) {
            return candidatePath;
        }
    }

    return destinationPath;
}

QString uniqueSubPath(const QString &destinationPath)
{
    return uniqueDestination(destinationPath);
}

QStringList splitEntryChain(const QString &entryPath)
{
    if (entryPath.isEmpty()) {
        return {};
    }
    return entryPath.split(kNestedArchiveSeparator, Qt::SkipEmptyParts);
}

QString joinEntryChain(const QStringList &entries)
{
    return entries.join(kNestedArchiveSeparator);
}

QString displayEntryChain(const QString &entryPath)
{
    return splitEntryChain(entryPath).join(QStringLiteral(" :: "));
}

QString leafEntryFromChain(const QString &entryPath)
{
    const QStringList entries = splitEntryChain(entryPath);
    return entries.isEmpty() ? QString() : entries.constLast();
}

// unzip prints multi-line diagnostics; keep a single readable line.
QString compactProcessError(const QString &stderrText)
{
    QStringList kept;
    for (const QString &line : stderrText.split(QChar::LineFeed, Qt::SkipEmptyParts)) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty() && !trimmed.startsWith(QLatin1Char('['))) {
            kept << trimmed;
        }
    }
    const QString joined = kept.join(QLatin1Char(' ')).simplified();
    const int sentenceEnd = joined.indexOf(QStringLiteral(". "));
    if (sentenceEnd > 0 && sentenceEnd < 300) {
        return joined.left(sentenceEnd + 1);
    }
    return joined.left(300);
}

ScannedArchiveRecord fileRecord(const QString &absolutePath, const QString &relativePath)
{
    const QFileInfo info(absolutePath);
    ScannedArchiveRecord record;
    record.pathToArchive = relativePath;
    record.absolutePath = absolutePath;
    record.fileSize = info.size();
    record.modifiedTime = info.lastModified().toSecsSinceEpoch();
    return record;
}

QString canonicalScannablePath(const QString &path)
{
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    return canonical.isEmpty() ? info.absoluteFilePath() : canonical;
}

bool shouldScanArchive(const QString &relativePath, const QStringList &archivesToScan)
{
    if (archivesToScan.isEmpty()) {
        return true;
    }
    return archivesToScan.contains(relativePath);
}

bool writeTempArchive(const QByteArray &archiveData, QTemporaryFile &temporaryFile, QString *errorMessage)
{
    if (!temporaryFile.open()) {
        if (errorMessage) {
            *errorMessage = temporaryFile.errorString();
        }
        return false;
    }

    if (temporaryFile.write(archiveData) == -1) {
        if (errorMessage) {
            *errorMessage = temporaryFile.errorString();
        }
        return false;
    }

    temporaryFile.flush();
    return true;
}

QByteArray readNestedBookBytes(const QString &archivePath, const QStringList &entryChain, QString *errorMessage)
{
    if (entryChain.isEmpty()) {
        return ArchiveScanner::readBookBytes(archivePath, QString(), errorMessage);
    }

    QString localError;
    QByteArray currentPayload = ArchiveScanner::readBookBytes(archivePath, entryChain.first(), &localError);
    if (!localError.isEmpty()) {
        if (errorMessage) {
            *errorMessage = localError;
        }
        return {};
    }

    for (int index = 1; index < entryChain.size(); ++index) {
        QTemporaryFile tempFile(QDir::temp().filePath(QStringLiteral("fb2lib-export-XXXXXX.zip")));
        tempFile.setAutoRemove(true);
        if (!writeTempArchive(currentPayload, tempFile, &localError)) {
            if (errorMessage) {
                *errorMessage = localError;
            }
            return {};
        }

        if (!tempFile.seek(0)) {
            if (errorMessage) {
                *errorMessage = tempFile.errorString();
            }
            return {};
        }

        currentPayload = ArchiveScanner::readBookBytes(tempFile.fileName(), entryChain.at(index), &localError);
        if (!localError.isEmpty()) {
            if (errorMessage) {
                *errorMessage = localError;
            }
            return {};
        }
    }

    return currentPayload;
}

void collectArchiveEntries(const QString &archivePath,
                          const QString &archiveRelativePath,
                          const QString &archiveAbsolutePath,
                          bool *fullyScanned,
                          ScanResult *result,
                          int *totalBooks,
                          int *yearAdded);

void collectArchiveBytes(const QByteArray &archiveData,
                        const QString &rootArchiveRelativePath,
                        const QString &rootArchiveAbsolutePath,
                        const QStringList &currentEntries,
                        ScanResult *result,
                        int *totalBooks,
                        bool *fullyScanned,
                        int yearAdded)
{
    QTemporaryFile tempFile(QDir::temp().filePath(QStringLiteral("fb2lib-nested-XXXXXX.zip")));
    tempFile.setAutoRemove(true);
    QString errorMessage;
    if (!writeTempArchive(archiveData, tempFile, &errorMessage)) {
        if (fullyScanned) {
            *fullyScanned = false;
        }
        result->warnings << QStringLiteral("%1 (%2): %3")
                            .arg(rootArchiveRelativePath, currentEntries.join(QStringLiteral(" :: ")), errorMessage);
        return;
    }

    if (!tempFile.seek(0)) {
        if (fullyScanned) {
            *fullyScanned = false;
        }
        result->warnings << QStringLiteral("%1 (%2): %3")
                            .arg(rootArchiveRelativePath, currentEntries.join(QStringLiteral(" :: ")), tempFile.errorString());
        return;
    }

    const QStringList entries = ArchiveScanner::listArchiveEntries(tempFile.fileName(), &errorMessage);
    if (!errorMessage.isEmpty()) {
        if (fullyScanned) {
            *fullyScanned = false;
        }
        errorMessage.replace(tempFile.fileName() + QStringLiteral(": "), QString());
        errorMessage.replace(tempFile.fileName(), QStringLiteral("<nested archive>"));
        result->warnings << QStringLiteral("%1 (%2): %3")
                            .arg(rootArchiveRelativePath, currentEntries.join(QStringLiteral(" :: ")), errorMessage);
        return;
    }

    for (const QString &entry : entries) {
        if (!ArchiveScanner::isFb2File(entry) && !ArchiveScanner::isArchiveFile(entry)) {
            continue;
        }

        QString readError;
        const QByteArray payload = ArchiveScanner::readBookBytes(tempFile.fileName(), entry, &readError);
        if (!readError.isEmpty()) {
            if (fullyScanned) {
                *fullyScanned = false;
            }
            QStringList chain = currentEntries;
            chain << entry;
            result->warnings << QStringLiteral("%1 (%2): %3")
                                        .arg(rootArchiveRelativePath, chain.join(QStringLiteral(" :: ")), readError);
            continue;
        }

        if (ArchiveScanner::isFb2File(entry)) {
            QStringList chain = currentEntries;
            chain << entry;
            BookRecord record = ArchiveScanner::parseFb2(payload, rootArchiveAbsolutePath, joinEntryChain(chain));
            if (!record.title.isEmpty() || !record.author.isEmpty()) {
                record.archivePath = rootArchiveAbsolutePath;
                record.entryPath = joinEntryChain(chain);
                record.yearAddedToLibrary = yearAdded;
                result->books << record;
                ++(*totalBooks);
            }
            continue;
        }

        QStringList nestedChain = currentEntries;
        nestedChain << entry;
        collectArchiveBytes(payload, rootArchiveRelativePath, rootArchiveAbsolutePath, nestedChain, result, totalBooks, fullyScanned, yearAdded);
    }
}

void collectArchiveEntries(const QString &archivePath,
                          const QString &archiveRelativePath,
                          const QString &archiveAbsolutePath,
                          bool *fullyScanned,
                          ScanResult *result,
                          int *totalBooks,
                          int *yearAdded)
{
    QString errorMessage;
    const QStringList entries = ArchiveScanner::listArchiveEntries(archivePath, &errorMessage);
    if (!errorMessage.isEmpty()) {
        if (fullyScanned) {
            *fullyScanned = false;
        }
        result->warnings << errorMessage;
        return;
    }

    for (const QString &entry : entries) {
        if (!ArchiveScanner::isFb2File(entry) && !ArchiveScanner::isArchiveFile(entry)) {
            continue;
        }

        const QStringList entryChain;
        QString readError;
        const QByteArray payload = ArchiveScanner::readBookBytes(archivePath, entry, &readError);
        if (!readError.isEmpty()) {
            if (fullyScanned) {
                *fullyScanned = false;
            }
            result->warnings << QStringLiteral("%1 (%2): %3").arg(archiveRelativePath, entry, readError);
            continue;
        }

        if (ArchiveScanner::isFb2File(entry)) {
            BookRecord record = ArchiveScanner::parseFb2(payload, archiveAbsolutePath, entry);
            if (!record.title.isEmpty() || !record.author.isEmpty()) {
                record.archivePath = archivePath;
                record.entryPath = entry;
                record.yearAddedToLibrary = *yearAdded;
                result->books << record;
                ++(*totalBooks);
            }
            continue;
        }

        collectArchiveBytes(payload, archiveRelativePath, archiveAbsolutePath, {entry}, result, totalBooks, fullyScanned, *yearAdded);
    }
}

} // namespace

ScanResult ArchiveScanner::scanDirectory(const QString &directoryPath, const QStringList &archivesToScan)
{
    return ArchiveScanner::scanDirectoryWithProgress(directoryPath, archivesToScan, {});
}

QStringList ArchiveScanner::listScannableFiles(const QString &directoryPath, const QStringList &archivesToScan)
{
    QStringList filesToScan;
    QSet<QString> seenFiles;
    const bool partialScan = !archivesToScan.isEmpty();
    const QDir rootDirectory(directoryPath);

    QDirIterator it(directoryPath, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString filePath = it.next();
        const QString normalizedPath = canonicalScannablePath(filePath);
        if (normalizedPath.isEmpty() || seenFiles.contains(normalizedPath)) {
            continue;
        }
        seenFiles.insert(normalizedPath);

        if (isFb2File(filePath)) {
            if (!partialScan) {
                filesToScan << normalizedPath;
            }
            continue;
        }

        if (!isArchiveFile(filePath)) {
            continue;
        }

        const QString relativeArchive = rootDirectory.relativeFilePath(filePath);
        if (shouldScanArchive(relativeArchive, archivesToScan)) {
            filesToScan << normalizedPath;
        }
    }

    filesToScan.sort();
    return filesToScan;
}

ScanResult ArchiveScanner::scanFiles(const QString &directoryPath,
                                    const QStringList &filesToScan,
                                    const std::function<bool(int, int, const QString &)> &progressCallback)
{
    ScanResult result;
    const bool canUseUnzip = unzipAvailable();
    int currentYear = QDateTime::currentDateTime().date().year();
    const QDir rootDirectory(canonicalDirectory(directoryPath));

    const int totalFiles = filesToScan.size();
    int processedFiles = 0;
    for (const QString &filePath : filesToScan) {
        ++processedFiles;
        if (progressCallback && !progressCallback(processedFiles, totalFiles, filePath)) {
            return result;
        }

        ScannedArchiveRecord fileState = fileRecord(filePath, rootDirectory.relativeFilePath(filePath));

        if (isFb2File(filePath)) {
            QFile file(filePath);
            if (!file.open(QIODevice::ReadOnly)) {
                result.warnings << QStringLiteral("%1: %2").arg(filePath, file.errorString());
                fileState.fullyScanned = false;
                result.scannedArchives << fileState;
                continue;
            }

            BookRecord record = parseFb2(file.readAll(), filePath, QString());
            record.yearAddedToLibrary = currentYear;
            if (!record.title.isEmpty() || !record.author.isEmpty()) {
                record.archivePath = filePath;
                record.entryPath.clear();
                result.books << record;
                fileState.booksCount = 1;
            }
            fileState.fullyScanned = true;
            result.scannedArchives << fileState;
            continue;
        }

        if (!isArchiveFile(filePath)) {
            continue;
        }

        if (!canUseUnzip) {
            result.warnings << QStringLiteral("%1: unzip is not available").arg(filePath);
            continue;
        }

        int booksCount = 0;
        bool fullyScanned = true;
        collectArchiveEntries(filePath, fileState.pathToArchive, filePath, &fullyScanned, &result, &booksCount, &currentYear);
        fileState.booksCount = booksCount;
        fileState.fullyScanned = fullyScanned;
        result.scannedArchives << fileState;
    }

    return result;
}

QString ArchiveScanner::canonicalDirectory(const QString &directoryPath)
{
    const QFileInfo info(directoryPath);
    const QString canonical = info.canonicalFilePath();
    return canonical.isEmpty() ? QDir::cleanPath(info.absoluteFilePath()) : canonical;
}

IncrementalScanPlan ArchiveScanner::planIncrementalScan(const QString &directoryPath,
                                                        const QHash<QString, KnownFileState> &knownFiles,
                                                        QList<ScannedArchiveRecord> *metadataBackfill)
{
    IncrementalScanPlan plan;
    const QDir rootDirectory(canonicalDirectory(directoryPath));
    QSet<QString> seenRelative;

    for (const QString &absolutePath : listScannableFiles(rootDirectory.path())) {
        const QString relativePath = rootDirectory.relativeFilePath(absolutePath);
        seenRelative.insert(relativePath);

        const auto known = knownFiles.constFind(relativePath);
        if (known == knownFiles.constEnd()) {
            plan.newFiles << absolutePath;
            continue;
        }

        const QFileInfo info(absolutePath);
        const qint64 size = info.size();
        const qint64 mtime = info.lastModified().toSecsSinceEpoch();
        const bool hasMetadata = known->fileSize >= 0 && known->modifiedTime >= 0;
        if (hasMetadata && (known->fileSize != size || known->modifiedTime != mtime)) {
            plan.changedFiles << absolutePath;
            continue;
        }

        if (!hasMetadata && metadataBackfill) {
            ScannedArchiveRecord record = fileRecord(absolutePath, relativePath);
            record.fullyScanned = known->fullyScanned;
            metadataBackfill->append(record);
        }

        if (!known->fullyScanned) {
            plan.retryFiles << absolutePath;
            continue;
        }
        ++plan.unchangedCount;
    }

    for (auto it = knownFiles.constBegin(); it != knownFiles.constEnd(); ++it) {
        if (!seenRelative.contains(it.key())) {
            plan.missingFiles << it.key();
        }
    }
    plan.missingFiles.sort();
    return plan;
}

ScanResult ArchiveScanner::scanDirectoryWithProgress(const QString &directoryPath,
                                                    const QStringList &archivesToScan,
                                                    const std::function<bool(int, int, const QString &)> &progressCallback)
{
    const QStringList filesToScan = listScannableFiles(directoryPath, archivesToScan);
    return scanFiles(directoryPath, filesToScan, progressCallback);
}

bool ArchiveScanner::exportBook(const BookRecord &record, const QString &destinationPath, QString *errorMessage)
{
    const QString finalPath = uniqueSubPath(destinationPath);

    if (record.entryPath.isEmpty()) {
        QDir().mkpath(QFileInfo(finalPath).absolutePath());
        QFile source(record.archivePath);
        if (!source.copy(finalPath)) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("%1: %2").arg(record.archivePath, source.errorString());
            }
            return false;
        }
        return true;
    }

    if (!unzipAvailable()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("unzip is not available");
        }
        return false;
    }

    QString readError;
    const QByteArray payload = readNestedBookBytes(record.archivePath, splitEntryChain(record.entryPath), &readError);
    if (!readError.isEmpty()) {
        if (errorMessage) {
            *errorMessage = readError;
        }
        return false;
    }

    QDir().mkpath(QFileInfo(finalPath).absolutePath());
    QFile output(finalPath);
    if (!output.open(QIODevice::WriteOnly)) {
        if (errorMessage) {
            *errorMessage = output.errorString();
        }
        return false;
    }

    if (output.write(payload) == -1) {
        if (errorMessage) {
            *errorMessage = output.errorString();
        }
        return false;
    }

    return true;
}

QString ArchiveScanner::displayEntryPath(const QString &entryPath)
{
    return displayEntryChain(entryPath);
}

QString ArchiveScanner::leafEntryName(const QString &entryPath)
{
    return leafEntryFromChain(entryPath);
}

bool ArchiveScanner::isArchiveFile(const QString &filePath)
{
    return filePath.endsWith(QStringLiteral(".zip"), Qt::CaseInsensitive);
}

bool ArchiveScanner::isFb2File(const QString &filePath)
{
    return filePath.endsWith(QStringLiteral(".fb2"), Qt::CaseInsensitive);
}

bool ArchiveScanner::unzipAvailable()
{
    return QProcess::execute(QStringLiteral("unzip"), {QStringLiteral("-v")}) == 0;
}

QStringList ArchiveScanner::listArchiveEntries(const QString &archivePath, QString *errorMessage)
{
    QProcess process;
    process.start(QStringLiteral("unzip"), {QStringLiteral("-Z1"), archivePath});
    process.waitForFinished();

    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("%1: %2")
                .arg(archivePath, compactProcessError(QString::fromLocal8Bit(process.readAllStandardError())));
        }
        return {};
    }

    const QString output = QString::fromUtf8(process.readAllStandardOutput());
    return output.split(QChar::LineFeed, Qt::SkipEmptyParts);
}

QByteArray ArchiveScanner::readBookBytes(const QString &archivePath, const QString &entryPath, QString *errorMessage)
{
    if (entryPath.isEmpty()) {
        QFile file(archivePath);
        if (!file.open(QIODevice::ReadOnly)) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("%1: %2").arg(archivePath, file.errorString());
            }
            return {};
        }
        return file.readAll();
    }

    QProcess process;
    process.start(QStringLiteral("unzip"), {QStringLiteral("-p"), archivePath, entryPath});
    process.waitForFinished();

    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("%1 (%2): %3")
                .arg(archivePath, entryPath, compactProcessError(QString::fromLocal8Bit(process.readAllStandardError())));
        }
        return {};
    }

    return process.readAllStandardOutput();
}

BookRecord ArchiveScanner::parseFb2(const QByteArray &data, const QString &archivePath, const QString &entryPath)
{
    BookRecord record;
    record.archivePath = archivePath;
    record.entryPath = entryPath;

    QXmlStreamReader xml(data);
    bool inTitleInfo = false;
    bool inPublishInfo = false;
    bool inAuthor = false;
    QString firstName;
    QString middleName;
    QString lastName;
    QStringList authors;
    QStringList genres;

    while (!xml.atEnd()) {
        xml.readNext();

        if (xml.isStartElement()) {
            const auto name = xml.name();
            if (name == QStringLiteral("title-info")) {
                inTitleInfo = true;
                continue;
            }

            if (name == QStringLiteral("publish-info")) {
                inPublishInfo = true;
                continue;
            }

            if (!inTitleInfo && !inPublishInfo) {
                continue;
            }

            if (name == QStringLiteral("author")) {
                inAuthor = true;
                firstName.clear();
                middleName.clear();
                lastName.clear();
                continue;
            }

            if (!inAuthor && name == QStringLiteral("book-title")) {
                record.title = normalizeWhitespace(xml.readElementText(QXmlStreamReader::SkipChildElements));
                continue;
            }

            if (!inAuthor && name == QStringLiteral("genre")) {
                const QString genre = normalizeWhitespace(xml.readElementText(QXmlStreamReader::SkipChildElements));
                if (!genre.isEmpty() && !genres.contains(genre)) {
                    genres << genre;
                }
                continue;
            }

            if (!inAuthor && name == QStringLiteral("lang")) {
                record.language = normalizeWhitespace(xml.readElementText(QXmlStreamReader::SkipChildElements));
                continue;
            }

            if (!inAuthor && name == QStringLiteral("date")) {
                if (record.yearOfPublication == 0) {
                    record.yearOfPublication = parseYear(xml.readElementText(QXmlStreamReader::SkipChildElements));
                }
                continue;
            }

            if (name == QStringLiteral("sequence")) {
                record.series = xml.attributes().value(QStringLiteral("name")).toString();
                continue;
            }

            if (inAuthor && name == QStringLiteral("first-name")) {
                firstName = normalizeWhitespace(xml.readElementText(QXmlStreamReader::SkipChildElements));
                continue;
            }

            if (inAuthor && name == QStringLiteral("middle-name")) {
                middleName = normalizeWhitespace(xml.readElementText(QXmlStreamReader::SkipChildElements));
                continue;
            }

            if (inAuthor && name == QStringLiteral("last-name")) {
                lastName = normalizeWhitespace(xml.readElementText(QXmlStreamReader::SkipChildElements));
                continue;
            }
        }

        if (xml.isEndElement()) {
            const auto name = xml.name();
            if (name == QStringLiteral("author") && inAuthor) {
                inAuthor = false;
                const QString fullName = normalizeWhitespace(QStringLiteral("%1 %2 %3").arg(firstName, middleName, lastName));
                if (!fullName.isEmpty() && !authors.contains(fullName)) {
                    authors << fullName;
                }
                continue;
            }

            if (name == QStringLiteral("title-info")) {
                inTitleInfo = false;
            }

            if (name == QStringLiteral("publish-info")) {
                inPublishInfo = false;
            }
        }
    }

    record.author = authors.join(QStringLiteral(", "));
    record.genre = genres.join(QStringLiteral(", "));

    if (record.title.isEmpty()) {
        record.title = entryPath.isEmpty() ? QFileInfo(archivePath).completeBaseName() : QFileInfo(entryPath).completeBaseName();
    }

    return record;
}
