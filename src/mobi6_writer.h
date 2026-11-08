#pragma once

// MOBI 6 (.mobi for older Kindles) writer: a C++ port of calibre's writer2 (main.py,
// serializer.py, the flat-book part of indexer.py, resources.py),
// Copyright (C) 2011-2012 Kovid Goyal <kovid@kovidgoyal.net>, GPL v3.
// The XHTML documents are mapped to Mobipocket markup directly (b/i/u/s, headings, blockquote,
// align attributes, <mbp:pagebreak/>, filepos links, recindex images) instead of running
// calibre's CSS-driven MobiMLizer, so stylesheets of EPUB input are not interpreted.
// Produces: PalmDB "BOOKMOBI", MOBI header v6 + EXTH, PalmDOC text records with multibyte and
// TBS trailing entries, a flat NCX index (+ CNCX), JPEG image records (cover + thumbnail),
// FLIS, FCIS and EOF records.

#include "ebook_model.h"

#include <QByteArray>
#include <QString>

namespace Mobi6Writer {

// Empty array (with *error) on failure.
QByteArray write(const Ebook::Book &book, QString *error);

} // namespace Mobi6Writer
