#pragma once

#include "book_types.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <memory>

// What the app learns from all collections at once, built in a background thread:
//  * which books exist in more than one collection ("also in Librusec"), matched by
//    BookMatching::normalizedTitle + author keys, so different files/formats/editions match;
//  * genre statistics for suggesting a genre for books that have none (PDF/DjVu folders):
//    genres of other books in the same folder, of the same author, folder names that are
//    genre names, and a naive Bayes model over title words.
// The object is immutable once built and may be shared between threads.
class CollectionInsights {
public:
    struct Source {
        QString collectionId;   // AppSettings collection id
        QString name;           // display name
        QString databasePath;
    };

    struct GenreSuggestion {
        QString code;
        double confidence = 0;  // 0..1
        QStringList reasons;    // "folder", "author", "folder_name", "title"
    };

    // Reads every source database read-only. `cancel` may stop it early (returns nullptr).
    static std::shared_ptr<const CollectionInsights> build(const QList<Source> &sources,
                                                           const std::atomic_bool *cancel = nullptr);

    QList<Source> sources() const { return m_sources; }
    int bookCount() const { return int(m_entries.size()); }
    qint64 buildMs() const { return m_buildMs; }

    // Ids (in collection `collectionId`) of books that some other collection also has.
    QSet<int> idsAlsoElsewhere(const QString &collectionId) const { return m_matched.value(collectionId); }
    bool isAlsoElsewhere(const QString &collectionId, int bookId) const;
    // Other collections that have this book: collection id → its formats ("fb2", "epub, pdf").
    QList<QPair<QString, QString>> alsoIn(const QString &collectionId, const BookRecord &book) const;

    // Best genres for a book (most likely first, at most `limit`); `book` as loaded by
    // BookDatabase (absolute archivePath).
    QList<GenreSuggestion> suggestGenres(const QString &collectionId, const BookRecord &book, int limit = 3) const;

    // Folder of a plain file (absolute, as in loaded records); "" for archive members.
    static QString folderOf(const BookRecord &book);

private:
    struct Entry {
        quint64 title = 0;
        quint32 author = 0;   // 0 = no author
        quint16 source = 0;   // index in m_sources
        quint8 format = 0;    // index in m_formats
        bool longTitle = false;
        qint32 id = 0;
    };
    using Counts = QHash<int, float>;  // genre index → weight

    bool entriesMatch(const Entry &a, const Entry &b) const;
    int sourceIndex(const QString &collectionId) const;

    QList<Source> m_sources;
    QStringList m_roots;                         // library folder per source ("" = paths are absolute)
    std::vector<Entry> m_entries;               // sorted by (title, source)
    QHash<QString, QSet<int>> m_matched;            // collection id → book ids
    QStringList m_formats;

    QStringList m_genres;                        // genre index → code
    QVector<float> m_genreTotals;                // books per genre (weighted)
    QVector<float> m_genreStemTotals;            // stems seen per genre
    float m_labeledBooks = 0;
    QHash<quint32, Counts> m_authorGenres;
    QHash<QString, Counts> m_folderGenres;       // "<source>|<folder>"
    QHash<QString, Counts> m_stemGenres;
    qint64 m_buildMs = 0;
};
