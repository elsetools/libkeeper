#include "archive_scanner.h"

#include "book_content.h"
#include "document_formats.h"
#include "zip_reader.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QXmlStreamReader>

namespace {

const QChar kNestedArchiveSeparator(0x1f);
const int kMaxAnnotationLength = 4000;
const int kMaxNestingDepth = 4;

QString normalizeWhitespace(const QString &value)
{
    QString normalized = value;
    normalized.replace(QChar::Tabulation, QChar::Space);
    return normalized.simplified();
}

int parseYear(const QString &text)
{
    static const QRegularExpression yearRegexp(QStringLiteral("(?<!\\d)(\\d{4})(?!\\d)"));
    const QRegularExpressionMatch match = yearRegexp.match(text);
    if (match.hasMatch()) {
        const int year = match.captured(1).toInt();
        if (year >= 1 && year <= 2200) {
            return year;
        }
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
    // "name.fb2.zip" → base "name", suffix "fb2.zip"
    const QString fileName = info.fileName();
    const qsizetype dot = fileName.indexOf(QLatin1Char('.'));
    const QString baseName = dot > 0 ? fileName.left(dot) : fileName;
    const QString suffix = dot > 0 ? fileName.mid(dot + 1) : QString();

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
    return archivesToScan.isEmpty() || archivesToScan.contains(relativePath);
}

// "81280.fb2" → "81280" (Librusec/Flibusta ids are numeric file names)
QString libIdFromEntry(const QString &entryOrPath)
{
    const QString leaf = QFileInfo(entryOrPath.section(kNestedArchiveSeparator, -1)).completeBaseName();
    static const QRegularExpression digits(QStringLiteral("^\\d+$"));
    return digits.match(leaf).hasMatch() ? leaf : QString();
}

// PDF, DjVu, MOBI, … : embedded metadata, completed from the file name ("Author - Title - Year")
// and its folders. `device` is open; `relativePath` is the file's path inside the library.
BookRecord parseDocument(const QString &format, QIODevice *device, const QString &relativePath)
{
    const DocumentFormats::Metadata meta = DocumentFormats::readMetadata(format, device);
    const DocumentFormats::NameInfo name = DocumentFormats::parseFileName(relativePath);
    BookRecord record;
    record.format = format;
    record.title = !meta.title.isEmpty() ? meta.title
                   : !name.title.isEmpty() ? name.title
                                           : QFileInfo(relativePath).completeBaseName();
    record.authors = !meta.authors.isEmpty() ? meta.authors : name.authors;
    record.author = record.authors.join(QStringLiteral(", "));
    record.yearOfPublication = meta.year > 0 ? meta.year : name.year;
    record.series = name.series;
    record.seriesNumber = name.seriesNumber;
    record.language = !meta.language.isEmpty() ? meta.language : DocumentFormats::guessLanguage(record.title);
    record.annotation = meta.annotation.left(kMaxAnnotationLength);
    record.keywords = meta.keywords;
    record.pageCount = meta.pageCount;
    record.bookSize = device->size();
    return record;
}

// Parses one book file (fb2 or epub, chosen by the file name) found at archivePath/entryPath.
BookRecord parseBookFile(const QByteArray &data, const QString &archivePath, const QString &entryPath,
                         QStringList *warnings, const QString &warningLabel)
{
    const QString leaf = entryPath.isEmpty() ? archivePath : ArchiveScanner::leafEntryName(entryPath);
    const QString documentFormat = DocumentFormats::formatOfFile(leaf);
    if (!documentFormat.isEmpty()) {
        QByteArray copy = data;
        QBuffer buffer(&copy);
        buffer.open(QIODevice::ReadOnly);
        BookRecord record = parseDocument(documentFormat, &buffer, warningLabel.section(QStringLiteral(" ("), 0, 0)
                                                                       + QLatin1Char('/') + leaf);
        record.archivePath = archivePath;
        record.entryPath = entryPath;
        return record;
    }
    if (!ArchiveScanner::isEpubFile(leaf)) {
        return ArchiveScanner::parseFb2(data, archivePath, entryPath);
    }
    BookRecord record;
    record.archivePath = archivePath;
    record.entryPath = entryPath;
    record.libId = libIdFromEntry(entryPath.isEmpty() ? archivePath : entryPath);
    QString error;
    if (!BookContent::parseEpub(data, &record, &error) && warnings) {
        *warnings << QStringLiteral("%1: %2").arg(warningLabel, error);
    }
    return record;
}

struct ArchiveScanContext {
    QString relativePath;
    QString absolutePath;
    int yearAdded = 0;
    bool fullyScanned = true;
    QList<BookRecord> books;
    QStringList warnings;
};

void scanZip(ZipReader &zip, const QStringList &chain, ArchiveScanContext &context)
{
    if (zip.salvaged()) {
        context.warnings << QStringLiteral("%1 (%2): central directory damaged, recovered %3 entries from local headers")
                                .arg(context.relativePath,
                                     chain.isEmpty() ? QStringLiteral("/") : chain.join(QStringLiteral(" :: ")))
                                .arg(zip.entries().size());
    }

    for (const ZipEntry &entry : zip.entries()) {
        const bool isBook = ArchiveScanner::isBookFile(entry.name);
        const bool isArchive = ArchiveScanner::isArchiveFile(entry.name);
        if (entry.isDirectory() || (!isBook && !isArchive)) {
            continue;
        }

        QStringList entryChain = chain;
        entryChain << entry.name;

        QString readError;
        const QByteArray payload = zip.read(entry, &readError);
        if (payload.isNull()) {
            context.fullyScanned = false;
            context.warnings << QStringLiteral("%1 (%2): %3")
                                    .arg(context.relativePath, entryChain.join(QStringLiteral(" :: ")), readError);
            continue;
        }

        if (isBook) {
            const QString entryPath = ArchiveScanner::joinEntryPath(entryChain);
            BookRecord record = parseBookFile(payload, context.absolutePath, entryPath, &context.warnings,
                                              QStringLiteral("%1 (%2)").arg(context.relativePath,
                                                                            entryChain.join(QStringLiteral(" :: "))));
            record.archivePath = context.absolutePath;
            record.entryPath = entryPath;
            record.yearAddedToLibrary = context.yearAdded;
            context.books << record;
            continue;
        }

        if (entryChain.size() > kMaxNestingDepth) {
            context.fullyScanned = false;
            context.warnings << QStringLiteral("%1 (%2): nesting too deep")
                                    .arg(context.relativePath, entryChain.join(QStringLiteral(" :: ")));
            continue;
        }

        ZipReader nested;
        QString nestedError;
        if (!nested.openData(payload, &nestedError)) {
            context.fullyScanned = false;
            context.warnings << QStringLiteral("%1 (%2): %3")
                                    .arg(context.relativePath, entryChain.join(QStringLiteral(" :: ")), nestedError);
            continue;
        }
        scanZip(nested, entryChain, context);
    }
}

QString elementText(QXmlStreamReader &xml)
{
    return normalizeWhitespace(xml.readElementText(QXmlStreamReader::IncludeChildElements));
}

} // namespace

ScanResult ArchiveScanner::scanDirectory(const QString &directoryPath, const QStringList &archivesToScan)
{
    return scanDirectoryWithProgress(directoryPath, archivesToScan, {});
}

ScanResult ArchiveScanner::scanDirectoryWithProgress(const QString &directoryPath,
                                                    const QStringList &archivesToScan,
                                                    const ProgressCallback &progressCallback)
{
    return scanFiles(directoryPath, listScannableFiles(directoryPath, archivesToScan), progressCallback);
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
        if (!isBookFile(filePath) && !isArchiveFile(filePath)) {
            continue;
        }
        const QString normalizedPath = canonicalScannablePath(filePath);
        if (normalizedPath.isEmpty() || seenFiles.contains(normalizedPath)) {
            continue;
        }
        seenFiles.insert(normalizedPath);

        if (isBookFile(filePath)) {
            if (!partialScan) {
                filesToScan << normalizedPath;
            }
            continue;
        }
        if (shouldScanArchive(rootDirectory.relativeFilePath(filePath), archivesToScan)) {
            filesToScan << normalizedPath;
        }
    }

    filesToScan.sort();
    return filesToScan;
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

ScanResult ArchiveScanner::scanFiles(const QString &directoryPath,
                                    const QStringList &filesToScan,
                                    const ProgressCallback &progressCallback,
                                    const FileCallback &fileCallback)
{
    ScanResult result;
    const int currentYear = QDateTime::currentDateTime().date().year();
    const QDir rootDirectory(canonicalDirectory(directoryPath));

    const int totalFiles = int(filesToScan.size());
    int processedFiles = 0;
    for (const QString &filePath : filesToScan) {
        if (progressCallback && !progressCallback(processedFiles, totalFiles, filePath)) {
            return result;
        }
        ++processedFiles;

        ScannedArchiveRecord fileState = fileRecord(filePath, rootDirectory.relativeFilePath(filePath));
        QList<BookRecord> books;
        QStringList warnings;

        const QString documentFormat = DocumentFormats::formatOfFile(filePath);
        if (!documentFormat.isEmpty()) {
            // PDF/DjVu can be hundreds of MB: the reader seeks to what it needs.
            QFile file(filePath);
            if (!file.open(QIODevice::ReadOnly)) {
                warnings << QStringLiteral("%1: %2").arg(filePath, file.errorString());
                fileState.fullyScanned = false;
            } else {
                BookRecord record = parseDocument(documentFormat, &file, fileState.pathToArchive);
                record.yearAddedToLibrary = currentYear;
                record.archivePath = filePath;
                record.entryPath.clear();
                books << record;
                fileState.fullyScanned = true;
            }
        } else if (isBookFile(filePath)) {
            QFile file(filePath);
            if (!file.open(QIODevice::ReadOnly)) {
                warnings << QStringLiteral("%1: %2").arg(filePath, file.errorString());
                fileState.fullyScanned = false;
            } else {
                BookRecord record = parseBookFile(file.readAll(), filePath, QString(), &warnings,
                                                  fileState.pathToArchive);
                // Personal folders: FB2/EPUB files with tool-made metadata ("Unknown", year 101)
                // get author/year/title from "Author - Title - Year" file names.
                {
                    const DocumentFormats::NameInfo name = DocumentFormats::parseFileName(fileState.pathToArchive);
                    QStringList authors;
                    for (const QString &author : record.authors.isEmpty()
                                                      ? record.author.split(QStringLiteral(", "), Qt::SkipEmptyParts)
                                                      : record.authors) {
                        if (!DocumentFormats::isJunkAuthorName(author)) {
                            authors << author;
                        }
                    }
                    if (authors.isEmpty() && !name.authors.isEmpty()) {
                        authors = name.authors;
                    }
                    record.authors = authors;
                    record.author = authors.join(QStringLiteral(", "));
                    const int nextYear = QDate::currentDate().year() + 1;
                    if (record.yearOfPublication < 1450 || record.yearOfPublication > nextYear) {
                        record.yearOfPublication = name.year;
                    }
                    if ((record.title.isEmpty() || DocumentFormats::isJunkTitle(record.title)) && !name.title.isEmpty()) {
                        record.title = name.title;
                    }
                }
                record.yearAddedToLibrary = currentYear;
                record.archivePath = filePath;
                record.entryPath.clear();
                books << record;
                fileState.fullyScanned = true;
            }
        } else if (isArchiveFile(filePath)) {
            ArchiveScanContext context;
            context.relativePath = fileState.pathToArchive;
            context.absolutePath = filePath;
            context.yearAdded = currentYear;

            ZipReader zip;
            QString openError;
            if (!zip.openFile(filePath, &openError)) {
                context.fullyScanned = false;
                context.warnings << openError;
            } else {
                scanZip(zip, {}, context);
            }
            books = context.books;
            warnings = context.warnings;
            fileState.fullyScanned = context.fullyScanned;
        } else {
            continue;
        }

        fileState.booksCount = int(books.size());
        result.warnings << warnings;
        if (fileCallback) {
            fileCallback(fileState, books, warnings);
        } else {
            result.books << books;
            result.scannedArchives << fileState;
        }
    }

    if (progressCallback) {
        progressCallback(processedFiles, totalFiles, QString());
    }
    return result;
}

QByteArray ArchiveScanner::readBook(const BookRecord &record, QString *errorMessage)
{
    if (record.entryPath.isEmpty()) {
        QFile file(record.archivePath);
        if (!file.open(QIODevice::ReadOnly)) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("%1: %2").arg(record.archivePath, file.errorString());
            }
            return {};
        }
        return file.readAll();
    }
    return ZipReader::readEntryChain(record.archivePath, splitEntryPath(record.entryPath), errorMessage);
}

bool ArchiveScanner::exportBook(const BookRecord &record, const QString &destinationPath, QString *errorMessage,
                                bool asZip, QString *finalPathOut)
{
    QString target = destinationPath;
    const QString format = record.format.isEmpty() ? QStringLiteral("fb2") : record.format.toLower();
    const bool fb2 = format == QStringLiteral("fb2");
    if (!fb2) {
        // The extension follows the format ("Author/Title.fb2" → "Author/Title.pdf"); never zipped.
        const QFileInfo info(target);
        const QString suffix = info.suffix();
        if (suffix.compare(QStringLiteral("fb2"), Qt::CaseInsensitive) == 0
            || suffix.compare(QStringLiteral("zip"), Qt::CaseInsensitive) == 0) {
            target.chop(suffix.size() + 1);
            if (target.endsWith(QStringLiteral(".fb2"), Qt::CaseInsensitive)) {
                target.chop(4);
            }
        }
        if (!target.endsWith(QLatin1Char('.') + format, Qt::CaseInsensitive)) {
            target += QLatin1Char('.') + format;
        }
        if (record.entryPath.isEmpty()) {
            // A plain file (PDFs can be hundreds of MB): copied, not read into memory.
            const QString finalPath = uniqueDestination(target);
            QDir().mkpath(QFileInfo(finalPath).absolutePath());
            if (!QFile::copy(record.archivePath, finalPath)) {
                if (errorMessage) {
                    *errorMessage = QStringLiteral("%1 → %2: copy failed").arg(record.archivePath, finalPath);
                }
                return false;
            }
            if (finalPathOut) {
                *finalPathOut = finalPath;
            }
            return true;
        }
    }

    QString readError;
    const QByteArray payload = readBook(record, &readError);
    if (payload.isNull()) {
        if (errorMessage) {
            *errorMessage = readError;
        }
        return false;
    }

    QByteArray output = payload;
    if (fb2 && asZip) {
        const QString innerName = QFileInfo(destinationPath).fileName();
        output = ZipWriter::singleEntryZip(innerName, payload, &readError);
        if (output.isEmpty()) {
            if (errorMessage) {
                *errorMessage = readError;
            }
            return false;
        }
        target += QStringLiteral(".zip");
    }

    const QString finalPath = uniqueDestination(target);
    QDir().mkpath(QFileInfo(finalPath).absolutePath());
    QFile file(finalPath);
    if (!file.open(QIODevice::WriteOnly) || file.write(output) != output.size()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("%1: %2").arg(finalPath, file.errorString());
        }
        return false;
    }
    if (finalPathOut) {
        *finalPathOut = finalPath;
    }
    return true;
}

QString ArchiveScanner::uniqueFilePath(const QString &destinationPath)
{
    return uniqueDestination(destinationPath);
}

QString ArchiveScanner::displayEntryPath(const QString &entryPath)
{
    return splitEntryPath(entryPath).join(QStringLiteral(" :: "));
}

QString ArchiveScanner::leafEntryName(const QString &entryPath)
{
    const QStringList entries = splitEntryPath(entryPath);
    return entries.isEmpty() ? QString() : entries.constLast();
}

QStringList ArchiveScanner::splitEntryPath(const QString &entryPath)
{
    if (entryPath.isEmpty()) {
        return {};
    }
    return entryPath.split(kNestedArchiveSeparator, Qt::SkipEmptyParts);
}

QString ArchiveScanner::joinEntryPath(const QStringList &segments)
{
    return segments.join(kNestedArchiveSeparator);
}

bool ArchiveScanner::isArchiveFile(const QString &filePath)
{
    return filePath.endsWith(QStringLiteral(".zip"), Qt::CaseInsensitive);
}

bool ArchiveScanner::isFb2File(const QString &filePath)
{
    return filePath.endsWith(QStringLiteral(".fb2"), Qt::CaseInsensitive);
}

bool ArchiveScanner::isEpubFile(const QString &filePath)
{
    return filePath.endsWith(QStringLiteral(".epub"), Qt::CaseInsensitive);
}

bool ArchiveScanner::isBookFile(const QString &filePath)
{
    return isFb2File(filePath) || isEpubFile(filePath) || !DocumentFormats::formatOfFile(filePath).isEmpty();
}

BookRecord ArchiveScanner::parseFb2(const QByteArray &data, const QString &archivePath, const QString &entryPath)
{
    BookRecord record;
    record.archivePath = archivePath;
    record.entryPath = entryPath;
    record.bookSize = data.size();
    record.format = QStringLiteral("fb2");
    record.libId = libIdFromEntry(entryPath.isEmpty() ? archivePath : entryPath);

    enum class Section { None, TitleInfo, DocumentInfo, PublishInfo };
    Section section = Section::None;
    bool inAuthor = false;
    bool sequenceSeen = false;
    QString firstName, middleName, lastName, nickname;
    int publishYear = 0;

    QXmlStreamReader xml(data);
    while (!xml.atEnd()) {
        xml.readNext();

        if (xml.isStartElement()) {
            const auto name = xml.name();
            if (name == u"title-info") {
                section = Section::TitleInfo;
                continue;
            }
            if (name == u"document-info") {
                section = Section::DocumentInfo;
                continue;
            }
            if (name == u"publish-info") {
                section = Section::PublishInfo;
                continue;
            }
            if (name == u"body" || name == u"binary") {
                break;  // metadata is complete; do not parse the whole book
            }

            if (section == Section::DocumentInfo) {
                if (name == u"id" && record.docId.isEmpty()) {
                    record.docId = elementText(xml);
                }
                continue;
            }

            if (section == Section::PublishInfo) {
                if (name == u"year") {
                    publishYear = parseYear(elementText(xml));
                }
                continue;
            }

            if (section != Section::TitleInfo) {
                continue;
            }

            if (name == u"author") {
                inAuthor = true;
                firstName.clear();
                middleName.clear();
                lastName.clear();
                nickname.clear();
                continue;
            }
            if (inAuthor) {
                if (name == u"first-name") {
                    firstName = elementText(xml);
                } else if (name == u"middle-name") {
                    middleName = elementText(xml);
                } else if (name == u"last-name") {
                    lastName = elementText(xml);
                } else if (name == u"nickname") {
                    nickname = elementText(xml);
                }
                continue;
            }

            if (name == u"book-title") {
                record.title = elementText(xml);
            } else if (name == u"genre") {
                const QString genre = elementText(xml);
                if (!genre.isEmpty() && !record.genres.contains(genre)) {
                    record.genres << genre;
                }
            } else if (name == u"lang") {
                record.language = elementText(xml);
            } else if (name == u"date") {
                const QString value = xml.attributes().value(QStringLiteral("value")).toString();
                const int year = parseYear(value.isEmpty() ? elementText(xml) : value);
                if (record.yearOfPublication == 0) {
                    record.yearOfPublication = year;
                }
            } else if (name == u"sequence" && !sequenceSeen) {
                sequenceSeen = true;
                record.series = normalizeWhitespace(xml.attributes().value(QStringLiteral("name")).toString());
                record.seriesNumber = xml.attributes().value(QStringLiteral("number")).toInt();
            } else if (name == u"annotation") {
                QStringList paragraphs;
                int depth = 1;
                QString current;
                while (!xml.atEnd() && depth > 0) {
                    xml.readNext();
                    if (xml.isStartElement()) {
                        ++depth;
                    } else if (xml.isEndElement()) {
                        --depth;
                        if (xml.name() == u"p" || xml.name() == u"subtitle" || depth == 0) {
                            const QString text = normalizeWhitespace(current);
                            if (!text.isEmpty()) {
                                paragraphs << text;
                            }
                            current.clear();
                        }
                    } else if (xml.isCharacters()) {
                        current += xml.text();
                    }
                }
                record.annotation = paragraphs.join(QLatin1Char('\n')).left(kMaxAnnotationLength);
            } else if (name == u"keywords") {
                record.keywords = elementText(xml);
            }
        } else if (xml.isEndElement()) {
            const auto name = xml.name();
            if (name == u"author" && inAuthor) {
                inAuthor = false;
                QString fullName = normalizeWhitespace(QStringLiteral("%1 %2 %3").arg(firstName, middleName, lastName));
                if (fullName.isEmpty()) {
                    fullName = nickname;
                }
                if (!fullName.isEmpty() && !record.authors.contains(fullName)) {
                    record.authors << fullName;
                }
            } else if (name == u"title-info" || name == u"document-info" || name == u"publish-info") {
                section = Section::None;
            } else if (name == u"description") {
                break;
            }
        }
    }

    // Malformed XML (bad entities, broken encoding): fall back to a regex for the title.
    if (record.title.isEmpty() && xml.hasError()) {
        static const QRegularExpression titleRegexp(QStringLiteral("<book-title>([^<]{1,500})</book-title>"));
        const QRegularExpressionMatch match = titleRegexp.match(QString::fromUtf8(data.left(64 * 1024)));
        if (match.hasMatch()) {
            record.title = normalizeWhitespace(match.captured(1));
        }
    }

    if (record.yearOfPublication == 0) {
        record.yearOfPublication = publishYear;
    }
    record.author = record.authors.join(QStringLiteral(", "));
    record.genre = record.genres.join(QStringLiteral(", "));

    if (record.title.isEmpty()) {
        const QString leaf = entryPath.isEmpty() ? archivePath : leafEntryName(entryPath);
        record.title = QFileInfo(leaf).completeBaseName();
    }
    return record;
}
