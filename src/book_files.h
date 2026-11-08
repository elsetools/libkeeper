#pragma once

#include "book_types.h"

#include <QString>
#include <QVector>
#include <functional>

class BookDatabase;

// File-level operations on books: export (with metadata write-back / conversion),
// extraction for reading, and exporting a book list.
namespace BookFiles {

struct ExportOptions {
    QString format = QStringLiteral("fb2");  // "fb2" | "fb2.zip" | "epub" | "azw3" | "mobi"
    bool writeMetadata = false;              // write DB metadata into exported .fb2
    // epub/azw3/mobi: "builtin" or empty = native converter (EbookConverter); otherwise an
    // external command with "%in" / "%out" placeholders (e.g. "ebook-convert %in %out").
    QString converterCommand;
    int converterTimeoutMs = 120000;
};

// Exports one book to destinationPath (extension adjusted to the result; unique name if
// taken). EPUB books are copied as they are whatever the format.
bool exportBook(const BookRecord &record, const QString &destinationPath, const ExportOptions &options,
                QString *errorMessage, QString *finalPath = nullptr);

// Formats produced by conversion (Kindle: azw3 = KF8, mobi = older devices).
bool needsConverter(const QString &format);
// "builtin" / empty → true; otherwise the converter's program exists (absolute path or in PATH).
bool converterAvailable(const QString &command);

// Book bytes with the DB metadata written into <title-info> when it differs from the file
// (fb2 only; other formats and failures return the original bytes).
QByteArray bytesWithMetadata(const BookRecord &record, const QByteArray &original);

// Runs a converter command ("ebook-convert %in %out"). Returns false with the tool's output.
bool runConverter(const QString &command, const QString &input, const QString &output, int timeoutMs,
                  QString *errorMessage);

// Copies the book to <temp>/fb2lib-read/ (same file for the same book) and returns the path.
QString extractForReading(const BookRecord &record, QString *errorMessage);
void clearReadingFolder();
QString readingFolder();

// Writes the books with the given ids as "html" or "csv" (UTF-8). Rows are loaded in chunks.
bool exportBookList(BookDatabase &database, const QVector<int> &ids, const QString &format, const QString &path,
                    const std::function<QString(const QString &)> &genreFormatter, QString *errorMessage);

} // namespace BookFiles
