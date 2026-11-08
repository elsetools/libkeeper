#pragma once

#include "book_types.h"

#include <QByteArray>
#include <QString>

// Reading and rewriting the content of a single book file (.fb2 / .epub bytes).
// Everything here works on in-memory bytes; use ArchiveScanner::readBook() to get them.
namespace BookContent {

struct Cover {
    QByteArray data;
    QString mimeType;  // "image/jpeg", "image/png", ... (sniffed when the book does not say)
    bool isValid() const { return !data.isEmpty(); }
};

// FB2: <title-info><coverpage><image l:href="#ID"> → base64 <binary id="ID">.
Cover fb2Cover(const QByteArray &fb2);
// EPUB: container.xml → OPF → cover-image item / <meta name="cover"> / item named "cover".
Cover epubCover(const QByteArray &epub);
// Dispatch on BookRecord::format ("fb2" | "epub"); unknown formats → invalid cover.
Cover bookCover(const QByteArray &bytes, const QString &format);

// Fills *record from the EPUB's OPF metadata (title, authors, genres = dc:subject, language,
// year, annotation, series, docId) and sets format = "epub", bookSize = epub.size().
// archivePath / entryPath already in *record are kept (the title falls back to the file name).
// Returns false (with *error) when the container/OPF cannot be read; *record still gets the
// fallback title, format and size.
bool parseEpub(const QByteArray &epub, BookRecord *record, QString *error);

// Rewrites <title-info> of an FB2 from record (title, authors, genres, series/number, language,
// year). Everything else is kept byte-for-byte; a non-UTF-8 document is transcoded to UTF-8 and
// its XML declaration updated. Returns an empty array (with *error) on failure.
QByteArray applyFb2Metadata(const QByteArray &fb2, const BookRecord &record, QString *error);

// Encoding of an XML document: BOM, UTF-16 without BOM, or the declaration; default "UTF-8".
QByteArray xmlEncoding(const QByteArray &xml);
// The whole XML document decoded according to xmlEncoding(). Invalid → null QString.
QString decodeXml(const QByteArray &xml);
// "image/jpeg" / "image/png" / "image/gif" / "image/webp" / "image/bmp" / "image/svg+xml" or "".
QString sniffImageMimeType(const QByteArray &data);
// HTML fragment → plain text: block elements become line breaks, tags dropped, entities decoded,
// whitespace collapsed per line, empty lines removed, cut to maxLength.
QString htmlToPlainText(const QString &html, int maxLength = 4000);

} // namespace BookContent
