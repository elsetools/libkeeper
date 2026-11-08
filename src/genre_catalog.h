#pragma once

#include "text_catalog.h"

#include <QString>
#include <QStringList>

// Human-readable names (English / Russian / Belarusian) for FB2 genre codes:
// the FictionBook 2.1 standard list plus common Librusec/Flibusta/LitRes extensions.
// A few misspelled codes found in the wild (e.g. "proce", "psy_alassic") are accepted
// as aliases of the intended code.
namespace GenreCatalog {
// Human-readable name of one FB2 genre code. Unknown codes (including free-text genres
// such as "Фэнтези") are returned unchanged.
QString displayName(const QString &code, AppLanguage language);
// Comma-joined display of a stored genre string "sf, sf_humor" -> "Science fiction, Humorous SF".
QString displayList(const QString &codesJoined, AppLanguage language);
// Codes (canonical codes and known aliases) whose name in ANY of the three languages,
// or whose code, contains `text` (case-insensitive, Unicode-aware, ё == е).
// Empty text -> empty list.
QStringList codesMatching(const QString &text);
// All canonical codes known to the catalog, in a stable order (grouped by category).
// Misspelled aliases are not included.
QStringList knownCodes();
// Top-level category display name for a code (e.g. "Science fiction & fantasy" for sf_*),
// for grouping in a combo box. Unknown codes map to the "Other" category.
QString categoryName(const QString &code, AppLanguage language);
// Stable category id of a code (its English category name; unknown codes → "Other").
QString categoryKey(const QString &code);
// All category ids in display order ("Other" last).
QStringList categoryKeys();
QString categoryNameForKey(const QString &key, AppLanguage language);
// Folded text to match typed input against (code, names in en/ru/be, category names and
// common words), e.g. for a combo-box completer. Unknown codes: the folded code itself.
QString searchText(const QString &code);
QString categorySearchText(const QString &key);
}
