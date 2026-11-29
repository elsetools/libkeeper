#include "ebook_converter.h"

#include "epub_reader.h"
#include "epub_writer.h"
#include "fb2_to_ebook.h"
#include "ebook_cleanup.h"
#include "hyphenator.h"
#include "kf8_writer.h"
#include "mobi6_writer.h"
#include "zip_reader.h"

#include <QFile>

#include <QRegularExpression>

namespace EbookConverter {

bool isBuiltin(const QString &command)
{
    const QString trimmed = command.trimmed();
    return trimmed.isEmpty() || trimmed.compare(QLatin1String("builtin"), Qt::CaseInsensitive) == 0;
}

bool supportsFormat(const QString &format)
{
    return format == QLatin1String("epub") || format == QLatin1String("kepub") || format == QLatin1String("azw3")
           || format == QLatin1String("mobi");
}

QString fileExtension(const QString &format)
{
    return format == QLatin1String("kepub") ? QStringLiteral("kepub.epub") : format;
}

bool load(const QByteArray &input, const QString &inputFormat, Ebook::Book *book, QString *error)
{
    if (inputFormat == QLatin1String("epub")) {
        return EpubReader::read(input, book, error);
    }
    QString warning;
    const bool ok = Fb2ToEbook::convert(input, book, &warning);
    if (!ok && error) {
        *error = warning;
    }
    return ok;
}

namespace {

QStringList nameWords(const QString &name)
{
    QStringList words = name.toLower().split(QRegularExpression(QStringLiteral("[\\s,.]+")), Qt::SkipEmptyParts);
    words.sort();
    return words;
}

} // namespace

QString authorSort(const QString &author, const QStringList &bookAuthors, const QStringList &bookSorts)
{
    // The book's own author with the same words knows the surname ("Лев Толстой" in the library,
    // first-name/last-name in the FB2).
    const QStringList words = nameWords(author);
    for (qsizetype i = 0; i < bookAuthors.size() && i < bookSorts.size(); ++i) {
        if (!bookSorts[i].isEmpty() && nameWords(bookAuthors[i]) == words) {
            return bookSorts[i];
        }
    }
    // Library names are "First [Middle] Last": the last word is the surname.
    QStringList parts = author.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() < 2) {
        return {};
    }
    const QString last = parts.takeLast();
    return last + QStringLiteral(", ") + parts.join(QLatin1Char(' '));
}

namespace {

// Elements whose text is left as it is.
bool keepsText(const QString &name)
{
    return name == QLatin1String("pre") || name == QLatin1String("code") || name == QLatin1String("script")
        || name == QLatin1String("style") || name == QLatin1String("head") || name == QLatin1String("svg")
        || name == QLatin1String("math");
}

void bindIn(Ebook::Node &node, const QRegularExpression &inner, const QRegularExpression &atEnd)
{
    // A one-letter word at the end of a text run is bound to what follows only when an element
    // follows it ("в <a>лес</a>"); at the very end of a block it stays as it is.
    node.text.replace(node.children.empty() ? inner : atEnd, QStringLiteral("\\1\u00A0"));
    for (std::size_t i = 0; i < node.children.size(); ++i) {
        Ebook::Node &child = node.children[i];
        if (!keepsText(child.name)) {
            bindIn(child, inner, atEnd);
        }
        child.tail.replace(i + 1 < node.children.size() ? atEnd : inner, QStringLiteral("\\1\u00A0"));
    }
}

} // namespace

QString shortWordLetters(const QString &language)
{
    const QString code = language.trimmed().toLower().section(QLatin1Char('-'), 0, 0).section(QLatin1Char('_'), 0, 0);
    if (code == QLatin1String("ru")) return QStringLiteral("авиксоуяАВИКСОУЯ");
    if (code == QLatin1String("be")) return QStringLiteral("аізуўАІЗУЎ");
    if (code == QLatin1String("uk")) return QStringLiteral("авзійоуАВЗІЙОУ");
    if (code == QLatin1String("pl")) return QStringLiteral("aiouwzAIOUWZ");
    return {};
}

void bindShortWords(Ebook::Book *book)
{
    const QString letters = shortWordLetters(book->metadata.language);
    if (letters.isEmpty()) {
        return;
    }
    // After the start of the text, a space, an opening bracket or quote, or a dash.
    const QString word = QStringLiteral("(?<=^|[\\s\u00A0(\\[«„\"“'—–])([%1])[ \\t\\r\\n]+").arg(letters);
    const QRegularExpression inner(word + QStringLiteral("(?=\\S)"));
    const QRegularExpression atEnd(word + QStringLiteral("(?=\\S|$)"));
    for (Ebook::Document &document : book->documents) {
        bindIn(document.html, inner, atEnd);
    }
}

void applyMetadata(Ebook::Book *book, const BookRecord &record)
{
    Ebook::Metadata &meta = book->metadata;
    if (!record.title.trimmed().isEmpty()) {
        meta.title = record.title.trimmed();
    }
    QStringList authors;
    for (const QString &author : record.authors) {
        if (!author.trimmed().isEmpty()) {
            authors << author.trimmed();
        }
    }
    if (authors.isEmpty() && !record.author.trimmed().isEmpty()) {
        authors = record.author.split(QStringLiteral(", "), Qt::SkipEmptyParts);
    }
    if (!authors.isEmpty()) {
        QStringList sorts;
        for (const QString &author : std::as_const(authors)) {
            sorts << authorSort(author, meta.authors, meta.authorSorts);
        }
        meta.authors = authors;
        meta.authorSorts = sorts;
    }
    if (!record.genres.isEmpty()) {
        meta.subjects = record.genres;
    }
    if (!record.series.trimmed().isEmpty()) {
        meta.series = record.series.trimmed();
        meta.seriesIndex = record.seriesNumber > 0 ? QString::number(record.seriesNumber) : QString();
    }
    if (!record.language.trimmed().isEmpty()) {
        meta.language = record.language.trimmed();
    }
    if (record.yearOfPublication > 0 && !meta.date.startsWith(QString::number(record.yearOfPublication))) {
        meta.date = QString::number(record.yearOfPublication);
    }
    if (meta.annotation.isEmpty() && !record.annotation.isEmpty()) {
        meta.annotation = record.annotation;
    }
}

QByteArray write(const Ebook::Book &book, const QString &outputFormat, QString *error, const EpubWriter::Options &epubOptions)
{
    if (outputFormat == QLatin1String("epub")) {
        return EpubWriter::write(book, error, epubOptions);
    }
    if (outputFormat == QLatin1String("kepub")) {
        EpubWriter::Options options;
        options.kobo = true;
        return EpubWriter::write(book, error, options);
    }
    if (outputFormat == QLatin1String("azw3")) {
        return Kf8Writer::write(book, error);
    }
    if (outputFormat == QLatin1String("mobi")) {
        return Mobi6Writer::write(book, error);
    }
    if (error) {
        *error = QStringLiteral("Unsupported output format: %1").arg(outputFormat);
    }
    return {};
}

bool isFixedLayoutEpub(const QByteArray &epub)
{
    ZipReader zip;
    if (!zip.openData(epub, nullptr)) {
        return false;
    }
    for (const QString &name : zip.entryNames()) {
        if (name.endsWith(QLatin1String(".opf"), Qt::CaseInsensitive)
            && zip.read(name, nullptr).contains("pre-paginated")) {
            return true;
        }
    }
    return false;
}

bool cleanEpubFile(const QString &source, const QString &target, const BookRecord &metadata)
{
    QFile in(source);
    if (!in.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray epub = in.readAll();
    if (isFixedLayoutEpub(epub)) {
        return false;
    }
    QString error;
    Options options;
    options.forKindle = true;
    const QByteArray out = convert(epub, QStringLiteral("epub"), QStringLiteral("epub"), &metadata, &error, options);
    if (out.isEmpty()) {
        return false;
    }
    QFile file(target);
    return file.open(QIODevice::WriteOnly) && file.write(out) == out.size() && file.flush();
}

bool hyphenates(const QString &outputFormat, const Options &options)
{
    switch (options.hyphenation) {
    case Options::Hyphenation::Yes: return true;
    case Options::Hyphenation::No: return false;
    case Options::Hyphenation::Auto: break;
    }
    // MOBI 6 drops soft hyphens; Kobo, PocketBook, KOReader hyphenate EPUBs themselves, a Kindle
    // only at soft hyphens.
    return outputFormat == QLatin1String("azw3") || (options.forKindle && outputFormat == QLatin1String("epub"));
}

QByteArray convert(const QByteArray &input, const QString &inputFormat, const QString &outputFormat,
                   const BookRecord *metadata, QString *error, const Options &options)
{
    if (inputFormat == QLatin1String("epub") && outputFormat == QLatin1String("epub") && isFixedLayoutEpub(input)) {
        return input;
    }
    Ebook::Book book;
    if (!load(input, inputFormat, &book, error)) {
        return {};
    }
    if (inputFormat == QLatin1String("epub")) {
        EbookCleanup::cleanEpubBook(&book);
        if (book.tocPageHref.isEmpty()) {
            book.tocPageHref = EbookCleanup::findContentsPage(book);
        }
    }
    if (metadata) {
        applyMetadata(&book, *metadata);
    }
    bindShortWords(&book);
    const bool hyphenated = hyphenates(outputFormat, options);
    if (hyphenated) {
        Hyphenator::hyphenateBook(&book);
    }
    EpubWriter::Options epubOptions;
    if (options.forKindle && outputFormat == QLatin1String("epub")) {
        EbookCleanup::addPageList(&book);
        EbookCleanup::addContentsPage(&book);  // after the page list: no page numbers in it
        epubOptions.noLanguageAttributes = hyphenated;
    }
    return write(book, outputFormat, error, epubOptions);
}

} // namespace EbookConverter
