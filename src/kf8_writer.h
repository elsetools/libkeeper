#pragma once

// KF8 (AZW3) writer: a C++ port of calibre's KF8 output (calibre/ebooks/mobi/writer8/*.py:
// main.py, skeleton.py, index.py, header.py, exth.py, mobi.py, toc.py, tbs.py and
// writer2/resources.py), Copyright (C) 2012 Kovid Goyal <kovid@kovidgoyal.net>, GPL v3.
// Produces a KF8-only .azw3: PalmDB "BOOKMOBI", MOBI header v8 + EXTH, PalmDOC-compressed text
// records with multibyte and TBS trailing entries, SKEL / FRAG (chunk) / NCX / guide indices,
// resources (images, cover + thumbnail, fonts), FDST, FLIS, FCIS and EOF records.

#include "ebook_model.h"

#include <QByteArray>
#include <QString>

namespace Kf8Writer {

struct Options {
    bool compress = true;   // PalmDOC compression of the text records
    bool inlineToc = true;  // add an HTML table of contents at the end (like calibre)
};

// Empty array (with *error) on failure.
QByteArray write(const Ebook::Book &book, QString *error, const Options &options = Options());

} // namespace Kf8Writer
