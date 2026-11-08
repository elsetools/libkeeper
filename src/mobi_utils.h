#pragma once

// Helpers shared by the MOBI / KF8 writers. Ported from calibre's calibre/ebooks/mobi/utils.py,
// calibre/ebooks/compression/palmdoc.py and calibre/ebooks/mobi/langcodes.py
// (Copyright (C) 2008-2012 Kovid Goyal <kovid@kovidgoyal.net>, GPL v3).

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

#include <optional>

namespace Ebook {
struct Metadata;
}

namespace Mobi {

constexpr int kRecordSize = 4096;  // uncompressed text record size
constexpr quint32 kNull = 0xffffffff;

// PalmDOC (LZ77 variant) compression of one text record, and its inverse.
QByteArray palmdocCompress(const QByteArray &data);
QByteArray palmdocDecompress(const QByteArray &data);

// Variable-width integers (forward: first byte has the high bit set; backward: last byte).
QByteArray encint(quint64 value, bool forward = true);
// Inverse of encint; *consumed gets the number of bytes read.
quint64 decint(const QByteArray &raw, bool forward, int *consumed);
// "<data><size>" where size is a backward vwi covering the whole result.
QByteArray encodeTrailingData(const QByteArray &raw);
QByteArray encodeFvwi(quint64 value, int flags, int flagSize = 4);
// TBS sequence: value + flag data (keys 0b1, 0b10, 0b100, 0b1000).
QByteArray encodeTbs(quint64 value, const QMap<int, quint64> &extra, int flagSize = 4);

// Digits 0-9A-Z, zero-padded to minDigits.
QString toBase(quint64 value, int base = 32, int minDigits = 0);
QByteArray alignBlock(const QByteArray &raw, int multiple = 4);
// Stripped, NFC-normalized UTF-8; "Unknown" when empty.
QByteArray utf8Text(const QString &text);
QByteArray be16(quint32 value);
QByteArray be32(quint32 value);

// Splits text into kRecordSize records; each record's overlap = bytes of the next record that
// complete a UTF-8 character cut at the record end.
struct TextRecord {
    QByteArray data;
    QByteArray overlap;
};
QList<TextRecord> splitTextRecords(const QByteArray &text);

// CNCX records: strings of an index, each "<vwi length><utf-8>", offsets per string.
class Cncx {
public:
    explicit Cncx(const QStringList &strings = {});
    quint32 offset(const QString &string) const { return m_offsets.value(string); }
    const QList<QByteArray> &records() const { return m_records; }

private:
    QHash<QString, quint32> m_offsets;
    QList<QByteArray> m_records;
};

// 4-byte MOBI language code for an IANA tag ("ru", "en-US").
quint32 mobiLanguageCode(const QString &language);
// ISO 639-1 code for EXTH 524 ("rus" → "ru"); the input when unknown.
QString iso639_1(const QString &language);
// ASCII file name for the PalmDB header (Cyrillic transliterated, spaces → '_', max 31 bytes).
QByteArray palmDatabaseName(const QString &title);
// PalmDB container: 78-byte header, record list, records.
QByteArray palmDatabase(const QByteArray &name, const QByteArray &typeCreator, const QList<QByteArray> &records);

// JPEG fix-ups like calibre's process_jpegs_for_amazon(): JPEGs without JFIF header or with EXIF
// data are re-encoded (EXIF orientation applied). Other formats are returned unchanged.
QByteArray processJpegForAmazon(const QByteArray &data);

// EXTH header from book metadata (exth.py's build_exth with share_not_sync off).
struct ExthOptions {
    std::optional<int> coverOffset;      // resource index of the cover (EXTH 201)
    std::optional<int> thumbnailOffset;  // 202 + 129
    std::optional<qint64> startOffset;   // 116 (start reading location)
    std::optional<int> kf8HeaderIndex;   // 121 (joint files only)
    std::optional<int> numResources;     // 125
    std::optional<int> kf8UnknownCount;  // 131
    bool kindlegen2 = true;              // creator software fields 204-207 (+535)
};
QByteArray buildExth(const Ebook::Metadata &meta, const ExthOptions &options);
// UUID used as ASIN / calibre source: the identifier when it is urn:uuid, else a UUID v5 of it
// (stable, so that re-exported books keep the Kindle reading position).
QString bookUuid(const QString &identifier);
quint32 bookUid(const QString &identifier);

extern const QByteArray kPlaceholderGif;

} // namespace Mobi
