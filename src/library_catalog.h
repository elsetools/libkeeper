#pragma once

#include "book_types.h"
#include "text_catalog.h"

#include <QByteArray>
#include <QDate>
#include <QList>
#include <QString>

#include <functional>

// A catalog of the library as an e-book (like Calibre's "catalog"), to read on an e-reader.
//
// The catalog is an FB2 2.0 document:
//   <description>  genre "reference", the catalog title, date, language
//   <body>
//     section "Summary"            totals (books, authors, series, genres), grouping, date
//     section letter "A"           (grouping by author / series; by genre: a genre category)
//       section "Author Name"      (series / genre name)
//         one entry per book:      <subtitle> title, then paragraphs: series #n, authors (when
//                                  not grouped by author), genres, year, language, formats,
//                                  size; optional cover <image> and annotation paragraphs
//   <binary>                       JPEG cover thumbnails
// Only the letter and group levels are sections, so the TOC of the converted EPUB / AZW3 has
// two levels (letter → author) and stays small for big libraries; books are plain blocks.
//
// Sorting: locale-aware (QCollator, numeric) by group key, then series, series number, title.
// A book with several authors (genres) is listed under each of them. Records with
// formatOf > 0 (another format of a book that is also in the list) are skipped.
// The builder is linear in the number of books (+ sorting); covers are only fetched for the
// first maxCovers books in catalog order.
namespace LibraryCatalog {

enum class Grouping {
    Author,
    Series,
    Genre,
};

// "author" | "series" | "genre" (case-insensitive); anything else → Author.
Grouping groupingFromString(const QString &name);
QString groupingName(Grouping grouping);

struct Options {
    QString title;                       // empty → localized "Library catalog"
    Grouping grouping = Grouping::Author;
    AppLanguage language = AppLanguage::English;  // headings, labels, genre names, <lang>
    bool includeAnnotations = true;
    bool includeCovers = false;
    int coverHeight = 200;               // thumbnails are scaled down to this height (px)
    int coverQuality = 70;               // JPEG quality
    int maxCovers = 2000;                // covers for at most this many books
    QDate date;                          // invalid → today
};

struct Callbacks {
    // Annotation (plain text, paragraphs separated by line breaks). Not set → record.annotation.
    std::function<QString(const BookRecord &)> annotation;
    // Cover image bytes in any format QImage reads (e.g. BookContent::bookCover(...).data);
    // empty → no cover. Not set → no covers.
    std::function<QByteArray(const BookRecord &)> coverImage;
    // Called now and then with (books done, total books); return false to cancel.
    std::function<bool(int done, int total)> progress;
};

// The catalog as FB2 bytes (UTF-8). Empty array (with *error) when cancelled.
QByteArray buildFb2(const QList<BookRecord> &books, const Options &options, const Callbacks &callbacks = {},
                    QString *error = nullptr);

// buildFb2() for outputFormat "fb2"; otherwise the FB2 converted with EbookConverter
// ("epub", "azw3", "mobi", ...). Empty array (with *error) on failure.
QByteArray build(const QList<BookRecord> &books, const Options &options, const Callbacks &callbacks,
                 const QString &outputFormat, QString *error = nullptr);

} // namespace LibraryCatalog
