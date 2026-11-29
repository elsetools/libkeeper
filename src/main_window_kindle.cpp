// "Send to Kindle": e-mails books to the user's Kindle address (Amazon's personal document
// service). FB2 and other formats Amazon does not take are converted to EPUB first.
#include "main_window.h"

#include "archive_scanner.h"
#include "book_files.h"
#include "book_table_model.h"
#include "ebook_converter.h"
#include "settings_dialog.h"
#include "smtp_mailer.h"
#include "text_catalog.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

namespace {

SmtpSettings smtpSettingsFrom(const AppSettings &settings)
{
    return SettingsDialog::smtpSettings(settings);
}

QString safeFileName(const QString &text)
{
    QString name = text;
    name.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]")), QStringLiteral("_"));
    name = name.simplified();
    return name.left(120);
}

} // namespace

bool MainWindow::editKindleSettings()
{
    return openSettingsAt(SettingsDialog::EmailTab);
}

void MainWindow::sendSelectedToKindle()
{
    kindleSelected(false);
}

void MainWindow::saveSelectedForKindleUpload()
{
    kindleSelected(true);
}

// upload: the files are saved to a folder for Amazon's Send to Kindle page instead of e-mailed.
void MainWindow::kindleSelected(bool upload)
{
    const QList<BookRecord> selected = selectedBooks();
    if (selected.isEmpty()) {
        return;
    }
    QString folder;
    if (upload) {
        const QString last = m_settings.uiValue(QStringLiteral("kindle/uploadFolder")).toString();
        folder = QFileDialog::getExistingDirectory(
            this, tr2("kindle.upload_folder"),
            last.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) : last);
        if (folder.isEmpty()) {
            return;
        }
        m_settings.setUiValue(QStringLiteral("kindle/uploadFolder"), folder);
    } else if (m_settings.uiValue(QStringLiteral("kindle/address")).toString().isEmpty()
               || m_settings.uiValue(QStringLiteral("kindle/smtpHost")).toString().isEmpty()) {
        if (!editKindleSettings()) {
            return;
        }
    }
    const QString kindleAddress = m_settings.uiValue(QStringLiteral("kindle/address")).toString();
    const bool convertPdf = m_settings.uiValue(QStringLiteral("kindle/convertPdf"), false).toBool();
    const SmtpSettings smtp = smtpSettingsFrom(m_settings);

    // Which file of each book: its EPUB, else its FB2 converted to EPUB, else another format
    // Amazon takes (PDF, DOCX, DOC, RTF): reflowable text reads better than a PDF.
    struct Job {
        BookRecord file;
        bool convert = false;
        QString name;
    };
    QList<Job> jobs;
    QStringList skipped;
    static const QStringList preference{QStringLiteral("epub"), QStringLiteral("pdf"), QStringLiteral("docx"),
                                        QStringLiteral("doc"), QStringLiteral("rtf")};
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
        job.name = safeFileName(book.authors.isEmpty() ? book.title
                                                       : QStringLiteral("%1 - %2").arg(book.authors.first(), book.title));
        bool found = false;
        const BookRecord source = BookFiles::exportSource(files, QStringLiteral("epub"));
        if (source.format == QStringLiteral("epub") || source.format == QStringLiteral("fb2")) {
            job.file = source;
            job.convert = source.format == QStringLiteral("fb2");
            found = true;
        }
        for (const QString &format : preference) {
            for (const BookRecord &file : std::as_const(files)) {
                if (!found && file.format == format) {
                    job.file = file;
                    found = true;
                }
            }
        }
        if (found) {
            jobs << job;
        } else {
            skipped << QStringLiteral("%1 (%2)").arg(book.title, book.format.toUpper());
        }
    }
    if (!skipped.isEmpty()) {
        QMessageBox::warning(this, tr2("kindle.title"), tr2("kindle.skipped").arg(skipped.join(QLatin1Char('\n'))));
    }
    if (jobs.isEmpty()) {
        return;
    }

    const QString labelKey = upload ? QStringLiteral("kindle.preparing") : QStringLiteral("kindle.sending");
    auto *progress = new QProgressDialog(tr2(upload ? "kindle.preparing" : "kindle.sending").arg(1).arg(jobs.size()), tr2("settings.cancel"), 0,
                                         int(jobs.size()) * 100, this);
    progress->setWindowTitle(tr2("kindle.title"));
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(0);
    progress->setAttribute(Qt::WA_DeleteOnClose);
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    connect(progress, &QProgressDialog::canceled, this, [cancel]() { cancel->store(true); });
    QPointer<QProgressDialog> guard(progress);

    BookFiles::ExportOptions options;
    options.format = QStringLiteral("epub");
    options.writeMetadata = m_settings.writeMetadataOnExport();
    options.converterCommand = m_settings.converterCommand();
    // Soft hyphens (Kindle hyphenates Russian, Belarusian, Ukrainian and Polish only there), page
    // list, "Contents".
    options.forKindle = true;
    auto *watcher = new QFutureWatcher<QStringList>(this);
    connect(watcher, &QFutureWatcher<QStringList>::finished, this, [this, watcher, guard, jobs, upload, folder]() {
        const QStringList errors = watcher->result();
        watcher->deleteLater();
        if (guard) {
            guard->close();
        }
        const int sent = int(jobs.size()) - int(errors.size());
        if (upload) {
            if (sent > 0) {
                updateStatus(tr2("kindle.saved").arg(sent).arg(QDir::toNativeSeparators(folder)));
                QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
                QDesktopServices::openUrl(QUrl(QStringLiteral("https://www.amazon.com/sendtokindle")));
            }
            if (!errors.isEmpty()) {
                QMessageBox::warning(this, tr2("kindle.title"),
                                     tr2("kindle.save_failed").arg(sent).arg(errors.join(QStringLiteral("\n\n"))));
            }
            return;
        }
        if (errors.isEmpty()) {
            updateStatus(tr2("kindle.sent").arg(sent));
        } else {
            QMessageBox::warning(this, tr2("kindle.title"),
                                 tr2("kindle.failed").arg(sent).arg(errors.join(QStringLiteral("\n\n"))));
        }
    });
    watcher->setFuture(QtConcurrent::run([jobs, smtp, kindleAddress, convertPdf, options, cancel, guard, upload, folder, labelKey,
                                          language = m_settings.language()]() {
        QStringList errors;
        QTemporaryDir temp;
        for (int i = 0; i < jobs.size() && !cancel->load(); ++i) {
            const auto &job = jobs.at(i);
            const auto report = [&](int percent) {
                QMetaObject::invokeMethod(qApp, [guard, i, total = int(jobs.size()), percent, language, labelKey]() {
                    if (guard) {
                        guard->setLabelText(Strings::text(labelKey, language).arg(i + 1).arg(total));
                        guard->setValue(i * 100 + percent);
                    }
                });
            };
            report(0);
            QString error;
            QString path;
            QString attachmentName;
            if (job.convert) {
                const QString target = temp.filePath(QStringLiteral("%1.epub").arg(i));
                if (!BookFiles::exportBook(job.file, target, options, &error, &path)) {
                    errors << QStringLiteral("%1: %2").arg(job.file.title, error);
                    continue;
                }
                attachmentName = job.name + QStringLiteral(".epub");
            } else {
                path = BookFiles::extractForReading(job.file, &error);
                if (path.isEmpty()) {
                    errors << QStringLiteral("%1: %2").arg(job.file.title, error);
                    continue;
                }
                attachmentName = job.name + QLatin1Char('.') + job.file.format;
                if (job.file.format == QStringLiteral("epub")) {
                    // Through the converter: plain fonts, library metadata, typography. The book
                    // goes as it is when that fails.
                    const QString target = temp.filePath(QStringLiteral("%1.epub").arg(i));
                    if (EbookConverter::cleanEpubFile(path, target, job.file)) {
                        path = target;
                    }
                }
            }
            if (QFileInfo(path).size() > Kindle::kMaxMailBytes) {
                errors << QStringLiteral("%1: %2").arg(job.file.title,
                                                       Strings::text(QStringLiteral("kindle.too_big"), language));
                continue;
            }
            if (upload) {
                const QString target = ArchiveScanner::uniqueFilePath(QDir(folder).filePath(attachmentName));
                if (!QFile::copy(path, target)) {
                    errors << QStringLiteral("%1: %2").arg(job.file.title, QDir::toNativeSeparators(target));
                }
                report(100);
                continue;
            }
            const Mail mail = Kindle::makeMail(kindleAddress, path, convertPdf, attachmentName);
            const bool ok = SmtpMailer::send(smtp, mail, &error,
                                             [&](qint64 sent, qint64 total) {
                                                 report(total > 0 ? int(sent * 100 / total) : 0);
                                             },
                                             cancel.get());
            if (!ok) {
                errors << QStringLiteral("%1: %2").arg(job.file.title, error);
                if (error.contains(QStringLiteral("password"), Qt::CaseInsensitive)
                    || error.contains(QStringLiteral("connect"), Qt::CaseInsensitive)) {
                    break;  // the next books would fail the same way
                }
            }
        }
        return errors;
    }));
}
