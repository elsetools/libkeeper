#include "collection_insights.h"

#include "book_matching.h"
#include "genre_catalog.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QThread>
#include <QUuid>

#include <algorithm>
#include <cmath>

namespace {

constexpr int kLongTitle = 12;  // a title this long matches even when one side has no author

quint32 authorHash(const QString &key)
{
    const quint64 hash = BookMatching::hash64(key);
    const quint32 folded = quint32(hash ^ (hash >> 32));
    return folded == 0 ? 1 : folded;
}

QStringList genreCodes(const QString &joined)
{
    QStringList codes;
    for (const QString &part : joined.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const QString code = part.trimmed();
        if (!code.isEmpty()) {
            codes << code;
        }
    }
    return codes;
}

void addCounts(QHash<int, float> &target, const QVector<int> &genres, float weight)
{
    for (const int genre : genres) {
        target[genre] += weight;
    }
}

} // namespace

QString CollectionInsights::folderOf(const BookRecord &book)
{
    return book.entryPath.isEmpty() ? QFileInfo(book.archivePath).path() : QString();
}

std::shared_ptr<const CollectionInsights> CollectionInsights::build(const QList<Source> &sources,
                                                                    const std::atomic_bool *cancel)
{
    QElapsedTimer timer;
    timer.start();
    auto insights = std::make_shared<CollectionInsights>();
    insights->m_sources = sources;
    QHash<QString, int> genreIndex;
    QHash<QString, int> formatIndex;
    const auto genreId = [&](const QString &code) {
        auto it = genreIndex.constFind(code);
        if (it != genreIndex.constEnd()) {
            return *it;
        }
        const int id = int(insights->m_genres.size());
        insights->m_genres << code;
        insights->m_genreTotals << 0.f;
        insights->m_genreStemTotals << 0.f;
        genreIndex.insert(code, id);
        return id;
    };
    const auto formatId = [&](const QString &format) {
        auto it = formatIndex.constFind(format);
        if (it != formatIndex.constEnd()) {
            return *it;
        }
        const int id = int(insights->m_formats.size());
        insights->m_formats << format;
        formatIndex.insert(format, id);
        return id;
    };

    for (int sourceIndex = 0; sourceIndex < sources.size(); ++sourceIndex) {
        const Source &source = sources.at(sourceIndex);
        const QString connectionName = QStringLiteral("insights-%1").arg(QUuid::createUuid().toString(QUuid::Id128));
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
            db.setDatabaseName(source.databasePath);
            db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
            if (db.open()) {
                QString root;
                {
                    QSqlQuery setting(db);
                    if (setting.exec(QStringLiteral("SELECT value FROM settings WHERE key = 'absoluteLibraryPath'"))
                        && setting.next()) {
                        root = QDir::cleanPath(setting.value(0).toString());
                    }
                }
                insights->m_roots << root;
                QSqlQuery query(db);
                query.setForwardOnly(true);
                if (query.exec(QStringLiteral("SELECT id, title, author, genre, archive_path, entry_path, "
                                              "COALESCE(formats, format) FROM books WHERE format_of IS NULL"))) {
                    int row = 0;
                    while (query.next()) {
                        if ((++row & 4095) == 0 && cancel && cancel->load()) {
                            break;
                        }
                        const int id = query.value(0).toInt();
                        const QString title = query.value(1).toString();
                        const QString normalized = BookMatching::normalizedTitle(title);
                        if (normalized.isEmpty()) {
                            continue;
                        }
                        const QStringList authors = BookMatching::authorKeys(query.value(2).toString());
                        Entry entry;
                        entry.title = BookMatching::hash64(normalized);
                        entry.source = quint16(sourceIndex);
                        entry.format = quint8(qMin(255, formatId(query.value(6).toString())));
                        entry.longTitle = normalized.size() >= kLongTitle;
                        entry.id = id;
                        QVector<quint32> authorHashes;
                        for (const QString &author : authors) {
                            authorHashes << authorHash(author);
                        }
                        if (authorHashes.isEmpty()) {
                            insights->m_entries.push_back(entry);
                        }
                        for (const quint32 hash : std::as_const(authorHashes)) {
                            entry.author = hash;
                            insights->m_entries.push_back(entry);
                        }

                        // Genre statistics from books that have genres.
                        const QStringList codes = genreCodes(query.value(3).toString());
                        if (codes.isEmpty()) {
                            continue;
                        }
                        QVector<int> genres;
                        for (const QString &code : codes) {
                            genres << genreId(code);
                        }
                        const float weight = 1.f / float(genres.size());
                        insights->m_labeledBooks += 1.f;
                        for (const int genre : std::as_const(genres)) {
                            insights->m_genreTotals[genre] += weight;
                        }
                        for (const quint32 hash : std::as_const(authorHashes)) {
                            addCounts(insights->m_authorGenres[hash], genres, weight);
                        }
                        if (query.value(5).toString().isEmpty()) {
                            QString path = query.value(4).toString();
                            if (!root.isEmpty() && QFileInfo(path).isRelative()) {
                                path = root + QLatin1Char('/') + path;
                            }
                            addCounts(insights->m_folderGenres[QString::number(sourceIndex) + QLatin1Char('|')
                                                               + QFileInfo(path).path()],
                                      genres, weight);
                        }
                        for (const QString &stem : BookMatching::titleStems(title)) {
                            addCounts(insights->m_stemGenres[stem], genres, weight);
                            for (const int genre : std::as_const(genres)) {
                                insights->m_genreStemTotals[genre] += weight;
                            }
                        }
                    }
                }
                db.close();
            }
        }
        QSqlDatabase::removeDatabase(connectionName);
        while (insights->m_roots.size() <= sourceIndex) {
            insights->m_roots << QString();
        }
        if (cancel && cancel->load()) {
            return nullptr;
        }
    }

    auto &entries = insights->m_entries;
    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        return a.title != b.title ? a.title < b.title : a.source < b.source;
    });
    // Books present in more than one collection: runs of one title that span sources.
    for (size_t begin = 0; begin < entries.size();) {
        size_t end = begin + 1;
        while (end < entries.size() && entries[end].title == entries[begin].title) {
            ++end;
        }
        if (entries[begin].source != entries[end - 1].source) {
            for (size_t i = begin; i < end; ++i) {
                QSet<int> &matched = insights->m_matched[sources.at(entries[i].source).collectionId];
                if (matched.contains(entries[i].id)) {
                    continue;
                }
                for (size_t j = begin; j < end; ++j) {
                    if (entries[j].source != entries[i].source && insights->entriesMatch(entries[i], entries[j])) {
                        matched.insert(entries[i].id);
                        break;
                    }
                }
            }
        }
        begin = end;
    }
    insights->m_buildMs = timer.elapsed();
    return insights;
}

bool CollectionInsights::entriesMatch(const Entry &a, const Entry &b) const
{
    if (a.author != 0 && b.author != 0) {
        return a.author == b.author;
    }
    return a.longTitle && b.longTitle;
}

int CollectionInsights::sourceIndex(const QString &collectionId) const
{
    for (int i = 0; i < m_sources.size(); ++i) {
        if (m_sources.at(i).collectionId == collectionId) {
            return i;
        }
    }
    return -1;
}

bool CollectionInsights::isAlsoElsewhere(const QString &collectionId, int bookId) const
{
    const auto it = m_matched.constFind(collectionId);
    return it != m_matched.constEnd() && it->contains(bookId);
}

QList<QPair<QString, QString>> CollectionInsights::alsoIn(const QString &collectionId, const BookRecord &book) const
{
    QList<QPair<QString, QString>> result;
    const int own = sourceIndex(collectionId);
    const QString normalized = BookMatching::normalizedTitle(book.title);
    if (normalized.isEmpty()) {
        return result;
    }
    Entry probe;
    probe.title = BookMatching::hash64(normalized);
    probe.longTitle = normalized.size() >= kLongTitle;
    QVector<quint32> authors;
    for (const QString &key : BookMatching::authorKeys(book.author)) {
        authors << authorHash(key);
    }
    if (authors.isEmpty()) {
        authors << 0;
    }
    const auto range = std::equal_range(m_entries.begin(), m_entries.end(), probe,
                                        [](const Entry &a, const Entry &b) { return a.title < b.title; });
    QHash<int, QStringList> formatsBySource;
    for (auto it = range.first; it != range.second; ++it) {
        if (it->source == own) {
            continue;
        }
        bool matches = false;
        for (const quint32 author : std::as_const(authors)) {
            probe.author = author;
            matches = matches || entriesMatch(probe, *it);
        }
        if (matches) {
            const QString format = m_formats.value(it->format);
            QStringList &formats = formatsBySource[it->source];
            for (const QString &part : format.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                if (!formats.contains(part)) {
                    formats << part;
                }
            }
        }
    }
    for (int i = 0; i < m_sources.size(); ++i) {
        if (formatsBySource.contains(i)) {
            result << qMakePair(m_sources.at(i).collectionId, formatsBySource.value(i).join(QStringLiteral(", ")));
        }
    }
    return result;
}

QList<CollectionInsights::GenreSuggestion> CollectionInsights::suggestGenres(const QString &collectionId, const BookRecord &book,
                                                                             int limit) const
{
    QHash<QString, GenreSuggestion> byCode;
    const auto add = [&](const QString &code, double score, const QString &reason) {
        if (code.isEmpty() || score <= 0) {
            return;
        }
        GenreSuggestion &suggestion = byCode[code];
        suggestion.code = code;
        suggestion.confidence += score;
        if (!suggestion.reasons.contains(reason)) {
            suggestion.reasons << reason;
        }
    };
    // Shares of a count table; only genres with a meaningful share.
    const auto addShares = [&](const Counts &counts, double weight, const QString &reason, float minimumTotal) {
        float total = 0;
        for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
            total += it.value();
        }
        if (total < minimumTotal) {
            return;
        }
        for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
            const double share = it.value() / total;
            if (share >= 0.2) {
                add(m_genres.value(it.key()), weight * share, reason);
            }
        }
    };

    // 1. Other books in the same folder (a folder is usually one subject).
    const int own = sourceIndex(collectionId);
    const QString folder = folderOf(book);
    if (own >= 0 && !folder.isEmpty()) {
        addShares(m_folderGenres.value(QString::number(own) + QLatin1Char('|') + folder), 3.0, QStringLiteral("folder"), 1);
    }
    // 2. The same author's other books, in every collection.
    for (const QString &key : BookMatching::authorKeys(book.author)) {
        addShares(m_authorGenres.value(authorHash(key)), 3.0, QStringLiteral("author"), 1);
    }
    // 3. Folder names inside the library that are genre names ("Математика", "History/Military").
    const QString root = own >= 0 ? m_roots.value(own) : QString();
    if (!folder.isEmpty() && !root.isEmpty() && folder.startsWith(root + QLatin1Char('/'))) {
        const QStringList parts = folder.mid(root.size() + 1).split(QLatin1Char('/'), Qt::SkipEmptyParts);
        for (int i = 0; i < parts.size(); ++i) {
            const QStringList codes = GenreCatalog::codesMatching(parts.at(i).trimmed());
            if (!codes.isEmpty() && codes.size() <= 3) {
                for (const QString &code : codes) {
                    add(code, (i == parts.size() - 1 ? 2.0 : 1.5) / codes.size(), QStringLiteral("folder_name"));
                }
                continue;
            }
            // Single words of the folder name, without inflection ("Мир математики" → "математ").
            for (const QString &word : parts.at(i).split(QRegularExpression(QStringLiteral("[^\\w]+")), Qt::SkipEmptyParts)) {
                static const QStringList generic{QStringLiteral("collection"), QStringLiteral("publishing"),
                                                 QStringLiteral("library"),    QStringLiteral("books"),
                                                 QStringLiteral("коллекция"),  QStringLiteral("библиотека"),
                                                 QStringLiteral("книги"),      QStringLiteral("сборник"),
                                                 QStringLiteral("калекцыя"),   QStringLiteral("бібліятэка")};
                if (word.size() < 5 || generic.contains(word.toLower())) {
                    continue;
                }
                const QStringList wordCodes = GenreCatalog::codesMatching(word.left(qMax(5, int(word.size()) - 2)));
                if (!wordCodes.isEmpty() && wordCodes.size() <= 2) {
                    for (const QString &code : wordCodes) {
                        add(code, 1.2 / wordCodes.size(), QStringLiteral("folder_name"));
                    }
                }
            }
        }
    }
    // 4. Title words: each known word votes with its genre distribution, weighted by how
    //    specific it is (a word seen with one genre counts, "мир"/"история" hardly at all).
    const QStringList stems = BookMatching::titleStems(book.title);
    QHash<int, double> votes;
    double weightSum = 0;
    for (const QString &stem : stems) {
        const auto it = m_stemGenres.constFind(stem);
        if (it == m_stemGenres.constEnd()) {
            continue;
        }
        float total = 0, best = 0;
        for (auto genre = it->cbegin(); genre != it->cend(); ++genre) {
            total += genre.value();
            best = qMax(best, genre.value());
        }
        if (total < 4) {
            continue;  // too rare to say anything
        }
        const double specificity = double(best / total) * double(best / total);
        weightSum += specificity;
        for (auto genre = it->cbegin(); genre != it->cend(); ++genre) {
            votes[genre.key()] += specificity * genre.value() / total;
        }
    }
    if (weightSum >= 0.15) {
        QVector<QPair<double, int>> ranked;
        for (auto it = votes.cbegin(); it != votes.cend(); ++it) {
            ranked << qMakePair(it.value() / weightSum, it.key());
        }
        std::sort(ranked.begin(), ranked.end(), [](const auto &x, const auto &y) { return x.first > y.first; });
        for (int i = 0; i < qMin(3, int(ranked.size())); ++i) {
            if (ranked.at(i).first >= 0.3) {
                add(m_genres.value(ranked.at(i).second), 2.0 * ranked.at(i).first * qMin(1.0, weightSum),
                    QStringLiteral("title"));
            }
        }
    }

    QList<GenreSuggestion> result = byCode.values();
    std::sort(result.begin(), result.end(), [](const GenreSuggestion &a, const GenreSuggestion &b) {
        return a.confidence != b.confidence ? a.confidence > b.confidence : a.code < b.code;
    });
    double total = 0;
    for (const GenreSuggestion &suggestion : std::as_const(result)) {
        total += suggestion.confidence;
    }
    // Confidence: share of the evidence, damped when there is little evidence overall.
    for (GenreSuggestion &suggestion : result) {
        suggestion.confidence = total > 0 ? suggestion.confidence / total * qMin(1.0, total / 3.0) : 0;
    }
    if (result.size() > limit) {
        result.erase(result.begin() + limit, result.end());
    }
    return result;
}
