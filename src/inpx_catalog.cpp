#include "inpx_catalog.h"

#include "archive_scanner.h"
#include "book_database.h"
#include "zip_reader.h"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>

namespace {

const QChar kFieldSeparator(0x04);

QString authorDisplayName(const QString &inpxAuthor)
{
    // "Last,First,Middle" → "First Middle Last" (same order the FB2 parser produces)
    const QStringList parts = inpxAuthor.split(QLatin1Char(','));
    const QString last = parts.value(0).trimmed();
    const QString first = parts.value(1).trimmed();
    const QString middle = parts.value(2).trimmed();
    return QStringList{first, middle, last}.join(QLatin1Char(' ')).simplified();
}

QString idFromEntryName(const QString &name)
{
    static const QRegularExpression pattern(QStringLiteral("^(?:.*/)?(\\d+)\\.(fb2|zip)$"),
                                            QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = pattern.match(name);
    return match.hasMatch() ? match.captured(1) : QString();
}

QStringList sortedNumerically(QStringList ids)
{
    std::sort(ids.begin(), ids.end(), [](const QString &a, const QString &b) {
        return a.size() == b.size() ? a < b : a.size() < b.size();
    });
    return ids;
}

} // namespace

QStringList InpxCatalog::defaultFieldOrder()
{
    return {QStringLiteral("AUTHOR"), QStringLiteral("GENRE"), QStringLiteral("TITLE"), QStringLiteral("SERIES"),
            QStringLiteral("SERNO"), QStringLiteral("FILE"), QStringLiteral("SIZE"), QStringLiteral("LIBID"),
            QStringLiteral("DEL"), QStringLiteral("EXT"), QStringLiteral("DATE"), QStringLiteral("LANG"),
            QStringLiteral("LIBRATE"), QStringLiteral("KEYWORDS")};
}

InpxRecord InpxCatalog::parseLine(const QString &line, const QStringList &fieldOrder)
{
    const QStringList fields = line.split(kFieldSeparator);
    const auto field = [&](const char *name) {
        const qsizetype index = fieldOrder.indexOf(QLatin1String(name));
        return index >= 0 ? fields.value(index).trimmed() : QString();
    };

    InpxRecord record;
    for (const QString &author : field("AUTHOR").split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        const QString name = authorDisplayName(author);
        if (!name.isEmpty() && !record.authors.contains(name)) {
            record.authors << name;
        }
    }
    for (const QString &genre : field("GENRE").split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        if (!record.genres.contains(genre.trimmed())) {
            record.genres << genre.trimmed();
        }
    }
    record.title = field("TITLE");
    record.series = field("SERIES");
    record.seriesNumber = int(field("SERNO").toDouble());
    record.file = field("FILE");
    record.size = field("SIZE").toLongLong();
    record.libId = field("LIBID");
    record.deleted = field("DEL") == QStringLiteral("1");
    record.ext = field("EXT").isEmpty() ? QStringLiteral("fb2") : field("EXT");
    record.date = field("DATE");
    record.language = field("LANG");
    record.keywords = field("KEYWORDS");
    record.libRate = qBound(0, field("LIBRATE").toInt(), 5);
    if (record.file.isEmpty()) {
        record.file = record.libId;
    }
    return record;
}

bool InpxCatalog::load(const QString &inpxPath, QString *errorMessage)
{
    m_sourcePath = QFileInfo(inpxPath).absoluteFilePath();
    m_records.clear();
    m_deletedCount = 0;

    ZipReader zip;
    if (!zip.openFile(inpxPath, errorMessage)) {
        return false;
    }

    QStringList fieldOrder = defaultFieldOrder();
    if (zip.findEntry(QStringLiteral("structure.info"))) {
        const QString structure = QString::fromUtf8(zip.read(QStringLiteral("structure.info"), errorMessage)).trimmed();
        const QStringList custom = structure.toUpper().split(QLatin1Char(';'), Qt::SkipEmptyParts);
        if (!custom.isEmpty()) {
            fieldOrder = custom;
        }
    }
    if (zip.findEntry(QStringLiteral("collection.info"))) {
        QString info = QString::fromUtf8(zip.read(QStringLiteral("collection.info"), errorMessage));
        info.remove(QChar(0xfeff));
        m_collectionName = info.section(QLatin1Char('\n'), 0, 0).trimmed();
    }
    if (zip.findEntry(QStringLiteral("version.info"))) {
        m_version = QString::fromUtf8(zip.read(QStringLiteral("version.info"), errorMessage)).trimmed();
    }

    for (const ZipEntry &entry : zip.entries()) {
        if (!entry.name.endsWith(QStringLiteral(".inp"), Qt::CaseInsensitive)) {
            continue;
        }
        QString readError;
        const QByteArray data = zip.read(entry, &readError);
        if (data.isNull()) {
            if (errorMessage) {
                *errorMessage = readError;
            }
            return false;
        }
        const QString inpName = entry.name.compare(QStringLiteral("online.inp"), Qt::CaseInsensitive) == 0
            ? QString()
            : QFileInfo(entry.name).completeBaseName();
        const QStringList lines = QString::fromUtf8(data).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        for (const QString &rawLine : lines) {
            const QString line = rawLine.endsWith(QLatin1Char('\r')) ? rawLine.chopped(1) : rawLine;
            InpxRecord record = parseLine(line, fieldOrder);
            if (record.file.isEmpty()) {
                continue;
            }
            record.inpName = inpName;
            if (record.deleted) {
                ++m_deletedCount;
            }
            m_records.insert(record.file, record);
        }
    }

    if (m_records.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("%1: no .inp records found").arg(inpxPath);
        }
        return false;
    }
    return true;
}

const InpxRecord *InpxCatalog::find(const QString &file) const
{
    const auto it = m_records.constFind(file);
    return it == m_records.constEnd() ? nullptr : &*it;
}

QStringList InpxVerifyReport::archivesToRescan() const
{
    QStringList result;
    for (const InpxArchiveProblem &problem : problems) {
        if (!problem.missingInDb.isEmpty() || !problem.staleInDb.isEmpty()) {
            result << problem.archive;
        }
    }
    return result;
}

QString InpxVerifyReport::toText(int maxIdsPerArchive) const
{
    QStringList lines;
    lines << QStringLiteral("Archives checked: %1").arg(archivesChecked)
          << QStringLiteral("Books in archives: %1").arg(booksInArchives)
          << QStringLiteral("Books in database (with lib id): %1").arg(booksInDb)
          << QStringLiteral("In archive but missing from database: %1").arg(missingInDb)
          << QStringLiteral("In database but no longer in archive: %1").arg(staleInDb)
          << QStringLiteral("In archive but unknown to the INPX catalog: %1").arg(unknownToInpx)
          << QStringLiteral("In catalog (not deleted) but in no archive: %1").arg(catalogOnly);
    if (!unreadableArchives.isEmpty()) {
        lines << QString() << QStringLiteral("Unreadable archives:") << unreadableArchives;
    }
    const auto ids = [maxIdsPerArchive](const QStringList &list) {
        QString text = list.mid(0, maxIdsPerArchive).join(QStringLiteral(", "));
        if (list.size() > maxIdsPerArchive) {
            text += QStringLiteral(" … (+%1)").arg(list.size() - maxIdsPerArchive);
        }
        return text;
    };
    for (const InpxArchiveProblem &problem : problems) {
        if (problem.missingInDb.isEmpty() && problem.staleInDb.isEmpty()) {
            continue;
        }
        lines << QString() << problem.archive;
        if (!problem.missingInDb.isEmpty()) {
            lines << QStringLiteral("  missing in DB: %1").arg(ids(problem.missingInDb));
        }
        if (!problem.staleInDb.isEmpty()) {
            lines << QStringLiteral("  stale in DB: %1").arg(ids(problem.staleInDb));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

QStringList Inpx::bookIdsInArchive(const QString &archivePath, QString *errorMessage, QStringList *entryNames)
{
    ZipReader zip;
    if (!zip.openFile(archivePath, errorMessage)) {
        return {};
    }
    QStringList ids;
    for (const QString &name : zip.entryNames()) {
        const QString id = idFromEntryName(name);
        if (!id.isEmpty()) {
            ids << id;
            if (entryNames) {
                entryNames->append(name);
            }
        }
    }
    return ids;
}

InpxVerifyReport Inpx::verify(const InpxCatalog &catalog, const BookDatabase &database, const QString &libraryPath,
                              const Progress &progress)
{
    InpxVerifyReport report;
    const QString root = ArchiveScanner::canonicalDirectory(libraryPath);
    const QDir rootDir(root);
    const QHash<QString, QSet<QString>> dbIds = database.libIdsByArchive();
    QSet<QString> seenIds;

    QStringList archives;
    for (const QString &path : ArchiveScanner::listScannableFiles(root)) {
        if (ArchiveScanner::isArchiveFile(path)) {
            archives << path;
        }
    }

    int processed = 0;
    for (const QString &archive : archives) {
        if (progress) {
            progress(processed, int(archives.size()));
        }
        ++processed;

        QString error;
        const QStringList ids = bookIdsInArchive(archive, &error);
        if (!error.isEmpty()) {
            report.unreadableArchives << QStringLiteral("%1: %2").arg(rootDir.relativeFilePath(archive), error);
            continue;
        }
        ++report.archivesChecked;
        report.booksInArchives += int(ids.size());

        const QSet<QString> inDb = dbIds.value(archive);
        report.booksInDb += int(inDb.size());
        const QSet<QString> inArchive(ids.cbegin(), ids.cend());

        InpxArchiveProblem problem;
        problem.archive = rootDir.relativeFilePath(archive);
        for (const QString &id : ids) {
            seenIds.insert(id);
            if (!inDb.contains(id)) {
                problem.missingInDb << id;
            }
            if (!catalog.find(id)) {
                problem.unknownToInpx << id;
            }
        }
        for (const QString &id : inDb) {
            if (!inArchive.contains(id)) {
                problem.staleInDb << id;
            }
        }
        problem.missingInDb = sortedNumerically(problem.missingInDb);
        problem.staleInDb = sortedNumerically(problem.staleInDb);
        report.missingInDb += int(problem.missingInDb.size());
        report.staleInDb += int(problem.staleInDb.size());
        report.unknownToInpx += int(problem.unknownToInpx.size());
        if (!problem.missingInDb.isEmpty() || !problem.staleInDb.isEmpty() || !problem.unknownToInpx.isEmpty()) {
            report.problems << problem;
        }
    }

    for (auto it = catalog.records().cbegin(); it != catalog.records().cend(); ++it) {
        if (!it->deleted && !seenIds.contains(it.key())) {
            ++report.catalogOnly;
        }
    }
    if (progress) {
        progress(processed, int(archives.size()));
    }
    return report;
}

bool Inpx::importToDatabase(const InpxCatalog &catalog, BookDatabase &database, const QString &libraryPath,
                            int *importedBooks, QString *errorMessage, const Progress &progress)
{
    const QString root = ArchiveScanner::canonicalDirectory(libraryPath);
    const QDir rootDir(root);
    const int currentYear = QDate::currentDate().year();

    const QStringList files = ArchiveScanner::listScannableFiles(root);
    if (!database.beginBatch(true, errorMessage)) {
        return false;
    }

    int imported = 0;
    int processed = 0;
    for (const QString &path : files) {
        if (progress) {
            progress(processed, int(files.size()));
        }
        ++processed;
        if (!ArchiveScanner::isArchiveFile(path)) {
            continue;  // loose .fb2 files are picked up by the next "Update DB"
        }

        const QFileInfo info(path);
        ScannedArchiveRecord file;
        file.absolutePath = path;
        file.pathToArchive = rootDir.relativeFilePath(path);
        file.fileSize = info.size();
        file.modifiedTime = info.lastModified().toSecsSinceEpoch();
        file.fullyScanned = true;

        QString listError;
        QStringList entryNames;
        const QStringList ids = bookIdsInArchive(path, &listError, &entryNames);
        if (!listError.isEmpty()) {
            file.fullyScanned = false;
        }

        QList<BookRecord> books;
        for (qsizetype i = 0; i < ids.size(); ++i) {
            const InpxRecord *record = catalog.find(ids.at(i));
            if (!record) {
                file.fullyScanned = false;  // let "Update DB → rescan files with errors" parse it
                continue;
            }
            const QString entry = entryNames.at(i);
            BookRecord book;
            book.title = record->title;
            book.authors = record->authors;
            book.genres = record->genres;
            book.author = book.authors.join(QStringLiteral(", "));
            book.genre = book.genres.join(QStringLiteral(", "));
            book.series = record->series;
            book.seriesNumber = record->seriesNumber;
            book.language = record->language;
            book.keywords = record->keywords;
            book.bookSize = record->size;
            book.libId = record->libId.isEmpty() ? record->file : record->libId;
            book.libDate = record->date;
            book.libRate = record->libRate;
            book.format = record->ext.compare(QStringLiteral("epub"), Qt::CaseInsensitive) == 0 ? QStringLiteral("epub")
                                                                                                : QStringLiteral("fb2");
            book.yearAddedToLibrary = currentYear;
            book.archivePath = path;
            // Librusec layout: "81280.zip" holds "81280.fb2"; plain members are used directly.
            book.entryPath = ArchiveScanner::isArchiveFile(entry)
                ? ArchiveScanner::joinEntryPath({entry, QStringLiteral("%1.%2").arg(record->file, record->ext)})
                : entry;
            if (book.title.isEmpty()) {
                book.title = record->file;
            }
            books << book;
        }
        file.booksCount = int(books.size());
        if (!database.writeFile(file, books, root, errorMessage)) {
            database.rollbackBatch();
            return false;
        }
        imported += int(books.size());
    }

    if (!database.commitBatch(errorMessage)) {
        return false;
    }
    database.setDatabaseSetting(QStringLiteral("absoluteLibraryPath"), root, errorMessage);
    if (!catalog.collectionName().isEmpty()) {
        database.setDatabaseSetting(QStringLiteral("inpxCollection"), catalog.collectionName(), errorMessage);
    }
    if (!catalog.sourcePath().isEmpty()) {
        database.setDatabaseSetting(QStringLiteral("inpxPath"), catalog.sourcePath(), errorMessage);
        database.setDatabaseSetting(QStringLiteral("inpxSignature"), catalogSignature(catalog.sourcePath()), errorMessage);
    }
    if (importedBooks) {
        *importedBooks = imported;
    }
    if (progress) {
        progress(processed, int(files.size()));
    }
    return true;
}

QString Inpx::latestCatalog(const QString &libraryPath)
{
    QString best;
    QDateTime bestTime;
    const QDir root(libraryPath);
    QStringList folders{root.absolutePath()};
    QDir parent = root;
    if (parent.cdUp()) {
        folders << parent.absolutePath();
    }
    for (const QString &folder : folders) {
        const QFileInfoList files = QDir(folder).entryInfoList({QStringLiteral("*.inpx"), QStringLiteral("*.INPX")},
                                                               QDir::Files | QDir::Readable);
        for (const QFileInfo &info : files) {
            if (best.isEmpty() || info.lastModified() > bestTime
                || (info.lastModified() == bestTime && info.fileName() > QFileInfo(best).fileName())) {
                best = info.absoluteFilePath();
                bestTime = info.lastModified();
            }
        }
    }
    return best;
}

QString Inpx::catalogSignature(const QString &inpxPath)
{
    const QFileInfo info(inpxPath);
    if (!info.exists()) {
        return QString();
    }
    return QStringLiteral("%1:%2:%3").arg(info.size()).arg(info.lastModified().toSecsSinceEpoch()).arg(info.fileName());
}

bool Inpx::syncCatalog(BookDatabase &database, const QString &libraryPath, bool force, SyncResult *result,
                       QString *errorMessage)
{
    SyncResult local;
    SyncResult &out = result ? *result : local;
    QString path = latestCatalog(libraryPath);
    const QString configured = database.databaseSetting(QStringLiteral("inpxPath"));
    if (path.isEmpty() && QFileInfo::exists(configured)) {
        path = configured;  // catalog kept somewhere else (chosen in Import/Verify)
    } else if (!path.isEmpty() && QFileInfo::exists(configured)
               && QFileInfo(configured).lastModified() > QFileInfo(path).lastModified()) {
        path = configured;
    }
    out.inpxPath = path;
    if (path.isEmpty()) {
        return true;
    }
    const QString signature = catalogSignature(path);
    if (!force && signature == database.databaseSetting(QStringLiteral("inpxSignature"))) {
        out.skipped = true;
        return true;
    }
    InpxCatalog catalog;
    if (!catalog.load(path, errorMessage)) {
        return false;
    }
    QHash<QString, BookDatabase::CatalogMeta> meta;
    meta.reserve(catalog.recordCount());
    for (auto it = catalog.records().cbegin(); it != catalog.records().cend(); ++it) {
        const InpxRecord &record = it.value();
        const QString libId = record.libId.isEmpty() ? record.file : record.libId;
        if (libId.isEmpty() || record.deleted) {
            continue;
        }
        meta.insert(libId, BookDatabase::CatalogMeta{record.date, record.libRate, record.keywords});
    }
    if (!database.applyCatalogMetadata(meta, &out.updatedBooks, errorMessage)) {
        return false;
    }
    return database.setDatabaseSetting(QStringLiteral("inpxPath"), path, errorMessage)
        && database.setDatabaseSetting(QStringLiteral("inpxSignature"), signature, errorMessage);
}
