#pragma once

#include "ebook_model.h"

#include <QByteArray>
#include <QString>

// E-book model → EPUB 3 with EPUB 2 compatibility: OPF 3.0 + nav.xhtml + toc.ncx, "mimetype"
// stored first, everything else deflated; cover (cover-image property, <meta name="cover">,
// cover page + guide), Calibre series metadata (calibre:series / calibre:series_index) and
// EPUB 3 belongs-to-collection.
namespace EpubWriter {

struct Options {
    // Kobo KEPUB: content documents are "kepubified" like Kobo's own books / kepubify do it
    // (see kepubify()). The archive is otherwise a plain EPUB; Kobo wants a ".kepub.epub" name.
    bool kobo = false;
    // No lang / xml:lang on <html> and <body> of the content documents (lang on inner elements
    // stays). For Send to Kindle EPUBs hyphenated with soft hyphens: a Kindle ignores the soft
    // hyphens of text in a language it has no dictionary for (Russian, Belarusian, Ukrainian…);
    // without the attributes it takes the language of the book metadata (epubQTools' trick).
    bool noLanguageAttributes = false;
};

// Empty array (with *error) on failure.
QByteArray write(const Ebook::Book &book, QString *error, const Options &options = {});

// One document as a standalone XHTML file (XML declaration, doctype, XHTML namespace, lang). An
// empty <title> gets the document's title, else bookTitle.
QByteArray documentXhtml(const Ebook::Document &document, const QString &language, const QString &bookTitle = {},
                         const Options &options = {});

// Kobo markup on an <html> tree: text of every block (p, h1-h6, li, td, ...) split into
// sentences, each wrapped in <span class="koboSpan" id="kobo.P.S"> (P = paragraph counter of the
// document from 1, S = segment counter of the paragraph from 1), images wrapped in a koboSpan too,
// inline markup (em, a, sup, ...) kept with the spans nested inside it; the body content wrapped
// in <div id="book-columns"><div id="book-inner">; a small Kobo style block added to <head>.
void kepubify(Ebook::Node *html);

} // namespace EpubWriter
