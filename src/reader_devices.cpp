#include "reader_devices.h"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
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

ReaderDevice identify(const QString &rootPath, const QString &volumeName)
{
    ReaderDevice device;
    device.rootPath = QDir::cleanPath(rootPath);
    const QString &root = device.rootPath;
    if (hasDir(root, QStringLiteral("documents")) && hasDir(root, QStringLiteral("system"))
        && !hasDir(root, QStringLiteral(".kobo"))) {
        device.kind = QStringLiteral("kindle");
        device.booksPath = QDir(root).filePath(QStringLiteral("documents"));
        // USB Kindles read their own formats; EPUB only through Amazon's e-mail service.
        device.formats = {QStringLiteral("azw3"), QStringLiteral("mobi"), QStringLiteral("pdf"), QStringLiteral("txt")};
        device.convertTo = QStringLiteral("azw3");
    } else if (hasDir(root, QStringLiteral(".kobo"))) {
        device.kind = QStringLiteral("kobo");
        device.booksPath = root;
        device.formats = {QStringLiteral("epub"), QStringLiteral("pdf"), QStringLiteral("mobi"), QStringLiteral("rtf"),
                          QStringLiteral("txt")};
        device.convertTo = QStringLiteral("epub");
    } else if (hasDir(root, QStringLiteral("system/config")) || hasDir(root, QStringLiteral("system/profiles"))
               || hasFile(root, QStringLiteral("system/explorer-3/explorer-3.db"))) {
        device.kind = QStringLiteral("pocketbook");
        device.booksPath = firstFolder(root, {QStringLiteral("Books"), QStringLiteral("books")}, QString());
        // PocketBook reads FB2 natively.
        device.formats = {QStringLiteral("fb2"), QStringLiteral("epub"), QStringLiteral("pdf"), QStringLiteral("djvu"),
                          QStringLiteral("mobi"), QStringLiteral("azw3"), QStringLiteral("docx"), QStringLiteral("doc"),
                          QStringLiteral("rtf"), QStringLiteral("chm"), QStringLiteral("txt")};
        device.convertTo = QStringLiteral("epub");
    } else if (hasDir(root, QStringLiteral("NOOK")) || hasDir(root, QStringLiteral("my documents"))) {
        device.kind = QStringLiteral("nook");
        device.booksPath = firstFolder(root, {QStringLiteral("my documents"), QStringLiteral("My Files"),
                                              QStringLiteral("NOOK/My Books"), QStringLiteral("NOOK/My Files")},
                                       QStringLiteral("NOOK"));
        device.formats = {QStringLiteral("epub"), QStringLiteral("pdf")};
        device.convertTo = QStringLiteral("epub");
    } else if (hasDir(root, QStringLiteral("database/media/books")) || hasDir(root, QStringLiteral("Sony_Reader/media/books"))) {
        device.kind = QStringLiteral("sony");
        device.booksPath = firstFolder(root, {QStringLiteral("Sony_Reader/media/books"), QStringLiteral("database/media/books")},
                                       QString());
        device.formats = {QStringLiteral("epub"), QStringLiteral("pdf"), QStringLiteral("rtf"), QStringLiteral("txt")};
        device.convertTo = QStringLiteral("epub");
    } else if (hasDir(root, QStringLiteral("Android")) || hasDir(root, QStringLiteral("Download"))) {
        // Phones and Android readers (Onyx Boox, …): reading apps such as FBReader, Moon+,
        // ReadEra or the Boox reader open FB2 and DjVu too.
        device.kind = QStringLiteral("android");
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

QList<ReaderDevice> detect(const QStringList &excludedFolders)
{
    QList<ReaderDevice> devices;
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
        // Fixed disks are listed only when they look like an e-reader (e.g. a Kindle mounted by hand).
        if (!removable && device.kind == QStringLiteral("generic")) {
            continue;
        }
        if (!removable && device.kind == QStringLiteral("android")) {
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
        if (device.kind == QStringLiteral("generic")) {
            // An MTP storage without a known layout: a phone or tablet with its own folders.
            device.kind = QStringLiteral("android");
            device.booksPath = firstFolder(storage, {QStringLiteral("Books"), QStringLiteral("eBooks"),
                                                     QStringLiteral("Documents")},
                                           QStringLiteral("Books"));
            device.formats = {QStringLiteral("epub"), QStringLiteral("fb2"), QStringLiteral("pdf"), QStringLiteral("djvu"),
                              QStringLiteral("mobi"), QStringLiteral("azw3"), QStringLiteral("txt")};
            device.convertTo = QStringLiteral("epub");
            device.name = QStringLiteral("%1 (%2)").arg(mtpDeviceLabel(storage), QFileInfo(storage).fileName());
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

} // namespace ReaderDevices
