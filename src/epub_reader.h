#pragma once

#include "ebook_model.h"

#include <QByteArray>
#include <QString>

// EPUB → e-book model (best effort; used to convert EPUB books to Kindle formats natively):
// OPF metadata, spine XHTML documents (parsed into trees; sloppy entities repaired), CSS, images
// (non JPEG/PNG/GIF re-encoded as JPEG), fonts, cover (cover-image / meta name="cover" / guide),
// cover page detection and the TOC from nav.xhtml or toc.ncx.
namespace EpubReader {

bool read(const QByteArray &epub, Ebook::Book *book, QString *error);

} // namespace EpubReader
