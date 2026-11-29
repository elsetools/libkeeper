// Tests for the native converters: FB2 → model → EPUB / AZW3 (KF8) / MOBI, EPUB → model.
// When Calibre is installed (ebook-meta / ebook-convert in PATH) the outputs are also read back
// with Calibre; otherwise those checks are skipped.

#include "apnx.h"
#include "book_files.h"
#include "ebook_cleanup.h"
#include "ebook_converter.h"
#include "ebook_model.h"
#include "epub_reader.h"
#include "epub_writer.h"
#include "fb2_to_ebook.h"
#include "hyphenator.h"
#include "kf8_writer.h"
#include "mobi6_writer.h"
#include "mobi_utils.h"
#include "zip_reader.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QImage>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringEncoder>
#include <QTemporaryDir>
#include <QXmlStreamReader>
#include <QtTest>

namespace {

QByteArray imageBytes(const char *format, int width, int height, QColor color)
{
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(color);
    for (int x = 0; x < width; ++x) {
        image.setPixel(x, x * height / qMax(1, width) % height, qRgb(0, 0, 0));
    }
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, format);
    return out;
}

const QString kSentence1 = QStringLiteral("Мороз и солнце, день чудесный.");
// kSentence1 after EbookConverter::convert (no-break space after the one-letter word).
const QString kSentence1Bound = QStringLiteral("Мороз и\u00A0солнце, день чудесный.");
const QString kSentence2 = QStringLiteral("The quick brown fox jumps over the lazy dog.");
const QString kNoteText = QStringLiteral("Это текст первого примечания.");
const QString kPoemLine = QStringLiteral("Ещё ты дремлешь, друг прелестный");
const QString kTableCell = QStringLiteral("Ячейка таблицы");

QString richFb2Text(int extraParagraphs = 0)
{
    QString big;
    for (int i = 0; i < extraParagraphs; ++i) {
        big += QStringLiteral("<p>Paragraph %1 of a long chapter with enough words to make the document large, "
                              "so that it has to be split into several files. Ещё немного русского текста.</p>\n")
                   .arg(i);
    }
    const QString cover = QString::fromLatin1(imageBytes("PNG", 60, 90, QColor(200, 30, 30)).toBase64());
    const QString jpeg = QString::fromLatin1(imageBytes("JPEG", 40, 30, QColor(30, 200, 30)).toBase64());
    const QString bmp = QString::fromLatin1(imageBytes("BMP", 20, 20, QColor(30, 30, 200)).toBase64());
    return QStringLiteral(
               "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
               "<FictionBook xmlns=\"http://www.gribuser.ru/xml/fictionbook/2.0\" xmlns:l=\"http://www.w3.org/1999/xlink\">\n"
               "<description><title-info><genre>sf</genre><genre>adventure</genre>\n"
               "<author><first-name>Александр</first-name><middle-name>Сергеевич</middle-name><last-name>Пушкин</last-name></author>\n"
               "<author><nickname>Co-Author</nickname></author>\n"
               "<book-title>Зимнее утро &amp; другое</book-title>\n"
               "<annotation><p>Аннотация книги.</p><p>Second line &lt;b&gt;.</p></annotation>\n"
               "<date value=\"1829-01-01\">1829</date>\n"
               "<coverpage><image l:href=\"#cover.png\"/></coverpage><lang>ru</lang>\n"
               "<sequence name=\"Стихи\" number=\"3\"/></title-info>\n"
               "<document-info><id>test-book-0001</id></document-info>\n"
               "<publish-info><publisher>Издательство</publisher><isbn>978-5-00000-000-0</isbn></publish-info>\n"
               "</description>\n"
               "<body><title><p>А. С. Пушкин</p><p>Зимнее утро</p></title>\n"
               "<epigraph><p>Эпиграф к книге</p><text-author>Автор эпиграфа</text-author></epigraph>\n"
               "<section id=\"ch1\"><title><p>Глава первая</p></title>\n"
               "<p>%1 <emphasis>курсив</emphasis>, <strong>жирный</strong>, <strikethrough>зачёркнутый</strikethrough>, "
               "H<sub>2</sub>O, E=mc<sup>2</sup>, <code>code()</code>.<a l:href=\"#n1\" type=\"note\">[1]</a></p>\n"
               "<p>%2 <a l:href=\"https://example.org/?a=1&amp;b=2\">external link</a> and an inline image "
               "<image l:href=\"#pic.jpg\"/> here. Special chars: &lt;tag&gt; &amp; \"quotes\".</p>\n"
               "<empty-line/>\n<subtitle>Подзаголовок</subtitle>\n"
               "<image l:href=\"#pic.bmp\" title=\"BMP image\"/>\n"
               "<section id=\"ch1_1\"><title><p>Часть 1.1</p></title>\n"
               "<poem><title><p>Стихотворение</p></title><stanza><v>%3,</v><v>Пора, красавица, проснись</v></stanza>\n"
               "<text-author>Пушкин</text-author><date>1829</date></poem>\n"
               "<cite><p>Цитата из книги.</p><text-author>Кто-то</text-author></cite>\n"
               "</section>\n"
               "<section id=\"ch1_2\"><title><p>Часть 1.2</p></title>\n"
               "<table><tr><th>Заголовок</th><th>Header</th></tr><tr><td>%4</td><td align=\"right\">42</td></tr></table>\n"
               "<p>See <a l:href=\"#ch2\">chapter two</a> and <a l:href=\"#missing\">a broken link</a>.<a l:href=\"#n2\" type=\"note\">[2]</a></p>\n"
               "</section>\n"
               "</section>\n"
               "<section id=\"ch2\"><title><p>Глава вторая</p></title>\n"
               "<p>Back to <a l:href=\"#ch1\">chapter one</a>.</p>\n%5"
               "</section>\n"
               "</body>\n"
               "<body name=\"notes\"><title><p>Примечания</p></title>\n"
               "<section id=\"n1\"><title><p>1</p></title><p>%6</p></section>\n"
               "<section id=\"n2\"><title><p>2</p></title><p>Второе примечание.</p></section>\n"
               "</body>\n"
               "<binary id=\"cover.png\" content-type=\"image/png\">%7</binary>\n"
               "<binary id=\"pic.jpg\" content-type=\"image/jpeg\">%8</binary>\n"
               "<binary id=\"pic.bmp\" content-type=\"image/bmp\">%9</binary>\n"
               "<binary id=\"unused.jpg\" content-type=\"image/jpeg\">%8</binary>\n"
               "</FictionBook>\n")
        .arg(kSentence1, kSentence2, kPoemLine, kTableCell, big, kNoteText, cover, jpeg, bmp);
}

QByteArray richFb2(int extraParagraphs = 0)
{
    return richFb2Text(extraParagraphs).toUtf8();
}

QByteArray cp1251Fb2()
{
    QString text = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"windows-1251\"?>\n"
        "<FictionBook xmlns=\"http://www.gribuser.ru/xml/fictionbook/2.0\" xmlns:l=\"http://www.w3.org/1999/xlink\">"
        "<description><title-info><author><first-name>Лев</first-name><last-name>Толстой</last-name></author>"
        "<book-title>Война и мир</book-title><lang>ru</lang></title-info></description>"
        "<body><section><title><p>Том первый</p></title><p>Ну, князь, Генуя и Лукка стали не больше как поместья.</p>"
        "</section></body></FictionBook>");
    QStringEncoder encoder("windows-1251");
    return encoder.encode(text);
}

QByteArray malformedFb2()
{
    return QByteArray(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<FictionBook><description><title-info><book-title>Broken &amp book</book-title></title-info></description>"
        "<body><section><title><p>Chapter &nbsp; one</p></title>"
        "<p>First paragraph with a stray & ampersand and &mdash; dash.</p>"
        "<p>Undeclared <x:tag>prefix</x:tag> and <a xlink:href=\"#nowhere\">link</a>.</p>"
        "<p>Nested <p>paragraph</p> inside.</p>"
        "Loose text in a section."
        "<section><p>Unclosed paragraph <emphasis>with emphasis"
        "</section></body>\x01\x02");
}

struct Pdb {
    QByteArray name;
    QByteArray type;
    QList<QByteArray> records;
};

quint32 u32(const QByteArray &data, qsizetype offset)
{
    if (offset + 4 > data.size()) {
        return 0;
    }
    const auto *p = reinterpret_cast<const uchar *>(data.constData() + offset);
    return (quint32(p[0]) << 24) | (quint32(p[1]) << 16) | (quint32(p[2]) << 8) | quint32(p[3]);
}

quint16 u16(const QByteArray &data, qsizetype offset)
{
    if (offset + 2 > data.size()) {
        return 0;
    }
    const auto *p = reinterpret_cast<const uchar *>(data.constData() + offset);
    return quint16((p[0] << 8) | p[1]);
}

Pdb readPdb(const QByteArray &data)
{
    Pdb pdb;
    pdb.name = data.left(32);
    pdb.type = data.mid(60, 8);
    const int count = u16(data, 76);
    QList<quint32> offsets;
    for (int i = 0; i < count; ++i) {
        offsets << u32(data, 78 + 8 * i);
    }
    for (int i = 0; i < count; ++i) {
        const quint32 end = i + 1 < count ? offsets.at(i + 1) : quint32(data.size());
        pdb.records << data.mid(offsets.at(i), end - offsets.at(i));
    }
    return pdb;
}

// Text of a MOBI/KF8 book: text records without trailing entries, decompressed.
QByteArray mobiText(const Pdb &pdb)
{
    const QByteArray &r0 = pdb.records.value(0);
    const int compression = u16(r0, 0);
    const int lastText = u16(r0, 8);
    const quint32 extraFlags = u32(r0, 240);
    QByteArray text;
    for (int i = 1; i <= lastText && i < pdb.records.size(); ++i) {
        QByteArray record = pdb.records.at(i);
        quint32 flags = extraFlags >> 1;
        while (flags) {
            if (flags & 1) {
                int consumed = 0;
                const quint64 size = Mobi::decint(record.right(4), false, &consumed);
                record.chop(qsizetype(size));
            }
            flags >>= 1;
        }
        if (extraFlags & 1) {
            const int size = (uchar(record.at(record.size() - 1)) & 3) + 1;
            record.chop(size);
        }
        text += compression == 2 ? Mobi::palmdocDecompress(record) : record;
    }
    return text;
}

QString findTool(const char *name)
{
    return QStandardPaths::findExecutable(QString::fromLatin1(name));
}

bool runTool(const QString &program, const QStringList &arguments, QString *output, int timeoutMs = 180000)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, arguments);
    if (!process.waitForStarted(10000) || !process.waitForFinished(timeoutMs)) {
        process.kill();
        return false;
    }
    if (output) {
        *output = QString::fromUtf8(process.readAll());
    }
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

bool writeBytes(const QString &path, const QByteArray &data)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QByteArray readBytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// All ids of an XHTML document.
QSet<QString> documentIds(const QByteArray &xhtml)
{
    QSet<QString> ids;
    QXmlStreamReader reader(xhtml);
    while (!reader.atEnd()) {
        if (reader.readNext() == QXmlStreamReader::StartElement && reader.attributes().hasAttribute(QStringLiteral("id"))) {
            ids.insert(reader.attributes().value(QStringLiteral("id")).toString());
        }
    }
    return ids;
}

} // namespace

class TestConverter : public QObject {
    Q_OBJECT

private slots:
    void palmdoc_roundTrip();
    void vwi_encoding();
    void fb2Model_structure();
    void fb2Model_cp1251();
    void fb2Model_malformed();
    void fb2Model_splitsLongChapters();
    void epub_structure();
    void epub_readBack();
    void kepub_markup();
    void kepub_structure();
    void azw3_structure();
    void azw3_bigParagraphs();
    void azw3_fromEpub();
    void azw3_fromForeignEpub();
    void mobi_structure();
    void exportBook_builtin();
    void calibre_readsOutputs();
    void typography_notes_authorSort();
    void epub_obfuscatedFonts();
    void hyphenation();
    void epub_cleanup();
    void kindle_pageList_contents();
    void apnx();
    void realBooks();
};

void TestConverter::palmdoc_roundTrip()
{
    const QList<QByteArray> samples{
        QByteArray("abc\x03\x04\x05\x06ms"), QByteArray("a b c \xfe" "d "), QByteArray("0123456789axyz2bxyz2cdfgfo9iuyerh"),
        QByteArray("0123456789asd0123456789asd|yyzzxxffhhjjkk"),
        QStringLiteral("Съешь же ещё этих мягких французских булок, да выпей чаю. ").repeated(60).toUtf8().left(4096),
        QByteArray(4096, 'a'), QByteArray()};
    for (const QByteArray &sample : samples) {
        const QByteArray compressed = Mobi::palmdocCompress(sample);
        QCOMPARE(Mobi::palmdocDecompress(compressed), sample);
    }
    const QByteArray text = samples.at(4);
    QVERIFY(Mobi::palmdocCompress(text).size() < text.size() / 2);
}

void TestConverter::vwi_encoding()
{
    QCOMPARE(Mobi::encint(0x11111), QByteArray("\x04\x22\x91"));
    QCOMPARE(Mobi::encint(0x11111, false), QByteArray("\x84\x22\x11"));
    for (quint64 value : {0ull, 1ull, 127ull, 128ull, 300ull, 70000ull, 0xffffffffull}) {
        for (bool forward : {true, false}) {
            int consumed = 0;
            const QByteArray raw = Mobi::encint(value, forward);
            QCOMPARE(Mobi::decint(raw, forward, &consumed), value);
            QCOMPARE(consumed, int(raw.size()));
        }
    }
    QCOMPARE(Mobi::toBase(0, 32, 4), QStringLiteral("0000"));
    QCOMPARE(Mobi::toBase(1000000, 32), QStringLiteral("UGI0"));
    QCOMPARE(Mobi::encodeTrailingData(QByteArray()), QByteArray("\x81"));
    // A record cut inside a two-byte character carries the missing byte as overlap.
    QByteArray text(4095, 'a');
    text += QStringLiteral("я").toUtf8() + QByteArray("tail");
    const QList<Mobi::TextRecord> records = Mobi::splitTextRecords(text);
    QCOMPARE(records.size(), 2);
    QCOMPARE(records.at(0).data.size(), 4096);
    QCOMPARE(records.at(0).overlap.size(), 1);
}

void TestConverter::fb2Model_structure()
{
    Ebook::Book book;
    QString error;
    QVERIFY2(Fb2ToEbook::convert(richFb2(), &book, &error), qPrintable(error));
    QVERIFY2(error.isEmpty(), qPrintable(error));
    const Ebook::Metadata &meta = book.metadata;
    QCOMPARE(meta.title, QStringLiteral("Зимнее утро & другое"));
    QCOMPARE(meta.authors, (QStringList{QStringLiteral("Александр Сергеевич Пушкин"), QStringLiteral("Co-Author")}));
    QCOMPARE(meta.language, QStringLiteral("ru"));
    QCOMPARE(meta.series, QStringLiteral("Стихи"));
    QCOMPARE(meta.seriesIndex, QStringLiteral("3"));
    QCOMPARE(meta.subjects, (QStringList{QStringLiteral("sf"), QStringLiteral("adventure")}));
    QCOMPARE(meta.identifier, QStringLiteral("test-book-0001"));
    QCOMPARE(meta.date, QStringLiteral("1829-01-01"));
    QCOMPARE(meta.isbn, QStringLiteral("978-5-00000-000-0"));
    QVERIFY(meta.annotation.contains(QStringLiteral("Аннотация книги.")));

    // cover page, title page, chapter 1, chapter 2, notes
    QVERIFY(book.documents.size() >= 5);
    QVERIFY(book.documents.first().isCoverPage);
    QVERIFY(!book.coverImageHref.isEmpty());
    QVERIFY(book.image(book.coverImageHref));
    QCOMPARE(book.image(book.coverImageHref)->mimeType, QStringLiteral("image/png"));
    // images: cover (png), jpeg, bmp → jpeg; the unused binary is not included
    QCOMPARE(book.images.size(), 3);
    for (const Ebook::Image &image : book.images) {
        QVERIFY(image.mimeType == QLatin1String("image/png") || image.mimeType == QLatin1String("image/jpeg"));
        QVERIFY(!image.data.isEmpty());
    }

    // TOC: Глава первая (Часть 1.1, Часть 1.2), Глава вторая, Примечания
    QCOMPARE(book.toc.size(), 3);
    QCOMPARE(book.toc.at(0).title, QStringLiteral("Глава первая"));
    QCOMPARE(book.toc.at(0).children.size(), 2);
    QCOMPARE(book.toc.at(0).children.at(1).title, QStringLiteral("Часть 1.2"));
    QCOMPARE(book.toc.at(1).title, QStringLiteral("Глава вторая"));
    QCOMPARE(book.toc.at(2).title, QStringLiteral("Примечания"));
    for (const Ebook::TocEntry &entry : book.toc) {
        QVERIFY(book.documentIndex(entry.href.section(QLatin1Char('#'), 0, 0)) >= 0);
    }

    // The note reference points into the notes document and back.
    QString all;
    for (const Ebook::Document &document : book.documents) {
        all += Ebook::serialized(document.html);
    }
    QVERIFY(all.contains(QStringLiteral("class=\"noteref\"")));
    QVERIFY(all.contains(QRegularExpression(QStringLiteral("href=\"notes\\d+\\.xhtml#n1\""))));
    QVERIFY(all.contains(QRegularExpression(QStringLiteral("href=\"text\\d+\\.xhtml#nref\\d+\""))));
    QVERIFY(all.contains(QStringLiteral("href=\"https://example.org/?a=1&amp;b=2\"")));
    QVERIFY(!all.contains(QStringLiteral("fb2-target")));
    QVERIFY(all.contains(QStringLiteral("<table>")));
    QVERIFY(all.contains(QStringLiteral("<em>курсив</em>")));
    QVERIFY(all.contains(QStringLiteral("<del>")));
    QVERIFY(all.contains(QStringLiteral("<sub>2</sub>")));
    QVERIFY(all.contains(QStringLiteral("class=\"poem\"")));
    QVERIFY(all.contains(QStringLiteral("class=\"epigraph\"")));
    QVERIFY(all.contains(kSentence1));
}

void TestConverter::fb2Model_cp1251()
{
    Ebook::Book book;
    QString error;
    QVERIFY2(Fb2ToEbook::convert(cp1251Fb2(), &book, &error), qPrintable(error));
    QCOMPARE(book.metadata.title, QStringLiteral("Война и мир"));
    QCOMPARE(book.metadata.authors, QStringList{QStringLiteral("Лев Толстой")});
    QString all;
    for (const Ebook::Document &document : book.documents) {
        all += Ebook::serialized(document.html);
    }
    QVERIFY(all.contains(QStringLiteral("Генуя и Лукка")));

    // UTF-16 with BOM
    QByteArray utf16("\xFF\xFE");
    const QString text = QString::fromUtf8(richFb2()).replace(QStringLiteral("encoding=\"UTF-8\""), QStringLiteral("encoding=\"UTF-16\""));
    utf16.append(reinterpret_cast<const char *>(text.utf16()), text.size() * 2);
    QVERIFY(Fb2ToEbook::convert(utf16, &book, &error));
    QCOMPARE(book.metadata.title, QStringLiteral("Зимнее утро & другое"));
}

void TestConverter::fb2Model_malformed()
{
    Ebook::Book book;
    QString error;
    QVERIFY(Fb2ToEbook::convert(malformedFb2(), &book, &error));
    QVERIFY(!book.documents.isEmpty());
    QString all;
    for (const Ebook::Document &document : book.documents) {
        all += Ebook::serialized(document.html);
    }
    QVERIFY(all.contains(QStringLiteral("stray &amp; ampersand")));
    QVERIFY(all.contains(QStringLiteral("Loose text")));
    QVERIFY(all.contains(QStringLiteral("prefix")));
    // Every output stays well-formed and convertible.
    QVERIFY(!EpubWriter::write(book, &error).isEmpty());
    QVERIFY(!Kf8Writer::write(book, &error).isEmpty());

    // Garbage and truncated input never crash.
    QVERIFY(!Fb2ToEbook::convert(QByteArray("not xml at all"), &book, &error));
    QVERIFY(!Fb2ToEbook::convert(QByteArray(), &book, &error));
    const QByteArray rich = richFb2();
    const qsizetype textEnd = rich.indexOf("<binary");
    for (qsizetype cut = 0; cut < textEnd + 200; cut += 41) {
        if (Fb2ToEbook::convert(rich.left(cut), &book, &error)) {
            QVERIFY(!EpubWriter::write(book, &error).isEmpty());
            QVERIFY(!Kf8Writer::write(book, &error).isEmpty());
            QVERIFY(!Mobi6Writer::write(book, &error).isEmpty());
        }
    }
    // Random corruption (fixed seed): never crashes, output stays well-formed.
    QRandomGenerator random(20261108);
    const QByteArray text = rich.left(textEnd) + "</FictionBook>";
    for (int round = 0; round < 150; ++round) {
        QByteArray damaged = text;
        for (int k = 0; k < 8; ++k) {
            const int pos = random.bounded(int(damaged.size()));
            switch (random.bounded(3)) {
            case 0: damaged[pos] = char(random.bounded(256)); break;
            case 1: damaged.remove(pos, random.bounded(40)); break;
            default: damaged.insert(pos, QByteArray("<>&\"/").at(random.bounded(5)));
            }
        }
        if (!Fb2ToEbook::convert(damaged, &book, &error)) {
            continue;
        }
        const QByteArray epub = EpubWriter::write(book, &error);
        QVERIFY(!epub.isEmpty());
        ZipReader zip;
        QVERIFY(zip.openData(epub, &error));
        for (const QString &name : zip.entryNames()) {
            if (name.endsWith(QLatin1String(".xhtml")) || name.endsWith(QLatin1String(".opf"))) {
                QXmlStreamReader reader(zip.read(name, &error));
                while (!reader.atEnd()) {
                    reader.readNext();
                }
                QVERIFY2(!reader.hasError(), qPrintable(name + QStringLiteral(": ") + reader.errorString()));
            }
        }
        QVERIFY(!Kf8Writer::write(book, &error).isEmpty());
        QVERIFY(!Mobi6Writer::write(book, &error).isEmpty());
    }
}

void TestConverter::fb2Model_splitsLongChapters()
{
    Ebook::Book book;
    QString error;
    QVERIFY(Fb2ToEbook::convert(richFb2(3000), &book, &error));
    int chapterTwoDocs = 0;
    for (const Ebook::Document &document : book.documents) {
        const QString xhtml = Ebook::serialized(document.html);
        QVERIFY2(xhtml.toUtf8().size() < 400 * 1024, qPrintable(document.href));
        if (xhtml.contains(QStringLiteral("Paragraph "))) {
            ++chapterTwoDocs;
        }
    }
    QVERIFY(chapterTwoDocs >= 3);
}

void TestConverter::epub_structure()
{
    Ebook::Book book;
    QString error;
    QVERIFY(Fb2ToEbook::convert(richFb2(), &book, &error));
    const QByteArray epub = EpubWriter::write(book, &error);
    QVERIFY2(!epub.isEmpty(), qPrintable(error));

    ZipReader zip;
    QVERIFY(zip.openData(epub, &error));
    QVERIFY(!zip.entries().isEmpty());
    const ZipEntry &first = zip.entries().first();
    QCOMPARE(first.name, QStringLiteral("mimetype"));
    QCOMPARE(first.method, quint16(0));
    QCOMPARE(epub.mid(30, 8), QByteArray("mimetype"));  // first local header, no extra field
    QCOMPARE(zip.read(first, &error), QByteArray("application/epub+zip"));
    QVERIFY(zip.findEntry(QStringLiteral("META-INF/container.xml")));
    const QByteArray opf = zip.read(QStringLiteral("OEBPS/content.opf"), &error);
    QVERIFY(!opf.isEmpty());

    // Every XML member is well-formed; collect manifest hrefs.
    QStringList manifest;
    QString coverItem;
    bool hasSeries = false;
    bool hasCollection = false;
    {
        QXmlStreamReader reader(opf);
        while (!reader.atEnd()) {
            if (reader.readNext() != QXmlStreamReader::StartElement) {
                continue;
            }
            const auto attributes = reader.attributes();
            if (reader.name() == QLatin1String("item")) {
                manifest << attributes.value(QStringLiteral("href")).toString();
                if (attributes.value(QStringLiteral("properties")).contains(QLatin1String("cover-image"))) {
                    coverItem = attributes.value(QStringLiteral("href")).toString();
                }
            } else if (reader.name() == QLatin1String("meta")) {
                hasSeries = hasSeries || (attributes.value(QStringLiteral("name")) == QLatin1String("calibre:series")
                                          && attributes.value(QStringLiteral("content")) == QStringLiteral("Стихи"));
                hasCollection = hasCollection || attributes.value(QStringLiteral("property")) == QLatin1String("belongs-to-collection");
            }
        }
        QVERIFY2(!reader.hasError(), qPrintable(reader.errorString()));
    }
    QVERIFY(hasSeries);
    QVERIFY(hasCollection);
    QVERIFY(!coverItem.isEmpty());
    QVERIFY(opf.contains("<meta name=\"cover\" content=\"cover-image\"/>"));
    QVERIFY(opf.contains("<meta name=\"calibre:series_index\" content=\"3\"/>"));
    QVERIFY(opf.contains("properties=\"nav\""));
    QVERIFY(opf.contains("application/x-dtbncx+xml"));
    QVERIFY(opf.contains("<reference type=\"cover\""));

    QHash<QString, QSet<QString>> idsByFile;
    QHash<QString, QByteArray> xhtmlFiles;
    for (const QString &href : manifest) {
        const QString path = QStringLiteral("OEBPS/") + href;
        QVERIFY2(zip.findEntry(path), qPrintable(path));
        if (href.endsWith(QLatin1String(".xhtml")) || href.endsWith(QLatin1String(".ncx"))) {
            const QByteArray data = zip.read(path, &error);
            QXmlStreamReader reader(data);
            while (!reader.atEnd()) {
                reader.readNext();
            }
            QVERIFY2(!reader.hasError(), qPrintable(href + QStringLiteral(": ") + reader.errorString()));
            idsByFile.insert(href, documentIds(data));
            xhtmlFiles.insert(href, data);
        }
    }
    // All internal links (a/@href, img/@src, nav/ncx targets) resolve.
    static const QRegularExpression linkRe(QStringLiteral("(?:href|src)=\"([^\"]+)\""));
    int checked = 0;
    for (auto it = xhtmlFiles.constBegin(); it != xhtmlFiles.constEnd(); ++it) {
        QRegularExpressionMatchIterator links = linkRe.globalMatch(QString::fromUtf8(it.value()));
        while (links.hasNext()) {
            const QString link = links.next().captured(1);
            if (link.startsWith(QLatin1String("http")) || link.endsWith(QLatin1String(".css"))) {
                continue;
            }
            const QString target = Ebook::resolveHref(it.key(), QString(link).replace(QStringLiteral("&amp;"), QStringLiteral("&")), true);
            const QString path = target.section(QLatin1Char('#'), 0, 0);
            const QString fragment = target.contains(QLatin1Char('#')) ? target.section(QLatin1Char('#'), 1) : QString();
            QVERIFY2(zip.findEntry(QStringLiteral("OEBPS/") + path), qPrintable(it.key() + QStringLiteral(" → ") + link));
            if (!fragment.isEmpty()) {
                QVERIFY2(idsByFile.value(path).contains(fragment), qPrintable(it.key() + QStringLiteral(" → ") + link));
            }
            ++checked;
        }
    }
    QVERIFY(checked > 10);
    // The broken FB2 link became a plain <a> without href.
    bool brokenLinkKept = false;
    for (const QByteArray &data : std::as_const(xhtmlFiles)) {
        brokenLinkKept = brokenLinkKept || data.contains("<a>a broken link</a>");
    }
    QVERIFY(brokenLinkKept);
}

void TestConverter::epub_readBack()
{
    Ebook::Book book;
    QString error;
    QVERIFY(Fb2ToEbook::convert(richFb2(), &book, &error));
    const QByteArray epub = EpubWriter::write(book, &error);
    Ebook::Book back;
    QVERIFY2(EpubReader::read(epub, &back, &error), qPrintable(error));
    QCOMPARE(back.metadata.title, book.metadata.title);
    QCOMPARE(back.metadata.authors, book.metadata.authors);
    QCOMPARE(back.metadata.series, book.metadata.series);
    QCOMPARE(back.metadata.seriesIndex, book.metadata.seriesIndex);
    QCOMPARE(back.metadata.language, book.metadata.language);
    QCOMPARE(back.metadata.identifier, book.metadata.identifier);
    QCOMPARE(back.documents.size(), book.documents.size());
    QCOMPARE(back.coverImageHref, book.coverImageHref);
    QVERIFY(back.documents.first().isCoverPage);
    QCOMPARE(back.images.size(), book.images.size());
    QCOMPARE(back.stylesheets.size(), 1);
    QCOMPARE(back.toc.size(), book.toc.size());
    QCOMPARE(back.toc.at(0).children.size(), 2);
    QCOMPARE(back.toc.at(0).href, book.toc.at(0).href);
}

void TestConverter::kepub_markup()
{
    QString error;
    Ebook::Node html = Ebook::parseXml(
        QStringLiteral("<html><head><title>T</title></head><body>"
                       "<p>One. Two <em>three. Four</em> five.</p>\n"
                       "<p><img src=\"a.jpg\"/> Caption! <a href=\"#n\"><sup>[1]</sup></a></p>"
                       "<svg><text>x</text></svg>"
                       "<div><h2>Head</h2>Loose text 3.14 here.</div>"
                       "</body></html>"),
        &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    EpubWriter::kepubify(&html);
    const Ebook::Node *body = html.find(u"body");
    QVERIFY(body);
    const auto span = [](const char *id, const char *text) {
        return QStringLiteral("<span class=\"koboSpan\" id=\"kobo.%1\">%2</span>").arg(QLatin1String(id), QString::fromUtf8(text));
    };
    const QString expected =
        QStringLiteral("<body><div id=\"book-columns\"><div id=\"book-inner\">")
        + QStringLiteral("<p>") + span("1.1", "One. ") + span("1.2", "Two ") + QStringLiteral("<em>") + span("1.3", "three. ")
        + span("1.4", "Four") + QStringLiteral("</em> ") + span("1.5", "five.") + QStringLiteral("</p>\n")
        + QStringLiteral("<p>") + span("2.1", "<img src=\"a.jpg\"/>") + QStringLiteral(" ") + span("2.2", "Caption! ")
        + QStringLiteral("<a href=\"#n\"><sup>") + span("2.3", "[1]") + QStringLiteral("</sup></a></p>")
        + QStringLiteral("<svg><text>x</text></svg>")
        + QStringLiteral("<div><h2>") + span("3.1", "Head") + QStringLiteral("</h2>") + span("4.1", "Loose text 3.14 here.")
        + QStringLiteral("</div></div></div></body>");
    QCOMPARE(Ebook::serialized(*body, false), expected);
    QVERIFY(Ebook::serialized(*html.find(u"head"), false).contains(QLatin1String("kobostylehacks")));
    // Already kepubified: left as it is.
    const QString once = Ebook::serialized(html, false);
    EpubWriter::kepubify(&html);
    QCOMPARE(Ebook::serialized(html, false), once);
}

void TestConverter::kepub_structure()
{
    QVERIFY(EbookConverter::supportsFormat(QStringLiteral("kepub")));
    QCOMPARE(EbookConverter::fileExtension(QStringLiteral("kepub")), QStringLiteral("kepub.epub"));
    QCOMPARE(EbookConverter::fileExtension(QStringLiteral("epub")), QStringLiteral("epub"));
    QCOMPARE(EbookConverter::fileExtension(QStringLiteral("azw3")), QStringLiteral("azw3"));

    QString error;
    const QByteArray kepub = EbookConverter::convert(richFb2(), QStringLiteral("fb2"), QStringLiteral("kepub"), nullptr, &error);
    QVERIFY2(!kepub.isEmpty(), qPrintable(error));
    const QByteArray epub = EbookConverter::convert(richFb2(), QStringLiteral("fb2"), QStringLiteral("epub"), nullptr, &error);
    QVERIFY2(!epub.isEmpty(), qPrintable(error));

    ZipReader zip;
    QVERIFY(zip.openData(kepub, &error));
    const ZipEntry &first = zip.entries().first();
    QCOMPARE(first.name, QStringLiteral("mimetype"));
    QCOMPARE(first.method, quint16(0));
    QCOMPARE(kepub.mid(30, 8), QByteArray("mimetype"));
    QCOMPARE(zip.read(first, &error), QByteArray("application/epub+zip"));
    ZipReader plain;
    QVERIFY(plain.openData(epub, &error));
    QCOMPARE(zip.entryNames(), plain.entryNames());

    static const QRegularExpression idRe(QStringLiteral("^kobo\\.(\\d+)\\.(\\d+)$"));
    int documents = 0;
    QStringList spannedText;
    for (const QString &name : zip.entryNames()) {
        const QByteArray plainData = plain.read(name, &error);
        const QByteArray data = zip.read(name, &error);
        const bool content = name.endsWith(QLatin1String(".xhtml")) && !name.endsWith(QLatin1String("nav.xhtml"));
        if (!content) {
            if (name != QLatin1String("OEBPS/content.opf")) {  // dcterms:modified may differ
                QCOMPARE(data, plainData);
            }
            continue;
        }
        // The plain EPUB has no Kobo markup.
        QVERIFY(!plainData.contains("koboSpan"));
        QVERIFY(!plainData.contains("book-columns"));
        ++documents;
        QXmlStreamReader reader(data);
        QStringList stack;  // element names; "koboSpan" for Kobo spans
        QSet<QString> ids;
        int bodyDepth = -1;
        int lastParagraph = 0;
        int lastSegment = 0;
        bool sawColumns = false;
        bool sawInner = false;
        while (!reader.atEnd()) {
            const auto token = reader.readNext();
            if (token == QXmlStreamReader::StartElement) {
                const auto attributes = reader.attributes();
                const QString id = attributes.value(QStringLiteral("id")).toString();
                QString element = reader.name().toString();
                if (element == QLatin1String("body")) {
                    bodyDepth = int(stack.size());
                } else if (bodyDepth >= 0 && stack.size() == bodyDepth + 1) {
                    QCOMPARE(id, QStringLiteral("book-columns"));  // the only child of <body>
                    sawColumns = true;
                } else if (bodyDepth >= 0 && stack.size() == bodyDepth + 2) {
                    QCOMPARE(id, QStringLiteral("book-inner"));
                    sawInner = true;
                }
                if (element == QLatin1String("span") && attributes.value(QStringLiteral("class")) == QLatin1String("koboSpan")) {
                    QVERIFY2(!stack.contains(QStringLiteral("koboSpan")), "nested koboSpan");
                    QVERIFY(!ids.contains(id));
                    ids.insert(id);
                    const QRegularExpressionMatch match = idRe.match(id);
                    QVERIFY2(match.hasMatch(), qPrintable(id));
                    const int paragraph = match.captured(1).toInt();
                    const int segment = match.captured(2).toInt();
                    // Paragraphs count from 1 without gaps, segments from 1 within a paragraph.
                    if (paragraph == lastParagraph) {
                        QCOMPARE(segment, lastSegment + 1);
                    } else {
                        QCOMPARE(paragraph, lastParagraph + 1);
                        QCOMPARE(segment, 1);
                    }
                    lastParagraph = paragraph;
                    lastSegment = segment;
                    element = QStringLiteral("koboSpan");
                } else if (element == QLatin1String("img")) {
                    QCOMPARE(stack.last(), QStringLiteral("koboSpan"));
                }
                stack << element;
            } else if (token == QXmlStreamReader::EndElement) {
                stack.removeLast();
            } else if (token == QXmlStreamReader::Characters && !reader.text().trimmed().isEmpty() && bodyDepth >= 0
                       && stack.size() > bodyDepth && !stack.contains(QStringLiteral("svg"))) {
                // Every piece of text in the body is inside a Kobo span.
                QVERIFY2(stack.contains(QStringLiteral("koboSpan")), qPrintable(name + QStringLiteral(": ") + reader.text()));
                spannedText << reader.text().toString();
            }
        }
        QVERIFY2(!reader.hasError(), qPrintable(name + QStringLiteral(": ") + reader.errorString()));
        QVERIFY(sawColumns);
        QVERIFY(sawInner);
        QVERIFY(lastParagraph > 0);
        // Same ids as the plain document plus the Kobo ones: anchors are kept.
        const QSet<QString> plainIds = documentIds(plainData);
        QVERIFY(documentIds(data).contains(plainIds));
    }
    QVERIFY(documents >= 3);
    const QString all = spannedText.join(QString());
    QVERIFY(all.contains(kSentence1Bound));
    QVERIFY(all.contains(kTableCell));
    QVERIFY(all.contains(QStringLiteral("курсив")));

    // EpubWriter without options is the plain EPUB writer.
    Ebook::Book book;
    QVERIFY(Fb2ToEbook::convert(richFb2(), &book, &error));
    EbookConverter::bindShortWords(&book);  // as EbookConverter::convert does
    for (const Ebook::Document &document : std::as_const(book.documents)) {
        const QByteArray xhtml = EpubWriter::documentXhtml(document, book.metadata.language);
        QCOMPARE(plain.read(QStringLiteral("OEBPS/") + document.href, &error), xhtml);
    }

    // Export: ".kepub.epub", converted even from an EPUB and even with an external converter set.
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString source = tmp.filePath(QStringLiteral("source.epub"));
    QVERIFY(writeBytes(source, epub));
    BookRecord record;
    record.format = QStringLiteral("epub");
    record.archivePath = source;
    BookFiles::ExportOptions options;
    options.format = QStringLiteral("kepub");
    options.converterCommand = QStringLiteral("ebook-convert");
    QString finalPath;
    QVERIFY2(BookFiles::exportBook(record, tmp.filePath(QStringLiteral("out/book.epub")), options, &error, &finalPath),
             qPrintable(error));
    QCOMPARE(finalPath, tmp.filePath(QStringLiteral("out/book.kepub.epub")));
    QVERIFY([&] {
        ZipReader exported;
        QString zipError;
        if (!exported.openData(readBytes(finalPath), &zipError)) {
            return false;
        }
        for (const QString &entry : exported.entryNames()) {
            if (exported.read(entry, &zipError).contains("koboSpan")) {
                return true;
            }
        }
        return false;
    }());
}

void TestConverter::azw3_structure()
{
    Ebook::Book book;
    QString error;
    QVERIFY(Fb2ToEbook::convert(richFb2(), &book, &error));
    const QByteArray azw3 = Kf8Writer::write(book, &error);
    QVERIFY2(!azw3.isEmpty(), qPrintable(error));

    const Pdb pdb = readPdb(azw3);
    QCOMPARE(pdb.type, QByteArray("BOOKMOBI"));
    QVERIFY(pdb.records.size() > 10);
    QCOMPARE(int(u16(azw3, 76)), int(pdb.records.size()));
    const QByteArray &r0 = pdb.records.first();
    QCOMPARE(r0.mid(16, 4), QByteArray("MOBI"));
    QCOMPARE(u32(r0, 20), 264u);    // header length
    QCOMPARE(u32(r0, 36), 8u);      // file version: KF8
    QCOMPARE(u32(r0, 28), 65001u);  // UTF-8
    QCOMPARE(u32(r0, 92), 25u);     // Russian
    QCOMPARE(r0.mid(280, 4), QByteArray("EXTH"));
    const QByteArray title = r0.mid(u32(r0, 84), u32(r0, 88));
    QCOMPARE(QString::fromUtf8(title), book.metadata.title);

    // EXTH: authors, title, language, cover offset
    QStringList authors;
    QString exthTitle;
    QString language;
    bool hasCover = false;
    const quint32 exthCount = u32(r0, 288);
    qsizetype pos = 292;
    for (quint32 i = 0; i < exthCount; ++i) {
        const quint32 type = u32(r0, pos);
        const quint32 size = u32(r0, pos + 4);
        const QByteArray data = r0.mid(pos + 8, size - 8);
        if (type == 100) {
            authors << QString::fromUtf8(data);
        } else if (type == 503) {
            exthTitle = QString::fromUtf8(data);
        } else if (type == 524) {
            language = QString::fromUtf8(data);
        } else if (type == 201) {
            hasCover = true;
            const quint32 firstResource = u32(r0, 108);
            const QByteArray cover = pdb.records.value(int(firstResource + u32(data, 0)));
            QVERIFY(cover.startsWith("\x89PNG"));
        }
        pos += size;
    }
    QCOMPARE(authors, book.metadata.authors);
    QCOMPARE(exthTitle, book.metadata.title);
    QCOMPARE(language, QStringLiteral("ru"));
    QVERIFY(hasCover);

    // Indices and FDST are where the header says.
    for (const qsizetype offset : {248, 252, 244, 260}) {  // chunk, skel, ncx, guide
        const quint32 index = u32(r0, offset);
        QVERIFY2(index != 0xffffffff, qPrintable(QString::number(offset)));
        QCOMPARE(pdb.records.value(int(index)).left(4), QByteArray("INDX"));
    }
    const QByteArray fdst = pdb.records.value(int(u32(r0, 192)));
    QCOMPARE(fdst.left(4), QByteArray("FDST"));
    const quint32 flowCount = u32(fdst, 8);
    QCOMPARE(flowCount, u32(r0, 196));
    QCOMPARE(flowCount, 3u);  // text, stylesheet, inline TOC style
    QCOMPARE(pdb.records.value(int(u32(r0, 200))).left(4), QByteArray("FCIS"));
    QCOMPARE(pdb.records.value(int(u32(r0, 208))).left(4), QByteArray("FLIS"));
    QCOMPARE(pdb.records.last(), QByteArray("\xe9\x8e\r\n"));
    QCOMPARE(u32(r0, 240), 3u);  // multibyte + TBS trailing entries

    // The decompressed text matches the header length and holds the book.
    const QByteArray text = mobiText(pdb);
    QCOMPARE(quint32(text.size()), u32(r0, 4));
    const quint32 textFlowEnd = u32(fdst, 16);
    const QByteArray html = text.left(textFlowEnd);
    QVERIFY(html.contains(kSentence1.toUtf8()));
    QVERIFY(html.contains(kNoteText.toUtf8()));
    QVERIFY(html.contains(kPoemLine.toUtf8()));
    QVERIFY(html.contains("kindle:embed:"));
    QVERIFY(html.contains("kindle:pos:fid:"));
    QVERIFY(html.contains("kindle:flow:0001?mime=text/css"));
    QVERIFY(!html.contains("fb2-target"));
    QVERIFY(text.mid(textFlowEnd).contains("text-indent"));
}

void TestConverter::azw3_bigParagraphs()
{
    // Paragraphs and chapters larger than the 8 KiB chunk size exercise the skeleton/chunk code.
    QString huge;
    for (int i = 0; i < 3000; ++i) {
        huge += QStringLiteral("слово%1 ").arg(i);
    }
    QString fb2 = richFb2Text(800);
    fb2.replace(kSentence2, kSentence2 + huge + QStringLiteral("<emphasis>") + huge + QStringLiteral("</emphasis>") + huge);
    Ebook::Book book;
    QString error;
    QVERIFY(Fb2ToEbook::convert(fb2.toUtf8(), &book, &error));
    const QByteArray azw3 = Kf8Writer::write(book, &error);
    QVERIFY2(!azw3.isEmpty(), qPrintable(error));
    const Pdb pdb = readPdb(azw3);
    const QByteArray text = mobiText(pdb);
    QCOMPARE(quint32(text.size()), u32(pdb.records.first(), 4));
    QVERIFY(text.contains("AmznBigTextBlock"));
    QVERIFY(text.contains(QStringLiteral("слово2999 ").toUtf8()));
    // Uncompressed output has the same text.
    Kf8Writer::Options options;
    options.compress = false;
    const QByteArray plain = Kf8Writer::write(book, &error, options);
    const Pdb plainPdb = readPdb(plain);
    QCOMPARE(u16(plainPdb.records.first(), 0), quint16(1));
    QCOMPARE(mobiText(plainPdb).size(), text.size());
}

void TestConverter::azw3_fromEpub()
{
    Ebook::Book book;
    QString error;
    QVERIFY(Fb2ToEbook::convert(richFb2(), &book, &error));
    const QByteArray epub = EpubWriter::write(book, &error);
    const QByteArray azw3 = EbookConverter::convert(epub, QStringLiteral("epub"), QStringLiteral("azw3"), nullptr, &error);
    QVERIFY2(!azw3.isEmpty(), qPrintable(error));
    const Pdb pdb = readPdb(azw3);
    QCOMPARE(pdb.type, QByteArray("BOOKMOBI"));
    // Kindle output is hyphenated (soft hyphens), the text is the same without them.
    const QByteArray hyphenated = mobiText(pdb);
    QVERIFY(hyphenated.contains("\xC2\xAD"));
    const QByteArray text = QByteArray(hyphenated).replace("\xC2\xAD", "");
    QVERIFY(text.contains(kSentence1Bound.toUtf8()));
    QVERIFY(text.contains(kTableCell.toUtf8()));
}

void TestConverter::azw3_fromForeignEpub()
{
    // An EPUB 2 laid out like most real ones: sub-folders, SVG cover page, HTML entities,
    // CSS with url(), an NCX table of contents.
    const QByteArray png = imageBytes("PNG", 30, 30, QColor(10, 120, 200));
    const QByteArray jpeg = imageBytes("JPEG", 60, 80, QColor(200, 120, 10));
    QList<ZipWriter::Entry> entries{
        {QStringLiteral("mimetype"), "application/epub+zip", true},
        {QStringLiteral("META-INF/container.xml"),
         "<?xml version=\"1.0\"?><container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
         "<rootfiles><rootfile full-path=\"OPS/package.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>",
         false},
        {QStringLiteral("OPS/package.opf"),
         QStringLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"2.0\" unique-identifier=\"uid\">"
                        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:opf=\"http://www.idpf.org/2007/opf\">"
                        "<dc:title>Чужая книга</dc:title><dc:creator opf:role=\"aut\">Иван Петров</dc:creator>"
                        "<dc:creator opf:role=\"ill\">Illustrator</dc:creator><dc:language>ru</dc:language>"
                        "<dc:identifier id=\"uid\">urn:uuid:12345678-1234-1234-1234-123456789abc</dc:identifier>"
                        "<meta name=\"cover\" content=\"cover-img\"/><meta name=\"calibre:series\" content=\"Цикл\"/>"
                        "<meta name=\"calibre:series_index\" content=\"2.0\"/></metadata><manifest>"
                        "<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>"
                        "<item id=\"cover\" href=\"Text/cover.xhtml\" media-type=\"application/xhtml+xml\"/>"
                        "<item id=\"ch1\" href=\"Text/ch%201.xhtml\" media-type=\"application/xhtml+xml\"/>"
                        "<item id=\"ch2\" href=\"Text/ch2.xhtml\" media-type=\"application/xhtml+xml\"/>"
                        "<item id=\"css\" href=\"Styles/style.css\" media-type=\"text/css\"/>"
                        "<item id=\"cover-img\" href=\"Images/cover.jpg\" media-type=\"image/jpeg\"/>"
                        "<item id=\"pic\" href=\"Images/pic.png\" media-type=\"image/png\"/>"
                        "</manifest><spine toc=\"ncx\"><itemref idref=\"cover\"/><itemref idref=\"ch1\"/><itemref idref=\"ch2\"/></spine>"
                        "<guide><reference type=\"cover\" href=\"Text/cover.xhtml\" title=\"Cover\"/></guide></package>")
             .toUtf8(),
         false},
        {QStringLiteral("OPS/toc.ncx"),
         QStringLiteral("<?xml version=\"1.0\"?><ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\"><navMap>"
                        "<navPoint id=\"a\"><navLabel><text>Первая</text></navLabel><content src=\"Text/ch%201.xhtml\"/>"
                        "<navPoint id=\"b\"><navLabel><text>Раздел</text></navLabel><content src=\"Text/ch%201.xhtml#part\"/></navPoint></navPoint>"
                        "<navPoint id=\"c\"><navLabel><text>Вторая</text></navLabel><content src=\"Text/ch2.xhtml#sec\"/></navPoint>"
                        "</navMap></ncx>")
             .toUtf8(),
         false},
        {QStringLiteral("OPS/Text/cover.xhtml"),
         "<?xml version=\"1.0\" encoding=\"utf-8\"?><html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>Cover</title></head>"
         "<body><svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" viewBox=\"0 0 60 80\">"
         "<image width=\"60\" height=\"80\" xlink:href=\"../Images/cover.jpg\"/></svg></body></html>",
         false},
        {QStringLiteral("OPS/Text/ch 1.xhtml"),
         QStringLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?><!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.1//EN\" "
                        "\"http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd\"><html xmlns=\"http://www.w3.org/1999/xhtml\">"
                        "<head><title>Ch1</title><link href=\"../Styles/style.css\" rel=\"stylesheet\" type=\"text/css\"/>"
                        "<style type=\"text/css\">p.x { color: red; }</style><script type=\"text/javascript\"></script></head>"
                        "<body><h1>Первая&nbsp;глава</h1><p class=\"x\">%1 &mdash; <b>bold</b> <img src=\"../Images/pic.png\" alt=\"\"/></p>"
                        "<h2 id=\"part\">Раздел</h2><p>Go to <a href=\"ch2.xhtml#sec\">the second chapter</a>.</p>"
                        "<table><tr><td>%2</td></tr></table></body></html>")
             .arg(kSentence1, kTableCell)
             .toUtf8(),
         false},
        {QStringLiteral("OPS/Text/ch2.xhtml"),
         QStringLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?><html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>Ch2</title>"
                        "<link href=\"../Styles/style.css\" rel=\"stylesheet\" type=\"text/css\"/></head><body>"
                        "<h1 id=\"sec\">Вторая</h1><p>%1 <a href=\"ch%201.xhtml#part\">back</a></p></body></html>")
             .arg(kSentence2)
             .toUtf8(),
         false},
        {QStringLiteral("OPS/Styles/style.css"), "body { background: url(../Images/pic.png); } p { text-indent: 1em; }", false},
        {QStringLiteral("OPS/Images/cover.jpg"), jpeg, false},
        {QStringLiteral("OPS/Images/pic.png"), png, false},
    };
    QString error;
    const QByteArray epub = ZipWriter::archive(entries, &error);
    QVERIFY2(!epub.isEmpty(), qPrintable(error));

    Ebook::Book book;
    QVERIFY2(EpubReader::read(epub, &book, &error), qPrintable(error));
    QCOMPARE(book.metadata.title, QStringLiteral("Чужая книга"));
    QCOMPARE(book.metadata.authors, QStringList{QStringLiteral("Иван Петров")});
    QCOMPARE(book.metadata.series, QStringLiteral("Цикл"));
    QCOMPARE(book.metadata.seriesIndex, QStringLiteral("2"));
    QCOMPARE(book.documents.size(), 3);
    QCOMPARE(book.documents.at(1).href, QStringLiteral("Text/ch 1.xhtml"));
    QCOMPARE(book.coverImageHref, QStringLiteral("Images/cover.jpg"));
    QVERIFY(book.documents.first().isCoverPage);
    QCOMPARE(book.toc.size(), 2);
    QCOMPARE(book.toc.at(0).children.size(), 1);
    QCOMPARE(book.toc.at(0).children.at(0).href, QStringLiteral("Text/ch 1.xhtml#part"));

    for (const QString &format : {QStringLiteral("azw3"), QStringLiteral("mobi")}) {
        const QByteArray out = EbookConverter::write(book, format, &error);
        QVERIFY2(!out.isEmpty(), qPrintable(error));
        const Pdb pdb = readPdb(out);
        const QByteArray text = mobiText(pdb);
        QVERIFY(text.contains(kSentence1.toUtf8()));
        QVERIFY(text.contains(kSentence2.toUtf8()));
        QVERIFY(text.contains(QStringLiteral("Первая\u00A0глава").toUtf8()));
        QVERIFY(!text.contains("<script"));
        if (format == QLatin1String("azw3")) {
            QVERIFY(text.contains("url(kindle:embed:"));  // CSS image reference
            QVERIFY(text.contains("kindle:flow:0002?mime=text/css"));  // the inline <style>
        } else {
            QVERIFY(text.contains("filepos="));
        }
    }
    QVERIFY(!EpubReader::read(QByteArray("not a zip"), &book, &error));
    QVERIFY(!EpubReader::read(QByteArray(), &book, &error));
}

void TestConverter::mobi_structure()
{
    Ebook::Book book;
    QString error;
    QVERIFY(Fb2ToEbook::convert(richFb2(), &book, &error));
    const QByteArray mobi = Mobi6Writer::write(book, &error);
    if (mobi.isEmpty()) {
        QSKIP("MOBI 6 output is not available");
    }
    const Pdb pdb = readPdb(mobi);
    QCOMPARE(pdb.type, QByteArray("BOOKMOBI"));
    const QByteArray &r0 = pdb.records.first();
    QCOMPARE(r0.mid(16, 4), QByteArray("MOBI"));
    QCOMPARE(u32(r0, 36), 6u);
    QCOMPARE(r0.mid(16 + u32(r0, 20), 4), QByteArray("EXTH"));
    const QByteArray text = mobiText(pdb);
    QCOMPARE(quint32(text.size()), u32(r0, 4));
    QVERIFY(text.contains(kSentence1.toUtf8()));
    QVERIFY(text.contains("filepos="));
    QVERIFY(text.contains("recindex="));
    QVERIFY(text.contains("<mbp:pagebreak"));
}

void TestConverter::exportBook_builtin()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString source = tmp.filePath(QStringLiteral("book.fb2"));
    QVERIFY(writeBytes(source, richFb2()));
    BookRecord record;
    record.format = QStringLiteral("fb2");
    record.archivePath = source;
    record.title = QStringLiteral("Corrected Title");
    record.authors = QStringList{QStringLiteral("Corrected Author")};
    record.author = record.authors.join(QStringLiteral(", "));
    record.series = QStringLiteral("Corrected Series");
    record.seriesNumber = 7;
    record.language = QStringLiteral("ru");

    QVERIFY(BookFiles::converterAvailable(QStringLiteral("builtin")));
    QVERIFY(BookFiles::converterAvailable(QString()));
    for (const QString &format : {QStringLiteral("epub"), QStringLiteral("azw3")}) {
        BookFiles::ExportOptions options;
        options.format = format;
        options.converterCommand = QStringLiteral("builtin");
        options.writeMetadata = true;
        QString error;
        QString finalPath;
        QElapsedTimer timer;
        timer.start();
        QVERIFY2(BookFiles::exportBook(record, tmp.filePath(QStringLiteral("out/book.fb2")), options, &error, &finalPath),
                 qPrintable(error));
        QVERIFY2(timer.elapsed() < 2000, "native conversion should take milliseconds");
        QCOMPARE(finalPath, tmp.filePath(QStringLiteral("out/book.") + format));
        const QByteArray data = readBytes(finalPath);
        if (format == QLatin1String("epub")) {
            Ebook::Book back;
            QVERIFY(EpubReader::read(data, &back, &error));
            QCOMPARE(back.metadata.title, record.title);
            QCOMPARE(back.metadata.authors, record.authors);
            QCOMPARE(back.metadata.series, record.series);
            QCOMPARE(back.metadata.seriesIndex, QStringLiteral("7"));
        } else {
            const Pdb pdb = readPdb(data);
            QCOMPARE(pdb.type, QByteArray("BOOKMOBI"));
            const QByteArray &r0 = pdb.records.first();
            QCOMPARE(QString::fromUtf8(r0.mid(u32(r0, 84), u32(r0, 88))), record.title);
        }
    }
    // An EPUB book exported as EPUB is still a plain copy.
    Ebook::Book book;
    QString error;
    QVERIFY(Fb2ToEbook::convert(richFb2(), &book, &error));
    const QByteArray epub = EpubWriter::write(book, &error);
    const QString epubSource = tmp.filePath(QStringLiteral("source.epub"));
    QVERIFY(writeBytes(epubSource, epub));
    BookRecord epubRecord = record;
    epubRecord.format = QStringLiteral("epub");
    epubRecord.archivePath = epubSource;
    BookFiles::ExportOptions options;
    options.format = QStringLiteral("epub");
    options.converterCommand = QStringLiteral("builtin");
    options.writeMetadata = true;
    QString finalPath;
    QVERIFY(BookFiles::exportBook(epubRecord, tmp.filePath(QStringLiteral("copy/x.epub")), options, &error, &finalPath));
    QCOMPARE(readBytes(finalPath), epub);
    // EPUB → AZW3 natively.
    options.format = QStringLiteral("azw3");
    QVERIFY2(BookFiles::exportBook(epubRecord, tmp.filePath(QStringLiteral("copy/x.epub")), options, &error, &finalPath),
             qPrintable(error));
    QVERIFY(finalPath.endsWith(QLatin1String(".azw3")));
    QCOMPARE(readPdb(readBytes(finalPath)).type, QByteArray("BOOKMOBI"));
}

void TestConverter::calibre_readsOutputs()
{
    const QString ebookMeta = findTool("ebook-meta");
    const QString ebookConvert = findTool("ebook-convert");
    if (ebookMeta.isEmpty() || ebookConvert.isEmpty()) {
        QSKIP("Calibre (ebook-meta / ebook-convert) is not installed");
    }
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    Ebook::Book book;
    QString error;
    QVERIFY(Fb2ToEbook::convert(richFb2(200), &book, &error));
    const QString epubPath = tmp.filePath(QStringLiteral("out.epub"));
    const QString azw3Path = tmp.filePath(QStringLiteral("out.azw3"));
    QVERIFY(writeBytes(epubPath, EpubWriter::write(book, &error)));
    QVERIFY(writeBytes(azw3Path, Kf8Writer::write(book, &error)));
    QStringList outputs{epubPath, azw3Path};
    const QByteArray mobi = Mobi6Writer::write(book, &error);
    if (!mobi.isEmpty()) {
        const QString mobiPath = tmp.filePath(QStringLiteral("out.mobi"));
        QVERIFY(writeBytes(mobiPath, mobi));
        outputs << mobiPath;
    }

    for (const QString &path : outputs) {
        QString output;
        QVERIFY2(runTool(ebookMeta, {path}, &output), qPrintable(output));
        QVERIFY2(output.contains(QStringLiteral("Зимнее утро & другое")), qPrintable(output));
        QVERIFY2(output.contains(QStringLiteral("Александр Сергеевич Пушкин")), qPrintable(output));
        if (!path.endsWith(QLatin1String(".mobi"))) {
            QVERIFY2(output.contains(QStringLiteral("Стихи")) || path.endsWith(QLatin1String(".azw3")), qPrintable(output));
        }

        const QString txt = path + QStringLiteral(".txt");
        QVERIFY2(runTool(ebookConvert, {path, txt}, &output), qPrintable(output.right(2000)));
        const QString text = QString::fromUtf8(readBytes(txt));
        for (const QString &sentence : {kSentence1, kSentence2, kNoteText, kPoemLine, kTableCell}) {
            QVERIFY2(text.contains(sentence), qPrintable(path + QStringLiteral(": ") + sentence));
        }
    }
    // Kindle → EPUB round trip (Calibre rebuilds the HTML from the skeleton and chunk indices).
    QString output;
    const QString roundTrip = tmp.filePath(QStringLiteral("roundtrip.epub"));
    QVERIFY2(runTool(ebookConvert, {azw3Path, roundTrip}, &output), qPrintable(output.right(2000)));
    QVERIFY(QFileInfo(roundTrip).size() > 1000);
    QVERIFY2(!output.contains(QStringLiteral("Traceback")), qPrintable(output.right(2000)));
}

void TestConverter::typography_notes_authorSort()
{
    // No-break spaces after one-letter words (ru/be/uk/pl only), not inside <code>, not at the
    // end of a block; bound before an inline element.
    Ebook::Book book;
    book.metadata.language = QStringLiteral("ru");
    Ebook::Document document;
    document.html = Ebook::parseXml(QStringLiteral(
        "<html><head><title>t</title></head><body>"
        "<p>Я шёл в лес и к реке, а с ним «в путь» — и\nвсё. Конец и</p>"
        "<p>Он пошёл в <a href=\"#x\">дом</a> и т. д., А. С. Пушкин</p>"
        "<pre>и в код</pre></body></html>"));
    book.documents.append(document);
    Ebook::Book english = book;
    english.metadata.language = QStringLiteral("en");
    EbookConverter::bindShortWords(&book);
    EbookConverter::bindShortWords(&english);
    const QString html = Ebook::serialized(book.documents.first().html);
    const QChar nb(0x00A0);
    QVERIFY2(html.contains(QStringLiteral("<p>Я%1шёл в%1лес и%1к%1реке, а%1с%1ним «в%1путь» — и%1всё. Конец и</p>").arg(nb)),
             qPrintable(html));
    QVERIFY2(html.contains(QStringLiteral("пошёл в%1<a href=\"#x\">дом</a> и%1т. д., А. С. Пушкин").arg(nb)), qPrintable(html));
    QVERIFY(html.contains(QStringLiteral("<pre>и в код</pre>")));
    QVERIFY(!Ebook::serialized(english.documents.first().html).contains(nb));
    QCOMPARE(EbookConverter::shortWordLetters(QStringLiteral("be-BY")).contains(QChar(0x045E)), true);  // ў
    QVERIFY(EbookConverter::shortWordLetters(QStringLiteral("de")).isEmpty());

    // Author sort names: from the FB2 (last-name), carried over to the library's spelling, else guessed.
    const QStringList bookAuthors{QStringLiteral("Александр Сергеевич Пушкин"), QStringLiteral("Co-Author")};
    const QStringList bookSorts{QStringLiteral("Пушкин, Александр Сергеевич"), QString()};
    QCOMPARE(EbookConverter::authorSort(QStringLiteral("Пушкин Александр Сергеевич"), bookAuthors, bookSorts),
             QStringLiteral("Пушкин, Александр Сергеевич"));
    QCOMPARE(EbookConverter::authorSort(QStringLiteral("Лев Толстой"), bookAuthors, bookSorts), QStringLiteral("Толстой, Лев"));
    QCOMPARE(EbookConverter::authorSort(QStringLiteral("Co-Author"), bookAuthors, bookSorts), QString());

    QString error;
    BookRecord record;
    record.authors = QStringList{QStringLiteral("Александр Сергеевич Пушкин")};
    const QByteArray epub = EbookConverter::convert(richFb2(), QStringLiteral("fb2"), QStringLiteral("epub"), &record, &error);
    QVERIFY2(!epub.isEmpty(), qPrintable(error));
    ZipReader zip;
    QVERIFY(zip.openData(epub, &error));
    const QString opf = QString::fromUtf8(zip.read(QStringLiteral("OEBPS/content.opf"), &error));
    QVERIFY2(opf.contains(QStringLiteral("<meta refines=\"#creator1\" property=\"file-as\">Пушкин, Александр Сергеевич</meta>")),
             qPrintable(opf));
    // Read back from the EPUB (EPUB → AZW3 / KEPUB keeps it).
    Ebook::Book back;
    QVERIFY(EbookConverter::load(epub, QStringLiteral("epub"), &back, &error));
    QCOMPARE(back.metadata.authorSorts, QStringList{QStringLiteral("Пушкин, Александр Сергеевич")});

    // Notes: noteref links, <aside epub:type="endnote"> starting with the back link.
    QString text;
    for (const QString &name : zip.entryNames()) {
        if (name.endsWith(QLatin1String(".xhtml"))) {
            text += QString::fromUtf8(zip.read(name, &error));
        }
    }
    QVERIFY2(text.contains(QRegularExpression(QStringLiteral("<a [^>]*class=\"noteref\"[^>]*epub:type=\"noteref\""))), qPrintable(text.left(3000)));
    QVERIFY(text.contains(QRegularExpression(
        QStringLiteral("<aside [^>]*epub:type=\"endnote\"[^>]*>\\s*<p class=\"note-title\"><a href=\"text\\d+\\.xhtml#nref\\d+\">1</a>"))));
    QVERIFY(!text.contains(QStringLiteral("<div class=\"note\"")));
}

// Fonts scrambled as shops do (META-INF/encryption.xml) come out plain, for either algorithm.
void TestConverter::epub_obfuscatedFonts()
{
    QByteArray font("\x00\x01\x00\x00", 4);
    for (int i = 0; i < 3000; ++i) {
        font += char(i * 7);
    }
    const QString uuid = QStringLiteral("urn:uuid:0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0");
    const auto obfuscate = [&](const QByteArray &key, int length) {
        QByteArray out = font;
        for (int i = 0; i < length; ++i) {
            out[i] = char(out[i] ^ key[i % key.size()]);
        }
        return out;
    };
    const QByteArray idpf = obfuscate(QCryptographicHash::hash(QStringLiteral("isbn-978 5 00").remove(QLatin1Char(' ')).toUtf8(),
                                                               QCryptographicHash::Sha1), 1040);
    const QByteArray adobe = obfuscate(QByteArray::fromHex("0f1e2d3c4b5a69788796a5b4c3d2e1f0"), 1024);
    const QString opf = QStringLiteral(
        "<?xml version=\"1.0\"?><package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"id\">"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:identifier id=\"id\">isbn-978 5 00</dc:identifier>"
        "<dc:identifier>%1</dc:identifier><dc:title>Fonts</dc:title><dc:language>ru</dc:language></metadata>"
        "<manifest><item id=\"t\" href=\"t.xhtml\" media-type=\"application/xhtml+xml\"/>"
        "<item id=\"f1\" href=\"fonts/a b.ttf\" media-type=\"font/ttf\"/>"
        "<item id=\"f2\" href=\"fonts/b.otf\" media-type=\"application/vnd.ms-opentype\"/>"
        "<item id=\"f3\" href=\"fonts/c.ttf\" media-type=\"font/ttf\"/></manifest>"
        "<spine><itemref idref=\"t\"/></spine></package>").arg(uuid);
    const QString encryption = QStringLiteral(
        "<encryption xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\" xmlns:enc=\"http://www.w3.org/2001/04/xmlenc#\">"
        "<enc:EncryptedData><enc:EncryptionMethod Algorithm=\"http://www.idpf.org/2008/embedding\"/>"
        "<enc:CipherData><enc:CipherReference URI=\"OEBPS/fonts/a%20b.ttf\"/></enc:CipherData></enc:EncryptedData>"
        "<enc:EncryptedData><enc:EncryptionMethod Algorithm=\"http://ns.adobe.com/pdf/enc#RC\"/>"
        "<enc:CipherData><enc:CipherReference URI=\"OEBPS/fonts/b.otf\"/></enc:CipherData></enc:EncryptedData>"
        "<enc:EncryptedData><enc:EncryptionMethod Algorithm=\"http://www.idpf.org/2008/embedding\"/>"
        "<enc:CipherData><enc:CipherReference URI=\"OEBPS/fonts/c.ttf\"/></enc:CipherData></enc:EncryptedData>"
        "</encryption>");
    QString error;
    const QByteArray epub = ZipWriter::archive(
        {{QStringLiteral("mimetype"), "application/epub+zip", true},
         {QStringLiteral("META-INF/container.xml"),
          "<?xml version=\"1.0\"?><container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
          "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>"},
         {QStringLiteral("META-INF/encryption.xml"), encryption.toUtf8()},
         {QStringLiteral("OEBPS/content.opf"), opf.toUtf8()},
         {QStringLiteral("OEBPS/t.xhtml"),
          "<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>t</title></head><body><p>Текст</p></body></html>"},
         {QStringLiteral("OEBPS/fonts/a b.ttf"), idpf},
         {QStringLiteral("OEBPS/fonts/b.otf"), adobe},
         {QStringLiteral("OEBPS/fonts/c.ttf"), font}},  // listed, but not scrambled
        &error);
    QVERIFY2(!epub.isEmpty(), qPrintable(error));
    Ebook::Book book;
    QVERIFY2(EpubReader::read(epub, &book, &error), qPrintable(error));
    QCOMPARE(book.resources.size(), 3);
    for (const Ebook::Resource &resource : std::as_const(book.resources)) {
        QVERIFY2(resource.data == font, qPrintable(resource.href));
    }
    // And the converted book carries them plain.
    const QByteArray out = EbookConverter::convert(epub, QStringLiteral("epub"), QStringLiteral("epub"), nullptr, &error);
    ZipReader zip;
    QVERIFY(zip.openData(out, &error));
    QVERIFY(!zip.findEntry(QStringLiteral("META-INF/encryption.xml")));
    int fonts = 0;
    for (const QString &name : zip.entryNames()) {
        if (name.contains(QLatin1String("fonts/"))) {
            QCOMPARE(zip.read(name, &error), font);
            ++fonts;
        }
    }
    QCOMPARE(fonts, 3);

    // Send to Kindle: the EPUB is written again (cleanEpubFile), except a fixed-layout one.
    QVERIFY(!EbookConverter::isFixedLayoutEpub(epub));
    QTemporaryDir dir;
    const QString source = dir.filePath(QStringLiteral("in.epub"));
    const QString target = dir.filePath(QStringLiteral("out.epub"));
    QFile file(source);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(epub);
    file.close();
    BookRecord record;
    record.title = QStringLiteral("Из библиотеки");
    QVERIFY(EbookConverter::cleanEpubFile(source, target, record));
    Ebook::Book cleaned;
    QFile cleanedFile(target);
    QVERIFY(cleanedFile.open(QIODevice::ReadOnly));
    QVERIFY(EpubReader::read(cleanedFile.readAll(), &cleaned, &error));
    QCOMPARE(cleaned.metadata.title, record.title);
    QString fixedOpf = opf;
    fixedOpf.replace(QStringLiteral("</metadata>"), QStringLiteral("<meta property=\"rendition:layout\">pre-paginated</meta></metadata>"));
    const QByteArray fixed = ZipWriter::archive(
        {{QStringLiteral("mimetype"), "application/epub+zip", true}, {QStringLiteral("OEBPS/content.opf"), fixedOpf.toUtf8()}}, &error);
    QVERIFY(EbookConverter::isFixedLayoutEpub(fixed));
    QCOMPARE(EbookConverter::convert(fixed, QStringLiteral("epub"), QStringLiteral("epub"), nullptr, &error), fixed);
}

void TestConverter::hyphenation()
{
    const auto shown = [](const QString &language, const QString &word) {
        const Hyphenator::Patterns *p = Hyphenator::forLanguage(language);
        return p ? p->hyphenated(word).replace(QChar(0x00AD), QLatin1Char('-')) : QStringLiteral("(none)");
    };
    QCOMPARE(shown(QStringLiteral("ru"), QStringLiteral("молоко")), QStringLiteral("мо-ло-ко"));
    QCOMPARE(shown(QStringLiteral("ru"), QStringLiteral("Человек")), QStringLiteral("Че-ло-век"));
    QCOMPARE(shown(QStringLiteral("ru"), QStringLiteral("весёлый")), QStringLiteral("ве-сё-лый"));  // ё looked up as е
    QCOMPARE(shown(QStringLiteral("ru-RU"), QStringLiteral("непосредственно")), QStringLiteral("не-по-сред-ствен-но"));
    QCOMPARE(shown(QStringLiteral("be"), QStringLiteral("галава")), QStringLiteral("га-ла-ва"));
    QCOMPARE(shown(QStringLiteral("be"), QStringLiteral("з'ява")), QStringLiteral("з'я-ва"));
    QCOMPARE(shown(QStringLiteral("uk_UA"), QStringLiteral("м\u2019ята")), QStringLiteral("м\u2019я-та"));  // typographic apostrophe
    QCOMPARE(shown(QStringLiteral("pl"), QStringLiteral("książka")), QStringLiteral("książ-ka"));
    QCOMPARE(shown(QStringLiteral("en"), QStringLiteral("hyphenation")), QStringLiteral("(none)"));

    // In a book: body text only; headings, code, abbreviations, words with digits and Latin words
    // in a Russian book are left alone; hyphens: manual goes into the stylesheets.
    Ebook::Book book;
    book.metadata.language = QStringLiteral("ru");
    book.stylesheets.append({QStringLiteral("style.css"), QStringLiteral("p { margin: 0; }")});
    Ebook::Document document;
    document.html = Ebook::parseXml(QStringLiteral(
        "<html><head><title>Заголовок</title></head><body><h1>Заголовок книги</h1>"
        "<p>Молоко и <em>человек</em> СССР 5молоко Microsoft.</p><pre>молоко</pre></body></html>"));
    book.documents.append(document);
    QCOMPARE(Hyphenator::hyphenateBook(&book), 2);
    const QString html = Ebook::serialized(book.documents.first().html).replace(QChar(0x00AD), QLatin1Char('-'));
    QVERIFY2(html.contains(QStringLiteral("<p>Мо-ло-ко и <em>че-ло-век</em> СССР 5молоко Microsoft.</p><pre>молоко</pre>")), qPrintable(html));
    QVERIFY(html.contains(QStringLiteral("<h1>Заголовок книги</h1>")));
    QVERIFY(book.stylesheets.first().text.contains(QStringLiteral("hyphens: manual")));
    // A book with soft hyphens already is not hyphenated again.
    QCOMPARE(Hyphenator::hyphenateBook(&book), 0);

    // The converter: AZW3 by default, EPUB on request (Send to Kindle), never for other languages.
    const auto softHyphens = [](const QByteArray &epub) {
        ZipReader zip;
        QString error;
        int count = 0;
        if (zip.openData(epub, &error)) {
            for (const QString &name : zip.entryNames()) {
                if (name.endsWith(QLatin1String(".xhtml"))) {
                    count += QString::fromUtf8(zip.read(name, &error)).count(QChar(0x00AD));
                }
            }
        }
        return count;
    };
    QString error;
    QCOMPARE(softHyphens(EbookConverter::convert(richFb2(), QStringLiteral("fb2"), QStringLiteral("epub"), nullptr, &error)), 0);
    EbookConverter::Options yes;
    yes.hyphenation = EbookConverter::Options::Hyphenation::Yes;
    QVERIFY(softHyphens(EbookConverter::convert(richFb2(), QStringLiteral("fb2"), QStringLiteral("epub"), nullptr, &error, yes)) > 10);
    BookRecord english;
    english.language = QStringLiteral("en");
    QCOMPARE(softHyphens(EbookConverter::convert(richFb2(), QStringLiteral("fb2"), QStringLiteral("epub"), &english, &error, yes)), 0);
    QVERIFY(EbookConverter::hyphenates(QStringLiteral("azw3"), {}));
    QVERIFY(!EbookConverter::hyphenates(QStringLiteral("kepub"), {}));
}

// Manual check on real books: LIBKEEPER_CONVERTER_SAMPLES="a.fb2|b.zip|..." (zip: every .fb2 inside,
// up to LIBKEEPER_CONVERTER_LIMIT books), LIBKEEPER_CONVERTER_OUT=<folder> keeps the outputs.
namespace {

// A small EPUB: documents (name, body XHTML), extra OPF manifest items, a NCX TOC of (title, href).
QByteArray testEpub(const QList<QPair<QString, QString>> &documents, const QList<QPair<QString, QString>> &toc,
                    const QString &css = {}, const QList<QPair<QString, QByteArray>> &images = {}, const QString &nav = {})
{
    QString manifest;
    QString spine;
    QList<ZipWriter::Entry> entries{
        {QStringLiteral("mimetype"), "application/epub+zip", true},
        {QStringLiteral("META-INF/container.xml"),
         "<?xml version=\"1.0\"?><container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
         "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>"}};
    for (int i = 0; i < documents.size(); ++i) {
        manifest += QStringLiteral("<item id=\"d%1\" href=\"%2\" media-type=\"application/xhtml+xml\"/>").arg(i).arg(documents.at(i).first);
        spine += QStringLiteral("<itemref idref=\"d%1\"/>").arg(i);
        entries.append({QStringLiteral("OEBPS/") + documents.at(i).first,
                        (QStringLiteral("<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>%1</title>"
                                        "<link rel=\"stylesheet\" href=\"s.css\"/></head>")
                             .arg(i == 1 ? QString() : documents.at(i).first)
                         + documents.at(i).second + QStringLiteral("</html>"))
                            .toUtf8()});
    }
    for (int i = 0; i < images.size(); ++i) {
        manifest += QStringLiteral("<item id=\"i%1\" href=\"%2\" media-type=\"image/png\"/>").arg(i).arg(images.at(i).first);
        entries.append({QStringLiteral("OEBPS/") + images.at(i).first, images.at(i).second});
    }
    manifest += QStringLiteral("<item id=\"css\" href=\"s.css\" media-type=\"text/css\"/>");
    entries.append({QStringLiteral("OEBPS/s.css"), css.toUtf8()});
    QString points;
    for (int i = 0; i < toc.size(); ++i) {
        points += QStringLiteral("<navPoint id=\"n%1\"><navLabel><text>%2</text></navLabel><content src=\"%3\"/></navPoint>")
                      .arg(i)
                      .arg(toc.at(i).first, toc.at(i).second);
    }
    manifest += QStringLiteral("<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>");
    entries.append({QStringLiteral("OEBPS/toc.ncx"),
                    (QStringLiteral("<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\"><navMap>") + points
                     + QStringLiteral("</navMap></ncx>"))
                        .toUtf8()});
    if (!nav.isEmpty()) {
        manifest += QStringLiteral("<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>");
        entries.append({QStringLiteral("OEBPS/nav.xhtml"),
                        (QStringLiteral("<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\">"
                                        "<head><title>nav</title></head><body>")
                         + nav + QStringLiteral("</body></html>"))
                            .toUtf8()});
    }
    entries.insert(2, {QStringLiteral("OEBPS/content.opf"),
                       (QStringLiteral("<?xml version=\"1.0\"?><package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" "
                                       "unique-identifier=\"id\"><metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
                                       "<dc:identifier id=\"id\">test-book</dc:identifier><dc:title>Книга</dc:title>"
                                       "<dc:language>ru</dc:language></metadata><manifest>")
                        + manifest + QStringLiteral("</manifest><spine toc=\"ncx\">") + spine
                        + QStringLiteral("</spine></package>"))
                           .toUtf8()});
    QString error;
    return ZipWriter::archive(entries, &error);
}

QString zipText(const QByteArray &epub, const QString &name)
{
    ZipReader zip;
    QString error;
    return zip.openData(epub, &error) ? QString::fromUtf8(zip.read(name, &error)) : QString();
}

QString paragraphs(int count, const QString &word = QStringLiteral("слово"))
{
    QString out;
    for (int i = 0; i < count; ++i) {
        out += QStringLiteral("<p>") + QStringList(40, word).join(QLatin1Char(' ')) + QStringLiteral("</p>");
    }
    return out;
}

} // namespace

void TestConverter::epub_cleanup()
{
    const QByteArray png = imageBytes("PNG", 4, 4, Qt::red);
    const QString css = QStringLiteral(
        "p {\n  margin-top: 0\n  text-indent: 1em;\n}\n"
        "h1 { magrin-top: 2em; size: A5; src: url(x.ttf); font-size: 1.2em }\n"
        "@page { size: A5; margin: 1em }\n"
        "@font-face { font-family: X; src: url(x.ttf) }\n"
        ".hid { font-size: 0 }\n"
        "a:hover { color: red }\n");
    const QByteArray epub = testEpub(
        {{QStringLiteral("jacket.xhtml"), QStringLiteral("<body><h1>Книга</h1><p>calibre</p></body>")},
         {QStringLiteral("ch1.xhtml"),
          QStringLiteral("<body amzn-src-id=\"7\"><h1>Глава 1</h1><p>Текст \u2009и <img src=\"a.png\" style=\"width: 100%; max-width: 50%\"/></p>"
                         "<p><a href=\"watermark.xhtml\">знак</a></p>"
                         "<div style=\"font-size: 1px !important\">a1b2c3d4e5f6</div></body>")},
         {QStringLiteral("ch2.xhtml"), QStringLiteral("<body><h1>Глава 2</h1><p>Ещё</p><span class=\"hid\">x9y8z7w6v5</span></body>")},
         {QStringLiteral("ch3.xhtml"), QStringLiteral("<body><h1>Глава 3</h1><p>Конец</p></body>")},
         {QStringLiteral("watermark.xhtml"), QStringLiteral("<body><p>Plik jest zabezpieczony znakiem wodnym</p></body>")},
         {QStringLiteral("info.xhtml"),
          QStringLiteral("<body><table><tr><td>Zakupiono w sklepie:</td><td>X</td></tr><tr><td>Identyfikator transakcji:</td>"
                         "<td>1</td></tr><tr><td>Znak wodny:</td><td>2</td></tr></table></body>")},
         {QStringLiteral("fund.xhtml"), QStringLiteral("<body><div class=\"fundraising\"><p>Wesprzyj</p></div></body>")},
         {QStringLiteral("support.xhtml"), QStringLiteral("<body><p>Wesprzyj Wolne Lektury!</p><img src=\"jedenprocent.png\"/></body>")}},
        {{QStringLiteral("Обложка"), QStringLiteral("jacket.xhtml")},
         {QStringLiteral("Глава 1"), QStringLiteral("ch1.xhtml")},
         {QString(), QStringLiteral("ch2.xhtml")},  // no title: dropped
         {QStringLiteral("Глава 3"), QStringLiteral("ch3.xhtml")},
         {QStringLiteral("Wesprzyj"), QStringLiteral("support.xhtml")}},
        css, {{QStringLiteral("a.png"), png}, {QStringLiteral("jedenprocent.png"), png}});
    QVERIFY(!epub.isEmpty());

    Ebook::Book book;
    QString error;
    QVERIFY2(EpubReader::read(epub, &book, &error), qPrintable(error));
    QCOMPARE(book.toc.size(), 4);  // the entry without a title is gone
    QCOMPARE(EbookCleanup::removeJunkPages(&book), 5);
    QStringList hrefs;
    for (const Ebook::Document &d : std::as_const(book.documents)) {
        hrefs << d.href;
    }
    QCOMPARE(hrefs, (QStringList{QStringLiteral("ch1.xhtml"), QStringLiteral("ch2.xhtml"), QStringLiteral("ch3.xhtml")}));
    QCOMPARE(book.toc.size(), 2);
    QCOMPARE(book.images.size(), 1);  // jedenprocent.png went with its page
    QCOMPARE(book.images.first().href, QStringLiteral("a.png"));
    QCOMPARE(EbookCleanup::removeHiddenWatermarks(&book), 2);  // inline 1px and the .hid class
    QVERIFY(!book.documents.at(0).html.plainText().contains(QLatin1String("a1b2c3")));
    QVERIFY(!book.documents.at(1).html.plainText().contains(QLatin1String("x9y8z7")));
    QCOMPARE(EbookCleanup::repairMarkup(&book), 3);  // amzn-src-id, thin space, img width
    const QString ch1 = Ebook::serialized(book.documents.at(0).html);
    QVERIFY2(!ch1.contains(QLatin1String("amzn-")) && ch1.contains(QStringLiteral("Текст и")), qPrintable(ch1));
    QVERIFY2(ch1.contains(QLatin1String("style=\"max-width: 50%\"")), qPrintable(ch1));
    QVERIFY2(!ch1.contains(QLatin1String("watermark.xhtml")), "the link to the removed page lost its target");

    int repairs = 0;
    const QString fixed = EbookCleanup::repairedCss(css, &repairs);
    QVERIFY2(fixed.contains(QStringLiteral("margin-top: 0;\n  text-indent: 1em;")), qPrintable(fixed));
    QVERIFY2(fixed.contains(QStringLiteral("h1 { margin-top: 2em; font-size: 1.2em }")), qPrintable(fixed));
    QVERIFY2(fixed.contains(QStringLiteral("@page { size: A5; margin: 1em }")), qPrintable(fixed));
    QVERIFY2(fixed.contains(QStringLiteral("@font-face { font-family: X; src: url(x.ttf) }")), qPrintable(fixed));
    QVERIFY2(fixed.contains(QStringLiteral("a:hover { color: red }")), qPrintable(fixed));
    QCOMPARE(repairs, 5);  // nbsp, semicolon, typo, size, src
    QCOMPARE(EbookCleanup::repairedCss(fixed, &repairs), fixed);
    QCOMPARE(repairs, 0);

    // The whole conversion: the empty <title> of ch1 gets the book title.
    const QByteArray out = EbookConverter::convert(epub, QStringLiteral("epub"), QStringLiteral("epub"), nullptr, &error);
    QVERIFY2(!out.isEmpty(), qPrintable(error));
    ZipReader zip;
    QVERIFY(zip.openData(out, &error));
    QVERIFY(!zip.findEntry(QStringLiteral("OEBPS/jacket.xhtml")));
    QVERIFY(!zip.findEntry(QStringLiteral("OEBPS/jedenprocent.png")));
    QVERIFY2(zipText(out, QStringLiteral("OEBPS/ch1.xhtml")).contains(QStringLiteral("<title>Книга</title>")),
             qPrintable(zipText(out, QStringLiteral("OEBPS/ch1.xhtml"))));
}

void TestConverter::kindle_pageList_contents()
{
    // A book with its own table of contents page: found, kept, marked as the "toc" landmark.
    const QString contents = QStringLiteral(
        "<body><h1>Содержание</h1><p><a href=\"c1.xhtml\">Один</a></p><p><a href=\"c2.xhtml\">Два</a></p>"
        "<p><a href=\"c3.xhtml#x\">Три</a></p></body>");
    QList<QPair<QString, QString>> docs{{QStringLiteral("toc-page.xhtml"), contents},
                                        {QStringLiteral("c1.xhtml"), QStringLiteral("<body>") + paragraphs(40) + QStringLiteral("</body>")},
                                        {QStringLiteral("c2.xhtml"), QStringLiteral("<body>") + paragraphs(3) + QStringLiteral("</body>")},
                                        {QStringLiteral("c3.xhtml"), QStringLiteral("<body><p id=\"x\">Три</p>") + paragraphs(2) + QStringLiteral("</body>")}};
    const QList<QPair<QString, QString>> toc{{QStringLiteral("Один"), QStringLiteral("c1.xhtml")},
                                             {QStringLiteral("Два"), QStringLiteral("c2.xhtml")},
                                             {QStringLiteral("Три"), QStringLiteral("c3.xhtml#x")}};
    QString error;
    EbookConverter::Options kindle;
    kindle.forKindle = true;
    const QByteArray own = EbookConverter::convert(testEpub(docs, toc), QStringLiteral("epub"), QStringLiteral("epub"), nullptr, &error, kindle);
    QVERIFY2(!own.isEmpty(), qPrintable(error));
    const QString opf = zipText(own, QStringLiteral("OEBPS/content.opf"));
    QVERIFY2(opf.contains(QLatin1String("<reference type=\"toc\" title=\"Contents\" href=\"toc-page.xhtml\"/>")), qPrintable(opf));
    QVERIFY(!opf.contains(QLatin1String("contents.xhtml")));
    const QString nav = zipText(own, QStringLiteral("OEBPS/nav.xhtml"));
    QVERIFY2(nav.contains(QLatin1String("<a epub:type=\"toc\" href=\"toc-page.xhtml\">")), qPrintable(nav));

    // Approximate pages: every document starts one; 40 paragraphs of 40 words (≈ 5 lines each)
    // are about 7 pages.
    QVERIFY(nav.contains(QLatin1String("<nav epub:type=\"page-list\"")));
    const QRegularExpression pageLink(QStringLiteral("<li><a href=\"([^\"]+)\">(\\d+)</a></li>"));
    QStringList pages;
    for (auto it = pageLink.globalMatch(nav.mid(nav.indexOf(QLatin1String("page-list")))); it.hasNext();) {
        const auto m = it.next();
        pages << m.captured(1);
        QCOMPARE(m.captured(2).toInt(), pages.size());
    }
    QVERIFY2(pages.size() >= 9 && pages.size() <= 12, qPrintable(pages.join(QLatin1Char(' '))));
    QCOMPARE(pages.at(0), QStringLiteral("toc-page.xhtml"));
    QCOMPARE(pages.at(1), QStringLiteral("c1.xhtml"));
    QCOMPARE(pages.at(2), QStringLiteral("c1.xhtml#lk-page-3"));
    QCOMPARE(pages.last(), QStringLiteral("c3.xhtml"));
    const QString c1 = zipText(own, QStringLiteral("OEBPS/c1.xhtml"));
    QVERIFY2(c1.contains(QStringLiteral("<span id=\"lk-page-3\"></span>сло\u00ADво")), "the marker is before a word");
    const QString ncx = zipText(own, QStringLiteral("OEBPS/toc.ncx"));
    QVERIFY(ncx.contains(QStringLiteral("<meta name=\"dtb:totalPageCount\" content=\"%1\"/>").arg(pages.size())));
    QVERIFY(ncx.contains(QLatin1String("<pageTarget id=\"page3\" type=\"normal\" value=\"3\"")));
    // Read back: the page list survives, and a second conversion does not add another.
    Ebook::Book back;
    QVERIFY(EpubReader::read(own, &back, &error));
    QCOMPARE(back.pages.size(), pages.size());
    QCOMPARE(back.tocPageHref, QStringLiteral("toc-page.xhtml"));
    QCOMPARE(EbookCleanup::addPageList(&back), 0);

    // Without a contents page: one is generated at the end, in the book's language.
    docs.removeFirst();
    const QByteArray generated =
        EbookConverter::convert(testEpub(docs, toc), QStringLiteral("epub"), QStringLiteral("epub"), nullptr, &error, kindle);
    const QString page = zipText(generated, QStringLiteral("OEBPS/contents.xhtml"));
    QVERIFY2(page.contains(QStringLiteral("<h1>Содержание</h1>")) && page.contains(QStringLiteral("<a href=\"c3.xhtml#x\">Три</a>")),
             qPrintable(page));
    QVERIFY(zipText(generated, QStringLiteral("OEBPS/content.opf")).contains(QLatin1String("type=\"toc\" title=\"Contents\" href=\"contents.xhtml\"")));
    const QString generatedNav = zipText(generated, QStringLiteral("OEBPS/nav.xhtml"));
    QVERIFY2(!generatedNav.mid(generatedNav.indexOf(QLatin1String("page-list"))).contains(QLatin1String("contents.xhtml")),
             "no page numbers in the generated contents");

    // A plain EPUB download gets none of it.
    const QByteArray plain = EbookConverter::convert(testEpub(docs, toc), QStringLiteral("epub"), QStringLiteral("epub"), nullptr, &error);
    QVERIFY(!zipText(plain, QStringLiteral("OEBPS/nav.xhtml")).contains(QLatin1String("page-list")));
    QVERIFY(zipText(plain, QStringLiteral("OEBPS/contents.xhtml")).isEmpty());
    QVERIFY(!zipText(plain, QStringLiteral("OEBPS/c1.xhtml")).contains(QChar(0x00AD)));
    QVERIFY(zipText(generated, QStringLiteral("OEBPS/c1.xhtml")).contains(QChar(0x00AD)));  // hyphenated for Kindle
    // ...without lang on <html> / <body> (a Kindle ignores soft hyphens in a language it has no
    // dictionary for); a plain EPUB keeps it.
    const QString kindleDoc = zipText(generated, QStringLiteral("OEBPS/c1.xhtml"));
    QVERIFY2(!kindleDoc.contains(QLatin1String("lang=")), qPrintable(kindleDoc.left(300)));
    QVERIFY(zipText(plain, QStringLiteral("OEBPS/c1.xhtml")).contains(QLatin1String("xml:lang=\"ru\"")));
    QVERIFY(zipText(generated, QStringLiteral("OEBPS/content.opf")).contains(QLatin1String("<dc:language>ru</dc:language>")));

    // A publisher's page list (EPUB 3 nav) is kept as it is.
    const QString pageNav = QStringLiteral(
        "<nav epub:type=\"toc\"><ol><li><a href=\"c1.xhtml\">Один</a></li></ol></nav>"
        "<nav epub:type=\"page-list\"><ol><li><a href=\"c1.xhtml\">i</a></li><li><a href=\"c3.xhtml#x\">7</a></li></ol></nav>");
    const QByteArray printed =
        EbookConverter::convert(testEpub(docs, toc, {}, {}, pageNav), QStringLiteral("epub"), QStringLiteral("epub"), nullptr, &error, kindle);
    const QString printedNav = zipText(printed, QStringLiteral("OEBPS/nav.xhtml"));
    QVERIFY2(printedNav.contains(QLatin1String("<li><a href=\"c3.xhtml#x\">7</a></li>")) && !printedNav.contains(QLatin1String("lk-page")),
             qPrintable(printedNav));

    // AZW3: the book's own contents page is the guide's "toc", no generated one is added.
    Ebook::Book azw;
    docs.prepend({QStringLiteral("toc-page.xhtml"), contents});
    QVERIFY(EpubReader::read(testEpub(docs, toc), &azw, &error));
    azw.tocPageHref = EbookCleanup::findContentsPage(azw);
    QCOMPARE(azw.tocPageHref, QStringLiteral("toc-page.xhtml"));
    const QByteArray kf8 = Kf8Writer::write(azw, &error);
    QVERIFY(!mobiText(readPdb(kf8)).contains("calibre_generated_inline_toc"));

    // A page that links to every chapter but is mostly prose is not a table of contents.
    Ebook::Book prose;
    docs.first().second = QStringLiteral("<body><p>") + QStringList(200, QStringLiteral("предисловие")).join(QLatin1Char(' '))
                          + QStringLiteral(" <a href=\"c1.xhtml\">1</a> <a href=\"c2.xhtml\">2</a> <a href=\"c3.xhtml\">3</a></p></body>");
    QVERIFY(EpubReader::read(testEpub(docs, toc), &prose, &error));
    QCOMPARE(EbookCleanup::findContentsPage(prose), QString());
}

void TestConverter::apnx()
{
    // The page model on markup: a page every 29 lines of 68 characters; every <body> starts one.
    QByteArray html = "<html><head><style>p { x: y }</style></head><body>";
    const QByteArray paragraph = "<p>" + QByteArray("abcdefg ").repeated(17) + "</p>";  // 136 chars: 2 lines
    for (int i = 0; i < 30; ++i) {
        html += paragraph;
    }
    html += "</body></html><html><body><p>second</p></body></html>";
    const QList<quint32> pages = Apnx::pagePositions(html);
    QCOMPARE(pages.size(), 4);  // start, line 29, line 58, the second body
    QCOMPARE(pages.at(0), 0u);
    const qsizetype first = html.indexOf("<body>") + 6;
    // Line 29 starts in paragraph 15 (after 68 characters): the page starts at the next word.
    QCOMPARE(pages.at(1), quint32(first + 14 * paragraph.size() + 3 + 72));
    QCOMPARE(pages.at(3), quint32(html.indexOf("<body>", first)));
    QCOMPARE(Apnx::pagePositions("<p>a\xC2\xAD" "b &shy;c</p>").size(), 1);

    // A converted book: header, page count, offsets in the text.
    Ebook::Book book;
    QString error;
    QVERIFY(Fb2ToEbook::convert(richFb2(300), &book, &error));
    const QByteArray azw3 = Kf8Writer::write(book, &error);
    const QByteArray file = Apnx::build(azw3, &error);
    QVERIFY2(!file.isEmpty(), qPrintable(error));
    QCOMPARE(u32(file, 0), 65537u);
    const quint32 contentLength = u32(file, 8);
    const QByteArray content = file.mid(12, contentLength);
    QVERIFY2(content.startsWith("{\"contentGuid\":\"") && content.contains("\"format\":\"MOBI_8\"") && content.contains("\"cdeType\":\"EBOK\""),
             content.constData());
    const qsizetype at = 12 + contentLength;
    QCOMPARE(u16(file, at), 1);
    const int headerLength = u16(file, at + 2);
    const int count = u16(file, at + 4);
    QVERIFY2(file.mid(at + 8, headerLength).endsWith("\"pageMap\":\"(1,a,1)\"}"), file.mid(at + 8, headerLength).constData());
    QCOMPARE(file.size(), at + 8 + headerLength + 4 * count);
    QVERIFY2(count > 5, qPrintable(QString::number(count)));
    const QByteArray text = mobiText(readPdb(azw3));
    quint32 previous = 0;
    for (int i = 0; i < count; ++i) {
        const quint32 position = u32(file, at + 8 + headerLength + 4 * i);
        QVERIFY(i == 0 || position > previous);
        QVERIFY(position < quint32(text.size()));
        previous = position;
    }
    QCOMPARE(Apnx::build(azw3), file);  // the same book, the same file
    QVERIFY(Apnx::build(Mobi6Writer::write(book, &error)).size() > 100);
    QVERIFY(Apnx::build("not a book", &error).isEmpty());

    QCOMPARE(Apnx::sidecarPath(QStringLiteral("/k/documents/A. B. - Title.azw3"), true),
             QStringLiteral("/k/documents/A. B. - Title.sdr/A. B. - Title.apnx"));
    QCOMPARE(Apnx::sidecarPath(QStringLiteral("/k/documents/T.mobi"), false), QStringLiteral("/k/documents/T.apnx"));
}

void TestConverter::realBooks()
{
    const QString samples = qEnvironmentVariable("LIBKEEPER_CONVERTER_SAMPLES");
    if (samples.isEmpty()) {
        QSKIP("LIBKEEPER_CONVERTER_SAMPLES is not set");
    }
    const int limit = qEnvironmentVariableIsSet("LIBKEEPER_CONVERTER_LIMIT") ? qEnvironmentVariableIntValue("LIBKEEPER_CONVERTER_LIMIT") : 5;
    QTemporaryDir tmp;
    const QString outDir = qEnvironmentVariableIsSet("LIBKEEPER_CONVERTER_OUT") ? qEnvironmentVariable("LIBKEEPER_CONVERTER_OUT") : tmp.path();
    QDir().mkpath(outDir);
    QList<QPair<QString, QByteArray>> books;
    for (const QString &path : samples.split(QLatin1Char('|'), Qt::SkipEmptyParts)) {
        if (path.endsWith(QLatin1String(".zip"), Qt::CaseInsensitive)) {
            ZipReader zip;
            QString error;
            if (!zip.openFile(path, &error)) {
                qWarning() << path << error;
                continue;
            }
            int count = 0;
            for (const QString &name : zip.entryNames()) {
                if (count >= limit) {
                    break;
                }
                if (name.endsWith(QLatin1String(".fb2"), Qt::CaseInsensitive)) {
                    books.append({QFileInfo(name).completeBaseName(), zip.read(name, &error)});
                    ++count;
                } else if (name.endsWith(QLatin1String(".zip"), Qt::CaseInsensitive)) {  // Librusec: zip of zips
                    ZipReader inner;
                    if (inner.openData(zip.read(name, &error), &error)) {
                        for (const QString &innerName : inner.entryNames()) {
                            if (innerName.endsWith(QLatin1String(".fb2"), Qt::CaseInsensitive)) {
                                books.append({QFileInfo(innerName).completeBaseName(), inner.read(innerName, &error)});
                                ++count;
                                break;
                            }
                        }
                    }
                }
            }
        } else {
            const QFileInfo info(path);
            books.append({info.suffix().compare(QLatin1String("epub"), Qt::CaseInsensitive) == 0 ? info.fileName() : info.completeBaseName(),
                          readBytes(path)});
        }
    }
    for (const auto &book : books) {
        if (qEnvironmentVariableIsSet("LIBKEEPER_CONVERTER_OUT")) {
            if (!book.first.contains(QLatin1Char('.'))) {
                writeBytes(QDir(outDir).filePath(book.first + QStringLiteral(".fb2")), book.second);
            }
        }
        for (const QString &format : {QStringLiteral("epub"), QStringLiteral("azw3"), QStringLiteral("mobi")}) {
            QElapsedTimer timer;
            timer.start();
            QString error;
            const bool epubInput = book.first.endsWith(QLatin1String(".epub"));
            if (epubInput && format == QLatin1String("epub")) {
                continue;
            }
            const QByteArray out = EbookConverter::convert(book.second, epubInput ? QStringLiteral("epub") : QStringLiteral("fb2"),
                                                           format, nullptr, &error);
            const qint64 ms = timer.elapsed();
            QVERIFY2(!out.isEmpty() || format == QLatin1String("mobi"), qPrintable(book.first + QStringLiteral(": ") + error));
            if (!out.isEmpty()) {
                writeBytes(QDir(outDir).filePath(book.first + QLatin1Char('.') + format), out);
            }
            qInfo().noquote() << QStringLiteral("%1 %2: %3 KiB fb2 → %4 KiB in %5 ms")
                                     .arg(book.first, format)
                                     .arg(book.second.size() / 1024)
                                     .arg(out.size() / 1024)
                                     .arg(ms);
        }
    }
}

QTEST_GUILESS_MAIN(TestConverter)
#include "tst_converter.moc"
