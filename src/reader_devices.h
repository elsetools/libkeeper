#pragma once

#include "book_types.h"

#include <QList>
#include <QString>
#include <QStringList>

// E-readers and phones connected to the computer, as the operating system shows them:
// USB mass-storage volumes (Kindle, Kobo, PocketBook, Nook, Sony, many others) and, on Linux,
// MTP devices mounted by GVFS (Android phones/readers, newer Kindles). The kind of device is
// recognised by the folders it has, which decides where books go and which formats it reads.
struct ReaderDevice {
    QString kind;          // "kindle", "kobo", "pocketbook", "nook", "sony", "android", "generic"
    QString name;          // "Kindle (KINDLE)"
    QString rootPath;      // mount point (or MTP storage folder)
    QString booksPath;     // where books are copied
    QStringList formats;   // formats the device reads, best first
    QString convertTo;     // FB2/EPUB books in a format it does not read become this ("" = no conversion)
    bool mtp = false;      // GVFS MTP mount: slower, cannot be ejected like a disk
    qint64 bytesFree = -1;
    qint64 bytesTotal = -1;

    bool isValid() const { return !rootPath.isEmpty(); }
};

namespace ReaderDevices {

// Connected devices. Only removable volumes (Linux: /media/<user>/…, /run/media/<user>/…,
// GVFS MTP; macOS: /Volumes/…; Windows: removable drives) or volumes with a known e-reader
// layout are listed; `excludedFolders` (library folders) are never offered.
QList<ReaderDevice> detect(const QStringList &excludedFolders = {});

// What kind of device a folder is (a chosen folder that matches nothing is "generic").
ReaderDevice identify(const QString &rootPath, const QString &volumeName = {});

// Human name of a device kind ("Kindle", "Kobo", …).
QString kindName(const QString &kind);

// Unmounts (and powers off where possible) a USB device; MTP devices are only unmounted.
bool eject(const ReaderDevice &device, QString *errorMessage);

// "Author - Title.ext" (or "Author/Title.ext" with byAuthor), safe on FAT/exFAT file systems.
QString deviceFileName(const BookRecord &book, const QString &extension, bool byAuthor = false);

// Files the device keeps next to a book (Kindle .sdr/.mbp/.apnx…, KOReader .sdr), removed with it.
QStringList sideFiles(const QString &bookPath);

// Book files already on the device (relative to booksPath), to mark books as "on device".
QStringList filesOnDevice(const ReaderDevice &device, int limit = 20000);

// Kindle only: the cover thumbnail the Kindle home screen shows for a sideloaded AZW3/MOBI
// (system/thumbnails/thumbnail_<ASIN>_<type>_portrait.jpg). Without it, sideloaded books
// often show a blank cover after a while.
bool writeKindleThumbnail(const ReaderDevice &device, const QString &bookFileOnDevice, const QByteArray &coverImage,
                          QString *errorMessage);

} // namespace ReaderDevices
