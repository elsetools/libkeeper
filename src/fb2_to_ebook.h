#pragma once

#include "ebook_model.h"

#include <QByteArray>
#include <QString>

// FB2 → e-book model (native converter, no external tools).
// Top-level <section>s of the main <body> become chapter documents (long ones are split further),
// nested sections become h3..h6 headings and TOC children, the notes body (<body name="notes">)
// becomes its own document with links resolved across documents, <binary> images become image
// files (JPEG/PNG/GIF kept, anything else re-encoded as JPEG). Malformed input is converted
// best effort: whatever could be parsed is kept.
namespace Fb2ToEbook {

// Returns false (with *error) only when the data is not FB2 at all (no <body> could be read).
bool convert(const QByteArray &fb2, Ebook::Book *book, QString *error);

// The stylesheet used for converted FB2 books.
QString defaultStylesheet();

} // namespace Fb2ToEbook
