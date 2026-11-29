#include "book_files.h"

#include "archive_scanner.h"
#include "book_content.h"
#include "book_database.h"
#include "document_formats.h"
#include "ebook_converter.h"
#include "zip_reader.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace {

QString withExtension(const QString &path, const QString &extension)
{
    // Strip any known book extension(s) and append the wanted one.
    QString base = path;
    for (const char *suffix : {".fb2.zip", ".zip", ".fb2", ".kepub.epub", ".epub", ".azw3", ".mobi"}) {
        if (base.endsWith(QLatin1String(suffix), Qt::CaseInsensitive)) {
            base.chop(int(qstrlen(suffix)));
            break;
        }
    }
    return base + extension;
}

bool writeFile(const QString &path, const QByteArray &data, QString *errorMessage)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("%1: %2").arg(path, file.errorString());
        }
        return false;
    }
    return true;
}

bool sameList(const QStringList &a, const QStringList &b)
{
    return a.join(QChar(0x1f)) == b.join(QChar(0x1f));
}

QString htmlEscape(const QString &text)
{
    return text.toHtmlEscaped();
}

QString csvField(const QString &text)
{
    if (text.contains(QLatin1Char(',')) || text.contains(QLatin1Char('"')) || text.contains(QLatin1Char('\n'))) {
        QString quoted = text;
        quoted.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + quoted + QLatin1Char('"');
    }
    return text;
}

} // namespace

namespace BookFiles {

QByteArray bytesWithMetadata(const BookRecord &record, const QByteArray &original)
{
    if (record.format != QStringLiteral("fb2") || original.isEmpty()) {
        return original;
    }
    const BookRecord fileRecord = ArchiveScanner::parseFb2(original, record.archivePath, record.entryPath);
    if (fileRecord.title == record.title && sameList(fileRecord.authors, record.authors)
        && sameList(fileRecord.genres, record.genres) && fileRecord.series == record.series
        && fileRecord.seriesNumber == record.seriesNumber && fileRecord.language == record.language
        && fileRecord.yearOfPublication == record.yearOfPublication) {
        return original;
    }
    QString error;
    const QByteArray rewritten = BookContent::applyFb2Metadata(original, record, &error);
    return rewritten.isEmpty() ? original : rewritten;
}

bool runConverter(const QString &command, const QString &input, const QString &output, int timeoutMs,
                  QString *errorMessage)
{
    QStringList arguments = QProcess::splitCommand(command);
    if (arguments.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("No converter configured");
        }
        return false;
    }
    bool hasIn = false;
    bool hasOut = false;
    for (QString &argument : arguments) {
        hasIn = hasIn || argument.contains(QStringLiteral("%in"));
        hasOut = hasOut || argument.contains(QStringLiteral("%out"));
        argument.replace(QStringLiteral("%in"), input);
        argument.replace(QStringLiteral("%out"), output);
    }
    if (!hasIn) {
        arguments << input;
    }
    if (!hasOut) {
        arguments << output;
    }
    const QString program = arguments.takeFirst();
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, arguments);
    if (!process.waitForStarted(10000)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("%1: %2").arg(program, process.errorString());
        }
        return false;
    }
    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        process.waitForFinished(2000);
        if (errorMessage) {
            *errorMessage = QStringLiteral("%1: timed out").arg(program);
        }
        return false;
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0 || !QFileInfo::exists(output)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("%1 (exit %2): %3")
                                .arg(program)
                                .arg(process.exitCode())
                                .arg(QString::fromLocal8Bit(process.readAll()).right(600));
        }
        return false;
    }
    return true;
}

BookRecord exportSource(const QList<BookRecord> &files, const QString &format)
{
    if (files.isEmpty()) {
        return {};
    }
    const QString wanted = format == QStringLiteral("fb2.zip") ? QStringLiteral("fb2") : format;
    for (const BookRecord &file : files) {
        if (file.format == wanted) {
            return file;
        }
    }
    if (needsConverter(format)) {
        for (const char *readable : {"epub", "fb2"}) {
            for (const BookRecord &file : files) {
                if (file.format == QLatin1String(readable)) {
                    return file;
                }
            }
        }
    }
    return files.first();
}

bool exportBook(const BookRecord &record, const QString &destinationPath, const ExportOptions &options,
                QString *errorMessage, QString *finalPath)
{
    if (record.format != QStringLiteral("fb2") && record.format != QStringLiteral("epub")) {
        // PDF, DjVu, MOBI, … are exported as they are (the converter reads only FB2/EPUB);
        // a Kindle target keeps a MOBI/AZW3 file as it is too.
        return ArchiveScanner::exportBook(record, destinationPath, errorMessage, false, finalPath);
    }
    const bool isEpub = record.format == QStringLiteral("epub");
    // EPUB → EPUB is a plain copy; every other converter target is converted (fb2 or epub input).
    const bool convert = needsConverter(options.format) && !(isEpub && options.format == QStringLiteral("epub"));
    if (!convert && (isEpub || !options.writeMetadata)) {
        return ArchiveScanner::exportBook(record, destinationPath, errorMessage,
                                          options.format == QStringLiteral("fb2.zip"), finalPath);
    }
    QByteArray data = ArchiveScanner::readBook(record, errorMessage);
    if (data.isEmpty()) {
        return false;
    }
    // KEPUB comes from the built-in converter only (external tools write a plain EPUB).
    const bool builtin = convert
                         && (EbookConverter::isBuiltin(options.converterCommand) || options.format == QStringLiteral("kepub"))
                         && EbookConverter::supportsFormat(options.format);
    if (builtin) {
        // Native conversion: library metadata goes straight into the converted book.
        const QByteArray converted = EbookConverter::convert(data, isEpub ? QStringLiteral("epub") : QStringLiteral("fb2"),
                                                             options.format, options.writeMetadata ? &record : nullptr,
                                                             errorMessage, EbookConverter::Options{options.hyphenation, options.forKindle});
        if (converted.isEmpty()) {
            return false;
        }
        const QString target =
            ArchiveScanner::uniqueFilePath(withExtension(destinationPath, QLatin1Char('.') + EbookConverter::fileExtension(options.format)));
        if (!writeFile(target, converted, errorMessage)) {
            return false;
        }
        if (finalPath) {
            *finalPath = target;
        }
        return true;
    }
    if (options.writeMetadata && !isEpub) {
        data = bytesWithMetadata(record, data);
    }
    const QString fb2Name = QFileInfo(withExtension(destinationPath, QStringLiteral(".fb2"))).fileName();

    if (convert) {
        const QString extension = QLatin1Char('.') + options.format;
        QTemporaryDir temp;
        if (!temp.isValid()) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Cannot create a temporary folder");
            }
            return false;
        }
        // The converter picks the formats from the file extensions.
        const QString input = temp.filePath(isEpub ? QStringLiteral("book.epub") : QStringLiteral("book.fb2"));
        const QString output = temp.filePath(QStringLiteral("book") + extension);
        if (!writeFile(input, data, errorMessage)
            || !runConverter(options.converterCommand, input, output, options.converterTimeoutMs, errorMessage)) {
            return false;
        }
        const QString target = ArchiveScanner::uniqueFilePath(withExtension(destinationPath, extension));
        QDir().mkpath(QFileInfo(target).absolutePath());
        if (!QFile::copy(output, target)) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Cannot write %1").arg(target);
            }
            return false;
        }
        if (finalPath) {
            *finalPath = target;
        }
        return true;
    }

    const bool zip = options.format == QStringLiteral("fb2.zip");
    const QString target = ArchiveScanner::uniqueFilePath(
        withExtension(destinationPath, zip ? QStringLiteral(".fb2.zip") : QStringLiteral(".fb2")));
    if (zip) {
        QString zipError;
        const QByteArray archive = ZipWriter::singleEntryZip(fb2Name, data, &zipError);
        if (archive.isEmpty()) {
            if (errorMessage) {
                *errorMessage = zipError;
            }
            return false;
        }
        data = archive;
    }
    if (!writeFile(target, data, errorMessage)) {
        return false;
    }
    if (finalPath) {
        *finalPath = target;
    }
    return true;
}

bool needsConverter(const QString &format)
{
    return format == QStringLiteral("epub") || format == QStringLiteral("kepub") || format == QStringLiteral("azw3")
           || format == QStringLiteral("mobi");
}

bool converterAvailable(const QString &command)
{
    if (EbookConverter::isBuiltin(command)) {
        return true;
    }
    const QStringList arguments = QProcess::splitCommand(command);
    if (arguments.isEmpty()) {
        return false;
    }
    const QString program = arguments.first();
    return QFileInfo(program).isAbsolute() ? QFileInfo(program).isExecutable()
                                           : !QStandardPaths::findExecutable(program).isEmpty();
}

QByteArray coverBytes(const BookRecord &record, int maxSide)
{
    QString error;
    if (record.format == QStringLiteral("fb2") || record.format == QStringLiteral("epub")) {
        const BookContent::Cover cover = BookContent::bookCover(ArchiveScanner::readBook(record, &error), record.format);
        return cover.isValid() ? cover.data : QByteArray();
    }
    if (record.entryPath.isEmpty()) {
        QFile file(record.archivePath);  // never read a 500 MB PDF whole
        return file.open(QIODevice::ReadOnly) ? DocumentFormats::readCover(record.format, &file, maxSide) : QByteArray();
    }
    QByteArray bytes = ArchiveScanner::readBook(record, &error);
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    return DocumentFormats::readCover(record.format, &buffer, maxSide);
}

QString readingFolder()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath(QStringLiteral("libkeeper-read"));
}

QString extractForReading(const BookRecord &record, QString *errorMessage)
{
    const QByteArray data = ArchiveScanner::readBook(record, errorMessage);
    if (data.isEmpty()) {
        return QString();
    }
    if (record.entryPath.isEmpty() && QFileInfo::exists(record.archivePath)) {
        return record.archivePath;  // a plain file: the reader opens it where it is
    }
    QString name = QStringLiteral("%1 - %2").arg(record.authors.value(0, record.author), record.title).simplified();
    for (const QChar character : QStringLiteral("\\/:*?\"<>|")) {
        name.replace(character, QLatin1Char('_'));
    }
    name = name.left(100).trimmed();
    const QString extension = QLatin1Char('.') + (record.format.isEmpty() ? QStringLiteral("fb2") : record.format);
    const QString path = QDir(readingFolder()).filePath(QStringLiteral("%1-%2%3").arg(record.id).arg(name, extension));
    if (QFileInfo(path).size() == data.size()) {
        return path;  // already extracted (the reader may still have it open)
    }
    return writeFile(path, data, errorMessage) ? path : QString();
}

void clearReadingFolder()
{
    QDir(readingFolder()).removeRecursively();
}

bool exportBookList(const std::function<QHash<int, BookRecord>(const QVector<int> &)> &loadBooks, const QVector<int> &ids, const QString &format, const QString &path,
                    const std::function<QString(const QString &)> &genreFormatter, QString *errorMessage)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorMessage) {
            *errorMessage = file.errorString();
        }
        return false;
    }
    const bool html = format == QStringLiteral("html");
    const QStringList header{QStringLiteral("Title"), QStringLiteral("Author"), QStringLiteral("Series"),
                             QStringLiteral("#"), QStringLiteral("Genre"), QStringLiteral("Year"),
                             QStringLiteral("Language"), QStringLiteral("Added"), QStringLiteral("Lib ID"),
                             QStringLiteral("Format")};
    if (html) {
        file.write("<!doctype html>\n<html><head><meta charset=\"utf-8\"><title>LibKeeper</title>\n"
                   "<style>body{font:14px sans-serif;margin:1em}table{border-collapse:collapse}"
                   "td,th{border:1px solid #ccc;padding:3px 6px;text-align:left}"
                   "tr:nth-child(even){background:#f4f4f4}</style></head><body>\n");
        file.write(QStringLiteral("<p>%1 books</p>\n<table><tr>").arg(ids.size()).toUtf8());
        for (const QString &column : header) {
            file.write((QStringLiteral("<th>") + column + QStringLiteral("</th>")).toUtf8());
        }
        file.write("</tr>\n");
    } else {
        file.write("\xEF\xBB\xBF");  // BOM: spreadsheet apps detect UTF-8
        QStringList fields;
        for (const QString &column : header) {
            fields << csvField(column);
        }
        file.write((fields.join(QLatin1Char(',')) + QLatin1Char('\n')).toUtf8());
    }
    for (qsizetype start = 0; start < ids.size(); start += 500) {
        const QVector<int> chunk = ids.mid(start, 500);
        QString error;
        const QHash<int, BookRecord> records = loadBooks(chunk);
        if (!error.isEmpty()) {
            if (errorMessage) {
                *errorMessage = error;
            }
            file.cancelWriting();
            return false;
        }
        QString out;
        for (int id : chunk) {
            const auto it = records.constFind(id);
            if (it == records.constEnd()) {
                continue;
            }
            const QStringList values{it->title,
                                     it->author,
                                     it->series,
                                     it->seriesNumber > 0 ? QString::number(it->seriesNumber) : QString(),
                                     genreFormatter ? genreFormatter(it->genre) : it->genre,
                                     it->yearOfPublication > 0 ? QString::number(it->yearOfPublication) : QString(),
                                     it->language,
                                     it->addedDate,
                                     it->libId,
                                     it->format};
            if (html) {
                out += QStringLiteral("<tr>");
                for (const QString &value : values) {
                    out += QStringLiteral("<td>") + htmlEscape(value) + QStringLiteral("</td>");
                }
                out += QStringLiteral("</tr>\n");
            } else {
                QStringList fields;
                for (const QString &value : values) {
                    fields << csvField(value);
                }
                out += fields.join(QLatin1Char(',')) + QLatin1Char('\n');
            }
        }
        file.write(out.toUtf8());
    }
    if (html) {
        file.write("</table></body></html>\n");
    }
    if (!file.commit()) {
        if (errorMessage) {
            *errorMessage = file.errorString();
        }
        return false;
    }
    return true;
}

} // namespace BookFiles
