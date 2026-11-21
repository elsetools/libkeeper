#include "book_matching.h"

#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace BookMatching {

namespace {

QString foldCase(const QString &text)
{
    QString folded = text.toLower();
    folded.replace(QChar(0x0451), QChar(0x0435));  // ё → е
    return folded;
}

bool isPatronymic(const QString &token)
{
    static const QStringList endings{QStringLiteral("ович"), QStringLiteral("евич"), QStringLiteral("овна"),
                                     QStringLiteral("евна"), QStringLiteral("ична"), QStringLiteral("інічна"),
                                     QStringLiteral("авіч"), QStringLiteral("евіч"), QStringLiteral("аўна"),
                                     QStringLiteral("еўна"), QStringLiteral("ьич")};
    if (token.size() < 6) {
        return false;
    }
    for (const QString &ending : endings) {
        if (token.endsWith(ending)) {
            return true;
        }
    }
    return false;
}

const QSet<QString> &stopWords()
{
    static const QSet<QString> words = [] {
        QSet<QString> set;
        for (const char *word :
             {"the", "and", "for", "with", "from", "into", "how", "what", "your", "you", "that", "this", "are", "его",
              "или", "для", "как", "что", "это", "так", "все", "она", "они", "при", "под", "над", "без", "про", "том",
              "книга", "часть", "издание", "edition", "volume", "book", "part", "vol", "избранное", "сборник",
              "собрание", "сочинений", "томах", "кніга", "частка", "якія", "гэта"}) {
            set.insert(QString::fromUtf8(word));
        }
        return set;
    }();
    return words;
}

} // namespace

QString normalizedTitle(const QString &title)
{
    static const QRegularExpression bracketed(QStringLiteral("[\\[\\(\\{][^\\]\\)\\}]*[\\]\\)\\}]"));
    static const QRegularExpression trailingYear(QStringLiteral("\\s(1[5-9]|20)\\d\\d\\s*$"));
    QString text = foldCase(title);
    text.replace(QChar(0x1f), QLatin1Char(' '));
    text.remove(bracketed);
    QString cleaned;
    cleaned.reserve(text.size());
    bool space = true;
    for (const QChar ch : std::as_const(text)) {
        if (ch.isLetterOrNumber()) {
            cleaned += ch;
            space = false;
        } else if (!space) {
            cleaned += QLatin1Char(' ');
            space = true;
        }
    }
    cleaned = cleaned.trimmed();
    cleaned.remove(trailingYear);
    return cleaned.trimmed();
}

QStringList authorKeys(const QStringList &authors)
{
    QStringList keys;
    for (const QString &author : authors) {
        QStringList tokens;
        QString token;
        const QString folded = foldCase(author);
        const auto flush = [&]() {
            if (token.size() > 1 && !isPatronymic(token)) {
                tokens << token;
            }
            token.clear();
        };
        for (const QChar ch : folded) {
            if (ch.isLetter()) {
                token += ch;
            } else {
                flush();
            }
        }
        flush();
        if (tokens.isEmpty()) {
            continue;
        }
        std::sort(tokens.begin(), tokens.end());
        tokens.erase(std::unique(tokens.begin(), tokens.end()), tokens.end());
        const QString key = tokens.join(QLatin1Char(' '));
        if (!keys.contains(key)) {
            keys << key;
        }
    }
    return keys;
}

QStringList authorKeys(const QString &authorsJoined)
{
    // "Smith, John" (one author written surname-first) and "A, B" (two authors) look alike;
    // both sort to the same token set when each part is a single word, so join those back.
    QStringList parts = authorsJoined.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (QString &part : parts) {
        part = part.trimmed();
    }
    if (parts.size() == 2 && !parts[0].contains(QLatin1Char(' ')) && !parts[1].contains(QLatin1Char(' '))) {
        parts = QStringList{parts.join(QLatin1Char(' '))};
    }
    return authorKeys(parts);
}

quint64 hash64(const QString &text)
{
    quint64 hash = 1469598103934665603ULL;
    for (const QChar ch : text) {
        hash ^= ch.unicode();
        hash *= 1099511628211ULL;
    }
    return hash;
}

QStringList titleStems(const QString &title)
{
    QStringList stems;
    const QStringList words = normalizedTitle(title).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (const QString &word : words) {
        if (word.size() < 3 || word.at(0).isDigit() || stopWords().contains(word)) {
            continue;
        }
        const QString stem = word.left(6);
        if (!stems.contains(stem)) {
            stems << stem;
        }
    }
    return stems;
}

} // namespace BookMatching
