#include "cli.h"

#include "book_files.h"

#include "library_catalog.h"

#include "archive_scanner.h"
#include "genre_catalog.h"
#include "book_database.h"
#include "apnx.h"
#include "ebook_converter.h"
#include "fulltext_index.h"
#include "inpx_catalog.h"
#include "library_updater.h"
#include "smtp_mailer.h"
#include "zip_reader.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QThread>
#include <algorithm>
#include <cstdio>
#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#endif

namespace {

const QStringList kCommands{QStringLiteral("--update"), QStringLiteral("--rebuild"), QStringLiteral("--import-inpx"),
                            QStringLiteral("--verify-inpx"), QStringLiteral("--vacuum"), QStringLiteral("--sync-inpx"), QStringLiteral("--genres-json"),
                            QStringLiteral("--send-mail"), QStringLiteral("--convert"), QStringLiteral("--fulltext-index"),
                            QStringLiteral("--fulltext-search"), QStringLiteral("--catalog"), QStringLiteral("--licenses"),
                            QStringLiteral("--apnx"), QStringLiteral("--help")};

QTextStream &out()
{
    static QTextStream stream(stdout);
    return stream;
}

QTextStream &err()
{
    static QTextStream stream(stderr);
    return stream;
}

int usage()
{
    err() << "Usage:\n"
             "  libkeeper --update <db.sqlite> [--threads N] [--retry-failed] [--remove-missing]\n"
             "  libkeeper --rebuild <db.sqlite> <library-folder> [--threads N]\n"
             "  libkeeper --import-inpx <db.sqlite> <file.inpx> <library-folder>\n"
             "  libkeeper --verify-inpx <db.sqlite> <file.inpx> [--mark-rescan]\n"
             "  libkeeper --vacuum <db.sqlite>\n"
             "  libkeeper --sync-inpx <db.sqlite> [--force]  (enrich from the newest .inpx next to the library)\n"
             "  libkeeper --genres-json            (genre names en/ru/be as JSON, for the web UI)\n"
             "  libkeeper --send-mail --host <smtp> [--port N] [--security starttls|ssl|none] [--user U]\n"
             "         --from <addr> --to <addr> [--subject S] [--convert] [--timeout SEC] <file>...\n"
             "         (password from env LIBKEEPER_SMTP_PASSWORD; --convert = subject \"convert\" for PDF)\n"
             "  libkeeper --convert <in.fb2|.fb2.zip|.epub|-> <out.epub|.kepub.epub|.azw3|.mobi|-> [--from fb2|epub]\n"
             "         [--to epub|kepub|azw3|mobi] [--title T] [--author A]... [--series S] [--series-number N]\n"
             "         [--language L] [--year Y] [--genre G]... [--annotation A]   (- = stdin / stdout)\n"
             "         [--hyphenate auto|yes|no]   soft hyphens for ru/be/uk/pl (auto: AZW3, --for-kindle)\n"
             "         [--for-kindle]   EPUB for Send to Kindle: soft hyphens, page list, \"Contents\" page\n"
             "  libkeeper --apnx <book.azw3|.mobi> <out.apnx>   (approximate page numbers for a USB Kindle)\n"
             "  libkeeper --fulltext-index <db.sqlite> [--formats pdf,djvu,...] [--threads N] [--retry-failed]\n"
             "         [--pdf auto|qtpdf|pdftotext]   (index file: <db>.fulltext.sqlite)\n"
             "  libkeeper --fulltext-search <db.sqlite> <query...> [--limit N] [--per-book N] [--ids]\n"
             "  libkeeper --catalog <db.sqlite> <out.epub|.kepub.epub|.azw3|.mobi|.fb2> [--group author|series|genre]\n"
             "         [--author A] [--genre G] [--title T] [--lang en|ru|be] [--limit N] [--covers] [--no-annotations]\n"
             "  libkeeper --licenses               (licenses of the built-in hyphenation patterns)\n"
             "Output: PROGRESS <done> <total>, STAGE <name> <done> <total>, WARNING <text>,\n"
             "        DONE books=<n> files=<n> removed=<n> warnings=<n>\n";
    err().flush();
    return 2;
}

int fail(const QString &message)
{
    err() << "ERROR " << message << "\n";
    err().flush();
    return 1;
}

int optionValue(const QStringList &args, const QString &name, int defaultValue)
{
    const qsizetype index = args.indexOf(name);
    if (index >= 0 && index + 1 < args.size()) {
        bool ok = false;
        const int value = args.at(index + 1).toInt(&ok);
        if (ok && value > 0) {
            return value;
        }
    }
    return defaultValue;
}

// Positional arguments after the command (options and their values removed).
QStringList positional(const QStringList &args)
{
    QStringList result;
    for (qsizetype i = 2; i < args.size(); ++i) {
        const QString &arg = args.at(i);
        if (arg == QStringLiteral("--threads")) {
            ++i;
            continue;
        }
        if (arg.startsWith(QStringLiteral("--"))) {
            continue;
        }
        result << arg;
    }
    return result;
}

QString stringOption(const QStringList &args, const QString &name)
{
    const qsizetype index = args.indexOf(name);
    return index >= 0 && index + 1 < args.size() ? args.at(index + 1) : QString();
}

// libkeeper --send-mail ... <file>...: e-mails files (e.g. to a Kindle address) via SmtpMailer.
int sendMail(const QStringList &args)
{
    static const QStringList valued{QStringLiteral("--host"),    QStringLiteral("--port"),    QStringLiteral("--security"),
                                    QStringLiteral("--user"),    QStringLiteral("--from"),    QStringLiteral("--to"),
                                    QStringLiteral("--subject"), QStringLiteral("--timeout")};
    QStringList files;
    for (qsizetype i = 2; i < args.size(); ++i) {
        if (valued.contains(args.at(i))) {
            ++i;
        } else if (!args.at(i).startsWith(QStringLiteral("--"))) {
            files << args.at(i);
        }
    }
    SmtpSettings settings;
    settings.host = stringOption(args, QStringLiteral("--host"));
    settings.port = optionValue(args, QStringLiteral("--port"), 587);
    const QString security = stringOption(args, QStringLiteral("--security")).toLower();
    if (security == QStringLiteral("ssl") || security == QStringLiteral("tls")) {
        settings.security = SmtpSettings::SslTls;
    } else if (security == QStringLiteral("none")) {
        settings.security = SmtpSettings::None;
    } else if (!security.isEmpty() && security != QStringLiteral("starttls")) {
        return usage();
    }
    settings.user = stringOption(args, QStringLiteral("--user"));
    settings.password = qEnvironmentVariable("LIBKEEPER_SMTP_PASSWORD", qEnvironmentVariable("FB2LIB_SMTP_PASSWORD"));
    settings.from = stringOption(args, QStringLiteral("--from"));
    settings.timeoutMs = optionValue(args, QStringLiteral("--timeout"), 60) * 1000;
    const QString to = stringOption(args, QStringLiteral("--to"));
    if (settings.host.isEmpty() || settings.from.isEmpty() || to.isEmpty() || files.isEmpty()) {
        return usage();
    }
    if (!settings.user.isEmpty() && settings.password.isEmpty()) {
        err() << "WARNING LIBKEEPER_SMTP_PASSWORD is not set\n";
    }

    Mail mail;
    mail.to = to;
    qint64 bytes = 0;
    for (const QString &file : std::as_const(files)) {
        const QFileInfo info(file);
        if (!info.isFile()) {
            return fail(QStringLiteral("file not found: %1").arg(file));
        }
        bytes += info.size();
        if (isKindleAddress(to) && !Kindle::isAcceptedFile(file)) {
            err() << "WARNING Send to Kindle does not accept ." << info.suffix() << " (accepted: "
                  << Kindle::acceptedFormats().join(QLatin1Char(' ')) << ")\n";
        }
        mail.attachments << Kindle::makeMail(to, file).attachments;
    }
    const bool convert = args.contains(QStringLiteral("--convert"));
    mail.subject = args.contains(QStringLiteral("--subject")) ? stringOption(args, QStringLiteral("--subject"))
                   : convert ? QStringLiteral("convert")
                             : QFileInfo(files.first()).completeBaseName();
    mail.body = QStringLiteral("Sent by libkeeper.");
    if (isKindleAddress(to) && (bytes > Kindle::kMaxMailBytes || files.size() > Kindle::kMaxAttachments)) {
        err() << "WARNING Send to Kindle accepts at most " << Kindle::kMaxAttachments << " files and 50 MB per e-mail\n";
    }
    err().flush();

    out() << "TLS " << SmtpMailer::tlsBackendDescription() << '\n';
    out().flush();
    QElapsedTimer throttle;
    throttle.start();
    QString errorMessage;
    const bool ok = SmtpMailer::send(settings, mail, &errorMessage, [&](qint64 sent, qint64 total) {
        if (throttle.hasExpired(1000) || sent >= total) {
            out() << "PROGRESS " << sent << ' ' << total << '\n';
            out().flush();
            throttle.restart();
        }
    });
    if (!ok) {
        return fail(errorMessage);
    }
    out() << "DONE sent=" << files.size() << " to=" << to << '\n';
    out().flush();
    return 0;
}

// Format of a book file name for --convert: "fb2", "epub", "kepub", "azw3", "mobi" or "fb2.zip".
QString formatOfName(const QString &name)
{
    const QString lower = name.toLower();
    for (const char *suffix : {".kepub.epub", ".fb2.zip", ".fb2", ".epub", ".azw3", ".mobi"}) {
        if (lower.endsWith(QLatin1String(suffix))) {
            const QString format = QString::fromLatin1(suffix + 1);
            return format == QStringLiteral("kepub.epub") ? QStringLiteral("kepub") : format;
        }
    }
    return {};
}

// libkeeper --convert <in> <out> [...]: one book with the built-in converter (no database).
// The metadata options override what the file says, like the library record does in the app.
int convertBook(const QStringList &args)
{
    static const QStringList valued{QStringLiteral("--from"),     QStringLiteral("--to"),
                                    QStringLiteral("--title"),    QStringLiteral("--author"),
                                    QStringLiteral("--series"),   QStringLiteral("--series-number"),
                                    QStringLiteral("--language"), QStringLiteral("--year"),
                                    QStringLiteral("--genre"),    QStringLiteral("--annotation"),
                                    QStringLiteral("--hyphenate")};
    EbookConverter::Options options;
    QStringList files;
    BookRecord record;
    QString from;
    QString to;
    for (qsizetype i = 2; i < args.size(); ++i) {
        const QString &arg = args.at(i);
        if (valued.contains(arg)) {
            if (i + 1 >= args.size()) {
                return usage();
            }
            const QString value = args.at(++i);
            if (arg == QStringLiteral("--from")) {
                from = value.toLower();
            } else if (arg == QStringLiteral("--to")) {
                to = value.toLower();
            } else if (arg == QStringLiteral("--title")) {
                record.title = value;
            } else if (arg == QStringLiteral("--author")) {
                record.authors << value;
            } else if (arg == QStringLiteral("--series")) {
                record.series = value;
            } else if (arg == QStringLiteral("--series-number")) {
                record.seriesNumber = value.toInt();
            } else if (arg == QStringLiteral("--language")) {
                record.language = value;
            } else if (arg == QStringLiteral("--year")) {
                record.yearOfPublication = value.toInt();
            } else if (arg == QStringLiteral("--genre")) {
                record.genres << value;
            } else if (arg == QStringLiteral("--hyphenate")) {
                if (value == QStringLiteral("yes")) {
                    options.hyphenation = EbookConverter::Options::Hyphenation::Yes;
                } else if (value == QStringLiteral("no")) {
                    options.hyphenation = EbookConverter::Options::Hyphenation::No;
                } else if (value != QStringLiteral("auto")) {
                    return usage();
                }
            } else {
                record.annotation = value;
            }
        } else if (arg == QStringLiteral("--for-kindle")) {
            options.forKindle = true;
        } else if (arg == QStringLiteral("-") || !arg.startsWith(QStringLiteral("--"))) {
            files << arg;
        } else {
            return usage();
        }
    }
    if (files.size() != 2) {
        return usage();
    }
    const QString &input = files.at(0);
    const QString &output = files.at(1);
    if (from.isEmpty()) {
        from = formatOfName(input);
    }
    if (to.isEmpty()) {
        to = formatOfName(output);
    }
    if (to == QStringLiteral("kepub.epub")) {
        to = QStringLiteral("kepub");
    }
    if (from.isEmpty() || !EbookConverter::supportsFormat(to)) {
        err() << "ERROR give the formats: --from fb2|fb2.zip|epub, --to epub|kepub|azw3|mobi\n";
        err().flush();
        return 2;
    }

    QByteArray data;
    if (input == QStringLiteral("-")) {
#ifdef Q_OS_WIN
        _setmode(_fileno(stdin), _O_BINARY);
#endif
        QFile in;
        if (!in.open(stdin, QIODevice::ReadOnly)) {
            return fail(QStringLiteral("cannot read standard input"));
        }
        data = in.readAll();
    } else {
        QFile in(input);
        if (!in.open(QIODevice::ReadOnly)) {
            return fail(QStringLiteral("cannot read %1: %2").arg(input, in.errorString()));
        }
        data = in.readAll();
    }
    QString errorMessage;
    if (from == QStringLiteral("fb2.zip") || from == QStringLiteral("zip")) {
        ZipReader zip;
        if (!zip.openData(data, &errorMessage)) {
            return fail(errorMessage);
        }
        const auto entry = std::find_if(zip.entries().cbegin(), zip.entries().cend(), [](const ZipEntry &e) {
            return e.name.endsWith(QStringLiteral(".fb2"), Qt::CaseInsensitive);
        });
        if (entry == zip.entries().cend()) {
            return fail(QStringLiteral("no .fb2 file in the zip"));
        }
        data = zip.read(*entry, &errorMessage);
        if (data.isEmpty()) {
            return fail(errorMessage);
        }
        from = QStringLiteral("fb2");
    }
    if (from != QStringLiteral("fb2") && from != QStringLiteral("epub")) {
        return fail(QStringLiteral("cannot convert from %1 (only fb2 and epub)").arg(from));
    }

    const QByteArray result = EbookConverter::convert(data, from, to, &record, &errorMessage, options);
    if (result.isEmpty()) {
        return fail(errorMessage.isEmpty() ? QStringLiteral("conversion failed") : errorMessage);
    }
    if (output == QStringLiteral("-")) {
#ifdef Q_OS_WIN
        _setmode(_fileno(stdout), _O_BINARY);
#endif
        QFile out;
        if (!out.open(stdout, QIODevice::WriteOnly) || out.write(result) != result.size() || !out.flush()) {
            return fail(QStringLiteral("cannot write standard output"));
        }
        return 0;
    }
    QFile out(output);
    if (!out.open(QIODevice::WriteOnly) || out.write(result) != result.size() || !out.flush()) {
        return fail(QStringLiteral("cannot write %1: %2").arg(output, out.errorString()));
    }
    out.close();
    err() << "DONE format=" << to << " bytes=" << result.size() << '\n';
    err().flush();
    return 0;
}

int syncInpx(BookDatabase &database, const QString &libraryPath, bool force)
{
    Inpx::SyncResult sync;
    QString errorMessage;
    if (!Inpx::syncCatalog(database, libraryPath, force, &sync, &errorMessage)) {
        err() << "ERROR " << errorMessage << '\n';
        return 1;
    }
    if (sync.inpxPath.isEmpty()) {
        out() << "CATALOG none\n";
    } else if (sync.skipped) {
        out() << "CATALOG unchanged " << sync.inpxPath << '\n';
    } else {
        out() << "CATALOG updated=" << sync.updatedBooks << ' ' << sync.inpxPath << '\n';
    }
    return 0;
}

int runUpdater(BookDatabase &database, const LibraryUpdater::Job &job)
{
    LibraryUpdater updater(&database);
    QEventLoop loop;
    LibraryUpdater::Summary summary;
    QElapsedTimer throttle;
    throttle.start();

    QObject::connect(&updater, &LibraryUpdater::progress, [&](int done, int total) {
        if (throttle.hasExpired(1000) || done >= total) {
            out() << "PROGRESS " << done << ' ' << total << '\n';
            out().flush();
            throttle.restart();
        }
    });
    QObject::connect(&updater, &LibraryUpdater::stage, [&](const QString &name, int done, int total) {
        out() << "STAGE " << name << ' ' << done << ' ' << total << '\n';
        out().flush();
    });
    QObject::connect(&updater, &LibraryUpdater::finished, [&](const LibraryUpdater::Summary &result) {
        summary = result;
        loop.quit();
    });

    QString errorMessage;
    if (!updater.start(job, &errorMessage)) {
        return fail(errorMessage);
    }
    out() << "PROGRESS 0 " << job.files.size() << '\n';
    out().flush();
    loop.exec();

    for (const QString &warning : std::as_const(summary.warnings)) {
        err() << "WARNING " << warning << '\n';
    }
    err().flush();
    if (!summary.error.isEmpty()) {
        return fail(summary.error);
    }
    if (summary.canceled) {
        return fail(QStringLiteral("canceled"));
    }
    out() << "DONE books=" << summary.books << " files=" << summary.files << " removed=" << summary.removed
          << " warnings=" << summary.warnings.size() << '\n';
    out().flush();
    return 0;
}

QString optionText(const QStringList &args, const QString &name, const QString &defaultValue = QString())
{
    const qsizetype index = args.indexOf(name);
    return index >= 0 && index + 1 < args.size() ? args.at(index + 1) : defaultValue;
}

// Full-text commands only read the library DB (no migration, no writes to it).
int runFullText(const QString &command, const QStringList &args)
{
    // Positional arguments: options with a value are skipped together with it.
    static const QStringList withValue{QStringLiteral("--formats"), QStringLiteral("--threads"), QStringLiteral("--pdf"),
                                       QStringLiteral("--limit"), QStringLiteral("--per-book")};
    QStringList params;
    for (qsizetype i = 2; i < args.size(); ++i) {
        if (withValue.contains(args.at(i))) {
            ++i;
        } else if (!args.at(i).startsWith(QStringLiteral("--"))) {
            params << args.at(i);
        }
    }
    if (params.isEmpty() || (command == QStringLiteral("--fulltext-search") && params.size() < 2)) {
        return usage();
    }
    const QString dbPath = params.at(0);
    if (!QFileInfo::exists(dbPath)) {
        return fail(QStringLiteral("database not found: %1").arg(dbPath));
    }
    FullTextIndex index;
    QString errorMessage;
    if (!index.open(dbPath, &errorMessage)) {
        return fail(errorMessage);
    }
    QElapsedTimer timer;
    timer.start();

    if (command == QStringLiteral("--fulltext-index")) {
        FullTextIndex::Options options;
        const QString formats = optionText(args, QStringLiteral("--formats"));
        if (!formats.isEmpty()) {
            options.formats = formats.split(QLatin1Char(','), Qt::SkipEmptyParts);
            for (const QString &format : std::as_const(options.formats)) {
                if (!FullTextIndex::supportedFormats().contains(format.trimmed().toLower())) {
                    return fail(QStringLiteral("unsupported format %1 (supported: %2)")
                                    .arg(format, FullTextIndex::supportedFormats().join(QLatin1Char(','))));
                }
            }
        }
        options.threads = optionValue(args, QStringLiteral("--threads"), 0);
        options.retryFailed = args.contains(QStringLiteral("--retry-failed"));
        options.pdfExtractor = optionText(args, QStringLiteral("--pdf"), QStringLiteral("auto"));
        out() << "INDEX " << index.indexPath() << " formats=" << options.formats.join(QLatin1Char(',')) << '\n';
        out().flush();
        QElapsedTimer throttle;
        throttle.start();
        const FullTextStats stats = index.indexBooks(options, [&](int done, int total, const QString &) {
            if (throttle.hasExpired(1000) || done >= total) {
                out() << "PROGRESS " << done << ' ' << total << '\n';
                out().flush();
                throttle.restart();
            }
        });
        if (!stats.error.isEmpty()) {
            return fail(stats.error);
        }
        const FullTextCounts counts = index.counts();
        out() << "DONE candidates=" << stats.candidates << " indexed=" << stats.indexed << " no_text=" << stats.noText
              << " failed=" << stats.failed << " unchanged=" << stats.unchanged << " unsupported=" << stats.unsupported
              << " missing=" << stats.missing << " removed=" << stats.removed << " pages=" << stats.pages
              << " chars=" << stats.characters << " ms=" << stats.elapsedMs << '\n';
        out() << "INDEX documents=" << counts.documents << " with_text=" << counts.withText << " pages=" << counts.pages
              << " size=" << counts.fileSize << '\n';
        out().flush();
        return 0;
    }

    const QString query = params.mid(1).join(QLatin1Char(' '));
    out() << "QUERY " << FullTextIndex::ftsQuery(query) << '\n';
    if (args.contains(QStringLiteral("--ids"))) {
        const QSet<int> ids = index.matchingBookIds(query, &errorMessage);
        if (!errorMessage.isEmpty()) {
            return fail(errorMessage);
        }
        QList<int> sorted(ids.cbegin(), ids.cend());
        std::sort(sorted.begin(), sorted.end());
        for (int id : std::as_const(sorted)) {
            out() << "ID " << id << '\n';
        }
        out() << "DONE books=" << sorted.size() << " ms=" << timer.elapsed() << '\n';
        return 0;
    }
    const QList<FullTextHit> hits = index.search(query, optionValue(args, QStringLiteral("--limit"), 20),
                                                 optionValue(args, QStringLiteral("--per-book"), 3), 24, &errorMessage);
    if (!errorMessage.isEmpty()) {
        return fail(errorMessage);
    }
    for (const FullTextHit &hit : hits) {
        QString snippet = hit.snippet;
        snippet.replace(FullTextIndex::kMatchStart, QLatin1Char('[')).replace(FullTextIndex::kMatchEnd, QLatin1Char(']'));
        out() << "HIT book=" << hit.bookId << " page=" << hit.page << " rank=" << QString::number(hit.rank, 'f', 2) << ' '
              << hit.format << " | " << hit.title << "\n    " << snippet << '\n';
    }
    out() << "DONE hits=" << hits.size() << " ms=" << timer.elapsed() << '\n';
    out().flush();
    return 0;
}

// libkeeper --catalog <db> <out> ...: a catalog of (filtered) books as an e-book (LibraryCatalog).
int runCatalog(const QStringList &args)
{
    QStringList params;
    for (qsizetype i = 2; i < args.size(); ++i) {
        const QString &arg = args.at(i);
        if (arg == QStringLiteral("--covers") || arg == QStringLiteral("--no-annotations")) {
            continue;
        }
        if (arg.startsWith(QStringLiteral("--"))) {
            ++i;
            continue;
        }
        params << arg;
    }
    if (params.size() < 2) {
        return usage();
    }
    const QString dbPath = params.at(0);
    const QString output = params.at(1);
    BookDatabase database;
    QString error;
    if (!QFileInfo::exists(dbPath) || !database.open(dbPath, &error)) {
        return fail(error.isEmpty() ? QStringLiteral("database not found: %1").arg(dbPath) : error);
    }
    if (database.needsMigration()) {
        return fail(QStringLiteral("the database needs migration: open it in the app or run --update first"));
    }
    BookFilter filter;
    filter.author = stringOption(args, QStringLiteral("--author"));
    filter.genre = stringOption(args, QStringLiteral("--genre"));
    QVector<int> ids = database.queryBookIds(filter, BookDatabase::AuthorColumn, Qt::AscendingOrder, &error);
    const int limit = optionValue(args, QStringLiteral("--limit"), 0);
    if (limit > 0 && ids.size() > limit) {
        ids.resize(limit);
    }
    QElapsedTimer timer;
    timer.start();
    QList<BookRecord> books;
    for (qsizetype start = 0; start < ids.size(); start += 5000) {
        const QVector<int> chunk = ids.mid(start, 5000);
        const QHash<int, BookRecord> records = database.loadBooksByIds(chunk, &error);
        for (int id : chunk) {
            if (records.contains(id)) {
                books << records.value(id);
            }
        }
    }
    const qint64 readMs = timer.restart();
    LibraryCatalog::Options options;
    options.title = stringOption(args, QStringLiteral("--title"));
    options.grouping = LibraryCatalog::groupingFromString(stringOption(args, QStringLiteral("--group")));
    const QString lang = stringOption(args, QStringLiteral("--lang"));
    options.language = lang == QStringLiteral("ru")   ? AppLanguage::Russian
                       : lang == QStringLiteral("be") ? AppLanguage::Belarusian
                                                      : AppLanguage::English;
    options.includeAnnotations = !args.contains(QStringLiteral("--no-annotations"));
    options.includeCovers = args.contains(QStringLiteral("--covers"));
    LibraryCatalog::Callbacks callbacks;
    if (options.includeCovers) {
        callbacks.coverImage = [](const BookRecord &book) { return BookFiles::coverBytes(book, 600); };
    }
    const QString lower = output.toLower();
    const QString format = lower.endsWith(QStringLiteral(".kepub.epub")) ? QStringLiteral("kepub")
                                                                          : QFileInfo(output).suffix().toLower();
    const QByteArray bytes = LibraryCatalog::build(books, options, callbacks, format, &error);
    if (bytes.isEmpty()) {
        return fail(error);
    }
    QFile file(output);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
        return fail(file.errorString());
    }
    out() << "DONE books=" << books.size() << " bytes=" << bytes.size() << " read_ms=" << readMs
          << " build_ms=" << timer.elapsed() << "\n";
    out().flush();
    return 0;
}

int migrateWithOutput(BookDatabase &database)
{
    QString errorMessage;
    if (!database.migrate(&errorMessage, [](const QString &name, int done, int total) {
            out() << "STAGE " << name << ' ' << done << ' ' << total << '\n';
            out().flush();
        })) {
        return fail(errorMessage);
    }
    return 0;
}

} // namespace

bool Cli::isCliInvocation(int argc, char *argv[])
{
    // Any "--option" is ours (Qt's own GUI options use a single dash), so a typo prints
    // usage instead of silently opening the GUI.
    return argc > 1
           && (QString::fromLocal8Bit(argv[1]).startsWith(QStringLiteral("--"))
               || QString::fromLocal8Bit(argv[1]) == QStringLiteral("send-mail"));
}

int Cli::run(const QStringList &args)
{
    QString command = args.value(1);
    if (command == QStringLiteral("send-mail")) {
        command = QStringLiteral("--send-mail");
    }
    if (command == QStringLiteral("--send-mail")) {
        return sendMail(args);
    }
    if (command == QStringLiteral("--licenses")) {
        // Third-party data built into the program (hyphenation patterns).
        QFile notice(QStringLiteral(":/hyphenation/README.md"));
        if (!notice.open(QIODevice::ReadOnly)) {
            return fail(QStringLiteral("the license notes are not built in"));
        }
        out() << "LibKeeper is free software under the GNU GPL version 3 (LICENSE).\n\n" << QString::fromUtf8(notice.readAll());
        out().flush();
        return 0;
    }
    if (command == QStringLiteral("--convert")) {
        return convertBook(args);
    }
    if (command == QStringLiteral("--apnx")) {
        if (args.size() != 4) {
            return usage();
        }
        QFile book(args.at(2));
        if (!book.open(QIODevice::ReadOnly)) {
            return fail(QStringLiteral("cannot read %1").arg(args.at(2)));
        }
        QString error;
        const QByteArray apnx = Apnx::build(book.readAll(), &error);
        if (apnx.isEmpty()) {
            return fail(error);
        }
        QFile target(args.at(3));
        if (!target.open(QIODevice::WriteOnly) || target.write(apnx) != apnx.size()) {
            return fail(QStringLiteral("cannot write %1").arg(args.at(3)));
        }
        return 0;
    }
    const QStringList params = positional(args);

    if (command == QStringLiteral("--genres-json")) {
        // Single source of truth for genre names: the web server embeds this file.
        out() << "{\n";
        const QStringList codes = GenreCatalog::knownCodes();
        for (qsizetype i = 0; i < codes.size(); ++i) {
            const QString &code = codes.at(i);
            const auto json = [](QString value) {
                value.replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('"'), QStringLiteral("\\\""));
                return QLatin1Char('"') + value + QLatin1Char('"');
            };
            out() << "  " << json(code) << ": {\"en\": " << json(GenreCatalog::displayName(code, AppLanguage::English))
                  << ", \"ru\": " << json(GenreCatalog::displayName(code, AppLanguage::Russian))
                  << ", \"be\": " << json(GenreCatalog::displayName(code, AppLanguage::Belarusian))
                  << ", \"category\": {\"en\": " << json(GenreCatalog::categoryName(code, AppLanguage::English))
                  << ", \"ru\": " << json(GenreCatalog::categoryName(code, AppLanguage::Russian))
                  << ", \"be\": " << json(GenreCatalog::categoryName(code, AppLanguage::Belarusian)) << "}}"
                  << (i + 1 < codes.size() ? ",\n" : "\n");
        }
        out() << "}\n";
        out().flush();
        return 0;
    }
    const int threads = optionValue(args, QStringLiteral("--threads"), qMax(1, QThread::idealThreadCount()));
    if (!kCommands.contains(command) || command == QStringLiteral("--help") || params.isEmpty()) {
        return usage();
    }
    if (command == QStringLiteral("--catalog")) {
        return runCatalog(args);
    }
    if (command == QStringLiteral("--fulltext-index") || command == QStringLiteral("--fulltext-search")) {
        return runFullText(command, args);
    }

    const QString dbPath = params.at(0);
    if (command != QStringLiteral("--rebuild") && command != QStringLiteral("--import-inpx")
        && !QFileInfo::exists(dbPath)) {
        return fail(QStringLiteral("database not found: %1").arg(dbPath));
    }

    BookDatabase database;
    QString errorMessage;
    if (!database.open(dbPath, &errorMessage)) {
        return fail(errorMessage);
    }
    if (database.needsMigration() && migrateWithOutput(database) != 0) {
        return 1;
    }

    if (command == QStringLiteral("--vacuum")) {
        const qint64 before = QFileInfo(dbPath).size();
        if (!database.vacuum(&errorMessage)) {
            return fail(errorMessage);
        }
        out() << "DONE size_before=" << before << " size_after=" << QFileInfo(dbPath).size() << '\n';
        return 0;
    }

    if (command == QStringLiteral("--update")) {
        const QString library = database.databaseSetting(QStringLiteral("absoluteLibraryPath"));
        if (library.isEmpty() || !QDir(library).exists()) {
            return fail(QStringLiteral("library folder not available: %1").arg(library));
        }
        const IncrementalScanPlan plan = LibraryUpdater::plan(database, library);
        out() << "PLAN new=" << plan.newFiles.size() << " changed=" << plan.changedFiles.size()
              << " retry=" << plan.retryFiles.size() << " missing=" << plan.missingFiles.size()
              << " unchanged=" << plan.unchangedCount << '\n';
        LibraryUpdater::Job job;
        job.libraryPath = ArchiveScanner::canonicalDirectory(library);
        job.files = plan.newFiles + plan.changedFiles;
        if (args.contains(QStringLiteral("--retry-failed"))) {
            job.files << plan.retryFiles;
        }
        if (args.contains(QStringLiteral("--remove-missing"))) {
            // Same safety rule as the GUI: refuse to wipe most of the DB (unmounted drive?).
            const int known = plan.unchangedCount + int(plan.changedFiles.size() + plan.retryFiles.size()
                                                        + plan.missingFiles.size());
            if (plan.missingFiles.size() * 2 > known) {
                return fail(QStringLiteral("more than half of the known files are missing; not removing"));
            }
            job.removedRelativePaths = plan.missingFiles;
        }
        job.threadCount = threads;
        if (job.files.isEmpty() && job.removedRelativePaths.isEmpty()) {
            out() << "DONE books=0 files=0 removed=0 warnings=0\n";
            return syncInpx(database, library, false);
        }
        const int code = runUpdater(database, job);
        return code != 0 ? code : syncInpx(database, job.libraryPath, false);
    }

    if (command == QStringLiteral("--sync-inpx")) {
        const QString library = database.databaseSetting(QStringLiteral("absoluteLibraryPath"));
        return syncInpx(database, library, args.contains(QStringLiteral("--force")));
    }

    if (command == QStringLiteral("--rebuild")) {
        if (params.size() < 2 || !QDir(params.at(1)).exists()) {
            return usage();
        }
        LibraryUpdater::Job job;
        job.libraryPath = ArchiveScanner::canonicalDirectory(params.at(1));
        job.files = ArchiveScanner::listScannableFiles(job.libraryPath);
        job.threadCount = threads;
        job.fullRebuild = true;
        return runUpdater(database, job);
    }

    if (command == QStringLiteral("--import-inpx") || command == QStringLiteral("--verify-inpx")) {
        if (params.size() < 2) {
            return usage();
        }
        InpxCatalog catalog;
        if (!catalog.load(params.at(1), &errorMessage)) {
            return fail(errorMessage);
        }
        out() << "CATALOG " << catalog.collectionName() << " records=" << catalog.recordCount()
              << " deleted=" << catalog.deletedCount() << '\n';
        out().flush();
        const auto progress = [](int done, int total) {
            if (done % 200 == 0 || done == total) {
                out() << "PROGRESS " << done << ' ' << total << '\n';
                out().flush();
            }
        };

        if (command == QStringLiteral("--import-inpx")) {
            if (params.size() < 3 || !QDir(params.at(2)).exists()) {
                return usage();
            }
            int imported = 0;
            if (!Inpx::importToDatabase(catalog, database, params.at(2), &imported, &errorMessage, progress)) {
                return fail(errorMessage);
            }
            if (migrateWithOutput(database) != 0) {
                return 1;
            }
            out() << "DONE books=" << imported << " files=0 removed=0 warnings=0\n";
            return 0;
        }

        const QString library = database.databaseSetting(QStringLiteral("absoluteLibraryPath"));
        if (library.isEmpty() || !QDir(library).exists()) {
            return fail(QStringLiteral("library folder not available: %1").arg(library));
        }
        const InpxVerifyReport report = Inpx::verify(catalog, database, library, progress);
        out() << report.toText() << '\n';
        if (args.contains(QStringLiteral("--mark-rescan"))) {
            const QStringList archives = report.archivesToRescan();
            if (!database.markFilesForRetry(archives, &errorMessage)) {
                return fail(errorMessage);
            }
            out() << "MARKED " << archives.size() << " archives for rescan (run --update --retry-failed)\n";
        }
        out().flush();
        return report.missingInDb > 0 || report.staleInDb > 0 ? 3 : 0;
    }

    return usage();
}
