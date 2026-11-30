#pragma once

#include <QString>
#include <QStringList>

// Other spellings of language codes met in libraries (INPX / FB2 <lang>): three-letter ISO 639-2
// codes, wrong codes ("sp", "ua") and Russian words ("ру", "русский"). Lowercase, as the
// language_lc column.
namespace LanguageCodes {

// The usual two-letter code for a known other spelling ("sp" → "es", "български" → "bg", "ru-ru"
// → "ru"), else the value itself. Same table as the web server's web/src/languages.rs.
QString canonical(const QString &languageLc);

// The other spellings of a two-letter code ("es" → sp, spa, esp, исп…); empty when none.
QStringList aliases(const QString &code);

} // namespace LanguageCodes
