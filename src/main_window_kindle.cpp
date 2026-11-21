// "Send to Kindle": e-mails books to the user's Kindle address (Amazon's personal document
// service). FB2 and other formats Amazon does not take are converted to EPUB first.
#include "main_window.h"

#include "book_files.h"
#include "book_table_model.h"
#include "smtp_mailer.h"
#include "text_catalog.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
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
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

namespace {

SmtpSettings smtpSettingsFrom(const AppSettings &settings)
{
    SmtpSettings smtp;
    smtp.host = settings.uiValue(QStringLiteral("kindle/smtpHost")).toString();
    smtp.port = settings.uiValue(QStringLiteral("kindle/smtpPort"), 587).toInt();
    smtp.security = SmtpSettings::Security(settings.uiValue(QStringLiteral("kindle/smtpSecurity"), 0).toInt());
    smtp.user = settings.uiValue(QStringLiteral("kindle/smtpUser")).toString();
    smtp.password = QString::fromUtf8(
        QByteArray::fromBase64(settings.uiValue(QStringLiteral("kindle/smtpPassword")).toByteArray()));
    smtp.from = settings.uiValue(QStringLiteral("kindle/from")).toString();
    return smtp;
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
    QDialog dialog(this);
    dialog.setWindowTitle(tr2("kindle.settings_title"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *hint = new QLabel(tr2("kindle.settings_hint"), &dialog);
    hint->setWordWrap(true);
    hint->setOpenExternalLinks(true);
    layout->addWidget(hint);
    auto *form = new QFormLayout;
    const SmtpSettings current = smtpSettingsFrom(m_settings);
    auto *address = new QLineEdit(m_settings.uiValue(QStringLiteral("kindle/address")).toString(), &dialog);
    address->setPlaceholderText(QStringLiteral("name@kindle.com"));
    auto *from = new QLineEdit(current.from, &dialog);
    from->setPlaceholderText(QStringLiteral("me@gmail.com"));
    auto *host = new QLineEdit(current.host, &dialog);
    host->setPlaceholderText(QStringLiteral("smtp.gmail.com"));
    auto *port = new QSpinBox(&dialog);
    port->setRange(1, 65535);
    port->setValue(current.port);
    auto *security = new QComboBox(&dialog);
    security->addItem(QStringLiteral("STARTTLS"), int(SmtpSettings::StartTls));
    security->addItem(QStringLiteral("SSL/TLS"), int(SmtpSettings::SslTls));
    security->addItem(tr2("kindle.no_encryption"), int(SmtpSettings::None));
    security->setCurrentIndex(qMax(0, security->findData(int(current.security))));
    connect(security, &QComboBox::activated, &dialog, [security, port]() {
        const int mode = security->currentData().toInt();
        if (mode == SmtpSettings::SslTls && port->value() == 587) {
            port->setValue(465);
        } else if (mode == SmtpSettings::StartTls && port->value() == 465) {
            port->setValue(587);
        }
    });
    auto *user = new QLineEdit(current.user, &dialog);
    auto *password = new QLineEdit(current.password, &dialog);
    password->setEchoMode(QLineEdit::Password);
    password->setToolTip(tr2("kindle.password_tooltip"));
    auto *convertPdf = new QCheckBox(tr2("kindle.convert_pdf"), &dialog);
    convertPdf->setChecked(m_settings.uiValue(QStringLiteral("kindle/convertPdf"), false).toBool());
    form->addRow(tr2("kindle.address"), address);
    form->addRow(tr2("kindle.from"), from);
    form->addRow(tr2("kindle.smtp_host"), host);
    form->addRow(tr2("kindle.smtp_port"), port);
    form->addRow(tr2("kindle.security"), security);
    form->addRow(tr2("kindle.user"), user);
    form->addRow(tr2("kindle.password"), password);
    form->addRow(QString(), convertPdf);
    layout->addLayout(form);
    if (!SmtpMailer::tlsAvailable()) {
        auto *warning = new QLabel(tr2("kindle.no_tls").arg(SmtpMailer::tlsBackendDescription()), &dialog);
        warning->setWordWrap(true);
        warning->setStyleSheet(QStringLiteral("color: #c0392b;"));
        layout->addWidget(warning);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&]() {
        if (!Kindle::isKindleAddress(address->text().trimmed())) {
            if (QMessageBox::question(&dialog, tr2("kindle.settings_title"), tr2("kindle.not_kindle_address"))
                != QMessageBox::Yes) {
                return;
            }
        }
        if (host->text().trimmed().isEmpty() || from->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dialog, tr2("kindle.settings_title"), tr2("kindle.incomplete"));
            return;
        }
        dialog.accept();
    });
    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    m_settings.setUiValue(QStringLiteral("kindle/address"), address->text().trimmed());
    m_settings.setUiValue(QStringLiteral("kindle/from"), from->text().trimmed());
    m_settings.setUiValue(QStringLiteral("kindle/smtpHost"), host->text().trimmed());
    m_settings.setUiValue(QStringLiteral("kindle/smtpPort"), port->value());
    m_settings.setUiValue(QStringLiteral("kindle/smtpSecurity"), security->currentData().toInt());
    m_settings.setUiValue(QStringLiteral("kindle/smtpUser"), user->text().trimmed());
    // Not encryption: only keeps the password from being readable at a glance in the .ini.
    m_settings.setUiValue(QStringLiteral("kindle/smtpPassword"), password->text().toUtf8().toBase64());
    m_settings.setUiValue(QStringLiteral("kindle/convertPdf"), convertPdf->isChecked());
    return true;
}

void MainWindow::sendSelectedToKindle()
{
    const QList<BookRecord> selected = selectedBooks();
    if (selected.isEmpty()) {
        return;
    }
    if (m_settings.uiValue(QStringLiteral("kindle/address")).toString().isEmpty()
        || m_settings.uiValue(QStringLiteral("kindle/smtpHost")).toString().isEmpty()) {
        if (!editKindleSettings()) {
            return;
        }
    }
    const QString kindleAddress = m_settings.uiValue(QStringLiteral("kindle/address")).toString();
    const bool convertPdf = m_settings.uiValue(QStringLiteral("kindle/convertPdf"), false).toBool();
    const SmtpSettings smtp = smtpSettingsFrom(m_settings);

    // Which file of each book: a format Amazon takes (EPUB first), else one to convert to EPUB.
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
        for (const QString &format : preference) {
            for (const BookRecord &file : std::as_const(files)) {
                if (!found && file.format == format) {
                    job.file = file;
                    found = true;
                }
            }
        }
        if (!found) {
            const BookRecord source = BookFiles::exportSource(files, QStringLiteral("epub"));
            if (source.format == QStringLiteral("fb2")) {
                job.file = source;
                job.convert = true;
                found = true;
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

    auto *progress = new QProgressDialog(tr2("kindle.sending").arg(1).arg(jobs.size()), tr2("settings.cancel"), 0,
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
    auto *watcher = new QFutureWatcher<QStringList>(this);
    connect(watcher, &QFutureWatcher<QStringList>::finished, this, [this, watcher, guard, jobs]() {
        const QStringList errors = watcher->result();
        watcher->deleteLater();
        if (guard) {
            guard->close();
        }
        const int sent = int(jobs.size()) - int(errors.size());
        if (errors.isEmpty()) {
            updateStatus(tr2("kindle.sent").arg(sent));
        } else {
            QMessageBox::warning(this, tr2("kindle.title"),
                                 tr2("kindle.failed").arg(sent).arg(errors.join(QStringLiteral("\n\n"))));
        }
    });
    watcher->setFuture(QtConcurrent::run([jobs, smtp, kindleAddress, convertPdf, options, cancel, guard,
                                          language = m_settings.language()]() {
        QStringList errors;
        QTemporaryDir temp;
        for (int i = 0; i < jobs.size() && !cancel->load(); ++i) {
            const auto &job = jobs.at(i);
            const auto report = [&](int percent) {
                QMetaObject::invokeMethod(qApp, [guard, i, total = int(jobs.size()), percent, language]() {
                    if (guard) {
                        guard->setLabelText(Strings::text(QStringLiteral("kindle.sending"), language).arg(i + 1).arg(total));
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
            }
            if (QFileInfo(path).size() > Kindle::kMaxMailBytes) {
                errors << QStringLiteral("%1: %2").arg(job.file.title,
                                                       Strings::text(QStringLiteral("kindle.too_big"), language));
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
