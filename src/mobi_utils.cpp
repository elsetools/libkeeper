// Ported from calibre (Copyright (C) 2008-2012 Kovid Goyal <kovid@kovidgoyal.net>), GPL v3:
// calibre/ebooks/mobi/utils.py, calibre/ebooks/compression/palmdoc.py, calibre/ebooks/mobi/langcodes.py,
// calibre/ebooks/mobi/writer2/resources.py (process_jpegs_for_amazon).

#include "mobi_utils.h"

#include "ebook_model.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QRegularExpression>
#include <QUuid>
#include <QDateTime>
#include <QImage>
#include <QImageReader>
#include <QImageWriter>

#include <algorithm>
#include <cstring>
#include <vector>

namespace Mobi {

namespace {
const unsigned char kPlaceholderGifBytes[] = {0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 0x01, 0x00, 0x01, 0x00, 0xf0, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0x21, 0xf9, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00, 0x21, 0xfe, 0x20, 0x63, 0x61, 0x6c, 0x69, 0x62, 0x72, 0x65, 0x2d, 0x70, 0x6c, 0x61, 0x63, 0x65, 0x68, 0x6f, 0x6c, 0x64, 0x65, 0x72, 0x2d, 0x67, 0x69, 0x66, 0x2d, 0x66, 0x6f, 0x72, 0x2d, 0x61, 0x7a, 0x77, 0x33, 0x00, 0x2c, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x02, 0x02, 0x44, 0x01, 0x00, 0x3b};
}

const QByteArray kPlaceholderGif = QByteArray(reinterpret_cast<const char *>(kPlaceholderGifBytes), sizeof(kPlaceholderGifBytes));

QByteArray be16(quint32 value)
{
    QByteArray out(2, '\0');
    out[0] = char((value >> 8) & 0xff);
    out[1] = char(value & 0xff);
    return out;
}

QByteArray be32(quint32 value)
{
    QByteArray out(4, '\0');
    out[0] = char((value >> 24) & 0xff);
    out[1] = char((value >> 16) & 0xff);
    out[2] = char((value >> 8) & 0xff);
    out[3] = char(value & 0xff);
    return out;
}

QByteArray palmdocCompress(const QByteArray &input)
{
    // Same encoding decisions as calibre's py_compress_doc(): at each position (when more than
    // 10 bytes are on both sides) the longest earlier occurrence (3..10 bytes, not overlapping,
    // at most 2047 back) is used; else space+ASCII pairs, literals and binary runs.
    const auto *data = reinterpret_cast<const unsigned char *>(input.constData());
    const int size = int(input.size());
    QByteArray out;
    out.reserve(size);
    // Hash chains over 3-byte prefixes.
    constexpr int kHashSize = 1 << 12;
    std::vector<int> head(kHashSize, -1);
    std::vector<int> previous(size > 0 ? size : 1, -1);
    const auto hashAt = [&](int pos) {
        return ((data[pos] << 7) ^ (data[pos + 1] << 4) ^ data[pos + 2]) & (kHashSize - 1);
    };
    int inserted = 0;  // positions < inserted are in the chains
    const auto insertUpTo = [&](int end) {
        for (; inserted < end && inserted + 2 < size; ++inserted) {
            const int h = hashAt(inserted);
            previous[inserted] = head[h];
            head[h] = inserted;
        }
    };
    int i = 0;
    while (i < size) {
        if (i > 10 && size - i > 10) {
            insertUpTo(i);
            int bestLength = 0;
            int bestDistance = 0;
            for (int candidate = head[hashAt(i)]; candidate >= 0 && i - candidate <= 2047; candidate = previous[candidate]) {
                const int maxLength = qMin(10, i - candidate);  // match must end before i
                int length = 0;
                while (length < maxLength && data[candidate + length] == data[i + length]) {
                    ++length;
                }
                if (length > bestLength) {
                    bestLength = length;
                    bestDistance = i - candidate;
                    if (length == 10) {
                        break;
                    }
                }
            }
            if (bestLength >= 3) {
                const int code = 0x8000 + ((bestDistance << 3) & 0x3ff8) + (bestLength - 3);
                out.append(char(code >> 8));
                out.append(char(code & 0xff));
                i += bestLength;
                continue;
            }
        }
        const unsigned char ch = data[i];
        ++i;
        if (ch == ' ' && i + 1 < size) {
            const unsigned char next = data[i];
            if (next >= 0x40 && next < 0x80) {
                out.append(char(next ^ 0x80));
                ++i;
                continue;
            }
        }
        if (ch == 0 || (ch > 8 && ch < 0x80)) {
            out.append(char(ch));
        } else {
            int j = i;
            QByteArray run(1, char(ch));
            while (j < size && run.size() < 8) {
                const unsigned char c = data[j];
                if (c == 0 || (c > 8 && c < 0x80)) {
                    break;
                }
                run.append(char(c));
                ++j;
            }
            out.append(char(run.size()));
            out.append(run);
            i += int(run.size()) - 1;
        }
    }
    return out;
}

QByteArray palmdocDecompress(const QByteArray &input)
{
    QByteArray out;
    const auto *data = reinterpret_cast<const unsigned char *>(input.constData());
    const int size = int(input.size());
    for (int i = 0; i < size;) {
        const unsigned char c = data[i++];
        if (c >= 1 && c <= 8) {
            for (int k = 0; k < c && i < size; ++k) {
                out.append(char(data[i++]));
            }
        } else if (c < 0x80) {
            out.append(char(c));
        } else if (c >= 0xc0) {
            out.append(' ');
            out.append(char(c ^ 0x80));
        } else if (i < size) {
            const int code = (c << 8) | data[i++];
            const int distance = (code & 0x3fff) >> 3;
            const int length = (code & 7) + 3;
            const qsizetype start = out.size() - distance;
            for (int k = 0; k < length && start >= 0; ++k) {
                out.append(out.at(start + k));
            }
        }
    }
    return out;
}

QByteArray encint(quint64 value, bool forward)
{
    QByteArray bytes;
    do {
        bytes.append(char(value & 0x7f));
        value >>= 7;
    } while (value != 0);
    if (forward) {
        bytes[0] = char(bytes.at(0) | 0x80);
    } else {
        bytes[bytes.size() - 1] = char(bytes.at(bytes.size() - 1) | 0x80);
    }
    std::reverse(bytes.begin(), bytes.end());
    return bytes;
}

quint64 decint(const QByteArray &raw, bool forward, int *consumed)
{
    QByteArray src = raw;
    if (!forward) {
        std::reverse(src.begin(), src.end());
    }
    QByteArray bytes;
    for (const char c : src) {
        bytes.append(char(c & 0x7f));
        if (uchar(c) & 0x80) {
            break;
        }
    }
    if (!forward) {
        std::reverse(bytes.begin(), bytes.end());
    }
    quint64 value = 0;
    for (const char c : bytes) {
        value = (value << 7) | uchar(c);
    }
    if (consumed) {
        *consumed = int(bytes.size());
    }
    return value;
}

QByteArray encodeTrailingData(const QByteArray &raw)
{
    int lsize = 1;
    while (true) {
        const QByteArray encoded = encint(quint64(raw.size() + lsize), false);
        if (encoded.size() == lsize) {
            return raw + encoded;
        }
        ++lsize;
    }
}

QByteArray encodeFvwi(quint64 value, int flags, int flagSize)
{
    quint64 ans = value << flagSize;
    for (int i = 0; i < flagSize; ++i) {
        ans |= quint64(flags & (1 << i));
    }
    return encint(ans);
}

QByteArray encodeTbs(quint64 value, const QMap<int, quint64> &extra, int flagSize)
{
    int flags = 0;
    for (auto it = extra.constBegin(); it != extra.constEnd(); ++it) {
        flags |= it.key();
    }
    QByteArray out = encodeFvwi(value, flags, flagSize);
    if (extra.contains(0b0010)) {
        out += encint(extra.value(0b0010));
    }
    if (extra.contains(0b0100)) {
        out += char(extra.value(0b0100) & 0xff);
    }
    if (extra.contains(0b0001)) {
        out += encint(extra.value(0b0001));
    }
    return out;
}

QString toBase(quint64 value, int base, int minDigits)
{
    static const char digits[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    QString out;
    if (value == 0) {
        out = QStringLiteral("0");
    }
    while (value) {
        out.prepend(QLatin1Char(digits[value % quint64(base)]));
        value /= quint64(base);
    }
    while (out.size() < minDigits) {
        out.prepend(QLatin1Char('0'));
    }
    return out;
}

QByteArray alignBlock(const QByteArray &raw, int multiple)
{
    const qsizetype extra = raw.size() % multiple;
    return extra == 0 ? raw : raw + QByteArray(multiple - extra, '\0');
}

QByteArray utf8Text(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        return QByteArrayLiteral("Unknown");
    }
    return trimmed.normalized(QString::NormalizationForm_C).toUtf8();
}

QList<TextRecord> splitTextRecords(const QByteArray &text)
{
    QList<TextRecord> records;
    const qsizetype size = text.size();
    for (qsizetype start = 0; start < size; start += kRecordSize) {
        const qsizetype end = qMin(start + kRecordSize, size);
        TextRecord record;
        record.data = text.mid(start, end - start);
        if (end < size) {
            // Start of the last character of this record.
            qsizetype lead = end - 1;
            while (lead > start && lead > end - 4 && (uchar(text.at(lead)) & 0xC0) == 0x80) {
                --lead;
            }
            const uchar c = uchar(text.at(lead));
            const int length = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
            if (lead + length > end) {
                record.overlap = text.mid(end, qMin(lead + length, size) - end);
            }
        }
        records.append(record);
    }
    return records;
}

Cncx::Cncx(const QStringList &strings)
{
    constexpr int kRecordLimit = 0x10000 - 1024;
    QByteArray buffer;
    quint32 offset = 0;
    for (const QString &string : strings) {
        if (m_offsets.contains(string)) {
            continue;
        }
        const QByteArray utf8 = utf8Text(string.left(500));
        const QByteArray raw = encint(quint64(utf8.size())) + utf8;
        if (buffer.size() + raw.size() > kRecordLimit) {
            m_records.append(alignBlock(buffer));
            buffer.clear();
            offset = quint32(m_records.size()) * 0x10000;
        }
        buffer += raw;
        m_offsets.insert(string, offset);
        offset += quint32(raw.size());
    }
    if (!buffer.isEmpty()) {
        m_records.append(alignBlock(buffer));
    }
}

QString iso639_1(const QString &language)
{
    static const QHash<QString, QString> threeToTwo{
        {QStringLiteral("rus"), QStringLiteral("ru")}, {QStringLiteral("eng"), QStringLiteral("en")},
        {QStringLiteral("ukr"), QStringLiteral("uk")}, {QStringLiteral("bel"), QStringLiteral("be")},
        {QStringLiteral("deu"), QStringLiteral("de")}, {QStringLiteral("ger"), QStringLiteral("de")},
        {QStringLiteral("fra"), QStringLiteral("fr")}, {QStringLiteral("fre"), QStringLiteral("fr")},
        {QStringLiteral("spa"), QStringLiteral("es")}, {QStringLiteral("ita"), QStringLiteral("it")},
        {QStringLiteral("pol"), QStringLiteral("pl")}, {QStringLiteral("por"), QStringLiteral("pt")},
        {QStringLiteral("ces"), QStringLiteral("cs")}, {QStringLiteral("cze"), QStringLiteral("cs")},
        {QStringLiteral("bul"), QStringLiteral("bg")}, {QStringLiteral("srp"), QStringLiteral("sr")},
        {QStringLiteral("hrv"), QStringLiteral("hr")}, {QStringLiteral("jpn"), QStringLiteral("ja")},
        {QStringLiteral("zho"), QStringLiteral("zh")}, {QStringLiteral("chi"), QStringLiteral("zh")},
        {QStringLiteral("heb"), QStringLiteral("he")}, {QStringLiteral("lat"), QStringLiteral("la")},
        {QStringLiteral("nld"), QStringLiteral("nl")}, {QStringLiteral("dut"), QStringLiteral("nl")},
        {QStringLiteral("swe"), QStringLiteral("sv")}, {QStringLiteral("fin"), QStringLiteral("fi")},
        {QStringLiteral("kaz"), QStringLiteral("kk")}, {QStringLiteral("tur"), QStringLiteral("tr")}};
    QString primary = language.trimmed().toLower().section(QLatin1Char('-'), 0, 0).section(QLatin1Char('_'), 0, 0);
    if (primary.size() == 3) {
        return threeToTwo.value(primary, primary);
    }
    return primary;
}

quint32 mobiLanguageCode(const QString &language)
{
    static const QHash<QString, int> codes{
        {QStringLiteral("af"), 54}, {QStringLiteral("ar"), 1},  {QStringLiteral("as"), 77},  {QStringLiteral("az"), 44},
        {QStringLiteral("be"), 35}, {QStringLiteral("bg"), 2},  {QStringLiteral("bn"), 69},  {QStringLiteral("ca"), 3},
        {QStringLiteral("cs"), 5},  {QStringLiteral("da"), 6},  {QStringLiteral("de"), 7},   {QStringLiteral("el"), 8},
        {QStringLiteral("en"), 9},  {QStringLiteral("es"), 10}, {QStringLiteral("et"), 37},  {QStringLiteral("eu"), 45},
        {QStringLiteral("fa"), 41}, {QStringLiteral("fi"), 11}, {QStringLiteral("fo"), 56},  {QStringLiteral("fr"), 12},
        {QStringLiteral("gu"), 71}, {QStringLiteral("he"), 13}, {QStringLiteral("hi"), 57},  {QStringLiteral("hr"), 26},
        {QStringLiteral("hu"), 14}, {QStringLiteral("hy"), 43}, {QStringLiteral("id"), 33},  {QStringLiteral("is"), 15},
        {QStringLiteral("it"), 16}, {QStringLiteral("ja"), 17}, {QStringLiteral("ka"), 55},  {QStringLiteral("kk"), 63},
        {QStringLiteral("kn"), 75}, {QStringLiteral("ko"), 18}, {QStringLiteral("kok"), 87}, {QStringLiteral("lt"), 39},
        {QStringLiteral("lv"), 38}, {QStringLiteral("mk"), 47}, {QStringLiteral("ml"), 76},  {QStringLiteral("mr"), 78},
        {QStringLiteral("ms"), 62}, {QStringLiteral("mt"), 58}, {QStringLiteral("ne"), 97},  {QStringLiteral("nl"), 19},
        {QStringLiteral("no"), 20}, {QStringLiteral("or"), 72}, {QStringLiteral("pa"), 70},  {QStringLiteral("pl"), 21},
        {QStringLiteral("pt"), 22}, {QStringLiteral("rm"), 23}, {QStringLiteral("ro"), 24},  {QStringLiteral("ru"), 25},
        {QStringLiteral("sa"), 79}, {QStringLiteral("se"), 59}, {QStringLiteral("sk"), 27},  {QStringLiteral("sl"), 36},
        {QStringLiteral("sq"), 28}, {QStringLiteral("sr"), 26}, {QStringLiteral("st"), 48},  {QStringLiteral("sv"), 29},
        {QStringLiteral("sw"), 65}, {QStringLiteral("ta"), 73}, {QStringLiteral("te"), 74},  {QStringLiteral("th"), 30},
        {QStringLiteral("tn"), 50}, {QStringLiteral("tr"), 31}, {QStringLiteral("ts"), 49},  {QStringLiteral("tt"), 68},
        {QStringLiteral("uk"), 34}, {QStringLiteral("ur"), 32}, {QStringLiteral("uz"), 67},  {QStringLiteral("vi"), 42},
        {QStringLiteral("wen"), 46}, {QStringLiteral("xh"), 52}, {QStringLiteral("zh"), 4},  {QStringLiteral("zu"), 53}};
    // pack('>HBB', 0, sub, main): sub-language codes are not used (0).
    return quint32(codes.value(iso639_1(language), 0));
}

QByteArray palmDatabaseName(const QString &title)
{
    static const QHash<QChar, QString> cyrillic = [] {
        QHash<QChar, QString> map;
        const QString from = QStringLiteral("абвгдеёжзийклмнопрстуфхцчшщъыьэюяіўєї");
        const QStringList to{QStringLiteral("a"),  QStringLiteral("b"),  QStringLiteral("v"),    QStringLiteral("g"),
                             QStringLiteral("d"),  QStringLiteral("e"),  QStringLiteral("e"),    QStringLiteral("zh"),
                             QStringLiteral("z"),  QStringLiteral("i"),  QStringLiteral("i"),    QStringLiteral("k"),
                             QStringLiteral("l"),  QStringLiteral("m"),  QStringLiteral("n"),    QStringLiteral("o"),
                             QStringLiteral("p"),  QStringLiteral("r"),  QStringLiteral("s"),    QStringLiteral("t"),
                             QStringLiteral("u"),  QStringLiteral("f"),  QStringLiteral("kh"),   QStringLiteral("ts"),
                             QStringLiteral("ch"), QStringLiteral("sh"), QStringLiteral("shch"), QString(),
                             QStringLiteral("y"),  QString(),            QStringLiteral("e"),    QStringLiteral("iu"),
                             QStringLiteral("ia"), QStringLiteral("i"),  QStringLiteral("u"),    QStringLiteral("ie"),
                             QStringLiteral("i")};
        for (qsizetype i = 0; i < from.size() && i < to.size(); ++i) {
            map.insert(from.at(i), to.at(i));
        }
        return map;
    }();
    QByteArray out;
    const QString decomposed = title.normalized(QString::NormalizationForm_D);
    for (const QChar ch : decomposed) {
        if (out.size() >= 31) {
            break;
        }
        if (ch.unicode() < 128) {
            const char c = char(ch.unicode());
            if (c == ' ') {
                out += '_';
            } else if (QChar(c).isLetterOrNumber() || QByteArray("_-.,()!").contains(c)) {
                out += c;
            } else {
                out += '_';
            }
            continue;
        }
        if (ch.category() == QChar::Mark_NonSpacing) {
            continue;
        }
        const QChar lower = ch.toLower();
        const auto it = cyrillic.constFind(lower);
        if (it != cyrillic.constEnd()) {
            QString t = it.value();
            if (ch != lower && !t.isEmpty()) {
                t[0] = t.at(0).toUpper();
            }
            out += t.toLatin1();
        } else {
            out += '_';
        }
    }
    out = out.left(31);
    if (out.isEmpty()) {
        out = "Unknown";
    }
    return out;
}

QByteArray palmDatabase(const QByteArray &name, const QByteArray &typeCreator, const QList<QByteArray> &records)
{
    QByteArray out;
    QByteArray title = name.left(31);
    title += QByteArray(32 - title.size(), '\0');
    out += title;
    const quint32 now = quint32(QDateTime::currentSecsSinceEpoch());
    out += be16(0) + be16(0) + be32(now) + be32(now) + be32(0) + be32(0) + be32(0) + be32(0);
    out += typeCreator.left(8);
    const quint32 count = quint32(records.size());
    out += be32(2 * count - 1) + be32(0) + be16(count);
    quint32 offset = quint32(out.size()) + 8 * count + 2;
    for (quint32 i = 0; i < count; ++i) {
        out += be32(offset);
        out += char(0);
        const QByteArray id = be32(2 * i);
        out += id.mid(1);
        offset += quint32(records.at(int(i)).size());
    }
    out += QByteArray(2, '\0');
    for (const QByteArray &record : records) {
        out += record;
    }
    return out;
}

QByteArray processJpegForAmazon(const QByteArray &data)
{
    if (!data.startsWith("\xFF\xD8")) {
        return data;
    }
    bool hasInfo = false;  // JFIF / Adobe / ICC / EXIF (PIL's img.info would not be empty)
    bool hasExif = false;
    const auto *bytes = reinterpret_cast<const uchar *>(data.constData());
    qsizetype pos = 2;
    while (pos + 4 <= data.size()) {
        if (bytes[pos] != 0xFF) {
            break;
        }
        const uchar marker = bytes[pos + 1];
        if (marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7) || marker == 0x01) {
            pos += 2;
            continue;
        }
        if (marker == 0xDA || marker == 0xD9) {  // start of scan: no more metadata
            break;
        }
        const int length = (bytes[pos + 2] << 8) | bytes[pos + 3];
        const QByteArray payload = data.mid(pos + 4, qMin(length - 2, 16));
        if (marker == 0xE0 && (payload.startsWith("JFIF") || payload.startsWith("JFXX"))) {
            hasInfo = true;
        } else if (marker == 0xE1 && payload.startsWith("Exif")) {
            hasInfo = true;
            hasExif = true;
        } else if (marker == 0xE2 && payload.startsWith("ICC_PROFILE")) {
            hasInfo = true;
        } else if (marker == 0xEE && payload.startsWith("Adobe")) {
            hasInfo = true;
        } else if (marker == 0xC2) {
            hasInfo = true;  // progressive
        }
        pos += 2 + length;
    }
    if (hasInfo && !hasExif) {
        return data;
    }
    QBuffer in;
    in.setData(data);
    in.open(QIODevice::ReadOnly);
    QImageReader reader(&in, "jpeg");
    reader.setAutoTransform(true);
    const QImage image = reader.read();
    if (image.isNull()) {
        return data;
    }
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    QImageWriter writer(&buffer, "jpeg");
    writer.setQuality(75);  // PIL default, as calibre
    if (!writer.write(image)) {
        return data;
    }
    return out;
}

// --- EXTH header (calibre/ebooks/mobi/writer8/exth.py)

QString bookUuid(const QString &identifier)
{
    const QString id = identifier.trimmed();
    if (id.startsWith(QLatin1String("urn:uuid:"), Qt::CaseInsensitive)) {
        return id.section(QLatin1Char(':'), -1);
    }
    // Stable per book, so that re-exports keep the Kindle reading position.
    static const QUuid ns(QStringLiteral("{6ba7b811-9dad-11d1-80b4-00c04fd430c8}"));
    return QUuid::createUuidV5(ns, id.isEmpty() ? QStringLiteral("libkeeper") : id).toString(QUuid::WithoutBraces);
}

QByteArray exthRecord(quint32 code, const QByteArray &data)
{
    return be32(code) + be32(quint32(data.size() + 8)) + data;
}

QByteArray exthNumber(quint32 code, quint32 value)
{
    return be32(code) + be32(12) + be32(value);
}

QByteArray buildExth(const Ebook::Metadata &meta, const ExthOptions &options)
{
    QByteArray exth;
    int count = 0;
    const auto add = [&](const QByteArray &record) {
        exth += record;
        ++count;
    };
    static const QRegularExpression collapse(QStringLiteral("[ \\t\\r\\n\\v]+"));
    const auto clean = [](const QString &value) { return QString(value).replace(collapse, QStringLiteral(" ")); };

    for (const QString &author : meta.authors) {
        if (!author.trimmed().isEmpty()) {
            add(exthRecord(100, utf8Text(clean(author))));
        }
    }
    if (!meta.publisher.isEmpty()) {
        add(exthRecord(101, utf8Text(clean(meta.publisher))));
    }
    if (!meta.annotation.isEmpty()) {
        add(exthRecord(103, utf8Text(meta.annotation)));
    }
    if (!meta.isbn.isEmpty()) {
        add(exthRecord(104, utf8Text(clean(meta.isbn))));
    }
    for (const QString &subject : meta.subjects) {
        if (!subject.trimmed().isEmpty()) {
            add(exthRecord(105, utf8Text(clean(subject))));
        }
    }
    add(exthRecord(503, utf8Text(clean(meta.title))));
    const QString language = iso639_1(meta.language.isEmpty() ? QStringLiteral("und") : meta.language);
    add(exthRecord(524, utf8Text(language)));

    const QByteArray uuid = bookUuid(meta.identifier).toUtf8();
    add(exthRecord(113, uuid));                              // ASIN (share_not_sync off)
    add(exthRecord(112, QByteArray("calibre:") + uuid));     // source
    add(exthRecord(501, QByteArrayLiteral("EBOK")));         // cdetype

    QString date = meta.date;
    if (date.size() == 4) {
        date += QStringLiteral("-01-01");
    } else if (date.size() == 7) {
        date += QStringLiteral("-01");
    }
    date = date.isEmpty() ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate) : date + QStringLiteral("T00:00:00+00:00");
    add(exthRecord(106, date.toUtf8()));

    if (options.kindlegen2) {  // pretend to be kindlegen 2
        add(exthNumber(204, 201));
        add(exthNumber(205, 2));
        add(exthNumber(206, 9));
        add(exthNumber(207, 0));
        add(exthRecord(535, QByteArrayLiteral("0730-890adc2")));
    } else {  // pretend to be kindlegen 1.2
        add(exthNumber(204, 201));
        add(exthNumber(205, 1));
        add(exthNumber(206, 2));
        add(exthNumber(207, 33307));
    }
    if (options.coverOffset) {
        exth += exthNumber(201, quint32(*options.coverOffset));
        exth += exthNumber(203, 0);
        count += 2;
    }
    if (options.thumbnailOffset) {
        exth += exthNumber(202, quint32(*options.thumbnailOffset));
        exth += exthRecord(129, (QStringLiteral("kindle:embed:") + toBase(quint64(*options.thumbnailOffset), 32, 4)).toUtf8());
        count += 2;
    }
    if (options.startOffset) {
        add(exthNumber(116, quint32(*options.startOffset)));
    }
    if (options.kf8HeaderIndex) {
        add(exthNumber(121, quint32(*options.kf8HeaderIndex)));
    }
    if (options.numResources) {
        add(exthNumber(125, quint32(*options.numResources)));
    }
    if (options.kf8UnknownCount) {
        add(exthNumber(131, quint32(*options.kf8UnknownCount)));
    }
    add(exthRecord(528, QByteArrayLiteral("true")));  // override_kindle_fonts

    const int trail = int(exth.size() % 4);
    const QByteArray pad(4 - trail, '\0');  // always at least one byte
    return QByteArray("EXTH") + be32(quint32(exth.size() + 12)) + be32(quint32(count)) + exth + pad;
}

quint32 bookUid(const QString &identifier)
{
    const QByteArray hash = QCryptographicHash::hash(identifier.toUtf8(), QCryptographicHash::Md5);
    return (quint32(uchar(hash.at(0))) << 24) | (quint32(uchar(hash.at(1))) << 16) | (quint32(uchar(hash.at(2))) << 8)
           | quint32(uchar(hash.at(3)));
}

} // namespace Mobi
