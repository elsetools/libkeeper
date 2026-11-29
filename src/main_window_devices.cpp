// E-readers and phones connected to the computer: detection (polling the mounted volumes),
// sending books in a format the device reads (converting FB2/EPUB when needed), the books
// already on the device, and ejecting it.
#include "main_window.h"

#include "book_files.h"
#include "book_table_model.h"
#include "ebook_converter.h"
#include "reader_devices.h"
#include "text_catalog.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QStorageInfo>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

namespace {

constexpr int kDevicePollMs = 4000;

QString freeSpaceText(const ReaderDevice &device)
{
    if (device.bytesFree < 0) {
        return {};
    }
    return QLocale().formattedDataSize(device.bytesFree);
}

} // namespace

void MainWindow::setupDeviceWatching()
{
    m_devicesMenu = new QMenu(m_devicesButton);
    m_devicesButton->setMenu(m_devicesMenu);
    connect(m_devicesMenu, &QMenu::aboutToShow, this, &MainWindow::populateDevicesMenu);
    m_deviceTimer = new QTimer(this);
    m_deviceTimer->setInterval(kDevicePollMs);
    connect(m_deviceTimer, &QTimer::timeout, this, &MainWindow::refreshDevices);
    m_deviceTimer->start();
    updateDevicesButton();
    QTimer::singleShot(500, this, &MainWindow::refreshDevices);
}

QStringList MainWindow::libraryFoldersOfCollections() const
{
    QStringList folders;
    for (const QString &id : m_settings.collectionIds()) {
        const QString path = collectionLibraryPath(id);
        if (!path.isEmpty()) {
            folders << QDir::cleanPath(path);
        }
    }
    return folders;
}

void MainWindow::refreshDevices()
{
    // Like calibre: USB vendor/product ids say an e-reader or phone is plugged in (even before it
    // is mounted); the mounted volumes say where its books go. Both only read a few small files.
    const QList<ReaderDevice> devices = ReaderDevices::detect(libraryFoldersOfCollections());
    QList<UsbReader> unmounted;
    for (const UsbReader &reader : ReaderDevices::usbReaders()) {
        if (!reader.mounted) {
            unmounted << reader;
        }
    }
    QStringList before, after;
    for (const ReaderDevice &device : std::as_const(m_devices)) {
        before << device.rootPath;
    }
    for (const ReaderDevice &device : devices) {
        after << device.rootPath;
        if (!before.contains(device.rootPath)) {
            updateStatus(tr2("device.connected").arg(device.name));
        }
    }
    for (const ReaderDevice &device : std::as_const(m_devices)) {
        if (!after.contains(device.rootPath)) {
            updateStatus(tr2("device.disconnected").arg(device.name));
        }
    }
    QStringList unmountedBefore, unmountedAfter;
    for (const UsbReader &reader : std::as_const(m_unmountedReaders)) {
        unmountedBefore << reader.sysPath;
    }
    for (const UsbReader &reader : std::as_const(unmounted)) {
        unmountedAfter << reader.sysPath;
        if (!unmountedBefore.contains(reader.sysPath) && devices.isEmpty()) {
            updateStatus(tr2("device.not_mounted_status").arg(reader.name));
        }
    }
    const bool changed = before != after || unmountedBefore != unmountedAfter;
    m_devices = devices;
    m_unmountedReaders = unmounted;
    if (changed) {
        updateDevicesButton();
    }
}

void MainWindow::updateDevicesButton()
{
    QString text;
    QStringList tips;
    for (const ReaderDevice &device : std::as_const(m_devices)) {
        tips << (device.bytesFree >= 0 ? tr2("device.free").arg(device.name, freeSpaceText(device)) : device.name);
    }
    for (const UsbReader &reader : std::as_const(m_unmountedReaders)) {
        tips << tr2("device.not_mounted").arg(reader.name);
    }
    if (m_devices.size() == 1 && m_unmountedReaders.isEmpty()) {
        text = QStringLiteral("● ") + m_devices.first().name;
    } else if (m_devices.isEmpty() && m_unmountedReaders.size() == 1) {
        text = QStringLiteral("○ ") + tr2("device.not_mounted").arg(m_unmountedReaders.first().name);
    } else if (!m_devices.isEmpty() || !m_unmountedReaders.isEmpty()) {
        text = QStringLiteral("● ") + tr2("device.button").arg(m_devices.size() + m_unmountedReaders.size());
    } else {
        text = tr2("device.none_button");
        tips << tr2("device.none");
    }
    m_devicesButton->setText(text);
    m_devicesButton->setToolTip(tr2("device.button_tooltip") + QStringLiteral("\n\n") + tips.join(QLatin1Char('\n')));
    // Connected: green; plugged in but not mounted: amber; nothing: the normal look.
    m_devicesButton->setStyleSheet(!m_devices.isEmpty()            ? QStringLiteral("QPushButton { color: #2e7d32; font-weight: bold; }")
                                   : !m_unmountedReaders.isEmpty() ? QStringLiteral("QPushButton { color: #b26a00; }")
                                                                   : QString());
}

void MainWindow::populateDevicesMenu()
{
    m_devicesMenu->clear();
    const int selected = int(selectedIds().size());
    const int marked = int(m_model->checkedIds().size());
    for (const ReaderDevice &device : std::as_const(m_devices)) {
        QMenu *menu = m_devices.size() == 1 && m_unmountedReaders.isEmpty() ? m_devicesMenu
                                                                             : m_devicesMenu->addMenu(device.name);
        QAction *title = menu->addAction(device.bytesFree >= 0
                                             ? tr2("device.free").arg(device.name, freeSpaceText(device))
                                             : device.name);
        title->setEnabled(false);
        QAction *sendMarked = menu->addAction(tr2("device.send_marked").arg(marked), this,
                                              [this, device]() { sendBooksToDevice(device, markedBooks()); });
        sendMarked->setEnabled(marked > 0);
        QAction *send = menu->addAction(tr2("device.send_selected").arg(selected), this,
                                        [this, device]() { sendSelectedToDevice(device); });
        send->setEnabled(selected > 0);
        menu->addAction(tr2("catalog.menu_device"), this, [this, device]() { createCatalog(&device); });
        menu->addAction(tr2("device.books_on"), this, [this, device]() { showBooksOnDevice(device); });
        menu->addAction(tr2("menu.show_in_folder"), this, [device]() {
            QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(device.booksPath).isDir() ? device.booksPath
                                                                                              : device.rootPath));
        });
        menu->addSeparator();
        menu->addAction(tr2("device.eject"), this, [this, device]() {
            QString error;
            QApplication::setOverrideCursor(Qt::WaitCursor);
            const bool ok = ReaderDevices::eject(device, &error);
            QApplication::restoreOverrideCursor();
            if (ok) {
                updateStatus(tr2("device.ejected").arg(device.name));
                refreshDevices();
            } else {
                QMessageBox::warning(this, tr2("device.title"), tr2("device.eject_failed").arg(device.name, error));
            }
        });
    }
    for (const UsbReader &reader : std::as_const(m_unmountedReaders)) {
        QAction *title = m_devicesMenu->addAction(tr2("device.not_mounted").arg(reader.name));
        title->setEnabled(false);
        m_devicesMenu->addAction(tr2("device.mount").arg(reader.name), this, [this, reader]() {
            QString mountPoint, error;
            QApplication::setOverrideCursor(Qt::WaitCursor);
            const bool ok = ReaderDevices::mount(reader, &mountPoint, &error);
            QApplication::restoreOverrideCursor();
            if (!ok) {
                QMessageBox::warning(this, tr2("device.title"), tr2("device.mount_failed").arg(reader.name, error));
            }
            refreshDevices();
        });
        if (reader.mtpOnly) {
            auto *hint = m_devicesMenu->addAction(tr2("device.mtp_hint"));
            hint->setEnabled(false);
        }
    }
    if (m_devices.isEmpty() && m_unmountedReaders.isEmpty()) {
        QAction *none = m_devicesMenu->addAction(tr2("device.none"));
        none->setEnabled(false);
    }
    m_devicesMenu->addSeparator();
    QAction *toFolder = m_devicesMenu->addAction(tr2("device.send_marked_folder").arg(marked), this, [this]() {
        const QString folder = QFileDialog::getExistingDirectory(
            this, tr2("device.choose_folder"), m_settings.uiValue(QStringLiteral("device/lastFolder")).toString());
        if (folder.isEmpty()) {
            return;
        }
        m_settings.setUiValue(QStringLiteral("device/lastFolder"), folder);
        ReaderDevice device = ReaderDevices::identify(folder);
        device.booksPath = folder;
        sendBooksToDevice(device, markedBooks());
    });
    toFolder->setEnabled(marked > 0);
    m_devicesMenu->addAction(tr2("device.check_again"), this, [this]() {
        refreshDevices();
        updateDevicesButton();
    });
}

void MainWindow::addDeviceActions(QMenu &menu)
{
    QMenu *send = menu.addMenu(tr2("device.send_to"));
    for (const ReaderDevice &device : std::as_const(m_devices)) {
        send->addAction(device.name, this, [this, device]() { sendSelectedToDevice(device); });
    }
    if (!m_devices.isEmpty()) {
        send->addSeparator();
    }
    send->addAction(tr2("device.choose_folder"), this, [this]() {
        const QString folder = QFileDialog::getExistingDirectory(
            this, tr2("device.choose_folder"), m_settings.uiValue(QStringLiteral("device/lastFolder")).toString());
        if (folder.isEmpty()) {
            return;
        }
        m_settings.setUiValue(QStringLiteral("device/lastFolder"), folder);
        ReaderDevice device = ReaderDevices::identify(folder);
        device.booksPath = folder;  // the folder the user picked, whatever the device layout
        sendSelectedToDevice(device);
    });
}

void MainWindow::sendSelectedToDevice(const ReaderDevice &device)
{
    sendBooksToDevice(device, selectedBooks());
}

void MainWindow::sendBooksToDevice(const ReaderDevice &device, const QList<BookRecord> &selected)
{
    if (selected.isEmpty()) {
        return;
    }
    const QString settingsKey = QStringLiteral("device/") + device.kind;

    // Options: format (best for the device or a fixed one), folder per author, Kindle covers.
    QDialog dialog(this);
    dialog.setWindowTitle(tr2("device.send_title").arg(device.name));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto *folder = new QLabel(QDir::toNativeSeparators(device.booksPath), &dialog);
    folder->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr2("device.folder"), folder);
    auto *format = new QComboBox(&dialog);
    if (!device.formats.isEmpty()) {
        format->addItem(tr2("device.format_best").arg(device.formats.join(QStringLiteral(", ")).toUpper()), QString());
    } else {
        format->addItem(tr2("device.format_original"), QString());
    }
    for (const char *value : {"epub", "kepub", "azw3", "mobi", "fb2", "fb2.zip"}) {
        format->addItem(QString::fromLatin1(value).toUpper(), QString::fromLatin1(value));
    }
    format->setCurrentIndex(qMax(0, format->findData(m_settings.uiValue(settingsKey + QStringLiteral("/format")))));
    form->addRow(tr2("device.format"), format);
    auto *byAuthor = new QCheckBox(tr2("device.by_author"), &dialog);
    byAuthor->setChecked(m_settings.uiValue(settingsKey + QStringLiteral("/byAuthor"), false).toBool());
    form->addRow(QString(), byAuthor);
    auto *thumbnails = new QCheckBox(tr2("device.kindle_covers"), &dialog);
    thumbnails->setChecked(m_settings.uiValue(settingsKey + QStringLiteral("/thumbnails"), true).toBool());
    thumbnails->setVisible(device.kind == QStringLiteral("kindle"));
    form->addRow(QString(), thumbnails);
    layout->addLayout(form);
    if (device.mtp) {
        auto *note = new QLabel(tr2("device.mtp_note"), &dialog);
        note->setWordWrap(true);
        layout->addWidget(note);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr2("device.send_button").arg(selected.size()));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const QString fixedFormat = format->currentData().toString();
    m_settings.setUiValue(settingsKey + QStringLiteral("/format"), fixedFormat);
    m_settings.setUiValue(settingsKey + QStringLiteral("/byAuthor"), byAuthor->isChecked());
    m_settings.setUiValue(settingsKey + QStringLiteral("/thumbnails"), thumbnails->isChecked());

    // Which file of each book goes, and as what.
    struct Job {
        BookRecord book;    // the listed row (names the file)
        BookRecord source;  // the file to copy or convert
        QString target;     // output format
    };
    QList<Job> jobs;
    QStringList skipped;
    for (const BookRecord &book : selected) {
        QList<BookRecord> files{book};
        if (!book.formats.isEmpty()) {
            if (BookDatabase *database = databaseAt(book.collection)) {
                files = database->formatSiblings(book.id);
                for (BookRecord &file : files) {
                    file.collection = book.collection;
                }
            }
        }
        Job job;
        job.book = book;
        if (!fixedFormat.isEmpty()) {
            const QString base = fixedFormat == QStringLiteral("fb2.zip") ? QStringLiteral("fb2") : fixedFormat;
            job.source = BookFiles::exportSource(files, base);
            const bool convertible = (job.source.format == QStringLiteral("fb2") || job.source.format == QStringLiteral("epub"))
                && BookFiles::needsConverter(base);
            // The chosen format when the file is it or converts to it; otherwise the file as it is.
            job.target = job.source.format == base || convertible ? fixedFormat : job.source.format;
        } else if (device.formats.isEmpty()) {
            job.source = files.first();
            job.target = job.source.format;
        } else {
            // Kobo: EPUB and FB2 become KEPUB before any other format is considered.
            if (device.convertTo == QStringLiteral("kepub")) {
                const BookRecord source = BookFiles::exportSource(files, QStringLiteral("epub"));
                if (source.format == QStringLiteral("fb2") || source.format == QStringLiteral("epub")) {
                    job.source = source;
                    job.target = device.convertTo;
                }
            }
            // A page-image format (PDF, DjVu) only when the book has no EPUB or FB2 to convert:
            // reflowable text reads better on a small screen.
            const QString sourceFormat = BookFiles::exportSource(files, device.convertTo).format;
            const bool convertible = !device.convertTo.isEmpty()
                && (sourceFormat == QStringLiteral("fb2") || sourceFormat == QStringLiteral("epub"));
            for (const QString &wanted : device.formats) {
                if (convertible && (wanted == QStringLiteral("pdf") || wanted == QStringLiteral("djvu"))) {
                    continue;
                }
                for (const BookRecord &file : std::as_const(files)) {
                    if (job.target.isEmpty() && file.format == wanted) {
                        job.source = file;
                        job.target = wanted;
                    }
                }
            }
            if (job.target.isEmpty() && !device.convertTo.isEmpty()) {
                const BookRecord source = BookFiles::exportSource(files, device.convertTo);
                if (source.format == QStringLiteral("fb2") || source.format == QStringLiteral("epub")) {
                    job.source = source;
                    job.target = device.convertTo;
                }
            }
        }
        if (job.target.isEmpty()) {
            skipped << QStringLiteral("%1 (%2)").arg(book.title, book.formats.isEmpty() ? book.format : book.formats);
        } else {
            jobs << job;
        }
    }
    if (!skipped.isEmpty()) {
        QMessageBox::warning(this, tr2("device.title"), tr2("device.unsupported").arg(device.name, skipped.join(QLatin1Char('\n'))));
    }
    if (jobs.isEmpty()) {
        return;
    }

    auto *progress = new QProgressDialog(tr2("device.copying").arg(1).arg(jobs.size()), tr2("settings.cancel"), 0,
                                         int(jobs.size()), this);
    progress->setWindowTitle(tr2("device.title"));
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(0);
    progress->setAttribute(Qt::WA_DeleteOnClose);
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    connect(progress, &QProgressDialog::canceled, this, [cancel]() { cancel->store(true); });
    QPointer<QProgressDialog> guard(progress);

    BookFiles::ExportOptions baseOptions;
    baseOptions.writeMetadata = m_settings.writeMetadataOnExport();
    baseOptions.converterCommand = m_settings.converterCommand();
    const bool perAuthor = byAuthor->isChecked();
    const bool kindleCovers = device.kind == QStringLiteral("kindle") && thumbnails->isChecked();
    struct Result {
        int copied = 0;
        int existing = 0;
        QStringList errors;
    };
    auto *watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, guard, device]() {
        const Result result = watcher->result();
        watcher->deleteLater();
        if (guard) {
            guard->close();
        }
        updateStatus(tr2("device.sent").arg(result.copied).arg(device.name).arg(result.existing));
        if (!result.errors.isEmpty()) {
            QMessageBox::warning(this, tr2("device.title"), result.errors.join(QStringLiteral("\n\n")));
        }
        refreshDevices();  // free space
    });
    watcher->setFuture(QtConcurrent::run([jobs, device, baseOptions, perAuthor, kindleCovers, cancel, guard,
                                          language = m_settings.language()]() {
        Result result;
        QDir().mkpath(device.booksPath);
        for (int i = 0; i < jobs.size() && !cancel->load(); ++i) {
            const auto &job = jobs.at(i);
            QMetaObject::invokeMethod(qApp, [guard, i, total = int(jobs.size()), language]() {
                if (guard) {
                    guard->setLabelText(Strings::text(QStringLiteral("device.copying"), language).arg(i + 1).arg(total));
                    guard->setValue(i);
                }
            });
            const QString extension = job.target;
            const QString destination = QDir(device.booksPath).filePath(
                ReaderDevices::deviceFileName(job.book, EbookConverter::fileExtension(extension), perAuthor));
            if (QFileInfo::exists(destination)) {
                ++result.existing;  // already sent
                continue;
            }
            const qint64 estimate = qMax<qint64>(job.source.bookSize, 1) + 1024 * 1024;
            const QStorageInfo storage(device.booksPath);
            if (storage.isValid() && storage.bytesAvailable() >= 0 && storage.bytesAvailable() < estimate) {
                result.errors << Strings::text(QStringLiteral("device.full"), language).arg(device.name);
                break;
            }
            QDir().mkpath(QFileInfo(destination).path());
            BookFiles::ExportOptions options = baseOptions;
            options.format = extension;
            QString error;
            QString finalPath;
            if (!BookFiles::exportBook(job.source, destination, options, &error, &finalPath)) {
                result.errors << QStringLiteral("%1: %2").arg(job.book.title, error);
                continue;
            }
            ++result.copied;
            const QString onDevice = finalPath.isEmpty() ? destination : finalPath;
            if (kindleCovers && (extension == QStringLiteral("azw3") || extension == QStringLiteral("mobi"))) {
                const QByteArray cover = BookFiles::coverBytes(job.source, 600);
                ReaderDevices::writeKindleThumbnail(device, onDevice, cover, nullptr);
            }
            ReaderDevices::writeKindlePageNumbers(device, onDevice);  // "Go to page" on a Kindle
        }
        return result;
    }));
}

void MainWindow::showBooksOnDevice(const ReaderDevice &device)
{
    QStringList files;
    runBusy(this, tr2("device.title"), tr2("device.reading"), [&]() { files = ReaderDevices::filesOnDevice(device); });
    QDialog dialog(this);
    dialog.setWindowTitle(tr2("device.books_title").arg(device.name));
    dialog.resize(900, 600);
    auto *layout = new QVBoxLayout(&dialog);
    auto *summary = new QLabel(&dialog);
    layout->addWidget(summary);
    auto *filter = new QLineEdit(&dialog);
    filter->setPlaceholderText(tr2("device.filter"));
    filter->setClearButtonEnabled(true);
    layout->addWidget(filter);
    auto *tree = new QTreeWidget(&dialog);
    tree->setHeaderLabels({tr2("identical.file"), tr2("device.size")});
    tree->setRootIsDecorated(false);
    tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree->header()->setStretchLastSection(false);
    tree->setSortingEnabled(true);
    qint64 total = 0;
    for (const QString &file : std::as_const(files)) {
        const qint64 size = QFileInfo(QDir(device.booksPath).filePath(file)).size();
        total += size;
        auto *item = new QTreeWidgetItem(tree, {QDir::toNativeSeparators(file), QLocale().formattedDataSize(size)});
        item->setData(0, Qt::UserRole, QDir(device.booksPath).filePath(file));
        item->setData(1, Qt::UserRole, size);
    }
    tree->sortByColumn(0, Qt::AscendingOrder);
    summary->setText(tr2("device.books_summary").arg(files.size()).arg(QLocale().formattedDataSize(total),
                                                                         freeSpaceText(device)));
    layout->addWidget(tree, 1);
    connect(filter, &QLineEdit::textChanged, tree, [tree](const QString &text) {
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            tree->topLevelItem(i)->setHidden(!text.isEmpty() && !tree->topLevelItem(i)->text(0).contains(text, Qt::CaseInsensitive));
        }
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    QPushButton *remove = buttons->addButton(tr2("device.delete"), QDialogButtonBox::DestructiveRole);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(remove, &QPushButton::clicked, &dialog, [&]() {
        const QList<QTreeWidgetItem *> items = tree->selectedItems();
        if (items.isEmpty()
            || QMessageBox::question(&dialog, tr2("device.title"), tr2("device.delete_confirm").arg(items.size()).arg(device.name))
                != QMessageBox::Yes) {
            return;
        }
        QStringList failed;
        for (QTreeWidgetItem *item : items) {
            const QString path = item->data(0, Qt::UserRole).toString();
            const QStringList sides = ReaderDevices::sideFiles(path);
            if (QFile::remove(path)) {
                for (const QString &side : sides) {
                    if (QFileInfo(side).isDir()) {
                        QDir(side).removeRecursively();
                    } else {
                        QFile::remove(side);
                    }
                }
                delete item;
            } else {
                failed << path;
            }
        }
        if (!failed.isEmpty()) {
            QMessageBox::warning(&dialog, tr2("device.title"), failed.join(QLatin1Char('\n')));
        }
        refreshDevices();
    });
    layout->addWidget(buttons);
    dialog.exec();
}
