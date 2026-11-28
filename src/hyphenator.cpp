#include "hyphenator.h"

#include <QFile>
#include <QMutex>

#include <map>
#include <memory>

namespace Hyphenator {

namespace {

constexpr QChar kSoftHyphen(0x00AD);

// Apostrophes inside words (Ukrainian, Belarusian: "м'ята", "з'ява"): the patterns use '.
QChar normalized(QChar ch)
{
    if (ch == QChar(0x2019) || ch == QChar(0x02BC)) {
        return QLatin1Char('\'');
    }
    return ch.toLower();
}

bool isApostrophe(QChar ch)
{
    return ch == QLatin1Char('\'') || ch == QChar(0x2019) || ch == QChar(0x02BC);
}

// Text in these elements is left as it is.
bool skipped(const QString &name)
{
    static const QStringList names{QStringLiteral("head"), QStringLiteral("pre"),  QStringLiteral("code"),
                                   QStringLiteral("script"), QStringLiteral("style"), QStringLiteral("svg"),
                                   QStringLiteral("math"), QStringLiteral("h1"),   QStringLiteral("h2"),
                                   QStringLiteral("h3"),   QStringLiteral("h4"),   QStringLiteral("h5"),
                                   QStringLiteral("h6"),   QStringLiteral("kbd"),  QStringLiteral("samp"),
                                   QStringLiteral("tt"),   QStringLiteral("title")};
    return names.contains(name);
}

struct Hyphenation {
    const Patterns &patterns;
    QHash<QString, QString> cache;  // word → hyphenated word (books repeat words a lot)
    int words = 0;

    QString word(QStringView w)
    {
        const QString key = w.toString();
        auto it = cache.constFind(key);
        if (it == cache.cend()) {
            it = cache.insert(key, patterns.hyphenated(w));
        }
        if (it->size() != key.size()) {
            ++words;
        }
        return *it;
    }

    // A word: letters (with marks) and apostrophes between letters. Words with digits, upper-case
    // words (abbreviations: "СССР", "НКВД") and words of a single case-changing pattern like
    // "iPhone" are left alone.
    QString text(const QString &in)
    {
        if (in.size() < 4) {
            return in;
        }
        QString out;
        out.reserve(in.size() + in.size() / 8);
        qsizetype i = 0;
        const qsizetype n = in.size();
        while (i < n) {
            if (!in.at(i).isLetter()) {
                out += in.at(i++);
                continue;
            }
            qsizetype end = i;
            while (end < n) {
                const QChar ch = in.at(end);
                if (ch.isLetter() || ch.isMark()) {
                    ++end;
                } else if (isApostrophe(ch) && end + 1 < n && in.at(end + 1).isLetter()) {
                    ++end;
                } else {
                    break;
                }
            }
            const QStringView w = QStringView(in).mid(i, end - i);
            const bool digitNext = end < n && in.at(end).isDigit();
            const bool digitBefore = i > 0 && in.at(i - 1).isDigit();
            bool upper = true;
            for (const QChar ch : w) {
                if (ch.isLetter() && !ch.isUpper()) {
                    upper = false;
                    break;
                }
            }
            if (w.size() >= patterns.leftMin + patterns.rightMin && !upper && !digitNext && !digitBefore) {
                out += word(w);
            } else {
                out += w;
            }
            i = end;
        }
        return out;
    }

    void node(Ebook::Node &n)
    {
        n.text = text(n.text);
        for (Ebook::Node &child : n.children) {
            if (!skipped(child.name)) {
                node(child);
            }
            child.tail = text(child.tail);
        }
    }
};

bool hasSoftHyphens(const Ebook::Node &n)
{
    if (n.text.contains(kSoftHyphen) || n.tail.contains(kSoftHyphen)) {
        return true;
    }
    for (const Ebook::Node &child : n.children) {
        if (hasSoftHyphens(child)) {
            return true;
        }
    }
    return false;
}

} // namespace

Patterns Patterns::fromDic(const QByteArray &dic)
{
    Patterns p;
    const QList<QByteArray> lines = dic.split('\n');
    if (lines.isEmpty() || !lines.first().trimmed().toUpper().startsWith("UTF-8")) {
        return p;
    }
    for (qsizetype l = 1; l < lines.size(); ++l) {
        const QString line = QString::fromUtf8(lines.at(l)).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('%')) || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        if (line.at(0).isUpper() && line.at(0).unicode() < 128) {
            // Keywords: LEFTHYPHENMIN 2, RIGHTHYPHENMIN 3, COMPOUND…, NOHYPHEN…
            const QStringList parts = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (parts.size() == 2 && parts.at(0) == QLatin1String("LEFTHYPHENMIN")) {
                p.leftMin = qMax(1, parts.at(1).toInt());
            } else if (parts.size() == 2 && parts.at(0) == QLatin1String("RIGHTHYPHENMIN")) {
                p.rightMin = qMax(1, parts.at(1).toInt());
            }
            continue;
        }
        const QString pattern = line.section(QLatin1Char(' '), 0, 0);
        if (pattern.contains(QLatin1Char('/'))) {
            continue;  // non-standard (hyphen's "ab1c/a=b,1,2") patterns: not used by these files
        }
        QString letters;
        QByteArray values(1, 0);
        for (const QChar ch : pattern) {
            if (ch.isDigit()) {
                values[values.size() - 1] = char(ch.digitValue());
            } else {
                letters += normalized(ch);
                values.append(char(0));
            }
        }
        if (!letters.isEmpty()) {
            if (letters.contains(QChar(0x0451))) {
                p.m_foldYo = false;
            }
            p.m_patterns.insert(letters, values);
            p.m_maxLength = qMax(p.m_maxLength, int(letters.size()));
        }
    }
    return p;
}

QList<int> Patterns::breaks(QStringView word) const
{
    QList<int> result;
    const qsizetype n = word.size();
    if (m_patterns.isEmpty() || n < leftMin + rightMin) {
        return result;
    }
    QString w;
    w.reserve(n + 2);
    w += QLatin1Char('.');
    for (const QChar ch : word) {
        const QChar c = normalized(ch);
        w += m_foldYo && c == QChar(0x0451) ? QChar(0x0435) : c;
    }
    w += QLatin1Char('.');
    QList<char> points(w.size() + 1, 0);
    for (qsizetype i = 0; i < w.size(); ++i) {
        const qsizetype longest = qMin<qsizetype>(m_maxLength, w.size() - i);
        for (qsizetype length = 1; length <= longest; ++length) {
            const auto it = m_patterns.constFind(w.mid(i, length));
            if (it == m_patterns.cend()) {
                continue;
            }
            const QByteArray &values = *it;
            for (qsizetype k = 0; k < values.size(); ++k) {
                points[i + k] = qMax(points[i + k], values.at(k));
            }
        }
    }
    // points[j] is the value between w[j-1] and w[j]; a break before word[p] is points[p + 1].
    for (int p = leftMin; p <= n - rightMin; ++p) {
        if (points.at(p + 1) % 2 == 1 && !isApostrophe(word.at(p)) && !isApostrophe(word.at(p - 1))
            && !word.at(p).isMark()) {
            result << p;
        }
    }
    return result;
}

QString Patterns::hyphenated(QStringView word) const
{
    const QList<int> points = breaks(word);
    if (points.isEmpty()) {
        return word.toString();
    }
    QString out;
    out.reserve(word.size() + points.size());
    int from = 0;
    for (const int p : points) {
        out += word.mid(from, p - from);
        out += kSoftHyphen;
        from = p;
    }
    out += word.mid(from);
    return out;
}

const Patterns *forLanguage(const QString &language)
{
    const QString code = language.trimmed().toLower().section(QLatin1Char('-'), 0, 0).section(QLatin1Char('_'), 0, 0);
    static const QHash<QString, QString> files{{QStringLiteral("ru"), QStringLiteral("hyph_ru_RU.dic")},
                                               {QStringLiteral("be"), QStringLiteral("hyph_be_BY.dic")},
                                               {QStringLiteral("uk"), QStringLiteral("hyph_uk_UA.dic")},
                                               {QStringLiteral("pl"), QStringLiteral("hyph_pl_PL.dic")}};
    const QString file = files.value(code);
    if (file.isEmpty()) {
        return nullptr;
    }
    static QMutex mutex;
    static std::map<QString, std::unique_ptr<Patterns>> loaded;
    const QMutexLocker lock(&mutex);
    auto &slot = loaded[code];
    if (!slot) {
        QFile dic(QStringLiteral(":/hyphenation/") + file);
        slot = std::make_unique<Patterns>(dic.open(QIODevice::ReadOnly) ? Patterns::fromDic(dic.readAll()) : Patterns());
    }
    return slot->isEmpty() ? nullptr : slot.get();
}

int hyphenateBook(Ebook::Book *book)
{
    const Patterns *patterns = forLanguage(book->metadata.language);
    if (!patterns) {
        return 0;
    }
    for (const Ebook::Document &document : std::as_const(book->documents)) {
        if (hasSoftHyphens(document.html)) {
            return 0;  // hyphenated already (by the publisher or an earlier conversion)
        }
    }
    Hyphenation h{*patterns, {}, 0};
    for (Ebook::Document &document : book->documents) {
        h.node(document.html);
    }
    if (h.words > 0) {
        // Break only at the soft hyphens (readers' own dictionaries would add other points).
        static const QString rule = QStringLiteral(
            "\nbody { -webkit-hyphens: manual; -epub-hyphens: manual; hyphens: manual; adobe-hyphenate: explicit; }\n");
        for (Ebook::Stylesheet &sheet : book->stylesheets) {
            if (!sheet.text.contains(QLatin1String("adobe-hyphenate: explicit"))) {
                sheet.text += rule;
            }
        }
    }
    return h.words;
}

} // namespace Hyphenator
