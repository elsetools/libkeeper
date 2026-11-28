#pragma once

#include "ebook_model.h"

#include <QHash>
#include <QList>
#include <QString>
#include <QStringView>

// Hyphenation with Liang patterns (the LibreOffice / hyphen `.dic` files built in from
// resources/hyphenation): soft hyphens (U+00AD) are put into the words of a book, for e-readers
// that do not hyphenate the language themselves (Kindle has no Russian, Belarusian, Ukrainian or
// Polish hyphenation; the text then breaks only at these points).
namespace Hyphenator {

class Patterns {
public:
    // Reads a `.dic` file (first line: encoding, which must be UTF-8; `%` comments;
    // LEFTHYPHENMIN / RIGHTHYPHENMIN). Empty patterns on failure.
    static Patterns fromDic(const QByteArray &dic);

    bool isEmpty() const { return m_patterns.isEmpty(); }
    // Positions (1..size-1) before which `word` may be broken: "молоко" → {2, 4} (мо-ло-ко).
    QList<int> breaks(QStringView word) const;
    // The word with soft hyphens at those positions.
    QString hyphenated(QStringView word) const;

    int leftMin = 2;
    int rightMin = 2;

private:
    QHash<QString, QByteArray> m_patterns;  // letters → values (size letters + 1)
    int m_maxLength = 0;
    bool m_foldYo = true;  // the patterns have no ё (Russian): look words up with е
};

// The patterns for a language ("ru", "ru-RU", "be_BY"…), nullptr when none is built in.
const Patterns *forLanguage(const QString &language);

// Puts soft hyphens into the text of every document of the book in its language (not in
// headings, <pre>, <code>, <head>, SVG / MathML). Books that already have soft hyphens are left
// alone. Adds `hyphens: manual` to the stylesheets. Returns the number of words hyphenated.
int hyphenateBook(Ebook::Book *book);

} // namespace Hyphenator
