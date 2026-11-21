#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

// Loose identity of a book across collections and file formats: the same work found in
// Librusec as "Иван Иванов — Название" and in a PDF folder as "Иванов Иван Иванович - Название (2001)".
namespace BookMatching {

// Lower case, ё→е, punctuation and repeated spaces removed, bracketed tags ("[litres]", "(1)")
// and a trailing year dropped: "Брюс Ли. Я никогда не сдамся [litres]" → "брюс ли я никогда не сдамся".
QString normalizedTitle(const QString &title);

// One key per author: lower-case name tokens without initials and patronymics, sorted, so that
// "Иван Иванов", "Иванов Иван Иванович" and "ИВАНОВ, Иван" give the same key "иван иванов".
// `authors` is a ", "-joined list (books.author) or a list of names.
QStringList authorKeys(const QString &authorsJoined);
QStringList authorKeys(const QStringList &authors);

// 64-bit FNV-1a of a UTF-16 string (stable across runs, used for compact indexes).
quint64 hash64(const QString &text);

// Title words worth learning from ("of", "и", numbers, 1–2 letter words are dropped);
// crude stemming: words are cut to 6 characters.
QStringList titleStems(const QString &title);

} // namespace BookMatching
