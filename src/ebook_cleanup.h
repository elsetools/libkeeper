#pragma once

#include "ebook_model.h"

#include <QString>

// Repairs of books read from EPUB files, and additions for Send to Kindle. The ideas come from
// epubQTools (AGPL, other/epubQTools), reimplemented here.
namespace EbookCleanup {

// Pages the shops and tools add that are not part of the book: calibre's jacket.xhtml, empty or
// watermark-notice info pages ("watermark.xhtml", "default-info.xhtml"…), the shop's table of
// purchase details, Wolne Lektury fundraising and 1% support pages. They are dropped with their
// TOC entries, links to them and images used only by them. Returns the number of pages removed.
int removeJunkPages(Ebook::Book *book);

// A hidden watermark at the end of a page: an element with "font-size: 1px !important", or one
// hidden by its style (tiny font, display: none, visibility: hidden) whose text looks like a
// code ("a1b2c3d4e5"). Returns the number removed.
int removeHiddenWatermarks(Ebook::Book *book);

// Markup repairs: amzn-* attributes (left by conversion from Kindle formats), a thin space right
// after a space (a too wide gap), images with both "width: 100%" and "max-width" (Kindle
// stretches them). Returns the number of repairs.
int repairMarkup(Ebook::Book *book);

// CSS repairs, so readers do not drop the declarations: no-break and other unusual spaces in
// values, missing semicolons between declarations on separate lines, "size"/"marks" outside
// @page, "src" outside @font-face, typos in property names ("magrin-top"). Returns the number
// of repairs.
int repairStylesheets(Ebook::Book *book);
QString repairedCss(const QString &css, int *repairs = nullptr);

// All of the above (for books read from EPUB).
void cleanEpubBook(Ebook::Book *book);

// The document that is the book's own table of contents: the one the EPUB names, else a page
// linking to most of the TOC's documents. "" when none.
QString findContentsPage(const Ebook::Book &book);
// Sets book->tocPageHref: the book's own contents page, else a generated one at the end of the
// book (from the TOC, when it has at least two entries). Returns false when there is none.
bool addContentsPage(Ebook::Book *book);

// Approximate pages (a book without its own page list): every document starts a page, then a
// page every 29 lines, a block taking ceil(characters / 68) lines. Empty <span id="lk-page-N">
// markers go before the first word of each page and book->pages lists them. Returns the number
// of pages (0 when the book has a page list already).
int addPageList(Ebook::Book *book);

} // namespace EbookCleanup
