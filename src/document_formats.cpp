#include "document_formats.h"

#include "book_content.h"
#include "mobi_utils.h"
#include "zip_reader.h"

#include <QBuffer>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QPainter>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QTemporaryDir>
#include <QXmlStreamReader>

#include <zlib.h>

#include <QSet>

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

#ifdef LIBKEEPER_HAS_QTPDF
#include <QMutex>
#include <QPdfDocument>
#include <QPdfSelection>
#endif

namespace DocumentFormats {

namespace {

const int kMaxAnnotationLength = 4000;

// ---------------------------------------------------------------------------------------------
// Common helpers

QByteArray readAt(QIODevice *device, qint64 pos, qint64 length)
{
    if (!device || pos < 0 || length <= 0) {
        return {};
    }
    const qint64 size = device->size();
    if (size > 0) {
        if (pos >= size) {
            return {};
        }
        length = qMin(length, size - pos);
    }
    if (!device->seek(pos)) {
        return {};
    }
    return device->read(length);
}

quint32 be16(const QByteArray &d, qsizetype at)
{
    if (at < 0 || at + 2 > d.size()) {
        return 0;
    }
    const auto *p = reinterpret_cast<const uchar *>(d.constData() + at);
    return (quint32(p[0]) << 8) | p[1];
}

quint32 be32(const QByteArray &d, qsizetype at)
{
    if (at < 0 || at + 4 > d.size()) {
        return 0;
    }
    const auto *p = reinterpret_cast<const uchar *>(d.constData() + at);
    return (quint32(p[0]) << 24) | (quint32(p[1]) << 16) | (quint32(p[2]) << 8) | p[3];
}

quint32 le16(const QByteArray &d, qsizetype at)
{
    if (at < 0 || at + 2 > d.size()) {
        return 0;
    }
    const auto *p = reinterpret_cast<const uchar *>(d.constData() + at);
    return quint32(p[0]) | (quint32(p[1]) << 8);
}

quint32 le32(const QByteArray &d, qsizetype at)
{
    if (at < 0 || at + 4 > d.size()) {
        return 0;
    }
    const auto *p = reinterpret_cast<const uchar *>(d.constData() + at);
    return quint32(p[0]) | (quint32(p[1]) << 8) | (quint32(p[2]) << 16) | (quint32(p[3]) << 24);
}

quint64 le64(const QByteArray &d, qsizetype at)
{
    return quint64(le32(d, at)) | (quint64(le32(d, at + 4)) << 32);
}

const char16_t kCp1251High[128] = {
    0x0402, 0x0403, 0x201A, 0x0453, 0x201E, 0x2026, 0x2020, 0x2021, 0x20AC, 0x2030, 0x0409, 0x2039, 0x040A, 0x040C,
    0x040B, 0x040F, 0x0452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0xFFFD, 0x2122, 0x0459, 0x203A,
    0x045A, 0x045C, 0x045B, 0x045F, 0x00A0, 0x040E, 0x045E, 0x0408, 0x00A4, 0x0490, 0x00A6, 0x00A7, 0x0401, 0x00A9,
    0x0404, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x0407, 0x00B0, 0x00B1, 0x0406, 0x0456, 0x0491, 0x00B5, 0x00B6, 0x00B7,
    0x0451, 0x2116, 0x0454, 0x00BB, 0x0458, 0x0405, 0x0455, 0x0457};

const char16_t kCp1252High[32] = {0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
                                  0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
                                  0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
                                  0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178};

// Windows code page → text. Uses QStringDecoder (ICU) and built-in tables for 1251/1252.
QString decodeCodepage(const QByteArray &bytes, int codepage)
{
    if (codepage == 65001) {
        return QString::fromUtf8(bytes);
    }
    if (codepage == 1200) {
        return QString::fromUtf16(reinterpret_cast<const char16_t *>(bytes.constData()), bytes.size() / 2);
    }
    if (codepage == 1251 || codepage == 1252 || codepage <= 0) {
        QString out;
        out.reserve(bytes.size());
        for (const char ch : bytes) {
            const uchar c = uchar(ch);
            if (c < 0x80) {
                out += QChar(c);
            } else if (codepage == 1251) {
                out += c >= 0xC0 ? QChar(char16_t(0x0410 + (c - 0xC0))) : QChar(kCp1251High[c - 0x80]);
            } else {
                out += c < 0xA0 ? QChar(kCp1252High[c - 0x80]) : QChar(c);
            }
        }
        return out;
    }
    const QByteArray name = codepage == 20866 ? QByteArray("KOI8-R")
                            : codepage == 866 ? QByteArray("IBM866")
                            : codepage == 10007 ? QByteArray("x-mac-cyrillic")
                                                : "windows-" + QByteArray::number(codepage);
    QStringDecoder decoder(name.constData());
    if (!decoder.isValid()) {
        return decodeCodepage(bytes, 1252);
    }
    return decoder.decode(bytes);
}

bool isValidUtf8(const QByteArray &bytes)
{
    const auto *p = reinterpret_cast<const uchar *>(bytes.constData());
    const qsizetype n = bytes.size();
    for (qsizetype i = 0; i < n;) {
        const uchar c = p[i];
        int extra = 0;
        if (c < 0x80) {
            ++i;
            continue;
        } else if (c >= 0xC2 && c <= 0xDF) {
            extra = 1;
        } else if (c >= 0xE0 && c <= 0xEF) {
            extra = 2;
        } else if (c >= 0xF0 && c <= 0xF4) {
            extra = 3;
        } else {
            return false;
        }
        if (i + extra >= n) {
            return false;
        }
        for (int k = 1; k <= extra; ++k) {
            if ((p[i + k] & 0xC0) != 0x80) {
                return false;
            }
        }
        i += extra + 1;
    }
    return true;
}

bool hasHighBytes(const QByteArray &bytes)
{
    return std::any_of(bytes.cbegin(), bytes.cend(), [](char c) { return uchar(c) >= 0x80; });
}

// Heuristic: 8-bit text whose high bytes are Cyrillic letters in cp1251 (runs of 0xC0-0xFF,
// which Latin-1 accented text practically never has).
bool looksLikeCp1251(const QByteArray &bytes)
{
    int high = 0;
    int letters = 0;
    int run = 0;
    int maxRun = 0;
    for (const char ch : bytes) {
        const uchar c = uchar(ch);
        if (c >= 0x80) {
            ++high;
            if (c >= 0xC0 || c == 0xA8 || c == 0xB8 || c == 0xB2 || c == 0xB3 || c == 0xA1 || c == 0xA2
                || c == 0xAA || c == 0xBA || c == 0xAF || c == 0xBF) {
                ++letters;
                maxRun = qMax(maxRun, ++run);
                continue;
            }
        }
        run = 0;
    }
    return high > 0 && letters * 10 >= high * 9 && maxRun >= 3;
}

// 8-bit text of unknown encoding: UTF-8 when valid, cp1251 when it looks Cyrillic, else the default.
QString decode8bit(const QByteArray &bytes, int defaultCodepage = 1252)
{
    if (!hasHighBytes(bytes)) {
        return QString::fromLatin1(bytes);
    }
    if (isValidUtf8(bytes)) {
        return QString::fromUtf8(bytes);
    }
    if (defaultCodepage != 1251 && looksLikeCp1251(bytes)) {
        return decodeCodepage(bytes, 1251);
    }
    return decodeCodepage(bytes, defaultCodepage);
}

QString cleanText(const QString &text)
{
    QString out;
    out.reserve(text.size());
    for (const QChar c : text) {
        if (c == QChar(0xFFFD) || c == QChar(0xFEFF) || (c.category() == QChar::Other_Control)) {
            out += c == QChar(0) || c == QChar(0xFEFF) || c == QChar(0xFFFD) ? QString() : QStringLiteral(" ");
            continue;
        }
        out += c;
    }
    return out.simplified();
}

int maxYear()
{
    static const int year = QDate::currentDate().year() + 1;
    return year;
}

bool isPlausibleYear(int year)
{
    return year >= 1450 && year <= maxYear();
}

// First plausible 4-digit year in a date-like string ("D:20150312", "2015-03-12T...", "1999").
int yearOf(const QString &text)
{
    static const QRegularExpression re(QStringLiteral("(?<!\\d)(\\d{4})(?!\\d)|^D:(\\d{4})"));
    auto it = re.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        const int year = (m.captured(1).isEmpty() ? m.captured(2) : m.captured(1)).toInt();
        if (isPlausibleYear(year)) {
            return year;
        }
    }
    return 0;
}

QString lcidToLanguage(quint32 lcid)
{
    switch (lcid & 0x3ff) {
    case 0x01: return QStringLiteral("ar");
    case 0x02: return QStringLiteral("bg");
    case 0x03: return QStringLiteral("ca");
    case 0x04: return QStringLiteral("zh");
    case 0x05: return QStringLiteral("cs");
    case 0x06: return QStringLiteral("da");
    case 0x07: return QStringLiteral("de");
    case 0x08: return QStringLiteral("el");
    case 0x09: return QStringLiteral("en");
    case 0x0a: return QStringLiteral("es");
    case 0x0b: return QStringLiteral("fi");
    case 0x0c: return QStringLiteral("fr");
    case 0x0d: return QStringLiteral("he");
    case 0x0e: return QStringLiteral("hu");
    case 0x10: return QStringLiteral("it");
    case 0x11: return QStringLiteral("ja");
    case 0x12: return QStringLiteral("ko");
    case 0x13: return QStringLiteral("nl");
    case 0x14: return QStringLiteral("no");
    case 0x15: return QStringLiteral("pl");
    case 0x16: return QStringLiteral("pt");
    case 0x18: return QStringLiteral("ro");
    case 0x19: return QStringLiteral("ru");
    case 0x1a: return QStringLiteral("hr");
    case 0x1b: return QStringLiteral("sk");
    case 0x1d: return QStringLiteral("sv");
    case 0x1f: return QStringLiteral("tr");
    case 0x22: return QStringLiteral("uk");
    case 0x23: return QStringLiteral("be");
    case 0x24: return QStringLiteral("sl");
    case 0x25: return QStringLiteral("et");
    case 0x26: return QStringLiteral("lv");
    case 0x27: return QStringLiteral("lt");
    case 0x2b: return QStringLiteral("hy");
    case 0x37: return QStringLiteral("ka");
    case 0x3f: return QStringLiteral("kk");
    default: return {};
    }
}

int lcidCodepage(quint32 lcid)
{
    switch (lcid & 0x3ff) {
    case 0x02: case 0x19: case 0x22: case 0x23: case 0x3f: case 0x2c: case 0x43: return 1251;
    case 0x1a: return (lcid >> 10) == 3 || (lcid >> 10) == 7 ? 1251 : 1250;
    case 0x05: case 0x0e: case 0x15: case 0x18: case 0x1b: case 0x24: case 0x1c: return 1250;
    case 0x08: return 1253;
    case 0x1f: return 1254;
    case 0x0d: return 1255;
    case 0x01: return 1256;
    case 0x25: case 0x26: case 0x27: return 1257;
    case 0x04: return (lcid >> 10) == 1 ? 950 : 936;
    case 0x11: return 932;
    case 0x12: return 949;
    default: return 1252;
    }
}

// "ru-RU", "rus", "RU", "Russian" → "ru"; "" when not recognizable.
QString normalizeLanguage(const QString &value)
{
    QString lang = value.trimmed().toLower();
    if (lang.isEmpty()) {
        return {};
    }
    const qsizetype cut = lang.indexOf(QRegularExpression(QStringLiteral("[-_ ;,]")));
    if (cut > 0) {
        lang.truncate(cut);
    }
    static const QHash<QString, QString> names = {
        {QStringLiteral("russian"), QStringLiteral("ru")},   {QStringLiteral("русский"), QStringLiteral("ru")},
        {QStringLiteral("english"), QStringLiteral("en")},   {QStringLiteral("belarusian"), QStringLiteral("be")},
        {QStringLiteral("ukrainian"), QStringLiteral("uk")}, {QStringLiteral("german"), QStringLiteral("de")},
        {QStringLiteral("french"), QStringLiteral("fr")},    {QStringLiteral("bel"), QStringLiteral("be")},
        {QStringLiteral("ukr"), QStringLiteral("uk")},       {QStringLiteral("eng"), QStringLiteral("en")},
        {QStringLiteral("rus"), QStringLiteral("ru")},
    };
    if (names.contains(lang)) {
        return names.value(lang);
    }
    if (lang.size() == 3) {
        lang = Mobi::iso639_1(lang);
    }
    // Languages books are realistically written in; anything else is a broken tag.
    static const QStringList known = QStringLiteral(
        "af am ar az be bg bn bo bs ca cs cy da de el en eo es et eu fa fi fr ga gl gu he hi hr hu hy id is it ja ka "
        "kk km kn ko ku ky la lb lo lt lv mk ml mn mr ms mt my nb ne nl nn no pa pl ps pt ro ru sa si sk sl so sq sr "
        "sv sw ta te tg th tk tl tr tt ug uk ur uz vi yi zh").split(QLatin1Char(' '));
    return known.contains(lang) ? lang : QString();
}

bool isJunkAuthor(const QString &author)
{
    static const QRegularExpression junk(
        QStringLiteral("^(admin|administrator|администратор|user|пользователь|owner|владелец|author|автор|"
                       "unknown|неизвестный|неизвестен|customer|guest|home|default|microsoft|root|test|"
                       "comp|pc|work|office|сотрудник|client|anonymous|аноним|none|null|n/?a|[\\W\\d_]*)$|\\d"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression tool(
        QStringLiteral("\\b(adobe|acrobat|abbyy|finereader|pdf|latex|tex|scanner|epson|canon|xerox|kyocera|"
                       "microsoft|calibre|word|corel|quark|indesign|ghostscript|djvu|\\.com|\\.ru|www|"
                       "scan|scanned|scanning|pdfed|released|editing|made this|ocr|сканировал|сканирование|"
                       "распознал|распознавание|вычитка)\\b|@"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    return author.size() < 2 || junk.match(author).hasMatch() || tool.match(author).hasMatch();
}

// Final clean-up shared by all readers. creationYear (file creation date) becomes `year` only when
// the document has both a meaningful title and an author.
// "<4D6963…>": a PDF hex string some producers (and QtPdf on encrypted files) hand back
// undecoded. UTF-16 with a BOM, else UTF-8 when valid, else Windows-1251.
QString decodeHexLiteral(const QString &value)
{
    static const QRegularExpression hexLiteral(QStringLiteral("^\\s*<([0-9A-Fa-f\\s]+)>\\s*$"));
    const auto match = hexLiteral.match(value);
    if (!match.hasMatch()) {
        return value;
    }
    QString digits = match.captured(1);
    digits.remove(QRegularExpression(QStringLiteral("\\s")));
    const QByteArray bytes = QByteArray::fromHex(digits.toLatin1());
    if (bytes.startsWith("\xFE\xFF") || bytes.startsWith("\xFF\xFE")) {
        auto decoder = QStringDecoder(QStringDecoder::Utf16, QStringDecoder::Flag::Stateless);
        return decoder.decode(bytes);
    }
    auto utf8 = QStringDecoder(QStringDecoder::Utf8);
    const QString text = utf8.decode(bytes);
    if (!utf8.hasError()) {
        return text;
    }
    auto cp1251 = QStringDecoder("windows-1251");
    return cp1251.isValid() ? QString(cp1251.decode(bytes)) : QString::fromLatin1(bytes);
}

void finalize(Metadata *meta, int creationYear = 0)
{
    meta->title = cleanText(decodeHexLiteral(meta->title));
    for (QString &author : meta->authors) {
        author = decodeHexLiteral(author);
    }
    meta->annotation = decodeHexLiteral(meta->annotation);
    meta->keywords = decodeHexLiteral(meta->keywords);
    if (meta->title.size() > 500) {
        meta->title.truncate(500);
    }
    if (isJunkTitle(meta->title)) {
        meta->title.clear();
    }
    QStringList authors;
    // "Barrett, Daniel J." → "Daniel J. Barrett"
    static const QRegularExpression lastFirst(QStringLiteral("^(\\p{Lu}[\\p{L}'’\\-]+),\\s*(\\p{Lu}[\\p{L}.'’ \\-]*)$"));
    for (const QString &raw : std::as_const(meta->authors)) {
        for (QString author : splitAuthors(cleanText(raw))) {
            if (const auto m = lastFirst.match(author); m.hasMatch()) {
                author = m.captured(2).trimmed() + QLatin1Char(' ') + m.captured(1);
            }
            if (!isJunkAuthor(author) && !authors.contains(author, Qt::CaseInsensitive) && author.size() <= 200) {
                authors.append(author);
            }
        }
    }
    meta->authors = authors.mid(0, 20);
    meta->annotation = meta->annotation.trimmed();
    if (meta->annotation.size() > kMaxAnnotationLength) {
        meta->annotation.truncate(kMaxAnnotationLength);
    }
    meta->keywords = cleanText(meta->keywords).left(1000);
    meta->publisher = cleanText(meta->publisher).left(300);
    meta->isbn = cleanText(meta->isbn).left(100);
    if (!isPlausibleYear(meta->year)) {
        meta->year = 0;
    }
    // Digital creation dates before 1980 are bogus (e.g. FILETIME 0 = 1601).
    if (meta->year == 0 && creationYear >= 1980 && isPlausibleYear(creationYear) && !meta->title.isEmpty()
        && !meta->authors.isEmpty()) {
        meta->year = creationYear;
    }
    meta->language = normalizeLanguage(meta->language);
    if (meta->language.isEmpty()) {
        meta->language = guessLanguage(meta->title);
        if (meta->language.isEmpty()) {
            meta->language = guessLanguage(meta->annotation.left(500));
        }
    }
    if (meta->pageCount < 0) {
        meta->pageCount = 0;
    }
}

// Image bytes → JPEG/PNG fitting into maxSide (the original bytes when they already fit).
QByteArray fitCover(const QByteArray &bytes, int maxSide)
{
    if (bytes.isEmpty()) {
        return {};
    }
    QImage image;
    if (!image.loadFromData(bytes) || image.isNull()) {
        return {};
    }
    const QString mime = BookContent::sniffImageMimeType(bytes);
    if (qMax(image.width(), image.height()) <= maxSide
        && (mime == QLatin1String("image/jpeg") || mime == QLatin1String("image/png"))) {
        return bytes;
    }
    if (maxSide > 0 && qMax(image.width(), image.height()) > maxSide) {
        image = image.scaled(maxSide, maxSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    if (image.hasAlphaChannel()) {
        QImage flat(image.size(), QImage::Format_RGB32);
        flat.fill(Qt::white);
        QPainter painter(&flat);
        painter.drawImage(0, 0, image);
        painter.end();
        image = flat;
    }
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "JPEG", 85);
    return out;
}

QByteArray imageToJpeg(const QImage &source)
{
    if (source.isNull()) {
        return {};
    }
    QImage image = source;
    if (image.hasAlphaChannel()) {
        QImage flat(image.size(), QImage::Format_RGB32);
        flat.fill(Qt::white);
        QPainter painter(&flat);
        painter.drawImage(0, 0, image);
        painter.end();
        image = flat;
    }
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "JPEG", 85);
    return out;
}

// zlib inflate (zlib or raw deflate); a truncated / corrupt stream yields what could be decoded.
QByteArray inflateData(const QByteArray &data, qint64 maxOutput, bool raw = false)
{
    if (data.isEmpty()) {
        return {};
    }
    z_stream stream{};
    if (inflateInit2(&stream, raw ? -MAX_WBITS : MAX_WBITS + 32) != Z_OK) {
        return {};
    }
    QByteArray out;
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.constData()));
    stream.avail_in = uInt(data.size());
    char chunk[65536];
    int result = Z_OK;
    do {
        stream.next_out = reinterpret_cast<Bytef *>(chunk);
        stream.avail_out = sizeof(chunk);
        result = inflate(&stream, Z_NO_FLUSH);
        out.append(chunk, qsizetype(sizeof(chunk) - stream.avail_out));
        if (out.size() > maxOutput) {
            out.truncate(maxOutput);
            break;
        }
    } while (result == Z_OK && (stream.avail_in > 0 || stream.avail_out == 0));
    inflateEnd(&stream);
    return out;
}

// ---------------------------------------------------------------------------------------------
// PDF (native parser)

struct PdfObj {
    enum Type { Null, Bool, Number, String, Name, Array, Dict, Ref, Keyword };
    Type type = Null;
    double number = 0;
    QByteArray bytes;  // String, Name (without '/'), Keyword
    int refNum = 0;
    int refGen = 0;
    std::vector<PdfObj> items;     // Array items / Dict values
    std::vector<QByteArray> keys;  // Dict keys

    const PdfObj *get(const char *key) const
    {
        if (type != Dict) {
            return nullptr;
        }
        for (size_t i = 0; i < keys.size(); ++i) {
            if (keys[i] == key) {
                return &items[i];
            }
        }
        return nullptr;
    }
    bool isName(const char *name) const { return type == Name && bytes == name; }
    qint64 integer() const { return type == Number ? qint64(number) : 0; }
};

class PdfLexer {
public:
    PdfLexer(const QByteArray &data, qsizetype pos = 0) : m_data(data), m_pos(pos) {}

    qsizetype pos() const { return m_pos; }
    void setPos(qsizetype pos) { m_pos = pos; }
    bool atEnd() const { return m_pos >= m_data.size(); }
    bool truncated() const { return m_truncated; }

    static bool isWhite(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\0'; }
    static bool isDelimiter(char c)
    {
        return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}'
               || c == '/' || c == '%';
    }

    void skipWhite()
    {
        while (m_pos < m_data.size()) {
            const char c = m_data[m_pos];
            if (isWhite(c)) {
                ++m_pos;
            } else if (c == '%') {
                while (m_pos < m_data.size() && m_data[m_pos] != '\n' && m_data[m_pos] != '\r') {
                    ++m_pos;
                }
            } else {
                break;
            }
        }
    }

    // Integer token at the current position (no sign); false when none.
    bool readUInt(qint64 *value)
    {
        skipWhite();
        qsizetype p = m_pos;
        qint64 v = 0;
        while (p < m_data.size() && m_data[p] >= '0' && m_data[p] <= '9' && p - m_pos < 18) {
            v = v * 10 + (m_data[p] - '0');
            ++p;
        }
        if (p == m_pos || (p < m_data.size() && !isWhite(m_data[p]) && !isDelimiter(m_data[p]))) {
            return false;
        }
        m_pos = p;
        *value = v;
        return true;
    }

    QByteArray readKeyword()
    {
        skipWhite();
        const qsizetype start = m_pos;
        while (m_pos < m_data.size() && !isWhite(m_data[m_pos]) && !isDelimiter(m_data[m_pos])) {
            ++m_pos;
        }
        return m_data.mid(start, m_pos - start);
    }

    PdfObj parse(int depth = 0)
    {
        PdfObj obj;
        skipWhite();
        if (m_pos >= m_data.size()) {
            m_truncated = true;
            return obj;
        }
        if (depth > 64) {
            ++m_pos;
            return obj;
        }
        const char c = m_data[m_pos];
        if (c == '<' && m_pos + 1 < m_data.size() && m_data[m_pos + 1] == '<') {
            m_pos += 2;
            obj.type = PdfObj::Dict;
            while (true) {
                skipWhite();
                if (m_pos >= m_data.size()) {
                    m_truncated = true;
                    break;
                }
                if (m_data[m_pos] == '>' && m_pos + 1 < m_data.size() && m_data[m_pos + 1] == '>') {
                    m_pos += 2;
                    break;
                }
                const qsizetype before = m_pos;
                PdfObj key = parse(depth + 1);
                if (key.type != PdfObj::Name) {
                    if (m_pos == before) {
                        ++m_pos;
                    }
                    if (key.type == PdfObj::Keyword && (key.bytes == "stream" || key.bytes == "endobj")) {
                        break;
                    }
                    continue;
                }
                PdfObj value = parse(depth + 1);
                obj.keys.push_back(key.bytes);
                obj.items.push_back(std::move(value));
            }
            return obj;
        }
        if (c == '[') {
            ++m_pos;
            obj.type = PdfObj::Array;
            while (true) {
                skipWhite();
                if (m_pos >= m_data.size()) {
                    m_truncated = true;
                    break;
                }
                if (m_data[m_pos] == ']') {
                    ++m_pos;
                    break;
                }
                const qsizetype before = m_pos;
                PdfObj item = parse(depth + 1);
                if (m_pos == before) {
                    ++m_pos;
                }
                if (item.type == PdfObj::Keyword && item.bytes == "endobj") {
                    break;
                }
                obj.items.push_back(std::move(item));
            }
            return obj;
        }
        if (c == '(') {
            obj.type = PdfObj::String;
            obj.bytes = parseLiteralString();
            return obj;
        }
        if (c == '<') {
            ++m_pos;
            obj.type = PdfObj::String;
            QByteArray hex;
            while (m_pos < m_data.size() && m_data[m_pos] != '>') {
                if (!isWhite(m_data[m_pos])) {
                    hex += m_data[m_pos];
                }
                ++m_pos;
            }
            if (m_pos >= m_data.size()) {
                m_truncated = true;
            }
            ++m_pos;
            if (hex.size() % 2) {
                hex += '0';
            }
            obj.bytes = QByteArray::fromHex(hex);
            return obj;
        }
        if (c == '/') {
            ++m_pos;
            obj.type = PdfObj::Name;
            while (m_pos < m_data.size() && !isWhite(m_data[m_pos]) && !isDelimiter(m_data[m_pos])) {
                if (m_data[m_pos] == '#' && m_pos + 2 < m_data.size()) {
                    bool ok = false;
                    const int v = m_data.mid(m_pos + 1, 2).toInt(&ok, 16);
                    if (ok) {
                        obj.bytes += char(v);
                        m_pos += 3;
                        continue;
                    }
                }
                obj.bytes += m_data[m_pos++];
            }
            return obj;
        }
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.') {
            const qsizetype start = m_pos;
            ++m_pos;
            while (m_pos < m_data.size() && ((m_data[m_pos] >= '0' && m_data[m_pos] <= '9') || m_data[m_pos] == '.')) {
                ++m_pos;
            }
            obj.type = PdfObj::Number;
            obj.number = m_data.mid(start, m_pos - start).toDouble();
            // "num gen R"
            if (c >= '0' && c <= '9' && !m_data.mid(start, m_pos - start).contains('.')) {
                const qsizetype save = m_pos;
                qint64 gen = 0;
                if (readUInt(&gen)) {
                    skipWhite();
                    if (m_pos < m_data.size() && m_data[m_pos] == 'R'
                        && (m_pos + 1 >= m_data.size() || isWhite(m_data[m_pos + 1]) || isDelimiter(m_data[m_pos + 1]))) {
                        ++m_pos;
                        obj.type = PdfObj::Ref;
                        obj.refNum = int(obj.number);
                        obj.refGen = int(gen);
                        return obj;
                    }
                }
                m_pos = save;
            }
            return obj;
        }
        if (c == ')' || c == '>' || c == ']' || c == '{' || c == '}') {
            ++m_pos;
            return obj;
        }
        obj.bytes = readKeyword();
        if (obj.bytes.isEmpty()) {
            ++m_pos;
            return obj;
        }
        if (obj.bytes == "true" || obj.bytes == "false") {
            obj.type = PdfObj::Bool;
            obj.number = obj.bytes == "true" ? 1 : 0;
        } else if (obj.bytes == "null") {
            obj.type = PdfObj::Null;
        } else {
            obj.type = PdfObj::Keyword;
        }
        return obj;
    }

private:
    QByteArray parseLiteralString()
    {
        QByteArray out;
        ++m_pos;  // '('
        int nesting = 1;
        while (m_pos < m_data.size()) {
            const char c = m_data[m_pos++];
            if (c == '\\') {
                if (m_pos >= m_data.size()) {
                    break;
                }
                const char e = m_data[m_pos++];
                switch (e) {
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case '\r':
                    if (m_pos < m_data.size() && m_data[m_pos] == '\n') {
                        ++m_pos;
                    }
                    break;
                case '\n': break;
                default:
                    if (e >= '0' && e <= '7') {
                        int v = e - '0';
                        for (int i = 0; i < 2 && m_pos < m_data.size() && m_data[m_pos] >= '0' && m_data[m_pos] <= '7'; ++i) {
                            v = v * 8 + (m_data[m_pos++] - '0');
                        }
                        out += char(v & 0xff);
                    } else {
                        out += e;
                    }
                }
            } else if (c == '(') {
                ++nesting;
                out += c;
            } else if (c == ')') {
                if (--nesting == 0) {
                    return out;
                }
                out += c;
            } else {
                out += c;
            }
        }
        m_truncated = true;
        return out;
    }

    const QByteArray &m_data;
    qsizetype m_pos = 0;
    bool m_truncated = false;
};

// PDFDocEncoding differs from Latin-1 in 0x18-0x1F and 0x80-0xA0.
QString pdfDocEncoding(const QByteArray &bytes)
{
    static const char16_t low[8] = {0x02D8, 0x02C7, 0x02C6, 0x02D9, 0x02DD, 0x02DB, 0x02DA, 0x02DC};
    static const char16_t high[33] = {0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x0192, 0x2044, 0x2039,
                                      0x203A, 0x2212, 0x2030, 0x201E, 0x201C, 0x201D, 0x2018, 0x2019, 0x201A,
                                      0x2122, 0xFB01, 0xFB02, 0x0141, 0x0152, 0x0160, 0x0178, 0x017D, 0x0131,
                                      0x0142, 0x0153, 0x0161, 0x017E, 0xFFFD, 0x20AC};
    QString out;
    out.reserve(bytes.size());
    for (const char ch : bytes) {
        const uchar c = uchar(ch);
        if (c >= 0x18 && c <= 0x1F) {
            out += QChar(low[c - 0x18]);
        } else if (c >= 0x80 && c <= 0xA0) {
            out += QChar(high[c - 0x80]);
        } else {
            out += QChar(c);
        }
    }
    return out;
}

QString pdfString(const QByteArray &bytes)
{
    if (bytes.startsWith("\xFE\xFF")) {
        QString out;
        for (qsizetype i = 2; i + 1 < bytes.size(); i += 2) {
            out += QChar(char16_t((uchar(bytes[i]) << 8) | uchar(bytes[i + 1])));
        }
        return out;
    }
    if (bytes.startsWith("\xFF\xFE")) {  // not allowed by the spec, but produced by some tools
        QString out;
        for (qsizetype i = 2; i + 1 < bytes.size(); i += 2) {
            out += QChar(char16_t(uchar(bytes[i]) | (uchar(bytes[i + 1]) << 8)));
        }
        return out;
    }
    if (bytes.startsWith("\xEF\xBB\xBF")) {
        return QString::fromUtf8(bytes.mid(3));
    }
    if (!hasHighBytes(bytes)) {
        return pdfDocEncoding(bytes);
    }
    if (isValidUtf8(bytes) && bytes.count('\xC3') * 3 < bytes.size()) {
        return QString::fromUtf8(bytes);
    }
    if (looksLikeCp1251(bytes)) {
        return decodeCodepage(bytes, 1251);
    }
    return pdfDocEncoding(bytes);
}

QByteArray pngUnpredict(const QByteArray &data, int columns, int bytesPerPixel)
{
    const int rowSize = columns * bytesPerPixel;
    if (rowSize <= 0) {
        return {};
    }
    QByteArray out;
    QByteArray previous(rowSize, '\0');
    for (qsizetype pos = 0; pos + rowSize + 1 <= data.size(); pos += rowSize + 1) {
        const int filter = uchar(data[pos]);
        QByteArray row = data.mid(pos + 1, rowSize);
        for (int i = 0; i < rowSize; ++i) {
            const int left = i >= bytesPerPixel ? uchar(row[i - bytesPerPixel]) : 0;
            const int up = uchar(previous[i]);
            const int upLeft = i >= bytesPerPixel ? uchar(previous[i - bytesPerPixel]) : 0;
            int predictor = 0;
            switch (filter) {
            case 1: predictor = left; break;
            case 2: predictor = up; break;
            case 3: predictor = (left + up) / 2; break;
            case 4: {
                const int p = left + up - upLeft;
                const int pa = qAbs(p - left), pb = qAbs(p - up), pc = qAbs(p - upLeft);
                predictor = pa <= pb && pa <= pc ? left : (pb <= pc ? up : upLeft);
                break;
            }
            default: break;
            }
            row[i] = char((uchar(row[i]) + predictor) & 0xff);
        }
        out += row;
        previous = row;
    }
    return out;
}

class PdfFile {
public:
    explicit PdfFile(QIODevice *device) : m_device(device), m_size(device ? device->size() : 0) {}

    bool open();
    const PdfObj &trailer() const { return m_trailer; }
    bool encrypted() const { return m_trailer.get("Encrypt") != nullptr; }

    PdfObj resolve(const PdfObj &obj, int depth = 0)
    {
        if (obj.type != PdfObj::Ref || depth > 8) {
            return obj;
        }
        return resolve(object(obj.refNum), depth + 1);
    }
    // The value of indirect object `num`; *streamPos gets the absolute stream data position
    // (-1 when the object is not a stream or lives in an object stream).
    PdfObj object(int num, qint64 *streamPos = nullptr);
    // Decoded data of a stream object (FlateDecode only); empty on failure.
    QByteArray streamData(const PdfObj &dict, qint64 streamPos, qint64 maxOutput);
    QByteArray streamOf(const PdfObj &ref, qint64 maxOutput, PdfObj *dictOut = nullptr)
    {
        if (ref.type != PdfObj::Ref) {
            return {};
        }
        qint64 pos = -1;
        const PdfObj dict = object(ref.refNum, &pos);
        if (dictOut) {
            *dictOut = dict;
        }
        return pos < 0 ? QByteArray() : streamData(dict, pos, maxOutput);
    }

private:
    struct Entry {
        int type = 0;  // 1 = offset, 2 = in object stream
        qint64 a = 0;  // offset / object stream number
        int b = 0;     // index in the object stream
    };
    struct SubSection {
        qint64 start = 0;
        qint64 count = 0;
        qint64 pos = 0;
    };
    struct Section {
        QList<SubSection> classic;
        QHash<int, Entry> entries;  // xref stream
        bool isStream = false;
    };

    bool readXref(qint64 offset, int depth, bool primary);
    bool readXrefTable(qint64 offset, int depth, bool primary);
    bool readXrefStream(qint64 offset, int depth, bool primary);
    bool lookup(int num, Entry *entry);
    PdfObj parseObjectAt(qint64 offset, int num, qint64 *streamPos);

    QIODevice *m_device;
    qint64 m_size;
    QList<Section> m_sections;  // newest first
    QList<qint64> m_visited;
    PdfObj m_trailer;
    QHash<int, QByteArray> m_objectStreams;
    int m_lookups = 0;
};

bool PdfFile::open()
{
    if (!m_device || m_size < 32) {
        return false;
    }
    const QByteArray head = readAt(m_device, 0, 1024);
    if (!head.contains("%PDF-")) {
        return false;
    }
    const qint64 tailSize = qMin<qint64>(m_size, 4096);
    const QByteArray tail = readAt(m_device, m_size - tailSize, tailSize);
    const qsizetype at = tail.lastIndexOf("startxref");
    if (at < 0) {
        return false;
    }
    PdfLexer lexer(tail, at + 9);
    qint64 offset = 0;
    if (!lexer.readUInt(&offset) || offset <= 0 || offset >= m_size) {
        return false;
    }
    if (!readXref(offset, 0, true)) {
        // Some writers count offsets from the "%PDF" header after leading junk.
        const qsizetype header = head.indexOf("%PDF-");
        if (header <= 0 || !readXref(offset + header, 0, true)) {
            return false;
        }
    }
    return m_trailer.type == PdfObj::Dict;
}

bool PdfFile::readXref(qint64 offset, int depth, bool primary)
{
    if (depth > 32 || offset <= 0 || offset >= m_size || m_visited.contains(offset)) {
        return false;
    }
    m_visited.append(offset);
    const QByteArray start = readAt(m_device, offset, 32);
    PdfLexer lexer(start);
    lexer.skipWhite();
    if (start.mid(lexer.pos()).startsWith("xref")) {
        return readXrefTable(offset + lexer.pos(), depth, primary);
    }
    return readXrefStream(offset, depth, primary);
}

bool PdfFile::readXrefTable(qint64 offset, int depth, bool primary)
{
    Section section;
    qint64 pos = offset + 4;
    PdfObj trailer;
    for (int guard = 0; guard < 10000; ++guard) {
        const QByteArray chunk = readAt(m_device, pos, 256);
        if (chunk.isEmpty()) {
            return false;
        }
        PdfLexer lexer(chunk);
        lexer.skipWhite();
        if (chunk.mid(lexer.pos()).startsWith("trailer")) {
            const QByteArray dictData = readAt(m_device, pos + lexer.pos() + 7, 65536);
            PdfLexer dictLexer(dictData);
            trailer = dictLexer.parse();
            break;
        }
        qint64 first = 0;
        qint64 count = 0;
        if (!lexer.readUInt(&first) || !lexer.readUInt(&count)) {
            return false;
        }
        // Skip the rest of the line (EOL) to the first entry.
        qsizetype p = lexer.pos();
        while (p < chunk.size() && (chunk[p] == ' ' || chunk[p] == '\r' || chunk[p] == '\n')) {
            ++p;
        }
        section.classic.append({first, count, pos + p});
        pos += p + count * 20;
    }
    if (trailer.type != PdfObj::Dict) {
        return false;
    }
    m_sections.append(section);
    if (primary) {
        m_trailer = trailer;
    }
    if (const PdfObj *stm = trailer.get("XRefStm")) {
        readXrefStream(stm->integer(), depth + 1, false);
    }
    if (const PdfObj *prev = trailer.get("Prev")) {
        readXref(prev->integer(), depth + 1, false);
    }
    return true;
}

bool PdfFile::readXrefStream(qint64 offset, int depth, bool primary)
{
    const QByteArray chunk = readAt(m_device, offset, 65536);
    PdfLexer lexer(chunk);
    qint64 num = 0;
    qint64 gen = 0;
    if (!lexer.readUInt(&num) || !lexer.readUInt(&gen) || lexer.readKeyword() != "obj") {
        return false;
    }
    const PdfObj dict = lexer.parse();
    if (dict.type != PdfObj::Dict || !dict.get("Type") || !dict.get("Type")->isName("XRef")) {
        return false;
    }
    if (lexer.readKeyword() != "stream") {
        return false;
    }
    qsizetype p = lexer.pos();
    if (p < chunk.size() && chunk[p] == '\r') {
        ++p;
    }
    if (p < chunk.size() && chunk[p] == '\n') {
        ++p;
    }
    const QByteArray data = streamData(dict, offset + p, 64ll * 1024 * 1024);
    const PdfObj *w = dict.get("W");
    if (!w || w->type != PdfObj::Array || w->items.size() < 3) {
        return false;
    }
    const int w0 = int(w->items[0].integer()), w1 = int(w->items[1].integer()), w2 = int(w->items[2].integer());
    const int rowSize = w0 + w1 + w2;
    if (w0 < 0 || w1 < 0 || w2 < 0 || rowSize <= 0 || w0 > 8 || w1 > 8 || w2 > 8) {
        return false;
    }
    QList<qint64> index;
    if (const PdfObj *idx = dict.get("Index"); idx && idx->type == PdfObj::Array) {
        for (const PdfObj &item : idx->items) {
            index.append(item.integer());
        }
    } else {
        index = {0, dict.get("Size") ? dict.get("Size")->integer() : 0};
    }
    Section section;
    section.isStream = true;
    qsizetype pos = 0;
    auto field = [&](int width, qint64 defaultValue) {
        if (width == 0) {
            return defaultValue;
        }
        qint64 v = 0;
        for (int i = 0; i < width; ++i) {
            v = (v << 8) | uchar(data[pos + i]);
        }
        pos += width;
        return v;
    };
    for (int i = 0; i + 1 < index.size(); i += 2) {
        const qint64 first = index[i];
        const qint64 count = index[i + 1];
        for (qint64 n = 0; n < count && pos + rowSize <= data.size(); ++n) {
            Entry entry;
            entry.type = int(field(w0, 1));
            entry.a = field(w1, 0);
            entry.b = int(field(w2, 0));
            if (!section.entries.contains(int(first + n))) {
                section.entries.insert(int(first + n), entry);
            }
        }
    }
    m_sections.append(section);
    if (primary) {
        m_trailer = dict;
    }
    if (const PdfObj *prev = dict.get("Prev")) {
        readXref(prev->integer(), depth + 1, false);
    }
    return true;
}

bool PdfFile::lookup(int num, Entry *entry)
{
    if (++m_lookups > 2000) {
        return false;
    }
    for (const Section &section : std::as_const(m_sections)) {
        if (section.isStream) {
            auto it = section.entries.constFind(num);
            if (it != section.entries.constEnd()) {
                *entry = *it;
                return entry->type == 1 || entry->type == 2;
            }
            continue;
        }
        for (const SubSection &sub : section.classic) {
            if (num < sub.start || num >= sub.start + sub.count) {
                continue;
            }
            const QByteArray line = readAt(m_device, sub.pos + (num - sub.start) * 20, 20);
            if (line.size() < 18) {
                return false;
            }
            bool ok = false;
            const qint64 offset = line.left(10).toLongLong(&ok);
            if (!ok) {
                return false;
            }
            const char kind = line[17];
            if (kind == 'f') {
                return false;
            }
            entry->type = 1;
            entry->a = offset;
            return kind == 'n';
        }
    }
    return false;
}

PdfObj PdfFile::parseObjectAt(qint64 offset, int num, qint64 *streamPos)
{
    for (qint64 window : {8192ll, 262144ll, 4194304ll}) {
        const QByteArray chunk = readAt(m_device, offset, window);
        PdfLexer lexer(chunk);
        qint64 n = 0;
        qint64 gen = 0;
        if (!lexer.readUInt(&n) || !lexer.readUInt(&gen) || lexer.readKeyword() != "obj" || n != num) {
            return {};
        }
        PdfObj obj = lexer.parse();
        if (lexer.truncated() && chunk.size() == window) {
            continue;
        }
        if (streamPos) {
            *streamPos = -1;
            if (obj.type == PdfObj::Dict) {
                const qsizetype save = lexer.pos();
                if (lexer.readKeyword() == "stream") {
                    qsizetype p = lexer.pos();
                    if (p < chunk.size() && chunk[p] == '\r') {
                        ++p;
                    }
                    if (p < chunk.size() && chunk[p] == '\n') {
                        ++p;
                    }
                    *streamPos = offset + p;
                } else {
                    lexer.setPos(save);
                }
            }
        }
        return obj;
    }
    return {};
}

PdfObj PdfFile::object(int num, qint64 *streamPos)
{
    if (streamPos) {
        *streamPos = -1;
    }
    Entry entry;
    if (num <= 0 || !lookup(num, &entry)) {
        return {};
    }
    if (entry.type == 1) {
        return parseObjectAt(entry.a, num, streamPos);
    }
    // Object stream.
    const int streamNum = int(entry.a);
    if (!m_objectStreams.contains(streamNum)) {
        if (m_objectStreams.size() > 16) {
            m_objectStreams.clear();
        }
        Entry streamEntry;
        QByteArray data;
        if (lookup(streamNum, &streamEntry) && streamEntry.type == 1) {
            qint64 pos = -1;
            const PdfObj dict = parseObjectAt(streamEntry.a, streamNum, &pos);
            if (pos >= 0) {
                data = streamData(dict, pos, 64ll * 1024 * 1024);
                const qint64 first = dict.get("First") ? dict.get("First")->integer() : 0;
                // Prefix the /First value so that the header can be parsed later.
                data.prepend(QByteArray::number(first) + ' ');
            }
        }
        m_objectStreams.insert(streamNum, data);
    }
    const QByteArray &data = m_objectStreams[streamNum];
    if (data.isEmpty()) {
        return {};
    }
    PdfLexer lexer(data);
    qint64 first = 0;
    if (!lexer.readUInt(&first)) {
        return {};
    }
    const qsizetype base = lexer.pos() + 1;
    for (int i = 0; i <= entry.b && i < 1000000; ++i) {
        qint64 n = 0;
        qint64 off = 0;
        if (!lexer.readUInt(&n) || !lexer.readUInt(&off)) {
            return {};
        }
        if (i == entry.b) {
            if (n != num) {
                return {};
            }
            PdfLexer objectLexer(data, base + first + off);
            return objectLexer.parse();
        }
    }
    return {};
}

QByteArray PdfFile::streamData(const PdfObj &dict, qint64 streamPos, qint64 maxOutput)
{
    if (dict.type != PdfObj::Dict || streamPos < 0) {
        return {};
    }
    qint64 length = 0;
    if (const PdfObj *len = dict.get("Length")) {
        length = len->type == PdfObj::Ref ? resolve(*len).integer() : len->integer();
    }
    if (length <= 0) {
        // Missing / broken /Length: read up to "endstream".
        const QByteArray probe = readAt(m_device, streamPos, qMin<qint64>(maxOutput, 16 * 1024 * 1024));
        const qsizetype end = probe.indexOf("endstream");
        if (end < 0) {
            return {};
        }
        length = end;
    }
    if (length > 256ll * 1024 * 1024) {
        return {};
    }
    QByteArray raw = readAt(m_device, streamPos, length);
    QList<QByteArray> filters;
    if (const PdfObj *filter = dict.get("Filter")) {
        if (filter->type == PdfObj::Name) {
            filters.append(filter->bytes);
        } else if (filter->type == PdfObj::Array) {
            for (const PdfObj &item : filter->items) {
                filters.append(item.bytes);
            }
        }
    }
    if (filters.size() > 1) {
        return {};
    }
    if (filters.isEmpty()) {
        return raw.left(maxOutput);
    }
    if (filters.first() != "FlateDecode" && filters.first() != "Fl") {
        return {};
    }
    QByteArray data = inflateData(raw, maxOutput);
    const PdfObj *parms = dict.get("DecodeParms");
    if (parms && parms->type == PdfObj::Array && !parms->items.empty()) {
        parms = &parms->items.front();
    }
    if (parms && parms->type == PdfObj::Dict) {
        const qint64 predictor = parms->get("Predictor") ? parms->get("Predictor")->integer() : 1;
        if (predictor >= 10) {
            const int columns = parms->get("Columns") ? int(parms->get("Columns")->integer()) : 1;
            const int colors = parms->get("Colors") ? int(parms->get("Colors")->integer()) : 1;
            const int bits = parms->get("BitsPerComponent") ? int(parms->get("BitsPerComponent")->integer()) : 8;
            data = pngUnpredict(data, columns * qMax(1, colors * bits / 8), 1);
        } else if (predictor == 2) {
            return {};
        }
    }
    return data;
}

// Collects the text of XMP properties (dc:title, dc:creator, ...) by local name.
QHash<QString, QStringList> parseXmp(const QByteArray &xml)
{
    QHash<QString, QStringList> values;
    QXmlStreamReader reader(xml);
    QString property;
    int propertyDepth = -1;
    int depth = 0;
    static const QStringList wanted = {QStringLiteral("title"),    QStringLiteral("creator"),
                                       QStringLiteral("description"), QStringLiteral("language"),
                                       QStringLiteral("publisher"), QStringLiteral("Keywords"),
                                       QStringLiteral("subject"),  QStringLiteral("CreateDate"),
                                       QStringLiteral("isbn")};
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement()) {
            ++depth;
            const QString name = reader.name().toString();
            if (propertyDepth < 0 && wanted.contains(name)) {
                property = name;
                propertyDepth = depth;
            }
            // Attribute form: <rdf:Description pdf:Keywords="..." xmp:CreateDate="...">
            for (const QXmlStreamAttribute &attribute : reader.attributes()) {
                const QString attrName = attribute.name().toString();
                if (wanted.contains(attrName)) {
                    values[attrName].append(attribute.value().toString());
                }
            }
        } else if (reader.isEndElement()) {
            if (depth == propertyDepth) {
                property.clear();
                propertyDepth = -1;
            }
            --depth;
        } else if (reader.isCharacters() && !reader.isWhitespace() && propertyDepth > 0) {
            values[property].append(reader.text().toString());
        }
    }
    return values;
}

Metadata readPdfNative(QIODevice *device, bool *ok)
{
    Metadata meta;
    *ok = false;
    PdfFile pdf(device);
    if (!pdf.open()) {
        return meta;
    }
    const PdfObj root = pdf.resolve(pdf.trailer().get("Root") ? *pdf.trailer().get("Root") : PdfObj());
    if (root.type == PdfObj::Dict) {
        if (const PdfObj *pagesRef = root.get("Pages")) {
            const PdfObj pages = pdf.resolve(*pagesRef);
            if (const PdfObj *count = pages.get("Count")) {
                meta.pageCount = int(pdf.resolve(*count).integer());
            }
        }
        if (const PdfObj *lang = root.get("Lang")) {
            const PdfObj value = pdf.resolve(*lang);
            if (value.type == PdfObj::String && !pdf.encrypted()) {
                meta.language = pdfString(value.bytes);
            }
        }
    }
    if (pdf.encrypted()) {
        // Strings are encrypted; let QtPdf (which handles the empty user password) do the work.
        return meta;
    }
    *ok = root.type == PdfObj::Dict;
    int creationYear = 0;
    QString producer;
    if (const PdfObj *infoRef = pdf.trailer().get("Info")) {
        const PdfObj info = pdf.resolve(*infoRef);
        auto text = [&](const char *key) {
            const PdfObj *value = info.get(key);
            if (!value) {
                return QString();
            }
            const PdfObj resolved = pdf.resolve(*value);
            return resolved.type == PdfObj::String ? cleanText(pdfString(resolved.bytes)) : QString();
        };
        meta.title = text("Title");
        const QString author = text("Author");
        if (!author.isEmpty() && !isJunkAuthor(author)) {
            meta.authors.append(author);
        }
        meta.annotation = text("Subject");
        meta.keywords = text("Keywords");
        creationYear = yearOf(text("CreationDate"));
        producer = text("Producer");
        if (!meta.title.isEmpty() && (meta.title == producer || meta.title == text("Creator"))) {
            meta.title.clear();
        }
        if (info.type == PdfObj::Dict) {
            *ok = true;
        }
    }
    // XMP fills what the Info dictionary lacks.
    if (root.type == PdfObj::Dict && root.get("Metadata")
        && (meta.title.isEmpty() || isJunkTitle(meta.title) || meta.authors.isEmpty())) {
        const QByteArray xml = pdf.streamOf(*root.get("Metadata"), 4 * 1024 * 1024);
        if (!xml.isEmpty()) {
            const QHash<QString, QStringList> xmp = parseXmp(xml);
            if (meta.title.isEmpty() || isJunkTitle(meta.title)) {
                meta.title = cleanText(xmp.value(QStringLiteral("title")).value(0));
            }
            if (meta.authors.isEmpty()) {
                meta.authors = xmp.value(QStringLiteral("creator"));
            }
            if (meta.annotation.isEmpty()) {
                meta.annotation = xmp.value(QStringLiteral("description")).value(0);
            }
            if (meta.language.isEmpty()) {
                meta.language = xmp.value(QStringLiteral("language")).value(0);
            }
            if (meta.publisher.isEmpty()) {
                meta.publisher = xmp.value(QStringLiteral("publisher")).value(0);
            }
            if (meta.keywords.isEmpty()) {
                meta.keywords = xmp.value(QStringLiteral("Keywords")).value(0);
            }
            if (meta.isbn.isEmpty()) {
                meta.isbn = xmp.value(QStringLiteral("isbn")).value(0);
            }
            if (!creationYear) {
                creationYear = yearOf(xmp.value(QStringLiteral("CreateDate")).value(0));
            }
        }
    }
    finalize(&meta, creationYear);
    return meta;
}

#ifdef LIBKEEPER_HAS_QTPDF
QMutex &pdfMutex()
{
    static QMutex mutex;
    return mutex;
}

bool loadPdf(QPdfDocument *document, QIODevice *device)
{
    device->seek(0);
    document->load(device);
    return document->status() == QPdfDocument::Status::Ready && document->pageCount() > 0;
}

Metadata readPdfQt(QIODevice *device)
{
    Metadata meta;
    QMutexLocker locker(&pdfMutex());
    QPdfDocument document;
    if (!loadPdf(&document, device)) {
        return meta;
    }
    meta.pageCount = document.pageCount();
    meta.title = document.metaData(QPdfDocument::MetaDataField::Title).toString();
    const QString author = document.metaData(QPdfDocument::MetaDataField::Author).toString();
    if (!author.isEmpty()) {
        meta.authors.append(author);
    }
    meta.annotation = document.metaData(QPdfDocument::MetaDataField::Subject).toString();
    meta.keywords = document.metaData(QPdfDocument::MetaDataField::Keywords).toString();
    const QString producer = document.metaData(QPdfDocument::MetaDataField::Producer).toString();
    const QString creator = document.metaData(QPdfDocument::MetaDataField::Creator).toString();
    if (!meta.title.isEmpty() && (meta.title == producer || meta.title == creator)) {
        meta.title.clear();
    }
    const QDateTime created = document.metaData(QPdfDocument::MetaDataField::CreationDate).toDateTime();
    document.close();
    locker.unlock();
    finalize(&meta, created.isValid() ? created.date().year() : 0);
    return meta;
}

QByteArray readPdfCover(QIODevice *device, int maxSide)
{
    QMutexLocker locker(&pdfMutex());
    QPdfDocument document;
    if (!loadPdf(&document, device)) {
        return {};
    }
    const QSizeF points = document.pagePointSize(0);
    if (points.width() <= 0 || points.height() <= 0) {
        return {};
    }
    const double scale = maxSide / qMax(points.width(), points.height());
    const QSize size = (points * scale).toSize().expandedTo(QSize(1, 1));
    const QImage image = document.render(0, size);
    document.close();
    locker.unlock();
    return imageToJpeg(image);
}
#endif

Metadata readPdf(QIODevice *device)
{
    bool ok = false;
    Metadata meta = readPdfNative(device, &ok);
#ifdef LIBKEEPER_HAS_QTPDF
    if (!ok) {
        const Metadata qt = readPdfQt(device);
        if (qt.pageCount > 0 || !qt.title.isEmpty()) {
            const QString language = meta.language;
            meta = qt;
            if (!language.isEmpty() && meta.language.isEmpty()) {
                meta.language = normalizeLanguage(language);
            }
        }
    }
#endif
    if (!ok) {
        finalize(&meta);
    }
    return meta;
}

// ---------------------------------------------------------------------------------------------
// DjVu: IFF85 container, BZZ decoder (port of djvulibre's ZPCodec / BSByteStream,
// Copyright (c) 2002 Leon Bottou and Yann Le Cun, Copyright (c) 2001 AT&T, GNU GPL v2 or later).

struct ZpTableEntry {
    quint16 p;
    quint16 m;
    quint8 up;
    quint8 dn;
};

const ZpTableEntry kZpTable[256] = {
    {0x8000, 0x0000, 84, 145}, {0x8000, 0x0000, 3, 4}, {0x8000, 0x0000, 4, 3}, {0x6bbd, 0x10a5, 5, 1},
    {0x6bbd, 0x10a5, 6, 2}, {0x5d45, 0x1f28, 7, 3}, {0x5d45, 0x1f28, 8, 4}, {0x51b9, 0x2bd3, 9, 5},
    {0x51b9, 0x2bd3, 10, 6}, {0x4813, 0x36e3, 11, 7}, {0x4813, 0x36e3, 12, 8}, {0x3fd5, 0x408c, 13, 9},
    {0x3fd5, 0x408c, 14, 10}, {0x38b1, 0x48fd, 15, 11}, {0x38b1, 0x48fd, 16, 12}, {0x3275, 0x505d, 17, 13},
    {0x3275, 0x505d, 18, 14}, {0x2cfd, 0x56d0, 19, 15}, {0x2cfd, 0x56d0, 20, 16}, {0x2825, 0x5c71, 21, 17},
    {0x2825, 0x5c71, 22, 18}, {0x23ab, 0x615b, 23, 19}, {0x23ab, 0x615b, 24, 20}, {0x1f87, 0x65a5, 25, 21},
    {0x1f87, 0x65a5, 26, 22}, {0x1bbb, 0x6962, 27, 23}, {0x1bbb, 0x6962, 28, 24}, {0x1845, 0x6ca2, 29, 25},
    {0x1845, 0x6ca2, 30, 26}, {0x1523, 0x6f74, 31, 27}, {0x1523, 0x6f74, 32, 28}, {0x1253, 0x71e6, 33, 29},
    {0x1253, 0x71e6, 34, 30}, {0x0fcf, 0x7404, 35, 31}, {0x0fcf, 0x7404, 36, 32}, {0x0d95, 0x75d6, 37, 33},
    {0x0d95, 0x75d6, 38, 34}, {0x0b9d, 0x7768, 39, 35}, {0x0b9d, 0x7768, 40, 36}, {0x09e3, 0x78c2, 41, 37},
    {0x09e3, 0x78c2, 42, 38}, {0x0861, 0x79ea, 43, 39}, {0x0861, 0x79ea, 44, 40}, {0x0711, 0x7ae7, 45, 41},
    {0x0711, 0x7ae7, 46, 42}, {0x05f1, 0x7bbe, 47, 43}, {0x05f1, 0x7bbe, 48, 44}, {0x04f9, 0x7c75, 49, 45},
    {0x04f9, 0x7c75, 50, 46}, {0x0425, 0x7d0f, 51, 47}, {0x0425, 0x7d0f, 52, 48}, {0x0371, 0x7d91, 53, 49},
    {0x0371, 0x7d91, 54, 50}, {0x02d9, 0x7dfe, 55, 51}, {0x02d9, 0x7dfe, 56, 52}, {0x0259, 0x7e5a, 57, 53},
    {0x0259, 0x7e5a, 58, 54}, {0x01ed, 0x7ea6, 59, 55}, {0x01ed, 0x7ea6, 60, 56}, {0x0193, 0x7ee6, 61, 57},
    {0x0193, 0x7ee6, 62, 58}, {0x0149, 0x7f1a, 63, 59}, {0x0149, 0x7f1a, 64, 60}, {0x010b, 0x7f45, 65, 61},
    {0x010b, 0x7f45, 66, 62}, {0x00d5, 0x7f6b, 67, 63}, {0x00d5, 0x7f6b, 68, 64}, {0x00a5, 0x7f8d, 69, 65},
    {0x00a5, 0x7f8d, 70, 66}, {0x007b, 0x7faa, 71, 67}, {0x007b, 0x7faa, 72, 68}, {0x0057, 0x7fc3, 73, 69},
    {0x0057, 0x7fc3, 74, 70}, {0x003b, 0x7fd7, 75, 71}, {0x003b, 0x7fd7, 76, 72}, {0x0023, 0x7fe7, 77, 73},
    {0x0023, 0x7fe7, 78, 74}, {0x0013, 0x7ff2, 79, 75}, {0x0013, 0x7ff2, 80, 76}, {0x0007, 0x7ffa, 81, 77},
    {0x0007, 0x7ffa, 82, 78}, {0x0001, 0x7fff, 81, 79}, {0x0001, 0x7fff, 82, 80}, {0x5695, 0x0000, 9, 85},
    {0x24ee, 0x0000, 86, 226}, {0x8000, 0x0000, 5, 6}, {0x0d30, 0x0000, 88, 176}, {0x481a, 0x0000, 89, 143},
    {0x0481, 0x0000, 90, 138}, {0x3579, 0x0000, 91, 141}, {0x017a, 0x0000, 92, 112}, {0x24ef, 0x0000, 93, 135},
    {0x007b, 0x0000, 94, 104}, {0x1978, 0x0000, 95, 133}, {0x0028, 0x0000, 96, 100}, {0x10ca, 0x0000, 97, 129},
    {0x000d, 0x0000, 82, 98}, {0x0b5d, 0x0000, 99, 127}, {0x0034, 0x0000, 76, 72}, {0x078a, 0x0000, 101, 125},
    {0x00a0, 0x0000, 70, 102}, {0x050f, 0x0000, 103, 123}, {0x0117, 0x0000, 66, 60}, {0x0358, 0x0000, 105, 121},
    {0x01ea, 0x0000, 106, 110}, {0x0234, 0x0000, 107, 119}, {0x0144, 0x0000, 66, 108}, {0x0173, 0x0000, 109, 117},
    {0x0234, 0x0000, 60, 54}, {0x00f5, 0x0000, 111, 115}, {0x0353, 0x0000, 56, 48}, {0x00a1, 0x0000, 69, 113},
    {0x05c5, 0x0000, 114, 134}, {0x011a, 0x0000, 65, 59}, {0x03cf, 0x0000, 116, 132}, {0x01aa, 0x0000, 61, 55},
    {0x0285, 0x0000, 118, 130}, {0x0286, 0x0000, 57, 51}, {0x01ab, 0x0000, 120, 128}, {0x03d3, 0x0000, 53, 47},
    {0x011a, 0x0000, 122, 126}, {0x05c5, 0x0000, 49, 41}, {0x00ba, 0x0000, 124, 62}, {0x08ad, 0x0000, 43, 37},
    {0x007a, 0x0000, 72, 66}, {0x0ccc, 0x0000, 39, 31}, {0x01eb, 0x0000, 60, 54}, {0x1302, 0x0000, 33, 25},
    {0x02e6, 0x0000, 56, 50}, {0x1b81, 0x0000, 29, 131}, {0x045e, 0x0000, 52, 46}, {0x24ef, 0x0000, 23, 17},
    {0x0690, 0x0000, 48, 40}, {0x2865, 0x0000, 23, 15}, {0x09de, 0x0000, 42, 136}, {0x3987, 0x0000, 137, 7},
    {0x0dc8, 0x0000, 38, 32}, {0x2c99, 0x0000, 21, 139}, {0x10ca, 0x0000, 140, 172}, {0x3b5f, 0x0000, 15, 9},
    {0x0b5d, 0x0000, 142, 170}, {0x5695, 0x0000, 9, 85}, {0x078a, 0x0000, 144, 168}, {0x8000, 0x0000, 141, 248},
    {0x050f, 0x0000, 146, 166}, {0x24ee, 0x0000, 147, 247}, {0x0358, 0x0000, 148, 164}, {0x0d30, 0x0000, 149, 197},
    {0x0234, 0x0000, 150, 162}, {0x0481, 0x0000, 151, 95}, {0x0173, 0x0000, 152, 160}, {0x017a, 0x0000, 153, 173},
    {0x00f5, 0x0000, 154, 158}, {0x007b, 0x0000, 155, 165}, {0x00a1, 0x0000, 70, 156}, {0x0028, 0x0000, 157, 161},
    {0x011a, 0x0000, 66, 60}, {0x000d, 0x0000, 81, 159}, {0x01aa, 0x0000, 62, 56}, {0x0034, 0x0000, 75, 71},
    {0x0286, 0x0000, 58, 52}, {0x00a0, 0x0000, 69, 163}, {0x03d3, 0x0000, 54, 48}, {0x0117, 0x0000, 65, 59},
    {0x05c5, 0x0000, 50, 42}, {0x01ea, 0x0000, 167, 171}, {0x08ad, 0x0000, 44, 38}, {0x0144, 0x0000, 65, 169},
    {0x0ccc, 0x0000, 40, 32}, {0x0234, 0x0000, 59, 53}, {0x1302, 0x0000, 34, 26}, {0x0353, 0x0000, 55, 47},
    {0x1b81, 0x0000, 30, 174}, {0x05c5, 0x0000, 175, 193}, {0x24ef, 0x0000, 24, 18}, {0x03cf, 0x0000, 177, 191},
    {0x2b74, 0x0000, 178, 222}, {0x0285, 0x0000, 179, 189}, {0x201d, 0x0000, 180, 218}, {0x01ab, 0x0000, 181, 187},
    {0x1715, 0x0000, 182, 216}, {0x011a, 0x0000, 183, 185}, {0x0fb7, 0x0000, 184, 214}, {0x00ba, 0x0000, 69, 61},
    {0x0a67, 0x0000, 186, 212}, {0x01eb, 0x0000, 59, 53}, {0x06e7, 0x0000, 188, 210}, {0x02e6, 0x0000, 55, 49},
    {0x0496, 0x0000, 190, 208}, {0x045e, 0x0000, 51, 45}, {0x030d, 0x0000, 192, 206}, {0x0690, 0x0000, 47, 39},
    {0x0206, 0x0000, 194, 204}, {0x09de, 0x0000, 41, 195}, {0x0155, 0x0000, 196, 202}, {0x0dc8, 0x0000, 37, 31},
    {0x00e1, 0x0000, 198, 200}, {0x2b74, 0x0000, 199, 243}, {0x0094, 0x0000, 72, 64}, {0x201d, 0x0000, 201, 239},
    {0x0188, 0x0000, 62, 56}, {0x1715, 0x0000, 203, 237}, {0x0252, 0x0000, 58, 52}, {0x0fb7, 0x0000, 205, 235},
    {0x0383, 0x0000, 54, 48}, {0x0a67, 0x0000, 207, 233}, {0x0547, 0x0000, 50, 44}, {0x06e7, 0x0000, 209, 231},
    {0x07e2, 0x0000, 46, 38}, {0x0496, 0x0000, 211, 229}, {0x0bc0, 0x0000, 40, 34}, {0x030d, 0x0000, 213, 227},
    {0x1178, 0x0000, 36, 28}, {0x0206, 0x0000, 215, 225}, {0x19da, 0x0000, 30, 22}, {0x0155, 0x0000, 217, 223},
    {0x24ef, 0x0000, 26, 16}, {0x00e1, 0x0000, 219, 221}, {0x320e, 0x0000, 20, 220}, {0x0094, 0x0000, 71, 63},
    {0x432a, 0x0000, 14, 8}, {0x0188, 0x0000, 61, 55}, {0x447d, 0x0000, 14, 224}, {0x0252, 0x0000, 57, 51},
    {0x5ece, 0x0000, 8, 2}, {0x0383, 0x0000, 53, 47}, {0x8000, 0x0000, 228, 87}, {0x0547, 0x0000, 49, 43},
    {0x481a, 0x0000, 230, 246}, {0x07e2, 0x0000, 45, 37}, {0x3579, 0x0000, 232, 244}, {0x0bc0, 0x0000, 39, 33},
    {0x24ef, 0x0000, 234, 238}, {0x1178, 0x0000, 35, 27}, {0x1978, 0x0000, 138, 236}, {0x19da, 0x0000, 29, 21},
    {0x2865, 0x0000, 24, 16}, {0x24ef, 0x0000, 25, 15}, {0x3987, 0x0000, 240, 8}, {0x320e, 0x0000, 19, 241},
    {0x2c99, 0x0000, 22, 242}, {0x432a, 0x0000, 13, 7}, {0x3b5f, 0x0000, 16, 10}, {0x447d, 0x0000, 13, 245},
    {0x5695, 0x0000, 10, 2}, {0x5ece, 0x0000, 7, 1}, {0x8000, 0x0000, 244, 83}, {0x8000, 0x0000, 249, 250},
    {0x5695, 0x0000, 10, 2}, {0x481a, 0x0000, 89, 143}, {0x481a, 0x0000, 230, 246},
};

class ZpDecoder {
public:
    explicit ZpDecoder(const QByteArray &data) : m_data(data)
    {
        for (int i = 0; i < 256; ++i) {
            m_ffzt[i] = 0;
            for (int j = i; j & 0x80; j <<= 1) {
                ++m_ffzt[i];
            }
        }
        m_code = nextByte() << 8;
        m_code |= nextByte();
        preload();
        m_fence = m_code >= 0x8000 ? 0x7fff : m_code;
    }

    bool failed() const { return m_failed; }

    int decode(quint8 &ctx)
    {
        const quint32 z = m_a + kZpTable[ctx].p;
        if (z <= m_fence) {
            m_a = z;
            return ctx & 1;
        }
        return decodeSub(ctx, z);
    }

    int decode() { return decodeSubSimple(0, 0x8000 + (m_a >> 1)); }

private:
    quint32 nextByte()
    {
        if (m_pos < m_data.size()) {
            return uchar(m_data[m_pos++]);
        }
        if (--m_delay < 1) {
            m_failed = true;
        }
        return 0xff;
    }

    void preload()
    {
        while (m_scount <= 24) {
            m_buffer = (m_buffer << 8) | nextByte();
            m_scount += 8;
        }
    }

    int ffz(quint32 x) const { return x >= 0xff00 ? m_ffzt[x & 0xff] + 8 : m_ffzt[(x >> 8) & 0xff]; }

    void updateFence() { m_fence = m_code >= 0x8000 ? 0x7fff : m_code; }

    int decodeLps(quint32 z, int bit)
    {
        z = 0x10000 - z;
        m_a += z;
        m_code += z;
        const int shift = ffz(m_a);
        m_scount -= shift;
        m_a = (m_a << shift) & 0xffff;
        m_code = ((m_code << shift) & 0xffff) | ((m_buffer >> m_scount) & ((1u << shift) - 1));
        if (m_scount < 16) {
            preload();
        }
        updateFence();
        return bit ^ 1;
    }

    int decodeMps(quint32 z, int bit)
    {
        m_scount -= 1;
        m_a = (z << 1) & 0xffff;
        m_code = ((m_code << 1) & 0xffff) | ((m_buffer >> m_scount) & 1);
        if (m_scount < 16) {
            preload();
        }
        updateFence();
        return bit;
    }

    int decodeSub(quint8 &ctx, quint32 z)
    {
        const int bit = ctx & 1;
        const quint32 d = 0x6000 + ((z + m_a) >> 2);
        if (z > d) {
            z = d;
        }
        if (z > m_code) {
            ctx = kZpTable[ctx].dn;
            return decodeLps(z, bit);
        }
        if (m_a >= kZpTable[ctx].m) {
            ctx = kZpTable[ctx].up;
        }
        return decodeMps(z, bit);
    }

    int decodeSubSimple(int mps, quint32 z)
    {
        if (z > m_code) {
            return decodeLps(z, mps);
        }
        return decodeMps(z, mps);
    }

    const QByteArray &m_data;
    qsizetype m_pos = 0;
    quint32 m_a = 0;
    quint32 m_code = 0;
    quint32 m_fence = 0;
    quint32 m_buffer = 0;
    int m_scount = 0;
    int m_delay = 25;
    bool m_failed = false;
    quint8 m_ffzt[256];
};

class BzzDecoder {
public:
    explicit BzzDecoder(const QByteArray &data) : m_zp(data) { std::memset(m_ctx, 0, sizeof(m_ctx)); }

    // Decodes all blocks; false on corrupt data (out keeps the complete blocks).
    bool decodeAll(QByteArray *out, qsizetype maxOutput)
    {
        while (true) {
            QByteArray block;
            const int result = decodeBlock(&block);
            if (result < 0) {
                return false;
            }
            if (result == 0) {
                return true;
            }
            out->append(block);
            if (out->size() > maxOutput) {
                return false;
            }
        }
    }

private:
    enum { kMaxBlock = 4096, kFreqMax = 4, kCtxIds = 3 };

    int decodeRaw(int bits)
    {
        int n = 1;
        const int m = 1 << bits;
        while (n < m && !m_zp.failed()) {
            n = (n << 1) | m_zp.decode();
        }
        return n - m;
    }

    int decodeBinary(int ctxBase, int bits)
    {
        int n = 1;
        const int m = 1 << bits;
        while (n < m && !m_zp.failed()) {
            n = (n << 1) | m_zp.decode(m_ctx[ctxBase + n - 1]);
        }
        return n - m;
    }

    // 1 = block decoded, 0 = end of stream, -1 = error.
    int decodeBlock(QByteArray *out)
    {
        const int size = decodeRaw(24);
        if (m_zp.failed()) {
            return -1;
        }
        if (size == 0) {
            return 0;
        }
        if (size > kMaxBlock * 1024) {
            return -1;
        }
        QByteArray data(size, '\0');
        int fshift = 0;
        if (m_zp.decode()) {
            ++fshift;
            if (m_zp.decode()) {
                ++fshift;
            }
        }
        uchar mtf[256];
        for (int i = 0; i < 256; ++i) {
            mtf[i] = uchar(i);
        }
        quint32 freq[kFreqMax] = {0, 0, 0, 0};
        quint32 fadd = 4;
        int mtfno = 3;
        int markerpos = -1;
        for (int i = 0; i < size; ++i) {
            if (m_zp.failed()) {
                return -1;
            }
            const int ctxid = qMin(int(kCtxIds - 1), mtfno);
            int cx = 0;
            bool found = false;
            if (m_zp.decode(m_ctx[cx + ctxid])) {
                mtfno = 0;
                found = true;
            } else {
                cx += kCtxIds;
                if (m_zp.decode(m_ctx[cx + ctxid])) {
                    mtfno = 1;
                    found = true;
                } else {
                    cx += kCtxIds;
                    for (int bits = 1, base = 2; bits <= 7; ++bits, base <<= 1) {
                        if (m_zp.decode(m_ctx[cx])) {
                            mtfno = base + decodeBinary(cx + 1, bits);
                            found = true;
                            break;
                        }
                        cx += 1 + ((1 << bits) - 1);
                    }
                }
            }
            if (!found) {
                mtfno = 256;
                data[i] = 0;
                markerpos = i;
                continue;
            }
            data[i] = char(mtf[mtfno]);
            // Rotate mtf according to empirical frequencies.
            fadd = fadd + (fadd >> fshift);
            if (fadd > 0x10000000) {
                fadd >>= 24;
                for (quint32 &f : freq) {
                    f >>= 24;
                }
            }
            quint32 fc = fadd;
            if (mtfno < kFreqMax) {
                fc += freq[mtfno];
            }
            int k = mtfno;
            for (; k >= kFreqMax; --k) {
                mtf[k] = mtf[k - 1];
            }
            for (; k > 0 && fc >= freq[k - 1]; --k) {
                mtf[k] = mtf[k - 1];
                freq[k] = freq[k - 1];
            }
            mtf[k] = uchar(data[i]);
            freq[k] = fc;
        }
        if (markerpos < 1 || markerpos >= size) {
            return -1;
        }
        // Inverse BWT.
        std::vector<quint32> posn(size, 0);
        int count[256] = {0};
        for (int i = 0; i < size; ++i) {
            if (i == markerpos) {
                continue;
            }
            const uchar c = uchar(data[i]);
            posn[i] = (quint32(c) << 24) | (quint32(count[c]) & 0xffffff);
            count[c] += 1;
        }
        int last = 1;
        for (int &c : count) {
            const int tmp = c;
            c = last;
            last += tmp;
        }
        int i = 0;
        last = size - 1;
        QByteArray result(size - 1, '\0');
        while (last > 0) {
            if (i < 0 || i >= size) {
                return -1;
            }
            const quint32 n = posn[i];
            const uchar c = uchar(n >> 24);
            result[--last] = char(c);
            i = count[c] + int(n & 0xffffff);
        }
        if (i != markerpos) {
            return -1;
        }
        *out = result;
        return 1;
    }

    ZpDecoder m_zp;
    quint8 m_ctx[300];
};

struct IffChunk {
    QByteArray id;
    qint64 dataPos = 0;  // absolute
    qint64 size = 0;
};

// Chunks of a FORM whose data starts at `pos` (after the 4-byte FORM type) and ends at `end`.
QList<IffChunk> iffChildren(QIODevice *device, qint64 pos, qint64 end, int maxChunks = 4096)
{
    QList<IffChunk> chunks;
    while (pos + 8 <= end && chunks.size() < maxChunks) {
        const QByteArray header = readAt(device, pos, 8);
        if (header.size() < 8) {
            break;
        }
        IffChunk chunk;
        chunk.id = header.left(4);
        chunk.size = be32(header, 4);
        chunk.dataPos = pos + 8;
        if (chunk.dataPos + chunk.size > end + 1) {
            chunk.size = qMax<qint64>(0, end - chunk.dataPos);
        }
        chunks.append(chunk);
        pos = chunk.dataPos + chunk.size + (chunk.size & 1);
    }
    return chunks;
}

// S-expression tokenizer for DjVu annotations; collects (metadata (key "value") ...) and xmp.
void parseDjvuAnnotation(const QByteArray &text, QHash<QString, QString> *meta, QByteArray *xmp)
{
    struct Token {
        enum Kind { Open, Close, String, Symbol } kind;
        QByteArray value;
    };
    QList<Token> tokens;
    qsizetype i = 0;
    while (i < text.size() && tokens.size() < 200000) {
        const char c = text[i];
        if (c == '(') {
            tokens.append(Token{Token::Open, QByteArray()});
            ++i;
        } else if (c == ')') {
            tokens.append(Token{Token::Close, QByteArray()});
            ++i;
        } else if (c == '"') {
            QByteArray value;
            ++i;
            while (i < text.size() && text[i] != '"') {
                if (text[i] == '\\' && i + 1 < text.size()) {
                    const char e = text[++i];
                    if (e >= '0' && e <= '7') {
                        int v = 0;
                        for (int k = 0; k < 3 && i < text.size() && text[i] >= '0' && text[i] <= '7'; ++k) {
                            v = v * 8 + (text[i++] - '0');
                        }
                        value += char(v & 0xff);
                        continue;
                    }
                    value += e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e;
                    ++i;
                    continue;
                }
                value += text[i++];
            }
            ++i;
            tokens.append(Token{Token::String, value});
        } else if (PdfLexer::isWhite(c)) {
            ++i;
        } else {
            const qsizetype start = i;
            while (i < text.size() && !PdfLexer::isWhite(text[i]) && text[i] != '(' && text[i] != ')' && text[i] != '"') {
                ++i;
            }
            tokens.append(Token{Token::Symbol, text.mid(start, i - start)});
        }
    }
    for (qsizetype t = 0; t + 1 < tokens.size(); ++t) {
        if (tokens[t].kind != Token::Open || tokens[t + 1].kind != Token::Symbol) {
            continue;
        }
        const QByteArray head = tokens[t + 1].value.toLower();
        if (head == "xmp" && t + 2 < tokens.size() && tokens[t + 2].kind == Token::String) {
            *xmp = tokens[t + 2].value;
        } else if (head == "metadata") {
            // (key "value") children
            qsizetype k = t + 2;
            int depth = 1;
            while (k < tokens.size() && depth > 0) {
                if (tokens[k].kind == Token::Open && depth == 1 && k + 2 < tokens.size()
                    && tokens[k + 1].kind == Token::Symbol && tokens[k + 2].kind == Token::String) {
                    const QString key = QString::fromLatin1(tokens[k + 1].value).toLower();
                    if (!meta->contains(key)) {
                        meta->insert(key, cleanText(decode8bit(tokens[k + 2].value, 1252)));
                    }
                }
                if (tokens[k].kind == Token::Open) {
                    ++depth;
                } else if (tokens[k].kind == Token::Close) {
                    --depth;
                }
                ++k;
            }
        }
    }
}

struct DjvuInfo {
    int pageCount = 0;
    QList<QByteArray> annotations;  // decoded ANTa/ANTz texts
};

void collectAnnotations(QIODevice *device, qint64 formPos, DjvuInfo *info)
{
    const QByteArray header = readAt(device, formPos, 12);
    if (!header.startsWith("FORM")) {
        return;
    }
    const qint64 end = formPos + 8 + be32(header, 4);
    for (const IffChunk &chunk : iffChildren(device, formPos + 12, end, 512)) {
        if ((chunk.id == "ANTa" || chunk.id == "ANTz") && chunk.size > 0 && chunk.size < 4 * 1024 * 1024) {
            const QByteArray data = readAt(device, chunk.dataPos, chunk.size);
            if (chunk.id == "ANTa") {
                info->annotations.append(data);
            } else {
                const QByteArray decoded = bzzDecode(data);
                if (!decoded.isEmpty()) {
                    info->annotations.append(decoded);
                }
            }
        }
    }
}

DjvuInfo readDjvuInfo(QIODevice *device)
{
    DjvuInfo info;
    const QByteArray head = readAt(device, 0, 16);
    if (!head.startsWith("AT&TFORM")) {
        return info;
    }
    const qint64 fileSize = device->size();
    const qint64 formEnd = qMin<qint64>(fileSize, 12 + be32(head, 8));
    const QByteArray type = head.mid(12, 4);
    if (type == "DJVU" || type == "DJVI") {
        info.pageCount = type == "DJVU" ? 1 : 0;
        collectAnnotations(device, 4, &info);
        return info;
    }
    if (type != "DJVM") {
        return info;
    }
    const QList<IffChunk> top = iffChildren(device, 16, formEnd, 1);
    if (top.isEmpty() || top.first().id != "DIRM") {
        return info;
    }
    const QByteArray dirm = readAt(device, top.first().dataPos, qMin<qint64>(top.first().size, 16 * 1024 * 1024));
    if (dirm.size() < 3) {
        return info;
    }
    const bool bundled = uchar(dirm[0]) & 0x80;
    const int count = int(be16(dirm, 1));
    QList<qint64> offsets;
    qsizetype pos = 3;
    if (bundled) {
        for (int i = 0; i < count && pos + 4 <= dirm.size(); ++i, pos += 4) {
            offsets.append(be32(dirm, pos));
        }
    }
    const QByteArray table = bzzDecode(dirm.mid(pos));
    QList<int> flags;
    if (table.size() >= count * 4) {
        for (int i = 0; i < count; ++i) {
            flags.append(uchar(table[count * 3 + i]) & 0x3f);
        }
        info.pageCount = int(std::count(flags.cbegin(), flags.cend(), 1));
    }
    if (!bundled) {
        return info;
    }
    auto formAt = [&](qint64 offset) -> qint64 {
        if (readAt(device, offset, 4) == "FORM") {
            return offset;
        }
        if (readAt(device, offset + 4, 4) == "FORM") {
            return offset + 4;
        }
        return -1;
    };
    if (flags.isEmpty()) {
        // BZZ part unreadable: count pages from the component headers.
        for (qint64 offset : std::as_const(offsets)) {
            const qint64 form = formAt(offset);
            if (form >= 0 && readAt(device, form + 8, 4) == "DJVU") {
                ++info.pageCount;
            }
        }
    }
    // Shared annotations (included files) and the first two pages.
    int pagesSeen = 0;
    int includesSeen = 0;
    for (int i = 0; i < offsets.size(); ++i) {
        const int kind = i < flags.size() ? flags[i] : -1;
        const qint64 form = formAt(offsets[i]);
        if (form < 0) {
            continue;
        }
        const QByteArray formType = readAt(device, form + 8, 4);
        if (formType == "DJVI" && includesSeen < 16) {
            ++includesSeen;
            collectAnnotations(device, form, &info);
        } else if (formType == "DJVU" && (kind == 1 || kind == -1) && pagesSeen < 2) {
            ++pagesSeen;
            collectAnnotations(device, form, &info);
        }
        if (pagesSeen >= 2 && (includesSeen >= 16 || i > 64)) {
            break;
        }
    }
    return info;
}

Metadata readDjvu(QIODevice *device)
{
    Metadata meta;
    const DjvuInfo info = readDjvuInfo(device);
    meta.pageCount = info.pageCount;
    QHash<QString, QString> values;
    QByteArray xmp;
    for (const QByteArray &annotation : info.annotations) {
        parseDjvuAnnotation(annotation, &values, &xmp);
    }
    meta.title = values.value(QStringLiteral("title"));
    if (meta.title.isEmpty()) {
        meta.title = values.value(QStringLiteral("booktitle"));
    }
    const QString author = values.value(QStringLiteral("author"));
    if (!author.isEmpty()) {
        meta.authors.append(author);
    }
    meta.year = yearOf(values.value(QStringLiteral("year")));
    meta.publisher = values.value(QStringLiteral("publisher"));
    meta.isbn = values.value(QStringLiteral("isbn"));
    meta.keywords = values.value(QStringLiteral("keywords"));
    meta.language = values.value(QStringLiteral("language"), values.value(QStringLiteral("lang")));
    for (const char *key : {"abstract", "description", "subject", "note", "annote"}) {
        if (meta.annotation.isEmpty()) {
            meta.annotation = values.value(QString::fromLatin1(key));
        }
    }
    if (!xmp.isEmpty()) {
        const QHash<QString, QStringList> x = parseXmp(xmp);
        if (meta.title.isEmpty()) {
            meta.title = x.value(QStringLiteral("title")).value(0);
        }
        if (meta.authors.isEmpty()) {
            meta.authors = x.value(QStringLiteral("creator"));
        }
        if (meta.language.isEmpty()) {
            meta.language = x.value(QStringLiteral("language")).value(0);
        }
    }
    finalize(&meta);
    return meta;
}

QByteArray readDjvuCover(QIODevice *device, int maxSide)
{
    const QString ddjvu = ddjvuExecutable();
    if (ddjvu.isEmpty() || !readAt(device, 0, 8).startsWith("AT&TFORM")) {
        return {};
    }
    QTemporaryDir dir;
    if (!dir.isValid()) {
        return {};
    }
    QString input;
    if (auto *file = qobject_cast<QFile *>(device); file && !file->fileName().isEmpty() && QFileInfo::exists(file->fileName())) {
        input = file->fileName();
    } else {
        input = dir.filePath(QStringLiteral("input.djvu"));
        QFile out(input);
        if (!out.open(QIODevice::WriteOnly) || !device->seek(0)) {
            return {};
        }
        while (!device->atEnd()) {
            const QByteArray chunk = device->read(1 << 20);
            if (chunk.isEmpty() || out.write(chunk) != chunk.size()) {
                break;
            }
        }
        out.close();
    }
    const QString output = dir.filePath(QStringLiteral("cover.ppm"));
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(ddjvu, {QStringLiteral("-format=ppm"), QStringLiteral("-page=1"),
                          QStringLiteral("-size=%1x%1").arg(maxSide), input, output});
    if (!process.waitForStarted(5000)) {
        return {};
    }
    if (!process.waitForFinished(20000)) {
        process.kill();
        process.waitForFinished(2000);
        return {};
    }
    QImage image(output, "PPM");
    if (image.isNull()) {
        image.load(output);
    }
    if (image.isNull()) {
        return {};
    }
    if (qMax(image.width(), image.height()) > maxSide) {
        image = image.scaled(maxSide, maxSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    return imageToJpeg(image);
}

// ---------------------------------------------------------------------------------------------
// MOBI / AZW3 (PalmDB + MOBI header + EXTH)

struct MobiBook {
    QList<qint64> recordOffsets;
    qint64 fileSize = 0;
    QByteArray record0;
    QMultiHash<int, QByteArray> exth;
    QList<int> exthOrder;
    QList<QByteArray> exthValues;
    int encoding = 1252;
    QString fullName;
    quint32 locale = 0;
    quint32 firstImage = 0xffffffff;
    bool valid = false;
};

MobiBook readMobiHeader(QIODevice *device)
{
    MobiBook book;
    book.fileSize = device->size();
    const QByteArray palm = readAt(device, 0, 78);
    if (palm.size() < 78) {
        return book;
    }
    const QByteArray typeCreator = palm.mid(60, 8);
    if (typeCreator != "BOOKMOBI" && typeCreator != "TEXtREAd") {
        return book;
    }
    const int count = int(be16(palm, 76));
    if (count <= 0) {
        return book;
    }
    const QByteArray list = readAt(device, 78, qint64(count) * 8);
    for (int i = 0; i < count && (i + 1) * 8 <= list.size(); ++i) {
        book.recordOffsets.append(be32(list, i * 8));
    }
    if (book.recordOffsets.isEmpty()) {
        return book;
    }
    const qint64 r0 = book.recordOffsets[0];
    const qint64 r0end = book.recordOffsets.size() > 1 ? book.recordOffsets[1] : book.fileSize;
    book.record0 = readAt(device, r0, qBound<qint64>(0, r0end - r0, 1024ll * 1024));
    const QByteArray &rec = book.record0;
    if (rec.size() < 16) {
        return book;
    }
    book.valid = true;
    if (rec.mid(16, 4) != "MOBI") {
        return book;  // plain PalmDOC: no metadata
    }
    const quint32 headerLength = be32(rec, 20);
    book.encoding = be32(rec, 28) == 65001 ? 65001 : 1252;
    const quint32 nameOffset = be32(rec, 84);
    const quint32 nameLength = be32(rec, 88);
    if (nameOffset > 0 && nameOffset < quint32(rec.size()) && nameLength < 4096) {
        book.fullName = decodeCodepage(rec.mid(nameOffset, nameLength), book.encoding);
    }
    book.locale = be32(rec, 92);
    if (headerLength >= 0x5c + 4) {
        book.firstImage = be32(rec, 108);
    }
    const quint32 exthFlags = be32(rec, 128);
    const qsizetype exthPos = 16 + headerLength;
    if ((exthFlags & 0x40) && rec.mid(exthPos, 4) == "EXTH") {
        const quint32 records = be32(rec, exthPos + 8);
        qsizetype pos = exthPos + 12;
        for (quint32 i = 0; i < records && i < 4096 && pos + 8 <= rec.size(); ++i) {
            const int type = int(be32(rec, pos));
            const quint32 length = be32(rec, pos + 4);
            if (length < 8 || pos + length > quint32(rec.size())) {
                break;
            }
            book.exthOrder.append(type);
            book.exthValues.append(rec.mid(pos + 8, length - 8));
            pos += length;
        }
    }
    return book;
}

Metadata readMobi(QIODevice *device)
{
    Metadata meta;
    const MobiBook book = readMobiHeader(device);
    if (!book.valid) {
        return meta;
    }
    auto text = [&](const QByteArray &bytes) { return cleanText(decodeCodepage(bytes, book.encoding)); };
    QString updatedTitle;
    QString description;
    for (int i = 0; i < book.exthOrder.size(); ++i) {
        const QByteArray &value = book.exthValues[i];
        switch (book.exthOrder[i]) {
        case 100: meta.authors.append(text(value)); break;
        case 101: meta.publisher = text(value); break;
        case 103: description = decodeCodepage(value, book.encoding); break;
        case 104: meta.isbn = text(value); break;
        case 105:
            meta.keywords += (meta.keywords.isEmpty() ? QString() : QStringLiteral(", ")) + text(value);
            break;
        case 106: meta.year = yearOf(text(value)); break;
        case 503: updatedTitle = text(value); break;
        case 524: meta.language = text(value); break;
        default: break;
        }
    }
    meta.title = !updatedTitle.isEmpty() ? updatedTitle : cleanText(book.fullName);
    if (meta.title.isEmpty() && book.record0.size() >= 16 && readAt(device, 0, 32).size() == 32) {
        meta.title = cleanText(QString::fromLatin1(readAt(device, 0, 32)).section(QChar(0), 0, 0).replace(QLatin1Char('_'), QLatin1Char(' ')));
    }
    if (!description.isEmpty()) {
        meta.annotation = BookContent::htmlToPlainText(description, kMaxAnnotationLength);
    }
    if (meta.language.isEmpty() && book.locale) {
        meta.language = lcidToLanguage(book.locale & 0xffff);
    }
    finalize(&meta);
    return meta;
}

QByteArray readMobiCover(QIODevice *device, int maxSide)
{
    const MobiBook book = readMobiHeader(device);
    if (!book.valid || book.firstImage == 0xffffffff) {
        return {};
    }
    qint64 offset = -1;
    for (const int wanted : {201, 202}) {
        for (int i = 0; i < book.exthOrder.size() && offset < 0; ++i) {
            if (book.exthOrder[i] == wanted && book.exthValues[i].size() >= 4) {
                const quint32 value = be32(book.exthValues[i], 0);
                if (value != 0xffffffff) {
                    offset = value;
                }
            }
        }
        if (offset >= 0) {
            break;
        }
    }
    QList<qint64> candidates;
    if (offset >= 0) {
        candidates.append(book.firstImage + offset);
    }
    candidates.append(book.firstImage);  // no EXTH cover: the first image is usually the cover
    for (const qint64 index : std::as_const(candidates)) {
        if (index <= 0 || index >= book.recordOffsets.size()) {
            continue;
        }
        const qint64 start = book.recordOffsets[index];
        const qint64 end = index + 1 < book.recordOffsets.size() ? book.recordOffsets[index + 1] : book.fileSize;
        if (end <= start || end - start > 32 * 1024 * 1024) {
            continue;
        }
        const QByteArray cover = fitCover(readAt(device, start, end - start), maxSide);
        if (!cover.isEmpty()) {
            return cover;
        }
    }
    return {};
}

// ---------------------------------------------------------------------------------------------
// DOCX (Office Open XML)

bool openZip(ZipReader *zip, QIODevice *device)
{
    QString error;
    if (auto *file = qobject_cast<QFile *>(device); file && !file->fileName().isEmpty() && QFileInfo::exists(file->fileName())) {
        return zip->openFile(file->fileName(), &error);
    }
    if (device->size() > 512ll * 1024 * 1024 || !device->seek(0)) {
        return false;
    }
    return zip->openData(device->readAll(), &error);
}

Metadata readDocx(QIODevice *device)
{
    Metadata meta;
    ZipReader zip;
    if (!openZip(&zip, device)) {
        return meta;
    }
    QString error;
    int creationYear = 0;
    const QByteArray core = zip.findEntry(QStringLiteral("docProps/core.xml"))
                                ? zip.read(QStringLiteral("docProps/core.xml"), &error)
                                : QByteArray();
    QXmlStreamReader reader(core);
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement()) {
            continue;
        }
        const QString name = reader.name().toString();
        const QString prefix = reader.prefix().toString();
        if (name == QLatin1String("title")) {
            meta.title = reader.readElementText(QXmlStreamReader::IncludeChildElements);
        } else if (name == QLatin1String("creator")) {
            meta.authors.append(reader.readElementText(QXmlStreamReader::IncludeChildElements));
        } else if (name == QLatin1String("language")) {
            meta.language = reader.readElementText(QXmlStreamReader::IncludeChildElements);
        } else if (name == QLatin1String("description")) {
            meta.annotation = reader.readElementText(QXmlStreamReader::IncludeChildElements);
        } else if (name == QLatin1String("subject")) {
            const QString subject = reader.readElementText(QXmlStreamReader::IncludeChildElements);
            if (meta.annotation.isEmpty()) {
                meta.annotation = subject;
            }
        } else if (name == QLatin1String("keywords")) {
            meta.keywords = reader.readElementText(QXmlStreamReader::IncludeChildElements);
        } else if (name == QLatin1String("publisher")) {
            meta.publisher = reader.readElementText(QXmlStreamReader::IncludeChildElements);
        } else if (name == QLatin1String("created") && prefix != QLatin1String("cp")) {
            creationYear = yearOf(reader.readElementText(QXmlStreamReader::IncludeChildElements));
        }
    }
    if (zip.findEntry(QStringLiteral("docProps/app.xml"))) {
        QXmlStreamReader app(zip.read(QStringLiteral("docProps/app.xml"), &error));
        while (!app.atEnd()) {
            app.readNext();
            if (app.isStartElement() && app.name() == QLatin1String("Pages")) {
                meta.pageCount = app.readElementText().toInt();
            }
        }
    }
    finalize(&meta, creationYear);
    return meta;
}

QByteArray readDocxCover(QIODevice *device, int maxSide)
{
    ZipReader zip;
    if (!openZip(&zip, device)) {
        return {};
    }
    QString error;
    for (const ZipEntry &entry : zip.entries()) {
        if (entry.name.startsWith(QLatin1String("docProps/thumbnail."), Qt::CaseInsensitive)) {
            const QByteArray cover = fitCover(zip.read(entry, &error), maxSide);
            if (!cover.isEmpty()) {
                return cover;
            }
        }
    }
    return {};
}

// ---------------------------------------------------------------------------------------------
// DOC (OLE2 Compound File Binary) → \005SummaryInformation property set

class CompoundFile {
public:
    explicit CompoundFile(QIODevice *device) : m_device(device) {}

    bool open()
    {
        m_header = readAt(m_device, 0, 512);
        if (m_header.size() < 512 || !m_header.startsWith("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1")) {
            return false;
        }
        const int shift = int(le16(m_header, 0x1E));
        const int miniShift = int(le16(m_header, 0x20));
        if (shift < 7 || shift > 16 || miniShift < 2 || miniShift > shift) {
            return false;
        }
        m_sectorSize = 1 << shift;
        m_miniSectorSize = 1 << miniShift;
        m_miniCutoff = le32(m_header, 0x38);
        // DIFAT: 109 entries in the header, then a chain of DIFAT sectors.
        for (int i = 0; i < 109; ++i) {
            const quint32 s = le32(m_header, 0x4C + i * 4);
            if (s >= 0xFFFFFFFA) {
                break;
            }
            m_fatSectors.append(s);
        }
        quint32 difat = le32(m_header, 0x44);
        for (int guard = 0; difat < 0xFFFFFFFA && guard < 4096; ++guard) {
            const QByteArray sector = readSector(difat);
            if (sector.size() < m_sectorSize) {
                break;
            }
            const int perSector = m_sectorSize / 4 - 1;
            for (int i = 0; i < perSector; ++i) {
                const quint32 s = le32(sector, i * 4);
                if (s < 0xFFFFFFFA) {
                    m_fatSectors.append(s);
                }
            }
            difat = le32(sector, perSector * 4);
        }
        // Directory.
        const QByteArray dir = readChain(le32(m_header, 0x30), 4 * 1024 * 1024);
        for (qsizetype pos = 0; pos + 128 <= dir.size(); pos += 128) {
            DirEntry entry;
            const int nameLength = qBound(0, int(le16(dir, pos + 64)), 64);
            entry.name = QString::fromUtf16(reinterpret_cast<const char16_t *>(dir.constData() + pos),
                                            qMax(0, nameLength / 2 - 1));
            entry.type = uchar(dir[pos + 66]);
            entry.start = le32(dir, pos + 116);
            entry.size = le64(dir, pos + 120);
            if (m_sectorSize == 512) {
                entry.size &= 0xffffffffu;
            }
            m_entries.append(entry);
        }
        return !m_entries.isEmpty() && m_entries.first().type == 5;
    }

    QByteArray stream(const QString &name, qint64 maxSize)
    {
        for (const DirEntry &entry : std::as_const(m_entries)) {
            if (entry.type == 2 && entry.name == name) {
                const qint64 size = qMin<qint64>(entry.size, maxSize);
                if (entry.size < m_miniCutoff) {
                    if (m_miniStream.isEmpty()) {
                        m_miniStream = readChain(m_entries.first().start, qMin<qint64>(m_entries.first().size, 64 * 1024 * 1024));
                    }
                    return readMiniChain(entry.start, size);
                }
                return readChain(entry.start, size);
            }
        }
        return {};
    }

private:
    struct DirEntry {
        QString name;
        int type = 0;
        quint32 start = 0;
        quint64 size = 0;
    };

    QByteArray readSector(quint32 sector)
    {
        return readAt(m_device, (qint64(sector) + 1) * m_sectorSize, m_sectorSize);
    }

    quint32 fatEntry(quint32 sector)
    {
        const int perSector = m_sectorSize / 4;
        const quint32 fatIndex = sector / perSector;
        if (fatIndex >= quint32(m_fatSectors.size())) {
            return 0xFFFFFFFE;
        }
        auto it = m_fatCache.constFind(fatIndex);
        if (it == m_fatCache.constEnd()) {
            if (m_fatCache.size() > 256) {
                m_fatCache.clear();
            }
            it = m_fatCache.insert(fatIndex, readSector(m_fatSectors[fatIndex]));
        }
        return le32(*it, (sector % perSector) * 4);
    }

    QByteArray readChain(quint32 start, qint64 maxSize)
    {
        QByteArray out;
        quint32 sector = start;
        for (int guard = 0; sector < 0xFFFFFFFA && out.size() < maxSize && guard < 1000000; ++guard) {
            const QByteArray data = readSector(sector);
            if (data.isEmpty()) {
                break;
            }
            out += data;
            sector = fatEntry(sector);
        }
        return out.left(maxSize);
    }

    QByteArray readMiniChain(quint32 start, qint64 size)
    {
        if (m_miniFat.isEmpty()) {
            m_miniFat = readChain(le32(m_header, 0x3C), qint64(le32(m_header, 0x40)) * m_sectorSize);
        }
        QByteArray out;
        quint32 sector = start;
        for (int guard = 0; sector < 0xFFFFFFFA && out.size() < size && guard < 100000; ++guard) {
            const qint64 pos = qint64(sector) * m_miniSectorSize;
            if (pos + m_miniSectorSize > m_miniStream.size()) {
                break;
            }
            out += m_miniStream.mid(pos, m_miniSectorSize);
            sector = qint64(sector) * 4 + 4 <= m_miniFat.size() ? le32(m_miniFat, sector * 4) : 0xFFFFFFFE;
        }
        return out.left(size);
    }

    QIODevice *m_device;
    QByteArray m_header;
    int m_sectorSize = 512;
    int m_miniSectorSize = 64;
    quint32 m_miniCutoff = 4096;
    QList<quint32> m_fatSectors;
    QHash<quint32, QByteArray> m_fatCache;
    QList<DirEntry> m_entries;
    QByteArray m_miniStream;
    QByteArray m_miniFat;
};

Metadata readDoc(QIODevice *device)
{
    Metadata meta;
    CompoundFile cfb(device);
    if (!cfb.open()) {
        return meta;
    }
    const QByteArray si = cfb.stream(QStringLiteral("\005SummaryInformation"), 1024 * 1024);
    if (si.size() < 48 || le16(si, 0) != 0xFFFE) {
        finalize(&meta);
        return meta;
    }
    const qsizetype set = le32(si, 44);
    const quint32 count = le32(si, set + 4);
    struct Property {
        quint32 id;
        qsizetype offset;
    };
    QList<Property> properties;
    int codepage = 1252;
    for (quint32 i = 0; i < count && i < 1024; ++i) {
        const quint32 id = le32(si, set + 8 + i * 8);
        const qsizetype offset = set + le32(si, set + 12 + i * 8);
        if (offset + 4 > si.size()) {
            continue;
        }
        if (id == 1 && le32(si, offset) == 2) {  // codepage, VT_I2
            codepage = int(qint16(le16(si, offset + 4)));
            if (codepage < 0) {
                codepage += 65536;
            }
        }
        properties.append({id, offset});
    }
    int creationYear = 0;
    for (const Property &property : std::as_const(properties)) {
        const quint32 type = le32(si, property.offset);
        QString value;
        if (type == 30) {  // VT_LPSTR
            const quint32 size = le32(si, property.offset + 4);
            QByteArray bytes = si.mid(property.offset + 8, qMin<quint32>(size, 65536));
            if (codepage == 1200) {
                value = decodeCodepage(bytes, 1200);
            } else {
                const qsizetype nul = bytes.indexOf('\0');
                if (nul >= 0) {
                    bytes.truncate(nul);
                }
                value = codepage == 1252 || codepage == 0 ? decode8bit(bytes, 1252) : decodeCodepage(bytes, codepage);
            }
        } else if (type == 31) {  // VT_LPWSTR
            const quint32 chars = le32(si, property.offset + 4);
            value = decodeCodepage(si.mid(property.offset + 8, qMin<quint32>(chars, 32768) * 2), 1200);
        } else if (type == 64 && property.id == 12) {  // VT_FILETIME creation time
            const quint64 filetime = le64(si, property.offset + 4);
            if (filetime > 0) {
                const qint64 msecs = qint64(filetime / 10000) - 11644473600000ll;
                creationYear = QDateTime::fromMSecsSinceEpoch(msecs, QTimeZone::UTC).date().year();
            }
            continue;
        } else if (type == 3 && property.id == 14) {  // VT_I4 page count
            meta.pageCount = int(le32(si, property.offset + 4));
            continue;
        } else {
            continue;
        }
        value = cleanText(value.section(QChar(0), 0, 0));
        switch (property.id) {
        case 2: meta.title = value; break;
        case 3: meta.annotation = value; break;
        case 4: if (!value.isEmpty()) meta.authors.append(value); break;
        case 5: meta.keywords = value; break;
        case 6: if (meta.annotation.isEmpty()) meta.annotation = value; break;
        default: break;
        }
    }
    finalize(&meta, creationYear);
    return meta;
}

// ---------------------------------------------------------------------------------------------
// RTF ({\info ...})

Metadata readRtf(QIODevice *device)
{
    Metadata meta;
    const QByteArray data = readAt(device, 0, 256 * 1024);
    if (!data.startsWith("{\\rtf")) {
        return meta;
    }
    enum Dest { None, Skip, Info, Title, Author, Subject, Keywords, Comment, Creatim, Company };
    struct Group {
        Dest dest = None;
        int uc = 1;
    };
    QList<Group> stack{Group()};
    int codepage = 0;
    bool cyrillicCharset = false;
    QHash<int, QByteArray> pending;  // dest → undecoded 8-bit bytes
    QHash<int, QString> texts;
    int creationYear = 0;
    int skipChars = 0;
    bool infoDone = false;
    auto flush = [&](int dest) {
        QByteArray &bytes = pending[dest];
        if (!bytes.isEmpty()) {
            const int cp = codepage ? codepage : (cyrillicCharset ? 1251 : 1252);
            texts[dest] += cp == 1252 ? decode8bit(bytes, 1252) : decodeCodepage(bytes, cp);
            bytes.clear();
        }
    };
    auto append = [&](QChar c) {
        const Dest dest = stack.last().dest;
        if (dest >= Title && dest <= Company && dest != Creatim) {
            flush(dest);
            texts[dest] += c;
        }
    };
    qsizetype i = 0;
    while (i < data.size() && !infoDone) {
        const char c = data[i];
        if (c == '{') {
            stack.append(stack.last());
            if (stack.last().dest >= Title) {
                // Nested group inside a field: keep the destination.
            } else if (stack.last().dest == Info) {
                stack.last().dest = Skip;  // unknown child until its control word says otherwise
            }
            skipChars = 0;
            ++i;
            if (stack.size() > 500) {
                break;
            }
            continue;
        }
        if (c == '}') {
            const Dest closing = stack.last().dest;
            flush(closing);
            if (stack.size() > 1) {
                stack.removeLast();
            }
            if (closing == Info && stack.last().dest != Info) {
                infoDone = true;
            }
            skipChars = 0;
            ++i;
            continue;
        }
        if (c == '\\') {
            if (i + 1 >= data.size()) {
                break;
            }
            const char n = data[i + 1];
            if (n == '\'' && i + 3 < data.size()) {
                bool ok = false;
                const int value = data.mid(i + 2, 2).toInt(&ok, 16);
                i += 4;
                if (skipChars > 0) {
                    --skipChars;
                    continue;
                }
                const Dest dest = stack.last().dest;
                if (ok && dest >= Title && dest <= Company && dest != Creatim) {
                    pending[dest] += char(value);
                }
                continue;
            }
            if (!((n >= 'a' && n <= 'z') || (n >= 'A' && n <= 'Z'))) {
                i += 2;
                if (n == '*') {
                    if (stack.last().dest == None || stack.last().dest == Info || stack.last().dest == Skip) {
                        stack.last().dest = stack.last().dest == None ? Skip : stack.last().dest;
                    }
                    continue;
                }
                if (skipChars > 0) {
                    --skipChars;
                    continue;
                }
                if (n == '\\' || n == '{' || n == '}') {
                    append(QLatin1Char(n));
                } else if (n == '~') {
                    append(QChar(0xA0));
                } else if (n == '\n' || n == '\r') {
                    append(QLatin1Char(' '));
                }
                continue;
            }
            qsizetype p = i + 1;
            while (p < data.size() && ((data[p] >= 'a' && data[p] <= 'z') || (data[p] >= 'A' && data[p] <= 'Z')) && p - i < 40) {
                ++p;
            }
            const QByteArray word = data.mid(i + 1, p - i - 1);
            qsizetype q = p;
            if (q < data.size() && data[q] == '-') {
                ++q;
            }
            while (q < data.size() && data[q] >= '0' && data[q] <= '9' && q - p < 11) {
                ++q;
            }
            const bool hasParam = q > p && !(q == p + 1 && data[p] == '-');
            const int param = hasParam ? data.mid(p, q - p).toInt() : 0;
            i = q;
            if (i < data.size() && data[i] == ' ') {
                ++i;
            }
            Dest &dest = stack.last().dest;
            if (word == "ansicpg" && hasParam) {
                codepage = param;
            } else if (word == "fcharset" && param == 204) {
                cyrillicCharset = true;
            } else if (word == "info") {
                dest = Info;
            } else if (dest == Skip && stack.size() >= 2 && stack[stack.size() - 2].dest == Info) {
                if (word == "title") {
                    dest = Title;
                } else if (word == "author") {
                    dest = Author;
                } else if (word == "subject") {
                    dest = Subject;
                } else if (word == "keywords") {
                    dest = Keywords;
                } else if (word == "doccomm") {
                    dest = Comment;
                } else if (word == "creatim") {
                    dest = Creatim;
                } else if (word == "company") {
                    dest = Company;
                }
            } else if (dest == Creatim && word == "yr") {
                creationYear = param;
            } else if (word == "uc" && hasParam) {
                stack.last().uc = qBound(0, param, 10);
            } else if (word == "u" && hasParam) {
                append(QChar(char16_t(param < 0 ? param + 65536 : param)));
                skipChars = stack.last().uc;
            } else if (word == "par" || word == "line" || word == "tab") {
                append(QLatin1Char(' '));
            } else if (word == "fonttbl" || word == "colortbl" || word == "stylesheet" || word == "pict"
                       || word == "object" || word == "header" || word == "footer") {
                if (dest == None) {
                    dest = Skip;
                }
            }
            continue;
        }
        if (c == '\r' || c == '\n') {
            ++i;
            continue;
        }
        if (skipChars > 0) {
            --skipChars;
            ++i;
            continue;
        }
        if (uchar(c) >= 0x80) {
            // Raw 8-bit text (some writers do not escape it as \'hh).
            const Dest dest = stack.last().dest;
            if (dest >= Title && dest <= Company && dest != Creatim) {
                pending[dest] += c;
            }
        } else {
            append(QLatin1Char(c));
        }
        ++i;
    }
    for (int dest : pending.keys()) {
        flush(dest);
    }
    meta.title = texts.value(Title);
    const QString author = texts.value(Author);
    if (!author.trimmed().isEmpty()) {
        meta.authors.append(author);
    }
    meta.annotation = texts.value(Subject).trimmed();
    if (meta.annotation.isEmpty()) {
        meta.annotation = texts.value(Comment).trimmed();
    }
    meta.keywords = texts.value(Keywords);
    finalize(&meta, creationYear);
    return meta;
}

// ---------------------------------------------------------------------------------------------
// CHM (ITSF / ITSP / PMGL) → /#SYSTEM title

quint64 readEncint(const QByteArray &data, qsizetype *pos)
{
    quint64 value = 0;
    for (int i = 0; i < 9 && *pos < data.size(); ++i) {
        const uchar b = uchar(data[(*pos)++]);
        value = (value << 7) | (b & 0x7f);
        if (!(b & 0x80)) {
            return value;
        }
    }
    *pos = data.size();
    return 0;
}

Metadata readChm(QIODevice *device)
{
    Metadata meta;
    const QByteArray itsf = readAt(device, 0, 0x60);
    if (itsf.size() < 0x58 || !itsf.startsWith("ITSF")) {
        return meta;
    }
    const quint32 version = le32(itsf, 4);
    quint32 lcid = le32(itsf, 20);
    const qint64 dirOffset = qint64(le64(itsf, 0x48));
    const qint64 dirLength = qint64(le64(itsf, 0x50));
    qint64 contentOffset = version >= 3 && itsf.size() >= 0x60 && le32(itsf, 8) >= 0x60 ? qint64(le64(itsf, 0x58)) : 0;
    if (contentOffset <= 0) {
        contentOffset = dirOffset + dirLength;
    }
    const QByteArray itsp = readAt(device, dirOffset, 0x54);
    if (itsp.size() < 0x54 || !itsp.startsWith("ITSP")) {
        return meta;
    }
    const qint64 itspLength = le32(itsp, 8);
    const quint32 chunkSize = le32(itsp, 16);
    const qint32 firstPmgl = qint32(le32(itsp, 32));
    const quint32 chunks = le32(itsp, 44);
    if (chunkSize < 32 || chunkSize > 1024 * 1024 || firstPmgl < 0) {
        return meta;
    }
    qint64 systemOffset = -1;
    qint64 systemLength = 0;
    qint32 chunk = firstPmgl;
    for (int guard = 0; chunk >= 0 && quint32(chunk) < chunks && guard < 4096 && systemOffset < 0; ++guard) {
        const QByteArray data = readAt(device, dirOffset + itspLength + qint64(chunk) * chunkSize, chunkSize);
        if (data.size() < 20 || !data.startsWith("PMGL")) {
            break;
        }
        const qsizetype end = data.size() - qsizetype(le32(data, 4));
        qsizetype pos = 20;
        while (pos < end) {
            const quint64 nameLength = readEncint(data, &pos);
            if (nameLength == 0 || pos + qsizetype(nameLength) > end) {
                break;
            }
            const QByteArray name = data.mid(pos, qsizetype(nameLength));
            pos += qsizetype(nameLength);
            const quint64 section = readEncint(data, &pos);
            const quint64 offset = readEncint(data, &pos);
            const quint64 length = readEncint(data, &pos);
            if (name == "/#SYSTEM" && section == 0) {
                systemOffset = contentOffset + qint64(offset);
                systemLength = qint64(length);
                break;
            }
        }
        chunk = qint32(le32(data, 16));
    }
    if (systemOffset < 0 || systemLength <= 4 || systemLength > 1024 * 1024) {
        finalize(&meta);
        return meta;
    }
    const QByteArray system = readAt(device, systemOffset, systemLength);
    QByteArray title;
    for (qsizetype pos = 4; pos + 4 <= system.size();) {
        const quint32 code = le16(system, pos);
        const quint32 length = le16(system, pos + 2);
        const QByteArray value = system.mid(pos + 4, length);
        if (code == 3) {
            title = value.left(value.indexOf('\0') >= 0 ? value.indexOf('\0') : value.size());
        } else if (code == 4 && value.size() >= 4 && le32(value, 0)) {
            lcid = le32(value, 0);
        }
        pos += 4 + length;
    }
    const int codepage = lcidCodepage(lcid);
    meta.title = isValidUtf8(title) ? QString::fromUtf8(title) : decodeCodepage(title, codepage);
    meta.language = lcidToLanguage(lcid);
    finalize(&meta);
    return meta;
}

// ---------------------------------------------------------------------------------------------
// File names

bool isInitial(const QString &word)
{
    // "J.", "Фр.", "Дж.", "L.D.", "A.-B."
    // Also an initial glued to the surname: "С.Плохий", "S.Kochan".
    static const QRegularExpression re(
        QStringLiteral("^(\\p{Lu}\\p{Ll}{0,2}\\.)([-]?\\p{Lu}\\p{Ll}{0,2}\\.)*(\\p{Lu}\\p{Ll}+(-\\p{Lu}\\p{Ll}+)?)?$"));
    return re.match(word).hasMatch();
}

bool looksLikeName(const QString &author)
{
    const QStringList words = author.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (words.isEmpty() || words.size() > 6) {
        return false;
    }
    static const QStringList particles = {QStringLiteral("von"), QStringLiteral("van"), QStringLiteral("de"),
                                          QStringLiteral("der"), QStringLiteral("den"), QStringLiteral("da"),
                                          QStringLiteral("di"),  QStringLiteral("du"),  QStringLiteral("le"),
                                          QStringLiteral("la"),  QStringLiteral("ibn"), QStringLiteral("bin"),
                                          QStringLiteral("dos"), QStringLiteral("del"), QStringLiteral("ten"),
                                          QStringLiteral("фон"), QStringLiteral("ван"), QStringLiteral("де")};
    static const QRegularExpression nameWord(QStringLiteral("^\\p{Lu}[\\p{L}'’]*(-\\p{L}[\\p{L}'’]*)*\\.?$"));
    static const QStringList titleWords = {
        QStringLiteral("The"),     QStringLiteral("A"),        QStringLiteral("An"),     QStringLiteral("Of"),
        QStringLiteral("And"),     QStringLiteral("In"),       QStringLiteral("To"),     QStringLiteral("For"),
        QStringLiteral("With"),    QStringLiteral("On"),       QStringLiteral("How"),    QStringLiteral("What"),
        QStringLiteral("Why"),     QStringLiteral("Learning"), QStringLiteral("Guide"),  QStringLiteral("Handbook"),
        QStringLiteral("Introduction"), QStringLiteral("Programming"), QStringLiteral("History"),
        QStringLiteral("Book"),    QStringLiteral("Part"),     QStringLiteral("Volume"), QStringLiteral("Vol"),
        QStringLiteral("Chapter"), QStringLiteral("Edition"),  QStringLiteral("Том"),    QStringLiteral("Часть"),
        QStringLiteral("Книга"),   QStringLiteral("История"),  QStringLiteral("Глава")};
    int letters = 0;
    for (const QString &word : words) {
        if (word.contains(QRegularExpression(QStringLiteral("\\d")))) {
            return false;
        }
        if (particles.contains(word)) {
            continue;
        }
        if (titleWords.contains(word, Qt::CaseSensitive)) {
            return false;
        }
        if (!isInitial(word) && !nameWord.match(word).hasMatch()) {
            return false;
        }
        letters += int(word.size());
    }
    return letters >= 2;
}

// "Burns B., Beda J., and Evenson L." → authors when every part looks like a name; else empty.
QStringList authorsIfNames(const QString &raw)
{
    static const QRegularExpression notes(
        QStringLiteral("\\s*\\([^()]*\\)|,?\\s+(and others|et al\\.?|и др\\.?|и другие)$"),
        QRegularExpression::CaseInsensitiveOption);
    QString text = raw;
    text.remove(notes);
    const QStringList authors = splitAuthors(text);
    if (authors.isEmpty() || authors.size() > 12) {
        return {};
    }
    for (const QString &author : authors) {
        if (!looksLikeName(author)) {
            return {};
        }
    }
    return authors;
}

QString trimSeparators(const QString &text)
{
    static const QRegularExpression edges(QStringLiteral("^[\\s\\-–—_.,;:]+|[\\s\\-–—_,;:]+$"));
    QString out = text;
    out.replace(edges, QString());
    // A trailing single dot goes, but "F.A.Q." / "Jr." style abbreviations stay.
    static const QRegularExpression trailingDot(QStringLiteral("(\\p{L}{3,}|[)\\]])\\.$"));
    if (trailingDot.match(out).hasMatch()) {
        out.chop(1);
    }
    return out.simplified();
}

NameInfo parseName(const QString &name, bool isFile)
{
    NameInfo info;
    QString stem = name;
    if (isFile) {
        static const QRegularExpression extension(QStringLiteral("\\.[A-Za-z0-9]{1,5}$"));
        stem.remove(extension);
    }
    // ':' is often stored as '_' ("Turn the Ship Around_ A True Story"); other '_' are spaces.
    stem.replace(QStringLiteral("_ "), QStringLiteral(": "));
    stem.replace(QLatin1Char('_'), QLatin1Char(' '));
    stem = stem.simplified();

    auto takeYear = [&](const QString &value) {
        const int year = value.toInt();
        if (isPlausibleYear(year) && !info.year) {
            info.year = year;
            return true;
        }
        return false;
    };
    // [torrents.ru], [2015] ...
    static const QRegularExpression brackets(QStringLiteral("\\s*\\[([^\\]]*)\\]"));
    for (auto it = brackets.globalMatch(stem); it.hasNext();) {
        const QString inside = it.next().captured(1).trimmed();
        if (inside.size() == 4) {
            takeYear(inside);
        }
    }
    stem.remove(brackets);
    // Trailing long numeric id (≥ 5 digits).
    static const QRegularExpression numericId(QStringLiteral("[\\s-]+\\d{5,}$"));
    stem.remove(numericId);
    // "(2010)" anywhere.
    static const QRegularExpression parenYear(QStringLiteral("\\s*\\((\\d{4})\\)"));
    for (auto it = parenYear.globalMatch(stem); it.hasNext();) {
        const auto m = it.next();
        if (takeYear(m.captured(1))) {
            stem.remove(m.capturedStart(), m.capturedLength());
            break;
        }
    }
    stem = stem.simplified();
    // Trailing year: "... - 2022", "..., 2022", "... 2015", "... истории. 2015".
    static const QRegularExpression trailingYear(QStringLiteral("(^|[\\s,.\\-–—]+)(\\d{4})\\.?$"));
    static const QRegularExpression rangeStart(QStringLiteral("(^|\\D)\\d{2,4}$"));
    if (const auto m = trailingYear.match(stem); m.hasMatch() && m.capturedStart() > 0
        && isPlausibleYear(m.captured(2).toInt())
        && !rangeStart.match(stem.left(m.capturedStart())).hasMatch()) {  // not "1835-1846"
        takeYear(m.captured(2));
        stem.truncate(m.capturedStart());
    }
    // Leading year: "1981 The Atlas Of Middle-Earth".
    static const QRegularExpression leadingYear(QStringLiteral("^(\\d{4})[\\s.\\-–—]+(?=\\S)"));
    if (const auto m = leadingYear.match(stem); m.hasMatch() && isPlausibleYear(m.captured(1).toInt()) && !info.year) {
        takeYear(m.captured(1));
        stem.remove(0, m.capturedLength());
    }
    stem = trimSeparators(stem);

    QString title = stem;
    // "Series - Т.33 - Author - Title": series with a volume number.
    {
        const QStringList parts = stem.split(QStringLiteral(" - "));
        static const QRegularExpression volume(
            QStringLiteral("^(т|том|vol|volume|вып|выпуск|кн|книга|book|часть|part|№|#)\\.?\\s*(\\d+)$"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        if (parts.size() >= 3) {
            if (const auto m = volume.match(parts[1].trimmed()); m.hasMatch()) {
                info.series = parts[0].trimmed();
                info.seriesNumber = m.captured(2).toInt();
                stem = parts.mid(2).join(QStringLiteral(" - "));
                title = stem;
            }
        }
    }
    // "Author - Title [- more]" (only ASCII hyphen / em dash with spaces separate; en dash does not).
    for (const QString &separator : {QStringLiteral(" - "), QStringLiteral(" — ")}) {
        const qsizetype at = stem.indexOf(separator);
        if (at <= 0) {
            continue;
        }
        const QStringList authors = authorsIfNames(stem.left(at));
        static const QRegularExpression letter(QStringLiteral("\\p{L}"));
        if (!authors.isEmpty() && stem.mid(at + separator.size()).contains(letter)) {
            info.authors = authors;
            title = trimSeparators(stem.mid(at + separator.size()));
        }
        break;
    }
    // "Title by Author"
    if (info.authors.isEmpty()) {
        const qsizetype at = stem.lastIndexOf(QStringLiteral(" by "), -1, Qt::CaseInsensitive);
        if (at > 0) {
            const QStringList authors = authorsIfNames(stem.mid(at + 4));
            if (!authors.isEmpty()) {
                info.authors = authors;
                title = trimSeparators(stem.left(at));
            }
        }
    }
    // Trailing "(Series)" → series, unless it is an edition / volume note.
    static const QRegularExpression series(QStringLiteral("\\s*\\(([^()]+)\\)$"));
    if (const auto m = series.match(title); m.hasMatch() && m.capturedStart() > 0) {
        const QString inside = m.captured(1).trimmed();
        static const QRegularExpression note(
            QStringLiteral("\\b(ed|edition|изд|издание|vol|volume|том|part|часть|книга|book|"
                           "\\d+(st|nd|rd|th)|pdf|djvu|ocr|scan|eng|rus)\\b|^[\\d\\s,.\\-+]+$"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        if (!note.match(inside).hasMatch() && info.series.isEmpty()) {
            info.series = inside;
            title = trimSeparators(title.left(m.capturedStart()));
        }
    }
    info.title = title;
    return info;
}

bool isJunkFileTitle(const QString &title)
{
    static const QRegularExpression junk(
        QStringLiteral("^(img|image|scan|page|doc|file|book|untitled|document|new|cover|файл|документ|книга)?"
                       "[\\s\\d_\\-.]*$"),
        QRegularExpression::CaseInsensitiveOption);
    return title.isEmpty() || junk.match(title).hasMatch();
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Public API

QString formatOfFile(const QString &fileName)
{
    const qsizetype dot = fileName.lastIndexOf(QLatin1Char('.'));
    if (dot < 0) {
        return {};
    }
    const QString ext = fileName.mid(dot + 1).toLower();
    static const QHash<QString, QString> formats = {
        {QStringLiteral("pdf"), QStringLiteral("pdf")},   {QStringLiteral("djvu"), QStringLiteral("djvu")},
        {QStringLiteral("djv"), QStringLiteral("djvu")},  {QStringLiteral("mobi"), QStringLiteral("mobi")},
        {QStringLiteral("prc"), QStringLiteral("mobi")},  {QStringLiteral("azw3"), QStringLiteral("azw3")},
        {QStringLiteral("azw"), QStringLiteral("azw3")},  {QStringLiteral("rtf"), QStringLiteral("rtf")},
        {QStringLiteral("doc"), QStringLiteral("doc")},   {QStringLiteral("docx"), QStringLiteral("docx")},
        {QStringLiteral("chm"), QStringLiteral("chm")},
    };
    return formats.value(ext);
}

QStringList supportedFormats()
{
    return {QStringLiteral("pdf"), QStringLiteral("djvu"), QStringLiteral("mobi"), QStringLiteral("azw3"),
            QStringLiteral("rtf"), QStringLiteral("doc"),  QStringLiteral("docx"), QStringLiteral("chm")};
}

Metadata readMetadata(const QString &format, QIODevice *device)
{
    if (!device || !device->isOpen() || !device->isReadable() || device->isSequential()) {
        return {};
    }
    const QString f = format.toLower();
    if (f == QLatin1String("pdf")) {
        return readPdf(device);
    }
    if (f == QLatin1String("djvu") || f == QLatin1String("djv")) {
        return readDjvu(device);
    }
    if (f == QLatin1String("mobi") || f == QLatin1String("azw3") || f == QLatin1String("azw") || f == QLatin1String("prc")) {
        return readMobi(device);
    }
    if (f == QLatin1String("docx")) {
        return readDocx(device);
    }
    if (f == QLatin1String("doc")) {
        // Some ".doc" files are RTF or DOCX in disguise.
        const QByteArray magic = readAt(device, 0, 8);
        if (magic.startsWith("{\\rtf")) {
            return readRtf(device);
        }
        if (magic.startsWith("PK")) {
            return readDocx(device);
        }
        return readDoc(device);
    }
    if (f == QLatin1String("rtf")) {
        return readRtf(device);
    }
    if (f == QLatin1String("chm")) {
        return readChm(device);
    }
    return {};
}

QByteArray readCover(const QString &format, QIODevice *device, int maxSide)
{
    if (!device || !device->isOpen() || !device->isReadable() || device->isSequential() || maxSide <= 0) {
        return {};
    }
    const QString f = format.toLower();
    if (f == QLatin1String("pdf")) {
#ifdef LIBKEEPER_HAS_QTPDF
        return readPdfCover(device, maxSide);
#else
        return {};
#endif
    }
    if (f == QLatin1String("djvu") || f == QLatin1String("djv")) {
        return readDjvuCover(device, maxSide);
    }
    if (f == QLatin1String("mobi") || f == QLatin1String("azw3") || f == QLatin1String("azw") || f == QLatin1String("prc")) {
        return readMobiCover(device, maxSide);
    }
    if (f == QLatin1String("docx") || (f == QLatin1String("doc") && readAt(device, 0, 2) == "PK")) {
        return readDocxCover(device, maxSide);
    }
    return {};
}

NameInfo parseFileName(const QString &relativePath)
{
    QString path = relativePath;
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.isEmpty()) {
        return {};
    }
    const QString fileName = parts.takeLast();
    NameInfo info = parseName(fileName, true);
    if (parts.isEmpty()) {
        return info;
    }
    const NameInfo folder = parseName(parts.last(), false);
    if (isJunkFileTitle(info.title) && !folder.title.isEmpty()) {
        // "Author - Title (2010)/img001.pdf": the folder describes the book.
        info.title = folder.title;
        if (info.authors.isEmpty()) {
            info.authors = folder.authors;
        }
        if (!info.year) {
            info.year = folder.year;
        }
        if (info.series.isEmpty()) {
            info.series = folder.series;
        }
        return info;
    }
    if (!folder.authors.isEmpty()) {
        // Book folder "Paul Wade - Convict Conditioning 1,2 + ... (2010)/Paul Wade - Convict Conditioning 1.pdf"
        bool sameAuthors = info.authors.isEmpty();
        for (const QString &author : std::as_const(info.authors)) {
            sameAuthors = sameAuthors || folder.authors.contains(author, Qt::CaseInsensitive);
        }
        if (sameAuthors) {
            if (info.authors.isEmpty()) {
                info.authors = folder.authors;
            }
            if (!info.year) {
                info.year = folder.year;
            }
        }
    }
    return info;
}

QString guessLanguage(const QString &text)
{
    int cyrillic = 0;
    int latin = 0;
    bool shortU = false;      // ў
    bool iDotted = false;     // і
    bool yi = false;          // ї є ґ
    bool yeruOrE = false;     // ы э
    bool hardSign = false;    // ъ
    bool otherCyrillic = false;
    for (const QChar ch : text) {
        const char16_t c = QChar::toLower(ch.unicode());
        if (c >= 0x0400 && c <= 0x04FF) {
            ++cyrillic;
            switch (c) {
            case 0x045E: shortU = true; break;
            case 0x0456: iDotted = true; break;
            case 0x0457: case 0x0454: case 0x0491: yi = true; break;
            case 0x044B: case 0x044D: yeruOrE = true; break;
            case 0x044A: hardSign = true; break;
            case 0x0452: case 0x0458: case 0x0459: case 0x045A: case 0x045B: case 0x045F:  // Serbian/Macedonian
            case 0x04D9: case 0x0493: case 0x049B: case 0x04A3: case 0x04E9: case 0x04B1: case 0x04AF:
            case 0x04BB:  // Kazakh / Tatar etc.
                otherCyrillic = true;
                break;
            default: break;
            }
        } else if ((c >= 'a' && c <= 'z') || (c >= 0x00E0 && c <= 0x024F)) {
            ++latin;
        }
    }
    if (cyrillic < 3 || cyrillic < latin || otherCyrillic) {
        return {};
    }
    if (shortU && !yi) {
        return QStringLiteral("be");
    }
    if (iDotted && yeruOrE && !yi) {
        return QStringLiteral("be");
    }
    if ((yi || iDotted) && !yeruOrE && !shortU && !hardSign) {
        return QStringLiteral("uk");
    }
    if (yi || iDotted || shortU) {
        return {};  // mixed signals
    }
    return QStringLiteral("ru");
}

bool isJunkTitle(const QString &rawTitle)
{
    const QString title = rawTitle.trimmed();
    if (title.size() < 2) {
        return true;
    }
    static const QRegularExpression tool(
        QStringLiteral("^(microsoft\\s+(word|powerpoint|excel|office\\s+word)\\s*-|untitled\\b|untitled-\\d+|"
                       "document\\s*\\d*$|документ\\s*\\d*$|doc\\d+$|book\\d+$|без\\s+названия|безымянный|"
                       "new\\s+document|layout\\s*\\d+$|presentation\\d*$|slide\\s*\\d+$|title$|no\\s+title$|"
                       "none$|unknown$|null$|default$|print$|test$|temp$|draft$|"
                       "(img|image|scan|page|dsc|скан)[\\s_\\-]*\\d*$|acdsee|print\\s*job|"
                       "full page (photo|fax) print|stampa di foto|impresi[oó]n de (fax|fotos?)|"
                       "(djvu|pdf|word) document$|B0[0-9A-Z]{8}(\\s*(EBOK|PDOC))?$)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression fileName(
        QStringLiteral("\\.(indd|pdf|dvi|docx?|rtf|tex|ps|eps|qxd|qxp|p65|pm\\d|pmd|cdr|txt|html?|tiff?|jpe?g|png|"
                       "djvu?|fm|odt|xps|ai|psd|wpd|lyx|chm|mobi|epub|fb2|xml|vsd|pptx?|xlsx?|book|cwk|wps)$"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression noLetters(QStringLiteral("^[^\\p{L}]*$"));
    static const QRegularExpression path(QStringLiteral("^([a-z]:[\\\\/]|/|\\\\\\\\)|\\\\"),
                                         QRegularExpression::CaseInsensitiveOption);
    return tool.match(title).hasMatch() || fileName.match(title).hasMatch() || noLetters.match(title).hasMatch()
           || path.match(title).hasMatch();
}

QStringList splitAuthors(const QString &text)
{
    QString value = text.simplified();
    if (value.isEmpty()) {
        return {};
    }
    QStringList parts;
    for (const QString &chunk : value.split(QRegularExpression(QStringLiteral("\\s*;\\s*|\\s+(and|&|и|with)\\s+")),
                                            Qt::SkipEmptyParts)) {
        // Commas separate authors only when each piece has 2+ words ("Burns B., Beda J."),
        // not in "Smith, John".
        const QStringList pieces = chunk.split(QLatin1Char(','), Qt::SkipEmptyParts);
        bool multiWord = pieces.size() > 1;
        for (const QString &piece : pieces) {
            QString p = piece.trimmed();
            p.remove(QRegularExpression(QStringLiteral("^(and|&|и)\\s+")));
            if (!p.isEmpty() && p.split(QLatin1Char(' '), Qt::SkipEmptyParts).size() < 2) {
                multiWord = false;
            }
        }
        if (multiWord) {
            for (const QString &piece : pieces) {
                QString p = piece.trimmed();
                p.remove(QRegularExpression(QStringLiteral("^(and|&|и)\\s+")));
                if (!p.isEmpty()) {
                    parts.append(p);
                }
            }
        } else {
            parts.append(chunk.trimmed());
        }
    }
    parts.removeAll(QString());
    return parts;
}

QByteArray bzzDecode(const QByteArray &data)
{
    if (data.isEmpty()) {
        return {};
    }
    BzzDecoder decoder(data);
    QByteArray out;
    if (!decoder.decodeAll(&out, 64 * 1024 * 1024)) {
        return out;  // complete blocks only
    }
    return out;
}

QString ddjvuExecutable()
{
    return QStandardPaths::findExecutable(QStringLiteral("ddjvu"));
}

bool hasPdfRenderer()
{
#ifdef LIBKEEPER_HAS_QTPDF
    return true;
#else
    return false;
#endif
}

bool isJunkAuthorName(const QString &author)
{
    return isJunkAuthor(author.trimmed());
}

// ---------------------------------------------------------------------------------------------
// Text layers (full-text indexing)

namespace {

// DjVu hidden text uses VT/GS/US/FF as column/region/paragraph/page separators.
QString djvuPlainText(const QByteArray &utf8)
{
    QString text = QString::fromUtf8(utf8);
    for (QChar &c : text) {
        const char16_t u = c.unicode();
        if (u == 0x0b || u == 0x1d || u == 0x1f || u == 0x0c) {
            c = QLatin1Char('\n');
        } else if (u < 0x20 && u != '\n' && u != '\t') {
            c = QLatin1Char(' ');
        }
    }
    return text;
}

// Text of one DjVu page FORM at formPos (TXTz / TXTa), "" when it has none.
QString djvuFormText(QIODevice *device, qint64 formPos)
{
    const QByteArray header = readAt(device, formPos, 12);
    if (!header.startsWith("FORM")) {
        return {};
    }
    const qint64 end = qMin<qint64>(device->size(), formPos + 8 + be32(header, 4));
    for (const IffChunk &chunk : iffChildren(device, formPos + 12, end, 512)) {
        if ((chunk.id != "TXTz" && chunk.id != "TXTa") || chunk.size <= 0 || chunk.size > 64 * 1024 * 1024) {
            continue;
        }
        QByteArray data = readAt(device, chunk.dataPos, chunk.size);
        if (chunk.id == "TXTz") {
            data = bzzDecode(data);
        }
        if (data.size() < 3) {
            return {};
        }
        const qsizetype length = (qsizetype(uchar(data[0])) << 16) | (qsizetype(uchar(data[1])) << 8) | uchar(data[2]);
        return djvuPlainText(data.mid(3, qMin<qsizetype>(length, data.size() - 3)));
    }
    return {};
}

QString docxText(QIODevice *device)
{
    ZipReader zip;
    if (!openZip(&zip, device)) {
        return {};
    }
    QString error;
    const QByteArray xml = zip.read(QStringLiteral("word/document.xml"), &error);
    if (xml.isEmpty()) {
        return {};
    }
    QString text;
    QXmlStreamReader reader(xml);
    bool inText = false;
    while (!reader.atEnd()) {
        const auto token = reader.readNext();
        if (token == QXmlStreamReader::StartElement) {
            const QStringView name = reader.name();
            if (name == u"t") {
                inText = true;
            } else if (name == u"tab") {
                text += QLatin1Char(' ');
            } else if (name == u"br" || name == u"cr") {
                text += QLatin1Char('\n');
            }
        } else if (token == QXmlStreamReader::EndElement) {
            const QStringView name = reader.name();
            if (name == u"t") {
                inText = false;
            } else if (name == u"p") {
                text += QLatin1Char('\n');
            }
        } else if (token == QXmlStreamReader::Characters && inText) {
            text += reader.text();
        }
    }
    return text;
}

// RTF body text: control words dropped, \'hh and \uN decoded, \par → line break; font
// tables, pictures, \* destinations and the like skipped.
QString rtfText(const QByteArray &data)
{
    if (!data.startsWith("{\\rtf")) {
        return {};
    }
    struct Group {
        bool skip = false;
        int uc = 1;
    };
    QList<Group> stack{Group()};
    int codepage = 0;
    const bool cyrillicCharset = data.contains("\\fcharset204");
    QByteArray pending;
    QString text;
    int skipChars = 0;
    auto flush = [&]() {
        if (!pending.isEmpty()) {
            const int cp = codepage && codepage != 1252 ? codepage : (cyrillicCharset ? 1251 : 1252);
            text += cp == 1252 ? decode8bit(pending, 1252) : decodeCodepage(pending, cp);
            pending.clear();
        }
    };
    auto append = [&](QChar c) {
        if (!stack.last().skip) {
            flush();
            text += c;
        }
    };
    static const QSet<QByteArray> skipped{"fonttbl", "colortbl", "stylesheet", "info", "pict", "object",
                                           "header", "footer", "headerl", "headerr", "headerf", "footerl",
                                           "footerr", "footerf", "themedata", "colorschememapping",
                                           "datastore", "latentstyles", "listtable", "listoverridetable",
                                           "rsidtbl", "generator", "xmlnstbl", "fldinst", "filetbl",
                                           "revtbl", "pgdsctbl", "mmathPr", "wgrffmtfilter", "bkmkstart",
                                           "bkmkend", "nonshppict"};
    qsizetype i = 0;
    while (i < data.size()) {
        const char c = data[i];
        if (c == '{') {
            stack.append(stack.last());
            skipChars = 0;
            ++i;
            if (stack.size() > 2000) {
                break;
            }
            continue;
        }
        if (c == '}') {
            if (!stack.last().skip) {
                flush();
            }
            if (stack.size() > 1) {
                stack.removeLast();
            }
            skipChars = 0;
            ++i;
            continue;
        }
        if (c == '\\') {
            if (i + 1 >= data.size()) {
                break;
            }
            const char n = data[i + 1];
            if (n == '\'' && i + 3 < data.size()) {
                bool ok = false;
                const int value = data.mid(i + 2, 2).toInt(&ok, 16);
                i += 4;
                if (skipChars > 0) {
                    --skipChars;
                } else if (ok && !stack.last().skip) {
                    pending += char(value);
                }
                continue;
            }
            if (!((n >= 'a' && n <= 'z') || (n >= 'A' && n <= 'Z'))) {
                i += 2;
                if (n == '*') {
                    stack.last().skip = true;
                    continue;
                }
                if (skipChars > 0) {
                    --skipChars;
                    continue;
                }
                if (n == '\\' || n == '{' || n == '}') {
                    append(QLatin1Char(n));
                } else if (n == '~') {
                    append(QLatin1Char(' '));
                } else if (n == '_') {
                    append(QLatin1Char('-'));
                } else if (n == '\n' || n == '\r') {
                    append(QLatin1Char('\n'));
                }
                continue;
            }
            qsizetype p = i + 1;
            while (p < data.size() && ((data[p] >= 'a' && data[p] <= 'z') || (data[p] >= 'A' && data[p] <= 'Z')) && p - i < 40) {
                ++p;
            }
            const QByteArray word = data.mid(i + 1, p - i - 1);
            qsizetype q = p;
            if (q < data.size() && data[q] == '-') {
                ++q;
            }
            while (q < data.size() && data[q] >= '0' && data[q] <= '9' && q - p < 11) {
                ++q;
            }
            const bool hasParam = q > p && !(q == p + 1 && data[p] == '-');
            const int param = hasParam ? data.mid(p, q - p).toInt() : 0;
            i = q;
            if (i < data.size() && data[i] == ' ') {
                ++i;
            }
            if (word == "bin" && hasParam && param > 0) {
                i += param;
            } else if (word == "ansicpg" && hasParam) {
                codepage = param;
            } else if (word == "uc" && hasParam) {
                stack.last().uc = qBound(0, param, 10);
            } else if (word == "u" && hasParam) {
                append(QChar(char16_t(param < 0 ? param + 65536 : param)));
                skipChars = stack.last().uc;
            } else if (word == "par" || word == "line" || word == "sect" || word == "page" || word == "row") {
                append(QLatin1Char('\n'));
            } else if (word == "tab" || word == "cell") {
                append(QLatin1Char(' '));
            } else if (skipped.contains(word)) {
                stack.last().skip = true;
            }
            continue;
        }
        ++i;
        if (c == '\r' || c == '\n') {
            continue;
        }
        if (skipChars > 0) {
            --skipChars;
            continue;
        }
        if (stack.last().skip) {
            continue;
        }
        if (uchar(c) >= 0x80) {
            pending += c;
        } else {
            append(QLatin1Char(c));
        }
    }
    flush();
    return text;
}

// Size of the trailing entries of a MOBI text record (extra data flags of the MOBI header).
qsizetype mobiTrailingSize(const QByteArray &record, quint32 flags)
{
    qsizetype size = record.size();
    for (int bit = 15; bit >= 1; --bit) {
        if (!(flags & (1u << bit))) {
            continue;
        }
        // Backward variable-width integer at the end: its value is the entry size.
        quint32 value = 0;
        int shift = 0;
        for (qsizetype k = size - 1; k >= 0 && k >= size - 4; --k) {
            const uchar b = uchar(record[k]);
            value |= quint32(b & 0x7f) << shift;
            shift += 7;
            if (b & 0x80) {
                break;
            }
        }
        size -= qMin<qsizetype>(qsizetype(value), size);
    }
    if ((flags & 1) && size > 0) {
        size -= qMin<qsizetype>((uchar(record[size - 1]) & 3) + 1, size);
    }
    return record.size() - size;
}

QString mobiText(QIODevice *device)
{
    const MobiBook book = readMobiHeader(device);
    if (!book.valid || book.record0.size() < 16) {
        return {};
    }
    const QByteArray &rec = book.record0;
    const int compression = int(be16(rec, 0));
    const int textRecords = int(be16(rec, 8));
    if (compression != 1 && compression != 2) {
        return {};  // 17480 = HUFF/CDIC: not supported
    }
    quint32 extraFlags = 0;
    int encoding = 1252;
    if (rec.mid(16, 4) == "MOBI") {
        const quint32 headerLength = be32(rec, 20);
        encoding = book.encoding;
        if (headerLength >= 0xe4 && rec.size() >= 16 + 0xe4) {
            extraFlags = be16(rec, 16 + 0xe2);
        }
    }
    QByteArray raw;
    for (int r = 1; r <= textRecords && r < book.recordOffsets.size(); ++r) {
        const qint64 start = book.recordOffsets[r];
        const qint64 end = r + 1 < book.recordOffsets.size() ? book.recordOffsets[r + 1] : book.fileSize;
        if (end <= start || end - start > 1024 * 1024) {
            continue;
        }
        QByteArray record = readAt(device, start, end - start);
        record.chop(mobiTrailingSize(record, extraFlags));
        raw += compression == 2 ? Mobi::palmdocDecompress(record) : record;
        if (raw.size() > 256 * 1024 * 1024) {
            break;
        }
    }
    const QString html = encoding == 65001 ? QString::fromUtf8(raw) : decode8bit(raw, 1252);
    return BookContent::htmlToPlainText(html, std::numeric_limits<int>::max());
}

} // namespace

QStringList readDjvuPageTexts(QIODevice *device, bool *ok)
{
    if (ok) {
        *ok = false;
    }
    QStringList pages;
    const QByteArray head = readAt(device, 0, 16);
    if (!head.startsWith("AT&TFORM")) {
        return pages;
    }
    const qint64 formEnd = qMin<qint64>(device->size(), 12 + be32(head, 8));
    const QByteArray type = head.mid(12, 4);
    if (type == "DJVU") {
        pages.append(djvuFormText(device, 4));
        if (ok) {
            *ok = true;
        }
        return pages;
    }
    if (type != "DJVM") {
        return pages;
    }
    const QList<IffChunk> top = iffChildren(device, 16, formEnd, 1);
    if (top.isEmpty() || top.first().id != "DIRM") {
        return pages;
    }
    const QByteArray dirm = readAt(device, top.first().dataPos, qMin<qint64>(top.first().size, 16 * 1024 * 1024));
    if (dirm.size() < 3 || !(uchar(dirm[0]) & 0x80)) {
        return pages;  // indirect document: the pages are separate files
    }
    const int count = int(be16(dirm, 1));
    QList<qint64> offsets;
    qsizetype pos = 3;
    for (int i = 0; i < count && pos + 4 <= dirm.size(); ++i, pos += 4) {
        offsets.append(be32(dirm, pos));
    }
    const QByteArray table = bzzDecode(dirm.mid(pos));
    QList<int> flags;
    if (table.size() >= count * 4) {
        for (int i = 0; i < count; ++i) {
            flags.append(uchar(table[count * 3 + i]) & 0x3f);
        }
    }
    for (int i = 0; i < offsets.size(); ++i) {
        const int kind = i < flags.size() ? flags[i] : -1;
        qint64 form = offsets[i];
        if (readAt(device, form, 4) != "FORM") {
            form = readAt(device, form + 4, 4) == "FORM" ? form + 4 : -1;
        }
        if (form < 0) {
            if (kind == 1) {
                pages.append(QString());
            }
            continue;
        }
        if ((kind == 1 || kind == -1) && readAt(device, form + 8, 4) == "DJVU") {
            pages.append(djvuFormText(device, form));
        }
    }
    if (ok) {
        *ok = true;
    }
    return pages;
}

QStringList readPdfPageTexts(QIODevice *device, int *pageCount, bool *ok, const std::atomic_bool *cancel)
{
    if (ok) {
        *ok = false;
    }
    if (pageCount) {
        *pageCount = 0;
    }
#ifdef LIBKEEPER_HAS_QTPDF
    // pdfium is not thread-safe: every call (the destructor too) runs under the QtPdf mutex,
    // but the lock is released between pages so covers / metadata of other books get through.
    struct Guarded {
        std::unique_ptr<QPdfDocument> document;
        ~Guarded()
        {
            QMutexLocker locker(&pdfMutex());
            document.reset();
        }
    } pdf;
    int pages = 0;
    {
        QMutexLocker locker(&pdfMutex());
        pdf.document = std::make_unique<QPdfDocument>();
        if (!loadPdf(pdf.document.get(), device)) {
            return {};
        }
        pages = pdf.document->pageCount();
    }
    if (pageCount) {
        *pageCount = pages;
    }
    if (ok) {
        *ok = true;
    }
    auto pageText = [&](int page) {
        QMutexLocker locker(&pdfMutex());
        return pdf.document->getAllText(page).text();
    };
    QStringList texts(pages);
    // Scanned books (page images only) are recognised from a sample of pages.
    QList<int> sample;
    for (int p = 0; p < qMin(pages, 6); ++p) {
        sample.append(p);
    }
    for (int k = 1; k <= 8; ++k) {
        const int p = int(qint64(pages - 1) * k / 8);
        if (!sample.contains(p)) {
            sample.append(p);
        }
    }
    qsizetype sampledChars = 0;
    for (int p : std::as_const(sample)) {
        if (cancel && cancel->load()) {
            return {};
        }
        texts[p] = pageText(p);
        sampledChars += texts[p].trimmed().size();
    }
    if (sampledChars < 10 * sample.size()) {
        // A scan, maybe with a few printed words on the cover: no text layer.
        return {};
    }
    for (int p = 0; p < pages; ++p) {
        if (cancel && cancel->load()) {
            return {};
        }
        if (!sample.contains(p)) {
            texts[p] = pageText(p);
        }
    }
    return texts;
#else
    Q_UNUSED(device);
    Q_UNUSED(cancel);
    return {};
#endif
}

QString readPlainText(const QString &format, QIODevice *device)
{
    if (format == QStringLiteral("docx")) {
        return docxText(device);
    }
    if (format == QStringLiteral("rtf")) {
        if (device->size() > 256ll * 1024 * 1024 || !device->seek(0)) {
            return {};
        }
        return rtfText(device->readAll());
    }
    if (format == QStringLiteral("mobi") || format == QStringLiteral("azw3")) {
        return mobiText(device);
    }
    return {};
}

} // namespace DocumentFormats
