#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <atomic>

class QIODevice;

// Metadata and cover readers for "personal library" document formats that are not FB2/EPUB:
// PDF, DjVu, MOBI/AZW3, RTF, DOC, DOCX, CHM; plus file-name heuristics.
//
// All functions are reentrant and may be called concurrently from several threads (QtPdf calls
// are serialized internally). Nothing here throws; garbage input gives empty results.
//
// PDF: metadata comes from a native seek-based parser (trailer /Info, XMP, /Lang, page count;
// classic xref tables, xref streams, object streams); when that fails (damaged xref, encrypted
// file) and the build has QtPdf (LIBKEEPER_HAS_QTPDF), QPdfDocument is used. Covers need QtPdf.
// The PDF/DOC/DOCX/RTF creation date is used as `year` only when the document also carries a
// meaningful title AND author (i.e. it was prepared by a publisher/author, not a scanner or
// a word processor default).
//
// DjVu: covers are rendered with the external `ddjvu` tool (djvulibre) when it is in PATH.
namespace DocumentFormats {

// Lower-case format id from a file name: "pdf","djvu","mobi","azw3","rtf","doc","docx","chm"
// (".djv" → "djvu", ".azw" → "azw3", ".prc" → "mobi"); "" for anything else.
QString formatOfFile(const QString &fileName);
QStringList supportedFormats();

struct Metadata {
    QString title;
    QStringList authors;     // "First Last" or as found
    int year = 0;            // publication year if known
    QString language;        // ISO 639-1 ("ru","en","be","uk",...) if known or guessed
    QString annotation;      // plain text, <= 4000 chars
    QString keywords;
    QString publisher;
    QString isbn;
    int pageCount = 0;       // pdf/djvu (also doc/docx when the file records it)
};

// Reads embedded metadata. `device` must be open, readable and seekable. Big files are not read
// as a whole (only the needed parts are seeked to). The device position is undefined afterwards.
Metadata readMetadata(const QString &format, QIODevice *device);

// Cover image bytes (JPEG, or the original JPEG/PNG when it already fits) or empty.
// maxSide = longest side of the result in pixels.
QByteArray readCover(const QString &format, QIODevice *device, int maxSide = 600);

// Heuristic metadata from a file name and its folder names (relative path inside the library).
struct NameInfo {
    QString title;
    QStringList authors;
    int year = 0;
    QString series;
    int seriesNumber = 0;  // "Мир математики - Т.33 - ..." → 33
};
NameInfo parseFileName(const QString &relativePath);

// Script-based language guess: "be", "uk", "ru" for Cyrillic text, "" when Latin or unsure.
QString guessLanguage(const QString &text);

// --- helpers (exposed for tests and for integration code) ---

// True for titles produced by tools rather than people ("Microsoft Word - x.doc", "untitled",
// "Document1", "*.indd", pure digits, ...).
bool isJunkTitle(const QString &title);
// True for author names produced by tools ("Unknown", "Admin", "Scanned by …", names with digits).
bool isJunkAuthorName(const QString &author);
// Splits an author string: "A B; C D", "Burns B., Beda J., and Evenson L.", "A and B", "A и B".
// "Smith, John" (single-word parts) stays one author.
QStringList splitAuthors(const QString &authors);
// Decodes a BZZ-compressed DjVu chunk (ANTz, TXTz, NAVM, DIRM tail). Empty on error.
QByteArray bzzDecode(const QByteArray &data);
// Path of the ddjvu executable or "" (DjVu covers are unavailable without it).
QString ddjvuExecutable();
// True when PDF covers (and the QtPdf metadata fallback) are available in this build.
bool hasPdfRenderer();

// --- text layers (full-text indexing, see FullTextIndex) ---

// Hidden text of every page of a single-page or bundled multi-page DjVu (TXTz / TXTa chunks),
// list index = page - 1, "" for pages without text. *ok = false when the data is not DjVu or is
// an indirect (multi-file) document whose pages are separate files (use `djvutxt` on those).
QStringList readDjvuPageTexts(QIODevice *device, bool *ok = nullptr);
// Text of every PDF page through QtPdf (calls serialized with the other QtPdf users; the lock is
// released between pages). Scans are recognised from a sample of ~14 pages: when the sample has
// (almost) no text, an empty list is returned at once. *pageCount = pages; *ok = false when this
// build has no QtPdf or QtPdf cannot open the file. `device` must stay open during the call.
QStringList readPdfPageTexts(QIODevice *device, int *pageCount = nullptr, bool *ok = nullptr,
                             const std::atomic_bool *cancel = nullptr);
// Plain text of a whole "docx", "rtf", "mobi" or "azw3" document (MOBI: uncompressed or PalmDOC
// records; HUFF/CDIC is not supported). "" when the format is unsupported or unreadable.
QString readPlainText(const QString &format, QIODevice *device);

} // namespace DocumentFormats
