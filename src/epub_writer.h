#pragma once

#include "ebook_model.h"

#include <QByteArray>
#include <QString>

// E-book model → EPUB 3 with EPUB 2 compatibility: OPF 3.0 + nav.xhtml + toc.ncx, "mimetype"
// stored first, everything else deflated; cover (cover-image property, <meta name="cover">,
// cover page + guide), Calibre series metadata (calibre:series / calibre:series_index) and
// EPUB 3 belongs-to-collection.
namespace EpubWriter {

// Empty array (with *error) on failure.
QByteArray write(const Ebook::Book &book, QString *error);

// One document as a standalone XHTML file (XML declaration, doctype, XHTML namespace, lang).
QByteArray documentXhtml(const Ebook::Document &document, const QString &language);

} // namespace EpubWriter
