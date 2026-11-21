#pragma once

#include <QList>
#include <QSet>
#include <QSqlDatabase>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>

// Full-text search over the text of the books (PDF/DjVu text layers by default; FB2, EPUB,
// DOCX, RTF, MOBI/AZW3 on request).
//
// The index is a separate SQLite file next to the library database
// (indexPathFor("books.sqlite") == "books.fulltext.sqlite"), so the library DB and its schema
// (the web server contract) are untouched. It holds:
//   docs  — one row per indexed file, keyed by books.book_key (stable across rescans), with the
//           file size / mtime used to skip unchanged books on the next run;
//   pages — FTS5 table (unicode61, remove_diacritics 2), one row per page (pdf, djvu) or per
//           ~4000-character chunk (other formats); rowid = (docs.id << 20) | page index.
// Text is stored with 'ё' folded to 'е' (query too), so both spellings match.
//
// Threading: an instance owns its own SQLite connection, which Qt ties to the thread that
// called open(). Create one instance per thread (e.g. one in the GUI thread for searching and
// one inside the indexing worker). Indexing commits in batches; the index is in WAL mode, so
// searches from another connection keep working (they see the last committed batch). The library
// DB is only read (one short read-only query at the start of indexBooks; ATTACH read-only for
// searches).
struct FullTextHit {
    int bookId = 0;      // books.id to show (another format of a multi-format book → its primary
                         // row); 0 = the book is no longer in the library DB
    int fileBookId = 0;  // books.id of the indexed file itself (== bookId unless format_of)
    QString bookKey;
    QString format;      // "pdf", "djvu", ...
    QString title;       // title when indexed
    int page = 0;        // 1-based page (pdf, djvu); 0 = format without pages
    QString snippet;     // plain text around the match; matches between kMatchStart / kMatchEnd
    double rank = 0;     // FTS5 bm25: smaller (more negative) = better
};

struct FullTextStats {
    int candidates = 0;   // library books of the selected formats
    int indexed = 0;      // (re)indexed with text
    int noText = 0;       // read, but without a text layer (scans) — remembered, skipped next time
    int failed = 0;       // unreadable — remembered (retryFailed to try again)
    int unchanged = 0;    // skipped: same size/mtime as when indexed
    int unsupported = 0;  // no extractor available (e.g. no QtPdf and no pdftotext) — not remembered
    int missing = 0;      // file not found on disk (library not mounted?) — not remembered
    int removed = 0;      // documents dropped because their book left the library
    qint64 pages = 0;     // pages / chunks written
    qint64 characters = 0;
    qint64 elapsedMs = 0;
    bool canceled = false;
    QString error;        // fatal error (index not usable); per-book problems only count in failed
};

struct FullTextCounts {
    int documents = 0;   // docs rows
    int withText = 0;
    int noText = 0;
    int failed = 0;
    qint64 pages = 0;
    qint64 fileSize = 0;  // bytes of the index file (+ WAL)
};

class FullTextIndex {
public:
    // Snippet match markers (plain text; see snippetToHtml).
    static constexpr QChar kMatchStart = QChar(0x02);
    static constexpr QChar kMatchEnd = QChar(0x03);

    struct Options {
        QStringList formats = defaultFormats();  // subset of supportedFormats()
        int threads = 0;                         // extraction threads, 0 = auto
        bool retryFailed = false;                // re-read books that failed last time
        bool removeMissing = true;               // drop documents whose book left the library
        // "auto" = QtPdf when the build has it, else pdftotext; "pdftotext"; "qtpdf".
        QString pdfExtractor = QStringLiteral("auto");
        int commitIntervalMs = 3000;             // max time between commits
    };
    // done/total over the candidates (unchanged ones count as done), title of the current book.
    // Called on the indexing thread.
    using Progress = std::function<void(int done, int total, const QString &currentTitle)>;

    FullTextIndex();
    ~FullTextIndex();
    FullTextIndex(const FullTextIndex &) = delete;
    FullTextIndex &operator=(const FullTextIndex &) = delete;

    // "<db path without .sqlite>.fulltext.sqlite" (".fulltext.sqlite" appended for other names).
    static QString indexPathFor(const QString &libraryDbPath);
    // True when Qt's SQLite has FTS5 (checked once on an in-memory DB).
    static bool isAvailable(QString *why = nullptr);
    static QStringList defaultFormats();    // pdf, djvu
    static QStringList supportedFormats();  // pdf, djvu, fb2, epub, docx, rtf, mobi, azw3
    // User query → FTS5 MATCH expression: words become AND-ed prefix terms ("квант физ" →
    // "квант"* "физ"*), "quoted phrases" stay phrases, -word excludes, OR is kept; every term is
    // quoted, so FTS5 syntax characters are harmless. Empty when nothing searchable is left.
    static QString ftsQuery(const QString &userQuery);
    // Snippet → HTML: text escaped, matches in <b>…</b>.
    static QString snippetToHtml(const QString &snippet);

    // Opens (creates when missing) the index of the library DB. Uses the calling thread.
    bool open(const QString &libraryDbPath, QString *errorMessage = nullptr);
    void close();
    bool isOpen() const;
    QString indexPath() const { return m_indexPath; }
    QString libraryDbPath() const { return m_libraryDbPath; }

    // Incremental: new/changed books are (re)indexed, unchanged ones skipped. cancel may be set
    // from any thread; what was committed stays (the next run continues from there).
    FullTextStats indexBooks(const Options &options, const Progress &progress = nullptr,
                             const std::atomic_bool *cancel = nullptr);

    // Best pages by bm25, at most maxHitsPerBook per file. snippetTokens = snippet length in words.
    QList<FullTextHit> search(const QString &query, int limit = 100, int maxHitsPerBook = 3,
                              int snippetTokens = 24, QString *errorMessage = nullptr) const;
    // Matching pages of one book (by book_key), in page order.
    QList<FullTextHit> searchInBook(const QString &bookKey, const QString &query, int limit = 500,
                                    int snippetTokens = 24, QString *errorMessage = nullptr) const;
    // books.id values (multi-format books: the primary row's id, as listed in the table) of the
    // CURRENT library DB whose text matches. Combine with BookDatabase::queryBookIds results.
    QSet<int> matchingBookIds(const QString &query, QString *errorMessage = nullptr) const;
    // Drops documents whose book_key is no longer in the library DB. Returns the count, -1 = error.
    int removeMissing(QString *errorMessage = nullptr);
    // Removes everything (keeps the file).
    bool clear(QString *errorMessage = nullptr);
    FullTextCounts counts() const;

private:
    bool ensureSchema(QString *errorMessage);
    bool attachLibrary(QString *errorMessage) const;
    void detachLibrary() const;
    QList<FullTextHit> runSearch(const QString &sql, const QVariantList &binds, int limit, int maxHitsPerBook,
                                 const QString &match, int snippetTokens, QString *errorMessage) const;

    QString m_connectionName;
    QSqlDatabase m_db;
    QString m_indexPath;
    QString m_libraryDbPath;
};
