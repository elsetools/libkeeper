#include "reader_devices.h"

#include "apnx.h"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QtEndian>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace ReaderDevices {

namespace {

bool hasDir(const QString &root, const QString &relative)
{
    return QFileInfo(QDir(root).filePath(relative)).isDir();
}

bool hasFile(const QString &root, const QString &relative)
{
    return QFileInfo(QDir(root).filePath(relative)).isFile();
}

// The first of `candidates` that exists under root, else root/<fallback> ("" = root itself).
QString firstFolder(const QString &root, const QStringList &candidates, const QString &fallback)
{
    for (const QString &candidate : candidates) {
        if (hasDir(root, candidate)) {
            return QDir(root).filePath(candidate);
        }
    }
    return fallback.isEmpty() ? root : QDir(root).filePath(fallback);
}

QString userName()
{
    const QString name = qEnvironmentVariable("USER");
    return name.isEmpty() ? qEnvironmentVariable("USERNAME") : name;
}

bool isUnder(const QString &path, const QString &folder)
{
    const QString clean = QDir::cleanPath(folder);
    return path == clean || path.startsWith(clean + QLatin1Char('/')) || clean.startsWith(path + QLatin1Char('/'));
}

// Volumes the OS mounted for removable media.
bool isRemovableMount(const QStorageInfo &volume)
{
    const QString root = volume.rootPath();
#if defined(Q_OS_WIN)
    const std::wstring drive = QDir::toNativeSeparators(root).toStdWString();
    return GetDriveTypeW(drive.c_str()) == DRIVE_REMOVABLE;
#elif defined(Q_OS_MACOS)
    return root.startsWith(QStringLiteral("/Volumes/"));
#else
    const QString user = userName();
    return root.startsWith(QStringLiteral("/media/%1/").arg(user)) || root.startsWith(QStringLiteral("/run/media/%1/").arg(user));
#endif
}

// Linux: GVFS mounts MTP devices under /run/user/<uid>/gvfs/mtp:host=…/<storage>.
QStringList mtpStorages()
{
    QStringList storages;
#if defined(Q_OS_LINUX)
    const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const QDir gvfs(QDir(runtime.isEmpty() ? QStringLiteral("/run/user/%1").arg(getuid()) : runtime)
                        .filePath(QStringLiteral("gvfs")));
    for (const QString &mount : gvfs.entryList({QStringLiteral("mtp:*")}, QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QDir device(gvfs.filePath(mount));
        for (const QString &storage : device.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            storages << device.filePath(storage);
        }
    }
#endif
    return storages;
}

QString mtpDeviceLabel(const QString &storagePath)
{
    // ".../mtp:host=Amazon_Kindle_G000XXXX/Internal Storage" → "Amazon Kindle"
    QString host = QFileInfo(QFileInfo(storagePath).path()).fileName();
    host = host.mid(host.indexOf(QLatin1Char('=')) + 1);
    QStringList parts = host.split(QLatin1Char('_'), Qt::SkipEmptyParts);
    if (parts.size() > 2) {
        parts.removeLast();  // serial number
    }
    return parts.join(QLatin1Char(' '));
}

QByteArray exthValue(const QByteArray &file, quint32 wanted)
{
    // PalmDB → record 0 → MOBI header → EXTH records.
    if (file.size() < 86) {
        return {};
    }
    const auto u32 = [&](qsizetype at) -> quint32 {
        return at + 4 <= file.size() ? qFromBigEndian<quint32>(file.constData() + at) : 0;
    };
    const quint32 record0 = u32(78);
    if (record0 + 24 > quint32(file.size()) || file.mid(record0 + 16, 4) != "MOBI") {
        return {};
    }
    const quint32 mobiLength = u32(record0 + 20);
    const quint32 flags = u32(record0 + 128);
    if (!(flags & 0x40)) {
        return {};
    }
    qsizetype at = record0 + 16 + mobiLength;
    if (file.mid(at, 4) != "EXTH") {
        return {};
    }
    const quint32 count = u32(at + 8);
    at += 12;
    for (quint32 i = 0; i < count && at + 8 <= file.size(); ++i) {
        const quint32 type = u32(at);
        const quint32 length = u32(at + 4);
        if (length < 8) {
            break;
        }
        if (type == wanted) {
            return file.mid(at + 8, length - 8);
        }
        at += length;
    }
    return {};
}

} // namespace

QString kindName(const QString &kind)
{
    if (kind == QStringLiteral("kindle")) return QStringLiteral("Kindle");
    if (kind == QStringLiteral("kobo")) return QStringLiteral("Kobo");
    if (kind == QStringLiteral("pocketbook")) return QStringLiteral("PocketBook");
    if (kind == QStringLiteral("nook")) return QStringLiteral("Nook");
    if (kind == QStringLiteral("sony")) return QStringLiteral("Sony Reader");
    if (kind == QStringLiteral("android")) return QStringLiteral("Android");
    return QStringLiteral("Device");
}

namespace {

// Where books go and which formats a device of `kind` reads (folders looked up under its root).
void applyKind(ReaderDevice &device, const QString &kind)
{
    const QString &root = device.rootPath;
    device.kind = kind;
    if (kind == QStringLiteral("kindle")) {
        device.booksPath = QDir(root).filePath(QStringLiteral("documents"));
        // USB Kindles read their own formats; EPUB only through Amazon's e-mail service.
        device.formats = {QStringLiteral("azw3"), QStringLiteral("mobi"), QStringLiteral("pdf"), QStringLiteral("txt")};
        device.convertTo = QStringLiteral("azw3");
    } else if (kind == QStringLiteral("kobo")) {
        device.booksPath = root;
        device.formats = {QStringLiteral("epub"), QStringLiteral("pdf"), QStringLiteral("mobi"), QStringLiteral("rtf"),
                          QStringLiteral("txt")};
        // Kobo's own reader is faster and keeps statistics/progress with KEPUB: EPUB and FB2 go as .kepub.epub.
        device.convertTo = QStringLiteral("kepub");
    } else if (kind == QStringLiteral("pocketbook")) {
        device.booksPath = firstFolder(root, {QStringLiteral("Books"), QStringLiteral("books")}, QString());
        // PocketBook reads FB2 natively.
        device.formats = {QStringLiteral("fb2"), QStringLiteral("epub"), QStringLiteral("pdf"), QStringLiteral("djvu"),
                          QStringLiteral("mobi"), QStringLiteral("azw3"), QStringLiteral("docx"), QStringLiteral("doc"),
                          QStringLiteral("rtf"), QStringLiteral("chm"), QStringLiteral("txt")};
        device.convertTo = QStringLiteral("epub");
    } else if (kind == QStringLiteral("nook")) {
        device.booksPath = firstFolder(root, {QStringLiteral("my documents"), QStringLiteral("My Files"),
                                              QStringLiteral("NOOK/My Books"), QStringLiteral("NOOK/My Files")},
                                       QStringLiteral("NOOK"));
        device.formats = {QStringLiteral("epub"), QStringLiteral("pdf")};
        device.convertTo = QStringLiteral("epub");
    } else if (kind == QStringLiteral("sony")) {
        device.booksPath = firstFolder(root, {QStringLiteral("Sony_Reader/media/books"), QStringLiteral("database/media/books")},
                                       QString());
        device.formats = {QStringLiteral("epub"), QStringLiteral("pdf"), QStringLiteral("rtf"), QStringLiteral("txt")};
        device.convertTo = QStringLiteral("epub");
    } else if (kind == QStringLiteral("android")) {
        // Phones and Android readers (Onyx Boox, ...): reading apps such as FBReader, Moon+,
        // ReadEra or the Boox reader open FB2 and DjVu too.
        device.booksPath = firstFolder(root, {QStringLiteral("Books"), QStringLiteral("eBooks"), QStringLiteral("Documents")},
                                       QStringLiteral("Books"));
        device.formats = {QStringLiteral("epub"), QStringLiteral("fb2"), QStringLiteral("pdf"), QStringLiteral("djvu"),
                          QStringLiteral("mobi"), QStringLiteral("azw3"), QStringLiteral("docx"), QStringLiteral("rtf"),
                          QStringLiteral("doc"), QStringLiteral("chm"), QStringLiteral("txt")};
        device.convertTo = QStringLiteral("epub");
    } else {
        device.kind = QStringLiteral("generic");
        device.booksPath = root;
        device.formats = {};  // anything: the original file
        device.convertTo = {};
    }
}

} // namespace

ReaderDevice identify(const QString &rootPath, const QString &volumeName)
{
    ReaderDevice device;
    device.rootPath = QDir::cleanPath(rootPath);
    const QString &root = device.rootPath;
    QString kind;
    if (hasDir(root, QStringLiteral("documents")) && hasDir(root, QStringLiteral("system"))
        && !hasDir(root, QStringLiteral(".kobo"))) {
        kind = QStringLiteral("kindle");
    } else if (hasDir(root, QStringLiteral(".kobo"))) {
        kind = QStringLiteral("kobo");
    } else if (hasDir(root, QStringLiteral("system/config")) || hasDir(root, QStringLiteral("system/profiles"))
               || hasFile(root, QStringLiteral("system/explorer-3/explorer-3.db"))) {
        kind = QStringLiteral("pocketbook");
    } else if (hasDir(root, QStringLiteral("NOOK")) || hasDir(root, QStringLiteral("my documents"))) {
        kind = QStringLiteral("nook");
    } else if (hasDir(root, QStringLiteral("database/media/books")) || hasDir(root, QStringLiteral("Sony_Reader/media/books"))) {
        kind = QStringLiteral("sony");
    } else if (hasDir(root, QStringLiteral("Android")) || hasDir(root, QStringLiteral("Download"))) {
        kind = QStringLiteral("android");
    } else {
        kind = QStringLiteral("generic");
    }
    applyKind(device, kind);
    const QString label = volumeName.isEmpty() ? QFileInfo(root).fileName() : volumeName;
    device.name = device.kind == QStringLiteral("generic")
        ? label
        : (label.isEmpty() ? kindName(device.kind) : QStringLiteral("%1 (%2)").arg(kindName(device.kind), label));
    const QStorageInfo storage(root);
    if (storage.isValid()) {
        device.bytesFree = storage.bytesAvailable();
        device.bytesTotal = storage.bytesTotal();
    }
    return device;
}

// ---------------------------------------------------------------------------------------------
// USB detection (calibre-style: vendor/product ids)

namespace {

struct UsbId {
    quint16 vendor;
    quint16 product;  // 0 = any product of the vendor
    const char *kind;
    const char *brand;
};

// From calibre's device drivers (kindle/, kobo/, eb600/, nook/, prs505/, prst1/, misc.py,
// android/driver.py). Product-specific rows come first and win over vendor-wide ones.
const UsbId usbIds[] = {
    // Amazon: the Kindle Fire is an Android tablet.
    {0x1949, 0x0006, "android", "Amazon"},
    {0x1949, 0, "kindle", "Amazon"},
    // Kobo (and the Tolinos Kobo makes now, which share its ids). Kobo Arc is an Android tablet.
    {0x2237, 0x2208, "android", "Kobo"},
    {0x2237, 0x5237, "kobo", "Tolino"},
    {0x2237, 0x5238, "kobo", "Tolino"},
    {0x2237, 0x5239, "kobo", "Tolino"},
    {0x2237, 0, "kobo", "Kobo"},
    // Tolino (Netronix-made) and the Netronix-made PocketBook 360.
    {0x1f85, 0x6033, "kobo", "Tolino"},
    {0x1f85, 0x6052, "kobo", "Tolino"},
    {0x1f85, 0x6053, "kobo", "Tolino"},
    {0x1f85, 0x8000, "kobo", "Tolino"},
    {0x1f85, 0x1688, "pocketbook", "PocketBook"},
    {0x4173, 0, "kobo", "Tolino"},
    // PocketBook.
    {0xfffe, 0x0001, "pocketbook", "PocketBook"},
    {0x0525, 0xa4a5, "pocketbook", "PocketBook"},
    {0x0489, 0xe107, "pocketbook", "PocketBook"},
    {0x0489, 0xcff1, "pocketbook", "PocketBook"},
    {0x18d1, 0xa004, "pocketbook", "PocketBook"},
    {0x18d1, 0x0001, "pocketbook", "PocketBook"},
    // Barnes & Noble Nook.
    {0x2080, 0, "nook", "Barnes & Noble"},
    // Sony Reader (Sony Corp. makes much else, so products only).
    {0x054c, 0x031e, "sony", "Sony"},
    {0x054c, 0x05c2, "sony", "Sony"},
    {0x054c, 0x0854, "sony", "Sony"},
    // Android phones and tablets (only when they offer MTP/PTP).
    {0x18d1, 0, "android", "Google"},
    {0x04e8, 0, "android", "Samsung"},
    {0x2717, 0, "android", "Xiaomi"},
    {0x12d1, 0, "android", "Huawei"},
    {0x2a70, 0, "android", "OnePlus"},
    {0x22b8, 0, "android", "Motorola"},
    {0x1004, 0, "android", "LG"},
    {0x0fce, 0, "android", "Sony"},
    {0x0bb4, 0, "android", "HTC"},
    {0x17ef, 0, "android", "Lenovo"},
    {0x22d9, 0, "android", "OPPO"},
    {0x2d95, 0, "android", "vivo"},
    {0x0b05, 0, "android", "ASUS"},
    {0x19d2, 0, "android", "ZTE"},
    {0x2e04, 0, "android", "Nokia"},
    {0x1bbb, 0, "android", "Alcatel"},
    {0x2a45, 0, "android", "Meizu"},
    {0x05c6, 0, "android", "Qualcomm"},
};

QString readSysfs(const QString &folder, const char *name)
{
    QFile file(QDir(folder).filePath(QLatin1String(name)));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QString::fromUtf8(file.read(4096)).trimmed();
}

// Mount sources ("/dev/sdb1") → mount points, from a /proc/self/mounts style file.
QMultiHash<QString, QString> readMounts(const QString &mountsFile)
{
    QMultiHash<QString, QString> mounts;
    QFile file(mountsFile);
    if (!file.open(QIODevice::ReadOnly)) {
        return mounts;
    }
    // Octal escapes (\040 for a space) in the fields.
    const auto unescape = [](const QByteArray &field) {
        QByteArray out;
        for (qsizetype i = 0; i < field.size(); ++i) {
            if (field[i] == '\\' && i + 3 < field.size()) {
                bool ok = false;
                const int code = field.mid(i + 1, 3).toInt(&ok, 8);
                if (ok) {
                    out += char(code);
                    i += 3;
                    continue;
                }
            }
            out += field[i];
        }
        return QString::fromUtf8(out);
    };
    for (const QByteArray &line : file.readAll().split('\n')) {
        const QList<QByteArray> fields = line.split(' ');
        if (fields.size() < 2 || !fields[0].startsWith("/dev/")) {
            continue;
        }
        QString source = unescape(fields[0]);
        const QString resolved = QFileInfo(source).canonicalFilePath();  // /dev/disk/by-… links
        mounts.insert(source, unescape(fields[1]));
        if (!resolved.isEmpty() && resolved != source) {
            mounts.insert(resolved, unescape(fields[1]));
        }
    }
    return mounts;
}

QString displayName(const QString &manufacturer, const QString &product, const QString &brand, const QString &kind)
{
    const QString maker = manufacturer.isEmpty() ? brand : manufacturer;
    if (product.isEmpty()) {
        return maker.isEmpty() ? kindName(kind) : maker + QLatin1Char(' ') + kindName(kind);
    }
    const QString firstWord = maker.section(QLatin1Char(' '), 0, 0);
    if (maker.isEmpty() || product.contains(firstWord, Qt::CaseInsensitive)) {
        return product;
    }
    // "Amazon Kindle", not "Amazon.com Inc. Kindle".
    QString shortMaker = firstWord;
    shortMaker.remove(QRegularExpression(QStringLiteral("[.,]+(com|inc|ltd|co)?$"), QRegularExpression::CaseInsensitiveOption));
    return shortMaker.isEmpty() ? product : shortMaker + QLatin1Char(' ') + product;
}

} // namespace

QString usbKind(quint16 vendorId, quint16 productId, const QString &manufacturer, const QString &product,
                bool massStorage, bool mtp, QString *brand)
{
    if (!massStorage && !mtp) {
        return {};  // keyboards, cameras, hubs, phones in charge-only mode
    }
    const QString text = manufacturer + QLatin1Char(' ') + product;
    const auto has = [&](const char *word) { return text.contains(QLatin1String(word), Qt::CaseInsensitive); };
    const auto result = [&](const char *kind, const char *maker) {
        if (brand) {
            *brand = QString::fromLatin1(maker);
        }
        return QString::fromLatin1(kind);
    };
    // Descriptor strings first: they name devices that share ids with others.
    if (has("onyx") || has("boox")) return result("android", "Onyx Boox");
    if (has("tolino")) return result("kobo", "Tolino");
    if (vendorId == 0x1949 && (has("fire") || has("android"))) return result("android", "Amazon");
    for (const UsbId &id : usbIds) {
        if (id.vendor != vendorId || (id.product != 0 && id.product != productId)) {
            continue;
        }
        // Phone makers also make flash drives and SSDs: they count only over MTP/PTP.
        if (id.product == 0 && qstrcmp(id.kind, "android") == 0 && !mtp) {
            continue;
        }
        return result(id.kind, id.brand);
    }
    if (has("kindle")) return result("kindle", "Amazon");
    if (has("kobo")) return result("kobo", "Kobo");
    if (has("pocketbook")) return result("pocketbook", "PocketBook");
    if (has("nook")) return result("nook", "Barnes & Noble");
    return {};
}

QList<UsbReader> usbReadersAt(const QString &sysfsRoot, const QString &mountsFile, const QString &gvfsFolder)
{
    QList<UsbReader> readers;
    const QDir root(sysfsRoot);
    const QDir usbDevices(root.filePath(QStringLiteral("bus/usb/devices")));
    const QMultiHash<QString, QString> mounts = readMounts(mountsFile);
    const QStringList gvfsMounts = gvfsFolder.isEmpty()
        ? QStringList()
        : QDir(gvfsFolder).entryList({QStringLiteral("mtp:*")}, QDir::Dirs | QDir::NoDotAndDotDot);

    // Block devices with the real sysfs folder of each ("/sys/devices/…/1-2/1-2:1.0/host6/…/block/sdb").
    struct Disk {
        QString name;
        QString realPath;
        QString folder;
    };
    QList<Disk> disks;
    const QDir block(root.filePath(QStringLiteral("block")));
    for (const QString &name : block.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        const QString folder = block.filePath(name);
        const QString real = QFileInfo(folder).canonicalFilePath();
        if (!real.isEmpty()) {
            disks.append({name, real, folder});
        }
    }

    for (const QString &entry : usbDevices.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name)) {
        if (entry.contains(QLatin1Char(':')) || entry.startsWith(QStringLiteral("usb"))) {
            continue;  // interfaces and root hubs
        }
        const QString folder = usbDevices.filePath(entry);
        bool vendorOk = false;
        bool productOk = false;
        const QString vendorText = readSysfs(folder, "idVendor").toLower();
        const QString productText = readSysfs(folder, "idProduct").toLower();
        const quint16 vendorId = vendorText.toUShort(&vendorOk, 16);
        const quint16 productId = productText.toUShort(&productOk, 16);
        if (!vendorOk || !productOk || readSysfs(folder, "bDeviceClass") == QStringLiteral("09")) {
            continue;
        }
        const QString realFolder = QFileInfo(folder).canonicalFilePath();

        // Interfaces: mass storage (08), still image/PTP/MTP (06), or vendor-specific "MTP".
        bool massStorage = false;
        bool mtp = false;
        const QDir device(folder);
        for (const QString &interfaceName : device.entryList({entry + QStringLiteral(":*")}, QDir::Dirs | QDir::NoDotAndDotDot)) {
            const QString interfaceFolder = device.filePath(interfaceName);
            const QString interfaceClass = readSysfs(interfaceFolder, "bInterfaceClass").toLower();
            if (interfaceClass == QStringLiteral("08")) {
                massStorage = true;
            } else if (interfaceClass == QStringLiteral("06")
                       || (interfaceClass == QStringLiteral("ff")
                           && readSysfs(interfaceFolder, "interface").contains(QStringLiteral("MTP"), Qt::CaseInsensitive))) {
                mtp = true;
            }
        }

        // Disks below the device, and their partitions.
        QStringList blockDevices;
        bool anyDisk = false;
        if (!realFolder.isEmpty()) {
            for (const Disk &disk : std::as_const(disks)) {
                if (!disk.realPath.startsWith(realFolder + QLatin1Char('/'))) {
                    continue;
                }
                anyDisk = true;
                const QDir diskFolder(disk.folder);
                QStringList partitions;
                for (const QString &child : diskFolder.entryList({disk.name + QLatin1Char('*')}, QDir::Dirs | QDir::NoDotAndDotDot)) {
                    if (QFileInfo::exists(diskFolder.filePath(child + QStringLiteral("/partition")))) {
                        partitions << QStringLiteral("/dev/") + child;
                    }
                }
                if (!partitions.isEmpty()) {
                    blockDevices += partitions;
                } else if (readSysfs(disk.folder, "size").toLongLong() > 0) {
                    blockDevices << QStringLiteral("/dev/") + disk.name;  // a disk without a partition table
                }
            }
        }
        massStorage = massStorage || anyDisk;

        const QString manufacturer = readSysfs(folder, "manufacturer");
        const QString product = readSysfs(folder, "product");
        QString brand;
        const QString kind = usbKind(vendorId, productId, manufacturer, product, massStorage, mtp, &brand);
        if (kind.isEmpty()) {
            continue;
        }

        UsbReader reader;
        reader.kind = kind;
        reader.name = displayName(manufacturer, product, brand, kind);
        reader.vendorId = vendorText;
        reader.productId = productText;
        reader.serial = readSysfs(folder, "serial");
        reader.sysPath = folder;
        reader.blockDevices = blockDevices;
        reader.mtpOnly = !anyDisk;
        reader.busNumber = readSysfs(folder, "busnum").toInt();
        reader.deviceNumber = readSysfs(folder, "devnum").toInt();
        for (const QString &blockDevice : std::as_const(blockDevices)) {
            const auto it = mounts.constFind(blockDevice);
            if (it != mounts.constEnd()) {
                reader.mounted = true;
                reader.mountPoint = it.value();
                break;
            }
        }
        if (reader.mtpOnly && !reader.serial.isEmpty()) {
            // GVFS names the mount "mtp:host=<Manufacturer>_<Product>_<serial>".
            for (const QString &gvfsMount : gvfsMounts) {
                if (gvfsMount.endsWith(QLatin1Char('_') + reader.serial)
                    || (reader.serial.size() >= 6 && gvfsMount.contains(reader.serial))) {
                    reader.mounted = true;
                    reader.mountPoint = QDir(gvfsFolder).filePath(gvfsMount);
                    break;
                }
            }
        }
        readers << reader;
    }
    return readers;
}

namespace {

QString gvfsFolder()
{
#if defined(Q_OS_UNIX)
    const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    return QDir(runtime.isEmpty() ? QStringLiteral("/run/user/%1").arg(getuid()) : runtime).filePath(QStringLiteral("gvfs"));
#else
    return {};
#endif
}

} // namespace

QList<UsbReader> usbReaders()
{
#if defined(Q_OS_LINUX)
    const QString sysfs = qEnvironmentVariable("LIBKEEPER_SYSFS_ROOT", QStringLiteral("/sys"));
    return usbReadersAt(sysfs, QStringLiteral("/proc/self/mounts"), gvfsFolder());
#else
    return {};
#endif
}

QString mtpActivationRoot(const QString &gioListOutput, const UsbReader &reader)
{
    // gio mount -li lists volumes as
    //   Volume(0): Kindle
    //     ...
    //     unix-device: '/dev/bus/usb/001/005'
    //     activation_root=mtp://Amazon_Kindle_G000XXXX/
    const QString usbNode = reader.busNumber > 0
        ? QStringLiteral("/dev/bus/usb/%1/%2").arg(reader.busNumber, 3, 10, QLatin1Char('0')).arg(reader.deviceNumber, 3, 10, QLatin1Char('0'))
        : QString();
    QString byNode;
    QString bySerial;
    bool nodeMatches = false;
    QString activation;
    const auto finishVolume = [&]() {
        if (!activation.isEmpty()) {
            if (nodeMatches && byNode.isEmpty()) {
                byNode = activation;
            }
            if (!reader.serial.isEmpty() && activation.contains(reader.serial) && bySerial.isEmpty()) {
                bySerial = activation;
            }
        }
        nodeMatches = false;
        activation.clear();
    };
    static const QRegularExpression volumeLine(QStringLiteral("^\\s*Volume\\(\\d+\\):"));
    for (const QString &line : gioListOutput.split(QLatin1Char('\n'))) {
        const QString text = line.trimmed();
        if (volumeLine.match(line).hasMatch()) {
            finishVolume();
        } else if (text.startsWith(QStringLiteral("unix-device:"))) {
            if (!usbNode.isEmpty() && text.contains(usbNode)) {
                nodeMatches = true;
            }
        } else if (text.startsWith(QStringLiteral("activation_root="))) {
            const QString uri = text.mid(int(qstrlen("activation_root=")));
            if (uri.startsWith(QStringLiteral("mtp://")) || uri.startsWith(QStringLiteral("gphoto2://"))) {
                activation = uri;
            }
        }
    }
    finishVolume();
    return byNode.isEmpty() ? bySerial : byNode;
}

bool mount(const UsbReader &reader, QString *mountPoint, QString *errorMessage)
{
    const auto fail = [&](const QString &message) {
        if (errorMessage) {
            *errorMessage = message;
        }
        return false;
    };
    if (reader.mounted) {
        if (mountPoint) {
            *mountPoint = reader.mountPoint;
        }
        return true;
    }
#if defined(Q_OS_LINUX)
    struct Result {
        bool ok = false;
        QString out;
        QString error;
    };
    const auto run = [](const QString &program, const QStringList &arguments, int timeout) {
        Result result;
        QProcess process;
        process.start(program, arguments);
        if (!process.waitForStarted(5000)) {
            result.error = QStringLiteral("%1: %2").arg(program, process.errorString());
            return result;
        }
        if (!process.waitForFinished(timeout)) {
            process.kill();
            process.waitForFinished(1000);
            result.error = QStringLiteral("%1 did not finish in %2 s").arg(program).arg(timeout / 1000);
            return result;
        }
        result.out = QString::fromLocal8Bit(process.readAllStandardOutput());
        result.error = QString::fromLocal8Bit(process.readAllStandardError()).trimmed();
        result.ok = process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
        if (!result.ok && result.error.isEmpty()) {
            result.error = QStringLiteral("%1 failed").arg(program);
        }
        return result;
    };
    const bool haveUdisks = !QStandardPaths::findExecutable(QStringLiteral("udisksctl")).isEmpty();
    const bool haveGio = !QStandardPaths::findExecutable(QStringLiteral("gio")).isEmpty();

    if (!reader.mtpOnly) {
        if (reader.blockDevices.isEmpty()) {
            return fail(QStringLiteral("%1 shows no disk: unlock it or choose \"USB drive\" / \"File transfer\" on the device")
                            .arg(reader.name));
        }
        if (!haveUdisks && !haveGio) {
            return fail(QStringLiteral("Cannot mount %1: neither udisksctl (udisks2) nor gio is installed. "
                                       "Mount it in the file manager.")
                            .arg(reader.name));
        }
        QString lastError;
        for (const QString &blockDevice : reader.blockDevices) {
            Result result;
            if (haveUdisks) {
                result = run(QStringLiteral("udisksctl"),
                             {QStringLiteral("mount"), QStringLiteral("-b"), blockDevice, QStringLiteral("--no-user-interaction")},
                             30000);
            } else {
                result = run(QStringLiteral("gio"), {QStringLiteral("mount"), QStringLiteral("-d"), blockDevice}, 30000);
            }
            if (!result.ok) {
                lastError = result.error;
                continue;
            }
            // "Mounted /dev/sdb1 at /media/user/Kindle" (older udisks add a final '.').
            static const QRegularExpression mounted(QStringLiteral("Mounted \\S+ at (.+)$"),
                                                    QRegularExpression::MultilineOption);
            QString where;
            const QRegularExpressionMatch match = mounted.match(result.out.trimmed());
            if (match.hasMatch()) {
                where = match.captured(1).trimmed();
                if (where.endsWith(QLatin1Char('.')) && !QFileInfo(where).isDir()) {
                    where.chop(1);
                }
            } else {
                const QMultiHash<QString, QString> mounts = readMounts(QStringLiteral("/proc/self/mounts"));
                where = mounts.value(blockDevice);
            }
            if (mountPoint) {
                *mountPoint = where;
            }
            return true;
        }
        return fail(lastError.isEmpty() ? QStringLiteral("Cannot mount %1").arg(reader.name) : lastError);
    }

    // MTP: GVFS mounts it, like the file manager does.
    if (!haveGio) {
        return fail(QStringLiteral("Cannot open %1 over MTP: gio (GVFS) is not installed. "
                                   "Install gvfs-backends (gvfs-mtp) or set the device to USB drive mode.")
                        .arg(reader.name));
    }
    const Result list = run(QStringLiteral("gio"), {QStringLiteral("mount"), QStringLiteral("-li")}, 15000);
    if (!list.ok) {
        return fail(list.error);
    }
    const QString uri = mtpActivationRoot(list.out, reader);
    if (uri.isEmpty()) {
        return fail(QStringLiteral("GVFS does not offer %1 over MTP. Unlock the device and choose \"File transfer\" "
                                   "in its USB notification; check that gvfs-mtp is installed.")
                        .arg(reader.name));
    }
    const Result mounted = run(QStringLiteral("gio"), {QStringLiteral("mount"), uri}, 60000);
    if (!mounted.ok && !mounted.error.contains(QStringLiteral("already mounted"), Qt::CaseInsensitive)) {
        return fail(mounted.error);
    }
    if (mountPoint) {
        // mtp://Amazon_Kindle_G000XXXX/ → <gvfs>/mtp:host=Amazon_Kindle_G000XXXX
        QString host = uri.mid(uri.indexOf(QStringLiteral("://")) + 3);
        host = host.left(host.indexOf(QLatin1Char('/')) < 0 ? host.size() : host.indexOf(QLatin1Char('/')));
        const QString scheme = uri.left(uri.indexOf(QLatin1Char(':')));
        *mountPoint = QDir(gvfsFolder()).filePath(QStringLiteral("%1:host=%2").arg(scheme, host));
    }
    return true;
#else
    Q_UNUSED(mountPoint);
    return fail(QStringLiteral("Mounting devices is not supported on this system yet"));
#endif
}

namespace {

// A mounted volume that belongs to a known USB reader: its name from the device's own
// descriptor ("Kindle Paperwhite"), and the vendor's kind when the folders say nothing.
void enrich(ReaderDevice &device, const UsbReader &usb, const QString &volumeName)
{
    if (device.kind == QStringLiteral("generic") && usb.kind != QStringLiteral("generic")) {
        applyKind(device, usb.kind);
    }
    const QString label = volumeName.isEmpty() ? QFileInfo(device.rootPath).fileName() : volumeName;
    device.name = label.isEmpty() || usb.name.contains(label, Qt::CaseInsensitive)
        ? usb.name
        : QStringLiteral("%1 (%2)").arg(usb.name, label);
}

} // namespace

QList<ReaderDevice> detect(const QStringList &excludedFolders)
{
    QList<ReaderDevice> devices;
    const QList<UsbReader> usbList = usbReaders();
    const auto excluded = [&](const QString &root) {
        for (const QString &folder : excludedFolders) {
            if (!folder.isEmpty() && isUnder(root, folder)) {
                return true;
            }
        }
        return false;
    };
    for (const QStorageInfo &volume : QStorageInfo::mountedVolumes()) {
        if (!volume.isValid() || !volume.isReady() || volume.isReadOnly() || volume.isRoot()) {
            continue;
        }
        const QString root = QDir::cleanPath(volume.rootPath());
        if (excluded(root)) {
            continue;
        }
        const bool removable = isRemovableMount(volume);
        ReaderDevice device = identify(root, volume.displayName());
        // The USB device the volume lives on, when it is a known e-reader or phone.
        const UsbReader *usb = nullptr;
        const QString blockDevice = QFileInfo(QString::fromLocal8Bit(volume.device())).canonicalFilePath();
        for (const UsbReader &reader : std::as_const(usbList)) {
            if (reader.blockDevices.contains(QString::fromLocal8Bit(volume.device()))
                || (!blockDevice.isEmpty() && reader.blockDevices.contains(blockDevice))) {
                usb = &reader;
                break;
            }
        }
        if (usb) {
            enrich(device, *usb, volume.displayName());
        }
        // Fixed disks are listed only when they look like an e-reader (e.g. a Kindle mounted by hand).
        if (!removable && !usb && device.kind == QStringLiteral("generic")) {
            continue;
        }
        if (!removable && !usb && device.kind == QStringLiteral("android")) {
            continue;  // "Download"/"Android" folders on a data disk are not a phone
        }
        devices << device;
    }
    for (const QString &storage : mtpStorages()) {
        if (excluded(storage)) {
            continue;
        }
        ReaderDevice device = identify(storage, mtpDeviceLabel(storage));
        device.mtp = true;
        // GVFS names the mount "mtp:host=<Manufacturer>_<Product>_<serial>".
        const QString host = QFileInfo(QFileInfo(storage).path()).fileName();
        const UsbReader *usb = nullptr;
        for (const UsbReader &reader : std::as_const(usbList)) {
            if (reader.mtpOnly && !reader.serial.isEmpty()
                && (host.endsWith(QLatin1Char('_') + reader.serial) || (reader.serial.size() >= 6 && host.contains(reader.serial)))) {
                usb = &reader;
                break;
            }
        }
        if (usb && device.kind == QStringLiteral("generic") && usb->kind != QStringLiteral("android")) {
            // A Kindle or another reader over MTP without its usual folders at the storage root.
            applyKind(device, usb->kind);
            device.name = QStringLiteral("%1 — %2").arg(usb->name, QFileInfo(storage).fileName());
        } else if (device.kind == QStringLiteral("generic")) {
            // An MTP storage without a known layout: a phone or tablet with its own folders.
            device.kind = QStringLiteral("android");
            device.booksPath = firstFolder(storage, {QStringLiteral("Books"), QStringLiteral("eBooks"),
                                                     QStringLiteral("Documents")},
                                           QStringLiteral("Books"));
            device.formats = {QStringLiteral("epub"), QStringLiteral("fb2"), QStringLiteral("pdf"), QStringLiteral("djvu"),
                              QStringLiteral("mobi"), QStringLiteral("azw3"), QStringLiteral("txt")};
            device.convertTo = QStringLiteral("epub");
            device.name = QStringLiteral("%1 (%2)").arg(usb ? usb->name : mtpDeviceLabel(storage), QFileInfo(storage).fileName());
        } else {
            device.name = QStringLiteral("%1 — %2").arg(device.name, QFileInfo(storage).fileName());
        }
        devices << device;
    }
    return devices;
}

bool eject(const ReaderDevice &device, QString *errorMessage)
{
    const auto run = [&](const QString &program, const QStringList &arguments) {
        QProcess process;
        process.start(program, arguments);
        if (!process.waitForFinished(30000)) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("%1: %2").arg(program, process.errorString());
            }
            return false;
        }
        if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
            if (errorMessage) {
                *errorMessage = QString::fromLocal8Bit(process.readAllStandardError()).trimmed();
                if (errorMessage->isEmpty()) {
                    *errorMessage = QStringLiteral("%1 failed").arg(program);
                }
            }
            return false;
        }
        return true;
    };
#if defined(Q_OS_WIN)
    const QString drive = device.rootPath.left(2);  // "E:"
    return run(QStringLiteral("powershell"),
               {QStringLiteral("-NoProfile"), QStringLiteral("-Command"),
                QStringLiteral("(New-Object -ComObject Shell.Application).Namespace(17).ParseName('%1').InvokeVerb('Eject')")
                    .arg(drive)});
#elif defined(Q_OS_MACOS)
    return run(QStringLiteral("diskutil"), {QStringLiteral("eject"), device.rootPath});
#else
    if (device.mtp) {
        const QString mount = QFileInfo(device.rootPath).path();  // the mtp:host=… folder
        const QString name = QFileInfo(mount).fileName();
        return run(QStringLiteral("gio"), {QStringLiteral("mount"), QStringLiteral("-u"),
                                           QStringLiteral("mtp://") + name.mid(name.indexOf(QLatin1Char('=')) + 1) + QLatin1Char('/')});
    }
    const QString blockDevice = QString::fromLocal8Bit(QStorageInfo(device.rootPath).device());
    // gio unmounts like the file manager does (and powers the drive off with -e).
    if (!QStandardPaths::findExecutable(QStringLiteral("gio")).isEmpty()) {
        return run(QStringLiteral("gio"), {QStringLiteral("mount"), QStringLiteral("-e"), device.rootPath});
    }
    if (!run(QStringLiteral("udisksctl"), {QStringLiteral("unmount"), QStringLiteral("-b"), blockDevice})) {
        return false;
    }
    QString ignored;
    QString *saved = errorMessage;
    errorMessage = &ignored;
    run(QStringLiteral("udisksctl"), {QStringLiteral("power-off"), QStringLiteral("-b"), blockDevice});
    errorMessage = saved;
    return true;
#endif
}

QString deviceFileName(const BookRecord &book, const QString &extension, bool byAuthor)
{
    static const QRegularExpression unsafe(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]"));
    const auto clean = [](QString text, int maxLength) {
        text.replace(QChar(0x1f), QLatin1Char(' '));
        text.replace(unsafe, QStringLiteral("_"));
        text = text.simplified();
        while (text.endsWith(QLatin1Char('.')) || text.endsWith(QLatin1Char(' '))) {
            text.chop(1);
        }
        return text.left(maxLength).trimmed();
    };
    const QString author = clean(book.authors.isEmpty() ? book.author : book.authors.first(), 60);
    QString title = clean(book.title, 100);
    if (title.isEmpty()) {
        title = QStringLiteral("book");
    }
    if (book.seriesNumber > 0 && !book.series.isEmpty()) {
        title = QStringLiteral("%1 %2 - %3").arg(clean(book.series, 40)).arg(book.seriesNumber).arg(title);
    }
    QString name;
    if (author.isEmpty()) {
        name = title;
    } else if (byAuthor) {
        name = author + QLatin1Char('/') + title;
    } else {
        name = author + QStringLiteral(" - ") + title;
    }
    return name + QLatin1Char('.') + extension;
}

QStringList sideFiles(const QString &bookPath)
{
    // Reading position, notes and page maps the Kindle (and KOReader) keep next to a book.
    QStringList result;
    const QFileInfo info(bookPath);
    const QString base = QDir(info.path()).filePath(info.completeBaseName());
    for (const char *ending : {".mbp", ".mbp1", ".mbs", ".tan", ".pdr", ".ea", ".apnx", ".phl", ".han", ".sdr"}) {
        const QString path = base + QLatin1String(ending);
        if (QFileInfo::exists(path)) {
            result << path;
        }
    }
    if (QFileInfo(bookPath + QStringLiteral(".sdr")).exists()) {
        result << bookPath + QStringLiteral(".sdr");
    }
    return result;
}

QStringList filesOnDevice(const ReaderDevice &device, int limit)
{
    QStringList files;
    if (!QFileInfo(device.booksPath).isDir()) {
        return files;
    }
    const QDir base(device.booksPath);
    QDirIterator it(device.booksPath, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    static const QStringList side{QStringLiteral("mbp"), QStringLiteral("mbp1"), QStringLiteral("mbs"),
                                  QStringLiteral("tan"), QStringLiteral("pdr"), QStringLiteral("ea"),
                                  QStringLiteral("apnx"), QStringLiteral("phl"), QStringLiteral("han"),
                                  QStringLiteral("calibre"), QStringLiteral("lua"), QStringLiteral("jpg")};
    while (it.hasNext() && files.size() < limit) {
        const QString path = it.next();
        const QString relative = base.relativeFilePath(path);
        if (relative.contains(QStringLiteral(".sdr/")) || relative.startsWith(QLatin1Char('.'))
            || relative.contains(QStringLiteral("/.")) || side.contains(QFileInfo(path).suffix().toLower())) {
            continue;
        }
        files << relative;
    }
    return files;
}

bool writeKindleThumbnail(const ReaderDevice &device, const QString &bookFileOnDevice, const QByteArray &coverImage,
                          QString *errorMessage)
{
    if (device.kind != QStringLiteral("kindle") || coverImage.isEmpty()) {
        return false;
    }
    QFile file(bookFileOnDevice);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray head = file.read(64 * 1024);  // record 0 with the EXTH header
    QByteArray asin = exthValue(head, 113);
    if (asin.isEmpty()) {
        asin = exthValue(head, 504);
    }
    QByteArray type = exthValue(head, 501);
    if (asin.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("no ASIN in the book");
        }
        return false;
    }
    if (type.isEmpty()) {
        type = "EBOK";
    }
    QImage image;
    if (!image.loadFromData(coverImage)) {
        return false;
    }
    image = image.scaledToHeight(500, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
    const QString folder = QDir(device.rootPath).filePath(QStringLiteral("system/thumbnails"));
    if (!QDir().mkpath(folder)) {
        return false;
    }
    const QString path = QDir(folder).filePath(QStringLiteral("thumbnail_%1_%2_portrait.jpg")
                                                   .arg(QString::fromLatin1(asin), QString::fromLatin1(type)));
    return image.save(path, "JPEG", 90);
}

bool writeKindlePageNumbers(const ReaderDevice &device, const QString &bookFileOnDevice)
{
    static const QStringList formats{QStringLiteral("azw3"), QStringLiteral("azw"), QStringLiteral("mobi"), QStringLiteral("prc")};
    const QFileInfo book(bookFileOnDevice);
    if (device.kind != QStringLiteral("kindle") || !formats.contains(book.suffix().toLower())) {
        return false;
    }
    bool sidecar = false;
    QDirIterator folders(book.path(), QDir::Dirs | QDir::NoDotAndDotDot);
    while (folders.hasNext() && !sidecar) {
        sidecar = folders.next().endsWith(QStringLiteral(".sdr"), Qt::CaseInsensitive);
    }
    const QString path = Apnx::sidecarPath(bookFileOnDevice, sidecar);
    if (QFileInfo::exists(path)) {
        return false;
    }
    QFile file(bookFileOnDevice);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray apnx = Apnx::build(file.readAll());
    if (apnx.isEmpty() || !QDir().mkpath(QFileInfo(path).path())) {
        return false;
    }
    QFile out(path);
    return out.open(QIODevice::WriteOnly) && out.write(apnx) == apnx.size();
}

} // namespace ReaderDevices
