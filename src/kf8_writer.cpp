// KF8 (AZW3) writer — C++ port of calibre's writer8 (calibre/ebooks/mobi/writer8/), plus the
// parts of writer2/resources.py, utils.py and the AZW3 output plugin it relies on.
// calibre: Copyright (C) 2012 Kovid Goyal <kovid@kovidgoyal.net>, GNU GPL v3.
// This port is distributed under the GPL as part of libkeeper (GPL-3.0-or-later).

#include "kf8_writer.h"

#include "mobi_utils.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QHash>
#include <QMap>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <functional>
#include <optional>

using Ebook::Node;
using namespace Mobi;

namespace {

constexpr int kChunkSize = 8192;
constexpr quint32 kNullIndex = 0xffffffff;

// Tags to which kindlegen adds the aid attribute (skeleton.py).
const QSet<QString> &aidAbleTags()
{
    static const QSet<QString> tags{
        QStringLiteral("a"),        QStringLiteral("abbr"),     QStringLiteral("address"),  QStringLiteral("article"),
        QStringLiteral("aside"),    QStringLiteral("audio"),    QStringLiteral("b"),        QStringLiteral("bdo"),
        QStringLiteral("blockquote"), QStringLiteral("body"),   QStringLiteral("button"),   QStringLiteral("cite"),
        QStringLiteral("code"),     QStringLiteral("dd"),       QStringLiteral("del"),      QStringLiteral("details"),
        QStringLiteral("dfn"),      QStringLiteral("div"),      QStringLiteral("dl"),       QStringLiteral("dt"),
        QStringLiteral("em"),       QStringLiteral("fieldset"), QStringLiteral("figcaption"), QStringLiteral("figure"),
        QStringLiteral("footer"),   QStringLiteral("h1"),       QStringLiteral("h2"),       QStringLiteral("h3"),
        QStringLiteral("h4"),       QStringLiteral("h5"),       QStringLiteral("h6"),       QStringLiteral("header"),
        QStringLiteral("hgroup"),   QStringLiteral("i"),        QStringLiteral("ins"),      QStringLiteral("kbd"),
        QStringLiteral("label"),    QStringLiteral("legend"),   QStringLiteral("li"),       QStringLiteral("map"),
        QStringLiteral("mark"),     QStringLiteral("meter"),    QStringLiteral("nav"),      QStringLiteral("ol"),
        QStringLiteral("output"),   QStringLiteral("p"),        QStringLiteral("pre"),      QStringLiteral("progress"),
        QStringLiteral("q"),        QStringLiteral("rp"),       QStringLiteral("rt"),       QStringLiteral("samp"),
        QStringLiteral("section"),  QStringLiteral("select"),   QStringLiteral("small"),    QStringLiteral("span"),
        QStringLiteral("strong"),   QStringLiteral("sub"),      QStringLiteral("summary"),  QStringLiteral("sup"),
        QStringLiteral("textarea"), QStringLiteral("time"),     QStringLiteral("ul"),       QStringLiteral("var"),
        QStringLiteral("video")};
    return tags;
}

QString toRef(quint64 value)  // record references: base 32, 4 digits
{
    return toBase(value, 32, 4);
}

QString toHref(quint64 value)  // link offsets: base 32, 10 digits
{
    return toBase(value, 32, 10);
}

QString lowerLocal(const QString &name)
{
    const qsizetype colon = name.lastIndexOf(QLatin1Char(':'));
    return (colon >= 0 ? name.mid(colon + 1) : name).toLower();
}

// ---------------------------------------------------------------------------------------------
// Index records (index.py)

struct TagMeta {
    const char *name;
    int number;
    int valuesPerEntry;
    int bitmask;
    int endFlag;
};

struct IndexEntry {
    QByteArray key;
    QHash<QString, QList<quint64>> tags;
};

int maskShifts(int mask)
{
    switch (mask) {
    case 1: return 0;
    case 2: return 1;
    case 3: return 0;
    case 4: return 2;
    case 8: return 3;
    case 12: return 2;
    case 16: return 4;
    case 32: return 5;
    case 48: return 4;
    case 64: return 6;
    case 128: return 7;
    case 192: return 6;
    default: return 0;
    }
}

QList<QByteArray> buildIndex(const QList<TagMeta> &tagTypes, int controlByteCount, const QList<IndexEntry> &entries,
                             const QList<QByteArray> &cncxRecords)
{
    constexpr int kHeaderLength = 192;
    constexpr int kRecordLimit = 0x10000 - kHeaderLength - 1048;

    QList<QByteArray> indexBlocks{QByteArray()};
    QList<QByteArray> idxtBlocks{QByteArray()};
    QList<int> recordCounts{0};
    QList<QByteArray> lastIndices{QByteArray()};

    for (const IndexEntry &entry : entries) {
        QByteArray controlBytes;
        int ans = 0;
        for (const TagMeta &tag : tagTypes) {
            if (tag.endFlag == 1) {
                controlBytes.append(char(ans));
                ans = 0;
                continue;
            }
            const int nvals = int(entry.tags.value(QLatin1String(tag.name)).size());
            const int nentries = nvals / tag.valuesPerEntry;
            ans |= tag.bitmask & (nentries << maskShifts(tag.bitmask));
        }
        Q_ASSERT(controlBytes.size() == controlByteCount);
        QByteArray raw;
        raw.append(char(entry.key.size()));
        raw += entry.key;
        raw += controlBytes;
        for (const TagMeta &tag : tagTypes) {
            if (tag.endFlag == 1) {
                continue;
            }
            const auto it = entry.tags.constFind(QLatin1String(tag.name));
            if (it == entry.tags.constEnd()) {
                continue;
            }
            for (const quint64 value : it.value()) {
                raw += encint(value);
            }
        }
        qsizetype offset = indexBlocks.last().size();
        const qsizetype idxtPos = idxtBlocks.last().size();
        if (offset + idxtPos + raw.size() + 2 > kRecordLimit) {
            indexBlocks.append(QByteArray());
            idxtBlocks.append(QByteArray());
            recordCounts.append(0);
            lastIndices.append(QByteArray());
            offset = 0;
        }
        recordCounts.last() += 1;
        idxtBlocks.last() += be16(quint32(kHeaderLength + offset));
        indexBlocks.last() += raw;
        lastIndices.last() = entry.key;
    }

    QList<QByteArray> indexRecords;
    for (int i = 0; i < indexBlocks.size(); ++i) {
        const QByteArray indexBlock = alignBlock(indexBlocks.at(i));
        const QByteArray idxtBlock = alignBlock(QByteArray("IDXT") + idxtBlocks.at(i));
        QByteArray header("INDX");
        header += be32(kHeaderLength);
        header += QByteArray(4, '\0');
        header += be32(1);  // index record (0 = index header)
        header += QByteArray(4, '\0');
        header += be32(quint32(kHeaderLength + indexBlock.size()));
        header += be32(quint32(recordCounts.at(i)));
        header += QByteArray(8, '\xff');
        header += QByteArray(156, '\0');
        indexRecords.append(header + indexBlock + idxtBlock);
    }

    // TAGX
    QByteArray tagBytes;
    for (const TagMeta &tag : tagTypes) {
        tagBytes.append(char(tag.number));
        tagBytes.append(char(tag.valuesPerEntry));
        tagBytes.append(char(tag.bitmask));
        tagBytes.append(char(tag.endFlag));
    }
    const QByteArray tagx = QByteArray("TAGX") + be32(quint32(12 + tagBytes.size())) + be32(quint32(controlByteCount)) + tagBytes;

    // Geometry of the index records, as entries pointed to by the header's IDXT.
    QByteArray geometry;
    QByteArray idxt("IDXT");
    quint32 pos = quint32(kHeaderLength + tagx.size());
    for (int i = 0; i < lastIndices.size(); ++i) {
        const qsizetype start = geometry.size();
        idxt += be16(pos);
        geometry.append(char(lastIndices.at(i).size()));
        geometry += lastIndices.at(i);
        geometry += be16(quint32(recordCounts.at(i)));
        pos += quint32(geometry.size() - start);
    }

    int totalEntries = 0;
    for (const int count : recordCounts) {
        totalEntries += count;
    }
    const QByteArray tagxBlock = alignBlock(tagx);
    const QByteArray geometryBlock = alignBlock(geometry);
    const QByteArray idxtBlock = alignBlock(idxt);
    QByteArray header("INDX");
    header += be32(kHeaderLength);                         // 4: header length
    header += QByteArray(8, '\0');                         // 8: unknown
    header += be32(2);                                     // 16: index type
    const quint32 idxtOffset = quint32(kHeaderLength + tagxBlock.size() + geometryBlock.size());
    header += be32(idxtOffset);                            // 20: IDXT offset
    header += be32(quint32(indexRecords.size()));          // 24: number of index records
    header += be32(65001);                                 // 28: encoding (UTF-8)
    header += be32(kNull);                                 // 32: unknown
    header += be32(quint32(totalEntries));                 // 36: number of entries
    header += be32(0);                                     // 40: ORDT offset
    header += be32(0);                                     // 44: LIGT offset
    header += be32(0);                                     // 48: number of ORDT/LIGT entries
    header += be32(quint32(cncxRecords.size()));           // 52: number of CNCX records
    header += QByteArray(124, '\0');                       // 56: unknown
    header += be32(kHeaderLength);                         // 180: TAGX offset
    header += QByteArray(8, '\0');                         // 184: unknown
    header += tagxBlock + geometryBlock + idxtBlock;
    QList<QByteArray> records{alignBlock(header)};
    records += indexRecords;
    records += cncxRecords;
    return records;
}

// ---------------------------------------------------------------------------------------------
// Trailing byte sequences (tbs.py)

struct TbsEntry {
    int index = 0;
    qint64 start = 0;
    qint64 length = 0;
    int depth = 0;
    int parent = -1;  // -1 = none
    QString action;
    qint64 startOffset = 0;
    qint64 lengthOffset = 0;
    qint64 recordLength = 0;
};

using Strand = QList<QPair<int, QList<TbsEntry>>>;  // ordered depth → entries

QList<TbsEntry> populateStrand(const TbsEntry &parent, QList<TbsEntry> &entries)
{
    QList<TbsEntry> ans{parent};
    qsizetype childIndex = -1;
    for (qsizetype i = 0; i < entries.size(); ++i) {
        if (entries.at(i).parent == parent.index) {
            childIndex = i;
            break;
        }
    }
    if (childIndex >= 0) {
        const TbsEntry child = entries.takeAt(childIndex);
        ans += populateStrand(child, entries);
        return ans;
    }
    int currentIndex = parent.index;
    QList<TbsEntry> siblings;
    const QList<TbsEntry> snapshot = entries;
    for (const TbsEntry &entry : snapshot) {
        if (entry.depth == parent.depth && entry.parent == parent.parent && entry.index == currentIndex + 1) {
            ++currentIndex;
            for (qsizetype i = 0; i < entries.size(); ++i) {
                if (entries.at(i).index == entry.index) {
                    entries.removeAt(i);
                    break;
                }
            }
            bool hasChildren = false;
            for (const TbsEntry &c : entries) {
                hasChildren = hasChildren || c.parent == entry.index;
            }
            if (hasChildren) {
                siblings += populateStrand(entry, entries);
                break;
            }
            siblings.append(entry);
        }
    }
    ans += siblings;
    return ans;
}

QList<Strand> separateStrands(QList<TbsEntry> entries)
{
    QList<Strand> ans;
    while (!entries.isEmpty()) {
        const TbsEntry top = entries.takeFirst();
        const QList<TbsEntry> strand = populateStrand(top, entries);
        Strand layers;
        for (const TbsEntry &entry : strand) {
            bool added = false;
            for (auto &layer : layers) {
                if (layer.first == entry.depth) {
                    layer.second.append(entry);
                    added = true;
                    break;
                }
            }
            if (!added) {
                layers.append({entry.depth, {entry}});
            }
        }
        ans.append(layers);
    }
    return ans;
}

struct NegativeStrandIndex {};

QList<QPair<quint64, QMap<int, quint64>>> encodeStrands(const QList<Strand> &strands, int tbsType)
{
    QList<QPair<quint64, QMap<int, quint64>>> ans;
    std::optional<int> lastIndex;
    std::optional<int> firstEntry;
    for (const Strand &strand : strands) {
        for (const auto &layer : strand) {
            for (const TbsEntry &entry : layer.second) {
                if (!firstEntry) {
                    firstEntry = entry.index;
                }
            }
        }
    }
    for (const Strand &strand : strands) {
        QList<QPair<qint64, QMap<int, quint64>>> strandSeqs;
        for (const auto &layer : strand) {
            const QList<TbsEntry> &entries = layer.second;
            QMap<int, quint64> extra;
            if (entries.last().action == QLatin1String("spans")) {
                extra.insert(0b1, 0);
            }
            if (firstEntry && entries.first().index == *firstEntry) {
                extra.insert(0b10, quint64(tbsType));
            }
            if (entries.size() > 1) {
                extra.insert(0b100, quint64(entries.size()));
            }
            qint64 index = entries.first().index - qMax(0, entries.first().parent);
            if (!ans.isEmpty() && strandSeqs.isEmpty()) {
                index = qint64(lastIndex.value_or(0)) - entries.first().index;
                if (index < 0) {
                    if (tbsType == 5) {
                        index = -index;
                    } else {
                        throw NegativeStrandIndex();
                    }
                } else {
                    extra.insert(0b1000, 1);
                }
            }
            lastIndex = entries.last().index;
            strandSeqs.append({index, extra});
        }
        for (qsizetype i = 0; i + 1 < strandSeqs.size(); ++i) {
            if (strandSeqs[i].second.contains(0b1) && strandSeqs[i + 1].second.contains(0b1)) {
                strandSeqs[i].second.remove(0b1);
            }
        }
        for (const auto &seq : strandSeqs) {
            ans.append({quint64(qMax<qint64>(0, seq.first)), seq.second});
        }
    }
    return ans;
}

QList<QByteArray> calculateAllTbs(const QList<QList<Strand>> &indexingData, int tbsType)
{
    QList<QByteArray> out;
    for (const QList<Strand> &strands : indexingData) {
        const auto sequences = encodeStrands(strands, tbsType);
        QByteArray bytes;
        int flagSize = 3;
        for (const auto &seq : sequences) {
            bytes += encodeTbs(seq.first, seq.second, flagSize);
            flagSize = 4;
        }
        out.append(bytes);
    }
    return out;
}

// ---------------------------------------------------------------------------------------------

struct Chunk {
    QByteArray raw;
    QStringList startsTags;
    QStringList endsTags;
    qint64 insertPos = 0;
    bool isFirstChunk = false;
    QString selector;
};

struct Skeleton {
    int fileNumber = 0;
    QByteArray skeleton;
    QList<Chunk> chunks;
    qint64 startPos = 0;
    qint64 length() const
    {
        qint64 total = skeleton.size();
        for (const Chunk &chunk : chunks) {
            total += chunk.raw.size();
        }
        return total;
    }
};

struct ChunkTableEntry {
    qint64 insertPos;
    QString selector;
    int fileNumber;
    int sequenceNumber;
    qint64 startPos;
    qint64 length;
};

struct AidOffset {
    int pos = 0;       // chunk sequence number
    qint64 fid = 0;    // offset from the chunk start
    qint64 offset = 0; // offset in the whole text
};

struct TocFlat {
    QString label;
    QString href;
    int depth = 0;
    int originalIndex = 0;
    int parentOriginal = -1;
    QList<int> childrenOriginal;
    int index = 0;
    int parent = -1;
    int firstChild = -1;
    int lastChild = -1;
    int pos = 0;
    qint64 fid = 0;
    qint64 offset = 0;
    qint64 length = 0;
};

struct GuideRef {
    QString type;
    QString title;
    QString href;
};

class Kf8Builder {
public:
    Kf8Builder(const Ebook::Book &book, const Kf8Writer::Options &options) : m_book(book), m_options(options) {}
    QByteArray build(QString *error);

private:
    struct SpineItem {
        QString href;
        Node root;
    };

    void addResources();
    void buildSpine();
    QString pointer(const QString &baseHref, const QString &link);
    QString replaceCssUrls(const QString &css, const QString &baseHref);
    void replaceResourceLinks();
    void extractCssIntoFlows();
    void replaceInternalLinks();
    void insertAidAttributes();
    void chunkItUp();
    void createTextRecords();
    void createIndices();
    QByteArray record0(quint32 firstResource, int numResources, quint32 chunkIndex, quint32 skelIndex,
                       quint32 guideIndex, quint32 ncxIndex, quint32 fdstRecord, quint32 flisRecord, quint32 fcisRecord);

    // chunker
    void stepIntoTag(Node &tag, QList<Chunk> &chunks);
    QList<Chunk> chunkUpText(const QString &text);

    const Ebook::Book &m_book;
    Kf8Writer::Options m_options;

    // resources
    QList<QByteArray> m_resourceRecords;
    QHash<QString, int> m_itemMap;  // href → 1-based resource index
    QHash<QString, QString> m_mimeMap;
    QSet<int> m_imageIndices;
    QSet<int> m_usedImageIndices;
    QSet<QString> m_usedImages;
    std::optional<int> m_coverOffset;
    std::optional<int> m_thumbnailOffset;
    bool m_hasFonts = false;

    QList<SpineItem> m_spine;
    QList<GuideRef> m_guide;
    QList<Ebook::TocEntry> m_toc;
    QList<QByteArray> m_flows{QByteArray()};
    QHash<QString, QPair<QString, QString>> m_linkMap;  // placeholder → (href, fragment)
    QHash<QString, QString> m_idMap;                    // href + '#' + id → aid / cid
    QString m_chunkSelector;

    QList<Skeleton> m_skeletons;
    QList<ChunkTableEntry> m_chunkTable;
    QHash<QString, AidOffset> m_aidOffsets;

    QList<QByteArray> m_records{QByteArray()};
    QList<int> m_uncompressedLengths;
    qint64 m_textLength = 0;
    int m_lastTextRecord = 0;
    int m_firstNonTextRecord = 0;
    bool m_hasTbs = false;
    QList<QByteArray> m_skelRecords;
    QList<QByteArray> m_chunkRecords;
    QList<QByteArray> m_ncxRecords;
    QList<QByteArray> m_guideRecords;
    std::optional<qint64> m_startOffset;
};

// --- resources (writer2/resources.py with process_images=False, add_fonts=True)

QByteArray fontRecord(const QByteArray &data)
{
    // write_font_record(data, obfuscate=True, compress=True)
    quint32 flags = 0;
    const quint32 usize = quint32(data.size());
    QByteArray payload = qCompress(data, 9).mid(4);  // zlib stream (qCompress prefixes the size)
    flags |= 0b1;
    QByteArray key;
    if (payload.size() >= 1040) {
        flags |= 0b10;
        key.resize(20);
        for (char &c : key) {
            c = char(QRandomGenerator::global()->bounded(256));
        }
        for (int i = 0; i < 1040; ++i) {
            payload[i] = char(payload.at(i) ^ key.at(i % 20));
        }
    }
    const quint32 keyStart = 24;
    const quint32 dataStart = keyStart + quint32(key.size());
    return QByteArray("FONT") + be32(usize) + be32(flags) + be32(dataStart) + be32(quint32(key.size())) + be32(keyStart)
           + key + payload;
}

QString imageMime(const QByteArray &data)
{
    if (data.startsWith("\xFF\xD8")) {
        return QStringLiteral("image/jpeg");
    }
    if (data.startsWith("\x89PNG")) {
        return QStringLiteral("image/png");
    }
    if (data.startsWith("GIF8")) {
        return QStringLiteral("image/gif");
    }
    return QStringLiteral("image/jpeg");
}

void Kf8Builder::addResources()
{
    int index = 1;
    for (const Ebook::Image &image : m_book.images) {
        const QByteArray data = processJpegForAmazon(image.data);
        m_imageIndices.insert(int(m_resourceRecords.size()));
        m_resourceRecords.append(data);
        m_itemMap.insert(image.href, index);
        m_mimeMap.insert(image.href, imageMime(data));
        ++index;
        if (!m_book.coverImageHref.isEmpty() && image.href == m_book.coverImageHref) {
            m_coverOffset = m_itemMap.value(image.href) - 1;
            m_usedImageIndices.insert(*m_coverOffset);
            const QByteArray thumbnail = Ebook::jpegThumbnail(data, 180, 240, 16 * 1024);
            if (!thumbnail.isEmpty()) {
                m_imageIndices.insert(int(m_resourceRecords.size()));
                m_resourceRecords.append(thumbnail);
                m_thumbnailOffset = index - 1;
                m_usedImageIndices.insert(*m_thumbnailOffset);
                ++index;
            }
        }
    }
    for (const Ebook::Resource &resource : m_book.resources) {
        const QString lower = resource.href.toLower();
        if ((lower.endsWith(QLatin1String(".ttf")) || lower.endsWith(QLatin1String(".otf"))) && !resource.data.isEmpty()) {
            m_resourceRecords.append(fontRecord(resource.data));
            m_itemMap.insert(resource.href, int(m_resourceRecords.size()));
            m_hasFonts = true;
        }
    }
}

// --- spine, inline TOC (toc.py), guide

QString tocTitle(const QString &language)
{
    const QString lang = iso639_1(language);
    if (lang == QLatin1String("ru")) {
        return QStringLiteral("Содержание");
    }
    if (lang == QLatin1String("uk")) {
        return QStringLiteral("Зміст");
    }
    if (lang == QLatin1String("be")) {
        return QStringLiteral("Змест");
    }
    return QStringLiteral("Table of Contents");
}

int countToc(const QList<Ebook::TocEntry> &entries)
{
    int count = 0;
    for (const Ebook::TocEntry &entry : entries) {
        count += 1 + countToc(entry.children);
    }
    return count;
}

void tocNodes(const QList<Ebook::TocEntry> &entries, Node &parent, const QString &fromHref, int level)
{
    parent.text = QStringLiteral("\n") + QString(level + 1, QLatin1Char('\t'));
    for (const Ebook::TocEntry &entry : entries) {
        Node li(QStringLiteral("li"));
        li.tail = QStringLiteral("\n") + QString(level, QLatin1Char('\t'));
        Node a(QStringLiteral("a"));
        a.setAttribute(QStringLiteral("href"), entry.href.isEmpty() ? QStringLiteral("#") : Ebook::relativeHref(fromHref, entry.href));
        a.text = entry.title;
        if (!entry.children.isEmpty()) {
            a.tail = QStringLiteral("\n") + QString(level, QLatin1Char('\t'));
            li.children.push_back(std::move(a));
            Node ul(QStringLiteral("ul"));
            ul.tail = QStringLiteral("\n") + QString(level, QLatin1Char('\t'));
            tocNodes(entry.children, ul, fromHref, level + 1);
            li.children.push_back(std::move(ul));
        } else {
            li.children.push_back(std::move(a));
        }
        parent.children.push_back(std::move(li));
    }
}

void Kf8Builder::buildSpine()
{
    const bool hasCover = m_coverOffset.has_value();
    for (const Ebook::Document &document : m_book.documents) {
        if (document.isCoverPage && hasCover) {
            continue;  // remove_html_cover(): the cover is in the EXTH header
        }
        m_spine.append({document.href, document.html});
    }
    if (m_spine.isEmpty() && !m_book.documents.isEmpty()) {
        m_spine.append({m_book.documents.first().href, m_book.documents.first().html});
    }
    m_toc = m_book.toc;
    if (!m_spine.isEmpty()) {
        m_guide.append({QStringLiteral("text"), QStringLiteral("Start"), m_spine.first().href});
    }
    bool ownContents = false;
    for (const SpineItem &item : std::as_const(m_spine)) {
        ownContents = ownContents || (!m_book.tocPageHref.isEmpty() && item.href == m_book.tocPageHref);
    }
    if (ownContents) {
        // The book's own table of contents ("Go to → Contents"), not a generated one.
        m_guide.append({QStringLiteral("toc"), QStringLiteral("Table of Contents"), m_book.tocPageHref});
    } else if (m_options.inlineToc && countToc(m_toc) > 1) {
        QString href = QStringLiteral("contents.xhtml");
        for (int n = 2; m_book.documentIndex(href) >= 0; ++n) {
            href = QStringLiteral("contents%1.xhtml").arg(n);
        }
        const QString title = tocTitle(m_book.metadata.language);
        Node html(QStringLiteral("html"));
        html.text = QStringLiteral("\n");
        Node head(QStringLiteral("head"));
        head.text = QStringLiteral("\n  ");
        Node titleNode(QStringLiteral("title"));
        titleNode.text = title;
        titleNode.tail = QStringLiteral("\n  ");
        head.children.push_back(titleNode);
        Node style(QStringLiteral("style"));
        style.setAttribute(QStringLiteral("type"), QStringLiteral("text/css"));
        style.text = QStringLiteral("\n  li { list-style-type: none }\n  a { text-decoration: none }\n  a:hover { color: red }\n  \n  \n  ");
        style.tail = QStringLiteral("\n");
        head.children.push_back(style);
        head.tail = QStringLiteral("\n");
        html.children.push_back(head);
        Node body(QStringLiteral("body"));
        body.setAttribute(QStringLiteral("id"), QStringLiteral("calibre_generated_inline_toc"));
        body.text = QStringLiteral("\n");
        Node h2(QStringLiteral("h2"));
        h2.text = title;
        h2.tail = QStringLiteral("\n");
        body.children.push_back(h2);
        Node ul(QStringLiteral("ul"));
        tocNodes(m_toc, ul, href, 0);
        ul.tail = QStringLiteral("\n");
        body.children.push_back(std::move(ul));
        body.tail = QStringLiteral("\n");
        html.children.push_back(std::move(body));
        m_spine.append({href, std::move(html)});
        m_guide.append({QStringLiteral("toc"), QStringLiteral("Table of Contents"), href});
    }
}

// --- markup preparation (main.py)

QString Kf8Builder::pointer(const QString &baseHref, const QString &link)
{
    const QString ref = Ebook::resolveHref(baseHref, link);
    const auto it = m_itemMap.constFind(ref);
    if (it == m_itemMap.constEnd()) {
        return link;
    }
    const int index = it.value();
    const bool isImage = !m_resourceRecords.at(index - 1).startsWith("FONT");
    if (isImage) {
        m_usedImages.insert(ref);
        return QStringLiteral("kindle:embed:%1?mime=%2").arg(toRef(quint64(index)), m_mimeMap.value(ref));
    }
    return QStringLiteral("kindle:embed:%1").arg(toRef(quint64(index)));
}

QString Kf8Builder::replaceCssUrls(const QString &css, const QString &baseHref)
{
    static const QRegularExpression urlRe(QStringLiteral("url\\(\\s*(['\"]?)([^'\")]+)\\1\\s*\\)"));
    QString out;
    qsizetype last = 0;
    QRegularExpressionMatchIterator it = urlRe.globalMatch(css);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        out += css.mid(last, match.capturedStart() - last);
        const QString link = match.captured(2).trimmed();
        const QString replaced = Ebook::isExternalLink(link) ? link : pointer(baseHref, link);
        out += QStringLiteral("url(%1)").arg(replaced);
        last = match.capturedEnd();
    }
    out += css.mid(last);
    return out;
}

void Kf8Builder::replaceResourceLinks()
{
    std::function<void(Node &, const QString &)> walk = [&](Node &node, const QString &href) {
        const QString name = lowerLocal(node.name);
        if (name == QLatin1String("img") || name == QLatin1String("image")) {
            for (auto &attribute : node.attributes) {
                const QString attr = lowerLocal(attribute.first);
                if (attr == QLatin1String("src") || attr == QLatin1String("href")) {
                    attribute.second = pointer(href, attribute.second);
                }
            }
        } else if (name == QLatin1String("style") && !node.text.isEmpty()) {
            node.text = QStringLiteral("\n") + replaceCssUrls(node.text, href) + QStringLiteral("\n");
        }
        for (Node &child : node.children) {
            walk(child, href);
        }
    };
    for (SpineItem &item : m_spine) {
        walk(item.root, item.href);
    }
}

void Kf8Builder::extractCssIntoFlows()
{
    QHash<QString, int> sheets;
    for (const Ebook::Stylesheet &sheet : m_book.stylesheets) {
        sheets.insert(sheet.href, int(m_flows.size()));
        m_flows.append(replaceCssUrls(sheet.text, sheet.href).toUtf8());
    }
    QHash<QString, int> inlineFlows;  // identical <style>s share one flow
    std::function<void(Node &, const QString &)> walk = [&](Node &node, const QString &href) {
        for (size_t i = 0; i < node.children.size(); ++i) {
            Node &child = node.children[i];
            const QString name = lowerLocal(child.name);
            if (name == QLatin1String("link") && child.hasAttribute(u"href")) {
                const QString target = Ebook::resolveHref(href, child.attribute(u"href"));
                const auto it = sheets.constFind(target);
                if (it != sheets.constEnd()) {
                    child.setAttribute(QStringLiteral("href"), QStringLiteral("kindle:flow:%1?mime=text/css").arg(toRef(quint64(it.value()))));
                }
            } else if (name == QLatin1String("style")) {
                const QString raw = child.text;
                const QString tail = child.tail;
                if (raw.trimmed().isEmpty()) {
                    // extract(): drop the element, keep its tail text
                    if (i == 0) {
                        node.text += tail;
                    } else {
                        node.children[i - 1].tail += tail;
                    }
                    node.children.erase(node.children.begin() + qsizetype(i));
                    --i;
                    continue;
                }
                int flow = inlineFlows.value(raw, -1);
                if (flow < 0) {
                    flow = int(m_flows.size());
                    m_flows.append(raw.toUtf8());
                    inlineFlows.insert(raw, flow);
                }
                Node link(QStringLiteral("link"));
                link.setAttribute(QStringLiteral("type"), QStringLiteral("text/css"));
                link.setAttribute(QStringLiteral("rel"), QStringLiteral("stylesheet"));
                link.setAttribute(QStringLiteral("href"), QStringLiteral("kindle:flow:%1?mime=text/css").arg(toRef(quint64(flow))));
                link.tail = QStringLiteral("\n") + tail;
                child = std::move(link);
                continue;
            }
            walk(child, href);
        }
    };
    for (SpineItem &item : m_spine) {
        walk(item.root, item.href);
    }
}

void Kf8Builder::replaceInternalLinks()
{
    QSet<QString> hrefs;
    for (const SpineItem &item : m_spine) {
        hrefs.insert(item.href);
    }
    int count = 0;
    std::function<void(Node &, const QString &)> walk = [&](Node &node, const QString &href) {
        if (lowerLocal(node.name) == QLatin1String("a") && node.hasAttribute(u"href")) {
            ++count;
            const QString link = node.attribute(u"href");
            if (!Ebook::isExternalLink(link)) {
                const QString ref = Ebook::resolveHref(href, link, true);
                const QString path = ref.section(QLatin1Char('#'), 0, 0);
                const QString fragment = ref.contains(QLatin1Char('#')) ? ref.section(QLatin1Char('#'), 1) : QString();
                if (hrefs.contains(path)) {
                    const QString placeholder = QStringLiteral("kindle:pos:fid:0000:off:") + toHref(quint64(count));
                    m_linkMap.insert(placeholder, {path, fragment});
                    node.setAttribute(QStringLiteral("href"), placeholder);
                }
            }
        }
        for (Node &child : node.children) {
            walk(child, href);
        }
    };
    for (SpineItem &item : m_spine) {
        walk(item.root, item.href);
    }
}

void Kf8Builder::insertAidAttributes()
{
    int cid = 0;
    for (int i = 0; i < m_spine.size(); ++i) {
        SpineItem &item = m_spine[i];
        const quint64 aidBase = quint64(i) * 1000000;
        quint64 j = 0;
        std::function<void(Node &, bool)> walk = [&](Node &node, bool inTable) {
            for (Node &tag : node.children) {
                QString id = tag.attribute(u"id");
                bool hasId = tag.hasAttribute(u"id");
                const QString tagName = lowerLocal(tag.name);
                if (!hasId && tagName == QLatin1String("a") && tag.hasAttribute(u"name")) {
                    id = tag.attribute(u"name");
                    hasId = true;
                    tag.setAttribute(QStringLiteral("id"), id);
                }
                if (hasId || aidAbleTags().contains(tagName)) {
                    if (tagName == QLatin1String("table") || inTable) {
                        // The Kindle renderer chokes on large tables with aid attributes.
                        if (!id.isEmpty()) {
                            ++cid;
                            const QString value = QStringLiteral("c%1").arg(cid);
                            m_idMap.insert(item.href + QLatin1Char('#') + id, value);
                            tag.setAttribute(QStringLiteral("cid"), value);
                        }
                    } else {
                        const QString aid = toBase(aidBase + j, 32);
                        tag.setAttribute(QStringLiteral("aid"), aid);
                        if (tagName == QLatin1String("body")) {
                            m_idMap.insert(item.href + QLatin1Char('#'), aid);
                        }
                        if (hasId && !id.isEmpty()) {
                            m_idMap.insert(item.href + QLatin1Char('#') + id, aid);
                        }
                        ++j;
                    }
                }
                walk(tag, inTable || tagName == QLatin1String("table"));
            }
        };
        walk(item.root, false);
    }
}

// --- chunker (skeleton.py)

QByteArray serializeUtf8(const Node &node, bool withTail)
{
    return Ebook::serialized(node, withTail).toUtf8();
}

QList<Chunk> Kf8Builder::chunkUpText(const QString &text)
{
    const QByteArray raw = Ebook::escapeText(text).toUtf8();
    QList<QByteArray> pieces;
    qsizetype pos = 0;
    while (true) {
        const qsizetype remaining = raw.size() - pos;
        if (remaining <= kChunkSize) {
            pieces.append(raw.mid(pos));
            break;
        }
        qsizetype cut = pos + kChunkSize;
        while (cut > pos && (uchar(raw.at(cut)) & 0xC0) == 0x80) {
            --cut;  // do not split a UTF-8 character
        }
        pieces.append(raw.mid(pos, cut - pos));
        pos = cut;
    }
    QList<Chunk> chunks;
    for (int i = 0; i < pieces.size(); ++i) {
        Chunk chunk;
        chunk.raw = i == 0 ? pieces.at(i) : QByteArray("<span class=\"AmznBigTextBlock\">") + pieces.at(i) + QByteArray("</span>");
        chunk.selector = m_chunkSelector;
        chunks.append(chunk);
    }
    return chunks;
}

void Kf8Builder::stepIntoTag(Node &tag, QList<Chunk> &chunks)
{
    const QString aid = tag.attribute(u"aid");
    m_chunkSelector = QStringLiteral("P-//*[@aid='%1']").arg(aid);
    const qsizetype firstChunk = chunks.size();

    if (!tag.text.trimmed().isEmpty()) {  // pure whitespace stays in the skeleton
        chunks += chunkUpText(tag.text);
        tag.text.clear();
    }
    std::vector<Node> kept;
    for (Node &child : tag.children) {
        const QByteArray raw = serializeUtf8(child, false);
        if (raw.size() > kChunkSize && child.hasAttribute(u"aid")) {
            stepIntoTag(child, chunks);
            if (!child.tail.trimmed().isEmpty()) {
                chunks += chunkUpText(child.tail);
                child.tail.clear();
            }
            kept.push_back(std::move(child));
        } else {
            Chunk chunk;
            chunk.raw = raw;
            chunk.selector = m_chunkSelector;
            chunks.append(chunk);
            if (!child.tail.isEmpty()) {
                chunks += chunkUpText(child.tail);
            }
        }
    }
    tag.children = std::move(kept);

    if (chunks.size() > firstChunk) {
        chunks[firstChunk].startsTags.append(aid);
        chunks.last().endsTags.append(aid);
        chunks[firstChunk].isFirstChunk = true;
    }
    m_chunkSelector = QStringLiteral("S-//*[@aid='%1']").arg(aid);
}

QList<Chunk> mergeSmallChunks(const QList<Chunk> &chunks)
{
    QList<Chunk> ans;
    for (const Chunk &chunk : chunks) {
        if (ans.isEmpty()) {
            ans.append(chunk);
            continue;
        }
        Chunk &prev = ans.last();
        if (!chunk.startsTags.isEmpty() || chunk.raw.size() + prev.raw.size() > kChunkSize || !prev.endsTags.isEmpty()) {
            ans.append(chunk);
        } else {
            prev.raw += chunk.raw;
            prev.endsTags = chunk.endsTags;
        }
    }
    return ans;
}

// Strips namespaces: the root keeps only lang / class / style, attribute prefixes are dropped,
// and "aid" is moved last (kindlegen always puts it last).
void removeNamespaces(Node &root)
{
    QString lang;
    for (const auto &attribute : root.attributes) {
        if (lowerLocal(attribute.first) == QLatin1String("lang")) {
            lang = attribute.second;
        }
    }
    QList<QPair<QString, QString>> rootAttributes;
    if (!lang.isEmpty()) {
        rootAttributes.append({QStringLiteral("lang"), lang});
    }
    for (const char *name : {"class", "style"}) {
        if (root.hasAttribute(QString::fromLatin1(name))) {
            rootAttributes.append({QString::fromLatin1(name), root.attribute(QString::fromLatin1(name))});
        }
    }
    root.name = QStringLiteral("html");
    root.attributes = rootAttributes;
    root.tail = QStringLiteral("\n");
    std::function<void(Node &)> walk = [&](Node &node) {
        for (Node &child : node.children) {
            const qsizetype colon = child.name.lastIndexOf(QLatin1Char(':'));
            if (colon >= 0) {
                child.name = child.name.mid(colon + 1);
            }
            QList<QPair<QString, QString>> attributes;
            QString aid;
            bool hasAid = false;
            for (const auto &attribute : child.attributes) {
                QString key = attribute.first;
                const qsizetype c = key.lastIndexOf(QLatin1Char(':'));
                if (c >= 0) {
                    key = key.mid(c + 1);
                }
                if (key == QLatin1String("aid")) {
                    aid = attribute.second;
                    hasAid = true;
                    continue;
                }
                bool replaced = false;
                for (auto &existing : attributes) {
                    if (existing.first == key) {
                        existing.second = attribute.second;
                        replaced = true;
                    }
                }
                if (!replaced) {
                    attributes.append({key, attribute.second});
                }
            }
            if (hasAid) {
                attributes.append({QStringLiteral("aid"), aid});
            }
            child.attributes = attributes;
            walk(child);
        }
    };
    walk(root);
}

void Kf8Builder::chunkItUp()
{
    for (int i = 0; i < m_spine.size(); ++i) {
        Node root = m_spine.at(i).root;
        removeNamespaces(root);
        Node *body = root.find(u"body");
        if (!body) {
            root.children.push_back(Node(QStringLiteral("body")));
            body = &root.children.back();
            body->setAttribute(QStringLiteral("aid"), toBase(quint64(i) * 1000000 + 999999, 32));
        }
        body->tail = QStringLiteral("\n");
        QList<Chunk> chunks;
        stepIntoTag(*body, chunks);
        chunks = mergeSmallChunks(chunks);

        Skeleton skeleton;
        skeleton.fileNumber = i;
        QString rendered = QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
        Ebook::serialize(root, rendered, true);
        rendered.insert(rendered.indexOf(QLatin1String("<html")) + 5, QStringLiteral(" xmlns=\"http://www.w3.org/1999/xhtml\""));
        skeleton.skeleton = rendered.toUtf8();
        const qint64 bodyOffset = skeleton.skeleton.indexOf("<body");

        // metrics of the tags left in the skeleton
        QHash<QString, QPair<qint64, qint64>> metrics;  // aid → (start, end)
        std::function<void(const Node &)> measure = [&](const Node &node) {
            if (node.hasAttribute(u"aid")) {
                const QByteArray raw = serializeUtf8(node, true);
                const qint64 text = Ebook::escapeText(node.text).toUtf8().size();
                const qint64 start = raw.indexOf('>') + text + 1;
                const qint64 end = raw.size() - raw.lastIndexOf('<') - 1 + 1;
                metrics.insert(node.attribute(u"aid"), {start, end});
            }
            for (const Node &child : node.children) {
                measure(child);
            }
        };
        measure(root);
        qint64 pos = bodyOffset;
        for (Chunk &chunk : chunks) {
            for (const QString &tag : chunk.startsTags) {
                pos += metrics.value(tag).first;
            }
            chunk.insertPos = pos;
            pos += chunk.raw.size();
            for (const QString &tag : chunk.endsTags) {
                pos += metrics.value(tag).second;
            }
        }
        skeleton.chunks = chunks;
        m_skeletons.append(skeleton);
    }

    // SKEL and chunk tables
    qint64 sp = 0;
    for (Skeleton &s : m_skeletons) {
        s.startPos = sp;
        sp += s.length();
    }
    int num = 0;
    for (const Skeleton &s : m_skeletons) {
        qint64 cp = 0;
        for (const Chunk &chunk : s.chunks) {
            m_chunkTable.append({chunk.insertPos + s.startPos, chunk.selector, s.fileNumber, num, cp, chunk.raw.size()});
            cp += chunk.raw.size();
            ++num;
        }
    }

    // Text as stored (skeleton + chunks per file) and as rebuilt (chunks inserted).
    QByteArray text;
    QByteArray rebuilt;
    for (const Skeleton &s : m_skeletons) {
        text += s.skeleton;
        QByteArray file = s.skeleton;
        for (const Chunk &chunk : s.chunks) {
            text += chunk.raw;
            file.insert(chunk.insertPos, chunk.raw);
        }
        rebuilt += file;
    }

    // aid → (chunk, offset in chunk, offset in text)
    qsizetype searchFrom = 0;
    while (true) {
        const qsizetype lt = rebuilt.indexOf('<', searchFrom);
        if (lt < 0) {
            break;
        }
        const qsizetype gt = rebuilt.indexOf('>', lt);
        if (gt < 0) {
            break;
        }
        searchFrom = gt + 1;
        const QByteArray tag = QByteArray::fromRawData(rebuilt.constData() + lt, gt - lt);
        qsizetype at = -1;
        for (const char *marker : {" aid=\"", " cid=\""}) {
            const qsizetype found = tag.indexOf(marker);
            if (found > 1 && (at < 0 || found < at)) {
                at = found;
            }
        }
        if (at < 0) {
            continue;
        }
        const qsizetype valueStart = at + 6;
        const qsizetype valueEnd = tag.indexOf('"', valueStart);
        if (valueEnd < 0) {
            continue;
        }
        const QString aid = QString::fromLatin1(tag.mid(valueStart, valueEnd - valueStart));
        const qint64 offset = lt;
        if (m_chunkTable.isEmpty()) {
            continue;
        }
        // first chunk that ends after the offset (the tag is inside it or in the skeleton before it)
        const auto it = std::upper_bound(m_chunkTable.cbegin(), m_chunkTable.cend(), offset,
                                         [](qint64 value, const ChunkTableEntry &chunk) { return value < chunk.insertPos + chunk.length; });
        AidOffset location;
        if (it == m_chunkTable.cend()) {
            const ChunkTableEntry &lastChunk = m_chunkTable.last();
            location = {lastChunk.sequenceNumber, offset - lastChunk.insertPos, offset};
        } else if (it->insertPos <= offset) {
            location = {it->sequenceNumber, offset - it->insertPos, offset};
        } else {
            location = {it->sequenceNumber, 0, offset};
        }
        m_aidOffsets.insert(aid, location);
    }

    // Internal links: the placeholders have the same length as the final values.
    QHash<QByteArray, QByteArray> replacements;
    for (auto it = m_linkMap.constBegin(); it != m_linkMap.constEnd(); ++it) {
        QString aid = m_idMap.value(it.value().first + QLatin1Char('#') + it.value().second);
        if (aid.isEmpty()) {
            aid = m_idMap.value(it.value().first + QLatin1Char('#'));
        }
        const AidOffset location = m_aidOffsets.value(aid);
        replacements.insert(it.key().toLatin1(),
                            (QStringLiteral("kindle:pos:fid:") + toBase(quint64(location.pos), 32, 4) + QStringLiteral(":off:")
                             + toHref(quint64(location.fid)))
                                .toLatin1());
    }
    const QByteArray prefix("kindle:pos:fid:0000:off:");
    qsizetype from = 0;
    while ((from = text.indexOf(prefix, from)) >= 0) {
        const QByteArray placeholder = text.mid(from, prefix.size() + 10);
        const auto it = replacements.constFind(placeholder);
        if (it != replacements.constEnd() && it.value().size() == placeholder.size()) {
            text.replace(from, placeholder.size(), it.value());
        }
        from += prefix.size();
    }
    m_flows[0] = text;
}

void Kf8Builder::createTextRecords()
{
    QByteArray text;
    for (const QByteArray &flow : m_flows) {
        text += flow;
    }
    m_textLength = text.size();
    qint64 recordsSize = 0;
    int count = 0;
    for (const TextRecord &record : splitTextRecords(text)) {
        m_uncompressedLengths.append(int(record.data.size()));
        QByteArray data = m_options.compress ? palmdocCompress(record.data) : record.data;
        data += record.overlap;
        data.append(char(record.overlap.size()));
        m_records.append(data);
        recordsSize += data.size();
        ++count;
    }
    m_lastTextRecord = count;
    m_firstNonTextRecord = count + 1;
    if (recordsSize % 4 != 0) {  // pad so that the next record starts at a 4 byte boundary
        m_records.append(QByteArray(int(recordsSize % 4), '\0'));
        ++m_firstNonTextRecord;
    }
}

void flattenToc(const QList<Ebook::TocEntry> &entries, int depth, int parent, QList<TocFlat> &out)
{
    for (const Ebook::TocEntry &entry : entries) {
        TocFlat flat;
        flat.label = entry.title.simplified().isEmpty() ? QStringLiteral("Unknown") : entry.title.simplified();
        flat.href = entry.href;
        flat.depth = depth;
        flat.originalIndex = int(out.size());
        flat.parentOriginal = parent;
        out.append(flat);
        const int me = flat.originalIndex;
        if (parent >= 0) {
            out[parent].childrenOriginal.append(me);
        }
        flattenToc(entry.children, depth + 1, me, out);
    }
}

void Kf8Builder::createIndices()
{
    // SKEL index
    {
        static const QList<TagMeta> tags{{"chunk_count", 1, 1, 3, 0}, {"geometry", 6, 2, 12, 0}, {"eof", 0, 0, 0, 1}};
        QList<IndexEntry> entries;
        for (const Skeleton &s : m_skeletons) {
            IndexEntry entry;
            entry.key = QStringLiteral("SKEL%1").arg(s.fileNumber, 10, 10, QLatin1Char('0')).toLatin1();
            const quint64 chunkCount = quint64(s.chunks.size());
            entry.tags.insert(QStringLiteral("chunk_count"), {chunkCount, chunkCount});
            entry.tags.insert(QStringLiteral("geometry"),
                              {quint64(s.startPos), quint64(s.skeleton.size()), quint64(s.startPos), quint64(s.skeleton.size())});
            entries.append(entry);
        }
        m_skelRecords = buildIndex(tags, 1, entries, {});
    }
    // Chunk (FRAG) index
    {
        static const QList<TagMeta> tags{{"cncx_offset", 2, 1, 1, 0},
                                         {"file_number", 3, 1, 2, 0},
                                         {"sequence_number", 4, 1, 4, 0},
                                         {"geometry", 6, 2, 8, 0},
                                         {"eof", 0, 0, 0, 1}};
        QStringList selectors;
        for (const ChunkTableEntry &c : m_chunkTable) {
            selectors << c.selector;
        }
        const Cncx cncx(selectors);
        QList<IndexEntry> entries;
        for (const ChunkTableEntry &c : m_chunkTable) {
            IndexEntry entry;
            entry.key = QStringLiteral("%1").arg(c.insertPos, 10, 10, QLatin1Char('0')).toLatin1();
            entry.tags.insert(QStringLiteral("cncx_offset"), {cncx.offset(c.selector)});
            entry.tags.insert(QStringLiteral("file_number"), {quint64(c.fileNumber)});
            entry.tags.insert(QStringLiteral("sequence_number"), {quint64(c.sequenceNumber)});
            entry.tags.insert(QStringLiteral("geometry"), {quint64(c.startPos), quint64(c.length)});
            entries.append(entry);
        }
        m_chunkRecords = buildIndex(tags, 1, entries, cncx.records());
    }

    // NCX index
    QList<TocFlat> entries;
    flattenToc(m_toc, 0, -1, entries);
    if (!entries.isEmpty() && !m_chunkTable.isEmpty()) {
        for (TocFlat &entry : entries) {
            const QString path = entry.href.section(QLatin1Char('#'), 0, 0);
            const QString fragment = entry.href.contains(QLatin1Char('#')) ? entry.href.section(QLatin1Char('#'), 1) : QString();
            QString aid = m_idMap.value(path + QLatin1Char('#') + fragment);
            if (aid.isEmpty()) {
                aid = m_idMap.value(path + QLatin1Char('#'));
            }
            if (aid.isEmpty() || !m_aidOffsets.contains(aid)) {
                entry.pos = 0;
                entry.fid = 0;
                entry.offset = m_chunkTable.first().insertPos;
            } else {
                const AidOffset location = m_aidOffsets.value(aid);
                entry.pos = location.pos;
                entry.fid = location.fid;
                entry.offset = location.offset;
            }
        }
        // The Kindle requires entries sorted by (depth, offset); this linearizes the ToC.
        std::stable_sort(entries.begin(), entries.end(), [](const TocFlat &a, const TocFlat &b) {
            return a.depth != b.depth ? a.depth < b.depth : a.offset < b.offset;
        });
        QHash<int, int> originalToIndex;
        for (int i = 0; i < entries.size(); ++i) {
            entries[i].index = i;
            originalToIndex.insert(entries.at(i).originalIndex, i);
        }
        for (TocFlat &entry : entries) {
            if (!entry.childrenOriginal.isEmpty()) {
                entry.firstChild = originalToIndex.value(entry.childrenOriginal.first());
                entry.lastChild = originalToIndex.value(entry.childrenOriginal.last());
            }
            if (entry.parentOriginal >= 0) {
                entry.parent = originalToIndex.value(entry.parentOriginal);
            }
        }
        const qint64 textLength = m_flows.first().size();
        for (TocFlat &entry : entries) {
            qint64 next = -1;
            for (const TocFlat &e : entries) {
                if (e.depth <= entry.depth && e.offset > entry.offset && (next < 0 || e.offset < next)) {
                    next = e.offset;
                }
            }
            entry.length = (next < 0 ? textLength : next) - entry.offset;
        }

        // Trailing byte sequences
        QList<TbsEntry> tbsEntries;
        for (const TocFlat &entry : entries) {
            TbsEntry t;
            t.index = entry.index;
            t.start = entry.offset;
            t.length = entry.length;
            t.depth = entry.depth;
            t.parent = entry.parent;
            tbsEntries.append(t);
        }
        std::stable_sort(tbsEntries.begin(), tbsEntries.end(), [](const TbsEntry &a, const TbsEntry &b) { return a.start < b.start; });
        QList<QList<Strand>> indexingData;
        qint64 recordStart = 0;
        for (const int recordLength : m_uncompressedLengths) {
            const qint64 nextRecordStart = recordStart + recordLength;
            QList<TbsEntry> local;
            for (const TbsEntry &entry : tbsEntries) {
                if (entry.start >= nextRecordStart) {
                    break;
                }
                if (entry.start + entry.length <= recordStart) {
                    continue;
                }
                TbsEntry filled = entry;
                filled.startOffset = entry.start - recordStart;
                filled.lengthOffset = filled.startOffset + entry.length;
                filled.recordLength = recordLength;
                if (filled.startOffset < 0) {
                    filled.action = filled.lengthOffset > recordLength ? QStringLiteral("spans") : QStringLiteral("ends");
                } else {
                    filled.action = filled.lengthOffset > recordLength ? QStringLiteral("starts") : QStringLiteral("completes");
                }
                local.append(filled);
            }
            indexingData.append(separateStrands(local));
            recordStart = nextRecordStart;
        }
        QList<QByteArray> tbs;
        try {
            tbs = calculateAllTbs(indexingData, 8);
        } catch (const NegativeStrandIndex &) {
            tbs = calculateAllTbs(indexingData, 5);
        }
        for (int i = 0; i < tbs.size(); ++i) {
            m_records[i + 1] += encodeTrailingData(tbs.at(i));
        }
        m_hasTbs = true;

        static const QList<TagMeta> tags{{"offset", 1, 1, 1, 0},      {"length", 2, 1, 2, 0},       {"label", 3, 1, 4, 0},
                                         {"depth", 4, 1, 8, 0},       {"parent", 21, 1, 16, 0},     {"first_child", 22, 1, 32, 0},
                                         {"last_child", 23, 1, 64, 0}, {"pos_fid", 6, 2, 128, 0},   {"eof", 0, 0, 0, 1}};
        QStringList labels;
        for (const TocFlat &entry : entries) {
            labels << entry.label;
        }
        const Cncx cncx(labels);
        const int largest = int(entries.size()) - 1;
        const int digits = qMax(2, int(QString::number(qMax(0, largest), 16).size()));
        QList<IndexEntry> indexEntries;
        for (const TocFlat &entry : entries) {
            IndexEntry e;
            e.key = QStringLiteral("%1").arg(entry.index, digits, 16, QLatin1Char('0')).toUpper().toLatin1();
            e.tags.insert(QStringLiteral("offset"), {quint64(entry.offset)});
            e.tags.insert(QStringLiteral("length"), {quint64(qMax<qint64>(0, entry.length))});
            e.tags.insert(QStringLiteral("depth"), {quint64(entry.depth)});
            e.tags.insert(QStringLiteral("pos_fid"), {quint64(entry.pos), quint64(entry.fid)});
            if (entry.parent >= 0) {
                e.tags.insert(QStringLiteral("parent"), {quint64(entry.parent)});
            }
            if (entry.firstChild >= 0) {
                e.tags.insert(QStringLiteral("first_child"), {quint64(entry.firstChild)});
                e.tags.insert(QStringLiteral("last_child"), {quint64(entry.lastChild)});
            }
            e.tags.insert(QStringLiteral("label"), {cncx.offset(entry.label)});
            indexEntries.append(e);
        }
        m_ncxRecords = buildIndex(tags, 1, indexEntries, cncx.records());
    }

    // Guide index (create_guide)
    struct GuideEntry {
        QString title;
        QString type;
        int pos;
        qint64 fid;
    };
    QList<GuideEntry> guide;
    for (const GuideRef &ref : m_guide) {
        QString aid = m_idMap.value(ref.href.section(QLatin1Char('#'), 0, 0) + QLatin1Char('#')
                                    + (ref.href.contains(QLatin1Char('#')) ? ref.href.section(QLatin1Char('#'), 1) : QString()));
        if (aid.isEmpty()) {
            aid = m_idMap.value(ref.href.section(QLatin1Char('#'), 0, 0) + QLatin1Char('#'));
        }
        if (aid.isEmpty() || !m_aidOffsets.contains(aid)) {
            continue;
        }
        const AidOffset location = m_aidOffsets.value(aid);
        if (ref.title.toLower() == QLatin1String("start") || ref.type == QLatin1String("start")
            || ref.type == QLatin1String("other.start") || ref.type == QLatin1String("text")) {
            m_startOffset = location.offset;
        }
        guide.append({ref.title, ref.type, location.pos, location.fid});
    }
    if (!guide.isEmpty()) {
        std::stable_sort(guide.begin(), guide.end(), [](const GuideEntry &a, const GuideEntry &b) { return a.type < b.type; });
        static const QList<TagMeta> tags{{"title", 1, 1, 1, 0}, {"pos_fid", 6, 2, 2, 0}, {"eof", 0, 0, 0, 1}};
        QStringList titles;
        for (const GuideEntry &g : guide) {
            titles << g.title;
        }
        const Cncx cncx(titles);
        QList<IndexEntry> entriesOut;
        for (const GuideEntry &g : guide) {
            IndexEntry e;
            e.key = g.type.toUtf8();
            e.tags.insert(QStringLiteral("title"), {cncx.offset(g.title)});
            e.tags.insert(QStringLiteral("pos_fid"), {quint64(g.pos), quint64(g.fid)});
            entriesOut.append(e);
        }
        m_guideRecords = buildIndex(tags, 1, entriesOut, cncx.records());
    }
}

// --- EXTH (exth.py) and record 0 (mobi.py)

QByteArray Kf8Builder::record0(quint32 firstResource, int numResources, quint32 chunkIndex, quint32 skelIndex,
                               quint32 guideIndex, quint32 ncxIndex, quint32 fdstRecord, quint32 flisRecord,
                               quint32 fcisRecord)
{
    const QByteArray title = utf8Text(m_book.metadata.title);
    ExthOptions exthOptions;
    exthOptions.coverOffset = m_coverOffset;
    exthOptions.thumbnailOffset = m_thumbnailOffset;
    exthOptions.startOffset = m_startOffset;
    exthOptions.numResources = numResources;
    if (!m_resourceRecords.isEmpty()) {
        exthOptions.kf8UnknownCount = 0;
    }
    exthOptions.kindlegen2 = true;
    const QByteArray exth = buildExth(m_book.metadata, exthOptions);
    quint32 exthFlags = 0b1010000;
    if (m_hasFonts) {
        exthFlags |= 0b1000000000000;
    }
    quint32 extraDataFlags = 0b1;
    if (m_hasTbs) {
        extraDataFlags |= 0b10;
    }
    const quint32 uid = bookUid(m_book.metadata.identifier);

    QByteArray r;
    r += be16(m_options.compress ? 2 : 1);         // 0: compression (PalmDOC / none)
    r += QByteArray(2, '\0');                       // 2: unused
    r += be32(quint32(m_textLength));               // 4: text length
    r += be16(quint32(m_lastTextRecord));           // 8: last text record
    r += be16(kRecordSize);                         // 10: text record size
    r += be16(0);                                   // 12: encryption
    r += be16(0);                                   // 14: unused
    r += QByteArray("MOBI");                        // 16
    r += be32(264);                                 // 20: header length
    r += be32(2);                                   // 24: book type
    r += be32(65001);                               // 28: UTF-8
    r += be32(uid);                                 // 32: UID
    r += be32(8);                                   // 36: file version
    r += be32(kNull);                               // 40: meta orth
    r += be32(kNull);                               // 44: meta infl
    for (int i = 0; i < 8; ++i) {
        r += be32(kNull);                           // 48: extra indices
    }
    r += be32(quint32(m_firstNonTextRecord));       // 80: first non-text record
    const qsizetype titleOffsetPos = r.size();
    r += be32(0);                                   // 84: title offset (patched below)
    r += be32(quint32(title.size()));               // 88: title length
    r += be32(mobiLanguageCode(m_book.metadata.language));  // 92: language
    r += be32(0);                                   // 96: input language
    r += be32(0);                                   // 100: output language
    r += be32(8);                                   // 104: min version
    r += be32(firstResource);                       // 108: first resource record
    r += be32(0);                                   // 112: huff first record
    r += be32(0);                                   // 116: huff count
    r += QByteArray(4, '\0');                       // 120: huff table offset
    r += QByteArray(4, '\0');                       // 124: huff table length
    r += be32(exthFlags);                           // 128: EXTH flags
    r += QByteArray(32, '\0');                      // 132: unknown
    r += be32(kNull);                               // 164: unknown index
    r += be32(kNull);                               // 168: DRM offset
    r += be32(0);                                   // 172: DRM count
    r += be32(0);                                   // 176: DRM size
    r += be32(0);                                   // 180: DRM flags
    r += QByteArray(8, '\0');                       // 184: unknown
    r += be32(fdstRecord);                          // 192: FDST record
    r += be32(quint32(m_flows.size()));             // 196: FDST count
    r += be32(fcisRecord);                          // 200: FCIS record
    r += be32(1);                                   // 204: FCIS count
    r += be32(flisRecord);                          // 208: FLIS record
    r += be32(1);                                   // 212: FLIS count
    r += QByteArray(8, '\0');                       // 216: unknown
    r += be32(kNull);                               // 224: SRCS record
    r += be32(0);                                   // 228: SRCS count
    r += QByteArray(8, '\xff');                     // 232: unknown
    r += be32(extraDataFlags);                      // 240: extra data flags
    r += be32(ncxIndex);                            // 244: NCX index
    r += be32(chunkIndex);                          // 248: chunk (FRAG) index
    r += be32(skelIndex);                           // 252: SKEL index
    r += be32(kNull);                               // 256: DATP index
    r += be32(guideIndex);                          // 260: guide index
    r += QByteArray(4, '\xff');                     // 264: unknown
    r += QByteArray(4, '\0');
    r += QByteArray(4, '\xff');
    r += QByteArray(4, '\0');
    r += exth;                                      // 280: EXTH
    const QByteArray titleOffset = be32(quint32(r.size()));
    r.replace(titleOffsetPos, 4, titleOffset);
    r += title;
    r += QByteArray(8192, '\0');  // padding for Amazon's DTP service
    return r;
}

QByteArray Kf8Builder::build(QString *error)
{
    if (m_book.documents.isEmpty()) {
        if (error) {
            *error = QStringLiteral("The book has no documents");
        }
        return {};
    }
    addResources();
    buildSpine();
    for (SpineItem &item : m_spine) {
        // cleanup_markup(): drop empty scripts and stale aid/cid attributes; inline SVG covers
        // become <img> (other SVG is dropped: the Kindle text flow cannot embed it here).
        std::function<void(Node &)> clean = [&](Node &node) {
            for (size_t i = 0; i < node.children.size(); ++i) {
                Node &child = node.children[i];
                const QString name = lowerLocal(child.name);
                if (name == QLatin1String("script") && child.text.trimmed().isEmpty() && !child.hasAttribute(u"src")) {
                    const QString tail = child.tail;
                    if (i == 0) {
                        node.text += tail;
                    } else {
                        node.children[i - 1].tail += tail;
                    }
                    node.children.erase(node.children.begin() + qsizetype(i));
                    --i;
                    continue;
                }
                if (name == QLatin1String("svg")) {
                    QString source;
                    std::function<void(const Node &)> findImage = [&](const Node &n) {
                        if (lowerLocal(n.name) == QLatin1String("image") && source.isEmpty()) {
                            for (const auto &attribute : n.attributes) {
                                if (lowerLocal(attribute.first) == QLatin1String("href")) {
                                    source = attribute.second;
                                }
                            }
                        }
                        for (const Node &c : n.children) {
                            findImage(c);
                        }
                    };
                    findImage(child);
                    Node replacement(source.isEmpty() ? QStringLiteral("span") : QStringLiteral("img"));
                    if (!source.isEmpty()) {
                        replacement.setAttribute(QStringLiteral("src"), source);
                        replacement.setAttribute(QStringLiteral("alt"), QString());
                    }
                    replacement.tail = child.tail;
                    child = std::move(replacement);
                    continue;
                }
                child.removeAttribute(u"aid");
                child.removeAttribute(u"cid");
                clean(child);
            }
        };
        clean(item.root);
        Node *body = item.root.find(u"body");
        if (body && body->children.empty() && body->text.trimmed().isEmpty()) {
            body->children.push_back(Node(QStringLiteral("p")));  // the chunker needs some content
        }
    }
    replaceResourceLinks();
    extractCssIntoFlows();
    replaceInternalLinks();
    insertAidAttributes();
    chunkItUp();
    createTextRecords();
    createIndices();

    // KF8Book.build_records()
    const quint32 chunkIndex = quint32(m_records.size());
    m_records += m_chunkRecords;
    const quint32 skelIndex = quint32(m_records.size());
    m_records += m_skelRecords;
    quint32 guideIndex = kNullIndex;
    if (!m_guideRecords.isEmpty()) {
        guideIndex = quint32(m_records.size());
        m_records += m_guideRecords;
    }
    quint32 ncxIndex = kNullIndex;
    if (!m_ncxRecords.isEmpty()) {
        ncxIndex = quint32(m_records.size());
        m_records += m_ncxRecords;
    }
    quint32 firstResource = kNullIndex;
    const qsizetype before = m_records.size();
    if (!m_resourceRecords.isEmpty()) {
        firstResource = quint32(m_records.size());
        QSet<int> used = m_usedImageIndices;
        for (auto it = m_itemMap.constBegin(); it != m_itemMap.constEnd(); ++it) {
            if (m_usedImages.contains(it.key())) {
                used.insert(it.value() - 1);
            }
        }
        QList<QByteArray> resources = m_resourceRecords;
        for (const int index : std::as_const(m_imageIndices)) {
            if (!used.contains(index)) {
                resources[index] = kPlaceholderGif;
            }
        }
        m_records += resources;
    }
    const int numResources = int(m_records.size() - before);

    // FDST
    QByteArray fdst("FDST");
    fdst += be32(12) + be32(quint32(m_flows.size()));
    qint64 start = 0;
    for (const QByteArray &flow : m_flows) {
        fdst += be32(quint32(start)) + be32(quint32(start + flow.size()));
        start += flow.size();
    }
    const quint32 fdstRecord = quint32(m_records.size());
    m_records.append(fdst);

    // FLIS / FCIS / EOF
    const quint32 flisRecord = quint32(m_records.size());
    m_records.append(QByteArray("FLIS\0\0\0\x08\0\x41\0\0\0\0\0\0\xff\xff\xff\xff\0\x01\0\x03\0\0\0\x03\0\0\0\x01", 32)
                     + QByteArray(4, '\xff'));
    const quint32 fcisRecord = quint32(m_records.size());
    m_records.append(QByteArray("FCIS\x00\x00\x00\x14\x00\x00\x00\x10\x00\x00\x00\x02\x00\x00\x00\x00", 20) + be32(quint32(m_textLength))
                     + QByteArray("\x00\x00\x00\x00\x00\x00\x00\x28\x00\x00\x00\x00\x00\x00\x00", 15)
                     + QByteArray("\x28\x00\x00\x00\x08\x00\x01\x00\x01\x00\x00\x00\x00", 13));
    m_records.append(QByteArray("\xe9\x8e\r\n", 4));

    m_records[0] = record0(firstResource, numResources, chunkIndex, skelIndex, guideIndex, ncxIndex, fdstRecord,
                           flisRecord, fcisRecord);
    return palmDatabase(palmDatabaseName(m_book.metadata.title), QByteArrayLiteral("BOOKMOBI"), m_records);
}

} // namespace

namespace Kf8Writer {

QByteArray write(const Ebook::Book &book, QString *error, const Options &options)
{
    Kf8Builder builder(book, options);
    return builder.build(error);
}

} // namespace Kf8Writer
