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

// An e-reader or phone plugged in over USB, recognised by its USB vendor/product ids the way
// calibre does (Linux: from /sys/bus/usb/devices), whether or not it is mounted.
struct UsbReader {
    QString kind;              // as ReaderDevice::kind
    QString name;              // manufacturer + product from the device ("Amazon Kindle Paperwhite")
    QString vendorId;          // "1949" (4 hex digits, lower case)
    QString productId;         // "0004"
    QString serial;
    QString sysPath;           // /sys/bus/usb/devices/1-2
    QStringList blockDevices;  // /dev/sdX[N] partitions (or the whole disk) belonging to it
    bool mtpOnly = false;      // no block devices: reached over MTP only (phones, newer Kindles)
    bool mounted = false;      // a partition is mounted, or (MTP) GVFS has mounted it
    QString mountPoint;        // where (first mount; for MTP the gvfs mtp:host=… folder)
    int busNumber = 0;         // USB bus/device numbers (/dev/bus/usb/BBB/DDD)
    int deviceNumber = 0;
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

// E-readers and phones connected over USB, mounted or not (Linux only; {} elsewhere for now).
// The sysfs root is /sys unless LIBKEEPER_SYSFS_ROOT is set.
QList<UsbReader> usbReaders();

// Mounts a connected but unmounted reader: mass storage through udisksctl (or gio), MTP through
// gio/GVFS. `mountPoint` gets the mounted folder. Already mounted readers succeed at once.
bool mount(const UsbReader &reader, QString *mountPoint, QString *errorMessage);

// Internals, exposed for tests.
// usbReaders() on a given sysfs tree, mount table (/proc/self/mounts format) and GVFS folder.
QList<UsbReader> usbReadersAt(const QString &sysfsRoot, const QString &mountsFile, const QString &gvfsFolder);
// The device kind for USB ids and descriptor strings ("" = not an e-reader or phone); `brand`
// gets the maker's name. `massStorage`: the device offers a disk (phone vendors count only over MTP/PTP).
QString usbKind(quint16 vendorId, quint16 productId, const QString &manufacturer, const QString &product,
                bool massStorage, bool mtp, QString *brand = nullptr);
// The mtp:// activation root of `reader` in `gio mount -li` output ("" = not found).
QString mtpActivationRoot(const QString &gioListOutput, const UsbReader &reader);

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
// Kindle only: approximate page numbers for a sideloaded AZW3/MOBI (Apnx), in "<name>.sdr/" when
// the Kindle keeps its sidecar folders there, else next to the book. An existing file (Amazon's
// real page numbers) is kept. False when nothing was written.
bool writeKindlePageNumbers(const ReaderDevice &device, const QString &bookFileOnDevice);

} // namespace ReaderDevices
