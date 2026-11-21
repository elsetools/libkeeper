// Library catalog as an e-book (like calibre's catalogs): the books in view, the marked or the
// selected ones, grouped by author / series / genre, with annotations and small covers, saved as
// a file or put straight on a connected e-reader in a format it reads.
#include "main_window.h"

#include "book_files.h"
#include "book_table_model.h"
#include "ebook_converter.h"
#include "library_catalog.h"
#include "text_catalog.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QComboBox>
#include <QDate>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

namespace {

constexpr int kLargeCatalog = 20000;

QString defaultFormatFor(const ReaderDevice *device)
{
    if (!device) {
        return QStringLiteral("epub");
    }
    if (device->convertTo == QStringLiteral("azw3") || device->convertTo == QStringLiteral("kepub")) {
        return device->convertTo;
    }
    if (device->formats.contains(QStringLiteral("fb2"))) {
        return QStringLiteral("fb2");
    }
    return QStringLiteral("epub");
}

QString safeName(const QString &text)
{
    QString name = text;
    name.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]")), QStringLiteral("_"));
    return name.simplified().left(120);
}

} // namespace

void MainWindow::createCatalog(const ReaderDevice *devicePointer)
{
    if (!m_database.isOpen()) {
        updateStatus(tr2("message.no_open_db"));
        return;
    }
    const std::optional<ReaderDevice> device = devicePointer ? std::optional<ReaderDevice>(*devicePointer) : std::nullopt;
    const int inView = m_model->rowCount();
    const int marked = int(m_model->checkedIds().size());
    const int selected = int(selectedIds().size());

    QDialog dialog(this);
    dialog.setWindowTitle(device ? tr2("catalog.title_device").arg(device->name) : tr2("catalog.title"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *hint = new QLabel(tr2("catalog.hint"), &dialog);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto *form = new QFormLayout;
    auto *scope = new QComboBox(&dialog);
    scope->addItem(tr2("catalog.scope_view").arg(QLocale().toString(inView)), QStringLiteral("view"));
    if (marked > 0) {
        scope->addItem(tr2("catalog.scope_marked").arg(QLocale().toString(marked)), QStringLiteral("marked"));
    }
    if (selected > 1) {
        scope->addItem(tr2("catalog.scope_selected").arg(QLocale().toString(selected)), QStringLiteral("selected"));
    }
    scope->setCurrentIndex(qMax(0, scope->findData(m_settings.uiValue(QStringLiteral("catalog/scope")))));
    auto *grouping = new QComboBox(&dialog);
    grouping->addItem(tr2("catalog.by_author"), QStringLiteral("author"));
    grouping->addItem(tr2("catalog.by_series"), QStringLiteral("series"));
    grouping->addItem(tr2("catalog.by_genre"), QStringLiteral("genre"));
    grouping->setCurrentIndex(qMax(0, grouping->findData(m_settings.uiValue(QStringLiteral("catalog/grouping")))));
    auto *format = new QComboBox(&dialog);
    format->addItem(QStringLiteral("EPUB"), QStringLiteral("epub"));
    format->addItem(QStringLiteral("KEPUB (Kobo)"), QStringLiteral("kepub"));
    format->addItem(QStringLiteral("AZW3 (Kindle)"), QStringLiteral("azw3"));
    format->addItem(QStringLiteral("MOBI (Kindle, old)"), QStringLiteral("mobi"));
    format->addItem(QStringLiteral("FB2"), QStringLiteral("fb2"));
    const QString preferredFormat = device ? defaultFormatFor(&*device)
                                           : m_settings.uiValue(QStringLiteral("catalog/format"), QStringLiteral("epub")).toString();
    format->setCurrentIndex(qMax(0, format->findData(preferredFormat)));
    auto *title = new QLineEdit(tr2("catalog.default_title").arg(m_settings.collectionName()), &dialog);
    auto *annotations = new QCheckBox(tr2("catalog.annotations"), &dialog);
    annotations->setChecked(m_settings.uiValue(QStringLiteral("catalog/annotations"), true).toBool());
    auto *covers = new QCheckBox(tr2("catalog.covers"), &dialog);
    covers->setToolTip(tr2("catalog.covers_tooltip"));
    covers->setChecked(m_settings.uiValue(QStringLiteral("catalog/covers"), false).toBool());
    form->addRow(tr2("catalog.books"), scope);
    form->addRow(tr2("catalog.grouping"), grouping);
    form->addRow(tr2("device.format"), format);
    form->addRow(tr2("catalog.name"), title);
    form->addRow(QString(), annotations);
    form->addRow(QString(), covers);
    layout->addLayout(form);
    auto *warning = new QLabel(&dialog);
    warning->setWordWrap(true);
    layout->addWidget(warning);
    const auto updateWarning = [&]() {
        const QString value = scope->currentData().toString();
        const int count = value == QStringLiteral("marked") ? marked : value == QStringLiteral("selected") ? selected : inView;
        warning->setText(count > kLargeCatalog ? tr2("catalog.large").arg(QLocale().toString(count)) : QString());
        warning->setVisible(count > kLargeCatalog);
    };
    connect(scope, &QComboBox::currentIndexChanged, &dialog, updateWarning);
    updateWarning();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(device ? tr2("catalog.send") : tr2("catalog.save"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr2("settings.cancel"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const QString scopeValue = scope->currentData().toString();
    const QString outputFormat = format->currentData().toString();
    m_settings.setUiValue(QStringLiteral("catalog/scope"), scopeValue);
    m_settings.setUiValue(QStringLiteral("catalog/grouping"), grouping->currentData());
    if (!device) {
        m_settings.setUiValue(QStringLiteral("catalog/format"), outputFormat);
    }
    m_settings.setUiValue(QStringLiteral("catalog/annotations"), annotations->isChecked());
    m_settings.setUiValue(QStringLiteral("catalog/covers"), covers->isChecked());

    LibraryCatalog::Options options;
    options.title = title->text().trimmed();
    options.grouping = LibraryCatalog::groupingFromString(grouping->currentData().toString());
    options.language = m_settings.language();
    options.includeAnnotations = annotations->isChecked();
    options.includeCovers = covers->isChecked();

    const QString fileName = safeName(options.title.isEmpty() ? QStringLiteral("catalog") : options.title)
                             + QLatin1Char('.') + EbookConverter::fileExtension(outputFormat);
    QString target;
    if (device) {
        target = QDir(device->booksPath).filePath(fileName);
    } else {
        const QString folder = m_settings.uiValue(QStringLiteral("catalog/folder"), m_settings.exportFolder()).toString();
        target = QFileDialog::getSaveFileName(this, tr2("catalog.title"), QDir(folder).filePath(fileName));
        if (target.isEmpty()) {
            return;
        }
        m_settings.setUiValue(QStringLiteral("catalog/folder"), QFileInfo(target).absolutePath());
    }

    // Records are read here (database connections belong to this thread); the catalog is built
    // and converted in the background.
    QVector<int> ids;
    if (scopeValue == QStringLiteral("marked")) {
        const QSet<int> checked = m_model->checkedIds();
        ids = QVector<int>(checked.cbegin(), checked.cend());
    } else if (scopeValue == QStringLiteral("selected")) {
        ids = selectedIds();
    } else {
        ids.reserve(inView);
        for (int row = 0; row < inView; ++row) {
            ids << m_model->bookIdAt(row);
        }
    }
    QList<BookRecord> books;
    {
        QProgressDialog reading(tr2("catalog.reading"), QString(), 0, int(ids.size()), this);
        reading.setWindowTitle(tr2("catalog.title"));
        reading.setWindowModality(Qt::ApplicationModal);
        reading.setCancelButton(nullptr);
        reading.setMinimumDuration(500);
        constexpr int kChunk = 5000;
        for (int start = 0; start < ids.size(); start += kChunk) {
            books += booksByIds(ids.mid(start, kChunk));
            reading.setValue(start);
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        }
    }
    if (books.isEmpty()) {
        updateStatus(tr2("message.nothing_selected"));
        return;
    }

    auto *progress = new QProgressDialog(tr2("catalog.building"), tr2("settings.cancel"), 0, int(books.size()), this);
    progress->setWindowTitle(tr2("catalog.title"));
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(300);
    progress->setAttribute(Qt::WA_DeleteOnClose);
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    connect(progress, &QProgressDialog::canceled, this, [cancel]() { cancel->store(true); });
    QPointer<QProgressDialog> guard(progress);

    struct Result {
        QString error;
        qint64 size = 0;
    };
    auto *watcher = new QFutureWatcher<Result>(this);
    const QString deviceName = device ? device->name : QString();
    connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, guard, target, deviceName]() {
        const Result result = watcher->result();
        watcher->deleteLater();
        if (guard) {
            guard->close();
        }
        if (!result.error.isEmpty()) {
            QMessageBox::warning(this, tr2("catalog.title"), tr2("catalog.failed").arg(result.error));
            return;
        }
        updateStatus(tr2("catalog.done").arg(QDir::toNativeSeparators(target), QLocale().formattedDataSize(result.size)));
        if (!deviceName.isEmpty()) {
            refreshDevices();
        }
    });
    watcher->setFuture(QtConcurrent::run([books, options, outputFormat, target, cancel, guard]() {
        Result result;
        LibraryCatalog::Callbacks callbacks;
        if (options.includeCovers) {
            callbacks.coverImage = [](const BookRecord &book) { return BookFiles::coverBytes(book, 600); };
        }
        callbacks.progress = [cancel, guard](int done, int) {
            QMetaObject::invokeMethod(qApp, [guard, done]() {
                if (guard) {
                    guard->setValue(done);
                }
            });
            return !cancel->load();
        };
        const QByteArray bytes = LibraryCatalog::build(books, options, callbacks, outputFormat, &result.error);
        if (bytes.isEmpty()) {
            if (result.error.isEmpty()) {
                result.error = QStringLiteral("empty catalog");
            }
            return result;
        }
        QDir().mkpath(QFileInfo(target).absolutePath());
        QFile file(target);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
            result.error = file.errorString();
            return result;
        }
        result.size = bytes.size();
        return result;
    }));
}
