#include "zip_reader.h"

#include <QDateTime>
#include <QStringDecoder>
#include <QtEndian>

#include <zlib.h>

namespace {

constexpr quint32 kLocalHeaderSig = 0x04034b50;
constexpr quint32 kCentralHeaderSig = 0x02014b50;
constexpr quint32 kEndOfCentralDirSig = 0x06054b50;
constexpr quint32 kZip64EndSig = 0x06064b50;
constexpr quint32 kZip64LocatorSig = 0x07064b50;

quint16 u16(const char *p) { return qFromLittleEndian<quint16>(p); }
quint32 u32(const char *p) { return qFromLittleEndian<quint32>(p); }
quint64 u64(const char *p) { return qFromLittleEndian<quint64>(p); }

void setError(QString *errorMessage, const QString &value)
{
    if (errorMessage) {
        *errorMessage = value;
    }
}

bool inflateRaw(const QByteArray &input, quint64 expectedSize, QByteArray *output, QString *errorMessage)
{
    output->resize(qsizetype(expectedSize));
    z_stream stream{};
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
        setError(errorMessage, QStringLiteral("inflateInit failed"));
        return false;
    }
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.constData()));
    stream.avail_in = uInt(input.size());
    stream.next_out = reinterpret_cast<Bytef *>(output->data());
    stream.avail_out = uInt(output->size());
    const int rc = inflate(&stream, Z_FINISH);
    const quint64 produced = stream.total_out;
    inflateEnd(&stream);
    if (rc != Z_STREAM_END || produced != expectedSize) {
        setError(errorMessage, QStringLiteral("corrupt deflate data (zlib %1, %2 of %3 bytes)")
                                   .arg(rc).arg(produced).arg(expectedSize));
        return false;
    }
    return true;
}

} // namespace

bool ZipReader::openFile(const QString &path, QString *errorMessage)
{
    m_label = path;
    m_file.setFileName(path);
    if (!m_file.open(QIODevice::ReadOnly)) {
        setError(errorMessage, QStringLiteral("%1: %2").arg(path, m_file.errorString()));
        return false;
    }
    m_device = &m_file;
    m_size = quint64(m_file.size());
    return parse(errorMessage);
}

bool ZipReader::openData(const QByteArray &data, QString *errorMessage)
{
    m_label = QStringLiteral("<nested archive>");
    m_data = data;
    m_buffer.setBuffer(&m_data);
    m_buffer.open(QIODevice::ReadOnly);
    m_device = &m_buffer;
    m_size = quint64(m_data.size());
    return parse(errorMessage);
}

QStringList ZipReader::entryNames() const
{
    QStringList names;
    names.reserve(m_entries.size());
    for (const ZipEntry &entry : m_entries) {
        if (!entry.isDirectory()) {
            names << entry.name;
        }
    }
    return names;
}

const ZipEntry *ZipReader::findEntry(const QString &name) const
{
    for (const ZipEntry &entry : m_entries) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

QByteArray ZipReader::readAt(quint64 offset, qint64 size)
{
    if (!m_device || offset > m_size || size < 0 || offset + quint64(size) > m_size) {
        return {};
    }
    if (m_device == &m_buffer) {
        return m_data.mid(qsizetype(offset), qsizetype(size));
    }
    if (!m_device->seek(qint64(offset))) {
        return {};
    }
    return m_device->read(size);
}

QString ZipReader::decodeName(const QByteArray &raw, quint16 flags) const
{
    if (flags & 0x0800) {
        return QString::fromUtf8(raw);
    }
    // Not flagged as UTF-8: many tools still write UTF-8; otherwise assume DOS Cyrillic (CP866).
    QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    const QString asUtf8 = utf8(raw);
    if (!utf8.hasError()) {
        return asUtf8;
    }
    QStringDecoder cp866("IBM866");
    if (cp866.isValid()) {
        return cp866(raw);
    }
    return QString::fromLatin1(raw);
}

bool ZipReader::parse(QString *errorMessage)
{
    m_entries.clear();
    m_salvaged = false;
    QString centralError;
    if (parseCentralDirectory(&centralError)) {
        return true;
    }
    if (salvageLocalHeaders(errorMessage)) {
        m_salvaged = true;
        return true;
    }
    setError(errorMessage, QStringLiteral("%1: %2").arg(m_label, centralError));
    return false;
}

bool ZipReader::parseCentralDirectory(QString *errorMessage)
{
    if (m_size < 22) {
        setError(errorMessage, QStringLiteral("file too small to be a zip"));
        return false;
    }

    const quint64 tailSize = qMin<quint64>(m_size, 22 + 65535);
    const quint64 tailOffset = m_size - tailSize;
    const QByteArray tail = readAt(tailOffset, qint64(tailSize));
    if (quint64(tail.size()) != tailSize) {
        setError(errorMessage, QStringLiteral("read error"));
        return false;
    }

    qsizetype eocd = -1;
    for (qsizetype i = tail.size() - 22; i >= 0; --i) {
        if (u32(tail.constData() + i) == kEndOfCentralDirSig) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) {
        setError(errorMessage, QStringLiteral("end-of-central-directory signature not found"));
        return false;
    }

    const char *e = tail.constData() + eocd;
    quint64 entryCount = u16(e + 10);
    quint64 cdSize = u32(e + 12);
    quint64 cdOffset = u32(e + 16);
    const quint64 eocdAbsolute = tailOffset + quint64(eocd);

    if (entryCount == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu) {
        if (eocdAbsolute < 20) {
            setError(errorMessage, QStringLiteral("zip64 locator missing"));
            return false;
        }
        const QByteArray locator = readAt(eocdAbsolute - 20, 20);
        if (locator.size() != 20 || u32(locator.constData()) != kZip64LocatorSig) {
            setError(errorMessage, QStringLiteral("zip64 locator missing"));
            return false;
        }
        const quint64 zip64EndOffset = u64(locator.constData() + 8);
        const QByteArray zip64End = readAt(zip64EndOffset, 56);
        if (zip64End.size() != 56 || u32(zip64End.constData()) != kZip64EndSig) {
            setError(errorMessage, QStringLiteral("zip64 end record missing"));
            return false;
        }
        entryCount = u64(zip64End.constData() + 32);
        cdSize = u64(zip64End.constData() + 40);
        cdOffset = u64(zip64End.constData() + 48);
    }

    // Self-extracting / prefixed archives: offsets are relative to the start of the zip data.
    quint64 delta = 0;
    if (cdOffset + cdSize < eocdAbsolute && cdSize <= eocdAbsolute) {
        delta = eocdAbsolute - cdSize - cdOffset;
    }

    if (cdSize > m_size || cdOffset + delta + cdSize > m_size) {
        setError(errorMessage, QStringLiteral("central directory out of range"));
        return false;
    }
    const QByteArray cd = readAt(cdOffset + delta, qint64(cdSize));
    if (quint64(cd.size()) != cdSize) {
        setError(errorMessage, QStringLiteral("cannot read central directory"));
        return false;
    }

    qsizetype pos = 0;
    m_entries.reserve(qsizetype(qMin<quint64>(entryCount, 1000000)));
    for (quint64 i = 0; i < entryCount; ++i) {
        if (pos + 46 > cd.size() || u32(cd.constData() + pos) != kCentralHeaderSig) {
            setError(errorMessage, QStringLiteral("corrupt central directory entry %1").arg(i));
            m_entries.clear();
            return false;
        }
        const char *h = cd.constData() + pos;
        ZipEntry entry;
        entry.flags = u16(h + 8);
        entry.method = u16(h + 10);
        entry.crc32 = u32(h + 16);
        entry.compressedSize = u32(h + 20);
        entry.uncompressedSize = u32(h + 24);
        const quint16 nameLength = u16(h + 28);
        const quint16 extraLength = u16(h + 30);
        const quint16 commentLength = u16(h + 32);
        entry.localHeaderOffset = u32(h + 42);
        if (pos + 46 + nameLength + extraLength + commentLength > cd.size()) {
            setError(errorMessage, QStringLiteral("truncated central directory"));
            m_entries.clear();
            return false;
        }
        entry.name = decodeName(QByteArray(h + 46, nameLength), entry.flags);

        // zip64 extended information extra field
        const char *extra = h + 46 + nameLength;
        qsizetype extraPos = 0;
        while (extraPos + 4 <= extraLength) {
            const quint16 id = u16(extra + extraPos);
            const quint16 size = u16(extra + extraPos + 2);
            if (id == 0x0001) {
                const char *field = extra + extraPos + 4;
                qsizetype offset = 0;
                if (entry.uncompressedSize == 0xFFFFFFFFu && offset + 8 <= size) {
                    entry.uncompressedSize = u64(field + offset);
                    offset += 8;
                }
                if (entry.compressedSize == 0xFFFFFFFFu && offset + 8 <= size) {
                    entry.compressedSize = u64(field + offset);
                    offset += 8;
                }
                if (entry.localHeaderOffset == 0xFFFFFFFFu && offset + 8 <= size) {
                    entry.localHeaderOffset = u64(field + offset);
                }
            }
            extraPos += 4 + size;
        }
        entry.localHeaderOffset += delta;
        m_entries << entry;
        pos += 46 + nameLength + extraLength + commentLength;
    }
    return true;
}

bool ZipReader::salvageLocalHeaders(QString *errorMessage)
{
    quint64 offset = 0;
    while (offset + 30 <= m_size) {
        const QByteArray header = readAt(offset, 30);
        if (header.size() != 30 || u32(header.constData()) != kLocalHeaderSig) {
            break;
        }
        const char *h = header.constData();
        ZipEntry entry;
        entry.flags = u16(h + 6);
        entry.method = u16(h + 8);
        entry.crc32 = u32(h + 14);
        entry.compressedSize = u32(h + 18);
        entry.uncompressedSize = u32(h + 22);
        const quint16 nameLength = u16(h + 26);
        const quint16 extraLength = u16(h + 28);
        entry.localHeaderOffset = offset;
        entry.name = decodeName(readAt(offset + 30, nameLength), entry.flags);

        // Sizes live in a trailing data descriptor; cannot walk further reliably.
        if ((entry.flags & 0x0008) && entry.compressedSize == 0) {
            break;
        }
        const quint64 next = offset + 30 + nameLength + extraLength + entry.compressedSize;
        if (next > m_size) {
            break;  // truncated member: stop, keep what is complete
        }
        m_entries << entry;
        offset = next;
        if (entry.flags & 0x0008) {
            // skip optional data descriptor (with or without signature)
            const QByteArray descriptor = readAt(offset, 4);
            offset += (descriptor.size() == 4 && u32(descriptor.constData()) == 0x08074b50) ? 16 : 12;
        }
    }

    if (m_entries.isEmpty()) {
        setError(errorMessage, QStringLiteral("%1: not a zip archive").arg(m_label));
        return false;
    }
    return true;
}

QByteArray ZipReader::read(const QString &name, QString *errorMessage)
{
    const ZipEntry *entry = findEntry(name);
    if (!entry) {
        setError(errorMessage, QStringLiteral("%1: member not found: %2").arg(m_label, name));
        return {};
    }
    return read(*entry, errorMessage);
}

QByteArray ZipReader::read(const ZipEntry &entry, QString *errorMessage)
{
    const auto fail = [&](const QString &reason) {
        setError(errorMessage, QStringLiteral("%1 (%2): %3").arg(m_label, entry.name, reason));
        return QByteArray();
    };

    if (entry.flags & 0x0001) {
        return fail(QStringLiteral("encrypted members are not supported"));
    }
    if (entry.uncompressedSize > kMaxEntrySize || entry.compressedSize > kMaxEntrySize) {
        return fail(QStringLiteral("member too large"));
    }

    const QByteArray local = readAt(entry.localHeaderOffset, 30);
    if (local.size() != 30 || u32(local.constData()) != kLocalHeaderSig) {
        return fail(QStringLiteral("bad local header"));
    }
    const quint64 dataOffset = entry.localHeaderOffset + 30 + u16(local.constData() + 26) + u16(local.constData() + 28);
    const QByteArray compressed = readAt(dataOffset, qint64(entry.compressedSize));
    if (quint64(compressed.size()) != entry.compressedSize) {
        return fail(QStringLiteral("unexpected end of archive"));
    }

    QByteArray output;
    QString inflateError;
    switch (entry.method) {
    case 0:
        output = compressed;
        break;
    case 8:
        if (!inflateRaw(compressed, entry.uncompressedSize, &output, &inflateError)) {
            return fail(inflateError);
        }
        break;
    default:
        return fail(QStringLiteral("unsupported compression method %1").arg(entry.method));
    }

    const quint32 crc = quint32(::crc32(0L, reinterpret_cast<const Bytef *>(output.constData()), uInt(output.size())));
    if (crc != entry.crc32) {
        return fail(QStringLiteral("CRC mismatch"));
    }
    return output;
}

QByteArray ZipReader::readEntryChain(const QString &archivePath, const QStringList &chain, QString *errorMessage)
{
    if (chain.isEmpty()) {
        setError(errorMessage, QStringLiteral("empty entry path"));
        return {};
    }
    ZipReader outer;
    if (!outer.openFile(archivePath, errorMessage)) {
        return {};
    }
    QByteArray payload = outer.read(chain.first(), errorMessage);
    if (payload.isNull()) {
        return {};
    }
    for (qsizetype i = 1; i < chain.size(); ++i) {
        ZipReader nested;
        if (!nested.openData(payload, errorMessage)) {
            return {};
        }
        payload = nested.read(chain.at(i), errorMessage);
        if (payload.isNull()) {
            return {};
        }
    }
    return payload;
}

namespace {

bool deflateRaw(const QByteArray &content, QByteArray *compressed, QString *errorMessage)
{
    compressed->resize(qsizetype(compressBound(uLong(content.size()))) + 64);
    z_stream stream{};
    if (deflateInit2(&stream, Z_BEST_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 9, Z_DEFAULT_STRATEGY) != Z_OK) {
        setError(errorMessage, QStringLiteral("deflateInit failed"));
        return false;
    }
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(content.constData()));
    stream.avail_in = uInt(content.size());
    stream.next_out = reinterpret_cast<Bytef *>(compressed->data());
    stream.avail_out = uInt(compressed->size());
    const int rc = deflate(&stream, Z_FINISH);
    const qsizetype compressedSize = qsizetype(stream.total_out);
    deflateEnd(&stream);
    if (rc != Z_STREAM_END) {
        setError(errorMessage, QStringLiteral("deflate failed (%1)").arg(rc));
        return false;
    }
    compressed->resize(compressedSize);
    return true;
}

} // namespace

QByteArray ZipWriter::archive(const QList<Entry> &entries, QString *errorMessage)
{
    const QDateTime now = QDateTime::currentDateTime();
    const quint16 dosTime = quint16((now.time().hour() << 11) | (now.time().minute() << 5) | (now.time().second() / 2));
    const quint16 dosDate = quint16(((now.date().year() - 1980) << 9) | (now.date().month() << 5) | now.date().day());

    QByteArray out;
    QByteArray central;
    auto put16 = [](QByteArray &b, quint16 v) { char c[2]; qToLittleEndian(v, c); b.append(c, 2); };
    auto put32 = [](QByteArray &b, quint32 v) { char c[4]; qToLittleEndian(v, c); b.append(c, 4); };

    for (const Entry &entry : entries) {
        QByteArray data;
        const quint16 method = entry.store ? 0 : 8;
        if (entry.store) {
            data = entry.content;
        } else if (!deflateRaw(entry.content, &data, errorMessage)) {
            return {};
        }
        const QByteArray name = entry.name.toUtf8();
        const quint32 crc = quint32(::crc32(0L, reinterpret_cast<const Bytef *>(entry.content.constData()),
                                            uInt(entry.content.size())));
        const quint32 offset = quint32(out.size());

        // local file header
        put32(out, kLocalHeaderSig); put16(out, 20); put16(out, 0x0800); put16(out, method);
        put16(out, dosTime); put16(out, dosDate);
        put32(out, crc); put32(out, quint32(data.size())); put32(out, quint32(entry.content.size()));
        put16(out, quint16(name.size())); put16(out, 0);
        out.append(name);
        out.append(data);

        // central directory record
        put32(central, kCentralHeaderSig); put16(central, 20); put16(central, 20); put16(central, 0x0800);
        put16(central, method); put16(central, dosTime); put16(central, dosDate);
        put32(central, crc); put32(central, quint32(data.size())); put32(central, quint32(entry.content.size()));
        put16(central, quint16(name.size())); put16(central, 0); put16(central, 0); put16(central, 0);
        put16(central, 0); put32(central, 0); put32(central, offset);
        central.append(name);
    }

    const quint32 cdOffset = quint32(out.size());
    out.append(central);
    put32(out, kEndOfCentralDirSig); put16(out, 0); put16(out, 0);
    put16(out, quint16(entries.size())); put16(out, quint16(entries.size()));
    put32(out, quint32(central.size())); put32(out, cdOffset); put16(out, 0);
    return out;
}

QByteArray ZipWriter::singleEntryZip(const QString &entryName, const QByteArray &content, QString *errorMessage)
{
    return archive({Entry{entryName, content, false}}, errorMessage);
}
