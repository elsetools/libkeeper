#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

#include "reader_devices.h"

namespace {

bool writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

// A fake /sys: devices under devices/pci0000:00/usb1, linked from bus/usb/devices and block.
class FakeSysfs
{
public:
    explicit FakeSysfs(const QString &root) : m_root(root) {}

    QString usbDevice(const QString &name, const QByteArray &vendor, const QByteArray &product,
                      const QByteArray &manufacturer, const QByteArray &productName, const QByteArray &serial,
                      const QByteArray &interfaceClass, const QByteArray &interfaceName = {}, int devnum = 2)
    {
        const QString folder = devicesFolder() + QLatin1Char('/') + name;
        writeFile(folder + "/idVendor", vendor + '\n');
        writeFile(folder + "/idProduct", product + '\n');
        writeFile(folder + "/bDeviceClass", "00\n");
        writeFile(folder + "/manufacturer", manufacturer + '\n');
        writeFile(folder + "/product", productName + '\n');
        if (!serial.isEmpty()) {
            writeFile(folder + "/serial", serial + '\n');
        }
        writeFile(folder + "/busnum", "1\n");
        writeFile(folder + "/devnum", QByteArray::number(devnum) + '\n');
        const QString interface = folder + QLatin1Char('/') + name + QStringLiteral(":1.0");
        writeFile(interface + "/bInterfaceClass", interfaceClass + '\n');
        if (!interfaceName.isEmpty()) {
            writeFile(interface + "/interface", interfaceName + '\n');
        }
        QDir().mkpath(m_root + "/bus/usb/devices");
        QFile::link(QStringLiteral("../../../devices/pci0000:00/usb1/") + name, m_root + "/bus/usb/devices/" + name);
        QFile::link(QStringLiteral("../../../devices/pci0000:00/usb1/%1/%1:1.0").arg(name),
                    m_root + "/bus/usb/devices/" + name + ":1.0");
        return interface;
    }

    // A SCSI disk under `parent` (a USB interface folder, or any other folder), with partitions.
    void disk(const QString &parent, const QString &name, const QStringList &partitions, qint64 size = 2048)
    {
        const QString folder = parent + "/host6/target6:0:0/6:0:0:0/block/" + name;
        writeFile(folder + "/size", QByteArray::number(size) + '\n');
        for (const QString &partition : partitions) {
            writeFile(folder + '/' + partition + "/partition", "1\n");
            writeFile(folder + '/' + partition + "/size", "2000\n");
        }
        QDir().mkpath(m_root + "/block");
        QFile::link(QStringLiteral("..") + folder.mid(m_root.size()), m_root + "/block/" + name);
    }

    QString devicesFolder() const { return m_root + "/devices/pci0000:00/usb1"; }

private:
    QString m_root;
};

} // namespace

class DevicesTest : public QObject
{
    Q_OBJECT

private slots:
    void usbKinds();
    void usbReadersFromSysfs();
    void sysfsRootFromEnvironment();
    void mtpActivationRootFromGio();
    void thisMachine();
};

void DevicesTest::usbKinds()
{
    QString brand;
    QCOMPARE(ReaderDevices::usbKind(0x1949, 0x0004, "Amazon", "Kindle", true, false, &brand), QStringLiteral("kindle"));
    QCOMPARE(brand, QStringLiteral("Amazon"));
    QCOMPARE(ReaderDevices::usbKind(0x1949, 0x0006, "Amazon", "Kindle Fire", false, true), QStringLiteral("android"));
    QCOMPARE(ReaderDevices::usbKind(0x2237, 0x4228, "Kobo", "eReader-4.38", true, false), QStringLiteral("kobo"));
    QCOMPARE(ReaderDevices::usbKind(0x2237, 0x5238, "", "", true, false, &brand), QStringLiteral("kobo"));
    QCOMPARE(brand, QStringLiteral("Tolino"));
    QCOMPARE(ReaderDevices::usbKind(0xfffe, 0x0001, "", "", true, false), QStringLiteral("pocketbook"));
    QCOMPARE(ReaderDevices::usbKind(0x2080, 0x0003, "B&N", "NOOK", true, false), QStringLiteral("nook"));
    QCOMPARE(ReaderDevices::usbKind(0x054c, 0x05c2, "Sony", "PRS-T1", true, false), QStringLiteral("sony"));
    QCOMPARE(ReaderDevices::usbKind(0x2207, 0x0006, "ONYX", "BOOX Note Air", false, true), QStringLiteral("android"));
    QCOMPARE(ReaderDevices::usbKind(0x04e8, 0x6860, "SAMSUNG", "SAMSUNG_Android", false, true), QStringLiteral("android"));
    QCOMPARE(ReaderDevices::usbKind(0x2717, 0xff40, "Xiaomi", "Redmi", false, true), QStringLiteral("android"));
    // Samsung SSD / flash drive: a phone vendor, but mass storage only.
    QVERIFY(ReaderDevices::usbKind(0x04e8, 0x4001, "Samsung", "PSSD T7", true, false).isEmpty());
    // A Sony game controller, and anything with neither storage nor MTP.
    QVERIFY(ReaderDevices::usbKind(0x054c, 0x0ce6, "Sony", "Wireless Controller", false, false).isEmpty());
    QVERIFY(ReaderDevices::usbKind(0x1949, 0x0004, "Amazon", "Kindle", false, false).isEmpty());
    // Unknown vendor with a telling name.
    QCOMPARE(ReaderDevices::usbKind(0x1234, 0x5678, "Obreey", "PocketBook 740", true, false), QStringLiteral("pocketbook"));
    QVERIFY(ReaderDevices::usbKind(0x0781, 0x5581, "SanDisk", "Ultra", true, false).isEmpty());
}

void DevicesTest::usbReadersFromSysfs()
{
#if !defined(Q_OS_UNIX)
    QSKIP("needs symbolic links");
#endif
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString root = tmp.filePath("sys");
    FakeSysfs sysfs(root);
    // Root hub: ignored.
    writeFile(sysfs.devicesFolder() + "/idVendor", "1d6b\n");
    writeFile(sysfs.devicesFolder() + "/idProduct", "0002\n");
    writeFile(sysfs.devicesFolder() + "/bDeviceClass", "09\n");
    QDir().mkpath(root + "/bus/usb/devices");
    QFile::link("../../../devices/pci0000:00/usb1", root + "/bus/usb/devices/usb1");

    const QString kindle = sysfs.usbDevice("1-1", "1949", "0004", "Amazon", "Kindle Paperwhite", "G000ABC123", "08", {}, 5);
    sysfs.disk(kindle, "sdb", {"sdb1"});
    const QString kobo = sysfs.usbDevice("1-2", "2237", "4228", "Kobo", "eReader-4.38", "N418123456", "08");
    sysfs.disk(kobo, "sdc", {});  // no partition table
    sysfs.usbDevice("1-3", "18d1", "4ee1", "Google", "Pixel 7", "2A1B3C4D5E", "ff", "MTP", 9);
    sysfs.usbDevice("1-4", "17ef", "6047", "Lenovo", "ThinkPad Compact USB Keyboard", "", "03");
    const QString ssd = sysfs.usbDevice("1-5", "04e8", "4001", "Samsung", "PSSD T7", "S6WBNJ0R", "08");
    sysfs.disk(ssd, "sdd", {"sdd1"});
    // An internal disk elsewhere.
    sysfs.disk(root + "/devices/pci0000:00/0000:00:01.0", "nvme0n1", {"nvme0n1p1", "nvme0n1p2"});

    const QString mounts = tmp.filePath("mounts");
    QVERIFY(writeFile(mounts, "/dev/nvme0n1p2 / ext4 rw 0 0\n"
                              "/dev/sdb1 /media/user/Kindle\\040PW vfat rw,nosuid 0 0\n"
                              "/dev/sdd1 /media/user/T7 exfat rw 0 0\n"));
    const QString gvfs = tmp.filePath("gvfs");
    QVERIFY(QDir().mkpath(gvfs + "/mtp:host=Google_Pixel_7_2A1B3C4D5E/Internal shared storage"));

    const QList<UsbReader> readers = ReaderDevices::usbReadersAt(root, mounts, gvfs);
    QCOMPARE(readers.size(), 3);

    const UsbReader &k = readers[0];
    QCOMPARE(k.kind, QStringLiteral("kindle"));
    QCOMPARE(k.name, QStringLiteral("Amazon Kindle Paperwhite"));
    QCOMPARE(k.vendorId, QStringLiteral("1949"));
    QCOMPARE(k.productId, QStringLiteral("0004"));
    QCOMPARE(k.serial, QStringLiteral("G000ABC123"));
    QCOMPARE(k.sysPath, root + "/bus/usb/devices/1-1");
    QCOMPARE(k.blockDevices, QStringList{"/dev/sdb1"});
    QVERIFY(!k.mtpOnly);
    QVERIFY(k.mounted);
    QCOMPARE(k.mountPoint, QStringLiteral("/media/user/Kindle PW"));
    QCOMPARE(k.busNumber, 1);
    QCOMPARE(k.deviceNumber, 5);

    const UsbReader &kb = readers[1];
    QCOMPARE(kb.kind, QStringLiteral("kobo"));
    QCOMPARE(kb.name, QStringLiteral("Kobo eReader-4.38"));
    QCOMPARE(kb.blockDevices, QStringList{"/dev/sdc"});
    QVERIFY(!kb.mtpOnly);
    QVERIFY(!kb.mounted);
    QVERIFY(kb.mountPoint.isEmpty());

    const UsbReader &phone = readers[2];
    QCOMPARE(phone.kind, QStringLiteral("android"));
    QCOMPARE(phone.name, QStringLiteral("Google Pixel 7"));
    QVERIFY(phone.blockDevices.isEmpty());
    QVERIFY(phone.mtpOnly);
    QVERIFY(phone.mounted);
    QCOMPARE(phone.mountPoint, gvfs + "/mtp:host=Google_Pixel_7_2A1B3C4D5E");

    // Without the GVFS mount the phone is connected but not mounted; mount() would be needed.
    const QList<UsbReader> unmounted = ReaderDevices::usbReadersAt(root, tmp.filePath("none"), tmp.filePath("nogvfs"));
    QCOMPARE(unmounted.size(), 3);
    for (const UsbReader &reader : unmounted) {
        QVERIFY(!reader.mounted);
    }
    // An already mounted reader "mounts" at once, without running anything.
    QString where;
    QString error;
    QVERIFY(ReaderDevices::mount(k, &where, &error));
    QCOMPARE(where, k.mountPoint);
}

void DevicesTest::sysfsRootFromEnvironment()
{
#if !defined(Q_OS_LINUX)
    QSKIP("Linux only");
#endif
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    FakeSysfs sysfs(tmp.path());
    sysfs.usbDevice("3-1", "2080", "0003", "B&N", "NOOK", "3001234567", "08");
    qputenv("LIBKEEPER_SYSFS_ROOT", tmp.path().toLocal8Bit());
    const QList<UsbReader> readers = ReaderDevices::usbReaders();
    qunsetenv("LIBKEEPER_SYSFS_ROOT");
    QCOMPARE(readers.size(), 1);
    QCOMPARE(readers.first().kind, QStringLiteral("nook"));
    QVERIFY(readers.first().mtpOnly);  // no block device in the fake tree
    QVERIFY(!readers.first().mounted);
}

void DevicesTest::mtpActivationRootFromGio()
{
    const QString output = QStringLiteral(
        "Drive(0): Samsung SSD 980\n"
        "  Type: GProxyDrive (GProxyVolumeMonitorUDisks2)\n"
        "  ids:\n"
        "   unix-device: '/dev/nvme0n1'\n"
        "Volume(0): Pixel 7\n"
        "  Type: GProxyVolume (GProxyVolumeMonitorMTP)\n"
        "  ids:\n"
        "   unix-device: '/dev/bus/usb/001/009'\n"
        "  activation_root=mtp://Google_Pixel_7_2A1B3C4D5E/\n"
        "  themed icons:  [phone]\n"
        "Volume(1): Kindle\n"
        "  Type: GProxyVolume (GProxyVolumeMonitorMTP)\n"
        "  ids:\n"
        "   unix-device: '/dev/bus/usb/002/004'\n"
        "  activation_root=mtp://Amazon_Kindle_G000XYZ987/\n");
    UsbReader phone;
    phone.busNumber = 1;
    phone.deviceNumber = 9;
    QCOMPARE(ReaderDevices::mtpActivationRoot(output, phone), QStringLiteral("mtp://Google_Pixel_7_2A1B3C4D5E/"));
    UsbReader kindle;
    kindle.serial = QStringLiteral("G000XYZ987");  // matched by serial when the bus numbers differ
    kindle.busNumber = 3;
    kindle.deviceNumber = 1;
    QCOMPARE(ReaderDevices::mtpActivationRoot(output, kindle), QStringLiteral("mtp://Amazon_Kindle_G000XYZ987/"));
    UsbReader other;
    other.busNumber = 1;
    other.deviceNumber = 2;
    QVERIFY(ReaderDevices::mtpActivationRoot(output, other).isEmpty());
}

// Read-only look at the real system: lists what is connected, asserts nothing about it.
void DevicesTest::thisMachine()
{
    const QList<UsbReader> readers = ReaderDevices::usbReaders();
    for (const UsbReader &reader : readers) {
        qInfo().noquote() << "USB reader:" << reader.kind << reader.name << reader.vendorId + ':' + reader.productId
                          << reader.blockDevices << (reader.mtpOnly ? "MTP" : "disk")
                          << (reader.mounted ? reader.mountPoint : QStringLiteral("not mounted"));
    }
    for (const ReaderDevice &device : ReaderDevices::detect()) {
        qInfo().noquote() << "Mounted device:" << device.kind << device.name << device.rootPath;
    }
    qInfo() << "USB readers on this machine:" << readers.size();
}

QTEST_GUILESS_MAIN(DevicesTest)
#include "tst_devices.moc"
