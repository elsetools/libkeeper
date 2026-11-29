#pragma once

#include "book_types.h"
#include "ebook_model.h"
#include "epub_writer.h"

#include <QByteArray>
#include <QString>

// Native book conversion (no external tools): FB2 / EPUB → EPUB / KEPUB / AZW3 (KF8) / MOBI.
//   FB2  → Fb2ToEbook  ┐
//   EPUB → EpubReader  ┴→ Ebook::Book → EpubWriter / Kf8Writer / Mobi6Writer
namespace EbookConverter {

// The command means "use the built-in converter": empty or "builtin".
bool isBuiltin(const QString &command);
// Output formats the built-in converter produces ("epub", "kepub", "azw3", "mobi").
// "kepub" is Kobo's KEPUB: an EPUB with kepubified content documents (EpubWriter::kepubify).
bool supportsFormat(const QString &format);
// File name extension (without the leading dot) of an output format: "kepub.epub" for "kepub"
// (Kobo recognizes KEPUBs by it), the format itself otherwise.
QString fileExtension(const QString &format);

// Reads a book ("fb2" or "epub" bytes) into the model.
bool load(const QByteArray &input, const QString &inputFormat, Ebook::Book *book, QString *error);
// Library metadata (title, authors, genres, series, language, year, annotation) into the model;
// empty / zero fields of the record are ignored.
void applyMetadata(Ebook::Book *book, const BookRecord &record);
// Sort name ("Surname, Given names") of a library author: that of the book's own author with the
// same name words, else the last word as the surname ("" for a one-word name).
QString authorSort(const QString &author, const QStringList &bookAuthors, const QStringList &bookSorts);
// Typography for Russian, Belarusian, Ukrainian and Polish books: a no-break space after
// one-letter words (в, к, с, у, і, ў…), so that no line ends with one. Other languages unchanged.
void bindShortWords(Ebook::Book *book);
// The one-letter words of a language ("" = none bound).
QString shortWordLetters(const QString &language);
// Writes the model in the given format. Empty array (with *error) on failure.
QByteArray write(const Ebook::Book &book, const QString &outputFormat, QString *error,
                 const EpubWriter::Options &epubOptions = {});

// A fixed-layout (pre-paginated) EPUB: converting it would lose its layout.
bool isFixedLayoutEpub(const QByteArray &epub);
// An EPUB read and written again before Send to Kindle (EPUB → EPUB, Options::forKindle): fonts
// unscrambled, shop pages and watermarks removed, library metadata, typography, page list. Writes `target` and returns true; false (nothing written) when the book is
// better sent as it is (fixed layout, or the converter cannot read it).
bool cleanEpubFile(const QString &source, const QString &target, const BookRecord &metadata);
struct Options {
    // Soft hyphens in the words (Hyphenator), for readers without hyphenation for the book's
    // language. Auto: for AZW3 and Send to Kindle EPUBs.
    enum class Hyphenation { Auto, Yes, No };
    Hyphenation hyphenation = Hyphenation::Auto;
    // An EPUB for Send to Kindle (Amazon converts it): soft hyphens, an approximate page list
    // (when the book has none), a "Contents" page with its landmark ("Go to → Contents").
    bool forKindle = false;
};
bool hyphenates(const QString &outputFormat, const Options &options);

// load() + EPUB repairs (EbookCleanup::cleanEpubBook, for EPUB input) + applyMetadata() (when
// metadata is not null) + typography + Kindle additions + write(). EPUB → EPUB of a fixed-layout
// book returns the input unchanged.
QByteArray convert(const QByteArray &input, const QString &inputFormat, const QString &outputFormat,
                   const BookRecord *metadata, QString *error, const Options &options = {});

} // namespace EbookConverter
