// Tests for DocumentFormats: metadata / cover readers for PDF, DjVu, MOBI/AZW3, RTF, DOC, DOCX,
// CHM and the file-name heuristics. All fixtures are generated at runtime.

#include "document_formats.h"
#include "ebook_converter.h"
#include "zip_reader.h"

#include <QBuffer>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QLoggingCategory>
#include <QPainter>
#include <QPdfWriter>
#include <QRandomGenerator>
#include <QStringEncoder>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <atomic>

using namespace DocumentFormats;

namespace {

QByteArray imageBytes(const char *format, int width, int height, QColor color)
{
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(color);
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, format);
    return out;
}

Metadata metadataOf(const QString &format, const QByteArray &bytes)
{
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    return readMetadata(format, &buffer);
}

QByteArray coverOf(const QString &format, const QByteArray &bytes, int maxSide = 600)
{
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    return readCover(format, &buffer, maxSide);
}

QByteArray le16(quint32 v)
{
    QByteArray out(2, '\0');
    out[0] = char(v & 0xff);
    out[1] = char((v >> 8) & 0xff);
    return out;
}

QByteArray le32(quint32 v)
{
    return le16(v & 0xffff) + le16(v >> 16);
}

QByteArray be32(quint32 v)
{
    QByteArray out(4, '\0');
    for (int i = 0; i < 4; ++i) {
        out[i] = char((v >> (24 - 8 * i)) & 0xff);
    }
    return out;
}

QByteArray utf16be(const QString &text)
{
    QByteArray out("\xFE\xFF", 2);
    for (const QChar c : text) {
        out += char(c.unicode() >> 8);
        out += char(c.unicode() & 0xff);
    }
    return out;
}

QByteArray cp1251(const QString &text)
{
    QStringEncoder encoder("windows-1251");
    return encoder.encode(text);
}

QByteArray zlibCompress(const QByteArray &data)
{
    return qCompress(data).mid(4);  // strip Qt's 4-byte length prefix → plain zlib stream
}

// --- PDF builders

struct PdfBuilder {
    QByteArray data = "%PDF-1.5\n%\xE2\xE3\xCF\xD3\n";
    QMap<int, qint64> offsets;

    void object(int num, const QByteArray &body)
    {
        offsets[num] = data.size();
        data += QByteArray::number(num) + " 0 obj\n" + body + "\nendobj\n";
    }
    void streamObject(int num, const QByteArray &dict, const QByteArray &stream)
    {
        offsets[num] = data.size();
        data += QByteArray::number(num) + " 0 obj\n" + dict + "\nstream\n" + stream + "\nendstream\nendobj\n";
    }
    // Classic xref table covering the objects given (or all), then trailer + startxref.
    void classicXref(const QByteArray &trailerEntries, QList<int> only = {})
    {
        const qint64 xrefPos = data.size();
        data += "xref\n";
        if (only.isEmpty()) {
            data += "0 " + QByteArray::number(offsets.lastKey() + 1) + "\n";
            data += "0000000000 65535 f\r\n";
            for (int i = 1; i <= offsets.lastKey(); ++i) {
                data += QByteArray::number(offsets.value(i)).rightJustified(10, '0') + " 00000 "
                        + (offsets.contains(i) ? "n" : "f") + "\r\n";
            }
        } else {
            for (int num : only) {
                data += QByteArray::number(num) + " 1\n";
                data += QByteArray::number(offsets.value(num)).rightJustified(10, '0') + " 00000 n\r\n";
            }
        }
        data += "trailer\n<< /Size " + QByteArray::number(offsets.lastKey() + 1) + " " + trailerEntries + " >>\n";
        data += "startxref\n" + QByteArray::number(xrefPos) + "\n%%EOF\n";
    }
};

QByteArray classicPdf()
{
    PdfBuilder pdf;
    pdf.object(1, "<< /Type /Catalog /Pages 2 0 R /Lang (ru-RU) >>");
    pdf.object(2, "<< /Type /Pages /Kids [] /Count 17 >>");
    pdf.object(3, "<< /Title <" + utf16be(QStringLiteral("Война и мир")).toHex() + "> /Author (Lev \\(Leo\\) Tolstoy)"
                      " /Subject (A novel\\040about 1812) /Keywords (war; peace) /CreationDate (D:20151231120000+03'00')"
                      " /Producer (Some Tool) >>");
    pdf.classicXref("/Root 1 0 R /Info 3 0 R");
    return pdf.data;
}

// Info dictionary inside a compressed object stream, cross-reference stream with a PNG predictor.
QByteArray xrefStreamPdf()
{
    PdfBuilder pdf;
    const QList<QByteArray> objects = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [] /Count 42 >>",
        "<< /Title (Kubernetes: Up and Running) /Author (Burns B., Beda J., Hightower K.)"
        " /CreationDate (D:20220115) /Keywords (k8s) >>",
    };
    QByteArray header;
    QByteArray body;
    for (int i = 0; i < objects.size(); ++i) {
        header += QByteArray::number(i + 1) + " " + QByteArray::number(body.size()) + " ";
        body += objects[i] + "\n";
    }
    const QByteArray objstm = header + body;
    pdf.streamObject(4, "<< /Type /ObjStm /N 3 /First " + QByteArray::number(header.size()) + " /Filter /FlateDecode /Length "
                            + QByteArray::number(zlibCompress(objstm).size()) + " >>",
                     zlibCompress(objstm));
    const qint64 xrefPos = pdf.data.size();
    // Rows: type(1) field2(4) field3(2) for objects 0..5, PNG "Up" predictor (filter byte 2).
    QList<QByteArray> rows;
    auto row = [](int type, quint32 a, quint32 b) {
        QByteArray r;
        r += char(type);
        r += be32(a);
        r += char(b >> 8);
        r += char(b & 0xff);
        return r;
    };
    rows << row(0, 0, 0xffff) << row(2, 4, 0) << row(2, 4, 1) << row(2, 4, 2) << row(1, quint32(pdf.offsets[4]), 0)
         << row(1, quint32(xrefPos), 0);
    QByteArray predicted;
    QByteArray previous(7, '\0');
    for (const QByteArray &r : rows) {
        predicted += char(2);
        for (int i = 0; i < 7; ++i) {
            predicted += char((uchar(r[i]) - uchar(previous[i])) & 0xff);
        }
        previous = r;
    }
    const QByteArray compressed = zlibCompress(predicted);
    pdf.offsets[5] = xrefPos;
    pdf.data += "5 0 obj\n<< /Type /XRef /Size 6 /W [1 4 2] /Root 1 0 R /Info 3 0 R /Filter /FlateDecode"
                " /DecodeParms << /Predictor 12 /Columns 7 >> /Length "
                + QByteArray::number(compressed.size()) + " >>\nstream\n" + compressed + "\nendstream\nendobj\n";
    pdf.data += "startxref\n" + QByteArray::number(xrefPos) + "\n%%EOF\n";
    return pdf.data;
}

// --- DOC (compound file) builder: one \005SummaryInformation stream in the mini stream.

QByteArray summaryInformation(const QString &title, const QString &author, const QString &subject, int codepage)
{
    struct Prop {
        quint32 id;
        QByteArray value;
    };
    auto lpstr = [&](const QString &text) {
        QByteArray bytes = codepage == 1251 ? cp1251(text) : text.toUtf8();
        bytes += '\0';
        QByteArray v = le32(30) + le32(quint32(bytes.size())) + bytes;
        while (v.size() % 4) {
            v += '\0';
        }
        return v;
    };
    QList<Prop> props;
    props << Prop{1, le32(2) + le16(quint32(codepage)) + le16(0)};
    props << Prop{2, lpstr(title)};
    props << Prop{3, lpstr(subject)};
    props << Prop{4, lpstr(author)};
    // Creation time 2010-06-15 as FILETIME.
    const quint64 filetime = (quint64(QDateTime(QDate(2010, 6, 15), QTime(12, 0), QTimeZone::UTC).toMSecsSinceEpoch())
                              + 11644473600000ull) * 10000ull;
    props << Prop{12, le32(64) + le32(quint32(filetime)) + le32(quint32(filetime >> 32))};
    props << Prop{14, le32(3) + le32(123)};
    QByteArray set;
    const quint32 headerSize = 8 + 8 * quint32(props.size());
    QByteArray values;
    QByteArray index;
    for (const Prop &p : props) {
        index += le32(p.id) + le32(headerSize + quint32(values.size()));
        values += p.value;
    }
    set = le32(headerSize + quint32(values.size())) + le32(quint32(props.size())) + index + values;
    QByteArray stream = le16(0xFFFE) + le16(0) + le32(0x00020006) + QByteArray(16, '\0') + le32(1);
    stream += QByteArray::fromHex("E0859FF2F94F6810AB9108002B27B3D9");  // FMTID_SummaryInformation
    stream += le32(48);
    stream += set;
    return stream;
}

QByteArray compoundFile(const QByteArray &stream)
{
    const int miniSectors = int((stream.size() + 63) / 64);
    QByteArray mini = stream;
    mini.resize(miniSectors * 64, '\0');
    const int containerSectors = int((mini.size() + 511) / 512);
    mini.resize(containerSectors * 512, '\0');
    QByteArray header;
    header += QByteArray::fromHex("D0CF11E0A1B11AE1");
    header += QByteArray(16, '\0');
    header += le16(0x3E) + le16(3) + le16(0xFFFE) + le16(9) + le16(6);
    header += QByteArray(6, '\0');
    header += le32(0);           // directory sectors (v3)
    header += le32(1);           // FAT sectors
    header += le32(1);           // first directory sector
    header += le32(0);           // transaction
    header += le32(4096);        // mini stream cutoff
    header += le32(2);           // first mini FAT sector
    header += le32(1);           // mini FAT sectors
    header += le32(0xFFFFFFFE);  // first DIFAT sector
    header += le32(0);           // DIFAT sectors
    header += le32(0);           // DIFAT[0] = FAT in sector 0
    while (header.size() < 512) {
        header += le32(0xFFFFFFFF);
    }
    // FAT: 0 = FAT, 1 = directory, 2 = mini FAT, 3.. = mini stream container.
    QByteArray fat = le32(0xFFFFFFFD) + le32(0xFFFFFFFE) + le32(0xFFFFFFFE);
    for (int i = 0; i < containerSectors; ++i) {
        fat += le32(i + 1 < containerSectors ? quint32(3 + i + 1) : 0xFFFFFFFE);
    }
    while (fat.size() < 512) {
        fat += le32(0xFFFFFFFF);
    }
    auto dirEntry = [](const QString &name, int type, quint32 start, quint32 size, quint32 child) {
        QByteArray e;
        QByteArray utf16;
        for (const QChar c : name) {
            utf16 += le16(c.unicode());
        }
        utf16 += le16(0);
        e += utf16.leftJustified(64, '\0', true);
        e += le16(quint32(utf16.size()));
        e += char(type);
        e += char(1);  // black
        e += le32(0xFFFFFFFF) + le32(0xFFFFFFFF) + le32(child);
        e += QByteArray(16 + 4 + 16, '\0');
        e += le32(start) + le32(size) + le32(0);
        return e;
    };
    QByteArray dir = dirEntry(QStringLiteral("Root Entry"), 5, 3, quint32(miniSectors * 64), 1)
                     + dirEntry(QStringLiteral("\005SummaryInformation"), 2, 0, quint32(stream.size()), 0xFFFFFFFF);
    while (dir.size() < 512) {
        dir += dirEntry(QString(), 0, 0, 0, 0xFFFFFFFF);
    }
    QByteArray miniFat;
    for (int i = 0; i < miniSectors; ++i) {
        miniFat += le32(i + 1 < miniSectors ? quint32(i + 1) : 0xFFFFFFFE);
    }
    while (miniFat.size() < 512) {
        miniFat += le32(0xFFFFFFFF);
    }
    return header + fat + dir + miniFat + mini;
}

// --- CHM builder: ITSF v3 + ITSP + one PMGL chunk + /#SYSTEM in content section 0.

QByteArray encint(quint64 v)
{
    QByteArray out;
    out.prepend(char(v & 0x7f));
    v >>= 7;
    while (v) {
        out.prepend(char(0x80 | (v & 0x7f)));
        v >>= 7;
    }
    return out;
}

QByteArray chmFile(const QByteArray &title, quint32 lcid)
{
    QByteArray system = le32(3);
    system += le16(4) + le16(28) + le32(lcid) + QByteArray(24, '\0');
    system += le16(3) + le16(quint32(title.size() + 1)) + title + '\0';
    const quint32 chunkSize = 0x1000;
    QByteArray entries;
    auto entry = [&](const QByteArray &name, quint64 section, quint64 offset, quint64 length) {
        entries += encint(quint64(name.size())) + name + encint(section) + encint(offset) + encint(length);
    };
    entry("/", 0, 0, 0);
    entry("/#STRINGS", 0, 0, 0);
    entry("/#SYSTEM", 0, 0, quint64(system.size()));
    QByteArray pmgl = "PMGL" + le32(quint32(chunkSize - 20 - entries.size())) + le32(0) + le32(0xFFFFFFFF)
                      + le32(0xFFFFFFFF) + entries;
    pmgl.resize(chunkSize, '\0');
    const quint32 dirOffset = 0x60 + 0x18;
    QByteArray itsp = "ITSP" + le32(1) + le32(0x54) + le32(0xa) + le32(chunkSize) + le32(2) + le32(1)
                      + le32(0xFFFFFFFF) + le32(0) + le32(0) + le32(0xFFFFFFFF) + le32(1) + le32(lcid)
                      + QByteArray(16, '\0') + le32(0x54) + le32(0xFFFFFFFF) + le32(0xFFFFFFFF) + le32(0xFFFFFFFF);
    const quint32 dirLength = quint32(itsp.size() + pmgl.size());
    const quint32 contentOffset = dirOffset + dirLength;
    QByteArray itsf = "ITSF" + le32(3) + le32(0x60) + le32(1) + be32(0x12345678) + le32(lcid) + QByteArray(32, '\0');
    itsf += le32(0x60) + le32(0) + le32(0x18) + le32(0);
    itsf += le32(dirOffset) + le32(0) + le32(dirLength) + le32(0);
    itsf += le32(contentOffset) + le32(0);
    return itsf + QByteArray(0x18, '\0') + itsp + pmgl + system;
}

// --- DjVu builder (single page with a plain ANTa chunk)

QByteArray iffChunk(const QByteArray &id, const QByteArray &data)
{
    QByteArray out = id + be32(quint32(data.size())) + data;
    if (data.size() % 2) {
        out += '\0';
    }
    return out;
}

QByteArray singlePageDjvu(const QByteArray &annotation)
{
    QByteArray info = QByteArray::fromHex("0064009618006400");  // 100x150, version, dpi 100
    info += char(22);
    info += char(1);
    const QByteArray body = "DJVU" + iffChunk("INFO", info) + iffChunk("ANTa", annotation);
    return "AT&TFORM" + be32(quint32(body.size())) + body;
}

// Real BZZ data (djvulibre): an ANTz chunk with (metadata (CreationDate ...) (Producer ...)) and
// the compressed part of a 12-component DIRM.
const char *const kAntzSample =
    "ffff2dfa81af4130ad1d12ad9afdf6893e6af22fd010b7e98c0f9459f24c1782bd743d5d145f300da571848ccfbc13c5b113826"
    "43adf1cce32b1d4ec49f369272610951019e5112fd9f4a0058a37b1a7bf250f252df41aec85c1d8f28fb9652bb969a90d768f22d"
    "a2fb2cb012a089de31dd1b8f1f1c3cc4d98a77cf48e446845bfe145530d27699c1e5e3d0ae92a74636c937bb16f7077e888b0a95"
    "54ad4edd5f52b0b65bc0200216900addb";
const char *const kDirmSample =
    "ffff0fbf8a21a8dfe8f2dfd080d8c3fde4a4b0f4a7ed2af898fb2bccfcb9dfd70bd1503d1e3fdaabc384d7b9679c3d35be6495052e"
    "1d798a9fd086ba126ea44300e7f1ae93ca974640adc1af1b0173208dc2ca289e25";

QByteArray fb2WithCover()
{
    const QString cover = QString::fromLatin1(imageBytes("JPEG", 300, 450, QColor(200, 30, 30)).toBase64());
    return QStringLiteral(
               "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
               "<FictionBook xmlns=\"http://www.gribuser.ru/xml/fictionbook/2.0\" xmlns:l=\"http://www.w3.org/1999/xlink\">\n"
               "<description><title-info><genre>sf</genre>\n"
               "<author><first-name>Александр</first-name><last-name>Пушкин</last-name></author>\n"
               "<author><first-name>Second</first-name><last-name>Author</last-name></author>\n"
               "<book-title>Зимнее утро</book-title>\n"
               "<annotation><p>Аннотация <b>книги</b>.</p></annotation>\n"
               "<date value=\"1829-01-01\">1829</date>\n"
               "<coverpage><image l:href=\"#cover.jpg\"/></coverpage><lang>ru</lang></title-info>\n"
               "<document-info><id>doc-formats-0001</id></document-info>\n"
               "<publish-info><publisher>Издательство</publisher><year>2001</year><isbn>978-5-00000-000-0</isbn></publish-info>\n"
               "</description>\n"
               "<body><section><title><p>Глава</p></title><p>Мороз и солнце, день чудесный.</p></section></body>\n"
               "<binary id=\"cover.jpg\" content-type=\"image/jpeg\">%1</binary>\n"
               "</FictionBook>\n")
        .arg(cover)
        .toUtf8();
}

QByteArray qtPdf(const QString &title, const QString &creator)
{
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    QPdfWriter writer(&buffer);
    writer.setTitle(title);
    writer.setCreator(creator);
    writer.setPageSize(QPageSize(QPageSize::A5));
    QPainter painter(&writer);
    writer.setPageMargins(QMarginsF(0, 0, 0, 0));
    painter.fillRect(QRect(0, 0, writer.width(), writer.height()), Qt::red);
    writer.newPage();
    painter.fillRect(QRect(0, 0, writer.width(), writer.height()), Qt::blue);
    painter.end();
    return out;
}

} // namespace

class TestDocumentFormats : public QObject {
    Q_OBJECT

private slots:
    void formats();
    void language_data();
    void language();
    void fileNames_data();
    void fileNames();
    void folders();
    void junkTitles();
    void authors();
    void pdfClassic();
    void pdfXrefStream();
    void pdfIncrementalUpdate();
    void pdfXmpAndJunk();
    void pdfQtWriterAndCover();
    void djvu();
    void djvuCoverViaDdjvu();
    void bzz();
    void djvuBundled();
    void mobiRoundTrip_data();
    void mobiRoundTrip();
    void docx();
    void doc();
    void rtf();
    void chm();
    void garbage();
    void threads();
};

void TestDocumentFormats::formats()
{
    QCOMPARE(formatOfFile(QStringLiteral("a/b/Book.PDF")), QStringLiteral("pdf"));
    QCOMPARE(formatOfFile(QStringLiteral("x.djv")), QStringLiteral("djvu"));
    QCOMPARE(formatOfFile(QStringLiteral("x.djvu")), QStringLiteral("djvu"));
    QCOMPARE(formatOfFile(QStringLiteral("x.azw")), QStringLiteral("azw3"));
    QCOMPARE(formatOfFile(QStringLiteral("x.azw3")), QStringLiteral("azw3"));
    QCOMPARE(formatOfFile(QStringLiteral("x.prc")), QStringLiteral("mobi"));
    QCOMPARE(formatOfFile(QStringLiteral("x.mobi")), QStringLiteral("mobi"));
    QCOMPARE(formatOfFile(QStringLiteral("x.Docx")), QStringLiteral("docx"));
    QCOMPARE(formatOfFile(QStringLiteral("x.doc")), QStringLiteral("doc"));
    QCOMPARE(formatOfFile(QStringLiteral("x.rtf")), QStringLiteral("rtf"));
    QCOMPARE(formatOfFile(QStringLiteral("x.chm")), QStringLiteral("chm"));
    QCOMPARE(formatOfFile(QStringLiteral("x.fb2")), QString());
    QCOMPARE(formatOfFile(QStringLiteral("x.epub")), QString());
    QCOMPARE(formatOfFile(QStringLiteral("pdf")), QString());
    QCOMPARE(supportedFormats().size(), 8);
}

void TestDocumentFormats::language_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<QString>("language");
    QTest::newRow("ru") << QStringLiteral("Жизнь в средневековой деревне") << QStringLiteral("ru");
    QTest::newRow("be") << QStringLiteral("Беларуская мова і літаратура: ўсё") << QStringLiteral("be");
    QTest::newRow("be-no-ў") << QStringLiteral("Гісторыя беларускай літаратуры") << QStringLiteral("be");
    QTest::newRow("uk") << QStringLiteral("Історія України: їжа та ґанок") << QStringLiteral("uk");
    QTest::newRow("uk-і-only") << QStringLiteral("Кобзар і поезія") << QStringLiteral("uk");
    QTest::newRow("latin") << QStringLiteral("Learning DevOps") << QString();
    QTest::newRow("mixed-mostly-latin") << QStringLiteral("Kubernetes Up and Running, рус") << QString();
    QTest::newRow("empty") << QString() << QString();
    QTest::newRow("digits") << QStringLiteral("2024") << QString();
    QTest::newRow("serbian") << QStringLiteral("Његовање језика") << QString();
}

void TestDocumentFormats::language()
{
    QFETCH(QString, text);
    QFETCH(QString, language);
    QCOMPARE(guessLanguage(text), language);
}

void TestDocumentFormats::fileNames_data()
{
    QTest::addColumn<QString>("path");
    QTest::addColumn<QString>("title");
    QTest::addColumn<QStringList>("authors");
    QTest::addColumn<int>("year");
    QTest::addColumn<QString>("series");

    QTest::newRow("krief") << QStringLiteral("Krief Mikael - Learning DevOps, 2nd Edition - 2022.pdf")
                           << QStringLiteral("Learning DevOps, 2nd Edition") << QStringList{QStringLiteral("Krief Mikael")}
                           << 2022 << QString();
    QTest::newRow("gies") << QStringLiteral(
        "history/Гис Фр., Гис Дж. - Жизнь в средневековой деревне (Города и люди) - 2024.fb2")
                          << QStringLiteral("Жизнь в средневековой деревне")
                          << QStringList{QStringLiteral("Гис Фр."), QStringLiteral("Гис Дж.")} << 2024
                          << QStringLiteral("Города и люди");
    QTest::newRow("kubernetes") << QStringLiteral(
        "Burns B., Beda J., Hightower K., and Evenson L. - Kubernetes. Up and Running, 3rd Edition - 2022.pdf")
                                << QStringLiteral("Kubernetes. Up and Running, 3rd Edition")
                                << QStringList{QStringLiteral("Burns B."), QStringLiteral("Beda J."),
                                               QStringLiteral("Hightower K."), QStringLiteral("Evenson L.")}
                                << 2022 << QString();
    QTest::newRow("harris-folder") << QStringLiteral(
        "Хэррис Р. - Ловушка счастья. Перестаем переживать – начинаем жить (Психологический бестселлер) - 2022/book.pdf")
                                   << QStringLiteral("Ловушка счастья. Перестаем переживать – начинаем жить")
                                   << QStringList{QStringLiteral("Хэррис Р.")} << 2022
                                   << QStringLiteral("Психологический бестселлер");
    QTest::newRow("krug") << QStringLiteral("Стив Круг - Веб-Дизайн - 2008.PDF") << QStringLiteral("Веб-Дизайн")
                          << QStringList{QStringLiteral("Стив Круг")} << 2008 << QString();
    QTest::newRow("graeber") << QStringLiteral("Гребер Д. Долг. Первые 5000 лет истории. 2015.djvu")
                             << QStringLiteral("Гребер Д. Долг. Первые 5000 лет истории") << QStringList() << 2015
                             << QString();
    QTest::newRow("by") << QStringLiteral(
        "Turn the Ship Around_ A True Story of Turning Followers into Leaders by L. David Marquet.mobi")
                        << QStringLiteral("Turn the Ship Around: A True Story of Turning Followers into Leaders")
                        << QStringList{QStringLiteral("L. David Marquet")} << 0 << QString();
    QTest::newRow("torrents") << QStringLiteral("web_design_dmitriya_kirsanova_[torrents.ru].pdf")
                              << QStringLiteral("web design dmitriya kirsanova") << QStringList() << 0 << QString();
    QTest::newRow("numeric-id") << QStringLiteral("obman_i_provokatsii_v_malom_i_srednem_biznese_3752519.pdf")
                                << QStringLiteral("obman i provokatsii v malom i srednem biznese") << QStringList() << 0
                                << QString();
    QTest::newRow("img") << QStringLiteral("img001.pdf") << QStringLiteral("img001") << QStringList() << 0 << QString();
    QTest::newRow("leading-year") << QStringLiteral("1981_The_Atlas_Of_Middle-Earth.pdf")
                                  << QStringLiteral("The Atlas Of Middle-Earth") << QStringList() << 1981 << QString();
    QTest::newRow("wade") << QStringLiteral(
        "Paul Wade - Convict Conditioning 1,2 + The Super F.A.Q (2010)/Paul Wade - Convict Conditioning 1.pdf")
                          << QStringLiteral("Convict Conditioning 1") << QStringList{QStringLiteral("Paul Wade")} << 2010
                          << QString();
    QTest::newRow("folly") << QStringLiteral("Folly. Atlas of the Second World War.pdf")
                           << QStringLiteral("Folly. Atlas of the Second World War") << QStringList() << 0 << QString();
    QTest::newRow("tanenbaum") << QStringLiteral(
        "Таненбаум Э. - Современные операционные системы (Классика Computer Science) - 2015.pdf")
                               << QStringLiteral("Современные операционные системы")
                               << QStringList{QStringLiteral("Таненбаум Э.")} << 2015
                               << QStringLiteral("Классика Computer Science");
    QTest::newRow("title-dash-title") << QStringLiteral("Learning Python - Part 2.pdf")
                                      << QStringLiteral("Learning Python - Part 2") << QStringList() << 0 << QString();
    QTest::newRow("edition-parens") << QStringLiteral("Smith J. - Algorithms (3rd edition).pdf")
                                    << QStringLiteral("Algorithms (3rd edition)") << QStringList{QStringLiteral("Smith J.")}
                                    << 0 << QString();
    QTest::newRow("year-out-of-range") << QStringLiteral("Book 1234.pdf") << QStringLiteral("Book 1234")
                                       << QStringList() << 0 << QString();
    QTest::newRow("future-year") << QStringLiteral("Something - 2999.pdf") << QStringLiteral("Something - 2999")
                                 << QStringList() << 0 << QString();
    QTest::newRow("year-range") << QStringLiteral("Osprey - Men-at-Arms 251 Medieval Chinese Armies 1260-1520[Osprey MaA251].pdf")
                                << QStringLiteral("Men-at-Arms 251 Medieval Chinese Armies 1260-1520")
                                << QStringList{QStringLiteral("Osprey")} << 0 << QString();
    QTest::newRow("year-range-spaced") << QStringLiteral("The_French_Army_1914_-_1918.pdf")
                                       << QStringLiteral("The French Army 1914 - 1918") << QStringList() << 0 << QString();
    QTest::newRow("glued-initial") << QStringLiteral("С.Плохий - Чернобыль. История ядерной катастрофы (2021).pdf")
                                   << QStringLiteral("Чернобыль. История ядерной катастрофы")
                                   << QStringList{QStringLiteral("С.Плохий")} << 2021 << QString();
    QTest::newRow("translator") << QStringLiteral("Банников Ю.А. (пер.) - Радиация. Дозы, эффекты, риск - 1990.doc")
                                << QStringLiteral("Радиация. Дозы, эффекты, риск") << QStringList{QStringLiteral("Банников Ю.А.")}
                                << 1990 << QString();
    QTest::newRow("series-volume") << QStringLiteral(
        "Мир математики - Т.33 - И. Белда - Разум, машины и математика. Искусственный интеллект и его задачи - 2014.pdf")
                                   << QStringLiteral("Разум, машины и математика. Искусственный интеллект и его задачи")
                                   << QStringList{QStringLiteral("И. Белда")} << 2014 << QStringLiteral("Мир математики");
    QTest::newRow("bracket-year") << QStringLiteral("Пелевин В. - Чапаев и Пустота [1996].fb2")
                                  << QStringLiteral("Чапаев и Пустота") << QStringList{QStringLiteral("Пелевин В.")}
                                  << 1996 << QString();
}

void TestDocumentFormats::fileNames()
{
    QFETCH(QString, path);
    QFETCH(QString, title);
    QFETCH(QStringList, authors);
    QFETCH(int, year);
    QFETCH(QString, series);
    const NameInfo info = parseFileName(path);
    QCOMPARE(info.title, title);
    QCOMPARE(info.authors, authors);
    QCOMPARE(info.year, year);
    QCOMPARE(info.series, series);
    QCOMPARE(info.seriesNumber, series == QStringLiteral("Мир математики") ? 33 : 0);
}

void TestDocumentFormats::folders()
{
    // A junk file name takes the book data from its folder.
    NameInfo info = parseFileName(QStringLiteral("books/Стив Круг - Веб-Дизайн - 2008/img001.pdf"));
    QCOMPARE(info.title, QStringLiteral("Веб-Дизайн"));
    QCOMPARE(info.authors, QStringList{QStringLiteral("Стив Круг")});
    QCOMPARE(info.year, 2008);
    // A topic folder ("history") adds nothing.
    info = parseFileName(QStringLiteral("history/Some Book.pdf"));
    QCOMPARE(info.title, QStringLiteral("Some Book"));
    QVERIFY(info.authors.isEmpty());
    // Windows separators.
    info = parseFileName(QStringLiteral("a\\b\\Krief Mikael - Learning DevOps - 2022.pdf"));
    QCOMPARE(info.title, QStringLiteral("Learning DevOps"));
    QCOMPARE(parseFileName(QString()).title, QString());
}

void TestDocumentFormats::junkTitles()
{
    for (const char *junk : {"Microsoft Word - foo.doc", "untitled", "Untitled-1", "Document1", "layout 1", "book.indd",
                             "C:\\temp\\x.pdf", "12345", "thesis.dvi", "scan0001", "  ", "Без названия", "x.tex"}) {
        QVERIFY2(isJunkTitle(QString::fromUtf8(junk)), junk);
    }
    for (const char *good : {"Война и мир", "Learning DevOps", "1984: A Novel", "Kubernetes. Up and Running", "Pdf Tricks"}) {
        QVERIFY2(!isJunkTitle(QString::fromUtf8(good)), good);
    }
}

void TestDocumentFormats::authors()
{
    QCOMPARE(splitAuthors(QStringLiteral("Burns B., Beda J., and Evenson L.")),
             (QStringList{QStringLiteral("Burns B."), QStringLiteral("Beda J."), QStringLiteral("Evenson L.")}));
    QCOMPARE(splitAuthors(QStringLiteral("Smith, John")), QStringList{QStringLiteral("Smith, John")});
    QCOMPARE(splitAuthors(QStringLiteral("A B; C D")), (QStringList{QStringLiteral("A B"), QStringLiteral("C D")}));
    QCOMPARE(splitAuthors(QStringLiteral("Ильф И. и Петров Е.")),
             (QStringList{QStringLiteral("Ильф И."), QStringLiteral("Петров Е.")}));
    QCOMPARE(splitAuthors(QStringLiteral("John Smith & Jane Doe")),
             (QStringList{QStringLiteral("John Smith"), QStringLiteral("Jane Doe")}));
}

void TestDocumentFormats::pdfClassic()
{
    const Metadata meta = metadataOf(QStringLiteral("pdf"), classicPdf());
    QCOMPARE(meta.title, QStringLiteral("Война и мир"));
    QCOMPARE(meta.authors, QStringList{QStringLiteral("Lev (Leo) Tolstoy")});
    QCOMPARE(meta.annotation, QStringLiteral("A novel about 1812"));
    QCOMPARE(meta.keywords, QStringLiteral("war; peace"));
    QCOMPARE(meta.pageCount, 17);
    QCOMPARE(meta.language, QStringLiteral("ru"));
    QCOMPARE(meta.year, 2015);  // title + author present → creation year accepted
}

void TestDocumentFormats::pdfXrefStream()
{
    const Metadata meta = metadataOf(QStringLiteral("pdf"), xrefStreamPdf());
    QCOMPARE(meta.title, QStringLiteral("Kubernetes: Up and Running"));
    QCOMPARE(meta.authors,
             (QStringList{QStringLiteral("Burns B."), QStringLiteral("Beda J."), QStringLiteral("Hightower K.")}));
    QCOMPARE(meta.pageCount, 42);
    QCOMPARE(meta.keywords, QStringLiteral("k8s"));
    QCOMPARE(meta.year, 2022);
    QCOMPARE(meta.language, QString());  // Latin title: no guess
}

void TestDocumentFormats::pdfIncrementalUpdate()
{
    PdfBuilder pdf;
    pdf.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    pdf.object(2, "<< /Type /Pages /Kids [] /Count 1 >>");
    pdf.object(3, "<< /Title (Old title) >>");
    pdf.classicXref("/Root 1 0 R /Info 3 0 R");
    const QByteArray firstPart = pdf.data;
    const qint64 firstXref = firstPart.lastIndexOf("xref\n0 ");
    pdf.object(3, "<< /Title (New title) /Author (Some Body) >>");
    pdf.classicXref("/Root 1 0 R /Info 3 0 R /Prev " + QByteArray::number(firstXref), {3});
    const Metadata meta = metadataOf(QStringLiteral("pdf"), pdf.data);
    QCOMPARE(meta.title, QStringLiteral("New title"));
    QCOMPARE(meta.authors, QStringList{QStringLiteral("Some Body")});
    QCOMPARE(meta.pageCount, 1);
    QCOMPARE(meta.year, 0);  // no CreationDate
}

void TestDocumentFormats::pdfXmpAndJunk()
{
    const QByteArray xmp =
        "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>"
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
        "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\""
        " xmp:CreateDate=\"2011-05-01T10:00:00Z\">"
        "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Настоящее название</rdf:li></rdf:Alt></dc:title>"
        "<dc:creator><rdf:Seq><rdf:li>Иван Петров</rdf:li><rdf:li>Пётр Иванов</rdf:li></rdf:Seq></dc:creator>"
        "</rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>";
    PdfBuilder pdf;
    pdf.object(1, "<< /Type /Catalog /Pages 2 0 R /Metadata 4 0 R >>");
    pdf.object(2, "<< /Type /Pages /Kids [] /Count 5 >>");
    pdf.object(3, "<< /Title (Microsoft Word - foo.doc) /Author (Administrator) /CreationDate (D:2011) >>");
    pdf.streamObject(4, "<< /Type /Metadata /Subtype /XML /Length 5 0 R >>", xmp);
    pdf.object(5, QByteArray::number(xmp.size()));
    pdf.classicXref("/Root 1 0 R /Info 3 0 R");
    Metadata meta = metadataOf(QStringLiteral("pdf"), pdf.data);
    QCOMPARE(meta.title, QStringLiteral("Настоящее название"));
    QCOMPARE(meta.authors, (QStringList{QStringLiteral("Иван Петров"), QStringLiteral("Пётр Иванов")}));
    QCOMPARE(meta.language, QStringLiteral("ru"));
    QCOMPARE(meta.year, 2011);

    // Junk only: empty title, no year.
    PdfBuilder junk;
    junk.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    junk.object(2, "<< /Type /Pages /Kids [] /Count 5 >>");
    junk.object(3, "<< /Title (book_final.indd) /Author (user) /CreationDate (D:2011) >>");
    junk.classicXref("/Root 1 0 R /Info 3 0 R");
    meta = metadataOf(QStringLiteral("pdf"), junk.data);
    QCOMPARE(meta.title, QString());
    QVERIFY(meta.authors.isEmpty());
    QCOMPARE(meta.year, 0);
    QCOMPARE(meta.pageCount, 5);

    // cp1251 bytes in a PDF string (broken Russian producers).
    PdfBuilder legacy;
    legacy.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    legacy.object(2, "<< /Type /Pages /Kids [] /Count 1 >>");
    legacy.object(3, "<< /Title (" + cp1251(QStringLiteral("Мастер и Маргарита")) + ") >>");
    legacy.classicXref("/Root 1 0 R /Info 3 0 R");
    QCOMPARE(metadataOf(QStringLiteral("pdf"), legacy.data).title, QStringLiteral("Мастер и Маргарита"));
}

void TestDocumentFormats::pdfQtWriterAndCover()
{
    const QByteArray pdf = qtPdf(QStringLiteral("Written by Qt"), QStringLiteral("libkeeper tests"));
    const Metadata meta = metadataOf(QStringLiteral("pdf"), pdf);
    QCOMPARE(meta.title, QStringLiteral("Written by Qt"));
    QCOMPARE(meta.pageCount, 2);
    if (!hasPdfRenderer()) {
        QVERIFY(coverOf(QStringLiteral("pdf"), pdf).isEmpty());
        QSKIP("built without QtPdf");
    }
    const QByteArray cover = coverOf(QStringLiteral("pdf"), pdf, 300);
    QVERIFY(!cover.isEmpty());
    QImage image;
    QVERIFY(image.loadFromData(cover, "JPEG"));
    QCOMPARE(qMax(image.width(), image.height()), 300);
    QVERIFY(image.height() > image.width());  // A5 portrait
    const QColor pixel = image.pixelColor(image.width() / 2, image.height() / 2);
    QVERIFY2(pixel.red() > 200 && pixel.green() < 60, qPrintable(pixel.name()));
    // QtPdf also reads files the native parser cannot (garbage after a valid PDF breaks startxref).
    QByteArray broken = pdf;
    broken.replace("startxref", "startxxxx");
    const Metadata repaired = metadataOf(QStringLiteral("pdf"), broken);
    QCOMPARE(repaired.pageCount, 2);
    QCOMPARE(repaired.title, QStringLiteral("Written by Qt"));
}

void TestDocumentFormats::djvu()
{
    const QByteArray annotation = "(background #ffffff)\n(metadata (Title \"\\320\\222\\320\\276\\320\\271\\320\\275\\320\\260 "
                                  "\\\"1\\\"\") (author \"Lev Tolstoy and Sofia Tolstaya\") (year \"1869\") "
                                  "(publisher \"Pub\") (isbn \"978-1\"))";
    const Metadata meta = metadataOf(QStringLiteral("djvu"), singlePageDjvu(annotation));
    QCOMPARE(meta.title, QStringLiteral("Война \"1\""));
    QCOMPARE(meta.authors, (QStringList{QStringLiteral("Lev Tolstoy"), QStringLiteral("Sofia Tolstaya")}));
    QCOMPARE(meta.year, 1869);
    QCOMPARE(meta.publisher, QStringLiteral("Pub"));
    QCOMPARE(meta.isbn, QStringLiteral("978-1"));
    QCOMPARE(meta.pageCount, 1);
    QCOMPARE(meta.language, QStringLiteral("ru"));
    // No annotation: only the page count.
    const Metadata plain = metadataOf(QStringLiteral("djvu"), singlePageDjvu("(background #ffffff)"));
    QCOMPARE(plain.title, QString());
    QCOMPARE(plain.pageCount, 1);
}

void TestDocumentFormats::djvuCoverViaDdjvu()
{
#ifdef Q_OS_UNIX
    // A fake ddjvu in PATH checks the external-tool plumbing (arguments, temp files, PPM → JPEG).
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString script = dir.filePath(QStringLiteral("ddjvu"));
    QFile file(script);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("#!/bin/sh\n"
               "for last; do :; done\n"
               "case \"$*\" in *-format=ppm*-page=1*-size=200x200*) ;; *) exit 1 ;; esac\n"
               "printf 'P6\\n4 6\\n255\\n' > \"$last\"\n"
               "i=0; while [ $i -lt 24 ]; do printf '\\377\\000\\000' >> \"$last\"; i=$((i+1)); done\n");
    file.close();
    file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    const QByteArray oldPath = qgetenv("PATH");
    qputenv("PATH", dir.path().toLocal8Bit() + ":" + oldPath);
    QCOMPARE(ddjvuExecutable(), script);
    const QByteArray cover = coverOf(QStringLiteral("djvu"), singlePageDjvu("(background #ffffff)"), 200);
    qputenv("PATH", oldPath);
    QImage image;
    QVERIFY(image.loadFromData(cover, "JPEG"));
    QCOMPARE(image.size(), QSize(4, 6));
    QVERIFY(image.pixelColor(1, 1).red() > 200);
    // Not a DjVu file: no tool call, no cover.
    QVERIFY(coverOf(QStringLiteral("djvu"), QByteArray("garbage")).isEmpty());
#else
    QSKIP("POSIX shell needed");
#endif
}

void TestDocumentFormats::bzz()
{
    // Robustness: garbage never crashes and yields no (or partial) output.
    QRandomGenerator random(42);
    for (int i = 0; i < 200; ++i) {
        QByteArray data(int(random.bounded(1, 300)), '\0');
        for (char &c : data) {
            c = char(random.bounded(256));
        }
        (void)bzzDecode(data);
    }
    QVERIFY(bzzDecode(QByteArray()).isEmpty());
    // Real BZZ streams produced by djvulibre: an ANTz chunk and a DIRM tail.
    const QByteArray antz = bzzDecode(QByteArray::fromHex(kAntzSample));
    QVERIFY2(antz.startsWith("(metadata\n\t(CreationDate \"2012-12-25 01:30:31+07:00\")"), antz.constData());
    QVERIFY(antz.contains("pdf2djvu 0.5.2"));
    const QByteArray dirm = bzzDecode(QByteArray::fromHex(kDirmSample));
    QCOMPARE(dirm.size(), 239);
    QCOMPARE(dirm.mid(36, 12), QByteArray::fromHex("000101010101010101010101"));
    QVERIFY(dirm.contains("obl1_0001.djvu"));
    // Truncated stream: no crash, no complete block.
    QVERIFY(bzzDecode(QByteArray::fromHex(kDirmSample).left(40)).size() < 239);
}

void TestDocumentFormats::djvuBundled()
{
    // DJVM: DIRM (12 components: 1 shared include + 11 pages) + components; the include holds the
    // metadata, the first page an ANTz chunk.
    QList<QByteArray> components;
    const QByteArray shared =
        "DJVI" + iffChunk("ANTa", "(metadata (title \"Shared title\") (author \"Ivanov I.\") (year \"1932\"))");
    components << "FORM" + be32(quint32(shared.size())) + shared;
    for (int i = 0; i < 11; ++i) {
        QByteArray body = "DJVU" + iffChunk("INFO", QByteArray::fromHex("006400960018640016") + char(1));
        if (i == 0) {
            body += iffChunk("ANTz", QByteArray::fromHex(kAntzSample));
        }
        components << "FORM" + be32(quint32(body.size())) + body;
    }
    const QByteArray bzz = QByteArray::fromHex(kDirmSample);
    const qint64 dirmSize = 3 + 4 * 12 + bzz.size();
    qint64 offset = 4 + 12 + 8 + dirmSize + (dirmSize % 2);
    QByteArray dirm = QByteArray::fromHex("81000c");
    for (const QByteArray &component : components) {
        dirm += be32(quint32(offset));
        offset += component.size() + (component.size() % 2);
    }
    dirm += bzz;
    QByteArray body = "DJVM" + iffChunk("DIRM", dirm);
    for (const QByteArray &component : components) {
        body += component;
        if (component.size() % 2) {
            body += '\0';
        }
    }
    const QByteArray file = "AT&TFORM" + be32(quint32(body.size())) + body;
    const Metadata meta = metadataOf(QStringLiteral("djvu"), file);
    QCOMPARE(meta.pageCount, 11);
    QCOMPARE(meta.title, QStringLiteral("Shared title"));
    QCOMPARE(meta.authors, QStringList{QStringLiteral("Ivanov I.")});
    QCOMPARE(meta.year, 1932);
}

void TestDocumentFormats::mobiRoundTrip_data()
{
    QTest::addColumn<QString>("format");
    QTest::newRow("azw3") << QStringLiteral("azw3");
    QTest::newRow("mobi") << QStringLiteral("mobi");
}

void TestDocumentFormats::mobiRoundTrip()
{
    QFETCH(QString, format);
    QString error;
    const QByteArray book = EbookConverter::convert(fb2WithCover(), QStringLiteral("fb2"), format, nullptr, &error);
    QVERIFY2(!book.isEmpty(), qPrintable(error));
    QElapsedTimer timer;
    timer.start();
    const Metadata meta = metadataOf(format, book);
    QVERIFY(timer.elapsed() < 200);
    QCOMPARE(meta.title, QStringLiteral("Зимнее утро"));
    QCOMPARE(meta.authors, (QStringList{QStringLiteral("Александр Пушкин"), QStringLiteral("Second Author")}));
    QCOMPARE(meta.language, QStringLiteral("ru"));
    QCOMPARE(meta.publisher, QStringLiteral("Издательство"));
    QCOMPARE(meta.isbn, QStringLiteral("978-5-00000-000-0"));
    QVERIFY2(meta.annotation.contains(QStringLiteral("Аннотация книги")), qPrintable(meta.annotation));
    QVERIFY(meta.year == 1829 || meta.year == 2001);
    const QByteArray cover = coverOf(format, book, 600);
    QVERIFY(!cover.isEmpty());
    QImage image;
    QVERIFY(image.loadFromData(cover));
    QCOMPARE(image.size(), QSize(300, 450));
    QVERIFY(image.pixelColor(10, 10).red() > 150);
    const QByteArray small = coverOf(format, book, 100);
    QVERIFY(image.loadFromData(small));
    QCOMPARE(qMax(image.width(), image.height()), 100);
}

void TestDocumentFormats::docx()
{
    const QByteArray core =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\""
        " xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:dcterms=\"http://purl.org/dc/terms/\""
        " xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">"
        "<dc:title>Отчёт о работе</dc:title><dc:subject>Тема</dc:subject><dc:creator>Иван Петров</dc:creator>"
        "<cp:keywords>отчёт, работа</cp:keywords><dc:language>ru-RU</dc:language>"
        "<cp:lastModifiedBy>Someone</cp:lastModifiedBy>"
        "<dcterms:created xsi:type=\"dcterms:W3CDTF\">2019-04-02T10:00:00Z</dcterms:created></cp:coreProperties>";
    const QByteArray app = "<?xml version=\"1.0\"?><Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\">"
                           "<Pages>12</Pages></Properties>";
    QString error;
    const QByteArray docx = ZipWriter::archive({{QStringLiteral("[Content_Types].xml"), "<Types/>", false},
                                                {QStringLiteral("docProps/core.xml"), core, false},
                                                {QStringLiteral("docProps/app.xml"), app, false},
                                                {QStringLiteral("docProps/thumbnail.jpeg"),
                                                 imageBytes("JPEG", 120, 160, QColor(20, 200, 20)), false},
                                                {QStringLiteral("word/document.xml"), "<w:document/>", false}},
                                               &error);
    QVERIFY2(!docx.isEmpty(), qPrintable(error));
    const Metadata meta = metadataOf(QStringLiteral("docx"), docx);
    QCOMPARE(meta.title, QStringLiteral("Отчёт о работе"));
    QCOMPARE(meta.authors, QStringList{QStringLiteral("Иван Петров")});
    QCOMPARE(meta.language, QStringLiteral("ru"));
    QCOMPARE(meta.keywords, QStringLiteral("отчёт, работа"));
    QCOMPARE(meta.annotation, QStringLiteral("Тема"));
    QCOMPARE(meta.year, 2019);
    QCOMPARE(meta.pageCount, 12);
    const QByteArray cover = coverOf(QStringLiteral("docx"), docx, 600);
    QImage image;
    QVERIFY(image.loadFromData(cover));
    QCOMPARE(image.size(), QSize(120, 160));
    // From a real file (ZipReader::openFile path).
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("x.docx")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(docx);
    file.close();
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(readMetadata(QStringLiteral("docx"), &file).title, QStringLiteral("Отчёт о работе"));
}

void TestDocumentFormats::doc()
{
    const QByteArray cfb = compoundFile(summaryInformation(QStringLiteral("Курсовая работа"),
                                                           QStringLiteral("Петров П.П."), QStringLiteral("Экономика"), 1251));
    Metadata meta = metadataOf(QStringLiteral("doc"), cfb);
    QCOMPARE(meta.title, QStringLiteral("Курсовая работа"));
    QCOMPARE(meta.authors, QStringList{QStringLiteral("Петров П.П.")});
    QCOMPARE(meta.annotation, QStringLiteral("Экономика"));
    QCOMPARE(meta.language, QStringLiteral("ru"));
    QCOMPARE(meta.year, 2010);
    QCOMPARE(meta.pageCount, 123);
    // UTF-8 code page, junk author.
    meta = metadataOf(QStringLiteral("doc"),
                      compoundFile(summaryInformation(QStringLiteral("English text"), QStringLiteral("Admin"),
                                                      QString(), 65001)));
    QCOMPARE(meta.title, QStringLiteral("English text"));
    QVERIFY(meta.authors.isEmpty());
    QCOMPARE(meta.year, 0);  // no author → creation date is not a publication year
    // An RTF named .doc is read as RTF.
    QCOMPARE(metadataOf(QStringLiteral("doc"), "{\\rtf1{\\info{\\title Disguised}}}").title, QStringLiteral("Disguised"));
}

void TestDocumentFormats::rtf()
{
    const QByteArray rtf = "{\\rtf1\\ansi\\ansicpg1251\\deff0{\\fonttbl{\\f0\\fcharset204 Times New Roman;}}"
                           "{\\stylesheet{\\s0 Normal;}}"
                           "{\\info{\\title \\'cf\\'f0\\'e8\\'e2\\'e5\\'f2 \\{x\\}}"
                           "{\\author Ivan \\u1055?\\u1077?\\u1090?\\u1088?\\u1086?\\u1074?}"
                           "{\\operator Someone Else}{\\subject About\\par things}{\\keywords k1, k2}"
                           "{\\creatim\\yr2015\\mo3\\dy1\\hr10\\min5}{\\*\\company ACME}}"
                           "\\pard Hello \\'e2\\'f1\\'e5\\'ec\\par}";
    const Metadata meta = metadataOf(QStringLiteral("rtf"), rtf);
    QCOMPARE(meta.title, QStringLiteral("Привет {x}"));
    QCOMPARE(meta.authors, QStringList{QStringLiteral("Ivan Петров")});
    QCOMPARE(meta.annotation, QStringLiteral("About things"));
    QCOMPARE(meta.keywords, QStringLiteral("k1, k2"));
    QCOMPARE(meta.year, 2015);
    QCOMPARE(meta.language, QStringLiteral("ru"));
    // \uc0 and no \info.
    QCOMPARE(metadataOf(QStringLiteral("rtf"), "{\\rtf1\\ansi Text only}").title, QString());
    QCOMPARE(metadataOf(QStringLiteral("rtf"), "{\\rtf1{\\info{\\title \\uc0\\u1040\\u1041}}}").title, QStringLiteral("АБ"));
    QCOMPARE(metadataOf(QStringLiteral("rtf"), "not rtf").title, QString());
}

void TestDocumentFormats::chm()
{
    Metadata meta = metadataOf(QStringLiteral("chm"), chmFile(cp1251(QStringLiteral("Справочник по C++")), 0x0419));
    QCOMPARE(meta.title, QStringLiteral("Справочник по C++"));
    QCOMPARE(meta.language, QStringLiteral("ru"));
    meta = metadataOf(QStringLiteral("chm"), chmFile("Qt Reference", 0x0409));
    QCOMPARE(meta.title, QStringLiteral("Qt Reference"));
    QCOMPARE(meta.language, QStringLiteral("en"));
}

void TestDocumentFormats::garbage()
{
    QString error;
    const QList<QPair<QString, QByteArray>> samples = {
        {QStringLiteral("pdf"), classicPdf()},
        {QStringLiteral("pdf"), xrefStreamPdf()},
        {QStringLiteral("djvu"), singlePageDjvu("(metadata (title \"x\"))")},
        {QStringLiteral("azw3"), EbookConverter::convert(fb2WithCover(), QStringLiteral("fb2"), QStringLiteral("azw3"), nullptr, &error)},
        {QStringLiteral("mobi"), EbookConverter::convert(fb2WithCover(), QStringLiteral("fb2"), QStringLiteral("mobi"), nullptr, &error)},
        {QStringLiteral("doc"), compoundFile(summaryInformation(QStringLiteral("T"), QStringLiteral("A"), QString(), 1251))},
        {QStringLiteral("rtf"), QByteArray("{\\rtf1{\\info{\\title T}{\\author A}}}")},
        {QStringLiteral("chm"), chmFile("Title", 0x409)},
    };
    QRandomGenerator random(7);
    for (const auto &sample : samples) {
        for (const QString &format : supportedFormats()) {
            (void)metadataOf(format, QByteArray());
            (void)metadataOf(format, sample.second.left(100));
        }
        // Truncations and random byte flips.
        for (int i = 0; i < 60; ++i) {
            QByteArray damaged = sample.second;
            if (i % 2) {
                damaged.truncate(int(random.bounded(qMax<qsizetype>(1, damaged.size()))));
            } else {
                for (int k = 0; k < 8; ++k) {
                    damaged[int(random.bounded(damaged.size()))] = char(random.bounded(256));
                }
            }
            (void)metadataOf(sample.first, damaged);
            if (sample.first != QLatin1String("pdf") && sample.first != QLatin1String("djvu")) {
                (void)coverOf(sample.first, damaged);
            }
        }
    }
    QBuffer closed;
    QCOMPARE(readMetadata(QStringLiteral("pdf"), &closed).title, QString());
    QCOMPARE(readMetadata(QStringLiteral("pdf"), nullptr).title, QString());
}

void TestDocumentFormats::threads()
{
    const QByteArray pdf = qtPdf(QStringLiteral("Threaded"), QStringLiteral("libkeeper"));
    QString error;
    const QByteArray azw3 = EbookConverter::convert(fb2WithCover(), QStringLiteral("fb2"), QStringLiteral("azw3"), nullptr, &error);
    std::atomic<int> failures{0};
    QList<QThread *> threads;
    for (int t = 0; t < 6; ++t) {
        threads.append(QThread::create([&, t] {
            for (int i = 0; i < 10; ++i) {
                if (metadataOf(QStringLiteral("pdf"), pdf).title != QLatin1String("Threaded")) {
                    ++failures;
                }
                if (metadataOf(QStringLiteral("azw3"), azw3).title != QStringLiteral("Зимнее утро")) {
                    ++failures;
                }
                if (hasPdfRenderer() && (t + i) % 3 == 0 && coverOf(QStringLiteral("pdf"), pdf, 100).isEmpty()) {
                    ++failures;
                }
            }
        }));
    }
    for (QThread *thread : threads) {
        thread->start();
    }
    for (QThread *thread : threads) {
        thread->wait();
        delete thread;
    }
    QCOMPARE(failures.load(), 0);
}

int main(int argc, char **argv)
{
    QLoggingCategory::setFilterRules(QStringLiteral("qt.gui.imageio.jpeg=false"));
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QGuiApplication app(argc, argv);
    TestDocumentFormats test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_document_formats.moc"
