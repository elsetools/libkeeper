#include "fulltext_index.h"

#include "archive_scanner.h"
#include "book_content.h"
#include "document_formats.h"
#include "ebook_model.h"
#include "zip_reader.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QRegularExpression>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QThread>
#include <QUrl>
#include <QUuid>
#include <QXmlStreamReader>

#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <thread>

namespace {

constexpr int kPageBits = 20;                       // rowid = (doc id << 20) | page index
constexpr qint64 kMaxPages = (qint64(1) << kPageBits) - 1;
constexpr int kChunkChars = 4000;                   // "page" size of formats without pages
constexpr int kMaxPageChars = 200000;
constexpr int kSchemaVersion = 1;

enum Status { StatusText = 0, StatusNoText = 1, StatusFailed = 2 };

void setError(QString *target, const QString &message)
{
    if (target) {
        *target = message;
    }
}

QString sqlError(const QSqlQuery &query)
{
    return query.lastError().text();
}

// ё → е (both in the text and in queries), soft hyphens dropped, words hyphenated at a line end
// joined ("сло-\nво" → "слово" when the next line starts with a lower-case letter), every run of
// whitespace / control characters collapsed into one space.
QString normalizeText(const QString &text)
{
    QString out;
    out.reserve(text.size());
    const qsizetype n = text.size();
    bool space = true;  // drop leading whitespace
    for (qsizetype i = 0; i < n; ++i) {
        QChar c = text.at(i);
        const char16_t u = c.unicode();
        if (u == 0x00AD) {
            continue;
        }
        if (u == u'-' && i + 1 < n) {
            qsizetype j = i + 1;
            while (j < n && (text.at(j) == u'\r' || text.at(j) == u' ')) {
                ++j;
            }
            if (j < n && text.at(j) == u'\n') {
                ++j;
                while (j < n && text.at(j).isSpace()) {
                    ++j;
                }
                if (j < n && text.at(j).isLower() && i > 0 && text.at(i - 1).isLetter()) {
                    i = j - 1;
                    continue;
                }
            }
        }
        if (u == 0x0451) {
            c = QChar(0x0435);
        } else if (u == 0x0401) {
            c = QChar(0x0415);
        }
        if (c.isSpace() || u < 0x20 || c.category() == QChar::Other_Control) {
            if (!space) {
                out += QLatin1Char(' ');
                space = true;
            }
            continue;
        }
        out += c;
        space = false;
    }
    if (out.endsWith(QLatin1Char(' '))) {
        out.chop(1);
    }
    return out;
}

// Normalized text cut into chunks of about kChunkChars at word boundaries.
QStringList chunkText(const QString &text)
{
    QStringList chunks;
    const QString normalized = normalizeText(text);
    qsizetype pos = 0;
    while (pos < normalized.size() && chunks.size() < kMaxPages) {
        qsizetype end = qMin(pos + kChunkChars, normalized.size());
        if (end < normalized.size()) {
            const qsizetype space = normalized.lastIndexOf(QLatin1Char(' '), end);
            if (space > pos + kChunkChars / 2) {
                end = space;
            }
        }
        chunks.append(normalized.mid(pos, end - pos).trimmed());
        pos = end;
    }
    return chunks;
}

QString fb2Text(const QByteArray &bytes)
{
    QString xml = BookContent::decodeXml(bytes);
    if (xml.isNull()) {
        xml = QString::fromUtf8(bytes);
    }
    const qsizetype binary = xml.indexOf(QLatin1String("<binary"));
    if (binary >= 0) {
        xml.truncate(binary);
    }
    const qsizetype body = xml.indexOf(QLatin1String("<body"));
    if (body > 0) {
        xml.remove(0, body);
    }
    return BookContent::htmlToPlainText(xml, std::numeric_limits<int>::max());
}

QString xhtmlText(const QByteArray &bytes)
{
    QString html = BookContent::decodeXml(bytes);
    if (html.isNull()) {
        html = QString::fromUtf8(bytes);
    }
    static const QRegularExpression head(QStringLiteral("<head\\b.*?</head\\s*>"),
                                         QRegularExpression::DotMatchesEverythingOption
                                             | QRegularExpression::CaseInsensitiveOption);
    html.remove(head);
    return BookContent::htmlToPlainText(html, std::numeric_limits<int>::max());
}

QString epubText(const QByteArray &bytes)
{
    ZipReader zip;
    QString error;
    if (!zip.openData(bytes, &error)) {
        return {};
    }
    QString opfPath;
    {
        QXmlStreamReader reader(zip.read(QStringLiteral("META-INF/container.xml"), &error));
        while (!reader.atEnd() && opfPath.isEmpty()) {
            if (reader.readNext() == QXmlStreamReader::StartElement && reader.name() == u"rootfile") {
                opfPath = reader.attributes().value(QStringLiteral("full-path")).toString();
            }
        }
    }
    QStringList documents;
    if (!opfPath.isEmpty()) {
        QHash<QString, QString> manifest;  // id → href
        QStringList spine;
        QXmlStreamReader reader(zip.read(opfPath, &error));
        while (!reader.atEnd()) {
            if (reader.readNext() != QXmlStreamReader::StartElement) {
                continue;
            }
            if (reader.name() == u"item") {
                manifest.insert(reader.attributes().value(QStringLiteral("id")).toString(),
                                reader.attributes().value(QStringLiteral("href")).toString());
            } else if (reader.name() == u"itemref") {
                spine.append(reader.attributes().value(QStringLiteral("idref")).toString());
            }
        }
        for (const QString &id : std::as_const(spine)) {
            const QString href = manifest.value(id);
            if (!href.isEmpty()) {
                documents.append(Ebook::resolveHref(opfPath, href));
            }
        }
    }
    if (documents.isEmpty()) {
        for (const QString &name : zip.entryNames()) {
            if (name.endsWith(QLatin1String(".xhtml"), Qt::CaseInsensitive) || name.endsWith(QLatin1String(".html"), Qt::CaseInsensitive)
                || name.endsWith(QLatin1String(".htm"), Qt::CaseInsensitive)) {
                documents.append(name);
            }
        }
        documents.sort();
    }
    QString text;
    for (const QString &document : std::as_const(documents)) {
        const QByteArray data = zip.read(document, &error);
        if (!data.isEmpty()) {
            text += xhtmlText(data);
            text += QLatin1Char('\n');
        }
    }
    return text;
}

// Runs a text extractor; stdout or a null array (not started / failed / timed out / canceled).
QByteArray runTool(const QString &program, const QStringList &arguments, const std::atomic_bool *cancel,
                   int timeoutMs, QString *error)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::SeparateChannels);
    process.start(program, arguments);
    if (!process.waitForStarted(10000)) {
        setError(error, QStringLiteral("%1 did not start").arg(program));
        return {};
    }
    process.closeWriteChannel();
    QElapsedTimer timer;
    timer.start();
    QByteArray output;
    while (!process.waitForFinished(200)) {
        output += process.readAllStandardOutput();
        if ((cancel && cancel->load()) || timer.hasExpired(timeoutMs)) {
            process.kill();
            process.waitForFinished(2000);
            setError(error, cancel && cancel->load() ? QStringLiteral("canceled")
                                                     : QStringLiteral("%1 timed out").arg(program));
            return {};
        }
        if (process.state() == QProcess::NotRunning) {
            break;
        }
    }
    output += process.readAllStandardOutput();
    if (process.exitStatus() != QProcess::NormalExit || (process.exitCode() != 0 && output.isEmpty())) {
        setError(error, QStringLiteral("%1 failed: %2").arg(program, QString::fromLocal8Bit(process.readAllStandardError()).trimmed()));
        return {};
    }
    if (output.isNull()) {
        output = QByteArray("");
    }
    return output;
}

// Pages of pdftotext / djvutxt output (form feed after every page).
QStringList splitPages(const QByteArray &output)
{
    QStringList pages = QString::fromUtf8(output).split(QChar(0x0c));
    if (pages.size() > 1 && pages.last().trimmed().isEmpty()) {
        pages.removeLast();
    }
    return pages;
}

QString pdftotextExecutable()
{
    static const QString path = QStandardPaths::findExecutable(QStringLiteral("pdftotext"));
    return path;
}

QString djvutxtExecutable()
{
    static const QString path = QStandardPaths::findExecutable(QStringLiteral("djvutxt"));
    return path;
}

struct Candidate {
    int id = 0;
    QString bookKey;
    QString storedPath;  // archive_path as in the library DB
    QString absolutePath;
    QString entryPath;
    QString format;
    QString title;
    qint64 bookSize = 0;
    qint64 fileSize = -1;
    qint64 mtime = -1;
};

struct Extracted {
    int index = -1;
    int status = StatusFailed;
    bool unsupported = false;  // no extractor available: do not remember
    bool paged = false;
    int pageCount = 0;
    QStringList pages;         // normalized; paged: index = page - 1
    QString method;
    QString error;
};

struct ExtractOptions {
    QString pdfExtractor;
};

Extracted extractBook(const Candidate &book, const ExtractOptions &options, const std::atomic_bool *cancel)
{
    Extracted result;
    QFile file;
    QByteArray bytes;
    QBuffer buffer;
    QIODevice *device = nullptr;
    if (book.entryPath.isEmpty()) {
        file.setFileName(book.absolutePath);
        if (!file.open(QIODevice::ReadOnly)) {
            result.error = file.errorString();
            return result;
        }
        device = &file;
    } else {
        QString error;
        bytes = ZipReader::readEntryChain(book.absolutePath, ArchiveScanner::splitEntryPath(book.entryPath), &error);
        if (bytes.isEmpty()) {
            result.error = error.isEmpty() ? QStringLiteral("cannot read the archive entry") : error;
            return result;
        }
        buffer.setData(bytes);
        buffer.open(QIODevice::ReadOnly);
        device = &buffer;
    }
    // External tools need a file: the book itself, or a temporary copy of a zip entry.
    QTemporaryFile temporary(QDir::tempPath() + QStringLiteral("/libkeeper-fulltext-XXXXXX.") + book.format);
    auto filePath = [&]() -> QString {
        if (book.entryPath.isEmpty()) {
            return book.absolutePath;
        }
        if (temporary.fileName().isEmpty() || !temporary.isOpen()) {
            if (!temporary.open() || temporary.write(bytes) != bytes.size() || !temporary.flush()) {
                return {};
            }
        }
        return temporary.fileName();
    };
    auto setPages = [&](const QStringList &raw, const QString &method) {
        result.paged = true;
        result.method = method;
        result.pageCount = int(qMin<qsizetype>(raw.size(), kMaxPages));
        result.pages.reserve(result.pageCount);
        qsizetype characters = 0;
        for (int p = 0; p < result.pageCount; ++p) {
            QString page = normalizeText(raw.at(p));
            if (page.size() > kMaxPageChars) {
                page.truncate(kMaxPageChars);
            }
            characters += page.size();
            result.pages.append(page);
        }
        if (characters < 16) {
            result.pages.clear();
            result.status = StatusNoText;
        } else {
            result.status = StatusText;
        }
    };
    auto setText = [&](const QString &text, const QString &method) {
        result.method = method;
        result.pages = chunkText(text);
        result.pageCount = int(result.pages.size());
        qsizetype characters = 0;
        for (const QString &chunk : std::as_const(result.pages)) {
            characters += chunk.size();
        }
        result.status = characters >= 16 ? StatusText : StatusNoText;
        if (result.status == StatusNoText) {
            result.pages.clear();
        }
    };
    auto runExternal = [&](const QString &program, const QStringList &arguments, const QStringList &trailing,
                           const QString &method) -> bool {
        const QString path = filePath();
        if (path.isEmpty()) {
            result.error = QStringLiteral("cannot write a temporary file");
            return false;
        }
        QString error;
        const QByteArray output = runTool(program, arguments + QStringList{path} + trailing, cancel, 600000, &error);
        if (output.isNull()) {
            result.error = error;
            return false;
        }
        setPages(splitPages(output), method);
        return true;
    };

    const QString &format = book.format;
    if (format == QStringLiteral("pdf")) {
        const bool qtFirst = options.pdfExtractor != QStringLiteral("pdftotext") && DocumentFormats::hasPdfRenderer();
        if (qtFirst) {
            int pageCount = 0;
            bool ok = false;
            const QStringList pages = DocumentFormats::readPdfPageTexts(device, &pageCount, &ok, cancel);
            if (ok) {
                if (pages.isEmpty()) {
                    result.paged = true;
                    result.pageCount = pageCount;
                    result.method = QStringLiteral("qtpdf");
                    result.status = StatusNoText;
                } else {
                    setPages(pages, QStringLiteral("qtpdf"));
                    result.pageCount = qMax(result.pageCount, pageCount);
                }
                return result;
            }
        }
        if (options.pdfExtractor == QStringLiteral("qtpdf") && !qtFirst) {
            result.unsupported = true;
            return result;
        }
        if (pdftotextExecutable().isEmpty()) {
            result.unsupported = !qtFirst;
            if (qtFirst) {
                result.error = QStringLiteral("QtPdf cannot open the file");
            }
            return result;
        }
        runExternal(pdftotextExecutable(), {QStringLiteral("-q"), QStringLiteral("-enc"), QStringLiteral("UTF-8")},
                    {QStringLiteral("-")}, QStringLiteral("pdftotext"));
        return result;
    }
    if (format == QStringLiteral("djvu")) {
        bool ok = false;
        const QStringList pages = DocumentFormats::readDjvuPageTexts(device, &ok);
        if (ok) {
            setPages(pages, QStringLiteral("djvu"));
            return result;
        }
        if (djvutxtExecutable().isEmpty()) {
            result.unsupported = true;
            return result;
        }
        runExternal(djvutxtExecutable(), {}, {}, QStringLiteral("djvutxt"));
        return result;
    }
    if (format == QStringLiteral("fb2") || format == QStringLiteral("epub")) {
        if (bytes.isEmpty()) {
            if (file.size() > 512ll * 1024 * 1024) {
                result.error = QStringLiteral("file too large");
                return result;
            }
            bytes = file.readAll();
        }
        setText(format == QStringLiteral("fb2") ? fb2Text(bytes) : epubText(bytes), format);
        return result;
    }
    if (format == QStringLiteral("docx") || format == QStringLiteral("rtf") || format == QStringLiteral("mobi")
        || format == QStringLiteral("azw3")) {
        setText(DocumentFormats::readPlainText(format, device), format);
        return result;
    }
    result.unsupported = true;
    return result;
}

} // namespace

// ---------------------------------------------------------------------------------------------

FullTextIndex::FullTextIndex() = default;

FullTextIndex::~FullTextIndex()
{
    close();
}

QString FullTextIndex::indexPathFor(const QString &libraryDbPath)
{
    QString base = libraryDbPath;
    if (base.endsWith(QLatin1String(".sqlite"), Qt::CaseInsensitive)) {
        base.chop(7);
    }
    return base + QStringLiteral(".fulltext.sqlite");
}

bool FullTextIndex::isAvailable(QString *why)
{
    static const QString problem = [] {
        const QString connection = QStringLiteral("libkeeper-fts5-probe-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QString result;
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
            db.setDatabaseName(QStringLiteral(":memory:"));
            if (!db.open()) {
                result = db.lastError().text();
            } else {
                QSqlQuery query(db);
                if (!query.exec(QStringLiteral("CREATE VIRTUAL TABLE probe USING fts5(text, tokenize='unicode61 remove_diacritics 2')"))) {
                    result = QStringLiteral("SQLite has no FTS5: ") + sqlError(query);
                }
            }
            db.close();
        }
        QSqlDatabase::removeDatabase(connection);
        return result;
    }();
    setError(why, problem);
    return problem.isEmpty();
}

QStringList FullTextIndex::defaultFormats()
{
    return {QStringLiteral("pdf"), QStringLiteral("djvu")};
}

QStringList FullTextIndex::supportedFormats()
{
    return {QStringLiteral("pdf"), QStringLiteral("djvu"), QStringLiteral("fb2"), QStringLiteral("epub"),
            QStringLiteral("docx"), QStringLiteral("rtf"), QStringLiteral("mobi"), QStringLiteral("azw3")};
}

QString FullTextIndex::ftsQuery(const QString &userQuery)
{
    // Tokens: "phrase", -word, -"phrase", OR, word.
    struct Term {
        QString text;
        bool phrase = false;
        bool negative = false;
        bool orOperator = false;
    };
    QList<Term> terms;
    const QString query = userQuery;
    qsizetype i = 0;
    const qsizetype n = query.size();
    while (i < n) {
        while (i < n && query.at(i).isSpace()) {
            ++i;
        }
        if (i >= n) {
            break;
        }
        Term term;
        if (query.at(i) == u'-' && i + 1 < n && !query.at(i + 1).isSpace()) {
            term.negative = true;
            ++i;
        }
        if (query.at(i) == u'"' || query.at(i) == QChar(0x00AB) || query.at(i) == QChar(0x201C) || query.at(i) == QChar(0x201E)) {
            ++i;
            const qsizetype start = i;
            while (i < n && query.at(i) != u'"' && query.at(i) != QChar(0x00BB) && query.at(i) != QChar(0x201D)
                   && query.at(i) != QChar(0x201C)) {
                ++i;
            }
            term.text = query.mid(start, i - start);
            term.phrase = true;
            ++i;
        } else {
            const qsizetype start = i;
            while (i < n && !query.at(i).isSpace()) {
                ++i;
            }
            term.text = query.mid(start, i - start);
            if (term.text == QStringLiteral("OR") && !term.negative) {
                term.orOperator = true;
            }
        }
        // Something the tokenizer keeps must remain (letters / digits).
        bool searchable = term.orOperator;
        for (const QChar c : std::as_const(term.text)) {
            if (c.isLetterOrNumber()) {
                searchable = true;
                break;
            }
        }
        if (searchable) {
            terms.append(term);
        }
    }
    auto quoted = [](const Term &term) {
        QString text = normalizeText(term.text);
        text.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        QString result = QLatin1Char('"') + text + QLatin1Char('"');
        // Prefix match for words; not for phrases or single letters (too many expansions).
        int letters = 0;
        for (const QChar c : std::as_const(text)) {
            letters += c.isLetterOrNumber() ? 1 : 0;
        }
        if (!term.phrase && letters >= 2) {
            result += QLatin1Char('*');
        }
        return result;
    };
    QStringList positive;
    QStringList negative;
    for (qsizetype t = 0; t < terms.size(); ++t) {
        const Term &term = terms.at(t);
        if (term.orOperator) {
            // Only between two positive terms.
            if (!positive.isEmpty() && t + 1 < terms.size() && !terms.at(t + 1).negative && !terms.at(t + 1).orOperator
                && positive.last() != QStringLiteral("OR")) {
                positive.append(QStringLiteral("OR"));
            }
            continue;
        }
        (term.negative ? negative : positive).append(quoted(term));
    }
    if (positive.isEmpty()) {
        return {};
    }
    QString result = positive.join(QLatin1Char(' '));
    if (!negative.isEmpty()) {
        result = QLatin1Char('(') + result + QLatin1Char(')');
        for (const QString &term : std::as_const(negative)) {
            result += QStringLiteral(" NOT ") + term;
        }
    }
    return result;
}

QString FullTextIndex::snippetToHtml(const QString &snippet)
{
    QString html = snippet.toHtmlEscaped();
    html.replace(kMatchStart, QStringLiteral("<b>"));
    html.replace(kMatchEnd, QStringLiteral("</b>"));
    return html;
}

bool FullTextIndex::open(const QString &libraryDbPath, QString *errorMessage)
{
    close();
    if (!isAvailable(errorMessage)) {
        return false;
    }
    m_libraryDbPath = QFileInfo(libraryDbPath).absoluteFilePath();
    m_indexPath = indexPathFor(m_libraryDbPath);
    m_connectionName = QStringLiteral("libkeeper-fulltext-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);
    m_db.setDatabaseName(m_indexPath);
    m_db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_URI;QSQLITE_BUSY_TIMEOUT=10000"));
    if (!m_db.open()) {
        setError(errorMessage, m_db.lastError().text());
        close();
        return false;
    }
    if (!ensureSchema(errorMessage)) {
        close();
        return false;
    }
    return true;
}

void FullTextIndex::close()
{
    if (m_connectionName.isEmpty()) {
        return;
    }
    if (m_db.isOpen()) {
        m_db.close();
    }
    m_db = QSqlDatabase();
    QSqlDatabase::removeDatabase(m_connectionName);
    m_connectionName.clear();
}

bool FullTextIndex::isOpen() const
{
    return m_db.isValid() && m_db.isOpen();
}

bool FullTextIndex::ensureSchema(QString *errorMessage)
{
    QSqlQuery query(m_db);
    const QStringList statements{
        QStringLiteral("PRAGMA journal_mode=WAL"),
        QStringLiteral("PRAGMA synchronous=NORMAL"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS meta (key TEXT PRIMARY KEY, value TEXT)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS docs ("
                       "id INTEGER PRIMARY KEY, "
                       "book_key TEXT NOT NULL UNIQUE, "   // books.book_key of the library DB
                       "format TEXT, archive_path TEXT, entry_path TEXT, title TEXT, "
                       "file_size INTEGER, file_mtime INTEGER, entry_size INTEGER, "  // change detection
                       "status INTEGER NOT NULL, "          // 0 text, 1 no text layer, 2 failed
                       "paged INTEGER NOT NULL DEFAULT 0, " // 1 = pages rows are real pages
                       "page_count INTEGER, text_pages INTEGER, chars INTEGER, "
                       "method TEXT, indexed_at TEXT, error TEXT)"),
        QStringLiteral("CREATE VIRTUAL TABLE IF NOT EXISTS pages USING fts5(text, "
                       "tokenize='unicode61 remove_diacritics 2')"),
    };
    for (const QString &sql : statements) {
        if (!query.exec(sql)) {
            setError(errorMessage, QStringLiteral("%1: %2").arg(m_indexPath, sqlError(query)));
            return false;
        }
    }
    query.prepare(QStringLiteral("INSERT OR IGNORE INTO meta (key, value) VALUES ('schemaVersion', ?)"));
    query.addBindValue(QString::number(kSchemaVersion));
    if (!query.exec()) {
        setError(errorMessage, sqlError(query));
        return false;
    }
    return true;
}

bool FullTextIndex::attachLibrary(QString *errorMessage) const
{
    if (!QFileInfo::exists(m_libraryDbPath)) {
        setError(errorMessage, QStringLiteral("library database not found: %1").arg(m_libraryDbPath));
        return false;
    }
    QSqlQuery query(m_db);
    query.exec(QStringLiteral("DETACH DATABASE lib"));
    query.prepare(QStringLiteral("ATTACH DATABASE ? AS lib"));
    query.addBindValue(QUrl::fromLocalFile(m_libraryDbPath).toString(QUrl::FullyEncoded) + QStringLiteral("?mode=ro"));
    if (!query.exec()) {
        setError(errorMessage, QStringLiteral("cannot attach %1: %2").arg(m_libraryDbPath, sqlError(query)));
        return false;
    }
    return true;
}

void FullTextIndex::detachLibrary() const
{
    QSqlQuery query(m_db);
    query.exec(QStringLiteral("DETACH DATABASE lib"));
}

FullTextStats FullTextIndex::indexBooks(const Options &options, const Progress &progress, const std::atomic_bool *cancel)
{
    FullTextStats stats;
    QElapsedTimer elapsed;
    elapsed.start();
    if (!isOpen()) {
        stats.error = QStringLiteral("full-text index is not open");
        return stats;
    }
    QStringList formats;
    for (const QString &format : options.formats) {
        const QString f = format.trimmed().toLower();
        if (supportedFormats().contains(f) && !formats.contains(f)) {
            formats.append(f);
        }
    }

    // 1. Books of the library DB (one short read-only query).
    QList<Candidate> candidates;
    {
        const QString connection = QStringLiteral("libkeeper-fulltext-lib-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        {
            QSqlDatabase lib = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
            lib.setDatabaseName(m_libraryDbPath);
            lib.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=10000"));
            if (!QFileInfo::exists(m_libraryDbPath) || !lib.open()) {
                stats.error = QStringLiteral("cannot open the library database %1").arg(m_libraryDbPath);
            } else {
                QSqlQuery query(lib);
                QString root;
                if (query.exec(QStringLiteral("SELECT value FROM settings WHERE key = 'absoluteLibraryPath'")) && query.next()) {
                    root = QDir::cleanPath(query.value(0).toString());
                }
                if (!formats.isEmpty()) {
                    QStringList placeholders;
                    for (qsizetype k = 0; k < formats.size(); ++k) {
                        placeholders << QStringLiteral("?");
                    }
                    query.prepare(QStringLiteral("SELECT id, book_key, archive_path, COALESCE(entry_path, ''), format, title, "
                                                 "COALESCE(book_size, 0) FROM books WHERE format IN (%1) ORDER BY archive_path, id")
                                      .arg(placeholders.join(QLatin1Char(','))));
                    for (const QString &format : std::as_const(formats)) {
                        query.addBindValue(format);
                    }
                    if (!query.exec()) {
                        stats.error = sqlError(query);
                    }
                    while (query.next()) {
                        Candidate c;
                        c.id = query.value(0).toInt();
                        c.bookKey = query.value(1).toString();
                        c.storedPath = query.value(2).toString();
                        c.entryPath = query.value(3).toString();
                        c.format = query.value(4).toString();
                        c.title = query.value(5).toString();
                        c.bookSize = query.value(6).toLongLong();
                        c.absolutePath = (!root.isEmpty() && QDir::isRelativePath(c.storedPath))
                            ? QDir::cleanPath(root + QLatin1Char('/') + c.storedPath)
                            : c.storedPath;
                        if (!c.bookKey.isEmpty()) {
                            candidates.append(c);
                        }
                    }
                }
            }
            lib.close();
        }
        QSqlDatabase::removeDatabase(connection);
    }
    if (!stats.error.isEmpty()) {
        stats.elapsedMs = elapsed.elapsed();
        return stats;
    }
    stats.candidates = int(candidates.size());

    // 2. What the index already has.
    struct Known {
        qint64 id = 0;
        qint64 fileSize = -1, mtime = -1, entrySize = -1;
        int status = 0;
    };
    QHash<QString, Known> known;
    {
        QSqlQuery query(m_db);
        query.setForwardOnly(true);
        if (!query.exec(QStringLiteral("SELECT book_key, id, file_size, file_mtime, entry_size, status FROM docs"))) {
            stats.error = sqlError(query);
            return stats;
        }
        while (query.next()) {
            known.insert(query.value(0).toString(), Known{query.value(1).toLongLong(), query.value(2).toLongLong(),
                                                          query.value(3).toLongLong(), query.value(4).toLongLong(),
                                                          query.value(5).toInt()});
        }
    }

    // 3. Change detection (one stat per archive / file).
    QHash<QString, QPair<qint64, qint64>> stamps;
    QList<Candidate> todo;
    int done = 0;
    for (Candidate &c : candidates) {
        auto stamp = stamps.constFind(c.absolutePath);
        if (stamp == stamps.cend()) {
            const QFileInfo info(c.absolutePath);
            stamp = stamps.insert(c.absolutePath, info.exists() ? qMakePair(info.size(), info.lastModified().toSecsSinceEpoch())
                                                                : qMakePair(qint64(-1), qint64(-1)));
        }
        c.fileSize = stamp->first;
        c.mtime = stamp->second;
        if (c.fileSize < 0) {
            ++stats.missing;
            ++done;
            continue;
        }
        const auto k = known.constFind(c.bookKey);
        const qint64 entrySize = c.entryPath.isEmpty() ? -1 : c.bookSize;
        if (k != known.cend() && k->fileSize == c.fileSize && k->mtime == c.mtime && k->entrySize == entrySize
            && !(options.retryFailed && k->status == StatusFailed)) {
            ++stats.unchanged;
            ++done;
            continue;
        }
        todo.append(c);
    }
    if (progress) {
        progress(done, stats.candidates, QString());
    }

    // 4. Extraction workers → this thread writes.
    const int threadCount = qBound(1, options.threads > 0 ? options.threads : QThread::idealThreadCount(), 16);
    const int workers = int(qMin<qsizetype>(threadCount, todo.size()));
    std::mutex mutex;
    std::condition_variable resultReady;
    std::condition_variable spaceFree;
    std::deque<Extracted> results;
    std::atomic_int next{0};
    std::atomic_bool stop{false};
    int running = workers;
    const qsizetype maxQueued = qMax(2, 2 * workers);
    const ExtractOptions extractOptions{options.pdfExtractor};
    std::atomic_bool combinedCancel{false};
    std::vector<std::thread> threads;
    threads.reserve(workers);
    for (int w = 0; w < workers; ++w) {
        threads.emplace_back([&] {
            while (true) {
                {
                    std::unique_lock lock(mutex);
                    spaceFree.wait(lock, [&] { return stop.load() || qsizetype(results.size()) < maxQueued; });
                }
                const int index = next.fetch_add(1);
                if (stop.load() || index >= todo.size()) {
                    break;
                }
                Extracted extracted = extractBook(todo.at(index), extractOptions, &combinedCancel);
                extracted.index = index;
                {
                    std::lock_guard lock(mutex);
                    results.push_back(std::move(extracted));
                }
                resultReady.notify_one();
            }
            {
                std::lock_guard lock(mutex);
                --running;
            }
            resultReady.notify_one();
        });
    }

    QSqlQuery insertDoc(m_db);
    insertDoc.prepare(QStringLiteral("INSERT INTO docs (book_key, status) VALUES (?, 0)"));
    QSqlQuery updateDoc(m_db);
    updateDoc.prepare(QStringLiteral("UPDATE docs SET format = ?, archive_path = ?, entry_path = ?, title = ?, file_size = ?, "
                                     "file_mtime = ?, entry_size = ?, status = ?, paged = ?, page_count = ?, text_pages = ?, "
                                     "chars = ?, method = ?, indexed_at = ?, error = ? WHERE id = ?"));
    QSqlQuery deletePages(m_db);
    deletePages.prepare(QStringLiteral("DELETE FROM pages WHERE rowid BETWEEN ? AND ?"));
    QSqlQuery insertPage(m_db);
    insertPage.prepare(QStringLiteral("INSERT INTO pages (rowid, text) VALUES (?, ?)"));

    bool inTransaction = false;
    QElapsedTimer sinceCommit;
    sinceCommit.start();
    qint64 uncommittedChars = 0;
    auto commit = [&]() {
        if (inTransaction) {
            if (!m_db.commit()) {
                stats.error = m_db.lastError().text();
            }
            inTransaction = false;
        }
        sinceCommit.restart();
        uncommittedChars = 0;
    };
    auto write = [&](const Extracted &e) -> bool {
        const Candidate &c = todo.at(e.index);
        if (!inTransaction) {
            if (!m_db.transaction()) {
                stats.error = m_db.lastError().text();
                return false;
            }
            inTransaction = true;
        }
        qint64 docId = known.value(c.bookKey).id;
        if (docId > 0) {
            deletePages.addBindValue(docId << kPageBits);
            deletePages.addBindValue((docId << kPageBits) | kMaxPages);
            if (!deletePages.exec()) {
                stats.error = sqlError(deletePages);
                return false;
            }
        } else {
            insertDoc.addBindValue(c.bookKey);
            if (!insertDoc.exec()) {
                stats.error = sqlError(insertDoc);
                return false;
            }
            docId = insertDoc.lastInsertId().toLongLong();
            known.insert(c.bookKey, Known{docId, -1, -1, -1, 0});
        }
        int textPages = 0;
        qint64 characters = 0;
        for (qsizetype p = 0; p < e.pages.size(); ++p) {
            const QString &text = e.pages.at(p);
            if (text.isEmpty()) {
                continue;
            }
            insertPage.addBindValue((docId << kPageBits) | p);
            insertPage.addBindValue(text);
            if (!insertPage.exec()) {
                stats.error = sqlError(insertPage);
                return false;
            }
            ++textPages;
            characters += text.size();
        }
        updateDoc.addBindValue(c.format);
        updateDoc.addBindValue(c.storedPath);
        updateDoc.addBindValue(c.entryPath);
        updateDoc.addBindValue(c.title);
        updateDoc.addBindValue(c.fileSize);
        updateDoc.addBindValue(c.mtime);
        updateDoc.addBindValue(c.entryPath.isEmpty() ? qint64(-1) : c.bookSize);
        updateDoc.addBindValue(e.status);
        updateDoc.addBindValue(e.paged ? 1 : 0);
        updateDoc.addBindValue(e.pageCount);
        updateDoc.addBindValue(textPages);
        updateDoc.addBindValue(characters);
        updateDoc.addBindValue(e.method);
        updateDoc.addBindValue(QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
        updateDoc.addBindValue(e.error.isEmpty() ? QVariant() : QVariant(e.error));
        updateDoc.addBindValue(docId);
        if (!updateDoc.exec()) {
            stats.error = sqlError(updateDoc);
            return false;
        }
        stats.pages += textPages;
        stats.characters += characters;
        uncommittedChars += characters;
        if (sinceCommit.hasExpired(options.commitIntervalMs) || uncommittedChars > 64ll * 1024 * 1024) {
            commit();
        }
        return stats.error.isEmpty();
    };

    while (true) {
        Extracted extracted;
        {
            std::unique_lock lock(mutex);
            resultReady.wait_for(lock, std::chrono::milliseconds(200), [&] { return !results.empty() || running == 0; });
            if ((cancel && cancel->load()) && !stop.load()) {
                stop = true;
                combinedCancel = true;
                spaceFree.notify_all();
            }
            if (results.empty()) {
                if (running == 0) {
                    break;
                }
                continue;
            }
            extracted = std::move(results.front());
            results.pop_front();
        }
        spaceFree.notify_one();
        if (stop.load()) {
            continue;  // canceled: drain without writing (partially extracted results)
        }
        const Candidate &c = todo.at(extracted.index);
        if (extracted.unsupported) {
            ++stats.unsupported;
        } else {
            if (extracted.status == StatusText) {
                ++stats.indexed;
            } else if (extracted.status == StatusNoText) {
                ++stats.noText;
            } else {
                ++stats.failed;
            }
            if (!write(extracted)) {
                stop = true;
                combinedCancel = true;
                spaceFree.notify_all();
                continue;
            }
        }
        ++done;
        if (progress) {
            progress(done, stats.candidates, c.title);
        }
    }
    for (std::thread &thread : threads) {
        thread.join();
    }
    if (!stats.error.isEmpty()) {
        if (inTransaction) {
            m_db.rollback();
        }
    } else {
        commit();
    }
    stats.canceled = cancel && cancel->load();

    if (stats.error.isEmpty() && !stats.canceled && options.removeMissing) {
        QString error;
        const int removed = removeMissing(&error);
        if (removed < 0) {
            stats.error = error;
        } else {
            stats.removed = removed;
        }
    }
    stats.elapsedMs = elapsed.elapsed();
    return stats;
}

int FullTextIndex::removeMissing(QString *errorMessage)
{
    if (!isOpen() || !attachLibrary(errorMessage)) {
        return -1;
    }
    QList<qint64> ids;
    {
        QSqlQuery query(m_db);
        // Refuse to wipe the index against an empty / foreign library DB.
        if (!query.exec(QStringLiteral("SELECT EXISTS (SELECT 1 FROM lib.books)")) || !query.next() || !query.value(0).toBool()) {
            detachLibrary();
            setError(errorMessage, QStringLiteral("the library database has no books; nothing removed"));
            return query.lastError().isValid() ? -1 : 0;
        }
        query.setForwardOnly(true);
        if (!query.exec(QStringLiteral("SELECT id FROM docs WHERE NOT EXISTS (SELECT 1 FROM lib.books b WHERE b.book_key = docs.book_key)"))) {
            setError(errorMessage, sqlError(query));
            detachLibrary();
            return -1;
        }
        while (query.next()) {
            ids.append(query.value(0).toLongLong());
        }
    }
    detachLibrary();
    if (ids.isEmpty()) {
        return 0;
    }
    if (!m_db.transaction()) {
        setError(errorMessage, m_db.lastError().text());
        return -1;
    }
    QSqlQuery deletePages(m_db);
    deletePages.prepare(QStringLiteral("DELETE FROM pages WHERE rowid BETWEEN ? AND ?"));
    QSqlQuery deleteDoc(m_db);
    deleteDoc.prepare(QStringLiteral("DELETE FROM docs WHERE id = ?"));
    for (qint64 id : std::as_const(ids)) {
        deletePages.addBindValue(id << kPageBits);
        deletePages.addBindValue((id << kPageBits) | kMaxPages);
        deleteDoc.addBindValue(id);
        if (!deletePages.exec() || !deleteDoc.exec()) {
            setError(errorMessage, deletePages.lastError().isValid() ? sqlError(deletePages) : sqlError(deleteDoc));
            m_db.rollback();
            return -1;
        }
    }
    if (!m_db.commit()) {
        setError(errorMessage, m_db.lastError().text());
        return -1;
    }
    return int(ids.size());
}

bool FullTextIndex::clear(QString *errorMessage)
{
    if (!isOpen()) {
        setError(errorMessage, QStringLiteral("full-text index is not open"));
        return false;
    }
    QSqlQuery query(m_db);
    for (const char *sql : {"DELETE FROM pages", "DELETE FROM docs", "VACUUM"}) {
        if (!query.exec(QString::fromLatin1(sql))) {
            setError(errorMessage, sqlError(query));
            return false;
        }
    }
    return true;
}

FullTextCounts FullTextIndex::counts() const
{
    FullTextCounts counts;
    if (!isOpen()) {
        return counts;
    }
    QSqlQuery query(m_db);
    if (query.exec(QStringLiteral("SELECT status, COUNT(*), COALESCE(SUM(text_pages), 0) FROM docs GROUP BY status"))) {
        while (query.next()) {
            const int count = query.value(1).toInt();
            counts.documents += count;
            counts.pages += query.value(2).toLongLong();
            switch (query.value(0).toInt()) {
            case StatusText: counts.withText += count; break;
            case StatusNoText: counts.noText += count; break;
            default: counts.failed += count; break;
            }
        }
    }
    counts.fileSize = QFileInfo(m_indexPath).size() + QFileInfo(m_indexPath + QStringLiteral("-wal")).size();
    return counts;
}

QList<FullTextHit> FullTextIndex::runSearch(const QString &sql, const QVariantList &binds, int limit, int maxHitsPerBook,
                                            const QString &match, int snippetTokens, QString *errorMessage) const
{
    QList<FullTextHit> hits;
    struct Row {
        qint64 rowid;
        double rank;
    };
    QList<Row> rows;
    {
        QSqlQuery query(m_db);
        query.setForwardOnly(true);
        query.prepare(sql);
        for (const QVariant &value : binds) {
            query.addBindValue(value);
        }
        if (!query.exec()) {
            setError(errorMessage, sqlError(query));
            return hits;
        }
        QHash<qint64, int> perDoc;
        while (query.next() && rows.size() < limit) {
            const qint64 rowid = query.value(0).toLongLong();
            int &count = perDoc[rowid >> kPageBits];
            if (maxHitsPerBook > 0 && count >= maxHitsPerBook) {
                continue;
            }
            ++count;
            rows.append(Row{rowid, query.value(1).toDouble()});
        }
    }
    if (rows.isEmpty()) {
        return hits;
    }
    const bool attached = attachLibrary(nullptr);
    QSqlQuery snippet(m_db);
    snippet.prepare(QStringLiteral("SELECT snippet(pages, 0, ?, ?, ?, ?) FROM pages WHERE pages MATCH ? AND rowid = ?"));
    QSqlQuery doc(m_db);
    doc.prepare(QStringLiteral("SELECT book_key, format, title, paged FROM docs WHERE id = ?"));
    QSqlQuery book(m_db);
    if (attached) {
        book.prepare(QStringLiteral("SELECT id, COALESCE(format_of, id) FROM lib.books WHERE book_key = ? ORDER BY id LIMIT 1"));
    }
    QHash<qint64, FullTextHit> docCache;
    for (const Row &row : std::as_const(rows)) {
        const qint64 docId = row.rowid >> kPageBits;
        auto cached = docCache.find(docId);
        if (cached == docCache.end()) {
            FullTextHit base;
            doc.addBindValue(docId);
            bool paged = false;
            if (doc.exec() && doc.next()) {
                base.bookKey = doc.value(0).toString();
                base.format = doc.value(1).toString();
                base.title = doc.value(2).toString();
                paged = doc.value(3).toBool();
            }
            doc.finish();
            if (attached && !base.bookKey.isEmpty()) {
                book.addBindValue(base.bookKey);
                if (book.exec() && book.next()) {
                    base.fileBookId = book.value(0).toInt();
                    base.bookId = book.value(1).toInt();
                }
                book.finish();
            }
            base.page = paged ? 1 : 0;  // marker: real pages
            cached = docCache.insert(docId, base);
        }
        FullTextHit hit = *cached;
        hit.page = hit.page ? int(row.rowid & kMaxPages) + 1 : 0;
        hit.rank = row.rank;
        snippet.addBindValue(QString(kMatchStart));
        snippet.addBindValue(QString(kMatchEnd));
        snippet.addBindValue(QStringLiteral("…"));
        snippet.addBindValue(qBound(1, snippetTokens, 64));
        snippet.addBindValue(match);
        snippet.addBindValue(row.rowid);
        if (snippet.exec() && snippet.next()) {
            hit.snippet = snippet.value(0).toString();
        }
        snippet.finish();
        hits.append(hit);
    }
    book.finish();
    book = QSqlQuery();
    if (attached) {
        detachLibrary();
    }
    return hits;
}

QList<FullTextHit> FullTextIndex::search(const QString &query, int limit, int maxHitsPerBook, int snippetTokens,
                                         QString *errorMessage) const
{
    const QString match = ftsQuery(query);
    if (!isOpen() || match.isEmpty() || limit <= 0) {
        return {};
    }
    return runSearch(QStringLiteral("SELECT rowid, rank FROM pages WHERE pages MATCH ? ORDER BY rank"), {match}, limit,
                     maxHitsPerBook, match, snippetTokens, errorMessage);
}

QList<FullTextHit> FullTextIndex::searchInBook(const QString &bookKey, const QString &query, int limit, int snippetTokens,
                                               QString *errorMessage) const
{
    const QString match = ftsQuery(query);
    if (!isOpen() || match.isEmpty() || limit <= 0) {
        return {};
    }
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT id FROM docs WHERE book_key = ?"));
    q.addBindValue(bookKey);
    if (!q.exec() || !q.next()) {
        return {};
    }
    const qint64 docId = q.value(0).toLongLong();
    return runSearch(QStringLiteral("SELECT rowid, rank FROM pages WHERE pages MATCH ? AND rowid BETWEEN ? AND ? ORDER BY rowid"),
                     {match, docId << kPageBits, (docId << kPageBits) | kMaxPages}, limit, 0, match, snippetTokens,
                     errorMessage);
}

QSet<int> FullTextIndex::matchingBookIds(const QString &query, QString *errorMessage) const
{
    QSet<int> ids;
    const QString match = ftsQuery(query);
    if (!isOpen() || match.isEmpty() || !attachLibrary(errorMessage)) {
        return ids;
    }
    {
        QSqlQuery q(m_db);
        q.setForwardOnly(true);
        q.prepare(QStringLiteral("SELECT DISTINCT COALESCE(b.format_of, b.id) FROM docs d JOIN lib.books b ON b.book_key = d.book_key "
                                 "WHERE d.id IN (SELECT DISTINCT rowid >> %1 FROM pages WHERE pages MATCH ?)")
                      .arg(kPageBits));
        q.addBindValue(match);
        if (!q.exec()) {
            setError(errorMessage, sqlError(q));
        }
        while (q.next()) {
            ids.insert(q.value(0).toInt());
        }
    }
    detachLibrary();
    return ids;
}
