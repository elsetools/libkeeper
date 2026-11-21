#include "ebook_converter.h"

#include "epub_reader.h"
#include "epub_writer.h"
#include "fb2_to_ebook.h"
#include "kf8_writer.h"
#include "mobi6_writer.h"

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
        meta.authors = authors;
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

QByteArray write(const Ebook::Book &book, const QString &outputFormat, QString *error)
{
    if (outputFormat == QLatin1String("epub")) {
        return EpubWriter::write(book, error);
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

QByteArray convert(const QByteArray &input, const QString &inputFormat, const QString &outputFormat,
                   const BookRecord *metadata, QString *error)
{
    Ebook::Book book;
    if (!load(input, inputFormat, &book, error)) {
        return {};
    }
    if (metadata) {
        applyMetadata(&book, *metadata);
    }
    return write(book, outputFormat, error);
}

} // namespace EbookConverter
