#pragma once

#include <QBuffer>
#include <QByteArray>
#include <QFile>
#include <QList>
#include <QString>
#include <QStringList>

struct ZipEntry {
    QString name;
    quint16 method = 0;
    quint16 flags = 0;
    quint32 crc32 = 0;
    quint64 compressedSize = 0;
    quint64 uncompressedSize = 0;
    quint64 localHeaderOffset = 0;

    bool isDirectory() const { return name.endsWith(QLatin1Char('/')); }
};

// Minimal, dependency-free (zlib only) zip reader used instead of spawning `unzip`.
// - reads the central directory (zip64 aware), stored + deflate members, verifies CRC-32
// - works on files (random access via QFile) or on in-memory data (nested archives)
// - if the central directory is missing/corrupt, it recovers entries by walking the local
//   file headers ("salvage" mode) so books in damaged archives are not lost
// Not thread-safe; use one instance per thread.
class ZipReader {
public:
    static constexpr quint64 kMaxEntrySize = 1024ull * 1024 * 1024;  // 1 GiB guard

    ZipReader() = default;
    ZipReader(const ZipReader &) = delete;
    ZipReader &operator=(const ZipReader &) = delete;

    bool openFile(const QString &path, QString *errorMessage);
    bool openData(const QByteArray &data, QString *errorMessage);

    const QList<ZipEntry> &entries() const { return m_entries; }
    QStringList entryNames() const;  // files only, no directories
    const ZipEntry *findEntry(const QString &name) const;
    bool salvaged() const { return m_salvaged; }

    QByteArray read(const ZipEntry &entry, QString *errorMessage);
    QByteArray read(const QString &name, QString *errorMessage);

    // archivePath + chain ["1006.zip", "1006.fb2"] → bytes of the innermost member.
    static QByteArray readEntryChain(const QString &archivePath, const QStringList &chain, QString *errorMessage);

private:
    bool parse(QString *errorMessage);
    bool parseCentralDirectory(QString *errorMessage);
    bool salvageLocalHeaders(QString *errorMessage);
    QByteArray readAt(quint64 offset, qint64 size);
    QString decodeName(const QByteArray &raw, quint16 flags) const;

    QFile m_file;
    QByteArray m_data;
    QBuffer m_buffer;
    QIODevice *m_device = nullptr;
    quint64 m_size = 0;
    QString m_label;
    QList<ZipEntry> m_entries;
    bool m_salvaged = false;
};

// Minimal zip writer (no zip64; members < 4 GiB).
namespace ZipWriter {
struct Entry {
    QString name;
    QByteArray content;
    bool store = false;  // true = method 0 (stored), e.g. the EPUB "mimetype" member
};
// Writes a multi-member zip in the given order (deflated unless Entry::store).
QByteArray archive(const QList<Entry> &entries, QString *errorMessage);
// Writes a single-member deflated zip (used for ".fb2.zip" export).
QByteArray singleEntryZip(const QString &entryName, const QByteArray &content, QString *errorMessage);
}
